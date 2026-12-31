// alamo_render - minimal PNG writer (no third-party code). Used for test captures
// (logs/render_*.png) and retail A/B capture / diff output.
#pragma once
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace alamo::render {

// Chunk CRCs are CRC-32/IEEE (init / xorout 0xFFFFFFFF, matches alamo::crc32).
uint32_t adler32(std::span<const uint8_t> bytes, uint32_t adler = 1);

// rgba: width*height*4 bytes, top row first. Returns the whole file.
// 8-bit RGBA with stored deflate blocks (BTYPE = 00).
std::vector<uint8_t> encode_png_rgba(uint32_t width, uint32_t height, std::span<const uint8_t> rgba);
bool write_png_rgba(const std::string& path_utf8, uint32_t width, uint32_t height, std::span<const uint8_t> rgba);

// Deterministic compressed 24-bit RGB PNG (color type 2, Sub filter, fixed-Huffman LZ77 deflate with
// stored-block fallback) from width*height*4 RGBA bytes (alpha dropped), top row first.
std::vector<uint8_t> encode_png_rgb_from_rgba(uint32_t width, uint32_t height, std::span<const uint8_t> rgba);
bool write_png_rgb_from_rgba(const std::string& path_utf8, uint32_t width, uint32_t height, std::span<const uint8_t> rgba);

}  // namespace alamo::render
