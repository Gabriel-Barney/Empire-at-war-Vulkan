#include "test_ai_galactic_common.hpp"
#include "galactic_ai_impl.hpp"  // PlanetBuildQueue (#196)

// a2m t02 (A2K_T08_RE_ANSWERS Q2.3 step 4 TRANSPORTS_TO_ORBIT, A2L_T01_RE_ANSWERS Q8.3) [H state; M name]: Produce_Force
// to the stage launches a member that is on the stage's surface and merges it into the FleetObject (DO_TASK_FORCE_MERGE),
// so the following Move_To, which moves the FleetObject only, takes it along. Without the launch the infantry would
// stay on P2's surface and Move_To would leave it behind (the a2l saboteur break: corruption -1 instead of 6).
void test_produce_force_stage_launch() {
    const auto costly_passage = [](gal::GalacticRules& rules) {
        rules.factions[0].benefits_from_corruption = true;
        for (auto& type : rules.types) type.cheap_bribe_cost = type.expensive_bribe_cost = 1000000;
    };
    // Ready ships may stage while the second frigate is being built. Neither a departure nor a blocked
    // route should unblock the plan while that build is pending.
    for (const bool blocked : {false, true}) {
        lua::GlobalValueStore values;
        ParityWorld assembling(false, {"LossSave"}, own_p2, [&](gal::GalacticRules& rules) {
            if (blocked) costly_passage(rules);
            rules.types[tFrigate].build_time_seconds = 90;
        });
        assembling.world->set_global_values(&values);
        assembling.run(1200);
        CHECK(!assembling.sim->planets()[0].queue[1].empty());
        CHECK(values.get("ls_ready").number == 1 && values.get("ls_done").kind != lua::AiGlobalValue::Number);
        bool departed = false, refused = false;
        for (const auto& f : assembling.sim->fleets())
            if (f.alive && f.owner == 0 && (f.moving || f.planet == 2)) departed = true;
        for (const auto& d : assembling.world->decision_log())
            if (d.text.find("cannot afford") != std::string::npos) refused = true;
        CHECK(departed != blocked && refused == blocked);
    }
    // #1617: staging is not an order to attack an enemy system on the way to the rally point.
    {
        ParityWorld blocked(false, {"A2mStage"}, [](gal::GalacticSetup& s) {
            own_p2(s);
            for (auto& force : s.forces)
                if (force.planet == 1) force.player = 1;
        });
        bool crossed = false;
        for (int t = 1; t <= 1200; ++t) {
            blocked.sim->update();
            blocked.world->update_player(0, t, true, false);
            for (const auto& fleet : blocked.sim->fleets())
                if (fleet.alive && fleet.owner == 0 && fleet.moving && fleet.from == 0 && fleet.to == 1)
                    crossed = true;
        }
        bool refused = false;
        for (const AiDecision& decision : blocked.world->decision_log())
            refused = refused || decision.text.find("no staging path") != std::string::npos;
        CHECK(refused && !crossed);
    }
    // A corruption faction pays for passing an uncontrolled orbit on a multi-hop order.
    // Splitting its route would let the hero leave without enough credits.
    {
        ParityWorld toll(false, {"A2mStage"}, own_p2, costly_passage);
        bool departed = false;
        for (int t = 1; t <= 1200; ++t) {
            toll.sim->update();
            toll.world->update_player(0, t, true, false);
            for (const auto& fleet : toll.sim->fleets())
                if (fleet.moving && fleet.from == 0 && fleet.to == 1) departed = true;
        }
        bool refused = false;
        for (const auto& decision : toll.world->decision_log())
            if (decision.text.find("order move fleet") != std::string::npos && decision.text.find("cannot afford") != std::string::npos)
                refused = true;
        CHECK(refused && !departed);
    }
    lua::ObjectBridge bridge;
    ParityWorld pw(false, {"A2mStage"}, own_p2);  // P2 held: Conquer_Planet @P3 stages at P2, where an infantry waits
    lua::GlobalValueStore gv;
    pw.world->set_global_values(&gv);
    auto num = [&gv](const char* n) { const lua::AiGlobalValue v = gv.get(n); return v.kind == lua::AiGlobalValue::Number ? v.number : -1.0; };
    std::vector<std::pair<objects::ObjectHandle, int64_t>> infantry;  // unit, the planet whose surface it starts on
    for (uint32_t p = 0; p < pw.sim->planets().size(); ++p)
        for (const objects::ObjectHandle u : pw.sim->planets()[p].surface)
            if (pw.store->alive(u) && pw.store->type(u) == tInfantry && pw.sim->planets()[p].owner == 0)
                infantry.emplace_back(u, static_cast<int64_t>(p));
    objects::ObjectHandle hero;
    for (const gal::FleetState& f : pw.sim->fleets())
        if (f.alive && f.owner == 0)
            for (const objects::ObjectHandle u : f.contents)
                if (pw.store->alive(u) && pw.store->type(u) == pw.hero) hero = u;
    CHECK(static_cast<bool>(hero) && !infantry.empty());
    int32_t frame = 1;
    bool stopped_at_p1 = false;
    auto step = [&pw, &frame, &hero, &stopped_at_p1]() {
        pw.sim->update();
        // #1616: observe the stop before the AI can issue another order.
        const uint32_t f = pw.sim->fleet_containing(hero);
        if (f != gal::kNoFleet && pw.sim->fleets()[f].planet == 1 && !pw.sim->fleets()[f].moving)
            stopped_at_p1 = true;
        pw.world->update_player(0, frame, true, false);
        ++frame;
    };
    while (frame <= 30 * 400 && num("a2m_s_produced") < 0.0) step();
    CHECK(stopped_at_p1);
    CHECK(num("a2m_s_produced") == 1.0);
    // The claimed infantry is the one in the hero's fleet now.
    const uint32_t hf = pw.sim->fleet_containing(hero);
    CHECK(hf != gal::kNoFleet);
    if (hf == gal::kNoFleet) return;
    const int64_t stage = static_cast<int64_t>(pw.sim->fleets()[hf].planet);
    objects::ObjectHandle inf;
    int64_t inf_from = -1;
    for (const auto& [u, p] : infantry)
        if (pw.sim->fleet_containing(u) == hf) {
            inf = u;
            inf_from = p;
        }
    const uint32_t fo = pw.world->task_force_fleet_object(0, "MainForce");
    std::printf("produce_force stage launch: stage P%lld, infantry from P%lld's surface in the FleetObject %s (fleet %u, "
                "FleetObject %u)\n",
                static_cast<long long>(stage), static_cast<long long>(inf_from), inf ? "yes" : "no", hf, fo);
    CHECK(!pw.sim->fleets()[hf].moving && stage == 2);
    CHECK(static_cast<bool>(inf) && inf_from == stage);  // launched from the stage's surface, merged with the hero
    CHECK(fo == hf);                                     // into the FleetObject
    if (!inf) return;
    lua::AiGlobalValue go;
    go.kind = lua::AiGlobalValue::Number;
    go.number = 1.0;
    // A hero in a task force is already off the free store. Prevent_AI_Usage cannot block
    // the new admission when the plan releases its units (0x6c27d0).
    pw.world->attach_story(nullptr, nullptr, &bridge);
    CHECK(!pw.world->free_store_supply(0, pw.hero));
    bridge.state(pw.store->id(hero)).prevent_ai_usage = true;
    gv.set("a2m_s_go", go);
    while (frame <= 30 * 800 && num("a2m_s_done") < 0.0) step();
    const uint32_t hf2 = pw.sim->fleet_containing(hero), if2 = pw.sim->fleet_containing(inf);
    const int64_t hero_at = hf2 == gal::kNoFleet ? -1 : static_cast<int64_t>(pw.sim->fleets()[hf2].planet);
    std::printf("produce_force stage launch: Move_To done %.0f, hero at P%lld, infantry in its fleet %s\n", num("a2m_s_done"),
                static_cast<long long>(hero_at), hf2 == if2 ? "yes" : "no");
    CHECK(num("a2m_s_done") == 1.0);
    CHECK(pw.world->free_store_supply(0, pw.hero) == hero);
    CHECK(hf2 != gal::kNoFleet && hf2 == if2 && hero_at != stage);  // the Move_To took the launched infantry along
    pw.world->set_global_values(nullptr);
}

// a2m t05 (A2M_T04_RE_ANSWERS Q6) [H]: Land_Units lands a transport (port: a ground-kind fleet member) at the player's
// own planet, refuses to land it anywhere else, and with the surface count == Max_Ground_Forces_On_Planet lands nothing
// (The over-full case, count > max, passes Land_Units' == test, but the sim's land order then refuses the unit, so it
// is not observable end to end.)
void test_land_units_owner_rule() {
    struct Result {
        bool home_status = false, away_status = false, done = false;
        int64_t home_landed = 0;   // frames the infantry spent on P0's surface after the first launch
        int64_t end_planet = -1;   // the infantry's planet at the end (fleet at a planet)
        bool end_in_fleet = false;
    };
    const auto run_case = [](int32_t max_forces) {
        Result r;
        ParityWorld pw(false, {"A2mLand"},
                       [](gal::GalacticSetup& s) {
                           for (gal::StartingForce& f : s.forces) {
                               if (f.player == 0 && f.type == tInfantry) f.planet = 0;  // with the hero at P0
                               // #828: the frigate away from P0, so the hero's fleet is P0's only orbit fleet once
                               // the members gathered (the launches go to the shared orbit fleet, launch_and_form)
                               if (f.player == 0 && f.type == tFrigate) f.planet = 5;
                           }
                       },
                       [max_forces](gal::GalacticRules& rr) { rr.constants.max_ground_forces_on_planet = max_forces; });
        lua::GlobalValueStore gv;
        pw.world->set_global_values(&gv);
        auto num = [&gv](const char* n) { const lua::AiGlobalValue v = gv.get(n); return v.kind == lua::AiGlobalValue::Number ? v.number : -1.0; };
        objects::ObjectHandle inf;
        for (const objects::ObjectHandle u : pw.sim->planets()[0].surface)
            if (pw.store->type(u) == tInfantry) inf = u;
        CHECK(static_cast<bool>(inf));
        for (int32_t f = 1; f <= 30 * 400 && num("a2m_l_done") < 0.0; ++f) {
            pw.sim->update();
            pw.world->update_player(0, f, true, false);
            if (num("a2m_l_launched") >= 0.0 && num("a2m_l_landed") < 0.0) {
                const auto& surf = pw.sim->planets()[0].surface;
                r.home_landed += std::find(surf.begin(), surf.end(), inf) != surf.end() ? 1 : 0;
            }
        }
        r.home_status = num("a2m_l_home") == 1.0;
        r.away_status = num("a2m_l_away") == 1.0;
        r.done = num("a2m_l_done") == 1.0;
        const uint32_t fl = pw.sim->fleet_containing(inf);
        r.end_in_fleet = fl != gal::kNoFleet && !pw.sim->fleets()[fl].moving;
        r.end_planet = r.end_in_fleet ? static_cast<int64_t>(pw.sim->fleets()[fl].planet) : -1;
        pw.world->set_global_values(nullptr);
        return r;
    };
    // P0's surface holds nothing else of the Empire's ground forces once the infantry launched: count 0.
    const Result open = run_case(10), full = run_case(0);
    std::printf("land units: open home %d landed %lld away %d end planet %lld in fleet %d; full landed %lld\n",
                open.home_status ? 1 : 0, static_cast<long long>(open.home_landed), open.away_status ? 1 : 0,
                static_cast<long long>(open.end_planet), open.end_in_fleet ? 1 : 0, static_cast<long long>(full.home_landed));
    CHECK(open.done && open.home_status && open.away_status);
    CHECK(open.home_landed > 0);                                       // friendly P0: landed
    CHECK(open.end_in_fleet && open.end_planet != 0 && open.end_planet >= 0);  // the target (not the Empire's): not landed
    CHECK(full.home_status && full.home_landed == 0);                  // count 0 == max 0: nothing lands
}

// a2m t10 (A2M_T08_T10_T14_RE t10.3 / t10.8) [H]: the TF base handler raises No_Units_Remaining on every member loss
// that leaves no counted entry (not a named / generic hero, not a space special weapon, no lobbing superweapon). The hero
// left alone after the infantry dies gets the event (the old "every unit lost" rule did not raise it); the hero's own
// loss raises it again.
// a2m r2 (A2M_R2_RE_B §1.1-1.5) [H]: a build task that ends while its unit is in production, not taken by the PAYG reclaim
// (here: the plan ended through its own script, so no goal-system release ran), is cancelled at the producing planet's
// next production service: the head entry leaves the queue, the AI owner gets the paid fraction back, and no corvette is
// ever made.
// a2m t03 (A2M_T03_PRODUCE_FORCE_CLAIMS) [H]: instantiation leaves the selected hero on the free store, reserved by
// the PotentialPlan; plain Produce_Force() claims it, gives it straight back unreserved (it never joins the task force)
// and admits the produced corvette to the free store; the thread resumes when every task has ended.
void test_plain_produce_hands_back() {
    ParityWorld pw(false, {"A2mT03Plain"}, own_p2);  // P2 held: Conquer_Planet @P3 stages at P2
    lua::GlobalValueStore gv;
    pw.world->set_global_values(&gv);
    auto num = [&gv](const char* n) { const lua::AiGlobalValue v = gv.get(n); return v.kind == lua::AiGlobalValue::Number ? v.number : -1.0; };
    objects::ObjectHandle hero;
    for (const gal::FleetState& fl : pw.sim->fleets())
        if (fl.alive && fl.owner == 0)
            for (const objects::ObjectHandle u : fl.contents)
                if (pw.store->alive(u) && pw.store->type(u) == pw.hero) hero = u;
    CHECK(static_cast<bool>(hero));
    bool reserved_seen = false;
    for (int32_t f = 1; f <= 30 * 300 && num("t03_done") < 0.0; ++f) {
        pw.sim->update();
        pw.world->update_player(0, f, true, false);
        reserved_seen = reserved_seen || (num("t03_count0") >= 0.0 && num("t03_done") < 0.0 && pw.world->free_store_owner(hero) >= 0);
    }
    uint32_t corvettes = 0;
    for (const gal::FleetState& fl : pw.sim->fleets())
        if (fl.alive && fl.owner == 0)
            for (const objects::ObjectHandle u : fl.contents) corvettes += pw.store->alive(u) && pw.store->type(u) == tCorvette ? 1u : 0u;
    const int32_t owner = hero ? pw.world->free_store_owner(hero) : -2;
    std::printf("plain produce hand-back: members %.0f -> %.0f, all on free store %.0f, done %.0f, reserved while blocked %d, "
                "hero owner %d, corvettes %u\n",
                num("t03_count0"), num("t03_count1"), num("t03_all"), num("t03_done"), reserved_seen ? 1 : 0, owner, corvettes);
    CHECK(num("t03_count0") == 0.0 && num("t03_all") == 0.0);   // no members; a unit to produce
    CHECK(num("t03_done") == 1.0 && num("t03_count1") == 0.0);  // returned with no member
    CHECK(hero && pw.store->alive(hero) && owner == -1);         // back on the store, unreserved
    CHECK(corvettes == 1);                                       // produced into the free store
    if (num("t03_done") != 1.0 || corvettes != 1)
        for (const AiDecision& d : pw.world->decision_log()) std::printf("    %s\n", d.text.c_str());
    pw.world->set_global_values(nullptr);
}

void test_ended_production_cancel() {
    ParityWorld pw(false, {"A2mCancel"}, own_p2);  // P2 held: Conquer_Planet @P3 stages at P2
    lua::GlobalValueStore gv;
    pw.world->set_global_values(&gv);
    auto num = [&gv](const char* n) { const lua::AiGlobalValue v = gv.get(n); return v.kind == lua::AiGlobalValue::Number ? v.number : -1.0; };
    const auto corvette_queued = [&pw] {
        for (uint32_t q = 0; q < 2; ++q)
            for (const gal::BuildEntry& e : pw.sim->queue_of(0, q))
                if (e.type == tCorvette && e.player == 0) return true;
        return false;
    };
    const auto corvettes = [&pw] {
        uint32_t n = 0;
        for (const gal::FleetState& fl : pw.sim->fleets())
            if (fl.alive && fl.owner == 0)
                for (const objects::ObjectHandle u : fl.contents) n += pw.store->alive(u) && pw.store->type(u) == tCorvette ? 1u : 0u;
        return n;
    };
    bool produced = false;
    int32_t f = 1;
    for (; f <= 30 * 120 && num("a2m_c_exit") < 0.0; ++f) {
        pw.sim->update();
        pw.world->update_player(0, f, true, false);
        produced = produced || corvette_queued();
    }
    const bool queued_at_exit = corvette_queued();
    for (const int32_t e = f + 30 * 30; f < e; ++f) {
        pw.sim->update();
        pw.world->update_player(0, f, true, false);
    }
    bool cancelled = false;
    for (const AiDecision& d : pw.world->decision_log())
        cancelled = cancelled || d.text.find("cancel ended build Corvette at P0 (refund)") != std::string::npos;
    std::printf("ended production cancel: queued %d, queued at exit %d, cancelled %d, corvettes %u\n", produced ? 1 : 0,
                queued_at_exit ? 1 : 0, cancelled ? 1 : 0, corvettes());
    CHECK(num("a2m_c_exit") == 1.0 && produced && queued_at_exit);
    CHECK(cancelled && !corvette_queued() && corvettes() == 0);
    if (!cancelled)
        for (const AiDecision& d : pw.world->decision_log()) std::printf("    %s\n", d.text.c_str());
    pw.world->set_global_values(nullptr);
}

void test_no_units_remaining_counted_entries() {
    ParityWorld pw(false, {"A2mNur"}, [](gal::GalacticSetup& s) {
        for (gal::StartingForce& f : s.forces)
            if (f.player == 0 && f.type == tInfantry) f.planet = 0;  // with the hero at P0
    });
    lua::GlobalValueStore gv;
    pw.world->set_global_values(&gv);
    auto num = [&gv](const char* n) { const lua::AiGlobalValue v = gv.get(n); return v.kind == lua::AiGlobalValue::Number ? v.number : -1.0; };
    objects::ObjectHandle inf, hero;
    for (const objects::ObjectHandle u : pw.sim->planets()[0].surface)
        if (pw.store->type(u) == tInfantry) inf = u;
    CHECK(static_cast<bool>(inf));
    int32_t f = 1;
    auto step = [&](int32_t frames) {
        for (const int32_t e = f + frames; f < e; ++f) {
            pw.sim->update();
            pw.world->update_player(0, f, true, false);
        }
    };
    while (f <= 30 * 120 && num("a2m_n_started") < 0.0) step(1);
    const double started = num("a2m_n_started");
    for (objects::ObjectId id = 0; !hero && id < 4096; ++id) {  // the hero ship: the other member, by type
        const objects::ObjectHandle h = pw.store->find(id);
        if (h && pw.store->alive(h) && pw.store->type(h) == pw.hero && pw.store->owner(h) == 0) hero = h;
    }
    CHECK(static_cast<bool>(hero));
    step(30);
    const double before = num("a2m_nur");
    CHECK(pw.sim->destroy_object(inf));
    step(10);
    const double after_inf = num("a2m_nur");
    CHECK(pw.sim->destroy_object(hero));
    step(10);
    const double after_hero = num("a2m_nur");
    bool logged = false;
    for (const AiDecision& d : pw.world->decision_log())
        logged = logged || d.text.find("MainForce no units remaining (1 uncounted)") != std::string::npos;
    std::printf("no units remaining: started with %.0f units, events before %.0f, after infantry %.0f, after hero %.0f, logged %d\n",
                started, before, after_inf, after_hero, logged ? 1 : 0);
    CHECK(started == 2.0 && before < 0.0 && after_inf == 1.0 && after_hero == 2.0 && logged);
    pw.world->set_global_values(nullptr);
}

// OI2 ai: production-disabled types (story DISABLE_BUILDABLE, REMAINING_GAPS §1.5) are never picked by AI production -
// neither by a normal plan's Production marshaller nor by a MagicPlan spawn nor by the team picks; and the build
// market's delivery path class (REMAINING_GAPS §6.2): 2 by default, 3 with +0xDA, 5 for Is_Stealth_Company.
void test_production_disabled_and_delivery() {
    {
        ParityWorld pw(false, {"HeroAttach"}, own_p2);
        pw.run(2);
        bool ok = false;
        const std::vector<uint32_t> a = pw.world->solve_potential_plan(0, "HeroAttach", "Conquer_Planet", 3, &ok);
        CHECK(ok && pw.has(a, tCorvette));
        CHECK(galactic_ai_player_can_build(*pw.sim, 0, tCorvette));
        pw.sim->set_production_disabled(0, tCorvette, true);
        CHECK(!galactic_ai_player_can_build(*pw.sim, 0, tCorvette));
        CHECK(galactic_ai_player_can_build(*pw.sim, 0, tFrigate));
        const std::vector<uint32_t> d = pw.world->solve_potential_plan(0, "HeroAttach", "Conquer_Planet", 3, &ok);
        std::printf("production disabled: Corvette %s -> %zu selected, corvette %s\n", ok ? "solved" : "failed", d.size(),
                    pw.has(d, tCorvette) ? "yes" : "no");
        CHECK(!pw.has(d, tCorvette));
        pw.sim->set_production_disabled(0, tCorvette, false);  // ENABLE_BUILDABLE
        const std::vector<uint32_t> e = pw.world->solve_potential_plan(0, "HeroAttach", "Conquer_Planet", 3, &ok);
        CHECK(ok && pw.has(e, tCorvette));
    }
    {
        // MagicPlan: the production-disabled list (0x282510) and the locked list (0x282550) veto the spawn [H].
        for (int variant = 0; variant < 2; ++variant) {
            ParityWorld pw(false, {"MagicSpace"});
            if (variant == 0) pw.sim->set_production_disabled(0, tCorvette, true);
            else pw.sim->lock_type(0, tCorvette, true);
            pw.run(30 * 60);
            bool spawned = false;
            for (const AiDecision& d : pw.world->decision_log()) spawned = spawned || d.text.find("magic spawn Corvette") != std::string::npos;
            std::printf("production disabled: magic plan with Corvette %s -> spawned %s\n", variant == 0 ? "disabled" : "locked",
                        spawned ? "yes" : "no");
            CHECK(!spawned);
        }
    }
    {
        CHECK(galactic_ai_delivery_mode(false, false) == static_cast<int>(Reachability::EnemyDestination));
        CHECK(galactic_ai_delivery_mode(false, true) == static_cast<int>(Reachability::EnemyUndefended));
        CHECK(galactic_ai_delivery_mode(true, false) == static_cast<int>(Reachability::Any));
        CHECK(galactic_ai_delivery_mode(true, true) == static_cast<int>(Reachability::Any));
        // The chain P0..P7: the Empire holds P0 / P1, the Rebels P6 / P7, P2..P5 nobody. Class 2 stops at the first
        // unowned planet (reached, not expanded); class 5 (stealth companies) crosses unowned planets too.
        ParityWorld pw(false, {"HeroAttach"});
        pw.run(2);
        const std::vector<uint8_t> m2 = galactic_ai_delivery_flood(*pw.sim, 0, 0, galactic_ai_delivery_mode(false, false));
        const std::vector<uint8_t> m5 = galactic_ai_delivery_flood(*pw.sim, 0, 0, galactic_ai_delivery_mode(true, false));
        std::string a, b;
        for (size_t i = 0; i < m2.size(); ++i) {
            a += m2[i] ? '1' : '0';
            b += m5[i] ? '1' : '0';
        }
        std::printf("delivery floods from P0: class 2 %s, class 5 %s\n", a.c_str(), b.c_str());
        CHECK(m2.size() == 8 && m5.size() == 8);
        CHECK(m2[0] && m2[1] && !m2[4] && !m2[7]);
        for (size_t i = 0; i < m5.size(); ++i) CHECK(m5[i] != 0);
        CHECK(galactic_ai_delivery_flood(*pw.sim, 0, kInvalidPlanet, 2) == std::vector<uint8_t>(8, 0));
        // Request flag 1 is (m == 5) (FIXPASS_GALACTIC §1.4): in class 2 the Rebels' flood from P0 reaches the Empire's P1
        // (flag 4, destination) but does not cross it; class 5 does.
        const std::vector<uint8_t> r2 = galactic_ai_delivery_flood(*pw.sim, 1, 0, galactic_ai_delivery_mode(false, false));
        CHECK(r2.size() == 8 && r2[0] && r2[1] && !r2[2] && !r2[3]);
        const std::vector<uint8_t> r5 = galactic_ai_delivery_flood(*pw.sim, 1, 0, galactic_ai_delivery_mode(true, false));
        CHECK(r5.size() == 8 && r5[1] && r5[2] && r5[3]);
    }
}

// gai1 t01 (legacy docs/re/BKG1_RE_ANSWERS.md §2.1, Production marshaller Score 0x726010 [H]): the MagicPlan vetoes f, j, k.
// MagicSpace asks for "Corvette = 1" and the Empire holds no Corvette, so the Corvette is the solve's only candidate: a
// spawnable one is selected after two synced draws (Score's float 0x5324d0, then the Contrast marshaller's IgnoreTarget
// draw), a vetoed one fails the solve with no draw at all (the veto returns before the float and ends the candidate's
// scoring).
namespace {
struct MagicSolve {
    bool ok = false;
    bool corvette = false;
    uint64_t draws = 0;
};
MagicSolve magic_solve(const std::function<void(gal::GalacticRules&)>& rules_tweak,
                       const std::function<void(std::vector<GalacticAiTypeInfo>&)>& tinfo_tweak,
                       const std::function<void(gal::GalacticSetup&)>& tweak = {}) {
    ParityWorld pw(false, {"MagicSpace"}, tweak, rules_tweak, {}, tinfo_tweak);
    pw.run(2);  // first service: templates, budget
    MagicSolve m;
    const uint64_t d0 = pw.rng->synced().draws();
    const std::vector<uint32_t> sel = pw.world->solve_potential_plan(0, "MagicSpace", "Build_Space_Forces", 0, &m.ok);
    m.draws = pw.rng->synced().draws() - d0;
    m.corvette = pw.has(sel, tCorvette);
    return m;
}
bool spawnable(const MagicSolve& m) { return m.ok && m.corvette && m.draws == 2; }
bool vetoed(const MagicSolve& m) { return !m.ok && !m.corvette && m.draws == 0; }
void print_solve(const char* what, const MagicSolve& m) {
    std::printf("magic spawn vetoes: %s -> %s, corvette %s, %llu draws\n", what, m.ok ? "solved" : "failed",
                m.corvette ? "yes" : "no", static_cast<unsigned long long>(m.draws));
}
}  // namespace

