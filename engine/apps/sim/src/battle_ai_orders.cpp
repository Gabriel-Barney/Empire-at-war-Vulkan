#include "battle_ai_impl.hpp"

#include <algorithm>

#include "alamo/commands/port_subtypes.hpp"
#include "alamo/lua/object_bridge.hpp"
#include "alamo/sim/game_modes.hpp"
#include "alamo/sim/sim_host.hpp"
#include "alamo/tactical/combat/combat_system.hpp"

namespace alamo::sim {

using battle_ai_detail::le32;

// ---- order execution ----------------------------------------------------------------------------------------------

// ---- object-goal follow (A1_READINGS §33.4, rule §33.5.2) ----------------------------------------------------

void BattleAi::follow_drop(const std::vector<objects::ObjectId>& units) {
    for (ObjectFollow& f : follows_.records)
        f.units.erase(std::remove_if(f.units.begin(), f.units.end(),
                                     [&units](objects::ObjectId id) { return std::find(units.begin(), units.end(), id) != units.end(); }),
                      f.units.end());
    // A queued waypoint can replace a guard from inside guard_follow_step. Drop the units now,
    // but keep the records in place until follow_service releases its references and iterators.
    if (!follows_.servicing) follows_.prune();
}

void BattleAi::FollowOrders::prune() {
    std::erase_if(records, [](const ObjectFollow& f) { return f.units.empty(); });
}

void BattleAi::follow_add(const std::vector<objects::ObjectId>& units, objects::ObjectId target, float x, float y, float threat,
                          FollowKind kind) {
    if (units.empty()) return;
    const TacticalBattle::Unit* lead = b_->unit_by_id(units.front());
    ObjectFollow f;
    f.units = units;
    f.target = target;
    f.gx = x;
    f.gy = y;
    // 0x4192b0: the displacement threshold is half the lead's base range, capped for a guard in either mode.
    f.r = lead ? 0.5f * lead->range : 0.0f;
    if (kind == FollowKind::Guard) {
        const auto& c = b_->movement().constants();
        if (b_->is_space() && lead) f.r = 0.5f * b_->combat().base_attack_range_of(lead->id);
        f.r = std::min(f.r, b_->is_space() ? c.space_guard_range : c.land_guard_range);
    }
    f.threat = threat;
    f.kind = kind;
    f.next = b_->frame() + 30;  // the formation update runs at most once per FPS frames
    follows_.records.push_back(std::move(f));
}

void BattleAi::follow_retry_at(objects::ObjectId target, uint32_t frame) {
    if (!follows_.records.empty() && follows_.records.back().target == target) follows_.records.back().next = frame;
}

void BattleAi::stale_target() { ++stale_; }

void BattleAi::order_refused(objects::ObjectId unit) { facts_.refused_record().push_back(static_cast<int32_t>(unit)); }

void BattleAi::follow_service() {
    follows_.servicing = true;
    const objects::ObjectStore& st = mode_->primary();
    for (ObjectFollow& f : follows_.records) {
        f.units.erase(std::remove_if(f.units.begin(), f.units.end(),
                                     [this](objects::ObjectId id) {
                                         const TacticalBattle::Unit* u = b_->unit_by_id(id);
                                         return !u || !u->alive || u->retreated || !u->movable;
                                     }),
                      f.units.end());
        const objects::ObjectHandle th = st.find(f.target);
        const TacticalBattle::Unit* tu = b_->unit_by_id(f.target);
        if (!st.alive(th) || (tu && (!tu->alive || tu->retreated))) f.units.clear();  // signal 0x10: the goal ends
        if (f.units.empty()) continue;
        // a land guard's formation step runs every tick (C 3), its re-path / re-check on the 30-frame timer
        if (f.kind == FollowKind::Guard && !b_->is_space()) {
            guard_follow_step(f, st.position(th));
            continue;
        }
        if (b_->frame() < f.next) continue;
        const bool ships = f.kind == FollowKind::SpaceAttack && b_->is_space();
        f.next = b_->frame() + (ships ? std::max(1u, b_->movement().constants().movement_reevaluation_frame_count) : 30u);
        // cmb1 t01 (FIGHTER_FLYING §4.11 B 3 [H]): while an auto attack block is on top of the object block, the follow
        // (0x4192b0 step 3) is skipped; the block's own checks run (TacticalBattle::land_engage_service)
        if (!b_->is_space() && b_->land_auto_pushed(f.units.front())) continue;
        // [port] the object's goal point (0x583150) is read as its position; the path copy of a moving object (0x40dbc0)
        // is the same re-path.
        const Vec3 tp = st.position(th);
        const float dx = tp.x - f.gx, dy = tp.y - f.gy;
        if (ships) {
            b_->plan_space_attack(*mode_, f.units, f.target, host_->random().synced(), TacticalBattle::SpaceAttackPlan::Follow);
            continue;
        }
        if (f.kind == FollowKind::Guard) {
            using Plan = TacticalBattle::SpaceGuardPlan;
            const bool moving = b_->movement().view(f.units.front()).has_goal;
            const Plan plan = moving && dx * dx + dy * dy > f.r * f.r ? Plan::Follow : Plan::Recheck;
            if (b_->plan_space_guard(*mode_, f.units, f.target, tp, host_->random().synced(), plan)) {
                f.gx = tp.x;
                f.gy = tp.y;
            }
            continue;
        }
        if (dx * dx + dy * dy <= f.r * f.r) {
            continue;
        }
        // mcx6 t06 (legacy docs/re/LUA_API.md "Readers of UnitAI +0x38" 2, FIGHTER_FLYING §4.11 E): members[0]'s UNIT_AI vetoes the
        // re-path (0x4f5780) while its attack-positioning flag is set (Keep_Moving_In_Battle: unset in FoC, not read).
        // [port] a TEAM member holds no UNIT_AI of its own here: its container's flag is read. Space never sets it.
        if (!b_->is_space()) {
            const objects::ObjectId lead = f.units.front();
            const objects::ObjectHandle lh = st.find(lead);
            const objects::ObjectHandle ch = st.exists(lh) ? st.container(lh) : objects::ObjectHandle{};
            if (attack_positioning(lead) || (st.exists(ch) && attack_positioning(st.id(ch)))) continue;  // #634: lane on, the copy
        }
        f.gx = tp.x;
        f.gy = tp.y;
        // s78n t20 fix (MOVEMENT 4.3.1 item 2): the follow stands for the formation's re-path of a kind-3 goal
        // (0x4192b0) - no destination check. (s78n t26 review round 2: Move_To(object) adds no follow, it is kind 1.)
        b_->ai_follow_move(*mode_, f.units, tp, f.threat, host_->random().synced());
    }
    follows_.servicing = false;
    follows_.prune();
}

// cmb1 t04 (FIGHTER_FLYING §4.11 A / C 3 / G 1, BKR2 Q6 [H]): one formation step of a land guard follow (the
// guard block's object f.target; tp its position). A re-plan is the guard block's (MOVEMENT §4.3.2 item 8: items 6 / 7 again,
// the slot and the formations kept; TacticalBattle::land_attack_order guard, replan).
//   - an auto attack block on top (land_engage_service): nothing - step 3 is skipped while it is the top;
//   - arrived (no mover has a goal) and the object hidden for the lead's owner or stealthed against its type (C 3, state 3,
//     every step): P = the guard's last-observed point (LandFormationRecord::seen), d = 2-D |L - P| (L the movers' centroid):
//     d >= 40 -> the plan toward P now; d < 40 -> a position guard at L (flags 0x02 kept: the record's goal L, no object;
//     every unit's attack order and attack goal cleared, the movement's attack block dropped, the plan to L), the follow ends;
//   - every 30 frames (F +0x1d8), moving (0x4192b0 step 3, no fog test): D = |recorded goal - P| > R (R = min(half the lead's
//     range, Land_Guard_Range 150), G 1) -> re-plan toward P (P the last-observed point, below);
//   - every 30 frames, arrived (0x410a60 with a guard top: a is always true): a mover's lead with TARGETING out of its max
//     range or inside its min range of the object, or with its line of fire blocked (0x40edd0: CombatSystem::can_hit) ->
//     re-plan toward P. A collision-owned top record (pushed path) waits.
void BattleAi::guard_follow_step(ObjectFollow& f, Vec3 tp) {
    const objects::ObjectStore& st = mode_->primary();
    if (b_->land_auto_pushed(f.units.front())) return;
    std::vector<objects::ObjectId> movers;
    bool moving = false, pushed = false, failed = false;
    for (const objects::ObjectId id : f.units) {
        const objects::ObjectId m = b_->attack_mover(id);
        if (!b_->movement_system()->has_unit(m) || std::find(movers.begin(), movers.end(), m) != movers.end()) continue;
        movers.push_back(m);
        const mv::UnitView v = b_->movement_system()->view(m);
        moving = moving || v.has_goal;
        pushed = pushed || v.pushed;
        failed = failed || v.failed;
    }
    if (movers.empty()) return;
    // cmb2 t03 (BKR2 Q7 item 6 [H]): after a failed plan the formation is in state 0 until 2 x FPS < now - the failure
    // frame (f.next, stamped by replan below): no C 3, no check
    if (failed && !moving && b_->frame() < f.next) return;
    const objects::ObjectId lead_id = b_->attack_lead(movers.front());
    const TacticalBattle::Unit* lead = lead_id == objects::kNoObjectId ? nullptr : b_->unit_by_id(lead_id);
    if (!lead) return;
    SimRng& rng = host_->random().synced();
    const auto replan = [&](Vec3 goal) {
        f.gx = goal.x;
        f.gy = goal.y;
        // cmb2 t03 (BKR2 Q7 item 6 [H]): a failed plan keeps the guard block; the next try waits until 2 x FPS < now - frame
        if (b_->land_attack_order(*mode_, f.units, f.target, goal, mv::kMoveFlagGuardMove, true, rng, true) ==
            TacticalBattle::AttackPlan::Failed)
            f.next = b_->frame() + 61;
    };
    // BKR2 Q6 [H] (review): every plan, re-path and C 3 test reads the guard's last-observed point P - seen: the object's
    // position (tp); hidden for the lead's owner: frozen (LandFormationRecord::seen); stealthed against the lead's type: the
    // formation lead's position (the mover nearest the movers' centroid L, strict <, the first wins)
    mv::V2 L{0.0f, 0.0f};
    for (const objects::ObjectId m : movers) L = L + b_->movement_system()->view(m).pos;
    L = L * (1.0f / static_cast<float>(movers.size()));
    bool hidden = false, stealthed = false;
    b_->attack_target_unseen(st, *lead, f.target, hidden, stealthed);
    Vec3 P = tp;
    if (hidden) {
        if (const LandFormationRecord* r = b_->land_formation(movers.front())) P = r->seen;
    } else if (stealthed) {
        objects::ObjectId near = movers.front();
        float best = 3.0e38f;
        for (const objects::ObjectId m : movers) {
            const mv::V2 q = b_->movement_system()->view(m).pos;
            const float dd = (q.x - L.x) * (q.x - L.x) + (q.y - L.y) * (q.y - L.y);
            if (dd < best) {
                best = dd;
                near = m;
            }
        }
        const objects::ObjectId nl = b_->attack_lead(near);
        const TacticalBattle::Unit* nu = nl == objects::kNoObjectId ? nullptr : b_->unit_by_id(nl);
        P = nu ? st.position(nu->h) : Vec3{b_->movement_system()->view(near).pos.x, b_->movement_system()->view(near).pos.y, 0.0f};
    }
    if (!moving && !pushed) {
        if (hidden || stealthed) {
            const float dx = L.x - P.x, dy = L.y - P.y;
            if (dx * dx + dy * dy >= 40.0f * 40.0f) {
                f.next = b_->frame() + 30;
                ++b_->stats_rw().guard_unseen_plans;
                replan(P);
                return;
            }
            b_->ai_guard_drop(*mode_, movers, L, rng);
            ++b_->stats_rw().guard_unseen_drops;
            f.units.clear();
            return;
        }
    }
    if (b_->frame() < f.next) return;
    f.next = b_->frame() + 30;
    // #490 (0x4192b0 step 3): a guard top with shift-queued waypoints below it lasts only while G moves - dropped, those
    // movers walk on and leave this follow (the others keep it)
    if (const std::vector<objects::ObjectId> popped = b_->land_guard_pop(*mode_, movers, f.target, rng); !popped.empty()) {
        std::erase_if(f.units, [&](objects::ObjectId id) {
            return std::find(popped.begin(), popped.end(), b_->attack_mover(id)) != popped.end();
        });
        return;
    }
    if (moving) {
        const float dx = P.x - f.gx, dy = P.y - f.gy;
        if (dx * dx + dy * dy <= f.r * f.r) return;
        ++b_->stats_rw().guard_repaths;
        replan(P);
        return;
    }
    if (pushed) return;
    // a TEAM container object is tested through a member (§4.11 D 7: the viewer's TARGETING pick; [port] its first live one)
    const objects::ObjectId tgt = b_->movement_system()->is_land_team_container(f.target) ? b_->attack_lead(f.target) : f.target;
    if (tgt == objects::kNoObjectId) return;
    for (const objects::ObjectId m : movers) {
        const objects::ObjectId id = b_->attack_lead(m);
        if (id == objects::kNoObjectId || !b_->combat_system()->has_unit(id)) continue;
        const tactical::combat::CanHit c = b_->attack_can_hit(id, tgt);
        if (c == tactical::combat::CanHit::Yes || c == tactical::combat::CanHit::NoTarget) continue;
        ++b_->stats_rw().guard_rechecks;
        replan(P);
        return;
    }
}

// S7 t26 (AI_TACTICAL §7.3.3 item 2, A1_READINGS §33.3): the orders executed here (group / unit moves, MoveToObject, attack,
// the Lua object orders Move_To / Attack_Move / Guard_Target / Stop) raise signal 0xb on each unit they take (TEAM
// containers: their members; the world adds the container), which ends the Activate_Ability blocks waiting on it.
// raised through TacticalBattle::raise_order_replaced, as the human commands and the story orders are.

void BattleAi::order_signals(uint8_t player, const cmd::EventData& ev) {
    using T = cmd::EventType;
    std::vector<uint32_t> wire;
    switch (ev.type()) {
        case T::MoveToPositionFacing: wire = ev.ids("units"); break;
        case T::MoveToObject: wire = ev.ids("movers"); break;
        case T::Attack: wire = ev.ids("attackers"); break;
        case T::PortExtension: {
            const uint32_t sub = ev.u("subtype");
            const auto b = ev.bytes_view("data");
            if (sub < lua::kLuaOrderSubtype || sub > lua::kLuaOrderSubtype + 0xFFu || b.size() < lua::kLuaOrderPayloadBytes) return;
            const auto order = static_cast<lua::LuaOrder>(sub - lua::kLuaOrderSubtype);
            if (order != lua::LuaOrder::MoveTo && order != lua::LuaOrder::AttackMove && order != lua::LuaOrder::Guard &&
                order != lua::LuaOrder::Stop)
                return;
            wire.push_back(le32(b, 0));
            for (size_t off = lua::kLuaOrderPayloadBytes; off + 4 <= b.size(); off += 4) wire.push_back(le32(b, off));
            break;
        }
        default: return;
    }
    std::vector<objects::ObjectId> done;
    for (const uint32_t w : wire)
        for (const objects::ObjectId id : b_->team_units(*mode_, player, w))
            if (std::find(done.begin(), done.end(), id) == done.end()) done.push_back(id);
    b_->raise_order_replaced(done);  // every listener (this world, the story bridge)
}

cmd::RejectReason BattleAi::execute(uint8_t player, const cmd::EventData& ev) {
    facts_.refused_record().clear();  // #634: lane code its own record
    facts_.wrote();  // ref5 t07
    if (world_ && world_->ai_lane()) {  // queued for the batch due N + k_ai
        // sp3 slice 4c: an event execute_order does not act on is not run from the AI side either
        if (!lane_batched(ev)) {
            cmd::record_rejection(ev, cmd::RejectReason::Unhandled);
            return cmd::RejectReason::Unhandled;
        }
        const cmd::RejectReason p = predict_order(player, ev);
        if (p == cmd::RejectReason::None) {
            cmd::Command c = lane_command(player);
            c.payload = ev;
            lane_job_.batch.push_back(std::move(c));  // visible when the job is collected
        } else cmd::record_rejection(ev, p);
        return p;
    }
    const cmd::RejectReason result = execute_live(player, ev);
    if (result != cmd::RejectReason::None) cmd::record_rejection(ev, result);
    return result;
}

cmd::RejectReason BattleAi::script_order(uint8_t player, const cmd::EventData& ev) {
    lane_sync();
    const auto result = b_->script_order(*mode_, player, ev, host_->random().synced(), this);
    if (result != cmd::RejectReason::Unhandled) count_executed(ev, result);
    return result;
}

cmd::RejectReason BattleAi::execute_live(uint8_t player, const cmd::EventData& ev) {
    const cmd::RejectReason r = execute_order(player, ev);
    if (r == cmd::RejectReason::None) order_signals(player, ev);
    count_executed(ev, r);
    return r;
}

void BattleAi::count_executed(const cmd::EventData& ev, cmd::RejectReason r) {
    std::string key(ev.def().name);
    if (ev.type() == cmd::EventType::PortExtension) key += "." + std::to_string(ev.u("subtype") & 0xFFu);
    auto& e = executed_[key + (r == cmd::RejectReason::None ? "" : std::string(" ") + std::string(cmd::reject_reason_name(r)))];
    ++(r == cmd::RejectReason::None ? e.first : e.second);
}

cmd::RejectReason BattleAi::execute_order(uint8_t player, const cmd::EventData& ev) {
    // #147: the battle's one order entry; with this issuer it runs the AI's order rules (TacticalBattle::ai_order)
    return b_->apply_order(*mode_, player, ev, {}, host_->random().synced(), this);
}

}  // namespace alamo::sim
