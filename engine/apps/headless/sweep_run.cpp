// alamo_headless --sweep (#1668): see sweep_run.hpp.
#include "sweep_run.hpp"

#include <cstdio>

#if defined(ALAMO_HEADLESS_HAVE_SIM) && defined(ALAMO_SIM_HAVE_BATTLES)
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/core/ascii.hpp"
#include "alamo/core/galaxy.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/core/json_text.hpp"
#include "alamo/data/game_database.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "alamo/galactic/galactic_rules.hpp"
#include "alamo/game/open_game_data.hpp"
#include "alamo/jobs/jobs.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/object_types.hpp"
#include "alamo/sim/battle_script_sweep.hpp"
#include "alamo/sim/battle_sweep.hpp"
#include "alamo/sim/campaign_battles.hpp"
#include "alamo/sim/battle_recipe.hpp"
#include "alamo/sim/sim_host.hpp"
#include "alamo/terrain/ted.hpp"
#include "alamo/vfs/mod_environment.hpp"
#include "audit_out.hpp"
#include "alamo/vfs/vfs.hpp"
#include "speech_frames.hpp"

#include "sweep_detail.hpp"

namespace alamo_headless::sweep {

using namespace alamo;
namespace fs = std::filesystem;

// Frames per scripted-object phase (idle, combat and death).
constexpr uint32_t kScriptFrames = 30;

// ---- synthetic data: a box space map, two sides and a mix of units and structures. Planted: SWP_Dud_Frigate's only weapon may
// fire at no category of target, so it never fires; SWP_Stalled_Frigate is too slow to leave its spot; the
// unarmed, untargetable SWP_Spawner_Dummy is as slow, but SELF_DESTRUCT is its only ability, so its class skips moving;
// SWP_Misread_Corvette is a plain corvette whose Max_Speed the sweep reads at half (SweepLimits::misread_type);
// SWP_Turbo_Corvette's TURBO (x1.5 SPEED for 2 s, 3 s recharge) is measured, and SWP_Misread_Turbo_Corvette's, the same
// ability, is read with half its bonus and duration (SweepLimits::misread_ability_type); SWP_Carrier's flak reaches only
// the fighters the other carriers launch, which die in one hit and take twice the damage (TAKE_DAMAGE x2);
// SWP_Choosy_Corvette's second gun does not fire at corvettes, so only the plain target makes it fire ----
const char* kTypes = R"(<SWP>
 <Planet Name="SWP_Planet"><Behavior>PLANET</Behavior><Terrain>Temperate</Terrain></Planet>
 <Projectile Name="SWP_Laser_Proj"><Max_Speed>40</Max_Speed><Projectile_Damage>120</Projectile_Damage>
  <Projectile_Max_Flight_Distance>2500</Projectile_Max_Flight_Distance><Damage_Type>Damage_Laser</Damage_Type></Projectile>
 <Projectile Name="SWP_Pellet_Proj"><Variant_Of_Existing_Type>SWP_Laser_Proj</Variant_Of_Existing_Type>
  <Projectile_Damage>1</Projectile_Damage></Projectile>
 <SpaceUnit Name="SWP_Frigate"><Behavior>DUMMY_STARSHIP</Behavior><Victory_Relevant>Yes</Victory_Relevant>
  <Tactical_Health>900</Tactical_Health><Max_Speed>3.0</Max_Speed><Max_Rate_Of_Turn>2.0</Max_Rate_Of_Turn>
  <AI_Combat_Power>1000</AI_Combat_Power><CategoryMask>Frigate</CategoryMask><Targeting_Max_Attack_Distance>1400</Targeting_Max_Attack_Distance>
  <Armor_Type>Armor_Ship</Armor_Type><HardPoints>HP_SWP_Laser_A, HP_SWP_Laser_B</HardPoints>
  <Behavior>SELECTABLE, DAMAGE_TRACKING</Behavior><Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living>
  <SpaceBehavior>STARSHIP_LOCOMOTOR</SpaceBehavior><Custom_Soft_Footprint_Radius>60</Custom_Soft_Footprint_Radius>
 </SpaceUnit>
 <SpaceUnit Name="SWP_Corvette"><Variant_Of_Existing_Type>SWP_Frigate</Variant_Of_Existing_Type>
  <Tactical_Health>400</Tactical_Health><Max_Speed>5.0</Max_Speed><CategoryMask>Corvette</CategoryMask>
  <HardPoints>HP_SWP_Laser_B</HardPoints><Custom_Soft_Footprint_Radius>30</Custom_Soft_Footprint_Radius></SpaceUnit>
 <SpaceUnit Name="SWP_Dud_Frigate"><Variant_Of_Existing_Type>SWP_Frigate</Variant_Of_Existing_Type>
  <HardPoints>HP_SWP_Dud</HardPoints></SpaceUnit>
 <SpaceUnit Name="SWP_Bomber"><Variant_Of_Existing_Type>SWP_Corvette</Variant_Of_Existing_Type>
  <CategoryMask>Bomber</CategoryMask><Tactical_Health>300</Tactical_Health></SpaceUnit>
 <SpaceUnit Name="SWP_Artillery"><Variant_Of_Existing_Type>SWP_Corvette</Variant_Of_Existing_Type>
  <HardPoints>HP_SWP_Artillery</HardPoints></SpaceUnit>
 <GroundUnit Name="SWP_Tank"><Behavior>DUMMY_GROUND_COMPANY, SELECTABLE, DAMAGE_TRACKING</Behavior>
  <LandBehavior>WALK_LOCOMOTOR</LandBehavior><Custom_Soft_Footprint_Radius>6</Custom_Soft_Footprint_Radius>
  <MovementClass>Infantry</MovementClass><Max_Speed>1.5</Max_Speed><Max_Rate_Of_Turn>12</Max_Rate_Of_Turn>
  <Tactical_Health>500</Tactical_Health><CategoryMask>Vehicle</CategoryMask>
  <Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living></GroundUnit>
 <SpaceUnit Name="SWP_Misread_Corvette"><Variant_Of_Existing_Type>SWP_Corvette</Variant_Of_Existing_Type></SpaceUnit>
 <SpaceUnit Name="SWP_Turbo_Corvette"><Variant_Of_Existing_Type>SWP_Corvette</Variant_Of_Existing_Type>
  <Behavior>DUMMY_STARSHIP, SELECTABLE, DAMAGE_TRACKING, ABILITY_COUNTDOWN</Behavior>
  <Unit_Abilities_Data SubObjectList="Yes"><Unit_Ability><Type>TURBO</Type><Expiration_Seconds>2</Expiration_Seconds>
   <Recharge_Seconds>3</Recharge_Seconds><Mod_Multiplier>SPEED_MULTIPLIER, 1.5</Mod_Multiplier></Unit_Ability></Unit_Abilities_Data>
 </SpaceUnit>
 <SpaceUnit Name="SWP_Misread_Turbo_Corvette"><Variant_Of_Existing_Type>SWP_Turbo_Corvette</Variant_Of_Existing_Type></SpaceUnit>
 <SpaceUnit Name="SWP_Dual_Frigate"><Variant_Of_Existing_Type>SWP_Frigate</Variant_Of_Existing_Type>
  <Behavior>DUMMY_STARSHIP, SELECTABLE, DAMAGE_TRACKING, ABILITY_COUNTDOWN</Behavior>
  <Unit_Abilities_Data SubObjectList="Yes">
   <Unit_Ability><Type>TURBO</Type><Expiration_Seconds>2</Expiration_Seconds>
    <Recharge_Seconds>3</Recharge_Seconds><Mod_Multiplier>SPEED_MULTIPLIER, 1.5</Mod_Multiplier></Unit_Ability>
   <Unit_Ability><Type>POWER_TO_WEAPONS</Type><Expiration_Seconds>2</Expiration_Seconds>
    <Recharge_Seconds>3</Recharge_Seconds><Mod_Multiplier>CAUSE_DAMAGE_MULTIPLIER, 1.5</Mod_Multiplier></Unit_Ability>
  </Unit_Abilities_Data>
 </SpaceUnit>
 <SpaceUnit Name="SWP_Stalled_Frigate"><Variant_Of_Existing_Type>SWP_Frigate</Variant_Of_Existing_Type>
  <Max_Speed>0.001</Max_Speed></SpaceUnit>
 <SpaceUnit Name="SWP_Slow_Frigate"><Variant_Of_Existing_Type>SWP_Frigate</Variant_Of_Existing_Type>
  <Max_Speed>2</Max_Speed><HardPoints>HP_SWP_Slow</HardPoints></SpaceUnit>
 <StarBase Name="SWP_Station"><Behavior>DUMMY_STAR_BASE, SELECTABLE, DAMAGE_TRACKING, ABILITY_COUNTDOWN</Behavior>
  <Tactical_Health>2400</Tactical_Health><CategoryMask>Structure</CategoryMask>
  <HardPoints>HP_SWP_Blast</HardPoints><Targeting_Max_Attack_Distance>1400</Targeting_Max_Attack_Distance>
  <Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living>
  <Unit_Abilities_Data SubObjectList="Yes"><Unit_Ability><Type>BLAST</Type><Recharge_Seconds>60</Recharge_Seconds>
   <GUI_Activated_Ability_Name>SWP_Blast</GUI_Activated_Ability_Name></Unit_Ability></Unit_Abilities_Data>
  <Abilities SubObjectList="Yes">
   <Blast_Ability Name="SWP_Blast"><Activation_Style>User_Input</Activation_Style>
    <Charge_Up_Seconds>0.5</Charge_Up_Seconds><Damage_Multiplier>3</Damage_Multiplier></Blast_Ability>
   <Combat_Bonus_Ability Name="SWP_Aura"><Activation_Style>Space_Automatic</Activation_Style>
    <Applicable_Unit_Categories>Structure</Applicable_Unit_Categories>
    <Damage_Bonus_Percentage>0.25</Damage_Bonus_Percentage></Combat_Bonus_Ability>
  </Abilities>
 </StarBase>
 <SpecialStructure Name="SWP_Turret"><Behavior>DUMMY_GROUND_STRUCTURE, SELECTABLE, DAMAGE_TRACKING</Behavior>
  <Tactical_Health>1000</Tactical_Health><CategoryMask>Structure</CategoryMask></SpecialStructure>
 <GroundStructure Name="SWP_Bunker"><Behavior>DUMMY_GROUND_STRUCTURE, SELECTABLE, DAMAGE_TRACKING</Behavior>
  <Tactical_Health>1000</Tactical_Health><CategoryMask>Structure</CategoryMask></GroundStructure>
 <SpaceUnit Name="SWP_Lua_Corvette"><Variant_Of_Existing_Type>SWP_Corvette</Variant_Of_Existing_Type>
  <Lua_Script>SWP_Four_Errors</Lua_Script></SpaceUnit>
 <SpaceUnit Name="SWP_Scripted"><Variant_Of_Existing_Type>SWP_Corvette</Variant_Of_Existing_Type>
  <Lua_Script>SWP_Lifecycle</Lua_Script></SpaceUnit>
 <SpaceUnit Name="SWP_Spawner_Dummy"><Behavior>DUMMY_STARSHIP</Behavior><Victory_Relevant>No</Victory_Relevant>
  <Tactical_Health>100</Tactical_Health><Max_Speed>0.001</Max_Speed><Max_Rate_Of_Turn>2.0</Max_Rate_Of_Turn>
  <CategoryMask>Corvette</CategoryMask><Armor_Type>Armor_Ship</Armor_Type><Is_Valid_Target>No</Is_Valid_Target>
  <Behavior>SELECTABLE</Behavior><SpaceBehavior>STARSHIP_LOCOMOTOR</SpaceBehavior>
  <Custom_Soft_Footprint_Radius>30</Custom_Soft_Footprint_Radius>
  <Unit_Abilities_Data SubObjectList="Yes"><Unit_Ability><Type>SELF_DESTRUCT</Type><Expiration_Seconds>600</Expiration_Seconds>
   <Recharge_Seconds>600</Recharge_Seconds></Unit_Ability></Unit_Abilities_Data>
 </SpaceUnit>
 <SpaceUnit Name="SWP_Ghost_Corvette"><Variant_Of_Existing_Type>SWP_Corvette</Variant_Of_Existing_Type>
  <Collidable_By_Projectile_Living>No</Collidable_By_Projectile_Living></SpaceUnit>
 <SpaceUnit Name="SWP_Choosy_Corvette"><Variant_Of_Existing_Type>SWP_Corvette</Variant_Of_Existing_Type>
  <HardPoints>HP_SWP_Laser_B, HP_SWP_Choosy</HardPoints></SpaceUnit>
 <SpaceUnit Name="SWP_Warded_Corvette"><Variant_Of_Existing_Type>SWP_Corvette</Variant_Of_Existing_Type>
  <Behavior>DUMMY_STARSHIP, SELECTABLE, DAMAGE_TRACKING, ABILITY_COUNTDOWN</Behavior>
  <Unit_Abilities_Data SubObjectList="Yes"><Unit_Ability><Type>INVULNERABILITY</Type><Expiration_Seconds>40</Expiration_Seconds>
   <Recharge_Seconds>60</Recharge_Seconds><Mod_Multiplier>TAKE_DAMAGE_MULTIPLIER, 0.0</Mod_Multiplier></Unit_Ability></Unit_Abilities_Data>
 </SpaceUnit>
 <SpaceUnit Name="SWP_Assignment"><Behavior>DUMMY_STARSHIP</Behavior><Tactical_Health>100</Tactical_Health>
  <Unit_Abilities_Data SubObjectList="Yes"><Unit_Ability><Type>DEFEND</Type><Expiration_Seconds>10</Expiration_Seconds>
   <Recharge_Seconds>10</Recharge_Seconds></Unit_Ability></Unit_Abilities_Data>
 </SpaceUnit>
 <Squadron Name="SWP_Squadron"><Behavior>DUMMY_SPACE_FIGHTER_SQUADRON</Behavior>
  <Squadron_Units>SWP_Corvette, SWP_Corvette</Squadron_Units></Squadron>
 <SpaceUnit Name="SWP_Carrier"><Variant_Of_Existing_Type>SWP_Frigate</Variant_Of_Existing_Type>
  <Tactical_Health>800</Tactical_Health><HardPoints>HP_SWP_Flak, HP_SWP_Bay</HardPoints>
  <SpaceBehavior>STARSHIP_LOCOMOTOR, SPAWN_SQUADRON</SpaceBehavior>
  <Starting_Spawned_Units_Tech_0>SWP_Fighter_Squadron, 1</Starting_Spawned_Units_Tech_0>
  <Reserve_Spawned_Units_Tech_0>SWP_Fighter_Squadron, 4</Reserve_Spawned_Units_Tech_0>
  <Spawned_Squadron_Delay_Seconds>1.0</Spawned_Squadron_Delay_Seconds></SpaceUnit>
 <SpaceUnit Name="SWP_Fighter"><Behavior>DUMMY_STARSHIP</Behavior><Victory_Relevant>Yes</Victory_Relevant>
  <Tactical_Health>100</Tactical_Health><Max_Speed>4.5</Max_Speed><Min_Speed>2.5</Min_Speed><Max_Rate_Of_Turn>3.0</Max_Rate_Of_Turn>
  <Max_Lift>4.0</Max_Lift><Max_Thrust>1.0</Max_Thrust><Strafe_Distance>500</Strafe_Distance><CategoryMask>Fighter</CategoryMask>
  <Armor_Type>Armor_Ship</Armor_Type><Targeting_Max_Attack_Distance>900</Targeting_Max_Attack_Distance>
  <Projectile_Types>SWP_Pellet_Proj</Projectile_Types><Projectile_Fire_Recharge_Seconds>1.0</Projectile_Fire_Recharge_Seconds>
  <Projectile_Fire_Pulse_Count>1</Projectile_Fire_Pulse_Count><Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living>
  <Behavior>SELECTABLE, WEAPON, DAMAGE_TRACKING, ABILITY_COUNTDOWN</Behavior><SpaceBehavior>FIGHTER_LOCOMOTOR</SpaceBehavior>
  <Custom_Soft_Footprint_Radius>10</Custom_Soft_Footprint_Radius>
  <Unit_Abilities_Data SubObjectList="Yes"><Unit_Ability><Type>TURBO</Type><Active_By_Default>Yes</Active_By_Default>
   <Expiration_Seconds>600</Expiration_Seconds><Recharge_Seconds>3</Recharge_Seconds>
   <Mod_Multiplier>TAKE_DAMAGE_MULTIPLIER, 2.0</Mod_Multiplier></Unit_Ability></Unit_Abilities_Data>
 </SpaceUnit>
 <Squadron Name="SWP_Fighter_Squadron"><Squadron_Units>SWP_Fighter, SWP_Fighter, SWP_Fighter</Squadron_Units>
  <Idle_Chase_Range>200.0</Idle_Chase_Range></Squadron>
</SWP>
)";
// #1858: scripted markers for --sweep synthetic --sweep-scripts, the scoring script that sets SWP_MOD_ID and their scripts.
// SWP_Scoring_Reader's top level reads SWP_MOD_ID as TR's ModContentLoader reads MOD_ID and fails if it does not see
// the session's GlobalValues (#1855). SWP_Base_Error's Base_Definitions fails (two types share
// it), SWP_Resume_Error's main thread fails at its first resume, SWP_Clean raises nothing.
const char* kScriptTypes = R"(<SWPScripted>
 <Marker Name="SWP_Scoring_Reader"><Lua_Script>SWP_Scoring_Reader</Lua_Script></Marker>
 <Marker Name="SWP_Base_Error_A"><Lua_Script>SWP_Base_Error</Lua_Script></Marker>
 <Marker Name="SWP_Base_Error_B"><Lua_Script>SWP_Base_Error</Lua_Script></Marker>
 <Marker Name="SWP_Resume_Error"><Lua_Script>SWP_Resume_Error</Lua_Script></Marker>
 <Marker Name="SWP_Clean"><Lua_Script>SWP_Clean</Lua_Script></Marker>
