// Test tool: checks that FindOnScreen finds a picture when the screen is a different size and the
// colours are shifted. Crops a detailed patch from a screenshot, then searches for it in copies of
// the screenshot scaled to 67%..150% with brightness/contrast/colour changes.
// Also reports scores for the pictures in a folder against the real screen.
// Usage: visiontest.exe [picture folder]
#include "../src/vision.h"
#include "../src/gdip.h"
#include <cstdio>
#include <cmath>

std::wstring g_exeDir;   // vision.cpp doesn't use it, but common.h declares it
using namespace Gdiplus;

static GrayImg ToGray(Bitmap& b, int dr, int dg, int db, double contrast) {
    GrayImg g;
    g.w = b.GetWidth(); g.h = b.GetHeight();
    g.px.resize((size_t)g.w * g.h);
    Rect rc(0, 0, g.w, g.h);
    BitmapData d;
    b.LockBits(&rc, ImageLockModeRead, PixelFormat32bppARGB, &d);
    for (int y = 0; y < g.h; y++) {
        const uint8_t* row = (const uint8_t*)d.Scan0 + (size_t)y * d.Stride;
        for (int x = 0; x < g.w; x++) {
            auto adj = [&](int v, int delta) { return std::clamp((int)((v - 128) * contrast + 128) + delta, 0, 255); };
            int bb = adj(row[x * 4], db), gg = adj(row[x * 4 + 1], dg), rr = adj(row[x * 4 + 2], dr);
            g.px[(size_t)y * g.w + x] = (uint8_t)((rr * 77 + gg * 150 + bb * 29) >> 8);
        }
    }
    b.UnlockBits(&d);
    return g;
}

int wmain(int argc, wchar_t** argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    ULONG_PTR tok; GdiplusStartupInput in; GdiplusStartup(&tok, &in, nullptr);
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    int fails = 0;
    {
        // Screenshot into a GDI+ bitmap
        HDC scr = GetDC(nullptr), mem = CreateCompatibleDC(scr);
        HBITMAP hb = CreateCompatibleBitmap(scr, sw, sh);
        SelectObject(mem, hb);
        BitBlt(mem, 0, 0, sw, sh, scr, 0, 0, SRCCOPY);
        DeleteDC(mem); ReleaseDC(nullptr, scr);
        Bitmap shot(hb, nullptr);

        // Pick the most detailed 120x60 patch on a coarse grid
        GrayImg full = ToGray(shot, 0, 0, 0, 1.0);
        int pw = 120, ph = 60, bx = 0, by = 0;
        double bestVar = -1;
        for (int y = 40; y + ph < sh - 40; y += 30)
            for (int x = 40; x + pw < sw - 40; x += 30) {
                double s = 0, s2 = 0;
                for (int yy = 0; yy < ph; yy += 2)
                    for (int xx = 0; xx < pw; xx += 2) { double v = full.px[(size_t)(y + yy) * sw + x + xx]; s += v; s2 += v * v; }
                double n = (pw / 2) * (ph / 2), var = s2 / n - (s / n) * (s / n);
                if (var > bestVar) { bestVar = var; bx = x; by = y; }
            }
        Template t;
        t.name = L"patch";
        t.img.w = pw; t.img.h = ph;
        for (int y = 0; y < ph; y++) for (int x = 0; x < pw; x++) t.img.px.push_back(full.px[(size_t)(by + y) * sw + bx + x]);
        printf("Patch at %d,%d (%dx%d), detail %.0f\n", bx, by, pw, ph, bestVar);

        struct Case { double scale; int dr, dg, db; double contrast; };
        Case cases[] = { {1.0, 0, 0, 0, 1.0}, {1.0, 14, -10, 8, 0.85}, {0.67, 0, 0, 0, 1.0}, {0.8, 10, 10, 10, 1.1},
                         {1.25, -12, 5, 0, 0.9}, {1.5, 0, 0, 20, 1.0}, {0.75, 18, 0, -15, 0.8} };
        for (const Case& c : cases) {
            int nw = (int)std::lround(sw * c.scale), nh = (int)std::lround(sh * c.scale);
            Bitmap scaled(nw, nh, PixelFormat32bppARGB);
            { Graphics g(&scaled); g.SetInterpolationMode(InterpolationModeHighQualityBicubic); g.DrawImage(&shot, 0, 0, nw, nh); }
            ScreenShot s;
            s.img = ToGray(scaled, c.dr, c.dg, c.db, c.contrast);
            Template tt = t;   // fresh: no remembered size
            ULONGLONG t0 = GetTickCount64();
            MatchResult m = FindOnScreen(s, tt, 0.9, 1.0, true);
            ULONGLONG ms = GetTickCount64() - t0;
            int ex = (int)std::lround((bx + pw / 2.0) * c.scale), ey = (int)std::lround((by + ph / 2.0) * c.scale);
            bool ok = m.found && std::abs(m.x - ex) <= 4 && std::abs(m.y - ey) <= 4;
            // second search reuses the remembered size, like a running script does
            t0 = GetTickCount64();
            MatchResult m2 = FindOnScreen(s, tt, 0.9, 1.0, false);
            ULONGLONG ms2 = GetTickCount64() - t0;
            printf("%s screen %3.0f%%, colour shift %+d/%+d/%+d, contrast %.2f -> score %.2f at size %.0f%%, pos err %d,%d  (%llu ms, then %llu ms)\n",
                   ok ? "PASS" : "FAIL", c.scale * 100, c.dr, c.dg, c.db, c.contrast, m.score, m.scale * 100,
                   m.x - ex, m.y - ey, ms, ms2);
            if (!ok || !m2.found) fails++;
        }
        DeleteObject(hb);
    }

    if (argc > 1) {
        printf("\nPictures in %ls against the real screen:\n", argv[1]);
        ScreenShot s;
        CaptureScreen(s, false);
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((std::wstring(argv[1]) + L"\\*.png").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                Template t;
                LoadTemplate(std::wstring(argv[1]) + L"\\" + fd.cFileName, t.img);
                ULONGLONG t0 = GetTickCount64();
                MatchResult m = FindOnScreen(s, t, 0.9, 1.0, true);
                printf("  %-14ls %3dx%-3d  best %.2f at size %3.0f%%  %s  (%llu ms)\n", fd.cFileName, t.img.w, t.img.h, m.score,
                       m.scale * 100, m.found ? "FOUND" : "not found", GetTickCount64() - t0);
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }
    GdiplusShutdown(tok);
    printf("\n%s\n", fails ? "SOME TESTS FAILED" : "All scale tests passed");
    return fails ? 1 : 0;
}

