// alamo_sim_trl2_tests: trl2 / tru2 battle-flow rules on synthetic battles (battle_test_fixture.hpp, no game data).
//   * trl2 t02 (BKG1_RE_ANSWERS §7.1, 0x2aba70 / 0x29bcd0 [H]): the land population "used" is the float sum of per-object
//     shares rounded up: a company member holds Population_Value / Company_Units count, a timed landing in flight the whole
//     company (its unloaded members join at the unload's finish), and skirmish start forces never count.
//   * tru2 t02 (TRU1_C_RE §2.1): at a space retreat request every listed ship turns in place (at its turn rate) to one
//     common heading (the reverse of the attacker entry yaw); the star base does not turn. #88: a squadron forwards it to
//     its members, and a fighter takes it only in Dead_Stop (as its stored orientation).
//   * trl2 t04 (MCX4_PRES_RE_ANSWERS_2 Q4.2): a player cancel during the countdown clears the retreat (a new request is
//     accepted), stops the turning ships and posts a by_player cancel record; the retreat check turning non-zero during the
//     countdown (DISABLE_RETREAT) cancels on its own (by_player false).
//   * trl2 t05 (BT §3.4 vf11): at a land retreat's end a structure of the retreating player (the attacker's map-placed
//     bunker) dies, its transport and its units retreat.
#include "battle_test_fixture.hpp"
#include "alamo/sim/battle_script_hooks.hpp"
#include "alamo/sim/reinforcement.hpp"
#include "alamo/sim/retreat.hpp"
#include "tactical_battle_test_access.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "alamo/tactical/movement/movement_system.hpp"
#include "alamo/test/runner.hpp"

namespace {

// #1170: BattleConfig::skip_human_units of space_battle (player 0, the defender, is the human player).
bool g_skip_human = false;

// A land battle on S10_B (invaded by player 1's S10_Squad company from planet 2). `per_tick(b, tm, host)` runs after every
// host tick once the battle exists; it returns false to stop.
template <class F>
void land_battle(Data& d, uint32_t max_frames, F per_tick, bool skirmish = false, const terrain::MapData* map = nullptr,
                 uint32_t end_hold = 0) {
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d.types, js, cfg);
    galactic::GalacticSim* gs = host.start_galactic(d.rules, make_setup(d, true));
    CHECK(gs != nullptr);
    if (!gs) return;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = max_frames;
    opt.battle.landing_unload_timed = true;
    opt.battle.skirmish = skirmish;
    opt.battle.end_hold_frames = end_hold;
    CampaignBattles battles(host, d.crules, *d.catalog,
                            [map](const std::string& name, terrain::MapData& m) {
                                if (name != "S10_Land_B") return false;
                                m = map ? *map : land_map();
                                return true;
                            },
                            opt);
    CHECK(battles.attach(nullptr));
    std::vector<objects::ObjectHandle> up;
    for (objects::ObjectHandle h : gs->planets()[2].surface)
        if (gs->store().owner(h) == 1) up.push_back(h);
    CHECK(gs->launch_units(1, 2, up) == commands::RejectReason::None);
    const std::vector<uint32_t> uf = gs->fleets_at(2, 1);
    if (!uf.empty()) CHECK(gs->move_fleet(1, uf[0], 1) == commands::RejectReason::None);
    bool invaded = false, seen = false;
    for (uint64_t t = 0; t < 6000; ++t) {
        host.tick_once();
        if (!invaded && host.modes().depth() == 1) {
            const std::vector<uint32_t> f = gs->fleets_at(1, 1);
            if (!f.empty() && !gs->fleets()[f[0]].moving) invaded = gs->invade(1, 1, {}) == commands::RejectReason::None;
        }
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm) {
            if (seen) break;
            continue;
        }
        seen = true;
        if (!per_tick(*b, *tm, host)) break;
    }
    CHECK(seen);
}

// Drops player 1's S10_Squad reserve at the first valid cell; true when the order went through.
bool drop_reserve(TacticalBattle& b, TacticalMode& tm, SimHost& host) {
    namespace mv = alamo::tactical::movement;
    const auto reserves = b.reserves(1);
    if (reserves.empty()) return false;
    const objects::ObjectId key = reserves[0].galactic_id;
    if (b.fog()) alamo::sim::TacticalBattleTestAccess::fog(b)->reveal_all(1);
    for (int32_t cy = 6; cy < 58; cy += 2)
        for (int32_t cx = 6; cx < 58; cx += 2) {
            const mv::V2 c = mv::cell_center(cx, cy);
            if (!b.land_drop_valid(tm, 1, key, c.x, c.y, false, false)) continue;
            if (b.order_reinforce(tm, 1, key, c.x, c.y, host.random().synced()) == commands::RejectReason::None) return true;
        }
    return false;
}

// A space battle on S10_B (player 1's fleet attacks player 0's frigate, corvette and star base). `per_tick(b, tm, host)`
// runs after every host tick once the battle exists; it returns false to stop. Stand-in orders off.
template <class F>
void space_battle(Data& d, uint32_t max_frames, F per_tick, float retreat_countdown,
                  const std::vector<galactic::StartingForce>& extra = {}, const char* backdrop = nullptr, int32_t workers = 0) {
    jobs::JobSystem js(jobs::JobSystemConfig{workers});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d.types, js, cfg);
    galactic::GalacticSetup setup = make_setup(d, false);
    setup.forces.insert(setup.forces.end(), extra.begin(), extra.end());
    galactic::GalacticSim* gs = host.start_galactic(d.rules, std::move(setup));
    CHECK(gs != nullptr);
    if (!gs) return;
    galactic::ConflictRules crules = d.crules;
    for (galactic::ConflictFactionInfo& fi : crules.factions) fi.space_retreat_countdown = retreat_countdown;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = max_frames;
    opt.battle.order_interval = 0;
    opt.battle.fog = false;
    opt.battle.skip_human_units = g_skip_human;
    CampaignBattles battles(host, crules, *d.catalog,
                            [backdrop](const std::string& name, terrain::MapData& m) {
                                if (name != "S10_Space_B") return false;
                                m = space_map();
                                if (backdrop) {  // a DUMMY_SPECIAL_WEAPON_SOURCE prop (neutral)
                                    terrain::ObjectPlacement bd;
                                    bd.type_crc = name_crc(backdrop);
                                    bd.owner = 2;
                                    bd.position[0] = -1500.0f;
                                    bd.position[1] = 2500.0f;
                                    m.objects.push_back(bd);
                                }
                                // yaw 270: facing (0, -1, 0) -> the retreat heading (0, 1, 0), 90 degrees
                                terrain::ObjectPlacement mk;
                                mk.type_crc = name_crc("Attacker Entry Position");
                                mk.owner = 1;
                                mk.position[0] = 1000.0f;
                                mk.position[1] = -2000.0f;
                                mk.rotation_deg[2] = 270.0f;
                                m.objects.push_back(mk);
                                return true;
                            },
                            opt);
    CHECK(battles.attach(nullptr));
    const std::vector<uint32_t> uf = gs->fleets_at(2, 1);
    if (!uf.empty()) CHECK(gs->move_fleet(1, uf[0], 1) == commands::RejectReason::None);
    bool seen = false;
    for (uint64_t t = 0; t < 8000; ++t) {
        host.tick_once();
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm) {
            if (seen) break;
            continue;
        }
        seen = true;
        if (!per_tick(*b, *tm, host)) break;
    }
    CHECK(seen);
}

// Player 0's battle units with a movement unit (the listed ones) and the others, ascending id.
void own_units(TacticalBattle& b, TacticalMode& tm, std::vector<objects::ObjectId>& movers, std::vector<objects::ObjectId>& still) {
    objects::ObjectStore& st = tm.primary();
    movers.clear();
    still.clear();
    for (const objects::ObjectHandle h : st.owned_by(0)) {
        if (!st.alive(h) || !b.combat().has_unit(st.id(h))) continue;
        (b.movement().has_unit(st.id(h)) ? movers : still).push_back(st.id(h));
    }
    std::sort(movers.begin(), movers.end());
    std::sort(still.begin(), still.end());
}

float wrap180(float a) {
    while (a > 180.0f) a -= 360.0f;
    while (a <= -180.0f) a += 360.0f;
    return a;
}

void test_retreat_rules() {
    RetreatCountdown countdown;
    struct Host {
        RetreatCountdown& state;
        RetreatObstacle obstacle = RetreatObstacle::None;
        std::string calls{};
        bool wait = false;
        float seconds = 1.5f;
        float retreat_duration(int32_t) const { return seconds; }
        int32_t retreated_player = -1;
        RetreatObstacle retreat_obstacle(int32_t) const { return obstacle; }
        bool cancel_retreat(int32_t player, bool manual) {
            CHECK(player == 7 && !manual);
            state.clear();
            calls += 'C';
            return true;
        }
        bool retreat_flight(uint8_t side, bool starting) {
            CHECK(side == 1);
            calls += starting ? 'A' : 'F';
            if (wait) state.flight.state = 2;
            return wait;
        }
        void remove_retreating(uint8_t side) {
            CHECK(side == 1);
            CHECK(!state.complete);
            CHECK(state.flight.state == 2 || !state.land.empty());
            calls += 'R';
        }
        void vm_retreat_complete(int32_t player) {
            CHECK(state.complete && state.land.empty() && state.flight.state == 0);
            retreated_player = player;
            calls += 'V';
        }
    } host{countdown};
    auto& side = countdown.side;
    auto& deadline = countdown.deadline;
    auto& complete = countdown.complete;
    auto& flight = countdown.flight.state;
    auto& land = countdown.land;
    RetreatRules rules{4, 7, 14, 15, false, false};
    CHECK(rules.gate(host, 8, side).block == 1);
    CHECK(rules.gate(host, 7, side).block == 2);
    CHECK(!countdown.start(rules, host, 7));
    rules.frame = 15;
    rules.declared = true;
    CHECK(rules.gate(host, 7, side).block == 1);
    rules.declared = false;
    for (const auto& [reason, code] : std::vector<std::pair<RetreatObstacle, int32_t>>{
             {RetreatObstacle::Interdict, 3}, {RetreatObstacle::Ability, 4}, {RetreatObstacle::Story, 1},
             {RetreatObstacle::SuperWeapon, 6}}) {
        host.obstacle = reason;
        CHECK(rules.gate(host, 7, side).block == 6);
        CHECK(rules.gate(host, 7, side).refusal == code);
    }
    host.obstacle = RetreatObstacle::None;
    CHECK(countdown.start(rules, host, 7));
    CHECK(side == 1 && deadline == 60);
    CHECK(rules.seconds_left(deadline) == 1.5f);
    CHECK(rules.progress(deadline, host.seconds) == 0.0f);
    CHECK(rules.gate(host, 4, side).block == 5);
    CHECK(!rules.cancellable(4, side, complete, flight));
    CHECK(rules.cancellable(7, side, complete, flight));
    rules.frame = 59;
    countdown.advance(rules, host);
    CHECK(host.calls.empty());
    rules.frame = 60;
    CHECK(rules.seconds_left(deadline) == 0.0f && rules.progress(deadline, host.seconds) == 1.0f);
    host.obstacle = RetreatObstacle::Story;
    countdown.advance(rules, host);
    CHECK(host.calls == "C");
    CHECK(side == -1 && deadline == 0);
    host.obstacle = RetreatObstacle::None;
    host.wait = true;
    host.seconds = 0.0f;
    CHECK(countdown.start(rules, host, 7));
    countdown.advance(rules, host);
    CHECK(host.calls == "CA" && !complete);
    CHECK(!rules.cancellable(7, side, complete, flight));
    host.obstacle = RetreatObstacle::Story;
    host.wait = false;
    countdown.advance(rules, host);
    countdown.advance(rules, host);
    CHECK(complete && flight == 0 && host.calls == "CAFRV" && host.retreated_player == 7);

    // No flight: removal, list clear and victory all happen on the expiry frame.
    host.calls.clear();
    host.seconds = 1.5f;
    host.obstacle = RetreatObstacle::None;
    side = -1;
    complete = false;
    land.push_back(12);
    CHECK(countdown.start(rules, host, 7));
    rules.frame = deadline;
    countdown.advance(rules, host);
    CHECK(host.calls == "ARV" && complete && land.empty() && host.retreated_player == 7);
}

