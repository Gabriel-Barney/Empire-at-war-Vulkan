// Berserker_Ability (legacy docs/re/TACTICAL_GAPS.md §2.3.2): the user spins toward the nearest enemies at its own speed and
// damages every enemy in reach for as long as the duration lasts.
#include "berserker.hpp"

#include <cmath>

#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_parse.hpp"
#include "../class_rules.hpp"
#include "class_tools.hpp"

namespace alamo::tactical::abilities {
namespace {

constexpr int32_t kAnimBerserk = 0x68;

// enemy, not a projectile, has a locomotor, filter; "both 0, or pairing" (HERO_CLASH §5.2)
bool accepts(const ClassHost& h, const AbilityObject& user, const SpecialAbilityDesc& s, ObjectId target, uint32_t) {
    combat::CombatSystem& cs = h.combat();
    return h.alive_unit(target) && !(cs.flags(target) & combat::kUnitSkipTargeting) && h.enemy(user.owner, cs.owner(target)) &&
           cs.data().units[cs.desc_index(target)].has_locomotor && h.target_filter(s, target) && cs.clash_allows(user.id, target);
}

bool apply(ClassCall& c, ObjectId target, int32_t) {
    auto& [h, o, sp, s, frame] = c;
    if (!h.alive_unit(target) || !h.range_ok(o, s, target)) return false;
    sp.applied = 1;
    sp.target = target;
    sp.counter = frames_of(class_fields<BerserkerFields>(s).duration_secs, h.config().fps);
    h.start_recharge(o, kBerserker);
    // r3h t03 (§4.15, apply 0x712dc0): SpinMove (0x68) loops from here, 0xFFFF (one synced draw), blend 0.5, speed 1.
    h.play_anim(o, kAnimBerserk, {}, kDrawVariant, true, 1.0f, kAnimStay, frame, 0.5f);
    h.event(AbilityEventKind::EffectOn, kBerserker, o.id, target, frame);
    return true;
}

void damage_pass(ClassCall& c, Vec3 me, const BerserkerFields& f) {
    combat::CombatSystem& cs = c.h.combat();
    for (size_t i = 0; i < cs.unit_count(); ++i) {
        const ObjectId u = cs.unit_id_at(i);
        if (!c.h.alive_unit(u) || !c.h.enemy(c.o.owner, cs.owner(u))) continue;
        const combat::UnitDesc& ud = cs.data().units[cs.desc_index(u)];
        if (!ud.has_locomotor || (cs.flags(u) & combat::kUnitSkipTargeting)) continue;
        if (combat::distance3(me, cs.position(u)) - ud.radius > f.damage_range) continue;
        combat::DamageRequest r;
        r.victim = u;
        r.amount = f.damage;
        r.kind = kKind16;
        r.source = c.o.id;
        cs.take_damage(r, c.frame);
        if (c.o.dead) return;
    }
}

// The nearest acceptable enemy with (squared distance - radius) < (1.3 x Activation_Max_Range)^2 (mixed units: the quirk is
// kept).
ObjectId next_target(const ClassCall& c, Vec3 me) {
    combat::CombatSystem& cs = c.h.combat();
    ObjectId best = kNoObject;
    float best_d = 0.0f;
    const float lim = 1.3f * c.s.max_range;
    for (size_t i = 0; i < cs.unit_count(); ++i) {
        const ObjectId u = cs.unit_id_at(i);
        if (!accepts(c.h, c.o, c.s, u, c.frame)) continue;
        const float d2 = combat::distance2_xy(me, cs.position(u)) - cs.data().units[cs.desc_index(u)].radius;
        if (!(d2 < lim * lim)) continue;
        if (best == kNoObject || d2 < best_d) {
            best = u;
            best_d = d2;
        }
    }
    return best;
}

void update(ClassCall& c) {
    auto& [h, o, sp, s, frame] = c;
    const BerserkerFields& f = class_fields<BerserkerFields>(s);
    const Vec3 me = h.position(o);
    sp.counter = dec_wrap(sp.counter);
    if (sp.counter < 1) {
        h.remove_special(o, sp, frame);
        return;
    }
    // r3h t03 (§4.15, update 0x712fd0): the current clip is "near its end" when its frame >= count - 2 - speed (or it
    // has finished; 0x39a180). Near the end the update runs every frame, else only when counter % 5 == 0; a damage
    // pass needs the clip strictly inside 20 %-80 % of its frame count. Near the end SpinMove restarts (0xFFFF: a
    // new synced variant draw, loop, blend 0.1). The clip is the record's SpinMove (the drawn variant: frame count
    // = end + 2, loops wrap at count - 1); no clip data: always open, never near the end (§4.13 fallback).
    bool window = true, near_end = false;
    if (o.anim_type == kAnimBerserk && o.anim_loop) {
        const float count = o.anim_end + 2.0f;
        const float n = frame > o.anim_start ? static_cast<float>(frame - o.anim_start) : 0.0f;
        const float pos = std::fmod(n * o.anim_rate, count - 1.0f);
        near_end = pos >= count - 2.0f - 1.0f;
        window = pos > 0.2f * count && pos < 0.8f * count;
    }
    if ((near_end || sp.counter % 5 == 0) && window) {
        damage_pass(c, me, f);
        if (o.dead) return;
    }
    if (near_end) h.play_anim(o, kAnimBerserk, {}, kDrawVariant, true, 1.0f, kAnimStay, frame, 0.1f);  // after the pass
    // Target upkeep: a target that is gone, or beyond Damage_Range while the user stands still, is replaced.
    if (h.alive_unit(sp.target) && (h.moving(o) || !(combat::distance3(me, h.combat().position(sp.target)) > f.damage_range)))
        return;
    const ObjectId next = next_target(c, me);
    if (next == kNoObject) {
        h.remove_special(o, sp, frame);
        return;
    }
    sp.target = next;
    h.move_order(o.id, h.combat().position(next), frame);
}

// r3h t03 (remove 0x713710, reason 3): no closing clip; the SpinMove loop runs on in the world, its record ends.
void remove(ClassCall& c) {
    if (c.o.anim_type == kAnimBerserk) c.o.anim_type = -1;
    clear_effect(c.sp);
}

void parse(const ClassParse& p, SpecialAbilityDesc& s) {
    s.fields = BerserkerFields{p.number("Berserker_Speed"), p.number("Berserker_Damage"), p.number("Berserker_Damage_Range"),
                               p.number("Berserker_Duration_In_Secs")};
}

float speed(const SpecialAbilityDesc& s) { return class_fields<BerserkerFields>(s).speed; }

}  // namespace

const ClassRules kBerserkerRules{.accepts = accepts, .apply = apply, .update = update, .remove = remove, .parse = parse,
                                 .ends_with_clip = kAnimBerserk, .speed = speed};

}  // namespace alamo::tactical::abilities
