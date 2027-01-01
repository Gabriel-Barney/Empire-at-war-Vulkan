// What each ability class reads of its XML element: every spelling of a field, and the value without it. The expected values are
// those of the parser that read every class's fields into one record (checked against it when a class moved).
#include <functional>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "alamo/core/hash.hpp"
#include "alamo/data/xml.hpp"
#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/test/support.hpp"
#include "class_rules.hpp"
#include "classes/absorb_blaster.hpp"
#include "classes/arc_sweep.hpp"
#include "classes/battlefield_modifier.hpp"
#include "classes/berserker.hpp"
#include "classes/blast.hpp"
#include "classes/buzz_droids.hpp"
#include "classes/cable.hpp"
#include "classes/cluster_bomb.hpp"
#include "classes/combat_bonus.hpp"
#include "classes/corrupt_systems.hpp"
#include "classes/delayed_creation.hpp"
#include "classes/drain_life.hpp"
#include "classes/eat_attack.hpp"
#include "classes/enable_ability.hpp"
#include "classes/energy_weapon.hpp"
#include "classes/enhance_defense.hpp"
#include "classes/find_weakness.hpp"
#include "classes/flame_thrower.hpp"
#include "classes/force_confuse.hpp"
#include "classes/force_healing.hpp"
#include "classes/force_lightning.hpp"
#include "classes/force_sight.hpp"
#include "classes/force_whirlwind.hpp"
#include "classes/garrison_upgrade.hpp"
#include "classes/generic_attack.hpp"
#include "classes/grenade_attack.hpp"
#include "classes/grip.hpp"
#include "classes/infection.hpp"
#include "classes/laser_defense.hpp"
#include "classes/leech_shields.hpp"
#include "classes/proximity_mines.hpp"
#include "classes/redirect_blaster.hpp"
#include "classes/remote_bomb.hpp"
#include "classes/saber_throw.hpp"
#include "classes/sensor_jamming.hpp"
#include "classes/shield_flare.hpp"
#include "classes/slowing_beam.hpp"
#include "classes/spawn.hpp"
#include "classes/stun_wave.hpp"
#include "classes/super_laser.hpp"
#include "classes/team_action.hpp"
#include "classes/vehicle_thief.hpp"
#include "classes/weapon_swap.hpp"
#include "classes/weatherproof.hpp"

using namespace alamo;
using namespace alamo::tactical;
using namespace alamo::tactical::abilities;
using S = SpecialClass;

