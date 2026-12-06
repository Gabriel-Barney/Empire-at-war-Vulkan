// alamo_sim_r3g_tests: r3g "Animation-timed gameplay" on synthetic land battles (battle_test_fixture.hpp, no game data).
//   * t01 (A1_READINGS Â§35.2): a timed land Reinforce whose landing object has Land / Takeoff clips (151 frames at 30 fps,
//     played at 1.15) unloads only once Land has passed 98 % (129 frames after the clearance), and is removed only once
//     Takeoff has passed 98 % after the finish. Without the clips (the other landing tests) both pass at once.
//   * t05 (MOVEMENT Â§5.5, S9_DEATH_CLONE_SHIELDS Â§1.4): a crush with no Squash_Damage_Type kills with kind 14
//     (Damage_Crush, the type default 0x367250 writes) through the victim's Damage_Crush clone, whose death clip is Crushed;
//     a crusher whose Squash_Damage_Type names another tDamageType kills with that kind.
//   * t06 (TACTICAL_GAPS Â§6.2): a trooper under SPREAD_OUT idles on Idle Crouch (71); off again, on Idle.
//   * #44 t01 (R3G_ANIM_TIMED_RE Â§2 / Â§4): DEPLOY_TROOPERS through the battle host (troopers hang on the walker's bones,
//     TrooperReleased frees them, the clip timing of the ability system); a cable trip kills a walking walker through its
//     Damage_Cable_Attack (CA_DIE) clone; #44 t03: a speeder stopped during the pull lets the walker go.
#include "battle_test_fixture.hpp"

#include <cmath>
#include <functional>
#include "tactical_battle_test_access.hpp"  // ref3 t06
#include "alamo/tactical/abilities/ability_types.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "alamo/tactical/movement/movement_system.hpp"
#include "alamo/tactical/services/stream_rng.hpp"

