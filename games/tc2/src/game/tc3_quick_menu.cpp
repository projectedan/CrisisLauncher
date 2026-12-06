// The Quick Menu (F1): options changed while the game runs, driven with the mouse alone. The player shoots a
// toggle, an arrow, a page tab, CLOSE or QUIT GAME; each hit gives a short beep.
// Look (the user's choice of mock-ups, 2026-11-15, logs/quick_menu_mockup_90s.png): Namco's late-90s console menus
// blended: a flat charcoal sheet with an accent-coloured spine (each game's own), a big thin lower-case title, numbered rows and hairlines
// (Ridge Racer Type 4); small monospaced captions, a survey grid over the dimmed game and corner brackets on the
// row under the pointer (Ace Combat 3); red kept for the sight and QUIT GAME (Time Crisis). Every option shows all
// its values as a strip of segments and one shot picks a value. Barlow Condensed and Share Tech Mono (SIL OFL 1.1,
// third_party/quickmenu_assets); the beep is from Kenney's Interface Sounds (CC0).
// Each field the menu is laid out as a list of boxes and lines of text, in the units of the 640x448 picture. The
// list is drawn by the renderer's overlay at the window's own resolution (tc3QuickMenuOverlay, called by the PCSX2
// bridge as it presents; sharp whatever the game's resolution, with a pointer of its own since the overlay covers
// the game's crosshair). Where the bridge has no such drawing (an unpatched bridge, TC3_MENU_SHARP=0) the list is
// drawn like the crosshair instead: a GS packet added before each field (tc3_gs_draw.h), shapes as triangle strips
// and text as runs of flat sprites (tc3_menu_font.cpp), at the game's resolution.
// The game keeps running behind the menu; the gun reports nothing to it while the menu is open (tc3_guncon.cpp).
//   TC3_MENU_ASSETS=<folder>   where the fonts and sounds are (default ..\..\third_party\quickmenu_assets)
//   TC3_MENU_BEEP=<file.wav>   the beep, a file in <assets>\sounds (default select_001.wav)
//   TC3_MENU_SHARP=0           draw the menu with the GS, at the game's resolution (the old way)
//   TC3_MENU_DEMO=1            test: the menu is open from the start (TC3_MENU_PAGE=<n>: on that page)
#define NOMINMAX
#include <windows.h>
#include "tc3_gs_draw.h"
#include "tc3_menu_font.h"
#include "tc3_settings.h"
#include "tc3_pad.h"
#include "tc3_wiimote.h"
#include "../../third_party/pcsx2_gs_bridge/rrv_pcsx2_gs_bridge.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>
#include <chrono>
#include <mutex>
#include <cstdio>
#include <cstdlib>
#include <string>
#include "tc3_vr.h"

bool tc3GunconAim(double& u, double& v);                    // tc3_guncon.cpp
bool tc3CrosshairOverlayReady();                            // tc3_crosshair.cpp: the crosshair is drawn by the overlay
bool tc3GunconPadFire();                                    // the controller's right trigger or A
bool tc3GunconPadMenu();                                    // the controller's Back + Start
void tc3SeatsGet(int& one, int& two);                       // each player's device now (the PLAYERS page)
void tc3SeatsSet(int one, int two);
bool tc3GunconAutoCalibratingNow();                         // the gun's calibration screens are being answered
// The calibration notice is up: TC3_NOTICE_TEST=1 holds it up all the time (test: for pictures of it).
bool tc3GunconAutoCalibrating() {
    static const bool test = [] { const char* v = std::getenv("TC3_NOTICE_TEST"); return v && v[0] == '1'; }();
    return test || tc3GunconAutoCalibratingNow();
}
void tc3GsPcsx2SetScale(int scale);                         // tc3_gs_pcsx2.cpp
void tc3GsPcsx2SetStretch(bool stretch);
void tc3GsPcsx2SetSync(bool on);
int tc3GsPcsx2Scale();
void tc3GsDumpStart(const char* path, uint64_t vsyncs);    // tc3_gs_dump.cpp
void tc3RecMark(int number);                                // tc3_recorder.cpp
void tc3Vif1WorkerDumpNext(int mark);                       // tc3_vif1_worker.cpp: the next three VIF1 chains to logs