// ---- tru2 t02 ----
void test_retreat_heading() {
    g_temp_prefix = "alamo_sim_trl2_tests_heading";
    auto d = make_data();
    std::vector<objects::ObjectId> movers, still;
    std::vector<float> yaw0, still_face0;
    uint32_t req = 0;
    bool requested = false, turned = false, done = false, same = false, still_kept = true;
    float spread = 0.0f;
    space_battle(
        *d, 3000,
        [&](TacticalBattle& b, TacticalMode& tm, SimHost&) {
            objects::ObjectStore& st = tm.primary();
            if (!requested) {
                if (b.retreat_block(0) != 0) return true;
                own_units(b, tm, movers, still);
                for (const objects::ObjectId id : movers) yaw0.push_back(b.movement().view(id).yaw);
                for (const objects::ObjectId id : still) still_face0.push_back(st.facing(st.find(id)).x);
                requested = b.request_retreat(0);
                req = b.frame();
                return requested;
            }
            if (b.retreating_player() != 0) return false;
            bool all_done = true;
            for (size_t i = 0; i < movers.size(); ++i) {
                const tactical::movement::UnitView v = b.movement().view(movers[i]);
                turned = turned || std::fabs(wrap180(v.yaw - yaw0[i])) > 1.0f;
                all_done = all_done && !v.has_goal;
            }
            for (size_t i = 0; i < still.size(); ++i)
                if (st.alive(st.find(still[i])) && st.facing(st.find(still[i])).x != still_face0[i]) still_kept = false;
            if (all_done && b.frame() > req + 2) {
                done = true;
                float lo = 1e9f, hi = -1e9f;
                const float ref = b.movement().view(movers[0]).yaw;
                for (const objects::ObjectId id : movers) {
                    const float dlt = wrap180(b.movement().view(id).yaw - ref);
                    lo = std::min(lo, dlt);
                    hi = std::max(hi, dlt);
                }
                spread = hi - lo;
                same = spread < 0.05f && std::fabs(wrap180(ref - 90.0f)) < 0.05f;
                return false;
            }
            return true;
        },
        60.0f);
    std::printf("  tru2 t02: requested %d at %u, %zu ships, turned %d, all done %d, yaw spread %.3f, star base kept %d (%zu)\n",
                requested, req, movers.size(), turned, done, static_cast<double>(spread), still_kept, still.size());
    CHECK(requested && movers.size() >= 2 && turned && done && same && still_kept);
}

// #1880: PlayerWrapper.Retreat's hook on a running battle: the coordinator's check (slot 9: space 0x5334e0, land 0x5354d0)
// is the answer, then the request 0x340920, which leaves the local player alone. Players: 0 local defender, 1 attacker.
struct RetreatHook {
    TacticalBattle* running = nullptr;
    lua::ObjectBridge bridge;
    lua::ScriptHooks hooks;

    explicit RetreatHook(SimHost& host) {
        BattleScriptHookSource source;
        source.battle = [this] { return running; };
        source.host = &host;
        wire_battle_script_hooks(BattleVm::Story, std::move(source), {bridge, hooks});
    }
    int32_t operator()(int32_t player) const { return hooks.request_retreat(player); }
};

void test_script_retreat_space() {
    g_temp_prefix = "alamo_sim_trl2_tests_script_retreat";
    auto d = make_data();
    bool early = false, checked = false;
    space_battle(
        *d, 3000,
        [&](TacticalBattle& b, TacticalMode&, SimHost& host) {
            RetreatHook retreat(host);
            CHECK(retreat(1) == -1);  // no battle: no coordinator
            retreat.running = &b;
            if (b.retreat_block(1) == 2) {  // Space_Retreat_Allowed_Countdown_Seconds still runs
                CHECK(retreat(1) == 0 && b.retreating_player() == -1);
                early = true;
                return true;
            }
            CHECK(retreat(2) == 0 && b.retreating_player() == -1);  // not a side of the battle
            b.set_retreat_off(1, true);                             // DISABLE_RETREAT
            CHECK(retreat(1) == 0 && b.retreating_player() == -1);
            b.set_retreat_off(1, false);
            CHECK(retreat(0) == 1 && b.retreating_player() == -1);  // the local player: true, no retreat
            CHECK(retreat(1) == 1 && b.retreating_player() == 1);
            CHECK(retreat(1) == 1 && b.retreating_player() == 1);  // its own retreat runs: still true
            CHECK(retreat(0) == 0 && b.retreating_player() == 1);  // another player's retreat runs
            checked = true;
            return false;
        },
        60.0f);
    CHECK(early && checked);
}

// The land attacker's retreat starts, but not in a skirmish and not for a faction that is not Is_Playable.
void test_script_retreat_land() {
    g_temp_prefix = "alamo_sim_trl2_tests_script_retreat_land";
    struct Case {
        bool skirmish, playable;
        int32_t answer;
    };
    for (const Case c : {Case{false, true, 1}, Case{true, true, 0}, Case{false, false, 0}}) {
        auto d = make_data({.landing = true}, {.constants_extra = " <Land_Retreat_Allowed_Countdown_Seconds>1.0</Land_Retreat_Allowed_Countdown_Seconds>\n"});
        d->rules.factions[d->rules.find_faction("Underworld")].is_playable = c.playable;
        bool checked = false;
        land_battle(
            *d, 3000,
            [&](TacticalBattle& b, TacticalMode&, SimHost& host) {
                if (b.retreat_block(1) != 0) return true;
                RetreatHook retreat(host);
                retreat.running = &b;
                CHECK(retreat(1) == c.answer && b.retreating_player() == (c.answer ? 1 : -1));
                checked = true;
                return false;
            },
            c.skirmish);
        CHECK(checked);
    }
}

// ---- #88 ----
// TRL2_A_RE_ANSWERS Q4.2 [H]: the retreat start turn goes to a squadron too (TEAM_LOCOMOTOR forwards it to its members);
// a fighter takes it only in Dead_Stop 0x1F, as its stored orientation (yaw = the retreat heading, 90 here). Player 0 has a
// TIE squadron; two of its three members are put in Dead_Stop (retail's writer of 0x1F is untraced) just before the request.
void test_retreat_heading_fighters() {
    g_temp_prefix = "alamo_sim_trl2_tests_fighters";
    auto d = make_data({.fighters = true});
    const uint32_t squad_t = type_of(*d, "S10_TIE_Squadron");
    namespace mv = tactical::movement;
    std::vector<objects::ObjectId> fighters;
    std::vector<float> other0;
    bool requested = false, stored_ok = false, other_kept = false;
    space_battle(
        *d, 3000,
        [&](TacticalBattle& b, TacticalMode& tm, SimHost&) {
            if (b.retreat_block(0) != 0) return true;
            objects::ObjectStore& st = tm.primary();
            for (const objects::ObjectHandle h : st.owned_by(0))
                if (st.alive(h) && b.movement().has_unit(st.id(h)) && b.movement().view(st.id(h)).locomotor == mv::LocomotorKind::Fighter)
                    fighters.push_back(st.id(h));
            std::sort(fighters.begin(), fighters.end());
            if (fighters.size() < 3) return false;
            mv::MovementSystem& m = alamo::sim::TacticalBattleTestAccess::movement(b);
            CHECK(m.fighter_dead_stop(fighters[0]) && m.fighter_dead_stop(fighters[1]));
            // Dead_Stop stores the current orientation: it must not already be the heading, or the check below proves nothing
            for (size_t i = 0; i < 2; ++i) CHECK(std::fabs(wrap180(b.movement().fighter_state(fighters[i])->stored.yaw - 90.0f)) > 5.0f);
            for (size_t i = 2; i < fighters.size(); ++i) other0.push_back(b.movement().fighter_state(fighters[i])->stored.yaw);
            requested = b.request_retreat(0);
            stored_ok = true;
            for (size_t i = 0; i < 2; ++i) {
                const mv::FighterState* fs = b.movement().fighter_state(fighters[i]);
                stored_ok = stored_ok && fs && std::fabs(wrap180(fs->stored.yaw - 90.0f)) < 0.05f && fs->stored.pitch == 0.0f &&
                            fs->stored.roll == 0.0f;
            }
            other_kept = true;
            for (size_t i = 2; i < fighters.size(); ++i)
                other_kept = other_kept && b.movement().fighter_state(fighters[i])->stored.yaw == other0[i - 2];
            return false;
        },
        60.0f, {{0, 1, squad_t}});
    std::printf("  #88: %zu fighters, requested %d, Dead_Stop members took the heading %d, the other kept its own %d\n",
                fighters.size(), requested, stored_ok, other_kept);
    CHECK(fighters.size() == 3 && requested && stored_ok && other_kept);
}

