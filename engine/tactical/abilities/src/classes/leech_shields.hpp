#pragma once

namespace alamo::tactical::abilities {

struct LeechShieldsFields {
    float duration_secs = 0.0f;
    float drain_per_second = 0.0f;   // Shield_Damage_Per_Second
    float damage_multiplier = 1.0f;  // Damage_Multiplier [L: application not traced]
};

}  // namespace alamo::tactical::abilities
