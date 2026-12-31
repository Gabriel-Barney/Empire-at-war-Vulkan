// alamo_ai_tactical_readings_tests (no framework; non-zero exit on failure).
// A1 t01 (legacy docs/re/A1_READINGS.md): the settled threat-grid and free-store readings.
//   13  nFow rounds away from zero (ceil), clamped 0..512
//   14  the UnitAI data-pack stamps (two synced draws) and the first re-projection check at the first service,
//       then +300 per service without re-basing (catch up)
//   15  destroyed objects leave every player's memory lists [port]
//   6   free-store admission: land (0x690a10) and the separate space list (0x6904b0)
//   9   FreeStoreService first eligible at F = 600 (then 1200), On_Unit_Service at F = 61
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "alamo/ai/tactical/exclusion.hpp"
#include "alamo/ai/tactical/free_store.hpp"
#include "alamo/ai/tactical/perception_world.hpp"
#include "alamo/ai/tactical/threat_grid.hpp"
#include "alamo/core/sim_rng.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"

using namespace alamo;
using namespace alamo::ai::tactical;

using ::alamo::test::g_fail;

// ---------------------------------------------------------------- 13 nFow
static ThreatGridConfig land_cfg() {
    ThreatGridConfig c;
    c.fog_cells_per_threat_cell = 4;
    c.desired_fow_cell_size = 15.0f;
    c.threat_range_cap = 500.0f;
    return c;
}

static void test_fow_rounding() {
    TacticalPerceptionGrid g;
    // 1200 / 15 = 80 exactly: no extra cell
    g.init(TacticalMode::Land, {0.0f, 0.0f, 1200.0f, 1200.0f}, 1, land_cfg());
    CHECK(g.fow_x() == 80 && g.nx() == 20 && g.fow_y() == 80);
    // 1205 / 15 = 80.33: ceil -> 81 (round-to-nearest gave 80) -> 21 threat cells
    g.init(TacticalMode::Land, {0.0f, 0.0f, 1205.0f, 1200.0f}, 1, land_cfg());
    CHECK(g.fow_x() == 81 && g.nx() == 21 && g.fow_y() == 80 && g.ny() == 20);
    CHECK(g.cell_w() == 1205.0f / 21.0f);
    // 1 / 15 = 0.067: ceil -> 1 (round-to-nearest gave 0, an empty grid)
    g.init(TacticalMode::Land, {0.0f, 0.0f, 1.0f, 1.0f}, 1, land_cfg());
    CHECK(g.valid() && g.fow_x() == 1 && g.nx() == 1 && g.ny() == 1);
    // 7680 / 15 = 512 exactly; 7681 / 15 = 512.07 -> 513 -> clamped to 512
    g.init(TacticalMode::Land, {0.0f, 0.0f, 7680.0f, 7681.0f}, 1, land_cfg());
    CHECK(g.fow_x() == 512 && g.fow_y() == 512 && g.nx() == 128 && g.ny() == 128);
    // empty extent: no grid
    g.init(TacticalMode::Land, {0.0f, 0.0f, 0.0f, 100.0f}, 1, land_cfg());
    CHECK(!g.valid() && g.fow_x() == 0);
}

// ---------------------------------------------------------------- world for 14 / 15
// Players: 0 AI, 1 human, enemies. Map 0..1200 (20 x 20 threat cells of 60).
static PerceptionWorld make_world() {
    PerceptionWorld w;
    w.mode = TacticalMode::Land;
    w.map = {0.0f, 0.0f, 1200.0f, 1200.0f};
    for (int i = 0; i < 2; ++i) {
        PerceptionPlayerInfo p;
        p.id = i + 1;
        p.faction = i == 0 ? "Empire" : "Rebel";
        p.is_human = i == 1;
        w.players.push_back(p);
    }
    w.relation = {0, 1, 1, 0};
    PerceptionType t;
    t.name = "Tank";
    t.category = 0x2;
    t.combat_power = 100.0f;
    w.types.push_back(t);
    return w;
}

