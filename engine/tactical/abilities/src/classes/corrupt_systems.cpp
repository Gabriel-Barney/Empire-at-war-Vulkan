// Corrupt_Systems_Ability (TACTICAL_GAPS §2.3.10): the victim's CORRUPT_SYSTEMS behaviour (0x58) drains its shield and scatters its
// shots until it expires.
#include "corrupt_systems.hpp"

#include "../class_parse.hpp"
#include "../class_rules.hpp"
#include "class_tools.hpp"

namespace alamo::tactical::abilities {
namespace {

bool apply(ClassCall& c, ObjectId target, int32_t) {
    auto& [h, o, sp, s, frame] = c;
    if (!h.alive_unit(target) || !h.range_ok(o, s, target)) return false;
    AbilityObject* v = h.obj(target);
    if (!v) return false;
    // stop-and-hold 0x3a9880 (0x71d40f, CU8K_T02_T06_RE §2) when the target is not corrupted yet
    if (!v->corrupted) h.stop_order(o.id, frame, kStopHold);
    v->corrupted = 1;
    sp.applied = 1;
    sp.target = target;
    sp.counter = frames_of(class_fields<CorruptSystemsFields>(s).duration_secs, h.config().fps);
    h.start_recharge(o, kCorruptSystems);
    h.event(AbilityEventKind::EffectOn, kCorruptSystems, o.id, target, frame);
    return true;
}

void update(ClassCall& c) {
    auto& [h, o, sp, s, frame] = c;
    sp.counter = dec_wrap(sp.counter);
    const bool live = h.alive_unit(sp.target);
    if (live) drain_shield(h, sp.target, class_fields<CorruptSystemsFields>(s).drain_per_second);
    if (sp.counter <= 0 || !live) h.remove_special(o, sp, frame);
}

void remove(ClassCall& c) {
    if (AbilityObject* v = c.h.obj(c.sp.target)) v->corrupted = 0;
    clear_effect(c.sp);
}

void parse(const ClassParse& p, SpecialAbilityDesc& s) {
    s.fields = CorruptSystemsFields{p.duration(), p.damage_per_second(), p.number("Inaccuracy_Radius")};
}

}  // namespace

const ClassRules kCorruptSystemsRules{.accepts = accepts_point, .apply = apply, .update = update, .remove = remove, .parse = parse};

// ledger: consumes Tractor_Beam_Attack_Ability.Inaccuracy_Radius
bool corrupted_inaccuracy(const ClassHost& h, ObjectId shooter, float& radius) {
    // MCX4_T10_RE_ANSWERS §15: Corrupt_Systems' apply 0x71d4a0 copies Inaccuracy_Radius into the victim's pack +0x14; the
    // own-weapon inaccuracy 0x549f80 reads it while the victim is corrupted. [port] The pack is the applied
    // SpecialState of the corrupting user; with several, the lowest user id (retail keeps the last apply's pack).
    const AbilityObject* v = h.obj(shooter);
    if (!v || !v->corrupted) return false;
    for (const AbilityObject& o : h.objects())
        for (const SpecialState& sp : o.specials)
            if (sp.applied && sp.target == shooter && h.desc(sp).cls == SpecialClass::CorruptSystems) {
                radius = class_fields<CorruptSystemsFields>(h.desc(sp)).inaccuracy_radius;
                return true;
            }
    return false;
}

}  // namespace alamo::tactical::abilities