// Rule f: a named hero with a space model is never spawned, whether or not the player owns one (not a presence test);
// a named hero without a space model passes rule f.
void test_magic_spawn_hero_veto() {
    const MagicSolve plain = magic_solve({}, {});
    print_solve("plain Corvette", plain);
    CHECK(spawnable(plain));
    const MagicSolve space_hero = magic_solve({}, [](std::vector<GalacticAiTypeInfo>& ti) {
        ti[tCorvette].hero = true;
        ti[tCorvette].space_model = true;
    });
    print_solve("named hero with a space model, none owned", space_hero);
    CHECK(vetoed(space_hero));
    const MagicSolve land_hero = magic_solve({}, [](std::vector<GalacticAiTypeInfo>& ti) { ti[tCorvette].hero = true; });
    print_solve("named hero without a space model", land_hero);
    CHECK(spawnable(land_hero));
    const MagicSolve model_only = magic_solve({}, [](std::vector<GalacticAiTypeInfo>& ti) { ti[tCorvette].space_model = true; });
    print_solve("space model, not a named hero", model_only);
    CHECK(spawnable(model_only));
    // The whole plan: no spawn of the space hero over a minute.
    ParityWorld pw(false, {"MagicSpace"}, {}, {}, {}, [](std::vector<GalacticAiTypeInfo>& ti) {
        ti[tCorvette].hero = true;
        ti[tCorvette].space_model = true;
    });
    pw.run(30 * 60);
    bool spawned = false;
    for (const AiDecision& d : pw.world->decision_log()) spawned = spawned || d.text.find("magic spawn Corvette") != std::string::npos;
    std::printf("magic spawn vetoes: space hero Corvette spawned %s\n", spawned ? "yes" : "no");
    CHECK(!spawned);
}

// Rule j: a non-empty Required_Planets or Required_Orbiting_Units list vetoes the type.
void test_magic_spawn_required_veto() {
    const MagicSolve planets = magic_solve([](gal::GalacticRules& r) { r.types[tCorvette].required_planets = {tPlanet}; }, {});
    print_solve("Required_Planets", planets);
    CHECK(vetoed(planets));
    const MagicSolve orbiting =
        magic_solve([](gal::GalacticRules& r) { r.types[tCorvette].required_orbiting_units = {tFrigate}; }, {});
    print_solve("Required_Orbiting_Units", orbiting);
    CHECK(vetoed(orbiting));
}

// Rule k: no Hyperspace, no Company_Units and not a ground / orbital structure vetoes the type; Company_Units lifts it.
void test_magic_spawn_hyperspace_veto() {
    const MagicSolve bare = magic_solve([](gal::GalacticRules& r) { r.types[tCorvette].hyperspace = false; }, {});
    print_solve("no Hyperspace, no Company_Units", bare);
    CHECK(vetoed(bare));
    const MagicSolve company = magic_solve([](gal::GalacticRules& r) {
        r.types[tCorvette].hyperspace = false;
        r.types[tCorvette].company_units = {tFrigate};
    }, {});
    print_solve("no Hyperspace, Company_Units", company);
    CHECK(spawnable(company));
    // A squadron's Hyperspace is its last member's (OBJECT_TYPES §6.2 step 4): FoC's squadrons set no Hyperspace of their
    // own, their fighters do (Rebel_X-Wing_Squadron -> X-Wing Yes), so retail spawns them.
    const auto no_own = [](gal::GalacticRules& r) { r.types[tCorvette].hyperspace = false; };
    const MagicSolve squadron_hs = magic_solve(no_own, [](std::vector<GalacticAiTypeInfo>& ti) { ti[tCorvette].squadron_hyperspace = 1; });
    print_solve("squadron, last member with Hyperspace", squadron_hs);
    CHECK(spawnable(squadron_hs));
    const MagicSolve squadron_no = magic_solve({}, [](std::vector<GalacticAiTypeInfo>& ti) { ti[tCorvette].squadron_hyperspace = 0; });
    print_solve("squadron with its own Hyperspace, last member without", squadron_no);
    CHECK(vetoed(squadron_no));
}

// The space-model flag comes from Space_Model_Name after variant inheritance (OBJECT_TYPES §3.2): Falcon-like variants
// inherit Is_Named_Hero and Space_Model_Name from their parent; a land-only hero has no space model.
void test_magic_spawn_space_model_info() {
    MemoryFiles mf;
    mf.add("Data\\XML\\GameObjectFiles.xml", "<L><File>Mod_Units.xml</File></L>");
    mf.add("Data\\XML\\Mod_Units.xml",
           "<R>\n <UniqueUnit Name=\"Mod_Falcon\"><Is_Named_Hero>Yes</Is_Named_Hero><Space_Model_Name>RV_MFalcon.ALO</Space_Model_Name>"
           "<Land_Model_Name>RV_MFalcon_Land.ALO</Land_Model_Name></UniqueUnit>\n"
           " <UniqueUnit Name=\"Mod_Falcon_Space\"><Variant_Of_Existing_Type>Mod_Falcon</Variant_Of_Existing_Type></UniqueUnit>\n"
           " <UniqueUnit Name=\"Mod_Land_Hero\"><Is_Named_Hero>Yes</Is_Named_Hero><Land_Model_Name>Hero.ALO</Land_Model_Name></UniqueUnit>\n"
           " <SpaceUnit Name=\"Mod_Wing\"><Hyperspace>Yes</Hyperspace></SpaceUnit>\n"
           " <SpaceUnit Name=\"Mod_Tie\"><Hyperspace>No</Hyperspace></SpaceUnit>\n"
           " <Squadron Name=\"Mod_Wing_Squadron\"><Squadron_Units>Mod_Tie, Mod_Wing</Squadron_Units></Squadron>\n"
           " <Squadron Name=\"Mod_Tie_Squadron\"><Hyperspace>Yes</Hyperspace><Squadron_Units>Mod_Wing, Mod_Tie</Squadron_Units></Squadron>\n"
           "</R>\n");
    objects::ObjectTypeDatabase raw;
    objects::GameObjectTypes types;
    std::vector<std::string> diag;
    CHECK(raw.load(mf, &diag) && types.build(raw, &mf, &diag));
    const objects::TypeIndex falcon = raw.find("Mod_Falcon"), variant = raw.find("Mod_Falcon_Space"), land = raw.find("Mod_Land_Hero");
    CHECK(falcon != objects::kNone && variant != objects::kNone && land != objects::kNone);
    if (falcon == objects::kNone || variant == objects::kNone || land == objects::kNone) return;
    const std::vector<GalacticAiTypeInfo> ti = make_galactic_ai_type_info(types);
    std::printf("magic spawn vetoes: space model falcon %d, variant %d (hero %d), land hero %d\n", ti[falcon].space_model ? 1 : 0,
                ti[variant].space_model ? 1 : 0, ti[variant].hero ? 1 : 0, ti[land].space_model ? 1 : 0);
    CHECK(ti[falcon].hero && ti[falcon].space_model);
    CHECK(ti[variant].hero && ti[variant].space_model);
    CHECK(ti[land].hero && !ti[land].space_model);
    // The squadron Hyperspace of rule k: the last member's; -1 for a type that is no squadron.
    const objects::TypeIndex wing_sq = raw.find("Mod_Wing_Squadron"), tie_sq = raw.find("Mod_Tie_Squadron"), wing = raw.find("Mod_Wing");
    CHECK(wing_sq != objects::kNone && tie_sq != objects::kNone && wing != objects::kNone);
    if (wing_sq == objects::kNone || tie_sq == objects::kNone || wing == objects::kNone) return;
    std::printf("magic spawn vetoes: squadron hyperspace wing %d, tie %d, fighter %d\n", ti[wing_sq].squadron_hyperspace,
                ti[tie_sq].squadron_hyperspace, ti[wing].squadron_hyperspace);
    CHECK(ti[wing_sq].squadron_hyperspace == 1 && ti[tie_sq].squadron_hyperspace == 0 && ti[wing].squadron_hyperspace == -1);
}

// A2 f t01 (1): ProductionM's ground-structure slot check is used slots 0x3f8af0 (ground structures, 0 without a
// ground base) + queued < the planet type's Special_Structures_Land (0x372740, D+0x230), not the map's legacy
// <Max_Ground_Base>; plus the per-planet cap Build_Max_Instances_Per_Planet (0x3f94f0). The same slot max feeds the
// MaxStructureSlots / OpenStructureSlots tokens. P0 (the Empire's) holds SB1 + one Barracks.
// mcx5 t02 (AI_GALACTIC_TOKENS §2 neighbour lists [H]): the token neighbour radius is GC+0x108
// MaximumFleetMovementDistance (FoC XML 100.0; a mod may set any value), not a port literal. No trade routes; P0 (0,0), P1 (60,40) at 72.1,
// P2 (120,0) at 120: IsConnectedTo{type} on P0 matches P1 only once the radius reaches 72.1, P2 only with no P1.
void test_fleet_distance_tokens() {
    auto value = [](float radius, bool drop_p1) {
        ParityWorld pw(false, {"BuildBarracks"}, [radius, drop_p1](gal::GalacticSetup& s) {
            s.map.routes = decltype(s.map.routes){};
            s.map.max_fleet_move_distance = radius;
            if (drop_p1) s.map.planets.position[1] = {0.0f, 140.0f, 0.0f};  // P1 at 140
        });
        pw.run(2);
        EquationSet e;
        e.add("T", "Variable_Target.IsConnectedTo {Parameter_Type = \"" + pw.rules.types[tPlanet].name + "\"}");
        e.link();
        EvalContext c;
        c.self = 0;
        c.target = 0;
        const EvalResult r = evaluate(e, e.find("T"), c, pw.world->resolver());
        CHECK(r.ok);
        return r.value;
    };
    CHECK(value(60.0f, false) == 0.0 && value(72.0f, false) == 0.0 && value(73.0f, false) == 1.0);
    const double v119 = value(119.0f, true), v150 = value(150.0f, true);
    std::printf("fleet distance tokens: P1 moved away: R 119 %.3f, R 150 %.3f\n", v119, v150);
    CHECK(v119 == 0.0 && v150 == 1.0);  // P2 at 120: inside a mod's 150, outside 119
    std::printf("fleet distance tokens: IsConnectedTo follows MaximumFleetMovementDistance (P1 72.1, P2 120)\n");
}

void test_has_tech_to_produce() {
    EquationSet eqs;
    eqs.add("CanBuild", "Variable_Self.HasTechToProduce {Parameter_Type = \"Frigate\"}");
    eqs.link();
    const auto check = [&](int32_t need, bool locked, bool affiliated) {
        ParityWorld pw(false, {}, [](gal::GalacticSetup& setup) { setup.players[0].tech_level = 1; },
                       [&](gal::GalacticRules& rules) {
                           auto& type = rules.types[tFrigate];
                           type.tech_level = need;
                           type.build_initially_locked = locked;
                           type.affiliation = {affiliated ? 0u : 1u};
                       });
        GalacticSimTokenResolver resolver(*pw.sim, pw.tinfo, {});
        const auto query = [&](int32_t frame) {
            resolver.refresh(frame);
            EvalContext ctx;
            ctx.self = 0;
            const auto r = evaluate(eqs, eqs.find("CanBuild"), ctx, resolver);
            CHECK(r.ok);
            return r.value;
        };
        const double before = !locked && need <= 1 && affiliated ? 1.0 : 0.0;
        CHECK(query(1) == before);
        pw.sim->unlock_type(0, tFrigate);
        CHECK(query(1 + 8 * kAiFps) == before);
        const double after = (locked || need <= 1) && affiliated ? 1.0 : 0.0;
        CHECK(query(2 + 8 * kAiFps) == after);
    };
    for (const auto need : {1, 2}) {
        check(need, true, true);
        check(need, false, true);
        check(need, true, false);
    }
}

void test_distance_to_nearest_friendly() {
    EquationSet eqs;
    eqs.add("Distance", "Variable_Target.DistanceToNearestFriendly");
    eqs.link();
    const auto check = [&](float radius, bool no_friendly) {
        ParityWorld pw(false, {}, [&](gal::GalacticSetup& setup) {
            setup.map.max_fleet_move_distance = radius;
            auto& pos = setup.map.planets.position;
            pos[7] = {0.0f, 0.0f, 0.0f};
            pos[6] = {0.1f, 0.0f, 0.0f};  // closer, but hostile
            pos[0] = {0.0f, 0.0f, 0.5f};
            if (no_friendly) setup.forces = {{1, 7, tSB1}, {1, 7, tBarracks}};
        });
        GalacticSimTokenResolver resolver(*pw.sim, pw.tinfo, {});
        resolver.refresh(1);
        const auto query = [&](int32_t self, int32_t target) {
            EvalContext c;
            c.self = self;
            c.target = target;
            return evaluate(eqs, eqs.find("Distance"), c, resolver);
        };
        if (no_friendly) {
            pw.sim->set_relation(2, 0, gal::Relation::Enemy);
            for (const auto& planet : pw.sim->planets())
                CHECK(planet.owner != 0);
        }
        const EvalResult first = query(0, 7);
        if (radius == 0.0f) {
            CHECK(!first.ok);
            return;
        }
        CHECK(first.ok);
        CHECK(first.value == (no_friendly ? 0.0 : std::min(1.0, 0.5 / radius)));
        if (no_friendly) return;
        const EvalResult own = query(0, 0);
        CHECK(own.ok && own.value == 0.0);
        CHECK(!query(-1, 7).ok);
        CHECK(!query(0, -1).ok);
        // The candidate owner's relation to us is directional. Cached values survive through 15 seconds.
        pw.sim->set_relation(1, 0, gal::Relation::Neutral);
        resolver.refresh(1 + 15 * kAiFps);
        CHECK(query(0, 7).value == first.value);
        resolver.refresh(2 + 15 * kAiFps);
        const EvalResult changed = query(0, 7);
        CHECK(changed.ok && changed.value == 0.0);
    };
    check(10.0f, false);
    check(1.0f, false);
    check(0.25f, false);
    check(0.0f, false);
    check(10.0f, true);
}

void test_explicit_base_teams() {
    ParityWorld pw(false, {}, {}, [](gal::GalacticRules& rules) {
        rules.types[tSB1].next_level_base = tSB2;
        rules.constants.max_starbase_level = 2;
        rules.constants.max_groundbase_level = 1;
        const auto base = [&](const char* name, uint8_t behavior, int32_t level, uint32_t faction) {
            gal::TypeInfo type;
            type.name = name;
            type.kind = gal::unit_kind_from_dummy(behavior);
            type.dummy = behavior;
            type.base_level = level;
            type.affiliation = {faction};
            rules.types.push_back(type);
        };
        base("StationB", gal::kDummyStarBase, 1, 1);
        base("StationA2", gal::kDummyStarBase, 2, 0);
        base("StationA0", gal::kDummyStarBase, 0, 0);
        base("DuplicateA2", gal::kDummyStarBase, 2, 0);
        base("StationA3", gal::kDummyStarBase, 3, 0);
        base("StationNegative", gal::kDummyStarBase, -1, 0);
        base("NoFaction", gal::kDummyStarBase, 1, 0);
        rules.types.back().affiliation.clear();
        base("GroundA", gal::kDummyGroundBase, 1, 0);
        base("GroundB", gal::kDummyGroundBase, 1, 1);
        base("GroundB2", gal::kDummyGroundBase, 2, 1);
    });
    pw.world.reset();
    for (size_t i = 0; i < pw.tinfo.size(); ++i) {
        const uint8_t dummy = pw.rules.types[i].dummy;
        if (dummy == gal::kDummyGroundBase || dummy == gal::kDummyStarBase) pw.tinfo[i].dummy_base = dummy;
    }
    pw.tinfo[pw.rules.find_type("GroundB")].categories = {"CORVETTE"};
    GalacticAiWorld::Impl ai(*pw.sim, *pw.store, &pw.types, &pw.files, *pw.rng, pw.defs, pw.eqs, pw.tinfo, {}, pw.cfg);
    TaskForceDef& force = ai.library.plans.emplace_back().task_forces.emplace_back();
    force.teams.emplace_back().names = {"StationB", "StationA0", "StationB"};
    force.teams.emplace_back().names = {"GroundA"};
    force.teams.emplace_back().names = {"StationB"};
    force.teams.emplace_back().names = {"CORVETTE"};
    force.excluded_types = {"GroundA"};
    const std::vector<uint32_t> space = {pw.rules.find_type("StationA0"), pw.rules.find_type("StationA2"),
                                         pw.rules.find_type("StationB")};
    CHECK(ai.team_type_list(0, 0, 0) == space);
    CHECK(ai.team_type_list(0, 0, 1) == std::vector<uint32_t>{pw.rules.find_type("GroundB")});
    CHECK(ai.team_type_list(0, 0, 2) == space);
    CHECK(ai.team_type_list(0, 0, 3) == std::vector<uint32_t>{tCorvette});
    CHECK(ai.next_starbase_type(0) == tSB2);  // planet-specific substitution is independent of the team list
}

// #692 (Global.c [H]): AverageStarbase / AverageGroundbase, 0x666df0 through the thunks 0x667110 / 0x667100, are the mean
// of the planet token StarbaseLevel / GroundbaseLevel over the planets whose TargetPlayerID is the root's id (0 when it
// owns none). IsBuilding, 0x65d740, is 1 on a planet Self owns whose ground or space production queue holds an entry.
void test_average_base_and_is_building_tokens() {
    ParityWorld pw(false, {"BuildBarracks"});
    pw.run(2);
    gal::GalacticSim& sim = *pw.sim;
    const auto eval = [&](const std::string& t, int32_t self, int32_t target) {
        EquationSet e;
        e.add("T", t);
        e.link();
        EvalContext c;
        c.self = self;
        c.target = target;
        const EvalResult r = evaluate(e, e.find("T"), c, pw.world->resolver());
        CHECK(r.ok);
        return r.value;
    };
    // P0's starbase is upgraded before the first evaluation, so the owned planets' levels differ.
    std::vector<PlanetIndex> own;
    for (PlanetIndex p = 0; p < sim.planets().size(); ++p)
        if (sim.planets()[p].is_planet && sim.planets()[p].owner == 0) own.push_back(p);
    CHECK(own.size() >= 2);
    if (own.size() < 2) return;
    CHECK(sim.starbase_type(own[0]) != gal::kNoIndex && sim.replace_starbase(own[0], tSB2));
    const gal::EconomyConstants& gc = pw.rules.constants;
    double sb = 0.0, gb = 0.0;
    for (const PlanetIndex p : own) {
        sb += sim.planets()[p].starbase_level / static_cast<double>(gc.max_starbase_level);
        gb += sim.ground_base_level(p) / static_cast<double>(gc.max_groundbase_level);
    }
    sb /= static_cast<double>(own.size());
    gb /= static_cast<double>(own.size());
    const double a_sb = eval("Variable_Self.AverageStarbase", 0, 0), a_gb = eval("Variable_Self.AverageGroundbase", 0, 0);
    std::printf("average base tokens: %zu owned planets, levels %d / %d, AverageStarbase %.4f (expected %.4f), "
                "AverageGroundbase %.4f (expected %.4f)\n", own.size(), sim.planets()[own[0]].starbase_level,
                sim.planets()[own[1]].starbase_level, a_sb, sb, a_gb, gb);
    CHECK(sim.planets()[own[0]].starbase_level != sim.planets()[own[1]].starbase_level);
    CHECK(a_sb == sb && a_gb == gb);  // exact: the same per-planet terms (level / max), summed in the same order
    // a player that owns no planet: 0, not a failure
    int32_t none = -1;
    for (int32_t q = 0; q < static_cast<int32_t>(sim.players().size()) && none < 0; ++q) {
        bool owns = false;
        for (const gal::PlanetState& ps : sim.planets()) owns = owns || (ps.is_planet && ps.owner == q);
        if (!owns) none = q;
    }
    if (none >= 0) CHECK(eval("Variable_Self.AverageStarbase", none, 0) == 0.0);
    // IsBuilding: own[0] (P0, with the Barracks) idle, then a queued infantry; Self = the other player reads 0.
    const auto target = static_cast<int32_t>(own[0]);
    CHECK(eval("Variable_Target.IsBuilding", 0, target) == 0.0);
    CHECK(sim.queue_of(own[0], 0).empty() && sim.queue_of(own[0], 1).empty());
    CHECK(sim.enqueue(0, own[0], tInfantry) == commands::RejectReason::None);
    CHECK(eval("Variable_Target.IsBuilding", 0, target) == 1.0);
    CHECK(eval("Variable_Target.IsBuilding", 1, target) == 0.0);
    std::printf("average base tokens: IsBuilding 0 idle, 1 with a queued unit, 0 for the other player\n");
}

void test_anti_stealth_effectiveness() {
    // #245 (0x6d9180, docs/re/ANTI_STEALTH_EFFECTIVENESS.md): AntiStealthEffectiveness = 1 - prod(1 - p) over the side's units,
    // p = Detection_Chance / Detect_Interval_In_Seconds of a Detect_Hero_Ability type.
    const auto value = [](int frigates, bool corvette, bool infantry, const char* side) {
        ParityWorld pw(
            false, {"BuildBarracks"},
            [frigates, corvette, infantry](gal::GalacticSetup& s) {
                for (int i = 0; i < frigates; ++i) s.forces.push_back({1, 3, tFrigate});
                if (corvette) s.forces.push_back({1, 3, tCorvette});
                if (infantry) s.forces.push_back({1, 3, tInfantry});  // a surface unit
            },
            [](gal::GalacticRules& r) {
                r.special.types.resize(r.types.size());
                r.special.types[tFrigate].detection_chance = 0.5f;  // p = 0.5
                r.special.types[tFrigate].detect_interval = 1.0f;
                r.special.types[tCorvette].detection_chance = 0.4f;  // p = 0.4 / 2 = 0.2
                r.special.types[tCorvette].detect_interval = 2.0f;
                r.special.types[tInfantry].detection_chance = 0.5f;  // p = 0.5 on the surface
                r.special.types[tInfantry].detect_interval = 1.0f;
            });
        pw.run(2);
        EquationSet e;
        e.add("T", std::string("Variable_Target.") + side + ".AntiStealthEffectiveness");
        e.link();
        EvalContext c;
        c.self = 0;
        c.target = 3;
        const EvalResult r = evaluate(e, e.find("T"), c, pw.world->resolver());
        CHECK(r.ok);
        return r.value;
    };
    const double two = value(2, false, false, "EnemyForce"), three = value(2, true, false, "EnemyForce");
    const double none = value(0, false, false, "EnemyForce"), friendly = value(2, true, false, "FriendlyForce");
    const double ground = value(0, false, true, "EnemyForce"), ground_friendly = value(0, false, true, "FriendlyForce");
    const double both = value(1, false, true, "EnemyForce");
    std::printf("AntiStealthEffectiveness: 2 x 0.5 -> %.4f; + 0.2 -> %.4f; none %.4f; friendly side %.4f; surface 0.5 -> %.4f "
                "(friendly side %.4f); orbit 0.5 + surface 0.5 -> %.4f\n",
                two, three, none, friendly, ground, ground_friendly, both);
    CHECK(std::fabs(two - 0.75) < 1e-9);    // the acceptance: 1 - 0.5 x 0.5
    CHECK(std::fabs(three - 0.8) < 1e-6);   // 1 - 0.5 x 0.5 x 0.8 (p = 0.2 from the float division)
    CHECK(none == 0.0 && friendly == 0.0);  // the enemy's orbit fleets are not the friendly side's
    // The surface list has no side filter: the enemy's ground detector counts for either side's query.
    CHECK(std::fabs(ground - 0.5) < 1e-9 && std::fabs(ground_friendly - 0.5) < 1e-9);
    CHECK(std::fabs(both - 0.75) < 1e-9);   // the running product carries from the orbit pass into the surface pass
}

// #436 (docs/re/PLANET_TRADE_ROUTE_LIST.md) [H]: IsConnectedTo's attenuation 1 - d / GC+0x108 * A takes d = 0 only for a
// neighbour a campaign trade route joins (0x3f7b30 walks the planet's trade-route list); a free-hop neighbour (within
// MaximumFleetMovementDistance, no route) keeps its distance. P2 (120, 0) is the only planet of its type
// (SynPlanetRestricted); radius 150, attenuator 0.5: free hop 1 - 120 / 150 * 0.5 = 0.6, trade route 1.0.
void test_isconnectedto_trade_route_attenuation() {
    auto value = [](bool trade_route) {
        ParityWorld pw(false, {"BuildBarracks"}, [trade_route](gal::GalacticSetup& s) {
            s.map.routes = decltype(s.map.routes){};
            s.map.max_fleet_move_distance = 150.0f;
            if (trade_route) {
                const uint32_t r = s.map.routes.add("R02");
                s.map.routes.point_a[r] = 0;
                s.map.routes.point_b[r] = 2;
                s.map.routes.hs_speed_factor[r] = 4.0f;
                s.map.routes.credit_gain_factor[r] = 0.0f;
            }
        });
        pw.run(2);
        EquationSet e;
        e.add("T", "Variable_Target.IsConnectedTo {Parameter_Type = \"" + pw.rules.types[pw.planet_r].name +
                       "\", Parameter_Attenuator = 0.5}");
        e.link();
        EvalContext c;
        c.self = 0;
        c.target = 0;
        const EvalResult r = evaluate(e, e.find("T"), c, pw.world->resolver());
        CHECK(r.ok);
        return r.value;
    };
    const double free_hop = value(false), routed = value(true);
    std::printf("IsConnectedTo attenuation: free-hop neighbour %.4f, trade-route neighbour %.4f\n", free_hop, routed);
    CHECK(std::fabs(free_hop - 0.6) < 1e-9);  // d = 120: attenuated
    CHECK(routed == 1.0);                     // d = 0
}

