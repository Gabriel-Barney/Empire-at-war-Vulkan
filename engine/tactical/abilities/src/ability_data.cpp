#include "alamo/tactical/abilities/ability_data.hpp"

#include <algorithm>
#include <cmath>
#include <initializer_list>

#include "alamo/core/hash.hpp"
#include "alamo/data/values.hpp"
#include "alamo/data/xml.hpp"
#include "alamo/data/xml_values.hpp"

namespace alamo::tactical::abilities {

namespace {

using combat::kModKindCount;
using combat::ModKind;
using combat::ProjectileCategory;

struct KindName {
    const char* name;
    uint8_t kind;
};
constexpr KindName kKinds[] = {
    {"WEAPON_DELAY", 1},  {"SHIELD_REGEN", 2},  {"SHIELD_REGEN_INTERVAL", 3}, {"ENERGY_REGEN", 4},
    {"ENERGY_REGEN_INTERVAL", 5}, {"SPEED", 6}, {"TAKE_DAMAGE", 7}, {"CAUSE_DAMAGE", 8},
    {"FIRE_RATE", 9}, {"SCATTER_RADIUS", 10}, {"TARGET_SPEED", 11}, {"TARGET_TAKE_DAMAGE", 12},
};
constexpr KindName kFlags[] = {
    {"WEAPONS_ENABLED", 1}, {"WEAPONS_ENABLED_FLAG", 1}, {"CAN_BE_SQUASHED", 2}, {"ALLOW_TARGET_DIMINISHING_FIREPOWER", 3},
};
constexpr KindName kProjCats[] = {
    {"DEFAULT", 0}, {"MISSILE", 1}, {"BOMB", 2}, {"GRENADE", 3}, {"ROCKET", 4},
    {"STATIC_BOMB", 5}, {"MPTL_ROCKET", 6}, {"LASER", 7}, {"LIGHT_SABER", 8}, {"CLUSTER_BOMB", 9},
};

bool ends_with_i(std::string_view s, std::string_view suffix) {
    return s.size() >= suffix.size() && iequals(s.substr(s.size() - suffix.size()), suffix);
}

void note(std::vector<std::string>* diag, uint32_t line, std::string msg) {
    if (diag) diag->push_back(std::to_string(line) + ": " + std::move(msg));
}
}  // namespace

uint8_t light_effect_type_from_name(std::string_view name) {
    std::string_view s = name;
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) s.remove_suffix(1);
    if (s.size() == 1 && s[0] >= '0' && s[0] <= '6') return static_cast<uint8_t>(s[0] - '0');
    static constexpr std::string_view kNames[] = {"None", "Color_Flash", "Linear_Pulse", "Smooth_Pulse", "Two_Way_Pulse",
                                                  "Continuous_Smooth_Pulse"};
    for (uint8_t i = 0; i < 6; ++i)
        if (s.size() == kNames[i].size()) {
            bool eq = true;
            for (size_t k = 0; k < s.size() && eq; ++k) {
                const auto lo = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
                eq = lo(s[k]) == lo(kNames[i][k]);
            }
            if (eq) return i;
        }
    return 0;
}

