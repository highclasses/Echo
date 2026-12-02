// Echo - user interface: a compact TinyTask-style toolbar plus a tabbed settings window.
// Everything is painted with GDI+ in a dark theme; text boxes are real EDIT controls.
#include "gdip.h"
#include <commdlg.h>
#include <shellapi.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <cwchar>

using namespace Gdiplus;

std::atomic<int> g_state{ ST_IDLE };
Macro g_macro;
std::wstring g_macroName;
HWND g_hMain = nullptr;
HWND g_hSettings = nullptr;

namespace {

HINSTANCE g_hInst = nullptr;

// --- Theme -----------------------------------------------------------------
const uint32_t kBg = 0x141519, kPanel = 0x1E2026, kPanelHi = 0x272A31, kPanelPress = 0x30333C;
const uint32_t kBorder = 0x33363F, kText = 0xE8E9EE, kText2 = 0x9DA1AB, kText3 = 0x5C606A;
const uint32_t kAccent = 0x8B7CFF, kRed = 0xFF4D5E, kGreen = 0x3DDC84, kInput = 0x1B1D22;

Color C(uint32_t rgb, BYTE a = 255) { return Color(a, (rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255); }
COLORREF CR(uint32_t rgb) { return RGB((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255); }
int S(int v, int dpi) { return MulDiv(v, dpi, 96); }
float Sf(float v, int dpi) { return v * dpi / 96.0f; }

void RoundRect(GraphicsPath& p, RectF r, float rad) {
    float d = std::min(rad * 2, std::min(r.Width, r.Height));
    if (d <= 0) { p.AddRectangle(r); return; }
    p.AddArc(r.X, r.Y, d, d, 180, 90);
    p.AddArc(r.X + r.Width - d, r.Y, d, d, 270, 90);
    p.AddArc(r.X + r.Width - d, r.Y + r.Height - d, d, d, 0, 90);
    p.AddArc(r.X, r.Y + r.Height - d, d, d, 90, 90);
    p.CloseFigure();
}
void FillRound(Graphics& g, RectF r, float rad, uint32_t rgb, BYTE a = 255) {
    GraphicsPath p; RoundRect(p, r, rad);
    SolidBrush b(C(rgb, a)); g.FillPath(&b, &p);
}
void StrokeRound(Graphics& g, RectF r, float rad, uint32_t rgb, float w) {
    GraphicsPath p; RoundRect(p, r, rad);
    Pen pen(C(rgb), w); g.DrawPath(&pen, &p);
}
RectF RF(const RECT& r) { return RectF((REAL)r.left, (REAL)r.top, (REAL)(r.right - r.left), (REAL)(r.bottom - r.top)); }
RECT Scale(const RECT& r, int dpi) { return { S(r.left, dpi), S(r.top, dpi), S(r.right, dpi), S(r.bottom, dpi) }; }

void Text(Graphics& g, const std::wstring& s, RectF r, float px, uint32_t rgb, StringAlignment h = StringAlignmentNear,
          bool bold = false, bool wrap = false, StringAlignment v = StringAlignmentCenter) {
    FontFamily fam(L"Segoe UI");
    Font f(&fam, px, bold ? FontStyleBold : FontStyleRegular, UnitPixel);
    StringFormat sf;
    sf.SetAlignment(h);
    sf.SetLineAlignment(v);
    sf.SetTrimming(StringTrimmingEllipsisCharacter);
    if (!wrap) sf.SetFormatFlags(StringFormatFlagsNoWrap);
    SolidBrush b(C(rgb));
    g.DrawString(s.c_str(), -1, &f, r, &sf, &b);
}

void DarkTitleBar(HWND h) {
    BOOL on = TRUE;
    DwmSetWindowAttribute(h, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &on, sizeof(on));
    COLORREF cap = CR(kBg), txt = CR(kText);
    DwmSetWindowAttribute(h, 35 /*DWMWA_CAPTION_COLOR*/, &cap, sizeof(cap));
    DwmSetWindowAttribute(h, 36 /*DWMWA_TEXT_COLOR*/, &txt, sizeof(txt));
}

std::wstring Commas(long long v) {
    std::wstring s = std::to_wstring(v);
    for (int i = (int)s.size() - 3; i > 0; i -= 3) s.insert((size_t)i, L",");
    return s;
}

std::wstring SpeedText(double v) {
    wchar_t b[32]; swprintf(b, 32, L"%g", v); return b;
}

std::wstring Lower(std::wstring s) { for (auto& c : s) c = (wchar_t)towlower(c); return s; }

std::wstring FileNameOf(const std::wstring& p) {
    size_t s = p.find_last_of(L"\\/");
    return s == std::wstring::npos ? p : p.substr(s + 1);
}

// Status line messages that disappear after a few seconds.
std::wstring g_toast;
ULONGLONG    g_toastUntil = 0;
void Toast(const std::wstring& s, int ms = 4000) { g_toast = s; g_toastUntil = GetTickCount64() + ms; if (g_hMain) InvalidateRect(g_hMain, nullptr, FALSE); }

std::wstring g_whStatus = L"";
std::wstring g_ffStatus = L"";
std::wstring g_scriptStep;          // what the running script is doing
std::wstring g_scriptLog;           // last thing it found / did
std::wstring g_scriptTest;          // "Test images" report or last error
ULONGLONG    g_scriptStartTick = 0;
bool         g_teaching = false;    // recording is a Teach session for the selected macro
std::wstring g_newMacroName;        // the "New macro" name box

// --- Icons (drawn in a 24 x 24 box) ----------------------------------------
enum Icon { IC_OPEN, IC_SAVE, IC_REC, IC_PLAY, IC_COMPILE, IC_SETTINGS, IC_STOP };

void DrawIcon(Graphics& g, Icon ic, float cx, float cy, float k, uint32_t rgb) {
    GraphicsState st = g.Save();
    g.TranslateTransform(cx - 12 * k, cy - 12 * k);
    g.ScaleTransform(k, k);
    Pen pen(C(rgb), 1.9f);
    pen.SetLineJoin(LineJoinRound);
    pen.SetStartCap(LineCapRound);
    pen.SetEndCap(LineCapRound);
    SolidBrush br(C(rgb));
    switch (ic) {
    case IC_OPEN: {
        GraphicsPath p;
        PointF pts[] = { {3.5f, 6.5f}, {9.0f, 6.5f}, {11.0f, 8.5f}, {20.5f, 8.5f}, {20.5f, 18.5f}, {3.5f, 18.5f} };
        p.AddPolygon(pts, 6);
        g.DrawPath(&pen, &p);
        g.DrawLine(&pen, 3.5f, 11.0f, 20.5f, 11.0f);
        break;
    }
    case IC_SAVE:
        g.DrawLine(&pen, 12.0f, 4.0f, 12.0f, 14.5f);
        g.DrawLine(&pen, 7.5f, 10.0f, 12.0f, 14.5f);
        g.DrawLine(&pen, 16.5f, 10.0f, 12.0f, 14.5f);
        { PointF t[] = { {4.0f, 14.5f}, {4.0f, 19.5f}, {20.0f, 19.5f}, {20.0f, 14.5f} }; g.DrawLines(&pen, t, 4); }
        break;
    case IC_REC:
        g.FillEllipse(&br, 5.0f, 5.0f, 14.0f, 14.0f);
        break;
    case IC_STOP:
        FillRound(g, RectF(6.0f, 6.0f, 12.0f, 12.0f), 2.5f, rgb);
        break;
    case IC_PLAY: {
        GraphicsPath p;
        PointF t[] = { {8.0f, 5.5f}, {19.0f, 12.0f}, {8.0f, 18.5f} };
        p.AddPolygon(t, 3);
        g.FillPath(&br, &p);
        Pen rp(C(rgb), 2.2f); rp.SetLineJoin(LineJoinRound);
        g.DrawPath(&rp, &p);
        break;
    }
    case IC_COMPILE: {
        GraphicsPath p;
        PointF t[] = { {13.5f, 3.0f}, {6.0f, 13.5f}, {11.5f, 13.5f}, {10.5f, 21.0f}, {18.0f, 10.5f}, {12.5f, 10.5f} };
        p.AddPolygon(t, 6);
        g.DrawPath(&pen, &p);
        break;
    }
    case IC_SETTINGS: {
        const float ys[] = { 7.0f, 12.0f, 17.0f }, xs[] = { 15.5f, 8.5f, 13.0f };
        SolidBrush bg(C(kBg));
        for (int i = 0; i < 3; i++) {
            g.DrawLine(&pen, 4.0f, ys[i], 20.0f, ys[i]);
            g.FillEllipse(&bg, xs[i] - 2.6f, ys[i] - 2.6f, 5.2f, 5.2f);
            g.DrawEllipse(&pen, xs[i] - 2.4f, ys[i] - 2.4f, 4.8f, 4.8f);
        }
        break;
    }
    }
    g.Restore(st);
}

// ===========================================================================
// Main window
// ===========================================================================
enum { B_OPEN, B_SAVE, B_REC, B_PLAY, B_COMPILE, B_SETTINGS, B_COUNT };
const wchar_t* kBtnLabel[B_COUNT] = { L"Open", L"Save", L"Record", L"Play", L"Compile", L"Settings" };
const int kMainW = 396, kMainH = 102;

int  g_mainDpi = 96;
int  g_hover = -1, g_pressed = -1;
bool g_tracking = false;
ULONGLONG g_recStartTick = 0;

RECT BtnRect(int i) { return { 8 + i * 64, 8, 8 + i * 64 + 60, 66 }; }

bool BtnEnabled(int i) {
    int st = g_state.load();
    bool has = !g_macro.events.empty();
    if (st == ST_RECORDING) return i == B_REC;
    if (st == ST_PLAYING || st == ST_SCRIPT) return i == B_PLAY || i == B_SETTINGS;
    switch (i) {
    case B_SAVE: case B_PLAY: case B_COMPILE: return has;
    }
    return true;
}

void ResizeMain(HWND h) {
    RECT r{ 0, 0, S(kMainW, g_mainDpi), S(kMainH, g_mainDpi) };
    DWORD style = (DWORD)GetWindowLongPtrW(h, GWL_STYLE), ex = (DWORD)GetWindowLongPtrW(h, GWL_EXSTYLE);
    AdjustWindowRectExForDpi(&r, style, FALSE, ex, g_mainDpi);
    SetWindowPos(h, nullptr, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

std::wstring LoopsText() {
    return g_set.continuous ? L"∞" : L"×" + Commas(g_set.repeatCount);
}

void PaintMain(HWND h, HDC hdc) {
    RECT rc; GetClientRect(h, &rc);
    int dpi = g_mainDpi;
    Bitmap buf(rc.right, rc.bottom, PixelFormat32bppPARGB);
    Graphics g(&buf);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
    g.Clear(C(kBg));

    const int st = g_state.load();
    for (int i = 0; i < B_COUNT; i++) {
        RectF r = RF(Scale(BtnRect(i), dpi));
        bool en = BtnEnabled(i);
        bool active = (i == B_REC && st == ST_RECORDING) || (i == B_PLAY && (st == ST_PLAYING || st == ST_SCRIPT));
        if (active) FillRound(g, r, Sf(10, dpi), i == B_REC ? kRed : kGreen, 38);
        else if (en && g_pressed == i && g_hover == i) FillRound(g, r, Sf(10, dpi), kPanelPress);
        else if (en && g_hover == i) FillRound(g, r, Sf(10, dpi), kPanelHi);

        uint32_t col = en ? kText : kText3;
        Icon ic = (Icon)i;
        if (i == B_REC) { col = en ? kRed : kText3; if (active) ic = IC_STOP; }
        if (i == B_PLAY) { col = en ? kGreen : kText3; if (active) ic = IC_STOP; }
        DrawIcon(g, ic, r.X + r.Width / 2, r.Y + Sf(22, dpi), dpi / 96.0f, col);
        std::wstring label = active ? L"Stop" : kBtnLabel[i];
        Text(g, label, RectF(r.X, r.Y + Sf(38, dpi), r.Width, Sf(16, dpi)), Sf(11.5f, dpi), en ? kText2 : kText3, StringAlignmentCenter);
    }

    // Status line
    RectF sr((REAL)S(14, dpi), (REAL)S(72, dpi), (REAL)S(kMainW - 28, dpi), (REAL)S(24, dpi));
    FillRound(g, RectF(sr.X - S(6, dpi), sr.Y, sr.Width + S(12, dpi), sr.Height), Sf(7, dpi), kPanel);
    std::wstring left, right;
    uint32_t leftCol = kText2;
    if (st == ST_RECORDING && g_teaching) {
        left = L"●  Teaching  ·  do it in your game  ·  " + FormatDuration((int64_t)(GetTickCount64() - g_recStartTick));
        leftCol = kAccent;
        right = HotkeyToText(g_set.hkRecord) + L" when done";
    } else if (st == ST_RECORDING) {
        left = L"●  Recording  ·  " + Commas(RecordedEventCount()) + L" events  ·  " +
               FormatDuration((int64_t)(GetTickCount64() - g_recStartTick));
        leftCol = kRed;
        right = HotkeyToText(g_set.hkRecord) + L" to stop";
    } else if (st == ST_PLAYING) {
        int done = g_play.loopsDone.load();
        std::wstring loop = g_set.continuous ? Commas(done + 1) : Commas(std::min(done + 1, g_set.repeatCount)) + L" / " + Commas(g_set.repeatCount);
        left = L"▶  Loop " + loop + L"  ·  " + FormatDuration((int64_t)GetTickCount64() - g_play.startTick.load());
        leftCol = kGreen;
        right = g_set.escStops ? L"Esc to stop" : HotkeyToText(g_set.hkPlay) + L" to stop";
    } else if (st == ST_SCRIPT) {
        left = L"◆  " + (g_scriptStep.empty() ? std::wstring(L"Starting script...") : g_scriptStep);
        leftCol = kAccent;
        right = FormatDuration((int64_t)(GetTickCount64() - g_scriptStartTick)) + L"  ·  " +
                (g_set.escStops ? L"Esc stops" : HotkeyToText(g_set.hkScript) + L" stops");
    } else {
        if (!g_toast.empty() && GetTickCount64() < g_toastUntil) { left = g_toast; leftCol = kText; }
        else if (g_macro.events.empty()) left = L"Press " + HotkeyToText(g_set.hkRecord) + L" to record";
        else left = (g_macroName.empty() ? L"Recording" : g_macroName) + L"  ·  " + Commas((long long)g_macro.events.size()) +
                    L" events  ·  " + FormatDuration(g_macro.durationUs / 1000);
        right = SpeedText(g_set.speed) + L"x  ·  " + LoopsText();
    }
    float rightW = Sf(110, dpi);
    Text(g, left, RectF(sr.X, sr.Y, sr.Width - rightW, sr.Height), Sf(11.5f, dpi), leftCol);
    Text(g, right, RectF(sr.X + sr.Width - rightW, sr.Y, rightW, sr.Height), Sf(11.5f, dpi), kAccent, StringAlignmentFar);

    Graphics out(hdc);
    out.DrawImage(&buf, 0, 0);
}

int HitMain(int x, int y) {
    POINT p{ x, y };
    for (int i = 0; i < B_COUNT; i++) {
        RECT r = Scale(BtnRect(i), g_mainDpi);
        if (PtInRect(&r, p)) return i;
    }
    return -1;
}

// --- Actions ---------------------------------------------------------------
std::wstring DefaultDir(const wchar_t* sub) {
    std::wstring d = g_exeDir + L"\\" + sub;
    CreateDirectoryW(d.c_str(), nullptr);
    return d;
}

bool FileDialog(HWND owner, bool save, const wchar_t* filter, const wchar_t* ext, const std::wstring& dir, std::wstring& path) {
    wchar_t buf[MAX_PATH] = {};
    if (!path.empty()) wcsncpy_s(buf, path.c_str(), _TRUNCATE);
    OPENFILENAMEW of{ sizeof(of) };
    of.hwndOwner = owner;
    of.lpstrFilter = filter;
    of.lpstrFile = buf;
    of.nMaxFile = MAX_PATH;
    of.lpstrDefExt = ext;
    of.lpstrInitialDir = dir.c_str();
    of.Flags = OFN_NOCHANGEDIR | OFN_EXPLORER | (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    BOOL ok = save ? GetSaveFileNameW(&of) : GetOpenFileNameW(&of);
    if (ok) path = buf;
    return ok != 0;
}

void OpenMacro(const std::wstring& path) {
    Macro m;
    if (!LoadMacroFile(m, path)) { Toast(L"Couldn't open " + FileNameOf(path) + L" (not an Echo macro)"); return; }
    g_macro = std::move(m);
    g_macroName = FileNameOf(path);
    Toast(L"Opened " + g_macroName);
}

void StartRecording() {
    if (g_state != ST_IDLE) return;
    g_state = ST_RECORDING;
    g_recStartTick = GetTickCount64();
    RecordBegin();
    InvalidateRect(g_hMain, nullptr, FALSE);
}

void StopRecording() {
    if (g_state != ST_RECORDING) return;
    RECT wr; GetWindowRect(g_hMain, &wr);
    Macro m;
    RecordEnd(wr, m);
    g_state = ST_IDLE;
    if (g_teaching) {   // a Teach session: turn it into the macro's steps, keep the loaded recording
        g_teaching = false;
        std::wstring msg;
        TeachFinish(ScriptDefaultPath(), m, msg);
        g_scriptTest = msg;
        Toast(msg, 6000);
        InvalidateRect(g_hMain, nullptr, FALSE);
        if (g_hSettings) InvalidateRect(g_hSettings, nullptr, FALSE);
        return;
    }
    if (m.events.empty()) { Toast(L"Nothing was recorded"); }
    else {
        g_macro = std::move(m);
        g_macroName.clear();
        Toast(L"Recorded " + Commas((long long)g_macro.events.size()) + L" events  ·  " + FormatDuration(g_macro.durationUs / 1000));
    }
    InvalidateRect(g_hMain, nullptr, FALSE);
}

void StartPlayback() {
    if (g_state != ST_IDLE || g_macro.events.empty()) return;
    g_state = ST_PLAYING;
    PlayBegin();
    InvalidateRect(g_hMain, nullptr, FALSE);
}

void StartScript() {
    if (g_state != ST_IDLE) return;
    std::wstring err, path = ScriptDefaultPath();
    if (!ScriptStart(path, err)) {
        g_scriptTest = L"Couldn't start: " + err;
        Toast(err, 6000);
    } else {
        g_state = ST_SCRIPT;
        g_scriptStep.clear();
        g_scriptLog.clear();
        g_scriptStartTick = GetTickCount64();
    }
    InvalidateRect(g_hMain, nullptr, FALSE);
    if (g_hSettings) InvalidateRect(g_hSettings, nullptr, FALSE);
}

void OnButton(HWND h, int i) {
    switch (i) {
    case B_OPEN: {
        std::wstring p;
        if (FileDialog(h, false, L"Echo macro (*.echo)\0*.echo\0All files\0*.*\0", L"echo", DefaultDir(L"macros"), p)) OpenMacro(p);
        break;
    }
    case B_SAVE: {
        std::wstring p = g_macroName;
        if (FileDialog(h, true, L"Echo macro (*.echo)\0*.echo\0", L"echo", DefaultDir(L"macros"), p)) {
            if (SaveMacroFile(g_macro, p)) { g_macroName = FileNameOf(p); Toast(L"Saved " + g_macroName); }
            else Toast(L"Couldn't save the file");
        }
        break;
    }
    case B_REC:
        if (g_state == ST_RECORDING) StopRecording(); else StartRecording();
        break;
    case B_PLAY:
        if (g_state == ST_SCRIPT) ScriptStop();
        else if (g_state == ST_PLAYING) PlayStop();
        else StartPlayback();
        break;
    case B_COMPILE: {
        std::wstring p = g_macroName.empty() ? L"macro.exe" : g_macroName.substr(0, g_macroName.find_last_of(L'.')) + L".exe";
        if (FileDialog(h, true, L"Program (*.exe)\0*.exe\0", L"exe", DefaultDir(L"compiled"), p)) {
            std::wstring err;
            if (CompileMacroExe(g_macro, g_set, p, err)) Toast(L"Compiled " + FileNameOf(p));
            else Toast(err);
        }
        break;
    }
    case B_SETTINGS:
        UiOpenSettings();
        break;
    }
    InvalidateRect(h, nullptr, FALSE);
}

void SettingsOnCaptured(WPARAM vk, LPARAM lp);   // below
void SettingsRefreshDynamic();

LRESULT CALLBACK MainProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        g_mainDpi = GetDpiForWindow(h);
        DarkTitleBar(h);
        DragAcceptFiles(h, TRUE);
        SetTimer(h, 1, 100, nullptr);
        return 0;
    case WM_DPICHANGED: {
        g_mainDpi = HIWORD(wp);
        RECT* r = reinterpret_cast<RECT*>(lp);
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        ResizeMain(h);
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_TIMER: {
        static bool lastToast = false;
        bool toast = GetTickCount64() < g_toastUntil;
        if (g_state != ST_IDLE || toast != lastToast) InvalidateRect(h, nullptr, FALSE);
        lastToast = toast;
        static int tick = 0;
        if (g_hSettings && g_state == ST_SCRIPT && ++tick % 5 == 0) InvalidateRect(g_hSettings, nullptr, FALSE);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(h, &ps);
        PaintMain(h, hdc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_MOUSEMOVE: {
        if (!g_tracking) { TRACKMOUSEEVENT t{ sizeof(t), TME_LEAVE, h, 0 }; TrackMouseEvent(&t); g_tracking = true; }
        int hv = HitMain((short)LOWORD(lp), (short)HIWORD(lp));
        if (hv != g_hover) { g_hover = hv; InvalidateRect(h, nullptr, FALSE); }
        return 0;
    }
    case WM_MOUSELEAVE:
        g_tracking = false; g_hover = -1; InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_LBUTTONDOWN: {
        int hv = HitMain((short)LOWORD(lp), (short)HIWORD(lp));
        if (hv >= 0 && BtnEnabled(hv)) { g_pressed = hv; SetCapture(h); InvalidateRect(h, nullptr, FALSE); }
        return 0;
    }
    case WM_LBUTTONUP: {
        int hv = HitMain((short)LOWORD(lp), (short)HIWORD(lp));
        int pr = g_pressed;
        g_pressed = -1;
        ReleaseCapture();
        if (pr >= 0 && pr == hv && BtnEnabled(pr)) OnButton(h, pr);
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_DROPFILES: {
        HDROP d = (HDROP)wp;
        wchar_t p[MAX_PATH];
        if (g_state == ST_IDLE && DragQueryFileW(d, 0, p, MAX_PATH)) OpenMacro(p);
        DragFinish(d);
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_APP_HOTKEY:
        if (g_compiledMode) { if (wp != 1) PlayStop(); return 0; }
        if (wp == 1) { if (g_state == ST_RECORDING) StopRecording(); else if (g_state == ST_IDLE) StartRecording(); }
        else if (wp == 2) { if (g_state == ST_PLAYING) PlayStop(); else if (g_state == ST_IDLE) StartPlayback(); }
        else if (wp == 3) { if (g_state == ST_SCRIPT) ScriptStop(); else PlayStop(); }
        else if (wp == 4) { if (g_state == ST_SCRIPT) ScriptStop(); else if (g_state == ST_IDLE) StartScript(); }
        return 0;
    case WM_APP_SCRIPTSTATUS:
    case WM_APP_SCRIPTDONE:
    case WM_APP_SCRIPTTEST: {
        std::wstring* s = reinterpret_cast<std::wstring*>(lp);
        if (msg == WM_APP_SCRIPTSTATUS) { if (wp == 0) g_scriptStep = *s; else g_scriptLog = *s; }
        else if (msg == WM_APP_SCRIPTTEST) g_scriptTest = *s;
        else {
            ScriptJoin();
            g_state = ST_IDLE;
            if (g_compiledMode) { delete s; DestroyWindow(h); return 0; }
            g_scriptTest = L"Script " + Lower(*s) + L" after " + FormatDuration((int64_t)(GetTickCount64() - g_scriptStartTick)) +
                           (g_scriptLog.empty() ? L"" : L".\nLast: " + g_scriptLog);
            g_scriptStep.clear();
            Toast(L"Script: " + *s);
        }
        delete s;
        InvalidateRect(h, nullptr, FALSE);
        if (g_hSettings) InvalidateRect(g_hSettings, nullptr, FALSE);
        return 0;
    }
    case WM_APP_PLAYTICK:
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_APP_PLAYDONE: {
        PlayJoin();
        g_state = ST_IDLE;
        int loops = g_play.loopsDone.load();
        if (g_compiledMode) { DestroyWindow(h); return 0; }
        Toast((wp ? L"Stopped after " : L"Finished  ·  ") + Commas(loops) + (loops == 1 ? L" loop" : L" loops"));
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_APP_CAPTURED:
        SettingsOnCaptured(wp, lp);
        return 0;
    case WM_APP_WHSTATUS:
    case WM_APP_FFSTATUS: {
        std::wstring* s = reinterpret_cast<std::wstring*>(lp);
        if (msg == WM_APP_WHSTATUS) { g_whStatus = *s; if (!g_hSettings) Toast(L"Webhook: " + *s, 5000); }
        else g_ffStatus = *s;
        delete s;
        SettingsRefreshDynamic();
        return 0;
    }
    case WM_MOVE:
        if (!IsIconic(h) && !g_compiledMode) {
            RECT r; GetWindowRect(h, &r);
            g_set.winX = r.left; g_set.winY = r.top;
        }
        return 0;
    case WM_CLOSE:
        if (g_state == ST_RECORDING) StopRecording();
        if (g_state == ST_PLAYING) PlayStop();
        if (g_state == ST_SCRIPT) ScriptStop();
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        PlayJoin();
        ScriptJoin();
        SaveAppSettings();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// ===========================================================================
// Settings window
// ===========================================================================
enum WType { W_SECTION, W_LABEL, W_NOTE, W_TOGGLE, W_SEG, W_SPEED, W_BUTTON, W_HOTKEY, W_EDIT, W_DYN };

enum WId {
    ID_NONE = 0, ID_HK_REC = 1, ID_HK_PLAY = 2, ID_HK_SCRIPT = 3,
    ID_B_CHOOSE = 70, ID_B_EDIT, ID_B_TESTIMG, ID_B_RUN, ID_B_FOLDER, ID_B_NEWMACRO, ID_B_BUILD, ID_B_TEACH, ID_B_PICK,
    ID_E_MACRONAME = 50,
    ID_DYN_SCRIPTNAME = 90, ID_DYN_SCRIPT,
    ID_TABS = 10, ID_SPEED, ID_MOUSE, ID_CAPTURE,
    ID_CONTINUOUS = 20, ID_RECMOVES, ID_TOPMOST, ID_ESC, ID_WH_ON, ID_WH_HALF, ID_WH_PING, ID_LISTEN,
    ID_E_SPEED = 40, ID_E_REPEAT, ID_E_DELAY, ID_E_EVERY, ID_E_URL, ID_E_NOTE,
    ID_B_DLFF = 60, ID_B_BROWSE, ID_B_TEST, ID_B_LOAD, ID_B_SAVE, ID_B_DONE,
    ID_DYN_FF = 80, ID_DYN_WH,
};

struct Widget {
    WType type;
    int tab;          // -1 = always shown
    RECT r;           // 96-dpi client coordinates
    std::wstring text;
    int id = ID_NONE;
    std::vector<std::wstring> opts;
    bool primary = false;
    HWND edit = nullptr;
};

const int kSetW = 460, kSetH = 560, kSetBar = 504;   // kSetBar: top of the bottom button bar
const double kSpeeds[] = { 0.5, 1, 2, 5, 10 };

std::vector<Widget> g_w;
int  g_tab = 0;
int  g_setDpi = 96;
int  g_sHover = -1, g_sHoverOpt = -1, g_sPressed = -1, g_sPressedOpt = -1;
bool g_sTracking = false;
int  g_capturing = 0;          // hotkey box waiting for keys (1 or 2)
bool g_syncing = false;
HFONT  g_editFont = nullptr;
HBRUSH g_inputBrush = nullptr;
std::wstring g_ffFound;

void Add(WType t, int tab, RECT r, const std::wstring& text = L"", int id = ID_NONE,
         std::vector<std::wstring> opts = {}, bool primary = false) {
    Widget w{ t, tab, r, text, id, std::move(opts), primary, nullptr };
    g_w.push_back(std::move(w));
}

void BuildWidgets() {
    g_w.clear();
    Add(W_SEG, -1, { 20, 14, 440, 46 }, L"", ID_TABS, { L"General", L"Hotkeys", L"Webhook", L"Scripts" });

    // General
    Add(W_SECTION, 0, { 20, 62, 440, 78 }, L"PLAYBACK");
    Add(W_LABEL, 0, { 20, 86, 130, 116 }, L"Speed");
    Add(W_SPEED, 0, { 120, 86, 370, 116 }, L"", ID_SPEED, { L"0.5x", L"1x", L"2x", L"5x", L"10x" });
    Add(W_EDIT, 0, { 378, 86, 440, 116 }, L"", ID_E_SPEED);
    Add(W_TOGGLE, 0, { 20, 124, 440, 154 }, L"Continuous playback (loop until stopped)", ID_CONTINUOUS);
    Add(W_LABEL, 0, { 20, 160, 330, 190 }, L"Repeat count");
    Add(W_EDIT, 0, { 340, 160, 440, 190 }, L"", ID_E_REPEAT);
    Add(W_LABEL, 0, { 20, 196, 330, 226 }, L"Delay between loops (ms)");
    Add(W_EDIT, 0, { 340, 196, 440, 226 }, L"", ID_E_DELAY);
    Add(W_SECTION, 0, { 20, 242, 440, 258 }, L"RECORDING & MOUSE");
    Add(W_LABEL, 0, { 20, 266, 200, 296 }, L"Mouse mode");
    Add(W_SEG, 0, { 220, 266, 440, 296 }, L"", ID_MOUSE, { L"Desktop", L"Games (raw)" });
    Add(W_NOTE, 0, { 20, 298, 440, 316 }, L"Games mode replays raw mouse movement, for games that lock the cursor.");
    Add(W_TOGGLE, 0, { 20, 322, 440, 352 }, L"Record mouse movement", ID_RECMOVES);
    Add(W_TOGGLE, 0, { 20, 358, 440, 388 }, L"Always on top", ID_TOPMOST);

    // Hotkeys
    Add(W_SECTION, 1, { 20, 62, 440, 78 }, L"HOTKEYS");
    Add(W_LABEL, 1, { 20, 88, 220, 120 }, L"Record / stop");
    Add(W_HOTKEY, 1, { 220, 88, 440, 120 }, L"", ID_HK_REC);
    Add(W_LABEL, 1, { 20, 128, 220, 160 }, L"Play / stop");
    Add(W_HOTKEY, 1, { 220, 128, 440, 160 }, L"", ID_HK_PLAY);
    Add(W_LABEL, 1, { 20, 168, 220, 200 }, L"Run / stop script");
    Add(W_HOTKEY, 1, { 220, 168, 440, 200 }, L"", ID_HK_SCRIPT);
    Add(W_NOTE, 1, { 20, 208, 440, 228 }, L"Click a box, then press your keys. Backspace clears it, Esc cancels.");
    Add(W_SECTION, 1, { 20, 244, 440, 260 }, L"SAFETY");
    Add(W_TOGGLE, 1, { 20, 266, 440, 296 }, L"Esc stops playback and scripts", ID_ESC);
    Add(W_TOGGLE, 1, { 20, 300, 440, 330 }, L"Listen to injected input", ID_LISTEN);
    Add(W_NOTE, 1, { 20, 336, 440, 410 },
        L"Normally Echo ignores input sent by software, so a macro can't trigger hotkeys or Esc by accident. "
        L"Turn on Listen to injected input to also record and react to input from macros, on-screen keyboards "
        L"and Echo's own playback. When playback stops, Echo lets go of every key and button it was holding.");

    // Webhook
    Add(W_TOGGLE, 2, { 20, 60, 440, 90 }, L"Send a screenshot to a webhook after loops", ID_WH_ON);
    Add(W_LABEL, 2, { 20, 94, 440, 114 }, L"Webhook URL (Discord)");
    Add(W_EDIT, 2, { 20, 116, 440, 146 }, L"", ID_E_URL);
    Add(W_LABEL, 2, { 20, 154, 260, 184 }, L"Send every");
    Add(W_EDIT, 2, { 270, 154, 340, 184 }, L"", ID_E_EVERY);
    Add(W_LABEL, 2, { 350, 154, 440, 184 }, L"loops");
    Add(W_LABEL, 2, { 20, 190, 110, 220 }, L"Note");
    Add(W_EDIT, 2, { 110, 190, 440, 220 }, L"", ID_E_NOTE);
    Add(W_TOGGLE, 2, { 20, 226, 440, 256 }, L"Half-size screenshots (smaller uploads)", ID_WH_HALF);
    Add(W_TOGGLE, 2, { 20, 260, 440, 290 }, L"Also report when playback or a picture macro ends", ID_WH_PING);
    Add(W_LABEL, 2, { 20, 296, 200, 326 }, L"Capture with");
    Add(W_SEG, 2, { 220, 296, 440, 326 }, L"", ID_CAPTURE, { L"ffmpeg", L"Built-in" });
    Add(W_DYN, 2, { 20, 330, 440, 350 }, L"", ID_DYN_FF);
    Add(W_BUTTON, 2, { 20, 354, 160, 384 }, L"Download ffmpeg", ID_B_DLFF);
    Add(W_BUTTON, 2, { 168, 354, 262, 384 }, L"Browse...", ID_B_BROWSE);
    Add(W_BUTTON, 2, { 340, 354, 440, 384 }, L"Send test", ID_B_TEST, {}, true);
    Add(W_DYN, 2, { 20, 390, 440, 410 }, L"", ID_DYN_WH);

    // Scripts
    Add(W_SECTION, 3, { 20, 62, 440, 78 }, L"MACRO");
    Add(W_BUTTON, 3, { 20, 84, 330, 114 }, L"", ID_B_PICK);          // click to switch macro
    Add(W_BUTTON, 3, { 340, 84, 440, 114 }, L"Browse...", ID_B_CHOOSE);
    Add(W_BUTTON, 3, { 20, 122, 96, 152 }, L"Edit", ID_B_EDIT);
    Add(W_BUTTON, 3, { 102, 122, 178, 152 }, L"Folder", ID_B_FOLDER);
    Add(W_BUTTON, 3, { 184, 122, 290, 152 }, L"Test images", ID_B_TESTIMG);
    Add(W_BUTTON, 3, { 340, 122, 440, 152 }, L"Run", ID_B_RUN, {}, true);
    Add(W_SECTION, 3, { 20, 170, 440, 186 }, L"MAKE A MACRO");
    Add(W_EDIT, 3, { 20, 194, 230, 224 }, L"", ID_E_MACRONAME);
    Add(W_BUTTON, 3, { 238, 194, 340, 224 }, L"New macro", ID_B_NEWMACRO);
    Add(W_BUTTON, 3, { 20, 232, 140, 262 }, L"Build script", ID_B_BUILD);
    Add(W_BUTTON, 3, { 148, 232, 268, 262 }, L"Teach", ID_B_TEACH);
    Add(W_NOTE, 3, { 20, 270, 440, 330 },
        L"Type a name and press New macro: Echo makes a folder for its pictures. Name them 1 Play, 2 wait Map, "
        L"always Again, stop Warn, restart Lobby, restart 3 Dead or webhook Reward (sends it to Discord), then press Build script. Or press Teach, do it "
        L"once in your game, and press " + HotkeyToText(g_set.hkRecord) + L" when done.");
    Add(W_SECTION, 3, { 20, 338, 440, 354 }, L"STATUS");
    Add(W_DYN, 3, { 20, 362, 440, 494 }, L"", ID_DYN_SCRIPT);

    // Bottom bar
    Add(W_BUTTON, -1, { 20, kSetBar + 12, 130, kSetBar + 42 }, L"Load config", ID_B_LOAD);
    Add(W_BUTTON, -1, { 138, kSetBar + 12, 248, kSetBar + 42 }, L"Save config", ID_B_SAVE);
    Add(W_BUTTON, -1, { 360, kSetBar + 12, 440, kSetBar + 42 }, L"Done", ID_B_DONE, {}, true);
}

bool* ToggleVal(int id) {
    switch (id) {
    case ID_CONTINUOUS: return &g_set.continuous;
    case ID_RECMOVES: return &g_set.recordMoves;
    case ID_TOPMOST: return &g_set.alwaysOnTop;
    case ID_ESC: return &g_set.escStops;
    case ID_LISTEN: return &g_set.listenInjected;
    case ID_WH_ON: return &g_set.whEnabled;
    case ID_WH_HALF: return &g_set.whHalfSize;
    case ID_WH_PING: return &g_set.whPing;
    }
    return nullptr;
}

int* SegVal(int id) {
    switch (id) {
    case ID_TABS: return &g_tab;
    case ID_MOUSE: return &g_set.mouseMode;
    case ID_CAPTURE: return &g_set.captureMode;
    }
    return nullptr;
}

bool Visible(const Widget& w) { return w.tab < 0 || w.tab == g_tab; }

bool Enabled(const Widget& w) {
    if (w.id == ID_E_REPEAT) return !g_set.continuous;
    if (w.id == ID_B_DLFF) return !FfmpegDownloading();
    if (w.id == ID_B_LOAD || w.id == ID_RECMOVES || w.id == ID_MOUSE || w.id == ID_LISTEN) return g_state != ST_RECORDING;
    if (w.id == ID_B_RUN) return g_state == ST_IDLE || g_state == ST_SCRIPT;
    if (w.id == ID_B_CHOOSE || w.id == ID_B_TESTIMG || w.id == ID_B_PICK) return g_state != ST_SCRIPT;
    if (w.id == ID_B_NEWMACRO || w.id == ID_B_BUILD || w.id == ID_E_MACRONAME) return g_state == ST_IDLE;
    if (w.id == ID_B_TEACH) return g_state == ST_IDLE || (g_state == ST_RECORDING && g_teaching);
    return true;
}

std::wstring DynText(int id) {
    if (id == ID_DYN_FF) {
        if (!g_ffStatus.empty() && (FfmpegDownloading() || g_ffFound.empty())) return g_ffStatus;
        return g_ffFound.empty() ? L"ffmpeg not found - download it or pick ffmpeg.exe (built-in capture is used meanwhile)."
                                 : L"ffmpeg: " + g_ffFound;
    }
    if (id == ID_DYN_WH) return g_whStatus;
    if (id == ID_DYN_SCRIPTNAME) {
        std::wstring p = ScriptDefaultPath();
        DWORD a = GetFileAttributesW(p.c_str());
        return FileNameOf(p) + (a == INVALID_FILE_ATTRIBUTES ? L"  (missing)" : L"");
    }
    if (id == ID_DYN_SCRIPT) {
        std::wstring s;
        if (g_state == ST_SCRIPT) {
            s = L"Running for " + FormatDuration((int64_t)(GetTickCount64() - g_scriptStartTick)) + L"\n" + g_scriptStep;
            if (!g_scriptLog.empty()) s += L"\nLast: " + g_scriptLog;
            s += L"\n\n";
        } else if (g_scriptTest.empty()) {
            s = L"Press " + HotkeyToText(g_set.hkScript) + L" or Run to start. Test images shows which pictures are on screen "
                L"right now and how closely they match.";
        }
        return s + g_scriptTest;
    }
    return {};
}

void CreateEditFont() {
    if (g_editFont) DeleteObject(g_editFont);
    g_editFont = CreateFontW(-S(14, g_setDpi), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
}

void LayoutEdits() {
    for (Widget& w : g_w) {
        if (!w.edit) continue;
        RECT r = Scale(w.r, g_setDpi);
        int eh = S(20, g_setDpi);
        int pad = S(9, g_setDpi);
        SetWindowPos(w.edit, nullptr, r.left + pad, r.top + (r.bottom - r.top - eh) / 2, r.right - r.left - 2 * pad, eh,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        SendMessageW(w.edit, WM_SETFONT, (WPARAM)g_editFont, TRUE);
        ShowWindow(w.edit, Visible(w) ? SW_SHOWNA : SW_HIDE);
        EnableWindow(w.edit, Enabled(w));
    }
}

std::wstring EditGet(HWND e) {
    int n = GetWindowTextLengthW(e);
    std::wstring s(n, L'\0');
    if (n) GetWindowTextW(e, s.data(), n + 1);
    return s;
}

void SyncEdits() {
    g_syncing = true;
    for (Widget& w : g_w) {
        if (!w.edit) continue;
        std::wstring v;
        switch (w.id) {
        case ID_E_SPEED: v = SpeedText(g_set.speed); break;
        case ID_E_REPEAT: v = std::to_wstring(g_set.repeatCount); break;
        case ID_E_DELAY: v = std::to_wstring(g_set.loopDelayMs); break;
        case ID_E_EVERY: v = std::to_wstring(g_set.whEveryN); break;
        case ID_E_URL: v = g_set.whUrl; break;
        case ID_E_NOTE: v = g_set.whNote; break;
        case ID_E_MACRONAME: v = g_newMacroName; break;
        }
        if (EditGet(w.edit) != v) SetWindowTextW(w.edit, v.c_str());
    }
    g_syncing = false;
}

void Changed() {
    SaveAppSettings();
    if (g_hMain) InvalidateRect(g_hMain, nullptr, FALSE);
    if (g_hSettings) { LayoutEdits(); InvalidateRect(g_hSettings, nullptr, FALSE); }
}

void OnEditChange(int id, HWND e) {
    if (g_syncing) return;
    std::wstring s = EditGet(e);
    switch (id) {
    case ID_E_SPEED: { double v = _wtof(s.c_str()); if (v >= 0.1 && v <= 100) g_set.speed = v; break; }
    case ID_E_REPEAT: { int v = _wtoi(s.c_str()); if (v >= 1) g_set.repeatCount = std::min(v, 1000000); break; }
    case ID_E_DELAY: { g_set.loopDelayMs = std::clamp(_wtoi(s.c_str()), 0, 3600000); break; }
    case ID_E_EVERY: { int v = _wtoi(s.c_str()); if (v >= 1) g_set.whEveryN = std::min(v, 100000); break; }
    case ID_E_URL: { std::lock_guard<std::mutex> lk(g_setMutex); g_set.whUrl = s; break; }
    case ID_E_NOTE: { std::lock_guard<std::mutex> lk(g_setMutex); g_set.whNote = s; break; }
    case ID_E_MACRONAME: g_newMacroName = s; return;
    }
    SaveAppSettings();
    if (g_hMain) InvalidateRect(g_hMain, nullptr, FALSE);
    if (g_hSettings) InvalidateRect(g_hSettings, nullptr, FALSE);
}

void RefreshFfmpeg() { g_ffFound = FindFfmpeg(); }

// Option index under x for a segmented widget, or -1.
int SegOption(const Widget& w, int x) {
    RECT r = Scale(w.r, g_setDpi);
    int n = (int)w.opts.size();
    if (n == 0 || x < r.left || x >= r.right) return -1;
    int width = std::max(1, (int)(r.right - r.left));
    return std::min(n - 1, (int)(x - r.left) * n / width);
}

int HitSettings(int x, int y, int& opt) {
    POINT p{ x, y };
    opt = -1;
    for (int i = 0; i < (int)g_w.size(); i++) {
        const Widget& w = g_w[i];
        if (!Visible(w) || !Enabled(w)) continue;
        if (w.type != W_TOGGLE && w.type != W_SEG && w.type != W_SPEED && w.type != W_BUTTON && w.type != W_HOTKEY) continue;
        RECT r = Scale(w.r, g_setDpi);
        if (PtInRect(&r, p)) {
            if (w.type == W_SEG || w.type == W_SPEED) opt = SegOption(w, x);
            return i;
        }
    }
    return -1;
}

void PaintSeg(Graphics& g, const Widget& w, int index, int selected, bool en) {
    int dpi = g_setDpi;
    RectF r = RF(Scale(w.r, dpi));
    FillRound(g, r, Sf(8, dpi), kInput);
    StrokeRound(g, r, Sf(8, dpi), kBorder, 1.0f);
    int n = (int)w.opts.size();
    float ow = r.Width / n;
    for (int i = 0; i < n; i++) {
        RectF o(r.X + ow * i + Sf(3, dpi), r.Y + Sf(3, dpi), ow - Sf(6, dpi), r.Height - Sf(6, dpi));
        bool sel = i == selected;
        bool hov = g_sHover == index && g_sHoverOpt == i;
        if (sel) FillRound(g, o, Sf(6, dpi), kAccent);
        else if (hov && en) FillRound(g, o, Sf(6, dpi), kPanelHi);
        Text(g, w.opts[i], o, Sf(12.5f, dpi), sel ? 0xFFFFFF : (en ? kText2 : kText3), StringAlignmentCenter, sel);
    }
}

void PaintButton(Graphics& g, const Widget& w, int index, bool en) {
    int dpi = g_setDpi;
    RectF r = RF(Scale(w.r, dpi));
    bool hov = g_sHover == index, pr = g_sPressed == index && hov;
    if (w.id == ID_B_PICK) {   // macro switcher: looks like a drop-down box
        FillRound(g, r, Sf(8, dpi), hov && en ? kPanel : kInput);
        StrokeRound(g, r, Sf(8, dpi), hov && en ? kAccent : kBorder, 1.0f);
        Text(g, DynText(ID_DYN_SCRIPTNAME), RectF(r.X + Sf(10, dpi), r.Y, r.Width - Sf(34, dpi), r.Height), Sf(13.5f, dpi),
             en ? kText : kText3, StringAlignmentNear, true);
        Text(g, L"▾", RectF(r.X + r.Width - Sf(26, dpi), r.Y, Sf(18, dpi), r.Height), Sf(13, dpi), kText2, StringAlignmentCenter);
        return;
    }
    uint32_t bg = w.primary ? kAccent : kPanelHi;
    FillRound(g, r, Sf(8, dpi), bg, en ? (pr ? 200 : (hov ? 255 : 230)) : 90);
    if (!w.primary) StrokeRound(g, r, Sf(8, dpi), kBorder, 1.0f);
    std::wstring label = (w.id == ID_B_RUN && g_state == ST_SCRIPT) ? L"Stop"
                       : (w.id == ID_B_TEACH && g_teaching) ? L"Done teaching" : w.text;
    Text(g, label, r, Sf(12.5f, dpi), en ? (w.primary ? 0xFFFFFF : kText) : kText3, StringAlignmentCenter, w.primary);
}

void PaintSettings(HWND h, HDC hdc) {
    RECT rc; GetClientRect(h, &rc);
    int dpi = g_setDpi;
    Bitmap buf(rc.right, rc.bottom, PixelFormat32bppPARGB);
    Graphics g(&buf);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
    g.Clear(C(kBg));

    // bottom separator
    SolidBrush sep(C(kBorder));
    g.FillRectangle(&sep, 0.0f, (REAL)S(kSetBar, dpi), (REAL)rc.right, 1.0f);

    for (int i = 0; i < (int)g_w.size(); i++) {
        const Widget& w = g_w[i];
        if (!Visible(w)) continue;
        bool en = Enabled(w);
        RectF r = RF(Scale(w.r, dpi));
        switch (w.type) {
        case W_SECTION:
            Text(g, w.text, r, Sf(11, dpi), kText3, StringAlignmentNear, true);
            break;
        case W_LABEL:
            Text(g, w.text, r, Sf(13, dpi), kText);
            break;
        case W_NOTE:
            Text(g, w.text, r, Sf(11.5f, dpi), kText2, StringAlignmentNear, false, true, StringAlignmentNear);
            break;
        case W_DYN:
            if (w.id == ID_DYN_SCRIPTNAME)
                Text(g, DynText(w.id), r, Sf(15, dpi), kText, StringAlignmentNear, true);
            else if (w.id == ID_DYN_SCRIPT) {
                FillRound(g, RectF(r.X - Sf(8, dpi), r.Y - Sf(4, dpi), r.Width + Sf(16, dpi), r.Height + Sf(4, dpi)), Sf(8, dpi), kPanel);
                Text(g, DynText(w.id), RectF(r.X, r.Y + Sf(4, dpi), r.Width, r.Height - Sf(8, dpi)), Sf(11, dpi),
                     g_state == ST_SCRIPT ? kText : kText2, StringAlignmentNear, false, true, StringAlignmentNear);
            } else
                Text(g, DynText(w.id), r, Sf(11.5f, dpi), w.id == ID_DYN_WH ? kAccent : kText2);
            break;
        case W_TOGGLE: {
            bool on = *ToggleVal(w.id);
            if (g_sHover == i) FillRound(g, RectF(r.X - Sf(8, dpi), r.Y, r.Width + Sf(16, dpi), r.Height), Sf(8, dpi), kPanel);
            Text(g, w.text, RectF(r.X, r.Y, r.Width - Sf(50, dpi), r.Height), Sf(13, dpi), en ? kText : kText3);
            RectF t(r.X + r.Width - Sf(38, dpi), r.Y + r.Height / 2 - Sf(10, dpi), Sf(38, dpi), Sf(20, dpi));
            FillRound(g, t, Sf(10, dpi), on ? kAccent : 0x3A3D46);
            float kx = on ? t.X + t.Width - Sf(18, dpi) : t.X + Sf(2, dpi);
            SolidBrush knob(C(on ? 0xFFFFFF : 0xC9CBD2));
            g.FillEllipse(&knob, kx, t.Y + Sf(2, dpi), Sf(16, dpi), Sf(16, dpi));
            break;
        }
        case W_SEG:
            PaintSeg(g, w, i, *SegVal(w.id), en);
            break;
        case W_SPEED: {
            int sel = -1;
            for (int k = 0; k < 5; k++) if (std::abs(g_set.speed - kSpeeds[k]) < 1e-9) sel = k;
            PaintSeg(g, w, i, sel, en);
            break;
        }
        case W_BUTTON:
            PaintButton(g, w, i, en);
            break;
        case W_HOTKEY: {
            bool cap = g_capturing == w.id;
            FillRound(g, r, Sf(8, dpi), g_sHover == i ? kPanel : kInput);
            StrokeRound(g, r, Sf(8, dpi), cap ? kAccent : kBorder, cap ? 2.0f : 1.0f);
            const Hotkey& hk = w.id == ID_HK_REC ? g_set.hkRecord : (w.id == ID_HK_PLAY ? g_set.hkPlay : g_set.hkScript);
            Text(g, cap ? L"Press keys..." : HotkeyToText(hk), r, Sf(13, dpi), cap ? kAccent : kText, StringAlignmentCenter, !cap);
            break;
        }
        case W_EDIT: {
            bool focus = GetFocus() == w.edit;
            FillRound(g, r, Sf(8, dpi), kInput);
            StrokeRound(g, r, Sf(8, dpi), focus ? kAccent : kBorder, focus ? 1.6f : 1.0f);
            break;
        }
        }
    }
    Graphics out(hdc);
    out.DrawImage(&buf, 0, 0);
}

void SetTab(int t) {
    g_tab = t;
    if (t == 2) RefreshFfmpeg();
    SetFocus(g_hSettings);
    LayoutEdits();
    InvalidateRect(g_hSettings, nullptr, FALSE);
}

void SettingsAction(int id) {
    switch (id) {
    case ID_B_DLFF:
        g_ffStatus = L"Starting download...";
        FfmpegDownloadAsync();
        break;
    case ID_B_BROWSE: {
        std::wstring p;
        if (FileDialog(g_hSettings, false, L"ffmpeg.exe\0ffmpeg.exe\0Programs (*.exe)\0*.exe\0", L"exe", g_exeDir, p)) {
            { std::lock_guard<std::mutex> lk(g_setMutex); g_set.ffmpegPath = p; }
            g_ffStatus.clear();
            RefreshFfmpeg();
        }
        break;
    }
    case ID_B_TEST:
        WebhookSendTest();
        break;
    case ID_B_LOAD: {
        std::wstring p;
        if (FileDialog(g_hSettings, false, L"Echo config (*.ini)\0*.ini\0", L"ini", DefaultDir(L"configs"), p)) {
            Settings s = g_set;
            if (LoadSettingsFile(s, p)) {
                { std::lock_guard<std::mutex> lk(g_setMutex); s.winX = g_set.winX; s.winY = g_set.winY; g_set = s; }
                SyncEdits();
                UiApplyTopmost();
                RefreshFfmpeg();
                Toast(L"Loaded config " + FileNameOf(p));
                g_whStatus = L"Loaded " + FileNameOf(p);
            } else g_whStatus = L"Couldn't read that config file.";
        }
        break;
    }
    case ID_B_SAVE: {
        std::wstring p = L"config.ini";
        if (FileDialog(g_hSettings, true, L"Echo config (*.ini)\0*.ini\0", L"ini", DefaultDir(L"configs"), p)) {
            Settings s;
            { std::lock_guard<std::mutex> lk(g_setMutex); s = g_set; }
            g_whStatus = SaveSettingsFile(s, p) ? L"Saved " + FileNameOf(p) : L"Couldn't save the config.";
            if (g_whStatus.rfind(L"Saved", 0) == 0) Toast(L"Saved config " + FileNameOf(p));
        }
        break;
    }
    case ID_B_DONE:
        DestroyWindow(g_hSettings);
        return;
    case ID_B_PICK: {
        // Every macro: customMacros\<Name>\*.steps, then scripts\*.steps.
        std::vector<std::wstring> paths, names;
        auto addDir = [&](const std::wstring& dir, const std::wstring& prefix) {
            WIN32_FIND_DATAW fd;
            HANDLE f = FindFirstFileW((dir + L"\\*.steps").c_str(), &fd);
            if (f == INVALID_HANDLE_VALUE) return;
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                std::wstring n = fd.cFileName;
                paths.push_back(dir + L"\\" + n);
                names.push_back(prefix + n.substr(0, n.size() - 6));
            } while (FindNextFileW(f, &fd));
            FindClose(f);
        };
        WIN32_FIND_DATAW fd;
        HANDLE f = FindFirstFileW((MacrosDir() + L"\\*").c_str(), &fd);
        if (f != INVALID_HANDLE_VALUE) {
            do {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == L'.') continue;
                addDir(MacrosDir() + L"\\" + fd.cFileName, L"");
            } while (FindNextFileW(f, &fd));
            FindClose(f);
        }
        size_t custom = paths.size();
        addDir(g_exeDir + L"\\scripts", L"");
        HMENU m = CreatePopupMenu();
        std::wstring cur = ScriptDefaultPath();
        if (custom == 0) AppendMenuW(m, MF_STRING | MF_GRAYED, 0, L"No custom macros yet (type a name, press New macro)");
        for (size_t i = 0; i < paths.size(); i++) {
            if (i == custom && custom > 0) AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
            UINT fl = MF_STRING | (_wcsicmp(paths[i].c_str(), cur.c_str()) == 0 ? MF_CHECKED : 0);
            AppendMenuW(m, fl, 1000 + (UINT)i, names[i].c_str());
        }
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING, 999, L"Browse...");
        RECT r{};
        for (const Widget& w : g_w) if (w.id == ID_B_PICK) r = Scale(w.r, g_setDpi);
        POINT pt{ r.left, r.bottom + 2 };
        ClientToScreen(g_hSettings, &pt);
        int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, pt.x, pt.y, 0, g_hSettings, nullptr);
        DestroyMenu(m);
        if (cmd == 999) { SettingsAction(ID_B_CHOOSE); break; }
        if (cmd >= 1000 && cmd - 1000 < (int)paths.size()) {
            g_set.scriptPath = paths[cmd - 1000];
            g_scriptTest = L"Switched to " + names[cmd - 1000] + L".";
            SaveAppSettings();
            UiRefresh();
        }
        break;
    }
    case ID_B_FOLDER: {
        std::wstring p = ScriptDefaultPath();
        std::wstring d = p.substr(0, p.find_last_of(L"\\/"));
        ShellExecuteW(g_hSettings, L"open", d.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        break;
    }
    case ID_B_NEWMACRO: {
        std::wstring p, msg;
        if (MacroCreate(g_newMacroName, p, msg)) {
            g_set.scriptPath = p;
            g_newMacroName.clear();
            SyncEdits();
            std::wstring d = p.substr(0, p.find_last_of(L"\\/"));
            ShellExecuteW(g_hSettings, L"open", d.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
        g_scriptTest = msg;
        break;
    }
    case ID_B_BUILD: {
        std::wstring p = ScriptDefaultPath(), msg;
        if (!MacroIsCustom(p)) { g_scriptTest = L"Build script works on macros made with New macro. Make one first."; break; }
        bool steps = true;
        if (MacroHasSteps(p, false)) {
            int a = MessageBoxW(g_hSettings,
                L"Also rewrite the steps from the numbered pictures?\n\n"
                L"Yes: rewrite the whole script (your changes to the steps are lost).\n"
                L"No: only update the rules (always / stop / restart pictures).",
                L"Build script", MB_YESNOCANCEL | MB_ICONQUESTION | MB_DEFBUTTON2);
            if (a == IDCANCEL) break;
            steps = a == IDYES;
        }
        MacroBuild(p, steps, msg);
        g_scriptTest = msg;
        break;
    }
    case ID_B_TEACH: {
        if (g_state == ST_RECORDING && g_teaching) { StopRecording(); break; }
        if (g_state != ST_IDLE) break;
        std::wstring p = ScriptDefaultPath();
        if (!MacroIsCustom(p)) { g_scriptTest = L"Teach works on macros made with New macro. Make one first."; break; }
        if (MacroHasSteps(p, true) &&
            MessageBoxW(g_hSettings, L"Teaching replaces this macro's steps and its numbered pictures (1.png, 2.png...). "
                                     L"Rule pictures (always, stop, restart) are kept.\n\nTeach now?",
                        L"Teach", MB_OKCANCEL | MB_ICONQUESTION) != IDOK) break;
        g_teaching = true;
        TeachBegin();
        StartRecording();
        g_scriptTest = L"Teaching: go to your game and do it once. Every click saves a picture of what you clicked; "
                       L"key presses and waits are kept too. Press " + HotkeyToText(g_set.hkRecord) + L" (or Done teaching) when done.";
        break;
    }
    case ID_B_CHOOSE: {
        std::wstring p = ScriptDefaultPath();
        if (FileDialog(g_hSettings, false, L"Echo script (*.steps)\0*.steps\0All files\0*.*\0", L"steps", DefaultDir(L"customMacros"), p)) {
            g_set.scriptPath = p;
            g_scriptTest.clear();
        }
        break;
    }
    case ID_B_EDIT: {
        std::wstring p = ScriptDefaultPath();
        if (GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES) { g_scriptTest = L"That script file doesn't exist."; break; }
        std::wstring args = L"\"" + p + L"\"";
        ShellExecuteW(g_hSettings, L"open", L"notepad.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
        break;
    }
    case ID_B_TESTIMG:
        g_scriptTest = L"Checking the screen...";
        ScriptTestImagesAsync(ScriptDefaultPath());
        break;
    case ID_B_RUN:
        if (g_state == ST_SCRIPT) ScriptStop(); else StartScript();
        break;
    }
    Changed();
}

void SettingsClick(int index, int opt) {
    Widget& w = g_w[index];
    switch (w.type) {
    case W_TOGGLE:
        *ToggleVal(w.id) = !*ToggleVal(w.id);
        if (w.id == ID_TOPMOST) UiApplyTopmost();
        Changed();
        break;
    case W_SEG:
        if (opt < 0) break;
        if (w.id == ID_TABS) { SetTab(opt); break; }
        *SegVal(w.id) = opt;
        Changed();
        break;
    case W_SPEED:
        if (opt < 0) break;
        g_set.speed = kSpeeds[opt];
        SyncEdits();
        Changed();
        break;
    case W_BUTTON:
        SettingsAction(w.id);
        break;
    case W_HOTKEY:
        g_capturing = w.id;
        SetFocus(g_hSettings);
        HotkeyCaptureBegin(w.id);
        InvalidateRect(g_hSettings, nullptr, FALSE);
        break;
    default: break;
    }
}

LRESULT CALLBACK SettingsProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        g_hSettings = h;
        g_setDpi = GetDpiForWindow(h);
        DarkTitleBar(h);
        CreateEditFont();
        if (!g_inputBrush) g_inputBrush = CreateSolidBrush(CR(kInput));
        BuildWidgets();
        for (Widget& w : g_w) {
            if (w.type != W_EDIT) continue;
            DWORD style = WS_CHILD | ES_AUTOHSCROLL;
            if (w.id == ID_E_REPEAT || w.id == ID_E_DELAY || w.id == ID_E_EVERY) style |= ES_NUMBER;
            w.edit = CreateWindowExW(0, L"EDIT", L"", style, 0, 0, 10, 10, h, (HMENU)(INT_PTR)w.id, g_hInst, nullptr);
            if (w.id == ID_E_URL) SendMessageW(w.edit, EM_SETLIMITTEXT, 2000, 0);
            if (w.id == ID_E_NOTE) SendMessageW(w.edit, EM_SETLIMITTEXT, 300, 0);
            if (w.id == ID_E_MACRONAME) {
                SendMessageW(w.edit, EM_SETLIMITTEXT, 60, 0);
                SendMessageW(w.edit, EM_SETCUEBANNER, TRUE, (LPARAM)L"Macro name");
            }
        }
        RefreshFfmpeg();
        SyncEdits();
        LayoutEdits();
        return 0;
    }
    case WM_DPICHANGED: {
        g_setDpi = HIWORD(wp);
        RECT* r = reinterpret_cast<RECT*>(lp);
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        CreateEditFont();
        LayoutEdits();
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(h, &ps);
        PaintSettings(h, hdc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wp;
        SetBkColor(dc, CR(kInput));
        SetTextColor(dc, IsWindowEnabled((HWND)lp) ? CR(kText) : CR(kText3));
        return (LRESULT)g_inputBrush;
    }
    case WM_COMMAND: {
        int id = LOWORD(wp), code = HIWORD(wp);
        if (code == EN_CHANGE) OnEditChange(id, (HWND)lp);
        else if (code == EN_SETFOCUS || code == EN_KILLFOCUS) {
            if (code == EN_KILLFOCUS) SyncEdits();   // show the cleaned-up value
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        if (!g_sTracking) { TRACKMOUSEEVENT t{ sizeof(t), TME_LEAVE, h, 0 }; TrackMouseEvent(&t); g_sTracking = true; }
        int opt;
        int hv = HitSettings((short)LOWORD(lp), (short)HIWORD(lp), opt);
        if (hv != g_sHover || opt != g_sHoverOpt) { g_sHover = hv; g_sHoverOpt = opt; InvalidateRect(h, nullptr, FALSE); }
        SetCursor(LoadCursorW(nullptr, hv >= 0 ? IDC_HAND : IDC_ARROW));
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) { SetCursor(LoadCursorW(nullptr, g_sHover >= 0 ? IDC_HAND : IDC_ARROW)); return TRUE; }
        break;
    case WM_MOUSELEAVE:
        g_sTracking = false; g_sHover = -1; g_sHoverOpt = -1;
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_LBUTTONDOWN: {
        SetFocus(h);
        int opt;
        g_sPressed = HitSettings((short)LOWORD(lp), (short)HIWORD(lp), opt);
        g_sPressedOpt = opt;
        if (g_sPressed >= 0) SetCapture(h);
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_LBUTTONUP: {
        int opt;
        int hv = HitSettings((short)LOWORD(lp), (short)HIWORD(lp), opt);
        int pr = g_sPressed, prOpt = g_sPressedOpt;
        g_sPressed = -1;
        ReleaseCapture();
        if (pr >= 0 && pr == hv && opt == prOpt) SettingsClick(pr, opt);
        if (g_hSettings) InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_CLOSE:
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        if (g_capturing) { HotkeyCaptureCancel(); g_capturing = 0; }
        g_hSettings = nullptr;
        g_sHover = g_sPressed = -1;
        for (Widget& w : g_w) w.edit = nullptr;
        SaveAppSettings();
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void SettingsOnCaptured(WPARAM vk, LPARAM lp) {
    int id = (int)(lp >> 16) & 0xFF;
    UINT mods = (UINT)(lp & 0xFFFF);
    int which = g_capturing ? g_capturing : id;
    g_capturing = 0;
    if (which >= ID_HK_REC && which <= ID_HK_SCRIPT) {
        Hotkey* all[3] = { &g_set.hkRecord, &g_set.hkPlay, &g_set.hkScript };
        Hotkey& target = *all[which - 1];
        bool taken = false;
        for (int i = 0; i < 3; i++)
            if (i != which - 1 && all[i]->vk == (UINT)vk && all[i]->mods == mods) taken = true;
        if (vk == (WPARAM)-1) { /* cancelled */ }
        else if (vk == 0) target = Hotkey{};
        else if (taken) Toast(L"That key is already used by another hotkey");
        else { target.vk = (UINT)vk; target.mods = mods; }
    }
    Changed();
}

void SettingsRefreshDynamic() {
    if (!g_hSettings) return;
    if (!FfmpegDownloading()) RefreshFfmpeg();
    LayoutEdits();
    InvalidateRect(g_hSettings, nullptr, FALSE);
}

} // namespace

// ===========================================================================
bool UiCreateMain(HINSTANCE hInst, int nCmdShow) {
    g_hInst = hInst;
    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = MainProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(1), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE);
    wc.hIconSm = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    wc.lpszClassName = L"EchoMain";
    RegisterClassExW(&wc);

    WNDCLASSEXW ws = wc;
    ws.lpfnWndProc = SettingsProc;
    ws.lpszClassName = L"EchoSettings";
    RegisterClassExW(&ws);

    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    int x = g_set.winX, y = g_set.winY;
    if (x != CW_USEDEFAULT) {   // keep the saved position only if it is still on a screen
        POINT p{ x + 40, y + 20 };
        if (!MonitorFromPoint(p, MONITOR_DEFAULTTONULL)) x = y = CW_USEDEFAULT;
    }
    g_hMain = CreateWindowExW(0, wc.lpszClassName, L"Echo", style, x, y, 400, 160, nullptr, nullptr, hInst, nullptr);
    if (!g_hMain) return false;
    ResizeMain(g_hMain);
    UiApplyTopmost();
    if (!g_compiledMode) {
        ShowWindow(g_hMain, nCmdShow);
        UpdateWindow(g_hMain);
    }
    return true;
}

void UiOpenSettings() {
    if (g_hSettings) { SetForegroundWindow(g_hSettings); return; }
    RECT mr; GetWindowRect(g_hMain, &mr);
    int dpi = GetDpiForWindow(g_hMain);
    DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
    RECT r{ 0, 0, S(kSetW, dpi), S(kSetH, dpi) };
    AdjustWindowRectExForDpi(&r, style, FALSE, 0, dpi);
    int w = r.right - r.left, h = r.bottom - r.top;
    int x = mr.left, y = mr.bottom + S(8, dpi);
    HMONITOR mon = MonitorFromWindow(g_hMain, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(mon, &mi);
    if (y + h > mi.rcWork.bottom) y = std::max(mi.rcWork.top, mr.top - h - S(8, dpi));
    if (x + w > mi.rcWork.right) x = mi.rcWork.right - w;
    if (x < mi.rcWork.left) x = mi.rcWork.left;
    HWND s = CreateWindowExW(0, L"EchoSettings", L"Echo Settings", style, x, y, w, h, g_hMain, nullptr, g_hInst, nullptr);
    if (s) {
        // the window may have been created on another monitor's DPI; size client exactly
        int sd = GetDpiForWindow(s);
        RECT cr{ 0, 0, S(kSetW, sd), S(kSetH, sd) };
        AdjustWindowRectExForDpi(&cr, style, FALSE, 0, sd);
        SetWindowPos(s, nullptr, 0, 0, cr.right - cr.left, cr.bottom - cr.top, SWP_NOMOVE | SWP_NOZORDER);
        ShowWindow(s, SW_SHOW);
    }
}

void UiApplyTopmost() {
    if (!g_hMain) return;
    SetWindowPos(g_hMain, g_set.alwaysOnTop ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

void UiRefresh() {
    if (g_hMain) InvalidateRect(g_hMain, nullptr, FALSE);
    if (g_hSettings) InvalidateRect(g_hSettings, nullptr, FALSE);
}

void UiOpenFile(const std::wstring& path) { OpenMacro(path); }