</SWPScripted>
)";
const char* kScripts[][2] = {
    {"Miscellaneous/SWP_Scoring.lua", "function Base_Definitions()\n  GlobalValue.Set(\"SWP_MOD_ID\", \"SWP\")\nend\n"},
    {"GameObject/SWP_Scoring_Reader.lua",
     "local mod_id = GlobalValue.Get(\"SWP_MOD_ID\")\nMOD = string.lower(mod_id)\nfunction Base_Definitions()\n  ServiceRate = 1\nend\n"
     "function main()\nend\n"},
    {"GameObject/SWP_Base_Error.lua", "function Base_Definitions()\n  local t = nil\n  ServiceRate = t.rate\nend\n"},
    {"GameObject/SWP_Resume_Error.lua",
     "function Base_Definitions()\n  ServiceRate = 1\nend\nfunction main()\n  local t = nil\n  return t.first\nend\n"},
    {"GameObject/SWP_Clean.lua", "function Base_Definitions()\n  ServiceRate = 1\nend\nfunction main()\n"
                                 "  Object.Get_AI_Power_Vs_Unit(Object)\nend\n"},
    {"GameObject/SWP_Lifecycle.lua",
     "function Base_Definitions() ServiceRate = 0 end\nfunction main() end\n"
     "function On_Death() error('death handler reached') end\n"},
    {"GameObject/SWP_Four_Errors.lua",
     "function Base_Definitions() ServiceRate = 0 end\nfunction Fail(msg) error(msg) end\n"
     "function main() Create_Thread('Fail', 'a') Create_Thread('Fail', 'b') "
     "Create_Thread('Fail', 'c') Create_Thread('Fail', string.char(233)) end\n"},
};
// #1869 / #1886: the synthetic story XML and Lua live in sweep_story.cpp (write_synthetic_story_files).
const char* kHardpoints = R"(<HardPoints>
 <HardPoint Name="HP_SWP_Laser_A"><Type>HARD_POINT_WEAPON_LASER</Type><Health>150</Health>
  <Is_Targetable>Yes</Is_Targetable><Is_Destroyable>Yes</Is_Destroyable>
  <Fire_Projectile_Type>SWP_Laser_Proj</Fire_Projectile_Type><Fire_Min_Recharge_Seconds>2.0</Fire_Min_Recharge_Seconds>
  <Fire_Max_Recharge_Seconds>3.0</Fire_Max_Recharge_Seconds><Fire_Pulse_Count>2</Fire_Pulse_Count>
  <Fire_Pulse_Delay_Seconds>0.2</Fire_Pulse_Delay_Seconds><Fire_Range_Distance>1400</Fire_Range_Distance>
  <Fire_Cone_Width>360</Fire_Cone_Width><Fire_Cone_Height>180</Fire_Cone_Height></HardPoint>
 <HardPoint Name="HP_SWP_Laser_B"><Type>HARD_POINT_WEAPON_LASER</Type><Health>100</Health>
  <Is_Targetable>Yes</Is_Targetable><Is_Destroyable>Yes</Is_Destroyable>
  <Fire_Projectile_Type>SWP_Laser_Proj</Fire_Projectile_Type><Fire_Min_Recharge_Seconds>2.0</Fire_Min_Recharge_Seconds>
  <Fire_Max_Recharge_Seconds>3.0</Fire_Max_Recharge_Seconds><Fire_Pulse_Count>2</Fire_Pulse_Count>
  <Fire_Pulse_Delay_Seconds>0.2</Fire_Pulse_Delay_Seconds><Fire_Range_Distance>1400</Fire_Range_Distance>
  <Fire_Cone_Width>360</Fire_Cone_Width><Fire_Cone_Height>180</Fire_Cone_Height></HardPoint>
 <HardPoint Name="HP_SWP_Slow"><Type>HARD_POINT_WEAPON_LASER</Type><Health>150</Health>
  <Is_Targetable>Yes</Is_Targetable><Is_Destroyable>Yes</Is_Destroyable>
  <Fire_Projectile_Type>SWP_Pellet_Proj</Fire_Projectile_Type><Fire_Min_Recharge_Seconds>2.0</Fire_Min_Recharge_Seconds>
  <Fire_Max_Recharge_Seconds>2.0</Fire_Max_Recharge_Seconds><Fire_Pulse_Count>2</Fire_Pulse_Count>
  <Fire_Pulse_Delay_Seconds>0.2</Fire_Pulse_Delay_Seconds><Fire_Range_Distance>1400</Fire_Range_Distance>
  <Fire_Cone_Width>360</Fire_Cone_Width><Fire_Cone_Height>180</Fire_Cone_Height></HardPoint>
 <HardPoint Name="HP_SWP_Blast"><Type>HARD_POINT_WEAPON_SPECIAL</Type><Health>150</Health>
  <Is_Targetable>Yes</Is_Targetable><Is_Destroyable>Yes</Is_Destroyable>
  <Fire_Projectile_Type>SWP_Pellet_Proj</Fire_Projectile_Type>
  <Blast_Ability_Fire_Projectile_Type>SWP_Laser_Proj</Blast_Ability_Fire_Projectile_Type>
  <Fire_Min_Recharge_Seconds>0.1</Fire_Min_Recharge_Seconds><Fire_Max_Recharge_Seconds>0.1</Fire_Max_Recharge_Seconds>
  <Fire_Pulse_Count>1</Fire_Pulse_Count><Fire_Pulse_Delay_Seconds>0.2</Fire_Pulse_Delay_Seconds>
  <Fire_Range_Distance>1400</Fire_Range_Distance><Fire_Cone_Width>360</Fire_Cone_Width><Fire_Cone_Height>180</Fire_Cone_Height></HardPoint>
 <HardPoint Name="HP_SWP_Dud"><Type>HARD_POINT_WEAPON_LASER</Type><Health>150</Health>
  <Is_Targetable>Yes</Is_Targetable><Is_Destroyable>Yes</Is_Destroyable>
  <Fire_Projectile_Type>SWP_Laser_Proj</Fire_Projectile_Type><Fire_Min_Recharge_Seconds>2.0</Fire_Min_Recharge_Seconds>
  <Fire_Max_Recharge_Seconds>3.0</Fire_Max_Recharge_Seconds><Fire_Pulse_Count>2</Fire_Pulse_Count>
  <Fire_Pulse_Delay_Seconds>0.2</Fire_Pulse_Delay_Seconds><Fire_Range_Distance>1400</Fire_Range_Distance>
  <Fire_Cone_Width>360</Fire_Cone_Width><Fire_Cone_Height>180</Fire_Cone_Height>
  <Fire_Category_Restrictions>Frigate | Corvette | Fighter | Bomber</Fire_Category_Restrictions></HardPoint>
 <HardPoint Name="HP_SWP_Artillery"><Type>HARD_POINT_WEAPON_LASER</Type><Health>150</Health>
  <Is_Targetable>Yes</Is_Targetable><Is_Destroyable>Yes</Is_Destroyable>
  <Fire_Projectile_Type>SWP_Laser_Proj</Fire_Projectile_Type><Fire_Min_Recharge_Seconds>2.0</Fire_Min_Recharge_Seconds>
  <Fire_Max_Recharge_Seconds>3.0</Fire_Max_Recharge_Seconds><Fire_Pulse_Count>2</Fire_Pulse_Count>
  <Fire_Pulse_Delay_Seconds>0.2</Fire_Pulse_Delay_Seconds><Fire_Range_Distance>1400</Fire_Range_Distance>
  <Fire_Min_Range_Distance>1200</Fire_Min_Range_Distance>
  <Fire_Cone_Width>360</Fire_Cone_Width><Fire_Cone_Height>180</Fire_Cone_Height>
  <Fire_Category_Restrictions>Frigate | Corvette | Fighter</Fire_Category_Restrictions></HardPoint>
 <HardPoint Name="HP_SWP_Choosy"><Type>HARD_POINT_WEAPON_LASER</Type><Health>100</Health>
  <Is_Targetable>Yes</Is_Targetable><Is_Destroyable>Yes</Is_Destroyable>
  <Fire_Projectile_Type>SWP_Laser_Proj</Fire_Projectile_Type><Fire_Min_Recharge_Seconds>2.0</Fire_Min_Recharge_Seconds>
  <Fire_Max_Recharge_Seconds>3.0</Fire_Max_Recharge_Seconds><Fire_Pulse_Count>2</Fire_Pulse_Count>
  <Fire_Pulse_Delay_Seconds>0.2</Fire_Pulse_Delay_Seconds><Fire_Range_Distance>1400</Fire_Range_Distance>
  <Fire_Cone_Width>360</Fire_Cone_Width><Fire_Cone_Height>180</Fire_Cone_Height>
  <Fire_Category_Restrictions>Corvette</Fire_Category_Restrictions></HardPoint>
 <HardPoint Name="HP_SWP_Flak"><Type>HARD_POINT_WEAPON_LASER</Type><Health>100</Health>
  <Is_Targetable>Yes</Is_Targetable><Is_Destroyable>Yes</Is_Destroyable>
  <Fire_Projectile_Type>SWP_Laser_Proj</Fire_Projectile_Type><Fire_Min_Recharge_Seconds>2.0</Fire_Min_Recharge_Seconds>
  <Fire_Max_Recharge_Seconds>3.0</Fire_Max_Recharge_Seconds><Fire_Pulse_Count>2</Fire_Pulse_Count>
  <Fire_Pulse_Delay_Seconds>0.2</Fire_Pulse_Delay_Seconds><Fire_Range_Distance>700</Fire_Range_Distance>
  <Fire_Cone_Width>360</Fire_Cone_Width><Fire_Cone_Height>180</Fire_Cone_Height></HardPoint>
 <HardPoint Name="HP_SWP_Bay"><Type>HARD_POINT_FIGHTER_BAY</Type><Health>200</Health>
  <Fighter_Bay_Flyout_Distance>100</Fighter_Bay_Flyout_Distance></HardPoint>
