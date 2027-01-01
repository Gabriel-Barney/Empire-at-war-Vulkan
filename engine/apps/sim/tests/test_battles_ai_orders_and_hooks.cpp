#include "alamo/tactical/combat/combat_system.hpp"
#include "test_battles_ai_common.hpp"
#include "tactical_battle_test_access.hpp"  // ref3 t06

#include <optional>

namespace bo3split {
namespace {
CrcLog run_campaign_defender(const Data& d, int32_t workers, bool lane) {
    jobs::JobSystem js(jobs::JobSystemConfig{workers});
    SimHost host(d.types, js, campaign_sim_config());
    auto galaxy = make_setup(d, false);
    galaxy.players[0].human = false;
    galaxy.players[0].ai = true;
    galaxy.players[1].human = true;
    galaxy.players[1].ai = false;
    auto* gs = host.start_galactic(d.rules, galaxy);
    CHECK(gs);
    if (!gs) return {};
    ai::AiDefinitions defs;
    defs.add_players("<AIPlayerType><Name>None</Name><SpaceFreeStoreScript>Defend</SpaceFreeStoreScript></AIPlayerType>", "None.xml");
    ai::EquationSet eqs;
    auto setup = std::make_shared<TacticalAiSetup>();
    setup->defs = &defs;
    setup->equations = &eqs;
    setup->files = d.files.get();
    setup->ai_lane = lane;
    setup->campaign_ai_types = {"None"};
    CampaignBattleOptions opt;
    opt.tactical_ai = setup;
    CHECK(default_tactical_ai_type(0, *gs).empty());
    CHECK(default_tactical_ai_type(1, *gs, "None").empty());
    CHECK(default_tactical_ai_type(2, *gs, "None").empty());
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.order_interval = 0;
    CampaignBattles battles(host, d.crules, *d.catalog, load_space_b, opt);
    CHECK(battles.attach(nullptr));
    const auto fleets = gs->fleets_at(2, 1);
    CHECK(!fleets.empty());
    if (fleets.empty()) return {};
    const PlanetIndex route[] = {2, 1};
    CHECK(gs->move_fleet_path(1, fleets.front(), route) == commands::RejectReason::None);
    const auto frigate = type_of(d, "S10_Frigate");
    const auto corvette = type_of(d, "S10_Corvette");
    const auto station = type_of(d, "S10_Star_Base_1");
    bool ordered = false, moved = false;
    bool engaged = false;
    std::optional<Vec3> start, gunship_start, station_start;
    for (int tick = 0; tick < 2000; ++tick) {
        host.tick_once();
        auto* b = battles.battle();
        if (!b || !host.tactical()) continue;
        const auto& st = host.tactical()->primary();
        for (const auto& u : b->units()) {
            if (!u.alive || st.owner(u.h) != 0) continue;
            const auto pos = st.position(u.h);
            if (u.type == station || u.type == corvette) {
                auto& origin = u.type == station ? station_start : gunship_start;
                if (!origin) origin = pos;
                CHECK(std::hypot(pos.x - origin->x, pos.y - origin->y) < 1.0f);
                if (u.type == corvette) engaged |= b->combat().current_target(u.id) != tc::kNoObject;
                continue;
            }
            if (u.type != frigate) continue;
            if (!start) start = pos;
            ordered |= b->movement().view(u.id).has_goal;
            moved |= std::abs(pos.x - start->x) + std::abs(pos.y - start->y) > 10.0f;
        }
        if (b->frame() >= 350) break;
    }
    CHECK(start.has_value());
    CHECK(station_start.has_value());
    CHECK(engaged);
    CHECK(battles.tactical_ai());
    CHECK(ordered);
    CHECK(moved);
    // #1841: a script's Make_Ally / Make_Enemy during the battle reaches the AI's perception and its scripts' world.
    BattleAi* ai = battles.tactical_ai();
    if (!ai) return {};
    for (const bool ally : {true, false}) {
        gs->set_relation(0, 1, ally ? galactic::Relation::Ally : galactic::Relation::Enemy);
        for (int i = 0; i < 3; ++i) host.tick_once();
        CHECK(battles.tactical_ai() == ai);
        if (battles.tactical_ai() != ai) return {};
        ai->lane_sync();
        CHECK(ai->world().world().rel(0, 1) == (ally ? 0 : 1));
        CHECK(ai->world().player_world().relation(0, 1) == (ally ? lua::PlayerRelation::Ally : lua::PlayerRelation::Enemy));
        CHECK(ai->world().world().rel(1, 0) == 1);  // the other direction is the other player's
    }
    return host.crc_log();
}
}  // namespace

void test_campaign_defender_ai() {
    WorldPatches patches;
    patches.types = [](std::string xml) {
        // The corvette can already engage across this map. Only the frigate must close.
        xml.insert(xml.find("<CategoryMask>Corvette</CategoryMask>"),
                   "<Targeting_Max_Attack_Distance>12000</Targeting_Max_Attack_Distance>");
        return xml;
    };
    patches.data_extra = [](const fs::path& root) {
        write_file(root / "Data/Scripts/FreeStore/Defend.lua", R"(
function Base_Definitions() ServiceRate = 1 UnitServiceRate = 1 end
function main() end
function On_Unit_Service(unit)
    if unit.Has_Active_Orders() then return end
    for _,enemy in pairs(Find_All_Objects_Of_Type(Find_Player("Underworld"))) do
        unit.Attack_Target(enemy)
        return
    end
end
)");
    };
    auto d = make_data({}, patches);
    auto& faction = d->rules.factions[d->rules.find_faction("Empire")];
    faction.is_playable = false;
    faction.basic_ai = "Unused";
    for (bool lane : {false, true}) {
        const CrcLog serial = run_campaign_defender(*d, 0, lane);
        CHECK(!serial.records.empty());
        CHECK(!first_divergence(serial, run_campaign_defender(*d, 2, lane)).diverged);
    }
}

// #2524: a ship guarding a friendly object. Move the object just before the 30-frame recheck.
void test_space_guard_follow() {
    using R = commands::RejectReason;
    const auto run = [](int cap, float initial, float shift, lua::LuaOrder order, bool moving, bool replan, int range = 2200) {
        WorldPatches patches;
        patches.types = [range](std::string xml) {
            xml.replace(xml.find("<Targeting_Max_Attack_Distance>1400") + std::string("<Targeting_Max_Attack_Distance>").size(),
                        4, std::to_string(range));
            return xml;
        };
        const auto setting = "<Space_Guard_Range>" + std::to_string(cap) + "</Space_Guard_Range>";
        patches.constants_extra = setting.c_str();
        auto d = make_data({}, patches);
        jobs::JobSystem js(jobs::JobSystemConfig{0});
        SimConfig cfg;
        cfg.seed = 2524;
        cfg.players = 4;
        SimHost host(d->types, js, cfg);
        auto* gs = host.start_galactic(d->rules, make_setup(*d, false));
        CHECK(gs);
        if (!gs) return;
        CampaignBattleOptions opt;
        opt.conflict.human_choice = galactic::BattleChoice::Fight;
        opt.battle.order_interval = 0;
        CampaignBattles battles(host, d->crules, *d->catalog, load_space_b, opt);
        CHECK(battles.attach(nullptr));
        const auto fleets = gs->fleets_at(2, 1);
        CHECK(!fleets.empty());
        if (fleets.empty()) return;
        CHECK(gs->move_fleet(1, fleets[0], 1) == R::None);
        for (int i = 0; i < 2000 && (!battles.battle() || battles.battle()->frame() < 3); ++i) host.tick_once();
        auto* b = battles.battle();
        auto* tm = host.tactical();
        CHECK(b && tm);
        if (!b || !tm) return;
        auto& st = tm->primary();
        auto id = objects::kNoObjectId;
        auto target = objects::kNoObjectId;
        for (const auto h : st.owned_by(0)) {
            if (!st.alive(h) || !b->movement().has_unit(st.id(h))) continue;
            if (st.type(h) == type_of(*d, "S10_Frigate")) id = st.id(h);
            if (st.type(h) == type_of(*d, "S10_Corvette")) target = st.id(h);
        }
        CHECK(id != objects::kNoObjectId && target != objects::kNoObjectId);
        if (id == objects::kNoObjectId || target == objects::kNoObjectId) return;
        const auto goal = st.find(target);
        ai::AiDefinitions defs;
        ai::EquationSet eqs;
        TacticalAiSetup setup;
        setup.defs = &defs;
        setup.equations = &eqs;
        setup.files = d->files.get();
        setup.ai_type = [](int32_t, const galactic::GalacticSim&) { return std::string(); };
        BattleAi ai(*b, *tm, host, setup);
        const Vec3 p = st.position(st.find(id));
        const Vec3 at{p.x + (p.x > 0 ? -initial : initial), p.y, p.z};
        st.set_position(goal, at);
        std::vector<uint8_t> payload;
        for (uint32_t word : {static_cast<uint32_t>(id), static_cast<uint32_t>(target), std::bit_cast<uint32_t>(at.x),
                              std::bit_cast<uint32_t>(at.y), std::bit_cast<uint32_t>(at.z), 0u})
            for (int i = 0; i < 4; ++i) payload.push_back(static_cast<uint8_t>(word >> (8 * i)));
        const auto sub = static_cast<uint16_t>(lua::kLuaOrderSubtype + static_cast<uint16_t>(order));
        CHECK(ai.execute(0, commands::ev::port_extension(sub, payload)) == R::None);
        CHECK(b->movement().view(id).has_goal == moving);
        for (int frame = 1; frame <= 30; ++frame) host.tick_once();
        const auto before = b->movement().view(id);
        CHECK(before.has_goal == moving);
        st.set_position(goal, {at.x, at.y + (at.y > 0 ? -shift : shift), at.z});
        ai.follow_service();
        const auto after = b->movement().view(id);
        const bool issued = after.has_goal && (!before.has_goal || std::abs(before.goal.y - after.goal.y) > 1.0f);
        CHECK(issued == replan);
    };
    constexpr auto guard = lua::LuaOrder::Guard;
    run(750, 1400, 750, guard, true, false);
    run(750, 1400, 800, guard, true, true);
    run(750, 1600, 800, guard, true, true, 2600);
    run(900, 1400, 800, guard, true, false);
    run(1500, 1900, 1150, guard, true, true);  // half the weapon range, even with a larger cap
    run(750, 750, 0, guard, false, false);
    run(750, 700, 800, guard, false, true);
    run(750, 1400, 800, lua::LuaOrder::AttackMove, true, false);  // ordinary follow of a friendly object
}

void test_space_defender_attack_follow(const Data& d) {
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 1529;
    cfg.players = 4;
    SimHost host(d.types, js, cfg);
    galactic::GalacticSim* gs = host.start_galactic(d.rules, make_setup(d, false));
    CHECK(gs != nullptr);
    if (!gs) return;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 6000;
    opt.battle.order_interval = 0;
    CampaignBattles battles(host, d.crules, *d.catalog,
                            [](const std::string& name, terrain::MapData& m) {
                                if (name != "S10_Space_B") return false;
                                m = space_map();
                                return true;
                            },
                            opt);
    CHECK(battles.attach(nullptr));
    const std::vector<uint32_t> uf = gs->fleets_at(2, 1);
    if (!uf.empty()) CHECK(gs->move_fleet(1, uf[0], 1) == commands::RejectReason::None);
    ai::AiDefinitions defs;
    ai::EquationSet eqs;
    TacticalAiSetup setup;
    setup.defs = &defs;
    setup.equations = &eqs;
    setup.files = d.files.get();
    setup.ai_type = [](int32_t, const galactic::GalacticSim&) { return std::string(); };
    using R = commands::RejectReason;
    std::unique_ptr<BattleAi> ai;
    objects::ObjectId defender = objects::kNoObjectId, enemy = objects::kNoObjectId, immobile = objects::kNoObjectId;
    Vec3 def_start{}, init_goal{}, immobile_start{};
    bool ordered = false, moved_away = false, repathed = false, held = false, immobile_stayed = true;
    uint32_t stop_frame = 0;
    Vec3 stop_pos{};
    for (uint64_t t = 0; t < 3000; ++t) {
        host.tick_once();
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm) continue;
        objects::ObjectStore& st = tm->primary();
        if (b->frame() == 3 && !ordered) {
            ordered = true;
            for (const objects::ObjectHandle h : st.all_objects()) {
                if (!st.alive(h)) continue;
                const auto id = st.id(h);
                const auto ty = static_cast<uint32_t>(st.type(h));
                if (b->movement().has_unit(id)) {
                    // Only the AI follow can replan for player 1.
                    if (ty == type_of(d, "S10_Frigate") && st.owner(h) == 1 && defender == objects::kNoObjectId) defender = id;
                    if (ty == type_of(d, "S10_Frigate") && st.owner(h) == 0 && enemy == objects::kNoObjectId) enemy = id;
                } else if (st.owner(h) == 0 && b->combat().has_unit(id) && immobile == objects::kNoObjectId) {
                    immobile = id;
                }
            }
            CHECK(defender != objects::kNoObjectId && enemy != objects::kNoObjectId);
            if (defender == objects::kNoObjectId || enemy == objects::kNoObjectId) break;
            def_start = st.position(st.find(defender));
            ai = std::make_unique<BattleAi>(*b, *tm, host, setup);
            CHECK(ai->execute(1, commands::ev::attack(static_cast<uint32_t>(enemy), {static_cast<uint32_t>(defender)})) == R::None);
            const auto v0 = b->movement().view(defender);
            init_goal = v0.has_goal ? Vec3{v0.goal.x, v0.goal.y, 0.0f} : def_start;
            // #1776: the initial approach and any follow should leave room to fire.
            const Vec3 target = st.position(st.find(enemy));
            CHECK(v0.has_goal && std::hypot(init_goal.x - target.x, init_goal.y - target.y) > 1000.0f);
            // Immobile defense control: if an immobile player-0 combat unit is present, Attack_Target must not move it.
            if (immobile != objects::kNoObjectId) {
                immobile_start = st.position(st.find(immobile));
                (void)ai->execute(0, commands::ev::attack(static_cast<uint32_t>(defender), {static_cast<uint32_t>(immobile)}));
                b->plan_space_attack(*tm, std::span{&immobile, 1}, defender, host.random().synced(), TacticalBattle::SpaceAttackPlan::Follow);
                CHECK(!b->movement().has_unit(immobile));
            }
            // Enemy retreats far from its initial position so follow_service() must re-path the defender's goal.
            const Vec3 ep = st.position(st.find(enemy));
            const float rx = ep.x < 0.0f ? -1800.0f : 1800.0f;
            const float ry = ep.y < 0.0f ? -1800.0f : 1800.0f;
            const objects::ObjectId one_e[] = {enemy};
            CHECK(b->order_move(*tm, 0, one_e, rx, ry, host.random().synced()) == R::None);
            moved_away = true;
        }
        if (ai && defender != objects::kNoObjectId && enemy != objects::kNoObjectId) {
            ai->follow_service();
            const objects::ObjectHandle dh = st.find(defender);
            const objects::ObjectHandle eh = st.find(enemy);
            if (!st.alive(dh) || !st.alive(eh)) break;
            if (immobile != objects::kNoObjectId && st.alive(st.find(immobile))) {
                const Vec3 ip = st.position(st.find(immobile));
                const float idisp = std::hypot(ip.x - immobile_start.x, ip.y - immobile_start.y);
                immobile_stayed = immobile_stayed && idisp < 1.0f;
            }
            const Vec3 dp = st.position(dh);
            const Vec3 ep = st.position(eh);
            const auto v = b->movement().view(defender);
            const float disp = std::hypot(dp.x - def_start.x, dp.y - def_start.y);
            const float goal_shift = v.has_goal ? std::hypot(v.goal.x - init_goal.x, v.goal.y - init_goal.y) : 0.0f;
            const float old_goal_err = std::hypot(ep.x - init_goal.x, ep.y - init_goal.y);
            const float new_goal_err = v.has_goal ? std::hypot(ep.x - v.goal.x, ep.y - v.goal.y) : old_goal_err;
            if (moved_away && !repathed && b->frame() >= 120 && disp > 40.0f && goal_shift > 100.0f && new_goal_err < old_goal_err) {
                // #2268: room to fire at the place the enemy flies to, not at the one it is passing now
                const auto to = b->movement().view(enemy).goal;
                CHECK(std::hypot(to.x - v.goal.x, to.y - v.goal.y) > 1000.0f);
                repathed = true;
                // Intentional hold: AI Stop drops the attack follow and halts the defender.
                std::vector<uint8_t> stop_payload(lua::kLuaOrderPayloadBytes, 0);
                const auto du = static_cast<uint32_t>(defender);
                stop_payload[0] = static_cast<uint8_t>(du & 0xFFu);
                stop_payload[1] = static_cast<uint8_t>((du >> 8) & 0xFFu);
                stop_payload[2] = static_cast<uint8_t>((du >> 16) & 0xFFu);
                stop_payload[3] = static_cast<uint8_t>((du >> 24) & 0xFFu);
                const uint32_t stop_sub = lua::kLuaOrderSubtype + static_cast<uint32_t>(lua::LuaOrder::Stop);
                CHECK(ai->execute(1, commands::ev::port_extension(stop_sub, stop_payload)) == R::None);
                stop_frame = b->frame();
                stop_pos = dp;
            }
            if (repathed && b->frame() >= stop_frame + 90) {
                const float drift = std::hypot(dp.x - stop_pos.x, dp.y - stop_pos.y);
                held = !v.has_goal && drift < 80.0f;
                break;
            }
        }
    }
    CHECK(ordered && moved_away && repathed && held && immobile_stayed);
}

void test_battle_ai_orders(const Data& d) {
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d.types, js, cfg);
    galactic::GalacticSim* gs = host.start_galactic(d.rules, make_setup(d, false));
    CHECK(gs != nullptr);
    if (!gs) return;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 6000;
    opt.battle.order_interval = 0;  // no stand-in orders: only the test moves units
    CampaignBattles battles(host, d.crules, *d.catalog,
                            [](const std::string& name, terrain::MapData& m) {
                                if (name != "S10_Space_B") return false;
                                m = space_map();
                                return true;
                            },
                            opt);
    CHECK(battles.attach(nullptr));
    const std::vector<uint32_t> uf = gs->fleets_at(2, 1);
    if (!uf.empty()) CHECK(gs->move_fleet(1, uf[0], 1) == commands::RejectReason::None);
    ai::AiDefinitions defs;
    ai::EquationSet eqs;
    TacticalAiSetup setup;
    setup.defs = &defs;
    setup.equations = &eqs;
    setup.files = d.files.get();
    setup.ai_type = [](int32_t, const galactic::GalacticSim&) { return std::string(); };  // no AI player: orders only
    using R = commands::RejectReason;
    objects::ObjectId mover = objects::kNoObjectId, target = objects::kNoObjectId;
    float d0 = 0.0f;
    bool issued = false, closer = false;
    const auto violations = TacticalBattle::service_violations_total();
    for (uint64_t t = 0; t < 2500; ++t) {
        host.tick_once();
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm) continue;
        objects::ObjectStore& st = tm->primary();
        auto dist = [&st](objects::ObjectId a, objects::ObjectId c) {
            const Vec3 p = st.position(st.find(a)), q = st.position(st.find(c));
            return std::sqrt((p.x - q.x) * (p.x - q.x) + (p.y - q.y) * (p.y - q.y));
        };
        if (b->frame() == 3 && !issued) {
            issued = true;
            objects::ObjectId own = objects::kNoObjectId, corvette = objects::kNoObjectId;
            for (const objects::ObjectHandle h : st.all_objects()) {
                if (!st.alive(h) || !b->movement().has_unit(st.id(h))) continue;
                const auto ty = static_cast<uint32_t>(st.type(h));
                if (ty == type_of(d, "S10_Frigate") && st.owner(h) == 1 && mover == objects::kNoObjectId) mover = st.id(h);
                if (ty == type_of(d, "S10_Corvette") && st.owner(h) == 1 && corvette == objects::kNoObjectId) corvette = st.id(h);
                if (ty == type_of(d, "S10_Frigate") && st.owner(h) == 0 && target == objects::kNoObjectId) target = st.id(h);
                if (st.owner(h) == 0 && own == objects::kNoObjectId) own = st.id(h);
            }
            CHECK(mover != objects::kNoObjectId && target != objects::kNoObjectId && corvette != objects::kNoObjectId);
            if (mover == objects::kNoObjectId || target == objects::kNoObjectId || corvette == objects::kNoObjectId) break;
            BattleAi ai(*b, *tm, host, setup);
            CHECK(!ai.controls(0) && !ai.controls(1));
            CHECK(ai.execute(1, commands::ev::attack(static_cast<uint32_t>(target), {static_cast<uint32_t>(mover)})) == R::None);
            CHECK(b->combat().ordered_target(mover) == target);
            d0 = dist(mover, target);
            CHECK(ai.execute(1, commands::ev::move_to_object(static_cast<uint32_t>(target), {static_cast<uint32_t>(mover)})) == R::None);
            CHECK(b->combat().ordered_target(mover) == objects::kNoObjectId);  // combat order cleared
            const auto v = b->movement().view(mover);
            const Vec3 tp = st.position(st.find(target));
            // The goal is the target's position up to the movement system's arrival offset.
            const float gd = std::sqrt((v.goal.x - tp.x) * (v.goal.x - tp.x) + (v.goal.y - tp.y) * (v.goal.y - tp.y));
            CHECK(v.has_goal && gd < 0.2f * d0);
            CHECK(ai.execute(1, commands::ev::move_to_object(0x200000u, {static_cast<uint32_t>(mover)})) == R::None);  // no such target: no-op
            CHECK(b->movement().view(mover).has_goal);
            CHECK(ai.execute(1, commands::ev::move_to_object(static_cast<uint32_t>(target), {static_cast<uint32_t>(own)})) == R::InvalidUnit);  // not player 1's unit
            // HIJACK_UNIT: a galactic frigate at the battle planet joins player 1's pool; a land squad is refused.
            const size_t pool0 = b->reserves(1).size();
            const ai::tactical::TacticalReinforcement r = ai.hijack_unit(1, static_cast<int32_t>(type_of(d, "S10_Frigate")), false);
            CHECK(r.key >= 0);
            CHECK(b->reserves(1).size() == pool0 + 1);
            CHECK(ai.hijack_unit(1, static_cast<int32_t>(type_of(d, "S10_Squad")), false).key < 0);
            CHECK(b->reserves(1).size() == pool0 + 1);
            // Change_Owner from an AI VM: the corvette joins the Empire (store owner, no longer an enemy of player 0).
            lua::ObjectBridge& br = ai.world().object_bridge();
            CHECK(static_cast<bool>(br.change_owner));
            if (br.change_owner) {
                CHECK(br.change_owner(st.find(corvette), 0) && st.owner(st.find(corvette)) == 0);
                CHECK(!br.change_owner(objects::ObjectHandle{}, 0));
            }
            CHECK(!b->combat().is_enemy(0, st.owner(st.find(corvette))));
            b->set_service_check(true);  // the owner change invalidates the combat modifier cache
            std::printf("  battle AI: MoveToObject goal (%.0f, %.0f) %.0f from the target, distance %.0f; hijack key %d, pool %zu -> %zu\n",
                        static_cast<double>(v.goal.x), static_cast<double>(v.goal.y), static_cast<double>(gd), static_cast<double>(d0), r.key, pool0,
                        b->reserves(1).size());
        }
        if (issued && b->frame() == 4) {
            CHECK(TacticalBattle::service_violations_total() == violations);
            b->set_service_check(BattleSettings{}.check);
        }
        if (issued && b->frame() == 63) {
            CHECK(st.alive(st.find(mover)) && st.alive(st.find(target)));
            if (st.alive(st.find(mover)) && st.alive(st.find(target))) {
                const float d1 = dist(mover, target);
                std::printf("  battle AI: mover %.0f -> %.0f from the target after 60 frames\n", static_cast<double>(d0),
                            static_cast<double>(d1));
                closer = d1 < d0 - 10.0f;
            }
            break;
        }
    }
    CHECK(issued && closer);
}

