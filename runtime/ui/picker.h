#pragma once

// A picker the runtime draws over the game as a panel (ui/panels.h): tabs along its top (each a name and a count, the
// current one lit, LB and RB at their ends, the highlighted tile's place or a note at the right), and under them a row
// of tiles, each a picture with a name under it, one highlighted and one marked. Its owner (a game layer) says what it shows and
// renews it each frame while it's up, and moves its highlight itself; the picker only draws. It's drawn with GDI on a
// thread of its own, started by the first Show, at the size the frame is shown at (as the notices' cards are, so that
// its text stays sharp), only when what it shows changes. The runtime's look (a Windows font, flat panels), not the
// game's.
#include "util/image.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace ui::picker
{
    struct Tile
    {
        std::string name;                              // UTF-8
        std::shared_ptr<const util::Picture> picture; // null until it's ready
        bool missing = false;                          // it has none (a placeholder is drawn)
        bool marked = false;                           // a dot in its corner (the one chosen)
        bool unavailable = false;                      // it can't be chosen: dimmed, with a cross over it
        bool operator==(const Tile&) const = default;
    };
    struct Tab
    {
        std::string name; // UTF-8
        uint32_t count = 0;
        bool operator==(const Tab&) const = default;
    };
    struct View
    {
        float x = 0, y = 0, w = 0, h = 0; // its place in a 1280x720 frame
        std::vector<Tab> tabs;
        size_t tab = 0;
        std::vector<Tile> tiles; // the current tab's
        size_t highlight = 0;    // in tiles
        std::string note;        // UTF-8: shown in the place's stead (why the tiles can't be chosen), unless empty
        bool operator==(const View&) const = default;
    };

    // How many tiles a picker `w` x `h` (in a 1280x720 frame) shows at once, and the first it shows of `count` with
    // `highlight` highlighted (the row scrolls to keep the highlight in its middle).
    size_t Columns(float w, float h);
    size_t First(size_t count, size_t highlight, size_t columns);

    // Shows picker `id` (its panel's number) with `view` at `opacity` this frame. Any thread.
    void Show(uint32_t id, const View& view, float opacity);
    // Takes it down. Any thread.
    void Hide(uint32_t id);
}
