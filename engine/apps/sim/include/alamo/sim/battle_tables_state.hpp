#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "alamo/sim/battle_catalog.hpp"

namespace alamo::sim {

struct BattleTypeTables {
    std::unique_ptr<BattleTables> data;
    std::vector<uint32_t> types_used;  // every type spawned in this battle, first-use order
    std::vector<uint32_t> descs;       // CombatData::units index per types_used entry
    // constructor / setup's table build (kept for script_add_types). Never null after the constructor.
    std::unique_ptr<BattleCatalog::BattleBuild> build;
    int32_t dummy_type = -1;           // Dummy_Barrage_Target
};

}  // namespace alamo::sim
