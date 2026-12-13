#pragma once

#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "alamo/tactical/spatial_tree.hpp"

namespace alamo::sim {

struct BattleQueries {
    struct PresenceTypeInfo {
        bool parsed = false;
        float range = 0.0f;
        std::vector<std::pair<int32_t, std::vector<uint32_t>>> anims;
    };

    std::vector<int8_t> adopt_kind;      // mv_adopt_kind cache (+1; 0 = not computed); derived, not saved
    std::vector<PresenceTypeInfo> presence_cache;
    std::vector<uint8_t> idle_gate;  // drive_animation scratch (per units_ index)
    tactical::QueryContext presence_query;  // #365: imposing_presence scratch (one per query site)
    tactical::QueryContext explosion_query;  // #362: explosion_flinch scratch
    mutable std::optional<uint64_t> infantry_category;  // GameObjectCategoryType "Infantry" bit (lazy; ~0 = unknown)
    std::vector<float> force_disable_range;  // per type (Disable_Force_Abilities_Range), filled on first use
    std::vector<uint8_t> vr_cache;  // victory_relevant() per type
};

}  // namespace alamo::sim
