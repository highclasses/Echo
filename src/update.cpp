// Echo - auto-updater.
//
// Every time Echo opens (and only then, never while it's running) it asks GitHub for the latest
// release of ECHO_REPO, giving up after a few seconds if the internet is slow. If that release is
// newer than this build and has an Echo.exe attached, an "Update available" window shows the
// version and release notes. "Update now" downloads the new exe with a progress bar, swaps it in
// (Windows lets a running exe be renamed), starts the new Echo and closes this one. The old exe
// is deleted the next time Echo starts. Compiled macros, --play and --script never check.
#include "gdip.h"
#include "version.h"
#include <winhttp.h>
#include <dwmapi.h>
#include <functional>
#include <memory>
#include <cstdio>

using namespace Gdiplus;

namespace {

// --- Theme (same as the main window) ------------------------------------------
const uint32_t kBg = 0x141519, kPanel = 0x1E2026, kPanelHi = 0x272A31;
const uint32_t kText = 0xE8E9EE, kText2 = 0x9DA1AB, kText3 = 0x5C606A;
const uint32_t kAccent = 0x8B7CFF, kAccentHi = 0x9F93FF, kRed = 0xFF4D5E, kGreen = 0x3DDC84;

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
    sf.SetTrimming(wrap ? StringTrimmingEllipsisWord : StringTrimmingEllipsisCharacter);
    if (!wrap) sf.SetFormatFlags(StringFormatFlagsNoWrap);
    SolidBrush b(C(rgb));
    g.DrawString(s.c_str(), -1, &f, r, &sf, &b);
}

// --- Versions -------------------------------------------------------------------
struct Ver { int p[3] = { 0, 0, 0 }; };
Ver ParseVer(const std::string& s) {
    Ver v;
    size_t i = 0;
    while (i < s.size() && !isdigit((unsigned char)s[i])) i++;   // skip a leading "v"
    sscanf(s.c_str() + i, "%d.%d.%d", &v.p[0], &v.p[1], &v.p[2]);
    return v;
}
bool Newer(const Ver& a, const Ver& b) {
    for (int i = 0; i < 3; i++) if (a.p[i] != b.p[i]) return a.p[i] > b.p[i];
    return false;
}

// --- HTTPS ----------------------------------------------------------------------
// GET; follows GitHub's redirect to its download servers. progress(got, total) is optional.
bool HttpGet(const std::wstring& url, std::string& out, size_t maxBytes, int timeoutMs,
             const std::function<void(size_t, size_t)>& progress = nullptr) {
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {}, path[2048] = {};
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc) || uc.nScheme != INTERNET_SCHEME_HTTPS) return false;

    const wchar_t* agent = L"Echo-updater/" L"" ECHO_VERSION;
    HINTERNET s = WinHttpOpen(agent, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) s = WinHttpOpen(agent, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    HINTERNET c = s ? WinHttpConnect(s, host, uc.nPort, 0) : nullptr;
    HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : nullptr;
    bool ok = false;
    if (r) {
        WinHttpSetTimeouts(r, timeoutMs, timeoutMs, timeoutMs, timeoutMs);
        const wchar_t* hdr = L"Accept: application/vnd.github+json, application/octet-stream\r\n";
        if (WinHttpSendRequest(r, hdr, (DWORD)-1, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(r, nullptr)) {
            DWORD code = 0, len = sizeof(code);
            WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &code, &len, WINHTTP_NO_HEADER_INDEX);
            DWORD total = 0; len = sizeof(total);
            WinHttpQueryHeaders(r, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &total, &len, WINHTTP_NO_HEADER_INDEX);
            if (code == 200) {
                ok = true;
                for (;;) {
                    DWORD avail = 0;
                    if (!WinHttpQueryDataAvailable(r, &avail)) { ok = false; break; }
                    if (!avail) break;
                    size_t at = out.size();
                    if (at + avail > maxBytes) { ok = false; break; }
                    out.resize(at + avail);
                    DWORD got = 0;
                    if (!WinHttpReadData(r, &out[at], avail, &got)) { ok = false; break; }
                    out.resize(at + got);
                    if (progress) progress(out.size(), total);
                }
            }
        }
    }
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    if (s) WinHttpCloseHandle(s);
    return ok;
}

