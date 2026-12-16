#pragma once
// The game's archive formats as setup edits them: Yay0/Yaz0 and RARC. The data can come from a mod
// (docs/MODS.md): every offset and size is checked, errors are std::runtime_error.
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace setup::arc {

using Bytes = std::vector<std::uint8_t>;

Bytes decompress(const Bytes& d);      // Yay0/Yaz0 -> raw; other data returned as is
Bytes yay0Store(const Bytes& data);    // a valid Yay0 stream of literal bytes only

struct RarcEntry {
    std::size_t entryOffset;  // of the 20-byte file entry
    std::uint8_t flags;
    std::uint32_t dataRel, size;
};
std::map<std::string, RarcEntry> rarcFiles(const Bytes& arc);  // "dir/file" -> entry
Bytes member(const Bytes& arc, const RarcEntry& e);
// Copy with one file's contents replaced (appended to the data; the tables stay as they are).
Bytes rarcReplace(const Bytes& arc, const RarcEntry& target, const Bytes& data);
// Copy with the data section written again: `changes` in place of the old contents, nothing left
// over (the game keeps the whole archive in memory).
Bytes rarcRepack(const Bytes& arc, const std::map<std::string, Bytes>& changes);

}  // namespace setup::arc
