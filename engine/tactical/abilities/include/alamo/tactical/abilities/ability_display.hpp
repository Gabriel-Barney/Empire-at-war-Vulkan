#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

#include "alamo/tactical/abilities/ability_data.hpp"

namespace alamo::tactical::abilities {

class AbilitySystem;
using combat::ObjectId;

// Borrowed text remains valid between ticks. An ability may exist without a type record.
struct AbilityDisplay {
    bool active = false, autofire = false, enabled = false;
    float recharge = 1.0f;
    bool has_record = false;
    std::string_view icon, name, description;

    void set_text(const UnitAbilityRecord& record) {
        has_record = true;
        icon = record.alternate_icon_name;
        name = record.alternate_name_text;
        description = record.alternate_description_text;
    }
};

std::optional<AbilityDisplay> ability_display(const AbilitySystem& system, ObjectId id, uint8_t type, uint32_t frame);

}  // namespace alamo::tactical::abilities