// no two space units on one exact point (foc-station seeds 1 / 4 stacked the rebel fleet on the station's centre):
//   * a SPACE_OBSTACLE star base is a static entry of the space occupancy from the battle start (MOVEMENT §2.2) and leaves it
//     when it dies;
//   * the tactical AI's task-force Attack_Move on the station (one PortExtension group order, the further units
//     after the 24-byte block) is one group move (MOVEMENT §6.3): every goal outside the station's footprint and no two goals
//     on one point;
//   * no two live movable units share a position at the start, after the orders or while they fly in and fight.
void test_space_obstacle_orders() {
    auto d = make_data({.obstacle = true});
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d->types, js, cfg);
    galactic::GalacticSetup gsetup = make_setup(*d, false);
    for (int i = 0; i < 3; ++i) gsetup.forces.push_back({0, 1, type_of(*d, "S10_Frigate")});  // the battle outlives the station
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
    ai::AiDefinitions defs;
    ai::EquationSet eqs;
    TacticalAiSetup setup;
    setup.defs = &defs;
    setup.equations = &eqs;
    setup.files = d->files.get();
    setup.ai_type = [](int32_t, const galactic::GalacticSim&) { return std::string(); };
    namespace mv = tactical::movement;
    // Pairs of live movable battle units on one exact XY point.
    auto stacked = [](const TacticalBattle& b, const objects::ObjectStore& st) {
        std::vector<objects::ObjectId> ids;
        for (const objects::ObjectHandle h : st.all_objects())
            if (st.alive(h) && b.movement().has_unit(st.id(h))) ids.push_back(st.id(h));
        int pairs = 0;
        for (size_t i = 0; i < ids.size(); ++i)
            for (size_t j = i + 1; j < ids.size(); ++j) {
                const Vec3 p = st.position(st.find(ids[i])), q = st.position(st.find(ids[j]));
                if (p.x == q.x && p.y == q.y) ++pairs;
            }
        return pairs;
    };
    objects::ObjectId station = objects::kNoObjectId;
    Vec3 sp{};
    std::vector<objects::ObjectId> attackers;
    bool issued = false, station_died = false, hp_hit = false;
    float hp_max = 0.0f;
    int stacks = 0;
    uint32_t last = 0;
    float closest = 1.0e9f;
    for (uint64_t t = 0; t < 6000; ++t) {
        host.tick_once();
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm) {
            if (issued) break;
            continue;
        }
        objects::ObjectStore& st = tm->primary();
        if (b->frame() == 3 && !issued) {
            issued = true;
            for (const objects::ObjectHandle h : st.all_objects()) {
                if (!st.alive(h)) continue;
                if (st.owner(h) == 0 && static_cast<uint32_t>(st.type(h)) == type_of(*d, "S10_Star_Base_1")) station = st.id(h);
                if (st.owner(h) == 1 && b->movement().has_unit(st.id(h))) attackers.push_back(st.id(h));
            }
            CHECK(station != objects::kNoObjectId && attackers.size() >= 4);
            if (station == objects::kNoObjectId || attackers.size() < 2) break;
            sp = st.position(st.find(station));
            const mv::SpaceOccupancy& occ = b->movement().space();
            CHECK(occ.has_static(station));
            CHECK((occ.query_static({sp.x, sp.y}, {sp.x, sp.y}, 1.0f) & mv::kSpaceStatic) != 0);
            CHECK((occ.query_static({sp.x + 300.0f, sp.y}, {sp.x + 300.0f, sp.y}, 1.0f) & mv::kSpaceStatic) == 0);
            CHECK(stacked(*b, st) == 0);  // the start placement
            BattleAi ai(*b, *tm, host, setup);
            {  // as the tactical AI's issue_move: ONE group order for the task force, further units after the block
                std::vector<uint8_t> pay;
                auto put = [&pay](uint32_t v) {
                    for (int i = 0; i < 4; ++i) pay.push_back(static_cast<uint8_t>(v >> (8 * i)));
                };
                put(static_cast<uint32_t>(attackers.front()));
                put(static_cast<uint32_t>(station));
                put(std::bit_cast<uint32_t>(sp.x));
                put(std::bit_cast<uint32_t>(sp.y));
                put(std::bit_cast<uint32_t>(sp.z));
                put(0u);
                for (size_t i = 1; i < attackers.size(); ++i) put(static_cast<uint32_t>(attackers[i]));
                const auto sub = static_cast<uint16_t>(lua::kLuaOrderSubtype + static_cast<uint16_t>(lua::LuaOrder::AttackMove));
                CHECK(ai.execute(1, commands::ev::port_extension(sub, pay)) == commands::RejectReason::None);
            }
            std::vector<mv::V2> goals;
            for (const objects::ObjectId a : attackers) {
                const auto v = b->movement().view(a);
                CHECK(v.has_goal);
                const float gd = std::sqrt((v.goal.x - sp.x) * (v.goal.x - sp.x) + (v.goal.y - sp.y) * (v.goal.y - sp.y));
                CHECK(gd >= 250.0f);  // outside the station's footprint
                closest = std::min(closest, gd);
                for (const mv::V2& g : goals) CHECK(!(g.x == v.goal.x && g.y == v.goal.y));
                goals.push_back(v.goal);
            }
            std::printf("  station %d at (%.0f, %.0f): %zu attack-move orders, nearest goal %.0f from its centre\n", station,
                        static_cast<double>(sp.x), static_cast<double>(sp.y), attackers.size(), static_cast<double>(closest));
            // then an explicit attack on it (the weak station dies, the defender's frigates keep the battle going); refixf t06:
            // as the tactical AI's Attack_Target(station, "WEAPON_LASER"): ref2 = 1 + HardPointType, the laser is hardpoint 0
            std::vector<uint32_t> wire;
            for (const objects::ObjectId a : attackers) wire.push_back(static_cast<uint32_t>(a));
            commands::EventData atk = commands::ev::attack(static_cast<uint32_t>(station), wire);
            atk.set("ref2", 1u + static_cast<uint32_t>(tactical::combat::HardpointKind::WeaponLaser));
            CHECK(ai.execute(1, atk) == commands::RejectReason::None);
            for (const objects::ObjectId a : attackers)
                CHECK(b->combat().ordered_target(a) == station && b->combat().ordered_hardpoint(a) == 0);
            hp_max = b->combat().hardpoint_max(station, 0);
        }
        if (!issued || station == objects::kNoObjectId) continue;
        last = b->frame();
        stacks += stacked(*b, st);
        if (!station_died && !st.alive(st.find(station))) {
            station_died = true;
            std::printf("  station died at frame %u\n", b->frame());
        }
        // the ordered attack damages the ordered hardpoint; the station dies with it, its only one
        if (!station_died) hp_hit = hp_hit || b->combat().hardpoint_health(station, 0) < hp_max;
        if (station_died) CHECK(!b->movement().space().has_static(station));  // removed with its object (same tick)
        if (station_died || b->frame() >= 4000) break;
    }
    std::printf("  stacked pairs over frames 3-%u: %d, station died %d, hardpoint hit %d\n", last, stacks,
                station_died ? 1 : 0, hp_hit ? 1 : 0);
    CHECK(issued && stacks == 0);
    CHECK(station_died && hp_hit);
}

// S7 t29 / t30 (TACTICAL_COMBAT §2.10): the relation table makes the Is_Neutral player relation 2 (not enemy) both ways.
// The station goes to the Neutral player: a task-force Attack_Move on it is NOT refused - space keeps the object as the
// goal, so every member moves there, but nobody gets it as attack goal (path B needs relation 1); the explicit AI Attack
// and the human attack order are refused; a single unit's own Attack_Move (arg 0) is a plain move. Back with the Empire,
// the same task-force Attack_Move is accepted with the station as every member's attack goal.
void test_neutral_attack_move() {
    auto d = make_data({.obstacle = true});
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d->types, js, cfg);
    galactic::GalacticSetup gsetup = make_setup(*d, false);
    galactic::GalacticSim* gs = host.start_galactic(d->rules, gsetup);
    CHECK(gs != nullptr);
    if (!gs) return;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 6000;
    opt.battle.order_interval = 0;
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
    ai::AiDefinitions defs;
    ai::EquationSet eqs;
    TacticalAiSetup setup;
    setup.defs = &defs;
    setup.equations = &eqs;
    setup.files = d->files.get();
    setup.ai_type = [](int32_t, const galactic::GalacticSim&) { return std::string(); };
    using R = commands::RejectReason;
    bool done = false;
    for (uint64_t t = 0; t < 6000 && !done; ++t) {
        host.tick_once();
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm || b->frame() != 3) continue;
        done = true;
        objects::ObjectStore& st = tm->primary();
        objects::ObjectId station = objects::kNoObjectId;
        std::vector<objects::ObjectId> attackers;
        for (const objects::ObjectHandle h : st.all_objects()) {
            if (!st.alive(h)) continue;
            if (st.owner(h) == 0 && static_cast<uint32_t>(st.type(h)) == type_of(*d, "S10_Star_Base_1")) station = st.id(h);
            if (st.owner(h) == 1 && b->movement().has_unit(st.id(h)) && b->combat().can_attack(st.id(h))) attackers.push_back(st.id(h));
        }
        CHECK(station != objects::kNoObjectId && attackers.size() >= 2);
        if (station == objects::kNoObjectId || attackers.size() < 2) break;
        const Vec3 sp = st.position(st.find(station));
        BattleAi ai(*b, *tm, host, setup);
        auto attack_move = [&](const std::vector<objects::ObjectId>& units, uint32_t arg) {
            std::vector<uint8_t> pay;
            auto put = [&pay](uint32_t v) {
                for (int i = 0; i < 4; ++i) pay.push_back(static_cast<uint8_t>(v >> (8 * i)));
            };
            put(static_cast<uint32_t>(units.front()));
            put(static_cast<uint32_t>(station));
            put(std::bit_cast<uint32_t>(sp.x));
            put(std::bit_cast<uint32_t>(sp.y));
            put(std::bit_cast<uint32_t>(sp.z));
            put(arg);
            for (size_t i = 1; i < units.size(); ++i) put(static_cast<uint32_t>(units[i]));
            const auto sub = static_cast<uint16_t>(lua::kLuaOrderSubtype + static_cast<uint16_t>(lua::LuaOrder::AttackMove));
            return ai.execute(1, commands::ev::port_extension(sub, pay));
        };
        auto no_goal = [&] {
            bool none = true;
            for (const objects::ObjectId a : attackers) none = none && b->combat().attack_goal(a) != station;
            return none;
        };
        std::vector<uint32_t> wire;
        for (const objects::ObjectId a : attackers) wire.push_back(static_cast<uint32_t>(a));
        CHECK(b->change_owner(*tm, st.find(station), 2) && st.owner(st.find(station)) == 2);
        const bool rel = !b->combat().is_enemy(1, 2) && !b->combat().is_enemy(2, 1) && b->combat().is_enemy(1, 0);
        const R tf_neutral = attack_move(attackers, ai::tactical::kTfAttackMoveIssueAttack);
        bool tf_moved = true;
        for (const objects::ObjectId a : attackers) {
            const auto va = b->movement().view(a);
            tf_moved = tf_moved && va.has_goal && std::abs(va.goal.x - sp.x) < 1500.0f && std::abs(va.goal.y - sp.y) < 1500.0f;
        }
        const R atk_neutral = ai.execute(1, commands::ev::attack(static_cast<uint32_t>(station), wire));
        const R human_neutral = b->order_attack(*tm, 1, attackers, station, host.random().synced());
        const bool goals_neutral = no_goal();
        const std::vector<objects::ObjectId> one = {attackers.front()};
        const R own_neutral = attack_move(one, 0u);
        const auto v = b->movement().view(attackers.front());
        const bool moved = v.has_goal && std::abs(v.goal.x - sp.x) < 1500.0f && std::abs(v.goal.y - sp.y) < 1500.0f;
        const bool goals_own = no_goal();
        CHECK(b->change_owner(*tm, st.find(station), 0) && st.owner(st.find(station)) == 0);
        const R tf_enemy = attack_move(attackers, ai::tactical::kTfAttackMoveIssueAttack);
        bool goals_enemy = true;
        for (const objects::ObjectId a : attackers) goals_enemy = goals_enemy && b->combat().attack_goal(a) == station;
        std::printf("  neutral station: relation 2 %d; TF Attack_Move %d (moved %d), Attack %d, human attack %d, goals none %d; own "
                    "Attack_Move %d (moved %d, goals none %d); enemy again: TF Attack_Move %d, goals %d\n",
                    rel ? 1 : 0, static_cast<int>(tf_neutral), tf_moved ? 1 : 0, static_cast<int>(atk_neutral),
                    static_cast<int>(human_neutral), goals_neutral ? 1 : 0, static_cast<int>(own_neutral), moved ? 1 : 0,
                    goals_own ? 1 : 0, static_cast<int>(tf_enemy), goals_enemy ? 1 : 0);
        CHECK(rel);
        {  // #1069 (FOW_Object_Hidden 0x35f470 and RevealObject 0x35d1b0 -> 0x39a230 -> 0x2823e0 [H]): the fog's "allied" is
           // relation 0, so the relation-2 Is_Neutral player is nobody's ally - its REVEAL objects (build pads, sensor pods)
           // hide in the fog and reveal nothing - while the players stay their own allies and enemies stay enemies.
            const tactical::fog::FogOfWar* fw = alamo::sim::TacticalBattleTestAccess::fog(*b);
            CHECK(fw && fw->allied(0, 0) && fw->allied(1, 1) && !fw->allied(1, 0) && !fw->allied(0, 1));
            CHECK(fw && !fw->allied(0, 2) && !fw->allied(1, 2) && !fw->allied(2, 0) && !fw->allied(2, 1));
        }
        CHECK(tf_neutral == R::None && tf_moved && atk_neutral == R::InvalidTarget && human_neutral == R::InvalidTarget && goals_neutral);
        CHECK(own_neutral == R::None && moved && goals_own);
        CHECK(tf_enemy == R::None && goals_enemy);
        // #1776: the task force reserves distinct firing positions.
        std::vector<Vec3> endpoints;
        for (const auto ship : attackers) {
            if (b->ai_fighter(ship)) continue;
            const auto approach = b->movement().view(ship);
            CHECK(approach.has_goal && std::hypot(approach.goal.x - sp.x, approach.goal.y - sp.y) > 1000.0f);
            for (const auto& p : endpoints) CHECK(std::hypot(approach.goal.x - p.x, approach.goal.y - p.y) > 30.0f);
            endpoints.push_back({approach.goal.x, approach.goal.y, 0.0f});
        }
    }
    CHECK(done);
}

// t41: BattleAi::fill hands the perception the station's DUMMY_STAR_BASE and Base_Level (the inputs of Variable_Self.BaseLevel).
void test_battle_ai_station_level(bool skirmish) {
    auto d = make_data({.prod = true});  // the star bases carry DUMMY_STAR_BASE here
    d->crules.space_retreat_allowed = 0.0f;
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d->types, js, cfg);
    galactic::GalacticSim* gs = host.start_galactic(d->rules, make_setup(*d, false));
    CHECK(gs != nullptr);
    if (!gs) return;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 600;
    opt.battle.skirmish = skirmish;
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
    ai::AiDefinitions defs;
    ai::EquationSet eqs;
    TacticalAiSetup setup;
    setup.defs = &defs;
    setup.equations = &eqs;
    setup.files = d->files.get();
    setup.ai_type = [](int32_t, const galactic::GalacticSim&) { return std::string(); };
    bool checked = false;
    for (uint64_t t = 0; t < 2500 && !checked; ++t) {
        host.tick_once();
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm || b->frame() < 3) continue;
        BattleAi ai(*b, *tm, host, setup);
        ai::tactical::PerceptionWorld w;
        std::vector<ai::tactical::TacticalAiObject> facts;
        ai.fill(w, facts);
        // #243: each player's tech level (player +0x84: the galactic tech plus the battle's upgrade bonus) reaches the
        // perception, so Self.TechLevel and Game.Timeline (their maximum) are not 0 in a battle.
        CHECK(w.players.size() >= 2);
        for (size_t p = 0; p < w.players.size(); ++p)
            CHECK(w.players[p].tech_level == static_cast<float>(b->battle_tech_level(static_cast<int32_t>(p))));
        CHECK(w.players[0].tech_level >= 1.0f);
        int stations = 0, others = 0;
        for (const ai::tactical::PerceptionObject& o : w.objects) {
            if (o.dummy_star_base) {
                ++stations;
                CHECK(o.owner == 0 && o.starbase_level == 1 && o.type == static_cast<int32_t>(type_of(*d, "S10_Star_Base_1")));
            } else if (o.starbase_level != 0) {
                ++others;
            }
        }
        CHECK(stations == 1 && others == 0);
        // skm1 t03 (AI_TACTICAL §7.4): a space TF.Reinforce needs a live allied DUMMY_STAR_BASE in a skirmish only - player 0
        // owns the star base, player 1 (the attacker) has none.
        CHECK(ai.facts().space_reinforce_base_alive(0));
        CHECK(ai.facts().space_reinforce_base_alive(1) == !skirmish);
        CHECK(w.campaign == !skirmish);  // t48: space skirmish runs the skirmish rules, its markers are the battle anchors
        if (skirmish) {
            CHECK(w.markers.size() == 2);
            for (const ai::tactical::StartMarker& m : w.markers) CHECK(m.kind == ai::tactical::StartMarker::Kind::PlayerPosition);
        } else {
            // Enemy_Retreating follows the requesting player through cancellation on a reused snapshot.
            CHECK(!w.players[0].is_retreating && !w.players[1].is_retreating);
            CHECK(b->request_retreat(1));
            ai.fill(w, facts);
            CHECK(!w.players[0].is_retreating && w.players[1].is_retreating);
            CHECK(b->cancel_retreat(1, true));
            ai.fill(w, facts);
            CHECK(!w.players[0].is_retreating && !w.players[1].is_retreating);
        }
        checked = true;
    }
    CHECK(checked);
}

// #96 t06: Variable_Target.AdditionalPopulationCapacity is the object's type value (Additional_Population_Capacity, the tag
// the population cap sums). Squad data whose trooper carries 4: every trooper of the AI view reads 4, every other object 0.
// Before, the view never filled it (always 0), so Should_Hold_Position's (AdditionalPopulationCapacity >
// UnitSpaceAvailable) never held.
std::string trooper_population(std::string t) {
    const std::string at = "<GroundInfantry Name=\"S10_Trooper\">";
    if (const size_t p = t.find(at); p != std::string::npos)
        t.insert(p + at.size(), "<Additional_Population_Capacity>4</Additional_Population_Capacity>");
    return t;
}

void test_view_population_capacity() {
    auto d = squad_data_patched("_popcap", trooper_population);
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 600;
    opt.battle.skip_human_units = true;
    opt.battle.order_interval = 0;
    opt.battle.fog = false;
    ClashSession s(*d, 0, opt, {"S10_Squad", "S10_Squad"}, {}, true);
    if (!s.gs) return;
    ai::AiDefinitions defs;
    ai::EquationSet eqs;
    TacticalAiSetup ts;
    ts.defs = &defs;
    ts.equations = &eqs;
    ts.files = d->files.get();
    ts.ai_type = [](int32_t, const galactic::GalacticSim&) { return std::string(); };
    bool checked = false;
    for (uint64_t t = 0; t < 3000 && !checked; ++t) {
        TacticalBattle* b = s.tick();
        TacticalMode* tm = s.host->tactical();
        if (!b || !tm || b->frame() < 3) continue;
        BattleAi ai(*b, *tm, *s.host, ts);
        ai::tactical::PerceptionWorld w;
        std::vector<ai::tactical::TacticalAiObject> facts;
        ai.fill(w, facts);
        const auto trooper = static_cast<int32_t>(tm->types().resolve_name("S10_Trooper"));
        int troopers = 0, wrong = 0;
        for (const ai::tactical::PerceptionObject& o : w.objects) {
            const float want = o.type == trooper ? 4.0f : 0.0f;
            troopers += o.type == trooper ? 1 : 0;
            wrong += o.additional_population_capacity == want ? 0 : 1;
        }
        std::printf("  view population capacity (#96 t06): %d troopers read 4, %d objects wrong\n", troopers, wrong);
        CHECK(troopers > 0 && wrong == 0);
        // #1039: the battle's own (presentation) land cap is the AI's §3.3 rule, so the land HUD reads "used/cap": the
        // defender Max_Ground_Forces_On_Planet, the attacker min(that, its capacity) (the troopers' 4 each count).
        for (int32_t p = 0; p < 2; ++p) {
            const float live = b->population_cap(p), rule = ai.facts().population_cap(p);  // the facts' live rule
            std::printf("  land population cap (#1039): player %d battle %.1f, AI rule %.1f\n", p, static_cast<double>(live),
                        static_cast<double>(rule));
            CHECK(live >= 0.0f && live == rule);
        }
        checked = true;
    }
    CHECK(checked);
}

static void with_land_battle_ai(const Data& d, SimHost& host, galactic::GalacticSim& gs, CampaignBattleOptions opt,
                                auto check_battle) {
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 600;
    CampaignBattles battles(host, d.crules, *d.catalog,
                            [](const std::string& name, terrain::MapData& m) {
                                if (name != "S10_Land_B") return false;
                                m = land_map();
                                return true;
                            },
                            opt);
    CHECK(battles.attach(nullptr));
    std::vector<objects::ObjectHandle> up;
    for (objects::ObjectHandle h : gs.planets()[2].surface)
        if (gs.store().owner(h) == 1) up.push_back(h);
    CHECK(gs.launch_units(1, 2, up) == commands::RejectReason::None);
    const std::vector<uint32_t> uf = gs.fleets_at(2, 1);
    if (!uf.empty()) CHECK(gs.move_fleet(1, uf[0], 1) == commands::RejectReason::None);
    ai::AiDefinitions defs;
    ai::EquationSet eqs;
    TacticalAiSetup ts;
    ts.defs = &defs;
    ts.equations = &eqs;
    ts.files = d.files.get();
    ts.ai_type = [](int32_t, const galactic::GalacticSim&) { return std::string(); };
    bool invaded = false;
    for (uint64_t t = 0; t < 2500; ++t) {
        host.tick_once();
        if (!invaded && host.modes().depth() == 1) {
            const std::vector<uint32_t> f = gs.fleets_at(1, 1);
            if (!f.empty() && !gs.fleets()[f[0]].moving) invaded = gs.invade(1, 1, {}) == commands::RejectReason::None;
        }
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm || b->frame() < 3) continue;
        BattleAi ai(*b, *tm, host, ts);
        check_battle(ai, *b, *tm);
        return;
    }
    CHECK(false && "land battle did not reach frame 3 within 2500 ticks");
}

// t48: the battle mode reaches the perception (Game.IsCampaignGame, IsDefender, the start markers) and so do both land BaseLevel
// inputs: campaign = the conflict planet's structures, skirmish = each player's DUMMY_GROUND_STRUCTURE objects.
// Game.IsLandControlGame is set only in a land skirmish with the control-point win condition (game type 4).
void test_battle_ai_land_mode(bool skirmish, bool control_points) {
    auto d = make_data({.s4 = true}, {.types = [](std::string xml) {
        xml.insert(xml.rfind("</S10>"), R"(<SpecialStructure Name="Yard"><Behavior>DUMMY_ORBITAL_STRUCTURE</Behavior></SpecialStructure>)");
        return xml;
    }});
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d->types, js, cfg);
    galactic::GalacticSetup setup = make_setup(*d, true);
    setup.forces.push_back({0, 1, type_of(*d, "S4_Barracks")});
    setup.forces.push_back({0, 1, type_of(*d, "Yard")});  // #1819: never counted as a ground building
    galactic::GalacticSim* gs = host.start_galactic(d->rules, setup);
    CHECK(gs != nullptr);
    if (!gs) return;
    CHECK(gs->planets()[1].structures.size() == 2);
    CampaignBattleOptions opt;
    opt.battle.skirmish = skirmish;
    opt.battle.control_point_domination = control_points;
    with_land_battle_ai(*d, host, *gs, opt, [&](BattleAi& ai, TacticalBattle&, TacticalMode&) {
        ai::tactical::PerceptionWorld w;
        std::vector<ai::tactical::TacticalAiObject> facts;
        ai.fill(w, facts);
        CHECK(w.campaign == !skirmish);  // t50: a land skirmish runs the skirmish rules too (it has its skirmish base now)
        CHECK(w.land_control == (skirmish && control_points));  // not every land skirmish
        CHECK(w.conflict_ground_structures == 1);  // set in both modes; the token picks by mode
        int own = 0, other = 0;
        for (const ai::tactical::PerceptionObject& o : w.objects)
            if (o.dummy_ground_structure) ++(o.owner == 0 ? own : other);
        CHECK(own == 1 && other == 0);
        if (skirmish) {  // the battle anchors stand for Player_%d_Position_Marker
            CHECK(w.markers.size() == 2);
            for (const ai::tactical::StartMarker& m : w.markers) CHECK(m.kind == ai::tactical::StartMarker::Kind::PlayerPosition);
        } else {
            for (const ai::tactical::StartMarker& m : w.markers) CHECK(m.kind != ai::tactical::StartMarker::Kind::PlayerPosition);
        }
    });
}