static PerceptionObject make_unit(int32_t id, int32_t owner, float x, float y) {
    PerceptionObject o;
    o.id = id;
    o.owner = owner;
    o.type = 0;
    o.has_unit_ai = true;
    o.position = {x, y, 0.0f};
    o.transform[3] = x;
    o.transform[7] = y;
    o.combat_power = 100.0f;
    o.max_attack_range = 50.0f;
    return o;
}

static void nudge(PerceptionObject& o) {  // a transform change of one unit in x
    o.position.x += 1.0f;
    o.transform[3] = o.position.x;
}

// ---------------------------------------------------------------- 14 data-pack stamps, first check
static void test_unit_ai_stamps() {
    // two range_int draws in order: +0x20 from Get_Int(0, 300), then +0x34 from Get_Int(0, 150)
    SimRng a(12345u), b(12345u);
    for (uint32_t f : {0u, 1u, 299u, 1000u, 54321u}) {
        const UnitAiStamps s = draw_unit_ai_stamps(a, f);
        const int32_t r1 = b.range_int(0, 300), r2 = b.range_int(0, 150);
        const auto fi = static_cast<int32_t>(f);
        CHECK(s.reprojection_check == fi + r1 - 300 && s.second == fi + r2 - 150);
        CHECK(a == b);  // same state and draw count: exactly the two draws
        CHECK(s.reprojection_check <= fi && s.reprojection_check >= fi - 300);
        CHECK(s.second <= fi && s.second >= fi - 150);
    }
    // the stamps cover the whole [F - spread, F] range over many objects
    SimRng r(7u);
    bool lo = false, hi = false;
    for (int i = 0; i < 20000; ++i) {
        const UnitAiStamps s = draw_unit_ai_stamps(r, 500);
        lo = lo || s.reprojection_check == 200;
        hi = hi || s.reprojection_check == 500;
    }
    CHECK(lo && hi);

    PerceptionWorld w = make_world();
    w.objects.push_back(make_unit(1, 0, 300.0f, 300.0f));
    w.objects.push_back(make_unit(2, 0, 600.0f, 600.0f));
    w.objects.push_back(make_unit(3, 0, 900.0f, 900.0f));
    w.objects.push_back(make_unit(4, 0, 900.0f, 300.0f));
    w.index();
    TacticalPerceptionGrid g;
    g.init(TacticalMode::Land, w.map, 2, land_cfg());

    // stamp F - 250 at F = 1000: the first service (F = 1000) runs the check, then 1050, 1350, ...
    CHECK(g.register_object(w, 1, 750));
    nudge(w.objects[0]);
    CHECK(g.service_object(w, 1, 1000));   // first service: check, moved -> re-projected; stamp 1050
    nudge(w.objects[0]);
    CHECK(!g.service_object(w, 1, 1049));  // gate closed
    CHECK(g.service_object(w, 1, 1050));   // stamp 1050 -> 1350
    nudge(w.objects[0]);
    CHECK(!g.service_object(w, 1, 1349));
    CHECK(g.service_object(w, 1, 1350));

    // an unmoved object: the check runs but nothing is re-projected; the stamp still advances
    CHECK(g.register_object(w, 2, 1000));
    CHECK(!g.service_object(w, 2, 1000));  // check at the first service, same transform; stamp 1300
    nudge(w.objects[1]);
    CHECK(!g.service_object(w, 2, 1299));
    CHECK(g.service_object(w, 2, 1300));

    // catch-up: a stamp far behind advances one step (300) per service, not re-based on F
    CHECK(g.register_object(w, 3, 400));
    nudge(w.objects[2]);
    CHECK(g.service_object(w, 3, 1000));   // 400 -> 700
    nudge(w.objects[2]);
    CHECK(g.service_object(w, 3, 1001));   // 700 <= 1001 -> 1000
    nudge(w.objects[2]);
    CHECK(g.service_object(w, 3, 1002));   // 1000 <= 1002 -> 1300
    nudge(w.objects[2]);
    CHECK(!g.service_object(w, 3, 1003));  // 1300 > 1003
    CHECK(g.service_object(w, 3, 1300));

    // a stamp before frame 0 (object created at F < 300)
    TacticalPerceptionGrid z;
    z.init(TacticalMode::Land, w.map, 2, land_cfg());
    CHECK(z.register_object(w, 4, -300));
    nudge(w.objects[3]);
    CHECK(z.service_object(w, 4, 0));   // -300 -> 0
    nudge(w.objects[3]);
    CHECK(z.service_object(w, 4, 1));   // 0 -> 300
    nudge(w.objects[3]);
    CHECK(!z.service_object(w, 4, 2));
    CHECK(z.service_object(w, 4, 300));
}

