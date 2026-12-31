#include "alamo/anim/type_params.hpp"
#include "alamo/objects/game_object_types.hpp"

#include <cstdlib>

namespace alamo::anim {

TypeAnimParams type_anim_params(const objects::GameObjectTypes& types, objects::TypeIndex t, objects::ModeKind mode) {
    TypeAnimParams p;
    if (t >= types.size()) return p;
    switch (mode) {
        case objects::ModeKind::Galactic: p.model = std::string(types.get(t, objects::tags::Galactic_Model_Name)); break;
        case objects::ModeKind::Land:
            p.model = std::string(types.get(t, objects::tags::Land_Model_Name));
            p.anim_override = std::string(types.get(t, objects::tags::Land_Model_Anim_Override_Name));
            break;
        case objects::ModeKind::Space:
            p.model = std::string(types.get(t, objects::tags::Space_Model_Name));
            p.anim_override = std::string(types.get(t, objects::tags::Space_Model_Anim_Override_Name));
            break;
    }
    p.loop_idle = types.get(t, objects::tags::Loop_Idle_Anim_00);
    // Idle_Anim_00_Rate_Mod defaults to 1.0 (constructor default); an unset field keeps it.
    if (types.get_string(t, objects::tags::Idle_Anim_00_Rate_Mod).empty()) p.idle_rate = 1.0f;
    else p.idle_rate = types.get(t, objects::tags::Idle_Anim_00_Rate_Mod);
    if (!types.get_string(t, objects::tags::Movement_Animation_Speed).empty()) p.movement_anim_speed = types.get(t, objects::tags::Movement_Animation_Speed);
    p.scaled_walk_speed = types.get(t, objects::tags::Scale_Factor) * types.get(t, objects::tags::Walk_Animation_Speed);
    p.attack_overlay = types.get(t, objects::tags::Attack_Animation_Is_Overlay);
    const int32_t dt = find_anim_type(types.get(t, objects::tags::Specific_Death_Anim_Type));
    if (dt != kNoAnimType) p.death_type = dt;
    const std::string_view di = types.get(t, objects::tags::Specific_Death_Anim_Index);
    if (!di.empty()) p.death_index = static_cast<uint32_t>(std::strtoul(std::string(di).c_str(), nullptr, 10));
    // R3 behaviours: an unset field keeps the constructor default.
    const auto opt_float = [&types, t](const objects::FloatTag& field, float& out) {
        if (!types.get_string(t, field).empty()) out = types.get(t, field);
    };
    p.remove_upon_death = types.get(t, objects::tags::Remove_Upon_Death);
    opt_float(objects::tags::Death_Persistence_Duration, p.death_persistence_seconds);
    opt_float(objects::tags::Death_Fade_Time, p.death_fade_seconds);
    opt_float(objects::tags::Max_Flinch_Blend_Seconds, p.max_flinch_blend_seconds);
    opt_float(objects::tags::Max_Flinch_Hold_Seconds, p.max_flinch_hold_seconds);
    opt_float(objects::tags::Idle_Flinch_Interval_Seconds, p.idle_flinch_interval_seconds);
    opt_float(objects::tags::Attack_Flinch_Interval_Seconds, p.attack_flinch_interval_seconds);
    p.death_type_explicit = dt != kNoAnimType;
    p.spin_away_on_death = types.get(t, objects::tags::Spin_Away_On_Death);
    opt_float(objects::tags::Spin_Away_On_Death_Chance, p.spin_away_chance);
    opt_float(objects::tags::Spin_Away_On_Death_Time, p.spin_away_seconds);
    opt_float(objects::tags::Deployed_Walk_Anim_Speed, p.deployed_walk_anim_speed);
    opt_float(objects::tags::Deployment_Anim_Rate, p.deployment_anim_rate);
    p.allow_idle_when_moving = types.get(t, objects::tags::Allow_Idle_When_Moving);
    p.deploys = types.get(t, objects::tags::Deploys);  // #361
    p.death_clone_play_idle = types.get(t, objects::tags::Should_Death_Clone_Play_Idle);  // #729
    return p;
}

DeathParams death_params(const TypeAnimParams& p) {
    DeathParams d;
    d.type = p.death_type;
    d.type_explicit = p.death_type_explicit;
    d.index = p.death_index;
    d.remove_upon_death = p.remove_upon_death;
    d.persistence_seconds = p.death_persistence_seconds;
    d.fade_seconds = p.death_fade_seconds;
    d.spin_away = p.spin_away_on_death;
    d.spin_away_chance = p.spin_away_chance;
    d.spin_away_seconds = p.spin_away_seconds;
    return d;
}

}  // namespace alamo::anim