// Find_All_Objects_Of_Type matches the representative type (legacy docs/re/LUA_API.md "Find_All_Objects_Of_Type and the
// sibling finders"): in a land battle (team_types) a script's 'S10_Squad' finds the squads' TEAM containers (store type
// "Team") through the battle's ObjectBridge::representative_type hook, and 'Team' finds none. Without the hook the store
// type is matched instead.
void test_battle_ai_find_team() {
    auto d = make_data({.team = true});
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d->types, js, cfg);
    galactic::GalacticSim* gs = host.start_galactic(d->rules, make_setup(*d, true));
    CHECK(gs != nullptr);
    if (!gs) return;
    const objects::TypeIndex team = d->types.resolve_name("Team"), squad = d->types.resolve_name("S10_Squad"),
                             trooper = d->types.resolve_name("S10_Trooper");
    CHECK(team != objects::kNone && squad != objects::kNone && trooper != objects::kNone);
    with_land_battle_ai(*d, host, *gs, {}, [&](BattleAi& ai, TacticalBattle& b, TacticalMode& tm) {
        objects::ObjectStore& st = tm.primary();
        std::vector<objects::ObjectHandle> containers;
        size_t troopers = 0;
        for (const objects::ObjectHandle h : st.all_objects()) {
            if (!st.alive(h)) continue;
            if (st.type(h) == team) containers.push_back(h);
            if (st.type(h) == trooper) ++troopers;
        }
        lua::ObjectBridge& br = ai.world().object_bridge();
        CHECK(static_cast<bool>(br.representative_type));
        if (!br.representative_type) return;
        for (const objects::ObjectHandle h : containers) CHECK(br.representative_type(h) == squad);
        CHECK(br.representative_type(objects::ObjectHandle{}) == objects::kNone);
        lua::LuaHost lh;
        lh.store = &st;
        lh.types = &d->types;
        lua::LuaVm vm(lh);
        lua::attach_object_bridge(vm, &br);
        // The count goes back through the chunk's success: error() when the finder's result has another size.
        auto finds = [&vm](const char* filter, size_t n) {
            std::string err;
            const std::string code = std::string("local n = 0 for _ in pairs(Find_All_Objects_Of_Type('") + filter +
                                     "')) do n = n + 1 end if n ~= " + std::to_string(n) + " then error('found ' .. n) end";
            const bool ok = vm.run(code, "find_team", &err);
            if (!ok) std::printf("  find team: '%s' (expected %zu): %s\n", filter, n, err.c_str());
            return ok;
        };
        std::printf("  find team: frame %u, %zu TEAM containers, %zu troopers\n", b.frame(), containers.size(), troopers);
        CHECK(!containers.empty() && troopers > 0);
        CHECK(finds("S10_Squad", containers.size()) && finds("Team", 0) && finds("S10_Trooper", troopers));
        const auto hook = br.representative_type;  // without the hook: the store type
        br.representative_type = nullptr;
        CHECK(finds("S10_Squad", 0) && finds("Team", containers.size()));
        br.representative_type = hook;
        lua::attach_object_bridge(vm, nullptr);
    });
}

// ref2 t04 (aitac t03 "Lua spawns adopted"): the AI VMs' bridge comes from make_object_bridge. Spawn_Unit's hook makes an
// adopted battle unit (combat entry, adoption invariant clean); Lua Take_Damage reaches the combat unit and Despawn removes
// it from the battle's systems; with the hooks taken away the bindings refuse (battle_lifecycle): no store-only damage,
// no bare removal.
void test_battle_ai_lifecycle() {
    auto d = make_data({.team = true});
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d->types, js, cfg);
    galactic::GalacticSim* gs = host.start_galactic(d->rules, make_setup(*d, true));
    CHECK(gs != nullptr);
    if (!gs) return;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 600;
    CampaignBattles battles(host, d->crules, *d->catalog,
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
    ai::AiDefinitions defs;
    ai::EquationSet eqs;
    TacticalAiSetup ts;
    ts.defs = &defs;
    ts.equations = &eqs;
    ts.files = d->files.get();
    ts.ai_type = [](int32_t, const galactic::GalacticSim&) { return std::string(); };
    const objects::TypeIndex trooper = d->types.resolve_name("S10_Trooper");
    CHECK(trooper != objects::kNone);
    bool invaded = false, checked = false;
    for (uint64_t t = 0; t < 2500 && !checked; ++t) {
        host.tick_once();
        if (!invaded && host.modes().depth() == 1) {
            const std::vector<uint32_t> f = gs->fleets_at(1, 1);
            if (!f.empty() && !gs->fleets()[f[0]].moving) invaded = gs->invade(1, 1, {}) == commands::RejectReason::None;
        }
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm || b->frame() < 3) continue;
        objects::ObjectStore& st = tm->primary();
        const tc::CombatSystem& cs = b->combat();
        // Live troopers in the store, and the combat health of those the battle knows.
        auto troopers = [&] {
            std::vector<objects::ObjectId> out;
            for (const objects::ObjectHandle h : st.all_objects())
                if (st.alive(h) && st.type(h) == trooper) out.push_back(st.id(h));
            return out;
        };
        auto combat_health = [&] {
            double sum = 0.0;
            for (const objects::ObjectId id : troopers())
                if (cs.has_unit(id)) sum += cs.health(id);
            return sum;
        };
        auto store_health = [&] {  // a refused Take_Damage must not reach the store either
            double sum = 0.0;
            for (const objects::ObjectId id : troopers()) sum += st.health(st.find(id));
            return sum;
        };
        BattleAi ai(*b, *tm, host, ts);
        lua::ObjectBridge& br = ai.world().object_bridge();
        CHECK(br.battle_lifecycle && br.spawn && br.take_damage && br.destroy_object && br.change_owner);
        CHECK(br.script_hooks && br.script_hooks->face_immediate);  // Face_Immediate (cinematic transports: br.spawn, #825)
        if (!br.spawn || !br.take_damage || !br.destroy_object) break;
        // Spawn_Unit's hook: an adopted battle unit.
        objects::SpawnParams sp;
        sp.type = trooper;
        sp.owner = 1;
        sp.position = st.position(st.find(troopers().front()));
        sp.facing = Vec3{1.0f, 0.0f, 0.0f};
        const objects::ObjectHandle made = br.spawn(sp, lua::ScriptSpawn::Unit);
        const bool spawned = st.alive(made) && cs.has_unit(st.id(made));
        CHECK(spawned);
        CHECK(b->adoption_violations(*tm).empty());
        lua::LuaHost lh;
        lh.store = &st;
        lh.types = &d->types;
        lua::LuaVm vm(lh);
        lua::attach_object_bridge(vm, &br);
        auto run = [&vm](const char* code) {
            std::string err;
            const bool ok = vm.run(code, "lifecycle", &err);
            if (!ok) std::printf("  lifecycle: %s: %s\n", code, err.c_str());
            return ok;
        };
        // Take_Damage through combat; without the hook a refusal (no damage at all).
        const double h0 = combat_health();
        CHECK(run("Find_All_Objects_Of_Type('S10_Trooper')[1].Take_Damage(10)"));
        const double h1 = combat_health();
        const auto damage_hook = br.take_damage;
        br.take_damage = nullptr;
        const double s1 = store_health();
        CHECK(run("Find_All_Objects_Of_Type('S10_Trooper')[1].Take_Damage(10)"));
        const double h2 = combat_health(), s2 = store_health();
        CHECK(s2 == s1);
        br.take_damage = damage_hook;
        // A live object of the mode that is no battle unit (a prop with health, here a bare store object of a unit type)
        // takes Take_Damage through the battle's store damage and leaves the mode at 0 (review: retail damages it).
        objects::SpawnParams pp = sp;
        pp.position.x += 50.0f;
        const objects::ObjectHandle prop = st.create(pp);
        const float ph0 = st.health(prop);
        CHECK(br.take_damage(prop, 10.0f, false) && st.health(prop) < ph0);
        CHECK(br.take_damage(prop, 1.0e6f, false) && !st.alive(prop));
        // Despawn: the battle's removal; without the hook a refusal (the object stays).
        const size_t n0 = troopers().size();
        CHECK(run("Find_All_Objects_Of_Type('S10_Trooper')[1].Despawn()"));
        const size_t n1 = troopers().size();
        const auto destroy_hook = br.destroy_object;
        br.destroy_object = nullptr;
        CHECK(run("Find_All_Objects_Of_Type('S10_Trooper')[1].Despawn()"));
        const size_t n2 = troopers().size();
        br.destroy_object = destroy_hook;
        std::printf("  lifecycle: spawned %d, combat health %.1f -> %.1f -> %.1f (refused), troopers %zu -> %zu -> %zu (refused)\n",
                    spawned ? 1 : 0, h0, h1, h2, n0, n1, n2);
        CHECK(h1 < h0 && h2 == h1);
        CHECK(n1 + 1 == n0 && n2 == n1);
        CHECK(b->adoption_violations(*tm).empty());  // the despawned unit left combat / movement too
        lua::attach_object_bridge(vm, nullptr);
        // the AI orders that used to fall out of BattleAi::execute_order as Unhandled reach the battle's order
        // interface (TacticalBattle::apply_order): Turn_To_Face, the Garrison family, Sell; Cancel_Hyperspace is a refusal.
        uint32_t mine = commands::kNoObject;  // a trooper of the AI player 1
        for (const objects::ObjectId id : troopers())
            if (mine == commands::kNoObject && st.owner(st.find(id)) == 1) mine = static_cast<uint32_t>(id);
        CHECK(mine != commands::kNoObject);
        using R = commands::RejectReason;
        commands::EventData facing(commands::EventType::Facing);
        facing.set_f("angle", 90.0f).set_ids("units", {mine});
        commands::EventData garrison(commands::EventType::Garrison);
        garrison.set("unit", mine).set("garrison", commands::kNoObject);
        commands::EventData sell(commands::EventType::TacticalSell);
        sell.set("object", mine);
        std::vector<uint8_t> data(lua::kLuaOrderPayloadBytes, 0);
        for (size_t k = 0; k < 4; ++k) data[k] = static_cast<uint8_t>(mine >> (8 * k));
        for (size_t k = 4; k < 8; ++k) data[k] = 0xFF;  // no target
        const commands::EventData cancel = commands::ev::port_extension(
            static_cast<uint16_t>(lua::kLuaOrderSubtype + static_cast<uint16_t>(lua::LuaOrder::CancelHyperspace)), data);
        const R rf = ai.execute(1, facing), rg = ai.execute(1, garrison), rs = ai.execute(1, sell), rc = ai.execute(1, cancel);
        std::printf("  orders: Facing %d, Garrison %d, TacticalSell %d, Cancel_Hyperspace %d (Unhandled %d)\n", static_cast<int>(rf),
                    static_cast<int>(rg), static_cast<int>(rs), static_cast<int>(rc), static_cast<int>(R::Unhandled));
        CHECK(rf != R::Unhandled && rg != R::Unhandled && rs != R::Unhandled && rc == R::NotAllowed);
        checked = true;
    }
    CHECK(checked);
}

// q6 t28 (TERRAIN_WATER_POST 1.6): a map placement's .ted hint name (chunk 0x482) goes on the object the map load creates
// for it, and the battle's Lua finders see it through ObjectBridge::map_hint: Find_Hint(type, hint) (case-insensitive),
// Get_Hint, Find_All_Objects_With_Hint. [port] A Map_Load_Spawn_Table pick does not inherit its placeholder's hint.
void test_battle_map_hints() {
    auto d = make_data({.obstacle = true});  // the obstacle types (S10_Obst_Rock / _Spawner)
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d->types, js, cfg);
    galactic::GalacticSim* gs = host.start_galactic(d->rules, make_setup(*d, true));
    CHECK(gs != nullptr);
    if (!gs) return;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 600;
    CampaignBattles battles(host, d->crules, *d->catalog,
                            [](const std::string& name, terrain::MapData& m) {
                                if (name != "S10_Land_B") return false;
                                m = land_map();
                                auto add = [&m](const char* type, const char* hint, float x) {
                                    terrain::ObjectPlacement p;
                                    p.type_crc = name_crc(type);
                                    p.owner = 2;  // the Neutral faction (as test_runtime_obstacles)
                                    p.position[0] = x;
                                    p.position[1] = 400.0f;
                                    p.hint = hint;
                                    // an editor-written hint comes with HINT (Q6_T30 §3: the record's 0x4B7 list
                                    // when the type lacks it); Find_Hint sees only objects with HINT.
                                    if (*hint) {
                                        terrain::ObjectPlacement::ExtraBehavior e;
                                        e.name_crc = name_crc("HINT");
                                        p.extra_behaviors.push_back(e);
                                    }
                                    m.objects.push_back(p);
                                };
                                add("S10_Obst_Rock", "FalconGear1", 300.0f);
                                add("S10_Obst_Rock", "", 600.0f);
                                add("S10_Obst_Rock_Spawner", "spawnedgear", 900.0f);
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
    ai::AiDefinitions defs;
    ai::EquationSet eqs;
    TacticalAiSetup ts;
    ts.defs = &defs;
    ts.equations = &eqs;
    ts.files = d->files.get();
    ts.ai_type = [](int32_t, const galactic::GalacticSim&) { return std::string(); };
    const objects::TypeIndex rock = d->types.resolve_name("S10_Obst_Rock");
    CHECK(rock != objects::kNone);
    bool invaded = false, checked = false;
    for (uint64_t t = 0; t < 2500 && !checked; ++t) {
        host.tick_once();
        if (!invaded && host.modes().depth() == 1) {
            const std::vector<uint32_t> f = gs->fleets_at(1, 1);
            if (!f.empty() && !gs->fleets()[f[0]].moving) invaded = gs->invade(1, 1, {}) == commands::RejectReason::None;
        }
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm || b->frame() < 1) continue;
        objects::ObjectStore& st = tm->primary();
        std::vector<objects::ObjectId> rocks;  // creation order: the hinted one, the plain one, the spawn table's pick
        for (const objects::ObjectHandle h : st.all_objects())
            if (st.alive(h) && st.type(h) == rock) rocks.push_back(st.id(h));
        std::sort(rocks.begin(), rocks.end());
        CHECK(rocks.size() == 3);
        if (rocks.size() != 3) {
            std::printf("  map hints: %zu rocks\n", rocks.size());
            break;
        }
        CHECK(b->map_hint(rocks[0]) == "FalconGear1" && b->map_hint(rocks[1]).empty() && b->map_hint(rocks[2]).empty());
        BattleAi ai(*b, *tm, host, ts);
        lua::ObjectBridge& br = ai.world().object_bridge();
        CHECK(static_cast<bool>(br.map_hint));
        lua::LuaHost lh;
        lh.store = &st;
        lh.types = &d->types;
        lua::LuaVm vm(lh);
        lua::attach_object_bridge(vm, &br);
        std::string err;
        const std::string code = "local g = Find_Hint('S10_OBST_ROCK', 'falcongear1') "
                                 "if not g or g.Get_Object_ID() ~= " + std::to_string(rocks[0]) + " then error('Find_Hint') end "
                                 "if g.Get_Hint() ~= 'FalconGear1' then error('Get_Hint') end "
                                 "if table.getn(Find_All_Objects_With_Hint('FALCONGEAR1')) ~= 1 then error('Find_All') end "
                                 "if Find_Hint('S10_Trooper', 'falcongear1') ~= nil then error('type filter') end "
                                 "if Find_Hint('S10_Obst_Rock', 'spawnedgear') ~= nil then error('spawn table pick') end";
        const bool ok = vm.run(code, "map_hints", &err);
        if (!ok) std::printf("  map hints: %s\n", err.c_str());
        CHECK(ok);
        lua::attach_object_bridge(vm, nullptr);
        checked = true;
    }
    CHECK(checked);
}

// q6: an attack ordered on a TEAM container (A1_READINGS §33.2.1 row 1: a TEAM container is a valid target on its own;
// TACTICAL_COMBAT §2.8 B step 5, LOB_SOLVER §5.1: each shot takes the container's member nearest the shooter). Land battle
// with team data: player 1's troopers attack one of player 0's squad containers. The AI host's Attack (BattleAi) and the
// human order (TacticalBattle::order_attack) are accepted (both were InvalidTarget); each attacker's combat target is the
// container's live member nearest it; when a member dies the attackers take the next one; the order ends when the
// container has no member left (no ordered target afterwards).
void test_battle_attack_team() {
    auto d = make_data({.team = true});
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d->types, js, cfg);
    galactic::GalacticSim* gs = host.start_galactic(d->rules, make_setup(*d, true));
    CHECK(gs != nullptr);
    if (!gs) return;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 6000;
    opt.battle.order_interval = 0;  // no stand-in orders: only the test orders units
    CampaignBattles battles(host, d->crules, *d->catalog,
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
    ai::AiDefinitions defs;
    ai::EquationSet eqs;
    TacticalAiSetup ts;
    ts.defs = &defs;
    ts.equations = &eqs;
    ts.files = d->files.get();
    ts.ai_type = [](int32_t, const galactic::GalacticSim&) { return std::string(); };  // no AI player: orders only
    using R = commands::RejectReason;
    const objects::TypeIndex team = d->types.resolve_name("Team");
    CHECK(team != objects::kNone);
    bool invaded = false, ordered = false, ended = false;
    objects::ObjectId target = objects::kNoObjectId;
    objects::ObjectHandle target_h;
    std::vector<objects::ObjectId> attackers, first_picks;
    size_t retargets = 0, wrong = 0, gone_frames = 0;
    uint32_t end_frame = 0;
    for (uint64_t t = 0; t < 8000 && !ended; ++t) {
        host.tick_once();
        if (!invaded && host.modes().depth() == 1) {
            const std::vector<uint32_t> f = gs->fleets_at(1, 1);
            if (!f.empty() && !gs->fleets()[f[0]].moving) invaded = gs->invade(1, 1, {}) == commands::RejectReason::None;
        }
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm) {
            if (ordered) break;  // the battle ended
            continue;
        }
        if (b->frame() < 3) continue;
        objects::ObjectStore& st = tm->primary();
        // The defenders do not fire back (TARGETING suspended every frame), so the attackers outlive the container: with the
        // s78f-s78i squad rules (team targeting copies, Mod_Multiplier) player 0's squads win this land fight.
        {
            auto& cs = const_cast<tactical::combat::CombatSystem&>(b->combat());
            for (const objects::ObjectHandle h : st.all_objects())
                if (st.alive(h) && st.owner(h) == 0 && cs.has_unit(st.id(h)))
                    cs.set_flag(st.id(h), tactical::combat::kUnitTargetingSuspended, true);
        }
        auto members_of = [&](objects::ObjectId c) {
            std::vector<objects::ObjectId> m;
            b->select_all_entry(c, -1, m);
            return m;
        };
        auto nearest = [&](objects::ObjectId a, const std::vector<objects::ObjectId>& ms) {
            objects::ObjectId best = objects::kNoObjectId;
            float bd = 0.0f;
            const Vec3 p = st.position(st.find(a));
            for (const objects::ObjectId m : ms) {
                const Vec3 q = st.position(st.find(m));
                const float dd = (p.x - q.x) * (p.x - q.x) + (p.y - q.y) * (p.y - q.y);
                if (best == objects::kNoObjectId || dd < bd || (dd == bd && m < best)) {
                    best = m;
                    bd = dd;
                }
            }
            return best;
        };
        if (!ordered) {
            // s78n t26 review round 3: the test data has no reveal source, so the target would be hidden (FIGHTER_FLYING §4.11 C / E: no
            // land stop, no re-path while moving); this scenario is about a visible target (fog: test_land_attack_unseen)
            if (b->fog()) alamo::sim::TacticalBattleTestAccess::fog(*b)->reveal_all(1);  // the attackers are player 1's
            for (const objects::ObjectHandle h : st.all_objects()) {
                if (!st.alive(h)) continue;
                if (st.type(h) == team && st.owner(h) == 0 && target == objects::kNoObjectId && members_of(st.id(h)).size() >= 2) {
                    target = st.id(h);
                    target_h = h;
                }
                if (st.owner(h) == 1 && b->combat().has_unit(st.id(h)) && b->movement().has_unit(st.id(h))) attackers.push_back(st.id(h));
            }
            std::sort(attackers.begin(), attackers.end());
            std::printf("  team attack: frame %u, target container %d (%zu members), %zu attackers\n", b->frame(), target,
                        members_of(target).size(), attackers.size());
            CHECK(target != objects::kNoObjectId && !attackers.empty());
            if (target == objects::kNoObjectId || attackers.empty()) break;
            std::vector<uint32_t> wire;
            for (const objects::ObjectId a : attackers) wire.push_back(static_cast<uint32_t>(a));
            const std::vector<objects::ObjectId> ms = members_of(target);
            // AI host: accepted, every attacker on a member (its nearest)
            BattleAi ai(*b, *tm, host, ts);
            CHECK(ai.execute(1, commands::ev::attack(static_cast<uint32_t>(target), wire)) == R::None);
            for (const objects::ObjectId a : attackers) {
                CHECK(b->combat().ordered_target(a) == nearest(a, ms));
                CHECK(b->combat().attack_goal(a) == b->combat().ordered_target(a));
            }
            // the human order (replaces the AI's): accepted the same way. #1205: it names the pick as the formation attack goal
            // too (cleared first, so the AI's goal can't stand in for it)
            for (const objects::ObjectId a : attackers)
                const_cast<alamo::tactical::combat::CombatSystem&>(b->combat()).set_attack_goal(a, alamo::tactical::combat::kNoObject, -1);
            CHECK(b->order_attack(*tm, 1, attackers, target, host.random().synced()) == R::None);
            for (const objects::ObjectId a : attackers) {
                CHECK(b->combat().ordered_target(a) == nearest(a, ms));
                CHECK(b->combat().attack_goal(a) == b->combat().ordered_target(a));
                first_picks.push_back(b->combat().ordered_target(a));
            }
            CHECK(b->order_attack(*tm, 1, attackers, attackers.front(), host.random().synced()) == R::InvalidTarget);  // own unit
            ordered = true;
            continue;
        }
        const std::vector<objects::ObjectId> ms = members_of(target);
        const bool container_live = st.alive(target_h) && !ms.empty();
        // the frame the last member died the attackers still name it; combat drops the dead target in the next decide
        if (!container_live && ++gone_frames < 2) continue;
        for (size_t k = 0; k < attackers.size(); ++k) {
            const objects::ObjectId a = attackers[k];
            if (!st.alive(st.find(a)) || !b->combat().has_unit(a) || !b->combat().alive(a)) continue;
            const objects::ObjectId o = b->combat().ordered_target(a);
            if (container_live) {
                if (o != nearest(a, ms)) ++wrong;  // after the service the target is the nearest live member
                if (o != first_picks[k]) {
                    ++retargets;
                    first_picks[k] = o;
                }
            } else if (o != objects::kNoObjectId) {
                ++wrong;  // the order ended with the container
            }
        }
        if (!container_live && gone_frames > 3) {
            ended = true;
            end_frame = b->frame();
        }
    }
    std::printf("  team attack: container gone %d (frame %u), %zu target changes, %zu frames off the rule\n", ended ? 1 : 0, end_frame,
                retargets, wrong);
    CHECK(ordered && ended && retargets > 0 && wrong == 0);
}

