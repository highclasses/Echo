// Echo - webhook: screenshot (ffmpeg or built-in) and Discord-style embed upload.
#include "gdip.h"
#include <winhttp.h>
#include <urlmon.h>
#include <cstdio>
#include <ctime>
#include <thread>

namespace {

std::atomic<bool> g_busy{ false };
std::atomic<bool> g_downloading{ false };

const wchar_t* kFfmpegUrl = L"https://www.gyan.dev/ffmpeg/builds/ffmpeg-release-essentials.zip";

void PostStatus(UINT msg, const std::wstring& text) {
    if (g_hMain) PostMessageW(g_hMain, msg, 0, (LPARAM)new std::wstring(text));
}

bool FileExists(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring TempDir() {
    wchar_t buf[MAX_PATH];
    DWORD n = GetTempPathW(MAX_PATH, buf);
    std::wstring t(buf, n);
    if (!t.empty() && t.back() == L'\\') t.pop_back();
    return t;
}

bool RunHidden(const std::wstring& cmd, DWORD timeoutMs, DWORD& exitCode) {
    STARTUPINFOW si{ sizeof(si) };
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    std::wstring c = cmd;
    if (!CreateProcessW(nullptr, c.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        return false;
    bool done = WaitForSingleObject(pi.hProcess, timeoutMs) == WAIT_OBJECT_0;
    if (!done) TerminateProcess(pi.hProcess, 1);
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return done;
}

// --- Screenshots -----------------------------------------------------------

bool GetEncoderClsid(const wchar_t* mime, CLSID& out) {
    UINT num = 0, size = 0;
    Gdiplus::GetImageEncodersSize(&num, &size);
    if (!size) return false;
    std::vector<BYTE> buf(size);
    auto* enc = reinterpret_cast<Gdiplus::ImageCodecInfo*>(buf.data());
    Gdiplus::GetImageEncoders(num, size, enc);
    for (UINT i = 0; i < num; i++)
        if (wcscmp(enc[i].MimeType, mime) == 0) { out = enc[i].Clsid; return true; }
    return false;
}

bool CaptureBuiltin(const std::wstring& out, bool half) {
    int x = GetSystemMetrics(SM_XVIRTUALSCREEN), y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int w = GetSystemMetrics(SM_CXVIRTUALSCREEN), h = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    int ow = half ? w / 2 : w, oh = half ? h / 2 : h;
    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateCompatibleBitmap(screen, ow, oh);
    HGDIOBJ old = SelectObject(mem, bmp);
    if (half) {
        SetStretchBltMode(mem, HALFTONE);
        SetBrushOrgEx(mem, 0, 0, nullptr);
        StretchBlt(mem, 0, 0, ow, oh, screen, x, y, w, h, SRCCOPY | CAPTUREBLT);
    } else {
        BitBlt(mem, 0, 0, w, h, screen, x, y, SRCCOPY | CAPTUREBLT);
    }
    SelectObject(mem, old);
    bool ok = false;
    {
        Gdiplus::Bitmap img(bmp, nullptr);
        CLSID clsid;
        if (GetEncoderClsid(L"image/jpeg", clsid)) {
            Gdiplus::EncoderParameters p{};
            ULONG quality = 85;
            p.Count = 1;
            p.Parameter[0].Guid = Gdiplus::EncoderQuality;
            p.Parameter[0].Type = Gdiplus::EncoderParameterValueTypeLong;
            p.Parameter[0].NumberOfValues = 1;
            p.Parameter[0].Value = &quality;
            ok = img.Save(out.c_str(), &clsid, &p) == Gdiplus::Ok;
        }
    }
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    return ok;
}

bool CaptureFfmpeg(const std::wstring& ff, const std::wstring& out, bool half) {
    DeleteFileW(out.c_str());
    std::wstring cmd = L"\"" + ff + L"\" -hide_banner -loglevel error -y -f gdigrab -framerate 1 -i desktop -frames:v 1 ";
    if (half) cmd += L"-vf scale=iw/2:-2 ";
    cmd += L"-q:v 3 \"" + out + L"\"";
    DWORD code = 1;
    return RunHidden(cmd, 20000, code) && code == 0 && FileExists(out);
}

// --- HTTP ------------------------------------------------------------------

bool ReadFileBytes(const std::wstring& path, std::string& out) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD size = GetFileSize(f, nullptr), got = 0;
    if (size == INVALID_FILE_SIZE || size > 64 * 1024 * 1024) { CloseHandle(f); return false; }
    out.resize(size);
    BOOL ok = ReadFile(f, out.data(), size, &got, nullptr);
    CloseHandle(f);
    return ok && got == size;
}

bool HttpPost(const std::wstring& url, const std::string& body, const std::wstring& contentType,
              DWORD& status, std::wstring& err) {
    URL_COMPONENTS uc{ sizeof(uc) };
    wchar_t host[256] = {}, path[2048] = {};
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;  uc.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) { err = L"That webhook URL isn't valid."; return false; }
    if (uc.nScheme != INTERNET_SCHEME_HTTPS) { err = L"The webhook URL must start with https://"; return false; }

    bool ok = false;
    HINTERNET s = WinHttpOpen(L"Echo/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) s = WinHttpOpen(L"Echo/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    HINTERNET c = s ? WinHttpConnect(s, host, uc.nPort, 0) : nullptr;
    HINTERNET r = c ? WinHttpOpenRequest(c, L"POST", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : nullptr;
    if (r) {
        WinHttpSetTimeouts(r, 10000, 10000, 30000, 30000);
        std::wstring hdr = L"Content-Type: " + contentType;
        if (WinHttpSendRequest(r, hdr.c_str(), (DWORD)-1, (void*)body.data(), (DWORD)body.size(), (DWORD)body.size(), 0) &&
            WinHttpReceiveResponse(r, nullptr)) {
            DWORD sz = sizeof(status);
            WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
            ok = true;
        } else {
            err = L"Couldn't reach the webhook (error " + std::to_wstring(GetLastError()) + L").";
        }
    } else if (err.empty()) {
        err = L"Couldn't open a connection.";
    }
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    if (s) WinHttpCloseHandle(s);
    return ok;
}

std::string JsonStr(const std::wstring& w) {
    std::string s = ToUtf8(w), o = "\"";
    for (unsigned char ch : s) {
        switch (ch) {
        case '"': o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        case '\n': o += "\\n"; break;
        case '\r': break;
        case '\t': o += "\\t"; break;
        default:
            if (ch < 0x20) { char b[8]; sprintf_s(b, "\\u%04x", ch); o += b; }
            else o += (char)ch;
        }
    }
    return o + "\"";
}

std::string Field(const wchar_t* name, const std::wstring& value, bool inl = true) {
    return "{\"name\":" + JsonStr(name) + ",\"value\":" + JsonStr(value.empty() ? L"-" : value) +
           ",\"inline\":" + (inl ? "true" : "false") + "}";
}

std::wstring Commas(long long v) {
    std::wstring s = std::to_wstring(v);
    for (int i = (int)s.size() - 3; i > 0; i -= 3) s.insert((size_t)i, L",");
    return s;
}

std::string IsoNow() {
    time_t t = time(nullptr);
    tm g{};
    gmtime_s(&g, &t);
    char b[32];
    strftime(b, sizeof(b), "%Y-%m-%dT%H:%M:%SZ", &g);
    return b;
}

struct WhConfig {
    std::wstring url, note, ffmpeg;
    int everyN = 1, capture = CAPTURE_FFMPEG;
    bool enabled = false, half = false, ping = false;
};

WhConfig Snapshot() {
    std::lock_guard<std::mutex> lk(g_setMutex);
    WhConfig c;
    c.url = g_set.whUrl; c.note = g_set.whNote; c.ffmpeg = g_set.ffmpegPath;
    c.everyN = std::max(1, g_set.whEveryN); c.capture = g_set.captureMode;
    c.enabled = g_set.whEnabled; c.half = g_set.whHalfSize; c.ping = g_set.whPing;
    return c;
}

void SendReport(LoopReport r, WhConfig cfg) {
    // 1. Screenshot
    std::wstring shot = TempDir() + L"\\echo_shot_" + std::to_wstring(GetCurrentThreadId()) + L".jpg";
    std::wstring method;
    bool haveShot = false;
    if (cfg.capture == CAPTURE_FFMPEG) {
        std::wstring ff = FindFfmpeg();
        if (!ff.empty() && CaptureFfmpeg(ff, shot, cfg.half)) { haveShot = true; method = L"ffmpeg"; }
    }
    if (!haveShot && CaptureBuiltin(shot, cfg.half)) {
        haveShot = true;
        method = cfg.capture == CAPTURE_FFMPEG ? L"built-in (ffmpeg not found)" : L"built-in";
    }
    std::string img;
    if (haveShot && !ReadFileBytes(shot, img)) haveShot = false;
    DeleteFileW(shot.c_str());

    // 2. Embed
    std::wstring headline;
    int color = 0x7C6CFF;
    switch (r.kind) {
    case 0: headline = L"\u2705 Loop " + Commas(r.loop) + L" finished"; break;
    case 1: headline = L"\U0001F3C1 Playback finished after " + Commas(r.loop) + (r.loop == 1 ? L" loop" : L" loops"); color = 0x3DDC84; break;
    case 2: headline = L"\u23F9\uFE0F Playback stopped after " + Commas(r.loop) + (r.loop == 1 ? L" loop" : L" loops"); color = 0xFF4D5E; break;
    case 4: headline = L"\U0001F4E3 " + (r.text.empty() ? L"Message from your macro" : r.text); break;
    case 5: headline = L"⏹️ " + r.text; color = 0xFF4D5E; break;
    default: headline = L"\U0001F9EA Test message - your webhook works"; break;
    }
    std::wstring desc = headline;
    if (!cfg.note.empty()) desc += L"\n" + cfg.note;

    wchar_t speed[32];
    swprintf(speed, 32, L"%gx", r.speed);
    std::wstring loopTxt = r.totalLoops > 0 ? Commas(r.loop) + L" / " + Commas(r.totalLoops)
                                            : Commas(r.loop) + L"  (continuous)";
    std::string fields;
    if (r.kind >= 4) {   // from a step script: just the macro and how long it has run
        fields = Field(L"Macro", r.macroName);
        fields += "," + Field(L"Running for", FormatDuration(r.elapsedMs));
    } else {
    fields = Field(L"Loop", loopTxt);
    fields += "," + Field(L"Elapsed", FormatDuration(r.elapsedMs));
    if (r.kind == 0) fields += "," + Field(L"This loop", FormatDuration(r.loopMs));
    if (r.loop > 0) fields += "," + Field(L"Average loop", FormatDuration(r.elapsedMs / r.loop));
    if (r.totalLoops > 0 && r.loop > 0 && r.loop < r.totalLoops && r.kind == 0)
        fields += "," + Field(L"Time left", L"~" + FormatDuration(r.elapsedMs / r.loop * (r.totalLoops - r.loop)));
    fields += "," + Field(L"Speed", speed);
    fields += "," + Field(L"Macro", r.macroName.empty() ? L"Unsaved recording" : r.macroName);
    fields += "," + Field(L"Events", Commas((long long)r.events));
    if (r.kind == 0 && cfg.everyN > 1) fields += "," + Field(L"Reports", L"Every " + Commas(cfg.everyN) + L" loops");
    }

    std::wstring footer = L"Echo";
    if (haveShot) footer += L"  \u2022  Screenshot: " + method;
    else footer += L"  \u2022  No screenshot (capture failed)";

    std::string payload = "{\"username\":\"Echo\",\"embeds\":[{\"title\":\"Echo\",\"description\":" + JsonStr(desc) +
                          ",\"color\":" + std::to_string(color) + ",\"fields\":[" + fields + "]" +
                          (haveShot ? ",\"image\":{\"url\":\"attachment://echo.jpg\"}" : "") +
                          ",\"footer\":{\"text\":" + JsonStr(footer) + "},\"timestamp\":\"" + IsoNow() + "\"}]}";

    // 3. multipart/form-data body
    char bnd[64];
    sprintf_s(bnd, "----EchoBoundary%08X%08X", GetTickCount(), GetCurrentThreadId());
    std::string b = bnd, body;
    body += "--" + b + "\r\nContent-Disposition: form-data; name=\"payload_json\"\r\nContent-Type: application/json\r\n\r\n" + payload + "\r\n";
    if (haveShot)
        body += "--" + b + "\r\nContent-Disposition: form-data; name=\"files[0]\"; filename=\"echo.jpg\"\r\nContent-Type: image/jpeg\r\n\r\n" + img + "\r\n";
    body += "--" + b + "--\r\n";

    DWORD status = 0;
    std::wstring err;
    std::wstring when = r.kind == 3 ? L"Test" : r.kind == 4 ? L"Script message" : (r.kind == 0 ? L"Loop " + Commas(r.loop) : L"Final report");
    if (!HttpPost(cfg.url, body, L"multipart/form-data; boundary=" + FromUtf8(b), status, err))
        PostStatus(WM_APP_WHSTATUS, when + L": " + err);
    else if (status == 200 || status == 204)
        PostStatus(WM_APP_WHSTATUS, when + L": sent" + (haveShot ? L" with screenshot (" + method + L")" : L" (no screenshot)"));
    else if (status == 429)
        PostStatus(WM_APP_WHSTATUS, when + L": rate limited by Discord - try sending less often");
    else if (status == 413)
        PostStatus(WM_APP_WHSTATUS, when + L": screenshot too large - turn on Half size");
    else if (status == 401 || status == 404)
        PostStatus(WM_APP_WHSTATUS, when + L": webhook not found - check the URL");
    else
        PostStatus(WM_APP_WHSTATUS, when + L": failed (HTTP " + std::to_wstring(status) + L")");
}

// --- ffmpeg download -------------------------------------------------------

class Progress : public IBindStatusCallback {
public:
    ULONG lastPct = 1000;
    STDMETHODIMP QueryInterface(REFIID riid, void** p) override {
        if (riid == IID_IUnknown || riid == IID_IBindStatusCallback) { *p = this; return S_OK; }
        *p = nullptr; return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return 1; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }
    STDMETHODIMP OnStartBinding(DWORD, IBinding*) override { return S_OK; }
    STDMETHODIMP GetPriority(LONG*) override { return E_NOTIMPL; }
    STDMETHODIMP OnLowResource(DWORD) override { return S_OK; }
    STDMETHODIMP OnProgress(ULONG done, ULONG total, ULONG, LPCWSTR) override {
        if (total > 0) {
            ULONG pct = (ULONG)((unsigned long long)done * 100 / total);
            if (pct != lastPct) {
                lastPct = pct;
                wchar_t b[96];
                swprintf(b, 96, L"Downloading ffmpeg... %lu%%  (%.0f / %.0f MB)", pct, done / 1048576.0, total / 1048576.0);
                PostStatus(WM_APP_FFSTATUS, b);
            }
        }
        return S_OK;
    }
    STDMETHODIMP OnStopBinding(HRESULT, LPCWSTR) override { return S_OK; }
    STDMETHODIMP GetBindInfo(DWORD*, BINDINFO*) override { return S_OK; }
    STDMETHODIMP OnDataAvailable(DWORD, DWORD, FORMATETC*, STGMEDIUM*) override { return S_OK; }
    STDMETHODIMP OnObjectAvailable(REFIID, IUnknown*) override { return S_OK; }
};

std::wstring FindFileRecursive(const std::wstring& dir, const wchar_t* name) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return {};
    std::wstring found;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        std::wstring p = dir + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) found = FindFileRecursive(p, name);
        else if (!_wcsicmp(fd.cFileName, name)) found = p;
    } while (found.empty() && FindNextFileW(h, &fd));
    FindClose(h);
    return found;
}

void DeleteTree(const std::wstring& dir) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            std::wstring p = dir + L"\\" + fd.cFileName;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) DeleteTree(p);
            else { SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL); DeleteFileW(p.c_str()); }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dir.c_str());
}

