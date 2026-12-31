#include "combat_system_internal.hpp"

#include <format>

#include "alamo/core/visual_log.hpp"

namespace alamo::tactical::combat {

// ================================================================================================
// targeting (section 2)
// ================================================================================================

bool CombatSystem::unit_can_attack(const Unit& u) const {
    if (desc_of(u).weapon_projectile >= 0) return true;
    for (uint32_t i = 0; i < u.hp_count; ++i) {
        const Hardpoint& h = hps_[u.hp_begin + i];
        if (!hp_out(h) && is_weapon(data_->hardpoints[h.desc].kind)) return true;
    }
    return false;
}

CombatSystem::TurretTurn CombatSystem::turret_turn_of(const Unit& u) const {
    TurretTurn turn;
    if (!hooks_) return turn;
    for (uint32_t i = 0; i < u.hp_count; ++i) {
        if (!data_->hardpoints[hps_[u.hp_begin + i].desc].on_unit_turret) continue;
        if (const float yaw = hooks_->turret_yaw(u.id); yaw != 0.0f) dmath::sincos(yaw / kRadToDeg, turn.sin, turn.cos);
        break;
    }
    return turn;
}

Vec3 CombatSystem::undo_turret(const Unit& u, const HardpointDesc& hd, TurretTurn turn, Vec3 p) const {
    if (!hd.on_unit_turret || (turn.sin == 0.0f && turn.cos == 1.0f)) return p;
    const UnitDesc& ud = desc_of(u);
    const Vec3 o = local_to_world(u, ud.turret_mount.pivot);
    const Vec3 k = local_to_world(u, ud.turret_mount.axis) - u.pos;
    const Vec3 v = p - o;
    const Vec3 across{k.y * v.z - k.z * v.y, k.z * v.x - k.x * v.z, k.x * v.y - k.y * v.x};
    return o + v * turn.cos - across * turn.sin + k * (dot(k, v) * (1.0f - turn.cos));
}

bool CombatSystem::in_cone(const Unit& a, const Hardpoint& h, Vec3 aim, TurretTurn turn) const {
    // HP_In_Fire_Cone (0x383ba0), TACTICAL_COMBAT §2.9 Q2 step 5: not a turret: the point in the fire bone's world frame,
    // |yaw| (wrapped) <= Fire_Cone_Width / 2 and |pitch| <= Fire_Cone_Height / 2; turret: the point in the attachment-bone
    // frame, |yaw + 90| (normalised) <= Turret_Rotate_Extent_Degrees, no elevation limit. refixf t06 [port]: the bone
    // frames are the model's bind-pose bone axes (HardpointDesc::fire_* / attach_*) turned by the unit's yaw (the port's
    // units have no pitch / roll) and, below its Turret_Bone_Name, by the turret's yaw (#1871, #2016; retail reads the
    // bone's current matrix, 0x12d2c0, so the turret's pitch and animated bones move it too: not modelled, nor is the turret
    // of a space unit that moves, which stays at rest; the launch point stays at the bind pose); without a model frame the unit's facing (yaw only) + fire_yaw_deg [L] stands in.
    // A cone of >= 360 x >= 180 (or a turret extent >= 180) passes every point.
    const HardpointDesc& hd = data_->hardpoints[h.desc];
    if (!hd.turret && hd.fire_cone_width >= 360.0f && hd.fire_cone_height >= 180.0f) return true;
    if (hd.turret && hd.turret_rotate_extent >= 180.0f) return true;
    aim = undo_turret(a, hd, turn, aim);
    float fx = a.facing.x, fy = a.facing.y;
    const float len2 = fx * fx + fy * fy;
    if (len2 > 0.0f) {
        const float inv = 1.0f / dmath::sqrt(len2);
        fx = fx * inv;
        fy = fy * inv;
    } else {
        fx = 1.0f;
        fy = 0.0f;
    }
    auto face = [fx, fy](Vec3 l) { return Vec3{l.x * fx - l.y * fy, l.x * fy + l.y * fx, l.z}; };
    if (hd.turret ? hd.has_attach_frame : hd.has_fire_frame) {
        const Vec3 o = local_to_world(a, hd.turret ? hd.attach_offset : hd.bone_a);
        const Vec3 d = aim - o;
        const float lx = dot(d, face(hd.turret ? hd.attach_x : hd.fire_x));
        const float ly = dot(d, face(hd.turret ? hd.attach_y : hd.fire_y));
        if (hd.turret) return abs_f(wrap_deg(dmath::atan2(ly, lx) * kRadToDeg + 90.0f)) <= hd.turret_rotate_extent;
        const float lz = dot(d, face(hd.fire_z));
        const float yaw = dmath::atan2(ly, lx) * kRadToDeg;
        const float pitch = dmath::atan2(lz, dmath::sqrt(lx * lx + ly * ly)) * kRadToDeg;
        return abs_f(yaw) <= hd.fire_cone_width * 0.5f && abs_f(pitch) <= hd.fire_cone_height * 0.5f;
    }
    const Vec3 o = hp_world(a, hd);
    const Vec3 d = aim - o;
    const float lx = d.x * fx + d.y * fy;
    const float ly = d.y * fx - d.x * fy;
    const float yaw = wrap_deg(dmath::atan2(ly, lx) * kRadToDeg - hd.fire_yaw_deg);
    if (hd.turret) return abs_f(yaw) <= hd.turret_rotate_extent;
    const float pitch = dmath::atan2(d.z, dmath::sqrt(lx * lx + ly * ly)) * kRadToDeg;
    return abs_f(yaw) <= hd.fire_cone_width * 0.5f && abs_f(pitch) <= hd.fire_cone_height * 0.5f;
}

void CombatSystem::range_geometry(const Unit& t, Vec3 from, float& d, float& E) const {
    // TACTICAL_GAPS 3.1 slot 43. With LAND_OBSTACLE (obj +0x346 != 0xFF): the aim point starts at the target, steps back
    // toward the attacker in 20-unit steps while its passability cell is occupied by the target (0x59efa0), snaps to
    // the cell grid (the cell centre), E = sqrt(200). [port] the walk stops once it has passed the attacker; a target
    // the host reports without a footprint (ObstacleCell::NoFootprint: not stamped) keeps the half-extent rule.
    if (desc_of(t).land_obstacle && obstacle_cell_) {
        float dx = from.x - t.pos.x, dy = from.y - t.pos.y;
        const float l2 = dx * dx + dy * dy;
        if (!(l2 > 0.0f)) {  // zero offset counts as in range
            d = 0.0f;
            E = 0.0f;
            return;
        }
        Vec3 aim = t.pos;
        Vec3 centre = aim;
        ObstacleCell cell = obstacle_cell_(t.id, aim, centre);
        if (cell != ObstacleCell::NoFootprint) {
            const float len = dmath::sqrt(l2);
            dx = dx / len;
            dy = dy / len;
            for (float walked = 0.0f; cell == ObstacleCell::Occupied && walked <= len; walked = walked + 20.0f) {
                aim.x = aim.x + dx * 20.0f;
                aim.y = aim.y + dy * 20.0f;
                cell = obstacle_cell_(t.id, aim, centre);  // writes the cell centre of the new aim point
            }
            d = distance_xy(from, centre);
            E = 14.142136f;  // sqrt(200)
            return;
        }
    }
    d = distance_xy(from, t.pos);
    E = target_extent(t, from);
}

// The `player` of the candidate that gather() adds for the unit's current target: no player's scan visits it.
static constexpr int32_t kCurrentTarget = -1;

bool CombatSystem::aimable(const Unit& a, const Unit& t) const {
    // Dry-run aim test 0x54a970 [M]: some live weapon hardpoint can aim at the target.
    for (uint32_t i = 0; i < a.hp_count; ++i) {
        const Hardpoint& h = hps_[a.hp_begin + i];
        if (hp_out(h) || !is_weapon(data_->hardpoints[h.desc].kind)) continue;
        if (in_cone(a, h, t.pos)) return true;
    }
    return false;
}

uint16_t CombatSystem::aim_point_count(const Unit& t) const {
    uint16_t n = 0;
    for (uint32_t i = 0; i < t.hp_count; ++i) {
        const Hardpoint& h = hps_[t.hp_begin + i];
        if (!h.destroyed && data_->hardpoints[h.desc].targetable) ++n;
    }
    return n;
}

bool CombatSystem::candidate_ok(const Unit& a, const Unit& t, float range) const {
    // Filters of section 2.3 (all must pass, so their order does not change the result; fog [4] is tested last
    // because it is the most expensive).
    // 1 (kUnitIncognito is +0x3a1 & 0x10 too), 3 (+0x3b4 is kUnitHeroClash)
    if (t.flags & (kUnitSkipTargeting | kUnitIncognito | kUnitDead | kUnitContained | kUnitHeroClash)) return false;
    if (hover_refused(a, t)) return false;  // s78n t20 batch 2: a raised hover unit and a melee attacker (Scan_Player)
    const UnitDesc& ad = desc_of(a);
    const UnitDesc& td = desc_of(t);
    if (!td.is_valid_target) return false;  // 2
    if (ad.max_attack_distance <= cfg_.short_range_cutoff && ad.space_layer && td.space_layer &&
        !(ad.space_layer & td.space_layer))
        return false;  // 5
    if (ad.attack_category_restrictions & td.category_mask) return false;  // 6
    // 7: the attacker OR ITS SQUAD LEADER (OI tactical team targeting) has a non-hardpoint weapon or a weapon
    // hardpoint allowed to fire at the target (Does_Weapon_State_Allow_Firing_At 0x384850 in full).
    const Unit* head = team_head(a);
    auto has_weapon = [&](const Unit& s) {
        if (desc_of(s).weapon_projectile >= 0) return true;
        for (uint32_t i = 0; i < s.hp_count; ++i)
            if (hp_state_allows(s, hps_[s.hp_begin + i], &t)) return true;
        return false;
    };
    if (!has_weapon(a) && !(head && has_weapon(*head))) return false;
    // 9: range acceptance (OI tactical, TACTICAL_GAPS 3.1): slot 44 "in max range" = XY distance <= R + E and NOT slot
    // 45 "inside min range" (d <= Targeting_Min_Attack_Distance + E, types with a min distance only); E = the target's
    // footprint half-extent along the line of sight. OR the target is the container's (squad head's) current target
    // (team targeting, filter 9 [H]). S8 t04 (LOB_SOLVER §3.1): a grenade weapon's slot 44 is the lob solver alone (no R,
    // E, FireRange modifier or LAND_OBSTACLE walk); slot 45 is unchanged. Slot 45 is slot 46 in full
    // (min_range_hit: its own E, no aim walk, the nearest-member retest), not slot 43's d / E.
    const ProjectileDesc* gw = grenade_weapon(a);
    const Vec3 ap = scan_pos(a);  // a land team head tests from its container
    float d = 0.0f, E = 0.0f;
    if (!gw) range_geometry(t, ap, d, E);  // OI tactical: + the LAND_OBSTACLE aim walk
    const bool head_target = head && current_target(head->id) == t.id;
    const bool in_max = gw ? lob_in_range(a, *gw, t) : d <= range + E;
    // S8 t17 (FIGHTER_FLYING §4.10 A, last paragraph): beyond R, a formation unit also accepts c when 0x4160a0(F, u, c)
    // != 0 (the formation's response range).
    const auto responds = [&] {
        float rr = 0.0f;
        return (a.flags & kUnitScanQuery) && eng_->has_scan_range() && eng_->scan_range(a.id, t.id, range, rr) != 0;
    };
    if (!in_max && !head_target && !responds()) return false;
    if (!head_target && min_range_hit(t, ap, ad.min_attack_distance)) return false;
    // 10: stealth
    if ((t.flags & kUnitStealthed) && !ad.target_stealth_units && a.owner != t.owner) return false;
    // 4: fully fogged for the attacker's player (FOW_Object_Hidden 0x35f470 with force 1 - TACTICAL_GAPS 5.8: AI
    // players too). The obj +0x343 MARKER exemption (bombing-run markers) is not modelled: no marker objects yet.
    if (target_hidden(a.owner, t.id, true)) return false;
    return true;
}

float CombatSystem::score(const Unit& a, const Unit& t) const {
    const UnitDesc& ad = desc_of(a);
    const UnitDesc& td = desc_of(t);
    if (ad.attack_category_restrictions & td.category_mask) return -1.0f;
    // OI tactical team targeting (2.4 [H]): team members score with their leader's (container's) priority set.
    const Unit* head = team_head(a);
    // OI abilities: the Lua override (data pack +0x160) before the type's set.
    const Unit& src = head ? *head : a;
    const int32_t ps = src.priority_override >= 0 ? src.priority_override : desc_of(src).priority_set;
    if (ps < 0 || static_cast<size_t>(ps) >= data_->priority_sets.size()) return 1.0f;
    return priority_score(data_->priority_sets[static_cast<size_t>(ps)], td.object_type, td.category_mask, td.property_flags);
}

void CombatSystem::gather(uint32_t index, QueryContext& ctx) {
    Unit& u = units_[index];
    std::vector<Candidate>& out = cands_[index];
    out.clear();
    u.needs_scan = 0;
    u.scan_due = 0;
    if (u.flags & kUnitDead) return;
    // Pre-gather opportunity-fire candidates for hardpoints due for a scan this tick (parallel in phase C).
    // Skipped when parallel_units is enabled because phase D itself runs opportunity scans in parallel.
    if (!cfg_.parallel_units) {
        UnitOppCache& oc = opp_cands_[index];
        oc.valid = 0;
        oc.spans.clear();
        oc.items.clear();
        if (cfg_.opportunity_fire && cfg_.weapons_enabled && trees_ && u.hp_count > 0 &&
            !(u.flags & (kUnitIncognito | kUnitInLimbo | kUnitScriptNoFire)) && u.stun_end <= frame_ && !deploy_transition(u)) {
            const float rmult = mod_r(u, ModList::FireRange);
            const auto np_opp = static_cast<int32_t>(std::min<uint32_t>(player_count(), trees_->player_count()));
            oc.facing = u.facing;
            oc.range_mult = rmult;
            oc.priority_override = u.priority_override;
            oc.valid = 1;
            for (uint32_t i = 0; i < u.hp_count; ++i) {
                const Hardpoint& h = hps_[u.hp_begin + i];
                const HardpointDesc& hd = data_->hardpoints[h.desc];
                if (!is_weapon(hd.kind) || hp_out(h) || h.cooldown > 1 || frame_ < h.opp_next_scan) continue;
                const Unit* cur = unit(h.opp_target);
                if (live(cur) && opportunity_valid(u, h, *cur)) continue;
                const uint32_t begin = static_cast<uint32_t>(oc.items.size());
                const float range = fire_range(hd.fire_range, rmult) * 1.1f;
                const Vec3 o = hp_world(u, hd);
                const Aabb box{{o.x - range, o.y - range, o.z - range}, {o.x + range, o.y + range, o.z + range}};
                for (int32_t p = 0; p < np_opp; ++p) {
                    if (!is_enemy(u.owner, p) || !players_[static_cast<size_t>(p)].active) continue;
                    for (EntityHandle eh : trees_->player(static_cast<uint32_t>(p)).query_aabb(box, kSkipDead, ctx)) {
                        const Unit* t = unit(static_cast<ObjectId>(eh));
                        if (!live(t) || !opportunity_valid(u, h, *t)) continue;
                        if (target_hidden(u.owner, t->id, true)) continue;
                        const float s = score(u, *t);
                        if (s == -1.0f) continue;
                        oc.items.push_back(OppCand{t->id, p, s});
                    }
                }
                oc.spans.push_back(OppSpan{i, begin, static_cast<uint32_t>(oc.items.size())});
            }
        }
    }
    if (u.ordered_target != kNoObject) {
        const Unit* o = unit(u.ordered_target);
        // attacking an ordered target: no auto scan [M] (s78n t20 batch 2: unless decide_target drops it, hover_refused)
        if (live(o) && is_enemy(u.owner, o->owner) && !hover_refused(u, *o)) return;
    }
    if (frame_ < u.next_scan) return;
    if (!unit_can_attack(u)) return;  // no TargetingBehavior work without a weapon
    // s78n t05 (HERO_CLASH §8.2, targeting services 0x634810 / 0x633ae0): an incognito unit (+0x3a1 & 0x10) does not
    // auto-acquire. [port] no scan is due, so the scan draws are not made either; an ordered target is kept (above).
    if (u.flags & (kUnitIncognito | kUnitInLimbo)) return;  // a limbo unit does not auto-acquire either
    u.scan_due = 1;
    const float range = fire_range(base_attack_range(u), mod_r(u, ModList::FireRange));
    // Current target kept when still valid and sticky or scored exactly 1.0 (section 2.1).
    bool cur_valid = false;
    if (const Unit* cur = unit(u.auto_target)) {
        cur_valid = live(cur) && is_enemy(u.owner, cur->owner) && candidate_ok(u, *cur, range) && score(u, *cur) != -1.0f;
        if (cur_valid && (u.target_score == 1.0f || sticky(u, *cur, frame_))) return;
    }
    u.needs_scan = 1;
    const Vec3 up = scan_pos(u);  // a land team scans around its container (§2.2 box centre)
    const auto candidate = [&](const Unit& t, int32_t player, float s) {
        Candidate c;
        c.id = t.id;
        c.player = player;
        c.score = s;
        c.fraction = min_health_fraction(t);
        c.dist2 = distance2_xy(up, t.pos);
        c.aim_points = aim_point_count(t);
        c.aimable = (u.hp_count && aimable(u, t)) ? 1 : 0;
        return c;
    };
    // decide_target compares the scan's pick with a still-valid current target, wherever the scan box ends.
    if (cur_valid) {
        const Unit& cur = *unit(u.auto_target);
        out.push_back(candidate(cur, kCurrentTarget, score(u, cur)));
    }
    // Get_Scan_Range 0x566f50 (FIGHTER_FLYING §4.10 A) - R + Rr while the unit's formation answers 0x4160a0(F, u,
    // none) != 0, else R. cmb1 t03 (BKR1 Q8 [H]): on land a kUnitScanQuery unit (one with a formation, not deployed) whose
    // formation does not answer scans R only with a TURRET slot, else 0 (step 4) - and a cube <= 0 scans nothing, so a
    // still-valid current target is kept (the keep / switch step finds no other) and an invalid one is dropped.
    float half = range;
    if ((u.flags & kUnitScanQuery) && eng_->has_scan_range()) {
        float rr = 0.0f;
        if (eng_->scan_range(u.id, kNoObject, range, rr) != 0) {
            if (rr > 0.0f) half = range + rr;
        } else if (cfg_.mode == GameMode::Land) {
            half = desc_of(u).turret ? range : 0.0f;
        }
    }
    if (!(half > 0.0f)) {
        u.needs_scan = cur_valid ? 0 : 1;
        return;
    }
    const Aabb box{{up.x - half, up.y - half, up.z - half}, {up.x + half, up.y + half, up.z + half}};
    const auto np = static_cast<int32_t>(std::min<uint32_t>(player_count(), trees_->player_count()));
    for (int32_t p = 0; p < np; ++p) {
        if (!is_enemy(u.owner, p) || !players_[static_cast<size_t>(p)].active) continue;
        for (EntityHandle h : trees_->player(static_cast<uint32_t>(p)).query_aabb(box, kSkipDead, ctx)) {
            const Unit* t = unit(static_cast<ObjectId>(h));
            if (!live(t) || t == &u) continue;
            if (!candidate_ok(u, *t, range)) continue;
            const float s = score(u, *t);
            if (s == -1.0f) continue;  // 8
            out.push_back(candidate(*t, p, s));
        }
    }
}

bool CombatSystem::clash_allows(ObjectId u, ObjectId x) const {
    const Unit* a = unit(u);
    const Unit* b = unit(x);
    if (x == kNoObject) return true;
    const bool fa = a && (a->flags & kUnitHeroClash);
    const bool fb = b && (b->flags & kUnitHeroClash);
    if (!fa && !fb) return true;  // the callers only ask 0x39a540 when U or X has +0x3b4
    if (!fa || !fb) return false;
    // 0x39a540: the first running clash involving U must also involve X (start order = the manager list).
    for (const auto& [h1, h2] : clash_pairs_)
        if (h1 == u || h2 == u) return h1 == x || h2 == x;
    return false;  // flagged with no clash (the snap quirk, §3.8): nothing may act on it, it acts on nothing
}

bool CombatSystem::lock_holds(const Unit& u, const Unit& t) const {
    // §2.8 B "while locked" [H]: dropped when the target is garrisoned, +0x3b4, stealthed for an attacker
    // without Target_Stealth_Units, or hidden by fog for the attacker's player (0x35f470, force 1). Dying / dead: live().
    if (t.flags & (kUnitContained | kUnitHeroClash)) return false;
    if ((t.flags & kUnitStealthed) && !desc_of(u).target_stealth_units) return false;
    return !target_hidden(u.owner, t.id, true);
}

bool CombatSystem::promote_goal(Unit& u) {
    // §2.8 B steps 2-6 [H]: Formation_Attack_Target(F, &hp, 0) -> 0x5680b0 -> slot 44 && !slot 45 -> Set_Target(t, hp,
    // order 1, lock 1) and every weapon hardpoint HP_Set_Target (update_weapons pushes the current target each frame).
    const Unit* t = unit(u.goal_target);
    if (!live(t)) {  // the dead object's formation goal has become a position
        u.goal_target = kNoObject;
        u.goal_hp = -1;
        return false;
    }
    if (t == &u || !is_enemy(u.owner, t->owner)) return false;  // hostile to the unit's owner (relation table == 1)
    // 0x5680b0 (A1_READINGS §33.2.1): type half (TEAM / Collidable_By_Projectile_Living + Is_Valid_Target,
    // SPECIAL_WEAPON only on a DUMMY_STAR_BASE) from the desc; not garrisoned / hidden (+0x3a7), not dead (+0x3a0 0x40);
    // [port] no transports in battles; +0x3b4 is kUnitHeroClash. kUnitSkipTargeting (the port's untargetable
    // marker) kept.
    if (t->flags & (kUnitSkipTargeting | kUnitDead | kUnitContained | kUnitHeroClash)) return false;
    if (!desc_of(*t).target_test_type) return false;
    float d = 0.0f, E = 0.0f;
    const Vec3 up = scan_pos(u);  // a land team head's pre-check runs from its container
    Vec3 at;
    const bool aimed = space_aim_hardpoint(*t, u.goal_hp, at);  // #1837: slots 44 and 45 get the goal's hard point
    if (aimed) {
        d = distance_xy(up, at);
        E = desc_of(*t).radius;
    } else {
        range_geometry(*t, up, d, E);
    }
    if (const ProjectileDesc* gw = grenade_weapon(u)) {
        if (!lob_in_range(u, *gw, *t)) return false;  // slot 44, grenade weapon (LOB_SOLVER §3.1)
    } else {
        const float range = fire_range(base_attack_range(u), mod_r(u, ModList::FireRange));
        if (!(d <= range + E)) return false;  // slot 44
    }
    if (min_range_hit(*t, up, desc_of(u).min_attack_distance, aimed ? &at : nullptr)) return false;  // slot 45 -> 46
    int32_t hp = -1;
    if (u.goal_hp >= 0 && static_cast<uint32_t>(u.goal_hp) < t->hp_count && !hp_dead(hps_[t->hp_begin + static_cast<uint32_t>(u.goal_hp)]))
        hp = u.goal_hp;  // no goal hardpoint: none pushed (§2.9 Q3; the space formation step fills it in)
    u.ordered_target = t->id;
    ALAMO_VISUAL_LOG(visual_log::line(u.id, "target", {up.x, up.y, up.z}, {t->pos.x, t->pos.y, t->pos.z},
                                     std::format("Locked formation target #{} in range at distance {}", t->id, d)));
    u.ordered_hp = hp;
    u.locked = 1;
    u.auto_target = kNoObject;  // replaces any auto target
    u.auto_hp = -1;
    u.target_score = 0.0f;
    u.aim_target = kNoObject;
    u.aim_hp = -1;
    return true;
}

void CombatSystem::service_space_hardpoint(Unit& u) {
    // TACTICAL_COMBAT §2.9 Q3 [H]: Service_Space (0x633ae0), after the keep / switch step, when TD +0x10 is null or a
    // dead destroyable hardpoint and the unit has a formation: the formation goal's hardpoint when it is not dead, else
    // Choose_Target_Hardpoint(target, unit). Service_Land has no such step. [port] "has a formation" = the unit has an
    // attack goal (the port's movement keeps no formation objects for space; group object orders set the goal).
    if (cfg_.mode != GameMode::Space || u.goal_target == kNoObject) return;
    const bool ord = u.ordered_target != kNoObject && live(unit(u.ordered_target));
    const Unit* t = unit(ord ? u.ordered_target : u.auto_target);
    if (!live(t) || t->hp_count == 0) return;
    int32_t& hp = ord ? u.ordered_hp : u.auto_hp;
    if (hp >= 0 && static_cast<uint32_t>(hp) < t->hp_count && !hp_dead(hps_[t->hp_begin + static_cast<uint32_t>(hp)])) return;
    if (t->id == u.goal_target && u.goal_hp >= 0 && static_cast<uint32_t>(u.goal_hp) < t->hp_count &&
        !hp_dead(hps_[t->hp_begin + static_cast<uint32_t>(u.goal_hp)])) {
        hp = u.goal_hp;
    } else {
        hp = choose_target_hardpoint(u, *t);
    }
}

void CombatSystem::decide(Unit& u, std::vector<Candidate>& cands, uint32_t frame, SimRng& rng) {
    decide_target(u, cands, frame, rng);
    service_space_hardpoint(u);
}

void CombatSystem::decide_target(Unit& u, std::vector<Candidate>& cands, uint32_t frame, SimRng& rng) {
    bool dropped = false;
    if (u.ordered_target != kNoObject) {
        const Unit* o = unit(u.ordered_target);
        // s78n t20 batch 2: Validate_Current_Target 0x567c50 drops a raised hover target of a melee attacker
        if (live(o) && is_enemy(u.owner, o->owner) && !hover_refused(u, *o) && (!u.locked || lock_holds(u, *o))) return;
        u.ordered_target = kNoObject;  // finished order cleared (0x565de0)
        u.ordered_hp = -1;
        u.locked = 0;
        dropped = true;
    }
    // refixf t06 (TACTICAL_COMBAT §2.8 B): the formation's attack goal becomes the locked target inside weapon range,
    // before the scan; a promotion skips the scan of this service. [port: not in the service that dropped a target.]
    if (!dropped && u.goal_target != kNoObject && promote_goal(u)) return;
    if (!u.scan_due) return;
    u.next_scan = next_scan_frame(frame, cfg_.fps, rng);  // synced draw 1
    ++stats_.scans;
    if (!u.needs_scan) return;
    const auto n = static_cast<int32_t>(player_count());
    const int32_t start = rng.range_int(0, n - 1);  // synced draw 2: random start player
    const float thr = cfg_.low_health_threshold;
    const bool has_hp = u.hp_count != 0;
    // s78g t04 (TACTICAL_COMBAT §2.4 correction, §2.10 item 4) [H]: Scan_Player 0x5662b0 starts each visited player with no
    // local best and takes that player's first passing candidate unconditionally; later candidates of the same player use
    // the replacement rule. 0x568a00 replaces its result with every non-null per-player return, so the pick is the local
    // best of the LAST player (cyclic order from the start player) that has a candidate. The early exit (current target
    // scoring exactly 1.0) fires only once that candidate has been accepted as the local best; the scan stops there.
    const auto replaces = [&](const Candidate& c, const Candidate& held) {
        // Replacement rule [H]. Step 2 has NO equality guard (disassembly 0x5668f5): an equal or
        // WORSE score falls through to the aim and XY-distance tie-breaks.
        const bool cl = c.fraction <= thr, hl = held.fraction <= thr;
        if (cl != hl) return cl;
        if (c.score < held.score) return true;
        if (has_hp && c.aimable != held.aimable) return c.aimable != 0;
        return c.dist2 < held.dist2;
    };
    const Candidate* best = nullptr;
    for (int32_t k = 0; k < n; ++k) {
        const int32_t p = (start + k) % n;
        const Candidate* local = nullptr;
        for (const Candidate& c : cands) {
            if (c.player != p) continue;
            if (c.aim_points > 0) rng.range_int(0, static_cast<int32_t>(c.aim_points) - 1);  // HP_Choose_Aim_Point
            if (local && !replaces(c, *local)) continue;
            local = &c;
            if (c.id == u.auto_target && c.score == 1.0f) {  // early exit, after the acceptance
                best = local;
                goto done;
            }
        }
        if (local) best = local;
    }
done:
    // Service_Space 0x633ae0 / Service_Land 0x634810 [H]: a current target that Validate_Current_Target 0x567c50 passed is
    // kept when the scan finds nothing, and gives way to another pick only by the replacement rule (0x567110).
    if (!cands.empty() && cands.front().player == kCurrentTarget && cands.front().id == u.auto_target &&
        (!best || (best->id != u.auto_target && !replaces(*best, cands.front()))))
        return;
    if (best) {
        // S8 t17 (FIGHTER_FLYING §4.10 B, writer 1): a squadron member whose own target is empty when its due scan picks
        // sets the team target 0x406370 - every member's Set_Target. A member that had a target (keep / switch) sets only
        // its own.
        const bool team_pick = u.share_group != kNoObject && u.auto_target == kNoObject;
        // §2.9 Q3: Set_Target fixes the target hardpoint (Choose_Target_Hardpoint); the same target is not re-set.
        if (best->id != u.auto_target) {
            const Unit* bt = unit(best->id);
            ALAMO_VISUAL_LOG(
                if (bt) {
                    const auto count = std::count_if(cands.begin(), cands.end(), [&](const Candidate& c) {
                        return c.player == best->player;
                    });
                    visual_log::line(u.id, "target", {u.pos.x, u.pos.y, u.pos.z}, {bt->pos.x, bt->pos.y, bt->pos.z},
                                     std::format("Auto #{} {} for player {}, score {}, low health {}, dist^2 {}, scan start {}",
                                                 best->id, count == 1 ? "only candidate" : "winner of " + std::to_string(count),
                                                 best->player, best->score, best->fraction <= thr, best->dist2, start));
                });
            u.auto_hp = bt ? choose_target_hardpoint(u, *bt) : -1;
        }
        u.auto_target = best->id;
        u.target_score = best->score;
        u.aim_target = kNoObject;  // Order_Attack(unit, pick, ordered 0) re-aims the hardpoints (§2.8 C)
        u.aim_hp = -1;
        u.acquired = 1;  // OI abilities: Issue_Auto_Target for the acquired target (the autofire driver, abilities)
        if (team_pick) share_target(u, best->id, best->score);
    } else {
        ALAMO_VISUAL_LOG(
            if (u.auto_target != kNoObject)
                visual_log::note(u.id, "target", std::format("Dropped #{}: no valid target in scan", u.auto_target)));
        u.auto_target = kNoObject;
        u.auto_hp = -1;
        u.target_score = 0.0f;
    }
}

int32_t CombatSystem::closest_hardpoint(const Unit& t, Vec3 from, bool targetable_only) const {
    int32_t best = -1;
    float best_d2 = 0.0f;
    for (uint32_t i = 0; i < t.hp_count; ++i) {
        const Hardpoint& h = hps_[t.hp_begin + i];
        const HardpointDesc& hd = data_->hardpoints[h.desc];
        if (hp_dead(h) || (targetable_only && !hd.targetable)) continue;  // 0x394a80: not (destroyable and dead)
        const Vec3 d = hp_world(t, hd) - from;
        const float d2 = dot(d, d);
        if (best < 0 || d2 < best_d2) {
            best = static_cast<int32_t>(i);
            best_d2 = d2;
        }
    }
    return best;
}

int32_t CombatSystem::choose_target_hardpoint(const Unit& a, const Unit& t) const {
    // Choose_Target_Hardpoint (0x394610) [H]: with a priority set, rank = position of the hardpoint's TYPE in
    // Hard_Point_Priorities (excluded = -1: skipped [M]), else 1e18; lowest rank, ties closest 3D.
    if (t.hp_count == 0) return -1;
    const int32_t ps = a.priority_override >= 0 ? a.priority_override : desc_of(a).priority_set;  // OI abilities
    if (ps < 0 || static_cast<size_t>(ps) >= data_->priority_sets.size()) return closest_hardpoint(t, a.pos, true);
    const PrioritySet& set = data_->priority_sets[static_cast<size_t>(ps)];
    // §2.9 Q3: ties by the 3D distance from (shooter x, y, z + Ranged_Target_Z_Adjust).
    const Vec3 from{a.pos.x, a.pos.y, a.pos.z + desc_of(a).ranged_target_z_adjust};
    int32_t best = -1;
    float best_rank = 0.0f, best_d2 = 0.0f;
    for (uint32_t i = 0; i < t.hp_count; ++i) {
        const Hardpoint& h = hps_[t.hp_begin + i];
        const HardpointDesc& hd = data_->hardpoints[h.desc];
        if (!hd.destroyable || hp_dead(h)) continue;
        const float rank = hardpoint_rank(set, static_cast<int32_t>(hd.kind));  // by HardPointType
        if (rank < 0.0f) continue;
        const Vec3 d = hp_world(t, hd) - from;
        const float d2 = dot(d, d);
        if (best < 0 || rank < best_rank || (rank == best_rank && d2 < best_d2)) {
            best = static_cast<int32_t>(i);
            best_rank = rank;
            best_d2 = d2;
        }
    }
    return best;
}

bool CombatSystem::attacking(ObjectId id) const {
    const Unit* u = unit(id);
    if (!live(u)) return false;
    const ObjectId tid = current_target(id);
    const Unit* t = unit(tid);
    return live(t) && u->tstate == 4 && u->ttarget == tid;
}

uint8_t CombatSystem::targeting_state(ObjectId id) const {
    const Unit* u = unit(id);
    if (!u) return 0;
    if (u->tstate == 0) return 0;
    return u->ttarget == current_target(id) ? u->tstate : uint8_t{1};  // another target: Set_Target's state 1
}

bool CombatSystem::needs_turn(ObjectId id) const {
    const Unit* u = unit(id);
    if (!live(u)) return false;
    const Unit* t = unit(current_target(id));
    return live(t) && needs_turn_to(*u, *t);
}

float CombatSystem::turn_step(const Unit& u) const {
    // 0x372560: Max_Rate_Of_Turn x Object_Max_Speed_Multiplier_Land (degrees per frame) [port: the type flag (+0x790 byte 1
    // bit 0) that skips the multiplier is not read].
    return desc_of(u).turn_rate * cfg_.turn_multiplier_land;
}

bool CombatSystem::needs_turn_to(const Unit& u, const Unit& t) const {
    // Slot 48 0x568230 (TACTICAL_COMBAT §3.1.1 "Slot 48") [H]: |wrap(yaw(obj -> target) - obj yaw)| > tol, tol = 0x372560 / 2
    // and 0.01 degrees when that half is >= 90 (0x20af60). Yaws from 0x20acd0 in [0, 360); the difference wrapped to
    // (-180, 180]. A team-container target is replaced by its member nearest the shooter (0x404fc0) [port: the
    // pending-ability member first is not modelled]. s78f t08 [H]: the locomotor is never read, so a unit without one
    // (a weapon structure) is tested too: within the cone it is snapped to the target, outside it holds state 3 (nothing
    // turns it). [port] A turn rate <= 0 (an explicit Max_Rate_Of_Turn 0; the type default is 2.3) never needs to turn
    // (retail: tolerance 0 and no turn step, so only an exact facing would fire).
    const float rate = turn_step(u);
    if (!(rate > 0.0f)) return false;
    float tol = rate * 0.5f;
    if (tol >= 90.0f) tol = 0.01f;
    const Unit& m = lob_member(t, u.pos);
    const float dx = m.pos.x - u.pos.x, dy = m.pos.y - u.pos.y;
    const float to = (dx == 0.0f && dy == 0.0f) ? 0.0f : dmath::atan2(dy, dx) * kRadToDeg;
    const float yaw = dmath::atan2(u.facing.y, u.facing.x) * kRadToDeg;
    return abs_f(wrap_deg(to - yaw)) > tol;
}

void CombatSystem::space_auto_rotate(Unit& u, const Unit& t, ObjectId tid, uint32_t frame) {
    // #1248 (Service_Space 0x633ae0, the in-range branch after the state [H]): the unit turns toward its target when
    //  - Auto_Rotate_For_Space_Targeting (0x140b16dd0) is set, or the target is ordered (vf +0x108 0x566b40: TD +0xf4; the
    //    port's `ordered` of the land service), or the object's hardpoint list (+0x2d0) is missing or empty;
    //  - it has a locomotor (+0x333 != -1);
    //  - it is not moving (0x39ade0: locomotor vf +0x1c0(0), kUnitMoving) [port: retail also turns a moving unit whose
    //    move carries formation flag 0x10 (0x3970c0), measured against the formation's facing - not modelled];
    //  - the locomotor is not suspended (vf +0x210 0x42cd10: the host's turn_in_place hook tests it);
    //  - and the yaw from the unit to the aim point (the target's position, or its targeted hardpoint's bone 0x396ce0)
    //    differs from the unit's yaw by more than 10 degrees (0x20b100 / 0x20b6d0 on the two orientations).
    // Then TD +0x140 := 1 [port: no reader found, not kept] and the locomotor's vf +0x218 turns it in place to that yaw.
    if (!hooks_ || !desc_of(u).has_locomotor || (u.flags & kUnitMoving)) return;
    const bool ordered = u.ordered_target != kNoObject && u.ordered_target == tid;
    if (!cfg_.auto_rotate_space_targeting && !ordered && u.hp_count != 0) return;
    const int32_t hp = ordered ? u.ordered_hp : u.auto_hp;
    Vec3 p = t.pos;
    if (hp >= 0 && static_cast<uint32_t>(hp) < t.hp_count) p = hp_world(t, data_->hardpoints[hps_[t.hp_begin + static_cast<uint32_t>(hp)].desc]);
    const float dx = p.x - u.pos.x, dy = p.y - u.pos.y;
    const float to = (dx == 0.0f && dy == 0.0f) ? 0.0f : dmath::atan2(dy, dx) * kRadToDeg;
    const float yaw = dmath::atan2(u.facing.y, u.facing.x) * kRadToDeg;
    // #1205 (0x633ae0 -> 0x4f5800 [H]): a unit with UNIT_AI adds its broadside offset to the bearing before the 10-degree test.
    const float want = desc_of(u).unit_ai ? to + broadside_offset(u, wrap_deg(to - yaw)) : to;
    if (!(abs_f(wrap_deg(want - yaw)) > 10.0f)) return;
    hooks_->turn_in_place(u.id, want, frame);
}

float CombatSystem::broadside_offset(const Unit& u, float d) const {
    // #1205, UNIT_AI 0x4f5800 (decompiled.c 882400 [H]): no hard points -> 0. Else the side sums of 0x4f4c60 (AIDataPack
    // obj +0x108: FORWARD +0x3c, LEFT +0x40, RIGHT +0x44) select the strongest battery. Forward wins its ties.
    // 0x4f4c60 (882033 [H]): each weapon hard point (kinds 5..9; [port] not out, with a fire projectile: retail tests a
    // live hard point, +0x6e clear and the weapon's +0x47 flag [L]) adds its value hp +0x88 to every side whose axis lies
    // in its Fire_Cone_Width / 2 around the fire bone's yaw a (relative to the unit): FORWARD cos a >= c, RIGHT
    // -sin a >= c, LEFT sin a >= c, c = cos(clamp(width, 0, 180) / 2) [the side signs M]. hp +0x88 (0x384740 [H]) is
    // the unit's AI_Combat_Power x this hard point's / the sum over its weapon hard points: the unit factor and the sum
    // scale every side alike, so the port sums the hard points' own powers (HardpointDesc::weapon_power).
    // [port] retail keeps the sums and refreshes them on a hard point's state change (0x384d00 [M]); the port sums now.
    if (u.hp_count == 0) return 0.0f;
    if (broadside_masks_.size() != data_->hardpoints.size()) {
        broadside_masks_.assign(data_->hardpoints.size(), 0u);
        for (size_t di = 0; di < data_->hardpoints.size(); ++di) {
            const HardpointDesc& hd = data_->hardpoints[di];
            if (!is_weapon(hd.kind) || hd.kind == HardpointKind::WeaponSpecial || hd.projectile < 0) continue;
            const float a = (hd.has_fire_frame ? dmath::atan2(hd.fire_x.y, hd.fire_x.x) * kRadToDeg : hd.fire_yaw_deg) / kRadToDeg;
            const float half = std::clamp(hd.fire_cone_width, 0.0f, 180.0f) * 0.5f / kRadToDeg;
            const float c = dmath::cos(half), ca = dmath::cos(a), sa = dmath::sin(a);
            uint8_t m = 0;
            if (ca >= c) m |= 1u;
            if (-sa >= c) m |= 2u;
            if (sa >= c) m |= 4u;
            broadside_masks_[di] = m;
        }
    }
    float fwd = 0.0f, left = 0.0f, right = 0.0f;
    for (uint32_t i = 0; i < u.hp_count; ++i) {
        const Hardpoint& h = hps_[u.hp_begin + i];
        const uint8_t m = broadside_masks_[h.desc];
        if (m == 0 || hp_out(h)) continue;
        const float wp = data_->hardpoints[h.desc].weapon_power;
        if (m & 1u) fwd += wp;
        if (m & 2u) right += wp;
        if (m & 4u) left += wp;
    }
    if (fwd >= left && fwd >= right) return 0.0f;
    if (left != right) return left > right ? -90.0f : 90.0f;
    // [port: Gabriel] docs/DECISIONS.md "Space attack turns" (#1836). Retail compares the left turn
    // with the bow. Use the nearer side of the hull instead (d = wrapped bearing minus yaw).
    // Keep retail's right battery dead ahead and left battery directly astern.
    return d > 0.0f || d == -180.0f ? -90.0f : 90.0f;
}

void CombatSystem::face_toward(Unit& u, Vec3 p, float max_step) {
    // max_step < 0: the facing snap 0x394440 (yaw to the target; [port] no pitch: port units stay level, so
    // Targeting_Land_Model_Stay_Horiz_Flat changes nothing). Else the turn request, locomotor vf +0x2e8 (s78f t08 [H]:
    // Walk / LandTeamInfantry 0x42d7b0 -> vf +0x2f0 0x620710 / 0x62d400): the yaw moves by clamp(wrapped error, +-R) at
    // once. LandTeamInfantry scales this request by its crush-flee bonus (0x62d440). Slot 48 uses the base rate.
    // An object without a locomotor gets the snap (0x394440 writes the object) but no turn request
    // (there is no locomotor to call).
    if (max_step >= 0.0f && !desc_of(u).has_locomotor) return;
    const float dx = p.x - u.pos.x, dy = p.y - u.pos.y;
    const float to = (dx == 0.0f && dy == 0.0f) ? 0.0f : dmath::atan2(dy, dx) * kRadToDeg;
    float yaw = to;
    if (max_step >= 0.0f) {
        if (hooks_ && cfg_.mode == GameMode::Land) max_step *= hooks_->infantry_turn_multiplier(u.id);
        const float cur = dmath::atan2(u.facing.y, u.facing.x) * kRadToDeg;
        const float d = wrap_deg(to - cur);
        yaw = abs_f(d) <= max_step ? to : cur + (d > 0.0f ? max_step : -max_step);
    }
    const float r = yaw / kRadToDeg;
    const Vec3 f{dmath::cos(r), dmath::sin(r), 0.0f};
    u.facing = f;
    if (hooks_) hooks_->facing_set(u.id, f);
}

void CombatSystem::attack_idle(Unit& u, bool arg, uint32_t frame, SimRng& rng, bool ordered) {
    // Slot 47 0x569540 (TACTICAL_COMBAT §3.1.1 "Slot 47"): the pose itself is the host's (animation). s78f t08 [H]: an
    // Auto_Deploys + Deploys unit without Fire_Weapon_When_Undeployed plays no pose; with the ordered flag (TD +0xf4,
    // `ordered`) set and the current clip not Deploy it requests the deploy (0x391260) [port: "not the Deploy clip" read
    // as neither deployed nor in a deploy transition]. [M, not modelled] the behaviour counter +0x3c gate (0x4c36f0).
    const UnitDesc& ud = desc_of(u);
    if (ud.auto_deploys && ud.deploys && !ud.fire_weapon_when_undeployed) {
        if (ordered && !deployed_or_deploying(u) && !deploy_transition(u) && hooks_) hooks_->request_deploy(u.id, frame);
        return;
    }
    if (hooks_) hooks_->attack_idle(u.id, arg, frame, rng);
}

ObjectId CombatSystem::container_or_self(ObjectId id) const {
    const Unit* u = unit(id);
    return u && u->team != 0 && u->team <= static_cast<uint32_t>(kNoObject) ? static_cast<ObjectId>(u->team) : id;
}

bool CombatSystem::auto_deploy_check(const Unit& u, ObjectId target) const {
    // 0x568e60 (s78f t08 [H]): false without Deploys or Auto_Deploys, with Fire_Weapon_When_Undeployed, or when already
    // deployed / deploying; else true when the target is ordered (TD +0xf4), the owner is an AI player that is not human
    // (player +0x360 / +0x62; [port] PlayerInfo::ai of an active player), or the target is the formation's attack target
    // and Max_Dist_Walk_While_Deployed > 0 [port: the "current formation block has the attack-move / guard flag" term is
    // not read here - the block flags live on the movement order (kMoveFlagAttackMove / kMoveFlagGuardMove), which the
    // combat layer does not see].
    const UnitDesc& ud = desc_of(u);
    if (!ud.deploys || !ud.auto_deploys || ud.fire_weapon_when_undeployed || deployed_or_deploying(u) || deploy_transition(u))
        return false;
    if (u.ordered_target != kNoObject && u.ordered_target == target) return true;
    const PlayerInfo& pi = player(u.owner);
    if (pi.ai && pi.active) return true;
    return u.goal_target == target && ud.max_dist_walk_while_deployed > 0.0f;
}

void CombatSystem::hold_fire(Unit& u, ObjectId target) {
    // s78f t08 [H] (TACTICAL_COMBAT §3.1.1, last rule of the land, space and team services): state 4 with the target ==
    // the pending-ability target (TD +0x148, slot 38) and the target type's Should_Attacker_Hold_Fire_For_Special_Ability
    // -> state 2.
    if (u.tstate != 4 || !hooks_ || hooks_->pending_ability_target(u.id) != target) return;
    const Unit* t = unit(target);
    if (t && desc_of(*t).hold_fire_for_special_ability) u.tstate = 2;
}

void CombatSystem::set_tstate(Unit& u, uint8_t s, ObjectId target) {
    // Slot 31 0x568c80 [H]: s = 4 is not written (the old state stays) while the type has Is_Stationary_When_Attacking and
    // the locomotor is moving, or (s78f t08 [H]) while a pending ability (TD +0x148 / +0x150, slot 38) targets the
    // current target (each replaced by its container): a unit not attacking yet holds fire until the ability fires.
    // the first entry to 4 raises signal 0x1E (AttackStateEvent) - for a member of a team, only the team's
    // first member, on the container [port: the first live combat member in ascending id; a land team head standing in
    // for its container counts as the member].
    bool hold = s == 4 && desc_of(u).stationary_when_attacking && (u.flags & kUnitMoving) != 0;
    if (s == 4 && !hold && hooks_) {
        const ObjectId pt = hooks_->pending_ability_target(u.id);
        hold = pt != kNoObject && container_or_self(pt) == container_or_self(target);
    }
    if (hold) {
        if (u.ttarget != target) u.tstate = 1;  // the old state of a new target: Set_Target's 1
        u.ttarget = target;
        return;
    }
    const bool enter = s == 4 && !(u.tstate == 4 && u.ttarget == target);
    u.tstate = s;
    u.ttarget = target;
    if (enter) emit_attack_event(u, target, false);
}

void CombatSystem::emit_attack_event(const Unit& u, ObjectId target, bool hardpoint) {
    ObjectId on = u.id;
    if (u.team != 0) {
        for (const Unit& m : units_)  // ascending id
            if (!(m.flags & kUnitDead) && m.team == u.team && m.id < u.id && m.id != static_cast<ObjectId>(u.team)) return;
        if (u.team <= static_cast<uint32_t>(kNoObject)) on = static_cast<ObjectId>(u.team);
    }
    const Unit* g = unit(u.goal_target);
    if (live(g)) target = u.goal_target;
    if (target != kNoObject) attack_events_.push_back({on, target, hardpoint});
}

void CombatSystem::drop_clash_targets() {
    // s78n t06 (HERO_CLASH §5.2): the targeting services 0x634810 / 0x633ae0 / team 0x62eeb0 drop the current target of a
    // unit in a clash, and Validate_Current_Target 0x567c50 drops a target with +0x3b4 (reason 4). [port] Both run here,
    // once per tick before phase D (serial, index order, no draws), instead of at each unit's next scan / service: a
    // clashing unit's targeting is suspended (so retail drops it at the start), and a target that joins a clash can no
    // longer be fired at anyway (the pairing rule in Fire_At and the hardpoint pick).
    bool any = false;
    for (const Unit& u : units_)
        if ((u.flags & kUnitHeroClash) && !(u.flags & kUnitDead)) {
            any = true;
            break;
        }
    if (!any) return;
    auto flagged = [&](ObjectId id) {
        const Unit* t = unit(id);
        return t && (t->flags & kUnitHeroClash);
    };
    for (Unit& u : units_) {
        if (u.flags & kUnitDead) continue;
        if (u.flags & kUnitHeroClash) {
            if (u.ordered_target != kNoObject || u.auto_target != kNoObject) drop_target(u);
            u.aim_target = kNoObject;
            u.aim_hp = -1;
            continue;
        }
        if (flagged(u.ordered_target) || flagged(u.auto_target)) drop_target(u);
        if (flagged(u.aim_target)) {
            u.aim_target = kNoObject;
            u.aim_hp = -1;
        }
    }
}

void CombatSystem::drop_target(Unit& u) {
    // Slot 27: the current target is cleared (TD +8 / +0x10, state 0): the order (and its lock / goal) and the scan pick.
    u.ordered_target = kNoObject;
    u.ordered_hp = -1;
    u.locked = 0;
    u.auto_target = kNoObject;
    u.auto_hp = -1;
    u.target_score = 0.0f;
    u.tstate = 0;
    u.ttarget = kNoObject;
}

const CombatSystem::Unit* CombatSystem::land_team_head(const Unit& u) const {
    // s78f t03 (TACTICAL_COMBAT §3.1.1 "Team targeting copies"): a ground team's members (Squad_* types) have no TARGETING;
    // the container's TeamTargeting scans, keeps the target and writes the state into them. [port] The container is the
    // team head (team_head: the container when it is a combat unit, else the team_leader member standing in for it).
    if (cfg_.mode != GameMode::Land || u.team == 0) return nullptr;
    return team_head(u);
}

uint32_t CombatSystem::convert_container(const Unit& v) const {
    // s78i t04 (TACTICAL_COMBAT §3.5 "Convert and its team rule" step 3, 0x39b1a0): a member's container is its damage_team
    // (team on land, the squadron in space). A container that is itself a combat unit carries damage_team 0 (or its own
    // id); it is its own team when any live unit names it as damage_team. Else no team.
    if (v.damage_team != 0) return v.damage_team;
    const auto id = static_cast<uint32_t>(v.id);
    for (const Unit& m : units_)
        if (m.damage_team == id && &m != &v && !(m.flags & kUnitDead)) return id;
    return 0;
}

const CombatSystem::Unit* CombatSystem::land_team_lead(const Unit& u) const {
    // s78i t03 (TACTICAL_COMBAT §3.1.1 "Team targeting copies"): TeamTargeting is a behaviour of the container and runs
    // while the container lives, whatever its member count. [port] The container lives while its head does (the container
    // unit, else the team_leader stand-in, handed over by hand_over_team), so a head left with no live member keeps the
    // team service instead of falling back to its own TARGETING.
    if (const Unit* h = land_team_head(u)) return h;
    if (cfg_.mode != GameMode::Land || u.team == 0 || (u.flags & kUnitDead)) return nullptr;
    if (static_cast<uint32_t>(u.id) == u.team) return &u;  // the container unit itself
    const auto it = std::lower_bound(team_heads_.begin(), team_heads_.end(), std::make_pair(u.team, ObjectId{-1}));
    return (it != team_heads_.end() && it->first == u.team && it->second == u.id) ? &u : nullptr;
}

int8_t CombatSystem::turret_aim(const Unit& u) const {
    if (desc_of(u).turret_mount.missing) return -2;
    return hooks_ ? hooks_->turret_aim_state(u.id) : int8_t{-1};
}

void CombatSystem::targeting_service(Unit& u, uint32_t frame, SimRng& rng) {
    // Service_Land 0x634810 / Service_Space 0x633ae0 after the scan (TACTICAL_COMBAT §3.1.1 "Targeting states, slots 47 /
    // 48 and team copies") [H unless tagged]. The state belongs to the current target (TD +8).
    const ObjectId tid = current_target(u.id);
    const Unit* t = unit(tid);
    if (!live(t)) {
        u.tstate = 0;  // target clear 0x565f90
        u.ttarget = kNoObject;
        return;
    }
    const UnitDesc& ud = desc_of(u);
    const bool in_range = in_attack_range(u, u.pos, *t);
    if (cfg_.mode != GameMode::Land) {
        // Space: no TURRET -> 4; TURRET: aimed 4 / not yet 3 ([port] the host's aim state; cannot aim: not modelled).
        // Slot 48 is not used. Out of range: 2.
        // the host's -2 (cannot aim) drops the target, as in 0x633ae0. Last, the hold-fire rule.
        uint8_t s = 2;
        if (in_range && ud.turret && hooks_) {
            const int8_t a = turret_aim(u);
            if (a == -2) {
                drop_target(u);
                return;
            }
            s = a == 0 ? uint8_t{3} : uint8_t{4};
        } else if (in_range) {
            s = 4;
        }
        set_tstate(u, s, tid);
        if (in_range) space_auto_rotate(u, *t, tid, frame);
        hold_fire(u, tid);
        return;
    }
    if (!in_range) {
        // Out of range: the turret aim is released [port: the host's turret follows the current target]; a unit neither
        // deployed nor deploying, or with Max_Dist_Walk_While_Deployed > 0, gets 2; a deployed / deploying one drops it.
        if (!deployed_or_deploying(u) || ud.max_dist_walk_while_deployed > 0.0f) {
            set_tstate(u, 2, tid);
        } else {
            drop_target(u);
        }
        return;
    }
    const bool moving = (u.flags & kUnitMoving) != 0;
    const bool ordered = u.ordered_target != kNoObject && u.ordered_target == tid;  // TD +0xf4
    uint8_t s = 4;
    if (ud.turret) {
        // 1. TURRET: nothing in a Walk deploy transition, nor for an undeployed Auto_Deploys + Deploys unit without
        //    Fire_Weapon_When_Undeployed (the state is left as it was). Else the host's aim (s78f t08 [H]: one
        //    Turret_Rotate_Speed slew step per service, no shortcut for non-deployers): aimed -> 4, still slewing -> 3.
        //    Cannot aim (-2: beyond the rotate extent) -> deployed, or the target is not the formation's attack target, or
        //    its type lacks Should_Cause_Limited_Turrets_To_Turn: the target is dropped (slot 27) and the service ends;
        //    else the body turns (unless moving: vf +0x218, a turn-in-place path [port: one turn step]) and state 3.
        //    [port] The lob-arc and turret-bone terms of 0x631cc0 are not modelled.
        if (deploy_transition(u) || (ud.auto_deploys && ud.deploys && !deployed_or_deploying(u) && !ud.fire_weapon_when_undeployed))
            return;
        const int8_t a = turret_aim(u);
        if (a == -2) {
            if (deployed_or_deploying(u) || u.goal_target != tid || !desc_of(*t).limited_turrets_turn) {
                drop_target(u);
                return;
            }
            if (!moving) face_toward(u, lob_member(*t, u.pos).pos, turn_step(u));
            s = 3;
        } else {
            s = a == 0 ? uint8_t{3} : uint8_t{4};
        }
    } else if (ud.weapon_behavior || ud.weapon_projectile >= 0) {
        // 2. WEAPON, no TURRET, with or without a projectile of its own (#2173). Moving: 4 only when the model has no
        //    Attack clip (infantry with attack animations do not fire on the move). Not moving: slot 48, then the
        //    auto-deploy check 0x568e60 (true -> the deploy request 0x391260; s78f t08 [H]); facing off and (no Deploys, or Must_Face_Target_To_Attack_When_Deployed, or
        //    Fire_Weapon_When_Undeployed): slot 47(1), state 3, the turn request, slot 48 again (now facing -> 4);
        //    otherwise a non-deployer's facing is snapped to the target, state 4.
        if (moving) {
            s = (u.flags & kUnitAttackClip) ? uint8_t{2} : uint8_t{4};
        } else {
            const bool turn = needs_turn_to(u, *t);
            if (auto_deploy_check(u, tid) && hooks_) hooks_->request_deploy(u.id, frame);
            if (turn && (!ud.deploys || ud.must_face_target_when_deployed || ud.fire_weapon_when_undeployed)) {
                attack_idle(u, true, frame, rng, ordered);
                set_tstate(u, 3, tid);
                face_toward(u, lob_member(*t, u.pos).pos, turn_step(u));
                s = needs_turn_to(u, *t) ? uint8_t{3} : uint8_t{4};
            } else {
                if (!ud.deploys) face_toward(u, lob_member(*t, u.pos).pos, -1.0f);
                s = 4;
            }
        }
    }
    set_tstate(u, s, tid);
    if (u.tstate == 4) attack_idle(u, true, frame, rng, ordered);
    hold_fire(u, tid);
}

void CombatSystem::team_targeting_service(Unit& head, uint32_t frame, SimRng& rng) {
    // TeamTargetingBehaviorClass 0x62ee00 -> 0x62eeb0 (TACTICAL_COMBAT §3.1.1 "Team targeting copies") [H unless tagged],
    // ground teams only. The container's state, written raw into every member (slot 31 0x62f550: no signal, no hold
    // rule); members keep no target of their own and read the container's (current_target). Member order = the team
    // list ([port] ascending id). In range: a moving container -> 4 only while SPREAD_OUT (7) is active, else 2. Not
    // moving: no member needs to turn -> every member's facing is snapped to the target, 4; else slot 47(0) on the
    // members, 3, the turn request ([port] one turn step on each member that needs it), 4 when none needs to turn any
    // more. No TURRET branch. Out of range: 2. State 4 -> slot 47(1) on each member (each draws its own blend).
    // land_team_head(m) can be the head only when m.team is the head's id (the container) or a team whose first
    // team_heads_ entry is the head (team_head); the exact test runs on those units only, the rest are skipped by their
    // team value (was: the exact test on every unit, O(teams x units) per tick). Taken now: hand_over_team may have
    // changed team_heads_ earlier in this walk.
    std::vector<uint32_t> teams;
    if (head.id >= 0) teams.push_back(static_cast<uint32_t>(head.id));
    for (size_t i = 0; i < team_heads_.size(); ++i)
        if (team_heads_[i].second == head.id && (i == 0 || team_heads_[i - 1].first != team_heads_[i].first))
            teams.push_back(team_heads_[i].first);
    std::vector<Unit*> members;
    for (Unit& m : units_) {
        if (m.team == 0 || std::find(teams.begin(), teams.end(), m.team) == teams.end()) continue;
        if (&m != &head && !(m.flags & kUnitDead) && land_team_head(m) == &head) members.push_back(&m);
    }
    const ObjectId tid = current_target(head.id);
    const bool ordered = head.ordered_target != kNoObject && head.ordered_target == tid;  // TD +0xf4 (slot 32 copies it to the members)
    const Unit* t = unit(tid);
    uint8_t s = 0;
    if (live(t)) {
        // Slot 44 / 45 from the container's position with its projectile (slot 42: [port] the head's weapon, else the
        // first member's; team_weapon_source, shared with can_hit).
        const Unit* src = &team_weapon_source(head);
        s = 2;
        if (in_attack_range(*src, scan_pos(head), *t)) {  // P_U = the container
            if (head.flags & kUnitMoving) {
                s = ability_type_active(head, 7) ? uint8_t{4} : uint8_t{2};
            } else {
                const auto any_turn = [&] {
                    if (needs_turn_to(head, *t)) return true;
                    for (const Unit* m : members)
                        if (needs_turn_to(*m, *t)) return true;
                    return false;
                };
                if (!any_turn()) {
                    face_toward(head, lob_member(*t, head.pos).pos, -1.0f);
                    for (Unit* m : members) face_toward(*m, lob_member(*t, m->pos).pos, -1.0f);
                    s = 4;
                } else {
                    // s78f t08 [H]: the container's vf +0x2e8 (LandTeamContainer 0x5adec0) calls every member's turn
                    // request in team order, so each member steps by clamp(error, +-R) - one already within the cone
                    // lands exactly on the target. [port] A head that is a member standing in turns only when it needs to.
                    for (Unit* m : members) attack_idle(*m, false, frame, rng, ordered);
                    if (needs_turn_to(head, *t)) face_toward(head, lob_member(*t, head.pos).pos, turn_step(head));
                    for (Unit* m : members) face_toward(*m, lob_member(*t, m->pos).pos, turn_step(*m));
                    s = any_turn() ? uint8_t{3} : uint8_t{4};
                }
            }
        }
    }
    if (s == 0) {
        head.tstate = 0;
        head.ttarget = kNoObject;
    } else {
        set_tstate(head, s, tid);
    }
    for (Unit* m : members) {  // the raw copy
        m->tstate = s;
        m->ttarget = s == 0 ? kNoObject : tid;
    }
    if (s == 4) {
        if (desc_of(head).weapon_projectile >= 0) attack_idle(head, true, frame, rng, ordered);  // [port] a member standing in
        for (Unit* m : members) attack_idle(*m, true, frame, rng, ordered);
    }
    // the hold-fire rule last (slot 31(2) through the override: the members get the raw 2 as well).
    if (s == 4 && live(t)) {
        hold_fire(head, tid);
        if (head.tstate == 2)
            for (Unit* m : members) m->tstate = 2;
    }
}

}  // namespace alamo::tactical::combat
