#pragma once
// Accented letters for a fan translation written without them (docs/SETUP.md "Fan translations").
// The game's font has none, so they are drawn on the player's machine from the font's own
// letters, and a correction table (positions and checksums, no text) puts them into the messages.
#include <cstdint>
#include <string>
#include <vector>

namespace setup::accents {

// Whether there is a table for the patch with this SHA-1 (hex).
bool known(const std::string& patchSha1);

// Draws the letters over unused glyphs of the font in the main.dol and corrects its own texts.
// False, nothing changed, when the font is not the expected one: leave the messages alone then.
bool applyToDol(std::vector<std::uint8_t>& dol);

// Corrects the messages of an event archive ("/Event/event01.szp"); returns how many were
// corrected. A message whose checksum differs from the table's is left as it is.
int applyToEvent(const std::string& path, std::vector<std::uint8_t>& file);

}  // namespace setup::accents
