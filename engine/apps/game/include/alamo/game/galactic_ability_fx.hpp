// #331: the visual half of a galactic ability's activation presentation 0x48e4d0(ability, user, target) [H for the
// code, M for the field names; docs/re/AUDIO_BINARY_ANSWERS.md §3]. Its sounds are GameAudioHost::galactic_ability_effect.
//
//   user    the owner light effect (+0xb0 type, +0xb4 colour, +0xc0 colour 2, +0xcc duration, +0xd0 pulse count),
//           started only when the user runs no colour effect; Owner_Particle_Effect (+0x100) attached at the first bone
//           of Owner_Particle_Bone_Name (+0x108) the user's model has, else ROOT (0x48e6b0).
//   target  the target light effect (0x48e880: +0xd4 .. +0xf4, the same "runs none" gate) and Target_Particle_Effect
//           (+0x128) at the first bone of Target_Particle_Bone_Name (+0x130), else ROOT.
//
// galactic_ability_fx reads those fields from the <Abilities> entry `ability` of the hero type (the entry that
// GameAudioHost::ability_sfx_named reads the sounds from). Presentation only: the host shows it on the galactic map.
#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/objects/game_object_types.hpp"
#include "alamo/tactical/abilities/special_ability.hpp"

namespace alamo::game {

// One particle of 0x48e6b0: a Particle object type (its Galactic_Model_Name is the system) and the candidate bones.
struct GalacticAbilityParticle {
    std::string type;                // the Particle type name; "" = none
    std::vector<std::string> bones;  // tried in order; none of them on the model (or empty): ROOT
    // The particle object's Particle_Lifetime_Frames (30 Hz frames): its system is released (stops spawning, its
    // particles finish) when the object would be removed. [port] unset / <= 0: 30, the tactical default
    // (TacticalBattle particle_default_lifetime).
    int32_t lifetime_frames = 30;
};

struct GalacticAbilityFx {
    tactical::abilities::LightEffectDesc owner_light, target_light;  // type 0 = none
    GalacticAbilityParticle owner_particle, target_particle;
    bool empty() const {
        return owner_light.type == 0 && target_light.type == 0 && owner_particle.type.empty() && target_particle.type.empty();
    }
};

// The fields of the type's <Abilities> entry named `ability` (case-insensitive); all none when there is no such entry.
GalacticAbilityFx galactic_ability_fx(const objects::GameObjectTypes& types, objects::TypeIndex hero_type, std::string_view ability);

}  // namespace alamo::game