namespace {


// A land battle on S10_B (invaded by player 1's S10_Squad company from planet 2). `per_tick(b, tm)` runs after every host
// tick once the battle exists; it returns false to stop. `animation` (may be null) is attached. `edit` (may be empty)
// changes the galactic setup first (#44 t01: extra defender forces on S10_B), `opt_edit` (may be empty) the battle options.
template <class F>
void land_battle(Data& d, SimAnimation* animation, uint32_t max_frames, F per_tick, bool skirmish = false,
                 const std::function<void(galactic::GalacticSetup&)>& edit = {},
                 const std::function<void(CampaignBattleOptions&)>& opt_edit = {}, uint32_t workers = 0) {
    jobs::JobSystem js(jobs::JobSystemConfig{static_cast<int32_t>(workers)});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d.types, js, cfg);
    galactic::GalacticSetup setup = make_setup(d, true);
    if (edit) edit(setup);
    galactic::GalacticSim* gs = host.start_galactic(d.rules, std::move(setup));
    CHECK(gs != nullptr);
    if (!gs) return;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = max_frames;
    opt.battle.landing_unload_timed = true;
    opt.battle.skirmish = skirmish;  // mcx4 tac2: the skirmish landing clearance delay
    if (opt_edit) opt_edit(opt);
    if (animation) {
        animation->attach(host, false);
        opt.animation = animation;
    }
    CampaignBattles battles(host, d.crules, *d.catalog,
                            [](const std::string& name, terrain::MapData& m) {
                                if (name != "S10_Land_B") return false;
                                m = land_map();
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
    if (animation) animation->detach(host);
}

// ---- t01 ----
void test_landing_clips() {
#ifdef ALAMO_SIM_HAVE_ANIM
    g_temp_prefix = "alamo_sim_r3g_tests";
    auto d = make_data(false, false, false, false, false, false, false, false, false, false, false, true);
    const objects::TypeIndex landing_t = d->types.resolve_name("S10_Lander_Landing");
    CHECK(landing_t != objects::kNone);
    const auto model = synth_model("R3G_LANDER", {{anim::kAnimIdle, 30u}, {0x2b, 151u}, {0x2c, 151u}});
    SimAnimation animation(d->types, *d->files);
    animation.set_model(landing_t, objects::ModeKind::Land, model.get());
    namespace mv = alamo::tactical::movement;
    bool dropped = false;
    objects::ObjectId landing = objects::kNoObjectId;
    uint32_t drop = 0, spawned_before = 0;
    int team0 = -1, team1 = -1, finish = -1, removed = -1;
    land_battle(*d, &animation, 1500, [&](TacticalBattle& b, TacticalMode& tm, SimHost& host) {
        objects::ObjectStore& st = tm.primary();
        if (!dropped) {
            if (b.frame() != 1) return true;
            const auto reserves = b.reserves(1);
            CHECK(reserves.size() == 1);
            if (reserves.empty()) return false;
            const objects::ObjectId key = reserves[0].galactic_id;
            spawned_before = b.stats().spawned;
            if (b.fog()) alamo::sim::TacticalBattleTestAccess::fog(b)->reveal_all(1);
            for (int32_t cy = 6; cy < 58 && !dropped; cy += 2)
                for (int32_t cx = 6; cx < 58 && !dropped; cx += 2) {
                    const mv::V2 c = mv::cell_center(cx, cy);
                    if (!b.land_drop_valid(tm, 1, key, c.x, c.y, false, false)) continue;
                    if (b.order_reinforce(tm, 1, key, c.x, c.y, host.random().synced()) != commands::RejectReason::None) continue;
                    dropped = true;
                    drop = b.frame();
                    for (const objects::ObjectHandle h : st.all_objects())
                        if (st.alive(h) && st.type(h) == landing_t) landing = st.id(h);
                }
            CHECK(dropped && landing != objects::kNoObjectId);
            return dropped;
        }
        const int since = static_cast<int>(b.frame() - drop);
        const uint32_t spawned = b.stats().spawned - spawned_before;
        if (team0 < 0 && spawned >= 2) team0 = since;
        if (team1 < 0 && spawned >= 4) team1 = since;
        if (finish < 0 && b.landings_in_flight(1) == 0) finish = since;
        if (removed < 0 && !st.alive(st.find(landing))) removed = since;
        return removed < 0 && since < 900;
    });
    // Clearance at +1 starts Land: 98 % of 151 frames at 1.15 is passed 129 frames later (+130, the step timer starts);
    // teams at +190 / +250 (2 s steps), the finish at +310 starts Takeoff; removed 129 frames later (+439). Without the
    // clips: +61 / +121 / +181 (test_landing_drop).
    std::printf("  r3g landing clips: team 0 +%d, team 1 +%d, finish +%d, removed +%d\n", team0, team1, finish, removed);
    CHECK(team0 == 190 && team1 == 250 && finish == 310 && removed == 439);
#else
    std::printf("  r3g landing clips: skipped (no engine/anim)\n");
#endif
}

// #128 t01: the landing service on counter-based streams (bit StreamId::Landing): a landing's unload steps (their deploy
// and exit move) draw from the landing's own stream. Off: the synced draws; on: the run differs and is identical at
// 0 / 1 / 4 / 15 workers and in every service run mode.
uint64_t run_landing_streams(Data& d, uint32_t streams, uint32_t workers, tactical::services::RunMode run_mode, uint32_t& spawned) {
    namespace mv = alamo::tactical::movement;
    const TacticalBattle::ServiceRunDefaults saved = TacticalBattle::service_run_defaults();
    TacticalBattle::ServiceRunDefaults sd = saved;
    sd.streams = streams;
    sd.mode = run_mode;
    TacticalBattle::set_service_run_defaults(sd);
    StateHasher all;
    bool dropped = false;
    uint32_t drop = 0, before = 0;
    spawned = 0;
    land_battle(
        d, nullptr, 900,
        [&](TacticalBattle& b, TacticalMode& tm, SimHost& host) {
            objects::ObjectStore& st = tm.primary();
            if (!dropped) {
                if (b.frame() != 1) return true;
                const auto reserves = b.reserves(1);
                if (reserves.empty()) return false;
                before = b.stats().spawned;
                if (b.fog()) alamo::sim::TacticalBattleTestAccess::fog(b)->reveal_all(1);
                for (int32_t cy = 6; cy < 58 && !dropped; cy += 2)
                    for (int32_t cx = 6; cx < 58 && !dropped; cx += 2) {
                        const mv::V2 c = mv::cell_center(cx, cy);
                        if (!b.land_drop_valid(tm, 1, reserves[0].galactic_id, c.x, c.y, false, false)) continue;
                        if (b.order_reinforce(tm, 1, reserves[0].galactic_id, c.x, c.y, host.random().synced()) !=
                            commands::RejectReason::None)
                            continue;
                        dropped = true;
                        drop = b.frame();
                    }
                return dropped;
            }
            all.u32(b.frame());
            all.u32(host.random().synced().state());
            for (const objects::ObjectHandle h : st.all_objects()) {
                if (!st.alive(h)) continue;
                const Vec3 p = st.position(h);
                all.u32(static_cast<uint32_t>(st.id(h)));
                all.f32(p.x);
                all.f32(p.y);
            }
            spawned = b.stats().spawned - before;
            return b.frame() < drop + 400;
        },
        false, {}, {}, workers);
    TacticalBattle::set_service_run_defaults(saved);
    return all.digest();
}

void test_landing_streams() {
    g_temp_prefix = "alamo_sim_r3g_tests_128";
    auto d = make_data(false, false, false, false, false, false, false, false, false, false, false, true);
    const uint32_t bit = 1u << static_cast<uint32_t>(tactical::services::StreamId::Landing);
    const auto par = TacticalBattle::service_run_defaults().mode;
    uint32_t n_off = 0, n_on = 0, n = 0;
    const uint64_t off = run_landing_streams(*d, 0, 0, par, n_off);
    const uint64_t on = run_landing_streams(*d, bit, 0, par, n_on);
    std::printf("  landing streams: off %016llx (%u spawned), on %016llx (%u spawned)\n", static_cast<unsigned long long>(off), n_off,
                static_cast<unsigned long long>(on), n_on);
    CHECK(n_off >= 4 && n_on >= 4);  // every unload step ran
    CHECK(off != on);                // the draws moved
    for (const uint32_t w : {1u, 4u, 15u}) CHECK(run_landing_streams(*d, bit, w, par, n) == on);
    for (const auto m : {tactical::services::RunMode::Serial, tactical::services::RunMode::Reverse})
        CHECK(run_landing_streams(*d, bit, 4, m, n) == on);
    CHECK(run_landing_streams(*d, 0, 4, par, n) == off);  // off stays worker-independent too
}

// #128 t04: the queues service on counter-based streams (bit StreamId::Queues): an order group a queue starts draws from
// its own stream (keyed by the group and the queue pass). Player 1's squads get a move, then a queued move and a queued
// attack: the queue service starts each once the one before ends, and a standing squad container's move draws its
// members' start delays. Off: the synced draws; on: the run differs and is identical at 0 / 1 / 4 / 15 workers and in
// every service run mode.
struct QueueStreamRun {
    uint64_t digest = 0;
    uint32_t started = 0;  // the frame the last queued order (the attack) left the queue (0: never)
};
QueueStreamRun run_queue_streams(Data& d, uint32_t streams, uint32_t workers, tactical::services::RunMode run_mode) {
    namespace mv = alamo::tactical::movement;
    const TacticalBattle::ServiceRunDefaults saved = TacticalBattle::service_run_defaults();
    TacticalBattle::ServiceRunDefaults sd = saved;
    sd.streams = streams;
    sd.mode = run_mode;
    TacticalBattle::set_service_run_defaults(sd);
    QueueStreamRun r;
    StateHasher all;
    std::vector<objects::ObjectId> ids;
    land_battle(
        d, nullptr, 1500,
        [&](TacticalBattle& b, TacticalMode& tm, SimHost& host) {
            objects::ObjectStore& st = tm.primary();
            if (ids.empty()) {
                if (b.frame() != 30) return true;
                for (const objects::ObjectHandle h : st.owned_by(1))
                    if (st.alive(h) && b.movement().has_unit(st.id(h))) ids.push_back(st.id(h));
                objects::ObjectId foe = objects::kNoObjectId;  // the first enemy unit
                for (const objects::ObjectHandle h : st.all_objects())
                    if (foe == objects::kNoObjectId && st.alive(h) && st.owner(h) != 1 && b.movement().has_unit(st.id(h)))
                        foe = st.id(h);
                if (ids.empty()) return false;
                SimRng& rng = host.random().synced();
                const mv::V2 a = mv::cell_center(28, 28), c = mv::cell_center(36, 28);
                CHECK(b.order_move(tm, 1, ids, a.x, a.y, rng) == commands::RejectReason::None);
                CHECK(b.order_move(tm, 1, ids, c.x, c.y, rng, mv::kNoFacing, false, true) ==
                      commands::RejectReason::None);
                CHECK(b.order_attack(tm, 1, ids, foe, rng, -1, true) == commands::RejectReason::None);
                return true;
            }
            if (!r.started && b.queued_orders(ids.front()).empty()) r.started = b.frame();  // the attack started
            all.u32(b.frame());
            all.u32(host.random().synced().state());
            for (const objects::ObjectHandle h : st.all_objects()) {
                if (!st.alive(h)) continue;
                const Vec3 p = st.position(h);
                all.u32(static_cast<uint32_t>(st.id(h)));
                all.f32(p.x);
                all.f32(p.y);
            }
            return !r.started || b.frame() < r.started + 300;
        },
        false, {}, {}, workers);
    TacticalBattle::set_service_run_defaults(saved);
    r.digest = all.digest();
    return r;
}

void test_queue_streams() {
    g_temp_prefix = "alamo_sim_r3g_tests_128q";
    // squads: TEAM containers on their own locomotor (a standing container's move draws its members' start delays)
    auto d = make_data(false, false, false, false, false, false, true, false, false, false, false, false, false, false,
                       false, false, false, false, true);
    const uint32_t bit = 1u << static_cast<uint32_t>(tactical::services::StreamId::Queues);
    const auto par = TacticalBattle::service_run_defaults().mode;
    const QueueStreamRun off = run_queue_streams(*d, 0, 0, par);
    const QueueStreamRun on = run_queue_streams(*d, bit, 0, par);
    std::printf("  queue streams: off %016llx (queued attack at frame %u), on %016llx (frame %u)\n",
                static_cast<unsigned long long>(off.digest), off.started, static_cast<unsigned long long>(on.digest),
                on.started);
    CHECK(off.started > 30 && on.started > 30);  // the queue service started the queued orders
    CHECK(off.digest != on.digest);              // the draws moved
    for (const uint32_t w : {1u, 4u, 15u}) CHECK(run_queue_streams(*d, bit, w, par).digest == on.digest);
    for (const auto m : {tactical::services::RunMode::Serial, tactical::services::RunMode::Reverse})
        CHECK(run_queue_streams(*d, bit, 4, m).digest == on.digest);
    CHECK(run_queue_streams(*d, 0, 4, par).digest == off.digest);  // off stays worker-independent too
}

// ---- t05 ----
std::string crush_patch(std::string t) {
    // The trooper gets a Damage_Crush clone (Crushed, as the 21 FoC Damage_Crush clones) and a Damage_Normal clone.
    const std::string at = "<GroundInfantry Name=\"S10_Trooper\">";
    if (const size_t p = t.find(at); p != std::string::npos)
        t.insert(p + at.size(), "<Death_Clone>Damage_Crush, S10_Trooper_Crush_Clone</Death_Clone>"
                                "<Death_Clone>Damage_Normal, S10_Trooper_Normal_Clone</Death_Clone>");
    const size_t end = t.find("</S10>");
    if (end != std::string::npos)
        t.insert(end, " <GroundInfantry Name=\"S10_Trooper_Crush_Clone\"><Specific_Death_Anim_Type>Crushed</Specific_Death_Anim_Type>"
                      "<Death_Persistence_Duration>5</Death_Persistence_Duration><LandBehavior>HIDE_WHEN_FOGGED</LandBehavior></GroundInfantry>\n"
                      " <GroundInfantry Name=\"S10_Trooper_Normal_Clone\"><Death_Persistence_Duration>5</Death_Persistence_Duration>"
                      "<LandBehavior>HIDE_WHEN_FOGGED</LandBehavior></GroundInfantry>\n");
    return t;
}

void test_crush_kind() {
    g_temp_prefix = "alamo_sim_r3g_tests_crush";
    g_types_patch = crush_patch;
    auto d = make_data();
    g_types_patch = nullptr;
    const objects::TypeIndex trooper = d->types.resolve_name("S10_Trooper"), crush_clone = d->types.resolve_name("S10_Trooper_Crush_Clone");
    CHECK(trooper != objects::kNone && crush_clone != objects::kNone);
    CHECK(d->types.get_string(crush_clone, "Specific_Death_Anim_Type").find("Crushed") != std::string_view::npos);
    objects::ObjectId victim = objects::kNoObjectId, crusher = objects::kNoObjectId;
    uint8_t kind = 0;
    int32_t clone = -2;
    land_battle(*d, nullptr, 600, [&](TacticalBattle& b, TacticalMode& tm, SimHost&) {
        objects::ObjectStore& st = tm.primary();
        {
            if (b.frame() < 2) return true;
            for (const objects::ObjectHandle h : st.all_objects()) {
                if (!st.alive(h) || !b.combat().has_unit(st.id(h)) || !b.combat().alive(st.id(h))) continue;
                if (victim == objects::kNoObjectId && st.type(h) == trooper) victim = st.id(h);
                else if (crusher == objects::kNoObjectId) crusher = st.id(h);
            }
            CHECK(victim != objects::kNoObjectId && crusher != objects::kNoObjectId);
            if (victim == objects::kNoObjectId || crusher == objects::kNoObjectId) return false;
            CHECK(alamo::sim::TacticalBattleTestAccess::crush(b, crusher, victim));
            // The kill is reported at once (combat deaths() of this frame; the next tick clears them).
            for (const tactical::combat::DeathEvent& e : b.combat().deaths())
                if (e.id == victim) {
                    kind = e.kind;
                    clone = e.death_clone;
                }
        }
        return false;
    });
    std::printf("  r3g crush: kind %u, clone %d (Damage_Crush clone %d)\n", static_cast<unsigned>(kind), clone, static_cast<int>(crush_clone));
    CHECK(kind == 14 && clone == static_cast<int32_t>(crush_clone));
}

// ---- t06 ----
std::string spread_patch(std::string t) {
    // IDLE (the idle service runs only for it) and a SPREAD_OUT unit ability on the trooper. Attack range 1: with a
    // target held the IDLE service changes nothing (0x62e570 step 4), so the troopers must not engage.
    const std::string beh = "<Behavior>SELECTABLE, WEAPON</Behavior>";
    if (const size_t p = t.find(beh); p != std::string::npos) t.replace(p, beh.size(), "<Behavior>SELECTABLE, WEAPON, IDLE</Behavior>");
    const std::string range = "<Targeting_Max_Attack_Distance>250</Targeting_Max_Attack_Distance>";
    if (const size_t p = t.find(range); p != std::string::npos)
        t.replace(p, range.size(), "<Targeting_Max_Attack_Distance>1</Targeting_Max_Attack_Distance>");
    const std::string at = "<GroundInfantry Name=\"S10_Trooper\">";
    if (const size_t p = t.find(at); p != std::string::npos)
        t.insert(p + at.size(), "<Unit_Abilities_Data SubObjectList=\"Yes\"><Unit_Ability><Type>SPREAD_OUT</Type>"
                                "<Recharge_Seconds>1</Recharge_Seconds></Unit_Ability></Unit_Abilities_Data>");
    return t;
}

void test_crouch() {
#ifdef ALAMO_SIM_HAVE_ANIM
    g_temp_prefix = "alamo_sim_r3g_tests_crouch";
    g_types_patch = spread_patch;
    auto d = make_data();
    g_types_patch = nullptr;
    const objects::TypeIndex trooper = d->types.resolve_name("S10_Trooper");
    const auto model = synth_model("R3G_TROOPER", {{anim::kAnimIdle, 30u}, {anim::kAnimIdleCrouch, 30u}, {anim::kAnimMove, 20u},
                                                   {anim::kAnimCrouchMove, 20u}});
    SimAnimation animation(d->types, *d->files);
    animation.set_model(trooper, objects::ModeKind::Land, model.get());
    int phase = 0;
    objects::ObjectId unit = objects::kNoObjectId;
    uint32_t on_frame = 0, off_frame = 0;
    int32_t crouched = -1, standing = -1, standing_type = -1, last_type = -2;
    bool other = false;
    std::string trace;
    land_battle(*d, &animation, 900, [&](TacticalBattle& b, TacticalMode& tm, SimHost&) {
        objects::ObjectStore& st = tm.primary();
        const anim::AnimWorld* w = animation.find_world(tm);
        if (phase == 0) {
            if (b.frame() < 30) return true;
            for (const objects::ObjectHandle h : st.all_objects())
                if (unit == objects::kNoObjectId && st.alive(h) && st.type(h) == trooper && w && w->contains(st.id(h)))
                    unit = st.id(h);
            CHECK(unit != objects::kNoObjectId);
            if (unit == objects::kNoObjectId) return false;
            const objects::ObjectId ids[] = {unit};
            CHECK(alamo::sim::TacticalBattleTestAccess::abilities(b).set_unit_ability_mode(ids, tactical::abilities::kSpreadOut, true, b.frame()) == 1);
            CHECK(alamo::sim::TacticalBattleTestAccess::abilities(b).spread_out(unit));
            on_frame = b.frame();
            phase = 1;
            return true;
        }
        if (!w || !w->contains(unit) || !b.combat().alive(unit)) return false;
        const int32_t type = w->current_type(unit);
        if (type != last_type) {
            trace += " " + std::to_string(b.frame()) + ":" + std::to_string(type);
            last_type = type;
        }
        const bool crouch_clip = type == anim::kAnimIdleCrouch || type == anim::kAnimCrouchMove;
        if (phase == 1) {
            if (crouched < 0 && crouch_clip) crouched = static_cast<int32_t>(b.frame() - on_frame);
            if (type != anim::kAnimIdle && type != anim::kAnimMove && !crouch_clip) other = true;  // only the four clips
            if (type == anim::kAnimIdleCrouch) {  // stopped and crouching: SPREAD_OUT off
                const objects::ObjectId ids[] = {unit};
                CHECK(alamo::sim::TacticalBattleTestAccess::abilities(b).set_unit_ability_mode(ids, tactical::abilities::kSpreadOut, false, b.frame()) == 1);
                CHECK(!alamo::sim::TacticalBattleTestAccess::abilities(b).spread_out(unit));
                off_frame = b.frame();
                phase = 2;
            }
        } else if (phase == 2 && (type == anim::kAnimIdle || type == anim::kAnimMove)) {
            standing = static_cast<int32_t>(b.frame() - off_frame);
            standing_type = type;
            return false;
        }
        return b.frame() < on_frame + 600;
    });
    // On: the next locomotor service plays a crouch clip (CROUCHMOVE while moving, Idle Crouch once stopped); off: the
    // crouch change forces the plain idle at the next IDLE service.
    std::printf("  r3g crouch: crouch clip %d frames after SPREAD_OUT on (stopped crouching at +%d), standing clip %d frames "
                "after off; clip types (frame:type)%s\n",
                crouched, static_cast<int>(off_frame - on_frame), standing, trace.c_str());
    // mov1 (2026-11-17: the retail land tick order and the kept StoppedVsStopped record): the trooper can be set walking by a
    // collision resolution right when SPREAD_OUT goes off - then no IDLE service runs (it counts as moving) and the plain
    // clip is MOVE once the walk starts (measured +12); standing still, the plain idle comes at the next IDLE service
    CHECK(!other && crouched >= 0 && crouched <= 2 && standing >= 0 && (standing <= 2 || standing_type == anim::kAnimMove));
#else
    std::printf("  r3g crouch: skipped (no engine/anim)\n");
#endif
}

// ---- mcx4 tac2: reinforcement arrival rules ----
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

struct UnloadRun {
    bool dropped = false;
    int team0 = -1;                     // frames from the order to the first team step
    uint32_t step_frame = 0;            // battle frame of that step
    size_t members = 0, with_entry = 0;  // first step's combat members / those with the Elevated_Vulnerability entry
    float value = 0.0f;                 // the entry's value
    uint32_t expiry = 0;                // its expiry frame
    float defense_after = 1.0f;         // a member's Defense list 100 frames after the step
};

// FoC's values of the four Elevated_Vulnerability constants (the fixture's GameConstants set none otherwise).
constexpr const char* kFocVulnerability =
    " <Elevated_Vulnerability_Duration>3.0</Elevated_Vulnerability_Duration>\n"
    " <Elevated_Vulnerability_Factor>-2.0</Elevated_Vulnerability_Factor>\n"
    " <Space_Elevated_Vulnerability_Duration>5.0</Space_Elevated_Vulnerability_Duration>\n"
    " <Space_Elevated_Vulnerability_Factor>-3.0</Space_Elevated_Vulnerability_Factor>\n"
    " <Override_Death_Persistence_Duration>1.0</Override_Death_Persistence_Duration>\n";

UnloadRun run_unload(Data& d, bool skirmish) {
    UnloadRun out;
    uint32_t drop = 0;
    objects::ObjectId max_before = 0;
    std::vector<objects::ObjectId> members;
    static const uint32_t kElevated = name_crc("Elevated_Vulnerability");
    land_battle(
        d, nullptr, 1500,
        [&](TacticalBattle& b, TacticalMode& tm, SimHost& host) {
            objects::ObjectStore& st = tm.primary();
            auto& cs = const_cast<tactical::combat::CombatSystem&>(b.combat());
            if (!out.dropped) {
                if (b.frame() != 1) return true;
                for (const objects::ObjectHandle h : st.all_objects()) max_before = std::max(max_before, st.id(h));
                out.dropped = drop_reserve(b, tm, host);
                drop = b.frame();
                return out.dropped;
            }
            const int since = static_cast<int>(b.frame() - drop);
            if (out.team0 < 0) {
                for (const objects::ObjectHandle h : st.owned_by(1))
                    if (st.alive(h) && st.id(h) > max_before && cs.has_unit(st.id(h))) members.push_back(st.id(h));
                if (members.empty()) return since < 600;
                out.team0 = since;
                out.step_frame = b.frame();
                out.members = members.size();
                for (const objects::ObjectId id : members)
                    if (const tactical::combat::ModifierSet* m = cs.unit_modifiers(id))
                        for (const tactical::combat::ModifierEntry& e : m->entries())
                            if (e.source_crc == kElevated && e.list == static_cast<uint8_t>(tactical::combat::ModList::Defense)) {
                                ++out.with_entry;
                                out.value = e.value;
                                out.expiry = e.expiry;
                            }
                return true;
            }
            if (b.frame() < out.step_frame + 100) return true;
            if (cs.has_unit(members.front())) out.defense_after = cs.modifier(members.front(), tactical::combat::ModList::Defense);
            return false;
        },
        skirmish);
    return out;
}

// A Battlefield_Modifier on the trooper (the S10_Squad member): Disable_Reinforcement_Vulnerability for its owner's allies.
std::string disable_vulnerability_patch(std::string t) {
    const std::string at = "<GroundInfantry Name=\"S10_Trooper\">";
    if (const size_t p = t.find(at); p != std::string::npos)
        t.insert(p + at.size(), "<Abilities SubObjectList=\"Yes\"><Battlefield_Modifier_Ability Name=\"T_Enhanced_Deployment\">"
                                "<Activation_Style>Ground_Automatic</Activation_Style>"
                                "<Disable_Reinforcement_Vulnerability>True</Disable_Reinforcement_Vulnerability>"
                                "<Apply_To_All_Allies>Yes</Apply_To_All_Allies></Battlefield_Modifier_Ability></Abilities>");
    return t;
}

// MCX4_T10_RE_ANSWERS Â§16 / Â§16a / Â§15 [H] (Apply_Elevated_Vulnerability 0x3a8550, transport unload step 0x644330):
// each member of a landing's team step gets one Defense entry "Elevated_Vulnerability" with the factor for the duration:
// with FoC's Elevated_Vulnerability_Duration 3 s / Elevated_Vulnerability_Factor -2.0 (3x damage taken) the entry expires
// int(30 x 3 + 0.5) = 90 frames after the step and 100 frames later the Defense list is back to 0. With a
// Battlefield_Modifier Disable_Reinforcement_Vulnerability applied for the landing owner (here the team members' own
// Ground_Automatic ability, Apply_To_All_Allies), the team step adds no entry (the gate 0x527f00).
// ledger: verifies GameConstants.Elevated_Vulnerability_Duration
// ledger: verifies GameConstants.Elevated_Vulnerability_Factor
// ledger: verifies Battlefield_Modifier_Ability.Disable_Reinforcement_Vulnerability
void test_elevated_vulnerability() {
    g_temp_prefix = "alamo_sim_r3g_tests_mcx4_vuln";
    g_constants_extra = kFocVulnerability;
    auto d = make_data(false, false, false, false, false, false, false, false, false, false, false, true);
    const UnloadRun a = run_unload(*d, false);
    std::printf("  mcx4 elevated vulnerability: dropped %d, team step +%d, %zu member(s), %zu with the entry (value %.2f, "
                "expiry %u = step %u + %u), Defense 100 frames later %.2f\n",
                a.dropped, a.team0, a.members, a.with_entry, static_cast<double>(a.value), a.expiry, a.step_frame,
                a.expiry - a.step_frame, static_cast<double>(a.defense_after));
    CHECK(a.dropped && a.members > 0 && a.with_entry == a.members);
    CHECK(a.value == -2.0f && a.expiry >= a.step_frame + 89 && a.expiry <= a.step_frame + 90);
    CHECK(a.defense_after == 0.0f);
    g_temp_prefix = "alamo_sim_r3g_tests_mcx4_novuln";
    g_types_patch = disable_vulnerability_patch;
    auto g = make_data(false, false, false, false, false, false, false, false, false, false, false, true);
    g_types_patch = nullptr;
    g_constants_extra = nullptr;
    const UnloadRun n = run_unload(*g, false);
    std::printf("  mcx4 Disable_Reinforcement_Vulnerability: team step +%d, %zu member(s), %zu with the entry\n", n.team0,
                n.members, n.with_entry);
    CHECK(n.dropped && n.members > 0 && n.with_entry == 0);
}

// MCX4_T10_RE_ANSWERS Â§19, A1_READINGS Â§35.2 state 4 (clearance 0x642ef0) [H]: in a skirmish a timed landing waits at least
// Skirmish_Reinforcement_Delay_Frames (ctor and FoC 90; the fixture sets none) after its attach before the footprint test,
// so its first team step comes 89 frames later than in a campaign battle (clearance at +90 instead of +1).
// ledger: verifies GameConstants.Skirmish_Reinforcement_Delay_Frames
void test_skirmish_landing_delay() {
    g_temp_prefix = "alamo_sim_r3g_tests_mcx4_delay";
    auto d = make_data(false, false, false, false, false, false, false, false, false, false, false, true);
    const UnloadRun c = run_unload(*d, false);
    const UnloadRun s = run_unload(*d, true);
    std::printf("  mcx4 skirmish landing delay: campaign team step +%d, skirmish +%d\n", c.team0, s.team0);
    CHECK(c.dropped && s.dropped && c.team0 > 0 && s.team0 == c.team0 + 89);
}

// MCX4_T10_RE_ANSWERS Â§16 / Â§18 (0x29f270) [H]: the death clone of a dying Infantry type persists for
// Override_Death_Persistence_Duration, not its own Death_Persistence_Duration. The crushed trooper's S10_Trooper_Crush_Clone
// (5 s of its own, primary clone object) goes after the override (1 s here) plus the default Death_Fade_Time 0.25 s:
// int(30 x 1) + int(30 x 0.25) = 37 frames, not 157.
// ledger: verifies GameConstants.Override_Death_Persistence_Duration
std::string persist_patch(std::string t) {
    // crush_patch with the clones' HIDE_WHEN_FOGGED in the generic <Behavior> set, so they keep the primary path (a clone
    // object the battle removes at its planned frame; death_clone_corpse_path reads the generic set only).
    t = crush_patch(std::move(t));
    for (size_t p = t.find("<LandBehavior>HIDE_WHEN_FOGGED</LandBehavior>"); p != std::string::npos;
         p = t.find("<LandBehavior>HIDE_WHEN_FOGGED</LandBehavior>", p))
        t.replace(p, 45, "<Behavior>HIDE_WHEN_FOGGED</Behavior>");
    return t;
}

void test_death_persistence_override() {
    g_temp_prefix = "alamo_sim_r3g_tests_mcx4_persist";
    g_types_patch = persist_patch;
    g_constants_extra = kFocVulnerability;
    auto d = make_data();
    g_types_patch = nullptr;
    g_constants_extra = nullptr;
    const objects::TypeIndex trooper = d->types.resolve_name("S10_Trooper");
    objects::ObjectId victim = objects::kNoObjectId, crusher = objects::kNoObjectId;
    uint32_t crushed = 0;
    int gone = -1;
    size_t pending = 0;
    land_battle(*d, nullptr, 600, [&](TacticalBattle& b, TacticalMode& tm, SimHost&) {
        objects::ObjectStore& st = tm.primary();
        if (b.frame() < 2) return true;
        if (crushed == 0) {
            for (const objects::ObjectHandle h : st.all_objects()) {
                if (!st.alive(h) || !b.combat().has_unit(st.id(h)) || !b.combat().alive(st.id(h))) continue;
                if (victim == objects::kNoObjectId && st.type(h) == trooper) victim = st.id(h);
                else if (crusher == objects::kNoObjectId) crusher = st.id(h);
            }
            const bool ok = victim != objects::kNoObjectId && crusher != objects::kNoObjectId && alamo::sim::TacticalBattleTestAccess::crush(b, crusher, victim);
            if (!ok) std::printf("  mcx4 death persistence override: victim %d crusher %d, crush refused\n", victim, crusher);
            if (!ok) return false;
            crushed = b.frame();
            return true;
        }
        if (pending == 0) {  // the clone is made when the death is processed (this or a later tick)
            pending = b.death_clones_pending();
            if (pending > 0) crushed = b.frame();
        } else if (b.death_clones_pending() < pending) {
            gone = static_cast<int>(b.frame() - crushed);
            return false;
        }
        return b.frame() < crushed + 300;
    });
    std::printf("  mcx4 death persistence override: clone pending %zu after the crush, removed +%d\n", pending, gone);
    CHECK(pending > 0 && gone >= 36 && gone <= 39);
}

// #221 (0x58cf90 phase 2 from the behaviour-detach hook 0x58d830, traced in PR #218 [M]): a death clone whose type lists
// Death_Explosions_End spawns one entry when it is deleted, at its position plus the type's half extents 0x371be0
// (Custom_Hard 3 x 2 here) turned by its facing yaw and (#358) lifted by its Ranged_Target_Z_Adjust (default 6), and goes
// when its persistence ends without Death_Fade_Time: int(30 x 1) = 30 frames after the crush instead of 37. One entry takes
// no draw; two take one synced int(0, 1).
// ledger: verifies GameObjectType.Death_Explosions_End
struct EndBoomRun {
    int gone = -1;                       // frames from the clone's appearance to its removal
    size_t booms = 0;                    // S10_End_Boom_* objects alive on the removal tick
    Vec3 boom_at{}, expect_at{};         // the explosion's position, the clone position + the turned extents
    uint64_t draws_before = 0, draws_after = 0;  // synced draws before / after the removal tick
};

// `anim`: with the animation service attached; `drop`: end the clones as the battle's end does, one tick after the clone
// appears (gone = -2, booms counted on that tick).
EndBoomRun run_end_boom(const char* list, bool anim = false, bool drop = false) {
    g_temp_prefix = "alamo_sim_r3g_tests_end_boom";
    static std::string s_list;  // g_types_patch is a plain function pointer
    s_list = list;
    g_types_patch = [](std::string t) {
        t = persist_patch(std::move(t));
        const std::string at = "<GroundInfantry Name=\"S10_Trooper_Crush_Clone\">";
        if (const size_t p = t.find(at); p != std::string::npos)
            t.insert(p + at.size(), (s_list.empty() ? std::string() : "<Death_Explosions_End>" + s_list + "</Death_Explosions_End>") +
                                        "<Custom_Hard_XExtent>3</Custom_Hard_XExtent><Custom_Hard_YExtent>2</Custom_Hard_YExtent>");
        const size_t end = t.find("</S10>");
        if (end != std::string::npos)
            t.insert(end, " <Particle Name=\"S10_End_Boom_A\"><Particle_Lifetime_Frames>20</Particle_Lifetime_Frames></Particle>\n"
                          " <Particle Name=\"S10_End_Boom_B\"><Particle_Lifetime_Frames>20</Particle_Lifetime_Frames></Particle>\n");
        return t;
    };
    g_constants_extra = kFocVulnerability;
    auto d = make_data();
    g_types_patch = nullptr;
    g_constants_extra = nullptr;
    EndBoomRun out;
    const objects::TypeIndex trooper = d->types.resolve_name("S10_Trooper"), clone_t = d->types.resolve_name("S10_Trooper_Crush_Clone");
    const objects::TypeIndex boom_a = d->types.resolve_name("S10_End_Boom_A"), boom_b = d->types.resolve_name("S10_End_Boom_B");
    CHECK(clone_t != objects::kNone && boom_a != objects::kNone && boom_b != objects::kNone);
    objects::ObjectId victim = objects::kNoObjectId, crusher = objects::kNoObjectId, clone = objects::kNoObjectId;
    uint32_t made = 0;
    bool crushed = false;
    Vec3 clone_pos{}, clone_face{};
    SimAnimation animation(d->types, *d->files);
    land_battle(*d, anim ? &animation : nullptr, 600, [&](TacticalBattle& b, TacticalMode& tm, SimHost& host) {
        objects::ObjectStore& st = tm.primary();
        if (b.frame() < 2) return true;
        if (!crushed) {
            for (const objects::ObjectHandle h : st.all_objects()) {
                if (!st.alive(h) || !b.combat().has_unit(st.id(h)) || !b.combat().alive(st.id(h))) continue;
                if (victim == objects::kNoObjectId && st.type(h) == trooper) victim = st.id(h);
                else if (crusher == objects::kNoObjectId) crusher = st.id(h);
            }
            crushed = victim != objects::kNoObjectId && crusher != objects::kNoObjectId && alamo::sim::TacticalBattleTestAccess::crush(b, crusher, victim);
            return crushed;
        }
        if (clone == objects::kNoObjectId) {  // the clone object appears when the death is processed
            for (const objects::ObjectHandle h : st.all_objects())
                if (st.alive(h) && st.type(h) == clone_t) {
                    clone = st.id(h);
                    clone_pos = st.position(h);
                    clone_face = st.facing(h);
                    made = b.frame();
                }
            out.draws_before = host.random().synced().draws();
            return b.frame() < 300;
        }
        const objects::ObjectHandle ch = st.find(clone);
        if (drop && st.alive(ch)) {
            alamo::sim::TacticalBattleTestAccess::drop_death_clones(b, tm);
            out.gone = st.alive(st.find(clone)) ? -1 : -2;
            out.draws_after = out.draws_before;  // not measured here
            for (const objects::ObjectHandle h : st.all_objects())
                if (st.alive(h) && (st.type(h) == boom_a || st.type(h) == boom_b)) ++out.booms;
            return false;
        }
        if (st.alive(ch)) {
            out.draws_before = host.random().synced().draws();
            return b.frame() < made + 300;
        }
        out.gone = static_cast<int>(b.frame() - made);
        out.draws_after = host.random().synced().draws();
        for (const objects::ObjectHandle h : st.all_objects())
            if (st.alive(h) && (st.type(h) == boom_a || st.type(h) == boom_b)) {
                ++out.booms;
                out.boom_at = st.position(h);
            }
        const float yaw = std::atan2(clone_face.y, clone_face.x);
        out.expect_at = {clone_pos.x + 3.0f * std::cos(yaw) - 2.0f * std::sin(yaw), clone_pos.y + 3.0f * std::sin(yaw) + 2.0f * std::cos(yaw),
                         clone_pos.z + 6.0f};  // #358: + the clone type's Ranged_Target_Z_Adjust (default 6.0)
        return false;
    });
    std::printf("  #221 Death_Explosions_End \"%s\": clone removed +%d, %zu explosion(s) at (%.2f %.2f %.2f), expected (%.2f %.2f %.2f), "
                "removal-tick draws %llu\n",
                list, out.gone, out.booms, static_cast<double>(out.boom_at.x), static_cast<double>(out.boom_at.y),
                static_cast<double>(out.boom_at.z), static_cast<double>(out.expect_at.x), static_cast<double>(out.expect_at.y),
                static_cast<double>(out.expect_at.z), static_cast<unsigned long long>(out.draws_after - out.draws_before));
    return out;
}

void test_death_explosions_end() {
    const EndBoomRun none = run_end_boom("");
    const EndBoomRun one = run_end_boom("S10_End_Boom_A");
    const EndBoomRun two = run_end_boom("S10_End_Boom_A, S10_End_Boom_B");
    // Without the list: the Death_Fade_Time 0.25 s stays (int(30 x 1) + int(30 x 0.25) = 37 frames) and nothing spawns.
    CHECK(none.gone >= 36 && none.gone <= 39 && none.booms == 0);
    // With it: removed 7 frames sooner, one explosion at the turned extents.
    CHECK(one.gone == none.gone - 7 && one.booms == 1);
    CHECK(std::fabs(one.boom_at.x - one.expect_at.x) < 1e-3f && std::fabs(one.boom_at.y - one.expect_at.y) < 1e-3f &&
          one.boom_at.z == one.expect_at.z);
    CHECK(two.gone == one.gone && two.booms == 1);
    // Same battle up to the removal; the two-entry list takes exactly one more synced draw on the removal tick.
    CHECK(two.draws_before == one.draws_before);
    CHECK(two.draws_after - two.draws_before == one.draws_after - one.draws_before + 1);
    // The battle's end drops the clone without a spawn [port].
    const EndBoomRun dropped = run_end_boom("S10_End_Boom_A", false, true);
    CHECK(dropped.gone == -2 && dropped.booms == 0);
#ifdef ALAMO_SIM_HAVE_ANIM
    // With the animation service: the same removal frame, explosion and draws (the battle plans the clone's death).
    const EndBoomRun animated = run_end_boom("S10_End_Boom_A, S10_End_Boom_B", true);
    CHECK(animated.gone == two.gone && animated.booms == 1 && animated.boom_at.x == two.boom_at.x && animated.boom_at.y == two.boom_at.y);
    CHECK(animated.draws_after - animated.draws_before == two.draws_after - two.draws_before);
#endif
}

// #1169 (TACTICAL_GAPS Â§4.2, SpaceMode vf80 0x4d6fd0 [H]): a human space Reinforce runs the AI's drop test, fog off: refused
// outside the playable box, inside the enemy star base's Reinforcement_Prevention_Radius, and on a point a moving ship's
// occupancy track crosses within the sweep window; accepted on a clear point. [port] an arrival reserves no track until
// hyperspace-in is modelled (#1171), so the sweep is shown with a moving ship.
std::string prevention_patch(std::string t) {
    const std::string at = "<StarBase Name=\"S10_Star_Base_1\">";
    if (const size_t p = t.find(at); p != std::string::npos)
        t.insert(p + at.size(), "<Reinforcement_Prevention_Radius>1200</Reinforcement_Prevention_Radius>");
    // an explicit Space_Layer: unset, the movement track defaults to the frigate layer (2) and the drop test to 4
    const std::string fr = "<SpaceUnit Name=\"S10_Frigate\">";
    if (const size_t p = t.find(fr); p != std::string::npos) t.insert(p + fr.size(), "<Space_Layer>Corvette</Space_Layer>");
    return t;
}

void test_space_drop_validity() {
    g_temp_prefix = "alamo_sim_r3g_tests_space_drop";
    g_types_patch = prevention_patch;
    auto d = make_data();
    g_types_patch = nullptr;
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d->types, js, cfg);
    galactic::GalacticSetup setup = make_setup(*d, false);
    for (int i = 0; i < 3; ++i) setup.forces.push_back({1, 2, type_of(*d, "S10_Corvette")});
    galactic::GalacticSim* gs = host.start_galactic(d->rules, std::move(setup));
    CHECK(gs != nullptr);
    if (!gs) return;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 600;
    opt.battle.order_interval = 0;
    opt.battle.fog = false;  // the prevention radius holds with fog off too
    CampaignBattles battles(host, d->crules, *d->catalog,
                            [](const std::string& name, terrain::MapData& m) {
                                if (name != "S10_Space_B") return false;
                                m = space_map();
                                return true;
                            },
                            opt);
    CHECK(battles.attach(nullptr));
    const std::vector<uint32_t> uf = gs->fleets_at(2, 1);
    if (!uf.empty()) CHECK(gs->move_fleet(1, uf[0], 1) == commands::RejectReason::None);
    using R = commands::RejectReason;
    bool killed = false, done = false, have_base = false, have_clear = false, moving = false;
    Vec3 sweep_at{};
    objects::ObjectId mover = objects::kNoObjectId;
    int waited = 0;
    R outside = R::None, prevented = R::None, clear = R::QueueFull, swept = R::None;
    bool outside_ok = true, prevented_ok = true, clear_ok = false, swept_ok = true;
    for (uint64_t t = 0; t < 3000 && !done; ++t) {
        host.tick_once();
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm || b->frame() < 1 || b->finished()) continue;
        objects::ObjectStore& st = tm->primary();
        auto& cs = const_cast<tactical::combat::CombatSystem&>(b->combat());
        if (!killed) {  // room for the reserves under the unit cap
            int n = 0;
            for (const objects::ObjectHandle h : st.owned_by(1))
                if (n < 2 && st.alive(h) && cs.has_unit(st.id(h)) && cs.alive(st.id(h)) && b->script_damage(*tm, st.id(h), 1.0e9f, false))
                    ++n;
            killed = n > 0;
            continue;
        }
        const auto r = b->reserves(1);
        if (moving) {  // once the mover's planned track covers the point ahead of it (the plan lands within a few ticks)
            if (r.empty() || ++waited > 60) {
                done = true;
                continue;
            }
            const auto mp = b->movement().view(mover).pos;  // the point the mover occupies now
            sweep_at = {mp.x, mp.y, 0.0f};
            swept_ok = b->reinforce_point_ok(*tm, 1, r[0].galactic_id, sweep_at.x, sweep_at.y);
            if (swept_ok) continue;
            swept = b->order_reinforce(*tm, 1, r[0].galactic_id, sweep_at.x, sweep_at.y, host.random().synced());
            std::printf("  #1169 swept after %d frame(s)\n", waited);
            done = true;
            continue;
        }
        if (r.size() < 2) break;
        const tactical::Aabb& bb = tm->bounds();
        Vec3 base{};
        const objects::TypeIndex sbt = tm->types().resolve_name("S10_Star_Base_1");
        for (const objects::ObjectHandle h : st.all_objects())
            if (st.active(h) && st.type(h) == sbt && st.owner(h) == 0) {
                base = st.position(h);
                have_base = true;
            }
        if (!have_base) break;
        // a clear point: inside the box, outside the prevention radius
        Vec3 c{};
        have_clear = false;
        for (float y = bb.min.y + 200.0f; y < bb.max.y && !have_clear; y += 250.0f)
            for (float x = bb.min.x + 200.0f; x < bb.max.x; x += 250.0f) {
                const float dx = x - base.x, dy = y - base.y;
                if (dx * dx + dy * dy < 2000.0f * 2000.0f) continue;
                if (!b->reinforce_point_ok(*tm, 1, r[0].galactic_id, x, y)) continue;
                c = {x, y, 0.0f};
                have_clear = true;
                break;
            }
        if (!have_clear) break;
        const float ox = bb.max.x + 500.0f, oy = (bb.min.y + bb.max.y) * 0.5f;
        outside_ok = b->reinforce_point_ok(*tm, 1, r[0].galactic_id, ox, oy);
        outside = b->order_reinforce(*tm, 1, r[0].galactic_id, ox, oy, host.random().synced());
        prevented_ok = b->reinforce_point_ok(*tm, 1, r[0].galactic_id, base.x + 300.0f, base.y);
        prevented = b->order_reinforce(*tm, 1, r[0].galactic_id, base.x + 300.0f, base.y, host.random().synced());
        clear_ok = true;
        clear = b->order_reinforce(*tm, 1, r[0].galactic_id, c.x, c.y, host.random().synced());
        if (clear == R::QueueFull) continue;
        // a player 1 ship far from the star base moves 1500 along +x / -x (toward the box centre); the point 300 ahead
        for (const objects::ObjectHandle h : st.owned_by(1))
            if (st.alive(h) && cs.has_unit(st.id(h)) && cs.alive(st.id(h))) {
                const Vec3 p = st.position(h);
                const float dir = p.x > (bb.min.x + bb.max.x) * 0.5f ? -1.0f : 1.0f;
                const float bdx = p.x + dir * 300.0f - base.x, bdy = p.y - base.y;
                if (bdx * bdx + bdy * bdy < 2000.0f * 2000.0f) continue;
                mover = st.id(h);
                sweep_at = {p.x + dir * 300.0f, p.y, 0.0f};
                tactical::movement::MoveOrder o;
                o.units = {mover};
                o.destination = {p.x + dir * 1500.0f, p.y};
                b->movement_system()->move(o, host.random().synced(), b->frame());
                break;
            }
        if (mover == objects::kNoObjectId) break;
        moving = true;
    }
    std::printf("  #1169 space drop: outside %d (ok %d), prevention %d (ok %d), clear %d (ok %d), swept %d (ok %d)\n",
                static_cast<int>(outside), outside_ok ? 1 : 0, static_cast<int>(prevented), prevented_ok ? 1 : 0, static_cast<int>(clear),
                clear_ok ? 1 : 0, static_cast<int>(swept), swept_ok ? 1 : 0);
    CHECK(done && have_base && have_clear && mover != objects::kNoObjectId);
    CHECK(outside == R::InvalidPosition && !outside_ok);
    CHECK(prevented == R::InvalidPosition && !prevented_ok);
    CHECK(clear == R::None && clear_ok);
    CHECK(swept == R::InvalidPosition && !swept_ok);
}

