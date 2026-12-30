// #1937 (19a.2 / 19a.3) + #1938 (19b.1): End-to-end windowless synthetic campaign lifecycle tests on ONE
// LiveSessionHost / SimOwner:
//   1. Single-SimOwner full campaign battle cycle:
//        Galaxy -> conflict prompt (Vote) -> Auto-Resolve -> write-back -> Galaxy
//        -> conflict prompt (Vote) -> Fight (Space battle) -> battle-entry [AutoSave] -> live orders
//        -> settle & write-back -> battle-end hold -> resume_galaxy_after_battle_end() -> Galaxy
//        -> conflict prompt (Vote) -> Fight (Land battle) -> battle-entry [AutoSave] -> live orders
//        -> settle & write-back -> Galaxy -> Campaign End (LiveCampaignEndSnapshot) -> clean teardown (0 leaked VMs).
//      Verifies monotonic mode_instance, pub->discontinuity == true on every transition, complete outgoing stream
//      drain on Battle -> Galaxy, and stale-mode command & poll rejection.
//   2. Transition saves & save/continue parity across ALL 5 campaign transition checkpoints:
//        pre-conflict galaxy, conflict prompt (Vote), mid-battle (Space), post-write-back galaxy, post-auto-resolve.
//      Compares uninterrupted play vs save/continue for admitted command bytes, per-tick CRCs, published
//      GalacticPanelSnapshot digests, and final outcomes.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "alamo/commands/command.hpp"
#include "alamo/commands/recording.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/core/profile.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "alamo/game/battle_audio_batch.hpp"
#include "alamo/game/battle_notice_batch.hpp"
#include "alamo/game/battle_transition.hpp"
#include "alamo/game/command_admission.hpp"
#include "alamo/game/galactic_admission.hpp"
#include "alamo/game/hud_feeds.hpp"
#include "alamo/game/game_data.hpp"
#include "alamo/game/game_info.hpp"
#include "alamo/game/game_session.hpp"
#include "alamo/game/live_session_host.hpp"
#include "alamo/game/recovery_save.hpp"
#include "alamo/game/story_capture.hpp"
#include "alamo/game/story_feedback.hpp"
#include "alamo/game/story_present.hpp"
#include "alamo/game/story_script.hpp"
#ifdef ALAMO_GAME_HAVE_UI
#include "alamo/ui/gui_script_lua.hpp"
#endif
#include "alamo/game/save_checkpoint.hpp"
#include "alamo/game/save_games.hpp"
#include "alamo/jobs/job_system.hpp"
#include "alamo/lua/lua_vm.hpp"
#include "alamo/lua/presentation.hpp"
#include "alamo/objects/object_store.hpp"
#include "alamo/render/galactic/galactic_panel_snapshot.hpp"
#include "alamo/sim/sim_host.hpp"
#include "alamo/sim/story_session.hpp"
#include "alamo/sim/tactical_battle.hpp"
#include "alamo/terrain/ted.hpp"
#include "alamo/test/galactic_dummies.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"

using namespace alamo;
namespace fs = std::filesystem;
using ::alamo::test::g_fail;
using ::alamo::test::write_file;

namespace {

const char* kTypes = R"(<GC1937>
 <Planet Name="P_Home"><Behavior>PLANET</Behavior><Terrain>Temperate</Terrain>
  <Planet_Credit_Value>100</Planet_Credit_Value>
  <Galactic_Position>0.0, 0.0, 0.0</Galactic_Position>
  <Max_Space_Base>3</Max_Space_Base><Additional_Population_Capacity>30</Additional_Population_Capacity>
  <Space_Tactical_Map>GC1937_SPACE.ted</Space_Tactical_Map>
  <Land_Tactical_Map>GC1937_LAND.ted</Land_Tactical_Map>
 </Planet>
 <Planet Name="P_Auto"><Behavior>PLANET</Behavior><Terrain>Temperate</Terrain>
  <Planet_Credit_Value>50</Planet_Credit_Value>
  <Galactic_Position>15.0, 0.0, 0.0</Galactic_Position>
  <Max_Space_Base>3</Max_Space_Base><Additional_Population_Capacity>20</Additional_Population_Capacity>
  <Space_Tactical_Map>GC1937_SPACE.ted</Space_Tactical_Map>
  <Land_Tactical_Map>GC1937_LAND.ted</Land_Tactical_Map>
 </Planet>
 <Planet Name="P_Fight"><Behavior>PLANET</Behavior><Terrain>Temperate</Terrain>
  <Planet_Credit_Value>50</Planet_Credit_Value>
  <Galactic_Position>0.0, 15.0, 0.0</Galactic_Position>
  <Max_Space_Base>3</Max_Space_Base><Additional_Population_Capacity>20</Additional_Population_Capacity>
  <Space_Tactical_Map>GC1937_SPACE.ted</Space_Tactical_Map>
  <Land_Tactical_Map>GC1937_LAND.ted</Land_Tactical_Map>
 </Planet>

 <Projectile Name="GC_Laser_Proj">
  <Max_Speed>250</Max_Speed><Projectile_Damage>500</Projectile_Damage>
  <Projectile_Max_Flight_Distance>8000</Projectile_Max_Flight_Distance>
  <Damage_Type>Damage_Laser</Damage_Type>
 </Projectile>

 <SpaceUnit Name="GC_Frigate"><Affiliation>Empire, Rebel</Affiliation><Victory_Relevant>Yes</Victory_Relevant>
  <Tactical_Health>2000</Tactical_Health><Max_Speed>6.0</Max_Speed><Max_Rate_Of_Turn>4.0</Max_Rate_Of_Turn>
  <Hyperspace>Yes</Hyperspace><Hyperspace_Speed>15.0</Hyperspace_Speed><AI_Combat_Power>300</AI_Combat_Power>
  <CategoryMask>Frigate</CategoryMask><Targeting_Max_Attack_Distance>7500</Targeting_Max_Attack_Distance>
  <Population_Value>2</Population_Value><Armor_Type>Armor_Ship</Armor_Type>
  <HardPoints>HP_GC_Laser</HardPoints>
  <Should_Be_Destroyed_When_All_Hardpoints_Destroyed>No</Should_Be_Destroyed_When_All_Hardpoints_Destroyed>
  <Behavior>SELECTABLE</Behavior><Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living>
  <SpaceBehavior>STARSHIP_LOCOMOTOR, REVEAL, TARGETING, WEAPON, UNIT_AI</SpaceBehavior>
  <Space_FOW_Reveal_Range>8000</Space_FOW_Reveal_Range>
  <Custom_Soft_Footprint_Radius>40</Custom_Soft_Footprint_Radius>
 </SpaceUnit>

 <SpaceUnit Name="GC_Scout"><Affiliation>Empire, Rebel</Affiliation><Victory_Relevant>Yes</Victory_Relevant>
  <Tactical_Health>10</Tactical_Health><Max_Speed>2.0</Max_Speed><Max_Rate_Of_Turn>2.0</Max_Rate_Of_Turn>
  <Hyperspace>Yes</Hyperspace><Hyperspace_Speed>1.0</Hyperspace_Speed><AI_Combat_Power>200</AI_Combat_Power>
  <CategoryMask>Corvette</CategoryMask><Population_Value>1</Population_Value><Armor_Type>Armor_Ship</Armor_Type>
  <Behavior>SELECTABLE</Behavior><Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living>
  <SpaceBehavior>STARSHIP_LOCOMOTOR, REVEAL</SpaceBehavior>
  <Space_FOW_Reveal_Range>1500</Space_FOW_Reveal_Range>
  <Custom_Soft_Footprint_Radius>30</Custom_Soft_Footprint_Radius>
 </SpaceUnit>

 <GroundVehicle Name="GC_Tank"><Affiliation>Empire, Rebel</Affiliation><Victory_Relevant>Yes</Victory_Relevant>
  <Tactical_Health>2000</Tactical_Health><Max_Speed>5.0</Max_Speed><Max_Rate_Of_Turn>6.0</Max_Rate_Of_Turn>
  <AI_Combat_Power>300</AI_Combat_Power><CategoryMask>Vehicle</CategoryMask><Population_Value>1</Population_Value>
  <Armor_Type>Armor_Default</Armor_Type><MovementClass>Tracked</MovementClass>
  <Targeting_Max_Attack_Distance>2000</Targeting_Max_Attack_Distance>
  <HardPoints>HP_GC_LandLaser</HardPoints>
  <Should_Be_Destroyed_When_All_Hardpoints_Destroyed>No</Should_Be_Destroyed_When_All_Hardpoints_Destroyed>
  <Behavior>SELECTABLE</Behavior><Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living>
  <LandBehavior>WALK_LOCOMOTOR, REVEAL, TARGETING, WEAPON, UNIT_AI</LandBehavior>
  <Reinforcement_Enabling_Radius>50</Reinforcement_Enabling_Radius>
  <Land_FOW_Reveal_Range>2000</Land_FOW_Reveal_Range>
  <Custom_Hard_XExtent>12</Custom_Hard_XExtent><Custom_Hard_YExtent>12</Custom_Hard_YExtent>
 </GroundVehicle>
 <GroundCompany Name="GC_Tank_Co"><Affiliation>Empire, Rebel</Affiliation>
  <Company_Units>GC_Tank</Company_Units><Max_Squad_Size>1</Max_Squad_Size>
  <Hyperspace>Yes</Hyperspace><Hyperspace_Speed>15.0</Hyperspace_Speed>
  <Population_Value>1</Population_Value><Build_Cost_Credits>100</Build_Cost_Credits>
  <AI_Combat_Power>300</AI_Combat_Power>
 </GroundCompany>

 <GroundInfantry Name="GC_Target_Trooper"><Affiliation>Empire, Rebel</Affiliation><Victory_Relevant>Yes</Victory_Relevant>
  <Tactical_Health>10</Tactical_Health><Max_Speed>1.5</Max_Speed><Max_Rate_Of_Turn>8.0</Max_Rate_Of_Turn>
  <AI_Combat_Power>200</AI_Combat_Power><CategoryMask>Infantry</CategoryMask><Population_Value>1</Population_Value>
  <Armor_Type>Armor_Default</Armor_Type><MovementClass>Infantry</MovementClass>
  <Behavior>SELECTABLE</Behavior><Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living>
  <LandBehavior>WALK_LOCOMOTOR, REVEAL</LandBehavior>
  <Land_FOW_Reveal_Range>400</Land_FOW_Reveal_Range>
  <Custom_Hard_XExtent>6</Custom_Hard_XExtent><Custom_Hard_YExtent>6</Custom_Hard_YExtent>
 </GroundInfantry>
 <GroundCompany Name="GC_Target_Squad"><Affiliation>Empire, Rebel</Affiliation>
  <Company_Units>GC_Target_Trooper</Company_Units><Max_Squad_Size>1</Max_Squad_Size>
  <Population_Value>1</Population_Value><Build_Cost_Credits>50</Build_Cost_Credits>
  <AI_Combat_Power>200</AI_Combat_Power>
 </GroundCompany>
 <GroundStructure Name="GC_Depot"><Affiliation>Empire, Rebel</Affiliation>
  <Build_Cost_Credits>200</Build_Cost_Credits><Build_Time_Seconds>60</Build_Time_Seconds>
 </GroundStructure>
</GC1937>
)";

const char* kHardpoints = R"(<HardPoints>
 <HardPoint Name="HP_GC_Laser"><Type>HARD_POINT_WEAPON_LASER</Type><Health>500</Health>
  <Is_Targetable>Yes</Is_Targetable><Is_Destroyable>Yes</Is_Destroyable>
  <Fire_Projectile_Type>GC_Laser_Proj</Fire_Projectile_Type>
  <Fire_Min_Recharge_Seconds>0.1</Fire_Min_Recharge_Seconds><Fire_Max_Recharge_Seconds>0.1</Fire_Max_Recharge_Seconds>
  <Fire_Pulse_Count>2</Fire_Pulse_Count><Fire_Pulse_Delay_Seconds>0.05</Fire_Pulse_Delay_Seconds>
  <Fire_Range_Distance>7500</Fire_Range_Distance><Fire_Cone_Width>360</Fire_Cone_Width><Fire_Cone_Height>180</Fire_Cone_Height>
 </HardPoint>
 <HardPoint Name="HP_GC_LandLaser"><Type>HARD_POINT_WEAPON_LASER</Type><Health>500</Health>
  <Is_Targetable>Yes</Is_Targetable><Is_Destroyable>Yes</Is_Destroyable>
  <Fire_Projectile_Type>GC_Laser_Proj</Fire_Projectile_Type>
  <Fire_Min_Recharge_Seconds>0.1</Fire_Min_Recharge_Seconds><Fire_Max_Recharge_Seconds>0.1</Fire_Max_Recharge_Seconds>
  <Fire_Pulse_Count>2</Fire_Pulse_Count><Fire_Pulse_Delay_Seconds>0.05</Fire_Pulse_Delay_Seconds>
  <Fire_Range_Distance>2000</Fire_Range_Distance><Fire_Cone_Width>360</Fire_Cone_Width><Fire_Cone_Height>180</Fire_Cone_Height>
 </HardPoint>
</HardPoints>
)";

const char* kFactions = R"(<Factions>
 <Faction Name="Empire"><Is_Playable>Yes</Is_Playable><Basic_AI>BasicEmpire</Basic_AI><Can_Control_Planets>Yes</Can_Control_Planets>
  <Land_Retreat_Countdown_Seconds>0.0</Land_Retreat_Countdown_Seconds>
  <Space_Tactical_Unit_Cap>20</Space_Tactical_Unit_Cap><Land_Tactical_Unit_Cap>20</Land_Tactical_Unit_Cap>
  <Base_Population_Capacity>40</Base_Population_Capacity></Faction>
 <Faction Name="Rebel"><Is_Playable>Yes</Is_Playable><Basic_AI>BasicRebel</Basic_AI><Can_Control_Planets>Yes</Can_Control_Planets>
  <Space_Tactical_Unit_Cap>20</Space_Tactical_Unit_Cap><Land_Tactical_Unit_Cap>20</Land_Tactical_Unit_Cap>
  <Base_Population_Capacity>40</Base_Population_Capacity></Faction>
</Factions>
)";

const char* kRoutes = R"(<TradeRoutes>
 <TradeRoute Name="R_HA"><Point_A>P_Home</Point_A><Point_B>P_Auto</Point_B></TradeRoute>
 <TradeRoute Name="R_HF"><Point_A>P_Home</Point_A><Point_B>P_Fight</Point_B></TradeRoute>
 <TradeRoute Name="R_AF"><Point_A>P_Auto</Point_A><Point_B>P_Fight</Point_B></TradeRoute>
</TradeRoutes>
)";

const char* kCampaigns = R"(<Campaigns>
 <Campaign Name="GC_LIFECYCLE">
  <Locations>P_Home, P_Auto, P_Fight</Locations>
  <Trade_Routes>R_HA, R_HF, R_AF</Trade_Routes>
  <Starting_Active_Player>Empire</Starting_Active_Player>
  <Starting_Credits>Empire, 5000</Starting_Credits>
  <Starting_Credits>Rebel, 5000</Starting_Credits>
  <Starting_Tech_Level>Empire, 1</Starting_Tech_Level>
  <Starting_Tech_Level>Rebel, 1</Starting_Tech_Level>
  <Human_Victory_Conditions>Galactic_All_Planets_Controlled</Human_Victory_Conditions>
  <AI_Player_Control>Empire, None</AI_Player_Control>
  <AI_Player_Control>Rebel, None</AI_Player_Control>
  <Starting_Forces>Empire, P_Home, GC_Frigate</Starting_Forces>
  <Starting_Forces>Empire, P_Home, GC_Frigate</Starting_Forces>
  <Starting_Forces>Empire, P_Home, GC_Tank_Co</Starting_Forces>
  <Starting_Forces>Empire, P_Home, GC_Tank_Co</Starting_Forces>
  <Starting_Forces>Rebel, P_Auto, GC_Scout</Starting_Forces>
  <Starting_Forces>Rebel, P_Fight, GC_Scout</Starting_Forces>
  <Starting_Forces>Rebel, P_Fight, GC_Target_Squad</Starting_Forces>
 </Campaign>
 <Campaign Name="GC_MENU_STORY">
  <Locations>P_Home, P_Auto</Locations>
  <Trade_Routes>R_HA</Trade_Routes>
  <Starting_Active_Player>Empire</Starting_Active_Player>
  <Starting_Credits>Empire, 0</Starting_Credits>
  <Starting_Credits>Rebel, 0</Starting_Credits>
  <Starting_Tech_Level>Empire, 1</Starting_Tech_Level>
  <Starting_Tech_Level>Rebel, 1</Starting_Tech_Level>
  <Story_Name>Empire, Story_Plots_GCMenu_Test.xml</Story_Name>
  <Human_Victory_Conditions>Galactic_All_Planets_Controlled</Human_Victory_Conditions>
  <AI_Player_Control>Empire, None</AI_Player_Control>
  <AI_Player_Control>Rebel, None</AI_Player_Control>
  <Starting_Forces>Empire, P_Home, GC_Frigate</Starting_Forces>
  <Starting_Forces>Rebel, P_Auto, GC_Scout</Starting_Forces>
 </Campaign>
