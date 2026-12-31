// Activation_Style of a special ability (0x5e42e0, ABILITIES_HARDPOINTS 3.1) [H].
#pragma once
#include <cstdint>
#include <string_view>

namespace alamo::objects {

enum class ActivationStyle : uint8_t {
    None = 0,  // unset or unknown
    GlobalAutomatic = 1,
    CombatAutomatic = 2,
    GalacticAutomatic = 3,
    SpaceAutomatic = 4,
    GroundAutomatic = 5,
    GroundActivated = 6,
    HeroDetected = 7,
    CombatImminent = 8,
    SpecialAttack = 9,
    TakeDamage = 10,
    UserInput = 11,
    SkirmishAutomatic = 12,
};
ActivationStyle parse_activation_style(std::string_view text);  // case-insensitive, trimmed; None if unknown

}  // namespace alamo::objects
