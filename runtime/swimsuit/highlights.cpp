#include "swimsuit/highlights.h"

#include "gpu/shader/shader.h"
#include "log.h"

#include <cstring>

namespace swimsuits
{
    namespace
    {
        constexpr uint32_t kDwords = 285; // E3AAA66C333F05A9's microcode: the only pixel shader of that size in DOA4's image

        uint32_t Field(uint32_t v, uint32_t shift, uint32_t width)
        {
            return (v >> shift) & ((1u << width) - 1);
        }
        void Put(uint32_t& v, uint32_t shift, uint32_t width, uint32_t value)
        {
            const uint32_t mask = ((1u << width) - 1) << shift;
            v = (v & ~mask) | ((value << shift) & mask);
        }

        // The command processor's thread's: E3AAA66C333F05A9's microcode and the variant's, in guest byte order, once a load
        // of it was seen; or why not.
        std::vector<uint32_t> g_original, g_variant;
        bool g_failed = false;
    }

    // E3AAA66C333F05A9 is material 52's pixel shader (C6D34C8112FFD494) with a fetch of the fourth texture's alpha. It samples
    // the base texture at UV set 0 (r0.xy, offset by the normal map's height), the second stage's at UV set 1 (r0.zw, a
    // fetch that overwrites r0 at instruction 45) and the normal map at UV set 2 (r1.xy); then at instruction 53 the fourth
    // texture's alpha into r5.y at r1.zw (UV set 3, which 52's vertex shaders export as 0), which instruction 74 multiplies
    // into c8.rgb (the record's highlight colour, halved) for the highlight's mad at 76: r7.xyz += (R.L)^c8.w x c8.rgb x
    // tf3.a. The variant changes three instructions:
    // - 41: its vector half writes nothing (max r7.____, r7.xyzw, r7.xyzw); it copies UV set 1's coordinates (r0.zw) into
    //   r1.zw, which only 53 reads, before 45 overwrites r0 (max r1.__zw, r0.xyzw, r0.xyzw); its scalar half stays;
    // - 53: the fetch writes the texture's rgb (tfetch2D r10.xyz_, r1.zwz, tf3): no register has three components free from
    //   53 to 76, so a new temp, r10 (the translation loads r10 from interpolator 10, which nothing exports: written
    //   before it's read);
    // - 76: the mad takes the colour from r10 (mad r7.xyz_, r10.xyzw, r7.wwww, r7.xyzz); 74's r0.yzw are left unread.
    // So the highlight is (R.L)^c8.w x tf3.rgb at UV set 1's coordinates, which the converter fills with UV set 3 (material
    // 59's second stage is a 1x1 texture, which reads alike at any coordinates; tnmodel.py's pattern_map), as DOAX2's
    // material 59 samples UV set 3 (analysis/doax2_swimsuits.md, Milestone 23). Each instruction is checked as it was
    // before it's changed.
    bool HighlightVariant(std::vector<uint32_t>& ucode)
    {
        if (ucode.size() != kDwords || gpu::shader::HashUcode(ucode.data(), kDwords) != kHighlightShader)
            return false;
        std::vector<uint32_t> u = ucode;
        // Instruction n is dwords 3n to 3n + 2 (exec addresses count from the shader's start).
        uint32_t* a = &u[41 * 3]; // ALU: vector dest, mask, export, scalar dest, mask, opcode (d0); swizzles, negates (d1);
                                  // sources, vector opcode, which sources are temps (d2)
        if (Field(a[0], 0, 6) != 7 || Field(a[0], 16, 4) != 0 || Field(a[0], 15, 1) != 0 || Field(a[0], 8, 6) != 5 || Field(a[0], 20, 4) != 2 ||
            Field(a[0], 26, 6) != 5 || Field(a[2], 24, 5) != 2 || Field(a[2], 16, 8) != 7 || Field(a[2], 8, 8) != 7 || Field(a[2], 0, 8) != 1 ||
            Field(a[2], 29, 3) != 7 || Field(a[1], 16, 8) != 0 || Field(a[1], 8, 8) != 0 || Field(a[1], 24, 3) != 0)
            return false; // max r7.____, r7.xyzw, r7.xyzw + maxs r5._y__, r1.xx
        Put(a[0], 0, 6, 1);    // r1
        Put(a[0], 16, 4, 0xC); // .__zw
        Put(a[2], 16, 8, 0);   // r0 (the swizzles stay .xyzw: r0.zw into r1.zw)
        Put(a[2], 8, 8, 0);    // r0
        uint32_t* f = &u[53 * 3]; // fetch: opcode, source, dest, constant, source swizzle (d0); dest swizzle (d1); dimension (d2)
        if (Field(f[0], 0, 5) != 1 || Field(f[0], 5, 6) != 1 || Field(f[0], 11, 1) != 0 || Field(f[0], 12, 6) != 5 || Field(f[0], 18, 1) != 0 ||
            Field(f[0], 20, 5) != 3 || Field(f[0], 26, 6) != 0x2E || Field(f[1], 0, 12) != 0xFDF || Field(f[2], 14, 2) != 1)
            return false; // tfetch2D r5._w__, r1.zwz, tf3
        Put(f[0], 12, 6, 10);                                // r10
        Put(f[1], 0, 12, 0 | 1u << 3 | 2u << 6 | 7u << 9); // .xyz_ (3 bits a component, 7 kept)
        uint32_t* m = &u[76 * 3];
        if (Field(m[0], 0, 6) != 7 || Field(m[0], 16, 4) != 7 || Field(m[0], 15, 1) != 0 || Field(m[2], 24, 5) != 11 || Field(m[2], 16, 8) != 0 ||
            Field(m[2], 29, 3) != 7 || Field(m[1], 16, 8) != 0xC3 || Field(m[1], 24, 3) != 0)
            return false; // mad r7.xyz_, r0.wyzz, ...
        Put(m[2], 16, 8, 10); // r10
        Put(m[1], 16, 8, 0);  // .xyzw
        if (gpu::shader::HashUcode(u.data(), kDwords) != kHighlightVariant)
            return false;
        ucode = std::move(u);
        return true;
    }

