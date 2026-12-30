#pragma once

namespace alamo::tactical::abilities {

struct AbsorbBlasterFields {
    float chance = 0.0f;
    // The heal of an absorbed shot = Projectile_Damage x share + amount (+0x17c / +0x180).
    float damage_share = 0.0f, heal_amount = 0.0f;
};

}  // namespace alamo::tactical::abilities
