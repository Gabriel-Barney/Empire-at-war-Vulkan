// What a class puts into the battle: a projectile, or an object the host creates.
#pragma once
#include "alamo/tactical/combat/combat_events.hpp"
#include "../class_rules.hpp"

namespace alamo::tactical::abilities {

// The ability's projectile, shot by the user; the caller sets where from and at what.
combat::ProjectileLaunch launch_of(const ClassCall& c);
// The ability's object at `at`, of the user's owner and facing as the user.
SpawnRequest creation_of(const ClassCall& c, SpawnPurpose purpose, Vec3 at, uint8_t ability_type);
// The target's position, the user's without a target object (the point comes as command 57's dummy).
Vec3 target_position(const ClassCall& c, ObjectId target);

}  // namespace alamo::tactical::abilities
