#include <algorithm>
#include <array>

#include "alamo/core/dmath.hpp"
#include "alamo/core/frames.hpp"
#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/abilities/x86_int.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/category_reduce.hpp"
#include "alamo/tactical/combat/combat_system.hpp"

namespace alamo::tactical::abilities {

using combat::CombatSystem;
using combat::ModList;

// ================================================================================================
// the timed DEPLOY_TROOPERS machine (REMAINING_GAPS §5.2, DeployTroopersBehavior service 0x591a90, interval 1)
// and the troopers' LANDING (0x630fe0)
// ================================================================================================

bool AbilitySystem::rope_play(ObjectId id, int32_t anim_type, float blend, uint32_t frame, uint32_t& finish) {
    // One-shot end on sim frames: the first frame n with n x rate >= max(count - 2, 0) (OI t03 clock) of the drawn variant.
    finish = 0;
    if (variant_count(id, anim_type) == 0) return false;  // no clip: no draw
    const uint32_t v = resolve_variant(id, anim_type, kDrawVariant);
    const ClipTiming ct = clip_timing(id, anim_type, {}, v);
    if (!(ct.count > 0.0f)) return false;
    if (ct.rate > 0.0f) finish = static_cast<uint32_t>(frames_ceil(ct.end / ct.rate));
    AbilityAnimPlay p;
    p.id = id;
    p.type = anim_type;
    p.variant = v;
    p.loop = 0;
    p.blend = blend;
    p.speed = 1.0f;
    p.frame = frame;
    anim_plays_.push_back(p);
    return true;
}

void AbilitySystem::troopers_service(Obj& o, uint32_t frame) {
    // States of 0x591a90 (clip ids: Drop Rope 0x61, Deploy Troopers 0x5e, Lift Rope 0x62). Settled from the binary:
    // Drop Rope plays once the walker is deployed; at its end state 4 (0x590730) plays Deploy Troopers and
    // spawns the troopers at their bones (each on Rope Slide, attached); at Deploy Troopers' end state 5 releases every
    // trooper (0x392160, LANDING resumed). [port] states 6 / 7 (the troopers' squad grouping 0x590bb0 and 0x58fb80) are
    // folded: Lift Rope follows the release; at its end (state 8) the ability recharges and goes inactive and the walker
    // undeploys when this deploy deployed it (0x3ac100(obj, 0); the 0x39b950(obj, 45) test is not modelled). A clip the
    // model lacks takes no time [port: retail's state 3 / 5 fail to state 10 then]. #57 t02: the three clips are played
    // (index 0xFFFF, one-shot, blend 0, speed 1: 0x591a90, 0x590730, 0x58fb80) and timed on the drawn variant.
    static constexpr int32_t kDropRope = 0x61, kTroopDrop = 0x5e, kLiftRope = 0x62;
    uint32_t fin = 0;
    const UnitAbilityRecord* r = record_of(o, kDeployTroopers);
    if (!r) {
        o.behavior[kDeployTroopers] = 0;
        troopers_abort(o, frame);
        return;
    }
    switch (o.troop_state) {
        case 1:  // wait until stopped (not moving / turning), then deploy (0x391260)
            if (moving(o) || (host_.turning && host_.turning(o.id))) return;
            o.troop_deploy = (host_.deploy && host_.deploy(o.id, true, frame)) ? 1 : 0;
            o.troop_state = 2;
            [[fallthrough]];
        case 2:  // wait for deployed (0x39a390), then Drop Rope [port: a walker that cannot deploy counts as deployed]
            if (o.troop_deploy && !o.deployed) return;
            (void)rope_play(o.id, kDropRope, 0.0f, frame, fin);
            o.troop_end = frame + fin;
            o.troop_state = 3;
            return;
        case 3:  // Drop Rope finished -> state 4 (the spawn runs on the next service)
            if (frame < o.troop_end) return;
            o.troop_state = 4;
            return;
        case 4: {  // 0x590730: Deploy Troopers, the troopers at their bones
            const int32_t before = o.troopers_deployed;
            (void)rope_play(o.id, kTroopDrop, 0.0f, frame, fin);  // before the spawn (0x590730)
            o.troop_end = frame + fin;
            deploy_troopers(o, *r, frame);
            o.troop_state = o.troopers_deployed > before ? 5 : 8;
            if (o.troop_state == 8) {
                (void)rope_play(o.id, kLiftRope, 0.0f, frame, fin);
                o.troop_end = frame + fin;
            }
            return;
        }
        case 5:  // Deploy Troopers finished: release them, then Lift Rope
            if (frame < o.troop_end) return;
            release_troopers(o, frame);
            (void)rope_play(o.id, kLiftRope, 0.0f, frame, fin);
            o.troop_end = frame + fin;
            o.troop_state = 8;
            return;
        case 8:  // Lift Rope finished: recharge 38, inactive, undeploy
            if (frame < o.troop_end) return;
            o.behavior[kDeployTroopers] = 0;
            start_recharge(o, kDeployTroopers);
            troopers_abort(o, frame);
            return;
        default: o.troop_state = 0; return;
    }
}

void AbilitySystem::troopers_abort(Obj& o, uint32_t frame) {
    // The end of the timed machine (state 8), or [port] its abort (the behaviour turned off mid-sequence or the record
    // gone; retail's handling not read): the walker is unlocked and undeployed when this deploy deployed it. Troopers
    // still hanging drop at their next rope service (their owner's state is 0).
    o.troop_state = 0;
    lock_pair(o, kLockTroops, false, frame);
    if (o.troop_deploy && host_.deploy) (void)host_.deploy(o.id, false, frame);
    o.troop_deploy = 0;
}

void AbilitySystem::rope_release(Obj& t, uint32_t frame, uint32_t rope_end) {
    // 0x392160: off the bone (the host clears the attachment on TrooperReleased), the slide runs until `rope_end`.
    if (t.rope_state == 3) lock_pair(t, kLockRope, true, frame);  // released before its first rope service
    t.rope_state = 2;
    t.rope_end = rope_end;
    AbilityEvent e;
    e.kind = AbilityEventKind::TrooperReleased;
    e.type = kDeployTroopers;
    e.id = t.id;
    e.target = t.rope_owner;
    e.frame = frame;
    e.value = static_cast<int32_t>(rope_end);
    events_.push_back(e);
}

void AbilitySystem::release_troopers(Obj& o, uint32_t frame) {
    // 0x392160 + LANDING (0x630fe0, every frame from the next one): while Rope Slide plays the trooper drops 3.9 per
    // service until the ground is less than 3.9 below, then lands on it (rope_service plays Rope Land there).
    static constexpr float kRopeDrop = 3.9f;
    static constexpr float kMaxServices = 100000.0f;  // [port] bound of the slide (no terrain under the bone)
    for (const ObjectId id : o.troopers) {
        Obj* t = obj(id);
        if (!t || (t->rope_state != 1 && t->rope_state != 3) || t->rope_owner != o.id) continue;
        const Vec3 p = position(*t);
        float ground = world_->ground_height(p.x, p.y);
        if (!(ground > -1.0e37f)) ground = t->rope_z;  // no terrain (the host's -3e38): no slide [port]
        const float drop = t->rope_z - ground;
        const uint32_t services = drop > 0.0f ? static_cast<uint32_t>(std::min(drop / kRopeDrop, kMaxServices)) + 1u : 1u;
        rope_release(*t, frame, frame + services);
    }
}

void AbilitySystem::rope_service(Obj& t, uint32_t frame) {
    // A trooper still hanging when its walker is gone is released at once, with no slide and no Rope Land [port]. At the
    // end of the slide (0x630fe0) Rope Land plays (0x60, index 0xFFFF, one-shot, blend 0.1, speed 1); when it has finished
    // (at once without the clip) the trooper joins the coordinator (0x39bcb0), is unlocked and LANDING ends.
    static constexpr int32_t kRopeLand = 0x60;
    const auto land = [this, &t, frame] {
        t.rope_state = 0;
        t.rope_owner = kNoObject;
        lock_pair(t, kLockRope, false, frame);
    };
    if (t.rope_state == 3) {  // first service after the spawn: the rope lock (its Immobilised event in this tick)
        lock_pair(t, kLockRope, true, frame);
        t.rope_state = 1;
    }
    if (t.rope_state == 1) {
        const Obj* owner = obj(t.rope_owner);
        if (owner && !owner->dead && owner->troop_state != 0) return;
        rope_release(t, frame, frame);
        land();
        return;
    }
    if (t.rope_state == 2 && frame >= t.rope_end) {
        uint32_t fin = 0;
        if (!rope_play(t.id, kRopeLand, 0.1f, frame, fin)) {
            land();
            return;
        }
        t.rope_state = 4;
        t.rope_end = frame + std::max<uint32_t>(fin, 1u);
    }
    if (t.rope_state == 4 && frame >= t.rope_end) land();
}

// ================================================================================================
// LURE (CU8F_T04_T06_RE §3.1 [H]; LureBehaviorClass 0x23)
// ================================================================================================

bool AbilitySystem::lure_running(ObjectId id) const {
    const Obj* o = obj(id);
    return o && o->lure_on != 0;
}
int32_t AbilitySystem::lure_pulses(ObjectId id) const {
    const Obj* o = obj(id);
    return o ? o->lure_pulses : 0;
}
uint32_t AbilitySystem::lure_next(ObjectId id) const {
    const Obj* o = obj(id);
    return o ? o->lure_next : 0;
}
ObjectId AbilitySystem::lure_effect(ObjectId id) const {
    const Obj* o = obj(id);
    return o ? o->lure_effect : kNoObject;
}

void AbilitySystem::lure_activate(Obj& o, uint32_t frame) {
    // vf23 0x62b190: no LURE record -> log only. Resume; count := 0, next := NOW (the first pulse at the next service).
    const UnitAbilityRecord* r = record_of(o, kLure);
    if (!r) return;
    o.lure_on = 1;
    o.lure_pulses = 0;
    o.lure_next = frame;
    // Particle_Effect (0x62af80 -> 0x29f810, a normal creation: one object id) when the owner is in no team, or is the
    // first member of its team; the colour fade 0x62b6f0 is presentation.
    bool first = true;
    if (o.container != kNoObject)
        if (const Obj* c = obj(o.container)) first = !c->members.empty() && c->members.front() == o.id;
    if (!first || r->particle_effect.empty() || o.lure_effect != kNoObject) return;
    SpawnRequest sr;
    sr.purpose = SpawnPurpose::LureEffect;
    sr.position = position(o);
    sr.facing = o.combat_unit ? combat_->facing(o.id) : Vec3{1.0f, 0.0f, 0.0f};
    sr.owner = o.owner;
    sr.source = o.id;
    sr.ability_type = kLure;
    request_spawn(sr);
}

void AbilitySystem::lure_deactivate(Obj& o, uint32_t frame) {
    // vf24 0x62b100: kill the effect object, base deactivate (suspend).
    o.lure_on = 0;
    if (o.lure_effect != kNoObject) {
        event(AbilityEventKind::RemoveSilently, kLure, o.lure_effect, o.id, frame);
        o.lure_effect = kNoObject;
    }
    // an effect requested this tick and not bound yet goes too (bind_spawn refuses it, the host removes it).
    for (SpawnRequest& r : spawns_)
        if (r.purpose == SpawnPurpose::LureEffect && r.source == o.id) r.cancelled = true;
}

void AbilitySystem::lure_service(Obj& o, uint32_t frame) {
    // vf6 0x62b4c0, every frame: nothing while suspended or without the record; wait for the next-pulse frame.
    if (!o.lure_on) return;
    const UnitAbilityRecord* r = record_of(o, kLure);
    if (!r || frame < o.lure_next) return;
    if (o.lure_pulses < r->max_pulses) {
        o.lure_pulses += 1;
        const auto step = trunc_i32(static_cast<float>(cfg_.fps) * r->pulse_frequency_secs);  // truncation
        o.lure_next = frame + static_cast<uint32_t>(std::max(0, step));
        lure_pulse(o, *r, frame);
    } else {
        // Suspend (vfunc +0xc0). The ability's countdown is untouched: the slot stays active until Expiration_Seconds [M].
        o.lure_on = 0;
    }
}

void AbilitySystem::lure_pulse(Obj& o, const UnitAbilityRecord& r, uint32_t frame) {
    // Centre = the owner's position, r = Effective_Radius. Per Target_Types entry (XML order), every object whose type
    // equals it exactly (no variant / base matching), in the object list's order ([port] ascending id over the combat
    // units and the team containers), within the 3-D radius (double compare); a TEAM member is replaced by its container;
    // enemies of the owner's player are lured.
    const Vec3 c = position(o);
    const double r2 = static_cast<double>(r.effective_radius) * static_cast<double>(r.effective_radius);
    const auto in_radius = [&](Vec3 p) {
        const double dx = static_cast<double>(p.x) - static_cast<double>(c.x);
        const double dy = static_cast<double>(p.y) - static_cast<double>(c.y);
        const double dz = static_cast<double>(p.z) - static_cast<double>(c.z);
        return dx * dx + dy * dy + dz * dz <= r2;
    };
    const ObjectId self = o.id;
    for (const int32_t tt : r.target_types) {
        if (tt < 0) continue;
        size_t ui = 0, ci = 0;
        const size_t nu = combat_->unit_count();
        for (;;) {
            // next object in ascending id: a combat unit or a team container
            while (ci < objs_.size() && !objs_[ci].is_container) ++ci;
            const bool have_u = ui < nu, have_c = ci < objs_.size();
            if (!have_u && !have_c) break;
            ObjectId id = kNoObject;
            int32_t type = -1;
            Vec3 p;
            bool live = false;
            if (have_u && (!have_c || combat_->unit_id_at(ui) < objs_[ci].id)) {
                id = combat_->unit_id_at(ui++);
                live = alive_unit(id);
                if (live) {
                    type = combat_->data().units[combat_->desc_index(id)].object_type;
                    p = combat_->position(id);
                }
            } else {
                const Obj& t = objs_[ci++];
                id = t.id;
                live = !t.dead;
                if (live) {
                    type = desc(t).object_type;
                    p = position(t);
                }
            }
            if (!live || type != tt || id == self || !in_radius(p)) continue;
            ObjectId v = id;
            if (const ObjectId cont = container_of(id); cont != kNoObject && obj(cont)) v = cont;  // parent with TEAM
            const Obj* vo = obj(v);
            const int32_t vowner = vo && vo->is_container ? vo->owner : combat_->owner(v);
            Obj* me = obj(self);
            if (!me || !enemy(me->owner, vowner)) continue;
            lure_victim(*me, v, frame);
        }
    }
}

void AbilitySystem::lure_victim(Obj& o, ObjectId v, uint32_t frame) {
    // 0x62b270(behaviour, V, owner): V not inside a TEAM parent, not on a flagged path ([port] the host's movement lock
    // query), and V's current attack target is not the owner. Then Order_Attack(V, owner, ordered 1) (0x38d730); when it
    // takes, V (a team: each live member that is not movement-locked) joins a new coordinator moving toward the owner.
    const Obj* vo = obj(v);
    std::array<ObjectId, 64> units{};
    size_t n = 0;
    if (vo && vo->is_container) {
        for (ObjectId m : vo->members)
            if (alive_unit(m) && n < units.size()) units[n++] = m;
    } else {
        if (vo && vo->container != kNoObject && obj(vo->container)) return;  // inside a team (its container is not lured)
        if (alive_unit(v)) units[n++] = v;
    }
    if (n == 0) return;
    const ObjectId lead = units[0];  // [port] a team's path / target = its first live member's
    if (host_.movement_locked && host_.movement_locked(lead)) return;
    if (combat_->current_target(lead) == o.id) return;
    bool ok = false;
    for (size_t i = 0; i < n; ++i) ok = combat_->order_attack_issue(units[i], o.id) || ok;
    if (!ok) return;
    const ObjectId goal = o.container != kNoObject && obj(o.container) ? o.container : o.id;  // the owner, or its parent
    const Vec3 at = position(o);
    for (size_t i = 0; i < n; ++i) {
        const ObjectId u = units[i];
        if (vo && vo->is_container) {
            const Obj* mo = obj(u);
            if (mo ? locked(*mo) : (host_.movement_locked && host_.movement_locked(u))) continue;
        }
        AbilityEvent e;
        e.kind = AbilityEventKind::Lured;
        e.type = kLure;
        e.id = u;
        e.target = goal;
        e.point = at;
        e.frame = frame;
        events_.push_back(e);
    }
}

void AbilitySystem::h_behavior(Obj& o, uint32_t t, bool on, uint32_t frame) {
    // Toggle_Behavior_Ability 0x3a4070 (§6.6): on -> Enable (starting the countdown when the counter reaches 0), off ->
    // Disable, then recharge. HUNT / LURE are M = 1: Is_Active is the slot byte the caller writes afterwards.
    const UnitAbilityRecord* r = record_of(o, t);
    // cu8l t02 (CU8K_T02_T06_RE §2 rows 0x3a4138 / 0x3a41e6, rule 5): every toggle but HUNT on and SELF_DESTRUCT stops and
    // holds the unit (0x3a9880: one draw when it is not a squad member) before the behaviour's activate / deactivate; turning
    // a running behaviour off (0x4c3700; not HUNT) holds it a second time. [M] after the port's already-on / already-off
    // returns; [port] DEPLOY_TROOPERS without clip data finishes in the toggle; its timed machine is aborted
    // by the off toggle (troopers_abort).
    const bool hold = t != kSelfDestruct && !(t == kHunt && on);
    if (on) {
        if (o.behavior[t]) return;
        if (hold) stop_hold(o.id, frame);
        o.behavior[t] = 1;
        if (r && r->expiration_seconds > 0.0f) start_active(o, t);
        if (t == kHunt) o.hunt_due = frame;  // a re-enabled HUNT is due at once [M: its attach due frame is past]
        if (t == kLure) lure_activate(o, frame);  // cu8f t06
        if (t == kSelfDestruct) {
            o.self_destruct = 1;
            if (r && r->stop_when_activated) {  // vf23 0x630950: stop + lock only with Stop_When_Activated (§28.9)
                stop_order(o.id, frame, kStopHold);  // a stop-and-hold (0x630b78, CU8K_T02_T06_RE §2)
                lock_pair(o, kLockSelfDestruct, true, frame);
            }
        }
        // [port] DEPLOY_TROOPERS' stop + lock (0x58f6a0) and its release (0x58f600) fall in this same call: no net lock.
        // with clip data (WorldQueries::has_clips) the timed state machine runs instead (troopers_service).
        if (t == kDeployTroopers && r && world_->has_clips()) {
            stop_order(o.id, frame, kStopHold);
            lock_pair(o, kLockTroops, true, frame);
            o.troop_state = 1;
            o.troop_deploy = 0;
            o.troop_end = frame;
        } else if (t == kDeployTroopers && r) {
            // DEPLOY_TROOPERS state machine 0x591a90: [port] the owner's anim 0x5e and the release state 5 (LANDING 0x1e)
            // are not timed here - state 4 (spawn, 0x590730) runs at once, then the behaviour is done and recharges.
            // cu8l t02 (CU8K_T02_T06_RE §2 row 0x58f7b0): the activate 0x58f6a0 stops and holds the unit at the deploy's
            // start (fewer than the maximum out: Can_Activate passed): a second draw after the toggle's. Its lock then
            // finds the unit in the adopt's coordinator (no draw) and is released in this same call.
            stop_order(o.id, frame, kStopHold);
            deploy_troopers(o, *r, frame);
            o.behavior[t] = 0;
            start_recharge(o, t);
        }
    } else {
        if (!o.behavior[t]) return;
        if (hold) {
            stop_hold(o.id, frame);
            if (t == kLure && o.lure_on) stop_hold(o.id, frame);  // the running behaviour: 0x3a41e6
        }
        o.behavior[t] = 0;
        if (t == kSelfDestruct) {
            o.self_destruct = 0;
            lock_pair(o, kLockSelfDestruct, false, frame);  // vf24 0x630840
        }
        if (t == kDeployTroopers && o.troop_state != 0) troopers_abort(o, frame);  // r3g t02 [port]: off mid-sequence
        if (t == kLure) lure_deactivate(o, frame);  // cu8f t06
        start_recharge(o, t);
    }
}

}  // namespace alamo::tactical::abilities
