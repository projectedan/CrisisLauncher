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
// A controller (tc3_pad.cpp), also only while the game's window is in front. Its layout is fixed (user, 2026-11-20:
// "that's the extent of change users would want on a pad"; tc3PadToGun below). One choice: which shoulder pair is the
// trigger (the CONTROLS page's first line, shown with the controller in use; Tc3Settings::padSwapSides):
//   RB, RT                the trigger            (swapped: LB, LT)
//   X, Y                  the gun's A            B, A              the gun's B
//   LB, LT                the gun's C            (swapped: RB, RT)
//   d-pad                 the gun's d-pad        Start             Start              Back              Select
// In play the game treats A, B, C and the d-pad alike as the action button (reload / take cover).
//   Back + Start          the Quick Menu (fixed; neither reaches the game while both are down, and Start is
//                         held back while Back is down)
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
// is pointing off the screen, as with the real gun. Fixed buttons for now:
//   B (underneath)        trigger            A                 the gun's A (the action button)
//   1, 2                  the gun's B, C     d-pad             the gun's d-pad
//   +                     Start              -                 Select      Home   the Quick Menu
// Which device aims: the one touched last (for the remote: a button, or its pointer moving). A stick pushed or a pad button pressed hands the aim to the controller;
// the mouse moved or clicked hands it back. Buttons of both always work.
//   TC3_AIM_LOG=1         test: the aim (source, u, v) ten times a second on stderr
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
#include "tc3_pad.h"
#include "tc3_wiimote.h"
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
}

namespace {
// The mouse pointer's place in the picture.
bool mouseAim(double& u, double& v) {
    RECT client{};
    const HWND window = gameWindowInFront(client);
    if (!window) return false;
    double pw = client.right, ph = client.bottom;                // the renderer letterboxes the picture to 4:3,
    if (tc3Settings().aspect.load() == 0) {                      // unless it is set to fill the window
        if (pw * 3.0 > ph * 4.0) pw = ph * 4.0 / 3.0; else ph = pw * 3.0 / 4.0;
    }
    const double left = (client.right - pw) * 0.5, top = (client.bottom - ph) * 0.5;
    POINT p{};
    if (!GetCursorPos(&p) || !ScreenToClient(window, &p)) return false;
    u = (p.x + 0.5 - left) / pw; v = (p.y + 0.5 - top) / ph;
    return u >= 0.0 && u < 1.0 && v >= 0.0 && v < 1.0;
}

// The aim, whichever device has it. Asked for by the gun's reports (125 a second), the crosshair and the Quick Menu
// (each field), from different threads: worked out at most every 2 ms and kept.
std::atomic<bool> g_padConnected{false}, g_padGyro{false};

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
struct Aim { bool valid = false; double u = 0.5, v = 0.5; int source = 0; uint16_t pad = 0, wii = 0; bool front = false;
             bool keys = true, keyStart = true; uint16_t add = 0; };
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
    static int joining = -1, tapFrom = -1;                   // a device holding Start for a seat; one whose Start is handed on
    static auto joinSince = at, tapUntil = at, goneSince = at;
    static bool gone = false;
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
    const bool haveRemote = tc3WiimoteRead(remote);
    static double remoteU = 0.5, remoteV = 0.5;
    bool remoteMoved = false;
    if (haveRemote && remote.pointing && std::fabs(remote.u - remoteU) + std::fabs(remote.v - remoteV) > 0.02) { remoteMoved = true; remoteU = remote.u; remoteV = remote.v; }

