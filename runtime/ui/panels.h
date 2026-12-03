#pragma once

// Panels the runtime keeps over the game while they're up, under its notices (ui/notices.h): a picker (ui/picker.h) or
// anything else drawn as a notice's card is, a picture premultiplied with its place in a 1280x720 frame. Whoever shows one
// draws its card at the size the frame is shown at (PixelHeight), so that its text stays sharp, and renews it each frame
// while it's up: a panel not renewed for a few frames presented goes by itself, so that one left up by a screen that
// ended doesn't stay. The renderer draws them as it presents each frame (gpu/d3d12/overlay.h), as it draws the notices,
// in the window and in frame dumps. With no panel up, nothing here is made or drawn.
#include "ui/notices.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace ui::panels
{
    // Shows panel `id` (any number; panels are drawn in their numbers' order, under the notices) with `card` at `opacity`
    // for the next `frames` frames presented, in place of what it showed. A null card shows nothing, but keeps the panel
    // up (its card being drawn). Any thread.
    void Show(uint32_t id, std::shared_ptr<const notices::Card> card, float opacity, uint32_t frames = 4);
    // Takes panel `id` down. Any thread.
    void Hide(uint32_t id);
    // The height in pixels the frame was last shown at (as Next was last given it), 0 before the first frame presented
    // with a panel up. Any thread.
    uint32_t PixelHeight();
    // Once a frame presented, on the renderer's thread: the panels' cards to draw over it, bottom to top, into `out`
    // (cleared first), for a frame shown at most `pixelHeight` pixels high.
    void Next(uint32_t pixelHeight, std::vector<notices::Frame>& out);
}