// MCX4_T10_RE_ANSWERS Â§16a addendum [H]: the space reinforcement drop 0x2bf2d0 ends with Apply_Elevated_Vulnerability on
// every arriving unit (no gate), with the space pair: FoC Space_Elevated_Vulnerability_Duration 5 s /
// Space_Elevated_Vulnerability_Factor -3.0 (4x damage taken), so the entry expires 150 frames after the drop. Player 1's
// extra corvettes wait in the pool (unit cap); one of its fleet units is removed first to make room.
// ledger: verifies GameConstants.Space_Elevated_Vulnerability_Duration
// ledger: verifies GameConstants.Space_Elevated_Vulnerability_Factor
void test_space_reinforcement_vulnerability() {
    g_temp_prefix = "alamo_sim_r3g_tests_mcx4_space";
    g_constants_extra = kFocVulnerability;
    auto d = make_data();
    g_constants_extra = nullptr;
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d->types, js, cfg);
    galactic::GalacticSetup setup = make_setup(*d, false);
    for (int i = 0; i < 3; ++i) setup.forces.push_back({1, 2, type_of(*d, "S10_Corvette")});
    galactic::GalacticSim* gs = host.start_galactic(d->rules, std::move(setup));
    CHECK(gs != nullptr);
    if (!gs) return;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 600;
    opt.battle.order_interval = 0;  // no stand-in orders
    CampaignBattles battles(host, d->crules, *d->catalog,
                            [](const std::string& name, terrain::MapData& m) {
                                if (name != "S10_Space_B") return false;
                                m = space_map();
                                return true;
                            },
                            opt);
    CHECK(battles.attach(nullptr));
    const std::vector<uint32_t> uf = gs->fleets_at(2, 1);
    if (!uf.empty()) CHECK(gs->move_fleet(1, uf[0], 1) == commands::RejectReason::None);
    static const uint32_t kElevated = name_crc("Elevated_Vulnerability");
    bool killed = false, dropped = false;
    uint32_t drop_frame = 0;
    objects::ObjectId max_before = 0;
    size_t units = 0, with_entry = 0;
    float value = 0.0f;
    uint32_t expiry = 0;
    for (uint64_t t = 0; t < 3000 && !dropped; ++t) {
        host.tick_once();
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm || b->frame() < 1 || b->finished()) continue;
        objects::ObjectStore& st = tm->primary();
        auto& cs = const_cast<tactical::combat::CombatSystem&>(b->combat());
        if (!killed) {
            if (b->fog()) alamo::sim::TacticalBattleTestAccess::fog(*b)->reveal_all(1);  // the space drop validity refuses a fogged point
            for (const objects::ObjectHandle h : st.owned_by(1))
                if (st.alive(h) && cs.has_unit(st.id(h)) && cs.alive(st.id(h))) {
                    killed = b->script_damage(*tm, st.id(h), 1.0e9f, false);
                    break;
                }
            continue;
        }
        const auto r = b->reserves(1);
        if (r.empty()) {
            std::printf("  mcx4 space reinforcement: no reserve of player 1 at frame %u\n", b->frame());
            break;
        }
        max_before = 0;
        for (const objects::ObjectHandle h : st.all_objects()) max_before = std::max(max_before, st.id(h));
        if (const commands::RejectReason rr = b->order_reinforce(*tm, 1, r[0].galactic_id, 0.0f, 0.0f, host.random().synced());
            rr != commands::RejectReason::None) {
            if (b->frame() % 100 == 0) std::printf("  mcx4 space reinforcement: frame %u refused %d\n", b->frame(), static_cast<int>(rr));
            continue;
        }
        dropped = true;
        drop_frame = b->frame();
        for (const objects::ObjectHandle h : st.owned_by(1)) {
            if (!st.alive(h) || st.id(h) <= max_before || !cs.has_unit(st.id(h))) continue;
            ++units;
            if (const tactical::combat::ModifierSet* m = cs.unit_modifiers(st.id(h)))
                for (const tactical::combat::ModifierEntry& e : m->entries())
                    if (e.source_crc == kElevated && e.list == static_cast<uint8_t>(tactical::combat::ModList::Defense)) {
                        ++with_entry;
                        value = e.value;
                        expiry = e.expiry;
                    }
        }
    }
    std::printf("  mcx4 space reinforcement: killed %d, dropped %d at %u, %zu unit(s), %zu with the entry (value %.2f, expiry +%u)\n",
                killed, dropped, drop_frame, units, with_entry, static_cast<double>(value), expiry - drop_frame);
    CHECK(killed && dropped && units > 0 && with_entry == units);
    CHECK(value == -3.0f && expiry >= drop_frame + 149 && expiry <= drop_frame + 150);
}

