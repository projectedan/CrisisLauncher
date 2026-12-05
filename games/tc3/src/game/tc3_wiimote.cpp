// A Wii Remote as a light gun, talked to directly as a HID device with Windows' own interfaces (no library, no
// other program). The protocol is the published one (wiibrew.org/wiki/Wiimote); nothing here is copied code.
//
// Two ways a remote reaches the PC, both ending as a HID device that the rest of this file talks to:
//   - a Mayflash DolphinBar in its mode 4: the bar passes the remote through over USB (and is the infrared
//     lights as well). Nothing to do.
//   - the PC's own Bluetooth, with any sensor bar: pair() below, asked for from the Quick Menu (CONNECT WII
//     REMOTE) while the player presses 1 + 2 on the remote. It searches for Bluetooth devices named "Nintendo
//     RVL-CNT-01..." and switches Windows' HID service on for each (BluetoothSetServiceState), which makes
//     Windows connect it as a HID device without the PIN its own pairing window asks for. A remote that Windows
//     remembers from before but that is not connected is forgotten first (BluetoothRemoveDevice): a remote
//     joined with 1 + 2 does not come back by itself, and a remembered one cannot be joined again. This is the
//     way Dolphin connects remotes; written here from the Windows Bluetooth API's documentation.
//
// What happens (the game never waits on a device). Up to two remotes are read, remote 1 and remote 2 (GitHub issue
// 12, 2026-12-05: two players with two remotes; before, the first remote that answered was the only one read).
//   - a finder thread, every 2 s: the HID devices with Nintendo's vendor id 057E and product 0306 (Wii Remote) or
//     0330 (the -TR kind) that are not being read already are opened, in the order of their paths (a DolphinBar's
//     four places, MI_00 to MI_03, in the bar's own order), and asked for their status (report 15). Each that answers
//     (report 20) gets a reader thread of its own. A DolphinBar shows four such devices whether remotes are on or not.
//   - a reader switches the camera on (reports 13 and 1A, then the camera's registers at B00030, B00000, B0001A and
//     B00033 written with report 16, 50 ms apart) in "extended" mode, and asks for report 33 continuously: buttons,
//     accelerometer, four camera dots of 3 bytes each. At its first report 33 it is a remote: it takes the lowest
//     free number (remote 1, then remote 2) and lights that LED; a third waits for a number to come free. The
//     number is kept until the remote is gone, so remote 2 stays remote 2 (its player and its calibration) when
//     remote 1 goes. Each reader has its own aim state and uses its own number's calibration.
//   - each report 33: the buttons, and the pointer from the two dots of the sensor bar (see pointer()).
//   - a status report (20) at any time, e.g. when something is plugged into the remote, stops the reports, so
//     the request is sent again. No report for 1.5 s: the remote is taken for gone.
// Output reports go out with WriteFile at the length the device states, which is what a -TR remote and the
// DolphinBar need; if that fails, with HidD_SetOutputReport, which is what an old remote on Microsoft's Bluetooth
// stack needs.
//
// The pointer. The camera's picture is 1024 x 768 and the bar's two lights are two dots in it. When the remote
// turns right the dots go left, so the pointer runs against the dots sideways. The middle of the two dots is the
// aim; the line through them shows how the remote is rolled in the hand, and the middle is turned back by that
// angle about the picture's centre. With one dot left in view (aiming near an edge) the middle is kept at the
// distance it last had from that dot. `kReach` is how much of the camera's picture maps to the game's picture.
// More than two dots (the user's first run, 2026-11-15: three or four in a third of the samples, as a second dot
// stacked 85 to 250 camera pixels from each light): reflections of the lights, in a desk or the screen. The dots
// are split into the bar's two ends (the two farthest apart, and whichever end each other dot is nearer), and
// at each end the largest dot is taken, the camera reporting a size for each; between equals, the one nearer to
// where that end was. Dots all much closer together than the bar's ends last were are one end and its reflection.
// Which dot is the light and which the reflection is a guess; what matters most is not hopping between them.
// Uncalibrated, the pointer is the middle's offset from the camera's centre times kReach (a guess that suits
// sitting a metre or two away; the bar's place above or below the screen is not allowed for). Calibrated (the
// Quick Menu's REMOTE page: the player shoots four targets), the picture position is an affine function of the
// raw pointer (p, q) fitted to those four shots, which takes in the bar's place, the distance and any tilt of the
// bar, for the spot the player calibrated from. That is what lets the crosshair be switched off and the remote
// used like the real gun.
//   TC3_WIIMOTE=0          do not look for a remote
//   TC3_WIIMOTE_LOG=1      five times a second: buttons, the dots, the pointer (stderr)
//   TC3_WIIMOTE_TEST=1     test: no devices are looked for; two made-up remotes instead (testRemotes)
//   TC3_WIIMOTE_FLIP=x|y|xy   test: turn the pointer's sideways and/or up/down direction round
#define NOMINMAX
#include <windows.h>
#include <setupapi.h>
#include <hidsdi.h>
#include <bluetoothapis.h>
#include "tc3_wiimote.h"
#include "tc3_settings.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#pragma comment(lib, "hid.lib")
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "bthprops.lib")

