#pragma once
// Mods (docs/MODS.md): what the player put into <data folder>/mods, the order and switches they
// chose, and which mods change the same thing. Setup builds the files the game gets from them
// (setup/mods_build.cpp); recomp/mods.cpp has the menu and serves those files.
//
// One mod is a folder, a .zip or a single .xdelta patch. Everything in it is untrusted data: it is
// only read (with limits), never run, and no path from a mod is ever used to write a file.
// Without a mods folder all of this costs one look whether it exists.
#include "port/install.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace port::mods {

constexpr unsigned versionBit(GameVersion v) { return 1u << int(v); }
constexpr unsigned kAnyVersion = (1u << kGameVersions) - 1;

struct File {
    std::string path;              // disc path without the leading '/', as the mod spells it
    unsigned games = kAnyVersion;  // versions it is for (a GLME01/ ... folder)
    std::uint64_t size = 0;
    std::string source;            // path inside the mod
};

struct Mod {
    std::string id;  // name of the folder or file in mods/
    enum class Kind { Folder, Zip, Patch } kind = Kind::Folder;
    std::filesystem::path where;
    std::string name, author, version, description, link;  // printable UTF-8
    unsigned games = kAnyVersion;  // versions it is for, as far as that is known
    std::vector<File> files;       // replacement files; path "main.dol" for the game program
    std::string patch;             // path inside the mod of its .xdelta ("": none)
    std::string patchSha1;
    bool accentsOffered = false;   // a patch setup/translation_accents.h has a table for
    bool texturePack = false;      // holds Dolphin textures: those go to the texture pack folder
    std::string fingerprint;       // changes with the content (names, sizes, times)

    std::string problem;  // why it cannot be used at all
    std::string error;    // why the last build switched it off
    bool on = false;
    bool accents = true;

    bool usable() const { return problem.empty() && (!files.empty() || !patch.empty()); }
    bool fits(GameVersion v) const { return games & versionBit(v); }
    bool active(GameVersion v) const { return on && usable() && fits(v); }
};

std::filesystem::path dir();       // <data folder>/mods
std::filesystem::path cacheDir();  // <data folder>/mods_cache: what setup built

// The mods, the first one having the highest priority. scan() reads the folder again and keeps
// the player's choices (<config folder>/mods.ini); save() writes them.
std::vector<Mod>& list();
void scan();
void save();

// A file of a mod; throws std::runtime_error with a message for the player.
std::vector<std::uint8_t> read(const Mod& mod, const std::string& source);

// Copies a .zip or .xdelta the player picked into the mods folder, first in the order and
// switched on; "" or a message.
std::string add(const std::string& utf8Path);

// Start-up recovery: whether any mod is switched on, and all of them off (order kept).
bool anyOn();
void allOff();

// What a mod changes in version `v`: disc paths (lower case, "archive/inner path" for files inside
// archives) and "dol <first>-<last address>". Setup stores the exact list when it builds a mod;
// before that the file names serve.
std::filesystem::path touchedFile(const Mod& mod, GameVersion v);
std::vector<std::string> touched(const Mod& mod, GameVersion v);

struct Conflict {
    std::string what;    // disc path, or a text for changes of the main.dol
    std::string winner;  // names of the mods
    std::vector<std::string> losers;
};
std::vector<Conflict> conflicts(const std::vector<Mod>& mods, GameVersion v);

std::string gamesText(unsigned games);  // "USA", "USA, European"
std::string lower(std::string s);       // ASCII

}  // namespace port::mods
