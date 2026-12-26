#include "combat_system_internal.hpp"

namespace alamo::tactical::combat {

// ================================================================================================
// derived stats
// ================================================================================================

float CombatSystem::unit_max_hull(const Unit& u) const {
    return max_hull(desc_of(u).tactical_health, cfg_.object_max_health_multiplier, player(u.owner).faction_health,
                    mod_r(u, ModList::MaxHealth));
}

float CombatSystem::unit_max_shield(const Unit& u) const {
    return max_shield(desc_of(u).shield_points, player(u.owner).faction_shield, mod_r(u, ModList::MaxShield));
}

float CombatSystem::hp_max(const Unit& u, const Hardpoint& h) const {
    return hardpoint_max_health(data_->hardpoints[h.desc].health, cfg_.hardpoint_health_multiplier,
                                player(u.owner).faction_health, mod_r(u, ModList::MaxHealth));
}

float CombatSystem::hp_fraction(const Unit& u) const {
    float cur = 0.0f, mx = 0.0f;
    bool any = false, any_live = false;
    for (uint32_t i = 0; i < u.hp_count; ++i) {
        const Hardpoint& h = hps_[u.hp_begin + i];
        if (!data_->hardpoints[h.desc].destroyable) continue;
        any = true;
        mx = mx + hp_max(u, h);
        if (!h.destroyed && h.health > 0.0f) {
            cur = cur + h.health;
            any_live = true;
        }
    }
    if (!any) return 1.0f;  // [L] no destroyable hardpoints
    if (!any_live || !(mx > 0.0f)) return 0.0f;
    return cur / mx;
}

bool CombatSystem::hp_out(const Hardpoint& h) const {
    // legacy docs/re/HARDPOINT_DISABLED.md §5: every gate tests (Is_Destroyable && health <= 0) || disabled.
    return h.destroyed || h.disabled || (data_->hardpoints[h.desc].destroyable && !(h.health > 0.0f));
}

bool CombatSystem::hp_dead(const Hardpoint& h) const {
    return data_->hardpoints[h.desc].destroyable && (h.destroyed || !(h.health > 0.0f));
}

int32_t CombatSystem::mesh_hardpoint(const Unit& v, Vec3 impact) const {
    // TACTICAL_COMBAT §2.9 Q1 steps 1 / 4 (port difference 1) [port]: retail names the render sub-object the precise model
    // test struck and damages the hardpoint whose Collision_Mesh it is (hardpoint_by_mesh, when the host's
    // precise test supplied the hit). Without a precise test (no model data / synthetic runs): the closest
    // (3D, first in list order on ties) hardpoint that is not (destroyable and dead) stands in, when its bone is within
    // CombatConfig::hardpoint_mesh_radius of the impact point; else no name (hull). A non-destroyable match routes to
    // the hull in take_damage, as retail does for a non-destroyable mesh.
    int32_t best = -1;
    float best_d2 = 0.0f;
    for (uint32_t i = 0; i < v.hp_count; ++i) {
        const Hardpoint& h = hps_[v.hp_begin + i];
        if (hp_dead(h)) continue;
        const Vec3 d = hp_world(v, data_->hardpoints[h.desc]) - impact;
        const float d2 = dot(d, d);
        if (best < 0 || d2 < best_d2) {
            best = static_cast<int32_t>(i);
            best_d2 = d2;
        }
    }
    const float r = cfg_.hardpoint_mesh_radius;
    return best >= 0 && best_d2 <= r * r ? best : -1;
}

bool CombatSystem::pick_aim_point(const Unit& u, const Hardpoint& h, const Unit& t, Vec3 ref, float range, SimRng& rng,
                                  Vec3& out) const {
    // TACTICAL_COMBAT §2.9 Q2 step 3, 0x383f70 [H unless tagged]: candidates accepted when their 3D distance from the
    // fire-bone reference <= Get_Fire_Range (+ the target radius when the shooter type has a weapon list +0xc48; for the
    // position, the last one, always: #1837, retail TR's Nebulon B fires at a dummy of radius 814 from 3345) and the point
    // passes the cone. S8 t27 (§3.1.1 "Hardpoint aim for comparison"): first the target type's Target_Bones in
    // list order (no draw); then the hardpoints from a synced random start (one Get_Int(0, n - 1); no draw without
    // hardpoints), wrapping, skipping destroyable dead ones; last the position + Ranged_Target_Z_Adjust (0x398440).
    // [port] Every unit has a "model instance" (retail: none -> position + z adjust, no draw).
    const UnitDesc& sd = desc_of(u);
    const float wide = range + desc_of(t).radius;
    const float lim = sd.weapon_projectile >= 0 || !sd.weapon_projectiles.empty() ? wide : range;
    auto ok = [&](Vec3 p, float within) { return distance3(ref, p) <= within && in_cone(u, h, p); };
    for (const Vec3& b : desc_of(t).target_bones) {
        const Vec3 p = local_to_world(t, b);
        if (ok(p, lim)) {
            out = p;
            return true;
        }
    }
    if (t.hp_count > 0) {
        const auto start = static_cast<uint32_t>(rng.range_int(0, static_cast<int32_t>(t.hp_count) - 1));
        for (uint32_t k = 0; k < t.hp_count; ++k) {
            const Hardpoint& th = hps_[t.hp_begin + (start + k) % t.hp_count];
            if (hp_dead(th)) continue;
            const Vec3 p = hp_world(t, data_->hardpoints[th.desc]);
            if (ok(p, lim)) {
                out = p;
                return true;
            }
        }
    }
    if (const Vec3 p = lob_target_point(t); ok(p, wide)) {
        out = p;
        return true;
    }
    return false;
}

Vec3 CombatSystem::own_aim_point(const Unit& t, int32_t hp, SimRng& rng) const {
    // S8 t27 (TACTICAL_COMBAT §3.1.1 "Own-weapon aim point", 0x54a270) [H]:
    // 2. the shooter's target hardpoint (index != -1): its bone's world translation (0x396ce0); an index out of range or a
    //    hardpoint whose type flag +0x4c is clear [M: read as Is_Targetable] -> the bare position (no z adjust);
    // 3. else Target_Bones: one synced Get_Int(0, n - 1) (no draw for n = 1), that bone's world translation [port: rest
    //    pose turned by the facing; every unit has a model instance, so the position + z adjust fallback never runs];
    // 4. else the position + Ranged_Target_Z_Adjust (0x398440).
    if (hp >= 0) {
        if (static_cast<uint32_t>(hp) >= t.hp_count) return t.pos;
        const HardpointDesc& hd = data_->hardpoints[hps_[t.hp_begin + static_cast<uint32_t>(hp)].desc];
        return hd.targetable ? hp_world(t, hd) : t.pos;
    }
    const std::vector<Vec3>& bones = desc_of(t).target_bones;
    if (!bones.empty()) {
        const auto n = static_cast<int32_t>(bones.size());
        const int32_t i = n > 1 ? rng.range_int(0, n - 1) : 0;
        return local_to_world(t, bones[static_cast<size_t>(i)]);
    }
    return lob_target_point(t);
}

void CombatSystem::set_system_online(Unit& v, uint32_t index, bool online, bool destroyed, uint32_t frame) {
    // Set_System_Online(hp, online, destroyed) (0x384d00). `destroyed` is passed to the hooks (engines: permanent).
    const Hardpoint& h = hps_[v.hp_begin + index];
    const HardpointDesc& hd = data_->hardpoints[h.desc];
    if (!online) {
        bool last = true;  // Count_Functioning_Hardpoints(owner, kind) == 0 (0x397c10)
        for (uint32_t i = 0; i < v.hp_count; ++i) {
            const Hardpoint& o = hps_[v.hp_begin + i];
            if (!hp_out(o) && data_->hardpoints[o.desc].kind == hd.kind) last = false;
        }
        if (hd.kind == HardpointKind::ShieldGenerator && last) {
            // 0x549550 -> 0x549810(beh, obj, 0): pool 0, depletion frame := now unless the depleted lockout is already
            // running, then the regen block +0x131 := 1 (legacy docs/re/HARDPOINT_DISABLED.md §9.2) [H].
            v.shield = 0.0f;
            if (!(v.shield_depleted &&
                  shield_lockout_active(frame, v.shield_depleted_frame, cfg_.fps, cfg_.depleted_shield_disable_time))) {
                v.shield_depleted = 1;
                v.shield_depleted_frame = frame;
            }
            v.regen_blocked = 1;
        }
        // Ability side (TURBO / SPOILER_LOCK / DEFEND / INTERDICT forced off, gravity well flag, engines, type 11).
        if (hooks_) hooks_->hardpoint_offline(v.id, index, hd.kind, last, destroyed, frame);
    } else {
        // Online branch (§9): only the shield generator has a combat-side write: +0x131 := 0 (0x549590). Regen then
        // resumes from the current pool at the next regen tick (rate x live / total generators, depleted cap within
        // the lockout). Weapons need nothing: their cooldown was frozen and continues. Fighter bay / tractor: none.
        if (hd.kind == HardpointKind::ShieldGenerator) v.regen_blocked = 0;
        if (hooks_) hooks_->hardpoint_online(v.id, index, hd.kind, frame);
    }
    // Tail, every call (legacy docs/re/HARDPOINT_DISABLED.md §4): allied players' special-weapon flag := online.
    if (hd.allows_special_weapon_use) {
        const auto n = static_cast<int32_t>(sw_hp_enabled_.size());
        for (int32_t p = 0; p < n; ++p)
            if (p == v.owner || !is_enemy(v.owner, p)) sw_hp_enabled_[static_cast<size_t>(p)] = online ? 1 : 0;
    }
}

float CombatSystem::min_health_fraction(const Unit& u) const {
    const float mh = unit_max_hull(u);
    const float hull = mh > 0.0f ? u.health / mh : 0.0f;
    const float hp = hp_fraction(u);
    return hp < hull ? hp : hull;
}

float CombatSystem::base_attack_range(const Unit& u) const {
    if (u.ability_state.range_override > 0.0f) return u.ability_state.range_override;
    const UnitDesc& ud = desc_of(u);
    // 0x3749d0 step 2 (LOB_SOLVER §4): a grenade weapon's range is Max_Speed^2 / (lob mod x gravity) [port: 0 for G <= 0];
    // Targeting_Max_Attack_Distance is not read. Scan box / approach only - acceptance is the solver (slot 44).
    if (const ProjectileDesc* gw = grenade_weapon(u)) return lob_range(gw->max_speed, gw->grenade_gravity, gw->lob_mod);
    // mcx4 t10 (MCX4_T10_RE_ANSWERS §8 [H]): garrisoned -> the host's FireRange entry (Garrisoned_Max_Attack_Distance_
    // Multiplier, tactical_battle_garrison); else deployed (0x39a390) -> x Deployed_Max_Attack_Distance_Multiplier. The
    // per-object +0xc40 entry and the transport contribution are not modelled [M].
    if ((u.flags & kUnitGarrisoned) == 0 && deployed_or_deploying(u))
        return ud.max_attack_distance * ud.deployed_max_attack_distance_multiplier;
    return ud.max_attack_distance;
}

float CombatSystem::attack_range(ObjectId id) {
    Unit* u = unit(id);
    if (!u) return 0.0f;
    ensure_cache(*u);
    return fire_range(base_attack_range(*u), mod_r(*u, ModList::FireRange));
}

Vec3 CombatSystem::local_to_world(const Unit& u, Vec3 l) const {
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
    return Vec3{u.pos.x + (l.x * fx - l.y * fy), u.pos.y + (l.x * fy + l.y * fx), u.pos.z + l.z};
}

Vec3 CombatSystem::hp_world(const Unit& u, const HardpointDesc& hd) const { return local_to_world(u, hd.attach_offset); }

Vec3 CombatSystem::velocity(const Unit& u) const { return (u.pos - u.last_pos) * static_cast<float>(cfg_.fps); }

Vec3 CombatSystem::lead_point(const Unit& t, Vec3 muzzle, Vec3 aim0, float projectile_speed) const {
    // OI tactical: 0x399450 - three-point fit (circular lead, linear for straight tracks), formulas.hpp.
    return circular_lead(muzzle, t.prev_pos, t.last_pos, t.pos, aim0 - t.pos, projectile_speed, cfg_.fps);
}

const ProjectileDesc* CombatSystem::grenade_weapon(const Unit& u) const {
    if (desc_of(u).weapon_projectile < 0) return nullptr;
    const int32_t p = fired_weapon_projectile(u);
    if (p < 0 || static_cast<size_t>(p) >= data_->projectiles.size()) return nullptr;
    const ProjectileDesc& pd = data_->projectiles[static_cast<size_t>(p)];
    return grenade(pd) ? &pd : nullptr;
}

bool CombatSystem::lob_in_range(const Unit& a, const ProjectileDesc& pd, const Unit& t) const {
    // Slot 44 0x567b40 (LOB_SOLVER §3.1): Lob_Solve(attacker position, candidate position + Ranged_Target_Z_Adjust). The
    // yes / no answer does not depend on Can_Lob_Slower (§2.3), so one pass at Max_Speed decides it.
    LobSolution s;
    return lob_solve(a.pos, lob_target_point(t), pd.max_speed, lob_g(pd), false, s);
}

Vec3 CombatSystem::lob_target_point(const Unit& t) const {
    return Vec3{t.pos.x, t.pos.y, t.pos.z + desc_of(t).ranged_target_z_adjust};  // 0x398440
}

const CombatSystem::Unit& CombatSystem::lob_member(const Unit& t, Vec3 from) const {
    const Unit* best = nullptr;
    float best_d2 = 0.0f;
    for (const Unit& m : units_) {  // ascending id: the first of equally near members wins
        if (&m == &t || !live(&m) || m.team == 0 || m.team != static_cast<uint32_t>(t.id)) continue;
        const float d2 = distance2_xy(from, m.pos);
        if (!best || d2 < best_d2) {
            best = &m;
            best_d2 = d2;
        }
    }
    return best ? *best : t;
}

Vec3 CombatSystem::target_point(ObjectId id) const {
    const Unit* u = unit(id);
    return u ? lob_target_point(*u) : Vec3{};
}

float CombatSystem::target_radius(ObjectId id) const {
    const Unit* u = unit(id);
    return u ? desc_of(*u).radius : 0.0f;
}

bool CombatSystem::lob_solution(uint32_t projectile, Vec3 from, Vec3 to, LobSolution* out) const {
    if (projectile >= data_->projectiles.size()) return false;
    const ProjectileDesc& pd = data_->projectiles[projectile];
    if (!grenade(pd)) return false;  // 0x54a6f0 returns false at once for any other category
    LobSolution s;
    const bool ok = lob_solve(from, to, pd.max_speed, lob_g(pd), pd.can_lob_slower, s);
    if (ok && out) *out = s;
    return ok;
}

float CombatSystem::target_extent(const Unit& t, Vec3 from) const {
    // TACTICAL_GAPS 3.1 slot 43 E (no LAND_OBSTACLE): |dot(target facing, line of sight)| > 0.7071 -> the X extent, else
    // the Y extent. A1j t04 / s78n t08f (TACTICAL_COMBAT §5.4.5, 0x371e70 / 0x372040): per axis Custom_Hard_X/YExtent x
    // Scale_Factor, else the model's collision-bound half y (X, along) / half x (Y, across) x Scale_Factor (model_x /
    // y_extent); [port] the radius only when the host gave no model data. The
    // +10 for a moving team and the melee redirect apply to team-container targets, which the port never has
    // (candidates are units / members); the LAND_OBSTACLE walk is range_geometry.
    float ex = 0.0f, ey = 0.0f;
    if (!footprint_extents(t, ex, ey)) return ex;
    float dx = t.pos.x - from.x, dy = t.pos.y - from.y;
    const float l2 = dx * dx + dy * dy;
    if (!(l2 > 0.0f)) return 0.0f;  // zero offset counts as in range
    const float inv = 1.0f / dmath::sqrt(l2);
    dx = dx * inv;
    dy = dy * inv;
    float fx = t.facing.x, fy = t.facing.y;
    const float f2 = fx * fx + fy * fy;
    if (f2 > 0.0f) {
        const float fi = 1.0f / dmath::sqrt(f2);
        fx = fx * fi;
        fy = fy * fi;
    } else {
        fx = 1.0f;
        fy = 0.0f;
    }
    return abs_f(fx * dx + fy * dy) > 0.7071f ? ex : ey;
}

bool CombatSystem::footprint_extents(const Unit& t, float& ex, float& ey) const {
    const UnitDesc& td = desc_of(t);
    // s78n t11 (TACTICAL_COMBAT §5.4.6 items 3 / 4 and port spec item 6; 0x396a30 / 0x396b70 -> 0x371f30 / 0x372100): a
    // Deploys type with a locomotor in Walk state 0x18 Deploying (kUnitDeployingIn) or 0x19 Deployed (kUnitDeploying; not
    // 0x1A Undeploying) takes Custom_Hard_XExtent_Deployed / _YExtent_Deployed x Scale_Factor on each axis that sets one;
    // the axes are independent (unlike 0x371d20's shared test). Not deployed_or_deploying(): that excludes 0x18. s78n t26.1:
    // walking deployed (pack +0x2b3, the Destroyer Droid) keeps the host's state 0x19, so kUnitDeploying covers it.
    const bool dep = td.deploys && td.has_locomotor && (t.flags & (kUnitDeploying | kUnitDeployingIn)) != 0;
    const float dx = dep ? td.hard_x_extent_deployed : 0.0f, dy = dep ? td.hard_y_extent_deployed : 0.0f;
    if (!(dx > 0.0f) && !(dy > 0.0f) && !(td.hard_x_extent > 0.0f) && !(td.hard_y_extent > 0.0f) && td.model_x_extent < 0.0f) {
        ex = ey = td.radius;
        return false;
    }
    ex = dx > 0.0f ? dx : td.hard_x_extent > 0.0f ? td.hard_x_extent : td.model_x_extent >= 0.0f ? td.model_x_extent : td.radius;
    ey = dy > 0.0f ? dy : td.hard_y_extent > 0.0f ? td.hard_y_extent : td.model_y_extent >= 0.0f ? td.model_y_extent : td.radius;
    return true;
}

void CombatSystem::min_range_geometry(const Unit& t, Vec3 from, float& D, float& E, const Vec3* at) const {
    // s78n t02 (TACTICAL_COMBAT §5.4.4 item 1, slot 46 0x5683a0 steps 2 / 6 / 7): D = the XY centre distance. With
    // LAND_OBSTACLE the aim walk's result is never used: E = 0. Else p = |cos th * (-dx) + sin th * (-dy)| with d = Q -
    // P_U NOT normalised (slot 43 normalises; slot 46 does not), so p is U's offset along X's facing in world units:
    // p > 0.7071 -> the X half-extent, else the Y half-extent. [port] the facing vector is normalised to (cos th, sin th);
    // a zero facing reads as +x. The model-less radius fallback is slot 43's (target_extent).
    const Vec3 to = at ? *at : t.pos;
    D = distance_xy(from, to);
    if (desc_of(t).land_obstacle) {
        E = 0.0f;
        return;
    }
    float ex = 0.0f, ey = 0.0f;
    if (!footprint_extents(t, ex, ey)) {
        E = ex;
        return;
    }
    float fx = t.facing.x, fy = t.facing.y;
    const float f2 = fx * fx + fy * fy;
    if (f2 > 0.0f) {
        const float fi = 1.0f / dmath::sqrt(f2);
        fx = fx * fi;
        fy = fy * fi;
    } else {
        fx = 1.0f;
        fy = 0.0f;
    }
    const float px = from.x - to.x, py = from.y - to.y;
    E = abs_f(fx * px + fy * py) > 0.7071f ? ex : ey;
}

const CombatSystem::Unit* CombatSystem::nearest_team_member(uint32_t team, Vec3 p) const {
    // s78n t02 (0x404fc0, §5.4.4 item 1): member array in order, 3-D squared distance, best replaced only by a strictly
    // smaller value (ties keep the earlier member). [port] the member order is team_members_ (ascending id, rebuilt in
    // phase A); members dead since then are skipped (retail does no alive test [M]).
    const Unit* best = nullptr;
    float bd = 0.0f;
    auto it = std::lower_bound(team_members_.begin(), team_members_.end(), std::make_pair(team, ObjectId{-1}));
    for (; it != team_members_.end() && it->first == team; ++it) {
        const Unit* m = unit(it->second);
        if (!live(m)) continue;
        const float dx = m->pos.x - p.x, dy = m->pos.y - p.y, dz = m->pos.z - p.z;
        const float d2 = (dx * dx + dy * dy) + dz * dz;
        if (!best || d2 < bd) {
            best = m;
            bd = d2;
        }
    }
    return best;
}

bool CombatSystem::min_range_hit(const Unit& t, Vec3 from, float r, const Vec3* at) const {
    // s78n t02 (TACTICAL_COMBAT §5.4.4 item 1): slot 46 for the weapon min range (no pending-ability override): step 4 -
    // a team-member target (its team is not itself) is retested against its team's member nearest P_U (its own position
    // and E); step 5 - r <= 0 -> false (d = 0 on all axes -> true follows from D <= r + E); steps 6 / 7. [port] step 1
    // (the melee redirect of a container target) is not run here: combat targets are units / members, and no melee
    // attacker has a Targeting_Min_Attack_Distance.
    if (!(r > 0.0f)) return false;
    const Unit* x = &t;
    if (t.team != 0 && t.team != static_cast<uint32_t>(t.id))
        if (const Unit* m = nearest_team_member(t.team, from)) x = m;
    float D = 0.0f, E = 0.0f;
    min_range_geometry(*x, from, D, E, x == &t ? at : nullptr);  // the member's retest passes no hard point
    return D <= r + E;
}

const CombatSystem::Unit* CombatSystem::team_head(const Unit& u) const {
    if (u.team == 0) return nullptr;
    // The container itself when it is a combat unit (team id = container object id), else the team_leader member.
    if (u.team <= static_cast<uint32_t>(kNoObject)) {
        const Unit* c = unit(static_cast<ObjectId>(u.team));
        if (live(c)) return c == &u ? nullptr : c;
    }
    const auto it = std::lower_bound(team_heads_.begin(), team_heads_.end(), std::make_pair(u.team, ObjectId{-1}));
    if (it == team_heads_.end() || it->first != u.team) return nullptr;
    const Unit* l = unit(it->second);
    return (live(l) && l != &u) ? l : nullptr;
}

CombatSystem::Unit* CombatSystem::team_head_of(uint32_t team) {
    // team_head() for the team itself (no member needed): the container when it is a live combat unit, else
    // the live team_leader member (team_heads_, kept current by hand_over_team).
    if (team == 0) return nullptr;
    if (team <= static_cast<uint32_t>(kNoObject)) {
        Unit* c = unit(static_cast<ObjectId>(team));
        if (live(c)) return c;
    }
    const auto it = std::lower_bound(team_heads_.begin(), team_heads_.end(), std::make_pair(team, ObjectId{-1}));
    if (it == team_heads_.end() || it->first != team) return nullptr;
    Unit* l = unit(it->second);
    return live(l) ? l : nullptr;
}

bool CombatSystem::targeting_idle(const Unit& u, uint32_t frame) const {
    // OI abilities: a stunned unit's targeting is suspended (0x647290); Requires_Base_Power units do not act without base
    // power (0x632270). The jetpack suspends TARGETING; targeting suspended.
    const bool idle = u.stun_end > frame || (desc_of(u).requires_base_power && !has_base_power(u.owner));
    // s78n t06 (HERO_CLASH §3.1): a hero in a clash has TARGETING suspended (slot 9) while +0x3b4 is set.
    return idle || (u.flags & (kUnitWeaponsSuspended | kUnitTargetingSuspended | kUnitHeroClash | kUnitScriptNoFire |
                               kUnitInBaseShield));  // tru1 t02
}

float CombatSystem::team_mod_multiplier(uint32_t team, ModKind kind) const {
    // s78h t03 (TACTICAL_COMBAT §4.4 "Who the squad leader is"): 0x398010 on the TEAM container. Members = every live unit
    // whose container id (damage_team: team on land, the squadron in space) is `team`, in units_ (ascending id) order.
    const auto k = static_cast<uint32_t>(kind) - 1u;
    if (team == 0 || k >= kModKindCount) return 1.0f;
    float own = 1.0f;
    if (team <= static_cast<uint32_t>(kNoObject)) {
        const Unit* c = unit(static_cast<ObjectId>(team));
        if (live(c)) own = c->own_mult[k];
    }
    std::vector<float> members;
    for (const Unit& m : units_)
        if (m.damage_team == team && static_cast<uint32_t>(m.id) != team && !(m.flags & kUnitDead)) members.push_back(m.own_mult[k]);
    return squad_multiplier(own, members);
}

void CombatSystem::hand_over_team(const Unit& d) {
    // a dead team_leader hands the role to its team's first live member (ascending id), so the team
    // keeps its head (TeamTargeting copy, Mod_Multiplier squad rule, team scoring) while any member lives. [port] The
    // original's head is the container, which outlives its members (TACTICAL_COMBAT §3.1.1 "Team targeting copies":
    // TeamTargeting runs on the container; A1_READINGS §29.6: a team counts until the container dies). So the hand-over
    // happens at the death itself (no headless rest of the tick), and the heir takes the container's targeting record
    // (target TD +8 / +0x10, ordered target and lock, state TD +0x18, scan timer, attack goal), which a member's death
    // does not touch in the original.
    if (d.team == 0 || !d.team_leader || !(d.flags & kUnitDead)) return;
    Unit* heir = nullptr;
    for (Unit& m : units_) {
        if ((m.flags & kUnitDead) || m.team != d.team) continue;
        if (m.team_leader) return;  // led already
        if (!heir) heir = &m;
    }
    if (!heir) return;
    heir->team_leader = 1;
    heir->auto_target = d.auto_target;
    heir->auto_hp = d.auto_hp;
    heir->target_score = d.target_score;
    heir->ordered_target = d.ordered_target;
    heir->ordered_hp = d.ordered_hp;
    heir->locked = d.locked;
    heir->goal_target = d.goal_target;
    heir->goal_hp = d.goal_hp;
    heir->tstate = d.tstate;
    heir->ttarget = d.ttarget;
    heir->next_scan = d.next_scan;
    // The heir's phase-C flags and candidates were computed for its member record (a member never advances next_scan, so it
    // always read as due with no target to keep). Inside a tick, re-run its gather on the copied record, so a phase-D
    // hand-over services the heir as the container would: the keep test on the team's target, the team's scan timer, and
    // the candidates when a scan is due. [port] Re-gathering (not just clearing the flags) also keeps a due team scan from
    // slipping a tick when the member's own gather returned early. Between ticks phase C recomputes them anyway.
    if (trees_) {
        const int32_t hi = find(heir->id);
        if (hi >= 0) {
            QueryContext* c = acquire_ctx();
            gather(static_cast<uint32_t>(hi), *c);
            release_ctx(c);
        }
    } else {
        heir->needs_scan = heir->scan_due = 0;
    }
    // team_head() sees the heir at once (the rest of this tick and host reads between ticks); phase A rebuilds the lists.
    const auto it = std::lower_bound(team_heads_.begin(), team_heads_.end(), std::make_pair(d.team, ObjectId{-1}));
    if (it != team_heads_.end() && it->first == d.team) it->second = heir->id;
    if (cfg_.mode == GameMode::Land && std::binary_search(land_heads_.begin(), land_heads_.end(), d.id)) {
        const auto at = std::lower_bound(land_heads_.begin(), land_heads_.end(), heir->id);
        if (at == land_heads_.end() || *at != heir->id) land_heads_.insert(at, heir->id);
    }
}

void CombatSystem::track_damage(Unit& v, float amount, uint32_t frame) {
    const uint32_t sec = frame / cfg_.fps;
    const uint32_t b = sec % 5u;
    if (v.dmg_second[b] != sec) {
        v.dmg_second[b] = sec;
        v.dmg_bucket[b] = 0.0f;
    }
    v.dmg_bucket[b] = v.dmg_bucket[b] + amount;
}

float CombatSystem::damage_rate(const Unit& v, uint32_t frame) const {
    const uint32_t sec = frame / cfg_.fps;
    float sum = 0.0f;
    for (uint32_t b = 0; b < 5; ++b)
        if (v.dmg_bucket[b] != 0.0f && v.dmg_second[b] + 5u > sec) sum = sum + v.dmg_bucket[b];
    return sum / 5.0f;
}

void CombatSystem::rebuild_team_members() {
    team_members_.clear();
    for (const Unit& m : units_)
        if (m.team != 0 && !(m.flags & kUnitDead)) team_members_.emplace_back(m.team, m.id);
    std::sort(team_members_.begin(), team_members_.end());
}

const CombatSystem::Unit* CombatSystem::first_team_member(uint32_t team) const {
    auto it = std::lower_bound(team_members_.begin(), team_members_.end(), std::make_pair(team, ObjectId{-1}));
    for (; it != team_members_.end() && it->first == team; ++it)
        if (const Unit* m = unit(it->second); live(m) && m->team == team) return m;
    return nullptr;
}

const CombatSystem::Unit* CombatSystem::stickiness_type_unit(const Unit& u) const {
    // cu8f t04a (CU8F_T04_T06_RE §1.1 / §1.2) [H]: an owner with TEAM reads the type of the first member of its team data,
    // any other owner its own type. [port] A TEAM owner is a container that is itself a combat unit (live units carry its
    // id as their team) or, on land, the team_leader member standing in for a container that is not a combat unit (it
    // runs the team's TeamTargeting, land_team_head); "first member" = the team's first live unit in ascending id.
    if (u.id >= 0) {
        const auto key = static_cast<uint32_t>(u.id);
        bool team = false;
        auto it = std::lower_bound(team_members_.begin(), team_members_.end(), std::make_pair(key, ObjectId{-1}));
        for (; it != team_members_.end() && it->first == key; ++it) {
            const Unit* m = unit(it->second);
            if (m == &u || !m || m->team != key) continue;
            team = true;
            if (live(m)) return m;
        }
        if (team) return nullptr;
    }
    if (cfg_.mode == GameMode::Land && u.team != 0 && u.team_leader && !team_head(u)) return first_team_member(u.team);
    return &u;
}

float CombatSystem::time_to_dead(const Unit& t, uint32_t frame) const {
    // 0x58ba40 [H] - health = the sum of max(0, health) of the destroyable hard points when the unit has any
    // (destroyed ones count, at <= 0), else the hull; + shield (0x396420); / the damage rate; rate 0 -> 1e18. [port]
    // Every combat unit has DAMAGE_TRACKING (damage_rate: the 5 s window).
    const float rate = damage_rate(t, frame);
    if (!(rate > 0.0f)) return 1.0e18f;
    float hp = 0.0f;
    bool any = false;
    for (uint32_t i = 0; i < t.hp_count; ++i) {
        const Hardpoint& h = hps_[t.hp_begin + i];
        if (!data_->hardpoints[h.desc].destroyable) continue;
        any = true;
        hp = hp + std::max(0.0f, h.health);
    }
    if (!any) hp = t.health;
    return (hp + t.shield) / rate;
}

bool CombatSystem::sticky(const Unit& u, const Unit& t, uint32_t frame) const {
    // Is_Target_Sticky 0x569000 (CU8F_T04_T06_RE §1.2) [H]. Threshold = the owner's TD +0x158 (spawn 0.0); only
    // a negative value is replaced by the type's Targeting_Stickiness_Time_Threshold, read now (a TEAM owner: its first
    // member's type; no member -> not sticky). Time to kill = the target's time-to-dead, or for a TEAM container target
    // the sum of its live members' (team order; none: 0). Sticky <=> time to kill <= threshold. Both halves are pure, so
    // the threshold is taken first [port: same result].
    float threshold = u.stickiness;
    if (threshold < 0.0f) {
        const Unit* src = stickiness_type_unit(u);
        if (!src) return false;
        threshold = desc_of(*src).stickiness_threshold;
    }
    return time_to_kill(t, frame) <= threshold;
}

float CombatSystem::time_to_kill(const Unit& t, uint32_t frame) const {
    float ttk = 0.0f;
    bool container = false;
    if (t.id >= 0) {  // [port] a container target exists only when the container is itself a combat unit
        const auto key = static_cast<uint32_t>(t.id);
        auto it = std::lower_bound(team_members_.begin(), team_members_.end(), std::make_pair(key, ObjectId{-1}));
        for (; it != team_members_.end() && it->first == key; ++it) {
            const Unit* m = unit(it->second);
            if (m == &t || !m || m->team != key) continue;
            container = true;
            if (live(m)) ttk = ttk + time_to_dead(*m, frame);
        }
    }
    return container ? ttk : time_to_dead(t, frame);
}

bool CombatSystem::target_sticky(ObjectId unit_id, ObjectId target) const {
    const Unit* u = unit(unit_id);
    const Unit* t = unit(target);
    return u && t && sticky(*u, *t, frame_);
}

float CombatSystem::time_to_kill(ObjectId target) const {
    const Unit* t = unit(target);
    return t ? time_to_kill(*t, frame_) : 1.0e18f;
}

}  // namespace alamo::tactical::combat
