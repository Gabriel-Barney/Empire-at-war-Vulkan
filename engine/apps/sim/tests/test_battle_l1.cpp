// alamo_sim_l1_tests: the L1 systems in a campaign battle (tactical_battle.hpp "L1 systems"; legacy docs/re/SCRIPT_GAPS.md
// §1-§3). Synthetic data: an Underworld fleet with a tactical superweapon attacks the Empire at S10_B; in the space
// battle the Empire spawns a special weapon at the map's DUMMY_SPECIAL_WEAPON_SOURCE prop (through the script spawn
// path: TacticalMode::spawn + adopt_object), waits for its charge and fires it at an Underworld frigate; the TSW
// (battle attacker: starts ready at the attack distance) fires and destroys the battle planet; an Underworld frigate
// hyperspaces out (leaves as retreated), an Empire corvette jumps cinematically (stays), timed engine disables and
// teleport. Per-tick CRC logs + an L1 event trace identical for 0 / 1 / 4 / 15 workers.
// With ALAMO_FOC_DATA: the FoC special-weapon types join space / land battle tables; retreat increments from FactionFiles.
#include <alamo/test/galaxy_setup_builder.hpp>
#include <algorithm>
#include "tactical_battle_test_access.hpp"  // ref3 t06
#include "alamo/tactical/services/stream_rng.hpp"  // #128
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "alamo/core/bytes.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/core/file_provider.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/core/hash.hpp"
#include "alamo/data/game_database.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "alamo/galactic/galactic_rules.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/object_types.hpp"
#include "alamo/core/sim_rng.hpp"
#include "alamo/sim/battle_catalog.hpp"
#include "alamo/sim/campaign_battles.hpp"
#include "alamo/sim/sim_host.hpp"
#include "alamo/tactical/movement/movement_system.hpp"
#include "alamo/tactical/movement/unit_params.hpp"
#ifdef ALAMO_SIM_HAVE_ANIM
#include "alamo/sim/sim_anim.hpp"
#endif
#include "alamo/vfs/vfs.hpp"
#include "alamo/test/support.hpp"
#include "alamo/test/galactic_dummies.hpp"

using namespace alamo;
using namespace alamo::sim;
namespace fs = std::filesystem;

using ::alamo::test::g_fail;
static bool g_regen = false;
static std::string g_golden_out;  // --golden-out DIR regenerates into DIR

namespace {

using ::alamo::test::write_file;

const char* kTypes = R"(<L1>
 <Planet Name="S10_A"><Behavior>PLANET</Behavior><Terrain>Temperate</Terrain><Planet_Credit_Value>10</Planet_Credit_Value></Planet>
 <Planet Name="S10_B"><Behavior>PLANET</Behavior><Terrain>Temperate</Terrain><Planet_Credit_Value>10</Planet_Credit_Value>
  <Space_Tactical_Map>L1_Space_B</Space_Tactical_Map><Land_Tactical_Map>L1_Land_B</Land_Tactical_Map><Planet_Is_Destroyable_By_TSW>Yes</Planet_Is_Destroyable_By_TSW></Planet>
 <Planet Name="S10_C"><Behavior>PLANET</Behavior><Terrain>Desert</Terrain><Planet_Credit_Value>10</Planet_Credit_Value></Planet>
 <Projectile Name="L1_Laser_Proj"><Max_Speed>40</Max_Speed><Projectile_Damage>20</Projectile_Damage>
  <Projectile_Max_Flight_Distance>2500</Projectile_Max_Flight_Distance></Projectile>
 <Projectile Name="L1_Ion_Proj"><Max_Speed>200</Max_Speed><Projectile_Damage>250</Projectile_Damage>
  <Projectile_Max_Lifetime>10</Projectile_Max_Lifetime></Projectile>
 <SpaceUnit Name="S10_Frigate"><Victory_Relevant>Yes</Victory_Relevant>
  <Tactical_Health>3000</Tactical_Health><Max_Speed>3.0</Max_Speed><Max_Rate_Of_Turn>2.0</Max_Rate_Of_Turn>
  <Hyperspace>Yes</Hyperspace><Hyperspace_Speed>1.5</Hyperspace_Speed><AI_Combat_Power>1000</AI_Combat_Power>
  <CategoryMask>Frigate</CategoryMask><Targeting_Max_Attack_Distance>1400</Targeting_Max_Attack_Distance>
  <Population_Value>1</Population_Value><HardPoints>HP_L1_Laser</HardPoints>
  <Behavior>SELECTABLE</Behavior><Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living><SpaceBehavior>SIMPLE_SPACE_LOCOMOTOR</SpaceBehavior>
  <Custom_Soft_Footprint_Radius>60</Custom_Soft_Footprint_Radius>
 </SpaceUnit>
 <SpaceUnit Name="S10_Corvette"><Variant_Of_Existing_Type>S10_Frigate</Variant_Of_Existing_Type>
  <CategoryMask>Corvette</CategoryMask><Custom_Soft_Footprint_Radius>30</Custom_Soft_Footprint_Radius></SpaceUnit>
 <SpaceUnit Name="L1_Old_Ship"><Variant_Of_Existing_Type>S10_Frigate</Variant_Of_Existing_Type><SpaceBehavior>STARSHIP_LOCOMOTOR</SpaceBehavior></SpaceUnit>
 <SpaceUnit Name="L1_Death_Star"><Tactical_Health>50000</Tactical_Health><Max_Speed>0.75</Max_Speed>
  <Hyperspace>Yes</Hyperspace><Hyperspace_Speed>1.5</Hyperspace_Speed><CategoryMask>Super</CategoryMask><Population_Value>1</Population_Value>
  <SpaceBehavior>TACTICAL_SUPER_WEAPON, IDLE</SpaceBehavior>
  <TSW_Start_Distance_From_Target>8000.0</TSW_Start_Distance_From_Target><TSW_Start_Pos_Match_Targets_Z>Yes</TSW_Start_Pos_Match_Targets_Z>
  <TSW_Attack_Distance_From_Target>2500.0</TSW_Attack_Distance_From_Target><TSW_Power_Up_Countdown_Seconds>1.0</TSW_Power_Up_Countdown_Seconds>
  <TSW_Attack_Anim_Duration_Seconds>0.5</TSW_Attack_Anim_Duration_Seconds><TSW_Explosion_Debris_Creation_Frame_Delay>10</TSW_Explosion_Debris_Creation_Frame_Delay>
  <TSW_Post_Destruction_Wait_Frames>40</TSW_Post_Destruction_Wait_Frames><TSW_Z_Adjust_Relative_To_Target_Pos>300.0</TSW_Z_Adjust_Relative_To_Target_Pos>
 </SpaceUnit>
 <SpecialStructure Name="L1_Ion_Cannon"><Victory_Relevant>Yes</Victory_Relevant><SpaceBehavior>SPECIAL_WEAPON</SpaceBehavior><Tactical_Health>1500</Tactical_Health>
  <Projectile_Types>L1_Ion_Proj</Projectile_Types><Projectile_Fire_Recharge_Seconds>10.0</Projectile_Fire_Recharge_Seconds>
  <Projectile_Fire_Pulse_Count>2</Projectile_Fire_Pulse_Count><Projectile_Fire_Pulse_Delay_Seconds>0.5</Projectile_Fire_Pulse_Delay_Seconds>
  <Is_Special_Weapon_In_Space>Yes</Is_Special_Weapon_In_Space><Special_Weapon_Index>0</Special_Weapon_Index>
  <Special_Weapon_Valid_Targets>Frigate | Corvette</Special_Weapon_Valid_Targets></SpecialStructure>
 <SpaceProp Name="L1_Nebula"><Behavior>SPACE_OBSTACLE</Behavior><Is_Nebula>Yes</Is_Nebula><Space_Obstacle_Radius>800</Space_Obstacle_Radius>
  <Space_Obstacle_Offset>100 0 0</Space_Obstacle_Offset></SpaceProp>
 <SpaceProp Name="L1_Planet_Prop"><Behavior>DUMMY_SPECIAL_WEAPON_SOURCE, DUMMY_TACTICAL_SUPER_WEAPON_TARGET</Behavior></SpaceProp>
 <Projectile Name="L1_Bomb"><Max_Speed>20</Max_Speed><Projectile_Damage>0</Projectile_Damage><Projectile_Category>BOMB</Projectile_Category>
  <Projectile_Blast_Area_Damage>30</Projectile_Blast_Area_Damage><Projectile_Blast_Area_Range>150</Projectile_Blast_Area_Range></Projectile>
 <Projectile Name="L1_Bombard_Proj"><Max_Speed>40</Max_Speed><Projectile_Damage>0</Projectile_Damage>
  <Projectile_Blast_Area_Damage>40</Projectile_Blast_Area_Damage><Projectile_Blast_Area_Range>200</Projectile_Blast_Area_Range></Projectile>
 <GroundInfantry Name="S10_Trooper"><Victory_Relevant>Yes</Victory_Relevant><Tactical_Health>2000</Tactical_Health><Max_Speed>1.0</Max_Speed>
  <AI_Combat_Power>50</AI_Combat_Power><CategoryMask>Infantry</CategoryMask><Targeting_Max_Attack_Distance>250</Targeting_Max_Attack_Distance>
  <MovementClass>Infantry</MovementClass><Weather_Category>Infantry</Weather_Category>
  <Behavior>SELECTABLE</Behavior><Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living><LandBehavior>WALK_LOCOMOTOR</LandBehavior><Custom_Soft_Footprint_Radius>6</Custom_Soft_Footprint_Radius>
 </GroundInfantry>
 <GroundCompany Name="S10_Squad"><Company_Units>S10_Trooper, S10_Trooper</Company_Units>
  <Hyperspace>Yes</Hyperspace><Hyperspace_Speed>1.5</Hyperspace_Speed><Population_Value>1</Population_Value></GroundCompany>
 <SpaceUnit Name="L1_Bomber_Squadron"><Variant_Of_Existing_Type>S10_Frigate</Variant_Of_Existing_Type><Ship_Class>bomber</Ship_Class>
  <Land_Bomber_Type>L1_Bomber</Land_Bomber_Type></SpaceUnit>
 <LandBombingUnit Name="L1_Bomber"><Victory_Relevant>Yes</Victory_Relevant><Max_Speed>6.0</Max_Speed><Tactical_Health>50</Tactical_Health>
  <LandBehavior>LANDBOMBER_LOCOMOTOR, WEAPON</LandBehavior><Targeting_Max_Attack_Distance>500.0</Targeting_Max_Attack_Distance>
  <Projectile_Types>L1_Bomb</Projectile_Types><Projectile_Fire_Recharge_Seconds>0.2</Projectile_Fire_Recharge_Seconds></LandBombingUnit>
 <Marker Name="IN_GAME_BOMBING_RUN_MARKER"><Behavior>MARKER</Behavior></Marker>
 <SpecialStructure Name="L1_Build_Pad"><Victory_Relevant>Yes</Victory_Relevant><Behavior>TACTICAL_BUILD_OBJECTS</Behavior><Capture_Point_Radius>100</Capture_Point_Radius>
  <Tactical_Buildable_Objects_Campaign>Empire, L1_UC_Turret, Underworld, L1_UC_Turret</Tactical_Buildable_Objects_Campaign>
  <Tactical_Buildable_Objects_Multiplayer>Empire, L1_UC_Turret_MP, Underworld, L1_UC_Turret_MP</Tactical_Buildable_Objects_Multiplayer>
  <Minimum_Time_Before_Pad_Can_Build_Again>1.0</Minimum_Time_Before_Pad_Can_Build_Again></SpecialStructure>
 <SpecialStructure Name="L1_UC_Turret"><Victory_Relevant>Yes</Victory_Relevant><Tactical_Health>100</Tactical_Health><Tactical_Build_Time_Seconds>2</Tactical_Build_Time_Seconds>
  <Tactical_Buildable_Constructed>L1_Turret</Tactical_Buildable_Constructed></SpecialStructure>
 <SpecialStructure Name="L1_UC_Turret_MP"><Victory_Relevant>Yes</Victory_Relevant><Tactical_Health>100</Tactical_Health><Tactical_Build_Time_Seconds>2</Tactical_Build_Time_Seconds>
  <Tactical_Buildable_Constructed>L1_Turret</Tactical_Buildable_Constructed></SpecialStructure>
 <SpecialStructure Name="L1_Turret"><Victory_Relevant>Yes</Victory_Relevant><Tactical_Health>500</Tactical_Health></SpecialStructure>
 <GroundInfantry Name="L1_Scout"><Variant_Of_Existing_Type>S10_Trooper</Variant_Of_Existing_Type><Land_FOW_Reveal_Range>300</Land_FOW_Reveal_Range>
  <Behavior>SELECTABLE, REVEAL</Behavior></GroundInfantry>
 <GroundInfantry Name="L1_Jet_Trooper"><Variant_Of_Existing_Type>S10_Trooper</Variant_Of_Existing_Type>
  <Uses_Multiple_Locomotors>Yes</Uses_Multiple_Locomotors><Primary_Locomotor_Name>WALK_LOCOMOTOR</Primary_Locomotor_Name>
  <Secondary_Locomotor_Name>JETPACK_LOCOMOTOR</Secondary_Locomotor_Name><Alternate_Max_Speed>2.5</Alternate_Max_Speed>
  <Hover_Offset>30</Hover_Offset><Behavior>SELECTABLE, WEAPON</Behavior><Projectile_Types>L1_Laser_Proj</Projectile_Types>
  <Projectile_Fire_Recharge_Seconds>0.5</Projectile_Fire_Recharge_Seconds></GroundInfantry>
 <GroundCompany Name="L1_Jet_Squad"><Company_Units>L1_Jet_Trooper, L1_Jet_Trooper</Company_Units>
  <Hyperspace>Yes</Hyperspace><Hyperspace_Speed>1.5</Hyperspace_Speed><Population_Value>1</Population_Value></GroundCompany>
 <GroundInfantry Name="L1_Deploy_Trooper"><Variant_Of_Existing_Type>S10_Trooper</Variant_Of_Existing_Type>
  <Unit_Abilities_Data SubObjectList="Yes"><Unit_Ability><Type>DEPLOY</Type></Unit_Ability></Unit_Abilities_Data></GroundInfantry>
 <GroundInfantry Name="L1_MDU_Trooper"><Variant_Of_Existing_Type>L1_Deploy_Trooper</Variant_Of_Existing_Type>
  <Behavior>SELECTABLE, TACTICAL_BUILD_OBJECTS</Behavior>
  <Tactical_Buildable_Objects_Campaign>Empire, L1_UC_Turret, Underworld, L1_UC_Turret</Tactical_Buildable_Objects_Campaign></GroundInfantry>
 <GroundCompany Name="L1_MDU_Squad"><Company_Units>L1_MDU_Trooper, L1_MDU_Trooper</Company_Units>
  <Hyperspace>Yes</Hyperspace><Hyperspace_Speed>1.5</Hyperspace_Speed><Population_Value>1</Population_Value></GroundCompany>
 <GroundCompany Name="L1_Deploy_Squad"><Company_Units>L1_Deploy_Trooper, L1_Deploy_Trooper</Company_Units>
  <Hyperspace>Yes</Hyperspace><Hyperspace_Speed>1.5</Hyperspace_Speed><Population_Value>1</Population_Value></GroundCompany>
 <GroundInfantry Name="L1_Team_Trooper"><Variant_Of_Existing_Type>S10_Trooper</Variant_Of_Existing_Type><Create_Team>Yes</Create_Team></GroundInfantry>
 <GroundCompany Name="L1_Team_Squad"><Company_Units>L1_Team_Trooper, L1_Team_Trooper</Company_Units><Create_Team_Type>L1_Team</Create_Team_Type>
  <Population_Value>1</Population_Value></GroundCompany>
 <Team Name="L1_Team"><Behavior>TEAM</Behavior></Team>
 <GroundInfantry Name="L1_Deploy_Wide"><Variant_Of_Existing_Type>S10_Trooper</Variant_Of_Existing_Type><Deploys>Yes</Deploys>
  <Custom_Hard_XExtent>6</Custom_Hard_XExtent><Custom_Hard_YExtent>6</Custom_Hard_YExtent>
  <Custom_Hard_XExtent_Deployed>40</Custom_Hard_XExtent_Deployed><Custom_Hard_YExtent_Deployed>25</Custom_Hard_YExtent_Deployed>
  <Unit_Abilities_Data SubObjectList="Yes"><Unit_Ability><Type>DEPLOY</Type></Unit_Ability></Unit_Abilities_Data></GroundInfantry>
 <GroundInfantry Name="L1_Bare"><Variant_Of_Existing_Type>S10_Trooper</Variant_Of_Existing_Type>
  <Custom_Hard_XExtent>6</Custom_Hard_XExtent></GroundInfantry>
 <GroundCompany Name="L1_Deploy_Wide_Squad"><Company_Units>L1_Deploy_Wide, L1_Bare</Company_Units>
  <Hyperspace>Yes</Hyperspace><Hyperspace_Speed>1.5</Hyperspace_Speed><Population_Value>1</Population_Value></GroundCompany>
 <SpecialStructure Name="L1_Paid_Pad"><Victory_Relevant>Yes</Victory_Relevant><Behavior>TACTICAL_BUILD_OBJECTS</Behavior><Capture_Point_Radius>100</Capture_Point_Radius>
  <Tactical_Buildable_Objects_Campaign>Empire, L1_Paid_UC, Underworld, L1_Paid_UC</Tactical_Buildable_Objects_Campaign>
  <Tactical_Buildable_Objects_Multiplayer>Empire, L1_Paid_UC_MP, Underworld, L1_Paid_UC_MP</Tactical_Buildable_Objects_Multiplayer></SpecialStructure>
 <SpecialStructure Name="L1_Paid_UC"><Victory_Relevant>Yes</Victory_Relevant><Tactical_Health>100</Tactical_Health><Tactical_Build_Time_Seconds>2</Tactical_Build_Time_Seconds>
  <Behavior>TACTICAL_UNDER_CONSTRUCTION</Behavior><Tactical_Build_Cost_Campaign>300</Tactical_Build_Cost_Campaign><Tactical_Build_Cost_Multiplayer>999</Tactical_Build_Cost_Multiplayer>
  <Tactical_Buildable_Constructed>L1_Turret</Tactical_Buildable_Constructed></SpecialStructure>
 <SpecialStructure Name="L1_Paid_UC_MP"><Victory_Relevant>Yes</Victory_Relevant><Tactical_Health>100</Tactical_Health><Tactical_Build_Time_Seconds>2</Tactical_Build_Time_Seconds>
  <Behavior>TACTICAL_UNDER_CONSTRUCTION</Behavior><Tactical_Build_Cost_Multiplayer>200</Tactical_Build_Cost_Multiplayer>
  <Tactical_Buildable_Constructed>L1_Turret</Tactical_Buildable_Constructed></SpecialStructure>
</L1>
)";

const char* kHardpoints = R"(<HardPoints>
 <HardPoint Name="HP_L1_Laser"><Type>HARD_POINT_WEAPON_LASER</Type><Health>500</Health>
  <Is_Targetable>Yes</Is_Targetable><Is_Destroyable>Yes</Is_Destroyable>
  <Fire_Projectile_Type>L1_Laser_Proj</Fire_Projectile_Type><Fire_Min_Recharge_Seconds>2.0</Fire_Min_Recharge_Seconds>
  <Fire_Max_Recharge_Seconds>3.0</Fire_Max_Recharge_Seconds><Fire_Range_Distance>1400</Fire_Range_Distance><Fire_Cone_Width>360</Fire_Cone_Width><Fire_Cone_Height>180</Fire_Cone_Height></HardPoint>
</HardPoints>
)";

const char* kFactions = R"(<Factions>
 <Faction Name="Empire"><Is_Playable>Yes</Is_Playable><Basic_AI>BasicEmpire</Basic_AI><Can_Control_Planets>Yes</Can_Control_Planets>
  <Space_Tactical_Unit_Cap>20</Space_Tactical_Unit_Cap><Base_Population_Capacity>10</Base_Population_Capacity><Space_Retreat_Unit_Increment_Wait_Frames>3</Space_Retreat_Unit_Increment_Wait_Frames></Faction>
 <Faction Name="Underworld"><Is_Playable>Yes</Is_Playable><Basic_AI>AI_Player_Underworld</Basic_AI><Can_Control_Planets>Yes</Can_Control_Planets>
  <Space_Tactical_Unit_Cap>20</Space_Tactical_Unit_Cap><Base_Population_Capacity>10</Base_Population_Capacity><Skirmish_Land_Bomber> L1_Bomber </Skirmish_Land_Bomber>
  <Bombardment_Required_Orbital_Ships> S10_Frigate </Bombardment_Required_Orbital_Ships><Bombardment_Projectile> L1_Bombard_Proj </Bombardment_Projectile>
  <Bombardment_Number_Of_Salvos> 2 </Bombardment_Number_Of_Salvos><Bombardment_Shots_Per_Salvo> 3 </Bombardment_Shots_Per_Salvo>
  <Bombardment_Shot_Delay> 0.2 </Bombardment_Shot_Delay><Bombardment_Salvo_Delay> 1 </Bombardment_Salvo_Delay><Bombardment_Initial_Delay> 1.0 </Bombardment_Initial_Delay>
  <Bombardment_Lighting_Color_List>0.0,0.0,0.0,1.0,0.2,0.2</Bombardment_Lighting_Color_List>
  <Bombardment_Lighting_Intensity_List>0.2 0.4</Bombardment_Lighting_Intensity_List>
  <Bombardment_Lighting_Seconds_List>0 2</Bombardment_Lighting_Seconds_List></Faction>
 <Faction Name="Neutral"><Is_Neutral>Yes</Is_Neutral></Faction>
</Factions>
)";

struct Data {
    fs::path root;
    std::unique_ptr<DirectoryProvider> files;
    data::GameDatabase db;
    objects::ObjectTypeDatabase raw;
    objects::GameObjectTypes types;
    galactic::GalacticRules rules;
    galactic::ConflictRules crules;
    std::unique_ptr<BattleCatalog> catalog;
};

// extra: more type entries for kTypes, in their own folder (the golden run's type table stays as it is).
// replace: one kTypes text swapped for another before the extra types go in (a variant of an existing type).
std::unique_ptr<Data> make_data(const char* folder = "alamo_sim_l1_tests", const char* extra = nullptr,
                                std::pair<const char*, const char*> replace = {nullptr, nullptr}) {
    auto d = std::make_unique<Data>();
    d->root = fs::temp_directory_path() / folder;
    std::error_code ec;
    remove_all_long(d->root, ec);
    const fs::path x = d->root / "Data/XML";
    write_file(x / "GameObjectFiles.xml", "<GameObjectFiles><File>L1Types.xml</File></GameObjectFiles>\n");
    std::string types = kTypes;
    if (replace.first) {
        const size_t p = types.find(replace.first);
        CHECK(p != std::string::npos);
        if (p != std::string::npos) types.replace(p, std::string(replace.first).size(), replace.second);
    }
    if (extra) types.insert(types.rfind("</L1>"), extra);
    write_file(x / "L1Types.xml", ::alamo::test::with_galactic_dummies(types));
    write_file(x / "HardPointDataFiles.xml", "<Hard_Point_Files><File>L1HardPoints.xml</File></Hard_Point_Files>\n");
    write_file(x / "L1HardPoints.xml", kHardpoints);
    write_file(x / "FactionFiles.xml", "<FactionFiles><File>L1Factions.xml</File></FactionFiles>\n");
    write_file(x / "L1Factions.xml", kFactions);
    write_file(x / "TradeRouteFiles.xml", "<TradeRouteFiles></TradeRouteFiles>\n");
    write_file(x / "CampaignFiles.xml", "<CampaignFiles></CampaignFiles>\n");
    write_file(x / "WeatherScenarios.xml", "<Weather_Scenarios><Weather_Scenario name=\"Rain_Test\"><Phase name=\"CLEAR\"><Emitter_Intensity>0.0</Emitter_Intensity><Duration>4</Duration><Ease_Out_Duration>2</Ease_Out_Duration></Phase><Phase name=\"RAIN\"><Emitter_Intensity>1.0</Emitter_Intensity><Duration>6</Duration><Ease_Out_Duration>2</Ease_Out_Duration></Phase></Weather_Scenario></Weather_Scenarios>\n");
    write_file(x / "WeatherModifiers.xml", "<WeatherModifies><WeatherModifier name=\"rain\"><Sight_Range_Modifier name=\"Infantry\">0.5f</Sight_Range_Modifier><Weapon_Accuracy_Modifier name=\"Bomb\">0.4f</Weapon_Accuracy_Modifier><Objective_Text> TEXT_TACTICAL_WEATHER_OBJECTIVE_RAIN </Objective_Text></WeatherModifier></WeatherModifies>\n");
    write_file(x / "GameConstants.xml", "<GameConstants>\n <Space_Retreat_Allowed_Countdown_Seconds>5.0</Space_Retreat_Allowed_Countdown_Seconds>\n</GameConstants>\n");
    write_file(d->root / "Data/Scripts/Library/PGAICommands.lua",
               "function Set_Contrast_Values()\n\tEnemyContrastTypes[1] = \"Frigate\"\n\tFriendlyContrastTypeNames = {\"Frigate\"}\n"
               "\tFriendlyContrastWeights =\t{1.0}\n\tFriendlyContrastTypes[1].Parse(FriendlyContrastTypeNames, FriendlyContrastWeights)\nend\n");
    d->files = std::make_unique<DirectoryProvider>(path_to_utf8(d->root));
    std::vector<std::string> diag;
    CHECK(d->db.load(*d->files, {}, &diag));
    CHECK(d->raw.load(*d->files));
    CHECK(d->types.build(d->raw, d->files.get(), &diag));
    CHECK(galactic::load_galactic_rules(*d->files, d->db, d->types, d->rules, &diag));
    CHECK(galactic::load_conflict_rules(*d->files, d->db, d->types, d->rules, d->crules, &diag));
    d->catalog = std::make_unique<BattleCatalog>(d->types, d->files.get(), &d->db.constants(), &diag);
    return d;
}

