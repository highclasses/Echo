// Echo - input thread: low-level hooks for hotkeys and recording, raw input for mouse deltas.
//
// Recording uses Windows low-level hooks, which report every key and mouse event (TinyTask
// samples on a timer and can miss fast clicks). Each event is timestamped with
// QueryPerformanceCounter, which is accurate to well under a microsecond.
#include "common.h"

namespace {

HANDLE   g_thread = nullptr;
DWORD    g_tid = 0;
HANDLE   g_ready = nullptr;     // signalled when the thread has its message queue + hook
HANDLE   g_ack = nullptr;       // signalled when a start/stop request has been handled
HHOOK    g_kbHook = nullptr;
HHOOK    g_msHook = nullptr;
HWND     g_rawWnd = nullptr;

const UINT TM_REC_START = WM_APP + 100;
const UINT TM_REC_STOP  = WM_APP + 101;
const UINT TM_QUIT      = WM_APP + 102;

bool g_phys[256];               // physical (not injected) key state, input thread only
UINT g_swallowUpVk = 0;         // key whose release we also hide after a hotkey capture

std::atomic<int>  g_captureId{ 0 };
std::atomic<bool> g_recording{ false };

std::mutex        g_recMx;
std::vector<Ev>   g_rec;
LARGE_INTEGER     g_freq{};
LARGE_INTEGER     g_t0{};
bool              g_recKeyDown[256];
bool              g_recBtnDown[6];
bool              g_recMoves = true;
UINT              g_hotkeyVkDown = 0;   // hotkey key that must not be recorded

int64_t NowUs() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    int64_t d = t.QuadPart - g_t0.QuadPart;
    return (d / g_freq.QuadPart) * 1000000 + ((d % g_freq.QuadPart) * 1000000) / g_freq.QuadPart;
}

void Push(uint16_t type, uint16_t flags, int32_t a, int32_t b, int32_t c) {
    Ev e{ NowUs(), type, flags, a, b, c };
    std::lock_guard<std::mutex> lk(g_recMx);
    g_rec.push_back(e);
}

bool IsModifier(UINT vk) {
    switch (vk) {
    case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT:
    case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL:
    case VK_MENU: case VK_LMENU: case VK_RMENU:
    case VK_LWIN: case VK_RWIN:
        return true;
    }
    return false;
}

UINT CurrentMods() {
    UINT m = 0;
    if (g_phys[VK_LCONTROL] || g_phys[VK_RCONTROL]) m |= MOD_CONTROL;
    if (g_phys[VK_LMENU] || g_phys[VK_RMENU]) m |= MOD_ALT;
    if (g_phys[VK_LSHIFT] || g_phys[VK_RSHIFT]) m |= MOD_SHIFT;
    if (g_phys[VK_LWIN] || g_phys[VK_RWIN]) m |= MOD_WIN;
    return m;
}

bool Matches(const Hotkey& h, UINT vk, UINT mods) {
    return h.vk != 0 && h.vk == vk && h.mods == mods;
}