// ---- trl2 t04 ----
void test_retreat_cancel() {
    g_temp_prefix = "alamo_sim_trl2_tests_cancel";
    auto d = make_data();
    std::vector<objects::ObjectId> movers, still;
    std::vector<float> yaw_at_cancel;
    int phase = 0;
    uint32_t mark = 0;
    bool cancel_ok = false, record_ok = false, record_kept = false, frozen = true, rerequest = false, auto_ok = false;
    size_t record_units = 0;
    space_battle(
        *d, 3000,
        [&](TacticalBattle& b, TacticalMode& tm, SimHost&) {
            if (phase == 0) {
                if (b.retreat_block(0) != 0) return true;
                own_units(b, tm, movers, still);
                if (!b.request_retreat(0)) return false;
                phase = 1;
                mark = b.frame();
                return true;
            }
            if (phase == 1) {
                if (b.frame() < mark + 10) return true;
                cancel_ok = b.retreat_cancellable(0) && !b.retreat_cancellable(1) && b.cancel_retreat(0, true) &&
                            b.retreating_player() < 0 && b.retreat_block(0) == 0;
                const auto recs = b.records().retreat_cancels();
                record_ok = recs.size() == 1 && recs[0].player == 0 && recs[0].by_player;
                record_units = recs.empty() ? 0 : recs[0].units.size();
                for (const objects::ObjectId id : movers) yaw_at_cancel.push_back(b.movement().view(id).yaw);
                phase = 2;
                mark = b.frame();
                return true;
            }
            if (phase == 2) {
                if (b.frame() == mark + 1) {  // a cancel between ticks is still reported after the next tick (audio host read)
                    const auto kept = b.records().retreat_cancels();
                    record_kept = kept.size() == 1 && kept[0].by_player;
                }
                for (size_t i = 0; i < movers.size(); ++i) {
                    const tactical::movement::UnitView v = b.movement().view(movers[i]);
                    if (v.yaw != yaw_at_cancel[i] || v.has_goal) frozen = false;
                }
                if (b.frame() < mark + 30) return true;
                rerequest = b.request_retreat(0);
                b.set_retreat_off(0, true);  // the story's DISABLE_RETREAT: the retreat check turns non-zero
                phase = 3;
                return rerequest;
            }
            const auto recs = b.records().retreat_cancels();
            auto_ok = b.retreating_player() < 0 && recs.size() == 1 && recs[0].player == 0 && !recs[0].by_player;
            return false;
        },
        60.0f);
    std::printf("  trl2 t04: cancel %d, record %d (%zu units), ships stopped %d, new request %d, automatic cancel %d\n", cancel_ok,
                record_ok, record_units, frozen, rerequest, auto_ok);
    CHECK(cancel_ok && record_ok && record_kept && record_units == movers.size() && frozen && rerequest && auto_ok);
}

// ---- trl2 t01 ----
// T_Ion: a ground structure with Is_Special_Weapon_In_Space (SPECIAL_WEAPON in space, index 0); T_Other: one without;
// T_Backdrop: a DUMMY_SPECIAL_WEAPON_SOURCE prop.
std::string ion_patch(std::string t) {
    const size_t end = t.find("</S10>");
    if (end != std::string::npos)
        t.insert(end, " <GroundStructure Name=\"T_Ion\"><Tactical_Health>500</Tactical_Health><Is_Special_Weapon_In_Space>Yes</Is_Special_Weapon_In_Space>"
                      "<Special_Weapon_Index>0</Special_Weapon_Index><SpaceBehavior>SPECIAL_WEAPON</SpaceBehavior>"
                      "<Space_Victory_Relevant>No</Space_Victory_Relevant></GroundStructure>\n"
                      " <GroundStructure Name=\"T_Other\"><Tactical_Health>500</Tactical_Health></GroundStructure>\n"
                      " <SpaceProp Name=\"T_Backdrop\"><SpaceBehavior>DUMMY_SPECIAL_WEAPON_SOURCE</SpaceBehavior></SpaceProp>\n");
    return t;
}

// TRL2_A_RE_ANSWERS Q1: in a campaign space battle the planet owner (player 0) gets one T_Ion object (two cannons of the
// same Special_Weapon_Index register once) at the backdrop prop, registered as a special weapon; T_Other gives nothing.
// #487 [H]: the duplicate adds 1 to the weapon's counter (2), and the weapon is ready at once (the pack constructor).
// ledger: verifies GameObjectType.Is_Special_Weapon_In_Space
void test_ground_special_weapon() {
    g_temp_prefix = "alamo_sim_trl2_tests_ion";
    auto d = make_data({}, {.types = ion_patch});
    const uint32_t ion = type_of(*d, "T_Ion"), other = type_of(*d, "T_Other"), bd = type_of(*d, "T_Backdrop");
    int ions = 0, others = 0;
    bool owner_ok = true, at_backdrop = true, registered = false, seen = false;
    uint32_t count = 0;
    float readiness = -1.0f;
    space_battle(
        *d, 300,
        [&](TacticalBattle& b, TacticalMode& tm, SimHost&) {
            if (b.frame() != 1) return b.frame() < 1;
            seen = true;
            const objects::ObjectStore& st = tm.primary();
            Vec3 src{};
            for (const objects::ObjectHandle h : st.all_objects())
                if (st.alive(h) && static_cast<uint32_t>(st.type(h)) == bd) src = st.position(h);
            for (const objects::ObjectHandle h : st.all_objects()) {
                if (!st.alive(h)) continue;
                const uint32_t t = static_cast<uint32_t>(st.type(h));
                if (t == other) ++others;
                if (t != ion) continue;
                ++ions;
                owner_ok = owner_ok && st.owner(h) == 0;
                at_backdrop = at_backdrop && st.position(h).x == src.x && st.position(h).y == src.y;
                registered = registered || b.special_weapons().has(st.id(h));
                count = b.special_weapons().recharge_counter(st.id(h));
                readiness = b.special_weapons().readiness(st.id(h), static_cast<uint32_t>(b.frame()));
            }
            return false;
        },
        10.0f, {{0, 1, ion}, {0, 1, ion}, {0, 1, other}}, "T_Backdrop");
    std::printf("  trl2 t01: %d special weapon object(s) (owner 0: %d, at the source: %d, registered: %d, counter %u, readiness %.2f), "
                "%d other structure(s)\n",
                ions, owner_ok, at_backdrop, registered, count, readiness, others);
    CHECK(seen && ions == 1 && owner_ok && at_backdrop && registered && others == 0);
    CHECK(count == 2 && readiness == 1.0f);  // #487
}

// #725 (0x293d60 from the skirmish start [H]): a skirmish space map gives each slot player of a faction with
// Standalone_Space_Maps_Special_Weapon_A / _B that type at the DUMMY_SPECIAL_WEAPON_SOURCE object, registered as a special
// weapon, when its Special_Weapon_Index >= 0 (Empire: A = T_Ion; B = T_Other, no index: nothing). Other factions get none.
// ledger: verifies Faction.Standalone_Space_Maps_Special_Weapon_A
// ledger: verifies Faction.Standalone_Space_Maps_Special_Weapon_B
std::string standalone_weapon_factions(std::string f) {
    const std::string at = "<Faction Name=\"Empire\">";
    const size_t i = f.find(at);
    if (i != std::string::npos)
        f.insert(i + at.size(), "<Standalone_Space_Maps_Special_Weapon_A> T_Ion </Standalone_Space_Maps_Special_Weapon_A>"
                                "<Standalone_Space_Maps_Special_Weapon_B>T_Other</Standalone_Space_Maps_Special_Weapon_B>");
    return f;
}

void test_standalone_space_weapons() {
    g_temp_prefix = "alamo_sim_trl2_tests_standalone";
    auto d = make_data({}, {.types = ion_patch, .factions = standalone_weapon_factions});
    const uint32_t ion = type_of(*d, "T_Ion"), other = type_of(*d, "T_Other"), bd = type_of(*d, "T_Backdrop");
    const uint32_t empire = d->rules.find_faction("Empire");
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d->types, js, cfg);
    galactic::GalacticSim* gs = host.start_galactic(d->rules, make_setup(*d, false));
    CHECK(gs != nullptr);
    if (!gs) return;
    CampaignBattleOptions opt;
    opt.battle.max_frames = 0;
    opt.battle.skirmish = true;
    opt.battle.skirmish_map = true;
    opt.battle.skirmish_slots = {{0, 0}, {1, 1}};
    CampaignBattles battles(host, d->crules, *d->catalog,
                            [](const std::string& name, terrain::MapData& m) {
                                if (name != "S10_Space_B") return false;
                                m = space_map();
                                terrain::ObjectPlacement bp;
                                bp.type_crc = name_crc("T_Backdrop");
                                bp.owner = 2;
                                bp.position[0] = -1500.0f;
                                bp.position[1] = 2500.0f;
                                m.objects.push_back(bp);
                                return true;
                            },
                            opt);
    CHECK(battles.attach(nullptr));
    galactic::BattleRequest r;
    r.info.kind = galactic::ConflictKind::Space;
    r.info.planet = 1;
    r.info.defender = 0;
    r.info.attacker = 1;
    r.info.map = r.map = "S10_Space_B";
    CHECK(battles.start_map_battle(std::move(r)));
    int want = 0, ions = 0, others = 0;
    bool owner_ok = true, at_backdrop = true, registered = true, seen = false;
    for (int32_t p : {0, 1})
        if (gs->players()[static_cast<size_t>(p)].faction == empire) ++want;
    for (uint64_t t = 0; t < 60 && !seen; ++t) {
        host.tick_once();
        const TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm || b->frame() < 1) continue;
        seen = true;
        const objects::ObjectStore& st = tm->primary();
        Vec3 src{};
        for (const objects::ObjectHandle h : st.all_objects())
            if (st.alive(h) && static_cast<uint32_t>(st.type(h)) == bd) src = st.position(h);
        for (const objects::ObjectHandle h : st.all_objects()) {
            if (!st.alive(h)) continue;
            const uint32_t ty = static_cast<uint32_t>(st.type(h));
            if (ty == other) ++others;
            if (ty != ion) continue;
            ++ions;
            const int32_t o = st.owner(h);
            owner_ok = owner_ok && o >= 0 && gs->players()[static_cast<size_t>(o)].faction == empire;
            at_backdrop = at_backdrop && st.position(h).x == src.x && st.position(h).y == src.y;
            registered = registered && b->special_weapons().has(st.id(h));
        }
    }
    std::printf("  #725 standalone space weapons: %d (want %d; Empire owners %d, at the source %d, registered %d), %d B (no index)\n",
                ions, want, owner_ok, at_backdrop, registered, others);
    CHECK(seen && want >= 1 && ions == want && owner_ok && at_backdrop && registered && others == 0);
}