</Campaigns>
)";

struct CampaignFixture {
    fs::path root;
    fs::path saves_dir;
    game::GameData data;
    bool ok = false;

    CampaignFixture() {
        root = fs::temp_directory_path() / "alamo_campaign_lifecycle_1937_test";
        saves_dir = root / "saves";
        std::error_code ec;
        remove_all_long(root, ec);
        fs::create_directories(saves_dir, ec);

        const fs::path x = root / "Data/XML";
        write_file(x / "GameObjectFiles.xml", "<GameObjectFiles><File>GCTypes.xml</File></GameObjectFiles>\n");
        write_file(x / "GCTypes.xml", ::alamo::test::with_galactic_dummies(kTypes));
        write_file(x / "HardPointDataFiles.xml", "<Hard_Point_Files><File>GCHardPoints.xml</File></Hard_Point_Files>\n");
        write_file(x / "GCHardPoints.xml", kHardpoints);
        write_file(x / "FactionFiles.xml", "<FactionFiles><File>GCFactions.xml</File></FactionFiles>\n");
        write_file(x / "GCFactions.xml", kFactions);
        write_file(x / "TradeRouteFiles.xml", "<TradeRouteFiles><File>GCRoutes.xml</File></TradeRouteFiles>\n");
        write_file(x / "GCRoutes.xml", kRoutes);
        write_file(x / "CampaignFiles.xml", "<CampaignFiles><File>GCCampaigns.xml</File></CampaignFiles>\n");
        write_file(x / "GCCampaigns.xml", kCampaigns);
        write_file(x / "Story_Plots_GCMenu_Test.xml",
                   "<Story_Mode_Plots>"
                   "<Lua_Script>GC_Menu_Test</Lua_Script>"
                   "<Active_Plot>Story_GCMenu_Test.xml</Active_Plot>"
                   "</Story_Mode_Plots>\n");
        write_file(x / "Story_GCMenu_Test.xml",
                   "<Story>\n"
                   " <Event Name=\"Boot_Menu\">"
                   "<Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>0</Event_Param1>"
                   "<Reward_Type>SCREEN_TEXT</Reward_Type><Reward_Param1>TEXT_GC_WELCOME</Reward_Param1>"
                   "<Story_Dialog>Story_Dialog_GCMenu_Test</Story_Dialog>"
                   "<Story_Chapter>0</Story_Chapter><Story_Dialog_Popup>False</Story_Dialog_Popup>"
                   "<Story_Tag>TAG_GC_MENU_INTRO</Story_Tag>"
                   "</Event>\n"
                   " <Event Name=\"Click_Start_Btn\">"
                   "<Event_Type>STORY_CLICK_GUI</Event_Type><Event_Param1>gc_btn_start</Event_Param1>"
                   "<Reward_Type>TRIGGER_AI</Reward_Type><Reward_Param1>GC_START_CLICKED</Reward_Param1>"
                   "<Reward_Param2>Empire</Reward_Param2>"
                   "<Perpetual>True</Perpetual>"
                   "</Event>\n"
                   " <Event Name=\"Launch_Target_GC\">"
                   "<Event_Type>STORY_AI_NOTIFICATION</Event_Type><Event_Param2>DO_LOAD_NEXT_GC</Event_Param2>"
                   "<Reward_Type>LOAD_CAMPAIGN</Reward_Type><Reward_Param1>GC_LIFECYCLE</Reward_Param1>"
                   "<Reward_Param2>0</Reward_Param2><Reward_Param3>1</Reward_Param3>"
                   "</Event>\n"
                   "</Story>\n");
        write_file(root / "Data/Scripts/Story/Story_Dialog_GCMenu_Test.txt",
                   "[CHAPTER 0]\nTITLE TEXT_GC_TITLE\nTEXT TEXT_GC_LINE0\n");
        write_file(root / "Data/Scripts/Story/GC_Menu_Test.lua",
                   "function Base_Definitions()\n"
                   "  ServiceRate = 0.05\n"
                   "  Story_Lua_Probe_2036()\n"  // #2036: an undefined call, a [story lua] message at load
                   "end\n"
                   "function main()\n"
                   "  GUI_Component_Visibility(\"gc_btn_start\", true)\n"
                   "  GUI_Component_Enable(\"gc_btn_start\", true)\n"
                   "  GUI_Component_Text(\"gc_btn_start\", \"TEXT_GC_START\")\n"
                   "  GUI_Button_Icon(\"gc_btn_start\", \"i_start.tga\", 1, 1, 1, 1)\n"
                   "  local empire = Find_Player(\"Empire\")\n"
                   "  local launched = false\n"
                   "  while true do\n"
                   "    if not launched and Check_Story_Flag(empire, \"GC_START_CLICKED\", nil, true) then\n"
                   "      launched = true\n"
                   "      GUI_Component_Text(\"gc_status\", \"TEXT_GC_CLICKED\")\n"
                   "      Story_Event(\"DO_LOAD_NEXT_GC\")\n"
                   "    end\n"
                   "    coroutine.yield(true)\n"
                   "  end\n"
                   "end\n");
        write_file(x / "GameConstants.xml",
                   "<GameConstants>\n"
                   " <Damage_Types>Damage_Default, Damage_Laser</Damage_Types>\n"
                   " <Armor_Types>Armor_Default, Armor_Ship</Armor_Types>\n"
                   " <Damage_To_Armor_Mod>Damage_Laser, Armor_Ship, 1.0</Damage_To_Armor_Mod>\n"
                   " <Damage_To_Armor_Mod>Damage_Laser, Armor_Default, 1.0</Damage_To_Armor_Mod>\n"
                   " <MaximumFleetMovementDistance>500.0</MaximumFleetMovementDistance>\n"
                   " <AutoResolveDisplayTime>0.1</AutoResolveDisplayTime>\n"
                   " <Space_Auto_Resolve_Delay_Seconds>0.0</Space_Auto_Resolve_Delay_Seconds>\n"
                   " <Land_Auto_Resolve_Delay_Seconds>0.0</Land_Auto_Resolve_Delay_Seconds>\n"
                   " <Land_Retreat_Allowed_Countdown_Seconds>0.0</Land_Retreat_Allowed_Countdown_Seconds>\n"
                   "</GameConstants>\n");

        fs::create_directories(root / "Data/Art/Maps", ec);
        {
            terrain::MapData space;
            space.space.present = true;
            space.playable.present = space.playable.has_outer_box = true;
            for (int i = 0; i < 3; ++i) {
                space.space.playable_min[i] = -2000.0f;
                space.space.playable_max[i] = 2000.0f;
                space.playable.outer_min[i] = -2000.0f;
                space.playable.outer_max[i] = 2000.0f;
            }
            const std::vector<uint8_t> ted = terrain::write_ted(space);
            write_file(root / "Data/Art/Maps/GC1937_SPACE.ted",
                       std::string_view(reinterpret_cast<const char*>(ted.data()), ted.size()));
        }
        {
            terrain::MapData land;
            land.space.present = false;
            land.terrain.present = true;
            land.terrain.width = 32;
            land.terrain.height = 32;
            land.terrain.heights.assign(32u * 32u, int16_t{0});
            land.passability_present = true;
            land.passability.assign(32u * 32u, 1u);
            land.playable.present = land.playable.has_outer_box = true;
            land.playable.outer_min[0] = 40.0f;
            land.playable.outer_min[1] = 40.0f;
            land.playable.outer_min[2] = 0.0f;
            land.playable.outer_max[0] = 560.0f;
            land.playable.outer_max[1] = 560.0f;
            land.playable.outer_max[2] = 100.0f;
            const std::vector<uint8_t> ted = terrain::write_ted(land);
            write_file(root / "Data/Art/Maps/GC1937_LAND.ted",
                       std::string_view(reinterpret_cast<const char*>(ted.data()), ted.size()));
        }

        std::string err;
        ok = game::load_game_data_dir(path_to_utf8(root), data, &err);
        if (!ok) std::fprintf(stderr, "campaign fixture load failed: %s\n", err.c_str());
    }

    ~CampaignFixture() {
        std::error_code ec;
        remove_all_long(root, ec);
    }

    game::SessionSpec make_campaign_spec(uint32_t seed = 1937) const {
        game::SessionSpec s;
        s.kind = game::SessionKind::Campaign;
        s.campaign = "GC_LIFECYCLE";
        s.faction = "Empire";
        s.seed = seed;
        s.ask_battle_choice = true;
        s.battle_max_frames = 300;
        s.battle_end_hold_frames = 0;
        s.battle_order_interval = 1;
        return s;
    }
};

