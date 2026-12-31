// Blast_Ability (REMAINING_GAPS §5.5): the user charges up holding its fire, then its WEAPON_SPECIAL hard points fire one
// charged shot each.
#include "blast.hpp"

#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_parse.hpp"
#include "../class_rules.hpp"
#include "class_tools.hpp"

namespace alamo::tactical::abilities {
namespace {

using combat::HardpointKind;

template <class User>  // AbilityObject, const or not
auto applied_blast(const ClassHost& h, User& user) -> decltype(user.specials.data()) {
    for (auto& sp : user.specials)
        if (sp.applied && h.desc(sp).cls == SpecialClass::Blast) return &sp;
    return nullptr;
}

// 0x71c0b0: counter := int(FPS x Charge_Up_Seconds)
bool apply(ClassCall& c, ObjectId, int32_t) {
    auto& [h, o, sp, s, frame] = c;
    sp.applied = 1;
    sp.counter = frames_of(class_fields<BlastFields>(s).charge_secs, h.config().fps);
    sp.phase = 0;
    h.start_recharge(o, kBlast);
    // s78n t12 (HERO_CLASH §8.4.2): the apply's last step sets +0x3a1 |= 0x10 on the user - the same incognito
    // bit as the vehicle thief's. Blast never clears it (no remove override, nothing in the update): it goes
    // only through Take_Damage (§8.4.1) or MaximumFirepower's end.
    if (o.combat_unit) h.combat().set_flag(o.id, combat::kUnitIncognito, true);
    h.event(AbilityEventKind::EffectOn, kBlast, o.id, kNoObject, frame);
    return true;
}

void update(ClassCall& c) {
    auto& [h, o, sp, s, frame] = c;
    if (sp.phase != 0) return;
    sp.counter = dec_wrap(sp.counter);
    if (sp.counter > 0) return;
    // 0x71c190 at 0: charging particle destroyed, "charged" mesh + particle, counter := -K (K = the WEAPON_SPECIAL hard
    // points, 0x397c10).
    sp.phase = 1;
    sp.counter = o.combat_unit ? -static_cast<int32_t>(h.combat().live_hardpoints(o.id, HardpointKind::WeaponSpecial)) : 0;
    h.event(AbilityEventKind::EffectOn, kBlast, o.id, kNoObject, frame);
    if (sp.counter == 0) h.remove_special(o, sp, frame);  // no special hard point: normal fire resumes at once
}

void parse(const ClassParse& p, SpecialAbilityDesc& s) {
    s.fields = BlastFields{p.charging_time(), p.number("Damage_Multiplier", 1.0f)};
    s.look.blast_charging_effect = p.text("Charging_Effect");
    s.look.blast_charged_effect = p.text("Charged_Effect");
}

}  // namespace

const ClassRules kBlastRules{.accepts = accepts_self, .apply = apply, .update = update, .parse = parse};

int32_t blast_counter(const ClassHost& h, const AbilityObject& user) {
    const SpecialState* sp = applied_blast(h, user);
    return sp ? sp->counter : 0;
}

bool blast_fire_gate(const ClassHost& h, const AbilityObject& user, const combat::HardpointDesc* hp, int32_t& projectile,
                     float& damage_scale) {
    //   > 0 charging: every hard point and weapon of the unit refuses;
    //   < 0 charged: only WEAPON_SPECIAL (type 10) hard points fire, with Blast_Ability_Fire_Projectile_Type (+0x220)
    //       when set (else Fire_Projectile_Type +0x210), damage x Damage_Multiplier.
    const SpecialState* sp = applied_blast(h, user);
    if (!sp || sp->counter == 0) return true;
    if (sp->counter > 0) return false;
    if (!hp || hp->kind != HardpointKind::WeaponSpecial) return false;
    if (hp->blast_projectile >= 0) projectile = hp->blast_projectile;
    damage_scale = class_fields<BlastFields>(h.desc(*sp)).damage_multiplier;
    return true;
}

void blast_shot_fired(ClassHost& h, AbilityObject& user, const combat::HardpointDesc* hp, uint32_t frame) {
    // Each charged shot does counter += 1; at 0 the charged state ends (meshes hidden, charged particle killed,
    // +0x398 := 0x3fffff) and normal fire resumes.
    if (!hp || hp->kind != HardpointKind::WeaponSpecial) return;
    SpecialState* sp = applied_blast(h, user);
    if (!sp || sp->counter >= 0) return;
    sp->counter += 1;
    if (sp->counter == 0) h.remove_special(user, *sp, frame);
}

}  // namespace alamo::tactical::abilities