// MCX4_T09_RE_ANSWERS Q10 [H]: Income_Stream_Ability / Income_Stream_Mod_Ability as parse_income_stream reads them (the
// validator 0x703d00 / 0x704880 and the create 0x703990), the fold 0x33fb70, the per-frame pay 0x6951a0 with the effective
// interval 0x694b30, the share modes 0x694ba0 / 0x694e90 and the mod filter of apply 0x703fe0.
// ledger: verifies Income_Stream_Ability.Split_Favors_Owner
// ledger: verifies Income_Stream_Ability.Full_Amount_To_Everyone
// ledger: verifies Income_Stream_Ability.Owner_Income_Percentage
// ledger: verifies Income_Stream_Mod_Ability.Interval_Multiplier
// ledger: verifies Income_Stream_Mod_Ability.Affects_All_Allied_Sources
std::string income_patch(std::string t) {
    const size_t end = t.find("</S10>");
    if (end != std::string::npos)
        t.insert(end,
                 // favours the owner with a percentage >= 1 (clamped to 0.99); a mod on itself: m 2, im <= 0 (-> 1.0)
                 " <SpaceUnit Name=\"S10_Inc_Favor\"><Abilities SubObjectList=\"Yes\"><Income_Stream_Ability Name=\"I1\">"
                 "<Base_Income_Value>50</Base_Income_Value><Base_Interval_In_Secs>10</Base_Interval_In_Secs>"
                 "<Split_Income_With_Allies>Yes</Split_Income_With_Allies><Split_Favors_Owner>Yes</Split_Favors_Owner>"
                 "<Owner_Income_Percentage>1.5</Owner_Income_Percentage></Income_Stream_Ability>"
                 "<Income_Stream_Mod_Ability Name=\"M1\"><Income_Multiplier>2.0</Income_Multiplier>"
                 "<Interval_Multiplier>0</Interval_Multiplier><Stacking_Category>3</Stacking_Category>"
                 "<Target_Stream_Source>S10_Inc_Favor</Target_Stream_Source>"
                 "<Affects_All_Allied_Sources>Yes</Affects_All_Allied_Sources></Income_Stream_Mod_Ability></Abilities></SpaceUnit>\n"
                 // both share flags: the validator clears both (mode 0); an interval mod 0.5 on another source, own only
                 " <SpaceUnit Name=\"S10_Inc_Both\"><Abilities SubObjectList=\"Yes\"><Income_Stream_Ability Name=\"I2\">"
                 "<Base_Income_Value>30</Base_Income_Value><Base_Interval_In_Secs>5</Base_Interval_In_Secs>"
                 "<Split_Income_With_Allies>Yes</Split_Income_With_Allies><Split_Favors_Owner>Yes</Split_Favors_Owner>"
                 "<Full_Amount_To_Everyone>Yes</Full_Amount_To_Everyone></Income_Stream_Ability>"
                 "<Income_Stream_Mod_Ability Name=\"M2\"><Interval_Multiplier>0.5</Interval_Multiplier>"
                 "<Target_Stream_Source>S10_Inc_Favor</Target_Stream_Source>"
                 "<Affects_All_Allied_Sources>No</Affects_All_Allied_Sources></Income_Stream_Mod_Ability></Abilities></SpaceUnit>\n"
                 // full amount to everyone; favours the owner without split (cleared, percentage 0)
                 " <SpaceUnit Name=\"S10_Inc_Full\"><Abilities SubObjectList=\"Yes\"><Income_Stream_Ability Name=\"I3\">"
                 "<Base_Income_Value>10</Base_Income_Value><Base_Interval_In_Secs>1</Base_Interval_In_Secs>"
                 "<Split_Income_With_Allies>Yes</Split_Income_With_Allies><Full_Amount_To_Everyone>Yes</Full_Amount_To_Everyone>"
                 "</Income_Stream_Ability></Abilities></SpaceUnit>\n"
                 " <SpaceUnit Name=\"S10_Inc_Solo\"><Abilities SubObjectList=\"Yes\"><Income_Stream_Ability Name=\"I4\">"
                 "<Base_Income_Value>10</Base_Income_Value><Base_Interval_In_Secs>1</Base_Interval_In_Secs>"
                 "<Split_Favors_Owner>Yes</Split_Favors_Owner><Owner_Income_Percentage>0.5</Owner_Income_Percentage>"
                 "</Income_Stream_Ability></Abilities></SpaceUnit>\n");
    return t;
}

