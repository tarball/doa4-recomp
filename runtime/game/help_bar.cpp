// The help bar under the front end's screens (DOA4-specific addresses). Its UI object (UI id 20) queues the draw of its
// buttons line, sub_823B3598, each frame: the object's frame (sub_823B2EF0) queues it into the 2D buffer's layer 0, and
// the flush (sub_823B9CC8) runs it at the end of the UI frame, after the screen's draw. It draws the line (u16[128] in
// UTF-16BE at 0x831A5C98) right-aligned at x 1200 (the layout's), its bottom at y 680, at 0.95 of font 0's size (0.9 in
// Japanese) times the bar's squeeze, in two passes, dark and then white a pixel right and down (the button icons in the
// first). The runtime's additions to the line draw through it, each for one draw: Quit to Desktop on the title screen,
// which queues the draw itself with a stand-in for the bar's object (quit_to_desktop.cpp), and DOAX2's swimsuits' hint
// in character select (swimsuits.cpp).
#include "game/help_bar.h"

extern "C" PPC_FUNC(__imp__sub_823B3598);

// The bar's draw (r3: the bar's UI object, or the title's stand-in for it).
PPC_FUNC(sub_823B3598)
{
    if (game::DrawQuitToDesktop(ctx, base))
        return;
#if GAME_SWIMSUITS
    if (game::DrawSwimsuitsBarHint(ctx, base))
        return;
#endif
    __imp__sub_823B3598(ctx, base);
}
