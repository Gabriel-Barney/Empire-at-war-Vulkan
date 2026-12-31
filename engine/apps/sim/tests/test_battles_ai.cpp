// test_battles_ai: main() (tests live in the topic files, shared code in test_battles_ai_common.hpp).
#include "test_battles_ai_common.hpp"


#include "alamo/sim/lane_host_writes.hpp"
#include "alamo/test/runner.hpp"

// Independent save-format checks for the worker batch fixture.
static_assert(static_cast<uint8_t>(HostOp::Teleport) == 77);
static_assert(static_cast<uint8_t>(HostOp::FaceImmediate) == 88);

static void test_lane_host_writes(const Data& data) {
    objects::IdCounter ids;
    objects::ObjectStore store(objects::ModeKind::Space, objects::StoreKind::Primary, data.types, &ids);
    const auto ship = store.create({.type = data.types.resolve_name("S10_Corvette"), .owner = 1});
    std::vector<lua::LaneWrite> queued;
    LaneHostWrites writes;
    bool view = true;
    writes.connect([&] { return view; }, [&](const lua::LaneWrite& w) { queued.push_back(w); });
    lua::ScriptHooks hooks;
    int calls = 0;
    hooks.teleport = [&](objects::ObjectHandle unit, Vec3 p, Vec3 facing) {
        CHECK(unit == ship && p.x == 12 && facing.y == 1);
        ++calls;
    };
    writes.bind_movement(hooks, [&]() -> const objects::ObjectStore& { return store; });
    hooks.teleport(ship, {12, 4, 0}, {0, 1, 0});
    CHECK(queued.size() == 1 && calls == 0);
    if (queued.empty()) return;
    CHECK(queued.front().owner == 1 && queued.front().op == static_cast<lua::LaneWriteOp>(HostOp::Teleport));
    view = false;
    writes.apply(queued.front(), store);
    CHECK(calls == 1);
    hooks.teleport(ship, {12, 4, 0}, {0, 1, 0});
    CHECK(queued.size() == 1 && calls == 2);

    bool available = true;
    hooks.bombing_run_available = [&](int32_t p) { return available && p == 1; };
    hooks.bombardment_available = [](int32_t) { return false; };
    hooks.bombing_run = [&](int32_t p, Vec3 pos) {
        CHECK(p == 1 && pos.x == 7);
        ++calls;
        return false;
    };
    hooks.set_bombardment_disabled = [&](int32_t p, bool on) { CHECK(p == 0 && on); ++calls; };
    hooks.force_weather = [&] { ++calls; return false; };
    writes.bind_strikes(hooks);
    writes.bind_environment(hooks);
    writes.capture_strikes({0, 1});
    available = false;
    view = true;
    CHECK(hooks.bombing_run_available(1));
    CHECK(hooks.bombing_run(1, {7, 0, 0}));
    CHECK(!hooks.orbital_bombardment(0, {}));
    hooks.set_bombardment_disabled(0, true);
    CHECK(hooks.force_weather());
    const auto snapshot = [&]() -> const objects::ObjectStore& { return store; };
    const auto unexpected = [](const auto&, auto, const auto&) { CHECK(false); };
    auto fog = writes.bind_fog(snapshot, unexpected, [&](const auto& w, auto unit, const auto&) {
        CHECK(unit == ship && w.owner == 0 && w.seconds == 5);
        ++calls;
    }, unexpected);
    LaneHostWrites::Switch spawn;
    writes.bind_switch(HostOp::GarrisonSpawn, &spawn, snapshot, [&](const auto& w, auto unit, const auto&) {
        CHECK(unit == ship && w.owner == 1 && w.on);
        ++calls;
    });
    fog(2, 0, ship, 5);  // Temporary_Reveal in the Lua fog bridge
    spawn(ship, true);
    CHECK(queued.size() == 7 && calls == 2);
    view = false;
    CHECK(!hooks.bombing_run_available(1));
    for (size_t i = 1; i < queued.size(); ++i) writes.apply(queued[i], store);
    CHECK(calls == 7);
}

// S7 t22 / t25 (FIGHTER_FLYING §4.10 A, TACTICAL_COMBAT §2.8 "Targets of opportunity"): the response-range test 0x4160a0.