DWORD WINAPI DownloadThread(void*) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    std::wstring work = TempDir() + L"\\echo_ffmpeg_" + std::to_wstring(GetTickCount());
    std::wstring zip = work + L"\\ffmpeg.zip";
    std::wstring dest = g_exeDir + L"\\ffmpeg";
    CreateDirectoryW(work.c_str(), nullptr);
    PostStatus(WM_APP_FFSTATUS, L"Downloading ffmpeg from gyan.dev...");
    Progress cb;
    HRESULT hr = URLDownloadToFileW(nullptr, kFfmpegUrl, zip.c_str(), 0, &cb);
    if (FAILED(hr)) {
        PostStatus(WM_APP_FFSTATUS, L"Download failed - check your internet connection.");
    } else {
        PostStatus(WM_APP_FFSTATUS, L"Unpacking ffmpeg...");
        wchar_t sys[MAX_PATH];
        GetSystemDirectoryW(sys, MAX_PATH);
        DWORD code = 1;
        std::wstring cmd = L"\"" + std::wstring(sys) + L"\\tar.exe\" -xf \"" + zip + L"\" -C \"" + work + L"\"";
        std::wstring exe;
        if (RunHidden(cmd, 300000, code) && code == 0) exe = FindFileRecursive(work, L"ffmpeg.exe");
        if (exe.empty()) {
            PostStatus(WM_APP_FFSTATUS, L"Couldn't unpack ffmpeg.");
        } else {
            CreateDirectoryW(dest.c_str(), nullptr);
            std::wstring target = dest + L"\\ffmpeg.exe";
            if (MoveFileExW(exe.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED))
                PostStatus(WM_APP_FFSTATUS, L"ffmpeg installed to " + target);
            else
                PostStatus(WM_APP_FFSTATUS, L"Couldn't copy ffmpeg into the Echo folder.");
        }
    }
    DeleteTree(work);
    CoUninitialize();
    g_downloading = false;
    return 0;
}

} // namespace

