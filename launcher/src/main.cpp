// Crisis Launcher: one front end for the three light-gun ports (Time Crisis II, Time Crisis 3, Crisis Zone).
// Layout: the "Vertical tabs" artboard the user chose on 2026-11-26 (the Quick Menu's palette and fonts), drawn on a
// 1280x800 sheet scaled to the window. Each game is a folder holding that game's kit (tools\make_kit.ps1 in its
// port): games\<id> beside the exe, or the folder named for it in launcher.ini (<id>=<folder>, development).
//
// Working: each game's state from disk; a disc image dropped on the window or chosen; INSTALL (the kit's own
// tools\install_from_disc.py, its progress lines drawn as the bar; CANCEL ends it); PLAY (the kit's
// config\launch.txt: the exe, the game's executable and the environment, written by the port's own run script);
// OPEN FOLDER; the shader step after a build (the game in its prepare mode). SCAN A FOLDER (images are recognised by
// their contents, disc.cpp); ADD TO STEAM (steam.cpp). The controller: up / down or LB / RB change game, A is the game's main action, B cancels
// an install (pad.cpp); it does not yet reach every button.
//
// Test switches (each takes one value):
//   --select <id>             start on that game (tc2, tc3, cz)
//   --state <id>=<state>[,..] show a game in a state whatever is on disk: new, building:<percent>,
//                             shaders:<percent> (the build done, the shader step that far), ready
//   --install <id>=<image>    start that game's install at once
//   --play <id>               start that game at once
//   --quit-after <what>       install: quit when no install is running any more; play: quit when the game has ended
//   --full <n>                switch to full screen and back <n> times, 40 frames apart (1: stays full screen)
//   --run <id>                (not a test: what a Steam shortcut uses) start that game with no launcher window
//   --run-vr <id>             the same, in a headset (PLAY IN VR)
//   --steam-add <id|launcher> add that shortcut to Steam with no window (LAUNCHER_STEAM_DIR: another folder)
//   --desktop-add <id>        write that game's desktop shortcut with no window (LAUNCHER_DESKTOP_DIR: another folder)
//   --offer <file>            hand the launcher a disc image or a save, as a drop would
//   --answer <yes|no>         answer the panel's question (REPLACE YOUR SAVE?) a few frames in
//   --scan <folder>           look through a folder for the games' images, as SCAN A FOLDER would
//   --shot <file.png>         save a picture of the launcher's own drawing (no other program's overlay) and quit ...
//   --shot-after <seconds>    ... this long after the start (default: after a few frames)
#include "raylib.h"
#include "proc.h"
#include "pad.h"
#include "disc.h"
#include "steam.h"
#include "save.h"
#include "update.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace {
constexpr float kW = 1280.0f, kH = 800.0f;
// The window shows the sheet alone (the user, 2026-11-30: no dark border round it): the drawing keeps the mock-up's
// 1280x800 coordinates and the window is this part of them.
constexpr float kSheetX = 48.0f, kSheetY = 32.0f, kSheetW = 1184.0f, kSheetH = 739.0f;   // 12 taller than the mock-up: room under the foot's buttons (the user, 2026-12-01)
// The sheet always fills the window (2026-11-30: at full screen a margin came back round it): the window's size in
// the mock-up's units. Wider than the mock-up, the chosen game's side grows; taller, the space above the buttons.
float g_sheetW = kSheetW, g_sheetH = kSheetH;
bool g_fullScreen = false;
constexpr Color kGround{0x07, 0x08, 0x0A, 255}, kInk{0x0D, 0x0E, 0x11, 255}, kPaper{0xF0, 0xED, 0xE4, 255},
    kSteel{0x7F, 0xA6, 0xB8, 255}, kDim{0x8A, 0x8F, 0x98, 255}, kRed{0xE6, 0x25, 0x2A, 255};
Color paper(float a) { return Color{kPaper.r, kPaper.g, kPaper.b, static_cast<unsigned char>(std::lround(a * 255.0f))}; }

enum class State { New, Building, Ready };
struct Game {
    const char* id; const char* name; const char* full; Color accent; const char* serial; const char* media;
    const char* files; int pipelines;
    const char* boot = "";                 // the disc's boot file (its SYSTEM.CNF): how an image is recognised
    fs::path folder; State state = State::New; int percent = 0; std::string disc;
    bool kit = false;                      // the game's kit is there (the folder holds the installer)
    bool shadersBuilt = false;             // the renderer's cache exists: the game has been started once
    bool vr = false;                       // PLAY IN VR is offered (vrOffered)
    bool outdated = false;                 // installed for an older program: to be built from the disc again (readState)
    Run* install = nullptr; Run* play = nullptr; Run* prepare = nullptr;   // the build, the game, the shader step
    int shadersDone = 0, shadersTotal = 0;
    int step = 0; std::string stepText;    // the installer's step now
    std::string message;                   // why the last install or start failed
    std::string note;                      // something done, to tell the player (Add to Steam)
    std::chrono::steady_clock::time_point playStarted;   // when PLAY last started it (pollPlay)
    std::string playLog;                   // where that start's log is, for the message
    std::ofstream log;
};
// The numbers of source files are each port's generated code (2026-11-26); the pipeline counts are read from the
// kit's own list.
Game g_games[] = {
    {"tc2", "TIME CRISIS II", "TIME CRISIS II", Color{0xF2, 0xB7, 0x05, 255}, "SLUS-20219", "CD \xC2\xB7 BIN/CUE", "10,205", 0, "SLUS_202.19"},
    {"tc3", "TIME CRISIS 3", "TIME CRISIS 3", Color{0x1F, 0xC2, 0xC2, 255}, "SLUS-20645", "DVD \xC2\xB7 ISO", "6,528", 0, "SLUS_206.45"},
    {"cz", "CRISIS ZONE", "TIME CRISIS: CRISIS ZONE", Color{0xA9, 0xB4, 0xC2, 255}, "SLUS-20927", "DVD \xC2\xB7 ISO", "4,309", 0, "SLUS_209.27"}};
constexpr int kGames = 3;
int g_selected = 0;

// ---- the sheet's scale and fonts -------------------------------------------------------------------------------
float g_scale = 1.0f, g_ox = 0.0f, g_oy = 0.0f;
enum Face { kLight, kMedium, kMono };
const char* const kFaceFiles[] = {"assets/fonts/BarlowCondensed/BarlowCondensed-Light.ttf",
                                  "assets/fonts/BarlowCondensed/BarlowCondensed-Medium.ttf",
                                  "assets/fonts/ShareTechMono/ShareTechMono-Regular.ttf"};
// Small text (the user, 2026-11-30: at the window's default size the small labels were aliased and hard to read):
//   - every glyph is rasterised at three times the size it is drawn at and brought down through mipmaps, which is
//     smoother than the rasteriser's own edges at 11 to 15 pixels;
//   - the labels' face (Share Tech Mono, one weight only; the user kept it over four other faces) is drawn 1.5
//     units larger than the mock-up's sizes, twice, half a pixel apart, and in brighter tones.
struct Sized { Font font; float px; };          // a font and the pixel size it is drawn at
std::map<std::pair<int, int>, Sized> g_fonts;   // (face, pixel size drawn) -> the font, rasterised larger
std::string g_base;
constexpr float kMonoBigger = 1.5f;
Sized& font(Face face, float size) {
    if (face == kMono) size += kMonoBigger;
    const int px = std::max(6, static_cast<int>(std::lround(size * g_scale)));
    const auto key = std::make_pair(static_cast<int>(face), px);
    if (auto it = g_fonts.find(key); it != g_fonts.end()) return it->second;
    std::vector<int> points;
    for (int c = 32; c < 127; ++c) points.push_back(c);
    points.push_back(0xB7);                                  // the middle dot
    const int super = px < 40 ? 3 : 1;                       // the title is large enough as it is
    // LAUNCHER_LABEL_FONT=<font file> (test): another face for the small labels, for a comparison
    const char* other = face == kMono ? std::getenv("LAUNCHER_LABEL_FONT") : nullptr;
    Font f = LoadFontEx(other && *other ? other : (g_base + kFaceFiles[face]).c_str(), px * super, points.data(), static_cast<int>(points.size()));
    if (super > 1) { GenTextureMipmaps(&f.texture); SetTextureFilter(f.texture, TEXTURE_FILTER_TRILINEAR); }
    else SetTextureFilter(f.texture, TEXTURE_FILTER_BILINEAR);
    return g_fonts.emplace(key, Sized{f, static_cast<float>(px)}).first->second;
}
float textWidth(Face face, const std::string& s, float size, float spacing = 0.0f) {
    Sized& f = font(face, size);
    return MeasureTextEx(f.font, s.c_str(), f.px, spacing * g_scale).x / g_scale;
}
// anchor: 0 left, 1 right, 2 centre. y is the top of the line.
void text(Face face, const std::string& s, float x, float y, float size, Color c, float spacing = 0.0f, int anchor = 0) {
    Sized& f = font(face, size);
    const float w = MeasureTextEx(f.font, s.c_str(), f.px, spacing * g_scale).x;
    float px = g_ox + x * g_scale;
    if (anchor == 1) px -= w; else if (anchor == 2) px -= w * 0.5f;
    const Vector2 at{std::round(px), std::round(g_oy + (y - (face == kMono ? kMonoBigger * 0.5f : 0.0f)) * g_scale)};
    if (face == kMono) {
        // the labels' two quiet tones, brighter (the user, 2026-11-30); the same tones elsewhere (greyed headings,
        // buttons that do nothing yet) stay as they are
        if (c.r == kDim.r && c.g == kDim.g && c.b == kDim.b) c = Color{0xB6, 0xBA, 0xC1, c.a};
        else if (c.r == kSteel.r && c.g == kSteel.g && c.b == kSteel.b) c = Color{0xA8, 0xCB, 0xDB, c.a};
    }
    DrawTextEx(f.font, s.c_str(), at, f.px, spacing * g_scale, c);
    // a little thickening: once more, half a pixel along (two more, out to 0.9, read as blur: taken out)
    if (face == kMono) DrawTextEx(f.font, s.c_str(), Vector2{at.x + 0.5f, at.y}, f.px, spacing * g_scale, c);
}
void box(float x, float y, float w, float h, Color c) {
    const float x0 = std::round(g_ox + x * g_scale), y0 = std::round(g_oy + y * g_scale);
    const float x1 = std::round(g_ox + (x + w) * g_scale), y1 = std::round(g_oy + (y + h) * g_scale);
    DrawRectangle(static_cast<int>(x0), static_cast<int>(y0), std::max(1, static_cast<int>(x1 - x0)), std::max(1, static_cast<int>(y1 - y0)), c);
}
void frame(float x, float y, float w, float h, Color c, float t = 1.0f) {
    box(x, y, w, t, c); box(x, y + h - t, w, t, c); box(x, y, t, h, c); box(x + w - t, y, t, h, c);
}
void line(float xa, float ya, float xb, float yb, Color c, float thick = 1.5f) {
    DrawLineEx(Vector2{g_ox + xa * g_scale, g_oy + ya * g_scale}, Vector2{g_ox + xb * g_scale, g_oy + yb * g_scale}, std::max(1.0f, thick * g_scale), c);
}
// The program icon's crosshair (tools\icon.py, design G4; the user, 2026-11-30: "work that crosshair graphic into the
// launcher itself"): a ring with two long lines through it, turned 22 degrees, and the red dot. Its proportions are
// the icon's (ring radius r, ring 0.20 r thick, lines 0.15 r, dot 0.25 r); the lines run `reach` from the centre and
// are cut at the band y0..y1.
// `east`: how far the arm that points up and to the right runs (the user, 2026-11-30: out to the top of the window).
void sight(float cx, float cy, float r, float reach, float east, float y0, float y1, Color ring, Color dot) {
    const float a = -22.0f * 3.14159265f / 180.0f, ux = std::cos(a), uy = std::sin(a);
    BeginScissorMode(0, static_cast<int>(g_oy + y0 * g_scale), GetScreenWidth(), static_cast<int>((y1 - y0) * g_scale));
    line(cx - ux * reach, cy - uy * reach, cx + ux * east, cy + uy * east, ring, r * 0.15f);
    line(cx + uy * reach, cy - ux * reach, cx - uy * reach, cy + ux * reach, ring, r * 0.15f);
    const Vector2 at{g_ox + cx * g_scale, g_oy + cy * g_scale};
    DrawRing(at, (r - r * 0.10f) * g_scale, (r + r * 0.10f) * g_scale, 0.0f, 360.0f, 96, ring);
    if (dot.a) DrawCircleV(at, r * 0.18f * g_scale, dot);   // a little smaller than the icon's 0.25 r (the user, 2026-11-30)
    EndScissorMode();
}
bool g_mouseOff = false;
// CHECK FOR UPDATES' box in the banner (x, y, w, h; x and w set as it is drawn): the window is not moved from there
float g_updateBox[4] = {0.0f, 121.0f, 0.0f, 25.0f};
constexpr float kVersionY = 125.0f;       // while the panel is up, what lies under it does not see the mouse (draw())
bool mouseIn(float x, float y, float w, float h) {
    if (g_mouseOff) return false;
    const Vector2 m = GetMousePosition();
    const float mx = (m.x - g_ox) / g_scale, my = (m.y - g_oy) / g_scale;
    return mx >= x && mx < x + w && my >= y && my < y + h;
}
// A button: outlined (fill alpha 0) or filled. Returns whether it was clicked. Every button has the same text size,
// padding and height (the user, 2026-11-30: the mock-up's five sizes read as uneven); what sets the main action
// apart is its fill.
constexpr float kButtonText = 24.0f, kButtonPad = 30.0f, kButtonHeight = 46.0f;
bool button(const char* label, float x, float y, float w, Color fill, Color ink, Color edge, bool enabled = true) {
    const float h = kButtonHeight, size = kButtonText;
    const bool hot = enabled && mouseIn(x, y, w, h);
    if (fill.a) box(x, y, w, h, fill);
    if (edge.a) frame(x, y, w, h, hot ? kPaper : edge);
    if (hot && !fill.a) box(x, y, w, h, paper(0.08f));
    text(kMedium, label, x + w * 0.5f, y + (h - size * 1.2f) * 0.5f, size, ink, 1.0f, 2);
    return hot && IsMouseButtonReleased(MOUSE_BUTTON_LEFT);
}
float buttonWidth(const char* label) { return textWidth(kMedium, label, kButtonText, 1.0f) + kButtonPad * 2.0f; }
std::string upper(std::string s) { for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c))); return s; }
std::string u8(const fs::path& p) { const auto s = p.u8string(); return std::string(s.begin(), s.end()); }

