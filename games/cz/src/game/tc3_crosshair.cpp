// The crosshair for the pretend GunCon, drawn inside the renderer: a small GS packet (flat-coloured, alpha-blended
// triangle strips) added to the stream just before each field is handed over, into the frame buffer that field
// shows. It is ordinary GS drawing, so it works with every renderer and platform, scales with the render
// resolution, and appears in captures. It shows the pointer where it was when the field was sent, so it trails the
// mouse by about a frame.
// On or off, the trail, the glow, the size and the trail's length are settings (tc3_settings.h): the Quick Menu
// changes them while the game runs. TC3_CROSSHAIR=0/1 and TC3_CROSSHAIR_TRAIL=1 set the first two at start-up.
// It is always drawn while the Quick Menu is open: it is the menu's pointer.
//
// Since 2026-11-15 the same triangles are drawn by the renderer's overlay instead (the PCSX2 bridge's Dear ImGui
// frame, at the window's resolution, as each field is presented: draw_triangles in tc3-bridge.patch) whenever the
// bridge can do it. Reason (user): when the game freezes the picture at the end of an area it stops redrawing the
// frame buffer, and a crosshair drawn into that buffer was never wiped, so it and its trail piled up. The overlay
// is drawn afresh on every presented field and touches nothing of the game's. It is also sharp at any game
// resolution and is the Quick Menu's pointer, glow and trail included. The GS packet below remains for a bridge
// without draw_triangles (and TC3_CROSSHAIR_SHARP=0), with that fault.
//   TC3_CROSSHAIR_DEMO=1    test: the crosshair follows a fixed looping path instead of the mouse
// Design (user's choice, 2026-11-15): a ring with four short ticks outside it and a centre dot, in the red of the
// game's own gun sight, with a dark edge so it reads on light and dark scenes. Sizes are in units of the 640x448
// picture; the buffer is a 640x224 field, so vertical positions are halved. Edges are feathered with vertex alpha.
//
// GS state: the packet sets PRMODECONT, FRAME_1 (alpha masked), ZBUF_1 (writes masked), XYOFFSET_1, SCISSOR_1,
// TEST_1, ALPHA_1, PRIM and RGBAQ and does not put them back. The game sets the frame registers again at the start
// of every frame; whether it ever relies on TEST_1 or ALPHA_1 surviving from one frame to the next is checked by
// comparing captures with and without the crosshair, not proven.
#include "tc3_settings.h"
#include "tc3_gs_draw.h"
#include "../../third_party/pcsx2_gs_bridge/rrv_pcsx2_gs_bridge.h"
#include <algorithm>
#include <cstddef>
#include <mutex>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

bool tc3GunconAim(double& u, double& v);                    // tc3_guncon.cpp: the pointer in the picture, 0..1
bool tc3GunconAim2(double& u, double& v);                   // the second player's, when there is one
extern std::atomic<uint64_t> g_tc3MoviePictures;            // pictures the movie decoder has delivered