namespace {
using Clock = std::chrono::steady_clock;
std::once_flag g_started;
std::mutex g_mutex;
struct Slot { bool have = false; int via = 0; Tc3Wiimote state; };
Slot g_slots[kTc3Remotes];                                   // remote 1 and remote 2 (under g_mutex)
std::vector<std::string> g_reading;                          // the device paths that have a reader now (under g_mutex)
std::atomic<bool> g_pairAsked{false};
std::atomic<int> g_pairing{0};                               // the Bluetooth search: 0 none, 2 searching, 3 none found, 4 no Bluetooth, 5 connecting

struct Device { HANDLE handle = INVALID_HANDLE_VALUE; DWORD in = 22, out = 22; bool bluetooth = false; };
void close(Device& d) { if (d.handle != INVALID_HANDLE_VALUE) { CancelIo(d.handle); CloseHandle(d.handle); d.handle = INVALID_HANDLE_VALUE; } }

// One output report: id and up to 21 bytes after it.
bool send(Device& d, const uint8_t* data, size_t size) {
    uint8_t buffer[64] = {};
    std::memcpy(buffer, data, std::min<size_t>(size, sizeof(buffer)));
    const DWORD length = std::clamp<DWORD>(d.out, static_cast<DWORD>(size), sizeof(buffer));
    OVERLAPPED io{}; io.hEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    DWORD written = 0;
    bool ok = WriteFile(d.handle, buffer, length, &written, &io) != 0;
    if (!ok && GetLastError() == ERROR_IO_PENDING) {
        if (WaitForSingleObject(io.hEvent, 200) == WAIT_OBJECT_0) ok = GetOverlappedResult(d.handle, &io, &written, FALSE) != 0;
        else CancelIo(d.handle);
    }
    CloseHandle(io.hEvent);
    if (!ok) ok = HidD_SetOutputReport(d.handle, buffer, static_cast<ULONG>(size)) != 0;
    return ok;
}
// One input report, waiting at most `ms`. Returns its length, 0 for none in time, -1 when the device failed.
int receive(Device& d, uint8_t* report, DWORD capacity, DWORD ms) {
    OVERLAPPED io{}; io.hEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    DWORD got = 0;
    int result = 0;
    if (ReadFile(d.handle, report, std::min(capacity, std::max<DWORD>(d.in, 22)), &got, &io)) result = static_cast<int>(got);
    else if (GetLastError() == ERROR_IO_PENDING) {
        if (WaitForSingleObject(io.hEvent, ms) == WAIT_OBJECT_0) result = GetOverlappedResult(d.handle, &io, &got, FALSE) ? static_cast<int>(got) : -1;
        else { CancelIo(d.handle); GetOverlappedResult(d.handle, &io, &got, TRUE); }
    } else result = -1;
    CloseHandle(io.hEvent);
    return result;
}
bool writeRegister(Device& d, uint32_t address, const uint8_t* data, uint8_t size) {
    uint8_t r[22] = {0x16, 0x04, static_cast<uint8_t>(address >> 16), static_cast<uint8_t>(address >> 8), static_cast<uint8_t>(address), size};
    std::memcpy(r + 6, data, size);
    const bool ok = send(d, r, sizeof(r));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    return ok;
}
bool requestReports(Device& d) { const uint8_t mode[3] = {0x12, 0x04, 0x33}; return send(d, mode, sizeof(mode)); }   // continuous, report 33
bool setUp(Device& d) {
    const uint8_t led[2] = {0x11, 0x10}, camera1[2] = {0x13, 0x04}, camera2[2] = {0x1A, 0x04};
    bool ok = send(d, led, sizeof(led));
    ok = send(d, camera1, sizeof(camera1)) && ok; std::this_thread::sleep_for(std::chrono::milliseconds(50));
    ok = send(d, camera2, sizeof(camera2)) && ok; std::this_thread::sleep_for(std::chrono::milliseconds(50));
    const uint8_t on = 0x08, extended = 0x03;
    const uint8_t block1[9] = {0x02, 0x00, 0x00, 0x71, 0x01, 0x00, 0xAA, 0x00, 0x64}, block2[2] = {0x63, 0x03};   // the Wii's own level 3
    ok = writeRegister(d, 0xB00030, &on, 1) && ok;
    ok = writeRegister(d, 0xB00000, block1, sizeof(block1)) && ok;
    ok = writeRegister(d, 0xB0001A, block2, sizeof(block2)) && ok;
    ok = writeRegister(d, 0xB00033, &extended, 1) && ok;
    ok = writeRegister(d, 0xB00030, &on, 1) && ok;
    return requestReports(d) && ok;
}

// The HID devices that are Wii Remotes (or a DolphinBar's four places for one) and have no reader yet, opened, in
// the order of their paths.
struct Candidate { std::string path; Device device; };
std::vector<Candidate> candidates() {
    std::vector<Candidate> found;
    GUID hid{};
    HidD_GetHidGuid(&hid);
    const HDEVINFO set = SetupDiGetClassDevsA(&hid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return found;
    SP_DEVICE_INTERFACE_DATA item{}; item.cbSize = sizeof(item);
    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(set, nullptr, &hid, i, &item); ++i) {
        DWORD need = 0;
        SetupDiGetDeviceInterfaceDetailA(set, &item, nullptr, 0, &need, nullptr);
        if (need == 0) continue;
        std::vector<uint8_t> buffer(need);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_A*>(buffer.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A);
        if (!SetupDiGetDeviceInterfaceDetailA(set, &item, detail, need, nullptr, nullptr)) continue;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            if (std::find(g_reading.begin(), g_reading.end(), std::string(detail->DevicePath)) != g_reading.end()) continue;
        }
        Device d;
        d.bluetooth = std::strstr(detail->DevicePath, "00001124") != nullptr;   // the HID-over-Bluetooth service's id is in the path
        d.handle = CreateFileA(detail->DevicePath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        if (d.handle == INVALID_HANDLE_VALUE) continue;
        HIDD_ATTRIBUTES attributes{}; attributes.Size = sizeof(attributes);
        if (!HidD_GetAttributes(d.handle, &attributes) || attributes.VendorID != 0x057E || (attributes.ProductID != 0x0306 && attributes.ProductID != 0x0330)) { close(d); continue; }
        PHIDP_PREPARSED_DATA parsed = nullptr;
        if (HidD_GetPreparsedData(d.handle, &parsed)) {
            HIDP_CAPS caps{};
            if (HidP_GetCaps(parsed, &caps) == HIDP_STATUS_SUCCESS) { if (caps.InputReportByteLength) d.in = caps.InputReportByteLength; if (caps.OutputReportByteLength) d.out = caps.OutputReportByteLength; }
            HidD_FreePreparsedData(parsed);
        }
        found.push_back(Candidate{detail->DevicePath, d});
    }
    SetupDiDestroyDeviceInfoList(set);
    std::sort(found.begin(), found.end(), [](const Candidate& a, const Candidate& b) { return a.path < b.path; });
    return found;
}
// Whether a remote is behind a candidate: it answers a status request.
bool answers(Device& d) {
    const uint8_t status[2] = {0x15, 0x00};
    if (!send(d, status, sizeof(status))) return false;
    uint8_t report[64];
    const auto until = Clock::now() + std::chrono::milliseconds(300);
    while (Clock::now() < until) {
        const int n = receive(d, report, sizeof(report), 100);
        if (n < 0) return false;
        if (n > 0 && report[0] == 0x20) return true;
    }
    return false;
}

struct Dot { double x, y; int size; };
// What one remote's pointer remembers between reports (each remote its own).
struct Aiming {
    double halfX = 60.0, halfY = 0.0;                            // from the left dot to the middle, as last seen
    Dot left{412, 384, 0}, right{612, 384, 0};
    double apart = 0.0;                                          // between the bar's ends, as last seen
};
// Where the remote points, from the dots its camera sees. See the top of the file.
bool pointer(Aiming& aiming, const Dot* dots, int count, double& u, double& v) {
    double& halfX = aiming.halfX; double& halfY = aiming.halfY;
    Dot& left = aiming.left; Dot& right = aiming.right;
    double& apart = aiming.apart;
    const auto gap = [](const Dot& p, const Dot& q) { return std::hypot(p.x - q.x, p.y - q.y); };
    // the best dot of a group: the largest, and between equals the nearest to `was`
    const auto best = [&](const Dot* group, int n, const Dot& was) {
        int pick = 0;
        for (int i = 1; i < n; ++i)
            if (group[i].size > group[pick].size || (group[i].size == group[pick].size && gap(group[i], was) < gap(group[pick], was))) pick = i;
        return group[pick];
    };
    double mx, my;
    int far0 = 0, far1 = 0; double farthest = -1.0;
    for (int i = 0; i < count; ++i) for (int j = i + 1; j < count; ++j) if (gap(dots[i], dots[j]) > farthest) { farthest = gap(dots[i], dots[j]); far0 = i; far1 = j; }
    const bool oneEnd = count == 1 || (count >= 2 && apart > 0.0 && farthest < apart * 0.45);
    if (count >= 2 && !oneEnd) {
        Dot ends[2][4]; int n[2] = {0, 0};
        for (int i = 0; i < count; ++i) { const int e = gap(dots[i], dots[far0]) <= gap(dots[i], dots[far1]) ? 0 : 1; ends[e][n[e]++] = dots[i]; }
        const bool firstIsLeft = dots[far0].x <= dots[far1].x;
        const Dot a = best(ends[firstIsLeft ? 0 : 1], n[firstIsLeft ? 0 : 1], left), b = best(ends[firstIsLeft ? 1 : 0], n[firstIsLeft ? 1 : 0], right);
        left = a; right = b;
        halfX = (b.x - a.x) * 0.5; halfY = (b.y - a.y) * 0.5;
        apart = gap(a, b);
        mx = a.x + halfX; my = a.y + halfY;
    } else if (count >= 1) {                                     // one end in view: which is it, the nearer to where they were
        const Dot nearLeft = best(dots, count, left), nearRight = best(dots, count, right);
        const bool isLeft = gap(nearLeft, left) <= gap(nearRight, right);
        const Dot d = isLeft ? nearLeft : nearRight;
        if (isLeft) { left = d; mx = d.x + halfX; my = d.y + halfY; right = Dot{d.x + 2 * halfX, d.y + 2 * halfY, 0}; }
        else { right = d; mx = d.x - halfX; my = d.y - halfY; left = Dot{d.x - 2 * halfX, d.y - 2 * halfY, 0}; }
    } else return false;
    const double roll = std::atan2(halfY, halfX);                // the bar's line in the camera's picture
    const double cx = mx - 512.0, cy = my - 384.0;
    const double rx = cx * std::cos(-roll) - cy * std::sin(-roll), ry = cx * std::sin(-roll) + cy * std::cos(-roll);
    u = -rx / 1024.0; v = ry / 768.0;                            // the raw pointer (p, q)
    return true;
}
// The raw pointer to a place in the picture: that remote's calibration if it has one, else the standard reach.
// which: 0 remote 1, 1 remote 2, -1 a remote with no number yet.
void place(int which, double p, double q, double& u, double& v) {
    static const struct Flip { bool x = false, y = false; Flip() { if (const char* e = std::getenv("TC3_WIIMOTE_FLIP")) { x = std::strchr(e, 'x') != nullptr; y = std::strchr(e, 'y') != nullptr; } } } flip;
    constexpr double kReach = 2.0;
    Tc3Settings& settings = tc3Settings();
    const std::atomic<int>& on = which == 1 ? settings.wiiCalOn2 : settings.wiiCalOn;
    const std::atomic<int>* cal = which == 1 ? settings.wiiCal2 : settings.wiiCal;
    if (which >= 0 && on.load(std::memory_order_relaxed) == 1) {
        double c[6];
        for (int i = 0; i < 6; ++i) c[i] = cal[i].load(std::memory_order_relaxed) / 1e6;
        u = c[0] + c[1] * p + c[2] * q; v = c[3] + c[4] * p + c[5] * q;
    } else {
        u = 0.5 + (flip.x ? -1.0 : 1.0) * kReach * p; v = 0.5 + (flip.y ? -1.0 : 1.0) * kReach * q;
    }
}

// One search for remotes over Bluetooth (about 4 s for each of at most two passes). Returns how many were handed
// to Windows to connect, or -1 when the PC has no Bluetooth radio.
int pair() {
    static const GUID kHidService = {0x00001124, 0x0000, 0x1000, {0x80, 0x00, 0x00, 0x80, 0x5F, 0x9B, 0x34, 0xFB}};
    int radios = 0, handed = 0;
    for (int pass = 0; pass < 2 && handed == 0; ++pass) {
        bool forgot = false;
        BLUETOOTH_FIND_RADIO_PARAMS radioParams{}; radioParams.dwSize = sizeof(radioParams);
        HANDLE radio = nullptr;
        const HBLUETOOTH_RADIO_FIND radioFind = BluetoothFindFirstRadio(&radioParams, &radio);
        if (!radioFind) return -1;
        do {
            ++radios;
            BLUETOOTH_DEVICE_SEARCH_PARAMS search{}; search.dwSize = sizeof(search);
            search.fReturnAuthenticated = TRUE; search.fReturnRemembered = TRUE; search.fReturnConnected = TRUE; search.fReturnUnknown = TRUE;
            search.fIssueInquiry = TRUE; search.cTimeoutMultiplier = 3;       // 3 x 1.28 s
            search.hRadio = radio;
            BLUETOOTH_DEVICE_INFO device{}; device.dwSize = sizeof(device);
            if (const HBLUETOOTH_DEVICE_FIND deviceFind = BluetoothFindFirstDevice(&search, &device)) {
                do {
                    if (std::wcsncmp(device.szName, L"Nintendo RVL-CNT-01", 19) != 0) continue;
                    std::fprintf(stderr, "[wiimote] Bluetooth: %ls (connected %d, remembered %d)\n", device.szName, device.fConnected ? 1 : 0, device.fRemembered ? 1 : 0);
                    if (device.fConnected) continue;
                    if (device.fRemembered) {                    // an old pairing: forget it, and join it on the next pass
                        const DWORD r = BluetoothRemoveDevice(&device.Address);
                        std::fprintf(stderr, "[wiimote] Bluetooth: forgot the old pairing (%lu)\n", r);
                        forgot = true;
                        continue;
                    }
                    const DWORD r = BluetoothSetServiceState(radio, &device, &kHidService, BLUETOOTH_SERVICE_ENABLE);
                    std::fprintf(stderr, "[wiimote] Bluetooth: HID service on (%lu)\n", r);
                    if (r == ERROR_SUCCESS) ++handed;
                } while (BluetoothFindNextDevice(deviceFind, &device));
                BluetoothFindDeviceClose(deviceFind);
            }
            CloseHandle(radio);
        } while (BluetoothFindNextRadio(radioFind, &radio));
        BluetoothFindRadioClose(radioFind);
        std::fflush(stderr);
        if (!forgot) break;
    }
    return radios ? handed : -1;
}

// One remote, on a thread of its own, from its set-up until it is gone. See the top of the file.
void reader(std::string path, Device remote) {
    static const bool log = [] { const char* e = std::getenv("TC3_WIIMOTE_LOG"); return e && e[0] == '1'; }();
    const bool ok = setUp(remote);
    int number = -1;                                             // remote 1 or 2 (0 or 1), once it sends a report 33
    Aiming aiming;
    auto heard = Clock::now(), logged = Clock::time_point{};
    double su = 0.5, sv = 0.5;
    bool pointed = false;
    auto pointedAt = Clock::time_point{};
    for (;;) {
        uint8_t r[64] = {};
        const int n = receive(remote, r, sizeof(r), 100);
        const auto now = Clock::now();
        if (n < 0 || now - heard > std::chrono::milliseconds(1500)) break;
        if (n == 0) continue;
        heard = now;
        if (r[0] == 0x20) { requestReports(remote); continue; }  // a status report stops the others
        if (r[0] != 0x33 || n < 18) continue;
        if (number < 0) {                                        // a remote: the lowest number free, and its LED
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                for (int i = 0; i < kTc3Remotes && number < 0; ++i) if (!g_slots[i].have) { number = i; g_slots[i].have = true; g_slots[i].via = remote.bluetooth ? 2 : 1; g_slots[i].state = Tc3Wiimote{}; }
            }
            if (number < 0) continue;                            // two remotes already: this one waits
            const uint8_t led[2] = {0x11, static_cast<uint8_t>(0x10 << number)};
            send(remote, led, sizeof(led));
            std::fprintf(stderr, "[wiimote] Wii Remote %d connected (%s)%s\n", number + 1, remote.bluetooth ? "Bluetooth" : "USB, a DolphinBar", ok ? ", camera on" : " (some set-up commands were refused)"); std::fflush(stderr);
        }
        Tc3Wiimote state;
        state.buttons = static_cast<uint16_t>((r[1] & 0x1F) | ((r[2] & 0x9F) << 8));
        Dot dots[4]; int count = 0;
        for (int i = 0; i < 4; ++i) {
            const uint8_t* b = r + 6 + 3 * i;
            if (b[0] == 0xFF && b[1] == 0xFF) continue;
            dots[count++] = Dot{static_cast<double>(b[0] | ((b[2] >> 4) & 3) << 8), static_cast<double>(b[1] | ((b[2] >> 6) & 3) << 8), b[2] & 15};
        }
        double u = 0.5, v = 0.5;
        if (pointer(aiming, dots, count, u, v)) {
            if (!pointed) { su = u; sv = v; }                    // eased a little: the camera's dots jitter by a pixel or two
            else { su += (u - su) * 0.5; sv += (v - sv) * 0.5; }
            pointed = true; pointedAt = now;
        } else if (now - pointedAt > std::chrono::milliseconds(120)) pointed = false;   // a dropped report or two is not "off the screen"
        state.pointing = pointed; state.p = su; state.q = sv;    // su, sv: the raw pointer, eased
        place(number, su, sv, state.u, state.v);
        { std::lock_guard<std::mutex> lock(g_mutex); g_slots[number].state = state; }
        if (log && now - logged >= std::chrono::milliseconds(200)) {
            logged = now;
            std::fprintf(stderr, "[wiimote] %d: buttons %04x dots %d", number + 1, state.buttons, count);
            for (int i = 0; i < count; ++i) std::fprintf(stderr, " (%.0f,%.0f,%d)", dots[i].x, dots[i].y, dots[i].size);
            std::fprintf(stderr, " pointer %s %.3f %.3f raw %.4f %.4f\n", pointed ? "on" : "off", state.u, state.v, su, sv);
        }
    }
    if (number >= 0) { std::fprintf(stderr, "[wiimote] Wii Remote %d gone\n", number + 1); std::fflush(stderr); }
    close(remote);
    std::lock_guard<std::mutex> lock(g_mutex);
    if (number >= 0) g_slots[number] = Slot{};
    g_reading.erase(std::remove(g_reading.begin(), g_reading.end(), path), g_reading.end());
}