</HardPoints>
)";
const char* kFactions = R"(<Factions>
 <Faction Name="Sweep_Blue"><Is_Playable>Yes</Is_Playable><Can_Control_Planets>Yes</Can_Control_Planets></Faction>
 <Faction Name="Sweep_Red"><Is_Playable>Yes</Is_Playable><Can_Control_Planets>Yes</Can_Control_Planets></Faction>
 <Faction Name="Neutral"><Is_Neutral>Yes</Is_Neutral></Faction>
</Factions>
)";

void write_file(const fs::path& p, const std::string& s) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << s;
}

void box_map(terrain::MapData& map) {
    map.space.present = true;
    map.playable.present = map.playable.has_outer_box = true;
    for (int i = 0; i < 3; ++i) {
        map.space.playable_min[i] = map.playable.outer_min[i] = -4000.0f;
        map.space.playable_max[i] = map.playable.outer_max[i] = 4000.0f;
    }
}

void flat_land_map(terrain::MapData& map) {
    map = {};
    auto& terrain = map.terrain;
    terrain.present = true;
    terrain.width = terrain.height = 255;
    terrain.heights.assign(static_cast<size_t>(terrain.width) * terrain.height, 0);
    terrain.material.assign(terrain.heights.size(), 0);
}

bool synthetic_files(Data& d, const Args& a) {
    const fs::path root = fs::temp_directory_path() / "alamo_sweep_synthetic";
    std::error_code ec;
    remove_all_long(root, ec);
    const fs::path x = root / "Data/XML";
    write_file(x / "GameObjectFiles.xml", "<GameObjectFiles><File>SWPTypes.xml</File><File>SWPScripted.xml</File></GameObjectFiles>\n");
    std::string types = kTypes;
    if (a.production()) {
        types.insert(types.find("</SWP>"), R"(
 <Planet Name="SWP_Restricted"><Behavior>PLANET</Behavior>
  <Planet_Restricted_Unit_Categories>Frigate</Planet_Restricted_Unit_Categories></Planet>
 <GroundStructure Name="SWP_Factory"><CategoryMask>Frigate</CategoryMask><Behavior>DUMMY_GROUND_STRUCTURE</Behavior><Affiliation>Sweep_Blue</Affiliation>
  <Build_Cost_Credits>70</Build_Cost_Credits><Build_Time_Seconds>2</Build_Time_Seconds>
  <Population_Value>2</Population_Value><Build_Limit_Current_Per_Player>1</Build_Limit_Current_Per_Player>
  <Is_Sellable>Sellable_Always</Is_Sellable></GroundStructure>
 <GroundStructure Name="SWP_Misread_Factory"><Variant_Of_Existing_Type>SWP_Factory</Variant_Of_Existing_Type>
  <Is_Sellable>Sellable_Never</Is_Sellable><Build_Limit_Lifetime_Per_Player>2</Build_Limit_Lifetime_Per_Player></GroundStructure>
 <GroundStructure Name="SWP_Long_Build"><Variant_Of_Existing_Type>SWP_Factory</Variant_Of_Existing_Type>
  <Build_Time_Seconds>7200</Build_Time_Seconds><Build_Limit_Current_Per_Player>200</Build_Limit_Current_Per_Player></GroundStructure>
 <SpaceUnit Name="SWP_Probe_Ship"><Variant_Of_Existing_Type>SWP_Frigate</Variant_Of_Existing_Type>
  <Behavior>DUMMY_STARSHIP</Behavior><Affiliation>Sweep_Blue</Affiliation>
  <Build_Cost_Credits>90</Build_Cost_Credits><Build_Time_Seconds>1</Build_Time_Seconds>
  <Required_Ground_Base_Level>1</Required_Ground_Base_Level><Population_Value>3</Population_Value>
  <Hyperspace>Yes</Hyperspace><Hyperspace_Speed>2</Hyperspace_Speed>
  <Build_Limit_Current_Per_Player>2</Build_Limit_Current_Per_Player>
  <Build_Limit_Lifetime_Per_Player>2</Build_Limit_Lifetime_Per_Player></SpaceUnit>
 <GroundInfantry Name="SWP_No_Dummy"><Affiliation>Sweep_Blue</Affiliation>
  <Build_Cost_Credits>35</Build_Cost_Credits><Build_Time_Seconds>2</Build_Time_Seconds>
  <Required_Ground_Base_Level>1</Required_Ground_Base_Level></GroundInfantry>
 <StarBase Name="SWP_First_Base"><Behavior>DUMMY_STAR_BASE</Behavior><Affiliation>Sweep_Blue</Affiliation>
  <Base_Level>1</Base_Level></StarBase>
 <StarBase Name="SWP_Base_Upgrade"><Variant_Of_Existing_Type>SWP_First_Base</Variant_Of_Existing_Type>
  <Build_Cost_Credits>40</Build_Cost_Credits><Build_Time_Seconds>1</Build_Time_Seconds>
  <Base_Level>2</Base_Level><Required_Star_Base_Level>1</Required_Star_Base_Level></StarBase>
 <SpaceUnit Name="SWP_Lost_Ship"><Variant_Of_Existing_Type>SWP_Probe_Ship</Variant_Of_Existing_Type></SpaceUnit>
)");
    }
    if (a.perception()) {
        for (const char* unit : {"SWP_Frigate", "SWP_Tank"})
            types.insert(types.find("SELECTABLE, DAMAGE_TRACKING", types.find(unit)), "UNIT_AI, ");
        types.insert(types.find("<LandBehavior>"), "<AI_Combat_Power>500</AI_Combat_Power><Has_Land_Evaluator>Yes</Has_Land_Evaluator>");
        types.insert(types.find("<SpaceBehavior>"), "<Has_Space_Evaluator>Yes</Has_Space_Evaluator>");
    }
    if (!a.production() && !d.story) {
        write_file(x / "AI/PerceptualEquations/Sweep.xml", "<Equations><SWP_Constant>3+4</SWP_Constant>"
                   "<SWP_Force>Variable_Target.EnemyForce.SpaceTotalUnnormalized</SWP_Force>"
                   "<SWP_Defender>Variable_Self.IsDefender</SWP_Defender>"
                   "<SWP_Home>Variable_Target.Type.Token == Variable_Self.HomePlanet.Type.Token</SWP_Home>"
                   "<SWP_Region>Variable_Location.EnemyForce</SWP_Region>"
                   "<SWP_Start>Variable_Target.IsFriendlyStartLocation</SWP_Start>"
                   "<SWP_Bomb>Variable_Self.IsBombingRunAvailable</SWP_Bomb>"
                   "<SWP_Goals>Variable_Self.ActiveGoals {Parameter_Category = AIGoalCategoryType[MajorItem]}"
                   " + Variable_Self.BudgetAllocation {Parameter_Category = AIGoalCategoryType[MajorItem]}</SWP_Goals>"
                   "<SWP_Location>Variable_Target.EnemyForce</SWP_Location>"
                   "<SWP_Overflow>1e200*1e200</SWP_Overflow>"
                   "<SWP_Bad_Type>Variable_Target.Type.IsType {Parameter_Type = \"SWP_Absent\"}</SWP_Bad_Type>"
                   "<SWP_Target>Variable_Target.Type.IsType {Parameter_Type = \"SWP_Frigate\"}</SWP_Target>"
                   "<SWP_Bad_Category>Game.ForceUnnormalized {Parameter_Category = GameObjectCategoryType[Missing]}</SWP_Bad_Category>"
                   "<SWP_Unknown>Variable_Self.SWP_Missing</SWP_Unknown><SWP_Divide>5/0</SWP_Divide></Equations>");
    }
    write_file(x / "SWPTypes.xml", types);
    write_file(x / "SWPScripted.xml", kScriptTypes);
    for (const auto& [file, text] : kScripts) write_file(root / "Data/Scripts" / file, text);
    write_synthetic_story_files(root);
    write_file(x / "HardPointDataFiles.xml", "<Hard_Point_Files><File>SWPHardPoints.xml</File></Hard_Point_Files>\n");
    write_file(x / "SWPHardPoints.xml", kHardpoints);
    write_file(x / "FactionFiles.xml", "<FactionFiles><File>SWPFactions.xml</File></FactionFiles>\n");
    write_file(x / "SWPFactions.xml", kFactions);
    write_file(x / "TradeRouteFiles.xml", "<TradeRouteFiles></TradeRouteFiles>\n");
    write_file(x / "GameConstants.xml", "<GameConstants>\n <Damage_Types>Damage_Default, Damage_Laser</Damage_Types>\n"
                                        " <Armor_Types>Armor_Default, Armor_Ship</Armor_Types>\n"
                                        " <Game_Scoring_Script_Name>SWP_Scoring</Game_Scoring_Script_Name>\n</GameConstants>\n");
    d.files = std::make_unique<DirectoryProvider>(path_to_utf8(root));
    box_map(d.map);
    d.map_name = "SWP_Space";
    return true;
}