std::vector<game::AdmissionAck> wait_replies(game::CommandAdmissionQueue& q, size_t expected,
                                             uint32_t timeout_ms = 5000) {
    std::vector<game::AdmissionAck> out;
    const auto dl = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (out.size() < expected && std::chrono::steady_clock::now() < dl) {
        std::vector<game::AdmissionAck> chunk;
        q.take_replies(chunk);
        for (auto& a : chunk) out.push_back(std::move(a));
        if (out.size() < expected) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return out;
}

template <typename Fn>
auto wait_opt(Fn&& fn, uint32_t timeout_ms = 5000) -> decltype(fn()) {
    const auto dl = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < dl) {
        if (auto v = fn()) return v;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return {};
}

// Drives exactly ONE galactic campaign tick deterministically via CampaignPollChannel and waits for its publication.
std::shared_ptr<const game::SimOwnerPublication> step_galactic_poll(game::LiveSessionHost& host, uint64_t& fid,
                                                                    uint32_t& clock_ms, uint32_t timeout_ms = 3000) {
    if (!host.owner()) return nullptr;
    const auto before = host.owner()->latest_publication();
    const uint64_t prev_seq = before ? before->timing.sequence : 0;
    ++fid;
    clock_ms += 40;  // >= 33 ms galactic period -> guarantees 1 tick per Begin
    if (!host.post_campaign_begin(fid, clock_ms)) return nullptr;
    (void)host.post_campaign_after_present(fid, clock_ms + 16);
    const auto pub = host.owner()->wait_publication(prev_seq + 1, timeout_ms);
    if (!pub || pub->timing.sequence <= prev_seq) return nullptr;
    return pub;
}

bool session_paused(game::LiveSessionHost& h) {
    auto answer = std::make_shared<std::promise<bool>>();
    auto paused = answer->get_future();
    if (!h.owner()->enqueue_session_op([answer](game::GameSession& s) { answer->set_value(s.paused()); })) return false;
    return paused.wait_for(std::chrono::seconds(5)) == std::future_status::ready && paused.get();
}

const render::GalacticPlanetPanelSnap::PlanetEntry* find_planet(const render::GalacticPanelSnapshot& p, std::string_view name) {
    for (const auto& row : p.planets.planets) {
        if (row.row_name == name) return &row;
    }
    return nullptr;
}

const render::GalacticFleetPanelSnap::FleetEntry* find_player_fleet_at(const render::GalacticPanelSnapshot& p, int32_t owner,
                                                      PlanetIndex planet) {
    for (const auto& f : p.fleets.fleets) {
        if (f.owner == owner && f.planet == planet && !f.moving) return &f;
    }
    return nullptr;
}

// #1821: what the HUD sends for a fleet dropped on a planet's ground forces, on the map and in the organiser.
commands::EventData land_drop(uint32_t planet_id, uint32_t fleet_id) {
    return commands::fleet_management_event(commands::kFleetLand, planet_id, fleet_id, commands::kNoObject);
}

// Every ground company `owner` holds, in fleets and on surfaces, by object id (sorted; a doubled unit shows twice).
std::vector<uint32_t> ground_companies(const render::GalacticPanelSnapshot& p, int32_t owner) {
    std::vector<uint32_t> out;
    for (const auto& f : p.fleets.fleets)
        for (const auto& m : f.members)
            if (m.owner == owner && m.ground_unit) out.push_back(m.id);
    for (const auto& pl : p.planets.planets)
        for (const auto& u : pl.surface)
            if (u.owner == owner) out.push_back(u.id);
    std::sort(out.begin(), out.end());
    return out;
}

std::vector<uint32_t> collect_local_battle_units(game::GameSession& s) {
    std::vector<uint32_t> out;
    const sim::TacticalBattle* b = s.battle();
    const auto* mode = s.host().modes().top_tactical();
    if (!b || !mode) return out;
    const objects::ObjectStore& store = mode->primary();
    for (const objects::ObjectId id : b->movement().unit_ids()) {
        const objects::ObjectHandle h = store.find(id);
        if (store.alive(h) && store.owner(h) == s.local_player()) {
            out.push_back(static_cast<uint32_t>(id));
        }
    }
    return out;
}

std::vector<uint8_t> recording_batch_bytes(const commands::CommandRecording& rec) {
    commands::CommandRecording norm;
    norm.config = rec.config;
    norm.config.first_tick = 0;
    norm.batches = rec.batches;
    return norm.to_bytes();
}

bool save_checkpoint_now(game::LiveSessionHost& host, const fs::path& dir, const std::string& name,
                         int64_t saved_at, std::string& out_path, const game::GamePresentationSaveData& pres = {}) {
    game::SaveCheckpointRequest sreq;
    sreq.name = name;
    sreq.title = name;
    sreq.saved_at = saved_at;
    sreq.dir = path_to_utf8(dir);
    if (!host.request_save(sreq)) return false;
    auto cp = wait_opt([&] { return host.poll_save_checkpoint(); }, 5000);
    if (!cp || !cp->ok) return false;
    std::string werr;
    if (!game::write_checkpoint_file(*cp, pres, path_to_utf8(dir), name, &out_path, &werr)) return false;
    if (cp->has_pending_crc) (void)host.commit_saved_crc(cp->pending_crc);
    return fs::exists(out_path);
}

// ------------------------------------------------------------------ 1. Single-SimOwner Full Campaign Battle Cycle
void test_single_owner_full_campaign_cycle_1937(const CampaignFixture& f) {
    const uint64_t base_vms = lua::live_lua_vm_count();
    const fs::path run_saves = f.saves_dir / "t1_cycle";
    std::error_code ec;
    fs::create_directories(run_saves, ec);

    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::CommandAdmissionQueue queue;
    game::OrderedBattleAudioStream audio_stream;
    game::OrderedBattleNoticeStream notice_stream;

    std::mutex unit_mu;
    std::vector<uint32_t> battle_local_units;
    std::atomic<uint32_t> enter_count{0};
    std::atomic<uint32_t> exit_count{0};
    std::atomic<uint32_t> drained_audio_on_exit{0};
    std::atomic<uint32_t> drained_notice_on_exit{0};

    game::LiveSessionConfig cfg;
    cfg.data = &f.data;
    cfg.sim_js = &js;
    cfg.spec = f.make_campaign_spec(1937);
    cfg.saves_dir = path_to_utf8(run_saves);
    cfg.session_title = "Campaign Lifecycle 1937";
    cfg.autosave_time = 1000;
    cfg.crc_cadence = 1;
    cfg.start_paused = false;
    cfg.realtime_pacing = false;
    cfg.enable_campaign_poll = true;
    cfg.hold_on_battle_enter = true;
    cfg.admission_queue = &queue;
    cfg.on_battle_enter = [&](game::GameSession& s, std::shared_ptr<const void>&, std::string&) {
        enter_count.fetch_add(1, std::memory_order_relaxed);
        std::lock_guard<std::mutex> lk(unit_mu);
        battle_local_units = collect_local_battle_units(s);
        return true;
    };
    cfg.on_battle_exit = [&](const game::GameSession& s) {
        exit_count.fetch_add(1, std::memory_order_relaxed);
        game::BattleAudioTickBatch ab;
        ab.tick = s.host().frame();
        (void)audio_stream.publish(std::move(ab));
        game::BattleNoticeTickBatch nb;
        nb.tick = s.host().frame();
        (void)notice_stream.publish(std::move(nb));
        drained_audio_on_exit.fetch_add(1, std::memory_order_relaxed);
        drained_notice_on_exit.fetch_add(1, std::memory_order_relaxed);
    };

    game::LiveSessionHost host;
    std::string err;
    CHECK(host.start(std::move(cfg), &err));
    if (!err.empty()) std::fprintf(stderr, "t1 start err: %s\n", err.c_str());
    CHECK(host.owner() != nullptr);
    CHECK(host.campaign_poll() != nullptr);
    const std::thread::id owner_tid = host.owner()->owner_thread_id();
    CHECK(owner_tid != std::this_thread::get_id());
    const uint64_t gen = host.session_generation();
    const uint64_t galaxy_mode_0 = host.mode_instance();
    CHECK(galaxy_mode_0 >= 2);
    CHECK(!host.in_battle());

    auto panels = host.latest_galactic_panels();
    CHECK(panels != nullptr);
    if (!panels) {
        host.stop_and_join();
        return;
    }
    const int32_t me = panels->local_player;
    const auto* p_home = find_planet(*panels, "P_Home");
    const auto* p_auto = find_planet(*panels, "P_Auto");
    const auto* p_fight = find_planet(*panels, "P_Fight");
    CHECK(p_home && p_auto && p_fight);
    if (!p_home || !p_auto || !p_fight) {
        host.stop_and_join();
        return;
    }
    const auto* home_fleet = find_player_fleet_at(*panels, me, p_home->row);
    CHECK(home_fleet != nullptr);
    CHECK(!p_home->surface.empty());
    if (!home_fleet) {
        host.stop_and_join();
        return;
    }

    uint64_t fid = 0;
    uint32_t clock_ms = 1000;
    const uint32_t fleet_id = home_fleet->id;
    const uint32_t auto_id = p_auto->id;
    const uint32_t fight_id = p_fight->id;

    {  // Fleet and garrison drops of a paused player are dropped, not kept for the resume (0x5af260, 0x3c4460).
        const auto troops = ground_companies(*panels, me);
        CHECK(queue.enqueue_control(gen, host.mode_instance(), {game::ControlOpKind::Pause, true}).accepted());
        for (const commands::EventData& ev :
             {commands::fleet_management_event(commands::kFleetLaunch, fleet_id, commands::kNoObject, commands::kNoObject),
              commands::ev::move_object_to_object(fleet_id, auto_id)})
            CHECK(queue.enqueue(game::build_galactic_order_request(panels.get(), gen, host.mode_instance(), ev)).accepted());
        CHECK(queue.enqueue_control(gen, host.mode_instance(), {game::ControlOpKind::Resume}).accepted());
        CHECK(host.wake_controls());
        const auto acks = wait_replies(queue, 4);
        CHECK(acks.size() == 4);
        if (acks.size() == 4) CHECK(acks[0].scheduled() && acks[1].refused() && acks[2].refused() && acks[3].scheduled());
        for (int i = 0; i < 4; ++i) CHECK(step_galactic_poll(host, fid, clock_ms) != nullptr);
        panels = host.latest_galactic_panels();
        CHECK(ground_companies(*panels, me) == troops && find_planet(*panels, "P_Home")->surface.size() == troops.size());
        CHECK(find_player_fleet_at(*panels, me, find_planet(*panels, "P_Home")->row) != nullptr);
        p_home = find_planet(*panels, "P_Home");
        p_auto = find_planet(*panels, "P_Auto");
        p_fight = find_planet(*panels, "P_Fight");
    }

    // Launch all ground companies at P_Home into our fleet so the fleet can invade P_Auto and P_Fight.
    for (const auto& u : p_home->surface) {
        auto req = game::build_galactic_order_request(
            panels.get(), gen, host.mode_instance(),
            commands::fleet_management_event(commands::kFleetLaunch, fleet_id, fleet_id, u.id));
        CHECK(queue.enqueue(std::move(req)).accepted());
    }
    CHECK(host.wake_controls());
    const auto launch_acks = wait_replies(queue, p_home->surface.size());
    CHECK(launch_acks.size() == p_home->surface.size());
    for (const auto& a : launch_acks) CHECK(a.scheduled());
    for (int i = 0; i < 4; ++i) CHECK(step_galactic_poll(host, fid, clock_ms) != nullptr);

    // ---- Stage 1: Galaxy -> conflict prompt (Vote) -> Auto-Resolve -> write-back -> Galaxy ----
    panels = host.latest_galactic_panels();
    CHECK(panels != nullptr);
    {
        auto req = game::build_galactic_order_request(
            panels.get(), gen, host.mode_instance(), commands::ev::move_object_to_object(fleet_id, auto_id));
        CHECK(queue.enqueue(std::move(req)).accepted());
        CHECK(host.wake_controls());
        const auto acks = wait_replies(queue, 1);
        CHECK(acks.size() == 1 && acks[0].scheduled());
    }

    bool saw_auto_prompt = false;
    for (int i = 0; i < 300; ++i) {
        CHECK(step_galactic_poll(host, fid, clock_ms) != nullptr);
        panels = host.latest_galactic_panels();
        if (panels && panels->advisor.prompt.pending && !panels->advisor.prompt.land) {
            saw_auto_prompt = true;
            break;
        }
    }
    CHECK(saw_auto_prompt);
    game::BattleTransition banner;
    CHECK(banner.new_results(panels->advisor.conflict_log).empty() && banner.prompt_due(panels->advisor));
    banner.open_prompt();
    CHECK(banner.answer(true) == game::BattleTransition::Choice::AutoResolve);
    const auto enemies = panels->advisor.prompt.right.members, own = panels->advisor.prompt.left.members;
    CHECK(!enemies.empty() && !own.empty());

    {
        auto req = game::build_galactic_special_request(
            *panels, game::GalacticSpecialAction::choose_battle(galactic::BattleChoice::AutoResolve), gen,
            host.mode_instance());
        CHECK(req.has_value());
        if (req) {
            CHECK(queue.enqueue(std::move(*req)).accepted());
            CHECK(host.wake_controls());
            const auto acks = wait_replies(queue, 1);
            CHECK(acks.size() == 1 && acks[0].scheduled());
            banner.answer_sent(acks[0].id);
        }
    }
    CHECK(!banner.prompt_due(panels->advisor));  // the panels the answer was given on

    size_t results = 0;
    for (int i = 0; i < 120; ++i) {
        CHECK(step_galactic_poll(host, fid, clock_ms) != nullptr);
        panels = host.latest_galactic_panels();
        CHECK(!banner.prompt_due(panels->advisor));
        for (const auto& e : banner.new_results(panels->advisor.conflict_log)) {
            ++results;
            CHECK(e.how == 1 && e.winner == me && e.defender_losses == enemies.size());
            // the panels that bring the result no longer hold the lost ships, so the results screen lists them
            const auto lost = [&](const auto& side) {
                return static_cast<size_t>(std::ranges::count_if(side, [&](const auto& m) { return panels->find_object_type(m.id) == galactic::kNoIndex; }));
            };
            CHECK(lost(enemies) == enemies.size() && lost(own) == e.attacker_losses);
        }
    }
    CHECK(results == 1 && !banner.choosing());
    CHECK(!host.in_battle());
    CHECK(host.owner()->owner_thread_id() == owner_tid);

    // Invade undefended P_Auto (if still Rebel-owned) to claim the planet peacefully.
    panels = host.latest_galactic_panels();
    if (panels) {
        const auto* pa = find_planet(*panels, "P_Auto");
        if (pa && pa->owner != me) {
            const auto troops = ground_companies(*panels, me);
            CHECK(troops.size() == 2);
            const auto* over = find_player_fleet_at(*panels, me, pa->row);
            CHECK(over != nullptr);
            auto req = game::build_galactic_order_request(panels.get(), gen, host.mode_instance(),
                                                          land_drop(auto_id, over ? over->id : fleet_id));
            CHECK(queue.enqueue(std::move(req)).accepted());
            CHECK(host.wake_controls());
            const auto acks = wait_replies(queue, 1);
            CHECK(acks.size() == 1 && acks[0].scheduled());
            for (int i = 0; i < 6; ++i) CHECK(step_galactic_poll(host, fid, clock_ms) != nullptr);
            CHECK(ground_companies(*host.latest_galactic_panels(), me) == troops);
        }
        panels = host.latest_galactic_panels();
        const auto* pa_after = panels ? find_planet(*panels, "P_Auto") : nullptr;
        CHECK(pa_after && pa_after->owner == me);
    }

    // Re-launch any landed tanks at P_Auto back into our fleet before attacking P_Fight.
    panels = host.latest_galactic_panels();
    if (panels) {
        const auto* pa = find_planet(*panels, "P_Auto");
        const auto* fl = pa ? find_player_fleet_at(*panels, me, pa->row) : nullptr;
        if (pa && fl && !pa->surface.empty()) {
            for (const auto& u : pa->surface) {
                auto req = game::build_galactic_order_request(
                    panels.get(), gen, host.mode_instance(),
                    commands::fleet_management_event(commands::kFleetLaunch, fl->id, fl->id, u.id));
                CHECK(queue.enqueue(std::move(req)).accepted());
            }
            CHECK(host.wake_controls());
            const auto acks = wait_replies(queue, pa->surface.size());
            CHECK(acks.size() == pa->surface.size());
            for (int i = 0; i < 4; ++i) CHECK(step_galactic_poll(host, fid, clock_ms) != nullptr);
        }
    }

    // ---- Stage 2: Galaxy -> conflict prompt (Vote) -> Fight (Space battle) -> Galaxy on SAME SimOwner ----
    panels = host.latest_galactic_panels();
    const auto* fl_before_space =
        panels ? find_player_fleet_at(*panels, me, find_planet(*panels, "P_Auto")->row) : nullptr;
    CHECK(fl_before_space != nullptr);
    const uint32_t strike_fleet_id = fl_before_space ? fl_before_space->id : fleet_id;
    {
        auto req = game::build_galactic_order_request(
            panels.get(), gen, host.mode_instance(), commands::ev::move_object_to_object(strike_fleet_id, fight_id));
        CHECK(queue.enqueue(std::move(req)).accepted());
        CHECK(host.wake_controls());
        const auto acks = wait_replies(queue, 1);
        CHECK(acks.size() == 1 && acks[0].scheduled());
    }

    bool saw_space_prompt = false;
    for (int i = 0; i < 300; ++i) {
        CHECK(step_galactic_poll(host, fid, clock_ms) != nullptr);
        panels = host.latest_galactic_panels();
        if (panels && panels->advisor.prompt.pending && !panels->advisor.prompt.land) {
            saw_space_prompt = true;
            break;
        }
    }
    CHECK(saw_space_prompt);
    const uint64_t galaxy_mode_before_space = host.mode_instance();

    {
        auto req = game::build_galactic_special_request(
            *panels, game::GalacticSpecialAction::choose_battle(galactic::BattleChoice::Fight), gen,
            galaxy_mode_before_space);
        CHECK(req.has_value());
        if (req) {
            CHECK(queue.enqueue(std::move(*req)).accepted());
            CHECK(host.wake_controls());
            const auto acks = wait_replies(queue, 1);
            CHECK(acks.size() == 1 && acks[0].scheduled());
        }
    }

    std::optional<game::LiveBattleEnterSnapshot> space_enter;
    bool saw_enter_discontinuity = false;
    for (int i = 0; i < 60 && !space_enter; ++i) {
        const auto pub = step_galactic_poll(host, fid, clock_ms);
        if (pub && pub->discontinuity && pub->in_battle) saw_enter_discontinuity = true;
        space_enter = host.take_battle_enter();
    }
    CHECK(space_enter.has_value());
    CHECK(saw_enter_discontinuity);
    CHECK(host.in_battle());
    CHECK(host.owner()->owner_thread_id() == owner_tid);
    uint64_t space_battle_mode = 0;
    if (space_enter) {
        space_battle_mode = space_enter->mode_instance;
        CHECK(space_enter->space);
        CHECK(!space_enter->from_save);
        // #2066: the battle-end dialog's place and the linked overlay read these (an unlinked battle: no presentation)
        CHECK(space_enter->planet != kInvalidPlanet && !space_enter->map.empty());
        CHECK(!space_enter->linked && !space_enter->presentation_a && !space_enter->presentation_b);
        CHECK(space_enter->battle_frame < 4);
        CHECK(space_enter->autosave && !host.autosave_written() && !host.battle_enter()->autosave);
        if (space_enter->autosave) CHECK(host.write_battle_autosave(*space_enter->autosave, {}));
        CHECK(host.autosave_written() && fs::exists(host.autosave_path()));
        CHECK(space_battle_mode > galaxy_mode_before_space);
    }

    // Verify stale command and stale campaign poll tagged with outgoing galaxy mode are REJECTED!
    {
        const auto stale_cmd = queue.enqueue_command(gen, galaxy_mode_before_space, commands::ev::stop());
        CHECK(stale_cmd.accepted());
        CHECK(host.wake_controls());
        const auto stale_replies = wait_replies(queue, 1);
        CHECK(stale_replies.size() == 1 && stale_replies[0].refused() &&
              stale_replies[0].refusal == game::AdmissionRefusal::StaleMode);

        const uint64_t stale_polls_before = host.campaign_poll_stats().rejected_stale_mode;
        CHECK(!host.campaign_poll()->post_begin(gen, static_cast<uint32_t>(galaxy_mode_before_space), ++fid, clock_ms));
        CHECK(host.campaign_poll_stats().rejected_stale_mode == stale_polls_before + 1);
    }

    {
        std::vector<uint32_t> units;
        {
            std::lock_guard<std::mutex> lk(unit_mu);
            units = battle_local_units;
        }
        CHECK(!units.empty());
        CHECK(queue.enqueue_command(gen, space_battle_mode, commands::ev::select(units), std::nullopt, units).accepted());
        CHECK(queue.enqueue_command(gen, space_battle_mode, commands::ev::move_to_position(0.0f, 0.0f, 0.0f)).accepted());
        CHECK(host.wake_controls());
        const auto battle_acks = wait_replies(queue, 2);
        CHECK(battle_acks.size() == 2 && battle_acks[0].scheduled() && battle_acks[1].scheduled());
    }
    CHECK(host.resume_after_battle_enter());

    const auto space_end = wait_opt([&] { return host.battle_end(); }, 10000);
    CHECK(space_end.has_value());
    if (space_end) {
        CHECK(space_end->victory);
        CHECK(space_end->winner_faction == "Empire");
        // #2044: each battle's own summary facts (the second battle's too), as the inline battle-end screen reads them
        CHECK(space_end->facts.valid && space_end->facts.frames > 0 && space_end->facts.winner >= 0);
        CHECK(!space_end->facts.losses.empty() && !space_end->facts.music_faction.empty());
    }
    CHECK(!host.in_battle());
    CHECK(host.owner()->owner_thread_id() == owner_tid);
    CHECK(exit_count.load() == 1);
    CHECK(drained_audio_on_exit.load() == 1 && drained_notice_on_exit.load() == 1);
    CHECK(audio_stream.pending_count() >= 1 && notice_stream.pending_count() >= 1);
    audio_stream.acknowledge(audio_stream.committed_cursor());
    notice_stream.acknowledge(notice_stream.committed_cursor());
    CHECK(audio_stream.pending_count() == 0 && notice_stream.pending_count() == 0);
    const uint64_t galaxy_mode_after_space = host.mode_instance();
    CHECK(galaxy_mode_after_space > space_battle_mode);
    {
        const auto pub = host.owner()->latest_publication();
        CHECK(pub != nullptr && pub->discontinuity && !pub->in_battle && pub->mode_instance == galaxy_mode_after_space);
    }

    // Verify battle-end hold prevents galaxy ticks until resume_galaxy_after_battle_end().
    {
        const uint64_t seq_held = host.owner()->latest_publication()->timing.sequence;
        ++fid;
        clock_ms += 40;
        CHECK(host.post_campaign_begin(fid, clock_ms));
        (void)host.post_campaign_after_present(fid, clock_ms + 16);
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        CHECK(host.owner()->latest_publication()->timing.sequence == seq_held);
    }
    CHECK(host.resume_galaxy_after_battle_end());
    CHECK(!host.battle_end().has_value());
    CHECK(step_galactic_poll(host, fid, clock_ms) != nullptr);

    // ---- Stage 3: Galaxy -> conflict prompt (Vote) -> Fight (Land battle) -> Galaxy on SAME SimOwner ----
    panels = host.latest_galactic_panels();
    CHECK(panels != nullptr);
    const auto strike_troops = ground_companies(*panels, me);
    CHECK(strike_troops.size() == 2);
    {
        const auto* over = find_player_fleet_at(*panels, me, find_planet(*panels, "P_Fight")->row);
        CHECK(over != nullptr);
        auto req = game::build_galactic_order_request(panels.get(), gen, host.mode_instance(),
                                                      land_drop(fight_id, over ? over->id : strike_fleet_id));
        CHECK(queue.enqueue(std::move(req)).accepted());
        CHECK(host.wake_controls());
        const auto acks = wait_replies(queue, 1);
        CHECK(acks.size() == 1 && acks[0].scheduled());
    }

    bool saw_land_prompt = false;
    for (int i = 0; i < 60; ++i) {
        CHECK(step_galactic_poll(host, fid, clock_ms) != nullptr);
        panels = host.latest_galactic_panels();
        if (panels && panels->advisor.prompt.pending && panels->advisor.prompt.land) {
            saw_land_prompt = true;
            break;
        }
    }
    CHECK(saw_land_prompt);
    CHECK(ground_companies(*panels, me) == strike_troops);
    const uint64_t galaxy_mode_before_land = host.mode_instance();

    {
        auto req = game::build_galactic_special_request(
            *panels, game::GalacticSpecialAction::choose_battle(galactic::BattleChoice::Fight), gen,
            galaxy_mode_before_land);
        CHECK(req.has_value());
        if (req) {
            CHECK(queue.enqueue(std::move(*req)).accepted());
            CHECK(host.wake_controls());
            const auto acks = wait_replies(queue, 1);
            CHECK(acks.size() == 1 && acks[0].scheduled());
        }
    }

    std::optional<game::LiveBattleEnterSnapshot> land_enter;
    bool saw_land_discontinuity = false;
    for (int i = 0; i < 60 && !land_enter; ++i) {
        const auto pub = step_galactic_poll(host, fid, clock_ms);
        if (pub && pub->discontinuity && pub->in_battle) saw_land_discontinuity = true;
        land_enter = host.take_battle_enter();
    }
    CHECK(land_enter.has_value());
    CHECK(saw_land_discontinuity);
    CHECK(host.in_battle());
    CHECK(host.owner()->owner_thread_id() == owner_tid);
    uint64_t land_battle_mode = 0;
    if (land_enter) {
        land_battle_mode = land_enter->mode_instance;
        CHECK(!land_enter->space);
        CHECK(land_enter->autosave && !host.autosave_written());
        if (land_enter->autosave) CHECK(host.write_battle_autosave(*land_enter->autosave, {}));
        CHECK(host.autosave_written() && fs::exists(host.autosave_path()));
        CHECK(land_battle_mode > galaxy_mode_before_land);
    }

    {
        std::vector<uint32_t> units;
        {
            std::lock_guard<std::mutex> lk(unit_mu);
            units = battle_local_units;
        }
        if (!units.empty()) {
            CHECK(queue.enqueue_command(gen, land_battle_mode, commands::ev::select(units), std::nullopt, units)
                      .accepted());
            CHECK(queue.enqueue_command(gen, land_battle_mode, commands::ev::move_to_position(300.0f, 300.0f, 0.0f))
                      .accepted());
            CHECK(host.wake_controls());
            const auto lacks = wait_replies(queue, 2);
            CHECK(lacks.size() == 2 && lacks[0].scheduled() && lacks[1].scheduled());
        }
    }
    CHECK(host.resume_after_battle_enter());

    const auto land_end = wait_opt([&] { return host.battle_end(); }, 10000);
    CHECK(land_end.has_value());
    if (land_end) {
        CHECK(land_end->victory);
        CHECK(land_end->winner_faction == "Empire");
        // #2044: each battle's own summary facts (the second battle's too), as the inline battle-end screen reads them
        CHECK(land_end->facts.valid && land_end->facts.frames > 0 && land_end->facts.winner >= 0);
        CHECK(!land_end->facts.losses.empty() && !land_end->facts.music_faction.empty());
        // #1818: the company, not its trooper
        const auto squad = static_cast<uint32_t>(f.data.types.resolve_name("GC_Target_Squad"));
        CHECK(std::all_of(land_end->facts.losses.begin(), land_end->facts.losses.end(), [&](const auto& l) { return l.type == squad; }));
    }
    CHECK(!host.in_battle());
    CHECK(host.owner()->owner_thread_id() == owner_tid);
    CHECK(exit_count.load() == 2);
    CHECK(audio_stream.pending_count() >= 1 && notice_stream.pending_count() >= 1);
    audio_stream.acknowledge(audio_stream.committed_cursor());
    notice_stream.acknowledge(notice_stream.committed_cursor());
    CHECK(audio_stream.pending_count() == 0 && notice_stream.pending_count() == 0);
    const uint64_t galaxy_mode_after_land = host.mode_instance();
    CHECK(galaxy_mode_after_land > land_battle_mode);
    {
        const auto pub = host.owner()->latest_publication();
        CHECK(pub != nullptr && pub->discontinuity && !pub->in_battle && pub->mode_instance == galaxy_mode_after_land);
    }
    CHECK(host.resume_galaxy_after_battle_end());

    // ---- Stage 4: Campaign End (LiveCampaignEndSnapshot #1938 19b.1) & clean teardown ----
    std::optional<game::LiveCampaignEndSnapshot> cend;
    for (int i = 0; i < 200 && !(cend && cend->ended); ++i) {
        CHECK(step_galactic_poll(host, fid, clock_ms) != nullptr);
        cend = host.campaign_end();
    }
    CHECK(cend.has_value() && cend->ended);
    if (cend) {
        CHECK(cend->victory);
        CHECK(cend->winner_faction == "Empire");
        CHECK(cend->mode_instance == galaxy_mode_after_land);
    }
    panels = host.latest_galactic_panels();
    CHECK(panels != nullptr);
    if (panels) {
        const auto* pa = find_planet(*panels, "P_Auto");
        const auto* pf = find_planet(*panels, "P_Fight");
        CHECK(pa && pa->owner == me);
        CHECK(pf && pf->owner == me);
    }

    host.stop_and_join();
    CHECK(lua::live_lua_vm_count() == base_vms);
    std::printf("[ok] test_single_owner_full_campaign_cycle_1937 (modes %llu -> %llu -> %llu -> %llu -> %llu)\n",
                static_cast<unsigned long long>(galaxy_mode_0),
                static_cast<unsigned long long>(space_battle_mode),
                static_cast<unsigned long long>(galaxy_mode_after_space),
                static_cast<unsigned long long>(land_battle_mode),
                static_cast<unsigned long long>(galaxy_mode_after_land));
}

// #1821 (0x28bf10, 0x2ba850 [H]): after a land retreat the fleet stays above the planet. The company that had landed comes back
// as a fleet of its own beside it, the one in reserve never left. `fleets` = the ground companies of each own fleet there.
bool retreated_in_orbit(std::vector<size_t> fleets) {
    std::ranges::sort(fleets);
    return fleets == std::vector<size_t>{1, 1};
}

// #1821, dedicated mode: the retreat from the inline test's land battle, from its save.
void test_land_retreat_dedicated_1821(const CampaignFixture& f, const std::string& save, int32_t me, const std::vector<uint32_t>& troops) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::CommandAdmissionQueue queue;
    game::LiveSessionConfig cfg;
    cfg.data = &f.data;
    cfg.sim_js = &js;
    cfg.from_save = true;
    cfg.save_path = save;
    cfg.saves_dir = path_to_utf8(f.saves_dir);
    cfg.start_paused = false;
    cfg.realtime_pacing = false;
    cfg.enable_campaign_poll = true;
    cfg.hold_on_battle_enter = true;
    cfg.admission_queue = &queue;
    game::LiveSessionHost host;
    std::string err;
    CHECK(host.start(std::move(cfg), &err));
    CHECK(host.in_battle());
    if (!host.in_battle()) return host.stop_and_join();
    uint64_t fid = 0;
    uint32_t clock_ms = 1000;
    CHECK(queue.enqueue_command(host.session_generation(), host.mode_instance(), commands::ev::retreat(true)).accepted());
    CHECK(host.wake_controls() && host.resume_after_battle_enter());
    const auto end = wait_opt([&] { return host.battle_end(); }, 10000);
    CHECK(end && !end->victory && host.resume_galaxy_after_battle_end());
    for (int i = 0; i < 4; ++i) CHECK(step_galactic_poll(host, fid, clock_ms) != nullptr);
    const auto panels = host.latest_galactic_panels();
    CHECK(panels != nullptr);
    if (!panels) return host.stop_and_join();
    const auto* planet = find_planet(*panels, "P_Fight");
    std::vector<size_t> aboard;
    for (const auto& fl : panels->fleets.fleets)
        if (fl.owner == me && fl.planet == planet->row && !fl.moving)
            aboard.push_back(static_cast<size_t>(std::ranges::count_if(fl.members, [](const auto& m) { return m.ground_unit; })));
    CHECK(retreated_in_orbit(aboard) && planet->owner != me && ground_companies(*panels, me) == troops);
    CHECK(session_paused(host) && host.story_state().pause_requested);  // the story's pause from before the battle
    host.stop_and_join();
}