// mcx4 t02 (legacy docs/re/MCX4_GAL2_RE_ANSWERS.md Q1): the four connectivity tokens over the AI connectivity graph 0x662c90.
// The synthetic chain P0..P7 (60 apart in x, 72.1 per hop, a trade route per hop). Edge = distance / GameConstants
// TradeRouteMovementFactor on a trade route, else the distance when <= MaximumFleetMovementDistance; value = how often the
// planet lies strictly inside the shortest path of a pair, over the largest count.
// ledger: verifies GameConstants.TradeRouteMovementFactor
void test_connectivity_tokens() {
    const auto token = [](ParityWorld& pw, const std::string& t, uint32_t planet, int32_t self) {
        EquationSet e;
        e.add("T", "Variable_Target." + t);
        e.link();
        EvalContext c;
        c.self = self;
        c.target = static_cast<int32_t>(planet);
        const EvalResult r = evaluate(e, e.find("T"), c, pw.world->resolver());
        CHECK(r.ok);
        return r.value;
    };
    const auto near = [](double a, double b) { return std::fabs(a - b) < 1e-9; };
    {
        // Routes only (free hops need <= 50): the Empire holds P0..P4, the Rebels P6 / P7.
        ParityWorld pw(false, {"BuildBarracks"}, [](gal::GalacticSetup& s) {
            s.map.max_fleet_move_distance = 50.0f;
            for (const PlanetIndex p : {2u, 3u, 4u}) s.forces.push_back({0, p, tInfantry});
        });
        pw.run(2);
        // Internal (u < v, both ends held): P1 on 3 paths, P2 on 4, P3 on 3.
        CHECK(near(token(pw, "FriendlyInternalConnectivity", 1, 0), 0.75) && near(token(pw, "FriendlyInternalConnectivity", 2, 0), 1.0));
        CHECK(near(token(pw, "FriendlyInternalConnectivity", 3, 0), 0.75) && token(pw, "FriendlyInternalConnectivity", 0, 0) == 0.0);
        // External (ordered pairs from a held planet; P5 is reached, P6 / P7 have no edge): P1 7, P2 10, P3 9, P4 4.
        CHECK(near(token(pw, "FriendlyExternalConnectivity", 1, 0), 0.7) && near(token(pw, "FriendlyExternalConnectivity", 2, 0), 1.0));
        CHECK(near(token(pw, "FriendlyExternalConnectivity", 3, 0), 0.9) && near(token(pw, "FriendlyExternalConnectivity", 4, 0), 0.4));
        CHECK(token(pw, "FriendlyExternalConnectivity", 6, 0) == 0.0);  // no value: 0
        // The Rebels' view: Enemy* is the largest value of a player not friendly to Self; their own two planets give 0.
        CHECK(near(token(pw, "EnemyInternalConnectivity", 2, 1), 1.0) && near(token(pw, "EnemyExternalConnectivity", 3, 1), 0.9));
        CHECK(token(pw, "FriendlyInternalConnectivity", 6, 1) == 0.0 && token(pw, "EnemyInternalConnectivity", 2, 0) == 0.0);
        std::printf("connectivity tokens: chain P0..P4 internal 0/.75/1/.75/0, external .7/1/.9/.4\n");
    }
    // Free hops up to 130 (P0 -> P2 = 120 direct): with TradeRouteMovementFactor 0.5 (FoC) a route hop counts 144.2, so
    // P0 -> P2 goes direct and P1 is on no path; with 2.0 a hop counts 36.1 and P1 carries P0 -> P2.
    for (const float factor : {0.5f, 2.0f}) {
        ParityWorld pw(false, {"BuildBarracks"}, [](gal::GalacticSetup& s) {
            s.map.max_fleet_move_distance = 130.0f;
            s.forces.push_back({0, 2u, tInfantry});
        }, [factor](gal::GalacticRules& r) { r.constants.trade_route_movement_factor = factor; });
        pw.run(2);
        const double v = token(pw, "FriendlyInternalConnectivity", 1, 0);
        std::printf("connectivity tokens: TradeRouteMovementFactor %.1f -> P1 internal %.2f\n", static_cast<double>(factor), v);
        CHECK(v == (factor > 1.0f ? 1.0 : 0.0));
    }
}

void test_ground_structure_slots() {
    const std::vector<std::string> only = {"BuildBarracks"};
    const auto map_ground = [](int32_t v) {
        return [v](gal::GalacticSetup& s) {
            for (auto& m : s.map.planets.max_ground_base) m = v;
        };
    };
    const auto slots = [](int32_t v) { return [v](gal::GalacticRules& r) { r.types[tPlanet].ground_structure_slots = v; }; };
    auto solve = [](ParityWorld& pw, bool& ok) {
        pw.run(2);  // first service: templates, budget
        ok = false;
        return pw.world->solve_potential_plan(0, "BuildBarracks", "Upgrade_Starbase", 0, &ok);
    };
    auto token = [](ParityWorld& pw, const char* text) {
        EquationSet e;
        e.add("T", text);
        e.link();
        EvalContext c;
        c.self = 0;
        c.target = 0;
        const EvalResult r = evaluate(e, e.find("T"), c, pw.world->resolver());
        CHECK(r.ok);
        return r.value;
    };
    bool ok = false;
    {
        // No Special_Structures_Land (-1): unlimited; the tokens fall back to 5.
        ParityWorld pw(false, only);
        const std::vector<uint32_t> s = solve(pw, ok);
        CHECK(ok && pw.has(s, tBarracks));
        CHECK(galactic_ai_ground_slot_max(*pw.sim, 0) == -1 && galactic_ai_ground_slots_used(*pw.sim, 0) == 1);
        CHECK(galactic_ai_ground_slots_used(*pw.sim, 2) == 0 && galactic_ai_ground_slot_max(*pw.sim, 99) == 0);
        CHECK(token(pw, "Variable_Target.MaxStructureSlotsUnnormalized") == 5.0);
        CHECK(token(pw, "Variable_Target.OpenStructureSlotsUnnormalized") == 4.0);
    }
    {
        // 3 slots, the map's <Max_Ground_Base> 0 (as on every shipped planet): 1 used < 3 -> solved.
        ParityWorld pw(false, only, map_ground(0), slots(3));
        const std::vector<uint32_t> s = solve(pw, ok);
        std::printf("ground slots: Special_Structures_Land 3, Max_Ground_Base 0 -> %s\n", ok ? "solved" : "vetoed");
        CHECK(ok && pw.has(s, tBarracks));
        CHECK(galactic_ai_ground_slot_max(*pw.sim, 0) == 3);
        CHECK(token(pw, "Variable_Target.MaxStructureSlotsUnnormalized") == 3.0);
        CHECK(token(pw, "Variable_Target.OpenStructureSlotsUnnormalized") == 2.0);
        CHECK(token(pw, "Variable_Target.MaxGroundbaseLevelUnnormalized") == 3.0);
        CHECK(token(pw, "Variable_Target.MaxStructureSlots") == 3.0 / 5.0);
    }
    {
        // mcx5 t02 (AI_GALACTIC_TOKENS §4 [H]): the normalisers are the GameConstants maxima, not a port 5 (levels_10).
        ParityWorld pw(false, only, map_ground(0), [](gal::GalacticRules& r) {
            r.types[tPlanet].ground_structure_slots = 3;
            r.constants.max_special_structures = 10;
            r.constants.max_starbase_level = 10;
            r.constants.max_groundbase_level = 4;
        });
        solve(pw, ok);
        CHECK(token(pw, "Variable_Target.MaxStructureSlots") == 3.0 / 10.0);
        CHECK(token(pw, "Variable_Target.StarbaseLevel") == token(pw, "Variable_Target.StarbaseLevelUnnormalized") / 10.0);
        CHECK(token(pw, "Variable_Target.MaxGroundbaseLevel") == 3.0 / 4.0);
        // MaxStructureSlots fails with MaximumSpecialStructures 0 (0x65e540); the unnormalised form does not.
        ParityWorld zero(false, only, map_ground(0), [](gal::GalacticRules& r) { r.constants.max_special_structures = 0; });
        solve(zero, ok);
        EquationSet e;
        e.add("T", "Variable_Target.MaxStructureSlots");
        e.link();
        EvalContext c;
        c.self = 0;
        c.target = 0;
        CHECK(!evaluate(e, e.find("T"), c, zero.world->resolver()).ok);
    }
    {
        // 1 slot, already used by the Barracks: vetoed although <Max_Ground_Base> is 5.
        ParityWorld pw(false, only, map_ground(5), slots(1));
        const std::vector<uint32_t> s = solve(pw, ok);
        std::printf("ground slots: Special_Structures_Land 1 (used 1), Max_Ground_Base 5 -> %s\n", ok ? "solved" : "vetoed");
        CHECK(!ok && !pw.has(s, tBarracks));
        CHECK(token(pw, "Variable_Target.OpenStructureSlotsUnnormalized") == 0.0);
    }
    {
        // Build_Max_Instances_Per_Planet 1 with one Barracks present: vetoed with unlimited slots.
        ParityWorld pw(false, only, {}, [](gal::GalacticRules& r) { r.types[tBarracks].max_instances_per_planet = 1; });
        const std::vector<uint32_t> s = solve(pw, ok);
        CHECK(!ok && !pw.has(s, tBarracks));
    }
}

// a2m r2 (A2M_R2_RE_A §1.5) [H]: a structure's ETA includes the target queue's wait. The target P0 is held, so its
// source list starts at P0 and the structure marks P0's ground pool entry used: ETA = the planet production queue's time
// (0x401ba0 on the first solve: the current item's remaining time + the rest's build times) + the build time.
void test_structure_eta_queue_wait() {
    ParityWorld pw(false, {"BuildBarracks"});
    pw.run(2);
    bool ok = false;
    float idle = -1.0f, busy = -1.0f;
    pw.world->solve_potential_plan(0, "BuildBarracks", "Upgrade_Starbase", 0, &ok, &idle);
    CHECK(ok && idle > 0.0f);
    CHECK(pw.sim->enqueue(0, 0, tInfantry) == commands::RejectReason::None);
    CHECK(pw.sim->enqueue(0, 0, tInfantry) == commands::RejectReason::None);
    const auto q = pw.sim->queue_of(0, 0);
    CHECK(q.size() == 2);
    const float wait = q.size() == 2 ? q[0].remaining + q[1].build_time : 0.0f;
    ok = false;
    pw.world->solve_potential_plan(0, "BuildBarracks", "Upgrade_Starbase", 0, &ok, &busy);
    std::printf("structure ETA: idle %.3f, queue wait %.3f -> %.3f\n", static_cast<double>(idle), static_cast<double>(wait),
                static_cast<double>(busy));
    CHECK(ok && wait > 0.0f && busy == wait + idle);
}

// a2m r4 (A1_READINGS §28.6 step 3, AI_GALACTIC_2 §2.3 market step 5) [H]: a PotentialPlan's AIPlanetBuildQueue slot
// is made when its goal is accepted (0x6c2d60, inside Resolve_Category), so it is there when the plan starts, and the
// production start of the matching task removes it. The port made it at the next Commit's step 4 instead, after the
// production had started, so the slot was never removed and the finished build counted in every later re-solve ETA
// at that planet (the Rebel Naboo mine at 744 in seed 0).
void test_queue_slot_lifetime() {
    ParityWorld pw(false, {"BuildBarracks"});
    const auto slots = [&pw] {
        size_t n = 0;
        for (PlanetIndex p = 0; p < pw.sim->planets().size(); ++p) n += pw.world->planet_queue_slots(p, 0) + pw.world->planet_queue_slots(p, 1);
        return n;
    };
    const auto barracks_queued = [&pw](PlanetIndex& at) {
        for (PlanetIndex p = 0; p < pw.sim->planets().size(); ++p)
            for (uint32_t q = 0; q < 2; ++q)
                for (const gal::BuildEntry& e : pw.sim->queue_of(p, q))
                    if (e.type == tBarracks && e.player == 0) {
                        at = p;
                        return true;
                    }
        return false;
    };
    size_t log_seen = 0;
    int32_t accepted = -1, started = -1;
    size_t slots_at_accept = 0, slots_after_start = 99, holes_after_start = 0;
    PlanetIndex at = kInvalidPlanet;
    for (int32_t f = 1; f <= 30 * 200 && (started < 0 || f < started + 30 * 60); ++f) {
        pw.sim->update();
        pw.world->update_player(0, f, true, false);
        const std::vector<AiDecision>& log = pw.world->decision_log();
        for (; log_seen < log.size(); ++log_seen)
            if (accepted < 0 && log[log_seen].text.find("BUILDBARRACKS for") != std::string::npos) {
                accepted = f;
                slots_at_accept = slots();
            }
        if (started < 0 && barracks_queued(at)) started = f;
        if (started >= 0) {
            slots_after_start = slots();
            holes_after_start = queue_slot_holes(*pw.world, pw.sim->planets().size());
        }
    }
    const float wait = at != kInvalidPlanet ? pw.world->planet_queue_wait(at, 0) : -1.0f;
    float own = 0.0f;
    if (at != kInvalidPlanet) {
        const auto q = pw.sim->queue_of(at, 0);
        for (size_t i = 0; i < q.size(); ++i) own += i == 0 ? q[i].remaining : q[i].build_time;
    }
    std::printf("queue slot lifetime: accepted %d (slots %zu), production %d, slots %zu a minute later, wait %.2f (queue %.2f)\n",
                accepted, slots_at_accept, started, slots_after_start, static_cast<double>(wait), static_cast<double>(own));
    CHECK(accepted > 0 && slots_at_accept >= 1);           // made at accept, before the plan's first commit step 4
    CHECK(started >= accepted && slots_after_start == 0);  // the production start removed it; no later commit re-made it
    CHECK(holes_after_start >= 1);                          // #196: cleared in place (step 5), the slot stays as a hole
    CHECK(wait == own);                                     // the re-solve wait has no stale slot
}

// #196 (legacy docs/re/BKG1_RE_ANSWERS.md §5 b0122) [H]: AIPlanetBuildQueue slots are positional. 0x53b810 reuses the
// first empty slot, else appends; the PP destructor's 0x6c2520 -> 0x53c730 and the production start (market step 5)
// clear (type, owner) in place, leaving the flag byte; 0x53bda0 sums the live flag-0 slots and cuts the vector after the
// last of them, so trailing suspended slots are gone and the PP's later re-assert (0x53bee0 flag 0) is a no-op; step 5
// clears only the producing queue's first (type, PP) slot, so a slot reserved at A for a build produced at B stays.
void test_queue_slots_positional() {
    constexpr uint32_t kA = 7, kB = 8;
    {  // a released slot leaves a hole; the next reservation fills it, the one after appends
        PlanetBuildQueue q;
        CHECK(q.reserve_slot(1, kA, 10.0f) == 0);
        CHECK(q.reserve_slot(2, kB, 20.0f) == 1);
        CHECK(q.reserve_slot(3, kA, 30.0f) == 2);
        q.release_slots(2);
        CHECK(q.reservations.size() == 3 && q.live_slots() == 2);
        CHECK(q.reservations.size() == 3 && !q.reservations[1].live() && q.reservations[1].pp == -1);
        CHECK(q.reservations.size() == 3 && q.reservations[2].pp == 3);  // indices stay
        CHECK(q.reserve_slot(4, kB, 40.0f) == 1);
        CHECK(q.reservations.size() == 3 && q.reservations[1].pp == 4 && q.reservations[1].type == kB);
        CHECK(q.reserve_slot(5, kB, 50.0f) == 3);
    }
    {  // step 5 clears the first (type, PP) slot in place; the flag byte and the later slots' indices stay
        PlanetBuildQueue q;
        q.reserve_slot(1, kA, 10.0f);
        q.reserve_slot(1, kB, 20.0f);
        q.reserve_slot(1, kA, 30.0f);
        q.flag_slots(1, true);
        CHECK(!q.consume_slot(kA, 2));  // another PP's build
        CHECK(q.consume_slot(kA, 1));
        CHECK(q.reservations.size() == 3 && !q.reservations[0].live() && q.reservations[0].pp == -1);
        CHECK(q.reservations.size() == 3 && q.reservations[0].suspended);
        CHECK(q.reservations.size() == 3 && q.reservations[1].type == kB && q.reservations[2].type == kA && q.reservations[2].pp == 1);
        CHECK(q.consume_slot(kA, 1) && q.live_slots() == 1 && q.reservations.size() == 3);
    }
    {  // reserved at A, produced at B: B's step 5 never touches A; a B slot of the same (type, PP) is the one consumed
        PlanetBuildQueue a, b;
        a.reserve_slot(1, kA, 10.0f);
        CHECK(!b.consume_slot(kA, 1) && a.live_slots() == 1);
        b.reserve_slot(1, kA, 10.0f);
        CHECK(b.consume_slot(kA, 1) && b.live_slots() == 0 && a.live_slots() == 1 && a.reservations[0].pp == 1);
    }
    {  // the re-solve read: live flag-0 sum, then the cut after the last of them
        PlanetBuildQueue q;
        q.reserve_slot(1, kA, 10.0f);  // 0: counts
        q.reserve_slot(2, kB, 20.0f);  // 1: suspended (PP 2 not re-asserted yet)
        q.reserve_slot(3, kA, 30.0f);  // 2: released -> empty
        q.reserve_slot(2, kA, 40.0f);  // 3: suspended
        q.flag_slots(2, true);
        q.release_slots(3);
        CHECK(q.counted_time() == 10.0f);
        q.cut_tail();
        CHECK(q.reservations.size() == 1 && q.reservations[0].pp == 1);
        q.flag_slots(2, false);  // PP 2 re-asserted: its slots are gone, nothing comes back
        CHECK(q.reservations.size() == 1 && q.counted_time() == 10.0f);
        CHECK(q.reserve_slot(4, kB, 50.0f) == 1);  // another PP at PP 2's old index: the owner check keeps PP 2 off it
        q.flag_slots(2, true);
        CHECK(q.reservations.size() == 2 && !q.reservations[1].suspended && q.counted_time() == 60.0f);
        q.release_slots(2);
        CHECK(q.live_slots() == 2);
    }
    {  // no live flag-0 slot: nothing is cut; trailing empty slots after the last counted one are trimmed
        PlanetBuildQueue q;
        q.reserve_slot(1, kA, 10.0f);
        q.reserve_slot(2, kB, 20.0f);
        q.flag_slots(1, true);
        q.flag_slots(2, true);
        CHECK(q.counted_time() == 0.0f);
        q.cut_tail();
        CHECK(q.reservations.size() == 2);
        PlanetBuildQueue e;
        e.reserve_slot(1, kA, 10.0f);
        e.reserve_slot(2, kB, 20.0f);
        e.reserve_slot(3, kB, 30.0f);
        e.release_slots(2);
        e.release_slots(3);
        e.cut_tail();
        CHECK(e.reservations.size() == 1);
    }
}

// #196: a save taken while a queue holds an empty slot (the Barracks' slot after its production start) and loaded into a
// rebuilt world continues exactly as the uninterrupted run (AI hash every frame); the hole survives the round trip.
void test_queue_slot_hole_save() {
    ParityWorld a(false, {"BuildBarracks"}), b(false, {"BuildBarracks"});
    const size_t planets = a.sim->planets().size();
    auto step = [](ParityWorld& pw, int32_t f) {
        pw.sim->update();
        pw.world->update_player(0, f, true, false);
    };
    auto digest = [](const ParityWorld& pw) {
        StateHasher h;
        pw.world->hash(h);
        pw.sim->hash_state(h);
        return h.digest();
    };
    int32_t f = 1, saved_at = -1;
    for (; f <= 30 * 300 && saved_at < 0; ++f) {
        step(a, f);
        step(b, f);
        if (queue_slot_holes(*a.world, planets) >= 1) saved_at = f;
    }
    CHECK(saved_at > 0);
    if (saved_at < 0) return;
    ByteWriter w;
    b.world->write(w);
    b.world.reset();
    b.make_world();
    {  // #960: only the current version (11) is read; the image stamped with an older one (6 - 10 were read before) is
       // refused, and the refusal names the chunk, the saved version and the version this build reads
        std::vector<std::string> warnings;
        log::set_sink([&warnings](log::Level level, std::string_view channel, std::string_view message) {
            if (level == log::Level::Warn && channel == "save") warnings.emplace_back(message);
        });
        bool all_refused = w.bytes().size() > 4 && w.bytes()[0] == 11;
        for (uint8_t v = 6; v <= 10; ++v) {
            std::vector<uint8_t> older = w.bytes();
            older[0] = v;
            ByteReader ro(older);
            all_refused = !b.world->read(ro) && all_refused;
        }
        log::set_sink(nullptr);
        CHECK(all_refused && warnings.size() == 5);
        CHECK(!warnings.empty() && warnings.back().find("ai (GalacticAiWorld) is save version 10") != std::string::npos &&
              warnings.back().find("reads only version 11") != std::string::npos);
    }
    ByteReader r(w.bytes());
    const bool loaded = b.world->read(r) && r.done();
    CHECK(loaded);
    CHECK(queue_slot_holes(*b.world, planets) == queue_slot_holes(*a.world, planets));
    CHECK(digest(a) == digest(b));
    if (!lua_state_persists()) {
        std::printf("queue slot hole save: PENDING n1-lua (no lockstep continuation)\n");
        return;
    }
    int32_t differ = -1;
    for (const int32_t end = f + 30 * 120; f < end && differ < 0; ++f) {
        step(a, f);
        step(b, f);
        if (digest(a) != digest(b)) differ = f;
    }
    std::printf("queue slot hole save: saved at %d with %zu empty slot(s), 120 s lockstep %s\n", saved_at,
                queue_slot_holes(*a.world, planets), differ < 0 ? "identical" : "DIFFERS");
    CHECK(differ < 0);
}

// A2 f t01 (2): BudgetFractionToBuild 0x667120 fails only without a goal system / for an unknown type. Before the
// budget's Init it reads the constructed zeros (an empty category = income rate + credits; a category = 0 / 0 -> D = 0
// -> never), so a template budget equation that reads it does not fail at Init (AI_GALACTIC_2 §3.2): the category keeps
// its weight and gets its share of the starting credits.
void test_budget_fraction_before_init() {
    const char* frac = "Variable_Self.BudgetFractionToBuild {Parameter_Type = \"Barracks\"}";
    const char* frac_infra = "Variable_Self.BudgetFractionToBuild {Parameter_Type = \"Barracks\", Parameter_Category = \"Infrastructure\"}";
    auto token = [](ParityWorld& pw, const char* text, bool& ok) {
        EquationSet e;
        e.add("T", text);
        e.link();
        EvalContext c;
        c.self = 0;
        const EvalResult r = evaluate(e, e.find("T"), c, pw.world->resolver());
        ok = r.ok;
        return r.value;
    };
    bool ok = false;
    {
        ParityWorld pw(false, {"BuildBarracks"});  // no update yet: the budget is not initialised
        const double all = token(pw, frac, ok);
        CHECK(ok && all > 0.0 && all <= 500.0 / 6000.0);  // R / (time * income rate + credits)
        const double infra = token(pw, frac_infra, ok);
        CHECK(ok && infra == static_cast<double>(1.0e18f));  // D = 0 -> (double)1e18f (A2H_GALACTIC_AI_RE §2 step 6)
        CHECK(pw.world->tactical_budget_rows(0).empty() || pw.world->tactical_budget_rows(0)[0].available == 0.0f);
    }
    {
        ParityWorld pw(false, {"BuildBarracks"}, {}, {}, [frac_infra](EquationSet& e) {
            e.add("Infra_Budget", std::string("3 + 0 * ") + frac_infra);  // wins over the synthetic "3"
        });
        pw.run(1);  // first service: templates, budget Init
        int funded = 0;
        float total = 0.0f;
        for (const GalacticAiWorld::TacticalBudgetRow& r : pw.world->tactical_budget_rows(0)) {
            funded += r.available > 0.0f ? 1 : 0;
            total += r.available;
        }
        // Leaf cache (AI_GALACTIC_TOKENS §9.9): the key is the parameter set only, so this query hits the entry the
        // budget Init stored while the budget was still empty (D <= 0 -> (double)1e18f) until its 5 s lifetime runs out.
        const double cached = token(pw, frac_infra, ok);
        CHECK(ok && cached == static_cast<double>(1.0e18f));
        // Read afresh at the same frame (the AI queues its Barracks within the 5 s, after which the in-progress head
        // decides the token instead of the pool).
        const_cast<GalacticSimTokenResolver&>(pw.world->resolver()).clear_cache();
        const double infra = token(pw, frac_infra, ok);
        std::printf("budget init with BudgetFractionToBuild in Infra_Budget: %d funded categories, total %.0f, Barracks fraction %.4f\n",
                    funded, static_cast<double>(total), infra);
        CHECK(funded == 2);                      // Offensive and Infrastructure (Defensive = Zero)
        CHECK(ok && infra > 0.0 && infra < 1.0);  // Infrastructure holds more than one Barracks
    }
}

