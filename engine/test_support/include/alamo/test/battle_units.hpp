#pragma once

#include <cstdint>
#include <initializer_list>

namespace alamo::test {

struct BattleUnit {
    int32_t type;
    float x, y;
};

// Spawn in declaration order. The simulation assigns ids and draws UnitAI stamps in that order.
template <class Host>
void deploy_units(Host& host, int32_t player, std::initializer_list<BattleUnit> units) {
    for (const BattleUnit& unit : units) host.spawn(player, unit.type, unit.x, unit.y);
}

}  // namespace alamo::test