// #87 (SpaceRetreatCoordinatorClass post-retreat, vf11 0x5335f0 [H]): when the planet owner's space retreat ends, every
// remaining object of that player dies except the retreated ones, those inside a retreated flagship and fleet objects, so
// its ground special weapon (no fleet, never retreats) dies then. Before the end it lives.
void test_ground_special_weapon_retreat() {
    g_temp_prefix = "alamo_sim_trl2_tests_ion_retreat";
    auto d = make_data({}, {.types = ion_patch});
    const uint32_t ion = type_of(*d, "T_Ion");
    bool requested = false, alive_at_request = false, alive_before_end = true, dead_at_end = false;
    objects::ObjectId weapon = objects::kNoObjectId;
    space_battle(
        *d, 3000,
        [&](TacticalBattle& b, TacticalMode& tm, SimHost&) {
            objects::ObjectStore& st = tm.primary();
            if (!requested) {
                if (b.frame() < 1 || b.retreat_block(0) != 0) return true;
                for (const objects::ObjectHandle h : st.owned_by(0))
                    if (st.alive(h) && static_cast<uint32_t>(st.type(h)) == ion) weapon = st.id(h);
                alive_at_request = weapon != objects::kNoObjectId;
                requested = b.request_retreat(0);
                return requested;
            }
            const objects::ObjectHandle wh = st.find(weapon);
            const bool alive = st.alive(wh) && !st.dying(wh);
            if (!b.retreat_completed()) {
                alive_before_end = alive_before_end && alive;
                return !b.finished();
            }
            dead_at_end = !alive;
            return false;
        },
        1.0f, {{0, 1, ion}}, "T_Backdrop");
    std::printf("  #87: requested %d, weapon at the request %d, alive until the retreat end %d, dead at the end %d\n", requested,
                alive_at_request, alive_before_end, dead_at_end);
    CHECK(requested && alive_at_request && alive_before_end && dead_at_end);
}

// ---- space ----
// S10_Star_Base_1 names T_SD_Boom (a PARTICLE) as its Retreat_Self_Destruct_Explosion.
std::string self_destruct_patch(std::string t) {
    const std::string at = "<StarBase Name=\"S10_Star_Base_1\">";
    if (const size_t p = t.find(at); p != std::string::npos)
        t.insert(p + at.size(), "<Retreat_Self_Destruct_Explosion>T_SD_Boom</Retreat_Self_Destruct_Explosion>");
    const size_t end = t.find("</S10>");
    if (end != std::string::npos) t.insert(end, " <SpaceProp Name=\"T_SD_Boom\"><Behavior>PARTICLE</Behavior></SpaceProp>\n");
    return t;
}

// TRU1_C_RE §2.4: past cinematic counter 180 the retreating player's star base spawns its Retreat_Self_Destruct_Explosion
// (owned by that player) and dies.
// ledger: verifies GameObjectType.Retreat_Self_Destruct_Explosion
void test_starbase_self_destruct() {
    g_temp_prefix = "alamo_sim_trl2_tests_self_destruct";
    auto d = make_data({}, {.types = self_destruct_patch});
    const uint32_t boom_t = type_of(*d, "T_SD_Boom"), base_t = type_of(*d, "S10_Star_Base_1");
    bool requested = false, flight = false, boom = false, boom_owner_ok = false, base_died = false;
    objects::ObjectId base = objects::kNoObjectId;
    space_battle(
        *d, 3000,
        [&](TacticalBattle& b, TacticalMode& tm, SimHost&) {
            objects::ObjectStore& st = tm.primary();
            if (!requested) {
                if (b.retreat_block(0) != 0) return true;
                for (const objects::ObjectHandle h : st.owned_by(0))
                    if (st.alive(h) && static_cast<uint32_t>(st.type(h)) == base_t) base = st.id(h);
                requested = b.request_retreat(0);
                return requested;
            }
            flight = flight || b.retreat_flight_state() != 0;
            for (const objects::ObjectHandle h : st.all_objects())
                if (st.exists(h) && static_cast<uint32_t>(st.type(h)) == boom_t) {
                    boom = true;
                    boom_owner_ok = st.owner(h) == 0;
                }
            const objects::ObjectHandle bh = st.find(base);
            base_died = base_died || !st.alive(bh) || st.dying(bh);
            return !(boom && base_died);
        },
        1.0f);
    std::printf("  trl2 t05 space: requested %d, flight %d, explosion %d (owner 0: %d), star base died %d\n", requested, flight, boom,
                boom_owner_ok, base_died);
    CHECK(requested && flight && boom && boom_owner_ok && base_died);
}

// ---- trl2 t05 ----
// The landing data plus T_Bunker, a structure (no locomotor), and T_RP, a structure with Reinforcement_Enabling_Radius.
std::string bunker_patch(std::string t) {
    const size_t end = t.find("</S10>");
    if (end != std::string::npos)
        t.insert(end, " <GroundStructure Name=\"T_Bunker\"><Tactical_Health>500</Tactical_Health><CategoryMask>Structure</CategoryMask>"
                      "<Victory_Relevant>No</Victory_Relevant></GroundStructure>\n"
                      " <GroundStructure Name=\"T_RP\"><Tactical_Health>500</Tactical_Health><CategoryMask>Structure</CategoryMask>"
                      "<Victory_Relevant>No</Victory_Relevant><Reinforcement_Enabling_Radius>250.0</Reinforcement_Enabling_Radius>"
                      "</GroundStructure>\n");
    return t;
}

struct RetreatEndRun {
    bool adopted = false, requested = false, completed = false;
    int lander_left = 0, troopers_left = 0, bunker_dead = 0, lander_dead = 0, troopers_dead = 0;
    bool late_spawned = false, late_left = false, saved = false;  // #84
};

// Battle state save / load in place while the land retreat list is held: the state hash must survive.
bool retreat_state_round_trip(TacticalBattle& b) {
    StateHasher h0;
    b.hash(h0);
    ByteWriter w;
    b.write_part(TacticalBattle::SavePart::State, w);
    ByteReader r(w.bytes());
    if (!b.read_part(TacticalBattle::SavePart::State, r)) return false;
    b.finalize_load();  // #952: as SimHost::load's finalize step after the chunks
    StateHasher h1;
    b.hash(h1);
    return h0.digest() == h1.digest();
}

// Player 1 (the attacker) gets a bunker and a transport (and with `rp` a reinforcement point), then retreats. With `late`
// (#84) a trooper is script-spawned on the tick after the request, during the countdown.
RetreatEndRun run_retreat_end(Data& d, bool rp, bool late = false) {
    RetreatEndRun out;
    const uint32_t bunker_t = type_of(d, "T_Bunker"), lander_t = type_of(d, "S10_Lander"), trooper_t = type_of(d, "S10_Trooper"),
                   rp_t = type_of(d, "T_RP");
    std::vector<TacticalBattle::RemovalRecord> removals;
    uint32_t request_frame = 0;
    objects::ObjectHandle late_h{};
    land_battle(
        d, 4000,
        [&](TacticalBattle& b, TacticalMode& tm, SimHost&) {
            namespace mv = alamo::tactical::movement;
            const auto spawn_h = [&](uint32_t type, int32_t cx) {
                objects::SpawnParams sp;
                sp.type = static_cast<objects::TypeIndex>(type);
                sp.owner = 1;
                const mv::V2 c = mv::cell_center(cx, 50);
                sp.position = Vec3{c.x, c.y, 0.0f};
                sp.facing = Vec3{1.0f, 0.0f, 0.0f};
                return b.script_spawn(tm, sp);
            };
            if (b.frame() == 1) {  // script spawns (real battle units)
                objects::ObjectStore& st = tm.primary();
                const auto spawn = [&](uint32_t type, int32_t cx) {
                    const objects::ObjectHandle h = spawn_h(type, cx);
                    return st.alive(h) && b.combat().has_unit(st.id(h));
                };
                out.adopted = spawn(bunker_t, 50) && spawn(lander_t, 54) && (!rp || spawn(rp_t, 46));
            }
            if (!out.requested && out.adopted && b.retreat_block(1) == 0) {
                out.requested = b.request_retreat(1);
                request_frame = b.frame();
            }
            if (late && out.requested && !out.late_spawned && b.frame() == request_frame + 1 && b.retreating_player() == 1) {
                objects::ObjectStore& st = tm.primary();
                late_h = spawn_h(trooper_t, 58);  // made during the countdown: not on the retreat list
                out.late_spawned = st.alive(late_h) && b.combat().has_unit(st.id(late_h));
                out.saved = retreat_state_round_trip(b);
            }
            if (out.requested && !out.completed && b.retreating_player() < 0) {  // the retreat completed this tick
                out.completed = true;
                objects::ObjectStore& st = tm.primary();
                out.late_left = late && st.alive(late_h) && !st.dying(late_h);
                for (const objects::ObjectHandle h : st.owned_by(1)) {
                    if (!st.alive(h) || st.dying(h)) continue;
                    if (static_cast<uint32_t>(st.type(h)) == lander_t) ++out.lander_left;
                    if (static_cast<uint32_t>(st.type(h)) == trooper_t) ++out.troopers_left;
                }
            }
            removals.assign(b.removals().begin(), b.removals().end());
            return true;
        },
        false, nullptr);
    for (const TacticalBattle::RemovalRecord& r : removals) {
        if (r.owner != 1 || r.survived) continue;
        if (r.object_type == bunker_t) ++out.bunker_dead;
        if (r.object_type == lander_t) ++out.lander_dead;
        if (r.object_type == trooper_t) ++out.troopers_dead;
    }
    return out;
}

// TRL2_A_RE_ANSWERS Q3 (land vf11 0x535900): the bunker always dies, the transport is always kept; the troopers (listed:
// a locomotor) are kept only while player 1 holds a Reinforcement_Enabling_Radius object, else they die too.
// ledger: verifies GameObjectType.Reinforcement_Enabling_Radius
void test_land_retreat_end() {
    g_temp_prefix = "alamo_sim_trl2_tests_retreat_end";
    auto d = make_data({.landing = true}, {.types = bunker_patch, .constants_extra = " <Land_Retreat_Allowed_Countdown_Seconds>1.0</Land_Retreat_Allowed_Countdown_Seconds>\n"});
    for (const bool rp : {true, false}) {
        const RetreatEndRun r = run_retreat_end(*d, rp);
        std::printf("  trl2 t05 (reinforcement point %d): adopted %d, requested %d, completed %d; bunker died %d, lander left %d / "
                    "died %d, troopers left %d / died %d\n",
                    rp, r.adopted, r.requested, r.completed, r.bunker_dead, r.lander_left, r.lander_dead, r.troopers_left, r.troopers_dead);
        CHECK(r.adopted && r.requested && r.completed && r.bunker_dead == 1 && r.lander_left == 1 && r.lander_dead == 0);
        if (rp) CHECK(r.troopers_left > 0 && r.troopers_dead == 0);
        else CHECK(r.troopers_left == 0 && r.troopers_dead > 0);
    }
    // #84 (TRL2_A_RE_ANSWERS Q3, vf8 0x534d90 [H]): the list is taken at the request, so a trooper script-spawned during the
    // countdown is not on it and dies at completion even with a held reinforcement point, while the listed troopers
    // retreat. A state save / load during the countdown keeps the list.
    const RetreatEndRun late = run_retreat_end(*d, true, true);
    std::printf("  #84 late spawn: spawned %d, saved %d, completed %d; late unit left %d, troopers left %d / died %d\n",
                late.late_spawned, late.saved, late.completed, late.late_left, late.troopers_left, late.troopers_dead);
    CHECK(late.late_spawned && late.saved && late.completed);
    CHECK(!late.late_left && late.troopers_dead == 1 && late.troopers_left > 0);
    CHECK(late.bunker_dead == 1 && late.lander_left == 1);
}