void add_player(galactic::GalacticSetup& g, uint32_t faction) {
    if (faction == galactic::kNoIndex || std::ranges::any_of(g.players, [faction](const auto& p) { return p.faction == faction; }))
        return;
    galactic::PlayerSetup extra;
    extra.faction = faction;
    g.players.push_back(extra);
}

// 3 planets in a row, no forces: player 0 and 1 are the two sides, then the neutral player.
bool make_galaxy(Data& d, const Args& a, std::string& err) {
    std::vector<uint32_t> sides;
    for (const std::string& n : [&] {
             std::vector<std::string> v;
             std::stringstream ss(a.factions);
             for (std::string t; std::getline(ss, t, ',');)
                 if (!t.empty()) v.push_back(t);
             return v;
         }()) {
        const uint32_t f = d.rules.find_faction(n);
        if (f == galactic::kNoIndex) {
            err = "faction " + n + " unknown";
            return false;
        }
        sides.push_back(f);
    }
    for (uint32_t f = 0; f < d.rules.factions.size() && sides.size() < 2 && a.factions.empty(); ++f)
        if (!d.rules.factions[f].is_neutral && d.rules.factions[f].is_playable) sides.push_back(f);
    uint32_t planet = galactic::kNoIndex;
    for (uint32_t t = 0; t < d.rules.types.size() && planet == galactic::kNoIndex; ++t)
        if (d.rules.types[t].kind == galactic::UnitKind::Planet) planet = t;
    if (sides.size() != 2 || planet == galactic::kNoIndex) {
        err = sides.size() != 2 ? "two playable factions needed (--factions A,B)" : "the data has no planet type";
        return false;
    }
    galactic::GalacticSetup& g = d.setup;
    GalaxyMap& m = g.map;
    m.campaign_name = "Sweep";
    for (uint32_t i = 0; i < 3; ++i) {
        m.planets.add("SWP_P" + std::to_string(i));
        m.planets.position[i] = {static_cast<float>(i) * 60.0f, 0.0f, 0.0f};
        m.planets.flags[i] = static_cast<uint32_t>(kPlanetHasPlanetBehavior);
    }
    for (uint32_t i = 0; i + 1 < 3; ++i) {
        const uint32_t r = m.routes.add("R" + std::to_string(i));
        m.routes.point_a[r] = i;
        m.routes.point_b[r] = i + 1;
        m.routes.hs_speed_factor[r] = 5.0f;
    }
    g.planet_type = {planet, planet, planet};
    for (const uint32_t f : sides) {
        galactic::PlayerSetup p;
        p.faction = f;
        p.human = g.players.empty();  // the side the sweep gives its orders for is a person's: the AI's abilities run themselves
        g.players.push_back(p);
    }
    galactic::PlayerSetup n;
    n.faction = d.rules.neutral_faction();
    g.players.push_back(n);
    // Land scripts use the non-participating multiplayer players for native objects.
    if (a.kind == "land")
        for (const auto faction : d.rules.multiplayer_extra_factions())
            add_player(g, faction);
    return true;
}