namespace {
using objects::AbilityElement;

// The names of a list field: every occurrence appends (MCX1_RE_ANSWERS Q1).
std::vector<std::string_view> name_list(const AbilityElement& e, std::string_view tag) {
    std::vector<std::string_view> out;
    for (std::string_view text : e.texts(tag))
        for (std::string_view n : data::split_list(text)) out.push_back(n);
    return out;
}

std::vector<int32_t> type_list(const AbilityElement& e, std::string_view tag, const AbilityResolvers& r) {
    std::vector<int32_t> out;
    for (std::string_view n : name_list(e, tag)) out.push_back(r.object_type ? r.object_type(n) : -1);
    return out;
}

// OI abilities
bool is_projectile_name(std::string_view n, const AbilityResolvers& r) {
    n = data::trim(n);
    if (n.empty()) return false;
    if (r.is_projectile) return r.is_projectile(n);
    return n.size() >= 4 && iequals(n.substr(0, 4), "Proj");  // [port] naming convention fallback
}
int32_t projectile_of(const AbilityElement& e, std::string_view tag, const AbilityResolvers& r) {
    const std::string_view n = data::trim(e.text(tag));
    if (n.empty() || !r.projectile) return -1;
    return r.projectile(n);
}
int32_t object_of(const AbilityElement& e, std::string_view tag, const AbilityResolvers& r) {
    const std::string_view n = data::trim(e.text(tag));
    if (n.empty() || !r.object_type) return -1;
    return r.object_type(n);
}
// First present tag of a list (classes spell the same field differently).
float f_any(const AbilityElement& e, std::initializer_list<std::string_view> tags, float fallback) {
    for (std::string_view t : tags)
        if (const std::string_view v = e.text(t); !v.empty()) return data::xml_values::to_float(v);
    return fallback;
}

void parse_class_fields(const AbilityElement& e, SpecialAbilityDesc& s, const AbilityResolvers& r) {
    // Activation_Chance: one value, or a flat (x, y) list read as a CubicInterpolator (§2.3.7, §3.3).
    {
        std::vector<float> v;
        for (std::string_view t : data::split_list(e.text("Activation_Chance"))) {
            const auto f = data::parse_float(t);
            if (f) v.push_back(*f);
        }
        if (v.size() == 1) {
            s.activation_chance = v[0];
        } else if (v.size() >= 2) {
            std::vector<std::pair<float, float>> pts;
            for (size_t i = 0; i + 1 < v.size(); i += 2) pts.emplace_back(v[i], v[i + 1]);
            s.chance_curve.set(std::move(pts));
        }
    }
    s.damage_amount = e.float_or("Damage_Amount", 0.0f);
    s.damage_percentage = e.float_or("Damage_Percentage", 0.0f);
    s.damage_interval = e.float_or("Damage_Interval_In_Secs", 0.0f);
    if (r.damage) {
        const std::string_view dt = data::trim(e.text("Damage_Type"));
        if (!dt.empty()) s.damage_type = r.damage(dt);
    }
    s.damage_range = f_any(e, {"Damage_Range", "Damage_Radius"}, 0.0f);
    s.travel_time = f_any(e, {"Travel_Time_In_Secs", "Stun_Travel_Time_In_Secs", "Confuse_Travel_Time_In_Secs"}, 0.0f);
    s.wave_range = f_any(e, {"Stun_Range", "Confuse_Range"}, 0.0f);
    s.wave_time = f_any(e, {"Stun_Time_In_Secs", "Confuse_Time_In_Secs"}, 0.0f);
    // Combat_Bonus (TACTICAL_COMBAT §4.3 lists) / Enhance_Defense (list 0) [inferred].
    using L = combat::ModList;
    auto set_bonus = [&s](L l, float v) { s.bonus[static_cast<size_t>(l)] = v; };
    set_bonus(L::MaxHealth, e.float_or("Health_Bonus_Percentage", 0.0f));
    set_bonus(L::Damage, e.float_or("Damage_Bonus_Percentage", 0.0f));
    set_bonus(L::MaxEnergy, e.float_or("Energy_Pool_Bonus_Percentage", 0.0f));
    set_bonus(L::MaxShield, e.float_or("Shield_Bonus_Percentage", 0.0f));
    set_bonus(L::MaxSpeed, e.float_or("Movement_Speed_Bonus_Percentage", 0.0f));
    set_bonus(L::Defense, f_any(e, {"Defense_Bonus_Percentage", "Enhancement_Percentage"}, 0.0f));
    set_bonus(L::AbilityRecharge, e.float_or("Ability_Recharge_Bonus_Percentage", 0.0f));
    set_bonus(L::FireRange, e.float_or("Fire_Range_Bonus_Percentage", 0.0f));
    set_bonus(L::BuildTime, e.float_or("Tactical_Build_Time_Bonus_Percentage", 0.0f));
    set_bonus(L::FireRate, e.float_or("Fire_Rate_Bonus_Percentage", 0.0f));  // [M: the fire-rate field name]
    s.apply_to_all_allies = e.bool_or("Apply_To_All_Allies", false) || e.bool_or("Affects_All_Allies", false);
    s.reverse_logic = e.bool_or("Reverse_Application_Logic", false);
    s.specific_faction = e.text("Specific_Faction");  // Combat_Bonus +0x1a0 (resolved by AbilitySystem::set_host)
    s.fow_reveal_multiplier = e.float_or("FOW_Reveal_Range_Multiplier", 1.0f);
    s.reinforcement_time_multiplier = e.float_or("Reinforcement_Time_Multiplier", 1.0f);
    s.stealth_duration_multiplier = e.float_or("Stealth_Duration_Multiplier", 1.0f);
    s.capture_time_multiplier = e.float_or("Capture_Point_Time_Multiplier", 1.0f);
    s.reinforcement_deploy_multiplier = e.float_or("Reinforcement_Deploy_Time_Multiplier", 1.0f);
    s.base_shield_upgrade = e.bool_or("Base_Shield_Upgrade", false);  // tru1 t02
    for (const int32_t t : type_list(e, "Additional_Garrison_Units", r))  // tru3 t05
        if (t >= 0) s.garrison_types.push_back(t);
    s.enable_bombing_runs = e.bool_or("Enable_Bombing_Runs", false);
    s.enable_bombardment = e.bool_or("Enable_Planetary_Bombardment", false);
    s.enable_special_weapons = e.bool_or("Enable_Special_Weapons", false);
    s.heal_range = e.float_or("Heal_Range", 0.0f);
    s.heal_percent = e.float_or("Heal_Percent", 0.0f);
    s.heal_amount = e.float_or("Heal_Amount", 0.0f);
    s.heal_interval = e.float_or("Heal_Interval_In_Secs", 0.0f);
    s.single_target_heal = e.bool_or("Single_Target_Heal", false);
    s.berserker_speed = e.float_or("Berserker_Speed", 0.0f);
    s.berserker_damage = e.float_or("Berserker_Damage", 0.0f);
    s.berserker_damage_range = e.float_or("Berserker_Damage_Range", 0.0f);
    s.berserker_duration = e.float_or("Berserker_Duration_In_Secs", 0.0f);
    s.catch_dist = e.float_or("Catch_Dist", 0.0f);  // Saber_Throw
    if (r.type_max_speed) {
        const std::string_view saber = data::trim(e.text("Saber_Name"));
        if (!saber.empty()) s.saber_speed = std::max(0.0f, r.type_max_speed(saber));
        if (!saber.empty() && r.type_max_flight_distance) s.saber_max_flight = std::max(0.0f, r.type_max_flight_distance(saber));
        if (!saber.empty() && r.projectile) s.saber_projectile = r.projectile(saber);  // the thrown saber's desc
    }
    s.activation_time = e.float_or("Activation_Time_In_Seconds", 0.0f);
    s.trigger_radius = e.float_or("Trigger_Radius", 0.0f);
    for (std::string_view tag : {"Mine_Type", "Object_Type", "Contamination_Object_Name"})
        if (s.spawn_type < 0) s.spawn_type = object_of(e, tag, r);
    s.spawn_count = e.int_or("Number_Of_Mines", e.int_or("Number_Of_Bombs", 0));
    s.creation_delay = f_any(e, {"Creation_Delay_In_Seconds", "Spray_Time_In_Secs"}, 0.0f);
    for (std::string_view tag : {"Grenade_Type", "Bomb_Type", "Projectile_Type", "Explosion_Type"})
        if (s.projectile < 0) s.projectile = projectile_of(e, tag, r);
    s.spawn_frame = f_any(e, {"Grenade_Spawn_Frame", "Spawn_Frame"}, 0.0f);
    // Grenade_Attack +0x1c0 is Grenade_Toss_Anim; Toss_Anim (+0x190) belongs to Remote_Bomb (xml_field_tables.md).
    s.toss_anim = e.text("Grenade_Toss_Anim");
    if (s.toss_anim.empty()) s.toss_anim = e.text("Toss_Anim");
    s.spawn_bone = e.text("Spawn_Bone");  // Remote_Bomb toss bone (LOB_SOLVER §3.5)
    if (s.spawn_bone.empty()) s.spawn_bone = e.text("Spawn_Bone_Name");  // Spawn_Ability +0x198 (§14)
    // #728: Grenade_Attack +0x1c8, resolved on the model by 0x700a70 (0x12d2a0) into the spawn request's bone [H].
    if (s.spawn_bone.empty()) s.spawn_bone = e.text("Grenade_Spawn_Bone");
    s.recharge_time_in_seconds = e.float_or("Recharge_Time_In_Seconds", 1.0f);  // Spawn_Ability +0x194 (§14)
    if (s.recharge_time_in_seconds < 0.0f) s.recharge_time_in_seconds = 0.0f;
    s.fuse_time = f_any(e, {"Grenade_Explode_Timer_In_Secs", "Detonation_Time_In_Secs"}, 0.0f);
    s.requires_direct_command = e.bool_or("Requires_Direct_Player_Command", false);
    s.max_targets = e.int_or("Lightning_Max_Targets", e.int_or("Max_Drain_Victims", e.int_or("Max_Targets", 0)));
    s.targets_radius = f_any(e, {"Lightning_Targets_Radius", "Drain_Radius"}, 0.0f);
    s.arc_width = e.float_or("Arc_Width_In_Degrees", 0.0f);
    s.arc_min = e.float_or("Arc_Min_Range", 0.0f);
    s.arc_max = e.float_or("Arc_Max_Range", 0.0f);
    s.sweep_time = e.float_or("Damage_Sweep_Time_In_Secs", 0.0f);
    s.anim_speedup = e.float_or("Attack_Animation_Speedup", 1.0f);
    s.right_to_left = e.bool_or("Apply_Damage_Right_To_Left", false);
    s.attack_anim = e.text("Attack_Animation");
    s.grabbed_anim = e.text("Target_Grabbed_Animation");  // Eat (+0x1d0): the victim loops it while held
    s.anim_sub_index = e.int_or("Attack_Animation_Subindex", e.int_or("Attack_Anim_Sub_Index", 0));
    s.damage_frame = e.int_or("Damage_Frame_Number", 0);
    s.begin_damage_frame = e.int_or("Begin_Applying_Damage_Frame", 0);
    s.attachment_frame = e.int_or("Attachment_Frame", 0);
    s.destruction_frame = e.int_or("Target_Destruction_Frame", 0);
    s.health_per_victim = e.float_or("Health_Per_Victim", 0.0f);
    s.fire_frame = e.int_or("Fire_Frame", 0);
    s.face_target = e.bool_or("Face_Target", false);
    s.turn_rate = e.float_or("Turn_Rate", 10.0f);      // ctor 0x714e30 defaults
    s.firing_cone = e.float_or("Firing_Cone", 45.0f);
    s.fire_delay = e.float_or("Fire_Delay", 0.0f);
    s.fire_continuation = e.float_or("Fire_Continuation", 0.0f);
    s.damage_per_second = f_any(e, {"Damage_Per_Second", "Shield_Damage_Per_Second", "Shield_Drain_Per_Second"}, 0.0f);
    s.charging_time = f_any(e, {"Charging_Time_In_Seconds", "Charge_Up_Seconds"}, 0.0f);
    s.should_heal = e.bool_or("Should_Heal", false);
    s.damage_multiplier = e.float_or("Damage_Multiplier", 1.0f);
    s.max_damage_per_victim = e.float_or("Max_Damage_Per_Victim", 0.0f);
    s.damage_arc = e.float_or("Damage_Arc_In_Degrees", 0.0f);
    s.distance_to_infect = e.float_or("Distance_To_Infect", 0.0f);
    s.seconds_to_infect = e.float_or("Seconds_To_Infect", 0.0f);
    s.infection_categories = parse_category_mask(e.text("Infection_CategoryMask"), r);
    for (std::string_view tag : {"Ability_Name", "Special_Ability_Name"}) {
        const std::string_view n = data::trim(e.text(tag));
        if (!n.empty() && s.ability_name_crc == 0) s.ability_name_crc = name_crc(n);
    }
    s.weapon_index = e.int_or("Weapon_Index", 0);
    // mcx4 (MCX4_T10_RE_ANSWERS §15): Hack / Repair acting member, flame-thrower damage delay, Buzz_Droids pack values
    // (negative ones read as 0, post-parse 0x71c670), Corrupt_Systems scatter radius.
    s.team_member_type = object_of(e, "Team_Member_With_Ability", r);
    s.flame_damage_delay = e.float_or("Damage_Delay_In_Secs", 0.2f);
    if (s.cls == SpecialClass::FlameThrower) s.flame_emitter_model_name = e.text("Flame_Emitter_Model_Name");  // #1294
    s.chase_radius = std::max(0.0f, e.float_or("Chase_Radius", 0.0f));
    s.own_damage_per_second = std::max(0.0f, e.float_or("Own_Damage_Per_Second", 0.0f));
    s.enemy_damage_per_second = std::max(0.0f, e.float_or("Enemy_Damage_Per_Second", 0.0f));
    s.inaccuracy_radius = e.float_or("Inaccuracy_Radius", 0.0f);
    // Durations: the classes spell them Duration_In_Secs / Duration_In_Seconds / Fire_Time_In_Secs.
    if (s.duration_secs == 0.0f) s.duration_secs = f_any(e, {"Duration_In_Seconds", "Fire_Time_In_Secs", "Duration_Of_Infection"}, 0.0f);
}

}  // namespace

