#ifndef ALAMO_DITHER_HLSLI
#define ALAMO_DITHER_HLSLI
// Output dither [port] (the original has none; engine/render render_internal.hpp unorm_dither_step). Before a colour that
// carries more precision than its target is written to a UNORM target, add per-pixel noise of up to 0.45 of a target
// step either way. Rounding then picks the level above or below in proportion to the lost fraction (to within 0.05 of a
// step), so a smooth gradient averages out to its true value instead of breaking into flat bands. An exact target level
// stays exact: its noise stops short of the rounding point by more than the GPU's float -> UNORM rounding slack (at
// +-0.5 some white pixels came out 254), so pure black, white and the HUD are unchanged. `step` is 1 / (2^bits - 1);
// 0 is no dither (float or sRGB targets). Translated shaders carry the same function (engine/shaderxlat ps_epilogue.hpp
// xl_dither, interpreter.cpp).

// PCG hash (Jarzynski & Olano 2020, "Hash Functions for GPU Rendering").
uint DitherHash(uint v) {
    const uint s = v * 747796405u + 2891336453u;
    const uint w = ((s >> ((s >> 28u) + 4u)) ^ s) * 277803737u;
    return (w >> 22u) ^ w;
}

// One noise value per pixel for all three channels (grey noise, no hue shift).
float3 DitherUnorm(float3 c, float2 pixel, float step) {
    const uint2 p = uint2(pixel);
    const float u = float(DitherHash(p.x ^ DitherHash(p.y)) >> 8u) * (1.0 / 16777216.0);  // [0, 1)
    return c + (u - 0.5) * (0.9 * step);
}
#endif
