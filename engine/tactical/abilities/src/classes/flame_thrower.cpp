// Personal_Flame_Thrower_Ability (TACTICAL_GAPS §2.3.12, MCX4_T10_RE_ANSWERS §15): after a delay the user burns every enemy in its
// cone for the fire time.
#include "flame_thrower.hpp"

#include <algorithm>

#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_parse.hpp"
#include "../class_rules.hpp"
#include "class_tools.hpp"

namespace alamo::tactical::abilities {
namespace {

constexpr int32_t kAnimFlameAttack = 0x2d;

int32_t fire_frames(const ClassCall& c) {
    return std::max(1, frames_of(class_fields<FlameThrowerFields>(c.s).fire_secs, c.h.config().fps));
}

bool apply(ClassCall& c, ObjectId target, int32_t) {
    auto& [h, o, sp, s, frame] = c;
    if (!h.alive_unit(target) || !h.range_ok(o, s, target)) return false;
    sp.applied = 1;
    sp.target = target;
    sp.next = frame + static_cast<uint32_t>(std::max(0, frames_of(class_fields<FlameThrowerFields>(s).fire_delay_secs, h.config().fps)));
    sp.counter = fire_frames(c);
    h.start_recharge(o, kFlameThrower);
    h.event(AbilityEventKind::EffectOn, kFlameThrower, o.id, target, frame);
    return true;
}

void update(ClassCall& c) {
    auto& [h, o, sp, s, frame] = c;
    combat::CombatSystem& cs = h.combat();
    const auto& f = class_fields<FlameThrowerFields>(s);
    const auto fps = static_cast<float>(h.config().fps);
    if (frame < sp.next) return;
    // r3h t06 (update 0x705e50): the flaming starts with FLAME_ATTACK (0x2d), index 0,
    // loop, blend 0.2, speed 1; nothing is played at the end (the release 0x7060e0 only unholds). [port] at the first
    // flame update (retail: once the turn toward the target is within 0.1 rad).
    if (sp.counter == fire_frames(c)) h.queue_play(o.id, kAnimFlameAttack, 0, true, 0.2f, 1.0f, frame);
    sp.counter = dec_wrap(sp.counter);
    const Vec3 me = h.position(o), facing = facing_of(h, o);
    // damage helper 0x705590: elapsed = Fire_Time_In_Secs - frames left / FPS; the
    // ability's own target is hit only once elapsed > Damage_Delay_In_Secs, other objects in the cone every frame;
    // per frame Damage_Amount / ((Fire_Time_In_Secs - Damage_Delay_In_Secs) x FPS). [port] A delay >= the fire
    // time spreads the amount over the fire time instead of dividing by <= 0.
    const float elapsed = f.fire_secs - static_cast<float>(sp.counter) / fps;
    const float span = f.fire_secs - f.damage_delay_secs;
    const float per = f.damage_amount / (span > 0.0f ? span * fps : static_cast<float>(fire_frames(c)));
    const bool target_due = elapsed > f.damage_delay_secs;
    for (size_t i = 0; i < cs.unit_count(); ++i) {
        const ObjectId u = cs.unit_id_at(i);
        if (!h.alive_unit(u) || !h.enemy(o.owner, cs.owner(u))) continue;
        if (u == sp.target && !target_due) continue;
        const Vec3 at = cs.position(u);
        if (combat::distance_xy(me, at) > s.max_range || !facing_within(facing, me, at, 0.5f * f.damage_arc)) continue;
        combat::DamageRequest r;
        r.victim = u;
        r.amount = per;
        r.kind = combat::kKindFire;
        r.source = o.id;
        cs.take_damage(r, frame);
        if (o.dead) return;
    }
    if (sp.counter <= 0) h.remove_special(o, sp, frame);
}

void parse(const ClassParse& p, SpecialAbilityDesc& s) {
    s.fields = FlameThrowerFields{.damage_amount = p.number("Damage_Amount"),
                                  .damage_arc = p.number("Damage_Arc_In_Degrees"),
                                  .fire_delay_secs = p.number("Fire_Delay"),
                                  .fire_secs = p.duration(),
                                  .damage_delay_secs = p.number("Damage_Delay_In_Secs", FlameThrowerFields{}.damage_delay_secs),
                                  .emitter_model = p.text("Flame_Emitter_Model_Name")};
}

}  // namespace

const ClassRules kFlameThrowerRules{.accepts = accepts_paired_enemy, .apply = apply, .update = update, .parse = parse};

std::string_view spent_flame_emitter(const ClassHost& h, const AbilityObject& user) {
    for (const SpecialState& sp : user.specials) {
        if (h.desc(sp).cls != SpecialClass::FlameThrower) continue;
        if (sp.applied) return {};  // still flaming
        // never flamed: the activate sets the fire frame (`next`), which the end keeps [port: a flame started on frame 0
        // with no Fire_Delay is not told apart]
        if (sp.next == 0) continue;
        if (const std::string& model = class_fields<FlameThrowerFields>(h.desc(sp)).emitter_model; !model.empty()) return model;
    }
    return {};
}

}  // namespace alamo::tactical::abilities
