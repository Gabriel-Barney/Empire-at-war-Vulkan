// Direct tests of the battle's component state, without a map or a session.
#include <utility>

#include "alamo/sim/battle_fog.hpp"
#include "alamo/sim/battle_victory.hpp"
#include "alamo/sim/battle_spawners.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/sim/battle_capture.hpp"
#include "alamo/sim/battle_clash.hpp"
#include "alamo/sim/battle_avoidance.hpp"
#include "alamo/sim/battle_services.hpp"
#include "alamo/sim/battle_economy.hpp"
#include "alamo/sim/battle_l1.hpp"
#include "alamo/sim/battle_pads.hpp"
#include "alamo/sim/battle_weather.hpp"
#include "alamo/sim/battle_host.hpp"
#include "alamo/sim/battle_fleet.hpp"
#include "alamo/sim/battle_fighters.hpp"
#include "alamo/sim/battle_land_formations.hpp"
#include "alamo/sim/battle_deployment.hpp"
#include "alamo/sim/battle_callbacks.hpp"
#include "alamo/sim/battle_production_state.hpp"
#include "alamo/sim/battle_teams.hpp"
#include "alamo/test/runner.hpp"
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

void capture() {
    alamo::sim::BattleCapture state;
    CHECK(state.occupant_owner({}) == -1);
    const alamo::objects::ObjectId id = 5;
    CHECK(state.occupant_owner({&id, 1}) == -1);

    namespace obj = alamo::objects;
    obj::GameObjectTypes types;
    obj::IdCounter ids;
    obj::ObjectStore store(obj::ModeKind::Land, obj::StoreKind::Primary, types, &ids);
    state.store = &store;
    const auto first = store.create({.owner = 3});
    const auto second = store.create({.owner = 7});
    obj::ObjectId occupants[] = {store.id(first), store.id(second)};
    CHECK(state.occupant_owner(occupants) == 3);
    std::swap(occupants[0], occupants[1]);
    CHECK(state.occupant_owner(occupants) == 7);
}

void clash() {
    alamo::sim::BattleHeroClash state;
    auto data = std::make_shared<alamo::tactical::combat::HeroClashData>();
    auto* identity = data.get();
    state.set_data(std::move(data), {});
    CHECK(state.manager.data() == identity && state.data.get() == identity);
    state.set_data(nullptr, {});
    CHECK(!state.manager.data() && !state.data);
}

void avoidance() {
    alamo::sim::BattleAvoidance state;
    state.begin_snapshot(3);
    CHECK(state.types.size() == 3 && state.types[2] == -1);
    state.types[1] = 2;
    state.members.emplace_back();
    state.begin_snapshot(4);
    CHECK(state.members.empty() && state.types[1] == 2 && state.types[3] == -1);
}

void services() {
    alamo::sim::BattleSettings settings;
    settings.parallel_min = 13;
    settings.streams = 4;
    alamo::sim::BattleServices state(settings);
    CHECK(state.parallel_min == 13);
    CHECK(state.uses_stream(2) && !state.uses_stream(1));
}

void economy() {
    alamo::sim::BattleEconomy state;
    state.begin_frame(3);
    state.credit(2, 4.0f);
    state.credit(2, 5.0f);
    state.credit(-1, 20.0f);
    state.credit(3, 10.0f);
    CHECK(state.frame_income[2] == 9.0f);
    state.begin_frame(3);
    CHECK(state.frame_income[2] == 0.0f);
}

void l1_state() {
    alamo::sim::BattleL1 state;
    CHECK(!state.has_activity());
    CHECK(!state.has_bombing_run(1));
    state.runs.emplace_back().player = 1;
    CHECK(!state.has_bombing_run(1));
    state.runs.back().enabled = true;
    CHECK(state.has_bombing_run(1) && !state.has_bombing_run(0));
    CHECK(!state.enabled_bombardment(1));
    auto& record = state.bombard.emplace_back();
    record.player = 1;
    CHECK(!state.enabled_bombardment(1));
    record.enabled = true;
    CHECK(state.enabled_bombardment(1) == &record && !state.enabled_bombardment(0));
    state.disable_engines(7, -1.0f, 10);
    CHECK(state.has_activity() && !state.engines.online(7));
    CHECK(state.engines.reenable_frame(7) == 0);
    alamo::sim::BattleL1 timed;
    timed.disable_engines(8, 2.0f, 10);
    CHECK(timed.has_activity() && timed.engines.reenable_frame(8) == 70);
}

