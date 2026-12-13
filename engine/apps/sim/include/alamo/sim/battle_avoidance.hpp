#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "alamo/tactical/movement/movement_system.hpp"
#include "alamo/tactical/movement/space_avoid.hpp"

namespace alamo::sim {

struct BattleAvoidance {
    std::vector<tactical::movement::ClearanceInfo> clearance;  // §6.3.1: per type (derived from type / model data)
    std::vector<uint8_t> known;                            // clearance[t] computed
    std::vector<tactical::movement::AvoidObstacle> members;  // SPACE_AVOIDANCE: this tick's members (derived)
    tactical::movement::AvoidGrid grid;  // their grid (derived with them)
    std::vector<int8_t> types;  // per type: -1 unknown, 0 not a member, 1 member, 2 member with SHIELDED

    void begin_snapshot(std::size_t count) {
        members.clear();
        if (types.size() < count) types.resize(count, int8_t{-1});
    }

    void ensure_clearance(std::size_t count) {
        if (known.size() < count) {
            known.resize(count, 0u);
            clearance.resize(count);
        }
    }
};

}  // namespace alamo::sim