void test_income_streams() {
    g_temp_prefix = "alamo_sim_r3g_tests_mcx4_income";
    g_types_patch = income_patch;
    auto d = make_data();
    g_types_patch = nullptr;
    const auto ty = [&](const char* n) { return static_cast<uint32_t>(d->types.resolve_name(n)); };
    const uint32_t favor_t = ty("S10_Inc_Favor");
    const IncomeStreamDef favor = parse_income_stream(d->types, favor_t), both = parse_income_stream(d->types, ty("S10_Inc_Both"));
    const IncomeStreamDef full = parse_income_stream(d->types, ty("S10_Inc_Full")), solo = parse_income_stream(d->types, ty("S10_Inc_Solo"));
    std::printf("  mcx4 income parse: favor split %d mode %u share %.2f mods %zu (m %.1f im %.1f cat %d all %d); both mode %u; "
                "full mode %u; solo mode %u share %.2f\n",
                favor.split, favor.mode, static_cast<double>(favor.owner_share), favor.mods.size(),
                favor.mods.empty() ? 0.0 : static_cast<double>(favor.mods[0].multiplier),
                favor.mods.empty() ? 0.0 : static_cast<double>(favor.mods[0].interval), favor.mods.empty() ? -1 : favor.mods[0].category,
                favor.mods.empty() ? 0 : favor.mods[0].all_allied, both.mode, full.mode, solo.mode, static_cast<double>(solo.owner_share));
    CHECK(favor.value == 50.0f && favor.interval == 10.0f && favor.split && favor.mode == 1 && favor.owner_share == 0.99f);
    CHECK(favor.mods.size() == 1 && favor.mods[0].target_type == favor_t && favor.mods[0].multiplier == 2.0f &&
          favor.mods[0].interval == 1.0f && favor.mods[0].category == 3 && favor.mods[0].all_allied);
    CHECK(both.mode == 0 && both.split && both.mods.size() == 1 && both.mods[0].interval == 0.5f && !both.mods[0].all_allied);
    CHECK(full.mode == 2 && full.split);
    CHECK(solo.mode == 0 && !solo.split && solo.owner_share == 0.0f);
    // Fold: per category the largest value, the maxima summed (0.2 / 0.4 in category 1 -> 0.4, plus 1.0 in category 0).
    const IncomeModEntry e1[] = {{1, 0.2f, 0.0f, 0.0f}, {1, 0.4f, 0.0f, 0.0f}, {0, 1.0f, 20.0f, 0.0f}};
    CHECK(income_fold(e1, 0) == 1.0f + 0.4f && income_fold(e1, 1) == 20.0f && income_fold(e1, 2) == 0.0f);
    // Pay: ((M + 1) x base + A) / I / FPS.
    CHECK(income_stream_pay(50.0f, 10.0f, {}) == 50.0f / 10.0f / 30.0f);
    CHECK(income_stream_pay(50.0f, 10.0f, e1) == ((1.4f + 1.0f) * 50.0f + 20.0f) / 10.0f / 30.0f);
    // Interval_Multiplier: im - 1 in the interval map; 0.5 halves the interval, 2.0 doubles it, the floor is 1 s; two cuts
    // in one category: the larger im - 1 (the smaller cut) wins.
    const IncomeModEntry half[] = {{0, 0.0f, 0.0f, -0.5f}}, twice[] = {{0, 0.0f, 0.0f, 1.0f}}, deep[] = {{0, 0.0f, 0.0f, -0.95f}};
    const IncomeModEntry two_cuts[] = {{2, 0.0f, 0.0f, -0.5f}, {2, 0.0f, 0.0f, -0.25f}};
    CHECK(income_stream_pay(50.0f, 10.0f, half) == 50.0f / 5.0f / 30.0f);
    CHECK(income_stream_pay(50.0f, 10.0f, twice) == 50.0f / 20.0f / 30.0f);
    CHECK(income_stream_pay(50.0f, 10.0f, deep) == 50.0f / 1.0f / 30.0f);
    CHECK(income_stream_pay(50.0f, 10.0f, two_cuts) == 50.0f / 7.5f / 30.0f);
    // Shares of a 0.3 pay among recipients {0, 1, 2} of owner 0.
    const float pay = 0.3f;
    CHECK(income_share(2, 0.0f, 0, 1, 3, pay) == pay);                                  // Full_Amount_To_Everyone
    CHECK(income_share(1, 0.5f, 0, 0, 3, pay) == pay * 0.5f);                           // Split_Favors_Owner: owner s
    CHECK(income_share(1, 0.5f, 0, 2, 3, pay) == (pay - pay * 0.5f) / 3.0f);            // others (pay - s) / N, N with the owner
    CHECK(income_share(1, 0.99f, 0, 0, 3, pay) == pay * 0.99f);                         // Owner_Income_Percentage
    CHECK(income_share(1, 1.0f, 0, 1, 3, pay) == 0.0f);                                 // a share <= 0 is not paid
    CHECK(income_share(0, 0.0f, 0, 1, 3, pay) == pay / 3.0f);                           // equal split
    // Affects_All_Allied_Sources: without it only the stream owner's own mods; with it an ally's mod too, but only on a
    // stream that lists the mod owner as a recipient.
    const int32_t split_r[] = {0, 1}, solo_r[] = {0};
    IncomeModDef m;
    m.target_type = favor_t;
    CHECK(income_mod_applies(m, favor_t, 0, 0, solo_r) && !income_mod_applies(m, favor_t, 0, 1, split_r));
    CHECK(!income_mod_applies(m, favor_t + 1u, 0, 0, solo_r));
    m.all_allied = true;
    CHECK(income_mod_applies(m, favor_t, 0, 1, split_r) && !income_mod_applies(m, favor_t, 0, 1, solo_r));
}

// ---- #574: the tactical kill bounty (Bounty_On_Faction_Ability; 0x392600's tactical branch [H]) ----
// S10_Trooper gets Override_Bounty_SP 10 and three Bounty_On_Faction abilities aimed at the Empire: 1.5 and 0.5 in
// category 1 (the largest counts: 1.5), 0.25 in category 2 (summed: f = 1.75). Both sides field troopers (the Empire's
// defenders, player 0; the Underworld's invading squad, player 1).
std::string bounty_patch(std::string t) {
    const std::string at = "<GroundInfantry Name=\"S10_Trooper\">";
    if (const size_t p = t.find(at); p != std::string::npos)
        t.insert(p + at.size(),
                 "<Override_Bounty_SP>10</Override_Bounty_SP><Abilities SubObjectList=\"Yes\">"
                 "<Bounty_On_Faction_Ability Name=\"B1\"><Bounty_Percentage_Amount>1.5</Bounty_Percentage_Amount>"
                 "<Stacking_Category>1</Stacking_Category><Target_Faction_Names> EMPIRE, Rebel </Target_Faction_Names>"
                 "<Apply_To_All_Allies>No</Apply_To_All_Allies></Bounty_On_Faction_Ability>"
                 "<Bounty_On_Faction_Ability Name=\"B2\"><Bounty_Percentage_Amount>0.5</Bounty_Percentage_Amount>"
                 "<Stacking_Category>1</Stacking_Category><Target_Faction_Names>Empire</Target_Faction_Names></Bounty_On_Faction_Ability>"
                 "<Bounty_On_Faction_Ability Name=\"B3\"><Bounty_Percentage_Amount>0.25</Bounty_Percentage_Amount>"
                 "<Stacking_Category>2</Stacking_Category><Target_Faction_Names>Empire</Target_Faction_Names>"
                 "<Apply_To_All_Allies>Yes</Apply_To_All_Allies></Bounty_On_Faction_Ability></Abilities>");
    return t;
}

// The fold 0x527260 (per category the largest value, the categories summed) and the payment max(1, round(f x B)) [H]; the
// parse; then a land battle: the Underworld (1) crushes an Empire (0) trooper and is paid round(1.75 x 10) = 18 (17.5,
// half away from zero), nobody else; the Empire crushes an Underworld trooper and nobody is paid (no Empire-held ability
// names the Underworld).
// #725 (0x3615d0 [H]): the skirmish losing-team bonus.
// ledger: verifies GameConstants.Multiplayer_Losing_Team_Bonus_Credit_Percentage
void test_losing_team_bonus() {
    // teams: 0,1 -> team 0; 2 -> team 1; 3,4,5 -> team 2; 6 -> team 3
    const int team[] = {0, 0, 1, 2, 2, 2, 3};
    const auto allied = [&](int32_t a, int32_t b) { return team[a] == team[b]; };
    const auto yes = [](int32_t) { return true; };
    const auto near = [](float a, float b) { return std::fabs(a - b) < 1e-5f; };
    // three one-player teams, incomes 10 / 6 / 0: 0.32 and 0.80 (Multiplayer_Losing_Team_Bonus_Credit_Percentage 0.08)
    const auto one = [&](float a, float b, float c) {
        const LosingTeamPlayer p[] = {{0, a}, {2, b}, {3, c}};
        return losing_team_bonus(p, allied, 0.08f, yes);
    };
    auto r = one(10, 6, 0);
    CHECK(r.size() == 2 && r[0].first == 2 && near(r[0].second, 0.32f) && r[1].first == 3 && near(r[1].second, 0.8f));
    CHECK(one(0, 0, 0).empty() && one(5, 5, 5).empty());
    {  // two teams: nothing; a fourth alliance: nothing
        const LosingTeamPlayer two[] = {{0, 10}, {2, 0}};
        const LosingTeamPlayer four[] = {{0, 10}, {2, 0}, {3, 0}, {6, 0}};
        CHECK(losing_team_bonus(two, allied, 0.08f, yes).empty() && losing_team_bonus(four, allied, 0.08f, yes).empty());
    }
    {  // A = [6, 4], B = [7], C = [2, 1]: B 0.24; C's 0.56 split 1/3 / 2/3
        const LosingTeamPlayer p[] = {{0, 6}, {1, 4}, {2, 7}, {3, 2}, {4, 1}};
        r = losing_team_bonus(p, allied, 0.08f, yes);
        CHECK(r.size() == 3 && r[0].first == 2 && near(r[0].second, 0.24f) && near(r[1].second, 0.56f / 3.0f) &&
              near(r[2].second, 0.56f * 2.0f / 3.0f));
    }
    {  // a three-member group: each (1 - 1/3) of the pool (retail's overpay); all-zero incomes: 1/n each
        const LosingTeamPlayer p[] = {{0, 10}, {2, 10}, {3, 1}, {4, 1}, {5, 1}};
        r = losing_team_bonus(p, allied, 0.08f, yes);
        CHECK(r.size() == 3 && near(r[0].second, 0.56f * 2.0f / 3.0f));
        const LosingTeamPlayer z[] = {{0, 10}, {2, 10}, {3, 0}, {4, 0}, {5, 0}};
        r = losing_team_bonus(z, allied, 0.08f, yes);
        CHECK(r.size() == 3 && near(r[0].second, 0.8f / 3.0f));
    }
    {  // space: a group with no allied station gets nothing, the others are still paid
        const auto no_mid = [](int32_t first) { return first != 2; };
        const LosingTeamPlayer p[] = {{0, 10}, {2, 6}, {3, 0}};
        r = losing_team_bonus(p, allied, 0.08f, no_mid);
        CHECK(r.size() == 1 && r[0].first == 3);
    }
}

// #1240 (0x42e610 [H]): a build pad as the local player sees it.
// ledger: verifies GameObjectType.Hides_When_Built_On
// ledger: verifies GameObjectType.Visible_To_Enemies_When_Empty
void test_pad_hidden_from_local() {
    // occupied: Hides_When_Built_On alone decides, enemy or not
    CHECK(pad_hidden_from_local(true, true, true, false) && pad_hidden_from_local(true, true, false, true));
    CHECK(!pad_hidden_from_local(true, false, false, true));
    // empty: hidden only from an enemy, and only with Visible_To_Enemies_When_Empty No
    CHECK(pad_hidden_from_local(false, true, false, true));
    CHECK(!pad_hidden_from_local(false, true, false, false) && !pad_hidden_from_local(false, false, true, true));
}

