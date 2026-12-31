#pragma once
#include "alamo/tactical/abilities/class_host.hpp"

namespace alamo::tactical::abilities {

struct CorruptSystemsFields {
    float duration_secs = 0.0f;
    float drain_per_second = 0.0f;   // Shield_Drain_Per_Second
    float inaccuracy_radius = 0.0f;  // Inaccuracy_Radius (+0x188)
};

// The Inaccuracy_Radius of the ability corrupting `shooter`. False: it is not corrupted by one.
bool corrupted_inaccuracy(const ClassHost& h, ObjectId shooter, float& radius);

}  // namespace alamo::tactical::abilities
