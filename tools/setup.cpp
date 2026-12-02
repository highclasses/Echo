// Echo - installer (EchoSetup.exe).
//
// Carries Echo.exe, README.md and scripts\Token.steps as resources (see res\setup.rc) and installs
// them for the current user, no admin needed:
//   %LOCALAPPDATA%\Programs\Echo\  Echo.exe, README.md, Uninstall.exe,
//                                  scripts\Token.steps (kept if it already exists),
//                                  customMacros\tokenResources\ (empty, for your pictures)
// plus Start menu and (optionally) desktop shortcuts and an entry in Settings > Apps.
// Running it again updates Echo and keeps your macros, scripts, pictures and settings.
// "Uninstall.exe --uninstall" (what Settings > Apps runs) removes it again.
#include "../src/gdip.h"
#include "../src/version.h"
#include <shlobj.h>
#include <shobjidl.h>
#include <dwmapi.h>
#include <shellapi.h>

using namespace Gdiplus;

namespace {

const uint32_t kBg = 0x141519, kPanel = 0x1E2026, kPanelHi = 0x272A31, kBorder = 0x33363F;
const uint32_t kText = 0xE8E9EE, kText2 = 0x9DA1AB, kText3 = 0x5C606A;
const uint32_t kAccent = 0x8B7CFF, kAccentHi = 0x9F93FF, kRed = 0xFF4D5E, kGreen = 0x3DDC84;
const wchar_t* kUninstKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Echo";

Color C(uint32_t rgb, BYTE a = 255) { return Color(a, (rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255); }
COLORREF CR(uint32_t rgb) { return RGB((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255); }

void FillRound(Graphics& g, RectF r, float rad, uint32_t rgb) {
    GraphicsPath p;
    float d = std::min(rad * 2, std::min(r.Width, r.Height));
    p.AddArc(r.X, r.Y, d, d, 180, 90);
    p.AddArc(r.X + r.Width - d, r.Y, d, d, 270, 90);
    p.AddArc(r.X + r.Width - d, r.Y + r.Height - d, d, d, 0, 90);
    p.AddArc(r.X, r.Y + r.Height - d, d, d, 90, 90);
    p.CloseFigure();
    SolidBrush b(C(rgb));
    g.FillPath(&b, &p);
}
void Text(Graphics& g, const std::wstring& s, RectF r, float px, uint32_t rgb, StringAlignment h = StringAlignmentNear,
          bool bold = false, bool wrap = false, StringAlignment v = StringAlignmentCenter) {
    FontFamily fam(L"Segoe UI");
    Font f(&fam, px, bold ? FontStyleBold : FontStyleRegular, UnitPixel);
    StringFormat sf;
    sf.SetAlignment(h);
    sf.SetLineAlignment(v);
    sf.SetTrimming(wrap ? StringTrimmingEllipsisWord : StringTrimmingEllipsisPath);
    if (!wrap) sf.SetFormatFlags(StringFormatFlagsNoWrap);
    SolidBrush b(C(rgb));
    g.DrawString(s.c_str(), -1, &f, r, &sf, &b);
}

// --- Files ------------------------------------------------------------------------
std::wstring KnownFolder(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    std::wstring s;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_CREATE, nullptr, &p))) s = p;
    CoTaskMemFree(p);
    return s;
}
std::wstring InstallDir() { return KnownFolder(FOLDERID_UserProgramFiles) + L"\\Echo"; }
std::wstring StartMenuLink() { return KnownFolder(FOLDERID_Programs) + L"\\Echo.lnk"; }
std::wstring DesktopLink() { return KnownFolder(FOLDERID_Desktop) + L"\\Echo.lnk"; }

bool Exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

bool WriteResource(int id, const std::wstring& path) {
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(id), RT_RCDATA);
    HGLOBAL g = r ? LoadResource(nullptr, r) : nullptr;
    const void* data = g ? LockResource(g) : nullptr;
    DWORD size = r ? SizeofResource(nullptr, r) : 0;
    if (!data || !size) return false;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD put = 0;
    bool ok = WriteFile(f, data, size, &put, nullptr) && put == size;
    CloseHandle(f);
    return ok;
}

