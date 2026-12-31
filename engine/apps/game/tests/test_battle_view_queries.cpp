// Compile the stub in isolation. Readers should never need a complete TacticalBattle.
#include "alamo/test/stub_battle_view.hpp"

template<class T>
concept CompleteBattleType = requires { sizeof(T); };
static_assert(!CompleteBattleType<alamo::sim::TacticalBattle>);

#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/abilities/ability_types.hpp"
#include "alamo/test/support.hpp"

void battle_view_queries() {
    alamo::test::StubBattleView stub;
    const alamo::sim::BattleReadView& view = stub;
    CHECK(!view.movement(10));
    stub.unit(11).movable = true;
    CHECK(view.movement(11) && view.movement(11)->speed == 0.0f);
    stub.unit(11).movement.speed = 3.0f;
    CHECK(view.movement_speed(11) == 3.0f);

    constexpr auto type = alamo::tactical::abilities::kTacticalBribe;
    CHECK(!view.ability_display(10, type) && !view.ability_radii(10, type));
    stub.unit(10).abilities.insert(type);
    stub.unit(10).records[type].effective_radius = 23.0f;
    stub.unit(10).records[type].area_effect_decal_distance = 4.0f;
    const auto radii = view.ability_radii(10, type);
    CHECK(view.ability_display(10, type) && radii && radii->effective == 23.0f && radii->decal == 4.0f);
    const uint32_t users[] = {10};
    stub.bribe_costs[20] = 125.0f;
    CHECK(view.bribe_cost(users, 20) == 125.0f);
    CHECK(view.bribe_cost(users, 11) == 0.0f);
}
