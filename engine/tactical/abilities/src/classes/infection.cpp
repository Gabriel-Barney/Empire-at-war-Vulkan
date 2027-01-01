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

// 0x6ccbd0: resolve the bone at release. Only a successful creation starts recharge.
void launch(ClassCall& c, ObjectId target, const TossFields& toss) {
    auto& [h, o, sp, s, frame] = c;
    combat::ProjectileLaunch l = launch_of(c);
    l.from = toss_point(c, toss);
    l.target = target;
    if (!h.combat().launch_projectile(l, frame)) return;
    h.start_recharge(o, kInfection);
    h.event(AbilityEventKind::EffectOn, kInfection, o.id, target, frame);
}

void update(ClassCall& c) {
    auto& [h, o, sp, s, frame] = c;
    const TossFields& toss = class_fields<InfectionFields>(s).toss;
    // Check the start as well as the type: a replay of the same clip supersedes this throw.
    if (h.alive_unit(sp.target) && o.anim_start == sp.next && o.anim_type == h.anim_type_of(toss.anim)) {
        const float position = static_cast<float>(frame - sp.next) * o.anim_rate;
        if (position >= toss.spawn_frame) launch(c, sp.target, toss);
        else if (position < o.anim_end) return;
    }
    h.remove_special(o, sp, frame);
}

bool apply(ClassCall& c, ObjectId target, int32_t) {
    auto& [h, o, sp, s, frame] = c;
    if (sp.applied || !h.alive_unit(target) || !h.range_ok(o, s, target) || s.projectile < 0) return false;
    // cu8l t02 (CU8K_T02_T06_RE §2 row 0x6cc6eb): stop-and-hold the user (IG-88: one draw). [port] its movement
    // lock is not modelled (no release traced); after the hold it would draw nothing.
    h.stop_order(o.id, frame, kStopHold);
    const TossFields& toss = class_fields<InfectionFields>(s).toss;
    if (toss.anim.empty()) {
        launch(c, target, toss);
        return true;
    }
    // 0x6cc8d0: wait for Shoot_Anim to reach Spawn_Frame, including frame zero.
    const int32_t type = h.anim_type_of(toss.anim);
    if (type >= 0) h.play_anim(o, type, {}, kDrawVariant, false, 1.0f, kAnimIdle, frame);
    // A missing clip cancels the throw. Consume the command so targeting cannot retry the hold every tick.
    if (type < 0 || o.anim_type != type || o.anim_start != frame) return true;
    sp.applied = 1;
    sp.target = target;
    sp.next = frame;
    update(c);
    return true;
}

void parse(const ClassParse& p, SpecialAbilityDesc& s) {
    s.projectile = p.launched_projectile();
    s.fields = InfectionFields{p.number("Distance_To_Infect"), p.number("Seconds_To_Infect"), p.duration(), p.damage_per_second(),
                               p.categories("Infection_CategoryMask"),
                               {p.text("Shoot_Anim"), p.number("Spawn_Frame"), p.spawn_bone()}};
}

}  // namespace

// The accept does not read +0x3b4 (HERO_CLASH §5.2 table).
const ClassRules kInfectionRules{.accepts = accepts, .apply = apply, .update = update, .parse = parse};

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