bool MakeShortcut(const std::wstring& link, const std::wstring& target, const std::wstring& dir) {
    IShellLinkW* sl = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&sl)))) return false;
    sl->SetPath(target.c_str());
    sl->SetWorkingDirectory(dir.c_str());
    sl->SetIconLocation(target.c_str(), 0);
    sl->SetDescription(L"Echo macro recorder");
    IPersistFile* pf = nullptr;
    bool ok = SUCCEEDED(sl->QueryInterface(IID_PPV_ARGS(&pf))) && SUCCEEDED(pf->Save(link.c_str(), TRUE));
    if (pf) pf->Release();
    sl->Release();
    return ok;
}

void RegStr(HKEY k, const wchar_t* name, const std::wstring& v) {
    RegSetValueExW(k, name, 0, REG_SZ, (const BYTE*)v.c_str(), (DWORD)((v.size() + 1) * sizeof(wchar_t)));
}
void RegDword(HKEY k, const wchar_t* name, DWORD v) { RegSetValueExW(k, name, 0, REG_DWORD, (const BYTE*)&v, sizeof(v)); }

// Closes a running Echo (it saves its settings on close). False if it's still running.
bool CloseEcho() {
    for (int i = 0; i < 50; i++) {
        HANDLE m = OpenMutexW(SYNCHRONIZE, FALSE, L"Local\\EchoMacroRecorder");
        if (!m) return true;
        CloseHandle(m);
        if (HWND w = FindWindowW(L"EchoMain", nullptr)) PostMessageW(w, WM_CLOSE, 0, 0);
        Sleep(100);
    }
    return false;
}

bool Install(bool desktop, std::wstring& err) {
    std::wstring dir = InstallDir();
    if (dir.size() < 6) { err = L"Couldn't find your AppData folder."; return false; }
    if (!CloseEcho()) { err = L"Echo is still running. Close it and try again."; return false; }

    SHCreateDirectoryExW(nullptr, (dir + L"\\scripts").c_str(), nullptr);
    SHCreateDirectoryExW(nullptr, (dir + L"\\customMacros\\tokenResources").c_str(), nullptr);
    if (!Exists(dir)) { err = L"Couldn't create " + dir; return false; }

    std::wstring exe = dir + L"\\Echo.exe";
    DeleteFileW((exe + L".old").c_str());
    if (!WriteResource(101, exe)) { err = L"Couldn't write Echo.exe. Is Echo still open?"; return false; }
    WriteResource(102, dir + L"\\README.md");
    if (!Exists(dir + L"\\scripts\\Token.steps")) WriteResource(103, dir + L"\\scripts\\Token.steps");   // keep their edits

    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring uninst = dir + L"\\Uninstall.exe";
    if (_wcsicmp(self, uninst.c_str()) != 0) CopyFileW(self, uninst.c_str(), FALSE);

    MakeShortcut(StartMenuLink(), exe, dir);
    if (desktop) MakeShortcut(DesktopLink(), exe, dir);
    else DeleteFileW(DesktopLink().c_str());

    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kUninstKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) == ERROR_SUCCESS) {
        RegStr(k, L"DisplayName", L"Echo");
        RegStr(k, L"DisplayVersion", L"" ECHO_VERSION);
        RegStr(k, L"Publisher", L"Echo");
        RegStr(k, L"DisplayIcon", exe);
        RegStr(k, L"InstallLocation", dir);
        RegStr(k, L"UninstallString", L"\"" + uninst + L"\" --uninstall");
        RegStr(k, L"URLInfoAbout", L"https://github.com/" L"" ECHO_REPO);
        RegDword(k, L"NoModify", 1);
        RegDword(k, L"NoRepair", 1);
        RegDword(k, L"EstimatedSize", 1024);
        RegCloseKey(k);
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return true;
}