LRESULT CALLBACK KeyboardProc(int code, WPARAM wp, LPARAM lp) {
    if (code != HC_ACTION) return CallNextHookEx(nullptr, code, wp, lp);
    const KBDLLHOOKSTRUCT* k = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lp);
    const bool injected = (k->flags & LLKHF_INJECTED) != 0;
    const bool down = (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN);
    const UINT vk = k->vkCode & 0xFF;

    // Input sent by software (SendInput) is ignored unless "Listen to injected input" is on.
    if (!injected || g_set.listenInjected) {
        const bool wasDown = g_phys[vk];
        g_phys[vk] = down;

        // Settings window is waiting for a hotkey: hand the combo over and hide the key.
        int cap = g_captureId.load();
        if (cap && down && !IsModifier(vk)) {
            g_captureId = 0;
            WPARAM v = (vk == VK_ESCAPE) ? (WPARAM)-1 : (vk == VK_BACK ? 0 : vk);
            PostMessageW(g_hMain, WM_APP_CAPTURED, v, (LPARAM)(CurrentMods() | (cap << 16)));
            g_swallowUpVk = vk;
            return 1;
        }
        if (!down && vk == g_swallowUpVk) { g_swallowUpVk = 0; return 1; }

        bool isHotkey = false;
        if (down && !wasDown) {
            Hotkey rec = g_set.hkRecord, play = g_set.hkPlay, script = g_set.hkScript;
            UINT mods = CurrentMods();
            int st = g_state.load();
            if (Matches(rec, vk, mods)) { PostMessageW(g_hMain, WM_APP_HOTKEY, 1, 0); isHotkey = true; }
            else if (Matches(play, vk, mods)) { PostMessageW(g_hMain, WM_APP_HOTKEY, 2, 0); isHotkey = true; }
            else if (Matches(script, vk, mods)) { PostMessageW(g_hMain, WM_APP_HOTKEY, 4, 0); isHotkey = true; }
            else if (vk == VK_ESCAPE && g_set.escStops && (st == ST_PLAYING || st == ST_SCRIPT))
                PostMessageW(g_hMain, WM_APP_HOTKEY, 3, 0);
        }

        if (g_recording.load()) {
            if (down) {
                if (isHotkey) g_hotkeyVkDown = vk;
                else if (vk != g_hotkeyVkDown) {
                    g_recKeyDown[vk] = true;
                    Push(EV_KEYDOWN, (k->flags & LLKHF_EXTENDED) ? 1 : 0, (int32_t)vk, (int32_t)k->scanCode, 0);
                }
            } else {
                if (vk == g_hotkeyVkDown) g_hotkeyVkDown = 0;
                else if (g_recKeyDown[vk]) {   // ignore releases of keys held before recording began
                    g_recKeyDown[vk] = false;
                    Push(EV_KEYUP, (k->flags & LLKHF_EXTENDED) ? 1 : 0, (int32_t)vk, (int32_t)k->scanCode, 0);
                }
            }
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

LRESULT CALLBACK MouseProc(int code, WPARAM wp, LPARAM lp) {
    if (code != HC_ACTION || !g_recording.load()) return CallNextHookEx(nullptr, code, wp, lp);
    const MSLLHOOKSTRUCT* m = reinterpret_cast<const MSLLHOOKSTRUCT*>(lp);
    if ((m->flags & LLMHF_INJECTED) && !g_set.listenInjected) return CallNextHookEx(nullptr, code, wp, lp);
    const int x = m->pt.x, y = m->pt.y;
    int btn = 0;
    bool isDown = false, isUp = false;
    switch (wp) {
    case WM_MOUSEMOVE:
        if (g_recMoves) Push(EV_MOVEABS, 0, x, y, 0);
        break;
    case WM_LBUTTONDOWN: btn = 1; isDown = true; break;
    case WM_LBUTTONUP:   btn = 1; isUp = true; break;
    case WM_RBUTTONDOWN: btn = 2; isDown = true; break;
    case WM_RBUTTONUP:   btn = 2; isUp = true; break;
    case WM_MBUTTONDOWN: btn = 3; isDown = true; break;
    case WM_MBUTTONUP:   btn = 3; isUp = true; break;
    case WM_XBUTTONDOWN: btn = (HIWORD(m->mouseData) == XBUTTON2) ? 5 : 4; isDown = true; break;
    case WM_XBUTTONUP:   btn = (HIWORD(m->mouseData) == XBUTTON2) ? 5 : 4; isUp = true; break;
    case WM_MOUSEWHEEL:  Push(EV_WHEEL, 0, x, y, (short)HIWORD(m->mouseData)); break;
    case WM_MOUSEHWHEEL: Push(EV_HWHEEL, 0, x, y, (short)HIWORD(m->mouseData)); break;
    }
    if (isDown) {
        if (auto hook = g_recClickHook) hook(x, y, btn, NowUs());   // Teach: crop what's under the click first
        g_recBtnDown[btn] = true;
        Push(EV_BTNDOWN, (uint16_t)btn, x, y, 0);
    }
    if (isUp && g_recBtnDown[btn]) { g_recBtnDown[btn] = false; Push(EV_BTNUP, (uint16_t)btn, x, y, 0); }
    return CallNextHookEx(nullptr, code, wp, lp);
}

LRESULT CALLBACK RawWndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_INPUT && g_recording.load() && g_recMoves) {
        RAWINPUT ri;
        UINT size = sizeof(ri);
        if (GetRawInputData((HRAWINPUT)lp, RID_INPUT, &ri, &size, sizeof(RAWINPUTHEADER)) != (UINT)-1 &&
            ri.header.dwType == RIM_TYPEMOUSE &&
            (ri.header.hDevice != nullptr || g_set.listenInjected) &&           // null device = injected
            !(ri.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) &&
            (ri.data.mouse.lLastX != 0 || ri.data.mouse.lLastY != 0)) {
            Push(EV_MOVEREL, 0, ri.data.mouse.lLastX, ri.data.mouse.lLastY, 0);
        }
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void SetRawInput(bool on) {
    RAWINPUTDEVICE d{};
    d.usUsagePage = 0x01;
    d.usUsage = 0x02;   // mouse
    d.dwFlags = on ? RIDEV_INPUTSINK : RIDEV_REMOVE;
    d.hwndTarget = on ? g_rawWnd : nullptr;
    RegisterRawInputDevices(&d, 1, sizeof(d));
}

DWORD WINAPI InputThread(void*) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    MSG msg;
    PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);   // create the message queue

    WNDCLASSW wc{};
    wc.lpfnWndProc = RawWndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"EchoRawSink";
    RegisterClassW(&wc);
    g_rawWnd = CreateWindowExW(0, wc.lpszClassName, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, wc.hInstance, nullptr);

    g_kbHook = SetWindowsHookExW(WH_KEYBOARD_LL, KeyboardProc, GetModuleHandleW(nullptr), 0);
    SetEvent(g_ready);

    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.hwnd == nullptr) {
            if (msg.message == TM_REC_START) {
                g_msHook = SetWindowsHookExW(WH_MOUSE_LL, MouseProc, GetModuleHandleW(nullptr), 0);
                SetRawInput(true);
                g_recording = true;
                SetEvent(g_ack);
                continue;
            }
            if (msg.message == TM_REC_STOP) {
                g_recording = false;
                SetRawInput(false);
                if (g_msHook) { UnhookWindowsHookEx(g_msHook); g_msHook = nullptr; }
                SetEvent(g_ack);
                continue;
            }
            if (msg.message == TM_QUIT) break;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    g_recording = false;
    if (g_msHook) UnhookWindowsHookEx(g_msHook);
    if (g_kbHook) UnhookWindowsHookEx(g_kbHook);
    if (g_rawWnd) DestroyWindow(g_rawWnd);
    return 0;
}

} // namespace

