// Force_Lightning_Ability (TACTICAL_GAPS §2.3.6): one cast that deals each victim its current health.
#include "force_lightning.hpp"

#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_parse.hpp"
#include "class_tools.hpp"

namespace alamo::tactical::abilities {
namespace {

constexpr int32_t kAnimFlAttack = 0x28;  // §4.14

bool apply(ClassCall& c, ObjectId target, int32_t) {  // 0x6fd010
    auto& [h, o, sp, s, frame] = c;
    if (!h.alive_unit(target) || h.moving(o)) return false;
    if (h.anim_before(o, frame).type == kAnimFlAttack) return false;  // §4.14: refused while FL_Attack runs
    if (!h.range_ok(o, s, target)) return false;
    h.stop_order(o.id, frame);
    collect_victims(c, class_fields<ForceLightningFields>(s).victims, target, sp.victims);
    for (const ObjectId v : sp.victims) {  // each target takes its current health (kill-all, damage multipliers only)
        if (!h.alive_unit(v)) continue;
        combat::DamageRequest r;
        r.victim = v;
        r.amount = h.combat().health(v);
        r.kind = kKind4;
        r.source = o.id;
        h.combat().take_damage(r, frame);
    }
    h.start_recharge(o, kForceLightning);
    h.play_anim(o, kAnimFlAttack, {}, kDrawVariant, false, 1.0f, kAnimIdle, frame, 0.1f);  // §4.14: the cast lasts the clip
    h.event(AbilityEventKind::EffectOn, kForceLightning, o.id, target, frame);
    // vis1 t06 (ABILITY_PARTICLES §2.3): the target particle on the first entry of the victim list.
    if (!s.look.target_particle_effect.empty())
        h.visual(AbilityVisualKind::TargetParticle, frame, o.id, sp.victims.empty() ? target : sp.victims.front(), sp.desc);
    return true;  // the update is visuals only
}

bool keeps_busy(const ClassHost&, const SpecialAbilityDesc&, const SpecialState&, int32_t clip) { return clip == kAnimFlAttack; }

void parse(const ClassParse& p, SpecialAbilityDesc& s) {
    s.fields = ForceLightningFields{{p.max_targets(), p.targets_radius()}};
    p.lightning(s.look);
    // #1294: the ledger keys this row under Tractor_Beam_Attack_Ability (the field tables' label); retail's reader is
    // Force_Lightning's 0x6fd880 [H].
    s.look.start_lightning_frame = p.number("Start_Lightning_Frame_Number");
}

}  // namespace

const ClassRules kForceLightningRules{.accepts = accepts_paired_enemy, .apply = apply, .parse = parse, .keeps_busy = keeps_busy};

}  // namespace alamo::tactical::abilities
