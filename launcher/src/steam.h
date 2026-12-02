// "Add to Steam": a non-Steam shortcut written into Steam's own list (userdata\<account>\config\shortcuts.vdf), for
// every account on this PC. Steam reads that list when it starts, so a new shortcut shows after Steam is restarted.
#pragma once
#include <string>

struct SteamShortcut { std::string name, exe, startDir, arguments, icon; };
// Adds the shortcut to each account's list (one whose name is already there is left as it is). Returns how many
// lists it is now in, 0 with `message` saying why not. `running`: Steam is open now.
// LAUNCHER_STEAM_DIR=<folder> (test): that folder in place of Steam's own.
int steamAdd(const SteamShortcut& shortcut, std::string& message, bool& running);