terrain::MapData space_map() {
    terrain::MapData m;
    m.space.present = true;
    for (int i = 0; i < 3; ++i) {
        m.space.playable_min[i] = -6000.0f;
        m.space.playable_max[i] = 6000.0f;
    }
    m.playable.present = m.playable.has_outer_box = true;
    for (int i = 0; i < 3; ++i) {
        m.playable.outer_min[i] = -6000.0f;
        m.playable.outer_max[i] = 6000.0f;
    }
    terrain::ObjectPlacement prop;  // the planet: special-weapon source + TSW target
    prop.type_crc = name_crc("L1_PLANET_PROP");
    prop.owner = 2;
    prop.position[0] = 0.0f;
    prop.position[1] = 5000.0f;
    prop.position[2] = 100.0f;
    m.objects.push_back(prop);
    terrain::ObjectPlacement neb;  // a nebula field (SPACE_OBSTACLE + Is_Nebula)
    neb.type_crc = name_crc("L1_NEBULA");
    neb.owner = 2;
    neb.position[1] = -4000.0f;
    m.objects.push_back(neb);
    return m;
}

uint32_t type_of(const Data& d, const char* name) { return static_cast<uint32_t>(d.types.resolve_name(name)); }

galactic::GalacticSetup make_setup(const Data& d) {
    galactic::GalacticSetup s;
    alamo::test::GalaxySetupBuilder galaxy(s, "L1");
    const char* names[] = {"S10_A", "S10_B", "S10_C"};
    for (uint32_t i = 0; i < 3; ++i) {
        galaxy.planet(names[i], {static_cast<float>(i) * 60.0f, 0.0f, 0.0f});
    }
    galaxy.route("A_B", 0, 1);
    galaxy.route("B_C", 1, 2);
    s.planet_type = {type_of(d, "S10_A"), type_of(d, "S10_B"), type_of(d, "S10_C")};
    galactic::PlayerSetup e;
    e.faction = d.rules.find_faction("Empire");
    e.human = true;
    galactic::PlayerSetup u;
    u.faction = d.rules.find_faction("Underworld");
    u.ai = true;
    galactic::PlayerSetup n;
    n.faction = d.rules.find_faction("Neutral");
    s.players = {e, u, n};
    const uint32_t fr = type_of(d, "S10_Frigate"), co = type_of(d, "S10_Corvette"), ds = type_of(d, "L1_Death_Star"), old = type_of(d, "L1_Old_Ship");
    s.forces = {{0, 1, fr}, {0, 1, fr}, {0, 1, co}, {1, 2, fr}, {1, 2, fr}, {1, 2, fr}, {1, 2, ds}, {0, 1, old}};
    return s;
}

struct Run {
    CrcLog crc;
    uint64_t trace = 0;
    bool fought = false;
    bool weapon_adopted = false, fired = false, hit = false, not_ready_refused = false, allowed_after = true;
    bool tsw_ready = false, tsw_fired = false, planet_destroyed = false;
    // #718 (via_command): command 38 from the Empire (not its weapon), op 1, and op 2 again once fired are refused.
    bool tsw_cmd_other = false, tsw_cmd_op1 = false, tsw_cmd_again = false, tsw_first = false, tsw_gate = false;
    bool tsw_gate_after = true;  // the planet gate once the planet is destroyed
    bool jumped_out = false, away_died = false, engines_off = false, engines_back = false, teleported = false;
    int32_t increment = -1;
    float ground = 0.0f;
    bool fields = false, jump_timing = false;
    uint32_t deaths_before = 0;
    // #460 (sw_variant): command 25 with a second special weapon of the owner aimed first; a refused friendly-target
    // command; TacticalBattle::sw_can_target.
    bool other_aimed = false, friendly_refused = false, friendly_swept = false, foreign_marker_kept = false;
    bool can_unready = false, can_enemy = false, can_friendly = true, can_wrong_category = true;
    std::vector<std::string> log;
    // TSW_PLANET_DESTROY follow-up runs (follow > 0): the battle runs on to its end.
    uint32_t tsw_fire_frame = 0, destroy_frame = 0, debris_frame = 0, done_frame = 0, end_frame = 0;
    uint32_t first_unheld = 0, last_held = 0;
    bool galaxy_same_tick = false, fleets_kept = false, owner_kept = false, dummy_killed = false;
    bool held_from_fire = true, finished_while_held = false, ended = false, story_pending = false;
    size_t claims = 0;
    std::string summary;
    // follow 3: the attacker's escort killed after the release; the Death Star as last seen in the battle.
    uint32_t kill_frame = 0;
    size_t escorts_killed = 0;
    bool ds_alive = false;
    float ds_health0 = 0.0f, ds_health = 0.0f;  // at frame 2 and as last seen
};

// #460: the destroy-after marker for run()'s sw_variant (in its own data folder: the golden run's type table stays).
const char* kSw460Types = R"(
 <MiscObject Name="L1_SW_Marker"><Behavior>DUMMY_DESTROY_AFTER_SPECIAL_WEAPON_FIRED</Behavior><Is_Decoration>No</Is_Decoration></MiscObject>
)";

// Battle frame schedule (frames of the battle's own counter). follow: 0 = the golden run (stops at the planet's
// destruction); 1 = on to the end, the Empire (defender) retreats during the TSW sequence (victory hold, §2); 2 = on to
// the end, the Empire's Faction_Leader is a member of a company on the battle planet's surface (victory 7 / 0x10, §6);
// 3 = on to the end, the Underworld escort frigates die (Hyperspace_Away) on the release frame, the Death Star is left.
// via_command = the special weapon fires through command 25 (weapon + target object) instead of the direct
// begin targeting + fire calls; the CRC log and the special-weapon trace must not change (#460: command 25 never begins
// targeting, 0x40a3b0; the trace reads the events of each tick, and the calls run between ticks).
// sw_variant (#460, data with kSw460Types): a second Ion Cannon of the Empire and three L1_SW_Marker objects (Empire,
// Empire, Underworld); before the command, the second cannon is aimed and a command at a friendly target is refused.
Run run(const Data& d, int32_t workers, int follow = 0, bool via_command = false, bool sw_variant = false,
        const BattleSettings& settings = {}) {
    Run out;
    jobs::JobSystem js(jobs::JobSystemConfig{workers});
    SimConfig cfg;
    cfg.seed = 7;
    cfg.players = 4;
    SimHost host(d.types, js, cfg);
    galactic::GalacticRules rules = d.rules;
    galactic::ConflictRules crules = d.crules;
    galactic::GalacticSetup setup = make_setup(d);
    const uint32_t empire = d.rules.find_faction("Empire");
    if (follow > 0) {  // a 1 s space retreat countdown for the Empire (the retreat completes inside the hold)
        if (crules.factions.size() <= empire) crules.factions.resize(empire + 1);
        crules.factions[empire].space_retreat_countdown = 1.0f;
    }
    if (follow == 2) {
        rules.factions[empire].leader = type_of(d, "S10_Trooper");
        setup.forces.push_back({0, 1, type_of(d, "S10_Squad")});  // on S10_B's surface
    }
    galactic::GalacticSim* gs = host.start_galactic(rules, setup);
    CHECK(gs != nullptr);
    if (!gs) return out;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 6000;
    opt.battle.order_interval = 0;  // no stand-in orders: the sides stay at their anchors (12000 apart)
    opt.battle.settings = settings;
    opt.retreat_increment_frames = load_retreat_increments(d.rules);
    opt.retreat_flight_increments = load_retreat_flight_increments(d.rules);
    // TRU1 t06 (TRU1_C_RE §2.2): without the retreat cinematic the retreat completes at the countdown end, inside the TSW
    // hold (follow 1's case); with it the units fly out for 181 more frames.
    if (follow == 1) opt.l1_constants.in_game_cinematics = false;
    CampaignBattles battles(host, crules, *d.catalog,
                            [](const std::string& name, terrain::MapData& m) {
                                if (name != "L1_Space_B") return false;
                                m = space_map();
                                return true;
                            },
                            opt);
    CHECK(battles.attach());
    const std::vector<uint32_t> uf = gs->fleets_at(2, 1);
    CHECK(!uf.empty());
    if (!uf.empty()) CHECK(gs->move_fleet(1, uf[0], 1) == commands::RejectReason::None);
    StateHasher trace;
    objects::ObjectId weapon = objects::kNoObjectId, target = objects::kNoObjectId, jumper = objects::kNoObjectId,
                      corvette = objects::kNoObjectId, old = objects::kNoObjectId, slowed = objects::kNoObjectId, tsw = objects::kNoObjectId;
    float target_hp0 = 0.0f;
    uint32_t fire_frame = 0;
    bool fire_tried = false;  // the first ready frame only: a refused fire is not retried
    objects::ObjectId dummy = objects::kNoObjectId;
    std::vector<objects::ObjectId> escorts;  // the Underworld (attacker) frigates
    objects::ObjectId other = objects::kNoObjectId, markers[3] = {objects::kNoObjectId, objects::kNoObjectId, objects::kNoObjectId};
    for (uint64_t t = 0; t < 4000 && (follow ? !out.ended : !out.planet_destroyed); ++t) {
        host.tick_once();
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (follow && out.fought && !b) {  // the battle ended in this tick's hook
            out.ended = true;
            out.summary = battles.log().empty() ? std::string() : battles.log().back();
            const size_t at = out.summary.find("L1_Space_B: ");
            if (at != std::string::npos) out.end_frame = static_cast<uint32_t>(std::strtoul(out.summary.c_str() + at + 12, nullptr, 10));
            continue;
        }
        if (!b || !tm) continue;
        out.fought = true;
        objects::ObjectStore& st = tm->primary();
        const uint32_t f = b->frame();
        if (f == 2) {
            // The ids of interest; a special weapon spawned at the source prop through the script spawn path.
            for (const objects::ObjectHandle h : st.all_objects()) {
                if (!st.alive(h)) continue;
                const objects::ObjectId id = st.id(h);
                const auto ty = static_cast<uint32_t>(st.type(h));
                if (ty == type_of(d, "L1_Death_Star")) tsw = id;
                if (ty == type_of(d, "S10_Frigate") && st.owner(h) == 1) {
                    escorts.push_back(id);
                    if (target == objects::kNoObjectId) target = id;
                    else if (jumper == objects::kNoObjectId) jumper = id;
                }
                if (ty == type_of(d, "S10_Corvette") && st.owner(h) == 0) corvette = id;
                if (ty == type_of(d, "L1_Old_Ship")) old = id;
                if (ty == type_of(d, "S10_Frigate") && st.owner(h) == 0 && slowed == objects::kNoObjectId) slowed = id;
            }
            objects::ObjectHandle source;
            for (const objects::ObjectHandle h : st.all_objects())
                if (st.alive(h) && st.type(h) == static_cast<objects::TypeIndex>(type_of(d, "L1_Planet_Prop"))) source = h;
            CHECK(static_cast<bool>(source));
            objects::SpawnParams sp;
            sp.type = static_cast<objects::TypeIndex>(type_of(d, "L1_Ion_Cannon"));
            sp.owner = 0;
            sp.position = st.position(source);
            const objects::ObjectHandle wh = tm->spawn(sp);
            b->adopt_object(*tm, wh);
            weapon = st.id(wh);
            // #487: a new pack is ready at once (the constructor 0x491410 [H]); restart its charge (the Lua restart path) so
            // the not-ready refusal and the first ready frame are seen
            CHECK(b->sw_readiness(weapon) == 1.0f);
            CHECK(alamo::sim::TacticalBattleTestAccess::special_weapons(*b).restart(weapon, b->frame()));
            out.weapon_adopted = b->sw_readiness(weapon) >= 0.0f && b->sw_readiness(weapon) < 1.0f;
            out.not_ready_refused = !b->sw_fire_at_object(*tm, weapon, target);
            if (sw_variant) {
                const objects::ObjectHandle oh = tm->spawn(sp);
                b->adopt_object(*tm, oh);
                other = st.id(oh);
                for (int i = 0; i < 3; ++i) {
                    objects::SpawnParams mp;
                    mp.type = static_cast<objects::TypeIndex>(type_of(d, "L1_SW_Marker"));
                    mp.owner = i < 2 ? 0 : 1;
                    mp.position = st.position(source);
                    markers[i] = st.id(tm->spawn(mp));
                }
                out.can_unready = b->sw_can_target(*tm, weapon, target);  // no readiness test
            }
            out.tsw_ready = b->tsw_state(tsw) == tactical::abilities::kTswReady;  // the attacker's TSW starts ready
            // Hyperspace: an Underworld frigate leaves; an Empire corvette jumps cinematically.
            CHECK(b->hyperspace_out(jumper, 5, false));    // cinematic retreat form: galactic unit survives
            CHECK(b->hyperspace_out(corvette, 0, true));   // Hyperspace_Away(): a death
            CHECK(!b->hyperspace_out(old, 0, true));       // STARSHIP_LOCOMOTOR: empty stub
            out.deaths_before = b->stats().deaths;
            CHECK(!b->hyperspace_out(weapon, 0, false));  // no locomotor
            // Engines: 2 s timed disable on an Empire frigate.
            CHECK(b->disable_engines(slowed, 2.0f));
            out.engines_off = b->engines_online(slowed) == 0;
            // cu8f t07 (legacy docs/re/CU8F_T01_T02_T07_RE.md §3.2): in space the owner of a TACTICAL_SUPER_WEAPON (the Underworld's
            // L1_Death_Star) cannot retreat; the Empire can.
            CHECK(b->retreat_prevented(1) && !b->retreat_prevented(0));
            b->set_retreat_off(0, true);  // the story's DISABLE_RETREAT refuses the request too
            CHECK(b->retreat_prevented(0) && b->retreat_off(0) && !b->retreat_off(1));
            b->set_retreat_off(0, false);
            CHECK(!b->retreat_prevented(0));
            CHECK(b->engines_online(weapon) == -1);
            // Teleport the frigate (store, movement, combat).
            CHECK(b->teleport(*tm, slowed, Vec3{-1000.0f, -2000.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f}));
            out.teleported = b->movement().view(slowed).pos.x == -1000.0f && b->combat().position(slowed).y == -2000.0f &&
                             st.position(st.find(slowed)).x == -1000.0f;
            // storyb t11 (STORYB_T17_HIDDEN_UNITS §5): Face_Immediate snaps store, combat and the movement heading, in place.
            CHECK(b->face_immediate(*tm, slowed, Vec3{-1.0f, 0.0f, 0.0f}));
            CHECK(std::fabs(std::fabs(b->movement().view(slowed).yaw) - 180.0f) < 1e-3f && st.facing(st.find(slowed)).x == -1.0f &&
                  b->movement().view(slowed).pos.x == -1000.0f);
            CHECK(!b->face_immediate(*tm, objects::kNoObjectId, Vec3{1.0f, 0.0f, 0.0f}));
            CHECK(b->face_immediate(*tm, slowed, Vec3{0.0f, 1.0f, 0.0f}));  // back to the teleport's facing (golden unchanged)
            CHECK(std::fabs(b->movement().view(slowed).yaw - 90.0f) < 1e-3f);
            out.increment = b->retreat_increment_frames(0);
            out.ground = b->ground_height(0.0f, 0.0f);
            out.fields = b->field_kinds_at(100.0f, -4000.0f) == 4u && b->field_kinds_at(100.0f, -3150.0f) == 0u &&
                         b->nearest_field(0.0f, 0.0f, 4u) != objects::kNoObjectId && b->nearest_field(0.0f, 0.0f, 1u) == objects::kNoObjectId;
        }
        if (f == 70) out.engines_back = b->engines_online(slowed) == 1;
        if (weapon != objects::kNoObjectId && !fire_tried && b->sw_readiness(weapon) >= 1.0f) {
            fire_tried = true;
            target_hp0 = b->combat().health(target);
            if (sw_variant) {
                auto alive = [&st](objects::ObjectId id) { return id != objects::kNoObjectId && st.alive(st.find(id)); };
                out.can_enemy = b->sw_can_target(*tm, weapon, target);
                out.can_friendly = b->sw_can_target(*tm, weapon, slowed);  // an Empire frigate
                out.can_wrong_category = b->sw_can_target(*tm, weapon, tsw);  // the Underworld Death Star: Super
                out.other_aimed = b->sw_begin_targeting(other);
                commands::EventData fe(commands::EventType::SpecialWeaponFire);
                fe.set("weapon", static_cast<uint32_t>(weapon)).set("player", 0).set("at_position", 0).set("target", static_cast<uint32_t>(slowed));
                out.friendly_refused = b->handle_command(*tm, 0, fe, host.random().synced()) == commands::RejectReason::InvalidTarget;
                out.friendly_swept = !alive(markers[0]) && !alive(markers[1]);
                out.foreign_marker_kept = alive(markers[2]);
            }
            if (via_command) {
                commands::EventData ev(commands::EventType::SpecialWeaponFire);
                ev.set("weapon", static_cast<uint32_t>(weapon)).set("player", 0).set("at_position", 0).set("target", static_cast<uint32_t>(target));
                out.fired = b->handle_command(*tm, 0, ev, host.random().synced()) == commands::RejectReason::None;
            } else {
                CHECK(b->sw_begin_targeting(weapon));
                out.fired = b->sw_fire_at_object(*tm, weapon, target);
            }
            fire_frame = f;
        }
        if (out.fired && !out.hit && b->combat().has_unit(target) && b->combat().health(target) < target_hp0) out.hit = true;
        if (out.fired && f == fire_frame + 60 && !out.tsw_fired) {
            out.tsw_first = b->special_weapons().first_tsw() == tsw;
            out.tsw_gate = b->tsw_planet_ok();
            if (via_command) {
                const int32_t owner = st.owner(st.find(tsw));
                commands::EventData ev(commands::EventType::TacticalSuperWeapon);
                ev.set("weapon", static_cast<uint32_t>(tsw)).set("op", 2);
                out.tsw_cmd_other = b->handle_command(*tm, static_cast<uint8_t>(owner == 0 ? 1 : 0), ev, host.random().synced()) ==
                                    commands::RejectReason::InvalidUnit;
                commands::EventData acquire(commands::EventType::TacticalSuperWeapon);
                acquire.set("weapon", static_cast<uint32_t>(tsw)).set("op", 1);
                out.tsw_cmd_op1 = b->handle_command(*tm, static_cast<uint8_t>(owner), acquire, host.random().synced()) ==
                                  commands::RejectReason::NotAllowed;
                out.tsw_fired = b->handle_command(*tm, static_cast<uint8_t>(owner), ev, host.random().synced()) == commands::RejectReason::None;
                out.tsw_cmd_again = b->handle_command(*tm, static_cast<uint8_t>(owner), ev, host.random().synced()) ==
                                    commands::RejectReason::NotAllowed;
            } else {
                out.tsw_fired = b->tsw_fire(tsw);
            }
            out.tsw_fire_frame = f;
            dummy = b->special_weapons().tsw_target(tsw);
            if (follow == 1) CHECK(b->request_retreat(0));  // the Empire retreats: complete ~30 frames later, inside the hold
        }
        const TacticalBattle* cb = b;
        for (const auto& e : cb->records().special_weapon_events()) {
            if (e.kind == tactical::abilities::SwEventKind::TargetingOn) continue;  // the direct calls' alone (below)
            trace.u8(static_cast<uint8_t>(e.kind));
            trace.i32(e.id);
            trace.i32(e.value);
            trace.u32(e.frame);
            if (!follow) continue;
            if (e.kind == tactical::abilities::SwEventKind::TswPlanetDestroyed) {
                out.destroy_frame = f;
                // §4 steps 7-9 in the same tick: the galactic planet is destroyed; the fleets (incl. the Death Star's),
                // the owner and the TSW stay; the target dummy is killed.
                out.galaxy_same_tick = gs->planets()[1].destroyed;
                out.fleets_kept = !gs->fleets_at(1, 0).empty() && !gs->fleets_at(1, 1).empty();
                bool ds_alive = false;  // the Death Star's galactic object
                for (const objects::ObjectHandle h : gs->store().all_objects())
                    ds_alive = ds_alive || (gs->store().alive(h) && static_cast<uint32_t>(gs->store().type(h)) == type_of(d, "L1_Death_Star"));
                out.fleets_kept = out.fleets_kept && ds_alive;
                out.owner_kept = gs->planets()[1].owner == 0;
                out.dummy_killed = dummy != objects::kNoObjectId && !st.alive(st.find(dummy)) && st.alive(st.find(tsw));
                out.story_pending = b->tsw_story_victory() >= 0;
                out.claims = gs->victory_claims().size();
            }
            if (e.kind == tactical::abilities::SwEventKind::TswDebris) out.debris_frame = f;
            if (e.kind == tactical::abilities::SwEventKind::TswDone) out.done_frame = f;
        }
        if (follow && out.tsw_fired) {
            if (b->victory_held()) {
                if (out.first_unheld) out.held_from_fire = false;
                out.last_held = f;
            } else if (!out.first_unheld) {
                out.first_unheld = f;
            }
            if (b->finished() && b->victory_held()) out.finished_while_held = true;
        }
        if (follow == 3 && out.first_unheld == f && out.kill_frame == 0) {
            out.kill_frame = f;
            for (const objects::ObjectId e : escorts)
                if (e != jumper && b->hyperspace_out(e, 0, true)) ++out.escorts_killed;  // a death, 90 frames on
        }
        if (follow == 3) {
            if (f == 2) out.ds_health0 = b->combat().health(tsw);
            out.ds_alive = st.alive(st.find(tsw)) && b->combat().has_unit(tsw);
            out.ds_health = out.ds_alive ? b->combat().health(tsw) : 0.0f;
        }
        if (f == 2 + 5 + 90) out.jumped_out = !b->combat().has_unit(jumper) && !st.alive(st.find(jumper));
        if (f == 2 + 89) out.jump_timing = b->combat().has_unit(jumper) && b->hyperspace().departing(corvette);
        if (f == 2 + 90) out.away_died = !st.alive(st.find(corvette)) && b->stats().deaths == out.deaths_before + 1;
        if (b->tsw_planet_destroyed() && !out.planet_destroyed) {
            out.planet_destroyed = true;
            out.allowed_after = b->special_weapons_allowed(0);
            out.tsw_gate_after = b->tsw_planet_ok();
        }
        trace.u32(f);
        trace.f32(b->sw_readiness(weapon));
        trace.i32(b->tsw_state(tsw));
    }
    out.trace = trace.digest();
    out.crc = host.crc_log();
    out.log = battles.log();
    return out;
}

void test_battle(const Data& d) {
    const Run a = run(d, 0);
    std::printf("  fought %d; weapon adopted %d, not-ready refused %d, fired %d, hit %d; TSW ready %d fired %d planet destroyed %d "
                "(weapons allowed after %d); jump out %d, Hyperspace_Away death %d; engines off %d back %d; teleport %d; increment %d; "
                "trace %016" PRIx64 "\n",
                a.fought, a.weapon_adopted, a.not_ready_refused, a.fired, a.hit, a.tsw_ready, a.tsw_fired, a.planet_destroyed,
                a.allowed_after, a.jumped_out, a.away_died, a.engines_off, a.engines_back, a.teleported, a.increment, a.trace);
    CHECK(a.fought && a.weapon_adopted && a.not_ready_refused && a.fired && a.hit);
    CHECK(a.tsw_ready && a.tsw_fired && a.planet_destroyed && !a.allowed_after);
    CHECK(a.jumped_out && a.away_died && a.jump_timing);
    CHECK(a.engines_off && a.engines_back && a.teleported);
    CHECK(a.increment == 3);
    CHECK(a.ground < -1.0e30f);
    CHECK(a.fields);
    {  // the human space special-weapon path (command 25 with a target object) fires exactly as the direct calls, without
       // their begin targeting (#460: 0x40a3b0 never calls 0x491b40)
        const Run c = run(d, 0, 0, true);
        const auto dv = first_divergence(a.crc, c.crc);
        std::printf("  via command 25: fired %d hit %d, %s, trace %s\n", c.fired, c.hit, dv.message.c_str(), c.trace == a.trace ? "identical" : "DIFFERENT");
        CHECK(c.fired && c.hit && !dv.diverged && c.trace == a.trace);
        // #718: command 38 op 2 from the TSW's owner fires it as the direct call (same CRC log and trace); another
        // player's command is InvalidUnit, op 1 and a second Fire NotAllowed; the HUD's first TSW and planet gate.
        CHECK(c.tsw_fired && c.planet_destroyed && c.tsw_cmd_other && c.tsw_cmd_op1 && c.tsw_cmd_again);
        CHECK(a.tsw_first && a.tsw_gate && !a.tsw_gate_after);  // the gate closes with the planet's destruction
    }
    {  // #460: command 25 fires with another of the owner's special weapons aimed; a refused command still sweeps
        const auto dv = make_data("alamo_sim_l1_sw460", kSw460Types);
        const Run v = run(*dv, 0, 0, true, true);
        std::printf("  #460: other aimed %d, fired %d; friendly refused %d, swept %d (Underworld marker kept %d); can_target unready %d "
                    "enemy %d friendly %d wrong category %d\n",
                    v.other_aimed, v.fired, v.friendly_refused, v.friendly_swept, v.foreign_marker_kept, v.can_unready, v.can_enemy,
                    v.can_friendly, v.can_wrong_category);
        CHECK(v.other_aimed && v.fired && v.hit);
        CHECK(v.friendly_refused && v.friendly_swept && v.foreign_marker_kept);
        CHECK(v.can_unready && v.can_enemy && !v.can_friendly && !v.can_wrong_category);
    }
    for (int32_t w : jobs::determinism_worker_counts()) {
        if (w == 0) continue;
        const Run b = run(d, w);
        const auto dv = first_divergence(a.crc, b.crc);
        std::printf("  workers %2d: %s, trace %s\n", w, dv.message.c_str(), b.trace == a.trace ? "identical" : "DIFFERENT");
        CHECK(!dv.diverged && b.trace == a.trace);
    }
    // Golden (--regen writes it): includes the L1 state ("battle.abilities").
    const std::string path = (g_golden_out.empty() ? std::string(ALAMO_SIM_TESTDATA) : g_golden_out) + "/battle_l1_golden.crc";
    CrcLog log = a.crc;
    log.comments = {"L1 systems synthetic campaign: special weapon, TSW, hyperspace, engines, teleport; seed 7"};
    std::string err;
    if (g_regen) {
        CHECK(log.save(path, &err));
        std::printf("  wrote %s\n", path.c_str());
    }
}

