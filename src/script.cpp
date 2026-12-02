// Echo - step scripts (.steps files): find pictures on screen, click, wait, press and hold keys.
//
// One command per line, "#" starts a comment, "name:" marks a point you can jump to.
//   images <folder>           where the pictures are (relative to the script, then to Echo.exe)
//   match <0-1>               how closely a picture must match (default 0.8)
//   scan <seconds>            time between screen checks (default 0.3)
//   area primary|all          search the main monitor (default) or every monitor
//   res <W>x<H>               resolution the pictures were cropped at (optional, makes the first search faster)
//   sizes <min>-<max>         picture sizes to try, in percent (default 40-250)
//   wait <time>               e.g. wait 2   wait 500ms   wait 10-18 (random)
//   find <pic> [<pic>...] [timeout <time>] [else <point>]
//                             wait until any of the pictures is on screen
//   click [<pic>|last] [right|double]
//                             click where the picture was last seen (finds it first if never seen)
//   tap <key>[+<key>]         press and release (keys together with +)
//   hold <key>[+<key>] <time> hold keys down, e.g. hold w+s 1-15
//   randomkey <k>|<k>|... [<time>]
//                             tap one random key, or hold it for <time>
//   watch <pic> [<pic>...] goto <point>
//                             from now on, jump to <point> as soon as a picture appears
//   unwatch                   stop watching
//   autoclick <pic> [<pic>...]
//                             from now on, click a picture whenever it appears, then carry on
//   autoclick off             stop auto-clicking
//   on <pic> [<pic>...] click|stop|restart|webhook|goto <point>
//                             a rule for the rest of the run: whenever the picture appears, click it,
//                             stop the script, restart from the top, send it to the Discord webhook,
//                             or jump to <point>. All but click and stop fire once when the picture
//                             appears and again only after it has gone.
//   on off                    remove all rules
//   webhook [<text>]          send a screenshot (and the text) to the Discord webhook
//   goto <point>   log <text>   stop
// Picture names with spaces go in quotes: find "1 Play".
#include "common.h"
#include "vision.h"
#include <map>
#include <algorithm>
#include <random>
#include <cwctype>
#include <cmath>
#include <mmsystem.h>
#include <cstdio>
#include <share.h>

namespace {

struct Key { WORD vk = 0; WORD scan = 0; bool ext = false; };

struct Step {
    int line = 0;
    std::vector<std::wstring> tok;   // tok[0] is the lower-case command
    std::wstring text;               // original text, for the status line
};

struct Script {
    std::wstring path, name, imageDir;
    std::vector<Step> steps;
    std::map<std::wstring, int> labels;
    double match = 0.9, scan = 0.3, refH = 0, minScale = 0.4, maxScale = 2.5;
    bool allMonitors = false;
};

std::wstring Lower(std::wstring s) { for (auto& c : s) c = (wchar_t)towlower(c); return s; }

std::wstring Trim(const std::wstring& s) {
    size_t a = s.find_first_not_of(L" \t\r\n"), b = s.find_last_not_of(L" \t\r\n");
    return a == std::wstring::npos ? L"" : s.substr(a, b - a + 1);
}

// Splits on spaces; "quoted text" is one token (for picture names with spaces, like "1 Play").
std::vector<std::wstring> Split(const std::wstring& s) {
    std::vector<std::wstring> out;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && iswspace(s[i])) i++;
        if (i >= s.size()) break;
        if (s[i] == L'"') {
            size_t j = s.find(L'"', i + 1);
            if (j == std::wstring::npos) j = s.size();
            out.push_back(s.substr(i + 1, j - i - 1));
            i = j + 1;
            continue;
        }
        size_t j = i;
        while (j < s.size() && !iswspace(s[j])) j++;
        out.push_back(s.substr(i, j - i));
        i = j;
    }
    return out;
}

// "on <picture>... click|stop|restart|goto <point>": index one past the last picture, or 0 if malformed.
size_t OnPicsEnd(const std::vector<std::wstring>& t) {
    if (t.size() >= 4 && Lower(t[t.size() - 2]) == L"goto") return t.size() - 2;
    if (t.size() >= 3) {
        std::wstring a = Lower(t.back());
        if (a == L"click" || a == L"stop" || a == L"restart" || a == L"webhook") return t.size() - 1;
    }
    return 0;
}

