// The pretend GunCon 2's input (on by default since 2026-11-27; TC3_GUNCON=0 turns it off). The IOP emulator's usbd layer (iop_emulator.cpp, dispatchUsbGun)
// plays the gun on the USB bus and asks here, once per report (every 8 ms), where the gun points and which buttons
// are down. All aiming devices are meant to end up here: one position in the picture, one set of buttons.
//
// Mouse and keyboard (user's mapping, 2026-11-15), read only while the game's window is in front:
//   left button           trigger
//   right button, Space   A (the action button: reload / take cover)
//   (no weapon change: Time Crisis 3's E / X / Wii 1 macro was removed, user, 2026-11-17: overlapping inputs)
//   W A S D               the gun's d-pad (in play the game treats it as the action button too)
//   Esc                   Start        Tab   Select
// The aim is the pointer's place in the 4:3 picture, in the gun's own units as PCSX2's guncon2.cpp computes them for
// SLUS-20645 (scale 90.25% x 97.5%, centre 390,154, screen 640x240). Outside the picture the gun reports (0, 0),
// which the game takes for "pointing off the screen". The game's offsets are subtracted afterwards by the USB layer.
//
// A controller (tc3_pad.cpp), also only while the game's window is in front. Its buttons are a table of two slots an
// action, set on the CONTROLS page (Tc3Settings::padBind, tc3PadToGun below; 2026-12-03, GitHub issue 1: until then
// the layout was fixed but for which shoulder pair was the trigger). As it starts:
//   RT, RB                the trigger
//   X, Y                  the gun's A            B, A              the gun's B (while in no slot)
//   LB, LT                the gun's C (while in no slot; so are RB and RT when taken out of theirs)
//   d-pad                 the gun's d-pad        Start             Start              Back              Select
// In play the game treats A, B, C and the d-pad alike as the action button (reload / take cover).
//   Back + Start          the Quick Menu (the table's last action; while the pair is that, Start is held back
//                         while Back is down)
//   either stick          the aim, one of two ways (Quick Menu, GAMEPAD page), dead zone 15% in both:
//                         SNAP: the stick's deflection is the crosshair's distance from the middle of the picture
//                         (a full push reaches the edge, corners included); it returns to the middle when the
//                         stick is let go. The crosshair follows the stick with an ease whose time is the speed
//                         setting (90, 60, 35, 20, 10 ms).
//                         FREE: the stick moves the crosshair and it stays where it is left; a full push moves it
//                         0.5, 0.8, 1.2, 1.7 or 2.4 picture widths a second (the speed setting), the push squared
//                         so that small pushes are fine movements. It starts from where the mouse left it.
//   the gyroscope         GYRO AIM on (pads that have one, read through SDL): turning the controller moves the
//                         crosshair, like a mouse; 1, 1.5, 2, 3 or 4.5 picture widths for a radian (57 degrees)
//                         of turn (GYRO SPEED). Yaw moves it sideways and pitch up and down. The stick then
//                         always works the FREE way, for the big moves, and clicking the right stick puts the
//                         crosshair back in the middle. Signs and rates are first guesses (2026-11-15).
//                         While the Quick Menu is open the stick is always FREE (user, 2026-11-15): an option
//                         cannot be shot with a crosshair that springs back to the middle.
// A Wii Remote (tc3_wiimote.cpp), pointed at a sensor bar: its pointer is the aim, and pointing off the picture
// is pointing off the screen, as with the real gun. Its buttons are a table too (Tc3Settings::wiiBind); as it starts:
//   B (underneath)        trigger            A                 the gun's A (the action button)
//   1, 2                  the gun's B, C (while in no slot)    d-pad    the gun's d-pad
//   +                     Start              -                 Select      Home   the Quick Menu
// Which device aims: the one touched last (for the remote: a button, or its pointer moving). A stick pushed or a pad button pressed hands the aim to the controller;
// the mouse moved or clicked hands it back. Buttons of both always work.
//   TC3_AIM_LOG=1         test: the aim (source, u, v) ten times a second on stderr, and whether each seat has W (Up)
//   TC3_SEATS_TEST=a:b    test: devices a and b (seat device numbers) in the two seats, as the PLAYERS page's APPLY would
//
// Calibration: with a gun connected the game opens on its calibration screen (FUN_001258d0). Unless
// TC3_GUNCON_AUTOCAL=0, it is answered here: when the game waits for the calibration shot (state [gp-0x74F8] = 3,
// device kind [gp-0x7520] = 0x81, step [gp-0x751C] = 11) the gun fires one at the screen centre the way a real gun
// does (trigger held 12 reports, the last 5 reporting (0, 0) for the black frame the game shows), and when the game
// then offers test shots (step 12) the gun presses A to finish.
#define NOMINMAX
#include <windows.h>
#include "ps2_runtime.h"
#include "tc3_settings.h"
#include "tc3_vr.h"
#include "tc3_pad.h"
#include "tc3_wiimote.h"
#include "tc3_rawmouse.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <thread>
#include <vector>

namespace {
// [tc2-recomp] Time Crisis II's gp (Time Crisis 3's was 0x004420F0). Its calibration state machine (FUN_00211e20,
// per player FUN_00212250) is Time Crisis 3's: state [gp-0x1BC0] (3 = per-player calibration, 0x3E8/0x3E9 end),
// device kind [gp-0x1BAC] (0x81 = GunCon 2), step [gp-0x1BB4] (11 waiting for the calibration shot, 12 "End: press
// A or B", 0x63 done). Measured in RAM dumps of a scripted run, 2026-11-16: step 11 before the shot, 12 after.
constexpr uint32_t kGp = 0x00484270u;
constexpr uint32_t kCalState = 0x1BC0u, kCalKind = 0x1BACu, kCalStep = 0x1BB4u;
uint32_t gpWord(const uint8_t* rdram, uint32_t below) { uint32_t v; std::memcpy(&v, rdram + kGp - below, 4); return v; }
std::atomic<bool> g_autoCalibrating{false};   // the Quick Menu's "automatic calibration" notice (from Crisis Zone, 2026-11-21)
const auto g_processStart = std::chrono::steady_clock::now();   // for the times in the calibration log lines

// Report bits (active low on the wire; set here = pressed).
constexpr uint16_t kC = 1u << 1, kB = 1u << 2, kA = 1u << 3, kUp = 1u << 4, kRight = 1u << 5, kDown = 1u << 6, kLeft = 1u << 7,
                   kTrigger = 1u << 13, kSelect = 1u << 14, kStart = 1u << 15;
constexpr int kCentreX = 390, kCentreY = 154;

bool down(int key) { return (GetAsyncKeyState(key) & 0x8000) != 0; }

// The window in front, if it is this process's (the game window), with its client size.
HWND gameWindowInFront(RECT& client) {
    const HWND front = GetForegroundWindow();
    DWORD pid = 0;
    if (!front || !GetWindowThreadProcessId(front, &pid) || pid != GetCurrentProcessId()) return nullptr;
    if (!GetClientRect(front, &client) || client.right <= 0 || client.bottom <= 0) return nullptr;
    return front;
}

// The last report handed to the game (buttons << 32 | y << 16 | x), for the aim trace's F7 file.
std::atomic<uint64_t> g_lastReport{0};

void put(uint8_t report[6], uint16_t pressed, int x, int y) {
    g_lastReport.store((static_cast<uint64_t>(pressed) << 32) | (static_cast<uint64_t>(y & 0xFFFF) << 16) | static_cast<uint64_t>(x & 0xFFFF),
                       std::memory_order_relaxed);
    const uint16_t wire = static_cast<uint16_t>(~pressed);
    report[0] = static_cast<uint8_t>(wire); report[1] = static_cast<uint8_t>(wire >> 8);
    report[2] = static_cast<uint8_t>(x); report[3] = static_cast<uint8_t>(x >> 8);
    report[4] = static_cast<uint8_t>(y); report[5] = static_cast<uint8_t>(y >> 8);
}

// The controller's and the Wii Remote's button tables (Tc3Settings::padBind and wiiBind, set on the Quick Menu's
// CONTROLS page; 2026-12-03, GitHub issue 1). The gun's report bit for each of the table's actions:
constexpr uint16_t kGunOf[kTc3Binds] = {kTrigger, kA, kStart, kSelect, kUp, kDown, kLeft, kRight};
// The device's buttons in an action's two slots (the controller's Back + Start pair is not one button: chordIn).
uint16_t boundTo(std::atomic<int> table[][2], int action) {
    uint16_t mask = 0;
    for (int j = 0; j < 2; ++j) {
        const int v = table[action][j].load(std::memory_order_relaxed);
        if (v > 0 && v < kTc3PadChord) mask |= static_cast<uint16_t>(v);
    }
    return mask;
}
bool chordIn(std::atomic<int> table[][2], int action) {
    return table[action][0].load(std::memory_order_relaxed) == kTc3PadChord || table[action][1].load(std::memory_order_relaxed) == kTc3PadChord;
}
// A device's buttons as the gun's report bits: what the table says, and for a button in no slot what the fixed layout
// gave it where that was the gun's B or C (`asB`, `asC`), so that nothing a player used before the tables stops working.
uint16_t tableToGun(std::atomic<int> table[][2], uint16_t raw, uint16_t asB, uint16_t asC) {
    uint16_t gun = 0, bound = 0;
    for (int i = 0; i < kTc3PadBinds; ++i) {
        const uint16_t mask = boundTo(table, i);
        bound |= mask;
        if (i < kTc3Binds && (raw & mask)) gun |= kGunOf[i];
    }
    const uint16_t loose = raw & static_cast<uint16_t>(~bound);
    if (loose & asB) gun |= kB;
    if (loose & asC) gun |= kC;
    return gun;
}
// The Quick Menu's button or buttons are down.
bool padMenuHeld(uint16_t pad, int gun = 0) {
    Tc3Settings& s = tc3Settings();
    std::atomic<int>(*table)[2] = tc3PadOf(s, gun);
    return (pad & boundTo(table, kBindMenu)) != 0 || (chordIn(table, kBindMenu) && (pad & kPadBack) != 0 && (pad & kPadStart) != 0);
}
bool wiiMenuHeld(uint16_t wii, int gun = 0) { return (wii & boundTo(tc3WiiOf(tc3Settings(), gun), kBindMenu)) != 0; }
}