// ---- each game's state on disk -----------------------------------------------------------------------------------
int pipelineCount(const fs::path& list) {       // a 32-byte header, then 40 bytes an entry
    std::error_code ec;
    const auto size = fs::file_size(list, ec);
    return ec || size < 32 ? 0 : static_cast<int>((size - 32) / 40);
}
// Python for the install script: the game's own (a kit on its own carries one) or the one the launcher's games
// share (<launcher>\shared\python; the compiler is shared the same way, found by the script itself).
fs::path pythonFor(const Game& g) {
    std::error_code ec;
    const fs::path own = g.folder / "python" / "python.exe";
    return fs::exists(own, ec) ? own : fs::u8path(g_base) / "shared" / "python" / "python.exe";
}
// PLAY IN VR is offered when the game's kit has the VR mode (told by the gun it draws in the hand), the launcher has
// OpenXR's loader to give it (shared\openxr), and this PC has VR software that answers OpenXR. Not under the Linux
// start file. LAUNCHER_TEST_VR=1 (test): offered whatever is there.
bool vrOffered(const Game& g) {
    if (const char* test = std::getenv("LAUNCHER_TEST_VR"); test && test[0] == '1') return true;
    const char* linuxStart = std::getenv("LAUNCHER_LINUX_START");
    if (linuxStart && *linuxStart) return false;
    std::error_code ec;
    return fs::exists(g.folder / "third_party" / "quickmenu_assets" / "vr" / "gun_arcade.mesh", ec) &&
           fs::exists(fs::u8path(g_base) / "shared" / "openxr" / "openxr_loader.dll", ec) && openxrRuntimeInstalled();
}
void readState(Game& g) {
    std::error_code ec;
    g.vr = vrOffered(g);
    g.pipelines = pipelineCount(g.folder / "config" / "pcsx2_pipelines.bin");
    g.kit = fs::exists(g.folder / "tools" / "install_from_disc.py", ec) && fs::exists(pythonFor(g), ec);
    g.shadersBuilt = fs::exists(g.folder / "cache" / "pcsx2", ec);
    g.outdated = false;
    // built: the game code compiled from the player's disc sits beside the runtime
    g.state = fs::exists(g.folder / "game" / "game_code.dll", ec) && fs::exists(g.folder / "build" / "disc", ec) ? State::Ready : State::New;
    // The game code only loads into the program it was built for (the program stops with "built for another version
    // of this program" otherwise). After an update unpacked over an install the program is newer than the game
    // code: that game has to be built from its disc again, so it shows as not installed.
    if (g.state == State::Ready) {
        const auto code = fs::last_write_time(g.folder / "game" / "game_code.dll", ec);
        const auto program = ec ? code : fs::last_write_time(g.folder / "game" / "ps2EntryRunner.exe", ec);
        if (!ec && program > code) { g.state = State::New; g.outdated = true; }
    }
}

// ---- the kit's launch recipe ------------------------------------------------------------------------------------
// config\launch.txt: `exe=<file>`, `elf=<the game's executable>`, then `env NAME=value` lines; {root} is the game's
// folder. The game runs in its executable's folder, as in the port's own tree.
std::string g_sessionDir;                                    // set by recipe(): this start's recording folder, or empty
bool recipe(Game& g, RunOptions& o) {
    std::ifstream in(g.folder / "config" / "launch.txt");
    if (!in) { g.message = "NO LAUNCH RECIPE (CONFIG\LAUNCH.TXT) IN THIS GAME'S FOLDER"; return false; }
    const std::string root = u8(g.folder);
    // {stamp}: this start's date and time. A recording names its files with it (logs\session\{stamp}\...), so a
    // second start of the game never writes over the first one's (it did, 2026-12-01, and lost the run the player
    // most wanted explained). The stamp is by the second; two starts of one game are never that close.
    char stampText[32]; { const std::time_t now = std::time(nullptr); std::tm tm{}; localtime_s(&tm, &now); std::strftime(stampText, sizeof(stampText), "%Y%m%d_%H%M%S", &tm); }
    const std::string stamp = stampText;
    const char* more = std::getenv("LAUNCHER_GAME_ENV");
    g_sessionDir = more && std::strstr(more, "{stamp}") ? root + "\\logs\\session\\" + stamp : std::string();
    const auto fill = [&](std::string v) {
        for (size_t at; (at = v.find("{root}")) != std::string::npos;) v.replace(at, 6, root);
        for (size_t at; (at = v.find("{stamp}")) != std::string::npos;) v.replace(at, 7, stamp);
        return v;
    };
    std::string elf;
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("exe=", 0) == 0) o.exe = u8(g.folder / line.substr(4));
        else if (line.rfind("elf=", 0) == 0) elf = u8(g.folder / line.substr(4));
        else if (line.rfind("env ", 0) == 0) {
            const size_t eq = line.find('=');
            if (eq != std::string::npos) o.env.emplace_back(line.substr(4, eq - 4), fill(line.substr(eq + 1)));
        }
    }
    // LAUNCHER_GAME_ENV="NAME=value;NAME=value": laid over the recipe's settings, {root} filled in the same way. For a
    // test or a recording without another package (the Linux start file's report mode sets it).
    if (more) {
        std::istringstream list(more);
        for (std::string item; std::getline(list, item, ';');) {
            const size_t eq = item.find('=');
            if (eq == std::string::npos || eq == 0) continue;
            const std::string name = item.substr(0, eq), value = fill(item.substr(eq + 1));
            bool set = false;
            for (auto& [n, v] : o.env) if (n == name) { v = value; set = true; }
            if (!set) o.env.emplace_back(name, value);
        }
    }
    std::error_code ec;
    if (o.exe.empty() || elf.empty() || !fs::exists(fs::u8path(elf), ec)) { g.message = "THE GAME'S FILES ARE NOT WHERE THE LAUNCH RECIPE SAYS"; return false; }
    fs::create_directories(g.folder / "logs", ec); fs::create_directories(g.folder / "cache" / "pcsx2", ec);
    if (!g_sessionDir.empty()) fs::create_directories(fs::u8path(g_sessionDir), ec);
    o.args = "\"" + elf + "\""; o.cwd = u8(fs::u8path(elf).parent_path());
    return true;
}