// --- GitHub's release JSON ---------------------------------------------------------
// Reads the string value of the first "key" at or after from, undoing JSON escapes.
std::string JsonStr(const std::string& j, const std::string& key, size_t from = 0, size_t* end = nullptr) {
    size_t k = j.find("\"" + key + "\"", from);
    if (k == std::string::npos) return {};
    size_t colon = j.find(':', k + key.size() + 2);
    if (colon == std::string::npos) return {};
    size_t i = j.find_first_not_of(" \t\r\n", colon + 1);
    if (i == std::string::npos || j[i] != '"') return {};   // null or not a string
    std::string out;
    for (i++; i < j.size() && j[i] != '"'; i++) {
        if (j[i] != '\\' || i + 1 >= j.size()) { out += j[i]; continue; }
        char e = j[++i];
        switch (e) {
        case 'n': out += '\n'; break;
        case 'r': break;
        case 't': out += ' '; break;
        case 'u': {
            if (i + 4 >= j.size()) break;
            unsigned cp = (unsigned)strtoul(j.substr(i + 1, 4).c_str(), nullptr, 16);
            i += 4;
            if (cp < 0x80) out += (char)cp;
            else if (cp < 0x800) { out += (char)(0xC0 | (cp >> 6)); out += (char)(0x80 | (cp & 63)); }
            else { out += (char)(0xE0 | (cp >> 12)); out += (char)(0x80 | ((cp >> 6) & 63)); out += (char)(0x80 | (cp & 63)); }
            break;
        }
        default: out += e;   // \" \\ \/
        }
    }
    if (end) *end = i;
    return out;
}

// Markdown release notes -> plain lines with bullets.
std::wstring CleanNotes(const std::string& md) {
    std::wstring in = FromUtf8(md), out;
    size_t pos = 0;
    while (pos <= in.size()) {
        size_t e = in.find(L'\n', pos);
        if (e == std::wstring::npos) e = in.size();
        std::wstring line = in.substr(pos, e - pos);
        pos = e + 1;
        for (size_t b; (b = line.find(L"**")) != std::wstring::npos;) line.erase(b, 2);
        size_t a = line.find_first_not_of(L" ");
        if (a == std::wstring::npos) continue;
        line = line.substr(a);
        if (line.find(L"Full Changelog") != std::wstring::npos) continue;
        if (line[0] == L'#') line = line.substr(std::min(line.find_first_not_of(L"# "), line.size()));
        else if (line.size() > 1 && (line[0] == L'-' || line[0] == L'*') && line[1] == L' ') line = L"•  " + line.substr(2);
        if (!line.empty()) out += (out.empty() ? L"" : L"\n") + line;
    }
    return out.empty() ? L"Fixes and improvements." : out;
}

struct Release { std::string tag, url, body; };

bool ParseRelease(const std::string& json, Release& rel) {
    rel.tag = JsonStr(json, "tag_name");
    rel.body = JsonStr(json, "body");
    for (size_t pos = 0;;) {
        size_t end = 0;
        std::string u = JsonStr(json, "browser_download_url", pos, &end);
        if (u.empty()) break;
        if (u.size() >= 9 && _stricmp(u.c_str() + u.size() - 9, "/Echo.exe") == 0) { rel.url = u; break; }
        pos = end;
    }
    return !rel.tag.empty() && !rel.url.empty();
}

// --- Installing the new exe ---------------------------------------------------------
bool WriteBytes(const std::wstring& path, const std::string& data) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD put = 0;
    bool ok = WriteFile(f, data.data(), (DWORD)data.size(), &put, nullptr) && put == data.size();
    CloseHandle(f);
    if (!ok) DeleteFileW(path.c_str());
    return ok;
}

