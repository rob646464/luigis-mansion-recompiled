#pragma once
#include "setup/disc.h"

#include <atomic>
#include <filesystem>
#include <functional>
#include <string>

namespace setup {

// Applies the installed fan translation patch (recomp/translation.h) to the USA disc image and
// writes the files it changes plus the manifest into `out` (replacing it). `us` then reads the
// translated files (Disc::overrideFile), for the Hidden Mansion overlays. False with a message.
bool buildTranslation(Disc& us, const std::filesystem::path& out, const std::atomic<bool>& cancel,
                      const std::function<void(float)>& progress, std::string& error);

}  // namespace setup