// ---- #685 row 1 ----
// The bunker data plus T_Hold / T_Hold_B (structures with Can_Contain_Heroes_During_Ground_Battle).
std::string holder_patch(std::string t) {
    t = bunker_patch(std::move(t));
    const size_t end = t.find("</S10>");
    if (end != std::string::npos)
        t.insert(end, " <GroundStructure Name=\"T_Hold\"><Tactical_Health>500</Tactical_Health><CategoryMask>Structure</CategoryMask>"
                      "<Victory_Relevant>No</Victory_Relevant><Can_Contain_Heroes_During_Ground_Battle>Yes</Can_Contain_Heroes_During_Ground_Battle>"
                      "</GroundStructure>\n"
                      " <GroundStructure Name=\"T_Hold_B\"><Variant_Of_Existing_Type>T_Hold</Variant_Of_Existing_Type></GroundStructure>\n");
    return t;
}

// #685 row 1 (0x2a00b0 [H], the #685 RE comments): the arrival puts a Stay_In_Transport_During_Ground_Battle unit into the
// friendly Can_Contain_Heroes_During_Ground_Battle structure with the highest health. Player 1 gets a bunker (no flag, the
// healthiest), T_Hold and T_Hold_B; T_Hold is damaged, so T_Hold_B is the pick, until T_Hold_B drops below it; the
// enemy's holder is never player 1's pick; before the spawns there is none.
// ledger: verifies GameObjectType.Can_Contain_Heroes_During_Ground_Battle
void test_hero_holder() {
    g_temp_prefix = "alamo_sim_trl2_tests_hero_holder";
    auto d = make_data({.landing = true}, {.types = holder_patch});
    const uint32_t bunker_t = type_of(*d, "T_Bunker"), hold_t = type_of(*d, "T_Hold"), hold_b_t = type_of(*d, "T_Hold_B");
    bool ran = false;
    objects::ObjectId none_before = 1, pick = objects::kNoObjectId, want = objects::kNoObjectId, enemy_pick = 1;
    land_battle(
        *d, 40,
        [&](TacticalBattle& b, TacticalMode& tm, SimHost&) {
            if (b.frame() != 1 || ran) return true;
            ran = true;
            namespace mv = alamo::tactical::movement;
            objects::ObjectStore& st = tm.primary();
            none_before = b.hero_holder(tm, 1);
            const auto spawn = [&](uint32_t type, int32_t cx, int32_t owner) {
                objects::SpawnParams sp;
                sp.type = static_cast<objects::TypeIndex>(type);
                sp.owner = owner;
                const mv::V2 c = mv::cell_center(cx, 50);
                sp.position = Vec3{c.x, c.y, 0.0f};
                sp.facing = Vec3{1.0f, 0.0f, 0.0f};
                return b.script_spawn(tm, sp);
            };
            const objects::ObjectHandle bunker = spawn(bunker_t, 40, 1), a = spawn(hold_t, 46, 1), bh = spawn(hold_b_t, 52, 1);
            spawn(hold_t, 58, 0);  // the enemy's, at full health
            if (!st.alive(bunker) || !st.alive(a) || !st.alive(bh)) return false;
            st.set_health(bunker, st.health(bunker) * 4.0f);
            st.set_health(a, st.health(a) * 0.5f);
            want = st.id(bh);
            pick = b.hero_holder(tm, 1);
            enemy_pick = b.hero_holder(tm, 0);
            st.set_health(bh, st.health(a) * 0.5f);  // now T_Hold has the most
            if (b.hero_holder(tm, 1) != st.id(a)) pick = objects::kNoObjectId;
            return false;
        },
        false, nullptr);
    std::printf("  #685 row 1: ran %d, none before %d, pick %u (want %u), enemy pick set %d\n", ran,
                none_before == objects::kNoObjectId, static_cast<unsigned>(pick), static_cast<unsigned>(want),
                enemy_pick != objects::kNoObjectId);
    CHECK(ran && none_before == objects::kNoObjectId);
    CHECK(pick != objects::kNoObjectId && pick == want);
    CHECK(enemy_pick != objects::kNoObjectId && enemy_pick != want);
}

// ---- trl2 t02 ----
// S10_Squad (4 S10_Trooper) at Population_Value 2: each trooper's share is 0.5.
std::string pop2_patch(std::string t) {
    const std::string at = "<GroundCompany Name=\"S10_Squad\">";
    if (const size_t p = t.find(at); p != std::string::npos) {
        const std::string pv = "<Population_Value>1</Population_Value>";
        if (const size_t q = t.find(pv, p); q != std::string::npos) t.replace(q, pv.size(), "<Population_Value>2</Population_Value>");
    }
    return t;
}

struct PopRun {
    bool dropped = false;
    float before = -1.0f;      // player 1's used at the drop order
    float in_flight = -1.0f;   // while the landing is in flight, after its first member is out
    float landed = -1.0f;      // after the unload finished, all four troopers alive
    float two_dead = -1.0f;    // two troopers killed
    float all_dead = -1.0f;    // every trooper killed
    float defender = -1.0f;    // player 0's used at frame 1 (its start forces)
};

PopRun run_population(Data& d, bool skirmish) {
    PopRun out;
    std::vector<objects::ObjectId> troopers;
    objects::ObjectId max_before = 0;
    int phase = 0;
    uint32_t mark = 0;
    land_battle(
        d, 2000,
        [&](TacticalBattle& b, TacticalMode& tm, SimHost& host) {
            objects::ObjectStore& st = tm.primary();
            auto& cs = const_cast<tactical::combat::CombatSystem&>(b.combat());
            if (!out.dropped) {
                if (b.frame() != 1) return true;
                out.defender = b.population_used(0);
                for (const objects::ObjectHandle h : st.all_objects()) max_before = std::max(max_before, st.id(h));
                out.before = b.population_used(1);
                out.dropped = drop_reserve(b, tm, host);
                return out.dropped;
            }
            if (phase == 0) {  // in flight: once a member is out
                bool out_one = false;
                for (const objects::ObjectHandle h : st.owned_by(1))
                    out_one = out_one || (st.alive(h) && st.id(h) > max_before && cs.has_unit(st.id(h)));
                if (b.landings_in_flight(1) > 0 && out_one && out.in_flight < 0.0f) out.in_flight = b.population_used(1);
                if (b.landings_in_flight(1) == 0) {
                    out.landed = b.population_used(1);
                    for (const objects::ObjectHandle h : st.owned_by(1))
                        if (st.alive(h) && st.id(h) > max_before && cs.has_unit(st.id(h))) troopers.push_back(st.id(h));
                    if (troopers.size() >= 4) {
                        cs.kill_unit(troopers[0], objects::kNoObjectId, 0, b.frame());
                        cs.kill_unit(troopers[1], objects::kNoObjectId, 0, b.frame());
                    }
                    phase = 1;
                    mark = b.frame();
                }
                return b.frame() < 1500;
            }
            if (phase == 1) {
                if (b.frame() < mark + 3) return true;
                out.two_dead = b.population_used(1);
                for (size_t i = 2; i < troopers.size(); ++i) cs.kill_unit(troopers[i], objects::kNoObjectId, 0, b.frame());
                phase = 2;
                mark = b.frame();
                return true;
            }
            if (b.frame() < mark + 3) return true;
            out.all_dead = b.population_used(1);
            return false;
        },
        skirmish);
    return out;
}

// ledger: verifies GameObjectType.Population_Value
void test_land_population() {
    g_temp_prefix = "alamo_sim_trl2_tests_pop";
    auto d = make_data({.landing = true}, {.types = pop2_patch});
    const PopRun c = run_population(*d, false);
    std::printf("  trl2 t02 campaign: defender %.2f, attacker before %.2f, in flight %.2f, landed %.2f, two dead %.2f, all dead "
                "%.2f\n",
                static_cast<double>(c.defender), static_cast<double>(c.before), static_cast<double>(c.in_flight),
                static_cast<double>(c.landed), static_cast<double>(c.two_dead), static_cast<double>(c.all_dead));
    CHECK(c.dropped);
    // Campaign start forces count (TRL2_A_RE_ANSWERS Q2, 0x2a00b0): the defender's start squad (pop 2) is in its list.
    CHECK(c.defender == 2.0f);
    // The landing holds the whole company (2) while it unloads; the troopers out so far add nothing yet.
    CHECK(c.in_flight == c.before + 2.0f);
    CHECK(c.landed == c.before + 2.0f);
    // Two of four troopers at 0.5 each: 1.0 (the old whole-company rule kept 2 while one member lived).
    CHECK(c.two_dead == c.before + 1.0f);
    CHECK(c.all_dead == c.before);
    const PopRun s = run_population(*d, true);
    std::printf("  trl2 t02 skirmish: defender %.2f, attacker before %.2f, landed %.2f, two dead %.2f\n",
                static_cast<double>(s.defender), static_cast<double>(s.before), static_cast<double>(s.landed),
                static_cast<double>(s.two_dead));
    // Skirmish start forces never count: nothing of player 0 (all start force) and nothing before the drop.
    CHECK(s.dropped && s.defender == 0.0f && s.before == 0.0f);
    CHECK(s.landed == 2.0f && s.two_dead == 1.0f);
}

// #86: pop2_patch, and S10_Squad's four members become two S10_Troopers, an S10_Sitter (Stay_In_Transport_During_Ground_Battle)
// and an S10_Hero (Unique_Ground_Unit S10_HeroWalker), each a trooper copy.
std::string start_exclusions_patch(std::string t) {
    t = pop2_patch(std::move(t));
    const std::string units = "<Company_Units>S10_Trooper, S10_Trooper, S10_Trooper, S10_Trooper</Company_Units>";
    if (const size_t p = t.find(units); p != std::string::npos)
        t.replace(p, units.size(), "<Company_Units>S10_Trooper, S10_Trooper, S10_Sitter, S10_Hero</Company_Units>");
    const std::string at = "<GroundInfantry Name=\"S10_Trooper\">";
    const size_t a = t.find(at), e = a == std::string::npos ? a : t.find("</GroundInfantry>", a);
    const size_t end = t.find("</S10>");
    if (a == std::string::npos || e == std::string::npos || end == std::string::npos) return t;
    const std::string body = t.substr(a + at.size(), e - (a + at.size()));
    const auto copy = [&](const char* name, const std::string& extra) {
        return std::string(" <GroundInfantry Name=\"") + name + "\">" + extra + body + "</GroundInfantry>\n";
    };
    t.insert(end, copy("S10_Sitter", "<Stay_In_Transport_During_Ground_Battle>Yes</Stay_In_Transport_During_Ground_Battle>") +
                      copy("S10_Hero", "<Unique_Ground_Unit>S10_HeroWalker</Unique_Ground_Unit>") + copy("S10_HeroWalker", ""));
    return t;
}