// #1821, inline mode: the same drops through GameSession. At the battle prompt the invasion is fought or called off. A fought one
// retreats, here and in dedicated mode.
void test_land_drop_inline_1821(const CampaignFixture& f, bool fight) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::GameSession s(f.data, js, f.make_campaign_spec(1821));
    CHECK(s.start());
    if (!s.started() || !s.galaxy()) return;
    const galactic::GalacticSim& g = *s.galaxy();
    const objects::ObjectStore& st = g.store();
    const int32_t me = s.local_player();
    const auto id = [&](objects::ObjectHandle h) { return static_cast<uint32_t>(st.id(h)); };
    const auto row = [&](std::string_view name) {
        PlanetIndex p = 0;
        while (p < g.planets().size() && g.map().planets.name[p] != name) ++p;
        return p;
    };
    const PlanetIndex home = row("P_Home"), undefended = row("P_Auto"), defended = row("P_Fight");
    CHECK(home < g.planets().size() && undefended < g.planets().size() && defended < g.planets().size());
    const auto run_until = [&](auto&& done, int limit = 2000) {
        for (int i = 0; i < limit && !done(); ++i) s.tick();
        return done();
    };
    const auto fleet_at = [&](PlanetIndex p) {
        for (const uint32_t i : g.fleets_at(p, me))
            if (!g.fleets()[i].moving) return i;
        return galactic::kNoFleet;
    };
    const auto fleet_id = [&](PlanetIndex p) {
        const uint32_t i = fleet_at(p);
        CHECK(i != galactic::kNoFleet);
        return i == galactic::kNoFleet ? commands::kNoObject : id(g.fleets()[i].object);
    };
    std::vector<uint32_t> troops;
    for (const objects::ObjectHandle h : g.planets()[home].surface) troops.push_back(id(h));
    std::sort(troops.begin(), troops.end());
    CHECK(troops.size() == 2);
    const auto held = [&] {  // every ground company of the player, in fleets and on surfaces
        std::vector<uint32_t> out;
        for (const galactic::FleetState& fl : g.fleets())
            if (fl.alive && fl.owner == me)
                for (const objects::ObjectHandle h : fl.contents)
                    if (g.rules().types[st.type(h)].kind == galactic::UnitKind::GroundUnit) out.push_back(id(h));
        for (const galactic::PlanetState& p : g.planets())
            for (const objects::ObjectHandle h : p.surface)
                if (st.owner(h) == me) out.push_back(id(h));
        std::sort(out.begin(), out.end());
        return out;
    };
    const auto launch_all = [&](PlanetIndex p) {
        const uint32_t fleet = fleet_id(p);
        const std::vector<objects::ObjectHandle> up = g.planets()[p].surface;
        for (const objects::ObjectHandle h : up)
            CHECK(s.submit(commands::fleet_management_event(commands::kFleetLaunch, fleet, commands::kNoObject, id(h))).ok());
        CHECK(run_until([&] { return g.planets()[p].surface.empty(); }, 10));
    };
    const auto win_orbit = [&](PlanetIndex from, PlanetIndex to) {  // the space conflict of the arrival, auto-resolved
        CHECK(s.submit(commands::ev::move_object_to_object(fleet_id(from), id(g.planets()[to].object))).ok());
        CHECK(run_until([&] { return s.battle_choice_pending(); }));
        // 0x31f870 [H]: the prompt holds the campaign already. A story's pause adds its own hold (0x456970), also in a save.
        CHECK(!s.set_paused(true) && s.pause_for_story());
        s.tick();
        std::string save, err;
        CHECK(s.paused() && game::save_game(s, path_to_utf8(f.saves_dir), "t_story_pause", "", 1000, &save, &err));
        const auto loaded = game::load_game(f.data, js, save, &err);
        CHECK(loaded != nullptr);
        if (loaded) {
            CHECK(loaded->paused() && loaded->set_paused(false) && loaded->tick());
            CHECK(!loaded->paused() && loaded->galaxy()->paused() && loaded->battle_choice_pending());
        }
        CHECK(s.set_paused(false));
        s.tick();
        CHECK(!s.paused() && g.paused());
        // Contested orbit: with that battle pending the drop is ignored.
        CHECK(s.submit(land_drop(id(g.planets()[to].object), fleet_id(to))).ok());
        for (int i = 0; i < 3; ++i) s.tick();
        CHECK(g.planets()[to].owner != me && held() == troops && s.battles()->conflicts().land_queue().empty());
        CHECK(s.choose_battle(galactic::BattleChoice::AutoResolve));
        CHECK(run_until([&] { return !g.paused() && fleet_at(to) != galactic::kNoFleet; }));
        CHECK(held() == troops);
    };

    {  // Paused, the fleet and garrison drops are dropped rather than kept for the resume.
        const uint32_t fleet = fleet_id(home);
        CHECK(s.set_paused(true));
        for (int i = 0; i < 2; ++i) {  // before and after the pause has drained
            CHECK(!s.submit(commands::fleet_management_event(commands::kFleetLaunch, fleet, commands::kNoObject, commands::kNoObject)).ok());
            CHECK(!s.submit(land_drop(id(g.planets()[home].object), fleet)).ok());
            CHECK(!s.submit(commands::ev::move_object_to_object(fleet, id(g.planets()[undefended].object))).ok());
            s.tick();
        }
        CHECK(s.paused() && s.set_paused(false));
        for (int i = 0; i < 4; ++i) s.tick();
        CHECK(g.planets()[home].surface.size() == 2 && fleet_id(home) == fleet);
    }
    launch_all(home);
    win_orbit(home, undefended);
    CHECK(s.submit(land_drop(id(g.planets()[undefended].object), fleet_id(undefended))).ok());
    CHECK(run_until([&] { return g.planets()[undefended].owner == me; }, 60));
    CHECK(g.planets()[undefended].surface.size() == 2 && held() == troops && !s.in_battle());

    launch_all(undefended);
    win_orbit(undefended, defended);
    const auto land_prompt = [&] {
        return s.battle_choice_pending() && !s.battles()->conflicts().land_queue().empty();
    };
    CHECK(s.submit(land_drop(id(g.planets()[defended].object), fleet_id(defended))).ok());
    CHECK(run_until(land_prompt, 60));
    CHECK(held() == troops);
    if (fight) {
        CHECK(s.pause_for_story());  // #2149: its hold does not reach the battle or its save, and waits for the campaign
        s.tick();
        CHECK(s.paused() && s.choose_battle(galactic::BattleChoice::Fight));
        CHECK(run_until([&] { return s.in_battle(); }, 60));
        CHECK(s.battle() && !s.battle()->is_space() && !s.paused() && !s.pause_requested());
        CHECK(run_until([&] { return !collect_local_battle_units(s).empty(); }, 5));  // the first company is down
        std::string save, err;
        CHECK(game::save_game(s, path_to_utf8(f.saves_dir), "t_land_battle", "land battle", 1000, &save, &err));
        CHECK(s.submit(commands::ev::retreat(true)).ok());
        CHECK(run_until([&] { return !s.in_battle(); }, 300));
        for (int i = 0; i < 4; ++i) s.tick();
        std::vector<size_t> aboard;
        for (const uint32_t i : g.fleets_at(defended, me))
            if (!g.fleets()[i].moving)
                aboard.push_back(static_cast<size_t>(std::ranges::count_if(g.fleets()[i].contents, [&](objects::ObjectHandle h) {
                    return g.rules().types[st.type(h)].kind == galactic::UnitKind::GroundUnit;
                })));
        CHECK(retreated_in_orbit(aboard) && g.planets()[defended].owner != me && held() == troops);
        CHECK(s.paused() && s.pause_requested() && s.set_paused(false) && s.tick() && !s.paused() && !g.paused());
        return test_land_retreat_dedicated_1821(f, save, me, troops);
    }
    CHECK(s.choose_battle(galactic::BattleChoice::Retreat));  // called off: nobody lands, nobody is lost
    CHECK(run_until([&] { return s.battles()->conflicts().land_queue().empty() && !g.paused(); }, 600));
    CHECK(g.planets()[defended].owner != me && held() == troops && !s.in_battle());
}