void test_tactical_bounty() {
    const BountyEntry none[] = {{1, 0.0f}};
    const BountyEntry mixed[] = {{2, 0.25f}, {1, 1.5f}, {1, 0.5f}, {3, -0.5f}};
    CHECK(bounty_fold({}) == 0.0f && bounty_fold(none) == 0.0f);
    CHECK(bounty_fold(mixed) == 0.25f + 1.5f - 0.5f);
    CHECK(bounty_credits(1.75f, 10.0f) == 18 && bounty_credits(1.25f, 10.0f) == 13 && bounty_credits(0.01f, 10.0f) == 1);
    g_temp_prefix = "alamo_sim_r3g_tests_bounty";
    g_types_patch = bounty_patch;
    auto d = make_data();
    g_types_patch = nullptr;
    const objects::TypeIndex trooper = d->types.resolve_name("S10_Trooper");
    CHECK(trooper != objects::kNone);
    const std::vector<BountyOnFactionDef> defs = parse_bounty_on_faction(d->types, static_cast<uint32_t>(trooper));
    CHECK(defs.size() == 3);
    if (defs.size() == 3) {
        CHECK(defs[0].percentage == 1.5f && defs[0].category == 1 && !defs[0].all_allies);
        CHECK(defs[0].factions == (std::vector<std::string>{"empire", "rebel"}));
        CHECK(defs[2].percentage == 0.25f && defs[2].category == 2 && defs[2].all_allies);
    }
    std::vector<std::pair<int32_t, float>> paid;  // (player, credits) per Add_Credits
    std::vector<std::pair<int32_t, float>> first, second;
    uint32_t bounties = 0;
    std::vector<int64_t> by_player;  // #1150: the battle's bounty per player (the battle-end salvage)
    std::vector<alamo::sim::TacticalBattle::BountyPaid> feed;  // #664 the presentation feed after the first kill
    int stage = 0;  // 0 pick and kill 1; 1 kill 2; 2 read; 3 done
    objects::ObjectId trooper_of[2] = {objects::kNoObjectId, objects::kNoObjectId};
    objects::ObjectId other_of[2] = {objects::kNoObjectId, objects::kNoObjectId};
    // the deaths are processed by the next battle tick (consume_kill_events): each crush is read one tick later
    land_battle(*d, nullptr, 600, [&](TacticalBattle& b, TacticalMode& tm, SimHost&) {
        if (b.frame() < 2) return true;
        objects::ObjectStore& st = tm.primary();
        if (stage == 0) {
            b.set_credit_hooks([](int32_t) { return 0.0f; }, [&paid](int32_t p, float x) { paid.push_back({p, x}); });
            for (const objects::ObjectHandle h : st.all_objects()) {
                const objects::ObjectId id = st.id(h);
                const int32_t o = st.owner(h);
                if (!st.alive(h) || (o != 0 && o != 1) || !b.combat().has_unit(id) || !b.combat().alive(id)) continue;
                if (st.type(h) == trooper && trooper_of[o] == objects::kNoObjectId) trooper_of[o] = id;
                else if (other_of[o] == objects::kNoObjectId) other_of[o] = id;
            }
            CHECK(trooper_of[0] != objects::kNoObjectId && trooper_of[1] != objects::kNoObjectId);
            CHECK(other_of[0] != objects::kNoObjectId && other_of[1] != objects::kNoObjectId);
            if (trooper_of[0] == objects::kNoObjectId || trooper_of[1] == objects::kNoObjectId || other_of[0] == objects::kNoObjectId ||
                other_of[1] == objects::kNoObjectId)
                return false;
            paid.clear();
            CHECK(alamo::sim::TacticalBattleTestAccess::crush(b, other_of[1], trooper_of[0]));  // the Underworld kills an Empire trooper
            stage = 1;
            return true;
        }
        if (stage == 1) {
            feed.assign(b.records().bounties_paid().begin(), b.records().bounties_paid().end());
            first = paid;
            paid.clear();
            CHECK(alamo::sim::TacticalBattleTestAccess::crush(b, other_of[0], trooper_of[1]));  // the Empire kills an Underworld trooper
            stage = 2;
            return true;
        }
        second = paid;
        bounties = b.stats().bounties;
        by_player = b.stats().bounty_by_player;
        stage = 3;
        return false;
    });
    std::printf("  #574 tactical bounty: Empire trooper killed -> %zu payment(s)%s; Underworld trooper killed -> %zu payment(s); "
                "stats %u\n",
                first.size(), first.size() == 1 && first[0].first == 1 && first[0].second == 18.0f ? " (Underworld +18)" : "",
                second.size(), bounties);
    CHECK(stage == 3);
    CHECK(first.size() == 1 && first[0].first == 1 && first[0].second == 18.0f);
    CHECK(second.empty() && bounties == 1);
    CHECK(by_player.size() == 2 && by_player[0] == 0 && by_player[1] == 18);  // #1150
    // #664: the paid kill is in the feed once, for the paid player, with the amount and the victim's type.
    CHECK(feed.size() == 1 && feed[0].player == 1 && feed[0].amount == 18 && feed[0].type == static_cast<int32_t>(trooper));
}

// ---- #542: a non-fighting player's corruption upgrade pays its kill bounty (0x2a1eb0 / 0x392600 [H]) ----
// A fourth galactic player of the Underworld faction is allied with the invading Underworld (player 1) by faction. It is
// not in the battle, and its corruption upgrade S10_UW_Salvage (DUMMY_UPGRADE, Underworld, a Bounty_On_Faction 1.0 on
// the Empire) reaches the battle as an absent upgrade (CampaignBattles' list for the non-fighting players), so no object
// exists for it. When player 1 kills an Empire trooper (Override_Bounty_SP 10), player 3 is paid 10. Player 1 holds no
// ability and is not paid. Without the absent upgrade, nobody is paid; held by the Neutral player (not allied with the
// killer), it pays nothing.
// [port] The galactic side has no way to give a fourth player a per-planet list in this fixture: completed corruption
// credits first_corruption_player() (reveal.cpp), which is player 1 here. So the test sets the battle's list directly.
std::string absent_bounty_patch(std::string t) {
    const std::string at = "<GroundInfantry Name=\"S10_Trooper\">";
    if (const size_t p = t.find(at); p != std::string::npos) t.insert(p + at.size(), "<Override_Bounty_SP>10</Override_Bounty_SP>");
    if (const size_t e = t.find("</S10>"); e != std::string::npos)
        t.insert(e, " <UpgradeObject Name=\"S10_UW_Salvage\"><Behavior>DUMMY_UPGRADE</Behavior><Affiliation>Underworld</Affiliation>"
                    "<Abilities SubObjectList=\"Yes\"><Bounty_On_Faction_Ability Name=\"UW_Salvage\">"
                    "<Bounty_Percentage_Amount>1.0</Bounty_Percentage_Amount><Stacking_Category>1</Stacking_Category>"
                    "<Target_Faction_Names>Empire</Target_Faction_Names></Bounty_On_Faction_Ability></Abilities></UpgradeObject>\n");
    return t;
}

void test_absent_player_bounty() {
    g_temp_prefix = "alamo_sim_r3g_tests_absent_bounty";
    g_types_patch = absent_bounty_patch;
    auto d = make_data();
    g_types_patch = nullptr;
    const objects::TypeIndex trooper = d->types.resolve_name("S10_Trooper"), salvage = d->types.resolve_name("S10_UW_Salvage");
    CHECK(trooper != objects::kNone && salvage != objects::kNone);
    std::vector<std::pair<int32_t, float>> paid, without, with, enemy;
    int stage = 0;
    size_t salvage_objects = 0;
    objects::ObjectId victims[3] = {objects::kNoObjectId, objects::kNoObjectId, objects::kNoObjectId};
    objects::ObjectId killer = objects::kNoObjectId;
    land_battle(
        *d, nullptr, 600,
        [&](TacticalBattle& b, TacticalMode& tm, SimHost&) {
            if (b.frame() < 2) return true;
            objects::ObjectStore& st = tm.primary();
            if (stage == 0) {  // a kill with no absent upgrade
                b.set_credit_hooks([](int32_t) { return 0.0f; }, [&paid](int32_t p, float x) { paid.push_back({p, x}); });
                for (const objects::ObjectHandle h : st.all_objects()) {
                    if (!st.alive(h)) continue;
                    if (st.type(h) == salvage) ++salvage_objects;
                    const objects::ObjectId id = st.id(h);
                    if (!b.combat().has_unit(id) || !b.combat().alive(id)) continue;
                    if (st.owner(h) == 0 && st.type(h) == trooper) {
                        for (objects::ObjectId& v : victims)
                            if (v == objects::kNoObjectId) {
                                v = id;
                                break;
                            }
                    }
                    if (st.owner(h) == 1 && killer == objects::kNoObjectId) killer = id;
                }
                CHECK(victims[2] != objects::kNoObjectId && killer != objects::kNoObjectId);
                if (victims[2] == objects::kNoObjectId || killer == objects::kNoObjectId) return false;
                paid.clear();
                CHECK(alamo::sim::TacticalBattleTestAccess::crush(b, killer, victims[0]));
                stage = 1;
                return true;
            }
            if (stage == 1) {  // then player 3's absent upgrade, and a second kill
                without = paid;
                paid.clear();
                b.set_absent_upgrades({{3, static_cast<uint32_t>(salvage)}});
                CHECK(alamo::sim::TacticalBattleTestAccess::crush(b, killer, victims[1]));
                stage = 2;
                return true;
            }
            if (stage == 2) {  // the same upgrade held by the Neutral player (2), not allied with the killer: nothing
                with = paid;
                paid.clear();
                b.set_absent_upgrades({{2, static_cast<uint32_t>(salvage)}});
                CHECK(alamo::sim::TacticalBattleTestAccess::crush(b, killer, victims[2]));
                stage = 3;
                return true;
            }
            enemy = paid;
            stage = 4;
            return false;
        },
        false,
        [](galactic::GalacticSetup& s) {
            galactic::PlayerSetup u2 = s.players[1];  // a second Underworld player, not in the battle
            u2.ai = false;
            s.players.push_back(u2);
        });
    std::printf("  #542 absent bounty: salvage objects in the battle %zu; payments without the absent upgrade %zu, with it %zu%s, "
                "held by a player not allied with the killer %zu\n",
                salvage_objects, without.size(), with.size(),
                with.size() == 1 && with[0].first == 3 && with[0].second == 10.0f ? " (player 3 +10)" : "", enemy.size());
    CHECK(stage == 4);
    CHECK(enemy.empty());
    CHECK(salvage_objects == 0);  // no object for a player who is not fighting
    CHECK(without.empty());
    CHECK(with.size() == 1 && with[0].first == 3 && with[0].second == 10.0f);
}

// ---- #44 t01: the animation-timed abilities in a land battle ----
// R3J_Walker: a DEPLOY_TROOPERS walker (S10_Squad, bones B_Trooper_00 / _01) with a skeleton model (bones 20 above its
// origin, 10 to either side) and a Damage_Cable_Attack death clone (CA_DIE); R3J_Speeder: a FLYING_LOCOMOTOR speeder with
// the cable (FoC Snowspeeder's phases, range 10 - 1000). The tests give the defender (player 0) one each on S10_B.
std::string r3j_troopers_patch(std::string t) {
    const size_t end = t.find("</S10>");
    if (end == std::string::npos) return t;
    t.insert(end,
             " <GroundVehicle Name=\"R3J_Walker\"><Tactical_Health>100000</Tactical_Health><Max_Speed>1.0</Max_Speed>"
             "<AI_Combat_Power>100</AI_Combat_Power><CategoryMask>Vehicle</CategoryMask><MovementClass>Tracked</MovementClass>"
             "<Behavior>SELECTABLE</Behavior><Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living>"
             "<Land_Model_Name>R3J_Walker.alo</Land_Model_Name>"
             "<LandBehavior>ABILITY_COUNTDOWN, DEPLOY_TROOPERS, WALK_LOCOMOTOR</LandBehavior>"
             "<Custom_Soft_Footprint_Radius>10</Custom_Soft_Footprint_Radius>"
             "<Custom_Hard_XExtent>10</Custom_Hard_XExtent><Custom_Hard_YExtent>10</Custom_Hard_YExtent>"
             "<Unit_Abilities_Data SubObjectList=\"Yes\"><Unit_Ability><Type>DEPLOY_TROOPERS</Type>"
             "<Recharge_Seconds>20</Recharge_Seconds><Spawned_Object_Type>S10_Squad</Spawned_Object_Type>"
             "<Max_Num_Spawned_Objects>2</Max_Num_Spawned_Objects>"
             "<Owner_Attachment_Bone>B_Trooper_00, B_Trooper_01</Owner_Attachment_Bone></Unit_Ability></Unit_Abilities_Data>"
             "<Death_Clone>Damage_Cable_Attack, R3J_Walker_CA_Clone</Death_Clone></GroundVehicle>\n"
             " <GroundVehicle Name=\"R3J_Walker_CA_Clone\"><Variant_Of_Existing_Type>R3J_Walker</Variant_Of_Existing_Type>"
             "<Specific_Death_Anim_Type>CA_DIE</Specific_Death_Anim_Type><Death_Persistence_Duration>5</Death_Persistence_Duration>"
             "</GroundVehicle>\n"
             " <GroundVehicle Name=\"R3J_Speeder\"><Tactical_Health>5000</Tactical_Health><Max_Speed>3.0</Max_Speed>"
             "<AI_Combat_Power>50</AI_Combat_Power><CategoryMask>Air</CategoryMask><MovementClass>Speeder</MovementClass>"
             "<Behavior>SELECTABLE</Behavior><LandBehavior>ABILITY_COUNTDOWN, FLYING_LOCOMOTOR</LandBehavior>"
             "<Custom_Soft_Footprint_Radius>6</Custom_Soft_Footprint_Radius>"
             "<Custom_Hard_XExtent>6</Custom_Hard_XExtent><Custom_Hard_YExtent>6</Custom_Hard_YExtent>"
             "<Unit_Abilities_Data SubObjectList=\"Yes\"><Unit_Ability><Type>CABLE_ATTACK</Type><Recharge_Seconds>120</Recharge_Seconds>"
             "<GUI_Activated_Ability_Name>R3J_Cable</GUI_Activated_Ability_Name></Unit_Ability></Unit_Abilities_Data>"
             "<Abilities SubObjectList=\"Yes\"><Cable_Ability Name=\"R3J_Cable\"><Activation_Style>User_Input</Activation_Style>"
             "<Activation_Min_Range>10.0</Activation_Min_Range><Activation_Max_Range>1000.0</Activation_Max_Range>"
             "<Activation_Chance>1.0</Activation_Chance><Drop_Phase_Duration>110</Drop_Phase_Duration>"
             "<Pull_Phase_Duration>140</Pull_Phase_Duration><Paralyze_Phase_Duration>300</Paralyze_Phase_Duration>"
             "<Applicable_Unit_Types>R3J_Walker</Applicable_Unit_Types></Cable_Ability></Abilities></GroundVehicle>\n"
             " <GroundCompany Name=\"R3J_Speeder_Co\"><Company_Units>R3J_Speeder</Company_Units>"
             "<Population_Value>1</Population_Value></GroundCompany>\n"
             " <GroundCompany Name=\"R3J_Walker_Co\"><Company_Units>R3J_Walker</Company_Units>"
             "<Population_Value>1</Population_Value></GroundCompany>\n");
    return t;
}

void r3j_troopers_models(const fs::path& root) {
    const std::vector<uint8_t> alo = skeleton_alo({{"Root", {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}},
                                                   {"B_Trooper_00", {1, 0, 0, 10.0f, 0, 1, 0, 0, 0, 0, 1, 20.0f}},
                                                   {"B_Trooper_01", {1, 0, 0, -10.0f, 0, 1, 0, 0, 0, 0, 1, 20.0f}}});
    std::error_code ec;
    fs::create_directories(root / "Data/Art/Models", ec);
    std::ofstream f(root / "Data/Art/Models/R3J_Walker.alo", std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char*>(alo.data()), static_cast<std::streamsize>(alo.size()));
}

