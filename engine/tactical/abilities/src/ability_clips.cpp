// The clips of the special abilities (legacy docs/re/ABILITIES_HARDPOINTS.md §4.14, §4.15): what follows a one-shot, and what
// another clip of the object does to the one an ability started. ClassHost::play_anim starts them.
#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "class_rules.hpp"

namespace alamo::tactical::abilities {

void AbilitySystem::anim_follow_ups(uint32_t frame, SimRng& rng) {
    // r3h t01 (§4.14 sequences, §4.15): a one-shot of the record that finishes at `frame` (the first frame its view reports
    // finished) gets what follows it - the hold loop (type + 1, 0xFFFF, blend 0.1), the Idle loop (FB / FTK release end) or
    // the default idle - in ascending object id. [port] played at the finish frame (retail: the class's next update, every
    // 3 frames for Earthquake / Telekinesis).
    SimRng* const saved = rng_;
    rng_ = &rng;
    const auto finished_at = [](const Obj& o, uint32_t f) {
        const float n = f > o.anim_start ? static_cast<float>(f - o.anim_start) : 0.0f;
        return n * o.anim_rate >= o.anim_end;
    };
    for (Obj& o : objs_) {
        if (o.anim_type < 0 || o.anim_loop || o.dead || frame < o.anim_start) continue;
        if (!finished_at(o, frame) || (frame > o.anim_start && finished_at(o, frame - 1))) continue;
        switch (o.anim_then) {
            case kAnimHoldLoop:
                // r3h review: no hold clip - the world keeps the finished begin clip; the record shows it finished
                // (not a hold the world never played, which observe_clip would take for a replacement)
                if (!queue_play(o.id, o.anim_type + 1, kDrawVariant, true, 0.1f, 1.0f, frame)) o.anim_then = kAnimStay;
                break;
            case kAnimIdleLoop0: queue_play(o.id, 0, kDrawVariant, true, 0.2f, 1.0f, frame); break;
            case kAnimIdle: {
                AbilityAnimPlay p;
                p.id = o.id;
                p.type = kAbilityPlayDefaultIdle;
                p.frame = frame;
                anim_plays_.push_back(p);
                break;
            }
            default: break;
        }
    }
    rng_ = saved;
}

bool AbilitySystem::ability_clip_running(ObjectId id, uint32_t frame) const {
    const Obj* o = obj(id);
    if (!o || o->anim_type < 0 || o->anim_then == kAnimWeaponShot) return false;
    const AnimView v = anim_before(*o, frame);
    return v.type >= 0 && !v.finished;
}

void AbilitySystem::observe_clip(ObjectId id, int32_t type, uint32_t frame) {
    const Obj* o = obj(id);
    if (!o || o->anim_type < 0 || o->anim_then == kAnimWeaponShot) return;
    const AnimView v = anim_before(*o, frame);
    if (v.type < 0 || v.finished || v.type == type) return;
    external_play(id, frame);
}

void AbilitySystem::external_play(ObjectId id, uint32_t frame) {
    // r3h t04 (§4.14 "What else ends them"): the record no longer shows the ability's clip; Generic / Arc / Eat test "type !=
    // Attack_Animation" at their next update and abort (Generic / Eat: default idle and release; Arc: release only).
    Obj* o = obj(id);
    if (!o || o->anim_type < 0) return;
    const int32_t ended = o->anim_type;
    o->anim_type = -1;
    o->anim_start = frame;
    o->anim_then = kAnimStay;
    // r3h t03 (0x3a92f0): a request other than Idle / Attack / Attack Idle / SpinMove while the Berserker runs ends the
    // ability first (its removal with reason 3: no closing spin). The world played that clip in place of the SpinMove.
    for (SpecialState& sp : o->specials) {
        const ClassRules* rules = class_rules(desc(sp).cls);
        if (!sp.applied || !rules || rules->ends_with_clip != ended) continue;
        remove_special(*o, sp, frame);
        break;
    }
}

bool AbilitySystem::locked(const Obj& o) const {
    return o.immobilize > 0 || (host_.movement_locked && host_.movement_locked(o.id));
}

}  // namespace alamo::tactical::abilities