bool load(Data& d, const Args& a, std::string& err, bool& skipped) {
    d.synthetic = a.kind == "synthetic" || a.kind.ends_with("-synthetic");
    d.story = a.kind == "story" || a.kind == "story-synthetic";
    d.land = a.kind == "land" || a.flat_arena;
    if (d.synthetic) synthetic_files(d, a);
    else {
        const std::string root = game::game_data_root(a.game_dir);
        std::error_code ec;
        if (root.empty() || !fs::is_directory(path_from_utf8(root) / "Data", ec)) {
            skipped = true;
            return false;
        }
        game::OpenedGameData opened = alamo_headless::open_audit_data(root, a.game_args);
        if (!opened.ok()) {
            err = opened.error;
            return false;
        }
        d.vfs = &opened.env->vfs();
        d.files = std::move(opened.env);
    }
    std::vector<std::string> diag;
    if (!sim::load_session_data(*d.files, {&d.db, &d.raw, &d.types, &d.rules, &d.crules, &d.catalog}, sim::session_data_stage(&diag)).ok()) {
        err = "game data not loaded" + (diag.empty() ? std::string() : ": " + diag.front());
        return false;
    }
    if (a.production() || a.perception()) {
        if (a.perception() && !d.synthetic) box_map(d.map);
        return make_galaxy(d, a, err);
    }
    if (d.story) return !d.synthetic || make_galaxy(d, a, err);  // a story sweep starts its own galaxies and tactical arenas
    if (a.flat_arena) {
        d.map_name = "SWP_Flat_Land";
        flat_land_map(d.map);
    } else if (!d.synthetic) {
        d.map_name = !a.map.empty() ? a.map : d.land ? "_MP_LAND_UTAPAU" : "_MP_SPACE_KUAT";
        std::string map_err;
        if (!terrain::load_map(*d.files, d.map_name, d.map, &map_err) || d.map.is_space() == d.land) {
            err = "map " + d.map_name + " not loaded as a " + std::string(d.land ? "land" : "space") + " map " + map_err;
            return false;
        }
    }
    return make_galaxy(d, a, err);
}

// A --sweep-types pattern (case-insensitive): NAME, PREFIX*, *SUFFIX or *INFIX*.
bool pattern_matches(std::string_view p, std::string_view name) {
    const bool head = !p.empty() && p.front() == '*';
    if (head) p.remove_prefix(1);
    const bool tail = !p.empty() && p.back() == '*';
    if (tail) p.remove_suffix(1);
    if (head && tail) return ascii_icontains(name, p);
    if (head) return ascii_iends_with(name, p);
    if (tail) return ascii_istarts_with(name, p);
    return ascii_iequals(name, p);
}

// GroundStructure also contains orbital structures in the galactic rules.
bool unit_fits(const Data& d, uint32_t t) {
    const galactic::UnitKind k = d.rules.types[t].kind;
    if (k == galactic::UnitKind::GroundStructure) return d.land != galactic::is_orbital_structure_type(d.rules.types[t]);
    return d.land ? k == galactic::UnitKind::GroundUnit
                  : k == galactic::UnitKind::SpaceUnit || k == galactic::UnitKind::Squadron || k == galactic::UnitKind::StarBase;
}

// #1858: the Lua_Script of type `t` ("" none), as the object-script host trims it (".lua" optional).
std::string script_of(const Data& d, uint32_t t) {
    std::string_view n = ascii_trim(d.types.get(t, objects::tags::Lua_Script));
    if (n.size() > 4 && ascii_iends_with(n, ".lua")) n.remove_suffix(4);
    return std::string(n);
}

// Some scenario scripts run on a skirmish map in the sweep. Supply only their missing map anchors.
// [name-ok-begin: marker names and Lua entry points required by the demo and instant-action scenarios]
std::vector<uint32_t> script_markers(const Data& d, std::string_view script) {
    std::vector<uint32_t> markers;
    if (ascii_iequals(script, "Demo_Attract_Controller")) {
        for (const char* name : {"STORY_TRIGGER_ZONE_00", "STORY_TRIGGER_ZONE_01", "STORY_TRIGGER_ZONE_02"}) {
            const auto type = d.rules.find_type(name);
            if (type != galactic::kNoIndex) markers.insert(markers.end(), 3, type);
        }
    } else if (ascii_istarts_with(script, "Add_InstantActionUnit_")) {
        for (uint32_t type = 0; type < d.rules.types.size(); ++type)
            if (ascii_istarts_with(d.rules.types[type].name, "InstantAction_Marker_")) markers.push_back(type);
    }
    return markers;
}
// [name-ok-end]

// Scripted props, markers and upgrades can also be spawned. A type without a mode-specific behaviour fits both.
bool script_fits(const Data& d, uint32_t t) {
    if (script_of(d, t).empty()) return false;
    if (d.rules.types[t].kind == galactic::UnitKind::Planet) return true;
    if (d.rules.types[t].kind != galactic::UnitKind::Other) return unit_fits(d, t);
    const bool land_behavior = !d.types.get(t, objects::tags::LandBehavior).empty();
    const bool space_behavior = !d.types.get(t, objects::tags::SpaceBehavior).empty();
    return land_behavior == space_behavior || d.land == land_behavior;
}

// The units a company or squadron type fields; empty for a single unit.
std::vector<objects::TypeIndex> group_members(const Data& d, uint32_t t) {
    std::vector<objects::TypeIndex> out;
    for (const objects::ListTag* tag : {&objects::tags::Company_Units, &objects::tags::Squadron_Units})
        for (const objects::TypeIndex m : d.types.get_type_refs(t, *tag))
            if (m != objects::kNone) out.push_back(m);
    return out;
}
bool is_group(const Data& d, uint32_t t) { return !group_members(d, t).empty(); }