namespace {
// A place in the window (its own pixels) as a place in the picture. False outside the picture.
bool pictureAt(const RECT& client, double x, double y, double& u, double& v) {
    double pw = client.right, ph = client.bottom;                // the renderer letterboxes the picture to 4:3,
    if (tc3Settings().aspect.load() == 0) {                      // unless it is set to fill the window
        if (pw * 3.0 > ph * 4.0) pw = ph * 4.0 / 3.0; else ph = pw * 3.0 / 4.0;
    }
    const double left = (client.right - pw) * 0.5, top = (client.bottom - ph) * 0.5;
    u = (x + 0.5 - left) / pw; v = (y + 0.5 - top) / ph;
    return u >= 0.0 && u < 1.0 && v >= 0.0 && v < 1.0;
}
// The mouse pointer's place in the picture.
bool mouseAim(double& u, double& v) {
    RECT client{};
    const HWND window = gameWindowInFront(client);
    if (!window) return false;
    POINT p{};
    if (!GetCursorPos(&p) || !ScreenToClient(window, &p)) return false;
    return pictureAt(client, p.x, p.y, u, v);
}
// One mouse's own place in the picture (two mice as two guns, 2026-12-03, GitHub issue 7; tc3_rawmouse.cpp hears
// each mouse by itself). A device that reports positions (a light gun) points where it says, on the main screen or
// across the desktop. One that reports movements has a pointer of its own here, kept inside the window: it starts
// in the middle when the mouse takes a seat (or has not been asked for half a second) and moves a pixel a count,
// without Windows's pointer speed and acceleration, which belong to the one shared pointer.
bool rawAim(HWND window, const RECT& shown, int index, const Tc3RawMouse& mouse, double& u, double& v) {
    static double x[kTc3Mice] = {}, y[kTc3Mice] = {};
    static int64_t dx[kTc3Mice] = {}, dy[kTc3Mice] = {};
    static auto asked = std::chrono::steady_clock::time_point{};
    static std::chrono::steady_clock::time_point last[kTc3Mice] = {asked};
    // (TC3_RAWMOUSE_TEST=1, test: with no window in front, as in a background run, a window of 640 x 480 is supposed)
    static const bool test = [] { const char* e = std::getenv("TC3_RAWMOUSE_TEST"); return e && e[0] == '1'; }();
    if (index < 0 || index >= kTc3Mice || (!window && !test)) return false;
    RECT supposed{0, 0, 640, 480};
    const RECT& client = window ? shown : supposed;
    const auto now = std::chrono::steady_clock::now();
    if (mouse.absolute) {
        POINT origin{0, 0};
        if (!window || !ClientToScreen(window, &origin)) return false;
        const double sx = mouse.desktop ? GetSystemMetrics(SM_XVIRTUALSCREEN) + mouse.x * GetSystemMetrics(SM_CXVIRTUALSCREEN) : mouse.x * GetSystemMetrics(SM_CXSCREEN);
        const double sy = mouse.desktop ? GetSystemMetrics(SM_YVIRTUALSCREEN) + mouse.y * GetSystemMetrics(SM_CYVIRTUALSCREEN) : mouse.y * GetSystemMetrics(SM_CYSCREEN);
        return pictureAt(client, sx - origin.x, sy - origin.y, u, v);
    }
    if (now - last[index] > std::chrono::milliseconds(500)) { x[index] = client.right * 0.5; y[index] = client.bottom * 0.5; dx[index] = mouse.dx; dy[index] = mouse.dy; }
    last[index] = now;
    x[index] = std::clamp(x[index] + static_cast<double>(mouse.dx - dx[index]), 0.0, client.right - 1.0);
    y[index] = std::clamp(y[index] + static_cast<double>(mouse.dy - dy[index]), 0.0, client.bottom - 1.0);
    dx[index] = mouse.dx; dy[index] = mouse.dy;
    return pictureAt(client, x[index], y[index], u, v);
}

// The aim, whichever device has it. Asked for by the gun's reports (125 a second), the crosshair and the Quick Menu
// (each field), from different threads: worked out at most every 2 ms and kept.
std::atomic<bool> g_padConnected{false}, g_padGyro{false};
std::atomic<unsigned> g_vrButtons{0};                          // the headset's gun hand's buttons (kTc3Vr...), 0 without one
std::atomic<int> g_vrGun{0};                                   // those as the gun's report bits, by the VR controller's table
// the mouse-like devices as the seats know them (device kTc3MouseFirst + k), for the GUNS / PLAYERS page
std::mutex g_miceMutex;
Tc3MouseName g_miceNames[kTc3Mice];
int g_miceCount = 0;

// Diagnostic (from Time Crisis 3, 83cc400; here 2026-11-24, the user: the gyro aim at times goes "swimmy" and loses
// its precision, "as if the gyro is inferring its aim from fewer samples", and needs R3 to re-centre almost
// constantly): TC3_AIM_TRACE=1 (launcher word `aimtrace`) logs each change of the device that has the aim with its
// reason, the aim once a second with what the gyroscope turned, and F7 as a mark for the player ("it happened now").
// Times are the PC's clock. tc3_pad.cpp adds the controller's own readings once a second.
const bool g_aimTrace = [] { const char* e = std::getenv("TC3_AIM_TRACE"); return e && e[0] == '1'; }();
std::string aimTraceClock() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm local{};
    localtime_s(&local, &t);
    char text[32];
    std::snprintf(text, sizeof(text), "%02d:%02d:%02d.%03d", local.tm_hour, local.tm_min, local.tm_sec,
                  static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000));
    return text;
}

// One gun's aim and buttons. source: the device that aims, 0 the mouse (with the keyboard), 1 the controller, 2 the
// Wii Remote. pad, wii: those devices' buttons as far as they press this gun's; keys: the keyboard and mouse
// bindings do; keyStart: the Start binding too; add: gun buttons pressed on top.
// (source 3 and 4: the first and second mouse each by itself, only with two players and once two mice have been
// heard from. mouseButtons: where the bindings that are mouse buttons are read: -1 Windows's own state (any mouse),
// -2 nowhere (another seat's mouse has them), otherwise this seat's own mouse's buttons: bit 0 left, 1 right,
// 2 middle, 3 and 4 the side buttons.)
// keysFrom: the keys are only those from that physical device's keyboard (a gun's own, tc3RawKeyFrom); keysNotFrom:
// all keys but those held only on that device's keyboard (the other seat's gun). 0: no such limit.
struct Aim { bool valid = false; double u = 0.5, v = 0.5; int source = 0; uint16_t pad = 0, wii = 0; bool front = false;
             bool keys = true, keyStart = true; uint16_t add = 0; int mouseButtons = -1; uint64_t keysFrom = 0, keysNotFrom = 0;
             int gun = 0; };                                  // whose tables: 0 gun 1, 1 gun 2 (issue 14)