void pad_state() {
    alamo::sim::BattlePads pads;
    CHECK(!pads.has_activity() && !pads.find(5));
    CHECK(!pads.lookup(5, false) && !pads.has_activity());
    pads.lookup(5, true)->builder = 2;
    pads.lookup(3, true);
    CHECK(pads.has_activity());
    CHECK(pads.all().size() == 2 && pads.all().front().pad == 3);
    CHECK(pads.find(5) && pads.find(5)->builder == 2);
    CHECK(!pads.find_by_child(alamo::objects::kNoObjectId));
    CHECK(!pads.find_by_child(8));
    pads.lookup(3, false)->built = 8;
    CHECK(pads.find_by_child(8) == pads.find(3));
    pads.lookup(5, false)->built = 8;
    CHECK(std::as_const(pads).find_by_child(8) == pads.find(5));
    pads.record_level(5, 3);
    pads.record_level(5, 8);
    CHECK(pads.level(5) == 3 && pads.level(9) == 0);

    std::vector<alamo::sim::BattlePads::PadRecord> records{{.type = 1}, {.type = 2}, {.type = 1}, {.type = 3}};
    pads.bind_records(&records, true);
    const std::vector<uint32_t> expected{1, 2};
    CHECK(pads.setup_types(3) == expected);
    pads.bind_records(&records, false);
    records.clear();
    CHECK(pads.setup_types(3) == expected);
}

void weather_state() {
    alamo::sim::BattleWeather weather;
    weather.set_environment(2);
    CHECK(weather.environment() == 2 && weather.needs_start());
    CHECK(!weather.begin_scenario());
    CHECK(!weather.needs_start());
    weather.set_environment(1);
    CHECK(weather.needs_start());
    CHECK(weather.begin_scenario());
    CHECK(!weather.needs_start());
}

void battle_host() {
    alamo::sim::BattleHostState host;
    CHECK(!host.used && !host.has_attrition(2));
    host.add_attrition(2);
    host.add_attrition(1);
    host.add_attrition(2);
    CHECK(host.used && host.has_attrition(1) && host.attrition_ids.size() == 2);
    CHECK(host.attrition_ids.front() == 2);
    host.add_ramp(4, 0.5f);
    host.add_ramp(2, 0.25f);
    CHECK(host.ramps.size() == 2 && host.ramps.front().id == 2);
    alamo::sim::BattleHostState lead;
    lead.register_lead(8, 1);
    CHECK(lead.used && lead.lead_object() == 8 && lead.lead_participant == 1);
    host.record_removal({2, 3, 4, true});
    CHECK(host.removal_records().size() == 1 && host.removal_records().front().survived);
}

void fleet_orders() {
    alamo::sim::BattleFleet fleet;
    CHECK(!fleet.tight(1));
    fleet.set_cohesion(1, true);
    fleet.set_cohesion(8, true);
    CHECK(fleet.tight(1) && !fleet.tight(8));
    CHECK(fleet.orders_empty() && !fleet.queue_used);
    const alamo::objects::ObjectId ids[] = {9, 4, 2};
    const auto now = fleet.enqueue(ids, {}, [](auto id) { return id != 4; });
    CHECK(now.size() == 1 && now.front() == 4);
    CHECK(fleet.queue_used && !fleet.find_queue(4));
    CHECK(fleet.enqueue(ids, {}, [](auto) { return false; }).size() == 1);
    const auto* queue = fleet.find_queue(9);
    CHECK(queue && queue->orders.size() == 2 && queue->orders.front().group == 1 && queue->orders.back().group == 2);
    fleet.clear_queues(ids);
    CHECK(fleet.orders_empty() && fleet.queue_used);
}