// ---------------------------------------------------------------- 15 destroyed objects [port]
static void test_destroy_memory() {
    PerceptionWorld w = make_world();
    PerceptionObject o = make_unit(1, 1, 300.0f, 300.0f);  // human-owned, hostile to player 0
    o.team_or_hide_when_fogged = true;
    w.objects.push_back(o);
    PerceptionObject e = make_unit(2, 0, 600.0f, 600.0f);  // AI-owned, hostile to player 1
    e.team_or_hide_when_fogged = true;
    w.objects.push_back(e);
    w.index();
    w.fow_active = true;
    // object 2 is fogged for the human player 1; AI player 0 never sees fog (AIUsesFogOfWarLand False)
    w.object_fogged = [](int32_t p, int32_t id) { return p == 1 && id == 2; };
    TacticalPerceptionGrid g;
    g.init(TacticalMode::Land, w.map, 2, land_cfg());
    CHECK(g.register_object(w, 1, 0) && g.register_object(w, 2, 0));
    const auto c1 = static_cast<uint32_t>(g.cell_clamped(300.0f, 300.0f));
    const auto c2 = static_cast<uint32_t>(g.cell_clamped(600.0f, 600.0f));
    // both players remember both cells
    for (int32_t p = 0; p < 2; ++p) {
        g.refog(p, c1, 5);
        g.refog(p, c2, 5);
    }
    g.service_all(w, 1);
    CHECK(g.fogged_for(2, 1) && !g.fogged_for(2, 0) && !g.fogged_for(1, 0) && !g.fogged_for(1, 1));
    CHECK(g.memory_entries(0, c2).size() == 1 && g.memory_entries(1, c2).size() == 1);
    CHECK(g.memory_entries(0, c1).size() == 1 && g.memory_entries(1, c1).size() == 1);
    // object 2 (fogged for player 1 only): the original keeps player 0's stale memory entry; the port removes both
    CHECK(g.on_object_destroyed(2));
    CHECK(g.memory_entries(0, c2).empty() && g.memory_entries(1, c2).empty() && g.live_entries(c2).empty());
    // object 1 (fogged for nobody): the original keeps every memory entry; the port removes them all
    CHECK(g.on_object_destroyed(1));
    CHECK(g.memory_entries(0, c1).empty() && g.memory_entries(1, c1).empty() && g.entry_count() == 0);
    // the memory lists hold no stale slot: a new object reusing the slot is not remembered
    w.objects.push_back(make_unit(3, 1, 900.0f, 900.0f));
    w.index();
    CHECK(g.register_object(w, 3, 2));
    CHECK(g.memory_entries(0, c1).empty() && g.memory_entries(0, c2).empty());
}

