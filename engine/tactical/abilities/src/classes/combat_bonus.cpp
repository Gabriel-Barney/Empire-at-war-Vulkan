// Combat_Bonus_Ability (TACTICAL_COMBAT §4.3, §5.4): permanent entries in the ModifierSet of every unit the aura takes, the
// ones that exist when it starts and each one added later.
#include "combat_bonus.hpp"

#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_parse.hpp"
#include "aura.hpp"

namespace alamo::tactical::abilities {
namespace {

using combat::ModList;

// CombatBonusAbilityClass accept vf +0x28 (0x6f4bf0, TACTICAL_COMBAT §5.4.3 item 4), in order.
bool takes(const ClassCall& c, const AbilityObject& t) {
    const ClassHost& h = c.h;
    if (!t.combat_unit || t.dead || !h.alive_unit(t.id)) return false;
    // 1. the target filter 0x48e290 always runs (§5.4.1: types, then categories - an empty mask rejects, then excluded
    //    types); with no filter tags the aura affects no unit.
    if (!h.target_filter(c.s, t.id)) return false;
    // 2. owner: with Specific_Faction resolved (+0x1c0, s78n t04, §5.4.4 item 3a) the target owner's faction (player
    //    +0x68) must equal it and the ally test is skipped [port: an owner without a known faction fails]; else the target
    //    is allied with the source's owner (0x39a230: relation == 0, own player included; a neutral player is not
    //    allied). Apply_To_All_Allies is not read here.
    if (const int32_t faction = h.named_faction(c.sp); faction >= 0) {
        if (!h.host().player_faction || h.host().player_faction(t.owner) != faction) return false;
    } else if (!h.friendly(c.o.owner, t.owner)) {
        return false;
    }
    // 3. the target's type is neither the source type's Unique_Ground_Unit (+0x1b60) nor Unique_Space_Unit (+0x1b50).
    const AbilityObjectDesc& sd = h.desc(c.o);
    const int32_t type = h.combat().data().units[h.combat().desc_index(t.id)].object_type;
    return type < 0 || (type != sd.unique_ground_type && type != sd.unique_space_type);
}

// CombatBonusAbilityClass::vf30 (0x6f42d0): one APPEND insert per non-zero field into the target object's set, stacking
// category = Stacking_Category, source = the ability's owner, permanent. Health: current += new max - old.
void give_to(ClassCall& c, AbilityObject& t) {
    combat::CombatSystem& cs = c.h.combat();
    if (!takes(c, t) || !cs.modifiers_of(t.id)) return;
    const auto& bonus = class_fields<CombatBonusFields>(c.s).bonus;
    const float before = cs.max_health(t.id);
    for (uint32_t l = 0; l < combat::kModListCount; ++l)
        if (bonus[l] != 0.0f)
            cs.insert_unit_modifier(t.id, static_cast<ModList>(l), c.s.stacking_category, bonus[l], combat::kPermanent, c.s.name_crc,
                                    c.o.id);
    if (bonus[static_cast<size_t>(ModList::MaxHealth)] == 0.0f) return;
    cs.modifier(t.id, ModList::MaxHealth);  // refresh the cached reduction
    cs.set_health(t.id, cs.health(t.id) + (cs.max_health(t.id) - before));
}

// s78n t04 (§5.4.4 item 3b, Create_Object 0x29f810): the new source offers its aura to every existing object but itself,
// unless its type has Apply_Special_Ability_To_Self_On_Creation (+0xe8).
void give(ClassCall& c) {
    for (AbilityObject& t : c.h.objects())  // ascending id
        if (t.id != c.o.id || c.h.desc(c.o).apply_self_on_creation) give_to(c, t);
}

void take(ClassCall& c) {
    combat::CombatSystem& cs = c.h.combat();
    for (const AbilityObject& t : c.h.objects()) {
        if (!t.combat_unit || !cs.has_unit(t.id)) continue;
        if (cs.remove_unit_modifiers(t.id, c.o.id, c.s.name_crc) == 0) continue;
        cs.modifier(t.id, ModList::MaxHealth);
        const float mh = cs.max_health(t.id);  // [M] health clamped to the new maximum
        if (cs.health(t.id) > mh) cs.set_health(t.id, mh);
    }
}

void parse(const ClassParse& p, SpecialAbilityDesc& s) {
    CombatBonusFields f;
    const auto set = [&f](ModList l, float v) { f.bonus[static_cast<size_t>(l)] = v; };
    set(ModList::MaxHealth, p.number("Health_Bonus_Percentage"));
    set(ModList::Damage, p.number("Damage_Bonus_Percentage"));
    set(ModList::MaxEnergy, p.number("Energy_Pool_Bonus_Percentage"));
    set(ModList::MaxShield, p.number("Shield_Bonus_Percentage"));
    set(ModList::MaxSpeed, p.number("Movement_Speed_Bonus_Percentage"));
    set(ModList::Defense, p.defense_bonus());
    set(ModList::AbilityRecharge, p.number("Ability_Recharge_Bonus_Percentage"));
    set(ModList::FireRange, p.number("Fire_Range_Bonus_Percentage"));
    set(ModList::BuildTime, p.number("Tactical_Build_Time_Bonus_Percentage"));
    set(ModList::FireRate, p.number("Fire_Rate_Bonus_Percentage"));  // [M: the fire-rate field name]
    f.specific_faction = p.e.text("Specific_Faction");
    s.fields = std::move(f);
}

std::string_view faction_name(const SpecialAbilityDesc& s) { return class_fields<CombatBonusFields>(s).specific_faction; }

}  // namespace

const ClassRules kCombatBonusRules{.apply = aura_apply<give>, .remove = aura_remove<take>, .parse = parse, .unit_added = give_to,
                                   .faction_name = faction_name, .service_frames = 0, .automatic = true};

}  // namespace alamo::tactical::abilities