// A2f t02 R1: ProductionM vetoes a produced candidate whose Setup C time is 1e18 (no source planet passes 0x2804d0, or a
// structure 0x2804d0 refuses at the target) [port: AI_GALACTIC_2 §1.4 has no such veto]. Cases from the HotM diagnosis
// (legacy docs/re/A2F_PRODUCTION_STALL_DIAG.md): a zero-cost hero type (Veers_AT_AT_Walker), Build_Initially_Locked never
// unlocked (TIE_Fighter_Squadron), a structure whose Required_Special_Structures is missing at the target (Heavy /
// Advanced Vehicle Factory). Free-store units of such types still join (FreeStore score, Production 0.5). Category-mask
// teams no longer drop zero-cost types (no cost rule in §1.3).
void test_production_unbuildable() {
    bool ok = false;
    float eta = -1.0f;
    const auto no_hero = [](gal::GalacticSetup& s) {
        s.forces.erase(std::remove_if(s.forces.begin(), s.forces.end(), [](const auto& f) { return f.type == tTypes; }), s.forces.end());
        own_p2(s);
    };
    {
        // HeroShip (cost 0, the HotM Veers case) not on the free store: listed first in the team and tied with the
        // Corvette, it used to win and wait on the market forever; now vetoed, the Corvette is produced.
        ParityWorld pw(false, {"HeroDeny"}, no_hero);
        pw.run(2);
        const std::vector<uint32_t> s = pw.world->solve_potential_plan(0, "HeroDeny", "Conquer_Planet", 3, &ok, &eta);
        std::printf("unbuildable: zero-cost hero type off the free store -> %s, hero %s, corvette %s, eta %.1f\n", ok ? "solved" : "failed",
                    pw.has(s, pw.hero) ? "yes" : "no", pw.has(s, tCorvette) ? "yes" : "no", static_cast<double>(eta));
        CHECK(ok && !pw.has(s, pw.hero) && pw.has(s, tCorvette));
        CHECK(eta > 0.0f);  // every produced selection has a source planet: the ETA counts it
        // On the free store the same hero type joins (free units are not vetoed).
        ParityWorld fs(false, {"HeroDeny"});
        fs.run(2);
        const std::vector<uint32_t> f = fs.world->solve_potential_plan(0, "HeroDeny", "Conquer_Planet", 3, &ok, &eta);
        CHECK(ok && fs.has(f, fs.hero));
    }
    {
        // a2m t05 (A2M_T04_RE_ANSWERS Q2): Production Setup C 0x664210 and the ETA 0x6639f0 have no surface test of their
        // own; the can-build gate's step 24 lets a space unit through at a planet without an accessible surface (the
        // retail Interceptor4_Frigate at The_Maw). Every planet type surface-inaccessible: the Corvette is still produced.
        ParityWorld pw(false, {"HeroDeny"}, no_hero, [](gal::GalacticRules& r) {
            for (gal::TypeInfo& t : r.types) t.surface_accessible = false;
        });
        pw.run(2);
        const std::vector<uint32_t> s = pw.world->solve_potential_plan(0, "HeroDeny", "Conquer_Planet", 3, &ok, &eta);
        std::printf("unbuildable: no accessible surface anywhere -> %s, corvette %s, eta %.1f\n", ok ? "solved" : "failed",
                    pw.has(s, tCorvette) ? "yes" : "no", static_cast<double>(eta));
        CHECK(ok && pw.has(s, tCorvette) && eta > 0.0f);
    }
    {
        // Build_Initially_Locked (TIE_Fighter_Squadron in HotM): vetoed until unlocked; with the hero gone too the solve fails.
        ParityWorld pw(false, {"HeroDeny"}, no_hero, [](gal::GalacticRules& r) { r.types[tCorvette].build_initially_locked = true; });
        pw.run(2);
        const std::vector<uint32_t> s = pw.world->solve_potential_plan(0, "HeroDeny", "Conquer_Planet", 3, &ok);
        std::printf("unbuildable: locked Corvette -> %s (%zu selected)\n", ok ? "solved" : "failed", s.size());
        CHECK(!ok && s.empty());
        pw.sim->unlock_type(0, tCorvette);
        const std::vector<uint32_t> u = pw.world->solve_potential_plan(0, "HeroDeny", "Conquer_Planet", 3, &ok);
        CHECK(ok && pw.has(u, tCorvette) && !pw.has(u, pw.hero));
    }
    {
        // A structure needing a structure the target lacks (the Heavy / Advanced Vehicle Factory case): the Barracks
        // needs a Barracks; P0 holds one, P1 (the Empire's too) none.
        const auto needs = [](gal::GalacticRules& r) { r.types[tBarracks].required_special_structures = {tBarracks}; };
        ParityWorld pw(false, {"BuildBarracks"}, {}, needs);
        pw.run(2);
        const std::vector<uint32_t> at0 = pw.world->solve_potential_plan(0, "BuildBarracks", "Upgrade_Starbase", 0, &ok);
        CHECK(ok && pw.has(at0, tBarracks));
        const std::vector<uint32_t> at1 = pw.world->solve_potential_plan(0, "BuildBarracks", "Upgrade_Starbase", 1, &ok);
        std::printf("unbuildable: Barracks needing a Barracks at P1 -> %s\n", ok ? "solved" : "vetoed");
        CHECK(!ok && at1.empty());
        ParityWorld free_rule(false, {"BuildBarracks"});  // control: no requirement -> P1 solves
        free_rule.run(2);
        const std::vector<uint32_t> c1 = free_rule.world->solve_potential_plan(0, "BuildBarracks", "Upgrade_Starbase", 1, &ok);
        CHECK(ok && free_rule.has(c1, tBarracks));
    }
    {
        // Category-mask team "Corvette": a zero-cost non-hero CORVETTE type is listed (no cost rule in §1.3). Produced it
        // is vetoed (the Corvette is built); on the free store it joins.
        uint32_t zc = 0;
        const auto add = [&zc](gal::GalacticRules& r) {
            zc = static_cast<uint32_t>(r.types.size());
            gal::TypeInfo z = r.types[tCorvette];
            z.name = "ZeroCorvette";
            z.build_cost = 0;
            r.types.push_back(z);
        };
        const auto cat = [&zc](std::vector<GalacticAiTypeInfo>& t) { t[zc].categories = {"CORVETTE"}; };
        ParityWorld pw(false, {"MaskCorvette"}, own_p2, add, {}, cat);
        pw.run(2);
        const std::vector<uint32_t> s = pw.world->solve_potential_plan(0, "MaskCorvette", "Conquer_Planet", 3, &ok);
        CHECK(ok && pw.has(s, tCorvette) && !pw.has(s, zc));
        ParityWorld fs(false, {"MaskCorvette"}, [&zc](gal::GalacticSetup& st) { st.forces.push_back({0, 0, zc}); }, add, {}, cat);
        fs.run(2);
        const std::vector<uint32_t> f = fs.world->solve_potential_plan(0, "MaskCorvette", "Conquer_Planet", 3, &ok);
        std::printf("unbuildable: zero-cost CORVETTE type on the free store -> %s, joins %s\n", ok ? "solved" : "failed",
                    fs.has(f, zc) ? "yes" : "no");
        CHECK(ok && fs.has(f, zc) && !fs.has(f, tCorvette));
    }
}

GoalSystemConfig galactic_goal_config() {
    GoalSystemConfig c;
    c.nominal_allowed_time = true;  // as the galactic AI
    return c;
}

int64_t late_goal_released_after(bool removable, float eta, LateMode mode, float nominal, int64_t* created) {
    AiDefinitions defs;
    defs.add_goals(kLateGoals, "g.xml");
    defs.link();
    LateHooks hooks;
    hooks.removable = removable;
    hooks.eta = eta;
    hooks.nominal = nominal;
    hooks.mode = mode;
    LearningSystem learning;
    SimRng rng(1);
    GoalSystem gs;
    gs.init(defs, {{0u, "F"}}, &hooks, &learning, nullptr, &rng, galactic_goal_config());
    for (int64_t f = 1; f <= 1200 && hooks.ended < 0; ++f) {
        hooks.now = f;
        gs.service(f);
    }
    if (created) *created = hooks.created;
    return hooks.created > 0 && hooks.ended > 0 ? hooks.ended - hooks.created : -1;
}

void test_goal_time_drop() {
    CHECK(galactic_maintenance_eta(10.0f, 300, 300) == 10.0f);
    CHECK(galactic_maintenance_eta(0.0f, 300, 690) == 0.0f);  // 0x722a30: elapsed is added only when the production time > 0
    CHECK(galactic_maintenance_eta(4.0f, 300, 391) > 7.0f);
    // ETA 10, tolerance 1.3 (AllowedTime 13). Stalled: 10 + elapsed > 13 after 3 s (90 frames).
    const int64_t stalled = late_goal_released_after(true, 10.0f, LateMode::Stalled);
    // On schedule: max(10 - elapsed, 0) + elapsed stays 10 <= 13, then the production time is 0 and the goal is never dropped.
    const int64_t on_time = late_goal_released_after(true, 10.0f, LateMode::OnSchedule);
    std::printf("goal time drop: ETA 10, tolerance 1.3 -> stalled released after %lld frames, on schedule after %lld\n",
                static_cast<long long>(stalled), static_cast<long long>(on_time));
    CHECK(stalled > 90 && stalled <= 92);
    CHECK(on_time < 0);
    CHECK(late_goal_released_after(false, 10.0f, LateMode::Stalled) < 0);  // Set_As_Goal_System_Removable(false): kept
    CHECK(late_goal_released_after(true, 0.0f, LateMode::Stalled) < 0);    // ETA 0 -> AllowedTime 0 = no limit

    // 0x525200 in a world (AI_GALACTIC_2 §3.4): a Barracks plan at P0 (Upgrade_Starbase goal). While its build
    // task waits on the market it is > 0; from production start (the bid record is released) it is 0.
    ParityWorld pw(false, {"BuildBarracks"});
    float first = -1.0f, last = -1.0f, peak = 0.0f;
    int64_t seen = 0, zero_after = 0;
    int32_t plan = -1;
    for (int32_t f = 1; f <= 30 * 120; ++f) {
        pw.sim->update();
        pw.world->update_player(0, f, true, false);
        const AiContext* c = pw.world->context(0);
        if (plan < 0 && c)
            for (const auto& cat : c->goals.active())
                for (const Goal& g : cat)
                    if (g.running >= 0 && plan < 0) plan = g.running;
        if (plan < 0) continue;
        const float t = pw.world->plan_production_time(plan);
        if (t > 0.0f) {
            if (first < 0.0f) first = t;
            last = t;
            peak = std::max(peak, t);
            ++seen;
        } else if (seen > 0) {
            ++zero_after;
        }
    }
    std::printf("goal time drop: Barracks plan %d production time first %.1f, peak %.1f, last %.1f (%lld frames > 0, %lld at 0 after)\n",
                plan, static_cast<double>(first), static_cast<double>(peak), static_cast<double>(last), static_cast<long long>(seen),
                static_cast<long long>(zero_after));
    CHECK(plan >= 0 && seen > 0 && first > 0.0f && zero_after > 0);
    CHECK(pw.world->plan_production_time(-1) == 0.0f && pw.world->plan_production_time(123456) == 0.0f);
}

// ================================================================ A2f t09: AllowedTime base (A2F_RE_READS §1.4 item 2)
//
// 0x692860: Time_Limit without a PP, else 0x6c0450(PP) x Build_Time_Delay_Tolerance; 0x6c0450 = the float sum of btime(T, none)
// over the PP's selection x the plan player's Galactic_Build_Time_Multiplier (none: 1.0).
const Goal* last_active(const GoalSystem& gs) {
    const Goal* out = nullptr;
    for (const auto& cat : gs.active())
        for (const Goal& a : cat) out = &a;
    return out;
}

void test_goal_allowed_time_base() {
    // The multiplier lookup and the sum (galactic_goal_time.hpp).
    const std::vector<gal::DifficultyRules> diffs = {{"Easy", 1.0f, 1.5f}, {"Normal", 1.0f, 0.8f}, {"Hard", 1.0f, 0.6f}};
    CHECK(galactic_build_time_multiplier(diffs, 0) == 1.5f);
    CHECK(galactic_build_time_multiplier(diffs, 1) == 0.8f);
    CHECK(galactic_build_time_multiplier(diffs, 2) == 0.6f);
    CHECK(galactic_build_time_multiplier(diffs, 3) == 1.0f);
    CHECK(galactic_build_time_multiplier(diffs, gal::kNoIndex) == 1.0f);
    CHECK(galactic_build_time_multiplier({}, 0) == 1.0f);
    CHECK(galactic_nominal_time({10.0f, 12.0f, 0.5f}, 0.8f) == (10.0f + 12.0f + 0.5f) * 0.8f);
    CHECK(galactic_nominal_time({}, 1.5f) == 0.0f);

    // GoalSystem::allowed_time with and without a PP, galactic (nominal base) and tactical (ETA base) configuration.
    AiDefinitions defs;
    defs.add_goals(kLateGoals, "g.xml");  // Time_Limit 240, tolerance 1.3
    defs.link();
    LateHooks hooks;
    LearningSystem learning;
    SimRng rng(1);
    GoalSystem gal_gs, tac_gs;
    gal_gs.init(defs, {{0u, "F"}}, &hooks, &learning, nullptr, &rng, galactic_goal_config());
    tac_gs.init(defs, {{0u, "F"}}, &hooks, &learning, nullptr, &rng, {});
    Goal g;
    g.type = 0;
    g.eta = 10.0f;
    g.nominal_time = 30.0f;
    CHECK(gal_gs.allowed_time(g) == 240.0f && tac_gs.allowed_time(g) == 240.0f);  // no PP: Time_Limit
    g.plan = 0;
    CHECK(gal_gs.allowed_time(g) == 240.0f);  // a plan without a valid PP: still Time_Limit
    g.pp_valid = true;
    CHECK(gal_gs.allowed_time(g) == 30.0f * 1.3f);
    CHECK(tac_gs.allowed_time(g) == 10.0f * 1.3f);
    g.nominal_time = 0.0f;
    CHECK(gal_gs.allowed_time(g) == 0.0f);  // every build time 0: no limit

    // Accept (0x6b8660: allowed <= 0 || ETA <= allowed) and the maintenance drop read the nominal base: ETA 10 with a nominal
    // 20 (AllowedTime 26) survives a stall until ETA + elapsed > 26 (16 s); a nominal 5 (AllowedTime 6.5) rejects the plan.
    const int64_t longer = late_goal_released_after(true, 10.0f, LateMode::Stalled, 20.0f);
    int64_t created = 0;
    const int64_t rejected = late_goal_released_after(true, 10.0f, LateMode::Stalled, 5.0f, &created);
    std::printf("allowed time base: ETA 10, nominal 20 -> stalled released after %lld frames; nominal 5 -> created %lld\n",
                static_cast<long long>(longer), static_cast<long long>(created));
    CHECK(longer > 480 && longer <= 482);
    CHECK(rejected < 0 && created < 0);

    // Save / load keeps nominal_time; the galactic hash reads it, the tactical one does not.
    {
        LateHooks h1;
        h1.nominal = 20.0f;
        LearningSystem l1;
        SimRng r1(1);
        GoalSystem gs;
        gs.init(defs, {{0u, "F"}}, &h1, &l1, nullptr, &r1, galactic_goal_config());
        for (int64_t f = 1; f <= 60; ++f) {
            h1.now = f;
            gs.service(f);
        }
        const Goal* act = last_active(gs);
        CHECK(act && act->nominal_time == 20.0f && act->eta == 10.0f);
        ByteWriter w;
        gs.write(w);
        GoalSystem g2;
        g2.init(defs, {{0u, "F"}}, &h1, &l1, nullptr, &r1, galactic_goal_config());
        ByteReader rd(w.bytes());
        CHECK(g2.read(rd) && rd.done());
        const Goal* back = last_active(g2);
        CHECK(back && act && back->nominal_time == 20.0f && back->serial == act->serial);
        StateHasher ha, hb;
        gs.hash(ha);
        g2.hash(hb);
        CHECK(ha.digest() == hb.digest());
        // The same save with nominal_time 21: a different galactic hash, the same tactical one.
        std::vector<uint8_t> bytes = w.bytes();
        ByteWriter probe;
        probe.f32(20.0f);
        const std::vector<uint8_t> pat = probe.bytes();
        const auto at = std::search(bytes.begin(), bytes.end(), pat.begin(), pat.end());
        CHECK(at != bytes.end());
        if (at != bytes.end()) {
            ByteWriter other;
            other.f32(21.0f);
            const std::vector<uint8_t> rep = other.bytes();
            std::copy(rep.begin(), rep.end(), at);
            GoalSystem g3, t1, t3;
            g3.init(defs, {{0u, "F"}}, &h1, &l1, nullptr, &r1, galactic_goal_config());
            t1.init(defs, {{0u, "F"}}, &h1, &l1, nullptr, &r1, {});
            t3.init(defs, {{0u, "F"}}, &h1, &l1, nullptr, &r1, {});
            ByteReader r3(bytes), rt1(w.bytes()), rt3(bytes);
            CHECK(g3.read(r3) && t1.read(rt1) && t3.read(rt3));
            const Goal* changed = last_active(g3);
            CHECK(changed && changed->nominal_time == 21.0f);
            StateHasher hc, ht1, ht3;
            g3.hash(hc);
            t1.hash(ht1);
            t3.hash(ht3);
            CHECK(hc.digest() != ha.digest());
            CHECK(ht1.digest() == ht3.digest());
        }
    }

    // In a world: the active Barracks plan's goal carries 0x6c0450 of its live PP with the player's difficulty multiplier
    // (an "Easy" 1.5 entry here; the synthetic rules' Normal_Default is 1.0).
    ParityWorld pw(
        false, {"BuildBarracks"}, [](gal::GalacticSetup& s) { s.players[0].difficulty = 1; },
        [](gal::GalacticRules& r) { r.difficulties.push_back({"Easy", 1.0f, 1.5f}); });
    Goal found;
    bool have = false;
    for (int32_t f = 1; f <= 30 * 60 && !have; ++f) {
        pw.sim->update();
        pw.world->update_player(0, f, true, false);
        if (const AiContext* c = pw.world->context(0))
            for (const auto& cat : c->goals.active())
                for (const Goal& a : cat)
                    if (!have && a.pp_valid && !pw.world->potential_plan_selection(a.pp_handle).empty()) {
                        found = a;
                        have = true;
                    }
    }
    CHECK(have);
    if (have) {
        const std::vector<uint32_t> sel = pw.world->potential_plan_selection(found.pp_handle);
        std::vector<float> bt;
        for (const uint32_t t : sel) bt.push_back(static_cast<float>(pw.rules.types[t].build_time_seconds));
        const float expect = galactic_nominal_time(bt, 1.5f);
        std::printf("allowed time base: world goal %u, %zu selected, nominal %.2f (expected %.2f), ETA %.2f\n", found.serial,
                    sel.size(), static_cast<double>(found.nominal_time), static_cast<double>(expect), static_cast<double>(found.eta));
        CHECK(expect > 0.0f);
        CHECK(found.nominal_time == expect);
        CHECK(pw.world->potential_plan_nominal_time(found.pp_handle) == expect);
    }
    CHECK(pw.world->potential_plan_nominal_time(-5) == -1.0f && pw.world->potential_plan_selection(-5).empty());
}

// ================================================================ a2g t03: btime(T, none) with Production_Speed_Factor
//
// 0x371230 without a planet = T0 of GALACTIC_ECONOMY §2.3: float(uint32(float(Build_Time_Seconds) x Production_Speed_Factor)),
// truncated. It feeds 0x6c0450 (Goal::nominal_time) and BudgetFractionToBuild's D (AI_GALACTIC_TOKENS). Barracks 10 s x 0.75
// = 7.5 -> 7; with the player's Galactic_Build_Time_Multiplier 1.5 the nominal time is 10.5 (untruncated it would be 11.25).
void test_btime_none_speed_factor() {
    ParityWorld pw(
        false, {"BuildBarracks"}, [](gal::GalacticSetup& s) { s.players[0].difficulty = 1; },
        [](gal::GalacticRules& r) {
            r.constants.production_speed_factor = 0.75f;
            r.difficulties.push_back({"Easy", 1.0f, 1.5f});
        });
    Goal found;
    bool have = false;
    int32_t frame = 0;
    while (frame < 30 * 60 && !have) {
        pw.sim->update();
        pw.world->update_player(0, ++frame, true, false);
        if (const AiContext* c = pw.world->context(0))
            for (const auto& cat : c->goals.active())
                for (const Goal& a : cat)
                    if (!have && a.pp_valid && !pw.world->potential_plan_selection(a.pp_handle).empty()) {
                        found = a;
                        have = true;
                    }
    }
    CHECK(have);
    if (have) {
        const std::vector<uint32_t> sel = pw.world->potential_plan_selection(found.pp_handle);
        std::vector<float> bt, raw;
        for (const uint32_t t : sel) {
            const float p = static_cast<float>(pw.rules.types[t].build_time_seconds) * 0.75f;
            bt.push_back(std::floor(p));  // every build time here is small and positive
            raw.push_back(p);
        }
        const float expect = galactic_nominal_time(bt, 1.5f);
        const float untruncated = galactic_nominal_time(raw, 1.5f);
        std::printf("btime none: factor 0.75, %zu selected (Barracks %s), nominal %.2f (expected %.2f, untruncated %.2f)\n",
                    sel.size(), pw.has(sel, tBarracks) ? "yes" : "no", static_cast<double>(found.nominal_time),
                    static_cast<double>(expect), static_cast<double>(untruncated));
        CHECK(pw.has(sel, tBarracks));
        CHECK(found.nominal_time == expect);
        CHECK(pw.world->potential_plan_nominal_time(found.pp_handle) == expect);
        CHECK(expect != untruncated);  // the truncation is visible
        CHECK(gal::econ::build_time_t0(10, 0.75f) == 7.0f);
    }
    // BudgetFractionToBuild (0x667120): R / D, D = btime(T, none) x income rate + credits (every category). Run on until the
    // budget holds an income rate, so the time term is read.
    while (frame < 30 * 240) {
        const AiContext* c = pw.world->context(0);
        if (c && c->budget.income_per_second() > 0.0f) break;
        pw.sim->update();
        pw.world->update_player(0, ++frame, true, false);
    }
    EquationSet e;
    e.add("T", "Variable_Self.BudgetFractionToBuild {Parameter_Type = \"Barracks\"}");
    e.link();
    EvalContext c;
    c.self = 0;
    const EvalResult r = evaluate(e, e.find("T"), c, pw.world->resolver());
    const AiContext* ctx = pw.world->context(0);
    CHECK(r.ok && ctx);
    if (r.ok && ctx) {
        const double rate = static_cast<double>(ctx->budget.income_per_second());
        const double avail = static_cast<double>(pw.sim->credits(0));
        const bool building = !pw.sim->queue_of(0, 0).empty() || !pw.sim->queue_of(1, 0).empty();
        const double expect = 500.0 / (static_cast<double>(7.0f * ctx->budget.income_per_second()) + avail);  // float T x rate
        CHECK(!building);  // nothing of the type in progress: the pool term is read
        std::printf("btime none: BudgetFractionToBuild Barracks %.6f (rate %.3f, credits %.0f, expected %.6f, factor 1 %.6f)\n",
                    r.value, rate, avail, expect, 500.0 / (10.0 * rate + avail));
        CHECK(rate > 0.0);  // the time term is read
        CHECK(r.value == expect);
    }
}

