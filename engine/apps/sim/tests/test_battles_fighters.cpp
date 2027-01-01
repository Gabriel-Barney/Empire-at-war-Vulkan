// alamo_sim_battle_fighter_tests: S10 battle transitions, host side (legacy docs/re/BATTLE_TRANSITIONS.md): fighter squadrons in battles (formation push, chase rule, escorts, hangar guards, fog toggle).
// Split out of test_battles.cpp; the fixture (synthetic data, maps, run_campaign) is battle_test_fixture.hpp.

#include <set>
#include "battle_test_fixture.hpp"
#include "alamo/sim/battle_sweep.hpp"
#include "tactical_battle_test_access.hpp"
#include "alamo/sim/battle_ai.hpp"
#include "alamo/lua/script_remaining.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "alamo/test/galactic_dummies.hpp"
#include "alamo/tactical/services/stream_rng.hpp"  // SP5 t03
#include "alamo/test/runner.hpp"

namespace {


// S7 t12 (FIGHTER_FLYING §2 step 6 / §4.3, TACTICAL_COMBAT §2.8 Formation_Attack_Target): a fighter squadron moved past
// an enemy frigate keeps its move order. Before, the frigate (the squadron's combat auto target) became the locomotor's
// target, the attack run reset the squadron's path (§4.3 step 4) and the squadron never reached its destination (skirmish
// foc seed 5: a TIE squadron on Prepare_Ambush parked ~1900 short when its target went into the fog). Then an ordered
// attack on the frigate starts Directed_Combat at once (an ordered target is the formation attack target).
void test_fighter_move_past_enemy() {
    namespace mv = tactical::movement;
    {  // the pure rule (no auto-target input - an auto target reaches the squadron only as a pushed block)
        FighterTargetInputs in;
        CHECK(fighter_formation_target(in) == kNoObjectId);  // a position block / no formation: no object, keep Moving
        in.goal = 9;
        CHECK(fighter_formation_target(in) == kNoObjectId);  // a goal that is not hostile never qualifies
        in.goal_hostile = true;
        CHECK(fighter_formation_target(in) == 9);  // Attack_Move(object)
        in.pushed = 7;
        CHECK(fighter_formation_target(in) == 7);  // a pushed auto block is newer than the order's block
        in.ordered = 11;
        CHECK(fighter_formation_target(in) == 11);  // Attack / Attack_Target (locked team target)
    }
    auto d = make_data({.fighters = true});
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d->types, js, cfg);
    galactic::GalacticSetup gsetup = make_setup(*d, false);
    gsetup.forces.push_back({0, 1, type_of(*d, "S10_TIE_Squadron")});
    galactic::GalacticSim* gs = host.start_galactic(d->rules, gsetup);
    CHECK(gs != nullptr);
    if (!gs) return;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 6000;
    opt.battle.order_interval = 0;  // no stand-in orders: only the test moves units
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
    std::vector<objects::ObjectId> members;
    objects::ObjectId enemy = objects::kNoObjectId;
    mv::V2 dest{};
    bool issued = false, auto_seen = false, arrived = false, attacked = false;
    uint32_t combat_while_moving = 0, arrive_frame = 0, attack_frame = 0, end_frame = 0;
    float closest_pass = 1.0e9f;
    for (uint64_t t = 0; t < 7000; ++t) {
        host.tick_once();
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm) {
            if (issued) break;
            continue;
        }
        const objects::ObjectStore& st = tm->primary();
        if (b->frame() == 3 && !issued) {
            issued = true;
            for (const mv::FighterSquad& s : b->movement().fighter_squads())
                if (!s.members.empty() && st.owner(st.find(s.members.front())) == 0) members = s.members;
            CHECK(members.size() == 3);
            if (members.empty()) break;
            const Vec3 sp = st.position(st.find(members.front()));
            float best = 0.0f;
            for (const objects::ObjectHandle h : st.owned_by(1)) {
                if (!st.alive(h) || !b->movement().has_unit(st.id(h))) continue;
                const Vec3 p = st.position(h);
                const float d2 = (p.x - sp.x) * (p.x - sp.x) + (p.y - sp.y) * (p.y - sp.y);
                if (enemy == objects::kNoObjectId || d2 < best) {
                    enemy = st.id(h);
                    best = d2;
                }
            }
            CHECK(enemy != objects::kNoObjectId);
            if (enemy == objects::kNoObjectId) break;
            // Straight through the enemy and 1500 beyond it (inside the playable box).
            const Vec3 ep = st.position(st.find(enemy));
            const float dx = ep.x - sp.x, dy = ep.y - sp.y, len = std::sqrt(dx * dx + dy * dy);
            dest = {std::clamp(ep.x + dx / len * 1500.0f, -3700.0f, 3700.0f), std::clamp(ep.y + dy / len * 1500.0f, -3700.0f, 3700.0f)};
            CHECK(b->order_move(*tm, 0, members, dest.x, dest.y, host.random().synced()) == R::None);
            std::printf("  squadron %d..%d at (%.0f, %.0f), enemy %d at (%.0f, %.0f), move to (%.0f, %.0f)\n", members.front(),
                        members.back(), static_cast<double>(sp.x), static_cast<double>(sp.y), enemy, static_cast<double>(ep.x),
                        static_cast<double>(ep.y), static_cast<double>(dest.x), static_cast<double>(dest.y));
            continue;
        }
        if (!issued) continue;
        const objects::ObjectId lead = members.front();
        if (!st.alive(st.find(lead)) || !b->movement().has_unit(lead)) break;
        end_frame = b->frame();
        const mv::UnitView v = b->movement().view(lead);
        const bool enemy_alive = st.alive(st.find(enemy));
        if (enemy_alive) {
            const Vec3 lp = st.position(st.find(lead)), ep = st.position(st.find(enemy));
            closest_pass = std::min(closest_pass, std::sqrt((lp.x - ep.x) * (lp.x - ep.x) + (lp.y - ep.y) * (lp.y - ep.y)));
            if (!arrived && b->combat().current_target(lead) == enemy) auto_seen = true;
        }
        if (!arrived) {
            if (v.loco_state == mv::LocoState::FighterDirectedCombat) ++combat_while_moving;
            const float gx = v.pos.x - dest.x, gy = v.pos.y - dest.y;
            if (v.arrived || gx * gx + gy * gy < 300.0f * 300.0f) {
                arrived = true;
                arrive_frame = b->frame();
                if (enemy_alive) {  // then an ordered attack on the frigate: Directed_Combat from the next frame
                    CHECK(b->order_attack(*tm, 0, members, enemy, host.random().synced()) == R::None);
                    attack_frame = b->frame();
                }
            }
        } else if (attack_frame != 0 && !attacked && b->frame() <= attack_frame + 3) {
            attacked = v.loco_state == mv::LocoState::FighterDirectedCombat;
        }
        if ((arrived && (attack_frame == 0 || b->frame() > attack_frame + 3)) || b->frame() >= 3000) break;
    }
    std::printf("  frames to %u: enemy auto target seen %d, closest pass %.0f, Directed_Combat frames while moving %u, arrived %d (frame %u), "
                "ordered attack -> Directed_Combat %d\n",
                end_frame, auto_seen ? 1 : 0, static_cast<double>(closest_pass), combat_while_moving, arrived ? 1 : 0, arrive_frame,
                attacked ? 1 : 0);
    CHECK(issued && auto_seen && closest_pass < 560.0f);  // the frigate was the auto target and inside the strafe circle
    CHECK(combat_while_moving == 0 && arrived);
    CHECK(attack_frame != 0 && attacked);
}

// a land Reinforce of a company with a Company_Transport_Unit spawns its landing object (the transport's
// Landing_Transport_Variant at the drop point, z + Hover_Offset, TRANSPORT_LANDING, carried type = the company).
// Untimed ([port] option): the members spawn at the 3.0-factor unload offsets at the order, the unloaded record is posted
// and the landing object leaves after (teams + 1) x 2 s. Timed (BattleConfig::landing_unload_timed, the default since a1j
// t01): the company stays in the hidden landing; one team per 2 s leaves on a locked exit move; the last step unlocks
// them, posts the record and removes the landing; the battle state saves and loads mid-unload. Also the deployed extents
// getter. a1j t01 (A1_READINGS §36), timed with `destroy_at` > 0: the landing object is destroyed `destroy_at` frames after
// the order; the next service posts the signal 0x19 record of the detach (vf15 0x6442d0) with the units out so far
// (destroy_at 90: team 0; destroy_at 30: none [port: the original sends nothing then]), unlocked, and the rest never spawns.
void test_fighter_chase_rule() {
    FighterChaseInputs in;
    in.guard_range = 1000.0f;
    in.idle_range = 200.0f;
    in.attack_move_range = 300.0f;
    in.extension = 300.0f;
    in.attack_range = 500.0f;
    in.candidate = {650.0f, 0.0f, 0.0f};
    in.single_position = true;  // arrived at the end of its only (position) block
    CHECK(fighter_chase_test(in) == 0);  // no formation: no chase (its weapons still fire in range)
    in.formation = true;
    CHECK(fighter_chase_test(in) == 1);  // idle: 650 <= Idle_Chase_Range 200 + range 500 from the slot goal
    in.candidate = {750.0f, 0.0f, 0.0f};
    CHECK(fighter_chase_test(in) == 0);  // beyond it
    in.candidate = {150.0f, 0.0f, 0.0f};
    in.single_position = false;
    CHECK(fighter_chase_test(in) == 0);  // a pushed auto block is the last block (or more than one block): no response
    in.moving = true;
    CHECK(fighter_chase_test(in) == 0);  // a plain position move under way: no response range at all (§4.10 A)
    in.flags = 0x01;
    in.candidate = {5000.0f, 0.0f, 0.0f};
    CHECK(fighter_chase_test(in) == 2);  // an attack-move under way responds [M: the squadron is at its own path point]
    in.moving = false;
    in.single_position = true;
    CHECK(fighter_chase_test(in) == 0);  // arrived: rule 7 with Attack_Move_Response_Range
    in.candidate = {790.0f, 0.0f, 0.0f};
    CHECK(fighter_chase_test(in) == 1);  // 790 <= 300 + 500
    in.flags = 0x02;
    in.single_position = false;
    in.last_guard = true;
    in.candidate = {1450.0f, 0.0f, 0.0f};
    CHECK(fighter_chase_test(in) == 1);  // guard: Guard_Chase_Range 1000 + 500
    in.moving = true;
    in.unit = {900.0f, 0.0f, 0.0f};
    CHECK(fighter_chase_test(in) == 1);  // a guard move is not an attack-move: rule 7 while moving, u within Rr of the goal
    in.unit = {1100.0f, 0.0f, 0.0f};
    CHECK(fighter_chase_test(in) == 0);  // ... but not when u itself is farther than Rr from its slot goal
    in.moving = false;
    in.candidate = {1550.0f, 0.0f, 0.0f};
    CHECK(fighter_chase_test(in) == 0);
    in.candidate_attacker = true;  // c attacks the carrier: + Autonomous_Move_Extension_Vs_Attacker, base 1
    CHECK(fighter_chase_test(in) == 2);
    in.candidate = {1250.0f, 0.0f, 0.0f};
    CHECK(fighter_chase_test(in) == 1);  // within Rr 1300
    in.guarded_moving = true;
    CHECK(fighter_chase_test(in) == 1);  // a moving carrier: its attackers are answered ...
    in.candidate_attacker = false;
    in.candidate = {100.0f, 0.0f, 0.0f};
    CHECK(fighter_chase_test(in) == 0);  // ... nothing else
    in.guarded_moving = false;
    CHECK(fighter_chase_test(in) == 1);
    in.candidate_is_goal = true;
    CHECK(fighter_chase_test(in) == 0);  // the first / last block's object: path B, not a chase
    in.candidate_is_goal = false;
    in.flags = 0;
    in.last_guard = false;
    in.single_position = true;
    in.idle_range = -1.0f;  // Rr < 0 -> 0
    in.candidate = {450.0f, 0.0f, 0.0f};
    CHECK(fighter_chase_test(in) == 1);
    in.candidate = {550.0f, 0.0f, 0.0f};
    CHECK(fighter_chase_test(in) == 0);
}

// s78n t10 review (TACTICAL_COMBAT §5.4.6 port spec item 4, [M: the union rule]): the space composition's box of a
// squadron container is the min / max union of its fighters' world boxes. Two 3-fighter squadrons (leader, wingmen 30
// behind and 30 to each side; the host's model: collision-bound half 10 x 10): each team box is 50 x 80 around the
// point 15 behind the leader, so es = ec = (25, 40). The seed's reach is 0.33 D < 2 es.y = 80, so the candidate is
// recruited when its box centre is within 80 + 40 = 120 across: at 105 the squadrons share one formation (one draw), at
// 140 they do not (as many draws as two squadrons 1000 apart). A single fighter's box (half 10: 50 + 10 at most) or the
// older stand-in (the first fighter's radius 8, used when the host gives no model data) leaves them apart at 105.
void test_compose_squadron_union() {
    namespace mv = tactical::movement;
    mv::AvoidModel model;
    model.bound_h = {10.0f, 10.0f, 5.0f};
    const auto draws = [&model](float y, bool hook) -> uint64_t {
        mv::MovementConfig cfg;
        cfg.mode = mv::MoveMode::Space;
        mv::MovementSystem sys(cfg);
        sys.space().set_box({-4000.0f, -4000.0f}, {4000.0f, 4000.0f});
        std::vector<mv::ObjectId> all;
        const auto squadron = [&](mv::ObjectId container, mv::ObjectId first, mv::V2 at) {
            mv::FighterSquadDesc sq;
            sq.id = container;
            for (uint32_t i = 0; i < 3; ++i) {
                const float side = (i % 2 ? 1.0f : -1.0f) * static_cast<float>((i + 1) / 2) * 30.0f;
                mv::UnitDesc u;
                u.id = first + static_cast<mv::ObjectId>(i);
                u.pos = {at.x - std::fabs(side), at.y + side};
                u.yaw_deg = 0.0f;
                u.max_speed = 4.0f;
                u.turn_rate = 3.0f;
                u.radius = 8.0f;
                u.space_layer = mv::kLayerFighter;
                u.space_layer_type = 0;
                u.locomotor = mv::LocomotorKind::Fighter;
                u.max_lift = 4.0f;
                u.max_rate_of_roll = 5.0f;
                u.bank_turn_angle = 40.0f;
                u.min_speed = 2.5f;
                u.strafe_distance = 500.0f;
                u.owner = 0;
                CHECK(sys.add_unit(u));
                sq.members.push_back(u.id);
                sq.slots.push_back({-std::fabs(side), side, 0.0f});
                all.push_back(u.id);
            }
            CHECK(sys.set_fighter_squad(sq));
        };
        squadron(500, 1, {0.0f, 0.0f});
        squadron(600, 11, {0.0f, y});
        if (hook)
            sys.set_model_bound_fn([&model](mv::ObjectId, const mv::AvoidModel*& m, float& scale) {
                m = &model;
                scale = 1.0f;
                return true;
            });
        SimRng rng(77);
        mv::MoveOrder o;
        o.units = all;
        o.destination = {100.0f, -100.0f};  // nearer the first squadron: it seeds
        sys.move(o, rng, 1);
        const uint64_t d0 = rng.draws();
        CHECK(sys.pending_compositions() == 1);
        sys.coordinator_update(1, 1, rng);
        CHECK(sys.pending_compositions() == 0);
        return rng.draws() - d0;
    };
    const uint64_t apart = draws(1000.0f, true), apart_no_hook = draws(1000.0f, false);
    std::printf("  squadron union: draws - 1000 apart %llu (no hook %llu), 105 apart %llu (no hook %llu), 140 apart %llu\n",
                static_cast<unsigned long long>(apart), static_cast<unsigned long long>(apart_no_hook),
                static_cast<unsigned long long>(draws(105.0f, true)), static_cast<unsigned long long>(draws(105.0f, false)),
                static_cast<unsigned long long>(draws(140.0f, true)));
    CHECK(apart > 1 && apart_no_hook == apart);
    CHECK(draws(105.0f, true) == 1);              // inside the union boxes' reach: one formation
    CHECK(draws(140.0f, true) == apart);          // outside it
    CHECK(draws(105.0f, false) == apart_no_hook);  // the stand-in (one fighter's radius) does not reach
}

namespace {
struct FighterBattle {
    std::unique_ptr<Data> d;
    std::unique_ptr<jobs::JobSystem> js;
    std::unique_ptr<SimHost> host;
    std::unique_ptr<CampaignBattles> battles;
    galactic::GalacticSim* gs = nullptr;
};

// The S7 t12 fighter battle: the TIE squadron (player 0) joins the S10 space fight; no stand-in orders.
// `reserves`: extra attacker corvettes over the unit cap (#128: reinforcement deploys during the battle).
bool start_fighter_battle(FighterBattle& fb, bool fog, bool carrier = false, uint32_t workers = 0, uint32_t reserves = 0,
                          const BattleSettings& settings = {}, const WorldPatches& patches = {},
                          std::shared_ptr<TacticalAiSetup> scripted_ai = {}) {
    fb.d = make_data({.fog = fog, .fighters = true}, patches);
    fb.js = std::make_unique<jobs::JobSystem>(jobs::JobSystemConfig{static_cast<int32_t>(workers)});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    cfg.object_scripts = scripted_ai != nullptr;
    fb.host = std::make_unique<SimHost>(fb.d->types, *fb.js, cfg);
    if (scripted_ai) {
        scripted_ai->files = fb.d->files.get();
        fb.host->set_object_script_files(fb.d->files.get());
    }
    galactic::GalacticSetup gsetup = make_setup(*fb.d, false);
    gsetup.forces.push_back({0, 1, type_of(*fb.d, "S10_TIE_Squadron")});
    if (carrier) gsetup.forces.push_back({0, 1, type_of(*fb.d, "S10_Carrier")});  // S7 t24
    if (carrier && scripted_ai) gsetup.forces.push_back({1, 2, type_of(*fb.d, "S10_Carrier")});
    for (uint32_t i = 0; i < reserves; ++i) gsetup.forces.push_back({1, 2, type_of(*fb.d, "S10_Corvette")});
    fb.gs = fb.host->start_galactic(fb.d->rules, gsetup);
    CHECK(fb.gs != nullptr);
    if (!fb.gs) return false;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 6000;
    opt.battle.order_interval = 0;
    opt.battle.fog = fog;
    opt.battle.settings = settings;
    opt.tactical_ai = std::move(scripted_ai);
    fb.battles = std::make_unique<CampaignBattles>(*fb.host, fb.d->crules, *fb.d->catalog,
                                                   [](const std::string& name, terrain::MapData& m) {
                                                       if (name != "S10_Space_B") return false;
                                                       m = space_map();
                                                       return true;
                                                   },
                                                   opt);
    CHECK(fb.battles->attach(nullptr));
    const std::vector<uint32_t> uf = fb.gs->fleets_at(2, 1);
    if (!uf.empty()) CHECK(fb.gs->move_fleet(1, uf[0], 1) == commands::RejectReason::None);
    return true;
}
}  // namespace

// #2665: one controlled hit between ticks. Keep the real laser in flight so it cannot mask the sample.
void test_sweep_shot_damage() {
    namespace tc = tactical::combat;
    const auto patch = [](std::string xml) {
        const std::string laser = "<Max_Speed>40</Max_Speed>";
        xml.replace(xml.find(laser), laser.size(), "<Max_Speed>0.01</Max_Speed>");
        constexpr std::string_view tie = R"(<SpaceUnit Name="S10_TIE">)";
        xml.insert(xml.find(tie) + tie.size(), "<Redirect_Damage_To_Teammates>Yes</Redirect_Damage_To_Teammates>");
        xml.insert(xml.find("S10_TIE, S10_TIE, S10_TIE"), "S10_TIE, S10_TIE, ");
        return xml;
    };
    FighterBattle fb;
    if (!start_fighter_battle(fb, false, false, 0, 0, {}, {.types = patch})) return;
    for (int i = 0; i < 1000 && !fb.battles->battle(); ++i) fb.host->tick_once();
    CHECK(sweep_prepare_battle(*fb.host, *fb.battles));
    const auto shooter = type_of(*fb.d, "S10_Corvette");
    const auto fighter = type_of(*fb.d, "S10_TIE");
    const auto check = [&](bool squadron, float amount, double measured, double expected, bool failure) {
        bool sent = false;
        fb.host->set_object_animation_hook([&](SimHost&) {
            auto* b = fb.battles->battle();
            if (!b || sent) return;
            tc::DamageRequest hit;
            for (const auto& u : b->units()) {
                if (!u.alive) continue;
                if (u.type == shooter) hit.source = u.id;
                if (u.type == fighter) hit.victim = u.id;
            }
            if (hit.source == tc::kNoObject || hit.victim == tc::kNoObject) return;
            auto& c = TacticalBattleTestAccess::combat(*b);
            const auto hp = c.data().units[c.desc_index(hit.source)].hardpoints.front();
            hit.projectile_desc = c.data().hardpoints[hp].projectile;
            hit.source_is_projectile = true;
            hit.amount = amount;
            // An exposed fighter can lose the defense modifier before the sweep reads the tick.
            if (!squadron) {
                c.unit_modifiers(hit.victim)->insert(tc::ModList::Defense, 1, -1.0f, tc::kPermanent);
                c.modifier(hit.victim, tc::ModList::Defense);
            }
            c.take_damage(hit, b->frame());
            if (!squadron) {
                c.unit_modifiers(hit.victim)->clear();
                c.modifier(hit.victim, tc::ModList::Defense);
            }
            sent = true;
        });
        SweepLimits limits;
        limits.group = 1;
        limits.attack_frames = 30;
        const auto target = squadron ? type_of(*fb.d, "S10_TIE_Squadron") : fighter;
        const auto result = sweep_group(*fb.host, *fb.battles, shooter, false, target, squadron, limits);
        fb.host->set_object_animation_hook({});
        CHECK(sent && result.error.empty() && result.weapons.size() == 1);
        if (result.weapons.empty()) return;
        const auto& damage = result.weapons.front().damage;
        CHECK(damage.measured == measured);
        CHECK(damage.expected == expected);
        const auto flag = std::ranges::find(result.failed, "shot_damage:S10_Corvette/HP_S10_Laser_B");
        CHECK((flag != result.failed.end()) == failure);
    };
    check(true, 150, 37.5, 37.5, false);  // four recipients
    check(true, 30, 7.5, 37.5, true);     // a weak shot must still fail
    check(true, 300, 75, 37.5, true);     // twice the projectile data
    check(false, 150, 300, 300, false);   // defense -1
}

// #2510: a fresh firing attempt must not inherit the preceding carrier's squadron.
void test_sweep_replaces_launched_fighters() {
    FighterBattle fb;
    // A very slow projectile leaves the weapon without damage, forcing all four retries.
    const auto slow = [](std::string xml) {
        const std::string speed = "<Max_Speed>40</Max_Speed>";
        xml.replace(xml.find(speed), speed.size(), "<Max_Speed>0.01</Max_Speed>");
        return xml;
    };
    if (!start_fighter_battle(fb, false, true, 0, 0, {}, {.types = slow})) return;
    for (int i = 0; i < 1000 && !fb.battles->battle(); ++i) fb.host->tick_once();
    CHECK(sweep_prepare_battle(*fb.host, *fb.battles));
    const auto carrier = type_of(*fb.d, "S10_Carrier");
    const auto fighter = type_of(*fb.d, "S10_TIE");
    std::set<objects::ObjectId> carriers;
    size_t peak = 0;
    fb.host->set_object_animation_hook([&](SimHost& host) {
        if (!fb.battles->battle()) return;
        size_t launched = 0;
        for (const auto& u : fb.battles->battle()->units()) {
            if (!u.alive || host.tactical()->primary().owner(u.h) != 0) continue;
            if (u.type == carrier) carriers.insert(u.id);
            if (u.type == fighter) ++launched;
        }
        peak = std::max(peak, launched);
    });
    SweepLimits limits;
    limits.group = 1;
    limits.attack_frames = 60;
    const auto frigate = type_of(*fb.d, "S10_Frigate");
    limits.plain_targets.push_back({frigate, false, fb.d->types.get(frigate, objects::tags::CategoryMask)});
    const auto result = sweep_group(*fb.host, *fb.battles, carrier, false, frigate, false, limits);
    fb.host->set_object_animation_hook({});
    CHECK(result.error.empty());
    CHECK(carriers.size() > 1);
    CHECK(peak == 3);  // one squadron
}

