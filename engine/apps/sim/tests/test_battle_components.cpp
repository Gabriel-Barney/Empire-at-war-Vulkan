// Direct tests of the battle's component state, without a map or a session.
#include "alamo/sim/battle_fog.hpp"
#include "alamo/sim/battle_victory.hpp"
#include "alamo/sim/battle_spawners.hpp"
#include "alamo/test/support.hpp"

namespace {

void fog_cells() {
    namespace fw = alamo::tactical::fog;
    alamo::sim::BattleFogState fog;
    CHECK(!fog.active());
    fw::FogSetup setup;
    setup.mode = fw::FogMode::Land;
    setup.box = {0.0f, 0.0f, 300.0f, 300.0f};
    setup.players = {{0, true, true}, {1, true, false}};
    fog.start(setup);
    fog.enabled = true;
    CHECK(fog.active());
    fog.decay(1);
    fog.decay(2);
    fw::FogObject source;
    source.owner = 0;
    source.x = source.y = 150.0f;
    source.sight_range = 40.0f;
    CHECK(fog.system.point_fogged(0, 150.0f, 150.0f, false));
    fog.system.source_service(7, source);
    CHECK(!fog.system.point_fogged(0, 150.0f, 150.0f, false));
    CHECK(fog.system.point_fogged(1, 150.0f, 150.0f, true));
    fog.set_active(false, false);
    CHECK(!fog.active() && !fog.global_active && !fog.global_render);
}

void victory_timer() {
    alamo::sim::BattleVictoryState victory;
    victory.cp_armed = true;
    victory.cp_player = 1;
    victory.cp_timer = 20;
    victory.disarm();
    CHECK(!victory.cp_armed && victory.cp_player == -1 && victory.cp_timer == -1);
    CHECK(!victory.ready());
    CHECK(!victory.defer_if_held(0x13, 1));
    victory.hold = 1;
    CHECK(victory.defer_if_held(0x13, 1));
    CHECK(victory.defer_if_held(0x13, 1));
    CHECK(victory.queue.size() == 1);
    victory.hold = 0;
    victory.declare({0x13, 1, 1, false}, 40, 2);
    CHECK(victory.declared && victory.declaration.player == 1);
    victory.tick_countdown(40);
    CHECK(victory.countdown == 2);
    victory.tick_countdown(41);
    CHECK(!victory.ready());
    victory.hold = 1;
    victory.tick_countdown(42);
    CHECK(!victory.ready());
    victory.hold = 0;
    CHECK(victory.ready());
}

void spawners() {
    alamo::sim::BattleSpawners state;
    CHECK(state.debris_expiry(8) == -1);
    state.debris.emplace_back().id = 8;
    state.debris.back().expiry = 200;
    CHECK(state.debris_expiry(8) == 200);
}

}  // namespace

int main() {
    fog_cells();
    victory_timer();
    spawners();
    return alamo::test::report("alamo_sim_battle_component_tests");
}