namespace {
struct Colour { uint8_t r, g, b; };
constexpr Colour kRed{255, 40, 40}, kDark{0, 0, 0};
// The second player's crosshair is blue (the user, 2026-11-27; the games mark player 2 in blue themselves).
// A gun's colour is a setting (the CROSSHAIR page); its trail's bright core is that colour brought 60% of the way
// to white (as the first red and blue were: 255 40 40 with 255 170 170, 50 130 255 with 170 205 255).
Colour gunColour(int player) {
    const Tc3Rgb c = tc3CrosshairRgb(tc3Settings().colour[player & 1].load(std::memory_order_relaxed));
    return Colour{c.r, c.g, c.b};
}
Colour gunTrailColour(int player) {
    const Colour c = gunColour(player);
    const auto up = [](uint8_t v) { return static_cast<uint8_t>(v + (255 - v) * 3 / 5); };
    return Colour{up(c.r), up(c.g), up(c.b)};
}
constexpr double kPi = 3.14159265358979323846;

// A corner of a triangle for the overlay: a place in the picture (in its 640x448 units, stretched with the picture
// when the picture is stretched) plus an offset from it that is never stretched, and a colour.
struct Corner { float ax, ay, ox, oy; uint32_t abgr; };
std::mutex g_overlayMutex;
std::vector<Corner> g_overlay;                               // the latest crosshair, for the overlay; empty = none
// TC3_LAT_STATS=1 (diagnostic, 2026-11-21): the overlay's crosshair is the pointer as sampled when the game's field was
// handed over (tc3CrosshairPacket); every 5 s the overlay prints how old that sample is when it is presented (mean and
// worst), and how many presents showed a sample already shown. The same in every game, for comparing them.
std::atomic<int64_t> g_overlaySampleNs{0};
const bool g_latStats = [] { const char* v = std::getenv("TC3_LAT_STATS"); return v && v[0] == '1'; }();
int64_t latNowNs() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
std::atomic<bool> g_overlayCan{false};                       // the bridge can draw triangles

struct Packet {
    std::vector<uint8_t>& out;
    std::vector<Corner>* corners = nullptr;                      // set: triangles for the overlay instead of a GS packet
    bool anchored = false; double anchorX = 0, anchorY = 0;      // overlay: offsets are taken from this place
    Corner strip0{}, strip1{}; int inStrip = 0;
    size_t tagAt = 0; uint32_t entries = 0;
    double yScale = 0.5;                                         // buffer lines per unit: 0.5 for a field, 1 over a movie's full frame
    double squash = 1.0, centreX = 0.0;                          // narrowing about centreX, for a stretched picture
    explicit Packet(std::vector<uint8_t>& o) : out(o) {
        tagAt = out.size(); out.resize(tagAt + 16);
    }
    void reg(uint8_t r, uint64_t value) {
        const size_t at = out.size(); out.resize(at + 16);
        const uint64_t which = r;
        std::memcpy(out.data() + at, &value, 8); std::memcpy(out.data() + at + 8, &which, 8);
        ++entries;
    }
    void strip() { inStrip = 0; if (!corners) reg(0x00, 4u | (1u << 3) | (1u << 6)); }    // PRIM: triangle strip, Gouraud, alpha blending
    void vertex(double x, double y448, Colour c, double alpha) {
        if (corners) {                                           // the strip as separate triangles
            const uint32_t a = static_cast<uint32_t>(std::lround(std::fmin(std::fmax(alpha, 0.0), 1.0) * 255.0));
            Corner v{static_cast<float>(anchored ? anchorX : x), static_cast<float>(anchored ? anchorY : y448),
                     static_cast<float>(anchored ? x - anchorX : 0.0), static_cast<float>(anchored ? y448 - anchorY : 0.0),
                     c.r | (uint32_t(c.g) << 8) | (uint32_t(c.b) << 16) | (a << 24)};
            if (inStrip >= 2) { corners->push_back(strip0); corners->push_back(strip1); corners->push_back(v); }
            strip0 = strip1; strip1 = v; ++inStrip;
            return;
        }
        const uint64_t a = static_cast<uint64_t>(std::lround(std::fmin(std::fmax(alpha, 0.0), 1.0) * 128.0));
        reg(0x01, c.r | (uint64_t(c.g) << 8) | (uint64_t(c.b) << 16) | (a << 24) | (uint64_t(0x3F800000u) << 32));
        const double fx = std::fmin(std::fmax(centreX + (x - centreX) * squash, -8.0), 648.0), fy = std::fmin(std::fmax(y448 * yScale, -8.0), 456.0);
        const uint64_t gx = static_cast<uint64_t>(std::lround((fx + 16.0) * 16.0)), gy = static_cast<uint64_t>(std::lround((fy + 16.0) * 16.0));
        reg(0x05, gx | (gy << 16));                              // XYZ2 (kicks the vertex); z 0
    }
    void finish() {                                              // one PACKED tag of A+D pairs, end of packet
        const uint64_t lo = (entries & 0x7FFFu) | (1ull << 15) | (1ull << 60), hi = 0xEull;
        std::memcpy(out.data() + tagAt, &lo, 8); std::memcpy(out.data() + tagAt + 8, &hi, 8);
    }
};

// A ring band between two radii, each with its own alpha.
void band(Packet& p, double cx, double cy, double r0, double a0, double r1, double a1, Colour c) {
    constexpr int kSteps = 40;
    p.strip();
    for (int i = 0; i <= kSteps; ++i) {
        const double t = 2.0 * kPi * i / kSteps, ux = std::cos(t), uy = std::sin(t);
        p.vertex(cx + ux * r0, cy + uy * r0, c, a0);
        p.vertex(cx + ux * r1, cy + uy * r1, c, a1);
    }
}
// A stroke of half-width h with a feather f on each side, between two points.
void stroke(Packet& p, double x0, double y0, double x1, double y1, double h, double f, Colour c, double alpha) {
    const double dx = x1 - x0, dy = y1 - y0, len = std::hypot(dx, dy);
    if (len < 1e-6) return;
    const double nx = -dy / len, ny = dx / len;
    const double offs[4] = {-(h + f), -h, h, h + f}, alphas[4] = {0.0, alpha, alpha, 0.0};
    for (int i = 0; i < 3; ++i) {
        p.strip();
        p.vertex(x0 + nx * offs[i], y0 + ny * offs[i], c, alphas[i]);
        p.vertex(x0 + nx * offs[i + 1], y0 + ny * offs[i + 1], c, alphas[i + 1]);
        p.vertex(x1 + nx * offs[i], y1 + ny * offs[i], c, alphas[i]);
        p.vertex(x1 + nx * offs[i + 1], y1 + ny * offs[i + 1], c, alphas[i + 1]);
    }
}
// A soft glow around the segment from (x0, y0) to (x1, y1): full alpha on the segment, a third of it half-way out,
// nothing at `radius`, with round ends.
void capsule(Packet& p, double x0, double y0, double x1, double y1, double radius, double alpha, Colour c, double midPart = 0.33) {
    const double dx = x1 - x0, dy = y1 - y0, len = std::hypot(dx, dy);
    if (len < 1e-6) return;
    const double base = std::atan2(dy, dx);
    constexpr int kArc = 12;                                     // steps in each half-circle
    for (int ring = 0; ring < 2; ++ring) {
        const double r0 = ring ? radius * 0.5 : 0.0, r1 = ring ? radius : radius * 0.5;
        const double a0 = ring ? alpha * midPart : alpha, a1 = ring ? 0.0 : alpha * midPart;
        p.strip();
        for (int i = 0; i <= 2 * kArc + 2; ++i) {
            const int k = i % (2 * kArc + 2);                    // around the far end, then around the near end, and close
            const bool far = k <= kArc;
            const double angle = base + (far ? -kPi / 2 + kPi * k / kArc : kPi / 2 + kPi * (k - kArc - 1) / kArc);
            const double cx = far ? x1 : x0, cy = far ? y1 : y0, ux = std::cos(angle), uy = std::sin(angle);
            p.vertex(cx + ux * r0, cy + uy * r0, c, a0);
            p.vertex(cx + ux * r1, cy + uy * r1, c, a1);
        }
    }
}
void ringStroke(Packet& p, double cx, double cy, double r, double h, double f, Colour c, double alpha) {
    band(p, cx, cy, r - h - f, 0.0, r - h, alpha, c);
    band(p, cx, cy, r - h, alpha, r + h, alpha, c);
    band(p, cx, cy, r + h, alpha, r + h + f, 0.0, c);
}
void disc(Packet& p, double cx, double cy, double r, double f, Colour c, double alpha) {
    band(p, cx, cy, 0.0, alpha, r, alpha, c);
    band(p, cx, cy, r, alpha, r + f, 0.0, c);
}
// A soft halo around the ring and the ticks: full strength on the lines, `midPart` of it half-way out, nothing at
// `reach`, so it has no visible boundary. Each tick's is a capsule, so its ends fade out as well. `dot`: around the
// centre dot too (for a halo that is not centred on the crosshair: the shadow).
void halo(Packet& p, double x, double y, double ring, double tick0, double tick1, double reach, double alpha, double midPart, Colour c, bool dot) {
    const double mid = alpha * midPart;
    band(p, x, y, ring - reach, 0.0, ring - reach * 0.5, mid, c);
    band(p, x, y, ring - reach * 0.5, mid, ring, alpha, c);
    band(p, x, y, ring, alpha, ring + reach * 0.5, mid, c);
    band(p, x, y, ring + reach * 0.5, mid, ring + reach, 0.0, c);
    capsule(p, x + tick0, y, x + tick1, y, reach, alpha, c, midPart);
    capsule(p, x - tick0, y, x - tick1, y, reach, alpha, c, midPart);
    capsule(p, x, y + tick0, x, y + tick1, reach, alpha, c, midPart);
    capsule(p, x, y - tick0, x, y - tick1, reach, alpha, c, midPart);
    if (dot) {
        band(p, x, y, 0.0, alpha, reach * 0.5, mid, c);
        band(p, x, y, reach * 0.5, mid, reach, 0.0, c);
    }
}
// The crosshair in one of six looks (Tc3Settings::style; the user chose them from a sheet of mock-ups, 2026-11-30,
// in place of the white glow of 2026-11-15 and its three levels: "I don't love it"). All are the same ring, ticks
// and dot; what differs is what lies under and around the lines.
enum { kStylePlain, kStyleEdge, kStyleGlow, kStyleShade, kStyleWhite, kStyleBold };
void crosshair(Packet& p, double x, double y, double k, int style, Colour colour = kRed) {   // k: the size setting, 1 = 100%
    const double kRing = 7.0 * k, kTick0 = 9.2 * k, kTick1 = 13.2 * k, w = std::sqrt(k);
    constexpr Colour kWhite{255, 255, 255};
    // glow: the gun's own colour, tighter than the white glow was (5.5 units; that reached 4.5 to 9)
    if (style == kStyleGlow) halo(p, x, y, kRing, kTick0, kTick1, 5.5 * k, 0.75, 0.25, colour, false);
    // shade: a soft dark copy 1.1 units down and to the right
    if (style == kStyleShade) halo(p, x + 1.1 * w, y + 1.1 * w, kRing, kTick0, kTick1, 3.4 * w, 0.75, 0.25, kDark, true);
    // The lines, bottom layer first: {colour, half-width, feather, alpha, how far a tick's ends reach out, dot radius}.
    struct Layer { Colour c; double h, f, a, cap, dot; };
    const bool bold = style == kStyleBold, white = style == kStyleWhite;
    const Layer layers[3] = {
        {kWhite, 2.05, 0.45, style == kStyleEdge ? 0.95 : 0.0, 1.4, 2.15},                 // edge: a hard white outline
        white ? Layer{colour, 1.45, 0.5, 1.0, 0.8, 1.55}                                   // white: the gun's colour is the edge
              : Layer{kDark, bold ? 1.75 : 1.25, 0.5, 0.7, bold ? 0.9 : 0.6, bold ? 1.75 : 1.35},
        {white ? kWhite : colour, bold ? 0.95 : 0.55, 0.45, 1.0, 0.0, bold ? 1.0 : 0.7}};
    for (const Layer& l : layers) {
        if (l.a <= 0.0) continue;
        const double h = l.h * w, cap = l.cap * w;
        ringStroke(p, x, y, kRing, h, l.f, l.c, l.a);
        stroke(p, x + kTick0 - cap, y, x + kTick1 + cap, y, h, l.f, l.c, l.a);
        stroke(p, x - kTick0 + cap, y, x - kTick1 - cap, y, h, l.f, l.c, l.a);
        stroke(p, x, y + kTick0 - cap, x, y + kTick1 + cap, h, l.f, l.c, l.a);
        stroke(p, x, y - kTick0 + cap, x, y - kTick1 - cap, h, l.f, l.c, l.a);
        disc(p, x, y, l.dot * w, l.f, l.c, l.a);
    }
}

// The look to draw now. TC3_CROSSHAIR_STYLE=<0..5> (test runs): that look whatever the setting is; 9: each look in
// turn, 3 s each, from 60 s after the first crosshair (for one run's pictures of all six).
int styleNow(Tc3Settings& settings) {
    static const int forced = [] { const char* v = std::getenv("TC3_CROSSHAIR_STYLE"); return v && *v ? std::atoi(v) : -1; }();
    if (forced == 9) {
        static const auto t0 = std::chrono::steady_clock::now();
        const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() - 60.0;
        return t < 0.0 ? kStylePlain : static_cast<int>(t / 3.0) % 6;
    }
    const int style = forced >= 0 ? forced : settings.style.load(std::memory_order_relaxed);
    return style >= 0 && style <= kStyleBold ? style : kStylePlain;
}

struct Point { double x, y; };
constexpr int kHistory = 20;                                    // fields of pointer history kept for the trail
Point g_histories[2][kHistory];                                 // each player's
int g_historyCounts[2] = {0, 0};
Point* g_history = g_histories[0];                              // the first player's, as before
int& g_historyCount = g_historyCounts[0];

// The trail: a short ribbon back along the pointer's recent path, widest and most opaque at the crosshair and
// fading to nothing at its tail. Only when the pointer is moving quickly, and never longer than kTrailLength.
void trail(Packet& p, double kTrailLength, int player = 0) {
    constexpr double kSlow = 5.0, kFast = 22.0;   // units of the 640x448 picture; speeds per field
    const Point* const g_history = g_histories[player];
    const int g_historyCount = g_historyCounts[player];
    if (g_historyCount < 2) return;
    const double speed = std::hypot(g_history[0].x - g_history[1].x, g_history[0].y - g_history[1].y);
    if (speed < kSlow) return;
    const double strength = std::fmin(1.0, (speed - kSlow) / (kFast - kSlow));
    // The path, cut at kTrailLength.
    Point path[kHistory]; double along[kHistory]; int count = 1;
    path[0] = g_history[0]; along[0] = 0.0;
    for (int i = 1; i < g_historyCount; ++i) {
        const double dx = g_history[i].x - g_history[i - 1].x, dy = g_history[i].y - g_history[i - 1].y, len = std::hypot(dx, dy);
        if (len < 1e-6) continue;
        const double room = kTrailLength - along[count - 1];
        const double part = std::fmin(1.0, room / len);
        path[count] = Point{path[count - 1].x + dx * part, path[count - 1].y + dy * part};
        along[count] = along[count - 1] + len * part;
        ++count;
        if (part < 1.0) break;
    }
    if (count < 2) return;
    const double total = along[count - 1];
    for (int pass = 0; pass < 2; ++pass) {                       // a soft wide pass, then a brighter core
        const double width = pass ? 1.5 : 3.6, alpha = (pass ? 0.8 : 0.3) * strength;
        const Colour c = pass ? gunTrailColour(player) : gunColour(player);
        p.strip();
        for (int i = 0; i < count; ++i) {
            const Point& a = path[i == 0 ? 0 : i - 1]; const Point& b = path[i == count - 1 ? i : i + 1];
            const double dx = b.x - a.x, dy = b.y - a.y, len = std::hypot(dx, dy);
            const double nx = len > 1e-6 ? -dy / len : 0.0, ny = len > 1e-6 ? dx / len : 0.0;
            const double fade = 1.0 - along[i] / total;
            p.vertex(path[i].x + nx * width * fade, path[i].y + ny * width * fade, c, alpha * fade);
            p.vertex(path[i].x - nx * width * fade, path[i].y - ny * width * fade, c, alpha * fade);
        }
    }
}
}

