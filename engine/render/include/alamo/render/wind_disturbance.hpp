// #733 wind disturbance: land objects with the WIND_DISTURBANCE behaviour push the particles of emitters that are
// affected by wind and by wind disturbance (particle chunk 0x31 / 0x44).
//
// Retail (RE on #733, checked against the FoC x64 decompile):
//   * producer, the WIND_DISTURBANCE behaviour 0x6247e0 [H], every frame: speed = |translation of the locomotor's
//     current transform (+0x164) - its previous one (+0x194)| (the last logic frame's move, world units per frame);
//     v = (cos yaw, sin yaw, 0) x speed, yaw = the object's +0x8c in degrees. When speed != 0 it pushes, through
//     0x199940 into the scene's list +0x1c0, the 9-float record {position (+0x78), v, Wind_Disturbance_Radius (+0x448),
//     Wind_Disturbance_Strength (+0x44c), clamp(Wind_Disturbance_Sphere_Alpha (+0x450), -1, 1)}.
//   * the emitter update 0x1640d0 [H]: an emitter with +0x1105 (chunk 0x44, loader 0x15f900) collects the scene's
//     records whose sphere overlaps its bound sphere (0x199a50: |pos - centre| < bound radius + R) into +0x1f8.
//   * consumer, the particle update 0x1676a0 [H]: only with +0x1104 (chunk 0x31, affected by wind) and +0x1105 set.
//     Per record and particle P (the stored position): t = |P - pos| / R; t >= 1 contributes nothing;
//     c = dot(normalize(v), normalize(P - pos)); k = (c + 1) / 2, or -(c + 1) / 2 when alpha <= 0; alpha < k
//     contributes nothing; otherwise w = 1 - 2 |t - 0.5| and Strength x v x w (v not normalised) is added to the
//     step's velocity: position += (velocity + sum) x dt. The sum is not kept in the particle's stored velocity
//     (+0xc), only in the step velocity (+0x18), so it does not accumulate from frame to frame.
// [port] No bound-sphere pre-filter: every record is tested against every particle (a record outside the emitter's
// bound sphere is also outside the sphere of each of its particles, but for last frame's bounds).
// [port] R <= 0 contributes nothing (retail divides by it; base FoC never sets it so).
// The GPU path (particles.hlsl CSUpdate) computes the same sum; wind_disturbance_velocity is its CPU reference.
#pragma once

#include <cmath>
#include <span>

#include "alamo/assets/math.hpp"

namespace alamo::render {

struct WindDisturbance {
    assets::Float3 position;  // the object's position (world)
    assets::Float3 velocity;  // (cos yaw, sin yaw, 0) x the last logic frame's move (world units per frame)
    float radius = 0.0f;      // Wind_Disturbance_Radius
    float strength = 0.0f;    // Wind_Disturbance_Strength
    float alpha = 0.0f;       // Wind_Disturbance_Sphere_Alpha, clamped to [-1, 1]
};

// The record of an object at `position` facing yaw (radians) that moved `move` world units in its last logic frame;
// false (no record) when move is 0 (0x6247e0 pushes only then).
inline bool make_wind_disturbance(const assets::Float3& position, float yaw, float move, float radius, float strength,
                                  float alpha, WindDisturbance& out) {
    if (!(move != 0.0f) || !std::isfinite(move)) return false;
    out.position = position;
    out.velocity = {std::cos(yaw) * move, std::sin(yaw) * move, 0.0f};
    out.radius = radius;
    out.strength = strength;
    out.alpha = !(alpha >= -1.0f) ? -1.0f : alpha >= 1.0f ? 1.0f : alpha;  // 0x199940's clamp (NaN -> -1)
    return true;
}

// The velocity the records add to a particle at `p` (stored space) this step: sum of Strength x v x w (0x1676a0).
inline assets::Float3 wind_disturbance_velocity(std::span<const WindDisturbance> list, const assets::Float3& p) {
    assets::Float3 sum{0.0f, 0.0f, 0.0f};
    for (const WindDisturbance& r : list) {
        if (!(r.radius > 0.0f)) continue;
        const float dx = p.x - r.position.x, dy = p.y - r.position.y, dz = p.z - r.position.z;
        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        const float t = dist * (1.0f / r.radius);
        if (!(t < 1.0f) || dist == 0.0f) continue;  // t >= 1; at the centre w = 0
        const float vl = std::sqrt(r.velocity.x * r.velocity.x + r.velocity.y * r.velocity.y + r.velocity.z * r.velocity.z);
        if (vl == 0.0f) continue;
        const float c = (r.velocity.x * dx + r.velocity.y * dy + r.velocity.z * dz) / (vl * dist);
        const float k = r.alpha <= 0.0f ? (c + 1.0f) * -0.5f : (c + 1.0f) * 0.5f;
        if (r.alpha < k) continue;
        const float w = 1.0f - 2.0f * std::fabs(t - 0.5f);
        sum.x += r.strength * r.velocity.x * w;
        sum.y += r.strength * r.velocity.y * w;
        sum.z += r.strength * r.velocity.z * w;
    }
    return sum;
}

}  // namespace alamo::render