// #2149 (0x31f870 [H]): a pause on the campaign map stops the galaxy, not the session. The orders a paused player gives run
// at once; the campaign clock, the queues' progress and the fleets stand still until the resume.
void test_paused_campaign_runs_orders(const CampaignFixture& f) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::CommandAdmissionQueue queue;
    game::LiveSessionConfig cfg;
    cfg.data = &f.data;
    cfg.sim_js = &js;
    cfg.spec = f.make_campaign_spec(1937);
    cfg.saves_dir = path_to_utf8(f.saves_dir / "t_paused");
    cfg.start_paused = false;
    cfg.realtime_pacing = false;
    cfg.enable_campaign_poll = true;
    cfg.admission_queue = &queue;
    game::LiveSessionHost host;
    std::string err;
    CHECK(host.start(std::move(cfg), &err));
    auto panels = host.latest_galactic_panels();
    CHECK(panels != nullptr);
    if (!panels) return host.stop_and_join();
    uint64_t fid = 0;
    uint32_t clock_ms = 1000;
    const int32_t me = panels->local_player;
    const auto* home = find_planet(*panels, "P_Home");
    const auto troops = ground_companies(*panels, me);
    const objects::TypeIndex depot = f.data.types.resolve_name("GC_Depot");
    CHECK(home && !troops.empty() && depot != objects::kNone);
    if (!home || troops.empty() || depot == objects::kNone) return host.stop_and_join();
    const uint32_t sold = troops.front();
    const auto* sale = panels->find_sale(sold);
    CHECK(sale && sale->refund > 0);
    const auto queued = [&](const render::GalacticPanelSnapshot& p) {
        const auto& q = p.queues.planets[home->row];
        return q.space_queue.size() + q.ground_queue.size();
    };
    const auto run = [&](int ticks) {
        for (int i = 0; i < ticks; ++i) CHECK(step_galactic_poll(host, fid, clock_ms) != nullptr);
        return host.latest_galactic_panels();
    };

    const uint64_t gen = host.session_generation(), mode = host.mode_instance();
    CHECK(queue.enqueue_control(gen, mode, {game::ControlOpKind::Pause, true}).accepted());
    CHECK(host.wake_controls() && wait_replies(queue, 1).size() == 1);
    const auto before = run(2);
    CHECK(session_paused(host) && host.story_state().pause_requested && host.story_state().galaxy_paused);
    const auto* fleet = find_player_fleet_at(*panels, me, home->row);
    CHECK(fleet != nullptr);
    if (!fleet) return host.stop_and_join();
    for (const commands::EventData& ev : {commands::ev::production(static_cast<uint16_t>(depot), home->id), commands::ev::galactic_sell(sold),
                                          commands::ev::move_object_to_object(fleet->id, find_planet(*panels, "P_Auto")->id)})
        CHECK(queue.enqueue(game::build_galactic_order_request(panels.get(), gen, mode, ev)).accepted());
    CHECK(host.wake_controls());
    const auto acks = wait_replies(queue, 3);
    CHECK(acks.size() == 3 && std::ranges::count_if(acks, [](const auto& a) { return a.scheduled(); }) == 2);  // no fleet order
    const auto paused = run(40);
    CHECK(queued(*before) == 0 && queued(*paused) == 1);
    CHECK(paused->economy.local_credits == before->economy.local_credits - 200.0f + static_cast<float>(sale->refund));
    CHECK(before->find_object_type(sold) != galactic::kNoIndex && paused->find_object_type(sold) == galactic::kNoIndex);
    CHECK(paused->mode_frame == before->mode_frame && paused->economy.galactic_day == before->economy.galactic_day);
    std::string save;  // the owner's checkpoint, as the save menu and the autosave write it
    CHECK(save_checkpoint_now(host, f.saves_dir / "t_paused", "paused", 1000, save));
    if (const auto s = game::load_game(f.data, js, save, &err); s && s->galaxy())
        CHECK(s->paused() && !s->stopped() && s->galaxy()->frame() == paused->mode_frame && s->set_paused(false));
    else
        CHECK(s != nullptr);
    CHECK(queue.enqueue_control(gen, mode, {game::ControlOpKind::Resume}).accepted());
    CHECK(host.wake_controls() && wait_replies(queue, 1).size() == 1);
    const auto resumed = run(4);
    CHECK(!session_paused(host) && resumed->mode_frame > paused->mode_frame && queued(*resumed) == 1);
    host.stop_and_join();
}

// #2149: a paused campaign saves, loads and replays: the pause, a request whose command has not run yet, and the clock.
void test_paused_campaign_saves_and_replays(const CampaignFixture& f) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    const fs::path dir = f.saves_dir / "t_paused_saves";
    std::error_code ec;
    fs::create_directories(dir, ec);
    const auto run = [](game::GameSession& s, int ticks) {
        for (int i = 0; i < ticks; ++i) CHECK(s.tick());
    };
    const auto save = [&](game::GameSession& s, const char* name) {
        std::string path, err;
        CHECK(game::save_game(s, path_to_utf8(dir), name, "", 0, &path, &err));
        return path;
    };
    const auto load = [&](const std::string& path, const commands::CommandRecording* replay = nullptr,
                          commands::CommandRecording* record = nullptr) {
        std::string err;
        auto s = game::load_game(f.data, js, path, &err, replay, record);
        CHECK(s && s->galaxy());
        return s;
    };
    const auto hash = [](const game::GameSession& s) {
        StateHasher h;
        s.galaxy()->hash_state(h);
        return h.digest();
    };
    const auto finish = [&](game::GameSession& s) {  // 10 ticks paused, the resume, 40 more
        run(s, 10);
        CHECK(s.set_paused(false));
        run(s, 40);
        return hash(s);
    };

    const game::SessionSpec spec = f.make_campaign_spec(2149);
    commands::CommandRecording rec;
    game::GameSession a(f.data, js, spec);
    CHECK(a.start(nullptr, nullptr, &rec));
    if (!a.started() || !a.galaxy()) return;
    const galactic::GalacticSim& g = *a.galaxy();
    const PlanetIndex home = g.fleets().front().planet;
    const auto id = [&g](objects::ObjectHandle h) { return static_cast<uint32_t>(g.store().id(h)); };
    CHECK(a.submit(commands::ev::move_object_to_object(id(g.fleets().front().object), id(g.planets()[g.graph().neighbour(g.graph().edge_begin(home))].object))).ok());
    run(a, 5);
    CHECK(g.fleets().front().moving);
    CHECK(a.set_paused(true));
    const std::string requested = save(a, "requested");
    run(a, 3);
    const auto depot = static_cast<uint16_t>(f.data.types.resolve_name("GC_Depot"));
    CHECK(a.submit(commands::ev::production(depot, id(g.planets()[home].object))).ok());
    run(a, 3);
    CHECK(g.queue_of(home, galactic::kGroundQueue).size() == 1);
    const uint64_t still = hash(a);  // the fleet under way, the build, the credits, the day
    run(a, 60);
    CHECK(hash(a) == still);
    const int32_t frame = g.frame();
    const std::string paused = save(a, "paused");
    CHECK(a.set_paused(false));
    const std::string resuming = save(a, "resuming");
    CHECK(a.set_paused(true));
    const uint64_t want = finish(a);
    CHECK(g.frame() > frame);

    {
        const auto s = load(requested);
        if (!s) return;
        CHECK(s->pause_requested() && !s->paused());
        run(*s, 2);
        CHECK(s->paused() && !s->stopped());
    }
    {
        const auto s = load(resuming);
        if (!s) return;
        CHECK(!s->pause_requested());
        run(*s, 2);
        CHECK(!s->paused() && s->galaxy()->frame() > frame);
    }
    commands::CommandRecording tail;
    {
        const auto s = load(paused, nullptr, &tail);
        if (!s) return;
        CHECK(s->paused() && s->pause_requested() && !s->stopped() && s->galaxy()->frame() == frame);
        CHECK(!s->set_paused(true));
        CHECK(finish(*s) == want && s->galaxy()->frame() == g.frame());
    }
    if (const auto s = load(paused, &tail)) {
        run(*s, 50);
        CHECK(hash(*s) == want);
    }
    game::GameSession replay(f.data, js, spec);
    CHECK(replay.start(nullptr, &rec, nullptr));
    if (!replay.started()) return;
    run(replay, static_cast<int>(a.ticks()));
    CHECK(hash(replay) == want && replay.galaxy()->frame() == g.frame());
}

