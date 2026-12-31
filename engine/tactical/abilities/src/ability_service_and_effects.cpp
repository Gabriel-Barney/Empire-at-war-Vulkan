#include <algorithm>
#include <array>

#include "alamo/core/dmath.hpp"
#include "alamo/core/frames.hpp"
#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/abilities/x86_int.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/category_reduce.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "classes/stealth.hpp"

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

void AbilitySystem::start_behavior(ObjectId unit, UnitBehavior b, float secs, uint32_t frame) {
    switch (b) {
        case UnitBehavior::Confuse:
            if (Obj* v = obj(unit)) confuse(*v, secs, frame);
            return;
        case UnitBehavior::AbilitiesDisabled: set_abilities_disabled(unit, true, frame); return;
    }
}

void AbilitySystem::end_behavior(ObjectId unit, UnitBehavior b, uint32_t frame) {
    if (b == UnitBehavior::AbilitiesDisabled) set_abilities_disabled(unit, false, frame);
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
            if (o->stealthed) break_stealth(*this, *o, frame);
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
