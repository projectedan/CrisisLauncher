// CHECK FOR UPDATES (the user, 2026-12-05): the newest release on GitHub, and installing it. Kept out of main.cpp
// (windows.h and raylib.h cannot share a file). Everything slow runs on a thread of its own; the launcher's loop
// asks updateStatus() each pass. Paths and text are UTF-8.
//
// The check asks GitHub's API for the repository's latest release (drafts and pre-releases are never "latest") and
// compares its tag (v1.3.0) with the launcher's own version. Nothing is fetched until the player presses the button.
// The download is the release's file for this system (the Windows zip, or the Linux archive when the Linux start
// file runs the launcher), checked against the SHA-256 GitHub publishes for it; without a published checksum, or
// with one that does not match, nothing is installed.
//   Windows: the zip is unpacked (the launcher's own Python) and its files copied over the launcher's folder. Files in
//   use (the launcher's exe, SDL3.dll) are moved aside first (name.old-update, removed at the next start); the new
//   launcher is then started and this one closes.
//   Linux: unpacking there from inside Proton would lose Linux's "may be run" marks, so the launcher only leaves
//   update\pending.txt beside the download and closes; the start file unpacks it with tar and starts it again.
// Kept either way: everything the release does not carry (installed games, saves, settings, the Proton prefix), and
// the env lines a player added to a game's config\launch.txt (carried into the new one when the new one has no line
// for that name).
// LAUNCHER_UPDATE_URL (test): another address for the API's answer, such as a stand-in on this PC.
#pragma once
#include <cstdint>
#include <string>

enum class UpdateState { Idle, Checking, Newer, Latest, Failed, Downloading, Installing, Installed };
struct UpdateStatus {
    UpdateState state = UpdateState::Idle;
    std::string version;                // the newest release's version (1.3.0), once checked
    std::string error;                  // why it failed, for the panel
    uint64_t size = 0, got = 0;         // the download's size and how much has come
};
void updateCheck(const std::string& current);          // starts a check
void updateInstall(const std::string& root);           // after Newer: download, check, unpack, install
void updateCancel();                                   // stops a download; nothing is installed
void updateForget();                                   // back to Idle once the panel is closed
UpdateStatus updateStatus();
bool updateForLinux();                                 // the Linux archive's start file runs this launcher
// At start: removes what an earlier update left (files moved aside, an unpacked copy); not a download Linux waits on.
void updateCleanUp(const std::string& root);
// Windows, after Installed: starts the new launcher (this one then closes). False and `why` if it could not.
bool updateRestart(const std::string& root, std::string& why);
// Compares two versions (1.2.0 against 1.10.0 as numbers): <0, 0, >0. A leading v is allowed.
int updateCompare(const std::string& a, const std::string& b);