// #44 t01 (REMAINING_GAPS Â§5.2, R3G_ANIM_TIMED_RE Â§2): DEPLOY_TROOPERS through the battle host. The walker stands, so it
// deploys at once; with the synthetic clips (Drop Rope 31, Deploy Troopers 16, Lift Rope 31 frames on the walker, Rope
// Land 13 on the troopers, 30 fps) the two troopers spawn at their bones hanging from the walker (attached_to = the walker,
// attach_bone = their bone index), locked by the rope (Immobilised once, which the host turns into mv_first_lock: adopted,
// coordinator hold NoFormation), are released 14 frames later (TrooperReleased clears both) and the ability ends 29
// frames after that, as in the ability system's own timing (test_r3g_deploy_troopers_timed: 30 / 44 / 73).
// #57 t02: the clips play on the battle's animation world - the walker shows Drop Rope from the order (it stands, so it is
// deployed at once), Deploy Troopers from the spawn and Lift Rope from the release; each trooper shows Rope Slide looping
// from its spawn and Rope Land (one-shot) after the release, once its slide has ended.
void test_deploy_troopers_battle() {
#ifdef ALAMO_SIM_HAVE_ANIM
    g_temp_prefix = "alamo_sim_r3g_tests_r3j_troopers";
    g_types_patch = r3j_troopers_patch;
    g_data_extra = r3j_troopers_models;
    auto d = make_data();
    g_types_patch = nullptr;
    g_data_extra = nullptr;
    using TA = alamo::sim::TacticalBattleTestAccess;
    const objects::TypeIndex walker_t = d->types.resolve_name("R3J_Walker"), trooper_t = d->types.resolve_name("S10_Trooper");
    CHECK(walker_t != objects::kNone && trooper_t != objects::kNone);
    const uint32_t walker_co = type_of(*d, "R3J_Walker_Co");
    const auto walker_model = synth_model("R3J_WALKER", {{anim::kAnimIdle, 30u}, {0x61, 31u}, {0x5e, 16u}, {0x62, 31u}});
    const auto trooper_model = synth_model("R3J_TROOPER", {{anim::kAnimIdle, 30u}, {0x5f, 10u}, {0x60, 13u}});
    SimAnimation animation(d->types, *d->files);
    animation.set_model(walker_t, objects::ModeKind::Land, walker_model.get());
    animation.set_model(trooper_t, objects::ModeKind::Land, trooper_model.get());
    struct Seen {
        objects::ObjectId id = objects::kNoObjectId;
        int spawn = -1, released = -1;
        int32_t bone = -2;
        bool hung = false;
        int immobile = 0;              // the most Immobilised holds seen while it hangs (the rope lock)
        uint8_t hold_spawn = 99, hold_hung = 99;  // movement coordinator hold at the spawn and after a rope service
        int slide_loop = -1, land = -1;           // #57 t02: Rope Slide looping (1) a frame after the spawn; Rope Land's first frame
    };
    std::string walker_clips;  // #57 t02: "type@since" each time the walker's clip type changes
    int32_t walker_type = -1;
    objects::ObjectId walker = objects::kNoObjectId;
    uint32_t order = 0;
    std::vector<objects::ObjectId> before;
    std::vector<Seen> seen;
    int done = -1;
    land_battle(
        *d, &animation, 900,
        [&](TacticalBattle& b, TacticalMode& tm, SimHost&) {
            const objects::ObjectStore& st = tm.primary();
            if (walker == objects::kNoObjectId) {
                if (b.frame() < 2) return true;
                for (const objects::ObjectHandle h : st.all_objects()) {
                    if (!st.alive(h)) continue;
                    if (st.type(h) == walker_t && st.owner(h) == 0) walker = st.id(h);
                    if (st.type(h) == trooper_t) before.push_back(st.id(h));
                }
                CHECK(walker != objects::kNoObjectId);
                if (walker == objects::kNoObjectId) return false;
                const objects::ObjectId ids[] = {walker};
                CHECK(TA::abilities(b).set_unit_ability_mode(ids, tactical::abilities::kDeployTroopers, true, b.frame()) == 1);
                order = b.frame();
                return true;
            }
            const int since = static_cast<int>(b.frame() - order);
            const anim::AnimWorld* aw = animation.find_world(tm);
            const auto clip_of = [aw](objects::ObjectId id) { return aw && aw->contains(id) ? aw->slot(id) : anim::SlotView{}; };
            if (const anim::SlotView wv = clip_of(walker); wv.type != walker_type) {
                walker_type = wv.type;
                char t[32];
                std::snprintf(t, sizeof t, "%s%x@%d", walker_clips.empty() ? "" : " ", static_cast<unsigned>(wv.type), since);
                walker_clips += t;
            }
            for (const objects::ObjectHandle h : st.all_objects()) {
                if (!st.alive(h) || st.type(h) != trooper_t || st.owner(h) != 0) continue;
                const objects::ObjectId id = st.id(h);
                if (std::find(before.begin(), before.end(), id) != before.end()) continue;
                bool known = false;
                for (const Seen& x : seen) known = known || x.id == id;
                if (!known) {
                    Seen x;
                    x.id = id;
                    x.spawn = since;
                    x.hold_spawn = static_cast<uint8_t>(b.movement().coordinator_hold(id));
                    seen.push_back(x);
                }
            }
            for (Seen& x : seen) {
                const anim::SlotView tv = clip_of(x.id);
                if (x.slide_loop < 0 && since == x.spawn + 1) x.slide_loop = tv.type == 0x5f && tv.mode == anim::SlotMode::Loop ? 1 : 0;
                if (x.land < 0 && tv.type == 0x60 && tv.mode == anim::SlotMode::OneShot) x.land = since;
            }
            for (Seen& x : seen) {
                objects::ObjectId to = objects::kNoObjectId;
                int32_t bone = -1;
                if (x.released >= 0 || !TA::attachment(b, x.id, to, bone)) continue;
                if (to == walker && bone >= 0) {
                    x.hung = true;
                    x.bone = bone;
                    x.immobile = std::max(x.immobile, static_cast<int>(TA::abilities(b).immobilize_count(x.id)));
                    if (since > x.spawn) x.hold_hung = static_cast<uint8_t>(b.movement().coordinator_hold(x.id));
                } else if (x.hung && to == objects::kNoObjectId && bone == -1) {
                    x.released = since;
                }
            }
            if (done < 0 && !seen.empty() && !TA::abilities(b).is_active(walker, tactical::abilities::kDeployTroopers)) done = since;
            return done < 0 && since < 400;
        },
        false, [walker_co](galactic::GalacticSetup& s) { s.forces.push_back({0, 1, walker_co}); });
    std::printf("  #44 t01 deploy troopers: %zu troopers", seen.size());
    for (const Seen& x : seen)
        std::printf(" [bone %d spawn +%d released +%d, immobilised %d, hold %u -> %u]", x.bone, x.spawn, x.released, x.immobile,
                    static_cast<unsigned>(x.hold_spawn), static_cast<unsigned>(x.hold_hung));
    std::printf(", ability done +%d; walker clips %s; troopers' Rope Slide looping / Rope Land", done, walker_clips.c_str());
    for (const Seen& x : seen) std::printf(" %d / +%d", x.slide_loop, x.land);
    std::printf("\n");
    CHECK(seen.size() == 2);
    // #57 t02: Drop Rope 30 frames before the spawn (the ability test's 0 / 30 / 44), Deploy Troopers at the spawn, Lift
    // Rope at the release (the walker's clips before the order, if any, are not these)
    const std::string rope_clips = "61@2 5e@32 62@46";
    CHECK(walker_clips.size() >= rope_clips.size() && walker_clips.compare(walker_clips.size() - rope_clips.size(), rope_clips.size(), rope_clips) == 0);
    // Rope Land at the slide's end: the bones are 20 above the walker on flat ground, int(20 / 3.9) + 1 = 6 services
    for (const Seen& x : seen) CHECK(x.slide_loop == 1 && x.land == x.released + 6);
    if (seen.size() == 2) {
        CHECK(seen[0].hung && seen[1].hung && seen[0].bone + seen[1].bone == 1);
        for (const Seen& x : seen) CHECK(x.released - x.spawn == 14);
        // the rope lock (Immobilised, once) reaches mv_first_lock: the trooper, born without a coordinator hold, is adopted
        // (CoordinatorHold::NoFormation) while it hangs (cu8l t02, CU8K_T02_T06_RE Â§3 rule 6)
        for (const Seen& x : seen) CHECK(x.immobile == 1 && x.hold_spawn == 0 && x.hold_hung == 1);
        CHECK(done - seen[0].released == 29);
    }
#else
    std::printf("  #44 t01 deploy troopers: skipped (no engine/anim)\n");
#endif
}

// #44 t01 (R3G_ANIM_TIMED_RE Â§4, CableAttackAbility 0x6f2d50): a cable trip through the battle host. The defender's
// R3J_Speeder (FLYING_LOCOMOTOR, CABLE_ATTACK: drop 110, pull 140, paralyze 300) cables an R3J_Walker that is handed to
// the attacker and ordered across the map (the S10 stand-in orderer is off, so nothing else orders either unit); it is
// still walking when the wrapping passes 30 services (about 282 frames
// after the order, the ability system's own timing), so it takes a kind-8 (Damage_Cable_Attack) kill for its health and
// dies through its Damage_Cable_Attack death clone, R3J_Walker_CA_Clone (Specific_Death_Anim_Type CA_DIE).
// `stop` (#44 t03, 0x6f3180): the speeder is stopped that many frames after the order (Stop leaves FlyCircling); inside
// the drop / pull (< 250) that ends the cable: the walker is neither killed nor held (Immobilised) by +600. -1: never
// stopped.
void test_cable_trip_battle(int stop) {
    g_temp_prefix = "alamo_sim_r3g_tests_r3j_cable";
    g_types_patch = r3j_troopers_patch;
    g_data_extra = r3j_troopers_models;
    auto d = make_data();
    g_types_patch = nullptr;
    g_data_extra = nullptr;
    using TA = alamo::sim::TacticalBattleTestAccess;
    const objects::TypeIndex walker_t = d->types.resolve_name("R3J_Walker"), speeder_t = d->types.resolve_name("R3J_Speeder"),
                             clone_t = d->types.resolve_name("R3J_Walker_CA_Clone");
    CHECK(walker_t != objects::kNone && speeder_t != objects::kNone && clone_t != objects::kNone);
    CHECK(d->types.get_string(clone_t, "Specific_Death_Anim_Type").find("CA_DIE") != std::string_view::npos);
    const uint32_t walker_co = type_of(*d, "R3J_Walker_Co"), speeder_co = type_of(*d, "R3J_Speeder_Co");
    objects::ObjectId walker = objects::kNoObjectId, speeder = objects::kNoObjectId;
    uint32_t order = 0;
    int died = -1;
    uint8_t kind = 0;
    int32_t clone = -2;
    objects::ObjectId killer = objects::kNoObjectId;
    int held = 0;  // the most Immobilised holds on the walker
    std::vector<tactical::movement::V2> track;  // #266: the speeder's positions 255..258 frames after the order
    land_battle(
        *d, nullptr, 900,
        [&](TacticalBattle& b, TacticalMode& tm, SimHost& host) {
            objects::ObjectStore& st = tm.primary();
            if (walker == objects::kNoObjectId) {
                if (b.frame() < 2) return true;
                objects::ObjectHandle wh{};
                for (const objects::ObjectHandle h : st.all_objects()) {
                    if (!st.alive(h) || st.owner(h) != 0) continue;
                    if (st.type(h) == walker_t) {
                        walker = st.id(h);
                        wh = h;
                    }
                    if (st.type(h) == speeder_t) speeder = st.id(h);
                }
                CHECK(walker != objects::kNoObjectId && speeder != objects::kNoObjectId);
                if (walker == objects::kNoObjectId || speeder == objects::kNoObjectId) return false;
                CHECK(b.change_owner(tm, wh, 1));
                const Vec3 p = st.position(wh);
                const objects::ObjectId walkers[] = {walker};
                const float to_x = p.x > 600.0f ? p.x - 700.0f : p.x + 700.0f;
                CHECK(b.order_move(tm, 1, walkers, to_x, p.y, host.random().synced()) == commands::RejectReason::None);
                const objects::ObjectId users[] = {speeder};
                CHECK(TA::abilities(b).targeted_ability(users, tactical::abilities::kCableAttack, walker, -1, b.frame()) == 1);
                order = b.frame();
                return true;
            }
            const int since = static_cast<int>(b.frame() - order);
            if (since == stop) {
                const objects::ObjectId users[] = {speeder};
                CHECK(b.order_stop(tm, 0, users) == commands::RejectReason::None);
            }
            held = std::max(held, static_cast<int>(TA::abilities(b).immobilize_count(walker)));
            if (since >= 255 && since <= 258 && b.movement().has_unit(speeder)) track.push_back(b.movement().view(speeder).pos);
            for (const tactical::combat::DeathEvent& e : b.combat().deaths())
                if (e.id == walker && died < 0) {
                    died = since;
                    kind = e.kind;
                    clone = e.death_clone;
                    killer = e.killer;
                }
            return died < 0 && since < 600;
        },
        false,
        [walker_co, speeder_co](galactic::GalacticSetup& s) {
            s.forces.push_back({0, 1, walker_co});
            s.forces.push_back({0, 1, speeder_co});
        },
        // the S10 stand-in orderer ([port] TacticalBattle::issue_orders) would send both units at their nearest enemy: off
        [](CampaignBattleOptions& o) { o.battle.order_interval = 0; });
    std::printf("  #44 t01 cable (speeder stopped at %d): walker died +%d, kind %u, clone %d (CA clone %d), killer %d (speeder %d), "
                "held %d\n",
                stop, died, static_cast<unsigned>(kind), clone, static_cast<int>(clone_t), killer, speeder, held);
    if (stop >= 0) {
        CHECK(died < 0 && held == 0);
        return;
    }
    CHECK(died >= 280 && died <= 284 && held == 0 && kind == 8 && clone == static_cast<int32_t>(clone_t) && killer == speeder);
    // #266 (0x6f3180 state 4 [H]): at Drop + Pull (110 + 140) the cable stops the speeder's circling, so during the wrap
    // it flies straight on (equal per-frame steps) instead of circling the walker
    bool straight = track.size() == 4;
    for (size_t k = 2; straight && k < track.size(); ++k)
        straight = std::fabs((track[k].x - track[k - 1].x) - (track[1].x - track[0].x)) < 1e-3f &&
                   std::fabs((track[k].y - track[k - 1].y) - (track[1].y - track[0].y)) < 1e-3f;
    std::printf("  #266 the speeder after Drop + Pull: %zu position(s), straight %d\n", track.size(), straight ? 1 : 0);
    CHECK(straight);
}

