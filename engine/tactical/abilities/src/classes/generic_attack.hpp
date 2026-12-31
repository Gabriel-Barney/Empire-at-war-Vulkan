#pragma once
#include "melee.hpp"

namespace alamo::tactical::abilities {

struct GenericAttackFields {
    MeleeFields attack;
    int32_t damage_frame = 0;  // Damage_Frame_Number
};

}  // namespace alamo::tactical::abilities
