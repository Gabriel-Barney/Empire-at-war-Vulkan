#pragma once
#include <cstdint>

namespace alamo::tactical::abilities {

struct LaserDefenseFields {
    float defense_secs = 0.0f;
    float protection_radius = 0.0f;
    float zap_recharge_secs = 0.0f;
    float min_travelled = 0.0f;        // a projectile that flew less is let through
    uint32_t targeted_categories = 0;  // bit (1 << ProjectileCategory)
};

}  // namespace alamo::tactical::abilities
