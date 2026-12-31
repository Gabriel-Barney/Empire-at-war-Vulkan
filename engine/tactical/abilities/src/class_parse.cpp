#include "class_parse.hpp"

#include <algorithm>

#include "alamo/data/values.hpp"
#include "alamo/data/xml_values.hpp"
#include "alamo/tactical/abilities/ability_data.hpp"

namespace alamo::tactical::abilities {

float ClassParse::first_number(std::initializer_list<std::string_view> tags) const {
    for (std::string_view t : tags)
        if (const std::string_view v = e.text(t); !v.empty()) return data::xml_values::to_float(v);
    return 0.0f;
}

std::string ClassParse::first_text(std::initializer_list<std::string_view> tags) const {
    for (std::string_view t : tags)
        if (const std::string_view v = e.text(t); !v.empty()) return std::string(v);
    return {};
}

void ClassParse::note(const std::string& msg) const {
    if (diag) diag->push_back(std::to_string(e.line()) + ": " + msg);
}

std::vector<std::string_view> ClassParse::names(std::string_view tag) const {
    std::vector<std::string_view> out;
    for (std::string_view text : e.texts(tag))
        for (std::string_view n : data::split_list(text)) out.push_back(n);
    return out;
}

std::vector<int32_t> ClassParse::object_types(std::string_view tag) const {
    std::vector<int32_t> out;
    for (std::string_view n : names(tag)) out.push_back(r.object_type ? r.object_type(n) : -1);
    return out;
}

int32_t ClassParse::object_type(std::string_view tag) const {
    const std::string_view n = e.text(tag);
    return n.empty() || !r.object_type ? -1 : r.object_type(n);
}

int32_t ClassParse::projectile(std::string_view tag) const {
    const std::string_view n = e.text(tag);
    return n.empty() || !r.projectile ? -1 : r.projectile(n);
}

uint64_t ClassParse::categories(std::string_view tag) const { return parse_category_mask(e.text(tag), r); }

ActivationChance ClassParse::activation_chance() const {
    std::vector<float> v;
    for (std::string_view t : data::split_list(e.text("Activation_Chance")))
        if (const auto f = data::parse_float(t)) v.push_back(*f);
    ActivationChance out;
    if (v.size() == 1) {
        out.value = v[0];
    } else if (v.size() >= 2) {
        std::vector<std::pair<float, float>> pts;
        for (size_t i = 0; i + 1 < v.size(); i += 2) pts.emplace_back(v[i], v[i + 1]);
        out.curve.set(std::move(pts));
    }
    return out;
}

int32_t ClassParse::created_type() const {
    int32_t type = -1;
    for (std::string_view tag : {"Mine_Type", "Object_Type", "Contamination_Object_Name"})
        if (type < 0) type = object_type(tag);
    return type;
}

int32_t ClassParse::creation_count() const { return e.int_or("Number_Of_Mines", e.int_or("Number_Of_Bombs", 0)); }

float ClassParse::creation_delay() const { return first_number({"Creation_Delay_In_Seconds", "Spray_Time_In_Secs"}); }

int32_t ClassParse::launched_projectile() const {
    int32_t type = -1;
    for (std::string_view tag : {"Grenade_Type", "Bomb_Type", "Projectile_Type", "Explosion_Type"})
        if (type < 0) type = projectile(tag);
    return type;
}

std::string ClassParse::spawn_bone() const { return first_text({"Spawn_Bone", "Spawn_Bone_Name", "Grenade_Spawn_Bone"}); }

float ClassParse::fuse_time() const { return first_number({"Grenade_Explode_Timer_In_Secs", "Detonation_Time_In_Secs"}); }

float ClassParse::damage_range() const { return first_number({"Damage_Range", "Damage_Radius"}); }

float ClassParse::damage_per_second() const {
    return first_number({"Damage_Per_Second", "Shield_Damage_Per_Second", "Shield_Drain_Per_Second"});
}

uint16_t ClassParse::damage_type() const {
    const std::string_view n = e.text("Damage_Type");
    return n.empty() || !r.damage ? combat::kNoTypeId : r.damage(n);
}

float ClassParse::duration() const {
    const float secs = number("Duration_In_Secs");
    return secs != 0.0f ? secs : first_number({"Duration_In_Seconds", "Fire_Time_In_Secs", "Duration_Of_Infection"});
}

float ClassParse::charging_time() const { return first_number({"Charging_Time_In_Seconds", "Charge_Up_Seconds"}); }

float ClassParse::travel_time() const {
    return first_number({"Travel_Time_In_Secs", "Stun_Travel_Time_In_Secs", "Confuse_Travel_Time_In_Secs"});
}

float ClassParse::wave_range() const { return first_number({"Stun_Range", "Confuse_Range"}); }

float ClassParse::wave_time() const { return first_number({"Stun_Time_In_Secs", "Confuse_Time_In_Secs"}); }

int32_t ClassParse::max_targets() const {
    return e.int_or("Lightning_Max_Targets", e.int_or("Max_Drain_Victims", e.int_or("Max_Targets", 0)));
}

float ClassParse::targets_radius() const { return first_number({"Lightning_Targets_Radius", "Drain_Radius"}); }

int32_t ClassParse::anim_variant() const {
    return e.int_or("Attack_Animation_Subindex", e.int_or("Attack_Anim_Sub_Index", 0));
}

void ClassParse::lightning(AbilityLook& look) const {
    // The name is built: a plain literal would also count, in the tag ledger, for Laser_Defense_Ability's
    // retail-unused field of the same name, which no lightning class reads (gen_tag_ledger.py
    // literal_classes / built_tag_reads).
    static const std::string kLightningEffect = std::string("Lightning") + "_Effect_Name";
    look.lightning_effect = text(kLightningEffect);
    look.lightning_source_bone = text("Lightning_Source_Bone_Name");
    look.lightning_target_bone = text("Lightning_Target_Bone_Name");
}

bool ClassParse::all_allies() const { return flag("Apply_To_All_Allies") || flag("Affects_All_Allies"); }

float ClassParse::defense_bonus() const { return first_number({"Defense_Bonus_Percentage", "Enhancement_Percentage"}); }

void ClassParse::blob_color(AbilityLook& look) const {
    const std::vector<std::string_view> c = data::split_list(e.text("Blob_Color"));
    for (size_t k = 0; k < 4 && k < c.size(); ++k)
        look.blob_color[k] = std::clamp(data::parse_float_or(c[k], 255.0f) / 255.0f, 0.0f, 1.0f);
}

}  // namespace alamo::tactical::abilities
