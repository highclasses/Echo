// Echo - accurate macro recorder
// Shared types, settings and cross-module declarations.
#pragma once

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <string>
#include <vector>
#include <atomic>
#include <mutex>
#include <cstdint>
#include <algorithm>

// ---------------------------------------------------------------------------
// Macro events
// ---------------------------------------------------------------------------
enum EvType : uint16_t {
    EV_KEYDOWN = 1,  // a = vk, b = scan code, flags = 1 if extended key
    EV_KEYUP   = 2,
    EV_MOVEABS = 3,  // a, b = screen pixel position
    EV_MOVEREL = 4,  // a, b = raw mouse delta (for games that lock the cursor)
    EV_BTNDOWN = 5,  // flags = button (1 L, 2 R, 3 M, 4 X1, 5 X2), a, b = position
    EV_BTNUP   = 6,
    EV_WHEEL   = 7,  // c = wheel delta, a, b = position
    EV_HWHEEL  = 8,
};

#pragma pack(push, 1)
struct Ev {
    int64_t  t;      // microseconds from the start of the recording
    uint16_t type;
    uint16_t flags;
    int32_t  a;
    int32_t  b;
    int32_t  c;
};
#pragma pack(pop)
static_assert(sizeof(Ev) == 24, "Ev layout is part of the file format");

struct Macro {
    std::vector<Ev> events;
    int64_t durationUs = 0;   // total length including idle time at the end
};

// ---------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------
struct Hotkey {
    UINT vk = 0;     // 0 = not set
    UINT mods = 0;   // MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_WIN
};

enum MouseMode { MOUSE_ABSOLUTE = 0, MOUSE_RELATIVE = 1 };
enum CaptureMode { CAPTURE_FFMPEG = 0, CAPTURE_BUILTIN = 1 };

struct Settings {
    // Playback
    double speed = 1.0;
    bool   continuous = false;
    int    repeatCount = 1;
    int    loopDelayMs = 0;
    int    mouseMode = MOUSE_ABSOLUTE;
    // Recording
    bool   recordMoves = true;
    // Window / safety
    bool   alwaysOnTop = true;
    bool   escStops = true;
    bool   listenInjected = false;   // also record / react to input sent by software (macros, Echo's own playback)
    // Hotkeys
    Hotkey hkRecord{ VK_F9, 0 };
    Hotkey hkPlay{ VK_F10, 0 };
    Hotkey hkScript{ VK_F8, 0 };
    // Scripts
    std::wstring scriptPath;       // empty = scripts\Token.steps
    // Webhook
    bool   whEnabled = false;
    std::wstring whUrl;
    int    whEveryN = 1;
    std::wstring whNote;
    bool   whHalfSize = false;
    bool   whPing = false;         // send a message when playback finishes or stops
    int    captureMode = CAPTURE_FFMPEG;
    std::wstring ffmpegPath;       // empty = auto-detect
    // Window position
    int    winX = CW_USEDEFAULT;
    int    winY = CW_USEDEFAULT;
};

extern Settings g_set;
extern std::mutex g_setMutex;   // guards string fields read from worker threads

std::wstring SettingsToText(const Settings& s, bool includeWebhook, bool includeWindow);
void SettingsFromText(Settings& s, const std::wstring& text);
bool LoadSettingsFile(Settings& s, const std::wstring& path);
bool SaveSettingsFile(const Settings& s, const std::wstring& path);
void SaveAppSettings();          // writes echo.ini next to the exe
std::wstring HotkeyToText(const Hotkey& h);

// ---------------------------------------------------------------------------
// App state shared between threads
// ---------------------------------------------------------------------------
enum AppState { ST_IDLE = 0, ST_RECORDING = 1, ST_PLAYING = 2, ST_SCRIPT = 3 };
extern std::atomic<int> g_state;
extern Macro g_macro;                 // current macro (UI thread owns it while idle)
extern std::wstring g_macroName;      // file name shown in the UI / webhook
extern std::wstring g_exeDir;
extern std::wstring g_exePath;
extern HWND g_hMain;
extern HWND g_hSettings;
extern bool g_compiledMode;           // running as a compiled stand-alone macro

// Window messages posted to the main window
#define WM_APP_HOTKEY      (WM_APP + 1)   // wParam: 1 record, 2 play, 3 emergency stop
#define WM_APP_RECDONE     (WM_APP + 2)
#define WM_APP_PLAYDONE    (WM_APP + 3)
#define WM_APP_PLAYTICK    (WM_APP + 4)   // wParam: loops done
#define WM_APP_CAPTURED    (WM_APP + 5)   // wParam: vk (0 = cleared, -1 = cancelled), lParam: mods
#define WM_APP_WHSTATUS    (WM_APP + 6)   // lParam: heap std::wstring* (receiver deletes)
#define WM_APP_FFSTATUS    (WM_APP + 7)   // lParam: heap std::wstring* (receiver deletes)
#define WM_APP_SCRIPTSTATUS (WM_APP + 8)  // lParam: heap std::wstring* - current step
#define WM_APP_SCRIPTDONE  (WM_APP + 9)   // wParam: 0 finished, 1 stopped, 2 error; lParam: heap std::wstring*
#define WM_APP_SCRIPTTEST  (WM_APP + 10)  // lParam: heap std::wstring* - "Test images" report