// ================================================================ a2g t05 (a): nominal_time follows the plan_activatable re-solve
//
// Commit's 0x6c4a50 re-solves a new proposal's PP honouring the free-store reservations (A1_READINGS §28.6 step 3), and
// AllowedTime reads the re-solved selection. HeroDeny's team "HeroShip | Corvette = 1,1": the proposal's first
// solve takes the free-store hero (build time 50 s -> nominal 50) although another PP holds it (the first solve ignores
// +0x30, §28.5); the Commit's re-solve skips it and produces a Corvette (100 s -> nominal 100). The activated goal's
// nominal_time is the new one's. #828: the other PP is a running plan's own (HeroHold, a global goal whose thread never
// produces), reached through update_player.
// 0x6c4a50 also copies the re-solved net cost and ETA to the goal (G +0x78 / +0x7C, A2H_T06_TACTICAL_ETA §2.1) [H],
// so Resolve's fundable test and the budget add see them: the free hero's net 0 becomes the produced Corvette's cost. (The
// port kept the proposal's cost: on HotM the Empire's Build_Space_Forces reserved the first solve's Acclamator, 2500,
// while the re-solve built Tartan + Broadside, 3050, which left room for Build_Ground_Forces at frame 42.)
void test_goal_nominal_time_resolve() {
    ParityWorld pw(
        false, {"HeroHold", "HeroDeny"}, [](gal::GalacticSetup& s) { s.planet_type[2] = tPlanet; },  // P2 (the target) lets Corvettes in
        [](gal::GalacticRules& r) {
            r.types[tTypes].build_time_seconds = 50;  // HeroShip (pushed at tTypes)
            r.types[tCorvette].build_time_seconds = 100;
        });
    CHECK(pw.hero == tTypes);
    const objects::ObjectHandle hero = pw.world->free_store_supply(0, pw.hero);
    CHECK(static_cast<bool>(hero));
    std::map<uint32_t, std::pair<std::vector<uint32_t>, float>> at_proposal;  // goal serial -> (selection, nominal_time)
    std::map<uint32_t, std::pair<float, float>> cost_at_proposal;             // goal serial -> (cost, eta)
    uint32_t watched = 0;
    bool reserved = false, checked = false;
    for (int32_t f = 1; f <= 30 * 120 && !checked; ++f) {
        pw.sim->update();
        pw.world->update_player(0, f, true, false);
        const AiContext* c = pw.world->context(0);
        if (!c) continue;
        for (const auto& cat : c->goals.proposed())
            for (const Goal& g : cat) {
                if (!g.pp_valid || at_proposal.count(g.serial) != 0) continue;
                const std::vector<uint32_t> sel = pw.world->potential_plan_selection(g.pp_handle);
                at_proposal.emplace(g.serial, std::make_pair(sel, g.nominal_time));
                cost_at_proposal.emplace(g.serial, std::make_pair(g.cost, g.eta));
                // a HeroDeny proposal (targeted) that selected the hero while HeroHold's PP holds it
                const int32_t holder = pw.world->free_store_owner(hero);
                if (!reserved && g.target >= 0 && pw.has(sel, pw.hero) && holder >= 0 && holder != g.pp_handle) {
                    reserved = true;
                    watched = g.serial;
                }
            }
        for (const auto& cat : c->goals.active())
            for (const Goal& a : cat) {
                if (checked || !reserved || a.serial != watched) continue;
                const auto& before = at_proposal[a.serial];
                const std::vector<uint32_t> now_sel = pw.world->potential_plan_selection(a.pp_handle);
                std::printf("nominal re-solve: goal %u proposed with %zu selected (hero %s, nominal %.1f), active with %zu (hero %s, "
                            "corvette %s, nominal %.1f, PP %.1f)\n",
                            a.serial, before.first.size(), pw.has(before.first, pw.hero) ? "yes" : "no",
                            static_cast<double>(before.second), now_sel.size(), pw.has(now_sel, pw.hero) ? "yes" : "no",
                            pw.has(now_sel, tCorvette) ? "yes" : "no", static_cast<double>(a.nominal_time),
                            static_cast<double>(pw.world->potential_plan_nominal_time(a.pp_handle)));
                CHECK(before.second == 50.0f);
                CHECK(now_sel != before.first && !pw.has(now_sel, pw.hero) && pw.has(now_sel, tCorvette));
                CHECK(a.nominal_time == 100.0f);
                CHECK(a.nominal_time == pw.world->potential_plan_nominal_time(a.pp_handle));
                float net = -1.0f, eta = -1.0f;
                CHECK(pw.world->potential_plan_cost(a.pp_handle, &net, &eta));
                const auto& cost_before = cost_at_proposal[a.serial];
                std::printf("cost re-solve: goal %u proposed net %.1f eta %.2f, active net %.1f eta %.2f (PP %.1f / %.2f, Corvette %d)\n",
                            a.serial, static_cast<double>(cost_before.first), static_cast<double>(cost_before.second),
                            static_cast<double>(a.cost), static_cast<double>(a.eta), static_cast<double>(net), static_cast<double>(eta),
                            pw.rules.types[tCorvette].build_cost);
                CHECK(cost_before.first == 0.0f);  // the free-store hero costs nothing
                CHECK(a.cost == net && a.eta == eta);
                CHECK(a.cost == static_cast<float>(pw.rules.types[tCorvette].build_cost) && a.cost > 0.0f);
                checked = true;
            }
    }
    std::printf("nominal re-solve: reserved %s, goal %u checked %s\n", reserved ? "yes" : "no", watched, checked ? "yes" : "no");
    CHECK(reserved && checked);
}

ResolveOutcome resolve_once(float nominal, float resolved, bool budget, bool galactic) {
    AiDefinitions defs;
    defs.add_goals(kResolveGoals, "g.xml");
    defs.link();
    ResolveHooks hooks;
    hooks.nominal = nominal;
    hooks.resolved = resolved;
    hooks.budget = budget;
    LearningSystem learning;
    SimRng rng(1);
    GoalSystem gs;
    gs.init(defs, {{0u, "F"}}, &hooks, &learning, nullptr, &rng, galactic ? galactic_goal_config() : GoalSystemConfig{});
    gs.service(1);  // first pass: one slice, then Commit
    ResolveOutcome o;
    CHECK(gs.commits() == 1);
    for (const auto& cat : gs.active()) o.activated = o.activated || !cat.empty();
    CHECK(o.activated == (hooks.instantiated == 1));
    o.activatable_calls = hooks.activatable_calls;
    o.activation_failures = learning.recent_activation_failures(0, 0, 1);
    o.drops = hooks.drops;
    return o;
}

void test_goal_resolve_time_ok() {
    // The re-solve keeps nominal 20 (AllowedTime 40 >= 10): activated in the greedy phase.
    const ResolveOutcome keep = resolve_once(20.0f, -1.0f, true);
    CHECK(keep.activated && keep.activatable_calls == 1 && keep.activation_failures == 0);
    // Re-solved to nominal 5: AllowedTime 10 == ETA passes (the test is AllowedTime < ETA).
    const ResolveOutcome edge = resolve_once(20.0f, 5.0f, true);
    CHECK(edge.activated && edge.activatable_calls == 1 && edge.activation_failures == 0);
    // Re-solved to nominal 4.5: AllowedTime 9 < 10. plan_activatable and fundable pass; time_ok alone fails it twice
    // (greedy: failure recorded, break; weighted: failure recorded, released) and its PP is dropped.
    const ResolveOutcome late = resolve_once(20.0f, 4.5f, true);
    std::printf("resolve time_ok: nominal 20 -> %s, re-solved 5 -> %s, re-solved 4.5 -> %s (%d re-solves, %d activation failures, "
                "%d PP drops)\n",
                keep.activated ? "active" : "released", edge.activated ? "active" : "released", late.activated ? "active" : "released",
                late.activatable_calls, late.activation_failures, late.drops);
    CHECK(!late.activated && late.activatable_calls == 2 && late.activation_failures == 2 && late.drops >= 1);
    // Without a budget the accept test (0x6b8660's time / budget check) is skipped, so Resolve's time_ok is the only time
    // gate: an accepted nominal 4.5 is released there; nominal 0 (AllowedTime 0) is no limit.
    const ResolveOutcome nobudget = resolve_once(4.5f, -1.0f, false);
    CHECK(!nobudget.activated && nobudget.activatable_calls == 2 && nobudget.activation_failures == 2);
    const ResolveOutcome zero = resolve_once(0.0f, -1.0f, false);
    CHECK(zero.activated && zero.activation_failures == 0);
    // Tactical configuration (ETA base): AllowedTime = 10 x 2 = 20 >= 10 whatever nominal_time holds.
    const ResolveOutcome tactical = resolve_once(20.0f, 4.5f, true, false);
    CHECK(tactical.activated && tactical.activation_failures == 0);
}

// ================================================================ a2h t04: ActiveGoals 0x6e0490 (A2H_GALACTIC_AI_RE §1)
//
// Exactly one Parameter_Category (no default: none, or a repeated parameter, fails the token); the names' AIGoalCategoryType
// VALUES are OR'ed (a plain id enum: [Offensive|Infrastructure] = 0 | 3 = 3 = Infrastructure) and the active-set vector of
// the category with that value is counted (an exact key, every entry). Unknown name: fails [L]. Shipped use:
// Can_Reclaim_Excess_MajorItem_Budget (ActiveGoals {Parameter_Category = AIGoalCategoryType[MajorItem]} > 0). The
// synthetic goals: Conquer_Planet / Build_Space_Forces = Offensive, Upgrade_Starbase = Infrastructure; nothing is MajorItem.
void test_active_goals_category() {
    ParityWorld pw(false, {"BuildBarracks", "HeroDeny"}, [](gal::GalacticSetup& s) { s.planet_type[2] = tPlanet; });
    const int32_t off = pw.defs.find_category("Offensive"), infra = pw.defs.find_category("Infrastructure");
    CHECK(off >= 0 && infra >= 0 && pw.defs.find_category("MajorItem") >= 0 && pw.defs.find_category("No_Such_Category") < 0);
    CHECK(pw.defs.category_value[static_cast<size_t>(off)] == 0 && pw.defs.category_value[static_cast<size_t>(infra)] == 3);
    auto token = [&pw](const char* text, bool& ok) {
        EquationSet e;
        e.add("T", text);
        e.link();
        EvalContext c;
        c.self = 0;
        const EvalResult r = evaluate(e, e.find("T"), c, pw.world->resolver());
        ok = r.ok;
        return r.value;
    };
    size_t n_off = 0, n_infra = 0, n_all = 0;
    for (int32_t f = 1; f <= 30 * 120; ++f) {
        pw.sim->update();
        pw.world->update_player(0, f, true, false);
        const AiContext* c = pw.world->context(0);
        if (!c) continue;
        const auto& act = c->goals.active();
        n_off = act[static_cast<size_t>(off)].size();
        n_infra = act[static_cast<size_t>(infra)].size();
        n_all = 0;
        for (const auto& cat : act) n_all += cat.size();
        if (n_off > 0 && n_infra > 0 && n_off != n_infra) break;
    }
    bool ok = false;
    token("Variable_Self.ActiveGoals", ok);
    const bool ok_none = ok;
    const double v_off = token("Variable_Self.ActiveGoals {Parameter_Category = AIGoalCategoryType[Offensive]}", ok);
    CHECK(ok);
    const double v_infra = token("Variable_Self.ActiveGoals {Parameter_Category = AIGoalCategoryType[Infrastructure]}", ok);
    CHECK(ok);
    const double v_major = token("Variable_Self.ActiveGoals {Parameter_Category = AIGoalCategoryType[MajorItem]}", ok);
    CHECK(ok);
    // a2i t07 (A2I_TOKENS_RE §3.2-3.3) [H]: AIGoalCategoryType is a plain enum, so `[A|B]` (any '|') and an unknown name
    // do not convert: the equation never builds (not registered), so evaluating it fails. There is no OR of names.
    const char* unbuilt[] = {
        "Variable_Self.ActiveGoals {Parameter_Category = AIGoalCategoryType[Offensive|Infrastructure]}",
        "Variable_Self.ActiveGoals {Parameter_Category = AIGoalCategoryType[Offensive|Offensive]}",
        "Variable_Self.ActiveGoals {Parameter_Category = AIGoalCategoryType[No_Such_Category]}",
        "Variable_Self.ActiveGoals {Parameter_Category = AIGoalCategoryType[No_Such_Category|Infrastructure]}",
    };
    bool none_built = true;
    for (const char* text : unbuilt) {
        EquationSet e;
        none_built = none_built && e.add("T", text) == kUnresolved && e.find("T") == kUnresolved;
    }
    CHECK(none_built);
    token("Variable_Self.ActiveGoals {Parameter_Category = AIGoalCategoryType[No_Such_Category]}", ok);
    const bool ok_unknown = ok;
    token("Variable_Self.ActiveGoals {Parameter_Category = AIGoalCategoryType[Offensive|Infrastructure]}", ok);
    const bool ok_mixed = ok;
    // A non-literal parameter text naming a category still reaches the hook as one name.
    const double v_text = token("Variable_Self.ActiveGoals {Parameter_Category = \"Infrastructure\"}", ok);
    CHECK(ok);
    token("Variable_Self.ActiveGoals {Parameter_Category = AIGoalCategoryType[Offensive], "
          "Parameter_Category = AIGoalCategoryType[Infrastructure]}", ok);
    const bool ok_repeated = ok;
    // The failure is the equation's: a comparison over the token fails too (the same path as other failing tokens).
    token("Variable_Self.ActiveGoals > 0", ok);
    const bool ok_cmp = ok;
    std::printf("active goals: %zu active (Offensive %zu, Infrastructure %zu); token Offensive %.0f, Infrastructure %.0f, "
                "MajorItem %.0f, \"Infrastructure\" %.0f; [A|B] / unknown literals unbuilt %s; fails: none %s, unknown %s, "
                "Offensive|Infrastructure %s, repeated %s\n",
                n_all, n_off, n_infra, v_off, v_infra, v_major, v_text, none_built ? "yes" : "no", ok_none ? "no" : "yes",
                ok_unknown ? "no" : "yes", ok_mixed ? "no" : "yes", ok_repeated ? "no" : "yes");
    CHECK(n_off > 0 && n_infra > 0 && n_off != n_infra);
    CHECK(v_off == static_cast<double>(n_off) && v_infra == static_cast<double>(n_infra));
    CHECK(v_text == v_infra);
    CHECK(v_major == 0.0);
    CHECK(!ok_none && !ok_unknown && !ok_mixed && !ok_repeated && !ok_cmp);
}

// ================================================================ a2h t03: Maintenance / MaintenanceUnnormalized / NetIncome
//
// 0x669420 (A2H_GALACTIC_AI_RE §3) [H]: Self's fleets, every member: (cost / btime(T, none) / 30) x type Maintenance_Cost x
// faction Maintenance_Cost (float terms, double sum); surface units, starbases, structures and build time 0 add nothing;
// neutral faction 0; Maintenance = Unn / GrossIncomeUnnormalized; NetIncomeUnnormalized = Gross - Unn.
void test_maintenance_tokens() {
    ParityWorld pw(
        false, {"HeroDeny"}, [](gal::GalacticSetup& s) { s.forces.push_back({0, 0, tCorvette}); },
        [](gal::GalacticRules& r) {
            r.factions[0].maintenance_cost = 0.25f;  // Empire; the Rebel keeps 0
            r.types[tFrigate].maintenance_cost = 0.1f;
            r.types[tCorvette].maintenance_cost = 0.05f;
            r.types[tInfantry].maintenance_cost = 0.05f;  // on the surface: not counted
            r.types[tSB1].maintenance_cost = 0.3f;        // a starbase: not counted
            r.types[tTypes].maintenance_cost = 0.3f;      // HeroShip (build time 0): skipped
        });
    pw.run(2);
    auto token = [&pw](const char* text, int32_t self, bool& ok) {
        EquationSet e;
        e.add("T", text);
        e.link();
        EvalContext c;
        c.self = self;
        c.enemy = 1;
        const EvalResult r = evaluate(e, e.find("T"), c, pw.world->resolver());
        ok = r.ok;
        return r.value;
    };
    // Expected: the Empire's fleet members at P0 (Frigate, Corvette, HeroShip).
    int32_t frigates = 0, corvettes = 0;
    for (const gal::FleetState& f : pw.sim->fleets())
        if (f.alive && f.owner == 0)
            for (const objects::ObjectHandle u : f.contents) {
                frigates += pw.store->type(u) == tFrigate ? 1 : 0;
                corvettes += pw.store->type(u) == tCorvette ? 1 : 0;
            }
    const float kf = 0.1f * 0.25f, kc = 0.05f * 0.25f;
    const double expect = frigates * static_cast<double>(700.0f / 12.0f / 30.0f * kf) + corvettes * static_cast<double>(400.0f / 8.0f / 30.0f * kc);
    bool ok = false;
    const double unn = token("Variable_Self.MaintenanceUnnormalized", 0, ok);
    CHECK(ok);
    const double m = token("Variable_Self.Maintenance", 0, ok);
    CHECK(ok);
    const double gross = token("Variable_Self.GrossIncomeUnnormalized", 0, ok);
    CHECK(ok);
    const double net = token("Variable_Self.NetIncomeUnnormalized", 0, ok);
    CHECK(ok);
    const double rebel = token("Variable_Self.MaintenanceUnnormalized", 1, ok);  // faction Maintenance_Cost 0
    CHECK(ok);
    const double neutral = token("Variable_Self.MaintenanceUnnormalized", 2, ok);
    CHECK(ok);
    // Another root: the planet-force sum of the Empire's enemies' fleet upkeep (A2I_TOKENS_RE §1.1); the Rebel faction's
    // Maintenance_Cost is 0 here, so 0 (test_force_maintenance_tokens covers a non-zero case).
    const double enemy = token("Variable_Enemy.Maintenance", 0, ok);
    CHECK(ok);
    std::printf("maintenance: %d frigate(s), %d corvette(s) in fleets; Unn %.6f (expected %.6f), gross %.1f, Maintenance %.8f, net %.6f\n",
                frigates, corvettes, unn, expect, gross, m, net);
    CHECK(frigates == 1 && corvettes == 1);
    CHECK(unn == expect && unn > 0.06 && unn < 0.07);  // 0.048611 + 0.020833
    CHECK(gross > 0.0 && m == unn / gross && net == gross - unn);
    CHECK(rebel == 0.0 && neutral == 0.0 && enemy == 0.0);
}

// ================================================================ a2i t04: non-Self Maintenance, planet-force upkeep, NB* income
//
// A2I_TOKENS_RE §1 [H]: Target.<side>.MaintenanceUnnormalized (orbiting fleets of that side, each member by its OWNER's
// faction factor, f x u x rate in float, Parameter_Category), .Maintenance (/ Variable_Enemy's or Variable_Self's
// GrossIncomeUnnormalized, den <= 0 fails); a non-Self root's MaintenanceUnnormalized = Σ planets of the Enemy-side leaf;
// Gross / NetIncomeNBPTM / NBTF = num / Σ potential income (all planets, cached for the game / the root's planets), no
// clamp, den 0 -> 0 when num is 0, else fail.
void test_force_maintenance_tokens() {
    ParityWorld pw(
        false, {"HeroDeny"},
        [](gal::GalacticSetup& s) {
            // The Rebel: one frigate fleet over P7. Player 3 (a Rebel-faction player) holds nothing. Trade routes P0-P1
            // (0.5) and P1-P2 (0.25).
            s.forces = {{0, 0, tSB1}, {0, 0, tBarracks}, {0, 0, tFrigate}, {0, 0, tCorvette}, {0, 1, tInfantry}, {1, 7, tFrigate}};
            gal::PlayerSetup idle;
            idle.faction = 1;
            s.players.push_back(idle);
            s.map.routes.credit_gain_factor[0] = 0.5f;
            s.map.routes.credit_gain_factor[1] = 0.25f;
        },
        [](gal::GalacticRules& r) {
            r.factions[0].maintenance_cost = 0.25f;  // Empire
            r.factions[1].maintenance_cost = 0.5f;   // Rebel
            r.types[tFrigate].maintenance_cost = 0.1f;
            r.types[tCorvette].maintenance_cost = 0.05f;
        });
    pw.run(1);
    const gal::GalacticSim& sim = *pw.sim;
    CHECK(sim.players().size() == 4 && sim.planets_owned(3) == 0 && sim.planets_owned(0) > 0);
    auto token = [&pw](const char* text, int32_t self, int32_t enemy, int32_t target, bool& ok) {
        EquationSet e;
        CHECK(e.add("T", text) != kUnresolved);
        e.link();
        EvalContext c;
        c.self = self;
        c.enemy = enemy;
        c.target = target;
        const EvalResult r = evaluate(e, e.find("T"), c, pw.world->resolver());
        ok = r.ok;
        return r.value;
    };
    const float rate_f = 700.0f / 12.0f / 30.0f, rate_c = 400.0f / 8.0f / 30.0f;
    // Expected upkeep of one planet's orbit (Self = Empire), by the spec formula from the sim state.
    auto upkeep = [&](PlanetIndex p, bool enemy, uint64_t cat) {
        double v = 0.0;
        for (const uint32_t f : sim.planets()[p].orbit) {
            const gal::FleetState& fl = sim.fleets()[f];
            if (!fl.alive || fl.moving || (enemy ? fl.owner != 1 : fl.owner != 0)) continue;
            for (const objects::ObjectHandle u : fl.contents) {
                const uint32_t t = pw.store->type(u);
                const float fm = pw.store->owner(u) == 1 ? 0.5f : 0.25f;
                if (t == tFrigate && (cat & ai_category_bit("Frigate")) != 0) v += static_cast<double>(fm * 0.1f * rate_f);
                if (t == tCorvette && (cat & ai_category_bit("Corvette")) != 0) v += static_cast<double>(fm * 0.05f * rate_c);
            }
        }
        return v;
    };
    bool ok = false;
    const double e7 = token("Variable_Target.EnemyForce.MaintenanceUnnormalized", 0, 1, 7, ok);
    CHECK(ok && e7 == static_cast<double>(0.5f * 0.1f * rate_f) && e7 == upkeep(7, true, kAllCategories));
    const double f0 = token("Variable_Target.FriendlyForce.MaintenanceUnnormalized", 0, 1, 0, ok);
    CHECK(ok && f0 == upkeep(0, false, kAllCategories) && f0 > 0.0);
    const double f0_frig = token("Variable_Target.FriendlyForce.MaintenanceUnnormalized {Parameter_Category = "
                                 "GameObjectCategoryType[Frigate]}", 0, 1, 0, ok);
    CHECK(ok && f0_frig == upkeep(0, false, ai_category_bit("Frigate")));
    const double f0_corv = token("Variable_Target.FriendlyForce.MaintenanceUnnormalized {Parameter_Category = "
                                 "GameObjectCategoryType[Corvette]}", 0, 1, 0, ok);
    CHECK(ok && f0_corv == upkeep(0, false, ai_category_bit("Corvette")) && f0_frig + f0_corv == f0);
    const double f0_none = token("Variable_Target.FriendlyForce.MaintenanceUnnormalized {Parameter_Category = "
                                 "GameObjectCategoryType[None]}", 0, 1, 0, ok);  // value 0 = every category
    CHECK(ok && f0_none == f0);
    const double f0_inf = token("Variable_Target.FriendlyForce.MaintenanceUnnormalized {Parameter_Category = "
                                "GameObjectCategoryType[Infantry]}", 0, 1, 0, ok);
    CHECK(ok && f0_inf == 0.0);
    const double e0 = token("Variable_Target.EnemyForce.MaintenanceUnnormalized", 0, 1, 0, ok);
    CHECK(ok && e0 == 0.0);
    // Maintenance: Unn / the side player's GrossIncomeUnnormalized. Friendly at P0: / the Empire's (Self's) gross. Enemy
    // at P7: / Variable_Enemy's gross; player 3 holds no planet (gross 0) -> fail; an unbound Variable_Enemy fails the
    // same way; num 0 -> 0 whatever the den.
    const double gross0 = token("Variable_Self.GrossIncomeUnnormalized", 0, 1, -1, ok);
    CHECK(ok && gross0 > 0.0);
    const double gross1 = token("Variable_Enemy.GrossIncomeUnnormalized", 0, 1, -1, ok);
    CHECK(ok);
    const double fm0 = token("Variable_Target.FriendlyForce.Maintenance", 0, 1, 0, ok);
    CHECK(ok && fm0 == f0 / gross0);
    // The failing bindings first: the leaf cache key holds no Variable_Enemy (AI_GALACTIC_TOKENS §9.9) and
    // failures are never cached, so a value cached for player 1 would answer them for 15 s.
    token("Variable_Target.EnemyForce.Maintenance", 0, 3, 7, ok);
    const bool ok_enemy_gross0 = ok;
    token("Variable_Target.EnemyForce.Maintenance", 0, -1, 7, ok);
    const bool ok_unbound = ok;
    const double em7 = token("Variable_Target.EnemyForce.Maintenance", 0, 1, 7, ok);
    CHECK(gross1 > 0.0 ? ok && em7 == e7 / gross1 : !ok);
    const double em0 = token("Variable_Target.EnemyForce.Maintenance", 0, -1, 0, ok);
    CHECK(ok && em0 == 0.0);
    CHECK(!ok_enemy_gross0 && !ok_unbound);
    // A non-Self root (the Rebel or player 3 as Variable_Enemy of the Empire): Σ planets of the Enemy-side leaf, the same
    // for every non-Self root; a neutral root 0.
    const double unn_enemy = token("Variable_Enemy.MaintenanceUnnormalized", 0, 1, -1, ok);
    CHECK(ok);
    double sum = 0.0;
    for (size_t p = 0; p < sim.planets().size(); ++p)
        if (sim.planets()[p].is_planet) sum += upkeep(static_cast<PlanetIndex>(p), true, kAllCategories);
    CHECK(unn_enemy == sum && unn_enemy == e7);
    const double unn_idle = token("Variable_Enemy.MaintenanceUnnormalized", 0, 3, -1, ok);
    CHECK(ok && unn_idle == e7);
    const double unn_neutral = token("Variable_Enemy.MaintenanceUnnormalized", 0, 2, -1, ok);
    CHECK(ok && unn_neutral == 0.0);
    const double net_enemy = token("Variable_Enemy.NetIncomeUnnormalized", 0, 1, -1, ok);
    CHECK(ok && net_enemy == gross1 - e7);
    const double net3 = token("Variable_Enemy.NetIncomeUnnormalized", 0, 3, -1, ok);
    CHECK(ok && net3 == 0.0 - e7 && net3 < 0.0);  // gross 0 - the upkeep of the Empire's enemies
    // Potential income by the spec formula (0x3f83b0): base x black market, political at full control (curve q = 1:
    // term 0) unless neutral-owned, trade over every link with Credit_Gain_Factor > 0 whatever the neighbour's owner.
    auto potential = [&](size_t i) {
        const gal::PlanetState& p = sim.planets()[i];
        float s = gal::econ::income_base(p.base_value, p.black_market);
        if (p.owner != sim.neutral_player())
            s += gal::econ::income_political(p.base_value, static_cast<float>(sim.rules().constants.max_political_control),
                                             sim.rules().constants.political_income_curve);  // GC+0xF0
        float gain = 0.0f;
        if (p.owner >= 0)
            for (const uint32_t rt : p.links) gain += std::max(0.0f, sim.map().routes.credit_gain_factor[rt]);
        s += gal::econ::income_trade(p.base_value, gain);
        return static_cast<double>(s);
    };
    double max_all = 0.0, max_owned = 0.0;
    for (size_t i = 0; i < sim.planets().size(); ++i) {
        if (!sim.planets()[i].is_planet) continue;
        max_all += potential(i);
        if (sim.planets()[i].owner == 0) max_owned += potential(i);
    }
    const double all = token("Variable_Self.MaxAllPlanetsIncomeUnnormalized", 0, 1, -1, ok);
    CHECK(ok && all == max_all);
    const double owned = token("Variable_Self.MaxOwnedPlanetsIncomeUnnormalized", 0, 1, -1, ok);
    CHECK(ok && owned == max_owned && owned > 0.0 && owned < all);
    const double gptm = token("Variable_Self.GrossIncomeNBPTM", 0, 1, -1, ok);
    CHECK(ok && gptm == gross0 / max_all);
    const double gtf = token("Variable_Self.GrossIncomeNBTF", 0, 1, -1, ok);
    CHECK(ok && gtf == gross0 / max_owned);
    const double net0 = token("Variable_Self.NetIncomeUnnormalized", 0, 1, -1, ok);
    CHECK(ok);
    const double nptm = token("Variable_Self.NetIncomeNBPTM", 0, 1, -1, ok);
    CHECK(ok && nptm == net0 / max_all);
    // Player 3 as the root: no planet, so gross 0 and MaxOwned 0; its net is negative (the non-Self upkeep).
    const double r_gtf = token("Variable_Enemy.GrossIncomeNBTF", 0, 3, -1, ok);
    CHECK(ok && r_gtf == 0.0);  // 0 / 0 -> 0
    token("Variable_Enemy.NetIncomeNBTF", 0, 3, -1, ok);
    const bool ok_net_den0 = ok;  // num != 0, den 0 -> fail
    CHECK(!ok_net_den0);
    const double r_nptm = token("Variable_Enemy.NetIncomeNBPTM", 0, 3, -1, ok);
    CHECK(ok && r_nptm == net3 / max_all && r_nptm < 0.0);  // no clamp to [0, 1]
    const double net1 = net3;
    // MaxAll is cached for the game (lifetime -1), MaxOwned for 7 s: 20 s later only MaxAll hits the cache.
    pw.run(30 * 20);
    const uint64_t h0 = pw.world->resolver().cache_hits();
    token("Variable_Self.MaxAllPlanetsIncomeUnnormalized", 0, 1, -1, ok);
    const uint64_t h1 = pw.world->resolver().cache_hits();
    token("Variable_Self.MaxOwnedPlanetsIncomeUnnormalized", 0, 1, -1, ok);
    const uint64_t h2 = pw.world->resolver().cache_hits();
    CHECK(h1 == h0 + 1 && h2 == h1);
    std::printf("force maintenance: enemy@P7 %.8f friendly@P0 %.8f (frigate %.8f corvette %.8f), Maintenance %.8g, "
                "non-Self Unn %.8f, max all %.1f owned %.1f, NBPTM %.6f NBTF %.6f, player 3 net %.6f NBPTM %.8f\n",
                e7, f0, f0_frig, f0_corv, fm0, unn_enemy, all, owned, gptm, gtf, net1, r_nptm);
}