ALAMO_TEST_MAIN_ARGS("alamo_sim_battle_ai_tests") {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    g_temp_prefix = "alamo_sim_battle_ai_tests";
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--regen") g_regen = true;
        if (std::string(argv[i]) == "--hero-clash") return hero_clash_worker_check(argc, argv);  // s78n t06 review
    }
    auto d = make_data();
    if (argc == 2 && std::string_view(argv[1]) == "--owner-change") {
        test_battle_ai_orders(*d);
        return g_fail ? 1 : 0;
    }
    test_lane_host_writes(*d);
    std::printf("OI host: BattleAi MoveToObject, hijack_unit, AI Change_Owner\n");
    test_battle_ai_orders(*d);
    std::printf("#1529: space defender Attack_Target follows moving enemy and respects Stop hold\n");
    test_space_defender_attack_follow(*d);
    test_space_guard_follow();
    test_campaign_defender_ai();
    std::printf("refixf t02: SPACE_OBSTACLE station as a static entry, per-unit Lua orders as one group move\n");
    test_space_obstacle_orders();
    test_neutral_attack_move();  // S7 t29 / t30
    test_battle_ai_station_level(false);
    test_battle_ai_station_level(true);
    test_battle_ai_land_mode(false);
    test_battle_ai_land_mode(true);
    test_battle_ai_land_mode(true, true);
    test_battle_ai_land_mode(false, true);
    test_view_population_capacity();  // #96 t06
    std::printf("refixf t03: Find_All_Objects_Of_Type('S10_Squad') finds the TEAM containers (representative type hook)\n");
    test_battle_ai_find_team();
    std::printf("ref2 t04: the AI VMs' ObjectBridge from make_object_bridge (spawn adopted, Take_Damage / Despawn through the battle, refusals)\n");
    test_battle_ai_lifecycle();
    std::printf("q6 t28: map hint names (.ted 0x482) reach Find_Hint / Get_Hint / Find_All_Objects_With_Hint\n");
    test_battle_map_hints();
    std::printf("#816: the AI VMs' garrison, bribe-planet and ship-name hooks (live and on the AI lane)\n");
    test_ai_pose_writes();
    test_ai_garrison_hooks();
    std::printf("#816: the AI VMs' space-station special weapon hooks (live and on the AI lane)\n");
    test_ai_station_hooks();
    test_ai_hardpoint_range();
    test_ai_ability_recovery();
    test_ai_weapon_online();
    std::printf("#2585: Divert on the AI lane\n");
    test_ai_lane_divert();
    std::printf("q6: an attack ordered on a TEAM container (AI host and human order; nearest member, order ends with the container)\n");
    test_battle_attack_team();
    std::printf("a1g t04 follow-up: BattleAi::land_drop_ok (impassable / fogged / movers / enabling radius)\n");
    test_battle_ai_land_drop(*d);
    std::printf("a2h t05: the battle hosts load the tactical AI constants from GameConstants\n");
    test_tactical_ai_constants_load();
    std::printf("#222: the AI plan's escrow credits raise the AI credit notification in a campaign battle, not in a skirmish\n");
    test_battle_ai_credit_notify(*d, false);
    test_battle_ai_credit_notify(*d, true);
    std::printf("s78f t07: land team members registered with combat (TeamTargeting copy in a battle)\n");
    test_land_team_targeting();
    std::printf("s78j t03 / t04: land team SPEED = the container's value; Change_Owner spreads through the team; reserve drop facing\n");
    test_team_speed_and_owner();
    test_reserve_drop_facing(true);
    std::printf("s78k t04 / t05: convert spreads to the team container; reserve drop facing != the side's start facing\n");
    test_team_convert();
    test_reserve_drop_facing(false);
    std::printf("s78l t04: Hack / Tactical_Bribe spread to the whole team; a vehicle's landing exit ends on the landing yaw\n");
    test_team_hack_bribe(false);
    test_team_hack_bribe(true);
    for (const int variant : {0, 1, 2}) test_vehicle_thief(variant);  // without a clone type
    test_drop_extents_no_model();  // s78n t10
    {  // s78n t06 (+ review): hero clashes in a land battle (the worker-count check is its own ctest entries, --hero-clash)
        auto hd = make_data({.hack = true});
        test_hero_clash_battle(*hd);
        for (const int how : {0, 1}) test_thief_release(*hd, how);                // s78n t12 review
        for (const bool n : {false, true}) test_thief_save_load(*hd, n);          // s78n t12 review
        for (const int how : {0, 1}) test_command_kill_save_load(*hd, how);       // s78n t19
        test_thief_dies_same_tick(*hd);                                           // s78n t12 review
        test_hero_clash_garrison(*hd);
    }
    test_land_squad_container();  // s78n t03 / t09
    test_land_squad_garrison();   // s78n review
    std::printf("s78n t18 review: a squad's garrison approach, entry, stay and walk-out through a save / load; a hostile host\n");
    test_land_squad_garrison_save_load();
    std::printf("s78n t20 batch 2: a squad's approach to a garrison vehicle that drives off (HostStop, corrective move)\n");
    test_land_squad_garrison_host_stop();
    test_land_hover_garrison_death();  // s78n t20 batch 2 item 2.4
    std::printf("s78n t20 stage A: the land attack re-check (displaced squad, friendly squads on the line, save / load)\n");
    test_land_attack_blocks();
    test_land_attack_order();
    test_land_guard();  // s78n t25.4
    test_own_attack_move_self();  // #106
    test_land_move_to_object();  // s78n t26 review round 2
    test_land_attack_formation_stop();  // s78n t26 review round 2
    test_land_attack_unseen();          // s78n t26 review round 3
    std::printf("cmb1 t01 - t03: land Auto_Engage (auto attack block, leash pop), scan range while moving, Order_Attack issue path\n");
    test_land_auto_engage();
    test_land_attack_reach();  // s78n t20 review follow-ups
    test_land_death_clone_obstacle();  // s78n t20 batch 1 item 1.5
    test_vehicle_landing_exit();
    std::printf("a1i t04 / t05: land Reinforce from a landing object (spawn, carried type, unload offsets, take-off)\n");
    test_landing_drop(false);
    test_landing_drop(true);
    test_landing_drop(true, 90);  // destroyed with team 0 out
    test_landing_drop(true, 30);  // destroyed before any unit is out
    if (g_fail) {
        std::printf("%d check(s) FAILED\n", g_fail);
        return 1;
    }
    std::printf("alamo_sim_battle_ai_tests: all passed\n");
    return 0;
}
