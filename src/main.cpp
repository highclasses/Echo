// Echo - entry point.
#include "gdip.h"
#include <shellapi.h>

std::wstring g_exeDir;
std::wstring g_exePath;
bool g_compiledMode = false;

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int nCmdShow) {
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    g_exePath.assign(path, n);
    g_exeDir = g_exePath.substr(0, g_exePath.find_last_of(L'\\'));

    ULONG_PTR gdipToken = 0;
    Gdiplus::GdiplusStartupInput gdipIn;
    Gdiplus::GdiplusStartup(&gdipToken, &gdipIn, nullptr);

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring openArg;
    if (argv && argc > 1) openArg = argv[1];
    // Echo.exe --after-update <pid> : started by the updater; wait for the old copy to close first.
    bool afterUpdate = argv && argc > 2 && _wcsicmp(argv[1], L"--after-update") == 0;
    if (afterUpdate) {
        openArg.clear();
        if (HANDLE old = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)_wtoi(argv[2]))) {
            WaitForSingleObject(old, 15000);
            CloseHandle(old);
        }
    }
    bool playArg = argv && argc > 2 && _wcsicmp(argv[1], L"--play") == 0;
    bool scriptArg = argv && argc > 2 && _wcsicmp(argv[1], L"--script") == 0;
    std::wstring scriptPath = scriptArg ? argv[2] : L"";

    // A compiled macro carries its recording and playback settings inside the exe.
    if (LoadEmbeddedMacro(g_macro, g_set)) {
        g_compiledMode = true;
        g_macroName = g_exePath.substr(g_exePath.find_last_of(L'\\') + 1);
    } else {
        LoadSettingsFile(g_set, g_exeDir + L"\\echo.ini");
        if (playArg) {
            // Echo.exe --play file.echo : play once with the saved settings, no window, then exit.
            if (!LoadMacroFile(g_macro, argv[2])) { LocalFree(argv); return 2; }
            g_compiledMode = true;
            g_macroName = argv[2];
        }
        if (scriptArg) g_compiledMode = true;   // Echo.exe --script file.steps : run it with no window, then exit
    }
    if (argv) LocalFree(argv);

    HANDLE mutex = nullptr;
    if (!g_compiledMode) {
        // One Echo at a time, otherwise two copies would fight over the same hotkeys.
        mutex = CreateMutexW(nullptr, TRUE, L"Local\\EchoMacroRecorder");
        if (GetLastError() == ERROR_ALREADY_EXISTS) {
            HWND other = FindWindowW(L"EchoMain", nullptr);
            if (other) { ShowWindow(other, SW_RESTORE); SetForegroundWindow(other); }
            Gdiplus::GdiplusShutdown(gdipToken);
            return 0;
        }
    }

    // Check for an update only as Echo opens: never while it's running, and not in compiled
    // macros, --play or --script. A second copy never gets here (it just focuses the first).
    if (!g_compiledMode) {
        if (afterUpdate) UpdateCleanup();
        else if (UpdateAtStartup(hInst)) {   // updated: the new Echo is starting
            if (mutex) { ReleaseMutex(mutex); CloseHandle(mutex); }
            Gdiplus::GdiplusShutdown(gdipToken);
            return 0;
        }
    }

    if (!UiCreateMain(hInst, nCmdShow)) return 1;
    if (!InputStart())
        MessageBoxW(g_hMain, L"Echo couldn't install its keyboard hook, so hotkeys and recording won't work.", L"Echo", MB_ICONWARNING);

    if (scriptArg) {
        std::wstring err;
        if (!ScriptStart(scriptPath, err)) {
            MessageBoxW(nullptr, err.c_str(), L"Echo script", MB_ICONWARNING);
            DestroyWindow(g_hMain);
        } else {
            g_state = ST_SCRIPT;
        }
    } else if (g_compiledMode) {
        Sleep(400);   // let the user's hand leave the mouse after double-clicking
        g_state = ST_PLAYING;
        PlayBegin();
    } else if (!openArg.empty()) {
        UiOpenFile(openArg);
    }

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (g_hSettings && msg.message == WM_KEYDOWN && msg.wParam == VK_RETURN && GetParent(msg.hwnd) == g_hSettings) {
            SetFocus(g_hSettings);   // Enter in a text box just confirms it
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    PlayJoin();
    InputStop();
    if (mutex) { ReleaseMutex(mutex); CloseHandle(mutex); }
    Gdiplus::GdiplusShutdown(gdipToken);
    return 0;
}
