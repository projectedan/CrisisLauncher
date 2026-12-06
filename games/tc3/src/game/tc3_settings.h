// Options that can change while the game runs (the Quick Menu sets them; tc3_quick_menu.cpp holds and saves them).
// Start-up values: the saved file (tc3_settings.ini beside the project), then the launcher's environment switches.
#pragma once
#include <atomic>
#include <cstdint>

enum { kBindTrigger, kBindAction, kBindStart, kBindSelect, kBindUp, kBindDown, kBindLeft, kBindRight, kTc3Binds };
// The controller's and the Wii Remote's tables have one more action: the Quick Menu (the keyboard's is F1, fixed).
constexpr int kBindMenu = kTc3Binds, kTc3PadBinds = kTc3Binds + 1;
// A slot of those tables holds one button (the device's own bit: kPad* in tc3_pad.h, kWii* in tc3_wiimote.h), 0 for
// empty, or for the controller this value: Back and Start pressed together.
constexpr int kTc3PadChord = 0x10000;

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
    // The controller's and the Wii Remote's buttons (2026-12-03, GitHub issue 1: the Quick Menu on the remote's minus
    // button): two slots an action as the keyboard has, in the order above with the Quick Menu last (kTc3PadBinds).
    // The values here are what the layouts were while they were fixed. A button in no slot keeps what it did then
    // where that was the gun's B or C (tc3_guncon.cpp: the controller's A and B, its shoulder buttons and triggers;
    // the remote's 1 and 2), which in play do what the action button does.
    //                                     trigger           action            start         select        up            down
    std::atomic<int> padBind[kTc3PadBinds][2] = {{{0x0800}, {0x0200}}, {{0x4000}, {0x8000}}, {{0x0010}, {0}}, {{0x0020}, {0}}, {{0x0001}, {0}}, {{0x0002}, {0}},
                                                 {{0x0004}, {0}}, {{0x0008}, {0}}, {{kTc3PadChord}, {0}}};   // left, right, the Quick Menu
    // The VR controller's table, the same way (tc3_vr.h's kTc3Vr... bits): trigger; grip, A or X; B or Y; no Select;
    // the thumbstick's four ways; the Quick Menu on the thumbstick's click and the left controller's menu button.
    std::atomic<int> vrBind[kTc3PadBinds][2] = {{{1}, {0}}, {{2}, {4}}, {{8}, {0}}, {{0}, {0}}, {{32}, {0}}, {{64}, {0}}, {{128}, {0}}, {{256}, {0}}, {{16}, {512}}};
    // In VR: the action button is held for as long as the gun points at the screen and let go when it points away
    // (the user, 2026-12-05), so hiding and reloading is aiming off the screen. 0 off, 1 on.
    std::atomic<int> vrAutoCover{1};
    // In VR, DISPLAY's SMOOTH MOTION: each headset picture is a mix of the game's two newest by how far the time
    // is between them. Evens out a 60-a-second game in a headset at 72, 80 or 90 at the price of doubled edges and
    // about 8 ms; not used when the headset's rate is a multiple of 60. 0 off, 1 on.
    std::atomic<int> vrSmooth{0};
    // The Quick Menu's VR tab (tc3_vr.cpp uses them): the virtual screen's width and its distance in centimetres
    // (200..1600, 150..1600; they were up to 800 until the user "maxed out" both, 2026-12-05), its curve (0 flat,
    // 1 slight, 2 strong), the gun's tilt in degrees + 60 (0..90: the barrel tipped 60 down to 30 up; it was 30 each
    // way, and the user wanted "more bottom end"), the other hand as a second gun (0 off, 1 on), and the gun hand
    // (0 left, 1 right).
    std::atomic<int> vrSize{400}, vrDistance{420}, vrCurve{0}, vrGunTilt{60}, vrDoubleGun{0}, vrGunHand{1};
    std::atomic<int> wiiBind[kTc3PadBinds][2] = {{{0x0400}, {0}}, {{0x0800}, {0}}, {{0x0010}, {0}}, {{0x1000}, {0}}, {{0x0008}, {0}}, {{0x0004}, {0}},
                                                 {{0x0001}, {0}}, {{0x0002}, {0}}, {{0x8000}, {0}}};
    // No longer a setting of its own (it was the CONTROLS page's TRIGGER BUTTONS line: 1 = LB and LT the trigger): a
    // saved 1 is carried into padBind once, when the file is read (tc3_quick_menu.cpp), and it is saved as 0.
    std::atomic<int> padSwapSides{0};
    std::atomic<int> padAim{0};           // the controller's stick: 0 snap (returns to the middle), 1 free (stays where it is left)
    // The Wii Remote's aim calibration (the REMOTE page's CALIBRATE AIM): when wiiCalOn is 1 the picture position is
    // u = c0 + c1*p + c2*q, v = c3 + c4*p + c5*q from the remote's raw pointer (p, q), in millionths.
    // wiiCalOn / wiiCal are remote 1's, wiiCalOn2 / wiiCal2 remote 2's: each remote is calibrated by itself (the two
    // players stand in different places; 2026-12-05, GitHub issue 12).
    std::atomic<int> wiiCalOn{0};
    std::atomic<int> wiiCal[6] = {{500000}, {2000000}, {0}, {500000}, {0}, {2000000}};
    // The seats the GUNS / PLAYERS page's APPLY last set (2026-12-06, GitHub issue 7), taken again at each start:
    // each seat's device number + 1 (0: none saved; player 1 none = the device used last), and for a mouse by itself
    // the key of which physical device it was (Tc3RawMouse::key; device numbers of mice change from start to start).
    std::atomic<int> seatOne{0}, seatTwo{0}, seatOneKey{0}, seatTwoKey{0};
    std::atomic<int> wiiCalOn2{0};
    // Gun 2's (player 2's) own tables (2026-12-06, GitHub issue 14: two GUN4IRs send different keys). The tables above
    // are gun 1's. The VR controller's stays one (one headset, one player's hands). Filled from gun 1's when the
    // settings file has none of them (tc3_quick_menu.cpp, load).
    std::atomic<int> bind2[kTc3Binds][2]{}, padBind2[kTc3PadBinds][2]{}, wiiBind2[kTc3PadBinds][2]{};
    std::atomic<int> wiiCal2[6] = {{500000}, {2000000}, {0}, {500000}, {0}, {2000000}};
    std::atomic<int> padGyro{0};          // the controller's gyroscope moves the crosshair: 0 off, 1 on
    std::atomic<int> padGyroSpeed{2};     // 0..4: how far the crosshair goes for a turn of the controller
    std::atomic<int> padGyroHold{0};      // how the controller is held for the gyroscope: 0 flat, 1 upright in the right hand (its right end up), 2 upright in the left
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
uint16_t tc3PadToGun(uint16_t pad, int gun = 0);   // tc3_guncon.cpp: the controller's buttons as the GunCon's report bits (gun 0 padBind, 1 padBind2)
uint16_t tc3WiiToGun(uint16_t wii, int gun = 0);   // the Wii Remote's, the same way (wiiBind, wiiBind2)
bool tc3GunconWiiTrigger(uint16_t wii, int gun = 0);   // those buttons pull that gun's trigger (the Wii Remote's calibration targets)
// A gun's own tables (0 gun 1, 1 gun 2): its keys and mouse buttons, its controller's, its Wii Remote's
inline std::atomic<int> (*tc3KeysOf(Tc3Settings& s, int gun))[2] { return gun ? s.bind2 : s.bind; }
inline std::atomic<int> (*tc3PadOf(Tc3Settings& s, int gun))[2] { return gun ? s.padBind2 : s.padBind; }
inline std::atomic<int> (*tc3WiiOf(Tc3Settings& s, int gun))[2] { return gun ? s.wiiBind2 : s.wiiBind; }
bool tc3GunconPadGyro();                  // the controller has a gyroscope
bool tc3GunconPadConnected();             // a controller is there (tc3_guncon.cpp)
bool tc3QuickMenuCalibrating();           // the Wii Remote's calibration targets are up: no crosshair
bool tc3QuickMenuOpen();                  // the gun reports nothing to the game while the menu is open
void tc3QuickMenuClose();                 // closes it at its next look (the VR thumbstick held to recenter)
// The seats' devices (tc3_guncon.cpp, the GUNS / PLAYERS page): 0 the mouse and keyboard, 1 the controller, 2 the Wii
// Remote, 5 the second Wii Remote, and from kTc3MouseFirst each mouse-like device by itself, in the order heard from.
constexpr int kTc3MouseFirst = 8, kTc3Mice = 8, kTc3SeatDevices = kTc3MouseFirst + kTc3Mice;
struct Tc3MouseName { char name[48]; int key; };
int tc3GunconMice(Tc3MouseName* out, int max);   // the mouse-like devices heard so far, by their device numbers' order
bool tc3MenuShotHaze();                   // the game's own file (src/game/*_menu_accent.cpp): the Display page shows SHOT HAZE
bool tc3MenuTwoGuns();                    // the same file: the second seat is one player's second gun, not a second player
