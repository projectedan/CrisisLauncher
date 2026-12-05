// A PlayStation 2 save file a player brings (IMPORT SAVE), read into the files it holds. Two formats:
//   .max  Action Replay MAX ("Ps2PowerSave"): the commonest for saves passed round
//   .psu  the memory card's own directory entries, one after another (uLaunchELF, PCSX2's tools)
// The ports keep a memory card as a host folder (<game>\saves\mc0\<save folder>\<files>), so importing is writing
// these files there. Only reads the file as data; nothing in it is run.
#pragma once
#include <string>
#include <vector>

struct SaveFile { std::string name; std::vector<unsigned char> data; };
struct Save {
    std::string folder;                 // the save's folder on the card, e.g. BASLUS-20645TC3 (it names the game)
    std::vector<SaveFile> files;
};
// False and `why` (upper case, for the launcher's panel) when the file is not a save this can read. Names that
// could leave the save's folder are refused.
bool saveRead(const std::string& path, Save& save, std::string& why);
// Whether a dropped file is to be treated as a save and not as a disc image (by its ending or its first bytes).
bool saveLooksLikeOne(const std::string& path);
