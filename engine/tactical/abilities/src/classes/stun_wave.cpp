// Stun_Ability (TACTICAL_GAPS §2.3.7): the wave stuns its victims.
#include "stun_wave.hpp"

#include "alamo/tactical/combat/combat_system.hpp"
#include "class_tools.hpp"

namespace alamo::tactical::abilities {
namespace {

bool apply(ClassCall& c, ObjectId target, int32_t) {
    return wave_apply(c, target, class_fields<StunWaveFields>(c.s).wave, kStun, nullptr);
}

void strike(ClassCall& c, ObjectId victim) {
    const int32_t frames = trunc_i32(class_fields<StunWaveFields>(c.s).stun_secs * 30.0f);  // literal 30.0
    // vis1 t06 (ABILITY_PARTICLES §4): each victim the apply stunned gets Stunned_Effect.
    if (c.h.combat().stun_unit(victim, frames, c.frame) && !c.s.look.stunned_effect.empty())
        c.h.visual(AbilityVisualKind::StunnedEffect, c.frame, c.o.id, victim, c.sp.desc);
}

void update(ClassCall& c) { wave_step<strike>(c, class_fields<StunWaveFields>(c.s).wave); }

void parse(const ClassParse& p, SpecialAbilityDesc& s) {
    s.fields = StunWaveFields{{p.wave_range(), p.travel_time()}, p.wave_time()};
    s.look.stunned_effect = p.text("Stunned_Effect");
}

}  // namespace

const ClassRules kStunWaveRules{.accepts = wave_accepts, .apply = apply, .update = update, .parse = parse};

}  // namespace alamo::tactical::abilities
