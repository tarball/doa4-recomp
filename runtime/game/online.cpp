// DOA Online (DOA4-specific addresses): Xbox Live's alone, which the runtime doesn't offer (xam/net.cpp reports no
// network, and the one local profile is never signed in to Live). Choosing it at mode select goes back to mode select at
// once, as on a console without a Live account once its player closes the sign-in guide, with nothing shown.
//
// For a player who isn't signed in to Live, the mode's online scene system starts at its sign-in scene
// (analysis/route1_xbox_live.md, 1.2; its vtable at 0x8229911C): its enter function (sub_824A6928) opens the guide's
// sign-in UI (XShowSigninUI(1, 2), which xam/ui.cpp answers as a player backing out), and its update (sub_824A69A8) waits
// for the guide to open and close: the XN_SYS_UI parameter that the notification pump (sub_82445300) keeps at 0x830C1CAC
// turning non-zero, which sets the scene's +40, then 0 again. Then it backs out without an online user (sub_824A6218,
// which takes the same scene and starts the scene system's transition back) or goes to the connect scene with one; and
// the scene is done, which lets the transition finish, only with +40 set (sub_824A6A00). DOA4 builds without those
// notifications (CMakeLists.txt's GAME_SYSTEM_UI_NOTIFICATIONS, 0, for the sync test: ANALYSIS.md, Phase 8, DOAX2's
// improvements), so the wait never ended: the game ran on under the DOA ONLINE heading with no menu, and no button did
// anything.
#include "guest_abi.h"

extern "C" PPC_FUNC(__imp__sub_824A69A8);

namespace
{
    constexpr uint32_t kSystemUi = 0x830C1CAC; // XN_SYS_UI's parameter as the notification pump keeps it: 1 while the guide is open
}

// The sign-in scene's update, each frame: r3 is the scene (+40: the guide has opened). The guide opened and closed at
// once (the runtime answers it at once, without the notifications), so the original goes on at its first frame: without
// an online user, as always here (the network manager's state, +16 of 0x82E6D978, is 0), it backs out, and the scene
// system leaves DOA Online for mode select (sub_824A6720).
PPC_FUNC(sub_824A69A8)
{
    const uint32_t opened = ctx.r3.u32 + 40;
    if (guest::LoadU32(kSystemUi) == 0 && *guest::ToHost(opened) == 0)
    {
        guest::BeforeHostWrite(opened, 1);
        *guest::ToHost(opened) = 1;
    }
    __imp__sub_824A69A8(ctx, base);
}
