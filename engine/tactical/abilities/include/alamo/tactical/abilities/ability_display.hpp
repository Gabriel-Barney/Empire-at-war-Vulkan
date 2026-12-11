#pragma once

#include <algorithm>
#include <optional>
#include <string_view>

#include "alamo/tactical/abilities/ability_system.hpp"

namespace alamo::tactical::abilities {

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

inline std::optional<AbilityDisplay> ability_display(const AbilitySystem& system, ObjectId id, uint8_t type, uint32_t frame) {
    if (!system.has_ability(id, type)) return std::nullopt;
    AbilityDisplay out;
    if (const auto* record = system.record(id, type)) out.set_text(*record);
    out.active = system.is_active(id, type);
    out.autofire = system.is_autofire(id, type);
    out.enabled = out.active || system.can_activate(id, type, false, true, frame);
    const int32_t counter = system.countdown_counter(id, type), maximum = system.countdown_maximum(id, type);
    if (system.countdown_phase(id, type) == 0 && counter > 0 && maximum > 0)
        out.recharge = std::clamp(1.0f - static_cast<float>(counter) / static_cast<float>(maximum), 0.0f, 1.0f);
    return out;
}

}  // namespace alamo::tactical::abilities