// ---------------------------------------------------------------- the attack position's square (0x4f5390)
// legacy docs/re/LUA_API.md "Attack position 0x4f5390": the four d x d squares around T, corners (x, y), (x - d, y), (x - d, y - d),
// (x, y - d); the lowest enemy force of `self` wins, the first on a tie; the result is that square's centre (z = 0).
static void test_attack_position_square() {
    PerceptionWorld w = make_world();
    w.objects.push_back(make_unit(1, 1, 700.0f, 690.0f));  // player 1's unit up and right of T: hostile to player 0
    w.index();
    TacticalPerceptionGrid g;
    g.init(TacticalMode::Land, w.map, 2, land_cfg());
    CHECK(g.register_object(w, 1, 0));
    const Vec3f t{600.0f, 600.0f, 37.0f};
    const float d = 60.0f;
    // the squares' forces as the grid answers them, independently of the function
    float force[4];
    const float cx[4] = {600.0f, 540.0f, 540.0f, 600.0f}, cy[4] = {600.0f, 600.0f, 540.0f, 540.0f};
    GridQuery q;
    q.self = 0;
    q.ally = false;
    std::vector<uint32_t> cells;
    for (int k = 0; k < 4; ++k) {
        g.rect_cells({cx[k], cy[k], cx[k] + d, cy[k] + d}, cells);
        force[k] = g.cells_force(w, cells, q);
    }
    int want = 0;
    for (int k = 1; k < 4; ++k)
        if (force[k] < force[want]) want = k;
    const AttackSquare a = attack_position_square(g, w, 0, t, d);
    std::printf("attack position square: forces %.2f %.2f %.2f %.2f -> %d (%.1f, %.1f)\n", static_cast<double>(force[0]),
                static_cast<double>(force[1]), static_cast<double>(force[2]), static_cast<double>(force[3]), a.index,
                static_cast<double>(a.centre.x), static_cast<double>(a.centre.y));
    CHECK(force[0] > 0.0f && force[0] > force[2]);  // the enemy's footprint reaches the first square, not the third
    CHECK(a.index == want && a.index != 0 && a.threat == force[want]);
    CHECK(a.centre.x == cx[want] + 30.0f && a.centre.y == cy[want] + 30.0f && a.centre.z == 0.0f);
    // the owner's own unit is no threat to it: every square 0, the first wins the tie
    const AttackSquare own = attack_position_square(g, w, 1, t, d);
    CHECK(own.index == 0 && own.threat == 0.0f && own.centre.x == 630.0f && own.centre.y == 630.0f);
    // d = 0: four empty squares at T, the first wins
    const AttackSquare zero = attack_position_square(g, w, 0, t, 0.0f);
    CHECK(zero.centre.x == 600.0f && zero.centre.y == 600.0f);
}

// ---------------------------------------------------------------- the FindTarget force memo
// begin_force_memo / end_force_memo: inside the scope cell_force answers from the cells' cached (object, term) lists; the
// results must be the very same floats as the walk, for every exclusion, and the walk must be back after the scope.
static void test_force_memo_exact(bool fog) {
    PerceptionWorld w = make_world();
    const float xs[] = {600.0f, 615.0f, 590.0f, 640.0f, 605.0f};
    for (int32_t i = 0; i < 5; ++i) {
        w.objects.push_back(make_unit(10 + i, 1, xs[i], 600.0f + 7.0f * static_cast<float>(i)));  // player 1, overlapping
        w.objects.back().health = 0.3f + 0.13f * static_cast<float>(i);
    }
    for (int k = 0; k < 3; ++k) {  // unit 12 has an entry per weapon hard point: several terms of one id in a cell
        PerceptionHardPoint hp;
        hp.type = 5;
        hp.weapon_range = 40.0f + 10.0f * static_cast<float>(k);
        hp.power = 17.0f + 5.3f * static_cast<float>(k);
        w.objects[2].hard_points.push_back(hp);
    }
    w.objects.push_back(make_unit(20, 0, 620.0f, 610.0f));  // player 0's own unit in the same cells
    w.objects[1].team_or_hide_when_fogged = fog;
    w.index();
    auto cfg = land_cfg();
    if (fog) {  // player 0 sees with fog: unit 11 is hidden from it, and it remembers every cell (the entries count twice)
        cfg.ai_uses_fog_of_war = true;
        w.fow_active = true;
        w.object_fogged = [](int32_t p, int32_t id) { return p == 0 && id == 11; };
    }
    TacticalPerceptionGrid g;
    g.init(TacticalMode::Land, w.map, 2, cfg);
    for (int32_t i = 0; i < 5; ++i) CHECK(g.register_object(w, 10 + i, 0));
    CHECK(g.register_object(w, 20, 0));
    if (fog)
        for (uint32_t c = 0; c < g.cell_count(); ++c) g.refog(0, c, 1);
    g.service_all(w, 1);
    const auto centre = static_cast<uint32_t>(g.cell_clamped(605.0f, 605.0f));
    CHECK(g.fogged_for(11, 0) == fog);
    CHECK(g.memory_entries(0, centre).empty() == !fog);
    CHECK(g.entry_count() >= 8);
    std::vector<uint32_t> cells;
    g.rect_cells({500.0f, 500.0f, 750.0f, 750.0f}, cells);
    const int32_t excludes[] = {-1, 10, 12, 14, 20, 99};
    float walked[2][6], memo[2][6];
    auto run = [&](float (&out)[2][6]) {
        for (int a = 0; a < 2; ++a)
            for (int k = 0; k < 6; ++k) {
                GridQuery q;
                q.self = 0;
                q.ally = a == 1;
                q.attenuator = 0.5f;
                q.exclude = excludes[k];
                out[a][k] = g.cells_force(w, cells, q);
            }
    };
    run(walked);
    g.begin_force_memo();
    run(memo);
    run(memo);  // second pass: every cell from the memo
    g.end_force_memo();
    for (int a = 0; a < 2; ++a)
        for (int k = 0; k < 6; ++k) CHECK(std::memcmp(&walked[a][k], &memo[a][k], sizeof(float)) == 0);
    CHECK(walked[0][0] > walked[0][1] && walked[0][1] > 0.0f && walked[1][0] > 0.0f && walked[1][4] == 0.0f);
    // after the scope a changed world is walked again (no stale memo)
    w.objects[0].health = 1.0f;
    GridQuery q;
    q.self = 0;
    q.ally = false;
    q.attenuator = 0.5f;
    CHECK(g.cells_force(w, cells, q) != walked[0][0]);
}

