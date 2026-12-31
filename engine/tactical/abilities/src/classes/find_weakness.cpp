// Find_Weakness_Ability (#1343, FindWeaknessAbilityClass): automatic; while the ability has no live marked object it marks the
// enemy unit (applicable categories / types) with the largest type Damage (+0xdec): a permanent Defense (list 0) entry of
// -Damage_Bonus_Percentage set by source (the owner), so allied fire deals 1 + bonus there.
#include "find_weakness.hpp"

#include <algorithm>

#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_parse.hpp"
#include "../class_rules.hpp"

namespace alamo::tactical::abilities {
namespace {

using combat::ModList;

bool apply(ClassCall& c, ObjectId, int32_t) {
    c.sp.applied = 1;
    return true;
}

// Candidates (query 0x2a9ff0 [M: every object of the battle]): a live combat unit that passes the ability's applicability
// (0x48e290: Applicable_Unit_Categories / Types) and is an enemy of the owner (0x39a4e0). The kept one has the largest type
// Damage (+0xdec); only a strictly larger one replaces it ([port] ascending id stands in for the query order).
ObjectId strongest_enemy(const ClassCall& c) {
    const combat::CombatSystem& cs = c.h.combat();
    ObjectId best = kNoObject;
    float best_damage = 0.0f;
    for (size_t i = 0; i < cs.unit_count(); ++i) {
        const ObjectId u = cs.unit_id_at(i);
        if (u == c.o.id || !c.h.alive_unit(u) || !c.h.enemy(c.o.owner, cs.owner(u)) || !c.h.target_filter(c.s, u)) continue;
        const float d = cs.data().units[cs.desc_index(u)].type_damage;
        if (best == kNoObject || d > best_damage) {
            best = u;
            best_damage = d;
        }
    }
    return best;
}

void update(ClassCall& c) {  // 0x6fb360 (decompiled.c 1234850-1235010) [H unless marked]
    auto& [h, o, sp, s, frame] = c;
    // The owner's per-ability list (+0x100, keyed by the ability name) drops gone objects; still a live one: nothing.
    if (!o.combat_unit || o.dead) return;
    if (sp.target != kNoObject) {
        if (h.alive_unit(sp.target)) return;
        sp.target = kNoObject;
        sp.victims.clear();
    }
    const ObjectId pick = strongest_enemy(c);
    if (pick == kNoObject) return;
    // 0x3fe810 on the pick: a permanent entry of -Damage_Bonus_Percentage (0x6fb740: a negative one is 0) with the
    // ability's Stacking_Category, set by source [M: the Defense list, list 0, used as 1 - r; the source is the owner,
    // keyed here by the ability name CRC where retail passes the owner's type name]. Then the pick joins the list
    // (0x48cca0 / 0x48e4d0: EffectOn) and 0x392ba0(pick, 4) starts its light pulse (the render's).
    const float bonus = class_fields<FindWeaknessFields>(s).damage_bonus;
    h.combat().set_unit_modifier(pick, ModList::Defense, s.stacking_category, -(bonus > 0.0f ? bonus : 0.0f), combat::kPermanent,
                                 s.name_crc, o.id);
    sp.target = pick;
    sp.victims.assign(1, pick);
    h.event(AbilityEventKind::EffectOn, sp.trigger, o.id, pick, frame);
}

// [port] the mark's entry goes with the ability (retail's removal not traced)
void remove(ClassCall& c) {
    if (c.sp.target != kNoObject && c.h.alive_unit(c.sp.target))
        c.h.combat().remove_unit_modifiers_in_list(c.sp.target, ModList::Defense, c.o.id, c.s.name_crc);
    clear_effect(c.sp);
}

void parse(const ClassParse& p, SpecialAbilityDesc& s) { s.fields = FindWeaknessFields{p.number("Damage_Bonus_Percentage")}; }

}  // namespace

const ClassRules kFindWeaknessRules{.apply = apply, .update = update, .remove = remove, .parse = parse, .automatic = true};

}  // namespace alamo::tactical::abilities
