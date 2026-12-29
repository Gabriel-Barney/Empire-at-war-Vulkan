// The throw of Grenade_Attack and Remote_Bomb (LOB_SOLVER §3.5): the user faces the target, stops with its locomotor locked and
// its TARGETING off, and tosses once it stands.
#pragma once
#include <string>

#include "../class_parse.hpp"
#include "../class_rules.hpp"

namespace alamo::tactical::abilities {

struct TossFields {
    std::string anim;          // Grenade_Toss_Anim / Toss_Anim (animation type name; empty = none)
    float spawn_frame = 0.0f;  // Grenade_Spawn_Frame / Spawn_Frame
    std::string bone;          // Grenade_Spawn_Bone / Spawn_Bone (empty = none)
};
TossFields toss_fields(const ClassParse& p);

void toss_start(ClassCall& c, ObjectId target, uint8_t lock);  // phase 0: waiting to stop
void toss_end(ClassCall& c, uint8_t lock);                     // the class's remove
// Where the projectile leaves the user: the bone on its model (0x12d2a0), else its position + its own Ranged_Target_Z_Adjust
// (0x398440).
Vec3 toss_point(const ClassCall& c, const TossFields& t);

}  // namespace alamo::tactical::abilities