// ------------------------------------------------------------------ 2. Transition Saves & Save/Continue Parity
void test_transition_saves_and_save_continue_parity_1937(const CampaignFixture& f) {
    const uint64_t base_vms = lua::live_lua_vm_count();
    const fs::path run_saves = f.saves_dir / "t2_saves";
    std::error_code ec;
    fs::create_directories(run_saves, ec);

    auto check_save_continue = [&](const std::string& label, const std::string& save_file, uint64_t cp_frame,
                                   const CrcLog& ref_crc, uint64_t ref_digest, int32_t ref_auto_owner,
                                   int32_t ref_fight_owner, size_t ref_fleets,
                                   std::function<void(game::LiveSessionHost&, game::CommandAdmissionQueue&,
                                                      uint64_t&, uint32_t&)> replay_tail,
                                   const std::vector<uint8_t>& ref_tail_bytes) {
        jobs::JobSystem js(jobs::JobSystemConfig{2});
        game::CommandAdmissionQueue q;
        commands::CommandRecording cont_rec;
        CrcLog cont_crc;

        game::LiveSessionConfig cfg;
        cfg.data = &f.data;
        cfg.sim_js = &js;
        cfg.from_save = true;
        cfg.save_path = save_file;
        cfg.saves_dir = path_to_utf8(run_saves);
        cfg.crc_cadence = 1;
        cfg.record = &cont_rec;
        cfg.start_paused = false;
        cfg.realtime_pacing = false;
        cfg.enable_campaign_poll = true;
        cfg.hold_on_battle_enter = true;
        cfg.admission_queue = &q;

        game::LiveSessionHost cont;
        std::string err;
        CHECK(cont.start(std::move(cfg), &err));
        if (!err.empty()) std::fprintf(stderr, "save_continue[%s] start err: %s\n", label.c_str(), err.c_str());

        // The saved conflict log comes back, and its old battles are not reported again.
        const auto loaded_panels = cont.latest_galactic_panels();
        if (label == "post_auto_resolve") CHECK(loaded_panels && loaded_panels->advisor.conflict_log.size() == 1);
        if (loaded_panels) CHECK(game::BattleTransition{}.new_results(loaded_panels->advisor.conflict_log).empty());

        uint64_t fid = 0;
        uint32_t clock_ms = 5000;
        replay_tail(cont, q, fid, clock_ms);

        std::atomic<bool> got_crc{false};
        CHECK(cont.owner()->enqueue_session_op([&](game::GameSession& s) {
            cont_crc = s.host().crc_log();
            got_crc.store(true, std::memory_order_release);
        }));
        const auto dl = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!got_crc.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < dl) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK(got_crc.load(std::memory_order_acquire));

        const auto cont_panels = cont.latest_galactic_panels();
        CHECK(cont_panels != nullptr);
        if (cont_panels) {
            CHECK(cont_panels->digest() == ref_digest);
            const auto* pa = find_planet(*cont_panels, "P_Auto");
            const auto* pf = find_planet(*cont_panels, "P_Fight");
            CHECK(pa && pa->owner == ref_auto_owner);
            CHECK(pf && pf->owner == ref_fight_owner);
            CHECK(cont_panels->fleets.fleets.size() == ref_fleets);
        }

        size_t matched_crcs = 0;
        for (const auto& ce : cont_crc.records) {
            if (ce.tick <= cp_frame) continue;
            bool found = false;
            for (const auto& re : ref_crc.records) {
                if (re.tick == ce.tick) {
                    CHECK(re == ce);
                    ++matched_crcs;
                    found = true;
                    break;
                }
            }
            CHECK(found);
        }
        CHECK(matched_crcs >= 3);

        const std::vector<uint8_t> cont_bytes = recording_batch_bytes(cont_rec);
        CHECK(cont_bytes == ref_tail_bytes);

        cont.stop_and_join();
        std::printf("[ok] save/continue parity [%s] (%zu matched CRCs, %zu cmd bytes)\n", label.c_str(), matched_crcs,
                    cont_bytes.size());
    };

    // ---- Checkpoints 1, 2, 5: Pre-conflict galaxy -> Vote prompt -> Auto-resolve -> Post-auto-resolve ----
    {
        jobs::JobSystem js(jobs::JobSystemConfig{2});
        game::CommandAdmissionQueue q;
        game::LiveSessionConfig cfg;
        cfg.data = &f.data;
        cfg.sim_js = &js;
        cfg.spec = f.make_campaign_spec(2026);
        cfg.saves_dir = path_to_utf8(run_saves);
        cfg.crc_cadence = 1;
        cfg.start_paused = false;
        cfg.realtime_pacing = false;
        cfg.enable_campaign_poll = true;
        cfg.hold_on_battle_enter = true;
        cfg.admission_queue = &q;

        game::LiveSessionHost host;
        std::string err;
        CHECK(host.start(std::move(cfg), &err));
        uint64_t fid = 0;
        uint32_t clock_ms = 1000;
        for (int i = 0; i < 3; ++i) CHECK(step_galactic_poll(host, fid, clock_ms) != nullptr);

        // 1) Pre-conflict galaxy save!
        std::string pre_save;
        const uint64_t pre_frame = host.owner()->latest_publication()->timing.sim_frame;
        CHECK(save_checkpoint_now(host, run_saves, "cp_pre_conflict", 1001, pre_save));

        commands::CommandRecording pre_tail_rec;
        {
            std::atomic<bool> set_ok{false};
            CHECK(host.owner()->enqueue_session_op([&](game::GameSession& s) {
                s.record_to(&pre_tail_rec);
                set_ok.store(true, std::memory_order_release);
            }));
            while (!set_ok.load(std::memory_order_acquire)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }

        auto p0 = host.latest_galactic_panels();
        const int32_t me = p0->local_player;
        const uint32_t fleet_id = find_player_fleet_at(*p0, me, find_planet(*p0, "P_Home")->row)->id;
        const uint32_t auto_id = find_planet(*p0, "P_Auto")->id;

        auto do_move_to_auto = [&](game::LiveSessionHost& h, game::CommandAdmissionQueue& aq, uint64_t& f_id,
                                   uint32_t& clk) {
            auto p = h.latest_galactic_panels();
            auto req = game::build_galactic_order_request(p.get(), h.session_generation(), h.mode_instance(),
                                                          commands::ev::move_object_to_object(fleet_id, auto_id));
            CHECK(aq.enqueue(std::move(req)).accepted());
            CHECK(h.wake_controls());
            CHECK(wait_replies(aq, 1).size() == 1);
            for (int i = 0; i < 300; ++i) {
                CHECK(step_galactic_poll(h, f_id, clk) != nullptr);
                p = h.latest_galactic_panels();
                if (p && p->advisor.prompt.pending) break;
            }
        };

        do_move_to_auto(host, q, fid, clock_ms);
        CHECK(host.latest_galactic_panels()->advisor.prompt.pending);

        // 2) Conflict prompt (Vote) save!
        std::string vote_save;
        const uint64_t vote_frame = host.owner()->latest_publication()->timing.sim_frame;
        CHECK(save_checkpoint_now(host, run_saves, "cp_vote_prompt", 1002, vote_save));

        auto do_auto_resolve_and_step = [&](game::LiveSessionHost& h, game::CommandAdmissionQueue& aq, uint64_t& f_id,
                                            uint32_t& clk) {
            auto p = h.latest_galactic_panels();
            auto req = game::build_galactic_special_request(
                *p, game::GalacticSpecialAction::choose_battle(galactic::BattleChoice::AutoResolve),
                h.session_generation(), h.mode_instance());
            CHECK(req.has_value());
            if (!req) return;
            CHECK(aq.enqueue(std::move(*req)).accepted());
            CHECK(h.wake_controls());
            CHECK(wait_replies(aq, 1).size() == 1);
            const size_t before = p->advisor.conflict_log.size();
            const auto resolved = [&] { return h.latest_galactic_panels()->advisor.conflict_log.size() > before; };
            for (int i = 0; i < 120 && !resolved(); ++i) CHECK(step_galactic_poll(h, f_id, clk) != nullptr);
            CHECK(resolved());
            for (int i = 0; i < 5; ++i) CHECK(step_galactic_poll(h, f_id, clk) != nullptr);
        };

        do_auto_resolve_and_step(host, q, fid, clock_ms);

        // 5) Post-auto-resolve save!
        std::string post_ar_save;
        const uint64_t post_ar_frame = host.owner()->latest_publication()->timing.sim_frame;
        CHECK(save_checkpoint_now(host, run_saves, "cp_post_autoresolve", 1005, post_ar_save));
        const auto mid_panels = host.latest_galactic_panels();
        const uint64_t mid_digest = mid_panels->digest();
        const int32_t mid_ao = find_planet(*mid_panels, "P_Auto")->owner;
        const int32_t mid_fo = find_planet(*mid_panels, "P_Fight")->owner;
        const size_t mid_fl = mid_panels->fleets.fleets.size();
        const std::vector<uint8_t> pre_tail_bytes = recording_batch_bytes(pre_tail_rec);

        commands::CommandRecording post_ar_tail_rec;
        {
            std::atomic<bool> sw{false};
            CHECK(host.owner()->enqueue_session_op([&](game::GameSession& s) {
                s.record_to(&post_ar_tail_rec);
                sw.store(true, std::memory_order_release);
            }));
            while (!sw.load(std::memory_order_acquire)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        auto do_post_ar_tail = [&](game::LiveSessionHost& h, game::CommandAdmissionQueue& aq, uint64_t& f_id,
                                   uint32_t& clk) {
            CHECK(aq.enqueue_command(h.session_generation(), h.mode_instance(), commands::ev::select({fleet_id}),
                                     std::nullopt, {fleet_id})
                      .accepted());
            CHECK(h.wake_controls());
            CHECK(wait_replies(aq, 1).size() == 1);
            for (int i = 0; i < 5; ++i) CHECK(step_galactic_poll(h, f_id, clk) != nullptr);
        };
        do_post_ar_tail(host, q, fid, clock_ms);

        CrcLog ref_crc;
        {
            std::atomic<bool> done{false};
            CHECK(host.owner()->enqueue_session_op([&](game::GameSession& s) {
                ref_crc = s.host().crc_log();
                done.store(true, std::memory_order_release);
            }));
            while (!done.load(std::memory_order_acquire)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const auto ref_panels = host.latest_galactic_panels();
        const uint64_t ref_digest = ref_panels->digest();
        const int32_t ref_ao = find_planet(*ref_panels, "P_Auto")->owner;
        const int32_t ref_fo = find_planet(*ref_panels, "P_Fight")->owner;
        const size_t ref_fl = ref_panels->fleets.fleets.size();
        const std::vector<uint8_t> post_ar_bytes = recording_batch_bytes(post_ar_tail_rec);

        host.stop_and_join();

        check_save_continue(
            "pre_conflict_galaxy", pre_save, pre_frame, ref_crc, mid_digest, mid_ao, mid_fo, mid_fl,
            [&](game::LiveSessionHost& h, game::CommandAdmissionQueue& aq, uint64_t& f_id, uint32_t& clk) {
                do_move_to_auto(h, aq, f_id, clk);
                do_auto_resolve_and_step(h, aq, f_id, clk);
            },
            pre_tail_bytes);
        check_save_continue("post_auto_resolve", post_ar_save, post_ar_frame, ref_crc, ref_digest, ref_ao, ref_fo,
                            ref_fl, do_post_ar_tail, post_ar_bytes);

        // Verify checkpoint 2 (conflict prompt Vote) save/continue!
        {
            commands::CommandRecording vote_rec;
            jobs::JobSystem js2(jobs::JobSystemConfig{2});
            game::CommandAdmissionQueue q2;
            game::LiveSessionConfig c2;
            c2.data = &f.data;
            c2.sim_js = &js2;
            c2.from_save = true;
            c2.save_path = vote_save;
            c2.saves_dir = path_to_utf8(run_saves);
            c2.crc_cadence = 1;
            c2.record = &vote_rec;
            c2.start_paused = false;
            c2.realtime_pacing = false;
            c2.enable_campaign_poll = true;
            c2.admission_queue = &q2;
            game::LiveSessionHost h2;
            std::string e2;
            CHECK(h2.start(std::move(c2), &e2));
            CHECK(h2.latest_galactic_panels() && h2.latest_galactic_panels()->advisor.prompt.pending);
            uint64_t f2 = 0;
            uint32_t clk2 = 8000;
            do_auto_resolve_and_step(h2, q2, f2, clk2);
            do_post_ar_tail(h2, q2, f2, clk2);
            CrcLog crc2;
            std::atomic<bool> d2{false};
            CHECK(h2.owner()->enqueue_session_op([&](game::GameSession& s) {
                crc2 = s.host().crc_log();
                d2.store(true, std::memory_order_release);
            }));
            while (!d2.load(std::memory_order_acquire)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            const auto p2 = h2.latest_galactic_panels();
            CHECK(p2 && p2->digest() == ref_digest);
            size_t m2 = 0;
            for (const auto& ce : crc2.records) {
                if (ce.tick <= vote_frame) continue;
                for (const auto& re : ref_crc.records) {
                    if (re.tick == ce.tick) {
                        CHECK(re == ce);
                        ++m2;
                        break;
                    }
                }
            }
            CHECK(m2 >= 5);
            CHECK(!vote_rec.to_bytes().empty());
            h2.stop_and_join();
            std::printf("[ok] save/continue parity [conflict_prompt_vote] (%zu matched CRCs)\n", m2);
        }
    }

    // ---- Checkpoints 3 & 4: Mid-battle (Space) & Post-write-back galaxy save/continue parity ----
    {
        jobs::JobSystem js(jobs::JobSystemConfig{2});
        game::CommandAdmissionQueue q;
        game::LiveSessionConfig cfg;
        cfg.data = &f.data;
        cfg.sim_js = &js;
        cfg.spec = f.make_campaign_spec(2027);
        cfg.saves_dir = path_to_utf8(run_saves);
        cfg.crc_cadence = 1;
        cfg.start_paused = false;
        cfg.realtime_pacing = false;
        cfg.enable_campaign_poll = true;
        cfg.hold_on_battle_enter = true;
        cfg.admission_queue = &q;

        game::LiveSessionHost host;
        std::string err;
        CHECK(host.start(std::move(cfg), &err));
        uint64_t fid = 0;
        uint32_t clock_ms = 1000;
        auto p0 = host.latest_galactic_panels();
        const int32_t me = p0->local_player;
        const uint32_t fleet_id = find_player_fleet_at(*p0, me, find_planet(*p0, "P_Home")->row)->id;
        const uint32_t fight_id = find_planet(*p0, "P_Fight")->id;

        {
            auto req = game::build_galactic_order_request(p0.get(), host.session_generation(), host.mode_instance(),
                                                          commands::ev::move_object_to_object(fleet_id, fight_id));
            CHECK(q.enqueue(std::move(req)).accepted());
            CHECK(host.wake_controls());
            CHECK(wait_replies(q, 1).size() == 1);
            for (int i = 0; i < 300; ++i) {
                CHECK(step_galactic_poll(host, fid, clock_ms) != nullptr);
                if (host.latest_galactic_panels()->advisor.prompt.pending) break;
            }
            auto p = host.latest_galactic_panels();
            CHECK(p && p->advisor.prompt.pending && !p->advisor.prompt.land);
            auto creq = game::build_galactic_special_request(
                *p, game::GalacticSpecialAction::choose_battle(galactic::BattleChoice::Fight),
                host.session_generation(), host.mode_instance());
            CHECK(creq.has_value());
            if (creq) {
                CHECK(q.enqueue(std::move(*creq)).accepted());
                CHECK(host.wake_controls());
                CHECK(wait_replies(q, 1).size() == 1);
            }
        }
        std::optional<game::LiveBattleEnterSnapshot> enter;
        for (int i = 0; i < 60 && !enter; ++i) {
            (void)step_galactic_poll(host, fid, clock_ms);
            enter = host.take_battle_enter();
        }
        CHECK(enter.has_value() && host.in_battle());

        // 3) Mid-battle save while held at battle entry (deterministically matched tick)!
        std::string mid_battle_save;
        const uint64_t mid_battle_frame = host.owner()->latest_publication()->timing.sim_frame;
        CHECK(save_checkpoint_now(host, run_saves, "cp_mid_battle_space", 1003, mid_battle_save));

        commands::CommandRecording mid_tail_rec;
        {
            std::atomic<bool> sw{false};
            CHECK(host.owner()->enqueue_session_op([&](game::GameSession& s) {
                s.record_to(&mid_tail_rec);
                sw.store(true, std::memory_order_release);
            }));
            while (!sw.load(std::memory_order_acquire)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }

        CHECK(host.resume_after_battle_enter());
        const auto bend = wait_opt([&] { return host.battle_end(); }, 10000);
        CHECK(bend.has_value() && bend->victory && !host.in_battle());
        CHECK(host.resume_galaxy_after_battle_end());
        for (int i = 0; i < 3; ++i) CHECK(step_galactic_poll(host, fid, clock_ms) != nullptr);

        // 4) Post-write-back galaxy save!
        std::string post_wb_save;
        const uint64_t post_wb_frame = host.owner()->latest_publication()->timing.sim_frame;
        CHECK(save_checkpoint_now(host, run_saves, "cp_post_writeback_galaxy", 1004, post_wb_save));

        commands::CommandRecording wb_tail_rec;
        {
            std::atomic<bool> sw{false};
            CHECK(host.owner()->enqueue_session_op([&](game::GameSession& s) {
                s.record_to(&wb_tail_rec);
                sw.store(true, std::memory_order_release);
            }));
            while (!sw.load(std::memory_order_acquire)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        auto do_wb_tail = [&](game::LiveSessionHost& h, game::CommandAdmissionQueue& aq, uint64_t& f_id,
                              uint32_t& clk) {
            CHECK(aq.enqueue_command(h.session_generation(), h.mode_instance(), commands::ev::select({fleet_id}),
                                     std::nullopt, {fleet_id})
                      .accepted());
            CHECK(h.wake_controls());
            CHECK(wait_replies(aq, 1).size() == 1);
            for (int i = 0; i < 5; ++i) CHECK(step_galactic_poll(h, f_id, clk) != nullptr);
        };
        do_wb_tail(host, q, fid, clock_ms);

        CrcLog ref_crc;
        {
            std::atomic<bool> d{false};
            CHECK(host.owner()->enqueue_session_op([&](game::GameSession& s) {
                ref_crc = s.host().crc_log();
                d.store(true, std::memory_order_release);
            }));
            while (!d.load(std::memory_order_acquire)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const auto ref_panels = host.latest_galactic_panels();
        const uint64_t ref_digest = ref_panels->digest();
        const int32_t ref_ao = find_planet(*ref_panels, "P_Auto")->owner;
        const int32_t ref_fo = find_planet(*ref_panels, "P_Fight")->owner;
        const size_t ref_fl = ref_panels->fleets.fleets.size();
        const std::vector<uint8_t> wb_tail_bytes = recording_batch_bytes(wb_tail_rec);

        // Also exercise replace_from_save() on the live host for post-write-back galaxy save!
        game::LoadedSessionSnapshot rep_snap;
        bool diff_data = false;
        std::string rep_err;
        CHECK(host.replace_from_save(post_wb_save, false, rep_snap, &diff_data, &rep_err));
        CHECK(!diff_data && !rep_snap.in_battle);
        // #2041: the candidate's staged galactic panels are promoted (no poll yet: they are on_battle_ready's), and
        // no battle-enter of the outgoing session survives.
        const auto rep_panels = host.latest_galactic_panels();
        CHECK(rep_panels != nullptr);
        CHECK(!host.battle_enter().has_value() && !host.take_battle_enter().has_value());
        host.stop_and_join();

        commands::CommandRecording mid_plus_wb = mid_tail_rec;
        for (const auto& b : wb_tail_rec.batches) mid_plus_wb.append(b);
        check_save_continue(
            "mid_battle_space", mid_battle_save, mid_battle_frame, ref_crc, ref_digest, ref_ao, ref_fo, ref_fl,
            [&](game::LiveSessionHost& h, game::CommandAdmissionQueue& aq, uint64_t& f_id, uint32_t& clk) {
                CHECK(h.in_battle());
                // #2070: a loaded battle waits for its view, as a battle entered from the galaxy does
                CHECK(h.battle_enter().has_value() && h.owner()->ticks_completed() == 0);
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                CHECK(h.owner()->ticks_completed() == 0);
                CHECK(h.resume_after_battle_enter());
                const auto b2 = wait_opt([&] { return h.battle_end(); }, 10000);
                CHECK(b2.has_value() && b2->victory);
                CHECK(h.resume_galaxy_after_battle_end());
                for (int i = 0; i < 3; ++i) CHECK(step_galactic_poll(h, f_id, clk) != nullptr);
                do_wb_tail(h, aq, f_id, clk);
            },
            recording_batch_bytes(mid_plus_wb));

        {  // #2070: a battle save taken while paused is published once its view is there, though no tick runs
            game::CommandAdmissionQueue pq;
            const auto battle_config = [&](const std::string& save) {
                game::LiveSessionConfig c;
                c.data = &f.data;
                c.sim_js = &js;
                c.save_path = save;
                c.saves_dir = path_to_utf8(run_saves);
                c.start_paused = true;
                c.realtime_pacing = true;
                c.hold_on_battle_enter = true;
                c.admission_queue = &pq;
                c.capture_fn = [](const game::GameSession&, jobs::JobSystem&, uint64_t seq,
                                  std::shared_ptr<const void>& payload, size_t& bytes, std::string&) {
                    payload = std::make_shared<uint64_t>(seq);
                    bytes = sizeof(uint64_t);
                    return true;
                };
                return c;
            };
            std::string paused_save, load_err;
            {
                game::LiveSessionHost live;
                CHECK(live.start(battle_config(mid_battle_save), &load_err));
                live.begin_run(profile::now_ns());
                CHECK(pq.enqueue_control(live.session_generation(), live.mode_instance(), {game::ControlOpKind::Pause, true}).accepted());
                CHECK(live.wake_controls());
                CHECK(wait_replies(pq, 1).size() == 1);
                CHECK(live.resume_after_battle_enter());
                CHECK(wait_opt([&] { return session_paused(live) ? std::optional(true) : std::nullopt; }, 5000).has_value());
                CHECK(live.in_battle() && save_checkpoint_now(live, run_saves, "cp_paused_battle", 1005, paused_save));
                live.stop_and_join();
            }
            game::LiveSessionHost loaded;
            CHECK(loaded.start(battle_config(paused_save), &load_err));
            loaded.begin_run(profile::now_ns());
            CHECK(loaded.battle_enter().has_value() && session_paused(loaded));
            CHECK(!loaded.take_step_publication());
            loaded.publish_if_paused();
            CHECK(loaded.resume_after_battle_enter());
            const auto pub = wait_opt([&]() -> std::optional<std::shared_ptr<const game::SimOwnerPublication>> {
                if (auto p = loaded.take_step_publication()) return p;
                return std::nullopt;
            }, 5000);
            CHECK(pub && (*pub)->in_battle && (*pub)->payload && loaded.owner()->ticks_completed() == 0);
            loaded.stop_and_join();
        }

        check_save_continue("post_writeback_galaxy", post_wb_save, post_wb_frame, ref_crc, ref_digest, ref_ao, ref_fo,
                            ref_fl, do_wb_tail, wb_tail_bytes);
    }

    CHECK(lua::live_lua_vm_count() == base_vms);
    std::printf("[ok] test_transition_saves_and_save_continue_parity_1937 (all 5 transition checkpoints)\n");
}

}  // namespace

void test_dedicated_campaign_story_gui_and_feedback_roundtrip(const CampaignFixture& f) {
    const size_t base_vms = lua::live_lua_vm_count();
    jobs::JobSystem js{jobs::JobSystemConfig{2}};
    game::CommandAdmissionQueue q;
    game::StoryFeedbackRouter router;

    game::SessionSpec spec;
    spec.kind = game::SessionKind::Campaign;
    spec.campaign = "GC_MENU_STORY";
    spec.faction = "Empire";
    spec.difficulty = 1;
    spec.seed = 2036;

    game::LiveSessionConfig cfg;
    cfg.data = &f.data;
    cfg.sim_js = &js;
    cfg.spec = spec;
    cfg.saves_dir = path_to_utf8(f.saves_dir);
    cfg.session_title = "GC_MENU_STORY";
    cfg.playthrough = "pt_story_gui";
    cfg.session_generation = 91;
    cfg.realtime_pacing = true;
    cfg.enable_campaign_poll = true;
    cfg.start_paused = false;
    cfg.skip_initial_capture = false;
    cfg.admission_queue = &q;

    game::LiveSessionHost host;
    std::string err;
    CHECK(host.start(std::move(cfg), &err));
    if (!err.empty()) std::fprintf(stderr, "story_gui start err: %s\n", err.c_str());

    const uint64_t mode = host.mode_instance();
    router.set_active_context(host.session_generation(), mode, false);

    uint64_t frame_id = 1;
    uint32_t clock_ms = 1000;
    std::vector<game::LiveStoryBatch> batches;
    auto drain_some = [&](int polls) {
        for (int i = 0; i < polls; ++i) {
            (void)step_galactic_poll(host, frame_id, clock_ms);
        }
        if (auto b = host.drain_story_batch(); !b.empty()) batches.push_back(std::move(b));
    };
    drain_some(6);

    const game::LiveStoryState st = host.story_state();
    CHECK(st.story_running);
    CHECK(!st.has_tactical_story);

    // 1. Opening Lua GUI calls + StoryPresenter SCREEN_TEXT reward + StoryDialog script/entry.
    bool saw_vis = false, saw_en = false, saw_txt = false, saw_icon = false;
    bool saw_screen_text = false;
    std::vector<std::string> dialog_loads;
    std::vector<game::CopiedStoryDialogEntry> dialog_entries;
#ifdef ALAMO_GAME_HAVE_UI
    std::vector<ui::GuiScriptCall> gui_calls;
#endif
    for (const auto& b : batches) {
        for (const auto& r : b.rewards) {
            if (r.reward_type == "SCREEN_TEXT" && !r.params.empty() && r.params[0] == "TEXT_GC_WELCOME")
                saw_screen_text = true;
        }
        for (const auto& e : b.lua_events) {
            if (e.op == lua::PresentationOp::GuiComponentVisibility && !e.args.empty() &&
                e.args[0].text == "gc_btn_start")
                saw_vis = true;
            if (e.op == lua::PresentationOp::GuiComponentEnable && !e.args.empty() &&
                e.args[0].text == "gc_btn_start")
                saw_en = true;
            if (e.op == lua::PresentationOp::GuiComponentText && e.args.size() >= 2 &&
                e.args[0].text == "gc_btn_start" && e.args[1].text == "TEXT_GC_START")
                saw_txt = true;
            if (e.op == lua::PresentationOp::GuiButtonIcon && !e.args.empty() &&
                e.args[0].text == "gc_btn_start")
                saw_icon = true;
        }
#ifdef ALAMO_GAME_HAVE_UI
        (void)ui::gui_script_calls(b.lua_events, gui_calls);
#endif
        for (const auto& name : b.dialog_loads) dialog_loads.push_back(name);
        for (const auto& entry : b.dialog_entries) dialog_entries.push_back(entry);
    }
    CHECK(saw_vis);
    CHECK(saw_en);
    CHECK(saw_txt);
    CHECK(saw_icon);
    CHECK(saw_screen_text);
    // #2036: the owner's StorySession::lua_messages() reach the App through LiveStoryBatch, once each.
    size_t probe_msgs = 0;
    for (const auto& b : batches)
        for (const std::string& m : b.lua_messages)
            if (m.find("Story_Lua_Probe_2036") != std::string::npos) ++probe_msgs;
    CHECK(probe_msgs == 1);
#ifdef ALAMO_GAME_HAVE_UI
    CHECK(gui_calls.size() >= 4);
#endif
    CHECK(!dialog_loads.empty());
    CHECK(!dialog_entries.empty());

    game::StoryDialogCache cache;
    game::sync_story_script_names(dialog_loads, f.data, cache);
    ui::TextDatabase text_db;
    std::vector<game::StoryMovie> movies;
    std::vector<game::StoryDialogMeta> meta;
    const auto dialogs = game::build_story_dialogs(dialog_entries, cache, text_db, &movies, &meta);
    CHECK(dialogs.size() == 1);
    if (!dialogs.empty()) {
        CHECK(dialogs[0].tag == "TAG_GC_MENU_INTRO");
        CHECK(!dialogs[0].lines.empty());
    }

    const auto holo = host.holocron_records();
    CHECK(holo.size() == 1);
    if (!holo.empty()) {
        CHECK(holo[0].tag == "TAG_GC_MENU_INTRO");
        CHECK(!holo[0].read);
        const auto summary = game::holocron_summary_from_records(holo, cache, text_db, false, 0);
        CHECK(summary.row_ids.size() == 1);
        CHECK(host.mark_holocron_read(0));
        drain_some(2);
        const auto holo_after = host.holocron_records();
        CHECK(!holo_after.empty() && holo_after[0].read);
    }

    // 2. STORY_CLICK_GUI feedback round-trip -> Lua GUI update + LOAD_CAMPAIGN, also while the campaign is paused (#2149:
    // Thrawn's Revenge filters its build pads this way).
    CHECK(q.enqueue_control(host.session_generation(), host.mode_instance(), {game::ControlOpKind::Pause, true}).accepted());
    CHECK(host.wake_controls() && wait_replies(q, 1).size() == 1);
    drain_some(2);
    CHECK(host.story_state().session_paused);
    batches.clear();
    game::StoryFeedbackEnvelope env;
    env.session_generation = host.session_generation();
    env.mode_instance = host.mode_instance();
    env.origin_tick = 1;
    env.notification.kind = sim::StoryUiEvent::ClickGui;
    env.notification.name = "gc_btn_start";
    const auto receipt = router.submit_notification(env, q);
    CHECK(receipt.submitted());
    CHECK(host.wake_controls());
    const auto click_acks = wait_replies(q, 1);
    CHECK(click_acks.size() == 1 && click_acks[0].scheduled());

    bool saw_clicked_status = false;
    for (int i = 0; i < 12; ++i) {
        drain_some(1);
        for (const auto& b : batches) {
            for (const auto& e : b.lua_events) {
                if (e.op == lua::PresentationOp::GuiComponentText && e.args.size() >= 2 &&
                    e.args[0].text == "gc_status" && e.args[1].text == "TEXT_GC_CLICKED") {
                    saw_clicked_status = true;
                }
            }
        }
        if (saw_clicked_status && host.campaign_end().has_value()) break;
    }
    CHECK(saw_clicked_status);
    const auto cend = host.campaign_end();
    CHECK(cend.has_value());
    if (cend) {
        CHECK(cend->load_campaign_pending);
        CHECK(cend->load_campaign_name == "GC_LIFECYCLE");
    }

    host.stop_and_join();
    CHECK(lua::live_lua_vm_count() == base_vms);
    std::printf("[ok] test_dedicated_campaign_story_gui_and_feedback_roundtrip\n");
}

// #2046: the dedicated App's entry points on one LiveSessionHost (the GUI's controls, the galactic feedback facts, a
// manual save and its load staying live) and a shutdown that never ran stop_and_join (App::shutdown without end_session).
void test_dedicated_app_entry_points_2046(const CampaignFixture& f) {
    const size_t base_vms = lua::live_lua_vm_count();
    jobs::JobSystem js{jobs::JobSystemConfig{2}};
    game::CommandAdmissionQueue q;
    game::MediaGateFence gate;  // the App's: shared by the owner a load replaces and its successor
    {
        game::LiveSessionConfig cfg;
        cfg.media_gate = &gate;
        cfg.data = &f.data;
        cfg.sim_js = &js;
        cfg.spec = f.make_campaign_spec(2046);
        cfg.saves_dir = path_to_utf8(f.saves_dir);
        cfg.session_title = "Dedicated App 2046";
        cfg.playthrough = "pt_2046";
        cfg.realtime_pacing = true;  // as App's DedicatedCampaignConfig: realtime, started paused, begin_run by the App
        cfg.enable_campaign_poll = true;
        cfg.start_paused = true;
        cfg.skip_initial_capture = false;
        cfg.admission_queue = &q;
        game::LiveSessionHost host;
        std::string err;
        CHECK(host.start(std::move(cfg), &err));
        if (!err.empty()) std::fprintf(stderr, "2046 start err: %s\n", err.c_str());
        host.begin_run(profile::now_ns());
        uint64_t fid = 1;
        uint32_t clock_ms = 1000;
        for (int i = 0; i < 4; ++i) CHECK(step_galactic_poll(host, fid, clock_ms) != nullptr);

        // 1. #2041: the owner's galactic feedback facts reach the App every tick (the galaxy's population, countdowns).
        const game::LiveStoryBatch b0 = host.drain_story_batch();
        CHECK(b0.galactic_feedback.has_galaxy && !b0.galactic_feedback.local_faction.empty());
        // #2067: one GameAudioHost::sim_tick per owner tick (the galactic music's progression)
        CHECK(b0.galactic_feedback.ticks >= 4);

        // 2. #2033 / #2034 / #2045: pause, fast-forward, speed, difficulty, auto-resolve and the cinematic lock as the GUI
        // submits them; the owner's story state reports the pause and fast mode back.
        const uint64_t gen = host.session_generation();
        const uint64_t mode = host.mode_instance();
        using K = game::ControlOpKind;
        CHECK(q.enqueue_control(gen, mode, {K::PauseForStory, true}).accepted());
        CHECK(q.enqueue_control(gen, mode, {K::SetFastForward, true}).accepted());
        CHECK(q.enqueue_control(gen, mode, {K::SetGameSpeed, false, game::SimHold::None, 2}).accepted());
        CHECK(q.enqueue_control(gen, mode, {K::SetAiDifficulty, false, game::SimHold::None, 2}).accepted());
        CHECK(q.enqueue_control(gen, mode, {K::SetAlwaysAutoResolve, true}).accepted());
        CHECK(q.enqueue_control(gen, mode, {K::SetPresentationRateLock, true}).accepted());
        CHECK(q.enqueue_control(gen, mode, {K::CloseSpecialDialog}).accepted());
        CHECK(host.wake_controls());
        const auto acks = wait_replies(q, 7);
        CHECK(acks.size() == 7);
        for (const auto& a : acks) CHECK(a.scheduled() && !a.refused());
        CHECK(host.story_state().pause_requested);
        CHECK(q.enqueue_control(gen, mode, {K::Resume, false}).accepted());  // the pause key (App::toggle_pause)
        CHECK(q.enqueue_control(gen, mode, {K::SetPresentationRateLock, false}).accepted());
        CHECK(host.wake_controls());
        CHECK(wait_replies(q, 2).size() == 2);
        CHECK(!host.story_state().pause_requested);

        // 3. #2041: a manual save of the dedicated session, then its load replaces the running session on the same host.
        std::string save_path;
        game::GamePresentationSaveData pres;
        pres.presentation = {1, 2, 3, 4};
        pres.has_presentation = true;
        pres.overlay = {5, 6, 7};
        pres.has_overlay = true;
        CHECK(save_checkpoint_now(host, f.saves_dir, "Dedicated_2046", 2046, save_path, pres));
        game::LoadedSessionSnapshot snap;
        bool diff_data = false;
        std::string rep_err;
        {  // #2071: a load that fails reports it
            game::LoadedSessionSnapshot bad;
            std::string bad_err;
            CHECK(!host.replace_from_save(save_path + ".missing", false, bad, &diff_data, &bad_err));
        }
        // #2072: the load replaces a session its pausing movie holds. The outgoing owner's stop cancels the shared gate,
        // which must neither stop the replacement (it ticks below) nor leave the old session's gate open behind it.
        CHECK(gate.open_gate(game::MediaGateRequest::pausing_movie(gen, mode, 0, "Outgoing_Movie")) != game::kNoMediaGateOpId);
        CHECK(host.replace_from_save(save_path, false, snap, &diff_data, &rep_err));
        CHECK(!gate.cancel_requested() && gate.active_gate_count() == 0);
        CHECK(gate.wait_until_clear(gen, mode, 0) == game::MediaGateWaitResult::GenerationRetired);
        CHECK(!diff_data && !snap.in_battle && host.latest_galactic_panels() != nullptr);
        CHECK(snap.loaded_overlay == std::optional(pres.overlay));  // #2070: the App restores both from the load
        CHECK(host.take_loaded_presentation() == std::optional(pres.presentation) && !host.take_loaded_presentation());
        host.begin_run(profile::now_ns());  // App::load_save_dedicated
        // the loaded galaxy ticks on from the save (the owner's story state follows its frames)
        const uint64_t loaded_tick = host.story_state().host_frame;
        for (int i = 0; i < 8; ++i) CHECK(step_galactic_poll(host, fid, clock_ms) != nullptr);
        std::printf("2046: loaded at %llu, after 8 polls %llu (owner ticks %llu)\n", static_cast<unsigned long long>(loaded_tick),
                    static_cast<unsigned long long>(host.story_state().host_frame),
                    static_cast<unsigned long long>(host.owner()->ticks_completed()));
        CHECK(host.story_state().host_frame > loaded_tick);
        CHECK(host.owner() != nullptr && host.campaign_poll() != nullptr);

        // 4. #2070: the same save on a host of its own (a load from the main menu), with nothing to replace.
        {
            game::CommandAdmissionQueue menu_q;
            game::LiveSessionConfig from_menu;
            from_menu.data = &f.data;
            from_menu.sim_js = &js;
            from_menu.save_path = save_path;
            from_menu.saves_dir = path_to_utf8(f.saves_dir);
            from_menu.realtime_pacing = true;
            from_menu.enable_campaign_poll = true;
            from_menu.start_paused = true;
            from_menu.skip_initial_capture = false;
            from_menu.admission_queue = &menu_q;
            game::LiveSessionHost loaded;
            std::string load_err;
            CHECK(loaded.start(std::move(from_menu), &load_err));
            const game::LoadedSessionSnapshot started = loaded.snapshot();
            CHECK(!started.in_battle && started.spec.campaign == snap.spec.campaign && started.spec.seed == snap.spec.seed);
            CHECK(started.loaded_overlay == std::optional(pres.overlay));
            CHECK(loaded.take_loaded_presentation() == std::optional(pres.presentation));
            CHECK(loaded.latest_galactic_panels() != nullptr);
            loaded.begin_run(profile::now_ns());
            uint64_t menu_fid = 1;
            uint32_t menu_clock = 1000;
            for (int i = 0; i < 4; ++i) CHECK(step_galactic_poll(loaded, menu_fid, menu_clock) != nullptr);
            loaded.stop_and_join();
        }
        // 5. No stop_and_join: the host's destructor ends the owner (App::shutdown without a prior end_session).
    }
    CHECK(lua::live_lua_vm_count() == base_vms);
    std::printf("[ok] test_dedicated_app_entry_points_2046\n");
}

// #2061: a dedicated pause / fast-forward press shows until the owner reports it or refuses it. drain_live_story copies
// the owner's state every frame, which used to undo the press in the frame it was made.
void test_pending_live_controls_2061() {
    using K = game::ControlOpKind;
    game::PendingLiveControls p;
    game::LiveStoryState owner;  // the owner has not run the request yet: still unpaused, normal speed
    p.submitted(K::Pause, 7, true);
    p.submitted(K::SetFastForward, 8, true);
    game::LiveStoryState shown = owner;
    p.apply(shown);
    CHECK(shown.pause_requested && shown.fast_forward && p.pending());  // the press stays shown
    owner.pause_requested = true;  // the owner ran the pause
    shown = owner;
    p.apply(shown);
    CHECK(shown.pause_requested && shown.fast_forward && p.pending());  // fast mode still waiting
    game::AdmissionAck refused;
    refused.id = 8;
    refused.stage = game::AckStage::Refused;
    refused.refusal = game::AdmissionRefusal::SchedulerRejected;
    p.on_ack(refused);  // the owner refused fast mode: the published state shows again
    shown = owner;
    p.apply(shown);
    CHECK(shown.pause_requested && !shown.fast_forward && !p.pending());
    owner.pause_requested = false;  // later state changes are the owner's alone
    shown = owner;
    p.apply(shown);
    CHECK(!shown.pause_requested);
    p.submitted(K::Resume, 9, false);
    p.reset();  // the session ended
    shown.pause_requested = true;
    p.apply(shown);
    CHECK(shown.pause_requested);
    std::printf("[ok] test_pending_live_controls_2061\n");
}

// The frame overlay turns the tick profiler on while a dedicated campaign runs (F-key, Shift capture, --profile). The owner
// kept a guard from the benchmark days that failed it on the next tick, freezing the galaxy with no sign (a TR playtest
// sat at tick 383 for 12,249 frames). Live hosts record their ticks on the owner thread instead, and a stopped owner is
// reported.
void test_dedicated_campaign_keeps_ticking_under_profiler(const CampaignFixture& f) {
    jobs::JobSystem js{jobs::JobSystemConfig{2}};
    game::CommandAdmissionQueue q;
    game::MediaGateFence gate;
    profile::start(256);  // the overlay was already open when the campaign started
    {
        game::LiveSessionConfig cfg;
        cfg.media_gate = &gate;
        cfg.data = &f.data;
        cfg.sim_js = &js;
        cfg.spec = f.make_campaign_spec(2058);
        cfg.realtime_pacing = true;
        cfg.enable_campaign_poll = true;
        cfg.start_paused = true;
        cfg.skip_initial_capture = false;
        cfg.admission_queue = &q;
        game::LiveSessionHost host;
        std::string err;
        CHECK(host.start(std::move(cfg), &err));
        CHECK(profile::enabled());  // the start no longer switches the overlay's profiler off
        host.begin_run(profile::now_ns());
        uint64_t fid = 1;
        uint32_t clock_ms = 1000;
        const uint64_t recorded0 = profile::ticks_recorded();
        for (int i = 0; i < 4; ++i) CHECK(step_galactic_poll(host, fid, clock_ms) != nullptr);
        CHECK(profile::ticks_recorded() > recorded0);  // the owner's ticks reach the overlay's sim tick row
        profile::stop();
        profile::start(256);  // the overlay closed and opened again mid-campaign
        for (int i = 0; i < 4; ++i) CHECK(step_galactic_poll(host, fid, clock_ms) != nullptr);
        CHECK(profile::ticks_recorded() > 0);  // ticks_recorded counts from the last start()
        std::string why;
        CHECK(!host.owner_stopped(&why));
        CHECK(host.owner() && !host.owner()->failed());

        host.owner()->request_stop();  // any exit from the tick loop: the App reports it instead of a silent freeze
        host.owner()->join();
        CHECK(host.owner_stopped(&why));
        CHECK(!why.empty());
        CHECK(host.take_owner_stop(&why));   // reported once
        CHECK(!host.take_owner_stop(&why));
    }
    profile::stop();
    std::printf("[ok] test_dedicated_campaign_keeps_ticking_under_profiler\n");
}

// #1963: the save a lost GPU device leaves of a dedicated campaign: it goes on as a save the player made at the same tick
// does, and an owner that is busy or gone gives a reason instead of a hang.
void test_dedicated_recovery_save(const CampaignFixture& f) {
    constexpr int64_t kNow = 1700000300;
    const fs::path saves = f.saves_dir / "recovery";
    const std::string dir = path_to_utf8(saves);
    jobs::JobSystem js{jobs::JobSystemConfig{2}};
    game::CommandAdmissionQueue q;
    game::LiveSessionConfig cfg;
    cfg.data = &f.data;
    cfg.sim_js = &js;
    cfg.spec = f.make_campaign_spec(1963);
    cfg.enable_campaign_poll = true;
    cfg.start_paused = true;  // it ticks only when stepped, so both saves are of one tick
    cfg.admission_queue = &q;
    game::LiveSessionHost host;
    std::string err;
    CHECK(host.start(std::move(cfg), &err));
    host.begin_run(profile::now_ns());
    uint64_t fid = 1;
    uint32_t clock_ms = 1000;
    for (int i = 0; i < 4; ++i) CHECK(step_galactic_poll(host, fid, clock_ms) != nullptr);

    const game::RecoverySave rec = game::write_recovery_save(host, {}, dir, "Recovery test", kNow, std::chrono::seconds(5));
    CHECK(rec.written && rec.reason.empty() && rec.name.starts_with("Recovery - "));
    std::string player_path;
    CHECK(save_checkpoint_now(host, saves, "player", kNow, player_path));
    const auto continued = [&](const std::string& path) {
        const std::unique_ptr<game::GameSession> s = game::load_game(f.data, js, path, &err);
        CHECK(s != nullptr);
        if (!s) return CrcLog{};
        for (int i = 0; i < 10; ++i) CHECK(s->tick());
        return s->host().crc_log();
    };
    const CrcLog recovered = continued(rec.path), saved = continued(player_path);
    CHECK(recovered.records.size() >= 10 && recovered.records.size() == saved.records.size());
    CHECK(!first_divergence(recovered, saved).diverged);

    std::promise<void> release;
    CHECK(host.owner()->enqueue_session_op([wait = release.get_future().share()](game::GameSession&) { wait.wait(); }));
    const auto refused = [&] { return game::write_recovery_save(host, {}, dir, "", kNow, std::chrono::milliseconds(20)); };
    const game::RecoverySave late = refused(), behind = refused();
    release.set_value();
    CHECK(!late.written && late.reason == "the simulation did not answer");
    CHECK(!behind.written && behind.reason == "another save was still being written");
    host.owner()->request_stop();
    host.owner()->join();
    const game::RecoverySave stopped = refused();
    CHECK(!stopped.written && stopped.reason == "the owner was stopped");
    CHECK(game::list_saves(dir).size() == 2);
    std::printf("[ok] test_dedicated_recovery_save\n");
}

// #2292: a game loaded from a save, its story display changed, then a battle: the dedicated [AutoSave] holds the display as
// it is now, byte for byte what the inline one holds at the same tick, and nothing of the save the game came from.
void test_dedicated_autosave_holds_the_current_display_2292(const CampaignFixture& f) {
    constexpr double kNow = 50.0;
    const fs::path dir = f.saves_dir / "t_display";
    std::error_code ec;
    for (const char* sub : {"inline", "dedicated"}) fs::create_directories(dir / sub, ec);
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    const auto show = [](game::StoryPresenter& p, const char* line, const char* locked) {
        p.remove_all_text();
        p.on_reward("SCREEN_TEXT", {line, "-1", "", "", "", "", "HINT"}, kNow, 0);
        p.on_reward("LOCK_CONTROLS", {locked}, kNow, 0);
        p.on_reward("ENABLE_OBJECTIVE_DISPLAY", {locked}, kNow, 0);
    };
    const auto bytes_of = [](const game::StoryPresenter& p) {
        ByteWriter w;
        p.write(w, kNow);
        return w.bytes();
    };
    const auto read = [](const std::optional<std::vector<uint8_t>>& bytes) {
        game::StoryPresenter p;
        CHECK(bytes.has_value());
        if (bytes) {
            ByteReader r(*bytes);
            CHECK(p.read(r, kNow));
        }
        return p;
    };
    const auto shows = [](const game::StoryPresenter& p, std::string_view id) {
        return std::any_of(p.lines().begin(), p.lines().end(), [id](const game::StoryTextLine& l) { return l.id == id; });
    };
    const std::vector<uint8_t> old_overlay{1, 2, 3}, new_overlay{4, 5, 6, 7};
    const auto give = [&](game::GameSession& s, const std::vector<uint8_t>& display, const std::vector<uint8_t>& overlay, bool space_tab) {
        s.set_presentation_writer([display](ByteWriter& w) { w.raw(display); });
        s.set_overlay_writer([overlay](ByteWriter& w) { w.raw(overlay); });
        s.set_build_tab_source([space_tab] { return space_tab; });
    };

    // the earlier save, at the battle's prompt
    std::string err, earlier;
    {
        game::GameSession s(f.data, js, f.make_campaign_spec(2292));
        CHECK(s.start());
        if (!s.galaxy()) return;
        const galactic::GalacticSim& g = *s.galaxy();
        const auto id = [&g](objects::ObjectHandle h) { return static_cast<uint32_t>(g.store().id(h)); };
        PlanetIndex target = 0;
        while (target < g.planets().size() && g.map().planets.name[target] != "P_Auto") ++target;
        CHECK(s.submit(commands::ev::move_object_to_object(id(g.fleets().front().object), id(g.planets()[target].object))).ok());
        for (int i = 0; i < 2000 && !s.battle_choice_pending(); ++i) CHECK(s.tick());
        CHECK(s.battle_choice_pending());
        game::StoryPresenter old;
        show(old, "OLD_LINE", "0");
        give(s, bytes_of(old), old_overlay, false);
        CHECK(game::save_game(s, path_to_utf8(dir), "earlier", "", 0, &earlier, &err));
    }

    std::string inline_path, dedicated_path;
    {
        const auto s = game::load_game(f.data, js, earlier, &err);
        CHECK(s != nullptr);
        if (!s) return;
        game::StoryPresenter p = read(s->take_loaded_presentation());
        CHECK(shows(p, "OLD_LINE"));
        show(p, "NEW_LINE", "1");
        give(*s, bytes_of(p), new_overlay, true);
        CHECK(s->choose_battle(galactic::BattleChoice::Fight));
        for (int i = 0; i < 60 && !s->in_battle(); ++i) CHECK(s->tick());
        CHECK(s->in_battle());
        CHECK(game::save_game(*s, path_to_utf8(dir / "inline"), game::kAutoSaveName, "", 0, &inline_path, &err));
    }
    {
        game::CommandAdmissionQueue q;
        game::LiveSessionConfig cfg;
        cfg.data = &f.data;
        cfg.sim_js = &js;
        cfg.from_save = true;
        cfg.save_path = earlier;
        cfg.saves_dir = path_to_utf8(dir / "dedicated");
        cfg.start_paused = false;
        cfg.realtime_pacing = false;
        cfg.enable_campaign_poll = true;
        cfg.hold_on_battle_enter = true;
        cfg.admission_queue = &q;
        game::LiveSessionHost host;
        CHECK(host.start(std::move(cfg), &err));
        game::StoryPresenter p = read(host.take_loaded_presentation());
        show(p, "NEW_LINE", "1");
        const auto panels = host.latest_galactic_panels();
        CHECK(panels != nullptr);
        if (!panels) return;
        auto req = game::build_galactic_special_request(*panels, game::GalacticSpecialAction::choose_battle(galactic::BattleChoice::Fight),
                                                        host.session_generation(), host.mode_instance());
        CHECK(req && q.enqueue(std::move(*req)).accepted() && host.wake_controls());
        CHECK(wait_replies(q, 1).size() == 1);
        uint64_t fid = 0;
        uint32_t clock_ms = 1000;
        std::optional<game::LiveBattleEnterSnapshot> enter;
        for (int i = 0; i < 60 && !enter; ++i) {
            (void)step_galactic_poll(host, fid, clock_ms);
            enter = host.take_battle_enter();
        }
        CHECK(enter.has_value());
        if (!enter) return;
        game::GamePresentationSaveData now;
        now.presentation = bytes_of(p);
        now.overlay = new_overlay;
        now.has_presentation = now.has_overlay = true;
        now.build_tab_space = true;
        CHECK(enter->autosave && host.write_battle_autosave(*enter->autosave, now));
        dedicated_path = host.autosave_path();
    }

    const auto a = game::load_game(f.data, js, inline_path, &err), b = game::load_game(f.data, js, dedicated_path, &err);
    CHECK(a && b);
    if (!a || !b) return;
    CHECK(a->host().frame() == b->host().frame() && a->in_battle() && b->in_battle());
    const auto want = a->take_loaded_presentation(), got = b->take_loaded_presentation();
    const game::StoryPresenter shown = read(got);
    CHECK(shows(shown, "NEW_LINE") && !shows(shown, "OLD_LINE"));
    CHECK(shown.controls_locked() && shown.objectives_shown());
    CHECK(got == want);
    CHECK(b->take_loaded_overlay() == new_overlay && a->take_loaded_overlay() == new_overlay);
    CHECK(b->loaded_build_tab_space() && a->loaded_build_tab_space());
    std::printf("[ok] test_dedicated_autosave_holds_the_current_display_2292\n");
}

// #2401: end-to-end StoryCapture continuity across PresentationLog::prune() eviction and save/load.
void test_story_capture_prune_and_save_load_2401(const CampaignFixture& f) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::SessionSpec spec = f.make_campaign_spec(2401);
    spec.campaign = "GC_MENU_STORY";

    game::GameSession s(f.data, js, spec);
    std::vector<std::string> diag;
    CHECK(s.start(&diag));
    CHECK(s.story_running() && s.host().story() && s.host().story()->presentation() && s.galaxy());
    if (!s.host().story() || !s.host().story()->presentation() || !s.galaxy()) return;
    for (int i = 0; i < 2; ++i) CHECK(s.tick());

    game::StoryCapture cap;
    game::LiveStoryState st;
    const game::StoryTextLookup lookup;
    (void)cap.capture(s, lookup, st);  // drain startup Lua GUI events

    lua::PresentationLog* log = s.host().story()->presentation();
    std::vector<uint32_t> emitted_events, delivered_events;
    std::vector<uint32_t> emitted_particles, delivered_particles;
    bool saw_event_prune = false;
    bool saw_particle_prune = false;

    // 1) Emit 3000 events and 600 particles across 120 galactic ticks so StorySession::tick()
    //    runs PresentationLog::prune() on both events_ (>2048) and aged particle_effects_.
    for (int t = 0; t < 120; ++t) {
        const uint32_t host_frame = static_cast<uint32_t>(s.host().frame());
        const uint32_t gal_frame = static_cast<uint32_t>(s.galaxy()->frame());
        for (int k = 0; k < 25; ++k) {
            if (k % 5 == 0) {
                const lua::PresentationEvent& e = log->record(host_frame, lua::PresentationOp::ObjectAttachParticleEffect);
                emitted_events.push_back(e.seq);
                lua::ParticleEffectRequest r;
                r.frame = gal_frame;
                r.seq = e.seq;
                r.object = 42;
                r.type = -1;
                r.type_name = "SYN_FX_2401";
                log->record_particle_effect(std::move(r));
                emitted_particles.push_back(e.seq);
            } else {
                const lua::PresentationEvent& e = log->record(host_frame, lua::PresentationOp::GameMessage);
                emitted_events.push_back(e.seq);
            }
        }
        const size_t ev_before = log->events().size();
        const size_t fx_before = log->particle_effects().size();
        CHECK(s.tick());
        if (log->events().size() < ev_before) saw_event_prune = true;
        if (log->particle_effects().size() < fx_before) saw_particle_prune = true;

        const game::LiveStoryBatch batch = cap.capture(s, lookup, st);
        for (const lua::PresentationEvent& e : batch.lua_events) delivered_events.push_back(e.seq);
        for (const lua::ParticleEffectRequest& r : batch.particle_effects) delivered_particles.push_back(r.seq);
    }

    CHECK(saw_event_prune && saw_particle_prune);
    CHECK(log->events().size() <= 2048);
    CHECK(log->particle_effects().size() < emitted_particles.size());
    CHECK(delivered_events == emitted_events);
    CHECK(delivered_particles == emitted_particles);

    // 2) Save and load the campaign: verify PresentationLog::next_seq() and retained windows survive,
    //    and StoryCapture continues cleanly without replaying pre-save events or skipping new ones.
    const uint32_t pre_save_next_seq = log->next_seq();
    const size_t pre_save_events = log->events().size();
    const size_t pre_save_particles = log->particle_effects().size();
    std::string save_path, err;
    CHECK(game::save_game(s, path_to_utf8(f.saves_dir), "t_story_capture_2401", "StoryCapture 2401", 2401, &save_path, &err));
    const auto loaded = game::load_game(f.data, js, save_path, &err);
    CHECK(loaded && loaded->host().story() && loaded->host().story()->presentation() && loaded->galaxy());
    if (!loaded || !loaded->host().story() || !loaded->host().story()->presentation() || !loaded->galaxy()) return;

    lua::PresentationLog* loaded_log = loaded->host().story()->presentation();
    CHECK(loaded_log->next_seq() == pre_save_next_seq);
    CHECK(loaded_log->events().size() == pre_save_events);
    CHECK(loaded_log->particle_effects().size() == pre_save_particles);

    // Continuing StoryCapture immediately after load: zero pre-save events or particles replayed.
    const game::LiveStoryBatch noop = cap.capture(*loaded, lookup, st, true);
    CHECK(noop.lua_events.empty() && noop.particle_effects.empty());

    // Fresh StoryCapture on load (as App::session_started / LiveSessionHost creates): initial capture
    // drains the retained saved window, and a second capture before new events replays nothing.
    game::StoryCapture cap_fresh;
    const game::LiveStoryBatch initial = cap_fresh.capture(*loaded, lookup, st, true);
    CHECK(initial.lua_events.size() == pre_save_events);
    CHECK(initial.particle_effects.size() == pre_save_particles);
    const game::LiveStoryBatch fresh_noop = cap_fresh.capture(*loaded, lookup, st);
    CHECK(fresh_noop.lua_events.empty() && fresh_noop.particle_effects.empty());

    // 3) Emit another 2500 events and 500 particles post-load across another prune() eviction boundary.
    std::vector<uint32_t> post_emitted_events, post_delivered_events, fresh_delivered_events;
    std::vector<uint32_t> post_emitted_particles, post_delivered_particles, fresh_delivered_particles;
    bool saw_post_prune = false;
    for (int t = 0; t < 100; ++t) {
        const uint32_t host_frame = static_cast<uint32_t>(loaded->host().frame());
        const uint32_t gal_frame = static_cast<uint32_t>(loaded->galaxy()->frame());
        for (int k = 0; k < 25; ++k) {
            if (k % 5 == 0) {
                const lua::PresentationEvent& e = loaded_log->record(host_frame, lua::PresentationOp::ObjectAttachParticleEffect);
                post_emitted_events.push_back(e.seq);
                lua::ParticleEffectRequest r;
                r.frame = gal_frame;
                r.seq = e.seq;
                r.object = 42;
                r.type = -1;
                r.type_name = "SYN_FX_2401_POST";
                loaded_log->record_particle_effect(std::move(r));
                post_emitted_particles.push_back(e.seq);
            } else {
                const lua::PresentationEvent& e = loaded_log->record(host_frame, lua::PresentationOp::GameMessage);
                post_emitted_events.push_back(e.seq);
            }
        }
        const size_t ev_before = loaded_log->events().size();
        CHECK(loaded->tick());
        if (loaded_log->events().size() < ev_before) saw_post_prune = true;

        const game::LiveStoryBatch b1 = cap.capture(*loaded, lookup, st);
        for (const lua::PresentationEvent& e : b1.lua_events) post_delivered_events.push_back(e.seq);
        for (const lua::ParticleEffectRequest& r : b1.particle_effects) post_delivered_particles.push_back(r.seq);

        const game::LiveStoryBatch b2 = cap_fresh.capture(*loaded, lookup, st);
        for (const lua::PresentationEvent& e : b2.lua_events) fresh_delivered_events.push_back(e.seq);
        for (const lua::ParticleEffectRequest& r : b2.particle_effects) fresh_delivered_particles.push_back(r.seq);
    }

    CHECK(saw_post_prune && loaded_log->events().size() <= 2048);
    CHECK(!post_emitted_events.empty() && post_emitted_events.front() == pre_save_next_seq);
    CHECK(post_delivered_events == post_emitted_events);
    CHECK(post_delivered_particles == post_emitted_particles);
    CHECK(fresh_delivered_events == post_emitted_events);
    CHECK(fresh_delivered_particles == post_emitted_particles);
    std::printf("[ok] test_story_capture_prune_and_save_load_2401\n");
}

ALAMO_TEST_MAIN("alamo_game_campaign_lifecycle_tests") {
    test_pending_live_controls_2061();
    CampaignFixture f;
    CHECK(f.ok);
    if (!f.ok) return ::alamo::test::report("alamo_game_campaign_lifecycle_tests");

    test_single_owner_full_campaign_cycle_1937(f);
    for (const bool fight : {true, false}) test_land_drop_inline_1821(f, fight);
    test_paused_campaign_runs_orders(f);
    test_paused_campaign_saves_and_replays(f);
    test_transition_saves_and_save_continue_parity_1937(f);
    test_dedicated_campaign_story_gui_and_feedback_roundtrip(f);
    test_dedicated_app_entry_points_2046(f);
    test_dedicated_campaign_keeps_ticking_under_profiler(f);
    test_dedicated_recovery_save(f);
    test_dedicated_autosave_holds_the_current_display_2292(f);
    test_story_capture_prune_and_save_load_2401(f);
    return ::alamo::test::report("alamo_game_campaign_lifecycle_tests");
}