// ---- #905: land flyers' strafing attack run ----
// R905_Speeder: FoC Snowspeeder's movement values (Max_Speed 5, Min_Speed 2, turn 5, Max_Lift 2.5, bank 20, Hover_Offset
// 50, Prepare_Strafe_Height 150, no Strafe_Distance); R905_Walker: a standing target that never fires.
std::string r905_patch(std::string t) {
    const size_t end = t.find("</S10>");
    if (end == std::string::npos) return t;
    t.insert(end,
             " <GroundVehicle Name=\"R905_Walker\"><Tactical_Health>1000000</Tactical_Health><Max_Speed>1.0</Max_Speed>"
             "<AI_Combat_Power>100</AI_Combat_Power><CategoryMask>Vehicle</CategoryMask><MovementClass>Tracked</MovementClass>"
             "<Behavior>SELECTABLE</Behavior><Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living>"
             "<LandBehavior>WALK_LOCOMOTOR</LandBehavior><Custom_Soft_Footprint_Radius>10</Custom_Soft_Footprint_Radius>"
             "<Custom_Hard_XExtent>10</Custom_Hard_XExtent><Custom_Hard_YExtent>10</Custom_Hard_YExtent></GroundVehicle>\n"
             " <GroundVehicle Name=\"R905_Speeder\"><Tactical_Health>5000</Tactical_Health><Max_Speed>5.0</Max_Speed>"
             "<Min_Speed>2.0</Min_Speed><OverrideAcceleration>.2</OverrideAcceleration><Max_Rate_Of_Turn>5.0</Max_Rate_Of_Turn>"
             "<Max_Lift>2.5</Max_Lift><Bank_Turn_Angle>20</Bank_Turn_Angle><Space_Layer>Frigate</Space_Layer>"
             "<Stationary_Space_Layer>Land</Stationary_Space_Layer><Hover_Offset>50.0</Hover_Offset>"
             "<Prepare_Strafe_Height>150.0</Prepare_Strafe_Height>"
             "<AI_Combat_Power>50</AI_Combat_Power><CategoryMask>Air</CategoryMask><MovementClass>Speeder</MovementClass>"
             "<Behavior>SELECTABLE</Behavior><LandBehavior>FLYING_LOCOMOTOR, TARGETING, WEAPON</LandBehavior>"
             "<Targeting_Max_Attack_Distance>300</Targeting_Max_Attack_Distance>"
             "<Projectile_Types>S10_Blaster_Proj</Projectile_Types><Projectile_Fire_Recharge_Seconds>1.0</Projectile_Fire_Recharge_Seconds>"
             "<Custom_Soft_Footprint_Radius>6</Custom_Soft_Footprint_Radius>"
             "<Custom_Hard_XExtent>6</Custom_Hard_XExtent><Custom_Hard_YExtent>6</Custom_Hard_YExtent></GroundVehicle>\n"
             " <GroundCompany Name=\"R905_Speeder_Co\"><Company_Units>R905_Speeder, R905_Speeder</Company_Units>"
             "<Population_Value>1</Population_Value></GroundCompany>\n"
             " <GroundCompany Name=\"R905_Walker_Co\"><Company_Units>R905_Walker</Company_Units>"
             "<Population_Value>1</Population_Value></GroundCompany>\n");
    return t;
}

// #905 (docs/re/AIR_LED_ATTACK_RETAIL_RUN.md, retail run 20261130-151702): two flyers ordered with one attack order onto a
// standing unit 900 away pass over it, run on past it, turn and come back for repeat passes, and never come to rest.
void test_flyer_strafe_battle() {
    g_temp_prefix = "alamo_sim_r3g_tests_r905";
    g_types_patch = r905_patch;
    auto d = make_data();
    g_types_patch = nullptr;
    const objects::TypeIndex walker_t = d->types.resolve_name("R905_Walker"), speeder_t = d->types.resolve_name("R905_Speeder");
    CHECK(walker_t != objects::kNone && speeder_t != objects::kNone);
    const uint32_t walker_co = type_of(*d, "R905_Walker_Co"), speeder_co = type_of(*d, "R905_Speeder_Co");
    objects::ObjectId walker = objects::kNoObjectId;
    std::vector<objects::ObjectId> speeders;
    uint32_t order = 0;
    Vec3 wp{};
    std::vector<std::vector<float>> dist(2);  // per speeder, the 2-D distance to the walker each frame after the order
    std::vector<std::vector<float>> step(2);  // per speeder, the 2-D distance moved each frame after the order
    std::vector<tactical::movement::V2> last(2);
    uint32_t type2 = 0;
    land_battle(
        *d, nullptr, 1500,
        [&](TacticalBattle& b, TacticalMode& tm, SimHost& host) {
            objects::ObjectStore& st = tm.primary();
            if (walker == objects::kNoObjectId) {
                if (b.frame() < 2) return true;
                objects::ObjectHandle wh{};
                for (const objects::ObjectHandle h : st.all_objects()) {
                    if (!st.alive(h) || st.owner(h) != 0) continue;
                    if (st.type(h) == walker_t) {
                        walker = st.id(h);
                        wh = h;
                    }
                    if (st.type(h) == speeder_t) speeders.push_back(st.id(h));
                }
                CHECK(walker != objects::kNoObjectId && speeders.size() == 2);
                if (walker == objects::kNoObjectId || speeders.size() != 2) return false;
                CHECK(b.change_owner(tm, wh, 1));
                wp = Vec3{900.0f, 600.0f, 0.0f};
                CHECK(b.teleport(tm, walker, wp, Vec3{1.0f, 0.0f, 0.0f}));
                CHECK(b.teleport(tm, speeders[0], Vec3{0.0f, 575.0f, 0.0f}, Vec3{1.0f, 0.0f, 0.0f}));
                CHECK(b.teleport(tm, speeders[1], Vec3{0.0f, 625.0f, 0.0f}, Vec3{1.0f, 0.0f, 0.0f}));
                order = b.frame() + 90;
                return true;
            }
            if (b.frame() < order) return true;
            if (b.frame() == order) {
                CHECK(b.order_attack(tm, 0, speeders, walker, host.random().synced()) == commands::RejectReason::None);
                for (size_t k = 0; k < 2; ++k) last[k] = b.movement().view(speeders[k]).pos;
                return true;
            }
            for (size_t k = 0; k < 2; ++k) {
                const tactical::movement::V2 p = b.movement().view(speeders[k]).pos;
                dist[k].push_back(std::hypot(p.x - wp.x, p.y - wp.y));
                step[k].push_back(std::hypot(p.x - last[k].x, p.y - last[k].y));
                last[k] = p;
            }
            type2 = b.movement().stats().air_formation_goals;
            return b.frame() - order < 600;
        },
        false,
        [walker_co, speeder_co](galactic::GalacticSetup& s) {
            s.forces.push_back({0, 1, walker_co});
            s.forces.push_back({0, 1, speeder_co});
        },
        [](CampaignBattleOptions& o) { o.battle.order_interval = 0; });
    CHECK(dist[0].size() == 600 && dist[1].size() == 600);
    for (size_t k = 0; k < 2 && dist[k].size() == 600; ++k) {
        // a pass: the closest approach of a stretch inside 60 of the target; the run-on: the farthest point before the next pass
        std::vector<int> passes;
        std::vector<float> runs;
        bool in = false;
        float far = 0.0f;
        for (size_t i = 0; i < dist[k].size(); ++i) {
            if (dist[k][i] < 60.0f) {
                if (!in && !passes.empty()) runs.push_back(far);
                if (!in) passes.push_back(static_cast<int>(i + 1));
                in = true;
                far = 0.0f;
            } else {
                in = false;
                far = std::max(far, dist[k][i]);
            }
        }
        float slowest = 1.0e9f;  // after the first second (the approach's speed-up), the slowest frame
        for (size_t i = 30; i < step[k].size(); ++i) slowest = std::min(slowest, step[k][i]);
        std::printf("  #905 speeder %zu: passes at", k);
        for (const int p : passes) std::printf(" +%d", p);
        std::printf("; run-on");
        for (const float r : runs) std::printf(" %.0f", static_cast<double>(r));
        std::printf("; slowest frame %.2f\n", static_cast<double>(slowest));
        // retail: the first pass at +165 after a ~60-frame take-off (these start airborne); passes recur; never at rest
        CHECK(!passes.empty() && passes.front() < 130);
        CHECK(passes.size() >= 4);
        for (const float r : runs) CHECK(r > 250.0f && r < 520.0f);  // retail 270 - 346 (the port's turns run wider)
        CHECK(slowest > 5.0f);
    }
    // the passes re-plan the formation (0x4192b0 re-path -> 0x417520 reason 2): the type-2 goal is reached
    std::printf("  #905 type-2 formation goals: %u\n", type2);
    CHECK(type2 >= 1);
}

}  // namespace

// #734 (GOM tree set-up 0x2af4f0 [H]): the mode's spatial trees take their large threshold from GameConstants: a land
// battle Land_Collidable_Grid_Cull_Size on every tree ("64.0f" as FoC writes it), the space avoidance tree keeping the
// default 500; a space battle Space_Collidable_Grid_Cull_Size, with Space_Large_Ship_Grid_Cull_Size on the avoidance tree.
// Without the constants every tree keeps 500.
// ledger: verifies GameConstants.Land_Collidable_Grid_Cull_Size
// ledger: verifies GameConstants.Space_Collidable_Grid_Cull_Size
// ledger: verifies GameConstants.Space_Large_Ship_Grid_Cull_Size
void test_tree_thresholds() {
    const auto thresholds = [](const TacticalMode& tm, float out[4]) {
        const tactical::TreeSet& t = tm.trees();
        out[0] = t.all().config().large_threshold;
        out[1] = t.player_count() > 0 ? t.player(0).config().large_threshold : -1.0f;
        out[2] = t.obstacle().config().large_threshold;
        out[3] = t.space_avoidance().config().large_threshold;
    };
    {
        g_temp_prefix = "alamo_sim_r3g_tests_734_default";
        auto d = make_data();
        float th[4] = {};
        land_battle(*d, nullptr, 10, [&](TacticalBattle&, TacticalMode& tm, SimHost&) {
            thresholds(tm, th);
            return false;
        });
        std::printf("  #734 default trees: all %.1f player0 %.1f obstacle %.1f avoidance %.1f\n", static_cast<double>(th[0]),
                    static_cast<double>(th[1]), static_cast<double>(th[2]), static_cast<double>(th[3]));
        CHECK(th[0] == 500.0f && th[1] == 500.0f && th[2] == 500.0f && th[3] == 500.0f);
    }
    g_temp_prefix = "alamo_sim_r3g_tests_734_cull";
    g_constants_extra = " <Land_Collidable_Grid_Cull_Size>64.0f</Land_Collidable_Grid_Cull_Size>\n"
                        " <Space_Collidable_Grid_Cull_Size>450.0</Space_Collidable_Grid_Cull_Size>\n"
                        " <Space_Large_Ship_Grid_Cull_Size>700.0</Space_Large_Ship_Grid_Cull_Size>\n";
    auto d = make_data();
    g_constants_extra = nullptr;
    CHECK(d->catalog->tree_collidable_threshold(false) == 64.0f && d->catalog->tree_avoidance_threshold(false) == 500.0f);
    CHECK(d->catalog->tree_collidable_threshold(true) == 450.0f && d->catalog->tree_avoidance_threshold(true) == 700.0f);
    float th[4] = {};
    land_battle(*d, nullptr, 10, [&](TacticalBattle&, TacticalMode& tm, SimHost&) {
        thresholds(tm, th);
        return false;
    });
    std::printf("  #734 land trees: all %.1f player0 %.1f obstacle %.1f avoidance %.1f\n", static_cast<double>(th[0]),
                static_cast<double>(th[1]), static_cast<double>(th[2]), static_cast<double>(th[3]));
    CHECK(th[0] == 64.0f && th[1] == 64.0f && th[2] == 64.0f && th[3] == 500.0f);
    // The space side through the mode itself (a space battle builds its mode the same way, tactical_battle.cpp).
    objects::IdCounter ids;
    SpaceMode sm(d->types, ids, 2);
    sm.set_large_thresholds(d->catalog->tree_collidable_threshold(true), d->catalog->tree_avoidance_threshold(true));
    sm.finish_load();
    thresholds(sm, th);
    CHECK(th[0] == 450.0f && th[1] == 450.0f && th[2] == 450.0f && th[3] == 700.0f);
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("r3g t01: landing Land / Takeoff clip timing\n");
    test_landing_clips();
    std::printf("#128 t01: the landing service on counter-based streams\n");
    test_landing_streams();
    std::printf("#128 t04: the queues service on counter-based streams\n");
    test_queue_streams();
    std::printf("r3g t05: crush kind and Damage_Crush clones\n");
    test_crush_kind();
    std::printf("r3g t06: crouch under SPREAD_OUT\n");
    test_crouch();
    std::printf("mcx4 tac2: Elevated_Vulnerability on the landing unload\n");
    test_elevated_vulnerability();
    std::printf("mcx4 tac2: Elevated_Vulnerability on the space reinforcement drop\n");
    test_space_reinforcement_vulnerability();
    std::printf("#1169: one space drop test for every issuer\n");
    test_space_drop_validity();
    std::printf("mcx4 tac2: skirmish landing clearance delay\n");
    test_skirmish_landing_delay();
    std::printf("mcx4 tac2: Override_Death_Persistence_Duration\n");
    test_death_persistence_override();
    std::printf("#221: Death_Explosions_End when a death clone is removed\n");
    test_death_explosions_end();
    std::printf("mcx4 tac2: income streams\n");
    test_income_streams();
    test_losing_team_bonus();
    test_pad_hidden_from_local();
    std::printf("#574: the tactical kill bounty (Bounty_On_Faction_Ability)\n");
    test_tactical_bounty();
    std::printf("#542: a non-fighting player's corruption upgrade pays its kill bounty\n");
    test_absent_player_bounty();
    std::printf("#44 t01: DEPLOY_TROOPERS in a land battle\n");
    test_deploy_troopers_battle();
    std::printf("#44 t01: a cable trip in a land battle\n");
    test_cable_trip_battle(-1);
    std::printf("#44 t03: a speeder stopped during the pull lets the walker go\n");
    test_cable_trip_battle(100);
    std::printf("#905: land flyers' strafing attack run\n");
    test_flyer_strafe_battle();
    std::printf("#734: the spatial trees' large thresholds from *_Grid_Cull_Size\n");
    test_tree_thresholds();
    if (g_fail) {
        std::printf("alamo_sim_r3g_tests: %d failure(s)\n", g_fail);
        return 1;
    }
    std::printf("alamo_sim_r3g_tests: OK\n");
    return 0;
}
