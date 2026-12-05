// What the launcher needs from Windows, kept out of main.cpp (windows.h and raylib.h cannot share a file): starting
// a program with its output read line by line or sent to files, a file chooser, opening a folder. Paths and text
// are UTF-8.
#pragma once
#include <string>
#include <utility>
#include <vector>

struct Run;
struct RunOptions {
    std::string exe, args, cwd;                                 // args: the command line after the exe, already quoted
    std::vector<std::pair<std::string, std::string>> env;       // added to (or replacing) the launcher's own environment
    bool capture = false;                                       // its output comes back through runLine
    std::string outFile, errFile;                               // or goes to these files (when not captured)
    bool endWithLauncher = false;                               // the program and its children end when the launcher does
};
Run* runStart(const RunOptions& options, std::string& error);  // nullptr and `error` when it could not start
bool runLine(Run* run, std::string& line);                      // the next captured line, if one is waiting
bool runEnded(Run* run, int& exitCode);                         // true once it has ended and every line has been read
void runStop(Run* run);                                         // ends it now, its children too (endWithLauncher runs)
void runFree(Run* run);

bool chooseDiscImage(std::string& path);                        // the Windows file chooser; false if cancelled
bool chooseSaveFile(std::string& path);                         // the same for a save (.max, .psu)
bool chooseFolder(std::string& path);                          // the Windows folder chooser; false if cancelled
void openFolder(const std::string& path);
// Writes <name>.lnk on the player's desktop (one of that name is replaced); false and `why` when it could not.
bool desktopShortcut(const std::string& name, const std::string& exe, const std::string& arguments, const std::string& startDir,
                     const std::string& icon, std::string& why);
// VR software that answers OpenXR is set up on this PC (the registry names an active runtime).
bool openxrRuntimeInstalled();
void screenSize(int& width, int& height);                       // the main screen, in pixels
// Hands the window to Windows to move, as if its title bar were held: returns when the mouse button is let go.
void moveWindowWithMouse(void* window);