// ---- land: weather, orbital bombardment, bombing run ----
terrain::MapData land_map() {
    terrain::MapData m;
    m.terrain.present = true;
    m.terrain.width = m.terrain.height = 63;
    m.terrain.heights.assign(63u * 63u, 0);
    m.terrain.material.assign(63u * 63u, 0);
    terrain::Environment env;
    env.weather_effect = "Rain_Test";
    m.environments.environments.push_back(env);
    return m;
}

struct LandRun {
    CrcLog crc;
    uint64_t trace = 0;
    bool fought = false, weather_on = false, weather_advanced = false, forced = false, rain_sight = false;
    bool rain_hud = false;  // #296 unit_hud_status carries the sight modifier for lt_weather_icon
    // #1347 the sandbox line's text (0x468940): the rain record's Objective_Text over 0.5, else the clear record's (none)
    bool rain_objective = false, clear_objective_none = true;
    bool bombard_started = false, bombard_hit = false, bombard_reset = false;
    bool run_started = false, bombers_flew = false, run_done = false, refused_unavailable = false;
    bool bombard_fed = false, run_fed = false;  // the strike_starts presentation feed
    // #563 the battle cam's query: none before the run; in the run its first bomber (the feed's), a live marker, the
    // bomber's speed and range; none once the run is over.
    bool cam_none_before = false, cam_in_run = false, cam_none_after = false;
    objects::ObjectId first_bomber = objects::kNoObjectId;
    std::vector<TacticalBattle::BombardFlashEvent> flashes;  // #314 the bombard_flashes feed, every tick
    // the strike projectile in the battle tables equals the catalog's one builder, visuals stay index-aligned.
    bool strike_desc_found = false, strike_desc_same = false, strike_visuals_aligned = false;
    // the HUD cooldown query (bombing_run_frames_until_available, 0x4950f0) when the run starts / ends.
    uint32_t run_wait_at_start = 1, run_wait_after = 0;
    // the dial fraction (bombing_run_cooldown_fraction, 0x495250) and command 28 outcomes.
    float dial_before = -1.0f, dial_at_start = -1.0f, dial_after = -1.0f;
    uint32_t wait_in_run = 0;
    bool dial_in_run_ok = true, dial_in_run_partial = false;
    bool cmd_none_for_defender = false, cmd_in_progress_refused = false;
    // #717 command 54 PlanetaryBombard: not ready yet (frame 1) / the defender (no record) / a second one in progress.
    bool bombard_cmd_not_ready = false, bombard_cmd_defender = false, bombard_cmd_in_progress = false;
    // the pb_switch queries: shown for the attacker only; the recharge bar before ready, at the start, in the strike.
    bool bombard_shown = false, bombard_hidden_for_defender = false;
    float recharge_first = -1.0f, recharge_ready = -1.0f, recharge_at_start = -1.0f;
    bool recharge_partial = false, recharge_ok = true, bombard_ship = false;
};

// via_command: the run is started by command 28 BombingRun and the bombardment by command 54 PlanetaryBombard through
// TacticalBattle::handle_command instead of the direct start_bombing_run / start_bombardment calls; both must give the
// same CRC log.
LandRun run_land(const Data& d, int32_t workers, bool via_command = false, const BattleSettings& settings = {}) {
    LandRun out;
    jobs::JobSystem js(jobs::JobSystemConfig{workers});
    SimConfig cfg;
    cfg.seed = 11;
    cfg.players = 4;
    SimHost host(d.types, js, cfg);
    galactic::GalacticSetup s = make_setup(d);
    const uint32_t sq = type_of(d, "S10_Squad"), fr = type_of(d, "S10_Frigate"), bs = type_of(d, "L1_Bomber_Squadron");
    s.forces = {{0, 1, sq}, {1, 2, fr}, {1, 2, bs}, {1, 2, sq}, {1, 2, sq}};
    galactic::GalacticSim* gs = host.start_galactic(d.rules, std::move(s));
    CHECK(gs != nullptr);
    if (!gs) return out;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 6000;
    opt.battle.order_interval = 0;
    opt.battle.settings = settings;
    opt.battle.fog = false;
    opt.l1_constants.min_bombard_interval = opt.l1_constants.max_bombard_interval = 3.0f;
    opt.l1_constants.min_bombing_run_interval = opt.l1_constants.max_bombing_run_interval = 3.0f;
    opt.l1_factions = load_l1_factions(d.rules);
    auto wd = std::make_shared<tactical::combat::WeatherData>();
    CHECK(tactical::combat::load_weather_data(*d.files, *wd));
    opt.weather = wd;
    CampaignBattles battles(host, d.crules, *d.catalog,
                            [](const std::string& name, terrain::MapData& m) {
                                if (name != "L1_Land_B") return false;
                                m = land_map();
                                return true;
                            },
                            opt);
    CHECK(battles.attach());
    std::vector<objects::ObjectHandle> up;
    for (objects::ObjectHandle h : gs->planets()[2].surface)
        if (gs->store().owner(h) == 1) up.push_back(h);
    CHECK(gs->launch_units(1, 2, up) == commands::RejectReason::None);
    const std::vector<uint32_t> uf = gs->fleets_at(2, 1);
    CHECK(!uf.empty());
    if (!uf.empty()) CHECK(gs->move_fleet(1, uf[0], 1) == commands::RejectReason::None);
    bool invaded = false;
    StateHasher trace;
    Vec3 target{};
    float hp0 = -1.0f;
    objects::ObjectId victim = objects::kNoObjectId;
    uint32_t phase0 = 0, bombard_end_ready = 0;
    uint32_t last_frame = 0;
    for (uint64_t t = 0; t < 6000 && !(out.run_done && last_frame > 400); ++t) {
        host.tick_once();
        if (!invaded && host.modes().depth() == 1) {
            const std::vector<uint32_t> f = gs->fleets_at(1, 1);
            if (!f.empty() && !gs->fleets()[f[0]].moving) {
                CHECK(gs->invade(1, 1, {}) == commands::RejectReason::None);
                invaded = true;
            }
        }
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm) continue;
        out.fought = true;
        objects::ObjectStore& st = tm->primary();
        const uint32_t f = b->frame();
        last_frame = f;
        if (f == 1) {
            // World unit icons (QA U7): a company's members share one marker, its first member (ascending id).
            const std::vector<TacticalBattle::IconLink> links = b->icon_links();
            size_t followers = 0;
            for (size_t i = 0; i < links.size(); ++i) {
                CHECK(i == 0 || links[i - 1].unit < links[i].unit);
                CHECK(links[i].squad <= links[i].unit);
                if (links[i].squad == links[i].unit) continue;
                ++followers;
                CHECK(std::any_of(links.begin(), links.end(), [&](const TacticalBattle::IconLink& l) { return l.unit == links[i].squad && l.squad == l.unit; }));
            }
            CHECK(followers > 0);
            out.weather_on = b->weather().active();
            phase0 = b->weather().phase_index();
            {
                const auto& projs = b->combat().data().projectiles;
                const uint32_t bt = type_of(d, "L1_Bombard_Proj");
                for (const tactical::combat::ProjectileDesc& pd : projs)
                    if (pd.name == "L1_Bombard_Proj") {
                        out.strike_desc_found = true;
                        out.strike_desc_same = pd == d.catalog->projectile_desc(bt);
                    }
                out.strike_visuals_aligned = b->tables().projectiles.size() == projs.size();
            }
            for (const objects::ObjectHandle h : st.owned_by(0))
                if (st.alive(h) && b->combat().has_unit(st.id(h))) {
                    victim = st.id(h);
                    target = st.position(h);
                    break;
                }
            out.refused_unavailable = !b->start_bombardment(*tm, 1, target, host.random().synced()) && !b->bombing_run_available(1);
            out.bombard_shown = b->bombardment_shown(1);
            out.bombard_hidden_for_defender = !b->bombardment_shown(0) && b->bombardment_recharge(0) == 0.0f;
            out.bombard_ship = b->bombardment_ship_type(1) == static_cast<objects::TypeIndex>(type_of(d, "S10_Frigate")) &&
                               b->bombardment_ship_type(0) == objects::kNone;
            out.recharge_first = b->bombardment_recharge(1);
            if (via_command) {
                commands::EventData ev(commands::EventType::PlanetaryBombard);
                ev.set_f("x", target.x).set_f("y", target.y).set_f("z", target.z);
                out.bombard_cmd_not_ready = b->handle_command(*tm, 1, ev, host.random().synced()) == commands::RejectReason::AbilityNotReady;
                out.bombard_cmd_defender = b->handle_command(*tm, 0, ev, host.random().synced()) == commands::RejectReason::NotAllowed;
            }
        }
        if (f > 1 && b->weather().phase_index() != phase0) out.weather_advanced = true;
        if (b->weather().type() == tactical::combat::WeatherType::Rain && b->weather().intensity() > 0.5f && victim != objects::kNoObjectId)
            out.rain_sight = out.rain_sight || b->weather_sight_modifier(victim) == 0.5f;
        if (b->weather().type() == tactical::combat::WeatherType::Rain && b->weather().intensity() > 0.5f && victim != objects::kNoObjectId)
            out.rain_hud = out.rain_hud || b->unit_hud_status(victim).weather_sight == 0.5f;
        if (b->weather().intensity() > 0.5f && b->weather().type() == tactical::combat::WeatherType::Rain)
            out.rain_objective = out.rain_objective || b->weather_objective_text() == "TEXT_TACTICAL_WEATHER_OBJECTIVE_RAIN";
        else if (b->weather().intensity() <= 0.5f)
            out.clear_objective_none = out.clear_objective_none && b->weather_objective_text().empty();
        if (f == 400) {
            const uint32_t before = b->weather().phase_index();
            out.forced = b->force_weather(host.random().synced()) && b->weather().phase_index() != before;
        }
        if (!out.bombard_started && b->bombardment_available(1)) {
            hp0 = b->combat().health(victim);
            out.recharge_ready = b->bombardment_recharge(1);
            // Both variants start at the dequantized wire point with |z| < 0.0001 snapped to 0, as the execute does.
            commands::EventData ev(commands::EventType::PlanetaryBombard);
            ev.set_f("x", target.x).set_f("y", target.y).set_f("z", target.z);
            const Vec3 wire{ev.f("x"), ev.f("y"), std::fabs(ev.f("z")) < 0.0001f ? 0.0f : ev.f("z")};
            if (via_command) {
                out.bombard_started = b->handle_command(*tm, 1, ev, host.random().synced()) == commands::RejectReason::None;
                out.bombard_cmd_in_progress = b->handle_command(*tm, 1, ev, host.random().synced()) == commands::RejectReason::AbilityNotReady;
            } else {
                out.bombard_started = b->start_bombardment(*tm, 1, wire, host.random().synced());
            }
            out.recharge_at_start = b->bombardment_recharge(1);
            out.bombard_fed = out.bombard_started && !b->records().strike_starts().empty() && b->records().strike_starts().back().bombard &&
                              b->records().strike_starts().back().player == 1;
        }
        if (out.bombard_started && !out.bombard_reset) {
            const float rc = b->bombardment_recharge(1);
            if (rc < 0.0f || rc > 1.0f) out.recharge_ok = false;
            if (rc > 0.0f && rc < 1.0f) out.recharge_partial = true;
        }
        for (const TacticalBattle::BombardFlashEvent& e : b->records().bombard_flashes()) out.flashes.push_back(e);  // #314
        if (out.bombard_started && !out.bombard_hit && b->combat().has_unit(victim) && b->combat().health(victim) < hp0) out.bombard_hit = true;
        if (out.bombard_hit && !out.bombard_reset && !b->bombardment_available(1) && bombard_end_ready == 0) bombard_end_ready = f;
        if (out.bombard_hit && b->bombardment_available(1) && f > 120) out.bombard_reset = true;
        if (!out.run_started && out.bombard_hit && b->bombing_run_available(1)) {
            TacticalBattle::BombingRunCamera none;
            out.cam_none_before = !b->bombing_run_in_progress(1) && !b->bombing_run_camera(1, none);
            out.run_wait_at_start = b->bombing_run_frames_until_available(1);
            out.dial_before = b->bombing_run_cooldown_fraction(1);
            // The wire point is quantized (q1..q3): both variants start at the dequantized point, as the original's execute does.
            commands::EventData ev(commands::EventType::BombingRun);
            ev.set_f("x", target.x).set_f("y", target.y).set_f("z", target.z);
            const Vec3 wire{ev.f("x"), ev.f("y"), ev.f("z")};
            if (via_command) {
                out.cmd_none_for_defender = b->handle_command(*tm, 0, ev, host.random().synced()) == commands::RejectReason::NotAllowed;
                out.run_started = b->handle_command(*tm, 1, ev, host.random().synced()) == commands::RejectReason::None;
                out.cmd_in_progress_refused = b->handle_command(*tm, 1, ev, host.random().synced()) == commands::RejectReason::AbilityNotReady;
            } else {
                out.run_started = b->start_bombing_run(*tm, 1, wire);
            }
            out.dial_at_start = b->bombing_run_cooldown_fraction(1);
            out.run_fed = out.run_started && !b->records().strike_starts().empty() && !b->records().strike_starts().back().bombard &&
                          b->records().strike_starts().back().first_bomber != objects::kNoObjectId;
            if (out.run_fed) out.first_bomber = b->records().strike_starts().back().first_bomber;
        }
        if (out.run_started && !out.run_done) {
            const float dial = b->bombing_run_cooldown_fraction(1);
            if (dial < 0.0f || dial > 1.0f) out.dial_in_run_ok = false;
            if (dial > 0.0f && dial < 1.0f) out.dial_in_run_partial = true;
            out.wait_in_run = std::max(out.wait_in_run, b->bombing_run_frames_until_available(1));
        }
        if (out.run_started && !b->bombing_run_finished(1)) out.bombers_flew = true;
        if (out.run_started && !out.run_done && !out.cam_in_run && out.first_bomber != objects::kNoObjectId) {
            TacticalBattle::BombingRunCamera c;  // checked once, on the run's start tick (every bomber is still alive)
            out.cam_in_run = b->bombing_run_in_progress(1) && b->bombing_run_camera(1, c) && c.bomber == out.first_bomber &&
                             c.marker != objects::kNoObjectId && c.speed > 0.0f && c.range > 0.0f;
            out.first_bomber = objects::kNoObjectId;
        }
        if (out.run_done && !out.cam_none_after) {
            TacticalBattle::BombingRunCamera c;
            out.cam_none_after = !b->bombing_run_camera(1, c);
        }
        if (out.bombers_flew && !out.run_done && b->bombing_run_finished(1)) {
            out.run_done = true;
            out.run_wait_after = b->bombing_run_frames_until_available(1);
            out.dial_after = b->bombing_run_cooldown_fraction(1);
        }
        trace.u32(f);
        trace.u32(b->weather().phase_index());
        trace.f32(b->weather().intensity());
        trace.f32(b->combat().has_unit(victim) ? b->combat().health(victim) : -1.0f);
    }
    out.trace = trace.digest();
    out.crc = host.crc_log();
    return out;
}

// L1 systems t02/t03 (legacy docs/re/TSW_PLANET_DESTROY.md): the galactic planet dies in the TSW's state-9 tick with the core
// routine only (fleets incl. the Death Star's, owner kept; the target dummy killed); the timers run in sequence (fire
// F, destroy F+48, debris +10, release +10+40+1 with the test type); no victory is declared while the TSW holds the
// monitor, and the battle ends on the release frame: (1) the Empire's retreat completed inside the hold -> all-retreated;
// (2) the Empire's leader was on the planet's surface -> galactic claim 7 at state 9 and the story victory 0x10 for the
// TSW owner (Underworld) at the release, the Empire retreating. 0 / 4 workers identical.
void test_tsw_follow(const Data& d) {
    for (int follow = 1; follow <= 2; ++follow) {
        const Run a = run(d, 0, follow);
        std::printf("  TSW follow %d: fire %u destroy %u debris %u last held %u first unheld %u end %u; galaxy same tick %d fleets kept %d "
                    "owner kept %d dummy killed %d story %d claims %zu; %s\n",
                    follow, a.tsw_fire_frame, a.destroy_frame, a.debris_frame, a.last_held, a.first_unheld, a.end_frame, a.galaxy_same_tick,
                    a.fleets_kept, a.owner_kept, a.dummy_killed, a.story_pending, a.claims, a.summary.c_str());
        CHECK(a.tsw_fired && a.ended && a.planet_destroyed);
        // 5 (30) + 6 + 7 + 8 (15) + 9 with the L1_Death_Star values: F + 30 + 1 + 1 + 15 + 1.
        CHECK(a.destroy_frame == a.tsw_fire_frame + 48);
        CHECK(a.debris_frame == a.destroy_frame + 10);
        CHECK(a.galaxy_same_tick && a.fleets_kept && a.owner_kept && a.dummy_killed);
        // Held on every frame from the fire until a release, never held again after it, never finished while held.
        // story t06 (BT §3.1a): follow 1 - the Empire's retreat completes inside the hold and releases every level (0x340750,
        // no replay), 0xc is declared at once and the battle ends 210 frames later; follow 2 - the TSW's state-13 service
        // (destroy + 10 + 40 + 1) releases the hold and replays the queued story victory {0x10, 30 frames}.
        CHECK(a.held_from_fire && !a.finished_while_held && a.first_unheld != 0 && a.last_held == a.first_unheld - 1);
        if (follow == 1) CHECK(a.first_unheld > a.tsw_fire_frame && a.first_unheld < a.destroy_frame && a.end_frame == a.first_unheld + 210);
        else CHECK(a.first_unheld == a.destroy_frame + 10 + 40 + 1 && a.end_frame == a.first_unheld + 30);
        if (follow == 1) {
            CHECK(!a.story_pending && a.claims == 0);
            CHECK(a.summary.find("winner Underworld, victory all-retreated, retreated Empire") != std::string::npos);
        } else {
            CHECK(a.story_pending && a.claims == 1);
            CHECK(a.summary.find("winner Underworld, victory 16, retreated Empire") != std::string::npos);
        }
        const Run b = run(d, 4, follow);
        const auto dv = first_divergence(a.crc, b.crc);
        CHECK(!dv.diverged && b.trace == a.trace && b.end_frame == a.end_frame);
    }
}

// L1 systems t06 (legacy docs/re/BATTLE_TRANSITIONS.md §3.1a item 1, legacy docs/re/TSW_PLANET_DESTROY.md §8; probe 2026-10-31):
// only victory-relevant types keep a side alive. The test types set Victory_Relevant Yes, L1_Death_Star sets none of the
// three flags (like Death_Star_II). After the planet kill and the hold release the Underworld (attacker) escort frigates
// die (the third one retreated at frame 2+5+90); with only the Death Star left the Empire (defender) wins all-destroyed,
// declared at the deaths 90 frames after the Hyperspace_Away (the 0xb test of the escorts' loss) and ended 210
// frames later, the Death Star alive and undamaged. 0 / 4 workers.
void test_tsw_lost(const Data& d) {
    const Run a = run(d, 0, 3);
    std::printf("  TSW lost: destroy %u first unheld %u kill %u (escorts %zu) end %u; Death Star alive %d health %.1f (start %.1f); %s\n",
                a.destroy_frame, a.first_unheld, a.kill_frame, a.escorts_killed, a.end_frame, a.ds_alive, static_cast<double>(a.ds_health),
                static_cast<double>(a.ds_health0), a.summary.c_str());
    CHECK(a.tsw_fired && a.planet_destroyed && a.ended);
    CHECK(a.first_unheld == a.destroy_frame + 10 + 40 + 1 && a.kill_frame == a.first_unheld && a.escorts_killed == 2);
    CHECK(a.end_frame == a.kill_frame + 90 + 210);
    CHECK(a.ds_alive && a.ds_health0 > 0.0f && a.ds_health == a.ds_health0);  // alive and undamaged
    CHECK(a.summary.find("winner Empire, victory all-destroyed") != std::string::npos);
    const Run b = run(d, 4, 3);
    const auto dv = first_divergence(a.crc, b.crc);
    CHECK(!dv.diverged && b.trace == a.trace && b.end_frame == a.end_frame);
}

void test_land(const Data& d) {
    const LandRun a = run_land(d, 0);
    std::printf("  land: fought %d; weather on %d advanced %d forced %d rain sight %d; bombardment refused-before-ready %d started %d hit %d "
                "ready again %d; bombing run started %d flew %d done %d; trace %016" PRIx64 "\n",
                a.fought, a.weather_on, a.weather_advanced, a.forced, a.rain_sight, a.refused_unavailable, a.bombard_started, a.bombard_hit,
                a.bombard_reset, a.run_started, a.bombers_flew, a.run_done, a.trace);
    CHECK(a.fought && a.weather_on && a.weather_advanced && a.forced && a.rain_sight && a.rain_hud);
    CHECK(a.rain_objective && a.clear_objective_none);  // #1347
    CHECK(a.refused_unavailable && a.bombard_started && a.bombard_hit && a.bombard_reset);
    CHECK(a.run_started && a.bombers_flew && a.run_done);
    CHECK(a.bombard_fed && a.run_fed);  // strike_starts names the bombardment and the run's first bomber
    CHECK(a.cam_none_before && a.cam_in_run && a.cam_none_after);  // #563 the battle cam's bombing-run query
    // #314 (0x52a110): salvo 0's seconds entry is 0 (no light); each of salvo 1's three shots makes one, with that
    // salvo's colour and intensity, at its impact point.
    CHECK(a.flashes.size() == 3);
    for (const TacticalBattle::BombardFlashEvent& e : a.flashes)
        CHECK(e.seconds == 2.0f && e.intensity == 0.4f && e.color.x == 1.0f && e.color.y == 0.2f && e.color.z == 0.2f);
    std::printf("  strike projectile: found %d same as catalog %d visuals aligned %d\n", a.strike_desc_found, a.strike_desc_same,
                a.strike_visuals_aligned);
    CHECK(a.strike_desc_found && a.strike_desc_same && a.strike_visuals_aligned);  // ref5 t01
    // Available = no wait; a finished run waits its interval again (ready := end frame + interval).
    std::printf("  bombing run wait: %u at start, %u after the run\n", a.run_wait_at_start, a.run_wait_after);
    CHECK(a.run_wait_at_start == 0 && a.run_wait_after > 0);
    const LandRun w = run_land(d, 4);
    CHECK(!first_divergence(a.crc, w.crc).diverged && a.trace == w.trace);
    // cu9g t02 (HUD_GAPS §9.3): the dial is full when ready, 0 on the start frame, partial during the run (the run
    // waits its interval, 3 s = 90 frames, plus the remaining flight), and just after the run starts a new sweep from 0.
    std::printf("  bombing run dial: before %.3f at start %.3f after %.3f; longest wait in run %u\n", static_cast<double>(a.dial_before),
                static_cast<double>(a.dial_at_start), static_cast<double>(a.dial_after), a.wait_in_run);
    CHECK(a.dial_before == 1.0f && a.dial_at_start == 0.0f);
    CHECK(a.dial_in_run_ok && a.dial_in_run_partial && a.wait_in_run >= 90);
    CHECK(a.dial_after >= 0.0f && a.dial_after < 1.0f);
    // Command 28 starts the run exactly as the direct call at the same frame; a second one while it runs is refused
    // AbilityNotReady (the app plays the error SFX), the defender has no record (NotAllowed).
    const LandRun c = run_land(d, 0, true);
    CHECK(c.run_started && c.bombers_flew && c.run_done);
    CHECK(c.cmd_none_for_defender && c.cmd_in_progress_refused);
    CHECK(!first_divergence(a.crc, c.crc).diverged && a.trace == c.trace);
    // #717 command 54 starts the bombardment exactly as the direct call; before ready it is refused AbilityNotReady, for
    // the defender (no record) NotAllowed, and while the strike runs AbilityNotReady.
    CHECK(c.bombard_started && c.bombard_hit && c.bombard_reset);
    CHECK(c.bombard_cmd_not_ready && c.bombard_cmd_defender && c.bombard_cmd_in_progress);
    // the pb_switch queries (0x528a10 / 0x5294d0): shown for the attacker's record only, the bar 0 on the first frame
    // (the record starts its interval there), 1 when ready, 0 at the strike's start and partial while it runs.
    std::printf("  bombard recharge: first %.3f ready %.3f at start %.3f partial %d\n", static_cast<double>(a.recharge_first),
                static_cast<double>(a.recharge_ready), static_cast<double>(a.recharge_at_start), a.recharge_partial);
    CHECK(a.bombard_shown && a.bombard_hidden_for_defender && a.bombard_ship);
    CHECK(a.recharge_first >= 0.0f && a.recharge_first < 0.1f && a.recharge_ready == 1.0f && a.recharge_at_start == 0.0f);
    CHECK(a.recharge_ok && a.recharge_partial);
}
// ---- Set_New_Environment / the typed environment pick (CU8F_T03_T05_RE §2.2, L1_S4_REMAINING §3.2) ----
// A land map with four environments (0 Rain_Test rain, 1 no scenario CLEAR, 2 Rain_Test rain, 3 "Cinematic" snow). The
// battle starts on the map's start index 0 (weather on). Frame 60: set_environment(1) -> the next service turns the weather
// off; frame 120: set_environment(2) -> restarted at phase 0; frame 150: save / load of the battle state keeps the index
// (hash unchanged); frame 180: set_environment(99) clamps to 3, -5 to 0; frame 240: the typed pick with a fake draw.
// 0 / 4 workers identical.
struct EnvRun {
    CrcLog crc;
    uint64_t trace = 0;
    bool fought = false, start_on = false, picked_ok = false, off_after_1 = false, sight_clear = false;
    bool restarted = false, saved = false, kept = false, clamped = false, typed = false, cinematic = false;
    uint32_t picked = 0;
};