// s78f t07 (TACTICAL_COMBAT §3.1.1 "Team targeting copies"): land team members join combat with their team (the TEAM
// container's object id), so the TeamTargeting copy runs in a real battle: a member keeps no target of its own and reads
// its team head's (the lowest-id live member standing in for the container), and every non-head member holds the same
// copied targeting state.
void test_land_team_targeting() {
    auto d = make_data({.team = true});
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d->types, js, cfg);
    galactic::GalacticSim* gs = host.start_galactic(d->rules, make_setup(*d, true));
    CHECK(gs != nullptr);
    if (!gs) return;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 3000;
    CampaignBattles battles(host, d->crules, *d->catalog,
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
    const objects::TypeIndex team = d->types.resolve_name("Team"), trooper = d->types.resolve_name("S10_Trooper");
    CHECK(team != objects::kNone && trooper != objects::kNone);
    bool invaded = false, registered = false;
    uint32_t copies = 0;  // ticks on which a team of >= 3 live members attacked through the copy
    for (uint64_t t = 0; t < 6000 && copies < 5; ++t) {
        host.tick_once();
        if (!invaded && host.modes().depth() == 1) {
            const std::vector<uint32_t> f = gs->fleets_at(1, 1);
            if (!f.empty() && !gs->fleets()[f[0]].moving) invaded = gs->invade(1, 1, {}) == commands::RejectReason::None;
        }
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm || b->frame() < 3) continue;
        objects::ObjectStore& st = tm->primary();
        const tactical::combat::CombatSystem& cs = b->combat();
        std::vector<objects::ObjectId> teams;
        for (const objects::ObjectHandle h : st.all_objects())
            if (st.alive(h) && st.type(h) == team) teams.push_back(st.id(h));
        std::sort(teams.begin(), teams.end());
        std::vector<std::vector<objects::ObjectId>> members(teams.size());  // per team, ascending id (combat order)
        for (size_t i = 0; i < cs.unit_count(); ++i) {
            const auto id = cs.unit_id_at(i);
            const uint32_t tid = cs.team(id);
            if (tid == 0) continue;
            const auto oid = static_cast<objects::ObjectId>(tid);
            const auto it = std::lower_bound(teams.begin(), teams.end(), oid);
            CHECK(it != teams.end() && *it == oid);  // the team id is a live TEAM container
            if (it == teams.end() || *it != oid) continue;
            const objects::ObjectHandle mh = st.find(id);
            CHECK(st.alive(mh) && st.type(mh) == trooper);
            if (cs.alive(id)) members[static_cast<size_t>(it - teams.begin())].push_back(id);
        }
        for (const auto& m : members) {
            if (m.empty()) continue;
            registered = true;
            const auto head = cs.current_target(m.front());
            for (size_t k = 1; k < m.size(); ++k) {
                CHECK(cs.current_target(m[k]) == head);  // the head's target, none of its own
                CHECK(cs.targeting_state(m[k]) == cs.targeting_state(m[1]));  // the raw state copy
            }
            if (m.size() >= 3 && head != tactical::combat::kNoObject && cs.targeting_state(m[1]) == 4) ++copies;
        }
    }
    std::printf("  land team targeting: registered %d, attacking copy ticks %u\n", registered ? 1 : 0, copies);
    CHECK(registered);
    CHECK(copies >= 5);
}

// a land team's SPEED and Change_Owner in a battle (sprint_types: TEAM containers whose troopers carry
// SPRINT, SPEED x 1.5).
//  * t03 (TACTICAL_COMBAT §4.4, MOVEMENT §3.4 item 4): the team locomotor runs at the container's speed - the
//    minimum member Max_Speed x the container's SPEED value (CombatSystem::team_mod_multiplier) - while every member
//    keeps its own product: one sprinting member (own factor 1.5) leaves the team cap at 1.0 x Max_Speed (the others
//    cap the minimum) and walks no faster than that; every member sprinting raises the cap to 1.5 x.
//  * t04 (TACTICAL_COMBAT §3.5 step 4): the story / Lua Change_Owner of one member (CampaignBattles::change_owner ->
//    TacticalBattle::script_change_owner) moves the container and every other live member too (store and combat owner);
//    another team is untouched. With the tactical AI build, the AI VMs' bridge (BattleAi) spreads the same way.
void test_team_speed_and_owner() {
    auto d = make_data({.sprint = true});
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d->types, js, cfg);
    galactic::GalacticSim* gs = host.start_galactic(d->rules, make_setup(*d, true));
    CHECK(gs != nullptr);
    if (!gs) return;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 3000;
    CampaignBattles battles(host, d->crules, *d->catalog,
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
    const objects::TypeIndex team_t = d->types.resolve_name("Team");
    const uint8_t sprint = tactical::abilities::ability_type_from_name("SPRINT");
    CHECK(team_t != objects::kNone);
    namespace tc = alamo::tactical::combat;
    bool invaded = false, done = false;
    int stage = 0, stage_ticks = 0;
    uint32_t stage_frame = 0;
    objects::ObjectId team_id = objects::kNoObjectId;
    std::vector<objects::ObjectId> members;
    // The live members (ascending id) of every team in combat, by team id.
    auto teams_now = [](const tc::CombatSystem& cs) {
        std::map<uint32_t, std::vector<objects::ObjectId>> out;
        for (size_t i = 0; i < cs.unit_count(); ++i) {
            const auto id = cs.unit_id_at(i);
            if (cs.team(id) != 0 && cs.alive(id)) out[cs.team(id)].push_back(id);
        }
        return out;
    };
    for (uint64_t t = 0; t < 6000 && !done; ++t) {
        host.tick_once();
        if (!invaded && host.modes().depth() == 1) {
            const std::vector<uint32_t> f = gs->fleets_at(1, 1);
            if (!f.empty() && !gs->fleets()[f[0]].moving) invaded = gs->invade(1, 1, {}) == commands::RejectReason::None;
        }
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm || b->frame() < 3) continue;
        objects::ObjectStore& st = tm->primary();
        const tc::CombatSystem& cs = b->combat();
        const auto& ms = b->movement();
        if (stage == 0) {  // pick a team of >= 2 live members; SPRINT on its lowest-id member only
            for (const auto& [tid, m] : teams_now(cs))
                if (m.size() >= 2 && team_id == objects::kNoObjectId) {
                    team_id = static_cast<objects::ObjectId>(tid);
                    members = m;
                }
            CHECK(team_id != objects::kNoObjectId);
            if (team_id == objects::kNoObjectId) break;
            CHECK(st.alive(st.find(team_id)) && st.type(st.find(team_id)) == team_t);
            CHECK(alamo::sim::TacticalBattleTestAccess::abilities(*b).set_unit_ability_active(members[0], sprint, true, b->frame()));
            stage = 1;
            stage_frame = b->frame();
            continue;
        }
        if (b->frame() < stage_frame + 2) continue;  // the speed factors read last tick's Mod_Multiplier (phase A)
        const float tm_speed = cs.team_mod_multiplier(static_cast<uint32_t>(team_id), tc::ModKind::Speed);
        bool all_alive = true;
        for (const auto id : members) all_alive = all_alive && cs.alive(id);
        if (!all_alive) {
            std::printf("  team speed: a member died before stage %d, skipped\n", stage);
            break;
        }
        if (stage == 1) {
            CHECK(alamo::sim::TacticalBattleTestAccess::abilities(*b).is_active(members[0], sprint) && !alamo::sim::TacticalBattleTestAccess::abilities(*b).is_active(members[1], sprint));
            CHECK(tm_speed == 1.0f);  // the non-sprinting members cap the team
            CHECK(ms.speed_factor(members[0]) == 1.5f);  // the sprinter keeps its own product
            for (size_t k = 1; k < members.size(); ++k) CHECK(ms.speed_factor(members[k]) == 1.0f);
            // The team cap = min Max_Speed x mult x 1.0 = a plain member's max speed, below the sprinter's own.
            const float cap = ms.view(members[1]).max_speed;
            for (const auto id : members) CHECK(ms.view(id).team_speed == cap && ms.view(id).speed <= cap);
            CHECK(ms.view(members[0]).max_speed > cap);
            if (++stage_ticks < 20) continue;  // watch the sprinter stay within the cap for a while
            for (size_t k = 1; k < members.size(); ++k) CHECK(alamo::sim::TacticalBattleTestAccess::abilities(*b).set_unit_ability_active(members[k], sprint, true, b->frame()));
            stage = 2;
            stage_frame = b->frame();
            continue;
        }
        CHECK(tm_speed == 1.5f);
        for (const auto id : members) CHECK(ms.speed_factor(id) == 1.5f && ms.view(id).team_speed == ms.view(id).max_speed);
        std::printf("  team speed: team %d of %zu members: all sprinting, team cap %.3f = member max speed\n", static_cast<int>(team_id),
                    members.size(), static_cast<double>(ms.view(members[0]).team_speed));
        // t04: Change_Owner of the team's last member through the story bridge.
        const int32_t old_owner = st.owner(st.find(team_id));
        const int32_t new_owner = old_owner == 0 ? 1 : 0;
        std::vector<std::pair<objects::ObjectId, int32_t>> others;  // every other team's members and their owners
        for (const auto& [tid, m] : teams_now(cs))
            if (static_cast<objects::ObjectId>(tid) != team_id)
                for (const auto id : m) others.emplace_back(id, st.owner(st.find(id)));
        CHECK(!others.empty());
        CHECK(battles.change_owner(st.find(members.back()), new_owner));
        CHECK(st.owner(st.find(team_id)) == new_owner);  // the container
        for (const auto id : members) CHECK(st.owner(st.find(id)) == new_owner && cs.owner(id) == new_owner);
        for (const auto& [id, o] : others) CHECK(st.owner(st.find(id)) == o && cs.owner(id) == o);
        // A Change_Owner of the container itself moves every member back.
        CHECK(battles.change_owner(st.find(team_id), old_owner));
        CHECK(st.owner(st.find(team_id)) == old_owner);
        for (const auto id : members) CHECK(st.owner(st.find(id)) == old_owner && cs.owner(id) == old_owner);
        // The AI VMs' Change_Owner (BattleAi object bridge) on another team's lowest-id member.
        if (!others.empty()) {
            ai::AiDefinitions defs;
            ai::EquationSet eqs;
            TacticalAiSetup ts;
            ts.defs = &defs;
            ts.equations = &eqs;
            ts.files = d->files.get();
            ts.ai_type = [](int32_t, const galactic::GalacticSim&) { return std::string(); };
            BattleAi ai(*b, *tm, host, ts);
            lua::ObjectBridge& br = ai.world().object_bridge();
            CHECK(static_cast<bool>(br.change_owner));
            if (br.change_owner) {
                const objects::ObjectId victim = others.front().first;
                const auto oteam = static_cast<objects::ObjectId>(cs.team(victim));
                const int32_t to = others.front().second == 0 ? 1 : 0;
                CHECK(br.change_owner(st.find(victim), to));
                CHECK(st.owner(st.find(oteam)) == to);
                for (const auto& [id, o] : others) {
                    const bool same = static_cast<objects::ObjectId>(cs.team(id)) == oteam;
                    CHECK(st.owner(st.find(id)) == (same ? to : o) && cs.owner(id) == (same ? to : o));
                }
                for (const auto id : members) CHECK(st.owner(st.find(id)) == old_owner);
            }
        }
        done = true;
    }
    CHECK(done);
}

// s78n t03 / t09 (TACTICAL_COMBAT §5.4.4 items 1 - 2, MOVEMENT §3.7, FIGHTER_FLYING §7): squad_types - the Team type on
// LAND_TEAM_CONTAINER_LOCOMOTOR, troopers sized as Squad_Stormtrooper (half-extent 2.0 x 1.5 = 3.0), the container's
// MaxJiggleDistance 0.75. In a land battle each squad container is a mover of its own:
//  * t03: its members hold slots around it (MovementSystem::land_team_slots); a move ordered on the members moves the
//    container along its own straight path (open map) - the store position every reader takes is the mover's, never the
//    members' box centre; the members steer from the container's state at the start of the tick, so they trail their
//    slots by about one frame of the team speed (the container leads) and hold the formation; the container arrives and
//    the members settle within 4.0 of their slot points.
//  * t09: Bribe's E_T input (TacticalBattle::squad_joint_box) is the joint box of the members' slots +- 3.0 from the
//    container's point (0, 0) plus J = 0.75.
void test_land_squad_container() {
    auto d = make_data({.squad = true});
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d->types, js, cfg);
    galactic::GalacticSim* gs = host.start_galactic(d->rules, make_setup(*d, true));
    CHECK(gs != nullptr);
    if (!gs) return;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 3000;
    opt.battle.skip_human_units = true;  // the stand-in leaves the human's squads to this test's orders
    CampaignBattles battles(host, d->crules, *d->catalog,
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
    const objects::TypeIndex team_t = d->types.resolve_name("Team");
    CHECK(team_t != objects::kNone);
    namespace tc = alamo::tactical::combat;
    namespace mv = alamo::tactical::movement;
    bool invaded = false, done = false;
    int stage = 0;
    uint32_t order_frame = 0, settle_frame = 0;
    bool squad_engaged = false;  // cmb1 review: this squad's own land formation record had an auto block on top
    objects::ObjectId team_id = objects::kNoObjectId;
    std::vector<objects::ObjectId> members;
    std::vector<std::pair<mv::ObjectId, mv::V2>> slots;
    Vec3 start{}, goal{};
    bool collided = false;  // the container had a collision object during the move
    bool detoured = false, have_prev = false;  // it walked a Path Around detour (a record on top of its path)
    float max_step = 0.0f;
    mv::V2 prev_pos{};
    // s78n t20 item 6 (MOVEMENT 4.3.1): after the checks above, the squad is ordered onto another standing squad
    int onto = 0;  // 0 not started, 1 ordered, 2 arrived, 3 no second standing squad
    objects::ObjectId other_team = objects::kNoObjectId;
    mv::V2 other_pos{}, onto_goal{};
    float other_hx = 0.0f, other_hy = 0.0f, own_hx = 0.0f, own_hy = 0.0f;
    uint32_t onto_frame = 0, hold_run = 0, hold_max = 0;
    float off_line = 0.0f, off_path = 0.0f, max_lead = 0.0f, team_speed = 0.0f, late_along = 0.0f, settle_err = 0.0f;
    uint32_t store_mismatch = 0, moving_frames = 0, recover_frames = 0, box_mismatch = 0;
    float start_error = -1.0f, recovered_error = -1.0f;
    std::vector<float> along_ref;  // each member's along error 120 frames into the move
    bool settle_target = false;    // a member has a target when the team stopped (no recovery, §7.3 item 6)
    for (uint64_t t = 0; t < 8000 && !(done && onto >= 2); ++t) {
        host.tick_once();
        if (!invaded && host.modes().depth() == 1) {
            const std::vector<uint32_t> f = gs->fleets_at(1, 1);
            if (!f.empty() && !gs->fleets()[f[0]].moving) invaded = gs->invade(1, 1, {}) == commands::RejectReason::None;
        }
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm || b->frame() < 3) {
            if (done) break;  // the battle is over
            continue;
        }
        objects::ObjectStore& st = tm->primary();
        const tc::CombatSystem& cs = b->combat();
        const mv::MovementSystem& ms = b->movement();
        if (done) {
            // s78n t20 item 6: the destination check of the order moves the goal off the standing squad, so the mover
            // never waits in front of it (before: an early-arrival cut at best, a long Try Again Later hold at worst)
            if (onto == 0) {
                std::map<uint32_t, uint32_t> count;
                for (size_t i = 0; i < cs.unit_count(); ++i) {
                    const auto id = cs.unit_id_at(i);
                    if (cs.team(id) != 0 && cs.alive(id)) ++count[cs.team(id)];
                }
                for (const auto& [tid, n] : count) {
                    const auto cid = static_cast<objects::ObjectId>(tid);
                    const objects::ObjectHandle th2 = st.find(cid);
                    if (cid == team_id || n < 2 || !st.alive(th2) || !ms.has_unit(cid) || ms.view(cid).has_goal) continue;
                    // (the object test has no owner test: the human's own second squad when there is one, else any)
                    if (other_team == objects::kNoObjectId || (st.owner(th2) == 0 && st.owner(st.find(other_team)) != 0)) other_team = cid;
                }
                bool mine_alive = ms.has_unit(team_id);
                for (const auto id : members) mine_alive = mine_alive && cs.alive(id);
                if (other_team == objects::kNoObjectId || !mine_alive || !ms.team_joint_box(other_team, other_hx, other_hy) ||
                    !ms.team_joint_box(team_id, own_hx, own_hy)) {
                    onto = 3;
                    continue;
                }
                other_pos = ms.view(other_team).pos;
                CHECK(b->order_move(*tm, 0, members, other_pos.x, other_pos.y, host.random().synced()) == commands::RejectReason::None);
                onto_goal = ms.view(team_id).goal;
                onto_frame = b->frame();
                onto = 1;
                continue;
            }
            if (onto == 1) {
                bool held = false;
                for (const mv::CollisionObject& co : ms.collisions().list())
                    held = held || ((co.a == team_id && co.speed_a == 0.0f) || (co.b == team_id && co.speed_b == 0.0f));
                hold_run = held ? hold_run + 1 : 0;
                hold_max = std::max(hold_max, hold_run);
                if (!ms.has_unit(team_id) || !ms.has_unit(other_team)) onto = 3;  // (a squad died meanwhile)
                else if ((!ms.view(team_id).has_goal && b->frame() > onto_frame + 5) || b->frame() > onto_frame + 1500) onto = 2;
            }
            continue;
        }
        if (stage == 0) {  // a live team of the human player (0) with >= 2 members
            std::map<uint32_t, std::vector<objects::ObjectId>> teams;
            for (size_t i = 0; i < cs.unit_count(); ++i) {
                const auto id = cs.unit_id_at(i);
                if (cs.team(id) != 0 && cs.alive(id)) teams[cs.team(id)].push_back(id);
            }
            for (const auto& [tid, m] : teams) {
                const objects::ObjectHandle th = st.find(static_cast<objects::ObjectId>(tid));
                if (m.size() >= 2 && team_id == objects::kNoObjectId && st.alive(th) && st.owner(th) == 0) {
                    team_id = static_cast<objects::ObjectId>(tid);
                    members = m;
                }
            }
            CHECK(team_id != objects::kNoObjectId);
            if (team_id == objects::kNoObjectId) break;
            const objects::ObjectHandle th = st.find(team_id);
            CHECK(st.type(th) == team_t && ms.has_unit(team_id));
            slots = ms.land_team_slots(team_id);
            CHECK(slots.size() == members.size());
            for (size_t k = 0; k < slots.size() && k < members.size(); ++k) {
                mv::ObjectId c = -1;
                mv::V2 sl;
                CHECK(slots[k].first == members[k] && ms.team_slot(members[k], c, sl) && c == team_id && sl == slots[k].second);
            }
            // t09: the joint box of the slots +- 3.0 (from the container's point) + J 0.75
            float lx = 0.0f, hx = 0.0f, ly = 0.0f, hy = 0.0f;
            for (const auto& [id, sl] : slots) {
                lx = std::min(lx, sl.x - 3.0f);
                hx = std::max(hx, sl.x + 3.0f);
                ly = std::min(ly, sl.y - 3.0f);
                hy = std::max(hy, sl.y + 3.0f);
            }
            float ex = 0.0f, ey = 0.0f;
            CHECK(alamo::sim::TacticalBattleTestAccess::squad_joint_box(*b, st, team_id, ex, ey));
            const float wx = (hx - lx) * 0.5f + 0.75f, wy = (hy - ly) * 0.5f + 0.75f;
            CHECK(std::fabs(ex - wx) < 1e-4f && std::fabs(ey - wy) < 1e-4f && ex >= 3.75f && ey >= 3.75f);
            {  // s78n t18 review: the movement system's joint box (team_joint_box: the squad's collision footprint) is
               // the same box as the host's (squad_joint_slots: fog footprint, Bribe's E_T) while every member steers
                float mx = 0.0f, my = 0.0f;
                CHECK(ms.team_joint_box(team_id, mx, my) && std::fabs(mx - ex) < 1e-4f && std::fabs(my - ey) < 1e-4f);
            }
            float nx = 0.0f, ny = 0.0f;
            CHECK(!alamo::sim::TacticalBattleTestAccess::squad_joint_box(*b, st, members[0], nx, ny));  // a member is no squad container
            std::printf("  land squad: team %d, %zu members, slots", static_cast<int>(team_id), slots.size());
            for (const auto& [id, sl] : slots) std::printf(" (%.2f, %.2f)", static_cast<double>(sl.x), static_cast<double>(sl.y));
            std::printf("; joint box E_T %.3f x %.3f\n", static_cast<double>(ex), static_cast<double>(ey));
            stage = 3;
            continue;
        }
        bool all_alive = true;
        for (const auto id : members) all_alive = all_alive && cs.alive(id);
        if (!all_alive) {
            std::printf("  land squad: a member died in stage %d, skipped\n", stage);
            break;
        }
        const objects::ObjectHandle th = st.find(team_id);
        const mv::UnitView k = ms.view(team_id);
        const Vec3 p = st.position(th);
        if (p.x != k.pos.x || p.y != k.pos.y) ++store_mismatch;  // every reader takes the store position: the mover's
        const float c = std::cos(k.yaw * 0.017453292f), s = std::sin(k.yaw * 0.017453292f);
        // a member's live slot (the Rows layout re-lays at the move start and at waypoints)
        const auto live_slot = [&](size_t m) {
            mv::ObjectId lc = -1;
            mv::V2 sl = slots[m].second;
            CHECK(ms.team_slot(members[m], lc, sl) && lc == team_id);
            return sl;
        };
        // the members' largest distance from their slot points (container + R(yaw) (slot + jiggle))
        const auto slot_error = [&]() {
            float e = 0.0f;
            for (size_t m = 0; m < members.size(); ++m) {
                const mv::UnitView v = ms.view(members[m]);
                const mv::V2 off = live_slot(m) + v.jiggle;
                const float tx = k.pos.x + c * off.x - s * off.y, ty = k.pos.y + s * off.x + c * off.y;
                e = std::max(e, std::sqrt((v.pos.x - tx) * (v.pos.x - tx) + (v.pos.y - ty) * (v.pos.y - ty)));
            }
            return e;
        };
        if (stage == 3) {  // the drop placed the members off their slots: they recover to them while the team is idle
            if (start_error < 0.0f) start_error = slot_error();
            bool idle = !k.has_goal;
            for (const auto id : members) idle = idle && !ms.view(id).has_goal;
            if (!idle) {
                if (++recover_frames > 900) break;
                continue;
            }
            recovered_error = slot_error();
            // t03: a move on the members moves the container 300 ahead along its facing (no turn in place)
            start = p;
            const Vec3 f = st.facing(th);
            CHECK(b->order_move(*tm, 0, members, start.x + f.x * 300.0f, start.y + f.y * 300.0f, host.random().synced()) ==
                  commands::RejectReason::None);
            CHECK(ms.view(team_id).has_goal && ms.view(members[0]).has_goal && ms.view(members[0]).goal == ms.view(team_id).goal);
            goal = Vec3{ms.view(team_id).goal.x, ms.view(team_id).goal.y, start.z};
            order_frame = b->frame();
            stage = 1;
            continue;
        }
        if (stage == 1) {
            if (k.has_goal) {
                ++moving_frames;
                // the container walks its own planned path (never re-centred on its members): its distance from that path's
                // polyline, frame by frame (s78n t14 part B: the path itself may bend around another squad's container, so
                // the straight start -> goal line is only reported)
                const float gx = goal.x - start.x, gy = goal.y - start.y, gl = std::sqrt(gx * gx + gy * gy);
                off_line = std::max(off_line, std::fabs((p.x - start.x) * gy - (p.y - start.y) * gx) / gl);
                const std::span<const mv::V2> path = ms.land_path(team_id);
                float dmin = path.empty() || k.pushed ? 0.0f : 3.0e38f;
                for (size_t w = 0; w + 1 < path.size() && !k.pushed; ++w) {
                    const float ax = path[w].x, ay = path[w].y, bx = path[w + 1].x - ax, by = path[w + 1].y - ay;
                    const float l2 = bx * bx + by * by;
                    const float seg_t = l2 > 0.0f ? std::clamp(((k.pos.x - ax) * bx + (k.pos.y - ay) * by) / l2, 0.0f, 1.0f) : 0.0f;
                    const float ex = k.pos.x - (ax + seg_t * bx), ey = k.pos.y - (ay + seg_t * by);
                    dmin = std::min(dmin, std::sqrt(ex * ex + ey * ey));
                }
                if (path.size() == 1) dmin = std::sqrt((k.pos.x - path[0].x) * (k.pos.x - path[0].x) + (k.pos.y - path[0].y) * (k.pos.y - path[0].y));
                // s78n t18 (MOVEMENT 5.4.1 / 5.4.2): the container stays on its path through its collision objects too (no
                // LandTeamContainer code uses a collision vector; Repulsion / Repulse leave it at full speed on its path)
                {  // s78n t18 review: on the march too (the slots are re-laid at the move start and at waypoints)
                    float ex = 0.0f, ey = 0.0f, mx = 0.0f, my = 0.0f;
                    CHECK(alamo::sim::TacticalBattleTestAccess::squad_joint_box(*b, st, team_id, ex, ey) && ms.team_joint_box(team_id, mx, my));
                    if (std::fabs(mx - ex) > 1e-4f || std::fabs(my - ey) > 1e-4f) ++box_mismatch;
                }
                bool rec_now = false;
                for (const mv::CollisionObject& co : ms.collisions().list()) rec_now = rec_now || co.a == team_id || co.b == team_id;
                collided = collided || rec_now;
                // s78n t20 (MOVEMENT 1.5.1 item 5): a Path Around detour is a record on top of the path stack; when it
                // ends the container heads from the detour's last corner straight for its next ordered waypoint, so from
                // then on it is beside the ordered polyline by design - the distance is taken up to the first detour, and
                // the step length (no displacement in one step) on every frame
                detoured = detoured || (k.pushed && k.push_kind == 2);
                if (have_prev) max_step = std::max(max_step, std::sqrt((k.pos.x - prev_pos.x) * (k.pos.x - prev_pos.x) + (k.pos.y - prev_pos.y) * (k.pos.y - prev_pos.y)));
                prev_pos = k.pos;
                have_prev = true;
                if (!detoured) off_path = std::max(off_path, dmin);
                team_speed = std::max(team_speed, k.speed);
                for (size_t m = 0; m < members.size(); ++m) {
                    const mv::UnitView v = ms.view(members[m]);
                    const float along = live_slot(m).x - (c * (v.pos.x - k.pos.x) + s * (v.pos.y - k.pos.y));
                    max_lead = std::max(max_lead, along);  // > 0: the member is behind its slot (the container leads)
                    // s78n t14 (FIGHTER_FLYING §7 step 4, §7.3): a member's vmax is the team speed, so a lag from the
                    // move start (start delay, turning onto the heading - no turn to the team facing after a recovery)
                    // is kept, not made up; once on the heading the member holds it: the along error stops changing.
                    if (b->frame() == order_frame + 120) {
                        along_ref.resize(members.size());
                        along_ref[m] = along;
                    } else if (b->frame() > order_frame + 120 && m < along_ref.size() && !collided) {
                        // (once the container has a collision object its members side-step - the vector 0x509810 -
                        // and their along errors move with that; measured only before the first object)
                        late_along = std::max(late_along, std::fabs(along - along_ref[m]));
                    }
                }
            } else if (b->frame() > order_frame + 5) {
                CHECK(k.arrived);
                stage = 2;
                settle_frame = b->frame();
            }
            continue;
        }
        for (const auto& lr : b->land_formations())
            if (lr.mover == team_id && lr.pushed() != objects::kNoObjectId) squad_engaged = true;
        if (b->frame() < settle_frame + 120) continue;  // members recover to their slots once the team stopped
        settle_err = slot_error();
        // cmb1 t01 (BKR1 Q2 [H]): an arrived squad with a target the land Auto_Engage takes (an auto attack block) moves on
        const bool engaged = squad_engaged;
        for (const auto id : members) {
            CHECK(engaged || !ms.view(id).has_goal);
            settle_target = settle_target || cs.current_target(id) != tc::kNoObject;
        }
        done = true;
    }
    CHECK(done);
    std::printf("  land squad: dropped up to %.2f off their slots, recovered to %.2f in %u frames\n", static_cast<double>(start_error),
                static_cast<double>(recovered_error), recover_frames);
    std::printf("  land squad: moving %u frames, off its line <= %.3f, off its path <= %.3f (collision object %d), members up to %.2f behind their slots at the team speed %.3f, "
                "along error change after 2 s <= %.2f, settled within %.2f (target %d); store = mover %d\n",
                moving_frames, static_cast<double>(off_line), static_cast<double>(off_path), collided ? 1 : 0,
                static_cast<double>(max_lead),
                static_cast<double>(team_speed),
                static_cast<double>(late_along), static_cast<double>(settle_err), settle_target ? 1 : 0, store_mismatch == 0 ? 1 : 0);
    if (!done) return;
    CHECK(store_mismatch == 0);
    CHECK(start_error > 4.0f && recovered_error >= 0.0f && recovered_error <= 4.0f);  // idle recovery (> 4.0 from the slot)
    // the container walks its own planned path (never re-centred on its members) and stays on it through its
    // collision objects: no nudge off the path, no repath against infantry (before t18 a MovingVsMoving object with another
    // squad's container side-stepped it up to about 16 off the path). Against a standing vehicle it walks a
    // Path Around detour (the record on top of its path stack) and then resumes toward its next ordered waypoint; it
    // never moves farther in one step than its team speed.
    CHECK(moving_frames > 60 && off_path < 0.5f);
    CHECK(max_step <= team_speed + 1e-3f);
    std::printf("  land squad: Path Around detour %d, largest step %.3f\n", detoured ? 1 : 0, static_cast<double>(max_step));
    // s78n t20 item 6: ordered onto a standing squad - the goal is off its footprint (the two joint boxes, each
    // + BetweenFormationSpacing on the mover's side, do not overlap at the goal; s78n t20 F5: the accepted centre, no
    // cell snap), the squad arrives, and no collision record ever holds it for 30 frames
    if (onto == 2 && battles.battle() != nullptr && battles.battle()->movement().has_unit(team_id)) {
        const mv::UnitView k2 = battles.battle()->movement().view(team_id);
        const float gx = std::fabs(onto_goal.x - other_pos.x), gy = std::fabs(onto_goal.y - other_pos.y);
        std::printf("  land squad: ordered onto squad %d at (%.0f, %.0f) - goal (%.0f, %.0f), arrived %d, longest collision hold %u frames\n",
                    static_cast<int>(other_team), static_cast<double>(other_pos.x), static_cast<double>(other_pos.y),
                    static_cast<double>(onto_goal.x), static_cast<double>(onto_goal.y), k2.arrived ? 1 : 0, hold_max);
        CHECK(gx > own_hx + other_hx + 5.0f || gy > own_hy + other_hy + 5.0f);
        CHECK(k2.arrived && hold_max < 30);
    } else {
        std::printf("  land squad: ordered onto a standing squad - not run (state %d: no second standing squad, or one died)\n", onto);
    }
    CHECK(box_mismatch == 0);  // s78n t18 review: squad_joint_slots and team_joint_box agreed on every moving frame
    CHECK(max_lead > 1.0f);   // the container leads (its members steer from its start-of-tick state)
    CHECK(along_ref.size() == members.size() && late_along < 4.0f);  // and the members hold the formation
    CHECK(settle_target || settle_err <= 4.0f);  // they recover to their slots only while the team has no target
}