// S7 t22 (FIGHTER_FLYING §4.9): an auto target moves a squadron only after it is pushed into the squadron's formation. One
// battle, in phases:
//  A. no order yet: no formation, because this fixture's Team has no TEAM_LOCOMOTOR and is not adopted. Then an Attack_Move(position) through the nearest enemy: the enemy (the auto target) is
//     pushed while the move is under way (Attack_Move_Response_Range) and the squadron starts its attack run (the PR #19
//     review: such squadrons never did);
//  B. Stop leaves the formation: the squadron idles next to its auto target for 300 frames and never attacks it;
//  C. a plain move to where it is gives it a formation again: the auto target lies within Idle_Chase_Range + range of the
//     slot goal, is pushed and attacked;
//  D. the pushed target turns friendly (Change_Owner): Directed_Combat finds no goal and runs enter_idle, which drops the
//     members' combat targets (the team target, §4.7 step 4) and keeps the formation.
void test_fighter_auto_push() {
    namespace mv = tactical::movement;
    using R = commands::RejectReason;
    FighterBattle fb;
    if (!start_fighter_battle(fb, false)) return;
    enum class Ph { Wait, AttackMove, Stopped, Idle, Converted, Done } ph = Ph::Wait;
    std::vector<objects::ObjectId> members;
    objects::ObjectId squad = objects::kNoObjectId, enemy = objects::kNoObjectId, pushed = objects::kNoObjectId;
    uint32_t since = 0;
    bool no_formation_at_start = false, am_dc = false, am_moving = false, am_pushed = false;
    bool stop_cleared = false, b_auto = false, b_dc = false, c_formation = false, c_dc = false, c_pushed = false;
    bool d_idle = false, d_dropped = false, d_kept = false;
    std::vector<objects::ObjectId> converted;
    mv::LocoState prev = mv::LocoState::None;
    for (uint64_t t = 0; t < 9000 && ph != Ph::Done; ++t) {
        fb.host->tick_once();
        TacticalBattle* b = fb.battles->battle();
        TacticalMode* tm = fb.host->tactical();
        if (!b || !tm) {
            if (ph != Ph::Wait) break;
            continue;
        }
        const objects::ObjectStore& st = tm->primary();
        if (ph == Ph::Wait) {
            if (b->frame() != 3) continue;
            for (const mv::FighterSquad& s : b->movement().fighter_squads())
                if (!s.members.empty() && st.owner(st.find(s.members.front())) == 0) {
                    members = s.members;
                    squad = s.id;
                }
            CHECK(members.size() == 3);
            if (members.empty()) break;
            no_formation_at_start = b->fighter_formation(squad) == nullptr;
            const Vec3 sp = st.position(st.find(members.front()));
            float best = 0.0f;
            for (const objects::ObjectHandle h : st.owned_by(1)) {
                if (!st.alive(h) || !b->movement().has_unit(st.id(h))) continue;
                const Vec3 p = st.position(h);
                const float d2 = (p.x - sp.x) * (p.x - sp.x) + (p.y - sp.y) * (p.y - sp.y);
                if (enemy == objects::kNoObjectId || d2 < best) {
                    enemy = st.id(h);
                    best = d2;
                }
            }
            CHECK(enemy != objects::kNoObjectId);
            if (enemy == objects::kNoObjectId) break;
            const Vec3 ep = st.position(st.find(enemy));
            const float dx = ep.x - sp.x, dy = ep.y - sp.y, len = std::sqrt(dx * dx + dy * dy);
            const float gx = std::clamp(ep.x + dx / len * 1500.0f, -3700.0f, 3700.0f), gy = std::clamp(ep.y + dy / len * 1500.0f, -3700.0f, 3700.0f);
            CHECK(b->order_move(*tm, 0, members, gx, gy, fb.host->random().synced(), mv::kNoFacing, true) == R::None);
            const FighterFormationRecord* r = b->fighter_formation(squad);
            CHECK(r && r->flags == mv::kMoveFlagAttackMove && b->fighter_pushed(squad).empty());
            ph = Ph::AttackMove;
            since = b->frame();
            continue;
        }
        const objects::ObjectId lead = members.front();
        if (!st.alive(st.find(lead)) || !b->movement().has_unit(lead)) break;
        const mv::UnitView v = b->movement().view(lead);
        const FighterFormationRecord* r = b->fighter_formation(squad);
        switch (ph) {
            case Ph::AttackMove:
                if (v.loco_state == mv::LocoState::FighterDirectedCombat) {
                    am_dc = true;
                    am_moving = !v.arrived;
                    am_pushed = r && !b->fighter_pushed(squad).empty();
                    CHECK(b->order_stop(*tm, 0, members) == R::None);
                    stop_cleared = b->fighter_formation(squad) == nullptr;
                    ph = Ph::Stopped;
                    since = b->frame();
                } else if (b->frame() > since + 2500) {
                    ph = Ph::Done;
                }
                break;
            case Ph::Stopped:
                for (const objects::ObjectId m : members) b_auto = b_auto || b->combat().auto_target(m) != objects::kNoObjectId;
                b_dc = b_dc || v.loco_state == mv::LocoState::FighterDirectedCombat;
                if (b->frame() >= since + 300) {
                    Vec3 lp = st.position(st.find(lead));
                    // the attack-move's scan cube R + Rr (FIGHTER_FLYING §4.10 A) engages earlier, so the stop can
                    // leave the squadron beyond R + Idle_Chase_Range of the enemy: the idle move ends 700 from it.
                    if (const objects::ObjectHandle eh = st.find(enemy); st.alive(eh)) {
                        const Vec3 ep = st.position(eh);
                        const float dx = lp.x - ep.x, dy = lp.y - ep.y, d = std::sqrt(dx * dx + dy * dy);
                        if (d > 700.0f) lp = Vec3{ep.x + dx / d * 700.0f, ep.y + dy / d * 700.0f, lp.z};
                    }
                    CHECK(b->order_move(*tm, 0, members, lp.x, lp.y, fb.host->random().synced()) == R::None);
                    const FighterFormationRecord* nr = b->fighter_formation(squad);
                    c_formation = nr && nr->flags == 0 && b->fighter_pushed(squad).empty();
                    ph = Ph::Idle;
                    since = b->frame();
                }
                break;
            case Ph::Idle:
                if (v.loco_state == mv::LocoState::FighterDirectedCombat && r && !b->fighter_pushed(squad).empty()) {
                    c_dc = true;
                    pushed = b->fighter_pushed(squad).back();
                    c_pushed = b->combat().has_unit(pushed);  // a ship (not a squadron)
                    if (c_pushed) CHECK(b->change_owner(*tm, st.find(pushed), 0));
                    if (c_pushed) converted.push_back(pushed);
                    ph = c_pushed ? Ph::Converted : Ph::Done;
                    since = b->frame();
                } else if (b->frame() > since + 600) {
                    ph = Ph::Done;
                }
                break;
            case Ph::Converted:
                if (prev != mv::LocoState::FighterIdle && v.loco_state == mv::LocoState::FighterIdle) {
                    d_idle = true;
                    d_dropped = true;
                    for (const objects::ObjectId m : members)
                        d_dropped = d_dropped && std::find(converted.begin(), converted.end(), b->combat().current_target(m)) == converted.end();
                    d_kept = r != nullptr;
                    ph = Ph::Done;
                } else if (b->frame() > since + 120) {
                    ph = Ph::Done;
                }
                // A ship pushed after the conversion (a second enemy in reach) turns friendly too, so Directed_Combat runs out
                // of goals (S8 t10-t12 shot timing brought one more frigate into reach).
                if (ph == Ph::Converted && r)
                    for (const objects::ObjectId k : b->fighter_pushed(squad))
                        if (std::find(converted.begin(), converted.end(), k) == converted.end() && b->combat().has_unit(k) &&
                            b->combat().owner(k) != 0) {
                            CHECK(b->change_owner(*tm, st.find(k), 0));
                            converted.push_back(k);
                        }
                break;
            default: break;
        }
        prev = v.loco_state;
    }
    std::printf("  auto push: squadron %d, enemy %d; attack-move: Directed_Combat %d (moving %d, pushed %d); stop: formation gone %d, "
                "auto target %d, Directed_Combat %d; idle move: formation %d, Directed_Combat %d (pushed %d); converted: idle %d, "
                "targets dropped %d, formation kept %d\n",
                squad, enemy, am_dc ? 1 : 0, am_moving ? 1 : 0, am_pushed ? 1 : 0, stop_cleared ? 1 : 0, b_auto ? 1 : 0, b_dc ? 1 : 0,
                c_formation ? 1 : 0, c_dc ? 1 : 0, pushed, d_idle ? 1 : 0, d_dropped ? 1 : 0, d_kept ? 1 : 0);
    CHECK(no_formation_at_start);
    CHECK(am_dc && am_moving && am_pushed);
    CHECK(stop_cleared && b_auto && !b_dc);
    CHECK(c_formation && c_dc && c_pushed);
    CHECK(d_idle && d_dropped && d_kept);
}

// #1823: a squadron nobody has ordered holds where it was put. The adopt 0x39bcb0 gives it a formation that has already
// arrived there (Issue_Degenerate_Move 0x4f7360), so the chase test measures Idle_Chase_Range from that point and the
// squadron engages by itself. Stop 0x4261f0 takes the formation away, except from a type with MoveAttackWhileStopped
// (0x397160), which is adopted again at once.
namespace {
template <bool AttackWhileStopped>
std::string holding_squadron(std::string t) {
    const auto put = [&t](const std::string& at, const std::string& text) {
        const size_t p = t.find(at);
        CHECK(p != std::string::npos);
        if (p != std::string::npos) t.replace(p, at.size(), text);
    };
    put("<Idle_Chase_Range>200.0</Idle_Chase_Range>", "<Idle_Chase_Range>9000.0</Idle_Chase_Range>");
    put("<Team Name=\"Team\"><Behavior>TEAM</Behavior>", "<Team Name=\"Team\"><Behavior>TEAM</Behavior><SpaceBehavior>TEAM_LOCOMOTOR</SpaceBehavior>");
    if (AttackWhileStopped)
        put("<SpaceUnit Name=\"S10_TIE\">", "<SpaceUnit Name=\"S10_TIE\"><MoveAttackWhileStopped>True</MoveAttackWhileStopped>");
    return t;
}
}  // namespace

// ledger: verifies GameObjectType.MoveAttackWhileStopped
void test_fighter_hold(bool attack_while_stopped) {
    namespace mv = tactical::movement;
    FighterBattle fb;
    if (!start_fighter_battle(fb, false, false, 0, 0, {}, {.types = attack_while_stopped ? holding_squadron<true> : holding_squadron<false>})) return;
    std::vector<objects::ObjectId> members;
    objects::ObjectId squad = objects::kNoObjectId;
    bool held = false, engaged = false, stopped = false, held_after_stop = false, engaged_after_stop = false;
    uint32_t stop_frame = 0, chases = 0;
    bool chasing = false;
    for (uint64_t t = 0; t < 3000 && !(stopped && fb.battles->battle() && fb.battles->battle()->frame() > stop_frame + 1500); ++t) {
        fb.host->tick_once();
        TacticalBattle* b = fb.battles->battle();
        TacticalMode* tm = fb.host->tactical();
        if (!b || !tm) {
            if (!members.empty()) break;
            continue;
        }
        const objects::ObjectStore& st = tm->primary();
        if (members.empty()) {
            for (const mv::FighterSquad& s : b->movement().fighter_squads())
                if (!s.members.empty() && st.owner(st.find(s.members.front())) == 0) {
                    members = s.members;
                    squad = s.id;
                }
            if (members.empty()) continue;
            const FighterFormationRecord* r = b->fighter_formation(squad);
            const Vec3 at = st.position(st.find(squad));
            // the squadron circles its hold point, so its centre is only near it
            held = r && r->flags == 0 && r->goal_object == kNoObjectId && std::hypot(r->goal.x - at.x, r->goal.y - at.y) < 100.0f;
        }
        if (!st.alive(st.find(members.front())) || !b->movement().has_unit(members.front())) break;
        const Vec3 at = st.position(st.find(members.front()));
        const objects::ObjectHandle target = st.find(b->combat().current_target(members.front()));
        const Vec3 to = st.alive(target) ? st.position(target) : Vec3{1.0e6f, 0.0f, 0.0f};
        const bool attacking = !b->fighter_pushed(squad).empty() && std::hypot(to.x - at.x, to.y - at.y) < 500.0f &&
                               b->movement().view(members.front()).loco_state == mv::LocoState::FighterDirectedCombat;
        if (!stopped) {
            // the chase starts outside weapon range and runs until the squadron attacks: its goal stays a valid target
            const bool pushed = !b->fighter_pushed(squad).empty();
            if (pushed && !chasing) ++chases;
            chasing = pushed;
            engaged = engaged || attacking;
            if (!engaged) continue;
            CHECK(b->order_stop(*tm, 0, members) == commands::RejectReason::None);
            stopped = true;
            stop_frame = b->frame();
            held_after_stop = b->fighter_formation(squad) != nullptr && b->fighter_pushed(squad).empty();
        } else {
            engaged_after_stop = engaged_after_stop || attacking;
        }
    }
    std::printf("  hold (MoveAttackWhileStopped %d): formation %d, engaged %d in %u chase(s); after Stop: formation %d, engaged %d\n", attack_while_stopped ? 1 : 0,
                held ? 1 : 0, engaged ? 1 : 0, chases, held_after_stop ? 1 : 0, engaged_after_stop ? 1 : 0);
    CHECK(held && engaged && stopped && chases == 1);
    CHECK(held_after_stop == attack_while_stopped && engaged_after_stop == attack_while_stopped);
}

// #1820: Hunt for Enemies on an idle squadron, through the player's ability command. The hunt's own order is an attack-move of
// the whole squadron (0x628820, block flags 1), so it engages on the way; a manual move ends the hunt (0x38f5d0).
void test_fighter_hunt() {
    namespace mv = tactical::movement;
    constexpr uint8_t kHunt = 6;
    FighterBattle fb;
    const auto hunter = [](std::string t) {
        const auto put = [&t](const std::string& at, const std::string& extra) {
            const size_t p = t.find(at);
            CHECK(p != std::string::npos);
            if (p != std::string::npos) t.insert(p + at.size(), extra);
        };
        put("<SpaceUnit Name=\"S10_TIE\">", "<Unit_Abilities_Data SubObjectList=\"Yes\"><Unit_Ability><Type>HUNT</Type></Unit_Ability></Unit_Abilities_Data>");
        put("<SpaceBehavior>FIGHTER_LOCOMOTOR", ", HUNT");
        put("<Team Name=\"Team\">", "<SpaceBehavior>TEAM_LOCOMOTOR</SpaceBehavior>");
        return t;
    };
    if (!start_fighter_battle(fb, false, false, 0, 0, {}, {.types = hunter})) return;
    std::vector<objects::ObjectId> members;
    objects::ObjectId squad = objects::kNoObjectId;
    uint32_t on_frame = 0, order_frame = 0;
    bool engaged = false, manual = false;
    const auto hunting = [&](const TacticalBattle& b) {
        return std::any_of(members.begin(), members.end(), [&b](objects::ObjectId m) { return b.abilities().hunting(m); });
    };
    for (uint64_t t = 0; t < 6000 && !manual; ++t) {
        fb.host->tick_once();
        TacticalBattle* b = fb.battles->battle();
        TacticalMode* tm = fb.host->tactical();
        if (!b || !tm) {
            if (!members.empty()) break;
            continue;
        }
        const objects::ObjectStore& st = tm->primary();
        if (members.empty()) {
            if (b->frame() < 3) continue;
            for (const mv::FighterSquad& s : b->movement().fighter_squads())
                if (!s.members.empty() && st.owner(st.find(s.members.front())) == 0) {
                    members = s.members;
                    squad = s.id;
                }
            CHECK(!members.empty());
            if (members.empty()) return;
            commands::EventData on(commands::EventType::SetUnitAbilityMode);  // what the HUD button and hotkey send
            on.set("ability", kHunt).set("on", 1u);
            on.set_ids("units", std::vector<uint32_t>(members.begin(), members.end()));
            fb.host->submit(0, on);
            continue;
        }
        if (!st.alive(st.find(members.front())) || !b->movement().has_unit(members.front())) break;
        if (on_frame == 0) {
            if (hunting(*b)) on_frame = b->frame();
            continue;
        }
        const FighterFormationRecord* r = b->fighter_formation(squad);
        if (order_frame == 0 && r && r->flags == mv::kMoveFlagAttackMove) order_frame = b->frame();
        engaged = engaged || (!b->fighter_pushed(squad).empty() &&
                              b->movement().view(members.front()).loco_state == mv::LocoState::FighterDirectedCombat);
        if (!engaged) continue;
        CHECK(hunting(*b));  // its own orders keep it on
        CHECK(b->order_move(*tm, 0, members, -3000.0f, 0.0f, fb.host->random().synced()) == commands::RejectReason::None);
        CHECK(!hunting(*b) && b->fighter_formation(squad)->flags == 0);
        manual = true;
    }
    std::printf("  hunt: on at frame %u, attack-move at frame %u, engaged %d, a manual move ends it %d\n", on_frame, order_frame, engaged ? 1 : 0,
                manual ? 1 : 0);
    CHECK(on_frame != 0 && order_frame != 0 && order_frame <= on_frame + 60);
    CHECK(engaged && manual);
}

// S7 t24 (STATION_HANGARS_SOUND §2.5, A1_READINGS §33.4, FIGHTER_FLYING §4.9): a moving carrier's launch is a guard of the
// carrier. The launched squadron's formation record is {flags 0x02, goal object = the carrier} with a host follow, so its
// chase range is Guard_Chase_Range around the carrier; when the carrier moves away, the squadron re-paths to it (at most
// once per 30 frames, when the carrier is more than half the leader's attack range from the recorded goal) and keeps the
// guard record (flags, goal object). S7 t28 / t35 (A1_READINGS §33.4.1): while the carrier moves the squadron, within
// R = min(range / 2, Space_Guard_Range 750) of it, flies a copy of its path at most twice its speed (only while
// the squadron's formation moves, FIGHTER_FLYING §4.11 A; the leader's goal reaches the carrier's destination). A new
// order of the squadron ends the follow (a plain move record, a position block).
void test_hangar_escort_guard() {
    namespace mv = tactical::movement;
    using R = commands::RejectReason;
    FighterBattle fb;
    if (!start_fighter_battle(fb, false, true)) return;
    const uint32_t carrier_type = type_of(*fb.d, "S10_Carrier");
    objects::ObjectId carrier = objects::kNoObjectId, squad = objects::kNoObjectId;
    std::vector<objects::ObjectId> members;
    bool guard_record = false, followed = false, kept = true, ended = false, capped = false, copied = false;
    uint32_t launch_frame = 0, move_frame = 0, follow_frame = 0, copy_frame = 0;
    mv::V2 dest{};
    for (uint64_t t = 0; t < 5000; ++t) {
        fb.host->tick_once();
        TacticalBattle* b = fb.battles->battle();
        TacticalMode* tm = fb.host->tactical();
        if (!b || !tm) {
            if (carrier != objects::kNoObjectId) break;
            continue;
        }
        const objects::ObjectStore& st = tm->primary();
        if (carrier == objects::kNoObjectId) {
            for (const objects::ObjectHandle h : st.owned_by(0))
                if (st.alive(h) && st.type(h) == carrier_type) carrier = st.id(h);
            if (carrier == objects::kNoObjectId) continue;
        }
        if (!st.alive(st.find(carrier))) break;
        const Vec3 cp = st.position(st.find(carrier));
        if (squad == objects::kNoObjectId) {
            for (const mv::FighterSquad& s : b->movement().fighter_squads()) {
                const FighterFormationRecord* r = b->fighter_formation(s.id);
                if (!s.members.empty() && r && r->goal_object == carrier) {
                    squad = s.id;
                    members = s.members;
                    // the movement layer's formation holds the guard block as its only block.
                    const mv::FighterFormation* fg = b->movement().fighter_formation(s.id);
                    guard_record = r->flags == mv::kMoveFlagGuardMove && b->fighter_pushed(s.id).empty() && fg && fg->blocks.size() == 1 &&
                                   fg->blocks[0].kind == mv::kFighterBlockObject && fg->blocks[0].object == carrier &&
                                   fg->blocks[0].flags == mv::kMoveFlagGuardMove && fg->next > b->frame() && fg->follow;
                }
            }
            if (squad == objects::kNoObjectId) {
                if (b->frame() > 300) break;
                continue;
            }
            launch_frame = b->frame();
            // The carrier moves 1500 away (inside the playable box); the escort is not ordered.
            dest = {cp.x, cp.y + (cp.y > 0.0f ? -1500.0f : 1500.0f)};
            const objects::ObjectId cid[1] = {carrier};
            CHECK(b->order_move(*tm, 0, cid, dest.x, dest.y, fb.host->random().synced()) == R::None);
            move_frame = b->frame();
            continue;
        }
        const FighterFormationRecord* r = b->fighter_formation(squad);
        if (!r || members.empty() || !b->movement().has_unit(members.front())) break;
        kept = kept && r->flags == mv::kMoveFlagGuardMove && r->goal_object == carrier;
        const mv::UnitView v = b->movement().view(members.front());
        // while the carrier moves, the squadron formation's speed (F +0x21c) is capped at min(its own speed,
        // 2 x the carrier's speed) and, its centre within R of the carrier, it flies a copy of the carrier's path (its goal =
        // the carrier's goal point).
        const mv::UnitView cv = b->movement().view(carrier);
        const bool c_moving = cv.has_goal && !cv.arrived;
        if (const mv::FighterFormation* ff = b->movement().fighter_formation(squad);
            ff && c_moving && ff->speed >= 0.0f && ff->speed <= 2.0f * cv.max_speed)
            capped = true;
        if (!copied && c_moving && v.has_goal && v.goal.x == cv.goal.x && v.goal.y == cv.goal.y) {
            copied = true;
            copy_frame = b->frame();
        }
        // the follow is the path copy / re-path of the formation (FIGHTER_FLYING §4.11 A): the leader's goal moved
        // with the carrier to its destination while the guard block stays the formation's only block.
        const mv::FighterFormation* ff = b->movement().fighter_formation(squad);
        const bool guard_kept = ff && ff->blocks.size() == 1 && ff->blocks[0].object == carrier;
        const float gx = v.goal.x - dest.x, gy = v.goal.y - dest.y;
        if (!followed && guard_kept && v.has_goal && gx * gx + gy * gy < 600.0f * 600.0f) {
            followed = true;
            follow_frame = b->frame();
            // A plain move order of the squadron replaces the guard: no follow any more.
            const Vec3 lp = st.position(st.find(members.front()));
            CHECK(b->order_move(*tm, 0, members, lp.x, lp.y, fb.host->random().synced()) == R::None);
            const FighterFormationRecord* nr = b->fighter_formation(squad);
            const mv::FighterFormation* nf = b->movement().fighter_formation(squad);
            ended = nr && nr->flags == 0 && nr->goal_object == objects::kNoObjectId && nf && nf->blocks.size() == 1 &&
                    nf->blocks[0].kind == mv::kFighterBlockPosition && (nf->blocks[0].flags & mv::kMoveFlagGuardMove) == 0;
            break;
        }
        if (b->frame() > move_frame + 3000) break;
    }
    std::printf("  escort guard: carrier %d squadron %d launched frame %u (guard record %d); carrier moved frame %u to (%.0f, %.0f); "
                "followed %d (frame %u), speed cap %d, path copy %d (frame %u), guard kept %d, new order ends the follow %d\n",
                carrier, squad, launch_frame, guard_record ? 1 : 0, move_frame, static_cast<double>(dest.x), static_cast<double>(dest.y),
                followed ? 1 : 0, follow_frame, capped ? 1 : 0, copied ? 1 : 0, copy_frame, kept ? 1 : 0, ended ? 1 : 0);
    CHECK(carrier != objects::kNoObjectId && squad != objects::kNoObjectId && members.size() == 3);
    CHECK(guard_record);
    CHECK(followed && kept && ended);
    CHECK(capped && copied);
}

