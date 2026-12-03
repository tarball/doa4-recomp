#pragma once

// The file of the achievements earned with the local profile, next to its saves, which the runtime writes as the game
// earns them (xam/achievements.h) and the launcher reads for its Achievements window:
//   <data>/content/<XUID>/<title ID>/achievements.txt
// a line an achievement earned: its ID, when (UTC, ISO 8601), its gamerscore and its name, the last two for whoever
// reads it. Lines starting with ';' are comments; removing an achievement's line lets it be earned again.
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>

namespace achievements
{
    // The file in a data directory.
    std::filesystem::path FileIn(const std::filesystem::path& dataDirectory);
    // The achievements the file says were earned, by ID: when each was, as written (UTC: "2026-11-10T14:03:12Z"). Empty
    // if there's no file.
    std::map<uint32_t, std::string> Read(const std::filesystem::path& file);
}