namespace {

template <class T>
void add(std::ostringstream& out, const std::vector<T>& list) {
    out << '[';
    for (const T& x : list) out << x << ';';
    out << ']';
}
template <class T>
void add(std::ostringstream& out, const T& x) {
    out << x;
}
template <class... T>
std::string text(const T&... x) {
    std::ostringstream out;
    ((add(out, x), out << ' '), ...);
    std::string s = out.str();
    s.pop_back();
    return s;
}

using Show = std::function<std::string(const SpecialAbilityDesc&)>;
template <class Fields, class F>
Show fields(F show) {
    return [show](const SpecialAbilityDesc& s) { return show(class_fields<Fields>(s), s); };
}
#define FIELDS(type, ...) fields<type>([](const type& f, const SpecialAbilityDesc& s) { (void)s; return text(__VA_ARGS__); })

std::string melee(const MeleeFields& m) {
    return text(m.chance, m.attack_anim, m.anim_speedup, m.damage_amount, m.damage_percentage, m.damage_type);
}
std::string toss(const TossFields& t) { return text(t.anim, t.spawn_frame, t.bone); }
std::string wave(const WaveFields& w) { return text(w.range, w.travel_secs); }

const std::map<S, Show>& shows() {
    static const Show grip = FIELDS(GripFields, f.chance, f.damage_amount, f.damage_percentage, f.interval_secs);
    static const Show slowing = FIELDS(SlowingFields, f.speed_decrease, f.damage_increase);
    static const Show team_action = FIELDS(TeamActionFields, f.member_type, s.look.lightning_effect, s.look.lightning_source_bone,
                                           s.look.lightning_target_bone, s.look.start_lightning_frame);
    static const Show delayed = FIELDS(DelayedCreationFields, s.spawn_type, f.delay_secs);
    static const std::map<S, Show> all = {
        {S::CombatBonus, FIELDS(CombatBonusFields, std::vector<float>(f.bonus.begin(), f.bonus.end()), f.specific_faction)},
        {S::EnhanceDefense, FIELDS(EnhanceDefenseFields, f.enhancement, f.all_allies)},
        {S::BattlefieldModifier,
         FIELDS(BattlefieldModifierFields, f.fow_reveal, f.reinforcement_time, f.stealth_duration, f.capture_time,
                f.reinforcement_deploy, f.base_shield_upgrade, f.bombing_runs, f.special_weapons, f.bombardment, f.all_allies,
                f.reverse)},
        {S::ForceHealing, FIELDS(ForceHealingFields, f.range, f.percent, f.amount, f.interval_secs, f.single_target, s.look.blob_material,
                                 s.look.blob_radius, s.look.blob_color[0], s.look.blob_color[3])},
        {S::Berserker, FIELDS(BerserkerFields, f.speed, f.damage, f.damage_range, f.duration_secs)},
        {S::EnableAbility, FIELDS(EnableAbilityFields, f.ability_name_crc == name_crc("Shield_Up"), f.all_allies)},
        {S::WeaponSwap, FIELDS(WeaponSwapFields, f.weapon_index)},
        {S::Weatherproof, FIELDS(WeatherproofFields, f.all_allies)},
        {S::GarrisonUpgrade, FIELDS(GarrisonUpgradeFields, f.types, f.all_allies)},
        {S::FindWeakness, FIELDS(FindWeaknessFields, f.damage_bonus)},
        {S::Earthquake, grip},
        {S::Telekinesis, grip},
        {S::ForceLightning, FIELDS(ForceLightningFields, f.victims.max, f.victims.radius, s.look.lightning_effect, s.look.lightning_source_bone,
                                   s.look.lightning_target_bone, s.look.start_lightning_frame)},
        {S::DrainLife, FIELDS(DrainLifeFields, f.victims.max, f.victims.radius, f.damage_per_second, f.duration_secs, f.heals_user,
                              f.charging_secs, s.look.drain_effect, s.look.drain_source_bone, s.look.drain_target_bone)},
        {S::ForceWhirlwind, FIELDS(ForceWhirlwindFields, wave(f.wave), f.damage, f.chance.value, f.chance.curve.x)},
        {S::StunWave, FIELDS(StunWaveFields, wave(f.wave), f.stun_secs, s.look.stunned_effect)},
        {S::ForceConfuse, FIELDS(ForceConfuseFields, wave(f.wave), f.confuse_secs)},
        {S::ArcSweep, FIELDS(ArcSweepFields, melee(f.attack), f.width, f.min_range, f.max_range, f.sweep_secs, f.right_to_left,
                             f.anim_variant, f.first_damage_frame)},
        {S::GenericAttack, FIELDS(GenericAttackFields, melee(f.attack), f.damage_frame)},
        {S::EatAttack, FIELDS(EatAttackFields, melee(f.attack), f.grabbed_anim, f.attachment_frame, f.destruction_frame,
                              f.health_per_victim)},
        {S::ProximityMines, FIELDS(ProximityMinesFields, s.spawn_type, f.count, f.arm_secs, f.trigger_radius)},
        {S::BuzzDroids, FIELDS(BuzzDroidsFields, s.spawn_type, f.activation_secs, f.damage_radius, f.chase_radius,
                               f.own_damage_per_second, f.enemy_damage_per_second)},
        {S::Summon, delayed},
        {S::Radioactive, delayed},
        {S::GrenadeAttack, FIELDS(GrenadeAttackFields, s.projectile, toss(f.toss), f.fuse_secs, f.requires_direct_command)},
        {S::RemoteBomb, FIELDS(RemoteBombFields, s.projectile, toss(f.toss))},
        {S::ClusterBomb, FIELDS(ClusterBombFields, s.projectile, f.count, f.fuse_secs)},
        {S::Infection, FIELDS(InfectionFields, s.projectile, f.distance_to_infect, f.seconds_to_infect, f.duration_secs,
                              f.damage_per_second, f.categories, toss(f.toss))},
        {S::Spawn, FIELDS(SpawnFields, s.spawn_type, s.projectile, f.creation_delay_secs, f.recharge_secs, f.bone)},
        {S::SaberThrow, FIELDS(SaberThrowFields, s.projectile, f.catch_dist)},
        {S::TractorBeam, slowing},
        {S::ConcentrateFire, slowing},
        {S::EnergyWeapon, FIELDS(EnergyWeaponFields, f.damage_per_frame)},
        {S::SensorJamming, FIELDS(SensorJammingFields, f.duration_secs, s.look.blob_material, s.look.blob_color[0], s.look.show_blob_to_enemies,
                                  s.look.owner_particle_effect, s.look.owner_particle_bone)},
        {S::LaserDefense, FIELDS(LaserDefenseFields, f.defense_secs, f.protection_radius, f.zap_recharge_secs, f.min_travelled,
                                 f.targeted_categories)},
        {S::RedirectBlaster, FIELDS(RedirectBlasterFields, f.redirect_chance, f.block_chance, f.reaction_arc_deg, f.max_angle_deg,
                                    f.turn_to_unblockable)},
        {S::AbsorbBlaster, FIELDS(AbsorbBlasterFields, f.chance, f.damage_share, f.heal_amount)},
        {S::ForceSight, FIELDS(ForceSightFields, f.duration_secs)},
        {S::SuperLaser, FIELDS(SuperLaserFields, f.damage_per_frame, f.anim_variant, f.fire_frame, f.fire_delay_secs, f.face_target,
                               f.turn_rate, f.firing_cone, f.continuation_secs)},
        {S::LeechShields, FIELDS(LeechShieldsFields, f.duration_secs, f.drain_per_second, f.damage_multiplier, s.look.leech_effect)},
        {S::Blast, FIELDS(BlastFields, f.charge_secs, f.damage_multiplier, s.look.blast_charging_effect, s.look.blast_charged_effect)},
        {S::Hack, team_action},
        {S::Repair, team_action},
        {S::TacticalBribe,
         [](const SpecialAbilityDesc& s) { return text(s.look.bribed_effect, s.look.bribed_effect_small, s.look.effect_z_offset); }},
        {S::VehicleThief, FIELDS(VehicleThiefFields, f.chance)},
        {S::CorruptSystems, FIELDS(CorruptSystemsFields, f.duration_secs, f.drain_per_second, f.inaccuracy_radius)},
        {S::FlameThrower, FIELDS(FlameThrowerFields, f.damage_amount, f.damage_arc, f.fire_delay_secs, f.fire_secs, f.damage_delay_secs,
                                 f.emitter_model)},
        {S::ShieldFlare, FIELDS(ShieldFlareFields, f.charge_secs, f.damage_radius, f.max_damage_per_victim)},
        {S::Cable, FIELDS(CableFields, f.drop_phase, f.pull_phase, f.paralyze_phase)},
    };
    return all;
}

// An empty element shows the values a class has without any field.
struct Case {
    S cls;
    const char* xml;
    const char* expected;
};
const Case kCases[] = {
    {S::CombatBonus, "", "[0;0;0;0;0;0;0;0;0;0;0;] "},
    {S::CombatBonus,
     "<Health_Bonus_Percentage>1</Health_Bonus_Percentage><Damage_Bonus_Percentage>2</Damage_Bonus_Percentage>"
     "<Energy_Pool_Bonus_Percentage>3</Energy_Pool_Bonus_Percentage><Shield_Bonus_Percentage>4</Shield_Bonus_Percentage>"
     "<Movement_Speed_Bonus_Percentage>5</Movement_Speed_Bonus_Percentage><Defense_Bonus_Percentage>6</Defense_Bonus_Percentage>"
     "<Ability_Recharge_Bonus_Percentage>7</Ability_Recharge_Bonus_Percentage>"
     "<Fire_Range_Bonus_Percentage>8</Fire_Range_Bonus_Percentage>"
     "<Tactical_Build_Time_Bonus_Percentage>9</Tactical_Build_Time_Bonus_Percentage>"
     "<Fire_Rate_Bonus_Percentage>10</Fire_Rate_Bonus_Percentage><Specific_Faction>Empire</Specific_Faction>",
     "[6;2;1;4;3;5;10;0;8;7;9;] Empire"},
    {S::EnhanceDefense, "", "0 0"},
    {S::EnhanceDefense,
     "<Enhancement_Percentage>0.25</Enhancement_Percentage><Apply_To_All_Allies>Yes</Apply_To_All_Allies>", "0.25 1"},
    {S::BattlefieldModifier, "", "1 1 1 1 1 0 0 0 0 0 0"},
    {S::BattlefieldModifier,
     "<FOW_Reveal_Range_Multiplier>2</FOW_Reveal_Range_Multiplier><Reinforcement_Time_Multiplier>3</Reinforcement_Time_Multiplier>"
     "<Stealth_Duration_Multiplier>4</Stealth_Duration_Multiplier><Capture_Point_Time_Multiplier>5</Capture_Point_Time_Multiplier>"
     "<Reinforcement_Deploy_Time_Multiplier>6</Reinforcement_Deploy_Time_Multiplier><Base_Shield_Upgrade>Yes</Base_Shield_Upgrade>"
     "<Enable_Special_Weapons>Yes</Enable_Special_Weapons><Affects_All_Allies>Yes</Affects_All_Allies>",
     "2 3 4 5 6 1 0 1 0 1 0"},
    {S::BattlefieldModifier,
     "<Enable_Bombing_Runs>Yes</Enable_Bombing_Runs><Enable_Planetary_Bombardment>Yes</Enable_Planetary_Bombardment>"
     "<Reverse_Application_Logic>Yes</Reverse_Application_Logic>",
     "1 1 1 1 1 0 1 0 1 0 1"},
    {S::ForceHealing, "", "0 0 0 0 0  0 1 1"},
    {S::ForceHealing,
     "<Heal_Range>200</Heal_Range><Heal_Percent>0.25</Heal_Percent><Heal_Amount>-3</Heal_Amount>"
     "<Heal_Interval_In_Secs>1.5</Heal_Interval_In_Secs><Single_Target_Heal>Yes</Single_Target_Heal>"
     "<Heal_Range_Blob_Material>Ring</Heal_Range_Blob_Material><Blob_Color>0, 10, 20, 0</Blob_Color>",
     "200 0.25 -3 1.5 1 Ring 200 0 0"},
    {S::Berserker, "", "0 0 0 0"},
    {S::Berserker,
     "<Berserker_Speed>1</Berserker_Speed><Berserker_Damage>2</Berserker_Damage><Berserker_Damage_Range>3</Berserker_Damage_Range>"
     "<Berserker_Duration_In_Secs>4</Berserker_Duration_In_Secs>",
     "1 2 3 4"},
    {S::EnableAbility, "", "0 0"},
    {S::EnableAbility, "<Ability_Name>Shield_Up</Ability_Name><Special_Ability_Name>Other</Special_Ability_Name>", "1 0"},
    {S::EnableAbility, "<Special_Ability_Name>Shield_Up</Special_Ability_Name><Apply_To_All_Allies>Yes</Apply_To_All_Allies>", "1 1"},
    {S::WeaponSwap, "", "0"},
    {S::WeaponSwap, "<Weapon_Index>2</Weapon_Index>", "2"},
    {S::Weatherproof, "", "0"},
    {S::Weatherproof, "<Apply_To_All_Allies>Yes</Apply_To_All_Allies>", "1"},
    {S::GarrisonUpgrade, "", "[] 0"},
    {S::GarrisonUpgrade,
     "<Additional_Garrison_Units>Type_A, Nobody, Type_B</Additional_Garrison_Units>"
     "<Additional_Garrison_Units>Type_A</Additional_Garrison_Units><Apply_To_All_Allies>Yes</Apply_To_All_Allies>",
     "[1;2;1;] 1"},
    {S::FindWeakness, "", "0"},
    {S::FindWeakness, "<Damage_Bonus_Percentage>0.5</Damage_Bonus_Percentage>", "0.5"},
    {S::Earthquake, "", "1 0 0 0"},
    {S::Earthquake,
     "<Activation_Chance>0.25</Activation_Chance><Damage_Amount>2</Damage_Amount><Damage_Percentage>3</Damage_Percentage>"
     "<Damage_Interval_In_Secs>4</Damage_Interval_In_Secs>",
     "0.25 2 3 4"},
    {S::Telekinesis, "<Activation_Chance>0, 0, 5, 1</Activation_Chance><Damage_Amount>2</Damage_Amount>", "1 2 0 0"},
    {S::ForceLightning, "", "0 0    0"},
    {S::ForceLightning,
     "<Lightning_Max_Targets>4</Lightning_Max_Targets><Max_Targets>9</Max_Targets>"
     "<Lightning_Targets_Radius>50</Lightning_Targets_Radius><Lightning_Effect_Name>Bolt</Lightning_Effect_Name>"
     "<Lightning_Source_Bone_Name>Hand</Lightning_Source_Bone_Name><Lightning_Target_Bone_Name>Chest</Lightning_Target_Bone_Name>"
     "<Start_Lightning_Frame_Number>8</Start_Lightning_Frame_Number>",
     "4 50 Bolt Hand Chest 8"},
    {S::ForceLightning, "<Max_Targets>9</Max_Targets>", "9 0    0"},
    {S::DrainLife, "", "0 0 0 0 0 0   "},
    {S::DrainLife,
     "<Max_Drain_Victims>3</Max_Drain_Victims><Drain_Radius>60</Drain_Radius><Damage_Per_Second>5</Damage_Per_Second>"
     "<Duration_In_Secs>6</Duration_In_Secs><Should_Heal>Yes</Should_Heal><Charging_Time_In_Seconds>7</Charging_Time_In_Seconds>"
     "<Drain_Effect_Name>Red</Drain_Effect_Name><Drain_Source_Bone_Name>Hand</Drain_Source_Bone_Name>"
     "<Drain_Target_Bone_Name>Chest</Drain_Target_Bone_Name>",
     "3 60 5 6 1 7 Red Hand Chest"},
    {S::DrainLife, "<Shield_Drain_Per_Second>5</Shield_Drain_Per_Second><Duration_In_Seconds>6</Duration_In_Seconds>", "0 0 5 6 0 0   "},
    {S::ForceWhirlwind, "", "0 0 0 1 []"},
    {S::ForceWhirlwind,
     "<Damage_Range>75</Damage_Range><Travel_Time_In_Secs>1.5</Travel_Time_In_Secs><Damage_Amount>45</Damage_Amount>"
     "<Activation_Chance>500,1.0, 0,0.0, 5,1.0</Activation_Chance>",
     "75 1.5 45 1 [0;5;500;]"},
    {S::ForceWhirlwind, "<Damage_Radius>75</Damage_Radius><Activation_Chance>0.5</Activation_Chance>", "75 0 0 0.5 []"},
    {S::StunWave, "", "0 0 0 "},
    {S::StunWave,
     "<Stun_Range>100</Stun_Range><Stun_Travel_Time_In_Secs>1.5</Stun_Travel_Time_In_Secs><Stun_Time_In_Secs>8</Stun_Time_In_Secs>"
     "<Stunned_Effect>Stars</Stunned_Effect>",
     "100 1.5 8 Stars"},
    {S::ForceConfuse, "", "0 0 0"},
    {S::ForceConfuse,
     "<Confuse_Range>100</Confuse_Range><Confuse_Travel_Time_In_Secs>1.5</Confuse_Travel_Time_In_Secs>"
     "<Confuse_Time_In_Secs>8</Confuse_Time_In_Secs>",
     "100 1.5 8"},
    {S::ArcSweep, "", "1  1 0 0 65535 0 0 0 0 0 0 0"},
    {S::ArcSweep,
     "<Activation_Chance>0.5</Activation_Chance><Attack_Animation>Sweep</Attack_Animation>"
     "<Attack_Animation_Speedup>2</Attack_Animation_Speedup><Damage_Amount>3</Damage_Amount><Damage_Percentage>4</Damage_Percentage>"
     "<Damage_Type>Claw</Damage_Type><Arc_Width_In_Degrees>90</Arc_Width_In_Degrees><Arc_Min_Range>10</Arc_Min_Range>"
     "<Arc_Max_Range>60</Arc_Max_Range><Damage_Sweep_Time_In_Secs>0.5</Damage_Sweep_Time_In_Secs>"
     "<Apply_Damage_Right_To_Left>Yes</Apply_Damage_Right_To_Left><Attack_Animation_Subindex>1</Attack_Animation_Subindex>"
     "<Begin_Applying_Damage_Frame>12</Begin_Applying_Damage_Frame>",
     "0.5 Sweep 2 3 4 7 90 10 60 0.5 1 1 12"},
    {S::GenericAttack, "", "1  1 0 0 65535 0"},
    {S::GenericAttack, "<Damage_Frame_Number>12</Damage_Frame_Number><Damage_Amount>3</Damage_Amount>", "1  1 3 0 65535 12"},
    {S::EatAttack, "", "1  1 0 0 65535  0 0 0"},
    {S::EatAttack,
     "<Target_Grabbed_Animation>Eaten</Target_Grabbed_Animation><Attachment_Frame>1</Attachment_Frame>"
     "<Target_Destruction_Frame>2</Target_Destruction_Frame><Health_Per_Victim>3</Health_Per_Victim>",
     "1  1 0 0 65535 Eaten 1 2 3"},
    {S::ProximityMines, "", "-1 0 0 0"},
    {S::ProximityMines,
     "<Mine_Type>Type_A</Mine_Type><Number_Of_Mines>3</Number_Of_Mines>"
     "<Activation_Time_In_Seconds>2</Activation_Time_In_Seconds><Trigger_Radius>10</Trigger_Radius>",
     "1 3 2 10"},
    {S::BuzzDroids, "", "-1 0 0 0 0 0"},
    {S::BuzzDroids,
     "<Object_Type>Type_A</Object_Type><Activation_Time_In_Seconds>2</Activation_Time_In_Seconds><Damage_Radius>30</Damage_Radius>"
     "<Chase_Radius>90</Chase_Radius><Own_Damage_Per_Second>4</Own_Damage_Per_Second>"
     "<Enemy_Damage_Per_Second>-5</Enemy_Damage_Per_Second>",
     "1 2 30 90 4 0"},
    {S::BuzzDroids, "<Damage_Radius>90</Damage_Radius><Chase_Radius>30</Chase_Radius>", "-1 0 30 90 0 0"},  // swapped
    {S::Summon, "", "-1 0"},
    {S::Summon, "<Object_Type>Type_B</Object_Type><Creation_Delay_In_Seconds>1.5</Creation_Delay_In_Seconds>", "2 1.5"},
    {S::Radioactive, "", "-1 0"},
    {S::Radioactive,
     "<Contamination_Object_Name>Type_B</Contamination_Object_Name><Spray_Time_In_Secs>1.5</Spray_Time_In_Secs>", "2 1.5"},
    {S::GrenadeAttack, "", "-1  0  0 0"},
    {S::GrenadeAttack,
     "<Grenade_Type>Type_A</Grenade_Type><Grenade_Toss_Anim>Toss</Grenade_Toss_Anim><Grenade_Spawn_Frame>12</Grenade_Spawn_Frame>"
     "<Grenade_Spawn_Bone>Hand</Grenade_Spawn_Bone><Grenade_Explode_Timer_In_Secs>3</Grenade_Explode_Timer_In_Secs>"
     "<Requires_Direct_Player_Command>Yes</Requires_Direct_Player_Command>",
     "1 Toss 12 Hand 3 1"},
    {S::RemoteBomb, "", "-1  0 "},
    {S::RemoteBomb,
     "<Bomb_Type>Type_B</Bomb_Type><Toss_Anim>Toss</Toss_Anim><Spawn_Frame>12</Spawn_Frame><Spawn_Bone>Hand</Spawn_Bone>", "2 Toss 12 Hand"},
    {S::ClusterBomb, "", "-1 0 0"},
    {S::ClusterBomb,
     "<Bomb_Type>Type_B</Bomb_Type><Number_Of_Bombs>5</Number_Of_Bombs><Detonation_Time_In_Secs>3</Detonation_Time_In_Secs>", "2 5 3"},
    {S::Infection, "", "-1 0 0 0 0 0  0 "},
    {S::Infection,
     "<Projectile_Type>Type_A</Projectile_Type><Distance_To_Infect>70</Distance_To_Infect><Seconds_To_Infect>2</Seconds_To_Infect>"
     "<Duration_Of_Infection>30</Duration_Of_Infection><Damage_Per_Second>5</Damage_Per_Second>"
     "<Infection_CategoryMask>Infantry</Infection_CategoryMask>"
     "<Shoot_Anim>BOMBTOSS</Shoot_Anim><Spawn_Frame>13.0</Spawn_Frame><Spawn_Bone>MuzzleB_00</Spawn_Bone>",
     "1 70 2 30 5 4 BOMBTOSS 13 MuzzleB_00"},
    {S::Spawn, "", "-1 -1 0 1 "},
    {S::Spawn,
     "<Object_Type>Type_A</Object_Type><Explosion_Type>Type_B</Explosion_Type>"
     "<Creation_Delay_In_Seconds>2.5</Creation_Delay_In_Seconds><Recharge_Time_In_Seconds>3</Recharge_Time_In_Seconds>"
     "<Spawn_Bone_Name>Bay</Spawn_Bone_Name>",
     "1 2 2.5 3 Bay"},
    {S::Spawn, "<Object_Type>Nobody</Object_Type><Recharge_Time_In_Seconds>-3</Recharge_Time_In_Seconds>", "-1 -1 0 0 "},
    {S::SaberThrow, "", "-1 0"},
    {S::SaberThrow, "<Saber_Name>Type_A</Saber_Name><Catch_Dist>15</Catch_Dist>", "1 15"},
    {S::SuperLaser, "", "0 0 0 0 0 10 45 0"},
    {S::SuperLaser,
     "<Damage_Per_Frame>5</Damage_Per_Frame><Attack_Anim_Sub_Index>2</Attack_Anim_Sub_Index><Fire_Frame>12</Fire_Frame>"
     "<Fire_Delay>1.5</Fire_Delay><Face_Target>Yes</Face_Target><Turn_Rate>0</Turn_Rate><Firing_Cone>90</Firing_Cone>"
     "<Fire_Continuation>3</Fire_Continuation>",
     "5 2 12 1.5 1 0 90 3"},
    {S::LeechShields, "", "0 0 1 "},
    {S::LeechShields,
     "<Duration_In_Secs>6</Duration_In_Secs><Shield_Damage_Per_Second>7</Shield_Damage_Per_Second>"
     "<Damage_Multiplier>0.5</Damage_Multiplier><Leech_Effect>Leech</Leech_Effect>",
     "6 7 0.5 Leech"},
    {S::Blast, "", "0 1  "},
    {S::Blast,
     "<Charging_Time_In_Seconds>2</Charging_Time_In_Seconds><Charge_Up_Seconds>9</Charge_Up_Seconds>"
     "<Damage_Multiplier>5</Damage_Multiplier><Charging_Effect>Up</Charging_Effect><Charged_Effect>Full</Charged_Effect>",
     "2 5 Up Full"},
    {S::Hack, "", "-1    0"},
    {S::Hack,
     "<Team_Member_With_Ability>Type_A</Team_Member_With_Ability><Lightning_Effect_Name>Arc</Lightning_Effect_Name>"
     "<Lightning_Source_Bone_Name>Hand</Lightning_Source_Bone_Name><Lightning_Target_Bone_Name>Root</Lightning_Target_Bone_Name>"
     "<Start_Lightning_Frame_Number>8</Start_Lightning_Frame_Number>",
     "1 Arc Hand Root 0"},
    {S::Repair, "<Team_Member_With_Ability>Type_B</Team_Member_With_Ability><Lightning_Effect_Name>Arc</Lightning_Effect_Name>", "2 Arc   0"},
    {S::TacticalBribe,
     "<Bribed_Effect>Coins</Bribed_Effect><Bribed_Effect_Small>Coin</Bribed_Effect_Small><Effect_Z_Offset>35</Effect_Z_Offset>", "Coins Coin 35"},
    {S::VehicleThief, "", "1"},
    {S::VehicleThief, "<Activation_Chance>0.4</Activation_Chance>", "0.4"},
    {S::CorruptSystems, "", "0 0 0"},
    {S::CorruptSystems,
     "<Duration_In_Secs>6</Duration_In_Secs><Shield_Drain_Per_Second>7</Shield_Drain_Per_Second><Inaccuracy_Radius>40</Inaccuracy_Radius>",
     "6 7 40"},
    {S::FlameThrower, "", "0 0 0 0 0.2 "},
    {S::FlameThrower,
     "<Damage_Amount>90</Damage_Amount><Damage_Arc_In_Degrees>45</Damage_Arc_In_Degrees><Fire_Delay>0.5</Fire_Delay>"
     "<Fire_Time_In_Secs>3</Fire_Time_In_Secs><Damage_Delay_In_Secs>0.7</Damage_Delay_In_Secs>"
     "<Flame_Emitter_Model_Name>p_flame</Flame_Emitter_Model_Name>",
     "90 45 0.5 3 0.7 p_flame"},
    {S::ShieldFlare, "", "0 0 0"},
    {S::ShieldFlare,
     "<Charge_Up_Seconds>2</Charge_Up_Seconds><Damage_Radius>30</Damage_Radius><Max_Damage_Per_Victim>200</Max_Damage_Per_Victim>", "2 30 200"},
    {S::Cable, "", "0 0 0"},
    {S::Cable,
     "<Drop_Phase_Duration>110</Drop_Phase_Duration><Pull_Phase_Duration>140</Pull_Phase_Duration>"
     "<Paralyze_Phase_Duration>300</Paralyze_Phase_Duration>",
     "110 140 300"},
    {S::TractorBeam, "", "0 0"},
    {S::TractorBeam,
     "<Target_Speed_Decrease_Percent>0.75</Target_Speed_Decrease_Percent>"
     "<Target_Damage_Increase_Percent>0.5</Target_Damage_Increase_Percent>",
     "0.75 0.5"},
    {S::ConcentrateFire, "<Target_Speed_Decrease_Percent>0.1</Target_Speed_Decrease_Percent>", "0.1 0"},
    {S::EnergyWeapon, "", "0"},
    {S::EnergyWeapon, "<Damage_Per_Frame>50</Damage_Per_Frame>", "50"},
    {S::SensorJamming, "", "0  1 0  "},
    {S::SensorJamming,
     "<Duration_In_Secs>6</Duration_In_Secs><Blob_Material_Name>Blob</Blob_Material_Name><Blob_Color>51,0,0,255</Blob_Color>"
     "<Show_Blob_To_Enemies>Yes</Show_Blob_To_Enemies><Owner_Particle_Effect>Sparks</Owner_Particle_Effect>"
     "<Owner_Particle_Bone_Name>Root, Hand</Owner_Particle_Bone_Name>",
     "6 Blob 0.2 1 Sparks Root"},
    {S::LaserDefense, "", "0 0 0 0 0"},
    {S::LaserDefense,
     "<Defense_Duration_In_Secs>10</Defense_Duration_In_Secs><Protection_Radius>400</Protection_Radius>"
     "<Recharge_Time_In_Secs>0.25</Recharge_Time_In_Secs><Projectile_Dist_Travelled>40</Projectile_Dist_Travelled>"
     "<Projectile_Types_Targeted>MISSILE | GRENADE</Projectile_Types_Targeted>",
     "10 400 0.25 40 10"},
    {S::RedirectBlaster, "", "0 0 360 0 0"},
    {S::RedirectBlaster,
     "<Redirect_Chance>0.3</Redirect_Chance><Block_Chance>0.6</Block_Chance><Reaction_Arc_In_Degrees>180</Reaction_Arc_In_Degrees>"
     "<Max_Projectile_Redirection_Angle_In_Degrees>30</Max_Projectile_Redirection_Angle_In_Degrees>"
     "<Turn_To_Face_Unblockable_Shots>Yes</Turn_To_Face_Unblockable_Shots>",
     "0.3 0.6 180 30 1"},
    {S::AbsorbBlaster, "", "0 0 0"},
    {S::AbsorbBlaster,
     "<Absorb_Chance>0.4</Absorb_Chance><Damage_Absorb_Percentage>0.2</Damage_Absorb_Percentage><Damage_Absorb_Amount>1</Damage_Absorb_Amount>",
     "0.4 0.2 1"},
    {S::AbsorbBlaster, "<Damage_Absorb_Percentage>20</Damage_Absorb_Percentage><Damage_Absorb_Amount>-1</Damage_Absorb_Amount>", "0 0 0"},
    {S::ForceSight, "", "0"},
    {S::ForceSight, "<Force_Sight_Duration_In_Secs>10</Force_Sight_Duration_In_Secs>", "10"},
};

AbilityResolvers resolvers() {
    AbilityResolvers r;
    r.object_type = r.projectile = [](std::string_view n) { return n == "Type_A" ? 1 : n == "Type_B" ? 2 : -1; };
    r.damage = [](std::string_view n) -> uint16_t { return n == "Claw" ? 7 : combat::kNoTypeId; };
    r.category = [](std::string_view n) -> uint64_t { return n == "Infantry" ? 4 : 0; };
    return r;
}

}  // namespace

void test_class_parse() {
    const AbilityResolvers r = resolvers();
    for (const Case& c : kCases) {
        const std::string tag = special_class_name(c.cls);
        const auto doc = data::XmlDocument::parse("<" + tag + " Name=\"X\">" + c.xml + "</" + tag + ">", "case.xml");
        const std::string shown = shows().at(c.cls)(parse_special_ability(doc.root(), r, nullptr));
        CHECK(shown == c.expected);
        if (shown != c.expected) std::printf("  %s: \"%s\"\n", tag.c_str(), shown.c_str());
    }
    // a class that reads fields joins the table
    for (int i = 0; i < 256; ++i) {
        const auto cls = static_cast<S>(i);
        const ClassRules* rules = class_rules(cls);
        CHECK((rules && rules->parse) == shows().contains(cls));
    }
}