terrain::MapData env_map() {
    terrain::MapData m = land_map();
    terrain::Environment clear, rain2, cine;
    clear.name = "Clear";
    clear.field_13 = 0;
    rain2.name = "Rain2";
    rain2.weather_effect = "Rain_Test";
    cine.name = "Cinematic";
    cine.field_13 = 2;
    m.environments.environments.push_back(clear);
    m.environments.environments.push_back(rain2);
    m.environments.environments.push_back(cine);
    return m;
}

EnvRun run_env(const Data& d, int32_t workers) {
    EnvRun out;
    jobs::JobSystem js(jobs::JobSystemConfig{workers});
    SimConfig cfg;
    cfg.seed = 11;
    cfg.players = 4;
    SimHost host(d.types, js, cfg);
    galactic::GalacticSetup s = make_setup(d);
    const uint32_t sq = type_of(d, "S10_Squad"), fr = type_of(d, "S10_Frigate"), bs = type_of(d, "L1_Bomber_Squadron");
    s.forces = {{0, 1, sq}, {1, 2, fr}, {1, 2, bs}, {1, 2, sq}, {1, 2, sq}};  // run_land's forces
    galactic::GalacticSim* gs = host.start_galactic(d.rules, std::move(s));
    CHECK(gs != nullptr);
    if (!gs) return out;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 6000;
    opt.battle.order_interval = 0;
    opt.battle.fog = false;
    opt.l1_factions = load_l1_factions(d.rules);
    auto wd = std::make_shared<tactical::combat::WeatherData>();
    CHECK(tactical::combat::load_weather_data(*d.files, *wd));
    opt.weather = wd;
    CampaignBattles battles(host, d.crules, *d.catalog,
                            [](const std::string& name, terrain::MapData& m) {
                                if (name != "L1_Land_B") return false;
                                m = env_map();
                                return true;
                            },
                            opt);
    CHECK(battles.attach());
    std::vector<objects::ObjectHandle> up;
    for (objects::ObjectHandle h : gs->planets()[2].surface)
        if (gs->store().owner(h) == 1) up.push_back(h);
    CHECK(gs->launch_units(1, 2, up) == commands::RejectReason::None);
    const std::vector<uint32_t> uf = gs->fleets_at(2, 1);
    CHECK(!uf.empty());
    if (!uf.empty()) CHECK(gs->move_fleet(1, uf[0], 1) == commands::RejectReason::None);
    bool invaded = false;
    StateHasher trace;
    objects::ObjectId unit = objects::kNoObjectId;
    uint32_t last_frame = 0;
    for (uint64_t t = 0; t < 6000 && last_frame < 260; ++t) {
        host.tick_once();
        if (!invaded && host.modes().depth() == 1) {
            const std::vector<uint32_t> f = gs->fleets_at(1, 1);
            if (!f.empty() && !gs->fleets()[f[0]].moving) {
                CHECK(gs->invade(1, 1, {}) == commands::RejectReason::None);
                invaded = true;
            }
        }
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm || b->finished()) continue;
        out.fought = true;
        const uint32_t f = b->frame();
        last_frame = f;
        if (f == 1) {
            // the map-load pick over 4 records (3 = "Cinematic" -> 0); the weather follows the picked one
            // (Rain_Test on 0 / 2, none on 1 "Clear").
            out.picked = b->environment_index();
            out.picked_ok = out.picked < 3;
            out.start_on = b->weather().active() == (out.picked != 1);
            const objects::ObjectStore& st = tm->primary();
            for (const objects::ObjectHandle h : st.owned_by(1))
                if (st.alive(h) && b->combat().has_unit(st.id(h))) {
                    unit = st.id(h);
                    break;
                }
        }
        if (f == 60) CHECK(b->set_environment(1) && b->environment_index() == 1 && b->weather().active() == (out.picked != 1));  // until the next service
        if (f == 61) {
            out.off_after_1 = !b->weather().active();
            out.sight_clear = unit != objects::kNoObjectId && b->weather_sight_modifier(unit) == 1.0f;
        }
        if (f == 120) CHECK(b->set_environment(2));
        if (f == 121) out.restarted = b->weather().active() && b->weather().phase_index() == 0 && b->environment_index() == 2;
        if (f == 150) {
            StateHasher h0;
            b->hash(h0);
            ByteWriter w;
            b->write_part(TacticalBattle::SavePart::State, w);
            ByteReader r(w.bytes());
            const bool ok = b->read_part(TacticalBattle::SavePart::State, r);
            b->finalize_load();  // #952: as SimHost::load's finalize step after the chunks
            StateHasher h1;
            b->hash(h1);
            // the index is not saved; a load takes the map's start index (0) without a draw, the saved
            // weather stays (bound to it: no restart at the next tick).
            out.saved = ok && h0.digest() == h1.digest() && b->environment_index() == 0;
        }
        if (f == 151) {
            bool started = false;
            for (const tactical::combat::WeatherEvent& e : b->weather().events())
                started = started || e.kind == tactical::combat::WeatherEvent::Kind::Started;
            out.kept = b->environment_index() == 0 && b->weather().active() && !started;
        }
        if (f == 180) out.clamped = b->set_environment(99) && b->environment_index() == 3 && b->set_environment(-5) && b->environment_index() == 0;
        if (f == 200) {  // Set_Cinematic_Environment - the "Cinematic" record (3), then back; repeats change nothing
            const uint32_t before = b->environment_index();
            out.cinematic = b->set_cinematic_environment(true) && b->environment_index() == 3 && !b->set_cinematic_environment(true) &&
                            b->set_cinematic_environment(false) && b->environment_index() == before && !b->set_cinematic_environment(false);
        }
        if (f == 240) {  // vf27 on a scratch stream (the draws are checked against a copy)
            SimRng r(0x1234u), ref(0x1234u);
            const uint32_t k1 = ref.range_int(0, 1) == 0 ? 0u : 2u;  // rain (type 1): {0, 2}, one int(0, 1)
            bool ok = b->set_environment_of_weather_type(1, r) && b->environment_index() == k1 && r == ref;
            ok = ok && b->set_environment_of_weather_type(0, r) && b->environment_index() == 1 && r == ref;  // clear: {1}, no draw
            const int32_t k3 = ref.range_int(0, 3);  // type 7 > 4: vf26 over all 4, 3 = Cinematic -> 0
            ok = ok && b->set_environment_of_weather_type(7, r) && b->environment_index() == (k3 == 3 ? 0u : static_cast<uint32_t>(k3)) && r == ref;
            const int32_t k4 = ref.range_int(0, 3);  // type 3: no record -> vf26
            ok = ok && b->set_environment_of_weather_type(3, r) && b->environment_index() == (k4 == 3 ? 0u : static_cast<uint32_t>(k4)) && r == ref;
            out.typed = ok;
        }
        trace.u32(f);
        trace.u32(b->environment_index());
        trace.boolean(b->weather().active());
        trace.u32(b->weather().phase_index());
        trace.f32(b->weather().intensity());
    }
    out.trace = trace.digest();
    out.crc = host.crc_log();
    return out;
}

// 0x277030 on its own (CU8G_T02_ENV_PICK_RE §1).
void test_environment_pick() {
    auto set = [](std::initializer_list<const char*> names) {
        terrain::EnvironmentSet e;
        for (const char* n : names) {
            terrain::Environment r;
            r.name = n;
            e.environments.push_back(r);
        }
        return e;
    };
    SimRng r(99u), ref(99u);
    CHECK(TacticalBattle::pick_environment(set({}), r) == 0 && r == ref);             // [port] n = 0: no draw
    CHECK(TacticalBattle::pick_environment(set({"Cinematic"}), r) == 0 && r == ref);  // n = 1: no draw, no skip
    bool all_ok = true, saw0 = false, saw1 = false;
    for (int i = 0; i < 64; ++i) {
        // Kuat: ("Environment 1", "Cinematic") always ends on 0, one draw each.
        all_ok = all_ok && TacticalBattle::pick_environment(set({"Environment 1", "Cinematic"}), r) == 0;
        ref.range_int(0, 1);
        all_ok = all_ok && r == ref;
        // Case-sensitive: "cinematic" is an ordinary record.
        const uint32_t k = TacticalBattle::pick_environment(set({"A", "cinematic"}), r);
        all_ok = all_ok && k == static_cast<uint32_t>(ref.range_int(0, 1)) && r == ref;
        saw0 = saw0 || k == 0;
        saw1 = saw1 || k == 1;
        // No re-check: a Cinematic after a Cinematic is taken.
        const int32_t d = ref.range_int(0, 2);
        const uint32_t want = d == 0 ? 1u : 2u;
        all_ok = all_ok && TacticalBattle::pick_environment(set({"Cinematic", "Cinematic", "B"}), r) == want && r == ref;
    }
    std::printf("  environment pick: ok %d both %d\n", all_ok, saw0 && saw1);
    CHECK(all_ok && saw0 && saw1);
}

void test_environment(const Data& d) {
    const EnvRun a = run_env(d, 0);
    std::printf("  environment: fought %d picked %u (ok %d) start on %d; off after 1 %d sight 1 %d; restarted %d; save %d kept %d; "
                "clamp %d; typed %d; trace %016" PRIx64 "\n",
                a.fought, a.picked, a.picked_ok, a.start_on, a.off_after_1, a.sight_clear, a.restarted, a.saved, a.kept,
                a.clamped, a.typed, a.trace);
    CHECK(a.fought && a.picked_ok && a.start_on);
    CHECK(a.off_after_1 && a.sight_clear && a.restarted && a.saved && a.kept && a.clamped && a.typed && a.cinematic);
    const EnvRun w = run_env(d, 4);
    CHECK(!first_divergence(a.crc, w.crc).diverged && a.trace == w.trace);
}

// ---- the MoveToPosition switch-locomotor bit through order_move, weapons suspended on the jetpack ----
// (MOVEMENT §3.1.1 step 6 / §6.2) A Uses_Multiple_Locomotors trooper (WALK primary, JETPACK secondary, a blaster) is ordered
// with the switch bit next to an enemy trooper: it swaps, flies and lands, then swaps back to WALK. While on the jetpack
// the combat flag kUnitWeaponsSuspended mirrors the active locomotor and it fires nothing; back on WALK it fires again.
// S7 t15 A1: the swap back raises "unit ability finished" (signal 0x29) for the jet trooper in the tick its flag clears.
struct JetRun {
    bool fought = false, ordered = false, mirror = true, flew = false, landed = false, other_walks = true;
    bool current_projectile = false;
    uint32_t shots_flying = 0, shots_after = 0, suspended_frames = 0;
    uint32_t ability_finished = 0, finished_at_clear = 0;  // the jet's signals; those in the tick its flag cleared
    uint32_t forced_frame = 0, signal_frame = 0;  // the host-side swap back (after that battle frame) / the signal's frame
    CrcLog crc;
};

// force_back: after the first airborne frame the test swaps the trooper back to WALK outside the movement tick (as
// a host-side swap back would, MOVEMENT §3.1.1 callers); the next tick reports signal 0x29 once and clears the flag.
JetRun run_jet(const Data& d, int32_t workers, bool force_back = false) {
    JetRun out;
    jobs::JobSystem js(jobs::JobSystemConfig{workers});
    SimConfig cfg;
    cfg.seed = 11;
    cfg.players = 4;
    SimHost host(d.types, js, cfg);
    galactic::GalacticSetup s = make_setup(d);
    const uint32_t sq = type_of(d, "S10_Squad"), fr = type_of(d, "S10_Frigate"), jsq = type_of(d, "L1_Jet_Squad");
    s.forces = {{0, 1, sq}, {1, 2, fr}, {1, 2, jsq}};
    galactic::GalacticSim* gs = host.start_galactic(d.rules, std::move(s));
    CHECK(gs != nullptr);
    if (!gs) return out;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 3000;
    opt.battle.order_interval = 0;
    opt.battle.fog = false;
    CampaignBattles battles(host, d.crules, *d.catalog,
                            [](const std::string& name, terrain::MapData& m) {
                                if (name != "L1_Land_B") return false;
                                m = land_map();
                                return true;
                            },
                            opt);
    CHECK(battles.attach());
    std::vector<objects::ObjectHandle> up;
    for (objects::ObjectHandle h : gs->planets()[2].surface)
        if (gs->store().owner(h) == 1) up.push_back(h);
    CHECK(gs->launch_units(1, 2, up) == commands::RejectReason::None);
    const std::vector<uint32_t> uf = gs->fleets_at(2, 1);
    CHECK(!uf.empty());
    if (!uf.empty()) CHECK(gs->move_fleet(1, uf[0], 1) == commands::RejectReason::None);
    bool invaded = false;
    const auto jet_t = static_cast<objects::TypeIndex>(type_of(d, "L1_Jet_Trooper"));
    objects::ObjectId jet = objects::kNoObjectId, other = objects::kNoObjectId;
    std::vector<uint32_t> seen;  // projectile serials of the jet trooper
    bool was_suspended = false;
    for (uint64_t t = 0; t < 6000; ++t) {
        host.tick_once();
        if (!invaded && host.modes().depth() == 1) {
            const std::vector<uint32_t> f = gs->fleets_at(1, 1);
            if (!f.empty() && !gs->fleets()[f[0]].moving) invaded = gs->invade(1, 1, {}) == commands::RejectReason::None;
        }
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm) {
            if (out.fought) break;
            continue;
        }
        out.fought = true;
        objects::ObjectStore& st = tm->primary();
        const uint32_t f = b->frame();
        if (f == 1) {
            for (const objects::ObjectHandle h : st.owned_by(1))
                if (st.alive(h) && st.type(h) == jet_t && b->combat().has_unit(st.id(h))) (jet == objects::kNoObjectId ? jet : other) = st.id(h);
            Vec3 enemy{};
            bool found = false;
            for (const objects::ObjectHandle h : st.owned_by(0))
                if (!found && st.alive(h) && b->combat().has_unit(st.id(h))) {
                    enemy = st.position(h);
                    found = true;
                }
            CHECK(jet != objects::kNoObjectId && other != objects::kNoObjectId && found);
            if (jet == objects::kNoObjectId || !found) break;
            // S8 t12 (d): Get_Current_Projectile_Type = Projectile_Types[weapon index 0]; a unit without the list: nothing
            out.current_projectile = b->current_projectile(jet) == static_cast<objects::TypeIndex>(type_of(d, "L1_Laser_Proj"));
            const objects::ObjectId ids[] = {jet};
            out.ordered = b->order_move(*tm, 1, ids, enemy.x + 80.0f, enemy.y, host.random().synced(), tactical::movement::kNoFacing,
                                        false, false, 0, true) == commands::RejectReason::None;
            out.ordered = out.ordered && b->movement().view(jet).secondary_locomotor;  // swapped at once (§6.2)
            continue;  // the combat flag follows at the next tick, before its combat phase
        }
        if (jet == objects::kNoObjectId || !b->combat().has_unit(jet)) continue;
        const tactical::movement::UnitView v = b->movement().view(jet);
        const bool suspended = (b->combat().flags(jet) & tactical::combat::kUnitWeaponsSuspended) != 0;
        out.mirror = out.mirror && suspended == v.secondary_locomotor;
        if (suspended) ++out.suspended_frames;
        for (const objects::ObjectId e : b->records().ability_finished_events())
            if (e == jet) {
                ++out.ability_finished;
                out.finished_at_clear += was_suspended && !suspended ? 1u : 0u;
                if (out.signal_frame == 0) out.signal_frame = f;
            }
        was_suspended = suspended;
        if (force_back && out.forced_frame == 0 && suspended && v.airborne) {
            out.forced_frame = f;
            CHECK(const_cast<tactical::movement::MovementSystem&>(b->movement()).use_secondary_locomotor(jet, false));
        }
        out.flew = out.flew || v.airborne;
        if (out.flew && !v.secondary_locomotor && !out.landed) out.landed = v.locomotor == tactical::movement::LocomotorKind::Default;
        out.other_walks = out.other_walks && !b->movement().view(other).secondary_locomotor &&
                          (b->combat().flags(other) & tactical::combat::kUnitWeaponsSuspended) == 0;
        for (size_t i = 0; i < b->combat().projectile_count(); ++i) {
            const tactical::combat::ProjectileView p = b->combat().projectile(i);
            if (p.shooter != jet || std::find(seen.begin(), seen.end(), p.serial) != seen.end()) continue;
            seen.push_back(p.serial);
            if (suspended) ++out.shots_flying;
            else if (out.landed) ++out.shots_after;
        }
        if (out.landed && out.shots_after > 0) break;
    }
    out.crc = host.crc_log();
    return out;
}

// ---- object-script spawns of types outside the battle tables, script Take_Damage ----
// An object script's Spawn_Unit of a type no participant brought (L1_Scout, the company L1_Deploy_Squad) used to make a
// store prop (no combat, movement, AI). TacticalBattle::script_spawn / script_spawn_company extend the battle tables and
// make battle units: combat + movement registered, a move order of the owner accepted, the company's members contained
// in its TEAM. script_damage is damage kind 0 through combat (passes invulnerability; Set_Cannot_Be_Killed holds at the
// floor) and processes the kill at once.
struct ScriptSpawnRun {
    bool fought = false, scout_unit = false, scout_moves = false, company_units = false, company_moves = false;
    bool held = false, killed = false, scout_moved = false;
    uint32_t members = 0;
    CrcLog crc;
};

ScriptSpawnRun run_script_spawn(const Data& d, int32_t workers) {
    ScriptSpawnRun out;
    jobs::JobSystem js(jobs::JobSystemConfig{workers});
    SimConfig cfg;
    cfg.seed = 12;
    cfg.players = 4;
    SimHost host(d.types, js, cfg);
    galactic::GalacticSetup s = make_setup(d);
    const uint32_t sq = type_of(d, "S10_Squad"), fr = type_of(d, "S10_Frigate");
    s.forces = {{0, 1, sq}, {1, 2, fr}, {1, 2, sq}};
    galactic::GalacticSim* gs = host.start_galactic(d.rules, std::move(s));
    CHECK(gs != nullptr);
    if (!gs) return out;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 3000;
    opt.battle.order_interval = 0;
    opt.battle.fog = false;
    CampaignBattles battles(host, d.crules, *d.catalog,
                            [](const std::string& name, terrain::MapData& m) {
                                if (name != "L1_Land_B") return false;
                                m = land_map();
                                return true;
                            },
                            opt);
    CHECK(battles.attach());
    std::vector<objects::ObjectHandle> up;
    for (objects::ObjectHandle h : gs->planets()[2].surface)
        if (gs->store().owner(h) == 1) up.push_back(h);
    CHECK(gs->launch_units(1, 2, up) == commands::RejectReason::None);
    const std::vector<uint32_t> uf = gs->fleets_at(2, 1);
    CHECK(!uf.empty());
    if (!uf.empty()) CHECK(gs->move_fleet(1, uf[0], 1) == commands::RejectReason::None);
    bool invaded = false;
    const auto scout_t = static_cast<objects::TypeIndex>(type_of(d, "L1_Scout"));
    const auto squad_t = static_cast<objects::TypeIndex>(type_of(d, "L1_Deploy_Squad"));
    const auto member_t = static_cast<objects::TypeIndex>(type_of(d, "L1_Deploy_Trooper"));
    const auto team_sq_t = static_cast<objects::TypeIndex>(type_of(d, "L1_Team_Squad"));
    const auto team_member_t = static_cast<objects::TypeIndex>(type_of(d, "L1_Team_Trooper"));
    const auto team_t = static_cast<objects::TypeIndex>(type_of(d, "L1_Team"));
    objects::ObjectId scout = objects::kNoObjectId;
    tactical::movement::V2 scout_from{};
    for (uint64_t t = 0; t < 6000; ++t) {
        host.tick_once();
        if (!invaded && host.modes().depth() == 1) {
            const std::vector<uint32_t> f = gs->fleets_at(1, 1);
            if (!f.empty() && !gs->fleets()[f[0]].moving) invaded = gs->invade(1, 1, {}) == commands::RejectReason::None;
        }
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm) {
            if (out.fought) break;
            continue;
        }
        out.fought = true;
        objects::ObjectStore& st = tm->primary();
        const uint32_t f = b->frame();
        if (f == 1) {
            Vec3 at{};
            bool found = false;
            for (const objects::ObjectHandle h : st.owned_by(1))
                if (!found && st.alive(h) && b->combat().has_unit(st.id(h))) {
                    at = st.position(h);
                    found = true;
                }
            CHECK(found);
            if (!found) break;
            objects::SpawnParams p;
            p.type = scout_t;
            p.owner = 1;
            p.position = Vec3{at.x + 20.0f, at.y, at.z};
            p.facing = Vec3{1.0f, 0.0f, 0.0f};
            const objects::ObjectHandle sh = b->script_spawn(*tm, p);
            scout = sh ? st.id(sh) : objects::kNoObjectId;
            out.scout_unit = sh && st.type(sh) == scout_t && b->combat().has_unit(scout) && b->movement().has_unit(scout);
            if (!out.scout_unit) break;
            scout_from = b->movement().view(scout).pos;
            const objects::ObjectId ids[] = {scout};
            out.scout_moves = b->order_move(*tm, 1, ids, scout_from.x + 60.0f, scout_from.y, host.random().synced()) ==
                              commands::RejectReason::None;
            // A company without Create_Team: two members, the first returned; with Create_Team + Create_Team_Type: two
            // members and their L1_Team ability container, which is returned.
            auto company = [&](objects::TypeIndex ct, objects::TypeIndex mt, float dy, bool team) {
                p.type = ct;
                p.position = Vec3{at.x, at.y + dy, at.z};
                const objects::ObjectHandle ch = b->script_spawn_company(*tm, p);
                std::vector<objects::ObjectId> mids;
                for (const objects::ObjectHandle h : st.owned_by(1))
                    if (st.alive(h) && st.type(h) == mt && b->combat().has_unit(st.id(h)) && b->movement().has_unit(st.id(h)))
                        mids.push_back(st.id(h));
                out.members += static_cast<uint32_t>(mids.size());
                bool ok = ch && mids.size() == 2;
                if (team) ok = ok && st.type(ch) == team_t && alamo::sim::TacticalBattleTestAccess::abilities(*b).has_object(st.id(ch));  // the ability TEAM container
                else ok = ok && (st.id(ch) == mids[0] || st.id(ch) == mids[1]);
                out.company_units = out.company_units && ok;
                out.company_moves = out.company_moves && !mids.empty() &&
                                    b->order_move(*tm, 1, mids, at.x + 60.0f, at.y + dy, host.random().synced()) == commands::RejectReason::None;
            };
            out.company_units = out.company_moves = true;
            company(squad_t, member_t, 30.0f, false);
            company(team_sq_t, team_member_t, -30.0f, true);
            continue;
        }
        if (scout == objects::kNoObjectId) continue;
        if (f == 120) {
            out.scout_moved = b->combat().has_unit(scout) && b->movement().view(scout).pos.x > scout_from.x + 1.0f;
            // Cannot-be-killed holds at the floor; then a kill through combat, processed at once (no combat unit left).
            out.held = b->script_damage(*tm, scout, 1.0e7f, true) && b->combat().has_unit(scout) && b->combat().alive(scout);
            out.killed = b->script_damage(*tm, scout, 1.0e7f, false) && !st.alive(st.find(scout));
        }
        if (f >= 200) break;
    }
    out.crc = host.crc_log();
    return out;
}

void test_script_spawn(const Data& d) {
    const ScriptSpawnRun a = run_script_spawn(d, 0);
    std::printf("  script spawn: fought %d; scout unit %d ordered %d moved %d; companies %d (%u members) ordered %d; "
                "cannot-die held %d, killed %d\n",
                a.fought, a.scout_unit, a.scout_moves, a.scout_moved, a.company_units, a.members, a.company_moves, a.held, a.killed);
    CHECK(a.fought && a.scout_unit && a.scout_moves && a.scout_moved);
    CHECK(a.company_units && a.company_moves);
    CHECK(a.held && a.killed);
    const ScriptSpawnRun w = run_script_spawn(d, 4);
    CHECK(!first_divergence(a.crc, w.crc).diverged);
}

// ---- the Lua object-state setters change the sim ----
// Prevent_All_Fire (no targeting / weapons), Suspend_Locomotor (speed factor 0), Override_Max_Speed (the speed cap) and
// Set_Cannot_Be_Killed (the combat death gate) reach the battle through TacticalBattle::set_script_unit_control. The test
// hooks every unit of player 1 (what a bridge's ScriptObjectState answers), orders them a march on the enemy, counts the
// projectiles they fire, measures how far they moved by frame 120 and kills them by script damage at frame 280.
enum class CtlMode { Baseline, NoFire, Suspend, SlowCap, CannotDie, Limbo, OppFire };
struct CtlRun {
    bool fought = false;
    uint32_t units = 0, shots = 0, survivors = 0;
    float moved = 0.0f;  // summed displacement of the player 1 units at frame 120
    CrcLog crc;
};