// TC3_RAWMOUSE_TEST=1: the made-up mouse is part of a made-up device whose keyboard holds W (Up) in odd seconds
constexpr uint64_t kTestContainer = 0x7E57;
bool testKeyHeld(int vk) {
    static const auto first = std::chrono::steady_clock::now();
    return vk == 'W' && (static_cast<int>(std::chrono::duration<double>(std::chrono::steady_clock::now() - first).count()) & 1) != 0;
}
// A key binding's key, as this seat has it (seatReport; the aim log)
bool seatKey(const Aim& aim, int vk) {
    if (!aim.keys || vk <= 0) return false;
    if (aim.keysFrom) return aim.keysFrom == kTestContainer ? testKeyHeld(vk) : tc3RawKeyFrom(aim.keysFrom, vk);
    return down(vk) && !(aim.keysNotFrom && tc3RawKeyOnlyFrom(aim.keysNotFrom, vk));
}
// Two players (2026-11-27, the user: "press start route"). With one player the gun follows whichever device was used
// last, and every device presses its buttons, as before. A device that is not the one playing takes the second seat
// by pressing its Start (the user, 2026-11-27: "Instant press"): from then on each seat keeps its own device (seat 1
// the one that was playing), the second gun is plugged in (tc3GunconSecond, asked by the USB layer) and gets its
// reports from seat 2, that Start press included. kJoinHoldSeconds above 0 would ask for a hold instead (a shorter
// press is then the first player's Start, handed on as a short press). The keyboard goes with the mouse's seat, or
// with seat 1 when the mouse has none. A seat whose device has been gone for 3 s ends the second player's seat: one
// player again.
struct Seats { Aim one, two; int second = -1; };              // second: the device in seat 2 (-1: nobody)
// For the Quick Menu's PLAYERS page: each player's device as it is now (player 1: -1 = whichever was used last;
// player 2: -1 = nobody), and what the page asked for (taken up at the next look, under the seats' own lock).
std::atomic<int> g_seatLiveOne{-1}, g_seatLiveTwo{-1}, g_seatWantOne{-1}, g_seatWantTwo{-1};
std::atomic<bool> g_seatAsked{false};
// The second gun may be plugged in: its calibration is right (set in tc3GunconReport), and not before this time.
std::atomic<bool> g_secondReady{false};
std::atomic<int64_t> g_secondHoldNs{0};
constexpr double kJoinHoldSeconds = 0.0;
Seats seatsNow() {
    static std::mutex mutex;
    static Seats seats;
    static auto at = std::chrono::steady_clock::time_point{};
    static POINT cursor{};
    static bool haveCursor = false;
    static double padU = 0.5, padV = 0.5;
    static double yawBefore = 0, pitchBefore = 0;
    static bool gyroBefore = false;
    static int seat1 = 0;                                    // seat 1's device while seat 2 is taken
    static int fixed1 = -1;                                  // one player: the device the PLAYERS page gave them (-1: the last used)
    static bool restoring = true;                            // the saved seats are still to be taken (see below)
    static int joining = -1, tapFrom = -1;                   // a device holding Start for a seat; one whose Start is handed on
    static auto joinSince = at, tapUntil = at, goneSince = at;
    static bool gone = false;
    // each mouse heard by itself (tc3_rawmouse.cpp; 2026-12-03, GitHub issue 7)
    static const bool rawMice = (tc3RawMouseStart(), true);
    (void)rawMice;
    std::lock_guard<std::mutex> lock(mutex);
    Aim& aim = seats.one;
    Aim& aim2 = seats.two;
    const auto now = std::chrono::steady_clock::now();
    const double dt = std::chrono::duration<double>(now - at).count();
    if (dt < 0.002) return seats;
    at = now;
    const int sourceBefore = aim.source;
    const double uBefore = aim.u, vBefore = aim.v;
    int mouseDx = 0, mouseDy = 0;

    RECT client{};
    const HWND window = gameWindowInFront(client);
    Tc3Pad pad{};
    const bool havePad = tc3PadRead(pad);
    const bool front = window != nullptr || tc3PadScripted();
    // who aims
    bool mouseMoved = false;
    POINT p{};
    if (GetCursorPos(&p)) {
        if (haveCursor) { mouseDx = p.x - cursor.x; mouseDy = p.y - cursor.y; }
        if (haveCursor && std::abs(p.x - cursor.x) + std::abs(p.y - cursor.y) >= 3) mouseMoved = true;
        if (!haveCursor || mouseMoved) cursor = p;
        haveCursor = true;
    }
    double sx = pad.lx, sy = pad.ly;
    if (std::hypot(pad.rx, pad.ry) > std::hypot(sx, sy)) { sx = pad.rx; sy = pad.ry; }
    const double push = std::hypot(sx, sy);
    Tc3Wiimote remote{};
    const bool haveRemote = tc3WiimoteRead(remote, 0);
    static double remoteU = 0.5, remoteV = 0.5;
    bool remoteMoved = false;
    if (haveRemote && remote.pointing && std::fabs(remote.u - remoteU) + std::fabs(remote.v - remoteV) > 0.02) { remoteMoved = true; remoteU = remote.u; remoteV = remote.v; }
    // the second Wii Remote (device 5; 2026-12-05, GitHub issue 12): a device like the first, with a number of its own
    Tc3Wiimote remote2{};
    const bool haveRemote2 = tc3WiimoteRead(remote2, 1);
    static double remote2U = 0.5, remote2V = 0.5;
    bool remote2Moved = false;
    if (haveRemote2 && remote2.pointing && std::fabs(remote2.u - remote2U) + std::fabs(remote2.v - remote2V) > 0.02) { remote2Moved = true; remote2U = remote2.u; remote2V = remote2.v; }
    const auto isMouse = [](int device) { return device >= kTc3MouseFirst && device < kTc3SeatDevices; };
    const auto valid = [&](int device) { return (device >= 0 && device <= 2) || device == 5 || isMouse(device); };

    // what each device is doing (0 mouse and keyboard, 1 controller, 2 Wii Remote)
    const auto keyDown = [window](int action) {
        if (!window) return false;
        Tc3Settings& settings = tc3Settings();
        const int a = settings.bind2[action][0].load(), b = settings.bind2[action][1].load();   // (a joining device: gun 2's keys)
        return (a > 0 && down(a)) || (b > 0 && down(b));
    };
    // The mouse takes the gun from a controller or a Wii Remote only by a click made in the game window, not by moving
    // and not by the click that brings the window back to the front (the user, 2026-11-28, playing on the controller:
    // moving the mouse to another program made the mouse the device in use, and their next Start press on the
    // controller then joined as player 2). While the mouse is the device in use, moving it counts as before.
    const bool mouseClick = down(VK_LBUTTON) || down(VK_RBUTTON);
    static bool clickBefore = false, windowBefore = false;
    const bool freshClick = window && windowBefore && mouseClick && !clickBefore;
    clickBefore = mouseClick; windowBefore = window != nullptr;
    // In the Quick Menu the mouse points as before (moving is enough); when the menu closes, the device that was
    // playing when it opened has the gun again.
    const bool menuNow = tc3QuickMenuOpen();
    static bool menuBefore = false;
    static int beforeMenu = -1;
    if (menuNow && !menuBefore) beforeMenu = aim.source;
    if (!menuNow && menuBefore && seats.second < 0 && ((beforeMenu == 1 && havePad) || (beforeMenu == 2 && haveRemote) || (beforeMenu == 5 && haveRemote2))) aim.source = beforeMenu;
    menuBefore = menuNow;
    const bool otherPlays = !menuNow && ((aim.source == 1 && havePad) || (aim.source == 2 && haveRemote) || (aim.source == 5 && haveRemote2));
    // Each mouse by itself: every real one heard from (not injected input), in that order, is a device of its own from
    // kTc3MouseFirst, shown by its own name (2026-12-06, GitHub issue 7; before, only the first two, MOUSE 1 and MOUSE
    // 2). They neither take the gun by being used nor join with a Start: the GUNS / PLAYERS page, or the seats it
    // saved, give them a seat.
    Tc3RawMouse mice[kTc3Mice]{};
    int mouseCount = 0;
    {
        Tc3RawMouse all[16];
        const int n = tc3RawMice(all, 16);
        // TC3_RAWMOUSE_TEST=1 (test): injected input counts as a mouse, so a script can be one, and another is made up
        // (and then only injected input and the made-up one: real mice, which the user may be moving, are left out)
        static const bool injected = [] { const char* e = std::getenv("TC3_RAWMOUSE_TEST"); return e && e[0] == '1'; }();
        for (int i = 0; i < n && mouseCount < kTc3Mice; ++i) if (injected ? all[i].id == 0 : all[i].id != 0) mice[mouseCount++] = all[i];
        if (injected && mouseCount > 0) { std::snprintf(mice[0].product, sizeof(mice[0].product), "TEST INJECTED MOUSE"); mice[0].key = 1; }
        if (injected && mouseCount < 2) {                      // and a made-up mouse that circles 200 pixels out, its left button down every other second
            static const auto first = now;
            const double t = std::chrono::duration<double>(now - first).count();
            Tc3RawMouse& made = mice[mouseCount++];
            made.id = 0xFFFF; made.dx = std::llround(200.0 * std::cos(t * 2.0)); made.dy = std::llround(200.0 * std::sin(t * 2.0));
            made.buttons = (static_cast<int>(t) & 1) ? 1u : 0u;
            made.container = kTestContainer;
            std::snprintf(made.product, sizeof(made.product), "TEST MADE-UP GUN"); made.key = 2;
        }
    }
    {                                                            // for the GUNS / PLAYERS page (tc3GunconMice)
        std::lock_guard<std::mutex> lock(g_miceMutex);
        g_miceCount = mouseCount;
        for (int k = 0; k < mouseCount; ++k) { std::snprintf(g_miceNames[k].name, sizeof(g_miceNames[k].name), "%s", mice[k].product); g_miceNames[k].key = static_cast<int>(mice[k].key); }
    }
    bool active[kTc3SeatDevices] = {otherPlays ? freshClick : window && (mouseMoved || mouseClick), front && havePad && (push > 0.25 || pad.buttons != 0),
                      front && haveRemote && (remote.buttons != 0 || remoteMoved), false, false, front && haveRemote2 && (remote2.buttons != 0 || remote2Moved)};
    // (each device's Start is whatever its table gives Start; the controller's Back + Start pair is not a Start)
    // (each device's Start as gun 2's tables have it: a device that presses Start to join becomes gun 2; 2026-12-06)
    const bool start[kTc3SeatDevices] = {keyDown(kBindStart), front && havePad && (tc3PadToGun(pad.buttons, 1) & kStart) != 0,
                           front && haveRemote && (tc3WiiToGun(remote.buttons, 1) & kStart) != 0, false, false,
                           front && haveRemote2 && (tc3WiiToGun(remote2.buttons, 1) & kStart) != 0};
    bool have[kTc3SeatDevices] = {true, havePad, haveRemote, false, false, haveRemote2};
    for (int k = 0; k < mouseCount; ++k) have[kTc3MouseFirst + k] = true;
    // each device's name for the log
    const auto deviceName = [&](int d) {
        static const char* const kDevice[6] = {"mouse and keyboard", "controller", "Wii Remote", "?", "?", "second Wii Remote"};
        if (isMouse(d)) return std::string("mouse-like device ") + (d - kTc3MouseFirst < mouseCount ? mice[d - kTc3MouseFirst].product : "?");
        return std::string(d >= 0 && d < 6 ? kDevice[d] : "?");
    };
    uint16_t padButtons = (havePad && front) ? pad.buttons : 0, wiiButtons = (haveRemote && front) ? remote.buttons : 0;
    uint16_t wiiButtons2 = (haveRemote2 && front) ? remote2.buttons : 0;
    bool keyStart = true;
    aim.add = 0; aim.keysFrom = 0; aim.keysNotFrom = 0;
    // TC3_SEATS_TEST=<one>:<two> (test): those devices in the seats, as the PLAYERS page's APPLY would, once both are there
    static const int testSeats = [] { const char* e = std::getenv("TC3_SEATS_TEST"); int a = -1, b = -1;
                                      return e && std::sscanf(e, "%d:%d", &a, &b) == 2 && a >= 0 && a < kTc3SeatDevices && b >= 0 && b < kTc3SeatDevices ? a * 64 + b : -1; }();
    static bool testSeatsSet = false;
    if (testSeats >= 0 && !testSeatsSet && have[testSeats >> 6] && have[testSeats & 63]) {
        testSeatsSet = true; g_seatWantOne = testSeats >> 6; g_seatWantTwo = testSeats & 63; g_seatAsked = true;
    }
    // The seats the page's APPLY saved, taken again at each start (2026-12-06, GitHub issue 7): each device as soon as it
    // is there, a mouse by itself found by its key (which physical device), not by its number. Until the second is
    // there, the first plays alone. Ends once both are seated, or when the seats are set or a second player joins.
    Tc3Settings& saved = tc3Settings();
    const auto savedDevice = [&](int coded, int key) {          // the device number now; -1 when none is saved or it is not here
        const int d = coded - 1;
        if (d < 0) return -1;
        if (isMouse(d)) { for (int k = 0; k < mouseCount; ++k) if (static_cast<int>(mice[k].key) == key) return kTc3MouseFirst + k; return -1; }
        return valid(d) && have[d] ? d : -1;
    };
    if (restoring && (g_seatAsked.load() || seats.second >= 0 || saved.seatOne.load() <= 0)) restoring = false;
    if (restoring) {
        const int one = savedDevice(saved.seatOne.load(), saved.seatOneKey.load()), two = savedDevice(saved.seatTwo.load(), saved.seatTwoKey.load());
        const bool wantTwo = saved.seatTwo.load() > 0;
        if (one >= 0 && wantTwo && two >= 0 && one != two) {
            seat1 = one; seats.second = two; fixed1 = -1; joining = -1; tapFrom = -1; gone = false; restoring = false;
            std::fprintf(stderr, "[seats] as saved: player 1 the %s, player 2 the %s\n", deviceName(one).c_str(), deviceName(two).c_str());
            std::fflush(stderr);
        } else if (one >= 0 && fixed1 != one) {
            fixed1 = one;
            if (!wantTwo) restoring = false;
            std::fprintf(stderr, "[seats] as saved: player 1 the %s%s\n", deviceName(one).c_str(), wantTwo ? ", alone until player 2's device is there" : "");
            std::fflush(stderr);
        }
    }
    if (g_seatAsked.exchange(false)) {                         // the PLAYERS page's APPLY
        const int one = g_seatWantOne.load(), two = g_seatWantTwo.load();
        // kept for the next start: the device number + 1, and for a mouse by itself which physical device it is
        const auto keep = [&](std::atomic<int>& coded, std::atomic<int>& key, int d) {
            coded = d >= 0 ? d + 1 : 0;
            key = isMouse(d) && d - kTc3MouseFirst < mouseCount ? static_cast<int>(mice[d - kTc3MouseFirst].key) : 0;
        };
        if (two >= 0 && valid(two) && one >= 0 && valid(one) && one != two && have[one] && have[two]) {
            seat1 = one; seats.second = two; fixed1 = -1; joining = -1; tapFrom = -1; gone = false;
            keep(saved.seatOne, saved.seatOneKey, one); keep(saved.seatTwo, saved.seatTwoKey, two);
            std::fprintf(stderr, "[seats] set in the Quick Menu: player 1 the %s, player 2 the %s (saved)\n", deviceName(one).c_str(), deviceName(two).c_str());
        } else if (two < 0) {
            if (seats.second >= 0) std::fprintf(stderr, "[seats] player 2 left (the Quick Menu): one player again\n");
            seats.second = -1; joining = -1; tapFrom = -1;
            fixed1 = one >= 0 && valid(one) && have[one] ? one : -1;
            keep(saved.seatOne, saved.seatOneKey, fixed1); keep(saved.seatTwo, saved.seatTwoKey, -1);
            std::fprintf(stderr, "[seats] player 1: %s (saved)\n", fixed1 >= 0 ? deviceName(fixed1).c_str() : "the device used last");
        }
        std::fflush(stderr);
    }
    if (seats.second < 0) {
        const bool menu = tc3QuickMenuOpen();
        if (joining >= 0 && (!start[joining] || joining == aim.source || menu)) {
            if (!menu && joining != aim.source) { tapFrom = joining; tapUntil = now + std::chrono::milliseconds(100); aim.source = joining; }
            joining = -1;
        }
        if (joining < 0 && tapFrom < 0 && !menu)
            for (const int device : {1, 2, 5, 0})
                if (device != aim.source && start[device]) { joining = device; joinSince = now; break; }
        if (joining >= 0) {
            active[joining] = false;                           // it does not take the first player's gun meanwhile
            if (joining == 1) padButtons &= static_cast<uint16_t>(~boundTo(tc3Settings().padBind2, kBindStart));
            else if (joining == 2) wiiButtons &= static_cast<uint16_t>(~boundTo(tc3Settings().wiiBind2, kBindStart));
            else if (joining == 5) wiiButtons2 &= static_cast<uint16_t>(~boundTo(tc3Settings().wiiBind2, kBindStart));
            else keyStart = false;
            if (std::chrono::duration<double>(now - joinSince).count() >= kJoinHoldSeconds) {
                seat1 = aim.source; seats.second = joining; joining = -1; gone = false;
                std::fprintf(stderr, "[seats] player 2 joined with the %s; player 1 keeps the %s\n", deviceName(seats.second).c_str(), deviceName(seat1).c_str());
                std::fflush(stderr);
            }
        }
        if (tapFrom >= 0) {
            if (now < tapUntil) aim.add = kStart; else tapFrom = -1;
        }
    }
    if (seats.second < 0) {
        if (isMouse(aim.source) && aim.source != fixed1) aim.source = 0;   // a mouse by itself plays alone only when chosen (a gun)
        if (fixed1 >= 0 && !have[fixed1]) fixed1 = -1;          // that device is gone: the last used again
        if (fixed1 >= 0) aim.source = fixed1;
        else if (active[1]) aim.source = 1;
        else if (active[2]) aim.source = 2;
        else if (active[5]) aim.source = 5;
        else if (active[0]) aim.source = 0;
        if ((aim.source == 1 && !havePad) || (aim.source == 2 && !haveRemote) || (aim.source == 5 && !haveRemote2)) aim.source = 0;
        aim.pad = padButtons; aim.wii = wiiButtons | wiiButtons2; aim.keys = true; aim.keyStart = keyStart;
        // a mouse by itself: its own buttons, and no other mouse's
        aim.mouseButtons = isMouse(aim.source) ? static_cast<int>(mice[aim.source - kTc3MouseFirst].buttons) : -1;
    } else {
        const bool missing = !have[seat1] || !have[seats.second];
        if (!missing) gone = false;
        else if (!gone) { gone = true; goneSince = now; }
        else if (now - goneSince >= std::chrono::seconds(3)) {
            std::fprintf(stderr, "[seats] the %s is gone: one player again\n", deviceName(have[seat1] ? seats.second : seat1).c_str());
            std::fflush(stderr);
            if (have[seats.second] && !have[seat1]) aim.source = seats.second;   // the one left plays on
            seats.second = -1; gone = false; fixed1 = -1;
            aim.pad = padButtons; aim.wii = wiiButtons | wiiButtons2; aim.keys = true; aim.keyStart = true;
        }
    }
    if (seats.second >= 0) {
        const bool keysToTwo = seats.second == 0;
        aim.source = seat1;
        aim.pad = seat1 == 1 ? padButtons : 0; aim.wii = seat1 == 2 ? wiiButtons : seat1 == 5 ? wiiButtons2 : 0; aim.keys = !keysToTwo; aim.keyStart = true;
        aim2 = Aim{};
        aim2.gun = 1;
        aim2.source = seats.second; aim2.front = front;
        aim2.pad = seats.second == 1 ? padButtons : 0; aim2.wii = seats.second == 2 ? wiiButtons : seats.second == 5 ? wiiButtons2 : 0; aim2.keys = keysToTwo;
        // a seat with a mouse of its own has that mouse's buttons, and then no other seat has any mouse's
        const bool own = isMouse(seat1) || isMouse(seats.second);
        aim.mouseButtons = isMouse(seat1) ? static_cast<int>(mice[seat1 - kTc3MouseFirst].buttons) : own ? -2 : -1;
        aim2.mouseButtons = isMouse(seats.second) ? static_cast<int>(mice[seats.second - kTc3MouseFirst].buttons) : own ? -2 : -1;
        // A gun that is a mouse and a keyboard in one device (a GUN4IR: Start and the pedal are keys) keeps its keys
        // on its own seat, and the seat with the keyboard does not get them (2026-12-05, GitHub issue 7).
        const uint64_t gun1 = isMouse(seat1) ? mice[seat1 - kTc3MouseFirst].container : 0, gun2 = isMouse(seats.second) ? mice[seats.second - kTc3MouseFirst].container : 0;
        if (gun1 && !aim.keys) { aim.keys = true; aim.keysFrom = gun1; }
        if (gun2 && !aim2.keys) { aim2.keys = true; aim2.keysFrom = gun2; }
        if (!aim.keysFrom) aim.keysNotFrom = gun2;
        if (!aim2.keysFrom) aim2.keysNotFrom = gun1;
        static uint64_t saidOne = 0, saidTwo = 0;
        if (gun1 != saidOne || gun2 != saidTwo) {
            saidOne = gun1; saidTwo = gun2;
            if (gun1 || gun2) {
                std::fprintf(stderr, "[seats] keys: player 1 %s, player 2 %s\n", aim.keysFrom ? "its gun's own" : gun2 ? "all but player 2's gun's" : "all",
                             aim2.keysFrom ? "its gun's own" : !aim2.keys ? "none" : gun1 ? "all but player 1's gun's" : "all");
                std::fflush(stderr);
            }
        }
    }
    aim.front = front;
    const bool two = seats.second >= 0;
    g_seatLiveOne.store(two ? seat1 : fixed1, std::memory_order_relaxed);
    g_seatLiveTwo.store(seats.second, std::memory_order_relaxed);

    // what the gyroscope turned since the last look
    double turnedYaw = 0, turnedPitch = 0;
    if (havePad && pad.gyro && gyroBefore) { turnedYaw = pad.yaw - yawBefore; turnedPitch = pad.pitch - pitchBefore; }
    gyroBefore = havePad && pad.gyro; yawBefore = pad.yaw; pitchBefore = pad.pitch;
    g_padGyro.store(gyroBefore, std::memory_order_relaxed);
    const bool gyroAim = gyroBefore && tc3Settings().padGyro.load(std::memory_order_relaxed) == 1;
    // With two players the controller always aims free (the user, 2026-11-27): snap springs back to the middle of
    // the whole screen, which is no player's own place when the game splits it. The setting itself is left alone.
    const bool freeAim = tc3Settings().padAim.load(std::memory_order_relaxed) == 1 || tc3QuickMenuOpen() || gyroAim || two;
    if (two ? (seat1 == 1 || seats.second == 1) : aim.source == 1) {
        const int speed = std::clamp(tc3Settings().padSpeed.load(std::memory_order_relaxed), 0, 4);
        const double amount = push > 0.15 ? std::fmin(1.0, (push - 0.15) / 0.85) : 0.0;
        const double dx = push > 0.0 ? sx / push : 0.0, dy = push > 0.0 ? sy / push : 0.0, step = std::fmin(dt, 0.1);
        if (freeAim) {
            // Free: 0.01..0.99 keeps it inside the picture (outside means "pointing off the screen"). The picture
            // is 4:3, so the same speed on the screen is 4/3 as much of its height.
            static const double kWidthsPerSecond[5] = {0.5, 0.8, 1.2, 1.7, 2.4};
            const double rate = kWidthsPerSecond[speed] * amount * amount * step;
            double moveU = dx * rate, moveV = -dy * rate * (4.0 / 3.0);
            if (gyroAim) {
                static const double kWidthsPerRadian[5] = {1.0, 1.5, 2.0, 3.0, 4.5};
                const double reach = kWidthsPerRadian[std::clamp(tc3Settings().padGyroSpeed.load(std::memory_order_relaxed), 0, 4)];
                moveU -= turnedYaw * reach; moveV -= turnedPitch * reach * (4.0 / 3.0);   // turned left: to the left; nose up: up
                if (pad.buttons & kPadR3) { padU = padV = 0.5; moveU = moveV = 0.0; }
            }
            padU = std::clamp(padU + moveU, 0.01, 0.99); padV = std::clamp(padV + moveV, 0.01, 0.99);
        } else {
            // Snap: the stick's circle is stretched to the picture's rectangle, so a full push in any direction
            // ends on the edge. 0.98: just inside the picture.
            static const double kEaseSeconds[5] = {0.090, 0.060, 0.035, 0.020, 0.010};
            double tu = 0.5, tv = 0.5;
            if (amount > 0.0) {
                const double stretch = amount / std::fmax(std::fabs(dx), std::fabs(dy));
                tu = 0.5 + 0.5 * 0.98 * dx * stretch; tv = 0.5 - 0.5 * 0.98 * dy * stretch;
            }
            const double ease = 1.0 - std::exp(-step / kEaseSeconds[speed]);
            padU += (tu - padU) * ease; padV += (tv - padV) * ease;
        }
    }
    // where each seat's device points
    const auto place = [&](Aim& a) {
        if (a.source == 1) { a.u = padU; a.v = padV; a.valid = front; }
        else if (a.source == 2) {
            a.u = remote.u; a.v = remote.v;
            a.valid = front && remote.pointing && a.u >= 0.0 && a.u < 1.0 && a.v >= 0.0 && a.v < 1.0;
        } else if (a.source == 5) {
            a.u = remote2.u; a.v = remote2.v;
            a.valid = front && remote2.pointing && a.u >= 0.0 && a.u < 1.0 && a.v >= 0.0 && a.v < 1.0;
        } else if (isMouse(a.source)) a.valid = rawAim(window, client, a.source - kTc3MouseFirst, mice[a.source - kTc3MouseFirst], a.u, a.v);
        else a.valid = mouseAim(a.u, a.v);
    };
    place(aim);
    if (two) place(aim2);
    else if (aim.source == 0) {
        // the controller takes over from the middle (snap) or from where the mouse is (free)
        const bool keep = aim.valid && freeAim;
        padU = keep ? std::clamp(aim.u, 0.01, 0.99) : 0.5; padV = keep ? std::clamp(aim.v, 0.01, 0.99) : 0.5;
    }
    // While a mouse plays by itself, Windows's own pointer is still moved and clicked by every mouse (the user,
    // 2026-12-03, two mice: the pointer went off to their second monitor and each shot also clicked whatever was
    // under it there). So for as long as that lasts and the game's window is in front, the pointer is held on one
    // point in the middle of the window (ClipCursor), where the runtime hides it and a click only reaches the game.
    // Each mouse's own reports are not affected. Set again every quarter second, since Windows drops the hold when
    // another window comes to the front; let go when the seats or the window change.
    {
        static bool holding = false;
        static auto heldAt = now;
        const bool want = window != nullptr && (isMouse(aim.source) || (two && isMouse(seats.second)));
        if (want && (!holding || now - heldAt >= std::chrono::milliseconds(250))) {
            POINT middle{client.right / 2, client.bottom / 2};
            if (ClientToScreen(window, &middle)) {
                const RECT point{middle.x, middle.y, middle.x + 1, middle.y + 1};
                ClipCursor(&point);
                if (!holding) { std::fprintf(stderr, "[seats] Windows's pointer is held in the middle of the game's window while a mouse plays by itself\n"); std::fflush(stderr); }
                holding = true; heldAt = now;
            }
        } else if (!want && holding) {
            ClipCursor(nullptr);
            holding = false;
            std::fprintf(stderr, "[seats] Windows's pointer is let go\n"); std::fflush(stderr);
        }
    }
    // VR (tc3_vr.cpp): with a headset session running and the gun hand tracked, that hand is the gun, whatever the
    // seats say: it points where its aim ray meets the virtual screen and presses the gun's buttons directly (a fixed
    // layout, no table: the user, 2026-12-03). The window need not be in front: nobody can click it from inside a
    // headset. The keyboard's bindings still press too (a foot pedal on a key). One gun only so far.
    {
        Tc3VrGun vr;
        static bool vrBefore = false;
        const bool vrNow = tc3VrGun(vr);
        if (vrNow != vrBefore) { std::fprintf(stderr, "[seats] %s\n", vrNow ? "the headset's gun hand is the gun" : "the headset's gun hand is gone: the other devices play"); std::fflush(stderr); }
        vrBefore = vrNow;
        g_vrButtons.store(vrNow ? vr.buttons : 0u, std::memory_order_relaxed);
        g_vrGun.store(vrNow ? tableToGun(tc3Settings().vrBind, static_cast<uint16_t>(vr.buttons), 0, 0) : 0, std::memory_order_relaxed);
        if (vrNow) {
            aim.front = true; aim.valid = vr.on; aim.u = vr.u; aim.v = vr.v;
            aim.pad = 0; aim.wii = 0; aim.mouseButtons = -2;       // the mouse's buttons do not fire: only the hand's trigger
            // its buttons by its table (the REBIND tab's VR CONTROLLER; the user, 2026-12-05: "hook the existing
            // rebinding options into the VR controls too"); a button in no slot does nothing
            aim.add |= tableToGun(tc3Settings().vrBind, static_cast<uint16_t>(vr.buttons), 0, 0);
            // Auto cover and a held trigger (the user, 2026-12-05, Crisis Zone's automatic weapon): a trigger kept
            // down while the aim slipped off the screen's edge and came back did not fire again. So with auto cover
            // a trigger that is down as the gun comes back onto the screen is let go for a tenth of a second: the
            // game sees the action button go down, then a fresh pull. While the gun points away the trigger is
            // reported as it is (it was held back there too at first, and Time Crisis 3's weapon choice, made with
            // the trigger from cover, stopped working: the user, 2026-12-05).
            const auto freshPull = [&](bool on, bool cover, std::chrono::steady_clock::time_point& backAt, bool& wasOn, bool& heldBack, uint16_t& add) {
                if (on && !wasOn) { backAt = now; heldBack = (add & kTrigger) != 0; }
                wasOn = on;
                if (cover && on && heldBack && now - backAt < std::chrono::milliseconds(100)) add &= static_cast<uint16_t>(~kTrigger);
            };
            static std::chrono::steady_clock::time_point backAt[2]; static bool wasOn[2] = {true, true}, heldBack[2] = {};
            const bool coverOn = tc3Settings().vrAutoCover.load(std::memory_order_relaxed) == 1;
            freshPull(vr.on, coverOn, backAt[0], wasOn[0], heldBack[0], aim.add);
            // auto cover (the user, 2026-12-05): pointing at the screen holds the action button, pointing away lets
            // it go, so stepping out and hiding again is aiming on and off the screen
            const bool autoCover = tc3Settings().vrAutoCover.load(std::memory_order_relaxed) == 1;
            if (vr.on && autoCover) aim.add |= kA;
            // DOUBLE GUN (the VR tab): the other hand is the second gun, with the same table. The second seat is
            // given the mouse's place (nothing else plays in a headset) so that the second gun is plugged in.
            Tc3VrGun vr2;
            static bool vrSecond = false;
            const bool second = tc3VrGun2(vr2);
            if (second) {
                if (!vrSecond) { std::fprintf(stderr, "[seats] the headset's other hand is the second gun\n"); std::fflush(stderr); }
                seats.second = 0;
                aim2 = Aim{};
                aim2.front = true; aim2.valid = vr2.on; aim2.u = vr2.u; aim2.v = vr2.v;
                aim2.keys = false; aim2.keyStart = false; aim2.mouseButtons = -2;
                aim2.add = tableToGun(tc3Settings().vrBind, static_cast<uint16_t>(vr2.buttons), 0, 0);
                if (vr2.on && autoCover) aim2.add |= kA;
                freshPull(vr2.on, coverOn, backAt[1], wasOn[1], heldBack[1], aim2.add);
            } else if (vrSecond) {
                std::fprintf(stderr, "[seats] the headset's second gun is put down\n"); std::fflush(stderr);
                seats.second = -1;
            }
            vrSecond = second;
        }
    }
    g_padConnected.store(havePad, std::memory_order_relaxed);
    if (g_aimTrace) {
        static const char* const kNames[5] = {"mouse", "controller", "Wii Remote", "first mouse", "second mouse"};
        if (aim.source != sourceBefore) {
            char why[96];
            if (aim.source == 1 && push > 0.25) std::snprintf(why, sizeof(why), "stick pushed %.2f", push);
            else if (aim.source == 1) std::snprintf(why, sizeof(why), "controller buttons %04x", static_cast<unsigned>(pad.buttons));
            else if (aim.source == 2) std::snprintf(why, sizeof(why), "remote buttons %04x / pointer moved", static_cast<unsigned>(remote.buttons));
            else if (sourceBefore == 1 && !havePad) std::snprintf(why, sizeof(why), "controller not read");
            else if (sourceBefore == 2 && !haveRemote) std::snprintf(why, sizeof(why), "remote not read");
            else if (mouseMoved) std::snprintf(why, sizeof(why), "mouse moved %+d,%+d px", mouseDx, mouseDy);
            else std::snprintf(why, sizeof(why), "mouse button");
            std::fprintf(stderr, "[aim-trace] %s aim %s -> %s (%s): was %.3f,%.3f now %.3f,%.3f\n", aimTraceClock().c_str(),
                         kNames[sourceBefore], kNames[aim.source], why, uBefore, vBefore, aim.u, aim.v);
        }
        static auto second = now;
        static double turnedSum = 0;
        static int updates = 0;
        static bool marked = false;
        turnedSum += std::hypot(turnedYaw, turnedPitch); ++updates;
        // Every update of the last few seconds, kept here; F7 writes the last 5 s to logs\aim_f7_<time>.txt on a
        // thread of its own (a file written from here would hold up the gun's reports or the picture).
        // TC3_AIM_TRACE_TEST=<s> does the same once, that many seconds after start (to check the file).
        struct Look { double t; int source; double u, v, padU, padV, yaw, pitch, push; bool valid, gyro; uint16_t buttons; int mdx, mdy; uint64_t report; };
        static std::vector<Look> looks(2048);
        static size_t next = 0;
        static const auto start = now;
        const double t = std::chrono::duration<double>(now - start).count();
        looks[next++ % looks.size()] = Look{t, aim.source, aim.u, aim.v, padU, padV, turnedYaw * 57.2958, turnedPitch * 57.2958, push, aim.valid,
                                            gyroAim, pad.buttons, mouseDx, mouseDy, g_lastReport.load(std::memory_order_relaxed)};
        static const double testAt = [] { const char* e = std::getenv("TC3_AIM_TRACE_TEST"); return e ? std::atof(e) : -1.0; }();
        static bool tested = false;
        const bool test = testAt >= 0.0 && !tested && t >= testAt;
        if (test) tested = true;
        const bool mark = window && down(VK_F7);
        if ((mark && !marked) || test) {
            const std::string clock = aimTraceClock();
            std::vector<Look> last;
            for (size_t i = 0; i < looks.size() && i < next; ++i) {
                const Look& l = looks[(next - 1 - i) % looks.size()];
                if (t - l.t > 5.0) break;
                last.push_back(l);
            }
            std::string file = "..\\..\\logs\\aim_f7_" + clock.substr(0, 8) + ".txt";
            for (char& c : file) if (c == ':') c = '-';
            std::fprintf(stderr, "[aim-trace] %s F7 MARK%s: aim %s %.3f,%.3f, gyro aim %s; %zu updates to %s\n", clock.c_str(), test ? " (test)" : "",
                         kNames[aim.source], aim.u, aim.v, gyroAim ? "on" : "off", last.size(), file.c_str());
            std::thread([last, file, clock, t] {
                if (std::FILE* f = std::fopen(file.c_str(), "w")) {
                    std::fprintf(f, "# aim updates of the 5 s before F7 at %s (t = %.3f s since the first)\n", clock.c_str(), t);
                    std::fprintf(f, "# t-F7 ms, source (0 mouse 1 controller 2 remote), aim u v, valid, controller's own place u v, gyro aim, "
                                    "gyro turned since the update before (deg yaw pitch), stick push, controller buttons, mouse moved (px), "
                                    "report to the game: x y buttons\n");
                    for (auto it = last.rbegin(); it != last.rend(); ++it)
                        std::fprintf(f, "%8.1f %d %.4f %.4f %d %.4f %.4f %d %+7.3f %+7.3f %.2f %04x %+d,%+d %4u %4u %04x\n", (it->t - t) * 1000.0, it->source,
                                     it->u, it->v, it->valid ? 1 : 0, it->padU, it->padV, it->gyro ? 1 : 0, it->yaw, it->pitch, it->push,
                                     static_cast<unsigned>(it->buttons), it->mdx, it->mdy, static_cast<unsigned>(it->report & 0xFFFF),
                                     static_cast<unsigned>((it->report >> 16) & 0xFFFF), static_cast<unsigned>((it->report >> 32) & 0xFFFF));
                    std::fclose(f);
                }
                // [tc2-recomp] and the controller reader's every pass of the same 5 s, with the gyroscope's own rates
                std::string gyroFile = file;
                gyroFile.insert(gyroFile.size() - 4, "_gyro");
                tc3PadWriteGyroHistory(gyroFile.c_str(), 5.0);
            }).detach();
        }
        marked = mark;
        if (now - second >= std::chrono::seconds(1)) {
            std::fprintf(stderr, "[aim-trace] %s %s %.3f,%.3f %s; gyro aim %s, turned %.1f deg in %d looks; window %s\n", aimTraceClock().c_str(),
                         kNames[aim.source], aim.u, aim.v, aim.valid ? "on" : "off", gyroAim ? "on" : "off", turnedSum * 57.2958, updates,
                         window ? "in front" : "behind");
            second = now; turnedSum = 0; updates = 0;
        }
    }
    static const bool log = [] { const char* e = std::getenv("TC3_AIM_LOG"); return e && e[0] == '1'; }();
    if (log) {
        static auto logged = std::chrono::steady_clock::time_point{};
        if (now - logged >= std::chrono::milliseconds(100)) {
            logged = now;
            std::fprintf(stderr, "[aim] %s u %.3f v %.3f %s pad %04x wii %04x mouse buttons %d W %d\n", deviceName(aim.source).c_str(), aim.u, aim.v, aim.valid ? "on" : "off", aim.pad, aim.wii, aim.mouseButtons, seatKey(aim, 'W') ? 1 : 0);
            if (two) std::fprintf(stderr, "[aim] player 2: %s u %.3f v %.3f %s wii %04x mouse buttons %d W %d\n", deviceName(aim2.source).c_str(), aim2.u, aim2.v, aim2.valid ? "on" : "off", aim2.wii, aim2.mouseButtons, seatKey(aim2, 'W') ? 1 : 0);
        }
    }
    return seats;
}
Aim aimNow() { return seatsNow().one; }
}

