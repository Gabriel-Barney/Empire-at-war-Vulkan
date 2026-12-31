// Generic_Attack_Ability (TACTICAL_GAPS §2.3.8): one blow on the target at Damage_Frame_Number.
#include "generic_attack.hpp"

#include "class_tools.hpp"

namespace alamo::tactical::abilities {
namespace {

bool apply(ClassCall& c, ObjectId target, int32_t) {
    auto& [h, o, sp, s, frame] = c;
    const MeleeFields& m = class_fields<GenericAttackFields>(s).attack;
    if (!h.alive_unit(target) || h.moving(o)) return false;
    // §4.14: refused while its own Attack_Animation runs, in any phase, or the user is busy
    const int32_t clip = h.anim_before(o, frame).type;
    if ((clip >= 0 && clip == h.anim_type_of(m.attack_anim)) || h.anim_busy(o, frame)) return false;
    if (!h.range_ok(o, s, target) || !facing_target(h, o, target, 5.0f) || !melee_chance(c, m)) return false;
    melee_start(c, target, m, kDrawVariant);
    return true;
}

void update(ClassCall& c) {
    const auto& f = class_fields<GenericAttackFields>(c.s);
    const MeleeClip clip = melee_clip(c, f.attack, c.sp.cooldown, true);
    if (clip.replaced) return;
    if (c.sp.phase == 0 && clip.at >= static_cast<float>(f.damage_frame)) {
        c.sp.phase = 1;  // hit
        if (c.h.alive_unit(c.sp.target)) melee_hit(c, f.attack, c.sp.target, melee_damage(c, f.attack, c.sp.target));
    }
    if (c.sp.phase == 1 && clip.over && !c.o.dead) c.h.remove_special(c.o, c.sp, c.frame);
}

bool keeps_busy(const ClassHost& h, const SpecialAbilityDesc& s, const SpecialState&, int32_t clip) {
    return clip >= 0 && clip == h.anim_type_of(class_fields<GenericAttackFields>(s).attack.attack_anim);
}

void parse(const ClassParse& p, SpecialAbilityDesc& s) {
    s.fields = GenericAttackFields{melee_fields(p), p.e.int_or("Damage_Frame_Number", 0)};
}

}  // namespace

const ClassRules kGenericAttackRules{.accepts = accepts_paired_enemy, .apply = apply, .update = update, .parse = parse,
                                     .keeps_busy = keeps_busy, .watches_shot_clips = true};

}  // namespace alamo::tactical::abilities
