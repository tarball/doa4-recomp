#pragma once

// The help bar under the front end's screens (help_bar.cpp): the game's draw of its buttons line, sub_823B3598, which
// the runtime's additions to that line go through, one draw at a time.
#include "guest_abi.h"

namespace game
{
    // Quit to Desktop on the title screen (quit_to_desktop.cpp): the bar's draw given the title's stand-in for the bar's
    // object (r3), with "Quit to Desktop" as its line, for this draw only. Returns false, having done nothing, for any
    // other r3.
    bool DrawQuitToDesktop(PPCContext& ctx, uint8_t* base);
    // With DOAX2's swimsuits (GAME_SWIMSUITS, swimsuits.cpp): the bar's draw (r3: the bar's UI object) with the
    // swimsuits' hint in front of its line, for this draw only, while character select shows a costume list of one of
    // the nine girls with her swimsuits menu closed. Returns false, having done nothing, everywhere else.
    bool DrawSwimsuitsBarHint(PPCContext& ctx, uint8_t* base);
}