// ================================================================ a2h t07: BudgetFractionToBuild 0x667120 (A2H_GALACTIC_AI_RE §2)
//
// A category reads its income rate I (+0x50) and pool P (+0x4C), not A / R; a name without a budget entry gives 0 / 0
// (-> (double)1e18f). An item of the type at the head of one of Self's queues: no AI task there -> the token is 0; a
// running task lowers R (cost not yet built, capped by the goal's allocation, minus what the goal holds) and T (time left,
// capped by the goal's horizon) and drops the pool term.
void test_budget_fraction_to_build() {
    auto token = [](ParityWorld& pw, const char* text, bool& ok) {
        EquationSet e;
        e.add("T", text);
        e.link();
        EvalContext c;
        c.self = 0;
        const EvalResult r = evaluate(e, e.find("T"), c, pw.world->resolver());
        ok = r.ok;
        return r.value;
    };
    const char* frig = "Variable_Self.BudgetFractionToBuild {Parameter_Type = \"Frigate\"}";
    const char* frig_off = "Variable_Self.BudgetFractionToBuild {Parameter_Type = \"Frigate\", Parameter_Category = \"Offensive\"}";
    const char* frig_bad = "Variable_Self.BudgetFractionToBuild {Parameter_Type = \"Frigate\", Parameter_Category = \"No_Such_Category\"}";
    bool ok = false;
    {
        ParityWorld pw(false, {"HeroDeny"});
        // Run until the budget has ticked (I > 0) and a goal holds a required rate, so A / R differ from P / I.
        const int32_t off = pw.defs.find_category("Offensive");
        int32_t f = 0;
        const AiContext* c = nullptr;
        while (f < 30 * 400) {
            pw.sim->update();
            pw.world->update_player(0, ++f, true, false);
            c = pw.world->context(0);
            if (c && c->budget.income_rate(off) > 0.0f && c->budget.pool(off) != c->budget.available(off)) break;
        }
        CHECK(c != nullptr);
        bool building = false;
        for (size_t p = 0; p < pw.sim->planets().size(); ++p)
            for (uint32_t q = 0; q < 2; ++q)
                for (const gal::BuildEntry& e : pw.sim->queue_of(static_cast<PlanetIndex>(p), q))
                    building = building || (e.type == tFrigate && e.player == 0);
        if (c && !building) {
            const double v = token(pw, frig_off, ok);
            CHECK(ok);
            const double expect = 700.0 / (static_cast<double>(12.0f * c->budget.income_rate(off)) + static_cast<double>(c->budget.pool(off)));
            const double old = 700.0 / (12.0 * static_cast<double>(c->budget.rate(off)) + static_cast<double>(c->budget.available(off)));
            std::printf("budget fraction: frame %d Offensive I %.4f P %.2f (R %.4f A %.2f): Frigate %.6f (expected %.6f, A / R %.6f)\n", f,
                        static_cast<double>(c->budget.income_rate(off)), static_cast<double>(c->budget.pool(off)),
                        static_cast<double>(c->budget.rate(off)), static_cast<double>(c->budget.available(off)), v, expect, old);
            CHECK(v == expect && v != old);
        }
        CHECK(!building);
        const double bad = token(pw, frig_bad, ok);
        CHECK(ok && bad == static_cast<double>(1.0e18f));  // 0 / 0 -> 999999984306749440, not a failure
        CHECK(bad == 999999984306749440.0);
        token(pw, "Variable_Self.BudgetFractionToBuild {Parameter_Type = \"No_Such_Type\"}", ok);
        CHECK(!ok);
        token(pw, "Variable_Self.BudgetFractionToBuild", ok);
        CHECK(!ok);
        EvalContext ce;
        ce.self = 0;
        const TokenResolver& res = pw.world->resolver();
        // Another root player: 0 (success).
        EquationSet e2;
        e2.add("T", "Variable_Enemy.BudgetFractionToBuild {Parameter_Type = \"Frigate\"}");
        e2.link();
        ce.enemy = 1;
        const EvalResult en = evaluate(e2, e2.find("T"), ce, res);
        CHECK(en.ok && en.value == 0.0);
    }
    {
        // A Frigate queued for the Empire with no AI build task on that planet queue: the whole token is 0.
        ParityWorld pw(false, {"HeroDeny"});
        pw.run(2);
        const double before = token(pw, frig, ok);
        CHECK(ok && before > 0.0);
        const auto rr = pw.sim->enqueue(0, 0, tFrigate);
        CHECK(rr == commands::RejectReason::None && !pw.sim->queue_of(0, 1).empty());
        // (The leaf cache lives 5 s and is keyed by the parameters: an ignored extra parameter reads it afresh.)
        const double after = token(pw, "Variable_Self.BudgetFractionToBuild {Parameter_Type = \"Frigate\", Parameter_Count = 1}", ok);
        std::printf("budget fraction: Frigate %.6f, queued without an AI task %.6f\n", before, after);
        CHECK(ok && after == 0.0);
    }
    {
        // BuildBarracks: the AI's own Barracks production. While it heads the ground queue with a live task, the token is
        // (min(cost x (1 - p), alloc) - min(alloc, a + c)) / (min(T, rem, max(h, 0)) x rate), no pool term.
        ParityWorld pw(false, {"BuildBarracks"});
        int32_t f = 0, seen = 0, checked = 0;
        while (f < 30 * 300 && checked < 3) {
            pw.sim->update();
            pw.world->update_player(0, ++f, true, false);
            const AiContext* c = pw.world->context(0);
            if (!c) continue;
            for (size_t p = 0; p < pw.sim->planets().size(); ++p) {
                const auto q0 = pw.sim->queue_of(static_cast<PlanetIndex>(p), 0);
                if (q0.empty() || q0.front().type != tBarracks || q0.front().player != 0) continue;
                ++seen;
                // The goal's budget entry: the only one held in the budget while the plan runs.
                const AiBudget::GoalEntry* ge = nullptr;
                int32_t entries = 0;
                for (int32_t k = 0; k < static_cast<int32_t>(c->budget.size()); ++k)
                    for (const AiBudget::GoalEntry& g : c->budget.category(k).goals) {
                        ge = &g;
                        ++entries;
                    }
                if (entries != 1 || f % 37 != 0) continue;
                const gal::BuildEntry& e = q0.front();
                const float cost = 500.0f;
                const float prog = std::clamp(1.0f - e.remaining / e.build_time, 0.0f, 1.0f);
                float R = std::min(cost, (1.0f - prog) * cost);
                R = std::min(R, ge->alloc);
                R = R - std::min(ge->alloc, ge->a + ge->c);
                float T = 10.0f;
                T = std::min(T, static_cast<float>(std::max<int64_t>(0, static_cast<int64_t>(e.start) + e.duration - pw.sim->frame())) / 30.0f);
                T = std::min(T, std::max(ge->h, 0.0f));
                const double D = static_cast<double>(T * c->budget.income_per_second());
                const double expect = R < 0.0001f ? 0.0 : D > 0.0 ? static_cast<double>(R) / D : static_cast<double>(1.0e18f);
                // An ignored extra parameter keyed by the frame: a fresh leaf (the cache lives 5 s).
                const std::string text =
                    "Variable_Self.BudgetFractionToBuild {Parameter_Type = \"Barracks\", Parameter_Count = " + std::to_string(f) + "}";
                const double v = token(pw, text.c_str(), ok);
                std::printf("budget fraction in progress: frame %d P%zu p %.3f alloc %.1f a %.1f c %.1f h %.2f -> R %.2f T %.2f: %.6g "
                            "(expected %.6g)\n",
                            f, p, static_cast<double>(prog), static_cast<double>(ge->alloc), static_cast<double>(ge->a),
                            static_cast<double>(ge->c), static_cast<double>(ge->h), static_cast<double>(R), static_cast<double>(T), v,
                            expect);
                CHECK(ok && v == expect);
                ++checked;
            }
        }
        std::printf("budget fraction in progress: %d frames with the Barracks at a queue head, %d checked\n", seen, checked);
        CHECK(checked > 0);
    }
}

// ================================================================ a2i t06: BudgetFractionToBuild's in-progress scan, R > 0
//
// A2H_GALACTIC_AI_RE §2 steps 4-6 with every input chosen by the test: the head entries' build time, timer start / duration
// and cached remaining time (written through the N1 save: GalacticSim has no setter), the AI build task of each planet queue
// and its goal's budget entry (the queue_task hook), the rate and pool (the budget hook). The expected values are the spec
// formula worked by hand in float (R, T, T x rate), D and the division in double.

// Rewrites the head entry of `planet`'s queue `q` through GalacticSim::write / read (the 28-byte BuildEntry record).
bool patch_queue_head(gal::GalacticSim& sim, PlanetIndex planet, uint32_t q, float build_time, int32_t start,
                             int32_t duration, float remaining) {
    const auto queue = sim.queue_of(planet, q);
    if (queue.empty()) return false;
    auto record = [](const gal::BuildEntry& b) {
        ByteWriter w;
        w.u32(b.type).f32(b.build_time).i32(b.start).i32(b.duration).f32(b.remaining).i32(b.player).f32(b.cost);
        return w.bytes();
    };
    const gal::BuildEntry old = queue.front();
    gal::BuildEntry now = old;
    now.build_time = build_time;
    now.start = start;
    now.duration = duration;
    now.remaining = remaining;
    const std::vector<uint8_t> from = record(old), to = record(now);
    ByteWriter w;
    sim.write(w);
    std::vector<uint8_t> bytes = w.bytes();
    size_t at = bytes.size(), hits = 0;
    for (size_t i = 0; i + from.size() <= bytes.size(); ++i)
        if (std::memcmp(bytes.data() + i, from.data(), from.size()) == 0) {
            at = i;
            ++hits;
        }
    if (hits != 1) return false;  // the record must be unique (the test enqueues on different frames)
    std::memcpy(bytes.data() + at, to.data(), to.size());
    ByteReader r(bytes);
    if (!sim.read(r)) return false;
    const gal::BuildEntry& e = sim.queue_of(planet, q).front();
    return e.build_time == build_time && e.start == start && e.duration == duration && e.remaining == remaining;
}

void test_budget_fraction_in_progress() {
    using QT = GalacticSimTokenResolver::QueueTask;
    gal::GalacticRules rules = syn_rules();
    objects::GameObjectTypes otypes;
    objects::IdCounter ids;
    objects::ObjectStore store(objects::ModeKind::Galactic, objects::StoreKind::Primary, otypes, &ids);
    GameRandom rng(4242u, 77u);
    gal::GalacticSim sim(rules, store, rng.synced());
    gal::GalacticSetup setup = syn_setup();
    setup.forces.push_back({0, 1, tSB1});  // P1: a second Empire starbase (Frigates build there too)
    CHECK(sim.start(setup));
    for (int i = 0; i < 40; ++i) sim.update();
    // Space queue (q = 1: Frigates need no ground base): a Frigate at P0, then one at P1 a frame later (a distinct record).
    CHECK(sim.enqueue(0, 0, tFrigate) == commands::RejectReason::None);
    sim.update();
    CHECK(sim.enqueue(0, 1, tFrigate) == commands::RejectReason::None);
    const int32_t F = sim.frame();
    // P0: build time 10 s, cached remaining 6 s -> p = 0.4 (the live timer would give 0.55); live rem = 135 / 30 = 4.5 s.
    CHECK(patch_queue_head(sim, 0, 1, 10.0f, F - 30, 165, 6.0f));
    // P1: build time 10 s, cached remaining 2 s -> p = 0.8; live rem = 60 / 30 = 2 s.
    CHECK(patch_queue_head(sim, 1, 1, 10.0f, F - 300, 360, 2.0f));
    CHECK(sim.frame() == F && sim.queue_of(0, 1).size() == 1 && sim.queue_of(1, 1).size() == 1);

    const std::vector<GalacticAiTypeInfo> tinfo(rules.types.size());
    // Rate / pool: all categories 2.5 / 1000, "Offensive" 0.75 / 300 (I and P).
    const float kRate = 2.5f, kPool = 1000.0f, kRateOff = 0.75f, kPoolOff = 300.0f;
    std::map<PlanetIndex, QT> tasks;  // planet -> its space-queue task (absent: None)
    int32_t task_calls = 0;
    GalacticSimTokenResolver::Hooks hooks;
    hooks.budget = [&](int32_t, std::string_view cat, float& rate, float& pool) {
        rate = cat.empty() ? kRate : cat == "Offensive" ? kRateOff : 0.0f;
        pool = cat.empty() ? kPool : cat == "Offensive" ? kPoolOff : 0.0f;
        return true;
    };
    hooks.queue_task = [&](int32_t, int32_t planet, uint32_t queue) {
        ++task_calls;
        CHECK(queue == 1u);
        const auto it = tasks.find(static_cast<PlanetIndex>(planet));
        return it == tasks.end() ? QT{} : it->second;
    };
    GalacticSimTokenResolver res(sim, tinfo, hooks);
    res.refresh(sim.frame());
    auto token = [&](const char* text, bool& ok) {
        res.clear_cache();  // every case reads the leaf afresh
        task_calls = 0;
        EquationSet e;
        e.add("T", text);
        e.link();
        EvalContext c;
        c.self = 0;
        const EvalResult r = evaluate(e, e.find("T"), c, res);
        ok = r.ok;
        return r.value;
    };
    auto live = [](float alloc, float a, float c, float h) {
        QT t;
        t.kind = QT::Kind::Live;
        t.budget = true;
        t.alloc = alloc;
        t.a = a;
        t.c = c;
        t.h = h;
        return t;
    };
    const char* frig = "Variable_Self.BudgetFractionToBuild {Parameter_Type = \"Frigate\"}";
    const char* frig_off = "Variable_Self.BudgetFractionToBuild {Parameter_Type = \"Frigate\", Parameter_Category = \"Offensive\"}";
    const float cost = 700.0f;
    const float T0 = gal::econ::build_time_t0(12, rules.constants.production_speed_factor);
    CHECK(T0 == 12.0f);
    // Spec step 4 for one matching head entry, in float.
    struct Head {
        float build_time, remaining;
        int32_t start, duration;
    };
    const Head h0{10.0f, 6.0f, F - 30, 165}, h1{10.0f, 2.0f, F - 300, 360};
    auto step = [&](float& R, float& T, const Head& hd, const QT& t) {
        const float p = std::clamp(1.0f - hd.remaining / hd.build_time, 0.0f, 1.0f);
        const float rem = static_cast<float>(std::max(0, hd.start + hd.duration - F)) / 30.0f;
        R = std::min(R, (1.0f - p) * cost);
        R = std::min(R, t.alloc);
        R = R - std::min(t.alloc, t.a + t.c);
        T = std::min(T, rem);
        T = std::min(T, std::max(t.h, 0.0f));
    };
    auto result = [](float R, float T, float rate, bool inprog, float pool) {
        double D = static_cast<double>(T * rate);
        if (!inprog) D += static_cast<double>(pool);
        return R < 0.0001f ? 0.0 : D > 0.0 ? static_cast<double>(R) / D : static_cast<double>(1.0e18f);
    };
    struct Case {
        const char* name;
        QT p0, p1;     // the AI build tasks of P0's and P1's space queues
        bool p1_live;  // P1 takes part (else its task is Ended: the entry is ignored)
        double nice;   // the expected value with exact decimals (sanity bound on the float result)
    };
    const QT ended = [] {
        QT t;
        t.kind = QT::Kind::Ended;
        return t;
    }();
    bool ok = false;
    // (a) (1 - p) x cost is the R min (420 < 700, < alloc 500), the horizon h = 3 the T min (< rem 4.5, < T0 12):
    //     R = 420 - min(500, 30 + 20) = 370, T = 3, D = 3 x 2.5 = 7.5 (no pool) -> 49.333.
    // (b) alloc 250 the R min, rem 4.5 the T min (h 8): R = 250 - min(250, 100 + 60) = 90, D = 4.5 x 2.5 -> 8.0.
    // (c) alloc 100 the R min and a + c = 130 > alloc: R = 100 - 100 = 0 < 0.0001 -> 0 (not R / D).
    // (d) h = -2 -> max(h, 0) = 0: T = 0, D = 0 (the pool term dropped) and R = 420 -> (double)1e18f.
    // (e) both planets, target-list order P0 then P1: R 700 -> 420 -> 370 (P0: alloc 500, a + c 50), then
    //     min(370, (1 - 0.8) x 700 = 140) = 140, min(140, alloc 300), - min(300, 100) = 40; T = min(12, 4.5, 8) = 4.5, then
    //     min(4.5, 2, h 1.5) = 1.5; D = 1.5 x 2.5 = 3.75 -> 10.667. (P1 then P0 would give 140 - 100 = 40 -> min(40, 420),
    //     min(40, 500) - 50 = -10 -> 0.)
    const Case cases[] = {
        {"(1-p) x cost min, h min", live(500.0f, 30.0f, 20.0f, 3.0f), ended, false, 370.0 / 7.5},
        {"alloc min, rem min", live(250.0f, 100.0f, 60.0f, 8.0f), ended, false, 90.0 / 11.25},
        {"R < 0.0001", live(100.0f, 80.0f, 50.0f, 8.0f), ended, false, 0.0},
        {"D = 0 -> 1e18f", live(500.0f, 0.0f, 0.0f, -2.0f), ended, false, 999999984306749440.0},
        {"two planets in order", live(500.0f, 30.0f, 20.0f, 8.0f), live(300.0f, 100.0f, 0.0f, 1.5f), true, 40.0 / 3.75},
    };
    for (const Case& k : cases) {
        tasks = {{0, k.p0}, {1, k.p1}};
        float R = cost, T = T0;
        step(R, T, h0, k.p0);
        if (k.p1_live) step(R, T, h1, k.p1);
        const double expect = result(R, T, kRate, true, kPool);
        const double v = token(frig, ok);
        std::printf("budget fraction in progress (%s): R %.5f T %.3f -> %.9g (expected %.9g, exact decimals %.9g), %d task reads\n",
                    k.name, static_cast<double>(R), static_cast<double>(T), v, expect, k.nice, task_calls);
        CHECK(ok && v == expect);
        CHECK(std::fabs(v - k.nice) <= 1e-4 * std::max(1.0, k.nice));
        CHECK(task_calls == 2);  // both heads match; P1's Ended task is skipped, not a 0 return
        if (k.p1_live) {  // the reverse order (P1 first) gives another value: the scan really runs in list order
            float R2 = cost, T2 = T0;
            step(R2, T2, h1, k.p1);
            step(R2, T2, h0, k.p0);
            const double reverse = result(R2, T2, kRate, true, kPool);
            std::printf("budget fraction in progress: reverse order would give %.9g\n", reverse);
            CHECK(reverse == 0.0 && v != reverse);
        }
    }
    {
        // A category: rate = I and pool = P of "Offensive"; with a live task the pool is dropped: 90 / (4.5 x 0.75).
        tasks = {{0, live(250.0f, 100.0f, 60.0f, 8.0f)}, {1, ended}};
        float R = cost, T = T0;
        step(R, T, h0, tasks[0]);
        const double v = token(frig_off, ok);
        CHECK(ok && v == result(R, T, kRateOff, true, kPoolOff) && std::fabs(v - 90.0 / 3.375) < 1e-4);
        // Both tasks Ended: no entry counts, so R = cost, T = T0 and the pool term is back: 700 / (12 x 0.75 + 300).
        tasks = {{0, ended}, {1, ended}};
        const double idle = token(frig_off, ok);
        std::printf("budget fraction in progress: Offensive live %.9g, both Ended %.9g\n", v, idle);
        CHECK(ok && idle == static_cast<double>(cost) / (static_cast<double>(T0 * kRateOff) + static_cast<double>(kPoolOff)));
        CHECK(task_calls == 2);
    }
    {
        // An early 0.0 return stops the scan: P0 live, P1 without a task (None) -> 0 although P0 gave R > 0; the same with a
        // reclaimed P1 task. P0 None: 0 at the first planet (P1 is never read).
        tasks = {{0, live(500.0f, 30.0f, 20.0f, 8.0f)}};
        double v = token(frig, ok);
        CHECK(ok && v == 0.0 && task_calls == 2);
        QT rec;
        rec.kind = QT::Kind::EndedReclaimed;
        tasks = {{0, live(500.0f, 30.0f, 20.0f, 8.0f)}, {1, rec}};
        v = token(frig, ok);
        CHECK(ok && v == 0.0 && task_calls == 2);
        tasks = {{1, live(500.0f, 30.0f, 20.0f, 8.0f)}};
        v = token(frig, ok);
        CHECK(ok && v == 0.0 && task_calls == 1);
        // A goal without a budget entry: alloc = h = 0 -> R = min(420, 0) - 0 = 0 -> 0.
        tasks = {{0, QT{QT::Kind::Live, false, 0.0f, 0.0f, 0.0f, 0.0f}}, {1, ended}};
        v = token(frig, ok);
        CHECK(ok && v == 0.0);
    }
    {
        // Only the head of queue q counts. A second Frigate behind P0's head: P0 is still read once (the entry behind it is
        // not a match of its own).
        CHECK(sim.enqueue(0, 0, tFrigate) == commands::RejectReason::None && sim.queue_of(0, 1).size() == 2);
        tasks = {{0, live(250.0f, 100.0f, 60.0f, 8.0f)}, {1, ended}};
        float R = cost, T = T0;
        step(R, T, h0, tasks[0]);
        const double v = token(frig, ok);
        CHECK(ok && v == result(R, T, kRate, true, kPool) && task_calls == 2);
        // A Corvette head (P1 replaced): its Frigate behind is not read, so P1's None task cannot zero the token.
        CHECK(sim.cancel(0, 1, 1, 0, false) == commands::RejectReason::None && sim.queue_of(1, 1).empty());
        CHECK(sim.enqueue(0, 1, tCorvette) == commands::RejectReason::None);
        CHECK(sim.enqueue(0, 1, tFrigate) == commands::RejectReason::None && sim.queue_of(1, 1).size() == 2);
        tasks = {{0, live(250.0f, 100.0f, 60.0f, 8.0f)}};  // P1: None
        const double w = token(frig, ok);
        std::printf("budget fraction in progress: second Frigate behind P0's head %.9g, Frigate behind a Corvette at P1 %.9g\n", v, w);
        CHECK(ok && w == v && task_calls == 1);
    }
}