// Where the gun points in the 4:3 picture, 0..1 each way, from whichever device has the aim. False when the game's
// window is not in front or the aim is outside the picture. Used by the gun, the crosshair (tc3_crosshair.cpp) and
// the Quick Menu.
bool tc3GunconAim(double& u, double& v) {
    const Aim aim = aimNow();
    u = aim.u; v = aim.v;
    return aim.valid;
}
// For the Quick Menu: the controller's "shoot" (right trigger or A) and its menu combination (Back + Start).
bool tc3GunconPadGyro() { aimNow(); return g_padGyro.load(std::memory_order_relaxed); }
bool tc3GunconPadConnected() { aimNow(); return g_padConnected.load(std::memory_order_relaxed); }
int tc3GunconSource() { const int source = aimNow().source; return source == 5 ? 2 : source >= 3 ? 0 : source; }   // (a mouse by itself is a mouse, remote 2 a remote)
int tc3GunconMice(Tc3MouseName* out, int max) {           // for the GUNS / PLAYERS page
    aimNow();
    std::lock_guard<std::mutex> lock(g_miceMutex);
    const int n = std::min(max, g_miceCount);
    for (int k = 0; k < n; ++k) out[k] = g_miceNames[k];
    return n;
}
bool tc3GunconAutoCalibratingNow() { return g_autoCalibrating.load(std::memory_order_relaxed); }   // the boot calibration is being answered
int tc3GunconPadButtons() { return aimNow().pad; }
// The controller's buttons as the gun's report bits, by its table (see the top of the file). A button in no slot:
// A and B are the gun's B, the shoulder buttons and triggers the gun's C, as in the fixed layout before the table.
uint16_t tc3PadToGun(uint16_t pad, int gun) {
    Tc3Settings& s = tc3Settings();
    // while Back + Start is the Quick Menu, Start is held back while Back is down, so that the pair does not pause
    std::atomic<int>(*table)[2] = tc3PadOf(s, gun);
    if (chordIn(table, kBindMenu) && (pad & kPadBack)) pad &= static_cast<uint16_t>(~kPadStart);
    return tableToGun(table, pad, kPadA | kPadB, kPadLB | kPadLT | kPadRB | kPadRT);
}
// The Wii Remote's, the same way. In no slot: 1 is the gun's B and 2 the gun's C.
uint16_t tc3WiiToGun(uint16_t wii, int gun) { return tableToGun(tc3WiiOf(tc3Settings(), gun), wii, kWiiOne, kWiiTwo); }
bool tc3GunconWiiTrigger(uint16_t wii, int gun) { return (tc3WiiToGun(wii, gun) & kTrigger) != 0; }
// In the Quick Menu a controller or a Wii Remote shoots with its trigger, and with its A unless that opens the menu.
bool tc3GunconPadFire() {
    const Seats seats = seatsNow();
    Tc3Settings& s = tc3Settings();
    if (g_vrGun.load(std::memory_order_relaxed) & kTrigger) return true;               // the headset's gun hand shoots the menu too
    const auto fires = [&](uint16_t pad, uint16_t wii, int gun) {                   // either player's, each by their own gun's tables
        return (tc3PadToGun(pad, gun) & kTrigger) != 0 || (pad & kPadA & static_cast<uint16_t>(~boundTo(tc3PadOf(s, gun), kBindMenu))) != 0 ||
               (tc3WiiToGun(wii, gun) & kTrigger) != 0 || (wii & kWiiA & static_cast<uint16_t>(~boundTo(tc3WiiOf(s, gun), kBindMenu))) != 0;
    };
    return fires(seats.one.pad, seats.one.wii, 0) || fires(seats.two.pad, seats.two.wii, 1);
}
bool tc3GunconPadMenu() {
    const Seats seats = seatsNow();
    return padMenuHeld(seats.one.pad, 0) || padMenuHeld(seats.two.pad, 1) || wiiMenuHeld(seats.one.wii, 0) || wiiMenuHeld(seats.two.wii, 1) ||
           (g_vrButtons.load(std::memory_order_relaxed) & boundTo(tc3Settings().vrBind, kBindMenu)) != 0;
}

