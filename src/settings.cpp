// Echo - settings: plain "key=value" text, saved as UTF-8 .ini files.
#include "common.h"
#include <map>
#include <cwchar>
#include <cstdio>

Settings g_set;
std::mutex g_setMutex;

std::string ToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring FromUtf8(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

std::wstring FormatDuration(int64_t ms) {
    if (ms < 0) ms = 0;
    int64_t s = ms / 1000;
    wchar_t buf[64];
    if (s >= 3600)
        swprintf(buf, 64, L"%lldh %02lldm %02llds", s / 3600, (s / 60) % 60, s % 60);
    else if (s >= 60)
        swprintf(buf, 64, L"%lldm %02llds", s / 60, s % 60);
    else
        swprintf(buf, 64, L"%lld.%llds", s, (ms % 1000) / 100);
    return buf;
}

static const wchar_t* KeyName(UINT vk, wchar_t* buf, int cap) {
    switch (vk) {
    case VK_PAUSE: return L"Pause";
    case VK_SCROLL: return L"Scroll Lock";
    case VK_INSERT: return L"Insert";
    case VK_DELETE: return L"Delete";
    case VK_HOME: return L"Home";
    case VK_END: return L"End";
    case VK_PRIOR: return L"Page Up";
    case VK_NEXT: return L"Page Down";
    case VK_LEFT: return L"Left";
    case VK_RIGHT: return L"Right";
    case VK_UP: return L"Up";
    case VK_DOWN: return L"Down";
    case VK_SPACE: return L"Space";
    case VK_RETURN: return L"Enter";
    case VK_TAB: return L"Tab";
    case VK_NUMLOCK: return L"Num Lock";
    case VK_SNAPSHOT: return L"Print Screen";
    case VK_DIVIDE: return L"Num /";
    }
    if (vk >= VK_F1 && vk <= VK_F24) { swprintf(buf, cap, L"F%u", vk - VK_F1 + 1); return buf; }
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) { swprintf(buf, cap, L"Num %u", vk - VK_NUMPAD0); return buf; }
    UINT scan = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    if (scan && GetKeyNameTextW((LONG)(scan << 16), buf, cap) > 0) return buf;
    swprintf(buf, cap, L"Key %u", vk);
    return buf;
}

std::wstring HotkeyToText(const Hotkey& h) {
    if (!h.vk) return L"None";
    std::wstring s;
    if (h.mods & MOD_CONTROL) s += L"Ctrl + ";
    if (h.mods & MOD_ALT) s += L"Alt + ";
    if (h.mods & MOD_SHIFT) s += L"Shift + ";
    if (h.mods & MOD_WIN) s += L"Win + ";
    wchar_t buf[64];
    s += KeyName(h.vk, buf, 64);
    return s;
}

// ---------------------------------------------------------------------------
static std::wstring B(bool v) { return v ? L"1" : L"0"; }
static std::wstring I(long long v) { return std::to_wstring(v); }

static std::wstring Escape(const std::wstring& v) {
    std::wstring o;
    for (wchar_t c : v) {
        if (c == L'\\') o += L"\\\\";
        else if (c == L'\n') o += L"\\n";
        else if (c == L'\r') {}
        else o += c;
    }
    return o;
}
static std::wstring Unescape(const std::wstring& v) {
    std::wstring o;
    for (size_t i = 0; i < v.size(); i++) {
        if (v[i] == L'\\' && i + 1 < v.size()) {
            wchar_t n = v[++i];
            o += (n == L'n') ? L'\n' : n;
        } else o += v[i];
    }
    return o;
}

std::wstring SettingsToText(const Settings& s, bool includeWebhook, bool includeWindow) {
    std::wstring t = L"[Echo]\n";
    auto kv = [&](const wchar_t* k, const std::wstring& v) { t += k; t += L"="; t += v; t += L"\n"; };
    wchar_t sp[32]; swprintf(sp, 32, L"%.4g", s.speed);
    kv(L"speed", sp);
    kv(L"continuous", B(s.continuous));
    kv(L"repeat", I(s.repeatCount));
    kv(L"loop_delay_ms", I(s.loopDelayMs));
    kv(L"mouse_mode", I(s.mouseMode));
    kv(L"record_moves", B(s.recordMoves));
    kv(L"always_on_top", B(s.alwaysOnTop));
    kv(L"esc_stops", B(s.escStops));
    kv(L"listen_injected", B(s.listenInjected));
    kv(L"hotkey_record", I(s.hkRecord.vk) + L"," + I(s.hkRecord.mods));
    kv(L"hotkey_play", I(s.hkPlay.vk) + L"," + I(s.hkPlay.mods));
    kv(L"hotkey_script", I(s.hkScript.vk) + L"," + I(s.hkScript.mods));
    kv(L"script", Escape(s.scriptPath));
    if (includeWebhook) {
        t += L"\n[Webhook]\n";
        kv(L"enabled", B(s.whEnabled));
        kv(L"url", Escape(s.whUrl));
        kv(L"every_n_loops", I(s.whEveryN));
        kv(L"note", Escape(s.whNote));
        kv(L"half_size", B(s.whHalfSize));
        kv(L"ping_on_finish", B(s.whPing));
        kv(L"capture", I(s.captureMode));
        kv(L"ffmpeg_path", Escape(s.ffmpegPath));
    }
    if (includeWindow) {
        t += L"\n[Window]\n";
        kv(L"x", I(s.winX));
        kv(L"y", I(s.winY));
    }
    return t;
}

