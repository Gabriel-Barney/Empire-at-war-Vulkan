// Shield_Flare_Ability (TACTICAL_GAPS §2.3.12): after the charge-up the user's shield bursts on every enemy around it.
#include "shield_flare.hpp"

#include <algorithm>

#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_parse.hpp"
#include "../class_rules.hpp"
#include "class_tools.hpp"

namespace alamo::tactical::abilities {
namespace {

bool apply(ClassCall& c, ObjectId, int32_t) {
    auto& [h, o, sp, s, frame] = c;
    sp.applied = 1;
    sp.next = frame + static_cast<uint32_t>(std::max(0, frames_of(class_fields<ShieldFlareFields>(s).charge_secs, h.config().fps)));
    h.start_recharge(o, kShieldFlare);
    h.event(AbilityEventKind::EffectOn, kShieldFlare, o.id, kNoObject, frame);
    return true;
}

void update(ClassCall& c) {
    auto& [h, o, sp, s, frame] = c;
    combat::CombatSystem& cs = h.combat();
    const auto& f = class_fields<ShieldFlareFields>(s);
    if (frame < sp.next) return;
    const Vec3 me = h.position(o);
    const float amount = f.max_damage_per_victim * (o.combat_unit ? cs.shield_fraction(o.id) : 0.0f);  // [inferred: the scaling]
    for (size_t i = 0; i < cs.unit_count(); ++i) {
        const ObjectId u = cs.unit_id_at(i);
        if (!h.alive_unit(u) || !h.enemy(o.owner, cs.owner(u))) continue;
        if (combat::distance3(me, cs.position(u)) > f.damage_radius) continue;
        combat::DamageRequest r;
        r.victim = u;
        r.amount = amount;
        r.kind = combat::kKindNormal;
        r.source = o.id;
        cs.take_damage(r, frame);
        if (o.dead) return;
    }
    if (o.combat_unit) cs.set_shield(o.id, 0.0f);
    h.remove_special(o, sp, frame);
}

void parse(const ClassParse& p, SpecialAbilityDesc& s) {
    s.fields = ShieldFlareFields{p.charging_time(), p.damage_range(), p.number("Max_Damage_Per_Victim")};
}

}  // namespace

const ClassRules kShieldFlareRules{.accepts = accepts_self, .apply = apply, .update = update, .parse = parse};

}  // namespace alamo::tactical::abilities
