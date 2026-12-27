#include "tactical_battle_internal.hpp"
#include "alamo/objects/type_fields.hpp"            // find_type_field (snap_move_point)
#include "alamo/tactical/movement/formation.hpp"    // snap_order_center
#include "alamo/core/frames.hpp"

namespace alamo::sim {

// REF1 t02 [port]: the one S10 stand-in (BattleAi::standin_orders calls it on its own cadence; legacy docs/PHASE4.md, "REF1 t02").
void TacticalBattle::issue_orders(TacticalMode& mode, SimRng& rng, const std::function<bool(int32_t)>& skip_owner) {
    const objects::ObjectStore& store = mode.primary();
    for (const Unit& u : units_) {
        if (!u.alive || u.retreated || !u.movable) continue;
        if (skip_owner && skip_owner(store.owner(u.h))) continue;  // another orderer drives this owner (BattleAi: its AI)
        if (commanded_by_player(store.owner(u.h))) continue;  // integration fixes: human units take commands only
        if (!standin_owner(store.owner(u.h))) continue;  // third parties idle, land and space
        const Vec3 up = store.position(u.h);
        const Unit* best = nullptr;
        float best_d2 = 0.0f;
        for (const Unit& e : units_) {
            if (!e.alive || e.retreated || e.side == u.side) continue;
            // only an enemy of the unit's owner: allied skirmish slots are other sides; s78n t25.3 [port]: on land the auto-
            // attack push 0x41fd30 names what the targeting scan picked, never a neutral object; #334 t01: in space too, an
            // Is_Neutral map unit is on side 1 but no one's enemy
            if (combat_ && !combat_->is_enemy(store.owner(u.h), store.owner(e.h))) continue;
            const Vec3 ep = store.position(e.h);
            const float dx = ep.x - up.x, dy = ep.y - up.y;
            const float d2 = dx * dx + dy * dy;
            if (!best || d2 < best_d2) {
                best = &e;
                best_d2 = d2;
            }
        }
        if (!best) continue;
        const float range = std::max(u.range, 100.0f);
        const float dist = dmath::sqrt(best_d2);
        // in range: hold, combat fires. s78n t20 stage A [port] (FIGHTER_FLYING §4.11 A, arrived re-check only): an arrived
        // unit that cannot hit its nearest enemy from where it stands approaches again (no land stop here).
        if (dist <= 0.8f * range && !standin_recheck(u, best->id)) continue;
        // OI follow-up t03: a locked unit keeps its order (§28.9); land and space alike, and it is no order
        if (movement_locked(u.id)) continue;
        if (!(dist > 0.0f)) continue;  // s78n t20 review: on the enemy's position there is no approach line
        const Vec3 ep = store.position(best->h);
        if (!space_) {  // s78n t25.3 [port] (MOVEMENT §4.3.2 item 2): the auto-attack block push 0x41fd30, one unit
            const objects::ObjectId one[] = {u.id};
            (void)land_attack_order(mode, one, best->id, ep, 0, false, rng);
            ++stats_.orders;
            continue;
        }
        // s78n t20 interim (space): the approach aims with the unit's own range (no 100 floor). [port] the stand-in keeps
        // it; ordered attacks close to the target's free spot (#1407, attack_approach).
        const float k = (dist - 0.7f * (u.range > 0.0f ? u.range : range)) / dist;
        mv::MoveOrder o;
        o.units = {u.id};
        o.destination = {up.x + (ep.x - up.x) * k, up.y + (ep.y - up.y) * k};
        const tactical::Aabb& b = mode.bounds();
        o.destination.x = std::clamp(o.destination.x, b.min.x, b.max.x);
        o.destination.y = std::clamp(o.destination.y, b.min.y, b.max.y);
        if (dist <= 0.8f * range) {  // a re-check approach whose goal is where the unit stands is skipped
            const float ex = o.destination.x - up.x, ey = o.destination.y - up.y;
            if (ex * ex + ey * ey < 10.0f * 10.0f) continue;
        }
        o.skip_destination_check = true;  // s78n t20 fix (MOVEMENT 4.3.1 item 2): an attack approach, as attack_approach
        movement_->move(o, rng, frame_);
        fighter_order(o.units, 0, Vec3{o.destination.x, o.destination.y, 0.0f});  // S7 t22
        ++stats_.orders;
    }
}

// ---- OI follow-up t03: the movement lock (A1_READINGS §28.9) -------------------------------------------------------

void TacticalBattle::set_script_movement_lock(const void* key, std::function<bool(objects::ObjectId)> fn) {
    std::erase_if(story_state_.script_locks, [key](const auto& e) { return e.first == key; });
    if (fn) story_state_.script_locks.emplace_back(key, std::move(fn));
}

bool TacticalBattle::script_movement_locked(objects::ObjectId id) const {
    for (const auto& [key, f] : story_state_.script_locks)
        if (f(id)) return true;
    return false;
}

// ---- Lua object-state setters that change the sim ---------------------------------------------------------

void TacticalBattle::set_script_unit_control(const void* key, std::function<ScriptUnitControl(objects::ObjectId)> fn) {
    std::erase_if(story_state_.script_ctls, [key](const auto& e) { return e.first == key; });
    if (fn) story_state_.script_ctls.emplace_back(key, std::move(fn));
    story_state_.script_ctl.clear();
}

namespace {
void merge_control(TacticalBattle::ScriptUnitControl& r, const TacticalBattle::ScriptUnitControl& c) {
    r.no_fire = r.no_fire || c.no_fire;
    r.loco_suspended = r.loco_suspended || c.loco_suspended;
    r.cannot_die = r.cannot_die || c.cannot_die;
    r.limbo = r.limbo || c.limbo;
    r.capture_disabled = r.capture_disabled || c.capture_disabled;
    if (c.max_speed >= 0.0f && (r.max_speed < 0.0f || c.max_speed < r.max_speed)) r.max_speed = c.max_speed;
}
}  // namespace

TacticalBattle::ScriptUnitControl TacticalBattle::script_unit_control(objects::ObjectId id) const {
    ScriptUnitControl r;
    for (const auto& [key, f] : story_state_.script_ctls) merge_control(r, f(id));
    return r;
}

void TacticalBattle::refresh_script_control() {
    if (story_state_.script_ctls.empty()) {
        story_state_.script_ctl.clear();
        return;
    }
    const auto n = units_.size();
    story_state_.script_ctl.assign(n, ScriptUnitControl{});
    // per-index writes; the control functions read their bridges' script state (const lookups), which nothing writes
    // while this runs: the units run in parallel
    const auto body = [&](uint32_t b, uint32_t e) {
        for (uint32_t i = b; i < e; ++i) {
            const Unit& u = units_[i];
            if (!u.alive || u.retreated) continue;
            ScriptUnitControl c = script_unit_control(u.id);
            if (u.container < teams_.containers.size() && teams_.containers[u.container].id != u.id)
                merge_control(c, script_unit_control(teams_.containers[u.container].id));  // the squad's Lua object
            story_state_.script_ctl[i] = c;
        }
    };
    if (services_.tick.pf && n >= services_.parallel_min) (*services_.tick.pf)(static_cast<uint32_t>(n), kSvcParallelGrain, body);
    else body(0, static_cast<uint32_t>(n));
}

void TacticalBattle::script_opportunity_fire(objects::ObjectId id, bool on) {
    if (!combat_) return;
    // Members first, then the container itself (retail 0x57f050); a container with no combat entry has no members to write.
    for (const Unit& u : units_) {
        if (u.container >= teams_.containers.size() || teams_.containers[u.container].id != id || u.id == id) continue;
        if (u.alive && combat_->has_unit(u.id)) combat_->set_flag(u.id, tc::kUnitIncognito, on);
    }
    if (combat_->has_unit(id)) combat_->set_flag(id, tc::kUnitIncognito, on);
}

bool TacticalBattle::movement_locked(objects::ObjectId id) const {
    // #1778: the cinematic flight owns the locomotor, even while its start is delayed.
    if (cinematic_arrival(id)) return true;
    if (abilities_ && abilities_->immobilize_count(id) > 0) return true;
    // s78n t06 (HERO_CLASH §3.2): a hero in a clash has its movement orders locked (0x3a8e50(h, 1) with +0x3b4).
    if (hero_clash_locked(id)) return true;
    if (!deployment_.landings.empty() && landing_locked(id)) return true;  // the unload exit move (§35.2)
    return script_movement_locked(id);
}

bool TacticalBattle::hero_clash_locked(objects::ObjectId id) const {
    // s78n t06 review: the clash's share of the lock - +0x3b4 set and not released by a Lua TEAM Unlock (A1_READINGS §28.9
    // item 4, kUnitHeroClashUnlocked).
    if (!combat_ || !combat_->has_unit(id)) return false;
    const uint32_t f = combat_->flags(id);
    return (f & tc::kUnitHeroClash) && !(f & tc::kUnitHeroClashUnlocked);
}

bool TacticalBattle::release_hero_clash_lock(objects::ObjectId id) {
    if (!hero_clash_locked(id)) return false;
    combat_->set_flag(id, tc::kUnitHeroClashUnlocked, true);
    return true;
}

void TacticalBattle::drop_locked(std::vector<objects::ObjectId>& ids) const {
    ids.erase(std::remove_if(ids.begin(), ids.end(), [this](objects::ObjectId id) { return movement_locked(id); }), ids.end());
}

// ---- integration fixes: human order API (rules of BattleAi::execute_order) -----------------------------------------

bool TacticalBattle::standin_owner(int32_t player) const {
    if (req_.info.attacker < 0 && req_.info.defender < 0) return player >= 0;  // a battle built without sides: everyone
    // a skirmish map battle's slot players are sides too (slots 2.. besides the defender 0 / attacker 1 pair;
    // each AI slot has its own tactical AI, skm2 t02, so this reaches only a slot without one).
    return player >= 0 && (player == req_.info.attacker || player == req_.info.defender || (skirmish_map() && skirmish_slot_of(player) >= 0));
}

bool TacticalBattle::commanded_by_player(int32_t player) const {
    return cfg_.skip_human_units && player >= 0 && static_cast<size_t>(player) < galaxy_->players().size() &&
           galaxy_->players()[static_cast<size_t>(player)].human;
}

int32_t TacticalBattle::first_hardpoint_of_type(objects::ObjectId target, int32_t type) const {
    if (!combat_ || type < 0 || !combat_->has_unit(target)) return -1;
    for (uint32_t k = 0; k < combat_->hardpoint_count(target); ++k)
        if (static_cast<int32_t>(combat_->hardpoint_kind(target, k)) == type && combat_->hardpoint_targetable(target, k))
            return static_cast<int32_t>(k);
    return -1;
}

namespace {
// mcx4 t11 (MCX4_T11_T12_RE_ANSWERS §B2, the group move 0x2a7b80 [H]): a land position order snaps to the centre of the
// nearest object of the mode whose type has Snap_Movement_Orders_To_Center and whose 3-D distance to the order point (z =
// the ground there [port M]) is within its radius 0x397780 = Scale_Factor x the soft footprint radius 0x373b30
// (Custom_Soft_Footprint_Radius, else Space_Obstacle_Radius, else the larger model half extent; BKT1_ATTACK_RE §1.3).
// Every live object of the mode is scanned in the canonical (newest-first) list order, not only the selection.
void snap_move_point(const objects::ObjectStore& st, const BattleCatalog& cat, const terrain::MapData& map, float& x, float& y) {
    static const uint32_t kSnapField = objects::find_type_field(objects::tags::Snap_Movement_Orders_To_Center.tag);
    const objects::GameObjectTypes& types = cat.types();
    std::vector<mv::SnapCenter> cands;
    const std::span<const objects::ObjectHandle> all = st.all_objects();
    for (size_t k = all.size(); k-- > 0;) {
        const objects::ObjectHandle h = all[k];
        if (!st.alive(h)) continue;
        const objects::TypeIndex t = st.type(h);
        if (t >= types.size() || types.value(t, kSnapField) == nullptr || !types.get(t, objects::tags::Snap_Movement_Orders_To_Center))
            continue;
        const float sc = types.scale_factor(t);
        float r = types.get(t, objects::tags::Custom_Soft_Footprint_Radius);
        if (!(r > 0.0f)) r = types.get(t, objects::tags::Space_Obstacle_Radius);
        if (!(r > 0.0f)) {
            float hx = 0.0f, hy = 0.0f, hz = 0.0f;
            r = cat.model_half_extents(t, hx, hy, hz) ? std::max(hx, hy) : 0.0f;
        }
        const Vec3 p = st.position(h);
        cands.push_back({{p.x, p.y}, p.z, r * sc});
    }
    if (cands.empty()) return;
    const int32_t i = mv::snap_order_center({x, y}, map.terrain.sample_height(x, y), cands);
    if (i < 0) return;
    x = cands[static_cast<size_t>(i)].pos.x;
    y = cands[static_cast<size_t>(i)].pos.y;
}
}  // namespace

void TacticalBattle::exec_move(TacticalMode& mode, std::span<const objects::ObjectId> ids, float x, float y, SimRng& rng,
                               float facing_deg, bool attack_move, uint8_t flags, bool switch_locomotor,
                               objects::ObjectId goal_object, bool cohesion_tight) {
    // s78n t26.1 (MOVEMENT §3.2.1 item 2, the group move 0x2a7b80): a deployed manual deployer is skipped entirely - its
    // orders (garrison enter, attack, team target) are kept and it is not moved
    std::vector<objects::ObjectId> admitted;
    if (!space_ && movement_) {
        for (const objects::ObjectId id : ids)
            if (!movement_->move_skips(id)) admitted.push_back(id);
        if (admitted.size() != ids.size()) ids = admitted;
        if (ids.empty()) return;
    }
    s4_cancel(ids);  // S4: a move replaces a pending garrison enter
    team_attack_drop(ids);  // q6: an ordered move clears the team target (FIGHTER_FLYING §4.10 B writer 3)
    const tactical::Aabb& bb = mode.bounds();
    mv::MoveOrder o;
    o.units.assign(ids.begin(), ids.end());
    // legacy docs/re/P1_DOUBLE_CLICK_MOVE.md §3.2: the event flags, unchanged; plus the attack-move bit, as the queued path and
    // the host's formation record (fighter_order below) carry it, so the fighter leash reads the same block.
    o.flags = static_cast<uint8_t>(flags | (attack_move ? mv::kMoveFlagAttackMove : 0));
    o.switch_locomotor = switch_locomotor;  // MoveToPosition's 1-bit (MOVEMENT §6.2)
    if (!space_ && goal_object == objects::kNoObjectId) snap_move_point(mode.primary(), *catalog_, map_state_.map, x, y);  // mcx4 t11
    o.destination = {std::clamp(x, bb.min.x, bb.max.x), std::clamp(y, bb.min.y, bb.max.y)};
    if (std::isfinite(facing_deg)) o.facing_deg = facing_deg;
    o.goal_object = goal_object == objects::kNoObjectId ? -1 : goal_object;  // S7 t37 (movement: -1 = none)
    // s78n t20 (MOVEMENT §4.3.1 item 2): an object goal goes to the attack-arc slot test, not to the destination check
    o.skip_destination_check = goal_object != objects::kNoObjectId;
    o.cohesion_tight = cohesion_tight && space_;  // [port] fleet cohesion (space only)
    movement_->move(o, rng, frame_);
    for (const objects::ObjectId id : o.units) {
        if (!attack_move) combat_->clear_order(id);
        // S8 t17 (FIGHTER_FLYING §4.10 B writer 3): an ordered move (0x39f800) clears the squadron's team target - every
        // member's Set_Target(null) and its hard points'.
        if (const Unit* mu = attack_move || !space_ ? nullptr : unit_by_id(id);
            mu && mu->container < teams_.containers.size() && movement_->fighter_squad(teams_.containers[mu->container].id))
            combat_->clear_targets(id);
        combat_->set_attack_goal(id, tc::kNoObject);  // a position block has no attack goal (§2.8)
    }
    // the squadrons' formation (block flags: 0x01 attack-move, 0x02 guard-move; P1_DOUBLE_CLICK §3.3)
    fighter_order(o.units, static_cast<uint8_t>((attack_move ? mv::kMoveFlagAttackMove : 0) | flags), Vec3{o.destination.x, o.destination.y, 0.0f});
}

// Attack rule of BattleAi::execute_order: order_attack, then (space) a move into 70 % of max(range, 100) beyond 80 %, or
// (land) one attack-block order per resolved target (land_attack_order).
uint32_t TacticalBattle::exec_attack(TacticalMode& mode, std::span<const objects::ObjectId> ids, objects::ObjectId target, int32_t hp,
                                     SimRng& rng) {
    const objects::ObjectStore& st = mode.primary();
    const Unit* t = unit_by_id(target);
    const Container* ct = t ? nullptr : team_target(target);  // q6: a TEAM container (TeamAttack, tactical_battle.hpp)
    if (!t && !ct) return 0;
    std::vector<TeamPick> picks;
    uint32_t n = 0;
    // s78n t25.3 (MOVEMENT §4.3.2 item 2): on land the attackers of each resolved target (a TEAM pick per attacker; groups
    // in order of first appearance) form one movement order with the attack block
    std::vector<std::pair<objects::ObjectId, std::vector<objects::ObjectId>>> groups;
    for (const objects::ObjectId id : ids) {
        const Unit* u = unit_by_id(id);
        if (!u || u->id == target || !combat_->has_unit(u->id)) continue;
        const Unit* tu = t;
        if (ct) {
            const objects::ObjectId m = team_pick(mode, *ct, st.position(u->h), combat_->share_group(u->id), picks);
            tu = m != objects::kNoObjectId ? unit_by_id(m) : nullptr;
            if (!tu) continue;
        }
        const Vec3 tp = st.position(tu->h);
        if (!space_ && !ct) {
            // cmb1 t02 (BKR1 Q2 [H], TACTICAL_COMBAT §2.8 C): a land Order_Attack(ordered 1) - a unit that is not a team
            // container / member / LUCKY_SHOT takes the weapon path (lock cleared, the weapon hard points aimed, its target
            // kept unlocked), the others the set path (locked); the object is the formation's attack goal, so path B locks
            // it in weapon range. [port] a TEAM container target keeps the ordered slot (TeamAttack re-picks through it).
            (void)combat_->order_attack_issue(u->id, tu->id, hp);
        } else {
            combat_->order_attack(u->id, tu->id, ct ? -1 : hp);
        }
        // #1205: the order's object block makes the target the unit's formation attack goal on every path, as the AI's
        // (tactical_battle_ai_orders.cpp). Service_Land 0x634810 reads it through the locomotor's formation (obj +0xa8
        // -> +0x1f0, 0x41a2e0) [M]; the space hardpoint step is the port's (TACTICAL_COMBAT §2.9). Without it a player's
        // space order never ran the formation hardpoint step, and a limited TURRET dropped a player-ordered team pick
        // instead of turning.
        combat_->set_attack_goal(u->id, tu->id, ct ? -1 : hp);
        if (ct) {
            const bool ship = space_ && movement_->has_unit(u->id) &&
                              movement_->locomotor_of(u->id) != mv::LocomotorKind::Fighter;
            team_attack_set(u->id, ct->id, tu->id, ship);
        }
        const objects::ObjectId block = ct && movement_->fighter_squad(ct->id) ? ct->id : tu->id;
        if (!movement_locked(u->id))  // an object block (flags 0); a locked unit keeps its formation (as Move_To)
            fighter_order(std::span<const objects::ObjectId>(&u->id, 1), 0, tp, block);
        ++n;
        if (space_ && movement_->has_unit(u->id) && movement_->locomotor_of(u->id) == mv::LocomotorKind::Fighter) {
            attack_approach(mode, *u, tp, rng, block, tu->id);
            continue;
        }
        auto g = std::find_if(groups.begin(), groups.end(), [&](const auto& x) { return x.first == tu->id; });
        if (g == groups.end()) g = groups.insert(groups.end(), {tu->id, {}});
        g->second.push_back(u->id);
        if (!space_) attack_block_set(u->id, ct ? ct->id : tu->id, 0, tp);  // s78n t20 stage A
    }
    for (const auto& [tid, us] : groups) {
        if (space_) {
            plan_space_attack(mode, us, tid, rng, SpaceAttackPlan::Order);  // #2217: they share the arc around the target
            continue;
        }
        (void)land_attack_order(mode, us, tid, st.position(unit_by_id(tid)->h), 0, false, rng);
    }
    return n;
}

// 0x5d51e0 checks a coordinator's attack every MovementReevaluationFrameCount frames. [port] A player's ships have no lasting
// coordinator here: those that attack one target are one.
void TacticalBattle::space_attack_service(TacticalMode& mode, SimRng& rng) {
    if (!space_ || !galaxy_ || !combat_ || !movement_) return;
    const uint32_t period = std::max(1u, movement_->constants().movement_reevaluation_frame_count);
    const auto& st = mode.primary();
    std::map<std::pair<int32_t, objects::ObjectId>, std::vector<objects::ObjectId>> groups;
    for (const Unit& u : units_) {
        if (!u.movable || !u.alive || u.retreated || !st.alive(u.h) || !combat_->has_unit(u.id)) continue;
        const auto target = combat_->attack_goal(u.id);
        if (target == tc::kNoObject || static_cast<uint32_t>(target) % period != frame_ % period || !movement_->has_unit(u.id)) continue;
        const auto player = st.owner(u.h);
        if (player < 0 || static_cast<size_t>(player) >= galaxy_->players().size() ||
            !galaxy_->players()[static_cast<size_t>(player)].human) continue;
        groups[{player, target}].push_back(u.id);
    }
    for (const auto& [key, ships] : groups) plan_space_attack(mode, ships, key.second, rng, SpaceAttackPlan::HumanFollow);
}

std::optional<TacticalBattle::SpaceAttacker> TacticalBattle::space_attacker(const TacticalMode& mode, objects::ObjectId id,
                                                                            objects::ObjectId block) const {
    const auto& st = mode.primary();
    const auto target = combat_->attack_goal(id);
    const Unit* t = unit_by_id(target);
    if (!t || !t->alive || t->retreated || !st.alive(t->h)) return std::nullopt;
    // A team attack follows the current member, even after the original pick dies.
    if (target != block && (t->container >= teams_.containers.size() || teams_.containers[t->container].id != block)) return std::nullopt;
    SpaceAttacker a{unit_by_id(id), t, combat_->space_goal_hardpoint(id), st.position(t->h), combat_->attack_range(id),
                    combat_->data().units[combat_->desc_index(id)].space_layer};
    // #1837: the range and the stop are measured to the hard point
    if (tactical::Vec3 at; combat_->hardpoint_world(target, a.hardpoint, at)) a.tp = {at.x, at.y, a.tp.z};
    return a;
}

tc::CanHit TacticalBattle::space_attack_coverage(const SpaceAttacker& a, Vec3 from) const {
    if (a.reach > 0.0f) return combat_->space_attack_hit_from(a.u->id, {from.x, from.y, from.z}, a.t->id, a.hardpoint);
    // Untyped targeting range: keep the direct order's distance fallback on follow.
    const float dx = a.tp.x - from.x, dy = a.tp.y - from.y;
    const float radius = std::max(a.u->range, 100.0f);
    return dx * dx + dy * dy <= radius * radius ? tc::CanHit::Yes : tc::CanHit::OutOfMaxRange;
}

// How far the target will have moved when the first of `layer` can be `reach` away from it (0x5cff60, 0x583930): straight
// flights at the ships' top speeds give the time, the target's own path the place.
mv::V2 TacticalBattle::space_attack_lead(const TacticalMode& mode, std::span<const SpaceAttacker> layer, float reach) const {
    const objects::ObjectId target = layer.front().t->id;
    if (!movement_->has_unit(target)) return {};
    const mv::UnitView t = movement_->view(target);
    const mv::V2 v = mv::dir_from_deg(t.yaw) * t.speed;
    float first = -1.0f;
    for (const SpaceAttacker& s : layer) {
        const mv::UnitView u = movement_->view(s.u->id);
        const mv::V2 d = t.pos - u.pos;
        const float a = mv::dot(v, v) - u.max_speed * u.max_speed, b = 2.0f * mv::dot(d, v);
        const float c = mv::dot(d, d) + (t.z - u.z) * (t.z - u.z);
        float when = -1.0f;
        if (std::fabs(a) < 0.0001f) {
            if (b != 0.0f) when = -c / b;
        } else if (const float root = b * b - 4.0f * a * c; root >= 0.0f) {
            const float r = dmath::sqrt(root), x = (r - b) / (2.0f * a), y = (-b - r) / (2.0f * a);
            when = std::min(x, y) > 0.0f ? std::min(x, y) : std::max(x, y);
        }
        if (when < 0.0f || (first >= 0.0f && when >= first)) continue;
        const float far = dmath::sqrt(c);
        first = far > reach ? when * (1.0f - reach / far) : 0.0f;
    }
    if (first <= 0.0f) return {};
    const auto& box = mode.bounds();
    const mv::V2 at = movement_->space_position_ahead(target, frame_, static_cast<uint32_t>(first));
    return mv::V2{std::clamp(at.x, box.min.x, box.max.x), std::clamp(at.y, box.min.y, box.max.y)} - t.pos;
}

// 0x5d55f0: one ship of the layer that cannot hit the target from where it is, nor from the end of its path once the target is
// where it will be, and the layer is placed again. Not while a ship waits for its path, nor without sight of the target.
bool TacticalBattle::space_attack_lost(const TacticalMode& mode, std::span<const SpaceAttacker> layer, float reach) {
    const auto& st = mode.primary();
    const mv::V2 lead = space_attack_lead(mode, layer, reach);
    bool lost = false;
    for (const SpaceAttacker& a : layer) {
        const objects::ObjectId id = a.u->id;
        bool hidden = false, stealthed = false;
        attack_target_unseen(st, *a.u, a.t->id, hidden, stealthed);
        const auto end = movement_->space_path_end(id);
        if (hidden || stealthed || !end) return false;
        const auto origin = combat_->can_hit_origin(id);
        const auto now = space_attack_coverage(a, {origin.x, origin.y, origin.z});
        // the target stays where it is, so the end of the path moves back by the lead
        const auto then = space_attack_coverage(a, {end->x - lead.x, end->y - lead.y, movement_->view(id).z});
        lost |= now == tc::CanHit::InsideMinRange ||
                (now == tc::CanHit::OutOfMaxRange && then != tc::CanHit::Yes && then != tc::CanHit::LineBlocked);
    }
    return lost;
}

// What the arc lies around. On a station it is the chosen hard point (#1837). On a target whose Space_Layer is a ship's it is
// the ship's centre (0x583930), while the range is still measured to the hard point.
// [port] The hard point again when a ship of the layer could not reach it from its place around the centre: retail's rule
// leaves the far end of an Executor out of range for good, read in the decompile and seen by nobody.
bool TacticalBattle::space_attack_around_ship(TacticalMode& mode, std::span<const SpaceAttacker> layer, mv::V2 lead) {
    return std::all_of(layer.begin(), layer.end(), [&](const SpaceAttacker& a) {
        const uint32_t on = combat_->data().units[combat_->desc_index(a.t->id)].space_layer;
        if (on == 0 || on == 0x8 || on == 0x10) return false;  // unset, StaticObject, Land
        const Vec3 centre = mode.primary().position(a.t->h);
        const mv::V2 at = space_attack_point(mode, *a.u, {centre.x + lead.x, centre.y + lead.y, centre.z}, space_attack_stand_off(a));
        const auto hit = space_attack_coverage(a, {at.x - lead.x, at.y - lead.y, movement_->view(a.u->id).z});
        return hit == tc::CanHit::Yes || hit == tc::CanHit::LineBlocked;
    });
}

float TacticalBattle::space_attack_stand_off(const SpaceAttacker& a) const {
    return a.reach > 0.0f ? combat_->space_attack_offset(a.u->id, a.t->id, a.reach, a.hardpoint) : 0.0f;
}

// Ships that can hit hold where they are, the others get a place on the arc (0x5d2060). A follow plans only the layers that
// lost the target.
void TacticalBattle::plan_space_attack(TacticalMode& mode, std::span<const objects::ObjectId> ships, objects::ObjectId block,
                                       SimRng& rng, SpaceAttackPlan plan) {
    const auto& st = mode.primary();
    const bool follow = plan == SpaceAttackPlan::Follow || plan == SpaceAttackPlan::HumanFollow;
    const bool attack_move = plan == SpaceAttackPlan::AttackMove;
    mv::MoveOrder order;
    if (attack_move) {
        const Vec3 tp = st.position(st.find(block));
        const auto& bounds = mode.bounds();
        order.destination = {std::clamp(tp.x, bounds.min.x, bounds.max.x), std::clamp(tp.y, bounds.min.y, bounds.max.y)};
        order.flags = mv::kMoveFlagAttackMove;
        order.goal_object = block;
    }
    order.search_from_goal = !attack_move;
    order.skip_destination_check = true;
    order.attack_again = follow;
    std::map<uint32_t, std::vector<SpaceAttacker>> layers;
    float reach = std::numeric_limits<float>::max();
    for (const auto id : ships) {
        const Unit* u = unit_by_id(id);
        if (!u || !u->movable || !u->alive || u->retreated || !st.alive(u->h) || !movement_->has_unit(id) ||
            movement_locked(id)) continue;
        if (!combat_->has_unit(id) || movement_->locomotor_of(id) == mv::LocomotorKind::Fighter) {
            if (attack_move) order.units.push_back(id);
            continue;
        }
        const auto a = space_attacker(mode, id, block);
        if (!a || (a->reach <= 0.0f && plan == SpaceAttackPlan::HumanFollow)) continue;
        // A ship on its hyperspace flight is in no coordinator yet (0x624dc0).
        if (follow && ((combat_->flags(id) & tc::kUnitRetreating) || l1_.departing(id) || arrival_locked(id) ||
                       !combat_->is_enemy(st.owner(u->h), st.owner(a->t->h)))) continue;
        reach = std::min(reach, a->reach);
        layers[a->layer].push_back(*a);
    }
    for (const auto& [bit, layer] : layers) {
        if (follow && !space_attack_lost(mode, layer, reach)) continue;
        const mv::V2 lead = space_attack_lead(mode, layer, reach);
        std::vector<SpaceAttacker> placed;
        for (const SpaceAttacker& a : layer) {
            const objects::ObjectId id = a.u->id;
            const tactical::Vec3 origin = combat_->can_hit_origin(id);
            const auto hit = !follow && a.reach > 0.0f ? combat_->can_hit_from(id, origin, a.t->id, nullptr, a.hardpoint)
                                                       : space_attack_coverage(a, {origin.x, origin.y, origin.z});
            if (hit == tc::CanHit::Yes || hit == tc::CanHit::LineBlocked) {
                order.holding.push_back(id);
                if (movement_->view(id).has_goal && !(follow && movement_->turning_in_place(id))) movement_->stop(std::span{&id, 1});
            } else {
                placed.push_back(a);
            }
        }
        const bool around_ship = space_attack_around_ship(mode, placed, lead);
        for (const SpaceAttacker& a : placed) {
            const objects::ObjectId id = a.u->id;
            const Vec3 centre = around_ship ? st.position(a.t->h) : a.tp;
            const Vec3 aim{centre.x + lead.x, centre.y + lead.y, centre.z};
            const float stand_off = space_attack_stand_off(a);
            const auto point = space_attack_point(mode, *a.u, aim, stand_off);
            if (order.attackers.empty()) {
                order.attack_target = {centre.x, centre.y};
                if (!attack_move) order.destination = point;
            }
            order.units.push_back(id);
            order.attackers.emplace(id, mv::MoveOrder::SpaceAttacker{point, {aim.x, aim.y}, stand_off, combat_->min_attack_distance(id)});
        }
    }
    if (!order.units.empty()) movement_->move(order, rng, frame_);
}

mv::V2 TacticalBattle::space_attack_point(TacticalMode& mode, const Unit& u, Vec3 tp, float stand_off) {
    const auto& bb = mode.bounds();
    const Vec3 up = mode.primary().position(u.h);
    const float dx = tp.x - up.x, dy = tp.y - up.y, d = dmath::sqrt(dx * dx + dy * dy);
    tp.x -= d > 0.0f ? dx * (stand_off / d) : stand_off;
    if (d > 0.0f) tp.y -= dy * (stand_off / d);
    return {std::clamp(tp.x, bb.min.x, bb.max.x), std::clamp(tp.y, bb.min.y, bb.max.y)};
}

void TacticalBattle::attack_approach(TacticalMode& mode, const Unit& u, Vec3 tp, SimRng& rng, objects::ObjectId goal,
                                     objects::ObjectId target, bool replan) {
    if (!u.movable || movement_locked(u.id)) return;  // a locked unit fires from where it stands (§28.9 [M])
    if (!space_ && target != objects::kNoObjectId && combat_) {  // s78n t25.3 (MOVEMENT §4.3.2): the attack block
        const objects::ObjectId one[] = {u.id};
        (void)land_attack_order(mode, one, target, tp, 0, replan, rng);
        return;
    }
    const tactical::Aabb& bb = mode.bounds();
    const Vec3 up = mode.primary().position(u.h);
    const float dx = tp.x - up.x, dy = tp.y - up.y, d = dmath::sqrt(dx * dx + dy * dy);
    const float range = std::max(u.range, 100.0f);
    // s78f review (FIGHTER_FLYING §4.11 B 1 / B 3 "new group move"): Move_To(object) gives a fighter a fresh formation
    // whose only block is the object block (an earlier stack, e.g. a carrier guard, is gone): the move's block names the
    // target (`goal`); in range, nobody moves and the formation is still replaced (fighter_new_order).
    const bool fighter = goal != objects::kNoObjectId && space_ && movement_->has_unit(u.id) &&
                         movement_->locomotor_of(u.id) == mv::LocomotorKind::Fighter;
    // Fighters keep the interim 70% / 80% rule (their attack runs are FighterFormation's).
    if (!fighter && space_) {
        plan_space_attack(mode, std::span{&u.id, 1}, target, rng, SpaceAttackPlan::Order);
    } else if (d > 0.8f * range) {
        const float k = (d - 0.7f * range) / d;
        mv::MoveOrder o;
        o.units = {u.id};
        o.destination = {std::clamp(up.x + dx * k, bb.min.x, bb.max.x), std::clamp(up.y + dy * k, bb.min.y, bb.max.y)};
        if (fighter) o.goal_object = goal;
        // s78n t20 (MOVEMENT §4.3.1 item 2): the approach stands for an object-goal block - no destination check (space;
        // land attack approaches are the attack block above)
        o.skip_destination_check = true;
        movement_->move(o, rng, frame_);
    } else if (fighter) {
        mv::MoveOrder o;
        o.units = {u.id};
        o.destination = {std::clamp(tp.x, bb.min.x, bb.max.x), std::clamp(tp.y, bb.min.y, bb.max.y)};
        o.goal_object = goal;
        movement_->fighter_new_order(o, frame_);
    }
}

}  // namespace alamo::sim
