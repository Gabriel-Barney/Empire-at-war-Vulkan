#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "alamo/tactical/combat/formulas.hpp"
#include "alamo/tactical/combat/surface_fx.hpp"
#include "alamo/tactical/combat/tables.hpp"
#include "alamo/tactical/geometry.hpp"

namespace alamo::data {
struct GameConstants;
}

namespace alamo::tactical::combat {

using ObjectId = int32_t;
inline constexpr ObjectId kNoObject = 0x3FFFFF;  // = objects::kNoObjectId

// Hardpoint type enum (SPACE_AND_OPEN B.10 / TACTICAL_COMBAT 5.1).
enum class HardpointKind : uint8_t {
    Engine = 0,
    ShieldGenerator = 1,
    GravityWell = 2,
    FighterBay = 3,
    TractorBeam = 4,
    WeaponLaser = 5,
    WeaponMissile = 6,
    WeaponTorpedo = 7,
    WeaponIonCannon = 8,
    WeaponMassDriver = 9,
    WeaponSpecial = 10,
    EnableSpecialAbility = 11,
    DummyArt = 12,
};
inline bool is_weapon(HardpointKind k) {
    return static_cast<uint8_t>(k) >= 5 && static_cast<uint8_t>(k) <= 10;
}

// tDamageType kinds known so far (section 3.6, [M]). 6 = owner death killing its hardpoints, 15 =
// no death clone, 0x11 = converted-unit decay (legacy docs/re/ABILITIES_HARDPOINTS.md 1.3, 4.9, 4.10).
enum DamageKind : uint8_t {
    kKindDebug = 0,
    kKindNormal = 1,
    kKindHardpointDeath = 6,
    kKindFire = 7,
    kKindDeployed = 11,
    kKindDeployedOther = 12,
    kKindVehicleThief = 13,
    kKindNoDeathClone = 15,
    kKindConvertedDecay = 0x11,
    kKindTerrain = 0x13,  // SurfaceFX Terrain_Damage (damage ground / lava), 0x5ee820 [M name]
    kKindInfection = 0x14,
    kKindBypassShield = 22,
};

// Projectile_Category (0x469280) [H] (legacy docs/re/ABILITIES_HARDPOINTS.md 4.3).
enum class ProjectileCategory : uint8_t {
    Default = 0,
    Missile = 1,
    Bomb = 2,
    Grenade = 3,
    Rocket = 4,
    StaticBomb = 5,
    MptlRocket = 6,
    Laser = 7,
    LightSaber = 8,
    ClusterBomb = 9,
};

// Distance from the blast center determines when and how much damage each victim takes.
struct BlastPropagation {
    bool operator==(const BlastPropagation&) const = default;
    float max_delay_secs = 0.0f;  // Max_Secs_For_AE_Delayed_Damage (0x4c800b reads type +0x2460 as float seconds)
    bool dropoff = false;         // Projectile_Blast_Area_Dropoff (+0xaa): the tiered falloff below applies
    int32_t dropoff_tiers = 5;    // Projectile_Blast_Area_Dropoff_Tiers (+0x488); type ctor 0x367250 default 5
};

struct ProjectileDesc {
    std::string name;
    float max_speed = 0.0f;                // Max_Speed, per frame
    float damage = 0.0f;                   // Projectile_Damage
    uint16_t damage_type = kNoTypeId;      // Damage_Type -> DamageArmorTable row
    uint8_t damage_kind = kKindNormal;     // tDamageType passed to Take_Damage (pack +0x70)
    bool does_shield_damage = true;        // Projectile_Does_Shield_Damage
    bool does_hitpoint_damage = true;      // Projectile_Does_Hitpoint_Damage
    bool homing = false;                   // Projectile_Category 1 [L: re-aims at the target each step]
    bool lobbed = false;                   // Projectile_Category 3 (range = Max_Speed^2 / (gravity x lob mod))
    // S8 t04 (legacy docs/re/LOB_SOLVER.md §1.1): G = Projectile_Grenade_Gravity (+0x1e80) x Projectile_Grenade_Gravity_Lob_Mod
    // (+0x1e84); constructor defaults 1.05 / 5.02, an XML 0 is kept (G = 0). Category-3 shots (`lobbed`) launch on the
    // lob solver's arc (formulas.hpp lob_solve; hardpoint shots straight at the aim point) and fly lob_position.
    float lob_mod = 5.02f;
    float grenade_gravity = 1.05f;
    bool can_lob_slower = false;           // Projectile_Grenade_Can_Lob_Slower (+0x4a): the 0.8 speed steps
    bool sticks_on_collision = false;      // Projectile_Grenade_Sticks_On_Collision (+0x4b): attach / rest, no damage
    // Friendly_Damage_Amount (+0x23ec). > 0: the sweep also tests the own player (TACTICAL_COMBAT §3.4 step 3),
    // and DETONATE_REMOTE_BOMB detonates such bombs, damaging an own parent by it (LOB_SOLVER §3.5).
    float friendly_damage_amount = 0.0f;
    float max_flight_distance = 0.0f;      // Projectile_Max_Flight_Distance
    float max_lifetime = 0.0f;             // Projectile_Max_Lifetime (seconds)
    float blast_area_damage = 0.0f;        // Projectile_Blast_Area_Damage
    float blast_area_range = 0.0f;         // Projectile_Blast_Area_Range
    BlastPropagation blast;
    int32_t blast_max_victims = 0;         // Projectile_Blast_Area_Max_Victims (0 = no cap)
    // tru1 t04 (TACTICAL_COMBAT §3.5 area damage step 2, TACTICAL_GAPS §6.5 field 0x43): Projectile_Blast_Area_Immune_Faction
    // as name_crc of the trimmed faction name, 0 = unset. Set: the blast visits every player (own, allied, neutral)
    // except those whose faction it names; unset: enemies only.
    uint32_t blast_immune_faction = 0;
    // mcx4 t18 (Projectile_Bomb_Fall_Accel_Rate +0x1e88, MCX4_RE_ANSWERS_TACTICAL §12): a BOMB / CLUSTER_BOMB shot's fall
    // speed grows by this many units per frame each move (units per frame squared; 0 = straight flight).
    float bomb_fall_accel = 0.0f;
    float damage_delay_secs = 0.0f;        // Projectile_Damage_Delay_Secs
    bool damages_random_hardpoints = false;  // Projectile_Damages_Random_Hard_Points
    // ---- S9 ----
    ProjectileCategory category = ProjectileCategory::Default;  // flight dispatch + missile-shield test
    // Ion stun on detonation (behaviour 0x45, legacy docs/re/ABILITIES_HARDPOINTS.md 4.4) [H].
    bool ion_stun = false;                  // Projectile_Ion_Stun_On_Detonation
    float ion_stun_duration = 0.0f;         // seconds
    float ion_stun_speed_reduction = 0.0f;  // list 5 entry = -value
    float ion_stun_shot_rate_reduction = 0.0f;  // list 6 entry = -value
    bool ion_stun_stack_duration = false;
    // Projectile_Ion_Stun_Radius: a path switch only (0 = the hit victim; else the area stun, whose radius is stun_radius)
    float ion_stun_radius = 0.0f;
    // Energy pool (4.7) [H]
    float energy_per_shot = 0.0f;           // Projectile_Energy_Per_Shot
    bool does_energy_damage = false;        // Projectile_Does_Energy_Damage
    // cu8f t02 (legacy docs/re/CU8F_T01_T02_T07_RE.md §2.4): any energy absorbed from the victim's pool -> CombatHooks::engines_drained.
    bool disables_engines_when_drained = false;  // Projectile_Disables_Engines_When_Power_Drained
    float disable_engines_duration = 0.0f;       // Projectile_Disable_Engines_Duration (seconds)
    // Saber/redirect listeners (TACTICAL_COMBAT 3.8) [M]
    float redirect_chance_modifier = 1.0f;  // Projectile_Redirect_Chance_Modifier
    float block_chance_modifier = 1.0f;     // Projectile_Block_Chance_Modifier
    // S9 t05 (legacy docs/re/S9_DEATH_CLONE_SHIELDS.md §2.3): Max_Rate_Of_Turn (type +0x38c, type default 2.3) in degrees per flight
    // step. Types without generic PROJECTILE also apply the mode's Object_Max_Speed_Multiplier. This limits homing,
    // missile-shield turns and rocket facing. Zero leaves the direction unchanged.
    float max_rate_of_turn = 2.3f;
    bool generic_projectile = false;  // PROJECTILE in Behavior, including inherited bits
    // S9 t04 (§1.5): Causes_Infection (+0xa7): a hit attaches / resumes the victim's INFECTION behaviour (kUnitInfected).
    bool causes_infection = false;
    // ---- OI abilities: detonation effects 0x4cb070 (TACTICAL_GAPS §1.10). Category masks: 0 = every category [M]. ----
    bool stun = false;                       // Projectile_Stun_On_Detonation (land only)
    int32_t stun_frames = 0;                 // Projectile_Stun_Duration_Frames
    float stun_radius = 0.0f;                // Projectile_Stun_Radius
    uint64_t stun_mask = 0;                  // Projectile_Stun_Victims_Category_Mask
    std::vector<int32_t> stun_types;         // Projectile_Stun_Victims_Unit_Types (either passes)
    bool distract = false;                   // Projectile_Distract_On_Detonation
    float distract_radius = 0.0f;
    uint64_t distract_mask = 0;
    bool heal = false;                       // Projectile_Instant_Heal_On_Detonation
    float heal_radius = 0.0f;
    uint64_t heal_mask = 0;
    int32_t heal_amount = 0;                 // Projectile_Instant_Heal_Health_Increase (int)
    bool convert = false;                    // Projectile_Convert_Enemy_On_Detonation
    float convert_radius = 0.0f;
    uint64_t convert_mask = 0;
    bool invulnerability = false;            // Projectile_Cause_Invulnerability_On_Detonation
    int32_t invulnerability_frames = 0;
    float invulnerability_radius = 0.0f;
    int32_t invulnerability_max_targets = 0;
    uint64_t invulnerability_mask = 0;
    bool weaken = false;                     // Projectile_Weaken_Enemy_On_Detonation
    float weaken_seconds = 0.0f, weaken_radius = 0.0f, weaken_take_increase = 0.0f, weaken_cause_reduction = 0.0f;
    uint64_t weaken_mask = 0;
    uint8_t combat_mod = 0;                  // Projectile_Combat_Mod: ModList index + 1 (code 0x52 enum), 0 none
    float combat_mod_seconds = 0.0f, combat_mod_value = 0.0f;
    uint64_t combat_mod_mask = 0;
    // ---- ROCKET / MPTL_ROCKET spline flight (legacy docs/re/S9_DEATH_CLONE_SHIELDS.md §2.4, rocket.hpp) ----
    // The three distances: type +0x1fec / +0x1ff0 / +0x1ff4 (schema "int", read by the float converter 0x8); floats here.
    float rocket_straight_distance = 0.0f;  // Projectile_Rocket_Straight_Distance (space initial plan)
    // Projectile_Rocket_Curve_Distance. Every ROCKET / MPTL_ROCKET flies the spline; 0 (the XML default) builds no legs.
    float rocket_curve_distance = 0.0f;
    float rocket_curve_offset = 0.0f;              // Projectile_Rocket_Curve_Offset
    bool target_point_on_terrain = false;          // Projectile_Target_Point_On_Terrain (type +0x7f)
    bool explode_when_reached_target_radius = false;  // Explode_When_Reached_Target_Radius (type +0x7e)

