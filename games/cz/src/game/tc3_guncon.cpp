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
#include <string>
#include <vector>

namespace {
// [cz-recomp] Crisis Zone's gun calibration at boot (2026-11-21), from the code and scripted runs. Its gp is
// 0x0045C4F0; the scene word [gp-0x5BE0] is 1 for GunAdjust (FUN_00123650). Its part, [gp-0x5B50]: 0 the alignment
// ([gp-0x56B0] 5 waits for the centre shot, 7 asks "Is the gunsight aligned correctly?", A answers), 0x40 the
// brightness test (FUN_00122850), then 0x50 on the way out. The brightness test's own step [gp-0x5B5C]: 0x10/0x20
// waiting for the trigger with the aim inside the box (x 19..492, y 120..305 as the game counts), 0x41-0x44 and 0x30
// flashing the box brighter by one level [gp-0x5B54] a frame while the trigger is held, until the gun sees it: a
// level from 0x18 to 0x60 is "OK" (0x70), outside it 0x60, the trigger let go early 0x50; then 0x40, the result
// shown, where A ends the screen (0x80). The level is not kept: the screen only tells the player about their TV.
// The centre shot also measures the gun's delay (FUN_00195E40): on the pull the screen goes black and a counter
// [gp-0x56F4] starts at 16, one less each frame; the first report of no light sets the delay [gp-0x56D8] to 14 minus
// the counter (a reading above 13 is refused). A shot is read that delay plus [gp-0x56DC] (2, fixed) frames after the
// pull, and the machine gun re-arms that wait every 4 frames while the trigger is held (FUN_0015FEA0): with a delay
// of 3 (no light reported at 11) no round after the first is ever read (the user, 2026-11-21: "only the first shot of
// my automatic weapon is registering"); a real gun measures 2 (the game's default), which reads every round.
constexpr uint32_t kGp = 0x0045C4F0u;
constexpr uint32_t kScene = 0x5BE0u, kPart = 0x5B50u, kAlign = 0x56B0u, kTest = 0x5B5Cu, kLevel = 0x5B54u;
constexpr uint32_t kBlackCount = 0x56F4u, kGunDelay = 0x56D8u;
uint32_t gpWord(const uint8_t* rdram, uint32_t below) { uint32_t v; std::memcpy(&v, rdram + kGp - below, 4); return v; }
std::atomic<bool> g_autoCalibrating{false};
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

void put(uint8_t report[6], uint16_t pressed, int x, int y) {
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

    RECT client{};
    const HWND window = gameWindowInFront(client);
    Tc3Pad pad{};
    const bool havePad = tc3PadRead(pad);
    const bool front = window != nullptr || tc3PadScripted();
    // who aims
    bool mouseMoved = false;
    POINT p{};
    if (GetCursorPos(&p)) {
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
bool tc3GunconAutoCalibratingNow() { return g_autoCalibrating.load(std::memory_order_relaxed); }   // [cz] the boot calibration is being answered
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
bool seatReport(const Aim& aim, uint8_t report[6]) {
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
    const double u = aim.u, v = aim.v;
    if (aim.valid) {
        x = static_cast<int>(std::lround((u * 640.0 - 320.0) * 0.9025 + kCentreX));
        y = static_cast<int>(std::lround((v * 240.0 - 120.0) * 0.975 + kCentreY));
    }
    put(report, pressed, x, y);
    return true;
}
}

double czSeconds();   // cz_overrides.cpp: the diagnostics' shared clock
bool tc3GunconReport(PS2Runtime* runtime, uint8_t report[6]) {
    // [cz] Two guns: the second gun has had no calibration (the helper below answers the first gun's at boot), and
    // both are the same pretend gun, so the second gun's calibration entry is kept equal to the first's: 20 bytes a
    // gun from 0x7FF8E0 (the X offset the game sends the gun, twice it; then the Y offset, the X and Y divisors the
    // gun update FUN_001964C0 uses, one more word). Measured 2026-11-27: gun 1 had -32 and 38 (the game sent it
    // "x -64"), gun 2 0 and 0, and read 28 of 511 to the left and 38 lines low (the user: "shots landing noticeably
    // left of the crosshair"). The game sends a gun its offsets only when it connects, so the second gun is not
    // plugged in (tc3GunconSecond) while the boot calibration runs or before its entry is right, and if the entry
    // has to be set while it is plugged in it is taken out for a second and put back (the user set the seats 10 s
    // after launch, during the calibration: gun 2 got x 0 and stayed off after the entry was set).
    // Nor before the boot calibration has been through: plugged in ahead of it (seats set 3 s after launch), the
    // calibration scene turned to the second gun as well and never ended. The scene (kScene) must have come and
    // gone once; a boot that shows none counts after 30 s.
    {
        static bool sawScene = false, sceneDone = false;
        static const auto firstReport = std::chrono::steady_clock::now();
        const bool scene = runtime && gpWord(runtime->memory().getRDRAM(), kScene) == 1u;
        if (scene) sawScene = true; else if (sawScene) sceneDone = true;
        const bool booted = sceneDone || (!sawScene && std::chrono::steady_clock::now() - firstReport > std::chrono::seconds(30));
        bool ready = false;
        if (runtime && booted && !scene && !g_autoCalibrating.load(std::memory_order_relaxed)) {
            uint8_t* rdram = runtime->memory().getRDRAM();
            if (std::memcmp(rdram + 0x7FF8F4u, rdram + 0x7FF8E0u, 20) != 0) {
                std::memcpy(rdram + 0x7FF8F4u, rdram + 0x7FF8E0u, 20);
                g_secondHoldNs.store(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         (std::chrono::steady_clock::now() + std::chrono::seconds(1)).time_since_epoch()).count());
                std::fprintf(stderr, "[seats] the second gun's calibration set from the first's\n"); std::fflush(stderr);
            }
            ready = true;
        }
        g_secondReady.store(ready, std::memory_order_relaxed);
    }
    // Diagnostic (CZ_GUN_STATS=1, or with a script): how often the game's USB driver asks for a report, every 5 s:
    // the count, the mean and longest gap between asks (the first link of the input's way into the game).
    {
        static const bool stats = [] { const char* v = std::getenv("CZ_GUN_STATS"); const char* s = std::getenv("TC3_GUNCON_SCRIPT");
                                       return (v && v[0] == '1') || (s && *s); }();
        if (stats) {
            static double last = -1.0, window = -1.0, worst = 0.0;
            static uint64_t count = 0;
            const double now = czSeconds();
            if (last >= 0.0) worst = std::max(worst, now - last);
            if (window < 0.0) window = now;
            last = now;
            ++count;
            if (now - window >= 5.0) {
                std::fprintf(stderr, "[tc3:guncon] reports %.1f-%.1f s: %llu (%.1f a second), mean gap %.2f ms, longest %.2f ms\n", window, now,
                             static_cast<unsigned long long>(count), count / (now - window), (now - window) * 1000.0 / count, worst * 1000.0);
                window = now; count = 0; worst = 0.0;
            }
        }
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
    // [cz-recomp] Test: TC3_GUNCON_SCRIPT=<s>:<action>;... (seconds since the first report; actions shot, a, start):
    // at each time the gun, aimed at the centre, fires the calibration helper's shot (trigger held 12 reports, the last
    // 5 reporting (0, 0) for the black frame) or presses A / Start for 12 reports. For finding a game's calibration
    // words from RAM dumps before the helper below knows them.
    // A shot can be aimed: <s>:shot@<u>/<v> (0..1 across and down the picture; the centre otherwise).
    struct GunStep { double s; int kind; int x, y; };
    static const std::vector<GunStep> gunScript = [] {
        std::vector<GunStep> list;
        const char* e = std::getenv("TC3_GUNCON_SCRIPT");
        for (const char* p = e; p && *p;) {
            double s = 0.0, u = 0.5, v = 0.5; char word[16] = {}; int used = 0;
            if (std::sscanf(p, "%lf:%15[a-z]%n", &s, word, &used) != 2) break;
            p += used;
            if (*p == '@') { int more = 0; if (std::sscanf(p, "@%lf/%lf%n", &u, &v, &more) == 2) p += more; }
            const int kind = std::strcmp(word, "shot") == 0 ? 1 : std::strcmp(word, "a") == 0 ? 2 : std::strcmp(word, "start") == 0 ? 3
                           : std::strcmp(word, "hold") == 0 ? 4 : std::strcmp(word, "b") == 0 ? 5 : std::strcmp(word, "c") == 0 ? 6
                           : std::strcmp(word, "select") == 0 ? 7 : std::strcmp(word, "aim") == 0 ? 8
                           : std::strcmp(word, "fire") == 0 ? 9 : std::strcmp(word, "out") == 0 ? 10
                           : std::strcmp(word, "auto") == 0 ? 11 : 0; // hold: the trigger down 2 s, seeing the picture; aim: nothing pressed;
                           // out: C held 2 s (Crisis Zone: out from behind the shield); auto: C and the trigger held 2 s;
                           // fire: a player's shot (12 reports seeing the picture; "shot" ends on 5 reports of no light,
                           // which a menu takes for a shot off the screen)
            if (kind) list.push_back({s, kind, static_cast<int>(std::lround((u * 640.0 - 320.0) * 0.9025 + kCentreX)),
                                      static_cast<int>(std::lround((v * 240.0 - 120.0) * 0.975 + kCentreY))});
            while (*p == ';' || *p == ',') ++p;
        }
        return list;
    }();
    if (!gunScript.empty()) {
        static const auto first = std::chrono::steady_clock::now();
        const double now = std::chrono::duration<double>(std::chrono::steady_clock::now() - first).count();
        // The gun rests where the last step aimed (menus highlight what the gun points at before the trigger), the
        // centre before the first.
        static int restX = kCentreX, restY = kCentreY;
        for (const auto& [s, kind, x, y] : gunScript) if (now >= s) { restX = x; restY = y; }
        for (const auto& [s, kind, x, y] : gunScript) {
            const int at = static_cast<int>((now - s) * 125.0); // reports since that time (one every 8 ms)
            if (at < 0 || at >= (kind == 4 || kind == 10 || kind == 11 ? 250 : 12)) continue;
            if (kind == 8) {
                put(report, 0, x, y);
            } else if (kind == 10 || kind == 11) {
                put(report, static_cast<uint16_t>(kC | (kind == 11 ? kTrigger : 0)), x, y);
            } else if (kind == 4 || kind == 9) {
                put(report, kTrigger, x, y);
            } else if (kind == 1) {
                const bool dark = at >= 7;
                put(report, kTrigger, dark ? 0 : x, dark ? 0 : y);
            } else {
                put(report, kind == 2 ? kA : kind == 5 ? kB : kind == 6 ? kC : kind == 7 ? kSelect : kStart, x, y);
            }
            static const char* const kNames[12] = {"?", "shot", "A", "Start", "hold", "B", "C", "Select", "aim", "fire", "out", "auto"};
            {   // each step once, on its first report, with the diagnostics' shared clock (czSeconds, cz_overrides.cpp)
                static double said = -1.0;
                if (said != s) { said = s; std::fprintf(stderr, "[tc3:guncon] script %.1f s: %s (clock %.3f)\n", s, kNames[kind <= 11 ? kind : 0], czSeconds()); }
            }
            return true;
        }
        // Between steps: the calibration helper below answers the calibration scene (so a script can start after
        // it); otherwise the gun rests at the centre with nothing pressed.
        if (!(runtime && gpWord(runtime->memory().getRDRAM(), kScene) == 1u)) {
            g_autoCalibrating.store(false, std::memory_order_relaxed);   // the helper's own "finished" is not reached here
            put(report, 0, restX, restY);
            return true;
        }
    }
    // The calibration at boot.
    static const bool autoCalibrate = [] { const char* v = std::getenv("TC3_GUNCON_AUTOCAL"); return !(v && v[0] == '0'); }();
    // [cz-recomp] The whole GunAdjust scene is answered here, aimed at the centre (inside the brightness box), while the
    // Quick Menu shows "automatic calibration, please wait" (tc3GunconAutoCalibrating). The words are above kGp.
    // Reports come 125 a second; each wait below repeats its press every 1.5 s (188 reports) until the game moves on.
    // The brightness test is answered as a real gun would on a well set TV: no light seen (the position (0, 0)) until
    // the box reaches level 0x30, inside the "OK" range 0x18-0x60; then the screen's result is left up 2 s before A.
    static uint32_t inStep = 0, lastKey = ~0u;
    static bool testOk = false;
    if (autoCalibrate && runtime) {
        const uint8_t* rdram = runtime->memory().getRDRAM();
        const bool on = gpWord(rdram, kScene) == 1u;
        if (on != g_autoCalibrating.load(std::memory_order_relaxed)) {
            g_autoCalibrating.store(on, std::memory_order_relaxed);
            std::fprintf(stderr, "[tc3:guncon] automatic calibration %s at %.2f s\n", on ? "started" : "finished",
                             std::chrono::duration<double>(std::chrono::steady_clock::now() - g_processStart).count()); std::fflush(stderr);
            testOk = false;
        }
        if (on) {
            const uint32_t part = gpWord(rdram, kPart), align = gpWord(rdram, kAlign), test = gpWord(rdram, kTest);
            const uint32_t key = part == 0u ? align : part == 0x40u ? 0x1000u | test : 0x2000u | part;
            if (key != lastKey) {
                lastKey = key; inStep = 0;
                if (key == (0x1000u | 0x70u)) testOk = true;
                if (key == (0x1000u | 0x50u) || key == (0x1000u | 0x60u)) testOk = false;
            }
            const uint32_t at = inStep++ % 188u;
            const auto once = [at](const char* what) { if (at == 60u) { std::fprintf(stderr, "[tc3:guncon] calibration: %s\n", what); std::fflush(stderr); } };
            if (key == 5u) {                                         // the centre shot (the trigger, then a dark frame)
                // Held 24 reports (about 11 frames). No light from the moment the game's black-frame counter is at 13
                // or below, as a real gun sees the black frame: the game reads it at 12 (a delay of 2) with our
                // reports' usual one-frame way in. Timed from the pull (7 reports) it was read at 11 (a delay of 3).
                const uint32_t black = gpWord(rdram, kBlackCount);
                const bool shooting = at >= 60u && at < 84u, dark = black != 0u && black <= 13u;
                once("centre shot");
                put(report, shooting ? kTrigger : 0, shooting && dark ? 0 : kCentreX, shooting && dark ? 0 : kCentreY);
                if (at == 100u) { std::fprintf(stderr, "[tc3:guncon] calibration: gun delay measured %u frames\n", gpWord(rdram, kGunDelay)); std::fflush(stderr); }
            } else if (key == 7u) {                                  // "Is the gunsight aligned correctly?"
                once("aligned (A)");
                put(report, at >= 60u && at < 72u ? kA : 0, kCentreX, kCentreY);
            } else if (key == (0x1000u | 0x10u) || key == (0x1000u | 0x20u)) {   // waiting for the trigger in the box
                once("brightness test");
                const bool pull = at >= 60u;                         // pressed from here on, held into the flashing
                put(report, pull ? kTrigger : 0, kCentreX, kCentreY);
            } else if (key == (0x1000u | 0x41u) || key == (0x1000u | 0x42u) || key == (0x1000u | 0x43u) || key == (0x1000u | 0x44u)
                       || key == (0x1000u | 0x30u)) {                // the box brightening: seen from level 0x30 on
                const bool seen = static_cast<int32_t>(gpWord(rdram, kLevel)) >= 0x30;
                put(report, kTrigger, seen ? kCentreX : 0, seen ? kCentreY : 0);
            } else if (key == (0x1000u | 0x40u) && testOk) {         // "OK" shown: A after 2 s
                if (inStep == 250u) { std::fprintf(stderr, "[tc3:guncon] calibration: brightness OK (A)\n"); std::fflush(stderr); }
                put(report, inStep >= 250u && (inStep - 250u) % 188u < 12u ? kA : 0, kCentreX, kCentreY);
            } else if (key == (0x1000u | 0x40u)) {                   // another result: let go, then try again
                once("brightness test again");
                put(report, at >= 60u ? kTrigger : 0, kCentreX, kCentreY);
            } else {
                put(report, 0, kCentreX, kCentreY);
            }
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
    return seatReport(seats.two, report);
}
