#pragma once

// Material 59's highlight maps drawn (analysis/doax2_swimsuits.md, Milestone 23). DOAX2 colours material 59's specular
// highlight per texel by its fourth texture's rgb on UV set 3, a map black where nothing shines. Where it can be
// (tnmodel.py's pattern_map), the converter (tnmodel.h) makes such a mesh DOA4's material 60 with that map as its fourth
// stage, and puts its UV set 3 in its UV set 1's place (its second stage samples a 1x1 texture, which reads alike at any
// coordinates): material 52's vertex shaders with pixel shader E3AAA66C333F05A9, which no DOA4 model uses (Milestone 23
// checked both discs, the code and a sweep of every scene), and whose highlight is 52's times the fourth texture's alpha
// at UV (0, 0). DrawHighlightMaps has the GPU load a variant of that shader in its place, which colours the highlight by
// the fourth texture's rgb at UV set 1's coordinates, as DOAX2 does at UV set 3. Nothing else of the renderer changes:
// the variant is another shader to it, with its own hash, its own translation and its own caches' entries.
#include "gpu/renderer.h"

#include <cstdint>
#include <vector>

namespace swimsuits
{
    // Has every load of pixel shader E3AAA66C333F05A9 load the variant instead (gpu::SetShaderSubstitute). Main thread,
    // before the game runs; only with the swimsuits on, outside a netplay session (runtime/main.cpp).
    void DrawHighlightMaps();

    // The variant's microcode made from E3AAA66C333F05A9's (host-endian dwords, as gpu::shader::Parse takes them): false,
    // `ucode` unchanged, where it isn't that shader's as expected.
    bool HighlightVariant(std::vector<uint32_t>& ucode);
    // The variant's hash (gpu::shader::HashUcode), and the shader it replaces.
    inline constexpr uint64_t kHighlightShader = 0xE3AAA66C333F05A9ull, kHighlightVariant = 0x04FABC20D254C7B0ull;

    // DrawHighlightMaps' substitute: E3AAA66C333F05A9's microcode (guest byte order) for the variant's, anything else as it
    // is. The command processor's thread.
    void SubstituteHighlightShader(gpu::ShaderStage stage, const uint32_t*& ucode, uint32_t& dwords);
}