double tc3PictureSquash() {
    if (tc3Settings().aspect.load() == 0) return 1.0;
    static HWND window = nullptr;
    RECT client{};
    if (!window) window = gameWindowInFront(client);
    if (!window || !GetClientRect(window, &client) || client.right <= 0 || client.bottom <= 0) return 0.75;   // a 16:9 window
    return std::fmin(1.0, (4.0 / 3.0) / (static_cast<double>(client.right) / client.bottom));
}

namespace {
// One gun's report from its seat: the buttons of the devices that seat has, and where its device points.
// [tc2] The split screen's aim (2026-11-27; the user: both players' shots landed further from the crosshair the
// further it strayed from the centre of their half). The game's gun update FUN_00214798, when the gun mode
// [gp-0x1BD8] is 1 or 4, rescales the aim it worked out from the gun: gun 0 x = (x - 160) * 1.14 + 160, gun 1
// x = (x - 480) * 1.14 + 480 ([gp-0x69E4], [gp-0x69E0]), and below the middle y = (y - 224) * 1.31 + 224
// ([gp-0x69DC]). A console does that to a real gun too; with a crosshair on the picture it shows, so the pretend gun
// is pointed where the game's own rescaling brings the shot onto the crosshair (the user: "on the crosshair").
// Set at each read of gun 1 (tc3GunconReport); 0 = no rescaling now.
std::atomic<float> g_splitX[2]{{0.0f}, {0.0f}}, g_splitY{0.0f};

// An aim (u, v in the 4:3 picture) for gun 0 or 1, moved so that the game's split screen rescaling brings it back.
void splitUndo(double& u, double& v, int gun) {
    const double kx = g_splitX[gun & 1].load(std::memory_order_relaxed), ky = g_splitY.load(std::memory_order_relaxed);
    if (!(kx > 0.5 && ky > 0.5)) return;
    const double centre = (gun & 1) ? 480.0 : 160.0;
    u = (centre + (u * 640.0 - centre) / kx) / 640.0;
    // Upright, the hit lands twice as far from the middle line (y 224) as the game's aim: measured 2026-11-27 with
    // sparks in a muted scripted run (aim y 144, sparks at y 67-79, x exact; the user: shots on the middle line land
    // on target, further off the further up or down). The split view's hit area is 224 lines tall (the mode 1/4 row
    // of the table at 0x3AD0D0: y 112-335), the picture 448. So the aim is put half as far from the middle, and
    // below the middle the game's own 1.31 is undone as well. TC2_SPLIT_Y=<factor> overrides the 2 (tests).
    static const double hitY = [] { const char* e = std::getenv("TC2_SPLIT_Y"); const double f = e ? std::atof(e) : 0.0; return f > 0.2 ? f : 2.0; }();
    double y = 224.0 + (v * 448.0 - 224.0) / hitY;
    if (y >= 224.0) y = 224.0 + (y - 224.0) / ky;
    v = y / 448.0;
}

bool seatReport(const Aim& aim, uint8_t report[6], int gun = 0) {
    RECT client{};
    const HWND window = gameWindowInFront(client);
    if (!aim.front) { put(report, 0, 0, 0); return true; }   // not in front: nothing pressed, pointing away
    if (tc3QuickMenuOpen()) { put(report, 0, 0, 0); return true; }   // the Quick Menu has the mouse

    uint16_t pressed = aim.add;
    // The bindings are settings (the Quick Menu's CONTROLS page changes them); two keys or buttons an action.
    // A binding that is a mouse button is read from the seat's own mouse where it has one (see Aim::mouseButtons).
    const auto bound = [&aim](int vk) {
        if (vk <= 0) return false;
        const int bit = vk == VK_LBUTTON ? 0 : vk == VK_RBUTTON ? 1 : vk == VK_MBUTTON ? 2 : vk == VK_XBUTTON1 ? 3 : vk == VK_XBUTTON2 ? 4 : -1;
        if (bit >= 0 && aim.mouseButtons != -1) return aim.mouseButtons >= 0 && ((aim.mouseButtons >> bit) & 1) != 0;
        return seatKey(aim, vk);
    };
    const auto held = [window, &bound, &aim](int action) {
        if (!window) return false;
        Tc3Settings& settings = tc3Settings();
        std::atomic<int>(*keys)[2] = tc3KeysOf(settings, aim.gun);                  // the seat's own gun's keys (issue 14)
        return bound(keys[action][0].load()) || bound(keys[action][1].load());
    };
    if (held(kBindTrigger)) pressed |= kTrigger;
    if (held(kBindAction)) pressed |= kA;
    if (held(kBindUp)) pressed |= kUp;
    if (held(kBindDown)) pressed |= kDown;
    if (held(kBindLeft)) pressed |= kLeft;
    if (held(kBindRight)) pressed |= kRight;
    if (aim.keyStart && held(kBindStart)) pressed |= kStart;
    if (held(kBindSelect)) pressed |= kSelect;
    // the controller and the Wii Remote, each by its table
    pressed |= tc3PadToGun(aim.pad, aim.gun);
    pressed |= tc3WiiToGun(aim.wii, aim.gun);

    int x = 0, y = 0;
    double u = aim.u, v = aim.v;
    if (aim.valid) {
        splitUndo(u, v, gun);   // the split screen: undo the game's rescaling (in its 640x448 screen)
        x = static_cast<int>(std::lround((u * 640.0 - 320.0) * 0.9025 + kCentreX));
        y = static_cast<int>(std::lround((v * 240.0 - 120.0) * 0.975 + kCentreY));
    }
    put(report, pressed, x, y);
    // TC3_AIM_LOG=1 (test): each seat's buttons as sent, when they change
    static const bool log = [] { const char* e = std::getenv("TC3_AIM_LOG"); return e && e[0] == '1'; }();
    static uint16_t said[2] = {0xFFFF, 0xFFFF};
    if (log && said[aim.gun & 1] != pressed) { said[aim.gun & 1] = pressed; std::fprintf(stderr, "[gun] seat %d buttons %04x\n", (aim.gun & 1) + 1, pressed); }
    return true;
}
}

