// Maximum_Firepower_Attack_Ability: the user attacks the target while unit ability 45 counts down [M].
#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_rules.hpp"
#include "class_tools.hpp"

namespace alamo::tactical::abilities {
namespace {

bool apply(ClassCall& c, ObjectId target, int32_t) {
    auto& [h, o, sp, s, frame] = c;
    if (!h.alive_unit(target)) return false;
    sp.applied = 1;
    sp.target = target;
    o.active[kMaximumFirepower] = 1;
    h.start_active(o, kMaximumFirepower);
    h.sync_combat(o);
    if (o.combat_unit) h.combat().order_attack(o.id, target);
    h.event(AbilityEventKind::EffectOn, kMaximumFirepower, o.id, target, frame);
    return true;
}

void update(ClassCall& c) {  // until int(FPS x 45's Expiration_Seconds) or the target is lost
    auto& [h, o, sp, s, frame] = c;
    if (!h.alive_unit(sp.target) || (!counting_down(o, kMaximumFirepower) && o.cd.maximum[kMaximumFirepower] > 0))
        h.remove_special(o, sp, frame);
}

void remove(ClassCall& c) {
    auto& [h, o, sp, s, frame] = c;
    combat::CombatSystem& cs = h.combat();
    o.active[kMaximumFirepower] = 0;
    h.start_recharge(o, kMaximumFirepower);
    h.sync_combat(o);
    // s78n t05 (HERO_CLASH §8.2): 0x707390 clears the incognito flag (+0x3a1 & 0x10) of the team members. [port]
    // the user itself too (a non-team user stands for its own team).
    if (o.combat_unit && cs.has_unit(o.id)) cs.set_flag(o.id, combat::kUnitIncognito, false);
    if (o.is_container)
        for (const ObjectId m : o.members)
            if (cs.has_unit(m)) cs.set_flag(m, combat::kUnitIncognito, false);
    clear_effect(sp);
}

}  // namespace

const ClassRules kMaximumFirepowerRules{.accepts = accepts_paired_enemy, .apply = apply, .update = update, .remove = remove};

}  // namespace alamo::tactical::abilities
