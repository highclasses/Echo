// Echo - image finding.
//
// Pictures and the screen are compared in grayscale with normalised cross-correlation, which
// ignores overall brightness and contrast and small colour differences. To work at any
// resolution the picture is tried at several sizes (50% to 200%), using a coarse search on
// shrunken copies first and then refining the best spots at full size. The size that worked
// is remembered, so later searches only try that size and its neighbours.
#include "vision.h"
#include "gdip.h"
#include <cmath>
#include <thread>

namespace {

GrayImg Shrink(const GrayImg& s, int f) {   // average f x f blocks
    GrayImg o;
    o.w = s.w / f; o.h = s.h / f;
    o.px.resize((size_t)o.w * o.h);
    const int area = f * f;
    for (int y = 0; y < o.h; y++) {
        uint8_t* out = &o.px[(size_t)y * o.w];
        for (int x = 0; x < o.w; x++) {
            int sum = 0;
            for (int yy = 0; yy < f; yy++) {
                const uint8_t* row = &s.px[(size_t)(y * f + yy) * s.w + x * f];
                for (int xx = 0; xx < f; xx++) sum += row[xx];
            }
            out[x] = (uint8_t)(sum / area);
        }
    }
    return o;
}

// Resize to nw x nh: area averaging when shrinking, bilinear when growing.
std::vector<uint8_t> ResizePlane(const std::vector<uint8_t>& src, int w, int h, int nw, int nh) {
    std::vector<uint8_t> out((size_t)nw * nh);
    const double sx = (double)w / nw, sy = (double)h / nh;
    if (sx >= 1.0 && sy >= 1.0) {
        for (int y = 0; y < nh; y++) {
            int y0 = (int)(y * sy), y1 = std::max(y0 + 1, std::min(h, (int)((y + 1) * sy)));
            for (int x = 0; x < nw; x++) {
                int x0 = (int)(x * sx), x1 = std::max(x0 + 1, std::min(w, (int)((x + 1) * sx)));
                int sum = 0;
                for (int yy = y0; yy < y1; yy++)
                    for (int xx = x0; xx < x1; xx++) sum += src[(size_t)yy * w + xx];
                out[(size_t)y * nw + x] = (uint8_t)(sum / ((y1 - y0) * (x1 - x0)));
            }
        }
    } else {
        for (int y = 0; y < nh; y++) {
            double fy = std::clamp((y + 0.5) * sy - 0.5, 0.0, (double)h - 1);
            int y0 = (int)fy, y1 = std::min(h - 1, y0 + 1);
            double ay = fy - y0;
            for (int x = 0; x < nw; x++) {
                double fx = std::clamp((x + 0.5) * sx - 0.5, 0.0, (double)w - 1);
                int x0 = (int)fx, x1 = std::min(w - 1, x0 + 1);
                double ax = fx - x0;
                double v = (src[(size_t)y0 * w + x0] * (1 - ax) + src[(size_t)y0 * w + x1] * ax) * (1 - ay) +
                           (src[(size_t)y1 * w + x0] * (1 - ax) + src[(size_t)y1 * w + x1] * ax) * ay;
                out[(size_t)y * nw + x] = (uint8_t)(v + 0.5);
            }
        }
    }
    return out;
}

GrayImg Resize(const GrayImg& s, int nw, int nh) {
    GrayImg o;
    o.w = nw; o.h = nh;
    o.px = ResizePlane(s.px, s.w, s.h, nw, nh);
    if (!s.mask.empty()) {
        std::vector<uint8_t> m(s.mask.size());
        for (size_t i = 0; i < m.size(); i++) m[i] = s.mask[i] ? 255 : 0;
        m = ResizePlane(m, s.w, s.h, nw, nh);
        o.mask.resize(m.size());
        for (size_t i = 0; i < m.size(); i++) o.mask[i] = m[i] >= 128;
    }
    return o;
}

const GrayImg& Level(const ScreenShot& s, int f) {
    if (f <= 1) return s.img;
    for (auto& l : s.levels) if (l.first == f) return l.second;
    s.levels.emplace_back(f, Shrink(s.img, f));
    return s.levels.back().second;
}

// Template prepared for one image width: pixel offsets and values of the pixels that count.
struct Prepared {
    int w = 0, h = 0;
    std::vector<int> off;
    std::vector<int> val;
    double n = 0, st = 0, st2 = 0;
    bool flat = false;
    double meanT = 0;
};

Prepared Prepare(const GrayImg& t, int imageWidth) {
    Prepared p;
    p.w = t.w; p.h = t.h;
    for (int y = 0; y < t.h; y++)
        for (int x = 0; x < t.w; x++) {
            size_t i = (size_t)y * t.w + x;
            if (!t.mask.empty() && !t.mask[i]) continue;
            p.off.push_back(y * imageWidth + x);
            p.val.push_back(t.px[i]);
            p.st += t.px[i];
            p.st2 += (double)t.px[i] * t.px[i];
        }
    p.n = (double)p.off.size();
    if (p.n > 0) {
        p.meanT = p.st / p.n;
        double var = p.st2 / p.n - p.meanT * p.meanT;
        p.flat = var < 9.0;   // std below 3 grey levels: a plain colour patch
    }
    return p;
}

inline double ScoreAt(const uint8_t* base, const Prepared& p) {
    int64_t ss = 0, ss2 = 0, sst = 0;
    const int* off = p.off.data();
    const int* val = p.val.data();
    const size_t n = p.off.size();
    for (size_t i = 0; i < n; i++) {
        int s = base[off[i]];
        ss += s;
        ss2 += s * s;
        sst += s * val[i];
    }
    const double N = p.n;
    double varS = N * (double)ss2 - (double)ss * ss;
    if (p.flat) {   // plain patch: compare brightness and require the area to be plain too
        double meanS = ss / N;
        double stdS = std::sqrt(std::max(0.0, varS)) / N;
        return std::clamp(1.0 - (std::fabs(meanS - p.meanT) + stdS) / 60.0, 0.0, 1.0);
    }
    double varT = N * p.st2 - p.st * p.st;
    if (varS <= 1e-6 || varT <= 1e-6) return 0;
    double ncc = (N * (double)sst - (double)ss * p.st) / std::sqrt(varS * varT);
    // Correlation ignores brightness entirely; a spot far brighter or darker than the picture
    // is not the picture, even if its shape matches. Small colour shifts stay unpunished.
    double meanDiff = std::fabs(ss / N - p.meanT);
    return std::max(0.0, ncc - std::max(0.0, meanDiff - 30.0) / 100.0);
}

struct Cand { double score; int x, y; };

// Best few positions of template p in image L (top-left corners), spread apart.
std::vector<Cand> CoarseSearch(const GrayImg& L, const Prepared& p, int keep) {
    const int maxX = L.w - p.w, maxY = L.h - p.h;
    if (maxX < 0 || maxY < 0 || p.n == 0) return {};
    int threads = (int)std::clamp(std::thread::hardware_concurrency(), 1u, 8u);
    threads = std::min(threads, maxY + 1);
    std::vector<std::vector<Cand>> part(threads);
    auto work = [&](int ti) {
        std::vector<Cand>& best = part[ti];
        for (int y = ti; y <= maxY; y += threads) {
            const uint8_t* row = &L.px[(size_t)y * L.w];
            for (int x = 0; x <= maxX; x++) {
                double sc = ScoreAt(row + x, p);
                if ((int)best.size() < keep * 4 || sc > best.back().score) {
                    best.push_back({ sc, x, y });
                    std::sort(best.begin(), best.end(), [](const Cand& a, const Cand& b) { return a.score > b.score; });
                    if ((int)best.size() > keep * 4) best.pop_back();
                }
            }
        }
    };
    std::vector<std::thread> pool;
    for (int i = 1; i < threads; i++) pool.emplace_back(work, i);
    work(0);
    for (auto& t : pool) t.join();

    std::vector<Cand> all;
    for (auto& v : part) all.insert(all.end(), v.begin(), v.end());
    std::sort(all.begin(), all.end(), [](const Cand& a, const Cand& b) { return a.score > b.score; });
    std::vector<Cand> out;
    int minDist = std::max(1, std::min(p.w, p.h) / 2);
    for (const Cand& c : all) {
        bool close = false;
        for (const Cand& o : out) if (std::abs(o.x - c.x) < minDist && std::abs(o.y - c.y) < minDist) { close = true; break; }
        if (!close) out.push_back(c);
        if ((int)out.size() >= keep) break;
    }
    return out;
}

MatchResult SearchAtScale(const ScreenShot& s, const Template& t, double scale) {
    MatchResult r;
    r.scale = scale;
    int tw = (int)std::lround(t.img.w * scale), th = (int)std::lround(t.img.h * scale);
    if (tw < 6 || th < 6 || tw > s.img.w || th > s.img.h) return r;

    int f = std::clamp(std::min(tw, th) / 10, 1, 16);
    const GrayImg& L = Level(s, f);
    GrayImg coarseT = Resize(t.img, std::max(1, tw / f), std::max(1, th / f));
    Prepared pc = Prepare(coarseT, L.w);
    std::vector<Cand> cands = CoarseSearch(L, pc, f == 1 ? 1 : 10);
    if (cands.empty()) return r;

    // Refine step by step (each level 4x finer) around the best spots, ending at full size.
    int curF = f;
    while (curF > 1) {
        int nextF = std::max(1, curF / 4);
        const GrayImg& N = Level(s, nextF);
        int ntw = std::max(1, tw / nextF), nth = std::max(1, th / nextF);
        GrayImg nt = nextF == 1 ? Resize(t.img, tw, th) : Resize(t.img, ntw, nth);
        Prepared pn = Prepare(nt, N.w);
        int ratio = curF / nextF;
        std::vector<Cand> refined;
        for (const Cand& c : cands) {
            Cand b{ -1, 0, 0 };
            int cx = c.x * ratio, cy = c.y * ratio;
            int x0 = std::max(0, cx - ratio), x1 = std::min(N.w - nt.w, cx + ratio);
            int y0 = std::max(0, cy - ratio), y1 = std::min(N.h - nt.h, cy + ratio);
            for (int y = y0; y <= y1; y++)
                for (int x = x0; x <= x1; x++) {
                    double sc = ScoreAt(&N.px[(size_t)y * N.w + x], pn);
                    if (sc > b.score) b = { sc, x, y };
                }
            if (b.score >= 0) refined.push_back(b);
        }
        std::sort(refined.begin(), refined.end(), [](const Cand& a, const Cand& b) { return a.score > b.score; });
        if (refined.size() > 3) refined.resize(3);
        cands = refined;
        curF = nextF;
        if (cands.empty()) return r;
    }
    r.score = std::max(0.0, cands[0].score);
    r.x = cands[0].x; r.y = cands[0].y;
    // A picture taken at a lower resolution has been blown up (and blurred) to match the screen,
    // which costs score. Also compare the other way round: shrink that spot of the screen to the
    // picture's own size, so both have the same amount of detail.
    if (scale > 1.15 && r.score > 0.5) {
        Prepared pt = Prepare(t.img, t.img.w);
        std::vector<uint8_t> spot((size_t)tw * th);
        int bx = r.x, by = r.y;
        for (int dy = -1; dy <= 1; dy++)       // the blown-up match is only accurate to about a pixel
            for (int dx = -1; dx <= 1; dx++) {
                int sx = bx + dx, sy = by + dy;
                if (sx < 0 || sy < 0 || sx + tw > s.img.w || sy + th > s.img.h) continue;
                for (int y = 0; y < th; y++)
                    std::copy_n(&s.img.px[(size_t)(sy + y) * s.img.w + sx], tw, &spot[(size_t)y * tw]);
                std::vector<uint8_t> shrunk = ResizePlane(spot, tw, th, t.img.w, t.img.h);
                double sc = ScoreAt(shrunk.data(), pt);
                if (sc > r.score) { r.score = sc; r.x = sx; r.y = sy; }
            }
    }
    r.w = tw; r.h = th;
    r.x = s.originX + r.x + tw / 2;
    r.y = s.originY + r.y + th / 2;
    return r;
}

} // namespace