uint32_t tc3MenuAccentRgb(); // the game's own accent colour, 0xRRGGBB (src/game/tc*_menu_accent.cpp)
namespace {
using tc3draw::Colour; using tc3draw::Draw;
Tc3Settings g_settings;
std::atomic<bool> g_open{false};

std::string assets() { const char* v = std::getenv("TC3_MENU_ASSETS"); return v && *v ? v : "..\\..\\third_party\\quickmenu_assets"; }
// TC3_SETTINGS_FILE (tests, 2026-11-21): another file, so background test runs neither use nor change the player's
// window mode and resolution (borderless at 1440p, the test window behind others ran at 24 FPS).
const char* kSettingsFile = [] { const char* v = std::getenv("TC3_SETTINGS_FILE"); return v && *v ? v : "..\\..\\tc3_settings.ini"; }();

struct Field { const char* key; std::atomic<int>* value; int count; };
Field g_fields[] = {{"crosshair", &g_settings.crosshair, 2}, {"trail", &g_settings.trail, 2}, {"glow", &g_settings.glow, 2},
                    {"size", &g_settings.size, 4}, {"trail_length", &g_settings.trailLength, 3}, {"glow_level", &g_settings.glowLevel, 3},
                    {"style", &g_settings.style, 6},
                    {"window_mode", &g_settings.windowMode, 2}, {"resolution", &g_settings.resolution, 6},
                    {"shot_flash", &g_settings.shotFlash, 2}, {"shot_haze", &g_settings.shotHaze, 2},
                    {"colour_1", &g_settings.colour[0], kTc3CrosshairColours}, {"colour_2", &g_settings.colour[1], kTc3CrosshairColours},
                    {"aspect", &g_settings.aspect, 2}, {"vsync", &g_settings.vsync, 2},
                    {"pad_aim", &g_settings.padAim, 2}, {"pad_speed", &g_settings.padSpeed, 5},
                    {"pad_gyro", &g_settings.padGyro, 2}, {"pad_gyro_speed", &g_settings.padGyroSpeed, 5},
                    {"pad_gyro_hold", &g_settings.padGyroHold, 3},
                    {"pad_swap", &g_settings.padSwapSides, 2},
                    {"vr_auto_cover", &g_settings.vrAutoCover, 2}, {"vr_smooth", &g_settings.vrSmooth, 2},
                    {"vr_size", &g_settings.vrSize, 1601}, {"vr_distance", &g_settings.vrDistance, 1601}, {"vr_curve", &g_settings.vrCurve, 3},
                    {"vr_gun_tilt", &g_settings.vrGunTilt, 91},
                    {"vr_double_gun", &g_settings.vrDoubleGun, 2}, {"vr_gun_hand", &g_settings.vrGunHand, 2},
                    {"wii_cal_on", &g_settings.wiiCalOn, 2}, {"wii_cal_on_2", &g_settings.wiiCalOn2, 2},
                    {"seat_one", &g_settings.seatOne, kTc3SeatDevices + 1}, {"seat_two", &g_settings.seatTwo, kTc3SeatDevices + 1},
                    {"seat_one_key", &g_settings.seatOneKey, 100000000}, {"seat_two_key", &g_settings.seatTwoKey, 100000000}};
const char* const kBindKeys[kTc3PadBinds] = {"trigger", "action", "start", "select", "up", "down", "left", "right", "menu"};
std::once_flag g_loaded;
void loadOnce();
void load() {
    bool padTable = false;                                       // the file has the controller's table
    bool keys2 = false, pad2 = false, wii2 = false;              // the file has gun 2's own tables (issue 14)
    // (first gun 1's defaults, so an entry the file does not have is gun 1's, not empty)
    for (int i = 0; i < kTc3Binds; ++i) for (int j = 0; j < 2; ++j) g_settings.bind2[i][j].store(g_settings.bind[i][j].load());
    for (int i = 0; i < kTc3PadBinds; ++i) for (int j = 0; j < 2; ++j) { g_settings.padBind2[i][j].store(g_settings.padBind[i][j].load()); g_settings.wiiBind2[i][j].store(g_settings.wiiBind[i][j].load()); }
    if (FILE* f = std::fopen(kSettingsFile, "r")) {
        char key[64]; int value;
        while (std::fscanf(f, " %63[^= ] = %d", key, &value) == 2)
        {
            // the controller's and the Wii Remote's tables: one button (a single bit of 16), empty, or Back + Start
            for (int i = 0; i < kTc3PadBinds; ++i) for (int j = 0; j < 2; ++j) {
                const bool one = value > 0 && value < 0x10000 && (value & (value - 1)) == 0;
                char name[40]; std::snprintf(name, sizeof(name), "pad_bind_%s_%d", kBindKeys[i], j + 1);
                if (!std::strcmp(name, key) && (value == 0 || one || value == kTc3PadChord)) { g_settings.padBind[i][j].store(value); padTable = true; }
                std::snprintf(name, sizeof(name), "wii_bind_%s_%d", kBindKeys[i], j + 1);
                if (!std::strcmp(name, key) && (value == 0 || one)) g_settings.wiiBind[i][j].store(value);
                std::snprintf(name, sizeof(name), "pad_bind2_%s_%d", kBindKeys[i], j + 1);
                if (!std::strcmp(name, key) && (value == 0 || one || value == kTc3PadChord)) { g_settings.padBind2[i][j].store(value); pad2 = true; }
                std::snprintf(name, sizeof(name), "wii_bind2_%s_%d", kBindKeys[i], j + 1);
                if (!std::strcmp(name, key) && (value == 0 || one)) { g_settings.wiiBind2[i][j].store(value); wii2 = true; }
                std::snprintf(name, sizeof(name), "vr_bind_%s_%d", kBindKeys[i], j + 1);
                if (!std::strcmp(name, key) && (value == 0 || one)) g_settings.vrBind[i][j].store(value);
            }
            for (Field& field : g_fields) if (!std::strcmp(field.key, key) && value >= 0 && value < field.count) field.value->store(value);
            for (int i = 0; i < kTc3Binds; ++i) for (int j = 0; j < 2; ++j) {
                char name[32]; std::snprintf(name, sizeof(name), "bind_%s_%d", kBindKeys[i], j + 1);
                if (!std::strcmp(name, key) && value >= 0 && value < 255) g_settings.bind[i][j].store(value);
                std::snprintf(name, sizeof(name), "bind2_%s_%d", kBindKeys[i], j + 1);
                if (!std::strcmp(name, key) && value >= 0 && value < 255) { g_settings.bind2[i][j].store(value); keys2 = true; }
                if (i < 6 && j == 0) {
                    std::snprintf(name, sizeof(name), "wii_cal_%d", i);
                    if (!std::strcmp(name, key) && value > -100000000 && value < 100000000) g_settings.wiiCal[i].store(value);
                    std::snprintf(name, sizeof(name), "wii_cal_2_%d", i);   // remote 2's
                    if (!std::strcmp(name, key) && value > -100000000 && value < 100000000) g_settings.wiiCal2[i].store(value);
                }
            }
        }
        std::fclose(f);
    }
    if (const char* v = std::getenv("TC3_CROSSHAIR")) g_settings.crosshair = v[0] != '0';
    if (const char* v = std::getenv("TC3_CROSSHAIR_TRAIL")) g_settings.trail = v[0] == '1';
    if (const char* v = std::getenv("TC3_ASPECT")) g_settings.aspect = v[0] == '1';          // 1: stretched to 16:9 (for test runs)
    if (const char* v = std::getenv("TC3_VSYNC")) g_settings.vsync = v[0] != '0';             // test runs: 0 display sync off
    if (const char* v = std::getenv("TC3_PAD_AIM")) g_settings.padAim = v[0] == '1';         // test runs: 1 free aim
    if (const char* v = std::getenv("TC3_PAD_SPEED")) g_settings.padSpeed = std::clamp(std::atoi(v), 0, 4);
    if (const char* v = std::getenv("TC3_PAD_GYRO")) g_settings.padGyro = v[0] == '1';       // test runs: gyro aim on
    if (const char* v = std::getenv("TC3_PAD_GYRO_HOLD")) g_settings.padGyroHold = std::clamp(std::atoi(v), 0, 2);   // test runs: how it is held
    if (const char* v = std::getenv("TC3_PAD_SWAP")) g_settings.padSwapSides = v[0] == '1'; // test runs: the controller's sides swapped
    // TRIGGER BUTTONS LB / LT, from before the controller had a table: carried into the table once (a file that has
    // the table has had this done), and the old setting is put out.
    if (g_settings.padSwapSides.load() == 1 && !padTable) { g_settings.padBind[kBindTrigger][0].store(kPadLT); g_settings.padBind[kBindTrigger][1].store(kPadLB); }
    g_settings.padSwapSides.store(0);
    // gun 2's own tables start as copies of gun 1's (issue 14), until the file holds them
    for (int i = 0; i < kTc3Binds; ++i) for (int j = 0; j < 2; ++j) if (!keys2) g_settings.bind2[i][j].store(g_settings.bind[i][j].load());
    for (int i = 0; i < kTc3PadBinds; ++i) for (int j = 0; j < 2; ++j) {
        if (!pad2) g_settings.padBind2[i][j].store(g_settings.padBind[i][j].load());
        if (!wii2) g_settings.wiiBind2[i][j].store(g_settings.wiiBind[i][j].load());
    }
}
void save() {
    if (FILE* f = std::fopen(kSettingsFile, "w")) {
        for (const Field& field : g_fields) std::fprintf(f, "%s = %d\n", field.key, field.value->load());
        for (int i = 0; i < kTc3Binds; ++i) for (int j = 0; j < 2; ++j) std::fprintf(f, "bind_%s_%d = %d\n", kBindKeys[i], j + 1, g_settings.bind[i][j].load());
        for (int i = 0; i < kTc3PadBinds; ++i) for (int j = 0; j < 2; ++j) std::fprintf(f, "pad_bind_%s_%d = %d\n", kBindKeys[i], j + 1, g_settings.padBind[i][j].load());
        for (int i = 0; i < kTc3PadBinds; ++i) for (int j = 0; j < 2; ++j) std::fprintf(f, "wii_bind_%s_%d = %d\n", kBindKeys[i], j + 1, g_settings.wiiBind[i][j].load());
        for (int i = 0; i < kTc3PadBinds; ++i) for (int j = 0; j < 2; ++j) std::fprintf(f, "vr_bind_%s_%d = %d\n", kBindKeys[i], j + 1, g_settings.vrBind[i][j].load());
        for (int i = 0; i < 6; ++i) std::fprintf(f, "wii_cal_%d = %d\n", i, g_settings.wiiCal[i].load());
        for (int i = 0; i < 6; ++i) std::fprintf(f, "wii_cal_2_%d = %d\n", i, g_settings.wiiCal2[i].load());
        for (int i = 0; i < kTc3Binds; ++i) for (int j = 0; j < 2; ++j) std::fprintf(f, "bind2_%s_%d = %d\n", kBindKeys[i], j + 1, g_settings.bind2[i][j].load());
        for (int i = 0; i < kTc3PadBinds; ++i) for (int j = 0; j < 2; ++j) std::fprintf(f, "pad_bind2_%s_%d = %d\n", kBindKeys[i], j + 1, g_settings.padBind2[i][j].load());
        for (int i = 0; i < kTc3PadBinds; ++i) for (int j = 0; j < 2; ++j) std::fprintf(f, "wii_bind2_%s_%d = %d\n", kBindKeys[i], j + 1, g_settings.wiiBind2[i][j].load());
        std::fclose(f);
    }
}
void beep() {
    static const auto play = [] {
        HMODULE dll = LoadLibraryA("winmm.dll");
        return dll ? reinterpret_cast<BOOL(WINAPI*)(LPCSTR, HMODULE, DWORD)>(GetProcAddress(dll, "PlaySoundA")) : nullptr;
    }();
    static const std::string file = [] { const char* v = std::getenv("TC3_MENU_BEEP"); return assets() + "\\sounds\\" + (v && *v ? v : "select_001.wav"); }();
    if (play) play(file.c_str(), nullptr, 0x00020000 | 0x0001 | 0x0002);   // SND_FILENAME | SND_ASYNC | SND_NODEFAULT
}

// ---- drawing
constexpr Colour kInk{13, 14, 17}, kPaper{240, 237, 228}, kRed{230, 37, 42}, kSteel{127, 166, 184}, kDim{138, 143, 152}, kBlack{0, 0, 0};
// The accent (the spine, the chosen tab and segments, the line numbers): each game's own (user, 2026-11-20:
// mustard suits Time Crisis II, teal / aqua Time Crisis 3's Mediterranean setting), from tc3MenuAccentRgb() in that
// game's own file (src/game/tc*_menu_accent.cpp), so this file stays the same in both. TC3_MENU_ACCENT=RRGGBB (test).
const Colour kAccent = [] {
    uint32_t rgb = tc3MenuAccentRgb();
    if (const char* v = std::getenv("TC3_MENU_ACCENT")) rgb = static_cast<uint32_t>(std::strtoul(v, nullptr, 16)) & 0xFFFFFFu;
    return Colour{static_cast<uint8_t>(rgb >> 16), static_cast<uint8_t>(rgb >> 8), static_cast<uint8_t>(rgb)};
}();
struct Box { double x, y, w, h; };
bool inside(const Box& b, double px, double py) { return px >= b.x && px < b.x + b.w && py >= b.y && py < b.y + b.h; }
// The menu as laid out for one field. `plain` items cover the whole picture even when it is stretched.
struct Item { int kind; Box b; Colour c; double alpha; bool plain; int face; int anchor; double size; char str[96]; };   // kind 0 box, 1 text at b.x, centred on b.y
struct Sheet { std::vector<Item> items; bool plain = false; double px = 0, py = 0; };   // px, py: the pointer
std::mutex g_sheetMutex;
Sheet g_sheet;                                               // the latest, for the overlay; empty while the menu is closed
std::atomic<bool> g_sharp{false};                            // the overlay can draw it
void publish(Sheet&& s) { std::lock_guard<std::mutex> lock(g_sheetMutex); g_sheet = std::move(s); }
// Everything is drawn this much fainter (1: as it is). While a slider on the VR page is held the menu is drawn at
// about a tenth, so that the game and the gun show through, and only the held row at full strength.
double g_fade = 1.0;
void rect(Sheet& d, const Box& b, Colour c, double alpha = 1.0) { d.items.push_back(Item{0, b, c, alpha * g_fade, d.plain, 0, 0, 0.0, {}}); }
void text(Sheet& d, int face, const char* str, double x, double cy, double size, Colour c, int anchor = -1, double alpha = 1.0) {
    Item it{1, Box{x, cy, 0, 0}, c, alpha * g_fade, d.plain, face, anchor, size, {}};
    std::snprintf(it.str, sizeof(it.str), "%s", str);
    d.items.push_back(it);
}
void gsRect(Draw& d, const Box& b, Colour c, double alpha = 1.0) {
    d.strip();
    d.vertex(b.x, b.y, c, alpha); d.vertex(b.x + b.w, b.y, c, alpha); d.vertex(b.x, b.y + b.h, c, alpha); d.vertex(b.x + b.w, b.y + b.h, c, alpha);
}
void outline(Sheet& d, const Box& b, double t, Colour c, double alpha = 1.0) {
    rect(d, Box{b.x, b.y, b.w, t}, c, alpha); rect(d, Box{b.x, b.y + b.h - t, b.w, t}, c, alpha);
    rect(d, Box{b.x, b.y + t, t, b.h - 2 * t}, c, alpha); rect(d, Box{b.x + b.w - t, b.y + t, t, b.h - 2 * t}, c, alpha);
}
void brackets(Sheet& d, const Box& b, double n, double t, Colour c) {    // four corner brackets
    for (int i = 0; i < 4; ++i) {
        const double x = (i & 1) ? b.x + b.w - n : b.x, y = (i & 2) ? b.y + b.h - t : b.y;
        rect(d, Box{x, y, n, t}, c);
        rect(d, Box{(i & 1) ? b.x + b.w - t : b.x, (i & 2) ? b.y + b.h - n : b.y, t, n}, c);
    }
}
double textWidth(const Tc3MenuFace& f, const char* text, double scale) {
    double w = 0;
    for (const char* p = text; *p; ++p) if (*p >= 32 && *p < 127) w += f.glyphs[*p - 32].advance * scale;
    return w;
}
// Text with its capitals centred on the line cy; `size` is the line height in units; anchor -1 left, 0 centre, 1 right.
void gsText(Draw& d, int face, const char* str, double x, double cy, double size, Colour c, int anchor = -1, double alpha = 1.0) {
    const Tc3MenuFace& f = tc3MenuFace(face);
    if (!f.loaded) return;
    const double scale = size / f.pixels, width = textWidth(f, str, scale);
    double pen = anchor < 0 ? x : anchor == 0 ? x - width * 0.5 : x - width;
    const double top = cy - (f.capTop + f.capHeight * 0.5) * scale;
    d.reg(0x00, 6u | (1u << 6));                                 // PRIM: sprite, flat, alpha blending
    d.reg(0x01, Draw::rgba(c, alpha));
    for (const char* p = str; *p; ++p) {
        if (*p < 32 || *p >= 127) continue;
        const Tc3MenuGlyph& g = f.glyphs[*p - 32];
        for (uint32_t i = 0; i < g.runCount; ++i) {
            const Tc3MenuRun& r = f.runs[g.firstRun + i];
            d.reg(0x05, d.xyz(pen + r.x0 * scale, top + r.y * scale));
            d.reg(0x05, d.xyz(pen + r.x1 * scale, top + (r.y + 1.0) * scale));
        }
        pen += g.advance * scale;
    }
}

// ---- the menu
// A row's segments are drawn left to right in the order of `order` (indices into the setting's values).
// With `enable` (an on / off setting of its own) the row's first segment is OFF and the others are the values
// (the user, 2026-11-27: GLOW and TRAIL each one row, "an off option next to the intensity levels"; the two settings
// stay as they were in the file, so a saved OFF or level carries over). With `swatches` the segments are the
// crosshair colours, drawn as colours.
struct Row { const char* name; std::atomic<int>* value; int count; const char* const* names; const int* order;
             std::atomic<int>* enable = nullptr; bool swatches = false; };
// The segment (0..count-1, left to right) a row shows as chosen, and choosing one.
int rowChosen(const Row& r) {
    if (r.swatches) return r.value->load();
    if (r.enable) return r.enable->load() ? r.value->load() + 1 : 0;
    const int value = r.value->load();
    for (int j = 0; j < r.count; ++j) if (r.order[j] == value) return j;
    return -1;
}
void rowChoose(const Row& r, int j) {
    if (r.swatches) r.value->store(j);
    else if (r.enable) { r.enable->store(j ? 1 : 0); if (j) r.value->store(j - 1); }
    else r.value->store(r.order[j]);
}
const char* rowName(const Row& r, int j) { return r.enable ? r.names[j] : r.names[r.order[j]]; }
const char* const kOnOff[] = {"OFF", "ON"};
const char* const kSizes[] = {"75", "100", "125", "150"};
const char* const kLengths[] = {"SHORT", "MEDIUM", "LONG"};
const char* const kLevels[] = {"LOW", "MEDIUM", "HIGH"};
const int kOnFirst[] = {1, 0}, kAscending[] = {0, 1, 2, 3};
const char* const kTrailChoices[] = {"OFF", "SHORT", "MEDIUM", "LONG"};
// The crosshair's look (Tc3Settings::style; the user, 2026-11-30): this row stands where GLOW (off, low, medium, high) stood.
const char* const kStyles[] = {"PLAIN", "EDGE", "GLOW", "SHADE", "WHITE", "BOLD"};
const int kStyleOrder[] = {0, 1, 2, 3, 4, 5};
Row g_aiming[] = {{"CROSSHAIR", &g_settings.crosshair, 2, kOnOff, kOnFirst}, {"SIZE", &g_settings.size, 4, kSizes, kAscending},
                  {"STYLE", &g_settings.style, 6, kStyles, kStyleOrder},
                  {"TRAIL", &g_settings.trailLength, 4, kTrailChoices, kAscending, &g_settings.trail},
                  {"GUN 1 COLOUR", &g_settings.colour[0], kTc3CrosshairColours, nullptr, nullptr, nullptr, true},
                  {"GUN 2 COLOUR", &g_settings.colour[1], kTc3CrosshairColours, nullptr, nullptr, nullptr, true}};
constexpr double kX = 75.6, kY = 28.45, kW = 488.9, kH = 391.1, kSegments = 195.6;
// The Display page.
//   Window mode: windowed, or borderless over the whole screen. (The renderer presents through a plain Vulkan swap
//   chain, which has no exclusive full-screen mode of its own, so a third "full screen" entry would be the same thing.)
//   Resolution: the renderer's whole-number scale of the 640x448 picture: original 1x (448 lines), desktop = enough
//   to cover the window's height, 720p 2x (896), 1080p 3x (1344), 1440p 4x (1792), 4K 5x (2240). A change restarts
//   the renderer (tc3_gs_pcsx2.cpp); the game carries on.
//   V-Sync (user, 2026-11-15): on, the renderer hands whole frames to the display (Vulkan's mailbox mode: the
//   newest whole frame at each refresh, and it never waits for the display); off, frames go out the moment they
//   are ready, for the least delay, and can tear in the borderless mode. A change restarts the renderer too.
const char* const kModes[] = {"WINDOWED", "BORDERLESS"};
// (FILL, not 16:9: it stretches the 4:3 picture to the window's own shape, any screen, 21:9 too; GitHub issue 15,
// 2026-12-06. Windowed, choosing it makes the window 16:9 to start with.)
const char* const kAspects[] = {"4:3", "FILL"};
const char* const kAspectsVr[] = {"4:3", "16:9"};   // in a headset PICTURE is the screen's shape (the user, 2026-12-06)
const char* const kResolutions[] = {"ORIG", "DESK", "720", "1080", "1440", "4K"};
const int kSix[] = {0, 1, 2, 3, 4, 5};
Row g_display[] = {{"WINDOW MODE", &g_settings.windowMode, 2, kModes, kAscending}, {"RESOLUTION", &g_settings.resolution, 6, kResolutions, kSix},
                   {"PICTURE", &g_settings.aspect, 2, kAspects, kAscending}, {"V-SYNC", &g_settings.vsync, 2, kOnOff, kOnFirst},
                   {"SHOT FLASH", &g_settings.shotFlash, 2, kOnOff, kOnFirst},
                   // [cz] 2026-11-21: Crisis Zone's haze on held automatic fire (the user: "Shot Haze"); the row is
                   // shown only where the game's own file says so (tc3MenuShotHaze), so this file stays the same in all
                   {"SHOT HAZE", &g_settings.shotHaze, 2, kOnOff, kOnFirst}};   // three games
// The Gamepad page: how the controller's stick aims, and how fast (tc3_guncon.cpp). Both ways share the speed.
const char* const kAimModes[] = {"SNAP", "FREE"};
const char* const kSpeeds[] = {"1", "2", "3", "4", "5"};
const char* const kHolds[] = {"FLAT", "RIGHT HAND", "LEFT HAND"};
Row g_gamepad[] = {{"STICK AIM", &g_settings.padAim, 2, kAimModes, kAscending}, {"CURSOR SPEED", &g_settings.padSpeed, 5, kSpeeds, kSix},
                   {"GYRO AIM", &g_settings.padGyro, 2, kOnOff, kOnFirst}, {"GYRO SPEED", &g_settings.padGyroSpeed, 5, kSpeeds, kSix},
                   // GitHub issue 5: the controller held upright in one hand, an end pointing up (tc3_pad.cpp turns the axes)
                   {"GYRO HOLD", &g_settings.padGyroHold, 3, kHolds, kAscending}};
struct Page { const char* name; Row* rows; int count; };
// Five pages. (They were four from 2026-11-27, when the user folded AIMING, CONTROLS, GAMEPAD, REMOTE and PLAYERS
// together: "all basically do something controller related"; no pages inside pages. On 2026-12-03 the button tables,
// then two views inside CONTROLS chosen by BUTTONS / SETUP boxes, got a tab of their own: the user did not "love
// the dual tab setup", and chose the names and the order.) CROSSHAIR is what AIMING was. PLAYERS: who plays with what
// (see playerArrow below). CONTROLS and REBIND both begin with a device line, one box between two arrows as on
// PLAYERS, and the device chosen on one is the device on the other:
//   CONTROLS: that device's settings. How the controller's stick and gyroscope aim; the remote's state, how to
//     connect one (the two ways, spelled out: user, 2026-11-15) and its aim calibration; the mouse and keyboard have
//     none.
//   REBIND (GitHub issue 1): the gun's actions with two slots each. The mouse and keyboard: shoot a slot, then press
//     the key or mouse button for it; Delete or Backspace empties it and F1 cancels; a key given to one slot is taken
//     away from any other that had it. The controller (listed while one is connected) and the Wii Remote: the same
//     with the Quick Menu as a tenth line; shoot the waiting slot again to empty it; F1 cancels.
// A device a player holds shows that player's square in the box. Both pages open on the device in use.
// Where the game has no second player, only a second gun for the one player (tc3MenuTwoGuns: Crisis Zone), the
// PLAYERS page is GUNS and speaks of GUN 1 and GUN 2 (the user, 2026-11-27).
const bool kTwoGuns = tc3MenuTwoGuns();
// The tabs' order (the user, 2026-12-03): DISPLAY, GUNS, CONTROLS, REBIND, CROSSHAIR (2026-11-30: DISPLAY, CONTROLS,
// GUNS, CROSSHAIR; before that CROSSHAIR, DISPLAY, GUNS, CONTROLS).
Page g_pages[] = {{"DISPLAY", g_display, tc3MenuShotHaze() ? 6 : 5}, {kTwoGuns ? "GUNS" : "PLAYERS", nullptr, 0}, {"CONTROLS", nullptr, 0}, {"REBIND", nullptr, 0},
                  {"CROSSHAIR", g_aiming, 6}, {"VR", nullptr, 0}};
// In a headset (tc3VrActive) the tabs are DISPLAY, VR, REBIND, CROSSHAIR (the user, 2026-12-05): no PLAYERS or
// CONTROLS, since only the VR controllers play there; GUNS is two rows of the VR page. Elsewhere there is no VR tab.
constexpr int kPageCount = 6, kPlayersPage = 1, kControlsPage = 2, kRebindPage = 3, kVrPage = 5;
int tabList(bool vr, int out[kPageCount]) {
    if (vr) { out[0] = 0; out[1] = kVrPage; out[2] = kRebindPage; out[3] = 4; return 4; }
    for (int i = 0; i < 5; ++i) out[i] = i;
    return 5;
}
// The VR page: eight lines at the CONTROLS page's pitch. Three are sliders (dragged: shoot the knob or the track and
// hold; the value in plain units at the right), five are choices. While a slider is held its row stays where it was
// in the room (tc3VrHold) and the rest of the menu is drawn faint.
int g_slider = -1;                                              // the VR page's line whose slider is held, or -1
double g_viewShift = 0.0;                                       // REBIND in VR has no device line: its lines sit one up
constexpr double kTabPitch = 86.8, kTabWidth = 84.0;        // five tabs across the sheet, the most that fit at this size
int g_device = 0;                                           // the CONTROLS and REBIND pages' device: 0 the mouse and keyboard, 1 the controller, 2 the Wii Remote
int g_page = 0;
const char* const kBindNames[kTc3PadBinds] = {"TRIGGER", "ACTION / RELOAD", "START", "SELECT", "D-PAD UP", "D-PAD DOWN", "D-PAD LEFT", "D-PAD RIGHT", "QUICK MENU"};
int g_captureRow = -1, g_captureSlot = 0;                    // the slot waiting for a key, or -1
int g_captureDevice = 0;                                     // whose slot it is (as g_device)
// REBIND's sub-tab (2026-12-06, GitHub issue 14, the user's design): whose buttons the tab shows and sets, 0 gun 1,
// 1 gun 2; and the gun of the slot that waits
int g_rebindGun = 0, g_captureGun = 0;
// REBIND outside a headset: the sub-tabs, then a frame round DEVICE and the bindings; DEVICE sits this much lower
double g_deviceShift = 0.0;
bool g_captureArmed = false;                                 // every key has been let go since the slot was shot
// The CONTROLS page's lines: line 0 the device, the device's own from line 1.
double lineTop(int line) { return kY + 137.0 + line * 22.6; }
Box lineBand(int line) { return Box{kX + 31.1, lineTop(line) - 0.6, kW - 42.7, 21.6}; }
Box lineSegment(int line, int j, int count) { const double w = kSegments / count; return Box{kX + kW - 17.8 - kSegments + j * w, lineTop(line) + 1.6, w - 2.7, 17.4}; }
constexpr double kDeviceArrow = 20.0;
Box deviceArrow(int side) { return Box{kX + kW - 17.8 - (side ? kDeviceArrow + 2.7 : kSegments), lineTop(0) + g_deviceShift + 1.6, kDeviceArrow, 17.4}; }
Box deviceValue() { return Box{kX + kW - 17.8 - kSegments + kDeviceArrow + 2.7, lineTop(0) + g_deviceShift + 1.6, kSegments - 2.0 * (kDeviceArrow + 2.7) - 2.7, 17.4}; }
// REBIND's sub-tabs, GUN 1 and GUN 2, under the main tabs; the frame they open into
constexpr double kSubTop = kY + 131.6, kSubH = 16.8, kSubW = 84.0, kFrameBottom = kY + 343.6;
Box subTab(int gun) { return Box{kX + 37.3 + gun * (kSubW + 3.6), kSubTop, kSubW, kSubH}; }
// Under the device line: a line with the device's state, then on REBIND the slots, an action a line, closer together
// than the page's other lines so that ten fit.
constexpr double kViewLine = 20.3, kBindPitch = 18.3;
double viewTop() { return lineTop(1) + g_viewShift; }
double setupTop(int i) { return viewTop() + kViewLine + i * 22.6; }      // CONTROLS: the device's settings
Box setupBand(int i) { return Box{kX + 31.1, setupTop(i) - 0.6, kW - 42.7, 21.6}; }
Box setupSegment(int i, int j, int count) { const double w = kSegments / count; return Box{kX + kW - 17.8 - kSegments + j * w, setupTop(i) + 1.6, w - 2.7, 17.4}; }
double bindTop(int i) { return viewTop() + kViewLine + i * kBindPitch; }
Box bindBand(int i) { return Box{kX + 31.1, bindTop(i) - 0.5, kW - 42.7, kBindPitch - 0.6}; }
Box bindSlot(int i, int j) { return Box{kX + kW - 17.8 - kSegments + j * (kSegments / 2), bindTop(i) + 1.2, kSegments / 2 - 2.7, 14.9}; }
// The VR page's slider track, and its lines that are choices (each with the values its boxes stand for, left to right).
constexpr Box kVrTrack{kX + kW - 17.8 - kSegments, 0, kSegments * 0.74, 0};
struct VrChoice { int line; std::atomic<int>* value; int count; const char* names[3]; int order[3]; };
const VrChoice kVrChoices[] = {{2, &g_settings.vrCurve, 3, {"FLAT", "SLIGHT", "STRONG"}, {0, 1, 2}},
                               {4, &g_settings.vrAutoCover, 2, {"ON", "OFF", ""}, {1, 0, 0}},
                               {5, &g_settings.vrDoubleGun, 2, {"ON", "OFF", ""}, {1, 0, 0}},
                               {6, &g_settings.vrGunHand, 2, {"LEFT", "RIGHT", ""}, {0, 1, 0}}};
// The VR page's lines (the sliders are lines 0, 1 and 3), and what pointing at each says under them (the user,
// 2026-12-05: "the Auto Cover menu option is a little vague").
// RECENTER VIEW (the user, 2026-12-06), the last line: one box that moves the screen to straight ahead (tc3VrRecenter).
constexpr int kVrLines = 8, kVrRecenterLine = 7;
const char* const kVrNames[kVrLines] = {"SCREEN SIZE", "DISTANCE", "CURVE", "GUN ANGLE", "AUTO COVER", "DOUBLE GUN", "GUN HAND", "RECENTER VIEW"};
const char* const kVrHelp[kVrLines] = {"HOW WIDE THE SCREEN IS. HOLD THE TRIGGER ON THE SLIDER AND DRAG",
                                       "HOW FAR AWAY THE SCREEN IS. HOLD THE TRIGGER ON THE SLIDER AND DRAG",
                                       "BENDS THE SCREEN ROUND YOU",
                                       "TIPS THE GUN IN YOUR HAND, UNTIL ITS BARREL POINTS AT THE CROSSHAIR",
                                       "AIM AT THE SCREEN TO STEP OUT. AIM AWAY TO TAKE COVER AND RELOAD",
                                       "YOUR OTHER HAND HOLDS A SECOND GUN, IN THE MODES THAT HAVE TWO",
                                       "THE HAND THAT HOLDS THE GUN",
                                       "PUTS THE SCREEN STRAIGHT AHEAD OF YOU. OR HOLD THE THUMBSTICK IN FOR A SECOND"};
bool vrSlider(int line) { return line == 0 || line == 1 || line == 3; }
// A slot's table for a device (1 the controller, 2 the Wii Remote, 3 the VR controller), and a button's name.
std::atomic<int>(*bindTable(int device, int gun))[2] { return device == 1 ? tc3PadOf(g_settings, gun) : device == 3 ? g_settings.vrBind : tc3WiiOf(g_settings, gun); }
const char* buttonName(int device, int button) {
    if (button == 0) return "-";
    if (button == kTc3PadChord) return "BACK + START";
    static const struct { int bit; const char* name; } kPadNames[] = {
        {kPadRT, "RT"}, {kPadRB, "RB"}, {kPadLT, "LT"}, {kPadLB, "LB"}, {kPadA, "A"}, {kPadB, "B"}, {kPadX, "X"}, {kPadY, "Y"},
        {kPadStart, "START"}, {kPadBack, "BACK"}, {kPadL3, "LEFT STICK"}, {kPadR3, "RIGHT STICK"},
        {kPadUp, "D-PAD UP"}, {kPadDown, "D-PAD DOWN"}, {kPadLeft, "D-PAD LEFT"}, {kPadRight, "D-PAD RIGHT"}};
    static const struct { int bit; const char* name; } kWiiNames[] = {
        {kWiiB, "B"}, {kWiiA, "A"}, {kWiiOne, "1"}, {kWiiTwo, "2"}, {kWiiPlus, "PLUS"}, {kWiiMinus, "MINUS"}, {kWiiHome, "HOME"},
        {kWiiUp, "D-PAD UP"}, {kWiiDown, "D-PAD DOWN"}, {kWiiLeft, "D-PAD LEFT"}, {kWiiRight, "D-PAD RIGHT"}};
    static const struct { int bit; const char* name; } kVrNames[] = {
        {kTc3VrTrigger, "TRIGGER"}, {kTc3VrGrip, "GRIP"}, {kTc3VrLow, "A / X"}, {kTc3VrHigh, "B / Y"}, {kTc3VrClick, "STICK CLICK"},
        {kTc3VrUp, "STICK UP"}, {kTc3VrDown, "STICK DOWN"}, {kTc3VrLeft, "STICK LEFT"}, {kTc3VrRight, "STICK RIGHT"}, {kTc3VrMenuButton, "MENU BUTTON"}};
    if (device == 1) { for (const auto& n : kPadNames) if (n.bit == button) return n.name; }
    else if (device == 3) { for (const auto& n : kVrNames) if (n.bit == button) return n.name; }
    else for (const auto& n : kWiiNames) if (n.bit == button) return n.name;
    return "?";
}
// The buttons a device holds down now, whoever plays with it (for a slot that waits). TC3_MENU_PRESS=<s>:<hex>;...
// (test): that device's buttons are these from s seconds after a slot first waited, for half a second.
int deviceButtons(int device) {
    struct Press { double s; int buttons; };
    static const std::vector<Press> script = [] {
        std::vector<Press> list;
        if (const char* e = std::getenv("TC3_MENU_PRESS"))
            for (const char* p = e; *p;) {
                Press one{}; unsigned buttons = 0; int used = 0;
                if (std::sscanf(p, "%lf:%x%n", &one.s, &buttons, &used) != 2) break;
                one.buttons = static_cast<int>(buttons);
                list.push_back(one); p += used;
                if (*p == ';' || *p == '|' || *p == ',') ++p;
            }
        return list;
    }();
    if (!script.empty()) {
        static const auto first = std::chrono::steady_clock::now();
        const double now = std::chrono::duration<double>(std::chrono::steady_clock::now() - first).count();
        for (const Press& p : script) if (now >= p.s && now < p.s + 0.5) return p.buttons;
        return 0;
    }
    if (device == 1) { Tc3Pad pad{}; return tc3PadRead(pad) ? pad.buttons : 0; }
    if (device == 3) { Tc3VrGun gun; return tc3VrGun(gun) ? static_cast<int>(gun.buttons) : 0; }
    int buttons = 0;                                             // the remotes: either one sets the table they share
    for (int i = 0; i < kTc3Remotes; ++i) { Tc3Wiimote remote{}; if (tc3WiimoteRead(remote, i)) buttons |= remote.buttons; }
    return buttons;
}
const char* keyName(int vk) {
    static char buffer[16];
    switch (vk) {
    case 0: return "-";
    case VK_LBUTTON: return "LEFT MOUSE"; case VK_RBUTTON: return "RIGHT MOUSE"; case VK_MBUTTON: return "MIDDLE MOUSE";
    case VK_XBUTTON1: return "MOUSE 4"; case VK_XBUTTON2: return "MOUSE 5";
    case VK_SPACE: return "SPACE"; case VK_RETURN: return "ENTER"; case VK_ESCAPE: return "ESC"; case VK_TAB: return "TAB";
    case VK_SHIFT: return "SHIFT"; case VK_CONTROL: return "CTRL"; case VK_MENU: return "ALT"; case VK_CAPITAL: return "CAPS LOCK";
    case VK_UP: return "UP"; case VK_DOWN: return "DOWN"; case VK_LEFT: return "LEFT"; case VK_RIGHT: return "RIGHT";
    case VK_INSERT: return "INSERT"; case VK_HOME: return "HOME"; case VK_END: return "END"; case VK_PRIOR: return "PAGE UP"; case VK_NEXT: return "PAGE DOWN";
    default: break;
    }
    if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) { buffer[0] = static_cast<char>(vk); buffer[1] = 0; return buffer; }
    if (vk >= VK_F1 && vk <= VK_F12) { std::snprintf(buffer, sizeof(buffer), "F%d", vk - VK_F1 + 1); return buffer; }
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) { std::snprintf(buffer, sizeof(buffer), "NUM %d", vk - VK_NUMPAD0); return buffer; }
    std::snprintf(buffer, sizeof(buffer), "KEY %d", vk);
    return buffer;
}
// While a slot waits: the first key or button pressed after everything was let go. Returns true when done.
bool captureKey() {
    int pressed = 0;
    for (int vk = 1; vk < 255 && !pressed; ++vk) {
        if (vk == VK_F1 || (vk >= 0xA0 && vk <= 0xA5)) continue;      // F1 is the menu's own; left/right Shift, Ctrl, Alt are reported as the plain keys too
        if (GetAsyncKeyState(vk) & 0x8000) pressed = vk;
    }
    if (!g_captureArmed) { g_captureArmed = pressed == 0; return false; }
    if (!pressed) return false;
    const int value = (pressed == VK_DELETE || pressed == VK_BACK) ? 0 : pressed;
    std::atomic<int>(*table)[2] = tc3KeysOf(g_settings, g_captureGun);
    if (value) for (int i = 0; i < kTc3Binds; ++i) for (int j = 0; j < 2; ++j) if (table[i][j].load() == value) table[i][j].store(0);
    table[g_captureRow][g_captureSlot].store(value);
    g_captureRow = -1;
    return true;
}
// The same for a controller's or a Wii Remote's slot: the first of its buttons pressed after all were let go (the
// lowest, when two go down in the same field). `empty`: the waiting slot was shot again, which empties it.
bool captureButton(bool empty) {
    std::atomic<int>(*table)[2] = bindTable(g_captureDevice, g_captureGun);
    if (empty) { table[g_captureRow][g_captureSlot].store(0); g_captureRow = -1; return true; }
    const int held = deviceButtons(g_captureDevice);
    if (!g_captureArmed) { g_captureArmed = held == 0; return false; }
    if (!held) return false;
    const int value = held & -held;
    for (int i = 0; i < kTc3PadBinds; ++i) for (int j = 0; j < 2; ++j) if (table[i][j].load() == value) table[i][j].store(0);
    table[g_captureRow][g_captureSlot].store(value);
    g_captureRow = -1;
    return true;
}

