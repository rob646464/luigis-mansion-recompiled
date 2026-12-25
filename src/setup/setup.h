#pragma once
// First-run setup of LuigisMansionRecomp.exe (docs/SETUP.md): asks for the user's disc
// images, builds the game module(s) and the PAL Hidden Mansion overlay into
// %APPDATA%\Luigi's Mansion Recompiled, and says what to launch.
#include "port/install.h"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace setup {

struct LaunchInfo {
    port::GameVersion version = port::GameVersion::USA;
    std::string disc;              // UTF-8 path of the disc image to run
    std::filesystem::path module;  // game module DLL for that disc
};

// A disc image given without saying which release it is: --game, --game2, --game3.
struct DiscArg {
    std::string id;    // the option's name without the dashes (RecompLauncher's name for that file)
    std::string path;  // UTF-8
};

struct Options {
    bool forceUi = false;   // --setup: show the setup screen even if everything is ready
    bool autoStart = false; // --setup-auto: start installing without waiting for a click (testing)
    std::string usDisc, palDisc, jpnDisc;  // --us-disc / --pal-disc / --jpn-disc: prefill the disc pickers
    std::vector<DiscArg> discs;             // --game / --game2 / --game3: put into the slots by sortDiscs
    std::optional<port::GameVersion> game;  // release of the first of them: the one to play at first
    std::string mod;  // --mod: add this mod (.zip, .xdelta) and switch it on (port/mods.h)
};

// Reads which release each of options.discs is and fills usDisc / palDisc / jpnDisc and game.
// False when one cannot be used: badId is its id, error the reason.
bool sortDiscs(Options& options, std::string& badId, std::string& error);

// --prepare (docs/SETUP.md "RecompLauncher"): everything the setup screen builds from the discs,
// without a window; prints "progress <0-1> <text>" lines. Returns the exit code.
int prepare(Options& options);

// Requires an initialised Aurora window (the UI is Dear ImGui). Returns false if the user
// quit. Fills port::install() (discs, readiness flags) for the F1 menu.
bool run(const Options& options, LaunchInfo& launch);

}  // namespace setup