SaberFlight saber_flight(float out_dist, float back_dist, float max_travel, float speed, float catch_dist) {
    SaberFlight f;
    if (!(speed > 0.0f)) return f;
    const float ltot = std::max(0.0f, out_dist) + std::max(0.0f, back_dist);
    const float b = max_travel > 0.0f ? max_travel : 3.0e38f;
    const float kc = std::floor(std::max(0.0f, ltot - catch_dist) / speed) + 1.0f;
    if (speed * kc < std::min(ltot, b)) {
        f.catch_step = static_cast<uint32_t>(kc);
        f.end = f.catch_step + 11u;  // SWORD_CATCH finishes at the 10th advance after its play tick, seen by the next update
        return f;
    }
    const float kd = std::min(std::ceil(ltot / speed), std::ceil(b / speed));
    f.end = std::max(1u, static_cast<uint32_t>(kd));  // epsilon 0 [M]
    return f;
}

// ---- OI abilities: CubicInterpolator ----
void CubicCurve::set(std::vector<std::pair<float, float>> pts) {
    std::stable_sort(pts.begin(), pts.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    const size_t n = pts.size();
    x.resize(n);
    y.resize(n);
    y2.assign(n, 0.0f);
    for (size_t i = 0; i < n; ++i) {
        x[i] = pts[i].first;
        y[i] = pts[i].second;
    }
    if (n < 3) return;
    // Natural spline second derivatives (tridiagonal solve, float).
    std::vector<float> u(n, 0.0f);
    for (size_t i = 1; i + 1 < n; ++i) {
        const float hl = x[i] - x[i - 1], hr = x[i + 1] - x[i], hs = x[i + 1] - x[i - 1];
        if (!(hl > 0.0f) || !(hr > 0.0f) || !(hs > 0.0f)) continue;
        const float sig = hl / hs;
        const float p = sig * y2[i - 1] + 2.0f;
        y2[i] = (sig - 1.0f) / p;
        const float d = (y[i + 1] - y[i]) / hr - (y[i] - y[i - 1]) / hl;
        u[i] = (6.0f * d / hs - sig * u[i - 1]) / p;
    }
    y2[n - 1] = 0.0f;
    for (size_t k = n - 1; k-- > 0;) y2[k] = y2[k] * y2[k + 1] + u[k];
}

float CubicCurve::eval(float v) const {
    const size_t m = x.size();
    if (m == 0) return 0.0f;
    const size_t k = static_cast<size_t>(std::upper_bound(x.begin(), x.end(), v) - x.begin());
    if (k >= m) return y[m - 1];
    if (k == 0) return y[0];
    const float h = x[k] - x[k - 1];
    if (!(h > 0.0f)) return y[k];
    const float a = (x[k] - v) / h, b = (v - x[k - 1]) / h;
    return a * y[k - 1] + b * y[k] + ((a * a * a - a) * y2[k - 1] + (b * b * b - b) * y2[k]) * (h * h) / 6.0f;
}

uint8_t mod_kind_from_name(std::string_view name) {
    name = data::trim(name);
    if (ends_with_i(name, "_MULTIPLIER")) name = name.substr(0, name.size() - 11);
    for (const KindName& k : kKinds)
        if (iequals(k.name, name)) return k.kind;
    return 0;
}

const char* mod_kind_name(uint8_t kind) {
    for (const KindName& k : kKinds)
        if (k.kind == kind) return k.name;
    return "";
}

uint8_t mod_flag_from_name(std::string_view name) {
    name = data::trim(name);
    for (const KindName& k : kFlags)
        if (iequals(k.name, name)) return k.kind;
    return 0;
}

uint64_t parse_category_mask(std::string_view text, const AbilityResolvers& r, std::vector<std::string>* diag) {
    uint64_t mask = 0;
    size_t i = 0;
    while (i <= text.size()) {
        size_t j = text.find('|', i);
        if (j == std::string_view::npos) j = text.size();
        const std::string_view tok = data::trim(text.substr(i, j - i));
        if (!tok.empty()) {
            if (iequals(tok, "All")) {
                mask = ~uint64_t{0};
            } else {
                const uint64_t m = r.category ? r.category(tok) : 0;
                if (m == 0 && diag) diag->push_back("unknown category " + std::string(tok));
                mask |= m;
            }
        }
        i = j + 1;
    }
    return mask;
}

uint32_t parse_projectile_categories(std::string_view text) {
    uint32_t m = 0;
    for (std::string_view n : data::split_list(text))
        for (const KindName& k : kProjCats)
            if (iequals(k.name, n)) m |= 1u << k.kind;
    return m;
}

bool parse_unit_ability(const AbilityElement& e, UnitAbilityRecord& out, const AbilityResolvers& r,
                        std::vector<std::string>* diag) {
    out = UnitAbilityRecord{};
    const std::string_view type_name = e.text("Type");
    out.type = ability_type_from_name(type_name);
    if (out.type == 0) {
        note(diag, e.line(), "unknown Unit_Ability Type '" + std::string(type_name) + "'");
        return false;
    }
    out.combat.ability_type = out.type;
    out.active_by_default = e.bool_or("Active_By_Default", false);
    out.effective_radius = e.float_or("Effective_Radius", 0.0f);
    out.recharge_seconds = e.float_or("Recharge_Seconds", 0.0f);
    out.expiration_seconds = e.float_or("Expiration_Seconds", 0.0f);
    out.is_pulsing = e.bool_or("Is_Pulsing", false);  // no reader in the original [M]: kept for the record only
    out.pulse_frequency_secs = e.float_or("Pulse_Frequency_Secs", 0.0f);
    out.max_pulses = e.int_or("Max_Number_Of_Pulses", 0);
    out.alternate_icon_name = e.text("Alternate_Icon_Name");
    out.alternate_name_text = e.text("Alternate_Name_Text");                // mcx4 t14 (GUI only)
    out.alternate_description_text = e.text("Alternate_Description_Text");  // mcx4 t14 (GUI only)
    out.gui_activated_ability_name = e.text("GUI_Activated_Ability_Name");
    out.gui_name_crc = out.gui_activated_ability_name.empty() ? 0u : name_crc(out.gui_activated_ability_name);
    out.spawned_object_type = e.text("Spawned_Object_Type");
    out.max_spawned_objects = e.int_or("Max_Num_Spawned_Objects", -1);  // [port] absent: no cap
    out.bomb_countdown_seconds = e.float_or("Bomb_Countdown_Seconds", 0.0f);
    out.area_effect_decal_distance = e.float_or("Area_Effect_Decal_Distance", 0.0f);
    // The lists below take every occurrence, one with child elements included.
    for (const AbilityElement::Field& c : e.all("Projectile_Types_Override"))
        for (std::string_view n : data::split_list(c.text)) {
            out.projectile_override_names.emplace_back(n);
            out.projectile_override.push_back(r.projectile ? r.projectile(n) : -1);
        }
    out.disable_movement = e.bool_or("Disable_Movement", false);
    out.friendly = e.bool_or("Friendly_Ability", false);
    out.stop_when_activated = e.bool_or("Stop_When_Activated", false);
    out.target_position_z_offset = e.int_or("Target_Position_Z_Offset", 0);
    out.must_be_bought_on_black_market = e.bool_or("Must_Be_Bought_On_Black_Market", false);
    out.damage_percent_when_activated = e.float_or("Damage_Percent_When_Activated", 0.0f);
    out.supports_autofire = e.bool_or("Supports_Autofire", false);
    out.particle_effect = e.text("Particle_Effect");
    // OI abilities: Spawned_Object_Type (instant effects / SELF_DESTRUCT / DEPLOY_TROOPERS), Target_Types (LURE).
    if (!out.spawned_object_type.empty()) {
        out.spawned_type = r.object_type ? r.object_type(out.spawned_object_type) : -1;
        if (is_projectile_name(out.spawned_object_type, r) && r.projectile) out.spawned_projectile = r.projectile(out.spawned_object_type);
    }
    out.target_types = type_list(e, "Target_Types", r);
    for (const AbilityElement::Field& c : e.all("Owner_Attachment_Bone"))  // REMAINING_GAPS §5.2
        for (std::string_view n : data::split_list(c.text)) out.owner_attachment_bones.emplace_back(n);
    out.combat.range_override = e.float_or("Targeting_Max_Attack_Distance", 0.0f);
    out.combat.inaccuracy_override = e.float_or("Targeting_Fire_Inaccuracy_Fixed_Radius_Override", 0.0f);
    out.armor_type_name = e.text("Armor_Type");
    if (!out.armor_type_name.empty() && r.armor) out.combat.armor_override = r.armor(out.armor_type_name);
    // <Mod_Multiplier>KIND_MULTIPLIER, value</Mod_Multiplier>, value with an optional trailing 'f'.
    for (const AbilityElement::Field& c : e.all("Mod_Multiplier")) {
        const auto pr = data::parse_pair(c.text);
        const uint8_t k = pr ? mod_kind_from_name(pr->first) : uint8_t{0};
        const auto v = pr ? data::parse_float(pr->second) : std::nullopt;
        if (k == 0 || !v) {
            note(diag, c.line, "bad Mod_Multiplier '" + std::string(c.text) + "'");
            continue;
        }
        out.combat.mult[static_cast<size_t>(k) - 1] = *v;
    }
    for (const AbilityElement::Field& c : e.all("Mod_Flag")) {
        const auto pr = data::parse_pair(c.text);
        const uint8_t k = pr ? mod_flag_from_name(pr->first) : uint8_t{0};
        const std::optional<bool> v = pr ? std::optional<bool>(data::xml_values::to_bool(pr->second)) : std::nullopt;
        if (k == 0 || k >= combat::kModFlagCount || !v) {
            note(diag, c.line, "bad Mod_Flag '" + std::string(c.text) + "'");
            continue;
        }
        out.combat.flag[k] = *v ? 1 : 0;
    }
    return true;
}

std::vector<UnitAbilityRecord> parse_unit_abilities(const data::XmlNode& type_element, const AbilityResolvers& r,
                                                    std::vector<std::string>* diag) {
    std::vector<UnitAbilityRecord> out;
    for (data::XmlNode block : type_element.children("Unit_Abilities_Data"))
        for (data::XmlNode e : block.children("Unit_Ability")) {
            UnitAbilityRecord rec;
            if (parse_unit_ability(e, rec, r, diag)) out.push_back(std::move(rec));
        }
    return out;
}

SpecialAbilityDesc parse_special_ability(const AbilityElement& e, const AbilityResolvers& r, std::vector<std::string>* diag) {
    SpecialAbilityDesc s;
    s.class_tag = std::string(e.tag());
    s.cls = special_class_from_tag(e.tag());
    s.name = std::string(e.name());
    s.name_crc = s.name.empty() ? 0u : name_crc(s.name);
    // mcx1 t10 (MCX1_RE_ANSWERS Q1, 0x48d340): without a Name attribute the original logs an error and parses no field
    // of the ability (the object is still created); every shipped ability has one.
    if (s.name.empty()) {
        note(diag, e.line(), "special ability <" + s.class_tag + "> has no Name attribute: none of its fields is read");
        return s;
    }
    const std::string_view style = e.text("Activation_Style");
    s.style = objects::parse_activation_style(style);
    if (!style.empty() && s.style == ActivationStyle::None) note(diag, e.line(), "unknown Activation_Style '" + std::string(style) + "'");
    s.initially_enabled = e.bool_or("Initially_Enabled", true);
    s.applicable_categories = parse_category_mask(e.text("Applicable_Unit_Categories"), r, diag);
    s.excluded_categories = parse_category_mask(e.text("Excluded_Unit_Categories"), r, diag);  // ledger: consumes Ability_Base.Excluded_Unit_Categories
    s.applicable_types = type_list(e, "Applicable_Unit_Types", r);
    s.excluded_types = type_list(e, "Excluded_Unit_Types", r);
    s.min_range = e.float_or("Activation_Min_Range", 0.0f);
    s.max_range = e.float_or("Activation_Max_Range", 0.0f);
    s.cable_drop_phase = e.float_or("Drop_Phase_Duration", 0.0f);  // r3g t04 (Cable_Ability)
    s.cable_pull_phase = e.float_or("Pull_Phase_Duration", 0.0f);
    s.cable_paralyze_phase = e.float_or("Paralyze_Phase_Duration", 0.0f);
    s.target_speed_decrease = e.float_or("Target_Speed_Decrease_Percent", 0.0f);
    s.target_damage_increase = e.float_or("Target_Damage_Increase_Percent", 0.0f);
    s.stacking_category = e.int_or("Stacking_Category", 0);
    s.damage_per_frame = e.float_or("Damage_Per_Frame", 0.0f);
    s.duration_secs = e.float_or("Duration_In_Secs", 0.0f);
    s.force_sight_duration = e.float_or("Force_Sight_Duration_In_Secs", 0.0f);  // fog follow-up
    s.stealth_transition_time = e.float_or("Stealth_Transition_Time", 0.0f);
    {  // the owner's and the target's light effect (0x48e4d0 / 0x48e880), every special ability
        const auto light = [&e](LightEffectDesc& l, std::string_view type_tag, std::string_view color_tag, std::string_view color2_tag,
                                std::string_view duration_tag, std::string_view pulses_tag) {
            l.type = light_effect_type_from_name(e.text(type_tag));
            float c[3];
            if (data::parse_floats(e.text(color_tag), c, 3) == 3) std::copy(c, c + 3, l.color);
            if (data::parse_floats(e.text(color2_tag), c, 3) == 3) std::copy(c, c + 3, l.color2);
            l.duration = e.float_or(duration_tag, 0.0f);
            l.pulses = e.int_or(pulses_tag, 1);
        };
        light(s.owner_light, "Owner_Light_Effect_Type",
              "Owner_Light_Effect_Color",
              "Owner_Light_Effect_Color2",
              "Owner_Light_Effect_Duration",
              "Owner_Light_Effect_Pulse_Count");
        light(s.target_light, "Target_Light_Effect_Type",
              "Target_Light_Effect_Color",
              "Target_Light_Effect_Color2",
              "Target_Light_Effect_Duration",
              "Target_Light_Effect_Pulse_Count");
    }
    s.must_be_bought_on_black_market = e.bool_or("Must_Be_Bought_On_Black_Market", false);
    s.defense_duration = e.float_or("Defense_Duration_In_Secs", 0.0f);
    s.protection_radius = e.float_or("Protection_Radius", 0.0f);
    s.zap_recharge = e.float_or("Recharge_Time_In_Secs", 0.0f);
    s.dist_travelled = e.float_or("Projectile_Dist_Travelled", 0.0f);
    s.targeted_categories = parse_projectile_categories(e.text("Projectile_Types_Targeted"));
    s.redirect_chance = e.float_or("Redirect_Chance", 0.0f);
    s.block_chance = e.float_or("Block_Chance", 0.0f);
    s.reaction_arc_deg = e.float_or("Reaction_Arc_In_Degrees", 360.0f);
    s.max_redirect_angle_deg = e.float_or("Max_Projectile_Redirection_Angle_In_Degrees", 0.0f);  // mcx4 t23
    s.turn_to_face_unblockable = e.bool_or("Turn_To_Face_Unblockable_Shots", false);
    s.terminate_on_move = e.bool_or("Terminate_Effect_On_Move_Command", false);  // mcx4 (§13)
    s.absorb_chance = e.float_or("Absorb_Chance", 0.0f);
    s.damage_absorb_percentage = e.float_or("Damage_Absorb_Percentage", 0.0f);  // mcx4 t06
    if (s.damage_absorb_percentage < 0.0f || s.damage_absorb_percentage > 1.0f) s.damage_absorb_percentage = 0.0f;
    s.damage_absorb_amount = e.float_or("Damage_Absorb_Amount", 0.0f);
    if (s.damage_absorb_amount < 0.0f) s.damage_absorb_amount = 0.0f;
    parse_class_fields(e, s, r);  // OI abilities (service_interval stays -1: per class)
    // mcx4 (MCX4_T10_RE_ANSWERS §15, post-parse 0x71c670): Damage_Radius >= Chase_Radius is reported and the two swapped.
    if (s.cls == SpecialClass::BuzzDroids && s.damage_range >= s.chase_radius) {
        note(diag, e.line(), "Buzz_Droids_Ability '" + s.name + "': Damage_Radius must be less than Chase_Radius (swapped)");
        std::swap(s.damage_range, s.chase_radius);
    }
    // R5 jamming visual (presentation only): Blob_* / Owner_Particle_* of Sensor_Jamming_Ability.
    if (s.cls == SpecialClass::SensorJamming) {
        s.blob_material = e.text("Blob_Material_Name");
        const std::vector<std::string_view> bc = data::split_list(e.text("Blob_Color"));
        for (size_t k = 0; k < 4 && k < bc.size(); ++k)
            s.blob_color[k] = std::clamp(data::parse_float_or(bc[k], 255.0f) / 255.0f, 0.0f, 1.0f);
        s.show_blob_to_enemies = e.bool_or("Show_Blob_To_Enemies", false);
        s.owner_particle_effect = e.text("Owner_Particle_Effect");
        const std::vector<std::string_view> bones = name_list(e, "Owner_Particle_Bone_Name");
        if (!bones.empty()) s.owner_particle_bone = std::string(bones.front());
    }
    // vis1 t06 (presentation only): the target / status particle names.
    s.target_particle_effect = e.text("Target_Particle_Effect");
    for (std::string_view b : name_list(e, "Target_Particle_Bone_Name")) s.target_particle_bones.emplace_back(b);
    s.stunned_effect = e.text("Stunned_Effect");
    s.infection_particle = e.text("Infection_Particle");
    // vis1 t08 (presentation only): the Drain_Life lightning, the Force_Healing range blob.
    if (s.cls == SpecialClass::DrainLife) {
        s.drain_effect = e.text("Drain_Effect_Name");
        s.drain_source_bone = e.text("Drain_Source_Bone_Name");
        s.drain_target_bone = e.text("Drain_Target_Bone_Name");
    }
    // #728 / #1241 (presentation only): Force_Lightning (+0x190) and Hack / Repair (+0x180, readers 0x7013d0 / 0x70c580 [H])
    if (s.cls == SpecialClass::ForceLightning || s.cls == SpecialClass::Hack || s.cls == SpecialClass::Repair) {
        // The name is built: a plain literal would also count, in the tag ledger, for Laser_Defense_Ability's
        // retail-unused field of the same name, which this class-gated read never touches (gen_tag_ledger.py
        // literal_classes / built_tag_reads).
        static const std::string kLightningEffect = std::string("Lightning") + "_Effect_Name";
        s.lightning_effect = e.text(kLightningEffect);
        s.lightning_source_bone = e.text("Lightning_Source_Bone_Name");
        // #1294: the ledger keys this row under Tractor_Beam_Attack_Ability (the field tables' label); retail's reader is
        // Force_Lightning's 0x6fd880 [H].
        if (s.cls == SpecialClass::ForceLightning) s.start_lightning_frame = e.float_or("Start_Lightning_Frame_Number", 0.0f);
        s.lightning_target_bone = e.text("Lightning_Target_Bone_Name");
    }
    if (s.cls == SpecialClass::LeechShields) s.leech_effect = e.text("Leech_Effect");  // #1294 (presentation only)
    if (s.cls == SpecialClass::Blast) {  // #1294 (presentation only)
        s.blast_charging_effect = e.text("Charging_Effect");
        s.blast_charged_effect = e.text("Charged_Effect");
    }
    if (s.cls == SpecialClass::TacticalBribe) {  // #1294 (presentation only)
        s.bribed_effect = e.text("Bribed_Effect");
        s.bribed_effect_small = e.text("Bribed_Effect_Small");
        s.effect_z_offset = e.float_or("Effect_Z_Offset", 0.0f);
    }
    if (s.cls == SpecialClass::ForceHealing) {
        s.blob_material = e.text("Heal_Range_Blob_Material");
        const std::vector<std::string_view> bc = data::split_list(e.text("Blob_Color"));
        for (size_t k = 0; k < 4 && k < bc.size(); ++k)
            s.blob_color[k] = std::clamp(data::parse_float_or(bc[k], 255.0f) / 255.0f, 0.0f, 1.0f);
    }
    return s;
}

std::vector<uint32_t> parse_special_abilities(const data::XmlNode& type_element, AbilityData& data, const AbilityResolvers& r,
                                              std::vector<std::string>* diag) {
    std::vector<uint32_t> out;
    for (data::XmlNode block : type_element.children("Abilities"))
        for (data::XmlNode e = block.first_child(); e; e = e.next_sibling()) {
            out.push_back(static_cast<uint32_t>(data.specials.size()));
            data.specials.push_back(parse_special_ability(e, r, diag));
        }
    return out;
}

combat::UnitAbilityState combat_ability_state(const AbilityObjectDesc& d, const std::array<uint8_t, 2>& active) {
    const UnitAbilityDesc* slots[2] = {nullptr, nullptr};
    for (size_t s = 0; s < 2 && s < d.unit_abilities.size(); ++s) slots[s] = &d.unit_abilities[s].combat;
    return unit_ability_state(slots, active);
}

void link_infection(const AbilityObjectDesc& d, std::span<const SpecialAbilityDesc> specials, combat::UnitDesc& ud) {
    ud.infection = combat::InfectionDesc{};
    for (const uint32_t i : d.specials) {
        if (i >= specials.size() || specials[i].cls != SpecialClass::Infection) continue;
        const SpecialAbilityDesc& s = specials[i];
        ud.infection.has = true;
        ud.infection.distance_to_infect = s.distance_to_infect;
        ud.infection.seconds_to_infect = s.seconds_to_infect;
        ud.infection.duration_secs = s.duration_secs;
        ud.infection.damage_per_second = s.damage_per_second;
        ud.infection.category_mask = s.infection_categories;
        return;
    }
}

}  // namespace alamo::tactical::abilities