// ---------------------------------------------------------------------------
// Scripts (script.cpp) - step macros that find pictures on screen
// ---------------------------------------------------------------------------
bool ScriptStart(const std::wstring& path, std::wstring& err);
void ScriptStop();
void ScriptJoin();
void ScriptTestImagesAsync(const std::wstring& path);
std::wstring ScriptDefaultPath();     // the chosen script, or scripts\Token.steps

// ---------------------------------------------------------------------------
// Input thread (input.cpp)
// ---------------------------------------------------------------------------
bool InputStart();
void InputStop();
void RecordBegin();                      // starts recording into the recorder buffer
void RecordEnd(RECT ignoreRect, Macro& out);   // stops and hands back the cleaned recording
void HotkeyCaptureBegin(int id);         // next key combo goes to settings (id 1 or 2)
void HotkeyCaptureCancel();
int  RecordedEventCount();

// ---------------------------------------------------------------------------
// Playback (player.cpp)
// ---------------------------------------------------------------------------
struct PlayStats {
    std::atomic<int>     loopsDone{ 0 };
    std::atomic<int64_t> startTick{ 0 };   // GetTickCount64 at playback start
};
extern PlayStats g_play;
void PlayBegin();     // uses g_macro and g_set
void PlayStop();      // asks the playback thread to stop (async)
void PlayJoin();
bool IsPlaying();

// ---------------------------------------------------------------------------
// Macro files (macro.cpp)
// ---------------------------------------------------------------------------
bool SaveMacroFile(const Macro& m, const std::wstring& path);
bool LoadMacroFile(Macro& m, const std::wstring& path);
bool CompileMacroExe(const Macro& m, const Settings& s, const std::wstring& outPath, std::wstring& err);
bool LoadEmbeddedMacro(Macro& m, Settings& s);   // true if this exe carries a macro

// ---------------------------------------------------------------------------
// Webhook (webhook.cpp)
// ---------------------------------------------------------------------------
struct LoopReport {
    int loop = 0;
    int totalLoops = 0;      // 0 = continuous
    int64_t elapsedMs = 0;
    int64_t loopMs = 0;
    double speed = 1.0;
    size_t events = 0;
    std::wstring macroName;
    int kind = 0;            // 0 loop finished, 1 playback finished, 2 playback stopped, 3 test,
                             // 4 message from a script, 5 script finished or stopped
    std::wstring text;       // kinds 4 and 5
};
void WebhookOnLoop(const LoopReport& r);   // decides whether to send, runs async
void WebhookSendTest();
// From a step script: a "webhook" step or rule (final = the script ended; needs finish pings on).
// False (with why) if it wasn't sent.
bool WebhookScript(const std::wstring& macroName, const std::wstring& text, int64_t elapsedMs, bool final, std::wstring& why);
std::wstring FindFfmpeg();                 // empty if not found
void FfmpegDownloadAsync();
bool FfmpegDownloading();

// ---------------------------------------------------------------------------
// UI (ui.cpp)
// ---------------------------------------------------------------------------
bool UiCreateMain(HINSTANCE hInst, int nCmdShow);
void UiOpenSettings();
void UiApplyTopmost();
void UiRefresh();
void UiOpenFile(const std::wstring& path);

// ---------------------------------------------------------------------------
// Custom macros (macros.cpp): customMacros\<Name>\ holds <Name>.steps and its pictures
// ---------------------------------------------------------------------------
std::wstring MacrosDir();
bool MacroIsCustom(const std::wstring& scriptPath);     // inside customMacros\<Name>\ ?
bool MacroHasSteps(const std::wstring& scriptPath, bool alsoPictures);   // step1: in the script (or numbered pictures)
bool MacroCreate(const std::wstring& name, std::wstring& scriptPath, std::wstring& msg);
// Writes the script from the picture names: always the rules, the steps too when steps is true.
bool MacroBuild(const std::wstring& scriptPath, bool steps, std::wstring& msg);
void TeachBegin();                                      // start cropping clicks (call before RecordBegin)
void TeachCancel();
bool TeachFinish(const std::wstring& scriptPath, const Macro& m, std::wstring& msg);
extern void (*g_recClickHook)(int x, int y, int btn, int64_t tUs);   // called by the mouse hook while recording

// ---------------------------------------------------------------------------
// Auto-updater (update.cpp)
// ---------------------------------------------------------------------------
void UpdateCleanup();                    // deletes Echo.exe.old left by the last update
bool UpdateAtStartup(HINSTANCE hInst);   // checks GitHub as Echo opens; true = updated and relaunched, so exit

// Helpers
std::wstring FormatDuration(int64_t ms);
std::string  ToUtf8(const std::wstring& w);
std::wstring FromUtf8(const std::string& s);
