// Time Crisis: Crisis Zone's Quick Menu accent colour (tc3_quick_menu.cpp): the spine, the chosen tab and segments,
// the line numbers. Each game has its own (Time Crisis II mustard, Time Crisis 3 aqua, chosen by the user on
// 2026-11-20). Crisis Zone: light slate grey A9B4C2, the user's pick (2026-11-21) of three slates shown side
// by side (708090, 8D9AAB, A9B4C2).
#include <cstdint>

uint32_t tc3MenuAccentRgb() { return 0xA9B4C2u; } // light slate grey

// The Display page's SHOT HAZE row (tc3_quick_menu.cpp): this game has the haze on held automatic fire.
bool tc3MenuShotHaze() { return true; }

// The PLAYERS page's wording (tc3_quick_menu.cpp): this game has no second player, only a second gun for the one
// player (its double gun mode), so the page speaks of GUN 1 and GUN 2 (the user, 2026-11-27).
bool tc3MenuTwoGuns() { return true; }
