// Echo - custom macros: one folder per macro in customMacros\<Name>\, holding <Name>.steps and its pictures.
//
//   New macro      makes the folder and a starter script.
//   Build script   writes the script from the picture names:
//                    1 Play.png          step 1: wait for it, then click it
//                    2 wait Map.png      step 2: wait for it, don't click
//                    3 A.png, 3 B.png    same number: wait for either one
//                    always Again.png    click it whenever it shows up
//                    stop Warn.png       stop the macro when it shows up
//                    restart Lobby.png   start over from step 1 when it shows up
//                    restart 3 Dead.png  go back to step 3 when it shows up
//                  The rules part is always rewritten; the steps only when asked.
//   Teach          records you doing it: every click saves a crop of what you clicked as 1.png,
//                  2.png... and the clicks, key presses and waits become the steps.
#include "gdip.h"
#include <map>
#include <cmath>
#include <cwctype>
#include <ctime>

void (*g_recClickHook)(int x, int y, int btn, int64_t tUs) = nullptr;

namespace {

const wchar_t* kRulesBegin = L"# --- Rules (Build script rewrites this part) ---";
const wchar_t* kRulesEnd = L"# --- End of rules ---";

std::wstring Lower(std::wstring s) { for (auto& c : s) c = (wchar_t)towlower(c); return s; }
std::wstring Trim(const std::wstring& s) {
    size_t a = s.find_first_not_of(L" \t\r\n"), b = s.find_last_not_of(L" \t\r\n");
    return a == std::wstring::npos ? L"" : s.substr(a, b - a + 1);
}
std::wstring DirOf(const std::wstring& p) { size_t s = p.find_last_of(L"\\/"); return s == std::wstring::npos ? L"." : p.substr(0, s); }
std::wstring NameOf(const std::wstring& p) { size_t s = p.find_last_of(L"\\/"); return s == std::wstring::npos ? p : p.substr(s + 1); }
bool Exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

bool ReadAll(const std::wstring& path, std::wstring& out) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD size = GetFileSize(f, nullptr), got = 0;
    std::string d(size, '\0');
    ReadFile(f, d.data(), size, &got, nullptr);
    CloseHandle(f);
    d.resize(got);
    if (d.size() >= 3 && (unsigned char)d[0] == 0xEF) d.erase(0, 3);
    out = FromUtf8(d);
    return true;
}
bool WriteAll(const std::wstring& path, const std::wstring& text) {
    std::wstring crlf;
    for (wchar_t c : text) { if (c == L'\n') crlf += L'\r'; if (c != L'\r') crlf += c; }
    std::string d = ToUtf8(crlf);
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD put = 0;
    bool ok = WriteFile(f, d.data(), (DWORD)d.size(), &put, nullptr) && put == d.size();
    CloseHandle(f);
    return ok;
}

std::wstring Quote(const std::wstring& s) { return s.find(L' ') == std::wstring::npos ? s : L"\"" + s + L"\""; }
std::wstring Num(double v) { wchar_t b[32]; swprintf(b, 32, L"%.1f", v); return b; }

// --- Picture names ---------------------------------------------------------------
enum Kind { K_OTHER, K_STEP, K_ALWAYS, K_STOP, K_RESTART, K_GOTO, K_WEBHOOK };
struct Pic {
    std::wstring file;   // "1 Play.png"
    std::wstring ref;    // how the script names it: "1 Play" (".png" is implied), "x.jpg"
    Kind kind = K_OTHER;
    int n = 0;           // step number (K_STEP) or target step (K_GOTO)
    bool wait = false;   // K_STEP: wait only, don't click
};

bool LeadingNumber(const std::wstring& s, int& n, std::wstring& rest) {
    size_t i = 0;
    while (i < s.size() && iswdigit(s[i])) i++;
    if (i == 0 || i > 6 || (i < s.size() && s[i] != L' ')) return false;
    n = _wtoi(s.substr(0, i).c_str());
    rest = Trim(s.substr(i));
    return true;
}

