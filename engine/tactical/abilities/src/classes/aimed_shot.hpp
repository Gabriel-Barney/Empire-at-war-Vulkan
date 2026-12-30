// Ion_Cannon_Shot_Attack (3.3) and Lucky_Shot_Attack (3.4): while the ability is active the user, or each member of its team,
// fires only at the ability's target, with the ability's projectile, until its shot is made.
#pragma once
#include "alamo/tactical/abilities/class_host.hpp"

namespace alamo::tactical::abilities {

struct ClassCall;

enum class AimedShot : uint8_t { Ion = 0, Lucky = 1 };  // the index into AbilityObject::shot_target, shot_hp and shot_proj

bool aimed_shot_apply(ClassCall& c, AimedShot shot, ObjectId target, int32_t hp);
void aimed_shot_update(ClassCall& c, AimedShot shot);
void aimed_shot_remove(ClassCall& c, AimedShot shot);

// 0x397e00 / 0x394eb0: whether `shooter` may fire at the target; sets the ability's projectile when it has one.
bool aimed_shot_allowed(const ClassHost& h, const AbilityObject& shooter, ObjectId target, int32_t target_hp, int32_t& projectile);
void ion_shot_fired(ClassHost& h, AbilityObject& shooter, ObjectId target, int32_t projectile, uint32_t frame);
// Take_Damage step 11 (3.4) [H]: the damage factor of a hit from `source`, 1 when it is no lucky shot; may choose the hard point.
float lucky_shot_factor(ClassHost& h, AbilityObject& source, ObjectId victim, int32_t& hardpoint, Vec3 impact, bool has_impact);

}  // namespace alamo::tactical::abilities