    // what each device is doing (0 mouse and keyboard, 1 controller, 2 Wii Remote)
    const auto keyDown = [window](int action) {
        if (!window) return false;
        Tc3Settings& settings = tc3Settings();
        const int a = settings.bind[action][0].load(), b = settings.bind[action][1].load();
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
    if (!menuNow && menuBefore && seats.second < 0 && ((beforeMenu == 1 && havePad) || (beforeMenu == 2 && haveRemote))) aim.source = beforeMenu;
    menuBefore = menuNow;
    const bool otherPlays = !menuNow && ((aim.source == 1 && havePad) || (aim.source == 2 && haveRemote));
    bool active[3] = {otherPlays ? freshClick : window && (mouseMoved || mouseClick), front && havePad && (push > 0.25 || pad.buttons != 0),
                      front && haveRemote && (remote.buttons != 0 || remoteMoved)};
    const bool start[3] = {keyDown(kBindStart), front && havePad && (pad.buttons & kPadStart) != 0 && (pad.buttons & kPadBack) == 0,
                           front && haveRemote && (remote.buttons & kWiiPlus) != 0};
    const bool have[3] = {true, havePad, haveRemote};
    static const char* const kDevice[3] = {"mouse and keyboard", "controller", "Wii Remote"};
    uint16_t padButtons = (havePad && front) ? pad.buttons : 0, wiiButtons = (haveRemote && front) ? remote.buttons : 0;
    bool keyStart = true;
    aim.add = 0;
    if (g_seatAsked.exchange(false)) {                         // the PLAYERS page's APPLY
        const int one = g_seatWantOne.load(), two = g_seatWantTwo.load();
        if (two >= 0 && two <= 2 && one >= 0 && one <= 2 && one != two && have[one] && have[two]) {
            seat1 = one; seats.second = two; fixed1 = -1; joining = -1; tapFrom = -1; gone = false;
            std::fprintf(stderr, "[seats] set in the Quick Menu: player 1 the %s, player 2 the %s\n", kDevice[one], kDevice[two]);
        } else if (two < 0) {
            if (seats.second >= 0) std::fprintf(stderr, "[seats] player 2 left (the Quick Menu): one player again\n");
            seats.second = -1; joining = -1; tapFrom = -1;
            fixed1 = one >= 0 && one <= 2 && have[one] ? one : -1;
            std::fprintf(stderr, "[seats] player 1: %s\n", fixed1 >= 0 ? kDevice[fixed1] : "the device used last");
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
            for (const int device : {1, 2, 0})
                if (device != aim.source && start[device]) { joining = device; joinSince = now; break; }
        if (joining >= 0) {
            active[joining] = false;                           // it does not take the first player's gun meanwhile
            if (joining == 1) padButtons &= static_cast<uint16_t>(~kPadStart);
            else if (joining == 2) wiiButtons &= static_cast<uint16_t>(~kWiiPlus);
            else keyStart = false;
            if (std::chrono::duration<double>(now - joinSince).count() >= kJoinHoldSeconds) {
                seat1 = aim.source; seats.second = joining; joining = -1; gone = false;
                std::fprintf(stderr, "[seats] player 2 joined with the %s; player 1 keeps the %s\n", kDevice[seats.second], kDevice[seat1]);
                std::fflush(stderr);
            }
        }
        if (tapFrom >= 0) {
            if (now < tapUntil) aim.add = kStart; else tapFrom = -1;
        }
    }
    if (seats.second < 0) {
        if (fixed1 >= 0 && !have[fixed1]) fixed1 = -1;          // that device is gone: the last used again
        if (fixed1 >= 0) aim.source = fixed1;
        else if (active[1]) aim.source = 1;
        else if (active[2]) aim.source = 2;
        else if (active[0]) aim.source = 0;
        if ((aim.source == 1 && !havePad) || (aim.source == 2 && !haveRemote)) aim.source = 0;
        aim.pad = padButtons; aim.wii = wiiButtons; aim.keys = true; aim.keyStart = keyStart;
    } else {
        const bool missing = !have[seat1] || !have[seats.second];
        if (!missing) gone = false;
        else if (!gone) { gone = true; goneSince = now; }
        else if (now - goneSince >= std::chrono::seconds(3)) {
            std::fprintf(stderr, "[seats] the %s is gone: one player again\n", kDevice[have[seat1] ? seats.second : seat1]);
            std::fflush(stderr);
            if (have[seats.second] && !have[seat1]) aim.source = seats.second;   // the one left plays on
            seats.second = -1; gone = false; fixed1 = -1;
            aim.pad = padButtons; aim.wii = wiiButtons; aim.keys = true; aim.keyStart = true;
        }
    }
    if (seats.second >= 0) {
        const bool keysToTwo = seats.second == 0;
        aim.source = seat1;
        aim.pad = seat1 == 1 ? padButtons : 0; aim.wii = seat1 == 2 ? wiiButtons : 0; aim.keys = !keysToTwo; aim.keyStart = true;
        aim2 = Aim{};
        aim2.source = seats.second; aim2.front = front;
        aim2.pad = seats.second == 1 ? padButtons : 0; aim2.wii = seats.second == 2 ? wiiButtons : 0; aim2.keys = keysToTwo;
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
        } else a.valid = mouseAim(a.u, a.v);
    };
    place(aim);
    if (two) place(aim2);
    else if (aim.source == 0) {
        // the controller takes over from the middle (snap) or from where the mouse is (free)
        const bool keep = aim.valid && freeAim;
        padU = keep ? std::clamp(aim.u, 0.01, 0.99) : 0.5; padV = keep ? std::clamp(aim.v, 0.01, 0.99) : 0.5;
    }
    g_padConnected.store(havePad, std::memory_order_relaxed);
    if (g_aimTrace) {
        static const char* const kNames[3] = {"mouse", "controller", "Wii Remote"};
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
            std::fprintf(stderr, "[aim] %s u %.3f v %.3f %s pad %04x\n", aim.source == 2 ? "wii" : aim.source ? "pad" : "mouse", aim.u, aim.v, aim.valid ? "on" : "off", aim.pad);
            if (two) std::fprintf(stderr, "[aim] player 2: %s u %.3f v %.3f %s\n", kDevice[aim2.source], aim2.u, aim2.v, aim2.valid ? "on" : "off");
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
int tc3GunconSource() { return aimNow().source; }
bool tc3GunconAutoCalibratingNow() { return g_autoCalibrating.load(std::memory_order_relaxed); }   // the boot calibration is being answered
int tc3GunconPadButtons() { return aimNow().pad; }
// The controller's fixed layout (see the top of the file): its buttons as the gun's report bits.
uint16_t tc3PadToGun(uint16_t pad, bool swapSides) {
    const uint16_t right = kPadRB | kPadRT, left = kPadLB | kPadLT;
    uint16_t gun = 0;
    if (pad & (swapSides ? left : right)) gun |= kTrigger;
    if (pad & (swapSides ? right : left)) gun |= kC;
    if (pad & (kPadX | kPadY)) gun |= kA;
    if (pad & (kPadA | kPadB)) gun |= kB;
    if (pad & kPadUp) gun |= kUp;
    if (pad & kPadDown) gun |= kDown;
    if (pad & kPadLeft) gun |= kLeft;
    if (pad & kPadRight) gun |= kRight;
    if (pad & kPadStart) gun |= kStart;
    if (pad & kPadBack) gun |= kSelect;
    return gun;
}
// In the Quick Menu the controller shoots with its trigger buttons (whichever pair is chosen), and A.
bool tc3GunconPadFire() {
    const Seats seats = seatsNow();
    const uint16_t pad = seats.one.pad | seats.two.pad, wii = seats.one.wii | seats.two.wii;   // either player's
    const bool swap = tc3Settings().padSwapSides.load(std::memory_order_relaxed) == 1;
    return (pad & static_cast<uint16_t>((swap ? (kPadLB | kPadLT) : (kPadRB | kPadRT)) | kPadA)) != 0 ||
           (wii & (kWiiB | kWiiA)) != 0;                         // the Wii Remote's B or A
}
bool tc3GunconPadMenu() {
    const Seats seats = seatsNow();
    const uint16_t pad = seats.one.pad | seats.two.pad, wii = seats.one.wii | seats.two.wii;
    return ((pad & kPadBack) != 0 && (pad & kPadStart) != 0) || (wii & kWiiHome) != 0;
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
    const auto held = [window, &aim](int action) {
        if (!window || !aim.keys) return false;
        Tc3Settings& settings = tc3Settings();
        const int a = settings.bind[action][0].load(), b = settings.bind[action][1].load();
        return (a > 0 && down(a)) || (b > 0 && down(b));
    };
    if (held(kBindTrigger)) pressed |= kTrigger;
    if (held(kBindAction)) pressed |= kA;
    if (held(kBindUp)) pressed |= kUp;
    if (held(kBindDown)) pressed |= kDown;
    if (held(kBindLeft)) pressed |= kLeft;
    if (held(kBindRight)) pressed |= kRight;
    if (aim.keyStart && held(kBindStart)) pressed |= kStart;
    if (held(kBindSelect)) pressed |= kSelect;
    // the controller (fixed layout); Start is held back while Back is down, so that Back + Start (the Quick Menu) does
    // not pause
    uint16_t buttons = aim.pad;
    if (buttons & kPadBack) buttons &= static_cast<uint16_t>(~kPadStart);
    pressed |= tc3PadToGun(buttons, tc3Settings().padSwapSides.load(std::memory_order_relaxed) == 1);
    // the Wii Remote (fixed)
    if (aim.wii & kWiiB) pressed |= kTrigger;
    if (aim.wii & kWiiA) pressed |= kA;
    if (aim.wii & kWiiOne) pressed |= kB;
    if (aim.wii & kWiiTwo) pressed |= kC;
    if (aim.wii & kWiiUp) pressed |= kUp;
    if (aim.wii & kWiiDown) pressed |= kDown;
    if (aim.wii & kWiiLeft) pressed |= kLeft;
    if (aim.wii & kWiiRight) pressed |= kRight;
    if (aim.wii & kWiiPlus) pressed |= kStart;
    if (aim.wii & kWiiMinus) pressed |= kSelect;

    int x = 0, y = 0;
    double u = aim.u, v = aim.v;
    if (aim.valid) {
        splitUndo(u, v, gun);   // the split screen: undo the game's rescaling (in its 640x448 screen)
        x = static_cast<int>(std::lround((u * 640.0 - 320.0) * 0.9025 + kCentreX));
        y = static_cast<int>(std::lround((v * 240.0 - 120.0) * 0.975 + kCentreY));
    }
    put(report, pressed, x, y);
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
            std::fprintf(stderr, "[tc3:guncon] map %-6s -> %-8s (sides swapped: %s)\n", p.name, names(tc3PadToGun(p.bit, false)).c_str(),
                         names(tc3PadToGun(p.bit, true)).c_str());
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

// The Quick Menu's PLAYERS page: each player's device (0 the mouse and keyboard, 1 the controller, 2 the Wii Remote;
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