// The game's window: the one in front when this is called, if it is ours. Remembered once found.
HWND gameWindow() {
    static HWND window = nullptr;
    if (!window) {
        const HWND front = GetForegroundWindow();
        DWORD pid = 0;
        if (front && GetWindowThreadProcessId(front, &pid) && pid == GetCurrentProcessId()) window = front;
    }
    return window;
}
void applyWindowMode() {
    const HWND window = gameWindow();
    if (!window) return;
    static RECT windowed{};                                      // where the window was before it went borderless
    static bool haveWindowed = false;
    const bool borderlessNow = (GetWindowLongPtrA(window, GWL_STYLE) & WS_POPUP) != 0;
    const bool want = g_settings.windowMode.load() == 1;
    if (want == borderlessNow) return;
    if (want) {
        haveWindowed = GetWindowRect(window, &windowed) != 0;
        MONITORINFO mi{}; mi.cbSize = sizeof(mi);
        GetMonitorInfoA(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &mi);
        SetWindowLongPtrA(window, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        SetWindowPos(window, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
    } else {
        SetWindowLongPtrA(window, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
        RECT r = windowed;
        if (!haveWindowed) { r = RECT{0, 0, 1440, 1080}; AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE); OffsetRect(&r, 80 - r.left, 60 - r.top); }
        SetWindowPos(window, HWND_NOTOPMOST, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
    }
}
// PICTURE 16:9: the renderer stretches the picture to fill the window (tc3_gs_pcsx2.cpp restarts it with that
// setting) and, when windowed, the window takes that shape at its present height; 4:3 puts both back.
void applyAspect() {
    const bool wide = g_settings.aspect.load() == 1;
    tc3GsPcsx2SetStretch(wide);
    const HWND window = gameWindow();
    if (!window || (GetWindowLongPtrA(window, GWL_STYLE) & WS_POPUP) != 0) return;
    RECT client{}, outer{};
    if (!GetClientRect(window, &client) || !GetWindowRect(window, &outer) || client.bottom <= 0) return;
    const int wantW = wide ? client.bottom * 16 / 9 : client.bottom * 4 / 3;
    if (std::abs(wantW - client.right) < 3) return;
    SetWindowPos(window, nullptr, 0, 0, (outer.right - outer.left) + (wantW - client.right), outer.bottom - outer.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOOWNERZORDER);
}
void applyResolution() {
    const HWND window = gameWindow();
    RECT client{};
    if (window) GetClientRect(window, &client);
    if (const int scale = tc3ResolutionScale(g_settings.resolution.load(), client.bottom)) tc3GsPcsx2SetScale(scale);
}
constexpr Box kClose{kX + 37.3, kY + kH - 42.7, 111.1, 25.8}, kQuit{kX + 155.6, kY + kH - 42.7, 111.1, 25.8};
double rowTop(int i) { return kY + 140.0 + i * 33.6; }
Box rowBand(int i) { return Box{kX + 31.1, rowTop(i) - 0.9, kW - 42.7, 31.4}; }
Box segment(int i, int j, int count) {
    const double w = kSegments / count;
    return Box{kX + kW - 17.8 - kSegments + j * w, rowTop(i) + 3.6, w - 2.7, 22.0};
}
std::chrono::steady_clock::time_point g_quitArmed{};
// On the REMOTE page: the boxes that connect a Wii Remote over Bluetooth, start the aim calibration and undo it.
double remoteTop() { return viewTop() + kViewLine - 16.0; }   // its first line (the state) is on the view line now
Box pairBox() { return Box{kX + 37.3, remoteTop() + 104.0, 150.0, 23.0}; }
Box calibrateBox() { return Box{kX + 195.3, remoteTop() + 104.0, 150.0, 23.0}; }
Box resetBox() { return Box{kX + 353.3, remoteTop() + 104.0, 117.8, 23.0}; }
// The PLAYERS page (the user's mock-up, 2026-11-27): a line a player, its device in one box between two arrows that
// step through the devices that are connected and the other player does not have (player 1 also "LAST USED" while
// alone, player 2 "NONE" = not playing, which is how they leave); SWAP INPUTS exchanges the two; nothing changes
// until APPLY is shot. A second device still joins at once by pressing its Start (tc3_guncon.cpp).
// A choice: -1 player 1's "last used" / player 2's "none", 0 the mouse and keyboard, 1 the controller, 2 the Wii Remote,
// 3 and 4 MOUSE 1 and MOUSE 2: the first and second mouse each by itself (2026-12-03, GitHub issue 7: two light guns
// that are both mice), offered once two mice have been heard from and only for two players. A mouse by itself and
// "the mouse and keyboard" (whichever mouse moves the one Windows pointer) do not go together: choosing MOUSE 1 or
// MOUSE 2 for one player gives the other the other mouse if they had the mouse and keyboard.
// The crosshairs' colours, as set on the CROSSHAIR page.
Colour gunColour(int gun) { const Tc3Rgb c = tc3CrosshairRgb(g_settings.colour[gun & 1].load()); return Colour{c.r, c.g, c.b}; }
constexpr double kPicker = 212.0, kArrow = 24.0;
int g_seatWant[2] = {-1, -1};
bool g_seatEdited = false;                                   // the page shows choices not applied yet
Box playerArrow(int player, int side) { return Box{kX + kW - 17.8 - (side ? kArrow : kPicker), rowTop(player) + 3.6, kArrow, 22.0}; }
Box playerValue(int player) { return Box{kX + kW - 17.8 - kPicker + kArrow + 2.7, rowTop(player) + 3.6, kPicker - 2.0 * (kArrow + 2.7), 22.0}; }
Box swapBox() { return Box{kX + kW - 17.8 - kPicker, rowTop(2) + 5.0, 122.0, 22.0}; }
Box applyBox() { return Box{kX + kW - 17.8 - kPicker + 124.7, rowTop(2) + 5.0, kPicker - 124.7, 22.0}; }
// The devices a seat can have: 0 mouse and keyboard, 1 controller, 2 Wii Remote (remote 1), 5 Wii Remote 2
// (2026-12-05, GitHub issue 12), and from kTc3MouseFirst each mouse-like device by itself, by its own name
// (2026-12-06, GitHub issue 7: before, MOUSE 1 and MOUSE 2, the first two heard from).
constexpr int kSeatDevices = kTc3SeatDevices;
bool isMouse(int device) { return device >= kTc3MouseFirst && device < kTc3SeatDevices; }
Tc3MouseName g_mice[kTc3Mice]; int g_miceCount = 0;           // as the gun code has them, taken each time the menu is drawn
const char* seatName(int player, int choice) {
    static const char* const kNames[6] = {"MOUSE AND KEYBOARD", "CONTROLLER", "WII REMOTE", "", "", "WII REMOTE 2"};
    if (choice < 0) return player ? "NONE" : "LAST USED";
    if (isMouse(choice)) return choice - kTc3MouseFirst < g_miceCount ? g_mice[choice - kTc3MouseFirst].name : "MOUSE";
    return choice < 6 ? kNames[choice] : "?";
}
// Makes a pair of choices possible: a device that went away is dropped, with a second player the first has a device
// of their own, and a mouse by itself is not beside "the mouse and keyboard" (that player gets the other mouse).
void settle(int& one, int& two, const bool have[kSeatDevices]) {
    // a mouse by itself and the mouse and keyboard cannot sit together: Windows's one pointer is every mouse's
    const auto clash = [](int a, int b) { return (isMouse(a) && b == 0) || (isMouse(b) && a == 0); };
    if (two >= 0 && !have[two]) two = -1;
    if (two < 0) { if (one >= 0 && !have[one]) one = -1; return; }   // (a mouse by itself may play alone: a gun)
    if (one < 0 || !have[one] || one == two || clash(one, two)) {
        one = -1;
        for (int d = kTc3MouseFirst; d < kSeatDevices && one < 0 && isMouse(two); ++d) if (have[d] && d != two) one = d;   // beside a mouse: another mouse
        for (const int d : {0, 1, 2, 5}) if (one < 0 && have[d] && d != two && !clash(d, two)) one = d;
        if (one < 0) two = -1;                               // nothing left for the first player: nobody joins
    }
}
void seatSettle(const bool have[kSeatDevices]) { settle(g_seatWant[0], g_seatWant[1], have); }
// The choices a player's arrows step through, given what is connected and what the other has chosen: those that
// stay as chosen once the pair is made possible.
int seatChoices(int player, const bool have[kSeatDevices], int out[kSeatDevices + 1]) {
    int n = 0;
    for (int d = -1; d < kSeatDevices; ++d) {
        int pair[2] = {g_seatWant[0], g_seatWant[1]};
        pair[player] = d;
        settle(pair[0], pair[1], have);
        if (pair[player] == d) out[n++] = d;
    }
    return n;
}

// The Wii Remote's aim calibration (user, 2026-11-15: so that the crosshair can be switched off and the remote
// aimed at the screen like the real gun). Four targets come up one at a time, 12% in from the picture's corners;
// the player aims at each by eye (the crosshair is hidden) and presses B, and the remote's raw pointer (p, q) is
// noted. The picture position is then fitted as u = c0 + c1 p + c2 q, v = c3 + c4 p + c5 q by least squares over
// the four shots, which takes in where the sensor bar sits, how far away the player is and any tilt, for the
// spot they stood on. Kept in the settings (wii_cal_*). A fit that makes no sense (the shots not spread out, a
// scale beyond anything real) is thrown away.
constexpr double kTargets[4][2] = {{0.12, 0.12}, {0.88, 0.12}, {0.88, 0.88}, {0.12, 0.88}};
// With two remotes each is calibrated by itself (2026-12-05, GitHub issue 12): the remote that shoots the first
// target is the one calibrated, and only it shoots the other three.
int g_cal = -1;                                              // the target being shot, or -1
int g_calRemote = -1;                                        // the remote being calibrated (0 remote 1, 1 remote 2), -1 before the first shot
bool g_calB[kTc3Remotes] = {true, true};                     // each remote's B as it was a field ago
int g_calNote = 0;                                           // 1 the remote cannot see the bar, 2 the fit failed, 3 done
double g_calP[4], g_calQ[4];
bool solve3(const double m[3][3], const double y[3], double out[3]) {
    const auto det = [](const double a[3][3]) {
        return a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) + a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
    };
    const double d = det(m);
    if (std::fabs(d) < 1e-12) return false;
    for (int k = 0; k < 3; ++k) {                                // Cramer's rule
        double t[3][3];
        for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) t[i][j] = j == k ? y[i] : m[i][j];
        out[k] = det(t) / d;
    }
    return true;
}
bool fitCalibration(const double* ps, const double* qs, double c[6]) {
    double m[3][3] = {}, yu[3] = {}, yv[3] = {};
    for (int i = 0; i < 4; ++i) {
        const double row[3] = {1.0, ps[i], qs[i]};
        for (int a = 0; a < 3; ++a) { for (int b = 0; b < 3; ++b) m[a][b] += row[a] * row[b]; yu[a] += row[a] * kTargets[i][0]; yv[a] += row[a] * kTargets[i][1]; }
    }
    if (!solve3(m, yu, c) || !solve3(m, yv, c + 3)) return false;
    const double su = std::hypot(c[1], c[2]), sv = std::hypot(c[4], c[5]);
    return su > 0.3 && su < 30.0 && sv > 0.3 && sv < 30.0;
}
bool applyCalibration() {
    double c[6];
    if (!fitCalibration(g_calP, g_calQ, c)) return false;
    const bool second = g_calRemote == 1;
    for (int i = 0; i < 6; ++i) (second ? g_settings.wiiCal2 : g_settings.wiiCal)[i].store(static_cast<int>(std::lround(c[i] * 1e6)));
    (second ? g_settings.wiiCalOn2 : g_settings.wiiCalOn) = 1;
    std::fprintf(stderr, "[menu] Wii Remote %d calibrated: u = %.3f %+.3f p %+.3f q, v = %.3f %+.3f p %+.3f q\n", second ? 2 : 1, c[0], c[1], c[2], c[3], c[4], c[5]); std::fflush(stderr);
    return true;
}
// A finished sheet goes to the overlay, or is drawn by the GS when the overlay cannot.
bool hand(Sheet& d, bool sharp, uint64_t dispfb, uint64_t display, std::vector<uint8_t>& out) {
    if (sharp) { publish(std::move(d)); return false; }
    Draw g(out);
    g.begin(dispfb, display);
    const double narrowed = g.squash;
    for (const Item& it : d.items) {
        g.squash = it.plain ? 1.0 : narrowed;
        if (it.kind == 0) gsRect(g, it.b, it.c, it.alpha); else gsText(g, it.face, it.str, it.b.x, it.b.y, it.size, it.c, it.anchor, it.alpha);
    }
    g.finish();
    return true;
}
// The notice while the gun's calibration screens are answered (see tc3QuickMenuPacket).
Sheet calibrationNotice() {
    Sheet d;
    d.plain = true;
    rect(d, Box{0, 0, 640, 448}, kBlack, 0.82);
    for (int i = 0; i < 16; ++i) rect(d, Box{i * 40.0, 0, 0.5, 448}, kSteel, 0.12);
    for (int i = 0; i < 12; ++i) rect(d, Box{0, i * 40.0, 640, 0.5}, kSteel, 0.12);
    d.plain = false;
    const Box p{150.0, 168.0, 340.0, 112.0};
    rect(d, p, kInk, 0.90);
    rect(d, Box{p.x, p.y, 8.0, p.h}, kAccent);
    rect(d, Box{p.x + 8.0, p.y, p.w - 8.0, 1.3}, kPaper, 0.9);
    text(d, 2, "GUNCON 2", p.x + 22.0, p.y + 16.0, 10.4, kSteel);
    text(d, 2, "SYS-00 / CALIBRATION", p.x + p.w - 12.0, p.y + 16.0, 10.4, kSteel, 1);
    text(d, 0, "automatic calibration", p.x + 20.5, p.y + 52.0, 36.0, kPaper);
    const double rule = p.w - 34.0, run = 60.0;
    rect(d, Box{p.x + 22.0, p.y + 74.0, rule, 0.9}, kPaper, 0.55);
    const double t = std::fmod(std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(), 1.6) / 1.6;
    rect(d, Box{p.x + 22.0 + t * (rule - run), p.y + 74.0 - 1.35, run, 3.6}, kAccent);
    text(d, 1, "PLEASE WAIT", p.x + 22.0, p.y + 94.0, 16.0, kPaper);
    return d;
}
}

