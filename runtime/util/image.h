#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace util
{
    // A picture in memory: 32-bit BGRA rows, top to bottom, premultiplied (as DecodeImage makes them for blending).
    struct Picture
    {
        uint32_t width = 0, height = 0;
        std::vector<uint8_t> bgra;
    };

    // Decodes an image file held in memory (a PNG, or any format Windows' imaging component reads) into 32-bit BGRA rows,
    // top to bottom, `width` x `height` pixels: scaled to that size if both are given (as premultiplied colors, so that
    // transparent pixels don't bleed into others), else at its own, which they're set to. `premultiplied`: the colors
    // multiplied by alpha (for blending), else straight (as icons have them). False if it can't be decoded. Any thread
    // (COM is initialized for the call if the thread hasn't done it).
    bool DecodeImage(const uint8_t* data, size_t size, uint32_t& width, uint32_t& height, bool premultiplied, std::vector<uint8_t>& bgra);

    // Encodes straight (not premultiplied) 32-bit BGRA rows, top to bottom, as a PNG file with alpha, through Windows'
    // imaging component. False if it can't. Any thread, as DecodeImage.
    bool EncodePng(const uint8_t* bgra, uint32_t width, uint32_t height, std::vector<uint8_t>& png);
}
