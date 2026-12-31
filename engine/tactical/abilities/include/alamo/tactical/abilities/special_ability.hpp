// One special ability of an object type (an element of its <Abilities> list) as the ability classes and the presentation read it.
#pragma once
#include <any>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/tactical/abilities/ability_types.hpp"
#include "alamo/tactical/abilities/special_class.hpp"

namespace alamo::tactical::abilities {

// One special ability (<Tractor_Beam_Attack_Ability Name="...">, ...). Only the fields of the
// classes this module implements are interpreted; the rest are ignored.
// mcx4 t15 (presentation only; MCX4_T15_RE_ANSWERS "Force_Healing_Ability.Owner_Light_Effect_Type family": the base
// special ability table, every ability; MCX4_PRES_RE_ANSWERS_2 Q7): a model colour pulse. type 0 none, 1 Color_Flash,
// 2 Linear_Pulse, 3 Smooth_Pulse, 4 Two_Way_Pulse, 5 Continuous_Smooth_Pulse.
struct LightEffectDesc {
    uint8_t type = 0;
    float color[3] = {1.0f, 1.0f, 1.0f}, color2[3] = {1.0f, 1.0f, 1.0f};
    float duration = 0.0f;
    int32_t pulses = 1;
};
uint8_t light_effect_type_from_name(std::string_view name);  // "" / unknown -> 0; a number is taken as is (0..6)

// What the presentation shows of a special ability. Never saved or hashed; the rules only ask whether an effect is named.
struct AbilityLook {
    // R5 jamming visual (ABILITY_VISUALS §3). Sensor_Jamming_Ability:
    // Blob_Material_Name (ShadowBlobMaterials.xml), Blob_Color (R, G, B, A 0..255 in XML -> 0..1 here [M]), Show_Blob_To_Enemies,
    // Owner_Particle_Effect (a particle / GameObjectType name) and the first Owner_Particle_Bone_Name.
    // Force_Healing_Ability (ABILITY_PARTICLES §8): Heal_Range_Blob_Material, Blob_Color and the radius Heal_Range.
    std::string blob_material;
    float blob_radius = 0.0f;
    float blob_color[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    bool show_blob_to_enemies = false;
    std::string owner_particle_effect, owner_particle_bone;
    // vis1 t06 (ABILITY_PARTICLES §2-§4, §7): Target_Particle_Effect (any class)
    // with its Target_Particle_Bone_Name candidates (the first the target's model has, else the root), Stun_Ability
    // Stunned_Effect, Infection_Ability Infection_Particle (particle / GameObjectType names).
    std::string target_particle_effect;
    std::vector<std::string> target_particle_bones;
    std::string stunned_effect;
    std::string infection_particle;
    // vis1 t08 (ABILITY_PARTICLES §5): Drain_Life_Ability Drain_Effect_Name (a LightningEffect name),
    // Drain_Source_Bone_Name on the owner and Drain_Target_Bone_Name on each victim ("" = the object's target point).
    std::string drain_effect, drain_source_bone, drain_target_bone;
    // #728: Force_Lightning's LightningEffect and bones. Retail ForceLightning 0x6fdc40 runs one
    // Lightning_Effect_Name from the caster's Lightning_Source_Bone_Name to each victim's Lightning_Target_Bone_Name
    // (legacy docs/re/MCX4_T15_RE_ANSWERS.md "Hack_Ability.Lightning_Source_Bone_Name family" [M]: the rows the field
    // tables file under Hack_Ability are Force_Lightning_Ability's table 0xa3ea70).
    std::string lightning_effect, lightning_source_bone, lightning_target_bone;
    // #1294: Start_Lightning_Frame_Number (+0x188, ctor default 0 at 0x6fcb0b [H]): the update 0x6fd880
    // creates the bolts once the caster's FL clip frame (0x395550) reaches it. The field tables file the row under
    // Tractor_Beam_Attack_Ability (whose objects are only 0x188 bytes); FoC sets it on Emperor_Force_Lightning (8).
    float start_lightning_frame = 0.0f;
    // #1294: Leech_Shields_Ability Leech_Effect, the particle 0x7177a0 attaches to the victim while the
    // leech runs (0x38d580; destroyed by the end 0x717c70) [H].
    std::string leech_effect;
    // #1294: Blast_Ability Charging_Effect / Charged_Effect, attached to the caster (0x38d580) by the
    // activate 0x71c0b0 while it charges, then by the update 0x71c190 once charged, until the special ends [H]. FoC's
    // only Blast (Peacebringer_Blast) leaves both empty.
    std::string blast_charging_effect, blast_charged_effect;
    // #1294: Tactical_Bribe_Ability's bribe-success effects (0x5b07c0 [H]). Bribed_Effect_Small is
    // attached to the bribed unit (0x38d580); Bribed_Effect is a standalone object at the target's first attach bone (else
    // its model top) raised by Effect_Z_Offset.
    std::string bribed_effect, bribed_effect_small;
    float effect_z_offset = 0.0f;
};

struct SpecialAbilityDesc {
    std::string name;
    uint32_t name_crc = 0;  // name_crc(name), matched against UnitAbilityRecord::gui_name_crc
    std::string class_tag;  // XML element name
    SpecialClass cls = SpecialClass::Unsupported;
    ActivationStyle style = ActivationStyle::None;
    bool initially_enabled = true;  // Initially_Enabled [M default]
    // Target filter (0x48e290, TACTICAL_COMBAT §5.4.1): a listed type passes; else the categories must hit the CategoryMask
    // (empty = reject), then the excluded types reject. No tags: nothing passes. Tactical_Bribe never reads them.
    uint64_t applicable_categories = 0;
    uint64_t excluded_categories = 0;  // Excluded_Unit_Categories (+0x88): a type of these is no target (0x39f300)
    std::vector<int32_t> applicable_types, excluded_types;
    float min_range = 0.0f, max_range = 0.0f;    // Activation_Min_Range / Activation_Max_Range
    int32_t stacking_category = 0;
    LightEffectDesc owner_light, target_light;  // Owner_ / Target_Light_Effect_* (presentation only)
    bool must_be_bought_on_black_market = false;
    // mcx4 (Ability_Base +0x42, MCX4_T10_RE_ANSWERS §13): a move order of the owner ends this ability's effects at once.
    bool terminate_on_move = false;
    // Service interval of the class's per-frame update (vfunc +0x18). OI abilities: -1 (the default, and what the parser
    // leaves) = per class (special_service_interval with the battle's FPS, TACTICAL_GAPS §1.4: 0 / 1 / FPS / 10); >= 0
    // overrides it.
    int32_t service_interval = -1;
    // What the ability creates: the ProjectileDesc its class throws, sets off or leaves (Grenade_Type, Saber_Name, ...) and the
    // host TypeIndex of its object (Object_Type, Mine_Type, ...). Common, because the host renumbers the one and preloads the other.
    int32_t projectile = -1, spawn_type = -1;
    // The fields only this class reads: the struct of the class's module (src/classes/), through class_fields.
    std::any fields;
    AbilityLook look;
};

// Whose forces a Battlefield_Modifier_Ability covers with its entries; None: another class, or Reverse_Application_Logic.
enum class ModifierReach : uint8_t { None, Owner, Allies };
ModifierReach battlefield_modifier_reach(const SpecialAbilityDesc& s);

// `s`'s class fields; a record without any reads as the defaults.
template <class Fields>
const Fields& class_fields(const SpecialAbilityDesc& s) {
    static const Fields kDefaults{};
    const Fields* f = std::any_cast<Fields>(&s.fields);
    return f ? *f : kDefaults;
}

}  // namespace alamo::tactical::abilities
