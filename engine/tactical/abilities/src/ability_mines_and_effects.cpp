#include <algorithm>
#include <array>

#include "alamo/core/dmath.hpp"
#include "alamo/core/frames.hpp"
#include "alamo/tactical/abilities/x86_int.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/category_reduce.hpp"

namespace alamo::tactical::abilities {

using combat::CombatSystem;
using combat::ModList;

// ================================================================================================
// behaviours (§2.2)
// ================================================================================================

void AbilitySystem::behaviors_service(Obj& o, uint32_t frame) {
    if (o.rope_state != 0) rope_service(o, frame);  // r3g t02
    if (o.dead) return;
    if (o.troop_state != 0) troopers_service(o, frame);  // r3g t02
    // CONFUSE expiry 0x636960: clear the flag, unlock, suspend.
    if (o.confused && frame >= o.confuse_end) {
        o.confused = 0;
        lock_pair(o, kLockConfuse, false, frame);
    }
    // SELF_DESTRUCT (0x43, interval 1): once 39's countdown is no longer in a running active phase (0x42f7a0), suspend,
    // run 0x3a3e20(obj, 39) and Die(obj, kind 1, killer = self).
    if (o.self_destruct) {
        const bool running = o.cd.phase[kSelfDestruct] == 1 && o.cd.counter[kSelfDestruct] < o.cd.maximum[kSelfDestruct];
        if (!running) {
            o.self_destruct = 0;
            o.behavior[kSelfDestruct] = 0;
            const ObjectId id = o.id;
            h_instant(o, kSelfDestruct, kNoObject, frame);
            if (Obj* self = obj(id); self && self->combat_unit) combat_->kill_unit(id, id, combat::kKindNormal, frame);
            return;
        }
    }
    lure_service(o, frame);  // LURE (0x23), interval 1
    if (o.dead) return;
    gravity_service(o, frame);  // GRAVITY_CONTROL_FIELD (0x3a), interval 60
    // HUNT (0x21): interval 30, or 1 while burning (0x621840).
    if (o.behavior[kHunt] && frame >= o.hunt_due) {
        const bool burning = o.combat_unit && combat_->burning(o.id);
        o.hunt_due = frame + (burning ? 1u : 30u);
        // team members other than the leader do nothing (the leader orders the team) [port: leader = first live member]
        if (o.container != kNoObject) {
            if (const Obj* c = obj(o.container)) {
                ObjectId leader = kNoObject;
                for (ObjectId m : c->members)
                    if (alive_unit(m)) {
                        leader = m;
                        break;
                    }
                if (leader != o.id) return;
            }
        }
        // decides only when idle: in the locomotor's idle state or not moving, and no attack target (0x397a40) [port: the
        // idle animation test and the limit of one queued order are not modelled]
        if (moving(o) && !(host_.idling && host_.idling(o.id))) return;
        if (o.combat_unit && combat_->current_target(o.id) != kNoObject) return;
        hunt_decide(o, frame);
    }
}

void AbilitySystem::hunt_decide(Obj& o, uint32_t frame) {
    // Destination 0x627d40 (§2.2) [H flow, M bounds]. mcx4 (MCX4_T10_RE_ANSWERS §5, read 2026-11-18 [H]): the hunter's
    // own Is_Force_Sensitive (type +0x15) skips step 1 (the draw is still made), makes step 2 pick among the
    // force-sensitive objects first, and drops the final jitter (0x628b40), so force users hunt each other to the spot.
    // ledger: consumes GameObjectType.Is_Force_Sensitive
    const bool fs = desc(o).force_sensitive;
    Vec3 lo, hi;
    if (!map_rect(lo, hi)) return;  // zero rectangle = stay
    const Vec3 me = position(o);
    Vec3 dest = me;
    bool found = false;
    // 1. u > 0.5: 99 random points (2 Get_Float each), keep the fogged ones (FOW_Point_Test force 0), Get_Int pick.
    const float u = draw_float(0.0f, 1.0f);
    if (!fs && u > 0.5f) {
        std::array<Vec3, 99> pts{};
        int32_t n = 0;
        for (int i = 0; i < 99; ++i) {
            const float x = draw_float(lo.x, hi.x);
            const float y = draw_float(lo.y, hi.y);
            const Vec3 p{x, y, me.z};
            if (host_.point_fogged && host_.point_fogged(o.owner, p, false)) pts[static_cast<size_t>(n++)] = p;
        }
        if (n > 0) {
            dest = pts[static_cast<size_t>(draw_int(0, n - 1))];
            found = true;
        }
    }
    if (!found) {
        // 2. the first 0x80 hostile objects with a locomotor (0x2a9ff0 mode 1 with the owner's relation test 0x39a450):
        //    a force-sensitive hunter picks among the force-sensitive ones first, then among those hidden from the owner
        //    (FOW_Object_Hidden force 0), else among all of them. One Get_Int either way. [port] units in ascending id; retail
        //    also lists a squadron's container next to its members.
        std::vector<ObjectId> targets;
        for (size_t i = 0; i < combat_->unit_count() && targets.size() < 0x80; ++i) {
            const ObjectId id = combat_->unit_id_at(i);
            if (alive_unit(id) && combat_->is_enemy(combat_->owner(id), o.owner) &&
                combat_->data().units[combat_->desc_index(id)].has_locomotor)
                targets.push_back(id);
        }
        const auto pick = [&](const auto& wanted) {
            scratch_.clear();
            for (const ObjectId id : targets)
                if (wanted(id)) scratch_.push_back(id);
            return !scratch_.empty();
        };
        const auto force_sensitive = [&](ObjectId id) {
            const Obj* t = obj(id);
            return t && desc(*t).force_sensitive;
        };
        const auto hidden = [&](ObjectId id) { return host_.object_hidden && host_.object_hidden(o.owner, id, false); };
        if ((fs && pick(force_sensitive)) || pick(hidden) || pick([](ObjectId) { return true; })) {
            dest = combat_->position(scratch_[static_cast<size_t>(draw_int(0, static_cast<int32_t>(scratch_.size()) - 1))]);
            found = true;
        }
    }
    if (!found) {
        // 3. no objects: one random point; used when its distance is in [500, 1000], else moved along that direction by a
        //    further Get_Float (bounds lost: [500, 1000] [M]); clamped into the rectangle [port: not shrunk by the reveal range].
        const float x = draw_float(lo.x, hi.x), y = draw_float(lo.y, hi.y);
        const float dx = x - me.x, dy = y - me.y, d = dmath::sqrt(dx * dx + dy * dy);
        dest = Vec3{x, y, me.z};
        if (!(d >= 500.0f && d <= 1000.0f)) {
            const float k = draw_float(500.0f, 1000.0f);
            if (d > 0.0f) dest = Vec3{me.x + dx / d * k, me.y + dy / d * k, me.z};
        }
        dest.x = std::clamp(dest.x, lo.x, hi.x);
        dest.y = std::clamp(dest.y, lo.y, hi.y);
    }
    // Jitter (the hunter's type +0x15 clear): 2 more Get_Float(30, 400) on x and y [M].
    if (!fs) {
        dest.x = dest.x + draw_float(30.0f, 400.0f);
        dest.y = dest.y + draw_float(30.0f, 400.0f);
    }
    // Order (0x628820 -> 0x2a7b80): one attack-move of the unit, or of the whole team a member leads (the host's side).
    move_order(o.id, dest, frame, kHunt);
}

void AbilitySystem::confuse(Obj& v, float secs, uint32_t frame) {
    // CONFUSE (0x53) [H]: skipped with obj +0x3a2 bit 0x80; next service = now + int(FPS x time); 2 synced Get_Float
    // pick a point in the map rectangle (centre +- half extents); a move there (the whole team for a member, the leader
    // acts); lock (0x3a8e50) and the flag.
    if (v.confused || v.dead) return;
    Vec3 lo, hi;
    if (!map_rect(lo, hi)) {
        lo = hi = position(v);
    }
    const float cx = 0.5f * (lo.x + hi.x), cy = 0.5f * (lo.y + hi.y), hx = 0.5f * (hi.x - lo.x), hy = 0.5f * (hi.y - lo.y);
    const float x = draw_float(cx - hx, cx + hx);
    const float y = draw_float(cy - hy, cy + hy);
    const Vec3 p{x, y, position(v).z};
    v.confused = 1;
    v.confuse_end = frame + static_cast<uint32_t>(trunc_i32(static_cast<float>(cfg_.fps) * secs));
    // The move first, then the lock of the unit and its TEAM container (A1_READINGS §28.9): the locked unit keeps this
    // move; new orders are refused until the expiry releases it.
    if (v.container != kNoObject) {
        if (Obj* c = obj(v.container)) {
            c->confused = 1;
            c->confuse_end = v.confuse_end;
            for (ObjectId m : c->members)
                if (alive_unit(m)) move_order(m, p, frame);
            lock_pair(v, kLockConfuse, true, frame);
            lock_pair(*c, kLockConfuse, true, frame);
            return;
        }
    }
    move_order(v.id, p, frame);
    lock_pair(v, kLockConfuse, true, frame);
}

// ================================================================================================
// proximity mines (§2.3.3)
// ================================================================================================

void AbilitySystem::mines_update(uint32_t frame) {
    // ProximityMineBehaviorClass 0x6373b0 (interval 1): after the arm frame, on frames = 0 (mod 5), the FIRST live mobile
    // non-projectile enemy (ascending id) within 3-D <= Trigger_Radius makes the mine die and detonate via its death
    // clone / death projectile [M].
    for (Mine& m : mines_) {
        if (m.dead) continue;
        if (m.id != kNoObject && combat_->has_unit(m.id) && !combat_->alive(m.id)) {
            m.dead = 1;  // destroyed otherwise
            continue;
        }
        if (frame < m.arm || frame % 5u != 0u) continue;
        if (m.id != kNoObject && combat_->has_unit(m.id)) m.pos = combat_->position(m.id);
        for (size_t i = 0; i < combat_->unit_count(); ++i) {
            const ObjectId u = combat_->unit_id_at(i);
            if (u == m.id || !alive_unit(u) || !enemy(m.owner, combat_->owner(u))) continue;
            const combat::UnitDesc& ud = combat_->data().units[combat_->desc_index(u)];
            if (!ud.has_locomotor || (combat_->flags(u) & combat::kUnitSkipTargeting)) continue;
            if (combat::distance3(combat_->position(u), m.pos) > m.trigger) continue;
            m.dead = 1;
            AbilityEvent e;
            e.kind = AbilityEventKind::MineTriggered;
            e.type = kProximityMines;
            e.id = m.id;
            e.target = u;
            e.point = m.pos;
            e.frame = frame;
            events_.push_back(e);
            if (m.id != kNoObject && combat_->has_unit(m.id)) combat_->kill_unit(m.id, m.id, combat::kKindNormal, frame);
            break;
        }
    }
    mines_.erase(std::remove_if(mines_.begin(), mines_.end(), [](const Mine& m) { return m.dead != 0; }), mines_.end());
}

void AbilitySystem::buzz_update(uint32_t frame) {
    // mcx4 (MCX4_T10_RE_ANSWERS §15, BuzzDroidsBehavior vf6 0x6379a0 and its finder 0x637540) [H unless tagged]. Each frame
    // from the pack's end frame on, a cloud C:
    // 1. damages itself by Own_Damage_Per_Second / FPS (kind 1, source C);
    // 2. for each enemy player of C's owner, each object X of that player within Chase_Radius of the pack's target
    //    position whose CategoryMask meets C's type Special_Weapon_Valid_Targets: p = the point of X's hardpoint closest to
    //    C (0x394a80), else X's position; |C - p| < Damage_Radius: X takes Enemy_Damage_Per_Second / FPS (kind 1, source C,
    //    that hardpoint) and the cloud stays; otherwise, while no X was in the damage radius, the nearest such X is the
    //    chase target;
    // 3. with a chase target and none damaged, C moves its Max_Speed toward the target's position (0x3a8f90).
    // [port] The finder's object-byte tests (+0x333, +0x33a, +0x3a0 bits) are not modelled; enemies in player index
    // order, objects in unit order (retail: the spatial query's order).
    const float fps = static_cast<float>(cfg_.fps);
    for (BuzzCloud& c : buzz_) {
        if (c.id == kNoObject) continue;
        if (!alive_unit(c.id) || frame < c.end) continue;
        combat::DamageRequest self;
        self.victim = c.id;
        self.amount = c.own / fps;
        self.kind = combat::kKindNormal;
        self.source = c.id;
        combat_->take_damage(self, frame);
        if (!alive_unit(c.id)) continue;
        const int32_t owner = combat_->owner(c.id);
        const Obj* co = obj(c.id);
        const uint64_t valid = co ? desc(*co).special_weapon_valid_targets : 0u;
        const Vec3 cp = combat_->position(c.id);
        bool damaged = false;
        ObjectId chase = kNoObject;
        float best = 1e18f;
        for (int32_t p = 0; p < static_cast<int32_t>(combat_->player_count()); ++p) {
            if (!enemy(owner, p)) continue;
            for (size_t i = 0; i < combat_->unit_count(); ++i) {
                const ObjectId x = combat_->unit_id_at(i);
                if (x == c.id || !alive_unit(x) || combat_->owner(x) != p) continue;
                if ((combat_->data().units[combat_->desc_index(x)].category_mask & valid) == 0) continue;
                if (combat::distance3(combat_->position(x), c.point) > c.chase) continue;
                Vec3 at = combat_->position(x);
                const int32_t hp = combat_->closest_hardpoint(x, cp, false);
                if (hp >= 0) (void)combat_->hardpoint_world(x, hp, at);
                const Vec3 d = cp - at;
                const float d2 = d.x * d.x + d.y * d.y + d.z * d.z;
                if (d2 < c.radius * c.radius) {
                    damaged = true;
                    combat::DamageRequest r;
                    r.victim = x;
                    r.amount = c.enemy / fps;
                    r.kind = combat::kKindNormal;
                    r.source = c.id;
                    r.hardpoint = hp;
                    combat_->take_damage(r, frame);
                    if (!alive_unit(c.id)) break;
                    continue;
                }
                if (!damaged && d2 < best) {
                    best = d2;
                    chase = x;
                }
            }
            if (!alive_unit(c.id)) break;
        }
        if (damaged || chase == kNoObject || !alive_unit(c.id) || !co) continue;
        const Vec3 tp = combat_->position(chase);
        Vec3 dir = tp - cp;
        const float len = dmath::sqrt(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
        if (len > 0.0f) dir = dir * (1.0f / len);
        const Vec3 np = cp + dir * desc(*co).max_speed;
        combat_->set_position(c.id, np);
        if (host_.place) host_.place(c.id, np);
    }
    buzz_.erase(std::remove_if(buzz_.begin(), buzz_.end(),
                               [this, frame](const BuzzCloud& c) {
                                   return c.id == kNoObject ? frame > c.made : !combat_->has_unit(c.id) || !alive_unit(c.id);
                               }),
                buzz_.end());
}

// ================================================================================================
// combat effect hook
// ================================================================================================

void AbilitySystem::unit_effect(ObjectId id, combat::UnitEffect effect, int32_t player, Vec3 point, uint32_t frame) {
    Obj* o = obj(id);
    if (!o || o->dead) return;
    using E = combat::UnitEffect;
    switch (effect) {
        case E::Stunned: {
            // STUNNABLE apply 0x647290 (REMAINING_GAPS §5.4 [H]): when obj +0x3a0 bit 0x10 is clear, set it and suspend
            // behaviours 1, 9, 0xB, 0x35 (combat: targeting / weapons idle while stunned(); the host freezes the
            // locomotor); STUNNABLE resumed with its next service := now + frames (combat stun_end, a plain assignment);
            // stealth breaks (0.3 s); Stunned_Effect attached (host / render).
            if (!o->weapons_disabled) o->weapons_disabled = 1;
            if (o->stealthed) break_stealth(*o, frame);
            o->stunned = 1;
            AbilityEvent e;
            e.kind = AbilityEventKind::Stunned;
            e.id = id;
            e.value = 1;
            e.frame = frame;
            events_.push_back(e);
            // trn1 t04 (ABILITIES_HARDPOINTS §4.12, RE 2026-11-15): the stun itself never tests
            // Destroy_When_Stunned_Over_Water (Stun_Ability waves included); the stun / ion-stun detonations do
            // (CombatSystem::detonation_effects).
            break;
        }
        case E::StunEnded: {
            // STUNNABLE service vf6 0x647200 (§5.4 [H]): the first service at or after the end frame - when bit 0x10 is
            // set, clear it and resume the four behaviours (table order), then STUNNABLE suspends. The stun effect is
            // not removed here [M: its own lifetime].
            if (o->weapons_disabled) o->weapons_disabled = 0;
            o->stunned = 0;
            AbilityEvent e;
            e.kind = AbilityEventKind::Stunned;
            e.id = id;
            e.value = 0;
            e.frame = frame;
            events_.push_back(e);
            break;
        }
        case E::Distracted: move_order(id, point, frame); break;  // [M] order toward the detonation (0x2a7b80)
        case E::Converted: {
            o->owner = player;  // combat already changed the unit's owner
            AbilityEvent e;
            e.kind = AbilityEventKind::OwnerChanged;
            e.id = id;
            e.value = player;
            e.frame = frame;
            events_.push_back(e);
            break;
        }
        default: break;
    }
}

}  // namespace alamo::tactical::abilities
