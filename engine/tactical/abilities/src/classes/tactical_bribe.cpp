// Tactical_Bribe_Ability (TACTICAL_COMBAT §5.4.1): the player pays and the target changes sides at once.
#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_parse.hpp"
#include "../class_rules.hpp"
#include "class_tools.hpp"
#include "stealth.hpp"

namespace alamo::tactical::abilities {
namespace {

// 0x5b0ec0(U, T): c = T's Tactical_Bribe_Cost (int); c <= 1 -> 0; else c x the user type's corrupted / uncorrupted
// modifier by the battle planet. T = the team container of a member, else the target. -1: no cost data anywhere
// ([port] hosts without the field; the cost gate and the payment are skipped).
float cost_of(const ClassHost& h, const AbilityObject& o, ObjectId target) {
    const AbilityObject* x = h.obj(target);
    if (!x) return -1.0f;
    const AbilityObject* t = x->container != kNoObject ? h.obj(x->container) : nullptr;
    const AbilityObjectDesc* td = t ? &h.desc(*t) : nullptr;
    // [inferred] a container desc without the value falls back to the member's (the port's "Team" container type may not
    // carry its representative type's fields).
    if (!td || td->tactical_bribe_cost < 0) td = &h.desc(*x);
    if (td->tactical_bribe_cost < 0) return -1.0f;
    if (td->tactical_bribe_cost <= 1) return 0.0f;
    const AbilityObjectDesc& ud = h.desc(o);
    const bool corrupted = h.host().battle_planet_corrupted && h.host().battle_planet_corrupted();
    return static_cast<float>(td->tactical_bribe_cost) * (corrupted ? ud.bribe_modifier_corrupted : ud.bribe_modifier_uncorrupted);
}

// +0x28 (0x5b0f70). The Applicable_* / Excluded_* tags are never read.
bool accepts(const ClassHost& h, const AbilityObject& o, const SpecialAbilityDesc&, ObjectId target, uint32_t) {
    const combat::CombatSystem& cs = h.combat();
    // 1. a target with a model [port: a combat unit known here]; 7. +0x3a0 bits 0x40 (dying / dead), 0x80 (death clone,
    //    always with 0x40) and 0x02 (destroyed / removed) clear (§5.4.3 item 2) [port: alive covers all three].
    if (target == kNoObject || target == o.id || !cs.has_unit(target) || !h.alive_unit(target)) return false;
    const AbilityObject* x = h.obj(target);
    if (!x || x->dead) return false;
    // 2. an enemy of the user's owner (0x39a450: the target's owner, a team member's through its container [port: the
    //    combat owner, which change_owner keeps equal to the container's]).
    if (!h.enemy(o.owner, cs.owner(target))) return false;
    // 3. not already converted by a convert projectile (+0x3a2 & 0x04, §5.4.3 item 5; bribe / hack never set it).
    if (cs.flags(target) & combat::kUnitConverted) return false;
    // 4. T = the team container of a member (0x39b1a0), else the target.
    const AbilityObject* t = x->container != kNoObject ? h.obj(x->container) : nullptr;
    if (!t) t = x;
    const AbilityObjectDesc& td = h.desc(*t);
    const AbilityObjectDesc& xd = h.desc(*x);
    // 5. cost > 0 (c <= 1 rejects). -1 = no cost data [port]: no gate.
    const float cost = cost_of(h, o, target);
    if (cost >= 0.0f && !(cost > 0.0f)) return false;
    // 6. 0x395c10(T, all categories), in order (HERO_CLASH §7.3): CategoryMask != 0 ([inferred] a container desc with
    //    mask 0 uses the member's); not a vehicle taken over by a vehicle thief (T +0x3a2 & 0x08, §5.4.3 item 5);
    //    no PROXIMITY_MINE; Friendly_Damage_Amount <= 0; not Is_Named_Hero ([inferred] the member's flag counts too);
    //    T is not a build pad holding a live under-construction or finished object (+0x150, §5.4.3 item 1: the
    //    host's pad state; no vanilla effect, no shipped pad has a Tactical_Bribe_Cost > 1).
    const ObjectId tid = t != x ? x->container : target;
    uint64_t mask = td.category_mask;
    if (mask == 0 && t != x) mask = xd.category_mask;
    if (mask == 0) mask = cs.data().units[cs.desc_index(target)].category_mask;
    if (mask == 0) return false;
    if (cs.has_unit(tid) && (cs.flags(tid) & combat::kUnitStolenVehicle)) return false;
    if (td.proximity_mine || xd.proximity_mine) return false;
    if (td.friendly_damage_amount > 0.0f) return false;
    if (td.named_hero || xd.named_hero) return false;
    return !h.world().pad_occupied(tid);
}

void convert(ClassCall& c) {
    auto& [h, o, sp, s, frame] = c;
    if (AbilityObject* t = h.alive_unit(sp.target) ? h.obj(sp.target) : nullptr) {
        h.change_owner(*t, o.owner, frame);
        t->bribed = 1;  // #475: obj +0x3cc := 1 after the convert (0x5b07c0) [H]
        // cu8l t02 (CU8K_T02_T06_RE §2 row 0x5b0c8a): the bribe holds the bribed object after the owner change
        // [M: or its team container]
        h.stop_order(sp.target, frame, kStopHold);
    }
    h.remove_special(o, sp, frame);
}

// 0x5b07c0: range, the accept, then the credits: too few (or cost <= 0) -> the "cannot" event and return 1 without converting
// (the order is used up, S78M_T06 Q7); else break both stealth states, pay, convert. The range (§5.4.2) for a squad member X
// with container T: in range of T (R + 10) or of X, too close only to both; else X alone.
bool apply(ClassCall& c, ObjectId target, int32_t) {
    auto& [h, o, sp, s, frame] = c;
    if (!h.alive_unit(target) || !h.range_ok(o, s, target, true) || !accepts(h, o, s, target, frame)) return false;
    const float cost = cost_of(h, o, target);  // -1: no cost data [port], free
    if (cost >= 0.0f && (!(cost > 0.0f) || (h.host().pay_credits && !h.host().pay_credits(o.owner, cost)))) {
        h.event(AbilityEventKind::BribeRefused, sp.trigger, o.id, target, frame);
        return true;
    }
    h.event(AbilityEventKind::BribeApplied, sp.trigger, o.id, target, frame);  // SFXEvent_Success
    h.visual(AbilityVisualKind::Bribed, frame, o.id, target, sp.desc);  // #1294 the bribe effects (presentation)
    // 0x3a9880 on U and X [port: break_stealth only when stealthed, so no StealthBroken event otherwise]
    if (o.stealthed) break_stealth(h, o, frame);
    if (AbilityObject* x = h.obj(target); x && x->stealthed) break_stealth(h, *x, frame);
    // cu8l t02 (CU8K_T02_T06_RE §2 rows 0x5b0962 / 0x5b096a): the stop-and-holds of the user, then the target
    // (one draw each when not a squad member).
    h.stop_order(o.id, frame, kStopHold);
    h.stop_order(target, frame, kStopHold);
    sp.applied = 1;
    sp.target = target;
    sp.next = frame;
    h.start_recharge(o, kTacticalBribe);
    h.event(AbilityEventKind::EffectOn, sp.trigger, o.id, target, frame);
    convert(c);
    return true;
}

void parse(const ClassParse& p, SpecialAbilityDesc& s) {
    s.look.bribed_effect = p.text("Bribed_Effect");
    s.look.bribed_effect_small = p.text("Bribed_Effect_Small");
    s.look.effect_z_offset = p.number("Effect_Z_Offset");
}

}  // namespace

const ClassRules kTacticalBribeRules{.accepts = accepts, .apply = apply, .parse = parse, .credits = cost_of};

}  // namespace alamo::tactical::abilities