bool FileExists(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
bool DirExists(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
std::wstring DirOf(const std::wstring& p) { size_t s = p.find_last_of(L"\\/"); return s == std::wstring::npos ? L"." : p.substr(0, s); }
std::wstring NameOf(const std::wstring& p) { size_t s = p.find_last_of(L"\\/"); return s == std::wstring::npos ? p : p.substr(s + 1); }

// "2" "2s" "500ms" "1.5m" "10-18" "0.2-1.9s" -> seconds
bool ParseOne(std::wstring s, double& v) {
    double mul = 1;
    s = Lower(s);
    if (s.size() > 2 && s.compare(s.size() - 2, 2, L"ms") == 0) { mul = 0.001; s.resize(s.size() - 2); }
    else if (!s.empty() && s.back() == L's') s.pop_back();
    else if (!s.empty() && s.back() == L'm') { mul = 60; s.pop_back(); }
    if (s.empty()) return false;
    wchar_t* end = nullptr;
    v = wcstod(s.c_str(), &end) * mul;
    return end && *end == 0 && v >= 0;
}
bool ParseDur(const std::wstring& s, double& a, double& b) {
    size_t dash = s.find(L'-');
    if (dash == std::wstring::npos) { if (!ParseOne(s, a)) return false; b = a; return true; }
    std::wstring lo = s.substr(0, dash), hi = s.substr(dash + 1);
    // allow a unit only at the end ("1-15s") by copying it to the low part
    size_t u = hi.find_first_not_of(L"0123456789.");
    if (u != std::wstring::npos && lo.find_first_not_of(L"0123456789.") == std::wstring::npos) lo += hi.substr(u);
    if (!ParseOne(lo, a) || !ParseOne(hi, b)) return false;
    if (b < a) std::swap(a, b);
    return true;
}

bool ParseKey(std::wstring s, Key& k) {
    s = Lower(s);
    static const std::map<std::wstring, std::pair<WORD, bool>> named = {
        { L"space", { VK_SPACE, false } }, { L"enter", { VK_RETURN, false } }, { L"tab", { VK_TAB, false } },
        { L"esc", { VK_ESCAPE, false } }, { L"escape", { VK_ESCAPE, false } }, { L"backspace", { VK_BACK, false } },
        { L"shift", { VK_LSHIFT, false } }, { L"ctrl", { VK_LCONTROL, false } }, { L"alt", { VK_LMENU, false } },
        { L"up", { VK_UP, true } }, { L"down", { VK_DOWN, true } }, { L"left", { VK_LEFT, true } }, { L"right", { VK_RIGHT, true } },
        { L"delete", { VK_DELETE, true } }, { L"insert", { VK_INSERT, true } }, { L"home", { VK_HOME, true } }, { L"end", { VK_END, true } },
        { L"pageup", { VK_PRIOR, true } }, { L"pagedown", { VK_NEXT, true } },
    };
    auto it = named.find(s);
    if (it != named.end()) { k.vk = it->second.first; k.ext = it->second.second; }
    else if (s.size() == 1 && ((s[0] >= L'a' && s[0] <= L'z') || (s[0] >= L'0' && s[0] <= L'9'))) k.vk = (WORD)towupper(s[0]);
    else if (s.size() >= 2 && s[0] == L'f' && _wtoi(s.c_str() + 1) >= 1 && _wtoi(s.c_str() + 1) <= 24) k.vk = (WORD)(VK_F1 + _wtoi(s.c_str() + 1) - 1);
    else return false;
    k.scan = (WORD)MapVirtualKeyW(k.vk, MAPVK_VK_TO_VSC);
    return true;
}
bool ParseKeys(const std::wstring& s, std::vector<Key>& out, wchar_t sep) {
    out.clear();
    size_t i = 0;
    while (i <= s.size()) {
        size_t j = s.find(sep, i);
        if (j == std::wstring::npos) j = s.size();
        Key k;
        if (!ParseKey(s.substr(i, j - i), k)) return false;
        out.push_back(k);
        i = j + 1;
    }
    return !out.empty();
}

std::wstring PicName(const std::wstring& s) {
    std::wstring l = Lower(s);
    if (l.size() < 4 || (l.compare(l.size() - 4, 4, L".png") != 0 && l.compare(l.size() - 4, 4, L".jpg") != 0 &&
                         l.compare(l.size() - 4, 4, L".bmp") != 0)) l += L".png";
    return l;
}

bool ReadText(const std::wstring& path, std::wstring& out) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD size = GetFileSize(f, nullptr), got = 0;
    if (size > 4 * 1024 * 1024) { CloseHandle(f); return false; }
    std::string d(size, '\0');
    ReadFile(f, d.data(), size, &got, nullptr);
    CloseHandle(f);
    d.resize(got);
    if (d.size() >= 3 && (unsigned char)d[0] == 0xEF) d.erase(0, 3);
    out = FromUtf8(d);
    return true;
}

// Parses and checks a script. On failure err says which line is wrong.
bool Parse(const std::wstring& path, Script& sc, std::wstring& err) {
    std::wstring text;
    if (!ReadText(path, text)) { err = L"Couldn't open " + NameOf(path); return false; }
    sc.path = path;
    sc.name = NameOf(path);
    size_t dot = sc.name.find_last_of(L'.');
    if (dot != std::wstring::npos) sc.name.resize(dot);
    std::wstring imagesArg = L".";

    int lineNo = 0;
    size_t pos = 0;
    std::vector<std::pair<int, std::wstring>> gotos;   // check labels after reading everything
    while (pos <= text.size()) {
        size_t end = text.find(L'\n', pos);
        if (end == std::wstring::npos) end = text.size();
        std::wstring line = text.substr(pos, end - pos);
        pos = end + 1;
        lineNo++;
        size_t hash = line.find(L'#');
        if (hash != std::wstring::npos) line.resize(hash);
        line = Trim(line);
        if (line.empty()) continue;
        auto tok = Split(line);
        auto bad = [&](const std::wstring& why) { err = L"Line " + std::to_wstring(lineNo) + L": " + why; return false; };
        if (tok.empty()) continue;
        for (const auto& t : tok) if (t.empty()) return bad(L"empty name in quotes");

        if (tok.size() == 1 && tok[0].back() == L':') {
            std::wstring name = Lower(tok[0].substr(0, tok[0].size() - 1));
            if (name.empty()) return bad(L"empty point name");
            if (sc.labels.count(name)) return bad(L"point '" + name + L"' is defined twice");
            sc.labels[name] = (int)sc.steps.size();
            continue;
        }
        std::wstring cmd = Lower(tok[0]);
        tok[0] = cmd;
        double a, b;
        std::vector<Key> keys;

        if (cmd == L"images") { if (tok.size() < 2) return bad(L"images needs a folder"); imagesArg = Trim(line.substr(line.find(L' ') + 1));
            if (imagesArg.size() >= 2 && imagesArg.front() == L'"' && imagesArg.back() == L'"') imagesArg = imagesArg.substr(1, imagesArg.size() - 2);
            continue; }
        if (cmd == L"match") { if (tok.size() != 2 || (a = _wtof(tok[1].c_str())) <= 0 || a > 1) return bad(L"match needs a number from 0.1 to 1"); sc.match = a; continue; }
        if (cmd == L"scan") { if (tok.size() != 2 || !ParseOne(tok[1], a) || a < 0.05) return bad(L"scan needs a time like 0.3"); sc.scan = a; continue; }
        if (cmd == L"area") { if (tok.size() != 2 || (Lower(tok[1]) != L"primary" && Lower(tok[1]) != L"all")) return bad(L"area must be primary or all"); sc.allMonitors = Lower(tok[1]) == L"all"; continue; }
        if (cmd == L"sizes") {
            int lo = 0, hi = 0;
            if (tok.size() != 2 || swscanf(tok[1].c_str(), L"%d-%d", &lo, &hi) != 2 || lo < 25 || hi > 400 || lo > hi)
                return bad(L"sizes looks like 50-200 (percent of the picture's size)");
            sc.minScale = lo / 100.0; sc.maxScale = hi / 100.0; continue;
        }
        if (cmd == L"res") {
            int w = 0, h = 0;
            if (tok.size() != 2 || swscanf(Lower(tok[1]).c_str(), L"%dx%d", &w, &h) != 2 || h < 100) return bad(L"res looks like 1920x1080");
            sc.refH = h; continue;
        }

        if (cmd == L"wait") { if (tok.size() != 2 || !ParseDur(tok[1], a, b)) return bad(L"wait needs a time, e.g. wait 2 or wait 10-18"); }
        else if (cmd == L"find") {
            size_t pics = 0;
            for (size_t i = 1; i < tok.size(); i++) {
                std::wstring l = Lower(tok[i]);
                if (l == L"timeout") { if (i + 1 >= tok.size() || !ParseDur(tok[i + 1], a, b)) return bad(L"timeout needs a time"); i++; }
                else if (l == L"else") { if (i + 1 >= tok.size()) return bad(L"else needs a point name"); gotos.push_back({ lineNo, Lower(tok[i + 1]) }); i++; }
                else pics++;
            }
            if (!pics) return bad(L"find needs at least one picture");
        }
        else if (cmd == L"click") {
            if (tok.size() > 3) return bad(L"click [picture|last] [right|double]");
        }
        else if (cmd == L"tap") { if (tok.size() != 2 || !ParseKeys(tok[1], keys, L'+')) return bad(L"unknown key in '" + (tok.size() > 1 ? tok[1] : L"") + L"'"); }
        else if (cmd == L"hold") {
            if (tok.size() != 3 || !ParseKeys(tok[1], keys, L'+')) return bad(L"hold <key>[+<key>] <time>");
            if (!ParseDur(tok[2], a, b)) return bad(L"hold needs a time, e.g. hold w 1-15");
        }
        else if (cmd == L"randomkey") {
            if (tok.size() < 2 || tok.size() > 3 || !ParseKeys(tok[1], keys, L'|')) return bad(L"randomkey w|a|s|d [time]");
            if (tok.size() == 3 && !ParseDur(tok[2], a, b)) return bad(L"randomkey time must look like 0.2-1.9");
        }
        else if (cmd == L"goto") { if (tok.size() != 2) return bad(L"goto needs a point name"); gotos.push_back({ lineNo, Lower(tok[1]) }); }
        else if (cmd == L"watch") {
            if (tok.size() < 4 || Lower(tok[tok.size() - 2]) != L"goto") return bad(L"watch <picture> [<picture>...] goto <point>");
            gotos.push_back({ lineNo, Lower(tok.back()) });
        }
        else if (cmd == L"unwatch" || cmd == L"stop") { if (tok.size() != 1) return bad(cmd + L" takes nothing after it"); }
        else if (cmd == L"autoclick") { if (tok.size() < 2) return bad(L"autoclick <picture> [<picture>...]  or  autoclick off"); }
        else if (cmd == L"on") {
            if (!(tok.size() == 2 && Lower(tok[1]) == L"off")) {
                size_t end = OnPicsEnd(tok);
                if (end < 2) return bad(L"on <picture> click|stop|restart|webhook|goto <point>   (or: on off)");
                if (Lower(tok[end]) == L"goto") gotos.push_back({ lineNo, Lower(tok.back()) });
            }
        }
        else if (cmd == L"log" || cmd == L"webhook") {}
        else return bad(L"unknown command '" + tok[0] + L"'");

        Step st;
        st.line = lineNo;
        st.tok = tok;
        st.text = line;
        sc.steps.push_back(st);
    }
    for (auto& g : gotos)
        if (!sc.labels.count(g.second)) { err = L"Line " + std::to_wstring(g.first) + L": there's no point called '" + g.second + L":'"; return false; }
    if (sc.steps.empty()) { err = L"The script has no steps."; return false; }

    // Picture folder: next to the script first, then next to Echo.exe.
    std::wstring rel = imagesArg;
    bool absolute = rel.size() > 1 && (rel[1] == L':' || rel[0] == L'\\');
    if (absolute) sc.imageDir = rel;
    else if (DirExists(DirOf(path) + L"\\" + rel)) sc.imageDir = DirOf(path) + L"\\" + rel;
    else sc.imageDir = g_exeDir + L"\\" + rel;
    if (!DirExists(sc.imageDir)) { err = L"Picture folder not found: " + sc.imageDir; return false; }
    return true;
}

// Every picture a script mentions.
std::vector<std::wstring> PicturesOf(const Script& sc) {
    std::vector<std::wstring> pics;
    auto add = [&](const std::wstring& s) { std::wstring n = PicName(s); if (std::find(pics.begin(), pics.end(), n) == pics.end()) pics.push_back(n); };
    for (const Step& st : sc.steps) {
        const auto& t = st.tok;
        if (t[0] == L"find") {
            for (size_t i = 1; i < t.size(); i++) {
                std::wstring l = Lower(t[i]);
                if (l == L"timeout" || l == L"else") { i++; continue; }
                add(t[i]);
            }
        } else if (t[0] == L"click" && t.size() >= 2) {
            std::wstring l = Lower(t[1]);
            if (l != L"last" && l != L"right" && l != L"double" && l != L"left") add(t[1]);
        } else if (t[0] == L"watch") {
            for (size_t i = 1; i + 2 < t.size(); i++) add(t[i]);
        } else if (t[0] == L"autoclick" && !(t.size() == 2 && Lower(t[1]) == L"off")) {
            for (size_t i = 1; i < t.size(); i++) add(t[i]);
        } else if (t[0] == L"on") {
            for (size_t i = 1, end = OnPicsEnd(t); i < end; i++) add(t[i]);
        }
    }
    return pics;
}

bool LoadPictures(const Script& sc, std::map<std::wstring, Template>& out, std::wstring& err) {
    for (const std::wstring& n : PicturesOf(sc)) {
        Template t;
        t.name = n;
        std::wstring p = sc.imageDir + L"\\" + n;
        if (!FileExists(p)) { err = L"Missing picture: " + n + L" (looked in " + sc.imageDir + L")"; return false; }
        if (!LoadTemplate(p, t.img)) { err = L"Couldn't read picture " + n; return false; }
        out[n] = std::move(t);
    }
    return true;
}

// ===========================================================================
// Runner
// ===========================================================================
std::atomic<bool> g_stop{ false };
HANDLE g_thread = nullptr;

void Post(UINT msg, WPARAM wp, const std::wstring& s) { if (g_hMain) PostMessageW(g_hMain, msg, wp, (LPARAM)new std::wstring(s)); }

enum Res { R_OK, R_STOP, R_WATCH, R_RULESTOP };   // R_WATCH: jump to jumpTo; R_RULESTOP: an "on ... stop" rule fired

enum RuleAction { A_CLICK, A_STOP, A_RESTART, A_GOTO, A_WEBHOOK };
struct Rule {
    std::wstring pic;
    RuleAction action = A_CLICK;
    int target = 0;              // A_GOTO: step index
    std::wstring label;          // A_GOTO: point name, for the log
    bool wasSeen = false;        // jumps fire when the picture appears, not again until it has gone
    double cooldown = 0;         // A_CLICK: don't click the same thing twice in a row
};

class Runner {
public:
    Script sc;
    std::map<std::wstring, Template> pics;

    Runner() : rng(std::random_device{}()) { QueryPerformanceFrequency(&freq); }
    ~Runner() { if (logFile) fclose(logFile); }

    // logs\<script>.log next to Echo.exe, rewritten each run.
    void OpenLog() {
        std::wstring dir = g_exeDir + L"\\logs";
        CreateDirectoryW(dir.c_str(), nullptr);
        logFile = _wfsopen((dir + L"\\" + sc.name + L".log").c_str(), L"w, ccs=UTF-8", _SH_DENYWR);
        start = Now();
        WriteLog(L"Started " + sc.path);
    }
    void WriteLog(const std::wstring& s) {
        if (!logFile) return;
        fwprintf(logFile, L"[%8.2fs] %s\n", Now() - start, s.c_str());
        fflush(logFile);
    }

    int Run(std::wstring& msg) {
        int pc = 0, quick = 0;
        while (pc >= 0 && pc < (int)sc.steps.size()) {
            if (g_stop) { msg = L"Stopped"; return 1; }
            const Step& st = sc.steps[pc];
            cur = &st;
            Status(L"");
            int next = pc + 1;
            Res r = Exec(st, next);
            if (r == R_STOP) { msg = L"Stopped"; return 1; }
            std::wstring pct = std::to_wstring((int)std::lround(watchHitScore * 100));
            if (r == R_RULESTOP) {
                Log(L"Saw " + watchHit + L" (match " + pct + L"%), stopping");
                msg = L"Stopped: saw " + watchHit;
                return 0;
            }
            if (r == R_WATCH) {
                Log(L"Saw " + watchHit + L" (match " + pct + L"%), " + jumpText);
                next = jumpTo;
                if (jumpFromWatch) watchPics.clear();
            }
            if (next == -2) { msg = L"Finished (stop)"; return 0; }
            pc = next;
            if (++quick > 5000) { Sleep(1); quick = 0; }   // never spin the CPU on a loop with no waits
        }
        msg = L"Finished";
        return 0;
    }

    double Elapsed() { return Now() - start; }

    void SendWebhook(const std::wstring& text) {
        std::wstring why;
        if (WebhookScript(sc.name, text, (int64_t)(Elapsed() * 1000), false, why))
            Log(L"Sending to the webhook: " + (text.empty() ? std::wstring(L"(screenshot)") : text));
        else
            Log(L"Webhook not sent: " + why);
    }

    void ReleaseAll() {
        for (auto it = held.rbegin(); it != held.rend(); ++it) SendKey(*it, true);
        held.clear();
    }

private:
    std::mt19937 rng;
    LARGE_INTEGER freq;
    const Step* cur = nullptr;
    std::map<std::wstring, POINT> seen;
    POINT last{};
    bool haveLast = false;
    std::vector<std::wstring> watchPics;
    std::wstring watchLabel, watchHit;
    double watchHitScore = 0, watchBest = 0, nextWatchReport = 0;
    std::vector<Rule> rules;                       // "on" rules: active for the whole run
    int jumpTo = 0;                                // where R_WATCH jumps
    std::wstring jumpText;                         // "jumping to dead" / "restarting from the top"
    bool jumpFromWatch = false;                    // a one-shot "watch" fired (cleared after the jump)
    std::vector<std::wstring> autoPics;            // clicked whenever they appear
    std::map<std::wstring, double> autoCooldown;   // don't click the same button twice in a row
    std::vector<Key> held;
    double globalScale = 0;
    ULONGLONG lastStatus = 0;
    FILE* logFile = nullptr;
    double start = 0;
    const Step* loggedStep = nullptr;

    double Now() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return (double)t.QuadPart / freq.QuadPart; }
    double Rand(double a, double b) { return a >= b ? a : std::uniform_real_distribution<double>(a, b)(rng); }

    void Status(const std::wstring& extra) {
        std::wstring s = sc.name + L"  ·  line " + std::to_wstring(cur ? cur->line : 0) + L": " + (cur ? cur->text : L"");
        if (!extra.empty()) s += L"  (" + extra + L")";
        Post(WM_APP_SCRIPTSTATUS, 0, s);
        lastStatus = GetTickCount64();
        if (cur && cur != loggedStep) { loggedStep = cur; WriteLog(L"line " + std::to_wstring(cur->line) + L": " + cur->text); }
    }
    void Log(const std::wstring& s) { Post(WM_APP_SCRIPTSTATUS, 1, s); WriteLog(L"  " + s); }

    double Expected() {
        if (globalScale > 0) return globalScale;
        if (sc.refH > 0) return GetSystemMetrics(SM_CYSCREEN) / sc.refH;
        return 1.0;
    }

    // Once any picture has been found, the game's scale is known: only look near it.
    MatchResult Look(const ScreenShot& shot, const std::wstring& n) {
        return FindOnScreen(shot, pics[n], sc.match, Expected(), false, sc.minScale, sc.maxScale, globalScale > 0 ? 1.3 : 0);
    }

    // Checks watched pictures on a fresh screenshot.
    bool CheckWatch(const ScreenShot& shot) {
        for (const std::wstring& n : watchPics) {
            MatchResult m = Look(shot, n);
            if (m.found) {
                Remember(n, m);
                watchHit = n; watchHitScore = m.score;
                jumpTo = sc.labels[watchLabel]; jumpText = L"jumping to " + watchLabel; jumpFromWatch = true;
                return true;
            }
            watchBest = std::max(watchBest, m.score);
        }
        // Once a minute, say how close the watched pictures came. Long quiet stretches then show the
        // script is alive, and a picture that is on screen but just under "match" is easy to spot.
        double now = Now();
        if (now >= nextWatchReport) {
            if (nextWatchReport > 0) {
                std::wstring names;
                for (const std::wstring& n : watchPics) names += (names.empty() ? L"" : L", ") + n;
                Log(L"Watching for " + names + L": closest " + std::to_wstring((int)std::lround(watchBest * 100)) +
                    L"% in the last minute (need " + std::to_wstring((int)std::lround(sc.match * 100)) + L"%)");
            }
            watchBest = 0;
            nextWatchReport = now + 60;
        }
        return false;
    }

    // Clicks any auto-click picture on screen. Returns true if it clicked something.
    bool CheckAuto(const ScreenShot& shot) {
        bool clicked = false;
        for (const std::wstring& n : autoPics) {
            double now = Now();
            if (autoCooldown.count(n) && now < autoCooldown[n]) continue;
            MatchResult m = Look(shot, n);
            if (!m.found) continue;
            seen[n] = { m.x, m.y };
            globalScale = m.scale;
            ClickAt({ m.x, m.y }, false, false);
            autoCooldown[n] = Now() + 1.5;
            Log(L"Auto-clicked " + n + L" (match " + std::to_wstring((int)std::lround(m.score * 100)) + L"%)");
            clicked = true;
        }
        return clicked;
    }

    // Checks the "on" rules. Click rules click (and set clicked). Returns R_WATCH for a jump,
    // R_RULESTOP for a stop, otherwise R_OK.
    Res CheckRules(const ScreenShot& shot, bool& clicked) {
        for (Rule& r : rules) {
            if (r.action == A_CLICK && Now() < r.cooldown) continue;
            MatchResult m = Look(shot, r.pic);
            bool appeared = m.found && !r.wasSeen;
            r.wasSeen = m.found;
            if (!m.found) continue;
            if (r.action == A_CLICK) {
                seen[r.pic] = { m.x, m.y };
                globalScale = m.scale;
                ClickAt({ m.x, m.y }, false, false);
                r.cooldown = Now() + 1.5;
                Log(L"Clicked " + r.pic + L" (match " + std::to_wstring((int)std::lround(m.score * 100)) + L"%)");
                clicked = true;
                continue;
            }
            if (r.action != A_STOP && !appeared) continue;   // still showing since its last jump
            if (r.action == A_WEBHOOK) {   // tell Discord, then carry on
                std::wstring n = r.pic.size() > 4 ? r.pic.substr(0, r.pic.size() - 4) : r.pic;
                if (n.rfind(L"webhook ", 0) == 0) n = n.substr(8);   // "webhook Reward.png" -> "Reward"
                SendWebhook(L"Saw " + n + L" (match " + std::to_wstring((int)std::lround(m.score * 100)) + L"%)");
                continue;
            }
            Remember(r.pic, m);
            watchHit = r.pic; watchHitScore = m.score; jumpFromWatch = false;
            if (r.action == A_STOP) return R_RULESTOP;
            jumpTo = r.action == A_RESTART ? 0 : r.target;
            jumpText = r.action == A_RESTART ? L"restarting from the top" : L"jumping to " + r.label;
            return R_WATCH;
        }
        return R_OK;
    }

    // One background check on a fresh screenshot: auto-clicks, rules, then the one-shot watch.
    Res CheckBackground(const ScreenShot& shot, bool& clicked) {
        clicked = CheckAuto(shot);
        Res r = CheckRules(shot, clicked);
        if (r != R_OK) return r;
        if (!watchPics.empty() && CheckWatch(shot)) return R_WATCH;
        return R_OK;
    }

    bool Background() const { return !watchPics.empty() || !autoPics.empty() || !rules.empty(); }

    void Remember(const std::wstring& n, const MatchResult& m) {
        seen[n] = { m.x, m.y };
        last = { m.x, m.y };
        haveLast = true;
        globalScale = m.scale;
    }

    // Waits, checking the watch every scan interval. Interruptible.
    Res Wait(double seconds) {
        double end = Now() + seconds, nextScan = 0;
        for (;;) {
            if (g_stop) return R_STOP;
            double now = Now();
            if (Background() && now >= nextScan) {
                ScreenShot shot;
                if (CaptureScreen(shot, sc.allMonitors)) {
                    bool clicked = false;
                    Res r = CheckBackground(shot, clicked);
                    if (r != R_OK) return r;
                }
                nextScan = Now() + sc.scan;
            }
            now = Now();
            if (now >= end) return R_OK;
            double slice = std::min(end - now, 0.05);
            if (Background()) slice = std::min(slice, std::max(0.0, nextScan - now));
            if (slice > 0.0005) Sleep((DWORD)std::max(1.0, slice * 1000));
        }
    }

    Res Find(const std::vector<std::wstring>& names, double timeout, int elseTarget, int& next) {
        double start = Now();
        double bestEver = 0;
        for (;;) {
            if (g_stop) return R_STOP;
            double t0 = Now();
            ScreenShot shot;
            if (CaptureScreen(shot, sc.allMonitors)) {
                bool clicked = false;
                Res bg = CheckBackground(shot, clicked);
                if (bg != R_OK) return bg;
                if (clicked) {   // the screen just changed; look again on a fresh capture
                    Res r = Wait(0.3);
                    if (r != R_OK) return r;
                    continue;
                }
                double best = 0;
                for (const std::wstring& n : names) {
                    MatchResult m = Look(shot, n);
                    if (m.found) { Remember(n, m); Log(L"Found " + n + L" (match " + std::to_wstring((int)std::lround(m.score * 100)) + L"%)"); return R_OK; }
                    best = std::max(best, m.score);
                    bestEver = std::max(bestEver, m.score);
                }
                if (GetTickCount64() - lastStatus > 700) {
                    wchar_t b[96];
                    swprintf(b, 96, L"searching %.0fs, closest %d%%", Now() - start, (int)std::lround(best * 100));
                    Status(b);
                }
            }
            if (timeout > 0 && Now() - start >= timeout) {
                std::wstring ns;
                for (const std::wstring& n : names) ns += (ns.empty() ? L"" : L", ") + n;
                Log(L"Didn't find " + ns + L" (closest " + std::to_wstring((int)std::lround(bestEver * 100)) +
                    L"%, need " + std::to_wstring((int)std::lround(sc.match * 100)) + L"%)");
                if (elseTarget >= 0) next = elseTarget;
                return R_OK;
            }
            double spent = Now() - t0;
            Res r = Wait(std::max(0.0, sc.scan - spent));
            if (r != R_OK) return r;
        }
    }

    void SendKey(const Key& k, bool up) {
        INPUT in{};
        in.type = INPUT_KEYBOARD;
        in.ki.wScan = k.scan;
        in.ki.dwFlags = KEYEVENTF_SCANCODE | (k.ext ? KEYEVENTF_EXTENDEDKEY : 0) | (up ? KEYEVENTF_KEYUP : 0);
        if (!k.scan) { in.ki.wVk = k.vk; in.ki.dwFlags &= ~KEYEVENTF_SCANCODE; }
        SendInput(1, &in, sizeof(in));
    }
    void Down(const std::vector<Key>& keys) { for (const Key& k : keys) { SendKey(k, false); held.push_back(k); } }
    void Up(const std::vector<Key>& keys) {
        for (auto it = keys.rbegin(); it != keys.rend(); ++it) {
            SendKey(*it, true);
            for (size_t i = held.size(); i-- > 0;) if (held[i].vk == it->vk) { held.erase(held.begin() + i); break; }
        }
    }

    Res HoldFor(const std::vector<Key>& keys, double seconds) {
        Down(keys);
        Res r = Wait(seconds);
        Up(keys);
        return r;
    }

    void ClickAt(POINT p, bool right, bool dbl) {
        int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
        int vw = std::max(1, GetSystemMetrics(SM_CXVIRTUALSCREEN)), vh = std::max(1, GetSystemMetrics(SM_CYVIRTUALSCREEN));
        INPUT mv{};
        mv.type = INPUT_MOUSE;
        mv.mi.dx = (LONG)std::clamp<long long>(((long long)(p.x - vx) * 65536 + vw - 1) / vw, 0, 65535);
        mv.mi.dy = (LONG)std::clamp<long long>(((long long)(p.y - vy) * 65536 + vh - 1) / vh, 0, 65535);
        mv.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
        SendInput(1, &mv, sizeof(mv));
        Sleep(40);
        for (int i = 0; i < (dbl ? 2 : 1); i++) {
            INPUT c{};
            c.type = INPUT_MOUSE;
            c.mi.dwFlags = right ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_LEFTDOWN;
            SendInput(1, &c, sizeof(c));
            Sleep((DWORD)Rand(45, 75));
            c.mi.dwFlags = right ? MOUSEEVENTF_RIGHTUP : MOUSEEVENTF_LEFTUP;
            SendInput(1, &c, sizeof(c));
            if (dbl && i == 0) Sleep(80);
        }
    }

    Res Exec(const Step& st, int& next) {
        const auto& t = st.tok;
        const std::wstring& c = t[0];
        double a = 0, b = 0;
        std::vector<Key> keys;

        if (c == L"wait") { ParseDur(t[1], a, b); return Wait(Rand(a, b)); }
        if (c == L"find") {
            std::vector<std::wstring> names;
            double timeout = 0;
            int elseTarget = -1;
            for (size_t i = 1; i < t.size(); i++) {
                std::wstring l = Lower(t[i]);
                if (l == L"timeout") { ParseDur(t[++i], a, b); timeout = Rand(a, b); }
                else if (l == L"else") elseTarget = sc.labels[Lower(t[++i])];
                else names.push_back(PicName(t[i]));
            }
            return Find(names, timeout, elseTarget, next);
        }
        if (c == L"click") {
            bool right = false, dbl = false;
            std::wstring target;
            for (size_t i = 1; i < t.size(); i++) {
                std::wstring l = Lower(t[i]);
                if (l == L"right") right = true;
                else if (l == L"double") dbl = true;
                else if (l == L"left") {}
                else target = l;
            }
            POINT p;
            if (target.empty() || target == L"last") {
                if (!haveLast) { Log(L"Nothing found yet, so there's nowhere to click"); return R_OK; }
                p = last;
            } else {
                std::wstring n = PicName(target);
                if (!seen.count(n)) {
                    int dummy = next;
                    Res r = Find({ n }, 0, -1, dummy);
                    if (r != R_OK) return r;
                }
                p = seen[n];
            }
            ClickAt(p, right, dbl);
            return R_OK;
        }
        if (c == L"tap") {
            ParseKeys(t[1], keys, L'+');
            Down(keys);
            Sleep((DWORD)Rand(40, 70));
            Up(keys);
            return R_OK;
        }
        if (c == L"hold") { ParseKeys(t[1], keys, L'+'); ParseDur(t[2], a, b); return HoldFor(keys, Rand(a, b)); }
        if (c == L"randomkey") {
            ParseKeys(t[1], keys, L'|');
            Key k = keys[std::uniform_int_distribution<size_t>(0, keys.size() - 1)(rng)];
            if (t.size() == 3) { ParseDur(t[2], a, b); return HoldFor({ k }, Rand(a, b)); }
            Down({ k });
            Sleep((DWORD)Rand(40, 70));
            Up({ k });
            return R_OK;
        }
        if (c == L"goto") { next = sc.labels[Lower(t[1])]; return R_OK; }
        if (c == L"watch") {
            watchPics.clear();
            for (size_t i = 1; i + 2 < t.size(); i++) watchPics.push_back(PicName(t[i]));
            watchLabel = Lower(t.back());
            watchBest = 0;
            nextWatchReport = 0;   // first report a minute from now
            return R_OK;
        }
        if (c == L"unwatch") { watchPics.clear(); return R_OK; }
        if (c == L"autoclick") {
            if (t.size() == 2 && Lower(t[1]) == L"off") { autoPics.clear(); return R_OK; }
            for (size_t i = 1; i < t.size(); i++) {
                std::wstring n = PicName(t[i]);
                if (std::find(autoPics.begin(), autoPics.end(), n) == autoPics.end()) autoPics.push_back(n);
            }
            return R_OK;
        }
        if (c == L"on") {
            if (t.size() == 2 && Lower(t[1]) == L"off") { rules.clear(); return R_OK; }
            size_t end = OnPicsEnd(t);
            Rule base;
            std::wstring a = Lower(t[end]);
            if (a == L"goto") { base.action = A_GOTO; base.label = Lower(t.back()); base.target = sc.labels[base.label]; }
            else base.action = a == L"click" ? A_CLICK : a == L"stop" ? A_STOP : a == L"webhook" ? A_WEBHOOK : A_RESTART;
            for (size_t i = 1; i < end; i++) {
                Rule r = base;
                r.pic = PicName(t[i]);
                auto it = std::find_if(rules.begin(), rules.end(), [&](const Rule& x) { return x.pic == r.pic; });
                // A picture has one rule; the newest wins. Keep wasSeen so a restart that runs this line
                // again doesn't fire the rule again while its picture is still showing.
                if (it != rules.end()) { r.wasSeen = it->wasSeen; *it = r; } else rules.push_back(r);
            }
            return R_OK;
        }
        if (c == L"stop") { next = -2; return R_OK; }
        if (c == L"log") { Log(st.text.size() > 4 ? st.text.substr(4) : L""); return R_OK; }
        if (c == L"webhook") { SendWebhook(st.text.size() > 8 ? st.text.substr(8) : L""); return R_OK; }
        return R_OK;
    }
};

