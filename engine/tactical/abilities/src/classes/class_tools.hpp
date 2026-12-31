// Constants and small rules several ability classes share.
#pragma once
#include <cstdint>

#include "alamo/core/dmath.hpp"
#include "alamo/tactical/abilities/class_host.hpp"
#include "alamo/tactical/abilities/x86_int.hpp"

namespace alamo::tactical::abilities {

struct ClassCall;

inline constexpr float kDegToRad = 0.017453292519943295f;
inline constexpr uint8_t kKind2 = 2, kKind3 = 3, kKind4 = 4, kKind5 = 5, kKind16 = 0x16;  // Take_Damage kinds

inline constexpr int32_t kAnimAttack = 5;  // Attack: weapon shots, Super_Laser, Spawn, the gates of the melee classes

inline int32_t frames_of(float secs, uint32_t fps) { return trunc_i32(static_cast<float>(fps) * secs); }

// |angle between the unit's facing and the direction to p| <= deg (XY), via cosines (no acos).
inline bool facing_within(Vec3 f, Vec3 from, Vec3 p, float deg) {
    const float dx = p.x - from.x, dy = p.y - from.y;
    const float lf = dmath::sqrt(f.x * f.x + f.y * f.y), ld = dmath::sqrt(dx * dx + dy * dy);
    if (!(lf > 0.0f) || !(ld > 0.0f)) return true;
    return (f.x * dx + f.y * dy) / (lf * ld) >= dmath::cos(deg * kDegToRad);
}

inline bool counting_down(const AbilityObject& o, uint8_t t) {  // unit ability t's active countdown runs
    return o.cd.phase[t] == 1 && o.cd.counter[t] < o.cd.maximum[t];
}

// One frame of a shield drain; false: the shield is gone. [port] It sets the shield directly; 0x549ac0's depleted-shield lockout
// stamp is not applied.
bool drain_shield(ClassHost& h, ObjectId target, float per_second);

// The beam of unit ability t still holds its target: t is active and may be, the target is alive, in range, not in a nebula.
bool still_on_target(const ClassCall& c, uint8_t t);

Vec3 facing_of(const ClassHost& h, const AbilityObject& o);  // +x for a container
bool facing_target(const ClassHost& h, const AbilityObject& o, ObjectId target, float deg);  // always, for a container

// ---- accepts-target templates (vfunc +0x28) ----
bool is_dummy(const ClassHost& h, ObjectId target);  // a combat unit that cannot be shot: a projectile, a MARKER point
// A live enemy that passes the target filter.
bool accepts_enemy(const ClassHost& h, const AbilityObject& user, const SpecialAbilityDesc& s, ObjectId target, uint32_t frame);
// 0x6eef00 and the other enemy-target classes that read +0x3b4: also the hero-clash pairing rule 0x39a540 (HERO_CLASH §5.2,
// TACTICAL_COMBAT §5.4.3 item 3): when the user or the target is in a hero clash, both must be in the same one. [port] The
// model test is not modelled.
bool accepts_paired_enemy(const ClassHost& h, const AbilityObject& user, const SpecialAbilityDesc& s, ObjectId target,
                          uint32_t frame);
// The same without the dummy test: Tractor_Beam 0x710540, Ion_Cannon_Shot 0x704a80, Lucky_Shot 0x706410, Concentrate_Fire
// 0x6eef00, Energy_Weapon 0x6f9ca0.
bool accepts_paired_unit(const ClassHost& h, const AbilityObject& user, const SpecialAbilityDesc& s, ObjectId target,
                         uint32_t frame);
// 0x712770: the MARKER dummy point object [port: or a live target / none; positions come with the command-57 dummy].
bool accepts_point(const ClassHost& h, const AbilityObject& user, const SpecialAbilityDesc& s, ObjectId target, uint32_t frame);
bool accepts_self(const ClassHost& h, const AbilityObject& user, const SpecialAbilityDesc& s, ObjectId target, uint32_t frame);  // or a point

}  // namespace alamo::tactical::abilities
