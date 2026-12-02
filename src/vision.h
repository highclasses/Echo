// Echo - finding images on screen.
#pragma once
#include "common.h"

struct GrayImg {
    int w = 0, h = 0;
    std::vector<uint8_t> px;     // grayscale, row-major
    std::vector<uint8_t> mask;   // 1 = use this pixel (empty = all pixels count)
};

struct ScreenShot {
    GrayImg img;
    int originX = 0, originY = 0;     // screen position of pixel (0, 0)
    mutable std::vector<std::pair<int, GrayImg>> levels;   // downscaled copies, made on demand
};

struct MatchResult {
    bool   found = false;
    double score = 0;                 // 0..1, 1 = identical
    int    x = 0, y = 0;              // centre of the match in screen pixels
    int    w = 0, h = 0;
    double scale = 1.0;
};

// Remembers which size each picture was last found at, so later searches are fast.
struct Template {
    std::wstring name;
    GrayImg img;
    double learnedScale = 0;          // 0 = not found yet
    int    polls = 0;
};

bool LoadTemplate(const std::wstring& path, GrayImg& out);
bool CaptureScreen(ScreenShot& out, bool allMonitors);
// expectedScale: size the picture should have on this screen (1 = same as when it was cropped).
// fullSweep: also try every size from 50% to 200% (slower; used when the picture hasn't been found yet).
// minScale/maxScale: sizes allowed at all. sweepRatio > 0: only sweep expected/ratio..expected*ratio.
MatchResult FindOnScreen(const ScreenShot& s, Template& t, double threshold, double expectedScale, bool fullSweep,
                         double minScale = 0.5, double maxScale = 2.0, double sweepRatio = 0);
// How much detail a picture has (grey-level spread). Under ~20, or tiny pictures, match the wrong thing easily.
double PictureDetail(const GrayImg& g);
