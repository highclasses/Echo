// Echo - .echo macro files and compiling a macro into a stand-alone exe.
#include "common.h"

namespace {

const char kMagic[4] = { 'E', 'C', 'H', 'O' };
const uint32_t kVersion = 1;
const char kPackMagic[8] = { 'E', 'C', 'H', 'O', 'P', 'A', 'C', 'K' };

#pragma pack(push, 1)
struct FileHeader {
    char     magic[4];
    uint32_t version;
    int64_t  durationUs;
    uint64_t count;
};
struct PackFooter {
    uint64_t macroSize;
    uint64_t settingsSize;
    char     magic[8];
};
#pragma pack(pop)

std::string SerializeMacro(const Macro& m) {
    FileHeader h{};
    memcpy(h.magic, kMagic, 4);
    h.version = kVersion;
    h.durationUs = m.durationUs;
    h.count = m.events.size();
    std::string out(sizeof(h) + m.events.size() * sizeof(Ev), '\0');
    memcpy(out.data(), &h, sizeof(h));
    if (!m.events.empty()) memcpy(out.data() + sizeof(h), m.events.data(), m.events.size() * sizeof(Ev));
    return out;
}

bool DeserializeMacro(const char* data, size_t size, Macro& m) {
    if (size < sizeof(FileHeader)) return false;
    FileHeader h;
    memcpy(&h, data, sizeof(h));
    if (memcmp(h.magic, kMagic, 4) != 0 || h.version != kVersion) return false;
    if (h.count > (size - sizeof(h)) / sizeof(Ev)) return false;
    Macro tmp;
    tmp.durationUs = h.durationUs < 0 ? 0 : h.durationUs;
    tmp.events.resize((size_t)h.count);
    if (h.count) memcpy(tmp.events.data(), data + sizeof(h), (size_t)h.count * sizeof(Ev));
    // Basic sanity: known types and non-decreasing times.
    int64_t last = 0;
    for (const Ev& e : tmp.events) {
        if (e.type < EV_KEYDOWN || e.type > EV_HWHEEL || e.t < last) return false;
        last = e.t;
    }
    if (tmp.durationUs < last) tmp.durationUs = last;
    m = std::move(tmp);
    return true;
}

bool ReadWholeFile(const std::wstring& path, std::string& out, size_t maxSize) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(f, &sz) || (uint64_t)sz.QuadPart > maxSize) { CloseHandle(f); return false; }
    out.resize((size_t)sz.QuadPart);
    DWORD got = 0;
    size_t off = 0;
    bool ok = true;
    while (off < out.size()) {
        DWORD chunk = (DWORD)std::min<size_t>(out.size() - off, 64 * 1024 * 1024);
        if (!ReadFile(f, out.data() + off, chunk, &got, nullptr) || got == 0) { ok = false; break; }
        off += got;
    }
    CloseHandle(f);
    return ok;
}

bool WriteWholeFile(const std::wstring& path, const std::string& data) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    size_t off = 0;
    bool ok = true;
    while (off < data.size()) {
        DWORD chunk = (DWORD)std::min<size_t>(data.size() - off, 64 * 1024 * 1024), wrote = 0;
        if (!WriteFile(f, data.data() + off, chunk, &wrote, nullptr) || wrote == 0) { ok = false; break; }
        off += wrote;
    }
    CloseHandle(f);
    return ok;
}

// Size of the plain program inside an exe (without an appended macro).
size_t ProgramSize(const std::string& exe) {
    if (exe.size() < sizeof(PackFooter)) return exe.size();
    PackFooter f;
    memcpy(&f, exe.data() + exe.size() - sizeof(f), sizeof(f));
    if (memcmp(f.magic, kPackMagic, 8) != 0) return exe.size();
    uint64_t payload = f.macroSize + f.settingsSize + sizeof(f);
    if (payload > exe.size()) return exe.size();
    return exe.size() - (size_t)payload;
}

} // namespace

bool SaveMacroFile(const Macro& m, const std::wstring& path) {
    return WriteWholeFile(path, SerializeMacro(m));
}

bool LoadMacroFile(Macro& m, const std::wstring& path) {
    std::string data;
    if (!ReadWholeFile(path, data, (size_t)2 * 1024 * 1024 * 1024)) return false;
    return DeserializeMacro(data.data(), data.size(), m);
}

bool CompileMacroExe(const Macro& m, const Settings& s, const std::wstring& outPath, std::wstring& err) {
    if (m.events.empty()) { err = L"Record or open a macro first."; return false; }
    std::string exe;
    if (!ReadWholeFile(g_exePath, exe, (size_t)512 * 1024 * 1024)) { err = L"Could not read Echo.exe."; return false; }
    exe.resize(ProgramSize(exe));
    std::string macro = SerializeMacro(m);
    std::string settings = ToUtf8(SettingsToText(s, false, false));   // never embeds the webhook URL
    PackFooter f{};
    f.macroSize = macro.size();
    f.settingsSize = settings.size();
    memcpy(f.magic, kPackMagic, 8);
    exe += macro;
    exe += settings;
    exe.append(reinterpret_cast<const char*>(&f), sizeof(f));
    if (!WriteWholeFile(outPath, exe)) { err = L"Could not write the file."; return false; }
    return true;
}

bool LoadEmbeddedMacro(Macro& m, Settings& s) {
    HANDLE f = CreateFileW(g_exePath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    PackFooter foot{};
    DWORD got = 0;
    bool ok = GetFileSizeEx(f, &sz) && (uint64_t)sz.QuadPart > sizeof(foot);
    if (ok) {
        LARGE_INTEGER pos; pos.QuadPart = sz.QuadPart - (LONGLONG)sizeof(foot);
        ok = SetFilePointerEx(f, pos, nullptr, FILE_BEGIN) && ReadFile(f, &foot, sizeof(foot), &got, nullptr) &&
             got == sizeof(foot) && memcmp(foot.magic, kPackMagic, 8) == 0 &&
             foot.macroSize + foot.settingsSize + sizeof(foot) < (uint64_t)sz.QuadPart;
    }
    std::string macro, settings;
    if (ok) {
        LARGE_INTEGER pos;
        pos.QuadPart = sz.QuadPart - (LONGLONG)(sizeof(foot) + foot.macroSize + foot.settingsSize);
        macro.resize((size_t)foot.macroSize);
        settings.resize((size_t)foot.settingsSize);
        ok = SetFilePointerEx(f, pos, nullptr, FILE_BEGIN) &&
             ReadFile(f, macro.data(), (DWORD)macro.size(), &got, nullptr) && got == macro.size() &&
             (settings.empty() || (ReadFile(f, settings.data(), (DWORD)settings.size(), &got, nullptr) && got == settings.size()));
    }
    CloseHandle(f);
    if (!ok || !DeserializeMacro(macro.data(), macro.size(), m)) return false;
    SettingsFromText(s, FromUtf8(settings));
    return true;
}
