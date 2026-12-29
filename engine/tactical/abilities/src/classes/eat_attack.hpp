#pragma once
#include "melee.hpp"

namespace alamo::tactical::abilities {

struct EatAttackFields {
    MeleeFields attack;
    std::string grabbed_anim;        // Target_Grabbed_Animation (+0x1d0): the victim loops it while held; empty = none
    int32_t attachment_frame = 0;    // Attachment_Frame: the grab
    int32_t destruction_frame = 0;   // Target_Destruction_Frame
    float health_per_victim = 0.0f;  // Health_Per_Victim
};

}  // namespace alamo::tactical::abilities