void formations() {
    alamo::sim::BattleFighters fighters;
    CHECK(!fighters.find(7));
    fighters.replace({.key = 7, .flags = 3});
    fighters.replace({.key = 3});
    CHECK(fighters.find(7) && fighters.find(7)->flags == 3);
    fighters.replace({.key = 7, .goal_object = 8});
    CHECK(fighters.find(7) && fighters.find(7)->flags == 0 && fighters.find(7)->goal_object == 8);
    CHECK(fighters.records.size() == 2 && fighters.records.front().key == 3);
    fighters.erase(7);
    CHECK(!fighters.find(7) && fighters.find(3));
    int reads = 0;
    auto ranges = [&] {
        ++reads;
        return std::array<float, 4>{1, 2, 3, 4};
    };
    fighters.fill_ranges(2, 3, ranges);
    fighters.fill_ranges(2, 3, ranges);
    CHECK(reads == 1 && fighters.ranges(2) && (*fighters.ranges(2))[3] == 4);
    fighters.fill_ranges(3, 2, ranges);
    CHECK(reads == 1 && !fighters.ranges(2));

    alamo::sim::BattleLandFormations land;
    land.replace({.mover = 10, .wait = true});
    land.replace({.mover = 1});
    CHECK(land.find(10) && land.find(10)->wait);
    land.replace({.mover = 10, .goal_z = 5});
    CHECK(land.find(10) && !land.find(10)->wait && land.find(10)->goal_z == 5);
    CHECK(land.all().size() == 2 && land.all().front().mover == 1);
    land.erase(10);
    CHECK(!land.find(10) && land.find(1));
}

void container_lookup() {
    alamo::sim::BattleTeams teams;
    teams.add_container({.id = 6});
    teams.add_container({.id = 6});
    CHECK(teams.find_container(6) == &teams.containers[0]);
    teams.containers.push_back({.id = 1 << 23});
    teams.containers.push_back({.id = 8});
    CHECK(teams.find_container(8) == &teams.containers[3]);  // partial index
    teams.index_containers();
    CHECK(teams.find_container(6) == &teams.containers[0]);
    CHECK(teams.find_container(1 << 23) == &teams.containers[2]);
    CHECK(!teams.find_container(5));
    teams.containers = {{.id = 9}};
    teams.index_containers();
    CHECK(!teams.find_container(6));
    CHECK(teams.find_container(9) == &teams.containers[0]);
}

void deployment_hooks() {
    alamo::sim::BattleDeployment deployment;
    CHECK(!deployment.held(true));
    int calls = 0;
    deployment.arrival_hold = [&calls] { ++calls; return true; };
    CHECK(!deployment.held(false) && calls == 0);
    CHECK(deployment.held(true) && calls == 1);

    alamo::sim::BattleCallbacks callbacks;
    float balance = 2;
    callbacks.set_credit_hooks([&balance](int32_t) { return balance; },
                               [&balance](int32_t, float amount) { balance += amount; }, {});
    callbacks.credits_add(1, 5);
    CHECK(callbacks.credits_get(1) == 7 && !callbacks.credits_add_notify);

    alamo::sim::BattleProduction production;
    production.set_galactic_upgrades({{1, 4}}, false);
    CHECK(!production.ga_spawn && production.ga_upgrades.size() == 1);
}

}  // namespace

ALAMO_TEST_MAIN("alamo_sim_battle_component_tests") {
    fog_cells();
    victory_timer();
    spawners();
    capture();
    clash();
    avoidance();
    services();
    economy();
    l1_state();
    pad_state();
    weather_state();
    battle_host();
    fleet_orders();
    formations();
    deployment_hooks();
    container_lookup();
    return alamo::test::report("alamo_sim_battle_component_tests");
}
