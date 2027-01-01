#include "tactical_battle_internal.hpp"
#include "alamo/sim/reinforcement.hpp"
#include "alamo/core/frames.hpp"
#include "alamo/tactical/combat/combat_system.hpp"

namespace alamo::sim {

// Serial, before the movement tick: every fighter gets its XML values once (set_fighter_params), and every live TEAM
// container with fighter members is (re)registered as a squadron whenever its live member list (ascending id = team
// index order) differs from the MovementSystem's - so map-start companies, reinforcements, hangar launches and
// replenished wingmen all join before their first fighter frame. Removed containers drop their squadron.
void TacticalBattle::fighter_sync() {
    if (!space_ || !movement_) return;
    const objects::GameObjectTypes& types = catalog_->types();
    std::vector<std::vector<objects::ObjectId>> want(teams_.containers.size());
    for (Unit& u : units_) {
        if (!u.alive || u.retreated || !u.movable || !movement_->has_unit(u.id)) continue;
        if (movement_->locomotor_of(u.id) != mv::LocomotorKind::Fighter) continue;
        if (!u.fighter_seen) {
            u.fighter_seen = true;
            movement_->set_fighter_params(u.id, mv::fighter_params_from_type(types, u.type));
        }
        if (u.container < teams_.containers.size()) want[u.container].push_back(u.id);
    }
    for (size_t c = 0; c < teams_.containers.size(); ++c) {
        const Container& ct = teams_.containers[c];
        const mv::FighterSquad* s = movement_->fighter_squad(ct.id);
        if (ct.removed || !ct.team || want[c].empty()) {
            if (s) movement_->remove_fighter_squad(ct.id);
            continue;
        }
        if (s && s->members == want[c]) continue;
        mv::FighterSquadDesc d;
        d.id = ct.id;
        d.members = want[c];
        d.slots = squadron_offsets(types, ct.squad_type);
        while (d.slots.size() < d.members.size()) d.slots.push_back(fighter_slot(d.slots.size()));
        d.tolerance = ct.squad_type < types.size() ? mv::squadron_tolerance_from_type(types, ct.squad_type) : 25.0f;
        // S7 t37 / s78f t02 (A1_READINGS §33.4.1 step 3, FIGHTER_FLYING §4.11 D 2): T = the type of the first team member
        // (a fighter); Space_Layer 0 or Disregard_Space_Layer_For_Guard_Attack_Move -> its guard of a moving object
        // follows it. The chase ranges (0x4165f0's u = the container) are the squadron type's.
        if (const Unit* m0 = unit_by_id(d.members.front()); m0 && m0->type < types.size()) {
            const objects::TypeIndex mt = static_cast<objects::TypeIndex>(m0->type);
            d.guard_follow = types.get(mt, objects::tags::Space_Layer) == 0 || types.get(mt, objects::tags::Disregard_Space_Layer_For_Guard_Attack_Move);
        }
        if (ct.squad_type < types.size()) d.chase = mv::fighter_chase_ranges_from_type(types, ct.squad_type);
        movement_->set_fighter_squad(d);
    }
    // a formation goes with its squadron (or fighter).
    std::erase_if(fighters_.records, [this](const FighterFormationRecord& r) {
        if (movement_->fighter_squad(r.key)) return false;
        const Unit* x = unit_by_id(r.key);
        return !x || !x->alive || x->retreated || !movement_->has_unit(x->id);
    });
    // S7 t25 / t37 / s78f t02 (§4.10 E, the coordinator's target listener 0x4f77e0 on signals 0x10 / 0x1a / 0x2e): a
    // guarded object that is gone turns the guard block into a position block (kind 1, object null); the flags stay 0x02,
    // so the squadron keeps a position guard with Guard_Chase_Range. The movement layer's formation (mv::FighterFormation)
    // does the conversion at the object's removal (position = the last waypoint of the formation's path). s78f review: the
    // record follows the formation's CURRENT block that is not an auto block (fighter_order_view: the order's own block -
    // e.g. the guard while it is on top - keeps the order's values; a queued waypoint takes over once it is popped), not
    // blocks[0]. A dead object still in the movement layer drops the record's object.
    for (FighterFormationRecord& r : fighters_.records) {
        if (movement_->fighter_formation(r.key)) {  // the record = the view (unchanged while the order's block is current)
            const FighterOrderView v = fighter_order_view(r);
            r.flags = v.flags;
            r.goal = v.goal;
            r.goal_object = v.goal_object;
        }
        if (r.goal_object == objects::kNoObjectId || movement_->fighter_squad(r.goal_object)) continue;
        const Unit* g = unit_by_id(r.goal_object);
        if (!g || !g->alive || g->retreated) r.goal_object = objects::kNoObjectId;
    }
}

// The order's own block (the one Move_To built) carries no 0x08 and sits above every queued block (the waypoint append
// inserts at the bottom; a patrol block re-queued by a pop gets 0x08): while it is the current block the record's values
// stand for it [port: not every host order path hands the movement layer its block flags / object]; a queued block (0x08)
// is read from the stack. A dead object the movement layer already converted gives the conversion point.
FighterOrderView TacticalBattle::fighter_order_view(const FighterFormationRecord& r) const {
    FighterOrderView v;
    v.first_flags = v.flags = r.flags;
    v.goal = r.goal;
    v.goal_object = r.goal_object;
    const mv::FighterFormation* f = movement_ ? movement_->fighter_formation(r.key) : nullptr;
    if (!f || f->blocks.empty()) return v;
    constexpr uint8_t kMask = mv::kMoveFlagAttackMove | mv::kMoveFlagGuardMove;
    const auto queued = [](const mv::FighterBlock& b) { return (b.flags & mv::kMoveFlagQueue) != 0; };
    if (queued(f->blocks.front())) v.first_flags = static_cast<uint8_t>(f->blocks.front().flags & kMask);
    const mv::FighterBlock* c = &f->blocks.front();  // the bottom block is never an auto block (Push keeps it)
    for (size_t i = f->blocks.size(); i-- > 0;)
        if (!f->blocks[i].pushed) {
            c = &f->blocks[i];
            break;
        }
    if (queued(*c)) {
        v.flags = static_cast<uint8_t>(c->flags & kMask);
        v.goal = Vec3{c->point.x, c->point.y, 0.0f};  // an object block: the order-time point; readers follow the object
        v.goal_object = c->kind == mv::kFighterBlockObject ? c->object : objects::kNoObjectId;
    } else if (c->kind == mv::kFighterBlockPosition && r.goal_object != objects::kNoObjectId) {
        const auto it = std::lower_bound(units_.begin(), units_.end(), r.goal_object,
                                         [](const Unit& x, objects::ObjectId id) { return x.id < id; });
        const bool live = it != units_.end() && it->id == r.goal_object && it->alive && !it->retreated;
        const std::span<const mv::FighterSquad> sq = movement_->fighter_squads();
        const auto si = std::lower_bound(sq.begin(), sq.end(), r.goal_object, [](const mv::FighterSquad& q, objects::ObjectId id) { return q.id < id; });
        if (!live && !(si != sq.end() && si->id == r.goal_object)) {
            v.goal = Vec3{c->point.x, c->point.y, 0.0f};
            v.goal_object = objects::kNoObjectId;
        }
    }
    return v;
}

std::vector<objects::ObjectId> TacticalBattle::fighter_pushed(objects::ObjectId key) const {
    std::vector<objects::ObjectId> out;
    if (!movement_) return out;
    if (const mv::FighterFormation* f = movement_->fighter_formation(key))
        for (const mv::FighterBlock& b : f->blocks)
            if (b.pushed && b.kind == mv::kFighterBlockObject) out.push_back(b.object);
    return out;
}

// s78f t02 (FIGHTER_FLYING §4.11 C / D / E): the movement layer's fighter formations read the fog (FOW_Object_Hidden with
// force 1, 0x35f470), an object's current attack target (0x397a40; a squadron container: its first member's, the shared
// team target [port]), the member range test (TARGETING slots 43 / 46: not inside the min range, centre distance <= the
// max attack range [M: no target radius]) and the positions of objects that are not movers (stations, structures).
void TacticalBattle::fighter_formation_hooks() {
    mv::FighterFormationHooks h;
    h.hidden = [this](int32_t owner, mv::ObjectId id) { return fog_object_hidden(owner, id, true); };
    h.attack_target = [this](mv::ObjectId id) -> mv::ObjectId {
        const objects::ObjectId cu = fighter_combat_unit(id);
        if (cu == objects::kNoObjectId || !combat_ || !combat_->has_unit(cu)) return -1;
        const objects::ObjectId t = combat_->current_target(cu);
        return t == objects::kNoObjectId ? -1 : t;
    };
    h.in_range = [this](mv::ObjectId m, mv::ObjectId o) {
        const objects::ObjectId ou = fighter_combat_unit(o);
        if (!combat_ || !combat_->has_unit(m) || ou == objects::kNoObjectId || !combat_->has_unit(ou)) return false;
        if (combat_->inside_min_range(m, ou)) return false;
        const tactical::Vec3 a = combat_->position(m), b = combat_->position(ou);
        const float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
        const float r = combat_->attack_range(m);
        return (dx * dx + dy * dy) + dz * dz <= r * r;
    };
    h.position = [this](mv::ObjectId id, mv::F3& p) {
        // s78f review: a dead or retreated object (combat keeps dead units until its compaction) has no position, so a
        // block naming it is dropped (the death itself also reaches MovementSystem::object_removed).
        const Unit* x = unit_by_id(id);
        if (!combat_ || !combat_->has_unit(id) || !x || !x->alive || x->retreated) return false;
        const tactical::Vec3 v = combat_->position(id);
        p = {v.x, v.y, v.z};
        return true;
    };
    h.team_locomotor = [this](mv::ObjectId member) {
        const Unit* u = unit_by_id(member);
        if (!u || u->container >= teams_.containers.size()) return false;
        // Container::type is the behaviour type. The actual object defaults to Team without Create_Team_Type.
        uint32_t object, behavior, size;
        return bt_team(teams_.containers[u->container].squad_type, u->type, object, behavior, size) &&
               ascii_iequals(mv_locomotor_token(object), "TEAM_LOCOMOTOR");
    };
    movement_->set_fighter_formation_hooks(std::move(h));
}

// FIGHTER_FLYING §2 step 6 / §4.3 step 2 / §4.9: the formation attack target Formation_Attack_Target(F, &hp, -1)
// (0x41a2e0, TACTICAL_COMBAT §2.8: newest valid block first; a block qualifies with an object hostile to the leader's
// owner, guard blocks never). The fighter states read only this goal, never the combat target (§4.9). A squadron's
// target comes from its leader. fighter_formation_target (tactical_battle.hpp) picks it:
//   1. the ordered combat target (Attack / Attack_Target, the set path of a task-force Attack_Move, path B's lock, the
//      locomotor's own Provoke / Retarget orders) [port: the ordered slot stands for the order's object block and the
//      locked team target; while it is set the team target is locked, so §4.9 step 2 pushes no auto block];
//   2. else the newest pushed auto attack block that is live and hostile (§4.9 step 2, fighter_push - the only
//      way an auto target moves a squadron; it is newer than the order's own block);
//   3. else the attack goal (the order's object block: Attack_Move(object)) when hostile to the leader's owner;
//   4. else none: 0x41a2e0 finds no object (a position, guard or no formation) and the squadron keeps Moving (§4.1) or
//      parks (§4.2); its weapons still fire at targets of opportunity (combat).
// S7 t12's "moving -> none" rule and t12's idle "combat auto target unless hidden" stand-in are gone: a plain Move_To
// does not peel off at enemies along the way because the chase test measures Idle_Chase_Range from its destination
// (fighter_chase_test rule 5), an Attack_Move(position) does (Attack_Move_Response_Range, rule 4).
// A target that is a member of a registered squadron is that squadron (a team: dogfight §4.5); otherwise the object with
// its combat radius (0x397780) and, for an ordered hard point, the hard point's position (0x396ce0: the combat attachment
// point, unit-local x forward / z up). hidden = FOW_Object_Hidden for the attacker's owner with force 1 (0x35f470): no
// filter here, so a fogged goal toggles Idle <-> Directed_Combat every frame as in retail (§4.9 step 3). No target clears
// it (the locomotor then retargets from its dogfight cell and reports Retarget).
objects::ObjectId fighter_formation_target(const FighterTargetInputs& in) {
    if (in.ordered != objects::kNoObjectId) return in.ordered;
    if (in.pushed != objects::kNoObjectId) return in.pushed;
    if (in.goal != objects::kNoObjectId && in.goal_hostile) return in.goal;
    return objects::kNoObjectId;
}

uint8_t fighter_chase_test(const FighterChaseInputs& in) {
    if (!in.formation || in.candidate_is_goal) return 0;  // rule 1
    float rr = (in.flags & mv::kMoveFlagGuardMove) != 0    ? in.guard_range
               : (in.flags & mv::kMoveFlagAttackMove) != 0 ? in.attack_move_range
                                                           : in.idle_range;  // rule 2
    if (rr < 0.0f) rr = 0.0f;
    uint8_t base = 0;
    if (in.candidate_attacker) {  // rule 3
        rr += in.extension;
        base = 1;
    } else if (in.guarded_moving) {
        return 0;
    }
    if (in.moving && (in.flags & mv::kMoveFlagAttackMove) != 0) return 2;  // rule 4 [M: within Rr of its own path point]
    if (!in.last_guard && !in.single_position) return 0;                    // rule 5
    const auto within = [](Vec3 a, Vec3 b, float r) {
        const float dx = a.x - b.x, dy = a.y - b.y;
        return dx * dx + dy * dy <= r * r;
    };
    if (in.moving && !within(in.unit, in.goal, rr)) return 0;  // rule 6 (state 3 skips it)
    if (within(in.candidate, in.goal, rr)) return 1;           // rule 7
    return within(in.candidate, in.goal, rr + in.attack_range) ? static_cast<uint8_t>(base + 1) : uint8_t{0};
}

const FighterFormationRecord* TacticalBattle::fighter_formation(objects::ObjectId key) const {
    return fighters_.find(key);
}

objects::ObjectId TacticalBattle::fighter_key(const Unit& u) const {
    if (u.container < teams_.containers.size() && teams_.containers[u.container].team) return teams_.containers[u.container].id;
    return u.id;
}

// A move / attack order replaces the formation of every fighter squadron it names (one record per squadron).
void TacticalBattle::fighter_order(std::span<const objects::ObjectId> ids, uint8_t flags, Vec3 goal, objects::ObjectId goal_object) {
    if (!space_) {  // the land formation records (LandFormationRecord) take the same order paths
        land_order(ids, flags, goal, goal_object);
        return;
    }
    if (!movement_) return;
    for (const objects::ObjectId id : ids) {
        const Unit* u = unit_by_id(id);
        if (!u || !u->alive || u->retreated || !movement_->has_unit(id) || movement_->locomotor_of(id) != mv::LocomotorKind::Fighter) continue;
        const auto order_flags = static_cast<uint8_t>(flags & (mv::kMoveFlagAttackMove | mv::kMoveFlagGuardMove));
        fighters_.replace({fighter_key(*u), order_flags, goal, goal_object});
    }
}

// #1823: the adopt's degenerate move 0x4f7360 for a fighter squadron (TEAM container) or a fighter without one: a formation
// whose only block is the object's own position and which has already arrived there. `r` = the FormationClass ctor's draw.
void TacticalBattle::fighter_hold(const objects::ObjectStore& store, objects::ObjectHandle h, int32_t r) {
    fighter_sync();  // the adopt follows the squadron's creation, before its first movement tick registers it
    refresh_unit_facts(FactMoment::SquadronAdopted);
    const objects::ObjectId key = store.id(h);
    const Vec3 at = store.position(h);
    if (movement_->fighter_hold(key, {at.x, at.y}, frame_ + mv::kFighterGuardInterval + static_cast<uint32_t>(r)))
        fighters_.replace({key, 0, at, objects::kNoObjectId});
}

bool TacticalBattle::attack_while_stopped(uint32_t type) const {
    const objects::GameObjectTypes& types = catalog_->types();
    return type < types.size() && types.get(static_cast<objects::TypeIndex>(type), objects::tags::MoveAttackWhileStopped);  // ledger: consumes GameObjectType.MoveAttackWhileStopped
}

// 0x397160 reads the stopped object's type, then for a TEAM container its first member's.
void TacticalBattle::fighter_stop_adopt(const TacticalMode& mode, std::span<const objects::ObjectId> ids) {
    if (!space_ || !movement_ || !bt_.synced_rng()) return;
    std::vector<objects::ObjectId> done;
    for (const objects::ObjectId id : ids) {
        const Unit* u = unit_by_id(id);
        if (!u || !movement_->has_unit(id) || movement_->locomotor_of(id) != mv::LocomotorKind::Fighter) continue;
        const objects::ObjectId key = fighter_key(*u);
        if (std::find(done.begin(), done.end(), key) != done.end()) continue;
        done.push_back(key);
        const objects::ObjectHandle h = mode.primary().find(key);
        const mv::FighterSquad* squad = movement_->fighter_squad(key);
        const Unit* first = squad ? unit_by_id(squad->members.front()) : nullptr;
        if (attack_while_stopped(static_cast<uint32_t>(mode.primary().type(h))) || (first && attack_while_stopped(first->type)))
            (void)mv_adopt(mode, h, *bt_.synced_rng(), true);
    }
}

void TacticalBattle::fighter_order_clear(std::span<const objects::ObjectId> ids) {
    if (!space_) {  // Stop leaves the land formation too
        land_order_clear(ids);
        return;
    }
    for (const objects::ObjectId id : ids)
        if (const Unit* u = unit_by_id(id)) fighters_.erase(fighter_key(*u));
}

// §4.9 step 2 (Service_Space -> Auto_Engage, LocomotorCommon 0x42d0f0 on the container's pack). t = the squadron's
// unlocked auto target: none while the leader holds a live ordered (locked team) target; else the first member's in
// team index order (the squadron shares the first member's pick, 0x406370 [port: combat keeps per-member auto targets]).
// t (as its squadron when it is a team member) is pushed as the newest auto block when it is not the formation's goal
// (newest valid block, -1) already and fighter_chase_test passes [port: rr = 1's detach into a formation of its own is
// moot, the record is per squadron; the mode's hold table 0x4944e0 is not modelled]. No formation: nothing is pushed.
// s78f t02 (FIGHTER_FLYING §4.11 B 3): the block goes into the movement layer's block stack (MovementSystem::fighter_push,
// 0x41fd30 with its pre-pop: it replaces an earlier auto block, never a guard); the movement layer pops it when the leash
// (0x4165f0) fails or its object is hidden, so the auto blocks are read back from there (fighter_pushed).
objects::ObjectId TacticalBattle::fighter_push(const Unit& leader, objects::ObjectId key, const objects::ObjectStore& store) {
    FighterFormationRecord* r = fighters_.find(key);
    if (!r) return objects::kNoObjectId;
    const int32_t me = store.owner(leader.h);
    const auto hostile = [&](objects::ObjectId k) {
        const objects::ObjectId cu = fighter_combat_unit(k);
        return cu != objects::kNoObjectId && combat_->has_unit(cu) && combat_->is_enemy(me, combat_->owner(cu));
    };
    const auto newest = [&]() -> objects::ObjectId {
        const std::vector<objects::ObjectId> pushed = fighter_pushed(key);
        for (auto it = pushed.rbegin(); it != pushed.rend(); ++it)
            if (fighter_goal_live(*it, store) && hostile(*it)) return *it;
        return objects::kNoObjectId;
    };
    const auto top_pushed = [&]() -> objects::ObjectId {  // the formation's top block when it is a live auto block
        const mv::FighterFormation* f = movement_->fighter_formation(key);
        if (!f || f->blocks.empty() || !f->blocks.back().pushed) return objects::kNoObjectId;
        return fighter_goal_live(f->blocks.back().object, store) ? f->blocks.back().object : objects::kNoObjectId;
    };
    if (combat_->has_unit(leader.id) && fighter_goal_live(combat_->ordered_target(leader.id), store)) return newest();
    std::span<const objects::ObjectId> members(&leader.id, 1);
    const mv::FighterSquad* sq = movement_->fighter_squad(key);
    if (sq) members = sq->members;
    objects::ObjectId t = objects::kNoObjectId;
    bool any_target = false;
    for (const objects::ObjectId m : members) {
        if (!combat_->has_unit(m)) continue;
        any_target = any_target || combat_->current_target(m) != objects::kNoObjectId;
        if (combat_->ordered_target(m) != objects::kNoObjectId) continue;
        const objects::ObjectId a = combat_->auto_target(m);
        if (a != objects::kNoObjectId && fighter_goal_live(a, store)) {
            t = a;
            break;
        }
    }
    if (t == objects::kNoObjectId) {
        // S7 t25 (§4.9 step 2, LocomotorCommon 0x42d0f0): Auto_Engage(null) with a formation goal -> 0x4105a0 [M: ends the
        // pushed block] - the squadron's members hold no target at all (dropped by enter_idle, fog, death, an owner
        // change): the newest auto block goes (dead blocks were erased above), so a fogged or converted pushed goal does
        // not hold the squadron.
        if (!any_target && top_pushed() != objects::kNoObjectId) movement_->fighter_pop(key);
        return newest();
    }
    const objects::ObjectId tk = fighter_goal_key(t);
    if (!hostile(tk)) return newest();  // an owner change: the targeting service drops it at its next due frame
    objects::ObjectId g = newest();
    const objects::ObjectId order_goal = fighter_goal_key(combat_->attack_goal(leader.id));
    if (g == objects::kNoObjectId && fighter_goal_live(order_goal, store) && hostile(order_goal)) g = order_goal;
    if (tk == g) return g;
    // S7 t25 (§4.10 C): Auto_Engage reaches each member's fighter locomotor (TeamLocomotor 0x630140 -> vf +0x260
    // 0x5cb580) after the container's own push: t a squadron, the member's lock timer expired -> lock the first member of
    // t's squadron (index order) whose own timer expired; both timers 10 s, the victim's own lock dropped. No block.
    if (const mv::FighterSquad* ts = sq ? movement_->fighter_squad(tk) : nullptr) {
        const std::vector<objects::ObjectId> mine(sq->members.begin(), sq->members.end());
        const std::vector<objects::ObjectId> theirs(ts->members.begin(), ts->members.end());
        for (const objects::ObjectId m : mine) {
            mv::FighterState* fs = movement_->fighter_state(m);
            if (!fs || fs->lock_start + fs->lock_frames > frame_) continue;
            for (const objects::ObjectId x : theirs) {
                mv::FighterState* xs = movement_->fighter_state(x);
                if (!xs || xs->lock_start + xs->lock_frames > frame_) continue;
                fs->lock = x;
                fs->lock_start = frame_;
                fs->lock_frames = mv::kFighterLockFrames;
                xs->lock = -1;
                xs->lock_start = frame_;
                xs->lock_frames = mv::kFighterLockFrames;
                break;
            }
        }
    }
    // the one chase-input builder (tactical_battle_chase.cpp), the squadron's inputs for the auto target t.
    chase_ranges_fill(fighter_chase_type(leader, sq != nullptr));
    const FighterChaseFacts chase = fighter_chase_order(*r, leader, members, store, combat_->attack_range(leader.id));
    FighterChaseInputs ci = chase_inputs(chase.order);
    fighter_chase_candidate(chase, t, tk, store.position(unit_by_id(t)->h), ci);
    if (fighter_chase_test(ci) != 0) movement_->fighter_push(key, tk);  // 0x41cf70: the auto attack block {kind 3, t, +0x5d = 1}
    return newest();
}

}  // namespace alamo::sim