bool InputStart() {
    QueryPerformanceFrequency(&g_freq);
    g_ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_ack = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_thread = CreateThread(nullptr, 0, InputThread, nullptr, 0, &g_tid);
    if (!g_thread) return false;
    WaitForSingleObject(g_ready, 5000);
    return g_kbHook != nullptr;
}

void InputStop() {
    if (!g_thread) return;
    PostThreadMessageW(g_tid, TM_QUIT, 0, 0);
    WaitForSingleObject(g_thread, 2000);
    CloseHandle(g_thread);
    g_thread = nullptr;
}

void RecordBegin() {
    {
        std::lock_guard<std::mutex> lk(g_recMx);
        g_rec.clear();
        g_rec.reserve(1 << 16);
    }
    memset(g_recKeyDown, 0, sizeof(g_recKeyDown));
    memset(g_recBtnDown, 0, sizeof(g_recBtnDown));
    g_hotkeyVkDown = 0;
    g_recMoves = g_set.recordMoves;
    QueryPerformanceCounter(&g_t0);
    ResetEvent(g_ack);
    PostThreadMessageW(g_tid, TM_REC_START, 0, 0);
    WaitForSingleObject(g_ack, 2000);
}

void RecordEnd(RECT ignoreRect, Macro& out) {
    ResetEvent(g_ack);
    PostThreadMessageW(g_tid, TM_REC_STOP, 0, 0);
    WaitForSingleObject(g_ack, 2000);
    int64_t endUs = NowUs();

    std::vector<Ev> ev;
    {
        std::lock_guard<std::mutex> lk(g_recMx);
        ev.swap(g_rec);
    }

    // 1. Drop a final click on Echo's own Stop button (and anything after it).
    for (size_t i = ev.size(); i-- > 0;) {
        if (ev[i].type == EV_BTNDOWN) {
            POINT p{ ev[i].a, ev[i].b };
            if (PtInRect(&ignoreRect, p)) ev.resize(i);
            break;
        }
    }

    // 2. Remove presses that never got a release (e.g. modifiers held for the stop hotkey),
    //    so playback never leaves a key or button stuck down.
    std::vector<bool> keep(ev.size(), true);
    int keyIdx[256], btnIdx[6];
    for (int& v : keyIdx) v = -1;
    for (int& v : btnIdx) v = -1;
    for (size_t i = 0; i < ev.size(); i++) {
        const Ev& e = ev[i];
        if (e.type == EV_KEYDOWN) { if (keyIdx[e.a & 0xFF] < 0) keyIdx[e.a & 0xFF] = (int)i; }
        else if (e.type == EV_KEYUP) keyIdx[e.a & 0xFF] = -1;
        else if (e.type == EV_BTNDOWN) btnIdx[e.flags % 6] = (int)i;
        else if (e.type == EV_BTNUP) btnIdx[e.flags % 6] = -1;
    }
    for (int v : keyIdx) if (v >= 0) {
        // drop the first unmatched down and every auto-repeat after it
        UINT vk = ev[v].a & 0xFF;
        for (size_t i = v; i < ev.size(); i++) if (ev[i].type == EV_KEYDOWN && (UINT)(ev[i].a & 0xFF) == vk) keep[i] = false;
    }
    for (int v : btnIdx) if (v >= 0) keep[v] = false;

    out.events.clear();
    out.events.reserve(ev.size());
    for (size_t i = 0; i < ev.size(); i++) if (keep[i]) out.events.push_back(ev[i]);

    // 3. Start the macro at its first action instead of after the idle wait.
    int64_t shift = out.events.empty() ? 0 : out.events.front().t;
    for (Ev& e : out.events) e.t -= shift;
    out.durationUs = std::max<int64_t>(endUs - shift, out.events.empty() ? 0 : out.events.back().t);
}

void HotkeyCaptureBegin(int id) { g_captureId = id; }
void HotkeyCaptureCancel() { g_captureId = 0; }

int RecordedEventCount() {
    std::lock_guard<std::mutex> lk(g_recMx);
    return (int)g_rec.size();
}
