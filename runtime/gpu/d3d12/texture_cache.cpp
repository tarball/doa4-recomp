#include "gpu/d3d12/texture_cache.h"

#include "gpu/memory_watch.h"
#include "guest_memory.h"
#include "log.h"
#include "util/profiler.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <unordered_set>

namespace gpu::d3d12
{
    namespace
    {
        // Copies one level (of one array slice) of a tiled or linear texture from guest memory into a
        // row-major buffer. A thread handles one dword column (up to 4 small blocks) or one block of 4+ bytes.
        const char kUntileShader[] = R"(
ByteAddressBuffer xe_source : register(t0);
RWByteAddressBuffer xe_dest : register(u0);
cbuffer XeUntileConstants : register(b0)
{
    uint xe_base;          // byte address of the level
    uint xe_pitch;         // row pitch in blocks (multiple of 32 if tiled)
    uint xe_width;         // in blocks
    uint xe_height;        // in blocks
    uint xe_log2_bpb;      // log2 of bytes per block
    uint xe_endian;
    uint xe_tiled;
    uint xe_dest_row_pitch;
    uint2 xe_offset;       // block offset of the level in its storage (packed mips)
    uint xe_linear_row_bytes;
    uint xe_conversion;    // xenos::FormatConversion
    uint xe_dest_offset;   // of the level in the staging buffer
};

uint XeTiledOffset2D(uint x, uint y, uint pitch, uint log_bpp)
{
    uint macro = ((x >> 5u) + (y >> 5u) * (pitch >> 5u)) << (log_bpp + 7u);
    uint micro = ((x & 7u) + ((y & 6u) << 2u)) << log_bpp;
    uint offset = macro + ((micro & ~15u) << 1u) + (micro & 15u) + ((y & 8u) << (3u + log_bpp)) + ((y & 1u) << 4u);
    return ((offset & ~511u) << 3u) + ((offset & 448u) << 2u) + (offset & 63u) + ((y & 16u) << 7u) + (((((y & 8u) >> 2u) + (x >> 3u)) & 3u) << 6u);
}

uint XeSwap(uint v)
{
    if (xe_endian == 1u)
        return ((v & 0x00FF00FFu) << 8u) | ((v >> 8u) & 0x00FF00FFu);
    if (xe_endian == 2u)
        return (v << 24u) | ((v & 0xFF00u) << 8u) | ((v >> 8u) & 0xFF00u) | (v >> 24u);
    if (xe_endian == 3u)
        return (v << 16u) | (v >> 16u);
    return v;
}

// Xenos 20e4 float depth (4-bit exponent, 20-bit mantissa).
float XeFloat20e4ToFloat32(uint v)
{
    uint e = (v >> 20u) & 15u, m = v & 0xFFFFFu;
    return e == 0u ? float(m) * exp2(-34.0) : (1.0 + float(m) / 1048576.0) * exp2(float(e) - 15.0);
}

uint XeConvert(uint v)
{
    if (xe_conversion == 1u)
        return asuint(float(v >> 8u) / 16777215.0);
    if (xe_conversion == 2u)
        return asuint(XeFloat20e4ToFloat32(v >> 8u));
    return v;
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint blocks_per_thread = xe_log2_bpb < 2u ? (4u >> xe_log2_bpb) : 1u;
    uint dwords = xe_log2_bpb > 2u ? (1u << (xe_log2_bpb - 2u)) : 1u;
    uint x = id.x * blocks_per_thread, y = id.y;
    if (x >= xe_width || y >= xe_height)
        return;
    uint sx = x + xe_offset.x, sy = y + xe_offset.y;
    uint source = xe_base + (xe_tiled != 0u ? XeTiledOffset2D(sx, sy, xe_pitch, xe_log2_bpb) : sy * xe_linear_row_bytes + (sx << xe_log2_bpb));
    uint dest = xe_dest_offset + y * xe_dest_row_pitch + (x << xe_log2_bpb);
    for (uint i = 0u; i < dwords; i++)
        xe_dest.Store(dest + i * 4u, XeConvert(XeSwap(xe_source.Load(source + i * 4u))));
}
)";

        struct UntileConstants
        {
            uint32_t base, pitch, width, height, log2Bpb, endian, tiled, destRowPitch, offsetX, offsetY, linearRowBytes, conversion, destOffset;
            uint32_t scale;
            uint32_t firstPage; // partly scaled loads: the texture's first guest page
        };

        // Copies a level of a tiled texture (4 or 8 bytes per texel) from the scaled copies resolves wrote (see
        // ScaledResolves) into a row-major buffer, a thread per host texel.
        const char kScaledUntileShader[] = R"(
ByteAddressBuffer xe_page_table : register(t0);
ByteAddressBuffer xe_scaled : register(t1);
RWByteAddressBuffer xe_dest : register(u0);
cbuffer XeUntileConstants : register(b0)
{
    uint xe_base;
    uint xe_pitch;         // row pitch in texels (multiple of 32)
    uint xe_width;         // guest texels
    uint xe_height;
    uint xe_log2_bpb;      // 2 or 3
    uint xe_endian;
    uint xe_tiled;
    uint xe_dest_row_pitch;
    uint2 xe_offset;
    uint xe_linear_row_bytes;
    uint xe_conversion;    // xenos::FormatConversion
    uint xe_dest_offset;
    uint xe_scale;         // host texels per guest texel in each direction
};

uint XeTiledOffset2D(uint x, uint y, uint pitch, uint log_bpp)
{
    uint macro = ((x >> 5u) + (y >> 5u) * (pitch >> 5u)) << (log_bpp + 7u);
    uint micro = ((x & 7u) + ((y & 6u) << 2u)) << log_bpp;
    uint offset = macro + ((micro & ~15u) << 1u) + (micro & 15u) + ((y & 8u) << (3u + log_bpp)) + ((y & 1u) << 4u);
    return ((offset & ~511u) << 3u) + ((offset & 448u) << 2u) + (offset & 63u) + ((y & 16u) << 7u) + (((((y & 8u) >> 2u) + (x >> 3u)) & 3u) << 6u);
}

uint XeSwap(uint v)
{
    if (xe_endian == 1u)
        return ((v & 0x00FF00FFu) << 8u) | ((v >> 8u) & 0x00FF00FFu);
    if (xe_endian == 2u)
        return (v << 24u) | ((v & 0xFF00u) << 8u) | ((v >> 8u) & 0xFF00u) | (v >> 24u);
    if (xe_endian == 3u)
        return (v << 16u) | (v >> 16u);
    return v;
}

float XeFloat20e4ToFloat32(uint v)
{
    uint e = (v >> 20u) & 15u, m = v & 0xFFFFFu;
    return e == 0u ? float(m) * exp2(-34.0) : (1.0 + float(m) / 1048576.0) * exp2(float(e) - 15.0);
}

uint XeConvert(uint v)
{
    if (xe_conversion == 1u)
        return asuint(float(v >> 8u) / 16777215.0);
    if (xe_conversion == 2u)
        return asuint(XeFloat20e4ToFloat32(v >> 8u));
    return v;
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint scale = xe_scale;
    if (id.x >= xe_width * scale || id.y >= xe_height * scale)
        return;
    uint guest = xe_base + XeTiledOffset2D(id.x / scale + xe_offset.x, id.y / scale + xe_offset.y, xe_pitch, xe_log2_bpb);
    uint entry = xe_page_table.Load((guest >> 12u) << 2u);
    uint dest = xe_dest_offset + id.y * xe_dest_row_pitch + (id.x << xe_log2_bpb);
    uint dwords = 1u << (xe_log2_bpb - 2u);
    uint2 sub = id.xy % scale;
    uint source = (((entry - 1u) << 12u) + (guest & 4095u)) * scale * scale + ((sub.y * scale + sub.x) << xe_log2_bpb);
    for (uint i = 0u; i < dwords; i++)
        xe_dest.Store(dest + i * 4u, entry != 0u ? XeConvert(XeSwap(xe_scaled.Load(source + i * 4u))) : 0u);
}
)";


        // Makes a distance field (TextureCache::Derived::kDistanceField) of an 8-bit coverage atlas, a thread per texel of
        // the field. The atlas's coverage is upsampled with a cubic B-spline, smooth enough that the outline (where it
        // crosses a half) follows the glyphs' curves rather than their texels; the distance is the coverage's difference
        // from a half over its gradient's length, in texels of the atlas.
        const char kDistanceFieldShader[] = R"(
Texture2D<float4> xe_source : register(t0);
RWTexture2D<unorm float> xe_dest : register(u0);
cbuffer XeDeriveConstants : register(b0)
{
    uint2 xe_size;   // the atlas's texels
    uint xe_factor;  // field texels per atlas texel in each direction
    float xe_spread; // atlas texels from the outline at field values 0 and 1
    uint2 xe_wrap;   // per axis: the fetch wraps (1) or clamps (0)
    uint2 xe_unused; // (the upscale's)
};

int2 XeAddress(int2 p)
{
    // (p is at least -2: a texel's neighbors.)
    int2 wrapped = int2(uint2(p + int2(xe_size) * 4) % xe_size);
    int2 clamped = clamp(p, int2(0, 0), int2(xe_size) - 1);
    return int2(xe_wrap.x != 0u ? wrapped.x : clamped.x, xe_wrap.y != 0u ? wrapped.y : clamped.y);
}

