// Echo - playback engine.
//
// Every event is scheduled against the loop's start time (no drift builds up), using a
// high-resolution waitable timer for the long waits and a short spin for the last
// millisecond, so events land within roughly 0.1 ms of their recorded time.
#include "common.h"
#include <mmsystem.h>

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

PlayStats g_play;

namespace {

HANDLE            g_thread = nullptr;
std::atomic<bool> g_stopReq{ false };
std::atomic<bool> g_running{ false };

struct PlayJob {
    Macro    macro;
    double   speed = 1.0;
    bool     continuous = false;
    int      repeat = 1;
    int      loopDelayMs = 0;
    int      mouseMode = MOUSE_ABSOLUTE;
    std::wstring name;
};

LARGE_INTEGER g_freq;
HANDLE        g_timer = nullptr;
bool          g_keyHeld[256];
uint16_t      g_keyScan[256];
uint16_t      g_keyExt[256];
bool          g_btnHeld[6];
int           g_vx, g_vy, g_vw, g_vh;

int64_t Qpc() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
int64_t UsToTicks(double us) { return (int64_t)(us * (double)g_freq.QuadPart / 1e6); }

// Waits until the QPC tick `target`. Returns false if a stop was requested.
bool WaitUntil(int64_t target) {
    const int64_t spinTicks = g_freq.QuadPart / 1000 * 3 / 2;   // last 1.5 ms: spin
    for (;;) {
        if (g_stopReq.load(std::memory_order_relaxed)) return false;
        int64_t remain = target - Qpc();
        if (remain <= 0) return true;
        if (remain > spinTicks) {
            int64_t sleepTicks = std::min<int64_t>(remain - spinTicks, g_freq.QuadPart / 20);   // wake at least every 50 ms
            LARGE_INTEGER due;
            due.QuadPart = -(sleepTicks * 10000000 / g_freq.QuadPart);   // 100 ns units, relative
            if (due.QuadPart < 0 && g_timer && SetWaitableTimer(g_timer, &due, 0, nullptr, nullptr, FALSE))
                WaitForSingleObject(g_timer, INFINITE);
            else
                Sleep(1);
        } else {
            YieldProcessor();
        }
    }
}

void ReadScreen() {
    g_vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    g_vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    g_vw = std::max(1, GetSystemMetrics(SM_CXVIRTUALSCREEN));
    g_vh = std::max(1, GetSystemMetrics(SM_CYVIRTUALSCREEN));
}

// Normalised 0..65535 coordinate that Windows maps back to exactly pixel x.
LONG Norm(int v, int origin, int size) {
    long long n = ((long long)(v - origin) * 65536 + size - 1) / size;
    return (LONG)std::clamp<long long>(n, 0, 65535);
}

void SetAbs(INPUT& in, int x, int y) {
    in.mi.dx = Norm(x, g_vx, g_vw);
    in.mi.dy = Norm(y, g_vy, g_vh);
    in.mi.dwFlags |= MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
}

void SendKey(UINT vk, uint16_t scan, bool ext, bool up) {
    INPUT in{};
    in.type = INPUT_KEYBOARD;
    if (scan) {
        in.ki.wScan = scan;
        in.ki.dwFlags = KEYEVENTF_SCANCODE;   // games read scan codes
    } else {
        in.ki.wVk = (WORD)vk;
    }
    if (ext) in.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    if (up) in.ki.dwFlags |= KEYEVENTF_KEYUP;
    SendInput(1, &in, sizeof(in));
}

DWORD ButtonFlag(int btn, bool up, DWORD& data) {
    data = 0;
    switch (btn) {
    case 1: return up ? MOUSEEVENTF_LEFTUP : MOUSEEVENTF_LEFTDOWN;
    case 2: return up ? MOUSEEVENTF_RIGHTUP : MOUSEEVENTF_RIGHTDOWN;
    case 3: return up ? MOUSEEVENTF_MIDDLEUP : MOUSEEVENTF_MIDDLEDOWN;
    case 4: data = XBUTTON1; return up ? MOUSEEVENTF_XUP : MOUSEEVENTF_XDOWN;
    case 5: data = XBUTTON2; return up ? MOUSEEVENTF_XUP : MOUSEEVENTF_XDOWN;
    }
    return 0;
}

void SendButton(int btn, bool up, bool abs, int x, int y) {
    INPUT in{};
    in.type = INPUT_MOUSE;
    DWORD data;
    in.mi.dwFlags = ButtonFlag(btn, up, data);
    in.mi.mouseData = data;
    if (!in.mi.dwFlags) return;
    if (abs) SetAbs(in, x, y);   // move and click in one atomic input
    SendInput(1, &in, sizeof(in));
}

void Dispatch(const Ev& e, bool abs) {
    switch (e.type) {
    case EV_KEYDOWN:
    case EV_KEYUP: {
        bool up = e.type == EV_KEYUP;
        UINT vk = e.a & 0xFF;
        SendKey(vk, (uint16_t)e.b, (e.flags & 1) != 0, up);
        g_keyHeld[vk] = !up;
        g_keyScan[vk] = (uint16_t)e.b;
        g_keyExt[vk] = e.flags & 1;
        break;
    }
    case EV_MOVEABS:
        if (abs) {
            INPUT in{};
            in.type = INPUT_MOUSE;
            SetAbs(in, e.a, e.b);
            SendInput(1, &in, sizeof(in));
        }
        break;
    case EV_MOVEREL:
        if (!abs) {
            INPUT in{};
            in.type = INPUT_MOUSE;
            in.mi.dx = e.a;
            in.mi.dy = e.b;
            in.mi.dwFlags = MOUSEEVENTF_MOVE;
            SendInput(1, &in, sizeof(in));
        }
        break;
    case EV_BTNDOWN:
    case EV_BTNUP: {
        bool up = e.type == EV_BTNUP;
        int btn = e.flags % 6;
        SendButton(btn, up, abs, e.a, e.b);
        g_btnHeld[btn] = !up;
        break;
    }
    case EV_WHEEL:
    case EV_HWHEEL: {
        INPUT in{};
        in.type = INPUT_MOUSE;
        in.mi.dwFlags = e.type == EV_WHEEL ? MOUSEEVENTF_WHEEL : MOUSEEVENTF_HWHEEL;
        in.mi.mouseData = (DWORD)e.c;
        if (abs) SetAbs(in, e.a, e.b);
        SendInput(1, &in, sizeof(in));
        break;
    }
    }
}

// Safety: never leave a key or mouse button held down when playback ends.
void ReleaseAll() {
    for (int vk = 0; vk < 256; vk++)
        if (g_keyHeld[vk]) { SendKey(vk, g_keyScan[vk], g_keyExt[vk] != 0, true); g_keyHeld[vk] = false; }
    for (int b = 1; b < 6; b++)
        if (g_btnHeld[b]) { SendButton(b, true, false, 0, 0); g_btnHeld[b] = false; }
}

DWORD WINAPI PlayThread(void* param) {
    PlayJob* job = static_cast<PlayJob*>(param);
    QueryPerformanceFrequency(&g_freq);
    timeBeginPeriod(1);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    g_timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!g_timer) g_timer = CreateWaitableTimerW(nullptr, TRUE, nullptr);
    memset(g_keyHeld, 0, sizeof(g_keyHeld));
    memset(g_btnHeld, 0, sizeof(g_btnHeld));