// s78f review (FIGHTER_FLYING §4.11 B 1 / B 3, 0x4160a0): host and movement stack agree around a shift waypoint: a
// launched escort (guard of its carrier) gets a shift-queued waypoint while the carrier moves: the waypoint goes to
//     the bottom of the movement stack and the host record still mirrors the guard on top (flags 0x02, goal object = the
//     carrier; Rr from the first block = the waypoint's); once the carrier stops the guard pops and the record follows the
//     waypoint (a position block: no guard, no object, goal = the waypoint).
void test_escort_waypoint() {
    namespace mv = tactical::movement;
    using R = commands::RejectReason;
    FighterBattle fb;
    if (!start_fighter_battle(fb, false, true)) return;
    const uint32_t carrier_type = type_of(*fb.d, "S10_Carrier");
    objects::ObjectId carrier = objects::kNoObjectId, squad = objects::kNoObjectId;
    std::vector<objects::ObjectId> members;
    mv::V2 wp{};
    bool queued = false, guard_while_moving = false, still_guard = true, popped = false, follows_wp = false;
    bool shown = false, shown_after = true;  // #2274: what the HUD marks (queued_orders)
    uint32_t pop_frame = 0, stop_frame = 0, guard_frames = 0;
    for (uint64_t t = 0; t < 6000; ++t) {
        fb.host->tick_once();
        TacticalBattle* b = fb.battles->battle();
        TacticalMode* tm = fb.host->tactical();
        if (!b || !tm) {
            if (carrier != objects::kNoObjectId) break;
            continue;
        }
        const objects::ObjectStore& st = tm->primary();
        if (carrier == objects::kNoObjectId) {
            for (const objects::ObjectHandle h : st.owned_by(0))
                if (st.alive(h) && st.type(h) == carrier_type) carrier = st.id(h);
            if (carrier == objects::kNoObjectId) continue;
        }
        if (!st.alive(st.find(carrier))) break;
        const Vec3 cp = st.position(st.find(carrier));
        if (squad == objects::kNoObjectId) {
            for (const mv::FighterSquad& s : b->movement().fighter_squads())
                if (const FighterFormationRecord* r = b->fighter_formation(s.id); !s.members.empty() && r && r->goal_object == carrier) {
                    squad = s.id;
                    members = s.members;
                }
            if (squad == objects::kNoObjectId) {
                if (b->frame() > 300) break;
                continue;
            }
            const objects::ObjectId cid[1] = {carrier};
            CHECK(b->order_move(*tm, 0, cid, cp.x, cp.y + (cp.y > 0.0f ? -1200.0f : 1200.0f), fb.host->random().synced()) == R::None);
            wp = {cp.x + (cp.x > 0.0f ? -1500.0f : 1500.0f), cp.y};
            CHECK(b->order_move(*tm, 0, members, wp.x, wp.y, fb.host->random().synced(), mv::kNoFacing, false, true) == R::None);
            const mv::FighterFormation* ff = b->movement().fighter_formation(squad);
            queued = ff && ff->blocks.size() == 2 && ff->blocks[0].kind == mv::kFighterBlockPosition && ff->blocks[1].object == carrier &&
                     (ff->blocks[1].flags & mv::kMoveFlagGuardMove) != 0;
            shown = std::all_of(members.begin(), members.end(), [&](objects::ObjectId m) {
                const auto q = b->queued_orders(m);
                return q.size() == 1 && q[0].kind == TacticalBattle::QueuedOrder::Kind::Move && q[0].x == wp.x && q[0].y == wp.y;
            });
            continue;
        }
        if (members.empty() || !b->movement().has_unit(members.front())) break;
        const FighterFormationRecord* r = b->fighter_formation(squad);
        const mv::FighterFormation* ff = b->movement().fighter_formation(squad);
        if (!r || !ff || ff->blocks.empty()) break;
        const mv::UnitView cv = b->movement().view(carrier);
        const bool c_moving = cv.has_goal && !cv.arrived;
        if (!c_moving && stop_frame == 0) stop_frame = b->frame();
        const bool guard_top = ff->blocks.back().kind == mv::kFighterBlockObject && ff->blocks.back().object == carrier &&
                               (ff->blocks.back().flags & mv::kMoveFlagGuardMove) != 0;
        if (!popped && guard_top) {
            const FighterOrderView ov = b->fighter_order_view(*r);
            const bool g = r->flags == mv::kMoveFlagGuardMove && r->goal_object == carrier && ov.first_flags == 0;
            still_guard = still_guard && g;
            if (c_moving) {
                guard_while_moving = guard_while_moving || g;
                ++guard_frames;
            }
        }
        if (!popped && ff->blocks.size() == 1 && ff->blocks[0].kind == mv::kFighterBlockPosition) {
            popped = true;
            pop_frame = b->frame();
            shown_after = !b->queued_orders(members.front()).empty();
        }
        if (popped && !follows_wp && b->frame() > pop_frame) {
            follows_wp = r->flags == 0 && r->goal_object == objects::kNoObjectId && r->goal.x == ff->blocks[0].point.x &&
                         r->goal.y == ff->blocks[0].point.y && std::abs(r->goal.x - wp.x) < 1.0f && std::abs(r->goal.y - wp.y) < 1.0f;
            break;
        }
        if (b->frame() > 4000) break;
    }
    std::printf("  escort + shift waypoint: squadron %d queued below the guard %d, guard record while the carrier moves %d "
                "(%u frames, kept %d), carrier stopped frame %u, guard popped %d (frame %u), record follows the waypoint %d\n",
                squad, queued ? 1 : 0, guard_while_moving ? 1 : 0, guard_frames, still_guard ? 1 : 0, stop_frame, popped ? 1 : 0,
                pop_frame, follows_wp ? 1 : 0);
    CHECK(squad != objects::kNoObjectId && queued && guard_while_moving && still_guard);
    CHECK(popped && stop_frame > 0 && pop_frame <= stop_frame + 2u * mv::kFighterGuardInterval + 1u && follows_wp);
    CHECK(shown && !shown_after);
}

// s78f review (FIGHTER_FLYING §4.11 B 1 / B 3 "new group move"): an Attack on an enemy already in range (exec_attack moves
// nobody) still replaces the squadron's whole stack (a launch guard with a shift waypoint below it) by the object block.
void test_escort_attack_in_range() {
    namespace mv = tactical::movement;
    using R = commands::RejectReason;
    FighterBattle fb;
    if (!start_fighter_battle(fb, false, true)) return;
    const uint32_t carrier_type = type_of(*fb.d, "S10_Carrier");
    objects::ObjectId carrier = objects::kNoObjectId, squad = objects::kNoObjectId, enemy = objects::kNoObjectId;
    bool two = false, attack_stack = false, attack_record = false, in_range = false;
    for (uint64_t t = 0; t < 3000 && squad == objects::kNoObjectId; ++t) {
        fb.host->tick_once();
        TacticalBattle* b = fb.battles->battle();
        TacticalMode* tm = fb.host->tactical();
        if (!b || !tm) continue;
        const objects::ObjectStore& st = tm->primary();
        if (carrier == objects::kNoObjectId)
            for (const objects::ObjectHandle h : st.owned_by(0))
                if (st.alive(h) && st.type(h) == carrier_type) carrier = st.id(h);
        if (carrier == objects::kNoObjectId) continue;
        std::vector<objects::ObjectId> members;
        for (const mv::FighterSquad& s : b->movement().fighter_squads())
            if (const FighterFormationRecord* r = b->fighter_formation(s.id); !s.members.empty() && r && r->goal_object == carrier) {
                squad = s.id;
                members = s.members;
            }
        if (squad == objects::kNoObjectId) {
            if (b->frame() > 300) break;
            continue;
        }
        const Vec3 cp = st.position(st.find(carrier));
        CHECK(b->order_move(*tm, 0, members, cp.x + 900.0f, cp.y, fb.host->random().synced(), mv::kNoFacing, false, true) == R::None);
        const mv::FighterFormation* ff = b->movement().fighter_formation(squad);
        two = ff && ff->blocks.size() == 2 && ff->blocks[1].object == carrier;
        for (const objects::ObjectHandle h : st.owned_by(1))
            if (st.alive(h) && b->movement().has_unit(st.id(h)) && b->combat().has_unit(st.id(h)) &&
                b->movement().view(st.id(h)).locomotor != mv::LocomotorKind::Fighter) {
                enemy = st.id(h);
                break;
            }
        CHECK(enemy != objects::kNoObjectId);
        if (enemy == objects::kNoObjectId) break;
        const Vec3 ep = st.position(st.find(enemy));
        in_range = true;
        for (size_t k = 0; k < members.size(); ++k) {
            const Vec3 at{ep.x + 15.0f * static_cast<float>(k + 1), ep.y + 20.0f, ep.z};
            CHECK(b->teleport(*tm, members[k], at, Vec3{1, 0, 0}));
            const float dx = at.x - ep.x, dy = at.y - ep.y;
            in_range = in_range && std::sqrt(dx * dx + dy * dy) <= 80.0f;  // exec_attack: inside 0.8 x max(range, 100)
        }
        CHECK(b->order_attack(*tm, 0, members, enemy, fb.host->random().synced()) == R::None);
        const mv::FighterFormation* af = b->movement().fighter_formation(squad);
        attack_stack = af && af->blocks.size() == 1 && af->blocks[0].kind == mv::kFighterBlockObject && af->blocks[0].object == enemy &&
                       af->blocks[0].flags == 0 && !af->blocks[0].pushed;
        const FighterFormationRecord* ar = b->fighter_formation(squad);
        attack_record = ar && ar->flags == 0 && ar->goal_object == enemy;
    }
    std::printf("  in-range attack: squadron %d (guard + waypoint stack %d), enemy %d in range %d: stack replaced by the object "
                "block %d (record %d)\n",
                squad, two ? 1 : 0, enemy, in_range ? 1 : 0, attack_stack ? 1 : 0, attack_record ? 1 : 0);
    CHECK(squad != objects::kNoObjectId && two && in_range && attack_stack && attack_record);
}

// #1407, #1776: the zero-radius search at 0x59caa0 starts at the offset chosen by
// 0x5d31e0. With open space, the carrier approaches from its side at 90% of reach.
void test_space_attack_closes_1407() {
    namespace mv = tactical::movement;
    using R = commands::RejectReason;
    FighterBattle fb;
    if (!start_fighter_battle(fb, false, true)) return;
    const uint32_t carrier_type = type_of(*fb.d, "S10_Carrier");
    bool ordered = false, goal_ok = false;
    float gd = -1.0f, d0 = -1.0f;
    objects::ObjectId carrier_id = objects::kNoObjectId;
    for (uint64_t t = 0; t < 600 && !ordered; ++t) {
        fb.host->tick_once();
        TacticalBattle* b = fb.battles->battle();
        TacticalMode* tm = fb.host->tactical();
        if (!b || !tm || b->frame() < 200) continue;  // past the arrivals
        const objects::ObjectStore& st = tm->primary();
        objects::ObjectId carrier = objects::kNoObjectId, enemy = objects::kNoObjectId;
        for (const objects::ObjectHandle h : st.owned_by(0))
            if (st.alive(h) && st.type(h) == carrier_type) carrier = st.id(h);
        for (const objects::ObjectHandle h : st.owned_by(1))
            if (st.alive(h) && b->movement().has_unit(st.id(h)) && b->combat().has_unit(st.id(h)) &&
                b->movement().view(st.id(h)).locomotor != mv::LocomotorKind::Fighter && enemy == objects::kNoObjectId)
                enemy = st.id(h);
        CHECK(carrier != objects::kNoObjectId && enemy != objects::kNoObjectId);
        if (carrier == objects::kNoObjectId || enemy == objects::kNoObjectId) break;
        const Vec3 ep = st.position(st.find(enemy));
        const tactical::Aabb& bb = tm->bounds();
        const float sx = ep.x - 3000.0f >= bb.min.x + 100.0f ? ep.x - 3000.0f : ep.x + 3000.0f;
        CHECK(b->teleport(*tm, carrier, Vec3{sx, ep.y, ep.z}, Vec3{1, 0, 0}));
        // the slow carrier must live through the approach under fire (this checks where it goes, not the fight)
        const_cast<tactical::combat::CombatSystem&>(b->combat()).make_invulnerable(carrier, 1000000, b->frame());
        d0 = std::fabs(sx - ep.x);
        CHECK(b->order_attack(*tm, 0, std::span<const objects::ObjectId>(&carrier, 1), enemy, fb.host->random().synced()) == R::None);
        ordered = true;
        carrier_id = carrier;
        const mv::UnitView v = b->movement().view(carrier);
        gd = std::sqrt((v.goal.x - ep.x) * (v.goal.x - ep.x) + (v.goal.y - ep.y) * (v.goal.y - ep.y));
        goal_ok = v.has_goal && gd >= 1259.9f && gd <= 1350.0f && (v.goal.x - ep.x) * (sx - ep.x) > 0.0f;
    }
    // then it flies there and arrives (the path ends at the searched spot)
    bool arrived = false, failed = false;
    uint64_t frames = 0;
    for (; frames < 1500 && ordered && !arrived && !failed; ++frames) {
        fb.host->tick_once();
        TacticalBattle* b = fb.battles->battle();
        TacticalMode* tm = fb.host->tactical();
        if (!b || !tm) break;
        const objects::ObjectStore& st = tm->primary();
        const bool alive = st.alive(st.find(carrier_id)) && b->movement().has_unit(carrier_id);
        if (!alive) {
            std::printf("    f%llu carrier gone\n", static_cast<unsigned long long>(frames));
            break;
        }
        const mv::UnitView v = b->movement().view(carrier_id);
        arrived = v.arrived;
        failed = v.failed;
    }
    std::printf("  #1407 space attack approach: from %.0f out, the goal is %.0f from the enemy; arrived %d failed %d after %llu "
                "frames\n",
                static_cast<double>(d0), static_cast<double>(gd), arrived ? 1 : 0, failed ? 1 : 0,
                static_cast<unsigned long long>(frames));
    CHECK(ordered && goal_ok && arrived);
}

objects::ObjectId live_ship(const objects::ObjectStore& st, int owner, uint32_t type) {
    for (auto h : st.owned_by(owner))
        if (st.alive(h) && st.type(h) == type) return st.id(h);
    return objects::kNoObjectId;
}

// #1612, #1658: the attack order and the weapons must agree after a range change.
// Compare a single ship and a mixed group against the same hull after the arrivals.
enum class AttackBand { Normal, Narrow, WideHull, WideHold, BareHull };
CrcLog run_space_attack_ranges(uint32_t workers, bool group, bool moving, AttackBand band = AttackBand::Normal) {
    namespace tc = tactical::combat;
    FighterBattle fb;
    const auto hull = [band](std::string xml) {
        if (band == AttackBand::Narrow) {
            xml.insert(xml.find("<Custom_Soft_Footprint_Radius>60"),
                       "<Targeting_Min_Attack_Distance>650</Targeting_Min_Attack_Distance>");
        }
        const std::string extent = band == AttackBand::Normal || band == AttackBand::Narrow ? "120" : "400";
        xml.insert(xml.find("<Custom_Soft_Footprint_Radius>60"),
                   "<Custom_Hard_XExtent>" + extent + "</Custom_Hard_XExtent><Custom_Hard_YExtent>" + extent +
                   "</Custom_Hard_YExtent><Scale_Factor>0.5</Scale_Factor>");
        return xml;
    };
    if (!start_fighter_battle(fb, false, true, workers, 0, {}, {.types = hull})) return {};
    const auto carrier = type_of(*fb.d, "S10_Carrier"), frigate = type_of(*fb.d, "S10_Frigate");
    for (int i = 0; i < 600; ++i) {
        fb.host->tick_once();
        TacticalBattle* b = fb.battles->battle();
        TacticalMode* tm = fb.host->tactical();
        if (!b || !tm || b->frame() < 200) continue;
        const auto& st = tm->primary();
        const auto ship = live_ship(st, 0, carrier), escort = live_ship(st, 0, frigate), enemy = live_ship(st, 1, frigate);
        const auto corvette = live_ship(st, 0, type_of(*fb.d, "S10_Corvette"));
        if (ship == objects::kNoObjectId || enemy == objects::kNoObjectId) break;
        if (group && (escort == objects::kNoObjectId || corvette == objects::kNoObjectId)) break;
        auto& combat = const_cast<tc::CombatSystem&>(b->combat());
        const Vec3 ep = st.position(st.find(enemy));
        const float side = ep.x - 1800.0f > tm->bounds().min.x ? -1.0f : 1.0f;
        auto place = [&](objects::ObjectId id, float distance) {
            CHECK(b->teleport(*tm, id, {ep.x + side * distance, ep.y, ep.z}, {-side, 0, 0}));
            combat.make_invulnerable(id, 10000, b->frame());
        };
        if (band == AttackBand::BareHull) {
            combat.set_hardpoint_health(enemy, 0, 0.0f);
            combat.set_hardpoint_health(enemy, 1, 0.0f);
        }
        // Keep the target alive while the escort fires during the approach.
        combat.make_invulnerable(enemy, 10000, b->frame());
        // At 810 the targeting footprint is in range but the centered hardpoint cannot reach.
        const bool hold = moving || band == AttackBand::WideHold;
        place(ship, moving ? 600.0f : (hold ? 810.0f : 1200.0f));
        combat.unit_modifiers(ship)->insert(tc::ModList::FireRange, 1, -0.5f, tc::kPermanent);
        std::vector<objects::ObjectId> ships{ship};
        if (group) {
            place(escort, 1600.0f);
            combat.unit_modifiers(escort)->insert(tc::ModList::FireRange, 2, 0.5f, tc::kPermanent);
            ships.push_back(escort);
            // The unmodified third ship reaches the near edge of the frigate (1400 + 60).
            place(corvette, 1460.0f);
            ships.push_back(corvette);
        }
        if (moving) {
            // A prior move toward the enemy must not carry an in-range attacker through its target.
            CHECK(b->order_move(*tm, 0, ships, ep.x, ep.y, fb.host->random().synced()) == commands::RejectReason::None);
            CHECK(b->movement().view(ship).has_goal);
        }
        CHECK(b->order_attack(*tm, 0, ships, enemy, fb.host->random().synced()) == commands::RejectReason::None);
        CHECK(combat.can_hit(ship, enemy) == (hold ? tc::CanHit::Yes : tc::CanHit::OutOfMaxRange));
        CHECK(b->movement().view(ship).has_goal == !hold);
        CHECK(combat.attack_goal(ship) == enemy);
        if (!hold) {
            const auto goal = b->movement().view(ship).goal;
            // A 60-unit hull extends both limits. Exactly 710 is still inside the minimum.
            const float distance = std::hypot(goal.x - ep.x, goal.y - ep.y);
            if (band == AttackBand::Narrow) CHECK(distance > 710.0f && distance <= 730.0f);
            if (band == AttackBand::Normal) CHECK(std::fabs(distance - 684.0f) < 1.0f);
            if (band == AttackBand::WideHull) CHECK(distance <= 730.0f);
            if (band == AttackBand::BareHull) CHECK(distance <= 700.0f);
        }
        if (group) {
            CHECK(combat.can_hit(escort, enemy) == tc::CanHit::Yes);
            CHECK(!b->movement().view(escort).has_goal);
            CHECK(combat.can_hit(corvette, enemy) == tc::CanHit::Yes);
            CHECK(!b->movement().view(corvette).has_goal);
            place(corvette, 1461.0f);
            const objects::ObjectId one[] = {corvette};
            CHECK(b->order_attack(*tm, 0, one, enemy, fb.host->random().synced()) == commands::RejectReason::None);
            CHECK(combat.can_hit(corvette, enemy) == tc::CanHit::OutOfMaxRange);
            CHECK(b->movement().view(corvette).has_goal);
        }
        bool closed = false, fired = false;
        float closest = 1200.0f;
        for (int tick = 1; tick <= (moving ? 180 : 500) && (moving || !fired); ++tick) {
            fb.host->tick_once();
            if (fb.battles->battle() != b || !st.alive(st.find(enemy)) || !st.alive(st.find(ship))) break;
            const Vec3 pos = st.position(st.find(ship));
            closed = closed || std::fabs(pos.x - ep.x) < 1100.0f;
            closest = std::min(closest, std::fabs(pos.x - ep.x));
            if (fired) continue;
            for (const auto& shot : combat.shot_events())
                if (shot.shooter == ship && shot.target == enemy) fired = true;
            if (fired) {
                const Vec3 target = st.position(st.find(enemy));
                std::printf("  #1612 group %d workers %u first shot +%d, distance %.1f\n", group, workers, tick,
                            std::hypot(pos.x - target.x, pos.y - target.y));
            }
        }
        CHECK(closed && fired);
        if (band == AttackBand::Narrow) {
            // The target crosses the old endpoint. It is now too close even
            // though the old destination is still in range on its far side.
            place(ship, 1700.0f);
            place(enemy, 0.0f);
            CHECK(b->order_attack(*tm, 0, ships, enemy, fb.host->random().synced()) == commands::RejectReason::None);
            const auto old = b->movement().view(ship).goal;
            place(enemy, 1440.0f);
            CHECK(combat.can_hit(ship, enemy) == tc::CanHit::InsideMinRange);
            CHECK(combat.can_hit_from(ship, {old.x, old.y, ep.z}, enemy) == tc::CanHit::Yes);
            for (int tick = 0; tick < 10; ++tick) fb.host->tick_once();
            CHECK((b->movement().view(ship).goal.x - ep.x) * side > 1700.0f);
        }
        if (moving) {
            CHECK(closest >= 590.0f);
            // After the initial hold, the target moves out of the carrier's range.
            // A longer-ranged escort can stay put. No second order is sent.
            const float y = ep.y + (ep.y + 950.0f < tm->bounds().max.y ? 900.0f : -900.0f);
            CHECK(b->teleport(*tm, enemy, {ep.x, y, ep.z}, {side, 0, 0}));
            // A retreat turn temporarily owns movement even if combat still has its order.
            combat.set_flag(ship, tc::kUnitRetreating, true);
            for (int tick = 0; tick < 10; ++tick) fb.host->tick_once();
            CHECK(!b->movement().view(ship).has_goal || b->movement().turning_in_place(ship));
            combat.set_flag(ship, tc::kUnitRetreating, false);
            bool pursued = false, engaged_again = false;
            for (int tick = 1; tick <= 300; ++tick) {
                fb.host->tick_once();
                if (fb.battles->battle() != b || !st.alive(st.find(enemy)) || !st.alive(st.find(ship))) break;
                if (!pursued && b->movement().view(ship).has_goal && !b->movement().turning_in_place(ship)) {
                    CHECK(tick <= 10 && b->frame() % 10 == static_cast<uint32_t>(enemy) % 10);
                    pursued = true;
                }
                if (group) {
                    // Aiming may turn the escort in place. Its position must hold.
                    if (b->movement().view(escort).has_goal) CHECK(b->movement().turning_in_place(escort));
                    const auto p = st.position(st.find(escort));
                    CHECK(std::hypot(p.x - ep.x - side * 1600.0f, p.y - ep.y) < 1.0f);
                }
                for (const auto& shot : combat.shot_events())
                    if (shot.shooter == ship && shot.target == enemy && tick > 10) engaged_again = true;
            }
            CHECK(pursued && engaged_again);
            CHECK(b->order_stop(*tm, 0, ships) == commands::RejectReason::None);
            CHECK(combat.attack_goal(ship) == tc::kNoObject);
            CHECK(b->teleport(*tm, enemy, {ep.x - side * 1200.0f, ep.y, ep.z}, {side, 0, 0}));
            CHECK(combat.can_hit(ship, enemy) == tc::CanHit::OutOfMaxRange);
            for (int tick = 0; tick < 20; ++tick) fb.host->tick_once();
            CHECK(!b->movement().view(ship).has_goal);
            CHECK(b->order_attack(*tm, 0, ships, enemy, fb.host->random().synced()) == commands::RejectReason::None);
            CHECK(b->order_facing(*tm, 0, ships, 90.0f, fb.host->random().synced()) == commands::RejectReason::None);
            CHECK(combat.attack_goal(ship) == tc::kNoObject);
        }
        return fb.host->crc_log();
    }
    CHECK(false);
    return {};
}

