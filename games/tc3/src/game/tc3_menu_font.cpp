// Lettering for the Quick Menu without a texture. The game uses all of GS memory (checked with
// tools/gs_dump_vram_use.py: its menus and its levels both put textures in the gap after the depth buffer), so a
// font atlas has nowhere safe to live. Instead each glyph is rasterised once on the CPU (raylib's LoadFontData, which
// is stb_truetype and needs no GPU) and turned into horizontal runs of covered pixels; the menu draws every run as a
// flat sprite. The ends of a run are placed by the coverage of its edge pixels, so edges are smooth sideways, and
// the raster is tall enough that a row is about one pixel of the upscaled picture.
// raylib.h and windows.h cannot share a file (Rectangle, CloseWindow, ShowCursor), so this file has only raylib.
#include "tc3_menu_font.h"
#include "raylib.h"
#include <cstdio>

namespace {
Tc3MenuFace g_faces[kTc3MenuFaces];
}

const Tc3MenuFace& tc3MenuFace(int face) { return g_faces[face]; }

bool tc3MenuFontLoad(int face, const char* path, int pixels) {
    Tc3MenuFace& f = g_faces[face];
    f = Tc3MenuFace{};
    int size = 0;
    unsigned char* data = LoadFileData(path, &size);
    if (!data || size <= 0) { std::fprintf(stderr, "[tc3:menu] font not found: %s\n", path); return false; }
    int codepoints[95];
    for (int i = 0; i < 95; ++i) codepoints[i] = 32 + i;
    GlyphInfo* glyphs = LoadFontData(data, size, pixels, codepoints, 95, FONT_DEFAULT);
    UnloadFileData(data);
    if (!glyphs) { std::fprintf(stderr, "[tc3:menu] font not loaded: %s\n", path); return false; }
    f.pixels = pixels;
    for (int i = 0; i < 95; ++i) {
        Tc3MenuGlyph& g = f.glyphs[i];
        const Image& image = glyphs[i].image;
        g.advance = static_cast<float>(glyphs[i].advanceX);
        g.firstRun = static_cast<uint32_t>(f.runs.size());
        const unsigned char* px = static_cast<const unsigned char*>(image.data);
        if (px && image.format == PIXELFORMAT_UNCOMPRESSED_GRAYSCALE) {
            for (int y = 0; y < image.height; ++y) {
                const unsigned char* row = px + y * image.width;
                int x = 0;
                while (x < image.width) {
                    while (x < image.width && row[x] < 24) ++x;                 // skip empty pixels
                    if (x >= image.width) break;
                    const int start = x;
                    while (x < image.width && row[x] >= 24) ++x;
                    const int end = x - 1;
                    // A partly covered end pixel pulls that end inwards by the uncovered share.
                    const float x0 = start + (1.0f - row[start] / 255.0f), x1 = end + row[end] / 255.0f;
                    if (x1 > x0)
                        f.runs.push_back(Tc3MenuRun{glyphs[i].offsetX + x0, glyphs[i].offsetX + x1, static_cast<float>(glyphs[i].offsetY + y)});
                }
            }
        }
        g.runCount = static_cast<uint32_t>(f.runs.size()) - g.firstRun;
        if (32 + i == 'H') { f.capTop = static_cast<float>(glyphs[i].offsetY); f.capHeight = static_cast<float>(image.height); }
    }
    UnloadFontData(glyphs, 95);
    f.loaded = true;
    std::fprintf(stderr, "[tc3:menu] font %s at %d px: %zu runs\n", path, pixels, f.runs.size());
    return true;
}
