#pragma once
#include <string>

namespace alamo::tactical::abilities {

struct SpawnFields {
    float creation_delay_secs = 0.0f;  // Creation_Delay_In_Seconds
    // +0x194: the class's own cooldown from the activation (ctor 1.0; a negative value reads as 0). Not the unit-ability
    // record's Recharge_Seconds.
    float recharge_secs = 1.0f;
    std::string bone;  // Spawn_Bone_Name (+0x198); empty = none
};

}  // namespace alamo::tactical::abilities