// Fills `out` with the crosshair's GIF packet for the field that shows the frame buffer in `dispfb` (the DISPFB
// register as the game wrote it). False if there is nothing to draw.
bool tc3CrosshairPacket(uint64_t dispfb, uint64_t display, std::vector<uint8_t>& out) {
    // the pretend GunCon: on by default since 2026-11-27 (the user); TC3_GUNCON=0, the game's own controller support
    static const bool gun = [] { const char* v = std::getenv("TC3_GUNCON"); return !(v && v[0] == '0'); }();
    Tc3Settings& settings = tc3Settings();
    const bool menu = tc3QuickMenuOpen();                        // the menu's pointer is the crosshair, whatever the setting
    const bool enabled = menu || settings.crosshair.load() != 0;
    const bool withTrail = settings.trail.load() != 0;
    static const bool demo = [] { const char* v = std::getenv("TC3_CROSSHAIR_DEMO"); return v && v[0] == '1'; }();
    static const bool sharpWanted = [] { const char* v = std::getenv("TC3_CROSSHAIR_SHARP"); return !(v && v[0] == '0'); }();
    const bool sharp = sharpWanted && g_overlayCan.load(std::memory_order_relaxed);
    // Whatever happens below, the overlay's copy is replaced: by this field's crosshair, or by nothing.
    std::vector<Corner> corners;
    struct Publish { std::vector<Corner>& list; ~Publish() { std::lock_guard<std::mutex> lock(g_overlayMutex); g_overlay.swap(list); } } publish{corners};
    if (!enabled || !(gun || demo || menu)) return false;
    if (tc3QuickMenuCalibrating()) return false;                 // the player aims at the targets by eye
    if (!sharp && tc3QuickMenuSharp()) return false;             // the menu's overlay covers the picture and draws a plain pointer

    // Not over a movie (pictures decoded in the last half second).
    static uint64_t pictures = 0;
    static auto lastPicture = std::chrono::steady_clock::now() - std::chrono::seconds(10);
    const auto now = std::chrono::steady_clock::now();
    if (const uint64_t seen = g_tc3MoviePictures.load(std::memory_order_relaxed); seen != pictures) { pictures = seen; lastPicture = now; }
    if (!menu && now - lastPicture < std::chrono::milliseconds(500)) { g_historyCount = 0; return false; }

    double u = 0.0, v = 0.0;
    if (demo) {
        static const auto t0 = now;
        const double t = std::chrono::duration<double>(now - t0).count();
        const double burst = 0.5 + 0.5 * std::sin(t * 0.9);          // slow, then fast, so the trail comes and goes
        static double phase = 0.0; phase += (0.004 + 0.07 * burst * burst);
        u = 0.5 + 0.32 * std::cos(phase); v = 0.5 + 0.27 * std::sin(phase * 1.3);
    }
    // Each player's crosshair (the second player's only in play: the Quick Menu's pointer is the first's).
    bool shown[2] = {demo || tc3GunconAim(u, v), false};
    Point ats[2] = {Point{u * 640.0, v * 448.0}, Point{0.0, 0.0}};
    if (double u2 = 0.0, v2 = 0.0; !menu && tc3GunconAim2(u2, v2)) { shown[1] = true; ats[1] = Point{u2 * 640.0, v2 * 448.0}; }
    for (int player = 0; player < 2; ++player) {
        if (!shown[player]) { g_historyCounts[player] = 0; continue; }
        Point* const history = g_histories[player];
        for (int i = kHistory - 1; i > 0; --i) history[i] = history[i - 1];
        history[0] = ats[player];
        if (g_historyCounts[player] < kHistory) ++g_historyCounts[player];
    }
    if (!shown[0] && !shown[1]) return false;
    const Point at = ats[0];

    static const double kSizes[4] = {0.75, 1.0, 1.25, 1.5}, kLengths[3] = {78.0, 120.0, 190.0};
    if (sharp) {
        std::vector<uint8_t> unused;
        Packet p(unused);
        p.corners = &corners;
        for (int player = 0; player < 2; ++player) {
            if (!shown[player]) continue;
            p.anchored = false;
            if (withTrail) trail(p, kLengths[settings.trailLength.load() % 3], player);
            p.anchored = true; p.anchorX = ats[player].x; p.anchorY = ats[player].y;
            crosshair(p, ats[player].x, ats[player].y, kSizes[settings.size.load() & 3], styleNow(settings),
                      gunColour(player));
        }
        g_overlaySampleNs.store(latNowNs(), std::memory_order_relaxed);
        return false;                                            // nothing for the GS
    }
    Packet p(out);
    p.yScale = ((display >> 44) & 0x7FFu) + 1u > 300u ? 1.0 : 0.5;
    const uint64_t fbp = dispfb & 0x1FFu, fbw = (dispfb >> 9) & 0x3Fu, psm = (dispfb >> 15) & 0x1Fu;
    p.reg(0x1A, 1);                                              // PRMODECONT: attributes from PRIM
    p.reg(0x4C, fbp | (fbw << 16) | (psm << 24) | (0xFF000000ull << 32)); // FRAME_1: the shown buffer, alpha kept
    p.reg(0x4E, 0x8Cull | (1ull << 24) | (1ull << 32));          // ZBUF_1: the game's depth buffer, writes masked
    p.reg(0x18, (16ull * 16) | ((16ull * 16) << 32));            // XYOFFSET_1: 16, 16 (coordinates carry the same)
    p.reg(0x40, 0ull | (639ull << 16) | (0ull << 32) | (static_cast<uint64_t>(448.0 * p.yScale - 1.0) << 48)); // SCISSOR_1: the whole buffer
    p.reg(0x47, (1ull << 16) | (1ull << 17));                    // TEST_1: no alpha test, depth test always passes
    p.reg(0x42, 0x44);                                           // ALPHA_1: (Cs - Cd) * As + Cd
    // Trail lengths: short and medium are what medium and long used to be; long is new (user, 2026-11-15).
    for (int player = 0; player < 2; ++player) {
        if (!shown[player]) continue;
        p.squash = 1.0;                                          // the trail is positions: left as it is
        if (withTrail) trail(p, kLengths[settings.trailLength.load() % 3], player);
        p.squash = tc3draw::g_squash.load(std::memory_order_relaxed); p.centreX = ats[player].x;
        crosshair(p, ats[player].x, ats[player].y, kSizes[settings.size.load() & 3], styleNow(settings),
                  gunColour(player));
    }
    p.finish();
    return true;
}