// s78n review (TACTICAL_COMBAT §5.4.4 item 2, L1_S4_REMAINING §3.5): a land squad garrisons in a garrison vehicle and
// leaves it again (squad_types(true): S10_Walker, GARRISON_UNIT troopers). The garrison entry parks each member's team
// place (MovementSystem::park_team_member); the walker then drives off with the squad inside; the leave steers every
// member to its old slot again (rejoin_land_team): the slots it had when it went in, the container's store position = its
// mover's (team targeting P_U). An order on one member then moves the whole squad, which settles on its slots.
// s78n t14 (FIGHTER_FLYING §7.4): when the last member is in, the container is at the walker's position (and rides with
// it: it is teleported to the host centre at the leave); the squad leaves as one - the container at the host centre E,
// every member at E + its offset, then the container walks out to the garrison's exit point X (Move_To, flag 0x20).
void test_land_squad_garrison() {
    auto d = make_data({.squad_garrison = true});
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d->types, js, cfg);
    galactic::GalacticSetup setup = make_setup(*d, true);
    const uint32_t walker_co = type_of(*d, "S10_Walker_Co"), walker_t = type_of(*d, "S10_Walker");
    CHECK(walker_co < d->types.size() && walker_t < d->types.size());
    setup.forces.push_back({0, 1, walker_co});  // the Empire's defenders + the walker
    galactic::GalacticSim* gs = host.start_galactic(d->rules, setup);
    CHECK(gs != nullptr);
    if (!gs) return;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 5000;
    opt.battle.skip_human_units = true;  // the stand-in leaves the human's units to this test's orders
    CampaignBattles battles(host, d->crules, *d->catalog,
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
    namespace tc = alamo::tactical::combat;
    namespace mv = alamo::tactical::movement;
    bool invaded = false, done = false;
    int stage = 0;
    uint32_t stage_frame = 0;
    objects::ObjectId team_id = objects::kNoObjectId, walker = objects::kNoObjectId;
    std::vector<objects::ObjectId> members;
    std::vector<std::pair<mv::ObjectId, mv::V2>> slots;
    float box_x = 0.0f, box_y = 0.0f, exit_gap = -1.0f, walked = 0.0f, settle_err = -1.0f, in_gap = -1.0f, off_err = -1.0f;
    float out_gap = -1.0f;
    bool settle_target = false;  // a member has a target when the squad stopped (no recovery, §7.3 item 6)
    bool inside_ok = false, rejoined = false, ordered = false, store_ok = true, teleported = false, walking_out = false;
    bool tele_members = false;  // the container's teleport moved its members with it
    uint32_t partial_frames = 0;  // frames with the squad partly inside its host
    std::vector<std::pair<mv::ObjectId, mv::V2>> in_slots;  // each member's slot when it went in (team_slot)
    std::vector<mv::V2> in_off;                            // and its offset from the container (parked_offset)
    Vec3 exit_x{};
    Vec3 walker_at{}, tele_to{};
    for (uint64_t t = 0; t < 12000 && !done; ++t) {
        host.tick_once();
        if (!invaded && host.modes().depth() == 1) {
            const std::vector<uint32_t> f = gs->fleets_at(1, 1);
            if (!f.empty() && !gs->fleets()[f[0]].moving) invaded = gs->invade(1, 1, {}) == commands::RejectReason::None;
        }
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm || b->frame() < 3) {
            if (stage > 0) break;  // the battle ended
            continue;
        }
        objects::ObjectStore& st = tm->primary();
        const tc::CombatSystem& cs = b->combat();
        const mv::MovementSystem& ms = b->movement();
        if (stage == 0) {  // the human's squad and walker
            std::map<uint32_t, std::vector<objects::ObjectId>> teams;
            for (size_t i = 0; i < cs.unit_count(); ++i) {
                const auto id = cs.unit_id_at(i);
                if (!cs.alive(id)) continue;
                if (cs.team(id) != 0) teams[cs.team(id)].push_back(id);
                if (st.type(st.find(id)) == walker_t) walker = id;
            }
            for (const auto& [tid, m] : teams) {
                const objects::ObjectHandle th = st.find(static_cast<objects::ObjectId>(tid));
                if (m.size() >= 2 && team_id == objects::kNoObjectId && st.alive(th) && st.owner(th) == 0) {
                    team_id = static_cast<objects::ObjectId>(tid);
                    members = m;
                }
            }
            CHECK(team_id != objects::kNoObjectId && walker != objects::kNoObjectId);
            if (team_id == objects::kNoObjectId || walker == objects::kNoObjectId) break;
            CHECK(ms.is_land_team_container(team_id) && cs.owner(walker) == 0);
            slots = ms.land_team_slots(team_id);
            CHECK(slots.size() == members.size());
            CHECK(alamo::sim::TacticalBattleTestAccess::squad_joint_box(*b, st, team_id, box_x, box_y) && box_x > 0.0f && box_y > 0.0f);
            {  // s78n t18 review: the movement system's joint box agrees
                float mx = 0.0f, my = 0.0f;
                CHECK(ms.team_joint_box(team_id, mx, my) && std::fabs(mx - box_x) < 1e-4f && std::fabs(my - box_y) < 1e-4f);
            }
            CHECK(b->order_garrison(*tm, 0, members, walker, host.random().synced()) == commands::RejectReason::None);
            stage = 1;
            stage_frame = b->frame();
            continue;
        }
        bool all_alive = cs.alive(walker);
        for (const auto id : members) all_alive = all_alive && cs.alive(id);
        CHECK(all_alive);
        if (!all_alive) break;
        const objects::ObjectHandle th = st.find(team_id);
        const mv::UnitView k = ms.view(team_id);
        if (st.position(th).x != k.pos.x || st.position(th).y != k.pos.y) store_ok = false;  // P_U = the mover's position
        if (stage == 1) {  // every member inside the walker
            bool inside = true;
            for (const auto id : members) {
                mv::ObjectId c = -1;
                mv::V2 sl;
                if (ms.team_slot(id, c, sl)) {  // still outside: remember its slot (the one it parks with)
                    if (in_slots.size() < members.size()) in_slots.assign(members.size(), {});
                    for (size_t m = 0; m < members.size(); ++m)
                        if (members[m] == id) in_slots[m] = {id, sl};
                }
                inside = inside && b->garrison_holder_of(id) == walker;
            }
            {  // s78n t18 (FIGHTER_FLYING 7.4): the squad garrisons as one - never some members inside and some outside
                size_t in = 0;
                for (const auto id : members) in += b->garrison_holder_of(id) == walker ? 1u : 0u;
                if (in != 0 && in != members.size()) ++partial_frames;
            }
            if (!inside) {
                if (b->frame() > stage_frame + 1500) break;
                continue;
            }
            {  // the container went in with the last member: at the walker's position
                const Vec3 hp = st.position(st.find(walker));
                in_gap = std::sqrt((k.pos.x - hp.x) * (k.pos.x - hp.x) + (k.pos.y - hp.y) * (k.pos.y - hp.y));
                in_off.clear();
                for (const auto id : members) {
                    mv::V2 o;
                    CHECK(ms.parked_offset(id, o));
                    in_off.push_back(o);
                }
            }
            inside_ok = ms.has_unit(team_id);
            for (const auto id : members) inside_ok = inside_ok && !ms.has_unit(id) && ms.team_member_parked(id);
            float ex = -1.0f, ey = -1.0f;
            inside_ok = inside_ok && ms.land_team(team_id).empty() && alamo::sim::TacticalBattleTestAccess::squad_joint_box(*b, st, team_id, ex, ey) && ex == 0.0f && ey == 0.0f;
            {  // s78n t18 review: the absent members stay TEAM entries of the movement system - its box is the one they
               // went in with - and the container is hidden from the entry on (no wait for the next tick's feed)
                float mx = 0.0f, my = 0.0f;
                mv::ObjectId gh = -1;
                bool hidden = false;
                inside_ok = inside_ok && ms.team_joint_box(team_id, mx, my) && std::fabs(mx - box_x) < 1e-4f &&
                            std::fabs(my - box_y) < 1e-4f && ms.team_entries(team_id).size() == members.size() &&
                            ms.pair_gate(team_id, gh, hidden) && hidden && gh == walker;
            }
            // the walker drives 300 off with the squad inside
            const Vec3 wp = st.position(st.find(walker));
            walker_at = wp;
            const objects::ObjectId w1[] = {walker};
            CHECK(b->order_move(*tm, 0, w1, wp.x + 300.0f, wp.y, host.random().synced()) == commands::RejectReason::None);
            stage = 2;
            stage_frame = b->frame();
            continue;
        }
        if (stage == 2) {  // the walker stops; the squad leaves
            if (ms.view(walker).has_goal && b->frame() < stage_frame + 900) continue;
            const Vec3 wp = st.position(st.find(walker));
            walked = std::sqrt((wp.x - walker_at.x) * (wp.x - walker_at.x) + (wp.y - walker_at.y) * (wp.y - walker_at.y));
            const objects::ObjectId one_m[] = {members.front()};  // one member's leave takes the whole squad out
            CHECK(b->order_leave_garrison(*tm, 0, one_m) == commands::RejectReason::None);
            // the presentation feed of units leaving a garrison (SFXEvent_Bunker_Vacated reads it) keeps an exit
            // ordered between ticks for the next tick's readers.
            CHECK(!b->records().story_vacated().empty() && b->records().story_vacated().back().holder == walker);
            exit_x = b->garrison().exit_point(walker, wp, st.facing(st.find(walker)));
            rejoined = in_slots.size() == members.size();
            const mv::V2 kp = ms.view(team_id).pos;
            off_err = 0.0f;
            for (size_t m = 0; m < members.size(); ++m) {
                mv::ObjectId c = -1;
                mv::V2 sl;
                rejoined = rejoined && ms.has_unit(members[m]) && b->garrison_holder_of(members[m]) == objects::kNoObjectId &&
                           ms.team_slot(members[m], c, sl) && c == team_id && sl == in_slots[m].second &&
                           !ms.team_member_parked(members[m]);
                if (m < in_off.size()) {  // every member at E + its offset
                    const mv::V2 p = ms.view(members[m]).pos;
                    off_err = std::max(off_err, std::fabs(p.x - (kp.x + in_off[m].x)) + std::fabs(p.y - (kp.y + in_off[m].y)));
                }
            }
            float ex = 0.0f, ey = 0.0f;
            CHECK(alamo::sim::TacticalBattleTestAccess::squad_joint_box(*b, st, team_id, ex, ey) && ex > 0.0f && ey > 0.0f);
            {  // s78n t18 review: out again, every member steers: the two boxes agree (inside, the host's box is empty -
               // it reads the live steering members - while the movement system keeps the absent members' entries)
                float mx = 0.0f, my = 0.0f;
                CHECK(ms.team_joint_box(team_id, mx, my) && std::fabs(mx - ex) < 1e-4f && std::fabs(my - ey) < 1e-4f);
            }
            exit_gap = std::sqrt((kp.x - wp.x) * (kp.x - wp.x) + (kp.y - wp.y) * (kp.y - wp.y));
            walking_out = ms.view(team_id).has_goal;
            stage = 3;
            stage_frame = b->frame();
            continue;
        }
        if (stage == 3) {  // the container walks out to X; then an order on one member moves the squad
            if (k.has_goal && b->frame() < stage_frame + 600) continue;
            out_gap = std::sqrt((k.pos.x - exit_x.x) * (k.pos.x - exit_x.x) + (k.pos.y - exit_x.y) * (k.pos.y - exit_x.y));
            const Vec3 p = st.position(th);
            const objects::ObjectId one[] = {members.back()};
            CHECK(b->order_move(*tm, 0, one, p.x - 200.0f, p.y + 100.0f, host.random().synced()) == commands::RejectReason::None);
            ordered = ms.view(team_id).has_goal;
            for (const auto id : members) ordered = ordered && ms.view(id).has_goal && ms.view(id).goal == ms.view(team_id).goal;
            stage = 4;
            stage_frame = b->frame();
            continue;
        }
        if (stage == 4) {
            if (k.has_goal && b->frame() < stage_frame + 1200) continue;
            CHECK(k.arrived);
            stage = 5;
            stage_frame = b->frame();
            continue;
        }
        if (stage == 5) {
            if (b->frame() < stage_frame + 150) continue;  // the members settle on their slots
            const float c = std::cos(k.yaw * 0.017453292f), s = std::sin(k.yaw * 0.017453292f);
            settle_err = 0.0f;
            for (size_t m = 0; m < members.size(); ++m) {
                const mv::UnitView v = ms.view(members[m]);
                mv::ObjectId mc = -1;
                mv::V2 sl;
                CHECK(ms.team_slot(members[m], mc, sl));  // the live slot (re-laid at the move start)
                const mv::V2 off = sl + v.jiggle;
                const float tx = k.pos.x + c * off.x - s * off.y, ty = k.pos.y + s * off.x + c * off.y;
                settle_err = std::max(settle_err, std::sqrt((v.pos.x - tx) * (v.pos.x - tx) + (v.pos.y - ty) * (v.pos.y - ty)));
            }
            for (const auto id : members) {
                CHECK(cs.team(id) == static_cast<uint32_t>(team_id));  // team targeting: still its team
                settle_target = settle_target || cs.current_target(id) != tc::kNoObject;
            }
            // s78n review (§5.4.4 item 2.4): a teleport of the container moves its mover (before, the store moved and
            // commit() wrote the old position back); the members then recover to their slots there
            const Vec3 p = st.position(th);
            tele_to = Vec3{p.x + 60.0f, p.y + 40.0f, p.z};
            std::vector<mv::V2> off0;
            for (const auto id : members) off0.push_back(ms.view(id).pos - k.pos);
            CHECK(b->teleport(*tm, team_id, tele_to, st.facing(th)));
            // s78n t18 (FIGHTER_FLYING 7.4, 0x3abb80): every member at the new place + its old offset, store = mover
            tele_members = true;
            for (size_t m = 0; m < members.size(); ++m) {
                const mv::UnitView v = ms.view(members[m]);
                const Vec3 sp = st.position(st.find(members[m]));
                tele_members = tele_members && std::fabs(v.pos.x - (tele_to.x + off0[m].x)) < 1e-3f &&
                               std::fabs(v.pos.y - (tele_to.y + off0[m].y)) < 1e-3f && sp.x == v.pos.x && sp.y == v.pos.y &&
                               v.speed == 0.0f;
            }
            stage = 6;
            stage_frame = b->frame();
            continue;
        }
        if (b->frame() < stage_frame + 2) continue;
        const Vec3 p = st.position(th);
        // the members went with the container (each at its offset), so the squad stands as it stood
        teleported = k.pos.x == tele_to.x && k.pos.y == tele_to.y && p.x == tele_to.x && p.y == tele_to.y && tele_members;
        done = true;
    }
    std::printf("  land squad garrison: stage %d, %zu members inside %d, walker drove %.1f, rejoined %d, container %.1f from the "
                "walker, squad order %d, settled within %.2f (target %d), store = mover %d\n",
                stage, members.size(), inside_ok ? 1 : 0, static_cast<double>(walked), rejoined ? 1 : 0, static_cast<double>(exit_gap),
                ordered ? 1 : 0, static_cast<double>(settle_err), settle_target ? 1 : 0, store_ok ? 1 : 0);
    std::printf("  land squad garrison: container teleport moves its mover %d\n", teleported ? 1 : 0);
    std::printf("  land squad garrison (s78n t14): container in %.2f from the walker, members out at E + offset within %.3f, "
                "walking out %d, ended %.2f from the exit point\n",
                static_cast<double>(in_gap), static_cast<double>(off_err), walking_out ? 1 : 0, static_cast<double>(out_gap));
    CHECK(in_gap >= 0.0f && in_gap < 0.01f && off_err >= 0.0f && off_err < 0.01f && walking_out && out_gap >= 0.0f && out_gap < 2.0f);
    CHECK(done);
    if (!done) return;
    CHECK(inside_ok && walked > 100.0f && rejoined && ordered && store_ok);
    CHECK(partial_frames == 0);
    CHECK(exit_gap >= 0.0f && exit_gap < 80.0f);  // the container came out with its squad, not left at the old approach point
    CHECK(settle_target || settle_err <= 4.0f);  // no recovery while the team has a target
    CHECK(teleported);
}