// Keep the toughest plain group for each target category mask. A company can have different
// masks on its members: the battle picks the first live member with the requested mask.
std::vector<sim::SweepTarget> plain_targets(const Data& d, bool scripts) {
    std::map<uint64_t, sim::SweepTarget> best;
    for (uint32_t t = 0; t < d.rules.types.size() && t < d.types.size(); ++t) {
        if (!unit_fits(d, t)) continue;
        std::vector<objects::TypeIndex> units = group_members(d, t);
        const bool group = !units.empty();
        units.push_back(t);
        const auto plain = [&](objects::TypeIndex u) {
            return (!scripts || script_of(d, u).empty()) && !d.types.get(u, objects::tags::Is_Named_Hero) &&
                   d.types.sub_objects(u, objects::tags::Unit_Abilities_Data).empty() &&
                   d.types.sub_objects(u, objects::tags::Abilities).empty();
        };
        if (!std::all_of(units.begin(), units.end(), plain)) continue;
        if (group) units.pop_back();
        const auto solid = [&](objects::TypeIndex u) {
            return d.types.get(u, objects::tags::Collidable_By_Projectile_Living) && d.types.get(u, objects::tags::Is_Valid_Target) &&
                   !d.types.get(u, objects::tags::Immune_To_Damage) &&
                   !d.types.get(u, d.land ? objects::tags::LandBehavior : objects::tags::SpaceBehavior).empty();
        };
        if (!std::all_of(units.begin(), units.end(), solid)) continue;
        for (const auto u : units) {
            const float h = d.types.columns().tactical_health[u];
            const uint64_t mask = d.types.get(u, objects::tags::CategoryMask);
            if (h > best[mask].health) best[mask] = {t, group, mask, h};
        }
    }
    std::vector<sim::SweepTarget> out;
    for (const auto& [mask, target] : best)
        if (target.health > 0.0f) out.push_back(target);
    std::stable_sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.health > b.health; });
    return out;
}

// The types of the sweep (the scripted types with --sweep-scripts), in type order: {type, company}. A --sweep-types
// pattern that names none of them is an error (`err`), not an empty sweep; --sweep-limit applies after the patterns.
std::vector<std::pair<uint32_t, bool>> sweep_types(const Data& d, const Args& a, std::string& err) {
    std::vector<std::pair<uint32_t, bool>> out;
    std::vector<uint8_t> matched(a.types.size(), 0);
    for (uint32_t t = 0; t < d.rules.types.size() && t < d.types.size(); ++t) {
        if (!(a.scripts ? script_fits(d, t) : unit_fits(d, t))) continue;
        const galactic::TypeInfo& ti = d.rules.types[t];
        bool wanted = a.types.empty();
        for (size_t i = 0; i < a.types.size(); ++i)
            if (pattern_matches(a.types[i], ti.name)) {
                matched[i] = 1;
                wanted = true;
            }
        if (wanted && (!a.limit || out.size() < a.limit)) out.emplace_back(t, is_group(d, t));
    }
    for (size_t i = 0; i < a.types.size(); ++i)
        if (!matched[i]) {
            err = "--sweep-types " + a.types[i] + " names no " + (a.scripts ? "scripted " : "") + (d.land ? "land" : "space") + " type";
            break;
        }
    return out;
}

bool Session::start(Data& d, jobs::JobSystem& js, const Args& a, std::string& err, const terrain::MapData* arena) {
    battles.reset();
    host.reset();
    sim::SessionOptions so;
    so.config.seed = a.seed;
    so.config.players = d.setup.players.size() <= 4 ? 4 : sim::session_players(d.setup.players.size());
    so.config.object_scripts = true;  // object scripts' Lua errors are counted per group
    so.object_script_files = d.files.get();
    if (const auto scoring = d.db.constants().get("Game_Scoring_Script_Name")) {  // the mod's GlobalValues (MOD_ID ...)
        so.scoring_files = d.files.get();
        so.scoring_script = std::string(*scoring);
    }
    sim::sweep_battle(so, arena ? *arena : d.map);
    sim::SessionHooks hooks;
    hooks.battle_options = [&d](sim::SimHost&, galactic::GalacticSim&, sim::CampaignBattleOptions& b) {
        sim::load_battle_data(b, *d.files, d.rules, d.db.constants(), nullptr, headless::clash_speech_frames(*d.files));
        return true;
    };
    sim::SessionParts parts;
    parts.host = &host;
    parts.battles = &battles;
    sim::SessionInputs in;
    in.types = &d.types;
    in.js = &js;
    in.rules = &d.rules;
    in.setup = &d.setup;
    in.crules = &d.crules;
    in.catalog = d.catalog.get();
    in.files = d.files.get();
    std::vector<std::string> diag;
    if (!sim::assemble_session(parts, in, so, hooks, &diag).ok()) {
        err = "session not assembled" + (diag.empty() ? std::string() : ": " + diag.front());
        return false;
    }
    galactic::BattleRequest r;
    r.info.kind = d.land ? galactic::ConflictKind::Land : galactic::ConflictKind::Space;
    r.info.planet = 1;
    r.info.defender = 0;
    r.info.attacker = 1;
    r.info.map = r.map = d.map_name;
    if (!battles->start_map_battle(std::move(r))) {
        err = "map battle on " + d.map_name + " not started";
        return false;
    }
    for (int i = 0; i < 10 && !battles->battle(); ++i) host->tick_once();
    if (!battles->battle() || !sim::sweep_prepare_battle(*host, *battles)) {
        err = "map battle on " + d.map_name + " did not start";
        return false;
    }
    if (!a.perception() && !d.story) enable_script_perception(d, *this);
    return true;
}

std::string json_string(std::string_view s) {
    std::string o;
    json_text::json_str(o, s);
    return o;
}

std::string json_strings(const std::vector<std::string>& v) {
    std::string o = "[";
    for (size_t i = 0; i < v.size(); ++i) o += (i ? ", " : "") + json_string(v[i]);
    return o + "]";
}

// One type's entry of the alamo.sweep document, on one line.
std::string json_number(double v) {
    char buf[48];
    std::snprintf(buf, sizeof buf, "%.3f", v);
    return buf;
}

// A measured value: null when it was not measured.
std::string measure_json(const sim::SweepMeasure& m) {
    if (m.measured < 0.0) return "null";
    return "{\"measured\": " + json_number(m.measured) + ", \"expected\": " + json_number(m.expected) +
           (m.least < 0.0 ? std::string() : ", \"least\": " + json_number(m.least)) + "}";
}

std::string result_json(const sim::SweepResult& r) {
    std::string o = "{\"type\": " + json_string(r.type) + ", \"classes\": " + json_strings(r.classes) + ", \"skipped\": " +
                    json_strings(r.skipped) + ", \"fielded\": " + std::to_string(r.fielded) + ", \"moved\": " +
                    (r.moved < 0 ? "null" : r.moved ? "true" : "false") + ", \"stuck\": " + (r.stuck ? "true" : "false") + ", \"speed\": " +
                    measure_json(r.speed) + ", \"weapons\": [";
    for (size_t i = 0; i < r.weapons.size(); ++i)
        o += (i ? ", " : "") + std::string("{\"type\": ") + json_string(r.weapons[i].type) + ", \"weapon\": " + json_string(r.weapons[i].weapon) +
             ", \"shots\": " + std::to_string(r.weapons[i].shots) + ", \"silence_reason\": " + json_string(r.weapons[i].silence_reason) +
             ", \"shot_damage\": " + measure_json(r.weapons[i].damage) +
             ", \"interval\": " + measure_json(r.weapons[i].interval) +
             ", \"sustained_interval\": " + measure_json(r.weapons[i].sustained_interval) +
             ", \"range\": " + measure_json(r.weapons[i].range) + "}";
    o += "], \"abilities\": [";
    for (size_t i = 0; i < r.abilities.size(); ++i) {
        const sim::SweepAbility& a = r.abilities[i];
        o += (i ? ", " : "") + std::string("{\"ability\": ") + json_string(a.ability) + ", \"used\": " + (a.used ? "true" : "false") +
             ", \"reject_reason\": " + json_string(a.reject_reason) +
             (a.nebula_blocked ? ", \"nebula_blocked\": true" : "") +
             ", \"duration\": " + measure_json(a.duration) + ", \"recharge\": " + measure_json(a.recharge) + ", \"stats\": [";
        for (size_t k = 0; k < a.stats.size(); ++k)
            o += (k ? ", " : "") + std::string("{\"stat\": ") + json_string(a.stats[k].stat) + ", \"change\": " + measure_json(a.stats[k].change) + "}";
        o += "]}";
    }
    char dmg[48];
    std::snprintf(dmg, sizeof dmg, "%.1f", r.damage);
    o += std::string("], \"damage\": ") + dmg + ", \"plain_target\": " + json_string(r.plain_target) + ", \"survivors\": " + std::to_string(r.survivors) + ", \"non_finite\": " +
         (r.non_finite ? "true" : "false") + ", \"lua_errors\": " + std::to_string(r.lua_errors) + ", \"lua_texts\": " +
         json_strings(r.lua_texts);
    return o + ", \"error\": " + json_string(r.error) + ", \"failed\": " + json_strings(r.failed) + "}";
}