// Called by the PCSX2 bridge on the renderer's thread just before it presents each field (tc3_gs_pcsx2.cpp), after
// the Quick Menu's overlay, so the crosshair lies on top of the menu. Draws the latest crosshair in the window's
// own pixels. Returns false when this bridge cannot draw triangles (the GS packet is used then).
// The 640x448 picture is shown 4:3: a unit is picW/640 wide and picH/448 tall, as on the GS path.
bool tc3CrosshairOverlay(const RrvPcsx2GsBridgeUi* ui) {
    const bool can = ui->struct_size >= offsetof(RrvPcsx2GsBridgeUi, draw_triangles) + sizeof(void*) && ui->draw_triangles != nullptr;
    g_overlayCan.store(can, std::memory_order_relaxed);
    if (!can) return false;
    static std::vector<Corner> corners;
    { std::lock_guard<std::mutex> lock(g_overlayMutex); corners = g_overlay; }
    if (corners.empty()) return true;
    if (g_latStats) {
        static int64_t windowStart = 0, lastSample = 0;
        static double sum = 0.0, worst = 0.0;
        static uint64_t presents = 0, repeats = 0;
        const int64_t now = latNowNs(), sample = g_overlaySampleNs.load(std::memory_order_relaxed);
        if (windowStart == 0) windowStart = now;
        const double age = (now - sample) / 1e6;
        sum += age; worst = std::max(worst, age); ++presents;
        if (sample == lastSample) ++repeats;
        lastSample = sample;
        if (now - windowStart >= 5000000000LL) {
            std::fprintf(stderr, "[tc3:latency] overlay crosshair: %llu presents in %.1f s, sample age at present mean %.2f ms, worst %.2f ms; %llu showed a sample already shown\n",
                         static_cast<unsigned long long>(presents), (now - windowStart) / 1e9, sum / presents, worst, static_cast<unsigned long long>(repeats));
            windowStart = now; sum = 0.0; worst = 0.0; presents = 0; repeats = 0;
        }
    }
    const double w = ui->display_width, h = ui->display_height;
    const bool stretched = tc3Settings().aspect.load() == 1;
    const double picH = stretched ? h : std::fmin(h, w * 0.75), picW = picH * 4.0 / 3.0;
    const double sy = picH / 448.0, sx = picW / 640.0, top = (h - picH) * 0.5, across = stretched ? w / 640.0 : sx;
    static std::vector<float> xy; static std::vector<uint32_t> colours;
    xy.resize(corners.size() * 2); colours.resize(corners.size());
    for (size_t i = 0; i < corners.size(); ++i) {
        const Corner& c = corners[i];
        xy[2 * i] = static_cast<float>(w * 0.5 + (c.ax - 320.0) * across + c.ox * sx);
        xy[2 * i + 1] = static_cast<float>(top + c.ay * sy + c.oy * sy);
        colours[i] = c.abgr;
    }
    ui->draw_triangles(xy.data(), colours.data(), static_cast<int>(corners.size()));
    return true;
}
bool tc3CrosshairOverlayReady() { return g_overlayCan.load(std::memory_order_relaxed); }