    const bool abs = job->mouseMode == MOUSE_ABSOLUTE;
    const double speed = std::clamp(job->speed, 0.1, 100.0);
    const int64_t startTick = (int64_t)GetTickCount64();
    bool stopped = false;
    int loop = 0;

    while (job->continuous || loop < job->repeat) {
        ReadScreen();
        const int64_t loopStart = Qpc();
        const int64_t loopStartMs = (int64_t)GetTickCount64();
        for (const Ev& e : job->macro.events) {
            if (!WaitUntil(loopStart + UsToTicks((double)e.t / speed))) { stopped = true; break; }
            Dispatch(e, abs);
        }
        if (!stopped && !WaitUntil(loopStart + UsToTicks((double)job->macro.durationUs / speed))) stopped = true;
        if (stopped) break;
        ReleaseAll();
        loop++;
        g_play.loopsDone = loop;
        PostMessageW(g_hMain, WM_APP_PLAYTICK, (WPARAM)loop, 0);

        LoopReport r;
        r.loop = loop;
        r.totalLoops = job->continuous ? 0 : job->repeat;
        r.elapsedMs = (int64_t)GetTickCount64() - startTick;
        r.loopMs = (int64_t)GetTickCount64() - loopStartMs;
        r.speed = speed;
        r.events = job->macro.events.size();
        r.macroName = job->name;
        r.kind = 0;
        WebhookOnLoop(r);

        bool more = job->continuous || loop < job->repeat;
        if (more && job->loopDelayMs > 0 &&
            !WaitUntil(Qpc() + UsToTicks((double)job->loopDelayMs * 1000.0))) { stopped = true; break; }
    }

    ReleaseAll();
    if (g_timer) { CloseHandle(g_timer); g_timer = nullptr; }
    timeEndPeriod(1);

    LoopReport r;
    r.loop = loop;
    r.totalLoops = job->continuous ? 0 : job->repeat;
    r.elapsedMs = (int64_t)GetTickCount64() - startTick;
    r.speed = speed;
    r.events = job->macro.events.size();
    r.macroName = job->name;
    r.kind = stopped ? 2 : 1;
    WebhookOnLoop(r);

    delete job;
    g_running = false;
    PostMessageW(g_hMain, WM_APP_PLAYDONE, stopped ? 1 : 0, 0);
    return 0;
}

} // namespace

void PlayBegin() {
    PlayJoin();
    PlayJob* job = new PlayJob;
    job->macro = g_macro;
    job->speed = g_set.speed;
    job->continuous = g_set.continuous;
    job->repeat = std::max(1, g_set.repeatCount);
    job->loopDelayMs = std::max(0, g_set.loopDelayMs);
    job->mouseMode = g_set.mouseMode;
    job->name = g_macroName;
    g_stopReq = false;
    g_running = true;
    g_play.loopsDone = 0;
    g_play.startTick = (int64_t)GetTickCount64();
    g_thread = CreateThread(nullptr, 0, PlayThread, job, 0, nullptr);
    if (!g_thread) { delete job; g_running = false; PostMessageW(g_hMain, WM_APP_PLAYDONE, 1, 0); }
}

void PlayStop() { g_stopReq = true; }

void PlayJoin() {
    if (!g_thread) return;
    g_stopReq = true;
    WaitForSingleObject(g_thread, 5000);
    CloseHandle(g_thread);
    g_thread = nullptr;
}

bool IsPlaying() { return g_running.load(); }