// s78k t04 (TACTICAL_COMBAT §3.5 "Convert and its team rule" steps 3-5): a converting blaster (convert_types) turns
// enemy team members in a land battle. CombatSystem converts the victim's whole team (combat owner, one
// UnitEffect::Converted each); the host follows each event (store owner) and its TEAM container - the store owner and the
// container record (TacticalBattle::container_owner). At every tick end each live team has one owner: its members (combat
// and store), its container object and its container record. At least one team must change owner.
void test_team_convert() {
    auto d = make_data({.convert = true});
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d->types, js, cfg);
    galactic::GalacticSim* gs = host.start_galactic(d->rules, make_setup(*d, true));
    CHECK(gs != nullptr);
    if (!gs) return;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 3000;
    CampaignBattles battles(host, d->crules, *d->catalog,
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
    namespace tc = alamo::tactical::combat;
    bool invaded = false;
    uint32_t ticks = 0, team_converts = 0, member_converts = 0, mismatches = 0;
    std::map<uint32_t, int32_t> team_owner;           // last seen container owner per team
    std::map<objects::ObjectId, int32_t> unit_owner;  // last seen owner per team member
    for (uint64_t t = 0; t < 6000; ++t) {
        host.tick_once();
        if (!invaded && host.modes().depth() == 1) {
            const std::vector<uint32_t> f = gs->fleets_at(1, 1);
            if (!f.empty() && !gs->fleets()[f[0]].moving) invaded = gs->invade(1, 1, {}) == commands::RejectReason::None;
        }
        const TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm) continue;
        ++ticks;
        const objects::ObjectStore& st = tm->primary();
        const tc::CombatSystem& cs = b->combat();
        std::map<uint32_t, std::vector<objects::ObjectId>> teams;
        for (size_t i = 0; i < cs.unit_count(); ++i) {
            const auto id = cs.unit_id_at(i);
            if (cs.team(id) != 0 && cs.alive(id)) teams[cs.team(id)].push_back(id);
        }
        for (const auto& [tid, m] : teams) {
            const auto cid = static_cast<objects::ObjectId>(tid);
            const objects::ObjectHandle ch = st.find(cid);
            if (!st.alive(ch)) continue;
            const int32_t o = cs.owner(m.front());
            bool same = st.owner(ch) == o && b->container_owner(cid) == o;
            for (const auto id : m) {
                same = same && cs.owner(id) == o && st.owner(st.find(id)) == o;
                const auto [it, fresh] = unit_owner.emplace(id, o);
                if (!fresh && it->second != o) {
                    ++member_converts;
                    it->second = o;
                }
            }
            if (!same && mismatches++ < 3)
                std::printf("  team convert: frame %u team %u owner %d: container store %d record %d\n", b->frame(), tid, o,
                            st.owner(ch), b->container_owner(cid));
            const auto [it, fresh] = team_owner.emplace(tid, st.owner(ch));
            if (!fresh && it->second != st.owner(ch)) {
                ++team_converts;
                it->second = st.owner(ch);
            }
        }
    }
    std::printf("  team convert: %u battle ticks, %zu teams, %u container owner changes, %u member owner changes, %u mismatches\n",
                ticks, team_owner.size(), team_converts, member_converts, mismatches);
    CHECK(ticks > 0 && !team_owner.empty());
    CHECK(team_converts > 0);
    CHECK(mismatches == 0);
}

// s78l t04 (TACTICAL_COMBAT §3.5 "Convert and its team rule" step 4, 0x38e5a0; ABILITIES_HARDPOINTS Hack / Tactical_Bribe):
// Hack and Tactical_Bribe change the target's owner through Change_Owner, which propagates through the team by itself (a
// member -> its TEAM container -> every member in list order), so the container and ALL its members change owner,
// whatever their position. The Empire's slicer (hack_types) hacks / bribes one member of an Underworld team: afterwards the
// container (store owner and record) and every live member (store and combat) belong to the Empire, every other team keeps
// its owner, and at every later tick end each team has one owner. Hack changes the owner at its animation end (60 frames
// without a clip), Tactical_Bribe at once.
void test_team_hack_bribe(bool bribe) {
    auto d = make_data({.hack = true});
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d->types, js, cfg);
    galactic::GalacticSetup setup = make_setup(*d, true);
    const uint32_t slicer_co = type_of(*d, "S10_Slicer_Co"), slicer_t = type_of(*d, "S10_Slicer");
    CHECK(slicer_co < d->types.size() && slicer_t < d->types.size());
    setup.forces.push_back({0, 1, slicer_co});  // the Empire's defenders: S10_Squad + the slicer
    if (!setup.players.empty()) setup.players[0].credits = 5000.0f;  // the bribing Empire pays the cost
    galactic::GalacticSim* gs = host.start_galactic(d->rules, setup);
    CHECK(gs != nullptr);
    if (!gs) return;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 3000;
    CampaignBattles battles(host, d->crules, *d->catalog,
                            [](const std::string& name, terrain::MapData& m) {
                                if (name != "S10_Land_B") return false;
                                m = land_map();
                                return true;
                            },
                            opt);
    CHECK(battles.attach(nullptr));
    float credits_at_order = -1.0f, credits_at_change = -1.0f;
    std::vector<objects::ObjectHandle> up;
    for (objects::ObjectHandle h : gs->planets()[2].surface)
        if (gs->store().owner(h) == 1) up.push_back(h);
    CHECK(gs->launch_units(1, 2, up) == commands::RejectReason::None);
    const std::vector<uint32_t> uf = gs->fleets_at(2, 1);
    if (!uf.empty()) CHECK(gs->move_fleet(1, uf[0], 1) == commands::RejectReason::None);
    namespace tc = alamo::tactical::combat;
    const uint8_t kind = tactical::abilities::ability_type_from_name(bribe ? "TACTICAL_BRIBE" : "TARGETED_HACK");
    auto teams_now = [](const tc::CombatSystem& cs) {
        std::map<uint32_t, std::vector<objects::ObjectId>> out;
        for (size_t i = 0; i < cs.unit_count(); ++i) {
            const auto id = cs.unit_id_at(i);
            if (cs.team(id) != 0 && cs.alive(id)) out[cs.team(id)].push_back(id);
        }
        return out;
    };
    bool invaded = false, ordered = false, changed = false;
    int stage = 0;
    uint32_t order_frame = 0, change_frame = 0, after = 0, mismatches = 0;
    objects::ObjectId slicer = objects::kNoObjectId, victim = objects::kNoObjectId, team_id = objects::kNoObjectId;
    std::vector<objects::ObjectId> members;
    std::vector<std::pair<objects::ObjectId, int32_t>> others;  // every other team member and its owner at the order
    for (uint64_t t = 0; t < 6000 && stage < 3; ++t) {
        host.tick_once();
        if (!invaded && host.modes().depth() == 1) {
            const std::vector<uint32_t> f = gs->fleets_at(1, 1);
            if (!f.empty() && !gs->fleets()[f[0]].moving) invaded = gs->invade(1, 1, {}) == commands::RejectReason::None;
        }
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm || b->frame() < 3) {
            if (stage > 0) break;  // the battle ended
            continue;
        }
        objects::ObjectStore& st = tm->primary();
        const tc::CombatSystem& cs = b->combat();
        if (stage == 0) {  // the slicer and an Underworld team of >= 2 live members (its lowest-id member is the target)
            for (size_t i = 0; i < cs.unit_count() && slicer == objects::kNoObjectId; ++i) {
                const auto id = cs.unit_id_at(i);
                const objects::ObjectHandle h = st.find(id);
                if (cs.alive(id) && st.alive(h) && st.type(h) == slicer_t) slicer = id;
            }
            for (const auto& [tid, m] : teams_now(cs))
                if (team_id == objects::kNoObjectId && m.size() >= 2 && cs.owner(m.front()) == 1) {
                    team_id = static_cast<objects::ObjectId>(tid);
                    members = m;
                }
            CHECK(slicer != objects::kNoObjectId && team_id != objects::kNoObjectId);
            if (slicer == objects::kNoObjectId || team_id == objects::kNoObjectId) break;
            CHECK(alamo::sim::TacticalBattleTestAccess::abilities(*b).has_ability(slicer, kind));
            victim = members.front();
            CHECK(st.owner(st.find(team_id)) == 1 && b->container_owner(team_id) == 1);
            for (const auto& [tid, m] : teams_now(cs))
                if (static_cast<objects::ObjectId>(tid) != team_id)
                    for (const auto id : m) others.emplace_back(id, cs.owner(id));
            const objects::ObjectId users[] = {slicer};
            ordered = alamo::sim::TacticalBattleTestAccess::abilities(*b).targeted_ability(users, kind, victim, -1, b->frame()) == 1u;
            CHECK(ordered);
            if (!ordered) break;
            order_frame = b->frame();
            credits_at_order = gs->credits(0);
            stage = 1;
            continue;
        }
        if (stage == 1) {  // wait for the owner change (Bribe: the order's own pass; Hack: the 60-frame animation end)
            if (!cs.alive(victim)) {
                std::printf("  team %s: the victim died before the owner change\n", bribe ? "bribe" : "hack");
                break;
            }
            if (cs.owner(victim) != 0) {
                if (b->frame() >= order_frame + 200u) break;
                continue;
            }
            changed = true;
            change_frame = b->frame();
            credits_at_change = gs->credits(0);
            CHECK(b->unit_bribed(victim) == bribe && b->unit_hud_status(victim).bribed == bribe);
            // The container (store + record) and every live member (store + combat), whatever their distance.
            CHECK(st.owner(st.find(team_id)) == 0 && b->container_owner(team_id) == 0);
            for (const auto id : members)
                if (cs.alive(id)) CHECK(st.owner(st.find(id)) == 0 && cs.owner(id) == 0);
            // No other team / unit changed.
            for (const auto& [id, o] : others)
                if (cs.alive(id)) CHECK(cs.owner(id) == o && st.owner(st.find(id)) == o);
            stage = 2;
            continue;
        }
        // stage 2: every team keeps one owner on each later tick end (30 ticks)
        for (const auto& [tid, m] : teams_now(cs)) {
            const auto cid = static_cast<objects::ObjectId>(tid);
            const objects::ObjectHandle ch = st.find(cid);
            if (!st.alive(ch)) continue;
            const int32_t o = cs.owner(m.front());
            bool same = st.owner(ch) == o && b->container_owner(cid) == o;
            for (const auto id : m) same = same && cs.owner(id) == o && st.owner(st.find(id)) == o;
            if (!same) ++mismatches;
        }
        if (++after >= 30) stage = 3;
    }
    std::printf("  team %s: slicer %d -> member %d of team %d (%zu members): owner change %d at frame +%u, %u mismatches later\n",
                bribe ? "bribe" : "hack", static_cast<int>(slicer), static_cast<int>(victim), static_cast<int>(team_id), members.size(),
                changed ? 1 : 0, change_frame - order_frame, mismatches);
    CHECK(ordered && changed && stage == 3 && mismatches == 0);
    if (bribe) CHECK(change_frame <= order_frame + 2u);  // Tactical_Bribe changes the owner at once (no animation wait)
    else CHECK(change_frame >= order_frame + 60u);       // Hack: at the end of its animation [port: 60 frames without a clip]
    // the bribe was paid from the Empire's credits (Tactical_Bribe_Cost x modifier); the hack costs nothing.
    std::printf("  team %s: credits %.1f at the order, %.1f at the owner change\n", bribe ? "bribe" : "hack",
                static_cast<double>(credits_at_order), static_cast<double>(credits_at_change));
    if (bribe) CHECK(credits_at_order > 0.0f && credits_at_change < credits_at_order);
    else CHECK(credits_at_change == credits_at_order);
}

// s78n t05 (HERO_CLASH §8.1 / §8.2): the Underworld's vehicle thief steals the Empire's speeder. The capture variant is
// spawned with the speeder's owner, then the boarding changes its owner to the thief's (store, combat, abilities), sets
// the permanent stolen-vehicle flag and the incognito flag, and the thief is inside it. While incognito no unit
// auto-acquires the variant; the stolen flag survives a later owner change.
// s78n t10 (TACTICAL_COMBAT §5.4.6 item 1, 0x371be0): a type without a land model has half extents (0, 0) unless BOTH
// Custom_Hard extents are set - one custom alone gives nothing (before: that axis x Scale_Factor); both need no model.
void test_drop_extents_no_model() {
    auto d = make_data({.hack = true});
    const uint32_t one = type_of(*d, "S10_OneExtent"), both = type_of(*d, "S10_Speeder");
    CHECK(one < d->types.size() && both < d->types.size());
    if (one >= d->types.size() || both >= d->types.size()) return;
    CHECK(d->types.get_float(one, "Custom_Hard_XExtent") == 12.0f && d->types.get_float(one, "Custom_Hard_YExtent") == 0.0f);
    for (const BattleCatalog* cat : {static_cast<const BattleCatalog*>(d->catalog.get()), static_cast<const BattleCatalog*>(nullptr)}) {
        float hx = -1.0f, hy = -1.0f;
        drop_half_extents(d->types, cat, one, hx, hy);
        CHECK(hx == 0.0f && hy == 0.0f);
        drop_deployed_extents(d->types, cat, one, hx, hy);
        CHECK(hx == 0.0f && hy == 0.0f);
        drop_half_extents(d->types, cat, both, hx, hy);
        CHECK(hx == 10.0f && hy == 10.0f);
        type_half_extents(d->types, cat, one, true, hx, hy);  // the same rule with the space model
        CHECK(hx == 0.0f && hy == 0.0f);
        type_half_extents(d->types, cat, both, true, hx, hy);
        CHECK(hx == 10.0f && hy == 10.0f);
    }
}

// s78n t12 (HERO_CLASH §8.4.3): `variant` 0 = the speeder has a Vehicle_Thief_Inside_Clone (the clone is spawned, the
// speeder killed in the host pass, the clone boarded); 1 = no clone type (S10_Speeder_Plain: the ORIGINAL is boarded - the
// same object id lives on with the thief's owner, the stolen / incognito flags and the thief inside; no spawn, no kill; it
// becomes a garrison holder on demand); 2 = no clone type and unit ability EJECT_VEHICLE_THIEF (S10_Speeder_Eject: as 1,
// and ability 46 is turned on - only an object that has it gets it).
void test_vehicle_thief(int variant) {
    auto d = make_data({.hack = true});
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d->types, js, cfg);
    galactic::GalacticSetup setup = make_setup(*d, true);
    const uint32_t thief_co = type_of(*d, "S10_Thief_Co"), thief_t = type_of(*d, "S10_Thief");
    const char* const speeder_name = variant == 0 ? "S10_Speeder" : variant == 1 ? "S10_Speeder_Plain" : "S10_Speeder_Eject";
    const uint32_t speeder_co = type_of(*d, (std::string(speeder_name) + "_Co").c_str()), speeder_t = type_of(*d, speeder_name),
                   stolen_t = type_of(*d, "S10_Speeder_Stolen");
    CHECK(thief_co < d->types.size() && speeder_co < d->types.size() && stolen_t < d->types.size());
    setup.forces.push_back({0, 1, speeder_co});  // the Empire's defenders + the speeder
    // the Underworld's invaders, the thief first (an invader's later companies may wait in reserve)
    setup.forces.insert(setup.forces.begin(), {1, 2, thief_co});
    galactic::GalacticSim* gs = host.start_galactic(d->rules, setup);
    CHECK(gs != nullptr);
    if (!gs) return;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 3000;
    CampaignBattles battles(host, d->crules, *d->catalog,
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
    namespace tc = alamo::tactical::combat;
    const uint8_t kind = tactical::abilities::ability_type_from_name("CAPTURE_VEHICLE");
    const uint8_t eject = tactical::abilities::ability_type_from_name("EJECT_VEHICLE_THIEF");
    size_t units0 = 0;
    bool invaded = false;
    int stage = 0;
    uint32_t order_frame = 0, watched = 0, acquired = 0;
    objects::ObjectId thief = objects::kNoObjectId, speeder = objects::kNoObjectId, stolen = objects::kNoObjectId;
    for (uint64_t t = 0; t < 6000 && stage < 3; ++t) {
        host.tick_once();
        if (!invaded && host.modes().depth() == 1) {
            const std::vector<uint32_t> f = gs->fleets_at(1, 1);
            if (!f.empty() && !gs->fleets()[f[0]].moving) invaded = gs->invade(1, 1, {}) == commands::RejectReason::None;
        }
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm || b->frame() < 3) {
            if (stage > 0) break;  // the battle ended
            continue;
        }
        objects::ObjectStore& st = tm->primary();
        const tc::CombatSystem& cs = b->combat();
        if (stage == 0) {  // the thief and the speeder
            for (size_t i = 0; i < cs.unit_count(); ++i) {
                const auto id = cs.unit_id_at(i);
                const objects::ObjectHandle h = st.find(id);
                if (!cs.alive(id) || !st.alive(h)) continue;
                if (st.type(h) == thief_t) thief = id;
                if (st.type(h) == speeder_t) speeder = id;
            }
            CHECK(thief != objects::kNoObjectId && speeder != objects::kNoObjectId);
            if (thief == objects::kNoObjectId || speeder == objects::kNoObjectId) break;
            CHECK(cs.owner(thief) == 1 && cs.owner(speeder) == 0 && alamo::sim::TacticalBattleTestAccess::abilities(*b).has_ability(thief, kind));
            CHECK(alamo::sim::TacticalBattleTestAccess::abilities(*b).has_ability(speeder, eject) == (variant == 2));
            units0 = cs.unit_count();
            const objects::ObjectId users[] = {thief};
            const bool ordered = alamo::sim::TacticalBattleTestAccess::abilities(*b).targeted_ability(users, kind, speeder, -1, b->frame()) == 1u;
            CHECK(ordered);
            if (!ordered) break;
            order_frame = b->frame();
            stage = 1;
            continue;
        }
        if (stage == 1 && variant != 0) {  // no clone type - the thief is inside the original speeder
            if (b->garrison_holder_of(thief) != speeder) {
                if (b->frame() >= order_frame + 60u) break;
                continue;
            }
            stolen = speeder;
            CHECK(cs.alive(speeder) && st.alive(st.find(speeder)) && st.type(st.find(speeder)) == speeder_t);  // not killed
            CHECK(cs.unit_count() == units0);                                                                 // nothing spawned
            CHECK(st.owner(st.find(speeder)) == 1 && cs.owner(speeder) == 1);
            CHECK((cs.flags(speeder) & tc::kUnitStolenVehicle) != 0 && (cs.flags(speeder) & tc::kUnitIncognito) != 0);
            CHECK(alamo::sim::TacticalBattleTestAccess::abilities(*b).is_active(thief, kind));                         // CAPTURE_VEHICLE on for the thief
            CHECK(alamo::sim::TacticalBattleTestAccess::abilities(*b).is_active(speeder, eject) == (variant == 2));    // 46 on only when the vehicle has it
            CHECK((cs.flags(thief) & tc::kUnitGarrisoned) != 0);
            stage = 2;
            continue;
        }
        if (stage == 1) {  // the capture variant appears (the speeder is gone)
            for (size_t i = 0; i < cs.unit_count() && stolen == objects::kNoObjectId; ++i) {
                const auto id = cs.unit_id_at(i);
                const objects::ObjectHandle h = st.find(id);
                if (cs.alive(id) && st.alive(h) && st.type(h) == stolen_t) stolen = id;
            }
            if (stolen == objects::kNoObjectId) {
                if (b->frame() >= order_frame + 60u) break;
                continue;
            }
            CHECK(!cs.alive(speeder));
            CHECK(st.owner(st.find(stolen)) == 1 && cs.owner(stolen) == 1);
            CHECK((cs.flags(stolen) & tc::kUnitStolenVehicle) != 0 && (cs.flags(stolen) & tc::kUnitIncognito) != 0);
            CHECK(b->garrison_holder_of(thief) == stolen);
            CHECK(alamo::sim::TacticalBattleTestAccess::abilities(*b).is_active(thief, kind) && !alamo::sim::TacticalBattleTestAccess::abilities(*b).is_active(stolen, eject));  // the clone has no 46
            stage = 2;
            continue;
        }
        // stage 2: while incognito, no unit auto-acquires the stolen vehicle (60 ticks)
        if (cs.alive(stolen) && (cs.flags(stolen) & tc::kUnitIncognito)) {
            ++watched;
            for (size_t i = 0; i < cs.unit_count(); ++i)
                if (cs.auto_target(cs.unit_id_at(i)) == stolen) ++acquired;
        }
        if (b->frame() >= order_frame + 90u) {
            // the stolen flag survives an owner change (Change_Owner keeps +0x3a2)
            if (cs.alive(stolen)) {
                CHECK(b->script_change_owner(*tm, st.find(stolen), 0));
                CHECK(cs.owner(stolen) == 0 && (cs.flags(stolen) & tc::kUnitStolenVehicle) != 0);
            }
            stage = 3;
        }
    }
    std::printf("  vehicle thief (%s): thief %d -> speeder %d, boarded %d; %u incognito ticks watched, %u acquisitions\n",
                speeder_name, static_cast<int>(thief), static_cast<int>(speeder), static_cast<int>(stolen), watched, acquired);
    CHECK(stage == 3 && stolen != objects::kNoObjectId && watched > 0 && acquired == 0);
}

uint64_t clash_digest(const TacticalBattle& b) {
    StateHasher hs;
    b.hash(hs);
    b.combat().hash_units(hs);
    b.movement().hash_units(hs);
    return hs.digest();
}

bool goal_at(const mv::UnitView& v, const std::vector<Vec3>& points) {
    for (const Vec3& q : points)
        if (v.has_goal && std::fabs(v.goal.x - q.x) < 1.0f && std::fabs(v.goal.y - q.y) < 1.0f) return true;
    return false;
}

// #222 (legacy docs/re/A2K_T10_CREDIT_NOTIFY_RE.md Q1 / Q3 [H]): the AI plan's escrow charge 0x6c2d60 and plan-end refund 0x5f6a50 call
// Add_Credits with the AI notify on, and 0x4b0310 passes it to the galactic budget only when a galactic mode is under the
// battle. In the S10 space battle, BattleAi's credit changes for the AI player 1 (-200, then +50 x its Credit_Multiplier)
// raise GalacticSim's credit notification with the applied amounts; in a skirmish (no galactic mode) they raise none.
void test_battle_ai_credit_notify(const Data& d, bool skirmish) {
    std::vector<std::pair<int32_t, float>> got;  // outlives the galaxy that holds the hook
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d.types, js, cfg);
    galactic::GalacticSim* gs = host.start_galactic(d.rules, make_setup(d, false));
    CHECK(gs != nullptr);
    if (!gs) return;
    CHECK(gs->add_credit_notify_hook([&got](int32_t p, float x) { got.emplace_back(p, x); }) != 0);
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 600;
    opt.battle.skirmish = skirmish;
    CampaignBattles battles(host, d.crules, *d.catalog,
                            [](const std::string& name, terrain::MapData& m) {
                                if (name != "S10_Space_B") return false;
                                m = space_map();
                                return true;
                            },
                            opt);
    CHECK(battles.attach(nullptr));
    const std::vector<uint32_t> uf = gs->fleets_at(2, 1);
    if (!uf.empty()) CHECK(gs->move_fleet(1, uf[0], 1) == commands::RejectReason::None);
    ai::AiDefinitions defs;
    ai::EquationSet eqs;
    TacticalAiSetup setup;
    setup.defs = &defs;
    setup.equations = &eqs;
    setup.files = d.files.get();
    setup.ai_type = [](int32_t, const galactic::GalacticSim&) { return std::string(); };  // no AI player: credits only
    bool done = false;
    float c0 = 0.0f, c1 = 0.0f, c2 = 0.0f;
    for (uint64_t t = 0; t < 600 && !done; ++t) {
        host.tick_once();
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm || b->frame() != 3) continue;
        BattleAi ai(*b, *tm, host, setup);
        got.clear();
        c0 = gs->credits(1);
        ai.add_credits(1, -200.0f);  // the escrow charge at plan accept
        c1 = gs->credits(1);
        ai.add_credits(1, 50.0f);  // the unspent escrow back at plan end
        c2 = gs->credits(1);
        done = true;
    }
    std::printf("  %s: AI credits %.1f -> %.1f -> %.1f, %zu notification(s)\n", skirmish ? "skirmish" : "campaign", static_cast<double>(c0),
                static_cast<double>(c1), static_cast<double>(c2), got.size());
    CHECK(done);
    CHECK(c1 == c0 - 200.0f && c2 > c1);
    if (skirmish) {
        CHECK(got.empty());
    } else {
        CHECK(got.size() == 2);
        if (got.size() == 2) {
            CHECK(got[0].first == 1 && std::fabs(got[0].second - (c1 - c0)) < 1e-3f);
            CHECK(got[1].first == 1 && std::fabs(got[1].second - (c2 - c1)) < 1e-3f);
        }
    }
}

