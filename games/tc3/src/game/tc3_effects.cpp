// Bloom, as the consoles of the time did it: with the GS itself. After the game has finished a frame and before the
// field is shown, a packet of our own (tc3_gs_draw.h) copies the frame at half size into the buffer that is not being
// shown, subtracts a threshold so only bright areas remain, shrinks that twice more (bilinear, which blurs it), and
// adds the small copies back over the frame. No renderer changes: it is ordinary GS drawing, so PCSX2 does it on the
// GPU at whatever scale it renders at.
// The scratch space is the game's depth buffer (the caller passes its address): the frame is finished, so its depth
// is no longer needed, and the game clears it before the next frame that uses it. The other frame buffer is no use:
// with the early kick it already holds the next frame.
// TRIAL (2026-11-15), NOT USABLE YET: the glow itself looks right, but using the depth buffer as scratch damages
// the next frame's depth in play (objects drawn in the wrong order in the market demo). See HANDOVER.md.
// The whole frame is bloomed, HUD included, because the pass runs at the end of the frame.
//   TC3_BLOOM=1               on (a setting once the look is agreed)
//   TC3_BLOOM_THRESHOLD=<n>   0..255, what counts as bright (default 150)
//   TC3_BLOOM_STRENGTH=<n>    0..128, how much is added back (default 64)
// GS state left changed: TEX0_1, TEX1_1, CLAMP_1, COLCLAMP, ALPHA_1, TEST_1, FRAME_1, SCISSOR_1, XYOFFSET_1, ZBUF_1.
#include "tc3_gs_draw.h"
#include <cstdlib>

bool tc3BloomPacket(uint64_t dispfb, uint64_t display, uint32_t otherFbp, std::vector<uint8_t>& out) {
    static const bool on = [] { const char* v = std::getenv("TC3_BLOOM"); return v && v[0] == '1'; }();
    static const uint64_t threshold = [] { const char* v = std::getenv("TC3_BLOOM_THRESHOLD"); return static_cast<uint64_t>(v ? std::atoi(v) & 255 : 150); }();
    static const uint64_t strength = [] { const char* v = std::getenv("TC3_BLOOM_STRENGTH"); return static_cast<uint64_t>(v ? std::atoi(v) & 255 : 64); }();
    const uint32_t fbp = static_cast<uint32_t>(dispfb & 0x1FFu);
    if (!on || tc3draw::linesPerUnit(display) != 0.5 || otherFbp == fbp || otherFbp == 0 || otherFbp > 0x1FFu) return false;   // fields only

    tc3draw::Draw d(out);
    const auto xy = [](double x, double y) { return static_cast<uint64_t>(std::lround((x + 16.0) * 16.0)) | (static_cast<uint64_t>(std::lround((y + 16.0) * 16.0)) << 16); };
    const auto uv = [](double u, double v) { return static_cast<uint64_t>(std::lround(u * 16.0)) | (static_cast<uint64_t>(std::lround(v * 16.0)) << 16); };
    const auto target = [&](uint32_t buffer, uint64_t x0, uint64_t y0, uint64_t x1, uint64_t y1) {
        d.reg(0x4C, buffer | (10ull << 16) | (0xFF000000ull << 32));                       // FRAME_1: 640 wide, 32-bit, alpha kept
        d.reg(0x40, x0 | ((x1 - 1) << 16) | (y0 << 32) | ((y1 - 1) << 48));                // SCISSOR_1
    };
    const auto source = [&](uint32_t buffer) {                                             // a frame buffer as a 1024x256 texture
        d.reg(0x3F, 0);                                                                    // TEXFLUSH: what was just drawn can be sampled
        d.reg(0x06, (buffer * 32ull) | (10ull << 14) | (10ull << 26) | (8ull << 30) | (1ull << 35));   // TEX0_1: RGB, decal
    };
    const auto copy = [&](double u0, double v0, double u1, double v1, double x0, double y0, double x1, double y1, bool blend) {
        d.reg(0x00, 6u | (1u << 4) | (1u << 8) | (blend ? (1u << 6) : 0u));                // PRIM: sprite, textured, UV, blending?
        d.reg(0x01, 0x80808080ull | (uint64_t(0x3F800000u) << 32));
        d.reg(0x03, uv(u0 + 0.5, v0 + 0.5)); d.reg(0x05, xy(x0, y0));
        d.reg(0x03, uv(u1 - 0.5, v1 - 0.5)); d.reg(0x05, xy(x1, y1));
    };
    const auto fill = [&](double x0, double y0, double x1, double y1, uint64_t grey, uint64_t alphaReg) {
        d.reg(0x42, alphaReg);
        d.reg(0x00, 6u | (1u << 6));                                                       // PRIM: sprite, flat, blending
        d.reg(0x01, grey | (grey << 8) | (grey << 16) | (0x80ull << 24) | (uint64_t(0x3F800000u) << 32));
        d.reg(0x05, xy(x0, y0)); d.reg(0x05, xy(x1, y1));
    };
    d.reg(0x1A, 1);                                              // PRMODECONT
    d.reg(0x4E, uint64_t(otherFbp) | (1ull << 24) | (1ull << 32)); // ZBUF_1: the game's own, writes masked
    d.reg(0x18, (16ull * 16) | ((16ull * 16) << 32));            // XYOFFSET_1
    d.reg(0x47, (1ull << 16) | (1ull << 17));                    // TEST_1: everything passes
    d.reg(0x46, 1);                                              // COLCLAMP: clamp, so the subtraction stops at black
    d.reg(0x14, (1ull << 5) | (1ull << 6));                      // TEX1_1: bilinear both ways
    d.reg(0x08, 0x5);                                            // CLAMP_1: clamp both ways

    // 1. the frame at half size into the other buffer, top left
    target(otherFbp, 0, 0, 320, 112);
    source(fbp);
    copy(0, 0, 640, 224, 0, 0, 320, 112, false);
    // 2. keep only what is brighter than the threshold: Cd - threshold, then double it
    fill(0, 0, 320, 112, threshold, 0x1ull | (2ull << 4) | (2ull << 6) | (0x80ull << 32));          // (Cd - Cs) * 1
    fill(0, 0, 320, 112, 0, 0x1ull | (2ull << 2) | (2ull << 4) | (1ull << 6) | (0x80ull << 32));    // (Cd - 0) * 1 + Cd
    // 3. shrink it twice more, beside the first copy (each shrink is a blur)
    target(otherFbp, 320, 0, 480, 56);
    source(otherFbp);
    copy(0, 0, 320, 112, 320, 0, 480, 56, false);
    target(otherFbp, 480, 0, 560, 28);
    source(otherFbp);
    copy(320, 0, 480, 56, 480, 0, 560, 28, false);
    // 4. add the small copies back over the frame: Cs * strength + Cd
    target(fbp, 0, 0, 640, 224);
    d.reg(0x42, (2ull << 2) | (2ull << 4) | (1ull << 6) | (strength << 32));
    source(otherFbp);
    copy(320, 0, 480, 56, 0, 0, 640, 224, true);
    copy(480, 0, 560, 28, 0, 0, 640, 224, true);
    d.finish();
    return true;
}
