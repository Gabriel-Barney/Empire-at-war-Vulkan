// alamo_render_particles - #1098: the fade of a weather particle (ALO 0x3D emitters: rain, snow, ash), the CPU reference
// of particles.hlsl VSMain's weather branch.
//
// Retail (StarWarsG.exe FoC x64, the weather draw 0x140168ac0, read in the disassembly [H]):
//   * c = the cube centre, eye - 0x47 (camera distance) x the camera's z axis, kept at +0x210 by the update 0x140165cd0;
//     w = the particle's offset from c, wrapped into the cube (0x1a5b10, half edge = 0x3E / 2);
//   * the drawn position is c + w, but the fade distance is |c - (w - c)| = |2c - w| (the sign as coded): from the cube
//     centre only near the world origin, so a cube away from it draws every particle unfaded;
//   * factor = 0 when distance < 0x3F (fade start); (distance - start) / 0x40 (fade length) while distance < start +
//     length and length != 0; else 1. The fade raises a particle's colour with distance: it is not a far-end fade-out;
//   * blend 1 / 4 (additive) scale R, G, B by the factor; blend 2 / 5 / 7 scale alpha; other blend modes ignore it.
// Shipped data: P_SnowSleet and P_SnowBlizzard fade 0 / 300 (cube 400, 400 ahead); p_rain_med00 and p_rain_of_ash have
// 0 / 0, so they never fade.
// Presentation only: nothing here is read by the simulation.
#pragma once
#include <cmath>
#include <cstdint>

#include "alamo/assets/math.hpp"
#include "alamo/render/particles/particle_data.hpp"

namespace alamo::render::particles {

// |2c - w|: c the cube centre, w the particle's wrapped offset from it.
inline float weather_fade_distance(const assets::Float3& centre, const assets::Float3& wrapped) {
    const float x = 2.0f * centre.x - wrapped.x, y = 2.0f * centre.y - wrapped.y, z = 2.0f * centre.z - wrapped.z;
    return std::sqrt(x * x + y * y + z * z);
}

// 0 below the start, the ramp over [start, start + length), else 1 (length 0: 1 from the start on).
inline float weather_fade_factor(float distance, float start, float length) {
    if (distance < start) return 0.0f;
    if (distance < start + length && length != 0.0f) return (distance - start) / length;
    return 1.0f;
}

inline float weather_fade(const EmitterDef& e, float distance) {
    return weather_fade_factor(distance, e.weather_fade_start, e.weather_fade_length);
}

enum class WeatherFadeChannel : uint8_t { None, Rgb, Alpha };

// The channel the factor scales, by blend mode (0x04).
inline WeatherFadeChannel weather_fade_channel(uint32_t blend_mode) {
    if (blend_mode == 1 || blend_mode == 4) return WeatherFadeChannel::Rgb;
    if (blend_mode == 2 || blend_mode == 5 || blend_mode == 7) return WeatherFadeChannel::Alpha;
    return WeatherFadeChannel::None;
}

}  // namespace alamo::render::particles
