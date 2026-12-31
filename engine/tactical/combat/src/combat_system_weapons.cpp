#include "alamo/core/run_coverage.hpp"
#include "combat_system_internal.hpp"

namespace alamo::tactical::combat {

// ================================================================================================
// weapons (section 3.1)
// ================================================================================================

float CombatSystem::weapon_delay(const Unit& u, const HardpointDesc* hd) const {
    // MCX4_T10_RE_ANSWERS §10 [H] (Fire_At 0x3825b0): W = [slot-0 entry] x (unit-ability WEAPON_DELAY multiplier, kind 1)
    // x [slot-1 entry], in that order (float32); an entry is the hardpoint type's per-mode delay table at the slot's
    // ability type, applied only while that ability is active.
    auto entry = [&](int s) {
        if (!hd || !u.ability_state.on(s)) return 1.0f;
        for (const WeaponDelayEntry& e : hd->weapon_delay)
            if (e.ability_type == u.ability_state.type[static_cast<size_t>(s)]) return e.factor;
        return 1.0f;
    };
    float w = entry(0);
    w = w * mult(u, ModKind::WeaponDelay);
    return w * entry(1);
}

float CombatSystem::weapon_delay_factor(ObjectId id, uint32_t hardpoint) const {
    const Unit* u = unit(id);
    if (!u) return 1.0f;
    const HardpointDesc* hd = hardpoint < u->hp_count ? &data_->hardpoints[hps_[u->hp_begin + hardpoint].desc] : nullptr;
    return weapon_delay(*u, hd);
}

// ledger: consumes GameConstants.Crouch_Move_Fire_Angle_Cutoff
bool CombatSystem::crouch_fire_cone(const Unit& u, Vec3 target) const {
    // 0x54d090 (MCX4_T11_T12_RE_ANSWERS §B4): the yaw from the unit to the target (0x20acd0) against the unit's own
    // orientation (0x20b100); |difference| > the cutoff refuses the shot. A target at the unit's own position passes.
    const float dx = target.x - u.pos.x, dy = target.y - u.pos.y;
    if (dx == 0.0f && dy == 0.0f) return true;
    const float to = dmath::atan2(dy, dx) * kRadToDeg;
    const float yaw = dmath::atan2(u.facing.y, u.facing.x) * kRadToDeg;
    return abs_f(wrap_deg(to - yaw)) <= cfg_.crouch_move_fire_angle_cutoff;
}

float CombatSystem::fire_rate(const Unit& u) const {
    // F = FIRE_RATE multiplier (kind 9) x (1 + ModifierSet list 6).
    return mult(u, ModKind::FireRate) * (1.0f + mod_r(u, ModList::FireRate));
}

ObjectId CombatSystem::current_target(ObjectId id) const {
    const Unit* u = unit(id);
    if (!u) return kNoObject;
    if (u->ordered_target != kNoObject) {
        const Unit* o = unit(u->ordered_target);
        if (live(o)) return u->ordered_target;
    }
    // s78f t03 (TACTICAL_COMBAT §3.1.1 "Team targeting copies"): a ground team member keeps no target of its own (TD +8
    // null); its WEAPON reads the container's (the head's own order / scan target, not a copy).
    if (u->auto_target == kNoObject) {
        if (const Unit* h = land_team_head(*u)) {
            if (h->ordered_target != kNoObject && live(unit(h->ordered_target))) return h->ordered_target;
            return h->auto_target;
        }
    }
    return u->auto_target;
}

void CombatSystem::update_weapons(Unit& u, uint32_t frame, SimRng& rng, bool suspended) {
    ObjectId tgt = current_target(u.id);
    // refixf t06 (TACTICAL_COMBAT §2.8 C step 2): a path-A aim holds the weapon hardpoints until the next scan pick, a lock
    // or another order replaces it [port: kept while the aimed object is a live enemy].
    if (u.aim_target != kNoObject) {
        const Unit* a = unit(u.aim_target);
        if (!live(a) || !is_enemy(u.owner, a->owner)) {
            u.aim_target = kNoObject;
            u.aim_hp = -1;
        } else if (u.ordered_target == kNoObject) {
            tgt = u.aim_target;
        }
    }
    const Unit* t = unit(tgt);
    int32_t sub = -1;
    if (live(t)) {
        // refixf t06 (TACTICAL_COMBAT §2.9 Q2 step 1 / Q3): the hardpoint fixed when the target was set (TD +0x10: the
        // order's, the aim's or the scan's). Update_Weapon drops it when it is destroyable and dead; Fire_At then picks
        // the closest live targetable hardpoint per shot.
        const int32_t fixed = tgt == u.ordered_target ? u.ordered_hp : tgt == u.aim_target ? u.aim_hp : tgt == u.auto_target ? u.auto_hp : -1;
        if (fixed >= 0 && static_cast<uint32_t>(fixed) < t->hp_count && !hp_dead(hps_[t->hp_begin + static_cast<uint32_t>(fixed)]))
            sub = fixed;
    }
    const bool idle = !live(t);
    // S8 t08 (TACTICAL_COMBAT §3.1.1 "Cooldowns"): the WEAPON behaviour (own weapon) runs in the behaviour pass, before the
    // hardpoint updates; the two sources keep separate cooldowns. Its gate 0x54c910 (global switch included) is tested
    // inside, after the cooldown has elapsed.
    // S8 t12 (MOVEMENT §3.2): a locomotor swap suspends TARGETING / WEAPON / SPECIAL_WEAPON only - the own weapon is not
    // serviced and no target is pushed; the hardpoints keep counting down and firing at their last target.
    if (desc_of(u).weapon_projectile >= 0 && !suspended) fire_unit_weapon(u, frame, rng);
    // LOBBING_SUPERWEAPON's service follows WEAPON's (vanilla LandBehavior list order): a charge completed here
    // fires on the next WEAPON service.
    if (desc_of(u).lobbing_superweapon) lobbing_service(u, frame);
    const auto unit_index = static_cast<uint32_t>(&u - units_.data());
    const bool transition = deploy_transition(u);
    for (uint32_t i = 0; i < u.hp_count; ++i) {
        Hardpoint& h = hps_[u.hp_begin + i];
        const HardpointDesc& hd = data_->hardpoints[h.desc];
        if (!is_weapon(hd.kind)) continue;
        if (!suspended) {
            h.target = tgt;  // HP_Set_Target: owner's target + chosen sub-hardpoint
            h.target_hp = sub;
        }
        // Update_Weapon (0x387400): gates (none in a deploy transition), then the cooldown countdown, then the
        // weapon-state gate 0x384850 against the primary target (a refusal skips Fire_At and opportunity fire), Fire_At.
        if (!cfg_.weapons_enabled || hp_out(h) || transition) continue;
        h.cooldown -= 1;
        if (h.cooldown > 0) continue;
        const Unit* ht = unit(h.target);  // the primary target (+0x40)
        if (!hp_state_allows(u, h, live(ht) ? ht : nullptr)) continue;
        if (fire_primary_hardpoint(u, h, frame, rng)) continue;
        // Opportunity fire (TACTICAL_COMBAT 2.6, S9): no shot at the owner's target.
        if (cfg_.opportunity_fire && opportunity_allowed(u, hd, idle)) opportunity_fire(u, h, unit_index, i, frame, rng);
    }
}

void CombatSystem::update_weapons_own(Unit& u, uint32_t frame, SimRng& rng, bool suspended) {
    if (desc_of(u).weapon_projectile >= 0 && !suspended) fire_unit_weapon(u, frame, rng);
    if (desc_of(u).lobbing_superweapon) lobbing_service(u, frame);
}

bool CombatSystem::opportunity_scan_parallel(Unit& u, Hardpoint& h, uint32_t frame, SimRng& rng, QueryContext& ctx) {
    const Unit* cur = unit(h.opp_target);
    if (live(cur) && opportunity_valid(u, h, *cur)) return true;
    h.opp_target = kNoObject;
    h.opp_hp = -1;
    if (frame < h.opp_next_scan || !trees_) return false;
    if (u.flags & (kUnitIncognito | kUnitInLimbo)) return false;
    h.opp_next_scan = frame + cfg_.fps / 2u;
    const HardpointDesc& hd = data_->hardpoints[h.desc];
    const float range = fire_range(hd.fire_range, mod_r(u, ModList::FireRange)) * 1.1f;
    const Vec3 o = hp_world(u, hd);
    const Aabb box{{o.x - range, o.y - range, o.z - range}, {o.x + range, o.y + range, o.z + range}};
    const auto n = static_cast<int32_t>(player_count());
    const auto nt = static_cast<int32_t>(trees_->player_count());
    const int32_t start = rng.range_int(0, n - 1);
    const Unit* best = nullptr;
    int32_t best_hp = -1;
    float best_score = 0.0f;
    for (int32_t k = 0; k < n; ++k) {
        const int32_t p = (start + k) % n;
        if (p >= nt || !is_enemy(u.owner, p) || !players_[static_cast<size_t>(p)].active) continue;
        for (EntityHandle eh : trees_->player(static_cast<uint32_t>(p)).query_aabb(box, kSkipDead, ctx)) {
            const Unit* t = unit(static_cast<ObjectId>(eh));
            if (!live(t) || !opportunity_valid(u, h, *t)) continue;
            if (target_hidden(u.owner, t->id, true)) continue;
            const float s = score(u, *t);
            if (s == -1.0f) continue;
            int32_t aim = -1;
            const uint16_t cnt = aim_point_count(*t);
            if (cnt > 0) {
                int32_t kth = rng.range_int(0, static_cast<int32_t>(cnt) - 1);
                for (uint32_t i = 0; i < t->hp_count; ++i) {
                    const Hardpoint& th = hps_[t->hp_begin + i];
                    if (th.destroyed || !data_->hardpoints[th.desc].targetable) continue;
                    if (kth-- == 0) {
                        aim = static_cast<int32_t>(i);
                        break;
                    }
                }
            }
            if (!best || s < best_score || s == 1.0f) {
                best = t;
                best_hp = aim;
                best_score = s;
            }
            if (s == 1.0f) goto chosen_par;
        }
    }
chosen_par:
    if (!best) return false;
    h.opp_target = best->id;
    h.opp_hp = best_hp;
    return true;
}

// 0x3825b0: keep the named hardpoint if it is live, otherwise use the closest targetable one.
int32_t CombatSystem::shot_target_hp(const Unit& u, const Hardpoint& h, const Unit& t) const {
    const int32_t hp = h.target_hp;
    if (hp >= 0 && static_cast<uint32_t>(hp) < t.hp_count && !hp_dead(hps_[t.hp_begin + static_cast<uint32_t>(hp)])) return hp;
    return t.hp_count ? closest_hardpoint(t, u.pos, true) : -1;
}

void CombatSystem::update_weapons_hp_parallel(Unit& u, uint32_t unit_index, uint32_t frame, bool suspended, uint32_t tick_seed,
                                              QueryContext& ctx) {
    auto& pending = pending_hp_fires_[unit_index];
    pending.clear();
    if (u.hp_count == 0) return;
    ObjectId tgt = current_target(u.id);
    if (u.aim_target != kNoObject) {
        const Unit* a = unit(u.aim_target);
        if (!live(a) || !is_enemy(u.owner, a->owner)) {
            u.aim_target = kNoObject;
            u.aim_hp = -1;
        } else if (u.ordered_target == kNoObject) {
            tgt = u.aim_target;
        }
    }
    const Unit* t = unit(tgt);
    int32_t sub = -1;
    if (live(t)) {
        const int32_t fixed = tgt == u.ordered_target ? u.ordered_hp : tgt == u.aim_target ? u.aim_hp : tgt == u.auto_target ? u.auto_hp : -1;
        if (fixed >= 0 && static_cast<uint32_t>(fixed) < t->hp_count && !hp_dead(hps_[t->hp_begin + static_cast<uint32_t>(fixed)]))
            sub = fixed;
    }
    const bool idle = !live(t);
    const bool transition = deploy_transition(u);
    const UnitDesc& ud = desc_of(u);
    const float rmult = mod_r(u, ModList::FireRange);
    // Per-unit deterministic counter-based RNG (independent of worker count and unit order).
    uint64_t x = (static_cast<uint64_t>(tick_seed) << 32) ^ (static_cast<uint64_t>(frame) * 0x9E3779B97F4A7C15ull) ^
                 (static_cast<uint64_t>(static_cast<uint32_t>(u.id)) * 0xBF58476D1CE4E5B9ull);
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    SimRng urng(static_cast<uint32_t>(x ^ (x >> 31)));
    for (uint32_t i = 0; i < u.hp_count; ++i) {
        Hardpoint& h = hps_[u.hp_begin + i];
        const HardpointDesc& hd = data_->hardpoints[h.desc];
        if (!is_weapon(hd.kind)) continue;
        if (!suspended) {
            h.target = tgt;
            h.target_hp = sub;
        }
        if (!cfg_.weapons_enabled || hp_out(h) || transition) continue;
        h.cooldown -= 1;
        if (h.cooldown > 0) continue;
        const Unit* ht = unit(h.target);
        if (!hp_state_allows(u, h, live(ht) ? ht : nullptr)) continue;
        // Fast read-only pre-check for primary fire_hardpoint (everything before hooks_ / spawn).
        bool can_primary = false;
        if (live(ht)) {
            const UnitDesc& td = desc_of(*ht);
            if (clash_allows(u.id, ht->id) &&
                !((ht->flags & kUnitStealthed) && !ud.target_stealth_units && ht->owner != u.owner) &&
                (hd.fire_category_restrictions & td.category_mask) == 0 && is_enemy(u.owner, ht->owner) &&
                hd.projectile >= 0 && static_cast<size_t>(hd.projectile) < data_->projectiles.size() &&
                !(hd.kind == HardpointKind::WeaponSpecial && target_hidden(u.owner, ht->id, true)) &&
                !(hd.turret && hd.turret_model && !turret_on_target(u, h, ht->pos))) {
                // Only fire_hardpoint can sample animated muzzles and projectile overrides.
                // Keep those hooks on the simulation thread, outside the parallel pass.
                if (hooks_) {
                    can_primary = true;
                } else {
                    const Vec3 a = local_to_world(u, hd.bone_a);
                    const Vec3 ref = hd.has_bone_b ? (a + local_to_world(u, hd.bone_b)) * 0.5f : a;
                    // #1658: a capital's target point can be hundreds of units nearer than its centre.
                    const int32_t thp = shot_target_hp(u, h, *ht);
                    const bool alternate_points = thp < 0 && (ht->hp_count || !td.target_bones.empty());
                    const Vec3 aim =
                        thp < 0 ? ht->pos : hp_world(*ht, data_->hardpoints[hps_[ht->hp_begin + static_cast<uint32_t>(thp)].desc]);
                    const float range = fire_range(hd.fire_range, rmult);
                    if (alternate_points || in_fire_range(distance_xy(ref, aim), hd.fire_min_range, range, td.radius)) {
                        const ProjectileDesc& pd = data_->projectiles[static_cast<size_t>(hd.projectile)];
                        const float speed = pd.max_speed * static_cast<float>(cfg_.fps);
                        can_primary = !(pd.energy_per_shot > 0.0f && has_energy_pool(u) && u.energy < pd.energy_per_shot) &&
                                      (thp < 0 || in_cone(u, h, lead_point(*ht, ref, aim, speed)));
                    }
                }
            }
        }
        if (can_primary) {
            pending.push_back(PendingHpFire{i, false});
            continue;
        }
        h.primary_in_range = false;
        if (cfg_.opportunity_fire && opportunity_allowed(u, hd, idle) && opportunity_scan_parallel(u, h, frame, urng, ctx)) {
            pending.push_back(PendingHpFire{i, true});
        }
    }
    // Turret slew in the same parallel pass (reads this tick's targets, updates turret pose for next tick).
    ObjectId main_cache_id = kNoObject;
    Vec3 main_cache_ap{};
    for (uint32_t i = 0; i < u.hp_count; ++i) {
        Hardpoint& h = hps_[u.hp_begin + i];
        const HardpointDesc& hd = data_->hardpoints[h.desc];
        if (hd.turret && hd.turret_model && !hp_out(h)) turret_slew(u, h, main_cache_id, main_cache_ap);
    }
}

bool CombatSystem::deployed_or_deploying(const Unit& u) const {
    // 0x39a390 (S9_DEATH_CLONE_SHIELDS §1.2): Deploys, a locomotor, and walking-deployed / Deployed (kUnitDeploying). S8 t11
    // (TACTICAL_COMBAT §3.1.1 "Step 3 correction"): the walk locomotor's vf +0x120 is state == 0x19 only, so Deploying
    // (0x18) and Undeploying (0x1A) - kUnitDeployTransition - do not count. s78n t26.1 (MOVEMENT §3.2.1): the walking-deployed
    // flag +0x2b3 keeps the movement state 0x19 (no deploy event), so a walking-deployed Destroyer Droid counts here. s78n
    // t26 closing review (MOVEMENT §3.2.1 Helpers, item 4 row "deploying (0x18), d < 150"): D is +0x2b3 set OR state 0x19,
    // so a deploying unit (0x18, kUnitDeployTransition | kUnitDeployingIn) counts once an order set the flag (the host
    // mirrors it as kUnitDeploying, TacticalBattle::oi_deploy_sync); 0x1A clears the flag (set_deploy_state).
    const UnitDesc& ud = desc_of(u);
    if (!ud.deploys || !ud.has_locomotor || (u.flags & kUnitDeploying) == 0) return false;
    return (u.flags & kUnitDeployTransition) == 0 || (u.flags & kUnitDeployingIn) != 0;
}

bool CombatSystem::deploy_transition(const Unit& u) const {
    const UnitDesc& ud = desc_of(u);
    return ud.deploys && ud.has_locomotor && (u.flags & kUnitDeployTransition) != 0;
}

bool CombatSystem::unit_weapon_allowed(const Unit& u) const {
    // Own-weapon gate 0x54c910 (TACTICAL_COMBAT §3.1.1 with "Gate details"), steps 1-6 in order (step 7, the targeting
    // state, is in fire_unit_weapon: its refusal also restarts the burst): 1 the global weapons switch (the behaviour is
    // enabled: a suspended one is not serviced at all); 2 no deploy transition; 3 deployed (pending / state 0x19) ->
    // Fire_Weapon_When_Deployed, else _Undeployed; 4 ROCKET_ATTACK (11) active in any Unit_Abilities_Data entry ->
    // Fire_Weapon_When_In_Rocket_Attack_Mode, else _In_Normal_Attack_Mode; 5 0x397f60(obj, 1): WEAPONS_ENABLED_FLAG ANDed
    // over the active modes of entries 0 / 1 (default 1: vanilla never refuses); 6 locomotor state 0x1C (fighter Idle)
    // without Can_Fighter_Fire_When_Idle, or state 0x16 on a locomotor whose vf +0x240 is true (host flags).
    if (!cfg_.weapons_enabled || deploy_transition(u)) return false;
    const UnitDesc& ud = desc_of(u);
    if (!(deployed_or_deploying(u) ? ud.fire_weapon_when_deployed : ud.fire_weapon_when_undeployed)) return false;
    if (!(ability_type_active(u, kAbilityRocketAttack) ? ud.fire_weapon_when_rocket_attack : ud.fire_weapon_when_normal_attack))
        return false;
    if (!u.ability_state.flag[kFlagWeaponsEnabled]) return false;
    if ((u.flags & kUnitFighterIdle) && !ud.can_fighter_fire_when_idle) return false;
    return (u.flags & kUnitHoverRest) == 0;
}

bool CombatSystem::in_attack_range(const Unit& u, Vec3 from, const Unit& t) const {
    return range_test(u, from, t, u.goal_target == t.id ? space_goal_hardpoint(u.id) : -1) == CanHit::Yes;
}

CanHit CombatSystem::range_test(const Unit& u, Vec3 from, const Unit& t, int32_t hardpoint) const {
    // Slot 44 && !slot 45 (TACTICAL_COMBAT §3.1.1 "Gate details" step 7, LOB_SOLVER §8 item 22): In_Max_Range (XY distance
    // <= R + E with the LAND_OBSTACLE aim walk; for a grenade weapon the lob solver alone, LOB_SOLVER §3.1) and not inside
    // Targeting_Min_Attack_Distance + E, from the targeting object's position (slot 46's own E, min_range_hit). An order on
    // a hard point in space measures both to the hard point; its R + E takes the target's radius for E (#1837).
    const UnitDesc& ud = desc_of(u);
    const ProjectileDesc* gw = grenade_weapon(u);
    float d = 0.0f, E = 0.0f;
    Vec3 at;
    const bool aimed = space_aim_hardpoint(t, hardpoint, at);
    if (aimed) {
        d = distance_xy(from, at);
        E = desc_of(t).radius;
    } else if (!gw) {
        range_geometry(t, from, d, E);
    }
    if (gw) {
        LobSolution s;  // as lob_in_range (one pass at Max_Speed decides the yes / no)
        if (!lob_solve(from, lob_target_point(t), gw->max_speed, lob_g(*gw), false, s)) return CanHit::OutOfMaxRange;
    } else {
        const float range = fire_range(base_attack_range(u), mod_r(u, ModList::FireRange));
        if (!(d <= range + E)) return CanHit::OutOfMaxRange;
    }
    return min_range_hit(t, from, ud.min_attack_distance, aimed ? &at : nullptr) ? CanHit::InsideMinRange : CanHit::Yes;
}

const CombatSystem::Unit& CombatSystem::team_weapon_source(const Unit& head) const {
    if (desc_of(head).weapon_projectile >= 0) return head;
    for (const Unit& m : units_)
        if (&m != &head && !(m.flags & kUnitDead) && land_team_head(m) == &head && desc_of(m).weapon_projectile >= 0) return m;
    return head;
}

Vec3 CombatSystem::can_hit_origin(ObjectId attacker) const {
    const Unit* u = unit(attacker);
    if (!u) return {};
    const Unit* head = land_team_lead(*u);
    return head ? scan_pos(*head) : u->pos;
}

CanHit CombatSystem::can_hit(ObjectId attacker, ObjectId target) const {
    return can_hit_from(attacker, can_hit_origin(attacker), target);
}

CanHit CombatSystem::can_hit_from(ObjectId attacker, Vec3 from, ObjectId target, const Vec3* to, int32_t hardpoint) const {
    const Unit* u = unit(attacker);
    const Unit* t = unit(target);
    if (!live(u) || !live(t)) return CanHit::NoTarget;
    const Unit* head = land_team_lead(*u);
    const Unit& src = head ? team_weapon_source(*head) : *u;
    // no weapon range and no grenade arc: nothing to test (0x40edd0 skips members without TARGETING)
    if (!grenade_weapon(src) && !(fire_range(base_attack_range(src), mod_r(src, ModList::FireRange)) > 0.0f)) return CanHit::NoTarget;
    const CanHit r = range_test(src, from, *t, hardpoint);
    if (r != CanHit::Yes) return r;
    return fire_line(src, from, *t, to);
}

// s78n t25.4 (MOVEMENT §4.3.2 item 7, guard blocks): the line-of-fire half of can_hit_from alone.
CanHit CombatSystem::line_of_fire_from(ObjectId attacker, Vec3 from, ObjectId target, const Vec3* to) const {
    const Unit* u = unit(attacker);
    const Unit* t = unit(target);
    if (!live(u) || !live(t)) return CanHit::NoTarget;
    const Unit* head = land_team_lead(*u);
    const Unit& src = head ? team_weapon_source(*head) : *u;
    // a member without TARGETING is not tested (as can_hit_from)
    if (!grenade_weapon(src) && !(fire_range(base_attack_range(src), mod_r(src, ModList::FireRange)) > 0.0f)) return CanHit::NoTarget;
    return fire_line(src, from, *t, to);
}

CanHit CombatSystem::fire_line(const Unit& src, Vec3 from, const Unit& tu, const Vec3* to) const {
    Vec3 b = to ? *to : tu.pos;  // the trim's G when given
    b.z = b.z + desc_of(tu).ranged_target_z_adjust;
    return fire_line_to(src, from, b);
}

CanHit CombatSystem::can_hit_point(ObjectId attacker, Vec3 from, Vec3 point, float extent) const {
    const Unit* u = unit(attacker);
    if (!live(u)) return CanHit::NoTarget;
    const Unit* head = land_team_lead(*u);
    const Unit& src = head ? team_weapon_source(*head) : *u;
    const ProjectileDesc* gw = grenade_weapon(src);
    const float range = fire_range(base_attack_range(src), mod_r(src, ModList::FireRange));
    if (!gw && !(range > 0.0f)) return CanHit::NoTarget;
    const float dx = point.x - from.x, dy = point.y - from.y;
    const float d = dmath::sqrt(dx * dx + dy * dy);
    if (gw) {
        LobSolution s;
        if (!lob_solve(from, point, gw->max_speed, lob_g(*gw), false, s)) return CanHit::OutOfMaxRange;
    } else if (!(d <= range + extent)) {
        return CanHit::OutOfMaxRange;
    }
    // slot 46 as min_range_hit: r <= 0 -> false, else D <= r + E
    const float mr = desc_of(src).min_attack_distance;
    if (mr > 0.0f && d <= mr + extent) return CanHit::InsideMinRange;
    return fire_line_to(src, from, point);
}

CanHit CombatSystem::fire_line_to(const Unit& src, Vec3 from, Vec3 b) const {
    if (cfg_.mode == GameMode::Land && eng_->has_shield_sides()) {
        // 0x3b5ad0's projectile gate: every projectile the attacker would fire (its WEAPON projectile and its live weapon
        // hard points') must do shield damage for the shields to count
        bool shield_damage = true;
        const UnitDesc& ud = desc_of(src);
        if (ud.weapon_projectile >= 0 && !data_->projectiles[static_cast<size_t>(ud.weapon_projectile)].does_shield_damage) shield_damage = false;
        for (uint32_t i = 0; i < src.hp_count && shield_damage; ++i) {
            const Hardpoint& h = hps_[src.hp_begin + i];
            const HardpointDesc& hd = data_->hardpoints[h.desc];
            if (hp_out(h) || !is_weapon(hd.kind) || hd.projectile < 0) continue;
            if (!data_->projectiles[static_cast<size_t>(hd.projectile)].does_shield_damage) shield_damage = false;
        }
        Vec3 a = from;
        a.z = a.z + ud.ranged_target_z_adjust;
        if (eng_->opposite_shield_sides(a, b, shield_damage)) return CanHit::LineBlocked;
    }
    return CanHit::Yes;
}

int32_t CombatSystem::model_alt_of(const Unit& u) const {
    // TACTICAL_GAPS §6.3 (0x3ac290): every Land_Damage_Thresholds pair whose threshold >= the hull fraction sets the ALT
    // (the last match wins), default 0.
    const float mh = unit_max_hull(u);
    const float f = mh > 0.0f ? u.health / mh : 0.0f;
    int32_t alt = 0;
    for (const auto& [threshold, a] : desc_of(u).damage_alternates)
        if (f <= threshold) alt = a;
    return alt;
}

int32_t CombatSystem::model_alt(ObjectId id) const {
    const Unit* u = unit(id);
    return u ? model_alt_of(*u) : 0;
}

bool CombatSystem::host_fire_bones(const Unit& h, std::vector<GarrisonFireBone>& out) const {
    // LOB_SOLVER §5.1 "Garrison pick inputs" [H unless tagged]: the bones of the host model's current ALT entry
    // (model +0xc4, from Land_Damage_Thresholds / _Alternates: model_alt_of), table order i = 0 .. Num_Garrison_Guns - 1,
    // missing bones skipped; each as its 3x4 world matrix of the current pose (0x12d2c0): translation = the launch point,
    // x axis (column 0) -> yaw = atan2(m4, m0) in [0, 360) (0x20acd0). [port] The bind pose x the host transform (position
    // + yaw; port units have no pitch / roll): exact for vanilla, whose only gun host NB_Bunker has no animation clip;
    // a modded animated host would differ. [port] The ALT is re-derived from the current hull fraction (retail stores it
    // after each hull damage, keeping the old one when the table names an ALT beyond the model's).
    out.clear();
    const UnitDesc& hd = desc_of(h);
    const int32_t alt = model_alt_of(h);
    if (hd.num_garrison_guns == 0 || alt < 0 || static_cast<size_t>(alt) >= hd.garrison_bones.size()) return false;
    const float host_yaw = dmath::atan2(h.facing.y, h.facing.x) * kRadToDeg;
    for (const GarrisonBone& b : hd.garrison_bones[static_cast<size_t>(alt)]) {
        if (!b.valid) continue;
        GarrisonFireBone f;
        f.pos = local_to_world(h, b.pos);
        float y = b.yaw_deg + host_yaw;  // the world x axis' yaw, into [0, 360)
        while (y >= 360.0f) y -= 360.0f;
        while (y < 0.0f) y += 360.0f;
        f.yaw_deg = y;
        out.push_back(f);
    }
    return !out.empty();
}

bool CombatSystem::garrison_fire_bones(ObjectId host, Vec3& host_pos, std::vector<GarrisonFireBone>& bones) const {
    bones.clear();
    const Unit* h = unit(host);
    if (!live(h)) return false;
    host_pos = h->pos;
    return host_fire_bones(*h, bones);
}

bool garrison_bone_within(float bone_yaw, Vec3 host, Vec3 target) {
    // LOB_SOLVER §5.1 [H]: target yaw 0x20acd0(host -> T) in [0, 360) (0 when T is straight above / below the host); the
    // difference bone - target into [0, 360) (0x20b100), > 180 -> -360; a candidate when |d| <= 60.
    const float dx = target.x - host.x, dy = target.y - host.y;
    float ty = (dx == 0.0f && dy == 0.0f) ? 0.0f : dmath::atan2(dy, dx) * kRadToDeg;
    if (ty < 0.0f) ty += 360.0f;
    float d = bone_yaw - ty;
    while (d >= 360.0f) d -= 360.0f;
    while (d < 0.0f) d += 360.0f;
    if (d > 180.0f) d -= 360.0f;
    return abs_f(d) <= kGarrisonGunHalfAngle;
}

bool CombatSystem::garrison_muzzle(const Unit& u, Vec3 target, SimRng& rng, Vec3& out) const {
    // Spawn_Projectile 0x54ade0 garrison branch (LOB_SOLVER §5.1 "Garrison fire bones in detail" / "Garrison pick inputs")
    // [H]: the shooter is garrisoned (obj +0x3a7); host = its parent (the grandparent for a team member: the host query's
    // answer); the host type's Num_Garrison_Guns != 0, the host model's ALT in 0..M-1 (jge) and a non-empty entry.
    // Candidates (host_fire_bones, table order): the bones whose x-axis yaw lies within 60 degrees of the yaw from the
    // host's position to `target` (the target object's raw position, a team container not yet replaced, or the ground
    // point). n >= 2 -> one synced Get_Int(0, n - 1); n = 1 -> no draw; n = 0 or a failed gate -> false (the shooter's
    // own muzzle bone).
    if (!(u.flags & kUnitGarrisoned) || cfg_.mode != GameMode::Land) return false;
    const Unit* h = unit(eng_->garrison_holder(u.id));
    if (!live(h)) return false;
    std::vector<GarrisonFireBone> bones;
    if (!host_fire_bones(*h, bones)) return false;
    int32_t n = 0;
    for (const GarrisonFireBone& b : bones) n += garrison_bone_within(b.yaw_deg, h->pos, target) ? 1 : 0;
    if (n == 0) return false;
    int32_t k = n >= 2 ? rng.range_int(0, n - 1) : 0;  // one synced draw for two or more candidates
    for (const GarrisonFireBone& b : bones) {
        if (!garrison_bone_within(b.yaw_deg, h->pos, target) || k-- != 0) continue;
        out = b.pos;
        return true;
    }
    return false;
}

bool CombatSystem::hp_state_allows(const Unit& u, const Hardpoint& h, const Unit* t) const {
    // HardPointClass::Does_Weapon_State_Allow_Firing_At (0x384850, TACTICAL_COMBAT §3.1.1), in order: 1 a dead target is
    // refused [port: no delete-pending / death-clone state]; 2 weapon types only, not destroyed / disabled; 3
    // Fire_Category_Restrictions against the target; 4 each active unit-ability slot's mode m needs its Fire_When_In_<Mode>
    // byte, and the WEAPONS_ENABLED flag must hold; 5 Fire_When_Deployed / _Undeployed; 6 Fire_When_In_Normal / Rocket_
    // Attack_Mode. Read-only (also called by the parallel targeting filter 7).
    const HardpointDesc& hd = data_->hardpoints[h.desc];
    if (t && !live(t)) return false;
    if (!is_weapon(hd.kind) || hp_out(h)) return false;
    if (t && (hd.fire_category_restrictions & desc_of(*t).category_mask)) return false;
    bool any_mode = false;
    for (int s = 0; s < 2; ++s) {
        const uint8_t type = u.ability_state.type[static_cast<size_t>(s)];
        if (!u.ability_state.on(s) || type < 1 || type > 0x4c) continue;
        any_mode = true;
        for (const uint8_t m : hd.no_fire_modes)
            if (m == type) return false;
    }
    if (any_mode && !u.ability_state.flag[kFlagWeaponsEnabled]) return false;
    if (!(deployed_or_deploying(u) ? hd.fire_when_deployed : hd.fire_when_undeployed)) return false;
    return ability_type_active(u, kAbilityRocketAttack) ? hd.fire_when_rocket_attack : hd.fire_when_normal_attack;
}

bool CombatSystem::opportunity_allowed(const Unit& /*u*/, const HardpointDesc& hd, bool idle) const {
    // 0x385620 corrected (legacy docs/re/ABILITIES_HARDPOINTS.md 4.2): the idle rule holds for every player.
    if (hd.allow_opportunity_fire_when_targeting) return true;
    if (!idle) return false;
    return hd.max_recharge <= cfg_.opportunity_recharge_cutoff || hd.allow_opportunity_fire_when_idle;
}

bool CombatSystem::opportunity_valid(const Unit& u, const Hardpoint& h, const Unit& t) const {
    // "can still be fired at" [M]: live enemy, candidate flags, stealth, Fire_Category_Restrictions,
    // fire range (XY + target radius from the hardpoint) and the fire cone.
    // the hardpoint pick 0x385190 skips an incognito target (+0x3a1 & 0x10, HERO_CLASH §8.2)
    if (!live(&t) || (t.flags & (kUnitSkipTargeting | kUnitIncognito | kUnitContained))) return false;
    if (!clash_allows(u.id, t.id)) return false;  // the hardpoint pick's pairing rule (HERO_CLASH §5.2)
    if (!is_enemy(u.owner, t.owner)) return false;
    const HardpointDesc& hd = data_->hardpoints[h.desc];
    const UnitDesc& td = desc_of(t);
    if (!td.is_valid_target) return false;
    if ((t.flags & kUnitStealthed) && !desc_of(u).target_stealth_units) return false;
    if (hd.fire_category_restrictions & td.category_mask) return false;
    const float range = fire_range(hd.fire_range, mod_r(u, ModList::FireRange));
    if (!(distance_xy(hp_world(u, hd), t.pos) <= range + td.radius)) return false;
    if (hd.kind == HardpointKind::WeaponSpecial && target_hidden(u.owner, t.id, true)) return false;  // L1 systems: force 1
    return in_cone(u, h, t.pos);
}

bool CombatSystem::opportunity_fire(Unit& u, Hardpoint& h, uint32_t unit_index, uint32_t hp_index, uint32_t frame, SimRng& rng) {
    // HP_Scan_Player (0x385190) [H for the cadence / draw / box, M for the rest].
    const Unit* cur = unit(h.opp_target);
    if (!(live(cur) && opportunity_valid(u, h, *cur))) {
        h.opp_target = kNoObject;
        h.opp_hp = -1;
        if (frame < h.opp_next_scan || !trees_) return false;
        // s78n t05 (HERO_CLASH §8.2, hardpoint auto-scan 0x387400): an owner with the incognito flag does not scan.
        // [port] the scan time is not advanced, so the first service after the flag clears scans.
        if (u.flags & (kUnitIncognito | kUnitInLimbo)) return false;
        h.opp_next_scan = frame + cfg_.fps / 2u;  // rescan at most every FPS x 0.5 frames
        const auto n = static_cast<int32_t>(player_count());
        const auto nt = static_cast<int32_t>(trees_->player_count());
        const int32_t start = rng.range_int(0, n - 1);  // one synced draw (random start player)
        const Unit* best = nullptr;
        int32_t best_hp = -1;
        float best_score = 0.0f;
        const auto pick_cand = [&](const Unit* t, float s) -> bool {
            // HP_Choose_Aim_Point: synced pick among the live targetable hardpoints.
            int32_t aim = -1;
            const uint16_t cnt = aim_point_count(*t);
            if (cnt > 0) {
                int32_t kth = rng.range_int(0, static_cast<int32_t>(cnt) - 1);
                for (uint32_t i = 0; i < t->hp_count; ++i) {
                    const Hardpoint& th = hps_[t->hp_begin + i];
                    if (th.destroyed || !data_->hardpoints[th.desc].targetable) continue;
                    if (kth-- == 0) {
                        aim = static_cast<int32_t>(i);
                        break;
                    }
                }
            }
            if (!best || s < best_score || s == 1.0f) {
                best = t;
                best_hp = aim;
                best_score = s;
            }
            return s == 1.0f;  // the first exactly-1.0 candidate is taken at once
        };
        const OppSpan* cached_span = nullptr;
        if (unit_index < opp_cands_.size()) {
            const UnitOppCache& oc = opp_cands_[unit_index];
            if (oc.valid && oc.facing.x == u.facing.x && oc.facing.y == u.facing.y && oc.facing.z == u.facing.z &&
                oc.priority_override == u.priority_override && oc.range_mult == mod_r(u, ModList::FireRange)) {
                for (const OppSpan& sp : oc.spans) {
                    if (sp.hp_index == hp_index) {
                        cached_span = &sp;
                        break;
                    }
                }
            }
        }
        if (cached_span) {
            const auto& items = opp_cands_[unit_index].items;
            for (int32_t k = 0; k < n; ++k) {
                const int32_t p = (start + k) % n;
                if (p >= nt || !is_enemy(u.owner, p) || !players_[static_cast<size_t>(p)].active) continue;
                for (uint32_t ci = cached_span->begin; ci < cached_span->end; ++ci) {
                    const OppCand& oc = items[ci];
                    if (oc.player != p) continue;
                    const Unit* t = unit(oc.id);
                    if (!live(t) || (t->flags & (kUnitSkipTargeting | kUnitIncognito | kUnitContained)) || !clash_allows(u.id, t->id))
                        continue;
                    if (pick_cand(t, oc.score)) goto chosen;
                }
            }
        } else {
            const HardpointDesc& hd = data_->hardpoints[h.desc];
            const float range = fire_range(hd.fire_range, mod_r(u, ModList::FireRange)) * 1.1f;
            const Vec3 o = hp_world(u, hd);
            const Aabb box{{o.x - range, o.y - range, o.z - range}, {o.x + range, o.y + range, o.z + range}};
            for (int32_t k = 0; k < n; ++k) {
                const int32_t p = (start + k) % n;
                if (p >= nt || !is_enemy(u.owner, p) || !players_[static_cast<size_t>(p)].active) continue;
                for (EntityHandle eh : trees_->player(static_cast<uint32_t>(p)).query_aabb(box, kSkipDead, serial_ctx_)) {
                    const Unit* t = unit(static_cast<ObjectId>(eh));
                    if (!live(t) || !opportunity_valid(u, h, *t)) continue;
                    // skai t23 (TACTICAL_COMBAT §2.6): the scan skips a candidate fully fogged for the owner's player
                    // (0x35f470, force 1), for every hard point kind; keeping the current opportunity target does not
                    // re-test it.
                    if (target_hidden(u.owner, t->id, true)) continue;
                    const float s = score(u, *t);  // owner's priority set (slot 35) [M]
                    if (s == -1.0f) continue;
                    if (pick_cand(t, s)) goto chosen;
                }
            }
        }
    chosen:
        if (!best) return false;
        h.opp_target = best->id;
        h.opp_hp = best_hp;
    }
    const ObjectId save_t = h.target;
    const int32_t save_hp = h.target_hp;
    h.target = h.opp_target;
    h.target_hp = h.opp_hp;
    const bool fired = fire_hardpoint(u, h, frame, rng);
    h.target = save_t;
    h.target_hp = save_hp;
    return fired;
}

// Update_Weapon (0x387791): cooldown and state gates leave the flag alone. Only a failed
// primary Fire_At rearms the signal, even when opportunity fire then succeeds.
bool CombatSystem::fire_primary_hardpoint(Unit& u, Hardpoint& h, uint32_t frame, SimRng& rng) {
    const bool fired = fire_hardpoint(u, h, frame, rng);
    if (fired && !h.primary_in_range) emit_attack_event(u, current_target(u.id), true);
    h.primary_in_range = fired;
    return fired;
}

bool CombatSystem::fire_hardpoint(Unit& u, Hardpoint& h, uint32_t frame, SimRng& rng) {
    const HardpointDesc& hd = data_->hardpoints[h.desc];
    const UnitDesc& ud = desc_of(u);
    const Unit* tp = unit(h.target);
    if (!live(tp)) return false;
    const Unit& t = *tp;
    const UnitDesc& td = desc_of(t);
    // 1. gates
    if (!clash_allows(u.id, t.id)) return false;  // Fire_At 0x3825b0 refuses fire outside the clash pairing
    if ((t.flags & kUnitStealthed) && !ud.target_stealth_units && t.owner != u.owner) return false;
    if (hd.fire_category_restrictions & td.category_mask) return false;
    if (!is_enemy(u.owner, t.owner)) return false;
    if (hd.projectile < 0 || static_cast<size_t>(hd.projectile) >= data_->projectiles.size()) return false;
    // L1 systems: a special-weapon hard point never fires at a target hidden for its owner with force 1.
    if (hd.kind == HardpointKind::WeaponSpecial && target_hidden(u.owner, t.id, true)) return false;
    const int32_t thp = shot_target_hp(u, h, t);
    // S9: ability projectile override / suppression (ion cannon shot, lucky shot).
    int32_t proj = hd.projectile;
    float dscale = 1.0f;  // OI abilities: Blast state gate / projectile / damage multiplier (REMAINING_GAPS §5.5)
    if (hooks_ && !hooks_->fire_gate(u.id, &hd, proj, dscale)) return false;
    if (hooks_ && !hooks_->shot_allowed(u.id, t.id, thp, proj)) return false;
    if (proj < 0 || static_cast<size_t>(proj) >= data_->projectiles.size()) return false;
    // turret pre-check (§2.9 Q2 step 2): the barrel (the turret pose) within Fire_Cone_Width (full angle) of the
    //    target object's position; a turret still turning does not fire (tested before animated bone sampling).
    if (hd.turret && hd.turret_model && !turret_on_target(u, h, t.pos)) return false;
    // fire bones: A, or the A-B midpoint (C and D never read)
    Vec3 a = local_to_world(u, hd.bone_a);
    Vec3 b = hd.has_bone_b ? local_to_world(u, hd.bone_b) : a;
    if (hooks_) hooks_->fire_bones(u.id, static_cast<uint32_t>(&h - &hps_[u.hp_begin]), a, b);  // S10-int: animated bones
    const Vec3 ref = hd.has_bone_b ? (a + b) * 0.5f : a;
    const float range = fire_range(hd.fire_range, mod_r(u, ModList::FireRange));
    // 3. aim point (§2.9 Q2 step 3): the target hardpoint's bone, else 0x383f70 (range + cone per candidate; none: no shot).
    Vec3 aim0;
    if (thp >= 0) {
        aim0 = hp_world(t, data_->hardpoints[hps_[t.hp_begin + static_cast<uint32_t>(thp)].desc]);
    } else if (!pick_aim_point(u, h, t, ref, range, rng, aim0)) {
        return false;
    }
    // 4. range, XY only
    const float dist = distance_xy(ref, aim0);
    if (!in_fire_range(dist, hd.fire_min_range, range, td.radius)) return false;
    const ProjectileDesc& pd = data_->projectiles[static_cast<size_t>(proj)];
    // S9 energy pool (0x56bee0): a shot with Projectile_Energy_Per_Shot needs that much energy [H];
    // tested before the shot's draws [M].
    if (pd.energy_per_shot > 0.0f && has_energy_pool(u) && u.energy < pd.energy_per_shot) return false;
    // 5. lead (0x399450) on the aim point [M: from the fire-bone reference], then the cone test on the lead point.
    Vec3 aim = lead_point(t, ref, aim0, pd.max_speed * static_cast<float>(cfg_.fps));  // OI tactical: circular lead
    if (!in_cone(u, h, aim)) return false;
    // 8. muzzle: 3 synced Get_Float (arguments lost [M]: per axis between the two bones), else
    //    bone A without B, else Percent(50) picks A or B.
    Vec3 muzzle;
    if (hd.randomize_between_fire_bones) {
        muzzle.x = rng.range_float(a.x, b.x);
        muzzle.y = rng.range_float(a.y, b.y);
        muzzle.z = rng.range_float(a.z, b.z);
    } else if (!hd.has_bone_b) {
        muzzle = a;
    } else {
        muzzle = rng.percent(50) ? a : b;
    }
    // 10. inaccuracy: always 3 synced draws unless disabled (debug flag)
    if (cfg_.inaccuracy_enabled) {
        const float f = inaccuracy_f(cfg_.mode, player(u.owner).ai_accuracy);
        float r = 0.0f;
        bool overridden = false;
        if (u.ability_state.inaccuracy_override > 0.0f) {
            r = u.ability_state.inaccuracy_override;  // returned UNSCALED
            overridden = true;
        }
        // L1 systems: tactical weather (land) scales the inaccuracy by (2 - m); m = 1 leaves it untouched.
        const float ws = cfg_.mode == GameMode::Land ? weather_scale(pd, u.owner) : 1.0f;
        if (!overridden) r = scale_inaccuracy(ud.fire_inaccuracy_fixed_radius, f);
        if (!overridden && ws != 1.0f) r = r * ws;
        if (r > 0.0f) {
            aim = aim + inaccuracy_offset(r, rng);
        } else {
            float dd = 0.0f;
            for (const InaccuracyEntry& e : hd.inaccuracy)
                if (e.category_mask & td.category_mask) {
                    dd = e.distance;
                    break;
                }
            // A1j t03 (0x381dc0, TACTICAL_COMBAT §3.1 step 10): the three draws are made only when the scaled distance,
            // the XY distance and Get_Fire_Range are all > 0.
            float ds = scale_inaccuracy(dd, f);
            if (ws != 1.0f) ds = ds * ws;
            if (ds > 0.0f && dist > 0.0f && range > 0.0f) aim = aim + inaccuracy_offset(inaccuracy_spread(ds, dist, range), rng);
        }
    }
    // 11. spawn (an override projectile keeps the hardpoint's damage / type overrides [M])
    const float damage = (hd.projectile_damage > 0.0f ? hd.projectile_damage : pd.damage) * dscale;
    const uint16_t dtype = hd.damage_type != kNoTypeId ? hd.damage_type : pd.damage_type;
    spawn(u, pd, static_cast<uint32_t>(proj), damage, dtype, muzzle, aim, &t, thp, range, frame);
    if (coverage::Recorder* rec = coverage::recorder()) rec->count(coverage::Table::Weapons, ud.name, hd.name);  // #1666
    // mcx4 t10 (MCX4_T10_RE_ANSWERS §3): Projectile_Appearance_Delay_Frames holds the new shot until frame + delay (the
    // projectile service and the sweep skip a projectile while its launch frame >= the frame).
    if (hd.projectile_appearance_delay_frames > 0)
        projectiles_.back().spawn_frame = frame + static_cast<uint32_t>(hd.projectile_appearance_delay_frames);
    if (pd.energy_per_shot > 0.0f && has_energy_pool(u)) {
        u.energy = u.energy - pd.energy_per_shot;
        if (u.energy < 0.0f) u.energy = 0.0f;
    }
    // 12. recharge
    const float W = weapon_delay(u, &hd);
    const float F = fire_rate(u);
    h.pulses -= 1;
    const Recharge r = h.pulses > 0 ? hp_pulse_recharge(hd.pulse_delay, h.pulses, W, F, cfg_.fps)
                                    : hp_full_recharge(hd.min_recharge, hd.max_recharge, hd.pulse_count, W, F, cfg_.fps, rng);
    h.cooldown = r.frames;
    h.pulses = r.pulses;
    ++stats_.shots;
    shot_events_.push_back({u.id, t.id, t.owner, static_cast<int32_t>(h.desc), next_serial_ - 1u});  // OI fog: REVEAL vf26 flash
    if (hooks_) hooks_->fire_done(u.id, &hd, frame);  // OI abilities: Blast charged-shot count
    if (hooks_) hooks_->shot_fired(u.id, t.id, thp, proj, frame);
    return true;
}

void CombatSystem::fire_unit_weapon(Unit& u, uint32_t frame, SimRng& rng) {
    // WeaponBehavior (non-hardpoint weapons) [M for the shot itself; the recharge is H].
    // S7 t15 A2 (MOVEMENT §3.1.1, 0x54d090): the recharge counts the frames since the last service (pack +0x2c), so it
    // keeps elapsing while the behaviour is not serviced (jetpack suspension, stun, no base power): the first service back
    // subtracts the whole gap. [port] Every service subtracts (retail only while the cooldown is non-zero and clamps at
    // 0); ready = <= 0 either way, so the shots are the same and the steady-state counter keeps its S8 CRC format.
    // S8 t12 (TACTICAL_COMBAT §3.1.1 "First service after spawn"): the last-service frame starts at 0, so the first service
    // subtracts the whole current frame number and a unit spawned after its drawn initial delay can fire at once.
    const uint32_t last = u.weapon_last == kNoService ? 0u : u.weapon_last;
    const uint32_t elapsed = frame - last;
    u.weapon_last = frame;
    const int64_t cd = static_cast<int64_t>(u.weapon_cooldown) - static_cast<int64_t>(elapsed);
    u.weapon_cooldown = cd < INT32_MIN ? INT32_MIN : static_cast<int32_t>(cd);
    // S8 t26 (§3.1.1 "Fire-at-position order"): while the order is charged (TD +0x3d) the recharge wait is skipped.
    if (u.weapon_cooldown > 0 && !u.lob_charged) return;
    if (!unit_weapon_allowed(u)) return;  // own-weapon gate 0x54c910 steps 1-6 (TACTICAL_COMBAT §3.1.1)
    const UnitDesc& ud = desc_of(u);
    // Step 7 ("Gate details"; S8 t26 "Fire-at-position order"): a LOBBING_SUPERWEAPON object fires only while
    // its fire-at-position order is charged (TD +0x3d), and then needs neither targeting state 4 nor a target: the request
    // is the ordered ground point with no target object. Otherwise TD +0x18 must be 4 (attacking: slot 44 && !slot 45,
    // re-tested every service) with a non-null target; else the burst restarts (TD +0x28 := Projectile_Fire_Pulse_Count)
    // and nothing fires. This replaces the port's XY range gate (LOB_SOLVER §8 item 22).
    const bool ground = ud.lobbing_superweapon;
    if (ground && !u.lob_charged) return;
    const Unit* tp = nullptr;
    if (!ground) {
        tp = unit(current_target(u.id));
        // the state of the last targeting service (a team member: the container's raw copy) for this target.
        if (!live(tp) || u.tstate != 4 || u.ttarget != tp->id) {
            u.weapon_pulses = ud.weapon_pulse_count;
            return;
        }
        if ((tp->flags & kUnitStealthed) && !ud.target_stealth_units && tp->owner != u.owner) return;
        if (!is_enemy(u.owner, tp->owner)) return;
        if (!clash_allows(u.id, tp->id)) return;  // s78n t06 review: Fire_At 0x3825b0's pairing rule, as fire_hardpoint
    }
    const ObjectId tid = tp ? tp->id : kNoObject;
    // S9: the ordered hardpoint (command 40 index) of the ordered target, while it is alive.
    int32_t thp = -1;
    if (tp && tp->id == u.ordered_target && u.ordered_hp >= 0 && static_cast<uint32_t>(u.ordered_hp) < tp->hp_count &&
        !hps_[tp->hp_begin + static_cast<uint32_t>(u.ordered_hp)].destroyed)
        thp = u.ordered_hp;
    int32_t proj = fired_weapon_projectile(u);  // OI abilities: weapon index obj +0x324
    float dscale = 1.0f;  // OI abilities: Blast state gate (REMAINING_GAPS §5.5; a weapon never fires while it runs)
    if (hooks_ && !hooks_->fire_gate(u.id, nullptr, proj, dscale)) return;
    if (hooks_ && !hooks_->shot_allowed(u.id, tid, thp, proj)) return;
    // #263 (docs/re/WEAPON_CLIP_GATES.md): 0x54d090's clip gates (crossfade into an attack pose or a flinch; the idle / move
    // pose of a model that has ATTACKIDLE), own weapon only.
    if (hooks_ && hooks_->clip_holds_fire(u.id, (u.flags & kUnitContained) != 0, ud.turret)) return;
    // mcx4 (MCX4_T11_T12_RE_ANSWERS §B4, 0x54d090 after the clip gates): in the crouched-move clip with a fire target, no
    // shot while the target's direction is more than Crouch_Move_Fire_Angle_Cutoff degrees off the unit's facing.
    if (tp && hooks_ && hooks_->crouch_moving(u.id) && !crouch_fire_cone(u, tp->pos)) return;
    if (proj < 0 || static_cast<size_t>(proj) >= data_->projectiles.size()) return;
    const ProjectileDesc& pd = data_->projectiles[static_cast<size_t>(proj)];
    const float range = fire_range(ud.max_attack_distance, mod_r(u, ModList::FireRange));  // 0x54d090: list 8
    // No range test at fire time (LOB_SOLVER §8 item 22 [H]): the targeting state above is the gate; for a grenade the
    // launch solve below can still find no arc from the muzzle (no shot).
    const bool lob = grenade(pd);
    if (pd.energy_per_shot > 0.0f && has_energy_pool(u) && u.energy < pd.energy_per_shot) return;
    // S8 t06 B4 (LOB_SOLVER §5.1): the launch point is the next fire bone <Muzzle_Bone_Name>_NN (round robin per shot; with
    // more than one Projectile_Types entry and more than one bone, the bone of the weapon index), rest pose turned by the
    // unit's facing [port: retail reads the animated pose]. No bone on a known model: the weapon never fires. Bone index
    // outside the list: no fire bone - the position + the shooter's own Ranged_Target_Z_Adjust (0x398440). [port] No
    // model data: straight shots leave from the position, grenades from the position + the z adjust (the pre-t06 rule).
    Vec3 muzzle = u.pos;
    bool on_bone = false;
    if (ud.muzzle_model) {
        const auto n = static_cast<uint32_t>(ud.muzzle_bones.size());
        if (n == 0) return;
        const uint32_t i = u.weapon_bone < n ? u.weapon_bone : 0u;
        u.weapon_bone = i + 1u < n ? i + 1u : 0u;  // advanced before the spawn: a null spawn keeps the new index (§5.2)
        const int64_t bi = ud.weapon_projectiles.size() > 1 && n > 1 ? static_cast<int64_t>(u.weapon_index) : static_cast<int64_t>(i);
        if (bi >= 0 && bi < static_cast<int64_t>(n)) {
            muzzle = local_to_world(u, ud.muzzle_bones[static_cast<size_t>(bi)]);
            on_bone = true;
        }
    }
    if (!on_bone && (lob || ud.muzzle_model)) muzzle.z = muzzle.z + ud.ranged_target_z_adjust;
    // S8 t10 (LOB_SOLVER §5.1): a garrisoned shooter whose host lists gun bones launches from a synced pick among the host's
    // bones within 60 degrees of the target, replacing the request's bone (the own bone count above is still required).
    if (Vec3 gm; garrison_muzzle(u, tp ? tp->pos : u.lob_point, rng, gm)) muzzle = gm;
    // S8 t04 (LOB_SOLVER §5.1 / §5.2): Spawn_Projectile replaces a team-container target by its member nearest the launch
    // point (the hardpoint index is reset). A grenade solves from the launch point toward the un-led target point Q (the
    // member + its Ranged_Target_Z_Adjust, or the ground point as given); no arc = no shot, no cooldown / pulse change
    // (retried next service; a fire-at-position order stays charged). s78f t06 (LOB_SOLVER §5.2 "Order and draws"): the
    // solve comes AFTER the garrison pick above and BEFORE the aim draws below, as in retail - a garrisoned shooter with
    // two or more qualifying host bones has already spent its Get_Int when the solve finds no arc (kept on purpose: the
    // retry spends one draw per service); a non-garrisoned shooter spends none.
    // [port] The projectile keeps the container as its target object.
    const Unit* am = tp ? &lob_member(*tp, muzzle) : nullptr;
    LobSolution sol;
    Vec3 q;
    if (lob) {
        q = am ? lob_target_point(*am) : u.lob_point;
        if (!lob_solve(muzzle, q, pd.max_speed, lob_g(pd), pd.can_lob_slower, sol)) return;
    }
    // S8 t27 (§3.1.1 "Own-weapon aim point", 0x54a270): no target object -> the point as given, no lead; else the
    // shooter's target hardpoint bone, a synced Target_Bones pick or the position + Ranged_Target_Z_Adjust
    // (own_aim_point), then the circular lead. The hardpoint index is the current target's (TD +0x10: the order's or the
    // scan's), reset for a team member.
    Vec3 aim = u.lob_point;
    if (am) {
        int32_t ahp = -1;
        if (am == tp) ahp = tp->id == u.ordered_target ? u.ordered_hp : tp->id == u.auto_target ? u.auto_hp : -1;
        aim = lead_point(*am, muzzle, own_aim_point(*am, ahp, rng), pd.max_speed * static_cast<float>(cfg_.fps));  // circular lead
    }
    if (cfg_.inaccuracy_enabled) {
        // own-weapon inaccuracy 0x549f80 (TACTICAL_COMBAT §3.1.2) [H unless tagged]. Fixed radius r > 0: X and Y
        // draws in (-r, r); the Z draw is made in space only. Otherwise, with a target object: d = the first
        // Targeting_Fire_Inaccuracy entry hitting the target's CategoryMask (scaled like r), and when d > 0 and the 3D
        // muzzle -> led aim distance L != 0: s = d x L / Targeting_Max_Attack_Distance, X, Y, Z draws in (-s, s).
        const float f = inaccuracy_f(cfg_.mode, player(u.owner).ai_accuracy);
        const float ws = cfg_.mode == GameMode::Land ? weather_scale(pd, u.owner) : 1.0f;  // L1 systems: weather
        float r = scale_inaccuracy(ud.fire_inaccuracy_fixed_radius, f);
        if (ws != 1.0f) r = r * ws;
        if (u.ability_state.inaccuracy_override > 0.0f) r = u.ability_state.inaccuracy_override;
        // mcx4 (MCX4_T10_RE_ANSWERS §15): a corrupted shooter (obj +0x38a, CORRUPT_SYSTEMS pack +0x14) uses the
        // corrupting ability's Inaccuracy_Radius as its fixed radius, whatever the getter gave.
        if (float cr = 0.0f; hooks_ && hooks_->corrupt_inaccuracy(u.id, cr)) r = cr;
        if (r > 0.0f) {
            Vec3 o;
            o.x = rng.range_float(-r, r);
            o.y = rng.range_float(-r, r);
            if (cfg_.mode == GameMode::Space) o.z = rng.range_float(-r, r);
            aim = aim + o;
        } else if (am) {
            float d = 0.0f;
            for (const InaccuracyEntry& e : ud.fire_inaccuracy)
                if (e.category_mask & desc_of(*am).category_mask) {
                    d = e.distance;
                    break;
                }
            d = scale_inaccuracy(d, f);
            if (ws != 1.0f) d = d * ws;
            const float L = distance3(muzzle, aim);
            // [port] Targeting_Max_Attack_Distance <= 0 would divide by zero in retail: the draws are kept, spread 0.
            if (d > 0.0f && L != 0.0f)
                aim = aim + inaccuracy_offset(ud.max_attack_distance > 0.0f ? d * L / ud.max_attack_distance : 0.0f, rng);
        }
    }
    spawn(u, pd, static_cast<uint32_t>(proj), pd.damage * dscale, pd.damage_type, muzzle, aim, tp, thp, range, frame,
          lob ? &sol : nullptr, q);
    if (coverage::Recorder* rec = coverage::recorder()) rec->count(coverage::Table::Weapons, ud.name, coverage::kUnitWeapon);
    // mcx4 t03 (LOB_SOLVER §5.3): with Fires_Forward the aim 0x54a270 yields the shooter's own orientation as the facing F,
    // so the shot leaves along the unit's facing (a grenade keeps the solver's pitch and speed on that heading); the aim
    // point above still sets FireAtPosition and the travel limit. [port] Units have no pitch or roll: the facing is level.
    // Spline rockets keep their planned path (spawn's rocket branch). Hardpoint fire (Fire_At) never reads the flag.
    if (ud.fires_forward && !projectiles_.empty() && !projectiles_.back().rocket) {
        Projectile& np = projectiles_.back();
        const Vec3 fwd = lob_forward(u.facing, 0.0f);  // the level unit facing (+x when zero)
        if (np.lob) {
            np.lob_dir = lob_forward(fwd, sol.angle);
            np.dir = np.lob_dir;
        } else {
            np.dir = fwd;
        }
    }
    if (ground) {  // a successful spawn clears the order (TD +0x3c / +0x3d / +0x30..+0x38 := 0)
        u.lob_pending = 0;
        u.lob_charged = 0;
        u.lob_point = Vec3{};
    }
    if (pd.energy_per_shot > 0.0f && has_energy_pool(u)) {
        u.energy = u.energy - pd.energy_per_shot;
        if (u.energy < 0.0f) u.energy = 0.0f;
    }
    const float W = weapon_delay(u, nullptr);
    const float F = fire_rate(u);
    u.weapon_pulses -= 1;
    if (u.weapon_pulses > 0) {
        u.weapon_cooldown = weapon_pulse_delay(ud.weapon_pulse_delay, F, cfg_.fps);
    } else {
        const Recharge r = weapon_reset(ud.weapon_recharge, ud.weapon_pulse_count, W, F, cfg_.fps, rng);
        u.weapon_cooldown = r.frames;
        u.weapon_pulses = r.pulses;
    }
    ++stats_.shots;
    // OI fog: REVEAL vf26 flash on the target owner's grid [port: a ground-point shot has no target owner, no flash].
    if (tp) shot_events_.push_back({u.id, tp->id, tp->owner, -1, next_serial_ - 1u});
    if (hooks_) hooks_->fire_done(u.id, nullptr, frame);
    if (hooks_) hooks_->shot_fired(u.id, tid, thp, proj, frame);
}

bool CombatSystem::own_launch_point(const Unit& u, Vec3& out) const {
    // LOB_SOLVER §3.6 "Charge-up aim" step 2: the weapon's NEXT fire bone (the WEAPON pack's cycle index TD +0xf0 into its
    // bone list; rest pose turned by the facing, as fire_unit_weapon); [port] no model data: the position + its own
    // Ranged_Target_Z_Adjust (the own weapon's no-model launch point). A known model without fire bones: none.
    const UnitDesc& ud = desc_of(u);
    if (ud.muzzle_model) {
        const auto n = static_cast<uint32_t>(ud.muzzle_bones.size());
        if (n == 0) return false;
        out = local_to_world(u, ud.muzzle_bones[u.weapon_bone < n ? u.weapon_bone : 0u]);
        return true;
    }
    out = Vec3{u.pos.x, u.pos.y, u.pos.z + ud.ranged_target_z_adjust};
    return true;
}

bool CombatSystem::lob_turret_aim(Unit& u) {
    // 0x631fe0(turret, ordered point) with the aim update 0x631210 (LOB_SOLVER §3.6 "Charge-up aim") [H unless
    // tagged]: target angles toward the point as given, relative to the body (yaw from the turret bone - [port] the object
    // position: no turret bone offsets in the combat data - minus the facing yaw, wrapped; pitch geometric with up
    // negative, or -theta from Lob_Solve from the weapon's next fire bone for a category-3 projectile, no solution -> not
    // aimed); outside Turret_Rotate_Extent_Degrees (or, unless Turret_XY_Only, Turret_Elevate_Extent_Degrees) -> not aimed.
    // A unit without deploy states always uses the undeployed extents. Then one slew step: pitch and yaw each move
    // toward the target by at most Turret_Rotate_Speed degrees (yaw by the wrapped difference, then wrapped and clamped to
    // +-extent). Aimed (1) only when the current angles equal the target after the step (0x386170: within 0.0001 after
    // mapping negatives into [0, 360)). [port] Turret_Rotate_Speed <= 0: the target is reached at once.
    const UnitDesc& ud = desc_of(u);
    const int32_t proj = fired_weapon_projectile(u);
    if (proj < 0 || static_cast<size_t>(proj) >= data_->projectiles.size()) return false;
    const ProjectileDesc& pd = data_->projectiles[static_cast<size_t>(proj)];
    const Vec3 p = u.lob_point;
    const float dx = p.x - u.pos.x, dy = p.y - u.pos.y, dz = p.z - u.pos.z;
    const float to = (dx == 0.0f && dy == 0.0f) ? 0.0f : dmath::atan2(dy, dx) * kRadToDeg;
    const float yaw = wrap_deg(to - dmath::atan2(u.facing.y, u.facing.x) * kRadToDeg);
    float pitch = -dmath::atan2(dz, dmath::sqrt(dx * dx + dy * dy)) * kRadToDeg;
    if (grenade(pd)) {  // can-aim 0x631a00: a category-3 projectile solves from the next fire bone
        Vec3 from;
        LobSolution s;
        if (!own_launch_point(u, from) || !lob_solve(from, p, pd.max_speed, lob_g(pd), pd.can_lob_slower, s)) return false;
        pitch = -s.angle * kRadToDeg;
    }
    if (abs_f(yaw) > ud.turret_extent) return false;
    // mcx4 t10 (MCX4_T10_RE_ANSWERS §8): the deployed elevation limit while deployed (0x39a390).
    const float elev = deployed_or_deploying(u) ? ud.deployed_turret_elevate_extent : ud.turret_elevate_extent;
    if (!ud.turret_xy_only && abs_f(pitch) > elev) return false;
    const float sp = ud.turret_rotate_speed;
    if (!(sp > 0.0f)) {
        u.lob_turret.pitch = pitch;
        u.lob_turret.yaw = yaw;
    } else {
        const float de = pitch - u.lob_turret.pitch;
        u.lob_turret.pitch = abs_f(de) <= sp ? pitch : u.lob_turret.pitch + (de > 0.0f ? sp : -sp);
        const float dyaw = wrap_deg(yaw - u.lob_turret.yaw);
        const float ny = wrap_deg(abs_f(dyaw) <= sp ? yaw : u.lob_turret.yaw + (dyaw > 0.0f ? sp : -sp));
        u.lob_turret.yaw = std::clamp(ny, -ud.turret_extent, ud.turret_extent);
    }
    const auto w = [](float v) { return v < 0.0f ? v + 360.0f : v; };
    return abs_f(w(u.lob_turret.pitch) - w(pitch)) <= 0.0001f && abs_f(w(u.lob_turret.yaw) - w(yaw)) <= 0.0001f;
}

void CombatSystem::turret_frame(const Unit& u, const HardpointDesc& hd, Vec3& o, Vec3& x, Vec3& y, Vec3& z) const {
    // [port] in_cone's turret frame: the attachment bone's bind-pose axes turned by the unit's yaw; without a model frame
    // the unit facing + fire_yaw_deg is the centre (-y), x its left, z up. The origin is the attachment point.
    float fx = u.facing.x, fy = u.facing.y;
    const float len2 = fx * fx + fy * fy;
    if (len2 > 0.0f) {
        const float inv = 1.0f / dmath::sqrt(len2);
        fx = fx * inv;
        fy = fy * inv;
    } else {
        fx = 1.0f;
        fy = 0.0f;
    }
    o = hp_world(u, hd);
    if (hd.has_attach_frame) {
        auto turn = [fx, fy](Vec3 l) { return Vec3{l.x * fx - l.y * fy, l.x * fy + l.y * fx, l.z}; };
        x = turn(hd.attach_x);
        y = turn(hd.attach_y);
        z = turn(hd.attach_z);
        return;
    }
    const float a = hd.fire_yaw_deg / kRadToDeg;
    const float ca = dmath::cos(a), sa = dmath::sin(a);
    const float cx = fx * ca - fy * sa, cy = fx * sa + fy * ca;
    x = Vec3{-cy, cx, 0.0f};
    y = Vec3{-cx, -cy, 0.0f};
    z = Vec3{0.0f, 0.0f, 1.0f};
}

void CombatSystem::turret_slew(const Unit& u, Hardpoint& h, ObjectId& main_cache_id, Vec3& main_cache_ap) {
    // HP_Update's turret step (TACTICAL_COMBAT §2.9 Q2 "Hardpoint turret slew") [H unless tagged]. Aim (0x383650): the
    // target when its aim point (0x398440: its closest live targetable hardpoint, else its position) passes the turret
    // cone, else the opportunity target (no cone test; retail's +0xa8 candidate before it is not modelled [M]); none: a
    // manual-target turret holds its last aim (the pose while that is zero), others the rest pose. [port] The port has
    // no manual target assignment (hp +0xc0), so a manual-target turret takes the weapon's target as that, with no cone
    // test (vanilla: HP_Underworld_L3_Station_Main_Cannon). A target's position in the turret frame gives yaw (+ 90:
    // the frame's centre is -y) and pitch, each clamped to its extent when that is in (0, 180), plus the rest angles.
    const HardpointDesc& hd = data_->hardpoints[h.desc];
    float pitch = hd.turret_rest.pitch, yaw = hd.turret_rest.yaw;
    const Unit* t = nullptr;
    const Unit* main = unit(h.target);
    if (hd.manual_target) {
        if (live(main)) t = main;
    } else {
        const Unit* opp = unit(h.opp_target);
        if (live(main)) {
            if (main_cache_id != main->id) {
                main_cache_id = main->id;
                const int32_t chp = main->hp_count > 0 ? closest_hardpoint(*main, u.pos, true) : -1;
                main_cache_ap = chp >= 0 ? hp_world(*main, data_->hardpoints[hps_[main->hp_begin + static_cast<uint32_t>(chp)].desc])
                                         : main->pos;
            }
            if (in_cone(u, h, main_cache_ap)) t = main;
        }
        if (!t && live(opp)) t = opp;
    }
    if (t) {
        Vec3 o, x, y, z;
        turret_frame(u, hd, o, x, y, z);
        const Vec3 d = undo_turret(u, hd, u.turret_turn, t->pos) - o;
        const float lx = dot(d, x), ly = dot(d, y), lz = dot(d, z);
        float ty = wrap_deg(dmath::atan2(ly, lx) * kRadToDeg + 90.0f);
        float tp = dmath::atan2(lz, dmath::sqrt(lx * lx + ly * ly)) * kRadToDeg;
        const float ye = hd.turret_rotate_extent, pe = hd.turret_elevate_extent;
        if (ye > 0.0f && ye < 180.0f) ty = std::clamp(ty, -ye, ye);
        if (pe > 0.0f && pe < 180.0f) tp = std::clamp(tp, -pe, pe);
        yaw = wrap_deg(ty + hd.turret_rest.yaw);
        pitch = wrap_deg(tp + hd.turret_rest.pitch);
        h.aim_pitch = pitch;
        h.aim_yaw = yaw;
    } else if (hd.manual_target) {
        const bool none = h.aim_pitch == 0.0f && h.aim_yaw == 0.0f;
        pitch = none ? h.turret_pitch : h.aim_pitch;
        yaw = none ? h.turret_yaw : h.aim_yaw;
    }
    // 0x386170: nothing when the aim equals the pose (within 0.0001 after mapping negatives into [0, 360)).
    const auto pos360 = [](float v) { return v < 0.0f ? v + 360.0f : v; };
    if (abs_f(pos360(pitch) - pos360(h.turret_pitch)) < 0.0001f && abs_f(pos360(yaw) - pos360(h.turret_yaw)) < 0.0001f) return;
    // 0x381ff0: pitch and yaw each move toward the aim by at most s (plain difference), then yaw also by the wrapped
    // difference limited to +-s, then wraps. Pose and aim on opposite sides of +-180 cancel out (retail quirk, kept).
    const float s = hd.turret_rotate_speed;
    const auto toward = [s](float cur, float aim) {
        if (aim > cur) return cur + s <= aim ? cur + s : aim;
        if (aim < cur) return aim <= cur - s ? cur - s : aim;
        return cur;
    };
    h.turret_pitch = toward(h.turret_pitch, pitch);
    float ny = toward(h.turret_yaw, yaw);
    const float dy = wrap_deg(yaw - ny);
    if (dy != 0.0f) {
        if (dy <= 0.0f) ny = ny + (-s <= dy ? dy : -s);
        else ny = ny + (dy <= s ? dy : s);
    }
    h.turret_yaw = wrap_deg(ny);
}

bool CombatSystem::turret_on_target(const Unit& u, const Hardpoint& h, Vec3 target) const {
    // Fire_At step 2: the turret bone's X axis (the barrel: the pose's yaw turned from the centre -y, raised by its
    // pitch) . the unit direction to the target object's position >= cos(Fire_Cone_Width) (the full width) [M: axis].
    const HardpointDesc& hd = data_->hardpoints[h.desc];
    Vec3 o, x, y, z;
    turret_frame(u, hd, o, x, y, z);
    Vec3 d = undo_turret(u, hd, u.turret_turn, target) - o;
    const float len2 = dot(d, d);
    if (len2 > 0.0f) d = d * (1.0f / dmath::sqrt(len2));
    const float yr = h.turret_yaw / kRadToDeg, pr = h.turret_pitch / kRadToDeg;
    const float cp = dmath::cos(pr), sp = dmath::sin(pr);
    const Vec3 barrel = (x * dmath::sin(yr) - y * dmath::cos(yr)) * cp + z * sp;
    return dot(barrel, d) >= dmath::cos(hd.fire_cone_width / kRadToDeg);
}

void CombatSystem::lobbing_service(Unit& u, uint32_t frame) {
    // S8 t26 (TACTICAL_COMBAT §3.1.1 "Fire-at-position order", LobbingSuperweaponBehavior vf6 0x4ea6f0) [H unless tagged]:
    // while the order is pending and the charge-up stamp is 0, aim the TURRET at the point (0x631fe0: s78f t04, the slew
    // of lob_turret_aim; the charge-up starts on the service where the angles are reached); no TURRET / no solution /
    // outside the extents / still slewing -> wait (no timeout). Once aimed the stamp := now; when now >= stamp +
    // Lobbing_Superweapon_Chargeup_Frames: charged (TD +0x3d) := 1, stamp := 0. After the stamp the turret holds its aim
    // (TD +0xf6 stays set; the next order slews from there). The chargeup / fire SFX and particle are presentation.
    if (!u.lob_pending) return;
    const UnitDesc& ud = desc_of(u);
    if (u.lob_stamp == 0) {
        if (!ud.turret) return;
        if (!lob_turret_aim(u)) return;
        u.lob_stamp = frame;
        lob_events_.push_back({u.id, false, frame, u.lob_point});  // chargeup SFX + particle
    }
    if (u.lob_stamp != 0 && frame >= u.lob_stamp + ud.lobbing_chargeup_frames) {
        u.lob_charged = 1;
        u.lob_stamp = 0;
        lob_events_.push_back({u.id, true, frame, u.lob_point});  // Lobbing_Superweapon_SFXEvent_Fire
    }
}

bool CombatSystem::fires_at_position(ObjectId id) const {
    const Unit* u = unit(id);
    return live(u) && desc_of(*u).lobbing_superweapon && desc_of(*u).weapon_projectile >= 0;
}

bool CombatSystem::order_fire_at_position(ObjectId id, Vec3 point) {
    if (!fires_at_position(id)) return false;
    Unit* u = unit(id);
    u->lob_point = point;  // 0x4ea3f0: TD +0x30..+0x38 := point, +0x3c := 1 (charged / stamp unchanged)
    u->lob_pending = 1;
    return true;
}

uint8_t CombatSystem::fire_at_position_state(ObjectId id, Vec3* point) const {
    const Unit* u = unit(id);
    if (!u || !(u->lob_pending || u->lob_charged)) return 0;
    if (point) *point = u->lob_point;
    return u->lob_charged ? 2 : 1;
}

void CombatSystem::spawn(const Unit& shooter, const ProjectileDesc& pd, uint32_t pdesc, float damage, uint16_t damage_type,
                         Vec3 muzzle, Vec3 aim, const Unit* target, int32_t target_hp, float range, uint32_t frame,
                         const LobSolution* lob, Vec3 q_point) {
    Projectile p;
    p.serial = next_serial_++;
    p.desc = pdesc;
    p.shooter = shooter.id;
    p.owner = shooter.owner;
    p.target = target ? target->id : kNoObject;
    p.target_hp = target_hp;
    p.pos = muzzle;
    p.dir = normalize(aim - muzzle);
    p.speed = pd.max_speed;
    p.spawn_frame = frame;
    p.damage = damage;
    p.damage_type = damage_type;
    p.kind = pd.damage_kind;
    // Maximum travel (+0x6c) = Get_Fire_Range (Projectile_Max_Flight_Distance when <= 0) + target
    // radius + |aim.z - muzzle.z|; 0 -> lifetime expiry.
    // refixf t01 (S9 §2.4.10 step 1, MaxTravelDistance +0x6c): the same rule for rockets [H]; [M] the target radius term
    // is the retail radius helper 0x397780 (+ its container's when garrisoned), here UnitDesc::radius.
    const float base = range > 0.0f ? range : pd.max_flight_distance;
    // S8 t04 (LOB_SOLVER §5.3): a solved grenade's height term is |Q.z - L.z| (the un-led target point).
    const float dz = lob ? abs_f(q_point.z - muzzle.z) : abs_f(aim.z - muzzle.z);
    p.max_travel = base > 0.0f ? base + (target ? desc_of(*target).radius : 0.0f) + dz : 0.0f;  // no target, no radius
    // S8 t04 (LOB_SOLVER §5.3 / §5.4): category 3 flies the closed-form parabola from the launch point. WeaponBehavior
    // shots take the solver's pitch theta and speed s with the yaw of the led, inaccurate aim; hardpoint shots (Fire_At
    // 0x3825b0, no solver) leave straight at the aim point at Max_Speed and gravity pulls them below that line.
    if (grenade(pd)) {
        p.lob = 1;
        p.gravity = lob_g(pd);
        p.launch = muzzle;
        if (lob) {
            p.lob_dir = lob_forward(aim - muzzle, lob->angle);
            p.speed = lob->speed;  // pack +0x90 := the solver's speed
        } else {
            p.lob_dir = p.dir;
        }
        p.dir = p.lob_dir;
    }
    // refixf t01 (S9 §2.4.10 step 1): a spline rocket keeps FireAtPosition = `aim` and the launch point. [M] `aim` is the
    // shared fire path's aim point (target / hardpoint position, circular lead, then the fire-time inaccuracy) standing in
    // for 0x54a270 + 0x549f80 (not re-read). [M/port] Facing: retail leaves along the x axis of the fire-bone (or shooter
    // world) transform; the port has no bone orientations, so the shared path's muzzle -> aim direction (p.dir) is used.
    if (spline_rocket(pd)) {
        p.rocket = 1;
        add_rocket(p, aim, muzzle);
    }
    add_projectile(p);
}

}  // namespace alamo::tactical::combat
