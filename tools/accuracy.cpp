// Test tool: measures Echo's playback timing and cursor position accuracy.
// Writes a mouse-move-only macro, runs "Echo.exe --play", and logs what actually arrives
// through a low-level mouse hook. Only moves the cursor (no clicks or keys), then puts it back.
// Usage: accuracy.exe <path to Echo.exe> <temp .echo path>
#include <windows.h>
#include <cstdio>
#include <cstdint>
#include <vector>
#include <cmath>
#include <algorithm>

#pragma pack(push, 1)
struct Ev { int64_t t; uint16_t type, flags; int32_t a, b, c; };
struct Hdr { char magic[4]; uint32_t version; int64_t dur; uint64_t count; };
#pragma pack(pop)

struct Got { int64_t qpc; POINT pt; };
static std::vector<Got> g_got;
static LARGE_INTEGER g_freq;

static LRESULT CALLBACK Hook(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION && wp == WM_MOUSEMOVE) {
        auto* m = reinterpret_cast<MSLLHOOKSTRUCT*>(lp);
        if (m->flags & LLMHF_INJECTED) { LARGE_INTEGER t; QueryPerformanceCounter(&t); g_got.push_back({ t.QuadPart, m->pt }); }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 3) return 1;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    QueryPerformanceFrequency(&g_freq);
    POINT orig; GetCursorPos(&orig);

    // 300 moves, 3.7 ms apart (deliberately not a multiple of 1 ms), across the primary screen.
    const int N = 300;
    const int64_t stepUs = 3700;
    int w = GetSystemMetrics(SM_CXSCREEN), h = GetSystemMetrics(SM_CYSCREEN);
    std::vector<Ev> ev;
    for (int i = 0; i < N; i++) {
        int x = 50 + (i * 7) % (w - 100), y = 80 + (i * 13) % (h - 160);
        ev.push_back({ i * stepUs, 3, 0, x, y, 0 });
    }
    Hdr hd{ { 'E', 'C', 'H', 'O' }, 1, (N - 1) * stepUs, (uint64_t)N };
    FILE* f = _wfopen(argv[2], L"wb");
    if (!f) return 1;
    fwrite(&hd, sizeof(hd), 1, f);
    fwrite(ev.data(), sizeof(Ev), ev.size(), f);
    fclose(f);

    HHOOK hook = SetWindowsHookExW(WH_MOUSE_LL, Hook, GetModuleHandleW(nullptr), 0);
    wchar_t cmd[2048];
    swprintf(cmd, 2048, L"\"%s\" --play \"%s\"", argv[1], argv[2]);
    STARTUPINFOW si{ sizeof(si) };
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return 1;
    for (;;) {
        DWORD r = MsgWaitForMultipleObjects(1, &pi.hProcess, FALSE, 15000, QS_ALLINPUT);
        if (r != WAIT_OBJECT_0 + 1) break;
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
    }
    UnhookWindowsHookEx(hook);
    SetCursorPos(orig.x, orig.y);
    DWORD code = 0; GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);

    printf("Echo exit code: %lu\n", code);
    printf("Moves sent: %d, moves received: %zu\n", N, g_got.size());
    if (g_got.size() != (size_t)N) return 3;
    int posWrong = 0;
    std::vector<double> err;
    for (int i = 0; i < N; i++) {
        if (g_got[i].pt.x != ev[i].a || g_got[i].pt.y != ev[i].b) {
            if (posWrong < 5) printf("  position %d: wanted %d,%d got %ld,%ld\n", i, ev[i].a, ev[i].b, g_got[i].pt.x, g_got[i].pt.y);
            posWrong++;
        }
        double gotUs = (double)(g_got[i].qpc - g_got[0].qpc) * 1e6 / g_freq.QuadPart;
        err.push_back(gotUs - (double)(ev[i].t - ev[0].t));
    }
    std::vector<double> a;
    for (double e : err) a.push_back(std::fabs(e));
    std::sort(a.begin(), a.end());
    double mean = 0; for (double e : a) mean += e; mean /= a.size();
    printf("Wrong positions: %d of %d\n", posWrong, N);
    printf("Timing error vs recording: mean %.0f us, median %.0f us, 99th %.0f us, max %.0f us\n",
           mean, a[a.size() / 2], a[(size_t)(a.size() * 0.99)], a.back());
    return 0;
}