// TC3_WIIMOTE_TEST=1: two made-up remotes, no devices. Remote 1 is there from 2 s to 22 s, points a little left of
// the middle and sways; remote 2 is there from 4 s, its raw pointer at the camera's centre (0, 0), presses + from
// 10.0 to 10.4 s (a join) and B in odd seconds from 12 s.
void testRemotes() {
    std::fprintf(stderr, "[wiimote] test: two made-up remotes\n"); std::fflush(stderr);
    const auto first = Clock::now();
    bool said[2] = {false, false};
    for (;;) {
        const double t = std::chrono::duration<double>(Clock::now() - first).count();
        const bool there[2] = {t >= 2.0 && t < 22.0, t >= 4.0};
        for (int i = 0; i < 2; ++i) {
            if (there[i] != said[i]) { said[i] = there[i]; std::fprintf(stderr, "[wiimote] Wii Remote %d %s (made up)\n", i + 1, there[i] ? "connected" : "gone"); std::fflush(stderr); }
            Tc3Wiimote state;
            state.pointing = true;
            state.p = i == 0 ? -0.05 + 0.02 * std::sin(t * 3.0) : 0.0; state.q = 0.0;
            if (i == 1) state.buttons = static_cast<uint16_t>(((t >= 10.0 && t < 10.4) ? kWiiPlus : 0) | ((t >= 12.0 && (static_cast<int>(t) & 1)) ? kWiiB : 0));
            place(i, state.p, state.q, state.u, state.v);
            std::lock_guard<std::mutex> lock(g_mutex);
            g_slots[i].have = there[i]; g_slots[i].via = 1; g_slots[i].state = there[i] ? state : Tc3Wiimote{};
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(8));
    }
}

