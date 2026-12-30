#pragma once

namespace alamo::tactical::abilities {

// CableAttackAbilityClass record +0x184 / +0x188 / +0x18c, in frames (FoC: 110 / 140 / 300).
struct CableFields {
    float drop_phase = 0.0f, pull_phase = 0.0f;  // Drop_ / Pull_Phase_Duration
    float paralyze_phase = 0.0f;                 // Paralyze_Phase_Duration
};

}  // namespace alamo::tactical::abilities