HeroClashRun run_hero_clash_battle(const Data& d, uint32_t workers, bool save_load, bool queue) {
    HeroClashRun out;
    const uint32_t a_t = type_of(d, "S10_HeroA"), b_t = type_of(d, "S10_HeroB");
    CHECK(a_t < d.types.size() && b_t < d.types.size());
    const auto data = hero_clash_data("S10_HeroA", "S10_HeroB");
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 3000;
    opt.hero_clash = queue ? nullptr : data;        // queue: the clash data comes on once the moves are queued
    if (queue) opt.battle.skip_human_units = true;  // hero A (the human's) is left to the test's orders
    ClashSession s(d, workers, opt, {"S10_HeroA_Co"}, {"S10_HeroB_Co"}, true);
    if (!s.gs) return out;
    objects::ObjectId ha = objects::kNoObjectId, hb = objects::kNoObjectId;
    std::vector<Vec3> queued_at;
    SaveFile save;
    std::vector<uint64_t> after_save;  // the original's digests of the ticks after its save
    std::vector<std::pair<tc::ObjectId, tc::ObjectId>> save_pairs;  // #952: the combat's hero clash pairs at the save
    uint32_t after_end = 0;
    for (uint64_t t = 0; t < 8000 && after_end < 30; ++t) {
        TacticalBattle* b = s.tick();
        TacticalMode* tm = s.host->tactical();
        if (!b || !tm || b->frame() < 1) {
            if (out.started) break;  // the battle ended
            continue;
        }
        objects::ObjectStore& st = tm->primary();
        const tc::CombatSystem& cs = b->combat();
        if (ha == objects::kNoObjectId) ha = s.find(*b, a_t);
        if (hb == objects::kNoObjectId) hb = s.find(*b, b_t);
        const uint64_t dg = clash_digest(*b);
        out.digests.push_back(dg);
        if (out.save_ok) after_save.push_back(dg);
        const tc::HeroClashManager& m = b->hero_clashes();
        if (queue && !out.queued && ha != objects::kNoObjectId && hb != objects::kNoObjectId && m.empty()) {
            // a move away and three queued moves, then the clash data on (the next detection frame starts the clash)
            const uint8_t owner = static_cast<uint8_t>(st.owner(st.find(ha)));
            const Vec3 p = st.position(st.find(ha));
            const objects::ObjectId one[1] = {ha};
            CHECK(b->order_move(*tm, owner, one, p.x + 300.0f, p.y, s.host->random().synced()) == commands::RejectReason::None);
            for (int k = 1; k <= 3; ++k) {
                const Vec3 q{p.x + 40.0f * static_cast<float>(k), p.y + 200.0f, p.z};
                CHECK(b->order_move(*tm, owner, one, q.x, q.y, s.host->random().synced(), mv::kNoFacing, false, true) ==
                      commands::RejectReason::None);
                queued_at.push_back(q);
            }
            CHECK(b->queued_orders(ha).size() == 3);
            b->set_hero_clash_data(data);
            out.queued = true;
            out.queue_dropped = true;
        }
        if (!m.empty()) {
            if (!out.started) out.start_frame = static_cast<uint32_t>(s.host->frame());
            out.started = true;
            const tc::HeroClashManager::Clash& c = m.clashes()[0];
            out.exchanges = c.exchanges;
            CHECK(c.hero1 == ha && c.hero2 == hb);
            if (queue && cs.alive(ha)) {
                if (!b->queued_orders(ha).empty()) out.queue_dropped = false;  // dropped in the tick the clash started
                if (goal_at(b->movement().view(ha), queued_at)) out.queue_moved = true;
            }
            for (const objects::ObjectId h : {ha, hb}) {
                // the loser dies in combat phase D; its clash ends at the next update (the removal path), so a dead
                // hero is not checked here
                if (!cs.has_unit(h) || !cs.alive(h)) continue;
                if (!(cs.flags(h) & tc::kUnitHeroClash)) out.flagged = false;
                if (!b->movement_locked(h)) out.locked = false;
                if (alamo::sim::TacticalBattleTestAccess::abilities(*b).can_activate(h, ta::kHunt, false, false, b->frame())) out.hunt_locked = false;
                if (cs.current_target(h) != tc::kNoObject) out.untargeted = false;
                for (size_t i = 0; i < cs.unit_count(); ++i) {
                    const auto id = cs.unit_id_at(i);
                    if (id != ha && id != hb && cs.alive(id) && cs.current_target(id) == h) out.untargeted = false;
                }
            }
            if (save_load && !out.save_ok && c.state == tc::HeroClashManager::kFight && c.exchanges >= 2) {
                std::string why;
                if (s.host->save_allowed(&why)) {
                    out.save_ok = s.host->save(save, &why);
                    if (!out.save_ok) std::printf("  hero clash save: %s\n", why.c_str());
                    out.save_tick = static_cast<uint32_t>(s.host->frame());
                    save_pairs = cs.hero_clashes();
                }
            }
        } else if (out.started && !out.ended) {
            out.ended = true;
            out.end_frame = static_cast<uint32_t>(s.host->frame());
            out.health_a = cs.alive(ha) ? cs.health(ha) : 0.0f;
            out.health_b = cs.alive(hb) ? cs.health(hb) : 0.0f;
            const objects::ObjectId survivor = cs.alive(ha) ? ha : hb;
            out.released = (cs.alive(ha) != cs.alive(hb)) && !(cs.flags(survivor) & tc::kUnitHeroClash) &&
                           !b->movement_locked(survivor);
            out.hunt_after = alamo::sim::TacticalBattleTestAccess::abilities(*b).can_activate(survivor, ta::kHunt, false, false, b->frame());
        }
        if (queue && out.ended && cs.alive(ha) && goal_at(b->movement().view(ha), queued_at)) out.queue_moved = true;
        if (out.ended) ++after_end;
    }
    if (!save_load || !out.save_ok) return out;
    // A fresh session (same data, setup and options; nothing launched: the save holds the galaxy and the battle), the
    // save loaded, then as many ticks as the original ran after its save: the same digests every tick.
    ClashSession f(d, workers, opt, {"S10_HeroA_Co"}, {"S10_HeroB_Co"}, false);
    if (!f.gs) return out;
    std::string err;
    LoadReport rep;
    out.load_ok = f.host->load(save, &err, &rep);
    if (!out.load_ok) std::printf("  hero clash load: %s\n", rep.text().c_str());
    f.invaded = true;
    out.load_same = out.load_ok && f.host->frame() == out.save_tick;
    if (TacticalBattle* lb = out.load_ok ? f.battles->battle() : nullptr) {
        // #952: the loaded combat has the saving run's clash pairs before a tick. They are host-set, synced by the load's
        // finalize step only: a Combat part read in place (the pairs cleared first) leaves them empty until finalize_load.
        out.load_pairs = !save_pairs.empty() && lb->combat().hero_clashes() == save_pairs;
        ByteWriter w;
        lb->write_part(TacticalBattle::SavePart::Combat, w);
        alamo::sim::TacticalBattleTestAccess::combat(*lb).set_hero_clashes({});
        ByteReader r(w.bytes());
        out.part_read_kept = lb->read_part(TacticalBattle::SavePart::Combat, r) && lb->combat().hero_clashes().empty();
        lb->finalize_load();
        out.finalized = lb->combat().hero_clashes() == save_pairs;
    }
    for (size_t i = 0; out.load_ok && i < after_save.size(); ++i) {
        TacticalBattle* b = f.tick();
        if (!b || b->frame() < 1) {
            out.load_same = false;
            break;
        }
        ++out.compared;
        if (clash_digest(*b) != after_save[i]) {
            if (out.load_same) std::printf("  hero clash load: digest differs %zu tick(s) after the load\n", i + 1);
            out.load_same = false;
        }
    }
    // the host CRC logs (every registered system) agree too, over the same ticks
    const auto window = [&out](const CrcLog& from) {
        CrcLog w;
        for (const CrcRecord& r : from.records)
            if (r.tick >= out.save_tick && r.tick < out.save_tick + out.compared) w.records.push_back(r);
        w.systems = from.systems;
        w.parity_parts = from.parity_parts;
        return w;
    };
    const CrcLog log_a = window(s.host->crc_log()), log_b = window(f.host->crc_log());
    if (log_a.records.size() + 2 < out.compared) out.load_same = false;  // the original logged those ticks
    const CrcDivergence dv = first_divergence(log_a, log_b);
    if (dv.diverged) {
        std::printf("  hero clash load: %s\n", dv.message.c_str());
        out.load_same = false;
    }
    return out;
}
namespace {
TacticalAiSetup hook_test_setup(const Data& d, ai::AiDefinitions& defs, ai::EquationSet& eqs) {
    TacticalAiSetup ts;
    ts.defs = &defs;
    ts.equations = &eqs;
    ts.files = d.files.get();
    ts.ai_type = [](int32_t, const galactic::GalacticSim&) { return std::string(); };
    return ts;
}
std::vector<objects::ObjectId> ids_of(const objects::ObjectStore& st, const std::vector<objects::ObjectHandle>& hs) {
    std::vector<objects::ObjectId> out;
    for (const objects::ObjectHandle h : hs) out.push_back(st.exists(h) ? st.id(h) : objects::kNoObjectId);
    return out;
}
}  // namespace

void test_ai_pose_writes() {
    auto d = make_data({.squad_garrison = true}, {.data_extra = [](const fs::path& root) {
        const std::string begin = R"(
function Base_Definitions()
  local u = Find_First_Object("S10_Walker")
  local target = Find_First_Object("S10_Trooper")
)";
        const std::string end = "\nend\nfunction main() end\n";
        write_file(root / "Data/Scripts/FreeStore/Jump.lua", begin + "  u.Teleport_And_Face(target)" + end);
        write_file(root / "Data/Scripts/FreeStore/Turn.lua", begin + "  u.Face_Immediate(target)" + end);
    }});
    for (bool lane : {false, true}) {
        for (bool teleport : {false, true}) {
            SquadGarrisonScene scene(*d, true);
            if (!scene.start()) {
                CHECK(false);
                return;
            }
            auto& st = scene.tm->primary();
            const auto h = st.find(scene.walker);
            st.set_position(h, {100.0f, 200.0f, 0.0f});
            st.set_facing(h, {-1.0f, 0.0f, 0.0f});
            const Vec3 destination{100.0f, 300.0f, 7.0f};
            for (const auto t : st.all_objects()) {
                if (st.type(t) != d->types.resolve_name("S10_Trooper")) continue;
                st.set_position(t, destination);
                st.set_facing(t, {0.0f, -1.0f, 0.0f});
            }
            ai::AiDefinitions defs;
            ai::AiPlayerTypeDef probe;
            probe.name = "Probe";
            probe.free_store_script.fill(teleport ? "Jump" : "Turn");
            defs.players.push_back(probe);
            ai::EquationSet eqs;
            auto setup = hook_test_setup(*d, defs, eqs);
            setup.ai_type = [](int32_t player, const galactic::GalacticSim&) { return player == 0 ? "Probe" : ""; };
            setup.ai_lane = lane;
            BattleAi ai(*scene.b, *scene.tm, *scene.s.host, setup);
            CHECK(ai.start(nullptr));
            CHECK(ai.world().lua_errors().empty());
            if (lane) {
                lua::LaneWrite expected;
                expected.op = static_cast<lua::LaneWriteOp>(teleport ? HostOp::Teleport : HostOp::FaceImmediate);
                expected.owner = 0;
                expected.ids = {scene.walker};
                expected.p = teleport ? destination : Vec3{0.0f, 1.0f, 0.0f};
                if (teleport) expected.q = {0.0f, -1.0f, 0.0f};
                const auto record = lua::encode_lane_write(expected);
                ByteWriter saved;
                ai.write(saved);
                const auto& bytes = saved.bytes();
                CHECK(std::search(bytes.begin(), bytes.end(), record.begin(), record.end()) != bytes.end());
                const auto due = scene.s.host->frame() + setup.k_ai;
                ai.apply_lane_batch(due - 1);
                CHECK(ai.lane_pending() == 1 && st.position(h).y == 200.0f && st.facing(h).x == -1.0f);
                ai.apply_lane_batch(due);
            }
            CHECK(ai.lane_pending() == 0);
            CHECK(st.position(h).x == 100.0f && st.position(h).y == (teleport ? 300.0f : 200.0f));
            CHECK(st.facing(h).y == (teleport ? -1.0f : 1.0f));
        }
    }
}

// #816 (#808 rows 1, 2, 5): the AI VMs' container_of / contents_of answer the battle's garrisons (a garrisoned squad
// member's container is the walker, the walker's contents its occupants in entry order), battle_planet_corruption the
// campaign battle's planet, ship_name the host's names - live with the lane off, from the capture on the AI lane (no live
// battle read). Before #816 the AI VMs had none of the first three (the store's container links, no bribe planet).
// #2378: the walker has 3 slots here and the squad 4 troopers without Garrison_Value: the squad takes one slot (retail's
// contents list 0x3954b0 holds its TEAM container), so Can_Garrison still lets one more trooper in.
void test_ai_garrison_hooks() {
    auto d = make_data({.squad_garrison = true}, {.types = [](std::string t) {
        const std::string slots = "<Num_Garrison_Slots>8<";
        const size_t p = t.find(slots);
        CHECK(p != std::string::npos);
        if (p != std::string::npos) t.replace(p, slots.size(), "<Num_Garrison_Slots>3<");
        return t;
    }});
    SquadGarrisonScene a(*d, true);
    CHECK(a.s.gs != nullptr);
    if (!a.s.gs || !a.start()) {
        CHECK(false);
        return;
    }
    for (int i = 0; i < 300; ++i) CHECK(a.tick());  // the squad lays out
    CHECK(a.b->order_garrison(*a.tm, 0, a.members, a.walker, a.s.host->random().synced()) == commands::RejectReason::None);
    for (int i = 0; i < 3000 && a.inside() < a.members.size(); ++i) CHECK(a.tick());
    CHECK(a.inside() == a.members.size());
    if (a.inside() != a.members.size()) return;
    ai::AiDefinitions defs;
    ai::EquationSet eqs;
    const TacticalAiSetup ts = hook_test_setup(*d, defs, eqs);
    const std::vector<objects::ObjectId> occupants = a.b->garrisoned_units(a.walker);
    CHECK(occupants.size() == a.members.size());
    const PlanetIndex planet = a.b->request().info.planet;
    CHECK(planet != kInvalidPlanet);
    const int32_t corrupted = a.s.gs->corrupted(planet) ? 1 : 0;
    objects::ObjectId trooper = objects::kNoObjectId;  // an S10_Trooper outside, spawned below
    const auto script_can_garrison = [&](lua::ObjectBridge& br, const objects::ObjectStore& st) {
        lua::LuaHost lh;
        lh.store = const_cast<objects::ObjectStore*>(&st);  // Can_Garrison only reads
        lh.types = &d->types;
        lua::LuaVm vm(lh);
        lua::attach_object_bridge(vm, &br);
        vm.set_object_global("Unit", st.find(trooper));
        vm.set_object_global("Host", st.find(a.walker));
        std::string err;
        const bool can = vm.run("if not Unit.Can_Garrison(Host) then error('refused') end", "can_garrison", &err);
        if (!can) std::printf("  Can_Garrison: %s\n", err.c_str());
        lua::attach_object_bridge(vm, nullptr);
        return can;
    };
    {  // lane off: the battle's answers
        BattleAi ai(*a.b, *a.tm, *a.s.host, ts);
        lua::ObjectBridge& br = ai.world().object_bridge();
        const objects::ObjectStore& st = a.tm->primary();
        CHECK(br.container_of && br.contents_of && br.ship_name && br.script_hooks && br.script_hooks->battle_planet_corruption);
        if (!br.container_of || !br.contents_of || !br.script_hooks || !br.script_hooks->battle_planet_corruption) return;
        for (const objects::ObjectId m : a.members) CHECK(br.container_of(st.find(m)) == st.find(a.walker));
        CHECK(ids_of(st, br.contents_of(st.find(a.walker))) == occupants);
        const objects::ObjectHandle wh = st.find(a.walker);
        CHECK(br.container_of(wh) == st.container(wh));  // not garrisoned: the store's link
        CHECK(br.script_hooks->battle_planet_corruption() == corrupted);
        if (br.ship_name) CHECK(br.ship_name(wh) == a.s.host->ship_name_of(st, wh));
        objects::SpawnParams sp;
        sp.type = d->types.resolve_name("S10_Trooper");
        sp.owner = st.owner(wh);
        sp.position = st.position(wh);
        sp.facing = Vec3{1.0f, 0.0f, 0.0f};
        const objects::ObjectHandle made = br.spawn(sp, lua::ScriptSpawn::Unit);
        CHECK(st.alive(made) && a.b->garrison().free_slots(a.walker) == 2);
        if (!st.alive(made)) return;
        trooper = st.id(made);
        CHECK(script_can_garrison(br, st));  // 2 - 1 > 0
    }
    {  // lane on: the same answers from the capture, without a live battle read
        TacticalAiSetup tl = ts;
        tl.ai_lane = true;
        BattleAi al(*a.b, *a.tm, *a.s.host, tl);
        lua::ObjectBridge& br = al.world().object_bridge();
        const uint64_t reads_before = ai_lane_live_reads();
        bool ran = false;
        al.run_as_lane([&] {
            const objects::ObjectStore& vs = al.world().view_store();
            for (const objects::ObjectId m : a.members) CHECK(br.container_of(vs.find(m)) == vs.find(a.walker));
            CHECK(ids_of(vs, br.contents_of(vs.find(a.walker))) == occupants);
            CHECK(br.script_hooks->battle_planet_corruption() == corrupted);
            CHECK(script_can_garrison(br, vs));
            ran = true;
        });
        CHECK(ran);
        CHECK(ai_lane_live_reads() == reads_before);
    }
    std::printf("  garrison hooks: %zu occupants of walker %d, battle planet %u corrupted %d\n", occupants.size(),
                static_cast<int>(a.walker), static_cast<unsigned>(planet), corrupted);
}

// #816 (#808 rows 3, 4): Fire_Special_Weapon on a space station from an AI VM. The star base carries a special-weapon hard
// point (HP_S10_Special); station_readiness answers the combat readiness (before #816 the AI VMs got -1: "no special weapon
// hard point") and station_fire orders the station onto a target it can fire at. On the AI lane both answer from the
// capture (the fire queued for the apply).
namespace {
std::string special_hardpoints(std::string t) {
    const std::string end = "</HardPoints>";
    if (const size_t p = t.rfind(end); p != std::string::npos)
        t.insert(p, " <HardPoint Name=\"HP_S10_Special\"><Type>HARD_POINT_WEAPON_SPECIAL</Type><Health>150</Health>"
                    "<Is_Targetable>Yes</Is_Targetable><Fire_Projectile_Type>S10_Laser_Proj</Fire_Projectile_Type>"
                    "<Fire_Min_Recharge_Seconds>30.0</Fire_Min_Recharge_Seconds><Fire_Max_Recharge_Seconds>30.0</Fire_Max_Recharge_Seconds>"
                    "<Fire_Range_Distance>100000</Fire_Range_Distance><Fire_Cone_Width>360</Fire_Cone_Width><Fire_Cone_Height>180</Fire_Cone_Height>"
                    "</HardPoint>\n");
    return t;
}
std::string special_station_types(std::string t) {
    const std::string at = "<StarBase Name=\"S10_Star_Base_1\">";
    const size_t sp = t.find(at);
    const std::string hp = "<HardPoints>HP_S10_Laser_A</HardPoints>";
    if (sp != std::string::npos)
        if (const size_t p = t.find(hp, sp); p != std::string::npos) t.replace(p, hp.size(), "<HardPoints>HP_S10_Laser_A, HP_S10_Special</HardPoints>");
    return t;
}
}  // namespace

namespace {
std::unique_ptr<Data> weapon_data(void (*plan)(const fs::path&)) {
    WorldPatches patches;
    patches.types = [](std::string xml) {
        xml.insert(xml.find("<CategoryMask>Frigate</CategoryMask>"), "<Has_Space_Evaluator>Yes</Has_Space_Evaluator>");
        xml.insert(xml.find("<CategoryMask>Corvette</CategoryMask>"), R"(
            <SpaceBehavior>STARSHIP_LOCOMOTOR, SPECIAL_WEAPON</SpaceBehavior>
            <Projectile_Types>S10_Laser_Proj</Projectile_Types>
            <Projectile_Fire_Recharge_Seconds>1</Projectile_Fire_Recharge_Seconds>
            <Is_Special_Weapon_In_Space>Yes</Is_Special_Weapon_In_Space><Special_Weapon_Index>0</Special_Weapon_Index>
            <Special_Weapon_Valid_Targets>Frigate | Corvette</Special_Weapon_Valid_Targets>)");
        return xml;
    };
    patches.data_extra = plan;
    return make_data({}, patches);
}

std::shared_ptr<TacticalAiSetup> weapon_plan(const Data& d, ai::AiDefinitions& defs, ai::EquationSet& eqs) {
    defs.add_goals(R"(<Goals><Shoot><AIGoalApplicationFlags>Enemy_Unit</AIGoalApplicationFlags>
        <GameMode>Space</GameMode><Category>Tactical_Targeted</Category><Reachability>Any</Reachability></Shoot></Goals>)", "goals.xml");
    defs.link();
    defs.add_function_set("Weapons", "<FunctionSet><A><Goal>Shoot</Goal><Function>One</Function></A></FunctionSet>", "Weapons.xml");
    defs.add_templates(R"(<AITemplates><Guns><Priority>1</Priority><Trigger>One</Trigger>
        <Turn_On><Goals><Category>Tactical_Targeted</Category></Goals><Plans><Goal_Category>Tactical_Targeted</Goal_Category></Plans>
        </Turn_On></Guns></AITemplates>)", "templates.xml");
    defs.add_players(R"(<AIPlayerType><Name>Gunner</Name><GoalProposalFunctionSets>Weapons</GoalProposalFunctionSets>
        <Templates><Space>Guns</Space></Templates></AIPlayerType>)", "player.xml");
    eqs.add("One", "1.0");
    eqs.link();
    auto setup = std::make_shared<TacticalAiSetup>();
    setup->defs = &defs;
    setup->equations = &eqs;
    setup->files = d.files.get();
    setup->space_plans = {"Data\\Scripts\\AI\\SpaceMode\\Fire.lua"};
    setup->ai_type = [](int32_t p, const auto&) { return p == 0 ? "Gunner" : ""; };
    return setup;
}
}  // namespace

// #2555: the bomber's hardpoint, on its first shot, calls in a special weapon.
void test_ai_hardpoint_range() {
    const auto d = weapon_data([](const fs::path& root) {
        write_file(root / "Data/Scripts/AI/SpaceMode/Fire.lua", R"(
function Base_Definitions()
    Category = "Shoot"
    IgnoreTarget = true
    TaskForce = {{"BomberForce", "S10_Corvette = 1"}}
end
function BomberForce_Thread()
    BomberForce.Set_As_Goal_System_Removable(false)
    local build = BomberForce.Produce_Force()
    while not build.IsFinished() do coroutine.yield(true) end
    BomberForce.Attack_Target(AITarget)
    while true do coroutine.yield(true) end
end
function BomberForce_Hardpoint_Target_In_Range(tf, unit, target, ...)
    assert(tf == BomberForce and arg.n == 0 and unit == tf.Get_Unit_Table()[1] and target == AITarget.Get_Game_Object())
    assert(not fired)
    fired = true
    tf.Fire_Special_Weapon("S10_Corvette", AITarget)
end
)");
    });
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimHost host(d->types, js, campaign_sim_config());
    auto* gs = host.start_galactic(d->rules, make_setup(*d, false));
    CHECK(gs);
    if (!gs) return;
    ai::AiDefinitions defs;
    ai::EquationSet eqs;
    CampaignBattleOptions opt;
    opt.tactical_ai = weapon_plan(*d, defs, eqs);
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.order_interval = 0;
    opt.battle.fog = false;
    CampaignBattles battles(host, d->crules, *d->catalog, load_space_b, opt);
    CHECK(battles.attach(nullptr));
    const auto fleets = gs->fleets_at(2, 1);
    CHECK(!fleets.empty());
    if (fleets.empty()) return;
    CHECK(gs->move_fleet(1, fleets.front(), 1) == commands::RejectReason::None);
    uint32_t first_shot = 0, callback = 0;
    int shots = 0;
    objects::ObjectId bomber = objects::kNoObjectId;
    for (int i = 0; i < 1500; ++i) {
        host.tick_once();
        auto* battle = battles.battle();
        if (!battle) continue;
        if (battle->frame() == 20) {
            auto& mode = *host.tactical();
            auto& st = mode.primary();
            for (const auto h : st.all_objects())
                if (st.type(h) == d->types.resolve_name("S10_Corvette") && st.owner(h) == 0) bomber = st.id(h);
            const auto enemy = battle->combat().attack_goal(bomber);
            CHECK(bomber != objects::kNoObjectId && enemy != objects::kNoObjectId);
            if (bomber == objects::kNoObjectId || enemy == objects::kNoObjectId) return;
            const Vec3 p = st.position(st.find(bomber));
            CHECK(battle->teleport(mode, enemy, {p.x + 500, p.y, p.z}, {-1, 0, 0}));
        }
        for (const auto& shot : battle->combat().shot_events()) {
            if (shot.shooter != bomber) continue;
            if (++shots == 1) first_shot = battle->frame();
        }
        for (const auto& e : battle->records().special_weapon_events())
            if (e.kind == ta::SwEventKind::Fired) callback = e.frame;
        if (battle->frame() >= 130) break;
    }
    CHECK(battles.tactical_ai() && battles.tactical_ai()->world().lua_errors().empty());
    CHECK(shots > 1 && first_shot > 20);
    CHECK(callback == first_shot);
}