CtlRun run_script_control(const Data& d, int32_t workers, CtlMode mode) {
    CtlRun out;
    jobs::JobSystem js(jobs::JobSystemConfig{workers});
    SimConfig cfg;
    cfg.seed = 12;
    cfg.players = 4;
    SimHost host(d.types, js, cfg);
    galactic::GalacticSetup s = make_setup(d);
    const uint32_t sq = type_of(d, "L1_Jet_Squad"), fr = type_of(d, "S10_Frigate"), esq = type_of(d, "S10_Squad");
    s.forces = {{0, 1, esq}, {1, 2, fr}, {1, 2, sq}};
    galactic::GalacticSim* gs = host.start_galactic(d.rules, std::move(s));
    CHECK(gs != nullptr);
    if (!gs) return out;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 3000;
    opt.battle.order_interval = 0;
    opt.battle.fog = false;
    CampaignBattles battles(host, d.crules, *d.catalog,
                            [](const std::string& name, terrain::MapData& m) {
                                if (name != "L1_Land_B") return false;
                                m = land_map();
                                return true;
                            },
                            opt);
    CHECK(battles.attach());
    std::vector<objects::ObjectHandle> up;
    for (objects::ObjectHandle h : gs->planets()[2].surface)
        if (gs->store().owner(h) == 1) up.push_back(h);
    CHECK(gs->launch_units(1, 2, up) == commands::RejectReason::None);
    const std::vector<uint32_t> uf = gs->fleets_at(2, 1);
    CHECK(!uf.empty());
    if (!uf.empty()) CHECK(gs->move_fleet(1, uf[0], 1) == commands::RejectReason::None);
    bool invaded = false;
    std::vector<objects::ObjectId> mine;
    std::vector<tactical::movement::V2> from;
    std::vector<uint32_t> seen;
    int key = 0;
    for (uint64_t t = 0; t < 6000; ++t) {
        host.tick_once();
        if (!invaded && host.modes().depth() == 1) {
            const std::vector<uint32_t> f = gs->fleets_at(1, 1);
            if (!f.empty() && !gs->fleets()[f[0]].moving) invaded = gs->invade(1, 1, {}) == commands::RejectReason::None;
        }
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm) {
            if (out.fought) break;
            continue;
        }
        out.fought = true;
        objects::ObjectStore& st = tm->primary();
        const uint32_t f = b->frame();
        if (f == 1) {
            for (const objects::ObjectHandle h : st.owned_by(1))
                if (st.alive(h) && b->combat().has_unit(st.id(h)) && b->movement().has_unit(st.id(h))) mine.push_back(st.id(h));
            out.units = static_cast<uint32_t>(mine.size());
            CHECK(!mine.empty());
            if (mine.empty()) break;
            std::sort(mine.begin(), mine.end());
            for (const objects::ObjectId id : mine) from.push_back(b->movement().view(id).pos);
            const std::vector<objects::ObjectId> set = mine;
            if (mode != CtlMode::Baseline)
                b->set_script_unit_control(&key, [set, mode](objects::ObjectId id) {
                    TacticalBattle::ScriptUnitControl c;
                    if (!std::binary_search(set.begin(), set.end(), id)) return c;
                    c.no_fire = mode == CtlMode::NoFire;
                    c.loco_suspended = mode == CtlMode::Suspend;
                    c.cannot_die = mode == CtlMode::CannotDie;
                    c.limbo = mode == CtlMode::Limbo;
                    c.max_speed = mode == CtlMode::SlowCap ? 0.05f : -1.0f;
                    return c;
                });
            if (mode == CtlMode::OppFire)  // Prevent_Opportunity_Fire (the incognito bit): no auto-acquire, not acquired
                for (const objects::ObjectId id : mine) b->script_opportunity_fire(id, true);
            Vec3 enemy{};  // march on the first enemy unit, so the unhooked units get in range and fire
            for (const objects::ObjectHandle h : st.owned_by(0))
                if (st.alive(h) && b->combat().has_unit(st.id(h))) {
                    enemy = st.position(h);
                    break;
                }
            // cmb1 t03 (BKR1 Q8 [H]): an attack-move - a land unit on a plain Move_To under way scans nothing (cube 0)
            CHECK(b->order_move(*tm, 1, mine, enemy.x, enemy.y, host.random().synced(), tactical::movement::kNoFacing, true) ==
                  commands::RejectReason::None);
            continue;
        }
        if (mine.empty()) continue;
        for (size_t i = 0; i < b->combat().projectile_count(); ++i) {
            const tactical::combat::ProjectileView p = b->combat().projectile(i);
            if (!std::binary_search(mine.begin(), mine.end(), p.shooter) || std::find(seen.begin(), seen.end(), p.serial) != seen.end()) continue;
            seen.push_back(p.serial);
            ++out.shots;
        }
        if (f == 280) {  // after the measurements; a kill through combat (kind 0, not "cannot die" by itself): the hooked units hold at the floor
            for (const objects::ObjectId id : mine)
                if (b->combat().has_unit(id)) (void)b->script_damage(*tm, id, 1.0e7f, false);
        }
        if (f == 120) {
            for (size_t i = 0; i < mine.size(); ++i) {
                if (!b->movement().has_unit(mine[i])) continue;
                const tactical::movement::V2 p = b->movement().view(mine[i]).pos;
                out.moved += std::hypot(p.x - from[i].x, p.y - from[i].y);
            }
        }
        if (f >= 300) {
            for (const objects::ObjectId id : mine)
                if (b->combat().has_unit(id) && b->combat().alive(id)) ++out.survivors;
            break;
        }
    }
    out.crc = host.crc_log();
    return out;
}

void test_script_control(const Data& d) {
    const CtlRun base = run_script_control(d, 0, CtlMode::Baseline);
    const CtlRun nof = run_script_control(d, 0, CtlMode::NoFire);
    const CtlRun sus = run_script_control(d, 0, CtlMode::Suspend);
    const CtlRun slow = run_script_control(d, 0, CtlMode::SlowCap);
    const CtlRun cnd = run_script_control(d, 0, CtlMode::CannotDie);
    const CtlRun lim = run_script_control(d, 0, CtlMode::Limbo);
    const CtlRun opp = run_script_control(d, 0, CtlMode::OppFire);
    std::printf("  script control: units %u; shots base %u nofire %u; moved base %.1f suspend %.2f slowcap %.2f; "
                "survivors base %u cannot-die %u\n",
                base.units, base.shots, nof.shots, static_cast<double>(base.moved), static_cast<double>(sus.moved),
                static_cast<double>(slow.moved), base.survivors, cnd.survivors);
    CHECK(base.fought && base.units > 0);
    CHECK(base.shots > 0 && nof.shots == 0);              // Prevent_All_Fire: no projectile leaves a hooked unit
    CHECK(base.moved > 5.0f && sus.moved < 0.01f);        // Suspend_Locomotor: no displacement
    CHECK(slow.moved < base.moved * 0.5f);                // Override_Max_Speed: the cap slows the move
    CHECK(base.survivors == 0 && cnd.survivors == cnd.units);  // Set_Cannot_Be_Killed: script damage (combat gate) cannot kill
    std::printf("  script control: limbo shots %u survivors %u; opportunity-fire shots %u survivors %u\n", lim.shots, lim.survivors, opp.shots, opp.survivors);
    CHECK(lim.shots == 0 && lim.survivors == lim.units);  // Set_In_Limbo: no auto-acquire, takes no damage
    CHECK(opp.shots == 0);                                // Prevent_Opportunity_Fire: the flagged units open no fire
    for (const int32_t w : {1, 4}) {  // worker counts: the hooked runs match the single-thread CRC log
        CHECK(!first_divergence(nof.crc, run_script_control(d, w, CtlMode::NoFire).crc).diverged);
        CHECK(!first_divergence(slow.crc, run_script_control(d, w, CtlMode::SlowCap).crc).diverged);
        CHECK(!first_divergence(lim.crc, run_script_control(d, w, CtlMode::Limbo).crc).diverged);
    }
}

void test_jet(const Data& d) {
    const JetRun a = run_jet(d, 0);
    std::printf("  jetpack: fought %d ordered %d flew %d landed %d mirror %d suspended %u frames, shots in flight %u, after %u\n",
                a.fought, a.ordered, a.flew, a.landed, a.mirror, a.suspended_frames, a.shots_flying, a.shots_after);
    CHECK(a.fought && a.ordered && a.flew && a.landed && a.mirror && a.other_walks);
    CHECK(a.suspended_frames > 30 && a.shots_flying == 0 && a.shots_after > 0);
    CHECK(a.ability_finished == 1 && a.finished_at_clear == 1);
    CHECK(a.current_projectile);
    const JetRun w = run_jet(d, 4);
    CHECK(!first_divergence(a.crc, w.crc).diverged && w.suspended_frames == a.suspended_frames && w.ability_finished == 1);
    // a swap back outside the movement tick is reported once, in the first tick after it, with the flag cleared.
    const JetRun fb = run_jet(d, 0, true);
    std::printf("  jetpack forced swap back after frame %u: signal at frame %u (%u signals), mirror %d\n", fb.forced_frame,
                fb.signal_frame, fb.ability_finished, fb.mirror);
    CHECK(fb.forced_frame > 0 && fb.signal_frame == fb.forced_frame + 1 && fb.ability_finished == 1 && fb.finished_at_clear == 1);
    CHECK(fb.mirror && fb.shots_flying == 0);
}

// ---- DEPLOY raises "unit ability finished" (signal 0x29) at the deploy completion ----
// (AI_TACTICAL §7.3.3 item 3) A deploy squad is ordered DEPLOY on, then off: each deploy / undeploy clip end raises 0x29
// once for the trooper (oi_deploy_sync from the movement deploy events; the trooper has no deploy clip, so the
// clip ends in the next tick) and only then is the ability active / inactive; a second DEPLOY on while deployed changes
// nothing and raises nothing.
struct DeployRun {
    bool fought = false, deployed = false, undeployed = false, repeat_refused = false;
    // #57 t01 (`pad`): the unit is also a build pad (L1_MDU_Trooper, an MDU stand-in); something is built on it once it is
    // deployed (unless `build` is off: the control run), and the accepted undeploy request finds it still deployed
    // (Deploy(false)'s pad blocker, TacticalBattle::pad_occupied)
    bool pad_built = false, pad_held = false, off_accepted = false;
    uint32_t on_frame = 0, off_frame = 0, signals = 0, signal_on = 0, signal_off = 0, other_signals = 0;
    uint32_t deployed_at = 0, undeployed_at = 0;  // the frames Is_Active flipped (the clip ends)
    // #539: the battle's formation-leave hook (DEPLOY's leave, the battle AI's follow drop) - calls for the unit / others
    uint32_t left = 0, left_other = 0;
};
DeployRun run_deploy(const Data& d, bool pad = false, bool build = true) {
    DeployRun out;
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 11;
    cfg.players = 4;
    SimHost host(d.types, js, cfg);
    galactic::GalacticSetup s = make_setup(d);
    const uint32_t sq = type_of(d, "S10_Squad"), fr = type_of(d, "S10_Frigate"), dsq = type_of(d, pad ? "L1_MDU_Squad" : "L1_Deploy_Squad");
    s.forces = {{0, 1, sq}, {1, 2, fr}, {1, 2, dsq}};
    galactic::GalacticSim* gs = host.start_galactic(d.rules, std::move(s));
    CHECK(gs != nullptr);
    if (!gs) return out;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 3000;
    opt.battle.order_interval = 0;
    opt.battle.fog = false;
    CampaignBattles battles(host, d.crules, *d.catalog,
                            [](const std::string& name, terrain::MapData& m) {
                                if (name != "L1_Land_B") return false;
                                m = land_map();
                                return true;
                            },
                            opt);
    CHECK(battles.attach());
    std::vector<objects::ObjectHandle> up;
    for (objects::ObjectHandle h : gs->planets()[2].surface)
        if (gs->store().owner(h) == 1) up.push_back(h);
    CHECK(gs->launch_units(1, 2, up) == commands::RejectReason::None);
    const std::vector<uint32_t> uf = gs->fleets_at(2, 1);
    CHECK(!uf.empty());
    if (!uf.empty()) CHECK(gs->move_fleet(1, uf[0], 1) == commands::RejectReason::None);
    bool invaded = false;
    const auto dep_t = static_cast<objects::TypeIndex>(type_of(d, pad ? "L1_MDU_Trooper" : "L1_Deploy_Trooper"));
    const auto uc_t = static_cast<objects::TypeIndex>(type_of(d, "L1_UC_Turret"));
    objects::ObjectId dep = objects::kNoObjectId;
    namespace ab = tactical::abilities;
    for (uint64_t t = 0; t < 6000; ++t) {
        host.tick_once();
        if (!invaded && host.modes().depth() == 1) {
            const std::vector<uint32_t> f = gs->fleets_at(1, 1);
            if (!f.empty() && !gs->fleets()[f[0]].moving) invaded = gs->invade(1, 1, {}) == commands::RejectReason::None;
        }
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm) {
            if (out.fought) break;
            continue;
        }
        out.fought = true;
        objects::ObjectStore& st = tm->primary();
        const uint32_t f = b->frame();
        if (dep != objects::kNoObjectId && out.on_frame != 0 && b->combat().has_unit(dep)) {  // the clip ends: Is_Active flips
            const bool act = alamo::sim::TacticalBattleTestAccess::abilities(*b).is_active(dep, ab::kDeploy);
            if (act && out.deployed_at == 0) out.deployed_at = f;
            if (out.off_frame != 0 && !act && out.undeployed_at == 0) out.undeployed_at = f;
        }
        for (const objects::ObjectId e : b->records().ability_finished_events()) {
            if (e != dep) {
                ++out.other_signals;
                continue;
            }
            ++out.signals;
            if (out.deployed_at != 0 && f == out.deployed_at) ++out.signal_on;
            if (out.undeployed_at != 0 && f == out.undeployed_at) ++out.signal_off;
        }
        if (f == 1) {
            for (const objects::ObjectHandle h : st.owned_by(1))
                if (dep == objects::kNoObjectId && st.alive(h) && st.type(h) == dep_t && b->combat().has_unit(st.id(h))) dep = st.id(h);
            CHECK(dep != objects::kNoObjectId);
            if (dep == objects::kNoObjectId) break;
            b->set_formation_leave([&out, dep](objects::ObjectId id) { ++(id == dep ? out.left : out.left_other); });
        }
        if (dep == objects::kNoObjectId) continue;
        const objects::ObjectId ids[] = {dep};
        // with the Walk locomotor Is_Active(DEPLOY) follows the walk state (0x19 Deployed), so it is read after the
        // clip end (this model has no clip data: the clip ends in the next tick), not right after the request.
        if (f == 10) {  // applied in the next tick's ability phase: the signal is in frame 11's events
            out.deployed = alamo::sim::TacticalBattleTestAccess::abilities(*b).set_unit_ability_mode(ids, ab::kDeploy, true, f) == 1;
            out.on_frame = f;
        }
        if (f == 20) {
            out.deployed = out.deployed && alamo::sim::TacticalBattleTestAccess::abilities(*b).is_active(dep, ab::kDeploy);
            out.repeat_refused = alamo::sim::TacticalBattleTestAccess::abilities(*b).set_unit_ability_mode(ids, ab::kDeploy, true, f) == 0;
        }
        if (pad && build && f == 25) out.pad_built = b->pad_build(*tm, dep, uc_t, false) == 1;
        if (f == 30) {
            out.undeployed = alamo::sim::TacticalBattleTestAccess::abilities(*b).set_unit_ability_mode(ids, ab::kDeploy, false, f) == 1;
            out.off_accepted = out.undeployed;
            out.off_frame = f;
        }
        if (f == 40) {
            out.undeployed = out.undeployed && !alamo::sim::TacticalBattleTestAccess::abilities(*b).is_active(dep, ab::kDeploy);
            out.pad_held = b->movement().deploy_state(dep) == tactical::movement::LocoState::WalkDeployed;
        }
        if (f >= 60) break;
    }
    return out;
}

// s78n t10 review (TACTICAL_COMBAT §5.4.6 items 2, 4 and port spec items 2, 3): a Deploys walker with deployed extents
// (L1_Deploy_Wide: Custom_Hard 6 / 6, _Deployed 40 / 25) in a land battle, ordered DEPLOY on and off. In each Walk state
//   * its fog footprint 0x38de80 has half extents (6, 6) undeployed and while undeploying (0x1A), (40, 25) while
//     deploying (0x18) and deployed (0x19) - the 0x371d20 pair;
//   * as a drop blocker its box is the deployed pair in 0x18 / 0x19 only: of the drop points tried along its facing,
//     fewer are free then, and as many as undeployed while it undeploys.
// L1_Bare (one Custom_Hard extent, no land model name): footprint half extents (0, 0).
// The two transition states last one tick each without a deploy clip; with the animation service the walker gets 12-frame
// Deploy / Undeploy clips, so they are seen between ticks (without it only the three settled states are checked).
void test_deploy_extents(const Data& d) {
    namespace mv = tactical::movement;
    namespace ab = tactical::abilities;
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 11;
    cfg.players = 4;
    SimHost host(d.types, js, cfg);
    galactic::GalacticSetup s = make_setup(d);
    const uint32_t sq = type_of(d, "S10_Squad"), fr = type_of(d, "S10_Frigate"), wsq = type_of(d, "L1_Deploy_Wide_Squad");
    CHECK(wsq < d.types.size());
    s.forces = {{0, 1, sq}, {1, 2, fr}, {1, 2, wsq}, {1, 2, wsq}};  // the second Underworld company waits in reserve
    galactic::GalacticSim* gs = host.start_galactic(d.rules, std::move(s));
    CHECK(gs != nullptr);
    if (!gs) return;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 3000;
    opt.battle.order_interval = 0;
    opt.battle.fog = false;
    const auto dep_t = static_cast<objects::TypeIndex>(type_of(d, "L1_Deploy_Wide"));
#ifdef ALAMO_SIM_HAVE_ANIM
    // One-bone skeleton, clips without tracks: only the frame counts matter (the Walk deploy window is the clip length).
    anim::AnimModel model;
    model.model = "L1_SYNTH.ALO";
    model.base = "L1_SYNTH";
    model.skeleton.names = {"Root"};
    model.skeleton.parents = {-1};
    model.skeleton.billboard_mode = {0u};
    model.skeleton.bind_local = {anim::Mat34{}};
    model.has_skeleton = true;
    for (const auto& [type, frames] : {std::pair<int32_t, uint32_t>{anim::kAnimIdle, 30u}, {anim::kAnimDeploy, 12u}, {anim::kAnimUndeploy, 12u}}) {
        auto c = std::make_shared<anim::Clip>();
        c->name = anim::clip_file_name(model.base, type, 0);
        c->frame_count = frames;
        c->fps = 30.0f;
        anim::ClipRef r;
        r.clip = c;
        model.clips[static_cast<size_t>(type)].push_back(r);
    }
    anim::bind_clips(model);
    SimAnimation animation(d.types, *d.files);
    animation.set_model(dep_t, objects::ModeKind::Land, &model);
    animation.attach(host, true);
    opt.animation = &animation;
    const bool transitions = true;
#else
    const bool transitions = false;
#endif
    CampaignBattles battles(host, d.crules, *d.catalog,
                            [](const std::string& name, terrain::MapData& m) {
                                if (name != "L1_Land_B") return false;
                                m = land_map();
                                return true;
                            },
                            opt);
    CHECK(battles.attach());
    std::vector<objects::ObjectHandle> up;
    for (objects::ObjectHandle h : gs->planets()[2].surface)
        if (gs->store().owner(h) == 1) up.push_back(h);
    CHECK(gs->launch_units(1, 2, up) == commands::RejectReason::None);
    const std::vector<uint32_t> uf = gs->fleets_at(2, 1);
    CHECK(!uf.empty());
    if (!uf.empty()) CHECK(gs->move_fleet(1, uf[0], 1) == commands::RejectReason::None);
    const auto bare_t = static_cast<objects::TypeIndex>(type_of(d, "L1_Bare"));
    CHECK(d.types.get_float(bare_t, "Custom_Hard_XExtent") == 6.0f && d.types.get_float(bare_t, "Custom_Hard_YExtent") == 0.0f);
    struct Seen {
        bool any = false, same = true;
        float hx = 0.0f, hy = 0.0f;
        int free_drops = 0;
    };
    Seen none_before, deploying, deployed, undeploying, none_after;
    objects::ObjectId dep = objects::kNoObjectId, bare = objects::kNoObjectId, key = objects::kNoObjectId;
    bool invaded = false, on = false, off = false, bare_ok = false;
    for (uint64_t t = 0; t < 6000; ++t) {
        host.tick_once();
        if (!invaded && host.modes().depth() == 1) {
            const std::vector<uint32_t> f = gs->fleets_at(1, 1);
            if (!f.empty() && !gs->fleets()[f[0]].moving) invaded = gs->invade(1, 1, {}) == commands::RejectReason::None;
        }
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm) continue;
        objects::ObjectStore& st = tm->primary();
        const uint32_t f = b->frame();
        if (f == 1) {
            for (const objects::ObjectHandle h : st.owned_by(1)) {
                if (!st.alive(h) || !b->combat().has_unit(st.id(h))) continue;
                if (dep == objects::kNoObjectId && st.type(h) == dep_t) dep = st.id(h);
                if (bare == objects::kNoObjectId && st.type(h) == bare_t) bare = st.id(h);
            }
            for (const TacticalBattle::Reserve& r : b->reserves(1))
                if (r.type == wsq) key = r.galactic_id;
            CHECK(dep != objects::kNoObjectId && bare != objects::kNoObjectId && key != objects::kNoObjectId);
        }
        if (dep == objects::kNoObjectId || bare == objects::kNoObjectId || key == objects::kNoObjectId) {
            if (f >= 1) break;
            continue;
        }
        const auto half = [&](objects::ObjectId id, float& hx, float& hy) {
            const objects::ObjectHandle h = st.find(id);
            float xy[16] = {};
            alamo::sim::TacticalBattleTestAccess::fog_footprint(*b, st, h, xy);
            const Vec3 p = st.position(h);
            hx = std::hypot(xy[8] - p.x, xy[9] - p.y);    // c + hx a
            hy = std::hypot(xy[10] - p.x, xy[11] - p.y);  // c - hy b
        };
        if (f >= 5) {
            const mv::LocoState ds = b->movement().deploy_state(dep);
            Seen& seen = ds == mv::LocoState::WalkDeploying ? deploying
                         : ds == mv::LocoState::WalkDeployed ? deployed
                         : ds == mv::LocoState::WalkUndeploying ? undeploying
                         : off ? none_after : none_before;
            float hx = 0.0f, hy = 0.0f;
            half(dep, hx, hy);
            const objects::ObjectHandle h = st.find(dep);
            const Vec3 p = st.position(h), face = st.facing(h);
            const float fl = std::hypot(face.x, face.y);
            const float ax = fl > 0.0f ? face.x / fl : 1.0f, ay = fl > 0.0f ? face.y / fl : 0.0f;
            int free_drops = 0;
            for (int k = 0; k <= 40; ++k) {
                const float dx = 5.0f * static_cast<float>(k);
                free_drops += b->land_drop_valid(*tm, 1, key, p.x + ax * dx, p.y + ay * dx, true, false) ? 1 : 0;
            }
            if (f == 5) {  // #1291 slice 2: the setup drop overlap test (0x3b6170 step 3, human flags, the dragged unit skipped)
                CHECK(!b->setup_drop_clear(*tm, bare, p.x, p.y));  // onto the deploying unit's footprint: taken
                CHECK(b->setup_drop_clear(*tm, dep, p.x + ax * 5000.0f, p.y + ay * 5000.0f));  // nothing out there
                CHECK(b->setup_drop_clear(*tm, objects::kNoObjectId, p.x, p.y));  // unknown unit: no test
            }
            if (seen.any && (seen.hx != hx || seen.hy != hy || seen.free_drops != free_drops)) seen.same = false;
            seen.any = true;
            seen.hx = hx;
            seen.hy = hy;
            seen.free_drops = free_drops;
            float bx = -1.0f, by = -1.0f;
            half(bare, bx, by);
            bare_ok = bx == 0.0f && by == 0.0f;
        }
        const objects::ObjectId ids[] = {dep};
        if (f == 10) on = alamo::sim::TacticalBattleTestAccess::abilities(*b).set_unit_ability_mode(ids, ab::kDeploy, true, f) == 1;
        if (f == 40) off = alamo::sim::TacticalBattleTestAccess::abilities(*b).set_unit_ability_mode(ids, ab::kDeploy, false, f) == 1;
        if (f >= 80) break;
    }
    std::printf("  deploy extents: fog half / free drop points - undeployed (%.1f, %.1f) / %d, deploying (%.1f, %.1f) / %d, deployed "
                "(%.1f, %.1f) / %d, undeploying (%.1f, %.1f) / %d, after (%.1f, %.1f) / %d\n",
                static_cast<double>(none_before.hx), static_cast<double>(none_before.hy), none_before.free_drops,
                static_cast<double>(deploying.hx), static_cast<double>(deploying.hy), deploying.free_drops,
                static_cast<double>(deployed.hx), static_cast<double>(deployed.hy), deployed.free_drops,
                static_cast<double>(undeploying.hx), static_cast<double>(undeploying.hy), undeploying.free_drops,
                static_cast<double>(none_after.hx), static_cast<double>(none_after.hy), none_after.free_drops);
    CHECK(on && off && bare_ok);
    const auto close_to = [](float a, float b) { return std::fabs(a - b) < 0.01f; };
    for (const Seen* x : {&none_before, &deployed, &none_after}) CHECK(x->any && x->same);
    for (const Seen* x : {&none_before, &none_after}) CHECK(close_to(x->hx, 6.0f) && close_to(x->hy, 6.0f));
    CHECK(close_to(deployed.hx, 40.0f) && close_to(deployed.hy, 25.0f));
    CHECK(none_before.free_drops > 0 && none_before.free_drops == none_after.free_drops);
    CHECK(deployed.free_drops + 4 <= none_before.free_drops);
    if (transitions) {  // 0x18 as deployed, 0x1A as undeployed
        CHECK(deploying.any && deploying.same && undeploying.any && undeploying.same);
        CHECK(close_to(deploying.hx, 40.0f) && close_to(deploying.hy, 25.0f) && deploying.free_drops == deployed.free_drops);
        CHECK(close_to(undeploying.hx, 6.0f) && close_to(undeploying.hy, 6.0f) && undeploying.free_drops == none_before.free_drops);
    }
}