// #86 (TRL2_A_RE_ANSWERS Q2.2 [H]): 0x2a00b0 does not register the start-force contents its Unique_Ground_Unit and
// Stay_In_Transport_During_Ground_Battle branches take. The defender's start squad (Population_Value 2, four members at 0.5)
// counts its two troopers only: 1.0 (2.0 with both counted, 1.5 with either rule missing).
// ledger: verifies GameObjectType.Stay_In_Transport_During_Ground_Battle
void test_land_population_exclusions() {
    g_temp_prefix = "alamo_sim_trl2_tests_pop_excl";
    auto d = make_data({.landing = true}, {.types = start_exclusions_patch});
    const PopRun c = run_population(*d, false);
    std::printf("  #86 start exclusions: defender %.2f, attacker before %.2f (two troopers of four members at 0.5); reserve "
                "drop landed %.2f\n",
                static_cast<double>(c.defender), static_cast<double>(c.before), static_cast<double>(c.landed));
    CHECK(c.defender == 1.0f && c.before == 1.0f);  // both sides' start squads
    // the reserve drop (a reinforcement, not 0x2a00b0) still counts every member: the whole company, 2
    CHECK(c.dropped && c.landed == c.before + 2.0f);
}

void test_landing_timing() {
    ReinforcementLanding landing;
    landing.timed = true;
    landing.timer_start = 10;
    bool blocked = true;
    int scans = 0;
    int clips = 0;
    auto due = [&](uint32_t frame) {
        return landing.unload_due(frame, [] { return 3u; }, [&] {
            ++scans;
            return blocked;
        }, [&] {
            ++clips;
            landing.anim_start = frame;
            landing.anim_count = 100;
            landing.anim_rate = 1.0f;
        }, [] { return 2u; });
    };
    CHECK(!due(12));
    CHECK(scans == 0);
    CHECK(!due(13));
    CHECK(clips == 0);
    blocked = false;
    CHECK(!due(14));
    CHECK(!due(112));  // exactly 98% is still landing
    CHECK(!due(113));
    CHECK(!due(114));
    CHECK(due(115));
    CHECK(clips == 1);
    landing.finish(115);
    CHECK(!due(116));
    CHECK(landing.remove_frame == 115);
}

void test_arrival_timing() {
    ReinforcementArrival ship;
    ship.timer = ReinforcementArrival::kState5;
    int draws = 0, starts = 0;
    auto advance = [&](bool held) {
        return ship.advance(held, [&] {
            ++draws;
            return 3;
        }, [&] {
            ++starts;
        });
    };
    using Step = ReinforcementArrival::Step;
    CHECK(advance(true) == Step::Wait);
    CHECK(starts == 1 && draws == 0);
    CHECK(advance(true) == Step::Wait);
    CHECK(advance(true) == Step::Wait);
    CHECK(draws == 1 && ship.timer == 13);
    CHECK(advance(false) == Step::Move);
    CHECK(ship.timer == 14);
    ship.timer = 148;
    CHECK(advance(false) == Step::Move);
    CHECK(advance(false) == Step::Finish);
    CHECK(starts == 1 && draws == 1);

    ship = {};
    CHECK(advance(false) == Step::Move);
    CHECK(starts == 2 && draws == 1 && ship.timer == 1);
}

void test_reinforcement_placement() {
    const float mn[2]{0, 0}, mx[2]{10, 10};
    LandDropLayout layout;
    layout.ok = true;
    layout.slots = {{0, 0, 0}, {1, 10, 10}};
    auto clear = [](const LandDropSlot&) { return true; };
    CHECK(land_slots_valid(layout, true, mn, mx, 2, clear));
    CHECK(!land_slots_valid(layout, true, mn, mx, 1, clear));
    CHECK(!land_slots_valid(layout, true, mn, mx, 2, [](const LandDropSlot& slot) { return slot.x < 10; }));
    layout.slots.back().x = 11;
    CHECK(!land_slots_valid(layout, true, mn, mx, 2, clear));
    CHECK(land_slots_valid(layout, false, mn, mx, 2, clear));

    const tactical::Aabb bounds{{0, 0, 0}, {10, 10, 0}};
    CHECK(space_drop_inside(bounds, 10, 0));
    CHECK(!space_drop_inside(bounds, 11, 0));
    CHECK(!space_drop_inside(bounds, 0, -1));

    auto d = make_data();
    objects::IdCounter ids;
    objects::ObjectStore store(objects::ModeKind::Space, objects::StoreKind::Primary, d->types, &ids);
    store.create({.type = d->types.resolve_name("S10_Corvette"), .owner = 1});
    const auto prevented = [&](float x, bool hostile) {
        return space_drop_prevented(store, d->types.size(), 0, x, 0, [](objects::TypeIndex) { return 5.0f; },
                                    [hostile](int32_t, int32_t) { return hostile; });
    };
    BattleParticipant reserve;
    reserve.owner = 0;
    reserve.reserve = true;
    reserve.galactic_id = 7;
    const ReinforcementDrop drop{std::span{&reserve, 1}, 0, 7, 4, 0};
    bool fog = false, occupied = false;
    int sweeps = 0;
    auto space = [&] {
        return drop.space_valid(bounds, [&] { return prevented(4, false); }, [&] { return !fog; },
                                [&](const BattleParticipant&) {
                                    ++sweeps;
                                    return !occupied;
                                });
    };
    fog = true;
    CHECK(!space());
    CHECK(sweeps == 0);
    fog = false;
    occupied = true;
    CHECK(!space());
    occupied = false;
    CHECK(space());
    reserve.deployed = true;
    CHECK(!space());
    CHECK(sweeps == 2);
    reserve.deployed = false;

    layout.slots = {{0, 4, 0, 1, 1}};
    layout.half_x = layout.half_y = 1;
    bool blocked = false;
    std::vector<LandDropRadiusObject> zones;
    const auto land = [&] {
        return drop.land_clear(layout, 0, store.all_objects(), zones, true, [&](objects::ObjectHandle, DropBox& box) {
            box = {4, 0, 1, 1};
            return blocked;
        });
    };
    CHECK(!land());  // no enabling radius
    zones.push_back({4, 0, true, 10});
    CHECK(land());
    blocked = true;
    CHECK(!land());
    blocked = false;
    zones.push_back({4, 0, false, 0, 5});
    CHECK(!land());

    CHECK(prevented(4, true));
    CHECK(!prevented(5, true));
    CHECK(!prevented(4, false));
}

void test_reinforcement_gate() {
    using R = alamo::commands::RejectReason;
    BattleParticipant unit;
    unit.owner = 1;
    unit.reserve = true;
    unit.pop = 2.0f;
    ReinforcementGate gate;
    int reads = 0;
    auto capacity = [&] {
        ++reads;
        return ReinforcementCapacity{.used = 10.0f, .cap = 10.0f};
    };
    CHECK(gate.check(0, unit, capacity) == R::InvalidUnit);
    CHECK(unit.in_reserve());
    CHECK(unit.begin_deploy(false));
    CHECK(!unit.in_reserve());
    CHECK(!unit.begin_deploy(false));
    CHECK(unit.begin_deploy(true));  // the next unload step
    CHECK(gate.check(1, unit, capacity) == R::InvalidUnit);
    unit.deployed = false;
    gate.retreating = true;
    CHECK(gate.check(1, unit, capacity) == R::NotAllowed);
    gate.retreating = false;
    gate.disabled = true;
    CHECK(gate.check(1, unit, capacity) == R::NotAllowed);
    gate.disabled = false;
    gate.has_player = false;
    CHECK(gate.check(1, unit, capacity) == R::NotAllowed);
    gate.has_player = true;
    CHECK(reads == 0);
    CHECK(gate.check(1, unit, capacity) == R::QueueFull);
    unit.pop = 0.4f;
    CHECK(gate.check(1, unit, capacity) == R::None);
}

// ---- #1168: one room rule (0x2b03e0) and gate for every Reinforce issuer ----
// AI_GALACTIC_3 §3.3 [H]: room = (int)(pop + 0.5) <= cap - max(used, 0), `used` already rounded.
void test_reinforce_room() {
    CHECK(reinforce_room(2.4f, 8.0f, 10.0f));    // 2 <= 2 (the old raw sum 10.4 > 10 refused it)
    CHECK(!reinforce_room(2.5f, 8.0f, 10.0f));   // 3 > 2
    CHECK(reinforce_room(0.4f, 10.0f, 10.0f));   // rounds to 0: room at a full cap
    CHECK(!reinforce_room(1.0f, 10.0f, 10.0f));
    CHECK(reinforce_room(5.0f, -3.0f, 5.0f));    // a negative count is 0
    CHECK(reinforce_room(100.0f, 50.0f, -1.0f));  // no cap
}

// S10_Squad at Population_Value 6: player 1's start squad (6) and the fixture's Base_Population_Capacity (10) leave no room
// for its reserve squad (6).
std::string pop6_patch(std::string t) {
    const std::string at = "<GroundCompany Name=\"S10_Squad\">";
    if (const size_t p = t.find(at); p != std::string::npos) {
        const std::string pv = "<Population_Value>1</Population_Value>";
        if (const size_t q = t.find(pv, p); q != std::string::npos) t.replace(q, pv.size(), "<Population_Value>6</Population_Value>");
    }
    return t;
}