Pic ParsePic(const std::wstring& file) {
    Pic p;
    p.file = file;
    size_t dot = file.find_last_of(L'.');
    std::wstring base = file.substr(0, dot), ext = Lower(file.substr(dot));
    p.ref = ext == L".png" ? base : file;
    std::wstring l = Lower(Trim(base)), rest;
    int n = 0;
    if (LeadingNumber(l, n, rest)) {
        p.kind = K_STEP; p.n = n;
        p.wait = rest == L"wait" || rest.rfind(L"wait ", 0) == 0;
        return p;
    }
    size_t sp = l.find(L' ');
    if (sp == std::wstring::npos) return p;
    std::wstring word = l.substr(0, sp);
    rest = Trim(l.substr(sp + 1));
    if (word == L"always") p.kind = K_ALWAYS;
    else if (word == L"stop") p.kind = K_STOP;
    else if (word == L"webhook") p.kind = K_WEBHOOK;
    else if (word == L"restart") {
        std::wstring after;
        if (LeadingNumber(rest, n, after) && !after.empty()) { p.kind = K_GOTO; p.n = n; }
        else p.kind = K_RESTART;
    }
    return p;
}

std::vector<Pic> ListPictures(const std::wstring& dir) {
    std::vector<Pic> out;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::wstring f = fd.cFileName, l = Lower(f);
        if (l.size() < 5) continue;
        std::wstring ext = l.substr(l.size() - 4);
        if (ext == L".png" || ext == L".jpg" || ext == L".bmp") out.push_back(ParsePic(f));
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(out.begin(), out.end(), [](const Pic& a, const Pic& b) {
        if (a.n != b.n) return a.n < b.n;
        return Lower(a.file) < Lower(b.file);
    });
    return out;
}

std::wstring MacroName(const std::wstring& scriptPath) {
    std::wstring n = NameOf(scriptPath);
    size_t dot = n.find_last_of(L'.');
    return dot == std::wstring::npos ? n : n.substr(0, dot);
}

std::wstring ScreenRes() {
    return std::to_wstring(GetSystemMetrics(SM_CXSCREEN)) + L"x" + std::to_wstring(GetSystemMetrics(SM_CYSCREEN));
}

// The "res WxH" an existing script already has (pictures keep the size they were cropped at).
std::wstring ExistingRes(const std::wstring& text) {
    size_t pos = 0;
    while (pos < text.size()) {
        size_t e = text.find(L'\n', pos);
        if (e == std::wstring::npos) e = text.size();
        std::wstring line = Trim(text.substr(pos, e - pos));
        pos = e + 1;
        if (Lower(line).rfind(L"res ", 0) == 0) {
            std::wstring v = Trim(line.substr(4));
            size_t hash = v.find(L'#');
            return Trim(hash == std::wstring::npos ? v : v.substr(0, hash));
        }
    }
    return {};
}

std::wstring Header(const std::wstring& name, const std::wstring& res, const std::wstring& extra) {
    return L"# " + name + L" - an Echo macro. Its pictures go in this folder.\n"
           L"#\n"
           L"# Name the pictures and press Build script, and Echo writes the steps and rules:\n"
           L"#   1 Play.png           step 1: wait for it, then click it\n"
           L"#   2 wait Map.png       step 2: wait for it, don't click\n"
           L"#   3 A.png + 3 B.png    same number: wait for either one\n"
           L"#   always Again.png     click it whenever it shows up\n"
           L"#   stop Warn.png        stop the macro when it shows up\n"
           L"#   restart Lobby.png    start over from step 1 when it shows up\n"
           L"#   restart 3 Dead.png   go back to step 3 when it shows up\n"
           L"#   webhook Reward.png   send a screenshot to your Discord webhook when it shows up\n"
           L"# A line \"webhook Some text\" in the steps sends a screenshot with that text too\n"
           L"# (set the webhook URL in Settings > Webhook and turn it on).\n"
           L"# Or press Teach and just do it yourself.\n"
           + extra + L"\n"
           L"res " + res + L"   # the screen the pictures were made on, so other screen sizes work too\n";
}

// The rules block from the rule pictures. jumps = how many restart/goto rules it has.
std::wstring RulesBlock(const std::vector<Pic>& pics, const std::map<int, bool>& steps, int& jumps) {
    std::wstring s = std::wstring(kRulesBegin) + L"\n";
    jumps = 0;
    for (const Pic& p : pics) {
        switch (p.kind) {
        case K_ALWAYS:  s += L"on " + Quote(p.ref) + L" click\n"; break;
        case K_STOP:    s += L"on " + Quote(p.ref) + L" stop\n"; break;
        case K_WEBHOOK: s += L"on " + Quote(p.ref) + L" webhook\n"; break;
        case K_RESTART: s += L"on " + Quote(p.ref) + L" restart\n"; jumps++; break;
        case K_GOTO:
            if (steps.count(p.n)) { s += L"on " + Quote(p.ref) + L" goto step" + std::to_wstring(p.n) + L"\n"; jumps++; }
            else s += L"# " + p.file + L": there's no step " + std::to_wstring(p.n) + L"\n";
            break;
        default: break;
        }
    }
    return s + kRulesEnd + L"\n";
}