// ---- the shader step --------------------------------------------------------------------------------------------------
// The game itself, started with TC3_PREPARE_SHADERS=1: its renderer builds every pipeline on the game's list, the
// window stays hidden, and it ends (the ports' src\game\tc3_gs_pcsx2.cpp). It prints `progress <done> <total>`,
// then `done ...` or `failed <why>`. The caches it leaves serve every later start, so no start waits for them.
// Run after a build; a game whose step did not run (or a new graphics driver) still builds them as it starts.
void startPrepare(Game& g) {
    if (g.prepare) return;
    RunOptions o;
    if (!recipe(g, o)) return;
    o.env.emplace_back("TC3_PREPARE_SHADERS", "1"); o.env.emplace_back("TC2_MUTE", "1");
    o.capture = true; o.endWithLauncher = true;
    g.shadersDone = 0; g.shadersTotal = g.pipelines;
    g.prepare = runStart(o, g.message);
}
void pollPrepare(Game& g) {
    if (!g.prepare) return;
    std::string line;
    while (runLine(g.prepare, line)) {
        std::istringstream in(line); std::string word; in >> word;
        if (word == "progress") in >> g.shadersDone >> g.shadersTotal;
    }
    int code = 0;
    if (!runEnded(g.prepare, code)) return;
    runFree(g.prepare); g.prepare = nullptr;
    readState(g);                                            // the game is ready whether or not the step finished
}

// ---- installing: the kit's own script, its progress lines ------------------------------------------------------------
// The script prints `step <n> <name>`, `progress <done> <total>` (the compile), `done <seconds>` and, when it fails,
// `failed <reason>`. Each step's share of the bar is a guess from one timed install (2 min 37 s, most of it the
// compile): the compile's own count moves the bar, the short steps before it only mark where it stands.
struct StepShare { const char* name; const char* label; int from, to; };
const StepShare kSteps[] = {{"disc", "READING AND CHECKING THE DISC", 0, 12}, {"recomp", "RECOMPILING THE GAME'S CODE", 12, 18},
                            {"vu1", "TRANSLATING THE VERTEX PROGRAMS", 18, 28}, {"vu0", "TRANSLATING THE VERTEX PROGRAMS", 28, 30},
                            {"compile", "COMPILING", 30, 100}};
const StepShare* g_share(const std::string& name) { for (const StepShare& s : kSteps) if (name == s.name) return &s; return nullptr; }

void startInstall(Game& g, const std::string& image) {
    if (g.install || !g.kit || image.empty()) return;
    std::error_code ec; fs::create_directories(g.folder / "logs", ec);
    g.log.close(); g.log.open(g.folder / "logs" / "install.log", std::ios::trunc);
    RunOptions o;
    o.exe = u8(pythonFor(g));
    o.args = "-I tools\\install_from_disc.py \"" + image + "\"";
    o.cwd = u8(g.folder); o.capture = true; o.endWithLauncher = true;
    g.message.clear();
    g.install = runStart(o, g.message);
    if (!g.install) return;
    g.disc = image; g.state = State::Building; g.percent = 0; g.step = 0; g.stepText = "STARTING";
}
void pollInstall(Game& g) {
    if (!g.install) return;
    std::string line;
    while (runLine(g.install, line)) {
        if (g.log) g.log << line << '\n' << std::flush;
        std::istringstream in(line); std::string word; in >> word;
        if (word == "step" && line[0] == 's') {                  // the script's own steps start the line
            std::string name; in >> g.step >> name;
            if (const StepShare* s = g_share(name)) { g.percent = s->from; g.stepText = s->label; }
        } else if (word == "progress") {
            int done = 0, total = 0; in >> done >> total;
            const StepShare* s = g_share("compile");
            if (total > 0) {
                g.percent = s->from + (s->to - s->from) * done / total;
                g.stepText = "COMPILING " + std::to_string(done) + " OF " + std::to_string(total) + " FILES";
            }
        } else if (word == "failed") {
            std::string why; std::getline(in, why);
            g.message = "THE BUILD FAILED AT" + upper(why) + " \xC2\xB7 SEE LOGS\\INSTALL.LOG";
        }
    }
    int code = 0;
    if (!runEnded(g.install, code)) return;
    runFree(g.install); g.install = nullptr; g.log.close();
    readState(g);
    if (code == 0 && g.state == State::Ready) { startPrepare(g); if (g.prepare) { g.state = State::Building; g.percent = 100; } return; }
    if (code != 0 && g.message.empty()) g.message = "THE BUILD DID NOT FINISH \xC2\xB7 SEE LOGS\\INSTALL.LOG";
    if (g.state != State::Ready && g.message.empty()) g.message = "THE BUILD ENDED WITHOUT THE GAME'S CODE \xC2\xB7 SEE LOGS\\INSTALL.LOG";
}
void cancelInstall(Game& g) {
    if (g.prepare) { runStop(g.prepare); return; }            // only the shader step: the game is built and stays
    if (!g.install) return;
    runStop(g.install);
    g.message = "CANCELLED";
}

// ---- playing ---------------------------------------------------------------------------------------------------------
// A player's first start (2026-11-30). The recipe carries the development settings: a 1440x1080 window, too tall
// for a 1080-line screen. Two things are set here instead:
//   - the window: the largest 4:3 size, in whole multiples of 8 lines, within 80% of the screen's height and no
//     more than 1080 lines (TC3_WINDOW; LAUNCHER_TEST_SCREEN=<w>x<h> pretends another screen, for a test);
//   - the game's settings file, only when it has none yet: the whole screen, borderless, at the screen's own
//     resolution (the Quick Menu's DISPLAY page changes both; the file is the game's from then on).
void firstStart(Game& g, RunOptions& o) {
    int width = 0, height = 0; screenSize(width, height);
    if (const char* test = std::getenv("LAUNCHER_TEST_SCREEN")) std::sscanf(test, "%dx%d", &width, &height);
    if (height >= 300) {
        const int lines = std::min(1080, height * 8 / 10) / 8 * 8;
        const std::string size = std::to_string(lines * 4 / 3) + "x" + std::to_string(lines);
        bool set = false;
        for (auto& [name, value] : o.env) if (name == "TC3_WINDOW") { value = size; set = true; }
        if (!set) o.env.emplace_back("TC3_WINDOW", size);
    }
    std::error_code ec;
    const fs::path settings = g.folder / "tc3_settings.ini";
    if (!fs::exists(settings, ec)) {
        std::ofstream out(settings);
        out << "window_mode = 1\nresolution = 1\n";
    }
}
// `vr`: in a headset (the game's own VR mode: its picture on a virtual screen, a VR controller as the gun). The game
// loads OpenXR's loader from the folder named to it, and plays in its window as usual when no headset answers.
void startPlay(Game& g, bool vr = false) {
    if (g.play || g.prepare || g.state != State::Ready) return;
    RunOptions o;
    if (!recipe(g, o)) return;
    firstStart(g, o);
    if (vr) {
        std::string here = g_base; while (!here.empty() && (here.back() == '\\' || here.back() == '/')) here.pop_back();
        o.env.emplace_back("TC3_VR", "1"); o.env.emplace_back("TC3_OPENXR_DIR", here + "\\shared\\openxr");
    }
    o.outFile = u8(g.folder / "logs" / "play.out.log"); o.errFile = u8(g.folder / "logs" / "play.err.log");
    // a recording keeps this start's own logs with its traces
    if (!g_sessionDir.empty()) { o.outFile = g_sessionDir + "\\game.out.log"; o.errFile = g_sessionDir + "\\game.err.log"; }
    g.message.clear();
    g.play = runStart(o, g.message);
    g.playStarted = std::chrono::steady_clock::now();
    g.playLog = g_sessionDir.empty() ? "LOGS\\PLAY.ERR.LOG" : "LOGS\\SESSION";
}
// A game that ends within a few seconds of PLAY did not start for the player (GitHub issue 9: "a window pops up,
// closes, nothing happens", and the launcher said nothing): say so, and where its log is. Ten seconds: a start takes
// longer than that to reach anything a player would quit from.
void pollPlay(Game& g) {
    int code = 0;
    if (!g.play || !runEnded(g.play, code)) return;
    runFree(g.play); g.play = nullptr;
    readState(g);
    const double ran = std::chrono::duration<double>(std::chrono::steady_clock::now() - g.playStarted).count();
    if (ran < 10.0) g.message = "THE GAME STOPPED AS IT STARTED" + (code ? " (CODE " + std::to_string(code) + ")" : std::string()) + " \xC2\xB7 SEE " + g.playLog + " IN ITS FOLDER";
}

// ---- disc images: recognised by what is on them --------------------------------------------------------------------
// An image handed to the launcher (dropped, chosen, or found by a scan) is given to the game it belongs to, whichever
// game is showing: its boot file's name is read from the image (disc.cpp). The install still checks the game's
// executable byte for byte; this only saves the player from picking the wrong tab or the wrong file.
void offerDisc(std::string path) {
    Game& shown = g_games[g_selected];
    const std::string serial = discSerial(path);             // also turns a .cue into the .bin it names
    for (int i = 0; i < kGames; ++i) {
        Game& g = g_games[i];
        if (serial != g.boot) continue;
        if (g.state != State::New) { shown.message = std::string(g.name) + " IS ALREADY INSTALLED"; return; }
        g.disc = path; g.message.clear(); g_selected = i;
        return;
    }
    shown.message = serial.empty() ? "THAT FILE IS NOT A PLAYSTATION 2 DISC IMAGE THIS CAN READ"
                                   : "THAT IS ANOTHER GAME'S DISC (" + serial + ")";
}
// Looks through a folder (and up to three levels of folders inside it) for the three games' images.
void scanFolder(const std::string& folder) {
    Game& shown = g_games[g_selected];
    std::error_code ec; int found = 0, looked = 0;
    for (fs::recursive_directory_iterator it(fs::u8path(folder), fs::directory_options::skip_permission_denied, ec), end; it != end && looked < 4000; it.increment(ec)) {
        if (ec) break;
        if (it.depth() >= 3) it.disable_recursion_pending();
        if (!it->is_regular_file(ec)) continue;
        std::string ext = it->path().extension().string();
        for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (ext != ".iso" && ext != ".bin") continue;
        // only files large enough to be a disc (the smallest of the three is 704 MB): a first scan of a folder of
        // projects spent its whole allowance on thousands of small .bin files and never reached two of the discs
        if (it->file_size(ec) < 300ull * 1024 * 1024 || ec) continue;
        ++looked;
        std::string path = u8(it->path());
        const std::string serial = discSerial(path);
        for (Game& g : g_games) if (serial == g.boot && g.state == State::New && g.disc.empty()) { g.disc = path; g.message.clear(); ++found; }
    }
    if (!found) shown.message = "NO DISC IMAGE OF THESE GAMES WAS FOUND IN THAT FOLDER";
    else { shown.message.clear(); if (shown.disc.empty()) for (int i = 0; i < kGames; ++i) if (!g_games[i].disc.empty() && g_games[i].state == State::New) { g_selected = i; break; } }
}

