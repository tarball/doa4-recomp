#pragma once

// Sharper 2D above the guest's resolution (settings::Graphics::sharpText and upscale2d): which of the game's pixel shaders
// draw text and 2D art, and from which of their textures, as the game layer registers them (DOA4's in
// runtime/game/sharp2d.cpp; a game that registers none is drawn as it draws itself). At resolution scales above 1 the
// renderer draws those from textures it makes from the game's (TextureCache::GetDerivedSrv), through variants of the
// shaders that read them where they need one: a distance field of a text atlas, whose outline stays sharp however large
// the text is drawn, and 2D art upscaled for the resolution scale (twice it where that fits), its edges kept sharp.
#include <cstdint>
#include <vector>

namespace gpu::sharp2d
{
    enum class Kind : uint8_t
    {
        // An 8-bit coverage atlas (text glyphs, format k_8) the shader reads as alpha: drawn from a distance field of it,
        // the coverage taken from the distance over about a pixel.
        kCoverage,
        // Color art (k_8_8_8_8): drawn from an upscale of it, sampled bilinearly.
        kColor,
        // 8-bit indices (k_8) the shader looks up in a palette (a 256x1 k_8_8_8_8 texture): drawn from an upscale of the
        // palette's colors for them, which the variant reads in place of both fetches, sampled bilinearly.
        kPaletted,
    };

    struct Rule
    {
        uint64_t pixelShader = 0;   // the pixel shader's microcode hash (shader::ParsedShader::hash)
        Kind kind = Kind::kCoverage;
        uint32_t fetchConstant = 0; // the texture's (kPaletted: the indices')
        // kPaletted: the palette's fetch constant, and the pixel shader's float constant (0-255) whose x, y and z the
        // shader maps an index to the palette's coordinate with, and their values with which index i reads the palette's
        // texel i. A draw whose constant has other values, or whose indices are filtered, keeps the original.
        uint32_t paletteFetchConstant = 0;
        uint32_t paletteConstant = 0;
        float paletteConstantValues[3] = {};
    };

    // The game's rules, registered once before the renderer draws.
    void RegisterRules(std::vector<Rule> rules);
    // The rule for a pixel shader, or nullptr.
    const Rule* FindRule(uint64_t pixelShader);
}
