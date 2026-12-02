// Echo - the logo (cursor with two echo arcs and sparkles), drawn as vectors so it is
// sharp at every size. Geometry is in the coordinates of the 1250 px reference image.
#include "gdip.h"
#include <cmath>

using namespace Gdiplus;

namespace {

void RoundRectPath(GraphicsPath& p, float x, float y, float w, float h, float r) {
    float d = r * 2;
    p.AddArc(x, y, d, d, 180, 90);
    p.AddArc(x + w - d, y, d, d, 270, 90);
    p.AddArc(x + w - d, y + h - d, d, d, 0, 90);
    p.AddArc(x, y + h - d, d, d, 90, 90);
    p.CloseFigure();
}

const float kPi = 3.14159265f;
float Deg(float rad) { return rad * 180.0f / kPi; }

// Sweep from angle a to angle b (degrees) that passes through angle mid.
float SweepThrough(float a, float b, float mid) {
    float sweep = std::fmod(b - a + 720.0f, 360.0f);          // clockwise 0..360
    float m = std::fmod(mid - a + 720.0f, 360.0f);
    return (m <= sweep) ? sweep : sweep - 360.0f;
}

// Crescent = circle 1 minus circle 2, as an anti-aliased path.
void AddCrescent(GraphicsPath& p, float x1, float y1, float r1, float x2, float y2, float r2) {
    float dx = x2 - x1, dy = y2 - y1, d = std::sqrt(dx * dx + dy * dy);
    float a = (r1 * r1 - r2 * r2 + d * d) / (2 * d);
    float h = std::sqrt(std::max(0.0f, r1 * r1 - a * a));
    float mx = x1 + a * dx / d, my = y1 + a * dy / d;
    float px = mx + h * dy / d, py = my - h * dx / d;     // tip P
    float qx = mx - h * dy / d, qy = my + h * dx / d;     // tip Q
    float away = Deg(std::atan2(y1 - y2, x1 - x2));       // direction from circle 2 towards circle 1
    float aP = Deg(std::atan2(py - y1, px - x1)), aQ = Deg(std::atan2(qy - y1, qx - x1));
    float bP = Deg(std::atan2(py - y2, px - x2)), bQ = Deg(std::atan2(qy - y2, qx - x2));
    p.StartFigure();
    p.AddArc(x1 - r1, y1 - r1, 2 * r1, 2 * r1, aP, SweepThrough(aP, aQ, away));
    p.AddArc(x2 - r2, y2 - r2, 2 * r2, 2 * r2, bQ, SweepThrough(bQ, bP, away));
    p.CloseFigure();
}

void AddSparkle(GraphicsPath& p, float cx, float cy, float rx, float ry) {
    const float k = 0.2f;
    PointF top(cx, cy - ry), right(cx + rx, cy), bottom(cx, cy + ry), left(cx - rx, cy);
    p.StartFigure();
    p.AddBezier(top, PointF(cx + rx * k, cy - ry * k), PointF(cx + rx * k, cy - ry * k), right);
    p.AddBezier(right, PointF(cx + rx * k, cy + ry * k), PointF(cx + rx * k, cy + ry * k), bottom);
    p.AddBezier(bottom, PointF(cx - rx * k, cy + ry * k), PointF(cx - rx * k, cy + ry * k), left);
    p.AddBezier(left, PointF(cx - rx * k, cy - ry * k), PointF(cx - rx * k, cy - ry * k), top);
    p.CloseFigure();
}

} // namespace

void DrawLogo(Graphics& g, float x, float y, float size, bool tile) {
    GraphicsState st = g.Save();
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(PixelOffsetModeHighQuality);

    if (tile) {
        GraphicsPath bg;
        RoundRectPath(bg, x, y, size, size, size * 0.23f);
        LinearGradientBrush b(PointF(x, y), PointF(x + size, y + size), Color(255, 52, 44, 96), Color(255, 20, 20, 30));
        g.FillPath(&b, &bg);
    }

    const float pad = tile ? size * 0.15f : 0.0f;
    const float scale = (size - 2 * pad) / 850.0f;
    g.TranslateTransform(x + size / 2, y + size / 2);
    g.ScaleTransform(scale, scale);
    g.TranslateTransform(-655.0f, -655.0f);

    LinearGradientBrush fill(PointF(0, 240), PointF(0, 1080), Color(255, 255, 255, 255), Color(255, 196, 182, 250));

    // Cursor (rounded by stroking with a round-join pen in the same brush)
    PointF cursor[] = {
        PointF(292, 312), PointF(700, 548), PointF(566, 586), PointF(652, 718),
        PointF(588, 786), PointF(474, 652), PointF(384, 735),
    };
    GraphicsPath cp;
    cp.AddPolygon(cursor, 7);
    g.FillPath(&fill, &cp);
    Pen round(&fill, 30.0f);
    round.SetLineJoin(LineJoinRound);
    g.DrawPath(&round, &cp);

    // Echo arcs
    GraphicsPath arcs;
    AddCrescent(arcs, 639, 677, 246, 556, 596, 259);
    AddCrescent(arcs, 707, 750, 316, 612, 652, 333);
    g.FillPath(&fill, &arcs);

    // Sparkles (the two small ones are dropped at icon sizes where they would be mush)
    GraphicsPath sp;
    AddSparkle(sp, 757, 321, 88, 86);
    if (size >= 28) {
        AddSparkle(sp, 898, 421, 46, 45);
        AddSparkle(sp, 342, 862, 55, 55);
    }
    g.FillPath(&fill, &sp);

    g.Restore(st);
}
