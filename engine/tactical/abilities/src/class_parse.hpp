// Reading a special ability's element: the value readers, and the fields that several classes spell the same way.
#pragma once
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/objects/ability_element.hpp"
#include "alamo/tactical/abilities/cubic_curve.hpp"
#include "alamo/tactical/abilities/special_ability.hpp"

namespace alamo::tactical::abilities {

struct AbilityResolvers;  // ability_data.hpp

struct ActivationChance {  // Activation_Chance: one value, or a flat (x, y) list (TACTICAL_GAPS §2.3.7, §3.3)
    float value = 1.0f;
    CubicCurve curve;
};

struct ClassParse {
    const objects::AbilityElement& e;
    const AbilityResolvers& r;
    std::vector<std::string>* diag = nullptr;

    float number(std::string_view tag, float fallback = 0.0f) const { return e.float_or(tag, fallback); }
    float first_number(std::initializer_list<std::string_view> tags) const;  // the first tag with a value, else 0
    bool flag(std::string_view tag) const { return e.bool_or(tag, false); }
    std::string text(std::string_view tag) const { return std::string(e.text(tag)); }
    std::string first_text(std::initializer_list<std::string_view> tags) const;
    void note(const std::string& msg) const;  // a diagnostic at the ability's line
    std::vector<std::string_view> names(std::string_view tag) const;  // a list: every occurrence appends (MCX1_RE_ANSWERS Q1)
    std::vector<int32_t> object_types(std::string_view tag) const;    // names() resolved, -1 for an unknown name
    int32_t object_type(std::string_view tag) const;                  // -1 without a value
    int32_t projectile(std::string_view tag) const;                   // -1 without a value
    uint64_t categories(std::string_view tag) const;                  // a CategoryMask; an unknown name is not reported

    ActivationChance activation_chance() const;
    // what the ability creates
    int32_t created_type() const;         // Mine_Type / Object_Type / Contamination_Object_Name
    int32_t creation_count() const;       // Number_Of_Mines / Number_Of_Bombs
    float creation_delay() const;         // Creation_Delay_In_Seconds / Spray_Time_In_Secs
    int32_t launched_projectile() const;  // Grenade_Type / Bomb_Type / Projectile_Type / Explosion_Type
    std::string spawn_bone() const;       // Spawn_Bone (LOB_SOLVER §3.5) / Spawn_Bone_Name / Grenade_Spawn_Bone (#728)
    float fuse_time() const;              // Grenade_Explode_Timer_In_Secs / Detonation_Time_In_Secs

    float damage_range() const;       // Damage_Range / Damage_Radius
    float damage_per_second() const;  // Damage_Per_Second / Shield_Damage_Per_Second / Shield_Drain_Per_Second
    uint16_t damage_type() const;     // Damage_Type (DamageArmorTable row)
    float duration() const;           // Duration_In_Secs / Duration_In_Seconds / Fire_Time_In_Secs / Duration_Of_Infection
    float charging_time() const;      // Charging_Time_In_Seconds / Charge_Up_Seconds
    float travel_time() const;        // Travel_Time_In_Secs / Stun_ / Confuse_Travel_Time_In_Secs
    float wave_range() const;         // Stun_Range / Confuse_Range
    float wave_time() const;          // Stun_Time_In_Secs / Confuse_Time_In_Secs
    int32_t max_targets() const;      // Lightning_Max_Targets / Max_Drain_Victims / Max_Targets
    float targets_radius() const;     // Lightning_Targets_Radius / Drain_Radius
    // Attack_Animation_Subindex (Arc_Sweep) / Attack_Anim_Sub_Index (Super_Laser): the explicit variant of the attack clip
    int32_t anim_variant() const;
    void lightning(AbilityLook& look) const;  // the bolts of Force_Lightning, Hack and Repair
    bool all_allies() const;       // Apply_To_All_Allies / Affects_All_Allies
    float defense_bonus() const;   // Defense_Bonus_Percentage / Enhancement_Percentage
    void blob_color(AbilityLook& look) const;  // Blob_Color: R, G, B, A 0..255 [M]
};

}  // namespace alamo::tactical::abilities