std::wstring Ending(bool hasSteps, int jumps) {
    if (hasSteps && jumps == 0)
        return L"\n# All steps done: start again from step 1. To stop instead, change the next line to: stop\n"
               L"# For a Discord message every round, add a line above it: webhook Round done\n"
               L"goto step1\n";
    return std::wstring(L"\n") +
           (hasSteps ? L"# All steps done: wait here while the rules keep watching.\n"
                       L"# To repeat the steps instead, change \"goto done\" to \"goto step1\".\n"
                     : L"# No steps yet. Add pictures named 1 ..., 2 ... and press Build script, or press Teach.\n") +
           L"done:\nwait 1\ngoto done\n";
}

std::map<int, bool> StepNumbers(const std::vector<Pic>& pics) {
    std::map<int, bool> m;
    for (const Pic& p : pics) if (p.kind == K_STEP) m[p.n] = true;
    return m;
}

// Replaces the rules block in text, or puts one in after the header if there isn't one.
std::wstring PutRules(const std::wstring& text, const std::wstring& block) {
    size_t a = text.find(kRulesBegin), b = text.find(kRulesEnd);
    if (a != std::wstring::npos && b != std::wstring::npos && b > a) {
        size_t e = text.find(L'\n', b);
        return text.substr(0, a) + block + (e == std::wstring::npos ? L"" : text.substr(e + 1));
    }
    // after the leading comments, blank lines and settings
    size_t pos = 0, insertAt = 0;
    while (pos < text.size()) {
        size_t e = text.find(L'\n', pos);
        if (e == std::wstring::npos) e = text.size();
        std::wstring l = Lower(Trim(text.substr(pos, e - pos)));
        bool header = l.empty() || l[0] == L'#' || l.rfind(L"res ", 0) == 0 || l.rfind(L"match ", 0) == 0 ||
                      l.rfind(L"scan ", 0) == 0 || l.rfind(L"sizes ", 0) == 0 || l.rfind(L"images ", 0) == 0 ||
                      l.rfind(L"area ", 0) == 0;
        if (!header) break;
        pos = e + 1;
        insertAt = std::min(pos, text.size());
    }
    return text.substr(0, insertAt) + L"\n" + block + L"\n" + text.substr(insertAt);
}

// --- Teach -----------------------------------------------------------------------
struct Crop {
    int x = 0, y = 0, btn = 0;
    bool ignore = false;                 // a click on Echo's own windows
    int rx = 0, ry = 0, rw = 0, rh = 0;  // captured area (screen pixels)
    std::vector<uint8_t> bgra;
};
std::mutex g_teachMx;
std::vector<Crop> g_crops;
int g_boxW = 0, g_boxH = 0;              // starting crop size

bool CaptureRect(int x, int y, int w, int h, std::vector<uint8_t>& out) {
    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    bool ok = false;
    if (dib) {
        HGDIOBJ old = SelectObject(mem, dib);
        ok = BitBlt(mem, 0, 0, w, h, screen, x, y, SRCCOPY) != 0;
        SelectObject(mem, old);
        if (ok) out.assign(static_cast<uint8_t*>(bits), static_cast<uint8_t*>(bits) + (size_t)w * h * 4);
        DeleteObject(dib);
    }
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    return ok;
}

// Runs on the input thread inside the mouse hook, before the click reaches the game,
// so the screen still shows what was clicked. Only a small area is copied, so it's quick.
void TeachClick(int x, int y, int btn, int64_t) {
    Crop c;
    c.x = x; c.y = y; c.btn = btn;
    HWND w = WindowFromPoint({ x, y });
    HWND root = w ? GetAncestor(w, GA_ROOT) : nullptr;
    c.ignore = root && (root == g_hMain || root == g_hSettings);
    if (!c.ignore && (btn == 1 || btn == 2)) {
        int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
        int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
        c.rw = std::min(vw, g_boxW * 3); c.rh = std::min(vh, g_boxH * 3);
        c.rx = std::clamp(x - c.rw / 2, vx, vx + vw - c.rw);
        c.ry = std::clamp(y - c.rh / 2, vy, vy + vh - c.rh);
        if (!CaptureRect(c.rx, c.ry, c.rw, c.rh, c.bgra)) c.bgra.clear();
    }
    std::lock_guard<std::mutex> lk(g_teachMx);
    g_crops.push_back(std::move(c));
}

