#pragma once
// Mods in the running game (docs/MODS.md): the F1 > Mods tab and its part of the setup screen, and
// the changed files and main.dol data setup built from them (setup/mods_build.cpp). The list of
// mods itself is port/mods.h.
#include "port/install.h"
#include "recomp/ctx.h"

#include <filesystem>
#include <string>

namespace recomp::mods {

// <dataDir>/mods_cache, all built by setup from the mods that are on:
//   overlay/overlay.key    line 1 what it was built from, line 2 SHA-1 of manifest.txt
//   overlay/manifest.txt   "file <n> <size> <sha1> <disc path>" -> overlay/files/<n>.bin;
//                          "data <address> <hex bytes>" = changed bytes of the main.dol;
//                          "text" message texts may differ; "code" the game module is module/
//   overlay/main.dol       with "code": the main.dol module/ is compiled from
//   hidden_mansion/        the Hidden Mansion overlays from the modded disc (if a mod changes their files)
//   changes/               what each mod changes (port::mods::touched)
std::filesystem::path overlayDir();

// Reads the overlay into memory, checking every file against the manifest's hashes; false when
// there is none for `key` or anything does not match (setup then rebuilds it).
bool load(const std::string& key);
void unload();
bool codeChanged();  // the loaded overlay needs the module built from its main.dol
bool textChanged();  // ... has message texts that are not the game's own (text_fit.cpp)

void setupSection(port::GameVersion base);  // setup screen, for the version chosen there
void menuTab();                             // F1 > Mods
// A mod was switched off at this start: says so over the game for a while.
void noteFailure(const std::string& name);
void drawNotice();

// Game start, after the main.dol is in guest memory: the mods' changes to it.
void applyMemory();

// Disc files (hle_dvd.cpp), asked last: every other overlay wins for a file both have.
s32 overlayEntry(const char* guestPath);  // -1: not changed
bool isOverlayEntry(s32 entry);
u32 overlayLength(s32 entry);
s32 overlayRead(s32 entry, void* dst, s32 length, s32 offset);

}  // namespace recomp::mods
