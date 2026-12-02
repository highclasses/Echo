// GDI+ needs min/max, which NOMINMAX hides.
#pragma once
#include "common.h"
#include <objidl.h>
namespace Gdiplus { using std::min; using std::max; }
#include <gdiplus.h>

// logo.cpp
void DrawLogo(Gdiplus::Graphics& g, float x, float y, float size, bool tile);
