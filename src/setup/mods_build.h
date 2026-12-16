#pragma once
#include "port/mods.h"
#include "setup/disc.h"

#include <atomic>
#include <filesystem>
#include <functional>
#include <set>
#include <string>
#include <vector>

namespace setup {

// What applying the mods gave (docs/MODS.md).
struct ModsResult {
    struct Failure {
        std::string id, message;
    };
    std::vector<Failure> failures;     // mods that could not be applied: nothing of them was used
    std::set<std::string> changed;     // disc files the game gets from mods (lower case, "/map/map2.szp")
    std::vector<std::string> codeMods; // ids of mods whose changes to the game's code were accepted
    std::vector<std::uint8_t> dol;     // the main.dol with those changes (empty without code changes)
};

// Applies `mods` (first = highest priority) to the files of `base` and writes what differs from
// the disc into `out` (replacing it): files/<n>.bin and manifest.txt (recomp/mods.h). `base` then
// reads the changed files (Disc::overrideFile), for the Hidden Mansion overlays. False with a
// message when nothing could be built at all.
bool buildMods(Disc& base, const std::vector<port::mods::Mod>& mods, const std::filesystem::path& out,
               const std::atomic<bool>& cancel, const std::function<void(float)>& progress, ModsResult& result,
               std::string& error);

}  // namespace setup
