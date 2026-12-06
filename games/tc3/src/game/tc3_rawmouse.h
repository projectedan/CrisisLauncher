// Each mouse, and each keyboard, as a device of its own (Windows raw input; tc3_rawmouse.cpp reads them, tc3_guncon.cpp
// uses them).
// For two light guns that both appear as mice (GitHub issue 7): the Windows pointer is one for all mice, raw input
// says which device each movement and click came from.
#pragma once
#include <cstdint>

struct Tc3RawMouse {
    uint64_t id = 0;                // Windows's handle for the device, as a number (0: events that name no device, such as injected ones)
    bool absolute = false;          // it reports positions (a light gun, a tablet), not movements
    bool desktop = false;           // those positions are of the whole desktop, not of the main screen
    double x = 0, y = 0;            // absolute: the last position, 0..1 across and down that area
    int64_t dx = 0, dy = 0;         // relative: movement added up since the device was first seen, in its own counts
    uint32_t buttons = 0;           // held now: bit 0 left, 1 right, 2 middle, 3 and 4 the side buttons
    uint64_t events = 0;            // reports received
    double lastSeconds = 0;         // when the last one came, in seconds since the reader started
    char name[160] = {};            // the device's path (it carries the USB vendor and product numbers)
    uint64_t container = 0;         // the physical device it is part of (Windows's container ID, folded), 0 if unknown or built in
    char product[48] = {};          // its own name, as it gives it to Windows (upper case, for the Quick Menu); a stand-in if none
    uint32_t key = 0;               // which physical device it is, from its path: the same at the next start in the same USB port
};
// Starts the reader (a thread of its own with a window that only receives messages); safe to call again.
void tc3RawMouseStart();
// The devices that have sent anything so far, in the order they were first seen. Returns how many were written.
int tc3RawMice(Tc3RawMouse* out, int max);
// Keys by the device they come from (GitHub issue 7: a light gun such as the GUN4IR is a mouse and a keyboard in one
// USB device, and its Start or pedal arrive as keys). vk is a Windows key code; container a Tc3RawMouse::container.
// tc3RawKeyFrom: held now on a keyboard that is part of that device. tc3RawKeyOnlyFrom: held there and on no other
// keyboard (nor by injected input), so it is that device's alone.
bool tc3RawKeyFrom(uint64_t container, int vk);
bool tc3RawKeyOnlyFrom(uint64_t container, int vk);