// F1 (TACTICAL_GAPS §4.2.2 item 5, ReinforceEvent Execute 0x403cb0 [H]): a land Reinforce through the command path is
// refused with the cap full (QueueFull: the HUD read too, so the pad is disabled and the cap line plays), nothing changes;
// once two of the start squad's four troopers are dead (used 3) there is room and the same drop goes through. The side keeps
// units, so the stand-in's empty-side deploy does not take the reserve.
void test_land_reinforce_cap() {
    g_temp_prefix = "alamo_sim_trl2_tests_cap";
    auto d = make_data({.landing = true}, {.types = pop6_patch});
    float cap = -2.0f, used_full = -1.0f, used_empty = -1.0f;
    commands::RejectReason block_full = commands::RejectReason::None, order_full = commands::RejectReason::None;
    commands::RejectReason block_empty = commands::RejectReason::InvalidUnit;
    size_t units_before = 0, units_after_refusal = 0, pool_after_refusal = 0;
    bool dropped = false;
    int phase = 0;
    uint32_t mark = 0;
    land_battle(*d, 1500, [&](TacticalBattle& b, TacticalMode& tm, SimHost& host) {
        auto& cs = const_cast<tactical::combat::CombatSystem&>(b.combat());
        if (phase == 0) {
            if (b.frame() != 1) return true;
            const auto pool = b.reserves(1);
            if (pool.empty()) return false;
            const objects::ObjectId key = pool[0].galactic_id;
            cap = b.population_cap(1);
            used_full = b.population_used(1);
            block_full = b.reinforce_block(1, key);
            units_before = b.units().size();
            if (b.fog()) alamo::sim::TacticalBattleTestAccess::fog(b)->reveal_all(1);
            // a valid drop point, so only the room can refuse it
            namespace mv = alamo::tactical::movement;
            for (int32_t cy = 6; cy < 58 && order_full == commands::RejectReason::None; cy += 2)
                for (int32_t cx = 6; cx < 58; cx += 2) {
                    const mv::V2 c = mv::cell_center(cx, cy);
                    if (!b.land_drop_valid(tm, 1, key, c.x, c.y, false, false)) continue;
                    order_full = b.order_reinforce(tm, 1, key, c.x, c.y, host.random().synced());
                    break;
                }
            units_after_refusal = b.units().size();
            pool_after_refusal = b.reserves(1).size();
            int killed = 0;
            for (const TacticalBattle::Unit& u : b.units())  // two of the start squad's troopers die
                if (killed < 2 && u.alive && b.participants()[u.participant].owner == 1) {
                    cs.kill_unit(u.id, objects::kNoObjectId, 0, b.frame());
                    ++killed;
                }
            phase = 1;
            mark = b.frame();
            return true;
        }
        if (b.frame() < mark + 3) return true;
        const auto pool = b.reserves(1);
        if (!pool.empty()) block_empty = b.reinforce_block(1, pool[0].galactic_id);
        used_empty = b.population_used(1);
        dropped = drop_reserve(b, tm, host);
        return false;
    });
    std::printf("  #1168 land cap: cap %.1f, used %.1f -> block %d order %d (units %zu -> %zu, pool %zu); two troopers dead: used "
                "%.1f, block %d, dropped %d\n",
                static_cast<double>(cap), static_cast<double>(used_full), static_cast<int>(block_full), static_cast<int>(order_full),
                units_before, units_after_refusal, pool_after_refusal, static_cast<double>(used_empty), static_cast<int>(block_empty),
                dropped ? 1 : 0);
    CHECK(cap == 10.0f && used_full == 6.0f);
    CHECK(block_full == commands::RejectReason::QueueFull && order_full == commands::RejectReason::QueueFull);
    CHECK(units_after_refusal == units_before && pool_after_refusal == 1);
    CHECK(used_empty == 3.0f && block_empty == commands::RejectReason::None && dropped);
}

// #1170 (docs/DECISIONS.md "The empty-side auto-deploy is the stand-in's"): a space battle where the human defender
// (player 0) holds 8 more corvettes than its unit cap places; every unit of its side dies at frame 1. With
// skip_human_units its reserves stay in the pool (retail: reserves never count for victory 0xb, BATTLE_TRANSITIONS §3.1a
// item 1 [H]) and the battle ends; without it (the stand-in drives that side) the side still gets its next pool unit.
struct EmptySideRun {
    size_t pool_before = 0, pool_after = 0;
    bool finished = false;  // a victory declared (or the battle over)
};

EmptySideRun run_empty_side(Data& d, bool human) {
    EmptySideRun out;
    bool wiped = false;
    uint32_t mark = 0;
    g_skip_human = human;
    std::vector<galactic::StartingForce> extra;
    for (int i = 0; i < 8; ++i) extra.push_back({0, 1, type_of(d, "S10_Corvette")});
    space_battle(
        d, 1500,
        [&](TacticalBattle& b, TacticalMode& tm, SimHost&) {
            if (!wiped) {
                if (b.frame() != 1) return true;
                out.pool_before = b.reserves(0).size();
                for (const TacticalBattle::Unit& u : b.units())
                    if (u.alive && b.participants()[u.participant].side == 0) (void)b.script_damage(tm, u.id, 1.0e9f, false);
                wiped = true;
                mark = b.frame();
                return true;
            }
            out.pool_after = b.reserves(0).size();
            out.finished = out.finished || b.victory_declared() || b.finished();
            return !out.finished && b.frame() < mark + 600;
        },
        0.0f, extra);
    g_skip_human = false;
    return out;
}

void test_empty_side_human() {
    g_temp_prefix = "alamo_sim_trl2_tests_empty_side";
    auto d = make_data({.landing = true});
    const EmptySideRun h = run_empty_side(*d, true);
    const EmptySideRun s = run_empty_side(*d, false);
    std::printf("  #1170 empty side: human pool %zu -> %zu, finished %d\n  #1170 empty side: stand-in pool %zu -> %zu\n",
                h.pool_before, h.pool_after, h.finished ? 1 : 0, s.pool_before, s.pool_after);
    CHECK(h.pool_before > 0 && h.pool_after == h.pool_before && h.finished);
    CHECK(s.pool_before > 0 && s.pool_after < s.pool_before);
}

// #1778: the last orbiting defender can enter once, even if the order is repeated during or after its arrival.
std::string layered_fleet(std::string t) {
    const std::string from = "<SpaceBehavior>STARSHIP_LOCOMOTOR</SpaceBehavior>";
    const auto pos = t.find(from);
    CHECK(pos != std::string::npos);
    if (pos != std::string::npos)
        t.replace(pos, from.size(), "<SpaceBehavior>SIMPLE_SPACE_LOCOMOTOR</SpaceBehavior><Layer_Z_Adjust>-170</Layer_Z_Adjust>");
    return t;
}

void test_space_reserve_consumption(int32_t workers) {
    using R = commands::RejectReason;
    g_temp_prefix = "alamo_sim_trl2_tests_space_reserve";
    auto d = make_data({.landing = true}, {.types = layered_fleet});
    const uint32_t corvette = type_of(*d, "S10_Corvette");
    const std::vector<galactic::StartingForce> extra(4, {0, 1, corvette});
    objects::ObjectId key = objects::kNoObjectId;
    Vec3 at{};
    bool verified = false;
    g_skip_human = true;
    space_battle(
        *d, 200,
        [&](TacticalBattle& b, TacticalMode& tm, SimHost& host) {
            if (b.frame() == 1) {
                const auto pool = b.reserves(0);
                CHECK(pool.size() == 1);
                if (pool.size() != 1) return false;
                key = pool.front().galactic_id;
                CHECK(b.reinforce_block(0, key) == R::QueueFull);
                CHECK(b.order_reinforce(tm, 0, key, 0, 0, host.random().synced()) == R::QueueFull);
                for (const auto& u : b.units())
                    if (u.alive && u.side == 0 && u.type == corvette) {
                        (void)b.script_damage(tm, u.id, 1.0e9f, false);
                        break;
                    }
            }
            if (b.frame() != 2 && b.frame() != 157) return true;
            if (b.frame() == 2) {
                CHECK(b.reinforce_block(0, key) == R::None);
                CHECK(b.order_reinforce(tm, 0, key, 1.0e6f, 0, host.random().synced()) == R::InvalidPosition);
                CHECK(b.reserves(0).size() == 1);
                const auto& box = tm.bounds();
                bool found = false;
                for (float y = box.min.y + 200; y < box.max.y && !found; y += 250)
                    for (float x = box.min.x + 200; x < box.max.x; x += 250)
                        if (b.reinforce_point_ok(tm, 0, key, x, y)) {
                            at = {x, y, 0};
                            found = true;
                            break;
                        }
                CHECK(found);
                CHECK(b.order_reinforce(tm, 0, key, at.x, at.y, host.random().synced()) == R::None);
            }
            CHECK(b.reinforce_block(0, key) == R::InvalidUnit);
            CHECK(b.order_reinforce(tm, 0, key, at.x, at.y, host.random().synced()) == R::InvalidUnit);
            CHECK(b.reserves(0).empty());
            CHECK(b.population_used(0) == 6.0f);
            size_t hulls = 0, flights = 0;
            for (const auto& u : b.units()) {
                if (!u.alive || b.participants()[u.participant].galactic_id != key) continue;
                ++hulls;
                CHECK(tm.primary().position(u.h).z == -170.0f);
                for (const auto& r : b.arrivals())
                    if (r.id == u.id) {
                        ++flights;
                        CHECK(r.started && r.target.z == -170.0f);
                    }
            }
            CHECK(hulls == 1);
            CHECK(flights == (b.frame() == 2 ? 1u : 0u));
            verified = b.frame() == 157;
            return !verified;
        },
        0.0f, extra, nullptr, workers);
    g_skip_human = false;
    CHECK(verified);
}

// #1175 (SpawnFromReinforcePoolClass::Lua_Call 0x6aa200; ObjectBridge::spawn_from_pool): Spawn_From_Reinforcement_Pool takes
// player 1's S10_Squad reserve out of the pool. Before, the story bridge left the hook unset and the binding spawned the
// type like Spawn_Unit, so the reserve stayed in the pool and the HUD pad / Reinforce could bring the same squad in again.
void test_spawn_from_pool() {
    g_temp_prefix = "alamo_sim_trl2_tests_spawn_pool";
    auto d = make_data({.landing = true});
    size_t pool_before = 0, pool_after = 0, spawned = 0, again = 0, wrong = 0, units_before = 0, units_after = 0;
    bool type_match = false;
    commands::RejectReason block = commands::RejectReason::None, order = commands::RejectReason::None;
    land_battle(*d, 200, [&](TacticalBattle& b, TacticalMode& tm, SimHost& host) {
        if (b.frame() != 1) return true;
        const auto pool = b.reserves(1);
        pool_before = pool.size();
        if (pool.empty()) return false;
        const objects::ObjectId key = pool[0].galactic_id;
        const auto type = static_cast<objects::TypeIndex>(pool[0].type);
        type_match = tm.types().resolve_name("S10_Squad") == type;
        units_before = b.units().size();
        spawned = b.script_spawn_from_pool(tm, type, 1, Vec3{0.0f, 0.0f, 0.0f}, host.random().synced()).size();
        units_after = b.units().size();
        pool_after = b.reserves(1).size();
        block = b.reinforce_block(1, key);
        order = b.order_reinforce(tm, 1, key, 0.0f, 0.0f, host.random().synced());
        again = b.script_spawn_from_pool(tm, type, 1, Vec3{0.0f, 0.0f, 0.0f}, host.random().synced()).size();
        wrong = b.script_spawn_from_pool(tm, tm.types().resolve_name("S10_Frigate"), 1, Vec3{}, host.random().synced()).size();
        return false;
    });
    std::printf("  #1175 spawn from pool: pool %zu -> %zu, %zu object(s) (units %zu -> %zu); then block %d, order %d, again %zu, "
                "other type %zu\n",
                pool_before, pool_after, spawned, units_before, units_after, static_cast<int>(block), static_cast<int>(order), again, wrong);
    CHECK(type_match && pool_before == 1 && pool_after == 0 && spawned > 0 && units_after > units_before);
    CHECK(block == commands::RejectReason::InvalidUnit && order == commands::RejectReason::InvalidUnit);
    CHECK(again == 0 && wrong == 0);
}