void test_deploy(const Data& d) {
    const DeployRun r = run_deploy(d);
    std::printf("  deploy: fought %d on %d (frame %u, deployed at %u) repeat refused %d off %d (frame %u, undeployed at %u): %u signals "
                "(at the clip ends: on %u, off %u), others %u; formation leaves %u (others %u)\n",
                r.fought, r.deployed, r.on_frame, r.deployed_at, r.repeat_refused, r.undeployed, r.off_frame, r.undeployed_at, r.signals,
                r.signal_on, r.signal_off, r.other_signals, r.left, r.left_other);
    CHECK(r.fought && r.deployed && r.repeat_refused && r.undeployed);
    // #539 (SKAI_T19_MDU_DEPLOY_BLOCK Q1): 0x3a1ce0 leaves the unit's formation in both directions, so the battle AI's
    // object follow lets it go: once for the DEPLOY on, once for the off; the refused repeat leaves nothing
    CHECK(r.left == 2 && r.left_other == 0);
    CHECK(r.signals == 2 && r.signal_on == 1 && r.signal_off == 1 && r.deployed_at > r.on_frame && r.undeployed_at > r.off_frame);
    // #57 t01 (MOVEMENT §3.2, 0x42e3b0 / 0x42e3d0): a deployed unit that is a build pad with something built on it does
    // not undeploy (the MDU case: Abstract_Mobile_Defense_Unit is the one vanilla Deploys type with TACTICAL_BUILD_OBJECTS)
    // ... and with nothing built on it, the same unit undeploys (the control: the pad holds it, not its type)
    const DeployRun p = run_deploy(d, true);
    const DeployRun c = run_deploy(d, true, false);
    std::printf("  deploy on a pad: deployed %d, built on it %d, undeploy accepted %d, still deployed %d; nothing built: still "
                "deployed %d\n", p.deployed, p.pad_built, p.off_accepted, p.pad_held, c.pad_held);
    CHECK(p.fought && p.deployed && p.pad_built && p.off_accepted && p.pad_held);
    CHECK(c.fought && c.deployed && !c.pad_built && c.off_accepted && !c.pad_held);
}

// ---- Int-final: build pads (L1_S4_REMAINING §3.6) and the weather factor of the fog sight (FOG_OF_WAR §3.1.1) ----
struct PadRun {
    bool fought = false, refused_rules = false, refused_full = false, started = false, uc_seen = false, built = false, cleared = false;
    bool cooldown_refused = false, rebuilt = false, locked = false;
    bool other_list_refused = false;  // t50: the type of the other mode's list (_Multiplayer in a campaign battle, _Campaign in a land skirmish)
    // q6 t19 (AI_TACTICAL §7.5.1): an enemy builder is refused; the UC belongs to the builder and the pad keeps its owner;
    // a Neutral-owned pad (player 2) refuses every build in skirmish (relation(Neutral, Neutral) = 2); the pad owner after
    // its child died.
    bool enemy_builder_refused = false, uc_owner_ok = false, neutral_refused = false;
    int32_t owner_after_death = -9;
    // q6 t19 (SKIRMISH_SETUP §3.1): a finished land build is a pool entry (key >= kBuiltReserveKeyBase, no galactic
    // counterpart); in a skirmish a type without a Company_Transport_Unit (S10_Squad) cannot be dropped and stays pooled.
    bool pool_added = false, pool_drop_refused = false;
    // cu9h t01 (HUD_GAPS §9.8): the skirmish bombing-run records at the first battle frame, per player: bomber type (-1 = no
    // record), frames until available, dial; any player available.
    std::vector<bool> bombard_shown;  // #2247, by player
    std::vector<int32_t> run_type;
    std::vector<uint32_t> run_wait;
    std::vector<float> run_dial;
    bool run_available = false;
    float sight_clear = -1.0f, sight_rain = -1.0f;
    bool fog_on = false;
    // b0147 (legacy docs/re/BKG1_RE_ANSWERS.md §6 "b0138"): the TacticalBuild charges on player 1's account. A human: the
    // "Can't afford" refusal, then the pad price at the build; an AI (the TF Build path, ai_tactical_build): no charge at a
    // started build, the base price back when the build started nothing.
    float price = -1.0f;            // build_cost(uc_t, 1)
    bool human_refused = false;     // CannotAfford with 0 credits, account unchanged
    float human_paid = -1.0f;       // account drop of the human build
    float ai_paid = -1.0f;          // account drop of the AI build that started
    float ai_failed_back = -1.0f;   // account rise after an AI build on the occupied pad
    float ai_failed_expect = -1.0f; // ... the base price through the credit hook (x Credit_Multiplier for an AI account)
    CrcLog crc;
};

PadRun run_pads(const Data& d, int32_t workers, bool skirmish = false) {
    PadRun out;
    jobs::JobSystem js(jobs::JobSystemConfig{workers});
    SimConfig cfg;
    cfg.seed = 11;
    cfg.players = 4;
    SimHost host(d.types, js, cfg);
    galactic::GalacticSetup s = make_setup(d);
    const uint32_t sq = type_of(d, "S10_Squad"), fr = type_of(d, "S10_Frigate");
    s.forces = {{0, 1, sq}, {1, 2, fr}, {1, 2, sq}};
    galactic::GalacticSim* gs = host.start_galactic(d.rules, std::move(s));
    CHECK(gs != nullptr);
    if (!gs) return out;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 900;
    opt.battle.order_interval = 0;
    opt.battle.skirmish = skirmish;  // t50: a land skirmish lists / prices its pads from the _Multiplayer tags
    load_tactical_systems(*d.files, d.rules, &d.db.constants(), opt);  // the hosts' loader (weather on)
    CHECK(opt.weather != nullptr);
    CampaignBattles battles(host, d.crules, *d.catalog,
                            [](const std::string& name, terrain::MapData& m) {
                                if (name != "L1_Land_B") return false;
                                m = land_map();
                                return true;
                            },
                            opt);
    CHECK(battles.attach());
    std::vector<objects::ObjectHandle> up;
    for (objects::ObjectHandle h : gs->planets()[2].surface)
        if (gs->store().owner(h) == 1) up.push_back(h);
    CHECK(gs->launch_units(1, 2, up) == commands::RejectReason::None);
    const std::vector<uint32_t> uf = gs->fleets_at(2, 1);
    if (!uf.empty()) CHECK(gs->move_fleet(1, uf[0], 1) == commands::RejectReason::None);
    bool invaded = false;
    objects::ObjectId pad = objects::kNoObjectId, scout = objects::kNoObjectId;
    const auto uc_t = static_cast<objects::TypeIndex>(type_of(d, skirmish ? "L1_UC_Turret_MP" : "L1_UC_Turret"));
    const auto other_t = static_cast<objects::TypeIndex>(type_of(d, skirmish ? "L1_UC_Turret" : "L1_UC_Turret_MP"));
    const auto fr_t = static_cast<objects::TypeIndex>(fr);
    uint32_t built_frame = 0;
    for (uint64_t t = 0; t < 4000; ++t) {
        host.tick_once();
        if (!invaded && host.modes().depth() == 1) {
            const std::vector<uint32_t> f = gs->fleets_at(1, 1);
            if (!f.empty() && !gs->fleets()[f[0]].moving) invaded = gs->invade(1, 1, {}) == commands::RejectReason::None;
        }
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm) {
            if (out.fought) break;
            continue;
        }
        out.fought = true;
        objects::ObjectStore& st = tm->primary();
        const uint32_t f = b->frame();
        if (f == 1) {
            for (int32_t p = 0; p < 4; ++p) {
                const objects::TypeIndex bt = b->bombing_run_bomber_type(p);
                out.run_type.push_back(bt == objects::kNone ? -1 : static_cast<int32_t>(bt));
                out.run_wait.push_back(b->bombing_run_frames_until_available(p));
                out.run_dial.push_back(b->bombing_run_cooldown_fraction(p));
                out.run_available = out.run_available || b->bombing_run_available(p);
                out.bombard_shown.push_back(b->bombardment_shown(p));
                if (skirmish) CHECK(!b->bombardment_available(p) && b->bombardment_recharge(p) == 0.0f);  // the gate is closed
            }
            objects::SpawnParams sp;
            sp.type = static_cast<objects::TypeIndex>(type_of(d, "L1_Build_Pad"));
            sp.owner = 1;
            sp.position = {-1500.0f, -1500.0f, 0.0f};
            pad = st.id(tm->spawn(sp));
            sp.type = static_cast<objects::TypeIndex>(type_of(d, "L1_Scout"));
            sp.position = {-1400.0f, -1500.0f, 0.0f};
            scout = st.id(tm->spawn(sp));
            out.refused_rules = b->pad_build(*tm, pad, fr_t, true) == 0;  // not in the faction row
            out.other_list_refused = b->pad_build(*tm, pad, other_t, true) == 0;  // t50: only the mode's own list counts
            out.enemy_builder_refused = b->pad_build(*tm, pad, uc_t, false, 0) == -1;  // player 0 is not allied with 1
            out.started = b->pad_build(*tm, pad, uc_t, true) == 1;
            if (const objects::ObjectHandle uh = st.find(b->pad_contents(pad)); st.alive(uh))
                out.uc_owner_ok = st.owner(uh) == 1 && st.owner(st.find(pad)) == 1;
            sp.type = static_cast<objects::TypeIndex>(type_of(d, "L1_Build_Pad"));
            sp.owner = 2;  // the Neutral player
            sp.position = {1500.0f, 1500.0f, 0.0f};
            const objects::ObjectId npad = st.id(tm->spawn(sp));
            out.neutral_refused = b->pad_build(*tm, npad, uc_t, false) == -1;
            out.refused_full = b->pad_build(*tm, pad, uc_t, false) == -1;  // already has something built on it
            b->pad_lock(pad, true);
            out.locked = b->pad_locked(pad);
        }
        if (f == 2) {
            objects::ObjectId key = objects::kNoObjectId;
            const bool added = b->add_built_reserve(1, sq, key);
            bool listed = false;
            for (const TacticalBattle::Reserve& r : b->reserves(1)) listed = listed || (r.galactic_id == key && r.type == sq);
            out.pool_added = added && key >= TacticalBattle::kBuiltReserveKeyBase && listed;
            if (skirmish) {
                const commands::RejectReason rr = b->order_reinforce(*tm, 1, key, -1000.0f, -1000.0f, host.random().synced());
                bool still = false;
                for (const TacticalBattle::Reserve& r : b->reserves(1)) still = still || r.galactic_id == key;
                out.pool_drop_refused = rr != commands::RejectReason::None && still;
            }
        }
        if (f == 3) {  // b0147: who pays a TacticalBuild, and when
            const auto paid_t = static_cast<objects::TypeIndex>(type_of(d, skirmish ? "L1_Paid_UC_MP" : "L1_Paid_UC"));
            objects::SpawnParams sp;
            sp.type = static_cast<objects::TypeIndex>(type_of(d, "L1_Paid_Pad"));
            sp.owner = 1;
            sp.position = {-1300.0f, -1600.0f, 0.0f};
            const objects::ObjectId pa = st.id(tm->spawn(sp));
            sp.position = {-1300.0f, -1400.0f, 0.0f};
            const objects::ObjectId pb = st.id(tm->spawn(sp));
            out.price = b->build_cost(paid_t, 1);
            gs->add_credits(1, -gs->credits(1), false);
            const commands::RejectReason hr = b->tactical_build(*tm, 1, pa, paid_t, host.random().synced(), false);
            out.human_refused = hr == commands::RejectReason::CannotAfford &&
                                gs->credits(1) == 0.0f && b->pad_contents(pa) == objects::kNoObjectId;
            gs->add_credits(1, 1000.0f, false);
            float c0 = gs->credits(1);
            if (b->tactical_build(*tm, 1, pa, paid_t, host.random().synced(), false) == commands::RejectReason::None) out.human_paid = c0 - gs->credits(1);
            c0 = gs->credits(1);
            if (b->ai_tactical_build(*tm, 1, pb, paid_t, host.random().synced()) == commands::RejectReason::None) out.ai_paid = c0 - gs->credits(1);
            c0 = gs->credits(1);
            if (b->ai_tactical_build(*tm, 1, pb, paid_t, host.random().synced()) == commands::RejectReason::NotAllowed)  // UC present
                out.ai_failed_back = gs->credits(1) - c0;
            out.ai_failed_expect = gs->players()[1].ai ? out.price * gs->ai_credit_multiplier(1) : out.price;
        }
        const objects::ObjectId c = b->pad_contents(pad);
        if (f > 1 && f < 60 && c != objects::kNoObjectId && st.alive(st.find(c)) && st.type(st.find(c)) == uc_t) out.uc_seen = true;
        if (!out.built && c != objects::kNoObjectId && st.alive(st.find(c)) && st.type(st.find(c)) == static_cast<objects::TypeIndex>(type_of(d, "L1_Turret"))) {
            out.built = f >= 61;  // 2 s x 30
            built_frame = f;
            tm->destroy(st.find(c));  // the built object dies -> pad cleared, lock cleared, 1 s cooldown
        }
        if (built_frame && f == built_frame + 1) {
            out.cleared = b->pad_contents(pad) == objects::kNoObjectId && !b->pad_locked(pad);
            out.owner_after_death = st.owner(st.find(pad));
            out.cooldown_refused = b->pad_build(*tm, pad, uc_t, false) == -1;
        }
        if (built_frame && f == built_frame + 40) out.rebuilt = b->pad_build(*tm, pad, uc_t, false) == 1;
        tactical::fog::FogObject fo;
        if (scout != objects::kNoObjectId && b->fog() && b->fog_object(scout, fo)) {
            out.fog_on = true;
            const bool rain = b->weather().type() == tactical::combat::WeatherType::Rain && b->weather().intensity() > 0.5f;
            if (rain) out.sight_rain = fo.sight_range;
            else if (b->weather().intensity() <= 0.5f) out.sight_clear = fo.sight_range;
        }
        if (out.rebuilt && out.sight_rain >= 0.0f && out.sight_clear >= 0.0f) break;
    }
    out.crc = host.crc_log();
    return out;
}

void test_pads(const Data& d) {
    const PadRun a = run_pads(d, 0);
    std::printf("  pads: fought %d refused-rules %d started %d refused-full %d locked %d uc %d built %d cleared %d cooldown %d rebuilt %d; "
                "fog %d sight clear %.1f rain %.1f\n",
                a.fought, a.refused_rules, a.started, a.refused_full, a.locked, a.uc_seen, a.built, a.cleared, a.cooldown_refused, a.rebuilt,
                a.fog_on, static_cast<double>(a.sight_clear), static_cast<double>(a.sight_rain));
    CHECK(a.fought && a.refused_rules && a.started && a.refused_full && a.locked && a.uc_seen && a.built && a.cleared && a.cooldown_refused &&
          a.rebuilt);
    CHECK(a.fog_on && a.sight_clear == 300.0f && a.sight_rain == 150.0f);  // Land_FOW_Reveal_Range x Sight_Range_Modifier 0.5
    CHECK(a.other_list_refused);
    const PadRun w = run_pads(d, 4);
    CHECK(!first_divergence(a.crc, w.crc).diverged);
    // t50: the same pad in a land skirmish builds from Tactical_Buildable_Objects_Multiplayer and refuses the _Campaign list.
    const PadRun k = run_pads(d, 0, true);
    std::printf("  pads (land skirmish): fought %d refused-rules %d other-list-refused %d started %d uc %d built %d cleared %d rebuilt %d\n", k.fought,
                k.refused_rules, k.other_list_refused, k.started, k.uc_seen, k.built, k.cleared, k.rebuilt);
    CHECK(k.fought && k.refused_rules && k.other_list_refused && k.started && k.refused_full && k.uc_seen && k.built && k.cleared && k.rebuilt);
    std::printf("  pads q6 t19: enemy builder refused %d/%d, uc owner %d/%d, neutral pad refused %d/%d, owner after child death %d/%d\n",
                a.enemy_builder_refused, k.enemy_builder_refused, a.uc_owner_ok, k.uc_owner_ok, a.neutral_refused, k.neutral_refused,
                a.owner_after_death, k.owner_after_death);
    CHECK(a.enemy_builder_refused && k.enemy_builder_refused && a.uc_owner_ok && k.uc_owner_ok);
    CHECK(k.neutral_refused && !a.neutral_refused);  // campaign: the Neutral player is allied with itself (p == q)
    std::printf("  pads q6 t19: built pool entry %d/%d, skirmish drop without a transport refused %d\n", a.pool_added, k.pool_added,
                k.pool_drop_refused);
    CHECK(a.pool_added && k.pool_added && k.pool_drop_refused);
    // b0147 (legacy docs/re/BKG1_RE_ANSWERS.md §6 "b0138" steps 4-5): campaign price Tactical_Build_Cost_Campaign 300,
    // skirmish Tactical_Build_Cost_Multiplayer 200. A human pays at the build in both modes ("Can't afford" first); an AI
    // build is never charged (its plan paid at accept, tactical_ai.cpp), in the campaign battle as in the skirmish, so the
    // skirmish AI pays a pad once; an AI build that started nothing gets the base price back.
    for (const PadRun* r : {&a, &k})
        std::printf("  pads b0147 (%s): price %.0f, human refused %d paid %.0f, ai paid %.0f, ai failed build back %.0f (expect %.0f)\n",
                    r == &a ? "campaign" : "skirmish", static_cast<double>(r->price), r->human_refused, static_cast<double>(r->human_paid),
                    static_cast<double>(r->ai_paid), static_cast<double>(r->ai_failed_back), static_cast<double>(r->ai_failed_expect));
    CHECK(a.price == 300.0f && k.price == 200.0f);
    for (const PadRun* r : {&a, &k}) {
        CHECK(r->human_refused && r->human_paid == r->price);
        CHECK(r->ai_paid == 0.0f);
        CHECK(r->ai_failed_back == r->ai_failed_expect && r->ai_failed_back > 0.0f);
    }
    // a land skirmish gives every player of a playable faction with a Skirmish_Land_Bomber an enabled record (here
    // the Underworld players: L1_Bomber); the Empire (no skirmish bomber) and Neutral (not playable) get none. Interval =
    // int(30 x Max_Bombing_Run_Interval_Seconds 120) = 3600, ready = setup frame + 3600, last start -1: dial 0 (shown full).
    // The empty gate list refuses runs in a skirmish, so nobody is available. The campaign battle keeps the attacker-only
    // rule (no bomber in orbit here: no record).
    const int32_t bomber = static_cast<int32_t>(type_of(d, "L1_Bomber"));
    int32_t with = 0;
    for (size_t p = 0; p < k.run_type.size(); ++p) {
        std::printf("  skirmish bombing run p%zu: type %d wait %u dial %.2f\n", p, k.run_type[p], k.run_wait[p], static_cast<double>(k.run_dial[p]));
        if (k.run_type[p] < 0) continue;
        ++with;
        CHECK(k.run_type[p] == bomber);
        CHECK(k.run_wait[p] >= 3598u && k.run_wait[p] <= 3600u);
        CHECK(k.run_dial[p] == 0.0f);
    }
    CHECK(k.run_type.size() == 4u && with >= 1 && with < 4);
    CHECK(!k.run_available);
    for (const int32_t t : a.run_type) CHECK(t < 0);
    // #2247: the same players' faction has a Bombardment_Required_Orbital_Ships type, so their bombardment switch shows; the
    // Empire (no such ship) and Neutral have none. The campaign battle keeps the attacker-only rule (S10_Frigate in orbit).
    for (size_t p = 0; p < k.run_type.size(); ++p) CHECK(k.bombard_shown[p] == (k.run_type[p] >= 0) && a.bombard_shown[p] == (p == 1));
}
// --- end Int-final ---

// ---- q6: persisted tactical built objects (AI_GALACTIC_TOKENS §9.4) ----
// P1 (Empire, player 0) is invaded by the Underworld (player 1). Before the battle two records are put on P1: R1 for the map
// pad at (-1500, -1500) (a turret of player 0) and R2 at a spot without a pad (player 1). At setup R1's turret is recreated
// on the pad for its owner; R2 creates nothing and stays. A second pad (spawned at frame 1, owned by player 1) builds a
// turret: its completion appends a record {finished type, the object's position, base level 0, pad owner}. Selling R1's
// turret removes R1. After the battle only the winner's records remain (0x2bff60). A land skirmish does none of it.
struct PersistRun {
    bool fought = false, restored = false, restored_ok = false, built = false, added_ok = false, sold = false, sold_ok = false;
    // q6 t19 (AI_GALACTIC_TOKENS §9.11, AI_TACTICAL §7.5.1 item 5): the recreated child keeps the pad's owner (pad 0, the
    // object 0 = the record owner); a sold child leaves the pad owner as it was.
    bool pad_owner_kept = false, sold_owner_kept = false;
    size_t after = 99, expect_after = 0;
    bool filtered_ok = false;
    CrcLog crc;
};

PersistRun run_persist(const Data& d, int32_t workers, bool skirmish, const BattleSettings& settings = {}) {
    PersistRun out;
    jobs::JobSystem js(jobs::JobSystemConfig{workers});
    SimConfig cfg;
    cfg.seed = 11;
    cfg.players = 4;
    SimHost host(d.types, js, cfg);
    galactic::GalacticSetup s = make_setup(d);
    const uint32_t sq = type_of(d, "S10_Squad"), fr = type_of(d, "S10_Frigate");
    s.forces = {{0, 1, sq}, {1, 2, fr}, {1, 2, sq}};
    galactic::GalacticSim* gs = host.start_galactic(d.rules, std::move(s));
    CHECK(gs != nullptr);
    if (!gs) return out;
    const uint32_t turret = type_of(d, "L1_Turret");
    std::vector<galactic::PersistedBuiltObject>* recs = gs->built_objects(1);
    CHECK(recs != nullptr);
    if (!recs) return out;
    recs->push_back({turret, -1500.0f, -1500.0f, 0.1f, 0, 0});  // R1: on the map pad
    recs->push_back({turret, 777.0f, 888.0f, 0.1f, 3, 1});      // R2: no pad there
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 900;
    opt.battle.order_interval = 0;
    opt.battle.skirmish = skirmish;
    opt.battle.settings = settings;
    load_tactical_systems(*d.files, d.rules, &d.db.constants(), opt);
    const uint32_t empire_faction = d.rules.find_faction("Empire");
    CampaignBattles battles(host, d.crules, *d.catalog,
                            [empire_faction](const std::string& name, terrain::MapData& m) {
                                if (name != "L1_Land_B") return false;
                                m = land_map();
                                terrain::ObjectPlacement p;
                                p.type_crc = name_crc("L1_Build_Pad");
                                p.owner = empire_faction;  // the faction index -> player 0
                                p.position[0] = -1500.0f;
                                p.position[1] = -1500.0f;
                                m.objects.push_back(p);
                                return true;
                            },
                            opt);
    CHECK(battles.attach());
    std::vector<objects::ObjectHandle> up;
    for (objects::ObjectHandle h : gs->planets()[2].surface)
        if (gs->store().owner(h) == 1) up.push_back(h);
    CHECK(gs->launch_units(1, 2, up) == commands::RejectReason::None);
    const std::vector<uint32_t> uf = gs->fleets_at(2, 1);
    if (!uf.empty()) CHECK(gs->move_fleet(1, uf[0], 1) == commands::RejectReason::None);
    bool invaded = false;
    objects::ObjectId map_pad = objects::kNoObjectId, pad2 = objects::kNoObjectId;
    const auto uc_t = static_cast<objects::TypeIndex>(type_of(d, skirmish ? "L1_UC_Turret_MP" : "L1_UC_Turret"));
    for (uint64_t t = 0; t < 4000; ++t) {
        host.tick_once();
        if (!invaded && host.modes().depth() == 1) {
            const std::vector<uint32_t> f = gs->fleets_at(1, 1);
            if (!f.empty() && !gs->fleets()[f[0]].moving) invaded = gs->invade(1, 1, {}) == commands::RejectReason::None;
        }
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm) {
            if (out.fought) break;
            continue;
        }
        out.fought = true;
        objects::ObjectStore& st = tm->primary();
        const uint32_t f = b->frame();
        if (f == 1) {
            for (const objects::ObjectHandle h : st.all_objects())
                if (st.active(h) && st.type(h) == static_cast<objects::TypeIndex>(type_of(d, "L1_Build_Pad"))) map_pad = st.id(h);
            const objects::ObjectId c = b->pad_contents(map_pad);
            const objects::ObjectHandle ch = st.find(c);
            out.restored = c != objects::kNoObjectId && st.alive(ch);
            out.restored_ok = out.restored && st.type(ch) == static_cast<objects::TypeIndex>(turret) && st.owner(ch) == 0 &&
                              st.position(ch).x == -1500.0f && st.position(ch).y == -1500.0f && recs->size() == 2;
            out.pad_owner_kept = st.alive(st.find(map_pad)) && st.owner(st.find(map_pad)) == 0;
            objects::SpawnParams sp;
            sp.type = static_cast<objects::TypeIndex>(type_of(d, "L1_Build_Pad"));
            sp.owner = 1;
            sp.position = {-1400.0f, -1600.0f, 0.0f};
            pad2 = st.id(tm->spawn(sp));
            CHECK(b->pad_build(*tm, pad2, uc_t, true) == 1);
        }
        const objects::ObjectId c2 = b->pad_contents(pad2);
        if (!out.built && c2 != objects::kNoObjectId && st.alive(st.find(c2)) && st.type(st.find(c2)) == static_cast<objects::TypeIndex>(turret)) {
            out.built = true;
            const Vec3 p = st.position(st.find(c2));
            const size_t want = skirmish ? 2u : 3u;
            out.added_ok = recs->size() == want;
            if (!skirmish && recs->size() == 3) {
                const galactic::PersistedBuiltObject& r = recs->back();
                out.added_ok = r.type == turret && r.x == p.x && r.y == p.y && r.z == p.z && r.base_level == 0 && r.owner == 1;
            }
            // Selling R1's turret removes R1 (the record at its x, y with its type).
            const objects::ObjectId c1 = b->pad_contents(map_pad);
            if (!skirmish && c1 != objects::kNoObjectId) {
                out.sold = b->tactical_sell(*tm, 0, c1) == commands::RejectReason::None;
                out.sold_owner_kept = st.alive(st.find(map_pad)) && st.owner(st.find(map_pad)) == 0;
                out.sold_ok = recs->size() == 2 && (*recs)[0].x == 777.0f && (*recs)[1].owner == 1;
            }
        }
    }
    const std::vector<galactic::ConflictLogEntry>& log = battles.conflicts().log();
    const int32_t w = log.empty() ? -2 : log.back().winner;
    out.after = recs->size();
    out.filtered_ok = !log.empty() && std::all_of(recs->begin(), recs->end(), [w](const galactic::PersistedBuiltObject& r) { return r.owner == w; });
    out.expect_after = skirmish ? (w == 0 ? 1u : w == 1 ? 1u : 0u) : (w == 1 ? 2u : 0u);
    std::printf("  persist%s: winner %d, %zu record(s) after the battle\n", skirmish ? " (skirmish)" : "", w, out.after);
    out.crc = host.crc_log();
    return out;
}