// ---------------------------------------------------------------- 6 free-store admission
static void test_admission() {
    // land: a TEAM with a locomotor owned by the AI
    FreeStoreObjectInfo land;
    land.owned_by_player = true;
    land.has_locomotor = true;
    land.is_team = true;
    CHECK(land_free_store_admits(land));
    auto land_refuses = [&](auto mutate) {
        FreeStoreObjectInfo x = land;
        mutate(x);
        return !land_free_store_admits(x);
    };
    CHECK(land_refuses([](FreeStoreObjectInfo& x) { x.type_create_team = true; }));
    CHECK(land_refuses([](FreeStoreObjectInfo& x) { x.is_transport = true; }));
    CHECK(land_refuses([](FreeStoreObjectInfo& x) { x.type_category_bit_5f = true; }));  // DUMMY_GROUND_STRUCTURE
    CHECK(land_refuses([](FreeStoreObjectInfo& x) { x.type_is_dummy = true; }));
    CHECK(land_refuses([](FreeStoreObjectInfo& x) { x.has_locomotor = false; }));
    CHECK(land_refuses([](FreeStoreObjectInfo& x) { x.has_indigenous_or_explosion = true; }));
    CHECK(land_refuses([](FreeStoreObjectInfo& x) { x.team_has_bit_20 = true; }));  // INDIGENOUS member type
    CHECK(land_refuses([](FreeStoreObjectInfo& x) { x.type_bit_5b = true; }));      // DUMMY_GROUND_BASE
    CHECK(land_refuses([](FreeStoreObjectInfo& x) { x.owned_by_player = false; }));
    CHECK(land_refuses([](FreeStoreObjectInfo& x) { x.type_stay_in_transport = true; }));
    CHECK(land_refuses([](FreeStoreObjectInfo& x) { x.subobject_f8_nonempty = true; }));
    CHECK(land_refuses([](FreeStoreObjectInfo& x) { x.in_mode_manager_set = true; }));  // bombing-run manager
    CHECK(land_refuses([](FreeStoreObjectInfo& x) { x.dead_or_removing = true; }));
    CHECK(land_refuses([](FreeStoreObjectInfo& x) { x.in_world = false; }));
    {
        FreeStoreObjectInfo x = land;
        x.is_team = false;
        x.team_has_bit_20 = true;  // the member test applies to TEAMs only
        x.is_starship_combatant = true;
        CHECK(land_free_store_admits(x));
        // a dummy with LOBBING_SUPERWEAPON qualifies (Is_Dummy belongs to the second branch), also without a
        // locomotor and with DUMMY_GROUND_STRUCTURE
        x = land;
        x.is_team = false;
        x.has_locomotor = false;
        x.type_is_dummy = true;
        x.type_category_bit_5f = true;
        x.has_lobbing_superweapon = true;
        CHECK(land_free_store_admits(x));
        // the space-only facts do not affect land
        x = land;
        x.type_squadron_member = x.type_company_member = x.type_dummy_orbital_structure = true;
        x.type_dummy_star_base = x.has_tactical_super_weapon = true;
        CHECK(land_free_store_admits(x));
        // SPECIAL_WEAPON is not a land qualifier
        x = land;
        x.is_team = false;
        x.has_special_weapon = true;
        CHECK(!land_free_store_admits(x));
    }

    // space: a STARSHIP_COMBATANT with a locomotor owned by the AI
    FreeStoreObjectInfo space;
    space.owned_by_player = true;
    space.has_locomotor = true;
    space.is_starship_combatant = true;
    CHECK(space_free_store_admits(space));
    auto space_refuses = [&](auto mutate) {
        FreeStoreObjectInfo x = space;
        mutate(x);
        return !space_free_store_admits(x);
    };
    CHECK(space_refuses([](FreeStoreObjectInfo& x) { x.type_squadron_member = true; }));
    CHECK(space_refuses([](FreeStoreObjectInfo& x) { x.type_company_member = true; }));
    CHECK(space_refuses([](FreeStoreObjectInfo& x) { x.type_is_dummy = true; }));
    CHECK(space_refuses([](FreeStoreObjectInfo& x) { x.has_locomotor = false; }));
    CHECK(space_refuses([](FreeStoreObjectInfo& x) { x.is_starship_combatant = false; }));
    CHECK(space_refuses([](FreeStoreObjectInfo& x) { x.type_dummy_orbital_structure = true; }));
    CHECK(space_refuses([](FreeStoreObjectInfo& x) { x.type_dummy_star_base = true; }));
    CHECK(space_refuses([](FreeStoreObjectInfo& x) { x.has_tactical_super_weapon = true; }));
    CHECK(space_refuses([](FreeStoreObjectInfo& x) { x.owned_by_player = false; }));
    CHECK(space_refuses([](FreeStoreObjectInfo& x) { x.subobject_f8_nonempty = true; }));
    CHECK(space_refuses([](FreeStoreObjectInfo& x) { x.dead_or_removing = true; }));
    CHECK(space_refuses([](FreeStoreObjectInfo& x) { x.in_world = false; }));
    {
        // none of the land-only tests apply in space
        FreeStoreObjectInfo x = space;
        x.is_transport = true;
        x.type_create_team = true;
        x.type_stay_in_transport = true;
        x.has_indigenous_or_explosion = true;
        x.type_bit_5b = true;
        x.type_category_bit_5f = true;
        x.in_mode_manager_set = true;
        CHECK(space_free_store_admits(x));
        x.is_starship_combatant = false;
        x.is_team = true;
        x.team_has_bit_20 = true;
        CHECK(space_free_store_admits(x));  // TEAM with a locomotor qualifies too
        // SPECIAL_WEAPON qualifies alone: dummy, no locomotor, not a combatant
        x = space;
        x.is_starship_combatant = false;
        x.has_locomotor = false;
        x.type_is_dummy = true;
        x.has_special_weapon = true;
        CHECK(space_free_store_admits(x));
        x.has_tactical_super_weapon = true;  // ... but the later tests still refuse
        CHECK(!space_free_store_admits(x));
        // LOBBING_SUPERWEAPON is not a space qualifier
        x = space;
        x.is_starship_combatant = false;
        x.has_lobbing_superweapon = true;
        CHECK(!space_free_store_admits(x));
    }
}