bool LoadTemplate(const std::wstring& path, GrayImg& out) {
    Gdiplus::Bitmap bmp(path.c_str());
    if (bmp.GetLastStatus() != Gdiplus::Ok || bmp.GetWidth() == 0) return false;
    Gdiplus::Rect rc(0, 0, (INT)bmp.GetWidth(), (INT)bmp.GetHeight());
    Gdiplus::BitmapData d;
    if (bmp.LockBits(&rc, Gdiplus::ImageLockModeRead, PixelFormat32bppARGB, &d) != Gdiplus::Ok) return false;
    out.w = rc.Width; out.h = rc.Height;
    out.px.resize((size_t)out.w * out.h);
    out.mask.assign((size_t)out.w * out.h, 1);
    bool anyMasked = false;
    for (int y = 0; y < out.h; y++) {
        const uint8_t* row = static_cast<const uint8_t*>(d.Scan0) + (size_t)y * d.Stride;
        for (int x = 0; x < out.w; x++) {
            const uint8_t* p = row + x * 4;   // B G R A
            out.px[(size_t)y * out.w + x] = (uint8_t)((p[2] * 77 + p[1] * 150 + p[0] * 29) >> 8);
            if (p[3] < 128) { out.mask[(size_t)y * out.w + x] = 0; anyMasked = true; }
        }
    }
    bmp.UnlockBits(&d);
    if (!anyMasked) out.mask.clear();
    return true;
}

