#pragma once

#include <initializer_list>
#include <utility>

#include "alamo/tactical/movement/movement_system.hpp"
#include "alamo/test/support.hpp"

namespace alamo::test {

inline tactical::movement::MovementSystem land_battle(uint32_t width, uint32_t height,
                                                     std::initializer_list<tactical::movement::UnitDesc> units,
                                                     tactical::movement::MovementConfig config = {}) {
    tactical::movement::MovementSystem battle(std::move(config));
    tactical::movement::PassabilityGrid grid;
    grid.init(width, height);
    battle.set_grid(std::move(grid));
    for (const auto& unit : units) CHECK(battle.add_unit(unit));
    return battle;
}

}  // namespace alamo::test
