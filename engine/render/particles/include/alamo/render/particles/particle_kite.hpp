// alamo_render_particles - #1375: the size and the tail kite of a particle, the CPU reference of particles.hlsl (CSSpawn's
// random scale, VSMain's tail branch).
//
// Retail (StarWarsG.exe FoC x64, regenerated decompile corruption__StarWarsG.exe__07daeeaec9d1) [H]:
//   * spawn 0x164690: the particle's scale random r (+0x50) is uniform in [-R, R], R = emitter +0x85c = chunk 0x12 (loader
//     0x15f900). Its rotation (+0x58) starts at 0; with 0x48 (+0x869) one rotation step 0x16b830 runs at once (the
//     rotation track's first sample x 2 pi x the spin scale). Chunk 0x12 is not a random initial rotation;
//   * half extent s = 0.5 x (1 + r) x the scale track x the object scale [port: the object scale 0x173400 is 1], world
//     units with no pixel minimum;
//   * vertex builder 0x168ac0, tail branch: the screen-plane velocity direction dir and its perpendicular perp (unit, in
//     the camera plane). Triangle: tail -dir x s x k, +perp x s, -perp x s (a base 2s wide centred on the particle).
//     Quad: +perp, tail, -perp, front (+dir x s); the port draws the same kite from corners tail, +perp, front, -perp;
//   * tail scale k = 1 + T x |v_perp| / max(|v_perp|, D), T = the tail size (0x894), D = the velocity shape's largest
//     magnitude (0x1a59e0 = Shape::extent) + |acceleration (0x10e8)| + gravity (0x10f8, signed); with inherit velocity
//     (0x43, +0x10dc) D = +0x10e4 [M: 1000, its default; no chunk loads it]. max = 0 leaves k = 1.
// Presentation only: nothing here is read by the simulation.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>

#include "alamo/assets/math.hpp"
#include "alamo/render/particles/particle_data.hpp"

namespace alamo::render::particles {

// +0x10e4 when inherit velocity is on [M].
inline constexpr float kTailBoundInherit = 1000.0f;

// D: the speed a particle's tail reaches full length at (the GPU record's weather.w).
inline float tail_bound(const EmitterDef& e) {
    if (e.inherit_velocity) return kTailBoundInherit;
    const float a = std::sqrt(e.acceleration[0] * e.acceleration[0] + e.acceleration[1] * e.acceleration[1] +
                              e.acceleration[2] * e.acceleration[2]);
    return e.velocity.extent() + a + e.gravity;
}

// k from the speed in the camera plane, the tail size and D.
inline float tail_scale(float v_perp, float tail, float bound) {
    const float m = std::max(v_perp, bound);
    return m != 0.0f ? 1.0f + v_perp * tail / m : 1.0f;
}

// The spawn scale 1 + r, r = (2u - 1) x R for a uniform u in [0, 1).
inline float random_scale_factor(float random_scale, float u) { return 1.0f + (u * 2.0f - 1.0f) * random_scale; }

// The kite's corners as offsets from the particle (world units). Triangle: tail, +perp, -perp (corner 3 unused).
// Quad: tail, +perp, front, -perp. `fwd` is the camera's looking direction, `right` its right axis (the direction when
// the particle does not move in the camera plane); `half` is s.
struct TailKite {
    std::array<assets::Float3, 4> corner{};
    float k = 1.0f;
};

inline TailKite tail_kite(const assets::Float3& v, const assets::Float3& fwd, const assets::Float3& right, float half,
                          float tail, float bound, bool triangle) {
    auto dot = [](const assets::Float3& a, const assets::Float3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; };
    auto scale = [](const assets::Float3& a, float s) { return assets::Float3{a.x * s, a.y * s, a.z * s}; };
    const float vf = dot(v, fwd);
    const assets::Float3 vp{v.x - fwd.x * vf, v.y - fwd.y * vf, v.z - fwd.z * vf};
    const float vl = std::sqrt(dot(vp, vp));
    const assets::Float3 dir = vl > 1e-4f ? scale(vp, 1.0f / vl) : right;
    assets::Float3 perp{fwd.y * dir.z - fwd.z * dir.y, fwd.z * dir.x - fwd.x * dir.z, fwd.x * dir.y - fwd.y * dir.x};
    const float pl = std::sqrt(dot(perp, perp));
    perp = pl > 0.0f ? scale(perp, 1.0f / pl) : perp;
    TailKite r;
    r.k = tail_scale(vl, tail, bound);
    r.corner[0] = scale(dir, -r.k * half);
    r.corner[1] = scale(perp, half);
    r.corner[2] = triangle ? scale(perp, -half) : scale(dir, half);
    r.corner[3] = triangle ? assets::Float3{} : scale(perp, -half);
    return r;
}

}  // namespace alamo::render::particles
