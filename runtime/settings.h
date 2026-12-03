#pragma once

#include "keyboard.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

// Options the host adds to the game's own (which live in its save), kept in <data>/settings.ini: the graphics options,
// chosen in SETTINGS > VIDEO (runtime/game/video_menu.cpp) or the launcher's Options window, under [game] the disc
// image and skipping the intro, which setup.ps1 and the launcher write, and under [swimsuits] the launcher's swimsuits
// option (GAME_SWIMSUITS). The game and the launcher read and change the file alike (settings_file.h). Environment
// variables override the file: FULLSCREEN, RESOLUTION_SCALE, MSAA, ALPHA_TO_COVERAGE, ANISOTROPY, SHARP_TEXT,
// UPSCALE_2D and SKIP_INTRO.
namespace settings
{
    struct Graphics
    {
        bool fullscreen = false;      // a borderless window covering the monitor, instead of a window (Alt+Enter switches)
        uint32_t resolutionScale = 1; // renders at this many times 1280x720 in each direction (1-4)
        uint32_t msaaSamples = 0;     // samples for the surfaces DOA4 multisamples (0: its own 2x; 4 or 8)
        bool alphaToCoverage = false; // alpha test edges as partial coverage on multisampled surfaces
        uint32_t anisotropy = 0;      // anisotropic filtering of linearly minified textures (0: off, as DOA4 has it; 2-16)
        // Above 1x: text drawn from distance fields of its atlases, sharp however large (gpu/sharp2d.h; off: as the game draws it).
        bool sharpText = true;
        // Above 1x: 2D art (icons, portraits, the menus' and the HUD's) upscaled with its edges kept sharp (gpu/sharp2d.h).
        bool upscale2d = true;

        bool operator==(const Graphics&) const = default;
    };

    // The values the renderer supports, which the launcher offers: each the nearest at or below, the scale 1 to 4.
    inline Graphics Valid(Graphics graphics)
    {
        graphics.resolutionScale = std::clamp(graphics.resolutionScale, 1u, 4u);
        graphics.msaaSamples = graphics.msaaSamples >= 8 ? 8 : graphics.msaaSamples >= 4 ? 4 : 0;
        graphics.anisotropy = graphics.anisotropy >= 16 ? 16 : graphics.anisotropy >= 8 ? 8 : graphics.anisotropy >= 4 ? 4 :
            graphics.anisotropy >= 2 ? 2 : 0;
        return graphics;
    }

    // Reads the file, then the environment. Call once, before the renderer starts.
    void Load();
    // The disc image the game runs from ([game] disc_image, which setup.ps1 writes), or empty.
    std::string DiscImage();
    // Player 1's keys ([keyboard], keyboard.h), as read at the start: the defaults where the file has none. The game
    // doesn't write them (the launcher's Keyboard tab does).
    const keyboard::Mapping& Keys();
    // Whether the game starts at its title, without its intro ([game] skip_intro, 0 or 1; runtime/game/ decides what
    // that skips). SKIP_INTRO overrides it for the run alone: Save writes back the file's own value.
    bool SkipIntro();

    // [swimsuits] (GAME_SWIMSUITS: runtime/swimsuit/swimsuits.h): another game's swimsuits on the game's characters, from
    // that game's disc image, as the launcher's Options window writes them.
    struct Swimsuits
    {
        bool on = false;       // swimsuits = 1
        std::string discImage; // doax2_disc_image: the disc image they come from
        // The section's other lines: each girl's swimsuit chosen last in the game (her file prefix = a swimsuit), as written.
        std::map<std::string, std::string> choices;
    };
    Swimsuits GetSwimsuits();
    // Sets [swimsuits]' choices (a girl's file prefix and her swimsuit, in the order to write them), as the game changes
    // them: Save then writes them in place of the section's lines of the names in `owned` (every girl's prefix), keeping
    // its other lines (the launcher's, and any it adds later).
    void SetSwimsuitChoices(const std::vector<std::pair<std::string, std::string>>& choices, const std::vector<std::string>& owned);

    // Writes the file if SetGraphics or SetSwimsuitChoices changed the settings since it was read or written, with the
    // [game] values the file has as it's written (the launcher's Options window may have changed them while the game ran;
    // as read at the start if the file's gone): each value in its line, where the file has one, and every other line kept
    // as the file has it (other names, comments and sections), through a temporary file, so that the launcher never reads
    // half of one.
    void Save();

    Graphics GetGraphics();
    // Counts changes: the renderer applies a change from its next frame.
    uint32_t GraphicsVersion();
    void SetGraphics(const Graphics& graphics);
}