std::wstring FindFfmpeg() {
    std::wstring custom;
    {
        std::lock_guard<std::mutex> lk(g_setMutex);
        custom = g_set.ffmpegPath;
    }
    if (!custom.empty() && FileExists(custom)) return custom;
    for (const wchar_t* rel : { L"\\ffmpeg\\ffmpeg.exe", L"\\ffmpeg.exe" }) {
        std::wstring p = g_exeDir + rel;
        if (FileExists(p)) return p;
    }
    wchar_t buf[MAX_PATH];
    if (SearchPathW(nullptr, L"ffmpeg.exe", nullptr, MAX_PATH, buf, nullptr)) return buf;
    return {};
}

void FfmpegDownloadAsync() {
    bool expected = false;
    if (!g_downloading.compare_exchange_strong(expected, true)) return;
    HANDLE h = CreateThread(nullptr, 0, DownloadThread, nullptr, 0, nullptr);
    if (h) CloseHandle(h); else g_downloading = false;
}

bool FfmpegDownloading() { return g_downloading.load(); }

void WebhookOnLoop(const LoopReport& r) {
    WhConfig cfg = Snapshot();
    if (!cfg.enabled || cfg.url.empty()) return;
    if (r.kind == 0) {
        if (r.loop % cfg.everyN != 0) return;
        bool expected = false;
        if (!g_busy.compare_exchange_strong(expected, true)) {
            PostStatus(WM_APP_WHSTATUS, L"Loop " + std::to_wstring(r.loop) + L": skipped (previous upload still running)");
            return;
        }
        std::thread([r, cfg] { SendReport(r, cfg); g_busy = false; }).detach();
    } else {
        if (!cfg.ping) return;
        std::thread([r, cfg] { SendReport(r, cfg); }).detach();
    }
}

