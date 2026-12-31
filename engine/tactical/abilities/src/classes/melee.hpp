// Arc_Sweep_Attack, Generic_Attack and Eat_Attack (TACTICAL_GAPS §2.3.8): an attack timed by the user's Attack_Animation, on
// sim frames x rate x Attack_Animation_Speedup (ABILITIES_HARDPOINTS §4.13).
#pragma once
#include <string>

#include "../class_parse.hpp"
#include "../class_rules.hpp"

namespace alamo::tactical::abilities {

struct MeleeFields {
    float chance = 1.0f;                       // Activation_Chance
    std::string attack_anim;                   // Attack_Animation (animation type name; empty = none)
    float anim_speedup = 1.0f;                 // Attack_Animation_Speedup
    float damage_amount = 0.0f;                // Damage_Amount
    float damage_percentage = 0.0f;            // Damage_Percentage of the victim's maximum health and shield
    uint16_t damage_type = combat::kNoTypeId;  // Damage_Type (DamageArmorTable row)
};
MeleeFields melee_fields(const ClassParse& p);

// §4.14 gate of Arc / Eat: the class's own effect runs, or the literal Attack (5) unless finished.
bool melee_running(const ClassCall& c);
// One synced draw <= Activation_Chance; a chance of 0 refuses without drawing.
bool melee_chance(ClassCall& c, const MeleeFields& m);
// The effect starts: the user stops and plays Attack_Animation, one-shot at the speedup, blend 0.2, then the default idle.
// `sp.cooldown` = the variant played, whose clip times the attack.
void melee_start(ClassCall& c, ObjectId target, const MeleeFields& m, uint32_t variant);

struct MeleeClip {
    bool replaced;  // another clip took its place (external_play): the effect was ended
    bool over;      // at its end; without a clip always, so the last frame-numbered event ends the effect
    float at;       // its frame
};
// `idle`: a replaced clip is followed by the default idle (§4.14 "What else ends them"). Only with clip data and a resolved
// type (a record was made at the apply).
MeleeClip melee_clip(ClassCall& c, const MeleeFields& m, int32_t variant, bool idle);
void melee_hit(ClassCall& c, const MeleeFields& m, ObjectId victim, float amount);
float melee_damage(const ClassCall& c, const MeleeFields& m, ObjectId victim);

}  // namespace alamo::tactical::abilities
