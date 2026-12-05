// Wii Remotes as the aim layer sees them (tc3_wiimote.cpp reads them, tc3_guncon.cpp uses them). Up to two: remote 1
// and remote 2, the first and second LED lit on each (GitHub issue 12, 2026-12-05).
#pragma once
#include <cstdint>

// Buttons: the remote's own two bytes (first byte low).
enum : uint16_t {
    kWiiLeft = 0x0001, kWiiRight = 0x0002, kWiiDown = 0x0004, kWiiUp = 0x0008, kWiiPlus = 0x0010,
    kWiiTwo = 0x0100, kWiiOne = 0x0200, kWiiB = 0x0400, kWiiA = 0x0800, kWiiMinus = 0x1000, kWiiHome = 0x8000,
};
constexpr int kTc3Remotes = 2;
struct Tc3Wiimote {
    uint16_t buttons = 0;
    bool pointing = false;                      // its camera sees the sensor bar, and u and v mean something
    double u = 0.5, v = 0.5;                    // where it points in the picture, 0..1 each way; may be outside
    double p = 0, q = 0;                        // the raw pointer u and v are made from (for the calibration)
};
// Remote `which` (0 remote 1, 1 remote 2) as it is now. False when that one is not connected. Never waits on the
// device: each is read on a thread of its own and this hands back the latest reading.
bool tc3WiimoteRead(Tc3Wiimote& remote, int which = 0);
// How many remotes are connected now (0..2).
int tc3WiimoteCount();
// Connecting a remote over the PC's own Bluetooth (the Quick Menu's CONNECT WII REMOTE): asks for one search,
// which runs on the remotes' finder thread while the player presses 1 + 2 on the remote.
void tc3WiimotePair();
// For the menu: 0 no remote, 1 connected (one or two), 2 searching, 3 searched and none found, 4 the PC has no
// Bluetooth, 5 found and being connected.
int tc3WiimoteStatus();
// How the first connected remote reaches the PC: 0 none, 1 USB (a DolphinBar in mode 4), 2 Bluetooth.
int tc3WiimoteVia();