bool SwapIn(const std::string& exe, std::wstring& err) {
    if (exe.size() < 100 * 1024 || exe[0] != 'M' || exe[1] != 'Z') { err = L"The download wasn't a valid Echo.exe."; return false; }
    std::wstring newPath = g_exePath + L".new", oldPath = g_exePath + L".old";
    if (!WriteBytes(newPath, exe)) { err = L"Couldn't save the new version next to Echo.exe."; return false; }
    DeleteFileW(oldPath.c_str());
    if (!MoveFileExW(g_exePath.c_str(), oldPath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(newPath.c_str());
        err = L"Couldn't replace Echo.exe. Is the folder read-only?";
        return false;
    }
    if (!MoveFileExW(newPath.c_str(), g_exePath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        MoveFileExW(oldPath.c_str(), g_exePath.c_str(), MOVEFILE_REPLACE_EXISTING);   // put the old one back
        DeleteFileW(newPath.c_str());
        err = L"Couldn't put the new Echo.exe in place.";
        return false;
    }
    return true;
}

// ===================================================================================
// "Update available" window
// ===================================================================================
#define WM_UPD_PROGRESS (WM_APP + 50)   // wParam bytes so far, lParam total (0 = unknown)
#define WM_UPD_DONE     (WM_APP + 51)   // wParam 1 ok / 0 failed, lParam heap std::wstring* error

enum UiState { U_ASK, U_DOWNLOADING, U_FAILED, U_DONE };
enum Btn { B_NONE, B_LATER, B_UPDATE };

struct Dialog {
    HWND hwnd = nullptr;
    int dpi = 96;
    Release rel;
    std::wstring notes;
    UiState state = U_ASK;
    Btn hover = B_NONE, pressed = B_NONE;
    size_t got = 0, total = 0;
    std::wstring err;
    bool updated = false;
} g_dlg;

const int kW = 460, kH = 304;   // client size at 96 dpi

float Sc(float v) { return v * g_dlg.dpi / 96.0f; }
RectF R(float x, float y, float w, float h) { return RectF(Sc(x), Sc(y), Sc(w), Sc(h)); }
RectF BtnRect(Btn b) {
    if (b == B_UPDATE) return R(kW - 24 - 132, kH - 24 - 38, 132, 38);
    return R(kW - 24 - 132 - 10 - 96, kH - 24 - 38, 96, 38);
}
bool ButtonsShown() { return g_dlg.state == U_ASK || g_dlg.state == U_FAILED; }

void Paint(HDC hdc) {
    RECT rc; GetClientRect(g_dlg.hwnd, &rc);
    Bitmap buf(rc.right, rc.bottom, PixelFormat32bppARGB);
    Graphics g(&buf);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
    g.Clear(C(kBg));

    const Dialog& d = g_dlg;
    DrawLogo(g, Sc(24), Sc(24), Sc(52), true);
    Text(g, d.state == U_DONE ? L"Updated!" : L"Update available", R(92, 24, kW - 116, 30), Sc(20), kText, StringAlignmentNear, true);
    std::wstring sub = L"Echo " + FromUtf8(d.rel.tag) + L" is ready  ·  you have v" L"" ECHO_VERSION;
    Text(g, sub, R(92, 54, kW - 116, 22), Sc(13), kText2);

    // What's new
    RectF box = R(24, 96, kW - 48, 128);
    FillRound(g, box, Sc(10), kPanel);
    Text(g, L"WHAT'S NEW", R(40, 106, 200, 18), Sc(10.5f), kText3, StringAlignmentNear, true);
    Text(g, d.notes, R(40, 126, kW - 80, 90), Sc(13), kText, StringAlignmentNear, false, true, StringAlignmentNear);

    float by = kH - 24 - 38;
    if (d.state == U_DOWNLOADING || d.state == U_DONE) {
        double f = d.state == U_DONE ? 1.0 : (d.total ? std::min(1.0, (double)d.got / d.total) : 0.0);
        RectF track = R(24, by + 6, kW - 48, 8);
        FillRound(g, track, Sc(4), kPanelHi);
        if (f > 0) FillRound(g, RectF(track.X, track.Y, std::max(track.Height, (REAL)(track.Width * f)), track.Height), Sc(4), d.state == U_DONE ? kGreen : kAccent);
        wchar_t s[128];
        if (d.state == U_DONE) swprintf(s, 128, L"Restarting Echo…");
        else if (d.total) swprintf(s, 128, L"Downloading…  %d%%   (%.1f of %.1f MB)", (int)(f * 100), d.got / 1048576.0, d.total / 1048576.0);
        else swprintf(s, 128, L"Downloading…  %.1f MB", d.got / 1048576.0);
        Text(g, s, R(24, by + 18, kW - 48, 20), Sc(12.5f), kText2);
    }
    if (d.state == U_FAILED)
        Text(g, d.err, R(24, by - 4, kW - 48 - 132 - 10 - 96 - 12, 46), Sc(12), kRed, StringAlignmentNear, false, true);

    if (ButtonsShown()) {
        RectF later = BtnRect(B_LATER), upd = BtnRect(B_UPDATE);
        FillRound(g, later, Sc(9), d.hover == B_LATER ? kPanelHi : kPanel);
        Text(g, L"Later", later, Sc(13.5f), kText, StringAlignmentCenter, true);
        FillRound(g, upd, Sc(9), d.hover == B_UPDATE ? kAccentHi : kAccent);
        Text(g, d.state == U_FAILED ? L"Try again" : L"Update now", upd, Sc(13.5f), 0xFFFFFF, StringAlignmentCenter, true);
    }

    Graphics screen(hdc);
    screen.DrawImage(&buf, 0, 0);
}

Btn HitTest(int x, int y) {
    if (!ButtonsShown()) return B_NONE;
    for (Btn b : { B_LATER, B_UPDATE }) {
        RectF r = BtnRect(b);
        if (x >= r.X && x < r.X + r.Width && y >= r.Y && y < r.Y + r.Height) return b;
    }
    return B_NONE;
}

DWORD WINAPI DownloadThread(void* p) {
    HWND h = static_cast<HWND>(p);
    std::string exe;
    std::wstring err;
    ULONGLONG lastPost = 0;
    bool ok = HttpGet(FromUtf8(g_dlg.rel.url), exe, (size_t)64 * 1024 * 1024, 30000, [&](size_t got, size_t total) {
        ULONGLONG now = GetTickCount64();
        if (now - lastPost >= 40 || got == total) { lastPost = now; PostMessageW(h, WM_UPD_PROGRESS, got, total); }
    });
    if (!ok) err = L"The download failed. Check your internet and try again.";
    else ok = SwapIn(exe, err);
    PostMessageW(h, WM_UPD_DONE, ok ? 1 : 0, (LPARAM)new std::wstring(err));
    return 0;
}

void StartDownload() {
    g_dlg.state = U_DOWNLOADING;
    g_dlg.got = g_dlg.total = 0;
    g_dlg.hover = B_NONE;
    HANDLE t = CreateThread(nullptr, 0, DownloadThread, g_dlg.hwnd, 0, nullptr);
    if (t) CloseHandle(t);
    else { g_dlg.state = U_FAILED; g_dlg.err = L"Couldn't start the download."; }
    InvalidateRect(g_dlg.hwnd, nullptr, FALSE);
}

LRESULT CALLBACK DlgProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(h, &ps);
        Paint(hdc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_MOUSEMOVE: {
        Btn b = HitTest((short)LOWORD(lp), (short)HIWORD(lp));
        if (b != g_dlg.hover) { g_dlg.hover = b; InvalidateRect(h, nullptr, FALSE); }
        TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, h, 0 };
        TrackMouseEvent(&tme);
        SetCursor(LoadCursorW(nullptr, b ? IDC_HAND : IDC_ARROW));
        return 0;
    }
    case WM_MOUSELEAVE:
        if (g_dlg.hover) { g_dlg.hover = B_NONE; InvalidateRect(h, nullptr, FALSE); }
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) return TRUE;   // WM_MOUSEMOVE sets it
        break;
    case WM_LBUTTONDOWN:
        g_dlg.pressed = HitTest((short)LOWORD(lp), (short)HIWORD(lp));
        return 0;
    case WM_LBUTTONUP: {
        Btn b = HitTest((short)LOWORD(lp), (short)HIWORD(lp));
        if (b && b == g_dlg.pressed) {
            if (b == B_LATER) DestroyWindow(h);
            else StartDownload();
        }
        g_dlg.pressed = B_NONE;
        return 0;
    }
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE && ButtonsShown()) DestroyWindow(h);
        if (wp == VK_RETURN && ButtonsShown()) StartDownload();
        return 0;
    case WM_UPD_PROGRESS:
        g_dlg.got = (size_t)wp; g_dlg.total = (size_t)lp;
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_UPD_DONE: {
        std::unique_ptr<std::wstring> e(reinterpret_cast<std::wstring*>(lp));
        if (wp) { g_dlg.state = U_DONE; g_dlg.updated = true; SetTimer(h, 1, 700, nullptr); }
        else { g_dlg.state = U_FAILED; g_dlg.err = *e; }
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_TIMER:
        KillTimer(h, 1);
        DestroyWindow(h);
        return 0;
    case WM_DPICHANGED: {   // moved to a monitor with different scaling
        g_dlg.dpi = HIWORD(wp);
        const RECT* s = reinterpret_cast<const RECT*>(lp);
        SetWindowPos(h, nullptr, s->left, s->top, s->right - s->left, s->bottom - s->top, SWP_NOZORDER | SWP_NOACTIVATE);
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_CLOSE:
        if (g_dlg.state == U_DOWNLOADING || g_dlg.state == U_DONE) return 0;   // let the swap finish
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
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

// Shows the window and runs it until it closes. True if Echo.exe was replaced.
bool RunDialog(HINSTANCE hInst, const Release& rel) {
    g_dlg.rel = rel;
    g_dlg.notes = CleanNotes(rel.body);
    g_dlg.dpi = (int)GetDpiForSystem();

    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = DlgProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(1));
    wc.hbrBackground = CreateSolidBrush(CR(kBg));
    wc.lpszClassName = L"EchoUpdate";
    RegisterClassExW(&wc);

    DWORD style = WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT r{ 0, 0, MulDiv(kW, g_dlg.dpi, 96), MulDiv(kH, g_dlg.dpi, 96) };
    AdjustWindowRectExForDpi(&r, style, FALSE, 0, g_dlg.dpi);
    HWND h = CreateWindowExW(0, wc.lpszClassName, L"Echo update", style, 0, 0, r.right - r.left, r.bottom - r.top,
                             nullptr, nullptr, hInst, nullptr);
    if (!h) return false;
    g_dlg.hwnd = h;
    BOOL dark = TRUE;
    DwmSetWindowAttribute(h, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof(dark));
    COLORREF cap = CR(kBg), txt = CR(kText);
    DwmSetWindowAttribute(h, 35 /*DWMWA_CAPTION_COLOR*/, &cap, sizeof(cap));
    DwmSetWindowAttribute(h, 36 /*DWMWA_TEXT_COLOR*/, &txt, sizeof(txt));
    CenterOnScreen(h);
    ShowWindow(h, SW_SHOWNORMAL);
    CenterOnScreen(h);   // again, in case showing it moved it
    SetForegroundWindow(h);

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
    UnregisterClassW(wc.lpszClassName, hInst);
    DeleteObject(wc.hbrBackground);
    return g_dlg.updated;
}

struct CheckJob { std::string json; bool ok = false; };
DWORD WINAPI CheckThread(void* p) {
    auto* holder = static_cast<std::shared_ptr<CheckJob>*>(p);
    std::shared_ptr<CheckJob> job = *holder;
    delete holder;
    job->ok = HttpGet(L"https://api.github.com/repos/" L"" ECHO_REPO L"/releases/latest", job->json, 2 * 1024 * 1024, 4000);
    return 0;
}

} // namespace

void UpdateCleanup() { DeleteFileW((g_exePath + L".old").c_str()); }

bool UpdateAtStartup(HINSTANCE hInst) {
    UpdateCleanup();

    // Ask GitHub, but never hold Echo up for more than a few seconds.
    auto job = std::make_shared<CheckJob>();
    HANDLE t = CreateThread(nullptr, 0, CheckThread, new std::shared_ptr<CheckJob>(job), 0, nullptr);
    if (!t) return false;
    DWORD w = WaitForSingleObject(t, 4500);
    CloseHandle(t);
    if (w != WAIT_OBJECT_0 || !job->ok) return false;

    Release rel;
    if (!ParseRelease(job->json, rel) || !Newer(ParseVer(rel.tag), ParseVer(ECHO_VERSION))) return false;
    if (!RunDialog(hInst, rel)) return false;

    // Start the new Echo; it waits for this process to exit before opening.
    std::wstring cmd = L"\"" + g_exePath + L"\" --after-update " + std::to_wstring(GetCurrentProcessId());
    STARTUPINFOW si{ sizeof(si) };
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(g_exePath.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, g_exeDir.c_str(), &si, &pi)) return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}