void WebhookSendTest() {
    WhConfig cfg = Snapshot();
    if (cfg.url.empty()) { PostStatus(WM_APP_WHSTATUS, L"Paste a webhook URL first."); return; }
    LoopReport r;
    r.kind = 3;
    r.loop = g_play.loopsDone.load();
    r.speed = g_set.speed;
    r.events = g_macro.events.size();
    r.macroName = g_macroName;
    r.totalLoops = g_set.continuous ? 0 : g_set.repeatCount;
    PostStatus(WM_APP_WHSTATUS, L"Sending test...");
    std::thread([r, cfg] { SendReport(r, cfg); }).detach();
}

std::atomic<bool> g_scriptBusy{ false };

bool WebhookScript(const std::wstring& macroName, const std::wstring& text, int64_t elapsedMs, bool final, std::wstring& why) {
    WhConfig cfg = Snapshot();
    if (cfg.url.empty()) { why = L"no webhook URL (Settings > Webhook)"; return false; }
    if (!cfg.enabled) { why = L"the webhook is turned off (Settings > Webhook)"; return false; }
    if (final && !cfg.ping) { why = L"finish pings are off"; return false; }
    LoopReport r;
    r.kind = final ? 5 : 4;
    r.text = text;
    r.macroName = macroName;
    r.elapsedMs = elapsedMs;
    if (final) {   // the last message: wait for it, Echo may be about to close (--script)
        SendReport(r, cfg);
        return true;
    }
    bool expected = false;
    if (!g_scriptBusy.compare_exchange_strong(expected, true)) { why = L"the last one is still sending"; return false; }
    std::thread([r, cfg] { SendReport(r, cfg); g_scriptBusy = false; }).detach();
    return true;
}