bool CaptureScreen(ScreenShot& out, bool allMonitors) {
    int x = 0, y = 0, w = GetSystemMetrics(SM_CXSCREEN), h = GetSystemMetrics(SM_CYSCREEN);
    if (allMonitors) {
        x = GetSystemMetrics(SM_XVIRTUALSCREEN); y = GetSystemMetrics(SM_YVIRTUALSCREEN);
        w = GetSystemMetrics(SM_CXVIRTUALSCREEN); h = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    }
    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;   // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    bool ok = false;
    if (dib) {
        HGDIOBJ old = SelectObject(mem, dib);
        ok = BitBlt(mem, 0, 0, w, h, screen, x, y, SRCCOPY | CAPTUREBLT) != 0;
        SelectObject(mem, old);
        if (ok) {
            out.img.w = w; out.img.h = h;
            out.img.px.resize((size_t)w * h);
            out.img.mask.clear();
            const uint8_t* src = static_cast<const uint8_t*>(bits);
            for (size_t i = 0, n = (size_t)w * h; i < n; i++, src += 4)
                out.img.px[i] = (uint8_t)((src[2] * 77 + src[1] * 150 + src[0] * 29) >> 8);
            out.originX = x; out.originY = y;
            out.levels.clear();
        }
        DeleteObject(dib);
    }
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    return ok;
}

