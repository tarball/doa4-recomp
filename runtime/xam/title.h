#pragma once

// The title and the local profile, which name the profile's folder in the data directory (<data>/content/<XUID>/<title
// ID>, xam/content.cpp): the runtime's XAM, and the launcher, which reads the achievements recorded there
// (xam/achievement_file.h).
#include <cstdint>

namespace xam
{
    inline constexpr uint32_t kTitleId = 0x544307D1; // Dead or Alive 4
    inline constexpr uint64_t kLocalXuid = 0xB13EBABEBABEBABEull; // offline profile XUID (as Xenia uses)
}