double Detail(const Crop& c, int x0, int y0, int w, int h) {
    double s = 0, s2 = 0, n = 0;
    for (int y = y0; y < y0 + h; y++)
        for (int x = x0; x < x0 + w; x++) {
            const uint8_t* p = &c.bgra[((size_t)y * c.rw + x) * 4];
            double g = (p[2] * 77 + p[1] * 150 + p[0] * 29) >> 8;
            s += g; s2 += g * g; n++;
        }
    return n < 1 ? 0 : std::sqrt(std::max(0.0, s2 / n - (s / n) * (s / n)));
}

bool PngClsid(CLSID& out) {
    UINT n = 0, size = 0;
    Gdiplus::GetImageEncodersSize(&n, &size);
    if (!size) return false;
    std::vector<uint8_t> buf(size);
    auto* enc = reinterpret_cast<Gdiplus::ImageCodecInfo*>(buf.data());
    Gdiplus::GetImageEncoders(n, size, enc);
    for (UINT i = 0; i < n; i++) if (wcscmp(enc[i].MimeType, L"image/png") == 0) { out = enc[i].Clsid; return true; }
    return false;
}

// Picks a crop around the click with enough detail to be found again, and saves it.
bool SaveCrop(const Crop& c, const std::wstring& path) {
    if (c.bgra.empty()) return false;
    int cx = c.x - c.rx, cy = c.y - c.ry;
    int w = std::min(g_boxW, c.rw), h = std::min(g_boxH, c.rh), x0 = 0, y0 = 0;
    for (int grow = 0;; grow++) {
        x0 = std::clamp(cx - w / 2, 0, c.rw - w);
        y0 = std::clamp(cy - h / 2, 0, c.rh - h);
        if (grow >= 3 || Detail(c, x0, y0, w, h) >= 28) break;   // plain patches match the wrong thing
        w = std::min(c.rw, (int)(w * 1.3)); h = std::min(c.rh, (int)(h * 1.3));
    }
    Gdiplus::Bitmap bmp(w, h, PixelFormat32bppRGB);
    Gdiplus::Rect r(0, 0, w, h);
    Gdiplus::BitmapData d;
    if (bmp.LockBits(&r, Gdiplus::ImageLockModeWrite, PixelFormat32bppRGB, &d) != Gdiplus::Ok) return false;
    for (int y = 0; y < h; y++)
        memcpy(static_cast<uint8_t*>(d.Scan0) + (size_t)y * d.Stride, &c.bgra[((size_t)(y0 + y) * c.rw + x0) * 4], (size_t)w * 4);
    bmp.UnlockBits(&d);
    CLSID png;
    return PngClsid(png) && bmp.Save(path.c_str(), &png, nullptr) == Gdiplus::Ok;
}

// vk -> the key name scripts use, or empty if scripts can't press it.
std::wstring KeyName(UINT vk) {
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return std::wstring(1, (wchar_t)towlower((wchar_t)vk));
    if (vk >= VK_F1 && vk <= VK_F24) return L"f" + std::to_wstring(vk - VK_F1 + 1);
    switch (vk) {
    case VK_SPACE: return L"space";
    case VK_RETURN: return L"enter";
    case VK_TAB: return L"tab";
    case VK_ESCAPE: return L"esc";
    case VK_BACK: return L"backspace";
    case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT: return L"shift";
    case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL: return L"ctrl";
    case VK_MENU: case VK_LMENU: case VK_RMENU: return L"alt";
    case VK_UP: return L"up";
    case VK_DOWN: return L"down";
    case VK_LEFT: return L"left";
    case VK_RIGHT: return L"right";
    case VK_DELETE: return L"delete";
    case VK_INSERT: return L"insert";
    case VK_HOME: return L"home";
    case VK_END: return L"end";
    case VK_PRIOR: return L"pageup";
    case VK_NEXT: return L"pagedown";
    }
    return {};
}

void DeleteNumberedPictures(const std::wstring& dir) {
    for (const Pic& p : ListPictures(dir))
        if (p.kind == K_STEP) DeleteFileW((dir + L"\\" + p.file).c_str());
}

} // namespace

std::wstring MacrosDir() { return g_exeDir + L"\\customMacros"; }