// #1174 (LuaReinforceCommandClass::Reinforce 0x6a0400, docs/re/REINFORCE_UNIT.md; ObjectBridge::reinforce): Lua Reinforce_Unit
// adds the type to player 1's pool and drops it at once. Land: the drop spot search (forced rings around the point) and
// the Reinforce land drop; the block finishes once the reserve is deployed and any timed landing has unloaded. Obeying the
// zones with no reinforcement point in range is refused (nil) and takes the reserve back out. A `false` location
// (Add_Reinforcement) only joins the pool. Space: the space drop at the point, finished with its units.
void test_script_reinforce() {
    g_temp_prefix = "alamo_sim_trl2_tests_script_reinforce";
    auto d = make_data({.landing = true});
    namespace mv = alamo::tactical::movement;
    size_t pool_before = 0, pool_after_drop = 0, pool_after_refusal = 0, pool_after_add = 0, units_before = 0, units_after = 0;
    bool accepted = false, refused = true, added = true, done = false, early_unknown = true;
    uint32_t done_frame = 0, start = 0;
    std::vector<objects::ObjectId> result;
    land_battle(*d, 900, [&](TacticalBattle& b, TacticalMode& tm, SimHost& host) {
        if (b.frame() == 1) {
            const auto pool = b.reserves(1);
            pool_before = pool.size();
            if (pool.empty()) return false;
            const objects::ObjectId key = pool[0].galactic_id;
            const auto type = static_cast<objects::TypeIndex>(pool[0].type);
            if (b.fog()) alamo::sim::TacticalBattleTestAccess::fog(b)->reveal_all(1);
            Vec3 at{};
            bool found = false;
            for (int32_t cy = 6; cy < 58 && !found; cy += 2)
                for (int32_t cx = 6; cx < 58; cx += 2) {
                    const mv::V2 c = mv::cell_center(cx, cy);
                    if (!b.land_drop_valid(tm, 1, key, c.x, c.y, false, false)) continue;
                    at = Vec3{c.x, c.y, 0.0f};
                    found = true;
                    break;
                }
            if (!found) return false;
            std::vector<objects::ObjectId> none;
            early_unknown = !b.script_reinforce_done(7, none);
            // obeying the zones: no reinforcement point within 1000 -> nil, the reserve leaves the pool again
            refused = !b.script_reinforce(tm, type, 1, true, at, true, 6, host.random().synced());
            pool_after_refusal = b.reserves(1).size();
            units_before = b.units().size();
            accepted = b.script_reinforce(tm, type, 1, true, at, false, 7, host.random().synced());
            pool_after_drop = b.reserves(1).size();
            added = !b.script_reinforce(tm, type, 1, false, Vec3{}, false, 8, host.random().synced());
            pool_after_add = b.reserves(1).size();
            start = b.frame();
            return accepted;
        }
        if (!done && b.script_reinforce_done(7, result)) {
            done = true;
            done_frame = b.frame();
            units_after = b.units().size();
        }
        return !done;
    });
    std::printf("  #1174 Reinforce_Unit land: pool %zu, obey refused %d (pool %zu), drop %d (pool %zu), done %d after %u frame(s) "
                "with %zu object(s) (units %zu -> %zu); Add_Reinforcement nil %d, pool %zu\n",
                pool_before, refused ? 1 : 0, pool_after_refusal, accepted ? 1 : 0, pool_after_drop, done ? 1 : 0,
                done_frame - start, result.size(), units_before, units_after, added ? 1 : 0, pool_after_add);
    CHECK(early_unknown && refused && pool_after_refusal == pool_before);
    CHECK(accepted && pool_after_drop == pool_before && done && !result.empty() && units_after > units_before);
    CHECK(added && pool_after_add == pool_before + 1);

    bool s_accepted = false, s_done = false;
    size_t s_units = 0;
    std::vector<objects::ObjectId> s_result;
    space_battle(
        *d, 50,
        [&](TacticalBattle& b, TacticalMode& tm, SimHost& host) {
            if (b.frame() != 1) return true;
            const size_t before = b.units().size();
            s_accepted = b.script_reinforce(tm, tm.types().resolve_name("S10_Corvette"), 1, true, Vec3{0.0f, 0.0f, 0.0f}, true, 3,
                                            host.random().synced());
            s_done = b.script_reinforce_done(3, s_result);
            s_units = b.units().size() - before;
            return false;
        },
        0.0f);
    std::printf("  #1174 Reinforce_Unit space: drop %d, done %d with %zu object(s), %zu new unit(s)\n", s_accepted ? 1 : 0,
                s_done ? 1 : 0, s_result.size(), s_units);
    CHECK(s_accepted && s_done && s_result.size() == 1 && s_units == 1);
}

// A land company no side fields: S10_Guard_Squad (two S10_Guard, a variant of S10_Trooper).
std::string guard_squad_patch(std::string t) {
    const size_t end = t.find("</S10>");
    if (end != std::string::npos)
        t.insert(end, " <GroundInfantry Name=\"S10_Guard\"><Variant_Of_Existing_Type>S10_Trooper</Variant_Of_Existing_Type></GroundInfantry>\n"
                      " <GroundCompany Name=\"S10_Guard_Squad\"><Company_Units>S10_Guard, S10_Guard</Company_Units>"
                      "<Population_Value>1</Population_Value></GroundCompany>\n");
    return t;
}

// #1174 by-eye follow-up: a story script reinforces a type the battle did not field (STORY_UNDERWORLD_ACTI_M01_LAND's
// ReinforceList of IMPERIAL_STORMTROOPER_SQUAD on Kessel). The type joins the battle tables first (script_add_types,
// as Spawn_Unit of a company does), then the pool, and drops; before, the pool refused it and every call returned nil.
void test_script_reinforce_new_type() {
    g_temp_prefix = "alamo_sim_trl2_tests_script_reinforce_new_type";
    auto d = make_data({.landing = true}, {.types = guard_squad_patch});
    namespace mv = alamo::tactical::movement;
    bool accepted = false, done = false, all_guards = true;
    size_t pool_before = 0, pool_after = 0, guards = 0;
    std::vector<objects::ObjectId> result;
    objects::TypeIndex guard = objects::kNone;
    land_battle(*d, 900, [&](TacticalBattle& b, TacticalMode& tm, SimHost& host) {
        if (b.frame() == 1) {
            const auto pool = b.reserves(1);
            pool_before = pool.size();
            if (pool.empty()) return false;
            const objects::ObjectId key = pool[0].galactic_id;
            if (b.fog()) alamo::sim::TacticalBattleTestAccess::fog(b)->reveal_all(1);
            Vec3 at{};
            bool found = false;
            for (int32_t cy = 6; cy < 58 && !found; cy += 2)
                for (int32_t cx = 6; cx < 58; cx += 2) {
                    const mv::V2 c = mv::cell_center(cx, cy);
                    if (!b.land_drop_valid(tm, 1, key, c.x, c.y, false, false)) continue;
                    at = Vec3{c.x, c.y, 0.0f};
                    found = true;
                    break;
                }
            if (!found) return false;
            guard = tm.types().resolve_name("S10_Guard");
            accepted = b.script_reinforce(tm, tm.types().resolve_name("S10_Guard_Squad"), 1, true, at, false, 9, host.random().synced());
            pool_after = b.reserves(1).size();
            return accepted;
        }
        if (!done && b.script_reinforce_done(9, result)) {
            done = true;
            for (const auto& u : b.units())
                if (u.type == static_cast<uint32_t>(guard)) ++guards;
        }
        return !done;
    });
    all_guards = guard != objects::kNone && guards == 2;
    std::printf("  #1174 Reinforce_Unit of an unfielded type: drop %d (pool %zu -> %zu), done %d with %zu object(s), %zu S10_Guard unit(s)\n",
                accepted ? 1 : 0, pool_before, pool_after, done ? 1 : 0, result.size(), guards);
    CHECK(accepted && pool_after == pool_before && done && !result.empty() && all_guards);
}

}  // namespace

ALAMO_TEST_MAIN("alamo_sim_trl2_tests") {
    test_retreat_rules();
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("trl2 t02: land population shares\n");
    test_land_population();
    test_land_population_exclusions();  // #86
    std::printf("#1168: the Reinforce room rule and gate\n");
    test_landing_timing();
    test_arrival_timing();
    test_reinforcement_placement();
    test_reinforcement_gate();
    test_reinforce_room();
    test_land_reinforce_cap();
    std::printf("#1170: the empty-side auto-deploy is the stand-in's\n");
    test_empty_side_human();
    test_space_reserve_consumption(0);
    test_space_reserve_consumption(4);
    std::printf("#1175: Spawn_From_Reinforcement_Pool takes the reserve out of the pool\n");
    test_spawn_from_pool();
    std::printf("#1174: Lua Reinforce_Unit host\n");
    test_script_reinforce();
    test_script_reinforce_new_type();
    std::printf("trl2 t01: ground special weapon in space\n");
    test_ground_special_weapon();
    test_ground_special_weapon_retreat();  // #87
    test_standalone_space_weapons();       // #725
    std::printf("tru2 t02: space retreat heading\n");
    test_retreat_heading();
    test_script_retreat_space();
    test_script_retreat_land();
    test_retreat_heading_fighters();  // #88
    std::printf("trl2 t04: retreat cancel\n");
    test_retreat_cancel();
    std::printf("trl2 t05: land retreat end\n");
    test_land_retreat_end();
    test_starbase_self_destruct();
    std::printf("#685 row 1: the hero holder pick\n");
    test_hero_holder();
    if (g_fail) {
        std::printf("alamo_sim_trl2_tests: %d failure(s)\n", g_fail);
        return 1;
    }
    std::printf("alamo_sim_trl2_tests: OK\n");
    return 0;
}
