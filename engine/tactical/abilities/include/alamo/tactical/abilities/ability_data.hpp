// S9 - read-only ability data: <Unit_Ability> records (Unit_Abilities_Data), special abilities
// (the type's <Abilities> list) and the per-object-type ability descriptor, plus their XML
// parsers (legacy docs/re/ABILITIES_HARDPOINTS.md 2.2, 3.1-3.10, xml_field_tables.md).
#pragma once
#include <any>
#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <utility>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/objects/ability_element.hpp"
#include "alamo/tactical/abilities/ability_types.hpp"
#include "alamo/tactical/abilities/unit_ability_desc.hpp"
#include "alamo/tactical/combat/combat_system.hpp"

namespace alamo::data {
class XmlNode;
}

namespace alamo::tactical::abilities {

// OI abilities: the CubicInterpolator (vtable 0x85c120, TACTICAL_GAPS §3.3) for ability curves (the Whirlwind
// Activation_Chance): points sorted by x, natural cubic spline (y'' = 0 at both ends), float; before the first point
// the first y, at or past the last point the last y.
struct CubicCurve {
    std::vector<float> x, y, y2;
    bool empty() const { return x.empty(); }
    void set(std::vector<std::pair<float, float>> points);  // sorts (stable) and builds the spline
    float eval(float v) const;
};

// One <Unit_Ability> (Unit_Abilities_Data entry).
struct UnitAbilityRecord {
    uint8_t type = 0;                    // Type (enum 2.1)
    UnitAbilityDesc combat;              // Mod_Multiplier / Mod_Flag / Armor_Type / range + inaccuracy overrides (#417)
    bool active_by_default = false;      // Active_By_Default (applied at spawn [port], open item 2)
    float effective_radius = 0.0f;       // Effective_Radius
    float recharge_seconds = 0.0f;       // Recharge_Seconds
    float expiration_seconds = 0.0f;     // Expiration_Seconds (<= 0: no active phase)
    // LURE pulses (CU8F_T04_T06_RE §3.1 [H]): every int(FPS x Pulse_Frequency_Secs) frames up to
    // Max_Number_Of_Pulses, then the behaviour suspends (AbilitySystem lure service).
    // Is_Pulsing (+0x2c) is parsed but has no reader in the original ([M]: LURE always pulses; the tag is even
    // registered as a float), so nothing reads it here either.
    bool is_pulsing = false;
    float pulse_frequency_secs = 0.0f;  // Pulse_Frequency_Secs (+0x30)
    int32_t max_pulses = 0;             // Max_Number_Of_Pulses (+0x34)
    std::string alternate_icon_name;         // Alternate_Icon_Name: button art instead of the type's (GUI only, t42)
    // mcx4 t14 (MCX4_PRES_RE_ANSWERS_2 Q5, getters 0x43f340 / 0x43ec50; GUI only): the button tooltip's name / description
    // text IDs instead of TEXT_TOOLTIP_ABILITY_<type>_NAME / _DESCRIPTION.
    std::string alternate_name_text, alternate_description_text;  // Alternate_Name_Text / Alternate_Description_Text
    std::string gui_activated_ability_name;  // special ability this forwards to (2.5)
    uint32_t gui_name_crc = 0;               // name_crc of it (+0x88)
    std::string spawned_object_type;
    // Max_Num_Spawned_Objects (+0xa0, cu8f t06, CU8F_T04_T06_RE §3.2 [H]): DEPLOY_TROOPERS only - Can_Activate(38) is
    // false while the unit's live deployed squads reach it. [port] -1 = tag absent: no cap (the record ctor's default
    // was not read [L]; every vanilla DEPLOY_TROOPERS user sets 2).
    int32_t max_spawned_objects = -1;
    float bomb_countdown_seconds = 0.0f;
    float area_effect_decal_distance = 0.0f;
    std::vector<std::string> projectile_override_names;  // Projectile_Types_Override
    std::vector<int32_t> projectile_override;            // resolved ProjectileDesc indices (-1 unknown)
    bool disable_movement = false;       // Disable_Movement
    bool friendly = false, stop_when_activated = false;
    int32_t target_position_z_offset = 0;
    bool must_be_bought_on_black_market = false;
    float damage_percent_when_activated = 0.0f;  // STIM_PACK self damage
    bool supports_autofire = false;
    std::string particle_effect;
    std::string armor_type_name;
    // ---- OI abilities ----
    int32_t spawned_type = -1;        // Spawned_Object_Type as a host TypeIndex (resolver.object_type), -1 unknown
    int32_t spawned_projectile = -1;  // ... as a ProjectileDesc index when it is a projectile type (resolver.projectile)
    // Target_Types (+0x38, host TypeIndex, XML order; -1 unknown): read only by the LURE pulse (exact type match,
    // cu8f t06, CU8F_T04_T06_RE §3.1).
    std::vector<int32_t> target_types;
    // REMAINING_GAPS §5.2: Owner_Attachment_Bone (+0x110), DEPLOY_TROOPERS spawn bones in list order (comma lists and
    // repeated tags both append).
    std::vector<std::string> owner_attachment_bones;
};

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
    float target_speed_decrease = 0.0f;          // Target_Speed_Decrease_Percent
    float target_damage_increase = 0.0f;         // Target_Damage_Increase_Percent (no reader, 3.5)
    int32_t stacking_category = 0;
    float damage_per_frame = 0.0f;               // energy weapon
    float duration_secs = 0.0f;                  // Duration_In_Secs (jamming fallback)
    float stealth_transition_time = 0.0f;  // parsed, not read by the sim: render-only fade (ABILITY_VISUALS §1.1)
    LightEffectDesc owner_light, target_light;  // Owner_ / Target_Light_Effect_* (presentation only)
    bool must_be_bought_on_black_market = false;
    // laser defense
    float defense_duration = 0.0f, protection_radius = 0.0f, zap_recharge = 0.0f, dist_travelled = 0.0f;
    uint32_t targeted_categories = 0;  // bit (1 << ProjectileCategory)
    // redirect / absorb blaster
    float redirect_chance = 0.0f, block_chance = 0.0f, reaction_arc_deg = 360.0f, absorb_chance = 0.0f;
    // mcx4 t23 (Redirect_Blaster +0x184 / +0x188, MCX4_T10_RE_ANSWERS §12): the spread (degrees) of a blocked shot sent
    // back, and whether an idle victim turns toward a shot from outside the reaction arc. Ctor defaults not read [M: 0].
    float max_redirect_angle_deg = 0.0f;
    bool turn_to_face_unblockable = false;
    // mcx4 (Ability_Base +0x42, MCX4_T10_RE_ANSWERS §13): a move order of the owner ends this ability's effects at once.
    bool terminate_on_move = false;
    // mcx4 (MCX4_T10_RE_ANSWERS §15): Hack / Repair Team_Member_With_Ability (host TypeIndex, -1 none): the team member
    // of that type acts for a user inside a team. Personal_Flame_Thrower Damage_Delay_In_Secs (ctor 0.2): the target is
    // hit only after that much of Fire_Time_In_Secs. Buzz_Droids Chase_Radius / Own_ / Enemy_Damage_Per_Second.
    int32_t team_member_type = -1;
    float flame_damage_delay = 0.2f;
    // #1294 (presentation only): Personal_Flame_Thrower_Ability Flame_Emitter_Model_Name (+0x198): when the flaming stops
    // (0x7060e0 -> 0x7061b0 with no target [H]) the model's particle proxy of this name stops emitting and is hidden; the
    // FLAME_ATTACK clip turns it on [M]. FoC p_flamethrower00.
    std::string flame_emitter_model_name;
    float chase_radius = 0.0f, own_damage_per_second = 0.0f, enemy_damage_per_second = 0.0f;
    float inaccuracy_radius = 0.0f;  // Corrupt_Systems Inaccuracy_Radius (+0x188)
    // mcx4 t06 (Absorb_Blaster_Ability +0x17c / +0x180, MCX4_RE_ANSWERS_TACTICAL §7): the heal of an absorbed shot =
    // Projectile_Damage x percentage + amount. Load checks: a percentage outside [0, 1] and a negative amount read as 0.
    float damage_absorb_percentage = 0.0f, damage_absorb_amount = 0.0f;
    // force sight (fog follow-up)
    float force_sight_duration = 0.0f;  // Force_Sight_Duration_In_Secs
    // Service interval of the class's per-frame update (vfunc +0x18). OI abilities: -1 (the default, and what the parser
    // leaves) = per class (special_service_interval with the battle's FPS, TACTICAL_GAPS §1.4: 0 / 1 / FPS / 10); >= 0
    // overrides it.
    int32_t service_interval = -1;
    // The fields only this class reads: the struct of the class's module (src/classes/), through class_fields.
    std::any fields;

