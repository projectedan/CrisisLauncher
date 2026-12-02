// Glyphs as runs of covered pixels, for text drawn as flat sprites (tc3_menu_font.cpp, tc3_quick_menu.cpp).
#pragma once
#include <cstdint>
#include <vector>

struct Tc3MenuRun { float x0, x1, y; };                       // one row of a glyph, in raster pixels from the pen and the line's top
struct Tc3MenuGlyph { float advance = 0; uint32_t firstRun = 0, runCount = 0; };
struct Tc3MenuFace {
    bool loaded = false;
    int pixels = 0;                                           // the raster's line height
    float capTop = 0, capHeight = 0;                          // where a capital letter sits in the line
    Tc3MenuGlyph glyphs[95];                                  // ASCII 32..126
    std::vector<Tc3MenuRun> runs;
};
constexpr int kTc3MenuFaces = 3;                              // 0 heading large, 1 heading small, 2 label
bool tc3MenuFontLoad(int face, const char* path, int pixels);
const Tc3MenuFace& tc3MenuFace(int face);