// ---- Import save -----------------------------------------------------------------------------------------------------
// GitHub issue 1 asked for cheats; the user's answer (2026-12-03) is the player's own finished save instead, as a
// real memory card would take one: the game is untouched. A .max or .psu file, chosen with IMPORT SAVE or dropped
// on the window, is unpacked into the shown game's memory card, which is a folder (<game>\saves\mc0\<save folder>).
// A save names its game in its folder (BASLUS-20645TC3): one for another game, or for another region's disc, is
// refused. A save already there is asked about, and moved to saves\backup <date> before the new one is written.
//
// The panel: the launcher's one pop-up (the user, 2026-12-03: "a little pop-up to confirm if a save is imported"),
// a heading and two lines over the dimmed sheet, with OK, or two answers for a question (REPLACE and KEEP MINE for a
// save). kind: what it is about, for its answer: 0 a save, 1 an update found (DOWNLOAD AND INSTALL / LATER), 2 the
// update's download (a bar and CANCEL; its lines follow the download), 3 the update ready on Linux (OK closes).
struct Panel {
    bool open = false, red = false, question = false;
    std::string title, lines[2];
    int openedFrame = 0;
    std::string kicker = "SAVE", yes = "REPLACE", no = "KEEP MINE";
    int kind = 0;
} g_panel;
int g_frame = 0;
Save g_pendingSave; int g_pendingGame = -1; std::string g_pendingBackup;

void panelShow(const std::string& title, const std::string& one, const std::string& two, bool red, bool question = false) {
    g_panel = Panel{true, red, question, title, {one, two}, g_frame};
}
void panelUpdate(int kind, const std::string& title, const std::string& one, const std::string& two, bool red = false, bool question = false,
                 const char* yes = "", const char* no = "") {
    g_panel = Panel{true, red, question, title, {one, two}, g_frame, "UPDATE", yes, no, kind};
}
// The folders on a game's card that are this game's saves (their names begin "BA" and the disc's code).
std::vector<fs::path> savesOf(const Game& g) {
    std::vector<fs::path> found; std::error_code ec;
    const std::string start = std::string("BA") + g.serial;
    for (fs::directory_iterator it(g.folder / "saves" / "mc0", ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_directory(ec) || u8(it->path().filename()).rfind(start, 0) != 0) continue;
        if (!fs::is_empty(it->path(), ec) && !ec) found.push_back(it->path());
    }
    return found;
}
void writeSave() {
    if (g_pendingGame < 0) return;
    Game& g = g_games[g_pendingGame];
    const Save save = std::move(g_pendingSave); g_pendingSave = Save{}; g_pendingGame = -1;
    std::error_code ec;
    const fs::path card = g.folder / "saves" / "mc0";
    const auto failed = [&] { panelShow("SAVE NOT IMPORTED", "THE SAVE COULD NOT BE WRITTEN TO THE GAME'S FOLDER", "NOTHING OF YOURS WAS REMOVED", true); };
    const std::vector<fs::path> mine = savesOf(g);
    if (!mine.empty()) {                                         // the player's own: moved away whole, never deleted
        const fs::path backup = g.folder / "saves" / fs::u8path(g_pendingBackup);
        fs::create_directories(backup, ec);
        for (const fs::path& p : mine) { if (!ec) fs::rename(p, backup / p.filename(), ec); }
        if (ec) { failed(); return; }
    }
    const fs::path target = card / fs::u8path(save.folder);
    fs::create_directories(target, ec);
    if (ec) { failed(); return; }
    for (const SaveFile& f : save.files) {
        std::ofstream out(target / fs::u8path(f.name), std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(f.data.data()), static_cast<std::streamsize>(f.data.size()));
        if (!out) { failed(); return; }
    }
    panelShow("SAVE IMPORTED", std::string(g.full) + " LOADS IT THE NEXT TIME IT STARTS", "", false);
}
void offerSave(const std::string& path) {
    Game& g = g_games[g_selected];
    if (g.state != State::Ready) { panelShow("INSTALL THE GAME FIRST", std::string(g.full) + " IS NOT INSTALLED YET", "A SAVE IS IMPORTED INTO AN INSTALLED GAME", true); return; }
    if (g.play) { panelShow("CLOSE THE GAME FIRST", std::string(g.full) + " IS RUNNING", "IT WOULD WRITE ITS OWN SAVE OVER THE IMPORTED ONE", true); return; }
    Save save; std::string why;
    if (!saveRead(path, save, why)) { panelShow("NOT A SAVE", why, "", true); return; }
    const std::string start = std::string("BA") + g.serial;
    if (save.folder.rfind(start, 0) != 0) {
        const std::string heading = std::string("NOT A ") + g.name + " SAVE";
        for (const Game& other : g_games)
            if (save.folder.rfind(std::string("BA") + other.serial, 0) == 0) {
                panelShow(heading, std::string("THAT SAVE IS FOR ") + other.name + " (" + other.serial + ")", "IMPORT IT FROM THAT GAME AT THE LEFT", true);
                return;
            }
        // another game altogether, or one of these from another region's disc (BESLES-..., BISLPS-...)
        panelShow(heading, "THAT SAVE IS FOR ANOTHER GAME OR REGION (" + upper(save.folder.substr(0, 12)) + ")", std::string("THIS GAME'S SAVES BEGIN ") + start, true);
        return;
    }
    g_pendingSave = std::move(save); g_pendingGame = g_selected;
    if (savesOf(g).empty()) { writeSave(); return; }
    // a name for the backup that is not taken: backup <date>, then backup <date> (2), ...
    char date[16]; { const std::time_t now = std::time(nullptr); std::tm tm{}; localtime_s(&tm, &now); std::strftime(date, sizeof(date), "%Y-%m-%d", &tm); }
    std::error_code ec;
    g_pendingBackup = std::string("backup ") + date;
    for (int n = 2; fs::exists(g.folder / "saves" / fs::u8path(g_pendingBackup), ec) && n < 1000; ++n) g_pendingBackup = std::string("backup ") + date + " (" + std::to_string(n) + ")";
    panelShow("REPLACE YOUR SAVE?", std::string("YOU ALREADY HAVE A ") + g.name + " SAVE", "YOURS IS KEPT IN SAVES\\" + upper(g_pendingBackup), false, true);
}
// The panel's answer: `first` is its first button (OK, REPLACE, DOWNLOAD AND INSTALL), else the other way out
// (KEEP MINE, LATER, B, Escape). The download's panel: either is CANCEL.
bool g_quitForUpdate = false;                                   // the Linux update is ready: the launcher closes
bool anyGameBusy() { for (const Game& g : g_games) if (g.play || g.install || g.prepare) return true; return false; }
void panelAnswer(bool first) {
    const bool question = g_panel.question;
    const int kind = g_panel.kind;
    g_panel.open = false;
    if (kind == 1 && first) {
        if (anyGameBusy()) { panelUpdate(1, "CLOSE THE GAME FIRST", "A GAME IS RUNNING OR BEING INSTALLED", "UPDATE WHEN IT HAS FINISHED", true); updateForget(); return; }
        updateInstall(g_base);
        panelUpdate(2, "DOWNLOADING " + updateStatus().version, "", "", false, false, "CANCEL");
        return;
    }
    if (kind == 2) { updateCancel(); return; }
    if (kind == 3) { g_quitForUpdate = true; return; }
    if (kind == 1) { updateForget(); return; }
    if (question && first) writeSave();
    else { g_pendingSave = Save{}; g_pendingGame = -1; }
}
// What the update is doing, each pass: its panel opened, kept up to date and closed as it goes.
void updatePoll() {
    static UpdateState was = UpdateState::Idle;
    const UpdateStatus u = updateStatus();
    char mb[64];
    std::snprintf(mb, sizeof(mb), "%llu MB", static_cast<unsigned long long>((u.size + 999999) / 1000000));
    if (u.state == UpdateState::Downloading && g_panel.open && g_panel.kind == 2) {
        char line[96];
        std::snprintf(line, sizeof(line), "%llu OF %llu MB", static_cast<unsigned long long>(u.got / 1000000), static_cast<unsigned long long>((u.size + 999999) / 1000000));
        g_panel.lines[0] = line;
        g_panel.lines[1] = updateForLinux() ? "THE LAUNCHER CLOSES TO INSTALL IT AND OPENS AGAIN" : "THE LAUNCHER RESTARTS BY ITSELF WHEN IT IS DONE";
    }
    if (u.state == was) return;
    was = u.state;
    switch (u.state) {
    case UpdateState::Newer:
        panelUpdate(1, "VERSION " + u.version + " IS OUT", std::string("YOU HAVE ") + LAUNCHER_VERSION + " \xC2\xB7 " + mb + " TO DOWNLOAD",
                    "GAMES AND SAVES STAY; EACH GAME INSTALLS AGAIN", false, true, "DOWNLOAD AND INSTALL", "LATER");
        break;
    case UpdateState::Latest:
        panelUpdate(0, "YOU HAVE THE LATEST", std::string(LAUNCHER_VERSION) + " IS THE NEWEST VERSION", "");
        g_panel.kicker = "UPDATE";
        updateForget();
        break;
    case UpdateState::Failed:
        panelUpdate(0, g_panel.open && g_panel.kind == 2 ? "UPDATE NOT INSTALLED" : "COULD NOT CHECK FOR UPDATES", u.error, "NOTHING WAS CHANGED", true);
        g_panel.kicker = "UPDATE";
        updateForget();
        break;
    case UpdateState::Installing:
        if (g_panel.open && g_panel.kind == 2) { g_panel.title = "INSTALLING " + u.version; g_panel.lines[0] = "THE DOWNLOAD MATCHES ITS CHECKSUM"; g_panel.yes = ""; }
        break;
    case UpdateState::Installed:
        if (updateForLinux()) {
            panelUpdate(3, "READY TO INSTALL " + u.version, "THE LAUNCHER CLOSES NOW AND OPENS AGAIN BY ITSELF", "", false, false, "OK");
        } else {
            std::string why;
            if (updateRestart(g_base, why)) g_quitForUpdate = true;
            else panelUpdate(0, "UPDATE INSTALLED", why, "", true);
        }
        break;
    case UpdateState::Idle:
        if (g_panel.open && g_panel.kind == 2) g_panel.open = false;     // cancelled
        break;
    default: break;
    }
}