// #2568: an interrupted ability is retried on recharge by the force still holding its owner.
void test_ai_ability_recovery() {
    const auto d = weapon_data([](const fs::path& root) {
        write_file(root / "Data/Scripts/AI/SpaceMode/Fire.lua", R"(
function Base_Definitions()
    Category = "Shoot"
    IgnoreTarget = true
    TaskForce = {{"MainForce", "S10_Corvette = 1"}, {"OtherForce", "TaskForceRequired"}}
end
function MainForce_Thread()
    MainForce.Set_As_Goal_System_Removable(false)
    local build = MainForce.Produce_Force()
    while not build.IsFinished() do coroutine.yield(true) end
    ship = MainForce.Get_Unit_Table()[1]
    ship.Activate_Ability("POWER_TO_WEAPONS", true)
    while true do coroutine.yield(true) end
end
function OtherForce_Thread()
    while true do coroutine.yield(true) end
end
function MainForce_Unit_Ability_Cancelled(tf, unit, ability, ...)
    assert(tf == MainForce and unit == ship and ability == "POWER_TO_WEAPONS" and arg.n == 0)
    assert(not cancelled and not unit.Is_Ability_Active(ability))
    cancelled = ability
end
function Default_Unit_Ability_Ready(tf, unit, ability, ...)
    assert(tf == MainForce and unit == ship and cancelled == ability and arg.n == 0)
    cancelled = nil
    unit.Activate_Ability(ability, true)
end
function Default_Unit_Ability_Finished()
    error("interruption reported as a normal finish")
end
function OtherForce_Unit_Ability_Cancelled()
    error("wrong force")
end
)");
    });
    ai::AiDefinitions defs;
    ai::EquationSet eqs;
    const auto setup = weapon_plan(*d, defs, eqs);
    enum class Scenario { Serial, Workers, Reload, Transfer };
    SaveFile save;
    objects::ObjectId ship = objects::kNoObjectId;
    uint32_t resumed = 0;
    for (Scenario scenario : {Scenario::Serial, Scenario::Workers, Scenario::Reload, Scenario::Transfer}) {
        jobs::JobSystem js(jobs::JobSystemConfig{scenario == Scenario::Serial ? 0 : 2});
        SimHost host(d->types, js, campaign_sim_config());
        auto* gs = host.start_galactic(d->rules, make_setup(*d, false));
        CHECK(gs);
        if (!gs) return;
        CampaignBattleOptions opt;
        opt.tactical_ai = setup;
        opt.conflict.human_choice = galactic::BattleChoice::Fight;
        opt.battle.order_interval = 0;
        opt.battle.fog = false;
        CampaignBattles battles(host, d->crules, *d->catalog, load_space_b, opt);
        CHECK(battles.attach(nullptr));
        std::string why;
        if (scenario == Scenario::Reload) {
            CHECK(host.load(save, &why));
        } else {
            const auto fleets = gs->fleets_at(2, 1);
            CHECK(!fleets.empty());
            if (fleets.empty()) return;
            CHECK(gs->move_fleet(1, fleets.front(), 1) == commands::RejectReason::None);
        }
        uint32_t recovered = 0;
        for (int i = 0; i < 1500; ++i) {
            host.tick_once();
            auto* battle = battles.battle();
            if (!battle) continue;
            const auto frame = battle->frame();
            auto& abilities = TacticalBattleTestAccess::abilities(*battle);
            if (frame == 20) {
                const auto& st = host.tactical()->primary();
                ship = objects::kNoObjectId;
                for (const auto h : st.all_objects())
                    if (st.owner(h) == 0 && abilities.is_active(st.id(h), ta::kPowerToWeapons)) ship = st.id(h);
                CHECK(ship != objects::kNoObjectId);
                CHECK(abilities.cancel_active_abilities(ship, frame) == 1);
                CHECK(abilities.cancel_active_abilities(ship, frame) == 0);
            }
            if (frame == 25) {
                if (scenario == Scenario::Serial) CHECK(host.save(save, &why));
                if (scenario == Scenario::Transfer) {
                    auto& mode = *host.tactical();
                    CHECK(battle->script_change_owner(mode, mode.primary().find(ship), 1));
                }
            }
            if (!recovered && frame > 20 && abilities.is_active(ship, ta::kPowerToWeapons)) recovered = frame;
            if (frame >= 110) break;
        }
        CHECK(battles.tactical_ai() && battles.tactical_ai()->world().lua_errors().empty());
        if (scenario == Scenario::Serial) {
            CHECK(recovered > 25);
            resumed = recovered;
        }
        CHECK(recovered == (scenario == Scenario::Transfer ? 0 : resumed));
    }
}

// #2556: charge a special weapon held by a tactical plan. Only the callback can fire it again.
void test_ai_weapon_online() {
    const auto d = weapon_data([](const fs::path& root) {
        write_file(root / "Data/Scripts/AI/SpaceMode/Fire.lua", R"(
function Base_Definitions()
    Category = "Shoot"
    IgnoreTarget = true
    TaskForce = {{"MainForce", "S10_Corvette = 1"}, {"OtherForce", "TaskForceRequired"}}
end
function MainForce_Thread()
    MainForce.Set_As_Goal_System_Removable(false)
    local build = MainForce.Produce_Force()
    while not build.IsFinished() do coroutine.yield(true) end
    MainForce.Fire_Special_Weapon("S10_Corvette", AITarget)
    while true do coroutine.yield(true) end
end
function OtherForce_Thread()
    while true do coroutine.yield(true) end
end
function MainForce_Special_Weapon_Online(tf, gun, ...)
    assert(tf == MainForce and arg.n == 0 and gun == tf.Get_Unit_Table()[1])
    assert(gun.Fire_Special_Weapon(AITarget, PlayerObject) == gun)
end
function OtherForce_Special_Weapon_Online()
    error("wrong force")
end
)");
    });
    ai::AiDefinitions defs;
    ai::EquationSet eqs;
    const auto setup = weapon_plan(*d, defs, eqs);
    enum class Scenario { Normal, Reload, Transfer, Lobbing };
    SaveFile save;
    for (Scenario scenario : {Scenario::Normal, Scenario::Reload, Scenario::Transfer, Scenario::Lobbing}) {
        jobs::JobSystem js(jobs::JobSystemConfig{0});
        SimHost host(d->types, js, campaign_sim_config());
        auto* gs = host.start_galactic(d->rules, make_setup(*d, false));
        CHECK(gs);
        if (!gs) return;
        CampaignBattleOptions opt;
        opt.tactical_ai = setup;
        opt.conflict.human_choice = galactic::BattleChoice::Fight;
        opt.battle.order_interval = 0;
        opt.battle.fog = false;
        CampaignBattles battles(host, d->crules, *d->catalog, load_space_b, opt);
        CHECK(battles.attach(nullptr));
        std::string why;
        if (scenario == Scenario::Reload) {
            CHECK(host.load(save, &why));
        } else {
            const auto fleets = gs->fleets_at(2, 1);
            CHECK(!fleets.empty());
            if (fleets.empty()) return;
            CHECK(gs->move_fleet(1, fleets.front(), 1) == commands::RejectReason::None);
        }
        std::vector<uint32_t> fired, ready;
        objects::ObjectId gun = objects::kNoObjectId;
        for (int i = 0; i < 1500; ++i) {
            host.tick_once();
            auto* battle = battles.battle();
            if (!battle) continue;
            for (const auto& e : battle->records().special_weapon_events()) {
                if (e.kind == ta::SwEventKind::Fired) {
                    gun = e.id;
                    fired.push_back(e.frame);
                }
                if (e.kind == ta::SwEventKind::Ready) ready.push_back(e.frame);
            }
            if (battle->frame() == 20) {
                CHECK(gun != objects::kNoObjectId);
                if (scenario == Scenario::Normal) CHECK(host.save(save, &why));
                if (scenario == Scenario::Transfer) {
                    auto& mode = *host.tactical();
                    CHECK(battle->script_change_owner(mode, mode.primary().find(gun), 1));
                }
                if (scenario == Scenario::Lobbing) {
                    // Same holder and ready frame, but only a lobbing weapon.
                    auto& weapons = TacticalBattleTestAccess::special_weapons(*battle);
                    weapons.remove(gun);
                    ta::SpecialWeaponDesc lob;
                    lob.kinds = ta::kSwLobbing;
                    lob.recharge_seconds = 1.0f;
                    CHECK(weapons.add(gun, weapons.add_desc(lob), 0, 10));
                    CHECK(weapons.restart(gun, 10));
                }
            }
            if (battle->frame() >= 80) break;
        }
        CHECK(battles.tactical_ai() && battles.tactical_ai()->world().lua_errors().empty());
        const bool held = scenario == Scenario::Normal || scenario == Scenario::Reload;
        std::vector<uint32_t> expected;
        if (scenario != Scenario::Reload) expected.push_back(10);
        if (held) expected.insert(expected.end(), {40, 70});
        CHECK(fired == expected);
        CHECK(ready == (held ? std::vector<uint32_t>{40, 70} : std::vector<uint32_t>{40}));
    }
}

// #2585: Divert from a script on the AI lane. The order is applied k_ai ticks after the call.
namespace {
enum class DivertCase { Idle, Moving, Replaced, Rejected, Ordinary, Taken };
constexpr const char* kDivertPlans[] = {"Idle", "Moving", "Replaced", "Rejected", "Ordinary", "Taken"};
constexpr int kDivertTicks = 680;       // the enemy fleet reaches the ship soon after
constexpr float kDivertOutside = 9000;  // past the map, so the battle picks another spot

struct DivertRun {
    CrcLog log;
    int issued = 0, started = 0, ended = 0;  // ticks: the call, the apply, the first tick off the diversion
    int events = 0;
    bool moved = false, aside = false;
    SaveFile queued, moving;
};

std::unique_ptr<Data> divert_data() {
    return weapon_data([](const fs::path& root) {
        for (const char* plan : kDivertPlans)
            write_file(root / "Data/Scripts/AI/SpaceMode" / (std::string(plan) + ".lua"), "Case = \"" + std::string(plan) + "\"" + R"(
function Base_Definitions()
    Category = "Shoot"
    IgnoreTarget = true
    TaskForce = {{"MainForce", "S10_Corvette = 1"}, {"OtherForce", "TaskForceRequired"}}
end
function MainForce_Thread()
    MainForce.Set_As_Goal_System_Removable(false)
    local build = MainForce.Produce_Force()
    while not build.IsFinished() do coroutine.yield(true) end
    ship = MainForce.Get_Unit_Table()[1]
    events = 0
    local x, y = ship.Get_Position().Get_XYZ()
    local aside = Create_Position(x + 900, y, 0)
    if Case ~= "Idle" then
        ship.Move_To(aside)
        for i = 1, 20 do coroutine.yield(true) end
    end
    if Case ~= "Ordinary" then
        assert(ship.Divert(Create_Position(9000, y, 0)), "refused")
        assert(ship.Is_On_Diversion(), "not on a diversion after the call")
        assert(not ship.Divert(aside), "diverted twice")
        ship.Move_To(aside)
        ship.Set_Importance(1)
    end
    while true do
        if not ship.Is_On_Diversion() then ship.Set_Importance(2) end
        coroutine.yield(true)
        local event = GetEvent()  -- as PGBase's PumpEvents
        while event do
            event(unpack(GetEvent.Params()))
            event = GetEvent()
        end
    end
end
function OtherForce_Thread()
    while true do coroutine.yield(true) end
end
function MainForce_Unit_Diversion_Finished(tf, unit, ...)
    assert(tf == MainForce and unit == ship and arg.n == 0 and not unit.Is_On_Diversion())
    events = events + 1
    unit.Override_Max_Speed(events)
end
function OtherForce_Unit_Diversion_Finished()
    error("wrong force")
end
)");
    });
}

// `first`: the serial run whose ticks to act on. Such a run leaves the lane's job alone, so it overlaps the next tick.
DivertRun run_divert(const Data& d, DivertCase c, uint32_t k_ai, const DivertRun* first = nullptr, const SaveFile* load = nullptr) {
    DivertRun out;
    ai::AiDefinitions defs;
    ai::EquationSet eqs;
    const auto setup = weapon_plan(d, defs, eqs);
    setup->space_plans = {"Data\\Scripts\\AI\\SpaceMode\\" + std::string(kDivertPlans[static_cast<size_t>(c)]) + ".lua"};
    setup->ai_lane = k_ai > 0;
    setup->k_ai = k_ai;
    jobs::JobSystem js(jobs::JobSystemConfig{first ? 2 : 0});
    SimHost host(d.types, js, campaign_sim_config());
    auto* gs = host.start_galactic(d.rules, make_setup(d, false));
    CHECK(gs);
    if (!gs) return out;
    CampaignBattleOptions opt;
    opt.tactical_ai = setup;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.order_interval = 0;
    opt.battle.fog = false;
    CampaignBattles battles(host, d.crules, *d.catalog, load_space_b, opt);
    CHECK(battles.attach(nullptr));
    std::string why;
    if (load) {
        CHECK(host.load(*load, &why));
    } else {
        const auto fleets = gs->fleets_at(2, 1);
        CHECK(!fleets.empty());
        if (fleets.empty()) return out;
        CHECK(gs->move_fleet(1, fleets.front(), 1) == commands::RejectReason::None);
    }
    if (first) {
        out.issued = first->issued;
        out.started = first->started;
    }
    const auto corvette = type_of(d, "S10_Corvette");
    const auto k = static_cast<int>(k_ai);
    objects::ObjectId ship = objects::kNoObjectId;
    mv::V2 before, goal;
    bool on = true;
    while (static_cast<int>(host.frame()) < kDivertTicks) {
        host.tick_once();
        const auto tick = static_cast<int>(host.frame());
        auto* battle = battles.battle();
        auto* ai = battles.tactical_ai();
        if (!battle || !ai || battle->finished()) continue;
        if (ship == objects::kNoObjectId) {
            const auto& st = host.tactical()->primary();
            for (const auto h : st.all_objects())
                if (st.owner(h) == 0 && st.type(h) == corvette) ship = st.id(h);
        }
        const auto view = battle->movement().view(ship);
        out.moved |= view.has_goal;
        if (!first) {
            ai->lane_sync();
            const auto* state = ai->world().object_bridge().find_state(ship);
            const int importance = state ? state->importance : 0;
            if (state && state->max_speed_override > 0) out.events = static_cast<int>(state->max_speed_override);
            if (!out.issued && importance == 1) out.issued = tick;
            on = importance == 1;
        }
        if (!out.issued) continue;
        if (tick < out.issued + k) {
            CHECK(on && battle->movement_locked(ship) == (c == DivertCase::Rejected && tick > out.issued));
            before = view.goal;
        } else if (tick == out.issued + k) {
            goal = view.goal;
            // #2620: its place is taken before it plans its path, so it makes for another one on the same diversion
            if (c == DivertCase::Taken)
                TacticalBattleTestAccess::movement(*battle).space().add_static(-900, goal, 100.0f, mv::kSpaceStatic);
            if (c == DivertCase::Rejected) {
                CHECK(goal.x == before.x && goal.y == before.y);
                CHECK(TacticalBattleTestAccess::abilities(*battle).lock_movement(ship, false, battle->frame()));
            } else {
                out.started = tick;
                CHECK(on && view.has_goal && battle->movement_locked(ship));
                CHECK(goal.x != before.x && goal.x < kDivertOutside);
            }
        } else if (!first) {
            const bool running = c != DivertCase::Rejected && view.has_goal && view.order_goal == goal;
            out.aside |= running && !(view.goal == goal);
            if (!running && !out.ended) out.ended = tick;
            CHECK(!running || battle->movement_locked(ship));
            CHECK(running ? on : !on || tick < out.ended + 3);  // the plan's threads run every third tick
        }
        if (tick == out.issued && c == DivertCase::Rejected)
            CHECK(TacticalBattleTestAccess::abilities(*battle).lock_movement(ship, true, battle->frame()));
        if (out.started && tick == out.started + 5 && c == DivertCase::Replaced) {
            mv::MoveOrder o;
            o.units = {ship};
            o.destination = {2000, 1500};
            TacticalBattleTestAccess::movement(*battle).move(o, host.random().synced(), battle->frame());
        }
        if (!load && tick == out.issued) CHECK(host.save(out.queued, &why));
        if (!load && out.started && tick == out.started + 3) CHECK(host.save(out.moving, &why));
    }
    auto* ai = battles.tactical_ai();
    CHECK(ai);
    if (!ai) return out;
    ai->lane_sync();
    for (const auto& e : ai->world().lua_errors()) std::printf("  %s\n", e.c_str());
    CHECK(ai->world().lua_errors().empty());
    const auto* state = ai->world().object_bridge().find_state(ship);
    out.events = state && state->max_speed_override > 0 ? static_cast<int>(state->max_speed_override) : 0;
    out.log = host.crc_log();
    return out;
}
}  // namespace

void test_ai_lane_divert() {
    const auto d = divert_data();
    const uint64_t reads = ai_lane_live_reads();
    for (const uint32_t k_ai : {1u, 4u}) {
        for (const auto c : {DivertCase::Idle, DivertCase::Moving, DivertCase::Replaced, DivertCase::Rejected, DivertCase::Ordinary, DivertCase::Taken}) {
            const DivertRun serial = run_divert(*d, c, k_ai);
            std::printf("  %s k_ai=%u: issued %d, started %d, ended %d, %d event(s)\n", kDivertPlans[static_cast<size_t>(c)], k_ai,
                        serial.issued, serial.started, serial.ended, serial.events);
            const bool diverted = c != DivertCase::Rejected && c != DivertCase::Ordinary;
            CHECK((serial.issued > 0) == (c != DivertCase::Ordinary));
            CHECK((serial.started > 0) == diverted);
            CHECK(serial.moved && serial.events == (diverted ? 1 : 0));
            if (diverted) CHECK(serial.ended > serial.started);
            CHECK(serial.aside == (c == DivertCase::Taken));
            const uint64_t jobs = ai_lane_counts().threaded_jobs;
            const DivertRun threaded = run_divert(*d, c, k_ai, &serial);
            CHECK(ai_lane_counts().threaded_jobs > jobs);
            CHECK(!first_divergence(serial.log, threaded.log).diverged && threaded.events == serial.events);
            if (!diverted || c == DivertCase::Taken) continue;  // a save does not hold the test's obstacle
            for (const SaveFile* save : {&serial.queued, &serial.moving}) {
                const DivertRun loaded = run_divert(*d, c, k_ai, &serial, save);
                CHECK(loaded.events == 1 && !loaded.log.records.empty());
                if (!loaded.log.records.empty() && !serial.log.records.empty())
                    CHECK(loaded.log.records.back() == serial.log.records.back());
            }
        }
    }
    CHECK(ai_lane_live_reads() == reads);
    const DivertRun live = run_divert(*d, DivertCase::Taken, 0);  // without the lane
    CHECK(live.aside && live.ended > live.started && live.events == 1);
}

void test_ai_station_hooks() {
    const char* prefix = g_temp_prefix;
    g_temp_prefix = "alamo_sim_battle_ai_tests_816_station";
    auto d = make_data({.prod = true}, {.types = special_station_types, .hardpoints = special_hardpoints});  // the star bases carry DUMMY_STAR_BASE here
    g_temp_prefix = prefix;
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 2026;
    cfg.players = 4;
    SimHost host(d->types, js, cfg);
    galactic::GalacticSim* gs = host.start_galactic(d->rules, make_setup(*d, false));
    CHECK(gs != nullptr);
    if (!gs) return;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 3000;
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
    ai::AiDefinitions defs;
    ai::EquationSet eqs;
    const TacticalAiSetup ts = hook_test_setup(*d, defs, eqs);
    const objects::TypeIndex base_t = d->types.resolve_name("S10_Star_Base_1");
    bool checked = false, saw_special = false;
    for (uint64_t t = 0; t < 4000 && !checked; ++t) {
        host.tick_once();
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm || b->frame() < 3) continue;
        const objects::ObjectStore& st = tm->primary();
        const tc::CombatSystem& cs = b->combat();
        objects::ObjectId station = objects::kNoObjectId;
        for (const objects::ObjectHandle h : st.all_objects())
            if (st.alive(h) && st.type(h) == base_t) station = st.id(h);
        if (station == objects::kNoObjectId) break;
        const float ready = cs.special_weapon_readiness(station);
        saw_special = saw_special || ready >= 0.0f;
        if (ready < 0.0f) continue;  // the binding asks for the fire only when ready; the hook itself tests range and target
        objects::ObjectId target = objects::kNoObjectId, own = objects::kNoObjectId;
        for (size_t i = 0; i < cs.unit_count(); ++i) {
            const objects::ObjectId u = cs.unit_id_at(i);
            if (target == objects::kNoObjectId && cs.special_weapon_can_fire(station, u)) target = u;
            if (own == objects::kNoObjectId && u != station && cs.alive(u) && cs.owner(u) == cs.owner(station)) own = u;
        }
        if (target == objects::kNoObjectId) continue;
        const objects::ObjectHandle sh = st.find(station), th = st.find(target);
        {  // lane on first (the battle unchanged by it): the capture's answers, the fire queued
            TacticalAiSetup tl = ts;
            tl.ai_lane = true;
            BattleAi al(*b, *tm, host, tl);
            lua::ObjectBridge& br = al.world().object_bridge();
            CHECK(br.script_hooks && br.script_hooks->station_readiness && br.script_hooks->station_fire);
            if (!br.script_hooks || !br.script_hooks->station_readiness || !br.script_hooks->station_fire) break;
            const uint64_t reads_before = ai_lane_live_reads();
            uint64_t fires = 0;
            al.run_as_lane([&] {
                const objects::ObjectStore& vs = al.world().view_store();
                CHECK(br.script_hooks->station_readiness(vs.find(station)) == ready);
                CHECK(ai_lane_live_reads() == reads_before);  // no live battle read
#ifdef NDEBUG  // a write outside an AI job asserts in a Debug build
                CHECK(br.script_hooks->station_fire(vs.find(station), vs.find(target), cs.owner(station)));
                ++fires;
                if (own != objects::kNoObjectId) {
                    CHECK(!br.script_hooks->station_fire(vs.find(station), vs.find(own), cs.owner(station)));
                    ++fires;
                }
#endif
            });
            // each fire is a queued lane write; run_as_lane opens no AI job, so each counts as a write outside one
            const char* first = nullptr;
            CHECK(ai_lane_live_reads(&first) == reads_before + fires);
            CHECK(cs.ordered_target(station) != target);  // queued, not applied
        }
        {  // lane off: the combat system's answers, and the order
            BattleAi ai(*b, *tm, host, ts);
            lua::ScriptHooks* k = ai.world().object_bridge().script_hooks;
            CHECK(k && k->station_readiness && k->station_fire);
            if (!k || !k->station_readiness || !k->station_fire) break;
            CHECK(k->station_readiness(sh) == ready);
            if (own != objects::kNoObjectId) CHECK(!k->station_fire(sh, st.find(own), cs.owner(station)));
            CHECK(k->station_fire(sh, th, cs.owner(station)));
            CHECK(cs.ordered_target(station) == target);
        }
        std::printf("  station %d special weapon ready %.2f: fired at %d (frame %u)\n", static_cast<int>(station),
                    static_cast<double>(ready), static_cast<int>(target), b->frame());
        checked = true;
    }
    CHECK(saw_special);
    CHECK(checked);
}
}  // namespace bo3split
