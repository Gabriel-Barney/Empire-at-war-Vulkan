// Leech_Shields_Ability (REMAINING_GAPS §5.6): drains the target's shield; the user deals more damage meanwhile.
#include "leech_shields.hpp"

#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_parse.hpp"
#include "../class_rules.hpp"
#include "class_tools.hpp"

namespace alamo::tactical::abilities {
namespace {

using combat::ModList;

// vf30 0x7177a0: needs 58 (a live WEAPON_SPECIAL hardpoint), in range
bool apply(ClassCall& c, ObjectId target, int32_t) {
    auto& [h, o, sp, s, frame] = c;
    const auto& f = class_fields<LeechShieldsFields>(s);
    if (!h.alive_unit(target) || !h.range_ok(o, s, target) || !h.can(o, kLeechShields, false, true, frame)) return false;
    sp.applied = 1;
    sp.target = target;
    o.active[kLeechShields] = 1;  // 58 on
    // Damage_Multiplier: a PERMANENT entry (replace by source 0x3fe810) in the owner's OWN set, list 1 "damage
    // dealt", stacking category 0, keyed by the ability [M: source key = the ability name CRC]: all damage the
    // owner deals is x (1 + m) while draining.
    if (o.combat_unit)
        h.combat().set_unit_modifier(o.id, ModList::Damage, 0, f.damage_multiplier, combat::kPermanent, s.name_crc, o.id);
    sp.counter = frames_of(f.duration_secs, h.config().fps);
    h.start_recharge(o, kLeechShields);
    h.event(AbilityEventKind::EffectOn, kLeechShields, o.id, target, frame);
    return true;
}

// vf4 0x717d60: while Can_Activate(58), in range, accepted
void update(ClassCall& c) {
    auto& [h, o, sp, s, frame] = c;
    sp.counter = dec_wrap(sp.counter);
    if (!h.can(o, kLeechShields, false, true, frame) || !h.alive_unit(sp.target) || !h.range_ok(o, s, sp.target) ||
        !accepts_paired_enemy(h, o, s, sp.target, frame) || sp.counter <= 0 ||
        !drain_shield(h, sp.target, class_fields<LeechShieldsFields>(s).drain_per_second))
        h.remove_special(o, sp, frame);
}

// 0x717f70: 58 off, the list-1 entries of this source deleted, effect destroyed
void remove(ClassCall& c) {
    c.o.active[kLeechShields] = 0;
    if (c.o.combat_unit) c.h.combat().remove_unit_modifiers_in_list(c.o.id, ModList::Damage, c.o.id, c.s.name_crc);
    c.h.sync_combat(c.o);
    clear_effect(c.sp);
}

void parse(const ClassParse& p, SpecialAbilityDesc& s) {
    s.fields = LeechShieldsFields{p.duration(), p.damage_per_second(), p.number("Damage_Multiplier", 1.0f)};
    s.look.leech_effect = p.text("Leech_Effect");
}

}  // namespace

const ClassRules kLeechShieldsRules{.accepts = accepts_paired_enemy, .apply = apply, .update = update, .remove = remove, .parse = parse};

}  // namespace alamo::tactical::abilities