// ================================================================ a2g F2: the budget reset flag +0x74 on a template switch
//
// AI_GALACTIC_2 §3.1 tick second pass: with the reset flag, P = Σ x w first, then P += (credits - Σ) x w; the tick clears it.
// Retail sets it when the template set changes (legacy docs/re/A2G_T01_RESET_FLAG_PROBE.md); the port never set it before.
void test_budget_reset_on_template_switch() {
    // AiBudget alone: Init {1, 1} with 1000 credits (A = P = 500 each), reweight {3, 1} (w 0.75 / 0.25, A = P = 500), one
    // tick with 1100 credits (Σ = 1000). Without the flag P = 500 + 100 w; with it P = 1000 w + 100 w.
    auto run = [](bool reset, AiBudget& b) {
        b.reset(2);
        CHECK(b.add_member(0) && b.add_member(1));  // q6 (AI_GALACTIC_TOKENS §9.5): only template-listed members weigh
        const std::vector<float> even = {1.0f, 1.0f}, skew = {3.0f, 1.0f};
        b.init(even, 1000.0f);
        b.reweight(skew);
        if (reset) b.mark_reset();
        CHECK(b.reset_pending() == reset);
    };
    AiBudget plain, flagged;
    run(false, plain);
    run(true, flagged);
    {
        ByteWriter w;  // the flag is saved and hashed
        flagged.write(w);
        AiBudget back;
        back.reset(2);
        ByteReader r(w.bytes());
        CHECK(back.read(r) && back.reset_pending());
        StateHasher ha, hb, hp;
        flagged.hash(ha);
        back.hash(hb);
        plain.hash(hp);
        CHECK(ha.digest() == hb.digest() && ha.digest() != hp.digest());
    }
    plain.tick(100.0f, 45.0f, 1100.0f);
    flagged.tick(100.0f, 45.0f, 1100.0f);
    std::printf("budget reset flag: after the tick P = %.1f / %.1f without, %.1f / %.1f with the flag\n", static_cast<double>(plain.pool(0)),
                static_cast<double>(plain.pool(1)), static_cast<double>(flagged.pool(0)), static_cast<double>(flagged.pool(1)));
    CHECK(plain.pool(0) == 575.0f && plain.pool(1) == 525.0f);
    CHECK(flagged.pool(0) == 825.0f && flagged.pool(1) == 275.0f);
    CHECK(!flagged.reset_pending() && !plain.reset_pending());  // the tick clears it
    flagged.tick(0.0f, 45.0f, 1100.0f);  // the next tick starts from P = A again and has no reset: the unflagged result
    CHECK(flagged.pool(0) == 575.0f && flagged.pool(1) == 525.0f);
    AiBudget again;  // init clears a pending flag
    again.reset(2);
    again.mark_reset();
    const std::vector<float> even = {1.0f, 1.0f};
    again.init(even, 10.0f);
    CHECK(!again.reset_pending());

    // In a world: Syn_Rich (priority 3, trigger Is_Rich) turns on once the AI credits drop below 5500 (6000 at the start; the
    // Barracks plan spends) -> a template switch -> the flag is set until the next fiscal tick. The control world (Is_Rich
    // never true) keeps the initial selection only (before Init) and never shows the flag.
    for (const bool rich : {true, false}) {
        ParityWorld pw(false, {"BuildBarracks"}, {}, {}, [rich](EquationSet& e) {
            e.add("Is_Rich", rich ? "Variable_Self.CreditsUnnormalized < 5500" : "Variable_Self.CreditsUnnormalized > 1000000");
        });
        int32_t set_at = -1, cleared_at = -1, switches = 0;
        size_t seen = 0;
        for (int32_t f = 1; f <= 30 * 150 && cleared_at < 0; ++f) {
            pw.sim->update();
            pw.world->update_player(0, f, true, false);
            const std::vector<AiDecision>& log = pw.world->decision_log();
            for (; seen < log.size(); ++seen)
                if (log[seen].text.rfind("templates", 0) == 0) ++switches;
            const AiContext* c = pw.world->context(0);
            if (!c) continue;
            if (c->budget.reset_pending() && set_at < 0) set_at = f;
            if (set_at >= 0 && !c->budget.reset_pending()) cleared_at = f;
        }
        std::printf("budget reset flag: %s world, %d template decisions, flag set at frame %d, cleared at %d\n",
                    rich ? "switching" : "control", switches, set_at, cleared_at);
        if (rich) {
            CHECK(switches >= 2 && set_at > 0 && cleared_at > set_at && cleared_at - set_at <= 1350 + 1);
        } else {
            CHECK(switches == 1 && set_at < 0);
        }
    }
}

// ================================================================ FIXPASS_GALACTIC §1: free-store moves on Friendly_Only
//
// The corrected AI request flags (§1.4), the hop-weight sum / high-16-bit test (§1.3 step 4), the orbit owner
// (step 6), Get_Next_Hop on an AiPathFinder matrix (steps 1-7) and the FindTarget pick (§1.5: at most one draw).
void test_free_store_path_rules() {
    for (int m = 0; m <= 5; ++m) {
        const gal::PathRequest r = ai_path_request(3, 4, m);
        CHECK(r.source == 3 && r.destination == 4 && r.fog_rule);
        CHECK(r.allow_unknown_or_neutral == (m == 5) && r.allow_enemy_owned == (m == 5));
        CHECK(r.skip_danger_check == (m == 1 || m == 5));
        CHECK(r.allow_impassable == (m > 2) && r.always_accept_destination == (m > 1));
    }
    // 0x691250 / 0x6913a0.
    CHECK(free_store_path_sum({}, 0) == -1 && !free_store_path_passes(-1));
    const std::vector<uint32_t> w3{500u, 0xFFFFu - 500u, 0u};
    CHECK(free_store_path_sum(w3, 3) == 0xFFFF && free_store_path_passes(0xFFFF));
    const std::vector<uint32_t> carry{500u, 0xFFFFu - 499u, 0u};  // distance terms carrying past 0xFFFF fail
    CHECK(free_store_path_sum(carry, 3) == 0x10000 && !free_store_path_passes(0x10000));
    const std::vector<uint32_t> cost{gal::pack_edge_weight(1u, 7u), 0u};  // node cost 1 on the destination
    CHECK(!free_store_path_passes(free_store_path_sum(cost, 2)));
    const std::vector<uint32_t> wrap{0xFFFFFFFFu, 2u, 0u};  // wrapping int32 sum: -1 + 2 = 1
    CHECK(free_store_path_sum(wrap, 3) == 1 && free_store_path_passes(1));
    CHECK(free_store_path_sum(std::vector<uint32_t>{0u, 0u}, 2) == 0 && free_store_path_passes(0));  // src == dst
    std::vector<uint32_t> long_path(1500, 1u);
    CHECK(free_store_path_sum(long_path, 1500) == 1000);  // at most 1000 hops summed
    // the sync ETA's path length 0x691370 = (low 16 bits of the sum) / 10, node costs ignored.
    {
        const std::vector<uint32_t> len{gal::pack_edge_weight(0u, 2200u), gal::pack_edge_weight(3u, 730u), 0u};
        CHECK(ai_path_length(len, 3) == 293.0);
        CHECK(ai_path_length(std::vector<uint32_t>{0u, 0u}, 2) == 0.0);
        CHECK(ai_path_length({}, 0) == static_cast<double>(0xFFFFu) / 10.0);  // empty path: the sum's start -1
    }
    // Reachable_Target's slot 7 (0x663810, A2L_T03_RE_ANSWERS Q1.2) per level.
    {
        const std::vector<uint32_t> free2{gal::pack_edge_weight(0u, 7u), 0u};  // A -> B, no node cost, hop 7
        const std::vector<uint32_t> cost2{gal::pack_edge_weight(1u, 7u), 0u};  // node cost 1 on the destination
        const std::vector<uint32_t> cost3{gal::pack_edge_weight(0u, 5u), gal::pack_edge_weight(1u, 7u), 0u};
        for (const int lv : {0, 2, 3, 6}) {
            CHECK(ai_reach_path_cost(free2, 2, lv) == 0.7);
            CHECK(ai_reach_path_cost(cost2, 2, lv) == kReachNone && ai_reach_path_cost(cost3, 3, lv) == kReachNone);
            CHECK(ai_reach_path_cost({}, 0, lv) == kReachNone);  // no path
        }
        // Level 4 does not count the final hop: the destination's node cost is ignored.
        CHECK(ai_reach_path_cost(cost2, 2, 4) == 0.0 && ai_reach_path_cost(cost3, 3, 4) == 0.5);
        const std::vector<uint32_t> cost3b{gal::pack_edge_weight(1u, 5u), gal::pack_edge_weight(0u, 7u), 0u};
        CHECK(ai_reach_path_cost(cost3b, 3, 4) == kReachNone && ai_reach_path_cost({}, 0, 4) == kReachNone);
        // Levels 1, 5, 10 accept every path, an empty one included.
        for (const int lv : {1, 5, 10}) {
            CHECK(ai_reach_path_cost(cost2, 2, lv) == 0.7 && ai_reach_path_cost(cost3, 3, lv) == 1.2);
            CHECK(ai_reach_path_cost({}, 0, lv) < kReachNone);
        }
        // a2m t05 (A2M_T04_RE_ANSWERS Q3): levels 7 / 8 / 9 accept float((S >> 16) x 100) <= 1000 / 3000 / 5000
        // (GameConstants Low_ / Medium_ / High_Threat_Reachability_Tolerance); an empty path (S = -1) is rejected.
        const auto node = [](uint32_t c) { return std::vector<uint32_t>{gal::pack_edge_weight(c, 7u), 0u}; };
        for (const int lv : {7, 8, 9}) {
            CHECK(ai_reach_path_cost(cost2, 2, lv) == 0.7 && ai_reach_path_cost(cost3, 3, lv) == 1.2);
            CHECK(ai_reach_path_cost({}, 0, lv) == kReachNone);
        }
        CHECK(ai_reach_path_cost(node(10), 2, 7) == 0.7 && ai_reach_path_cost(node(11), 2, 7) == kReachNone);
        CHECK(ai_reach_path_cost(node(30), 2, 8) == 0.7 && ai_reach_path_cost(node(31), 2, 8) == kReachNone);
        CHECK(ai_reach_path_cost(node(50), 2, 9) == 0.7 && ai_reach_path_cost(node(51), 2, 9) == kReachNone);
        const std::array<float, 3> tr{500.0f, 3000.0f, 5000.0f};  // Thrawn's-Revenge-style override of the low level
        CHECK(ai_reach_path_cost(node(5), 2, 7, tr) == 0.7 && ai_reach_path_cost(node(6), 2, 7, tr) == kReachNone);
        // Any other level has threshold 0.0: only a path without node costs passes.
        for (const int lv : {-1, 11, 40}) {
            CHECK(ai_reach_path_cost(free2, 2, lv) == 0.7);
            CHECK(ai_reach_path_cost(cost2, 2, lv) == kReachNone && ai_reach_path_cost({}, 0, lv) == kReachNone);
        }
    }
    // 0x3f9270: the first visible fleet controls an orbit without a base.
    // If every fleet is hidden, arrival order breaks the tie.
    {
        ParityWorld pw(false, {"MagicSpace"});
        auto& sim = *pw.sim;
        CHECK(sim.orbit_controller(2) == gal::kNoPlayer);
        const auto first = sim.spawn_unit(1, 2, tFrigate);
        const auto second = sim.spawn_unit(0, 2, tFrigate);
        CHECK(pw.store->alive(first) && pw.store->alive(second));
        CHECK(sim.orbit_controller(2) == 1);
        sim.set_galactic_stealth(first, true);
        CHECK(sim.orbit_controller(2) == 0);
        sim.set_galactic_stealth(second, true);
        CHECK(sim.orbit_controller(2) == 1);
    }

    // Get_Next_Hop on the diamond A(0)-B(1)-C(2), A-D(3)-C (free hops of 50 / 58.3 units).
    GalaxyMap map;
    map.campaign_name = "fs_paths";
    map.max_fleet_move_distance = 60.0f;
    const float xy[4][2] = {{0.0f, 0.0f}, {50.0f, 0.0f}, {100.0f, 0.0f}, {50.0f, 30.0f}};
    for (uint32_t i = 0; i < 4; ++i) {
        const auto pl = map.planets.add(std::string(1, static_cast<char>('A' + i)));
        map.planets.flags[pl] = kPlanetHasPlanetBehavior;
        map.planets.position[pl] = {xy[i][0], xy[i][1], 0.0f};
    }
    const gal::PlanetGraph g = gal::PlanetGraph::build(map);
    const PlanetIndex A = 0, B = 1, C = 2, D = 3;
    auto finder = [&g](const std::vector<double>& nv) {
        AiPathFinder f;
        f.create(g, ai_path_input(nv, nullptr, true, false), 0, 0, 1);
        return f;
    };
    std::vector<int32_t> owner_of(4, -1);
    const std::function<int32_t(PlanetIndex)> oo = [&owner_of](PlanetIndex p) { return owner_of[p]; };
    {
        const AiPathFinder f = finder(std::vector<double>(4, 0.0));
        FreeStoreHopResult r = free_store_next_hop(f, 0, A, C, false, oo);
        CHECK(r.kind == FreeStoreHop::Issue && r.hop == B && (static_cast<uint32_t>(r.sum) >> 16) == 0u);
        CHECK(free_store_next_hop(f, 0, A, C, true, oo).kind == FreeStoreHop::Wait);
        CHECK(free_store_next_hop(f, 0, kInvalidPlanet, C, false, oo).kind == FreeStoreHop::NotOnPlanet);
        CHECK(free_store_next_hop(f, 0, C, C, false, oo).kind == FreeStoreHop::Arrived);
        CHECK(free_store_next_hop(f, 0, A, 9, false, oo).kind == FreeStoreHop::NoPath);  // not a node: empty path
        owner_of[B] = 1;  // another player's fleet in B's orbit (an ally counts as other)
        CHECK(free_store_next_hop(f, 0, A, C, false, oo).kind == FreeStoreHop::OrbitBlocked);
        owner_of[B] = 0;
        CHECK(free_store_next_hop(f, 0, A, C, false, oo).kind == FreeStoreHop::Issue);
        owner_of[B] = -1;
        CHECK(free_store_next_hop(AiPathFinder{}, 0, A, C, false, oo).kind == FreeStoreHop::NoPath);  // no matrix
    }
    {   // Node cost on B: the matrix routes A -> D -> C, which is free -> pass, first hop D.
        std::vector<double> nv(4, 0.0);
        nv[B] = 1234.9;
        const FreeStoreHopResult r = free_store_next_hop(finder(nv), 0, A, C, false, oo);
        CHECK(r.kind == FreeStoreHop::Issue && r.hop == D);
    }
    {   // Node costs on B and D: every path crosses a costly planet -> no path, no fallback.
        std::vector<double> nv(4, 0.0);
        nv[B] = nv[D] = 150.0;
        const FreeStoreHopResult r = free_store_next_hop(finder(nv), 0, A, C, false, oo);
        CHECK(r.kind == FreeStoreHop::NoPath && r.sum > 0xFFFF);
    }
    {   // The destination counts, the start does not.
        std::vector<double> nv(4, 0.0);
        nv[C] = 100.0;
        CHECK(free_store_next_hop(finder(nv), 0, A, C, false, oo).kind == FreeStoreHop::NoPath);
        CHECK(free_store_next_hop(finder(nv), 0, C, A, false, oo).kind == FreeStoreHop::Issue);
        nv[C] = 99.9;  // node cost trunc(99.9) / 100 = 0
        CHECK(free_store_next_hop(finder(nv), 0, A, C, false, oo).kind == FreeStoreHop::Issue);
    }

    // FindTarget pick: draws counted.
    uint32_t draws = 0;
    float next = 0.0f;
    const std::function<float(float)> draw = [&](float total) {
        ++draws;
        CHECK(total > 0.0f);
        return next;
    };
    CHECK(find_target_pick({}, 0.5, draw) == -1 && draws == 0);
    CHECK(find_target_pick(std::vector<double>{0.0, -1.0}, 0.5, draw) == -1 && draws == 0);
    CHECK(find_target_pick(std::vector<double>{0.0, 4.0, -1.0}, 0.1, draw) == 1 && draws == 0);  // one positive: no draw
    CHECK(find_target_pick(std::vector<double>{2.0, 3.0}, 1.0, draw) == 1 && draws == 0);      // p = 1: the best
    // [2, 3], p = 0.5 (w = 1): list (0: 2), best 1 joins with 2 / 1 -> cumulative [2, 4], one draw in [0, 4].
    next = 2.0f;
    CHECK(find_target_pick(std::vector<double>{2.0, 3.0}, 0.5, draw) == 0 && draws == 1);
    next = 2.5f;
    CHECK(find_target_pick(std::vector<double>{2.0, 3.0}, 0.5, draw) == 1 && draws == 2);
    // Equal scores: the earlier stays best, the later joins the list first.
    next = 1.0f;
    CHECK(find_target_pick(std::vector<double>{3.0, 3.0}, 0.5, draw) == 1 && draws == 3);
    next = 3.5f;
    CHECK(find_target_pick(std::vector<double>{3.0, 3.0}, 0.5, draw) == 0 && draws == 4);
}

// A synthetic galactic world (ParityWorld: the Empire AI holds P0 / P1; P2..P5 unowned; the Rebels P6 / P7 with a
// starbase at P7) plus a neutral frigate at P3: Move_Object on the AI matrix, re-queried per hop; the orbit check;
// no fallback; the Friendly_Only Reachable_Target filter and its draw.
void test_free_store_world() {
    {
        auto sample = [](bool attach) {
            lua::GlobalValueStore values;
            ParityWorld counts(false, {"MagicSpace"});
            counts.world.reset();
            counts.files.add("Data\\Scripts\\FreeStore\\SynFreeStore.lua", std::string(kSynFreeStore) + R"(
function FreeStoreService()
  GlobalValue.Set("all", FreeStore.Get_Object_Count())
  GlobalValue.Set("space", FreeStore.Get_Object_Count(true))
  GlobalValue.Set("ground", FreeStore.Get_Object_Count(false))
end
)");
            counts.make_world();
            counts.world->set_global_values(&values);
            if (attach) counts.sim->attach_particle(counts.sim->planets()[0].object, 400);
            counts.run(300);
            const auto all = values.get("all"), space = values.get("space"), ground = values.get("ground");
            CHECK(space.kind == lua::AiGlobalValue::Number && all.number == space.number + ground.number);
            return std::tuple{all.number, space.number, ground.number};
        };
        const auto [all, space, ground] = sample(false);
        const auto [with_all, with_space, with_ground] = sample(true);
        CHECK(with_all == all + 1 && with_space == space + 1 && with_ground == ground);
    }
    lua::ObjectBridge bridge;
    ParityWorld pw(false, {"MagicSpace"}, [](gal::GalacticSetup& s) { s.forces.push_back({2, 3, tFrigate}); });
    pw.run(2);  // first service: the AI path finder exists
    gal::GalacticSim& sim = *pw.sim;
    GalacticAiWorld& world = *pw.world;
    const objects::ObjectStore& st = *pw.store;
    auto unit_of = [&](uint32_t type) {
        for (const gal::FleetState& f : sim.fleets())
            if (f.alive && f.owner == 0)
                for (const objects::ObjectHandle u : f.contents)
                    if (st.alive(u) && st.type(u) == type) return u;
        return objects::ObjectHandle{};
    };
    auto fleet_of = [&](objects::ObjectHandle u) -> const gal::FleetState* {
        for (const gal::FleetState& f : sim.fleets())
            if (f.alive && std::find(f.contents.begin(), f.contents.end(), u) != f.contents.end()) return &f;
        return nullptr;
    };
    int32_t frame = 2;
    auto run_until_idle = [&](int32_t max_frames) {
        int32_t f = 0;
        for (; f < max_frames && world.pending_free_store_moves() > 0; ++f) {
            sim.update();
            world.update_player(0, ++frame, true, false);
        }
        return f;
    };
    auto logged = [&](const std::string& text) {
        for (const AiDecision& d : world.decision_log())
            if (d.text.find(text) != std::string::npos) return true;
        return false;
    };
    const objects::ObjectHandle frigate = unit_of(tFrigate), hero = unit_of(pw.hero);
    CHECK(frigate && hero && world.path_finder(0) && world.path_finder(0)->created());
    {
        const gal::FleetState* f = fleet_of(frigate);
        CHECK(f && f->planet == 0);
    }
    // Remake spawns orbital helpers with Prevent_AI_Usage(true) before their object scripts start.
    // An AI free-store move in that interval would leave the script without a planet.
    world.attach_story(nullptr, nullptr, &bridge);
    lua::LuaVm story({pw.store.get(), &pw.types, pw.rng.get()});
    lua::attach_object_bridge(story, &bridge);
    story.set_object_global("unit", frigate);
    CHECK(story.run("unit.Prevent_AI_Usage(true)", "protect"));
    CHECK(!world.free_store_supply(0, tFrigate));
    CHECK(!world.free_store_move(0, frigate, 1));
    CHECK(world.free_store_supply(0, pw.hero) == hero);
    CHECK(story.run("unit.Prevent_AI_Usage(false)", "release"));
    CHECK(world.free_store_supply(0, tFrigate) == frigate);
    world.attach_story(nullptr, nullptr);
    // Refusals and "already there".
    CHECK(!world.free_store_move(0, frigate, 99));
    CHECK(world.free_store_move(0, frigate, 0) && world.pending_free_store_moves() == 0);
    // #1617: the ground is ours but a hostile starbase still controls the
    // orbit. The cached friendly route must not send a lone ship into battle.
    const auto base = sim.spawn_unit(1, 1, tSB1);
    CHECK(st.alive(base) && sim.planets()[1].owner == 0 && sim.orbit_controller(1) == 1);
    CHECK(world.free_store_move(0, frigate, 1));
    CHECK(world.pending_free_store_moves() == 0);
    const auto* blocked = fleet_of(frigate);
    CHECK(blocked && blocked->planet == 0 && !blocked->moving);
    CHECK(sim.replace_starbase(1, gal::kNoIndex));
    // P0 -> P1 (own planet, node cost 0): the frigate splits off and moves.
    CHECK(world.free_store_move(0, frigate, 1) && world.pending_free_store_moves() == 1);
    CHECK(!world.free_store_move(0, frigate, 2));  // in transit (a pending move)
    const int32_t t1 = run_until_idle(30 * 120);
    const gal::FleetState* ff = fleet_of(frigate);
    std::printf("free store world: frigate P0 -> P1 in %d frames, at P%u, fleet of %zu\n", t1,
                ff ? ff->planet : 99u, ff ? ff->contents.size() : 0u);
    CHECK(ff && ff->planet == 1 && !ff->moving && ff->contents.size() == 1);
    // P0 -> P7: the Rebel starbase at P7 gives it a node cost -> no path; logged; no fallback; the hero stays at P0.
    CHECK(world.free_store_move(0, hero, 7) && world.pending_free_store_moves() == 0);
    CHECK(logged("Unable to find a path from P0 to P7"));
    const gal::FleetState* hf = fleet_of(hero);
    CHECK(hf && hf->planet == 0 && !hf->moving);
    // P0 -> P3: the neutral frigate (relation 2 in the AI snapshot, A2F_RE_READS §3.3: any relation != 0 is hostile for the
    // last-seen-units test) gives P3 a node cost -> no path; logged; the hero stays at P0.
    const uint64_t moves_before = world.orders_issued();
    CHECK(world.free_store_move(0, hero, 3));
    const int32_t t3 = run_until_idle(30 * 300);
    hf = fleet_of(hero);
    std::printf("free store world: hero P0 -> P3 ended after %d frames at P%u (%zu orders)\n", t3, hf ? hf->planet : 99u,
                static_cast<size_t>(world.orders_issued() - moves_before));
    CHECK(world.pending_free_store_moves() == 0 && hf && hf->planet == 0 && !hf->moving);
    CHECK(logged("Unable to find a path from P0 to P3"));
    CHECK(world.path(0, 0, 3).size() == 4);  // P0 P1 P2 P3

    // Reachable_Target's Friendly_Only filter (§1.4): only planets held by the player or an ally.
    const std::vector<PlanetIndex> r0 = world.reach_planets(0, 0);
    const std::vector<PlanetIndex> r2 = world.reach_planets(0, 2);
    const std::vector<PlanetIndex> r5 = world.reach_planets(0, 5);
    std::printf("free store world: reach level 0 %zu planets, level 2 %zu, level 5 %zu\n", r0.size(), r2.size(), r5.size());
    CHECK(r0 == (std::vector<PlanetIndex>{0, 1}));
    CHECK(world.reach_planets(0, 1) == r0);
    CHECK(r2.size() == 3 && std::find(r2.begin(), r2.end(), PlanetIndex{2}) != r2.end());  // P2 reached (flag 4), not crossed
    CHECK(r5.size() == 8);
    const uint64_t d0 = pw.rng->synced().draws();
    // gai3 t05 (legacy docs/re/A2M_T08_T10_T14_RE.md t14.7): candidates are walked in target-list order, the planet rows in reverse, and a
    // tie keeps the first, so the highest tied row is the best.
    CHECK(world.reachable_target(0, "One", "Friendly", "Friendly_Only", 1.0) == 1);  // ties keep the first (P1), no draw
    CHECK(pw.rng->synced().draws() == d0);
    const int32_t pick = world.reachable_target(0, "One", "Friendly", "Friendly_Only", 0.1);
    CHECK((pick == 0 || pick == 1) && pw.rng->synced().draws() == d0 + 1);  // two candidates, p < 1: one draw
    // a2l t03 (A2L_T03_RE_ANSWERS Q1): without argument 6 there is no reachability test (the player-level flood above is
    // not read), so an unowned planet is a Friendly_Only candidate; with a source the candidate's slot 7 from the
    // source's planet decides: P3 (the neutral frigate's node cost) and P7 (the starbase) fail the zero-cost path test
    // from P0 at Friendly_Only, and pass at Any (threshold 1e18).
    CHECK(world.reachable_target(0, "One", "Neutral", "Friendly_Only", 1.0) == 5);
    CHECK(world.reachable_target(0, "One", "Enemy", "Friendly_Only", 1.0) == 7);
    auto slot7 = [&](PlanetIndex from, PlanetIndex to, int level) {
        if (from == to) return 0.0;
        std::vector<PlanetIndex> path;
        std::vector<uint32_t> wts;
        world.path_finder(0)->get_path(from, to, path, &wts);
        return ai_reach_path_cost(wts, path.size(), level);
    };
    CHECK(slot7(0, 3, 0) == kReachNone && slot7(0, 7, 0) == kReachNone && slot7(0, 1, 0) < kReachNone);
    auto first_pass = [&](std::initializer_list<PlanetIndex> cands, PlanetIndex from, int level) -> int32_t {
        for (const PlanetIndex c : cands)
            if (slot7(from, c, level) < kReachNone) return static_cast<int32_t>(c);
        return -1;
    };
    CHECK(world.reachable_target(0, "One", "Neutral", "Friendly_Only", 1.0, 0) == first_pass({5, 4, 3, 2}, 0, 0));
    CHECK(world.reachable_target(0, "One", "Neutral", "Friendly_Only", 1.0, 0) != 3);
    CHECK(world.reachable_target(0, "One", "Enemy", "Friendly_Only", 1.0, 0) == first_pass({7, 6}, 0, 0));
    CHECK(world.reachable_target(0, "One", "Enemy", "Friendly_Only", 1.0, 0) != 7);
    CHECK(world.reachable_target(0, "One", "Enemy", "Any", 1.0, 0) == 7);
    CHECK(world.reachable_target(0, "One", "Friendly", "Friendly_Only", 1.0, 1) == 1);  // P1 -> P0 is free; P1 itself is 0
    CHECK(world.reachable_target(0, "One", "Friendly", "Friendly_Only", 1.0, 99) == -1);  // no source planet: 1e18 for all
    // Argument 7: the 3-D distance from the source planet, after Evaluate.
    CHECK(world.reachable_target(0, "One", "Friendly", "Any", 1.0, 1, 1.0) == 1);
    CHECK(pw.rng->synced().draws() == d0 + 1);

    // #1617: a retreat replaces the current hop. Its old destination must not
    // send the returning fleet straight back. Unrelated moves stay pending.
    CHECK(world.free_store_move(0, frigate, 0));
    CHECK(world.free_store_move(0, hero, 1));
    CHECK(world.pending_free_store_moves() == 2);
    const auto* retreating = fleet_of(frigate);
    CHECK(retreating && retreating->moving);
    if (retreating) {
        sim.notify_retreat(retreating->object);
        CHECK(world.pending_free_store_moves() == 1);
        sim.notify_retreat(retreating->object);
        CHECK(world.pending_free_store_moves() == 1);
    }
    sim.notify_retreat(hero);
    CHECK(world.pending_free_store_moves() == 0);
}

