// Time Crisis 3's Quick Menu accent colour (tc3_quick_menu.cpp): the spine, the chosen tab and segments, the line
// numbers. Time Crisis II's file of the same purpose gives its mustard. (User, 2026-11-20: teal / aqua, to suit the
// Mediterranean setting; chosen from four rendered candidates, logs/pcsx2_shots/accent_choices.png: "B, aqua".)
#include <cstdint>

uint32_t tc3MenuAccentRgb() { return 0x1FC2C2u; } // aqua

// The Display page's SHOT HAZE row (tc3_quick_menu.cpp) is Crisis Zone's: this game has no such haze.
bool tc3MenuShotHaze() { return false; }

// The GUNS page's wording (tc3_quick_menu.cpp): GUN 1 and GUN 2, as in Crisis Zone, though this game has a real
// second player (the user, 2026-11-27: the same names in all three games).
bool tc3MenuTwoGuns() { return true; }