double PictureDetail(const GrayImg& g) {
    double s = 0, s2 = 0, n = 0;
    for (size_t i = 0; i < g.px.size(); i++) {
        if (!g.mask.empty() && !g.mask[i]) continue;
        s += g.px[i]; s2 += (double)g.px[i] * g.px[i]; n++;
    }
    if (n < 1) return 0;
    return std::sqrt(std::max(0.0, s2 / n - (s / n) * (s / n)));
}

MatchResult FindOnScreen(const ScreenShot& s, Template& t, double threshold, double expectedScale, bool fullSweep,
                         double minScale, double maxScale, double sweepRatio) {
    std::vector<double> scales;
    double lo = minScale, hi = maxScale;
    auto add = [&](double v) {
        if (v < lo - 1e-9 || v > hi + 1e-9) return;
        for (double o : scales) if (std::fabs(o - v) < 0.015) return;
        scales.push_back(v);
    };
    double base = std::clamp(t.learnedScale > 0 ? t.learnedScale : expectedScale, minScale, maxScale);
    add(base);
    if (t.learnedScale > 0) { add(base * 1.04); add(base / 1.04); }
    else {
        add(base * 1.08); add(base / 1.08);
        add(1.0);   // many games draw buttons at a fixed pixel size whatever the resolution
    }
    const size_t nearCount = scales.size();   // the expected sizes, tried first
    // Trying every size is slow, so while a picture is missing do it on every 6th check only.
    if (fullSweep || t.polls % 6 == 0) {
        if (sweepRatio > 1) { lo = std::max(lo, base / sweepRatio); hi = std::min(hi, base * sweepRatio); }
        for (double k = 1.08; base * k <= hi || base / k >= lo; k *= 1.08) { add(base * k); add(base / k); }
    }

    MatchResult best;
    t.polls++;
    for (size_t i = 0; i < scales.size(); i++) {
        MatchResult r = SearchAtScale(s, t, scales[i]);
        if (r.score > best.score) best = r;
        if (best.score >= 0.97) break;   // near-perfect: no other size will beat it
        if (i + 1 >= nearCount && best.score >= threshold) break;   // found at an expected size: skip the sweep
    }
    // Close but not quite: the real size is probably between the sizes tried. Fine-tune it.
    if (best.score < threshold && best.score >= threshold - 0.2 && best.score > 0) {
        double c = best.scale;
        for (double k : { 1.02, 1 / 1.02, 1.04, 1 / 1.04, 1.01, 1 / 1.01 }) {
            double v = c * k;
            if (v < minScale - 1e-9 || v > maxScale + 1e-9) continue;
            MatchResult r = SearchAtScale(s, t, v);
            if (r.score > best.score) best = r;
            if (best.score >= threshold) break;
        }
    }
    best.found = best.score >= threshold;
    if (best.found) t.learnedScale = best.scale;
    return best;
}
