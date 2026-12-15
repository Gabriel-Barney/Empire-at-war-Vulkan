#include "tactical_battle_internal.hpp"
#include "alamo/core/frames.hpp"

namespace alamo::sim {

// ---- q6: attack on a TEAM container (tactical_battle.hpp TeamAttack) -------------------------------------------------

const TacticalBattle::Container* TacticalBattle::team_target(objects::ObjectId id) const {
    if (id == objects::kNoObjectId) return nullptr;
    for (const Container& c : teams_.containers)
        if (c.id == id) return c.team && !c.removed && c.alive > 0 ? &c : nullptr;
    return nullptr;
}

objects::ObjectId TacticalBattle::team_pick(const TacticalMode& mode, const Container& c, Vec3 from, objects::ObjectId group,
                                            std::vector<TeamPick>& picks) const {
    if (group != objects::kNoObjectId)
        for (const TeamPick& p : picks)
            if (p.group == group && p.container == c.id) return p.member;
    const objects::ObjectStore& st = mode.primary();
    const auto ci = static_cast<uint32_t>(&c - teams_.containers.data());
    objects::ObjectId best = objects::kNoObjectId;
    float bd = 0.0f;
    for (const Unit& m : units_) {  // ascending id: the first strict minimum keeps the lower id on a tie [port]
        if (m.container != ci || !m.alive || m.retreated || !combat_->has_unit(m.id) || !combat_->alive(m.id)) continue;
        if (combat_->flags(m.id) & (tc::kUnitGarrisoned | tc::kUnitSkipTargeting)) continue;  // 0x5680b0 test 2 / untargetable
        const Vec3 p = st.position(m.h);
        const float dx = p.x - from.x, dy = p.y - from.y, d = dx * dx + dy * dy;
        if (best == objects::kNoObjectId || d < bd) {
            best = m.id;
            bd = d;
        }
    }
    if (group != objects::kNoObjectId && best != objects::kNoObjectId) picks.push_back({group, c.id, best});
    return best;
}

void TacticalBattle::team_attack_set(objects::ObjectId attacker, objects::ObjectId container, objects::ObjectId member, bool goal) {
    auto it = std::lower_bound(teams_.team_attacks.begin(), teams_.team_attacks.end(), attacker,
                               [](const TeamAttack& r, objects::ObjectId v) { return r.attacker < v; });
    if (it == teams_.team_attacks.end() || it->attacker != attacker) it = teams_.team_attacks.insert(it, TeamAttack{});
    *it = TeamAttack{attacker, container, member, goal};
}

void TacticalBattle::team_attack_drop(std::span<const objects::ObjectId> ids) {
    attack_block_drop(ids);  // s78n t20 stage A: the same writers end the land attack block
    if (teams_.team_attacks.empty()) return;
    for (const objects::ObjectId id : ids) {
        const auto it = std::lower_bound(teams_.team_attacks.begin(), teams_.team_attacks.end(), id,
                                         [](const TeamAttack& r, objects::ObjectId v) { return r.attacker < v; });
        if (it != teams_.team_attacks.end() && it->attacker == id) teams_.team_attacks.erase(it);
    }
}

// Serial, after this tick's combat events (deaths, container removals) and before the order queues advance. Per record in
// attacker order: the order ends when the container is gone or no longer hostile, or when combat no longer holds a member of
// it (the order was dropped: fog, stealth, an owner change; or replaced). Otherwise the attacker's combat target becomes the
// current pick; a pick after the old member died also re-runs the order's approach move (and the squadron goal when the
// goal was the member) [port: the original's attacker follows the container object block; the port moves once per pick].
void TacticalBattle::team_attack_service(TacticalMode& mode, SimRng& rng) {
    if (teams_.team_attacks.empty() || !combat_) return;
    const objects::ObjectStore& st = mode.primary();
    std::vector<TeamPick> picks;
    const auto live_unit = [this](const Unit* x) { return x && x->alive && !x->retreated && combat_->has_unit(x->id) && combat_->alive(x->id); };
    const auto keep = [&](TeamAttack& r) {
        const Unit* u = unit_by_id(r.attacker);
        if (!live_unit(u)) return false;
        const Container* ct = team_target(r.container);
        if (!ct) {
            // The container left with its last member: the order ends with it. A land team member runs no scan of its own
            // (TeamTargeting is the container's), so nothing else drops the dead member it still names.
            if (combat_->ordered_target(u->id) == r.member && !live_unit(unit_by_id(r.member))) {
                combat_->clear_order(u->id);
                if (r.goal) combat_->set_attack_goal(u->id, tc::kNoObject);
            }
            return false;
        }
        if (!combat_->is_enemy(st.owner(u->h), st.owner(ct->h))) return false;
        const auto ci = static_cast<uint32_t>(ct - teams_.containers.data());
        const Unit* mu = unit_by_id(r.member);
        const bool member_live = live_unit(mu);
        const objects::ObjectId cur = combat_->ordered_target(u->id);
        bool lost = !member_live;
        if (cur != r.member) {
            const Unit* cu = cur != tc::kNoObject ? unit_by_id(cur) : nullptr;
            if (cu && cu->container == ci) {
                r.member = cur;  // a squadmate's order (combat share group) named another member
                lost = !live_unit(cu);
            } else if (cur != tc::kNoObject || member_live) {
                return false;  // dropped or replaced
            }
        }
        const objects::ObjectId m = team_pick(mode, *ct, st.position(u->h), combat_->share_group(u->id), picks);
        if (m == objects::kNoObjectId) {  // no member can be attacked (all garrisoned): the order ends, the target goes
            combat_->clear_order(u->id);
            if (r.goal) combat_->set_attack_goal(u->id, tc::kNoObject);
            return false;
        }
        if (m == cur) return true;
        combat_->order_attack(u->id, m, -1);
        if (r.goal) combat_->set_attack_goal(u->id, m, -1);
        r.member = m;
        const int32_t player = st.owner(u->h);
        if (space_ && r.goal && player >= 0 && galaxy_ && static_cast<size_t>(player) < galaxy_->players().size() &&
            galaxy_->players()[static_cast<size_t>(player)].human && movement_->has_unit(u->id) &&
            movement_->view(u->id).locomotor != mv::LocomotorKind::Fighter) {
            // A replacement member is a fresh firing position, including an in-range hold.
            bool hidden = false, stealthed = false;
            attack_target_unseen(st, *u, m, hidden, stealthed);
            if (!hidden && !stealthed && !(combat_->flags(u->id) & tc::kUnitRetreating) && !l1_.departing(u->id))
                attack_approach(mode, *u, st.position(unit_by_id(m)->h), rng, m, m);
        } else if (lost) {
            const Vec3 tp = st.position(unit_by_id(m)->h);
            if (!movement_locked(u->id) && !movement_->fighter_squad(ct->id))
                fighter_order(std::span<const objects::ObjectId>(&u->id, 1), 0, tp, m);
            attack_approach(mode, *u, tp, rng, objects::kNoObjectId, m, true);  // land - a re-plan (slot kept)
        }
        return true;
    };
    size_t w = 0;
    for (size_t i = 0; i < teams_.team_attacks.size(); ++i)
        if (keep(teams_.team_attacks[i])) teams_.team_attacks[w++] = teams_.team_attacks[i];
    teams_.team_attacks.resize(w);
}

// ---- s78n t20 stage A: land attack blocks (tactical_battle.hpp AttackBlock) -------------------------------------------

bool TacticalBattle::standin_recheck(const Unit& u, objects::ObjectId enemy) const {
    if (space_ || !combat_ || !movement_ || !combat_->has_unit(u.id)) return false;
    const objects::ObjectId mover = attack_mover(u.id);
    if (!movement_->has_unit(mover)) return false;
    const mv::UnitView v = movement_->view(mover);
    if (v.has_goal || v.pushed) return false;
    const tc::CanHit c = attack_can_hit(u.id, enemy);
    return c != tc::CanHit::Yes && c != tc::CanHit::NoTarget;
}

objects::ObjectId TacticalBattle::attack_mover(objects::ObjectId unit) const {
    objects::ObjectId c = objects::kNoObjectId;
    mv::V2 slot;
    return movement_ && movement_->team_slot(unit, c, slot) && c >= 0 ? c : unit;
}

tc::CanHit TacticalBattle::attack_can_hit(objects::ObjectId unit, objects::ObjectId target) const {
    const objects::ObjectId mover = attack_mover(unit);
    if (mover == unit || !movement_ || !movement_->has_unit(mover)) return combat_->can_hit(unit, target);
    tactical::Vec3 from = combat_->can_hit_origin(unit);  // its z (the lob solver's start height)
    const mv::V2 p = movement_->view(mover).pos;
    from.x = p.x;
    from.y = p.y;
    return combat_->can_hit_from(unit, from, target);
}

tc::CanHit TacticalBattle::attack_can_hit_at(objects::ObjectId unit, objects::ObjectId target, Vec3 point) const {
    if (combat_->has_unit(target)) return attack_can_hit(unit, target);
    tactical::Vec3 from = combat_->can_hit_origin(unit);
    const objects::ObjectId mover = attack_mover(unit);
    if (movement_ && movement_->has_unit(mover)) {
        const mv::V2 p = movement_->view(mover).pos;
        from.x = p.x;
        from.y = p.y;
    }
    return combat_->can_hit_point(unit, from, tactical::Vec3{point.x, point.y, point.z}, 0.0f);
}

void TacticalBattle::attack_block_set(objects::ObjectId unit, objects::ObjectId target, uint8_t flags, Vec3 goal, int32_t hp) {
    if (space_ || !movement_ || target == objects::kNoObjectId) return;
    const Unit* u = unit_by_id(unit);
    if (!u || !u->movable) return;
    const objects::ObjectId mover = attack_mover(unit);
    if (!movement_->has_unit(mover)) return;
    auto it = std::lower_bound(teams_.attack_blocks.begin(), teams_.attack_blocks.end(), mover,
                               [](const AttackBlock& r, objects::ObjectId v) { return r.mover < v; });
    if (it == teams_.attack_blocks.end() || it->mover != mover) it = teams_.attack_blocks.insert(it, AttackBlock{});
    // [port] the first check 30 frames after the order (the formation timer F +0x1d8 is set at its first state-1 step)
    *it = AttackBlock{mover, target, flags, frame_ + 30u, goal.x, goal.y, goal.x, goal.y, goal.z, 0u, hp};
}

void TacticalBattle::attack_block_drop(std::span<const objects::ObjectId> ids) {
    if (teams_.attack_blocks.empty()) return;
    for (const objects::ObjectId id : ids) {
        const objects::ObjectId mover = attack_mover(id);
        const auto it = std::lower_bound(teams_.attack_blocks.begin(), teams_.attack_blocks.end(), mover,
                                         [](const AttackBlock& r, objects::ObjectId v) { return r.mover < v; });
        if (it != teams_.attack_blocks.end() && it->mover == mover) teams_.attack_blocks.erase(it);
    }
}

objects::ObjectId TacticalBattle::attack_lead(objects::ObjectId mover) {
    if (!movement_ || !movement_->is_land_team_container(mover)) return mover;
    for (const auto& [mid, slot] : movement_->land_team_slots(mover)) {
        (void)slot;
        const Unit* m = unit_by_id(mid);
        if (m && m->alive && !m->retreated && combat_->has_unit(mid)) return mid;
    }
    return objects::kNoObjectId;
}

bool TacticalBattle::pending_ability_ranges(objects::ObjectId unit, float& min_range, float& max_range, objects::ObjectId& on) const {
    // the unit's pending targeted ability, else its squad container's (AbilitySystem keeps a squad's on the container)
    on = objects::kNoObjectId;
    if (!abilities_) return false;
    for (const objects::ObjectId id : {unit, attack_mover(unit)})
        if (abilities_->pending_ranges(id, min_range, max_range)) {
            on = abilities_->pending_target(id);
            return true;
        }
    return false;
}

Vec3 TacticalBattle::attack_stage_goal(const TacticalMode& mode, std::span<const objects::ObjectId> ids, objects::ObjectId target,
                                       Vec3 tp, size_t movers) {
    // bkt1 t01 (0x40e260, BKT1_ATTACK_RE §1.2 [H], TACTICAL_COMBAT §2.8; the AI's Attack_Move staging and stage
    // A's per-plan staging merged). M = the first unit with the largest minimum range: its type's
    // Targeting_Min_Attack_Distance, or its pending targeted ability's Activation_Min_Range when > 0. Only when M is inside
    // that min range of T is G moved:
    //   - crush case: a one-member formation whose M has SQUASH and T Is_Squashable (or M Is_Supercrusher and T
    //     Is_Squashable_By_Supercrusher) -> G = T's position (no hostility test);
    //   - else d = min + 0.2 x (Get_Base_Attack_Range(M) - min) and G = the free-position search 0x440f90 (mode 3) around
    //     M: rings centred on M from R0 = max(0, min - |M - G|) (3-D), step 1.0 growing by 0.8 up to min(1.5 r, 10)
    //     (r = M's hard footprint radius; maxStep 5 when r = 0), 20 rings, n = trunc(2 pi R / r) + 1 samples (at least
    //     4 after ring 0), counter-clockwise from the T -> M direction; the first sample >= d from G (3-D, the sample at
    //     M's z), inside the map extents and in M's zone for M's own movement class wins. None: G stays at T's point.
    // (the gate: slot 46 with the ability's Activation_Min_Range when M's pending ability is on T, else the type's)
    objects::ObjectId m = objects::kNoObjectId;
    float mn = 0.0f, gate = 0.0f;
    for (const objects::ObjectId id : ids) {
        if (!combat_->has_unit(id)) continue;
        const float tmin = combat_->min_attack_distance(id);
        float v = tmin, g = tmin;
        float amin = 0.0f, amax = 0.0f;
        objects::ObjectId on = objects::kNoObjectId;
        if (pending_ability_ranges(id, amin, amax, on) && amin > 0.0f) {
            v = std::max(v, amin);
            if (on == target) g = amin;
        }
        if (v > mn) {
            mn = v;
            gate = g;
            m = id;
        }
    }
    if (m == objects::kNoObjectId || !combat_->inside_min_range_of(m, target, gate)) return tp;
    const Unit* mu = unit_by_id(m);
    if (!mu) return tp;
    const objects::GameObjectTypes& types = catalog_->types();
    const Unit* tu = unit_by_id(target);
    if (movers == 1 && attack_mover(m) == m && tu && mu->type < types.size() && tu->type < types.size() &&
        types.has_behavior(mu->type, objects::BehaviorSet::Union, 0x26)) {  // SQUASH
        const bool squash = types.get(tu->type, objects::tags::Is_Squashable) ||
                            (types.get(mu->type, objects::tags::Is_Supercrusher) && types.get(tu->type, objects::tags::Is_Squashable_By_Supercrusher));
        if (squash) return tp;
    }
    const float d = mn + 0.2f * (combat_->base_attack_range_of(m) - mn);
    const Vec3 mp = mode.primary().position(mu->h);
    const objects::ObjectId mover = attack_mover(m);
    const uint32_t mask = movement_ && movement_->has_unit(mover) ? movement_->mask_of(mover) : 0u;
    float hx = 0.0f, hy = 0.0f;
    unit_half_extents(*mu, hx, hy);
    const float r = dmath::sqrt(hx * hx + hy * hy);
    const float max_step = std::min(r > 0.0f ? 1.5f * r : 5.0f, 10.0f);
    const tactical::Aabb box = map_extents(mode);
    const float yaw = dmath::atan2(mp.y - tp.y, mp.x - tp.x);
    const auto dist3 = [](Vec3 a, Vec3 b) {
        const float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
        return dmath::sqrt((dx * dx + dy * dy) + dz * dz);
    };
    float R = std::max(0.0f, mn - dist3(mp, tp));
    float step = 1.0f;
    for (int ring = 0; ring < 20; ++ring) {
        int32_t n = r > 0.0f ? static_cast<int32_t>(std::min(R * 2.0f * dmath::kPiF / r, 4096.0f)) + 1 : 1;
        if (ring > 0) n = std::max<int32_t>(4, n);
        for (int32_t k = 0; k < n; ++k) {
            const float th = 2.0f * dmath::kPiF * static_cast<float>(k) / static_cast<float>(n) + yaw;
            const Vec3 q{mp.x + R * dmath::cos(th), mp.y + R * dmath::sin(th), mp.z};
            if (d > dist3(q, tp)) continue;
            if (q.x < box.min.x || q.x > box.max.x || q.y < box.min.y || q.y > box.max.y) continue;
            if (!movement_ || !mv::zone_connected(movement_->regions(), mask, {mp.x, mp.y}, {q.x, q.y})) continue;
            return q;  // land_attack_order reads its x / y; the fire trim's end height is C's
        }
        R += step;
        step = std::min(step + 0.8f, max_step);
    }
    return tp;
}

TacticalBattle::AttackPlan TacticalBattle::land_attack_order(TacticalMode& mode, std::span<const objects::ObjectId> ids,
                                                            objects::ObjectId target, Vec3 tp, uint8_t flags, bool replan,
                                                            SimRng& rng, bool guard, bool repath) {
    if (space_ || !movement_ || !combat_) return AttackPlan::None;
    const objects::ObjectStore& st = mode.primary();
    const Unit* tu = unit_by_id(target);
    mv::MoveOrder o;
    std::vector<objects::ObjectId> movers;
    for (const objects::ObjectId id : ids) {
        const Unit* u = unit_by_id(id);
        if (!u || !u->alive || u->retreated || !u->movable || movement_locked(id)) continue;
        const objects::ObjectId mover = attack_mover(id);
        if (!movement_->has_unit(mover)) continue;
        if (std::find(o.units.begin(), o.units.end(), id) == o.units.end()) o.units.push_back(id);
        if (std::find(movers.begin(), movers.end(), mover) == movers.end()) movers.push_back(mover);
    }
    if (o.units.empty()) return AttackPlan::None;
    // The target's footprint half extents (0x396850): its movement unit's, else the type's hard extents.
    // cmb2 t04 (BKT1_ATTACK_RE §1.1 step 4 / §1.3, FIGHTER_FLYING §4.11 D 7 [H]): the hard point the movers' block names
    // (the first mover's block on this target): C is its position (0x396ce0) and the engagement range adds 0x397780(T)
    int32_t hp = -1;
    for (const objects::ObjectId mover : movers) {
        const auto it = std::lower_bound(teams_.attack_blocks.begin(), teams_.attack_blocks.end(), mover,
                                         [](const AttackBlock& b, objects::ObjectId m) { return b.mover < m; });
        if (it == teams_.attack_blocks.end() || it->mover != mover) continue;
        if (it->target == target) hp = it->hp;
        break;
    }
    // a hard point no longer targetable: the object (review); a re-plan's tp is already the block's last-observed point
    // (keep() writes the hard point's position into it while the target is seen), so only a first order reads it here
    if (hp >= 0 && !(combat_->has_unit(target) && combat_->hardpoint_targetable(target, static_cast<uint32_t>(hp)))) hp = -1;
    if (hp >= 0 && !replan) {
        tactical::Vec3 hpp;
        if (combat_->hardpoint_world(target, hp, hpp)) tp = Vec3{hpp.x, hpp.y, hpp.z};
    }
    float thx = 0.0f, thy = 0.0f;
    if (movement_->has_unit(target)) {
        const mv::V2 h = movement_->collision_half(target);
        thx = h.x;
        thy = h.y;
    } else if (tu) {
        unit_half_extents(*tu, thx, thy);
    }
    // s78n t25.4, cmb1 t05 retag [H] (BKR1 Q7): a guard block is not staged (G = C; 0x40e260 acts only on a top whose flag 0x02
    // is clear)
    // cmb3 t01 (a) (BKR2 Q6 / BKT1_ATTACK_RE §1.2.1 [H]): T's goal point is clamped to the playable box (0x583680)
    // before the staging; a staged sample already passed the staging's map-box test (land vf +0x1f8: the whole terrain,
    // FOG_OF_WAR §1.2) and is taken as found, so one in the strip outside the playable box is not moved onto its edge
    const tactical::Aabb& bb = mode.bounds();
    const Vec3 tcl{std::clamp(tp.x, bb.min.x, bb.max.x), std::clamp(tp.y, bb.min.y, bb.max.y), tp.z};
    const Vec3 g = guard ? tcl : attack_stage_goal(mode, o.units, target, tcl, movers.size());
    o.destination = {g.x, g.y};  // (review: a staged sample passed the zone test 0x50eeb0 for M's class, so a path reaches it)
    o.flags = static_cast<uint8_t>(flags & ~kAttackBlockNoLock);  // the host-only bit stays here
    o.goal_object = -1;  // land: the block's object is attack.target
    o.attack.target = target;
    o.attack.c = {tp.x, tp.y};
    o.attack.cz = tp.z;
    o.attack.g = o.destination;
    o.attack.t_hx = thx;
    o.attack.t_hy = thy;
    o.attack.replan = replan;
    o.attack.guard = guard;  // s78n t25.4
    if (guard && tu) {  // cmb1 t05 (BKR1 Q7 (a) [H]): a LAND_OBSTACLE guarded object widens the guard range by 0x397780(T)
        const objects::GameObjectTypes& types = catalog_->types();
        o.attack.guard_obstacle = tu->type < types.size() && types.has_behavior(tu->type, objects::BehaviorSet::Union, 0x14);
        o.attack.t_radius = combat_->has_unit(target) ? combat_->target_radius(target) : 0.0f;
    }
    // 0x410e90's gate: the target point not fogged for the first unit's owner, and not a stealthed target the first unit
    // cannot target (Target_Stealth_Units)
    // cmb1 t06 (BKR2 Q6 [H]): 0x410e90's gate is the object test FOW_Object_Hidden(members[0]'s owner, T, force 1) and the
    // stealth test (no trim for an unseen target: the formation walks to its last-observed point)
    const Unit* first = unit_by_id(o.units.front());
    // s78n t26 review round 3 (FIGHTER_FLYING §4.11 E [H], 0x40edd0): c is false for a target hidden for the first unit's
    // owner or stealthed against its type - no item-6 stop; G 5: a re-path keeps the standing in-range members
    bool hidden = false, stealthed = false;
    attack_target_unseen(st, *first, target, hidden, stealthed);
    o.attack.trim = !hidden && !stealthed;
    o.attack.unseen = hidden || stealthed;
    o.attack.repath = repath && replan;
    for (const objects::ObjectId mover : movers) {
        const objects::ObjectId lead = attack_lead(mover);
        mv::LandAttackUnit e;
        e.id = mover;
        if (lead != objects::kNoObjectId && combat_->has_unit(lead)) {
            e.range = combat_->attack_range(lead);  // 0x3749d0 (Get_Base_Attack_Range)
            // 0x4f6e40 (§4.3.2 item 1; bkt1 t01, BKT1_ATTACK_RE §1.1 [H]): a pending targeted ability with an
            // Activation_Max_Range > 0 gives min(range, that range) - no extent, no guard cap; else + min(hx, hy) of the
            // target's extents, or (the block names a hard point) + 0x397780(T): the joint-box diagonal of a land
            // squad container, else Scale_Factor x the soft footprint radius (CombatSystem::target_radius)
            float amin = 0.0f, amax = 0.0f;
            objects::ObjectId on = objects::kNoObjectId;
            if (pending_ability_ranges(lead, amin, amax, on) && amax > 0.0f) {
                e.engage = std::min(e.range, amax);
            } else {
                e.engage = e.range + (hp >= 0 ? combat_->target_radius(target) : std::min(thx, thy));
                // s78n t25.4 (item 1): a guard block's engagement range is capped at Land_Guard_Range (GC +0x11ec4)
                if (guard) e.engage = std::min(e.engage, movement_->constants().land_guard_range);
            }
            const tc::CanHit c = attack_can_hit_at(lead, target, tp);  // a marker by geometry
            e.in_range = c == tc::CanHit::Yes || c == tc::CanHit::LineBlocked;  // slots 44 / 45: range only
            e.melee = combat_->melee_attacker(lead);
            // s78o: TARGETING - a weapon range, or a grenade arc (can_hit answers more than NoTarget)
            e.targeting = e.range > 0.0f || c != tc::CanHit::NoTarget;
        } else {
            e.targeting = false;  // not a combat unit: no TARGETING
        }
        o.attack.units.push_back(e);
    }
    const uint32_t stops = movement_->stats().attack_stops;
    movement_->clear_attack_plan_failures();
    movement_->move(o, rng, frame_);
    // cmb2 t03 (BKR2 Q7 item 6 [H]): a failed plan keeps the block; its plan is tried again once 2 x FPS < now - frame
    bool failed = false;
    for (const objects::ObjectId mover : movers)
        if (movement_->attack_plan_failed(mover)) {
            failed = true;
            const auto it = std::lower_bound(teams_.attack_blocks.begin(), teams_.attack_blocks.end(), mover,
                                             [](const AttackBlock& b, objects::ObjectId m) { return b.mover < m; });
            if (it != teams_.attack_blocks.end() && it->mover == mover) it->retry = frame_ + 61u;
        }
    if (failed) {
        ++stats_.attack_plan_retries;
        return AttackPlan::Failed;
    }
    for (const objects::ObjectId mover : movers)
        if (movement_->view(mover).has_goal) return AttackPlan::Moved;
    return movement_->stats().attack_stops != stops ? AttackPlan::Stopped : AttackPlan::None;
}

void TacticalBattle::attack_target_unseen(const objects::ObjectStore& st, const Unit& unit, objects::ObjectId target,
                                          bool& hidden, bool& stealthed) {
    // the block's object: a squad member's container (FIGHTER_FLYING §4.11 D 1 / D 7: blocks name the team container; its
    // fog test uses the team box, FOG_OF_WAR §5.2), else the unit
    objects::ObjectId obj = target;
    const Unit* tu = unit_by_id(target);
    if (tu && tu->container < teams_.containers.size() && teams_.containers[tu->container].id != objects::kNoObjectId)
        obj = teams_.containers[tu->container].id;
    hidden = fog_object_hidden(st.owner(unit.h), obj, true);
    stealthed = false;
    if (abilities_ && (abilities_->is_stealthed(target, frame_) || (obj != target && abilities_->is_stealthed(obj, frame_)))) {
        const objects::GameObjectTypes& types = catalog_->types();
        stealthed = !(unit.type < types.size() && types.get(unit.type, objects::tags::Target_Stealth_Units));
    }
}

void TacticalBattle::attack_block_service(TacticalMode& mode, SimRng& rng) {
    if (teams_.attack_blocks.empty() || space_ || !combat_ || !movement_) return;
    const objects::ObjectStore& st = mode.primary();
    const auto live = [&](const Unit* x) { return x && x->alive && !x->retreated && st.alive(x->h) && combat_->has_unit(x->id); };
    struct Checked {  // this pass's checked blocks (ascending mover)
        objects::ObjectId mover, lead, tid;
        bool due, plan, halted;
        bool locked = false;                   // the block's lead is movement-locked (not a formation lead)
        bool repath = false, dropped = false;  // s78n t26 review round 3: a moving formation's re-path (G 5); C 3's drop
        bool at_p = false;                     // C 3: the plan goes toward p (an unseen target after arrival)
        Vec3 p{};
    };
    std::vector<Checked> checked;
    const auto keep = [&](AttackBlock& r) {
        if (!movement_->has_unit(r.mover)) return false;
        const Container* ct = team_target(r.target);
        // cmb2 t06 (BKT1_ATTACK_RE §3 [H]): a no-lock block (unit Attack_Move) may name an object that is not a combat unit
        // (a story marker): it lasts while the object is alive in the store
        const bool point_target = !ct && (r.flags & kAttackBlockNoLock) != 0 && !combat_->has_unit(r.target);
        if (point_target ? !st.alive(st.find(r.target)) : (!ct && !live(unit_by_id(r.target)))) return false;  // the target died (signal 0x10)
        // The unit the target is attacked through: the target itself, or (a TEAM container) the member the lead's order names.
        const auto names = [&](const Unit* x) -> objects::ObjectId {
            if (!live(x)) return objects::kNoObjectId;
            for (const tc::ObjectId o : {combat_->ordered_target(x->id), combat_->attack_goal(x->id)}) {
                if (o == tc::kNoObject) continue;
                if (!ct) {
                    if (o == r.target) return o;
                    continue;
                }
                const Unit* ou = unit_by_id(o);
                if (live(ou) && ou->container < teams_.containers.size() && &teams_.containers[ou->container] == ct) return o;
            }
            return objects::kNoObjectId;
        };
        const Unit* lead = nullptr;
        objects::ObjectId tid = objects::kNoObjectId;
        if (movement_->is_land_team_container(r.mover)) {
            for (const auto& [mid, slot] : movement_->land_team_slots(r.mover)) {
                (void)slot;
                const Unit* m = unit_by_id(mid);
                tid = names(m);
                if (tid != objects::kNoObjectId) {
                    lead = m;
                    break;
                }
            }
        } else {
            lead = unit_by_id(r.mover);
            tid = names(lead);
        }
        // bkt1 t05 (BKT1_ATTACK_RE §3 [H]): a unit Attack_Move on a non-hostile object - no unit's order names it
        // (nothing locks it), the block stands for the movement's object block alone: lead = the mover (a squad through
        // its first live member), C = the object
        if ((r.flags & kAttackBlockNoLock) != 0 && !ct) {
            const objects::ObjectId l = attack_lead(r.mover);
            lead = l == objects::kNoObjectId ? nullptr : unit_by_id(l);
            tid = r.target;
        }
        if (!lead || tid == objects::kNoObjectId) return false;  // the order no longer names the target
        // cmb1 t06 (BKR2 Q6 [H]): the last-observed point 0x584750, rewritten at every formation step (0x422b70) with the
        // lead as viewer ([port] the block's lead): hidden for the lead's owner -> frozen; stealthed against the lead's type
        // -> the formation lead's position (the member nearest the movers' centroid, set below where the formation's movers
        // are grouped); else the target's position (a TEAM container: the member the order names)
        {
            bool h = false, s = false;
            attack_target_unseen(st, *lead, tid, h, s);
            const Unit* ou = unit_by_id(tid);
            const objects::ObjectHandle oh = ou ? ou->h : st.find(tid);  // a marker is a store object
            if (!h && !s && st.alive(oh)) {
                // cmb2 t04 (FIGHTER_FLYING §4.11 D 7): a block naming a hard point reads the hard point's position
                Vec3 p = st.position(oh);
                tactical::Vec3 hpp;
                if (r.hp >= 0 && tid == r.target && combat_->hardpoint_targetable(tid, static_cast<uint32_t>(r.hp)) &&
                    combat_->hardpoint_world(tid, r.hp, hpp))
                    p = Vec3{hpp.x, hpp.y, hpp.z};
                r.ox = p.x;
                r.oy = p.y;
                r.oz = p.z;
            }
        }
        // s78n t26 review round 2: the checks are the attack formation's (below); here the timer gate only. a
        // locked lead no longer suspends its formation here - the formation's lead is picked below among unlocked members.
        checked.push_back({r.mover, lead->id, tid, frame_ >= r.next, false, false, movement_locked(lead->id), false, false, false, Vec3{}});
        return true;
    };
    size_t w = 0;
    for (size_t i = 0; i < teams_.attack_blocks.size(); ++i)
        if (keep(teams_.attack_blocks[i])) teams_.attack_blocks[w++] = teams_.attack_blocks[i];
    teams_.attack_blocks.resize(w);
    const auto bi = [&](objects::ObjectId mover) {
        return std::lower_bound(teams_.attack_blocks.begin(), teams_.attack_blocks.end(), mover,
                                [](const AttackBlock& b, objects::ObjectId v) { return b.mover < v; });
    };
    // s78n t26 review round 2 (FIGHTER_FLYING §4.11 A / E [H]): the checks are per attack formation F - the blocks on the
    // same target whose movers share UnitView::atk_form (0: the block alone), in ascending mover order (lead: bkt1 t03
    // below). F is checked when its lead's block is due (0x410a60 / 0x4192b0: frame + int(FPS +
    // 0.5)); every member's timer then resets. c = 0x40edd0(F): EVERY member can hit from where it stands (each block's
    // lead: a squad through its first member that names the target, D 5); moving = some member has a goal; stopping =
    // the lead's Walk state 0x14 (End Move) or 0x15 (Pre Stopped: [port] never observed, the port's walk passes it within
    // the frame), or the block has flag 0x01 and the lead has no path (0x39ade0: no record on its path stack).
    //   - arrived (no member has a goal), no member on a collision-owned top record, and not c -> plan again (0x410a60);
    //   - moving, c, not stopping and D <= R -> the land stop: every member with a goal halts at once;
    //   - moving and (stopping and not c, or D > R) -> plan again.
    // bkt1 t03 (FIGHTER_FLYING §4.11 G 3 [H]): F's lead = the member nearest the 3-D centroid L of F's movers
    // (summed in member order; strict <, first wins) among the movers that stand off their goal point (the unit their
    // lead's order names, tid: D 5's tested member of a TEAM container target), [port] skipping movement-locked ones (hero clash, immobilize, landing, Lua lock:
    // they keep their order, A1_READINGS §28.9); fallback the first unlocked member. Every member locked: F is not
    // checked, the timers wait. F is checked when its lead's block is due.
    std::vector<uint8_t> grouped(checked.size(), 0);
    const auto pos3 = [&](objects::ObjectId id) {
        const mv::V2 p = movement_->view(id).pos;
        const objects::ObjectHandle h = st.find(id);
        return Vec3{p.x, p.y, st.alive(h) ? st.position(h).z : 0.0f};
    };
    for (size_t i0 = 0; i0 < checked.size(); ++i0) {
        if (grouped[i0]) continue;
        grouped[i0] = 1;
        const uint32_t form = movement_->view(checked[i0].mover).atk_form;
        std::vector<size_t> g{i0};
        if (form != 0)
            for (size_t j = i0 + 1; j < checked.size(); ++j)
                if (!grouped[j] && bi(checked[j].mover)->target == bi(checked[i0].mover)->target &&
                    movement_->view(checked[j].mover).atk_form == form) {
                    grouped[j] = 1;
                    g.push_back(j);
                }
        size_t i = checked.size();
        {
            Vec3 L{};
            for (const size_t j : g) {
                const Vec3 q = pos3(checked[j].mover);
                L.x += q.x;
                L.y += q.y;
                L.z += q.z;
            }
            const float inv = 1.0f / static_cast<float>(g.size());
            L = Vec3{L.x * inv, L.y * inv, L.z * inv};
            float best = 0.0f;
            size_t first_free = checked.size();
            for (const size_t j : g) {
                if (checked[j].locked) continue;
                if (first_free == checked.size()) first_free = j;
                const Vec3 q = pos3(checked[j].mover);
                const Unit* tu = unit_by_id(checked[j].tid);
                const Vec3 tc = st.position(tu ? tu->h : st.find(checked[j].tid));  // a marker
                if (q.x == tc.x && q.y == tc.y && q.z == tc.z) continue;  // its goal point is where it stands
                const float dx = q.x - L.x, dy = q.y - L.y, dz = q.z - L.z;
                const float dd = (dx * dx + dy * dy) + dz * dz;
                if (i == checked.size() || dd < best) {
                    best = dd;
                    i = j;
                }
            }
            if (i == checked.size()) i = first_free;
        }
        if (i == checked.size()) {  // every member locked: the formation waits
            for (const size_t j : g)
                if (checked[j].due) bi(checked[j].mover)->next = frame_ + 30u;
            continue;
        }
        // cmb2 t03 (BKR2 Q7 item 6 [H]): after a failed plan the formation is in state 0 - no 30-frame check, no C 3; the
        // plan (toward the last-observed point) runs at the first step with 2 x FPS < now - the failure frame
        {
            uint32_t retry = 0;
            for (const size_t j : g) retry = std::max(retry, bi(checked[j].mover)->retry);
            if (retry != 0) {
                if (frame_ >= retry) {
                    for (const size_t j : g) bi(checked[j].mover)->retry = 0;
                    checked[i].plan = true;
                }
                continue;
            }
        }
        const auto ri = bi(checked[i].mover);
        bool moving = false, pushed = false;
        for (const size_t j : g) {
            const mv::UnitView vj = movement_->view(checked[j].mover);
            moving = moving || vj.has_goal;
            pushed = pushed || vj.pushed;
        }
        const Unit* lead = unit_by_id(checked[i].lead);
        // The fog / stealth terms for the lead (0x41a9b0), read by C 3 below; c and the re-path test take members[0]'s
        // (cmb3 t01 (c), below). tid: the target unit the lead's order names (a TEAM container through that member).
        bool hidden = false, stealthed = false;
        attack_target_unseen(st, *lead, checked[i].tid, hidden, stealthed);
        // cmb1 t06 (BKR2 Q6 [H], review): stealthed (and not hidden) -> the last-observed point is the formation lead's
        // position (the member picked above, nearest the movers' centroid), on every block of the formation
        if (stealthed && !hidden) {
            const Vec3 np = st.position(lead->h);
            for (const size_t j : g) {
                const auto rj = bi(checked[j].mover);
                rj->ox = np.x;
                rj->oy = np.y;
                rj->oz = np.z;
            }
        }
        // cmb1 t06 (BKR2 Q6 [H]): every plan, re-path and C 3 test reads the block's last-observed point
        const Vec3 tp{ri->ox, ri->oy, ri->oz};
        // §4.11 C 3, BKR2 Q6 [H] (state 3 0x423070 on EVERY formation step, before the 30-frame 0x410a60; n = 1, the object
        // hidden or stealthed for the lead): P = 0x583200(top, lead) = the last-observed point (hidden: frozen; stealthed:
        // the lead's position). d = 2-D |L - P| (L the movers' centroid): d >= 40 -> state 0 and the plan in the same step
        // toward P (no item-6 stop, no fire trim: the target is unseen); d < 40 -> the block becomes a position block at L
        // (Set_Move kind 1, flags / theta / rho kept, clear) with the plan to L at once, and every member's attack order is
        // cleared (0x38d730(member, null) [M]). Not for an auto block on top of an order (n = 2): land_engage_service.
        const LandFormationRecord* lr = land_formation(checked[i].mover);
        const bool auto_top = lr && lr->pushed() != objects::kNoObjectId && lr->pushed() == ri->target;
        if (!moving && !pushed && (hidden || stealthed) && !auto_top) {
            mv::V2 L{0.0f, 0.0f};
            for (const size_t j : g) L = L + movement_->view(checked[j].mover).pos;
            L = L * (1.0f / static_cast<float>(g.size()));
            const float dx = L.x - tp.x, dy = L.y - tp.y;
            if (dx * dx + dy * dy >= 40.0f * 40.0f) {
                checked[i].plan = true;
                checked[i].at_p = true;
                checked[i].p = tp;
            } else {
                for (const size_t j : g) {
                    checked[j].dropped = true;
                    checked[j].p = Vec3{L.x, L.y, 0.0f};
                }
            }
            continue;
        }
        if (!checked[i].due) continue;
        for (const size_t j : g) bi(checked[j].mover)->next = frame_ + 30u;
        // cmb3 t01 (c) (FIGHTER_FLYING §4.11 E [H]): c (0x40edd0) and the re-path test 0x4165f0 take the fog / stealth
        // terms from members[0] (its owner, its type's Target_Stealth_Units) - [port] the formation's first mover's block
        // lead, as land_attack_order's trim gate takes the first unit - while C 3 above reads the lead (0x41a9b0). They
        // differ only in a formation that mixes types with and without Target_Stealth_Units.
        bool hidden0 = hidden, stealthed0 = stealthed;
        // (review: the object members[0]'s own block names - a TEAM container target: the member its order names)
        if (checked[g.front()].lead != checked[i].lead || checked[g.front()].tid != checked[i].tid)
            if (const Unit* m0 = unit_by_id(checked[g.front()].lead))
                attack_target_unseen(st, *m0, checked[g.front()].tid, hidden0, stealthed0);
        bool can = true;
        for (const size_t j : g) {
            const tc::CanHit c = attack_can_hit_at(checked[j].lead, checked[j].tid, tp);  // a marker by geometry
            can = can && (c == tc::CanHit::Yes || c == tc::CanHit::NoTarget);  // NoTarget: nothing tested (0x40edd0 true)
        }
        const float gx = tp.x - ri->gx, gy = tp.y - ri->gy, R = 0.5f * lead->range;
        const bool far = gx * gx + gy * gy > R * R;
        if (hidden0 || stealthed0) can = false;
        if (!moving) {
            if (pushed) continue;
            checked[i].plan = !can;  // arrived and some member cannot hit (FIGHTER_FLYING §4.11 A)
            continue;
        }
        // §4.11 C 1 / C 4 [H]: a hidden object - 0x4165f0 is false (no re-path) and c is false (no land stop); step 5 pops
        // nothing (n = 1): the formation walks on along its current path
        if (hidden0) continue;
        const mv::UnitView lv = movement_->view(checked[i].mover);
        const bool stopping =
            lv.walk_state == mv::LocoState::WalkEndMove || ((ri->flags & mv::kMoveFlagAttackMove) != 0 && !lv.has_goal);
        if (can && !stopping && !far) {  // §4.11 E: the land stop of F
            std::vector<objects::ObjectId> ids;
            for (const size_t j : g)
                if (movement_->view(checked[j].mover).has_goal) ids.push_back(checked[j].mover);
            movement_->halt(ids, frame_);  // s78n t20 review: no speed zeroing, the walk brakes through End Move
            ++stats_.attack_land_stops;
            for (const size_t j : g) checked[j].halted = true;
        } else if ((stopping && !can) || far) {
            checked[i].plan = true;
            checked[i].repath = true;  // 0x4192b0 step 4's re-path: G 5
        }
    }
    // s78n t25.3 (MOVEMENT §4.3.2 item 8, §4.6.2): the re-plans, in ascending mover order. A re-plan is the formation's:
    // it takes the lead of every block on the same target whose mover is in the same attack formation (atk_form != 0)
    // and was not land-stopped this pass; their timers reset together. No new formation (no ctor draw), no slot test.
    std::vector<uint8_t> done(checked.size(), 0);
    for (size_t i = 0; i < checked.size(); ++i) {
        if (!checked[i].plan || done[i]) continue;
        const auto ri = bi(checked[i].mover);
        const objects::ObjectId target = ri->target;
        const uint8_t flags = ri->flags;
        const uint32_t form = movement_->view(checked[i].mover).atk_form;
        const Vec3 tp = checked[i].at_p ? checked[i].p : Vec3{ri->ox, ri->oy, ri->oz};  // the last-observed point
        std::vector<objects::ObjectId> leads;
        for (size_t j = 0; j < checked.size(); ++j) {
            if (done[j] || checked[j].halted || checked[j].dropped) continue;
            if (j != i && (form == 0 || bi(checked[j].mover)->target != target || movement_->view(checked[j].mover).atk_form != form))
                continue;
            done[j] = 1;
            AttackBlock& rj = *bi(checked[j].mover);
            rj.next = frame_ + 30u;
            rj.gx = tp.x;
            rj.gy = tp.y;
            leads.push_back(checked[j].lead);
        }
        if (land_attack_order(mode, leads, checked[i].tid, tp, flags, true, rng, false, checked[i].repath) == AttackPlan::Moved)
            ++stats_.attack_reissues;
    }
    // s78n t26 review round 3 (FIGHTER_FLYING §4.11 C 3 [H]): the dropped blocks - each unit of the mover (a squad
    // container's members) loses its attack order and attack goal (a position block has none, TACTICAL_COMBAT §2.8), the
    // movement its attack block; the record goes. cmb1 t06 (BKR2 Q6 [H]): Set_Move(F, copy of the top as kind 1 at L, clear)
    // - the formation keeps a position block at L with the block's flags (its land formation record: goal L, no object; an
    // Attack_Move then scans as an arrived attack-move, BKR1 Q8) - and the plan to L runs at once: one move of the dropped
    // formation's units to L (state 0; the members re-form around their centroid, a lone unit stands).
    struct Drop {
        Vec3 l;
        uint8_t flags = 0;
        std::vector<objects::ObjectId> movers, units;
    };
    std::vector<Drop> drops;
    for (const Checked& c : checked) {
        if (!c.dropped) continue;
        auto d = std::find_if(drops.begin(), drops.end(), [&](const Drop& x) { return x.l.x == c.p.x && x.l.y == c.p.y; });
        if (d == drops.end()) {
            Drop nd;
            nd.l = c.p;
            const auto it = bi(c.mover);
            nd.flags = static_cast<uint8_t>(it->flags & (mv::kMoveFlagAttackMove | mv::kMoveFlagGuardMove));
            d = drops.insert(drops.end(), std::move(nd));
        }
        d->movers.push_back(c.mover);
    }
    if (drops.empty()) return;
    for (Drop& d : drops) {
        for (const objects::ObjectId mover : d.movers) {
            for (const objects::ObjectId u : land_mover_units(mover)) {
                d.units.push_back(u);
                if (!combat_->has_unit(u)) continue;
                combat_->clear_order(u);
                combat_->set_attack_goal(u, tc::kNoObject);
            }
            const auto it = bi(mover);
            if (it != teams_.attack_blocks.end() && it->mover == mover) teams_.attack_blocks.erase(it);
            ++stats_.attack_unseen_drops;
            if (LandFormationRecord* lr = land_formations_.find(mover)) {
                d.flags = lr->flags();
                lr->wait = false;  // #510: Set_Move plans the new stack (state 0); a state-6 wait ends
                // #488: Set_Move(F, {kind 1 at L, flags kept}, clear) - the stack becomes that one position block
                mv::FighterBlock b;
                b.kind = mv::kFighterBlockPosition;
                b.point = {d.l.x, d.l.y};
                b.flags = d.flags;
                (void)mv::stack_set_move(lr->blocks, b, true);
                lr->goal_z = d.l.z;
            }
        }
        movement_->clear_attack_block(d.movers);
        mv::MoveOrder o;
        for (const objects::ObjectId u : d.units)
            if (!movement_locked(u)) o.units.push_back(u);
        if (o.units.empty()) continue;
        const tactical::Aabb& bb = mode.bounds();
        o.destination = {std::clamp(d.l.x, bb.min.x, bb.max.x), std::clamp(d.l.y, bb.min.y, bb.max.y)};
        o.flags = d.flags;
        movement_->move(o, rng, frame_);
    }
}

}  // namespace alamo::sim