void test_space_attack_ranges() {
    for (const auto band : {AttackBand::Narrow, AttackBand::WideHull, AttackBand::WideHold, AttackBand::BareHull}) {
        const auto serial = run_space_attack_ranges(0, false, false, band);
        const auto parallel = run_space_attack_ranges(2, false, false, band);
        CHECK(!serial.records.empty() && !first_divergence(serial, parallel).diverged);
    }
    for (bool group : {false, true}) {
        for (bool moving : {false, true}) {
            const auto serial = run_space_attack_ranges(0, group, moving);
            const auto parallel = run_space_attack_ranges(2, group, moving);
            CHECK(!serial.records.empty() && !first_divergence(serial, parallel).diverged);
        }
    }
}

// #2268: a group attacks a frigate that flies across its course. It aims at where the target will be (0x5cff60, 0x583930). When a
// ship would end out of range, here at the latest because the target turns back, the whole layer gets a new arc in one tick
// (0x5d55f0). The pace of the first order is gone then: retail hands 0x5d4730 the ships' speed where a first order hands it
// their time. A retail recording shows it: four Nebulon-Bs start paced and are at full speed 30 frames later.
CrcLog run_space_attack_moving(uint32_t workers) {
    namespace mv = tactical::movement;
    FighterBattle fb;
    const auto hyperspace = [](std::string t) {  // the locomotor that flies a reinforcement in
        const std::string from = "STARSHIP_LOCOMOTOR";
        for (size_t p = t.find(from); p != std::string::npos; p = t.find(from, p)) t.replace(p, from.size(), "SIMPLE_SPACE_LOCOMOTOR");
        return t;
    };
    if (!start_fighter_battle(fb, false, true, workers, 0, {}, {.types = hyperspace})) return {};
    for (int i = 0; i < 600; ++i) {
        fb.host->tick_once();
        TacticalBattle* b = fb.battles->battle();
        TacticalMode* tm = fb.host->tactical();
        if (!b || !tm || b->frame() < 200) continue;
        const auto& st = tm->primary();
        const auto& move = b->movement();
        auto& combat = const_cast<tactical::combat::CombatSystem&>(b->combat());
        auto& rng = fb.host->random().synced();
        const auto type = [&](const char* name) { return type_of(*fb.d, name); };
        const std::vector<objects::ObjectId> ships{live_ship(st, 0, type("S10_Frigate")), live_ship(st, 0, type("S10_Corvette")),
                                                   live_ship(st, 0, type("S10_Carrier"))};
        const objects::ObjectId target = live_ship(st, 1, type("S10_Frigate"));
        CHECK(std::count(ships.begin(), ships.end(), objects::kNoObjectId) == 0 && target != objects::kNoObjectId);
        const auto& box = tm->bounds();
        const float x = box.min.x + 300.0f, y = box.min.y + 300.0f;
        for (const auto id : ships) combat.make_invulnerable(id, 10000, b->frame());
        combat.make_invulnerable(target, 10000, b->frame());
        const auto target_to = [&](float to) {
            CHECK(b->order_move(*tm, 1, std::span{&target, 1}, x + 3500.0f, to, rng) == commands::RejectReason::None);
        };
        const auto attack = [&] {
            for (size_t n = 0; n < ships.size(); ++n)
                CHECK(b->teleport(*tm, ships[n], {x + 100.0f * static_cast<float>(n), y + 500.0f * static_cast<float>(n), 0.0f}, {1, 0, 0}));
            CHECK(b->teleport(*tm, target, {x + 3500.0f, y, 0.0f}, {0, 1, 0}));
            target_to(box.max.y - 300.0f);
            for (int n = 0; n < 30; ++n) fb.host->tick_once();
            CHECK(b->order_attack(*tm, 0, ships, target, rng) == commands::RejectReason::None);
            CHECK(move.view(ships[1]).cohesion_speed < move.view(ships[1]).max_speed);
        };
        const auto goals = [&] {
            std::vector<mv::V2> at;
            for (const auto id : ships) at.push_back(move.view(id).goal);
            return at;
        };
        const auto position = [&] { return st.position(st.find(target)); };

        // The arc of the first order lies around the place the target reaches later.
        attack();
        const auto first = goals();
        const Vec3 start = position();
        float stand_off = 1.0e9f;
        for (const auto id : ships) stand_off = std::min(stand_off, combat.space_attack_offset(id, target, combat.attack_range(id), -1));
        const auto off_arc = [&] {
            float worst = 0.0f;
            for (const mv::V2 g : first) worst = std::max(worst, std::fabs(std::hypot(g.x - position().x, g.y - position().y) - stand_off));
            return worst;
        };
        const float at_order = off_arc();
        float nearest = at_order, ahead = 0.0f;
        for (int n = 0; n < 600; ++n) {
            fb.host->tick_once();
            if (off_arc() >= nearest) continue;
            nearest = off_arc();
            ahead = std::hypot(position().x - start.x, position().y - start.y);
        }
        CHECK(at_order > 200.0f && nearest < 10.0f && ahead > 500.0f);

        // A ship that still flies in from hyperspace takes no path, so it is no reason to place the others again (0x624dc0: it
        // joins a coordinator when it is there). The first ship flies straight at a target that stays where it is.
        CHECK(b->order_stop(*tm, 0, std::span{ships}.subspan(1)) == commands::RejectReason::None);
        CHECK(b->teleport(*tm, ships[0], {x, y, 0.0f}, {1, 0, 0}) && b->teleport(*tm, target, {x + 3500.0f, y, 0.0f}, {0, 1, 0}));
        CHECK(b->script_reinforce(*tm, type("S10_Corvette"), 0, true, {x, y + 2200.0f, 0.0f}, false, 1, rng));
        CHECK(!b->arrivals().empty());
        if (b->arrivals().empty()) return {};
        const objects::ObjectId late = b->arrivals().back().id, both[] = {ships[0], late};
        CHECK(b->order_attack(*tm, 0, both, target, rng) == commands::RejectReason::None);
        for (int n = 0; n < 60; ++n) fb.host->tick_once();
        CHECK(!b->arrivals().empty() && move.view(ships[0]).cohesion_speed < move.view(ships[0]).max_speed);
        for (int n = 0; n < 200; ++n) fb.host->tick_once();
        CHECK(b->arrivals().empty() && move.view(late).has_goal);

        // The target turns back on their way. Every new place is one of the whole group's, without a pace.
        attack();
        for (int n = 0; n < 100; ++n) fb.host->tick_once();
        target_to(box.min.y + 100.0f);
        bool in_range = false;
        int placed = 0;
        for (int n = 0; n < 200 && !in_range; ++n) {
            const auto before = goals();
            fb.host->tick_once();
            for (const auto id : ships) in_range |= combat.can_hit(id, target) == tactical::combat::CanHit::Yes;
            const auto after = goals();
            if (in_range || after == before) continue;
            ++placed;
            for (size_t k = 0; k < ships.size(); ++k) {
                CHECK(!(after[k] == before[k]) && move.view(ships[k]).cohesion_speed > move.view(ships[k]).max_speed);
                if (k > 0) CHECK(after[k].y > after[k - 1].y);
            }
        }
        CHECK(placed > 0);
        bool fired[3] = {};
        for (int n = 0; n < 900; ++n) {
            fb.host->tick_once();
            for (const auto& shot : combat.shot_events())
                for (size_t k = 0; k < ships.size(); ++k) fired[k] |= shot.shooter == ships[k] && shot.target == target;
        }
        CHECK(fired[0] && fired[1] && fired[2]);
        std::printf("  #2268 workers %u: aimed %.0f ahead (arc off by %.1f), placed again %d times\n", workers,
                    static_cast<double>(ahead), static_cast<double>(nearest), placed);
        return fb.host->crc_log();
    }
    CHECK(false);
    return {};
}

void test_space_attack_moving() {
    const auto serial = run_space_attack_moving(0), parallel = run_space_attack_moving(2);
    CHECK(!serial.records.empty() && !first_divergence(serial, parallel).diverged);
}

// #1820: the toggle 0x3a4070 holds the unit (0x3a9880) before it returns, so the order that ends the ability, or that follows
// its button in the same tick, is carried out. The commands take the one order entry a tick's commands go through (apply_order). Stop 0x4261f0
// does not touch the ability: the unit stops and hunts again. Avoid Danger has no behaviour in retail and no shipped data uses
// it; the port toggles it as it does Lure.
// Without the hold in the toggle these cases fail: Move of a lone fighter and of a ship (all three modes), and the lone
// fighter's Hunt with QueuedMove. The others pass without it and guard the rest of the order path.
enum class Hunter { Squadron, LoneFighter, Ship };
enum class HuntEnd { Move, QueuedMove, Attack, Stop };
constexpr uint8_t kHuntMode = 6, kLureMode = 10, kAvoidMode = 12;

std::string hunter_types(std::string t) {
    const auto put = [&t](const std::string& at, const std::string& extra) {
        const size_t p = t.find(at);
        CHECK(p != std::string::npos);
        if (p != std::string::npos) t.insert(p + at.size(), extra);
    };
    const std::string modes = "<Unit_Ability><Type>HUNT</Type></Unit_Ability>"
                              "<Unit_Ability><Type>LURE</Type><Expiration_Seconds>60</Expiration_Seconds></Unit_Ability>"
                              "<Unit_Ability><Type>AVOID_DANGER</Type></Unit_Ability>";
    put("<SpaceUnit Name=\"S10_TIE\">", "<Unit_Abilities_Data SubObjectList=\"Yes\">" + modes + "</Unit_Abilities_Data>");
    put("<Unit_Abilities_Data SubObjectList=\"Yes\">\n   <Unit_Ability><Type>POWER_TO_WEAPONS", "");  // the frigate's, inherited by the corvette
    put("<Recharge_Seconds>20</Recharge_Seconds>\n    <Mod_Multiplier>WEAPON_DELAY_MULTIPLIER, 0.5</Mod_Multiplier><Mod_Multiplier>SPEED_MULTIPLIER, 0.5f</Mod_Multiplier></Unit_Ability>", modes);
    put("<SpaceBehavior>FIGHTER_LOCOMOTOR", ", HUNT, LURE, AVOID_DANGER");
    const size_t ship = t.find("<SpaceBehavior>STARSHIP_LOCOMOTOR");
    CHECK(ship != std::string::npos);
    if (ship != std::string::npos) t.replace(ship, 33, "<SpaceBehavior>SIMPLE_SPACE_LOCOMOTOR, HUNT, LURE, AVOID_DANGER");
    put("<Team Name=\"Team\">", "<SpaceBehavior>TEAM_LOCOMOTOR</SpaceBehavior>");
    return t;
}

CrcLog run_ability_ended_by_order(uint32_t workers, uint8_t mode, Hunter kind, HuntEnd end) {
    namespace ev = commands::ev;
    FighterBattle fb;
    if (!start_fighter_battle(fb, false, false, workers, 0, {}, {.types = hunter_types})) return {};
    std::vector<objects::ObjectId> units;
    objects::ObjectId enemy = objects::kNoObjectId;
    TacticalBattle* b = nullptr;
    for (uint64_t t = 0; t < 600 && units.empty(); ++t) {
        fb.host->tick_once();
        b = fb.battles->battle();
        TacticalMode* tm = fb.host->tactical();
        if (!b || !tm || b->frame() < 60) continue;
        const objects::ObjectStore& st = tm->primary();
        enemy = live_ship(st, 1, type_of(*fb.d, "S10_Frigate"));
        if (kind == Hunter::Squadron) {
            for (const auto& s : b->movement().fighter_squads())
                if (!s.members.empty() && st.owner(st.find(s.members.front())) == 0) units = s.members;
        } else if (kind == Hunter::Ship) {
            units = {live_ship(st, 0, type_of(*fb.d, "S10_Corvette"))};
        } else {
            objects::SpawnParams p;
            p.type = static_cast<objects::TypeIndex>(type_of(*fb.d, "S10_TIE"));
            p.owner = 0;
            p.position = {3000.0f, 2500.0f, 0.0f};  // no target in range: 0x628b40 does not hunt with one
            p.facing = {1.0f, 0.0f, 0.0f};
            units = {st.id(b->script_spawn(*tm, p))};
        }
        auto& combat = const_cast<tactical::combat::CombatSystem&>(b->combat());
        for (const objects::ObjectId id : units) combat.make_invulnerable(id, 10000, b->frame());
        combat.make_invulnerable(enemy, 10000, b->frame());
    }
    CHECK(!units.empty() && enemy != objects::kNoObjectId);
    if (units.empty() || enemy == objects::kNoObjectId) return {};
    const objects::ObjectId lead = units.front();
    const std::vector<uint32_t> ids(units.begin(), units.end());
    const auto& st = fb.host->tactical()->primary();
    const auto apply = [&](const commands::EventData& e) {
        CHECK(b->apply_order(*fb.host->tactical(), 0, e, units, fb.host->random().synced()) == commands::RejectReason::None);
    };
    const auto toggle = [&](bool on) {
        commands::EventData e(commands::EventType::SetUnitAbilityMode);
        e.set("ability", mode).set("on", on ? 1u : 0u);
        e.set_ids("units", ids);
        apply(e);
    };
    const auto on = [&] { return b->abilities().is_active(lead, mode); };
    toggle(true);
    for (int t = 0; t < 30; ++t) fb.host->tick_once();
    CHECK(on());
    if (mode == kHuntMode)
        for (int t = 0; t < 300 && !b->movement().view(lead).has_goal; ++t) fb.host->tick_once();
    CHECK(mode != kHuntMode || b->movement().view(lead).has_goal);
    const Vec3 from = st.position(st.find(lead)), foe = st.position(st.find(enemy));
    const Vec3 dest{from.x > 0.0f ? from.x - 1500.0f : from.x + 1500.0f, from.y > 0.0f ? from.y - 1500.0f : from.y + 1500.0f, 0.0f};
    if (mode != kHuntMode) toggle(false);  // no order ends these two: the button does, in the same tick as the order
    if (end == HuntEnd::Attack) {
        apply(ev::attack(static_cast<uint32_t>(enemy), ids));
    } else if (end == HuntEnd::Stop) {
        apply(ev::stop());
    } else {
        commands::EventData e = ev::move_to_position(dest.x, dest.y, 0.0f);
        if (end == HuntEnd::QueuedMove) e.set_queued(true);
        apply(e);
    }
    const bool stopped = !b->movement().view(lead).has_goal;
    fb.host->tick_once();
    const bool still_on = on();
    bool moved_again = false;
    float nearest = 1.0e9f;
    const Vec3 to = end == HuntEnd::Attack ? foe : dest;
    const float start = std::hypot(to.x - from.x, to.y - from.y);
    CHECK(end != HuntEnd::Attack || start > 1400.0f);  // so that coming within 1400 needs a move
    // a squadron's container keeps the hunt's running move (0x39bcb0 refuses a team member), so a queued order follows it
    for (int t = 0; t < 1800 && fb.battles->battle() == b; ++t) {
        fb.host->tick_once();
        const Vec3 at = st.position(st.find(lead));
        nearest = std::min(nearest, std::hypot(to.x - at.x, to.y - at.y));
        moved_again = moved_again || b->movement().view(lead).has_goal;
    }
    std::printf("  mode %d, unit %d, order %d: stopped %d, still on %d, %.0f from the goal of the order, nearest %.0f\n", mode, static_cast<int>(kind),
                static_cast<int>(end), stopped ? 1 : 0, still_on ? 1 : 0, start, nearest);
    if (end == HuntEnd::Stop) {
        CHECK(stopped && still_on && moved_again);
    } else {
        CHECK(!still_on && !on());
        CHECK(nearest < (end == HuntEnd::Attack ? 1400.0f : start * 0.25f));
    }
    return fb.host->crc_log();
}

void test_ability_ended_by_order(uint8_t mode, Hunter kind, HuntEnd end) {
    const auto serial = run_ability_ended_by_order(0, mode, kind, end), parallel = run_ability_ended_by_order(2, mode, kind, end);
    CHECK(!serial.records.empty() && !first_divergence(serial, parallel).diverged);
}

void test_ability_orders() {
    for (const Hunter kind : {Hunter::Squadron, Hunter::LoneFighter, Hunter::Ship}) {
        for (const HuntEnd end : {HuntEnd::Move, HuntEnd::QueuedMove, HuntEnd::Attack, HuntEnd::Stop}) test_ability_ended_by_order(kHuntMode, kind, end);
        for (const uint8_t mode : {kLureMode, kAvoidMode}) test_ability_ended_by_order(mode, kind, HuntEnd::Move);
    }
}

// #1823: a fighter without a squadron. The adopt of a first movement lock leaves a formation that it has alone, and Stop gives
// a MoveAttackWhileStopped type its holding formation each time, not only after an order.
void test_lone_fighter_hold() {
    namespace mv = tactical::movement;
    FighterBattle fb;
    const auto stopped_attacker = [](std::string xml) {
        const std::string at = "<SpaceUnit Name=\"S10_TIE\">";
        CHECK(xml.find(at) != std::string::npos);
        return xml.insert(xml.find(at) + at.size(), "<MoveAttackWhileStopped>True</MoveAttackWhileStopped>");
    };
    if (!start_fighter_battle(fb, false, false, 0, 0, {}, {.types = stopped_attacker})) return;
    for (uint64_t t = 0; t < 600; ++t) {
        fb.host->tick_once();
        TacticalBattle* b = fb.battles->battle();
        TacticalMode* tm = fb.host->tactical();
        if (!b || !tm || b->frame() < 60) continue;
        const objects::ObjectStore& st = tm->primary();
        objects::SpawnParams p;
        p.type = static_cast<objects::TypeIndex>(type_of(*fb.d, "S10_TIE"));
        p.owner = 0;
        p.position = {3000.0f, 3400.0f, 0.0f};  // no enemy within its chase range
        p.facing = {1.0f, 0.0f, 0.0f};
        const objects::ObjectId one[] = {st.id(b->script_spawn(*tm, p))};
        const auto holds = [&] {
            const mv::FighterFormation* f = b->movement().fighter_formation(one[0]);
            return f && f->blocks.size() == 1 && f->blocks[0].kind == mv::kFighterBlockPosition && b->fighter_formation(one[0]);
        };
        for (int i = 0; i < 2; ++i) {
            CHECK(b->order_stop(*tm, 0, one) == commands::RejectReason::None && holds());
            fb.host->tick_once();
        }
        const Vec3 at = st.position(st.find(one[0]));
        const Vec3 dest{at.x - 400.0f, at.y - 600.0f, 0.0f};
        CHECK(b->order_move(*tm, 0, one, dest.x, dest.y, fb.host->random().synced(), mv::kNoFacing, true) == commands::RejectReason::None);
        for (int i = 0; i < 900 && b->movement().has_coordinator(one[0]); ++i) fb.host->tick_once();
        CHECK(!b->movement().has_coordinator(one[0]) && b->fighter_pushed(one[0]).empty());  // the attack-move's path has run out
        b->script_first_lock(*tm, one[0]);
        CHECK(b->movement().has_coordinator(one[0]));
        const FighterFormationRecord* r = b->fighter_formation(one[0]);
        CHECK(r && r->flags == mv::kMoveFlagAttackMove && std::hypot(r->goal.x - dest.x, r->goal.y - dest.y) < 1.0f);
        return;
    }
    CHECK(false);
}

// #1837: an attack order on a hard point measures its range and its stop to that hard point and adds the target's radius
// (0x5673b0, 0x4f6e40 -> 0x397780), not to the hull with its footprint extent. The target's two hard points sit 300 ahead
// of and behind its centre. Range 1400, radius 200, footprint 10: the ship stops 0.9 x 1600 = 1440 from the hard point; by
// the hull rule it would stop 0.9 x 1410 = 1269 from the centre.
// That is a station's rule. On a ship the 1440 run from its centre (0x583930). [port] They run from the hard point again when it
// is out of range from there: 300 behind the centre it would be 1740 away.
enum class HardpointOrder { NearSide, FarSide, FromInside, DiesOnApproach, DiesUnderFire, MinRange, ShipNearSide, ShipFarSide, ShipFarEnd };
CrcLog run_hardpoint_order(uint32_t workers, HardpointOrder kind) {
    namespace tc = tactical::combat;
    FighterBattle fb;
    const auto wide = [](std::string xml) {
        const std::string radius = "<Custom_Soft_Footprint_Radius>60</Custom_Soft_Footprint_Radius>";
        xml.replace(xml.find(radius), radius.size(),
                    "<Custom_Soft_Footprint_Radius>200</Custom_Soft_Footprint_Radius>"
                    "<Custom_Hard_XExtent>10</Custom_Hard_XExtent><Custom_Hard_YExtent>10</Custom_Hard_YExtent>");
        return xml;
    };
    if (!start_fighter_battle(fb, false, false, workers, 0, {}, {.types = wide})) return {};
    for (int i = 0; i < 600; ++i) {
        fb.host->tick_once();
        TacticalBattle* b = fb.battles->battle();
        TacticalMode* tm = fb.host->tactical();
        if (!b || !tm || b->frame() < 200) continue;
        const auto& st = tm->primary();
        const auto ship = live_ship(st, 0, type_of(*fb.d, "S10_Corvette")), enemy = live_ship(st, 1, type_of(*fb.d, "S10_Frigate"));
        if (ship == objects::kNoObjectId || enemy == objects::kNoObjectId) break;
        auto& combat = const_cast<tc::CombatSystem&>(b->combat());
        auto& data = const_cast<tc::CombatData&>(combat.data());
        const auto& points = data.units[combat.desc_index(enemy)].hardpoints;
        const bool on_ship = kind >= HardpointOrder::ShipNearSide;
        data.units[combat.desc_index(enemy)].space_layer = on_ship ? 2u : 8u;  // Frigate, StaticObject
        const float ahead = kind == HardpointOrder::ShipFarSide ? 150.0f : 300.0f;
        data.hardpoints[points[0]].attach_offset = {ahead, 0.0f, 0.0f};
        data.hardpoints[points[1]].attach_offset = {-ahead, 0.0f, 0.0f};
        if (kind == HardpointOrder::MinRange) {  // range 600, minimum 500: 0x5683a0 measures the minimum to the hard point too
            auto& own = data.units[combat.desc_index(ship)];
            own.max_attack_distance = 600.0f;
            own.min_attack_distance = 500.0f;
        }
        const bool far_side = kind == HardpointOrder::FarSide || kind == HardpointOrder::MinRange ||
                              kind == HardpointOrder::ShipFarSide || kind == HardpointOrder::ShipFarEnd;
        const float toward = far_side ? 1.0f : -1.0f;  // the target's facing along x
        const Vec3 at{1000.0f, 0.0f, 0.0f};
        CHECK(b->teleport(*tm, enemy, at, {toward, 0, 0}));
        CHECK(b->teleport(*tm, ship, {at.x - (kind == HardpointOrder::FromInside ? 1850.0f : 2600.0f), 0, 0}, {1, 0, 0}));
        combat.make_invulnerable(ship, 10000, b->frame());
        combat.make_invulnerable(enemy, 10000, b->frame());
        const auto distance = [&](int32_t hardpoint) {
            const Vec3 p = st.position(st.find(ship));
            tactical::Vec3 to{at.x, at.y, at.z};
            if (hardpoint >= 0) CHECK(combat.hardpoint_world(enemy, hardpoint, to));
            return std::hypot(to.x - p.x, to.y - p.y);
        };
        const objects::ObjectId one[] = {ship};
        CHECK(b->order_attack(*tm, 0, one, enemy, fb.host->random().synced(), 0) == commands::RejectReason::None);
        CHECK(b->movement().view(ship).has_goal == (kind != HardpointOrder::FromInside));
        // Runs until the ship has rested for 120 ticks; true when it fired at the target meanwhile.
        const auto settle = [&] {
            bool fired = false;
            for (int tick = 0, rest = 0; tick < 1500 && rest < 120; ++tick) {
                fb.host->tick_once();
                if (fb.battles->battle() != b) return false;
                const auto v = b->movement().view(ship);
                rest = !v.has_goal && v.speed == 0.0f ? rest + 1 : 0;
                if (rest == 0) continue;
                for (const auto& shot : combat.shot_events()) fired = fired || (shot.shooter == ship && shot.target == enemy);
            }
            return fired;
        };
        if (kind == HardpointOrder::DiesOnApproach) {
            for (int tick = 0; tick < 60; ++tick) fb.host->tick_once();
            CHECK(b->movement().view(ship).has_goal);
            combat.set_hardpoint_health(enemy, 0, 0.0f);
        }
        const bool fired = settle();
        std::printf("  #1837 case %d: rests %.0f from the hull, %.0f from the hard point, fired %d\n", static_cast<int>(kind), distance(-1), distance(0),
                    fired ? 1 : 0);
        CHECK(fired);
        switch (kind) {
            case HardpointOrder::NearSide:
            case HardpointOrder::FarSide:
            case HardpointOrder::ShipFarEnd:
            case HardpointOrder::DiesUnderFire: CHECK(std::fabs(distance(0) - 1440.0f) < 5.0f && combat.ordered_hardpoint(ship) == 0); break;
            case HardpointOrder::FromInside: CHECK(std::fabs(distance(0) - 1550.0f) < 1.0f && combat.ordered_hardpoint(ship) == 0); break;
            // 0.9 x (600 + 200) from the hard point, only 420 from the hull
            case HardpointOrder::MinRange: {
                const Vec3 p = st.position(st.find(ship));
                CHECK(std::fabs(distance(0) - 720.0f) < 5.0f && combat.ordered_hardpoint(ship) == 0);
                CHECK(combat.space_attack_hit_from(ship, {p.x, p.y, p.z}, enemy, 0) == tc::CanHit::Yes);
                CHECK(combat.space_attack_hit_from(ship, {p.x, p.y, p.z}, enemy) == tc::CanHit::InsideMinRange);
                break;
            }
            case HardpointOrder::ShipNearSide:
            case HardpointOrder::ShipFarSide: CHECK(std::fabs(distance(-1) - 1440.0f) < 5.0f && combat.ordered_hardpoint(ship) == 0); break;
            case HardpointOrder::DiesOnApproach: CHECK(std::fabs(distance(1) - 1440.0f) < 5.0f && combat.ordered_hardpoint(ship) == 1); break;
        }
        // Once the ordered hard point is dead the targeting service chooses the next one (0x633ae0 -> 0x394610), here out of range.
        if (kind == HardpointOrder::DiesUnderFire) {
            combat.set_hardpoint_health(enemy, 0, 0.0f);
            CHECK(settle());
            CHECK(combat.ordered_hardpoint(ship) == 1 && std::fabs(distance(1) - 1440.0f) < 5.0f);
        }
        return fb.host->crc_log();
    }
    CHECK(false);
    return {};
}