std::string crash_json(const std::string& type) {
    sim::SweepResult r;
    r.type = type;
    r.error = "the process ended while the group was fielded";
    r.failed = {"crash"};
    return result_json(r);
}

// #1858: one scripted type's entry of the document's `scripts`, on one line.
std::string script_json(const sim::ScriptSweepResult& r) {
    return "{\"type\": " + json_string(r.type) + ", \"script\": " + json_string(r.script) + ", \"created\": " +
           (r.created ? "true" : "false") + ", \"attached\": " + (r.attached ? "true" : "false") +
           ", \"combat\": " + (r.combat ? "true" : "false") + ", \"damaged\": " + (r.damaged ? "true" : "false") +
           ", \"killed\": " + (r.killed ? "true" : "false") + ", \"on_death\": " + (r.on_death ? "true" : "false") + ", \"errors\": " +
           json_strings(r.errors) + ", \"error\": " + json_string(r.error) + ", \"failed\": " + json_strings(r.failed) + "}";
}

std::string sweep_inputs(const Args& a, const std::string& run_name) {
    std::string provenance = audit_provenance().json_fields();
    std::erase(provenance, '\n');  // one journal line
    return "{\"run\": " + json_string(run_name) + ", \"factions\": " + json_string(a.factions) + ", \"seed\": " + std::to_string(a.seed) +
           ", \"group\": " + std::to_string(a.group) + provenance + "}";
}

int strategy_sweep(Data& d, const Args& a, const AuditOut& coverage) {
    std::vector<std::string> entries;
    if (a.perception()) {
        std::string err;
        if (!perception_probes(d, a, entries, err)) {
            std::fprintf(stderr, "sweep perception: %s\n", err.c_str());
            return 2;
        }
    } else {
        for (auto& f : d.rules.factions) f.base_population_capacity = 1000000;  // limit: probe headroom
        for (auto& t : d.rules.types)
            if (t.kind == galactic::UnitKind::Planet) t.retains_residual_influence = true;
        for (uint32_t i = 0; i < d.rules.types.size() && (!a.limit || entries.size() < a.limit); ++i) {
            const auto& t = d.rules.types[i];
            if (t.cinematic_only || t.build_cost < 1 || t.build_time_seconds < 0 || t.affiliation.empty() ||
                t.dummy == galactic::kDummyGroundBase || t.company_member || t.squadron_member || t.transport_behavior) continue;
            if (t.required_ground_base || t.required_star_base || galactic::is_ground_structure_type(t) ||
                (galactic::is_star_base_type(t) && t.base_level == 1))
                entries.push_back(production_probe(d, a, i));
        }
    }
    std::printf("sweep %s: %zu probes\n", a.kind.c_str(), entries.size());
    if (a.out.empty()) return 0;
    std::ofstream out(path_from_host_string(a.out), std::ios::binary);
    out << "{\"schema\": \"alamo.sweep\", \"version\": " << kSweepVersion << ", \"kind\": " << json_string(a.kind) << coverage.sweep_fields()
        << ", \"run\": " << json_string("sweep " + a.kind) << ", \"types\": [";
    for (size_t i = 0; i < entries.size(); ++i) out << (i ? ",\n" : "\n") << entries[i];
    out << "], \"scripts\": [], \"campaigns\": [], \"events\": []}\n";
    return out.flush() ? 0 : 2;
}

// Keep the original battle and all its measurements. Only an observed use in the
// empty arena can clear the corresponding failure on the map.
static void retry_nebula_abilities(Data& d, jobs::JobSystem& js, const Args& a, uint32_t type, bool company,
                                   const sim::SweepLimits& lim, sim::SweepResult& result) {
    const auto blocked = [](const sim::SweepAbility& ability) { return ability.nebula_blocked && !ability.used; };
    if (std::none_of(result.abilities.begin(), result.abilities.end(), blocked)) return;

    terrain::MapData arena;
    box_map(arena);
    Session retry;
    std::string error;
    if (!retry.start(d, js, a, error, &arena)) {
        std::fprintf(stderr, "sweep %s: clear arena failed: %s\n", d.rules.types[type].name.c_str(), error.c_str());
        return;
    }
    const auto control = sim::sweep_group(*retry.host, *retry.battles, type, company, type, company, lim);
    if (!control.error.empty()) {
        std::fprintf(stderr, "sweep %s: clear arena failed: %s\n", d.rules.types[type].name.c_str(), control.error.c_str());
        return;
    }
    for (auto& ability : result.abilities) {
        if (!blocked(ability)) continue;
        const auto used = [&](const sim::SweepAbility& other) { return other.ability == ability.ability && other.used; };
        if (std::none_of(control.abilities.begin(), control.abilities.end(), used)) continue;
        ability.used = true;
        ability.reject_reason.clear();
        std::erase(result.failed, ability.failure_key());
    }
}

