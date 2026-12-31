// Cable_Ability (CableAttackAbility service 0x6f2d50, states 3 / 4 / 5): the user circles a walker with a cable until it trips or
// is held. [port] the cable render object and its end points are not modelled. The effect ends when the user or the walker is
// gone (or by Terminate_Effect_On_Move_Command), or when the user stops circling while the cable drops / pulls (#44 t03).
#include "cable.hpp"

#include <algorithm>

#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_parse.hpp"
#include "../class_rules.hpp"
#include "class_tools.hpp"

namespace alamo::tactical::abilities {
namespace {

constexpr uint8_t kPulling = 3, kWrapping = 4, kParalyzed = 5;  // SpecialState::phase, the states (+0x138)
constexpr uint8_t kKindCableAttack = 8;                         // Damage_Cable_Attack

// A paralyzed walker is unlocked (0x3a8e50(target, 0)) when no other cable holds it.
void remove(ClassCall& c) {
    if (AbilityObject* t = c.h.obj(c.sp.target); t && c.sp.phase == kParalyzed && t->cable_holds > 0)
        if (--t->cable_holds == 0) c.h.lock_pair(*t, kLockCable, false, c.frame);
    c.sp.phase = 0;
    c.sp.counter = 0;
}

bool apply(ClassCall& c, ObjectId target, int32_t) {
    auto& [h, o, sp, s, frame] = c;
    if (!h.alive_unit(target) || !h.range_ok(o, s, target)) return false;
    h.start_recharge(o, kCableAttack);
    if (h.host().cable_attack) h.host().cable_attack(o.id, target, s.min_range, s.max_range);  // §6.5
    if (sp.applied) remove(c);  // a cable still on another walker lets it go first
    sp.applied = 1;
    sp.target = target;
    sp.phase = kPulling;
    sp.counter = 0;
    h.event(AbilityEventKind::Unhandled, sp.trigger, o.id, target, frame);
    return true;
}

void pull(ClassCall& c) {
    auto& [h, o, sp, s, frame] = c;
    // 0x6f3180 [H]: each drop / pull service first checks the user's locomotor; one that
    // is not circling (state 0x26) ends the cable (0x6f2a30, state 7: no trip, no hold). A user without a
    // locomotor skips the check; the wrapping (0x6f3800) has none.
    if (h.host().circling && !h.host().circling(o.id)) {
        h.remove_special(o, sp, frame);
        return;
    }
    const auto& f = class_fields<CableFields>(s);
    sp.counter += 1;  // per service; at Drop + Pull the wrapping starts (counter 0)
    if (static_cast<float>(sp.counter) < f.drop_phase + f.pull_phase) return;
    if (h.host().cable_stop_circling) h.host().cable_stop_circling(o.id);  // #266: Stop_Circling (vf +0x280)
    sp.phase = kWrapping;
    sp.counter = 0;
}

void wrap(ClassCall& c) {  // 0x6f3800: +1 per service; past 30 the walker trips or is held
    auto& [h, o, sp, s, frame] = c;
    sp.counter += 1;
    if (sp.counter <= 30) return;
    AbilityObject* t = h.obj(sp.target);
    // Stopped = locomotor speed <= 0 and no path left (0x556840 <= 0.0001) [port: the movement host's moving
    // test]: held for max(int(Paralyze_Phase_Duration), 70) services, stopped and locked.
    if (t && !h.moving(*t)) {
        sp.phase = kParalyzed;
        sp.counter = std::max(static_cast<int32_t>(class_fields<CableFields>(s).paralyze_phase), 70);
        h.stop_order(sp.target, frame);  // 0x3a9880
        if (t->cable_holds++ == 0) h.lock_pair(*t, kLockCable, true, frame);
        return;
    }
    // Still walking: the trip. Take_Damage(kind 8, its current hull health, source = the
    // user): the walker dies through its Damage_Cable_Attack clone (CA_Die), or key 11 when deployed (S9 §1.2).
    combat::DamageRequest r;
    r.victim = sp.target;
    r.amount = h.combat().health(sp.target);
    r.kind = kKindCableAttack;
    r.source = o.id;
    h.remove_special(o, sp, frame);  // state 6: the cable fades (End_Effect, 0x48e920)
    h.combat().take_damage(r, frame);
}

void update(ClassCall& c) {
    auto& [h, o, sp, s, frame] = c;
    if (!h.alive_unit(sp.target) || o.dead) {
        h.remove_special(o, sp, frame);
        return;
    }
    switch (sp.phase) {
        case kPulling: pull(c); break;
        case kWrapping: wrap(c); break;
        case kParalyzed:  // -1 per service; below 1 unlock and end
            sp.counter = dec_wrap(sp.counter);
            if (sp.counter < 1) h.remove_special(o, sp, frame);
            break;
        default: break;
    }
}

void parse(const ClassParse& p, SpecialAbilityDesc& s) {
    s.fields = CableFields{p.number("Drop_Phase_Duration"), p.number("Pull_Phase_Duration"), p.number("Paralyze_Phase_Duration")};
}

}  // namespace

const ClassRules kCableRules{.accepts = accepts_paired_enemy, .apply = apply, .update = update, .remove = remove, .parse = parse};

}  // namespace alamo::tactical::abilities