bool MacroIsCustom(const std::wstring& scriptPath) {
    return _wcsicmp(DirOf(DirOf(scriptPath)).c_str(), MacrosDir().c_str()) == 0;
}

bool MacroHasSteps(const std::wstring& scriptPath, bool alsoPictures) {
    std::wstring t;
    if (ReadAll(scriptPath, t) && Lower(t).find(L"\nstep1:") != std::wstring::npos) return true;
    if (alsoPictures) for (const Pic& p : ListPictures(DirOf(scriptPath))) if (p.kind == K_STEP) return true;
    return false;
}

bool MacroCreate(const std::wstring& rawName, std::wstring& scriptPath, std::wstring& msg) {
    std::wstring name;
    for (wchar_t c : Trim(rawName)) if (!wcschr(L"\\/:*?\"<>|", c) && c >= 32) name += c;
    name = Trim(name);
    while (!name.empty() && name.back() == L'.') name.pop_back();
    if (name.empty()) { msg = L"Type a name for the macro first."; return false; }

    std::wstring dir = MacrosDir() + L"\\" + name;
    scriptPath = dir + L"\\" + name + L".steps";
    if (Exists(scriptPath)) { msg = L"\"" + name + L"\" already exists, so it's selected now."; return true; }
    CreateDirectoryW(MacrosDir().c_str(), nullptr);
    CreateDirectoryW(dir.c_str(), nullptr);
    int jumps = 0;
    std::vector<Pic> pics = ListPictures(dir);
    std::wstring text = Header(name, ScreenRes(), L"") + L"\n" + RulesBlock(pics, StepNumbers(pics), jumps) + Ending(false, 0);
    if (!WriteAll(scriptPath, text)) { msg = L"Couldn't create " + scriptPath; return false; }
    msg = L"Made " + name + L". Put its pictures in the folder that just opened, then press Build script (or press Teach).";
    return true;
}

bool MacroBuild(const std::wstring& scriptPath, bool steps, std::wstring& msg) {
    std::wstring dir = DirOf(scriptPath), name = MacroName(scriptPath), old;
    bool had = ReadAll(scriptPath, old);
    std::vector<Pic> pics = ListPictures(dir);
    std::map<int, bool> nums = StepNumbers(pics);
    int jumps = 0;
    std::wstring rules = RulesBlock(pics, nums, jumps);
    int rulesCount = 0;
    for (const Pic& p : pics) if (p.kind != K_OTHER && p.kind != K_STEP) rulesCount++;

    std::wstring text;
    if (steps || !had) {
        std::wstring res = had ? ExistingRes(old) : L"";
        text = Header(name, res.empty() ? ScreenRes() : res, L"") + L"\n" + rules + L"\n";
        for (auto& kv : nums) {
            int n = kv.first;
            std::wstring finds;
            bool click = false;
            for (const Pic& p : pics) if (p.kind == K_STEP && p.n == n) { finds += L" " + Quote(p.ref); click |= !p.wait; }
            text += L"step" + std::to_wstring(n) + L":\nfind" + finds + L"\n" + (click ? L"click last\nwait 1\n" : L"") + L"\n";
        }
        text += Ending(!nums.empty(), jumps).substr(1);
    } else {
        text = PutRules(old, rules);
    }
    if (!WriteAll(scriptPath, text)) { msg = L"Couldn't write " + NameOf(scriptPath); return false; }
    msg = L"Built " + NameOf(scriptPath) + L": " + (steps || !had ? std::to_wstring(nums.size()) + L" steps, " : L"kept your steps, ") +
          std::to_wstring(rulesCount) + L" rules.";
    return true;
}

void TeachBegin() {
    int h = GetSystemMetrics(SM_CYSCREEN);
    g_boxW = std::max(40, (int)std::lround(h * 0.13));
    g_boxH = std::max(24, (int)std::lround(h * 0.06));
    { std::lock_guard<std::mutex> lk(g_teachMx); g_crops.clear(); }
    g_recClickHook = TeachClick;
}

void TeachCancel() {
    g_recClickHook = nullptr;
    std::lock_guard<std::mutex> lk(g_teachMx);
    g_crops.clear();
}