void test_persist(const Data& d) {
    const PersistRun a = run_persist(d, 0, false);
    std::printf("  persist: fought %d restored %d (ok %d) built %d added %d sold %d (ok %d) filtered %d\n", a.fought, a.restored, a.restored_ok,
                a.built, a.added_ok, a.sold, a.sold_ok, a.filtered_ok);
    CHECK(a.fought && a.restored && a.restored_ok && a.built && a.added_ok && a.sold && a.sold_ok);
    std::printf("  persist q6 t19: pad owner kept at the recreate %d, after the sale %d\n", a.pad_owner_kept, a.sold_owner_kept);
    CHECK(a.pad_owner_kept && a.sold_owner_kept);
    CHECK(a.filtered_ok && a.after == a.expect_after);
    const PersistRun w = run_persist(d, 4, false);
    CHECK(!first_divergence(a.crc, w.crc).diverged);
    // A land skirmish: no recreate, no add (the seeded records only meet the winner filter of the conflict).
    const PersistRun k = run_persist(d, 0, true);
    std::printf("  persist (land skirmish): fought %d restored %d built %d added %d\n", k.fought, k.restored, k.built, k.added_ok);
    CHECK(k.fought && !k.restored && k.built && k.added_ok && k.filtered_ok && k.after == k.expect_after);
}

// #128 t02: run_persist's second pad finishes a turret (a pad spawned in the battle: the map pad puts L1_Turret in the
// tables). The turret here carries a GRAVITY_CONTROL_FIELD (range 1), so its adoption makes the first-service draw
// (AbilitySystem::add_unit) through the pads service's generator.
void test_pads_streams() {
    const auto dp = make_data("alamo_sim_l1_pads_streams", nullptr,
                              {"<SpecialStructure Name=\"L1_Turret\"><Victory_Relevant>Yes</Victory_Relevant><Tactical_Health>500</Tactical_Health></SpecialStructure>",
                               "<SpecialStructure Name=\"L1_Turret\"><Victory_Relevant>Yes</Victory_Relevant><Tactical_Health>500</Tactical_Health>"
                               "<LandBehavior>GRAVITY_CONTROL_FIELD</LandBehavior><Gravity_Control_Field_Range>1</Gravity_Control_Field_Range>"
                               "</SpecialStructure>"});
    const Data& d = *dp;
    const BattleSettings defaults;
    const auto run = [&](uint32_t streams, int32_t workers, tactical::services::RunMode m) {
        BattleSettings sd;
        sd.streams = streams;
        sd.mode = m;
        return run_persist(d, workers, false, sd);
    };
    const uint32_t bit = 1u << static_cast<uint32_t>(tactical::services::StreamId::Pads);
    const PersistRun off = run(0, 0, defaults.mode), on = run(bit, 0, defaults.mode);
    const CrcDivergence dv = first_divergence(off.crc, on.crc);
    std::printf("  pads streams: pad built off %d on %d, on vs off %s\n", off.built, on.built, dv.diverged ? "diverged" : "IDENTICAL");
    CHECK(off.built && on.built && dv.diverged);  // the draws moved
    for (const int32_t w : {1, 4, 15}) {
        CHECK(!first_divergence(on.crc, run(bit, w, defaults.mode).crc).diverged);
        CHECK(!first_divergence(off.crc, run(0, w, defaults.mode).crc).diverged);  // off stays worker-independent too
    }
    for (const auto m : {tactical::services::RunMode::Serial, tactical::services::RunMode::Reverse})
        CHECK(!first_divergence(on.crc, run(bit, 4, m).crc).diverged);
}

// #128 t03: the weapons service on counter-based streams (bit StreamId::Weapons): a TSW pack's debris pick (the space
// battle, run) and an orbital bombardment's scattered shots (the land battle, run_land) draw from their own streams. On:
// the CRC log diverges from the off run and is identical at 1 / 4 / 15 workers and in every service run mode; off stays
// worker-independent.
void test_weapons_streams() {
    // the planet prop with two Death_Explosions, so the TSW's debris pick draws (one entry draws nothing).
    const auto dp = make_data("alamo_sim_l1_weapons_streams",
                              " <Particle Name=\"L1_Boom_A\"></Particle>\n <Particle Name=\"L1_Boom_B\"></Particle>\n",
                              {"<SpaceProp Name=\"L1_Planet_Prop\"><Behavior>DUMMY_SPECIAL_WEAPON_SOURCE, DUMMY_TACTICAL_SUPER_WEAPON_TARGET</Behavior></SpaceProp>",
                               "<SpaceProp Name=\"L1_Planet_Prop\"><Behavior>DUMMY_SPECIAL_WEAPON_SOURCE, DUMMY_TACTICAL_SUPER_WEAPON_TARGET</Behavior>"
                               "<Death_Explosions>L1_Boom_A, L1_Boom_B</Death_Explosions></SpaceProp>"});
    const Data& d = *dp;
    const BattleSettings defaults;
    const uint32_t bit = 1u << static_cast<uint32_t>(tactical::services::StreamId::Weapons);
    for (const bool land : {false, true}) {
        const auto go = [&](uint32_t streams, int32_t workers, tactical::services::RunMode m) {
            BattleSettings sd;
            sd.streams = streams;
            sd.mode = m;
            return land ? run_land(d, workers, false, sd).crc : run(d, workers, 0, false, false, sd).crc;
        };
        const CrcLog off = go(0, 0, defaults.mode), on = go(bit, 0, defaults.mode);
        const CrcDivergence dv = first_divergence(off, on);
        std::printf("  weapons streams (%s): on vs off %s\n", land ? "land bombardment" : "space TSW", dv.diverged ? "diverged" : "IDENTICAL");
        CHECK(dv.diverged);  // the draws moved
        for (const int32_t w : {1, 4, 15}) {
            CHECK(!first_divergence(on, go(bit, w, defaults.mode)).diverged);
            CHECK(!first_divergence(off, go(0, w, defaults.mode)).diverged);
        }
        for (const auto m : {tactical::services::RunMode::Serial, tactical::services::RunMode::Reverse})
            CHECK(!first_divergence(on, go(bit, 4, m)).diverged);
    }
}

using ::alamo::test::env_or_empty;

// ---- command 25 SpecialWeaponFire (TACTICAL_COMBAT §3.1.1 "Fire-at-position order", LOB_SOLVER §9) ----
// The Empire defends S10_B with a lobbing superweapon (LOBBING_SUPERWEAPON + TURRET + WEAPON, a grenade projectile,
// 1 s recharge, 10-frame charge-up). Three markers with DUMMY_DESTROY_AFTER_SPECIAL_WEAPON_FIRED (0x67): two of the
// Empire, one of the Underworld. TacticalBattle::handle_command with SpecialWeaponFire:
//   (a) before the pack is ready: AbilityNotReady, no marker dies;
//   (b) the Underworld naming the Empire's weapon: InvalidUnit;
//   (b2) ready, but a Requires_Base_Power variant without base power: Fire_Lobbing_At_Position refuses -> NotAllowed and
//       no sweep (the sweep follows an accepted order only);
//   (c) ready, at_position 1: None; both Empire markers die silently (no battle death, no new object such as a death
//       clone), the Underworld's marker stays; the order (point = the command position) is pending in the combat unit;
//   (d) the WeaponBehavior charges up (LobChargeup, then LobCharged after the charge-up frames, both at the point) and
//       fires one lob shot, which clears the order; ready again, at_position 0 with a live target: the order's point is
//       the target's position.
// TRU1 t01 (legacy docs/re/TRU1_GRAVITY_FIELD.md §2): the human's FIRE_LOBBING_SUPERWEAPON (47) button is enabled for the weapon
// (no base power needed) and not for the Requires_Base_Power variant without power; the accepted order (c) starts 47's
// recharge (Recharge_Seconds 1 = 30 frames) on the ability countdown.
const char* kSwFireTypes = R"(
 <Projectile Name="L1_Lob_Proj"><Max_Speed>20.0</Max_Speed><Projectile_Grenade_Gravity>1.0</Projectile_Grenade_Gravity>
  <Projectile_Grenade_Gravity_Lob_Mod>1.0</Projectile_Grenade_Gravity_Lob_Mod><Projectile_Category>GRENADE</Projectile_Category>
  <Projectile_Damage>0.0</Projectile_Damage><Projectile_Blast_Area_Damage>10</Projectile_Blast_Area_Damage>
  <Projectile_Blast_Area_Range>30</Projectile_Blast_Area_Range><Projectile_Max_Lifetime>30.0</Projectile_Max_Lifetime></Projectile>
 <GroundVehicle Name="L1_Lobber"><Victory_Relevant>Yes</Victory_Relevant><Tactical_Health>5000</Tactical_Health>
  <CategoryMask>Vehicle</CategoryMask><Population_Value>1</Population_Value><Targeting_Max_Attack_Distance>400</Targeting_Max_Attack_Distance>
  <Behavior>SELECTABLE</Behavior><LandBehavior>LOBBING_SUPERWEAPON, TURRET, WEAPON, ABILITY_COUNTDOWN</LandBehavior><Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living>
  <Unit_Abilities_Data SubObjectList="Yes"><Unit_Ability><Type>FIRE_LOBBING_SUPERWEAPON</Type><Recharge_Seconds>1</Recharge_Seconds></Unit_Ability></Unit_Abilities_Data>
  <Projectile_Types>L1_Lob_Proj</Projectile_Types><Projectile_Fire_Recharge_Seconds>1.0</Projectile_Fire_Recharge_Seconds>
  <Lobbing_Superweapon_Chargeup_Frames>10</Lobbing_Superweapon_Chargeup_Frames><Custom_Soft_Footprint_Radius>10</Custom_Soft_Footprint_Radius>
 </GroundVehicle>
 <GroundVehicle Name="L1_Lobber_Powered"><Variant_Of_Existing_Type>L1_Lobber</Variant_Of_Existing_Type><Requires_Base_Power>Yes</Requires_Base_Power></GroundVehicle>
 <MiscObject Name="L1_SW_Marker"><Behavior>DUMMY_DESTROY_AFTER_SPECIAL_WEAPON_FIRED</Behavior><Is_Decoration>No</Is_Decoration></MiscObject>
)";

struct SwFireRun {
    bool fought = false, not_ready = false, markers_kept = false, foreign_refused = false, unpowered_refused = false;
    bool fired = false, own_markers_gone = false, other_marker_kept = false, silent = false, pending_at_point = false;
    bool restarted = false, chargeup = false, charged = false, shot = false, order_cleared = false;
    bool target_fired = false, target_point = false;
    bool button_enabled = false, button_unpowered_off = false, recharge_started = false;  // TRU1 t01
    uint32_t fire_frame = 0, chargeup_frame = 0, charged_frame = 0, shot_frame = 0;
};

SwFireRun run_sw_fire(const Data& d) {
    using R = commands::RejectReason;
    using K = tactical::abilities::SwEventKind;
    SwFireRun out;
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 25;
    cfg.players = 4;
    SimHost host(d.types, js, cfg);
    galactic::GalacticSetup s = make_setup(d);
    const uint32_t sq = type_of(d, "S10_Squad"), fr = type_of(d, "S10_Frigate"), lob = type_of(d, "L1_Lobber");
    const uint32_t lobp = type_of(d, "L1_Lobber_Powered");
    s.forces = {{0, 1, sq}, {0, 1, lob}, {0, 1, lobp}, {1, 2, fr}, {1, 2, sq}};
    galactic::GalacticSim* gs = host.start_galactic(d.rules, std::move(s));
    CHECK(gs != nullptr);
    if (!gs) return out;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 3000;
    opt.battle.order_interval = 0;
    opt.battle.fog = false;
    CampaignBattles battles(host, d.crules, *d.catalog,
                            [](const std::string& name, terrain::MapData& m) {
                                if (name != "L1_Land_B") return false;
                                m = land_map();
                                return true;
                            },
                            opt);
    CHECK(battles.attach());
    std::vector<objects::ObjectHandle> up;
    for (objects::ObjectHandle h : gs->planets()[2].surface)
        if (gs->store().owner(h) == 1) up.push_back(h);
    CHECK(gs->launch_units(1, 2, up) == R::None);
    const std::vector<uint32_t> uf = gs->fleets_at(2, 1);
    CHECK(!uf.empty());
    if (!uf.empty()) CHECK(gs->move_fleet(1, uf[0], 1) == R::None);
    bool invaded = false;
    objects::ObjectId weapon = objects::kNoObjectId, powered = objects::kNoObjectId, enemy = objects::kNoObjectId;
    objects::ObjectId markers[3] = {objects::kNoObjectId, objects::kNoObjectId, objects::kNoObjectId};  // owners 0, 0, 1
    Vec3 point{};
    auto fire_event = [](objects::ObjectId w, bool at_position, Vec3 p, objects::ObjectId target) {
        commands::EventData ev(commands::EventType::SpecialWeaponFire);
        ev.set("weapon", static_cast<uint32_t>(w)).set("player", 0);
        if (at_position) ev.set("at_position", 1).set_f("x", p.x).set_f("y", p.y).set_f("z", p.z);
        else ev.set("at_position", 0).set("target", static_cast<uint32_t>(target));
        return ev;
    };
    bool done = false;
    for (uint64_t t = 0; t < 4000 && !done; ++t) {
        host.tick_once();
        if (!invaded && host.modes().depth() == 1) {
            const std::vector<uint32_t> f = gs->fleets_at(1, 1);
            if (!f.empty() && !gs->fleets()[f[0]].moving) invaded = gs->invade(1, 1, {}) == R::None;
        }
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm) {
            if (out.fought) break;
            continue;
        }
        objects::ObjectStore& st = tm->primary();
        auto alive = [&st](objects::ObjectId id) { return id != objects::kNoObjectId && st.alive(st.find(id)); };
        const uint32_t f = b->frame();
        if (!out.fought) {
            out.fought = true;
            for (const objects::ObjectHandle h : st.owned_by(0))
                if (st.alive(h)) {
                    if (static_cast<uint32_t>(st.type(h)) == lob) weapon = st.id(h);
                    if (static_cast<uint32_t>(st.type(h)) == lobp) powered = st.id(h);
                }
            for (const objects::ObjectHandle h : st.owned_by(1))
                if (enemy == objects::kNoObjectId && st.alive(h) && b->combat().has_unit(st.id(h)) && b->combat().alive(st.id(h))) enemy = st.id(h);
            CHECK(weapon != objects::kNoObjectId && powered != objects::kNoObjectId && enemy != objects::kNoObjectId);
            CHECK(b->combat().fires_at_position(weapon) && b->combat().fires_at_position(powered));
            if (weapon == objects::kNoObjectId || powered == objects::kNoObjectId || enemy == objects::kNoObjectId) break;
            const Vec3 wp = st.position(st.find(weapon));
            point = Vec3{wp.x + 120.0f, wp.y + 40.0f, wp.z};
            for (int i = 0; i < 3; ++i) {
                objects::SpawnParams sp;
                sp.type = static_cast<objects::TypeIndex>(type_of(d, "L1_SW_Marker"));
                sp.owner = i < 2 ? 0 : 1;
                sp.position = {wp.x - 50.0f, wp.y + 30.0f * static_cast<float>(i), wp.z};
                markers[i] = st.id(tm->spawn(sp));
            }
            // (a) not ready (#487: a new pack is ready at once [H]; restarted here, 1 s recharge); (b) not the issuing player's
            // weapon.
            CHECK(b->sw_readiness(weapon) == 1.0f);
            CHECK(alamo::sim::TacticalBattleTestAccess::special_weapons(*b).restart(weapon, f));
            const commands::EventData ev = fire_event(weapon, true, point, objects::kNoObjectId);
            out.not_ready = b->sw_readiness(weapon) >= 0.0f && b->sw_readiness(weapon) < 0.99f &&
                            b->handle_command(*tm, 0, ev, host.random().synced()) == R::AbilityNotReady;
            out.foreign_refused = b->handle_command(*tm, 1, ev, host.random().synced()) == R::InvalidUnit;
            out.markers_kept = alive(markers[0]) && alive(markers[1]) && alive(markers[2]) &&
                               b->combat().fire_at_position_state(weapon, nullptr) == 0;
            continue;
        }
        if (!alive(weapon)) break;
        // (c) the first ready frame: an at-position order and the destroy-after sweep.
        if (!out.fired && b->sw_readiness(weapon) >= 0.99f) {
            auto live_objects = [&st] {
                size_t n = 0;
                for (const objects::ObjectHandle h : st.all_objects()) n += st.alive(h) ? 1u : 0u;
                return n;
            };
            const uint32_t deaths = b->stats().deaths;
            const size_t before = live_objects();
            // (b2) refused by the weapon's own behaviour (no base power): no sweep.
            out.unpowered_refused = b->sw_readiness(powered) >= 0.99f &&
                                    b->handle_command(*tm, 0, fire_event(powered, true, point, objects::kNoObjectId), host.random().synced()) ==
                                        R::NotAllowed &&
                                    alive(markers[0]) && alive(markers[1]) && alive(markers[2]) && live_objects() == before &&
                                    b->combat().fire_at_position_state(powered, nullptr) == 0;
            const commands::EventData ev = fire_event(weapon, true, point, objects::kNoObjectId);
            point = Vec3{ev.f("x"), ev.f("y"), ev.f("z")};  // the quantized command position
            const tactical::abilities::AbilitySystem& ab = static_cast<const TacticalBattle*>(b)->abilities();
            constexpr uint8_t k47 = tactical::abilities::kFireLobbingSuperweapon;
            out.button_enabled = ab.has_ability(weapon, k47) && ab.can_activate(weapon, k47, false, true, f) &&
                                 ab.countdown_counter(weapon, k47) == 0;
            out.button_unpowered_off = ab.has_ability(powered, k47) && !ab.can_activate(powered, k47, false, true, f);
            out.fired = b->handle_command(*tm, 0, ev, host.random().synced()) == R::None;
            out.recharge_started = ab.countdown_phase(weapon, k47) == 0 && ab.countdown_counter(weapon, k47) == 30 &&
                                   !ab.can_activate(weapon, k47, true, true, f);
            out.fire_frame = f;
            out.own_markers_gone = !alive(markers[0]) && !alive(markers[1]);
            out.other_marker_kept = alive(markers[2]);
            out.silent = b->stats().deaths == deaths && live_objects() + 2 == before;  // no death, no death clone
            tactical::Vec3 at{};
            out.pending_at_point = b->combat().fire_at_position_state(weapon, &at) == 1 && at.x == point.x && at.y == point.y &&
                                   at.z == point.z;
            out.restarted = b->sw_readiness(weapon) < 0.99f;
            continue;
        }
        if (!out.fired) continue;
        // (d) the charge-up and the shot at the point.
        for (const tactical::abilities::SpecialWeaponEvent& e : static_cast<const TacticalBattle*>(b)->records().special_weapon_events()) {
            if (e.id != weapon) continue;
            const bool at_point = e.point.x == point.x && e.point.y == point.y && e.point.z == point.z;
            if (e.kind == K::LobChargeup && !out.chargeup) {
                out.chargeup = at_point;
                out.chargeup_frame = f;
            }
            if (e.kind == K::LobCharged && !out.charged) {
                out.charged = at_point;
                out.charged_frame = f;
            }
        }
        if (!out.shot)
            for (size_t i = 0; i < b->combat().projectile_count(); ++i) {
                const tactical::combat::ProjectileView v = b->combat().projectile(i);
                if (v.shooter != weapon || !v.alive) continue;
                out.shot = v.lob;
                out.shot_frame = f;
                out.order_cleared = b->combat().fire_at_position_state(weapon, nullptr) == 0;
            }
        // Ready again: a target order (at_position 0) aims at the target's bare position.
        if (out.shot && b->sw_readiness(weapon) >= 0.99f) {
            if (!alive(enemy)) {
                for (const objects::ObjectHandle h : st.owned_by(1))
                    if (st.alive(h) && b->combat().has_unit(st.id(h)) && b->combat().alive(st.id(h))) enemy = st.id(h);
            }
            CHECK(alive(enemy));
            if (!alive(enemy)) break;
            const Vec3 tp = st.position(st.find(enemy));
            out.target_fired = b->handle_command(*tm, 0, fire_event(weapon, false, {}, enemy), host.random().synced()) == R::None;
            tactical::Vec3 at{};
            out.target_point = b->combat().fire_at_position_state(weapon, &at) == 1 && at.x == tp.x && at.y == tp.y && at.z == tp.z;
            done = true;
        }
    }
    return out;
}

void test_sw_fire() {
    const auto d = make_data("alamo_sim_l1_swfire", kSwFireTypes);
    const SwFireRun r = run_sw_fire(*d);
    std::printf("  special weapon fire (cmd 25): fought %d not ready %d foreign refused %d markers kept %d unpowered refused %d; fired %d "
                "at %u: own markers gone %d other kept %d silent %d pending %d restarted %d; chargeup %d at %u charged %d at %u shot %d "
                "at %u cleared %d; target order %d at the target %d\n",
                r.fought, r.not_ready, r.foreign_refused, r.markers_kept, r.unpowered_refused, r.fired, r.fire_frame, r.own_markers_gone,
                r.other_marker_kept, r.silent, r.pending_at_point, r.restarted, r.chargeup, r.chargeup_frame, r.charged, r.charged_frame,
                r.shot, r.shot_frame, r.order_cleared, r.target_fired, r.target_point);
    CHECK(r.fought && r.not_ready && r.foreign_refused && r.markers_kept && r.unpowered_refused);
    CHECK(r.fired && r.own_markers_gone && r.other_marker_kept && r.silent && r.pending_at_point && r.restarted);
    CHECK(r.chargeup && r.charged && r.charged_frame == r.chargeup_frame + 10 && r.shot && r.shot_frame >= r.charged_frame && r.order_cleared);
    CHECK(r.target_fired && r.target_point);
    std::printf("  TRU1 t01: 47 button enabled %d, unpowered variant off %d, recharge started %d\n", r.button_enabled,
                r.button_unpowered_off, r.recharge_started);
    CHECK(r.button_enabled && r.button_unpowered_off && r.recharge_started);
}

// TRU1 t03 (legacy docs/re/TRU1_GRAVITY_FIELD.md §1.2-1.3, §1.8): in a land battle a powered GRAVITY_CONTROL_FIELD generator
// (its own Base_Power_Ability, Ground_Automatic) slows the enemy units whose type sets Is_Affected_By_Gravity_Control_Field
// within one service interval: their movement speed factor becomes 1 - 0.9 = 0.1; an enemy without the flag keeps 1.
const char* kGravTypes = R"(
 <GroundVehicle Name="L1_Grav_Gen"><Victory_Relevant>Yes</Victory_Relevant><Tactical_Health>5000</Tactical_Health>
  <CategoryMask>Structure</CategoryMask><Population_Value>1</Population_Value><Behavior>SELECTABLE</Behavior>
  <LandBehavior>GRAVITY_CONTROL_FIELD</LandBehavior><Gravity_Control_Field_Range>100000</Gravity_Control_Field_Range>
  <Gravity_Control_Field_Slow_Fraction>0.9</Gravity_Control_Field_Slow_Fraction><Custom_Soft_Footprint_Radius>10</Custom_Soft_Footprint_Radius>
  <Abilities SubObjectList="Yes"><Base_Power_Ability Name="L1_Grav_Gen_Power"><Activation_Style>Ground_Automatic</Activation_Style>
  </Base_Power_Ability></Abilities>
 </GroundVehicle>
 <GroundInfantry Name="L1_Grav_Trooper"><Variant_Of_Existing_Type>S10_Trooper</Variant_Of_Existing_Type>
  <Is_Affected_By_Gravity_Control_Field>Yes</Is_Affected_By_Gravity_Control_Field></GroundInfantry>
 <GroundCompany Name="L1_Grav_Squad"><Company_Units>L1_Grav_Trooper, L1_Grav_Trooper</Company_Units>
  <Hyperspace>Yes</Hyperspace><Hyperspace_Speed>1.5</Hyperspace_Speed><Population_Value>1</Population_Value></GroundCompany>
)";