// ---- Add to Steam ----------------------------------------------------------------------------------------------------
// A game's shortcut starts the launcher with `--run <id>`: the launcher starts that game with no window of its own
// and stays until the game ends (so Steam shows it as running), and the launch settings stay in one place. Its
// picture in Steam is the game's own program icon. `game` null: the launcher itself.
void addToSteam(Game* game) {
    static const struct { const char* id; const char* title; } kTitles[] = {{"tc2", "Time Crisis II"}, {"tc3", "Time Crisis 3"}, {"cz", "Time Crisis: Crisis Zone"}};
    SteamShortcut sc;
    std::string here = g_base; while (!here.empty() && (here.back() == '\\' || here.back() == '/')) here.pop_back();
    sc.exe = here + "\\CrisisLauncher.exe"; sc.startDir = here; sc.icon = sc.exe; sc.name = "Crisis Launcher";
    if (game) {
        for (const auto& t : kTitles) if (!std::strcmp(t.id, game->id)) sc.name = t.title;
        sc.arguments = std::string("--run ") + game->id;
        sc.icon = u8(game->folder / "game" / "ps2EntryRunner.exe");
    }
    // Under the Linux runner (linux\crisis-launcher.sh sets this) the shortcut is the start file itself, by its
    // Linux path: Steam there starts it like any Linux program, and it brings its own Proton. Steam on Linux cannot
    // take a picture out of a Windows exe: the Linux archive carries the same icons as PNG files (icons/<id>.png).
    const char* linuxStart = std::getenv("LAUNCHER_LINUX_START");
    if (linuxStart && *linuxStart) {
        sc.exe = linuxStart; sc.startDir = sc.exe.substr(0, sc.exe.find_last_of('/'));
        sc.icon = sc.startDir + "/icons/" + (game ? game->id : "launcher") + ".png";
        std::error_code ec;
        if (!fs::exists(fs::u8path("Z:" + sc.icon), ec)) sc.icon.clear();
    }
    Game& shown = game ? *game : g_games[g_selected];
    std::string why; bool running = false;
    shown.message.clear(); shown.note.clear();
    if (steamAdd(sc, why, running) == 0) { shown.message = why; return; }
    if (linuxStart && *linuxStart) running = true;           // Steam on Linux is not a process this can see: say both
    shown.note = upper(sc.name) + (running ? " IS IN STEAM'S LIST \xC2\xB7 CLOSE STEAM AND OPEN IT AGAIN TO SEE IT" : " IS IN STEAM'S LIST \xC2\xB7 IT SHOWS THE NEXT TIME STEAM STARTS");
}

// ---- Add to desktop --------------------------------------------------------------------------------------------------
// GitHub issue 8 ("an option or cli command to bypass the launcher"): the same `--run <id>` a Steam shortcut uses,
// as a Windows shortcut on the desktop with the game's own icon. Windows only: under the Linux start file the
// button is not shown (a Linux desktop wants a .desktop file, not built).
bool desktopOffered() { const char* linuxStart = std::getenv("LAUNCHER_LINUX_START"); return !(linuxStart && *linuxStart); }
void addToDesktop(Game& game) {
    static const struct { const char* id; const char* title; } kTitles[] = {{"tc2", "Time Crisis II"}, {"tc3", "Time Crisis 3"}, {"cz", "Time Crisis - Crisis Zone"}};
    std::string here = g_base; while (!here.empty() && (here.back() == '\\' || here.back() == '/')) here.pop_back();
    std::string name = game.full;
    for (const auto& t : kTitles) if (!std::strcmp(t.id, game.id)) name = t.title;       // a file name: no colon
    game.message.clear(); game.note.clear();
    std::string why;
    if (desktopShortcut(name, here + "\\CrisisLauncher.exe", std::string("--run ") + game.id, here, u8(game.folder / "game" / "ps2EntryRunner.exe"), why))
        game.note = std::string(game.full) + " IS ON YOUR DESKTOP \xC2\xB7 IT STARTS THE GAME WITHOUT THE LAUNCHER";
    else game.message = why;
}

// ---- drawing ---------------------------------------------------------------------------------------------------
void segments(float x, float y, float w, int on, Color accent) {
    constexpr int kCount = 48; const float gap = 3.0f, each = (w - gap * (kCount - 1)) / kCount;
    for (int i = 0; i < kCount; ++i) box(x + i * (each + gap), y, each, 16.0f, i < on ? accent : paper(0.10f));
}
// A numbered row's heading; `mark`: 0 none, 1 done (accent square), 2 running (paper square), 3 waiting (hollow).
void rowHead(float x, float y, const char* number, const char* title, Color accent, Color ink, int mark) {
    text(kMono, number, x, y + 9.0f, 15.0f, accent);
    text(kMedium, title, x + 31.0f, y, 26.0f, ink, 0.5f);
    if (!mark) return;
    const float mx = x + 31.0f + textWidth(kMedium, title, 26.0f, 0.5f) + 14.0f, my = y + 13.0f;
    if (mark == 3) frame(mx, my, 8.0f, 8.0f, kDim); else box(mx, my, 8.0f, 8.0f, mark == 1 ? accent : kPaper);
}
// A long path cut at the front so that it fits `width`.
std::string fitted(const std::string& s, float width, float size, float spacing) {
    if (textWidth(kMono, s, size, spacing) <= width) return s;
    for (size_t cut = 4; cut < s.size(); ++cut) {
        const std::string t = "..." + s.substr(cut);
        if (textWidth(kMono, t, size, spacing) <= width) return t;
    }
    return "...";
}

// The window has no Windows title bar (the user, 2026-11-30: "bake the window management into the launcher"): its
// three controls are drawn in the sheet's top right corner, and the title's band moves the window (main loop).
constexpr float kCtlW = 34.0f, kCtlH = 22.0f, kCtlGap = 4.0f, kCtlY = kSheetY + 8.0f;
float ctlX() { return kSheetX + g_sheetW - 8.0f - 3.0f * kCtlW - 2.0f * kCtlGap; }
bool g_wantMinimise = false, g_wantFullScreen = false;