bool TeachFinish(const std::wstring& scriptPath, const Macro& m, std::wstring& msg) {
    g_recClickHook = nullptr;
    std::vector<Crop> crops;
    { std::lock_guard<std::mutex> lk(g_teachMx); crops.swap(g_crops); }

    struct Act { bool click; int64_t t0, t1; const Crop* crop; bool right, dbl; std::vector<std::wstring> keys; };
    std::vector<Act> acts;
    size_t ci = 0;
    bool down[256] = {};
    int downCount = 0;
    Act group{ false, 0, 0, nullptr, false, false, {} };
    for (const Ev& e : m.events) {
        if (e.type == EV_BTNDOWN) {
            while (ci < crops.size() && !(crops[ci].x == e.a && crops[ci].y == e.b && crops[ci].btn == (int)e.flags)) ci++;
            if (ci >= crops.size()) continue;
            const Crop* c = &crops[ci++];
            if (c->ignore || c->bgra.empty()) continue;
            if (!acts.empty() && acts.back().click && acts.back().right == (e.flags == 2) && e.t - acts.back().t0 < 450000 &&
                std::abs(acts.back().crop->x - e.a) < 6 && std::abs(acts.back().crop->y - e.b) < 6 && !acts.back().dbl) {
                acts.back().dbl = true;   // second click of a double-click
                continue;
            }
            acts.push_back({ true, e.t, e.t + 100000, c, e.flags == 2, false, {} });
        } else if (e.type == EV_KEYDOWN) {
            UINT vk = e.a & 0xFF;
            if (down[vk]) continue;   // auto-repeat
            std::wstring k = KeyName(vk);
            if (k.empty()) continue;
            down[vk] = true;
            if (downCount++ == 0) group = { false, e.t, e.t, nullptr, false, false, {} };
            if (std::find(group.keys.begin(), group.keys.end(), k) == group.keys.end()) group.keys.push_back(k);
        } else if (e.type == EV_KEYUP) {
            UINT vk = e.a & 0xFF;
            if (!down[vk]) continue;
            down[vk] = false;
            if (--downCount == 0) { group.t1 = e.t; acts.push_back(group); }
        }
    }
    std::stable_sort(acts.begin(), acts.end(), [](const Act& a, const Act& b) { return a.t0 < b.t0; });

    std::wstring dir = DirOf(scriptPath), name = MacroName(scriptPath);
    DeleteNumberedPictures(dir);
    std::wstring steps;
    int clicks = 0, keys = 0;
    int64_t prevEnd = -1;
    for (const Act& a : acts) {
        if (a.click) {
            std::wstring pic = std::to_wstring(clicks + 1);
            if (!SaveCrop(*a.crop, dir + L"\\" + pic + L".png")) continue;
            clicks++;
            steps += L"\nstep" + pic + L":\nfind " + pic + L"\nclick " + pic + (a.right ? L" right" : L"") + (a.dbl ? L" double" : L"") + L"\n";
        } else {
            if (prevEnd >= 0) {
                double gap = (a.t0 - prevEnd) / 1e6;
                if (gap >= 0.15) steps += L"wait " + Num(gap) + L"\n";
            }
            std::wstring combo;
            for (const auto& k : a.keys) combo += (combo.empty() ? L"" : L"+") + k;
            double dur = (a.t1 - a.t0) / 1e6;
            steps += dur < 0.25 ? L"tap " + combo + L"\n" : L"hold " + combo + L" " + Num(dur) + L"\n";
            keys++;
        }
        prevEnd = a.t1;
    }
    if (clicks == 0 && keys == 0) { msg = L"Nothing to teach: no clicks or key presses were recorded."; return false; }
    if (clicks == 0) steps = L"\nstep1:\n" + steps.substr(steps[0] == L'\n' ? 1 : 0);

    std::vector<Pic> pics = ListPictures(dir);
    std::map<int, bool> nums = StepNumbers(pics);
    if (clicks == 0) nums[1] = true;
    int jumps = 0;
    wchar_t date[64];
    time_t now = time(nullptr);
    tm lt{};
    localtime_s(&lt, &now);
    wcsftime(date, 64, L"%Y-%m-%d %H:%M", &lt);
    std::wstring text = Header(name, ScreenRes(), L"# Taught on " + std::wstring(date) + L". Edit it freely; Teach again replaces the steps.\n") +
                        L"match 0.85   # taught pictures are a little more forgiving\n\n" +
                        RulesBlock(pics, nums, jumps) + steps + Ending(true, jumps);
    if (!WriteAll(scriptPath, text)) { msg = L"Couldn't write " + NameOf(scriptPath); return false; }
    msg = L"Taught " + name + L": " + std::to_wstring(clicks) + L" clicks and " + std::to_wstring(keys) + L" key presses.";
    return true;
}