    void SubstituteHighlightShader(gpu::ShaderStage stage, const uint32_t*& ucode, uint32_t& dwords)
    {
        if (stage != gpu::ShaderStage::kPixel || dwords != kDwords || g_failed)
            return;
        if (g_original.empty())
        {
            // The first load of a pixel shader of its size: E3AAA66C333F05A9's (the image's only one), whose variant is made
            // now. A shader of that size that isn't it is left as it is.
            std::vector<uint32_t> host(ucode, ucode + kDwords);
            for (uint32_t& d : host)
                d = __builtin_bswap32(d);
            if (gpu::shader::HashUcode(host.data(), kDwords) != kHighlightShader)
                return;
            if (!HighlightVariant(host))
            {
                g_failed = true;
                LOG_WARN("Swimsuits: pixel shader %016llX isn't as expected: material 59's maps aren't drawn", (unsigned long long)kHighlightShader);
                return;
            }
            g_original.assign(ucode, ucode + kDwords);
            g_variant.resize(kDwords);
            for (uint32_t i = 0; i < kDwords; ++i)
                g_variant[i] = __builtin_bswap32(host[i]);
            LOG_INFO("Swimsuits: pixel shader %016llX loads as %016llX, which draws material 59's maps", (unsigned long long)kHighlightShader,
                (unsigned long long)kHighlightVariant);
        }
        if (memcmp(ucode, g_original.data(), kDwords * 4) == 0)
            ucode = g_variant.data();
    }

    void DrawHighlightMaps()
    {
        gpu::SetShaderSubstitute(&SubstituteHighlightShader);
    }
}
