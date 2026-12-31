// Eat_Attack_Ability (TACTICAL_GAPS §2.3.8): the user grabs the target, destroys it and gains health.
#include "eat_attack.hpp"

#include <algorithm>

#include "alamo/tactical/combat/combat_system.hpp"
#include "class_tools.hpp"

namespace alamo::tactical::abilities {
namespace {

bool apply(ClassCall& c, ObjectId target, int32_t) {
    auto& [h, o, sp, s, frame] = c;
    const MeleeFields& m = class_fields<EatAttackFields>(s).attack;
    if (!h.alive_unit(target) || h.moving(o) || melee_running(c) || h.anim_busy(o, frame)) return false;
    if (!h.range_ok(o, s, target) || !melee_chance(c, m)) return false;
    melee_start(c, target, m, kDrawVariant);  // [port] the clip plays at the apply
    return true;
}

// the victim is held (its targeting off) [port: no bone attachment / re-own]
void grab(ClassCall& c, const EatAttackFields& f) {
    const ObjectId victim = c.sp.target;
    if (!c.h.alive_unit(victim)) return;
    c.h.stop_order(victim, c.frame);
    // r3h t04 (§4.14 Eat): the victim loops Target_Grabbed_Animation (0xFFFF, blend 0), else Idle index 0
    if (!c.h.queue_play(victim, c.h.anim_type_of(f.grabbed_anim), kDrawVariant, true, 0.0f, 1.0f, c.frame))
        c.h.queue_play(victim, 0, 0, true, 0.0f, 1.0f, c.frame);
}

void destroy(ClassCall& c, const EatAttackFields& f) {
    combat::CombatSystem& cs = c.h.combat();
    if (c.h.alive_unit(c.sp.target)) melee_hit(c, f.attack, c.sp.target, 1000000.0f);
    if (c.o.combat_unit && !c.o.dead)
        cs.set_health(c.o.id, std::min(cs.max_health(c.o.id), cs.health(c.o.id) + f.health_per_victim));
}

void update(ClassCall& c) {
    const auto& f = class_fields<EatAttackFields>(c.s);
    const MeleeClip clip = melee_clip(c, f.attack, c.sp.cooldown, true);
    if (clip.replaced) return;
    if (c.sp.phase == 0 && clip.at >= static_cast<float>(f.attachment_frame)) {
        c.sp.phase = 1;
        grab(c, f);
    }
    if (c.sp.phase == 1 && clip.at >= static_cast<float>(f.destruction_frame)) {
        c.sp.phase = 2;
        destroy(c, f);
    }
    if (c.sp.phase == 2 && clip.over && !c.o.dead) c.h.remove_special(c.o, c.sp, c.frame);
}

bool keeps_busy(const ClassHost& h, const SpecialAbilityDesc& s, const SpecialState&, int32_t clip) {
    const auto& f = class_fields<EatAttackFields>(s);
    // also its Target_Grabbed_Animation (+0x1d0) [M intent]
    return clip >= 0 && (clip == h.anim_type_of(f.attack.attack_anim) || clip == h.anim_type_of(f.grabbed_anim));
}

void parse(const ClassParse& p, SpecialAbilityDesc& s) {
    s.fields = EatAttackFields{melee_fields(p), p.text("Target_Grabbed_Animation"), p.e.int_or("Attachment_Frame", 0),
                               p.e.int_or("Target_Destruction_Frame", 0), p.number("Health_Per_Victim")};
}

}  // namespace

const ClassRules kEatAttackRules{.accepts = accepts_paired_enemy, .apply = apply, .update = update, .parse = parse,
                                 .keeps_busy = keeps_busy, .watches_shot_clips = true};

}  // namespace alamo::tactical::abilities