// Cubic B-spline weights at fraction t for the texels at -1, 0, 1 and 2, and their derivatives.
void XeBSpline(float t, out float4 w, out float4 d)
{
    float s = 1.0 - t, t2 = t * t, t3 = t2 * t;
    w = float4(s * s * s, 3.0 * t3 - 6.0 * t2 + 4.0, -3.0 * t3 + 3.0 * t2 + 3.0 * t + 1.0, t3) / 6.0;
    d = float4(-3.0 * s * s, 9.0 * t2 - 12.0 * t, -9.0 * t2 + 6.0 * t + 3.0, 3.0 * t2) / 6.0;
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= xe_size * xe_factor))
        return;
    float2 position = (float2(id.xy) + 0.5) / float(xe_factor) - 0.5;
    int2 base = int2(floor(position));
    float2 f = position - float2(base);
    float4 wx, dx, wy, dy;
    XeBSpline(f.x, wx, dx);
    XeBSpline(f.y, wy, dy);
    float coverage = 0.0;
    float2 gradient = float2(0.0, 0.0);
    [unroll] for (int j = 0; j < 4; j++)
    {
        [unroll] for (int i = 0; i < 4; i++)
        {
            float a = xe_source.Load(int3(XeAddress(base + int2(i - 1, j - 1)), 0)).x;
            coverage += a * wx[i] * wy[j];
            gradient += a * float2(dx[i] * wy[j], wx[i] * dy[j]);
        }
    }
    float distance = (coverage - 0.5) / max(length(gradient), 1.0e-4);
    xe_dest[id.xy] = saturate(0.5 + distance / (2.0 * xe_spread));
}
)";

        // Upscales color or paletted art (TextureCache::Derived::kUpscaled, kPaletted), a thread per made texel. The art's
        // texels are taken as its draw's fetch returns them (an index's as its palette's fetch does) and blended
        // premultiplied: xBR level 2's rules (Hyllian's edge detection, implemented here from its published rules) find
        // where an edge cuts a texel's corner, and the cut is antialiased over a made texel; under it, a bilinear blend
        // of only the neighbors that look like the texel keeps gradients and photographs smooth. Transparent texels take
        // the color of the opaque art beside them, so sampling between them leaves no fringe.
        const char kUpscaleShader[] = R"(
Texture2D<float4> xe_source : register(t0);
Texture2D<float4> xe_palette : register(t1);
RWTexture2D<unorm float4> xe_dest : register(u0);
cbuffer XeDeriveConstants : register(b0)
{
    uint2 xe_size;         // the art's texels
    uint xe_factor;        // texels made per art texel in each direction
    float xe_spread;       // (distance fields')
    uint2 xe_wrap;         // per axis: the fetch wraps (1) or clamps (0)
    uint xe_paletted;      // the source holds indices into xe_palette's first row
    uint xe_palette_width;
};

int2 XeAddress(int2 p)
{
    // (p is at least -2: a texel's neighbors.)
    int2 wrapped = int2(uint2(p + int2(xe_size) * 4) % xe_size);
    int2 clamped = clamp(p, int2(0, 0), int2(xe_size) - 1);
    return int2(xe_wrap.x != 0u ? wrapped.x : clamped.x, xe_wrap.y != 0u ? wrapped.y : clamped.y);
}

// The art's texel as the draw's fetch returns it, alpha straight: its color, or the palette's for its index.
float4 XeTexel(int2 p)
{
    float4 texel = xe_source.Load(int3(XeAddress(p), 0));
    if (xe_paletted != 0u)
        texel = xe_palette.Load(int3(min(uint(texel.x * 255.0 + 0.5), xe_palette_width - 1u), 0, 0));
    return saturate(texel);
}

float4 XePremultiplied(float4 c)
{
    return float4(c.rgb * c.a, c.a);
}

// How different two premultiplied colors look: luma most, then alpha, then the two chroma differences.
float XeDifference(float4 a, float4 b)
{
    float ya = dot(a.rgb, float3(0.299, 0.587, 0.114)), yb = dot(b.rgb, float3(0.299, 0.587, 0.114));
    return 2.0 * abs(ya - yb) + 0.5 * (abs((a.b - ya) - (b.b - yb)) + abs((a.r - ya) - (b.r - yb))) + 1.5 * abs(a.a - b.a);
}

bool XeAlike(float4 a, float4 b)
{
    return XeDifference(a, b) < 0.18;
}

// A neighbor as the smooth base blends it: itself where it looks like E, else E, so strong edges don't blur.
float4 XeLike(float4 e, float4 c)
{
    return XeDifference(e, c) <= 0.3 ? c : e;
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= xe_size * xe_factor))
        return;
    int2 e = int2(id.xy / xe_factor);
    float2 q = (float2(id.xy % xe_factor) + 0.5) / float(xe_factor);
    // The art texel's neighborhood, mirrored so that the quarter of it this texel is in is its bottom right, named as
    // in xBR:
    //          A1 B1 C1
    //       A0 A  B  C  C4
    //       D0 D  E  F  F4
    //       G0 G  H  I  I4
    //          G5 H5 I5
    int2 s = int2(q.x >= 0.5 ? 1 : -1, q.y >= 0.5 ? 1 : -1);
    q = float2(s.x > 0 ? q.x : 1.0 - q.x, s.y > 0 ? q.y : 1.0 - q.y);
    float4 straight = XeTexel(e);
    float4 E = XePremultiplied(straight);
    float4 B = XePremultiplied(XeTexel(e + int2(0, -1) * s));
    float4 C = XePremultiplied(XeTexel(e + int2(1, -1) * s));
    float4 D = XePremultiplied(XeTexel(e + int2(-1, 0) * s));
    float4 F = XePremultiplied(XeTexel(e + int2(1, 0) * s));
    float4 G = XePremultiplied(XeTexel(e + int2(-1, 1) * s));
    float4 H = XePremultiplied(XeTexel(e + int2(0, 1) * s));
    float4 I = XePremultiplied(XeTexel(e + int2(1, 1) * s));
    float4 F4 = XePremultiplied(XeTexel(e + int2(2, 0) * s));
    float4 I4 = XePremultiplied(XeTexel(e + int2(2, 1) * s));
    float4 H5 = XePremultiplied(XeTexel(e + int2(0, 2) * s));
    float4 I5 = XePremultiplied(XeTexel(e + int2(1, 2) * s));

    // xBR level 2's rules: an edge cuts E's corner toward I where the colors vary less along H-F than along E-I and E
    // differs from both F and H, unless that would break a pattern; it's shallower (2:1) where it continues toward G,
    // steeper where it continues toward C. The cut is antialiased over a made texel, its far side F's or H's color,
    // whichever is closer to E's.
    float edgeHF = XeDifference(E, C) + XeDifference(E, G) + XeDifference(I, F4) + XeDifference(I, H5) + 4.0 * XeDifference(H, F);
    float edgeEI = XeDifference(H, D) + XeDifference(H, I5) + XeDifference(F, I4) + XeDifference(F, B) + 4.0 * XeDifference(E, I);
    bool edge = edgeHF < edgeEI && !XeAlike(E, F) && !XeAlike(E, H) &&
        ((!XeAlike(F, B) && !XeAlike(F, C)) || (!XeAlike(H, D) && !XeAlike(H, G)) ||
            (XeAlike(E, I) && ((!XeAlike(F, F4) && !XeAlike(F, I4)) || (!XeAlike(H, H5) && !XeAlike(H, I5)))) || XeAlike(E, G) || XeAlike(E, C));
    float n = float(xe_factor);
    float coverage = 0.0;
    if (edge)
    {
        float fg = XeDifference(F, G), hc = XeDifference(H, C);
        coverage = saturate((q.x + q.y - 1.5) * 0.70710678 * n + 0.5);
        if (2.0 * fg <= hc && !XeAlike(E, G) && !XeAlike(D, G))
            coverage = max(coverage, saturate((q.x + 2.0 * q.y - 2.0) * 0.4472136 * n + 0.5));
        if (fg >= 2.0 * hc && !XeAlike(E, C) && !XeAlike(B, C))
            coverage = max(coverage, saturate((2.0 * q.x + q.y - 2.0) * 0.4472136 * n + 0.5));
    }
    float4 other = XeDifference(E, F) <= XeDifference(E, H) ? F : H;
    // Under it, bilinear among E and its neighbors toward this texel that look like E (others count as E), so that
    // gradients and photographs stay smooth while strong edges stay where the rules put them.
    float2 f = q - 0.5;
    float4 base = lerp(lerp(E, XeLike(E, F), f.x), lerp(XeLike(E, H), XeLike(E, I), f.x), f.y);
    float4 color = lerp(base, other, coverage);
    // Alpha straight again. Where it's transparent, the color of the opaque art nearest, so that sampling between it
    // and the art leaves no fringe of another color.
    float3 rgb;
    if (color.a >= 1.0 / 512.0)
        rgb = color.rgb / color.a;
    else
    {
        float alpha = E.a + F.a + H.a + I.a;
        rgb = alpha > 0.0 ? (E.rgb + F.rgb + H.rgb + I.rgb) / alpha : straight.rgb;
    }
    xe_dest[id.xy] = saturate(float4(rgb, color.a));
}
)";

        // As kScaledUntileShader, for a texture resolves wrote only in part (sharper 2D's color art, TextureCache::Acquire's
        // partlyScaled): the texels of pages with a current scaled copy (xe_current's bits, from the texture's first page)
        // from it, the others' from guest memory, each repeated over its block of host texels.
        const char kPartlyScaledUntileShader[] = R"(