struct GravRun {
    bool fought = false, powered = false, slowed = false;
    uint32_t slowed_frame = 0, seen_frame = 0;  // seen: the first frame the affected unit is on the field
    float slowed_factor = -1.0f, plain_factor = -1.0f;
};

GravRun run_gravity(const Data& d) {
    using R = commands::RejectReason;
    GravRun out;
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 26;
    cfg.players = 4;
    SimHost host(d.types, js, cfg);
    galactic::GalacticSetup s = make_setup(d);
    const uint32_t sq = type_of(d, "S10_Squad"), fr = type_of(d, "S10_Frigate"), gen = type_of(d, "L1_Grav_Gen");
    const uint32_t gsq = type_of(d, "L1_Grav_Squad"), gtr = type_of(d, "L1_Grav_Trooper"), tr = type_of(d, "S10_Trooper");
    s.forces = {{0, 1, gen}, {1, 2, fr}, {1, 2, gsq}, {1, 2, sq}};
    galactic::GalacticSim* gs = host.start_galactic(d.rules, std::move(s));
    CHECK(gs != nullptr);
    if (!gs) return out;
    CampaignBattleOptions opt;
    opt.conflict.human_choice = galactic::BattleChoice::Fight;
    opt.battle.max_frames = 3000;
    opt.battle.order_interval = 0;
    opt.battle.fog = false;
    CampaignBattles battles(host, d.crules, *d.catalog,
                            [](const std::string& name, terrain::MapData& m) {
                                if (name != "L1_Land_B") return false;
                                m = land_map();
                                return true;
                            },
                            opt);
    CHECK(battles.attach());
    std::vector<objects::ObjectHandle> up;
    for (objects::ObjectHandle h : gs->planets()[2].surface)
        if (gs->store().owner(h) == 1) up.push_back(h);
    CHECK(gs->launch_units(1, 2, up) == R::None);
    const std::vector<uint32_t> uf = gs->fleets_at(2, 1);
    CHECK(!uf.empty());
    if (!uf.empty()) CHECK(gs->move_fleet(1, uf[0], 1) == R::None);
    bool invaded = false;
    for (uint64_t t = 0; t < 4000 && !out.slowed; ++t) {
        host.tick_once();
        if (!invaded && host.modes().depth() == 1) {
            const std::vector<uint32_t> f = gs->fleets_at(1, 1);
            if (!f.empty() && !gs->fleets()[f[0]].moving) invaded = gs->invade(1, 1, {}) == R::None;
        }
        TacticalBattle* b = battles.battle();
        TacticalMode* tm = host.tactical();
        if (!b || !tm) {
            if (out.fought) break;
            continue;
        }
        out.fought = true;
        const objects::ObjectStore& st = tm->primary();
        objects::ObjectId g = objects::kNoObjectId, slow = objects::kNoObjectId, plain = objects::kNoObjectId;
        for (const objects::ObjectHandle h : st.owned_by(0))
            if (st.alive(h) && static_cast<uint32_t>(st.type(h)) == gen) g = st.id(h);
        for (const objects::ObjectHandle h : st.owned_by(1)) {
            if (!st.alive(h) || !b->movement().has_unit(st.id(h))) continue;
            const auto ty = static_cast<uint32_t>(st.type(h));
            if (ty == gtr && slow == objects::kNoObjectId) slow = st.id(h);
            if (ty == tr && plain == objects::kNoObjectId) plain = st.id(h);
        }
        if (g == objects::kNoObjectId || slow == objects::kNoObjectId || plain == objects::kNoObjectId) continue;
        if (out.seen_frame == 0) out.seen_frame = b->frame();
        out.powered = out.powered || b->combat().has_base_power(0);
        const tactical::abilities::AbilitySystem& ab = static_cast<const TacticalBattle*>(b)->abilities();
        if (ab.in_gravity_field(slow)) {
            out.slowed = true;
            out.slowed_frame = b->frame();
            // the speed factors are written before the next movement tick
            host.tick_once();
            if (battles.battle() == b) {
                out.slowed_factor = b->movement().speed_factor(slow);
                out.plain_factor = b->movement().speed_factor(plain);
            }
            CHECK(!ab.in_gravity_field(plain) && ab.gravity_field_on(g));
        }
    }
    return out;
}

void test_gravity_field() {
    const auto d = make_data("alamo_sim_l1_grav", kGravTypes);
    const GravRun r = run_gravity(*d);
    std::printf("  TRU1 t03 gravity field: fought %d powered %d slowed %d at %u (unit seen %u), factor slowed %.3f plain %.3f\n",
                r.fought, r.powered, r.slowed, r.slowed_frame, r.seen_frame, static_cast<double>(r.slowed_factor),
                static_cast<double>(r.plain_factor));
    CHECK(r.fought && r.powered && r.slowed);
    CHECK(r.slowed_frame >= r.seen_frame && r.slowed_frame - r.seen_frame <= 60);  // the next service (interval 60)
    CHECK(std::fabs(r.slowed_factor - 0.1f) < 1e-4f && r.plain_factor == 1.0f);
}

// ref5 t01 (TACTICAL_COMBAT §3.5 area damage step 8): Projectile_Blast_Area_Max_Victims caps a unit-fired blast as it caps
// a land strike's. The catalog's one builder reads it for a unit weapon (it read only in the strike copy before, so a
// unit's blast was never capped), and a strike added through extend_projectile gets the same ProjectileDesc as the unit's.
const char* kCapTypes = R"(
 <Projectile Name="L1_Cap_Proj"><Max_Speed>30</Max_Speed><Projectile_Damage>5</Projectile_Damage>
  <Projectile_Blast_Area_Damage>50</Projectile_Blast_Area_Damage><Projectile_Blast_Area_Range>300</Projectile_Blast_Area_Range>
  <Projectile_Blast_Area_Max_Victims>2</Projectile_Blast_Area_Max_Victims><Projectile_Category>GRENADE</Projectile_Category>
  <Max_Rate_Of_Turn>4.5</Max_Rate_Of_Turn></Projectile>
 <Projectile Name="L1_Slow_Proj"><Projectile_Damage>5</Projectile_Damage></Projectile>
 <GroundInfantry Name="L1_Cap_Trooper"><Variant_Of_Existing_Type>S10_Trooper</Variant_Of_Existing_Type>
  <Behavior>SELECTABLE, WEAPON</Behavior><Projectile_Types>L1_Cap_Proj</Projectile_Types></GroundInfantry>
)";

void test_blast_cap() {
    const auto d = make_data("alamo_sim_l1_blastcap", kCapTypes);
    const uint32_t cap = type_of(*d, "L1_Cap_Proj"), slow = type_of(*d, "L1_Slow_Proj"), tr = type_of(*d, "L1_Cap_Trooper");
    std::vector<uint32_t> idx;
    const BattleTables bt = d->catalog->build_battle({tr}, idx, false);
    const tactical::combat::UnitDesc& u = bt.combat.units[idx[0]];
    CHECK(u.weapon_projectile >= 0);
    if (u.weapon_projectile < 0) return;
    const tactical::combat::ProjectileDesc& w = bt.combat.projectiles[static_cast<size_t>(u.weapon_projectile)];
    std::printf("  ref5 t01 blast cap: unit weapon max victims %d category %d lobbed %d turn %.2f\n", w.blast_max_victims,
                static_cast<int>(w.category), w.lobbed ? 1 : 0, static_cast<double>(w.max_rate_of_turn));
    CHECK(w.blast_max_victims == 2 && w.lobbed && w.category == tactical::combat::ProjectileCategory::Grenade);
    CHECK(w == d->catalog->projectile_desc(cap));
    // Strike path: a fresh build appends the type with the same desc and its visuals; a type a unit already fires keeps
    // its entry.
    BattleTables a;
    const auto ba = d->catalog->begin_battle(a, false);
    const int32_t ia = d->catalog->extend_projectile(*ba, cap);
    CHECK(ia == 0 && a.combat.projectiles.size() == 1 && a.projectiles.size() == 1 && a.combat.projectiles[0] == w);
    const int32_t is = d->catalog->extend_projectile(*ba, slow);
    // (a type without Max_Speed reads the type default 0.25, kDefaults, the same through either path)
    CHECK(is == 1 && a.combat.projectiles[1] == d->catalog->projectile_desc(slow) && a.combat.projectiles[1].max_speed > 0.0f &&
          a.projectiles.size() == 2);
    BattleTables b;
    const auto bb = d->catalog->begin_battle(b, false);
    std::vector<uint32_t> idx2;
    d->catalog->extend_battle(*bb, {tr}, idx2);
    const size_t n = b.combat.projectiles.size();
    CHECK(d->catalog->extend_projectile(*bb, cap) == b.combat.units[idx2[0]].weapon_projectile && b.combat.projectiles.size() == n);
}

// s78n t26 closing review (MOVEMENT §3.4 "Units with Walk_Transition" [H]): the shipped AT_ST_Walker sets Walk_Transition
// and no OverrideAcceleration / OverrideDeceleration; S = Scale_Factor 1.6 x Movement_Animation_Speed 0.8117. With a
// 16-frame MOVESTART (synthetic clip data) its first moving frame is a = V^2 / (16 S) = 0.168646 (V = 1.2 x 1.56), not V.
// The Destroyer_Droid does not set the flag.
void test_foc_walk_transition(const objects::GameObjectTypes& types) {
    namespace mv = tactical::movement;
    const objects::TypeIndex ti = types.resolve_name("AT_ST_Walker");
    const objects::TypeIndex td = types.resolve_name("Destroyer_Droid");
    CHECK(ti != objects::kNone && ti < types.size() && td != objects::kNone && td < types.size());
    if (ti == objects::kNone || ti >= types.size() || td == objects::kNone || td >= types.size()) return;
    mv::UnitDesc d = mv::unit_desc_from_type(types, static_cast<uint32_t>(ti));
    std::printf("foc AT_ST_Walker: walk transition %d S %.5f speed %.2f accel %.2f decel %.2f\n", d.walk_transition ? 1 : 0,
                static_cast<double>(d.anim_scale_speed), static_cast<double>(d.max_speed), static_cast<double>(d.accel),
                static_cast<double>(d.decel));
    CHECK(d.walk_transition && std::fabs(d.anim_scale_speed - 1.6f * 0.8117f) < 1e-5f && d.max_speed == 1.2f &&
          !(d.accel > 0.0f) && !(d.decel > 0.0f));
    CHECK(!mv::unit_desc_from_type(types, static_cast<uint32_t>(td)).walk_transition);
    mv::MovementSystem sys{mv::MovementConfig{}};
    mv::PassabilityGrid g;
    g.init(100, 100);
    sys.set_grid(std::move(g));
    sys.set_height_fn([](float, float) { return 0.0f; });
    sys.set_deploy_clip_fn([](objects::ObjectId, int32_t type, uint32_t& n, float& fps) {
        fps = 30.0f;
        n = type == 2 ? 30u : type == 16 ? 16u : type == 17 ? 17u : 0u;
        return n != 0u;
    });
    const mv::V2 p0 = mv::cell_center(20, 50);
    d.id = 1;
    d.pos = p0;
    CHECK(sys.add_unit(d));
    SimRng rng(2613);
    mv::MoveOrder o;
    o.units = {1};
    o.destination = p0 + mv::V2{600.0f, 0.0f};
    sys.move(o, rng, 1);
    float first = 0.0f;
    for (uint32_t f = 1; f < 200 && !(first > 0.0f); ++f) {
        sys.tick(f, rng);
        first = sys.view(1).speed;
    }
    CHECK(std::fabs(first - 0.168646f) < 1e-5f && sys.view(1).walk_state == mv::LocoState::WalkStartMove);
}

// s78n t26.1 (MOVEMENT §3.2.1): the shipped Destroyer_Droid (Underworld; no measured land seed fields one) on the FoC
// type data - movement parameters from the type, the land speed multiplier 1.56: idle it deploys; an order 100 away
// (< Max_Dist_Walk_While_Deployed 150) walks deployed at Deployed_Walk_Speed 2.5 (0x19 throughout, no deploy event) and
// ends deployed with no clip; an order 200 away undeploys first, rolls at 3.6 x 1.56 and deploys at the stop. The combat
// table carries Shielded_Only_When_Deployed.
void test_foc_destroyer_droid(const objects::GameObjectTypes& types, const BattleCatalog& catalog) {
    namespace mv = tactical::movement;
    const objects::TypeIndex ti = types.resolve_name("Destroyer_Droid");
    CHECK(ti != objects::kNone && ti < types.size());
    if (ti == objects::kNone || ti >= types.size()) return;
    mv::UnitDesc d = mv::unit_desc_from_type(types, static_cast<uint32_t>(ti));
    std::printf("foc Destroyer_Droid: speed %.2f accel %.2f deploys %d auto %d M %.0f walk speed %.2f anim rate %.1f\n",
                static_cast<double>(d.max_speed), static_cast<double>(d.accel), d.deploys ? 1 : 0, d.auto_deploys ? 1 : 0,
                static_cast<double>(d.max_walk_deployed), static_cast<double>(d.deployed_walk_speed),
                static_cast<double>(d.deployment_anim_rate));
    CHECK(d.max_speed == 3.6f && d.accel == 0.5f && d.deploys && d.auto_deploys && d.max_walk_deployed == 150.0f &&
          d.deployed_walk_speed == 2.5f && d.deployment_anim_rate == 3.0f && !d.deploy_ability);
    {
        std::vector<uint32_t> idx;
        const BattleTables bt = catalog.build_battle({static_cast<uint32_t>(ti)}, idx, false);
        CHECK(idx.size() == 1 && bt.combat.units[idx[0]].shielded_only_when_deployed && bt.combat.units[idx[0]].deploys);
    }
    mv::MovementSystem sys{mv::MovementConfig{}};
    mv::PassabilityGrid g;
    g.init(100, 100);
    sys.set_grid(std::move(g));
    sys.set_height_fn([](float, float) { return 0.0f; });
    sys.set_deploy_clip_fn([](objects::ObjectId, int32_t, uint32_t& n, float& fps) {
        n = 30;
        fps = 30.0f;
        return true;
    });
    const mv::V2 p0 = mv::cell_center(20, 50);
    d.id = 1;
    d.pos = p0;
    d.radius = 6.0f;
    CHECK(sys.add_unit(d));
    SimRng rng(26);
    uint32_t f = 1, events = 0;
    for (; f < 60; ++f) {
        sys.tick(f, rng);
        events += static_cast<uint32_t>(sys.take_deploy_events().size());
    }
    CHECK(events == 2 && sys.deploy_state(1) == mv::LocoState::WalkDeployed);
    mv::MoveOrder o;
    o.units = {1};
    o.destination = p0 + mv::V2{100.0f, 0.0f};
    sys.move(o, rng, f);
    float vmax = 0.0f;
    bool deployed = true, walked = false;
    for (const uint32_t end = f + 200; f < end && !sys.view(1).arrived; ++f) {
        sys.tick(f, rng);
        events += static_cast<uint32_t>(sys.take_deploy_events().size());
        vmax = std::max(vmax, sys.view(1).speed);
        deployed = deployed && sys.deploy_state(1) == mv::LocoState::WalkDeployed;
        walked = walked || sys.walking_deployed(1);
    }
    CHECK(sys.view(1).arrived && deployed && walked && vmax == 2.5f && events == 2);
    const uint32_t walk_end = f;
    for (const uint32_t end = f + 5; f < end; ++f) sys.tick(f, rng);
    CHECK(!sys.walking_deployed(1) && sys.deploy_state(1) == mv::LocoState::WalkDeployed && sys.take_deploy_events().empty());
    // 200 away: Undeploy (0x1A), the roll, the deploy at the stop
    const mv::V2 p1 = sys.view(1).pos;
    o.destination = p1 + mv::V2{200.0f, 0.0f};
    sys.move(o, rng, f);
    float roll = 0.0f;
    bool undeploying = false, redeployed = false;
    for (const uint32_t end = f + 400; f < end && !redeployed; ++f) {
        sys.tick(f, rng);
        for (const mv::MovementSystem::DeployEvent& e : sys.take_deploy_events()) {
            undeploying = undeploying || e.to == mv::LocoState::WalkUndeploying;
            redeployed = redeployed || e.to == mv::LocoState::WalkDeploying;
        }
        roll = std::max(roll, sys.view(1).speed);
    }
    std::printf("foc Destroyer_Droid: 100 walked deployed at %.2f (arrived frame %u); 200: undeploy %d, rolled at %.3f, deploy at "
                "the stop %d (frame %u)\n",
                static_cast<double>(vmax), walk_end, undeploying ? 1 : 0, static_cast<double>(roll), redeployed ? 1 : 0, f);
    CHECK(undeploying && redeployed && std::fabs(roll - 3.6f * 1.56f) < 1e-4f && sys.view(1).arrived);
}

void test_foc() {
    const std::string root = env_or_empty("ALAMO_FOC_DATA");
    if (root.empty()) {
        std::printf("foc: ALAMO_FOC_DATA not set, skipped\n");
        return;
    }
    vfs::VfsConfig vc;
    vc.foc_root = root;
    std::string err;
    auto files = vfs::Vfs::create(vc, &err);
    CHECK(files != nullptr);
    if (!files) return;
    data::GameDatabase db;
    objects::ObjectTypeDatabase raw;
    objects::GameObjectTypes types;
    galactic::GalacticRules rules;
    std::vector<std::string> diag;
    CHECK(db.load(*files, {}, &diag) && raw.load(*files) && types.build(raw, files.get(), &diag));
    CHECK(galactic::load_galactic_rules(*files, db, types, rules, &diag));
    const std::vector<int32_t> inc = load_retreat_increments(rules);
    int32_t ones = 0;
    for (int32_t v : inc) ones += v == 1 ? 1 : 0;
    const uint32_t rebel = rules.find_faction("Rebel"), empire = rules.find_faction("Empire");
    std::printf("foc: %zu factions, %d with Space_Retreat_Unit_Increment_Wait_Frames 1 (Rebel %d, Empire %d)\n", inc.size(), ones,
                rebel < inc.size() ? inc[rebel] : -1, empire < inc.size() ? inc[empire] : -1);
    CHECK(rebel < inc.size() && inc[rebel] == 1 && empire < inc.size() && inc[empire] == 1);
    // The space special weapons of the shipped data (Spawn_Special_Weapon set) and the TSW.
    const objects::BehaviorTypeId sw = objects::behavior_type_id("SPECIAL_WEAPON"), lob = objects::behavior_type_id("LOBBING_SUPERWEAPON");
    uint32_t space_sw = 0, land_lob = 0, tsw = 0;
    for (uint32_t t = 0; t < types.size(); ++t) {
        if (types.has_behavior(t, objects::BehaviorSet::Space, sw) && types.get_bool(t, "Is_Special_Weapon_In_Space") &&
            types.get_int(t, "Special_Weapon_Index") >= 0)
            ++space_sw;
        if (types.has_behavior(t, objects::BehaviorSet::Land, lob)) ++land_lob;
        if (types.has_behavior(t, objects::BehaviorSet::Space, objects::beh::TacticalSuperWeapon)) ++tsw;
    }
    const objects::TypeIndex ion = types.resolve_name("Ground_Ion_Cannon"), ds = types.resolve_name("Death_Star");
    std::printf("foc: %u space special weapons, %u land lobbing superweapons, %u TSW types; Ground_Ion_Cannon recharge %.1f s x %d "
                "pulses, Death Star attack distance %.0f\n",
                space_sw, land_lob, tsw, static_cast<double>(ion != objects::kNone ? types.get_float(ion, "Projectile_Fire_Recharge_Seconds") : 0.0f),
                ion != objects::kNone ? types.get_int(ion, "Projectile_Fire_Pulse_Count") : 0,
                static_cast<double>(ds != objects::kNone ? types.get_float(ds, "TSW_Attack_Distance_From_Target") : 0.0f));
    CHECK(space_sw >= 2 && land_lob >= 1 && tsw >= 2);
    CHECK(ion != objects::kNone && types.get_float(ion, "Projectile_Fire_Recharge_Seconds") == 30.0f &&
          types.get_int(ion, "Projectile_Fire_Pulse_Count") == 3);
    CHECK(ds != objects::kNone && types.get_float(ds, "TSW_Attack_Distance_From_Target") == 5800.0f);
    const BattleCatalog catalog(types, files.get(), &db.constants(), &diag);
    test_foc_destroyer_droid(types, catalog);  // s78n t26.1
    test_foc_walk_transition(types);  // s78n t26 closing review
    // TRU1 t03 / t01 (legacy docs/re/TRU1_GRAVITY_FIELD.md §1.7, §2): the shipped generators, an affected type, the Magnepulse's 47
    // record. The Empire generator has no Gravity_Control_Field_Slow_Fraction (0: it slows nothing).
    {
        const char* names[] = {"U_Ground_Gravity_Generator", "Skirmish_Ground_Gravity_Generator_U", "Ground_Gravity_Generator",
                               "T2B_Tank", "Ground_Magnepulse_Cannon"};
        std::vector<uint32_t> want;
        for (const char* n : names) {
            const objects::TypeIndex x = types.resolve_name(n);
            CHECK(x != objects::kNone);
            if (x != objects::kNone) want.push_back(static_cast<uint32_t>(x));
        }
        if (want.size() == 5) {
            std::vector<uint32_t> idx;
            const BattleTables bt = catalog.build_battle(want, idx, false);
            CHECK(idx.size() == 5);
            if (idx.size() == 5) {
                const auto& u = bt.abilities.objects[idx[0]];
                const auto& s = bt.abilities.objects[idx[1]];
                const auto& e = bt.abilities.objects[idx[2]];
                const auto& tank = bt.abilities.objects[idx[3]];
                const auto& mag = bt.abilities.objects[idx[4]];
                std::printf("foc gravity: U range %.0f slow %.2f effect %s; skirmish %d %.0f %.2f; E range %.0f slow %.2f; T2B %d; "
                            "Magnepulse 47 records %zu, Requires_Base_Power %d\n",
                            static_cast<double>(u.gravity_field_range), static_cast<double>(u.gravity_field_slow_fraction),
                            u.gravity_field_effect.c_str(), s.gravity_field ? 1 : 0, static_cast<double>(s.gravity_field_range),
                            static_cast<double>(s.gravity_field_slow_fraction), static_cast<double>(e.gravity_field_range),
                            static_cast<double>(e.gravity_field_slow_fraction), tank.affected_by_gravity_field ? 1 : 0,
                            mag.unit_abilities.size(), bt.combat.units[idx[4]].requires_base_power ? 1 : 0);
                CHECK(u.gravity_field && u.gravity_field_range == 3000.0f && u.gravity_field_slow_fraction == 0.9f &&
                      u.gravity_field_effect == "Repulsor_Jammer_Effect" && !u.affected_by_gravity_field);
                CHECK(s.gravity_field && s.gravity_field_range == 3000.0f && s.gravity_field_slow_fraction == 0.9f);
                CHECK(e.gravity_field && e.gravity_field_range == 100000.0f && e.gravity_field_slow_fraction == 0.0f);
                CHECK(tank.affected_by_gravity_field && !tank.gravity_field);
                CHECK(mag.unit_abilities.size() == 1 && mag.unit_abilities[0].type == tactical::abilities::kFireLobbingSuperweapon &&
                      mag.countdown && bt.combat.units[idx[4]].requires_base_power);
            }
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        g_regen = g_regen || std::string(argv[i]) == "--regen";
        if (std::string(argv[i]) == "--golden-out" && i + 1 < argc) {  // wr1 t05
            g_regen = true;
            g_golden_out = argv[++i];
        }
    }
    if (g_regen && g_golden_out.empty()) {
        std::printf("%s: --regen / --write-golden needs --golden-out DIR (wr1 t07: no stored goldens in the source tree)\n", "alamo_sim_l1_tests");
        return 2;
    }
    const auto d = make_data();
    test_battle(*d);
    test_tsw_follow(*d);
    test_tsw_lost(*d);
    test_land(*d);
    test_environment_pick();  // cu8g t02
    test_environment(*d);     // cu8g t02 / t03
    test_pads(*d);  // Int-final
    test_pads_streams();  // #128 t02
    test_weapons_streams();  // #128 t03
    test_persist(*d);  // q6: persisted tactical built objects
    test_jet(*d);   // S7 t10 / t14
    test_deploy(*d);  // S7 t26
    test_deploy_extents(*d);  // s78n t10 review
    test_script_spawn(*d);  // q6 t12
    test_script_control(*d);  // STY1 t01
    test_sw_fire();   // command 25
    test_gravity_field();  // TRU1 t03
    test_blast_cap();      // ref5 t01
    test_foc();
    if (g_fail) {
        std::printf("alamo_sim_l1_tests: %d failure(s)\n", g_fail);
        return 1;
    }
    std::printf("alamo_sim_l1_tests: OK\n");
    return 0;
}