void SettingsFromText(Settings& s, const std::wstring& text) {
    std::map<std::wstring, std::wstring> m;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t end = text.find(L'\n', pos);
        if (end == std::wstring::npos) end = text.size();
        std::wstring line = text.substr(pos, end - pos);
        pos = end + 1;
        while (!line.empty() && (line.back() == L'\r' || line.back() == L' ')) line.pop_back();
        if (line.empty() || line[0] == L'[' || line[0] == L';' || line[0] == L'#') continue;
        size_t eq = line.find(L'=');
        if (eq == std::wstring::npos) continue;
        m[line.substr(0, eq)] = line.substr(eq + 1);
    }
    auto has = [&](const wchar_t* k) { return m.count(k) > 0; };
    auto gi = [&](const wchar_t* k, int& out, int lo, int hi) {
        if (!has(k)) return;
        int v = _wtoi(m[k].c_str());
        out = v < lo ? lo : (v > hi ? hi : v);
    };
    auto gb = [&](const wchar_t* k, bool& out) { if (has(k)) out = _wtoi(m[k].c_str()) != 0; };
    auto gs = [&](const wchar_t* k, std::wstring& out) { if (has(k)) out = Unescape(m[k]); };
    auto gh = [&](const wchar_t* k, Hotkey& out) {
        if (!has(k)) return;
        unsigned vk = 0, mods = 0;
        if (swscanf(m[k].c_str(), L"%u,%u", &vk, &mods) >= 1 && vk < 256) {
            out.vk = vk; out.mods = mods & (MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_WIN);
        }
    };
    if (has(L"speed")) {
        double v = _wtof(m[L"speed"].c_str());
        if (v >= 0.1 && v <= 100.0) s.speed = v;
    }
    gb(L"continuous", s.continuous);
    gi(L"repeat", s.repeatCount, 1, 1000000);
    gi(L"loop_delay_ms", s.loopDelayMs, 0, 3600000);
    gi(L"mouse_mode", s.mouseMode, 0, 1);
    gb(L"record_moves", s.recordMoves);
    gb(L"always_on_top", s.alwaysOnTop);
    gb(L"esc_stops", s.escStops);
    gb(L"listen_injected", s.listenInjected);
    gh(L"hotkey_record", s.hkRecord);
    gh(L"hotkey_play", s.hkPlay);
    gh(L"hotkey_script", s.hkScript);
    gs(L"script", s.scriptPath);
    gb(L"enabled", s.whEnabled);
    gs(L"url", s.whUrl);
    gi(L"every_n_loops", s.whEveryN, 1, 100000);
    gs(L"note", s.whNote);
    gb(L"half_size", s.whHalfSize);
    gb(L"ping_on_finish", s.whPing);
    gi(L"capture", s.captureMode, 0, 1);
    gs(L"ffmpeg_path", s.ffmpegPath);
    if (has(L"x")) s.winX = _wtoi(m[L"x"].c_str());
    if (has(L"y")) s.winY = _wtoi(m[L"y"].c_str());
}

bool LoadSettingsFile(Settings& s, const std::wstring& path) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD size = GetFileSize(f, nullptr);
    if (size == INVALID_FILE_SIZE || size > 1024 * 1024) { CloseHandle(f); return false; }
    std::string data(size, '\0');
    DWORD got = 0;
    BOOL ok = ReadFile(f, data.data(), size, &got, nullptr);
    CloseHandle(f);
    if (!ok) return false;
    data.resize(got);
    if (data.size() >= 3 && (unsigned char)data[0] == 0xEF) data.erase(0, 3);  // UTF-8 BOM
    SettingsFromText(s, FromUtf8(data));
    return true;
}

bool SaveSettingsFile(const Settings& s, const std::wstring& path) {
    std::string data = ToUtf8(SettingsToText(s, true, false));
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD wrote = 0;
    BOOL ok = WriteFile(f, data.data(), (DWORD)data.size(), &wrote, nullptr);
    CloseHandle(f);
    return ok && wrote == data.size();
}

void SaveAppSettings() {
    if (g_compiledMode) return;
    std::string data;
    {
        std::lock_guard<std::mutex> lk(g_setMutex);
        data = ToUtf8(SettingsToText(g_set, true, true));
    }
    std::wstring path = g_exeDir + L"\\echo.ini";
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD wrote = 0;
    WriteFile(f, data.data(), (DWORD)data.size(), &wrote, nullptr);
    CloseHandle(f);
}