void test_hardpoint_order() {
    for (const auto kind : {HardpointOrder::NearSide, HardpointOrder::FarSide, HardpointOrder::FromInside, HardpointOrder::DiesOnApproach,
                            HardpointOrder::DiesUnderFire, HardpointOrder::MinRange, HardpointOrder::ShipNearSide,
                            HardpointOrder::ShipFarSide, HardpointOrder::ShipFarEnd}) {
        const auto serial = run_hardpoint_order(0, kind), parallel = run_hardpoint_order(2, kind);
        CHECK(!serial.records.empty() && !first_divergence(serial, parallel).diverged);
    }
}

// #1836: a slow-turning carrier starts broadside to an enemy just outside weapon range.
// The attack waypoint used to stay inside its turning circle indefinitely, even while it fired.
CrcLog run_hardpoint_approach(uint32_t workers, bool moving) {
    namespace tc = tactical::combat;
    FighterBattle fb;
    const auto slow_carrier = [](std::string xml) {
        xml.insert(xml.find("<HardPoints>HP_S10_Laser_A, HP_S10_Bay"),
                   "<Max_Speed>3.15</Max_Speed><Max_Rate_Of_Turn>0.4</Max_Rate_Of_Turn>"
                   "<OverrideAcceleration>0.15</OverrideAcceleration><OverrideDeceleration>0.3</OverrideDeceleration>");
        return xml;
    };
    if (!start_fighter_battle(fb, false, true, workers, 0, {.space_steering = true, .parallel_combat = true},
                              {.types = slow_carrier})) return {};
    for (int i = 0; i < 600; ++i) {
        fb.host->tick_once();
        TacticalBattle* b = fb.battles->battle();
        TacticalMode* tm = fb.host->tactical();
        if (!b || !tm || b->frame() < 200) continue;
        const auto& st = tm->primary();
        const auto ship = live_ship(st, 0, type_of(*fb.d, "S10_Carrier")), enemy = live_ship(st, 1, type_of(*fb.d, "S10_Frigate"));
        if (ship == objects::kNoObjectId || enemy == objects::kNoObjectId) break;
        const Vec3 ep = st.position(st.find(enemy));
        CHECK(b->teleport(*tm, ship, {ep.x - 1500.0f, ep.y, ep.z}, {0, 1, 0}));
        auto& combat = const_cast<tc::CombatSystem&>(b->combat());
        combat.make_invulnerable(ship, 10000, b->frame());
        combat.make_invulnerable(enemy, 10000, b->frame());
        auto& rng = fb.host->random().synced();
        if (moving) {
            const objects::ObjectId ids[] = {ship};
            CHECK(b->order_move(*tm, 0, ids, ep.x, ep.y, rng) == commands::RejectReason::None);
            for (int j = 0; j < 25; ++j) fb.host->tick_once();
        }
        CHECK((b->movement().view(ship).speed > 0.0f) == moving);
        CHECK(combat.can_hit(ship, enemy) == tc::CanHit::OutOfMaxRange);
        auto attack = commands::ev::attack(static_cast<uint32_t>(enemy), {static_cast<uint32_t>(ship)});
        attack.set("ref2", 1u + static_cast<uint32_t>(tc::HardpointKind::WeaponLaser));
        CHECK(b->apply_order(*tm, 0, attack, {}, rng, nullptr) == commands::RejectReason::None);
        CHECK(combat.ordered_hardpoint(ship) == 0 && b->movement().view(ship).has_goal);

        float yaw = b->movement().view(ship).yaw, turn = 0.0f;
        bool fired_at_rest = false;
        for (int tick = 0; tick < 1000; ++tick) {
            if (tick == 800) {
                CHECK(fired_at_rest && combat.ordered_hardpoint(ship) == 0);
                combat.set_hardpoint_health(enemy, 0, 0.0f);
                fired_at_rest = false;
            }
            fb.host->tick_once();
            if (fb.battles->battle() != b) return {};
            const auto v = b->movement().view(ship);
            turn += std::fabs(std::remainder(v.yaw - yaw, 360.0f));
            yaw = v.yaw;
            if (v.has_goal || v.speed > 0.0f || b->movement().turning_in_place(ship)) continue;
            for (const auto& shot : combat.shot_events())
                if (shot.shooter == ship && shot.target == enemy) fired_at_rest = true;
        }
        CHECK(turn < 360.0f && fired_at_rest);
        CHECK(!b->movement().view(ship).has_goal && combat.can_hit(ship, enemy) == tc::CanHit::Yes);
        CHECK(combat.ordered_hardpoint(ship) == 1);
        return fb.host->crc_log();
    }
    return {};
}

void test_hardpoint_approach() {
    for (bool moving : {false, true}) {
        const auto serial = run_hardpoint_approach(0, moving);
        const auto parallel = run_hardpoint_approach(2, moving);
        CHECK(!serial.records.empty() && !parallel.records.empty() && !first_divergence(serial, parallel).diverged);
    }
}

// #1480: the ships carry no Custom_Soft_Footprint_Radius and no UnitCollisionClass, only a Space_Obstacle_Radius of 300 (as
// Thrawn's Revenge capitals have neither tag and are sized by their models: 0x397780 -> 0x373b30 reads the soft radius,
// else Space_Obstacle_Radius, else the model's half extent). The port's UnitCollisionClass stand-in gave every one of them
// 15, so the free-spot search next to the target found a spot inside its hull.
std::string big_hull_ships(std::string t) {
    const auto rep = [&t](const std::string& a, const std::string& b) {
        const size_t p = t.find(a);
        if (p != std::string::npos) t.replace(p, a.size(), b);
    };
    rep("<Custom_Soft_Footprint_Radius>60</Custom_Soft_Footprint_Radius>", "<Space_Obstacle_Radius>300</Space_Obstacle_Radius>");
    rep("<Custom_Soft_Footprint_Radius>30</Custom_Soft_Footprint_Radius></SpaceUnit>", "</SpaceUnit>");
    return t;
}

// #1480, #1776: 0x59caa0 checks occupancy around the chosen approach point.
// Track the whole path, including travel after firing starts. Each hull has radius 300.
void test_space_attack_hull_clear_1480() {
    namespace mv = tactical::movement;
    using R = commands::RejectReason;
    FighterBattle fb;
    const bool started = start_fighter_battle(fb, false, true, 0, 0, {}, {.types = big_hull_ships});
    if (!started) return;
    const uint32_t carrier_type = type_of(*fb.d, "S10_Carrier");
    bool ordered = false;
    objects::ObjectId carrier_id = objects::kNoObjectId, enemy_id = objects::kNoObjectId;
    for (uint64_t t = 0; t < 600 && !ordered; ++t) {
        fb.host->tick_once();
        TacticalBattle* b = fb.battles->battle();
        TacticalMode* tm = fb.host->tactical();
        if (!b || !tm || b->frame() < 200) continue;  // past the arrivals
        const objects::ObjectStore& st = tm->primary();
        objects::ObjectId carrier = objects::kNoObjectId, enemy = objects::kNoObjectId;
        for (const objects::ObjectHandle h : st.owned_by(0))
            if (st.alive(h) && st.type(h) == carrier_type) carrier = st.id(h);
        for (const objects::ObjectHandle h : st.owned_by(1))
            if (st.alive(h) && b->movement().has_unit(st.id(h)) && b->combat().has_unit(st.id(h)) &&
                b->movement().view(st.id(h)).locomotor != mv::LocomotorKind::Fighter && enemy == objects::kNoObjectId)
                enemy = st.id(h);
        CHECK(carrier != objects::kNoObjectId && enemy != objects::kNoObjectId);
        if (carrier == objects::kNoObjectId || enemy == objects::kNoObjectId) break;
        const Vec3 ep = st.position(st.find(enemy));
        const tactical::Aabb& bb = tm->bounds();
        const float sx = ep.x - 3000.0f >= bb.min.x + 100.0f ? ep.x - 3000.0f : ep.x + 3000.0f;
        CHECK(b->teleport(*tm, carrier, Vec3{sx, ep.y, ep.z}, Vec3{1, 0, 0}));
        auto& cs = const_cast<tactical::combat::CombatSystem&>(b->combat());
        CHECK(cs.target_radius(carrier) == 300.0f);
        CHECK(cs.target_radius(enemy) == 300.0f);
        cs.make_invulnerable(carrier, 1000000, b->frame());  // this checks where the two end up, not the fight
        cs.make_invulnerable(enemy, 1000000, b->frame());
        CHECK(b->order_attack(*tm, 0, std::span<const objects::ObjectId>(&carrier, 1), enemy, fb.host->random().synced()) == R::None);
        ordered = true;
        carrier_id = carrier;
        enemy_id = enemy;
    }
    bool arrived = false;
    float d = -1.0f;
    float closest = 1.0e9f;
    bool fired = false;
    uint64_t frames = 0;
    for (; frames < 2000 && ordered && !arrived; ++frames) {
        fb.host->tick_once();
        TacticalBattle* b = fb.battles->battle();
        TacticalMode* tm = fb.host->tactical();
        if (!b || !tm) break;
        const objects::ObjectStore& st = tm->primary();
        if (!st.alive(st.find(carrier_id)) || !st.alive(st.find(enemy_id)) || !b->movement().has_unit(carrier_id)) break;
        const Vec3 cp = st.position(st.find(carrier_id)), ep = st.position(st.find(enemy_id));
        d = std::sqrt((cp.x - ep.x) * (cp.x - ep.x) + (cp.y - ep.y) * (cp.y - ep.y));
        closest = std::min(closest, d);
        for (const auto& shot : b->combat().shot_events())
            if (shot.shooter == carrier_id && shot.target == enemy_id) fired = true;
        arrived = b->movement().view(carrier_id).arrived;
    }
    std::printf("  #1480 space attack hull clearance: 300-radius hulls, the carrier settles %.0f from the enemy's centre "
                "(arrived %d after %llu frames; hulls touch below 600)\n",
                static_cast<double>(d), arrived ? 1 : 0, static_cast<unsigned long long>(frames));
    CHECK(ordered && fired && arrived && closest >= 600.0f);
}

// the AI order paths give the movement layer the same block as the host record. A Lua Guard_Target of the
// carrier by the squadron (BattleAi, as the tactical AI's group order): the movement stack holds one guard object block
// (flags 0x02, the carrier) and the record matches; the carrier then moves and the squadron's formation keeps that block
// (the follow service no longer re-issues a flags-0 position move to fighters with an object block). Then an AI Attack on
// an enemy already in range replaces the stack by the object block (as the human exec_attack does).
void test_ai_fighter_blocks() {
    namespace mv = tactical::movement;
    using R = commands::RejectReason;
    FighterBattle fb;
    if (!start_fighter_battle(fb, false, true)) return;
    const uint32_t carrier_type = type_of(*fb.d, "S10_Carrier");
    ai::AiDefinitions defs;
    ai::EquationSet eqs;
    TacticalAiSetup setup;
    setup.defs = &defs;
    setup.equations = &eqs;
    setup.files = fb.d->files.get();
    setup.ai_type = [](int32_t, const galactic::GalacticSim&) { return std::string(); };  // no AI player: orders only
    objects::ObjectId carrier = objects::kNoObjectId, squad = objects::kNoObjectId, enemy = objects::kNoObjectId;
    std::vector<objects::ObjectId> members;
    std::unique_ptr<BattleAi> ai;
    bool guard_stack = false, guard_record = false, kept = true, carrier_moved = false, attack_stack = false, attack_record = false;
    uint32_t guard_frame = 0, kept_frames = 0;
    Vec3 c0{};
    for (uint64_t t = 0; t < 6000; ++t) {
        fb.host->tick_once();
        TacticalBattle* b = fb.battles->battle();
        TacticalMode* tm = fb.host->tactical();
        if (!b || !tm) {
            if (carrier != objects::kNoObjectId) break;
            continue;
        }
        const objects::ObjectStore& st = tm->primary();
        if (carrier == objects::kNoObjectId) {
            for (const objects::ObjectHandle h : st.owned_by(0))
                if (st.alive(h) && st.type(h) == carrier_type) carrier = st.id(h);
            if (carrier == objects::kNoObjectId) continue;
        }
        if (!st.alive(st.find(carrier))) break;
        if (squad == objects::kNoObjectId) {
            for (const mv::FighterSquad& s : b->movement().fighter_squads())
                if (!s.members.empty() && b->fighter_formation(s.id)) {
                    squad = s.id;
                    members = s.members;
                }
            if (squad == objects::kNoObjectId) {
                if (b->frame() > 300) break;
                continue;
            }
            ai = std::make_unique<BattleAi>(*b, *tm, *fb.host, setup);
            const Vec3 cp = st.position(st.find(carrier));
            c0 = cp;
            std::vector<uint8_t> pay;
            auto put = [&pay](uint32_t v) {
                for (int i = 0; i < 4; ++i) pay.push_back(static_cast<uint8_t>(v >> (8 * i)));
            };
            put(static_cast<uint32_t>(members.front()));
            put(static_cast<uint32_t>(carrier));
            put(std::bit_cast<uint32_t>(cp.x));
            put(std::bit_cast<uint32_t>(cp.y));
            put(std::bit_cast<uint32_t>(cp.z));
            put(0u);
            for (size_t i = 1; i < members.size(); ++i) put(static_cast<uint32_t>(members[i]));
            const auto sub = static_cast<uint16_t>(lua::kLuaOrderSubtype + static_cast<uint16_t>(lua::LuaOrder::Guard));
            CHECK(ai->execute(0, commands::ev::port_extension(sub, pay)) == R::None);
            const mv::FighterFormation* ff = b->movement().fighter_formation(squad);
            guard_stack = ff && ff->blocks.size() == 1 && ff->blocks[0].kind == mv::kFighterBlockObject && ff->blocks[0].object == carrier &&
                          ff->blocks[0].flags == mv::kMoveFlagGuardMove;
            const FighterFormationRecord* r = b->fighter_formation(squad);
            guard_record = r && r->flags == mv::kMoveFlagGuardMove && r->goal_object == carrier;
            guard_frame = b->frame();
            const objects::ObjectId cid[1] = {carrier};
            CHECK(b->order_move(*tm, 0, cid, cp.x, cp.y + (cp.y > 0.0f ? -1500.0f : 1500.0f), fb.host->random().synced()) == R::None);
            continue;
        }
        // The follow service runs in update(); the stand-in frames (every 60th, BattleAi::standin_orders: plain moves
        // of the uncontrolled players' units) are skipped so only the follow re-issues moves.
        if ((b->frame() - 1u) % 60u != 0u) ai->update();
        if (b->frame() < guard_frame + 600u) {
            const mv::FighterFormation* ff = b->movement().fighter_formation(squad);
            const bool g = ff && !ff->blocks.empty() && ff->blocks[0].kind == mv::kFighterBlockObject && ff->blocks[0].object == carrier &&
                           (ff->blocks[0].flags & mv::kMoveFlagGuardMove) != 0;
            kept = kept && g;
            ++kept_frames;
            continue;
        }
        const Vec3 cp = st.position(st.find(carrier));
        carrier_moved = std::abs(cp.y - c0.y) > 300.0f;
        for (const objects::ObjectHandle h : st.owned_by(1))
            if (st.alive(h) && b->movement().has_unit(st.id(h)) && b->combat().has_unit(st.id(h)) &&
                b->movement().view(st.id(h)).locomotor != mv::LocomotorKind::Fighter) {
                enemy = st.id(h);
                break;
            }
        CHECK(enemy != objects::kNoObjectId);
        if (enemy == objects::kNoObjectId) break;
        const Vec3 ep = st.position(st.find(enemy));
        for (size_t k = 0; k < members.size(); ++k)
            CHECK(b->teleport(*tm, members[k], Vec3{ep.x + 15.0f * static_cast<float>(k + 1), ep.y + 20.0f, ep.z}, Vec3{1, 0, 0}));
        std::vector<uint32_t> wire;
        for (const objects::ObjectId m : members) wire.push_back(static_cast<uint32_t>(m));
        CHECK(ai->execute(0, commands::ev::attack(static_cast<uint32_t>(enemy), wire)) == R::None);
        const mv::FighterFormation* af = b->movement().fighter_formation(squad);
        attack_stack = af && af->blocks.size() == 1 && af->blocks[0].kind == mv::kFighterBlockObject && af->blocks[0].object == enemy &&
                       af->blocks[0].flags == 0;
        const FighterFormationRecord* ar = b->fighter_formation(squad);
        attack_record = ar && ar->flags == 0 && ar->goal_object == enemy;
        break;
    }
    std::printf("  AI orders: squadron %d, Lua guard of the carrier: stack %d record %d, kept while the carrier moves %d "
                "(%u frames, moved %d); AI attack in range on %d: stack %d record %d\n",
                squad, guard_stack ? 1 : 0, guard_record ? 1 : 0, kept ? 1 : 0, kept_frames, carrier_moved ? 1 : 0, enemy,
                attack_stack ? 1 : 0, attack_record ? 1 : 0);
    CHECK(squad != objects::kNoObjectId && guard_stack && guard_record && kept && kept_frames > 0 && carrier_moved);
    CHECK(attack_stack && attack_record);
}

// s78f review (FIGHTER_FLYING §4.11 B 1, §4.10 E): an auto block on a station (a non-mover: no movement unit) is dropped
// when the station dies - the death reaches MovementSystem::object_removed, and the position hook reads only live objects.
// The player-0 star base is handed to player 1 so player 0's TIE squadron, ordered next to it, auto-attacks it; player 0's
// frigate and corvette are ordered to attack it too so it dies inside the test.
void test_fighter_station_dies() {
    namespace mv = tactical::movement;
    using R = commands::RejectReason;
    FighterBattle fb;
    if (!start_fighter_battle(fb, false)) return;
    const uint32_t sb_type = type_of(*fb.d, "S10_Star_Base_1");
    objects::ObjectId squad = objects::kNoObjectId, station = objects::kNoObjectId;
    std::vector<objects::ObjectId> members, attackers;
    bool pushed = false, died = false, dropped = false, record_dropped = false;
    uint32_t push_frame = 0, death_frame = 0;
    for (uint64_t t = 0; t < 9000; ++t) {
        fb.host->tick_once();
        TacticalBattle* b = fb.battles->battle();
        TacticalMode* tm = fb.host->tactical();
        if (!b || !tm) {
            if (squad != objects::kNoObjectId) break;
            continue;
        }
        const objects::ObjectStore& st = tm->primary();
        if (squad == objects::kNoObjectId) {
            if (b->frame() != 3) continue;
            for (const mv::FighterSquad& s : b->movement().fighter_squads())
                if (!s.members.empty() && st.owner(st.find(s.members.front())) == 0) {
                    squad = s.id;
                    members = s.members;
                }
            std::vector<objects::ObjectId> ships;
            for (const objects::ObjectHandle h : st.owned_by(0)) {
                if (!st.alive(h)) continue;
                if (st.type(h) == sb_type) station = st.id(h);
                else if (b->movement().has_unit(st.id(h)) && b->movement().view(st.id(h)).locomotor != mv::LocomotorKind::Fighter)
                    ships.push_back(st.id(h));
            }
            CHECK(squad != objects::kNoObjectId && station != objects::kNoObjectId);
            if (squad == objects::kNoObjectId || station == objects::kNoObjectId) break;
            CHECK(!b->movement().has_unit(station));  // a non-mover
            CHECK(b->change_owner(*tm, st.find(station), 1));
            const Vec3 sp = st.position(st.find(station));
            for (size_t k = 0; k < members.size(); ++k)
                CHECK(b->teleport(*tm, members[k], Vec3{sp.x + 500.0f + 40.0f * static_cast<float>(k), sp.y, sp.z}, Vec3{-1, 0, 0}));
            CHECK(b->order_move(*tm, 0, members, sp.x + 500.0f, sp.y, fb.host->random().synced()) == R::None);
            attackers = ships;
            continue;
        }
        const objects::ObjectHandle sh = st.find(station);
        const bool alive = st.alive(sh);
        if (alive) {
            if (!pushed)
                for (const objects::ObjectId k : b->fighter_pushed(squad))
                    if (k == station) {
                        pushed = true;
                        push_frame = b->frame();
                    }
            // A2k integration: the ships are ordered once the auto block is on the station, so the station cannot die
            // before the squadron's auto attack starts (with them ordered at frame 3 it died at frame 27, stream-dependent).
            if (pushed && !attackers.empty()) {
                CHECK(b->order_attack(*tm, 0, attackers, station, fb.host->random().synced()) == R::None);
                // #1205: a player's space attack order names the station as each ship's formation attack goal, as the AI's
                for (const objects::ObjectId a : attackers) CHECK(b->combat().attack_goal(a) == station);
                attackers.clear();
            }
            if (b->frame() > 8000) break;
            continue;
        }
        died = true;
        death_frame = b->frame();
        dropped = true;
        if (const mv::FighterFormation* ff = b->movement().fighter_formation(squad))
            for (const mv::FighterBlock& bl : ff->blocks) dropped = dropped && !(bl.kind == mv::kFighterBlockObject && bl.object == station);
        const FighterFormationRecord* r = b->fighter_formation(squad);
        record_dropped = !r || r->goal_object != station;
        break;
    }
    std::printf("  station dies: squadron %d, station %d; auto block on it %d (frame %u), died %d (frame %u), blocks dropped "
                "at once %d, record %d\n",
                squad, station, pushed ? 1 : 0, push_frame, died ? 1 : 0, death_frame, dropped ? 1 : 0, record_dropped ? 1 : 0);
    CHECK(pushed && died && dropped && record_dropped);
}

