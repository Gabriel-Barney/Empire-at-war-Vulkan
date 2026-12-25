// The box filter behind generate_mips(): one mip level from the level above it, in any TextureFormat.
#pragma once
#include <cstdint>

#include "alamo/assets/texture.hpp"

namespace alamo::assets::detail {

// Writes the (max(1, sw >> 1) x max(1, sh >> 1)) level `dst` from the tightly packed level `src`. Each texel is the
// mean of the 2x2 (2x1, 1x2) source texels it covers, per channel. Block-compressed levels are decoded and encoded
// again in the same format, one block at a time.
void downsample_level(TextureFormat format, const std::uint8_t* src, std::uint32_t sw, std::uint32_t sh, std::uint8_t* dst);

}  // namespace alamo::assets::detail
