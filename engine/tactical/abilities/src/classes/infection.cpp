// Infection_Ability (TACTICAL_GAPS §2.3.12): throws Infection_Projectile (Causes_Infection). Combat attaches INFECTION on the hit
// and spreads it, from the values link_infection gives it.
#include "infection.hpp"

#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_parse.hpp"
#include "class_tools.hpp"
#include "creations.hpp"

namespace alamo::tactical::abilities {
namespace {

bool accepts(const ClassHost& h, const AbilityObject& user, const SpecialAbilityDesc& s, ObjectId target, uint32_t) {
    // 0x6cc810 passes Infection_CategoryMask (+0x1c0) alone to 0x39f300. The common applicability tags do not take part.
    if (target == user.id || !h.alive_unit(target)) return false;
    const auto& cs = h.combat();
    if (cs.flags(target) & combat::kUnitGarrisoned) return false;
    const auto& victim = cs.data().units[cs.desc_index(target)];
    return victim.has_locomotor && (victim.category_mask & class_fields<InfectionFields>(s).categories) != 0;
}

bool apply(ClassCall& c, ObjectId target, int32_t) {
    auto& [h, o, sp, s, frame] = c;
    if (!h.alive_unit(target) || !h.range_ok(o, s, target) || s.projectile < 0) return false;
    // cu8l t02 (CU8K_T02_T06_RE §2 row 0x6cc6eb): stop-and-hold the user (IG-88: one draw). [port] its movement
    // lock is not modelled (no release traced); after the hold it would draw nothing.
    h.stop_order(o.id, frame, kStopHold);
    combat::ProjectileLaunch l = launch_of(c);
    l.from = h.position(o);
    l.target = target;
    h.combat().launch_projectile(l, frame);
    h.start_recharge(o, kInfection);
    h.event(AbilityEventKind::EffectOn, kInfection, o.id, target, frame);
    return true;
}

void parse(const ClassParse& p, SpecialAbilityDesc& s) {
    s.projectile = p.launched_projectile();
    s.fields = InfectionFields{p.number("Distance_To_Infect"), p.number("Seconds_To_Infect"), p.duration(), p.damage_per_second(),
                               p.categories("Infection_CategoryMask")};
}

}  // namespace

// The accept does not read +0x3b4 (HERO_CLASH §5.2 table).
const ClassRules kInfectionRules{.accepts = accepts, .apply = apply, .parse = parse};

void link_infection(const AbilityObjectDesc& d, std::span<const SpecialAbilityDesc> specials, combat::UnitDesc& ud) {
    ud.infection = combat::InfectionDesc{};
    for (const uint32_t i : d.specials) {
        if (i >= specials.size() || specials[i].cls != SpecialClass::Infection) continue;
        const auto& f = class_fields<InfectionFields>(specials[i]);
        ud.infection.has = true;
        ud.infection.distance_to_infect = f.distance_to_infect;
        ud.infection.seconds_to_infect = f.seconds_to_infect;
        ud.infection.duration_secs = f.duration_secs;
        ud.infection.damage_per_second = f.damage_per_second;
        ud.infection.category_mask = f.categories;
        return;
    }
}

}  // namespace alamo::tactical::abilities