// Looks for remotes every 2 s (every half second while Windows connects one), and runs the Bluetooth search when
// the menu asks for it.
void finder() {
    auto looked = Clock::time_point{}, noticeUntil = Clock::time_point{};
    for (;;) {
        if (g_pairAsked.exchange(false)) {                       // the menu's CONNECT WII REMOTE
            g_pairing = 2;
            const int handed = pair();
            g_pairing = handed < 0 ? 4 : handed == 0 ? 3 : 5;
            noticeUntil = Clock::now() + std::chrono::seconds(handed > 0 ? 15 : 6);
            looked = Clock::time_point{};
        }
        const auto now = Clock::now();
        if (g_pairing.load() >= 3 && now > noticeUntil) g_pairing = 0;
        if (now - looked < (g_pairing.load() == 5 ? std::chrono::milliseconds(500) : std::chrono::milliseconds(2000))) { std::this_thread::sleep_for(std::chrono::milliseconds(100)); continue; }
        looked = now;
        for (Candidate& c : candidates()) {
            if (!answers(c.device)) { close(c.device); continue; }
            { std::lock_guard<std::mutex> lock(g_mutex); g_reading.push_back(c.path); }
            if (g_pairing.load() == 5) g_pairing = 0;            // the one being connected is here
            std::thread(reader, c.path, c.device).detach();
        }
    }
}
void start() {
    if (const char* v = std::getenv("TC3_WIIMOTE"); v && v[0] == '0') return;
    if (const char* v = std::getenv("TC3_WIIMOTE_TEST"); v && v[0] == '1') { std::thread(testRemotes).detach(); return; }
    std::thread(finder).detach();
}
}

void tc3WiimotePair() { std::call_once(g_started, start); g_pairAsked = true; }
int tc3WiimoteCount() {
    std::call_once(g_started, start);
    std::lock_guard<std::mutex> lock(g_mutex);
    int n = 0;
    for (const Slot& slot : g_slots) n += slot.have ? 1 : 0;
    return n;
}
int tc3WiimoteStatus() {
    const int pairing = g_pairing.load(std::memory_order_relaxed);
    if (pairing == 2 || pairing == 5) return pairing;
    return tc3WiimoteCount() > 0 ? 1 : pairing;
}
int tc3WiimoteVia() {
    std::lock_guard<std::mutex> lock(g_mutex);
    for (const Slot& slot : g_slots) if (slot.have) return slot.via;
    return 0;
}

bool tc3WiimoteRead(Tc3Wiimote& remote, int which) {
    std::call_once(g_started, start);
    if (which < 0 || which >= kTc3Remotes) return false;
    std::lock_guard<std::mutex> lock(g_mutex);
    remote = g_slots[which].state;
    return g_slots[which].have;
}
