// S9 - read-only ability data: <Unit_Ability> records (Unit_Abilities_Data) and the per-object-type
// ability descriptor, plus the XML parsers of these and of the special abilities (special_ability.hpp)
// (legacy docs/re/ABILITIES_HARDPOINTS.md 2.2, 3.1-3.10, xml_field_tables.md).
#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <utility>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/tactical/abilities/ability_types.hpp"
#include "alamo/tactical/abilities/special_ability.hpp"
#include "alamo/tactical/abilities/unit_ability_desc.hpp"
#include "alamo/tactical/combat/combat_data.hpp"

namespace alamo::data {
class XmlNode;
}
namespace alamo::objects {
class AbilityElement;
}

namespace alamo::tactical::abilities {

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