// gai1 t02 (legacy docs/re/BKG1_RE_ANSWERS.md §3.B.4, retail 0x665a30): the galactic PlanetAITargetLocation Applies, seen
// through Reachable_Target with no source (no reach test) and a flat perception. Ties keep the first planet in target-list
// order (P7 first), so the pick is the highest planet row that applies, -1 when none does. ParityWorld: the Empire AI
// (player 0) holds P0 / P1, the neutral player P2..P5, the Rebels P6 / P7.
namespace {
int32_t applies_pick(ParityWorld& pw, const char* application) {
    return pw.world->reachable_target(0, "One", application, "Any", 1.0);
}
}  // namespace

// Owner == the AI player: Friendly; a neutral faction: Neutral; any other non-allied owner: Enemy (relation entry != 0,
// so a Neutral relation is Enemy too).
void test_target_applies_owner_bits() {
    ParityWorld pw(false, {"MagicSpace"});
    pw.run(2);
    gal::GalacticSim& sim = *pw.sim;
    const int32_t o5 = sim.planets()[5].owner;
    CHECK(o5 == 2 && sim.rules().factions[sim.players()[2].faction].is_neutral);
    CHECK(applies_pick(pw, "Friendly") == 1);
    CHECK(applies_pick(pw, "Neutral") == 5);
    CHECK(applies_pick(pw, "Enemy") == 7);
    sim.set_relation(0, 1, gal::Relation::Neutral);
    CHECK(applies_pick(pw, "Enemy") == 7);
    CHECK(applies_pick(pw, "Friendly") == 1);
    sim.reset_relations();
}

// An equation read between an owner change and the next search (a script's EvaluatePerception, then FindTarget) resets the
// shared function memo first: the search must still drop its own picks and candidate lists.
void test_target_search_after_perception() {
    ParityWorld pw(false, {"MagicSpace"});
    pw.run(2);
    CHECK(applies_pick(pw, "Friendly") == 1);
    CHECK(pw.sim->change_owner(pw.sim->planets()[1].object, 1));
    EvalContext ctx;
    ctx.self = 0;
    ctx.target = 1;
    CHECK(pw.world->resolver().evaluate_equation(pw.eqs, pw.eqs.find("One"), ctx).ok);
    CHECK(applies_pick(pw, "Friendly") == 0);
}

// An allied owner: false for every flag.
void test_target_applies_allied_owner() {
    ParityWorld pw(false, {"MagicSpace"});
    pw.run(2);
    pw.sim->set_relation(0, 1, gal::Relation::Ally);
    CHECK(applies_pick(pw, "Friendly") == 1);
    CHECK(applies_pick(pw, "Enemy") == -1);
    CHECK(applies_pick(pw, "Neutral") == 5);
    CHECK(applies_pick(pw, "Friendly, Enemy, Neutral") == 5);
    pw.sim->reset_relations();
}

// Is_Planet_Revealed 0x3fa420 (no player): a hidden planet fails every flag, auto-reveal or not; without auto-reveal an
// unrevealed planet fails too.
void test_target_applies_revealed() {
    ParityWorld pw(false, {"MagicSpace"});
    pw.run(2);
    gal::GalacticSim& sim = *pw.sim;
    CHECK(sim.planet_auto_reveal());
    // #1613: restricting a planet bars offensive plans and friendly production.
    gal::StoryGates gates;
    gates.set(7, gal::StoryGates::kRestricted, true);
    gates.set(1, gal::StoryGates::kRestricted, true);
    sim.set_story_gates(gates);
    CHECK(snapshot_from_sim(sim).hidden.test(1));
    CHECK(applies_pick(pw, "Enemy") == 6);
    CHECK(applies_pick(pw, "Friendly") == 0);
    sim.set_story_gates({});
    CHECK(!snapshot_from_sim(sim).hidden.test(1));
    CHECK(applies_pick(pw, "Enemy") == 7);
    CHECK(applies_pick(pw, "Friendly") == 1);
    sim.set_hidden(7, true);
    sim.set_hidden(1, true);
    CHECK(applies_pick(pw, "Enemy") == 6);
    CHECK(applies_pick(pw, "Friendly") == 0);
    CHECK(applies_pick(pw, "Friendly, Enemy, Neutral") == 6);
    sim.set_hidden(7, false);
    sim.set_hidden(1, false);
    sim.set_planet_auto_reveal(false);
    sim.set_planet_revealed(7, false);
    sim.set_planet_revealed(6, true);
    CHECK(applies_pick(pw, "Enemy") == 6);
    sim.set_planet_revealed(6, false);
    CHECK(applies_pick(pw, "Enemy") == -1);
    sim.set_planet_auto_reveal(true);
    CHECK(applies_pick(pw, "Enemy") == 7);
}

// The Contested bit is never read: Contested alone never applies, a planet in battle included.
void test_target_applies_contested() {
    ParityWorld pw(false, {"MagicSpace"});
    pw.run(2);
    pw.sim->set_in_battle(7, true);
    pw.sim->set_in_battle(3, true);
    pw.sim->set_in_battle(1, true);
    CHECK(applies_pick(pw, "Contested") == -1);
    CHECK(applies_pick(pw, "Contested, Neutral") == 5);
    pw.sim->set_in_battle(7, false);
    pw.sim->set_in_battle(3, false);
    pw.sim->set_in_battle(1, false);
}

// cu8f t04b (CU8F_T04_T06_RE §2.2 step 4): the free-store auto-land of an AI ground unit sitting in an orbiting fleet runs
// only while the unit's Prefer_Ground_Over_Space is true (the default); false (Lua Set_Prefer_Ground_Over_Space) keeps it
// in orbit. The infantry starts on P0's surface and is launched into an orbit fleet there before the AI runs.
// cu8g t04 (§2.2 step 3): only a unit with TRANSPORT lands: here the infantry's Company_Transport_Unit (a synthetic
// TRANSPORT type); without one (transport false) it stays in orbit. The detach (op 2) is logged before the land (op 5).
void test_prefer_ground_auto_land() {
    struct Case {
        bool prefer, transport;
    };
    for (const Case c : {Case{true, true}, Case{false, true}, Case{true, false}}) {
        const bool prefer = c.prefer;
        const bool expect = c.prefer && c.transport;
        ParityWorld pw(false, {"MagicSpace"}, [](gal::GalacticSetup& s) { s.forces.push_back({0, 0, tInfantry}); },
                       [&c](gal::GalacticRules& r) {
                           if (!c.transport) return;
                           gal::TypeInfo tr;
                           tr.name = "SynTransport";
                           tr.kind = gal::UnitKind::SpaceUnit;
                           tr.transport_behavior = true;
                           tr.hyperspace = true;
                           tr.hyperspace_speed = 1.5f;
                           r.types[tInfantry].company_transport = static_cast<uint32_t>(r.types.size());
                           r.types.push_back(tr);
                       });
        gal::GalacticSim& sim = *pw.sim;
        const objects::ObjectStore& st = *pw.store;
        objects::ObjectHandle inf{};
        for (const objects::ObjectHandle u : sim.planets()[0].surface)
            if (!inf && st.alive(u) && st.type(u) == tInfantry) inf = u;
        CHECK(static_cast<bool>(inf));
        if (!inf) continue;
        const objects::ObjectHandle one[] = {inf};
        CHECK(sim.launch_units(0, 0, one) == commands::RejectReason::None);
        bool in_orbit = false;
        for (const gal::FleetState& f : sim.fleets())
            if (f.alive && f.planet == 0 && std::find(f.contents.begin(), f.contents.end(), inf) != f.contents.end()) in_orbit = true;
        CHECK(in_orbit);
        CHECK(sim.prefer_ground_over_space(inf));  // default true
        sim.set_prefer_ground_over_space(inf, prefer);
        pw.run(30 * 20);
        bool landed = false;
        for (const objects::ObjectHandle u : sim.planets()[0].surface) landed = landed || u == inf;
        const std::string key = "auto-land " + std::to_string(st.id(inf)) + " ";
        const std::string dkey = "auto-land detach " + std::to_string(st.id(inf)) + " ";
        bool logged = false, detach_first = false;
        for (const AiDecision& d : pw.world->decision_log()) {
            if (!logged && d.text.find(dkey) != std::string::npos) detach_first = true;
            logged = logged || d.text.find(key) != std::string::npos;
        }
        std::printf("prefer ground %d, transport %d: infantry %s, auto-land %s\n", prefer ? 1 : 0, c.transport ? 1 : 0,
                    landed ? "landed" : "in orbit", logged ? "logged" : "not logged");
        CHECK(landed == expect && logged == expect && detach_first == expect);
    }
}

// ================================================================ skai t17: Resolve re-accepts an old candidate
//
// AI_GALACTIC §1.6 steps 3-6 / BKG3_RE_ANSWERS Q4 [H]: an incumbent whose effective desire falls below the best new
// proposal and that is replaceable becomes an old candidate; it is neither in this Resolve's kept set nor active, so
// the greedy phase may accept it again (GoalSystemConfig::reaccept_old_candidates, set by the tactical space AI) and its
// plan keeps running. Off: it is released (its plan ended by the goal system). An old candidate whose plan already ended
// (plan_ended) is never taken again: it is released at Finalize.
namespace {
const char* kOldCandidateGoals = R"(<Goals>
  <Old_Goal><AIGoalApplicationFlags>Friendly</AIGoalApplicationFlags><GameMode>Galactic</GameMode>
    <Category>Offensive</Category><Reachability>Any</Reachability><Time_Limit>0</Time_Limit></Old_Goal>
  <New_Goal><AIGoalApplicationFlags>Friendly</AIGoalApplicationFlags><GameMode>Galactic</GameMode>
    <Category>Offensive</Category><Reachability>Any</Reachability><Time_Limit>0</Time_Limit></New_Goal>
</Goals>)";

struct OldCandidateHooks final : GoalModeHooks {
    double old_desire = 10.0, new_desire = 0.0;
    int32_t next_plan = 1, ended_by_goal_system = 0;
    uint32_t target_count() override { return 1; }
    bool applies(int32_t, uint32_t) override { return true; }
    bool blocked(uint32_t, int32_t) override { return false; }
    bool evaluate(const std::string& f, int32_t, double& out) override {
        out = f == "FOld" ? old_desire : new_desire;
        return true;
    }
    bool accept(Goal& g) override {
        g.plan = 0;
        g.pp_valid = true;
        return true;
    }
    bool plan_activatable(Goal& g) override { return g.state == GoalState::Proposed || g.running >= 0; }
    bool plan_invalid(const Goal& g) override { return g.running < 0; }
    bool replaceable(const Goal&) override { return true; }
    void refresh_plan(Goal&) override {}
    bool uses_budget() override { return false; }
    bool can_fund(const Goal&) override { return true; }
    float category_credits(int32_t) override { return 1.0f; }
    void budget_add(Goal&) override {}
    void budget_release(Goal&) override {}
    void budget_weights() override {}
    std::vector<int32_t> category_order() override { return {}; }
    void queue_production(Goal&) override {}
    void instantiate(Goal& g) override { g.running = next_plan++; }
    void end_plan(Goal&, bool by_goal_system) override { ended_by_goal_system += by_goal_system ? 1 : 0; }
    void drop_potential_plan(Goal&) override {}
    void suspend_reservations(Goal&) override {}
    float elapsed_eta(const Goal& g) override { return g.eta; }
    int32_t quota_players() override { return 1; }
};

struct OldCandidateOutcome {
    bool old_active = false, new_active = false;
    int32_t old_running = -1, ended_by_goal_system = 0;
};

OldCandidateOutcome old_candidate_run(bool reaccept, bool plan_already_ended) {
    AiDefinitions defs;
    defs.add_goals(kOldCandidateGoals, "g.xml");
    defs.link();
    const uint32_t old_type = defs.find_goal("Old_Goal"), new_type = defs.find_goal("New_Goal");
    CHECK(old_type != kAiNone && new_type != kAiNone);
    OldCandidateHooks hooks;
    LearningSystem learning;
    SimRng rng(1);
    GoalSystem gs;
    GoalSystemConfig cfg;
    cfg.extra_goals_per_category = 2;
    cfg.reaccept_old_candidates = reaccept;
    gs.init(defs, {{old_type, "FOld"}, {new_type, "FNew"}}, &hooks, &learning, nullptr, &rng, cfg);
    int64_t t = 1;
    for (; gs.commits() < 1 && t < 200; ++t) gs.service(t);  // commit 1: only Old_Goal has desire
    int32_t first_plan = -1;
    for (const auto& cat : gs.active())
        for (const Goal& g : cat)
            if (g.type == old_type) first_plan = g.running;
    CHECK(first_plan >= 0);
    if (plan_already_ended) gs.plan_ended(first_plan);
    hooks.new_desire = 50.0;  // commit 2: New_Goal outranks it
    for (; gs.commits() < 2 && t < 400; ++t) gs.service(t);
    CHECK(gs.commits() == 2);
    OldCandidateOutcome o;
    for (const auto& cat : gs.active())
        for (const Goal& g : cat) {
            if (g.type == old_type) {
                o.old_active = true;
                o.old_running = g.running;
            }
            if (g.type == new_type) o.new_active = true;
        }
    o.ended_by_goal_system = hooks.ended_by_goal_system;
    return o;
}
}  // namespace

void test_goal_old_candidate_reaccept() {
    const OldCandidateOutcome off = old_candidate_run(false, false);
    const OldCandidateOutcome on = old_candidate_run(true, false);
    const OldCandidateOutcome ended = old_candidate_run(true, true);
    std::printf("old candidate: off -> %s (%d plan ends), on -> %s plan %d (%d plan ends), plan ended -> %s\n",
                off.old_active ? "kept" : "released", off.ended_by_goal_system, on.old_active ? "kept" : "released", on.old_running,
                on.ended_by_goal_system, ended.old_active ? "kept" : "released");
    CHECK(!off.old_active && off.new_active && off.ended_by_goal_system == 1);
    CHECK(on.old_active && on.new_active && on.old_running == 1 && on.ended_by_goal_system == 0);
    CHECK(!ended.old_active && ended.new_active);
}

// ================================================================ #200 (a): the galactic AI re-accepts an old candidate
//
// The same Resolve rule in a galactic world (AI_GALACTIC §1.6 steps 3-6, legacy docs/re/BKG3_RE_ANSWERS.md Q4 / Q5.1:
// 0x6c8970 [H]): the global Build_Space_Forces goal (desire 10) runs its replaceable plan; a Conquer_Planet goal at P7
// (desire 50 once the Empire is rich) then outranks it, so the incumbent becomes an old candidate. The greedy phase takes
// the new goal, then the old candidate again (no like type on its target, the limit is 2 + 1): its first plan keeps
// running and never restarts. Before #200 the galactic goal system released it (its plan ended by the goal system) and
// the next Commit started a second plan for the same goal type.
namespace {
int32_t running_plan_of(ParityWorld& pw, uint32_t type) {
    const AiContext* c = pw.world->context(0);
    if (!c) return -1;
    for (const auto& cat : c->goals.active())
        for (const Goal& g : cat)
            if (g.type == type && g.running >= 0) return g.running;
    return -1;
}
}  // namespace

void test_galactic_old_candidate_reaccept() {
    // The Empire holds P0-P6, so P7 is the only Conquer_Planet target: one new proposal.
    const auto map = [](gal::GalacticSetup& s) {
        for (gal::StartingForce& f : s.forces)
            if (f.planet == 6) f.player = 0;
        for (PlanetIndex p = 2; p <= 5; ++p) s.forces.push_back({0, p, tInfantry});
    };
    ParityWorld pw(false, {"ReacceptOld", "ReacceptNew"}, map, {}, [](EquationSet& e) {
        e.add("Allow_Space", "10");
        e.add("Conquer_Desire", "50 * (Variable_Self.CreditsUnnormalized > 50000)");
    });
    lua::GlobalValueStore gv;
    pw.world->set_global_values(&gv);
    auto num = [&gv](const char* n) { const lua::AiGlobalValue v = gv.get(n); return v.kind == lua::AiGlobalValue::Number ? v.number : -1.0; };
    const uint32_t old_type = pw.defs.find_goal("Build_Space_Forces"), new_type = pw.defs.find_goal("Conquer_Planet");
    CHECK(old_type != kAiNone && new_type != kAiNone);
    int32_t frame = 0;
    auto step = [&] {
        pw.sim->update();
        pw.world->update_player(0, ++frame, true, false);
    };
    while (frame < 30 * 300 && running_plan_of(pw, old_type) < 0) step();
    const int32_t first = running_plan_of(pw, old_type);
    CHECK(first >= 0);
    pw.sim->add_credits(0, 100000.0f);  // the Conquer_Planet desire turns on
    while (frame < 30 * 600 && running_plan_of(pw, new_type) < 0) step();
    const int32_t conquer = running_plan_of(pw, new_type);
    CHECK(conquer >= 0);
    const uint32_t commit = pw.world->context(0)->goals.commits();
    while (frame < 30 * 900 && pw.world->context(0)->goals.commits() < commit + 2) step();
    const int32_t after = running_plan_of(pw, old_type);
    std::printf("galactic old candidate: Build_Space_Forces plan %d, Conquer_Planet plan %d, two commits later plan %d "
                "(old starts %.0f, new starts %.0f, frame %d)\n",
                first, conquer, after, num("ra_old_starts"), num("ra_new_starts"), frame);
    CHECK(pw.world->context(0)->goals.commits() >= commit + 2);
    CHECK(after == first && num("ra_old_starts") == 1.0);
    CHECK(running_plan_of(pw, new_type) == conquer && num("ra_new_starts") == 1.0);
    pw.world->set_global_values(nullptr);
}

// ================================================================ #200 (b): plan start creates only selected task forces
//
// legacy docs/re/SKAI_T17_SPACE_BUILD_RE.md §1.1 / §1.5 (0x5f7090 -> 0x66fb30) [H]: a task force exists only when the PP
// placed a selection in one of its teams or its definition carries TaskForceRequired. EscortForce (Frigate = 0,1, no
// selection) is not created: its global reads nil and EscortForce_Thread never runs. RequiredForce (the same team,
// TaskForceRequired) is created with no wanted entry and its thread runs.
void test_galactic_task_force_creation() {
    // A locked Frigate (Build_Initially_Locked) is vetoed, so the solve places nothing in the two Frigate teams.
    ParityWorld pw(false, {"TfCreation"}, {}, [](gal::GalacticRules& r) { r.types[tFrigate].build_initially_locked = true; });
    lua::GlobalValueStore gv;
    pw.world->set_global_values(&gv);
    auto num = [&gv](const char* n) { const lua::AiGlobalValue v = gv.get(n); return v.kind == lua::AiGlobalValue::Number ? v.number : -1.0; };
    const uint32_t type = pw.defs.find_goal("Build_Space_Forces");
    int32_t frame = 0;
    for (; frame < 30 * 300 && num("tfc_main_ran") < 0.0; ++frame) {
        pw.sim->update();
        pw.world->update_player(0, frame + 1, true, false);
    }
    for (const int32_t end = frame + 60; frame < end; ++frame) {  // two more seconds: every started thread has run
        pw.sim->update();
        pw.world->update_player(0, frame + 1, true, false);
    }
    std::vector<uint32_t> sel;
    if (const AiContext* c = pw.world->context(0))
        for (const auto& cat : c->goals.active())
            for (const Goal& g : cat)
                if (g.type == type && g.running >= 0) sel = pw.world->potential_plan_selection(g.pp_handle);
    std::string line;
    for (const AiDecision& d : pw.world->decision_log())
        if (line.empty() && d.text.find(" TFCREATION ") != std::string::npos) line = d.text;
    std::printf("task force creation: %zu selected (frigate %s): %s | escort global %s, thread %s; required global %s, thread %s\n",
                sel.size(), pw.has(sel, tFrigate) ? "yes" : "no", line.c_str(),
                num("tfc_escort_nil") == 1.0 ? "nil" : "set", num("tfc_escort_ran") == 1.0 ? "ran" : "not run",
                num("tfc_required_nil") == 0.0 ? "set" : "nil", num("tfc_required_ran") == 1.0 ? "ran" : "not run");
    CHECK(num("tfc_main_ran") == 1.0);
    CHECK(pw.has(sel, tCorvette) && !pw.has(sel, tFrigate));  // no selection in either 0-minimum team
    CHECK(num("tfc_escort_nil") == 1.0 && num("tfc_escort_ran") < 0.0);
    CHECK(num("tfc_required_nil") == 0.0 && num("tfc_required_ran") == 1.0);
    CHECK(line.find(" MainForce(") != std::string::npos && line.find(" RequiredForce(0+0)") != std::string::npos &&
          line.find("EscortForce") == std::string::npos);
    pw.world->set_global_values(nullptr);
}

// #122: a production failure raised in the sim step (the build planet is lost) whose handler reads its task force
// queues the members it finds gone; Unit_Destroyed fires at the next update_player's drain. A save taken between the
// two keeps the queue, so a world loaded from it raises the event exactly as the uninterrupted world does.
namespace {
struct LossSaveResult {
    bool reached = false;   // the handler ran and both losses were queued before the save point
    double destroyed = -1;  // Unit_Destroyed count after the next update_player
};

LossSaveResult run_loss_save(bool save_and_load) {
    LossSaveResult res;
    // Stage at the shipyard so the starting frigate is still in orbit when the planet is lost.
    ParityWorld pw(false, {"LossSave"}, [](gal::GalacticSetup& setup) {
        std::erase_if(setup.forces, [](const auto& force) { return force.planet == 1; });
    });
    lua::GlobalValueStore gv;
    pw.world->set_global_values(&gv);
    auto num = [&gv](const char* n) { const lua::AiGlobalValue v = gv.get(n); return v.kind == lua::AiGlobalValue::Number ? v.number : -1.0; };
    objects::ObjectHandle hero;
    for (const gal::FleetState& f : pw.sim->fleets())
        if (f.alive && f.owner == 0)
            for (const objects::ObjectHandle u : f.contents)
                if (pw.store->alive(u) && pw.store->type(u) == pw.hero) hero = u;
    if (!hero) return res;
    int32_t frame = 1;
    // Until the task force holds the hero and the starting frigate.
    while (frame <= 30 * 120 && num("ls_ready") < 0.0) {
        pw.sim->update();
        pw.world->update_player(0, frame++, true, false);
    }
    if (num("ls_ready") < 0.0) return res;
    // Until the frigate is in a planet's space build queue.
    auto building_at = [&pw]() -> int32_t {
        for (uint32_t p = 0; p < pw.sim->planets().size(); ++p)
            for (const gal::BuildEntry& e : pw.sim->planets()[p].queue[1])
                if (e.player == 0) return static_cast<int32_t>(p);
        return -1;
    };
    while (frame <= 30 * 240 && building_at() < 0) {
        pw.sim->update();
        pw.world->update_player(0, frame++, true, false);
    }
    const int32_t at = building_at();
    if (at < 0) return res;
    pw.sim->destroy_object(hero);
    pw.sim->change_owner(pw.sim->planets()[static_cast<size_t>(at)].object, 1);
    for (int32_t i = 0; i < 30 * 5 && num("ls_failed") < 0.0; ++i) pw.sim->update();  // the sim step alone: no drain yet
    res.reached = num("ls_failed") == 1.0 && num("ls_count") == 0.0 && num("ls_destroyed") < 0.0;
    if (save_and_load) {
        ByteWriter w;
        pw.world->write(w);
        pw.world.reset();
        pw.make_world();
        ByteReader r(w.bytes());
        CHECK(pw.world->read(r) && r.done());
        pw.world->set_global_values(&gv);
    }
    pw.world->update_player(0, frame, true, false);
    res.destroyed = num("ls_destroyed");
    pw.world->set_global_values(nullptr);
    return res;
}
}  // namespace

void test_lost_members_survive_save() {
    const LossSaveResult plain = run_loss_save(false), saved = run_loss_save(true);
    std::printf("lost members across a save: reached %s / %s, Unit_Destroyed %.0f uninterrupted, %.0f after save and load\n",
                plain.reached ? "yes" : "no", saved.reached ? "yes" : "no", plain.destroyed, saved.destroyed);
    CHECK(plain.reached && saved.reached);
    CHECK(plain.destroyed == 2.0);  // the hero and the frigate
    CHECK(saved.destroyed == plain.destroyed);
}