int run(const Args& a) {
    alamo_headless::AuditOut coverage("sweep " + a.kind, !a.out.empty());
    auto data = std::make_unique<Data>();
    Data& d = *data;
    std::string err;
    bool skipped = false;
    if (!load(d, a, err, skipped)) {
        if (skipped) {
            std::printf("sweep %s: ALAMO_FOC_DATA / --game not set: skipped\n", a.kind.c_str());
            return 0;
        }
        std::fprintf(stderr, "sweep %s: %s\n", a.kind.c_str(), err.c_str());
        return 2;
    }
    if (a.production() || a.perception()) return strategy_sweep(d, a, coverage);
    if (d.story) {
        const int rc = story_sweep(d, a, coverage, err);
        if (!err.empty()) std::fprintf(stderr, "%s\n", err.c_str());
        return rc;
    }
    const std::vector<std::pair<uint32_t, bool>> types = sweep_types(d, a, err);
    if (!err.empty()) {
        std::fprintf(stderr, "sweep %s: %s\n", a.kind.c_str(), err.c_str());
        return 2;
    }
    Progress progress;
    progress.crash = crash_json;
    if (a.scripts)
        progress.crash = [&d](const std::string& type) {
            sim::ScriptSweepResult r;
            r.type = type;
            if (const uint32_t t = d.rules.find_type(type); t != galactic::kNoIndex) r.script = script_of(d, t);
            r.error = "the process ended while the object was fielded";
            r.failed = {"crash"};
            return script_json(r);
        };
    const std::string run_name = "sweep " + a.kind + (a.scripts ? " scripts " : " ") + d.map_name;
    const std::string inputs = sweep_inputs(a, run_name);
    const std::string progress_path = a.out.empty() ? std::string() : a.out + ".progress";
    if (!progress_path.empty()) {
        if (a.resume) progress.read(progress_path);
        progress.out.open(path_from_host_string(progress_path), a.resume ? std::ios::binary | std::ios::app : std::ios::binary | std::ios::trunc);
        for (const auto& [type, entry] : progress.done)  // a crash found by this resume is recorded once
            if (progress.crashed(type)) progress.note("done\t" + type + "\t" + entry);
    }
    // #1865 --audit-out: what this process's groups ran, as the alamo.run_coverage document (written when it goes)
    coverage.set_run_name(run_name);
    if (progress.any_result()) coverage.exclude_recorded();  // loading the data is in the earlier run's document
    jobs::JobSystem js(jobs::JobSystemConfig{a.workers});
    sim::SweepLimits lim;
    lim.group = a.group;
    lim.plain_targets = plain_targets(d, a.scripts);
    if (d.synthetic) {  // the planted misreads (SweepLimits::misread_type): the sweep reads their data at half
        lim.misread_type = "SWP_Misread_Corvette";
        lim.slow_type = "SWP_Slow_Frigate";
        lim.misread_ability_type = "SWP_Misread_Turbo_Corvette";
        lim.misread_scale = 0.5f;
    }
    std::vector<std::string> names;
    for (const auto& [type, company] : types) names.push_back(d.rules.types[type].name);

    // Scenario scripts look up factions beyond the two combatants. Keep those slots out of ordinary batches.
    std::vector<std::vector<uint32_t>> anchors(types.size());
    if (a.scripts)
        for (size_t i = 0; i < types.size(); ++i) anchors[i] = script_markers(d, script_of(d, types[i].first));
    const auto players = d.setup.players;
    Session session;
    struct Outcome {
        std::string entry, error;
        std::vector<std::string> failed;
    };
    const auto field = [&](size_t i) {
        const auto [type, company] = types[i];
        if (ascii_iequals(names[i], a.exit_at)) std::_Exit(70);  // --sweep-exit-at: as a crash while the group is fielded
        if (a.scripts) {
            const auto target = lim.plain_targets.empty() ? sim::SweepTarget{objects::kNone} : lim.plain_targets.front();
            sim::ScriptSweepResult r = sim::sweep_script(*session.host, *session.battles, type, company, kScriptFrames, target, anchors[i]);
            r.type = names[i];
            r.script = script_of(d, type);
            return Outcome{script_json(r), r.error, r.failed};
        }
        sim::SweepResult r = sim::sweep_group(*session.host, *session.battles, type, company, type, company, lim);
        if (!d.land && r.error.empty()) retry_nebula_abilities(d, js, a, type, company, lim, r);
        if (auto* rec = alamo::coverage::recorder())
            for (const auto& invariant : r.skipped) rec->count(alamo::coverage::Table::InvariantSkips, names[i], invariant);
        r.type = names[i];
        return Outcome{result_json(r), r.error, r.failed};
    };
    const auto start_battle = [&](size_t i) {
        d.setup.players = players;
        if (!anchors[i].empty())
            for (uint32_t f = 0; f < d.rules.factions.size(); ++f) add_player(d.setup, f);
        if (!session.start(d, js, a, err)) {
            std::fprintf(stderr, "sweep %s: %s\n", a.kind.c_str(), err.c_str());
            return false;
        }
        progress.note("battle\t" + inputs);
        return true;
    };
    // Fields the `n` recorded groups before `i` again. False when one of them gives another result than the journal has.
    const auto replay = [&](size_t i, size_t n) {
        for (size_t k = i - n; k < i; ++k) {
            progress.note("replay\t" + names[k]);
            if (field(k).entry != progress.done.at(names[k]) || !session.battles->battle()) {
                std::printf("sweep %s: %s gave another result when its battle was restored\n", a.kind.c_str(), names[k].c_str());
                return false;
            }
        }
        return true;
    };

    std::vector<std::string> entries;
    size_t failed = 0;
    Restarts restarts;
    size_t due = 0;           // where the battle of a continuous sweep that fields group i starts
    bool due_ended = false;   // that battle ended with the group before i
    size_t fielded_from = 0;  // where this process's battle starts
    bool live = false;        // it can field group i next
    const auto restarted = [&](size_t i, size_t from) {
        const bool crash = from > due && progress.crashed(names[from - 1]);
        restarts.add(crash ? "crash" : "restart", names[from], crash ? names[from - 1] : "", names[i]);
    };
    for (size_t i = 0; i < types.size(); ++i) {
        const std::string& name = names[i];
        // a fresh battle every --sweep-batch groups: a long one slows down
        if (due_ended || i - due >= a.batch || anchors[i].empty() != anchors[due].empty()) due = i;
        if (const auto it = progress.done.find(name); it != progress.done.end()) {
            entries.push_back(it->second);
            failed += it->second.find("\"failed\": []") == std::string::npos;
            const Progress::Battle* battle = progress.battle_of(name);
            const size_t n = progress.run_up_to(names, i);
            if (!battle) restarts.add("unrecorded", "", "", name);
            else if (battle->inputs != inputs) restarts.add("inputs", "", "", name);
            else if (!n) restarts.add("restart", battle->types.front(), "", name);
            else if (i + 1 - n != due) restarted(i, i + 1 - n);
            due_ended = progress.ended_battle(name);
            live = false;
            continue;
        }
        if (due == i || !live) {
            const size_t n = due == i ? 0 : progress.replayable(names, i - 1, inputs);
            if (!start_battle(i)) return 2;
            fielded_from = i - n;
            if (n) {
                const bool restored = replay(i, n);
                coverage.exclude_recorded();
                if (!restored) {
                    if (!start_battle(i)) return 2;
                    fielded_from = i;
                }
            }
        }
        progress.note("begin\t" + name);
        const Outcome result = field(i);
        live = result.error.empty() && session.battles->battle();
        due_ended = !live;
        if (!live) progress.note("over\t" + name);
        if (!coverage.checkpoint()) {
            progress.note("stop\t" + name);
            return 2;
        }
        progress.note("done\t" + name + "\t" + result.entry);
        entries.push_back(result.entry);
        failed += !result.failed.empty();
        if (fielded_from != due) restarted(i, fielded_from);
        if (!a.quiet) {
            std::string f;
            for (const std::string& s : result.failed) f += (f.empty() ? "" : ", ") + s;
            std::printf("  %s: %s\n", name.c_str(), f.empty() ? "ok" : ("FAILED " + f).c_str());
        }
    }
    std::printf("sweep %s%s on %s: %zu types, %zu with failed invariants\n", a.kind.c_str(), a.scripts ? " scripts" : "",
                d.map_name.c_str(), entries.size(), failed);
    if (const size_t n = restarts.affected())
        std::printf("sweep %s: %zu results are not comparable with a continuous run (restarts)\n", a.kind.c_str(), n);
    if (a.out.empty()) return 0;
    const auto list = [&](bool mine) {
        std::string o = "[";
        for (size_t i = 0; mine && i < entries.size(); ++i) o += (i ? ",\n    " : "\n    ") + entries[i];
        return o + (mine && !entries.empty() ? "\n  ]" : "]");
    };
    const std::string doc = "{\n  \"schema\": \"alamo.sweep\",\n  \"version\": " + std::string(kSweepVersion) + ",\n  \"run\": " +
                            json_string(run_name) + ",\n  \"kind\": " +
                            json_string(a.kind) + coverage.sweep_fields() + ",\n  \"map\": " + json_string(d.map_name) +
                            ",\n  \"batch\": " + std::to_string(a.batch) + ",\n  \"restarts\": " + restarts.json() +
                            ",\n  \"types\": " + list(!a.scripts) + ",\n  \"scripts\": " + list(a.scripts) +
                            ",\n  \"campaigns\": [],\n  \"events\": []\n}\n";
    std::ofstream out(path_from_host_string(a.out), std::ios::binary);
    out << doc;
    if (!out.flush()) {
        std::fprintf(stderr, "--sweep-out: cannot write %s\n", a.out.c_str());
        return 2;
    }
    progress.out.close();
    std::error_code ec;
    fs::remove(path_from_host_string(progress_path), ec);
    std::printf("wrote %s\n", a.out.c_str());
    return 0;
}

}  // namespace alamo_headless::sweep

int sweep_main(int argc, char** argv) {
    using namespace alamo_headless::sweep;
    Args a;
    for (int i = 1; i < argc; ++i) {
        const std::string s = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : std::string(); };
        if (s == "--sweep") a.kind = next();
        else if (s == "--game") a.game_dir = next();
        else if (s == "--map") a.map = next();
        else if (s == "--factions") a.factions = next();
        else if (s == "--workers") a.workers = std::atoi(next().c_str());
        else if (s == "--seed") a.seed = static_cast<uint32_t>(std::strtoul(next().c_str(), nullptr, 10));
        else if (s == "--sweep-out") a.out = next();
        else if (s == "--sweep-limit") a.limit = static_cast<uint32_t>(std::strtoul(next().c_str(), nullptr, 10));
        else if (s == "--sweep-group") a.group = std::max<uint32_t>(1, static_cast<uint32_t>(std::strtoul(next().c_str(), nullptr, 10)));
        else if (s == "--sweep-batch") a.batch = std::max<uint32_t>(1, static_cast<uint32_t>(std::strtoul(next().c_str(), nullptr, 10)));
        else if (s == "--sweep-exit-at") a.exit_at = next();
        else if (s == "--sweep-resume") a.resume = true;
        else if (s == "--sweep-scripts") a.scripts = true;
        else if (s == "--flat-arena") a.flat_arena = true;
        else if (s == "--audit-out") alamo_headless::audit_out_path() = next();
        else if (s == "--quiet") a.quiet = true;
        else if (s == "--sweep-types") {
            std::stringstream ss(next());
            for (std::string t; std::getline(ss, t, ',');)
                if (!t.empty()) a.types.push_back(t);
        } else if (s.find('=') != std::string::npos) a.game_args.push_back(s);  // MODPATH= / STEAMMOD= / FALLBACKPATH=
        else {
            std::fprintf(stderr, "--sweep: unknown argument %s (sweep_run.hpp)\n", s.c_str());
            return 2;
        }
    }
    if (a.kind != "space" && a.kind != "land" && a.kind != "synthetic" && a.kind != "story" && a.kind != "story-synthetic" &&
        !a.production() && !a.perception()) {
        std::fprintf(stderr, "--sweep space|land|synthetic|story|story-synthetic|galactic|galactic-synthetic|perception|perception-synthetic (sweep_run.hpp)\n");
        return 2;
    }
    if ((a.production() || a.perception()) && (a.scripts || !a.types.empty() || !a.map.empty())) {
        std::fprintf(stderr, "--sweep %s takes no --sweep-scripts, --sweep-types or --map\n", a.kind.c_str());
        return 2;
    }
    if ((a.kind == "story" || a.kind == "story-synthetic") && (a.scripts || !a.types.empty())) {
        std::fprintf(stderr, "--sweep %s takes no --sweep-scripts or --sweep-types (--map CAMPAIGN picks one campaign)\n", a.kind.c_str());
        return 2;
    }
    if (a.flat_arena && ((a.kind != "land" && a.kind != "synthetic") || !a.map.empty())) {
        std::fprintf(stderr, "--flat-arena needs --sweep land or synthetic without --map\n");
        return 2;
    }
    if (a.resume && a.out.empty()) {
        std::fprintf(stderr, "--sweep-resume needs --sweep-out FILE\n");
        return 2;
    }
    return run(a);
}
#else
int sweep_main(int, char**) {
    std::fprintf(stderr, "--sweep: this build has no tactical battles (engine/apps/sim)\n");
    return 2;
}
#endif
