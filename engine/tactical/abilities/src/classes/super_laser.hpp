#pragma once
#include <cstdint>

namespace alamo::tactical::abilities {

// CU8F_T04_T06_RE §3.4 [H]; ctor defaults Turn_Rate 10, Firing_Cone 45.
struct SuperLaserFields {
    float damage_per_frame = 0.0f;
    int32_t anim_variant = 0;   // Attack_Anim_Sub_Index (+0x188): the explicit variant of the attack clip (§4.14)
    int32_t fire_frame = 0;     // Fire_Frame: on that clip
    float fire_delay_secs = 0.0f;
    // Face_Target: a TACTICAL_SUPER_WEAPON turns its yaw toward the target by at most turn_rate degrees per update (<= 0: the
    // type's turn rate) and starts the attack clip once |yaw error| <= firing_cone (>= 90 reads as 0.01).
    bool face_target = false;
    float turn_rate = 10.0f, firing_cone = 45.0f;
    float continuation_secs = 0.0f;  // Fire_Continuation: the beam runs on this long, without damage, once the target is gone
};

}  // namespace alamo::tactical::abilities
