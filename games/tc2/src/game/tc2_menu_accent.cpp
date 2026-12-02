// Time Crisis II's Quick Menu accent colour (tc3_quick_menu.cpp): the spine, the chosen tab and segments, the line
// numbers. Mustard, the menu's first colour (user, 2026-11-20: it suits this game). Time Crisis 3's file of the same
// purpose gives its aqua.
#include <cstdint>

uint32_t tc3MenuAccentRgb() { return 0xF2B705u; } // mustard

// The Display page's SHOT HAZE row (tc3_quick_menu.cpp) is Crisis Zone's: this game has no such haze.
bool tc3MenuShotHaze() { return false; }

// The GUNS page's wording (tc3_quick_menu.cpp): GUN 1 and GUN 2, as in Crisis Zone, though this game has a real
// second player (the user, 2026-11-27: the same names in all three games).
bool tc3MenuTwoGuns() { return true; }