ByteAddressBuffer xe_page_table : register(t0);
ByteAddressBuffer xe_scaled : register(t1);
ByteAddressBuffer xe_source : register(t2);
ByteAddressBuffer xe_current : register(t3);
RWByteAddressBuffer xe_dest : register(u0);
cbuffer XeUntileConstants : register(b0)
{
    uint xe_base;
    uint xe_pitch;         // row pitch in texels (multiple of 32)
    uint xe_width;         // guest texels
    uint xe_height;
    uint xe_log2_bpb;      // 2 or 3
    uint xe_endian;
    uint xe_tiled;
    uint xe_dest_row_pitch;
    uint2 xe_offset;
    uint xe_linear_row_bytes;
    uint xe_conversion;    // xenos::FormatConversion
    uint xe_dest_offset;
    uint xe_scale;         // host texels per guest texel in each direction
    uint xe_first_page;    // the texture's first guest page, xe_current's bit 0
};

uint XeTiledOffset2D(uint x, uint y, uint pitch, uint log_bpp)
{
    uint macro = ((x >> 5u) + (y >> 5u) * (pitch >> 5u)) << (log_bpp + 7u);
    uint micro = ((x & 7u) + ((y & 6u) << 2u)) << log_bpp;
    uint offset = macro + ((micro & ~15u) << 1u) + (micro & 15u) + ((y & 8u) << (3u + log_bpp)) + ((y & 1u) << 4u);
    return ((offset & ~511u) << 3u) + ((offset & 448u) << 2u) + (offset & 63u) + ((y & 16u) << 7u) + (((((y & 8u) >> 2u) + (x >> 3u)) & 3u) << 6u);
}

uint XeSwap(uint v)
{
    if (xe_endian == 1u)
        return ((v & 0x00FF00FFu) << 8u) | ((v >> 8u) & 0x00FF00FFu);
    if (xe_endian == 2u)
        return (v << 24u) | ((v & 0xFF00u) << 8u) | ((v >> 8u) & 0xFF00u) | (v >> 24u);
    if (xe_endian == 3u)
        return (v << 16u) | (v >> 16u);
    return v;
}

float XeFloat20e4ToFloat32(uint v)
{
    uint e = (v >> 20u) & 15u, m = v & 0xFFFFFu;
    return e == 0u ? float(m) * exp2(-34.0) : (1.0 + float(m) / 1048576.0) * exp2(float(e) - 15.0);
}

