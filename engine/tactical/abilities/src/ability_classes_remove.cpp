#include "ability_classes_internal.hpp"

namespace alamo::tactical::abilities {

using combat::DamageRequest;
using combat::HardpointKind;
using combat::ModList;
using namespace class_detail;

// ================================================================================================
// remove (vf31)
// ================================================================================================

void AbilitySystem::class_remove(Obj& o, SpecialState& sp, uint32_t frame) {
    const SpecialAbilityDesc& s = data_->specials[sp.desc];
    if (const ClassRules* rules = class_rules(s.cls)) {
        ClassCall c{*this, o, sp, s, frame};
        if (rules->remove) rules->remove(c);
        else clear_effect(sp);
        return;
    }
    switch (s.cls) {
        case C::Cable:  // a paralyzed walker is unlocked (0x3a8e50(target, 0)) when no other cable holds it
            if (Obj* t = obj(sp.target); t && sp.phase == kCableParalyzed && t->cable_holds > 0)
                if (--t->cable_holds == 0) lock_pair(*t, kLockCable, false, frame);
            sp.phase = 0;
            sp.counter = 0;
            return;
        case C::CancelSpecial: {  // remove 0x6f40c0 - SAP_Enable_All on each disabled target, then End_Effect
            std::vector<ObjectId> v;
            v.swap(sp.victims);
            for (const ObjectId t : v) set_abilities_disabled(t, false, frame);
            break;
        }
        case C::SuperLaser:
            o.active[kSuperLaser] = 0;
            start_recharge(o, kSuperLaser);  // recharge at the end (0x42fb70, §1.11)
            sync_combat(o);
            break;
        case C::LeechShields:  // remove 0x717f70: 58 off, the list-1 entries of this source deleted, effect destroyed
            o.active[kLeechShields] = 0;
            if (o.combat_unit)
                combat_->remove_unit_modifiers_in_list(o.id, ModList::Damage, o.id, s.name_crc);
            sync_combat(o);
            break;
        case C::MaximumFirepower:
            o.active[kMaximumFirepower] = 0;
            start_recharge(o, kMaximumFirepower);
            sync_combat(o);
            // s78n t05 (HERO_CLASH §8.2): 0x707390 clears the incognito flag (+0x3a1 & 0x10) of the team members. [port]
            // the user itself too (a non-team user stands for its own team).
            if (o.combat_unit && combat_->has_unit(o.id)) combat_->set_flag(o.id, combat::kUnitIncognito, false);
            for (const ObjectId m : members_of(o.id))
                if (combat_->has_unit(m)) combat_->set_flag(m, combat::kUnitIncognito, false);
            break;
        case C::CorruptSystems:
            if (Obj* v = obj(sp.target)) v->corrupted = 0;
            break;
        case C::ForceCloak:
            if (o.stealthed) break_stealth(o, frame);
            break;
        default: break;
    }
    clear_effect(sp);
}

}  // namespace alamo::tactical::abilities
