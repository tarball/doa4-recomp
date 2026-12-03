// DOA4's text and 2D art for the renderer's sharper 2D (gpu/sharp2d.h; ANALYSIS.md, Phase 3, Sharper 2D).
//
// The HUD and the menus draw their 2D with vertex shader 246383F5 (a position, a color and texture coordinates per
// vertex) and one of three pixel shaders. Text is 8FA79551's: one fetch, tf0, of an 8-bit coverage atlas (k_8, sampled
// bilinearly, its swizzle 000X), drawn as (1, 1, 1, coverage) times the vertex color. Its atlases are the menus' font
// (512x256, 32-texel rows of glyphs, drawn at 0.85 of their size in the menus' 720x480 space, so about 1.3 times their
// size at 1x) and the fight's timer digits (1024x64, at their size in the HUD's 1280x720), and the renderer checks each
// for sharp edges before it makes a distance field of it.
//
// Paletted art is ACA1B6D7's: 8-bit indices, tf0, read unfiltered, each looked up in a 256x1 k_8_8_8_8 palette, tf1, at
// ((index x 255 + c255.x) x c255.y), and DOA4's c255 is (0.5, 1/256, 255), so index i reads the palette's texel i: the
// portraits (128x64), the stage and round strip and the timer's glow (512x32, 1024x64), the combo messages, the menus'
// headers and mode names, and mode select's icons (drawn into a target that's then resolved). Color art is 235A9CA9's:
// one k_8_8_8_8 texture, tf0, sampled bilinearly: the button icons and the health bars' fill.
#include "gpu/sharp2d.h"

namespace
{
    [[maybe_unused]] const bool g_registered = [] {
        using gpu::sharp2d::Kind;
        std::vector<gpu::sharp2d::Rule> rules;
        rules.push_back({ 0x8FA795511F4B6509ull, Kind::kCoverage, 0 });
        rules.push_back({ 0x235A9CA9CD71DDFBull, Kind::kColor, 0 });
        gpu::sharp2d::Rule paletted{ 0xACA1B6D797FF4B77ull, Kind::kPaletted, 0 };
        paletted.paletteFetchConstant = 1;
        paletted.paletteConstant = 255;
        paletted.paletteConstantValues[0] = 0.5f;
        paletted.paletteConstantValues[1] = 1.0f / 256.0f;
        paletted.paletteConstantValues[2] = 255.0f;
        rules.push_back(paletted);
        gpu::sharp2d::RegisterRules(std::move(rules));
        return true;
    }();
}
