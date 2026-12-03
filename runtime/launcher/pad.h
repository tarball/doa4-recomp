#pragma once

// The Keyboard tab's drawing of the controller (options.cpp): an Xbox 360 controller of the launcher's own, drawn in
// code (GDI+; no image, no logo), light or dark as the launcher's look is, in a high contrast theme the system's colors.
// Drawn as two stacked views: a top/shoulder view above (LT/LB left, RT/RB right) and a front view below (the left stick
// at the upper left, the D-pad's disc under it to the right, the right stick at the lower right, the face buttons in
// their diamond at the upper right — A green, B red, X blue, Y yellow — the Guide button between them in the top dip
// with player 1's quarter of its Ring of Light lit, and Back and Start pills either side of it). The Guide isn't an input
// a key presses (games don't see it); an input the game doesn't offer is drawn dimmed, and a click on it picks nothing.
#include "keyboard.h"

#include <windows.h>

namespace launcher::pad
{
    // How the drawing shows the controls: the one being given a key (filled in the main button's color), the one whose
    // row has the keyboard's focus (outlined), the one under the mouse (lighter).
    struct Look
    {
        UINT dpi = 96;
        keyboard::Control choosing = keyboard::kControls;
        keyboard::Control focus = keyboard::kControls;
        keyboard::Control hot = keyboard::kControls;
        COLORREF backdrop = 0; // the color behind it
    };

    // The drawing's size at `dpi`.
    SIZE Size(UINT dpi);
    // Draws it with its top left at `origin`.
    void Draw(HDC dc, POINT origin, const Look& look);
    // The input at `point` (relative to the drawing's top left), or kControls. A stick's well is its click in its inner
    // third and the direction of the quarter clicked around that; the D-pad's disc likewise its directions (nothing at its
    // very center); the buttons, bumpers and triggers are their shapes, a little larger.
    keyboard::Control At(POINT point, UINT dpi);
}