Tc3Settings& tc3Settings() { return g_settings; }
void tc3SettingsLoad() { std::call_once(g_loaded, [] { load(); }); }
int tc3ResolutionScale(int resolution, int windowHeight) {
    switch (resolution) {
    case 0: return 1;
    case 1: return std::clamp((windowHeight + 447) / 448, 1, 8);
    case 2: return 2;
    case 3: return 3;
    case 4: return 4;
    case 5: return 5;
    default: return 0;
    }
}
bool tc3QuickMenuOpen() { return g_open.load(std::memory_order_relaxed); }
std::atomic<bool> g_closeAsked{false};                       // tc3QuickMenuClose: taken up at the menu's next look
void tc3QuickMenuClose() { g_closeAsked = true; }
bool tc3QuickMenuCalibrating() { return g_open.load(std::memory_order_relaxed) && g_cal >= 0; }

// Called once per field. Handles F1 and the mouse, and if the menu is open fills `out` with its packet.
bool tc3QuickMenuPacket(uint64_t dispfb, uint64_t display, std::vector<uint8_t>& out) {
    static const bool ready = [] {
        tc3SettingsLoad();
        const std::string fonts = assets() + "\\fonts\\";
        const bool a = tc3MenuFontLoad(0, (fonts + "BarlowCondensed\\BarlowCondensed-Light.ttf").c_str(), 224);
        const bool b = tc3MenuFontLoad(1, (fonts + "BarlowCondensed\\BarlowCondensed-Medium.ttf").c_str(), 84);
        const bool c = tc3MenuFontLoad(2, (fonts + "ShareTechMono\\ShareTechMono-Regular.ttf").c_str(), 44);
        if (const char* v = std::getenv("TC3_MENU_DEMO"); v && v[0] == '1') g_open = true;
        if (const char* v = std::getenv("TC3_MENU_CAL")) g_cal = std::clamp(std::atoi(v), 0, 3);   // test: the calibration screen, that target
        if (const char* v = std::getenv("TC3_WIIMOTE_CALTEST"); v && v[0] == '1') {             // test: the fit recovers a known mapping
            const double t[6] = {0.47, 1.8, 0.05, 0.61, -0.03, 2.3}, det = t[1] * t[5] - t[2] * t[4];
            double ps[4], qs[4], c[6];
            for (int i = 0; i < 4; ++i) { const double du = kTargets[i][0] - t[0], dv = kTargets[i][1] - t[3]; ps[i] = (du * t[5] - t[2] * dv) / det; qs[i] = (t[1] * dv - t[4] * du) / det; }
            const bool ok = fitCalibration(ps, qs, c);
            std::fprintf(stderr, "[menu] calibration test %s: %.4f %.4f %.4f %.4f %.4f %.4f (wanted 0.47 1.8 0.05 0.61 -0.03 2.3)\n", ok ? "ok" : "FAILED", c[0], c[1], c[2], c[3], c[4], c[5]);
        }
        if (const char* v = std::getenv("TC3_MENU_PAGE")) g_page = std::clamp(std::atoi(v), 0, kPageCount - 1);   // test: start on that page
        if (const char* v = std::getenv("TC3_MENU_DEVICE")) g_device = std::clamp(std::atoi(v), 0, 3);            // test: CONTROLS on that device
        return a && b && c;
    }();
    if (!ready) return false;
    static const bool sharpWanted = [] { const char* v = std::getenv("TC3_MENU_SHARP"); return !(v && v[0] == '0'); }();
    const bool sharp = sharpWanted && g_sharp.load(std::memory_order_relaxed);

    // F1 and the left button, on their press edges, only while the game's window is in front.
    static bool f1Before = false, fireBefore = false;
    double u = 0, v = 0;
    bool aimed = tc3GunconAim(u, v);
    const bool front = GetForegroundWindow() && [] { DWORD pid = 0; GetWindowThreadProcessId(GetForegroundWindow(), &pid); return pid == GetCurrentProcessId(); }();
    // (while a controller's or a remote's slot waits, its Quick Menu button is a button to take like any other)
    const bool f1 = (front && (GetAsyncKeyState(VK_F1) & 0x8000) != 0) || (!(g_captureRow >= 0 && g_captureDevice != 0) && tc3GunconPadMenu());
    const bool fire = (front && (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0) || tc3GunconPadFire();
    const bool f1Pressed = f1 && !f1Before;
    bool shot = fire && !fireBefore;
    f1Before = f1; fireBefore = fire;
    if (g_closeAsked.exchange(false) && g_open.load()) { g_open = false; save(); }   // the VR thumbstick held to recenter
    if (f1Pressed && g_cal >= 0) { g_cal = -1; beep(); }
    else if (f1Pressed && g_captureRow >= 0) { g_captureRow = -1; beep(); }
    else if (f1Pressed) {
        g_open = !g_open.load(); beep();
        if (!g_open) save();
        else { Tc3VrGun gun; g_device = tc3VrGun(gun) ? 3 : std::clamp(tc3GunconSource(), 0, 2); }   // CONTROLS and REBIND open on the device in use
    }
    // Diagnostic: F9 records the next four seconds of what the game sends the GS (logs\gs_dumps\f9.gs), with a beep.
    { static bool f9Before = false; const bool f9 = front && (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
      if (f9 && !f9Before) { tc3GsDumpStart("..\\..\\logs\\gs_dumps\\f9.gs", 240); beep(); }
      f9Before = f9;
      // TC3_GS_DUMP_F9_TEST=<seconds> (test): the same as F9, once, that many seconds after the first frame here
      static const double f9TestAt = [] { const char* v = std::getenv("TC3_GS_DUMP_F9_TEST"); return v ? std::atof(v) : -1.0; }();
      static const auto f9Clock = std::chrono::steady_clock::now();
      static bool f9Tested = false;
      if (f9TestAt >= 0.0 && !f9Tested && std::chrono::duration<double>(std::chrono::steady_clock::now() - f9Clock).count() >= f9TestAt) {
          f9Tested = true;
          tc3GsDumpStart("..\\..\\logs\\gs_dumps\\f9_test.gs", 120);
      } }
    // Diagnostic: F8 puts a numbered mark in the log (with a beep), for "the slowdown is happening now", and has the
    // VIF1 worker write the next three frames' draw commands to logs\chain_f8_<mark>_<n>.bin.
    { static bool f8Before = false; static int marks = 0; const bool f8 = front && (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
      if (f8 && !f8Before) { std::fprintf(stderr, "[mark] %d\n", ++marks); std::fflush(stderr); tc3Vif1WorkerDumpNext(marks); tc3RecMark(marks); beep(); }
      f8Before = f8; }
    if (front) {
        static bool applied = false;
        if (!applied) { applied = true; applyWindowMode(); applyAspect(); }
        if (g_settings.resolution.load() < 0) {                  // nothing saved: show what the launcher started with
            static const int kOfScale[9] = {0, 0, 2, 3, 4, 5, 5, 5, 5};
            g_settings.resolution = kOfScale[std::clamp(tc3GsPcsx2Scale(), 1, 8)];
        }
    }
    // [cz-recomp] While the gun's calibration screens are answered for the player (tc3_guncon.cpp), they are dimmed
    // behind a notice in the menu's style (user, 2026-11-21: "automatic calibration, please wait"), so the shots and
    // presses the player sees made for them are explained. A bar runs along the rule while it works.
    // The overlay also builds it itself (Time Crisis II answers its calibration while the game sends no new fields).
    if (!g_open && tc3GunconAutoCalibrating()) {
        Sheet d = calibrationNotice();
        return hand(d, sharp, dispfb, display, out);
    }
    if (!g_open) { publish(Sheet{}); return false; }
    // Our drawing is narrowed about the middle of the screen when the picture is stretched (tc3_gs_draw.h); the
    // pointer is taken back the other way so that it meets the menu where the menu is drawn.
    const double squash = tc3PictureSquash();
    tc3draw::g_squash.store(squash, std::memory_order_relaxed);
    double px = 320.0 + (u * 640.0 - 320.0) / squash, py = v * 448.0;
    const auto now = std::chrono::steady_clock::now();
    {   // Test: TC3_MENU_SHOOT=<s>:<x>:<y>;... shoots the open menu at x, y (in its 640x448 units) s seconds after its
        // first field here, for trying a page in a background run with no pointer.
        struct Shoot { double s, x, y; };
        static const std::vector<Shoot> script = [] {
            std::vector<Shoot> list;
            if (const char* e = std::getenv("TC3_MENU_SHOOT"))
                for (const char* p = e; *p;) {
                    Shoot one{}; int used = 0;
                    if (std::sscanf(p, "%lf:%lf:%lf%n", &one.s, &one.x, &one.y, &used) != 3) break;
                    list.push_back(one); p += used;
                    if (*p == ';' || *p == '|' || *p == ',') ++p;   // the test runner turns | into ,
                }
            return list;
        }();
        static size_t next = 0;
        static const auto first = now;
        if (next < script.size() && std::chrono::duration<double>(now - first).count() >= script[next].s) {
            px = script[next].x; py = script[next].y; aimed = true; shot = true; ++next;
        }
    }
    const bool quitArmed = now - g_quitArmed < std::chrono::seconds(3);

    // The Wii Remote's calibration: one target at a time, the rest of the menu out of the way.
    if (g_cal >= 0) {
        static const bool held = [] { const char* e = std::getenv("TC3_MENU_CAL"); return e != nullptr; }();   // test: stay up without a remote
        // each remote's trigger (B, unless its table says otherwise); the one being calibrated, or before the first
        // shot whichever pulls it first
        Tc3Wiimote remotes[kTc3Remotes]{};
        bool haveAny = false;
        int shooter = -1;
        for (int i = 0; i < kTc3Remotes; ++i) {
            const bool have = tc3WiimoteRead(remotes[i], i);
            haveAny = haveAny || have;
            const bool b = have && tc3GunconWiiTrigger(remotes[i].buttons, i);
            if (b && !g_calB[i] && shooter < 0 && (g_calRemote < 0 || g_calRemote == i)) shooter = i;
            g_calB[i] = b;
        }
        Tc3Wiimote remote{};
        if (g_calRemote >= 0 && !tc3WiimoteRead(remote, g_calRemote) && !held) g_cal = -1;   // that remote went away
        else if (!haveAny && !held) g_cal = -1;                  // no remote
        else if (shooter >= 0 && !remotes[shooter].pointing) g_calNote = 1;
        else if (shooter >= 0) {
            remote = remotes[shooter];
            g_calRemote = shooter;
            g_calP[g_cal] = remote.p; g_calQ[g_cal] = remote.q; g_calNote = 0;
            beep();
            if (++g_cal == 4) { g_cal = -1; if (applyCalibration()) { g_calNote = 3; save(); } else g_calNote = 2; }
        }
    }
    if (g_cal >= 0) {
        Sheet d;
        d.px = px; d.py = py;
        d.plain = true;                                          // in the picture's own shape, stretched or not
        rect(d, Box{0, 0, 640, 448}, kBlack, 0.82);
        const double tx = kTargets[g_cal][0] * 640.0, ty = kTargets[g_cal][1] * 448.0;
        outline(d, Box{tx - 14.0, ty - 14.0, 28.0, 28.0}, 1.2, kAccent);
        rect(d, Box{tx - 24.0, ty - 0.6, 48.0, 1.2}, kAccent); rect(d, Box{tx - 0.6, ty - 24.0, 1.2, 48.0}, kAccent);
        rect(d, Box{tx - 2.2, ty - 2.2, 4.4, 4.4}, kRed);
        d.plain = false;
        static const char* const kStep[4] = {"TARGET 1 OF 4", "TARGET 2 OF 4", "TARGET 3 OF 4", "TARGET 4 OF 4"};
        static const char* const kStepOf[2][4] = {{"WII REMOTE 1  /  TARGET 1 OF 4", "WII REMOTE 1  /  TARGET 2 OF 4", "WII REMOTE 1  /  TARGET 3 OF 4", "WII REMOTE 1  /  TARGET 4 OF 4"},
                                                  {"WII REMOTE 2  /  TARGET 1 OF 4", "WII REMOTE 2  /  TARGET 2 OF 4", "WII REMOTE 2  /  TARGET 3 OF 4", "WII REMOTE 2  /  TARGET 4 OF 4"}};
        // which remote it is shows once it is known, when there are two or it is remote 2
        const bool named = g_calRemote >= 0 && (g_calRemote == 1 || tc3WiimoteCount() > 1);
        text(d, 2, named ? kStepOf[g_calRemote][g_cal] : kStep[g_cal], 320.0, 188.0, 10.4, kAccent, 0);
        text(d, 1, "AIM THE REMOTE AT THE TARGET AND PULL THE TRIGGER", 320.0, 208.0, 20.0, kPaper, 0);
        text(d, 2, "STAND OR SIT WHERE YOU WILL PLAY  /  F1 CANCELS", 320.0, 232.0, 10.4, kSteel, 0);
        if (g_calNote == 1) text(d, 2, "THE REMOTE CANNOT SEE THE SENSOR BAR: POINT IT AT THE SCREEN", 320.0, 252.0, 10.4, kRed, 0);
        return hand(d, sharp, dispfb, display, out);
    }

    // The PLAYERS page's choices follow what is so (a device joining with its Start, one going away) until the
    // player changes one; then they wait for APPLY.
    int seatLive[2] = {-1, -1};
    tc3SeatsGet(seatLive[0], seatLive[1]);
    g_miceCount = tc3GunconMice(g_mice, kTc3Mice);
    Tc3Wiimote remoteNow{};
    bool seatHave[kSeatDevices] = {true, tc3GunconPadConnected(), tc3WiimoteRead(remoteNow, 0), false, false, tc3WiimoteRead(remoteNow, 1)};
    for (int k = 0; k < g_miceCount; ++k) seatHave[kTc3MouseFirst + k] = true;
    const bool anyMouse = g_miceCount > 0;
    if (!g_seatEdited || g_page != kPlayersPage) { g_seatWant[0] = seatLive[0]; g_seatWant[1] = seatLive[1]; g_seatEdited = false; }
    seatSettle(seatHave);
    if (g_seatWant[0] == seatLive[0] && g_seatWant[1] == seatLive[1]) g_seatEdited = false;

    // What the pointer is on, and what a shot there does.
    // the tabs there are (see tabList); a page that is not among them gives way to the first
    const bool vrMode = tc3VrActive();
    g_fade = 1.0;
    int tabs[kPageCount]; const int tabCount = tabList(vrMode, tabs);
    { bool listed = false; for (int k = 0; k < tabCount; ++k) listed = listed || tabs[k] == g_page; if (!listed) g_page = vrMode ? kVrPage : 0; }
    if (vrMode && g_captureRow < 0) g_device = 3;                // in a headset only the VR controllers play
    g_viewShift = vrMode && g_page == kRebindPage ? -22.6 : 0.0;
    const bool subTabs = g_page == kRebindPage && !vrMode;
    g_deviceShift = subTabs ? 13.6 : 0.0;
    if (subTabs) g_viewShift = -5.9;
    if (g_page != kVrPage || !vrMode) { if (g_slider >= 0) tc3VrHold(false, 0, 0); g_slider = -1; }
    int hoverRow = -1;
    // DISPLAY in a headset: without WINDOW MODE and V-SYNC, which mean nothing there (the desktop window is only a
    // mirror): RESOLUTION, PICTURE, SHOT FLASH and, where the game has it, SHOT HAZE; and SMOOTH MOTION (the user,
    // 2026-12-05: the blended picture of the first VR tests, as an option)
    static Row displayVr[5] = {g_display[1], g_display[2], g_display[4], g_display[5], g_display[5]};
    const int vrRows = g_pages[0].count - 2;                     // without WINDOW MODE and V-SYNC
    displayVr[1].names = kAspectsVr;                             // the screen's own shape here, so 4:3 / 16:9
    displayVr[vrRows] = Row{"SMOOTH MOTION", &g_settings.vrSmooth, 2, kOnOff, kOnFirst};
    Page vrDisplay{g_pages[0].name, displayVr, vrRows + 1};
    Page& page = vrMode && g_page == 0 ? vrDisplay : g_pages[g_page];
    const bool twoPlayers = seatLive[1] >= 0;
    // CONTROLS: the devices its arrows step through, and which one's lines are up.
    if (g_captureRow >= 0 && g_captureDevice == 1 && !seatHave[1]) g_captureRow = -1;   // the controller went away
    if (g_captureRow >= 0) g_device = g_captureDevice;           // a slot is waiting: its lines stay
    if (g_device == 1 && !seatHave[1]) g_device = 0;             // the controller went away
    // the VR controller (device 3): listed while a headset session has its gun hand
    const bool vrHave = [] { Tc3VrGun gun; return tc3VrGun(gun); }();
    if (g_captureRow >= 0 && g_captureDevice == 3 && !vrHave) g_captureRow = -1;
    if (g_device == 3 && !vrHave && g_captureRow < 0) g_device = 0;
    // `controls`: a page that begins with the device line. REBIND has the device's slots, CONTROLS its settings.
    const bool rebind = g_page == kRebindPage, settings = g_page == kControlsPage, controls = settings || rebind;
    const bool binds = rebind, keys = binds && g_device == 0;
    const bool padLines = settings && g_device == 1, remoteLines = settings && g_device == 2, mouseLines = settings && (g_device == 0 || g_device == 3);
    const int bindCount = keys ? kTc3Binds : kTc3PadBinds;       // the keyboard's Quick Menu line is F1's, not a slot
    // the controller's lines on CONTROLS: the five settings (g_gamepad)
    constexpr int kPadLines = 5;
    if (binds) { for (int i = 0; i < kTc3PadBinds; ++i) if (aimed && inside(bindBand(i), px, py)) hoverRow = i; }
    if (padLines) { for (int i = 0; i < kPadLines; ++i) if (aimed && inside(setupBand(i), px, py)) hoverRow = i; }
    for (int i = 0; i < page.count; ++i) if (aimed && inside(rowBand(i), px, py)) hoverRow = i;
    if (g_page == kPlayersPage) for (int i = 0; i < 2; ++i) if (aimed && inside(rowBand(i), px, py)) hoverRow = i;
    bool captured = false;
    if (g_captureRow >= 0) {
        // a controller's or a remote's slot: shot again it is emptied, whatever button made that shot
        if (g_captureDevice == 0) captured = captureKey();
        else captured = captureButton(g_captureArmed && shot && aimed && inside(bindSlot(g_captureRow, g_captureSlot), px, py));
        if (captured) { save(); beep(); f1Before = true; fireBefore = true; }   // the button just taken does nothing more while it is held
    }
    if (shot && aimed && g_captureRow < 0 && !captured) {
        bool hit = false;
        if (controls && !vrMode)
            for (int side = 0; side < 2 && !hit; ++side)
                if (inside(deviceArrow(side), px, py)) {
                    int list[4], n = 0;
                    list[n++] = 0; if (seatHave[1]) list[n++] = 1; list[n++] = 2; if (vrHave) list[n++] = 3;
                    int at = 0;
                    for (int k = 0; k < n; ++k) if (list[k] == g_device) at = k;
                    g_device = list[(at + (side ? 1 : n - 1)) % n];
                    hit = true;
                }
        if (subTabs)
            for (int gun = 0; gun < 2 && !hit; ++gun)
                if (inside(subTab(gun), px, py)) { g_rebindGun = gun; hit = true; }
        if (binds)
            for (int i = 0; i < bindCount && !hit; ++i)
                for (int j = 0; j < 2 && !hit; ++j)
                    if (inside(bindSlot(i, j), px, py)) {
                        g_captureRow = i; g_captureSlot = j; g_captureDevice = g_device; g_captureGun = vrMode ? 0 : g_rebindGun; g_captureArmed = false; hit = true;
                    }
        if (padLines && !hit) {
            for (int i = 0; i < kPadLines && !hit; ++i)
                for (int j = 0; j < g_gamepad[i].count && !hit; ++j)
                    if (inside(setupSegment(i, j, g_gamepad[i].count), px, py)) {
                        hit = true;
                        if (!(i == 0 && twoPlayers)) g_gamepad[i].value->store(g_gamepad[i].order[j]);   // two players: the stick aims free
                    }
        }
        for (int i = 0; i < page.count && !hit; ++i)
            for (int j = 0; j < page.rows[i].count && !hit; ++j)
                if (inside(segment(i, j, page.rows[i].count), px, py)) { rowChoose(page.rows[i], j); hit = true; }
        if (hit) { save(); applyWindowMode(); applyAspect(); applyResolution(); tc3GsPcsx2SetSync(g_settings.vsync.load() != 0); }
        if (!hit && remoteLines) {
            if (inside(pairBox(), px, py)) { tc3WiimotePair(); hit = true; }
            else if (inside(calibrateBox(), px, py)) {
                hit = true;
                if (tc3WiimoteStatus() == 1) { g_cal = 0; g_calRemote = -1; g_calB[0] = g_calB[1] = true; g_calNote = 0; }   // B may be what shot the box: it must be let go first
            } else if (inside(resetBox(), px, py)) { g_settings.wiiCalOn = 0; g_settings.wiiCalOn2 = 0; g_calNote = 0; save(); hit = true; }   // both remotes
        }
        if (!hit && g_page == kPlayersPage) {
            for (int player = 0; player < 2 && !hit; ++player)
                for (int side = 0; side < 2 && !hit; ++side)
                    if (inside(playerArrow(player, side), px, py)) {
                        int choices[kSeatDevices + 1];
                        const int n = seatChoices(player, seatHave, choices);
                        int at = 0;
                        for (int k = 0; k < n; ++k) if (choices[k] == g_seatWant[player]) at = k;
                        if (n > 1) { g_seatWant[player] = choices[(at + (side ? 1 : n - 1)) % n]; g_seatEdited = true; }
                        if (player == 1 && g_seatWant[1] < 0) g_seatWant[0] = -1;   // alone again: the last used
                        hit = true;
                    }
            if (!hit && inside(swapBox(), px, py)) {
                hit = true;
                if (g_seatWant[1] >= 0) { std::swap(g_seatWant[0], g_seatWant[1]); g_seatEdited = true; }
            }
            if (!hit && inside(applyBox(), px, py)) {
                hit = true;
                if (g_seatEdited) { tc3SeatsSet(g_seatWant[0], g_seatWant[1]); g_seatEdited = false; }
            }
            seatSettle(seatHave);
        }
        if (g_page == kVrPage && !hit) {
            // a slider: taken hold of on its track (a little past either end counts); a choice: shot
            for (const int line : {0, 1, 3})
                if (inside(lineBand(line), px, py) && px >= kVrTrack.x - 8.0 && px <= kVrTrack.x + kVrTrack.w + 8.0) {
                    g_slider = line; hit = true;
                    tc3VrHold(true, (lineTop(line) - 1.5) / 448.0, (lineTop(line) + 21.8) / 448.0);
                }
            for (const VrChoice& c : kVrChoices)
                for (int j = 0; j < c.count && !hit; ++j)
                    if (inside(lineSegment(c.line, j, c.count), px, py)) { c.value->store(c.order[j]); hit = true; }
            if (!hit && inside(lineSegment(kVrRecenterLine, 0, 1), px, py)) { tc3VrRecenter(); hit = true; }
        }
        for (int k = 0; k < tabCount && !hit; ++k)
            if (inside(Box{kX + 37.3 + k * kTabPitch, kY + 104.9, kTabWidth, 23.1}, px, py)) { g_page = tabs[k]; hit = true; }
        if (!hit && inside(kClose, px, py)) { g_open = false; save(); hit = true; }
        if (!hit && inside(kQuit, px, py)) {
            hit = true;
            // the game's own window, not whichever is in front: with a headset on that may be another program's
            if (quitArmed) {
                HWND own = static_cast<HWND>(tc3VrWindow());
                if (!own) own = gameWindow();
                PostMessageA(own ? own : GetForegroundWindow(), WM_CLOSE, 0, 0);
            } else g_quitArmed = now;
        }
        if (hit) beep();
        if (!g_open) { publish(Sheet{}); return false; }
    }

    Sheet d;
    d.px = px; d.py = py;
    // a held slider follows the pointer along its track until the trigger is let go
    if (g_slider >= 0) {
        if (!fire) { g_slider = -1; tc3VrHold(false, 0, 0); save(); beep(); }
        else if (aimed) {
            const double at = std::clamp((px - kVrTrack.x) / kVrTrack.w, 0.0, 1.0);
            if (g_slider == 0) g_settings.vrSize.store(static_cast<int>(std::lround(200.0 + at * 1400.0)));
            else if (g_slider == 1) g_settings.vrDistance.store(static_cast<int>(std::lround(150.0 + at * 1450.0)));
            else g_settings.vrGunTilt.store(static_cast<int>(std::lround(at * 90.0)));
        }
    }
    g_fade = g_slider >= 0 ? 0.12 : 1.0;
    d.plain = true;                                              // the dimming and the grid cover the whole picture, stretched or not
    rect(d, Box{0, 0, 640, 448}, kBlack, 0.68);                  // the game dimmed behind the menu
    for (int i = 0; i < 16; ++i) rect(d, Box{i * 40.0, 0, 0.5, 448}, kSteel, 0.12);   // the survey grid
    for (int i = 0; i < 12; ++i) rect(d, Box{0, i * 40.0, 640, 0.5}, kSteel, 0.12);
    d.plain = false;
    // the sheet, its accent spine with ticks, the top hairline
    rect(d, Box{kX, kY, kW, kH}, kInk, 0.90);
    rect(d, Box{kX, kY, 15.1, kH}, kAccent);
    for (int i = 0; i < 12; ++i) rect(d, Box{kX + 2.7, kY + 284.4 + i * 8.0, 9.8, 3.6}, kInk);
    rect(d, Box{kX + 15.1, kY, kW - 15.1, 1.3}, kPaper, 0.9);
    // header
    text(d, 2, "REAL TIME OPTION SELECT", kX + 37.3, kY + 16.0, 10.4, kSteel);
    {   // the page's number is its place among the tabs shown
        int place = 0; for (int k = 0; k < tabCount; ++k) if (tabs[k] == g_page) place = k;
        char system[40]; std::snprintf(system, sizeof(system), "SYS-%02d / %s", place + 1, g_pages[g_page].name);
        text(d, 2, system, kX + kW - 17.8, kY + 16.0, 10.4, kSteel, 1);
    }
    text(d, 0, "quick menu", kX + 35.6, kY + 62.0, 58.0, kPaper);
    rect(d, Box{kX + 37.3, kY + 91.6, kW - 55.1, 0.9}, kPaper, 0.55);
    rect(d, Box{kX + 37.3, kY + 91.6, 93.3, 3.6}, kAccent);
    // pages
    static const char* const kNumbers[11] = {"01", "02", "03", "04", "05", "06", "07", "08", "09", "10", "11"};
    for (int k = 0; k < tabCount; ++k) {
        const double tx = kX + 37.3 + k * kTabPitch, cy = kY + 116.4;
        const bool current = tabs[k] == g_page;
        if (current) rect(d, Box{tx, kY + 104.9, kTabWidth, 23.1}, kAccent);
        text(d, 2, kNumbers[k], tx + 4.5, cy, 11.0, current ? kInk : kPaper);
        text(d, 1, g_pages[tabs[k]].name, tx + 20.5, cy, 18.0, current ? kInk : kPaper);
    }
    // the VR page
    if (g_page == kVrPage) {
        int pointed = -1;                                        // the line the gun points at, for the help under them
        for (int i = 0; i < kVrLines; ++i) {
            if (aimed && inside(lineBand(i), px, py)) pointed = i;
            const double cy = lineTop(i) + 10.3;
            const bool heldRow = i == g_slider;
            if (heldRow) g_fade = 1.0;                           // the held row at full strength, the rest faint
            rect(d, Box{kX + 37.3, lineTop(i) + 20.8, kW - 55.1, 0.5}, kPaper, 0.30);
            text(d, 2, kNumbers[i], kX + 40.0, cy, 10.4, kAccent);
            text(d, 1, kVrNames[i], kX + 66.7, cy, 16.0, kPaper);
            if (vrSlider(i)) {
                const int value = i == 0 ? g_settings.vrSize.load() : i == 1 ? g_settings.vrDistance.load() : g_settings.vrGunTilt.load();
                const double at = std::clamp(i == 0 ? (value - 200) / 1400.0 : i == 1 ? (value - 150) / 1450.0 : value / 90.0, 0.0, 1.0);
                rect(d, Box{kVrTrack.x, cy - 0.4, kVrTrack.w, 0.9}, kPaper, 0.55);
                rect(d, Box{kVrTrack.x, cy - 1.3, kVrTrack.w * at, 2.7}, kAccent);
                rect(d, Box{kVrTrack.x + kVrTrack.w * at - 3.1, cy - 7.6, 6.2, 15.1}, heldRow ? kPaper : kAccent);
                char shown[16];
                if (i == 3) std::snprintf(shown, sizeof(shown), "%+d DEG", value - 60); else std::snprintf(shown, sizeof(shown), "%.1f M", value / 100.0);
                text(d, 1, shown, kX + kW - 17.8, cy, 12.5, kPaper, 1);
            }
            if (i == kVrRecenterLine) {
                const Box b = lineSegment(i, 0, 1);
                outline(d, b, 0.9, kPaper, 0.55);
                text(d, 1, "RECENTER", b.x + b.w * 0.5, cy, 12.5, kPaper, 0);
            }
            for (const VrChoice& c : kVrChoices) {
                if (c.line != i) continue;
                for (int j = 0; j < c.count; ++j) {
                    const Box b = lineSegment(i, j, c.count);
                    const bool active = c.value->load() == c.order[j];
                    if (active) rect(d, b, kAccent); else outline(d, b, 0.9, kPaper, 0.55);
                    text(d, 1, c.names[j], b.x + b.w * 0.5, cy, 12.5, active ? kInk : kPaper, 0);
                }
            }
            if (heldRow) g_fade = 0.12;
        }
        const double y = lineTop(kVrLines) + 12.0;
        if (g_slider >= 0) { g_fade = 1.0; text(d, 2, "DRAG IT LEFT OR RIGHT  /  LET GO TO SET", kX + 40.0, y, 10.4, kPaper); g_fade = 0.12; }
        else if (pointed >= 0) text(d, 2, kVrHelp[pointed], kX + 40.0, y, 10.4, kPaper);
        else if (const int rate = tc3VrRate(); rate > 0 && rate != 120) {
            char line[80]; std::snprintf(line, sizeof(line), "HEADSET AT %d HZ   120 HZ, WHERE IT HAS IT, IS SMOOTHEST", rate);
            text(d, 2, line, kX + 40.0, y, 10.4, kSteel);
        }
    }
    // the CONTROLS page: the device line (not in a headset: only the VR controllers play there)
    if (controls && !vrMode) {
        static const char* const kDevices[4] = {"MOUSE AND KEYBOARD", "CONTROLLER", "WII REMOTE", "VR CONTROLLER"};
        const double cy = lineTop(0) + g_deviceShift + 10.3;
        rect(d, Box{kX + 37.3 + (subTabs ? 3.0 : 0.0), lineTop(0) + g_deviceShift + 20.8, kW - 55.1 - (subTabs ? 6.0 : 0.0), 0.5}, kPaper, 0.30);
        text(d, 2, kNumbers[0], kX + 40.0, cy, 10.4, kAccent);
        text(d, 1, "DEVICE", kX + 66.7, cy, 16.0, kPaper);
        for (int side = 0; side < 2; ++side) {
            const Box b = deviceArrow(side);
            outline(d, b, 0.9, kPaper, 0.55);
            text(d, 1, side ? ">" : "<", b.x + b.w * 0.5, cy, 13.5, kPaper, 0);
        }
        const Box value = deviceValue();
        outline(d, value, 0.9, kPaper, 0.55);
        // whose it is: a player's own device, or with one player on "last used" the device in use
        const auto kind = [](int device) { return device == 5 ? 2 : device >= 3 ? 0 : device; };   // a mouse by itself is on the mouse and keyboard's lines, remote 2 on the remote's
        const int holder = kind(seatLive[1]) == g_device ? 1 : (kind(seatLive[0]) == g_device || (seatLive[0] < 0 && !twoPlayers && tc3GunconSource() == g_device)) ? 0 : -1;
        const int square = subTabs ? g_rebindGun : holder;           // on REBIND: whose buttons these are
        if (square >= 0) rect(d, Box{value.x + 7.0, cy - 3.2, 6.4, 6.4}, gunColour(square));
        text(d, 1, kDevices[g_device], value.x + value.w * 0.5 + (square >= 0 ? 4.0 : 0.0), cy, 12.5, kPaper, 0);
    }
    // REBIND's sub-tabs and the frame they open into (2026-12-06, GitHub issue 14, the user's design)
    if (subTabs) {
        const double fx = kX + 37.3, fw = kW - 55.1, ftop = kSubTop + kSubH;
        outline(d, Box{fx, ftop, fw, kFrameBottom - ftop}, 0.9, kPaper, 0.55);
        for (int gun = 0; gun < 2; ++gun) {
            const Box t = subTab(gun);
            const bool on = gun == g_rebindGun;
            if (on) { rect(d, Box{t.x, t.y, t.w, t.h + 1.0}, kInk); outline(d, Box{t.x, t.y, t.w, t.h + 1.0}, 0.9, kPaper, 1.0); rect(d, Box{t.x + 0.9, ftop - 0.5, t.w - 1.8, 1.6}, kInk); }
            else outline(d, Box{t.x, t.y + 2.6, t.w, t.h - 2.6}, 0.9, kPaper, 0.25);
            rect(d, Box{t.x + 9.8, t.y + t.h * 0.5 + (on ? 0.0 : 1.3) - 2.7, 5.4, 5.4}, gunColour(gun));
            text(d, 1, kTwoGuns ? (gun ? "GUN 2" : "GUN 1") : (gun ? "PLAYER 2" : "PLAYER 1"), t.x + 19.6, t.y + t.h * 0.5 + (on ? 0.0 : 1.3), on ? 13.0 : 11.6, on ? kPaper : kDim);
        }
    }
    // CONTROLS and REBIND: the line under the device, its state (not with REBIND's sub-tabs: the bindings are there)
    if (controls && !subTabs) {
        const double cy = viewTop() + 9.4;
        rect(d, Box{kX + 37.3, viewTop() + kViewLine - 1.6, kW - 55.1, 0.5}, kPaper, 0.30);
        const int state = std::clamp(tc3WiimoteStatus(), 0, 5), via = tc3WiimoteVia();
        static const char* const kState[6] = {"NO WII REMOTE", "WII REMOTE CONNECTED", "SEARCHING: PRESS 1 + 2 ON THE REMOTE NOW", "NO REMOTE FOUND", "THIS PC HAS NO BLUETOOTH", "FOUND: CONNECTING"};
        const bool good = g_device != 2 || state == 1, busy = g_device == 2 && (state == 2 || state == 5);
        const char* note = g_device == 3 ? (vrMode ? "VR CONTROLLERS  /  TWO BUTTONS PER ACTION, EITHER HAND" : rebind ? "TWO BUTTONS PER ACTION, EITHER HAND" : "ITS SETTINGS ARE ON THE VR TAB")
                         : g_device == 0 ? (rebind ? "TWO KEYS OR MOUSE BUTTONS PER ACTION" : "THE MOUSE AIMS: NOTHING TO SET HERE")
                         : g_device == 1 ? (rebind ? "TWO BUTTONS PER ACTION" : tc3GunconPadGyro() ? "CONTROLLER WITH A GYROSCOPE" : "CONTROLLER, NO GYROSCOPE")
                         : state == 1 ? (tc3WiimoteCount() > 1 ? (via == 2 ? "TWO REMOTES CONNECTED  /  BLUETOOTH" : "TWO REMOTES CONNECTED  /  DOLPHINBAR")
                                                               : (via == 2 ? "CONNECTED  /  BLUETOOTH" : "CONNECTED  /  DOLPHINBAR")) : kState[state];
        rect(d, Box{kX + 40.0, cy - 3.0, 6.0, 6.0}, good ? kSteel : busy ? kPaper : kRed);
        text(d, 2, note, kX + 52.0, cy, 10.4, good ? kSteel : busy ? kPaper : kRed);
    }
    // CONTROLS, the mouse and keyboard: where its keys are
    if (mouseLines) text(d, 2, "ITS KEYS AND BUTTONS ARE SET ON THE REBIND TAB", kX + 40.0, setupTop(0) + 10.0, 10.4, kSteel);
    // CONTROLS, the controller: how its stick and gyroscope aim
    if (padLines) {
        const bool gyro = tc3GunconPadGyro();
        for (int i = 0; i < kPadLines; ++i) {
            const double top = setupTop(i), cy = top + 10.3;
            rect(d, Box{kX + 37.3, top + 20.8, kW - 55.1, 0.5}, kPaper, 0.30);
            text(d, 2, kNumbers[i + 1], kX + 40.0, cy, 10.4, kAccent);
            const Row& r = g_gamepad[i];
            const bool forced = i == 0 && twoPlayers;            // STICK AIM with two players: free, snap out of reach
            const bool faint = i >= 2 && !gyro;                  // no gyroscope in this controller
            const int value = forced ? 1 : r.value->load();
            text(d, 1, r.name, kX + 66.7, cy, 16.0, faint ? kDim : kPaper);
            for (int j = 0; j < r.count; ++j) {
                const Box b = setupSegment(i, j, r.count);
                const bool active = r.order[j] == value, out = forced && !active;
                if (active) rect(d, b, kAccent, faint ? 0.45 : 1.0); else outline(d, b, 0.9, kPaper, out || faint ? 0.18 : 0.55);
                text(d, 1, r.names[r.order[j]], b.x + b.w * 0.5, cy, 12.5, active ? kInk : out || faint ? kDim : kPaper, 0);
            }
            if (i == hoverRow) { brackets(d, setupBand(i), 8.0, 1.6, kRed); }
        }
        const double y = setupTop(kPadLines) + 10.0;
        if (twoPlayers) text(d, 2, kTwoGuns ? "TWO GUNS: THE STICK AIMS FREE" : "TWO PLAYERS: THE STICK AIMS FREE", kX + 40.0, y, 10.4, gunColour(1));
        else text(d, 2, gyro ? "RIGHT / LEFT HAND: HELD UPRIGHT IN THAT HAND, LIKE A SPRAY CAN" : "THIS CONTROLLER HAS NO GYROSCOPE", kX + 40.0, y, 10.4, kSteel);
        text(d, 2, "RIGHT STICK CLICK", kX + 40.0, y + 14.0, 10.4, kAccent); text(d, 2, "CENTRE CROSSHAIR (GYRO)", kX + 136.0, y + 14.0, 10.4, kSteel);
        text(d, 2, "ITS BUTTONS ARE SET ON THE REBIND TAB", kX + 40.0, y + 28.0, 10.4, kSteel);
    }
    // the CONTROLS page, BUTTONS: an action a line, two slots each; the keyboard's and mouse's, a controller's or
    // a Wii Remote's
    if (binds) {
        for (int i = 0; i < kTc3PadBinds; ++i) {
            const double top = bindTop(i), cy = top + 8.7;
            rect(d, Box{kX + 37.3, top + kBindPitch - 1.1, kW - 55.1, 0.5}, kPaper, 0.30);
            text(d, 2, kNumbers[i + (vrMode ? 0 : 1)], kX + 40.0, cy, 9.6, kAccent);   // in a headset there is no device line above them
            text(d, 1, kBindNames[i], kX + 66.7, cy, 14.4, kPaper);
            for (int j = 0; j < 2; ++j) {
                const Box b = bindSlot(i, j);
                if (keys && i == kBindMenu) {                    // F1, and it stays F1: the way in that cannot be lost
                    outline(d, b, 0.9, kPaper, 0.18);
                    text(d, 1, j ? "-" : "F1", b.x + b.w * 0.5, cy, 11.5, kDim, 0);
                    continue;
                }
                const int gun = vrMode ? 0 : g_rebindGun;
                const bool waiting = g_captureRow == i && g_captureSlot == j && g_captureDevice == g_device && g_captureGun == gun;
                if (waiting) rect(d, b, kAccent); else outline(d, b, 0.9, kPaper, 0.55);
                const int value = keys ? tc3KeysOf(g_settings, gun)[i][j].load() : bindTable(g_device, gun)[i][j].load();
                text(d, 1, waiting ? (keys ? "PRESS A KEY" : "PRESS A BUTTON") : keys ? keyName(value) : buttonName(g_device, value), b.x + b.w * 0.5, cy, 11.5,
                     waiting ? kInk : value ? kPaper : kDim, 0);
            }
            if (i == hoverRow) { brackets(d, bindBand(i), 7.0, 1.4, kRed); }
        }
    }
    // rows
    for (int i = 0; i < page.count; ++i) {
        const Row& r = page.rows[i];
        const double top = rowTop(i), cy = top + 14.6;
        rect(d, Box{kX + 37.3, top + 29.9, kW - 55.1, 0.5}, kPaper, 0.30);
        text(d, 2, kNumbers[i], kX + 40.0, cy, 12.0, kAccent);
        text(d, 1, r.name, kX + 66.7, cy, 20.0, kPaper);
        const int chosen = rowChosen(r);
        for (int j = 0; j < r.count; ++j) {
            const Box b = segment(i, j, r.count);
            const bool active = j == chosen;
            if (r.swatches) {   // a colour: a bar of it in a box, the chosen one's box bright and thick
                const Tc3Rgb c = tc3CrosshairRgb(j);
                if (active) outline(d, b, 1.8, kPaper); else outline(d, b, 0.9, kPaper, 0.40);
                rect(d, Box{b.x + b.w * 0.2, b.y + b.h * 0.5 - 4.0, b.w * 0.6, 8.0}, Colour{c.r, c.g, c.b});
                continue;
            }
            if (active) rect(d, b, kAccent); else outline(d, b, 0.9, kPaper, 0.55);
            text(d, 1, rowName(r, j), b.x + b.w * 0.5, cy, r.count > 4 ? 13.5 : r.count > 3 && r.enable ? 14.5 : 17.0, active ? kInk : kPaper, 0);
        }
        if (i == hoverRow) {
            brackets(d, rowBand(i), 9.8, 1.8, kRed);
            text(d, 2, "TARGET", kX + 31.1, top - 5.6, 8.0, kRed);
        }
    }
    // the CONTROLS page, the Wii Remote
    if (remoteLines) {
        const int state = std::clamp(tc3WiimoteStatus(), 0, 5);
        const bool good = state == 1, busy = state == 2 || state == 5;
        const double y = remoteTop();                            // (its state is on the line under the device)
        text(d, 2, "A", kX + 40.0, y + 26.0, 10.4, kAccent); text(d, 1, "WITH A MAYFLASH DOLPHINBAR", kX + 52.0, y + 26.0, 14.0, kPaper);
        text(d, 2, "SET THE BAR TO MODE 4 AND SYNC THE REMOTE TO THE BAR. THAT IS ALL:", kX + 52.0, y + 39.0, 10.4, kSteel);
        text(d, 2, "IT CONNECTS BY ITSELF. NO BLUETOOTH, AND NO CONNECT BOX.", kX + 52.0, y + 50.0, 10.4, kSteel);
        text(d, 2, "B", kX + 40.0, y + 66.0, 10.4, kAccent); text(d, 1, "WITH ANY OTHER SENSOR BAR", kX + 52.0, y + 66.0, 14.0, kPaper);
        text(d, 2, "PRESS 1 + 2 ON THE REMOTE, THEN SHOOT CONNECT (WITH THE MOUSE).", kX + 52.0, y + 79.0, 10.4, kSteel);
        text(d, 2, "USES THIS PC'S BLUETOOTH. DO THIS EACH TIME YOU PLAY.", kX + 52.0, y + 90.0, 10.4, kSteel);
        const Box pair = pairBox(), cal = calibrateBox(), reset = resetBox();
        if (busy) rect(d, pair, kAccent); else outline(d, pair, 0.9, kPaper, 0.8);
        text(d, 1, state == 2 ? "SEARCHING" : state == 5 ? "CONNECTING" : "CONNECT (BLUETOOTH)", pair.x + pair.w * 0.5, pair.y + pair.h * 0.5, 14.0, busy ? kInk : kPaper, 0);
        outline(d, cal, 0.9, kPaper, good ? 0.8 : 0.3); text(d, 1, "CALIBRATE AIM", cal.x + cal.w * 0.5, cal.y + cal.h * 0.5, 14.0, good ? kPaper : kDim, 0);
        const bool cal1 = g_settings.wiiCalOn.load() == 1, cal2 = g_settings.wiiCalOn2.load() == 1, calibrated = cal1 || cal2;
        outline(d, reset, 0.9, kPaper, calibrated ? 0.8 : 0.3); text(d, 1, "RESET AIM", reset.x + reset.w * 0.5, reset.y + reset.h * 0.5, 14.0, calibrated ? kPaper : kDim, 0);
        const double z = y + 139.0;
        rect(d, Box{kX + 40.0, z - 3.0, 6.0, 6.0}, calibrated ? kAccent : kDim);
        // with two remotes (or remote 2 calibrated), each one's own
        char both[96];
        const bool two = tc3WiimoteCount() > 1 || cal2;
        std::snprintf(both, sizeof(both), "REMOTE 1 %s  /  REMOTE 2 %s", cal1 ? "CALIBRATED" : "NOT CALIBRATED", cal2 ? "CALIBRATED" : "NOT CALIBRATED");
        text(d, 2, g_calNote == 2 ? "CALIBRATION FAILED: AIM AT EACH TARGET AND TRY AGAIN" : two ? both : calibrated ? "AIM CALIBRATED FOR WHERE YOU STOOD" : "AIM NOT CALIBRATED: THE CROSSHAIR SHOWS WHERE IT POINTS", kX + 52.0, z, 10.4, g_calNote == 2 ? kRed : kPaper);
        text(d, 2, "LIKE THE REAL GUN: CALIBRATE, THEN TURN THE CROSSHAIR OFF ON THE CROSSHAIR PAGE.", kX + 52.0, z + 12.0, 10.4, kSteel);
    }
    // the PLAYERS page
    if (g_page == kPlayersPage) {
        const bool edited = g_seatEdited, two = g_seatWant[1] >= 0;
        for (int player = 0; player < 2; ++player) {
            const double top = rowTop(player), cy = top + 14.6;
            rect(d, Box{kX + 37.3, top + 29.9, kW - 55.1, 0.5}, kPaper, 0.30);
            text(d, 2, kNumbers[player], kX + 40.0, cy, 12.0, kAccent);
            rect(d, Box{kX + 66.7, cy - 4.0, 8.0, 8.0}, gunColour(player));   // the crosshair's colour, a square
            text(d, 1, kTwoGuns ? (player ? "GUN 2" : "GUN 1") : (player ? "PLAYER 2" : "PLAYER 1"), kX + 80.9, cy, 20.0, kPaper);
            int choices[kSeatDevices + 1];
            const bool steps = seatChoices(player, seatHave, choices) > 1;
            const bool changed = g_seatWant[player] != seatLive[player];
            for (int side = 0; side < 2; ++side) {
                const Box b = playerArrow(player, side);
                outline(d, b, 0.9, kPaper, steps ? 0.55 : 0.18);
                text(d, 1, side ? ">" : "<", b.x + b.w * 0.5, cy, 17.0, steps ? kPaper : kDim, 0);
            }
            const Box value = playerValue(player);
            outline(d, value, 0.9, changed ? kAccent : kPaper, changed ? 1.0 : 0.55);
            text(d, 1, seatName(player, g_seatWant[player]), value.x + value.w * 0.5, cy, 15.4, changed ? kAccent : kPaper, 0);
            if (player == hoverRow) { brackets(d, rowBand(player), 9.8, 1.8, kRed); text(d, 2, "TARGET", kX + 31.1, top - 5.6, 8.0, kRed); }
        }
        const Box swap = swapBox(), apply = applyBox();
        const double cy = swap.y + swap.h * 0.5;
        // a saved seat whose device is not here now (the saved mouse by itself is not heard from)
        const auto savedMissing = [&](int coded, int key) {
            const int dev = coded - 1;
            if (dev < 0) return false;
            if (isMouse(dev)) { for (int k = 0; k < g_miceCount; ++k) if (g_mice[k].key == key) return false; return true; }
            return dev < kSeatDevices && !seatHave[dev];
        };
        const bool missingTwo = !edited && !two && savedMissing(g_settings.seatTwo.load(), g_settings.seatTwoKey.load());
        const bool saved = !edited && g_settings.seatOne.load() > 0 && g_seatWant[0] == g_settings.seatOne.load() - 1;
        text(d, 2, edited ? "CHANGES NOT APPLIED YET"
                   : missingTwo ? (kTwoGuns ? "GUN 2 NOT CONNECTED" : "PLAYER 2'S DEVICE NOT CONNECTED")
                   : saved && two ? "SAVED FOR EVERY START"
                   : kTwoGuns ? (two ? "GUN 2: CHOOSE NONE TO PUT IT DOWN" : anyMouse ? "GUN 2: PRESS ITS START, OR CHOOSE IT" : "GUN 2: PRESS START ON IT TO ADD IT")
                   : two ? "PLAYER 2: CHOOSE NONE TO LEAVE" : anyMouse ? "PLAYER 2: PRESS START, OR CHOOSE A DEVICE" : "PLAYER 2: PRESS START TO JOIN",
             kX + 40.0, cy, 10.4, edited ? kAccent : missingTwo ? kRed : saved && two ? kAccent : gunColour(1));
        // the mouse-like devices the game hears, each by its own name, and whose seat it is in (2026-12-06, issue 7)
        if (g_miceCount > 0) {
            const double top = rowTop(3) + 2.0;
            rect(d, Box{kX + 37.3, top - 4.0, kW - 55.1, 0.5}, kPaper, 0.30);
            text(d, 2, "MOUSE-LIKE DEVICES THIS GAME CAN SEE", kX + 40.0, top + 6.0, 8.6, kDim);
            const int shown = std::min(g_miceCount, 4);
            for (int k = 0; k < shown; ++k) {
                const double ry = top + 20.0 + k * 13.6;
                const int dev = kTc3MouseFirst + k;
                const int seat = seatLive[0] == dev ? 0 : seatLive[1] == dev ? 1 : -1;
                if (seat >= 0) rect(d, Box{kX + 41.0, ry - 3.2, 6.4, 6.4}, gunColour(seat));
                text(d, 1, g_mice[k].name, kX + 53.0, ry, 13.0, kPaper);
                text(d, 2, seat < 0 ? "NOT PLAYING" : kTwoGuns ? (seat ? "GUN 2" : "GUN 1") : (seat ? "PLAYER 2" : "PLAYER 1"), kX + kW - 17.8, ry, 9.6, seat < 0 ? kDim : kPaper, 1);
            }
            if (g_miceCount > shown) text(d, 2, "AND MORE", kX + 53.0, top + 20.0 + shown * 13.6, 8.6, kDim);
            const double ny = top + 20.0 + (shown + (g_miceCount > shown ? 1 : 0)) * 13.6 + 2.0;
            text(d, 2, missingTwo ? (kTwoGuns ? "GUN 1 PLAYS ALONE; GUN 2 TAKES ITS SEAT ONCE THE GAME CAN SEE IT" : "PLAYER 1 PLAYS ALONE; PLAYER 2 JOINS ONCE THE GAME CAN SEE THEIR DEVICE")
                       : "APPLY SAVES THE CHOICE: EACH TAKES ITS SEAT AT EVERY START", kX + 40.0, ny, 8.6, kSteel);
        }
        outline(d, swap, 0.9, kPaper, two ? 0.8 : 0.18);
        text(d, 1, "SWAP INPUTS", swap.x + swap.w * 0.5, cy, 16.0, two ? kPaper : kDim, 0);
        if (edited) rect(d, apply, kAccent); else outline(d, apply, 0.9, kPaper, 0.18);
        text(d, 1, "APPLY", apply.x + apply.w * 0.5, cy, 16.0, edited ? kInk : kDim, 0);
    }
    // foot
    outline(d, kClose, 0.9, kPaper, 0.8); text(d, 1, "CLOSE", kClose.x + kClose.w * 0.5, kClose.y + kClose.h * 0.5, 18.0, kPaper, 0);
    rect(d, kQuit, kRed); text(d, 1, quitArmed ? "SHOOT AGAIN" : "QUIT GAME", kQuit.x + kQuit.w * 0.5, kQuit.y + kQuit.h * 0.5, 18.0, kPaper, 0);
    const bool waitingButton = g_captureRow >= 0 && g_captureDevice != 0;
    text(d, 2, keys ? "SHOOT A SLOT, THEN PRESS A KEY" : waitingButton ? (g_captureDevice == 1 ? "PRESS A BUTTON ON THE CONTROLLER" : g_captureDevice == 3 ? "PRESS A BUTTON ON THE VR CONTROLLER" : "PRESS A BUTTON ON THE REMOTE")
               : binds ? "SHOOT A SLOT, THEN PRESS A BUTTON" : "SHOOT TO SELECT", kX + kW - 17.8, kY + kH - 37.0, 10.4, kSteel, 1);
    text(d, 2, keys ? (g_captureRow >= 0 ? "DELETE EMPTIES IT  /  F1 CANCELS" : "TWO PER ACTION  /  DELETE EMPTIES IT")
               : binds ? (g_captureRow >= 0 ? "SHOOT IT AGAIN: EMPTY  /  F1 CANCELS" : "TWO PER ACTION  /  SHOOT AGAIN: EMPTY")
               : g_page == kPlayersPage ? "F1 CLOSE" : "F1 CLOSE  /  ALL CHANGES SAVED", kX + kW - 17.8, kY + kH - 23.0, 10.4, kSteel, 1);
    g_fade = 1.0;
    return hand(d, sharp, dispfb, display, out);
}

bool tc3QuickMenuSharp() { return g_sharp.load(std::memory_order_relaxed) && g_open.load(std::memory_order_relaxed); }

// Called by the PCSX2 bridge on the renderer's thread just before it presents each field (tc3_gs_pcsx2.cpp
// registers it). Draws the latest sheet in the window's own pixels. `newRenderer`: the renderer has been made or
// remade since the last call, so its fonts must be loaded again.
// The 640x448 picture is shown 4:3, so a unit is wider than it is tall on the GS path too; text is sized by the
// unit's width so that it takes the same room in its boxes as the GS text does.
void tc3QuickMenuOverlay(const RrvPcsx2GsBridgeUi* ui, bool newRenderer) {
    static void* fonts[kTc3MenuFaces] = {};
    // The overlay sizes a font by its em, our raster (tc3_menu_font.cpp) by ascent to descent: `fit` is the overlay
    // size that gives glyphs as large as ours at one pixel, measured on a line of text rather than assumed.
    static double fit[kTc3MenuFaces] = {1.0, 1.0, 1.0};
    if (ui->struct_size < offsetof(RrvPcsx2GsBridgeUi, text_width) + sizeof(void*) || !ui->draw_quad || !ui->font_load) return;
    if (newRenderer) {
        const std::string dir = assets() + "\\fonts\\";
        fonts[0] = ui->font_load((dir + "BarlowCondensed\\BarlowCondensed-Light.ttf").c_str());
        fonts[1] = ui->font_load((dir + "BarlowCondensed\\BarlowCondensed-Medium.ttf").c_str());
        fonts[2] = ui->font_load((dir + "ShareTechMono\\ShareTechMono-Regular.ttf").c_str());
        for (int i = 0; i < kTc3MenuFaces; ++i) {
            const Tc3MenuFace& f = tc3MenuFace(i);
            const double theirs = fonts[i] ? ui->text_width(fonts[i], float(f.pixels), "HAMBURGEFONS 0123") : 0.0;
            fit[i] = theirs > 0.0 ? textWidth(f, "HAMBURGEFONS 0123", 1.0) / theirs : 1.0;
        }
        std::fprintf(stderr, "[menu] overlay fonts %s, fit %.3f %.3f %.3f\n", fonts[0] && fonts[1] && fonts[2] ? "loaded" : "MISSING", fit[0], fit[1], fit[2]);
        g_sharp.store(fonts[0] && fonts[1] && fonts[2], std::memory_order_relaxed);
    }
    if (!g_sharp.load(std::memory_order_relaxed)) return;
    static Sheet sheet;
    { std::lock_guard<std::mutex> lock(g_sheetMutex); sheet = g_sheet; }
    if (sheet.items.empty() && !g_open.load(std::memory_order_relaxed) && tc3GunconAutoCalibrating()) sheet = calibrationNotice();
    if (sheet.items.empty()) return;

    const double w = ui->display_width, h = ui->display_height;
    const bool stretched = g_settings.aspect.load() == 1;
    const double picH = stretched ? h : std::fmin(h, w * 0.75), picW = picH * 4.0 / 3.0;
    const double sy = picH / 448.0, sx = picW / 640.0, top = (h - picH) * 0.5;
    const auto colour = [](Colour c, double alpha) { return uint32_t(c.r) | (uint32_t(c.g) << 8) | (uint32_t(c.b) << 16) | (uint32_t(std::lround(std::clamp(alpha, 0.0, 1.0) * 255.0)) << 24); };
    const auto quad = [&](double x0, double y0, double x1, double y1, uint32_t c) {
        const float q[8] = {float(x0), float(y0), float(x1), float(y0), float(x1), float(y1), float(x0), float(y1)};
        ui->draw_quad(q, c);
    };
    for (const Item& it : sheet.items) {
        const double kx = (it.plain && stretched) ? w / 640.0 : sx;
        const auto X = [&](double x) { return w * 0.5 + (x - 320.0) * kx; };
        const auto Y = [&](double y) { return top + y * sy; };
        if (it.kind == 0) {                                      // whole pixels, at least one: hairlines stay crisp
            const double x0 = std::round(X(it.b.x)), y0 = std::round(Y(it.b.y));
            quad(x0, y0, std::fmax(std::round(X(it.b.x + it.b.w)), x0 + 1.0), std::fmax(std::round(Y(it.b.y + it.b.h)), y0 + 1.0), colour(it.c, it.alpha));
        } else {
            const Tc3MenuFace& f = tc3MenuFace(it.face);
            const double ours = it.size * sx;                       // the line height as our raster counts it
            const float pixels = float(ours * fit[it.face]);
            const double width = ui->text_width(fonts[it.face], pixels, it.str);
            const double x = X(it.b.x) - (it.anchor < 0 ? 0.0 : it.anchor == 0 ? width * 0.5 : width);
            const double y = Y(it.b.y) - (f.capTop + f.capHeight * 0.5) * (ours / f.pixels);
            ui->draw_text(fonts[it.face], pixels, float(std::round(x)), float(std::round(y)), colour(it.c, it.alpha), it.str);
        }
    }
    // The pointer: normally the crosshair itself, drawn by its own overlay after this one (tc3_crosshair.cpp). Only
    // a bridge that cannot draw triangles gets this plain one: ring, ticks and dot, dark underneath and red on top.
    if (tc3CrosshairOverlayReady()) return;
    static const double kSizes[4] = {0.75, 1.0, 1.25, 1.5};
    const double k = kSizes[g_settings.size.load() & 3], cx = w * 0.5 + (sheet.px - 320.0) * sx, cy = top + sheet.py * sy;
    for (int layer = 0; layer < 2; ++layer) {
        const uint32_t c = layer ? colour(Colour{255, 40, 40}, 1.0) : colour(kBlack, 0.7);
        const double hw = (layer ? 0.8 : 1.6) * std::sqrt(k) * sy, cap = layer ? 0.0 : 0.6 * sy;
        const double ring = 7.0 * k * sy, t0 = 9.2 * k * sy - cap, t1 = 13.2 * k * sy + cap, dot = (layer ? 0.9 : 1.6) * std::sqrt(k) * sy;
        constexpr int kSteps = 64;
        for (int i = 0; i < kSteps; ++i) {
            const double a0 = i * 6.283185307179586 / kSteps, a1 = (i + 1) * 6.283185307179586 / kSteps;
            const float q[8] = {float(cx + std::cos(a0) * (ring + hw)), float(cy + std::sin(a0) * (ring + hw)), float(cx + std::cos(a1) * (ring + hw)), float(cy + std::sin(a1) * (ring + hw)),
                                float(cx + std::cos(a1) * (ring - hw)), float(cy + std::sin(a1) * (ring - hw)), float(cx + std::cos(a0) * (ring - hw)), float(cy + std::sin(a0) * (ring - hw))};
            ui->draw_quad(q, c);
            if (i % 4 == 0) {                                    // the dot, as a fan of 16
                const double b1 = (i + 4) * 6.283185307179586 / kSteps;
                const float d4[8] = {float(cx), float(cy), float(cx + std::cos(a0) * dot), float(cy + std::sin(a0) * dot), float(cx + std::cos((a0 + b1) * 0.5) * dot), float(cy + std::sin((a0 + b1) * 0.5) * dot),
                                     float(cx + std::cos(b1) * dot), float(cy + std::sin(b1) * dot)};
                ui->draw_quad(d4, c);
            }
        }
        quad(cx + t0, cy - hw, cx + t1, cy + hw, c); quad(cx - t1, cy - hw, cx - t0, cy + hw, c);
        quad(cx - hw, cy + t0, cx + hw, cy + t1, c); quad(cx - hw, cy - t1, cx + hw, cy - t0, c);
    }
}