// S7 t22 (FIGHTER_FLYING §4.9 step 3): a goal hidden by fog for the squadron's player is still its formation goal, so the
// squadron toggles Idle <-> Directed_Combat every frame (Directed_Combat: fogged -> NoTarget -> enter_idle; Idle: a goal
// that is not dying -> Directed_Combat), as in retail. Here the goal is an ordered Attack on an enemy frigate that no
// player-0 REVEAL source sees (the fighters reveal nothing); enter_idle keeps the order's object block.
// s78f review: the Attack's movement formation now holds the object block (exec_attack, §4.11 B 1), so after arrival the
// hidden-goal rule C 3 re-plans it toward the object (d >= 40: state 0, the plan's move, state 1, the members done at
// once, state 3 again): every third frame is a plan frame, so the state changes twice per three frames.
void test_fighter_fog_toggle() {
    namespace mv = tactical::movement;
    using R = commands::RejectReason;
    FighterBattle fb;
    if (!start_fighter_battle(fb, true)) return;
    std::vector<objects::ObjectId> members;
    objects::ObjectId squad = objects::kNoObjectId, enemy = objects::kNoObjectId;
    bool issued = false, stayed_hidden = true, order_kept = true;
    uint32_t settle = 0, window = 0, toggles = 0;
    mv::LocoState prev = mv::LocoState::None;
    for (uint64_t t = 0; t < 6000; ++t) {
        fb.host->tick_once();
        TacticalBattle* b = fb.battles->battle();
        TacticalMode* tm = fb.host->tactical();
        if (!b || !tm) {
            if (issued) break;
            continue;
        }
        const objects::ObjectStore& st = tm->primary();
        if (!issued) {
            if (b->frame() != 3) continue;
            issued = true;
            for (const mv::FighterSquad& s : b->movement().fighter_squads())
                if (!s.members.empty() && st.owner(st.find(s.members.front())) == 0) {
                    members = s.members;
                    squad = s.id;
                }
            const Vec3 sp = members.empty() ? Vec3{} : st.position(st.find(members.front()));
            float best = 0.0f;
            for (const objects::ObjectHandle h : st.owned_by(1)) {
                if (!st.alive(h) || !b->movement().has_unit(st.id(h)) || !b->fog_object_hidden(0, st.id(h), true)) continue;
                const Vec3 p = st.position(h);
                const float d2 = (p.x - sp.x) * (p.x - sp.x) + (p.y - sp.y) * (p.y - sp.y);
                if (enemy == objects::kNoObjectId || d2 < best) {
                    enemy = st.id(h);
                    best = d2;
                }
            }
            CHECK(members.size() == 3 && enemy != objects::kNoObjectId);
            if (members.empty() || enemy == objects::kNoObjectId) break;
            CHECK(b->order_attack(*tm, 0, members, enemy, fb.host->random().synced()) == R::None);
            continue;
        }
        const objects::ObjectId lead = members.front();
        if (!st.alive(st.find(lead)) || !st.alive(st.find(enemy))) break;
        const mv::UnitView v = b->movement().view(lead);
        if (settle == 0 && !v.has_goal && v.loco_state != mv::LocoState::FighterMoving) settle = b->frame();
        if (settle != 0 && b->frame() > settle + 5) {
            ++window;
            if (v.loco_state != prev) ++toggles;
            stayed_hidden = stayed_hidden && b->fog_object_hidden(0, enemy, true);
            order_kept = order_kept && b->combat().ordered_target(lead) == enemy;
            if (window >= 60) break;
        }
        prev = v.loco_state;
    }
    const FighterFormationRecord* r = nullptr;
    if (TacticalBattle* b = fb.battles->battle()) r = b->fighter_formation(squad);
    std::printf("  fog toggle: squadron %d attacks hidden enemy %d; settled at %u, %u state changes in %u frames, hidden %d, order kept %d\n",
                squad, enemy, settle, toggles, window, stayed_hidden ? 1 : 0, order_kept ? 1 : 0);
    CHECK(window >= 60 && stayed_hidden && order_kept && toggles >= 38);
    CHECK(r && r->goal_object == enemy);
}


// cu8l t03 (CU8K_T03_T08_T09_RE §1.2 - §1.9): campaign space fleet placement and the attacker's arrival. The fighter data
// with Ship_Class on the ships (frigate 4 / corvette 3, fighter 0), Squadron_Offsets on the squadron, SIMPLE_SPACE ships,
// a TEAM_LOCOMOTOR team type and a frigate hold (Squadron_Capacity: the attacker's squadron travels with its fleet); both
// sides bring a TIE squadron. Each side's start objects (ships and the squadron
// container; not the members, not the star base) are placed around its marker; the attacker's squadron container takes
// the lock adopt, its ships and fighters arrive (no draw) and compose once their arrival ends.
void test_fleet_placement_campaign() {
    namespace mv = tactical::movement;
    auto d0 = make_data({.fighters = true});
    std::string t;
    {
        std::ifstream in(d0->root / "Data/XML/S10Types.xml", std::ios::binary);
        t.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    auto insert_after = [&t](const std::string& at, const std::string& what) {
        const size_t p = t.find(at);
        CHECK(p != std::string::npos);
        if (p != std::string::npos) t.insert(p + at.size(), what);
    };
    insert_after("<SpaceUnit Name=\"S10_Frigate\">", "<Ship_Class>frigate</Ship_Class><Squadron_Capacity>1</Squadron_Capacity>"
                                                    "<Space_FOW_Reveal_Range>1500</Space_FOW_Reveal_Range>");
    {
        // #1171: the frigate (and its corvette variant) reveal, so the arrival's REVEAL suspension shows in the fog.
        const std::string from = "<Behavior>SELECTABLE, ABILITY_COUNTDOWN</Behavior>";  // the frigate's (the first one)
        const size_t p = t.find(from);
        CHECK(p != std::string::npos);
        if (p != std::string::npos) t.replace(p, from.size(), "<Behavior>SELECTABLE, ABILITY_COUNTDOWN, REVEAL</Behavior>");
    }
    insert_after("<SpaceUnit Name=\"S10_Frigate\">", "<Layer_Z_Adjust>-170</Layer_Z_Adjust>");
    insert_after("<SpaceUnit Name=\"S10_Corvette\">", "<Ship_Class>corvette</Ship_Class><Layer_Z_Adjust>0</Layer_Z_Adjust>");
    insert_after("<SpaceUnit Name=\"S10_TIE\">", "<Ship_Class>fighter</Ship_Class>");
    insert_after("<Squadron Name=\"S10_TIE_Squadron\">", "<Squadron_Offsets>0, 0, 0, 40, -30, 0, -40, -30, 0</Squadron_Offsets>");
    insert_after("<Team Name=\"Team\">", "<SpaceBehavior>TEAM_LOCOMOTOR</SpaceBehavior>");
    {
        const std::string from = "<SpaceBehavior>STARSHIP_LOCOMOTOR</SpaceBehavior>";  // the frigate's (the first one)
        const size_t p = t.find(from);
        CHECK(p != std::string::npos);
        if (p != std::string::npos) t.replace(p, from.size(), "<SpaceBehavior>SIMPLE_SPACE_LOCOMOTOR</SpaceBehavior>");
    }
    write_file(d0->root / "Data/XML/S10Types.xml", ::alamo::test::with_galactic_dummies(t));
    auto d = std::make_unique<Data>();
    d->root = d0->root;
    d->files = std::make_unique<DirectoryProvider>(path_to_utf8(d->root));
    std::vector<std::string> diag;
    CHECK(d->db.load(*d->files, {}, &diag));
    CHECK(d->raw.load(*d->files));
    CHECK(d->types.build(d->raw, d->files.get(), &diag));
    CHECK(galactic::load_galactic_rules(*d->files, d->db, d->types, d->rules, &diag));
    CHECK(galactic::load_conflict_rules(*d->files, d->db, d->types, d->rules, d->crules, &diag));
    d->catalog = std::make_unique<BattleCatalog>(d->types, d->files.get(), &d->db.constants(), &diag);
    const objects::TypeIndex fr = d->types.resolve_name("S10_Frigate"), co = d->types.resolve_name("S10_Corvette"),
                             tie = d->types.resolve_name("S10_TIE");
    CHECK(d->types.get_int(fr, "Ship_Class") == 4 && d->types.get_int(co, "Ship_Class") == 3 && d->types.get_int(tie, "Ship_Class") == 0);
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d->types, js, cfg);
    galactic::GalacticSetup gsetup = make_setup(*d, false);
    // Within the space unit cap (6) on both sides, so nothing waits as a reserve: the defender's frigate, corvette, star
    // base and squadron; the attacker's frigate, squadron and two corvettes.
    const uint32_t sb = type_of(*d, "S10_Star_Base_1"), sq = type_of(*d, "S10_TIE_Squadron");
    gsetup.forces = {{0, 1, fr}, {0, 1, co}, {0, 1, sb}, {0, 1, sq}, {1, 2, fr}, {1, 2, sq}, {1, 2, co}, {1, 2, co}};
    galactic::GalacticSim* gs = host.start_galactic(d->rules, gsetup);
    CHECK(gs != nullptr);
    if (!gs) return;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 600;
    opt.battle.order_interval = 0;  // no stand-in orders
    const mv::V2 def_at{1500.0f, 0.0f}, att_at{-1500.0f, 0.0f};
    CampaignBattles battles(host, d->crules, *d->catalog,
                            [&](const std::string& name, terrain::MapData& m) {
                                if (name != "S10_Space_B") return false;
                                m = space_map();
                                auto place = [&m](const char* type, mv::V2 at, float yaw) {
                                    terrain::ObjectPlacement p;
                                    p.type_crc = name_crc(type);
                                    p.owner = 2;
                                    p.position[0] = at.x;
                                    p.position[1] = at.y;
                                    p.rotation_deg[2] = yaw;
                                    m.objects.push_back(p);
                                };
                                place("Defending Forces Position", def_at, 180.0f);  // facing -x
                                place("Attacker Entry Position", att_at, 0.0f);     // facing +x
                                return true;
                            },
                            opt);
    CHECK(battles.attach(nullptr));
    const std::vector<uint32_t> uf = gs->fleets_at(2, 1);
    CHECK(!uf.empty());
    for (const uint32_t f : uf) CHECK(gs->move_fleet(1, f, 1) == commands::RejectReason::None);
    bool checked = false;
    uint32_t start_frame = 0, ends_frame = 0;
    // #1171 (docs/re/HYPERSPACE_IN.md): one attacker ship's arrival, frame by frame - its distance left to its spot must
    // be D - the speeds of frames 25 .. timer, along its facing; hidden before frame 30 (7000 from its spot), shown after;
    // on its spot at the finish.
    objects::ObjectId watch = objects::kNoObjectId;
    Vec3 watch_target{};
    uint32_t motion_frames = 0, motion_bad = 0, hidden_bad = 0, first_shown = 0;
    // #1171: the REVEAL suspension (frames 1 to 119): frames 30 to 34 (shown, in flight) whose fog source is still far
    // behind the ship / frames looked at (only when the battle has fog), and the source on the ship again at frame 125.
    uint32_t suspend_bad = 0, suspend_frames = 0, flight_looked = 0, flight_left = 0;
    bool revealed_after = false;
    float start_left = 0.0f, end_off = -1.0f;
    for (uint64_t k = 0; k < 4000; ++k) {
        host.tick_once();
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm) {
            if (checked) break;
            continue;
        }
        const BattleStats& s = b->stats();
        if (!checked) {
            checked = true;
            start_frame = b->frame();
            const objects::ObjectStore& st = tm->primary();
            uint32_t near_own = 0, ships = 0, fighters = 0, faced = 0;
            bool def_grid = true;
            for (const objects::ObjectHandle h : st.all_objects()) {
                if (!st.alive(h)) continue;
                const objects::TypeIndex ty = st.type(h);
                if (ty != fr && ty != co && ty != tie) continue;
                const bool def = st.owner(h) == 0;
                const mv::V2 at = def ? def_at : att_at;
                Vec3 p = st.position(h);
                const Vec3 f = st.facing(h);
                for (const TacticalBattle::ArrivalRec& r : b->arrivals())  // #1171: an arriving ship's spot
                    if (r.container == 0xFFFFFFFFu && r.started && r.id == st.id(h)) p = r.target;
                if (ty == fr) CHECK(p.z == -170.0f);
                if (ty == co) CHECK(p.z == 0.0f);
                const float dx = p.x - at.x, dy = p.y - at.y;
                if (dx * dx + dy * dy < 1200.0f * 1200.0f) ++near_own;
                if (std::fabs(f.x - (def ? -1.0f : 1.0f)) < 1.0e-3f && std::fabs(f.y) < 1.0e-3f) ++faced;
                if (ty == tie) ++fighters;
                else ++ships;
                // The defender's core: one row of two (radius 60 / 30 boxes, Sx = 120) across the marker's facing.
                if (def && ty == fr) def_grid = def_grid && std::fabs(p.x - 1500.0f) < 0.5f && std::fabs(p.y + 60.0f) < 0.5f;
                if (def && ty == co) def_grid = def_grid && std::fabs(p.x - 1500.0f) < 0.5f && std::fabs(p.y - 60.0f) < 0.5f;
            }
            // Defender: frigate + corvette (the L1 core) + its squadron container (an L3 lead); attacker: frigate + two
            // corvettes + its squadron container. Members are not registered; the star base has no Ship_Class.
            std::printf("  fleet placement at frame %u: placed %u adopts %u lock adopts %u arrivals %u; ships %u fighters %u, %u near"
                        " their marker, %u facing it\n",
                        start_frame, s.fleet_placed, s.fleet_adopts, s.fleet_lock_adopts, s.fleet_arrivals, ships, fighters, near_own, faced);
            CHECK(s.fleet_placed == 3 + 4);
            CHECK(s.fleet_adopts >= 1 && s.fleet_adopts <= s.fleet_placed);
            CHECK(s.fleet_lock_adopts == 1);
            CHECK(s.fleet_arrivals == 3 + 3);  // the attacker's ships and its squadron's fighters
            CHECK(ships == 5 && fighters == 6 && near_own == ships + fighters && faced == ships + fighters);
            CHECK(def_grid);
            CHECK(b->arrivals_pending() > 0);
            for (const TacticalBattle::ArrivalRec& r : b->arrivals())
                if (watch == objects::kNoObjectId && r.container == 0xFFFFFFFFu && r.composes) watch = r.id;
        }
        if (watch != objects::kNoObjectId) {
            const TacticalBattle::ArrivalRec* rec = nullptr;
            for (const TacticalBattle::ArrivalRec& r : b->arrivals())
                if (r.container == 0xFFFFFFFFu && r.id == watch) rec = &r;
            const objects::ObjectStore& st = tm->primary();
            const objects::ObjectHandle h = st.find(watch);
            if (rec && rec->started && st.alive(h)) {
                watch_target = rec->target;
                float left = TacticalBattle::hyperspace_in_distance();
                for (int32_t f = 25; f <= rec->timer; ++f) left -= TacticalBattle::hyperspace_in_speed(f);
                const Vec3 p = st.position(h);
                const Vec3 want{rec->target.x - rec->dir.x * left, rec->target.y - rec->dir.y * left, rec->target.z};
                const float ex = p.x - want.x, ey = p.y - want.y;
                if (motion_frames == 0) start_left = left;
                ++motion_frames;
                if (ex * ex + ey * ey > 1.0f) ++motion_bad;
                const bool hidden = b->arrival_hidden(watch);
                if (hidden != (rec->timer < 30)) ++hidden_bad;
                if (!hidden && first_shown == 0) first_shown = static_cast<uint32_t>(rec->timer);
                const bool suspended = b->arrival_reveal_suspended(watch);
                if (suspended != (rec->timer >= 1 && rec->timer < 120)) ++suspend_bad;
                if (suspended) ++suspend_frames;
                if (const tactical::fog::FogOfWar* fog = b->fog(); fog && fog->started() && rec->timer >= 30 && rec->timer < 35) {
                    ++flight_looked;
                    // Not serviced: the source stays where it last revealed (the AI owner's grid takes no reveal, so the
                    // source is what shows it), far behind the ship.
                    float sx = 0.0f, sy = 0.0f;
                    if (fog->source_origin(watch, sx, sy) && (sx - p.x) * (sx - p.x) + (sy - p.y) * (sy - p.y) > 1000.0f * 1000.0f)
                        ++flight_left;
                }
                // From 120 the REVEAL is serviced again: the ship's source reveals its spot.
                if (const tactical::fog::FogOfWar* fog = b->fog(); fog && fog->started() && rec->timer == 125)
                    if (float sx = 0.0f, sy = 0.0f; fog->source_origin(watch, sx, sy))  // within the re-reveal move threshold
                        revealed_after = (sx - p.x) * (sx - p.x) + (sy - p.y) * (sy - p.y) <= fog->move_threshold_sq() + 1.0f;
            } else if (!rec && st.alive(h) && end_off < 0.0f) {
                const Vec3 p = st.position(h);
                end_off = std::sqrt((p.x - watch_target.x) * (p.x - watch_target.x) + (p.y - watch_target.y) * (p.y - watch_target.y));
                CHECK(!b->arrival_hidden(watch));
                CHECK(!b->arrival_reveal_suspended(watch));
            }
        }
        if (b->arrivals_pending() == 0) {
            ends_frame = b->frame();
            // Every ship outside a team composes at its end; the squadron once its fighters are done.
            std::printf("  fleet arrival: the last arrival ended at frame %u, compositions %u\n", ends_frame, s.fleet_arrival_ends);
            CHECK(s.fleet_arrival_ends == 3 + 1);
            break;
        }
    }
    CHECK(checked);
    std::printf("  hyperspace in: D %.2f, ship %u started %.2f from its spot, %u frames followed (%u off the table, %u hide"
                " mismatches), shown at timer %u, %.3f from its spot at the end\n",
                static_cast<double>(TacticalBattle::hyperspace_in_distance()), static_cast<unsigned>(watch),
                static_cast<double>(start_left), motion_frames, motion_bad, hidden_bad, first_shown, static_cast<double>(end_off));
    CHECK(std::fabs(TacticalBattle::hyperspace_in_distance() - 10803.76f) < 0.05f);
    CHECK(watch != objects::kNoObjectId && motion_frames >= 125 && motion_bad == 0 && hidden_bad == 0 && first_shown == 30);
    CHECK(std::fabs(start_left - TacticalBattle::hyperspace_in_distance()) < 0.01f && end_off >= 0.0f && end_off < 0.01f);
    std::printf("  hyperspace in: REVEAL suspended %u frames (%u mismatches); fog source left behind in flight %u of %u frames, on the ship at 125 %d\n",
                suspend_frames, suspend_bad, flight_left, flight_looked, revealed_after ? 1 : 0);
    CHECK(suspend_bad == 0 && suspend_frames >= 105);
    CHECK(flight_looked == 5 && flight_left == flight_looked && revealed_after);
    // [port] f = 0.5: the timer is int(1, 4) + 10 after the second frame and the arrival ends once it passes 149.
    CHECK(ends_frame >= start_frame + 130 && ends_frame <= start_frame + 145);
}

// SP5 t03 (docs/SIMULATION.md "Counter-based random streams"): hangar services on counter-based streams (BattleSettings::streams, bit
// StreamId::Hangar). The carrier gets two bays and two hangar entries, so every launch draws (entry and bay picks). Off:
// the synced draws (the default; every other test). On: each carrier draws from its own stream - the run differs from
// the synced one and is identical at 0 / 1 / 4 / 15 workers (rule 3 with the flag on).
namespace {
std::string two_bay_carrier(std::string t) {
    const auto rep = [&t](const std::string& a, const std::string& b) {
        const size_t p = t.find(a);
        if (p != std::string::npos) t.replace(p, a.size(), b);
    };
    rep("<HardPoints>HP_S10_Laser_A, HP_S10_Bay</HardPoints>", "<HardPoints>HP_S10_Laser_A, HP_S10_Bay, HP_S10_Bay_B</HardPoints>");
    rep("<Starting_Spawned_Units_Tech_0>S10_TIE_Squadron, 1</Starting_Spawned_Units_Tech_0>",
        "<Starting_Spawned_Units_Tech_0>S10_TIE_Squadron, 3, S10_TIE_Pair, 3</Starting_Spawned_Units_Tech_0>");
    // A second squadron type (two fighters) for the second hangar entry.
    rep(" <Team Name=\"Team\">", " <Squadron Name=\"S10_TIE_Pair\"><Squadron_Units>S10_TIE, S10_TIE</Squadron_Units>"
                                  "<Population_Value>1</Population_Value></Squadron>\n <Team Name=\"Team\">");
    return t;
}
// The second bay: another flyout distance, so a bay pick shows in the launch positions.
std::string second_bay(std::string t) {
    const size_t p = t.rfind("</HardPoints>");
    if (p != std::string::npos)
        t.insert(p, "<HardPoint Name=\"HP_S10_Bay_B\"><Type>HARD_POINT_FIGHTER_BAY</Type><Health>200</Health>"
                    "<Fighter_Bay_Flyout_Distance>400</Fighter_Bay_Flyout_Distance></HardPoint>");
    return t;
}
struct StreamRun {
    uint64_t digest = 0;
    uint32_t fighters = 0;        // live S10_TIE objects at the end
    uint32_t reinforcements = 0;  // #128: the battle's reinforcement deploys
};
StreamRun run_hangar_streams(uint32_t streams, uint32_t workers, uint32_t reserves = 0,
                             tactical::services::RunMode mode = BattleSettings{}.mode) {
    BattleSettings settings;
    settings.streams = streams;
    settings.mode = mode;
    StreamRun r;
    FighterBattle fb;
    if (start_fighter_battle(fb, false, true, workers, reserves, settings, {.types = two_bay_carrier, .bay = second_bay})) {
        StateHasher all;
        for (uint64_t t = 0; t < 1500; ++t) {
            fb.host->tick_once();
            TacticalBattle* b = fb.battles->battle();
            TacticalMode* tm = fb.host->tactical();
            if (!b || !tm) continue;
            // #128: the attacker's deployed ships die at frame 300, so its reserves deploy through the reinforce service.
            if (reserves && b->frame() == 300) {
                auto& cs = const_cast<tactical::combat::CombatSystem&>(b->combat());
                std::vector<objects::ObjectId> doomed;
                for (size_t i = 0; i < cs.unit_count(); ++i) {
                    const objects::ObjectHandle h = tm->primary().find(cs.unit_id_at(i));
                    if (tm->primary().alive(h) && tm->primary().owner(h) == 1) doomed.push_back(cs.unit_id_at(i));
                }
                for (const objects::ObjectId id : doomed) cs.kill_unit(id, objects::kNoObjectId, 0, b->frame());
            }
            const objects::ObjectStore& st = tm->primary();
            all.u64(t);
            all.u32(fb.host->random().synced().state());  // #128: a draw that moved off the synced RNG shows here too
            for (const objects::ObjectHandle h : st.all_objects()) {
                if (!st.alive(h)) continue;
                const Vec3 p = st.position(h);
                all.u32(static_cast<uint32_t>(st.id(h)));
                all.u32(static_cast<uint32_t>(st.type(h)));
                all.f32(p.x);
                all.f32(p.y);
                all.f32(p.z);
            }
        }
        r.digest = all.digest();
        if (const TacticalBattle* b = fb.battles->battle()) r.reinforcements = b->stats().reinforcements;
        if (TacticalMode* tm = fb.host->tactical()) {
            const objects::ObjectStore& st = tm->primary();
            const auto tie = static_cast<objects::TypeIndex>(type_of(*fb.d, "S10_TIE"));
            for (const objects::ObjectHandle h : st.all_objects()) r.fighters += st.alive(h) && st.type(h) == tie ? 1u : 0u;
        }
    }
    return r;
}
}  // namespace