DWORD WINAPI ScriptThread(void* p) {
    Runner* r = static_cast<Runner*>(p);
    timeBeginPeriod(1);
    std::wstring msg;
    r->OpenLog();
    int code = r->Run(msg);
    r->ReleaseAll();
    r->WriteLog(msg);
    std::wstring why;   // "ping when finished" also covers scripts
    if (WebhookScript(r->sc.name, msg, (int64_t)(r->Elapsed() * 1000), true, why)) r->WriteLog(L"Sent the finish message to the webhook");
    timeEndPeriod(1);
    delete r;
    Post(WM_APP_SCRIPTDONE, (WPARAM)code, msg);
    return 0;
}

DWORD WINAPI TestThread(void* p) {
    std::wstring* path = static_cast<std::wstring*>(p);
    Script sc;
    std::wstring err;
    std::map<std::wstring, Template> pics;
    std::wstring report;
    if (!Parse(*path, sc, err) || !LoadPictures(sc, pics, err)) {
        report = err;
    } else {
        ScreenShot shot;
        if (!CaptureScreen(shot, sc.allMonitors)) report = L"Couldn't capture the screen.";
        else {
            double expected = sc.refH > 0 ? GetSystemMetrics(SM_CYSCREEN) / sc.refH : 1.0;
            ULONGLONG t0 = GetTickCount64();
            int found = 0;
            std::wstring warnings;
            for (auto& kv : pics) {
                MatchResult m = FindOnScreen(shot, kv.second, sc.match, expected, true, sc.minScale, sc.maxScale);
                wchar_t line[256];
                if (m.found) {
                    found++;
                    swprintf(line, 256, L"✓ %s  %d%% at %d,%d (size %d%%)\n", kv.first.c_str(), (int)std::lround(m.score * 100), m.x, m.y,
                             (int)std::lround(m.scale * 100));
                } else {
                    swprintf(line, 256, L"✗ %s  not on screen (closest %d%%)\n", kv.first.c_str(), (int)std::lround(m.score * 100));
                }
                report += line;
                const GrayImg& g = kv.second.img;
                if (std::min(g.w, g.h) < 40 || PictureDetail(g) < 20)
                    warnings += (warnings.empty() ? L"" : L", ") + kv.first;
            }
            wchar_t head[160];
            swprintf(head, 160, L"%d of %zu pictures on screen now (need %d%%, checked in %llu ms):\n", found, pics.size(),
                     (int)std::lround(sc.match * 100), GetTickCount64() - t0);
            std::wstring warn = warnings.empty() ? L"" :
                L"⚠ Small or plain, may match the wrong thing (crop more around them): " + warnings + L"\n\n";
            report = warn + head + report;
        }
    }
    delete path;
    Post(WM_APP_SCRIPTTEST, 0, report);
    return 0;
}

} // namespace

bool ScriptStart(const std::wstring& path, std::wstring& err) {
    ScriptJoin();
    Runner* r = new Runner;
    if (!Parse(path, r->sc, err) || !LoadPictures(r->sc, r->pics, err)) { delete r; return false; }
    g_stop = false;
    g_thread = CreateThread(nullptr, 0, ScriptThread, r, 0, nullptr);
    if (!g_thread) { delete r; err = L"Couldn't start the script."; return false; }
    return true;
}

void ScriptStop() { g_stop = true; }

void ScriptJoin() {
    if (!g_thread) return;
    g_stop = true;
    WaitForSingleObject(g_thread, 5000);
    CloseHandle(g_thread);
    g_thread = nullptr;
}

void ScriptTestImagesAsync(const std::wstring& path) {
    HANDLE h = CreateThread(nullptr, 0, TestThread, new std::wstring(path), 0, nullptr);
    if (h) CloseHandle(h);
}

std::wstring ScriptDefaultPath() {
    if (!g_set.scriptPath.empty()) return g_set.scriptPath;
    return g_exeDir + L"\\scripts\\Token.steps";
}
