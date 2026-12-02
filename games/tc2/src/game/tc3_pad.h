// A game controller as the aim layer sees it (tc3_pad.cpp reads it, tc3_guncon.cpp uses it).
#pragma once
#include <cstdint>

// Buttons: XInput's own bits, with the two triggers folded in as buttons (pulled past 30%). With SDL the face
// buttons are by position (kPadA is the bottom one, whatever is printed on it).
enum : uint16_t {
    kPadUp = 0x0001, kPadDown = 0x0002, kPadLeft = 0x0004, kPadRight = 0x0008, kPadStart = 0x0010, kPadBack = 0x0020,
    kPadL3 = 0x0040, kPadR3 = 0x0080, kPadLB = 0x0100, kPadRB = 0x0200, kPadLT = 0x0400, kPadRT = 0x0800,
    kPadA = 0x1000, kPadB = 0x2000, kPadX = 0x4000, kPadY = 0x8000,
};
struct Tc3Pad {
    float lx = 0, ly = 0, rx = 0, ry = 0;       // sticks, -1..1, right and up positive
    uint16_t buttons = 0;
    bool gyro = false;                          // it has a gyroscope, and yaw and pitch below mean something
    double yaw = 0, pitch = 0;                  // radians turned since it was connected: left and nose-up positive
};
// The first connected controller's state now. False when there is none. Never waits on a device: the controller
// is read on a thread of its own and this hands back the latest reading.
bool tc3PadRead(Tc3Pad& pad);
// True when the controller is a script (TC3_PAD_TEST), for runs with no window in front.
bool tc3PadScripted();
// Diagnostic (TC3_AIM_TRACE=1): writes every controller-reader pass of the last `seconds` (gap, gyro rates, repeated
// or not) to `file`. Called by the aim trace's F7, on a thread of its own.
void tc3PadWriteGyroHistory(const char* file, double seconds);