uint XeConvert(uint v)
{
    if (xe_conversion == 1u)
        return asuint(float(v >> 8u) / 16777215.0);
    if (xe_conversion == 2u)
        return asuint(XeFloat20e4ToFloat32(v >> 8u));
    return v;
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint scale = xe_scale;
    if (id.x >= xe_width * scale || id.y >= xe_height * scale)
        return;
    uint guest = xe_base + XeTiledOffset2D(id.x / scale + xe_offset.x, id.y / scale + xe_offset.y, xe_pitch, xe_log2_bpb);
    uint page = (guest >> 12u) - xe_first_page;
    uint entry = xe_page_table.Load((guest >> 12u) << 2u);
    bool scaled = entry != 0u && ((xe_current.Load((page >> 5u) << 2u) >> (page & 31u)) & 1u) != 0u;
    uint dest = xe_dest_offset + id.y * xe_dest_row_pitch + (id.x << xe_log2_bpb);
    uint dwords = 1u << (xe_log2_bpb - 2u);
    uint2 sub = id.xy % scale;
    // (Both sides of ?: are evaluated: the pool's address is 0 for pages without a copy, not past its end.)
    uint source = scaled ? (((entry - 1u) << 12u) + (guest & 4095u)) * scale * scale + ((sub.y * scale + sub.x) << xe_log2_bpb) : 0u;
    for (uint i = 0u; i < dwords; i++)
        xe_dest.Store(dest + i * 4u, XeConvert(XeSwap(scaled ? xe_scaled.Load(source + i * 4u) : xe_source.Load(guest + i * 4u))));
}
)";

        D3D12_TEXTURE_ADDRESS_MODE AddressMode(uint32_t clamp)
        {
            switch (clamp)
            {
            case 0: return D3D12_TEXTURE_ADDRESS_MODE_WRAP;
            case 1: return D3D12_TEXTURE_ADDRESS_MODE_MIRROR;
            case 2:
            case 4: return D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            case 6: return D3D12_TEXTURE_ADDRESS_MODE_BORDER;
            default: return D3D12_TEXTURE_ADDRESS_MODE_MIRROR_ONCE;
            }
        }
    }

    size_t TextureCache::KeyHash::operator()(const Key& key) const
    {
        uint64_t hash = 0xCBF29CE484222325ull;
        const uint32_t* words = reinterpret_cast<const uint32_t*>(&key);
        for (size_t i = 0; i < sizeof(Key) / 4; i++)
            hash = (hash ^ words[i]) * 0x100000001B3ull;
        return size_t(hash);
    }

    bool TextureCache::Initialize(ID3D12Device* device, DescriptorHeap& views, DescriptorHeap& samplers, SharedMemory& sharedMemory,
        ScaledResolves& scaledResolves)
    {
        m_device = device;
        m_views = &views;
        m_samplers = &samplers;
        m_sharedMemory = &sharedMemory;
        m_scaledResolves = &scaledResolves;

        // Null views for each declared dimension, then a default sampler.
        static const D3D12_SRV_DIMENSION kDimensions[4] = { D3D12_SRV_DIMENSION_TEXTURE2D, D3D12_SRV_DIMENSION_TEXTURE2D,
            D3D12_SRV_DIMENSION_TEXTURE3D, D3D12_SRV_DIMENSION_TEXTURECUBE };
        for (uint32_t i = 0; i < 4; i++)
        {
            D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
            srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            srv.ViewDimension = kDimensions[i];
            srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            srv.Texture2D.MipLevels = 1;
            m_nullSrvs[i] = views.AllocatePersistent(1);
            device->CreateShaderResourceView(nullptr, &srv, views.Cpu(m_nullSrvs[i]));
        }
        D3D12_SAMPLER_DESC sampler{};
        sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        sampler.MaxLOD = D3D12_FLOAT32_MAX;
        m_defaultSampler = samplers.AllocatePersistent(1);
        device->CreateSampler(&sampler, samplers.Cpu(m_defaultSampler));

        // Untiling pipeline: constants, the shared memory (raw SRV) and the staging buffer (raw UAV).
        D3D12_ROOT_PARAMETER parameters[3]{};
        parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        parameters[0].Constants = { 0, 0, sizeof(UntileConstants) / 4 };
        parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        parameters[1].Descriptor = { 0, 0 };
        parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        parameters[2].Descriptor = { 0, 0 };
        D3D12_ROOT_SIGNATURE_DESC rootDescription{ 3, parameters, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
        ComPtr<ID3DBlob> blob, error;
        if (FAILED(D3D12SerializeRootSignature(&rootDescription, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error)) ||
            FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&m_untileRootSignature))))
        {
            LOG_ERROR("D3D12: can't create the untiling root signature");
            return false;
        }
        auto shader = CompileShader(kUntileShader, "main", "cs_5_1", "untile");
        if (!shader)
            return false;
        D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline{};
        pipeline.pRootSignature = m_untileRootSignature.Get();
        pipeline.CS = { shader->GetBufferPointer(), shader->GetBufferSize() };
        if (FAILED(device->CreateComputePipelineState(&pipeline, IID_PPV_ARGS(&m_untilePipeline))))
        {
            LOG_ERROR("D3D12: can't create the untiling pipeline");
            return false;
        }

        // Untiling from scaled resolve copies: constants, the page table and the pool (raw SRVs), the staging buffer.
        D3D12_ROOT_PARAMETER scaledParameters[4]{};
        scaledParameters[0] = parameters[0];
        scaledParameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        scaledParameters[1].Descriptor = { 0, 0 };
        scaledParameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        scaledParameters[2].Descriptor = { 1, 0 };
        scaledParameters[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        scaledParameters[3].Descriptor = { 0, 0 };
        D3D12_ROOT_SIGNATURE_DESC scaledDescription{ 4, scaledParameters, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
        blob.Reset();
        error.Reset();
        if (FAILED(D3D12SerializeRootSignature(&scaledDescription, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error)) ||
            FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&m_scaledUntileRootSignature))))
        {
            LOG_ERROR("D3D12: can't create the scaled untiling root signature");
            return false;
        }
        auto scaledShader = CompileShader(kScaledUntileShader, "main", "cs_5_1", "untile (scaled)");
        if (!scaledShader)
            return false;
        pipeline.pRootSignature = m_scaledUntileRootSignature.Get();
        pipeline.CS = { scaledShader->GetBufferPointer(), scaledShader->GetBufferSize() };
        if (FAILED(device->CreateComputePipelineState(&pipeline, IID_PPV_ARGS(&m_scaledUntilePipeline))))
        {
            LOG_ERROR("D3D12: can't create the scaled untiling pipeline");
            return false;
        }

        // Partly scaled loads: constants, the page table, the pool, guest memory and the current pages' bits (raw SRVs),
        // the staging buffer.
        D3D12_ROOT_PARAMETER partlyParameters[6]{};
        partlyParameters[0] = parameters[0];
        for (uint32_t i = 1; i <= 4; i++)
        {
            partlyParameters[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
            partlyParameters[i].Descriptor = { i - 1, 0 };
        }
        partlyParameters[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        partlyParameters[5].Descriptor = { 0, 0 };
        D3D12_ROOT_SIGNATURE_DESC partlyDescription{ 6, partlyParameters, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
        blob.Reset();
        error.Reset();
        if (FAILED(D3D12SerializeRootSignature(&partlyDescription, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error)) ||
            FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&m_partlyScaledUntileRootSignature))))
        {
            LOG_ERROR("D3D12: can't create the partly scaled untiling root signature");
            return false;
        }
        auto partlyShader = CompileShader(kPartlyScaledUntileShader, "main", "cs_5_1", "untile (partly scaled)");
        if (!partlyShader)
            return false;
        pipeline.pRootSignature = m_partlyScaledUntileRootSignature.Get();
        pipeline.CS = { partlyShader->GetBufferPointer(), partlyShader->GetBufferSize() };
        if (FAILED(device->CreateComputePipelineState(&pipeline, IID_PPV_ARGS(&m_partlyScaledUntilePipeline))))
        {
            LOG_ERROR("D3D12: can't create the partly scaled untiling pipeline");
            return false;
        }

        // Derived textures (sharper 2D).
        m_deriveRootSignature = CreateDeriveRootSignature(device);
        if (!m_deriveRootSignature || !(m_distanceFieldPipeline = CreateDerivePipeline(device, m_deriveRootSignature.Get(), Derived::kDistanceField)) ||
            !(m_upscalePipeline = CreateDerivePipeline(device, m_deriveRootSignature.Get(), Derived::kUpscaled)))
            return false;
        return true;
    }

    uint32_t TextureCache::NullSrv(uint32_t shaderDimension) const
    {
        return m_nullSrvs[shaderDimension & 3];
    }

    TextureCache::Texture* TextureCache::CreateTexture(const Key& key)
    {
        const xenos::FormatInfo& format = xenos::GetFormatInfo(xenos::TextureFormat(key.format));
        D3D12_RESOURCE_DESC description{};
        description.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        // Block-compressed textures need block-aligned sizes; scaled ones (never compressed) are `scale` times larger.
        description.Width = (key.width + format.blockWidth - 1) / format.blockWidth * format.blockWidth * key.scale;
        description.Height = (key.height + format.blockHeight - 1) / format.blockHeight * format.blockHeight * key.scale;
        description.DepthOrArraySize = uint16_t(key.dimension == 3 ? 6 : 1);
        description.MipLevels = uint16_t(key.levels);
        // (Typeless when fetches may read it as signed, so its views can be UNORM or SNORM.)
        description.Format = DXGI_FORMAT(format.typelessFormat ? format.typelessFormat : format.dxgiFormat);
        description.SampleDesc.Count = 1;
        D3D12_HEAP_PROPERTIES heap{ D3D12_HEAP_TYPE_DEFAULT };
        auto texture = std::make_unique<Texture>();
        texture->key = key;
        texture->layout = xenos::GetTextureLayout(format, key.base, key.mipAddress, key.width, key.height, key.pitch, key.tiled != 0,
            key.packed != 0, key.levels, description.DepthOrArraySize);
        if (FAILED(m_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                IID_PPV_ARGS(&texture->resource))))
        {
            LOG_WARN("GPU: can't create a %ux%u texture of format %u", key.width, key.height, key.format);
            return nullptr;
        }
        texture->state = D3D12_RESOURCE_STATE_COPY_DEST;
        if (key.dimension == 3)
            LOG_INFO("GPU: cube texture %ux%u, format %u, %u level%s%s, at %08X (mips at %08X, %u bytes per face)", key.width, key.height, key.format,
                key.levels, key.levels == 1 ? "" : "s", key.tiled ? ", tiled" : "", key.base, key.mipAddress, texture->layout.level[0].sliceBytes);
        Texture* result = texture.get();
        m_textures[key] = std::move(texture);
        return result;
    }

    void TextureCache::Load(ID3D12GraphicsCommandList* list, UploadAllocator& upload, Texture& texture)
    {
        if (beforeLoad)
            beforeLoad();
        const Key& key = texture.key;
        const xenos::FormatInfo& format = xenos::GetFormatInfo(xenos::TextureFormat(key.format));
        const xenos::TextureLayout& layout = texture.layout;
        const uint32_t log2Bpb = std::countr_zero(format.bytesPerBlock);

        texture.version = Version(texture);
        m_sharedMemory->RequestRange(upload, layout.baseAddress, layout.baseBytes);
        if (layout.mipBytes)
            m_sharedMemory->RequestRange(upload, layout.mipAddress, layout.mipBytes);
        if (afterLoadRequest)
        {
            afterLoadRequest(layout.baseAddress, layout.baseBytes);
            if (layout.mipBytes)
                afterLoadRequest(layout.mipAddress, layout.mipBytes);
        }

        // Staging buffer laid out as the texture's copyable footprints (subresource = level + slice * levels).
        D3D12_RESOURCE_DESC description = texture.resource->GetDesc();
        const uint32_t subresources = layout.levels * layout.slices;
        m_footprints.resize(subresources);
        UINT64 totalSize = 0;
        m_device->GetCopyableFootprints(&description, 0, subresources, 0, m_footprints.data(), nullptr, nullptr, &totalSize);
        if (totalSize > m_stagingSize)
        {
            if (m_staging)
                m_retiredStaging.push_back(std::move(m_staging));
            m_stagingSize = std::max<uint64_t>((totalSize + 0xFFFFF) & ~uint64_t(0xFFFFF), 16ull << 20);
            m_staging = CreateBuffer(m_device, m_stagingSize, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            m_stagingState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        }

        D3D12_RESOURCE_BARRIER barriers[2];
        uint32_t barrierCount = 0;
        if (m_stagingState != D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
        {
            barriers[barrierCount++] = TransitionBarrier(m_staging.Get(), m_stagingState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_stagingState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        }
        if (barrierCount)
            list->ResourceBarrier(barrierCount, barriers);
        m_sharedMemory->Transition(list, SharedMemory::kReadState);

        if (key.scale > 1)
        {
            // From the scaled resolve copies: one level, one slice, 4 or 8 bytes per texel.
            m_scaledResolves->TransitionPageTable(list, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_scaledResolves->TransitionPool(list, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            const xenos::TextureLevel& guest = layout.level[0];
            if (key.partly)
            {
                // Which pages have a current scaled copy, a bit each, for the shader.
                std::vector<uint32_t> bits;
                const uint32_t current = m_scaledResolves->CurrentPages(layout.baseAddress, layout.baseBytes, log2Bpb, &bits);
                static std::unordered_set<uint32_t> reported;
                if (reported.size() < 64 && reported.insert(key.base).second)
                    LOG_INFO("GPU: the %ux%u texture at %08X, which resolves wrote %u of %u pages of, loaded at the resolution scale", key.width,
                        key.height, key.base, current, (layout.baseBytes + 4095) >> 12);
                const auto allocation = upload.Allocate(bits.size() * 4, 16);
                memcpy(allocation.cpu, bits.data(), bits.size() * 4);
                list->SetComputeRootSignature(m_partlyScaledUntileRootSignature.Get());
                list->SetPipelineState(m_partlyScaledUntilePipeline.Get());
                list->SetComputeRootShaderResourceView(1, m_scaledResolves->PageTableAddress());
                list->SetComputeRootShaderResourceView(2, m_scaledResolves->PoolAddress());
                list->SetComputeRootShaderResourceView(3, m_sharedMemory->GpuAddress());
                list->SetComputeRootShaderResourceView(4, allocation.gpu);
                list->SetComputeRootUnorderedAccessView(5, m_staging->GetGPUVirtualAddress());
            }
            else
            {
                list->SetComputeRootSignature(m_scaledUntileRootSignature.Get());
                list->SetPipelineState(m_scaledUntilePipeline.Get());
                list->SetComputeRootShaderResourceView(1, m_scaledResolves->PageTableAddress());
                list->SetComputeRootShaderResourceView(2, m_scaledResolves->PoolAddress());
                list->SetComputeRootUnorderedAccessView(3, m_staging->GetGPUVirtualAddress());
            }
            UntileConstants constants{};
            constants.base = guest.address;
            constants.pitch = guest.pitchBlocks;
            constants.width = guest.widthBlocks;
            constants.height = guest.heightBlocks;
            constants.log2Bpb = log2Bpb;
            constants.endian = key.endian;
            constants.tiled = 1;
            constants.destRowPitch = m_footprints[0].Footprint.RowPitch;
            constants.offsetX = guest.offsetX;
            constants.offsetY = guest.offsetY;
            constants.conversion = format.conversion;
            constants.destOffset = uint32_t(m_footprints[0].Offset);
            constants.scale = key.scale;
            constants.firstPage = layout.baseAddress >> ScaledResolves::kPageShift;
            list->SetComputeRoot32BitConstants(0, sizeof(constants) / 4, &constants, 0);
            list->Dispatch((guest.widthBlocks * key.scale + 7) / 8, (guest.heightBlocks * key.scale + 7) / 8, 1);
        }
        else
        {
        list->SetComputeRootSignature(m_untileRootSignature.Get());
        list->SetPipelineState(m_untilePipeline.Get());
        list->SetComputeRootShaderResourceView(1, m_sharedMemory->GpuAddress());
        list->SetComputeRootUnorderedAccessView(2, m_staging->GetGPUVirtualAddress());
        for (uint32_t slice = 0; slice < layout.slices; slice++)
        {
            for (uint32_t level = 0; level < layout.levels; level++)
            {
                const xenos::TextureLevel& guest = layout.level[level];
                const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint = m_footprints[level + slice * layout.levels];
                UntileConstants constants{};
                constants.base = guest.address + slice * guest.sliceBytes;
                constants.pitch = guest.pitchBlocks;
                constants.width = guest.widthBlocks;
                constants.height = guest.heightBlocks;
                constants.log2Bpb = log2Bpb;
                constants.endian = key.endian;
                constants.tiled = key.tiled;
                constants.destRowPitch = footprint.Footprint.RowPitch;
                constants.offsetX = guest.offsetX;
                constants.offsetY = guest.offsetY;
                constants.linearRowBytes = guest.rowBytes;
                constants.conversion = format.conversion;
                constants.destOffset = uint32_t(footprint.Offset);
                list->SetComputeRoot32BitConstants(0, sizeof(constants) / 4, &constants, 0);
                const uint32_t threadsX = log2Bpb < 2 ? (guest.widthBlocks + (4 >> log2Bpb) - 1) / (4 >> log2Bpb) : guest.widthBlocks;
                list->Dispatch((threadsX + 7) / 8, (guest.heightBlocks + 7) / 8, 1);
            }
        }
        }

        barrierCount = 0;
        barriers[barrierCount++] = TransitionBarrier(m_staging.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        m_stagingState = D3D12_RESOURCE_STATE_COPY_SOURCE;
        if (texture.state != D3D12_RESOURCE_STATE_COPY_DEST)
            barriers[barrierCount++] = TransitionBarrier(texture.resource.Get(), texture.state, D3D12_RESOURCE_STATE_COPY_DEST);
        list->ResourceBarrier(barrierCount, barriers);
        for (uint32_t subresource = 0; subresource < subresources; subresource++)
        {
            D3D12_TEXTURE_COPY_LOCATION destination{ texture.resource.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX };
            destination.SubresourceIndex = subresource;
            D3D12_TEXTURE_COPY_LOCATION source{ m_staging.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT };
            source.PlacedFootprint = m_footprints[subresource];
            list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
        }
        const D3D12_RESOURCE_STATES readState =
            D3D12_RESOURCE_STATES(D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        barriers[0] = TransitionBarrier(texture.resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST, readState);
        list->ResourceBarrier(1, barriers);
        texture.state = readState;
        loads++;
        profile::Count(profile::Counter::kTextureLoads);
    }

    uint64_t TextureCache::Version(const Texture& texture)
    {
        const xenos::TextureLayout& layout = texture.layout;
        return watch::RangeVersion(layout.baseAddress, layout.baseBytes) + (layout.mipBytes ? watch::RangeVersion(layout.mipAddress, layout.mipBytes) : 0);
    }

    TextureCache::Texture* TextureCache::Acquire(ID3D12GraphicsCommandList* list, UploadAllocator& upload, const xenos::TextureFetch& fetch,
        uint32_t shaderDimension, uint32_t* scale, bool partlyScaled)
    {
        if (scale)
            *scale = 1;
        // 2D (1D as 2D) and cube textures, viewed as the shader declares them (no 3D or stacked yet).
        const uint32_t dimension = fetch.Dimension();
        const bool cube = dimension == 3;
        if (fetch.Type() == 2 && dimension == 2)
        {
            static std::unordered_set<uint32_t> reported;
            if (reported.insert(fetch.BaseAddress()).second)
                LOG_WARN("GPU: %s texture %ux%ux%u, format %u, %s, pitch %u, endian %u, mips %u-%u at %08X, base %08X (bound as null)",
                    fetch.Stacked() ? "stacked" : "3D", fetch.Width(), fetch.Height(), fetch.Depth(), uint32_t(fetch.Format()),
                    fetch.Tiled() ? "tiled" : "linear", fetch.Pitch(), fetch.Endian(), fetch.MipMinLevel(), fetch.MipMaxLevel(), fetch.MipAddress(),
                    fetch.BaseAddress());
        }
        if (fetch.Type() != 2 || dimension == 2 || shaderDimension == 2 || cube != (shaderDimension == 3))
        {
            static bool reported[4][4];
            if (fetch.Type() == 2 && (cube || shaderDimension == 3 || shaderDimension == 2) && dimension != 2 && !reported[dimension][shaderDimension & 3])
            {
                reported[dimension][shaderDimension & 3] = true;
                LOG_WARN("GPU: texture at %08X has dimension %u but is sampled as dimension %u (bound as null)", fetch.BaseAddress(), dimension,
                    shaderDimension);
            }
            return nullptr;
        }
        const xenos::FormatInfo& format = xenos::GetFormatInfo(fetch.Format());
        if (!format.bytesPerBlock)
        {
            static bool reported[64];
            if (!reported[uint32_t(fetch.Format())])
            {
                reported[uint32_t(fetch.Format())] = true;
                LOG_WARN("GPU: texture format %u not supported", uint32_t(fetch.Format()));
            }
            return nullptr;
        }

        Key key{};
        key.scale = 1;
        key.base = fetch.BaseAddress();
        key.format = uint32_t(fetch.Format());
        key.endian = fetch.Endian();
        key.tiled = fetch.Tiled();
        key.pitch = fetch.Pitch();
        key.width = fetch.Width();
        key.height = fetch.Height();
        key.dimension = cube ? 3 : 1;
        key.packed = fetch.PackedMips();
        // Mips (when there's a mip address), up to the maximum level the fetch allows.
        key.levels = 1;
        if (fetch.MipAddress() && fetch.MipMaxLevel())
        {
            const uint32_t sizeLevels = 32 - std::countl_zero(std::max(key.width, key.height));
            key.levels = std::min({ fetch.MipMaxLevel() + 1, sizeLevels, xenos::TextureLayout::kMaxLevels });
            key.mipAddress = fetch.MipAddress();
        }
        // Resolution scaling: a texture resolves wrote (a render target sampled later, the front buffer) loads from the
        // scaled copies when every page of it has a current one with texels of its size.
        const uint32_t resolutionScale = m_scaledResolves->Scale();
        if (resolutionScale > 1 && key.levels == 1 && key.tiled && !cube && format.blockWidth == 1 && format.blockHeight == 1 &&
            (format.bytesPerBlock == 4 || format.bytesPerBlock == 8))
        {
            const xenos::TextureLayout layout =
                xenos::GetTextureLayout(format, key.base, 0, key.width, key.height, key.pitch, true, false, 1, 1);
            const uint32_t log2Bpb = uint32_t(std::countr_zero(format.bytesPerBlock));
            if (m_scaledResolves->Covers(layout.baseAddress, layout.baseBytes, log2Bpb))
                key.scale = resolutionScale;
            else if (partlyScaled && m_scaledResolves->CurrentPages(layout.baseAddress, layout.baseBytes, log2Bpb))
            {
                key.scale = resolutionScale;
                key.partly = 1;
            }
        }
        if (scale)
            *scale = key.scale;

        auto it = m_textures.find(key);
        Texture* texture = it != m_textures.end() ? it->second.get() : CreateTexture(key);
        if (!texture)
            return nullptr;
        // (When verifying the watch, requesting the range checks the pages and bumps stale ones' versions.)
        if (watch::Verifying() && texture->version != UINT64_MAX)
        {
            m_sharedMemory->RequestRange(upload, texture->layout.baseAddress, texture->layout.baseBytes);
            if (texture->layout.mipBytes)
                m_sharedMemory->RequestRange(upload, texture->layout.mipAddress, texture->layout.mipBytes);
        }
        if (texture->version == UINT64_MAX || Version(*texture) != texture->version)
            Load(list, upload, *texture);
        return texture;
    }

    uint32_t TextureCache::GetSrv(ID3D12GraphicsCommandList* list, UploadAllocator& upload, const xenos::TextureFetch& fetch, uint32_t shaderDimension,
        uint32_t* scale)
    {
        Texture* texture = Acquire(list, upload, fetch, shaderDimension, scale);
        if (!texture)
            return NullSrv(shaderDimension);
        return CreateView(texture->resource.Get(), texture->key, fetch, texture->key.dimension == 3, texture->srvs);
    }

    D3D12_SHADER_RESOURCE_VIEW_DESC TextureCache::ViewDescription(const Key& key, const xenos::TextureFetch& fetch, bool cube, uint32_t levels,
        uint32_t& viewKey)
    {
        const xenos::FormatInfo& format = xenos::GetFormatInfo(xenos::TextureFormat(key.format));
        // Signed components (the fetch's sign modes) read through the format's SNORM view: e.g. DOA4's water normal maps,
        // k_8_8 centered on 0x40, +0.5 signed. That needs the format's components all signed and a SNORM format; other
        // modes (biased, gamma) and mixes read unsigned.
        uint32_t signs[4] = {}, present = 0, signedCount = 0;
        for (uint32_t i = 0; i < 4; i++)
        {
            if (format.channels[i] >= 4)
                continue;
            signs[present] = fetch.Sign(i);
            signedCount += signs[present] == 1;
            present++;
        }
        const bool snorm = signedCount == present && present && format.snormFormat;
        // (Float formats are signed anyway, whatever their sign modes say.)
        const DXGI_FORMAT host = DXGI_FORMAT(format.dxgiFormat);
        const bool floating = host == DXGI_FORMAT_R16_FLOAT || host == DXGI_FORMAT_R16G16_FLOAT || host == DXGI_FORMAT_R16G16B16A16_FLOAT ||
            host == DXGI_FORMAT_R32_FLOAT || host == DXGI_FORMAT_R32G32_FLOAT || host == DXGI_FORMAT_R32G32B32A32_FLOAT;
        if (!snorm && !floating && std::any_of(signs, signs + present, [](uint32_t sign) { return sign != 0; }))
        {
            static std::unordered_set<uint32_t> reported;
            const uint32_t pattern = uint32_t(fetch.Format()) | (((fetch.d[0] >> 2) & 0xFF) << 8);
            if (reported.insert(pattern).second)
                LOG_WARN("GPU: texture format %u with sign modes %u %u %u %u read unsigned (at %08X)", uint32_t(fetch.Format()), fetch.Sign(0),
                    fetch.Sign(1), fetch.Sign(2), fetch.Sign(3), fetch.BaseAddress());
        }

        // (Not applied: the fetch's exponent adjustment, a power of two the results are scaled by. DOA4's are 0.)
        if (fetch.ExpAdjust() != 0)
        {
            static std::unordered_set<uint32_t> reported;
            if (reported.insert(uint32_t(fetch.Format()) | (uint32_t(fetch.ExpAdjust() & 0x3F) << 8)).second)
                LOG_WARN("GPU: texture format %u with exponent adjustment %d read without it (at %08X)", uint32_t(fetch.Format()),
                    fetch.ExpAdjust(), fetch.BaseAddress());
        }

        const uint32_t swizzle = fetch.Swizzle();
        viewKey = swizzle | (snorm ? 1u << 12 : 0u);
        uint32_t mapping[4];
        for (uint32_t i = 0; i < 4; i++)
        {
            const uint32_t select = (swizzle >> (i * 3)) & 7;
            mapping[i] = select < 4 ? format.channels[select] : select == 5 ? 5 : 4;
        }
        D3D12_SHADER_RESOURCE_VIEW_DESC description{};
        description.Format = DXGI_FORMAT(snorm ? format.snormFormat : format.dxgiFormat);
        description.ViewDimension = cube ? D3D12_SRV_DIMENSION_TEXTURECUBE : D3D12_SRV_DIMENSION_TEXTURE2D;
        description.Shader4ComponentMapping = D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(mapping[0], mapping[1], mapping[2], mapping[3]);
        if (cube)
            description.TextureCube.MipLevels = levels;
        else
            description.Texture2D.MipLevels = levels;
        return description;
    }

    uint32_t TextureCache::CreateView(ID3D12Resource* resource, const Key& key, const xenos::TextureFetch& fetch, bool cube,
        std::unordered_map<uint32_t, uint32_t>& views)
    {
        uint32_t viewKey = 0;
        const D3D12_SHADER_RESOURCE_VIEW_DESC description = ViewDescription(key, fetch, cube, resource->GetDesc().MipLevels, viewKey);
        auto srv = views.find(viewKey);
        if (srv != views.end())
            return srv->second;
        const uint32_t index = m_views->AllocatePersistent(1);
        m_device->CreateShaderResourceView(resource, &description, m_views->Cpu(index));
        views[viewKey] = index;
        return index;
    }

    void TextureCache::DropScaled()
    {
        for (auto it = m_textures.begin(); it != m_textures.end();)
        {
            if (it->first.scale > 1)
            {
                for (const auto& [swizzle, srv] : it->second->srvs)
                    m_views->FreePersistent(srv);
                it = m_textures.erase(it);
            }
            else
                ++it;
        }
    }

    size_t TextureCache::DerivedKeyHash::operator()(const DerivedKey& key) const
    {
        return KeyHash()(key.source) ^ (KeyHash()(key.palette) * 31) ^
            ((size_t(key.kind) | size_t(key.factor) << 8 | size_t(key.view) << 16 | size_t(key.wrap) << 48) * 0x9E3779B97F4A7C15ull);
    }

    ComPtr<ID3D12RootSignature> TextureCache::CreateDeriveRootSignature(ID3D12Device* device)
    {
        D3D12_DESCRIPTOR_RANGE ranges[2]{};
        ranges[0] = { D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 0, 0 };
        ranges[1] = { D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, 2 };
        D3D12_ROOT_PARAMETER parameters[2]{};
        parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        parameters[0].Constants = { 0, 0, sizeof(DeriveConstants) / 4 };
        parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        parameters[1].DescriptorTable = { 2, ranges };
        D3D12_ROOT_SIGNATURE_DESC description{ 2, parameters, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
        ComPtr<ID3DBlob> blob, error;
        ComPtr<ID3D12RootSignature> rootSignature;
        if (FAILED(D3D12SerializeRootSignature(&description, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error)) ||
            FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&rootSignature))))
        {
            LOG_ERROR("D3D12: can't create the derived textures' root signature");
            return nullptr;
        }
        return rootSignature;
    }

    ComPtr<ID3D12PipelineState> TextureCache::CreateDerivePipeline(ID3D12Device* device, ID3D12RootSignature* rootSignature, Derived kind)
    {
        const bool field = kind == Derived::kDistanceField;
        auto shader = CompileShader(field ? kDistanceFieldShader : kUpscaleShader, "main", "cs_5_1", field ? "distance field" : "upscale");
        if (!shader)
            return nullptr;
        D3D12_COMPUTE_PIPELINE_STATE_DESC description{};
        description.pRootSignature = rootSignature;
        description.CS = { shader->GetBufferPointer(), shader->GetBufferSize() };
        ComPtr<ID3D12PipelineState> pipeline;
        if (FAILED(device->CreateComputePipelineState(&description, IID_PPV_ARGS(&pipeline))))
        {
            LOG_ERROR("D3D12: can't create the %s pipeline", field ? "distance field" : "upscale");
            return nullptr;
        }
        return pipeline;
    }

    void TextureCache::DropUpscaled()
    {
        for (auto it = m_derived.begin(); it != m_derived.end();)
        {
            if (it->first.kind != uint32_t(Derived::kDistanceField))
            {
                Retire(*it->second);
                it = m_derived.erase(it);
            }
            else
                ++it;
        }
    }

    bool TextureCache::SharpEdged(const Texture& texture, float& sharpShare)
    {
        // The atlas's coverage as guest memory holds it (the game loads its atlases from disc, so the CPU's copy is current).
        const Key& key = texture.key;
        const xenos::TextureLevel& level = texture.layout.level[0];
        static const uint32_t kFlips[4] = { 0, 1, 3, 2 }; // the byte address bits each endian mode swaps
        const uint32_t flip = kFlips[key.endian & 3];
        const uint8_t* memory = guest::ToHost(guest::PhysicalToGuest(level.address));
        const int32_t width = int32_t(key.width), height = int32_t(key.height);
        std::vector<uint8_t> coverage(size_t(width) * height);
        for (int32_t y = 0; y < height; y++)
        {
            for (int32_t x = 0; x < width; x++)
            {
                const uint32_t sx = uint32_t(x) + level.offsetX, sy = uint32_t(y) + level.offsetY;
                const uint32_t offset = key.tiled ? xenos::TiledOffset2D(sx, sy, level.pitchBlocks, 1) : sy * level.rowBytes + sx;
                coverage[size_t(y) * width + x] = memory[offset ^ flip];
            }
        }
        // Glyphs' edges go from uncovered to covered within a texel or two (antialiased); a glow's or a gradient's over many.
        // An edge texel (between a tenth and nine tenths) is sharp when both a covered and an uncovered one are within two.
        uint32_t edges = 0, sharp = 0, covered = 0;
        for (int32_t y = 0; y < height; y++)
        {
            for (int32_t x = 0; x < width; x++)
            {
                const uint8_t value = coverage[size_t(y) * width + x];
                covered += value > 229;
                if (value < 26 || value > 229)
                    continue;
                edges++;
                bool high = false, low = false;
                for (int32_t j = std::max(y - 2, 0); j <= std::min(y + 2, height - 1); j++)
                {
                    for (int32_t i = std::max(x - 2, 0); i <= std::min(x + 2, width - 1); i++)
                    {
                        const uint8_t neighbor = coverage[size_t(j) * width + i];
                        high |= neighbor > 229;
                        low |= neighbor < 26;
                    }
                }
                sharp += high && low;
            }
        }
        sharpShare = edges ? float(sharp) / float(edges) : 0.0f;
        return covered && edges && sharpShare >= 0.8f;
    }

    uint32_t TextureCache::GetDerivedSrv(ID3D12GraphicsCommandList* list, UploadAllocator& upload, Derived kind, const xenos::TextureFetch& fetch,
        const xenos::TextureFetch* palette, uint32_t factor)
    {
        // 2D textures of one level, read unsigned, of the formats the kind takes: coverage atlases and indices k_8, color
        // art k_8_8_8_8, and palettes of one row of 256 k_8_8_8_8 texels.
        const auto plain = [](const xenos::TextureFetch& f, xenos::TextureFormat format) {
            return f.Type() == 2 && f.Dimension() == 1 && f.Format() == format && !(f.MipAddress() && f.MipMaxLevel()) && f.ExpAdjust() == 0 &&
                f.Sign(0) == 0 && f.Sign(1) == 0 && f.Sign(2) == 0 && f.Sign(3) == 0;
        };
        const bool upscaled = kind != Derived::kDistanceField;
        if (!plain(fetch, kind == Derived::kUpscaled ? xenos::TextureFormat::k_8_8_8_8 : xenos::TextureFormat::k_8))
            return UINT32_MAX;
        if (kind == Derived::kPaletted &&
            (!palette || !plain(*palette, xenos::TextureFormat::k_8_8_8_8) || palette->Width() != 256 || palette->Height() != 1))
            return UINT32_MAX;
        // Color art that resolves wrote, all of it or only some of its pages (a target's corner, as DOA4's mode select draws
        // its icons into one): at the resolution scale already, from the scaled copies (guest memory where they aren't
        // current), and not upscaled. All of it is as the game draws it; some, loaded partly scaled.
        if (kind == Derived::kUpscaled)
        {
            uint32_t resolved = 1;
            Texture* texture = Acquire(list, upload, fetch, 1, &resolved, true);
            if (texture && resolved > 1)
                return texture->key.partly ? CreateView(texture->resource.Get(), texture->key, fetch, false, texture->srvs) : UINT32_MAX;
        }
        uint32_t scale = 1;
        Texture* source = Acquire(list, upload, fetch, 1, &scale);
        if (!source || scale != 1 || source->key.levels != 1)
            return UINT32_MAX;
        Texture* paletteTexture = nullptr;
        if (kind == Derived::kPaletted)
        {
            paletteTexture = Acquire(list, upload, *palette, 1, &scale);
            if (!paletteTexture || scale != 1 || paletteTexture->key.levels != 1)
                return UINT32_MAX;
        }
        // A distance field is kDistanceFieldFactor times its atlas. Upscaled art twice `factor` (the resolution scale: 2D is
        // often drawn larger than its texels, DOA4's menus up to 1.5 times even at 1x, in their 720x480 space, and an
        // upscale only as large as the scale is magnified again) where that's at most kMaxUpscaledTexels, else as many
        // times as that allows but at least `factor`, and never larger than kMaxUpscaledSize in either direction.
        const uint32_t largest = std::max(source->key.width, source->key.height);
        if (upscaled)
        {
            const uint32_t fits = uint32_t(std::sqrt(double(kMaxUpscaledTexels) / (double(source->key.width) * source->key.height)));
            factor = std::min(std::max(factor, std::min(2 * factor, fits)), kMaxUpscaledSize / largest);
        }
        else
            factor = kDistanceFieldFactor;
        if (factor < 2 || largest * factor > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION)
            return UINT32_MAX;

        DerivedKey derivedKey;
        derivedKey.source = source->key;
        derivedKey.palette = paletteTexture ? paletteTexture->key : Key{};
        derivedKey.kind = uint32_t(kind);
        derivedKey.factor = factor;
        derivedKey.view = kind == Derived::kUpscaled ? fetch.Swizzle() : kind == Derived::kPaletted ? palette->Swizzle() : 0;
        derivedKey.wrap = (fetch.ClampX() == 0 ? 1u : 0u) | (fetch.ClampY() == 0 ? 2u : 0u);
        std::unique_ptr<DerivedTexture>& entry = m_derived[derivedKey];
        if (!entry)
        {
            entry = std::make_unique<DerivedTexture>();
            entry->width = source->key.width * factor;
            entry->height = source->key.height * factor;
        }
        DerivedTexture& derived = *entry;
        derived.lastUsed = m_frameNumber;
        if (derived.restUntil > m_frameNumber)
            return UINT32_MAX;
        const uint64_t paletteVersion = paletteTexture ? paletteTexture->version : 0;
        if (derived.sourceVersion != source->version || derived.paletteVersion != paletteVersion)
        {
            // Made (again) from the textures as they are now, unless that's too often to be worth it: art that changes
            // nearly every frame is drawn as the game draws it for a while.
            derived.sourceVersion = source->version;
            derived.paletteVersion = paletteVersion;
            if (m_frameNumber - derived.windowStart >= kRemakeWindow)
            {
                derived.windowStart = m_frameNumber;
                derived.makes = 0;
            }
            if (++derived.makes > kRemakeLimit)
            {
                derived.restUntil = m_frameNumber + kRemakeRest;
                derived.makes = 0;
                derived.sourceVersion = UINT64_MAX; // made again when it's next used, after the rest
                LOG_INFO("GPU: the %ux%u texture at %08X changed in more than %u of %u frames: drawn as the game draws it for %u", source->key.width,
                    source->key.height, source->key.base, kRemakeLimit, kRemakeWindow, kRemakeRest);
                return UINT32_MAX;
            }
            const auto start = std::chrono::steady_clock::now();
            // A coverage atlas: whether its edges are sharp, from guest memory.
            float sharpShare = 0.0f;
            derived.rejected = !upscaled && !SharpEdged(*source, sharpShare);
            if (derived.rejected)
            {
                LOG_INFO("GPU: the %ux%u coverage atlas at %08X isn't sharp-edged (%.0f%% of its edge texels near both covered and "
                         "uncovered ones): drawn as the game draws it",
                    source->key.width, source->key.height, source->key.base, sharpShare * 100.0f);
                Retire(derived);
                return UINT32_MAX;
            }
            if (!derived.resource)
            {
                D3D12_RESOURCE_DESC description{};
                description.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
                description.Width = derived.width;
                description.Height = derived.height;
                description.DepthOrArraySize = 1;
                description.MipLevels = 1;
                description.Format = upscaled ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_R8_UNORM;
                description.SampleDesc.Count = 1;
                description.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
                D3D12_HEAP_PROPERTIES heap{ D3D12_HEAP_TYPE_DEFAULT };
                if (FAILED(m_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                        nullptr, IID_PPV_ARGS(&derived.resource))))
                {
                    LOG_WARN("GPU: can't create a %ux%u texture for sharper 2D", derived.width, derived.height);
                    derived.sourceVersion = UINT64_MAX;
                    return UINT32_MAX;
                }
                derived.state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                derived.bytes = uint64_t(derived.width) * derived.height * (upscaled ? 4 : 1);
                m_derivedBytes += derived.bytes;
            }
            const size_t timed = m_timings[m_slot].size();
            if (!MakeDerived(list, kind, derived, *source, paletteTexture, fetch, palette))
            {
                derived.sourceVersion = UINT64_MAX; // again at the next draw
                return UINT32_MAX;
            }
            char what[192];
            if (!upscaled)
                snprintf(what, sizeof(what), "a %ux%u distance field of the %ux%u coverage atlas at %08X (%.0f%% of its edge texels sharp)",
                    derived.width, derived.height, source->key.width, source->key.height, source->key.base, sharpShare * 100.0f);
            else if (paletteTexture)
                snprintf(what, sizeof(what), "the %ux%u paletted art at %08X (palette at %08X) upscaled %u times", source->key.width,
                    source->key.height, source->key.base, paletteTexture->key.base, factor);
            else
                snprintf(what, sizeof(what), "the %ux%u color art at %08X upscaled %u times", source->key.width, source->key.height,
                    source->key.base, factor);
            const double recordMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            if (m_timings[m_slot].size() > timed)
                m_timings[m_slot].back() = Timing{ what, recordMs };
            else
                LogDerived(what, recordMs, -1.0);
        }
        if (derived.rejected)
            return UINT32_MAX;
        if (!upscaled)
            return CreateView(derived.resource.Get(), source->key, fetch, false, derived.srvs);
        // Upscaled art holds its fetch's view of it already.
        if (const auto srv = derived.srvs.find(0); srv != derived.srvs.end())
            return srv->second;
        D3D12_SHADER_RESOURCE_VIEW_DESC description{};
        description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        description.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        description.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        description.Texture2D.MipLevels = 1;
        const uint32_t index = m_views->AllocatePersistent(1);
        m_device->CreateShaderResourceView(derived.resource.Get(), &description, m_views->Cpu(index));
        derived.srvs[0] = index;
        return index;
    }

    bool TextureCache::MakeDerived(ID3D12GraphicsCommandList* list, Derived kind, DerivedTexture& derived, const Texture& source, const Texture* palette,
        const xenos::TextureFetch& fetch, const xenos::TextureFetch* paletteFetch)
    {
        const uint32_t table = m_views->AllocateTransient(3);
        if (table == UINT32_MAX)
            return false;
        if (beforeLoad)
            beforeLoad();
        // The source: color art as its fetch views it (blended as the draw sees it), coverage and indices as their texels
        // are (in red); the palette as its fetch views it, or nothing; the destination.
        uint32_t viewKey = 0;
        D3D12_SHADER_RESOURCE_VIEW_DESC view{};
        if (kind == Derived::kUpscaled)
            view = ViewDescription(source.key, fetch, false, 1, viewKey);
        else
        {
            view.Format = DXGI_FORMAT(xenos::GetFormatInfo(xenos::TextureFormat(source.key.format)).dxgiFormat);
            view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            view.Texture2D.MipLevels = 1;
        }
        m_device->CreateShaderResourceView(source.resource.Get(), &view, m_views->Cpu(table));
        if (palette && paletteFetch)
        {
            view = ViewDescription(palette->key, *paletteFetch, false, 1, viewKey);
            m_device->CreateShaderResourceView(palette->resource.Get(), &view, m_views->Cpu(table + 1));
        }
        else
        {
            view = {};
            view.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            view.Texture2D.MipLevels = 1;
            m_device->CreateShaderResourceView(nullptr, &view, m_views->Cpu(table + 1));
        }
        D3D12_UNORDERED_ACCESS_VIEW_DESC destination{};
        destination.Format = derived.resource->GetDesc().Format;
        destination.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        m_device->CreateUnorderedAccessView(derived.resource.Get(), nullptr, &destination, m_views->Cpu(table + 2));

        if (derived.state != D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
        {
            const D3D12_RESOURCE_BARRIER barrier = TransitionBarrier(derived.resource.Get(), derived.state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            list->ResourceBarrier(1, &barrier);
            derived.state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        }
        DeriveConstants constants{};
        constants.width = source.key.width;
        constants.height = source.key.height;
        constants.factor = derived.width / source.key.width;
        constants.spread = kDistanceFieldSpread;
        constants.wrapX = fetch.ClampX() == 0;
        constants.wrapY = fetch.ClampY() == 0;
        constants.paletted = kind == Derived::kPaletted;
        constants.paletteWidth = palette ? palette->key.width : 0;
        list->SetComputeRootSignature(m_deriveRootSignature.Get());
        list->SetPipelineState(kind == Derived::kDistanceField ? m_distanceFieldPipeline.Get() : m_upscalePipeline.Get());
        list->SetComputeRoot32BitConstants(0, sizeof(constants) / 4, &constants, 0);
        list->SetComputeRootDescriptorTable(1, m_views->Gpu(table));
        // Timed, while this frame has timestamps left (MakeDerived's caller fills in what it was).
        const uint32_t timed = uint32_t(m_timings[m_slot].size());
        const bool timing = m_timingQueries && timed < kTimedPerFrame;
        if (timing)
        {
            list->EndQuery(m_timingQueries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, (m_slot * kTimedPerFrame + timed) * 2);
            m_timings[m_slot].emplace_back();
        }
        list->Dispatch((derived.width + 7) / 8, (derived.height + 7) / 8, 1);
        if (timing)
            list->EndQuery(m_timingQueries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, (m_slot * kTimedPerFrame + timed) * 2 + 1);
        const D3D12_RESOURCE_STATES readState =
            D3D12_RESOURCE_STATES(D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        const D3D12_RESOURCE_BARRIER barrier = TransitionBarrier(derived.resource.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, readState);
        list->ResourceBarrier(1, &barrier);
        derived.state = readState;
        return true;
    }

    void TextureCache::Retire(DerivedTexture& derived)
    {
        Retired retired;
        retired.resource = std::move(derived.resource);
        for (const auto& [swizzle, srv] : derived.srvs)
            retired.srvs.push_back(srv);
        retired.frame = m_frameNumber;
        derived.srvs.clear();
        m_derivedBytes -= derived.bytes;
        derived.bytes = 0;
        if (retired.resource || !retired.srvs.empty())
            m_retired.push_back(std::move(retired));
    }

    void TextureCache::InitializeTimings(uint64_t frequency)
    {
        D3D12_QUERY_HEAP_DESC queries{ D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2 * kTimedPerFrame * kFramesInFlight, 0 };
        if (!frequency || FAILED(m_device->CreateQueryHeap(&queries, IID_PPV_ARGS(&m_timingQueries))) ||
            !(m_timingReadback = CreateBuffer(m_device, 16 * kTimedPerFrame * kFramesInFlight, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST)))
        {
            m_timingQueries.Reset();
            return;
        }
        m_timingFrequency = frequency;
    }

    void TextureCache::EndFrame(ID3D12GraphicsCommandList* list)
    {
        const uint32_t count = uint32_t(m_timings[m_slot].size());
        if (count)
            list->ResolveQueryData(m_timingQueries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, m_slot * kTimedPerFrame * 2, count * 2, m_timingReadback.Get(),
                uint64_t(m_slot) * kTimedPerFrame * 16);
    }

    void TextureCache::LogDerived(const std::string& what, double recordMs, double gpuMs)
    {
        if (m_derivedLogged >= 100)
            return;
        m_derivedLogged++;
        char gpu[48] = "";
        if (gpuMs >= 0.0)
            snprintf(gpu, sizeof(gpu), "%.2f ms of GPU time, ", gpuMs);
        LOG_INFO("GPU: made %s (%s%.2f ms checking and recording)%s", what.c_str(), gpu, recordMs,
            m_derivedLogged == 100 ? "; later ones aren't logged" : "");
    }

    void TextureCache::BeginFrame(uint64_t frame, uint32_t slot)
    {
        m_frameNumber = frame;
        // The GPU time of what this slot's last frame made.
        std::vector<Timing>& timings = m_timings[slot];
        if (!timings.empty())
        {
            const D3D12_RANGE range{ size_t(slot) * kTimedPerFrame * 16, size_t(slot) * kTimedPerFrame * 16 + timings.size() * 16 };
            void* data = nullptr;
            if (SUCCEEDED(m_timingReadback->Map(0, &range, &data)))
            {
                const uint64_t* ticks = reinterpret_cast<const uint64_t*>(static_cast<const uint8_t*>(data) + range.Begin);
                for (size_t i = 0; i < timings.size(); i++)
                    LogDerived(timings[i].what, timings[i].recordMs,
                        ticks[i * 2 + 1] > ticks[i * 2] ? double(ticks[i * 2 + 1] - ticks[i * 2]) * 1000.0 / double(m_timingFrequency) : 0.0);
                const D3D12_RANGE written{ 0, 0 };
                m_timingReadback->Unmap(0, &written);
            }
            timings.clear();
        }
        m_slot = slot;
        // Frees what frames still in flight can't use: dropped before the frame whose end the renderer has waited for.
        for (auto it = m_retired.begin(); it != m_retired.end();)
        {
            if (it->frame + kFramesInFlight <= frame)
            {
                for (const uint32_t srv : it->srvs)
                    m_views->FreePersistent(srv);
                it = m_retired.erase(it);
            }
            else
                ++it;
        }
        // Beyond the budget: the least recently used, but not those this frame or the last used.
        while (m_derivedBytes > derivedBudget)
        {
            auto oldest = m_derived.end();
            for (auto it = m_derived.begin(); it != m_derived.end(); ++it)
            {
                if (it->second->resource && it->second->lastUsed + 1 < frame &&
                    (oldest == m_derived.end() || it->second->lastUsed < oldest->second->lastUsed))
                    oldest = it;
            }
            if (oldest == m_derived.end())
                break;
            Retire(*oldest->second);
            m_derived.erase(oldest);
        }
    }

    uint32_t TextureCache::GetSampler(const xenos::TextureFetch& fetch, const shader::SamplerBinding& binding)
    {
        const uint32_t mag = binding.magFilter == 3 ? fetch.MagFilter() : binding.magFilter;
        const uint32_t min = binding.minFilter == 3 ? fetch.MinFilter() : binding.minFilter;
        const uint32_t mip = binding.mipFilter == 3 ? fetch.MipFilter() : binding.mipFilter;
        const uint32_t aniso = binding.anisoFilter == 7 ? fetch.AnisoFilter() : binding.anisoFilter;

        D3D12_SAMPLER_DESC description{};
        if (aniso > 1)
        {
            description.Filter = D3D12_FILTER_ANISOTROPIC;
            description.MaxAnisotropy = std::min(1u << (aniso - 1), 16u);
        }
        else
        {
            description.Filter = D3D12_ENCODE_BASIC_FILTER(min == 1 ? D3D12_FILTER_TYPE_LINEAR : D3D12_FILTER_TYPE_POINT,
                mag == 1 ? D3D12_FILTER_TYPE_LINEAR : D3D12_FILTER_TYPE_POINT, mip == 1 ? D3D12_FILTER_TYPE_LINEAR : D3D12_FILTER_TYPE_POINT,
                D3D12_FILTER_REDUCTION_TYPE_STANDARD);
            description.MaxAnisotropy = 1;
        }
        description.AddressU = AddressMode(fetch.ClampX());
        description.AddressV = AddressMode(fetch.ClampY());
        description.AddressW = AddressMode(fetch.ClampZ());
        description.MipLODBias = fetch.LodBias();
        description.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
        const float white = fetch.BorderColor() == 1 ? 1.0f : 0.0f;
        description.BorderColor[0] = description.BorderColor[1] = description.BorderColor[2] = white;
        description.BorderColor[3] = fetch.BorderColor() == 0 ? 0.0f : 1.0f;
        description.MinLOD = float(fetch.MipMinLevel());
        description.MaxLOD = mip == 2 ? description.MinLOD : float(std::max(fetch.MipMaxLevel(), fetch.MipMinLevel()));
        // Enhancements: `anisotropy` (2-16) filters linearly minified textures anisotropically (which also makes mip
        // filtering linear); LOD_BIAS=x adds x to every texture's LOD bias (DOA4's stage textures use -1.5).
        static const float lodBias = [] {
            const char* setting = std::getenv(GAME_PREFIX "_LOD_BIAS");
            return setting ? float(std::atof(setting)) : 0.0f;
        }();
        if (anisotropy > description.MaxAnisotropy && min == 1)
        {
            description.Filter = D3D12_FILTER_ANISOTROPIC;
            description.MaxAnisotropy = anisotropy;
        }
        description.MipLODBias += lodBias;
        // DEBUG_MIP_LEVEL=n samples level n (or the last there is) of every texture, to check mip layouts.
        static const int forcedLevel = [] {
            const char* setting = std::getenv(GAME_PREFIX "_DEBUG_MIP_LEVEL");
            return setting ? std::atoi(setting) : -1;
        }();
        if (forcedLevel >= 0)
            description.MinLOD = description.MaxLOD = float(forcedLevel);

        uint64_t hash = 0xCBF29CE484222325ull;
        const uint8_t* bytes = reinterpret_cast<const uint8_t*>(&description);
        for (size_t i = 0; i < sizeof(description); i++)
            hash = (hash ^ bytes[i]) * 0x100000001B3ull;
        auto it = m_samplerSlots.find(hash);
        if (it != m_samplerSlots.end())
            return it->second;
        const uint32_t index = m_samplers->AllocatePersistent(1);
        m_device->CreateSampler(&description, m_samplers->Cpu(index));
        m_samplerSlots[hash] = index;
        return index;
    }
}