void test_hangar_streams() {
    const char* prefix = g_temp_prefix;
    g_temp_prefix = "alamo_sim_battle_fighter_tests_sp5";
    const uint32_t hangar = 1u << static_cast<uint32_t>(tactical::services::StreamId::Hangar);
    const StreamRun off = run_hangar_streams(0, 0);
    const StreamRun on = run_hangar_streams(hangar, 0);
    std::printf("  hangar streams: off digest %016llx (%u fighters), on %016llx (%u fighters)\n",
                static_cast<unsigned long long>(off.digest), off.fighters, static_cast<unsigned long long>(on.digest), on.fighters);
    CHECK(off.fighters > 0 && on.fighters > 0);
    CHECK(off.digest != on.digest);  // the draws moved
    for (const uint32_t w : {1u, 4u, 15u}) {
        const StreamRun x = run_hangar_streams(hangar, w);
        std::printf("  hangar streams on, workers %2u: %s\n", w, x.digest == on.digest ? "identical" : "DIFFERENT");
        CHECK(x.digest == on.digest);
        const StreamRun y = run_hangar_streams(0, w);  // the flag off stays worker-independent too
        CHECK(y.digest == off.digest);
    }
    g_temp_prefix = prefix;
}

// #128 t01: the reinforce service on counter-based streams (bit StreamId::Reinforce): each participant's deploy draws from
// its own stream. Off: the synced draws; on: the run differs and is identical at 0 / 1 / 4 / 15 workers.
void test_reinforce_streams() {
    const char* prefix = g_temp_prefix;
    g_temp_prefix = "alamo_sim_battle_fighter_tests_128";
    const uint32_t bit = 1u << static_cast<uint32_t>(tactical::services::StreamId::Reinforce);
    const StreamRun off = run_hangar_streams(0, 0, 6);
    const StreamRun on = run_hangar_streams(bit, 0, 6);
    std::printf("  reinforce streams: off digest %016llx (%u deploys), on %016llx (%u deploys)\n",
                static_cast<unsigned long long>(off.digest), off.reinforcements, static_cast<unsigned long long>(on.digest),
                on.reinforcements);
    CHECK(off.reinforcements > 0 && on.reinforcements > 0);
    CHECK(off.digest != on.digest);  // the draws moved
    for (const uint32_t w : {1u, 4u, 15u}) {
        const StreamRun x = run_hangar_streams(bit, w, 6);
        std::printf("  reinforce streams on, workers %2u: %s\n", w, x.digest == on.digest ? "identical" : "DIFFERENT");
        CHECK(x.digest == on.digest);
        CHECK(run_hangar_streams(0, w, 6).digest == off.digest);  // the flag off stays worker-independent too
    }
    for (const auto m : {tactical::services::RunMode::Serial, tactical::services::RunMode::Reverse}) {  // every service run mode
        const StreamRun x = run_hangar_streams(bit, 4, 6, m);
        CHECK(x.digest == on.digest);
    }
    g_temp_prefix = prefix;
}

namespace {
// the distinct S10_TIE ids seen in the first 1500 ticks of the carrier battle at planet 1 (S10_B, owned by the
// Empire player 0), with the battle planet's corruption set to `corruption` (-1 none) before the battle.
uint32_t carrier_fighters_seen(int8_t corruption, const WorldPatches& patches = {}) {
    FighterBattle fb;
    std::vector<objects::ObjectId> seen;
    if (!start_fighter_battle(fb, false, true, 0, 0, {}, patches)) return 0;
    if (corruption >= 0) fb.gs->set_corruption(1, corruption, 1);
    const auto tie = static_cast<objects::TypeIndex>(type_of(*fb.d, "S10_TIE"));
    for (uint64_t t = 0; t < 1500; ++t) {
        fb.host->tick_once();
        TacticalMode* tm = fb.host->tactical();
        if (!fb.battles->battle() || !tm) continue;
        const objects::ObjectStore& st = tm->primary();
        for (const objects::ObjectHandle h : st.all_objects())
            if (st.alive(h) && st.type(h) == tie && std::find(seen.begin(), seen.end(), st.id(h)) == seen.end()) seen.push_back(st.id(h));
    }
    return static_cast<uint32_t>(seen.size());
}
std::string restrict_tie_squadron_on_b(std::string t) {
    const std::string a = "<Space_Tactical_Map>S10_Space_B</Space_Tactical_Map>";
    const size_t p = t.find(a);
    if (p != std::string::npos) t.insert(p, "<Planet_Restricted_Unit_Types>S10_TIE_Squadron</Planet_Restricted_Unit_Types>");
    return t;
}
}  // namespace

// #50 t06 (STATION_HANGARS_SOUND §2.5, 0x594dc0 [H]): a space hangar's single-ship launch (no Squadron_Units) is a
// HangarLaunch presentation event (the host plays Reinforcements_Enroute_SFXEvent for the local player); a squadron launch
// is none. The carrier (player 0) launches S10_TIE_Squadron as built, S10_TIE (a single ship) with the patch.
namespace {
std::string single_ship_carrier(std::string t) {
    const std::string a = "<Starting_Spawned_Units_Tech_0>S10_TIE_Squadron, 1</Starting_Spawned_Units_Tech_0>";
    const size_t p = t.find(a);
    if (p != std::string::npos) t.replace(p, a.size(), "<Starting_Spawned_Units_Tech_0>S10_TIE, 1</Starting_Spawned_Units_Tech_0>");
    return t;
}
// #327 t05 (0x594dc0 [H]): a space hangar's squadron test reads only Squadron_Units, so a type with Company_Units alone
// (S10_TIE_Company) launches as a single ship of its own type.
std::string company_ship_carrier(std::string t) {
    const std::string a = "<Starting_Spawned_Units_Tech_0>S10_TIE_Squadron, 1</Starting_Spawned_Units_Tech_0>";
    const size_t p = t.find(a);
    if (p != std::string::npos)
        t.replace(p, a.size(), "<Starting_Spawned_Units_Tech_0>S10_TIE_Company, 1</Starting_Spawned_Units_Tech_0>");
    const std::string after = " <Team Name=\"Team\">";
    const size_t q = t.find(after);
    CHECK(p != std::string::npos && q != std::string::npos);  // the patch applies
    if (q != std::string::npos)
        t.insert(q, " <SpaceUnit Name=\"S10_TIE_Company\"><Variant_Of_Existing_Type>S10_TIE</Variant_Of_Existing_Type>"
                    "<Company_Units>S10_TIE, S10_TIE</Company_Units></SpaceUnit>\n");
    return t;
}
// HangarLaunch events of player 0 over the first 400 ticks, and whether every one named a live `type`.
std::pair<uint32_t, bool> hangar_launch_events(const char* type = "S10_TIE", const WorldPatches& patches = {}) {
    FighterBattle fb;
    uint32_t n = 0;
    bool all_tie = true;
    if (!start_fighter_battle(fb, false, true, 0, 0, {}, patches)) return {0, false};
    const auto tie = static_cast<int32_t>(type_of(*fb.d, type));
    PresentationEvents pres;
    for (uint64_t t = 0; t < 400; ++t) {
        fb.host->tick_once();
        TacticalBattle* b = fb.battles->battle();
        TacticalMode* tm = fb.host->tactical();
        if (!b || !tm) continue;
        b->set_emit_presentation(true);
        pres.clear();
        b->records().drain_presentation(pres);
        for (const PresentationEvent& e : pres) {
            if (e.kind != PresentationEventKind::HangarLaunch) continue;
            n += e.player == 0 ? 1u : 0u;
            all_tie = all_tie && e.player == 0 && e.type == tie && tm->primary().alive(tm->primary().find(e.object));
        }
    }
    return {n, all_tie};
}
}  // namespace

// #1657: both a human and an AI carrier use object scripts in place of SPAWN_SQUADRON.
CrcLog run_scripted_carrier(uint32_t workers, bool ai_lane) {
    ai::AiDefinitions defs;
    defs.add_players("<AIPlayerType><Name>AI_Player_Underworld</Name></AIPlayerType>", "CarrierPlayer.xml");
    ai::EquationSet eqs;
    eqs.add("Bay_Intact", "Variable_Target.HardPointHealth {Parameter_Hard_Point_Type = HardPointType[Fighter_Bay]} > 0.0");
    eqs.link();
    auto setup = std::make_shared<TacticalAiSetup>();
    setup->defs = &defs;
    setup->equations = &eqs;
    setup->ai_lane = ai_lane;
    setup->ai_type = [](int32_t player, const galactic::GalacticSim&) {
        return player == 1 ? std::string("AI_Player_Underworld") : std::string();
    };
    WorldPatches patches;
    patches.types = [](std::string xml) {
        const std::string native = "STARSHIP_LOCOMOTOR, SPAWN_SQUADRON</SpaceBehavior>"
                                   "<Starting_Spawned_Units_Tech_0>S10_TIE_Squadron, 1</Starting_Spawned_Units_Tech_0>";
        const size_t pos = xml.find(native);
        CHECK(pos != std::string::npos);
        if (pos != std::string::npos)
            xml.replace(pos, native.size(),
                        "STARSHIP_LOCOMOTOR</SpaceBehavior><Lua_Script>Carrier</Lua_Script>"
                        "<Starting_Spawned_Units_Tech_0>S10_Bombers, 1</Starting_Spawned_Units_Tech_0>"
                        "<Starting_Spawned_Units_Tech_0>S10_TIE_Squadron, 1</Starting_Spawned_Units_Tech_0>"
                        "<Reserve_Spawned_Units_Tech_0>S10_TIE_Squadron, 1</Reserve_Spawned_Units_Tech_0>"
                        "<Reserve_Spawned_Units_Tech_0>S10_Bombers, 1</Reserve_Spawned_Units_Tech_0>");
        xml.insert(xml.find("<Team Name=\"Team\">"),
                   "<SpaceUnit Name=\"S10_Bomber\"><Variant_Of_Existing_Type>S10_TIE</Variant_Of_Existing_Type>"
                   "<CategoryMask>Bomber</CategoryMask></SpaceUnit>"
                   "<Squadron Name=\"S10_Bombers\"><Squadron_Units>S10_Bomber, S10_Bomber</Squadron_Units></Squadron>");
        return xml;
    };
    patches.data_extra = [](const fs::path& root) {
        write_file(root / "Data/Scripts/GameObject/Carrier.lua", R"(
function Base_Definitions() ServiceRate = 0 end
function main()
    if Get_Game_Mode() ~= "Space" then return end
    -- TR Multilayer runs before FighterSpawn. A missing free store on the
    -- first AI frame must not terminate the carrier's script.
    Object.Prevent_AI_Usage(false)
    -- Like a timer-driven launch, query after the first tactical update.
    for i=1,3 do coroutine.yield(true) end
    local owner = Object.Get_Owner()
    if EvaluatePerception("Bay_Intact", owner, Object) == 1 then
        -- The mod's script owns the two starting slots and one reserve per type.
        local bombers = Find_Object_Type("S10_Bombers")
        local bomber = Spawn_Unit(bombers, Object, owner)[1]
        local squad = Spawn_Unit(Find_Object_Type("S10_TIE_Squadron"), Object, owner)[1]
        if not squad then return end
        if EvaluatePerception("Bay_Intact", owner, squad) == nil then GlobalValue.Set("Pending", 1) end
        for i=1,5 do coroutine.yield(true) end
        if EvaluatePerception("Bay_Intact", owner, squad) == 0 then GlobalValue.Set("Launched", 1) end
        while bomber.Is_Valid() do coroutine.yield(true) end
        local due = GetCurrentTime() + 15
        while GetCurrentTime() < due do coroutine.yield(true) end
        Spawn_Unit(bombers, Object, owner)
    end
end
)");
    };
    FighterBattle fb;
    if (!start_fighter_battle(fb, false, true, workers, 0, {}, patches, setup)) return {};
    const uint32_t bomber = type_of(*fb.d, "S10_Bomber");
    for (int i = 0; i < 1400; ++i) {
        fb.host->tick_once();
        const auto* b = fb.battles->battle();
        if (!b) continue;
        const auto frame = b->frame();
#ifdef ALAMO_DEV_TOOLS
        // #2206: inspect the AI carrier on the two-worker run only. Its entire CRC log must still match serial.
        if (workers && frame >= 15 && frame <= 25) {
            const auto id = live_ship(fb.host->tactical()->primary(), 1, type_of(*fb.d, "S10_Carrier"));
            const auto info = fb.battles->unit_diagnostics(id);
            CHECK(info.script.find("Carrier") != std::string::npos);
            CHECK(info.script.find("main (yielded)") != std::string::npos);
            CHECK((info.ai == "waiting for AI update") == (frame == 15));
        }
#endif
        // Isolate the reserve timer from damage to the launch platforms.
        if (frame == 15) {
            auto& cs = const_cast<tactical::combat::CombatSystem&>(b->combat());
            for (const auto& u : b->units())
                if (u.alive && u.type == type_of(*fb.d, "S10_Carrier")) cs.make_invulnerable(u.id, 1000000, frame);
        }
        if (frame == 15 || frame == 430 || frame == 500 || frame == 1000) {
            const auto alive = std::count_if(b->units().begin(), b->units().end(),
                                             [bomber](const auto& u) { return u.alive && u.type == bomber; });
            CHECK(alive == ((frame == 15 || frame == 500) ? 4 : 0));
            if (frame == 1000) break;
            if (alive) {
                auto& cs = const_cast<tactical::combat::CombatSystem&>(b->combat());
                for (const auto& u : b->units())
                    if (u.alive && u.type == bomber) cs.kill_unit(u.id, objects::kNoObjectId, 0, frame);
            }
        }
    }
    const auto* battle = fb.battles->battle();
    CHECK(battle && battle->frame() == 1000 && fb.battles->tactical_ai());
    CHECK(fb.host->object_scripts()->error_total() == 0);
    if (ai_lane) CHECK(fb.host->global_values()->get("Pending").number == 1);
    CHECK(fb.host->global_values()->get("Launched").number == 1);
    if (!battle) return {};
    const uint32_t fighter = type_of(*fb.d, "S10_TIE");
    // Three deploy with the human fleet. Each scripted carrier launches three.
    for (int owner : {0, 1}) {
        const auto total = std::count_if(battle->units().begin(), battle->units().end(), [&](const auto& u) {
            return u.alive && u.type == fighter && fb.host->tactical()->primary().owner(u.h) == owner;
        });
        CHECK(total == (owner == 0 ? 6 : 3));
    }
    return fb.host->crc_log();
}

void test_scripted_carrier() {
    for (bool lane : {false, true}) {
        const CrcLog serial = run_scripted_carrier(0, lane);
        CHECK(!serial.records.empty());
        CHECK(!first_divergence(serial, run_scripted_carrier(2, lane)).diverged);
    }
}

// #1841, #2017: types that only a script brings into a running battle. The builder offers its production list, a carrier from
// it launches its own squadron, and a save made then loads and runs on the same. The tables have no spare room before the
// builder's types join, so they move while shots are in flight.
namespace {
std::string late_types(std::string t) {
    const std::string at = "<Team Name=\"Team\">";
    const size_t p = t.find(at);
    CHECK(p != std::string::npos);
    if (p == std::string::npos) return t;
    // The marker's survivors name one another further than one pass over the abilities follows them.
    std::string pods;
    for (int i = 0; i < 12; ++i)
        pods += "<SpaceUnit Name=\"S10_Pod_" + std::to_string(i) + "\"><Variant_Of_Existing_Type>S10_TIE</Variant_Of_Existing_Type>" +
                (i < 11 ? "<Destruction_Survivors>S10_Pod_" + std::to_string(i + 1) + ", 1.0</Destruction_Survivors>" : "") + "</SpaceUnit>";
    return t.insert(p, pods +
                       "<SpaceUnit Name=\"S10_Bomber\"><Variant_Of_Existing_Type>S10_TIE</Variant_Of_Existing_Type>"
                       "<CategoryMask>Bomber</CategoryMask></SpaceUnit>"
                       "<Squadron Name=\"S10_Bombers\"><Squadron_Units>S10_Bomber, S10_Bomber</Squadron_Units></Squadron>"
                       "<SpaceUnit Name=\"S10_Late_Carrier\"><Variant_Of_Existing_Type>S10_Carrier</Variant_Of_Existing_Type>"
                       "<Starting_Spawned_Units_Tech_0>S10_Bombers, 1</Starting_Spawned_Units_Tech_0>"
                       "<Tactical_Build_Cost_Campaign>40</Tactical_Build_Cost_Campaign><Tactical_Build_Time_Seconds>1</Tactical_Build_Time_Seconds>"
                       "<Tactical_Production_Queue>Tactical_Units</Tactical_Production_Queue></SpaceUnit>"
                       "<SpaceUnit Name=\"S10_Late_Marker\"><Variant_Of_Existing_Type>S10_Corvette</Variant_Of_Existing_Type>"
                       "<Destruction_Survivors>S10_Pod_0, 1.0</Destruction_Survivors>"
                       "<Tactical_Buildable_Objects_Campaign> Empire, S10_Late_Carrier </Tactical_Buildable_Objects_Campaign></SpaceUnit>\n ");
}

struct LateTypes {
    CrcLog crc;
    std::vector<uint8_t> end;  // the state 200 ticks after the save, as a save
};

LateTypes run_late_types(uint32_t workers, bool reload) {
    LateTypes out;
    FighterBattle fb;
    if (!start_fighter_battle(fb, false, false, workers, 0, {}, {.types = late_types})) return out;
    const auto options = [](FighterBattle& f, objects::ObjectId marker) {
        return f.battles->battle()->station_build_options(f.host->tactical()->primary(), 0, marker);
    };
    const auto count = [](FighterBattle& f, uint32_t type) {
        const auto& units = f.battles->battle()->units();
        return std::count_if(units.begin(), units.end(), [type](const auto& u) { return u.alive && u.type == type; });
    };
    for (int t = 0; t < 600 && !(fb.battles->battle() && fb.battles->battle()->frame() >= 3); ++t) fb.host->tick_once();
    TacticalBattle* b = fb.battles->battle();
    CHECK(b != nullptr);
    if (!b) return out;
    const auto spawn = [&](const char* type, Vec3 at) {
        objects::SpawnParams p;
        p.type = static_cast<objects::TypeIndex>(type_of(*fb.d, type));
        p.owner = 0;
        p.position = at;
        p.facing = {1.0f, 0.0f, 0.0f};
        return fb.host->tactical()->primary().id(b->script_spawn(*fb.host->tactical(), p));
    };
    const objects::ObjectStore& store = fb.host->tactical()->primary();
    const auto enemy = std::find_if(b->units().begin(), b->units().end(), [&](const auto& u) { return store.owner(u.h) == 1; });
    CHECK(enemy != b->units().end());
    if (enemy == b->units().end()) return out;
    const auto near = b->movement().view(enemy->id).pos;
    spawn("S10_Corvette", {near.x + 500.0f, near.y, 0.0f});
    for (int t = 0; t < 600 && b->combat().projectile_count() == 0; ++t) fb.host->tick_once();
    CHECK(b->combat().projectile_count() > 0);
    auto& data = const_cast<tactical::combat::CombatData&>(b->combat().data());
    data.units.shrink_to_fit();
    data.hardpoints.shrink_to_fit();
    const void* const table = data.units.data();
    const uint32_t carrier = type_of(*fb.d, "S10_Late_Carrier"), bomber = type_of(*fb.d, "S10_Bomber");
    const objects::ObjectId marker = spawn("S10_Late_Marker", {-3000.0f, 3000.0f, 0.0f});
    CHECK(data.units.data() != table);
    const auto offer = options(fb, marker);
    CHECK(offer.size() == 1 && offer.front().type == static_cast<int32_t>(carrier) && offer.front().cost == 40);
    fb.gs->add_credits(0, 1000.0f, false);
    commands::EventData buy(commands::EventType::Production);
    buy.set("type_index", carrier).set("location", static_cast<uint32_t>(marker));
    CHECK(fb.host->execute_direct(0, commands::CommandSource::Player, buy) == commands::RejectReason::None);
    const uint64_t shots = b->stats().shots;
    for (int t = 0; t < 600 && fb.battles->battle() == b && count(fb, bomber) < 2; ++t) fb.host->tick_once();
    CHECK(fb.battles->battle() == b && count(fb, carrier) == 1 && count(fb, bomber) == 2 && b->stats().shots > shots);
    if (fb.battles->battle() != b) return out;

    // the squadron out, the marker's list open
    SaveFile save;
    std::string why;
    CHECK(fb.host->save(save, &why));
    FighterBattle fresh;
    FighterBattle* run = &fb;
    if (reload) {
        if (!start_fighter_battle(fresh, false, false, workers, 0, {}, {.types = late_types})) return out;
        LoadReport rep;
        const bool loaded = fresh.host->load(save, &why, &rep);
        if (!loaded) std::printf("  late types load: %s\n", rep.text().c_str());
        CHECK(loaded && fresh.battles->battle() && options(fresh, marker).size() == 1 && count(fresh, bomber) == 2);
        if (!loaded) return out;
        run = &fresh;
    }
    for (int t = 0; t < 200; ++t) run->host->tick_once();
    SaveFile end;
    CHECK(run->host->save(end, &why));
    out.end = end.encode();
    out.crc = fb.host->crc_log();
    return out;
}

void test_late_types() {
    const LateTypes serial = run_late_types(0, false), parallel = run_late_types(2, false), loaded = run_late_types(0, true);
    CHECK(!serial.crc.records.empty() && !first_divergence(serial.crc, parallel.crc).diverged);
    CHECK(!serial.end.empty() && serial.end == loaded.end);
}
}  // namespace

void test_hangar_launch_presentation() {
    const auto squadrons = hangar_launch_events();
    const char* prefix = g_temp_prefix;
    g_temp_prefix = "alamo_sim_battle_fighter_tests_50t06";
    const auto singles = hangar_launch_events("S10_TIE", {.types = single_ship_carrier});
    g_temp_prefix = prefix;
    g_temp_prefix = "alamo_sim_battle_fighter_tests_327t05";
    const auto company = hangar_launch_events("S10_TIE_Company", {.types = company_ship_carrier});
    g_temp_prefix = prefix;
    std::printf("  hangar launch events: squadron carrier %u, single-ship carrier %u, Company_Units-only carrier %u\n",
                squadrons.first, singles.first, company.first);
    CHECK(squadrons.first == 0);
    CHECK(singles.first > 0 && singles.second);
    CHECK(company.first > 0 && company.second);  // #327 t05
}

// trl2 t06 (STATION_HANGARS_SOUND §2.4 items 2 and 7): a campaign space battle at a Corruption_Bribery planet whose owner's
// faction (Empire) lacks Benefits_From_Corruption launches nothing; another corruption type does not stop launches; a
// battle planet whose type restricts the spawn type launches nothing of it.
void test_hangar_planet_gates() {
    const uint32_t base = carrier_fighters_seen(-1);
    const uint32_t bribery = carrier_fighters_seen(5);  // Corruption_Bribery
    const uint32_t piracy = carrier_fighters_seen(1);   // Corruption_Piracy
    const char* prefix = g_temp_prefix;
    g_temp_prefix = "alamo_sim_battle_fighter_tests_trl2";
    const uint32_t restricted = carrier_fighters_seen(-1, {.types = restrict_tie_squadron_on_b});
    g_temp_prefix = prefix;
    std::printf("  hangar planet gates: S10_TIE seen - plain %u, bribery %u, piracy %u, restricted %u\n", base, bribery, piracy,
                restricted);
    CHECK(base > 3);         // the fleet's own squadron (3 fighters) plus launches
    CHECK(bribery == 3);     // the owner's faction does not benefit: no launch
    CHECK(piracy == base);   // only Corruption_Bribery gates
    CHECK(restricted == 3);  // S10_B restricts S10_TIE_Squadron
}

