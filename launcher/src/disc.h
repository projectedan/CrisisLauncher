// Recognising a disc image: which PlayStation 2 game it is, read from the image itself (never from its file name).
#pragma once
#include <string>

// The game's boot file name from the image's SYSTEM.CNF, e.g. "SLUS_209.27"; "" when the file is not a PS2 disc
// image this can read. `path` may be an .iso, a raw CD .bin, or a .cue (then `path` becomes the .bin it names).
std::string discSerial(std::string& path);