// ---------------------------------------------------------------- 9 service timing
static void test_service_timing() {
    TacticalFreeStore fs;
    CHECK(fs.admit(5, 1));
    FreeStoreServiceStep step;
    // every frame: the first eligible frames
    {
        FreeStoreSchedule s = busy_tactical_schedule();
        std::vector<uint32_t> svc, unit;
        for (uint32_t f = 0; f <= 1260; ++f) {
            free_store_service(s, fs, f, step);
            if (step.run_service) svc.push_back(f);
            if (step.run_unit_service && unit.size() < 2) unit.push_back(f);
        }
        CHECK(svc == (std::vector<uint32_t>{600, 1200}));  // now(600) = 20.0000019 > 20; not 599
        CHECK(unit.size() == 2 && unit[0] == 61);           // now(60) is exactly 2.0: not passed
        CHECK(unit[1] == 121);                               // now(121) - now(61) = 2.0000002 > 2 (float clock)
        std::printf("free store (every frame): FreeStoreService at F = %u, %u; On_Unit_Service from F = %u, %u\n", svc[0],
                    svc[1], unit[0], unit[1]);
    }
    CHECK(free_store_mode_time(600) == 20.0000019f && free_store_mode_time(1200) == 40.0000038f);
    CHECK(free_store_mode_time(60) == 2.0f && free_store_mode_time(599) < 20.0f);
    CHECK(free_store_mode_time(1) == 0.033333335f);
    // Execution services every 3 frames from F = 0: the next service at or after those frames
    {
        FreeStoreSchedule s = busy_tactical_schedule();
        std::vector<uint32_t> svc;
        uint32_t unit0 = 0;
        for (uint32_t f = 0; f <= 1806; f += 3) {
            free_store_service(s, fs, f, step);
            if (step.run_service) svc.push_back(f);
            if (step.run_unit_service && unit0 == 0) unit0 = f;
        }
        // now(1800) - now(1200) is exactly 20.0, which does not pass the strict test: the third service is at 1803
        CHECK(svc == (std::vector<uint32_t>{600, 1200, 1803}) && unit0 == 63);
    }
    // another cadence phase (Execution on F = 1 mod 3): 601 and 61
    {
        FreeStoreSchedule s = busy_tactical_schedule();
        uint32_t svc0 = 0, unit0 = 0;
        for (uint32_t f = 1; f <= 700; f += 3) {
            free_store_service(s, fs, f, step);
            if (step.run_service && svc0 == 0) svc0 = f;
            if (step.run_unit_service && unit0 == 0) unit0 = f;
        }
        CHECK(svc0 == 601 && unit0 == 61);
    }
}