// #1778: TR places a layer marker at the incoming ship before teleporting the ship to it.
// In a campaign the second Spawn_Unit must search around the first, even for a single object.
CrcLog run_campaign_space_spawn(uint32_t workers) {
    FighterBattle fb;
    const auto model = [](std::string xml) {
        xml.insert(xml.find("<Custom_Soft_Footprint_Radius>60"),
                   "<Space_Model_Name>fixture.alo</Space_Model_Name><Scale_Factor>0.1</Scale_Factor>"
                   "<Custom_Hard_XExtent>40</Custom_Hard_XExtent><Custom_Hard_YExtent>40</Custom_Hard_YExtent>");
        return xml;
    };
    const auto marker = [](const std::filesystem::path& root) {
        const auto alo = skeleton_alo({{"Root", {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}}});
        std::filesystem::create_directories(root / "Data/Art/Models");
        std::ofstream file(root / "Data/Art/Models/fixture.alo", std::ios::binary);
        file.write(reinterpret_cast<const char*>(alo.data()), static_cast<std::streamsize>(alo.size()));
    };
    if (!start_fighter_battle(fb, false, false, workers, 0, {}, {.types = model, .data_extra = marker})) return {};
    for (int tick = 0; tick < 600; ++tick) {
        fb.host->tick_once();
        TacticalBattle* b = fb.battles->battle();
        TacticalMode* tm = fb.host->tactical();
        if (!b || !tm || b->frame() < 200) continue;
        objects::SpawnParams p;
        p.type = type_of(*fb.d, "S10_Frigate");
        p.owner = 0;
        p.position = {0, 800, 0};
        p.facing = {1, 0, 0};
        const auto first = b->script_spawn(*tm, p, true);
        const auto second = b->script_spawn(*tm, p, true);
        const auto exact = b->script_spawn(*tm, p);
        CHECK(first && second && exact);
        if (!first || !second || !exact) return {};
        const Vec3 a = tm->primary().position(first);
        const Vec3 c = tm->primary().position(second);
        const Vec3 d = tm->primary().position(exact);
        CHECK(a.x == p.position.x && a.y == p.position.y);
        CHECK(d.x == a.x && d.y == a.y);
        const auto box = tm->bounds_of(first);
        CHECK(c.x < box.min.x || c.x > box.max.x || c.y < box.min.y || c.y > box.max.y);
        // No collision mesh. The first ring is 1.2 times the unscaled two-unit span.
        CHECK(std::fabs(std::hypot(c.x - a.x, c.y - a.y) - 2.4f) < 0.01f);
        fb.host->tick_once();
        return fb.host->crc_log();
    }
    CHECK(false);
    return {};
}

void test_campaign_space_spawn() {
    const auto serial = run_campaign_space_spawn(0);
    const auto parallel = run_campaign_space_spawn(4);
    CHECK(!serial.records.empty() && !first_divergence(serial, parallel).diverged);
}

// #1547 (docs/re/HYPERSPACE_IN.md): space reinforcement drop-in parity:
// - no premature HyperspaceSfx::Arrive at deploy (frame 0); ship emits once at timer 35, fighter at timer 45;
// - SimpleSpace reinforcement holds kUnitInvulnerable until timer 35 (when it drops out of hyperspace and appears);
// - a reinforced fighter squadron pushes a container arrival record so it composes (hold_from_birth) on finish.
void test_space_reinforce_drop_in(float drop_x) {
    namespace mv = tactical::movement;
    namespace tc = tactical::combat;
    auto d0 = make_data({.fighters = true});
    std::string t;
    {
        std::ifstream in(d0->root / "Data/XML/S10Types.xml", std::ios::binary);
        t.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    auto insert_after = [&](const std::string& anchor, const std::string& add) {
        const size_t p = t.find(anchor);
        CHECK(p != std::string::npos);
        if (p != std::string::npos) t.insert(p + anchor.size(), add);
    };
    insert_after("<SpaceUnit Name=\"S10_Frigate\">",
                 "<Ship_Class>frigate</Ship_Class><Squadron_Capacity>1</Squadron_Capacity><Space_FOW_Reveal_Range>1500</Space_FOW_Reveal_Range>");
    {
        const std::string from = "<Behavior>SELECTABLE, ABILITY_COUNTDOWN</Behavior>";
        const size_t p = t.find(from);
        CHECK(p != std::string::npos);
        if (p != std::string::npos) t.replace(p, from.size(), "<Behavior>SELECTABLE, ABILITY_COUNTDOWN, REVEAL</Behavior>");
    }
    insert_after("<SpaceUnit Name=\"S10_Corvette\">", "<Ship_Class>corvette</Ship_Class>");
    insert_after("<SpaceUnit Name=\"S10_TIE\">", "<Ship_Class>fighter</Ship_Class>");
    insert_after("<Squadron Name=\"S10_TIE_Squadron\">", "<Population_Value>1</Population_Value>");
    insert_after("<Team Name=\"Team\">", "<SpaceBehavior>TEAM_LOCOMOTOR</SpaceBehavior>");
    {
        const std::string from = "<SpaceBehavior>STARSHIP_LOCOMOTOR</SpaceBehavior>";
        const size_t p = t.find(from);
        CHECK(p != std::string::npos);
        if (p != std::string::npos) t.replace(p, from.size(), "<SpaceBehavior>SIMPLE_SPACE_LOCOMOTOR</SpaceBehavior>");
    }
    write_file(d0->root / "Data/XML/S10Types.xml", ::alamo::test::with_galactic_dummies(t));
    auto d = std::make_unique<Data>();
    d->root = d0->root;
    d->files = std::make_unique<DirectoryProvider>(path_to_utf8(d->root));
    std::vector<std::string> diag;
    CHECK(d->db.load(*d->files, {}, &diag));
    CHECK(d->raw.load(*d->files));
    CHECK(d->types.build(d->raw, d->files.get(), &diag));
    CHECK(galactic::load_galactic_rules(*d->files, d->db, d->types, d->rules, &diag));
    CHECK(galactic::load_conflict_rules(*d->files, d->db, d->types, d->rules, d->crules, &diag));
    d->catalog = std::make_unique<BattleCatalog>(d->types, d->files.get(), &d->db.constants(), &diag);
    const uint32_t fr = type_of(*d, "S10_Frigate"), sb = type_of(*d, "S10_Star_Base_1"),
                   sq = type_of(*d, "S10_TIE_Squadron"), tie = type_of(*d, "S10_TIE");
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2027;
    cfg.players = 4;
    SimHost host(d->types, js, cfg);
    galactic::GalacticSetup gsetup = make_setup(*d, false);
    gsetup.forces = {{0, 1, sb}, {0, 1, fr}, {0, 1, sq}, {1, 2, fr}};
    galactic::GalacticSim* gs = host.start_galactic(d->rules, gsetup);
    CHECK(gs != nullptr);
    if (!gs) return;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 1000;
    opt.battle.order_interval = 0;
    CampaignBattles battles(host, d->crules, *d->catalog,
                            [&](const std::string& name, terrain::MapData& m) {
                                if (name != "S10_Space_B") return false;
                                m = space_map();
                                auto place = [&m](const char* type, mv::V2 at, float yaw) {
                                    terrain::ObjectPlacement p;
                                    p.type_crc = name_crc(type);
                                    p.owner = 2;
                                    p.position[0] = at.x;
                                    p.position[1] = at.y;
                                    p.rotation_deg[2] = yaw;
                                    m.objects.push_back(p);
                                };
                                place("Defending Forces Position", mv::V2{1500.0f, 0.0f}, 270.0f);
                                place("Attacker Entry Position", mv::V2{-1500.0f, 0.0f}, 90.0f);
                                return true;
                            },
                            opt);
    CHECK(battles.attach(nullptr));
    for (const uint32_t f : gs->fleets_at(2, 1)) CHECK(gs->move_fleet(1, f, 1) == commands::RejectReason::None);
    // Wait for the battle to start and the opening fleet's arrivals to finish.
    bool started = false;
    for (int k = 0; k < 4000; ++k) {
        host.tick_once();
        if (TacticalBattle* b = battles.battle(); b && host.tactical()) {
            started = true;
            if (b->arrivals_pending() == 0) break;
        }
    }
    TacticalBattle* b = battles.battle();
    TacticalMode* tm = host.tactical();
    CHECK(started && b && tm && b->arrivals_pending() == 0);
    if (!b || !tm) return;
    // Add a reserve frigate and reserve squadron for player 1.
    objects::ObjectId res_fr = objects::kNoObjectId, res_sq = objects::kNoObjectId;
    CHECK(b->add_built_reserve(1, fr, res_fr) && b->add_built_reserve(1, sq, res_sq));
    if (res_fr == objects::kNoObjectId || res_sq == objects::kNoObjectId) return;
    const size_t sfx_before = b->records().hyperspace_sfx().size();
    const uint32_t ends_before = b->stats().fleet_arrival_ends;
    const size_t units_before = b->units().size();
    SimRng rng(99);
    // #1604: the defender lies along +X, but the entry marker and arrival lane point along +Y.
    CHECK(std::fabs(b->space_drop_facing_deg(1) - 90.0f) < 0.001f);
    CHECK(b->order_reinforce(*tm, 1, res_fr, drop_x, 300.0f, rng) == commands::RejectReason::None);
    CHECK(b->order_reinforce(*tm, 1, res_sq, -1200.0f, -300.0f, rng) == commands::RejectReason::None);
    // Find the newly spawned frigate and fighters.
    objects::ObjectId ship_id = objects::kNoObjectId;
    std::vector<objects::ObjectId> fighter_ids;
    for (size_t k = units_before; k < b->units().size(); ++k) {
        const TacticalBattle::Unit& u = b->units()[k];
        if (u.type == fr) ship_id = u.id;
        if (u.type == tie) fighter_ids.push_back(u.id);
    }
    CHECK(ship_id != objects::kNoObjectId && !fighter_ids.empty());
    const auto check_heading = [&] {
        const auto h = tm->primary().find(ship_id);
        const bool alive = tm->primary().alive(h);
        CHECK(alive);
        if (!alive) return;
        const auto face = tm->primary().facing(h);
        CHECK(std::fabs(face.x) < 0.001f && std::fabs(face.y - 1.0f) < 0.001f);
    };
    check_heading();
    auto is_invuln = [&](objects::ObjectId id) { return (b->combat().flags(id) & tc::kUnitInvulnerable) != 0; };
    // Frame 0 (right after deploy): no premature Arrive SFX, ship hidden and invulnerable, container arrival record present.
    CHECK(b->records().hyperspace_sfx().size() == sfx_before);
    CHECK(b->arrival_hidden(ship_id));
    CHECK(is_invuln(ship_id));
    bool has_container_rec = false;
    for (const TacticalBattle::ArrivalRec& r : b->arrivals())
        if (r.container != 0xFFFFFFFFu) has_container_rec = true;
    CHECK(has_container_rec);
    // Tick through arrival: track ship SFX frame, fighter SFX frame, and invulnerability clear frame.
    uint32_t ship_sfx_count = 0, fighter_sfx_count = 0;
    int32_t ship_sfx_timer = -1, fighter_sfx_timer = -1;
    bool invuln_at_34 = false, invuln_at_35 = true, hidden_at_34 = false, hidden_at_35 = true;
    size_t sfx_cursor = sfx_before;
    for (int step = 1; step <= 160; ++step) {
        host.tick_once();
        const auto sfx = b->records().hyperspace_sfx();
        for (; sfx_cursor < sfx.size(); ++sfx_cursor) {
            if (sfx[sfx_cursor].kind != TacticalBattle::HyperspaceSfx::Kind::Arrive) continue;
            if (sfx[sfx_cursor].id == ship_id) {
                ++ship_sfx_count;
                ship_sfx_timer = step;
            } else if (std::find(fighter_ids.begin(), fighter_ids.end(), sfx[sfx_cursor].id) != fighter_ids.end()) {
                ++fighter_sfx_count;
                fighter_sfx_timer = step;
            }
        }
        if (step == 34) {
            invuln_at_34 = is_invuln(ship_id);
            hidden_at_34 = b->arrival_hidden(ship_id);
        }
        if (step == 35) {
            invuln_at_35 = is_invuln(ship_id);
            hidden_at_35 = b->arrival_hidden(ship_id);
            check_heading();
        }
        if (b->arrivals_pending() == 0) break;
    }
    CHECK(invuln_at_34 && hidden_at_34);
    CHECK(!invuln_at_35 && !hidden_at_35);
    CHECK(ship_sfx_count == 1 && ship_sfx_timer == 35);
    CHECK(fighter_sfx_count == fighter_ids.size() && fighter_sfx_timer == 45);
    CHECK(b->arrivals_pending() == 0);
    CHECK(b->stats().fleet_arrival_ends == ends_before + 2);  // the ship + the fighter squadron container
    check_heading();
}

// #1818 (0x3639d0, 0x485b50): the results screen of a campaign battle lists the galactic units it cost. `step` runs after
// every battle tick; the battle of the Underworld's force from S10_C at S10_B is fought to its end. With `gone` it is
// auto-resolved after frame 400, and `gone` gets the units that are then missing from the galaxy.
using LossStep = std::function<void(TacticalBattle&, TacticalMode&, const std::function<void(const char*, int32_t, size_t)>&)>;
using Losses = std::map<std::pair<std::string, int32_t>, int>;
Losses campaign_losses(const Data& d, bool land, const std::vector<galactic::StartingForce>& forces,
                                                               const LossStep& step, bool skirmish = false, Losses* gone = nullptr) {
    Losses out;
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    const SimConfig cfg = campaign_sim_config();
    SimHost host(d.types, js, cfg);
    galactic::GalacticSetup setup = make_setup(d, land);
    setup.forces = forces;
    galactic::GalacticSim* gs = host.start_galactic(d.rules, setup);
    CHECK(gs != nullptr);
    if (!gs) return out;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 6000;
    opt.battle.skirmish = skirmish;
    CampaignBattles battles(host, d.crules, *d.catalog,
                            [](const std::string& name, terrain::MapData& m) {
                                m = name == "S10_Space_B" ? space_map() : land_map();
                                return true;
                            },
                            opt);
    CHECK(battles.attach(nullptr));
    if (land) {
        std::vector<objects::ObjectHandle> up;
        for (const objects::ObjectHandle h : gs->planets()[2].surface)
            if (gs->store().owner(h) == 1) up.push_back(h);
        CHECK(gs->launch_units(1, 2, up) == commands::RejectReason::None);
    }
    const std::vector<uint32_t> fleets = gs->fleets_at(2, 1);
    CHECK(!fleets.empty());
    if (fleets.empty() || gs->move_fleet(1, fleets[0], 1) != commands::RejectReason::None) return out;
    const auto present = [&] {
        Losses n;
        for (const int32_t owner : {0, 1})
            for (const objects::ObjectHandle h : gs->store().owned_by(owner))
                if (const std::string name(d.types.name(gs->store().type(h))); gs->store().alive(h) && !name.empty()) ++n[{name, owner}];  // not fleets
        return n;
    };
    const Losses before = present();
    bool invaded = false, fought = false, resolved = false;
    for (uint64_t t = 0; t < 6000 && !(fought && !battles.battle()); ++t) {
        host.tick_once();
        if (TacticalBattle* b = battles.battle(); b && host.tactical() && !b->finished()) {
            fought = true;
            TacticalMode& tm = *host.tactical();
            // the first `n` living units of a type and owner, in id order (a company's members have neighbouring ids)
            step(*b, tm, [&](const char* type, int32_t owner, size_t n) {
                std::vector<objects::ObjectId> ids;
                for (const objects::ObjectHandle h : tm.primary().owned_by(owner))
                    if (tm.primary().alive(h) && !tm.primary().dying(h) && tm.primary().type(h) == type_of(d, type)) ids.push_back(tm.primary().id(h));
                std::sort(ids.begin(), ids.end());
                for (size_t i = 0; i < std::min(n, ids.size()); ++i) TacticalBattleTestAccess::kill(*b, tm, ids[i]);
            });
            if (gone && b->frame() > 400 && !std::exchange(resolved, true)) CHECK(battles.auto_resolve_battle(1));
        }
        if (land && !invaded && host.modes().depth() == 1) {
            const std::vector<uint32_t> f = gs->fleets_at(1, 1);
            if (!f.empty() && !gs->fleets()[f[0]].moving) invaded = gs->invade(1, 1, {}) == commands::RejectReason::None;
        }
    }
    CHECK(fought && !battles.battle());
    if (gone) {
        CHECK(resolved);
        Losses after = present();
        for (const auto& [unit, n] : before)
            if (n > after[unit]) (*gone)[unit] = n - after[unit];
    }
    for (const auto& r : battles.last_battle_losses())
        ++out[{std::string(d.types.name(static_cast<objects::TypeIndex>(r.object_type))), r.owner}];
    std::printf("  %s losses%s:", land ? "land" : "space", skirmish ? " (skirmish)" : "");
    for (const auto& [k, n] : out) std::printf(" %s of player %d x%d;", k.first.c_str(), k.second, n);
    std::printf("\n");
    return out;
}

void test_campaign_losses() {
    constexpr size_t kAll = 1000;
    {   // space: the defender loses a carrier with its launched squadron, a squadron of the fleet (the same type), a frigate
        // and the station; the attacker loses its corvette
        auto d = make_data({.fighters = true});
        const auto t = [&d](const char* n) { return type_of(*d, n); };
        const std::vector<galactic::StartingForce> forces = {{0, 1, t("S10_Carrier")}, {0, 1, t("S10_TIE_Squadron")}, {0, 1, t("S10_Frigate")},
                                                             {0, 1, t("S10_Star_Base_1")}, {1, 2, t("S10_Frigate")}, {1, 2, t("S10_Corvette")}};
        size_t fighters = 0;  // the most seen at once
        const LossStep step = [&](TacticalBattle& b, TacticalMode& tm, const auto& kill) {
            size_t n = 0;
            for (const objects::ObjectHandle h : tm.primary().owned_by(0)) n += tm.primary().alive(h) && tm.primary().type(h) == t("S10_TIE");
            fighters = std::max(fighters, n);
            if (b.frame() < 300) return;
            kill("S10_Corvette", 1, kAll);
            for (const char* type : {"S10_TIE", "S10_Carrier", "S10_Frigate", "S10_Star_Base_1"}) kill(type, 0, kAll);
        };
        const Losses campaign = campaign_losses(*d, false, forces, step);
        CHECK(fighters == 6);  // both squadrons were there to be lost
        CHECK((campaign == Losses{{{"S10_Carrier", 0}, 1}, {{"S10_TIE_Squadron", 0}, 1}, {{"S10_Frigate", 0}, 1}, {{"S10_Star_Base_1", 0}, 1},
                                  {{"S10_Corvette", 1}, 1}}));
        // a skirmish has no galaxy: the battle's own units, as before
        const Losses skirmish = campaign_losses(*d, false, forces, step, true);
        CHECK((skirmish == Losses{{{"S10_Carrier", 0}, 1}, {{"S10_TIE", 0}, 6}, {{"S10_Frigate", 0}, 1}, {{"S10_Star_Base_1", 0}, 1},
                                  {{"S10_Corvette", 1}, 1}}));
    }
    {   // a running battle that is auto-resolved: the units lost before and after the stop, each once
        auto d = make_data({.fighters = true});
        const auto t = [&d](const char* n) { return type_of(*d, n); };
        bool hurt = false;
        Losses gone;
        const Losses listed = campaign_losses(*d, false, {{0, 1, t("S10_Carrier")}, {0, 1, t("S10_Frigate")}, {0, 1, t("S10_Frigate")}, {0, 1, t("S10_Star_Base_1")},
                                                          {1, 2, t("S10_Frigate")}, {1, 2, t("S10_Frigate")}, {1, 2, t("S10_Corvette")}},
                                              [&](TacticalBattle& b, TacticalMode&, const auto& kill) {
                                                  if (b.frame() < 300 || std::exchange(hurt, true)) return;
                                                  kill("S10_Frigate", 0, 1);
                                                  kill("S10_Corvette", 1, kAll);
                                              }, false, &gone);
        int units = 0;
        for (const auto& [unit, n] : gone) units += n;
        CHECK((units > 2 && gone[{"S10_Frigate", 0}] >= 1 && gone[{"S10_Corvette", 1}] == 1));
        CHECK(listed == gone);
    }
    {   // land: every trooper of one side dies, one trooper of the other
        auto d = make_data({.team = true}, {.types = [](std::string xml) {
            xml.insert(xml.rfind("</S10>"), "<SpecialStructure Name=\"S10_Barracks\"><Victory_Relevant>Yes</Victory_Relevant>"
                                            "<Behavior>SELECTABLE, DUMMY_GROUND_STRUCTURE</Behavior><Tactical_Health>500</Tactical_Health>"
                                            "<CategoryMask>Structure</CategoryMask></SpecialStructure>");
            return xml;
        }});
        const uint32_t squad = type_of(*d, "S10_Squad"), frigate = type_of(*d, "S10_Frigate");
        const std::vector<galactic::StartingForce> forces = {{0, 1, squad}, {0, 1, type_of(*d, "S10_Barracks")}, {1, 2, frigate}, {1, 2, squad}, {1, 2, squad}};
        for (const int32_t loser : {0, 1}) {
            bool hurt = false;
            const Losses lost = campaign_losses(*d, true, forces, [&](TacticalBattle& b, TacticalMode&, const auto& kill) {
                if (b.frame() < 60) return;
                if (!std::exchange(hurt, true)) kill("S10_Trooper", 1 - loser, 1);
                kill("S10_Barracks", 0, kAll);
                kill("S10_Trooper", loser, kAll);
            });
            // the building that fell is a loss only when its planet holds
            CHECK(lost == (loser == 0 ? Losses{{{"S10_Squad", 0}, 1}} : Losses{{{"S10_Squad", 1}, 2}, {{"S10_Barracks", 0}, 1}}));
        }
    }
}

}  // namespace

ALAMO_TEST_MAIN_ARGS("alamo_sim_battle_fighter_tests") {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    g_temp_prefix = "alamo_sim_battle_fighter_tests";
    for (int i = 1; i < argc; ++i)
        if (std::string(argv[i]) == "--regen") g_regen = true;
    std::printf("S7 t12: a fighter squadron moved past an enemy keeps its move order (formation attack target)\n");
    test_fighter_move_past_enemy();
    std::printf("S7 t22: squadron auto targets through the formation push (chase test, Stop, idle chase, enter_idle)\n");
    test_fighter_chase_rule();
    test_fighter_auto_push();
    test_sweep_shot_damage();
    test_sweep_replaces_launched_fighters();
    std::printf("#1823: a squadron without an order holds its place and engages by itself; Stop and MoveAttackWhileStopped\n");
    test_fighter_hold(false);
    test_fighter_hold(true);
    std::printf("#1820: Hunt for Enemies moves an idle squadron; a manual order ends it\n");
    test_fighter_hunt();
    test_ability_orders();
    test_lone_fighter_hold();
    std::printf("S7 t24: a carrier's launch guards the carrier (Guard_Chase_Range, follows it)\n");
    test_hangar_escort_guard();
    std::printf("s78f review: host record vs the movement stack (shift waypoint, attack order, a dying station)\n");
    test_escort_waypoint();
    test_escort_attack_in_range();
    test_space_attack_closes_1407();
    test_space_attack_ranges();
    test_space_attack_moving();
    test_hardpoint_order();
    test_hardpoint_approach();
    test_space_attack_hull_clear_1480();
    test_ai_fighter_blocks();  // s78f t10
    test_fighter_station_dies();
    std::printf("S7 t22: a fogged formation goal toggles Idle <-> Directed_Combat\n");
    test_fighter_fog_toggle();
    std::printf("cu8l t03: campaign space fleet placement (markers, adopts) and the attacker's arrival\n");
    test_fleet_placement_campaign();
    std::printf("s78n t10 review: the space composition's squadron box is the union of its fighters' boxes\n");
    test_compose_squadron_union();
    std::printf("SP5 t03: hangar services on counter-based streams (flag off / on, worker counts)\n");
    test_hangar_streams();
    test_reinforce_streams();  // #128 t01
    std::printf("#50 t06: a single-ship hangar launch is a HangarLaunch presentation event\n");
    test_hangar_launch_presentation();
    test_scripted_carrier();
    std::printf("#1841, #2017: a builder and a carrier that a script brings into the battle\n");
    test_late_types();
    std::printf("trl2 t06: hangar gates of the battle planet (Corruption_Bribery owner faction, Planet_Restricted_Unit_Types)\n");
    test_hangar_planet_gates();
    std::printf("#1547: space reinforcement drop-in parity (invulnerability, SFX timing, squadron composition)\n");
    test_campaign_space_spawn();
    test_space_reinforce_drop_in(-1200.0f);
    test_space_reinforce_drop_in(-600.0f);
    std::printf("#1818: a campaign battle's loss list is the galactic units it cost\n");
    test_campaign_losses();
    if (g_fail) {
        std::printf("%d check(s) FAILED\n", g_fail);
        return 1;
    }
    std::printf("alamo_sim_battle_fighter_tests: all passed\n");
    return 0;
}