bool draw() {      // returns false when QUIT was chosen
    bool run = true;
    Game& sel = g_games[g_selected];
    const Color accent = sel.accent;
    g_mouseOff = g_panel.open;                               // the panel, drawn last, takes the mouse back
    ClearBackground(kInk);
    // the sheet, its top line and the accent spine with its ticks
    const float sx = kSheetX, sy = kSheetY, sw = g_sheetW, sh = g_sheetH;
    box(sx, sy, sw, sh, kInk); box(sx, sy, sw, 1.0f, kPaper);
    box(sx, sy + 1.0f, 26.0f, sh - 1.0f, accent);
    for (int i = 0; i < 10; ++i) box(sx + 6.0f, sy + sh - 24.0f - 4.0f - i * 11.0f, 14.0f, 4.0f, kInk);
    const float x0 = sx + 26.0f + 36.0f, x1 = sx + sw - 40.0f;
    // the window's controls: minimise, full screen (or back to a window), close
    for (int i = 0; i < 3; ++i) {
        const float bx = ctlX() + i * (kCtlW + kCtlGap), mx = bx + kCtlW * 0.5f, my = kCtlY + kCtlH * 0.5f;
        g_mouseOff = false;                                  // the window's own controls work with the panel up too
        const bool hot = mouseIn(bx, kCtlY, kCtlW, kCtlH);
        g_mouseOff = g_panel.open;
        if (hot) box(bx, kCtlY, kCtlW, kCtlH, i == 2 ? kRed : paper(0.14f));
        const Color c = hot ? kPaper : kDim;
        if (i == 0) line(mx - 5.0f, my + 4.0f, mx + 5.0f, my + 4.0f, c);
        else if (i == 1) frame(mx - 5.0f, my - 5.0f, 10.0f, 10.0f, c);
        else { line(mx - 5.0f, my - 5.0f, mx + 5.0f, my + 5.0f, c); line(mx - 5.0f, my + 5.0f, mx + 5.0f, my - 5.0f, c); }
        if (hot && IsMouseButtonReleased(MOUSE_BUTTON_LEFT)) { if (i == 0) g_wantMinimise = true; else if (i == 1) g_wantFullScreen = true; else run = false; }
    }
    // header
    text(kMono, "LIGHTGUN COLLECTION \xC2\xB7 PC PORTS", x0, 52.0f, 13.0f, kSteel, 2.0f);
    text(kMono, "SYS-00 / SELECT GAME", ctlX() - 18.0f, 52.0f, 13.0f, kSteel, 2.0f, 1);
    // The icon's crosshair between the title's two words and behind them (the user, 2026-11-30), in a colour that
    // stands off the paper lettering.
    {
        const float gap = x0 - 3.0f + textWidth(kLight, "crisis", 88.0f, -0.5f) + textWidth(kLight, " ", 88.0f, -0.5f) * 0.5f;
        // the chosen game's colour, muted (the user's pick of five, 2026-11-30); the eastern arm long enough to
        // leave through the top of the window (81 units up at 22 degrees is 216 along the arm)
        sight(gap, 113.0f, 40.0f, 150.0f, 240.0f, sy + 1.0f, 166.0f, Color{accent.r, accent.g, accent.b, 120}, kRed);
    }
    text(kLight, "crisis launcher", x0 - 3.0f, 66.0f, 88.0f, kPaper, -0.5f);
    // the version beside the title, and CHECK FOR UPDATES (the user, 2026-12-05: mock-up A)
    {
        const std::string version = std::string("V") + LAUNCHER_VERSION;
        const float vx = x0 - 3.0f + textWidth(kLight, "crisis launcher", 88.0f, -0.5f) + 16.0f;
        text(kMono, version, vx, kVersionY, 15.0f, kSteel, 2.0f);
        const UpdateState us = updateStatus().state;
        const bool busy = us == UpdateState::Checking || us == UpdateState::Downloading || us == UpdateState::Installing;
        const char* label = us == UpdateState::Checking ? "CHECKING..." : "CHECK FOR UPDATES";
        g_updateBox[0] = vx + textWidth(kMono, version, 15.0f, 2.0f) + 16.0f;
        g_updateBox[2] = textWidth(kMono, "CHECK FOR UPDATES", 12.0f, 1.5f) + 20.0f;
        const float bx = g_updateBox[0], by = g_updateBox[1], bw = g_updateBox[2], bh = g_updateBox[3];
        const bool hot = !busy && mouseIn(bx, by, bw, bh);
        if (hot) box(bx, by, bw, bh, paper(0.08f));
        frame(bx, by, bw, bh, hot ? kPaper : paper(0.7f));
        text(kMono, label, bx + 10.0f, by + 6.0f, 12.0f, busy ? kDim : kPaper, 1.5f);
        if (hot && IsMouseButtonReleased(MOUSE_BUTTON_LEFT)) updateCheck(LAUNCHER_VERSION);
    }
    box(x0, 168.0f, 200.0f, 6.0f, accent); box(x0 + 200.0f, 173.0f, x1 - x0 - 200.0f, 1.0f, paper(0.35f));
    // the games down the side
    const float top = 192.0f, bottom = sy + sh - 98.0f;
    for (int i = 0; i < kGames; ++i) {
        Game& g = g_games[i];
        const float y = top + i * 82.0f, h = 76.0f;
        const bool on = i == g_selected, hot = mouseIn(x0, y, 290.0f, h);
        if (on) box(x0, y, 290.0f, h, g.accent); else if (hot) box(x0, y, 290.0f, h, paper(0.06f));
        box(x0, y + h, 290.0f, 1.0f, paper(0.14f));
        char num[4]; std::snprintf(num, sizeof(num), "0%d", i + 1);
        text(kMono, num, x0 + 18.0f, y + 24.0f, 15.0f, on ? kInk : g.accent);
        text(kMedium, g.name, x0 + 49.0f, y + 11.0f, 30.0f, on ? kInk : kPaper, 0.5f);
        char status[48];
        if (g.state == State::Building && g.percent >= 100) std::snprintf(status, sizeof(status), "SHADERS \xC2\xB7 %d%%", g.shadersTotal > 0 ? g.shadersDone * 100 / g.shadersTotal : 0);
        else if (g.state == State::Building) std::snprintf(status, sizeof(status), "BUILDING \xC2\xB7 %d%%", g.percent);
        else std::snprintf(status, sizeof(status), "%s", g.play ? "RUNNING" : g.state == State::Ready ? "READY" : g.outdated ? "UPDATED \xC2\xB7 INSTALL AGAIN" : "NOT INSTALLED");
        text(kMono, status, x0 + 49.0f, y + 50.0f, 12.0f, on ? kInk : kDim, 1.5f);
        if (hot && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) g_selected = i;
    }
    // the chosen game
    const float px = x0 + 290.0f + 32.0f, cx = px + 32.0f, cw = x1 - cx;
    box(px, top, 1.0f, bottom - top, paper(0.12f));
    text(kMedium, sel.full, cx, top - 2.0f, 34.0f, kPaper, 0.5f);
    text(kMono, std::string(sel.serial) + " \xC2\xB7 USA \xC2\xB7 " + sel.media, x1, top + 16.0f, 13.0f, kSteel, 2.0f, 1);
    box(cx, top + 46.0f, cw, 1.0f, paper(0.35f));
    float y = top + 47.0f + 16.0f;
    const std::string pipes = sel.pipelines ? std::to_string(sel.pipelines) : std::string("-");
    const auto rule = [&](float at) { box(cx, at, cw, 1.0f, paper(0.14f)); };
    const float by = bottom - kButtonHeight;                             // the action buttons' top
    if (sel.state == State::New) {
        rowHead(cx, y, "01", "YOUR DISC", accent, kPaper, 0);
        const float dy = y + 42.0f, dh = 128.0f;
        box(cx, dy, cw, dh, paper(0.03f));
        const float n = 22.0f, t = 3.0f;                         // corner brackets
        box(cx, dy, n, t, accent); box(cx, dy, t, n, accent); box(cx + cw - n, dy, n, t, accent); box(cx + cw - t, dy, t, n, accent);
        box(cx, dy + dh - t, n, t, accent); box(cx, dy + dh - n, t, n, accent); box(cx + cw - n, dy + dh - t, n, t, accent); box(cx + cw - t, dy + dh - n, t, n, accent);
        text(kMedium, sel.disc.empty() ? "DROP THE DISC IMAGE HERE" : upper(u8(fs::u8path(sel.disc).filename())), cx + cw * 0.5f, dy + 26.0f, 28.0f, kPaper, 1.0f, 2);
        const float bw1 = buttonWidth("CHOOSE FILE"), bw2 = buttonWidth("SCAN A FOLDER"), bx = cx + (cw - bw1 - bw2 - 12.0f) * 0.5f;
        if (button("CHOOSE FILE", bx, dy + 66.0f, bw1, Color{}, kPaper, paper(0.7f))) {
            std::string chosen;
            if (chooseDiscImage(chosen)) offerDisc(chosen);
        }
        if (button("SCAN A FOLDER", bx + bw1 + 12.0f, dy + 66.0f, bw2, Color{}, kPaper, paper(0.7f))) {
            std::string folder;
            if (chooseFolder(folder)) scanFolder(folder);
        }
        if (!sel.message.empty()) text(kMono, fitted(sel.message, cw, 12.0f, 1.5f), cx, dy + dh + 10.0f, 12.0f, kRed, 1.5f);
        else if (!sel.kit) text(kMono, "THIS GAME'S FILES ARE NOT IN THE LAUNCHER'S FOLDER (" + upper(u8(sel.folder.filename())) + ")", cx, dy + dh + 10.0f, 12.0f, kRed, 1.5f);
        else text(kMono, std::string("YOUR OWN COPY \xC2\xB7 ") + sel.media + " \xC2\xB7 CHECKED AGAINST THE " + sel.serial + " RELEASE", cx, dy + dh + 10.0f, 12.0f, kDim, 1.5f);
        y = dy + dh + 10.0f + 14.0f + 16.0f; rule(y); y += 17.0f;
        rowHead(cx, y, "02", "BUILD FOR THIS PC", accent, kDim, 0);
        text(kMono, std::string(sel.files) + " SOURCE FILES \xC2\xB7 ONCE", x1, y + 12.0f, 12.0f, kDim, 1.5f, 1);
        y += 32.0f + 16.0f; rule(y); y += 17.0f;
        rowHead(cx, y, "03", "SHADERS", accent, kDim, 0);
        text(kMono, pipes + " PIPELINES \xC2\xB7 AFTER THE BUILD", x1, y + 12.0f, 12.0f, kDim, 1.5f, 1);
        y += 32.0f + 16.0f; rule(y);
        const bool can = sel.kit && !sel.disc.empty();
        if (button("INSTALL", cx, by, buttonWidth("INSTALL"), can ? accent : Color{}, can ? kInk : kDim, can ? Color{} : paper(0.25f), can))
            startInstall(sel, sel.disc);
    } else if (sel.state == State::Building) {
        const bool checked = sel.step > 1 || sel.percent >= 12;  // the disc step has passed
        rowHead(cx, y, "01", "YOUR DISC", accent, kPaper, checked ? 1 : 2);
        text(kMono, fitted(std::string(checked ? "VERIFIED \xC2\xB7 " : "CHECKING \xC2\xB7 ") + upper(sel.disc.empty() ? std::string("(TEST)") : sel.disc), cw - 190.0f, 12.0f, 1.5f),
             x1, y + 12.0f, 12.0f, kSteel, 1.5f, 1);
        y += 32.0f + 16.0f; rule(y); y += 17.0f;
        const bool shaders = sel.prepare != nullptr || sel.percent >= 100;   // the build is done: the shader step
        rowHead(cx, y, "02", shaders ? "BUILT FOR THIS PC" : "BUILDING FROM THE DISC", accent, kPaper, shaders ? 1 : 2);
        char pct[8]; std::snprintf(pct, sizeof(pct), "%d%%", sel.percent);
        text(kMono, pct, x1, y + 11.0f, 13.0f, kPaper, 1.5f, 1);
        segments(cx, y + 42.0f, cw, sel.percent * 48 / 100, accent);
        text(kMono, shaders ? std::string(sel.files) + " FILES" : (sel.stepText.empty() ? std::string("COMPILING") : sel.stepText) + " \xC2\xB7 RECOMPILING FROM DISC", cx, y + 68.0f, 12.0f, kDim, 1.5f);
        y += 68.0f + 14.0f + 16.0f; rule(y); y += 17.0f;
        const int total = sel.shadersTotal > 0 ? sel.shadersTotal : sel.pipelines, done = shaders ? sel.shadersDone : 0;
        rowHead(cx, y, "03", shaders ? "PREPARING SHADERS" : "SHADERS", accent, shaders ? kPaper : kDim, shaders ? 2 : 3);
        text(kMono, shaders ? std::to_string(total > 0 ? done * 100 / total : 0) + "%" : std::string("WAITING"), x1, y + 11.0f, 13.0f, shaders ? kPaper : kDim, 1.5f, 1);
        segments(cx, y + 42.0f, cw, total > 0 ? done * 48 / total : 0, accent);
        text(kMono, std::to_string(done) + " OF " + std::to_string(total) + " PIPELINES", cx, y + 68.0f, 12.0f, kDim, 1.5f);
        y += 68.0f + 14.0f + 16.0f; rule(y);
        const float bw = buttonWidth("PLAY");
        button("PLAY", cx, by, bw, Color{}, kDim, paper(0.25f), false);
        if (button("CANCEL", cx + bw + 14.0f, by, buttonWidth("CANCEL"), Color{}, kPaper, paper(0.7f))) cancelInstall(sel);
    } else {
        rowHead(cx, y, "01", "YOUR DISC", accent, kPaper, 1);
        text(kMono, "VERIFIED", x1, y + 12.0f, 12.0f, kSteel, 1.5f, 1);
        y += 32.0f + 16.0f; rule(y); y += 17.0f;
        rowHead(cx, y, "02", "BUILT FOR THIS PC", accent, kPaper, 1);
        text(kMono, std::string(sel.files) + " FILES", x1, y + 12.0f, 12.0f, kSteel, 1.5f, 1);
        y += 32.0f + 16.0f; rule(y); y += 17.0f;
        if (sel.shadersBuilt) {
            rowHead(cx, y, "03", "SHADERS READY", accent, kPaper, 1);
            text(kMono, pipes + " / " + pipes, x1, y + 11.0f, 13.0f, kPaper, 1.5f, 1);
            segments(cx, y + 42.0f, cw, 48, accent);
        } else {
            rowHead(cx, y, "03", "SHADERS", accent, kPaper, 3);
            text(kMono, pipes + " PIPELINES \xC2\xB7 BUILT WHEN THE GAME NEXT STARTS", x1, y + 12.0f, 12.0f, kSteel, 1.5f, 1);
            segments(cx, y + 42.0f, cw, 0, accent);
        }
        y += 42.0f + 16.0f + 16.0f; rule(y);
        if (!sel.message.empty()) text(kMono, fitted(sel.message, cw, 12.0f, 1.5f), cx, y + 12.0f, 12.0f, kRed, 1.5f);
        else if (!sel.note.empty()) text(kMono, fitted(sel.note, cw, 12.0f, 1.5f), cx, y + 12.0f, 12.0f, kSteel, 1.5f);
        const char* playLabel = sel.play ? "RUNNING" : "PLAY";
        // two rows (the user's pick of two mock-ups, 2026-12-03): the shortcuts above, the game's own actions below
        const float bw = buttonWidth(playLabel), b2 = buttonWidth("ADD TO STEAM"), b3 = buttonWidth("OPEN FOLDER");
        const float by2 = by - kButtonHeight - 14.0f;
        if (button("ADD TO STEAM", cx, by2, b2, Color{}, kPaper, paper(0.7f))) addToSteam(&sel);
        if (desktopOffered() && button("ADD TO DESKTOP", cx + b2 + 14.0f, by2, buttonWidth("ADD TO DESKTOP"), Color{}, kPaper, paper(0.7f))) addToDesktop(sel);
        if (button(playLabel, cx, by, bw, sel.play ? Color{} : accent, sel.play ? kDim : kInk, sel.play ? paper(0.25f) : Color{}, !sel.play)) startPlay(sel);
        // PLAY IN VR beside PLAY, where it is offered (vrOffered)
        float bx = cx + bw + 14.0f;
        if (sel.vr) {
            const float bv = buttonWidth("PLAY IN VR");
            if (button("PLAY IN VR", bx, by, bv, Color{}, sel.play ? kDim : kPaper, sel.play ? paper(0.25f) : accent, !sel.play)) startPlay(sel, true);
            bx += bv + 14.0f;
        }
        if (button("OPEN FOLDER", bx, by, b3, Color{}, kPaper, paper(0.7f)))
            openFolder(u8(sel.folder));
        if (button("IMPORT SAVE", bx + b3 + 14.0f, by, buttonWidth("IMPORT SAVE"), Color{}, kPaper, paper(0.7f))) {
            std::string chosen;
            if (chooseSaveFile(chosen)) offerSave(chosen);
        }
    }
    // the foot: what the controller's buttons do, and QUIT
    box(x0, sy + sh - 86.0f, x1 - x0, 1.0f, paper(0.14f));
    float hx = x0;
    const auto hint = [&](const char* key, const char* what) {
        text(kMono, key, hx, sy + sh - 60.0f, 13.0f, accent, 1.5f); hx += textWidth(kMono, key, 13.0f, 1.5f) + 9.0f;
        text(kMono, what, hx, sy + sh - 60.0f, 13.0f, kSteel, 1.5f); hx += textWidth(kMono, what, 13.0f, 1.5f) + 22.0f;
    };
    hint("A", "SELECT"); hint("B", "BACK"); hint("LB / RB", "GAME"); hint("MOUSE", "CLICK OR DROP A DISC OR A SAVE");
    const float qw = buttonWidth("QUIT"), lw = buttonWidth("ADD LAUNCHER TO STEAM");
    if (button("ADD LAUNCHER TO STEAM", x1 - qw - 14.0f - lw, sy + sh - 76.0f, lw, Color{}, kPaper, paper(0.7f))) addToSteam(nullptr);
    if (button("QUIT", x1 - qw, sy + sh - 76.0f, qw, kRed, kPaper, Color{})) run = false;
    text(kMono, "UNOFFICIAL PC PORTS. REQUIRES YOUR OWN DISCS. TIME CRISIS AND CRISIS ZONE ARE TRADEMARKS OF BANDAI NAMCO ENTERTAINMENT INC.",
         x0, sy + sh - 15.0f, 11.0f, kDim, 1.0f);
    // the panel, over everything: the sheet dimmed, a heading, two lines, its buttons
    g_mouseOff = false;
    if (g_panel.open) {
        const bool bar = g_panel.kind == 2;
        const float pw = 560.0f, ph = bar ? 232.0f : 212.0f, px = sx + std::floor((sw - pw) * 0.5f), py = sy + std::floor((sh - ph) * 0.5f) + 10.0f;
        box(sx, sy, sw, sh, Color{kGround.r, kGround.g, kGround.b, 184});
        box(px, py, pw, ph, Color{0x14, 0x16, 0x1A, 255}); box(px, py, pw, 1.0f, kPaper);
        box(px, py + 1.0f, 6.0f, ph - 1.0f, g_panel.red ? kRed : accent);
        const float tx = px + 34.0f, tw = pw - 34.0f - 28.0f;
        text(kMono, g_panel.kicker, tx, py + 26.0f, 12.0f, kSteel, 2.0f);
        text(kMedium, g_panel.title, tx, py + 44.0f, 30.0f, kPaper, 0.5f);
        text(kMono, fitted(g_panel.lines[0], tw, 12.0f, 1.5f), tx, py + 92.0f, 12.0f, kPaper, 1.5f);
        text(kMono, fitted(g_panel.lines[1], tw, 12.0f, 1.5f), tx, py + 111.0f, 12.0f, kDim, 1.5f);
        if (bar) {
            const UpdateStatus u = updateStatus();
            const float f = u.size ? std::min(1.0f, static_cast<float>(static_cast<double>(u.got) / static_cast<double>(u.size))) : 0.0f;
            box(tx, py + 140.0f, tw, 10.0f, paper(0.12f)); box(tx, py + 140.0f, tw * f, 10.0f, accent);
        }
        const float pby = py + ph - kButtonHeight - 24.0f;
        const bool live = g_frame > g_panel.openedFrame;     // not the click that opened it
        const std::string firstLabel = g_panel.question ? g_panel.yes : !g_panel.yes.empty() ? g_panel.yes : "OK";
        const char* first = firstLabel.c_str();
        const float fw = buttonWidth(first);
        const bool filled = (g_panel.question || !g_panel.red) && !bar;
        // (while it installs, the download's panel has no button: nothing can be stopped half way)
        const bool none = bar && g_panel.yes.empty();
        const bool one = !none && button(first, tx, pby, fw, filled ? accent : Color{}, filled ? kInk : kPaper, filled ? Color{} : paper(0.7f));
        const bool two = g_panel.question && button(g_panel.no.c_str(), tx + fw + 14.0f, pby, buttonWidth(g_panel.no.c_str()), Color{}, kPaper, paper(0.7f));
        if (live && (one || two)) panelAnswer(one);
    }
    return run;
}
Game* gameById(const std::string& id) { for (Game& g : g_games) if (id == g.id) return &g; return nullptr; }
}