// ---------------------------------------------------------------- #687 exclusion ranges
// The #687 RE comments (0x58dd10 HARASS, 0x58e8e0 AVOID_DANGER [H]): both act only with a positive range on a unit that is
// not moving (0x39ade0): Harass_Enemy_Exclusion_Range (type +0x204c) / Avoid_Enemy_Exclusion_Range (+0x2050). Harass moves to enemy + normalize(map_centre - enemy) x the enemy's weapon range (0x3749d0),
// clamped to the map box (mode +0x208).
// ledger: verifies GameObjectType.Harass_Enemy_Exclusion_Range
// ledger: verifies GameObjectType.Avoid_Enemy_Exclusion_Range
static void test_exclusion_ranges() {
    CHECK(exclusion_active(300.0f, false));
    CHECK(!exclusion_active(300.0f, true));  // a movement order in progress
    CHECK(!exclusion_active(0.0f, false));   // the type sets no range
    const ExclusionVec2 c{1000.0f, 1000.0f}, half{1000.0f, 1000.0f};
    ExclusionVec2 p = harass_point({400.0f, 1000.0f}, c, half, 250.0f);  // west of the centre: 250 towards it
    CHECK(p.x == 650.0f && p.y == 1000.0f);
    p = harass_point({1000.0f, 1900.0f}, c, half, 2500.0f);  // past the far edge: clamped to the box
    CHECK(p.x == 1000.0f && p.y == 0.0f);
    p = harass_point({1000.0f, 1000.0f}, c, half, 250.0f);  // on the centre: no direction
    CHECK(p.x == 1000.0f && p.y == 1000.0f);
}

ALAMO_TEST_MAIN("alamo_ai_tactical_readings_tests") {
    test_fow_rounding();
    test_unit_ai_stamps();
    test_destroy_memory();
    test_attack_position_square();  // mcx6 t06
    test_force_memo_exact(false);
    test_force_memo_exact(true);
    test_admission();
    test_service_timing();
    test_exclusion_ranges();  // #687
    if (g_fail) {
        std::printf("alamo_ai_tactical_readings_tests: %d failure(s)\n", g_fail);
        return 1;
    }
    std::printf("alamo_ai_tactical_readings_tests: OK\n");
    return 0;
}
