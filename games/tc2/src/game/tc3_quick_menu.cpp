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
                    {"pad_swap", &g_settings.padSwapSides, 2},
                    {"wii_cal_on", &g_settings.wiiCalOn, 2}};
const char* const kBindKeys[kTc3Binds] = {"trigger", "action", "start", "select", "up", "down", "left", "right"};
std::once_flag g_loaded;
void loadOnce();
void load() {
    if (FILE* f = std::fopen(kSettingsFile, "r")) {
        char key[64]; int value;
        while (std::fscanf(f, " %63[^= ] = %d", key, &value) == 2)
        {
            for (Field& field : g_fields) if (!std::strcmp(field.key, key) && value >= 0 && value < field.count) field.value->store(value);
            for (int i = 0; i < kTc3Binds; ++i) for (int j = 0; j < 2; ++j) {
                char name[32]; std::snprintf(name, sizeof(name), "bind_%s_%d", kBindKeys[i], j + 1);
                if (!std::strcmp(name, key) && value >= 0 && value < 255) g_settings.bind[i][j].store(value);
                if (i < 6 && j == 0) {
                    std::snprintf(name, sizeof(name), "wii_cal_%d", i);
                    if (!std::strcmp(name, key) && value > -100000000 && value < 100000000) g_settings.wiiCal[i].store(value);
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
    if (const char* v = std::getenv("TC3_PAD_SWAP")) g_settings.padSwapSides = v[0] == '1'; // test runs: the controller's sides swapped
}
void save() {
    if (FILE* f = std::fopen(kSettingsFile, "w")) {
        for (const Field& field : g_fields) std::fprintf(f, "%s = %d\n", field.key, field.value->load());
        for (int i = 0; i < kTc3Binds; ++i) for (int j = 0; j < 2; ++j) std::fprintf(f, "bind_%s_%d = %d\n", kBindKeys[i], j + 1, g_settings.bind[i][j].load());
        for (int i = 0; i < 6; ++i) std::fprintf(f, "wii_cal_%d = %d\n", i, g_settings.wiiCal[i].load());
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
void rect(Sheet& d, const Box& b, Colour c, double alpha = 1.0) { d.items.push_back(Item{0, b, c, alpha, d.plain, 0, 0, 0.0, {}}); }
void text(Sheet& d, int face, const char* str, double x, double cy, double size, Colour c, int anchor = -1, double alpha = 1.0) {
    Item it{1, Box{x, cy, 0, 0}, c, alpha, d.plain, face, anchor, size, {}};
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
const char* const kAspects[] = {"4:3", "16:9"};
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
Row g_gamepad[] = {{"STICK AIM", &g_settings.padAim, 2, kAimModes, kAscending}, {"CURSOR SPEED", &g_settings.padSpeed, 5, kSpeeds, kSix},
                   {"GYRO AIM", &g_settings.padGyro, 2, kOnOff, kOnFirst}, {"GYRO SPEED", &g_settings.padGyroSpeed, 5, kSpeeds, kSix}};
struct Page { const char* name; Row* rows; int count; };
// Four pages (the user, 2026-11-27: AIMING, CONTROLS, GAMEPAD, REMOTE and PLAYERS "all basically do something
// controller related"; no pages inside pages). CROSSHAIR is what AIMING was. PLAYERS: who plays with what (see
// playerArrow below). CONTROLS holds what CONTROLS, GAMEPAD and REMOTE held: its first line is a device, one box
// between two arrows as on PLAYERS, and the lines under it are that device's own and nothing else:
//   the mouse and keyboard: the gun's actions with their two key or button slots (shoot a slot, then press the key
//     or mouse button for it; Delete or Backspace empties it and F1 cancels; a key given to one slot is taken away
//     from any other that had it);
//   the controller (listed while one is connected): which shoulder pair is the trigger (the other pair is the
//     gun's C; the rest of its layout is fixed, tc3PadToGun), how its stick aims and how fast, and its gyroscope;
//   the Wii Remote: its state, how to connect one (the two ways, spelled out: user, 2026-11-15), the aim calibration.
// A device a player holds shows that player's square in the box. The page opens on the device in use.
// Where the game has no second player, only a second gun for the one player (tc3MenuTwoGuns: Crisis Zone), the
// PLAYERS page is GUNS and speaks of GUN 1 and GUN 2 (the user, 2026-11-27).
const bool kTwoGuns = tc3MenuTwoGuns();
// The tabs' order (the user, 2026-11-30): DISPLAY, CONTROLS, GUNS, CROSSHAIR (it was CROSSHAIR, DISPLAY, GUNS, CONTROLS).
Page g_pages[] = {{"DISPLAY", g_display, tc3MenuShotHaze() ? 6 : 5}, {"CONTROLS", nullptr, 0}, {kTwoGuns ? "GUNS" : "PLAYERS", nullptr, 0}, {"CROSSHAIR", g_aiming, 6}};
constexpr int kPageCount = 4, kControlsPage = 1, kPlayersPage = 2;
constexpr double kTabPitch = 100.0, kTabWidth = 96.0;       // four tabs across the sheet
int g_device = 0;                                           // the CONTROLS page's device: 0 the mouse and keyboard, 1 the controller, 2 the Wii Remote
int g_page = 0;
const char* const kBindNames[kTc3Binds] = {"TRIGGER", "ACTION / RELOAD", "START", "SELECT", "D-PAD UP", "D-PAD DOWN", "D-PAD LEFT", "D-PAD RIGHT"};
int g_captureRow = -1, g_captureSlot = 0;                    // the slot waiting for a key, or -1
bool g_captureArmed = false;                                 // every key has been let go since the slot was shot
// The CONTROLS page's lines: line 0 the device, the device's own from line 1.
double lineTop(int line) { return kY + 137.0 + line * 22.6; }
Box lineBand(int line) { return Box{kX + 31.1, lineTop(line) - 0.6, kW - 42.7, 21.6}; }
Box lineSegment(int line, int j, int count) { const double w = kSegments / count; return Box{kX + kW - 17.8 - kSegments + j * w, lineTop(line) + 1.6, w - 2.7, 17.4}; }
constexpr double kDeviceArrow = 20.0;
Box deviceArrow(int side) { return Box{kX + kW - 17.8 - (side ? kDeviceArrow + 2.7 : kSegments), lineTop(0) + 1.6, kDeviceArrow, 17.4}; }
Box deviceValue() { return Box{kX + kW - 17.8 - kSegments + kDeviceArrow + 2.7, lineTop(0) + 1.6, kSegments - 2.0 * (kDeviceArrow + 2.7) - 2.7, 17.4}; }
double bindTop(int i) { return lineTop(i + 1); }
Box bindBand(int i) { return Box{kX + 31.1, bindTop(i) - 0.6, kW - 42.7, 21.6}; }
Box bindSlot(int i, int j) { return Box{kX + kW - 17.8 - kSegments + j * (kSegments / 2), bindTop(i) + 1.6, kSegments / 2 - 2.7, 17.4}; }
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
    if (value) for (int i = 0; i < kTc3Binds; ++i) for (int j = 0; j < 2; ++j) if (g_settings.bind[i][j].load() == value) g_settings.bind[i][j].store(0);
    g_settings.bind[g_captureRow][g_captureSlot].store(value);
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
double remoteTop() { return lineTop(1) + 2.0; }
Box pairBox() { return Box{kX + 37.3, remoteTop() + 104.0, 150.0, 23.0}; }
Box calibrateBox() { return Box{kX + 195.3, remoteTop() + 104.0, 150.0, 23.0}; }
Box resetBox() { return Box{kX + 353.3, remoteTop() + 104.0, 117.8, 23.0}; }
// The PLAYERS page (the user's mock-up, 2026-11-27): a line a player, its device in one box between two arrows that
// step through the devices that are connected and the other player does not have (player 1 also "LAST USED" while
// alone, player 2 "NONE" = not playing, which is how they leave); SWAP INPUTS exchanges the two; nothing changes
// until APPLY is shot. A second device still joins at once by pressing its Start (tc3_guncon.cpp).
// A choice: -1 player 1's "last used" / player 2's "none", 0 the mouse and keyboard, 1 the controller, 2 the Wii Remote.
// The crosshairs' colours, as set on the CROSSHAIR page.
Colour gunColour(int gun) { const Tc3Rgb c = tc3CrosshairRgb(g_settings.colour[gun & 1].load()); return Colour{c.r, c.g, c.b}; }
constexpr double kPicker = 212.0, kArrow = 24.0;
int g_seatWant[2] = {-1, -1};
bool g_seatEdited = false;                                   // the page shows choices not applied yet
Box playerArrow(int player, int side) { return Box{kX + kW - 17.8 - (side ? kArrow : kPicker), rowTop(player) + 3.6, kArrow, 22.0}; }
Box playerValue(int player) { return Box{kX + kW - 17.8 - kPicker + kArrow + 2.7, rowTop(player) + 3.6, kPicker - 2.0 * (kArrow + 2.7), 22.0}; }
Box swapBox() { return Box{kX + kW - 17.8 - kPicker, rowTop(2) + 5.0, 122.0, 22.0}; }
Box applyBox() { return Box{kX + kW - 17.8 - kPicker + 124.7, rowTop(2) + 5.0, kPicker - 124.7, 22.0}; }
const char* seatName(int player, int choice) {
    static const char* const kNames[3] = {"MOUSE AND KEYBOARD", "CONTROLLER", "WII REMOTE"};
    return choice < 0 ? (player ? "NONE" : "LAST USED") : kNames[choice % 3];
}
// The choices a player's arrows step through, given what is connected and what the other has chosen.
int seatChoices(int player, const bool have[3], int out[4]) {
    int n = 0, devices = 0;
    for (int d = 0; d < 3; ++d) devices += have[d] ? 1 : 0;
    if (player == 1 || g_seatWant[1] < 0) out[n++] = -1;
    if (player == 1 && devices < 2) return n;                // a second player needs a second device
    for (int d = 0; d < 3; ++d) if (have[d] && d != g_seatWant[1 - player]) out[n++] = d;
    return n;
}
// Keeps the two choices possible: a device that went away is dropped, and with a second player the first has a
// device of their own.
void seatSettle(const bool have[3]) {
    int& one = g_seatWant[0]; int& two = g_seatWant[1];
    if (two >= 0 && !have[two]) two = -1;
    if (two < 0) { if (one >= 0 && !have[one]) one = -1; return; }
    if (one < 0 || !have[one] || one == two) {
        one = -1;
        for (int d = 0; d < 3 && one < 0; ++d) if (have[d] && d != two) one = d;
        if (one < 0) two = -1;                               // nothing left for the first player: nobody joins
    }
}

// The Wii Remote's aim calibration (user, 2026-11-15: so that the crosshair can be switched off and the remote
// aimed at the screen like the real gun). Four targets come up one at a time, 12% in from the picture's corners;
// the player aims at each by eye (the crosshair is hidden) and presses B, and the remote's raw pointer (p, q) is
// noted. The picture position is then fitted as u = c0 + c1 p + c2 q, v = c3 + c4 p + c5 q by least squares over
// the four shots, which takes in where the sensor bar sits, how far away the player is and any tilt, for the
// spot they stood on. Kept in the settings (wii_cal_*). A fit that makes no sense (the shots not spread out, a
// scale beyond anything real) is thrown away.
constexpr double kTargets[4][2] = {{0.12, 0.12}, {0.88, 0.12}, {0.88, 0.88}, {0.12, 0.88}};
int g_cal = -1;                                              // the target being shot, or -1
bool g_calB = true;                                          // B as it was a field ago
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
    for (int i = 0; i < 6; ++i) g_settings.wiiCal[i].store(static_cast<int>(std::lround(c[i] * 1e6)));
    g_settings.wiiCalOn = 1;
    std::fprintf(stderr, "[menu] Wii Remote calibrated: u = %.3f %+.3f p %+.3f q, v = %.3f %+.3f p %+.3f q\n", c[0], c[1], c[2], c[3], c[4], c[5]); std::fflush(stderr);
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
        if (const char* v = std::getenv("TC3_MENU_DEVICE")) g_device = std::clamp(std::atoi(v), 0, 2);            // test: CONTROLS on that device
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
    const bool f1 = (front && (GetAsyncKeyState(VK_F1) & 0x8000) != 0) || tc3GunconPadMenu();
    const bool fire = (front && (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0) || tc3GunconPadFire();
    const bool f1Pressed = f1 && !f1Before;
    bool shot = fire && !fireBefore;
    f1Before = f1; fireBefore = fire;
    if (f1Pressed && g_cal >= 0) { g_cal = -1; beep(); }
    else if (f1Pressed && g_captureRow >= 0) { g_captureRow = -1; beep(); }
    else if (f1Pressed) {
        g_open = !g_open.load(); beep();
        if (!g_open) save(); else g_device = std::clamp(tc3GunconSource(), 0, 2);   // CONTROLS opens on the device in use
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
        Tc3Wiimote remote{};
        const bool have = tc3WiimoteRead(remote);
        const bool b = have && (remote.buttons & kWiiB) != 0, pressed = b && !g_calB;
        g_calB = b;
        if (!have && !held) g_cal = -1;                          // the remote went away
        else if (pressed && !remote.pointing) g_calNote = 1;
        else if (pressed) {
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
        text(d, 2, kStep[g_cal], 320.0, 188.0, 10.4, kAccent, 0);
        text(d, 1, "AIM THE REMOTE AT THE TARGET AND PRESS B", 320.0, 208.0, 20.0, kPaper, 0);
        text(d, 2, "STAND OR SIT WHERE YOU WILL PLAY  /  F1 CANCELS", 320.0, 232.0, 10.4, kSteel, 0);
        if (g_calNote == 1) text(d, 2, "THE REMOTE CANNOT SEE THE SENSOR BAR: POINT IT AT THE SCREEN", 320.0, 252.0, 10.4, kRed, 0);
        return hand(d, sharp, dispfb, display, out);
    }

    // The PLAYERS page's choices follow what is so (a device joining with its Start, one going away) until the
    // player changes one; then they wait for APPLY.
    int seatLive[2] = {-1, -1};
    tc3SeatsGet(seatLive[0], seatLive[1]);
    const bool seatHave[3] = {true, tc3GunconPadConnected(), tc3WiimoteStatus() == 1};
    if (!g_seatEdited || g_page != kPlayersPage) { g_seatWant[0] = seatLive[0]; g_seatWant[1] = seatLive[1]; g_seatEdited = false; }
    seatSettle(seatHave);
    if (g_seatWant[0] == seatLive[0] && g_seatWant[1] == seatLive[1]) g_seatEdited = false;

    // What the pointer is on, and what a shot there does.
    int hoverRow = -1;
    Page& page = g_pages[g_page];
    const bool twoPlayers = seatLive[1] >= 0;
    // CONTROLS: the devices its arrows step through, and which one's lines are up.
    if (g_captureRow >= 0) g_device = 0;                         // a key slot is waiting: the keyboard's lines stay
    if (g_device == 1 && !seatHave[1]) g_device = 0;             // the controller went away
    const bool controls = g_page == kControlsPage;
    const bool binds = controls && g_device == 0, padLines = controls && g_device == 1, remoteLines = controls && g_device == 2;
    // the controller's lines under the device: the trigger pair, then the four settings (g_gamepad)
    constexpr int kPadLines = 5;
    if (binds) { for (int i = 0; i < kTc3Binds; ++i) if (aimed && inside(bindBand(i), px, py)) hoverRow = i; }
    if (padLines) { for (int i = 0; i < kPadLines; ++i) if (aimed && inside(lineBand(i + 1), px, py)) hoverRow = i; }
    for (int i = 0; i < page.count; ++i) if (aimed && inside(rowBand(i), px, py)) hoverRow = i;
    if (g_page == kPlayersPage) for (int i = 0; i < 2; ++i) if (aimed && inside(rowBand(i), px, py)) hoverRow = i;
    bool captured = false;
    if (g_captureRow >= 0) { captured = captureKey(); if (captured) { save(); beep(); } }
    if (shot && aimed && g_captureRow < 0 && !captured) {
        bool hit = false;
        if (controls)
            for (int side = 0; side < 2 && !hit; ++side)
                if (inside(deviceArrow(side), px, py)) {
                    const int list[3] = {0, seatHave[1] ? 1 : 2, 2}, n = seatHave[1] ? 3 : 2;
                    int at = 0;
                    for (int k = 0; k < n; ++k) if (list[k] == g_device) at = k;
                    g_device = list[(at + (side ? 1 : n - 1)) % n];
                    hit = true;
                }
        if (binds)
            for (int i = 0; i < kTc3Binds && !hit; ++i)
                for (int j = 0; j < 2 && !hit; ++j)
                    if (inside(bindSlot(i, j), px, py)) { g_captureRow = i; g_captureSlot = j; g_captureArmed = false; hit = true; }
        if (padLines && !hit) {
            for (int j = 0; j < 2 && !hit; ++j)
                if (inside(lineSegment(1, j, 2), px, py)) { g_settings.padSwapSides.store(j); hit = true; }
            for (int i = 0; i < 4 && !hit; ++i)
                for (int j = 0; j < g_gamepad[i].count && !hit; ++j)
                    if (inside(lineSegment(i + 2, j, g_gamepad[i].count), px, py)) {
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
                if (tc3WiimoteStatus() == 1) { g_cal = 0; g_calB = true; g_calNote = 0; }   // B may be what shot the box: it must be let go first
            } else if (inside(resetBox(), px, py)) { g_settings.wiiCalOn = 0; g_calNote = 0; save(); hit = true; }
        }
        if (!hit && g_page == kPlayersPage) {
            for (int player = 0; player < 2 && !hit; ++player)
                for (int side = 0; side < 2 && !hit; ++side)
                    if (inside(playerArrow(player, side), px, py)) {
                        int choices[4];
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
        for (int i = 0; i < kPageCount && !hit; ++i)
            if (inside(Box{kX + 37.3 + i * kTabPitch, kY + 104.9, kTabWidth, 23.1}, px, py)) { g_page = i; hit = true; }
        if (!hit && inside(kClose, px, py)) { g_open = false; save(); hit = true; }
        if (!hit && inside(kQuit, px, py)) {
            hit = true;
            if (quitArmed) PostMessageA(GetForegroundWindow(), WM_CLOSE, 0, 0); else g_quitArmed = now;
        }
        if (hit) beep();
        if (!g_open) { publish(Sheet{}); return false; }
    }

    Sheet d;
    d.px = px; d.py = py;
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
    static const char* const kSystems[kPageCount] = {"SYS-01 / DISPLAY", "SYS-02 / CONTROLS", kTwoGuns ? "SYS-03 / GUNS" : "SYS-03 / PLAYERS", "SYS-04 / CROSSHAIR"};
    text(d, 2, kSystems[g_page], kX + kW - 17.8, kY + 16.0, 10.4, kSteel, 1);
    text(d, 0, "quick menu", kX + 35.6, kY + 62.0, 58.0, kPaper);
    rect(d, Box{kX + 37.3, kY + 91.6, kW - 55.1, 0.9}, kPaper, 0.55);
    rect(d, Box{kX + 37.3, kY + 91.6, 93.3, 3.6}, kAccent);
    // pages
    static const char* const kNumbers[9] = {"01", "02", "03", "04", "05", "06", "07", "08", "09"};
    for (int i = 0; i < kPageCount; ++i) {
        const double tx = kX + 37.3 + i * kTabPitch, cy = kY + 116.4;
        const bool current = i == g_page;
        if (current) rect(d, Box{tx, kY + 104.9, kTabWidth, 23.1}, kAccent);
        text(d, 2, kNumbers[i], tx + 4.5, cy, 11.0, current ? kInk : kPaper);
        text(d, 1, g_pages[i].name, tx + 20.5, cy, 18.0, current ? kInk : kPaper);
    }
    // the CONTROLS page: the device line
    if (controls) {
        static const char* const kDevices[3] = {"MOUSE AND KEYBOARD", "CONTROLLER", "WII REMOTE"};
        const double cy = lineTop(0) + 10.3;
        rect(d, Box{kX + 37.3, lineTop(0) + 20.8, kW - 55.1, 0.5}, kPaper, 0.30);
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
        const int holder = seatLive[1] == g_device ? 1 : (seatLive[0] == g_device || (seatLive[0] < 0 && !twoPlayers && tc3GunconSource() == g_device)) ? 0 : -1;
        if (holder >= 0) rect(d, Box{value.x + 7.0, cy - 3.2, 6.4, 6.4}, gunColour(holder));
        text(d, 1, kDevices[g_device], value.x + value.w * 0.5 + (holder >= 0 ? 4.0 : 0.0), cy, 12.5, kPaper, 0);
    }
    // the CONTROLS page, the controller: the trigger pair, then how its stick and gyroscope aim
    if (padLines) {
        const bool gyro = tc3GunconPadGyro();
        const int trigger = g_settings.padSwapSides.load() == 1 ? 1 : 0;
        for (int i = 0; i < kPadLines; ++i) {
            const double top = lineTop(i + 1), cy = top + 10.3;
            rect(d, Box{kX + 37.3, top + 20.8, kW - 55.1, 0.5}, kPaper, 0.30);
            text(d, 2, kNumbers[i + 1], kX + 40.0, cy, 10.4, kAccent);
            if (i == 0) {
                static const char* const kPairs[2] = {"RB / RT", "LB / LT"};
                text(d, 1, "TRIGGER BUTTONS", kX + 66.7, cy, 16.0, kPaper);
                for (int j = 0; j < 2; ++j) {
                    const Box b = lineSegment(1, j, 2);
                    if (j == trigger) rect(d, b, kAccent); else outline(d, b, 0.9, kPaper, 0.55);
                    text(d, 1, kPairs[j], b.x + b.w * 0.5, cy, 12.5, j == trigger ? kInk : kPaper, 0);
                }
            } else {
                const Row& r = g_gamepad[i - 1];
                const bool forced = i == 1 && twoPlayers;        // STICK AIM with two players: free, snap out of reach
                const bool faint = i >= 3 && !gyro;              // no gyroscope in this controller
                const int value = forced ? 1 : r.value->load();
                text(d, 1, r.name, kX + 66.7, cy, 16.0, faint ? kDim : kPaper);
                for (int j = 0; j < r.count; ++j) {
                    const Box b = lineSegment(i + 1, j, r.count);
                    const bool active = r.order[j] == value, out = forced && !active;
                    if (active) rect(d, b, kAccent, faint ? 0.45 : 1.0); else outline(d, b, 0.9, kPaper, out || faint ? 0.18 : 0.55);
                    text(d, 1, r.names[r.order[j]], b.x + b.w * 0.5, cy, 12.5, active ? kInk : out || faint ? kDim : kPaper, 0);
                }
            }
            if (i == hoverRow) { brackets(d, lineBand(i + 1), 8.0, 1.6, kRed); }
        }
        const double y = lineTop(kPadLines + 1) + 10.0;
        if (twoPlayers) text(d, 2, kTwoGuns ? "TWO GUNS: THE STICK AIMS FREE" : "TWO PLAYERS: THE STICK AIMS FREE", kX + 40.0, y, 10.4, gunColour(1));
        else text(d, 2, gyro ? "THIS CONTROLLER HAS A GYROSCOPE" : "THIS CONTROLLER HAS NO GYROSCOPE", kX + 40.0, y, 10.4, kSteel);
        text(d, 2, "X Y  GUN A     A B  GUN B     START  START     BACK  SELECT     D-PAD  D-PAD", kX + 40.0, y + 14.0, 10.4, kSteel);
        text(d, 2, "BACK + START", kX + 40.0, y + 28.0, 10.4, kAccent); text(d, 2, "QUICK MENU", kX + 118.0, y + 28.0, 10.4, kSteel);
        text(d, 2, "R3", kX + 200.0, y + 28.0, 10.4, kAccent); text(d, 2, "CENTRE CROSSHAIR (GYRO)", kX + 222.0, y + 28.0, 10.4, kSteel);
    }
    // the CONTROLS page, the mouse and keyboard: an action a line, two slots each
    if (binds) {
        for (int i = 0; i < kTc3Binds; ++i) {
            const double top = bindTop(i), cy = top + 10.3;
            rect(d, Box{kX + 37.3, top + 20.8, kW - 55.1, 0.5}, kPaper, 0.30);
            text(d, 2, kNumbers[i + 1], kX + 40.0, cy, 10.4, kAccent);
            text(d, 1, kBindNames[i], kX + 66.7, cy, 16.0, kPaper);
            for (int j = 0; j < 2; ++j) {
                const Box b = bindSlot(i, j);
                const bool waiting = g_captureRow == i && g_captureSlot == j;
                if (waiting) rect(d, b, kAccent); else outline(d, b, 0.9, kPaper, 0.55);
                const int vk = g_settings.bind[i][j].load();
                text(d, 1, waiting ? "PRESS A KEY" : keyName(vk), b.x + b.w * 0.5, cy, 12.5, waiting ? kInk : vk ? kPaper : kDim, 0);
            }
            if (i == hoverRow) { brackets(d, bindBand(i), 8.0, 1.6, kRed); }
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
        const int state = std::clamp(tc3WiimoteStatus(), 0, 5), via = tc3WiimoteVia();
        static const char* const kState[6] = {"NO WII REMOTE", "WII REMOTE CONNECTED", "SEARCHING: PRESS 1 + 2 ON THE REMOTE NOW", "NO REMOTE FOUND", "THIS PC HAS NO BLUETOOTH", "FOUND: CONNECTING"};
        const bool good = state == 1, busy = state == 2 || state == 5;
        const double y = remoteTop();
        rect(d, Box{kX + 40.0, y + 3.0, 6.0, 6.0}, good ? kAccent : busy ? kPaper : kRed);
        text(d, 2, good ? (via == 2 ? "WII REMOTE CONNECTED  /  BLUETOOTH" : "WII REMOTE CONNECTED  /  DOLPHINBAR") : kState[state], kX + 52.0, y + 6.0, 10.4, good || busy ? kPaper : kRed);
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
        const bool calibrated = g_settings.wiiCalOn.load() == 1;
        outline(d, reset, 0.9, kPaper, calibrated ? 0.8 : 0.3); text(d, 1, "RESET AIM", reset.x + reset.w * 0.5, reset.y + reset.h * 0.5, 14.0, calibrated ? kPaper : kDim, 0);
        const double z = y + 139.0;
        rect(d, Box{kX + 40.0, z - 3.0, 6.0, 6.0}, calibrated ? kAccent : kDim);
        text(d, 2, g_calNote == 2 ? "CALIBRATION FAILED: AIM AT EACH TARGET AND TRY AGAIN" : calibrated ? "AIM CALIBRATED FOR WHERE YOU STOOD" : "AIM NOT CALIBRATED: THE CROSSHAIR SHOWS WHERE IT POINTS", kX + 52.0, z, 10.4, g_calNote == 2 ? kRed : kPaper);
        text(d, 2, "LIKE THE REAL GUN: CALIBRATE, THEN TURN THE CROSSHAIR OFF ON THE CROSSHAIR PAGE.", kX + 52.0, z + 12.0, 10.4, kSteel);
        text(d, 2, "B  TRIGGER    A 1 2  GUN A B C    +  START    -  SELECT    HOME  THIS MENU", kX + 40.0, z + 25.0, 10.4, kSteel);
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
            int choices[4];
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
        text(d, 2, edited ? "CHANGES NOT APPLIED YET"
                   : kTwoGuns ? (two ? "GUN 2: CHOOSE NONE TO PUT IT DOWN" : "GUN 2: PRESS START ON IT TO ADD IT")
                   : two ? "PLAYER 2: CHOOSE NONE TO LEAVE" : "PLAYER 2: PRESS START TO JOIN",
             kX + 40.0, cy, 10.4, edited ? kAccent : gunColour(1));
        outline(d, swap, 0.9, kPaper, two ? 0.8 : 0.18);
        text(d, 1, "SWAP INPUTS", swap.x + swap.w * 0.5, cy, 16.0, two ? kPaper : kDim, 0);
        if (edited) rect(d, apply, kAccent); else outline(d, apply, 0.9, kPaper, 0.18);
        text(d, 1, "APPLY", apply.x + apply.w * 0.5, cy, 16.0, edited ? kInk : kDim, 0);
    }
    // foot
    outline(d, kClose, 0.9, kPaper, 0.8); text(d, 1, "CLOSE", kClose.x + kClose.w * 0.5, kClose.y + kClose.h * 0.5, 18.0, kPaper, 0);
    rect(d, kQuit, kRed); text(d, 1, quitArmed ? "SHOOT AGAIN" : "QUIT GAME", kQuit.x + kQuit.w * 0.5, kQuit.y + kQuit.h * 0.5, 18.0, kPaper, 0);
    text(d, 2, binds ? "SHOOT A SLOT, THEN PRESS A KEY" : "SHOOT TO SELECT", kX + kW - 17.8, kY + kH - 37.0, 10.4, kSteel, 1);
    text(d, 2, binds ? "DELETE EMPTIES IT  /  F1 CANCELS" : g_page == kPlayersPage ? "F1 CLOSE" : "F1 CLOSE  /  ALL CHANGES SAVED", kX + kW - 17.8, kY + kH - 23.0, 10.4,
         kSteel, 1);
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