    // ---- OI abilities: class fields (legacy docs/re/TACTICAL_GAPS.md §2.3; XML names in the comments) ----
    CubicCurve chance_curve;              // Activation_Chance with >= 2 values: (x, y) pairs (Whirlwind / Grenade)
    float activation_chance = 1.0f;       // Activation_Chance (one value)
    float damage_amount = 0.0f;           // Damage_Amount
    float damage_percentage = 0.0f;       // Damage_Percentage
    float damage_interval = 0.0f;         // Damage_Interval_In_Secs
    uint16_t damage_type = combat::kNoTypeId;  // Damage_Type (DamageArmorTable row)
    float damage_range = 0.0f;            // Damage_Range (Whirlwind) / Damage_Radius (Shield_Flare, Buzz)
    float travel_time = 0.0f;             // Travel_Time_In_Secs / Stun_ / Confuse_Travel_Time_In_Secs
    float wave_range = 0.0f;              // Stun_Range / Confuse_Range
    float wave_time = 0.0f;               // Stun_Time_In_Secs / Confuse_Time_In_Secs
    // Combat_Bonus (TACTICAL_COMBAT §4.3) / Enhance_Defense: per list (ModList index) value, 0 = no entry
    std::array<float, combat::kModListCount> bonus{};
    bool apply_to_all_allies = false;     // Apply_To_All_Allies / Affects_All_Allies
    bool reverse_logic = false;           // Reverse_Application_Logic
    // s78n t04 (TACTICAL_COMBAT §5.4.4 item 3a): Combat_Bonus Specific_Faction (+0x1a0, resolved into +0x1c0), as written;
    // "" = unset. AbilitySystem::set_host resolves it through AbilityHost::faction_index (unknown = unset, a warning).
    std::string specific_faction;
    // Battlefield_Modifier (§2.3.11)
    float fow_reveal_multiplier = 1.0f, reinforcement_time_multiplier = 1.0f, stealth_duration_multiplier = 1.0f,
          capture_time_multiplier = 1.0f, reinforcement_deploy_multiplier = 1.0f;
    // tru1 t02 (TRU1_A_RE_ANSWERS A1 step 6): Base_Shield_Upgrade (+0x190) - apply 0x6f02c0 adds an entry keyed by the
    // source to each affected player's base-shield upgrade list (CombatSystem::add_base_shield_upgrade), remove 0x6f13b0
    // deletes it (EL_ / RL_Enhanced_Base_Shield_Upgrade).
    bool base_shield_upgrade = false;
    // Garrison_Upgrade_Ability Additional_Garrison_Units (+0x188, count +0x190) as host TypeIndex values, list
    // order, a repeated name repeated. [port] Unknown names are dropped (retail stores what its type lookup gives).
    std::vector<int32_t> garrison_types;
    // Enable_Bombing_Runs (+0x191) / Enable_Special_Weapons (+0x192) / Enable_Planetary_Bombardment (+0x193) (cu8f t06,
    // CU8F_T04_T06_RE §3.3 [H]): the apply pushes a `true` entry (keyed by this source) onto each affected player's bool
    // list (AbilitySystem::player_gate), the remove deletes them; Reverse_Application_Logic swaps the two.
    bool enable_bombing_runs = false, enable_bombardment = false, enable_special_weapons = false;
    // Force_Healing (§2.3.1)
    float heal_range = 0.0f, heal_percent = 0.0f, heal_amount = 0.0f, heal_interval = 0.0f;
    bool single_target_heal = false;
    // Saber_Throw (CU8F_T01_T02_T07_RE §2.6): Catch_Dist (+0x180) and the Saber_Name projectile type's Max_Speed
    // (per frame; 0 = unknown), for the thrown-saber flight stand-in (saber_flight_frames).
    float catch_dist = 0.0f;
    float saber_speed = 0.0f;
    float saber_max_flight = 0.0f;  // the Saber_Name type's Projectile_Max_Flight_Distance (0 = unknown)
    int32_t saber_projectile = -1;  // the Saber_Name type's ProjectileDesc (the thrown saber), -1 unknown
    // Cable (CableAttackAbilityClass record +0x184 / +0x188 / +0x18c, frames): Drop_Phase_Duration,
    // Pull_Phase_Duration, Paralyze_Phase_Duration (FoC: 110 / 140 / 300).
    float cable_drop_phase = 0.0f, cable_pull_phase = 0.0f, cable_paralyze_phase = 0.0f;
    // Proximity_Mines (§2.3.3) / Buzz_Droids / Summon / Spawn / Radioactive (Object_Type, Mine_Type, ...)
    float activation_time = 0.0f;         // Activation_Time_In_Seconds
    float trigger_radius = 0.0f;          // Trigger_Radius
    int32_t spawn_type = -1;              // Mine_Type / Object_Type / Contamination_Object_Name (host TypeIndex)
    int32_t spawn_count = 0;              // Number_Of_Mines / Number_Of_Bombs
    float creation_delay = 0.0f;          // Creation_Delay_In_Seconds / Spray_Time_In_Secs / Charge_Up_Seconds
    // Grenade / Remote_Bomb / Cluster_Bomb / Infection (§2.3.5, §2.3.12)
    int32_t projectile = -1;              // Grenade_Type / Bomb_Type / Projectile_Type / Explosion_Type (ProjectileDesc)
    float spawn_frame = 0.0f;             // Grenade_Spawn_Frame / Spawn_Frame
    std::string toss_anim;                // Toss_Anim (animation type name; t03 clip timing, empty = none)
    std::string spawn_bone;               // Spawn_Bone (Remote_Bomb +0x198, LOB_SOLVER §3.5; empty = none) / Spawn_Bone_Name
    // mcx4 t06 (Spawn_Ability +0x194, MCX4_RE_ANSWERS_TACTICAL §14): the class's own cooldown, FPS x this from the
    // activation (ctor 1.0; a negative value reads as 0). Not the unit-ability record's Recharge_Seconds.
    float recharge_time_in_seconds = 1.0f;
    float fuse_time = 0.0f;               // Grenade_Explode_Timer_In_Secs / Detonation_Time_In_Secs
    bool requires_direct_command = false; // Requires_Direct_Player_Command
    // Force_Lightning / Hack / Repair (§2.3.6)
    int32_t max_targets = 0;              // Lightning_Max_Targets / Max_Drain_Victims / Max_Targets
    float targets_radius = 0.0f;          // Lightning_Targets_Radius / Drain_Radius
    // melee (§2.3.8)
    float arc_width = 0.0f, arc_min = 0.0f, arc_max = 0.0f, sweep_time = 0.0f, anim_speedup = 1.0f;
    bool right_to_left = false;
    std::string attack_anim;              // Attack_Animation (animation type name; t03 clip timing, empty = none)
    std::string grabbed_anim;             // Target_Grabbed_Animation (Eat +0x1d0: the held victim's loop; empty = none)
    // Arc_Sweep Attack_Animation_Subindex (+0x198) / Super_Laser Attack_Anim_Sub_Index (+0x188): the explicit variant
    // of the attack clip (OI follow-up t01, §4.14); 0 elsewhere.
    int32_t anim_sub_index = 0;
    int32_t damage_frame = 0, begin_damage_frame = 0, attachment_frame = 0, destruction_frame = 0;
    float health_per_victim = 0.0f;
    // Super_Laser (§2.3.9)
    int32_t fire_frame = 0;
    // cu8f t06 (CU8F_T04_T06_RE §3.4 [H]; ctor defaults Turn_Rate 10, Firing_Cone 45): Face_Target with
    // TACTICAL_SUPER_WEAPON turns the owner's yaw toward the target by at most Turn_Rate degrees per update (<= 0: the
    // type's turn rate) and starts the attack clip once |yaw error| <= Firing_Cone (>= 90 reads as 0.01); Fire_Continuation:
    // after the target is dropped the beam runs until now + int(FPS x value) with no damage.
    bool face_target = false;
    float turn_rate = 10.0f, firing_cone = 45.0f, fire_delay = 0.0f, fire_continuation = 0.0f;
    // Drain_Life / Leech_Shields / Blast / Corrupt_Systems / Flame thrower (§2.3.10, §2.3.12)
    float damage_per_second = 0.0f;       // Damage_Per_Second / Shield_Damage_Per_Second / Shield_Drain_Per_Second
    float charging_time = 0.0f;           // Charging_Time_In_Seconds / Charge_Up_Seconds
    bool should_heal = false;
    float damage_multiplier = 1.0f;       // Damage_Multiplier (Leech_Shields / Blast) [L: application not traced]
    float max_damage_per_victim = 0.0f;   // Max_Damage_Per_Victim (Shield_Flare)
    float damage_arc = 0.0f;              // Damage_Arc_In_Degrees (flame thrower)
    // Infection (Damage_Per_Second above, Duration_Of_Infection -> duration_secs)
    float distance_to_infect = 0.0f;      // Distance_To_Infect
    float seconds_to_infect = 0.0f;       // Seconds_To_Infect
    // Infection_CategoryMask (CU8F_T04_T06_RE §3.5 [H]): the spread's victim filter only (candidate type
    // CategoryMask & mask != 0; 0 = nothing catches it by proximity); a direct Causes_Infection hit is not filtered.
    uint64_t infection_categories = 0;
    // Enable_Ability / Cancel_Special
    uint32_t ability_name_crc = 0;        // Ability_Name / Special_Ability_Name
    // Permanent_Weapon_Swap
    int32_t weapon_index = 0;             // Weapon_Index
    // R5 jamming visual (ABILITY_VISUALS §3, presentation only: never hashed / saved, no sim reader). Sensor_Jamming_Ability:
    // Blob_Material_Name (ShadowBlobMaterials.xml), Blob_Color (R, G, B, A 0..255 in XML -> 0..1 here [M]), Show_Blob_To_Enemies,
    // Owner_Particle_Effect (a particle / GameObjectType name) and the first Owner_Particle_Bone_Name.
    std::string blob_material;
    float blob_color[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    bool show_blob_to_enemies = false;
    std::string owner_particle_effect, owner_particle_bone;
    // vis1 t06 (ABILITY_PARTICLES §2-§4, §7; presentation only like the jammer fields): Target_Particle_Effect (any class)
    // with its Target_Particle_Bone_Name candidates (the first the target's model has, else the root), Stun_Ability
    // Stunned_Effect, Infection_Ability Infection_Particle (particle / GameObjectType names).
    std::string target_particle_effect;
    std::vector<std::string> target_particle_bones;
    std::string stunned_effect;
    std::string infection_particle;
    // vis1 t08 (ABILITY_PARTICLES §5, presentation only): Drain_Life_Ability Drain_Effect_Name (a LightningEffect name),
    // Drain_Source_Bone_Name on the owner and Drain_Target_Bone_Name on each victim ("" = the object's target point).
    // Force_Healing_Ability (§8) fills blob_material from Heal_Range_Blob_Material and blob_color from Blob_Color.
    std::string drain_effect, drain_source_bone, drain_target_bone;
    // #728 (presentation only): Force_Lightning's LightningEffect and bones. Retail ForceLightning 0x6fdc40 runs one
    // Lightning_Effect_Name from the caster's Lightning_Source_Bone_Name to each victim's Lightning_Target_Bone_Name
    // (legacy docs/re/MCX4_T15_RE_ANSWERS.md "Hack_Ability.Lightning_Source_Bone_Name family" [M]: the rows the field
    // tables file under Hack_Ability are Force_Lightning_Ability's table 0xa3ea70).
    std::string lightning_effect, lightning_source_bone, lightning_target_bone;
    // #1294 (presentation only): Start_Lightning_Frame_Number (+0x188, ctor default 0 at 0x6fcb0b [H]): the update 0x6fd880
    // creates the bolts once the caster's FL clip frame (0x395550) reaches it. The field tables file the row under
    // Tractor_Beam_Attack_Ability (whose objects are only 0x188 bytes); FoC sets it on Emperor_Force_Lightning (8).
    float start_lightning_frame = 0.0f;
    // #1294 (presentation only): Leech_Shields_Ability Leech_Effect, the particle 0x7177a0 attaches to the victim while the
    // leech runs (0x38d580; destroyed by the end 0x717c70) [H].
    std::string leech_effect;
    // #1294 (presentation only): Blast_Ability Charging_Effect / Charged_Effect, attached to the caster (0x38d580) by the
    // activate 0x71c0b0 while it charges, then by the update 0x71c190 once charged, until the special ends [H]. FoC's
    // only Blast (Peacebringer_Blast) leaves both empty.
    std::string blast_charging_effect, blast_charged_effect;
    // #1294 (presentation only): Tactical_Bribe_Ability's bribe-success effects (0x5b07c0 [H]). Bribed_Effect_Small is
    // attached to the bribed unit (0x38d580); Bribed_Effect is a standalone object at the target's first attach bone (else
    // its model top) raised by Effect_Z_Offset.
    std::string bribed_effect, bribed_effect_small;
    float effect_z_offset = 0.0f;
};

// `s`'s class fields; a record without any reads as the defaults.
template <class Fields>
const Fields& class_fields(const SpecialAbilityDesc& s) {
    static const Fields kDefaults{};
    const Fields* f = std::any_cast<Fields>(&s.fields);
    return f ? *f : kDefaults;
}

// Ability description of one object type. Index = the host's ability-type index (for combat units
// usually the same index as the UnitDesc).
struct AbilityObjectDesc {
    std::string name;
    uint32_t name_crc = 0;                       // tractor-beam modifier source name (owner type name)
    std::vector<UnitAbilityRecord> unit_abilities;  // Unit_Abilities_Data, XML order
    std::vector<uint32_t> specials;              // AbilityData::specials indices, Abilities list order
    bool countdown = true;                       // has ABILITY_COUNTDOWN (behaviour 0x46)
    bool team_container = false;                 // has TEAM (squadron container)
    uint64_t category_mask = 0;                  // CategoryMask (tractor corvette rule, target filters)
    int32_t object_type = -1;                    // host TypeIndex (target filters)
    bool hero = false;                           // Is_Named_Hero || Is_Generic_Hero
    float stealth_detection_range = 0.0f;        // 0x3979d0: Target_Stealth_Units ? FOW reveal range : 0
    float passive_missile_shield_radius = 0.0f;  // Passive_Missile_Shield_Radius
    bool garrison_style = false;                 // obj +0x3a7 [M meaning]
    // Destroy_When_Stunned_Over_Water moved to combat::UnitDesc (the stun detonations test it, §4.12).
    // ---- Tactical_Bribe acceptance (TACTICAL_COMBAT §5.4.1, 0x5b0f70 / 0x5b0ec0 / 0x395c10) ----
    // Read from the target side (the team container for a member, else the unit) and the user side (the modifiers).
    // A team container's desc should carry its representative type's values (0x3973b0) [inferred].
    bool named_hero = false;              // Is_Named_Hero (type +0x13): never bribed (`hero` above also counts generic heroes)
    // Tactical_Bribe_Cost (type +0x2358, int): <= 1 = cannot be bribed. -1 = [port] the host supplied no value: the cost
    // gate is skipped and the bribe is free (hosts that predate the field).
    int32_t tactical_bribe_cost = -1;
    float bribe_modifier_corrupted = 1.0f;    // Bribe_Modifier_On_Corrupted_Planets (+0x23e4) [inferred default 1]
    float bribe_modifier_uncorrupted = 1.0f;  // Bribe_Modifier_On_Uncorrupted_Planets (+0x23e0) [inferred default 1]
    float friendly_damage_amount = 0.0f;      // Friendly_Damage_Amount (+0x23ec): > 0 cannot be bribed
    bool proximity_mine = false;              // has the PROXIMITY_MINE behaviour (0x55): cannot be bribed
    // cu8f t06 (CU8F_T04_T06_RE §3.4): has TACTICAL_SUPER_WEAPON (0x2c, slot +0x35e) - a Face_Target Super_Laser turns
    // through it; without it the attack clip starts at the apply.
    bool tactical_super_weapon = false;
    // s78m t05 (TACTICAL_COMBAT §5.4.3 item 4): Unique_Ground_Unit (type +0x1b60) / Unique_Space_Unit (+0x1b50) as host
    // TypeIndex, -1 none. A Combat_Bonus aura of this type never applies to units of those types.
    int32_t unique_ground_type = -1;
    int32_t unique_space_type = -1;
    // s78n t04 (TACTICAL_COMBAT §5.4.4 item 3b): Apply_Special_Ability_To_Self_On_Creation (type +0xe8): a Combat_Bonus
    // source of this type also offers its aura to itself at its creation. No shipped type sets it.
    bool apply_self_on_creation = false;
    // TRU1 t03 (legacy docs/re/TRU1_GRAVITY_FIELD.md): GRAVITY_CONTROL_FIELD (0x3a) generator values and the victim flag.
    bool gravity_field = false;                 // has the GRAVITY_CONTROL_FIELD behaviour
    float gravity_field_range = 0.0f;           // Gravity_Control_Field_Range (type +0x1f98)
    float gravity_field_slow_fraction = 0.0f;   // Gravity_Control_Field_Slow_Fraction (+0x1f9c); 0 = the field does nothing
    std::string gravity_field_effect;           // Gravity_Control_Field_Effect (presentation, per slowed unit)
    bool affected_by_gravity_field = false;     // Is_Affected_By_Gravity_Control_Field
    // mcx4 (MCX4_T10_RE_ANSWERS §15): a Buzz_Droids object type's victim filter (Special_Weapon_Valid_Targets, type
    // +0x1df0, against the candidate's CategoryMask) and its chase step per frame (Max_Speed, 0x370f00 [M: no mode factor]).
    uint64_t special_weapon_valid_targets = 0;
    float max_speed = 0.0f;
    // mcx4 (§5): Is_Force_Sensitive (type +0x15): HUNT prefers force-sensitive objects and goes to their exact position.
    bool force_sensitive = false;
};

struct AbilityData {
    std::vector<AbilityObjectDesc> objects;
    std::vector<SpecialAbilityDesc> specials;
};

// Name resolution hooks for the parsers (all optional).
struct AbilityResolvers {
    std::function<uint64_t(std::string_view)> category;  // one GameObjectCategoryType name -> mask bit(s), 0 unknown
    std::function<int32_t(std::string_view)> object_type;  // -1 unknown
    std::function<int32_t(std::string_view)> projectile;   // ProjectileDesc index, -1 unknown
    std::function<uint16_t(std::string_view)> armor;       // DamageArmorTable armor index, kNoTypeId unknown
    // OI abilities: DamageArmorTable damage index (Damage_Type of melee classes), kNoTypeId unknown; and whether a
    // type name is a projectile type (Spawned_Object_Type resolution; unset: names starting "Proj" [port]).
    std::function<uint16_t(std::string_view)> damage;
    std::function<bool(std::string_view)> is_projectile;
    // a type's Max_Speed by name (Saber_Throw's Saber_Name), without registering it as a ProjectileDesc; < 0
    // unknown.
    std::function<float(std::string_view)> type_max_speed;
    // a type's Projectile_Max_Flight_Distance by name (Saber_Throw's Saber_Name); < 0 unknown.
    std::function<float(std::string_view)> type_max_flight_distance;
};

// cu8j t03 (CU8F_T01_T02_T07_RE §2.7 item 4) [port stand-in for the LIGHT_SABER projectile, no path jitter]: the thrown
// saber's frames counted from the throw. Ltot = |T - P0| + |L - T| (3D: T the target point at the apply, P0 the spawn
// point, L the thrower), B = max travel = MFD + R(target) + |T.z - P0.z| (MFD <= 0: no limit), v = speed per frame:
// k_c = floor((Ltot - catch_dist) / v) + 1; v k_c < min(Ltot, B): caught at step k_c, the ability ends 11 frames later
// (SWORD_CATCH, 30 frames at speed 3); else no catch: the saber dies at min(ceil(Ltot / v), ceil(B / v)) and the ability
// ends then (epsilon 0 [M]). Luke (v 8, Catch_Dist 15, MFD 250): 150 units, B 275 -> no catch, end 35 (retail 35); 120
// units -> catch 29, end 40 (retail 43, the jitter detour). v <= 0: no flight (end 0).
struct SaberFlight {
    uint32_t catch_step = 0;  // 0 = no catch
    uint32_t end = 0;         // the ability's end (SAP +0x2e8 cleared), frames after the throw; 0 = no flight
};
SaberFlight saber_flight(float out_dist, float back_dist, float max_travel, float speed, float catch_dist);
// cu8j t03 [M]: the throw (anim 0x6c SWORD_THROW past its half, +3 frames a tick) comes 7 (or 8) frames after the apply.
// also the delay of the real throw (the host spawns the Saber_Name projectile then).
inline constexpr uint32_t kSaberThrowDelay = 7;

// "WEAPON_DELAY_MULTIPLIER" / "Weapon_Delay" -> 1..12, 0 unknown (case-insensitive, suffix optional).
uint8_t mod_kind_from_name(std::string_view name);
// 1..12 -> "WEAPON_DELAY" .. "TARGET_TAKE_DAMAGE" (no suffix), "" otherwise.
const char* mod_kind_name(uint8_t kind);
// "ALLOW_TARGET_DIMINISHING_FIREPOWER" -> 3 (1 WEAPONS_ENABLED[_FLAG], 2 CAN_BE_SQUASHED [M]), 0 unknown.
uint8_t mod_flag_from_name(std::string_view name);
// "Transport | Corvette" via the resolver; "All" = every bit.
uint64_t parse_category_mask(std::string_view text, const AbilityResolvers& r, std::vector<std::string>* diag = nullptr);
// MISSILE, ROCKET, ... -> bit mask of ProjectileCategory.
uint32_t parse_projectile_categories(std::string_view text);

// One <Unit_Ability> element. Unknown Type -> false (diagnostic). Values accept a trailing 'f'.
bool parse_unit_ability(const objects::AbilityElement& e, UnitAbilityRecord& out, const AbilityResolvers& r,
                        std::vector<std::string>* diag = nullptr);
// Every <Unit_Ability> under the type element's <Unit_Abilities_Data> children, in order.
std::vector<UnitAbilityRecord> parse_unit_abilities(const data::XmlNode& type_element, const AbilityResolvers& r,
                                                    std::vector<std::string>* diag = nullptr);
// One special-ability element (child of <Abilities>).
SpecialAbilityDesc parse_special_ability(const objects::AbilityElement& e, const AbilityResolvers& r,
                                         std::vector<std::string>* diag = nullptr);
// Every child of the type element's <Abilities> blocks, appended to data.specials; returns their indices.
std::vector<uint32_t> parse_special_abilities(const data::XmlNode& type_element, AbilityData& data, const AbilityResolvers& r,
                                              std::vector<std::string>* diag = nullptr);

// #417: the combat state of a unit of this type (its first two Unit_Abilities_Data entries, Mod_Multiplier system B)
// with slot activity `active` - what the ability system hands combat at spawn and at every activity change.
combat::UnitAbilityState combat_ability_state(const AbilityObjectDesc& d, const std::array<uint8_t, 2>& active);
// UnitDesc::infection from the type's first Infection_Ability special (`specials` = AbilityData::specials, the
// pool d.specials indexes); no such special -> has = false.
void link_infection(const AbilityObjectDesc& d, std::span<const SpecialAbilityDesc> specials, combat::UnitDesc& ud);

}  // namespace alamo::tactical::abilities
