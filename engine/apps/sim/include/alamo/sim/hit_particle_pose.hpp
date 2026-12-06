// #733 (Apply_Direct_Damage 0x4c73d0 [H]): the pose of a projectile's hit particle.
//
// - A hit absorbed by the victim's shields spawns its particles (Projectile_Absorbed_By_Shields_Particle and the victim's
//   Shield_Hit_Particles pick) turned to the hit normal: 0x20acd0 makes (roll 0, pitch -elevation, yaw azimuth) of the
//   normal, the code adds 90 to the pitch and spawns the particle with it (0x29f810). That puts the particle's model Z
//   on the normal [M: from the Euler order of 0x20b350]. The normal is the struck mesh's, turned against the projectile
//   (render model +0xa8 != -1), else minus the projectile's LastKnownVelocity [H]. [port] The port keeps no mesh normal:
//   always minus the travel direction.
// - A particle type with Particle_Attach_To_Collision (+0xb7) is attached to the victim (0x38d320): its transform
//   relative to the victim's bone is inverse(bone) x its spawn transform, so it then moves and turns with the victim [H].
//   [port] The port attaches to the object frame (position and facing; no bone, no roll / pitch attitude).
// The functions are pure; TacticalBattle keeps the records (hit_particles_).
#pragma once

#include <cmath>

#include "alamo/core/dmath.hpp"
#include "alamo/core/galaxy.hpp"

namespace alamo::sim {

// An object's frame from its facing, as the renderer's facing_frame builds it (render/sim_snapshot.cpp): f = forward,
// u = world up made orthogonal to f (+Y when f is (anti)parallel to up), l = u x f.
struct ObjectFrame {
    Vec3 f{1.0f, 0.0f, 0.0f}, l{0.0f, 1.0f, 0.0f}, u{0.0f, 0.0f, 1.0f};
};

inline ObjectFrame object_frame(Vec3 facing) {
    ObjectFrame fr;
    const float len = std::sqrt(facing.x * facing.x + facing.y * facing.y + facing.z * facing.z);
    if (!(len > 1e-6f) || !std::isfinite(len)) return fr;
    const Vec3 f{facing.x / len, facing.y / len, facing.z / len};
    Vec3 ref{0.0f, 0.0f, 1.0f};
    float d = f.z;
    if (std::fabs(d) > 0.9999f) {
        ref = {0.0f, 1.0f, 0.0f};
        d = f.y;
    }
    Vec3 u{ref.x - d * f.x, ref.y - d * f.y, ref.z - d * f.z};
    const float ul = std::sqrt(u.x * u.x + u.y * u.y + u.z * u.z);
    u = {u.x / ul, u.y / ul, u.z / ul};
    fr.f = f;
    fr.u = u;
    fr.l = {u.y * f.z - u.z * f.y, u.z * f.x - u.x * f.z, u.x * f.y - u.y * f.x};
    return fr;
}

// world direction -> frame coordinates (f, l, u) and back
inline Vec3 to_frame(const ObjectFrame& fr, Vec3 v) {
    return {v.x * fr.f.x + v.y * fr.f.y + v.z * fr.f.z, v.x * fr.l.x + v.y * fr.l.y + v.z * fr.l.z, v.x * fr.u.x + v.y * fr.u.y + v.z * fr.u.z};
}
inline Vec3 from_frame(const ObjectFrame& fr, Vec3 c) {
    return {c.x * fr.f.x + c.y * fr.l.x + c.z * fr.u.x, c.x * fr.f.y + c.y * fr.l.y + c.z * fr.u.y, c.x * fr.f.z + c.y * fr.l.z + c.z * fr.u.z};
}

// The facing and pitch (radians, positive = nose down, the renderer's attitude) that put a model's Z on unit normal `n`:
// facing = the normal's azimuth, pitch = 90 degrees - its elevation (retail's 0x20acd0 pitch + 90). A vertical normal
// keeps facing +X. False for a zero or non-finite normal.
inline bool normal_pose(Vec3 n, Vec3& facing, float& pitch_rad) {
    const float len = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
    if (!(len > 1e-6f) || !std::isfinite(len)) return false;
    n = {n.x / len, n.y / len, n.z / len};
    const float h = std::sqrt(n.x * n.x + n.y * n.y);
    facing = h > 1e-6f ? Vec3{n.x / h, n.y / h, 0.0f} : Vec3{1.0f, 0.0f, 0.0f};
    pitch_rad = dmath::kHalfPiF - dmath::atan2(n.z, h);
    return true;
}

}  // namespace alamo::sim
