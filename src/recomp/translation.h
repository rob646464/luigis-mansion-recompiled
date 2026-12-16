#pragma once
// Fan translations of the USA game (docs/SETUP.md "Fan translations"). The player supplies the
// translation team's xdelta patch; setup applies it to their own USA disc image and keeps only
// the files it changes (setup/translation_build.cpp). This module holds the installed patch,
// its part of the setup screen and the F1 menu, and serves the translated files to the game.
// Nothing of a translation is shipped with the port.
#include "recomp/ctx.h"

#include <filesystem>
#include <string>

namespace recomp::translation {

// <dataDir>/translation/patch.xdelta, the installed patch (a copy of the player's file), and
// <dataDir>/translation/overlay, what setup built from it:
//   overlay.key        line 1 what it was built from (setup), line 2 SHA-1 of manifest.txt
//   manifest.txt       "file <n> <size> <sha1> <disc path>" -> files/<n>.bin;
//                      "data <address> <hex bytes>" = changed bytes of the main.dol's data
//   hidden_mansion/    the Hidden Mansion overlays built from the translated USA disc
std::filesystem::path patchFile();
std::filesystem::path overlayDir();

// Checks that a file is a patch this port can apply (format only) and installs it, switched on;
// "" or a message for the player. remove() forgets the patch.
std::string install(const std::string& utf8Path);
void remove();

// Reads the overlay into memory, checking every file against the manifest's hashes; false when
// there is none for `key` or anything does not match (setup then rebuilds it).
bool load(const std::string& key);
void unload();

// The "Fan translation (USA version)" controls. Setup screen: `blocked` says why it cannot be used
// there (nullptr: it can) and `error` what went wrong with the last build.
void setupSection(const char* blocked, const std::string& error);
void menuSection();  // F1 > Game

// Game start, after the main.dol is in guest memory: the translation's data changes.
void applyMemory();

// Disc files (hle_dvd.cpp), asked last: every other overlay wins for a file both have.
s32 overlayEntry(const char* guestPath);  // -1: not translated
bool isOverlayEntry(s32 entry);
u32 overlayLength(s32 entry);
s32 overlayRead(s32 entry, void* dst, s32 length, s32 offset);

}  // namespace recomp::translation
