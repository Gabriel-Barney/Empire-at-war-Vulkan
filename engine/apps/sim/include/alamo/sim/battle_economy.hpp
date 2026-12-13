#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "alamo/sim/battle_income.hpp"

namespace alamo::sim {

struct BattleEconomy {
    struct SkIncome {
        bool parsed = false;
        IncomeStreamDef def;  // parse_income_stream (mcx4 t10 / tac2, MCX4_T09_RE_ANSWERS Q10 [H])
    };
    std::vector<SkIncome> income;
    std::vector<float> frame_income;  // #725 this frame's income-stream pay per player (retail player +0x7c)
    struct BountyDefs {
        bool parsed = false;
        std::vector<BountyOnFactionDef> defs;
    };
    std::vector<BountyDefs> bounties;
    std::vector<std::pair<int32_t, uint32_t>> absent_upgrades;       // #542: {player, type} of non-fighting players (not saved)

    void begin_frame(std::size_t players) { frame_income.assign(players, 0.0f); }

    void credit(int32_t player, float amount) {
        if (player >= 0 && static_cast<std::size_t>(player) < frame_income.size())
            frame_income[static_cast<std::size_t>(player)] += amount;
    }
};

}  // namespace alamo::sim
