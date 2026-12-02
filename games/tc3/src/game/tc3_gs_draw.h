// Our own drawing into the game's picture (the gun's crosshair, the Quick Menu): a GIF packet of A+D register
// writes, built here and submitted just before a field is handed to the renderer (tc3_gs_pcsx2.cpp, sendField).
// Positions are in units of the 640x448 picture. The buffer is usually a 640x224 field, so y is halved on the way
// out; while a movie plays the game shows a full 640x448 frame instead (DISPLAY's height says which), and y goes
// out as it is. Without that the menu filled only the top half of the screen over movies (user, 2026-11-15).
// Everything is drawn through context 1 with XYOFFSET (16, 16), which Draw::begin sets.
#pragma once
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace tc3draw {
struct Colour { uint8_t r, g, b; };

// With the picture stretched to a 16:9 window (a setting) everything in it is widened by a third. Our own drawing
// is narrowed by the same amount first, about a centre line, so it comes out with its proper shape: the Quick
// Menu about the middle of the screen, the crosshair about itself. Set once a field by tc3QuickMenuPacket.
inline std::atomic<double> g_squash{1.0};

// Buffer lines per unit of the 448-line picture, from the DISPLAY register of the circuit being shown.
inline double linesPerUnit(uint64_t display) { return ((display >> 44) & 0x7FFu) + 1u > 300u ? 1.0 : 0.5; }

struct Draw {
    std::vector<uint8_t>& out;
    size_t tagAt = 0; uint32_t entries = 0;
    double yScale = 0.5, squash = 1.0;
    explicit Draw(std::vector<uint8_t>& o) : out(o) { openTag(); }
    void openTag() { tagAt = out.size(); out.resize(tagAt + 16); entries = 0; }
    void closeTag(bool last) {                                   // one PACKED tag of A+D pairs
        const uint64_t lo = (entries & 0x7FFFu) | (last ? (1ull << 15) : 0ull) | (1ull << 60), hi = 0xEull;
        std::memcpy(out.data() + tagAt, &lo, 8); std::memcpy(out.data() + tagAt + 8, &hi, 8);
    }
    void reg(uint8_t r, uint64_t value) {
        if (entries == 0x7FFFu) { closeTag(false); openTag(); }
        const size_t at = out.size(); out.resize(at + 16);
        const uint64_t which = r;
        std::memcpy(out.data() + at, &value, 8); std::memcpy(out.data() + at + 8, &which, 8);
        ++entries;
    }
    // The registers every packet starts with: the buffer the field shows (alpha kept), the game's depth buffer with
    // writes masked, the whole field, no tests, ordinary alpha blending.
    void begin(uint64_t dispfb, uint64_t display) {
        yScale = linesPerUnit(display);
        squash = g_squash.load(std::memory_order_relaxed);
        const uint64_t fbp = dispfb & 0x1FFu, fbw = (dispfb >> 9) & 0x3Fu, psm = (dispfb >> 15) & 0x1Fu;
        reg(0x1A, 1);                                            // PRMODECONT: attributes from PRIM
        reg(0x4C, fbp | (fbw << 16) | (psm << 24) | (0xFF000000ull << 32)); // FRAME_1
        reg(0x4E, 0x8Cull | (1ull << 24) | (1ull << 32));        // ZBUF_1
        reg(0x18, (16ull * 16) | ((16ull * 16) << 32));          // XYOFFSET_1
        reg(0x40, 0ull | (639ull << 16) | (0ull << 32) | (static_cast<uint64_t>(448.0 * yScale - 1.0) << 48)); // SCISSOR_1
        reg(0x47, (1ull << 16) | (1ull << 17));                  // TEST_1: depth test always passes
        reg(0x42, 0x44);                                         // ALPHA_1: (Cs - Cd) * As + Cd
    }
    uint64_t xyz(double x, double y448) const {
        const double fx = std::fmin(std::fmax(320.0 + (x - 320.0) * squash, -8.0), 648.0), fy = std::fmin(std::fmax(y448 * yScale, -8.0), 456.0);
        const uint64_t gx = static_cast<uint64_t>(std::lround((fx + 16.0) * 16.0)), gy = static_cast<uint64_t>(std::lround((fy + 16.0) * 16.0));
        return gx | (gy << 16);
    }
    static uint64_t rgba(Colour c, double alpha) {
        const uint64_t a = static_cast<uint64_t>(std::lround(std::fmin(std::fmax(alpha, 0.0), 1.0) * 128.0));
        return c.r | (uint64_t(c.g) << 8) | (uint64_t(c.b) << 16) | (a << 24) | (uint64_t(0x3F800000u) << 32);
    }
    void strip() { reg(0x00, 4u | (1u << 3) | (1u << 6)); }      // PRIM: triangle strip, Gouraud, alpha blending
    void vertex(double x, double y448, Colour c, double alpha) { reg(0x01, rgba(c, alpha)); reg(0x05, xyz(x, y448)); }
    void finish() { closeTag(true); }
};
}