bool tc3GunconReport(PS2Runtime* runtime, uint8_t report[6]) {
    // Two players: the second gun is not plugged in (tc3GunconSecond) before the boot calibration has been through
    // (Crisis Zone, 2026-11-27: plugged in ahead of it, the calibration turned to the second gun as well and never
    // ended; during it, the gun got no offsets). The calibration helper below must have run and stopped once; a boot
    // without one counts after 30 s.
    // [tc2] The second gun has had no calibration (the helper answers the first gun's at boot) and both are the same
    // pretend gun, so the second gun's calibration entry is kept equal to the first's: 20 bytes from 0x3AD4B8 (the second gun's: 0x3AD4E0; 40 bytes a player, the second 20 another gun kind's). Measured 2026-11-27 from memory dumps before and after the boot calibration: gun 1 -32, 38, 211, 62, 0 (the game sent it x -64), gun 2 0, 0, 211, 62, 0 (sent x 0), as in Crisis Zone, where that put the second gun's shots left of its crosshair.
    // The game sends a gun its offsets only when it connects, so if the entry has to be set while the second gun is
    // plugged in, it is taken out for a second and put back.
    if (runtime) {   // the split screen's rescaling, for seatReport
        const uint8_t* ram = runtime->memory().getRDRAM();
        const uint32_t mode = gpWord(ram, 0x1BD8u);
        float kx0 = 0.0f, kx1 = 0.0f, ky = 0.0f;
        static const bool undo = [] { const char* e = std::getenv("TC2_SPLIT_AIM"); return !(e && e[0] == '0'); }();
        if (undo && (mode == 1u || mode == 4u)) {
            std::memcpy(&kx0, ram + kGp - 0x69E4u, 4); std::memcpy(&kx1, ram + kGp - 0x69E0u, 4); std::memcpy(&ky, ram + kGp - 0x69DCu, 4);
            if (!(kx0 > 0.5f && kx0 < 4.0f && kx1 > 0.5f && kx1 < 4.0f && ky > 0.5f && ky < 4.0f)) kx0 = kx1 = ky = 0.0f;
        }
        g_splitX[0].store(kx0, std::memory_order_relaxed); g_splitX[1].store(kx1, std::memory_order_relaxed); g_splitY.store(ky, std::memory_order_relaxed);
    }
    {
        static bool saw = false, done = false;
        static const auto firstReport = std::chrono::steady_clock::now();
        const bool calibrating = g_autoCalibrating.load(std::memory_order_relaxed);
        if (calibrating) saw = true; else if (saw) done = true;
        const bool booted = done || (!saw && std::chrono::steady_clock::now() - firstReport > std::chrono::seconds(30));
        bool ready = false;
        if (runtime && booted && !calibrating) {
            uint8_t* rdram = runtime->memory().getRDRAM();
            if (std::memcmp(rdram + 0x3AD4E0u, rdram + 0x3AD4B8u, 20) != 0) {
                std::memcpy(rdram + 0x3AD4E0u, rdram + 0x3AD4B8u, 20);
                g_secondHoldNs.store(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         (std::chrono::steady_clock::now() + std::chrono::seconds(1)).time_since_epoch()).count());
                std::fprintf(stderr, "[seats] the second gun's calibration set from the first's\n"); std::fflush(stderr);
            }
            ready = true;
        }
        g_secondReady.store(ready, std::memory_order_relaxed);
    }
    // Test: TC3_GUNCON_MAPTEST=1 prints the controller's fixed layout once (each button, with either pair as the trigger).
    static const bool mapTested = [] {
        const char* v = std::getenv("TC3_GUNCON_MAPTEST");
        if (!(v && v[0] == '1')) return false;
        static const struct { uint16_t bit; const char* name; } pads[] = {
            {kPadRB, "RB"}, {kPadRT, "RT"}, {kPadLB, "LB"}, {kPadLT, "LT"}, {kPadX, "X"}, {kPadY, "Y"}, {kPadA, "A"}, {kPadB, "B"},
            {kPadUp, "UP"}, {kPadDown, "DOWN"}, {kPadLeft, "LEFT"}, {kPadRight, "RIGHT"}, {kPadStart, "START"}, {kPadBack, "BACK"},
            {kPadL3, "L3"}, {kPadR3, "R3"}};
        static const struct { uint16_t bit; const char* name; } guns[] = {
            {kTrigger, "TRIGGER"}, {kA, "A"}, {kB, "B"}, {kC, "C"}, {kUp, "UP"}, {kDown, "DOWN"}, {kLeft, "LEFT"}, {kRight, "RIGHT"},
            {kStart, "START"}, {kSelect, "SELECT"}};
        const auto names = [](uint16_t bits) {
            std::string s;
            for (const auto& g : guns) if (bits & g.bit) s += std::string(s.empty() ? "" : "+") + g.name;
            return s.empty() ? std::string("-") : s;
        };
        for (const auto& p : pads)
            std::fprintf(stderr, "[tc3:guncon] map %-6s -> %-8s\n", p.name, names(tc3PadToGun(p.bit)).c_str());
        static const struct { uint16_t bit; const char* name; } remotes[] = {
            {kWiiB, "B"}, {kWiiA, "A"}, {kWiiOne, "1"}, {kWiiTwo, "2"}, {kWiiPlus, "PLUS"}, {kWiiMinus, "MINUS"}, {kWiiHome, "HOME"},
            {kWiiUp, "UP"}, {kWiiDown, "DOWN"}, {kWiiLeft, "LEFT"}, {kWiiRight, "RIGHT"}};
        for (const auto& p : remotes)
            std::fprintf(stderr, "[tc3:guncon] map remote %-6s -> %-8s%s\n", p.name, names(tc3WiiToGun(p.bit)).c_str(), wiiMenuHeld(p.bit) ? " (the Quick Menu)" : "");
        std::fprintf(stderr, "[tc3:guncon] map BACK+START -> %s\n", padMenuHeld(kPadBack | kPadStart) ? "the Quick Menu" : names(tc3PadToGun(kPadBack | kPadStart)).c_str());
        std::fflush(stderr);
        return true;
    }();
    (void)mapTested;
    // The calibration at boot.
    static const bool autoCalibrate = [] { const char* v = std::getenv("TC3_GUNCON_AUTOCAL"); return !(v && v[0] == '0'); }();
    static uint32_t inStep = 0, lastStep = ~0u;
    if (autoCalibrate && runtime) {
        const uint8_t* rdram = runtime->memory().getRDRAM();
        const uint32_t state = gpWord(rdram, kCalState), kind = gpWord(rdram, kCalKind), step = gpWord(rdram, kCalStep);
        const uint32_t key = (state == 3u && kind == 0x81u) ? step : ~0u;
        if (key != lastStep) { lastStep = key; inStep = 0; }
        {   // the notice exactly while the calibration screen is up: steps 10-12 (2026-11-21, measured: the screen is
            // shown from step 10 and gone when the step leaves 12; the steps follow each other with no gap)
            const bool on = key >= 10u && key <= 12u;
            if (on != g_autoCalibrating.load(std::memory_order_relaxed)) {
                g_autoCalibrating.store(on, std::memory_order_relaxed);
                std::fprintf(stderr, "[tc3:guncon] automatic calibration %s at %.2f s\n", on ? "started" : "finished",
                             std::chrono::duration<double>(std::chrono::steady_clock::now() - g_processStart).count()); std::fflush(stderr);
            }
        }
        ++inStep;
        if (key == 10u) {                      // the screen is coming up: it waits here until the gun points at the picture
            put(report, 0, kCentreX, kCentreY);
            return true;
        }
        if (key == 11u) {                      // waiting for the calibration shot: one every 1.5 s until it takes
            const uint32_t at = inStep % 188u;
            if (at >= 60u && at < 72u) {
                const bool dark = at >= 67u;
                put(report, kTrigger, dark ? 0 : kCentreX, dark ? 0 : kCentreY);
                if (at == 60u) { std::fprintf(stderr, "[tc3:guncon] calibration shot\n"); std::fflush(stderr); }
                return true;
            }
            put(report, 0, kCentreX, kCentreY);
            return true;
        }
        if (key == 12u) {                      // test shots offered: A ends the calibration
            const uint32_t at = inStep % 188u;
            const bool press = at >= 40u && at < 52u;
            if (at == 40u) { std::fprintf(stderr, "[tc3:guncon] calibration accepted (A)\n"); std::fflush(stderr); }
            put(report, press ? kA : 0, kCentreX, kCentreY);
            return true;
        }
    }

    // Diagnostic: TC3_GUNCON_AIM=<u>,<v> (0..1 each) fixes the aim there whatever the window and the mouse are doing,
    // with nothing pressed (the USB layer's TC3_GUNCON_PRESS adds buttons): for scripted shots in background runs.
    // [tc2] Also a schedule: TC3_GUNCON_AIM=<s>:<u>:<v>;<s>:<u>:<v>... aims at u,v from s seconds after the first
    // report on (for walking menus in background runs).
    struct AimAt { double s, u, v; };
    static const struct Fixed { bool on = false; std::vector<AimAt> list; Fixed() {
        const char* e = std::getenv("TC3_GUNCON_AIM");
        if (!e) return;
        double s, u, v; int used = 0;
        if (std::strchr(e, ':')) {
            for (const char* p = e; std::sscanf(p, "%lf:%lf:%lf%n", &s, &u, &v, &used) == 3; p += used + (p[used] == ';' ? 1 : 0)) {
                list.push_back({s, u, v});
                if (p[used] != ';') break;
            }
        } else if (std::sscanf(e, "%lf,%lf", &u, &v) == 2) list.push_back({0.0, u, v});
        on = !list.empty();
    } } fixed;
    if (fixed.on) {
        static const auto first = std::chrono::steady_clock::now();
        const double now = std::chrono::duration<double>(std::chrono::steady_clock::now() - first).count();
        AimAt at = fixed.list.front();
        for (const AimAt& a : fixed.list) if (a.s <= now) at = a;
        splitUndo(at.u, at.v, 0);   // as a device's aim (seatReport), so tests go the same way
        put(report, 0, static_cast<int>(std::lround((at.u * 640.0 - 320.0) * 0.9025 + kCentreX)), static_cast<int>(std::lround((at.v * 240.0 - 120.0) * 0.975 + kCentreY)));
        return true;
    }
    return seatReport(aimNow(), report);
}

