// The controller, read as the games read it (their src\game\tc3_pad.cpp): SDL 3 when SDL3.dll is beside the exe
// (every kind of pad), XInput otherwise (Xbox-style pads). Not through raylib: measured 2026-11-30, raylib (GLFW)
// has no layout for a pad it does not know ("Wireless Gamepad", a Switch Pro controller) and reads its raw report,
// whose counter bytes then look like buttons pressed over and over: the launcher scrolled through the games by itself.
#pragma once
#include <string>

enum : unsigned {
    kPadUp = 1u << 0, kPadDown = 1u << 1, kPadLeft = 1u << 2, kPadRight = 1u << 3,
    kPadA = 1u << 4, kPadB = 1u << 5, kPadLB = 1u << 6, kPadRB = 1u << 7, kPadStart = 1u << 8
};
// The buttons held now on the first controller (the left stick pushed past half way counts as the d-pad); 0 with no
// controller. `name`, when given, gets what the controller is and how it is read ("" with none).
unsigned padHeld(std::string* name = nullptr);
