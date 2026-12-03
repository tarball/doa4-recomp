#pragma once

// The launcher's window: one small window that shows what the launcher is doing (checking the release and the disc
// image) and lets the player choose the disc image and how to play (on this PC, or netplay: host or join, lockstep or
// rollback), then starts the game and closes. Its Options button opens the game's options' window, and its Achievements
// button the achievements' window.
#include "launcher/launcher.h"

#include <windows.h>

namespace launcher
{
    // Runs the window until it closes. `disc` is a disc image to use (from the command line), or empty. The exit code.
    int RunWindow(const Folder& folder, const std::wstring& disc, const Choices& choices);

    // The achievements (ListAchievements) in a window of their own over `owner`, which waits for it to close, as for a
    // dialog (achievements.cpp). `showHidden` is its check box's choice, as it was and as the player left it.
    void ShowAchievements(HWND owner, const Folder& folder, const spa::Data& spa, bool& showHidden);

    // The game's options (LoadGameOptions) in a window of their own over `owner`, likewise (options.cpp): skipping the
    // intro, where the game can (GAME_SKIP_INTRO), the graphics options, and Dead or Alive Xtreme 2's swimsuits with the
    // disc image they're made from (GAME_SWIMSUITS), checked as it's chosen with `disc`'s costume archives (the launcher's
    // window's disc image, as the game is served it; none without a path: CheckSwimsuitDiscs). Saved into settings.ini when
    // the player chooses Save.
    void ShowOptions(HWND owner, const Folder& folder, const Disc& disc);
}
