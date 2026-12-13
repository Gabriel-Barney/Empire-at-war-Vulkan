#pragma once

#include <cstdint>
#include <utility>
#include <vector>

#include "alamo/objects/object_store.hpp"

namespace alamo::sim {

struct BattleProduction {
    struct SkGarrison {
        int32_t player = -1;
        std::vector<uint32_t> types;          // the start-force list, participant order
        std::vector<objects::ObjectId> ids;   // the garrison objects (start-force units); cleared when the timer arms
        int32_t timer = -1;                   // re-delivery frame, -1 = not armed
        std::vector<uint32_t> pending;        // space: types not launched yet
    };

    // skm1 t04 (SKIRMISH_SETUP 0x496f00): per player, the tactical AI's difficulty build-time multiplier (Space_ / Land_
    // Build_Time_Multiplier) for non-human AI players, set by BattleAi::start (a load's start sets it again; not saved).
    // Missing entry = 1.0.
    std::vector<float> ai_build_time_mult;
    std::vector<SkGarrison> sk_garrisons;
    std::vector<std::pair<int32_t, uint32_t>> ga_upgrades;   // galab: {player, upgrade type} to spawn at setup (not saved)
    bool ga_spawn = true;                                    // galab: false for a battle rebuilt by a save load (types only)
    std::vector<std::pair<int32_t, uint32_t>> corruption_upgrades;   // #68: {player, corruption upgrade type} to spawn (not saved)

    void set_galactic_upgrades(std::vector<std::pair<int32_t, uint32_t>> upgrades, bool spawn) {
        ga_upgrades = std::move(upgrades);
        ga_spawn = spawn;
    }
};

}  // namespace alamo::sim