    bool operator==(const ProjectileDesc&) const = default;  // every field (catalog vs strike builder test)
};

struct InaccuracyEntry {
    uint64_t category_mask = 0;  // Fire_Inaccuracy_Distance category
    float distance = 0.0f;
};
struct WeaponDelayEntry {
    uint8_t ability_type = 0;  // per-mode delay table (+0x250 + ability_type x 4)
    float factor = 1.0f;
};

struct TurretAngles {  // degrees
    float pitch = 0.0f, yaw = 0.0f;
};
// Where a turret turns: the bind-pose position and z axis (unit length) of its bone, unit-local.
struct TurretMount {
    Vec3 pivot;
    Vec3 axis{0.0f, 0.0f, 1.0f};
    bool missing = false;  // the model lacks the bone: a TURRET then cannot aim (0x631a00 with the bone index left at -1)
};

struct HardpointDesc {
    std::string name;
    uint32_t name_crc = 0;  // name_crc(name)
    std::string collision_mesh;  // Collision_Mesh (type +0xa0), upper case; "" = none (§2.9 Q1 step 4)
    HardpointKind kind = HardpointKind::DummyArt;
    float health = 0.0f;
    bool destroyable = false, targetable = false, turret = false;  // ctor defaults false [M]
    Vec3 attach_offset;  // attachment bone, unit-local (x forward, z up)
    Vec3 bone_a, bone_b;  // Fire_Bone_A / Fire_Bone_B, unit-local
    bool has_bone_b = false;
    bool randomize_between_fire_bones = true;  // default true [M]
    float fire_yaw_deg = 0.0f;                  // fire direction relative to the unit's forward [L]
    // Struct default unrestricted [L] (synthetic tables); the XML catalog uses the type ctor default 0 (TACTICAL_COMBAT
    // §2.9 Q2 step 4).
    float fire_cone_width = 360.0f, fire_cone_height = 180.0f;
    // refixf t06 (TACTICAL_COMBAT §2.9 Q2 step 5): bind-pose orientation of Fire_Bone_A (fire_*) and of the attachment
    // bone (attach_*) from the unit model, as unit-local unit axes (x forward, y left, z up). The cone test reads the
    // point in that frame; without a model frame it uses the unit facing + fire_yaw_deg stand-in [port].
    bool has_fire_frame = false, has_attach_frame = false;
    Vec3 fire_x, fire_y, fire_z;
    Vec3 attach_x, attach_y, attach_z;
    // The bone the cone test reads is the unit's Turret_Bone_Name or below it, so the unit's turret carries it
    // (UnitDesc::turret_mount; retail reads the bone's current matrix, 0x12d2c0).
    bool on_unit_turret = false;
    float turret_rotate_extent = 180.0f;
    // r1b t10 (TACTICAL_COMBAT §2.9 Q2 "Hardpoint turret slew"): Turret_Rotate_Speed (+0x4c0, degrees per update),
    // Turret_Elevate_Extent_Degrees (+0x4c8), Turret_Rotation_Offset (+0x4b4: x, pitch, yaw - the rest pose; x is not
    // modelled), Requires_Manual_Target_Assignment (+0x50), and whether a Model_To_Attach carries the turret bones
    // (turret_model: retail turns only the attached model's bones, so without one the turret neither turns nor runs the
    // Fire_At barrel pre-check [M]). Synthetic tables leave turret_model false (the turret then fires as before).
    float turret_rotate_speed = 0.0f;
    float turret_elevate_extent = 180.0f;
    TurretAngles turret_rest;
    bool manual_target = false;
    // #685 row 4: Manual_Hardpoint_Firing_Cooldown_Secs (+0x54, int). Retail's manual shot 0x285d70 [H] stamps the
    // player (+0x47c = the frame, +0x480 = int(FPS x this)); its one reader 0x2814e0 feeds the tactical HUD 0x317d00,
    // which greys the manual-fire control and fills it until the cooldown runs out; the sim blocks nothing [M].
    // [port] The port has no manual target assignment (turret_slew uses the weapon's target), so there is no manual
    // shot to stamp: the value is read for the frame count below and nothing waits on it (no behaviour change).
    int32_t manual_fire_cooldown_secs = 0;
    int32_t manual_fire_cooldown_frames(int32_t fps) const { return fps * manual_fire_cooldown_secs; }
    bool turret_model = false;
    int32_t projectile = -1;           // Fire_Projectile_Type
    // #1205 (0x384740 [H], the arg [M]): the fire projectile type's AI_Combat_Power (0x370e60), the hard point's share of
    // the broadside sums (UNIT_AI 0x4f4c60). 0 without a projectile.
    float weapon_power = 0.0f;
    // OI abilities (REMAINING_GAPS §5.5): Blast_Ability_Fire_Projectile_Type (+0x220), fired instead of `projectile` while
    // the owner's Blast is charged (CombatHooks::fire_gate); -1 none.
    int32_t blast_projectile = -1;
    float projectile_damage = 0.0f;    // > 0 overrides the projectile's
    uint16_t damage_type = kNoTypeId;  // Damage_Type override
    float min_recharge = 0.0f, max_recharge = 0.0f;  // Fire_Min/Max_Recharge_Seconds
    int32_t pulse_count = 1;                          // Fire_Pulse_Count
    float pulse_delay = 0.0f;                         // Fire_Pulse_Delay_Seconds
    float fire_range = 0.0f, fire_min_range = 0.0f;   // Fire_Range_Distance / Fire_Min_Range_Distance
    // mcx4 t10 (MCX4_T10_RE_ANSWERS §3 [H], Fire_At 0x3825b0): Projectile_Appearance_Delay_Frames (+0x4a4, int, ctor 0).
    // > 0: the shot is created at once but held still (no move, no sweep) until frame + delay (pack +0x60), then flies;
    // the recharge is unchanged. [port] the deferred fire sound and the hidden model are presentation (not modelled).
    int32_t projectile_appearance_delay_frames = 0;
    std::vector<InaccuracyEntry> inaccuracy;          // first entry whose mask hits the target wins
    uint64_t fire_category_restrictions = 0;
    std::vector<WeaponDelayEntry> weapon_delay;
    // S9: opportunity fire flags (type bytes 0x3d5 / 0x3d6, constructor default true) [H].
    bool allow_opportunity_fire_when_idle = true;
    bool allow_opportunity_fire_when_targeting = true;
    // Death_Explosion_Particles / Death_Breakoff_Prop object types (host TypeIndex, -1 none):
    // reported in HardpointEvent so the host spawns them (they consume object ids).
    int32_t death_explosion_type = -1;
    int32_t death_breakoff_type = -1;
    // OI abilities: hardpoint repair (command 45, TACTICAL_GAPS §1.12): per repairer per frame.
    float repair_cost_per_frame = 0.0f;    // Repair_Cost_Per_Frame (hp type +0x470)
    float repair_amount_per_frame = 3.0f;  // Repair_Amount_Per_Frame (+0x474; ctor default 3.0, TACTICAL_COMBAT 5.1)
    // Allows_Special_Weapon_Use (type +0x3d8, legacy docs/re/HARDPOINT_DISABLED.md §4): every Set_System_Online of this hardpoint
    // writes the allied players' special-weapon flag (CombatSystem::special_weapon_hp_enabled).
    bool allows_special_weapon_use = false;
    // ENABLE_SPECIAL_ABILITY (11) hardpoints: Special_Ability_Name (type +0x450) as name_crc, 0 = empty (no effect).
    uint32_t special_ability_name_crc = 0;
    // FIGHTER_BAY (3) hardpoints: Fighter_Bay_Flyout_Distance (the hangar module's initial move order). Not read by combat.
    float fighter_bay_flyout_distance = 0.0f;
    // S8 t08 (TACTICAL_COMBAT §3.1.1, Does_Weapon_State_Allow_Firing_At 0x384850 steps 4-6): Fire_When_Deployed /
    // _Undeployed / _In_Rocket_Attack_Mode / _In_Normal_Attack_Mode (type bytes +0x3d1..+0x3d4, ctor default true), and
    // the per-mode bytes +0x384 + m (Fire_When_In_<Mode>_Mode, m = UnitAbilityType 1..0x4c) as the list of the modes whose
    // byte is No [M: ctor default true].
    bool fire_when_deployed = true, fire_when_undeployed = true;
    bool fire_when_rocket_attack = true, fire_when_normal_attack = true;
    std::vector<uint8_t> no_fire_modes;
};

// Death_Clone entry (legacy docs/re/S9_DEATH_CLONE_SHIELDS.md §1.4): key -> clone object type (host TypeIndex). The key is the
// tDamageType value of the XML name, else 0x18 + the name's index in GameConstants Damage_Types. A repeated key
// appends to that key's list (list order = entry order here).
struct DeathCloneEntry {
    int32_t key = 0;
    int32_t type = -1;
};
inline constexpr int32_t kDeathCloneSubKeyBase = 0x18;

// the Infection_Ability parameters (xml_field_tables "fields of Infection_Ability objects"; vanilla IG-88:
// Distance_To_Infect 70, Seconds_To_Infect 2, Duration_Of_Infection 30, Damage_Per_Second 2, Infection_CategoryMask
// Infantry). An INFECTION behaviour started by a Causes_Infection hit of a unit whose type has them (and every behaviour
// spread from it) runs with them; `has` false = none (the behaviour then only marks the unit infected).
struct InfectionDesc {
    bool has = false;
    float distance_to_infect = 0.0f;   // Distance_To_Infect
    float seconds_to_infect = 0.0f;    // Seconds_To_Infect: consecutive time in range before a neighbour is infected
    float duration_secs = 0.0f;        // Duration_Of_Infection (<= 0: no expiry)
    float damage_per_second = 0.0f;    // Damage_Per_Second
    // Infection_CategoryMask: the spread's victim filter (candidate type CategoryMask & mask != 0, so 0 spreads to
    // nothing); a direct Causes_Infection hit is not filtered (CU8F_T04_T06_RE §3.5 [H]).
    uint64_t category_mask = 0;
};

// S8 t10 (LOB_SOLVER §5.1 "Garrison fire bones in detail"): one gun bone FP_0<i>_ALT<a> / FP_<i>_ALT<a> of a garrison host
// model, unit-local (x forward, y left, z up) bind pose; `yaw_deg` = the yaw of the bone's x axis (matrix column 0) in that
// frame. `valid` false = the bone is missing on the model (the table's -1).
struct GarrisonBone {
    bool valid = false;
    Vec3 pos;
    float yaw_deg = 0.0f;
};
// s78f t03 (LOB_SOLVER §5.1 "Garrison pick inputs"): one gun bone of a garrison host in the host's current pose, world
// space: `pos` = the matrix translation (the launch point), `yaw_deg` = the yaw of the bone's x axis (matrix column 0),
// degrees in [0, 360) (0x20acd0). [port] Bind pose x the host's transform (yaw only): vanilla hosts have no animation.
struct GarrisonFireBone {
    Vec3 pos;
    float yaw_deg = 0.0f;
};
// The garrison pick's candidate test (Spawn_Projectile 0x54ade0, LOB_SOLVER §5.1): the bone's x-axis yaw within 60 degrees
// of the yaw from the host position to `target` (difference into [0, 360), > 180 -> -360). Shared by combat's
// garrison_muzzle and the abilities' Remote_Bomb toss.
bool garrison_bone_within(float bone_yaw_deg, Vec3 host, Vec3 target);

struct SurvivorCount {
    int32_t min = 1, max = 1;
};

struct UnitDesc {
    std::string name;
    int32_t object_type = -1;  // host TypeIndex (priority-set Type entries)
    float tactical_health = 0.0f;
    float shield_points = 0.0f, shield_refresh_rate = 0.0f;
    uint16_t armor_type = kNoTypeId, shield_armor_type = kNoTypeId;
    float radius = 1.0f;  // target radius used by the range gates and max travel
    float max_attack_distance = 0.0f;           // Targeting_Max_Attack_Distance
    // mcx4 t10 (MCX4_T10_RE_ANSWERS §8 [H], getter 0x3749d0): Deployed_Max_Attack_Distance_Multiplier (+0x23f8, ctor 1.0),
    // the factor on max_attack_distance while deployed (0x39a390) and not garrisoned.
    float deployed_max_attack_distance_multiplier = 1.0f;
    // OI tactical (TACTICAL_GAPS 3.1): Targeting_Min_Attack_Distance (slot 45) and Custom_Hard_X/YExtent x Scale_Factor
    // (slot 43 footprint E; 0 = the radius).
    float min_attack_distance = 0.0f;
    float hard_x_extent = 0.0f, hard_y_extent = 0.0f;
    // s78n t11 (TACTICAL_COMBAT §5.4.6 items 3 / 4, 0x371f30 / 0x372100): Custom_Hard_X/YExtent_Deployed x Scale_Factor
    // (0 = unset). Each replaces its axis of the slot 43 / 46 extent while a Deploys unit with a locomotor is deploying
    // or deployed (Walk state 0x18 / 0x19), each axis on its own.
    float hard_x_extent_deployed = 0.0f, hard_y_extent_deployed = 0.0f;
    // A1j t04 / s78n t08f (TACTICAL_COMBAT §5.4.5, 0x371e70 / 0x372040): without a Custom_Hard extent, the game's X extent
    // (along the facing) = |collision-bound half y| and the Y extent (across) = |collision-bound half x| of the mode's
    // model x Scale_Factor (models face -Y); 0 without a model; < 0: no model data (the radius stands in).
    float model_x_extent = -1.0f, model_y_extent = -1.0f;
    // OI tactical (TACTICAL_GAPS 3.1 slot 43): the object is a LAND_OBSTACLE (obj +0x346 != 0xFF). Range tests then use
    // the obstacle-cell aim walk (set_obstacle_cell_query) instead of the footprint half-extent.
    bool land_obstacle = false;
    float fire_inaccuracy_fixed_radius = 0.0f;  // Targeting_Fire_Inaccuracy_Fixed_Radius
    // A1j t03 (TACTICAL_COMBAT §3.1.2): Targeting_Fire_Inaccuracy (type +0x508) `<category>, <distance>` pairs in XML order;
    // the own weapon's distance branch takes the first entry whose mask hits the target's CategoryMask.
    std::vector<InaccuracyEntry> fire_inaccuracy;
    int32_t priority_set = -1;                  // Targeting_Priority_Set (index into CombatData)
    // Targeting_Stickiness_Time_Threshold (seconds, type +0x528). Read only through a unit's negative override
    // (Unit::stickiness, TD +0x158) and written into it by a task-force release (reset_stickiness).
    float stickiness_threshold = 0.0f;
    uint64_t category_mask = 0, property_flags = 0, attack_category_restrictions = 0;
    uint32_t space_layer = 0;  // Space_Layer (short-range attackers only)
    bool target_stealth_units = false;
    bool is_valid_target = true;
    // the type half of the target test 0x5680b0 (A1_READINGS §33.2.1 tests 1 / 6; the host computes it), read
    // by the path-B goal promotion (§2.8 B step 3). Default true (hosts without type data).
    bool target_test_type = true;
    bool destroy_when_all_hardpoints_destroyed = false;  // type +0xa8
    bool immune_to_damage = false;
    // mcx4 t10 (MCX4_T10_RE_ANSWERS §6 / §18, FIGHTER_FLYING §4.1): Out_Of_Combat_Defense_Adjustment (type +0xde0, FoC -1.0
    // on fighters): the defence entry (list 0, used as 1 - r) a fighter keeps while it flies out of combat.
    float out_of_combat_defense_adjustment = 0.0f;
    bool redirect_damage_to_teammates = false, share_damage_with_teammates = false;
    std::vector<uint32_t> hardpoints;  // HardpointDesc indices, HardPoints list order
    // Non-hardpoint weapon (WeaponBehavior): Projectile_Types / Projectile_Fire_* fields.
    int32_t weapon_projectile = -1;
    // OI abilities (SWAP_WEAPONS / Permanent_Weapon_Swap): the type's Projectile_Types list (ProjectileDesc indices,
    // list order; type +0xc48). The object's weapon index obj +0x324 picks the entry the weapon fires (L1_S4_REMAINING
    // §2.1 Get_Current_Projectile_Type, TACTICAL_GAPS §3.1 slot 44). Empty: `weapon_projectile` only (index ignored).
    std::vector<int32_t> weapon_projectiles;
    // Projectile_Types[0] (ProjectileDesc index, -1 none) whether or not the type has the WEAPON behaviour - not
    // fired by combat; read by the host's special weapons (SPECIAL_WEAPON / lobbing superweapons / TSW take their shot
    // from the list without a WEAPON behaviour).
    int32_t listed_projectile = -1;
    float weapon_recharge = 0.0f;
    int32_t weapon_pulse_count = 1;
    float weapon_pulse_delay = 0.0f;
    // S8 t08 (TACTICAL_COMBAT §3.1.1, own-weapon gate 0x54c910): Fire_Weapon_When_Deployed / _Undeployed /
    // _In_Rocket_Attack_Mode / _In_Normal_Attack_Mode (type +0xae..+0xb1, default true).
    bool fire_weapon_when_deployed = true, fire_weapon_when_undeployed = true;
    bool fire_weapon_when_rocket_attack = true, fire_weapon_when_normal_attack = true;
    // S8 t06 B4 (LOB_SOLVER §5.1): the WeaponBehavior fire bones <Muzzle_Bone_Name>_00, _01, ... (default MUZZLEA_NN) as
    // rest-pose offsets in unit-local space (x forward, y left, z up; turned by the unit's facing), list order. The host
    // fills them from the unit's model (battle host: BattleCatalog::muzzle_bones). `muzzle_model` false = no model data:
    // [port] the shot leaves from the unit's position (grenades: + its own Ranged_Target_Z_Adjust) as before. Model known
    // and no bone: the weapon never fires.
    bool muzzle_model = false;
    std::vector<Vec3> muzzle_bones;
    uint8_t hit_particle_count = 0, shield_hit_particle_count = 0;  // list sizes (synced pick draws)
    // ---- S9 (legacy docs/re/ABILITIES_HARDPOINTS.md 1.3, 4.3, 4.7-4.10) ----
    bool combustible = false;               // Is_Combustible: kind-7 hit ignites instead of damaging
    float burning_damage_per_second = 0.0f; // Burning_Damage_Per_Second
    float energy_capacity = 0.0f;           // Energy_Capacity (> 0 = EnergyPoolBehavior)
    float energy_refresh_rate = 0.0f;       // Energy_Refresh_Rate
    bool requires_base_power = false;       // Requires_Base_Power (energy 0 without base power)
    float passive_missile_shield_radius = 0.0f;  // Passive_Missile_Shield_Radius
    bool damaged_smoke = false;             // Damaged_Smoke_Asset_Name set: smoke events at 75 % / 50 %
    std::vector<DeathCloneEntry> death_clones;    // Death_Clone
    std::vector<int32_t> death_projectiles;       // Death_Projectiles (ProjectileDesc indices)
    // Ranged_Target_Z_Adjust. 0 is the synthetic-table default only; the battle catalog fills the type value,
    // whose one default (6.0, LOB_SOLVER §1.1) lives in objects::tags::Ranged_Target_Z_Adjust.
    float ranged_target_z_adjust = 0.0f;
    float converted_die_time = 0.0f;              // Converted_To_Enemy_Die_Time_Seconds
    // s78n t05 (TACTICAL_COMBAT §3.5 "Convert and its team rule", 0x395c10 steps 3-5): the convert victim test refuses a
    // type with the PROXIMITY_MINE behaviour, a Friendly_Damage_Amount (+0x23ec) > 0 or Is_Named_Hero (+0x13).
    bool proximity_mine = false;
    float friendly_damage_amount = 0.0f;
    bool named_hero = false;
    bool has_locomotor = true;                    // jamming victims need a locomotor
    bool unit_ai = false;                         // UNIT_AI behaviour (0x12): the space turn adds the broadside offset (#1205)
    // the object has a model (obj +0x2a0, the ModelClass made from the mode's model at creation; never made when
    // the type names none, MOVEMENT §2 / SPACE_AVOIDANCE). Battle host: the type names a model for the battle's mode
    // (Land_Model_Name / Space_Model_Name) [port: named, the file is not checked]; true without model data. Read by the
    // INFECTION spread candidate test 0x6cc790 (CU8F_T04_T06_RE §3.5).
    bool has_model = true;
    bool deploys = false;                         // Deploys (type +0xd1): the death-clone deploy remap
    InfectionDesc infection;                      // this type's Infection_Ability (the infector's side)
    // HUD repair cursor (HUD_GAPS §1.4): the object has behaviour 0x5C DUMMY_STAR_BASE (behaviour slot obj +0x38e =
    // +0x332 + 0x5C, OBJECT_RUNTIME §4.3). Static type data; read by can_repair_hardpoints, not hashed.
    bool repairs_hardpoints = false;
    // ---- OI abilities (TACTICAL_GAPS §1.9, §1.10, §7.3) ----
    bool spin_away_on_death = false;              // Spin_Away_On_Death (+0x9a)
    float spin_away_chance = 0.0f;                // Spin_Away_On_Death_Chance (+0x2208)
    std::vector<std::pair<int32_t, float>> destruction_survivors;  // (host TypeIndex, cumulative weight), list order
    // Minimum / Maximum_Destruction_Survivor_Count; ctor defaults 1 / 1 [inferred: shipped one-survivor lists such as
    // Scout_Trooper_No_Bike give no count]
    SurvivorCount survivor_count;
    float tactical_respawn_secs = 0.0f;           // Tactical_Respawn_Time_In_Secs (+0x21d0)
    bool stunnable = false;                       // has STUNNABLE (0x38)
    bool ion_stun_effect = false;                 // has ION_STUN_EFFECT (0x45): only such units are ion stunned (#92)
    bool earthquake_target = false;               // has EARTHQUAKE_TARGET (0x31): Earthquake_Attack accepts it
    bool telekinesis_target = false;              // has TELEKINESIS_TARGET (0x30): Force_Telekinesis accepts it
    // ---- tru1 t02 (legacy docs/re/TRU1_A_RE_ANSWERS.md A1 - A5): base shields ----
    // BASE_SHIELD (0x39) with Base_Shield_Radius (+0x21f4) > 0: a shield generator; its state machine runs every 15
    // frames (CombatSystem::service_base_shields). Always_Off types never join the shield list. requires_power is
    // Shield_Requires_Base_Power read for this behaviour, which defaults to TRUE (type ctor 0x367100; only the mobile
    // shield generator sets it to no). Its only reader is the base shield (SHIELDED regeneration 0x549250 reads
    // no base power).
    bool base_shield = false;
    float base_shield_radius = 0.0f;
    bool base_shield_always_off = false;  // Base_Shield_Always_Off (+0xe1)
    bool base_shield_requires_power = true;
    bool affected_by_shield = false;      // AFFECTED_BY_SHIELD (0x47): straddling a hostile wall (A2)
    // ---- S8 t10 / t11 (TACTICAL_COMBAT §3.1.1 "Gate details", §3.4, LOB_SOLVER §5.1) ----
    bool can_fighter_fire_when_idle = false;  // Can_Fighter_Fire_When_Idle (type +0x8a): own-weapon gate step 6
    bool lobbing_superweapon = false;         // LOBBING_SUPERWEAPON (slot byte +0x369): step 7, own weapon only by order
    bool transport_landing = false;           // TRANSPORT_LANDING (slot byte +0x368): never an own-player sweep hit
    // ---- S8 t26 / t27 (TACTICAL_COMBAT §3.1.1 "Fire-at-position order", "Own-weapon aim point, Target_Bones") ----
    // Target_Bones (type +0xe48) resolved on the type's model at load (+0xe68 / +0xe70): the found bones as rest-pose
    // offsets in unit-local space (as muzzle_bones), list order, names missing on the model dropped. Empty without model
    // data or without the tag (no draw, no bone aim).
    std::vector<Vec3> target_bones;
    // The type's Turret_Bone_Name on its model, turned by CombatHooks::turret_yaw. Read only for hard points with
    // HardpointDesc::on_unit_turret.
    TurretMount turret_mount;
    bool turret = false;                       // TURRET behaviour (0xb): targeting state 3 / the lobbing charge-up aim
    uint32_t lobbing_chargeup_frames = 90;     // Lobbing_Superweapon_Chargeup_Frames (type +0x2348; vanilla 90)
    // Num_Garrison_Guns (type +0x23a8) and the gun-bone table of the type's model (type +0x23a0): one entry per ALT
    // a = 0..M-1 (M = the model's highest _ALT mesh index), Num_Garrison_Guns bones each. Empty without model data.
    int32_t num_garrison_guns = 0;
    std::vector<std::vector<GarrisonBone>> garrison_bones;
    // Land_Damage_Thresholds / Land_Damage_Alternates pairs, list order (the model's current ALT, TACTICAL_GAPS §6.3:
    // every pair with health fraction <= threshold sets the ALT, the last match wins, default 0).
    std::vector<std::pair<float, int32_t>> damage_alternates;
    // ---- s78f t03 (TACTICAL_COMBAT §3.1.1 "Targeting states, slots 47 / 48 and team copies") ----
    // Max_Rate_Of_Turn (type +0x38c, degrees per frame): slot 48's tolerance = this x Object_Max_Speed_Multiplier_Land / 2
    // (0.01 when that is >= 90) and the turn request's step (vf +0x2e8 -> Walk 0x620710: one clamp(error, +-R) yaw step
    // per service, applied at once; s78f t08 [H]). Per service, no frame-time scaling. <= 0: [port] slot 48 is never true
    // (retail: tolerance 0, so only an exact facing counts; the type default is 2.3).
    float turn_rate = 0.0f;
    bool weapon_behavior = false;                 // WEAPON behaviour (0xa), implied by weapon_projectile; it may fire by hard points only
    bool auto_deploys = false;                    // Auto_Deploys (+0xd0)
    bool must_face_target_when_deployed = false;  // Must_Face_Target_To_Attack_When_Deployed (+0xa6)
    bool stationary_when_attacking = false;       // Is_Stationary_When_Attacking (+0x26): no state 4 while moving
    // Should_Attacker_Hold_Fire_For_Special_Ability (+0x9e) - an attacker whose pending ability targets this
    // type drops from state 4 to 2 (the services' hold-fire rule). Should_Cause_Limited_Turrets_To_Turn (+0x80) - a
    // TURRET unit that cannot aim at this type (beyond its rotate extent) turns its body instead of dropping it.
    bool hold_fire_for_special_ability = false;
    bool limited_turrets_turn = false;
    float type_damage = 0.0f;  // #1343: GameObjectType Damage (+0xdec), the Find_Weakness pick's key (0x6fb360)
    // mcx4 t03 (LOB_SOLVER §5.3, aim 0x54a270): Fires_Forward (+0x44) - the unit's own weapon shots leave along the
    // shooter's facing instead of toward the led, inaccurate aim point (FireAtPosition and the travel limit still use it).
    bool fires_forward = false;
    float max_dist_walk_while_deployed = 0.0f;    // Max_Dist_Walk_While_Deployed (+0x23b0): > 0 keeps an out-of-range target
    // s78n t26.1 (MOVEMENT §3.2.1 item 6): Shielded_Only_When_Deployed - the shield absorb 0x549ac0 runs only while the unit
    // is deployed (0x39a390: state 0x19, walking deployed included); not while deploying, undeploying or rolling.
    bool shielded_only_when_deployed = false;
    // ---- s78f t04 (LOB_SOLVER §3.6 "Charge-up aim"): the TURRET of a LOBBING_SUPERWEAPON unit (combat-side slew) ----
    // Turret_Rotate_Speed (+0x5a8, degrees per service; <= 0: [port] the aim is reached at once), the undeployed
    // Turret_Rotate_Extent_Degrees / Turret_Elevate_Extent_Degrees (+0x5a0 / +0x5a4; a unit without deploy states always
    // uses them), Turret_XY_Only (+0xb3) and Turret_Rest_Angle (+0x5b4: x, elevation, yaw - the spawn pose).
    float turret_rotate_speed = 0.0f;
    float turret_extent = 180.0f;
    float turret_elevate_extent = 90.0f;
    // mcx4 t10 (MCX4_T10_RE_ANSWERS §8 [H], 0x631a00 / 0x631210 / 0x54c2f0): Deployed_Turret_Elevate_Extent_Degrees
    // (+0x5d4, ctor 180.0), the elevation limit instead of turret_elevate_extent while deployed (0x39a390).
    float deployed_turret_elevate_extent = 180.0f;
    bool turret_xy_only = false;
    TurretAngles turret_rest;
    // ---- trn1 (legacy docs/re/TRN1_TERRAIN_GAMEPLAY.md) ----
    // t01: Surface_Type_Cover_Damage_Shield (+0x1e48): Get_Damage_Multiplier's factor on cover cells (surface 9-11), land.
    float cover_damage_shield = 1.0f;
    // t02: the SURFACE_FX instances of a type with the SURFACE_FX behaviour in the battle's mode: CombatData::surface_fx
    // indices of its SurfaceFX_Name entries that have a sim term (list order; every entry, as retail builds one
    // instance per entry, TRN1_TERRAIN_GAMEPLAY §2).
    std::vector<uint16_t> surface_fx;
    // #296 surface_mod_icon (presentation): every SurfaceFX_Name entry of such a type, also those without a sim term
    // (Infantry_Only_Ground only carries a Status_Icon_Name). Read by surface_icon_step only.
    std::vector<uint16_t> surface_fx_icons;
    // t05: On_Fire_Speed_Modifier (+0x2040): the speed factor while burning (obj +0x3a1 bit 2); 1 when unset.
    float on_fire_speed = 1.0f;
    // t04: Destroy_When_Stunned_Over_Water (+0xe6; FoC: MAL_Rocket_Vehicle): ABILITIES_HARDPOINTS §4.12 RE reading.
    bool destroy_when_stunned_over_water = false;
};
// the per-instance surface memory keeps its first kSurfaceFxFixedSlots slots in a fixed array (the save / hash
// layout from trn1 t02; base FoC types have at most 3 entries); later instances (mod types) use Unit::sfx_prev_more.
// limit: dynamic the first 4 instances in a fixed array, later ones in Unit::sfx_prev_more
inline constexpr uint32_t kSurfaceFxFixedSlots = 4;

struct CombatData {
    DamageArmorTable damage;
    std::vector<PrioritySet> priority_sets;
    std::vector<ProjectileDesc> projectiles;
    std::vector<HardpointDesc> hardpoints;
    std::vector<UnitDesc> units;
    std::vector<SurfaceFxDef> surface_fx;  // SURFACEFX.XML (surface_fx.hpp)
};

// the host's terrain surface queries (land battles; unset = no cover, no SurfaceFX). Both take world
// (x, y): cell_surface = the cell material's surface type (Terrain::cell_surface_type), surface = the same with the
// under-water test (Terrain::surface_type_at). Const and thread-safe.
struct SurfaceQueries {
    std::function<uint32_t(float, float)> cell_surface;
    std::function<uint32_t(float, float)> surface;
    // a water plane exists and the terrain at (x, y) lies more than 0.5 below it (Terrain::under_water).
    std::function<bool(float, float)> under_water;
};

// Host input per player (set at construction; configuration, not saved or hashed).
struct PlayerInfo {
    bool active = true;
    bool ai = false;
    // the AI player's DifficultyAdjustments entry (AI_GALACTIC §1.2 GetAdj: player +0x360 -> +0x50 / +0x54,
    // TACTICAL_COMBAT §3.6 step 12 / §4.3); 1.0 for humans and players without an adjustment.
    float ai_damage_multiplier = 1.0f;  // Damage_Multiplier (AI attackers)
    float ai_accuracy = 1.0f;           // land inaccuracy factor input
    float faction_health = 1.0f;        // Health_Multiplier (+0x50): max hull and hard-point max (#434)
    float faction_shield = 1.0f;        // Shield_Multiplier (+0x54): max shield
    // cu8 t03 (TACTICAL_COMBAT §3.6 step 9): the player's faction Space_ / Land_Retreat_Units_Damaged_Mod_Factor
    // (faction +0x20b8 / +0x2198) for the battle's mode; damage to its retreating units is multiplied by it.
    float retreat_damage_mod = 1.0f;
    // name_crc of the player's faction name (0 = none), matched against ProjectileDesc::blast_immune_faction.
    uint32_t faction = 0;
    // OI abilities: base power is no longer a player flag - see CombatSystem::add_base_power (TACTICAL_GAPS §7.3: a
    // per-player list of Base_Power_Ability entries; an empty list = no base power).
};

// OI abilities: effects of a detonation (0x4cb070) and land stuns the ability system / host react to
// (CombatHooks::unit_effect).
enum class UnitEffect : uint8_t {
    Stunned,      // STUNNABLE victim stunned (land stun path / Stun_Ability): stealth breaks (0.3 s)
    StunEnded,    // the stun end frame passed (release [inferred])
    Distracted,   // Projectile_Distract victim: order toward `point` [M]
    Converted,    // Projectile_Convert victim (or a team member of it): owner := `player`, converted flag set
    Healed,       // Projectile_Instant_Heal
    Invulnerable, // Projectile_Cause_Invulnerability (INVULNERABLE 0x4b for `frames`)
};

struct CombatConfig {
    GameMode mode = GameMode::Space;
    uint32_t fps = kDefaultFps;
    float object_max_health_multiplier = 1.5f;     // Object_Max_Health_Multiplier_Space (Land 1.0)
    float hardpoint_health_multiplier = 1.5f;      // 0x540070: Space 1.5, Land 1.0
    float low_health_threshold = 0.0f;             // 0x140b27338, value unknown [L]: 0 disables rule 1
    float short_range_cutoff = 0.0f;               // 0x140b27340, value unknown [L]
    float hull_vs_hardpoints_constraint = 0.2f;    // Hull_Vs_Hard_Points_Health_Constraint
    float depleted_shield_regen_cap = 0.25f;       // GameConstants +0x1183c (absolute points)
    float depleted_shield_disable_time = 5.0f;     // Depleted_Shield_Disable_Time
    float depleted_shield_damage_increment = 0.0f;  // Depleted_Shield_Damage_Increment (GC +0x11838)
    float shield_recharge_interval_secs = 3.0f;    // ShieldRechargeIntervalInSecs
    float under_construction_damage_multiplier = 2.0f;  // Under_Construction_Damage_Multiplier
    float base_shield_vulnerability = 1.0f;        // Base_Shield_Vulnerability_Modifier (FoC 2.0)
    float base_shield_delay_time = 10.0f;          // Base_Shield_Delay_Time (GC +0x1189c): off -> on wait
    float base_shield_speed = 0.5f;                // Base_Shield_Speed_Modifier (GC +0x11840): straddling speed
    // refixf t06 (TACTICAL_COMBAT §2.9 Q1 step 1, port difference 1) [port]: a space hit on a non-target keeps the render
    // mesh it struck; the port has no collision meshes, so the hit goes to the closest live hardpoint whose bone lies
    // within this distance of the impact point (a stand-in for the hardpoint's Collision_Mesh extent), else the hull.
    float hardpoint_mesh_radius = 40.0f;
    // Diminishing_Firepower curve as (seconds since last hit, factor) points (OI tactical, TACTICAL_GAPS 3.3: a
    // natural cubic spline through the points sorted by x, float; before the first / past the last point the end
    // value); empty = 1.0.
    std::vector<std::pair<float, float>> diminishing_firepower;
    // Global gates of the original (TACTICAL_COMBAT §3.6 step 3, weapon fire); their writers are not in docs/re, so no
    // host changes them.
    bool weapons_enabled = true;
    bool damage_enabled = true;      // global flag: only kinds 0, 8, 13 pass when false
    bool inaccuracy_enabled = true;  // debug flag 0x140b3934d
    uint32_t grain = 64;             // parallel grain (results never depend on it)
    // ---- S9 ----
    // Opportunity fire (TACTICAL_COMBAT 2.6 with the legacy docs/re/ABILITIES_HARDPOINTS.md 4.2 correction: the
    // idle rule applies to every player). The S8 regression battle turns it off to keep its golden.
    bool opportunity_fire = true;
    float opportunity_recharge_cutoff = 3.0f;    // Hardpoint_Recharge_Cutoff_For_Opportunity_Fire
    float energy_recharge_interval_secs = 5.0f;  // EnergyRechargeIntervalInSecs
    float energy_to_shield_exchange_rate = 5.0f; // EnergyToShieldExchangeRate
    float sensor_jamming_time = 0.5f;            // Sensor_Jamming_Time
    bool death_clones = true;                    // tactical mode: Die spawns death clones (kind != 15)
    // Object_Max_Speed_Multiplier_Space / _Land (GC +0x15c0 / +0x15c4; FoC 1.2 / 1.56), the factor on a
    // projectile's Max_Rate_Of_Turn unless the generic behavior set includes PROJECTILE (0x372560).
    float turn_multiplier_space = 1.0f;
    float turn_multiplier_land = 1.0f;
    // #1248: Auto_Rotate_For_Space_Targeting (GC +0x15d0, bool; FoC False [port: False without the tag]). Set, every idle
    // space unit with a locomotor turns toward its in-range target (Service_Space 0x633ae0); clear, only an ordered
    // target or a unit without hardpoints does.
    bool auto_rotate_space_targeting = false;
    // mcx4 (MCX4_T11_T12_RE_ANSWERS §B4, WeaponBehavior 0x54d090): Crouch_Move_Fire_Angle_Cutoff (GC +0x1534, degrees; FoC
    // 20 [M: the ctor default was not read]). A unit in the crouched-move clip (CombatHooks::crouch_moving) fires its own
    // weapon only while |yaw to the target - its facing yaw| <= this.
    float crouch_move_fire_angle_cutoff = 20.0f;
    // [port] Parallel hardpoint weapon/opportunity-fire pass with per-unit counter-based RNG (--parallel-combat,
    // tier 2/3: moves per-seed RNG draws, 100% worker-count deterministic).
    bool parallel_units = false;
};

// OI tactical (TACTICAL_GAPS 3.2 / 3.3): the GameConstants fields combat reads - Health_Low_Percent_Threshold
// (low_health_threshold), Melee_Cutoff_Range (short_range_cutoff), Hardpoint_Recharge_Cutoff_For_Opportunity_Fire,
// Diminishing_Firepower (flat number list read as (x, y) pairs); Base_Shield_Vulnerability_Modifier,
// Hull_Vs_Hard_Points_Health_Constraint, Under_Construction_Damage_Multiplier, Depleted_Shield_Regen_Cap,
// Depleted_Shield_Disable_Time, ShieldRechargeIntervalInSecs, EnergyRechargeIntervalInSecs, EnergyToShieldExchangeRate,
// Sensor_Jamming_Time (TACTICAL_COMBAT §3.6 / §3.7). Absent tags keep the current values.
void apply_game_constants(CombatConfig& c, const data::GameConstants& gc);

}  // namespace alamo::tactical::combat
