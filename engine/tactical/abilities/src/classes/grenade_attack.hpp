#pragma once
#include "toss.hpp"

namespace alamo::tactical::abilities {

struct GrenadeAttackFields {
    TossFields toss;
    float fuse_secs = 0.0f;               // Grenade_Explode_Timer_In_Secs
    bool requires_direct_command = false; // Requires_Direct_Player_Command
};

}  // namespace alamo::tactical::abilities
