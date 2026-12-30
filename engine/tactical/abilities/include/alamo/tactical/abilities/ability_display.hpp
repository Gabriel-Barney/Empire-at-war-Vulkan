#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

#include "alamo/objects/object_store.hpp"

namespace alamo::tactical::abilities {

class AbilitySystem;
struct UnitAbilityRecord;
using objects::ObjectId;

// Borrowed text remains valid between ticks. An ability may exist without a type record.
struct AbilityDisplay {
    bool active = false, autofire = false, enabled = false;
    float recharge = 1.0f;
    bool has_record = false;
    std::string_view icon, name, description;

    void set_text(const UnitAbilityRecord& record);
};

std::optional<AbilityDisplay> ability_display(const AbilitySystem& system, ObjectId id, uint8_t type, uint32_t frame);

}  // namespace alamo::tactical::abilities