// The Quick Menu's PLAYERS page: each player's device (0 the mouse and keyboard, 1 the controller, 2 the Wii Remote,
// 5 the second Wii Remote, from kTc3MouseFirst each mouse-like device by itself;
// -1 for player 1 = whichever was used last, for player 2 = nobody), and setting them (player 2 to -1 = leaves).
void tc3SeatsGet(int& one, int& two) {
    seatsNow();
    one = g_seatLiveOne.load(std::memory_order_relaxed); two = g_seatLiveTwo.load(std::memory_order_relaxed);
}
void tc3SeatsSet(int one, int two) {
    g_seatWantOne.store(one); g_seatWantTwo.store(two);
    g_seatAsked.store(true);
}
// Where the second player's gun points, as tc3GunconAim; false with one player (for its crosshair).
bool tc3GunconAim2(double& u, double& v) {
    const Seats seats = seatsNow();
    u = seats.two.u; v = seats.two.v;
    return seats.second >= 0 && seats.two.valid;
}
// The second gun (two players): whether one is to be plugged in now, and its report from seat 2.
bool tc3GunconSecond() {
    if (seatsNow().second < 0 || !g_secondReady.load(std::memory_order_relaxed)) return false;
    const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    return now >= g_secondHoldNs.load(std::memory_order_relaxed);
}
bool tc3GunconReport2(PS2Runtime* /*runtime*/, uint8_t report[6]) {
    const Seats seats = seatsNow();
    if (seats.second < 0) return false;
    return seatReport(seats.two, report, 1);
}
