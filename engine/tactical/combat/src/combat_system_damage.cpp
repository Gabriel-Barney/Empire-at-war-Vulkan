#include "combat_system_internal.hpp"
#include "alamo/core/x86_int.hpp"

namespace alamo::tactical::combat {

// ================================================================================================
// Take_Damage (section 3.6)
// ================================================================================================

float CombatSystem::diminishing(uint32_t frame, const Unit& v) const {
    // First hit: 999999 frames (TACTICAL_GAPS 3.3) -> past the last point.
    return diminishing_at(static_cast<float>(v.ever_hit ? frame - v.last_hit_frame : 999999u) / static_cast<float>(cfg_.fps));
}

float CombatSystem::diminishing_at(float secs) const {
    if (cfg_.diminishing_firepower.empty()) return 1.0f;
    // OI tactical: natural cubic spline (vf2 0x2c84b0): first x_k > x; none -> last y; k = 0 -> first y.
    const size_t m = dim_x_.size();
    const size_t k = static_cast<size_t>(std::upper_bound(dim_x_.begin(), dim_x_.end(), secs) - dim_x_.begin());
    if (k >= m) return dim_y_[m - 1];
    if (k == 0) return dim_y_[0];
    const float h = dim_x_[k] - dim_x_[k - 1];
    if (!(h > 0.0f)) return dim_y_[k];
    const float a = (dim_x_[k] - secs) / h, b = (secs - dim_x_[k - 1]) / h;
    return a * dim_y_[k - 1] + b * dim_y_[k] + ((a * a * a - a) * dim_y2_[k - 1] + (b * b * b - b) * dim_y2_[k]) * (h * h) / 6.0f;
}

DamageResult CombatSystem::take_damage(const DamageRequest& r, uint32_t frame) { return take_damage_inner(r, frame, 0, 1.0f); }

int32_t CombatSystem::pick_death_clone(const UnitDesc& vd, int32_t key, int32_t sub_key) {
    // Pick_Death_Clone (0x3718f0), index -1 (legacy docs/re/S9_DEATH_CLONE_SHIELDS.md §1.3 [H]): key 1 with a sub-key reads 0x18 +
    // sub-key; one entry -> it; two or more -> one synced Get_Int(0, n - 1); none -> nothing (no draw).
    if (key == kKindNormal && sub_key != -1) key = kDeathCloneSubKeyBase + sub_key;
    int32_t n = 0;
    for (const DeathCloneEntry& c : vd.death_clones)
        if (c.key == key) ++n;
    if (n == 0) return -1;
    int32_t pick = 0;
    if (n >= 2) {
        SimRng* rng = listener_rng();
        pick = rng ? rng->range_int(0, n - 1) : 0;  // [port] no RNG bound: first entry
    }
    for (const DeathCloneEntry& c : vd.death_clones)
        if (c.key == key && pick-- == 0) return c.type;
    return -1;
}

void CombatSystem::kill(Unit& v, ObjectId killer, uint8_t kind, uint32_t frame, int32_t sub_key, bool removal) {
    // Die (0x39bdb0), legacy docs/re/ABILITIES_HARDPOINTS.md 4.9 [H unless tagged].
    if (v.flags & kUnitDead) return;
    // 1. dying flag, health 0, killer
    v.flags |= kUnitDead;
    v.killer = killer;
    v.health = 0.0f;
    hand_over_team(v);  // the team keeps a head from this moment on
    // 2. missile-shield / jammer emitter removal: 0x4d07e0 removes ONE entry (TACTICAL_GAPS §1.7)
    v.emitter_radius = 0.0f;
    if (v.emitter_entries > 0) --v.emitter_entries;
    if (hooks_) hooks_->unit_dying(v.id, frame);
    // 3. death signal 0x25
    DeathEvent ev;
    ev.id = v.id;
    ev.killer = killer;
    ev.kind = kind;
    deaths_.push_back(ev);
    const size_t ei = deaths_.size() - 1;
    ++stats_.deaths;
    // 5. live destroyable hardpoints die in list order: HP_Take_Damage(kind 6, scaled base health). s78n t12 review: not
    //    in a world removal without Die (remove_from_world), which runs only step 7.
    for (uint32_t i = 0; i < v.hp_count && !removal; ++i) {
        Hardpoint& h = hps_[v.hp_begin + i];
        const HardpointDesc& hd = data_->hardpoints[h.desc];
        if (!hd.destroyable || h.destroyed || !(h.health > 0.0f)) continue;
        DamageResult tmp;
        hardpoint_damage(v, h, hd.health * cfg_.hardpoint_health_multiplier, killer, tmp, frame, true);
    }
    // 7. world removal (0x391310): Tactical_Respawn, Destruction_Survivors (OI abilities, TACTICAL_GAPS §1.9)
    death_spawns(v, frame);
    if (removal) return;  // s78n t12 review: no death clone (kind 15), no death projectile, no DeathBehavior draw
    // 8. death clone (tactical modes, kind != 15), legacy docs/re/S9_DEATH_CLONE_SHIELDS.md §1.2 / §1.3 [H]:
    //    key remap (deploying / deployed Deploys walker: 11 for kind 8, else 12; else an active INFECTION: 20), the
    //    existence check (back to the kind when the remapped key has no list; its draw is consumed, its pick dropped),
    //    then the spawn lookup with the Damage_Type sub-key, else key 1, else the dying unit's own type.
    const UnitDesc& vd = desc_of(v);
    if (cfg_.death_clones && kind != kKindNoDeathClone) {
        int32_t key = kind;
        if (deployed_or_deploying(v))  // 0x39a390 (pending or state 0x19; not in a deploy transition)
            key = kind == 8 ? kKindDeployed : kKindDeployedOther;
        else if (v.flags & kUnitInfected)
            key = kKindInfection;
        if (pick_death_clone(vd, key, -1) < 0) key = kind;
        int32_t clone = pick_death_clone(vd, key, sub_key);
        if (clone < 0) clone = pick_death_clone(vd, kKindNormal, -1);
        if (clone < 0) clone = vd.object_type;
        deaths_[ei].death_clone = clone;
        deaths_[ei].clone_key = key;
    }
    // 9. death projectile: one synced Get_Int(0, n - 1) (no draw for n = 1); spawned at the position +
    //    Ranged_Target_Z_Adjust, owned by the dying object's player, along its facing [L].
    if (!vd.death_projectiles.empty()) {
        const auto n = static_cast<int32_t>(vd.death_projectiles.size());
        SimRng* rng = listener_rng();
        const int32_t pick = rng ? rng->range_int(0, n - 1) : 0;  // [port] no RNG bound: first entry
        const int32_t pdi = vd.death_projectiles[static_cast<size_t>(pick)];
        if (pdi >= 0 && static_cast<size_t>(pdi) < data_->projectiles.size()) {
            const ProjectileDesc& pd = data_->projectiles[static_cast<size_t>(pdi)];
            Projectile p;
            p.serial = next_serial_++;
            p.desc = static_cast<uint32_t>(pdi);
            p.shooter = v.id;
            p.owner = v.owner;
            p.pos = Vec3{v.pos.x, v.pos.y, v.pos.z + vd.ranged_target_z_adjust};
            p.dir = normalize(v.facing);
            p.speed = pd.max_speed;
            p.spawn_frame = frame;
            p.damage = pd.damage;
            p.damage_type = pd.damage_type;
            p.kind = pd.damage_kind;
            p.max_travel = pd.max_flight_distance > 0.0f ? pd.max_flight_distance : 0.0f;
            add_projectile(p);
            deaths_[ei].death_projectile = pdi;
        }
    }
    // DeathBehavior Initialise (vf9 0x58cdb0, TACTICAL_GAPS §1.9 [H]; attached after Die [M: the draw comes after the
    // step 7-9 draws]): with Spin_Away_On_Death one synced Get_Float(0, 1); spin away when draw <= the chance.
    // #356: only for a death without a clone. The clone spawn 0x29f270 attaches DEATH to the clone [H], and in practice
    // the spinning wreck is the clone [M] (§1.9), so a death with a clone draws once, in the clone's DeathBehavior
    // (the host's plan_clone_death / corpse path), not here as well.
    if (vd.spin_away_on_death && deaths_[ei].death_clone < 0) {
        SimRng* rng = listener_rng();
        const float u = rng ? rng->range_float(0.0f, 1.0f) : 1.0f;  // [port] no RNG bound: no draw, no spin-away
        deaths_[ei].spin_away = rng != nullptr && u <= vd.spin_away_chance;
    }
}

void CombatSystem::death_spawns(Unit& v, uint32_t frame) {
    // World removal 0x391310 (Die step 7) with obj +0x3a0 bit 0x80 clear (TACTICAL_GAPS §1.9 [H]). The host creates
    // the objects (one id each, SurvivorEvent order); the owner rule is the host's.
    const UnitDesc& vd = desc_of(v);
    if (vd.tactical_respawn_secs > 0.0f && vd.object_type >= 0) {  // 1. delayed creation of the same type
        SurvivorEvent e;
        e.dead = v.id;
        e.type = vd.object_type;
        e.owner = v.owner;
        e.position = v.pos;
        e.facing = v.facing;
        e.respawn = true;
        e.due_frame = frame + static_cast<uint32_t>(trunc_i32(static_cast<float>(cfg_.fps) * vd.tactical_respawn_secs));  // mcx8 t11
        survivor_events_.push_back(e);
    }
    if (vd.destruction_survivors.empty()) return;
    SimRng* rng = listener_rng();
    if (!rng) return;  // [port] outside a tick without a bound RNG: no survivors
    // 2. count = synced Get_Int(Minimum, Maximum)
    const int32_t count = rng->range_int(vd.survivor_count.min, vd.survivor_count.max);
    const float total = vd.destruction_survivors.back().second;
    for (int32_t i = 0; i < count; ++i) {
        // 3. two inline synced draws per survivor (0x378cb0): spawn when u >= 1 - total; v in [0, total] picks the first
        //    entry with cumulative weight >= v (binary search 0x378b70).
        const float u = rng->inline_unit_float();
        const float pick = rng->inline_unit_float() * total;
        if (!(u >= 1.0f - total)) continue;
        const auto it = std::lower_bound(vd.destruction_survivors.begin(), vd.destruction_survivors.end(), pick,
                                         [](const std::pair<int32_t, float>& a, float x) { return a.second < x; });
        if (it == vd.destruction_survivors.end() || it->first < 0) continue;
        SurvivorEvent e;
        e.dead = v.id;
        e.type = it->first;
        e.owner = v.owner;
        e.position = v.pos;
        e.facing = v.facing;
        survivor_events_.push_back(e);
    }
}

void CombatSystem::hull_damage(Unit& v, float x, ObjectId source, DamageResult& out, uint32_t frame, uint8_t kind,
                               int32_t sub_key) {
    // Apply_Hull_Damage (0x3ab890).
    if (v.flags & kUnitDead) return;
    const UnitDesc& vd = desc_of(v);
    // Fire ignition (4.8): a combustible victim hit with kind 7 that is not burning ignites instead.
    if (vd.combustible && kind == kKindFire && !v.burning) {
        // OI abilities: BURNING (0x2d) attach. Interval 30 (TACTICAL_GAPS §1.8 [H]); base Initialise (§6.4): first due
        // frame = now + synced Get_Int(0, 29). burn_countdown holds the due frame.
        v.burning = 1;
        SimRng* rng = listener_rng();
        const int32_t first = rng ? rng->range_int(0, kBurningInterval - 1) : 0;  // [port] no RNG bound: due at once
        v.burn_countdown = static_cast<int32_t>(frame) + first;
        out.to_hull = 0.0f;
        return;
    }
    const float old = v.health;
    v.health = old - x;
    out.to_hull = x;
    if (vd.damaged_smoke) {  // Damaged_Smoke_Asset_Name at 75 % / 50 % crossed downward [H]
        const float mh = unit_max_hull(v);
        for (const uint8_t pct : {uint8_t{75}, uint8_t{50}}) {
            const float t = mh * (static_cast<float>(pct) / 100.0f);
            if (old > t && v.health <= t) {
                SmokeEvent e;
                e.id = v.id;
                e.percent = pct;
                smoke_events_.push_back(e);
            }
        }
    }
    out.hull_lost = old - (v.health > 0.0f ? v.health : 0.0f);  // A1_READINGS §30.2: the clamped hull loss
    if (v.health <= 0.0f) {
        if (v.flags & kUnitCannotDie) {
            v.health = old > 1.0f ? old : 1.0f;  // max(1, old)
            out.hull_lost = 0.0f;
        } else {
            kill(v, source, kind, frame, sub_key);
            out.killed = true;
        }
    }
}

void CombatSystem::hardpoint_damage(Unit& v, Hardpoint& h, float x, ObjectId source, DamageResult& out, uint32_t frame,
                                    bool owner_dying, int32_t sub_key) {
    // HP_Take_Damage (0x387f50): destroyable, health > 0, amount > 0; subtract with NO clamp.
    if (!(h.health > 0.0f) || !(x > 0.0f)) return;
    h.health = h.health - x;
    out.to_hardpoint = x;
    if (h.health > 0.0f) return;
    h.destroyed = 1;  // HP_Check_Destroyed; not reversible, never repaired
    const HardpointDesc& hd = data_->hardpoints[h.desc];
    bool last = true;  // no functioning hardpoint of the kind remains (destroyed / disabled do not count)
    for (uint32_t i = 0; i < v.hp_count; ++i) {
        const Hardpoint& o = hps_[v.hp_begin + i];
        if (!hp_out(o) && data_->hardpoints[o.desc].kind == hd.kind) last = false;
    }
    // Set_System_Online(hp, 0, destroyed = 1) (0x384d00): combat + ability side, special-weapon flag.
    const auto index = static_cast<uint32_t>(&h - &hps_[v.hp_begin]);
    set_system_online(v, index, false, true, frame);
    HardpointEvent ev;
    ev.owner = v.id;
    ev.index = index;
    ev.kind = hd.kind;
    ev.owner_dying = owner_dying;
    ev.last_of_kind = last;
    ev.explosion_type = hd.death_explosion_type;
    ev.breakoff_type = hd.death_breakoff_type;
    hp_events_.push_back(ev);
    if (!owner_dying && desc_of(v).destroy_when_all_hardpoints_destroyed && !(v.flags & kUnitDead)) {
        bool any_live = false;
        for (uint32_t i = 0; i < v.hp_count; ++i) {
            const Hardpoint& o = hps_[v.hp_begin + i];
            if (!o.destroyed && data_->hardpoints[o.desc].destroyable) any_live = true;
        }
        if (!any_live) hull_damage(v, v.health, source, out, frame, kKindNormal, sub_key);  // hull set to 0 -> the hull path kills [H]
    }
}

bool CombatSystem::damage_gates(Unit& v, const DamageRequest& r, uint32_t frame) {
    // s78n t12 (HERO_CLASH §8.4.1, Take_Damage 0x3a9e30 in code order). Steps 5 - 7 stop the hit before any clear:
    // 5. 0x3aa1be the +0x37d invulnerability (kinds other than 0 / 13; OI abilities: INVULNERABLE 0x4b is invuln_end);
    // 6. 0x3aa1db Immune_To_Damage; 7. 0x3aa1e8 a garrisoned / hidden victim (+0x3a7) - it takes no damage of any kind.
    const uint8_t k = r.kind;
    if ((v.flags & kUnitInvulnerable) && k != kKindDebug && k != kKindVehicleThief) return false;
    if (v.invuln_end > frame && k != kKindDebug && k != kKindVehicleThief) return false;
    if (desc_of(v).immune_to_damage) return false;
    if (v.flags & kUnitContained) return false;
    // 8. 0x3aa20e the victim's incognito bit (+0x3a1 & 0x10) goes when a source is given and that source is not a
    // projectile, or is a projectile whose target is this victim (a splash or stray hit keeps it; the projectile's own
    // target loses it even when the shooter is gone). No weapon / targeting test on the source.
    if ((v.flags & kUnitIncognito) && (r.source_is_projectile ? r.projectile_target == v.id : r.source != kNoObject))
        v.flags &= ~kUnitIncognito;
    return true;
}

DamageResult CombatSystem::take_damage_inner(const DamageRequest& r, uint32_t frame, int depth, float team_scale) {
    DamageResult out;
    Unit* vp = unit(r.victim);
    if (vp && (vp->flags & kUnitDead)) {
        // s78n t12 (HERO_CLASH §8.4.1): retail has no live test before step 15, so a hit on a dead victim that is still
        // in the table runs the gates and both incognito clears. [port] nothing else of the call runs for it (no
        // redirect, no multiplier, no damage).
        if (damage_gates(*vp, r, frame)) {
            Unit* s = unit(r.source);
            if (s && (r.source_is_projectile || (s->flags & kUnitIncognito))) s->flags &= ~kUnitIncognito;
        }
        return out;
    }
    if (!vp || !live(vp)) return out;  // #21: live() tests null too, out of the analyzer's sight
    Unit& v = *vp;
    const UnitDesc& vd = desc_of(v);
    // 1. parent container takes the damage when alive [M]
    if (v.damage_parent != kNoObject && depth < 4) {
        const Unit* pc = unit(v.damage_parent);
        if (live(pc)) {
            DamageRequest r2 = r;
            r2.victim = pc->id;
            r2.hardpoint = -1;
            return take_damage_inner(r2, frame, depth + 1, team_scale);
        }
    }
    // 2. teams [H]. No mode gate in §3.6, so space squadrons count too (vanilla Luke_XWing / TIE_Prototype carry
    // Redirect_Damage_To_Teammates): damage_team = team, or a space squadron member's squadron.
    const uint32_t dteam = v.damage_team;
    if (!r.no_team && dteam != 0 && (vd.redirect_damage_to_teammates || vd.share_damage_with_teammates) && depth < 4) {
        uint32_t count = 0;
        for (const Unit& m : units_)
            if (m.damage_team == dteam && !(m.flags & kUnitDead)) ++count;
        if (vd.redirect_damage_to_teammates && count > 1) {
            const float recipients = static_cast<float>(count - 1);
            const float each = r.amount / recipients;
            const float share = 1.0f / recipients;
            for (size_t i = 0; i < units_.size(); ++i) {
                const Unit& m = units_[i];
                if (m.damage_team != dteam || (m.flags & kUnitDead) || m.id == v.id) continue;
                DamageRequest r2 = r;
                r2.victim = m.id;
                r2.amount = each;
                r2.hardpoint = -1;
                r2.no_team = true;
                r2.self_origin = r.self_origin || r.source == v.id;  // a self hit passed on stays a self hit
                take_damage_inner(r2, frame, depth + 1, share);
            }
            out.applied = true;
            return out;
        }
        if (vd.share_damage_with_teammates) {
            const float self_max = unit_max_hull(v);
            if (self_max > 0.0f) {
                for (size_t i = 0; i < units_.size(); ++i) {
                    const Unit& m = units_[i];
                    if (m.damage_team != dteam || (m.flags & kUnitDead)) continue;
                    DamageRequest r2 = r;
                    r2.victim = m.id;
                    const float member_max = unit_max_hull(m);
                    r2.amount = member_max * r.amount / self_max;
                    r2.no_team = true;
                    r2.self_origin = r.self_origin || r.source == v.id;  // s78n t19
                    if (m.id != v.id) r2.hardpoint = -1;
                    take_damage_inner(r2, frame, depth + 1, member_max / self_max);
                }
                out.applied = true;
                return out;
            }
        }
    }
    // 3. gates and the incognito clears. s78n t12 (HERO_CLASH §8.4.1, retail order): steps 5 - 7 (the invulnerability,
    // Immune_To_Damage and garrisoned gates: no clear, no damage) and step 8 (the victim's clear) are damage_gates.
    const uint8_t k = r.kind;
    if (!damage_gates(v, r, frame)) return out;
    float x = r.amount;
    const float take = mult(v, ModKind::TakeDamage);
    x = x * take;  // 4 (retail step 9)
    // 5 (retail step 10), the source: a projectile's shooter when it resolves (a dead-this-tick shooter still counts
    // until the flush [M]) loses its incognito bit and its CAUSE_DAMAGE applies whether or not it had the bit; a
    // non-projectile source only when it has the bit - cleared, then CAUSE_DAMAGE. The victim's clear ran first, so a
    // self hit (source == victim, not a projectile) gets no CAUSE_DAMAGE. kUnitSkipTargeting is not read here any more.
    // s78n t13 (§8.4.1 step 10, side finding): the same branch sets the diminishing-firepower allow flag := the
    // source's ALLOW_TARGET_DIMINISHING_FIREPOWER (0x397f60(S, 3), default true). Every other hit (no source, a shooter
    // that is gone, a plain non-projectile source) leaves it false.
    Unit* const src = unit(r.source);
    float cause = 1.0f;
    bool dim_allowed = false;
    if (src && (r.source_is_projectile || (src->flags & kUnitIncognito))) {
        src->flags &= ~kUnitIncognito;
        cause = mult(*src, ModKind::CauseDamage);
        x = x * cause;
        dim_allowed = src->ability_state.flag[kFlagAllowDiminishingFirepower] != 0;
    }
    if (v.flags & kUnitInBaseShield) x = x * cfg_.base_shield_vulnerability;  // 6
    // 7 diminishing firepower (retail step 11). s78n t13 (HERO_CLASH §8.4.1, TACTICAL_GAPS §3.3): only for kind 1 and only
    // when step 10 set the allow flag - a projectile with a found shooter, or an incognito non-projectile source. The
    // victim's last-hit stamp (+0x304) is written only then, and here: before the damage-enabled gate, the listeners and
    // the health test (the factor is read first, then the stamp).
    if (k == kKindNormal && dim_allowed) {
        x = x * diminishing(frame, v);
        v.ever_hit = 1;
        v.last_hit_frame = frame;
    }
    if (v.flags & kUnitUnderConstruction) x = x * cfg_.under_construction_damage_multiplier;  // 8
    if (v.flags & kUnitRetreating) x = x * player(v.owner).retreat_damage_mod;               // 9 (per faction)
    // s78n t12 (retail step 12, 0x3aa3a8): the damage-enabled gate comes after the clears and the multipliers.
    if (!cfg_.damage_enabled && k != kKindDebug && k != 8 && k != kKindVehicleThief) return out;
    out.applied = true;
    // 10 hardpoint name = r.hardpoint
    int32_t hp_index = r.hardpoint;
    // 11 lucky shot (S9 hook): consumed on the hit, x its CAUSE_DAMAGE multiplier; a hull hit moves
    //    to the hardpoint closest to the impact.
    if (hooks_ && r.source != kNoObject) x = x * hooks_->lucky_shot(r.source, v.id, hp_index, r.impact, r.has_impact);
    // 12 Get_Damage_Multiplier
    const float a1 = src ? mod_r(*src, ModList::Damage) : 0.0f;
    const float ai = (src && player(src->owner).ai) ? player(src->owner).ai_damage_multiplier : 1.0f;
    const float factor = damage_multiplier(a1, mod_r(v, ModList::Defense), ai, cover_factor(v));
    x = x * factor;
    const float sweep_scale = team_scale * take * cause * factor;
    // 13 damage listeners (style Take_Damage special abilities, e.g. Redirect_Blaster) may cancel.
    ListenerShot shot;
    shot.projectile_desc = r.source_is_projectile ? r.projectile_desc : -1;
    if (r.source_is_projectile && r.has_flight) {  // mcx4 t23
        shot.flight = true;
        shot.pos = r.impact;
        shot.dir = r.shot_dir;
        shot.damage = r.shot_damage;
    }
    if (hooks_ && hooks_->damage_listener(v.id, r.source, shot, frame, listener_rng())) {
        out.cancelled = true;
        out.after_multipliers = 0.0f;
        return out;
    }
    out.after_multipliers = x;
    // 14-16 shields, armor, hull [H]
    uint16_t hull_armor = vd.armor_type;
    if (v.ability_state.armor_override != kNoTypeId) hull_armor = v.ability_state.armor_override;  // active, slot 1 before slot 0 [M]
    const float sf = data_->damage.factor(r.damage_type, vd.shield_armor_type);
    const float hf = data_->damage.factor(r.damage_type, hull_armor);
    out.hull_armor_factor = hf;
    const ProjectileDesc* pd = (r.source_is_projectile && r.projectile_desc >= 0 &&
                                static_cast<size_t>(r.projectile_desc) < data_->projectiles.size())
                                   ? &data_->projectiles[static_cast<size_t>(r.projectile_desc)]
                                   : nullptr;
    const float sx = x * sf;
    // 15a tru1 t02 (TRU1_A A4, 0x56ba20): a hit on a base shield's dome mesh absorbs everything; the generator loses
    // nothing and no state is tested. [M] nothing else runs for it (no damage record: x is 0 from here on in retail).
    if (k != kKindBypassShield && r.hardpoint == kHardpointBaseShieldDome && vd.base_shield && sx > 0.0f) {
        out.absorbed = sx;
        out.shield_absorbed_all = true;  // #367
        return out;
    }
    float absorbed = 0.0f;
    // s78n t26.1 (MOVEMENT §3.2.1 item 6): Shielded_Only_When_Deployed gates the absorb on D (0x39a390)
    if (k != kKindBypassShield && (!vd.shielded_only_when_deployed || deployed_or_deploying(v))) {
        const bool can = !r.source_is_projectile || (pd && pd->does_shield_damage);
        const bool depleted_lockout =
            v.shield_depleted && shield_lockout_active(frame, v.shield_depleted_frame, cfg_.fps, cfg_.depleted_shield_disable_time);
        const bool lockout = depleted_lockout || (hooks_ && hooks_->ion_storm_shields_down(v.id, frame));  // L1: ion storm
        // mcx4 t10 (MCX4_T10_RE_ANSWERS §16, Shield::Absorb 0x549ac0): a hit with damage > 0 on a depleted shield extends
        // the lockout by int(FPS x Depleted_Shield_Damage_Increment) frames when that is > 0 [M: +0x108 is the lockout
        // counter; the port moves the depletion frame], clamped at 0.
        if (can && depleted_lockout && sx > 0.0f) {
            const int32_t add = trunc_i32(static_cast<float>(cfg_.fps) * cfg_.depleted_shield_damage_increment);
            if (add > 0) {
                const int64_t f = static_cast<int64_t>(v.shield_depleted_frame) + add;
                v.shield_depleted_frame = static_cast<uint32_t>(f < 0 ? 0 : (f > 0xffffffffLL ? 0xffffffffLL : f));
            }
        }
        if (can && !lockout && v.shield > 0.0f && sx > 0.0f) {
            absorbed = v.shield < sx ? v.shield : sx;  // min(shield, x)
            v.shield = v.shield - absorbed;
            if (v.shield <= 0.0f) {  // depletion starts the lockout
                v.shield = 0.0f;
                v.shield_depleted = 1;
                v.shield_depleted_frame = frame;
            }
        }
    }
    out.absorbed = absorbed;
    out.shield_absorbed_all = absorbed > 0.0f && absorbed >= sx;  // #367: Take_Damage's flag (shield took all that was left)
    // S9: energy pool absorption (EnergyPool::Absorb 0x56c230, Does_Energy_Damage only) [L: takes
    // min(energy, the unabsorbed rest) in shield-armor space].
    float energy_taken = 0.0f;
    if (pd && pd->does_energy_damage && has_energy_pool(v) && k != kKindBypassShield) {
        const float rest = sx - absorbed;
        if (rest > 0.0f && v.energy > 0.0f) {
            energy_taken = v.energy < rest ? v.energy : rest;
            v.energy = v.energy - energy_taken;
        }
    }
    out.energy_absorbed = energy_taken;
    // cu8f t02 (legacy docs/re/CU8F_T01_T02_T07_RE.md §2.4): any positive absorption ("drained" is not "reached 0") with
    // Projectile_Disables_Engines_When_Power_Drained disables the victim's engines for the projectile's duration.
    if (energy_taken > 0.0f && pd && pd->disables_engines_when_drained && hooks_)
        hooks_->engines_drained(v.id, pd->disable_engines_duration, frame);
    float hx;
    if (sf != 0.0f) {
        hx = (sx - absorbed - energy_taken) / sf * hf;  // back to raw, then hull-armor space
    } else {
        hx = x * hf;  // [L] shield factor 0: nothing to convert back from
    }
    if (pd && !pd->does_hitpoint_damage) hx = 0.0f;
    // S9 t04 (§1.1): the death-clone sub-key = the source projectile's Damage_Type index (-1: not a projectile).
    const int32_t sub_key = pd && pd->damage_type != kNoTypeId ? static_cast<int32_t>(pd->damage_type) : -1;
    // s78n t12 review [port]: a self hit (source == victim: STIM_PACK's 0x3a9e30(V, 1, x, V)) runs every step above
    // with the unit as its own source, as retail does; what retail does with the kill credit and the damage record of
    // such a hit is not in the spec, so both stay as they were while the hit was sourceless - a self kill has no killer
    // and the damage event names no source (final-blow player, story "destroyed by", DAMAGE_TRACKING unchanged).
    // the same for the teammates a self hit is redirected to / shared with (DamageRequest::self_origin).
    const ObjectId credit = r.source == v.id || r.self_origin ? kNoObject : r.source;
    // 17 hardpoint routing: a named live destroyable hardpoint takes everything; a named dead destroyable one swallows the
    //    hit (TACTICAL_COMBAT §2.9 Q1 step 5: neither hardpoint nor hull; the shield part stays absorbed); a
    //    named non-destroyable one -> hull.
    if (hp_index >= 0 && static_cast<uint32_t>(hp_index) < v.hp_count) {
        Hardpoint& h = hps_[v.hp_begin + static_cast<uint32_t>(hp_index)];
        if (data_->hardpoints[h.desc].destroyable) {
            if (!hp_dead(h)) hardpoint_damage(v, h, hx, credit, out, frame, false, sub_key);
            track_damage(v, absorbed + out.to_hardpoint, frame);
            record_damage(r, v, src, hp_index, out, frame, sweep_scale);
            return out;
        }
    }
    // 18 hull
    hull_damage(v, hx, credit, out, frame, k, sub_key);
    track_damage(v, absorbed + hx, frame);
    record_damage(r, v, src, -1, out, frame, sweep_scale);
    return out;
}

void CombatSystem::record_damage(const DamageRequest& r, const Unit& v, const Unit* src, int32_t hp, const DamageResult& out,
                                 uint32_t frame, float sweep_scale) {
    DamageEvent e;
    e.sweep_scale = sweep_scale;
    e.victim = v.id;
    // s78n t12 review [port]: a self hit is recorded without a source (see above); also its team shares
    const bool self = r.source == v.id || r.self_origin;
    e.source = self ? kNoObject : r.source;
    e.source_owner = src && !self ? src->owner : -1;
    e.source_is_projectile = r.source_is_projectile;
    e.projectile_desc = r.projectile_desc;
    e.kind = r.kind;
    e.hardpoint = hp;
    e.after_multipliers = out.after_multipliers;
    e.absorbed = out.absorbed;
    e.energy_absorbed = out.energy_absorbed;
    e.to_hardpoint = out.to_hardpoint;
    e.to_hull = out.to_hull;
    e.hull_lost = out.hull_lost;
    e.killed = out.killed || (v.flags & kUnitDead) != 0;
    e.frame = frame;
    damage_events_.push_back(e);
}

// ================================================================================================
// upkeep (shields, hull <-> hardpoint coupling)
// ================================================================================================

void CombatSystem::upkeep_unit(Unit& u, uint32_t frame) {
    if (u.flags & kUnitDead) return;
    const UnitDesc& ud = desc_of(u);
    const float C = cfg_.hull_vs_hardpoints_constraint;
    if (u.hp_count) {
        u.turret_turn = turret_turn_of(u);
        const float maxh = unit_max_hull(u);
        // Hull cap (0x3a6b80, types with +0xa8 only): hull fraction <= min(1, hardpoint fraction + C).
        if (ud.destroy_when_all_hardpoints_destroyed && maxh > 0.0f) {
            float cap = hp_fraction(u) + C;
            if (cap > 1.0f) cap = 1.0f;
            if (cap > 0.0f && u.health / maxh > cap) u.health = cap * maxh;
        }
        // Hardpoint cap (0x3a76b0): excess = (hp fraction - min(1, hull fraction + C)) x T, T = sum
        // of difficulty-scaled base health (no modifiers); each live hardpoint loses health_i / T x excess.
        float T = 0.0f;
        for (uint32_t i = 0; i < u.hp_count; ++i) {
            const HardpointDesc& hd = data_->hardpoints[hps_[u.hp_begin + i].desc];
            if (hd.destroyable) T = T + hd.health * cfg_.hardpoint_health_multiplier;
        }
        if (T > 0.0f && maxh > 0.0f) {
            float hull_cap = u.health / maxh + C;
            if (hull_cap > 1.0f) hull_cap = 1.0f;
            const float excess = (hp_fraction(u) - hull_cap) * T;
            if (excess > 0.0f) {
                for (uint32_t i = 0; i < u.hp_count; ++i) {
                    Hardpoint& h = hps_[u.hp_begin + i];
                    if (h.destroyed || !data_->hardpoints[h.desc].destroyable) continue;
                    h.health = h.health - h.health / T * excess;
                }
            }
        }
    }
    // Shield regeneration (0x5494b0 / 0x549250).
    if (ud.shield_points > 0.0f) {
        u.shield_regen_countdown -= 1;
        if (u.shield_regen_countdown <= 0) {
            u.shield_regen_countdown = std::max<int32_t>(
                1, shield_regen_interval_frames(cfg_.fps, mult(u, ModKind::ShieldRegenInterval), cfg_.shield_recharge_interval_secs));
            uint32_t gens = 0, live_gens = 0;
            for (uint32_t i = 0; i < u.hp_count; ++i) {
                const Hardpoint& h = hps_[u.hp_begin + i];
                if (data_->hardpoints[h.desc].kind != HardpointKind::ShieldGenerator) continue;
                ++gens;
                if (!h.destroyed) ++live_gens;
            }
            const float frac = gens ? static_cast<float>(live_gens) / static_cast<float>(gens) : 1.0f;
            const float amount = ud.shield_refresh_rate * mult(u, ModKind::ShieldRegen) * frac;
            const bool lockout = u.shield_depleted &&
                                 shield_lockout_active(frame, u.shield_depleted_frame, cfg_.fps, cfg_.depleted_shield_disable_time);
            // cmb3 t07 (TACTICAL_COMBAT §3.7 [H], 0x549250): no base-power test (Shield_Requires_Base_Power is read only
            // by the base shield 0x56bb00); the regeneration is skipped while regen is blocked (TD +0x131) or the unit's
            // ION_STUN_EFFECT is running (its disable counter +0x3c is 0 from the stun's apply to its end). The port's ion
            // stun window (ion_stun_end) stands in for that behaviour's counter; only units with the behaviour are stunned
            // (#92, ion_stun_unit), so it is never set on a unit without one.
            const bool ion_stunned = u.ion_stun_end > frame;
            if (!u.regen_blocked && !ion_stunned) {
                const float next = shield_regen_step(u.shield, amount, unit_max_shield(u), lockout, cfg_.depleted_shield_regen_cap);
                if (has_energy_pool(u) && next > u.shield) {
                    // S9 shield exchange (0x56be20): x points cost x * EnergyToShieldExchangeRate, all or nothing.
                    const float cost = (next - u.shield) * cfg_.energy_to_shield_exchange_rate;
                    if (u.energy >= cost) {
                        u.energy = u.energy - cost;
                        u.shield = next;
                    }
                } else {
                    u.shield = next;
                }
            }
        }
    }
    // S9 energy pool regeneration (EnergyPoolBehavior 0x56bfd0 / 0x56c030) [H].
    if (has_energy_pool(u)) {
        u.energy_countdown -= 1;
        if (u.energy_countdown <= 0) {
            u.energy_countdown = std::max<int32_t>(
                1, shield_regen_interval_frames(cfg_.fps, mult(u, ModKind::EnergyRegenInterval), cfg_.energy_recharge_interval_secs));
            if (ud.requires_base_power && !has_base_power(u.owner)) {  // OI abilities: the base-power list (§7.3)
                u.energy = 0.0f;
            } else if (!u.regen_blocked) {
                float e = u.energy + ud.energy_refresh_rate * mult(u, ModKind::EnergyRegen);
                const float mx = unit_max_energy(u);
                if (e < 0.0f) e = 0.0f;
                if (e > mx) e = mx;
                u.energy = e;
            }
        }
    }
}

float CombatSystem::unit_max_energy(const Unit& u) const {
    return apply_bonus(desc_of(u).energy_capacity, mod_r(u, ModList::MaxEnergy));  // 0x372320
}

void CombatSystem::burning_service(Unit& u, uint32_t frame) {
    // BurningBehavior (0x6241b0): Take_Damage(kind 7, Burning_Damage_Per_Second) [H] once per service; OI abilities:
    // serviced every 30 frames (vtable +0x28 = 0x1e, TACTICAL_GAPS §1.8 [H]); burns until death [M].
    if (!u.burning || (u.flags & kUnitDead)) return;
    if (static_cast<int32_t>(frame) < u.burn_countdown) return;  // burn_countdown = due frame
    u.burn_countdown = static_cast<int32_t>(frame) + kBurningInterval;
    DamageRequest r;
    r.victim = u.id;
    r.amount = desc_of(u).burning_damage_per_second;
    r.kind = kKindFire;
    take_damage(r, frame);
}

void CombatSystem::infect(Unit& v, int32_t desc, int32_t player, ObjectId source, uint32_t frame) {
    // cu8f t06 (CU8F_T04_T06_RE §3.5 [H]; projectile hit 0x4cb280 / spread 0x636ae0): attach INFECTION (behaviour factory
    // 0x4c3520) to a victim without it, or resume it (vfunc +0xb8: counter - 1, floored at 0); then the victim's pack
    // (obj +0x218) takes the infector's data: frames left = int(FPS x Duration_Of_Infection) (full), its parameters (the
    // infector type's InfectionDesc: mask, distance, DPS, Seconds_To_Infect), the infecting player and source.
    (void)frame;
    if (v.flags & kUnitDead) return;
    if (!v.infect_attached) {
        v.infect_attached = 1;
        v.infect_suspend = 0;
    } else if (v.infect_suspend != 0) {
        --v.infect_suspend;
    }
    v.infect_desc = desc >= 0 && static_cast<size_t>(desc) < data_->units.size() ? desc : -1;
    v.infect_player = player;
    v.infect_source = source;
    v.infect_left = 0;
    if (v.infect_desc >= 0)
        v.infect_left = trunc_i32(static_cast<float>(cfg_.fps) *
                                  data_->units[static_cast<size_t>(v.infect_desc)].infection.duration_secs);
    if (v.infect_suspend == 0) v.flags |= kUnitInfected;
}

void CombatSystem::infection_service(Unit& u, uint32_t frame, SimRng& rng) {
    // INFECTION service (vf6 0x636e80, interval 1), cu8f t06 (CU8F_T04_T06_RE §3.5 [H]). a parameterless
    // behaviour (flag only: spawned / set infected, no infector pack) is serviced too, as the pack it has: frames left 0
    // (no Duration_Of_Infection written; the pack ctor's value [L] taken as 0), so its first service makes the frame % 60
    // draw like any other and then suspends it (expiry) before any damage or spread.
    if (!u.infect_attached || u.infect_suspend != 0 || (u.flags & kUnitDead)) return;
    if (u.flags & kUnitContained) return;  // nothing while garrisoned (+0x3a7)
    // Coughing SFX: on frames with frame % 60 == 0 one synced Get_Int(0, 4), the sound on 0 (presentation: #688, the
    // host plays the type's SFXEvent_Cough_Override, else Unit_Infantry_Coughing, at the unit).
    if (frame % 60u == 0u && rng.range_int(0, 4) == 0) cough_events_.push_back(u.id);
    // Frames left -= 1; at <= 0 the behaviour suspends itself (the cure: expiry) and its particle goes.
    if (--u.infect_left <= 0 || u.infect_desc < 0) {  // an empty pack: no DPS, no mask (nothing to damage or spread)
        if (u.infect_left <= 0) suspend_infection(u.id);
        return;
    }
    const InfectionDesc& in = data_->units[static_cast<size_t>(u.infect_desc)].infection;
    DamageRequest r;  // Take_Damage(kind 0x14, DPS / FPS) every frame
    r.victim = u.id;
    r.amount = in.damage_per_second / static_cast<float>(cfg_.fps);
    r.kind = kKindInfection;
    r.source = u.infect_source;
    take_damage(r, frame);
    // Spread 0x636ae0 (the mask's only reader): every player in index order (allies and the infector's own included), that
    // player's objects within Distance_To_Infect (XY) of the infected unit ([port] ascending id for the radius query).
    // A candidate counts when its TD +0x114 != NOW and it passes 0x6cc790: not this unit, not dying / removed, not a
    // projectile, has a locomotor, has a model (obj +0x2a0 non-null; UnitDesc::has_model), not garrisoned, and
    // its type CategoryMask & Infection_CategoryMask != 0. Actively infected: its counter := 0. Else the consecutive-frame
    // counter (+0x118 += 1 when +0x114 = NOW - 1, else 0; +0x114 := NOW); at count >= FPS x Seconds_To_Infect it is infected with a copy
    // of this pack (duration full) and its counter := 0.
    const float r2 = in.distance_to_infect * in.distance_to_infect;
    const float need = static_cast<float>(cfg_.fps) * in.seconds_to_infect;
    const auto np = static_cast<int32_t>(players_.size());
    for (int32_t p = 0; p < np; ++p) {
        for (Unit& c : units_) {
            if (c.owner != p || &c == &u || c.infect_seen == frame) continue;
            if (c.flags & (kUnitDead | kUnitContained)) continue;
            const UnitDesc& cd = desc_of(c);
            if (!cd.has_locomotor || !cd.has_model || (cd.category_mask & in.category_mask) == 0) continue;
            if (distance2_xy(u.pos, c.pos) > r2) continue;
            if (c.infect_attached && c.infect_suspend == 0) {
                c.infect_count = 0;
                continue;
            }
            c.infect_count = c.infect_seen != 0xFFFFFFFFu && c.infect_seen + 1u == frame ? c.infect_count + 1 : 0;
            c.infect_seen = frame;
            if (static_cast<float>(c.infect_count) < need) continue;
            infect(c, u.infect_desc, u.infect_player, u.infect_source, frame);
            c.infect_count = 0;
        }
    }
}

void CombatSystem::converted_decay(Unit& u, uint32_t frame, SimRng& rng) {
    // GameObject::Update (0x3a6b80) step 7 (4.10) [H]; draw bounds +-d/10 [M].
    if (!(u.flags & kUnitConverted) || (u.flags & kUnitDead)) return;
    const float t = desc_of(u).converted_die_time;
    if (!(t > 0.0f)) return;
    const float d = unit_max_hull(u) / t / static_cast<float>(cfg_.fps);
    const float draw = rng.range_float(-(d / 10.0f), d / 10.0f);  // one synced Get_Float per frame
    if (d + draw > 0.0f) {
        DamageResult tmp;
        hull_damage(u, d + draw, kNoObject, tmp, frame, kKindConvertedDecay);
    }
}

}  // namespace alamo::tactical::combat
