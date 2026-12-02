// Options that can change while the game runs (the Quick Menu sets them; tc3_quick_menu.cpp holds and saves them).
// Start-up values: the saved file (tc3_settings.ini beside the project), then the launcher's environment switches.
#pragma once
#include <atomic>
#include <cstdint>

enum { kBindTrigger, kBindAction, kBindStart, kBindSelect, kBindUp, kBindDown, kBindLeft, kBindRight, kTc3Binds };

struct Tc3Settings {
    std::atomic<int> crosshair{1};        // 0 off, 1 on
    std::atomic<int> trail{0};            // 0 off, 1 on
    std::atomic<int> glow{1};             // no longer used (the white glow, replaced by `style` 2026-11-30); still read and saved
    std::atomic<int> size{1};             // 0..3: 75, 100, 125, 150 %
    std::atomic<int> glowLevel{1};        // no longer used, as `glow`
    // The crosshair's look (the user, 2026-11-30, from a sheet of mock-ups: "I don't love the glow"): 0 plain (the
    // coloured lines with their dark edge), 1 edge (a thin hard white outline around that), 2 glow (a soft glow in the
    // gun's own colour), 3 shade (a soft dark shadow down and to the right), 4 white (white lines, the gun's colour
    // as their edge), 5 bold (thicker lines and dot).
    std::atomic<int> style{1};
    std::atomic<int> trailLength{1};      // 0 short, 1 medium, 2 long
    // Each gun's crosshair colour (the CROSSHAIR page; the user, 2026-11-27): an index into tc3CrosshairRgb.
    std::atomic<int> colour[2] = {{0}, {1}};
    std::atomic<int> shotFlash{0};        // 0 off (the port's default), 1 on: the screen flash on every shot
    // [cz] the faint white haze over the screen on each round of held automatic fire (Crisis Zone): 1 on (the game's
    // own look), 0 off. Only games whose menu shows the row (tc3MenuShotHaze) use it.
    std::atomic<int> shotHaze{1};
    // Keyboard and mouse bindings for the gun: two slots an action, Windows virtual-key codes (1 and 2 are the left
    // and right mouse buttons), 0 = empty. Order: trigger, action (the gun's A), start, select, d-pad up, down, left,
    // right (kTc3Binds). No weapon-change key (2026-11-20): with a GunCon the game changes weapon when the trigger is
    // pulled in cover.
    std::atomic<int> bind[kTc3Binds][2] = {{{1}, {0}}, {{2}, {0x20}}, {{0x1B}, {0}}, {{9}, {0}}, {{'W'}, {0}}, {{'S'}, {0}}, {{'A'}, {0}}, {{'D'}, {0}}};
    // The controller's layout is fixed (user, 2026-11-20; tc3_guncon.cpp padToGun): RB and RT the trigger, X and Y the
    // gun's A, B and A the gun's B, LB and LT the gun's C, the d-pad the gun's d-pad, Start and Back the gun's Start and
    // Select. padSwapSides 1: LB and LT the trigger, RB and RT the gun's C (the CONTROLS page's TRIGGER line, shown
    // with the controller in use).
    std::atomic<int> padSwapSides{0};
    std::atomic<int> padAim{0};           // the controller's stick: 0 snap (returns to the middle), 1 free (stays where it is left)
    // The Wii Remote's aim calibration (the REMOTE page's CALIBRATE AIM): when wiiCalOn is 1 the picture position is
    // u = c0 + c1*p + c2*q, v = c3 + c4*p + c5*q from the remote's raw pointer (p, q), in millionths.
    std::atomic<int> wiiCalOn{0};
    std::atomic<int> wiiCal[6] = {{500000}, {2000000}, {0}, {500000}, {0}, {2000000}};
    std::atomic<int> padGyro{0};          // the controller's gyroscope moves the crosshair: 0 off, 1 on
    std::atomic<int> padGyroSpeed{2};     // 0..4: how far the crosshair goes for a turn of the controller
    std::atomic<int> padSpeed{2};         // 0..4: how fast the stick moves the crosshair, both ways of aiming
    std::atomic<int> vsync{1};            // display sync: 1 on (whole frames, no tearing), 0 off (frames go out at once: least delay, may tear in borderless)
    std::atomic<int> aspect{0};           // 0: the 4:3 picture, bars beside it; 1: stretched to fill a 16:9 window
    std::atomic<int> windowMode{0};       // 0 windowed, 1 borderless (the whole screen)
    std::atomic<int> resolution{-1};      // 0 original, 1 desktop, 2 720p, 3 1080p, 4 1440p, 5 4K; -1 = as started
};
Tc3Settings& tc3Settings();
// The crosshair colours on offer: red (gun 1's at first), blue (gun 2's), green, yellow, pink, white.
constexpr int kTc3CrosshairColours = 6;
struct Tc3Rgb { uint8_t r, g, b; };
constexpr Tc3Rgb tc3CrosshairRgb(int i) {
    constexpr Tc3Rgb k[kTc3CrosshairColours] = {{255, 40, 40}, {50, 130, 255}, {60, 220, 90}, {255, 214, 10}, {255, 95, 210}, {255, 255, 255}};
    return k[i >= 0 && i < kTc3CrosshairColours ? i : 0];
}
// The renderer's scale (1..8 times 640x448) for a resolution setting and a window height; 0 for "as started".
int tc3ResolutionScale(int resolution, int windowHeight);
void tc3SettingsLoad();                   // reads the saved file once; safe to call from any thread before use
// How much our own drawing must be narrowed so that it is not stretched with the picture: 1 normally, the picture's
// 4:3 over the window's shape when the picture is stretched to fill the window.
double tc3PictureSquash();
bool tc3QuickMenuSharp();                 // the menu is open and drawn by the renderer's overlay, over the picture
int tc3GunconSource();                    // which device aims now: 0 mouse, 1 controller (the one touched last)
int tc3GunconPadButtons();                // the controller's buttons held now (0 when the window is not in front)
uint16_t tc3PadToGun(uint16_t pad, bool swapSides); // tc3_guncon.cpp: the controller's buttons as the GunCon's report bits
bool tc3GunconPadGyro();                  // the controller has a gyroscope
bool tc3GunconPadConnected();             // a controller is there (tc3_guncon.cpp)
bool tc3QuickMenuCalibrating();           // the Wii Remote's calibration targets are up: no crosshair
bool tc3QuickMenuOpen();                  // the gun reports nothing to the game while the menu is open
bool tc3MenuShotHaze();                   // the game's own file (src/game/*_menu_accent.cpp): the Display page shows SHOT HAZE
bool tc3MenuTwoGuns();                    // the same file: the second seat is one player's second gun, not a second player
