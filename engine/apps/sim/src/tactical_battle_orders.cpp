#include "tactical_battle_internal.hpp"
#include "alamo/sim/reinforcement.hpp"
#include "alamo/core/frames.hpp"

namespace alamo::sim {

void TacticalBattle::set_fleet_cohesion(uint8_t player, bool tight) {
    fleet_state_.set_cohesion(player, tight);
}

// [port] fleet cohesion: only the player's own UI moves (flag 0x04) follow the setting; AI / Lua / script moves send 0.
bool TacticalBattle::cohesion_for(uint8_t player, uint8_t move_flags) const {
    return (move_flags & mv::kMoveFlagPlayerOrder) != 0 && fleet_cohesion(player);
}

cmd::RejectReason TacticalBattle::order_move(TacticalMode& mode, uint8_t player, std::span<const objects::ObjectId> units, float x,
                                             float y, SimRng& rng, float facing_deg, bool attack_move, bool queued,
                                             uint8_t move_flags, bool switch_locomotor) {
    using R = cmd::RejectReason;
    if (finished_ || !movement_) return R::NotAllowed;
    const auto own = owned_units<Unit>(mode.primary(), player, units, [this](objects::ObjectId id) { return unit_by_id(id); }, true);
    if (own.empty()) return R::InvalidUnit;
    if (!std::isfinite(x) || !std::isfinite(y)) return R::InvalidPosition;
    std::vector<objects::ObjectId> ids;
    for (const Unit* u : own) ids.push_back(u->id);
    if (abilities_)  // OI abilities: order cancel 0x38f5d0 (BARRAGE / LUCKY / ION / HUNT off on a new order)
        for (const objects::ObjectId id : ids) {
            abilities_->order_cancel(id, frame_);
            // mcx4 (MCX4_T10_RE_ANSWERS §13, move order 0x4f6b60): Terminate_Effect_On_Move_Command specials end now
            abilities_->move_ordered(id, frame_);
        }
    drop_locked(ids);  // OI follow-up t03: the group move leaves locked units out (after the cancel, §28.9)
    if (ids.empty()) return R::None;
    if (!queued) {
        fleet_state_.clear_queues(ids);
        raise_order_replaced(ids);  // signal 0xb
        exec_move(mode, ids, x, y, rng, facing_deg, attack_move, move_flags, switch_locomotor, kNoObjectId,
                  cohesion_for(player, move_flags));
        return R::None;
    }
    // MOVEMENT §6.2: the swap comes first, then the waypoint queue (each swapped unit continues its re-issued order).
    if (switch_locomotor)
        for (const objects::ObjectId id : ids) movement_->use_secondary_locomotor(id, true);
    const tactical::Aabb& bb = mode.bounds();
    // s78f t02 (MOVEMENT §6.2, FIGHTER_FLYING §4.11 B 1): a space fighter whose squadron (or own) formation exists takes the
    // shift-queued move into its block stack (the waypoint append 0x420f70: inserted at the bottom with 0x04, run after
    // everything queued; a guard above it ends once its object stops) instead of the host's order queue [port: Gabriel's
    // queue keeps the other units].
    if (space_) {
        std::vector<objects::ObjectId> wp, rest;
        for (const objects::ObjectId id : ids) {
            const Unit* u = unit_by_id(id);
            const bool fighter = u && movement_->has_unit(id) && movement_->view(id).locomotor == mv::LocomotorKind::Fighter;
            if (fighter && movement_->fighter_formation(fighter_key(*u))) wp.push_back(id);
            else rest.push_back(id);
        }
        if (!wp.empty()) {
            mv::MoveOrder o;
            o.units = wp;
            o.flags = static_cast<uint8_t>(move_flags | mv::kMoveFlagQueue | (attack_move ? mv::kMoveFlagAttackMove : 0));
            o.destination = {std::clamp(x, bb.min.x, bb.max.x), std::clamp(y, bb.min.y, bb.max.y)};
            if (std::isfinite(facing_deg)) o.facing_deg = facing_deg;
            o.waypoint = true;
            movement_->move(o, rng, frame_);
            // s78f review: the block went into the formation's stack (it does not replace the current order); the host
            // record (fighter_order) is only created when missing, and then mirrors the stack (fighter_sync).
            std::vector<objects::ObjectId> fresh;
            for (const objects::ObjectId id : wp)
                if (const Unit* u = unit_by_id(id); u && !fighter_formation(fighter_key(*u))) fresh.push_back(id);
            if (!fresh.empty())
                fighter_order(fresh, o.flags, Vec3{o.destination.x, o.destination.y, 0.0f});
        }
        ids = std::move(rest);
        if (ids.empty()) return R::None;
    }
    // #489 (FIGHTER_FLYING §4.11 B 1, MOVEMENT §6.2): a land mover whose formation runs a move takes the shift-queued move into
    // its block stack (land_waypoint_append); the others keep the host's order queue.
    if (!space_) {
        ids = land_waypoint_append(mode, ids, x, y, facing_deg,
                                   static_cast<uint8_t>(move_flags | (attack_move ? mv::kMoveFlagAttackMove : 0)));
        if (ids.empty()) return R::None;
    }
    QueuedOrder q;
    q.kind = QueuedOrder::Kind::Move;
    q.player = player;
    q.x = std::clamp(x, bb.min.x, bb.max.x);
    q.y = std::clamp(y, bb.min.y, bb.max.y);
    if (std::isfinite(facing_deg)) q.facing = facing_deg;
    q.attack_move = attack_move;
    q.flags = move_flags;
    const std::vector<objects::ObjectId> now = enqueue(ids, q);
    raise_order_replaced(now);  // the units that start it now
    if (!now.empty())
        exec_move(mode, now, q.x, q.y, rng, q.facing, attack_move, move_flags, false, kNoObjectId,
                  cohesion_for(player, move_flags));
    return R::None;
}

cmd::RejectReason TacticalBattle::order_facing(TacticalMode& mode, uint8_t player, std::span<const objects::ObjectId> units,
                                               float facing_deg, SimRng& rng) {
    using R = cmd::RejectReason;
    if (finished_ || !movement_) return R::NotAllowed;
    if (!std::isfinite(facing_deg)) return R::InvalidPosition;
    const objects::ObjectStore& st = mode.primary();
    const auto own = owned_units<Unit>(st, player, units, [this](objects::ObjectId id) { return unit_by_id(id); }, true);
    if (own.empty()) return R::InvalidUnit;
    for (const Unit* u : own) {
        if (abilities_) abilities_->order_cancel(u->id, frame_);
        if (movement_locked(u->id)) continue;  // OI follow-up t03: the refused move path (§28.9 [M])
        raise_order_replaced(u->id);  // S7 t31 [M: as Turn_To_Face 0x581cd0]
        team_attack_drop(std::span<const objects::ObjectId>(&u->id, 1));  // s78n t20 review: the attack block ends too
        const Vec3 p = st.position(u->h);
        mv::MoveOrder o;
        o.units = {u->id};
        o.destination = {p.x, p.y};
        o.facing_deg = facing_deg;
        movement_->move(o, rng, frame_);
        fighter_order(o.units, 0, Vec3{p.x, p.y, 0.0f});  // S7 t22
    }
    return R::None;
}

cmd::RejectReason TacticalBattle::order_attack(TacticalMode& mode, uint8_t player, std::span<const objects::ObjectId> units,
                                               objects::ObjectId target, SimRng& rng, int32_t hardpoint, bool queued) {
    using R = cmd::RejectReason;
    if (finished_ || !combat_) return R::NotAllowed;
    const objects::ObjectStore& st = mode.primary();
    const Unit* t = unit_by_id(target);
    // q6: a TEAM container is a valid target on its own (A1_READINGS §33.2.1 row 1; TeamAttack in tactical_battle.hpp)
    const Container* ct = t ? nullptr : team_target(target);
    if (ct ? !combat_->is_enemy(player, st.owner(ct->h)) : (!t || !t->alive || t->retreated || !combat_->is_enemy(player, st.owner(t->h))))
        return R::InvalidTarget;
    const int32_t hp = (t && hardpoint >= 0 && static_cast<uint32_t>(hardpoint) < combat_->hardpoint_count(t->id)) ? hardpoint : -1;
    std::vector<objects::ObjectId> ids;
    for (const Unit* u : owned_units<Unit>(st, player, units, [this](objects::ObjectId id) { return unit_by_id(id); }, false))
        if (u->id != target && combat_->has_unit(u->id)) ids.push_back(u->id);
    if (ids.empty()) return R::InvalidUnit;
    if (abilities_)  // OI abilities: order cancel 0x38f5d0
        for (const objects::ObjectId id : ids) abilities_->order_cancel(id, frame_);
    if (!queued) {
        fleet_state_.clear_queues(ids);
        raise_order_replaced(ids);  // signal 0xb
        team_attack_drop(ids);  // q6
        exec_attack(mode, ids, target, hp, rng);
        return R::None;
    }
    QueuedOrder q;
    q.kind = QueuedOrder::Kind::Attack;
    q.player = player;
    q.target = target;
    q.hardpoint = hp;
    const std::vector<objects::ObjectId> now = enqueue(ids, q);
    raise_order_replaced(now);  // S7 t31
    team_attack_drop(now);  // q6
    if (!now.empty()) exec_attack(mode, now, target, hp, rng);
    return R::None;
}

cmd::RejectReason TacticalBattle::order_move_to_object(TacticalMode& mode, uint8_t player, std::span<const objects::ObjectId> units,
                                                       objects::ObjectId target, SimRng& rng, bool attack_move, bool queued) {
    using R = cmd::RejectReason;
    if (finished_ || !movement_) return R::NotAllowed;
    const objects::ObjectStore& st = mode.primary();
    const objects::ObjectHandle th = st.find(target);
    if (!st.alive(th)) return R::InvalidTarget;
    std::vector<objects::ObjectId> movers;
    movers.reserve(units.size());
    for (const objects::ObjectId id : units)
        if (id != target) movers.push_back(id);
    const Vec3 p = st.position(th);
    if (!queued) return order_move(mode, player, movers, p.x, p.y, rng, mv::kNoFacing, attack_move, false);
    const auto own = owned_units<Unit>(st, player, movers, [this](objects::ObjectId id) { return unit_by_id(id); }, true);
    if (own.empty()) return R::InvalidUnit;
    std::vector<objects::ObjectId> ids;
    for (const Unit* u : own) ids.push_back(u->id);
    QueuedOrder q;
    q.kind = QueuedOrder::Kind::MoveToObject;
    q.player = player;
    q.target = target;
    q.x = p.x;  // the target's position at issue (marker); the move goes to where it is at start
    q.y = p.y;
    q.attack_move = attack_move;
    const std::vector<objects::ObjectId> now = enqueue(ids, q);
    raise_order_replaced(now);  // the MoveToObject executor raises 0xb
    if (!now.empty()) exec_move(mode, now, p.x, p.y, rng, mv::kNoFacing, attack_move);
    return R::None;
}

cmd::RejectReason TacticalBattle::order_stop(TacticalMode& mode, uint8_t player, std::span<const objects::ObjectId> units) {
    using R = cmd::RejectReason;
    if (finished_ || !movement_) return R::NotAllowed;
    const auto own = owned_units<Unit>(mode.primary(), player, units, [this](objects::ObjectId id) { return unit_by_id(id); }, false);
    if (own.empty()) return R::InvalidUnit;
    std::vector<objects::ObjectId> movers, all;
    for (const Unit* u : own) {
        all.push_back(u->id);
        if (u->movable) movers.push_back(u->id);
        if (combat_->has_unit(u->id)) {
            combat_->clear_order(u->id);
            combat_->set_attack_goal(u->id, tc::kNoObject);  // refixf t06
        }
    }
    fleet_state_.clear_queues(all);  // [port: Gabriel] Stop clears the queue
    team_attack_drop(all);  // q6
    fighter_order_clear(all);  // Stop leaves the formation [M]
    if (!movers.empty()) movement_->stop(movers);
    return R::None;
}

// ---- [port] fleet groups (fleet_groups.hpp; docs/DECISIONS.md "Fleet groups: exception to the current focus") ----

FleetUnitInfo TacticalBattle::fleet_unit_info(const objects::ObjectStore& store, objects::ObjectId id) const {
    FleetUnitInfo out;
    const auto it = std::lower_bound(units_.begin(), units_.end(), id, [](const Unit& u, objects::ObjectId v) { return u.id < v; });
    if (it == units_.end() || it->id != id || !it->alive || it->retreated || !it->movable || !movement_ || !movement_->has_unit(id))
        return out;
    const mv::UnitView v = movement_->view(id);
    out.valid = true;
    out.owner = store.owner(it->h);
    out.pos = v.pos;
    out.yaw_deg = v.yaw;
    out.max_speed = v.max_speed;
    out.has_goal = v.has_goal;
    return out;
}

cmd::RejectReason TacticalBattle::fleet_group_command(TacticalMode& mode, uint8_t player, std::span<const uint8_t> data,
                                                      std::span<const objects::ObjectId> selection) {
    using R = cmd::RejectReason;
    if (!fleet_state_.enabled || finished_ || !movement_) return R::NotAllowed;
    const std::optional<cmd::FleetGroupCommand> c = cmd::parse_fleet_group(data);
    if (!c) return R::Malformed;
    if (c->op == cmd::FleetGroupOp::AssignReserve) {  // #645: one of the issuer's reserves (the Reinforce pool), not the selection
        bool own = false;
        for (const Reserve& r : reserves(player)) own = own || static_cast<uint32_t>(r.galactic_id) == c->reserve;
        if (!own) return R::InvalidUnit;
        return fleet_state_.groups.assign_reserve(player, c->reserve, c->group);
    }
    std::vector<objects::ObjectId> ids;
    for (const Unit* u : owned_units<Unit>(mode.primary(), player, selection, [this](objects::ObjectId id) { return unit_by_id(id); }, true))
        ids.push_back(u->id);
    const objects::ObjectStore& st = mode.primary();
    return fleet_state_.groups.apply(player, *c, ids, [this, &st](objects::ObjectId id) { return fleet_unit_info(st, id); });
}

void TacticalBattle::fleet_order_move(TacticalMode& mode, uint8_t player, std::span<const objects::ObjectId> units, float x, float y,
                                      SimRng& rng, float facing_deg, bool attack_move, bool queued, uint8_t move_flags,
                                      std::vector<objects::ObjectId>& rest, uint32_t& moved) {
    moved = 0;
    rest.assign(units.begin(), units.end());
    if (!fleet_state_.enabled || finished_ || !movement_ || queued || !std::isfinite(x) || !std::isfinite(y)) return;
    const objects::ObjectStore& st = mode.primary();
    const FleetGroups::InfoFn info = [this, &st](objects::ObjectId id) { return fleet_unit_info(st, id); };
    std::vector<FleetGroups::LockedMove> moves;
    fleet_state_.groups.plan_move(player, units, {x, y}, facing_deg, info, moves, rest);
    for (const FleetGroups::LockedMove& m : moves) {
        bool any = false;
        for (const FleetGroups::MemberGoal& g : m.goals) {
            const objects::ObjectId one[1] = {g.id};
            if (order_move(mode, player, one, g.goal.x, g.goal.y, rng, m.facing_deg, attack_move, false, move_flags, false) ==
                cmd::RejectReason::None)
                any = true;
        }
        if (!any) continue;
        fleet_state_.groups.start_move(m, info);
        ++moved;
    }
}

std::vector<FleetGroups::LockedMove> TacticalBattle::fleet_move_preview(const TacticalMode& mode, uint8_t player,
                                                                       std::span<const objects::ObjectId> units, float x,
                                                                       float y, float facing_deg) const {
    std::vector<FleetGroups::LockedMove> moves;
    if (!fleet_state_.enabled || finished_ || !movement_ || !std::isfinite(x) || !std::isfinite(y)) return moves;
    const objects::ObjectStore& st = mode.primary();
    const FleetGroups::InfoFn info = [this, &st](objects::ObjectId id) { return fleet_unit_info(st, id); };
    std::vector<objects::ObjectId> rest;
    fleet_state_.groups.plan_move(player, units, {x, y}, facing_deg, info, moves, rest);
    return moves;
}

static_assert(FleetGroup::kNoFleet == galactic::kNoFleet, "#173: FleetGroup::fleet holds galactic fleet ids");

void TacticalBattle::fleet_join_spawned(const TacticalMode& mode, uint32_t pi, size_t first, bool last) {
    if (!fleet_state_.enabled || finished_ || !movement_ || pi >= parts_.size() || first >= units_.size()) return;
    const Participant& P = parts_[pi];
    if (P.built || P.map || P.owner < 0 || P.owner > 255) return;
    const auto& players = galaxy_->players();
    if (static_cast<size_t>(P.owner) >= players.size() || !players[static_cast<size_t>(P.owner)].human) return;
    const uint32_t fleet = galaxy_->fleet_containing(P.galactic);  // kNoFleet: only a pick (#645) groups the units
    std::vector<objects::ObjectId> ids;
    for (size_t i = first; i < units_.size(); ++i)
        if (units_[i].participant == pi && units_[i].movable) ids.push_back(units_[i].id);
    const objects::ObjectStore& st = mode.primary();
    // #645: a reserve's pick (AssignReserve) before the galactic-fleet rule.
    fleet_state_.groups.join_reserve(static_cast<uint8_t>(P.owner), static_cast<uint32_t>(P.galactic_id), fleet, ids,
                                     [this, &st](objects::ObjectId id) { return fleet_unit_info(st, id); }, last);
}

uint16_t TacticalBattle::fleet_reserve_group(int32_t player, objects::ObjectId reserve, bool& picked) const {
    const uint16_t pick = fleet_state_.groups.reserve_assignment(static_cast<uint32_t>(reserve));
    picked = pick != cmd::kAssignDefault;
    if (picked) {
        const FleetGroup* g = fleet_state_.groups.group(pick);
        if (pick == cmd::kAssignNoGroup || (g && g->owner == player && g->members.size() < FleetGroups::kMaxMembers)) return pick;
        picked = false;  // gone or full since the pick: the rule below applies on arrival
    }
    // The galactic-fleet rule (join_spawned): its group with room, else a new group while the player has room for one;
    // no galactic fleet, or no room, groups nothing (kAssignNoGroup).
    if (reserve == objects::kNoObjectId) return cmd::kAssignNoGroup;
    for (const Participant& p : parts_) {
        if (p.galactic_id != reserve || p.owner != player) continue;
        const uint32_t fleet = galaxy_->fleet_containing(p.galactic);
        if (fleet == galactic::kNoFleet) return cmd::kAssignNoGroup;
        size_t owned = 0;
        for (const FleetGroup& g : fleet_state_.groups.groups()) {
            if (g.owner != player) continue;
            ++owned;
            if (g.fleet == fleet && g.members.size() < FleetGroups::kMaxMembers) return g.id;
        }
        return owned < FleetGroups::kMaxGroupsPerPlayer ? cmd::kAssignDefault : cmd::kAssignNoGroup;
    }
    return cmd::kAssignNoGroup;
}

void TacticalBattle::fleet_tick(const TacticalMode& mode) {
    if (!fleet_state_.enabled || !fleet_state_.groups.used() || !movement_) return;
    const objects::ObjectStore& st = mode.primary();
    const FleetGroups::InfoFn info = [this, &st](objects::ObjectId id) { return fleet_unit_info(st, id); };
    fleet_state_.groups.prune(info);
    if (!fleet_state_.groups.any_moving()) return;
    fleet_state_.groups.regulate(info, [this](objects::ObjectId id, float s) { movement_->set_speed_factor(id, movement_->speed_factor(id) * s); });
}

// ---- end a1g t04 follow-up ----


// ---- [port: Gabriel] queueable unit actions: order queue ----------------------------------------------------------

std::vector<TacticalBattle::QueuedOrder> TacticalBattle::queued_orders(objects::ObjectId unit) const {
    std::vector<QueuedOrder> out;
    // #489: the waypoints below the running block of the unit's land formation stack (player waypoints, run order)
    if (!space_ && !land_formations_.all().empty())
        if (const LandFormationRecord* r = land_formation(attack_mover(unit))) {
            const size_t run = r->running_end();
            for (size_t i = run > 0 ? run - 1 : 0; i-- > 0;) {
                const mv::FighterBlock& b = r->blocks[i];
                if (b.kind != mv::kFighterBlockPosition || (b.flags & mv::kMoveFlagPlayerOrder) == 0) continue;
                QueuedOrder q;
                q.x = b.point.x;
                q.y = b.point.y;
                q.facing = b.facing;
                q.attack_move = (b.flags & mv::kMoveFlagAttackMove) != 0;
                q.flags = static_cast<uint8_t>(b.flags & ~(mv::kMoveFlagAttackMove | LandFormationRecord::kStackFlags));
                out.push_back(q);
            }
        }
    if (const OrderQueue* q = fleet_state_.find_queue(unit)) out.insert(out.end(), q->orders.begin(), q->orders.end());
    return out;
}

// Live state "busy": with a current queue order of a known kind, its completion rule; else any of moving, an
// ordered attack on a live target (whose ordered hard point still stands), a pending ability.
bool TacticalBattle::order_busy(objects::ObjectId id, const OrderQueue* q) const {
    const bool moving = movement_->has_unit(id) && movement_->view(id).has_goal;
    bool attacking = false;
    if (combat_->has_unit(id)) {
        const tc::ObjectId t = combat_->ordered_target(id);
        if (t != tc::kNoObject && combat_->has_unit(t) && combat_->alive(t)) {
            const int32_t hp = combat_->ordered_hardpoint(id);
            attacking = hp < 0 || static_cast<uint32_t>(hp) >= combat_->hardpoint_count(t) ||
                        !combat_->hardpoint_destroyed(t, static_cast<uint32_t>(hp));
        }
    }
    const bool pending = abilities_->has_object(id) && abilities_->pending_type(id) >= 0;
    if (q && q->has_current) {
        switch (q->current) {
            case QueuedOrder::Kind::Move:
            case QueuedOrder::Kind::MoveToObject: return moving;
            case QueuedOrder::Kind::Attack: return attacking;
            case QueuedOrder::Kind::Ability: return pending;
        }
    }
    return moving || attacking || pending;
}

std::vector<objects::ObjectId> TacticalBattle::enqueue(std::span<const objects::ObjectId> ids, const QueuedOrder& o) {
    return fleet_state_.enqueue(ids, o, [this](objects::ObjectId id) { return order_busy(id, nullptr); });
}

bool TacticalBattle::queue_object_live(const TacticalMode& mode, objects::ObjectId id) const {
    const auto it = std::lower_bound(units_.begin(), units_.end(), id, [](const Unit& u, objects::ObjectId v) { return u.id < v; });
    if (it != units_.end() && it->id == id) return it->alive && !it->retreated;
    const objects::ObjectStore& st = mode.primary();  // ability team containers
    return abilities_->has_object(id) && st.alive(st.find(id));
}

void TacticalBattle::advance_queues(TacticalMode& mode, SimRng& rng) {
    // #489: the land stacks' queued waypoints, as the locked units' queues below (again here: a lock that began after
    // land_engage_service this tick, such as a hero clash start, drops them in the same tick)
    land_waypoints_drop_locked();
    if (fleet_state_.orders_empty()) return;
    const objects::ObjectStore& st = mode.primary();
    std::erase_if(fleet_state_.queues, [&](const OrderQueue& q) { return !queue_object_live(mode, q.id); });
    struct Start {
        QueuedOrder o;
        std::vector<objects::ObjectId> ids;  // ascending
    };
    // An entry that can no longer run (owner changed, target gone / no longer an enemy, hard point destroyed) is
    // dropped at pop time and the next one is tried; the current order stays what it was.
    auto runnable = [&](objects::ObjectId id, const QueuedOrder& o) {
        if (st.owner(st.find(id)) != static_cast<int32_t>(o.player)) return false;
        switch (o.kind) {
            case QueuedOrder::Kind::Move: return true;
            case QueuedOrder::Kind::MoveToObject: return st.alive(st.find(o.target));
            case QueuedOrder::Kind::Attack: {
                const Unit* t = unit_by_id(o.target);
                if (!t)  // q6: a TEAM container target
                    if (const Container* ct = team_target(o.target)) return combat_->is_enemy(o.player, st.owner(ct->h));
                if (!t || !t->alive || t->retreated || !combat_->is_enemy(o.player, st.owner(t->h))) return false;
                return o.hardpoint < 0 || !combat_->hardpoint_destroyed(t->id, static_cast<uint32_t>(o.hardpoint));
            }
            case QueuedOrder::Kind::Ability: return true;  // handle_ability re-validates
        }
        return false;
    };
    for (int pass = 0; pass < 8 && !fleet_state_.orders_empty(); ++pass) {
        std::vector<Start> starts;  // first-appearance order over ascending ids
        for (OrderQueue& q : fleet_state_.queues) {
            // s78n t06 review (A1_READINGS §28.9, HERO_CLASH §3.2): a movement-locked unit (hero clash, script lock, ability
            // immobilize, landing exit) takes no queued order. [port] Its queue is dropped, not kept for after the lock:
            // retail's lock callers leave every coordinator (Stop, the clash Begin 0x6abde0) or replace the move (Confuse),
            // which discards the formation's queued moves, and a locked unit's coordinator Move_To is dropped.
            if (movement_locked(q.id)) {
                q.orders.clear();
                continue;
            }
            if (order_busy(q.id, &q)) continue;
            while (!q.orders.empty() && !runnable(q.id, q.orders.front())) q.orders.erase(q.orders.begin());
            if (q.orders.empty()) continue;
            QueuedOrder o = std::move(q.orders.front());
            q.orders.erase(q.orders.begin());
            q.has_current = true;
            q.current = o.kind;
            Start* s = nullptr;
            for (Start& c : starts)
                if (c.o.group == o.group && c.o.player == o.player) s = &c;
            if (!s) {
                starts.push_back({std::move(o), {}});
                s = &starts.back();
            }
            s->ids.push_back(q.id);
        }
        std::erase_if(fleet_state_.queues, [](const OrderQueue& q) { return q.orders.empty(); });
        if (starts.empty()) break;
        for (Start& s : starts) {
            const QueuedOrder& o = s.o;
            // #128 t04: with the Queues stream on, each order group a queue starts draws from its own stream, keyed by
            // the group and the pass (a group can start again in a later pass of the same tick).
            SimRng own;
            SimRng& srng = svc_rng(static_cast<uint32_t>(tactical::services::StreamId::Queues),
                                   (static_cast<uint64_t>(o.group) << 8) | static_cast<uint64_t>(pass), rng, own);
            switch (o.kind) {
                case QueuedOrder::Kind::Move:  // [port] fleet cohesion: the player's setting when the move starts
                    exec_move(mode, s.ids, o.x, o.y, srng, o.facing, o.attack_move, o.flags, false, kNoObjectId,
                              cohesion_for(o.player, o.flags));
                    break;
                case QueuedOrder::Kind::MoveToObject: {
                    const objects::ObjectHandle th = st.find(o.target);
                    if (!st.alive(th)) break;  // target gone: dropped, the next entry runs next pass
                    const Vec3 p = st.position(th);
                    exec_move(mode, s.ids, p.x, p.y, srng, mv::kNoFacing, o.attack_move);
                    break;
                }
                case QueuedOrder::Kind::Attack: {
                    const Unit* t = unit_by_id(o.target);
                    if (const Container* ct = t ? nullptr : team_target(o.target)) {  // q6: a TEAM container target
                        if (combat_->is_enemy(o.player, st.owner(ct->h))) exec_attack(mode, s.ids, o.target, -1, srng);
                        break;
                    }
                    if (!t || !t->alive || t->retreated || !combat_->is_enemy(o.player, st.owner(t->h))) break;
                    if (o.hardpoint >= 0 && combat_->hardpoint_destroyed(t->id, static_cast<uint32_t>(o.hardpoint))) break;
                    exec_attack(mode, s.ids, t->id, o.hardpoint, srng);
                    break;
                }
                case QueuedOrder::Kind::Ability: {
                    cmd::EventData ev = o.ability;
                    std::vector<uint32_t> w;
                    for (const objects::ObjectId id : s.ids) w.push_back(static_cast<uint32_t>(id));
                    const cmd::EventType t = ev.type();
                    ev.set_ids((t == cmd::EventType::TacticalSpecialAbility || t == cmd::EventType::TacticalSpecialAbilityWithDummyTarget)
                                   ? "users"
                                   : "units",
                               std::move(w));
                    handle_ability(mode, o.player, ev, srng);
                    break;
                }
            }
        }
    }
}

void TacticalBattle::hash_queues(StateHasher& h) const {
    h.u32(fleet_state_.queue_group);
    h.u32(static_cast<uint32_t>(fleet_state_.queues.size()));
    for (const OrderQueue& q : fleet_state_.queues) {
        h.i32(q.id);
        h.boolean(q.has_current);
        h.u8(static_cast<uint8_t>(q.current));
        h.u32(static_cast<uint32_t>(q.orders.size()));
        for (const QueuedOrder& o : q.orders) {
            h.u8(static_cast<uint8_t>(o.kind));
            h.u8(o.player);
            h.u32(o.group);
            h.i32(o.target);
            h.i32(o.hardpoint);
            h.f32(o.x);
            h.f32(o.y);
            h.f32(o.facing);
            h.boolean(o.attack_move);
            if (o.flags != 0) h.u8(o.flags);  // P1 move flags (absent = 0: older streams unchanged)
            if (o.kind == QueuedOrder::Kind::Ability) {
                std::vector<uint8_t> bytes;
                cmd::encode_payload(o.ability, bytes);
                h.u8(o.ability.type_id());
                h.u32(static_cast<uint32_t>(bytes.size()));
                for (const uint8_t b : bytes) h.u8(b);
            }
        }
    }
}

}  // namespace alamo::sim