int Uninstall() {
    std::wstring dir = InstallDir();
    if (MessageBoxW(nullptr, L"Uninstall Echo?", L"Echo", MB_YESNO | MB_ICONQUESTION) != IDYES) return 0;
    if (!CloseEcho()) { MessageBoxW(nullptr, L"Echo is still running. Close it and try again.", L"Echo", MB_ICONWARNING); return 1; }
    bool all = MessageBoxW(nullptr, (L"Also delete your macros, scripts, pictures and settings?\n\n" + dir +
                                    L"\n\nChoose No to keep them.").c_str(), L"Echo", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES;

    DeleteFileW(StartMenuLink().c_str());
    DeleteFileW(DesktopLink().c_str());
    RegDeleteKeyW(HKEY_CURRENT_USER, kUninstKey);
    for (const wchar_t* f : { L"\\Echo.exe", L"\\Echo.exe.old", L"\\Echo.exe.new", L"\\README.md" }) DeleteFileW((dir + f).c_str());

    // This program is running from the folder, so a short-lived cmd removes it (and the folder) after we exit.
    std::wstring cmd = L"cmd.exe /c ping -n 3 127.0.0.1 >nul & del /f /q \"" + dir + L"\\Uninstall.exe\" & " +
                       (all ? L"rmdir /s /q \"" + dir + L"\"" : L"rmdir \"" + dir + L"\"");
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    STARTUPINFOW si{ sizeof(si) };
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, tmp, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    MessageBoxW(nullptr, all ? L"Echo was removed." : L"Echo was removed. Your macros, scripts and pictures are still in the Echo folder.",
                L"Echo", MB_ICONINFORMATION);
    return 0;
}

// ===================================================================================
// Installer window
// ===================================================================================
enum State { S_READY, S_DONE, S_FAILED };
enum Btn { B_NONE, B_SECONDARY, B_PRIMARY, B_DESKTOP };

struct Ui {
    HWND hwnd = nullptr;
    int dpi = 96;
    State state = S_READY;
    Btn hover = B_NONE, pressed = B_NONE;
    bool desktop = true, upgrade = false;
    std::wstring err;
} g_ui;

const int kW = 460, kH = 300;
float Sc(float v) { return v * g_ui.dpi / 96.0f; }
RectF R(float x, float y, float w, float h) { return RectF(Sc(x), Sc(y), Sc(w), Sc(h)); }
RectF BtnRect(Btn b) {
    if (b == B_PRIMARY) return R(kW - 24 - 136, kH - 24 - 38, 136, 38);
    if (b == B_SECONDARY) return R(kW - 24 - 136 - 10 - 96, kH - 24 - 38, 96, 38);
    return R(24, kH - 24 - 38, 170, 38);   // desktop shortcut checkbox row
}

void Paint(HDC hdc) {
    RECT rc; GetClientRect(g_ui.hwnd, &rc);
    Bitmap buf(rc.right, rc.bottom, PixelFormat32bppARGB);
    Graphics g(&buf);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
    g.Clear(C(kBg));

    DrawLogo(g, Sc(24), Sc(24), Sc(52), true);
    std::wstring title = g_ui.state == S_DONE ? L"Echo is installed" : g_ui.state == S_FAILED ? L"Couldn't install Echo"
                       : g_ui.upgrade ? L"Update Echo" : L"Install Echo";
    Text(g, title, R(92, 24, kW - 116, 30), Sc(20), kText, StringAlignmentNear, true);
    Text(g, L"Macro recorder  ·  v" L"" ECHO_VERSION, R(92, 54, kW - 116, 22), Sc(13), kText2);

    RectF box = R(24, 96, kW - 48, 128);
    FillRound(g, box, Sc(10), kPanel);
    if (g_ui.state == S_FAILED) {
        Text(g, g_ui.err, R(40, 108, kW - 80, 104), Sc(13), kRed, StringAlignmentNear, false, true, StringAlignmentNear);
    } else {
        Text(g, L"INSTALLS TO", R(40, 106, 200, 18), Sc(10.5f), kText3, StringAlignmentNear, true);
        Text(g, InstallDir(), R(40, 124, kW - 80, 20), Sc(12.5f), kText);
        std::wstring info = g_ui.state == S_DONE
            ? L"Find Echo in the Start menu" + std::wstring(g_ui.desktop ? L" or on your desktop" : L"") +
              L". Put picture folders in customMacros. Echo checks for updates each time it opens."
            : g_ui.upgrade
            ? L"Updates Echo. Your macros, scripts, pictures and settings are kept."
            : L"No admin needed. Adds Echo to the Start menu, makes a customMacros folder for your pictures, "
              L"and Echo keeps itself up to date.";
        Text(g, info, R(40, 152, kW - 80, 64), Sc(12.5f), kText2, StringAlignmentNear, false, true, StringAlignmentNear);
    }

    if (g_ui.state == S_READY) {   // desktop shortcut checkbox
        RectF row = BtnRect(B_DESKTOP);
        RectF cb(row.X, row.Y + (row.Height - Sc(18)) / 2, Sc(18), Sc(18));
        FillRound(g, cb, Sc(5), g_ui.desktop ? kAccent : (g_ui.hover == B_DESKTOP ? kPanelHi : kPanel));
        if (!g_ui.desktop) { Pen p(C(kBorder), Sc(1.2f)); g.DrawRectangle(&p, cb.X + Sc(0.5f), cb.Y + Sc(0.5f), cb.Width - Sc(1), cb.Height - Sc(1)); }
        else {
            Pen p(C(0xFFFFFF), Sc(2)); p.SetStartCap(LineCapRound); p.SetEndCap(LineCapRound); p.SetLineJoin(LineJoinRound);
            PointF t[] = { { cb.X + Sc(4.5f), cb.Y + Sc(9.5f) }, { cb.X + Sc(7.8f), cb.Y + Sc(12.8f) }, { cb.X + Sc(13.5f), cb.Y + Sc(5.5f) } };
            g.DrawLines(&p, t, 3);
        }
        Text(g, L"Desktop shortcut", RectF(cb.X + Sc(26), row.Y, row.Width - Sc(26), row.Height), Sc(13), kText);
    }

    RectF sec = BtnRect(B_SECONDARY), pri = BtnRect(B_PRIMARY);
    const wchar_t* secText = g_ui.state == S_READY ? L"Cancel" : L"Close";
    const wchar_t* priText = g_ui.state == S_DONE ? L"Open Echo" : g_ui.state == S_FAILED ? L"Try again" : g_ui.upgrade ? L"Update" : L"Install";
    FillRound(g, sec, Sc(9), g_ui.hover == B_SECONDARY ? kPanelHi : kPanel);
    Text(g, secText, sec, Sc(13.5f), kText, StringAlignmentCenter, true);
    FillRound(g, pri, Sc(9), g_ui.state == S_DONE ? (g_ui.hover == B_PRIMARY ? 0x5BE89C : kGreen) : (g_ui.hover == B_PRIMARY ? kAccentHi : kAccent));
    Text(g, priText, pri, Sc(13.5f), g_ui.state == S_DONE ? 0x0E2A1B : 0xFFFFFF, StringAlignmentCenter, true);

    Graphics screen(hdc);
    screen.DrawImage(&buf, 0, 0);
}

Btn HitTest(int x, int y) {
    for (Btn b : { B_SECONDARY, B_PRIMARY, B_DESKTOP }) {
        if (b == B_DESKTOP && g_ui.state != S_READY) continue;
        RectF r = BtnRect(b);
        if (x >= r.X && x < r.X + r.Width && y >= r.Y && y < r.Y + r.Height) return b;
    }
    return B_NONE;
}

void Primary(HWND h) {
    if (g_ui.state == S_DONE) {
        std::wstring dir = InstallDir();
        ShellExecuteW(nullptr, L"open", (dir + L"\\Echo.exe").c_str(), nullptr, dir.c_str(), SW_SHOWNORMAL);
        DestroyWindow(h);
        return;
    }
    SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    g_ui.state = Install(g_ui.desktop, g_ui.err) ? S_DONE : S_FAILED;
    InvalidateRect(h, nullptr, FALSE);
}

LRESULT CALLBACK WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: { PAINTSTRUCT ps; HDC hdc = BeginPaint(h, &ps); Paint(hdc); EndPaint(h, &ps); return 0; }
    case WM_MOUSEMOVE: {
        Btn b = HitTest((short)LOWORD(lp), (short)HIWORD(lp));
        if (b != g_ui.hover) { g_ui.hover = b; InvalidateRect(h, nullptr, FALSE); }
        TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, h, 0 };
        TrackMouseEvent(&tme);
        SetCursor(LoadCursorW(nullptr, b ? IDC_HAND : IDC_ARROW));
        return 0;
    }
    case WM_MOUSELEAVE: if (g_ui.hover) { g_ui.hover = B_NONE; InvalidateRect(h, nullptr, FALSE); } return 0;
    case WM_SETCURSOR: if (LOWORD(lp) == HTCLIENT) return TRUE; break;
    case WM_LBUTTONDOWN: g_ui.pressed = HitTest((short)LOWORD(lp), (short)HIWORD(lp)); return 0;
    case WM_LBUTTONUP: {
        Btn b = HitTest((short)LOWORD(lp), (short)HIWORD(lp));
        if (b && b == g_ui.pressed) {
            if (b == B_SECONDARY) DestroyWindow(h);
            else if (b == B_DESKTOP) { g_ui.desktop = !g_ui.desktop; InvalidateRect(h, nullptr, FALSE); }
            else Primary(h);
        }
        g_ui.pressed = B_NONE;
        return 0;
    }
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) DestroyWindow(h);
        else if (wp == VK_RETURN) Primary(h);
        return 0;
    case WM_DPICHANGED: {   // moved to a monitor with different scaling
        g_ui.dpi = HIWORD(wp);
        const RECT* s = reinterpret_cast<const RECT*>(lp);
        SetWindowPos(h, nullptr, s->left, s->top, s->right - s->left, s->bottom - s->top, SWP_NOZORDER | SWP_NOACTIVATE);
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// Centres a window on the monitor the mouse is on.
void CenterOnScreen(HWND h) {
    POINT pt{};
    GetCursorPos(&pt);
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY), &mi);
    RECT r; GetWindowRect(h, &r);
    int w = r.right - r.left, hgt = r.bottom - r.top;
    SetWindowPos(h, nullptr, mi.rcWork.left + (mi.rcWork.right - mi.rcWork.left - w) / 2,
                 mi.rcWork.top + (mi.rcWork.bottom - mi.rcWork.top - hgt) / 2, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool uninstall = argv && argc > 1 && _wcsicmp(argv[1], L"--uninstall") == 0;
    if (argv) LocalFree(argv);
    if (uninstall) { int r = Uninstall(); CoUninitialize(); return r; }

    ULONG_PTR tok = 0;
    GdiplusStartupInput gin;
    GdiplusStartup(&tok, &gin, nullptr);

    g_ui.dpi = (int)GetDpiForSystem();
    g_ui.upgrade = Exists(InstallDir() + L"\\Echo.exe");
    g_ui.desktop = !g_ui.upgrade || Exists(DesktopLink());

    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(1));
    wc.hbrBackground = CreateSolidBrush(CR(kBg));
    wc.lpszClassName = L"EchoSetup";
    RegisterClassExW(&wc);

    DWORD style = WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT r{ 0, 0, MulDiv(kW, g_ui.dpi, 96), MulDiv(kH, g_ui.dpi, 96) };
    AdjustWindowRectExForDpi(&r, style, FALSE, 0, g_ui.dpi);
    HWND h = CreateWindowExW(0, wc.lpszClassName, L"Echo setup", style, 0, 0, r.right - r.left, r.bottom - r.top,
                             nullptr, nullptr, hInst, nullptr);
    if (!h) return 1;
    g_ui.hwnd = h;
    BOOL dark = TRUE;
    DwmSetWindowAttribute(h, 20, &dark, sizeof(dark));
    COLORREF cap = CR(kBg), txt = CR(kText);
    DwmSetWindowAttribute(h, 35, &cap, sizeof(cap));
    DwmSetWindowAttribute(h, 36, &txt, sizeof(txt));
    CenterOnScreen(h);
    ShowWindow(h, SW_SHOWNORMAL);
    CenterOnScreen(h);   // again, in case showing it moved it

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
    GdiplusShutdown(tok);
    CoUninitialize();
    return 0;
}