int main(int argc, char** argv) {
    std::string shot, select, states, install, play, quitAfter, offer, scan, runId, steamTest, answer, desktopTest; bool runVr = false; double shotAfter = 0.0; int fullTest = 0;
    double quitIn = 0.0; std::string drawCount; int checkUpdateAt = 0;   // tests of drawing while covered: quit after n seconds, write how many passes drew
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string key = argv[i], value = argv[i + 1];
        if (key == "--shot") shot = value;
        else if (key == "--shot-after") shotAfter = std::atof(value.c_str());
        else if (key == "--select") select = value;
        else if (key == "--state") states = value;
        else if (key == "--install") install = value;
        else if (key == "--play") play = value;
        else if (key == "--quit-after") quitAfter = value;
        else if (key == "--full") fullTest = std::atoi(value.c_str());
        else if (key == "--offer") offer = value;
        else if (key == "--scan") scan = value;
        else if (key == "--run") runId = value;
        else if (key == "--run-vr") { runId = value; runVr = true; }
        else if (key == "--steam-add") steamTest = value;
        else if (key == "--answer") answer = value;
        else if (key == "--desktop-add") desktopTest = value;
        else if (key == "--quit-in") quitIn = std::atof(value.c_str());
        else if (key == "--draw-count") drawCount = value;
        else if (key == "--check-update") checkUpdateAt = std::atoi(value.c_str());   // test: CHECK FOR UPDATES pressed at that pass
    }
    SetTraceLogLevel(LOG_WARNING);
    g_base = GetApplicationDirectory();
    updateCleanUp(g_base);                                       // what an earlier update left

    // where each game's folder is: games\<id> beside the exe, or as launcher.ini says
    std::map<std::string, std::string> named;
    if (std::ifstream ini(g_base + "launcher.ini"); ini) {
        for (std::string line; std::getline(ini, line);) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const size_t eq = line.find('=');
            if (eq != std::string::npos && line[0] != '#') named[line.substr(0, eq)] = line.substr(eq + 1);
        }
    }
    for (int i = 0; i < kGames; ++i) {
        Game& g = g_games[i];
        g.folder = named.count(g.id) ? fs::u8path(named[g.id]) : fs::u8path(g_base) / "games" / g.id;
        readState(g);
        if (select == g.id) g_selected = i;
        const size_t at = states.find(std::string(g.id) + "=");       // the test switch
        if (at != std::string::npos) {
            const std::string v = states.substr(at + std::strlen(g.id) + 1, states.find(',', at) - at - std::strlen(g.id) - 1);
            if (v == "ready") g.state = State::Ready;
            else if (v == "new") g.state = State::New;
            else if (v.rfind("building", 0) == 0) { g.state = State::Building; g.percent = v.size() > 9 ? std::atoi(v.c_str() + 9) : 0; }
            else if (v.rfind("shaders", 0) == 0) { g.state = State::Building; g.percent = 100; g.shadersTotal = g.pipelines; g.shadersDone = g.pipelines * (v.size() > 8 ? std::atoi(v.c_str() + 8) : 0) / 100; }
        }
    }
    // Without a window: `--run <id>` (a Steam shortcut's way in) starts that game and stays until it ends;
    // `--steam-add <id|launcher>` (test) adds a shortcut and writes what it said to the file LAUNCHER_RESULT names.
    if (!runId.empty()) {
        Game* g = gameById(runId);
        if (!g) return 2;
        // LAUNCHER_TEST_RUN_TIMES=<n> (test): start it again each time it ends, n starts by one launcher
        const char* timesText = std::getenv("LAUNCHER_TEST_RUN_TIMES");
        const int times = timesText ? std::max(1, std::atoi(timesText)) : 1;
        for (int i = 0; i < times; ++i) {
            startPlay(*g, runVr);
            if (!g->play) return 1;
            while (g->play) { std::this_thread::sleep_for(std::chrono::milliseconds(200)); pollPlay(*g); }
        }
        return 0;
    }
    if (!steamTest.empty()) {
        Game* g = gameById(steamTest);
        addToSteam(g);
        Game& shown = g ? *g : g_games[g_selected];
        if (const char* file = std::getenv("LAUNCHER_RESULT")) std::ofstream(file) << (shown.message.empty() ? shown.note : "FAILED: " + shown.message) << "\n";
        return shown.message.empty() ? 0 : 1;
    }
    if (Game* g = gameById(desktopTest)) {                     // test: the shortcut with no window (LAUNCHER_DESKTOP_DIR)
        addToDesktop(*g);
        if (const char* file = std::getenv("LAUNCHER_RESULT")) std::ofstream(file) << (g->message.empty() ? g->note : "FAILED: " + g->message) << "\n";
        return g->message.empty() ? 0 : 1;
    }
    SetConfigFlags(FLAG_WINDOW_UNDECORATED | FLAG_VSYNC_HINT);
    InitWindow(static_cast<int>(kSheetW), static_cast<int>(kSheetH), "Crisis Launcher");
    SetExitKey(KEY_NULL);
    {   // In the middle of its screen, said outright. On Windows the window library does this by itself; under
        // Proton (the user's BC250, SteamOS desktop mode) the window opened in the screen's top-left corner. UNTESTED
        // there: a guess at the cause (the library's own centring not taking effect), harmless where it already works.
        const int monitor = GetCurrentMonitor(); const Vector2 at = GetMonitorPosition(monitor);
        const int mw = GetMonitorWidth(monitor), mh = GetMonitorHeight(monitor);
        if (mw > 0 && mh > 0) SetWindowPosition(static_cast<int>(at.x) + (mw - GetScreenWidth()) / 2, static_cast<int>(at.y) + (mh - GetScreenHeight()) / 2);
    }
    if (!offer.empty()) { if (saveLooksLikeOne(offer)) offerSave(offer); else offerDisc(offer); }
    if (!scan.empty()) scanFolder(scan);
    if (const size_t eq = install.find('='); eq != std::string::npos)
        if (Game* g = gameById(install.substr(0, eq))) { g_selected = static_cast<int>(g - g_games); startInstall(*g, install.substr(eq + 1)); }
    if (Game* g = gameById(play)) { g_selected = static_cast<int>(g - g_games); startPlay(*g); }
    bool playStarted = gameById(play) && gameById(play)->play;

    int frames = 0, drawn = 0; bool run = true;
    const double started = GetTime();
    while (run && !WindowShouldClose()) {
        const float w = static_cast<float>(GetScreenWidth()), h = static_cast<float>(GetScreenHeight());
        const float scale = std::min(w / kSheetW, h / kSheetH);
        if (scale != g_scale) { for (auto& f : g_fonts) UnloadFont(f.second.font); g_fonts.clear(); g_scale = scale; }
        g_sheetW = w / g_scale; g_sheetH = h / g_scale;
        g_ox = -kSheetX * g_scale; g_oy = -kSheetY * g_scale;
        bool installing = false, playing = false;
        for (Game& g : g_games) { pollInstall(g); pollPrepare(g); pollPlay(g); installing |= g.install != nullptr || g.prepare != nullptr; playing |= g.play != nullptr; }
        // Keyboard and controller. The controller is read through SDL or XInput (pad.cpp), never raylib's own
        // joystick layer (pad.h says why). Only while the launcher's window is in front (a game being played must
        // not move the launcher), and a press counts only after the controller has been seen with nothing held, so
        // a button down as the launcher starts, or as it comes back to the front, does nothing.
        //   up / down, LB / RB: the game; A or Enter: the game's main action (choose a disc image, install, play);
        //   B: cancel an install.
        const bool testing = !shot.empty() || !quitAfter.empty();
        {
            static unsigned before = 0; static bool armed = false;
            const unsigned held = padHeld();
            if (!IsWindowFocused()) armed = false; else if (held == 0) armed = true;
            const unsigned pressed = armed ? held & ~before : 0;
            before = held;
            int move = 0;
            if (IsKeyPressed(KEY_DOWN) || (pressed & (kPadDown | kPadRB))) move = 1;
            if (IsKeyPressed(KEY_UP) || (pressed & (kPadUp | kPadLB))) move = -1;
            if (g_panel.open) {
                // the panel takes the keys and the controller: Enter or A its first button, Escape or B the way out
                const bool installing = g_panel.kind == 2 && g_panel.yes.empty();
                if (!answer.empty() && g_frame == g_panel.openedFrame + 3 && g_panel.question) panelAnswer(answer == "yes");
                else if (!testing && g_panel.kind != 2 && (IsKeyPressed(KEY_ENTER) || (pressed & kPadA))) panelAnswer(true);
                else if (!testing && !installing && (IsKeyPressed(KEY_ESCAPE) || (pressed & kPadB))) panelAnswer(false);
            } else if (!testing) {
                g_selected = (g_selected + move + kGames) % kGames;
                Game& g = g_games[g_selected];
                if (IsKeyPressed(KEY_ENTER) || (pressed & kPadA)) {
                    if (g.state == State::Ready) startPlay(g);
                    else if (g.state == State::New && !g.disc.empty()) startInstall(g, g.disc);
                    else if (g.state == State::New) { std::string chosen; if (chooseDiscImage(chosen)) offerDisc(chosen); }
                }
                if ((pressed & kPadB) && g.state == State::Building) cancelInstall(g);
            }
        }
        if (IsFileDropped()) {
            const FilePathList list = LoadDroppedFiles();
            if (list.count > 0 && !g_panel.open) { if (saveLooksLikeOne(list.paths[0])) offerSave(list.paths[0]); else offerDisc(list.paths[0]); }
            UnloadDroppedFiles(list);
        }
        // Moving the window: held by the title's band (not by the controls); a double
        // click there, like the middle control, switches between the window and the whole screen.
        {
            // The move itself is Windows' own (proc.cpp, moveWindowWithMouse), as for a window with a title bar: it
            // follows the pointer at the rate of the mouse, not of the launcher's frames, and snaps to screen
            // edges. Two earlier ways were the launcher's own and are gone: following the pointer's place inside
            // the window (stale after each move: the window slid and overshot), then its place on the screen
            // (exact, but one or two frames behind: measured 14.6 ms, and the user saw "a little bit of lag").
            static double lastPress = -1.0;
            const bool full = g_fullScreen;
            const bool grip = mouseIn(kSheetX, kSheetY, g_sheetW, 134.0f) && !mouseIn(ctlX() - 4.0f, kSheetY, g_sheetW, kCtlH + 16.0f) &&
                              !mouseIn(g_updateBox[0], g_updateBox[1], g_updateBox[2], g_updateBox[3]);
            // (also in a test run: the user tried to move a window that an automatic install had opened, 2026-11-30)
            if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && grip) {
                const bool second = GetTime() - lastPress < 0.35;
                lastPress = GetTime();
                if (second) g_wantFullScreen = true;
                else if (!full) moveWindowWithMouse(GetWindowHandle());
            }
        }
        // the update, each pass (also while the window is covered); a test press of CHECK FOR UPDATES
        if (checkUpdateAt > 0 && frames == checkUpdateAt) updateCheck(LAUNCHER_VERSION);
        updatePoll();
        if (g_quitForUpdate) break;
        // Drawn only while the window is in front, or when what it shows has changed (GitHub issue 3: the launcher
        // stopped responding after a few minutes behind another program). Behind other windows a pass only reads
        // input and waits 50 ms, so no picture is presented while the window is covered.
        static std::string shown; static bool wasFocused = false;
        const bool focused = IsWindowFocused();
        std::string now = std::to_string(g_selected) + '|' + (g_panel.open ? g_panel.title + g_panel.lines[0] + g_panel.lines[1] : "") + '|' +
                          std::to_string(GetScreenWidth()) + 'x' + std::to_string(GetScreenHeight());
        for (const Game& g : g_games)
            now += '|' + std::to_string(static_cast<int>(g.state)) + ',' + std::to_string(g.percent) + ',' + std::to_string(g.step) + ',' + g.stepText + ',' +
                   std::to_string(g.shadersDone) + '/' + std::to_string(g.shadersTotal) + ',' + g.message + ',' + g.note + ',' + g.disc + ',' +
                   (g.play ? "p" : "") + (g.install ? "i" : "") + (g.prepare ? "s" : "");
        if (focused || !shot.empty() || frames < 8 || focused != wasFocused || now != shown) {
            BeginDrawing();
            run = draw();
            // a hairline round the window, so its edge shows on a dark desktop
            DrawRectangleLines(0, 0, GetScreenWidth(), GetScreenHeight(), paper(0.22f));
            EndDrawing();
            shown = std::move(now); ++drawn;
        } else {
            PollInputEvents();
            WaitTime(0.05);
        }
        wasFocused = focused;
        if (quitIn > 0.0 && GetTime() - started >= quitIn) break;
        if (g_wantMinimise) { g_wantMinimise = false; MinimizeWindow(); }
        // Full screen and back, done here: the window stays the launcher's own (never decorated) and is given the
        // monitor's place and size, then its own again. Not raylib's ToggleBorderlessWindowed: coming back from it,
        // the window had Windows' title bar (the user's picture, 2026-11-30).
        if (g_wantFullScreen || (fullTest > 0 && frames % 40 == 20)) {
            static Vector2 backAt{};
            g_wantFullScreen = false; if (fullTest > 0) --fullTest;
            if (!g_fullScreen) {
                backAt = GetWindowPosition();
                const int monitor = GetCurrentMonitor(); const Vector2 at = GetMonitorPosition(monitor);
                SetWindowPosition(static_cast<int>(at.x), static_cast<int>(at.y));
                SetWindowSize(GetMonitorWidth(monitor), GetMonitorHeight(monitor));
            } else {
                SetWindowSize(static_cast<int>(kSheetW), static_cast<int>(kSheetH));
                SetWindowPosition(static_cast<int>(backAt.x), static_cast<int>(backAt.y));
            }
            g_fullScreen = !g_fullScreen;
        }
        ++frames; g_frame = frames;
        if (!shot.empty() && (shotAfter > 0.0 ? GetTime() - started >= shotAfter : frames == 8)) { {
            // Drawn once more into a picture of its own, not read back from the window: an overlay another program
            // draws over the window (the orange FPS box on the development PC) covered the title in window pictures,
            // and the window read-back was the wrong size on a scaled display. The path is used as given.
            RenderTexture2D target = LoadRenderTexture(GetScreenWidth(), GetScreenHeight());
            BeginTextureMode(target); draw(); EndTextureMode();
            Image image = LoadImageFromTexture(target.texture);
            ImageFlipVertical(&image);
            // no transparency in the file: blended drawing leaves the picture's alpha below 1 where text and faint
            // shapes are, and a viewer then shows those places wrongly (2026-11-30: ink text on an accent looked red)
            ImageFormat(&image, PIXELFORMAT_UNCOMPRESSED_R8G8B8);
            ExportImage(image, shot.c_str());
            UnloadImage(image); UnloadRenderTexture(target);
            } shot.clear(); if (quitAfter.empty()) break; }
        if (quitAfter == "install" && !installing && frames > 8) break;
        if (quitAfter == "play" && playStarted && !playing) break;
        if (quitAfter == "play" && !playStarted && frames > 8) break;
    }
    if (!drawCount.empty()) { std::ofstream out(drawCount); out << "passes " << frames << " drawn " << drawn << " seconds " << GetTime() - started << "\n"; }
    for (Game& g : g_games) { if (g.install) { runStop(g.install); runFree(g.install); } if (g.prepare) { runStop(g.prepare); runFree(g.prepare); } if (g.play) runFree(g.play); }
    for (auto& f : g_fonts) UnloadFont(f.second.font);
    CloseWindow();
    return 0;
}
