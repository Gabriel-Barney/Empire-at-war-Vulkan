#pragma once
#include "alamo/tactical/abilities/class_host.hpp"

namespace alamo::tactical::abilities {

struct SensorJammingFields {
    float duration_secs = 0.0f;  // for a user without a record of unit ability 63
};

// 4.3: the unit's missile jamming radius: passive, overridden by unit ability 32's Effective_Radius, overridden by 63's
// while jamming; an emitter while 32 is active, the passive radius is > 0 or jamming runs.
void refresh_emitter(ClassHost& h, const AbilityObject& o);
const SpecialState* applied_jamming(const ClassHost& h, const AbilityObject& o);
float jamming_radius(const ClassHost& h, const AbilityObject& o);  // unit ability 63's Effective_Radius, else the passive one

}  // namespace alamo::tactical::abilities
