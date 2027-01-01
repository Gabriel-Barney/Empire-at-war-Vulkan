// alamo_game_session_tests (P host, no game data needed): a synthetic skirmish through GameSession -
//   * the human fleet's opening hop (a recorded command) starts the space conflict, the battle is pushed;
//   * human Select + Attack / MoveToPosition / Stop commands reach the battle's CombatSystem / MovementSystem through
//     the SimHost order hook (routed counters, ordered target, movement goal);
//   * the battle ends (time limit) and the galaxy is back on top;
//   * determinism / replay: the recorded command stream replayed by a fresh session (0 and 4 workers) gives the
//     identical per-tick CRC log - the contract the alamo_game presentation-on/off check relies on.
//   * P4 host: the auto-resolve dialog's Withdraw accepted while the auto-resolve runs, the battle's Autoresolve ending
//     the battle, and a black-market purchase / sabotage / tech slice / super-weapon hack through the SpecialAbility
//     dialogs.
//   * OI host: the cinematic rate lock (pacing 30 / parity not inverted on exactly the locked ticks, ordered CRCs
//     untouched), fast forward, the attract demo session (AI vs AI, no human, replayable) and its controller, and the
//     camera / controls decisions on the synced hotkey / binding tables.
//   * L1/S4 wave 1: StoryUiFeed's transition rules (story_ui.hpp) and the story UI port event round trip.
//   * story t13: LinkedBattleOverlay (story_ui.hpp) - a linked battle's P10 letterbox / P11 input block, the script
//     hand-over and the kHandOverFrames fallback.
#include <algorithm>
#include <array>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <initializer_list>
#include <iterator>
#include <map>
#include <optional>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "alamo/core/ascii.hpp"
#ifdef ALAMO_GAME_HAVE_CONTROLS
#include "alamo/game/presentation_lifetime.hpp"
#include "observed_session_host.hpp"
#endif
#include "alamo/core/file_provider.hpp"
#include "alamo/core/hash.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/data/xml.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "alamo/sim/battle_recipe.hpp"
#include "alamo/game/attract_mode.hpp"
#include "alamo/game/command_admission.hpp"
#include "alamo/game/game_controls.hpp"
#include "alamo/game/hud_feeds.hpp"
#include "alamo/game/setup_drag.hpp"
#include "alamo/sim/battle_tables.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "alamo/tactical/fog/fog_grid.hpp"
#include "alamo/game/tactical_hud_feed.hpp"
#include "alamo/game/hud_actions.hpp"
#include "alamo/commands/fleet_group.hpp"
#include "alamo/ai/tactical/group_order.hpp"
#include "alamo/lua/object_bridge.hpp"
#include "alamo/ui/galactic_hud.hpp"  // galactic_structure_pads_shown
#include "alamo/ui/camera.hpp"     // camera_mode_crc_test (#1180)
#include "alamo/ui/gui_menus.hpp"  // kAutoResolve*
#include "alamo/ui/hud_input.hpp"  // camera_mode_crc_test (#1180)
#include "alamo/game/planet_map.hpp"
#include "alamo/game/radar_feed.hpp"
#include "alamo/game/galactic_feedback.hpp"
#include "alamo/game/battle_orders.hpp"
#include "alamo/game/game_session.hpp"
#include "alamo/game/story_capture.hpp"
#include "alamo/game/story_present.hpp"
#include "alamo/sim/battle_ai.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/sim/campaign_missions.hpp"
#include "alamo/sim/story_session.hpp"
#include "alamo/game/save_export.hpp"
#include "alamo/terrain/ted.hpp"
#include "alamo/terrain/fow.hpp"
#include "alamo/game/save_games.hpp"
#include "alamo/game/story_script.hpp"
#include "alamo/game/story_ui.hpp"
#include "alamo/jobs/crc_recorder.hpp"
#include "alamo/sim/l1_loaders.hpp"  // skirmish_option_defaults
#include "alamo/sim/save_session.hpp"
#include "alamo/lua/story_model.hpp"
#include "alamo/sim/tactical_battle.hpp"
#include "alamo/vfs/vfs.hpp"
#include "alamo/sim/ship_names.hpp"
#include "alamo/test/galaxy_setup_builder.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"
#include "alamo/test/galactic_dummies.hpp"
#include "shared_game_data.hpp"

using namespace alamo;
namespace fs = std::filesystem;

using ::alamo::test::g_fail;

namespace {

const char* kTypes = R"(<GS>
 <Planet Name="GS_Planet"><Behavior>PLANET</Behavior><Terrain>Temperate</Terrain><Planet_Credit_Value>10</Planet_Credit_Value></Planet>
 <Projectile Name="GS_Laser_Proj"><Max_Speed>40</Max_Speed><Projectile_Damage>60</Projectile_Damage>
  <Projectile_Max_Flight_Distance>2500</Projectile_Max_Flight_Distance><Damage_Type>Damage_Laser</Damage_Type></Projectile>
 <SpaceUnit Name="GS_Frigate"><Victory_Relevant>Yes</Victory_Relevant>
  <Tactical_Health>900</Tactical_Health><Max_Speed>3.0</Max_Speed><Max_Rate_Of_Turn>2.0</Max_Rate_Of_Turn>
  <Hyperspace>Yes</Hyperspace><Hyperspace_Speed>1.5</Hyperspace_Speed><AI_Combat_Power>1000</AI_Combat_Power>
  <CategoryMask>Frigate</CategoryMask><Targeting_Max_Attack_Distance>1400</Targeting_Max_Attack_Distance>
  <Population_Value>2</Population_Value><Armor_Type>Armor_Ship</Armor_Type>
  <HardPoints>HP_GS_Laser</HardPoints>
  <Should_Be_Destroyed_When_All_Hardpoints_Destroyed>No</Should_Be_Destroyed_When_All_Hardpoints_Destroyed>
  <Behavior>SELECTABLE</Behavior><Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living><SpaceBehavior>STARSHIP_LOCOMOTOR, REVEAL</SpaceBehavior>
  <Space_FOW_Reveal_Range>1500</Space_FOW_Reveal_Range>
  <Custom_Soft_Footprint_Radius>60</Custom_Soft_Footprint_Radius>
 </SpaceUnit>
 <SpaceUnit Name="GS_Corvette"><Variant_Of_Existing_Type>GS_Frigate</Variant_Of_Existing_Type>
  <Tactical_Health>400</Tactical_Health><Max_Speed>5.0</Max_Speed><AI_Combat_Power>400</AI_Combat_Power>
  <CategoryMask>Corvette</CategoryMask><Population_Value>1</Population_Value>
  <Custom_Soft_Footprint_Radius>30</Custom_Soft_Footprint_Radius></SpaceUnit>
 <GroundInfantry Name="GS_Trooper"><Victory_Relevant>Yes</Victory_Relevant><Tactical_Health>100</Tactical_Health><AI_Combat_Power>50</AI_Combat_Power>
  <Population_Value>1</Population_Value></GroundInfantry>
 <SpaceUnit Name="GS_Smuggler"><Variant_Of_Existing_Type>GS_Corvette</Variant_Of_Existing_Type><Is_Named_Hero>Yes</Is_Named_Hero>
  <Abilities SubObjectList="Yes"><Black_Market_Ability Name="GS_Smuggler_Black_Market">
   <Min_Respawn_Times>30, 30, 30, 30, 30</Min_Respawn_Times><Max_Respawn_Times>40, 40, 40, 40, 40</Max_Respawn_Times>
   <Price_Modifier>1.0</Price_Modifier></Black_Market_Ability></Abilities></SpaceUnit>
 <SpaceUnit Name="GS_Saboteur"><Variant_Of_Existing_Type>GS_Corvette</Variant_Of_Existing_Type><Is_Generic_Hero>Yes</Is_Generic_Hero>
  <Abilities SubObjectList="Yes"><Galactic_Sabotage_Ability Name="GS_Saboteur_Sabotage">
   <Can_Destroy_Special_Structure>Yes</Can_Destroy_Special_Structure><Sabotage_Cost_Increase_Factor>2.0</Sabotage_Cost_Increase_Factor>
  </Galactic_Sabotage_Ability></Abilities></SpaceUnit>
 <SpaceUnit Name="GS_Slicer"><Variant_Of_Existing_Type>GS_Corvette</Variant_Of_Existing_Type><Is_Named_Hero>Yes</Is_Named_Hero>
  <Abilities SubObjectList="Yes"><Hack_Super_Weapon_Ability Name="GS_Slicer_Hack"><Causes_Despawn>No</Causes_Despawn>
  </Hack_Super_Weapon_Ability></Abilities></SpaceUnit>
 <SpaceUnit Name="GS_R2"><Variant_Of_Existing_Type>GS_Corvette</Variant_Of_Existing_Type><Is_Named_Hero>Yes</Is_Named_Hero>
  <Abilities SubObjectList="Yes"><Slicer_Ability Name="GS_R2_Slicer">
   <Min_Respawn_Time_Per_Tech_Level>20, 20, 20, 20, 20</Min_Respawn_Time_Per_Tech_Level>
   <Max_Respawn_Time_Per_Tech_Level>30, 30, 30, 30, 30</Max_Respawn_Time_Per_Tech_Level></Slicer_Ability></Abilities></SpaceUnit>
 <SpaceUnit Name="GS_Stolen"><Variant_Of_Existing_Type>GS_Corvette</Variant_Of_Existing_Type><Affiliation>Rebel</Affiliation>
  <Tech_Level>1</Tech_Level><Build_Initially_Locked>Yes</Build_Initially_Locked>
  <Build_Can_Be_Unlocked_By_Slicer>Yes</Build_Can_Be_Unlocked_By_Slicer><Slice_Cost_Credits>1500</Slice_Cost_Credits></SpaceUnit>
 <SpaceUnit Name="GS_DeathStar"><Variant_Of_Existing_Type>GS_Frigate</Variant_Of_Existing_Type></SpaceUnit>
 <SpaceUnit Name="GS_Hunter"><Variant_Of_Existing_Type>GS_Corvette</Variant_Of_Existing_Type><Is_Generic_Hero>Yes</Is_Generic_Hero>
  <Abilities SubObjectList="Yes"><Neutralize_Hero_Ability Name="GS_Hunter_Neutralize_Hero">
   <Owner_Respawn_Time_In_Secs>120.0, 150.0</Owner_Respawn_Time_In_Secs><Target_Respawn_Time_In_Secs>240.0, 300.0</Target_Respawn_Time_In_Secs>
   <Can_Neutralize_Minor_Heroes>Yes</Can_Neutralize_Minor_Heroes><Can_Neutralize_Major_Heroes>Yes</Can_Neutralize_Major_Heroes>
  </Neutralize_Hero_Ability></Abilities></SpaceUnit>
 <SpaceUnit Name="GS_Mark"><Variant_Of_Existing_Type>GS_Corvette</Variant_Of_Existing_Type><Is_Generic_Hero>Yes</Is_Generic_Hero>
  <Neutralization_Cost>1200</Neutralization_Cost><Can_Be_Neutralized_By_Minor_Heroes>Yes</Can_Be_Neutralized_By_Minor_Heroes></SpaceUnit>
 <SpaceUnit Name="GS_Carrier"><Variant_Of_Existing_Type>GS_Frigate</Variant_Of_Existing_Type>
  <HardPoints>HP_GS_Laser, HP_GS_Bay</HardPoints><SpaceBehavior>STARSHIP_LOCOMOTOR, REVEAL, SPAWN_SQUADRON</SpaceBehavior>
  <Starting_Spawned_Units_Tech_0>GS_Corvette, 1</Starting_Spawned_Units_Tech_0>
  <Spawned_Squadron_Delay_Seconds>1.0</Spawned_Squadron_Delay_Seconds></SpaceUnit>
 <GroundStructure Name="GS_Cantina"><Victory_Relevant>Yes</Victory_Relevant><Tactical_Health>500</Tactical_Health><Sabotage_Cost_Credits>800</Sabotage_Cost_Credits></GroundStructure>
 <Marker Name="DEMO_CONTROLLER"><Is_Marker>Yes</Is_Marker><Lua_Script>Demo_Attract_Controller</Lua_Script></Marker>
 <Marker Name="Story_Trigger_Zone_00"><Is_Marker>Yes</Is_Marker></Marker>
 <Marker Name="Story_Trigger_Zone_01"><Is_Marker>Yes</Is_Marker></Marker>
 <Marker Name="Story_Trigger_Zone_02"><Is_Marker>Yes</Is_Marker></Marker>
</GS>
)";
// P4 host: one Empire item (offered at Empire planets) and one Rebel item.
const char* kBlackMarket = R"(<BlackMarketItems>
 <Item Name="GS_Item_Empire"><Faction>Empire</Faction><Tech_Level>1</Tech_Level><Base_Cost_Credits>1000</Base_Cost_Credits>
  <Uncommon_Price_Multiplier>5.5</Uncommon_Price_Multiplier><Ability_Names>GS_Ability_X</Ability_Names></Item>
 <Item Name="GS_Item_Rebel"><Faction>Rebel</Faction><Tech_Level>2</Tech_Level><Base_Cost_Credits>2000</Base_Cost_Credits></Item>
</BlackMarketItems>
)";
const char* kHardpoints = R"(<HardPoints>
 <HardPoint Name="HP_GS_Laser"><Type>HARD_POINT_WEAPON_LASER</Type><Health>150</Health>
  <Is_Targetable>Yes</Is_Targetable><Is_Destroyable>Yes</Is_Destroyable>
  <Fire_Projectile_Type>GS_Laser_Proj</Fire_Projectile_Type><Fire_Min_Recharge_Seconds>2.0</Fire_Min_Recharge_Seconds>
  <Fire_Max_Recharge_Seconds>3.0</Fire_Max_Recharge_Seconds><Fire_Pulse_Count>2</Fire_Pulse_Count>
  <Fire_Pulse_Delay_Seconds>0.2</Fire_Pulse_Delay_Seconds><Fire_Range_Distance>1400</Fire_Range_Distance><Fire_Cone_Width>360</Fire_Cone_Width><Fire_Cone_Height>180</Fire_Cone_Height></HardPoint>
<HardPoint Name="HP_GS_Bay"><Type>HARD_POINT_FIGHTER_BAY</Type><Health>200</Health>
  <Fighter_Bay_Flyout_Distance>100</Fighter_Bay_Flyout_Distance></HardPoint>
</HardPoints>
)";
const char* kFactions = R"(<Factions>
 <Faction Name="Empire"><Is_Playable>Yes</Is_Playable><Basic_AI>BasicEmpire</Basic_AI><Can_Control_Planets>Yes</Can_Control_Planets>
  <Space_Tactical_Unit_Cap>20</Space_Tactical_Unit_Cap><Space_Retreat_Countdown_Seconds>5</Space_Retreat_Countdown_Seconds></Faction>
 <Faction Name="Rebel"><Is_Playable>Yes</Is_Playable><Basic_AI>BasicRebel</Basic_AI><Can_Control_Planets>Yes</Can_Control_Planets>
  <Space_Tactical_Unit_Cap>5</Space_Tactical_Unit_Cap><Space_Retreat_Countdown_Seconds>5</Space_Retreat_Countdown_Seconds>
  <Land_Mode_Selection_Blob_Material_Name>Selection_Rebel_Land</Land_Mode_Selection_Blob_Material_Name>
  <Space_Mode_Selection_Blob_Material_Name>Selection_Rebel_Space</Space_Mode_Selection_Blob_Material_Name>
  <Land_Mode_Garrison_Selection_Blob_Material_Name>Selection_Garrison_Land</Land_Mode_Garrison_Selection_Blob_Material_Name>
  <Space_Mode_Garrison_Selection_Blob_Material_Name>Selection_Garrison_Space</Space_Mode_Garrison_Selection_Blob_Material_Name></Faction>
 <Faction Name="Neutral"><Is_Neutral>Yes</Is_Neutral></Faction>
 <Faction Name="Underworld"><Can_Control_Planets>Yes</Can_Control_Planets></Faction>
</Factions>
)";

// the DEMO_CONTROLLER marker's Lua_Script for the attract tests. A test stand-in written here (the shipped
// Demo_Attract_Controller.lua needs the PG library scripts; real data runs it in attract_demo_real_test): the same engine
// calls in the same order - FogOfWar.Reveal_All for the three players (results kept, as the shipped script keeps them),
// then every unit of each player Attack_Moves to a GameRandom(1, 3) zone of its side.
const char* kDemoControllerLua = R"(
function Base_Definitions() ServiceRate = 0.1 Moves = 0 end
function main()
  local sides = { {"Empire", "STORY_TRIGGER_ZONE_02"}, {"Rebel", "STORY_TRIGGER_ZONE_00"}, {"Underworld", "STORY_TRIGGER_ZONE_01"} }
  Reveals = {}
  for i, side in ipairs(sides) do Reveals[i] = FogOfWar.Reveal_All(Find_Player(side[1])) end
  for i, side in ipairs(sides) do
    local zones = Find_All_Objects_Of_Type(side[2])
    for k, unit in pairs(Find_All_Objects_Of_Type(Find_Player(side[1]))) do
      unit.Attack_Move(zones[GameRandom(1, 3)].Get_Position())
      Moves = Moves + 1
    end
  end
end
)";

using ::alamo::test::write_file;

std::string make_data() {
    const fs::path root = fs::temp_directory_path() / "alamo_game_session_tests";
    std::error_code ec;
    remove_all_long(root, ec);
    const fs::path x = root / "Data/XML";
    write_file(x / "GameObjectFiles.xml", "<GameObjectFiles><File>GSTypes.xml</File></GameObjectFiles>\n");
    write_file(x / "GSTypes.xml", ::alamo::test::with_galactic_dummies(kTypes));
    write_file(root / "Data/Scripts/GameObject/Demo_Attract_Controller.lua", kDemoControllerLua);
    write_file(x / "HardPointDataFiles.xml", "<Hard_Point_Files><File>GSHardPoints.xml</File></Hard_Point_Files>\n");
    write_file(x / "GSHardPoints.xml", kHardpoints);
    write_file(x / "FactionFiles.xml", "<FactionFiles><File>GSFactions.xml</File></FactionFiles>\n");
    write_file(x / "GSFactions.xml", kFactions);
    write_file(x / "TradeRouteFiles.xml", "<TradeRouteFiles></TradeRouteFiles>\n");
    // #950: a one-planet campaign for the Advanced Game Options save test (game_options_load_test).
    write_file(x / "CampaignFiles.xml", "<CampaignFiles><File>GSCampaigns.xml</File></CampaignFiles>\n");
    write_file(x / "GSCampaigns.xml",
               "<Campaigns><Campaign Name=\"GS_GC\"><Locations>GS_Planet</Locations>"
               "<Starting_Active_Player>Empire</Starting_Active_Player>"
               "<Starting_Credits>Empire, 1000</Starting_Credits><Starting_Credits>Rebel, 1000</Starting_Credits>"
               "<AI_Player_Control>Empire, None</AI_Player_Control><AI_Player_Control>Rebel, None</AI_Player_Control>"
               "</Campaign></Campaigns>\n");
    write_file(x / "BlackMarketItems.xml", kBlackMarket);
    // P4 host: the hack's required type and cost; an auto-resolve shown for 2 s (the Withdraw drains while it runs).
    write_file(x / "GameConstants.xml",
               "<GameConstants>\n <Damage_Types>Damage_Default, Damage_Laser</Damage_Types>\n"
               " <Armor_Types>Armor_Default, Armor_Ship</Armor_Types>\n"
               " <Damage_To_Armor_Mod>Damage_Laser, Armor_Ship, 0.8</Damage_To_Armor_Mod>\n"
               " <Space_Retreat_Allowed_Countdown_Seconds>5.0</Space_Retreat_Allowed_Countdown_Seconds>\n"
               " <Hack_Super_Weapon_Required_Type>GS_DeathStar</Hack_Super_Weapon_Required_Type>\n"
               " <Hack_Super_Weapon_Cost>500</Hack_Super_Weapon_Cost>\n"
               " <AutoResolveDisplayTime>2.0</AutoResolveDisplayTime>\n"
               // OI host: the attract demo constants (FoC values, two maps / delays for the cycle test).
               " <Demo_Attract_Maps>Demo_Attract_Kamino.ted, GS_SPACE</Demo_Attract_Maps>\n"
               " <Demo_Attract_Start_Timeout_Seconds>3600</Demo_Attract_Start_Timeout_Seconds>\n"
               " <Demo_Attract_Map_Cycle_Delay_Seconds>1200, 600</Demo_Attract_Map_Cycle_Delay_Seconds>\n"
               " <Main_Menu_Demo_Attract_Mode> Yes </Main_Menu_Demo_Attract_Mode>\n</GameConstants>\n");
    return path_to_utf8(root);
}

std::shared_ptr<terrain::MapData> space_map() {
    auto map = std::make_shared<terrain::MapData>();
    map->space.present = true;
    for (int i = 0; i < 3; ++i) {
        map->space.playable_min[i] = -3000.0f;
        map->space.playable_max[i] = 3000.0f;
    }
    map->playable.present = map->playable.has_outer_box = true;
    for (int i = 0; i < 3; ++i) {
        map->playable.outer_min[i] = -3000.0f;
        map->playable.outer_max[i] = 3000.0f;
    }
    return map;
}

game::SessionSpec spec_for(const std::shared_ptr<terrain::MapData>& map) {
    game::SessionSpec s;
    s.kind = game::SessionKind::Skirmish;
    s.skirmish_map = "GS_SPACE";
    s.skirmish_map_data = map;
    s.skirmish.human_faction = "Rebel";
    s.skirmish.ai_faction = "Empire";
    // Rebel cap 5: the second frigate stays in the reinforcement pool (Reinforce test).
    s.skirmish.units_human = {"GS_Frigate", "GS_Frigate", "GS_Corvette", "GS_Corvette"};
    s.skirmish.units_ai = {"GS_Frigate", "GS_Frigate", "GS_Frigate", "GS_Corvette"};
    s.skirmish.ground_human = {"GS_Trooper", "GS_Trooper"};  // on the human planet's surface (FleetManagement launch / land)
    s.skirmish.planet_type = "GS_Planet";
    s.seed = 7;
    s.battle_max_frames = 900;
    s.ask_battle_choice = true;
    s.skirmish_hop = true;  // these runs test the galactic conflict flows (battle choice, auto-resolve, retreat)
    return s;
}

struct RunResult {
    CrcLog crc;
    uint64_t ticks = 0;
};

// The fleet retreat destination rule of legacy docs/re/TACTICAL_GAPS.md §4.5, written out for this galaxy: planets newest
// first (reverse row order), skipping the battle planet and unowned (-1) planets, smallest squared 3-D distance
// (double, strict <) under the first filter that has a candidate: (1) orbit controller = R (the starbase owner at
// starbase level > 0, else the owner of the first idle fleet in orbit with a live unit - every fleet here is a combat
// fleet); (2) ground-base owner (the first live structure's owner) = R or starbase owner = R; (3) a neutral faction's
// planet; (4) any.
PlanetIndex expected_retreat(const galactic::GalacticSim& g, int32_t r, PlanetIndex from) {
    const objects::ObjectStore& st = g.store();
    const Vec3 o = g.planets()[from].position;
    auto controller = [&](size_t p) -> int32_t {
        const galactic::PlanetState& pl = g.planets()[p];
        if (pl.starbase_level > 0) return pl.starbase_owner;
        for (const uint32_t f : pl.orbit) {
            const galactic::FleetState& fl = g.fleets()[f];
            if (!fl.alive || fl.moving) continue;
            for (const objects::ObjectHandle m : fl.contents)
                if (st.alive(m)) return fl.owner;
        }
        return -1;
    };
    auto ground_owner = [&](size_t p) -> int32_t {
        for (const objects::ObjectHandle h : g.planets()[p].structures)
            if (st.alive(h)) return st.owner(h);
        return -1;
    };
    auto neutral = [&](size_t p) {
        const uint32_t f = g.players()[static_cast<size_t>(g.planets()[p].owner)].faction;
        return f < g.rules().factions.size() && g.rules().factions[f].is_neutral;
    };
    const std::function<bool(size_t)> filters[] = {[&](size_t p) { return controller(p) == r; },
                                                   [&](size_t p) { return ground_owner(p) == r || g.planets()[p].starbase_owner == r; },
                                                   [&](size_t p) { return neutral(p); },
                                                   [](size_t) { return true; }};
    for (const auto& keep : filters) {
        PlanetIndex best = kInvalidPlanet;
        double best_d = 0.0;
        for (size_t i = g.planets().size(); i-- > 0;) {
            if (!g.planets()[i].is_planet || i == from || g.planets()[i].owner < 0 || !keep(i)) continue;
            const Vec3 q = g.planets()[i].position;
            const double dx = static_cast<double>(q.x) - o.x, dy = static_cast<double>(q.y) - o.y, dz = static_cast<double>(q.z) - o.z;
            const double d = dx * dx + dy * dy + dz * dz;
            if (best == kInvalidPlanet || d < best_d) {
                best = static_cast<PlanetIndex>(i);
                best_d = d;
            }
        }
        if (best != kInvalidPlanet) return best;
    }
    return kInvalidPlanet;
}

// The live run's setup (applied right after start() by the live run and its replays, a GalacticSim direct operation like
// the starting forces): a human cantina on the home planet - a ground base, so the withdrawn fleet's retreat finder picks
// the home planet (filter 2) and the FleetManagement launch / land below happen there.
void home_base_setup(game::GameSession& s) {
    sim::GalacticMode* gm = s.host().galactic_mode();
    galactic::GalacticSim* gs = gm ? gm->sim() : nullptr;
    if (!gs) return;
    const objects::ObjectHandle h = gs->spawn_unit(s.local_player(), game::kSkirmishHumanPlanet, gs->rules().find_type("GS_Cantina"));
    CHECK(gs->store().exists(h));
}

// Live run with scripted orders: returns the recording and the CRC log.
// #327 t04 (#50 t09 glue): a battle that ends inside a tick is dropped by CampaignBattles before collect_presentation
// drains it; the battle_dropping hook keeps its last tick's presentation events, and the session hands them out on that
// tick, before nothing else. A carrier's single-ship launches (PresentationEventKind::HangarLaunch) put events on known
// frames: run A finds the first launch frame F, run B ends the battle on frame F (battle_max_frames), so that launch lands
// in the dropped tick. Every run: the events the session handed out are exactly run A's up to B's end, none twice.
struct PresentationRun {
    std::vector<sim::PresentationEvent> events;  // in hand-out order
    size_t end_tick_events = 0;                  // handed out on the tick the battle ended
    size_t after_end_events = 0;                 // handed out on the ticks after it
    bool ended = false;
};
PresentationRun presentation_run(const game::GameData& data, const game::SessionSpec& base, uint32_t max_frames) {
    game::SessionSpec spec = base;
    spec.skirmish.units_human = {"GS_Carrier", "GS_Frigate"};
    spec.battle_max_frames = max_frames;
    PresentationRun out;
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    game::GameSession s(data, js, spec);
    CHECK(s.start(nullptr, nullptr, nullptr));
    if (!s.started()) return out;
    s.set_presentation_events(true);
    home_base_setup(s);
    uint64_t t = 0, asked = 0;
    while (t < 4000 && !s.in_battle()) {
        if (s.battle_choice_pending()) {
            if (asked == 0) asked = t;
            if (t >= asked + 10) (void)s.choose_battle(galactic::BattleChoice::Fight);
        }
        s.tick();
        ++t;
        out.events.insert(out.events.end(), s.presentation_events().begin(), s.presentation_events().end());
    }
    CHECK(s.in_battle());
    for (uint64_t i = 0; i < 3000 && s.in_battle(); ++i) {
        s.tick();
        out.events.insert(out.events.end(), s.presentation_events().begin(), s.presentation_events().end());
        if (!s.in_battle()) out.end_tick_events = s.presentation_events().size();
    }
    out.ended = !s.in_battle();
    for (int i = 0; i < 5; ++i) {
        s.tick();
        out.after_end_events += s.presentation_events().size();
    }
    return out;
}

void presentation_merge_test(const game::GameData& data, const game::SessionSpec& spec) {
    using PK = sim::PresentationEventKind;
    const PresentationRun a = presentation_run(data, spec, 900);
    uint32_t first_launch = 0;
    for (const sim::PresentationEvent& e : a.events)
        if (e.kind == PK::HangarLaunch && (first_launch == 0 || e.frame < first_launch)) first_launch = e.frame;
    CHECK(a.ended && first_launch > 0);
    if (first_launch == 0) return;
    const PresentationRun b = presentation_run(data, spec, first_launch);
    std::printf("presentation merge: run A %zu events (first launch at battle frame %u), run B ends at frame %u: %zu events, %zu "
                "on the end tick, %zu after\n",
                a.events.size(), first_launch, first_launch, b.events.size(), b.end_tick_events, b.after_end_events);
    CHECK(b.ended && b.after_end_events == 0);
    // the launch on the battle's last frame reached the host on the end tick
    CHECK(b.end_tick_events > 0 && !b.events.empty() && b.events.back().kind == PK::HangarLaunch &&
          b.events.back().frame == first_launch);
    // run B handed out run A's events up to its end, in order, none lost and none twice
    std::vector<sim::PresentationEvent> want;
    for (const sim::PresentationEvent& e : a.events)
        if (e.frame <= first_launch) want.push_back(e);
    const auto same = [](const sim::PresentationEvent& x, const sim::PresentationEvent& y) {
        return x.kind == y.kind && x.player == y.player && x.type == y.type && x.object == y.object && x.frame == y.frame;
    };
    CHECK(b.events.size() == want.size() && std::equal(b.events.begin(), b.events.end(), want.begin(), same));
}

// #2611, #2612: in a game session a script's order reaches the battle once, whichever hook would also take it.
void script_orders_test(const game::GameData& data, const game::SessionSpec& base) {
    game::SessionSpec spec = base;
    spec.ask_battle_choice = false;
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    game::GameSession s(data, js, spec);
    CHECK(s.start(nullptr, nullptr, nullptr));
    if (!s.started()) return;
    for (int i = 0; i < 4000 && (!s.in_battle() || s.battle()->frame() < 90); ++i) s.tick();
    CHECK(s.in_battle());
    if (!s.in_battle()) return;
    sim::TacticalBattle& b = *s.battles()->battle();
    const objects::ObjectStore& st = s.host().tactical()->primary();
    std::vector<uint32_t> own;
    uint32_t foe = commands::kNoObject;
    for (const auto& u : b.units()) {
        if (!u.alive || !u.movable) continue;
        if (st.owner(u.h) == s.local_player()) own.push_back(static_cast<uint32_t>(u.id));
        else foe = static_cast<uint32_t>(u.id);
    }
    CHECK(own.size() >= 2 && foe != commands::kNoObject);
    if (own.size() < 2 || foe == commands::kNoObject) return;
    const uint32_t ship = own[0], mate = own[1];
    const auto id = static_cast<objects::ObjectId>(ship);
    int given = 0;  // signal 0xb: an order replaced the ship's last one
    const uint32_t listener = b.add_order_replaced_listener([&](objects::ObjectId o) { given += o == id ? 1 : 0; });
    const auto script = [&](const commands::EventData& ev) {
        given = 0;
        return s.host().execute_direct(static_cast<uint8_t>(s.local_player()), commands::CommandSource::Script, ev);
    };
    using R = commands::RejectReason;
    commands::EventData face(commands::EventType::Facing);
    face.set_f("angle", b.movement().view(id).yaw + 120.0f).set_ids("units", {ship});
    CHECK(script(face) == R::None && given == 1);
    CHECK(b.movement().view(id).has_goal);
    CHECK(script(commands::ev::move_to_object(mate, {ship})) == R::None && given == 1);
    CHECK(b.movement().view(id).has_goal);
    CHECK(script(commands::ev::attack(foe, {ship})) == R::None && given == 1);
    CHECK(b.combat().ordered_target(id) == static_cast<objects::ObjectId>(foe));
    const auto lua_order = [&](lua::LuaOrder order, uint32_t target, Vec3 at) {
        const uint32_t units[] = {ship};
        return *ai::tactical::tf_group_order_event(lua::kLuaOrderSubtype + static_cast<uint32_t>(order), units,
                                                   static_cast<int32_t>(target), at.x, at.y, at.z, 0);
    };
    CHECK(script(lua_order(lua::LuaOrder::MoveTo, commands::kNoObject, {500.0f, 0.0f, 0.0f})) == R::None && given == 1);
    CHECK(b.movement().view(id).has_goal);
    CHECK(script(lua_order(lua::LuaOrder::Guard, foe, {})) == R::None && given == 1);
    CHECK(b.movement().view(id).has_goal);
    CHECK(s.order_stats().routed == 0);  // the player's order counters
    b.remove_order_replaced_listener(listener);
}

#ifdef ALAMO_GAME_HAVE_CONTROLS
void test_battle_view_lifetime() {
    using Battle = game::BattlePresentation;
    for (const auto kind : {Battle::Start::Inline, Battle::Start::Dedicated, Battle::Start::Benchmark}) {
        std::vector<std::string> steps;
        Battle::View view{
            .open = [&] { steps.emplace_back("open"); return true; },
            .reset_history = [&] { steps.emplace_back("history"); },
            .camera = [&] { steps.emplace_back("camera"); },
            .colors = [&] { steps.emplace_back("colors"); },
            .preload = [&] { steps.emplace_back("preload"); },
            .radar = [&] { steps.emplace_back("radar"); },
            .audio = [&] { steps.emplace_back("audio"); },
            .capture = [&] { steps.emplace_back("capture"); return true; },
            .stop = [&] { steps.emplace_back("stop"); },
        };
        const std::vector<std::string> expected{"open", "history", "camera", "colors", "preload", "radar", "audio", "capture", "stop"};
        Battle battle;
        for (int entry = 0; entry < 2; ++entry) {
            steps.clear();
            CHECK(battle.enter_view(kind, view));
            battle.leave_view(view.stop);
            CHECK(steps == expected);
        }
        steps.clear();
        view.capture = [&] { steps.emplace_back("capture"); return false; };
        CHECK(!battle.enter_view(kind, view));
        CHECK(steps == expected);
    }
}

void test_presentation_lifetime() {
    game::SessionPresentation campaign;
    auto& battle = campaign.battle;
    campaign.presenter.on_reward("LOCK_CONTROLS", {"1"}, 0.0, 0);
    CHECK(campaign.presenter.controls_locked());
    campaign.selected_planet = 9;
    battle.intro_movie_line = "INTRO";
    ui::TacticalHudFrame frame;
    battle.hud.hover(game::PublishedPickView{}, 7, -1, battle.observers, frame);
    battle.observers.flash(7, 0, 1.0);
    CHECK(!battle.camera.select_wing(3, 1.0));
    battle.interface_hidden = true;
    campaign.end_battle();
    CHECK(battle.hud.hover_ship() == 0 && battle.observers.flash_start(7, 0) < 0.0);
    CHECK(!battle.camera.select_wing(3, 1.1) && !battle.interface_hidden);
    CHECK(battle.intro_movie_line.empty());
    CHECK(campaign.selected_planet == 9);
    CHECK(campaign.presenter.controls_locked());
    campaign.end_session();
    CHECK(!campaign.presenter.controls_locked());
    CHECK(campaign.selected_planet == 0);
}
#endif

#ifdef ALAMO_GAME_HAVE_CONTROLS
// #2042: the dedicated SimOwner (live_sim) outlives nothing it writes through raw pointers: end_battle keeps the battle
// streams while it runs, and end_session and the destructor release it while the media gate, the story feedback router
// and the battle streams are still alive.
void test_presentation_lifetime_live_sim() {
    struct Seen {
        bool released = false, gate = false, feedback = false, streams = false;
    };
    auto watch = [](game::SessionPresentation& sp, Seen& seen) {
        sp.live_sim = test::observed_session_host([&sp, &seen] {
            seen.released = true;
            seen.gate = sp.media_gate_ptr != nullptr;
            seen.feedback = sp.story_feedback_ptr != nullptr;
            seen.streams = sp.battle.audio_stream != nullptr && sp.battle.notice_stream != nullptr;
        });
    };
    auto sp = std::make_unique<game::SessionPresentation>();
    Seen seen;
    watch(*sp, seen);
    const auto* audio = sp->battle.audio_stream.get();
    const auto* notice = sp->battle.notice_stream.get();
    sp->end_battle();
    CHECK(sp->battle.audio_stream.get() == audio && sp->battle.notice_stream.get() == notice);
    CHECK(!seen.released);
    sp->end_session();
    CHECK(seen.released && seen.gate && seen.feedback && seen.streams);
    CHECK(!sp->live_sim);
    Seen at_destruction;
    watch(*sp, at_destruction);
    sp.reset();
    CHECK(at_destruction.released && at_destruction.gate && at_destruction.feedback && at_destruction.streams);
    game::SessionPresentation inline_play;  // no live_sim: end_battle gives fresh streams
    const auto* old_audio = inline_play.battle.audio_stream.get();
    inline_play.end_battle();
    CHECK(inline_play.battle.audio_stream && inline_play.battle.audio_stream.get() != old_audio);
}
#endif

bool live_run(const game::GameData& data, const game::SessionSpec& spec, commands::CommandRecording& rec, RunResult& out) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::GameSession s(data, js, spec);
    std::vector<std::string> diag;
    CHECK(game::enter_game_session(s, rec, nullptr, {}, diag));
    for (const std::string& d : diag) std::printf("  diag: %s\n", d.c_str());
    if (!s.started()) return false;
    home_base_setup(s);
    // Hop + conflict: the battle starts within a few hundred ticks.
    // The pending-battle choice (ask_battle_choice): the conflict waits until the Fight answer drains from the stream.
    uint64_t t = 0, asked = 0;
    while (t < 4000 && !s.in_battle()) {
        if (s.battle_choice_pending()) {
            if (asked == 0) asked = t;
            if (t >= asked + 10) CHECK(s.choose_battle(galactic::BattleChoice::Fight));  // answered 10 ticks later
        }
        s.tick();
        ++t;
    }
    std::printf("battle choice asked at tick %" PRIu64 ", battle started at tick %" PRIu64 "\n", asked, t);
    CHECK(asked > 0 && t > asked + 10);
    CHECK(s.in_battle());
    if (!s.in_battle()) return false;
    const sim::TacticalBattle* b = s.battle();
    const objects::ObjectStore& store = s.host().modes().top_tactical()->primary();
    std::vector<uint32_t> mine;
    uint32_t enemy = 0;
    for (const objects::ObjectId id : b->movement().unit_ids()) {
        const objects::ObjectHandle h = store.find(id);
        if (!store.alive(h)) continue;
        if (store.owner(h) == s.local_player()) mine.push_back(static_cast<uint32_t>(id));
        else if (enemy == 0 && b->combat().has_unit(id)) enemy = static_cast<uint32_t>(id);
    }
    std::printf("battle: %zu human units, enemy %u\n", mine.size(), enemy);
    CHECK(mine.size() == 3 && enemy != 0);
    // Select, then attack with the selection; a few ticks later move the first unit away, then stop it.
    CHECK(s.submit(commands::ev::select(mine)).ok());
    CHECK(s.submit(commands::ev::attack(enemy, {})).ok());
    for (int i = 0; i < 5; ++i) s.tick();
    t += 5;
    CHECK(s.order_stats().attacks == 1);
    // ref5 t04 (MCX8_BINDINGS_OBJECTS §"Ship names"): the shipped lists load (EaW GameData\Data through the fallback)
    // and the battle's ships carry their galactic objects' names.
    const sim::ShipNames* names = s.host().ship_names();
    CHECK(!data.db.constants().get("ShipNameTextFiles") || (names && names->list_count() > 0));  // synthetic data: none
    if (names) {
        const objects::ObjectStore& tac = s.host().modes().top_tactical()->primary();
        size_t named = 0, copied = 0;
        for (const objects::ObjectHandle h : tac.all_objects()) {
            if (names->name(tac.id(h)).empty()) continue;
            ++named;
            const objects::ObjectId p = tac.parent_mode_id(h);
            if (p != objects::kNoObjectId && names->name(p) == names->name(tac.id(h))) ++copied;
        }
        std::printf("ship names: %zu lists, %zu named tactical objects, %zu with their galactic name\n", names->list_count(), named, copied);
    }
    if (s.battle()) CHECK(s.battle()->combat().current_target(static_cast<tactical::combat::ObjectId>(mine[0])) ==
                          static_cast<tactical::combat::ObjectId>(enemy));
    CHECK(s.submit(commands::ev::select({mine[0]})).ok());
    CHECK(s.submit(commands::ev::move_to_position(1500.0f, -1200.0f, 0.0f)).ok());
    for (int i = 0; i < 3; ++i) s.tick();
    t += 3;
    CHECK(s.order_stats().moves == 1);
    if (s.battle()) CHECK(s.battle()->movement().view(static_cast<objects::ObjectId>(mine[0])).has_goal);
    CHECK(s.submit(commands::ev::stop()).ok());
    for (int i = 0; i < 3; ++i) s.tick();
    t += 3;
    CHECK(s.order_stats().stops == 1 && s.order_stats().rejected == 0);
    // Control groups (SimHost P host block): Ctrl+3 assigns the selection, a recall restores it.
    CHECK(s.submit(commands::ev::select(mine)).ok());
    CHECK(s.submit(commands::ev::control_group(3, true)).ok());
    CHECK(s.submit(commands::ev::select({mine[0]})).ok());
    for (int i = 0; i < 3; ++i) s.tick();
    CHECK(s.host().control_group(static_cast<uint8_t>(s.local_player()), 3).size() == mine.size());
    CHECK(s.host().selection(static_cast<uint8_t>(s.local_player())).size() == 1);
    CHECK(s.submit(commands::ev::control_group(3, false)).ok());
    for (int i = 0; i < 3; ++i) s.tick();
    t += 6;
    CHECK(s.host().selection(static_cast<uint8_t>(s.local_player())).size() == mine.size());
    // #2155: an order given while the owner thread is in a long tick, with feedback that will change the selection still
    // waiting. It is admitted and acts on the selection of its turn, as a direct submit does.
    {
        const uint64_t mode = s.active_mode_instance();
        game::CommandAdmissionQueue q;
        std::promise<void> tick_ends;
        std::thread owner([&] {
            tick_ends.get_future().wait();
            (void)q.drain_on_owner(s, 1, mode);
        });
        CHECK(q.enqueue_gameplay_feedback(1, mode, commands::ev::select({mine[0]})).accepted());
        CHECK(q.enqueue_command(1, mode, commands::ev::control_group(4, true)).accepted());
        tick_ends.set_value();
        owner.join();
        for (int i = 0; i < 3; ++i) s.tick();
        CHECK(s.host().control_group(static_cast<uint8_t>(s.local_player()), 4) ==
              std::vector<objects::ObjectId>{static_cast<objects::ObjectId>(mine[0])});
        CHECK(s.submit(commands::ev::select(mine)).ok());
        for (int i = 0; i < 3; ++i) s.tick();
        t += 6;
    }
    // MoveToPositionFacing (id 47: point + facing in degrees, explicit units) through the order hook.
    {
        commands::EventData mf(commands::EventType::MoveToPositionFacing);
        mf.set_f("x", 1200.0f).set_f("y", -1000.0f).set_f("angle", 90.0f).set_ids("units", {mine[0]});
        CHECK(s.submit(std::move(mf)).ok());
        for (int i = 0; i < 3; ++i) s.tick();
        t += 3;
        CHECK(s.order_stats().moves == 2 && s.order_stats().rejected == 0);
        if (s.battle()) CHECK(s.battle()->movement().view(static_cast<objects::ObjectId>(mine[0])).has_goal);
    }
    // Reinforce (human, through the command stream): the frigate left in the pool by the cap is refused while the cap is
    // full (QueueFull), then (below, after the queued orders) lands at the requested point once a human unit died and
    // freed the population. A2k integration: the refusal is checked here, while all three human units still live; after
    // the queued hard point attack (up to 600 ticks) one of them may already be dead (stream-dependent), and then the
    // cap is no longer full.
    uint32_t reserve = 0;
    if (const sim::TacticalBattle* bt = s.battle()) {
        const auto pool = bt->reserves(s.local_player());
        std::printf("reinforce: %zu reserve(s) in the pool\n", pool.size());
        CHECK(pool.size() == 1);
        if (!pool.empty()) reserve = static_cast<uint32_t>(pool[0].galactic_id);
    }
    // Drop point: next to a live human unit (battle host: the space drop validity 0x4d6fd0 refuses fogged points, TACTICAL_GAPS §4.2).
    float rx = -1500.0f, ry = 0.0f;
    const auto drop_point = [&] {
        if (const sim::TacticalBattle* bt = s.battle())
            for (const uint32_t id : mine)
                if (bt->movement().has_unit(static_cast<objects::ObjectId>(id))) {
                    const auto v = bt->movement().view(static_cast<objects::ObjectId>(id));
                    rx = v.pos.x;
                    ry = v.pos.y + 300.0f;
                    break;
                }
    };
    if (reserve != 0) {
        for (const uint32_t id : mine) CHECK(store.alive(store.find(static_cast<objects::ObjectId>(id))));  // the cap is full
        drop_point();
        // the HUD's read of the same gate (the pad entry is disabled while the cap is full); an unknown key is
        // not a reserve.
        if (const sim::TacticalBattle* bt = s.battle()) {
            CHECK(bt->reinforce_block(s.local_player(), static_cast<objects::ObjectId>(reserve)) == commands::RejectReason::QueueFull);
            CHECK(bt->reinforce_block(s.local_player(), static_cast<objects::ObjectId>(0x7FFFFFF0u)) == commands::RejectReason::InvalidUnit);
        }
        const uint64_t rej0 = s.order_stats().rejected;
        CHECK(s.submit(commands::EventData(commands::EventType::Reinforce).set("unit", reserve).set_f("x", rx).set_f("y", ry)).ok());
        for (int i = 0; i < 3; ++i) s.tick();
        t += 3;
        CHECK(s.order_stats().reinforcements == 0 && s.order_stats().rejected == rej0 + 1);  // QueueFull: the cap is used
    }
#ifdef ALAMO_GAME_HAVE_UI
    // Pause / resume through the command stream: once the pause entry drained, no tick runs until the resume.
    s.set_fast_forward(true);
    CHECK(s.fast_forward_active());
    CHECK(s.set_paused(true));
    for (int i = 0; i < 3; ++i) s.tick();
    CHECK(s.paused());
    const uint64_t paused_at = s.host().frame();
    for (int i = 0; i < 10; ++i) CHECK(!s.tick());
    CHECK(s.host().frame() == paused_at);
    CHECK(s.set_paused(false) && !s.paused());
    CHECK(!s.fast_forward_active());
    for (int i = 0; i < 3; ++i) s.tick();
    CHECK(s.pause_events() == 2);
    // A prompt may be answered before the pause command has drained.
    CHECK(s.pause_for_story() && s.set_paused(false));
    CHECK(s.tick() && s.tick() && !s.pause_requested() && s.pause_events() == 4);
    std::printf("pause: paused at frame %" PRIu64 ", resumed\n", paused_at);
#endif
    // Queueable actions (shift+click): a hard point attack, then a queued move behind it; they run in order.
    if (s.battle() && s.battle()->combat().has_unit(static_cast<tactical::combat::ObjectId>(enemy)) &&
        s.battle()->combat().hardpoint_count(static_cast<tactical::combat::ObjectId>(enemy)) > 0) {
        const auto hp_kind = static_cast<uint32_t>(s.battle()->combat().hardpoint_kind(static_cast<tactical::combat::ObjectId>(enemy), 0));
        CHECK(s.submit(commands::ev::select({mine[1]})).ok());
        CHECK(s.submit(commands::ev::stop()).ok());  // idle: the first queued order starts at once
        s.tick();
        commands::EventData atk = commands::ev::attack(enemy, {});
        atk.set("ref2", hp_kind + 1);
        atk.set_queued(true);
        commands::EventData mv = commands::ev::move_to_position(-1500.0f, 1200.0f, 0.0f);
        mv.set_queued(true);
        CHECK(s.submit(std::move(atk)).ok());
        CHECK(s.submit(std::move(mv)).ok());
        for (int i = 0; i < 3; ++i) s.tick();
        if (const sim::TacticalBattle* bt = s.battle()) {
            const auto q = bt->queued_orders(static_cast<objects::ObjectId>(mine[1]));
            std::printf("queue: unit %u has %zu queued order(s) behind its current one\n", mine[1], q.size());
            CHECK(q.size() == 1 && q[0].kind == sim::TacticalBattle::QueuedOrder::Kind::Move);  // the attack runs, the move waits
            CHECK(bt->combat().current_target(static_cast<tactical::combat::ObjectId>(mine[1])) == static_cast<tactical::combat::ObjectId>(enemy));
        }
        // When the hard point attack completes, the queued move starts (the unit gets a movement goal).
        uint64_t waited = 0;
        while (waited < 600 && s.battle() && !s.battle()->queued_orders(static_cast<objects::ObjectId>(mine[1])).empty()) {
            s.tick();
            ++waited;
        }
        if (const sim::TacticalBattle* bt = s.battle()) {
            const bool popped = bt->queued_orders(static_cast<objects::ObjectId>(mine[1])).empty();
            std::printf("queue: %s after %" PRIu64 " ticks\n", popped ? "the move started" : "the attack still runs", waited);
            if (popped && bt->movement().has_unit(static_cast<objects::ObjectId>(mine[1])))
                CHECK(bt->movement().view(static_cast<objects::ObjectId>(mine[1])).has_goal ||
                      bt->movement().view(static_cast<objects::ObjectId>(mine[1])).arrived);
        }
    }
    // The refused reserve lands once a human unit died and freed the population.
    if (reserve != 0) {
        drop_point();
        uint64_t waited = 0;
#ifdef ALAMO_GAME_HAVE_CONTROLS
        game::RadarFeed radar_feed;  // read-only radar feed over the live battle: one Default_Unit_Die ping per visible death
        ui::RadarSettings radar_cfg;
        ui::RadarEvents radar_events;
        uint64_t radar_deaths = 0;
#endif
        while (waited < 2000 && s.battle() && s.order_stats().reinforcements == 0) {
            if (waited % 20 == 0)
                (void)s.submit(commands::EventData(commands::EventType::Reinforce).set("unit", reserve).set_f("x", rx).set_f("y", ry));
            s.tick();
            ++waited;
            ++t;
#ifdef ALAMO_GAME_HAVE_CONTROLS
            if (const sim::TacticalBattle* bt = s.battle()) {
                radar_deaths += bt->combat().deaths().size();
                radar_feed.battle_tick(*bt, store, data.types, {}, s.local_player(), nullptr, radar_cfg, radar_events);
            }
#endif
        }
#ifdef ALAMO_GAME_HAVE_CONTROLS
        std::printf("radar feed: %" PRIu64 " death(s), %" PRIu64 " ping(s), %" PRIu64 " capture ping(s), %zu event(s) live\n", radar_deaths,
                    radar_feed.death_pings(), radar_feed.transition_pings(), radar_events.items().size());
        CHECK(radar_feed.death_pings() <= radar_deaths);
        CHECK(radar_deaths == 0 || radar_feed.death_pings() > 0);  // the human unit that died is visible to its owner
#endif
        std::printf("reinforce: %s after %" PRIu64 " ticks\n", s.order_stats().reinforcements ? "deployed" : "not deployed", waited);
        CHECK(s.order_stats().reinforcements == 1);
        if (const sim::TacticalBattle* bt = s.battle()) CHECK(bt->reserves(s.local_player()).empty());
    }
    // (The retreat dialog's Autoresolve ends the battle: battle_auto_resolve_run.)
    // The human's withdrawn fleet goes where the retreat destination finder (legacy docs/re/TACTICAL_GAPS.md §4.5) points: the rule
    // computed here from the galaxy as it stands during the battle, cross-checked with GalacticSim's finder.
    PlanetIndex retreat_to = kInvalidPlanet;
    if (const galactic::GalacticSim* g = s.galaxy()) {
        retreat_to = expected_retreat(*g, s.local_player(), game::kSkirmishBattlePlanet);
        const PlanetIndex finder = s.battles()->conflicts().retreat_destination(s.local_player(), game::kSkirmishBattlePlanet);
        std::printf("retreat: rule -> planet %u, finder -> planet %u\n", retreat_to, finder);
        CHECK(retreat_to != kInvalidPlanet && finder == retreat_to);
    }
    // Run to the battle's end (time limit 900 frames) and a little past it.
    uint64_t after = 0;
    while (t < 8000 && after < 60) {
        s.tick();
        ++t;
        if (s.skirmish_over()) ++after;
    }
    CHECK(s.skirmish_over() && s.host().modes().depth() == 1);
    // Fleet drag and drop (FleetManagement, GalacticSim P host block): detach one unit of a human fleet into a fleet of its
    // own at the planet, then merge it back.
    if (const galactic::GalacticSim* g = s.galaxy()) {
        const objects::ObjectStore& gst = g->store();
        auto human_fleets = [&] {
            std::vector<uint32_t> v;
            for (uint32_t i = 0; i < g->fleets().size(); ++i)
                if (g->fleets()[i].alive && g->fleets()[i].owner == s.local_player() && !g->fleets()[i].moving && g->fleets()[i].planet != kInvalidPlanet)
                    v.push_back(i);
            return v;
        };
        for (int i = 0; i < 3000 && human_fleets().empty(); ++i) {  // the withdrawn fleet is still in hyperspace
            s.tick();
            ++t;
        }
        // The withdrawn fleet (the human's fleet that has a planet again) is where the retreat finder pointed. #1248: its
        // size depends on the battle's losses, so the fleet drag and drop below uses the fleet the trooper launches into.
        const std::vector<uint32_t> before = human_fleets();
        std::printf("fleet management: %zu human fleet(s)\n", before.size());
        CHECK(!before.empty());
        if (!before.empty()) {
            const galactic::FleetState& withdrawn = g->fleets()[before.front()];
            std::printf("retreat: the withdrawn fleet is at planet %u (expected %u)\n", withdrawn.planet, retreat_to);
            CHECK(withdrawn.planet == retreat_to);
        }
        // FleetManagement launch (op 4) and land (op 5): a trooper of the human planet's surface goes up into a human fleet
        // in orbit there, then lands again.
        size_t at = g->planets().size();
        uint32_t trooper = 0;
        for (size_t p = 0; p < g->planets().size() && trooper == 0; ++p)
            for (const objects::ObjectHandle h : g->planets()[p].surface)
                if (gst.alive(h) && gst.owner(h) == s.local_player()) {
                    trooper = static_cast<uint32_t>(gst.id(h));
                    at = p;
                    break;
                }
        uint32_t fleet = galactic::kNoFleet;
        for (int i = 0; i < 3000 && trooper != 0 && fleet == galactic::kNoFleet; ++i) {
            for (const uint32_t f : human_fleets())
                if (g->fleets()[f].planet == at) fleet = f;
            if (fleet == galactic::kNoFleet) {
                s.tick();
                ++t;
            }
        }
        std::printf("fleet management: trooper %u, human fleet at its planet: %s\n", trooper, fleet != galactic::kNoFleet ? "yes" : "no");
        CHECK(trooper != 0 && fleet != galactic::kNoFleet);
        if (trooper != 0 && fleet != galactic::kNoFleet) {
            const auto fleet_id = static_cast<uint32_t>(gst.id(g->fleets()[fleet].object));
            const auto planet_id = static_cast<uint32_t>(gst.id(g->planets()[at].object));
            const size_t n0 = g->fleets()[fleet].contents.size(), s0 = g->planets()[at].surface.size();
            CHECK(s.submit(galactic::fleet_management_event(galactic::kFleetLaunch, fleet_id, commands::kNoObject, trooper)).ok());
            for (int i = 0; i < 3; ++i) s.tick();
            t += 3;
            CHECK(g->fleets()[fleet].contents.size() == n0 + 1 && g->planets()[at].surface.size() == s0 - 1);
            {  // Fleet drag and drop (FleetManagement, GalacticSim P host block): detach the trooper into a fleet of its own
               // at the planet (op 2), then merge it back (op 3).
                const std::vector<uint32_t> fleets0 = human_fleets();
                commands::EventData det(commands::EventType::FleetManagement);
                det.set("target", planet_id).set("fleet", fleet_id).set("unit", trooper).set("op", 2u);
                CHECK(s.submit(std::move(det)).ok());
                for (int i = 0; i < 3; ++i) s.tick();
                t += 3;
                const std::vector<uint32_t> mid = human_fleets();
                CHECK(mid.size() == fleets0.size() + 1);
                uint32_t lone = 0;
                for (const uint32_t i : mid)
                    if (g->fleets()[i].contents.size() == 1 && static_cast<uint32_t>(gst.id(g->fleets()[i].contents[0])) == trooper)
                        lone = static_cast<uint32_t>(gst.id(g->fleets()[i].object));
                CHECK(lone != 0);
                commands::EventData mrg(commands::EventType::FleetManagement);
                mrg.set("target", fleet_id).set("fleet", lone).set("unit", commands::kNoObject).set("op", 3u);
                CHECK(s.submit(std::move(mrg)).ok());
                for (int i = 0; i < 3; ++i) s.tick();
                t += 3;
                CHECK(human_fleets().size() == fleets0.size());
                CHECK(g->fleets()[fleet].contents.size() == n0 + 1);
                std::printf("fleet management: detached unit %u and merged it back (%zu units)\n", trooper, n0 + 1);
            }
            CHECK(s.submit(galactic::fleet_management_event(galactic::kFleetLand, planet_id, fleet_id, trooper)).ok());
            for (int i = 0; i < 3; ++i) s.tick();
            t += 3;
            CHECK(g->fleets()[fleet].contents.size() == n0 && g->planets()[at].surface.size() == s0);
            std::printf("fleet management: launched trooper %u into fleet %u and landed it again\n", trooper, fleet_id);
        }
    }
    if (s.battles()) for (const std::string& l : s.battles()->log()) std::printf("  %s\n", l.c_str());
    std::printf("live run: %" PRIu64 " ticks, orders routed %" PRIu64 ", final CRC %016" PRIx64 "\n", t, s.order_stats().routed,
                s.host().crc_log().records.empty() ? 0 : s.host().crc_log().records.back().combined);
    out.crc = s.host().crc_log();
    out.ticks = s.ticks();
    return true;
}

// The pending-battle choice answered Auto-resolve: the conflict resolves without a battle (conflict log entry with the
// human as attacker). The prompt's Auto-Resolve forces the result (GALACTIC_DIALOGS §1.5: no AutoResolveDisplayTime
// wait), so the auto-resolve is normally never observed running; when it is, a Withdrawl 49 event (no payload; retail's
// multiplayer dialog sent it, the port has no sender) drains and Set_Retreating takes it. One after the result is a
// silent drop.
bool auto_resolve_run(const game::GameData& data, const game::SessionSpec& spec, commands::CommandRecording& rec, RunResult& out) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::GameSession s(data, js, spec);
    CHECK(s.start(nullptr, nullptr, &rec));
    if (!s.started()) return false;
    uint64_t t = 0;
    bool chose = false, saw_running = false;
    while (t < 4000 && s.battles()->conflicts().log().empty()) {
        if (!chose && s.battle_choice_pending()) chose = s.choose_battle(galactic::BattleChoice::AutoResolve);
        if (s.auto_resolving() && !saw_running) {  // a Withdrawl while the auto-resolve runs
            saw_running = true;
            CHECK(s.local_in_head_conflict());
            CHECK(s.submit(commands::EventData(commands::EventType::Withdrawl)).ok());
        }
        CHECK(!s.in_battle());
        s.tick();
        ++t;
    }
    for (int i = 0; i < 5; ++i) s.tick();  // the Withdraw drains (if it was sent on the last tick)
    t += 5;
    const auto& log = s.battles()->conflicts().log();
    CHECK(chose && log.size() == 1);
    if (!log.empty()) {
        std::printf("auto-resolve: how %u, attacker %d, defender %d, winner %d, losses %u / %u, %u RNG draws\n", static_cast<unsigned>(log[0].how), log[0].attacker,
                    log[0].defender, log[0].winner, log[0].attacker_losses, log[0].defender_losses, log[0].rng_draws);
        CHECK(log[0].attacker == s.local_player());
    }
    CHECK(s.battles()->battles_fought() == 0);
    std::printf("auto-resolve: withdraw drained %" PRIu64 ", accepted %" PRIu64 ", dropped %" PRIu64 "\n", s.port_stats().withdraw,
                s.port_stats().withdraw_accepted, s.port_stats().withdraw_dropped);
    const uint64_t early = saw_running ? 1u : 0u;
    CHECK(s.port_stats().withdraw == early && s.port_stats().withdraw_accepted == early);
    // A late Withdrawl (the auto-resolve has its result): dropped silently, the command itself succeeds (§9.2).
    const uint64_t rej0 = s.host().commands_rejected();
    CHECK(s.submit(commands::EventData(commands::EventType::Withdrawl)).ok());
    for (int i = 0; i < 3; ++i) s.tick();
    t += 3;
    CHECK(s.port_stats().withdraw == early + 1 && s.port_stats().withdraw_dropped == 1 && s.host().commands_rejected() == rej0);
    // without a cinematic camera (here: no story session) Esc is the host's (pause menu); a story Esc command
    // sent anyway is applied at the command phase for the local player and offers nothing (no story).
    CHECK(!s.story_esc() && s.port_stats().story_esc == 0);
    CHECK(s.submit(game::story_esc_event()).ok());
    for (int i = 0; i < 3; ++i) s.tick();
    t += 3;
    CHECK(s.port_stats().story_esc == 1 && s.host().commands_rejected() == rej0);
    out.crc = s.host().crc_log();
    out.ticks = s.ticks();
    std::printf("auto-resolve run: %" PRIu64 " ticks, final CRC %016" PRIx64 "\n", t, out.crc.records.empty() ? 0 : out.crc.records.back().combined);
    return true;
}

// The retreat dialog's Autoresolve (P4_SIM_SYSTEMS §9.3; the port event 0x5441 through the command stream) in a running
// battle: CampaignBattles::auto_resolve_battle stops it, the galaxy resolves it from tactical and the tactical mode pops.
bool battle_auto_resolve_run(const game::GameData& data, const game::SessionSpec& spec, commands::CommandRecording& rec, RunResult& out) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::GameSession s(data, js, spec);
    CHECK(s.start(nullptr, nullptr, &rec));
    if (!s.started()) return false;
    uint64_t t = 0;
    while (t < 4000 && !s.in_battle()) {
        if (s.battle_choice_pending()) (void)s.choose_battle(galactic::BattleChoice::Fight);
        s.tick();
        ++t;
    }
    CHECK(s.in_battle());
    if (!s.in_battle()) return false;
    // the b_retreat state - reason 2 and a partial dial while the retreat-allowed countdown runs.
    if (const sim::TacticalBattle* bt = s.battle()) {
        CHECK(bt->retreat_block(s.local_player()) == 2 && bt->retreat_allowed_progress(s.local_player()) < 1.0f && bt->retreat_countdown_progress() < 0.0f);
        CHECK(bt->retreat_block(-5) == 1);
        s.battles()->battle()->set_retreat_off(s.local_player(), true);  // #2238: no dial once the story disabled the retreat
        CHECK(bt->retreat_allowed_progress(s.local_player()) == 1.0f);
        s.battles()->battle()->set_retreat_off(s.local_player(), false);
    }
    // Past the retreat countdown (Space_Retreat_Allowed_Countdown_Seconds 5 = 150 frames): the gate lets it through.
    for (int i = 0; i < 200 && s.in_battle(); ++i, ++t) s.tick();
    if (const sim::TacticalBattle* bt = s.battle())
        CHECK(bt->retreat_allowed_progress(s.local_player()) == 1.0f && (bt->retreat_block(s.local_player()) == 0 || bt->retreat_block(s.local_player()) == 6));
    CHECK(s.in_battle() && s.auto_resolve_battle());
    uint64_t waited = 0;
    while (waited < 10 && s.in_battle()) {
        s.tick();
        ++waited;
        ++t;
    }
    std::printf("battle auto-resolve: %" PRIu64 " request(s), %" PRIu64 " refused, battle %s after %" PRIu64 " tick(s)\n",
                s.port_stats().tactical_auto_resolve, s.port_stats().tactical_auto_resolve_refused, s.in_battle() ? "still running" : "ended", waited);
    CHECK(s.port_stats().tactical_auto_resolve == 1 && s.port_stats().tactical_auto_resolve_refused == 0);
    CHECK(!s.in_battle() && s.host().modes().depth() == 1 && s.battles()->battles_fought() == 1);
    bool logged = false;
    for (const std::string& l : s.battles()->log()) logged = logged || l.find("auto-resolve from tactical") != std::string::npos;
    CHECK(logged);
    const auto& log = s.battles()->conflicts().log();
    CHECK(!log.empty() && log.back().how == 1);
    if (!log.empty()) std::printf("battle auto-resolve: conflict log how %u, winner %d\n", static_cast<unsigned>(log.back().how), log.back().winner);
    // A second request with no battle running: refused.
    CHECK(s.auto_resolve_battle());
    for (int i = 0; i < 3; ++i, ++t) s.tick();
    CHECK(s.port_stats().tactical_auto_resolve == 2 && s.port_stats().tactical_auto_resolve_refused == 1);
    out.crc = s.host().crc_log();
    out.ticks = s.ticks();
    return true;
}

// P4 host: the FoC galactic special systems through GameSession (synthetic: the shipped skirmish has none of it). The
// setup, applied right after start() by the live run and every replay alike (GalacticSim direct operations, like the
// session's starting forces): Corruption_Black_Market at the AI's Empire planet, a cantina there (Sabotage_Cost_Credits
// 800), a Death Star in the AI's orbit fleet, the human's smuggler / saboteur / slicer in orbit, 100000 credits.
struct SpecialIds {
    uint32_t planet = 0, smuggler = 0, saboteur = 0, slicer = 0, cantina = 0, death_star = 0, r2 = 0;
};
SpecialIds special_setup(game::GameSession& s) {
    SpecialIds ids;
    sim::GalacticMode* gm = s.host().galactic_mode();
    galactic::GalacticSim* gs = gm ? gm->sim() : nullptr;
    if (!gs) return ids;
    const PlanetIndex p = game::kSkirmishBattlePlanet;
    const int32_t human = s.local_player(), ai = gs->planets()[p].owner;
    test::PlanetForces forces(*gs, p);
    gs->set_corruption(p, 6, ai);  // Corruption_Black_Market
    ids.cantina = forces.spawn(ai, "GS_Cantina");
    ids.death_star = forces.spawn(ai, "GS_DeathStar");
    ids.smuggler = forces.spawn(human, "GS_Smuggler");
    ids.saboteur = forces.spawn(human, "GS_Saboteur");
    ids.slicer = forces.spawn(human, "GS_Slicer");
    ids.r2 = forces.spawn(human, "GS_R2");
    gs->add_credits(human, 100000.0f, false);
    ids.planet = static_cast<uint32_t>(gs->store().id(gs->planets()[p].object));
    return ids;
}

// #71 t08 (legacy docs/re/GALAB_ABILITIES_RE.md §7.5): a human's Neutralize_Hero. Activate (kind 1) -> the NeutralizeDialog
// event opens the panel with GalacticSim's candidates -> the pick sends SpecialAbility kind 3 -> the target is neutralized and
// the price charged. Setup as special_setup, without the Death Star (it blocks Neutralize_Hero, galab §7.1): the human's
// hunter and the AI's generic hero (Neutralization_Cost 1200) in the AI planet's orbit, 100000 credits.
struct NeutralizeIds {
    uint32_t planet = 0, hunter = 0, mark = 0;
};
NeutralizeIds neutralize_setup(game::GameSession& s) {
    NeutralizeIds ids;
    sim::GalacticMode* gm = s.host().galactic_mode();
    galactic::GalacticSim* gs = gm ? gm->sim() : nullptr;
    if (!gs) return ids;
    const PlanetIndex p = game::kSkirmishBattlePlanet;
    const int32_t me = s.local_player(), ai = gs->planets()[p].owner;
    test::PlanetForces forces(*gs, p);
    ids.mark = forces.spawn(ai, "GS_Mark");
    ids.hunter = forces.spawn(me, "GS_Hunter");
    gs->add_credits(me, 100000.0f, false);
    // A candidate must be visible (galab §7.1: the planet's fleet-contents information); spawn_unit gives no arrival
    // presence, so the human gets the fleet-contents bit (0x40, 0x50b3f0) of the planet directly.
    gs->add_visibility_modifier(p, me, galactic::VisibilityKey{static_cast<int32_t>(ids.hunter), 0, 0, 0}, 0x40, -1.0f);
    ids.planet = static_cast<uint32_t>(gs->store().id(gs->planets()[p].object));
    return ids;
}

bool neutralize_run(const game::GameData& data, const game::SessionSpec& spec, commands::CommandRecording& rec, RunResult& out) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::GameSession s(data, js, spec);
    CHECK(s.start(nullptr, nullptr, &rec));
    if (!s.started()) return false;
    const NeutralizeIds ids = neutralize_setup(s);
    sim::GalacticMode* gm = s.host().galactic_mode();
    galactic::GalacticSim* gs = gm ? gm->sim() : nullptr;
    CHECK(gs != nullptr && ids.mark && ids.hunter);
    if (!gs || !ids.mark || !ids.hunter) return false;
    const PlanetIndex p = game::kSkirmishBattlePlanet;
    const int32_t me = s.local_player();
    const uint32_t mark = ids.mark, hunter = ids.hunter, planet = ids.planet;
    auto run = [&](int n) {
        for (int i = 0; i < n; ++i) s.tick();
    };
    auto alive = [&](uint32_t id) { return gs->store().alive(gs->store().find(static_cast<objects::ObjectId>(id))); };
    CHECK(s.neutralize_rows().empty() && !s.neutralize_hero(0));  // no panel open: nothing sent
    CHECK(s.activate_special(hunter, planet));
    run(2);
    const game::SpecialDialog* d = s.special_dialog();
    CHECK(d && d->kind == galactic::kSpecialNeutralize && d->hero_id == hunter && d->planet == p);
    const std::vector<galactic::NeutralizeCandidate>& rows = s.neutralize_rows();
    CHECK(rows.size() == 1);
    if (rows.size() != 1) return false;
    CHECK(rows[0].object == static_cast<int32_t>(mark) && rows[0].eligible && rows[0].price() == 1200.0f);
    CHECK(game::neutralize_row_enabled(rows[0], 1200.0f) && !game::neutralize_row_enabled(rows[0], 1199.0f));
    const float price = rows[0].price(), c0 = gs->credits(me);
    CHECK(s.set_paused(true));
    CHECK(!s.pause_for_story());  // a story cannot claim a player pause
    CHECK(s.set_paused(false));
    CHECK(s.pause_for_story());
    run(2);
    CHECK(s.paused());
    CHECK(!s.neutralize_hero(1) && s.paused() && s.special_dialog());  // not a row: nothing sent, the panel stays open
    CHECK(!s.neutralize_hero(0) && s.special_dialog() && s.paused());  // 0x4b4d70 [H]: no special ability while paused
    CHECK(s.set_paused(false));
    CHECK(s.neutralize_hero(0) && !s.special_dialog() && s.neutralize_rows().empty());
    run(2);
    std::printf("neutralize: target alive %d, hunter alive %d, credits %.3f -> %.3f\n", alive(mark) ? 1 : 0, alive(hunter) ? 1 : 0, c0,
                gs->credits(me));
    CHECK(!alive(mark) && gs->credits(me) == c0 - commands::requantize(galactic::kQuantAmount, price));
    size_t dialogs = 0, neutralized = 0;
    for (const galactic::GalacticEvent& e : s.take_special_events()) {
        dialogs += e.kind == galactic::GalacticEventKind::NeutralizeDialog ? 1u : 0u;
        neutralized += e.kind == galactic::GalacticEventKind::HeroNeutralized && e.object == static_cast<int32_t>(mark) ? 1u : 0u;
    }
    CHECK(dialogs == 1 && neutralized == 1 && s.special_stats().dialogs == 1);
    run(30);
    out.crc = s.host().crc_log();
    out.ticks = s.ticks();
    return true;
}

bool special_run(const game::GameData& data, const game::SessionSpec& spec, commands::CommandRecording& rec, RunResult& out) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::GameSession s(data, js, spec);
    CHECK(s.start(nullptr, nullptr, &rec));
    if (!s.started()) return false;
    const SpecialIds ids = special_setup(s);
    const galactic::GalacticSim* g = s.galaxy();
    CHECK(g && ids.cantina && ids.death_star && ids.smuggler && ids.saboteur && ids.slicer && ids.r2);
    if (!g || !ids.smuggler) return false;
    const PlanetIndex p = game::kSkirmishBattlePlanet;
    const int32_t me = s.local_player();
    auto run = [&](int n) {
        for (int i = 0; i < n; ++i) s.tick();
    };
    auto dialog_kind = [&]() { return s.special_dialog() ? s.special_dialog()->kind : 0u; };
    // Executors charge the q8-requantized amount (COMMANDS 3.2 local round-trip).
    auto q8 = [](float v) { return commands::requantize(galactic::kQuantAmount, v); };
    // 1. Black market: activate (kind 1) -> SpecialDialog kind 4 -> buy (kind 4) at the offered price.
    CHECK(s.activate_special(ids.smuggler, ids.planet));
    run(2);
    std::printf("special: black-market dialog kind %u, respawn R %.2f s\n", dialog_kind(), s.special_dialog() ? s.special_dialog()->respawn_seconds : 0.0f);
    CHECK(dialog_kind() == galactic::kSpecialBlackMarket);
    const uint32_t item = g->rules().special.find_item_by_name("GS_Item_Empire");
    const std::vector<galactic::BlackMarketOffer> offers = g->bm_offers(me, p, g->store().find(static_cast<objects::ObjectId>(ids.smuggler)));
    CHECK(offers.size() == 1 && offers[0].item == item && offers[0].price == 1000.0f && !offers[0].purchased);
    {   // L1P4_LUA_GAPS 2.3: the row is clickable when not purchased and the ROUNDED price fits the ROUNDED credits.
        galactic::BlackMarketOffer o;
        o.price = 1000.3f;
        CHECK(game::black_market_row_enabled(o, 999.6f) && game::black_market_row_enabled(o, 1000.0f));
        CHECK(!game::black_market_row_enabled(o, 999.4f));
        o.purchased = true;
        CHECK(!game::black_market_row_enabled(o, 1.0e6f));
    }
    const float c0 = g->credits(me);
    CHECK(s.buy_black_market(item) && !s.special_dialog());
    run(2);
    std::printf("special: purchase: item owned %d, credits %.3f -> %.3f\n", g->bm_has_item(me, item) ? 1 : 0, c0, g->credits(me));
    CHECK(g->bm_has_item(me, item) && g->credits(me) == c0 - q8(1000.0f));
    CHECK(!g->store().alive(g->store().find(static_cast<objects::ObjectId>(ids.smuggler))));  // departed (respawn scheduled)
    CHECK(s.special_stats().purchases == 1 && !g->respawns_pending(p).empty());
    // 2. Sabotage: activate -> SpecialDialog kind 5 (the corrupted planet's special structure) -> the cantina (kind 5).
    CHECK(s.activate_special(ids.saboteur, ids.planet));
    run(2);
    CHECK(dialog_kind() == galactic::kSpecialSabotage);
    const std::vector<galactic::SabotageTarget> rows =
        g->sabotage_targets(me, p, g->store().find(static_cast<objects::ObjectId>(ids.saboteur)));
    CHECK(rows.size() == 1 && rows[0].cost == 800);
    const float c1 = g->credits(me);
    CHECK(s.sabotage_structure(ids.cantina));
    run(2);
    std::printf("special: sabotage: cantina alive %d, count %d, credits %.3f -> %.3f, events %" PRIu64 "\n",
                g->store().alive(g->store().find(static_cast<objects::ObjectId>(ids.cantina))) ? 1 : 0, g->sabotage_count(p), c1, g->credits(me),
                s.special_stats().sabotages);
    CHECK(!g->store().alive(g->store().find(static_cast<objects::ObjectId>(ids.cantina))) && g->sabotage_count(p) == 1 &&
          g->credits(me) == c1 - q8(800.0f) && s.special_stats().sabotages == 1);
    // 3. Slice (REMAINING_GAPS 1.3): activate -> SpecialDialog kind 2 with R from the tech-1 respawn range; Cancel sends
    // nothing; activate again -> pick the single row (kind 2, only-one): unlocked, charged, tech + 1, the slicer departs.
    const uint32_t stolen = g->rules().find_type("GS_Stolen");
    auto r2_alive = [&]() { return g->store().alive(g->store().find(static_cast<objects::ObjectId>(ids.r2))); };
    CHECK(s.activate_special(ids.r2, ids.planet));
    run(2);
    CHECK(dialog_kind() == galactic::kSpecialSlice);
    const float r_slice = s.special_dialog() ? s.special_dialog()->respawn_seconds : 0.0f;
    const std::vector<galactic::SliceEntry> slice = game::slice_rows(*g, me, p, ids.r2);
    std::printf("special: slice dialog: %zu row(s), R %.2f s\n", slice.size(), r_slice);
    CHECK(slice.size() == 1 && r_slice >= 20.0f && r_slice <= 30.0f);
    if (!slice.empty()) CHECK(slice[0].type == stolen && slice[0].price == 1500.0f && slice[0].chance == 1.0f);
    CHECK(!s.slice_tech(stolen + 1000u) && s.special_dialog());  // not a row: nothing sent, the dialog stays open
    s.close_special_dialog();                                    // Cancel
    CHECK(!s.slice_tech(stolen));
    run(2);
    CHECK(!g->type_unlocked(me, stolen) && r2_alive() && s.special_stats().slices == 0);
    CHECK(s.activate_special(ids.r2, ids.planet));
    run(2);
    CHECK(dialog_kind() == galactic::kSpecialSlice);
    const float cs = g->credits(me);
    const int32_t tech0 = g->players()[static_cast<size_t>(me)].tech_level;
    CHECK(s.slice_tech(stolen) && !s.special_dialog());
    run(2);
    const int32_t tech1 = g->players()[static_cast<size_t>(me)].tech_level;
    std::printf("special: slice: unlocked %d, credits %.3f -> %.3f, tech %d -> %d, slices %" PRIu64 " (%" PRIu64 " ok), unlocks %" PRIu64 "\n",
                g->type_unlocked(me, stolen) ? 1 : 0, cs, g->credits(me), tech0, tech1, s.special_stats().slices, s.special_stats().slice_successes,
                s.special_stats().types_unlocked);
    CHECK(g->type_unlocked(me, stolen) && g->credits(me) == cs - q8(1500.0f) && tech1 == tech0 + 1 && !r2_alive());
    CHECK(s.special_stats().slices == 1 && s.special_stats().slice_successes == 1 && s.special_stats().types_unlocked >= 1);
    // 4. Hack: activate -> SpecialDialog kind 7 -> hack (kind 7, Hack_Super_Weapon_Cost 500): the planet is destroyed.
    CHECK(s.activate_special(ids.slicer, ids.planet));
    run(2);
    CHECK(dialog_kind() == galactic::kSpecialHack);
    CHECK(g->store().exists(g->hack_find_super_weapon(p)));
    const float c2 = g->credits(me);
    CHECK(s.hack_super_weapon());
    run(2);
    std::printf("special: hack: destroyed %d, credits %.3f -> %.3f, hacks %" PRIu64 ", planets destroyed %" PRIu64 "\n", g->planets()[p].destroyed ? 1 : 0, c2,
                g->credits(me), s.special_stats().hacks, s.special_stats().planets_destroyed);
    CHECK(g->planets()[p].destroyed && g->credits(me) == c2 - q8(500.0f) && s.special_stats().hacks == 1 &&
          s.special_stats().planets_destroyed == 1);
    // A kind-4 answer with no dialog open is not sent.
    CHECK(!s.buy_black_market(item));
    // The presentation queue saw the events in stream order.
    const std::vector<galactic::GalacticEvent> ev = s.take_special_events();
    size_t dialogs = 0, slice_ok = 0, slice_unlocks = 0;
    for (const galactic::GalacticEvent& e : ev) {
        dialogs += e.kind == galactic::GalacticEventKind::SpecialDialog ? 1u : 0u;
        slice_ok += e.kind == galactic::GalacticEventKind::Slice && e.value == 0 && e.type == stolen ? 1u : 0u;
        slice_unlocks += e.kind == galactic::GalacticEventKind::TypeUnlocked && e.value == 2 && e.type == stolen ? 1u : 0u;
    }
    CHECK(dialogs == 5 && slice_ok == 1 && slice_unlocks == 1 && s.take_special_events().empty());
    std::printf("special: purchase / sabotage / slice / hack done by tick %" PRIu64 " (%zu events), credits %.0f\n", s.ticks(), ev.size(), g->credits(me));
    run(30);
    out.crc = s.host().crc_log();
    out.ticks = s.ticks();
    return true;
}

// the P10 bars are fully in from the first frame and stay until a script letterbox op (or the fallback); the
// P11 block holds until a script control op (or the fallback), then follows the scripts' lock; a plain battle holds nothing
// but still draws the scripts' letterbox.
// mcx4 t19 (legacy docs/re/MCX5_RE_ANSWERS.md Q3.1, 0x292590 [H]): the custom options' start / max tech get -1 for a faction
// with a non-zero Displayed_Tech_Level_Adjustment (FoC Rebel +1), 0 otherwise or without a faction.
// mcx4 t14 (legacy docs/re/SKIRMISH_SETUP.md §0, 0x4acf00 / 0x4ad000): a chosen condition the kind's set holds is kept; else the
// kind's default (MP_Default_Land_Tactical_Win_Condition / MP_Default_Space_Tactical_Win_Condition), stepped to the next
// valid value (wrapping to 0x12) when it is not valid.
// ledger: verifies GameConstants.MP_Default_Land_Tactical_Win_Condition
// ledger: verifies GameConstants.MP_Default_Space_Tactical_Win_Condition
void skirmish_win_condition_test() {
    CHECK(sim::skirmish_win_condition(0x14, false, 0x13, 0x16) == 0x14 && sim::skirmish_win_condition(0x12, true, 0x13, 0x16) == 0x12);
    CHECK(sim::skirmish_win_condition(0, false, 0x13, 0x16) == 0x13 && sim::skirmish_win_condition(0, true, 0x13, 0x16) == 0x16);
    CHECK(sim::skirmish_win_condition(0x16, false, 0x12, 0x16) == 0x12);  // a space condition in a land battle: the land default
    CHECK(sim::skirmish_win_condition(0, true, 0x13, 0x13) == 0x16);      // invalid space default 0x13 steps to 0x16
    CHECK(sim::skirmish_win_condition(0, false, 0x13, 0x16) == 0x13 && sim::skirmish_win_condition(0, false, 0x15, 0x16) == 0x12);
    // GameConstants writes the enum names (FoC: SKIRMISH_ALL_ENEMY_BASE_COMPONENTS_DESTROYED / SKIRMISH_SPACE_ENEMY_STARBASE_
    // DESTROYED), with or without the SKIRMISH_ prefix, or a number.
    CHECK(sim::parse_skirmish_victory_type("  SKIRMISH_ALL_ENEMY_BASE_COMPONENTS_DESTROYED\t") == 0x13);
    CHECK(sim::parse_skirmish_victory_type("space_enemy_starbase_destroyed") == 0x16 && sim::parse_skirmish_victory_type("19") == 0x13);
    CHECK(sim::parse_skirmish_victory_type("CONTROL_POINT_DOMINATION") == 0x15 && sim::parse_skirmish_victory_type("NOPE") == -1 &&
          sim::parse_skirmish_victory_type("") == -1 && sim::parse_skirmish_victory_type("999") == -1);
}

// mcx4 t14 (legacy docs/re/GALACTIC_DIALOGS.md §5.1.1, 0x3145c0 step 1): any one Build_Tab_* flag lists a type; none hides it.
// ledger: verifies GameObjectType.Build_Tab_Special_Structures
// ledger: verifies GameObjectType.Build_Tab_Heroes
// ledger: verifies GameObjectType.Build_Tab_Outpost
// ledger: verifies GameObjectType.Build_Tab_Space_Station
// mcx4 t14 (legacy docs/re/MCX4_T14_RE_ANSWERS.md "GameObjectType.MP_Encyclopedia_Text"): skirmish battles use the MP text
// when the type has one.
// ledger: verifies GameObjectType.MP_Encyclopedia_Text
// mcx4 t13 (legacy docs/re/MCX4_T13_RE_ANSWERS.md "Movie.SFXEvent_Frame family"): Movie SFXEvent_Frame / SpeechEvent_Frame cues
// fire on the step whose frame range (prev, now] holds them, the first in list order only.
// ledger: verifies Movie.SFXEvent_Frame
// ledger: verifies Movie.SpeechEvent_Frame
void movie_frame_cue_test() {
    const std::vector<int64_t> frames = {60, 30, 60, 90};
    CHECK(game::movie_frame_cue(frames, 59, 60) == 0);  // two cues on frame 60: the first in list order
    CHECK(game::movie_frame_cue(frames, 29, 30) == 1 && game::movie_frame_cue(frames, 60, 61) == -1);
    CHECK(game::movie_frame_cue(frames, 0, 1) == -1 && game::movie_frame_cue(frames, 89, 95) == 3);
}

// mcx4 t14 (legacy docs/re/MCX4_T14_RE_ANSWERS.md "GameObjectType.Show_Hero_Head family"): Show_Hero_Head puts a non-hero
// type (Generic_Field_Commander, Underworld_Saboteur) in the battle hero roster.
// ledger: verifies GameObjectType.Show_Hero_Head
// mcx4 t14 (legacy docs/re/MCX4_T14_RE_ANSWERS.md "Faction.Victory_Text family"): the game over screen's text and image from the
// local faction: Victory_Text / Land_Win_Image / Space_Win_Image on a win, Defeat_Text / Land_Lose_Image /
// Space_Lose_Image on a loss.
// ledger: verifies Faction.Victory_Text
// ledger: verifies Faction.Defeat_Text
// ledger: verifies Faction.Land_Win_Image
// ledger: verifies Faction.Space_Win_Image
// ledger: verifies Faction.Land_Lose_Image
// ledger: verifies Faction.Space_Lose_Image
// #725 (0x92bb0 [H]): the winner faction's campaign-end movies, and the order they play in.
// ledger: verifies Faction.Superweapon_Win_Movie
// ledger: verifies Faction.Generic_Win_Movie
// ledger: verifies Faction.Finale_Movie
// ledger: verifies Faction.Finale_Movie_2
// ledger: verifies Faction.Post_Credits_Movie
void campaign_end_movies_test() {
    // FoC Empire: Superweapon_Win_Movie Empire_Win_Deathstar, Generic_Win_Movie Empire_Win_Space, Finale_Movie Empire_Win_Land
    const auto m = [](bool gate, uint8_t kind) {
        return game::campaign_end_movies(gate, kind, "Empire_Win_Deathstar", "Empire_Win_Space", "Empire_Win_Land", "", "");
    };
    for (const uint8_t k : std::initializer_list<uint8_t>{3, 6, 7}) CHECK(m(true, k).win == "Empire_Win_Deathstar");
    for (const uint8_t k : std::initializer_list<uint8_t>{0, 1, 5, 8, 0x10}) CHECK(m(true, k).win == "Empire_Win_Space");
    CHECK(m(true, 0).finale == "Empire_Win_Land");
    const game::CampaignEndMovies off = m(false, 3);
    CHECK(off.win.empty() && off.finale.empty() && off.finale2.empty() && off.post_credits.empty());
    const auto chain = game::campaign_end_movie_chain(m(true, 0));
    CHECK(chain.size() == 3 && chain[0].name == "Empire_Win_Space" && !chain[0].loop && chain[1].name == "Empire_Win_Land" &&
          chain[2].name == "Credits" && chain[2].loop);
    // FoC Underworld: no win movies, Finale_Movie and Finale_Movie_2; a Post_Credits_Movie after the Credits loop.
    const auto uw = game::campaign_end_movie_chain(game::campaign_end_movies(
        true, 0, "", "", "Underworld_Win_Story_Campaign", "Underworld_Win_Story_Campaign_Part2", " Post "));
    CHECK(uw.size() == 4 && uw[0].name == "Underworld_Win_Story_Campaign" && uw[1].name == "Underworld_Win_Story_Campaign_Part2" &&
          uw[2].name == "Credits" && uw[3].name == "Post" && !uw[3].loop);
    const auto none = game::campaign_end_movie_chain(off);  // gate off: Credits only
    CHECK(none.size() == 1 && none[0].name == "Credits");
}

void game_over_art_test() {
    const auto art = [](bool won, bool land) {
        return game::game_over_art(won, land, "TEXT_REBEL_VICTORY", "TEXT_REBEL_DEFEAT", "i_rl_win.tga", "i_rs_win.tga",
                                   "i_rl_lose.tga", "i_rs_lose.tga");
    };
    CHECK(art(true, true).text_key == "TEXT_REBEL_VICTORY" && art(true, true).image == "i_rl_win.tga");
    CHECK(art(true, false).image == "i_rs_win.tga");
    CHECK(art(false, true).text_key == "TEXT_REBEL_DEFEAT" && art(false, true).image == "i_rl_lose.tga");
    CHECK(art(false, false).image == "i_rs_lose.tga");
    CHECK(game::game_over_art(true, true, "", "", "", "s.tga", "", "").image == "s.tga");  // a missing land image: space
    // #470: the draw's 0 picks Space; the efficiencies are truncated and clamped.
    CHECK(!game::game_over_pick_land(0) && game::game_over_pick_land(1));
    CHECK(game::score_efficiency_percent(0.876) == 87 && game::score_efficiency_percent(0.999) == 99);
    CHECK(game::score_efficiency_percent(1.5) == 100 && game::score_efficiency_percent(-0.2) == 0);
    CHECK(game::score_efficiency_percent(std::nan("")) == 0);  // cvttsd2si's INT_MIN, clamped
}

// mcx4 t14 (legacy docs/re/MCX4_T14_RE_ANSWERS.md): a planet's Encyclopedia_Weather_Name and Encyclopedia_Weather_Info text ids.
// ledger: verifies GameObjectType.Encyclopedia_Weather_Name
// ledger: verifies GameObjectType.Encyclopedia_Weather_Info
void planet_weather_lines_test() {
    const game::WeatherLines w = game::planet_weather_lines(" TEXT_WEATHER_NAME_RAIN ", "TEXT_TACTICAL_WEATHER_OBJECTIVE_RAIN\n");
    CHECK(w.name == "TEXT_WEATHER_NAME_RAIN" && w.info == "TEXT_TACTICAL_WEATHER_OBJECTIVE_RAIN");
    CHECK(game::planet_weather_lines("", "  ").name.empty() && game::planet_weather_lines("", "  ").info.empty());
}

// #724 (droid log fill 0x9db60 [H]): min(#icons, #texts) legend rows, row i tinted by RGBs[3i..3i+2]; a component past the
// RGB list reads 255. The arguments are the values of Planet_Ability_Icon_Names, Planet_Ability_Text_IDs and
// Planet_Ability_RGBs as GAMECONSTANTS.XML writes them (comma and newline separated).
// ledger: verifies GameConstants.Planet_Ability_Icon_Names
// ledger: verifies GameConstants.Planet_Ability_Text_IDs
// ledger: verifies GameConstants.Planet_Ability_RGBs
void planet_ability_legend_test() {
    const std::vector<game::PlanetAbilityRow> r = game::planet_ability_legend(
        "\r\n  i_pa_a.tga,\n i_pa_b.tga,\n i_pa_c.tga", "TEXT_PA_A,\nTEXT_PA_B", "0, 255, 100,\n 10, 20");
    CHECK(r.size() == 2);
    CHECK(r[0].icon == "i_pa_a.tga" && r[0].text_id == "TEXT_PA_A" && (r[0].color == ui::Rgba8{0, 255, 100, 255}));
    CHECK(r[1].icon == "i_pa_b.tga" && r[1].text_id == "TEXT_PA_B" && (r[1].color == ui::Rgba8{10, 20, 255, 255}));
    CHECK(game::planet_ability_legend("", "TEXT_PA_A", "1 2 3").empty());
    CHECK(game::planet_ability_legend("a.tga", "T", "300 -4 x")[0].color == (ui::Rgba8{255, 0, 0, 255}));
}

// mcx4 t14 (legacy docs/re/MCX4_T14_RE_ANSWERS.md "Faction.Infantry_Icon_Name family"): the battle pending side icon without a
// hero is the faction's Infantry_Icon_Name (land) or Fighter_Icon_Name (space).
// ledger: verifies Faction.Infantry_Icon_Name
// ledger: verifies Faction.Fighter_Icon_Name
void commander_icon_test() {
    CHECK(game::commander_icon_tag(true) == "Infantry_Icon_Name" && game::commander_icon_tag(false) == "Fighter_Icon_Name");
    game::BattleForceSummary s;
    s.icon = "i_unit.tga";
    game::apply_commander_icon(s, "i_rebel_infantry.tga");
    CHECK(s.icon == "i_rebel_infantry.tga");
    s.icon = "i_hero.tga";
    s.hero = true;
    game::apply_commander_icon(s, "i_rebel_infantry.tga");
    CHECK(s.icon == "i_hero.tga");  // a hero portrait wins
    s.hero = false;
    game::apply_commander_icon(s, "");
    CHECK(s.icon == "i_hero.tga");  // no faction icon: unchanged
}

// mcx4 t14 (legacy docs/re/MCX4_T14_RE_ANSWERS.md "GameConstants.Corruption_Choice_Name family"): Corruption_Choice_Icon_Name,
// Corruption_Choice_Name, Corruption_Choice_Benefit and Corruption_Mission_Requirement_Icon_Name are lists indexed by
// corruption type.
// ledger: verifies GameConstants.Corruption_Choice_Icon_Name
// ledger: verifies GameConstants.Corruption_Choice_Name
// ledger: verifies GameConstants.Corruption_Choice_Benefit
// ledger: verifies GameConstants.Corruption_Mission_Requirement_Icon_Name
void corruption_choice_art_test() {
    const game::CorruptionChoiceArt a = game::CorruptionChoiceArt::from(
        "\r\n\t\ti_button_corruption_assassination_a.tga\r\n\t\ti_button_corruption_piracy_a.tga\r\n",
        " TEXT_CORRUPTION_ASSASSINATION, TEXT_CORRUPTION_PIRACY ", "TEXT_CORRUPTION_ASSASSINATION_BENEFIT", "");
    using A = game::CorruptionChoiceArt;
    CHECK(A::at(a.icon, 1) == "i_button_corruption_piracy_a.tga" && A::at(a.name, 0) == "TEXT_CORRUPTION_ASSASSINATION");
    CHECK(A::at(a.benefit, 0) == "TEXT_CORRUPTION_ASSASSINATION_BENEFIT" && A::at(a.benefit, 1).empty());
    CHECK(A::at(a.requirement_icon, 0).empty() && A::at(a.icon, -1).empty() && A::at(a.icon, 2).empty());
}

// #724 (galactic tooltip 0x2e0c20 for corrupt_button_icon_a/b/c [H]): the choice button's pop-up takes the requirement
// icon and the choice name of its type, and as its body the planet type's Corruption_1_Mission_Briefing /
// Corruption_2_Mission_Briefing / Corruption_3_Mission_Briefing text id (CorruptionChoiceDef::mission_briefing), else
// Corruption_Choice_Encyclopedia[type].
// ledger: verifies GameObjectType.Corruption_1_Mission_Briefing
// ledger: verifies GameObjectType.Corruption_2_Mission_Briefing
// ledger: verifies GameObjectType.Corruption_3_Mission_Briefing
// ledger: verifies GameConstants.Corruption_Choice_Encyclopedia
// #724 (0x2e0c20 g_corruption_icon / 0x2e2910 planet subtitle [H]): Corruption_Planet_Icon_Encyclopedia_Name and
// Corruption_Planet_Icon_Encyclopedia_Desc by corruption type.
// ledger: verifies GameConstants.Corruption_Planet_Icon_Encyclopedia_Name
// ledger: verifies GameConstants.Corruption_Planet_Icon_Encyclopedia_Desc
void corruption_icon_tip_test() {
    game::CorruptionChoiceArt a = game::CorruptionChoiceArt::from(
        "", "", "", "i_r0.tga i_r1.tga i_r2.tga i_r3.tga i_r4.tga i_r5.tga i_r6.tga i_r7.tga i_r8.tga i_button_saboteur.tga");
    a.planet_name = {"TEXT_CORRUPTION_ASSASSINATION", "TEXT_CORRUPTION_PIRACY"};
    a.planet_desc = {"TEXT_CORRUPTION_ASSASSINATION_DESC", "TEXT_CORRUPTION_PIRACY_DESC"};
    const game::CorruptionChoiceTip p = game::corruption_icon_tip(a, 1);
    CHECK(p.icon == "i_r1.tga" && p.title_id == "TEXT_CORRUPTION_PIRACY" && p.body_id == "TEXT_CORRUPTION_PIRACY_DESC");
    const game::CorruptionChoiceTip u = game::corruption_icon_tip(a, -1);
    CHECK(u.icon == "i_button_saboteur.tga" && u.title_id == "TEXT_CORRUPTION_ENCYCLOPEDIA_TITLE" && u.body_id.empty());
    CHECK(game::corrupted_planet_subtitle(a, 1) == "TEXT_CORRUPTION_PIRACY");
    CHECK(game::corrupted_planet_subtitle(a, 6) == "TEXT_ENCYCLOPEDIA_PLANET_CORRUPTED");
}

// #724 (0x2ed780 [H]): a requirements row - the Corruption_Encyclopedia_Money_Icon item with the cost (red above the
// credits), the mission and unit "have/need" items, the generic-planet item; complete only when all are met.
// ledger: verifies GameConstants.Corruption_Encyclopedia_Money_Icon
void corruption_req_row_test() {
    game::CorruptionChoiceArt a = game::CorruptionChoiceArt::from(
        "", "", "", "i_r0.tga i_r1.tga i_r2.tga i_r3.tga i_r4.tga i_r5.tga i_r6.tga i_r7.tga i_planet.tga i_sab.tga");
    a.enc_money = "i_encyclopedia_money.tga";
    game::CorruptionReqInput in;
    in.type = 3;
    in.cost = 1000;
    in.credits = 1500.0f;
    in.mission_type = 2;
    in.mission_have = 0;
    in.mission_need = 1;
    in.unit_icon = "i_bossk.tga";
    in.units_have = 3;
    in.units_need = 2;
    in.planets_need = 1;
    in.planets_have = 1;
    const ui::EncyclopediaEntry::ReqRow r = game::corruption_req_row(a, in);
    CHECK(r.icon == "i_r3.tga" && r.items.size() == 4 && !r.complete);
    if (r.items.size() == 4) {
        CHECK(r.items[0].icon == "i_encyclopedia_money.tga" && r.items[0].text == U"1000" && r.items[0].met && !r.items[0].tint_icon);
        CHECK(r.items[1].icon == "i_r2.tga" && r.items[1].text == U"0/1" && !r.items[1].met);
        CHECK(r.items[2].icon == "i_bossk.tga" && r.items[2].text == U"2/2" && r.items[2].met);
        CHECK(r.items[3].icon == "i_planet.tga" && r.items[3].text == U"1/1" && r.items[3].met);
    }
    in.mission_type = -1;
    in.unit_icon.clear();
    in.planets_need = 0;
    in.credits = 999.0f;
    const ui::EncyclopediaEntry::ReqRow m = game::corruption_req_row(a, in);
    CHECK(m.items.size() == 1 && !m.items[0].met && !m.complete);
    in.credits = 1000.0f;
    CHECK(game::corruption_req_row(a, in).complete);
}

void corruption_choice_tip_test() {
    game::CorruptionChoiceArt a = game::CorruptionChoiceArt::from("", "TEXT_CORRUPTION_ASSASSINATION TEXT_CORRUPTION_PIRACY", "",
                                                                  "i_req_a.tga, i_req_p.tga");
    a.encyclopedia = game::CorruptionChoiceArt::from("TEXT_CORRUPTION_ASSASSINATION_ENCYCLOPEDIA\n TEXT_CORRUPTION_PIRACY_ENCYCLOPEDIA", "",
                                                     "", "").icon;
    const game::CorruptionChoiceTip b = game::corruption_choice_tip(a, 1, "TEXT_CORRUPTION_AETENII_STORY_PIRACY");
    CHECK(b.icon == "i_req_p.tga" && b.title_id == "TEXT_CORRUPTION_PIRACY" && b.body_id == "TEXT_CORRUPTION_AETENII_STORY_PIRACY");
    const game::CorruptionChoiceTip e = game::corruption_choice_tip(a, 1, "");
    CHECK(e.body_id == "TEXT_CORRUPTION_PIRACY_ENCYCLOPEDIA" && e.title_id == "TEXT_CORRUPTION_PIRACY");
    const game::CorruptionChoiceTip n = game::corruption_choice_tip(a, 5, "");
    CHECK(n.icon.empty() && n.title_id.empty() && n.body_id.empty());
}

// mcx4 t14 (legacy docs/re/MCX4_T14_RE_ANSWERS.md): End_Control_Transition_Radar_Event on an owner change seen by a listener
// friendly to either side.
// ledger: verifies GameObjectType.End_Control_Transition_Radar_Event
// mcx4 t14 (legacy docs/re/MCX4_PRES_RE_ANSWERS_2.md Q1): "label 010.933" and "label 01:05".
void countdown_numbers_test() {
    CHECK(game::retreat_countdown_number(328.0f / 30.0f) == " 010.933");
    CHECK(game::retreat_countdown_number(0.0f) == " 000.000" && game::retreat_countdown_number(-1.0f) == " 000.000");
    CHECK(game::build_countdown_clock(64.5f) == " 01:05");   // r = 64, shown 65 s
    CHECK(game::build_countdown_clock(0.0f) == " 00:01" && game::build_countdown_clock(119.9f) == " 02:00");
}

void control_transition_ping_test() {
    static_assert(game::control_transition_ping(-1, 0, false, true) && game::control_transition_ping(0, 1, true, false));
    static_assert(!game::control_transition_ping(1, 2, false, false) && !game::control_transition_ping(0, 0, true, true));
}

void shows_hero_head_test() {
    static_assert(game::shows_hero_head(true, false) && game::shows_hero_head(false, true) && game::shows_hero_head(true, true));
    static_assert(!game::shows_hero_head(false, false));
}

void win_lose_banner_text_test() {  // legacy docs/re/MCX4_T14_RE_ANSWERS.md "GameConstants.Win_Lose_Message_Font"
    CHECK(game::win_lose_banner_text(true, false) == "TEXT_WIN_TACTICAL" && game::win_lose_banner_text(false, false) == "TEXT_LOSE_TACTICAL");
    CHECK(game::win_lose_banner_text(true, true) == "TEXT_WIN_CORRUPTION_MISSION");
    CHECK(game::win_lose_banner_text(false, true) == "TEXT_LOSE_CORRUPTION_MISSION");
}

// #725 (0x28bc10 [H]): START_MOVIE plays only with DISABLE_MOVIES off and GameConstants PlayModeSwitchMovies on.
// ledger: verifies GameConstants.PlayModeSwitchMovies
void start_movie_plays_test() {
    CHECK(game::start_movie_plays(false, true));
    CHECK(!game::start_movie_plays(true, true) && !game::start_movie_plays(false, false) && !game::start_movie_plays(true, false));
}

void encyclopedia_text_tag_test() {
    CHECK(game::encyclopedia_text_tag(true, true) == "MP_Encyclopedia_Text");
    CHECK(game::encyclopedia_text_tag(true, false) == "Encyclopedia_Text");
    CHECK(game::encyclopedia_text_tag(false, true) == "Encyclopedia_Text");
}

// #726 (0x2ec250 [H]): the Hero_Ability id is a description line after the Encyclopedia_Text ones; empty adds none.
// ledger: verifies GameObjectType.Hero_Ability
void encyclopedia_text_ids_test() {
    const std::vector<std::string> with = game::encyclopedia_text_ids("TEXT_A TEXT_B", " TEXT_HERO_ABILITY ");
    CHECK(with == std::vector<std::string>({"TEXT_A", "TEXT_B", "TEXT_HERO_ABILITY"}));  // Hero_Ability last
    CHECK(game::encyclopedia_text_ids("TEXT_A", "") == std::vector<std::string>({"TEXT_A"}));
    CHECK(game::encyclopedia_text_ids("", "TEXT_H") == std::vector<std::string>({"TEXT_H"}));
}

void galactic_build_listed_test() {
    for (const char* tag : {"Build_Tab_Land_Units", "Build_Tab_Space_Units", "Build_Tab_Special_Structures", "Build_Tab_Heroes",
                            "Build_Tab_Outpost", "Build_Tab_Space_Station"})
        CHECK(game::galactic_build_listed([tag](std::string_view t) { return t == tag; }));
    CHECK(!game::galactic_build_listed([](std::string_view) { return false; }));
}

void custom_tech_offset_test() {
    galactic::GalacticRules rules;
    rules.factions.resize(3);
    rules.factions[1].displayed_tech_level_adjustment = 1;
    rules.factions[2].displayed_tech_level_adjustment = -2;
    CHECK(game::custom_tech_offset(rules, 0) == 0 && game::custom_tech_offset(rules, 1) == -1 &&
          game::custom_tech_offset(rules, 2) == -1 && game::custom_tech_offset(rules, galactic::kNoIndex) == 0);
}

void linked_overlay_test() {
    using O = game::LinkedBattleOverlay;
    {  // Kessel UM01: P11 1 -> input block
        O o;
        o.begin(true, 0);
        CHECK(o.input_blocked() && o.input_held());
        for (uint32_t f = 1; f < 40; ++f) o.update(f, false);
        CHECK(o.input_blocked());  // nothing from the script yet
        o.script_controls();       // Lock_Controls(1)
        o.update(40, true);
        CHECK(!o.input_held() && o.input_blocked());
        o.update(41, false);  // Lock_Controls(0): the block follows the script
        CHECK(!o.input_blocked());
        o.update(42, true);  // a midtro locks again: P11 battles block again
        CHECK(o.input_blocked());
        o.reset();
        CHECK(!o.input_blocked() && !o.input_held());
    }
    {  // no script ever takes over: the hold ends kHandOverFrames after the start (battle started at frame 10)
        O o;
        o.begin(true, 10);
        o.update(10 + O::kHandOverFrames - 1, false);
        CHECK(o.input_held() && o.input_blocked());
        o.update(10 + O::kHandOverFrames, false);
        CHECK(!o.input_held() && !o.input_blocked());
    }
    {  // P11 0: nothing held; a script lock does not block a battle without P11
        O o;
        o.begin(false, 0);
        o.update(1, true);
        CHECK(!o.input_blocked() && !o.input_held());
    }
    std::printf("linked overlay: P11 block / hand-over checked\n");
}

// #998 (0x28f590 / 0x52d10 -> overlay update 0x44bc90 [H]): what a story-linked battle opens with.
void battle_start_overlay_test() {
    using game::BattleStartKind;
    using game::battle_start_overlay;
    auto same = [](const game::BattleStartOverlay& o, bool fade, bool box, bool block) {
        return o.fade == fade && o.letterbox == box && o.input_block == block;
    };
    // a new start: P10 -> Fade_On (black until the script fades in), P11 -> Letter_Box_On + the input block
    CHECK(same(battle_start_overlay(true, true, true, BattleStartKind::New), true, true, true));     // UM01 Kessel
    CHECK(same(battle_start_overlay(true, true, false, BattleStartKind::New), true, false, false));  // most story links
    CHECK(same(battle_start_overlay(true, false, true, BattleStartKind::New), false, true, true));
    CHECK(same(battle_start_overlay(true, false, false, BattleStartKind::New), false, false, false));
    // the [AutoSave] load re-applies GMM+0x34 (P10) to the fade, the bars and the block; P11 is not saved there
    CHECK(same(battle_start_overlay(true, true, false, BattleStartKind::AutoSaveLoad), true, true, true));
    CHECK(same(battle_start_overlay(true, false, true, BattleStartKind::AutoSaveLoad), false, false, false));
    // any other save: the overlay comes back with the game (#1014), nothing from the start flags
    CHECK(same(battle_start_overlay(true, true, true, BattleStartKind::SaveLoad), false, false, false));
    // not a story link: nothing
    for (const BattleStartKind k : {BattleStartKind::New, BattleStartKind::AutoSaveLoad, BattleStartKind::SaveLoad})
        CHECK(same(battle_start_overlay(false, true, true, k), false, false, false));
    std::printf("battle start overlay: P10 fade / P11 bars and block / [AutoSave] reload checked\n");
}

// Story dialog script parse (story_script.hpp): colours, waits, cues, movie, EXTRA_TEXT, chapters.
void story_script_test() {
    const char* kScript =
        "[CHAPTER 0]\r\n\r\nTITLE TEXT_T0\r\nMOVIE Mon_Mothma_Loop\r\n\r\nWAIT 500\r\nSFX Button_Press\r\nTEXTCOLOR 128 55 136 255\r\n"
        "TEXT TEXT_A\r\nTEXTCOLOR 255 255 255 176\r\nNEWLINE 1\r\nTEXT TEXT_B\r\nDIALOG MON_01\r\nWAIT 1000\r\nPAUSE 1\r\n"
        "NEWLINE 2\r\nEXTRA_TEXT\r\n\r\n[CHAPTER 1]\r\nTITLE TEXT_T1\r\nMOVIE_ONCE Empire_Symbol\r\nIMAGE i_pic.tga\r\nTEXT TEXT_C\r\n";
    game::StoryScript sc;
    CHECK(game::parse_story_script(kScript, 0, sc));
    CHECK(sc.title == "TEXT_T0" && sc.movie == "Mon_Mothma_Loop" && sc.movie_loop && sc.pauses == 1);
    CHECK(sc.lines.size() == 6);  // A, blank, B, blank x2, extra
    if (sc.lines.size() == 6) {
        CHECK(sc.lines[0].kind == game::StoryScriptLine::Kind::Text && sc.lines[0].text_id == "TEXT_A" && sc.lines[0].rgba[0] == 128 &&
              sc.lines[0].at == 0.5);
        CHECK(sc.lines[2].text_id == "TEXT_B" && sc.lines[2].rgba[3] == 176 && sc.lines[2].at == 0.5);
        CHECK(sc.lines[3].kind == game::StoryScriptLine::Kind::Blank && sc.lines[3].at == 1.5);
        CHECK(sc.lines[5].kind == game::StoryScriptLine::Kind::Extra);
    }
    CHECK(sc.cues.size() == 2 && sc.cues[0].kind == game::StoryScriptCue::Kind::Sfx && sc.cues[0].event == "Button_Press" &&
          sc.cues[1].kind == game::StoryScriptCue::Kind::Speech && sc.cues[1].at == 0.5);
    CHECK(game::parse_story_script(kScript, 1, sc));
    CHECK(sc.title == "TEXT_T1" && sc.movie == "Empire_Symbol" && !sc.movie_loop && sc.image == "i_pic.tga" && sc.lines.size() == 1 &&
          sc.lines[0].rgba[3] == 0);
    CHECK(!game::parse_story_script(kScript, 2, sc));
    // GALACTIC_DIALOGS §2.6: token stream (arguments across lines, ']' a delimiter), case-insensitive keywords, '#' the
    // only comment, the unused keywords recognised, TEXTCOLOR alpha 255 at the end of the file, an unknown keyword (also
    // in another chapter) or a ';' / '//' line rejects the file.
    const char* kStream =
        "text TEXT_X\n[chapter 3]tExT\n  TEXT_Y # comment TEXT ignored\nMusic m ANIM 2 CLEARTEXT LOADCINEMATIC c CLEARIMAGE HIDECINEMATIC 1\n"
        "STOPMOVIE WAIT_SPEECH wait\n250 newline 2 TEXT TEXT_Z TEXTCOLOR 1 2 3";
    CHECK(game::parse_story_script(kStream, 3, sc));
    CHECK(sc.lines.size() == 4 && sc.lines[0].text_id == "TEXT_Y" && sc.lines[0].at == 0.0);
    if (sc.lines.size() == 4) CHECK(sc.lines[1].kind == game::StoryScriptLine::Kind::Blank && sc.lines[3].text_id == "TEXT_Z" && sc.lines[3].at == 0.25);
    CHECK(game::parse_story_script("[CHAPTER 0] TEXTCOLOR 9 2 3\n", 0, sc));  // alpha 255 at the end of the file
    // Mid-file the 4th integer is the next token whatever it is (atoi("TEXT") = 0), so "T" is then an unknown keyword.
    CHECK(!game::parse_story_script("[CHAPTER 0] TEXTCOLOR 1 2 3 TEXT T", 0, sc));
    CHECK(!game::parse_story_script("[CHAPTER 0]\nTEXT T\n[CHAPTER 1]\nTEXTCOLOR255 255 255 176\n", 0, sc) && sc.lines.empty());
    CHECK(!game::parse_story_script("[CHAPTER 0]\n; note\nTEXT T\n", 0, sc));
    CHECK(!game::parse_story_script("[CHAPTER 0]\n// note\nTEXT T\n", 0, sc));
    std::printf("story script: chapters 0 / 1 parsed, chapter 2 missing, token stream / keyword rules ok\n");
}

// q6 t14 (GALACTIC_DIALOGS §2.8): the dialog script cache (exact names, rejected files not cached) and the summary fill
// (rows = the tab's records, label = the chapter's first TEXT, colour / dim, selection, EXTRA_TEXT lines as stored).
// mcx4 t14 (legacy docs/re/MCX4_T14_RE_ANSWERS.md "Campaign.Show_Completed_Tab"): False hides the Completed tab.
// ledger: verifies Campaign.Show_Completed_Tab
void completed_tab_shown_test() {
    CHECK(!game::completed_tab_shown("False", true) && !game::completed_tab_shown(" no ", true));  // Show_Completed_Tab False
    CHECK(game::completed_tab_shown("True", true) && game::completed_tab_shown("yes", true));
    CHECK(game::completed_tab_shown("", true) && game::completed_tab_shown("False", false));  // [port] defaults
}

void holocron_summary_test() {
    struct Files final : FileProvider {
        std::map<std::string, std::string> f;
        bool read(std::string_view path, std::vector<uint8_t>& out) const override {
            out.clear();
            const auto it = f.find(normalize_path(path));
            if (it == f.end()) return false;
            out.assign(it->second.begin(), it->second.end());
            return true;
        }
        bool exists(std::string_view path) const override { return f.count(normalize_path(path)) != 0; }
        std::string origin(std::string_view path) const override { return exists(path) ? "mem" : ""; }
    } files;
    files.f[normalize_path("Data\\Scripts\\Story\\Dlg.txt")] =
        "[CHAPTER 0]\nTITLE TEXT_T0\nTEXTCOLOR 200 100 50 176\nTEXT TEXT_FIRST\nTEXT TEXT_SECOND\nNEWLINE 1\nEXTRA_TEXT\n"
        "[CHAPTER 1]\nTITLE TEXT_T1\nTEXT TEXT_C1\n[CHAPTER 2]\nNEWLINE 1\n";
    files.f[normalize_path("Data\\Scripts\\Story\\Bad.txt")] = "[CHAPTER 0]\nTEXT T\nBOGUS 1\n";
    game::StoryDialogCache cache;
    CHECK(cache.load(files, "Dlg") && !cache.load(files, "Dlg") && cache.cached("Dlg"));  // cached by name: loaded once
    CHECK(cache.load(files, "DLG") && cache.size() == 2);   // the key is the exact name (the file system is not)
    CHECK(!cache.load(files, "Bad") && !cache.cached("Bad") && !cache.load(files, "Missing") && cache.size() == 2);
    CHECK(!game::story_script_valid("[CHAPTER 0]\nTEXT T\nBOGUS 1\n") && game::story_script_valid("[CHAPTER 0] TEXT T"));
    std::vector<game::HolocronRecord> recs(4);
    recs[0] = {4, "Dlg", "", "Dlg_1", 1, false, false, {}};
    recs[1] = {3, "Dlg", "Kuat", "Dlg_0", 0, false, true, {"Extra A", "Extra B"}};
    recs[2] = {2, "Dlg", "", "Done", 0, true, false, {}};
    recs[3] = {1, "Missing", "", "Lost_Tag", 0, false, false, {}};
    game::HolocronSummaryFill f = game::fill_holocron_summary(cache, recs, false, 3);
    CHECK(f.rows.size() == 3 && f.has_completed && f.selected == 1);  // the Active tab: records 0, 1, 3 (newest first)
    CHECK(f.rows[0].text_id == "TEXT_C1" && f.rows[0].rgba[0] == 128 && f.rows[0].rgba[2] == 255);  // no TEXTCOLOR: default
    CHECK(f.rows[1].text_id == "TEXT_FIRST" && f.rows[1].rgba[0] == 132 && f.rows[1].rgba[1] == 66 && f.rows[1].rgba[2] == 33 &&
          f.rows[1].rgba[3] == 176);  // read: x 0.66
    CHECK(f.rows[2].text_id.empty() && f.rows[2].record == 3);  // the script is not loaded: no label
    CHECK(f.title_id == "TEXT_T0" && f.recap.size() == 5 && f.recap[0].text == "TEXT_FIRST" && f.recap[1].text == "TEXT_SECOND" &&
          f.recap[2].kind == game::StoryScriptLine::Kind::Blank && f.recap[3].kind == game::StoryScriptLine::Kind::Extra &&
          f.recap[3].text == "Extra A" && f.recap[4].text == "Extra B" && f.recap[4].rgba[0] == 200);
    f = game::fill_holocron_summary(cache, recs, true, 99);  // the Completed tab, unknown id: row 0
    CHECK(f.rows.size() == 1 && f.rows[0].record == 2 && f.selected == 0 && f.rows[0].rgba[0] == 132 && f.recap.size() == 3 &&
          f.recap[2].kind == game::StoryScriptLine::Kind::Blank);  // no Add_Dialog_Text lines: EXTRA_TEXT adds nothing
    recs[2].completed = false;
    CHECK(!game::fill_holocron_summary(cache, recs, false, 0).has_completed && game::fill_holocron_summary(cache, {}, false, 0).selected == -1);
    CHECK(game::story_var_printf(U"Go to %s now, 100%% (%s, %d)", U"Kuat") == U"Go to Kuat now, 100% (, %d)");
    CHECK(game::story_var_printf(U"%ls!", U"X") == U"X!" && game::story_var_printf(U"no args", U"X") == U"no args");
    std::printf("holocron summary: cache by exact name, rows / colours / recap ok\n");
}

const game::GameData* require_shared_foc(const char* label) {
    std::string err;
    const game::GameData* data = alamo::test::shared_foc_data(&err);
    if (!data) {
        if (err.empty()) {
            std::printf("%s: ALAMO_FOC_DATA not set: skipped\n", label);
        } else {
            std::printf("%s: load failed: %s\n", label, err.c_str());
            CHECK(false);
        }
    }
    return data;
}

// GALACTIC_DIALOGS §2.6 on real data (ALAMO_FOC_DATA, else skipped): every shipped Data\Scripts\Story\*.txt parses
// (some chapter 0..99 present) except DIALOG_TUTORIAL_07, whose "TEXTCOLOR255" typo rejects it as in the original.
void story_scripts_real_test() {
    const game::GameData* data_ptr = require_shared_foc("story scripts (real data)");
    if (!data_ptr) return;
    if (!data_ptr->vfs) {
        std::printf("story scripts (real data): load failed: no VFS\n");
        CHECK(false);
        return;
    }
    const game::GameData& data = *data_ptr;
    size_t ok = 0;
    std::vector<std::string> rejected;
    const std::vector<std::string> files = data.vfs->list("Data\\Scripts\\Story\\*.txt");
    for (const std::string& f : files) {
        std::vector<uint8_t> bytes;
        bool loaded = false;
        if (data.files->read(f, bytes)) {
            const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
            game::StoryScript sc;
            for (int32_t c = 0; c < 100 && !loaded; ++c) loaded = game::parse_story_script(text, c, sc);
        }
        if (loaded) ++ok;
        else rejected.push_back(f);
    }
    CHECK(files.size() >= 90);
    CHECK(rejected.size() == 1 && rejected[0].find("DIALOG_TUTORIAL_07.TXT") != std::string::npos);
    for (const std::string& f : rejected) std::printf("story scripts (real data): rejected %s\n", f.c_str());
    std::printf("story scripts (real data): %zu / %zu load\n", ok, files.size());
}

// The live run's setup again (its direct GalacticSim operations come before the recorded commands).
using RunSetup = void (*)(game::GameSession&);
void special_setup_run(game::GameSession& s) { special_setup(s); }
void neutralize_setup_run(game::GameSession& s) { neutralize_setup(s); }

// #455: a fleet dropped on its own planet's g_special_ability row activates by the fleet's id (App::activate_special_fleet):
// the sim's fleet path finds the member with the accepting ability (the hunter) and opens its dialog.
void fleet_activation_check(const game::GameData& data, const game::SessionSpec& spec) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::GameSession s(data, js, spec);
    CHECK(s.start());
    if (!s.started()) return;
    const NeutralizeIds ids = neutralize_setup(s);
    sim::GalacticMode* gm = s.host().galactic_mode();
    const galactic::GalacticSim* gs = gm ? gm->sim() : nullptr;
    if (!gs || !ids.hunter) return;
    uint32_t fleet_id = 0;
    for (const galactic::FleetState& fl : gs->fleets())
        for (const objects::ObjectHandle m : fl.contents)
            if (fl.alive && gs->store().alive(m) && static_cast<uint32_t>(gs->store().id(m)) == ids.hunter)
                fleet_id = static_cast<uint32_t>(gs->store().id(fl.object));
    CHECK(fleet_id != 0 && game::fleet_by_id(*gs, fleet_id) != nullptr && game::fleet_by_id(*gs, ids.hunter) == nullptr);
    CHECK(s.activate_special(fleet_id, ids.planet));
    for (int i = 0; i < 2; ++i) s.tick();
    const game::SpecialDialog* d = s.special_dialog();
    CHECK(d && d->kind == galactic::kSpecialNeutralize && d->hero_id == ids.hunter);
}

void replay_run(const game::GameData& data, const game::SessionSpec& spec, const commands::CommandRecording& rec, uint64_t ticks,
                int32_t workers, RunResult& out, RunSetup setup = nullptr, bool home_base = false) {
    jobs::JobSystem js(jobs::JobSystemConfig{workers});
    game::GameSession s(data, js, spec);
    std::vector<std::string> diag;
    CHECK(s.start(&diag, &rec, nullptr));
    if (setup) setup(s);
    if (home_base) home_base_setup(s);
    for (uint64_t i = 0; i < ticks; ++i) s.tick();
    out.crc = s.host().crc_log();
    out.ticks = ticks;
}

#ifdef ALAMO_GAME_HAVE_CONTROLS
// #1180 (docs/camera-rework-proposal-v2.md "Rollout and acceptance"): the live run's command stream replayed with a
// tactical camera driven beside the session, once under Current Controls and once under Tactical 360 with LMB + RMB chord
// orbit on. Each battle tick routes a scripted gesture cycle (chord orbit drag, MMB grab-pan, wheel zoom in and out,
// follow of a human unit read from the session) through the InputRouter into the camera. Identical commands give
// per-tick CRCs equal to the live run's in both modes: the camera reads the session and nothing of it reaches the sim
// (tools/lint/check_simulation_paths.py keeps camera types out of the simulation code).
struct CameraModeRun {
    CrcLog crc;
    uint64_t battle_frames = 0;
    bool orbited = false;  // the chord drag yawed the camera
    bool panned = false;   // the grab-pan moved the look-at
};

void camera_mode_replay_run(const game::GameData& data, const game::SessionSpec& spec, const commands::CommandRecording& rec,
                            uint64_t ticks, ui::TacticalCameraMode mode, CameraModeRun& out) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::GameSession s(data, js, spec);
    std::vector<std::string> diag;
    CHECK(s.start(&diag, &rec, nullptr));
    home_base_setup(s);
    ui::CameraTuning tune;
    tune.mode = mode;
    tune.chord_orbit = true;
    ui::TacticalCameraController cam(ui::space_mode_defaults(), ui::UiConstants{}.tactical, tune);
    cam.set_bounds({-5000, -5000, 5000, 5000});
    const ui::Bindings keys;
    ui::InputRouter router;
    ui::InputState in;
    ui::RoutedInput routed;
    ui::RouteHooks hooks;
    hooks.chord_orbit_enabled = mode == ui::TacticalCameraMode::Tactical360;
    hooks.hud_hit = [](int32_t, int32_t) { return -1; };
    ui::InputFrame f;
    f.width = 1280;
    f.height = 720;
    f.mouse_x = 640;
    f.mouse_y = 360;
    f.mouse_inside = true;
    const auto bit = [](ui::Button b) { return ui::button_bit(b); };
    for (uint64_t i = 0; i < ticks; ++i) {
        s.tick();
        const sim::TacticalBattle* b = s.battle();
        const sim::TacticalMode* tm = s.host().modes().top_tactical();
        if (!b || !tm) continue;
        const uint64_t k = out.battle_frames++ % 120;
        f.time += 1.0 / 30.0;
        f.dt = 1.0f / 30.0f;
        f.buttons_pressed = f.buttons_released = f.buttons_cancelled = 0;
        f.wheel = 0.0f;
        f.raw_dx = f.raw_dy = 0;
        f.has_raw_delta = false;
        const float yaw0 = cam.yaw_deg();
        const auto look0 = cam.look_at();
        if (k == 0) {  // LMB + RMB: the chord (Tactical 360) or nothing on open ground (Current Controls)
            f.buttons_down |= bit(ui::Button::Left) | bit(ui::Button::Right);
            f.buttons_pressed |= bit(ui::Button::Left) | bit(ui::Button::Right);
        } else if (k < 30) {
            f.raw_dx = 6;
            f.raw_dy = -2;
            f.has_raw_delta = true;
        } else if (k == 30) {
            f.buttons_down = 0;
            f.buttons_released |= bit(ui::Button::Left) | bit(ui::Button::Right);
        } else if (k == 40) {  // MMB grab-pan (Tactical 360) / MMB drag (Current Controls)
            f.mouse_x = 600;
            f.mouse_y = 300;
            f.buttons_down |= bit(ui::Button::Middle);
            f.buttons_pressed |= bit(ui::Button::Middle);
        } else if (k < 70 && k > 40) {
            f.mouse_x += 4;
            f.mouse_y += 2;
        } else if (k == 70) {
            f.buttons_down = 0;
            f.buttons_released |= bit(ui::Button::Middle);
            f.mouse_x = 640;
            f.mouse_y = 360;
        } else if (k == 80 || k == 90) {
            f.wheel = k == 80 ? 1.0f : -1.0f;
        } else if (k == 100) {  // follow a human unit, read from the session
            const objects::ObjectStore& st = tm->primary();
            for (const objects::ObjectId id : b->movement().unit_ids()) {
                const objects::ObjectHandle h = st.find(id);
                if (!st.alive(h) || st.owner(h) != s.local_player()) continue;
                const auto p = st.position(h);
                cam.start_follow({p.x, p.y, p.z});
                break;
            }
        }
        router.route(f, hooks, routed);
        in.update(routed.world);
        cam.update(in, keys, f.dt);
        if (k > 0 && k < 30 && std::fabs(cam.yaw_deg() - yaw0) > 1e-3f) out.orbited = true;
        if (k > 40 && k < 70 && (cam.look_at().x != look0.x || cam.look_at().y != look0.y)) out.panned = true;
    }
    out.crc = s.host().crc_log();
}

void camera_mode_crc_test(const game::GameData& data, const game::SessionSpec& spec, const commands::CommandRecording& rec,
                          const RunResult& live) {
    CameraModeRun current, t360;
    camera_mode_replay_run(data, spec, rec, live.ticks, ui::TacticalCameraMode::CurrentControls, current);
    camera_mode_replay_run(data, spec, rec, live.ticks, ui::TacticalCameraMode::Tactical360, t360);
    const CrcDivergence dc = first_divergence(live.crc, current.crc);
    const CrcDivergence dt = first_divergence(current.crc, t360.crc);
    std::printf("camera modes (#1180): %" PRIu64 " battle frames; Current Controls vs live: %s; Tactical 360 + chord vs Current "
                "Controls: %s (orbited %d, panned %d)\n",
                t360.battle_frames, dc.message.c_str(), dt.message.c_str(), t360.orbited ? 1 : 0, t360.panned ? 1 : 0);
    CHECK(current.battle_frames > 120 && t360.battle_frames == current.battle_frames);
    CHECK(t360.orbited && t360.panned);  // the gestures moved the Tactical 360 camera
    CHECK(!dc.diverged && current.crc.records.size() == live.crc.records.size());
    CHECK(!dt.diverged && t360.crc.records.size() == current.crc.records.size());
}
#endif

// --- OI host ---
// Cinematic rate lock: the same session run twice, the second with the lock forced on for host frames [50, 80) (the
// after-T9 hook reads the source inside the tick): the ordered per-system CRCs are identical, the parity CRC differs on
// exactly the locked ticks (no XOR, legacy docs/re/COMMANDS.md §7.1 step 6), the pacing is pinned to 30 ticks/s under the lock even in
// fast mode, and fast mode itself is wall-clock only.
void rate_lock_test(const game::GameData& data, const game::SessionSpec& spec) {
    constexpr uint64_t kTicks = 120, kFrom = 50, kTo = 80;
    auto run = [&](bool lock, CrcLog& out, bool& pacing_ok) {
        jobs::JobSystem js(jobs::JobSystemConfig{2});
        game::GameSession s(data, js, spec);
        CHECK(s.start());
        if (!s.started()) return;
        sim::SimHost* h = &s.host();
        if (lock) s.set_rate_lock_source([h] { return h->frame() >= kFrom && h->frame() < kTo; });
        s.set_fast_forward(true);
        pacing_ok = s.fast_forward() && s.host().pacing().rate() == sim::kFastModeRate;
        for (uint64_t i = 0; i < kTicks; ++i) {
            if (s.battle_choice_pending()) (void)s.choose_battle(galactic::BattleChoice::Fight);
            s.tick();
            const bool locked = lock && s.host().frame() >= kFrom && s.host().frame() < kTo;
            if (s.cinematic_rate_lock() != locked) pacing_ok = false;
            if (s.fast_forward_active() == locked) pacing_ok = false;
            if (s.host().pacing().rate() != (locked ? sim::kCinematicRate : sim::kFastModeRate)) pacing_ok = false;
        }
        if (lock) CHECK(s.rate_lock_ticks() == kTo - kFrom);
        s.set_fast_forward(false);
        pacing_ok = pacing_ok && !s.fast_forward() && s.host().pacing().rate() == sim::kSpeedTable[sim::kDefaultSpeedIndex];
        out = s.host().crc_log();
    };
    CrcLog plain, locked;
    bool p0 = false, p1 = false;
    run(false, plain, p0);
    run(true, locked, p1);
    CHECK(p0 && p1);
    CHECK(plain.records.size() == locked.records.size() && plain.records.size() > kTo);
    size_t parity_diff = 0, combined_diff = 0;
    bool outside_same = true;
    for (size_t i = 0; i < plain.records.size() && i < locked.records.size(); ++i) {
        const CrcRecord& a = plain.records[i];
        const CrcRecord& b = locked.records[i];
        combined_diff += a.combined != b.combined || a.systems != b.systems ? 1u : 0u;
        const bool in = a.tick >= kFrom && a.tick < kTo;
        if (a.parity != b.parity) ++parity_diff;
        if (!in && a.parity != b.parity) outside_same = false;
    }
    std::printf("rate lock: %zu records, parity differs on %zu (locked %" PRIu64 "), ordered CRCs differ on %zu\n", plain.records.size(),
                parity_diff, kTo - kFrom, combined_diff);
    CHECK(combined_diff == 0 && parity_diff == kTo - kFrom && outside_same);
}

// OI host: the attract demo's DEMO_CONTROLLER (its Lua_Script through the object-script host) on a map that
// places one. Factions
// in order Empire 0, Rebel 1, Neutral 2, Underworld 3 (= map owners = players); the controller and three zones of each type
// owned by Neutral, two Empire frigates, two Rebel corvettes, one Underworld frigate. Once the battle runs: the three
// players' grids are Reveal_All, every unit got its Attack_Move (none excluded, three zones each: no early stop) and moved
// towards one of its side's zones; a 0-worker run matches a 2-worker one. Without the controller nothing happens.
void attract_demo_script_test(const game::GameData& data, const game::SessionSpec& base) {
    const auto& names = data.types.raw().types().name_crc;
    auto crc = [&](const char* type) {
        const objects::TypeIndex t = data.types.raw().find(type);
        CHECK(t != objects::kNone);
        return t == objects::kNone ? 0u : names[t];
    };
    auto place = [&](terrain::MapData& m, const char* type, uint32_t owner, float x, float y) {
        terrain::ObjectPlacement pl;
        pl.object_id = static_cast<uint32_t>(m.objects.size() + 1);
        pl.type_crc = crc(type);
        pl.owner = owner;
        pl.position[0] = x;
        pl.position[1] = y;
        m.objects.push_back(pl);
    };
    auto map = std::make_shared<terrain::MapData>(*space_map());
    place(*map, "DEMO_CONTROLLER", 2, 0.0f, 0.0f);
    for (int i = 0; i < 3; ++i) {
        const float d = 400.0f * static_cast<float>(i);
        place(*map, "Story_Trigger_Zone_02", 2, -2000.0f, -1000.0f + d);  // Empire's
        place(*map, "Story_Trigger_Zone_00", 2, 2000.0f, -1000.0f + d);   // Rebel's
        place(*map, "Story_Trigger_Zone_01", 2, -1000.0f + d, 2000.0f);   // Underworld's
    }
    place(*map, "GS_Frigate", 0, 0.0f, -2500.0f);
    place(*map, "GS_Frigate", 0, 300.0f, -2500.0f);
    place(*map, "GS_Corvette", 1, -2500.0f, 0.0f);
    place(*map, "GS_Corvette", 1, -2500.0f, 300.0f);
    place(*map, "GS_Frigate", 3, 2500.0f, 0.0f);
    game::SessionSpec spec = base;
    spec.attract = true;
    spec.ask_battle_choice = false;
    spec.skirmish_map_data = map;
    auto run = [&](int32_t workers, CrcLog& out) {
        jobs::JobSystem js(jobs::JobSystemConfig{workers});
        game::GameSession s(data, js, spec);
        std::vector<std::string> diag;
        CHECK(s.start(&diag));
        for (const std::string& d : diag) std::printf("  attract script diag: %s\n", d.c_str());
        if (!s.started()) return;
        const sim::ObjectScriptHost* scripts = s.host().object_scripts();
        CHECK(scripts != nullptr);  // on in the attract demo
        if (!scripts) return;
        const auto revealed = [&s] {
            const sim::TacticalBattle* b = s.battle();
            const tactical::fog::FogOfWar* fog = b ? b->fog() : nullptr;
            for (const int32_t p : {0, 1, 3})
                if (!fog || !fog->grid(p) || !fog->grid(p)->reveal_all_active()) return false;
            return true;
        };
        uint64_t t = 0;
        while (t < 600 && !revealed()) {
            s.tick();
            ++t;
        }
        CHECK(revealed());  // the controller's FogOfWar.Reveal_All for the three players
        CHECK(scripts->stats().attached == 1 && scripts->stats().pumps >= 1 && scripts->error_total() == 0);
        // the map-placed controller attached (Base_Definitions ran) with the battle's object bridge bound.
        CHECK(scripts->stats().attached_no_bridge == 0);
        for (const std::string& m : scripts->messages()) std::printf("  attract script: %s\n", m.c_str());
        const sim::TacticalBattle* b = s.battle();
        CHECK(b != nullptr);
        if (!b) return;
        CHECK(!s.view_draws_fog());  // the cinematic camera hides the FOW render even once the controller revealed the map
        // Each unit heads for its side's zone column / row: 200 ticks later every one has moved towards it.
        std::vector<std::pair<objects::ObjectId, Vec3>> start;
        const objects::ObjectStore& st = s.host().modes().top_tactical()->primary();
        for (const objects::ObjectHandle h : st.objects_newest_first())
            if (st.active(h) && st.owner(h) != 2 && st.owner(h) >= 0) start.emplace_back(st.id(h), st.position(h));
        for (int i = 0; i < 200 && s.in_battle(); ++i) s.tick();
        uint32_t closer = 0;
        for (const auto& [id, p0] : start) {
            const objects::ObjectHandle h = st.find(id);
            if (!st.alive(h)) continue;
            const Vec3 p1 = st.position(h);
            const int32_t o = st.owner(h);
            const float before = o == 0 ? p0.x : o == 1 ? -p0.x : -p0.y, after = o == 0 ? p1.x : o == 1 ? -p1.x : -p1.y;
            if (after < before - 50.0f) ++closer;
        }
        std::printf("attract script (%d workers): controller ran at tick %" PRIu64 ", %u of %zu units closer to their zones\n",
                    workers, t, closer, start.size());
        CHECK(closer > 0);
        out = s.host().crc_log();
    };
    CrcLog a, b;
    run(2, a);
    run(0, b);
    const CrcDivergence d = first_divergence(a, b);
    std::printf("attract script replay (0 vs 2 workers): %s\n", d.message.c_str());
    CHECK(!d.diverged && a.records.size() == b.records.size());
}

// The attract demo session: a space skirmish with no human (both sides AI controlled), player 0's fleet hop done at setup
// (no command), the AI-vs-AI battle fought, nothing recorded; a fresh session replays it bit-identically.
void attract_session_test(const game::GameData& data, const game::SessionSpec& base) {
    game::SessionSpec spec = base;
    spec.attract = true;
    spec.ask_battle_choice = false;
    auto run = [&](int32_t workers, CrcLog& out, uint64_t& fought, size_t& recorded) {
        jobs::JobSystem js(jobs::JobSystemConfig{workers});
        game::GameSession s(data, js, spec);
        commands::CommandRecording rec;
        std::vector<std::string> diag;
        CHECK(s.start(&diag, nullptr, &rec));
        for (const std::string& d : diag) std::printf("  attract diag: %s\n", d.c_str());
        if (!s.started()) return;
        if (const galactic::GalacticSim* g = s.galaxy())
            for (const galactic::PlayerState& p : g->players()) CHECK(!p.human);
        uint64_t t = 0;
        while (t < 6000 && !s.skirmish_over()) {
            CHECK(!s.battle_choice_pending());
            s.tick();
            ++t;
        }
        CHECK(s.skirmish_over());
        // No DEMO_CONTROLLER (the only scripted type of the test data) on this map: nothing attaches.
        CHECK(s.host().object_scripts() && s.host().object_scripts()->stats().attached == 0);
        // Traced rule (legacy docs/re/MAIN_MENU_BACKGROUND.md §4a): the demo view never draws fog (cinematic camera clears the FOW render
        // option), yet the demo's sim keeps its fog grids for the AI and targeting (presentation only).
        CHECK(!s.view_draws_fog());
        fought = s.battles() ? s.battles()->battles_fought() : 0;
        recorded = 0;
        for (const auto& b : rec.batches) recorded += b.commands.size();
        out = s.host().crc_log();
        std::printf("attract (%d workers): %" PRIu64 " ticks, %" PRIu64 " battle(s) fought, %zu commands recorded\n", workers, t, fought, recorded);
    };
    CrcLog a, b;
    uint64_t fa = 0, fb = 0;
    size_t ra = 0, rb = 0;
    run(2, a, fa, ra);
    run(0, b, fb, rb);
    CHECK(fa == 1 && fb == 1 && ra == 0 && rb == 0);
    const CrcDivergence d = first_divergence(a, b);
    std::printf("attract replay (0 vs 2 workers): %s\n", d.message.c_str());
    CHECK(!d.diverged && a.records.size() == b.records.size());
    {
        jobs::JobSystem js(jobs::JobSystemConfig{0});
        // #1534: an authored land demo must open as a land battle without a human fleet or skirmish markers.
        auto ground = std::make_shared<terrain::MapData>(*base.skirmish_map_data);
        ground->space.present = false;
        ground->terrain.present = true;
        spec.skirmish_map = "GS_LAND";
        spec.skirmish_map_data = ground;
        game::GameSession land(data, js, spec);
        std::vector<std::string> diag;
        CHECK(land.start(&diag));
        for (const auto& msg : diag) std::printf("land demo: %s\n", msg.c_str());
        if (land.started()) {
            land.tick();
            CHECK(land.battle() && !land.battle()->is_space());
            CHECK(!land.view_draws_fog());
        }
    }
    {
        jobs::JobSystem js(jobs::JobSystemConfig{0});
        game::GameSession normal(data, js, base);  // a real game (not the demo) draws the fog
        CHECK(!base.attract && normal.view_draws_fog());
    }
}

// EaW .rec attract entries: only the map path is read from the recording header ([port] scan); a synthetic buffer, then
// the real GameData\Recordings\Front_end_demo_attract.rec when ALAMO_EAW_DATA is set.
void attract_rec_test() {
    std::vector<uint8_t> buf = {0x52, 0x45, 0x43, 0x00, 0x01, 0x02, 0xff, 0x00};  // binary noise first
    const std::string decoy = "Data\\Art\\Maps\\Not_This.ted";                  // no ".\" prefix: skipped
    buf.insert(buf.end(), decoy.begin(), decoy.end());
    buf.push_back(0);
    const std::string path = ".\\Data\\Art\\Maps\\Front_end_demo_attract.TED";
    buf.insert(buf.end(), {0x3c, 0x00, 0x00, 0x00, 0x64, 0x2b});  // printable header bytes right before the path (as EaW's)
    buf.insert(buf.end(), path.begin(), path.end());
    buf.push_back(0);
    buf.insert(buf.end(), {0x10, 0x20, 0x00});
    CHECK(game::attract_rec_map(buf) == "Front_end_demo_attract");
    CHECK(game::is_attract_recording("Front_end_demo_attract.rec") && game::is_attract_recording("X.REC") &&
          !game::is_attract_recording("Demo_Attract_Kamino"));
    std::vector<uint8_t> none(buf.begin(), buf.begin() + 8);
    CHECK(game::attract_rec_map(none).empty());
    std::vector<uint8_t> late(9000, 0x01);  // the string past the scanned 8 KB is not found
    late.insert(late.end(), path.begin(), path.end());
    late.push_back(0);
    CHECK(game::attract_rec_map(late).empty());
}

void attract_rec_real_test() {
    const std::string eaw = alamo::test::eaw_data_root();
    if (eaw.empty()) {
        std::printf("attract .rec: ALAMO_EAW_DATA not set: real recording skipped\n");
        return;
    }
    std::ifstream f(eaw + "\\Recordings\\Front_end_demo_attract.rec", std::ios::binary);
    if (!f) {
        std::printf("attract .rec: Front_end_demo_attract.rec not found under ALAMO_EAW_DATA: skipped\n");
        return;
    }
    const std::vector<uint8_t> rec((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    const std::string m = game::attract_rec_map(rec);
    CHECK(m == "Front_end_demo_attract");
    std::printf("attract .rec: EaW Front_end_demo_attract.rec (%zu bytes) -> map %s\n", rec.size(), m.c_str());
}

// Playtest 3 t14: the demo camera's yaw (attract_mode.hpp demo_shot_yaw_deg), pure part. The first stand-in spun the camera
// at 4 degrees per second, so every hull was seen nose-on or tail-on (view within 30 degrees of its facing) for a third of
// the time, in stretches of 15 s; the side-view camera keeps the view near broadside.
void attract_camera_pure_test() {
    {  // mcx4 (legacy docs/re/MCX4_T11_T12_RE_ANSWERS.md §C2): GameConstants Saliency_Size, Saliency_Power, Saliency_X,
       // Saliency_Y, Saliency_Health, Saliency_Targets and Saliency_Speed weight the min-max normalised features; the
       // highest score is the interesting object.
        // ledger: verifies GameConstants.Saliency_Size
        // ledger: verifies GameConstants.Saliency_Power
        // ledger: verifies GameConstants.Saliency_X
        // ledger: verifies GameConstants.Saliency_Y
        // ledger: verifies GameConstants.Saliency_Health
        // ledger: verifies GameConstants.Saliency_Targets
        // ledger: verifies GameConstants.Saliency_Speed
        const game::SaliencyWeights w;  // FoC: 1, 1, 0.5, 0.5, 1, 1.5, 1
        CHECK(w.targets == 1.5f && w.x == 0.5f && w.y == 0.5f && w.size == 1.0f);
        game::SaliencyTargets demo(game::SaliencyTargets::SelfTargets::Exclude);
        game::SaliencyTargets cinematic(game::SaliencyTargets::SelfTargets::Count);
        struct Subject {
            int32_t id;
            struct { float x, y; } position;
            float health;
        };
        const Subject subject{10, {8, 9}, 0.5f};
        const Subject filtered{11, {}, 1}, other{12, {}, 1};
        const std::vector<const Subject*> sources{&other, &filtered, &subject};
        const auto target_of = [](int32_t) { return 10; };
        const auto shots = cinematic.candidates(sources, target_of, [](const Subject& o) { return o.id != 11; });
        CHECK((shots == std::vector<const Subject*>{&other, &subject}));
        CHECK((demo.demo_candidates(sources, target_of, 12) == std::vector<const Subject*>{&filtered, &subject}));
        CHECK(demo.count(10) == 2 && cinematic.count(10) == 3 && cinematic.count(12) == 0);
        const auto shot = cinematic.features(subject, 25, 12, 3);
        CHECK(shot.size == 25 && shot.power == 12 && shot.x == 8 && shot.y == 9 &&
              shot.health == 0.5f && shot.targets == 3 && shot.speed == 3);
        const auto previous = demo.features(subject, 16, 12, 3);
        CHECK(previous.targets == 2 && previous.size == 16);
        const std::vector<const Subject*> alone{&subject};
        CHECK(demo.demo_candidates(alone, target_of, 10) == alone && demo.count(10) == 0);
        const game::SaliencyFeatures tied[] = {previous, previous};
        CHECK(game::saliency_pick(tied, w) == 0);
        std::vector<game::SaliencyFeatures> f(3);
        CHECK(game::saliency_pick({}, w) == 0);
        CHECK(game::saliency_pick(f, w) == 0);  // all equal: the first
        f[1].targets = 3.0f;                     // 1.5
        f[2].size = 100.0f;                      // 1.0
        CHECK(game::saliency_pick(f, w) == 1);
        f[2].speed = 5.0f;                       // 1.0 + 1.0 beats 1.5
        CHECK(game::saliency_pick(f, w) == 2);
        game::SaliencyWeights w2 = w;
        w2.targets = 3.0f;
        CHECK(game::saliency_pick(f, w2) == 1);
        f[0].x = 10.0f;                          // x / y weigh 0.5 each
        f[0].y = 10.0f;
        f[1].targets = 0.0f;
        f[2].size = 0.0f;
        f[2].speed = 0.0f;
        CHECK(game::saliency_pick(f, w) == 0);
    }
    const float kNoseOn = 0.866f;  // cos 30 degrees
    const float kRad = 0.017453292519943295f;
    // Yaw convention: 0 looks north (+Y), clockwise from above; view = (sin yaw, cos yaw).
    CHECK(std::fabs(game::demo_view_alignment(0.0f, 0.0f, 1.0f) - 1.0f) < 1e-5f);   // looking along a northbound nose
    CHECK(std::fabs(game::demo_view_alignment(180.0f, 0.0f, 1.0f) - 1.0f) < 1e-5f);  // tail-on
    CHECK(game::demo_view_alignment(90.0f, 0.0f, 1.0f) < 1e-5f);                     // east view of a northbound hull: broadside
    CHECK(game::demo_view_alignment(33.0f, 0.0f, 0.0f) == 0.0f);                     // no horizontal facing
    CHECK(std::fabs(game::demo_wrap_deg(190.0f) + 170.0f) < 1e-4f && std::fabs(game::demo_wrap_deg(-190.0f) - 170.0f) < 1e-4f &&
          std::fabs(game::demo_wrap_deg(720.0f)) < 1e-4f);
    // The side yaw is perpendicular to every facing and picks the side nearest the current yaw.
    for (int deg = 0; deg < 360; deg += 15) {
        const float r = static_cast<float>(deg) * kRad;
        const float fx = std::cos(r), fy = std::sin(r);
        const float y = game::demo_side_yaw_deg(fx, fy, 0.0f);
        CHECK(game::demo_view_alignment(y, fx, fy) < 1e-4f);
        const float other = game::demo_wrap_deg(y + 180.0f);
        CHECK(std::fabs(game::demo_wrap_deg(y)) <= std::fabs(other) + 1e-3f);  // nearest to 0
    }
    CHECK(game::demo_side_yaw_deg(0.0f, 0.0f, 42.0f) == 42.0f);
    // First stand-in model, 360 s at 30 Hz from yaw 0: a northbound hull is nose-on / tail-on for a third of the time.
    {
        uint32_t on = 0, run = 0, longest = 0, n = 0;
        for (uint32_t i = 0; i < 360 * 30; ++i, ++n) {
            const float yaw = game::demo_wrap_deg(4.0f * static_cast<float>(i) / 30.0f);
            if (game::demo_view_alignment(yaw, 0.0f, 1.0f) > kNoseOn) {
                ++on;
                longest = std::max(longest, ++run);
            } else {
                run = 0;
            }
        }
        const double frac = static_cast<double>(on) / n;
        std::printf("attract camera (first stand-in model, 360 s spin): %.1f%% of the time nose-on / tail-on, longest stretch %.1f s\n",
                    frac * 100.0, static_cast<double>(longest) / 30.0);
        CHECK(frac > 0.30 && frac < 0.37 && longest > 14 * 30);
    }
    // Side-view camera: a hull flying a circle (turning 6 deg/s) for 600 s, shots every 8 s: never nose-on.
    {
        const game::DemoCameraTuning tune;
        float yaw = 0.0f, worst = 0.0f;
        uint32_t on = 0, n = 0;
        for (uint32_t i = 0; i < 600 * 30; ++i, ++n) {
            const float t = static_cast<float>(i) / 30.0f;
            const float hr = t * 6.0f * kRad;
            const float fx = std::cos(hr), fy = std::sin(hr);
            const float shot_t = std::fmod(t, static_cast<float>(tune.shot_seconds));
            if (shot_t < 1.0f / 30.0f) yaw = game::demo_side_yaw_deg(fx, fy, yaw);  // a cut
            yaw = game::demo_shot_yaw_deg(yaw, fx, fy, shot_t, 1.0f / 30.0f, tune);
            const float al = game::demo_view_alignment(yaw, fx, fy);
            worst = std::max(worst, al);
            if (al > kNoseOn) ++on;
        }
        std::printf("attract camera (side view, hull turning 6 deg/s, 600 s): %u of %u frames nose-on / tail-on, worst |cos| %.3f\n", on, n,
                    static_cast<double>(worst));
        CHECK(on == 0 && worst < 0.7f);
        // Deterministic: the same inputs give the same yaw.
        CHECK(game::demo_shot_yaw_deg(10.0f, 0.3f, -0.9f, 2.5f, 0.033f, tune) == game::demo_shot_yaw_deg(10.0f, 0.3f, -0.9f, 2.5f, 0.033f, tune));
        // The turn rate limit: a hull turn is followed at max_turn_deg_per_s.
        const float y0 = game::demo_side_yaw_deg(0.0f, 1.0f, 0.0f);
        const float y1 = game::demo_shot_yaw_deg(y0, 1.0f, 0.0f, 0.0f, 0.1f, tune);
        CHECK(std::fabs(game::demo_wrap_deg(y1 - y0)) <= tune.max_turn_deg_per_s * 0.1f + 1e-3f);
    }
}

// modc t18 on real data (ALAMO_FOC_DATA, else skipped): Demo_Attract_Geonosis, the one demo map that places a
// DEMO_CONTROLLER (legacy docs/re/MAIN_MENU_BACKGROUND.md §4), runs the shipped Demo_Attract_Controller.lua through the object-script
// host: the controller gets its script, State_Init reveals the map for the Empire, Rebel and Underworld players and the
// script reports no error; a 0-worker run matches a 2-worker one.
void attract_demo_real_test() {
    const game::GameData* data_ptr = require_shared_foc("attract controller (real data)");
    if (!data_ptr) return;
    const game::GameData& data = *data_ptr;
    game::SessionSpec spec;
    spec.kind = game::SessionKind::Skirmish;
    spec.attract = true;
    spec.seed = 1;
    spec.skirmish_map = "Demo_Attract_Geonosis";
    spec.battle_max_frames = 3000;
    const objects::TypeIndex controller = data.types.raw().find("DEMO_CONTROLLER");
    CHECK(controller != objects::kNone);
    std::vector<int32_t> players;  // the script's Find_Player names: player index = faction index in the demo
    for (const char* f : {"Empire", "Rebel", "Underworld"}) players.push_back(static_cast<int32_t>(data.rules.find_faction(f)));
    auto run = [&](int32_t workers, CrcLog& out) {
        jobs::JobSystem js(jobs::JobSystemConfig{workers});
        game::GameSession s(data, js, spec);
        std::vector<std::string> diag;
        CHECK(s.start(&diag));
        for (const std::string& d : diag) std::printf("  attract controller diag: %s\n", d.c_str());
        if (!s.started()) return;
        const sim::ObjectScriptHost* scripts = s.host().object_scripts();
        CHECK(scripts != nullptr);
        if (!scripts) return;
        const auto revealed = [&] {
            const sim::TacticalBattle* b = s.battle();
            const tactical::fog::FogOfWar* fog = b ? b->fog() : nullptr;
            for (const int32_t p : players)
                if (!fog || p < 0 || !fog->grid(p) || !fog->grid(p)->reveal_all_active()) return false;
            return true;
        };
        uint64_t t = 0;
        while (t < 900 && !revealed() && !s.skirmish_over()) {
            s.tick();
            ++t;
        }
        bool scripted = false;
        if (const sim::TacticalMode* tm = s.host().modes().top_tactical())
            for (const objects::ObjectHandle h : tm->primary().objects_newest_first())
                if (tm->primary().type(h) == controller && scripts->has_script(tm->primary(), h)) scripted = true;
        uint64_t controller_errors = 0;
        for (const auto& [text, n] : scripts->error_counts()) {
            std::printf("  attract controller (real data, %d workers): script error x%" PRIu64 ": %s\n", workers, n, text.c_str());
            if (text.find("Demo_Attract_Controller") != std::string::npos || text.find("DEMO_ATTRACT_CONTROLLER") != std::string::npos)
                controller_errors += n;
        }
        std::printf("attract controller (real data, %d workers): revealed at tick %" PRIu64 ", controller scripted %d, %" PRIu64
                    " live scripts, %" PRIu64 " pumps\n",
                    workers, t, scripted ? 1 : 0, static_cast<uint64_t>(scripts->live()), scripts->stats().pumps);
        CHECK(revealed() && scripted && controller_errors == 0);
        for (int i = 0; i < 300 && s.in_battle(); ++i) s.tick();
        out = s.host().crc_log();
    };
    CrcLog a, b;
    run(2, a);
    run(0, b);
    const CrcDivergence d = first_divergence(a, b);
    std::printf("attract controller (real data) replay (0 vs 2 workers): %s\n", d.message.c_str());
    CHECK(!d.diverged && a.records.size() == b.records.size());
}

// ref5 t04 (legacy docs/re/MCX8_BINDINGS_OBJECTS.md §"Ship names") on real data (ALAMO_FOC_DATA, else skipped): the shipped
// ShipNameTextFiles lists load (12 files, EaW GameData\Data through the fallback), the skirmish battle's capital ships get
// quoted names, and the attract demo names nothing.
void ship_names_real_test() {
    const game::GameData* data_ptr = require_shared_foc("ship names (real data)");
    if (!data_ptr) return;
    const game::GameData& data = *data_ptr;
    game::SessionSpec spec;
    spec.kind = game::SessionKind::Skirmish;
    spec.seed = 1;
    spec.skirmish.human_faction = "Rebel";
    spec.skirmish.ai_faction = "Empire";
    spec.skirmish_map = "Demo_Attract_Kamino";
    spec.battle_max_frames = 600;
    for (const bool attract : {false, true}) {
        spec.attract = attract;
        jobs::JobSystem js(jobs::JobSystemConfig{2});
        game::GameSession s(data, js, spec);
        CHECK(s.start());
        if (!s.started()) continue;
        if (attract) {
            CHECK(s.host().ship_names() == nullptr);
            continue;
        }
        const sim::ShipNames* names = s.host().ship_names();
        CHECK(names && names->list_count() == 12);
        uint64_t t = 0;
        while (t < 600 && !s.battle()) {
            s.tick();
            ++t;
        }
        for (int i = 0; i < 3; ++i) s.tick();
        const sim::TacticalMode* tm = s.host().modes().top_tactical();
        CHECK(tm != nullptr);
        if (!names || !tm) continue;
        size_t named = 0;
        std::string example;
        for (const objects::ObjectHandle h : tm->primary().all_objects()) {
            const std::string_view n = names->name(tm->primary().id(h));
            if (n.empty()) continue;
            CHECK(n.size() > 2 && n.front() == '"' && n.back() == '"');
            if (named++ == 0) example = std::string(n) + " (" + std::string(tm->primary().object_types().raw().types().name[tm->primary().type(h)]) + ")";
        }
        std::printf("ship names (real data): %zu lists, %zu named objects in the battle, e.g. %s\n", names->list_count(), named,
                    example.c_str());
        CHECK(named > 0);
    }
}

// #1024 on real data (ALAMO_FOC_DATA, else skipped): Coruscant's planet map. Retail (capture of 2026-12-02, #1000) draws 10
// build-pad squares on an empty base, at the 7 In and 3 Out markers' positions; the 13 Specific pads (turbolaser towers,
// power generator, base shield) draw nothing (§4.6). The port drew 23.
void planet_map_pads_real_test() {
    const game::GameData* data_ptr = require_shared_foc("planet map pads (real data)");
    if (!data_ptr) return;
    const game::GameData& data = *data_ptr;
    const objects::TypeIndex coruscant = data.types.resolve_name("Coruscant");
    CHECK(coruscant != objects::kNone);
    const game::PlanetMapMarkers mk = game::load_planet_map_markers(data, coruscant);
    const std::vector<game::PlanetMapPad> pads = game::planet_map_pads(mk.markers);
    int32_t squares = 0, specific = 0, units = 0, reinforce = 0;
    for (const game::PlanetMapPad& p : pads) {
        if (p.group == game::MapPadGroup::Unit) ++units;
        else if (p.index <= 32 && game::map_pad_draws_blank(p)) ++squares;
        else if (p.index <= 32) ++specific;
        else if (p.cls == game::MapMarkerClass::Reinforcement) ++reinforce;
    }
    std::printf("planet map pads (real data): Coruscant %zu markers: %d In / Out squares, %d Specific (no blank), %d unit pads, "
                "%d reinforcement points\n",
                mk.markers.size(), squares, specific, units, reinforce);
    CHECK(squares == 10 && specific == 13 && reinforce == 3);
    // #1029: the close-up organiser's land picture. Coruscant's board is the city picture (land_art_ALT6, retail-425); the
    // space-only Maw has none (8: the hidden picture, no Base Layout caption).
    const objects::TypeIndex maw = data.types.resolve_name("The_Maw");
    CHECK(maw != objects::kNone);
    const int32_t coruscant_art = game::organiser_land_art(data.types.get(coruscant, objects::tags::Zoomed_Terrain_Index), false);
    const int32_t maw_art = game::organiser_land_art(data.types.get(maw, objects::tags::Zoomed_Terrain_Index), false);
    std::printf("planet map pads (real data): organiser land art Coruscant %d, The_Maw %d\n", coruscant_art, maw_art);
    CHECK(coruscant_art == 6 && maw_art == game::kOrganiserNoGround);
    // #1068: the structure row under the board. Coruscant's Special_Structures_Land is 8 (Building Cap 0/8), so an empty base
    // shows Planet_structure_00..07 of the 9 (retail-1022-1027-coruscant-closeup).
    const int32_t slots = data.types.get(coruscant, objects::tags::Special_Structures_Land);
    std::printf("planet map pads (real data): Coruscant Special_Structures_Land %d -> %d structure pads\n", slots,
                ui::galactic_structure_pads_shown(0, slots, 9));
    CHECK(slots == 8 && ui::galactic_structure_pads_shown(0, slots, 9) == 8);
}

// The same camera on the real demo session (ALAMO_FOC_DATA, Demo_Attract_Kamino as the game starts it): a virtual camera (30 Hz,
// shots of 8 s on the next combat unit in ascending id order) reads each tick's facings; the followed hull is not seen
// nose-on for long, and reading the session for the camera leaves its per-tick CRC log untouched (presentation never
// changes the sim).
void attract_camera_session_test() {
    const game::GameData* data_ptr = require_shared_foc("attract camera (demo session)");
    if (!data_ptr) return;
    const game::GameData& data = *data_ptr;
    game::SessionSpec spec;
    spec.kind = game::SessionKind::Skirmish;
    spec.attract = true;
    spec.seed = 1;
    spec.skirmish.human_faction = "Rebel";
    spec.skirmish.ai_faction = "Underworld";
    spec.skirmish_map = "Demo_Attract_Kamino";
    spec.battle_max_frames = 3000;
    uint32_t old_nose_on = 0;
    auto run = [&](bool camera, CrcLog& out, uint32_t& frames, uint32_t& nose_on, uint32_t& longest) {
        jobs::JobSystem js(jobs::JobSystemConfig{2});
        game::GameSession s(data, js, spec);
        commands::CommandRecording rec;
        std::vector<std::string> diag;
        CHECK(s.start(&diag, nullptr, &rec));
        if (!s.started()) return;
        const game::DemoCameraTuning tune;
        float yaw = 0.0f;
        uint32_t shot = 0, run_len = 0;
        objects::ObjectId target = 0;
        for (uint64_t t = 0; t < 1800 && !s.skirmish_over(); ++t) {
            s.tick();
            const sim::TacticalBattle* b = s.battle();
            const sim::TacticalMode* tm = s.host().modes().top_tactical();
            if (!camera || !b || !tm) continue;
            const objects::ObjectStore& st = tm->primary();
            const float shot_t = static_cast<float>(t % 240) / 30.0f;
            objects::ObjectHandle h = st.find(target);
            if (t % 240 == 0 || !st.alive(h)) {  // a cut to the next combat unit (ascending id, cycling)
                std::vector<objects::ObjectId> units;
                for (const objects::ObjectId id : b->movement().unit_ids())
                    if (b->combat().has_unit(id) && st.alive(st.find(id))) units.push_back(id);
                if (units.empty()) continue;
                std::sort(units.begin(), units.end());
                target = units[shot++ % units.size()];
                h = st.find(target);
                yaw = game::demo_side_yaw_deg(st.facing(h).x, st.facing(h).y, yaw);
            }
            yaw = game::demo_shot_yaw_deg(yaw, st.facing(h).x, st.facing(h).y, shot_t, 1.0f / 30.0f, tune);
            ++frames;
            // The first stand-in camera on the same shots: the yaw spun 4 degrees per second.
            if (game::demo_view_alignment(game::demo_wrap_deg(4.0f * static_cast<float>(t) / 30.0f), st.facing(h).x, st.facing(h).y) > 0.866f) ++old_nose_on;
            if (game::demo_view_alignment(yaw, st.facing(h).x, st.facing(h).y) > 0.866f) {
                ++nose_on;
                longest = std::max(longest, ++run_len);
            } else {
                run_len = 0;
            }
        }
        out = s.host().crc_log();
    };
    CrcLog with_cam, without;
    uint32_t f1 = 0, n1 = 0, l1 = 0, f2 = 0, n2 = 0, l2 = 0;
    old_nose_on = 0;
    run(true, with_cam, f1, n1, l1);
    run(false, without, f2, n2, l2);
    std::printf("attract camera on the demo session: %u frames followed, %u nose-on / tail-on (the first stand-in's 4 deg/s spin: %u), longest stretch %u frames\n",
                f1, n1, old_nose_on, l1);
    CHECK(f1 > 0 && n1 * 10 <= f1);
    const CrcDivergence d = first_divergence(with_cam, without);
    CHECK(!d.diverged && with_cam.records.size() == without.records.size() && !without.records.empty());
}

// The attract controller on the synthetic GameConstants (Yes / 3600 s / two maps / 1200, 600 s).
void attract_controller_test(const game::GameData& data) {
    const game::AttractConfig cfg = game::load_attract_config(data.db.constants());
    CHECK(cfg.enabled && cfg.start_timeout_s == 3600.0 && cfg.maps.size() == 2 && cfg.cycle_delay_s.size() == 2);
    if (cfg.maps.size() == 2) CHECK(cfg.maps[0] == "Demo_Attract_Kamino" && cfg.maps[1] == "GS_SPACE");
    // legacy docs/re/MAIN_MENU_BACKGROUND.md §3: started when the menu opens, never stopped by input, idle pause, idle-gated cycling.
    using R = game::AttractController::Request;
    using D = game::AttractController::Dialogs;
    game::AttractController c(cfg);
    CHECK(c.update(0.0, false, D::MainMenu) == R::None && !c.armed());  // nothing before the menu opens
    CHECK(c.menu_opened(10.0) == R::Start && c.running() && c.map_index() == 0 && c.map() == "Demo_Attract_Kamino");
    CHECK(c.cycle_delay() == 1200.0);
    CHECK(c.update(100.0, true, D::MainMenu) == R::None && c.running());   // input never stops it
    CHECK(c.menu_opened(200.0) == R::None && c.running());                 // re-opened: the cycle check only
    CHECK(c.update(700.0, false, D::MainMenu) == R::None);
    CHECK(c.update(1300.0, false, D::MainMenu) == R::Next && c.map() == "GS_SPACE" && c.cycle_delay() == 600.0);
    CHECK(c.update(1950.0, true, D::Other) == R::None);    // delay passed, but the user is busy
    CHECK(c.update(1960.0, false, D::Other) == R::None);   // another dialog: 20 s idle needed
    CHECK(c.update(1971.0, false, D::Other) == R::Next && c.map_index() == 0);
    CHECK(c.update(1971.0 + 600.0 + 3601.0, false, D::MainMenu) == R::None && c.idle_paused());  // idle pause: no cycle
    CHECK(c.update(6200.0, true, D::MainMenu) == R::None && !c.idle_paused());                   // input resumes
    CHECK(c.update(6209.0, false, D::MainMenu) == R::Next);
    CHECK(c.update(9000.0, false, D::MainMenu, false) == R::None);  // window inactive: no cycle under a dialog
    CHECK(c.update(9001.0, false, D::None) == R::Next);             // no dialog: due at once
    c.stop();
    CHECK(!c.running() && !c.armed() && c.update(20000.0, false, D::None) == R::None);
    const size_t before = c.map_index();
    CHECK(c.menu_opened(20001.0) == R::Start && c.map_index() == (before + 1) % 2);
    game::AttractConfig short_list = cfg;
    short_list.cycle_delay_s = {1200.0};
    game::AttractController sl(short_list);
    CHECK(sl.menu_opened(0.0) == R::Start && sl.map_index() == 0);
    CHECK(sl.update(1201.0, false, D::MainMenu) == R::Next && sl.map_index() == 1 && sl.cycle_delay() == 120.0);  // past the list: 120 s
    game::AttractController off(game::AttractConfig{});
    CHECK(off.menu_opened(0.0) == R::None && !off.running());
    game::AttractConfig one;
    one.maps = {"Demo_Attract_Kamino"};
    game::AttractController forced(one);  // --attract: started although the data's mode is off
    CHECK(forced.menu_opened(0.0) == R::None && forced.menu_opened(0.0, true) == R::Start && forced.map_index() == 0);
    std::printf("attract controller: %" PRIu64 " starts\n", c.starts());
}

#ifdef ALAMO_GAME_HAVE_CONTROLS
// docs/DECISIONS.md "Camera and controls" on the host's tables: after sync_control_bindings the default hotkey table and the
// bindings satisfy every rule; a W/A/S/D binding (here Ctrl+S on Stop) and a missing queue modifier are reported.
void controls_test() {
    ui::HotkeyTable hk;
    ui::Bindings b;
    ui::CameraSettings cam;
    game::sync_control_bindings(hk, cam, b);
    const std::vector<std::string> ok = game::check_control_decisions(hk, b);
    for (const std::string& v : ok) std::printf("  controls: %s\n", v.c_str());
    CHECK(ok.empty());
    // Movement on W A S D only (no arrows), the arrows yaw / pitch the free camera, shift queues.
    CHECK(b.binding(ui::Action::ScrollUp, 0).key == 'W' && b.binding(ui::Action::ScrollUp, 1).key == 0);
    CHECK(b.binding(ui::Action::RotateLeft, 0).key == ui::vk::kLeft && b.binding(ui::Action::PitchUp, 0).key == ui::vk::kUp);
    CHECK(b.binding(ui::Action::Pause, 0).key == ui::vk::kPause && b.queue_mods() == ui::kModShift);
    // #1179: unmodified [ / ] roll only under Tactical 360, and the host passes the camera mode through.
    CHECK(b.binding(ui::Action::RollLeft, 1).key == 0 && b.binding(ui::Action::RollRight, 1).key == 0);
    cam.tactical_camera_mode = ui::TacticalCameraMode::Tactical360;
    game::sync_control_bindings(hk, cam, b);
    CHECK(b.binding(ui::Action::RollLeft, 1).key == ui::vk::kOem4 && b.binding(ui::Action::RollRight, 1).key == ui::vk::kOem6);
    CHECK(game::check_control_decisions(hk, b).empty());
    cam.tactical_camera_mode = ui::TacticalCameraMode::CurrentControls;
    hk.bind(ui::hk::kStop, {'S', ui::HotkeyMod::Ctrl});
    cam.queue_mods = 0;
    game::sync_control_bindings(hk, cam, b);
    const std::vector<std::string> bad = game::check_control_decisions(hk, b);
    for (const std::string& v : bad) std::printf("  controls (expected): %s\n", v.c_str());
    CHECK(bad.size() == 3);  // hotkey Stop, binding Stop, no queue modifier
    std::printf("controls: decisions hold on the synced defaults, %zu violation(s) reported for the broken tables\n", bad.size());
}
#endif
#ifdef ALAMO_GAME_HAVE_CONTROLS
// Playtest 2: the Empire Heart of the Maw galaxy starts with Piett, Tarkin, Veers, Boba Fett and the Emperor in the hero
// roster (base screenshots). Real data (ALAMO_FOC_DATA); skipped when unset.
void hero_roster_real_test();

// skm1 t01 / t02 (the group's exit test, alamo_game side): a space and a land skirmish as the front end starts them
// (StartSkirmish -> buy units -> GameSession: no skirmish_hop) start straight on their map with BattleConfig::skirmish_map
// and the staging dialog's options: every player at the option credits when the battle starts (SKIRMISH_SETUP §2 step 3),
// Income_Stream pays the slots (§5), each slot's victory record is the option's win condition (§2 step 4; 0x12 / 0x14 here,
// not the 0x16 / 0x13 defaults), the space team markers become each slot's star base (§2.2), and a land map pre-builds no
// pad with the pre-built-base option off (§2.6). Real data (ALAMO_FOC_DATA); skipped when unset.
void skirmish_map_real_test() {
    const game::GameData* data_ptr = require_shared_foc("skirmish map battle (real data)");
    if (!data_ptr) return;
    const game::GameData& data = *data_ptr;
    static const objects::BehaviorTypeId kStarBase = objects::behavior_type_id("DUMMY_STAR_BASE");
    for (const bool land : {false, true}) {
        game::SessionSpec spec;
        spec.kind = game::SessionKind::Skirmish;
        spec.skirmish_map = land ? "_MP_LAND_UTAPAU" : "_MP_SPACE_GEONOSIS";
        spec.skirmish.human_faction = "Empire";
        spec.skirmish.ai_faction = "Rebel";
        spec.seed = 3;
        spec.skirmish_options = sim::skirmish_option_defaults(data.db.constants());
        // mcx4 t14 (legacy docs/re/SKIRMISH_SETUP.md §0, 0x4acf00): the kinds' default conditions are GameConstants
        // MP_Default_Land_Tactical_Win_Condition / _Space_ (FoC 0x13 base components, 0x16 star base).
        CHECK(spec.skirmish_options.land_default_win == 0x13 && spec.skirmish_options.space_default_win == 0x16);
        spec.skirmish_options.credits = 4000;
        spec.skirmish_options.win_condition = land ? 0x14 : 0x12;
        if (land) spec.skirmish_options.prebuilt_base = false;
        jobs::JobSystem js(jobs::JobSystemConfig{0});
        game::GameSession s(data, js, spec);
        std::vector<std::string> diag;
        CHECK(s.start(&diag, nullptr, nullptr));
        for (const std::string& d : diag) std::printf("  diag: %s\n", d.c_str());
        if (!s.started()) continue;
        uint64_t t = 0;
        while (t < 300 && !(s.in_battle() && s.battle() && (!land || s.battle()->frame() >= 2))) {
            s.tick();
            ++t;
        }
        const sim::TacticalBattle* b = s.battle();
        const galactic::GalacticSim* g = s.galaxy();
        CHECK(b != nullptr && g != nullptr);
        if (!b || !g) continue;
        const float c0 = g->credits(0), c1 = g->credits(1);
        int32_t bases[2] = {0, 0};
        const objects::ObjectStore& st = s.host().modes().top_tactical()->primary();
        for (const objects::ObjectHandle h : st.all_objects())
            if (st.active(h) && kStarBase != objects::kNoBehavior && st.has_behavior(h, kStarBase) && st.owner(h) >= 0 && st.owner(h) < 2) {
                ++bases[st.owner(h)];
                // #1419: Geonosis station origins in all eleven retail traces. The firing bones inherit this height.
                if (!land) CHECK(st.position(h).z == (st.owner(h) == 0 ? -150.0f : 0.0f));
            }
        if (!land) {
            // #1419: at frame zero the first X-wing is on its own marker, the second one
            // collision-box step out at marker yaw - 45 degrees. The two sides face their markers' way.
            const auto wing = data.types.raw().find("X-Wing");
            const auto tie = data.types.raw().find("TIE_Interceptor");
            int wings = 0, ties = 0;
            for (const auto h : st.all_objects()) {
                const auto pos = st.position(h);
                const auto face = st.facing(h);
                if (st.type(h) == wing) {
                    if (wings == 0) CHECK(std::fabs(pos.x - 2111.45f) < 0.1f && std::fabs(pos.y - 3270.06f) < 0.1f);
                    if (wings == 1) CHECK(std::fabs(pos.x - 2039.96f) < 0.1f && std::fabs(pos.y - 3271.31f) < 0.1f);
                    CHECK(std::fabs(face.x + 0.719f) < 0.001f && std::fabs(face.y + 0.695f) < 0.001f);
                    ++wings;
                } else if (st.type(h) == tie) {
                    CHECK(std::fabs(face.x - 1.0f) < 0.001f && std::fabs(face.y) < 0.001f);
                    ++ties;
                }
            }
            CHECK(wings >= 2 && ties > 0);
        }
        std::printf("skirmish map battle %s: started at tick %" PRIu64 ", skirmish_map %d, credits %.1f / %.1f, win records 0x%x / 0x%x, "
                    "star bases %d / %d, pre-built pads %u of %u\n",
                    spec.skirmish_map.c_str(), t, b->skirmish_map() ? 1 : 0, static_cast<double>(c0), static_cast<double>(c1),
                    b->victory_record_type(0), b->victory_record_type(1), bases[0], bases[1], b->stats().skirmish_prebuilt, b->stats().skirmish_pads);
        CHECK(b->skirmish_map());
        CHECK(c0 >= 4000.0f && c0 < 4050.0f && c1 >= 4000.0f && c1 < 4050.0f);  // the option credits (plus a frame or two of income)
        CHECK(b->victory_record_type(0) == spec.skirmish_options.win_condition && b->victory_record_type(1) == spec.skirmish_options.win_condition);
        if (!land) CHECK(bases[0] == 1 && bases[1] == 1);  // the Team_00 / Team_01 markers became the slots' star bases
        if (land) CHECK(b->stats().skirmish_pads > 0 && b->stats().skirmish_prebuilt == 0);
        // Income_Stream: the human (idle, spends nothing) earns over 10 s.
        for (int i = 0; i < 300 && s.in_battle(); ++i) s.tick();
        std::printf("  after 300 ticks: credits %.1f / %.1f\n", static_cast<double>(g->credits(0)), static_cast<double>(g->credits(1)));
        if (!land) CHECK(g->credits(0) > c0);  // the land slot's income structures are not pre-built here
    }
}

CrcLog records_from(const CrcLog& log, uint64_t tick);  // below (N1 / t09)

// skm2 t02 / t01 (the group's exit test): a space skirmish as the front end starts it with four playing slots on two teams
// (IDC_PLAYER_TEAM_n: slots 0 and 3 team 0, slots 1 and 2 team 1; slot 3 is Rebel like slot 1, so the team decides, not the
// faction): every slot is a player of its faction with its own start forces, AI difficulty and victory record
// (SKIRMISH_SETUP §1, §2 step 4), allies are not enemies (TACTICAL_COMBAT §2.10, 0x297470), the battle does not end while
// one slot of the other team is left and ends with a team-0 winner once the whole team 1 is gone (§4). Then the Gameplay
// options difficulty (SKIRMISH_SETUP 1.1) as a recorded command: every AI player Hard (galaxy row, tactical AI, health
// rescaled), and the replay of the recording reproduces the CRC log. Real data (ALAMO_FOC_DATA); skipped when unset.
namespace {
game::SessionSpec four_slot_spec(const game::GameData& data) {
    game::SessionSpec spec;
    spec.kind = game::SessionKind::Skirmish;
    spec.skirmish_map = "_MP_SPACE_GEONOSIS";
    spec.skirmish.human_faction = "Empire";
    spec.skirmish.ai_faction = "Rebel";
    spec.skirmish.extra_slots = {{"Underworld", {}, {}}, {"Rebel", {}, {}}};
    spec.skirmish.teams = {0, 1, 1, 0};
    spec.skirmish.difficulties = {1, 0, 2, 1};
    spec.seed = 5;
    spec.skirmish_options = sim::skirmish_option_defaults(data.db.constants());
    spec.skirmish_options.win_condition = 0x12;  // SKIRMISH_ALL_ENEMY_UNITS_DESTROYED
    return spec;
}

// Kills every combat unit of `players` in the running battle (Lua Take_Damage's path); the number killed.
uint32_t kill_players(game::GameSession& s, std::initializer_list<int32_t> players) {
    sim::TacticalBattle* b = s.battles() ? s.battles()->battle() : nullptr;
    sim::TacticalMode* m = s.host().modes().top_tactical();
    if (!b || !m) return 0;
    std::vector<objects::ObjectId> ids;
    const objects::ObjectStore& st = m->primary();
    for (const objects::ObjectHandle h : st.all_objects())
        if (st.active(h) && std::find(players.begin(), players.end(), st.owner(h)) != players.end() && b->combat().has_unit(st.id(h)))
            ids.push_back(st.id(h));
    uint32_t n = 0;
    for (const objects::ObjectId id : ids) n += b->script_damage(*m, id, 1.0e9f, false) ? 1u : 0u;
    return n;
}
}  // namespace

void skirmish_four_slot_real_test() {
    const game::GameData* data_ptr = require_shared_foc("four-slot skirmish (real data)");
    if (!data_ptr) return;
    const game::GameData& data = *data_ptr;
    std::string err;
    const game::SessionSpec spec = four_slot_spec(data);
    // 1. The slots, their forces, records, difficulties and relations; the team end.
    {
        jobs::JobSystem js(jobs::JobSystemConfig{0});
        game::GameSession s(data, js, spec);
        std::vector<std::string> diag;
        CHECK(s.start(&diag, nullptr, nullptr));
        for (const std::string& d : diag) std::printf("  diag: %s\n", d.c_str());
        if (!s.started()) return;
        uint64_t t = 0;
        while (t < 300 && !(s.in_battle() && s.battle() && s.battle()->frame() >= 2)) {
            s.tick();
            ++t;
        }
        const sim::TacticalBattle* b = s.battle();
        const galactic::GalacticSim* g = s.galaxy();
        CHECK(b != nullptr && g != nullptr);
        if (!b || !g) return;
        const char* factions[4] = {"Empire", "Rebel", "Underworld", "Rebel"};
        uint32_t owned[4] = {};
        const objects::ObjectStore& st = s.host().modes().top_tactical()->primary();
        for (const objects::ObjectHandle h : st.all_objects())
            if (st.active(h) && st.owner(h) >= 0 && st.owner(h) < 4 && b->combat().has_unit(st.id(h))) ++owned[st.owner(h)];
        for (int32_t k = 0; k < 4; ++k) {
            const galactic::PlayerState& ps = g->players()[static_cast<size_t>(k)];
            const uint32_t row = data.rules.find_difficulty(game::difficulty_name(spec.skirmish.difficulties[static_cast<size_t>(k)]));
            std::printf("four-slot skirmish: slot %d faction %s human %d ai %d difficulty row %u (want %u) units %u record 0x%x team %d\n", k,
                        data.rules.factions[ps.faction].name.c_str(), ps.human ? 1 : 0, ps.ai ? 1 : 0, ps.difficulty, row, owned[k],
                        b->victory_record_type(k), b->skirmish_team(k));
            CHECK(ascii_iequals(data.rules.factions[ps.faction].name, factions[k]));
            CHECK(ps.human == (k == 0) && ps.ai == (k != 0));
            if (k > 0) CHECK(ps.difficulty == row);
            CHECK(owned[k] > 0);                       // its own start forces
            CHECK(b->victory_record_type(k) == 0x12);  // its own victory record
            CHECK(b->skirmish_team(k) == spec.skirmish.teams[static_cast<size_t>(k)]);
        }
        // A team game (the map has start positions, +0xb5): allies by team; else by faction (slots 1 and 3 are both Rebel).
        const tactical::combat::CombatSystem& c = b->combat();
        std::printf("  team game %d\n", b->skirmish_team_game() ? 1 : 0);
        if (b->skirmish_team_game()) {
            CHECK(c.is_enemy(0, 1) && c.is_enemy(0, 2) && !c.is_enemy(0, 3) && !c.is_enemy(1, 2) && c.is_enemy(1, 3) && c.is_enemy(2, 3));
            CHECK(!c.is_enemy(3, 0) && !c.is_enemy(2, 1));
        } else {
            CHECK(c.is_enemy(0, 1) && c.is_enemy(0, 2) && c.is_enemy(0, 3) && c.is_enemy(1, 2) && !c.is_enemy(1, 3) && c.is_enemy(2, 3));
        }
        if (const sim::BattleAi* ai = s.battles()->tactical_ai()) {
            for (int32_t k = 1; k < 4; ++k) CHECK(ai->world().is_ai_player(k));
            // the perception's IsDifficulty input per slot (Easy / Hard / Normal), none for the human; team mates
            // are allies (relation 0) there too.
            const auto& pw = ai->world().world();
            if (pw.players.size() >= 4) {
                CHECK(pw.players[0].ai_difficulty.empty() && pw.players[1].ai_difficulty == "Easy" && pw.players[2].ai_difficulty == "Hard" &&
                      pw.players[3].ai_difficulty == "Normal");
                if (b->skirmish_team_game()) CHECK(pw.rel(1, 2) == 0 && pw.rel(0, 3) == 0 && pw.rel(0, 1) == 1);
                else CHECK(pw.rel(1, 3) == 0 && pw.rel(1, 2) == 1);
            }
            std::printf("  tactical AI build-time multipliers: %.3f / %.3f / %.3f\n", static_cast<double>(ai->world().build_time_multiplier(1)),
                        static_cast<double>(ai->world().build_time_multiplier(2)), static_cast<double>(ai->world().build_time_multiplier(3)));
        }
        // Team 1 loses slot 1: slot 2 is left, so nothing is declared.
        const uint32_t k1 = kill_players(s, {1});
        for (int i = 0; i < 260 && s.battle(); ++i) s.tick();
        std::printf("  slot 1 killed (%u units): battle %s\n", k1, s.battle() && !s.battle()->finished() ? "running" : "over");
        CHECK(k1 > 0 && s.battle() && !s.battle()->finished());
        // Then slot 2 (and whatever team 1 still has): team 0 wins.
        for (int i = 0; i < 1500 && s.battle(); ++i) {
            if (i % 30 == 0) (void)kill_players(s, {1, 2});
            s.tick();
        }
        const auto& end = s.battles()->last_battle_end();  // the battle is popped in the tick it ends
        const int32_t winner = end.valid ? end.winner : -1;
        std::printf("  team 1 killed: battle %s, winner %d\n", s.battle() ? "still running" : "over", winner);
        CHECK(!s.battle());
        CHECK(winner == 0 || winner == 3);
    }
    // 1b. Land, three slots (Utapau): every slot's start forces stand on the map, every slot has its record, the land unit cap
    // is the three-player one, and the team-1 pads go to the team's first slot (BKG3 Q3.1).
    {
        game::SessionSpec land = spec;
        land.skirmish_map = "_MP_LAND_UTAPAU";
        land.skirmish.extra_slots = {{"Underworld", {}, {}}};
        land.skirmish.teams = {0, 1, 1};
        land.skirmish.difficulties = {1, 1, 2};
        land.skirmish_options.win_condition = 0x13;
        jobs::JobSystem js(jobs::JobSystemConfig{0});
        game::GameSession s(data, js, land);
        std::vector<std::string> diag;
        CHECK(s.start(&diag, nullptr, nullptr));
        for (const std::string& d : diag) std::printf("  diag: %s\n", d.c_str());
        uint64_t t = 0;
        while (s.started() && t < 300 && !(s.in_battle() && s.battle() && s.battle()->frame() >= 2)) {
            s.tick();
            ++t;
        }
        const sim::TacticalBattle* b = s.battle();
        CHECK(b != nullptr);
        if (b) {
            uint32_t owned[3] = {}, pads[3] = {};
            static const objects::BehaviorTypeId kPad = objects::behavior_type_id("TACTICAL_BUILD_OBJECTS");
            const objects::ObjectStore& st = s.host().modes().top_tactical()->primary();
            for (const objects::ObjectHandle h : st.all_objects()) {
                if (!st.active(h) || st.owner(h) < 0 || st.owner(h) >= 3) continue;
                if (b->combat().has_unit(st.id(h))) ++owned[st.owner(h)];
                if (kPad != objects::kNoBehavior && st.has_behavior(h, kPad)) ++pads[st.owner(h)];
            }
            std::printf("  land three slots: team game %d, units %u / %u / %u, pads %u / %u / %u, records 0x%x / 0x%x / 0x%x, caps %.0f / %.0f\n",
                        b->skirmish_team_game() ? 1 : 0, owned[0], owned[1], owned[2], pads[0], pads[1], pads[2], b->victory_record_type(0),
                        b->victory_record_type(1), b->victory_record_type(2), static_cast<double>(b->skirmish_land_unit_cap(0)),
                        static_cast<double>(b->skirmish_land_unit_cap(2)));
            for (int32_t k = 0; k < 3; ++k) {
                CHECK(owned[k] > 0);
                CHECK(b->victory_record_type(k) == 0x13);
            }
            if (b->skirmish_team_game()) CHECK(pads[1] > 0 && pads[2] == 0);  // Team_01 markers: slot 1 only
        }
    }
    // 2. The Gameplay options difficulty in the running battle, recorded and replayed; then saved in the battle and loaded.
    commands::CommandRecording rec;
    RunResult live;
    const std::string save_dir = path_to_utf8(fs::temp_directory_path() / "alamo_game_four_slot_save_test");
    {
        std::error_code ec;
        remove_all_long(fs::path(path_from_utf8(save_dir)), ec);
    }
    std::string save_file;
    bool save_ok = false;
    uint64_t save_tick = 0;
    {
        jobs::JobSystem js(jobs::JobSystemConfig{0});
        game::GameSession s(data, js, spec);
        std::vector<std::string> diag;
        CHECK(s.start(&diag, nullptr, &rec));
        if (!s.started()) return;
        uint64_t t = 0;
        while (t < 300 && !(s.in_battle() && s.battle() && s.battle()->frame() >= 10)) {
            s.tick();
            ++t;
        }
        const sim::TacticalBattle* b = s.battle();
        CHECK(b != nullptr);
        if (!b) return;
        // The slot-1 (Easy) unit with the most health (its star base): its health is rescaled by Hard / Easy.
        const objects::ObjectStore& st = s.host().modes().top_tactical()->primary();
        objects::ObjectId big = objects::kNoObjectId;
        float h0 = 0.0f;
        for (const objects::ObjectHandle h : st.all_objects())
            if (st.active(h) && st.owner(h) == 1 && b->combat().has_unit(st.id(h)) && b->combat().health(st.id(h)) > h0) {
                big = st.id(h);
                h0 = b->combat().health(big);
            }
        CHECK(s.set_ai_difficulty(2));
        s.tick();
        ++t;
        const uint32_t hard = data.rules.find_difficulty("Hard_Default"), easy = data.rules.find_difficulty("Easy_Default");
        const galactic::GalacticSim* g = s.galaxy();
        for (int32_t k = 1; k < 4; ++k) CHECK(g->players()[static_cast<size_t>(k)].difficulty == hard);
        CHECK(s.port_stats().ai_difficulty == 1 && s.ai_difficulty_of(1) == 2 && s.ai_difficulty_of(3) == 2);
        if (big != objects::kNoObjectId && hard < data.rules.difficulties.size() && easy < data.rules.difficulties.size()) {
            const float want = h0 * data.rules.difficulties[hard].health_multiplier / data.rules.difficulties[easy].health_multiplier;
            const float h1 = s.battle()->combat().health(big);
            std::printf("  difficulty Hard: slot-1 unit %u health %.1f -> %.1f (want %.1f)\n", big, static_cast<double>(h0), static_cast<double>(h1),
                        static_cast<double>(want));
            CHECK(std::fabs(h1 - want) <= 0.02f * want + 1.0f);
        }
        for (int i = 0; i < 30; ++i) {
            s.tick();
            ++t;
        }
        // A save in the battle after the change (the extra slots, teams, difficulties and sides 2.. round-trip).
        CHECK(s.save_blocker().empty() && s.check_save().empty());
        save_ok = game::save_game(s, save_dir, "Four slots", "", game::unix_now(), &save_file, &err);
        CHECK(save_ok);
        save_tick = s.host().frame();
        for (int i = 0; i < 90; ++i) {
            s.tick();
            ++t;
        }
        live.crc = s.host().crc_log();
        live.ticks = t;
    }
    for (const int32_t w : {0, 4}) {  // determinism: the four sides' battle with workers too
        RunResult rp;
        replay_run(data, spec, rec, live.ticks, w, rp);
        const CrcDivergence d = first_divergence(live.crc, rp.crc);
        std::printf("  difficulty replay (%d workers) vs live: %s\n", w, d.message.c_str());
        CHECK(!d.diverged && rp.crc.records.size() == live.crc.records.size());
    }
    if (save_ok) {
        SaveFile f;
        game::SessionSpec back;
        CHECK(SaveFile::read_file(save_file, f, &err) && game::GameSession::spec_from_save(f, back, &err));
        CHECK(back.skirmish.extra_slots.size() == 2 && back.skirmish.extra_slots[0].faction == "Underworld" &&
              back.skirmish.teams == spec.skirmish.teams && back.skirmish.difficulties == std::vector<int32_t>({2, 2, 2, 2}) &&
              back.difficulty == 2);
        jobs::JobSystem js(jobs::JobSystemConfig{0});
        game::GameSession b(data, js, back);
        CHECK(b.start_from_save(f, &err, nullptr, nullptr));
        if (!err.empty()) std::printf("  load: %s\n", err.c_str());
        CHECK(b.loaded() && b.host().frame() == save_tick);
        for (int i = 0; i < 90; ++i) b.tick();
        const CrcLog want = records_from(live.crc, save_tick);
        const CrcDivergence dl = first_divergence(want, b.host().crc_log());
        std::printf("  four-slot battle save at %" PRIu64 ", +90 ticks: loaded live vs original: %s\n", save_tick, dl.message.c_str());
        CHECK(!dl.diverged && b.host().crc_log().records.size() == want.records.size() && !want.records.empty());
        if (b.galaxy())
            for (int32_t k = 1; k < 4; ++k) CHECK(b.galaxy()->players()[static_cast<size_t>(k)].difficulty == data.rules.find_difficulty("Hard_Default"));
    }
    std::error_code ec;
    remove_all_long(fs::path(path_from_utf8(save_dir)), ec);
}

void hero_roster_real_test() {
    const game::GameData* data_ptr = require_shared_foc("hero roster (real data)");
    if (!data_ptr) return;
    const game::GameData& data = *data_ptr;
    game::SessionSpec spec;
    spec.kind = game::SessionKind::Campaign;
    spec.campaign = "Sandbox_Heart_Of_The_Maw_Empire";
    spec.faction = "Empire";
    spec.galactic_ai = false;
    spec.story = true;
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    game::GameSession s(data, js, spec);
    CHECK(s.start(nullptr, nullptr, nullptr));
    const galactic::GalacticSim* g = s.galaxy();
    CHECK(g != nullptr);
    if (!g) return;
    const auto icon = [&data](uint32_t t) {
        return t < data.types.size() ? std::string(data.types.get_string(static_cast<objects::TypeIndex>(t), "Icon_Name")) : std::string();
    };
    // GALAXY_MAP_PRESENTATION §7: the story (Story_Sandbox_12U_Empire) spawns Tarkin, the Emperor, Boba Fett, Veers
    // (SPAWN_HERO) and the Accuser / Piett (UNIQUE_UNIT) at Coruscant, which this map lacks: the fallback = the lowest-index
    // planet the Empire owns = Corellia (base 24 / 26.jpg). They fill the hero roster.
    std::vector<ui::HeroEntry> heroes;
    for (int i = 0; i < 300 && heroes.size() < 5; ++i) {
        s.tick();
        heroes = game::galactic_hero_entries(*g, s.local_player(), icon, {}, 11);
    }
    PlanetIndex corellia = kInvalidPlanet;
    for (PlanetIndex i = 0; i < g->planets().size(); ++i)
        if (i < g->map().planets.name.size() && g->map().planets.name[i] == "Corellia") corellia = i;
    CHECK(corellia != kInvalidPlanet);
    if (corellia == kInvalidPlanet) return;
    size_t at_corellia = 0;  // named heroes of the player in Corellia's orbit fleets or on its surface
    const objects::ObjectStore& st = g->store();
    auto count = [&](objects::ObjectHandle h) {
        if (st.alive(h) && st.owner(h) == s.local_player() && g->rules().is_named_hero(static_cast<uint32_t>(st.type(h)))) ++at_corellia;
    };
    for (const uint32_t fi : g->fleets_at(corellia, s.local_player()))
        for (const objects::ObjectHandle m : g->fleets()[fi].contents) count(m);
    for (const objects::ObjectHandle m : g->planets()[corellia].surface) count(m);
    std::printf("hero roster (real data): %zu entries, %zu named heroes at Corellia:", heroes.size(), at_corellia);
    for (const ui::HeroEntry& h : heroes) std::printf(" %s", h.icon.c_str());
    std::printf("\n");
    CHECK(heroes.size() == 5 && at_corellia == 5);
    // #1022 (0x401660 / 0x400f30 [H]): the Accuser (UNIQUE_UNIT) is a fleet of its own in slot 0 and Boba Fett's team
    // (SPAWN_HERO, stealthed, in orbit) one in slot 1, whichever reward runs first: Fleet 1 and Fleet 2 of the close-up.
    {
        int32_t accuser_slot = -1, boba_slot = -1;
        size_t accuser_n = 0, boba_n = 0;
        for (const uint32_t fi : g->fleets_at(corellia, s.local_player())) {
            const galactic::FleetState& fl = g->fleets()[fi];
            for (const objects::ObjectHandle m : fl.contents) {
                const std::string& name = g->rules().types[static_cast<uint32_t>(st.type(m))].name;
                if (name == "Accuser_Star_Destroyer") accuser_slot = fl.slot, accuser_n = fl.contents.size();
                if (name == "Boba_Fett_Team") boba_slot = fl.slot, boba_n = fl.contents.size();
            }
        }
        std::printf("starting fleets (real data): Accuser slot %d (%zu units), Boba_Fett_Team slot %d (%zu units)\n", accuser_slot,
                    accuser_n, boba_slot, boba_n);
        CHECK(accuser_slot == 0 && accuser_n == 1 && boba_slot == 1 && boba_n == 1);
    }
    // FIXPASS_GALACTIC §2.4, capture C3: the bar's order right to left, keyed by the bar type's ranking and upper-case CRC.
    std::vector<ui::HeroEntry> ranked = game::galactic_hero_entries(*g, s.local_player(), icon, {}, 11, [&data](uint32_t t) {
        return t < data.types.size() ? data.types.get_int(static_cast<objects::TypeIndex>(t), "Ranking_In_Category") : 0;
    });
    ui::sort_hero_entries(ranked);
    std::string order;
    for (const ui::HeroEntry& h : ranked) order += h.type_name + " ";
    std::printf("hero bar order (real data): %s\n", order.c_str());
    CHECK(order == "Emperor_Palpatine Boba_Fett General_Veers Grand_Moff_Tarkin Accuser_Star_Destroyer ");
    // ui4 t02 (A2K_T01 §1): the build pads at Corellia price with build_cost_for - the Emperor's 25 % discount there - and
    // carry can_enqueue's block reason.
    {
        const std::vector<ui::GalacticBuildOption> opts = game::galactic_build_options(*g, s.local_player(), corellia, icon);
        size_t discounted = 0;
        for (const ui::GalacticBuildOption& o : opts) {
            const galactic::TypeInfo& ti = g->rules().types[o.type_index];
            CHECK(o.cost == g->build_cost_for(s.local_player(), corellia, o.type_index));
            CHECK(o.block == game::galactic_build_block(g->can_enqueue(s.local_player(), corellia, o.type_index)));
            CHECK(o.enabled == (o.block == ui::HudBuildOption::Block::None));
            CHECK(o.base_cost == ti.build_cost);  // #1124: the price colour's reference
            if (ti.build_cost > 0 && o.cost < ti.build_cost) ++discounted;
        }
        std::printf("build pads at Corellia (real data): %zu options, %zu below Build_Cost_Credits\n", opts.size(), discounted);
        CHECK(!opts.empty() && discounted > 0);
    }
    CHECK(game::galactic_build_block(commands::RejectReason::QueueFull) == ui::HudBuildOption::Block::QueueFull &&
          game::galactic_build_block(galactic::kRejectPopulationCap) == ui::HudBuildOption::Block::PopCap &&
          game::galactic_build_block(commands::RejectReason::CannotAfford) == ui::HudBuildOption::Block::Funds &&
          game::galactic_build_block(commands::RejectReason::PrerequisitesUnmet) == ui::HudBuildOption::Block::Prerequisite &&
          game::galactic_build_block(commands::RejectReason::None) == ui::HudBuildOption::Block::None);
    // The rule on the other factions' companies: a named transport wins, else the first member; plain types stay.
    const galactic::GalacticRules& rules = g->rules();
    const auto bar_of = [&rules](std::string_view company) {
        for (uint32_t t = 0; t < rules.types.size(); ++t)
            if (rules.types[t].name == company) return rules.types[game::hero_bar_type(rules, t)].name;
        return std::string();
    };
    const std::pair<const char*, const char*> bars[] = {{"Han_Solo_Team", "Millennium_Falcon"}, {"Droids_Team", "Droid_R2D2"},
                                                        {"Boba_Fett_Team", "Boba_Fett"},       {"Tyber_Zann_Team", "The_Peacebringer"},
                                                        {"IG88_Team", "IG-2000"},              {"Bossk_Team", "Houndstooth"},
                                                        {"Silri_Team", "Silri"},               {"Accuser_Star_Destroyer", "Accuser_Star_Destroyer"}};
    for (const auto& [company, bar] : bars) {
        const std::string got = bar_of(company);
        if (got != bar) std::printf("hero_bar_type(%s) = '%s', expected %s\n", company, got.c_str(), bar);
        CHECK(got == bar);
    }
}

// #802: the tactical HUD feed on a running battle (the skirmish space battle of spec_for: Rebel cap 5 holds the second
// frigate in the reinforcement pool, three human ships deployed). The frame fields follow the battle's state.
// #1022: the skirmish galaxy's starting ships join one fleet per slot (GalacticSetup::starting_ships_join, [port]); two
// ships spawned later are fleets of their own in slot 0, and the zoom consolidation (0x3d5050, game::slot0_consolidation)
// merges them into the first.
void slot0_consolidation_test(const game::GameData& data, const game::SessionSpec& spec) {
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    game::GameSession s(data, js, spec);
    CHECK(s.start(nullptr, nullptr, nullptr));
    sim::GalacticMode* gm = s.host().galactic_mode();
    galactic::GalacticSim* g = gm ? gm->sim() : nullptr;
    CHECK(g != nullptr);
    if (!g) return;
    const int32_t me = s.local_player();
    const PlanetIndex home = game::kSkirmishHumanPlanet;
    // Each slot's starting ships are one fleet; the opening hop takes the human's away from home.
    CHECK(g->fleets_at(game::kSkirmishBattlePlanet, 1 - me).size() == 1 && g->fleets_at(home, me).size() == 1);
    const auto idle_at_home = [&] {
        size_t n = 0;
        for (const uint32_t f : g->fleets_at(home, me)) n += g->fleets()[f].moving ? 0u : 1u;
        return n;
    };
    for (int i = 0; i < 60 && idle_at_home() != 0; ++i) s.tick();
    CHECK(idle_at_home() == 0 && game::slot0_consolidation(*g, me, home).empty());
    const uint32_t frigate = g->rules().find_type("GS_Frigate");
    const objects::ObjectHandle a = g->spawn_unit(me, home, frigate), b = g->spawn_unit(me, home, frigate);
    const uint32_t fa = g->fleet_containing(a), fb = g->fleet_containing(b);
    CHECK(fa != galactic::kNoFleet && fb != galactic::kNoFleet && fa != fb && g->fleets()[fa].slot == 0 && g->fleets()[fb].slot == 0);
    const std::vector<commands::EventData> merges = game::slot0_consolidation(*g, me, home);
    CHECK(merges.size() == 1);
    if (merges.size() == 1) {
        CHECK(merges[0].u("op") == static_cast<uint32_t>(galactic::kFleetMerge) &&
              merges[0].u("target") == static_cast<uint32_t>(g->store().id(g->fleets()[fa].object)) &&
              merges[0].u("fleet") == static_cast<uint32_t>(g->store().id(g->fleets()[fb].object)) &&
              merges[0].u("unit") == commands::kNoObject);
        CHECK(s.submit(commands::EventData(merges[0])).ok());
    }
    for (int i = 0; i < 3; ++i) s.tick();
    CHECK(g->fleet_containing(b) == fa && g->fleets()[fa].contents.size() == 2 && !g->fleets()[fb].alive);
    CHECK(game::slot0_consolidation(*g, me, home).empty() && game::slot0_consolidation(*g, -1, home).empty());
    std::printf("slot-0 consolidation: two spawned frigates, one merge, one fleet of %zu\n", g->fleets()[fa].contents.size());
}

#ifdef ALAMO_GAME_HAVE_UI
// #1125, #2149: a paused player's production orders run at once, as in retail (0x3caae0 -> ProductionEvent -> 0x3fff70): the
// credits, the queues and the pads change while the campaign clock stands still. A recording with a pause replays.
// Real data (the synthetic types build nothing): Heart of the Maw as the Empire, at Corellia.
void paused_production_real_test() {
    const game::GameData* data_ptr = require_shared_foc("paused production (real data)");
    if (!data_ptr) return;
    const game::GameData& data = *data_ptr;
    game::SessionSpec spec;
    spec.kind = game::SessionKind::Campaign;
    spec.campaign = "Sandbox_Heart_Of_The_Maw_Empire";
    spec.faction = "Empire";
    spec.galactic_ai = false;
    spec.story = false;
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    game::GameSession s(data, js, spec);
    commands::CommandRecording rec;
    CHECK(s.start(nullptr, nullptr, &rec));
    sim::GalacticMode* gm = s.started() ? s.host().galactic_mode() : nullptr;
    galactic::GalacticSim* g = gm ? gm->sim() : nullptr;
    CHECK(g != nullptr);
    if (!g) return;
    const int32_t me = s.local_player();
    PlanetIndex home = kInvalidPlanet;
    for (PlanetIndex i = 0; i < g->planets().size(); ++i)
        if (i < g->map().planets.name.size() && g->map().planets.name[i] == "Corellia") home = i;
    CHECK(home != kInvalidPlanet && g->planets()[home].owner == me);
    if (home == kInvalidPlanet) return;
    for (int i = 0; i < 3; ++i) s.tick();
    uint32_t type = galactic::kNoIndex;
    for (const uint32_t t : g->buildable(home, me))
        if (g->can_enqueue(me, home, t) == commands::RejectReason::None && g->queue_kind(t) >= 0) {
            type = t;
            break;
        }
    CHECK(type != galactic::kNoIndex);
    if (type == galactic::kNoIndex) return;
    const uint32_t q = static_cast<uint32_t>(g->queue_kind(type));
    const int32_t cost = g->build_cost_for(me, home, type);
    g->add_credits(me, static_cast<float>(3 * cost), false);  // room for the buys
    const bool payg = g->pays_as_you_go(me);
    CHECK(s.set_paused(true) && s.pause_requested() && !s.paused() && !s.set_paused(true));
    CHECK(s.tick() && s.paused() && !s.stopped());
    const float credits = g->credits(me);
    const size_t real = g->queue_of(home, q).size();
    const int32_t frame = g->frame(), day = g->galactic_day();
    const auto home_id = static_cast<uint32_t>(g->store().id(g->planets()[home].object));
    const auto queued = [&] {
        for (const ui::GalacticBuildOption& o : game::galactic_build_options(*g, me, home, {}))
            if (o.type_index == type) return o.queued;
        return 0u;
    };
    const uint32_t before = queued();
    const commands::EventData buy = commands::ev::production(static_cast<uint16_t>(type), home_id);
    CHECK(s.submit(buy).ok() && s.submit(buy).ok() && s.tick());
    CHECK(g->queue_of(home, q).size() == real + 2 && queued() == before + 2);
    CHECK(g->credits(me) == (payg ? credits : credits - 2.0f * static_cast<float>(cost)));
    CHECK(s.submit(commands::ev::production(static_cast<uint16_t>(type), home_id, true, static_cast<uint8_t>(q), static_cast<uint8_t>(real + 1))).ok());
    for (int i = 0; i < 60; ++i) CHECK(s.tick());
    CHECK(g->queue_of(home, q).size() == real + 1 && g->credits(me) == (payg ? credits : credits - static_cast<float>(cost)));
    CHECK(g->frame() == frame && g->galactic_day() == day);  // the campaign stood still
    CHECK(s.set_paused(false) && s.tick() && !s.paused() && s.tick() && g->frame() > frame);
    for (int i = 0; i < 30; ++i) s.tick();
    const uint64_t ticks = s.ticks();
    std::printf("paused production (real data): two %s and a cancel ran while paused (credits %.0f)\n", g->rules().types[type].name.c_str(),
                static_cast<double>(credits));
    StateHasher live, again;
    g->hash_state(live);
    game::GameSession r(data, js, spec);
    CHECK(r.start(nullptr, &rec, nullptr));
    if (!r.started()) return;
    for (int i = 0; i < 3; ++i) r.tick();
    r.host().galactic_mode()->sim()->add_credits(me, static_cast<float>(3 * cost), false);  // not a command: not recorded
    while (r.ticks() < ticks && r.tick()) {
    }
    CHECK(r.ticks() == ticks && r.galaxy());
    if (r.galaxy()) r.galaxy()->hash_state(again);
    CHECK(live.digest() == again.digest());
}
#endif

void tactical_hud_feed_test(const game::GameData& data, const game::SessionSpec& spec) {
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    game::GameSession s(data, js, spec);
    CHECK(s.start(nullptr, nullptr, nullptr));
    if (!s.started()) return;
    home_base_setup(s);
    uint64_t asked = 0;
    for (uint64_t t = 0; t < 4000 && !s.in_battle(); ++t) {
        if (s.battle_choice_pending()) {
            if (asked == 0) asked = t;
            if (t >= asked + 10) (void)s.choose_battle(galactic::BattleChoice::Fight);
        }
        s.tick();
    }
    CHECK(s.in_battle());
    if (!s.in_battle()) return;
    const int32_t me = s.local_player();
    const objects::ObjectStore& store = s.host().modes().top_tactical()->primary();
    std::vector<game::HudObject> objs;
    auto snapshot = [&] {
        objs.clear();
        for (const objects::ObjectHandle h : store.all_objects())
            if (store.alive(h)) objs.push_back({static_cast<uint32_t>(store.id(h)), static_cast<uint32_t>(store.type(h)), store.owner(h), store.position(h)});
        std::sort(objs.begin(), objs.end(), [](const game::HudObject& a, const game::HudObject& b) { return a.id < b.id; });
    };
    snapshot();
    const sim::TacticalBattle* b = s.battle();
    std::vector<uint32_t> mine;
    uint32_t enemy = 0;
    int32_t enemy_owner = -1;
    for (const objects::ObjectId id : b->movement().unit_ids()) {
        const objects::ObjectHandle h = store.find(id);
        if (!store.alive(h)) continue;
        if (store.owner(h) == me) {
            mine.push_back(static_cast<uint32_t>(id));
        } else if (enemy == 0 && b->combat().has_unit(id)) {
            enemy = static_cast<uint32_t>(id);
            enemy_owner = store.owner(h);
        }
    }
    std::sort(mine.begin(), mine.end());
    CHECK(mine.size() == 3 && enemy != 0);
    const ui::HudConstants consts;
    game::TacticalHudView v;
    v.local_player = me;
    v.space = true;
    v.view_active = true;
    v.objects = objs;
    v.selection = mine;
    v.types = &data.types;
    v.faction_icon = game::space_weapon_faction_icon("Rebel");
    v.standalone = true;
    game::TacticalHudCopy copy;
    game::TacticalHudReader reader;
    game::TacticalHudExtra extra;
    extra.galaxy = s.galaxy();
    game::TacticalHudStaticInfo info;
    info.standalone = info.beacon_ready = true;
    info.types = &data.types;
    std::vector<std::string> space_blobs, land_blobs, garrison_blobs;
    for (const auto& player : s.galaxy()->players()) {
        const auto& faction = s.galaxy()->rules().factions[player.faction];
        space_blobs.push_back(faction.space_selection_blob);
        land_blobs.push_back(faction.land_selection_blob);
        garrison_blobs.push_back(faction.land_garrison_selection_blob);
    }
    info.space_selection_blobs = space_blobs;
    info.land_selection_blobs = land_blobs;
    info.land_garrison_selection_blobs = garrison_blobs;
    auto frame = [&](const sim::TacticalBattle* battle) {
        ui::TacticalHudFrame hf;
        if (battle) {
            const sim::LiveBattleReadView view(*battle);
            copy.capture(s.host().frame(), view, &store, v, {}, &extra);
            reader.fill_full(copy, consts, info, {}, hf);
        } else reader.fill_full(game::TacticalHudCopy{}, consts, info, {}, hf);
        return hf;
    };
    {  // the human ships: guns and engines; the command bar has the held frigate and the cap
        const ui::TacticalHudFrame hf = frame(b);
        CHECK(hf.order_buttons.can_attack && hf.order_buttons.can_move && !hf.order_buttons.controls_locked);
        CHECK(hf.command_buttons.present && hf.command_buttons.reinforce_count == 1 && hf.command_buttons.beacon_enabled);
        CHECK(hf.command_buttons.pop_cap == 5 && hf.command_buttons.pop_used > 0 && hf.command_buttons.pop_used <= 5);
        CHECK(hf.pop_cap == 5 && hf.pop == hf.command_buttons.pop_used && hf.credits >= 0);
        // space, no special weapon: the faction's icon (Rebel 0), disabled with a full dial; pb_switch and the Death Star
        // switch driven but hidden (a space battle; not the Empire)
        CHECK(hf.bombing_run.present && hf.bombing_run.icon == 0 && hf.bombing_run.disabled && hf.bombing_run.dial == 1.0f);
        CHECK(hf.bombard.present && !hf.bombard.shown && hf.tsw.present && !hf.tsw.shown);
        CHECK(hf.world.hostile && hf.world.hostile(enemy_owner) && !hf.world.hostile(me) && !hf.world.hostile(-1));
        // #1081 (0x33e4d0 / 0x33e6f0 [H]): a flagged land object takes Land_Mode_Garrison_Selection_Blob_Material_Name;
        // space ignores the flag (Space_Mode_Garrison_ is retail-unused).
        CHECK(hf.world.selection_material && hf.world.selection_material(me, true, false, false) == "Selection_Rebel_Land" &&
              hf.world.selection_material(me, true, false, true) == "Selection_Garrison_Land" &&
              hf.world.selection_material(me, false, false, true) == "Selection_Rebel_Space");
        CHECK(!hf.fleet_groups_on && hf.wings.size() == 2 && hf.wings[0].squadrons == 0);  // no squadrons in this battle
        CHECK(hf.waypoints.empty() && hf.order_queues.empty());  // nobody moving
        std::vector<ui::HudReinforcement> pad;
        CHECK(hf.providers.reinforcements);
        if (hf.providers.reinforcements) hf.providers.reinforcements(pad);
        CHECK(pad.size() == 1 && pad[0].count >= 1);
    }
    {  // #2403: SET_TUTORIAL_PLAYER can switch on simplified colours on a paused tick.
        const auto before = copy.clone_immutable();
        extra.tutorial_player = true;
        frame(b);
        CHECK(!before->meta().tutorial_player && copy.clone_immutable()->meta().tutorial_player);
        extra.tutorial_player = false;
        frame(b);
        CHECK(!copy.meta().tutorial_player);
    }
    {  // an enemy-only selection enables nothing; the story lock disables everything
        const uint32_t only_enemy[] = {enemy};
        v.selection = only_enemy;
        const ui::TacticalHudFrame e = frame(b);
        CHECK(!e.order_buttons.can_attack && !e.order_buttons.can_move);
        v.selection = mine;
        v.controls_locked = true;
        const ui::TacticalHudFrame l = frame(b);
        CHECK(l.order_buttons.controls_locked && !l.order_buttons.can_attack && l.command_buttons.controls_locked);
        CHECK(!l.command_buttons.reinforce_enabled);
        v.controls_locked = false;
    }
    {  // no battle: only the view parts
        const ui::TacticalHudFrame n = frame(nullptr);
        CHECK(!n.command_buttons.present && !n.order_buttons.can_attack && !n.bombing_run.present && n.sidebar == nullptr);
    }
    // A move: the path line (Show Unit Path Lines) runs from the ship to its goal; without path lines a plain move draws none.
    CHECK(s.submit(commands::ev::select({mine[0]})).ok());
    CHECK(s.submit(commands::ev::move_to_position(1500.0f, -1200.0f, 0.0f)).ok());
    for (int i = 0; i < 3; ++i) s.tick();
    b = s.battle();
    CHECK(b != nullptr);
    if (!b) return;
    snapshot();
    v.objects = objs;
    const uint32_t mover[] = {mine[0]};
    v.selection = mover;
    CHECK(frame(b).waypoints.empty());
    v.show_path_lines = true;
    const ui::TacticalHudFrame p = frame(b);
    size_t lines = 0;
    for (const ui::HudWaypointLine& l : p.waypoints) {
        ++lines;
        CHECK(l.points.size() > 1 && std::fabs(l.points.back().x - 1500.0f) < 1.0f && std::fabs(l.points.back().y + 1200.0f) < 1.0f);
    }
    CHECK(lines == 1);
    std::printf("tactical hud feed: %zu own ships, %u held, path lines %zu\n", mine.size(), 1u, lines);
}

// #803 game::plan_hud_action, one case per action kind: the commands it sends (with App::submit's voice flag) and the
// host requests it asks for, under the screen / lock / preview gates. Then the galaxy reads on a running session and
// the #645 reinforcement-pad group cycle in a fleet-groups battle.
template <class R>
std::optional<R> only_request(const game::HudActionPlan& p) {  // a copy: the plans below are temporaries
    if (p.commands.empty() && p.requests.size() == 1)
        if (const R* r = std::get_if<R>(&p.requests[0])) return *r;
    return std::nullopt;
}
bool plans_nothing(const game::HudActionPlan& p) { return p.commands.empty() && p.requests.empty(); }
bool only_command(const game::HudActionPlan& p, const commands::EventData& e, bool voice = true) {
    return p.requests.empty() && p.commands.size() == 1 && p.commands[0].event == e && p.commands[0].voice == voice;
}

void hud_actions_test(const game::GameData& data, game::SessionSpec spec) {
    using namespace ui::hud_act;
    namespace hr = game::host_req;
    using CB = ui::CommandButton;
    using ui::HudAction;
    game::HudActionContext c;  // the battle screen of a running session, two units selected
    const uint32_t sel[] = {11, 12};
    c.battle = true;
    c.session = true;
    c.local_player = 0;
    c.selection = sel;
    const auto plan = [&](HudAction a) { return game::plan_hud_action(a, c); };
    const auto button = [&](CB id, ui::Button b = ui::Button::Left) { return plan(HudAction(ButtonPress{id, b})); };
    // The component names, resolved once by the HUD: tactical c_ / b_ names and the switches in any case, the rest exact.
    CHECK(ui::command_button_of("c_button04") == CB::Stop && ui::command_button_of("C_BUTTON00") == CB::AttackToggle);
    CHECK(ui::command_button_of("PB_Switch") == CB::Bombard && ui::command_button_of("b_beacon_t") == CB::Beacon);
    CHECK(ui::command_button_of("b_option_t") == CB::OptionsMenu && ui::command_button_of("B_OPTION_T") == CB::Other);
    CHECK(ui::command_button_of("b_story_arc_g") == CB::StoryArc && ui::command_button_of("radar") == CB::Other);
    CHECK(ui::command_button_of("b_story_arc_t") == CB::Objectives);
    {  // ButtonPress
        CHECK(only_request<hr::OpenPauseMenu>(button(CB::OptionsMenu)));
        auto t = only_request<hr::MoveToggle>(button(CB::AttackToggle));
        CHECK(t && t->toggle == ui::MoveToggle::Attack && t->exclusive);
        t = only_request<hr::MoveToggle>(button(CB::MoveToggle));
        CHECK(t && t->toggle == ui::MoveToggle::Move && t->exclusive);
        t = only_request<hr::MoveToggle>(button(CB::AttackMoveToggle));
        CHECK(t && t->toggle == ui::MoveToggle::AttackMove && !t->exclusive);
        t = only_request<hr::MoveToggle>(button(CB::WaypointToggle));
        CHECK(t && t->toggle == ui::MoveToggle::Waypoint && !t->exclusive);
        t = only_request<hr::MoveToggle>(button(CB::GuardToggle));
        CHECK(t && t->toggle == ui::MoveToggle::GuardMove && !t->exclusive);
        CHECK(only_command(button(CB::Stop), commands::ev::stop()));
        CHECK(only_request<hr::ToggleReinforcementList>(button(CB::Reinforcement)));
        CHECK(only_request<hr::MovieModeButton>(button(CB::MovieMode)) && only_request<hr::BeaconButton>(button(CB::Beacon)));
        CHECK(only_request<hr::OpenDroidLog>(button(CB::DroidHelp)));
        CHECK(only_request<hr::ToggleObjectives>(button(CB::Objectives)));  // #2180
        CHECK(only_request<hr::BombingToggle>(button(CB::SpecialWeapon)) && plans_nothing(button(CB::SpecialWeapon, ui::Button::Right)));
        CHECK(only_request<hr::BombardToggle>(button(CB::Bombard)) && plans_nothing(button(CB::DeathStar)));
        c.space = true;
        CHECK(only_request<hr::SpaceWeaponToggle>(button(CB::SpecialWeapon)) && only_request<hr::TswPress>(button(CB::DeathStar)));
        CHECK(plans_nothing(button(CB::Bombard)));
        CHECK(only_request<hr::ToggleFleetCohesion>(plan(HudAction(FleetCohesionToggle{}))));  // #157 the cohesion line
        c.space = false;
        CHECK(plans_nothing(plan(HudAction(FleetCohesionToggle{}))));  // land: no cohesion
        CHECK(only_request<hr::TogglePlanetMap>(button(CB::AdvancedPlanetary)) && only_request<hr::OpenStorySummary>(button(CB::StoryArc)));
        auto back = only_request<hr::BackOrZoomOut>(button(CB::BackButton));
        auto zoom = only_request<hr::BackOrZoomOut>(button(CB::ZoomAdvMap));
        CHECK(back && !back->zoom && zoom && zoom->zoom);
        CHECK(only_request<hr::ToggleFastForward>(button(CB::FastForward)) && plans_nothing(button(CB::Other)));
        c.selection = {};
        CHECK(plans_nothing(button(CB::Stop)));  // as the Stop key: nothing to stop
        c.selection = sel;
        c.battle = false;  // off the battle screen the battle's buttons do nothing; the menu still opens
        for (const CB id : {CB::AttackToggle, CB::MoveToggle, CB::Stop, CB::Reinforcement, CB::Beacon, CB::SpecialWeapon, CB::Bombard})
            CHECK(plans_nothing(button(id)));
        CHECK(only_request<hr::OpenPauseMenu>(button(CB::OptionsMenu)));
        c.battle = true;
        c.session = false;
        CHECK(plans_nothing(button(CB::FastForward)));
        c.session = true;
    }
    {  // the ability pick, the reinforcement drop, the radar
        auto t = only_request<hr::BeginTargeting>(plan(HudAction(BeginAbilityTargeting{.ability_type = 30, .users = {11}, .queued = true})));
        CHECK(t && t->targeting.ability_type == 30 && t->targeting.users == std::vector<uint32_t>{11} && t->targeting.queued);
        auto r = only_request<hr::BeginReinforcement>(plan(HudAction(BeginReinforcement{555})));
        CHECK(r && r->reserve == 555);
        auto j = only_request<hr::CameraLook>(plan(HudAction(RadarCameraJump{250.0f, -500.0f})));
        CHECK(j && !j->galactic && j->x == 250.0f && j->y == -500.0f);
        c.battle = false;
        c.galactic = true;
        CHECK(plans_nothing(plan(HudAction(BeginAbilityTargeting{.ability_type = 30, .users = {11}}))));
        {  // #1048: the galactic jump, then the host's close-up / planet map follow-up; no galaxy: no selection
            const game::HudActionPlan p = plan(HudAction(RadarCameraJump{10.0f, 20.0f, 77}));
            const auto* look = p.requests.size() == 2 ? std::get_if<hr::CameraLook>(&p.requests[0]) : nullptr;
            CHECK(p.commands.empty() && look && look->galactic && look->x == 10.0f &&
                  std::holds_alternative<hr::RadarClickDone>(p.requests[1]));
        }
        c.galactic_camera_locked = true;  // SCROLL_LOCK
        CHECK(plans_nothing(plan(HudAction(RadarCameraJump{10.0f, 20.0f}))));
        c.galactic_camera_locked = false;
        c.galactic = false;
        c.battle = true;
    }
    {  // the galactic pads and panels without a galaxy: a fleet selection, the planet info, the battle prompt
        auto s = only_request<hr::SetSelection>(plan(HudAction(GalacticSelect{{902}})));
        CHECK(s && s->ids == std::vector<uint32_t>{902});
        auto p = only_request<hr::OpenPlanetInfo>(plan(HudAction(PlanetInfo{101})));
        CHECK(p && p->planet == 101);
        auto b = only_request<hr::AnswerBattle>(plan(HudAction(BattleBegin{})));
        auto a = only_request<hr::AnswerBattle>(plan(HudAction(BattleAutoResolve{})));
        CHECK(b && !b->auto_resolve && a && a->auto_resolve);
        CHECK(only_request<hr::BuildRefused>(plan(HudAction(BuildRefused{1, 60}))));
        CHECK(plans_nothing(plan(HudAction(Rename{9002, false}))));  // the organiser is the galaxy's
        CHECK(plans_nothing(plan(HudAction(HeroFocusPlanet{4002, 7002}))) && plans_nothing(plan(HudAction(HeroZoomPlanet{4002, 7002}))));
        auto d = only_request<hr::ActivateSpecialFleet>(plan(HudAction(FleetAbilityDrop{960, 100})));
        CHECK(d && d->fleet == 960 && d->planet == 100);
        auto cl = only_request<hr::ClosePanel>(plan(HudAction(PanelClose{"market_frame"})));
        CHECK(cl && cl->shell == "market_frame");
    }
    {  // the P4 panels: only in a session, never from the smoke's preview panel
        auto m = only_request<hr::BuyBlackMarket>(plan(HudAction(BlackMarketBuy{301, 0, 555})));
        auto sb = only_request<hr::Sabotage>(plan(HudAction(SabotageTarget{8002, 556})));
        auto co = only_request<hr::Corrupt>(plan(HudAction(CorruptionChoice{557, 1})));
        CHECK(m && m->item == 301 && sb && sb->target == 8002 && co && co->type == 1);
        CHECK(only_request<hr::Hack>(plan(HudAction(HackConfirm{9001, 600}))));
        CHECK(plans_nothing(plan(HudAction(CorruptionChoice{557, 8}))) && plans_nothing(plan(HudAction(CorruptionChoice{557, -1}))));
        c.panel_preview = true;
        CHECK(plans_nothing(plan(HudAction(BlackMarketBuy{301, 0, 555}))) && plans_nothing(plan(HudAction(SabotageTarget{8002, 556}))) &&
              plans_nothing(plan(HudAction(CorruptionChoice{557, 1}))) && plans_nothing(plan(HudAction(HackConfirm{9001, 600}))));
        c.panel_preview = false;
        c.session = false;
        CHECK(plans_nothing(plan(HudAction(BlackMarketBuy{301, 0, 555}))) && plans_nothing(plan(HudAction(HackConfirm{9001, 600}))));
        c.session = true;
        CHECK(plans_nothing(plan(HudAction(ResumeGame{}))));  // not paused
        c.pause_requested = true;
        CHECK(only_request<hr::TogglePause>(plan(HudAction(ResumeGame{}))));
        c.pause_requested = false;
    }
    {  // the tactical sidebar: heroes, buy / cancel, wings, fleet group tabs
        CHECK(only_command(plan(HudAction(HeroSelect{4002})), commands::ev::select({4002})) && plans_nothing(plan(HudAction(HeroSelect{0}))));
        const std::vector<game::HudObject> objs = {{20, 5, 0, {1.0f, 2.0f, 3.0f}}, {21, 5, 0, {}}, {22, 5, 1, {}}, {23, 6, 0, {}}};
        c.objects = objs;
        c.view_active = true;
        game::HudActionPlan g = plan(HudAction(HeroSelectGroup{20, 0}));  // by type: the own objects of the hero's type
        const hr::CameraJump* at = g.requests.size() == 1 ? std::get_if<hr::CameraJump>(&g.requests[0]) : nullptr;
        CHECK(g.commands.size() == 1 && g.commands[0].event == commands::ev::select({20, 21}) && at && at->at.x == 1.0f && at->at.z == 3.0f);
        g = plan(HudAction(HeroSelectGroup{20, 77}));  // its container
        CHECK(g.commands.size() == 1 && g.commands[0].event == commands::ev::select({77}) && g.requests.size() == 1);
        CHECK(plans_nothing(plan(HudAction(HeroSelectGroup{99, 0}))));  // not drawn
        c.view_active = false;
        CHECK(plans_nothing(plan(HudAction(HeroSelectGroup{20, 0}))));
        c.objects = {};
        CHECK(only_command(plan(HudAction(TacticalBuy{777, 41})), commands::ev::production(41, 777)));
        CHECK(plans_nothing(plan(HudAction(TacticalBuy{0, 41}))));
        CHECK(only_command(plan(HudAction(TacticalCancel{900, 33, 0, 1})), commands::ev::production(33, 900, true, 0, 1)));
        auto w = only_request<hr::SelectWing>(plan(HudAction(WingSelect{1, {}, true, false})));
        CHECK(w && w->wing == 1 && w->add && !w->centre_only && plans_nothing(plan(HudAction(WingSelect{-1}))));
        auto f = only_request<hr::OpenFleetGroupRename>(plan(HudAction(FleetGroupRename{7, "Vanguard"})));
        CHECK(f && f->group == 7 && f->name == "Vanguard" && plans_nothing(plan(HudAction(FleetGroupRename{0, "x"}))));
        c.battle = false;
        CHECK(plans_nothing(plan(HudAction(TacticalBuy{777, 41}))) && plans_nothing(plan(HudAction(TacticalCancel{900, 33, 0, 1}))) &&
              plans_nothing(plan(HudAction(HeroSelect{4002}))) && plans_nothing(plan(HudAction(FleetGroupRename{7, "Vanguard"}))));
        c.battle = true;
    }
    // A running session: the galaxy's planets, then its battle with fleet groups on.
    spec.fleet_groups = true;
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    game::GameSession s(data, js, spec);
    commands::CommandRecording rec;
    std::vector<std::string> diag;
    CHECK(game::enter_game_session(s, rec, nullptr, {}, diag));
    if (!s.started() || !s.galaxy()) return;
    home_base_setup(s);
    {
        const galactic::GalacticSim& g = *s.galaxy();
        CHECK(!g.planets().empty());
        if (g.planets().empty()) return;
        const auto planet = static_cast<uint32_t>(g.store().id(g.planets()[0].object));
        game::HudActionContext gc;
        gc.galactic = true;
        gc.session = true;
        gc.local_player = s.local_player();
        gc.galaxy = &g;
        // the land-forces pad names its planet: select the planet and no fleet
        game::HudActionPlan p = game::plan_hud_action(HudAction(GalacticSelect{{planet}}), gc);
        const auto* sp = p.requests.size() == 2 ? std::get_if<hr::SelectPlanet>(&p.requests[0]) : nullptr;
        const auto* ss = p.requests.size() == 2 ? std::get_if<hr::SetSelection>(&p.requests[1]) : nullptr;
        CHECK(p.commands.empty() && sp && sp->planet == planet && ss && ss->ids.empty());
        p = game::plan_hud_action(HudAction(HeroFocusPlanet{4002, planet}), gc);
        const auto* look = p.requests.size() == 2 ? std::get_if<hr::CameraLook>(&p.requests[0]) : nullptr;
        sp = p.requests.size() == 2 ? std::get_if<hr::SelectPlanet>(&p.requests[1]) : nullptr;
        CHECK(look && look->galactic && look->x == g.planets()[0].position.x && look->y == g.planets()[0].position.y && sp && sp->planet == planet);
        CHECK(only_request<hr::ZoomPlanet>(game::plan_hud_action(HudAction(HeroZoomPlanet{4002, planet}), gc)));
        CHECK(plans_nothing(game::plan_hud_action(HudAction(HeroFocusPlanet{4002, 0xFFFFFF0u}), gc)));  // no such planet
        {  // #1048 (g_radar_blip 0x346a10 [H]): a blip click selects its planet when revealed, then jumps and follows up
            size_t shown = 0, hidden = 0;
            for (size_t i = 0; i < g.planets().size(); ++i) {
                if (!g.planets()[i].is_planet || !g.store().alive(g.planets()[i].object)) continue;
                const auto id = static_cast<uint32_t>(g.store().id(g.planets()[i].object));
                const bool revealed = g.planet_revealed_raw(static_cast<PlanetIndex>(i));
                p = game::plan_hud_action(HudAction(RadarCameraJump{1.0f, 2.0f, id}), gc);
                const size_t n = revealed ? 4u : 2u;
                CHECK(p.commands.empty() && p.requests.size() == n);
                if (p.requests.size() != n) continue;
                if (revealed) {
                    sp = std::get_if<hr::SelectPlanet>(&p.requests[0]);
                    CHECK(sp && sp->planet == id && std::holds_alternative<hr::SetSelection>(p.requests[1]));
                }
                CHECK(std::holds_alternative<hr::CameraLook>(p.requests[n - 2]) && std::holds_alternative<hr::RadarClickDone>(p.requests[n - 1]));
                ++(revealed ? shown : hidden);
            }
            std::printf("radar blip clicks: %zu revealed planets selected, %zu unrevealed not\n", shown, hidden);
            CHECK(shown > 0);
            CHECK(game::plan_hud_action(HudAction(RadarCameraJump{1.0f, 2.0f, 0xFFFFFF0u}), gc).requests.size() == 2);  // no such planet
        }
        auto rn = only_request<hr::OpenRename>(game::plan_hud_action(HudAction(Rename{900, true}), gc));
        CHECK(rn && rn->object == 900 && rn->fleet);
        gc.controls_locked = true;  // story LOCK_CONTROLS
        CHECK(plans_nothing(game::plan_hud_action(HudAction(HeroFocusPlanet{4002, planet}), gc)));
    }
    uint64_t asked = 0;
    for (uint64_t t = 0; t < 4000 && !s.in_battle(); ++t) {
        if (s.battle_choice_pending()) {
            if (asked == 0) asked = t;
            if (t >= asked + 10) (void)s.choose_battle(galactic::BattleChoice::Fight);
        }
        s.tick();
    }
    CHECK(s.in_battle());
    const sim::TacticalBattle* b = s.battle();
    if (!b) return;
    const int32_t me = s.local_player();
    CHECK(b->fleet_groups_enabled() && !b->reserves(me).empty());
    if (!b->fleet_groups_enabled() || b->reserves(me).empty()) return;
    const auto reserve = static_cast<uint32_t>(b->reserves(me).front().galactic_id);
    // #1774: replay an old group pick and bring in that reserve after a loss frees space.
    const auto& groups = b->fleet_groups().groups();
    const auto own = std::find_if(groups.begin(), groups.end(), [me](const auto& g) { return g.owner == me && !g.members.empty(); });
    CHECK(own != groups.end());
    if (own == groups.end()) return;
    const uint16_t picked = own->id;
    CHECK(s.submit(commands::fleet_order::assign_reserve(picked, reserve)).ok());
    for (int i = 0; i < 3; ++i) s.tick();
    CHECK(s.battle() && s.battle()->fleet_groups().reserve_assignment(reserve) == picked);
    for (int i = 0; i < 2400 && s.battle() && !s.order_stats().reinforcements; ++i) {
        if (i % 20 == 0) {
            for (const auto& g : s.battle()->fleet_groups().groups()) {
                if (g.owner != me || g.members.empty()) continue;
                const auto id = g.members.front().id;
                if (!s.battle()->movement().has_unit(id)) continue;
                const auto pos = s.battle()->movement().view(id).pos;
                commands::EventData drop(commands::EventType::Reinforce);
                drop.set("unit", reserve).set_f("x", pos.x).set_f("y", pos.y + 300.0f);
                CHECK(s.submit(std::move(drop)).ok());
                break;
            }
        }
        s.tick();
    }
    CHECK(s.order_stats().reinforcements == 1);
    const auto view = sim::live_battle_view(s.battle());
    const auto* mode = s.host().modes().top_tactical();
    CHECK(view && mode);
    if (!view || !mode) return;
    const auto& store = mode->primary();
    bool found = false;
    for (auto h : store.all_objects()) {
        if (!store.alive(h) || view->galactic_unit(store.id(h)) != static_cast<objects::ObjectId>(reserve)) continue;
        found = true;
        CHECK(!view->fleet_group_of(store.id(h)));
    }
    CHECK(found && view->fleet_reserve_assignment(reserve) == commands::kAssignDefault);
    RunResult replay;
    replay_run(data, spec, rec, s.ticks(), 4, replay, nullptr, true);
    const auto& live = s.host().crc_log();
    CHECK(!live.records.empty() && live.records.size() == replay.crc.records.size() && !first_divergence(live, replay.crc).diverged);
}

// HUD_GAPS feeds (hud_feeds.hpp): day pips (§4), hard-point type names / placement (§1), galactic hero roster (§3.2)
// on a running session galaxy.
void hud_feeds_test(const game::GameData& data, const game::SessionSpec& spec) {
    // ui4 t11 (P4_SIM_SYSTEMS §2.7.2): a shown advisor line's Droid Log rows - "Day N", the text, the separator.
    {
        const std::vector<std::u32string> r = game::droid_log_rows(U"Day ##0", 12, U"Enemy fleet approaching Kuat", U"____");
        CHECK(r.size() == 3 && r[0] == U"Day 12" && r[1] == U"Enemy fleet approaching Kuat" && r[2] == U"____");
        CHECK(game::droid_log_rows(U"", 3, U"x", U"-")[0] == U"3");
    }
    // ui4 t04 (GALACTIC_PLANET_MAP §4.1): marker classes, first match wins.
    {
        using MC = game::MapMarkerClass;
        CHECK(game::classify_map_marker("Out Base Special Structure Position", true) == MC::Out);
        CHECK(game::classify_map_marker("IN BASE SPECIAL STRUCTURE POSITION", false) == MC::In);
        CHECK(game::classify_map_marker("Defending Forces Position", false) == MC::Defender);
        CHECK(game::classify_map_marker("Reinforcement_Point_Plus10_cap", true) == MC::Specific);
        CHECK(game::classify_map_marker("reinforcement_point_plus10_cap", false) == MC::Reinforcement);
        CHECK(game::classify_map_marker("Garrison_Bunker_Capturable", false) == MC::Bunker);
        CHECK(game::classify_map_marker("Skirmish_Build_Pad", false) == MC::BuildPad);
        CHECK(game::classify_map_marker("Attacker Entry Position", false) == MC::None);
    }
    // §4.2 pad groups, §4.4 structures, §4.5 units, §5 orbit stacks.
    {
        using MC = game::MapMarkerClass;
        std::vector<game::PlanetMapMarker> m;
        auto add = [&](int32_t id, MC c, std::vector<uint32_t> spec = {}) { m.push_back({id, c, 0.1f * static_cast<float>(id), 0.5f, std::move(spec)}); };
        add(1, MC::Out);
        add(2, MC::Specific, {50});
        add(3, MC::In);
        add(4, MC::Defender);
        add(5, MC::BuildPad);
        add(6, MC::Bunker);
        add(7, MC::Reinforcement);
        add(8, MC::Specific, {60});
        add(9, MC::Specific, {70});
        add(10, MC::In);
        add(11, MC::Defender);
        for (int32_t k = 0; k < 12; ++k) add(100 + k, MC::Defender);  // past unit_pad09: dropped
        std::vector<game::PlanetMapPad> pads = game::planet_map_pads(m);
        auto pad = [&](game::MapPadGroup g, int32_t index) -> const game::PlanetMapPad* {
            for (const game::PlanetMapPad& p : pads)
                if (p.group == g && p.index == index) return &p;
            return nullptr;
        };
        using G = game::MapPadGroup;
        // build_pad00.. = In (3, 10), Specific (2, 8, 9), Out (1); 33 = reinforcement; 40 = bunker, 41 = build pad.
        CHECK(pad(G::Build, 0) && pad(G::Build, 0)->marker == 3 && pad(G::Build, 0)->tag == 1);
        CHECK(pad(G::Build, 1)->marker == 10 && pad(G::Build, 2)->marker == 2 && pad(G::Build, 2)->tag == 3);
        CHECK(pad(G::Build, 4)->marker == 9 && pad(G::Build, 5)->marker == 1 && pad(G::Build, 5)->tag == 1);
        CHECK(pad(G::Build, 6) == nullptr && pad(G::Build, 33)->marker == 7 && pad(G::Build, 33)->tag == 0);
        CHECK(pad(G::Build, 40)->marker == 6 && pad(G::Build, 41)->marker == 5);
        // §4.6 (#1024): only In / Out build pads (tag 1) and unit pads draw their blank among 00..32; a Specific pad (tag 3)
        // does not; the reinforce / bunker / build-pad pads keep theirs.
        CHECK(game::map_pad_draws_blank(*pad(G::Build, 0)) && game::map_pad_draws_blank(*pad(G::Build, 5)));
        CHECK(!game::map_pad_draws_blank(*pad(G::Build, 2)) && !game::map_pad_draws_blank(*pad(G::Build, 4)));
        CHECK(game::map_pad_draws_blank(*pad(G::Build, 33)) && game::map_pad_draws_blank(*pad(G::Build, 40)) &&
              game::map_pad_draws_blank(*pad(G::Unit, 0)));
        // #1001 (§1.3): the open map's per-frame close test. Another planet selected: close and zoom out of the close-up;
        // the close-up ending, the selection clearing or the planet no longer allowed: close only.
        {
            const game::MapCloseStep keep = game::planet_map_close_step(true, 7, 7, true);
            const game::MapCloseStep other = game::planet_map_close_step(true, 8, 7, true);
            const game::MapCloseStep cleared = game::planet_map_close_step(true, 0, 7, true);
            const game::MapCloseStep out = game::planet_map_close_step(false, 7, 7, true);
            const game::MapCloseStep hidden = game::planet_map_close_step(true, 7, 7, false);
            CHECK(!keep.close && !keep.zoom_out && other.close && other.zoom_out);
            CHECK(cleared.close && !cleared.zoom_out && out.close && !out.zoom_out && hidden.close && !hidden.zoom_out);
            CHECK(!game::planet_map_close_step(false, 8, 7, true).zoom_out);  // already zooming out: once
        }
        // #1029 (0x3e83a0): the organiser's land picture = Zoomed_Terrain_Index, 8 (no ground) on a destroyed planet.
        CHECK(game::organiser_land_art(6, false) == 6 && game::organiser_land_art(0, false) == 0);
        CHECK(game::organiser_land_art(6, true) == game::kOrganiserNoGround);
        // #1070: the land picture dims (alpha 0.25) unless the ground forces are seen.
        CHECK(game::organiser_land_alpha(true, false) == 1.0f && game::organiser_land_alpha(false, true) == 1.0f);
        CHECK(game::organiser_land_alpha(false, false) == 0.25f);
        CHECK(pad(G::Unit, 0)->marker == 4 && pad(G::Unit, 1)->marker == 11 && pad(G::Unit, 9)->marker == 107 && pad(G::Unit, 10) == nullptr);
        // Structures: type 70 places itself at every Specific marker listing 60; type 50 (dimmed, shield 400) on marker 2;
        // additional 50 again finds no free pad; in-base structure 20 remembers marker 10; 21 takes the first free In pad;
        // 22 is out-base; 23 out-base too: Out is full (one pad) so it falls over to the In group - also full: not shown.
        std::vector<game::PlanetMapStructure> st(6);
        st[0] = {900, 70, 0, -1, 60, {}};
        st[1] = {901, 50, 1, -1, game::kNoMapType, {50}};
        st[2] = {902, 20, 1, 10, game::kNoMapType, {}};
        st[3] = {903, 21, 1, -1, game::kNoMapType, {}};
        st[4] = {904, 22, 2, -1, game::kNoMapType, {}};
        st[5] = {905, 23, 2, -1, game::kNoMapType, {}};
        game::place_map_structures(pads, st, [](uint32_t t) { return t == 50 ? 400.0f : 0.0f; });
        CHECK(pad(G::Build, 3)->holds_type && pad(G::Build, 3)->type == 70 && !pad(G::Build, 3)->dimmed);
        CHECK(pad(G::Build, 2)->holds_type && pad(G::Build, 2)->type == 50 && pad(G::Build, 2)->dimmed && pad(G::Build, 2)->shield_radius == 400.0f);
        CHECK(pad(G::Build, 1)->object == 902 && pad(G::Build, 0)->object == 903 && pad(G::Build, 5)->object == 904);
        CHECK(pad(G::Build, 4)->type == game::kNoMapType);
        for (const game::PlanetMapPad& p : pads) CHECK(p.object != 905);
        const uint32_t units[] = {31, 32}, utypes[] = {7, 8};
        game::place_map_units(pads, units, utypes);
        CHECK(pad(G::Unit, 0)->object == 31 && pad(G::Unit, 1)->object == 32 && pad(G::Unit, 1)->type == 8 && pad(G::Unit, 2)->object == 0);
        // ui4 t13 (§4.4 step 3, §4.5): the marker sends. Structures: 902 already remembers marker 10 (no send); 903 / 904
        // are sent their pads' markers 3 / 1. Units: 41 remembers marker 11 (unit_pad01: kept, no send), 42 remembers a
        // marker with no pad (sent -1, waits), 43 has none (unit_pad00, sent 4); the waiting 42 then takes unit_pad02 (sent
        // 100).
        {
            std::vector<game::PlanetMapPad> p2 = game::planet_map_pads(m);
            std::vector<game::MapMarkerSend> sends;
            game::place_map_structures(p2, st, {}, &sends);
            CHECK(sends.size() == 2 && sends[0].object == 903 && sends[0].marker == 3 && sends[1].object == 904 && sends[1].marker == 1);
            sends.clear();
            const uint32_t u2[] = {41, 42, 43}, t2[] = {7, 7, 8};
            const int32_t mk[] = {11, 999, -1};
            game::place_map_units(p2, u2, t2, mk, &sends);
            auto unit_pad = [&](int32_t index) {
                for (const game::PlanetMapPad& p : p2)
                    if (p.group == G::Unit && p.index == index) return p.object;
                return 0u;
            };
            CHECK(unit_pad(0) == 43 && unit_pad(1) == 41 && unit_pad(2) == 42);
            CHECK(sends.size() == 2 && sends[0].object == 43 && sends[0].marker == 4 && sends[1].object == 42 && sends[1].marker == 100);
            // Rule 5 moved the In-base structure 903 onto the Out pad (marker 1): it stays there, nothing is sent.
            std::vector<game::PlanetMapPad> p3 = game::planet_map_pads(m);
            std::vector<game::PlanetMapStructure> st3 = st;
            st3[3].marker = 1;
            sends.clear();
            game::place_map_structures(p3, st3, {}, &sends);
            CHECK(pad(G::Build, 5) && p3[5].marker == 1 && p3[5].object == 903);
            for (const game::MapMarkerSend& e : sends) CHECK(e.object != 903);
        }
        // §5: stacks per type, type-index order [port], representative = the first unit of the type.
        const game::MapOrbitUnit ou[] = {{1, 10, 9}, {2, 10, 4}, {3, 11, 9}};
        const std::vector<game::MapOrbitStack> os = game::map_orbit_stacks(ou);
        CHECK(os.size() == 2 && os[0].type == 4 && os[0].count == 1 && os[1].type == 9 && os[1].count == 2 && os[1].unit == 1 && os[1].fleet == 10);
    }
    // §4: (frame - cycle start) / cycle frames, clamped; no cycle length hides the pips.
    CHECK(game::day_cycle_fraction(0, 0, 1350) == 0.0f && game::day_cycle_fraction(675, 0, 1350) == 0.5f);
    CHECK(game::day_cycle_fraction(1350 + 135, 1350, 1350) == 0.1f && game::day_cycle_fraction(5000, 0, 1350) == 1.0f);
    CHECK(game::day_cycle_fraction(10, 0, 0) < 0.0f);
    {  // #472: the pending-battle prompt rule
        using game::battle_prompt_rule;
        constexpr bool kOptions = true, kLocked = true;
        CHECK(battle_prompt_rule(!kLocked, kOptions, ui::kAutoResolveAlways, 15.0f, false).auto_now);
        const game::BattlePromptRule never = battle_prompt_rule(!kLocked, kOptions, ui::kAutoResolveNever, 15.0f, false);
        CHECK(!never.auto_now && never.timeout_s == 0.0f);  // "never": both buttons, no timer
        const game::BattlePromptRule odds = battle_prompt_rule(!kLocked, kOptions, ui::kAutoResolveOdds, 15.0f, false);
        CHECK(!odds.auto_now && odds.timeout_s == 15.0f && odds.timeout_auto);
        CHECK(!battle_prompt_rule(!kLocked, kOptions, ui::kAutoResolveOdds, 15.0f, true).timeout_auto);  // ...ToTactical
        const game::BattlePromptRule ask = battle_prompt_rule(!kLocked, kOptions, ui::kAutoResolveAsk, 15.0f, false);
        CHECK(!ask.auto_now && ask.timeout_s == 0.0f);
        const game::BattlePromptRule no_options = battle_prompt_rule(!kLocked, !kOptions, ui::kAutoResolveAlways, 15.0f, false);
        CHECK(!no_options.auto_now && no_options.timeout_s == 0.0f);  // a load / skirmish: ask
        const game::BattlePromptRule locked = battle_prompt_rule(kLocked, kOptions, ui::kAutoResolveAlways, 15.0f, false);
        CHECK(!locked.auto_now && locked.timeout_s == 0.0f);  // the story lock: Begin only, never answered
    }
    CHECK(game::space_weapon_faction_icon("REBEL") == 0 && game::space_weapon_faction_icon("Empire") == 1 &&
          game::space_weapon_faction_icon("Underworld") == 2 && game::space_weapon_faction_icon("Pirates") == 3);
    {  // #997 (docs/re/HOLOCRON_CHART_PLAYERS.md, 0x970b0): Rebel, Empire, Underworld in that order, the first player of each.
        using V = std::vector<int32_t>;
        const std::string_view foc[] = {"Neutral", "Hutts", "EMPIRE", "Pirates", "Underworld", "rebel", "Empire"};
        CHECK((game::holocron_chart_players(foc) == V{5, 2, 4}));
        const std::string_view eaw[] = {"Rebel", "Empire", "Neutral", "Pirates"};
        CHECK((game::holocron_chart_players(eaw) == V{0, 1}));
        const std::string_view none[] = {"Neutral", "Hutts"};
        CHECK(game::holocron_chart_players(none).empty());
    }
    // 0x2ad280: the aim pointer from Special_Weapon_Target_Action_Index (stock: Ion Cannon 1, Hypervelocity Gun 0).
    CHECK(game::special_weapon_pointer_index(1) == 1 && game::special_weapon_pointer_index(0) == 0 &&
          game::special_weapon_pointer_index(-1) == 0 && game::special_weapon_pointer_index(5) == 2);
    {
        galactic::FactionRules fr;
        fr.xml_fields = {{"Bombing_Run_Shadow_Blob_Material_Name", "Bombing_Run_Empire"}, {"Bombing_Run_Blob_Size", "100.0"}};
        const game::BombingRunStyle st = game::bombing_run_style(fr);
        CHECK(st.blob_material == "Bombing_Run_Empire" && st.blob_size == 100.0f);
        const game::BombingRunStyle none = game::bombing_run_style(galactic::FactionRules{});
        CHECK(none.blob_material.empty() && none.blob_size == 100.0f);
        // #717 (0x30c3b0): the bombardment blob's full side is twice Bombardment_Blob_Size.
        galactic::FactionRules fb;
        fb.xml_fields = {{"Bombardment_Shadow_Blob_Material_Name", "Bombardment_Empire"}, {"Bombardment_Blob_Size", "200.0"}};
        const game::BombingRunStyle bs = game::bombardment_style(fb);
        CHECK(bs.blob_material == "Bombardment_Empire" && bs.blob_size == 400.0f);
        CHECK(game::bombardment_style(galactic::FactionRules{}).blob_material.empty());
    }
    {  // #1280 the land ability rings (0x35280 / 0x2ee40): FoC Rebel faction values
        // ledger: verifies Faction.Land_Ability_Targeting_Range_Overlay_Material_Name
        // ledger: verifies Faction.Land_Area_Effect_Range_Overlay_Material_Name
        // ledger: verifies Faction.Land_Ability_Targeting_Range_Overlay_RGBA
        // ledger: verifies Faction.Land_Area_Effect_Range_Overlay_RGBA
        // ledger: verifies Faction.Land_Ability_Targeting_Range_Overlay_Scale_Factor
        // ledger: verifies Faction.Land_Area_Effect_Range_Overlay_Scale_Factor
        galactic::FactionRules fr;
        fr.xml_fields = {{"Land_Ability_Targeting_Range_Overlay_Material_Name", "Rebel_Land_Ability_Targeting_Range_Overlay"},
                         {"Land_Ability_Targeting_Range_Overlay_RGBA", "255, 255, 64, 128"},
                         {"Land_Ability_Targeting_Range_Overlay_Scale_Factor", "1.20"},
                         {"Land_Area_Effect_Range_Overlay_Material_Name", "Rebel_Land_Area_Effect_Range_Overlay"},
                         {"Land_Area_Effect_Range_Overlay_RGBA", "128, 255, 128, 128"},
                         {"Land_Area_Effect_Range_Overlay_Scale_Factor", "1.20"}};
        const game::AbilityRingStyle rs = game::ability_ring_style(fr);
        CHECK(rs.range_material == "Rebel_Land_Ability_Targeting_Range_Overlay" &&
              rs.area_material == "Rebel_Land_Area_Effect_Range_Overlay");
        CHECK(rs.range_color == (ui::Rgba8{255, 255, 64, 128}) && rs.area_color == (ui::Rgba8{128, 255, 128, 128}));
        CHECK(std::fabs(rs.range_scale - 1.2f) < 1e-5f && std::fabs(rs.area_scale - 1.2f) < 1e-5f);
        const game::AbilityRingStyle none = game::ability_ring_style(galactic::FactionRules{});
        CHECK(none.range_material.empty() && none.area_material.empty() && none.range_scale == 1.0f);
        // ring types: BARRAGE, JET_PACK, FOW_REVEAL_PING, PROXIMITY_MINES ...; an object pick (HEAL 0x13) or LURE (10): none
        CHECK(game::ability_shows_rings(5) && game::ability_shows_rings(0x11) && game::ability_shows_rings(0x1c) &&
              game::ability_shows_rings(0x43) && game::ability_shows_rings(0x4a) && !game::ability_shows_rings(10) &&
              !game::ability_shows_rings(0x13) && !game::ability_shows_rings(0));
        // Boba Fett's JET_PACK (Effective_Radius 300, Area_Effect_Decal_Distance 50): sides 2 x 300 x 1.2, 2 x 50 x 1.2
        const std::vector<game::AbilityRing> r = game::ability_rings(rs, 300.0f, 50.0f, {10, 20, 3}, true, {400, 20, 5});
        CHECK(r.size() == 2 && std::fabs(r[0].half_size - 360.0f) < 1e-3f && r[0].center.x == 10.0f &&
              r[0].material == rs.range_material && std::fabs(r[1].half_size - 60.0f) < 1e-3f && r[1].center.x == 400.0f &&
              r[1].color == rs.area_color);
        // IG-88's RADIOACTIVE_CONTAMINATE (no Effective_Radius): the area ring only; no ground point: no area ring
        CHECK(game::ability_rings(rs, 0.0f, 125.0f, {}, true, {}).size() == 1);
        CHECK(game::ability_rings(rs, 0.0f, 125.0f, {}, false, {}).empty());
        CHECK(game::ability_rings(none, 300.0f, 50.0f, {}, true, {}).empty());
    }
    {  // #1291 slice 1 the land setup-phase drag (0x3c1400 grab anchor, 0x3bd840 -> 0x4c0e00 [H])
        game::SetupDrag d;
        d.unit = 7;
        d.grab_x = 10.0f;
        d.grab_y = 20.0f;
        d.start_x = 100.0f;
        d.start_y = 200.0f;
        d.start_z = 3.0f;
        const game::SetupDragPoint p = game::setup_drag_point(d, 15.0f, 12.0f);  // the cursor moved (+5, -8)
        CHECK(p.x == 105.0f && p.y == 192.0f && p.z == 3.0f);
        tactical::fog::FogGrid grid;
        grid.init({0.0f, 0.0f, 100.0f, 100.0f}, 10.0f, 10.0f, 1);
        grid.flash(50.0f, 50.0f, 15.0f);  // the setup reveal uncovered the middle
        CHECK(game::setup_drag_valid(&grid, 50.0f, 50.0f));
        CHECK(!game::setup_drag_valid(&grid, 5.0f, 5.0f));     // fogged for the owner
        CHECK(!game::setup_drag_valid(&grid, 150.0f, 50.0f));  // outside the map box
        CHECK(!game::setup_drag_valid(nullptr, 50.0f, 50.0f));  // no grid for the owner
        const commands::EventData ev = game::setup_move_event(7, p, 90.0f);
        CHECK(ev.type() == commands::EventType::SetupPhaseMove && ev.u("object") == 7u);  // the floats are quantized
        CHECK(std::fabs(ev.f("x") - 105.0f) < 0.5f && std::fabs(ev.f("y") - 192.0f) < 0.5f && std::fabs(ev.f("z") - 3.0f) < 0.5f &&
              std::fabs(ev.f("angle") - 90.0f) < 0.5f);
        CHECK(std::fabs(game::facing_degrees(0.0f, 1.0f) - 90.0f) < 1e-4f && game::facing_degrees(1.0f, 0.0f) == 0.0f &&
              game::facing_degrees(0.0f, 0.0f) == 0.0f);
        // #1281 the invalid-drag tint: invalid starts it, valid clears it, the drag's end clears it, a new unit moves it
        game::SetupTintStep s = game::setup_drag_tint(0, 7, false);
        CHECK(s.start == 7 && s.clear == 0 && s.tinted == 7);
        s = game::setup_drag_tint(7, 7, false);
        CHECK(s.start == 0 && s.clear == 0 && s.tinted == 7);
        s = game::setup_drag_tint(7, 7, true);
        CHECK(s.start == 0 && s.clear == 7 && s.tinted == 0);
        s = game::setup_drag_tint(7, 0, false);
        CHECK(s.start == 0 && s.clear == 7 && s.tinted == 0);
        s = game::setup_drag_tint(7, 9, false);
        CHECK(s.start == 9 && s.clear == 7 && s.tinted == 9);
        CHECK(game::setup_drag_tint(0, 0, false).start == 0 && game::setup_drag_tint(0, 9, true).start == 0);
    }
    // §1: HardPointType names (reticle table keys) and the yaw-rotated attachment point.
    CHECK(std::string(game::hardpoint_type_name(0)) == "HARD_POINT_ENGINE" && std::string(game::hardpoint_type_name(5)) == "HARD_POINT_WEAPON_LASER");
    CHECK(std::string(game::hardpoint_type_name(12)) == "HARD_POINT_DUMMY_ART" && std::string(game::hardpoint_type_name(13)).empty());
    const ui::Vec3 w = game::hardpoint_world({100, 200, 5}, {0, 2, 0}, {10, 3, 1});  // facing +y: forward = +y, left = -x
    CHECK(std::fabs(w.x - 97.0f) < 1e-4f && std::fabs(w.y - 210.0f) < 1e-4f && std::fabs(w.z - 6.0f) < 1e-4f);
    // §3.2 / §4 on a session galaxy: the roster holds only named heroes with an icon (max 11), the pips advance.
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    game::GameSession s(data, js, spec);
    CHECK(s.start(nullptr, nullptr, nullptr));
    const galactic::GalacticSim* g = s.galaxy();
    CHECK(g != nullptr);
    if (!g) return;
    const float f0 = game::galactic_cycle_fraction(*g);
    for (int i = 0; i < 30 && s.galaxy(); ++i) s.tick();
    if (!s.galaxy()) return;
    const float f1 = game::galactic_cycle_fraction(*s.galaxy());
    CHECK(f0 >= 0.0f && f1 >= 0.0f && f1 <= 1.0f && (f1 > f0 || f1 < f0));
    size_t named = 0;
    const auto icon = [](uint32_t) { return std::string("i_hero.tga"); };
    const std::vector<ui::HeroEntry> heroes = game::galactic_hero_entries(*s.galaxy(), s.local_player(), icon, {}, 11);
    for (const ui::HeroEntry& h : heroes) named += h.icon == "i_hero.tga" ? 1u : 0u;
    CHECK(heroes.size() <= 11 && named == heroes.size());
    const std::vector<ui::HeroEntry> none = game::galactic_hero_entries(*s.galaxy(), s.local_player(), [](uint32_t) { return std::string(); }, {}, 11);
    CHECK(none.empty());
    // the announcer tags of galactic events for the local player.
    {
        const galactic::GalacticSim& gg = *s.galaxy();
        const int32_t me = s.local_player();
        int32_t other = -1;
        for (int32_t p = 0; p < static_cast<int32_t>(gg.players().size()); ++p)
            if (p != me && !gg.allied(me, p)) other = p;
        PlanetIndex mine = kInvalidPlanet;
        bool guarded = false;  // a local fleet orbits `mine` (the enemy-approach announcer needs one)
        for (PlanetIndex i = 0; i < gg.planets().size(); ++i)
            if (gg.planets()[i].owner == me) {
                bool g2 = false;
                for (const galactic::FleetState& f : gg.fleets()) g2 = g2 || (f.alive && f.owner == me && f.planet == i && !f.contents.empty());
                if (mine == kInvalidPlanet || (g2 && !guarded)) {
                    mine = i;
                    guarded = g2;
                }
            }
        using K = galactic::GalacticEventKind;
        galactic::GalacticEvent ev;
        ev.kind = K::PlanetOwnerChanged;
        ev.planet = mine;
        ev.player = me;
        ev.other_player = other;
        CHECK(std::string_view(game::galactic_announcement(gg, ev, me)) == "SFXEvent_Planet_Gained_Control");
        ev.player = other;
        ev.other_player = me;
        if (other >= 0) CHECK(std::string_view(game::galactic_announcement(gg, ev, me)) == "SFXEvent_Planet_Lost_Control");
        ev.other_player = -1;
        CHECK(game::galactic_announcement(gg, ev, me) == nullptr);
        ev.kind = K::CorruptionChanged;
        ev.player = other;
        ev.value = 2;
        ev.other_player = -1;
        if (mine != kInvalidPlanet) {
            CHECK(std::string_view(game::galactic_announcement(gg, ev, me)) == "SFXEvent_Planet_Corrupted");
            ev.value = -1;
            ev.other_player = 2;
            CHECK(std::string_view(game::galactic_announcement(gg, ev, me)) == "SFXEvent_Corruption_Removed");
            ev.kind = K::FleetDeparted;
            ev.fleet = 0xFFFFFFFFu;
            ev.other_planet = mine;
            if (other >= 0 && guarded) CHECK(std::string_view(game::galactic_announcement(gg, ev, me)) == "SFXEvent_Enemy_Fleet_Approaching_Planet");
            if (other >= 0 && !guarded) CHECK(game::galactic_announcement(gg, ev, me) == nullptr);
            ev.player = me;
            CHECK(game::galactic_announcement(gg, ev, me) == nullptr);
        }
        // #999 (P4_SIM_SYSTEMS §2.7.3, Land_Invade 0x2b0520): every Land_Invade of the local player announces the
        // invasion; another player's says nothing to the local player.
        ev = galactic::GalacticEvent{};
        ev.kind = K::LandInvade;
        ev.planet = mine;
        ev.player = me;
        CHECK(std::string_view(game::galactic_announcement(gg, ev, me)) == "SFXEvent_Land_Invasion_Commencing");
        ev.player = other;
        CHECK(game::galactic_announcement(gg, ev, me) == nullptr);
    }
    // ui4 t06 (GALAXY_MAP_PRESENTATION §2.2): the drag preview route of an orbiting fleet of the local player - origin first,
    // target last, every hop a graph edge; its own planet, an unknown fleet or an invalid target give nothing.
    size_t routes_checked = 0;
    {
        const galactic::GalacticSim& gg = *s.galaxy();
        const int32_t me = s.local_player();
        for (const galactic::FleetState& fl : gg.fleets()) {
            if (!fl.alive || fl.owner != me || fl.moving || fl.planet == kInvalidPlanet) continue;
            const uint32_t fid = static_cast<uint32_t>(gg.store().id(fl.object));
            CHECK(game::fleet_drag_route(gg, me, fid, fl.planet).empty());
            CHECK(game::fleet_drag_route(gg, me, fid, kInvalidPlanet).empty());
            const galactic::PlanetGraph& gr = gg.graph();
            auto adjacent = [&gr](PlanetIndex a, PlanetIndex b) {
                for (uint32_t e = gr.edge_begin(a); e < gr.edge_end(a); ++e)
                    if (gr.neighbour(e) == b) return true;
                return false;
            };
            for (PlanetIndex t = 0; t < gg.planets().size(); ++t) {
                const std::vector<PlanetIndex> r = game::fleet_drag_route(gg, me, fid, t);
                if (r.empty()) continue;
                ++routes_checked;
                CHECK(r.front() == fl.planet && r.back() == t);
                for (size_t i = 0; i + 1 < r.size(); ++i) CHECK(adjacent(r[i], r[i + 1]));
            }
            CHECK(routes_checked > 0);  // the start planet has revealed neighbours
            break;
        }
        CHECK(game::fleet_drag_route(gg, me, 0xFFFFFFF0u, 0).empty());
    }
    // #471 (docs/re/SCORE_TOOLTIPS_GAME_OPTIONS.md "t13"): the fleet / land tooltip summary.
    {
        const std::vector<game::FleetTooltipGroup> fleet = {{3, 1, "i_button_tie.tga", true, false}, {1, 5, "i_button_sd.tga", true, false}};
        const game::FleetTooltip t = game::fleet_tooltip_summary("Empire", false, fleet, false, false);
        CHECK(t.title == "TEXT_EVIL_SPACE_FLEET" && t.total == 8 && t.badges.empty() && t.cells.size() == 2);
        if (t.cells.size() == 2)
            CHECK(t.cells[0].icon == "i_button_tie.tga" && t.cells[0].label == "x3" && t.cells[1].icon == "i_button_sd.tga" &&
                  t.cells[1].label.empty());
        CHECK(game::fleet_tooltip_summary("REBEL", false, fleet, false, false).title == "TEXT_GOOD_SPACE_FLEET");
        CHECK(game::fleet_tooltip_summary("Underworld", true, fleet, true, true).title == "TEXT_CORRUPT_LAND_GARRISON");
        CHECK(game::fleet_tooltip_summary("Pirates", false, fleet, false, false).title == "TEXT_PIRATE_SPACE_FLEET");
        const game::FleetTooltip land = game::fleet_tooltip_summary("Empire", true, fleet, true, true);
        CHECK(land.title == "TEXT_EVIL_LAND_GARRISON" && land.badges.empty());  // the land header has no badges
        const game::FleetTooltip badges = game::fleet_tooltip_summary("Empire", false, fleet, true, true);
        CHECK((badges.badges == std::vector<std::string>{"TEXT_RAID_FLEET", "TEXT_STEALTH_FLEET"}));
        const std::vector<game::FleetTooltipGroup> odd = {{2, 3, "", true, true}, {1, 2, "i_button_x.tga", false, false}};
        const game::FleetTooltip o = game::fleet_tooltip_summary("Empire", false, odd, false, false);
        CHECK(o.total == 8 && o.cells.size() == 2);
        if (o.cells.size() == 2)
            CHECK(o.cells[0].icon == "i_button_temporary.tga" && o.cells[0].stealth && o.cells[0].label == "x2" &&
                  o.cells[1].icon == "i_button_unknown.tga" && !o.cells[1].stealth);
    }
    // #455 (docs/re/GALACTIC_ABILITY_ROWS.md 0x3d2020 / 0x3eb200): a dragged group's row kind. One object: its type's kind;
    // the lowest Ranking_In_Category member is the one classified; a larger group keeps only kind 6; raid overrides all.
    {
        const galactic::GalacticSim& gg = *s.galaxy();
        const objects::ObjectStore& st = gg.store();
        std::vector<objects::ObjectHandle> units;
        for (const galactic::FleetState& fl : gg.fleets())
            for (const objects::ObjectHandle h : fl.contents)
                if (st.alive(h) && units.size() < 3) units.push_back(h);
        CHECK(units.size() == 3);
        const PlanetIndex p0 = 0;
        const auto kind_of = [&](objects::ObjectHandle h) {
            return galactic::activated_ability_slot_of(gg.rules().special, static_cast<uint32_t>(st.type(h))).kind;
        };
        CHECK(game::drag_ability_slot(gg, {}, p0, nullptr, false).slot.kind == -1);
        CHECK(game::drag_ability_slot(gg, {}, p0, nullptr, true).slot.kind == -1);  // nothing dragged: no row, even for raid
        if (units.size() == 3) {
            const game::DragAbilitySlot one = game::drag_ability_slot(gg, std::span(units.data(), 1), p0, nullptr, false);
            CHECK(one.member == units[0] && one.slot.kind == kind_of(units[0]));
            // the ranking picks the classified member (units[2] ranks lowest here)
            const auto rank = [&](uint32_t t) { return t == static_cast<uint32_t>(st.type(units[2])) ? -5 : 10; };
            const game::DragAbilitySlot three = game::drag_ability_slot(gg, units, p0, rank, false);
            CHECK(st.type(three.member) == st.type(units[2]) && three.slot.kind == (kind_of(units[2]) == 6 ? 6 : -1));  // a type tie keeps the first
            const game::DragAbilitySlot raid = game::drag_ability_slot(gg, units, p0, rank, true);
            CHECK(raid.slot.kind == 0 && std::string_view(raid.slot.label) == "TEXT_ABILITY_SLOT_RAID");
            CHECK(game::drag_ability_slot(gg, units, kInvalidPlanet, rank, false).slot.kind == -1);
        }
        // the rule itself (0x3eb200): one object keeps its kind; a group keeps only destroy planet; a gate clears; raid wins
        const galactic::ActivatedAbilitySlot spy{3, "TEXT_ABILITY_SLOT_SPY"}, dp{game::kAbilityKindDestroyPlanet, "TEXT_TOOLTIP_ABILITY_DESTROY_PLANET_NAME"};
        CHECK(game::drag_row_slot(spy, 1, false, false).kind == 3 && game::drag_row_slot(spy, 3, false, false).kind == -1);
        CHECK(game::drag_row_slot(dp, 3, false, false).kind == game::kAbilityKindDestroyPlanet);
        CHECK(game::drag_row_slot(dp, 3, true, false).kind == -1 && game::drag_row_slot(spy, 1, true, false).kind == -1);
        const galactic::ActivatedAbilitySlot r = game::drag_row_slot({}, 3, true, true);
        CHECK(r.kind == game::kAbilityKindRaid && std::string_view(r.label) == "TEXT_ABILITY_SLOT_RAID");
    }
    {  // #459: the Holocron Upgrades column - key 8 counts every record (no owner filter), the icons are the first 8
        std::vector<galactic::PersistedUpgradeObject> recs;
        for (uint32_t i = 0; i < 10; ++i) recs.push_back({100 + i, static_cast<int32_t>(i % 2), 0});
        const game::UpgradeColumn c = game::upgrade_column(recs);
        CHECK(c.count == 10 && c.types.size() == 8 && c.types.front() == 100 && c.types.back() == 107);
        CHECK(game::upgrade_column({}).count == 0 && game::upgrade_column({}).types.empty());
    }
    std::printf("hud feeds: cycle %.4f -> %.4f, %zu galactic hero entries, %zu drag routes\n", static_cast<double>(f0),
                static_cast<double>(f1), heroes.size(), routes_checked);
}
#endif
// --- end OI host ---

// ---- N1 / t09: saved games (save_games.hpp) and GameSession save / load (game_session.hpp) ----
CrcLog records_from(const CrcLog& log, uint64_t tick) {
    CrcLog out;
    out.systems = log.systems;
    out.parity_parts = log.parity_parts;
    for (const CrcRecord& r : log.records)
        if (r.tick >= tick) out.records.push_back(r);
    return out;
}

// Names, descriptions, the listing order and delete (no session).
void save_files_test() {
    // #466: retail's screenshot name EAW_<YYYYMMDD>_<HHMMSScc> (PNG [port]).
    {
        std::tm t{};
        t.tm_year = 126, t.tm_mon = 10, t.tm_mday = 24, t.tm_hour = 7, t.tm_min = 5, t.tm_sec = 9;  // 2026-11-24 07:05:09
        CHECK(game::screenshot_file_name(t, 3) == "EAW_20261124_07050903.png");
        t.tm_year = 99, t.tm_mon = 0, t.tm_mday = 2, t.tm_hour = 23, t.tm_min = 59, t.tm_sec = 58;
        CHECK(game::screenshot_file_name(t, 99) == "EAW_19990102_23595899.png");
    }
    CHECK(game::screenshot_file_name_now().size() == std::string("EAW_20261124_07050903.png").size());
    CHECK(game::sanitize_save_name("  My: save?  ") == "My_ save_");
    CHECK(game::sanitize_save_name("a/b\\c*d") == "a_b_c_d");
    CHECK(game::sanitize_save_name("...").empty() && game::sanitize_save_name("").empty());
    CHECK(game::sanitize_save_name("CON") == "CON_" && game::sanitize_save_name("com1") == "com1_");
    CHECK(game::sanitize_save_name(std::string(100, 'x')).size() == game::kMaxSaveName);
    CHECK(game::save_path("d", "").empty());
    CHECK(game::sanitize_save_name(game::kQuickSaveName) == "[QuickSave]");  // #430: the quick slot's name is kept
    // #913: a new battle writes [AutoSave]; a battle begun by loading a save taken in it does not (nor the demo, nor
    // a session without a saves folder).
    CHECK(game::autosave_at_battle_begin(false, false, true));
    CHECK(!game::autosave_at_battle_begin(true, false, true));
    CHECK(!game::autosave_at_battle_begin(false, true, true) && !game::autosave_at_battle_begin(false, false, false));
    game::SaveMeta m;
    m.name = "Week 3";
    m.kind = "campaign";
    m.campaign = "Sandbox_X";
    m.title = "Heart of the Maw";
    m.faction = "Empire";
    m.difficulty = 2;
    m.tick = 12345;
    m.week = 3;
    m.game_seconds = 411;
    m.saved_at = 1790000000;
    const std::string desc = game::encode_description(m);
    game::SaveMeta back;
    CHECK(game::decode_description(desc, back));
    CHECK(back.name == m.name && back.kind == m.kind && back.campaign == m.campaign && back.title == m.title && back.faction == m.faction &&
          back.difficulty == 2 && back.tick == 12345 && back.week == 3 && back.game_seconds == 411 && back.saved_at == m.saved_at);
    const std::string label = game::save_label(m);
    CHECK(label.rfind("Week 3  -  Heart of the Maw (Empire), week 3, ", 0) == 0);
    CHECK(desc.substr(0, desc.find('\n')) == label);  // line 1 = what other tools show
    game::SaveMeta sk;
    sk.name = "s";
    sk.kind = "skirmish";
    sk.campaign = "_MP_SPACE_KUAT";
    sk.game_seconds = 125;
    CHECK(game::save_label(sk) == "s  -  Skirmish _MP_SPACE_KUAT, 2:05");
    CHECK(!game::decode_description("just a line", back));
    // [port: Gabriel] the saved games tree: faction emblem and playthrough round-trip; a save from before them has none.
    CHECK(back.faction_icon.empty() && back.playthrough.empty() && back.playthrough_started == 0);
    m.faction_icon = "i_icon_empire.tga";
    m.playthrough = game::new_playthrough_id(1790000000);
    m.playthrough_started = 1789990000;
    CHECK(m.playthrough.rfind("6ab13b80-", 0) == 0 && m.playthrough.size() == 17);
    CHECK(game::decode_description(game::encode_description(m), back));
    CHECK(back.faction_icon == m.faction_icon && back.playthrough == m.playthrough && back.playthrough_started == 1789990000);
    CHECK(game::save_row_label(m).rfind("Week 3  -  Week 3, ", 0) == 0);
    CHECK(game::save_row_label(sk) == "s  -  2:05");
    {  // #308: the row's words come from the caller (the app passes port_text, pseudo-localised under ALAMO_PSEUDO_LOC)
        const game::SaveRowWords words{"[(unnamed!)]", "[Week!] "};
        game::SaveMeta unnamed = m;
        unnamed.name.clear();
        CHECK(game::save_row_label(unnamed, words).rfind("[(unnamed!)]  -  [Week!] 3, ", 0) == 0);
        CHECK(game::save_row_label(sk, words) == "s  -  2:05");
        CHECK(game::save_row_label(unnamed).rfind("(unnamed)  -  Week 3, ", 0) == 0);  // the English defaults
    }

    // Listing: newest first, then by name (case-insensitive); unreadable files listed; other extensions ignored.
    const fs::path dir = fs::temp_directory_path() / "alamo_game_save_files_test";
    std::error_code ec;
    remove_all_long(dir, ec);
    const std::string d = path_to_utf8(dir);
    auto write = [&](const std::string& name, int64_t at, uint64_t tick) {
        SaveFile f;
        f.tick = tick;
        game::SaveMeta mm;
        mm.name = name;
        mm.kind = "campaign";
        mm.campaign = "C";
        mm.saved_at = at;
        mm.tick = tick;
        f.description = game::encode_description(mm);
        ByteWriter w;
        w.u32(1).u64(tick);
        f.add("frame", 1, w);
        std::string err;
        CHECK(game::write_save_file(f, game::save_path(d, name), &err));
        if (!err.empty()) std::printf("  write %s: %s\n", name.c_str(), err.c_str());
    };
    write("beta", 2000, 20);
    write("Alpha", 2000, 30);
    write("old", 1000, 10);
    write("new", 3000, 40);
    write_file(dir / "broken.alsv", "not a save");
    write_file(dir / "notes.txt", "ignored");
    const std::vector<game::SaveEntry> list = game::list_saves(d);
    std::string order;
    for (const game::SaveEntry& e : list) order += e.name + (e.readable ? "" : "!") + " ";
    std::printf("save listing: %s\n", order.c_str());
    CHECK(list.size() == 5);
    if (list.size() == 5) {
        CHECK(list[0].name == "broken" && !list[0].readable && !list[0].error.empty());  // no saved_at: its write time (now)
        CHECK(list[1].name == "new" && list[2].name == "Alpha" && list[3].name == "beta" && list[4].name == "old");
        CHECK(list[2].tick == 30 && list[2].meta.tick == 30 && list[1].readable);
    }
    uint64_t tick = 0;
    std::string text, err;
    CHECK(game::read_save_header(game::save_path(d, "old"), tick, text, &err) && tick == 10 && text.rfind("old  -  C", 0) == 0);
    {  // #919: the header is read without decoding the body: a current save damaged after its header still lists
        write("damaged", 4000, 50);
        const fs::path p = dir / "damaged.alsv";
        const uintmax_t size = fs::file_size(p, ec);
        CHECK(!ec && size > 16);
        fs::resize_file(p, size - 16, ec);  // the body's end and the checksum gone
        SaveFile full;
        CHECK(!game::read_save_file(game::save_path(d, "damaged"), full, &err));  // the full decode refuses it
        tick = 0;
        text.clear();
        CHECK(game::read_save_header(game::save_path(d, "damaged"), tick, text, &err) && tick == 50 && text.rfind("damaged  -  C", 0) == 0);
        fs::remove(p, ec);
    }
    CHECK(game::save_exists(d, "new") && game::save_exists(d, "NEW") && !game::save_exists(d, "missing"));
    CHECK(game::delete_save(d, "new", &err) && !game::save_exists(d, "new") && game::list_saves(d).size() == 4);
    CHECK(!game::delete_save(d, "missing", &err) && !err.empty());
    CHECK(game::list_saves(path_to_utf8(dir / "none")).empty());
    remove_all_long(dir, ec);

    // names and folders outside the ANSI code page (Greek kappa + CJK, UTF-8 escapes): a typed name keeps its
    // valid UTF-8, a broken byte becomes '_', the length cap cuts at a character boundary; the folder and the save list,
    // load (header), exist and delete without the old std::system_error from path::string().
    const std::string kappa = "\xCE\x9A", cjk = "\xE6\xB8\xAC";  // U+039A, U+6E2C
    CHECK(game::sanitize_save_name("S" + kappa + cjk) == "S" + kappa + cjk);
    CHECK(game::sanitize_save_name("a\xFF" "b\xC3") == "a_b_");               // invalid lead / truncated sequence
    CHECK(game::sanitize_save_name("x\xE0\x80\x80" "y") == "x___y");           // overlong form
    {
        const std::string longname = std::string(63, 'x') + kappa;  // 65 bytes: the cut drops the whole kappa
        CHECK(game::sanitize_save_name(longname) == std::string(63, 'x'));
    }
    const fs::path udir = fs::temp_directory_path() / path_from_utf8("alamo_saves_" + kappa + cjk);
    remove_all_long(udir, ec);
    const std::string ud = path_to_utf8(udir);
    const std::string uname = "Spiel " + kappa + cjk;
    {
        SaveFile f;
        f.tick = 7;
        game::SaveMeta mm;
        mm.name = uname;
        mm.kind = "campaign";
        f.description = game::encode_description(mm);
        ByteWriter w;
        w.u32(1).u64(7);
        f.add("frame", 1, w);
        std::string uerr;
        CHECK(game::write_save_file(f, game::save_path(ud, uname), &uerr));
        if (!uerr.empty()) std::printf("  write %s: %s\n", uname.c_str(), uerr.c_str());
    }
    bool listed = false;
    try {
        const std::vector<game::SaveEntry> ul = game::list_saves(ud);
        listed = ul.size() == 1 && ul[0].name == uname && ul[0].readable && ul[0].tick == 7;
    } catch (const std::exception& ex) {
        std::printf("  list_saves threw: %s\n", ex.what());
    }
    CHECK(listed);
    SaveFile back_file;
    CHECK(game::read_save_file(game::save_path(ud, uname), back_file, &err) && back_file.tick == 7);
    CHECK(game::save_exists(ud, uname) && game::delete_save(ud, uname, &err) && !game::save_exists(ud, uname));
    // A file copied in under a name sanitizing would change (over kMaxSaveName bytes) is still reached by its listed name.
    const std::string longname = std::string(70, 'L');
    write_file(udir / (longname + ".alsv"), "not a save");
    CHECK(game::save_exists(ud, longname) && game::delete_save(ud, longname, &err) && !game::save_exists(ud, longname));
    remove_all_long(udir, ec);
}

#ifdef ALAMO_GAME_HAVE_UI
static std::vector<uint8_t> build_test_dat(const std::vector<std::pair<std::string, std::u16string>>& rows) {
    std::vector<uint8_t> out;
    auto push32 = [&out](uint32_t v) {
        out.push_back(static_cast<uint8_t>(v & 0xFF));
        out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
        out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
        out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    };
    push32(static_cast<uint32_t>(rows.size()));
    for (const auto& [k, v] : rows) {
        push32(crc32(k.data(), k.size()));
        push32(static_cast<uint32_t>(v.size()));
        push32(static_cast<uint32_t>(k.size()));
    }
    for (const auto& [k, v] : rows) {
        (void)k;
        for (const char16_t ch : v) {
            out.push_back(static_cast<uint8_t>(ch & 0xFF));
            out.push_back(static_cast<uint8_t>((ch >> 8) & 0xFF));
        }
    }
    for (const auto& [k, v] : rows) {
        (void)v;
        out.insert(out.end(), k.begin(), k.end());
    }
    return out;
}

// #1908 (09e): pinned immutable story text resolves the very first Lua Add_Dialog_Text lookup on both new game startup
// and save restore (without enter_game_session), preserves language, mod precedence, non-ASCII UTF-8 encoding and
// missing-ID fallback after the UI text fixture is destroyed, and survives through VM shutdown.
static void story_text_immutable_test(const std::string& base_dir) {
    const fs::path work = fs::temp_directory_path() / "alamo_game_session_story_text_09e";
    const fs::path mod = work / "ModOverride";
    const fs::path saves = work / "saves";
    std::error_code ec;
    remove_all_long(work, ec);
    fs::copy(path_from_utf8(base_dir), work, fs::copy_options::recursive, ec);
    CHECK(!ec);

    // Campaign with a story plot whose Base_Definitions() performs the first Add_Dialog_Text lookup during startup,
    // and whose main() performs another lookup after restore.
    write_file(work / "Data/XML/GSCampaigns.xml",
               "<Campaigns><Campaign Name=\"GS_GC_TEXT09E\"><Locations>GS_Planet</Locations>"
               "<Is_Listed>Yes</Is_Listed><Starting_Active_Player>Empire</Starting_Active_Player>"
               "<Starting_Credits>Empire, 1000</Starting_Credits>"
               "<Starting_Tech_Level>Empire, 1</Starting_Tech_Level>"
               "<Story_Name>Empire, Story_Plots_09e.xml</Story_Name>"
               "<Starting_Forces>Empire, GS_Planet, GS_Frigate</Starting_Forces>"
               "</Campaign></Campaigns>\n");
    write_file(work / "Data/XML/Story_Plots_09e.xml",
               "<Story_Mode_Plots><Lua_Script>Story_09e</Lua_Script><Active_Plot>Story_09e.xml</Active_Plot>"
               "<Suspended_Plot /></Story_Mode_Plots>\n");
    write_file(work / "Data/XML/Story_09e.xml",
               "<Story>\n"
               " <Event Name=\"Boot\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>0</Event_Param1>"
               "<Reward_Type>SCREEN_TEXT</Reward_Type><Reward_Param1>TEXT_1</Reward_Param1><Reward_Param2>10</Reward_Param2>"
               "<Story_Chapter>1</Story_Chapter><Story_Dialog_Popup>False</Story_Dialog_Popup><Story_Tag>Boot_09e</Story_Tag></Event>\n"
               " <Event Name=\"Later\"><Event_Type>STORY_AI_NOTIFICATION</Event_Type><Event_Param2>LATER_09E</Event_Param2>"
               "<Reward_Type>SCREEN_TEXT</Reward_Type><Reward_Param1>TEXT_2</Reward_Param1>"
               "<Story_Chapter>2</Story_Chapter><Story_Dialog_Popup>False</Story_Dialog_Popup><Story_Tag>Later_09e</Story_Tag></Event>\n"
               "</Story>\n");
    write_file(work / "Data/Scripts/Story/Story_09e.lua",
               "function Base_Definitions()\n"
               "  ServiceRate = 0.1\n"
               "  local ev = Get_Story_Plot('Story_09e.xml').Get_Event('Boot')\n"
               "  ev.Set_Dialog('Dialog_09e')\n"
               "  ev.Clear_Dialog_Text()\n"
               "  ev.Add_Dialog_Text('TEXT_BASE_KEY', 7)\n"
               "  ev.Add_Dialog_Text('TEXT_MOD_KEY')\n"
               "  ev.Add_Dialog_Text('TEXT_NONASCII_KEY', 'TEXT_LABEL_UNIT')\n"
               "  ev.Add_Dialog_Text('TEXT_MISSING_KEY_09E')\n"
               "  DoneLater = false\n"
               "end\n"
               "function main()\n"
               "  while true do\n"
               "    if not DoneLater and GetCurrentTime() >= 0.4 then\n"
               "      DoneLater = true\n"
               "      local ev = Get_Story_Plot('Story_09e.xml').Get_Event('Later')\n"
               "      ev.Set_Dialog('Dialog_09e')\n"
               "      ev.Clear_Dialog_Text()\n"
               "      ev.Add_Dialog_Text('TEXT_MOD_KEY')\n"
               "      ev.Add_Dialog_Text('TEXT_NONASCII_KEY', 'TEXT_MISSING_ARG')\n"
               "      Story_Event('LATER_09E')\n"
               "    end\n"
               "    coroutine.yield(true)\n"
               "  end\n"
               "end\n");

    // Base MasterTextFile_GERMAN.DAT and a mod-layer override testing language, mod precedence and non-ASCII UTF-16.
    const std::vector<uint8_t> base_dat = build_test_dat({
        {"TEXT_BASE_KEY", u"Basiswert: %s"},
        {"TEXT_MOD_KEY", u"Basis-Text"},
        {"TEXT_NONASCII_KEY", u"Gr\u00FC\u00DFe \u2014 \u5E1D\u56FD: %s"},
        {"TEXT_LABEL_UNIT", u"Sternzerst\u00F6rer"},
    });
    const std::vector<uint8_t> mod_dat = build_test_dat({
        {"TEXT_BASE_KEY", u"Basiswert: %s"},
        {"TEXT_MOD_KEY", u"Mod-\u00DC""berschreibung"},
        {"TEXT_NONASCII_KEY", u"Gr\u00FC\u00DFe \u2014 \u5E1D\u56FD: %s"},
        {"TEXT_LABEL_UNIT", u"Sternzerst\u00F6rer"},
    });
    fs::create_directories(work / "Data/Text", ec);
    fs::create_directories(mod / "Data/Text", ec);
    {
        std::ofstream f(work / "Data/Text/MasterTextFile_GERMAN.DAT", std::ios::binary);
        f.write(reinterpret_cast<const char*>(base_dat.data()), static_cast<std::streamsize>(base_dat.size()));
    }
    {
        std::ofstream f(mod / "Data/Text/MasterTextFile_GERMAN.DAT", std::ios::binary);
        f.write(reinterpret_cast<const char*>(mod_dat.data()), static_cast<std::streamsize>(mod_dat.size()));
    }

    // Mount VFS with mod precedence above base and load TextDatabase into a temporary UI fixture.
    vfs::VfsConfig vcfg;
    vcfg.foc_root = path_to_utf8(work);
    vcfg.mod_search.push_back({vfs::ModSearchEntry::Kind::Path, path_to_utf8(mod)});
    auto vfs_stack = vfs::Vfs::create(vcfg);
    CHECK(vfs_stack != nullptr);
    if (!vfs_stack) return;
    auto ui_text = std::make_unique<ui::TextDatabase>();
    CHECK(ui::load_master_text(*vfs_stack, "GERMAN", *ui_text));
    CHECK(ui_text->language == "GERMAN");

    // Record inline reference outputs directly from the live UI TextDatabase before destroying it.
    const auto inline_lookup = [&](std::string_view id) -> std::string {
        const std::u16string* t = ui_text->find(id);
        return t ? ui::utf32_to_utf8(ui::utf16_to_utf32(*t)) : std::string(id);
    };
    const std::vector<std::string> want_boot{
        "Basiswert: 7",
        inline_lookup("TEXT_MOD_KEY"),
        "Gr\xC3\xBC\xC3\x9F""e \xE2\x80\x94 \xE5\xB8\x9D\xE5\x9B\xBD: Sternzerst\xC3\xB6rer",
        "TEXT_MISSING_KEY_09E",
    };
    const std::vector<std::string> want_later{
        inline_lookup("TEXT_MOD_KEY"),
        "Gr\xC3\xBC\xC3\x9F""e \xE2\x80\x94 \xE5\xB8\x9D\xE5\x9B\xBD: TEXT_MISSING_ARG",
    };
    CHECK(want_boot[1] == "Mod-\xC3\x9C""berschreibung");

    // Pin the immutable snapshot, then destroy the UI TextDatabase completely.
    game::StoryTextLookup pinned = ui::make_text_lookup(ui_text->snapshot());
    ui_text.reset();

    write_file(work / "Data/XML/Story_Plots_Tact09e.xml",
               "<Story_Mode_Plots><Lua_Script>Story_Tact09e</Lua_Script><Active_Plot>Story_Tact09e.xml</Active_Plot>"
               "<Suspended_Plot /></Story_Mode_Plots>\n");
    write_file(work / "Data/XML/Story_Tact09e.xml",
               "<Story><Event Name=\"TactBoot\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>0</Event_Param1>"
               "<Story_Chapter>3</Story_Chapter><Story_Dialog_Popup>False</Story_Dialog_Popup><Story_Tag>Tact_09e</Story_Tag></Event></Story>\n");
    write_file(work / "Data/Scripts/Story/Story_Tact09e.lua",
               "function Base_Definitions()\n"
               "  ServiceRate = 0.1\n"
               "  local ev = Get_Story_Plot('Story_Tact09e.xml').Get_Event('TactBoot')\n"
               "  ev.Set_Dialog('Dialog_Tact09e')\n"
               "  ev.Clear_Dialog_Text()\n"
               "  ev.Add_Dialog_Text('TEXT_MOD_KEY')\n"
               "  ev.Add_Dialog_Text('TEXT_NONASCII_KEY', 'TEXT_LABEL_UNIT')\n"
               "end\n");

    game::GameData story_data;
    std::string err;
    CHECK(game::load_game_data_dir(path_to_utf8(work), story_data, &err));
    if (!err.empty()) std::printf("story_text_09e data: %s\n", err.c_str());

    game::SessionChoice choice;
    choice.kind = game::GameKind::Campaign;
    choice.campaign = "GS_GC_TEXT09E";
    choice.faction = "Empire";
    game::SessionOptions opts;
    opts.seed = 905;
    game::SessionSpec cspec = game::make_session_spec(choice, opts);
    cspec.animation = false;

    const auto holocron_lines = [](const game::GameSession& s, std::string_view tag) -> std::vector<std::string> {
        if (!s.host().story() || !s.host().story()->holocron()) return {};
        const lua::StoryHolocron& h = *s.host().story()->holocron();
        for (const lua::StoryHolocronEntry& e : h.entries())
            if (e.tag == tag) return h.lines(e);
        return {};
    };

    jobs::JobSystem js(jobs::JobSystemConfig{0});
    fs::create_directories(saves, ec);
    std::string saved_path;

    // Path 1: New game — first lookup happens inside Base_Definitions() during start(), without enter_game_session.
    std::vector<std::string> new_game_boot;
    {
        game::GameSession fresh(story_data, js, cspec, pinned);
        std::vector<std::string> diag;
        CHECK(fresh.start(&diag, nullptr, nullptr));
        CHECK(fresh.host().story() != nullptr);
        // Prereq-less STORY_ELAPSED(0) fires on its second T9 (tick 2), committing Boot_09e's Base_Definitions dialog.
        game::StoryCapture capture;
        game::LiveStoryState state;
        auto batch = capture.capture(fresh, pinned, state);
        for (int i = 0; i < 2; ++i) {
            fresh.tick();
            batch.append(capture.capture(fresh, pinned, state));
        }
        CHECK(state.story_running && state.host_frame == fresh.host().frame());
        CHECK(batch.dialog_entries.size() == 1 && batch.dialog_entries.front().tag == "Boot_09e");
        CHECK(batch.rewards.size() == 1 && batch.rewards.front().event_name == "Boot");
        CHECK(capture.capture(fresh, pinned, state).empty());
        // Save three seconds into the ten-second Boot cue. A restore must not restart its timer.
        game::StoryPresenter presenter;
        for (const auto& r : batch.rewards) CHECK(presenter.on_reward(r.reward_type, r.params, 1.0, r.mode));
        fresh.set_presentation_writer([&](ByteWriter& w) { presenter.write(w, 4.0); });
        new_game_boot = holocron_lines(fresh, "Boot_09e");
        CHECK(new_game_boot == want_boot);
        CHECK(game::save_game(fresh, path_to_utf8(saves), "text09e", "text09e", 1, &saved_path, &err));
    }

    // Path 2: Restore via load_game() — pinned lookup must be bound BEFORE start_from_save() rebuilds and restores,
    // without calling enter_game_session(), and must resolve post-restore Add_Dialog_Text identically to inline.
    {
        // Drop our local copy of `pinned` by moving it into load_game to verify the session owns it through VM shutdown.
        game::StoryTextLookup moved_pinned = pinned;
        std::unique_ptr<game::GameSession> restored =
            game::load_game(story_data, js, saved_path, &err, nullptr, nullptr, nullptr, false, nullptr, std::move(moved_pinned));
        CHECK(restored != nullptr);
        if (restored) {
            CHECK(holocron_lines(*restored, "Boot_09e") == new_game_boot);
            game::StoryCapture capture;
            game::LiveStoryState state;
            const auto saved = restored->take_loaded_presentation();
            CHECK(saved.has_value());
            if (!saved) return;
            game::StoryPresenter presenter;
            ByteReader reader(*saved);
            const bool loaded = presenter.read(reader, 50.0);
            CHECK(loaded);
            auto batch = capture.capture(*restored, pinned, state, loaded);
            CHECK(presenter.lines(56.9).size() == 1 && presenter.lines(57.0).empty());
            CHECK(batch.dialog_entries.empty() && batch.rewards.empty());
            for (int t = 0; t < 20; ++t) {
                restored->tick();
                batch.append(capture.capture(*restored, pinned, state));
            }
            CHECK(batch.dialog_entries.size() == 1 && batch.dialog_entries.front().tag == "Later_09e");
            CHECK(batch.rewards.size() == 1 && batch.rewards.front().event_name == "Later");
            CHECK(capture.capture(*restored, pinned, state).empty());
            CHECK(holocron_lines(*restored, "Later_09e") == want_later);

            // Tactical story setup (load_tactical via begin_battle) must also bind the pinned immutable text lookup
            // after ui_text was destroyed.
            objects::ObjectStore tact_store(objects::ModeKind::Space, objects::StoreKind::Primary, story_data.types);
            sim::StoryBattleStart sbs;
            sbs.store = &tact_store;
            sbs.local_player = 0;
            sbs.plots_file = "Story_Plots_Tact09e.xml";
            CHECK(restored->host().story() != nullptr);
            if (sim::StorySession* st = restored->host().story()) {
                CHECK(st->begin_battle(sbs, restored->host().frame()));
                CHECK(st->tactical_model() != nullptr);
                if (const lua::StoryModel* tm = st->tactical_model()) {
                    const uint32_t pi = tm->find_plot("Story_Tact09e.xml");
                    CHECK(pi != UINT32_MAX);
                    if (pi != UINT32_MAX) {
                        const uint32_t ei = tm->find_event(pi, "TactBoot");
                        CHECK(ei != UINT32_MAX);
                        if (ei != UINT32_MAX) {
                            const std::vector<std::string> want_tact{want_boot[1], want_boot[2]};
                            CHECK(tm->plot(pi).events[ei].dialog == want_tact);
                        }
                    }
                }
            }
        }
    }

    remove_all_long(work, ec);
}
#endif

// A rejected replacement must leave both sections of the current game's globals intact.
void replacement_globals_test(const game::GameData& data, const game::SessionSpec& initial) {
    auto spec = std::make_unique<game::SessionSpec>(initial);
    spec->animation = false;
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    auto current = std::make_unique<game::GameSession>(data, js, *spec);
    CHECK(current->start(nullptr, nullptr, nullptr));
    if (!current->started()) return;
    for (int i = 0; i < 20; ++i) current->tick();
    lua::AiGlobalValue value;
    value.kind = lua::AiGlobalValue::Number;
    value.number = 17;
    current->host().global_values()->set("same", value);
    value.number = 41;
    current->host().fallback_values()->set("same", value);
    value.number = 99;
    lua::process_global_values().set("same", value);
    const auto save = [](game::GameSession& session) {
        SaveFile f;
        std::string why;
        CHECK(session.save(f, session.save_meta("globals", 1), &why));
        return f;
    };
    const SaveFile image = save(*current);
    // The survivor has changed since the save, so a replacement writing the old values would be visible.
    std::string why;
    lua::LuaHost live_host;
    live_host.fallback_values = current->host().fallback_values();
    lua::LuaVm live(live_host);
    CHECK(live.run("assert(GlobalValue.Get('same') == 41); GlobalValue.Set('same', 42)", "live", &why));
    lua::attach_global_values(live, current->host().global_values());
    CHECK(live.run("assert(GlobalValue.Get('same') == 17); GlobalValue.Set('same', 18)", "live", &why));
    const SaveFile survivor = save(*current);
    const auto same_globals = [&](game::GameSession& session, const SaveFile& expected) {
        const SaveFile actual = save(session);
        CHECK(actual.find("globals") && expected.find("globals") &&
              actual.find("globals")->version == expected.find("globals")->version &&
              actual.find("globals")->data == expected.find("globals")->data);
    };
    const auto check_survivor = [&] {
        CHECK(live.run("assert(GlobalValue.Get('same') == 18)", "live", &why));
        lua::attach_global_values(live, nullptr);
        CHECK(live.run("assert(GlobalValue.Get('same') == 42)", "live", &why));
        lua::attach_global_values(live, current->host().global_values());
        CHECK(lua::process_global_values().get("same").number == 99);
        same_globals(*current, survivor);
    };
    // The game participant reads after the host has restored both globals sections.
    for (const char* chunk : {"globals", "game"}) {
        SaveFile bad = image;
        ByteWriter truncated;
        truncated.u32(1);
        CHECK(image.find(chunk) && bad.replace(chunk, image.find(chunk)->version, truncated));
        auto replacement = std::make_unique<game::GameSession>(data, js, *spec);
        CHECK(!replacement->start_from_save(bad, &why));
        const auto& report = replacement->load_report();
        CHECK(std::find(report.failed.begin(), report.failed.end(), chunk) != report.failed.end());
        if (std::string_view(chunk) == "game")
            CHECK(std::find(report.loaded.begin(), report.loaded.end(), "globals") != report.loaded.end());
        replacement.reset();
        check_survivor();
    }
    auto loaded = std::make_unique<game::GameSession>(data, js, *spec);
    CHECK(loaded->start_from_save(image, &why));
    if (!loaded->loaded()) return;
    same_globals(*loaded, image);
    lua::LuaHost host;
    host.fallback_values = loaded->host().fallback_values();
    lua::LuaVm vm(host);
    CHECK(vm.run("assert(GlobalValue.Get('same') == 41); GlobalValue.Set('same', 0)", "replacement", &why));
    lua::attach_global_values(vm, loaded->host().global_values());
    CHECK(vm.run("assert(GlobalValue.Get('same') == 17); GlobalValue.Set('same', nil)", "replacement", &why));
    CHECK(vm.run("assert(GlobalValue.Get('same') == nil)", "replacement", &why));
    lua::attach_global_values(vm, nullptr);
    CHECK(vm.run("assert(GlobalValue.Get('same') == 0); GlobalValue.Set('same', nil); assert(GlobalValue.Get('same') == nil)",
                 "replacement", &why));
    check_survivor();
    lua::process_global_values().clear();
}

void cheat_test(const game::GameData& data, game::SessionSpec spec, bool win) {
    spec.animation = false;
#ifdef ALAMO_DEV_TOOLS
    auto map = space_map();
    map->environments.environments.resize(2);
    spec.skirmish_map_data = map;
#endif
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    commands::CommandRecording rec;
    game::GameSession s(data, js, spec);
    CHECK(s.start(nullptr, nullptr, &rec));
    if (!s.started()) return;
    for (int i = 0; i < 20; ++i) s.tick();
    CHECK(!s.port_stats().cheated);
    CHECK(!game::cheat_event(true, "spawn", ""));
    CHECK(!game::cheat_event(true, "invulnerable", "0"));
    CHECK(!game::cheat_event(true, "win", "extra"));
    CHECK(!game::cheat_event(false, "credits", "500"));
    CHECK(!game::cheat_event(true, "credits", "-1"));
    CHECK(!game::cheat_event(true, "credits", "42 bad"));
    const float balance = s.galaxy()->credits(s.local_player());
    auto grant = game::cheat_event(true, "credits", "500");
    CHECK(grant && s.submit(*grant).ok());
    CHECK(!s.port_stats().cheated && s.galaxy()->credits(s.local_player()) == balance);
    s.tick();
    s.tick();
    CHECK(s.port_stats().cheated && s.galaxy()->credits(s.local_player()) == balance + 500);

    auto send = [&](std::string_view name, std::string_view args = {}) {
        CHECK(!game::cheat_event(false, name, args));
        const auto command = game::cheat_event(true, name, args);
        CHECK(command && s.submit(*command).ok());
        s.tick();
        s.tick();
    };
    for (int i = 0; i < 4000 && !s.in_battle(); ++i) {
        if (s.battle_choice_pending()) CHECK(s.choose_battle(galactic::BattleChoice::Fight));
        s.tick();
    }
    CHECK(s.in_battle());
    if (!s.in_battle()) return;
    for (int i = 0; i < 60; ++i) s.tick();
    const auto& b = *s.battle();
#ifdef ALAMO_DEV_TOOLS
    const uint32_t target = 1u - b.environment_index();
    CHECK(s.submit(game::environment_cheat(static_cast<int32_t>(target))).ok());
    s.tick();
    s.tick();
    CHECK(b.environment_index() == target);
#endif
    const size_t before = b.units().size();
    send("spawn", "GS_Corvette");
    CHECK(b.units().size() == before + 1);
    if (b.units().size() <= before) return;
    const auto id = b.units()[before].id;
    CHECK(b.units()[before].type == data.rules.find_type("GS_Corvette"));
    CHECK(b.combat().owner(id) == s.local_player());
    CHECK(!(b.combat().flags(id) & tactical::combat::kUnitInvulnerable));
    send("invulnerable", std::to_string(id));
    CHECK(b.combat().flags(id) & tactical::combat::kUnitInvulnerable);
    send(win ? "win" : "lose");
    CHECK(b.victory_declared());
    CHECK(b.victory_declared_player() == (win ? 0 : 1));

    commands::CommandRecording decoded;
    CHECK(commands::CommandRecording::from_bytes(rec.to_bytes(), decoded));
    const auto& live = s.host().crc_log();
    CHECK(!live.records.empty());
    const auto report = jobs::check_worker_counts([&](int32_t workers) {
        jobs::JobSystem replay_jobs(jobs::JobSystemConfig{workers});
        game::GameSession replay(data, replay_jobs, spec);
        CHECK(replay.start(nullptr, &decoded));
        for (uint64_t tick = 0; tick < s.host().frame(); ++tick) replay.tick();
        CHECK(replay.port_stats().cheated);
        return replay.host().crc_log();
    });
    CHECK(report.ok());
    CHECK(report.first.records.size() == live.records.size() && !first_divergence(live, report.first).diverged);
    for (const auto& r : report.runs)
        std::printf("cheats (%s), %d workers: %s\n", win ? "win" : "lose", r.workers, r.vs_first.message.c_str());
    if (!live.records.empty())
        std::printf("cheats (%s), %zu records through tick %" PRIu64 ", CRC %016" PRIx64 "\n",
                    win ? "win" : "lose", live.records.size(), live.records.back().tick, live.records.back().combined);
}

// A skirmish saved through the menus' path (save_game) on the galactic map, loaded into a new session: the load continues
// the saving run bit for bit; another seed / fleet / a non-game save / a corrupt file / a system without a save are
// refused with a reason.
void save_load_test(const game::GameData& data, game::SessionSpec spec) {
    spec.animation = false;  // N1: the anim chunk is n2-tai / n2-host's (the FoC save check covers the full session)
    const fs::path dir = fs::temp_directory_path() / "alamo_game_save_load_test";
    std::error_code ec;
    remove_all_long(dir, ec);
    const std::string d = path_to_utf8(dir);
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    commands::CommandRecording rec;
    std::string path, err;
    uint64_t save_tick = 0, after = 0, battle_tick = 0, battle_after = 0;
    std::string battle_path;
    CrcLog log_a, log_battle;
    {
        game::GameSession a(data, js, spec);
        std::vector<std::string> diag;
        CHECK(a.start(&diag, nullptr, &rec));
        if (!a.started()) return;
        for (int i = 0; i < 20; ++i) a.tick();
        const std::string why = a.save_blocker();
        std::printf("save / load: blocker at tick %" PRIu64 ": '%s'\n", a.host().frame(), why.c_str());
        CHECK(why.empty() && a.check_save().empty());
        const game::SaveMeta meta = a.save_meta("x", 1);
        CHECK(meta.kind == "skirmish" && meta.campaign == "GS_SPACE" && meta.faction == "Rebel" && meta.tick == a.host().frame() && meta.week == 0);
        CHECK(meta.game_seconds == 0);  // no battle yet
        CHECK(game::save_game(a, d, "Skirmish: test", "", game::unix_now(), &path, &err));
        if (!err.empty()) std::printf("  save: %s\n", err.c_str());
        save_tick = a.host().frame();
        CHECK(game::save_exists(d, "Skirmish_ test") && path == game::save_path(d, "Skirmish_ test"));
        // On to the battle (the choice answered 10 ticks after it is asked) and 60 battle ticks.
        uint64_t asked = 0, t = 0;
        while (t < 4000 && !a.in_battle()) {
            if (a.battle_choice_pending()) {
                if (asked == 0) asked = t;
                if (t >= asked + 10) a.choose_battle(galactic::BattleChoice::Fight);
            }
            a.tick();
            ++t;
        }
        CHECK(a.in_battle());
        for (int i = 0; i < 60; ++i) a.tick();
        // N1 stage 2: a save DURING the battle (the menus' path), then 120 more battle ticks.
        const std::string in_battle = a.save_blocker().empty() ? a.check_save() : a.save_blocker();
        std::printf("save / load: in battle at tick %" PRIu64 ": %s\n", a.host().frame(),
                    in_battle.empty() ? "saveable (stage 2)" : in_battle.c_str());
        CHECK(in_battle.empty() && a.in_battle());
        // a skirmish's save label shows the battle clock, not the galactic one (which ran through the fleet's hop).
        const game::SaveMeta battle_meta = a.save_meta("x", 0);
        const uint64_t battle_seconds = a.battle()->frame() / 30u, galactic_seconds = static_cast<uint64_t>(a.galaxy()->frame()) / 30u;
        std::printf("save / load: skirmish clock: battle %" PRIu64 " s, galaxy %" PRIu64 " s, label %s\n", battle_seconds, galactic_seconds,
                    game::save_label(battle_meta).c_str());
        CHECK(battle_meta.game_seconds == battle_seconds && battle_seconds < galactic_seconds);
        CHECK(game::save_game(a, d, "In battle", "", game::unix_now(), &battle_path, &err));
        battle_tick = a.host().frame();
        for (int i = 0; i < 120; ++i) a.tick();
        after = a.host().frame() - save_tick;
        battle_after = a.host().frame() - battle_tick;
        log_a = records_from(a.host().crc_log(), save_tick);
        log_battle = records_from(a.host().crc_log(), battle_tick);
    }
    const std::vector<game::SaveEntry> list = game::list_saves(d);
    CHECK(list.size() == 2);
    for (const game::SaveEntry& e : list)
        CHECK(e.readable && e.meta.kind == "skirmish" && e.tick == (e.name == "In battle" ? battle_tick : save_tick));
    SaveFile f;
    CHECK(SaveFile::read_file(path, f, &err));
    game::SessionSpec back;
    CHECK(game::GameSession::spec_from_save(f, back, &err));
    CHECK(back.kind == game::SessionKind::Skirmish && back.skirmish_map == "GS_SPACE" && back.seed == spec.seed &&
          back.skirmish.units_human == spec.skirmish.units_human && back.skirmish.units_ai == spec.skirmish.units_ai &&
          back.skirmish.ground_human == spec.skirmish.ground_human && back.ask_battle_choice && !back.animation &&
          back.battle_max_frames == spec.battle_max_frames);
    back.skirmish_map_data = spec.skirmish_map_data;  // in-memory test map (not saved)
    // B: loaded, replaying the saving run's own stream (tick-0 recording) from the save.
    {
        game::GameSession b(data, js, back);
        CHECK(b.start_from_save(f, &err, &rec));
        CHECK(!b.port_stats().cheated);
        commands::CommandRecording replayed;
        std::vector<std::string> entry_diag;
        CHECK(game::enter_game_session(b, replayed, &rec, {}, entry_diag));
        CHECK(replayed.to_bytes() == rec.to_bytes());
        if (!err.empty()) std::printf("  load: %s\n", err.c_str());
        CHECK(b.loaded() && b.host().frame() == save_tick && b.load_report().ok());
        for (uint64_t i = 0; i < after; ++i) b.tick();
        const CrcDivergence dv = first_divergence(log_a, b.host().crc_log());
        std::printf("save / load: saved at %" PRIu64 ", +%" PRIu64 " ticks: loaded + replay vs original: %zu vs %zu records: %s\n", save_tick,
                    after, b.host().crc_log().records.size(), log_a.records.size(), dv.message.c_str());
        CHECK(!dv.diverged && b.host().crc_log().records.size() == log_a.records.size() && !log_a.records.empty());
        CHECK(!b.save_blocker().empty());  // a replay is never saved
    }
    // C: loaded live (records on from the save), answering the battle choice the same way.
    {
        game::GameSession c(data, js, back);
        commands::CommandRecording rc;
        CHECK(c.start_from_save(f, &err));
        std::vector<std::string> entry_diag;
        CHECK(game::enter_game_session(c, rc, nullptr, {}, entry_diag));
        CHECK(c.loaded() && c.save_blocker().empty());
        CHECK(c.check_save().empty());  // the loaded session saves again
        c.tick();
        CHECK(rc.from_save.has_value() && *rc.from_save == c.load_point());
    }
    // N1 stage 2: the battle save loads into a rebuilt galaxy (SimHost::load's two passes push the saved battle), then
    // continues identically - replaying the original stream (D) and live with nothing more to answer (E).
    {
        SaveFile fb;
        game::SessionSpec bs;
        CHECK(SaveFile::read_file(battle_path, fb, &err) && game::GameSession::spec_from_save(fb, bs, &err));
        bs.skirmish_map_data = spec.skirmish_map_data;
        for (const bool replay : {true, false}) {
            game::GameSession b(data, js, bs);
            const bool ok = b.start_from_save(fb, &err, replay ? &rec : nullptr);
            if (!ok) std::printf("  battle load: %s\n", err.c_str());
            CHECK(ok && b.loaded() && b.host().frame() == battle_tick && b.in_battle());
            if (!ok) continue;
            for (uint64_t i = 0; i < battle_after; ++i) b.tick();
            const CrcDivergence dv = first_divergence(log_battle, b.host().crc_log());
            std::printf("save / load: battle save at %" PRIu64 " (%zu chunks), +%" PRIu64 " ticks: %s vs original: %zu vs %zu records: %s\n",
                        battle_tick, fb.chunks().size(), battle_after, replay ? "loaded + replay" : "loaded live",
                        b.host().crc_log().records.size(), log_battle.records.size(), dv.message.c_str());
            CHECK(!dv.diverged && b.host().crc_log().records.size() == log_battle.records.size() && !log_battle.records.empty());
        }
    }
    // Refusals: another seed / fleet (SessionDescriptor::mismatch), a non-game save, a corrupt file, a pending system.
    auto refused = [&](game::SessionSpec s, const char* what) {
        game::GameSession r(data, js, std::move(s));
        std::string e;
        const bool ok = r.start_from_save(f, &e);
        std::printf("save / load: %s: %s\n", what, ok ? "LOADED" : e.c_str());
        CHECK(!ok && !e.empty());
    };
    game::SessionSpec other = back;
    other.seed = back.seed + 1;
    refused(other, "other seed");
    other = back;
    other.skirmish.units_ai = {"GS_Frigate"};
    refused(other, "other AI fleet");
    {
        SaveFile foreign;
        sim::SessionDescriptor sd;
        sd.kind = "galactic";
        ByteWriter w;
        sd.write(w);
        foreign.add("session", sim::SessionDescriptor::kVersion, w);
        game::SessionSpec s;
        CHECK(!game::GameSession::spec_from_save(foreign, s, &err) && err.find("galactic") != std::string::npos);
        CHECK(!game::GameSession::spec_from_save(SaveFile{}, s, &err));
    }
    write_file(dir / "corrupt.alsv", "ALSV but not really");
    CHECK(game::load_game(data, js, game::save_path(d, "corrupt"), &err) == nullptr && !err.empty());
    std::printf("save / load: corrupt file: %s\n", err.c_str());
    {
        game::GameSession p(data, js, spec);
        CHECK(p.start(nullptr, nullptr, nullptr));
        sim::SaveParticipant part;
        part.name = "pending_test";
        part.write = [](ByteWriter&) {};  // a participant that writes nothing (the LoadReport / check_save path)
        part.read = [](ByteReader&) { return false; };
        p.host().add_save_participant(std::move(part));
        p.tick();
        const std::string why = p.check_save();
        std::printf("save / load: pending system: %s\n", why.c_str());
        CHECK(why.rfind("pending_test: pending", 0) == 0);
        CHECK(!game::save_game(p, d, "pending", "", 1, nullptr, &err) && !game::save_exists(d, "pending"));
    }
    remove_all_long(dir, ec);
}

// #957 (DECISIONS.md "A save records its CRC when it is written"): asking whether the game can be saved records no CRC;
// a written save records one at the save tick (one however many saves share the tick); a refused save and a failed write
// record none. The cadence is 30 so the save tick (off the grid) has no record of its own.
void save_crc_record_test(const game::GameData& data, game::SessionSpec spec) {
    spec.animation = false;
    const fs::path dir = fs::temp_directory_path() / "alamo_game_save_crc_test";
    std::error_code ec;
    remove_all_long(dir, ec);
    fs::create_directories(dir, ec);
    const std::string d = path_to_utf8(dir);
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    std::string err;
    auto has_record = [](const CrcLog& log, uint64_t tick) {
        for (const CrcRecord& r : log.records)
            if (r.tick == tick) return true;
        return false;
    };
    {
        game::GameSession a(data, js, spec);
        CHECK(a.start(nullptr, nullptr, nullptr));
        if (!a.started()) return;
        a.host().set_crc_cadence(30, 0);
        for (int i = 0; i < 20; ++i) a.tick();
        const uint64_t tick = a.host().frame();
        CHECK(tick % 30 != 0);
        const size_t before = a.host().crc_log().records.size();
        CHECK(a.check_save().empty());
        a.tick();  // the check's cache is dropped: a second check at a new tick
        const uint64_t tick2 = a.host().frame();
        CHECK(tick2 % 30 != 0 && a.check_save().empty() && a.check_save().empty());
        CHECK(a.host().crc_log().records.size() == before && !has_record(a.host().crc_log(), tick) &&
              !has_record(a.host().crc_log(), tick2));
        // A failed write (the folder cannot be made: a file is in the way) records none.
        write_file(dir / "blocked", "a file, not a folder");
        CHECK(!game::save_game(a, path_to_utf8(dir / "blocked" / "saves"), "crc", "", 1, nullptr, &err));
        CHECK(a.host().crc_log().records.size() == before);
        // A written save records the save tick, once however many saves share it.
        CHECK(game::save_game(a, d, "crc", "", 1, nullptr, &err));
        CHECK(a.host().crc_log().records.size() == before + 1 && a.host().crc_log().records.back().tick == tick2);
        CHECK(game::save_game(a, d, "crc again", "", 1, nullptr, &err));
        CHECK(a.host().crc_log().records.size() == before + 1);
        std::printf("save CRC record: checks at ticks %" PRIu64 " / %" PRIu64 " recorded none, the save at %" PRIu64 " one\n", tick, tick2, tick2);
    }
    {  // a refused save (a system that cannot be saved yet) records none
        game::GameSession p(data, js, spec);
        CHECK(p.start(nullptr, nullptr, nullptr));
        if (!p.started()) return;
        p.host().set_crc_cadence(30, 0);
        sim::SaveParticipant part;
        part.name = "pending_test";
        part.write = [](ByteWriter&) {};
        part.read = [](ByteReader&) { return false; };
        p.host().add_save_participant(std::move(part));
        for (int i = 0; i < 20; ++i) p.tick();
        const size_t before = p.host().crc_log().records.size();
        CHECK(!p.check_save().empty() && !game::save_game(p, d, "pending", "", 1, nullptr, &err));
        CHECK(p.host().crc_log().records.size() == before && !has_record(p.host().crc_log(), p.host().frame()));
    }
    remove_all_long(dir, ec);
}

// #921: the linked battle's banner answered (Begin sent) and saved before the banner goes down: the loaded session does
// not offer the banner again, and the Begin in flight still starts the linked battle.
void linked_banner_save_real_test() {
    const game::GameData* data_ptr = require_shared_foc("linked banner save (real data)");
    if (!data_ptr) return;
    const game::GameData& data = *data_ptr;
    std::string err;
    game::SessionSpec spec;
    spec.kind = game::SessionKind::Campaign;
    spec.campaign = "Full_Story_Campaign_Underworld";
    spec.faction = "Underworld";
    spec.seed = 11;
    spec.ask_battle_choice = true;
    spec.animation = false;
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SaveFile f;
    {
        game::GameSession a(data, js, spec);
        CHECK(a.start(nullptr, nullptr, nullptr));
        if (!a.started() || !a.galaxy() || !a.battles()) return;
        // a P13 = 1 record queued before the first tick (the campaign's own Kessel record is then refused): Kessel, the
        // Underworld attacking (test_game_save.cpp "story link banner").
        sim::CampaignMissions::LinkedRecord rec;
        rec.kind = galactic::ConflictKind::Land;
        const auto& planets = a.galaxy()->map().planets;
        for (size_t p = 0; p < planets.size(); ++p)
            if (ascii_iequals(planets.name[p], "Kessel")) rec.planet = static_cast<PlanetIndex>(p);
        rec.attacker = a.local_player();
        rec.map = "UM01_A_Crimelord_Unleashed.TED";
        rec.defender = "Empire";
        rec.resolution = galactic::LinkedResolution::RetreatPlayer;
        rec.banner = true;
        CHECK(rec.planet != kInvalidPlanet && a.battles()->missions().queue_linked(rec));
        for (uint64_t i = 0; i < 40 && !a.linked_banner_pending() && !a.in_battle(); ++i) a.tick();
        CHECK(a.linked_banner_pending());
        if (!a.linked_banner_pending()) return;
        CHECK(a.begin_linked() && !a.linked_banner_pending());
        const std::string why = a.check_save();
        std::printf("linked banner save (real data): answered, banner up %d, save: %s\n", a.battles()->missions().linked_banner_up() ? 1 : 0,
                    why.empty() ? "allowed" : why.c_str());
        CHECK(why.empty() && a.battles()->missions().linked_banner_up() && a.save(f, a.save_meta("banner", 1), &err));
    }
    game::SessionSpec back;
    CHECK(game::GameSession::spec_from_save(f, back, &err));
    game::GameSession b(data, js, back);
    const bool ok = b.start_from_save(f, &err);
    if (!ok) std::printf("  linked banner load: %s\n", err.c_str());
    CHECK(ok);
    if (!ok) return;
    std::printf("linked banner save (real data): loaded, banner up %d, pending %d\n", b.battles()->missions().linked_banner_up() ? 1 : 0,
                b.linked_banner_pending() ? 1 : 0);
    CHECK(!b.linked_banner_pending() && !b.begin_linked());
    for (uint64_t i = 0; i < 40 && !b.in_battle(); ++i) b.tick();
    CHECK(b.in_battle() && b.battle()->request().linked && !b.linked_banner_pending());
}

// #912: tight fleet cohesion set in a battle survives a save and load. The battle saves each player's setting; the loaded
// session takes the local player's preference from it, so the first tick after the load sends no "loose" command.
void cohesion_load_test(const game::GameData& data, game::SessionSpec spec) {
    spec.animation = false;
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    SaveFile f;
    std::string err;
    {
        game::GameSession a(data, js, spec);
        CHECK(a.start(nullptr, nullptr, nullptr));
        if (!a.started()) return;
        uint64_t asked = 0, t = 0;
        while (t < 4000 && !a.in_battle()) {
            if (a.battle_choice_pending()) {
                if (asked == 0) asked = t;
                if (t >= asked + 10) a.choose_battle(galactic::BattleChoice::Fight);
            }
            a.tick();
            ++t;
        }
        CHECK(a.in_battle());
        if (!a.in_battle()) return;
        for (int i = 0; i < 10; ++i) a.tick();
        CHECK(a.set_fleet_cohesion(true));
        for (int i = 0; i < 3; ++i) a.tick();
        const uint8_t local = static_cast<uint8_t>(a.local_player());
        CHECK(a.battle() && a.battle()->fleet_cohesion(local));
        CHECK(a.check_save().empty() && a.save(f, a.save_meta("cohesion", 1), &err));
    }
    game::SessionSpec back;
    CHECK(game::GameSession::spec_from_save(f, back, &err));
    back.skirmish_map_data = spec.skirmish_map_data;
    game::GameSession b(data, js, back);
    const bool ok = b.start_from_save(f, &err);
    if (!ok) std::printf("  cohesion load: %s\n", err.c_str());
    CHECK(ok && b.in_battle());
    if (!ok || !b.in_battle()) return;
    const uint8_t local = static_cast<uint8_t>(b.local_player());
    CHECK(b.fleet_cohesion());  // the preference is the loaded battle's
    for (int i = 0; i < 3; ++i) b.tick();
    const bool tight = b.battle() && b.battle()->fleet_cohesion(local);
    std::printf("cohesion after load: preference %d, battle %d\n", b.fleet_cohesion() ? 1 : 0, tight ? 1 : 0);
    CHECK(tight && b.fleet_cohesion());
}

// #950: the synthetic form of game_options_load_real_test (#914). A campaign (GS_GC of make_data) started with the
// Advanced Game Options is saved, loaded back with its options, and continues with the CRC of the run never saved.
void game_options_load_test(const game::GameData& data) {
    game::SessionSpec spec;
    spec.kind = game::SessionKind::Campaign;
    spec.campaign = "GS_GC";
    spec.faction = "Empire";
    spec.seed = 9;
    spec.animation = false;
    spec.game_options = true;
    spec.start_credits = 12345;
    spec.start_tech = 2;
    spec.max_tech = 4;
    spec.auto_resolve_option = ui::kAutoResolveNever;
    spec.random_events = true;
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    SaveFile f;
    std::string err;
    uint64_t save_tick = 0;
    constexpr uint64_t kAfter = 60;
    CrcLog log_a;
    {
        game::GameSession a(data, js, spec);
        std::vector<std::string> diag;
        CHECK(a.start(&diag, nullptr, nullptr));
        for (const std::string& m : diag) std::printf("  game options start: %s\n", m.c_str());
        if (!a.started()) return;
        const int32_t me = a.local_player();
        CHECK(a.galaxy()->credits(me) == 12345.0f);  // the options replace the campaign's 1000
        CHECK(a.galaxy()->players()[static_cast<size_t>(me)].tech_level == 2 && a.galaxy()->max_tech_level(me) == 4);
        CHECK(!a.battles()->conflicts().config().overrun_check);  // "never" skips the overrun check
        for (int i = 0; i < 30; ++i) a.tick();
        CHECK(a.check_save().empty() && a.save(f, a.save_meta("options", 1), &err));
        if (!err.empty()) std::printf("  game options save: %s\n", err.c_str());
        save_tick = a.host().frame();
        for (uint64_t i = 0; i < kAfter; ++i) a.tick();
        log_a = records_from(a.host().crc_log(), save_tick);
    }
    game::SessionSpec back;
    CHECK(game::GameSession::spec_from_save(f, back, &err));
    CHECK(back.kind == game::SessionKind::Campaign && back.campaign == "GS_GC" && back.game_options &&
          back.start_credits == 12345 && back.start_tech == 2 && back.max_tech == 4 &&
          back.auto_resolve_option == ui::kAutoResolveNever && back.random_events && back.interventions_enabled());
    game::GameSession b(data, js, back);
    const bool ok = b.start_from_save(f, &err);
    if (!ok) std::printf("  game options load: %s\n", err.c_str());
    CHECK(ok && b.load_report().ok() && !b.load_report().different_data && b.host().frame() == save_tick);
    if (!ok) return;
    CHECK(!b.battles()->conflicts().config().overrun_check);
    for (uint64_t i = 0; i < kAfter; ++i) b.tick();
    const CrcDivergence dv = first_divergence(log_a, b.host().crc_log());
    std::printf("game options load: saved at %" PRIu64 ", +%" PRIu64 " ticks: loaded vs original: %zu vs %zu records: %s\n",
                save_tick, kAfter, b.host().crc_log().records.size(), log_a.records.size(), dv.message.c_str());
    CHECK(!dv.diverged && b.host().crc_log().records.size() == log_a.records.size() && !log_a.records.empty());
}

// #914: a campaign started with the Advanced Game Options (other credits and tech, auto-resolve never, random events on)
// is saved and loaded back: no data mismatch, the same options and the same overrun check as the saving session.
void game_options_load_real_test() {
    const game::GameData* data_ptr = require_shared_foc("game options load (real data)");
    if (!data_ptr) return;
    const game::GameData& data = *data_ptr;
    std::string err;
    game::SessionSpec spec;
    spec.kind = game::SessionKind::Campaign;
    spec.campaign = "Sandbox_Heart_Of_The_Maw_Empire";
    spec.faction = "Empire";
    spec.seed = 5;
    spec.animation = false;
    spec.game_options = true;
    spec.start_credits = 12345;
    spec.start_tech = 2;
    spec.max_tech = 4;
    spec.auto_resolve_option = ui::kAutoResolveNever;
    spec.random_events = true;
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SaveFile f;
    bool saved_overrun = true;
    {
        game::GameSession a(data, js, spec);
        CHECK(a.start(nullptr, nullptr, nullptr));
        if (!a.started()) return;
        for (int i = 0; i < 30; ++i) a.tick();
        saved_overrun = a.battles()->conflicts().config().overrun_check;
        CHECK(!saved_overrun);  // "never" skips the overrun check
        CHECK(a.check_save().empty() && a.save(f, a.save_meta("options", 1), &err));
    }
    game::SessionSpec back;
    CHECK(game::GameSession::spec_from_save(f, back, &err));
    CHECK(back.game_options && back.start_credits == 12345 && back.start_tech == 2 && back.max_tech == 4 &&
          back.auto_resolve_option == ui::kAutoResolveNever && back.random_events && back.interventions_enabled());
    game::GameSession b(data, js, back);
    const bool ok = b.start_from_save(f, &err);
    std::printf("game options load (real data): %s\n", ok ? "loaded" : err.c_str());
    CHECK(ok && !b.load_report().different_data);
    if (!ok) return;
    CHECK(b.battles()->conflicts().config().overrun_check == saved_overrun);
}

}  // namespace

// L1/S4 wave 1: UI transitions -> story notifications (galactic view), one-shot events, the command codec.
static void story_ui_test() {
    using E = sim::StoryUiEvent;
    game::StoryUiFeed f;
    auto kinds = [](const std::vector<sim::StoryUiNotification>& v) {
        std::vector<E> k;
        for (const auto& n : v) k.push_back(n.kind);
        return k;
    };
    game::StoryUiView v;
    f.observe(v);
    CHECK(f.take().empty());  // nothing selected, nothing zoomed
    v.selection = {12, 7, 0, 7};
    f.observe(v);
    auto out = f.take();
    CHECK(out.size() == 2 && out[0].kind == E::SelectUnit && out[0].object == 7 && out[1].object == 12 && out[0].player == -1);
    f.observe(v);
    CHECK(f.take().empty());  // the same selection: no repeat
    v.selection = {12, 30};
    f.observe(v);
    out = f.take();
    CHECK(out.size() == 1 && out[0].object == 30);  // the new member only
    v.planet = 100;
    f.observe(v);
    out = f.take();
    CHECK(kinds(out) == std::vector<E>{E::SelectPlanet} && out[0].object == 100);
    v.zoomed = true;  // zoom planet unknown -> the selected planet
    f.observe(v);
    out = f.take();
    // the zoom state change also raises GENERIC zoomed_in / zoomed_out
    CHECK(kinds(out) == (std::vector<E>{E::ZoomIntoPlanet, E::Generic}) && out[0].object == 100 && out[1].name == "zoomed_in");
    f.observe(v);
    CHECK(f.take().empty());
    v.zoom_planet = 101;  // re-targeted while zoomed: out of the old one, into the new one
    f.observe(v);
    out = f.take();
    CHECK(kinds(out) == (std::vector<E>{E::ZoomOutPlanet, E::ZoomIntoPlanet}) && out[0].object == 100 && out[1].object == 101);
    v.zoomed = false;
    f.observe(v);
    out = f.take();
    CHECK(kinds(out) == (std::vector<E>{E::ZoomOutPlanet, E::Generic}) && out[0].object == 101 && out[1].name == "zoomed_out");
    v.corruption_planet = 100;
    f.observe(v);
    out = f.take();
    CHECK(kinds(out) == std::vector<E>{E::OpenCorruption} && out[0].object == 100);
    f.observe(v);
    CHECK(f.take().empty());  // still open: once
    v.planet = 0;
    v.corruption_planet = 0;
    f.observe(v);
    CHECK(f.take().empty());  // deselect / close raise nothing
    // special dialogs and HUD drags raise their STORY_GENERIC names once per opening / drag
    v.special_kind = galactic::kSpecialBlackMarket;
    v.drag = 1;
    f.observe(v);
    out = f.take();
    CHECK(out.size() == 2 && out[0].name == "open_black_market_menu" && out[1].name == "start_fleet_drag");
    f.observe(v);
    CHECK(f.take().empty());
    v.special_kind = 0;
    v.drag = 2;
    f.observe(v);
    out = f.take();
    CHECK(out.size() == 1 && out[0].name == "start_land_drag");
    v.drag = 0;
    f.observe(v);
    CHECK(f.take().empty());
    f.click_gui("b_Create_00");
    f.click_gui("");
    f.speech_done("UW_ACT01_G01_01");
    f.movie_done("Empire_Win_Deathstar");
    f.generic("battle_end_closed");
    f.mission_lost("Story_Plots_Empire_ActI_M02_LAND.xml");
    out = f.take();
    CHECK(kinds(out) == (std::vector<E>{E::ClickGui, E::SpeechDone, E::MovieDone, E::Generic, E::MissionLost}));
    CHECK(out.size() == 5 && out[0].name == "b_Create_00" && out[4].name == "Story_Plots_Empire_ActI_M02_LAND.xml");
    CHECK(f.raised(E::SelectUnit) == 3 && f.raised(E::ZoomOutPlanet) == 2 && f.raised_total() == 19);
    f.reset();
    v = {};
    v.selection = {12};
    f.observe(v);
    CHECK(f.take().size() == 1);  // after reset: compared with an empty view again
    // Command codec: kind, object and name survive; other events / bad payloads are refused.
    sim::StoryUiNotification n;
    n.kind = E::OpenCorruption;
    n.player = 3;
    n.object = 0x01020304;
    n.name = "Kuat";
    const commands::EventData ev = game::story_ui_event(n);
    sim::StoryUiNotification back;
    CHECK(game::read_story_ui_event(ev, back));
    CHECK(back.kind == E::OpenCorruption && back.object == 0x01020304 && back.name == "Kuat" && back.player == -1);
    n.name.assign(400, 'x');
    CHECK(game::read_story_ui_event(game::story_ui_event(n), back) && back.name.size() == game::kStoryUiMaxName);
    CHECK(!game::read_story_ui_event(game::tactical_auto_resolve_event(), back));
    // the story Esc command is a data-free PortExtension of its own subtype, not a story UI event.
    CHECK(game::story_esc_event().type() == commands::EventType::PortExtension &&
          game::story_esc_event().u("subtype") == game::kStoryEscSubtype && game::story_esc_event().bytes_view("data").empty());
    CHECK(!game::read_story_ui_event(game::story_esc_event(), back));
    const uint8_t bad[5] = {static_cast<uint8_t>(E::Count), 0, 0, 0, 0};
    CHECK(!game::read_story_ui_event(commands::ev::port_extension(game::kStoryUiSubtype, std::span<const uint8_t>(bad, 5)), back));
    CHECK(!back.tactical);  // the old payload layout (bit 7 clear) decodes as galactic
    // Tactical (battle screen): the first battle observation only records (galactic ids carried over the push); then the
    // newly selected battle ids, and the clicks / speech ends raised during the battle carry `tactical`.
    f.reset();
    (void)f.take();
    f.set_battle(true);
    f.observe_battle({5, 9});
    CHECK(f.take().empty());
    f.observe_battle({9, 0, 21, 21});
    out = f.take();
    CHECK(out.size() == 1 && out[0].kind == E::SelectUnit && out[0].object == 21 && out[0].tactical);
    f.click_gui("b_reinforcement");
    f.speech_done("TUT_M05_LAND_01");
    f.movie_done("Any");
    out = f.take();
    CHECK(kinds(out) == (std::vector<E>{E::ClickGui, E::SpeechDone, E::MovieDone}) && out[0].tactical && out[1].tactical &&
          !out[2].tactical && out[0].name == "b_reinforcement");
    f.set_battle(false);
    f.speech_done("X");
    f.set_battle(true);
    f.observe_battle({21});  // a new battle: seeded again
    out = f.take();
    CHECK(out.size() == 1 && !out[0].tactical);
    n.kind = E::SelectUnit;
    n.tactical = true;
    n.object = 77;
    n.name.clear();
    const commands::EventData tev = game::story_ui_event(n);
    CHECK(game::read_story_ui_event(tev, back) && back.kind == E::SelectUnit && back.tactical && back.object == 77);
    CHECK(tev.bytes_view("data").size() == 5 && tev.bytes_view("data")[0] == (game::kStoryUiTacticalBit | 0u));
    // Story reward media: START_MOVIE Param1, MULTIMEDIA Param8 (trimmed); other rewards / empty params: nothing.
    std::vector<game::StoryMediaCue> media;
    game::story_reward_media("START_MOVIE", {" Empire_Win_Deathstar "}, media);
    game::story_reward_media("MULTIMEDIA", {"TEXT_SPEECH_X", "-1", "", "", "", "", "", "EMPIRE_ACT01_MISSION_TWO_20"}, media);
    game::story_reward_media("MULTIMEDIA", {"TEXT_SPEECH_X", "-1"}, media);
    game::story_reward_media("SCREEN_TEXT", {"TEXT_A"}, media);
    game::story_reward_media("START_MOVIE", {}, media);
    CHECK(media.size() == 2 && media[0].kind == game::StoryMediaCue::Kind::Movie && media[0].name == "Empire_Win_Deathstar" &&
          media[1].kind == game::StoryMediaCue::Kind::Speech && media[1].name == "EMPIRE_ACT01_MISSION_TWO_20");
    // FIXPASS_GALACTIC §4.2: MULTIMEDIA Param9 *_Loop (any case) = the talking head, "-1" / "" = none; STOP_COMMANDBAR_MOVIE ends it.
    media.clear();
    game::story_reward_media("MULTIMEDIA", {"T", "-1", "", "", "", "", "", "", " Tyber_loop "}, media);
    game::story_reward_media("MULTIMEDIA", {"T", "-1", "", "", "", "", "", "", "-1"}, media);
    game::story_reward_media("MULTIMEDIA", {"T", "-1", "", "", "", "", "", "", ""}, media);
    game::story_reward_media("STOP_COMMANDBAR_MOVIE", {}, media);
    CHECK(media.size() == 2 && media[0].kind == game::StoryMediaCue::Kind::AdvisorMovie && media[0].name == "Tyber_loop" && !media[0].loop &&
          media[1].kind == game::StoryMediaCue::Kind::AdvisorStop);
    // P10 / P2 are the loop flag (atoi, empty = 0); SPEECH P1 and COMMANDBAR_MOVIE P1 are cues; the head's name is not tested.
    media.clear();
    game::story_reward_media("MULTIMEDIA", {"T", "-1", "", "", "", "", "", "", "Han_Loop", "1"}, media);
    game::story_reward_media("MULTIMEDIA", {"T", "-1", "", "", "", "", "", "", "Han_Loop", "0"}, media);
    game::story_reward_media("MULTIMEDIA", {"T", "-1", "", "", "", "", "", "", "Plain_Name", "3"}, media);
    game::story_reward_media("SPEECH", {" EMPIRE_ACT04_MISSION_TEN_04 "}, media);
    game::story_reward_media("SPEECH", {}, media);
    game::story_reward_media("COMMANDBAR_MOVIE", {"Vader_Loop"}, media);
    game::story_reward_media("COMMANDBAR_MOVIE", {"Moff_Loop", "1"}, media);
    game::story_reward_media("COMMANDBAR_MOVIE", {"-1"}, media);
    CHECK(media.size() == 6);
    CHECK(media[0].kind == game::StoryMediaCue::Kind::AdvisorMovie && media[0].loop && !media[1].loop && media[2].name == "Plain_Name" && media[2].loop);
    CHECK(media[3].kind == game::StoryMediaCue::Kind::Speech && media[3].name == "EMPIRE_ACT04_MISSION_TEN_04");
    CHECK(media[4].kind == game::StoryMediaCue::Kind::AdvisorMovie && media[4].name == "Vader_Loop" && !media[4].loop);
    CHECK(media[5].name == "Moff_Loop" && media[5].loop);
    std::printf("story UI feed: %" PRIu64 " notifications raised\n", f.raised_total());
}

#ifdef ALAMO_GAME_HAVE_CONTROLS
// Radar feeds (radar_feed.hpp): asteroid fields, Default_Unit_Die, capture-point transitions, story blips (data-free).
void radar_feed_test() {
    namespace ta = tactical::abilities;
    // #1021 (0x362580 [H]): Is_Asteroid_Field, Is_Nebula and Is_Ion_Storm discs; Is_Impassable_Asteroid props and zero radius
    // are left out.
    ta::SpaceField f[5];
    f[0].kinds = ta::kFieldAsteroid;
    f[0].x = 10;
    f[0].y = 20;
    f[0].radius = 300;
    f[1].kinds = ta::kFieldNebula;
    f[1].radius = 500;
    f[2].kinds = ta::kFieldImpassable;
    f[2].x = -5;
    f[2].radius = 120;
    f[3].kinds = ta::kFieldIonStorm;
    f[3].radius = 50;
    f[4].kinds = ta::kFieldAsteroid;  // radius 0
    const std::vector<ui::RadarField> rf = game::radar_asteroid_fields(f);
    CHECK(rf.size() == 3 && rf[0].x == 10.0f && rf[0].y == 20.0f && rf[0].radius == 300.0f && rf[1].radius == 500.0f && rf[2].radius == 50.0f);
    const ui::RadarFieldPaint paint{rf, -1000, -1000, 1000, 1000};
    ui::RadarImage img;
    img.build(32, {}, 0, 0, {}, 0, 0, ui::Rgba8{25, 66, 120, 100}, paint);
    size_t painted = 0;
    for (size_t i = 3; i < img.rgba().size(); i += 4) painted += img.rgba()[i] != 0;
    CHECK(painted > 0 && painted < 32 * 32 / 2);
    {  // #1069 (0x268fb0 / FUN_1407d5cc0 [H]): a field whose model box the host knows is an axis-aligned ellipse at the
       // object's position; one it does not know keeps the Space_Obstacle_Radius disc. A field with no radius but a box is
       // kept. The box is the model's (centre, half extents) record (ModelClass vf +0x60 -> alHModel +0x108, 0x12e313 [H]),
       // which the field list 0x362580 copies to the record's +0x1c / +0x20: the semi-axes are 0.5 x the HALF extents
       // (a quarter of the box's full extent), not the half extents themselves.
        f[0].id = 7;
        f[4].id = 9;
        const game::RadarFieldBoxFn box = [](int32_t id, float& x, float& y, float& hx, float& hy) {
            if (id != 7 && id != 9) return false;
            x = id == 7 ? 100.0f : -200.0f;
            y = 0.0f;
            hx = 800.0f;
            hy = 200.0f;
            return true;
        };
        const std::vector<ui::RadarField> re = game::radar_asteroid_fields(f, box);
        CHECK(re.size() == 4 && re[0].x == 100.0f && re[0].rx == 400.0f && re[0].ry == 100.0f && re[1].rx == 0.0f &&
              re[1].radius == 500.0f && re[3].x == -200.0f);
        // the ellipse: a texel 250 units out along x is painted, one 650 units out along x (inside the half extent of
        // 800) is not, nor one 300 units out along y
        const ui::RadarField one = re[0];
        const ui::RadarFieldPaint ep{std::span<const ui::RadarField>(&one, 1), -1000, -1000, 1000, 1000};
        const std::vector<uint8_t> layer = ui::radar_field_layer(ep, 20);  // 100 units per texel, row 0 = min y
        const auto alpha = [&](float wx, float wy) {
            const auto tx = static_cast<size_t>((wx + 1000.0f) / 100.0f), ty = static_cast<size_t>((wy + 1000.0f) / 100.0f);
            return layer[(ty * 20 + tx) * 4 + 3];
        };
        CHECK(alpha(350.0f, 50.0f) > 0 && alpha(750.0f, 50.0f) == 0 && alpha(150.0f, 350.0f) == 0);
    }
    {  // #1143 (The Maw space skirmish): the radar fog is the FowGrid's processed cells as App::update_radar hands them over.
       // The local player sees a disc around its base in the north-west corner (-1500, 1500); the radar must clear its
       // top-left (the base colour shows: retail's dark disc) and fog its bottom-left (Space_FOW_Color laid over).
        terrain::FowGrid grid(terrain::make_fow_grid(-2000.0f, -2000.0f, 2000.0f, 2000.0f, terrain::kSpaceFowCellSize));
        for (uint32_t cy = 0; cy < grid.height(); ++cy)
            for (uint32_t cx = 0; cx < grid.width(); ++cx) {
                const std::array<float, 2> c = grid.desc().cell_center(cx, cy);
                grid.intensity()[static_cast<size_t>(cy) * grid.width() + cx] = std::hypot(c[0] + 1500.0f, c[1] - 1500.0f) < 450.0f ? 255 : 0;
            }
        std::vector<uint8_t> processed;
        grid.build_texels(terrain::fow_palette(terrain::kSpaceFowVisible, terrain::kSpaceFowColor), true, &processed);
        const ui::Rgba8 fow{25, 66, 120, 100};
        const ui::RadarFieldPaint world{{}, -2000, -2000, 2000, 2000};
        ui::RadarImage radar;
        radar.build(40, {}, 0, 0, processed, grid.width(), grid.height(), fow, world);  // 100 units per texel, row 0 = north
        const auto fog_alpha = [&](float wx, float wy) {
            const auto tx = static_cast<size_t>((wx + 2000.0f) / 100.0f), ty = static_cast<size_t>((2000.0f - wy) / 100.0f);
            return radar.rgba()[(ty * 40 + tx) * 4 + 3];
        };
        std::printf("radar fog #1143: player corner (-1500, 1500) a=%u, mirrored corner (-1500, -1500) a=%u\n", fog_alpha(-1500.0f, 1500.0f),
                    fog_alpha(-1500.0f, -1500.0f));
        CHECK(fog_alpha(-1500.0f, 1500.0f) == 0 && fog_alpha(-1500.0f, -1500.0f) == fow.a && fog_alpha(1500.0f, 1500.0f) == fow.a);
    }

    const data::XmlDocument doc = data::XmlDocument::parse(std::string_view(
        R"(<RadarMap><RadarMapEvents>
        <Radar_Map_Event name="Default_Unit_Die"><Event_Model_Name>I_minimap_death_target.alo</Event_Model_Name><Event_Duration>1.0</Event_Duration></Radar_Map_Event>
        <Radar_Map_Event name="Default_Control_Point_Transition"><Event_Model_Name>I_minimap_control_point.alo</Event_Model_Name><Event_Duration>1.0</Event_Duration></Radar_Map_Event>
        <Radar_Map_Event name="Interdict_Activated"><Event_Model_Name>I_minimap_beacon.alo</Event_Model_Name><Event_Single_Instance>Yes</Event_Single_Instance><Event_Persistent>Yes</Event_Persistent></Radar_Map_Event>
        </RadarMapEvents></RadarMap>)"));
    ui::RadarSettings cfg;
    CHECK(cfg.parse(doc.root()));
    ui::RadarEvents ev;
    game::RadarFeed feed;
    // Deaths: only the ones the local player sees, of radar-visible types.
    const game::RadarDeathNote deaths[] = {{1, 2, true, true}, {3, 4, false, true}, {5, 6, true, false}, {7, 8, true, true}};
    feed.deaths(deaths, cfg, ev);
    CHECK(ev.items().size() == 2 && ev.items()[0].type == "Default_Unit_Die" && ev.items()[1].x == 7.0f && feed.death_pings() == 2);
    ev.update(1.5f);
    CHECK(ev.items().empty());
    // Capture points: the ping plays once when the progress leaves 0 towards another controller than the owner.
    game::RadarCapturePointNote cp;
    cp.id = 40;
    cp.owner = 2;
    cp.pending = -1;
    cp.progress = 0.0f;
    cp.x = 100;
    cp.y = 50;
    cp.begin_event = "DEFAULT_CONTROL_POINT_TRANSITION";
    feed.capture_points(std::span<const game::RadarCapturePointNote>(&cp, 1), cfg, ev);
    CHECK(ev.items().empty());  // idle point
    cp.pending = 1;
    cp.progress = 0.1f;
    feed.capture_points(std::span<const game::RadarCapturePointNote>(&cp, 1), cfg, ev);
    CHECK(ev.items().size() == 1 && ev.items()[0].x == 100.0f && feed.transition_pings() == 1);
    cp.progress = 0.4f;  // still rising: no second ping
    feed.capture_points(std::span<const game::RadarCapturePointNote>(&cp, 1), cfg, ev);
    CHECK(ev.items().size() == 1 && feed.transition_pings() == 1);
    cp.progress = 0.0f;  // owner won it back, then a new attempt
    cp.pending = 2;
    feed.capture_points(std::span<const game::RadarCapturePointNote>(&cp, 1), cfg, ev);
    cp.pending = 1;
    cp.progress = 0.05f;
    cp.visible = false;  // fogged: the local player does not see it
    feed.capture_points(std::span<const game::RadarCapturePointNote>(&cp, 1), cfg, ev);
    CHECK(feed.transition_pings() == 1);
    // Story blips: upsert, follow the object, keep the last place when it is gone, removed when no longer listed.
    ui::RadarEvents bl;
    game::RadarBlipNote n[2];
    n[0].name = "objective_blip";
    n[0].x = 1;
    n[0].y = 2;
    n[1].name = "starbase_01_blip";
    n[1].x = 3;
    n[1].y = 4;
    feed.blips(n, bl);
    CHECK(bl.items().size() == 2);
    n[0].x = 10;
    n[1].valid = false;
    n[1].x = 99;
    feed.blips(n, bl);
    CHECK(bl.items().size() == 2 && bl.items()[0].x == 10.0f && bl.items()[1].x == 3.0f);  // moved / kept
    feed.blips(std::span<const game::RadarBlipNote>(n, 1), bl);
    CHECK(bl.items().size() == 1 && bl.items()[0].type == "objective_blip");
    feed.blips({}, bl);
    CHECK(bl.items().empty());

    // #69 t06 (legacy docs/re/TRU1_GRAVITY_FIELD.md §1.2 [H]): a gravity control generator that comes under base power raises
    // the persistent Interdict_Activated at itself; losing the power removes the event it holds. Single_Instance (RADARMAP.XML):
    // a second generator's event replaces the first's, whose later power-off then has nothing left to remove.
    {
        ui::RadarEvents gv;
        const game::RadarGravityNote on70{70, true, 300, 400};
        feed.gravity(std::span<const game::RadarGravityNote>(&on70, 1), cfg, gv);
        CHECK(gv.items().size() == 1 && gv.items()[0].type == "Interdict_Activated" && gv.items()[0].persistent &&
              gv.items()[0].x == 300.0f && gv.items()[0].y == 400.0f && feed.holds_gravity_event(70));
        gv.update(60.0f);
        CHECK(gv.items().size() == 1);  // persistent: stays while the generator is powered
        const game::RadarGravityNote off70{70, false, 300, 400};
        feed.gravity(std::span<const game::RadarGravityNote>(&off70, 1), cfg, gv);
        CHECK(gv.items().empty() && !feed.holds_gravity_event(70));
        feed.gravity(std::span<const game::RadarGravityNote>(&off70, 1), cfg, gv);  // off without an event: nothing
        CHECK(gv.items().empty());
        const game::RadarGravityNote two[] = {{70, true, 300, 400}, {71, true, -50, 20}};
        feed.gravity(two, cfg, gv);
        CHECK(gv.items().size() == 1 && gv.items()[0].x == -50.0f);  // single instance: 71's replaced 70's
        feed.gravity(std::span<const game::RadarGravityNote>(&off70, 1), cfg, gv);
        CHECK(gv.items().size() == 1 && gv.items()[0].x == -50.0f);  // 70's event is gone already: 71's stays
        feed.reset();
        CHECK(!feed.holds_gravity_event(71));
    }

    // #69 t04 (MAP1_RADAR_TERRAIN_RE "Per-texel rule"): the land picture reads the movement grid's EFFECTIVE flags - an object
    // footprint and the whole cells outside the playable box read Obstacle. 4 x 4 cells (centres 0, 20, 40, 60) on a 4 x 4
    // picture over [-10, 70]^2: texel (col, row) samples cell (col, row + 1) (rows clamp at 59.999 -> cell 3).
    {
        namespace mv = tactical::movement;
        mv::PassabilityGrid grid;
        grid.init(4, 4);
        CHECK(grid.stamp(9, mv::make_footprint({20.0f, 20.0f}, 0.0f, 10.0f, 10.0f, -5.0f, -5.0f, 0, 0, 1.0f, 0)) == 1);  // cell (1, 1)
        grid.set_playable_box({-5.0f, -5.0f}, {50.0f, 100.0f});  // column 3 (centre 60) is outside
        ui::PassabilityPalette pal{};
        for (size_t i = 0; i < pal.size(); ++i) pal[i] = ui::Rgba8{static_cast<uint8_t>(i + 1), 0, 0, 255};
        const auto cls = [&](const std::vector<uint8_t>& px, uint32_t col, uint32_t row) { return px[(row * 4 + col) * 4] - 1; };
        terrain::MapData md;
        md.passability_present = true;
        const std::vector<uint8_t> px = game::radar_land_terrain(md, grid, pal, 4, -10.0f, -10.0f, 70.0f, 70.0f);
        CHECK(px.size() == 64);
        CHECK(cls(px, 1, 0) == static_cast<int>(ui::Passability::Obstacle) && cls(px, 3, 0) == static_cast<int>(ui::Passability::Obstacle));
        CHECK(cls(px, 0, 0) == static_cast<int>(ui::Passability::Clear) && cls(px, 2, 0) == static_cast<int>(ui::Passability::Clear));
        terrain::MapData legacy;  // a map with only the legacy 0x104 chunk still has a picture; one with neither has none
        legacy.legacy_passability.assign(16, 0);
        CHECK(game::radar_land_terrain(legacy, grid, pal, 4, -10.0f, -10.0f, 70.0f, 70.0f).size() == 64);
        CHECK(game::radar_land_terrain(terrain::MapData{}, grid, pal, 4, -10.0f, -10.0f, 70.0f, 70.0f).empty());
    }
}
#endif

// mcx3 t05 (D3, docs/MODS.md "Saves, mod versions and the launcher"): a save from an older stack. The save is made on data whose stack says
// "Stack Sub" 1.0; the current data has one value changed (the type list unchanged) and says 1.1. The load is refused
// with the mod and both versions named and marked as a data difference; allowed, it loads and the session is marked.
// gai1 t06 (legacy docs/re/AI_GALACTIC.md §1.2, GetAdj 0x4b0500): the sim's difficulty row of an AI player (economy and
// combat read PlayerState::difficulty) is its AIPlayerType's Difficulty_Adjustments entry, here a mod's custom rows, not
// the fixed Easy / Normal / Hard_Default names; the human has none. Synthetic data plus one AIPlayerType (no plans: the
// galactic AI world does not start, the rows are set before it), at start and after a difficulty change.
static void ai_type_difficulty_row_test(const std::string& data_dir, game::SessionSpec spec) {
    game::GameData data;
    std::string err;
    CHECK(game::load_game_data_dir(data_dir, data, &err));
    for (const char* n : {"Easy_Default", "Normal_Default", "Hard_Default", "Mod_Normal", "Mod_Hard"}) {
        galactic::DifficultyRules r;
        r.name = n;
        data.rules.difficulties.push_back(r);
    }
    auto ai = std::make_shared<game::AiData>();
    ai->defs.add_players(R"(<AIPlayer><Name>BasicEmpire</Name>
  <Difficulty_Adjustments><Easy>Easy_Default</Easy><Normal>Mod_Normal</Normal><Hard>Mod_Hard</Hard></Difficulty_Adjustments>
</AIPlayer>)", "BasicEmpire.xml");
    data.ai = ai;
    spec.animation = false;
    spec.difficulty = 1;
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    game::GameSession s(data, js, spec);
    std::vector<std::string> diag;
    CHECK(s.start(&diag, nullptr, nullptr));
    const galactic::GalacticSim* g = s.galaxy();
    CHECK(g != nullptr);
    if (!g) return;
    int32_t ai_player = -1, human = -1;
    for (size_t p = 0; p < g->players().size(); ++p) {
        const galactic::PlayerState& ps = g->players()[p];
        if (ps.ai && !ps.human) ai_player = static_cast<int32_t>(p);
        if (ps.human) human = static_cast<int32_t>(p);
    }
    CHECK(ai_player >= 0 && human >= 0);
    if (ai_player < 0 || human < 0) return;
    const auto row = [&](int32_t p) { return g->players()[static_cast<size_t>(p)].difficulty; };
    std::printf("AI type difficulty row: AI player %d row %u (Mod_Normal %u), human %d row %u\n", ai_player, row(ai_player),
                data.rules.find_difficulty("Mod_Normal"), human, row(human));
    CHECK(row(ai_player) == data.rules.find_difficulty("Mod_Normal"));  // the type's Normal, not Normal_Default
    CHECK(row(human) == galactic::kNoIndex);
    // the Gameplay options difficulty: the type's Hard entry.
    CHECK(s.set_ai_difficulty(2));
    for (int i = 0; i < 4; ++i) s.tick();
    CHECK(row(ai_player) == data.rules.find_difficulty("Mod_Hard"));
    CHECK(row(human) == galactic::kNoIndex);
}

static void different_data_save_test(const std::string& data_dir, game::SessionSpec spec) {
    spec.animation = false;
    const fs::path cur_dir = fs::temp_directory_path() / "alamo_game_session_tests_v2";
    const fs::path saves = fs::temp_directory_path() / "alamo_game_different_data_test";
    std::error_code ec;
    remove_all_long(cur_dir, ec);
    remove_all_long(saves, ec);
    fs::copy(path_from_utf8(data_dir), cur_dir, fs::copy_options::recursive, ec);
    CHECK(!ec);
    const fs::path types = cur_dir / "Data" / "XML" / "GSTypes.xml";
    std::string t = ::alamo::test::read_file(types);
    const std::string before = "<Tactical_Health>900</Tactical_Health>", after = "<Tactical_Health>950</Tactical_Health>";
    const size_t at = t.find(before);
    CHECK(at != std::string::npos);
    if (at == std::string::npos) return;
    t.replace(at, before.size(), after);
    write_file(types, t);
    // #922: the in-memory test map on disk too, so load_game (which cannot be given it) rebuilds the session.
    if (spec.skirmish_map_data) {
        const std::vector<uint8_t> ted = terrain::write_ted(*spec.skirmish_map_data);
        fs::create_directories(cur_dir / "Data" / "Art" / "Maps", ec);
        write_file(cur_dir / "Data" / "Art" / "Maps" / (spec.skirmish_map + ".ted"),
                   std::string_view(reinterpret_cast<const char*>(ted.data()), ted.size()));
    }

    const auto stack = [](const char* version, uint64_t content_hash) {
        vfs::ModDescriptor m;
        m.kind = vfs::ModKind::LocalMods;
        m.id = "StackSub";
        m.name = "Stack Sub";
        m.version = version;
        m.content_hash = content_hash;
        return std::vector<vfs::ModDescriptor>{m};
    };
    game::GameData old_data, cur_data;
    std::string err;
    CHECK(game::load_game_data_dir(data_dir, old_data, &err) && game::load_game_data_dir(path_to_utf8(cur_dir), cur_data, &err));
    old_data.mods = stack("1.0", 0x10);
    cur_data.mods = stack("1.1", 0x11);
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    std::string path;
    {
        game::GameSession a(old_data, js, spec);
        CHECK(a.start(nullptr, nullptr, nullptr));
        if (!a.started()) return;
        for (int i = 0; i < 20; ++i) a.tick();
        CHECK(game::save_game(a, path_to_utf8(saves), "older stack", "", game::unix_now(), &path, &err));
    }
    // The descriptor carries the stack.
    SaveFile f;
    sim::SessionDescriptor sd;
    CHECK(game::read_save_file(path, f, &err) && sim::read_session(f, sd, &err));
    CHECK(sd.mods.size() == 1 && sd.mods[0].name == "Stack Sub" && sd.mods[0].version == "1.0" && sd.mods[0].key == "StackSub");
    // #144: and the type names, in type-index order.
    CHECK(sd.type_names.size() == old_data.types.size() && !sd.type_names.empty() &&
          sd.type_names.back() == old_data.types.name(static_cast<objects::TypeIndex>(old_data.types.size() - 1)));
    // Refused, readably, as a data difference (the in-memory map is set again, as the other save tests do).
    game::SessionSpec back;
    CHECK(game::GameSession::spec_from_save(f, back, &err));
    back.skirmish_map_data = spec.skirmish_map_data;
    {
        game::GameSession r(cur_data, js, back);
        CHECK(!r.start_from_save(f, &err));
        std::printf("different data: refused: %s\n", r.load_report().descriptor_error.c_str());
        CHECK(r.load_report().different_data && !r.loaded_with_different_data());
        CHECK(r.load_report().descriptor_error == "Stack Sub updated since this save (version 1.0 -> 1.1)");
    }
    // #922: the launcher's exporter says the refusal is a data difference (alamo_game's kExitDifferentData), and a
    // file that is not a save is not one.
    {
        const fs::path out = saves / "export.json";
        bool different = false;
        std::string e;
        CHECK(!game::export_save(cur_data, js, path, path_to_utf8(out), {}, &e, &different));
        std::printf("different data: export refused (%s): %s\n", different ? "different data" : "other", e.c_str());
        CHECK(different && e == "Stack Sub updated since this save (version 1.0 -> 1.1)" && !fs::exists(out));
        const fs::path junk = saves / "junk.alsv";
        write_file(junk, "not a save");
        different = true;
        CHECK(!game::export_save(cur_data, js, path_to_utf8(junk), path_to_utf8(out), {}, &e, &different));
        CHECK(!different && !fs::exists(out));
    }
    // Load anyway: the type list is unchanged, every chunk reads; the session is marked.
    {
        game::GameSession s(cur_data, js, back);
        s.set_allow_different_data(true);
        const bool ok = s.start_from_save(f, &err);
        if (!ok) std::printf("  load anyway: %s\n", err.c_str());
        CHECK(ok && s.loaded() && s.loaded_with_different_data());
        if (ok) s.tick();
    }
    // #144: Load anyway refuses a save that names a type the current data lacks, by name.
    const auto with_names = [&](std::vector<std::string> names) {
        sim::SessionDescriptor d = sd;
        d.type_names = std::move(names);
        ByteWriter w;
        d.write(w);
        SaveFile g = f;
        CHECK(g.replace("session", f.find("session")->version, w));
        game::GameSession s(cur_data, js, back);
        s.set_allow_different_data(true);
        CHECK(!s.start_from_save(g, &err) && !s.loaded());
        return s.load_report().descriptor_error;
    };
    {
        std::vector<std::string> gone = sd.type_names;
        gone.push_back("Gone_Type_144");
        const std::string e = with_names(gone);
        std::printf("load anyway, a removed type: %s\n", e.c_str());
        CHECK(e == "object type Gone_Type_144 was in this save and is not loaded now");
    }
    // #144: Load anyway across a type list that grew at the front (every saved type index moves by one): each chunk reads
    // its type indices by name, so the loaded session holds the same objects of the same types (by name) as a load into
    // the unchanged list, and it ticks on.
    {
        const auto census = [](const game::GameSession& s) {
            std::map<std::string, int> out;
            const auto& modes = s.host().modes();
            for (size_t i = 0; i < modes.depth(); ++i) {
                const sim::GameMode& m = modes.at(i);
                const objects::ObjectStore& st = m.primary();
                for (const objects::ObjectHandle h : st.all_objects()) ++out[std::string(m.types().name(st.type(h)))];
            }
            return out;
        };
        std::map<std::string, int> want;
        {
            game::GameSession s(cur_data, js, back);
            s.set_allow_different_data(true);
            CHECK(s.start_from_save(f, &err) && !s.load_report().types_remapped);
            want = census(s);
        }
        const fs::path shift_dir = fs::temp_directory_path() / "alamo_game_session_tests_v3";
        remove_all_long(shift_dir, ec);
        fs::copy(cur_dir, shift_dir, fs::copy_options::recursive, ec);
        CHECK(!ec);
        const fs::path shift_types = shift_dir / "Data" / "XML" / "GSTypes.xml";
        std::string x = ::alamo::test::read_file(shift_types);
        const size_t root = x.find("<GS>");
        CHECK(root != std::string::npos);
        if (root != std::string::npos) {
            x.insert(root + 4, "\n <Projectile Name=\"Added_Type_144\"><Max_Speed>10</Max_Speed></Projectile>");
            write_file(shift_types, x);
            game::GameData shift_data;
            CHECK(game::load_game_data_dir(path_to_utf8(shift_dir), shift_data, &err));
            shift_data.mods = stack("1.1", 0x11);
            CHECK(shift_data.types.size() == cur_data.types.size() + 1);
            game::GameSession s(shift_data, js, back);
            s.set_allow_different_data(true);
            const bool ok = s.start_from_save(f, &err);
            if (!ok) std::printf("  load anyway, an added type: %s\n", err.c_str());
            CHECK(ok && s.loaded_with_different_data() && s.load_report().types_remapped);
            if (ok) {
                const std::map<std::string, int> got = census(s);
                CHECK(got == want && !want.empty());
                std::printf("load anyway, an added type: %zu type names, %d objects as saved\n", got.size(),
                            [&] { int n = 0; for (const auto& [k, v] : got) n += v; return n; }());
                for (int i = 0; i < 5; ++i) s.tick();
            }
        }
        remove_all_long(shift_dir, ec);
    }
    // Same data: loads as before, not marked.
    {
        game::GameSession s(old_data, js, back);
        CHECK(s.start_from_save(f, &err) && !s.loaded_with_different_data() && !s.load_report().different_data);
    }
    // Another seed is not a data difference: no load anyway.
    game::SessionSpec other = back;
    other.seed = back.seed + 1;
    game::GameSession o(cur_data, js, other);
    o.set_allow_different_data(true);
    CHECK(!o.start_from_save(f, &err) && !o.load_report().different_data);
    remove_all_long(cur_dir, ec);
    remove_all_long(saves, ec);
}

// #2041: the owner's galactic feedback facts accumulate across ticks: events append, state facts follow the latest.
static void galactic_feedback_batch_append_test() {
    game::GalacticFeedbackBatch a, b, c;
    CHECK(a.empty());
    a.special.emplace_back();
    a.has_galaxy = true;
    a.population_used = 3;
    a.countdowns.push_back({1, 0, 5, 2.0f, "Countdown"});
    b.special.emplace_back();
    b.announce.emplace_back();
    a.append(std::move(b));  // no galaxy facts in `b`: a's stay
    CHECK(a.special.size() == 2 && a.announce.size() == 1 && a.population_used == 3 && a.countdowns.size() == 1);
    c.has_galaxy = true;
    c.population_used = 7;
    a.append(std::move(c));
    CHECK(a.population_used == 7 && a.countdowns.empty() && a.special.size() == 2 && !a.empty());
    // #2067: the audio facts add up (ticks, events) or stick (a revealed planet) across the frames' batches
    game::GalacticFeedbackBatch d, e, f;
    d.ticks = 1;
    CHECK(!d.empty());
    e.ticks = 2;
    e.reveal_sfx = true;
    e.presentation.emplace_back();
    f.ticks = 1;
    d.append(std::move(e));
    d.append(std::move(f));
    CHECK(d.ticks == 4 && d.reveal_sfx && d.presentation.size() == 1);
}

static void presentation_tests() {
    galactic_feedback_batch_append_test();  // #2041
#ifdef ALAMO_GAME_HAVE_CONTROLS
    test_battle_view_lifetime();
    test_presentation_lifetime();
    test_presentation_lifetime_live_sim();  // #2042
#endif
#ifdef ALAMO_GAME_HAVE_CONTROLS
    radar_feed_test();
#endif
    custom_tech_offset_test();  // mcx4 t19
    skirmish_win_condition_test();  // mcx4 t14
    galactic_build_listed_test();   // mcx4 t14
    encyclopedia_text_tag_test();   // mcx4 t14
    start_movie_plays_test();       // #725
    encyclopedia_text_ids_test();   // #726
    campaign_end_movies_test();     // #725
    win_lose_banner_text_test();    // mcx4 t14
    shows_hero_head_test();         // mcx4 t14
    game_over_art_test();           // mcx4 t14
    planet_weather_lines_test();    // mcx4 t14
    planet_ability_legend_test();   // #724
    corruption_choice_tip_test();   // #724
    corruption_icon_tip_test();     // #724
    corruption_req_row_test();      // #724
    commander_icon_test();          // mcx4 t14
    corruption_choice_art_test();   // mcx4 t14
    control_transition_ping_test(); // mcx4 t14
    countdown_numbers_test();       // mcx4 t14
    movie_frame_cue_test();         // mcx4 t13
    story_ui_test();
    linked_overlay_test();
    battle_start_overlay_test();
    story_script_test();
    holocron_summary_test();  // q6 t14
    completed_tab_shown_test();  // mcx4 t14
}

// #1915 (06): correlated command & control admission, bounded inbox saturation with reserved reply capacity,
// stale session generation / mode instance, destroyed target with reused storage slot, selection & rename
// reconciliation without audio replay, pause/resume/single-step/speed/cohesion/gate controls, and byte-identical
// admitted command recording + CRC parity vs direct reference run.
void command_admission_1915_test(const game::GameData& data, const game::SessionSpec& base_spec) {
    // 1. Destroyed target with reused ObjectStore slot: StableObjectRef detects generation mismatch.
    {
        objects::ObjectStore store(objects::ModeKind::Space, objects::StoreKind::Primary, data.types);
        const objects::TypeIndex t_frig = data.types.resolve_name("GS_Frigate");
        CHECK(t_frig != objects::kNone);
        objects::SpawnParams sp;
        sp.type = t_frig;
        sp.owner = 0;
        const objects::ObjectHandle h1 = store.create(sp);
        const objects::ObjectId id1 = store.id(h1);
        const game::StableObjectRef ref1 = game::StableObjectRef::from_store(store, id1);
        CHECK(game::validate_stable_target(store, ref1));

        store.destroy(h1);
        store.flush();
        CHECK(!game::validate_stable_target(store, ref1));

        // Reallocate into the exact same LIFO storage slot with a bumped generation.
        const objects::ObjectHandle h2 = store.create(sp);
        CHECK(h2.slot() == h1.slot() && h2.generation() != h1.generation());
        const game::StableObjectRef forged_same_slot{store.id(h2), h1.slot(), h1.generation(), t_frig};
        CHECK(!game::validate_stable_target(store, forged_same_slot));
        CHECK(game::validate_stable_target(store, game::StableObjectRef::from_store(store, store.id(h2))));
    }

    // 2. Bounded inbox saturation & reserved reply capacity + stale generation/mode + selection & rename reconciliation.
    {
        jobs::JobSystem js(jobs::JobSystemConfig{0});
        game::SessionSpec spec = base_spec;
        spec.seed = 1915;
        game::GameSession sess(data, js, spec);
        CHECK(sess.start());
        CHECK(sess.tick());

        const uint64_t gen = 7;
        const uint64_t mode = sess.active_mode_instance();
        CHECK(mode != 0);

        game::CommandAdmissionQueue q(/*inbox_capacity=*/2, /*reply_capacity=*/3);
        const auto a1 = q.enqueue_command(gen, mode, commands::ev::select({101}));
        const auto a2 = q.enqueue_command(gen + 1, mode, commands::ev::select({202}));  // stale generation
        const auto a3 = q.enqueue_command(gen, mode, commands::ev::select({303}));      // inbox full!
        CHECK(a1.accepted() && a2.accepted());
        CHECK(a3.refused() && a3.refusal == game::AdmissionRefusal::InboxFull);
        CHECK(q.reserved_replies() == 2 && q.stats().refused_full == 1);

        // Drain without taking replies yet: reply slots were reserved, so 0 replies dropped.
        const auto d1 = q.drain_on_owner(sess, gen, mode);
        CHECK(d1.total_drained == 2 && d1.commands_scheduled == 1 && d1.refused == 1);
        CHECK(q.reserved_replies() == 0 && q.reply_size() == 2 && q.stats().replies_dropped == 0);

        // With 2 unread replies and reply_capacity = 3, only 1 more request can reserve a reply slot; the 2nd is refused.
        const auto a4 = q.enqueue_command(gen, mode + 99, commands::ev::stop());  // stale mode
        const auto a5 = q.enqueue_command(gen, mode, commands::ev::stop());       // reply capacity full!
        CHECK(a4.accepted());
        CHECK(a5.refused() && a5.refusal == game::AdmissionRefusal::InboxFull);
        const auto d2 = q.drain_on_owner(sess, gen, mode);
        CHECK(d2.refused == 1 && q.reply_size() == 3 && q.stats().replies_dropped == 0);

        std::vector<game::AdmissionAck> replies;
        q.take_replies(replies);
        CHECK(replies.size() == 3 && q.reply_size() == 0);
        CHECK(replies[0].id == a1.id && replies[0].scheduled() && replies[0].effect_tick == sess.host().frame() + 1);
        CHECK(replies[0].gameplay_outcome == game::GameplayOutcome::Pending);
        CHECK(game::CommandAdmissionQueue::classify_gameplay_outcome(replies[0].effect_tick, sess.host().frame(), false) ==
              game::GameplayOutcome::Pending);
        CHECK(game::CommandAdmissionQueue::classify_gameplay_outcome(replies[0].effect_tick, replies[0].effect_tick, false) ==
              game::GameplayOutcome::Applied);
        CHECK(game::CommandAdmissionQueue::classify_gameplay_outcome(replies[0].effect_tick, replies[0].effect_tick, true) ==
              game::GameplayOutcome::RejectedBySim);
        CHECK(replies[1].id == a2.id && replies[1].refused() && replies[1].refusal == game::AdmissionRefusal::StaleGeneration);
        CHECK(replies[2].id == a4.id && replies[2].refused() && replies[2].refusal == game::AdmissionRefusal::StaleMode);

        // SelectionReconciler: newer local selection is never clobbered by stale ack/refusal; refusal reverts active selection.
        game::SelectionReconciler sel;
        const std::vector<uint32_t> synced_before = {55};
        sel.set_synced(synced_before);
        sel.on_local_select(10, {77});
        sel.on_local_select(11, {88});  // newer local selection supersedes req 10
        game::AdmissionAck stale_refusal;
        stale_refusal.id = 10;
        stale_refusal.stage = game::AckStage::Refused;
        CHECK(!sel.on_ack(stale_refusal, synced_before));
        CHECK(sel.selection() == std::vector<uint32_t>({88}));
        game::AdmissionAck req11_sched;
        req11_sched.id = 11;
        req11_sched.stage = game::AckStage::Scheduled;
        req11_sched.effect_tick = 20;
        CHECK(!sel.on_ack(req11_sched, synced_before));
        CHECK(!sel.on_published_tick(19, synced_before));  // before effect_tick: keep predicted
        CHECK(sel.selection() == std::vector<uint32_t>({88}));
        CHECK(sel.on_published_tick(20, std::vector<uint32_t>{88, 99}));  // at effect_tick: adopt authoritative
        CHECK(sel.selection() == std::vector<uint32_t>({88, 99}));
        CHECK(!sel.on_ack(req11_sched, synced_before));  // a duplicate cannot re-open an applied selection
        CHECK(!sel.pending());
        sel.on_local_select(12, {101});
        stale_refusal.id = 12;
        CHECK(sel.on_ack(stale_refusal, synced_before));
        CHECK(!sel.on_ack(stale_refusal, std::vector<uint32_t>{42}));
        CHECK(sel.selection() == synced_before);
        // #2284: a control group assigned here counts until the simulation has it; a refused one is forgotten.
        CHECK(!sel.local_group(2));
        sel.on_local_group(12, 2, {9, 7, 9});
        CHECK(sel.local_group(2) && *sel.local_group(2) == std::vector<uint32_t>({7, 9}));
        game::AdmissionAck group_ack;
        group_ack.id = 12;
        group_ack.stage = game::AckStage::Scheduled;
        group_ack.effect_tick = 30;
        CHECK(!sel.on_published_tick(29, sel.selection()) && !sel.on_ack(group_ack, sel.selection()));
        CHECK(!sel.on_published_tick(29, sel.selection()) && sel.local_group(2));
        CHECK(!sel.on_published_tick(30, sel.selection()) && !sel.local_group(2));
        sel.on_local_group(13, 2, {7});
        group_ack.id = 13;
        group_ack.stage = game::AckStage::Refused;
        CHECK(!sel.on_ack(group_ack, sel.selection()) && !sel.local_group(2));

#ifdef ALAMO_GAME_HAVE_CONTROLS
        // Correlated rename timing through GalacticPanels.
        game::GalacticPanels panels;
        panels.pending_rename_request(50, 777, "Vanguard");
        panels.expire_renames(999);  // not scheduled yet -> does NOT expire optimistically
        game::AdmissionAck ren_ack;
        ren_ack.id = 50;
        ren_ack.stage = game::AckStage::Scheduled;
        ren_ack.effect_tick = 1005;
        ren_ack.rename_object = 777;
        panels.on_rename_ack(ren_ack);
        panels.expire_renames(1004);
        panels.expire_renames(1005);
#endif

        // Ordered controls through the same path: Pause -> SingleStep -> SetFastForward -> SetGateHold -> Resume.
        q.set_capacities(16, 32);
        const auto c_pause = q.enqueue_control(gen, mode, {game::ControlOpKind::Pause, true, game::SimHold::None});
        CHECK(c_pause.accepted());
        (void)q.drain_on_owner(sess, gen, mode);
        CHECK(sess.tick());  // drains Pause command -> sess.paused() becomes true
        CHECK(sess.paused());
        CHECK(!sess.tick());  // paused session does not tick normally

        const auto c_step = q.enqueue_control(gen, mode, {game::ControlOpKind::SingleStep, false, game::SimHold::None});
        const auto c_ff = q.enqueue_control(gen, mode, {game::ControlOpKind::SetFastForward, true, game::SimHold::None});
        const auto c_gate = q.enqueue_control(gen, mode, {game::ControlOpKind::SetGateHold, false, game::SimHold::Movie});
        CHECK(c_step.accepted() && c_ff.accepted() && c_gate.accepted());
        const auto d_paused = q.drain_on_owner(sess, gen, mode);
        CHECK(d_paused.controls_serviced == 3 && d_paused.single_step_requested && d_paused.gate_hold_update == game::SimHold::Movie);
        CHECK(sess.fast_forward());
        const uint64_t f_before_step = sess.host().frame();
        CHECK(sess.single_step_tick() && sess.host().frame() == f_before_step + 1 && sess.paused());

        const auto c_resume = q.enqueue_control(gen, mode, {game::ControlOpKind::Resume, false, game::SimHold::None});
        CHECK(c_resume.accepted());
        const auto d_res = q.drain_on_owner(sess, gen, mode);
        CHECK(d_res.resume_hold_cleared && !sess.paused());  // resume hold cleared BEFORE Resume command drains!
        CHECK(sess.tick());  // drains Resume command cleanly

        // #2033 / #2034 / #2045: the dedicated owner's side of the GameSession calls inline play makes directly.
        const auto c_speed = q.enqueue_control(gen, mode, {game::ControlOpKind::SetGameSpeed, false, game::SimHold::None, 4});
        const auto c_close = q.enqueue_control(gen, mode, {game::ControlOpKind::CloseSpecialDialog});
        const auto c_ai = q.enqueue_control(gen, mode, {game::ControlOpKind::SetAiDifficulty, false, game::SimHold::None, 2});
        CHECK(c_speed.accepted() && c_close.accepted() && c_ai.accepted());
        const auto d_new = q.drain_on_owner(sess, gen, mode);
        CHECK(d_new.controls_serviced == 3 && d_new.refused == 0);
        sess.host().pacing().select_active(true);
        CHECK(sess.host().pacing().active_speed_index() == 4);
        CHECK(q.enqueue_control(gen, mode, {game::ControlOpKind::PauseForStory, true}).accepted());
        const auto d_story = q.drain_on_owner(sess, gen, mode);
        CHECK(d_story.refused == 0 && sess.pause_requested());
        // #2045: the cinematic pacing lock (TSW shot, battle cam) wins over the speed table while held.
        CHECK(sess.host().pacing().rate() != sim::kCinematicRate);
        CHECK(q.enqueue_control(gen, mode, {game::ControlOpKind::SetPresentationRateLock, true}).accepted());
        CHECK(q.drain_on_owner(sess, gen, mode).refused == 0 && sess.host().pacing().rate() == sim::kCinematicRate);
        CHECK(q.enqueue_control(gen, mode, {game::ControlOpKind::SetPresentationRateLock, false}).accepted());
        CHECK(q.drain_on_owner(sess, gen, mode).refused == 0 && sess.host().pacing().rate() != sim::kCinematicRate);
    }

    // 3. Byte-identical admitted .acmd recording + identical per-tick CRC vs direct reference session.
    {
        auto run_skirmish = [&](bool through_admission, commands::CommandRecording& rec_out, CrcLog& crc_out) {
            jobs::JobSystem js(jobs::JobSystemConfig{0});
            game::SessionSpec spec = base_spec;
            spec.seed = 191506;
            spec.ask_battle_choice = false;
            game::GameSession sess(data, js, spec);
            CHECK(sess.start(nullptr, nullptr, &rec_out));
            game::CommandAdmissionQueue q(32, 64);
            const uint64_t gen = 1;
            bool ordered = false;
            for (int i = 0; i < 200; ++i) {
                if (sess.in_battle() && !ordered) {
                    ordered = true;
                    const sim::TacticalMode* tm = sess.host().modes().top_tactical();
                    CHECK(tm != nullptr);
                    std::vector<uint32_t> mine;
                    objects::ObjectId target_id = objects::kNoObjectId;
                    game::StableObjectRef target_ref;
                    for (const objects::ObjectHandle h : tm->primary().all_objects()) {
                        if (!tm->primary().active(h)) continue;
                        if (tm->primary().owner(h) == sess.local_player())
                            mine.push_back(static_cast<uint32_t>(tm->primary().id(h)));
                        else if (target_id == objects::kNoObjectId) {
                            target_id = tm->primary().id(h);
                            target_ref = game::StableObjectRef::from_store(tm->primary(), target_id);
                        }
                    }
                    if (!mine.empty()) {
                        if (through_admission) {
                            const uint64_t m = sess.active_mode_instance();
                            CHECK(q.enqueue_command(gen, m, commands::ev::select(mine)).accepted());
                            CHECK(q.enqueue_command(gen, m, commands::ev::move_to_position(120.0f, 80.0f, 0.0f)).accepted());
                            if (target_id != objects::kNoObjectId)
                                CHECK(q.enqueue_command(gen, m, commands::ev::attack(static_cast<uint32_t>(target_id), mine),
                                                        target_ref)
                                          .accepted());
                            const auto d = q.drain_on_owner(sess, gen, m);
                            CHECK(d.refused == 0);
                            std::vector<game::AdmissionAck> acks;
                            q.take_replies(acks);
                            for (const auto& a : acks) CHECK(a.scheduled());
                        } else {
                            CHECK(sess.submit(commands::ev::select(mine)).ok());
                            CHECK(sess.submit(commands::ev::move_to_position(120.0f, 80.0f, 0.0f)).ok());
                            if (target_id != objects::kNoObjectId)
                                CHECK(sess.submit(commands::ev::attack(static_cast<uint32_t>(target_id), mine)).ok());
                        }
                    }
                }
                CHECK(sess.tick());
            }
            CHECK(ordered);
            crc_out = sess.host().crc_log();
        };

        commands::CommandRecording ref_rec, adm_rec;
        CrcLog ref_crc, adm_crc;
        run_skirmish(false, ref_rec, ref_crc);
        run_skirmish(true, adm_rec, adm_crc);
        CHECK(ref_rec.to_bytes() == adm_rec.to_bytes());
        CHECK(ref_crc.records.size() == adm_crc.records.size() && !ref_crc.records.empty());
        CHECK(!first_divergence(ref_crc, adm_crc).diverged);
    }
}


// #1920 (09f): Runtime owner assertions catch aliased / opaque-callback reads that static lint misses,
// and prove zero permitted live reads occur when presentation reads only published copied data.
static void runtime_owner_read_guard_1920_test(const game::GameData& data, const game::SessionSpec& base_spec) {
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    game::SessionSpec spec = base_spec;
    game::GameSession session(data, js, spec);
    std::vector<std::string> err;
    CHECK(session.start(&err));

    session.bind_owner_thread(std::this_thread::get_id());
    session.reset_live_read_violations();

    // 1. Legitimate owner-thread tick + capture outside presentation guard: ZERO violations.
    CHECK(session.tick());
    const uint64_t owner_frame = session.host().frame();
    CHECK(owner_frame >= 1);
    CHECK(session.live_read_violations() == 0);

    // 2. Opaque aliased callback (hidden via void*, invisible to static regex lint) inside ScopedPresentationGuard:
    //    MUST be caught at runtime!
    void* opaque = static_cast<void*>(&session);
    std::function<uint64_t()> aliased_cb = [opaque]() {
        return static_cast<const game::GameSession*>(opaque)->host().frame();
    };
    {
        game::GameSession::ScopedPresentationGuard pres_guard;
        CHECK(game::GameSession::presentation_read_guarded());
        (void)aliased_cb();
    }
    CHECK(!game::GameSession::presentation_read_guarded());
    CHECK(session.live_read_violations() == 1);

    // 3. Foreign thread read via aliased pointer: MUST be caught at runtime!
    std::thread foreign([opaque]() {
        (void)static_cast<const game::GameSession*>(opaque)->battle();
        (void)static_cast<const game::GameSession*>(opaque)->galaxy();
    });
    foreign.join();
    CHECK(session.live_read_violations() == 3);

    // 4. Clean presentation phase reading ONLY published immutable data under ScopedPresentationGuard:
    //    ZERO live-session read violations!
    session.reset_live_read_violations();
    const uint64_t published_tick = session.host().frame();
    {
        game::GameSession::ScopedPresentationGuard pres_guard;
        CHECK(published_tick == owner_frame);
    }
    CHECK(session.live_read_violations() == 0);
    session.clear_owner_thread();
}
static void battle_recipe_test(const FileProvider& files) {
    terrain::MapData map;
    map.info.flag_12 = 1;
    sim::SessionOptions game, headless;
    sim::PlayBattle play;
    play.map = &map;
    play.map_rules = true;
    play.land = play.control_points = true;
    play.teams = {1, 0};
    play.options.set = true;
    play.options.credits = 8000;
    play.max_frames = 1200;
    play.end_hold_frames = game::kBattleEndHoldFrames;
    sim::enable_live_play(play.settings, nullptr);
    sim::play_battle(game, play, files);
    sim::BattleSettings flags;
    flags.streams = 3;
    flags.parallel_min = 17;
    sim::skirmish_run(headless, map, {.skirmish = true, .map_rules = true, .land = true,
                                      .control_points = true, .human = 0, .max_frames = 1200, .settings = flags});
    auto expected = game.battle.battle;
    CHECK(expected.skirmish && expected.skirmish_map && expected.control_point_domination && expected.skip_human_units);
    CHECK(expected.skirmish_options.credits == 8000 && expected.skirmish_team_game && expected.max_frames == 1200);
    CHECK((expected.skirmish_slots == std::vector<sim::BattleConfig::SkirmishSlot>{{0, 1}, {1, 0}}));
    CHECK(expected.end_hold_frames == 150 && expected.settings.parallel_combat);
    CHECK(expected.settings.space_steering && expected.settings.space_steering_ships == 100);
    // Headless uses explicit flags, no end hold and no lobby overrides.
    expected.settings = flags;
    expected.end_hold_frames = 0;
    expected.max_frames = 0;
    expected.skirmish_options = {};
    expected.skirmish_slots.clear();
    expected.skirmish_team_game = false;
    CHECK(headless.battle.battle == expected);
    CHECK(!game.battle.conflict.fight_ai_battles && headless.battle.conflict.fight_ai_battles);
    CHECK(game.battle.conflict.human_choice == galactic::BattleChoice::Fight);
    CHECK(headless.battle.conflict.human_choice == galactic::BattleChoice::Fight);
    terrain::MapData loaded;
    CHECK(headless.map_loader("", loaded) && loaded.info.flag_12 == 1);

    sim::SessionOptions sweep, save, campaign;
    sim::sweep_battle(sweep, map);
    const auto& directed = sweep.battle.battle;
    CHECK(!directed.menu_demo && !directed.skirmish && directed.order_interval == 0 && directed.reinforce_interval == 0);
    CHECK(directed.settings.space_steering && directed.settings.space_steering_ships == 100 && !directed.settings.parallel_combat);
    sim::skirmish_save_run(save, map, true, flags);
    CHECK(save.battle.battle.settings == flags);
    CHECK(save.battle.battle.max_frames == 14400 && !save.battle.battle.skirmish_map && !save.battle.battle.skip_human_units);
    sim::campaign_run(campaign, files, "fight-all", flags, 0);
    CHECK(campaign.battle.battle.settings == flags);
    CHECK(campaign.battle.tactical && campaign.battle.conflict.fight_ai_battles && campaign.battle.battle.skip_human_units);
}

ALAMO_TEST_MAIN_ARGS("alamo_game_session_tests") {
    const bool globals_only = argc == 2 && std::string_view(argv[1]) == "--replacement-globals";
    if (argc > 1 && !globals_only) return 2;
    if (globals_only || alamo::test::run_synthetic_part()) {
        if (!globals_only) presentation_tests();
        game::GameData data;
        std::string err;
        const std::string dir = make_data();
        CHECK(game::load_game_data_dir(dir, data, &err));
        if (!err.empty()) std::printf("data: %s\n", err.c_str());
        const auto map = space_map();
        const game::SessionSpec spec = spec_for(map);
        if (!g_fail && !globals_only) battle_recipe_test(*data.files);
        if (!g_fail) replacement_globals_test(data, spec);
#if defined(ALAMO_GAME_HAVE_UI)
        if (!g_fail && !globals_only) story_text_immutable_test(dir);
#endif
        if (!g_fail && !globals_only) {
            presentation_merge_test(data, spec);  // #327 t04
            script_orders_test(data, spec);
            commands::CommandRecording rec;
            RunResult live;
            if (live_run(data, spec, rec, live)) {
                for (const int32_t w : {0, 4}) {
                    RunResult rp;
                    replay_run(data, spec, rec, live.ticks, w, rp, nullptr, true);
                    const CrcDivergence d = first_divergence(live.crc, rp.crc);
                    std::printf("replay (%d workers) vs live: %zu vs %zu records: %s\n", w, rp.crc.records.size(), live.crc.records.size(),
                                d.message.c_str());
                    CHECK(!d.diverged && rp.crc.records.size() == live.crc.records.size());
                }
#ifdef ALAMO_GAME_HAVE_CONTROLS
                camera_mode_crc_test(data, spec, rec, live);  // #1180
#endif
            }
            // P4 host: auto-resolve choice + Withdraw, the battle's Autoresolve, the special systems; each replayed with 0 and
            // 4 workers.
            auto replays = [&](const char* name, const commands::CommandRecording& r, const RunResult& live_run_result, RunSetup setup) {
                for (const int32_t w : {0, 4}) {
                    RunResult rp;
                    replay_run(data, spec, r, live_run_result.ticks, w, rp, setup);
                    const CrcDivergence d = first_divergence(live_run_result.crc, rp.crc);
                    std::printf("%s replay (%d workers) vs live: %s\n", name, w, d.message.c_str());
                    CHECK(!d.diverged && rp.crc.records.size() == live_run_result.crc.records.size());
                }
            };
            commands::CommandRecording rec2;
            RunResult ar;
            if (auto_resolve_run(data, spec, rec2, ar)) replays("auto-resolve", rec2, ar, nullptr);
            commands::CommandRecording rec3;
            RunResult bar;
            if (battle_auto_resolve_run(data, spec, rec3, bar)) replays("battle auto-resolve", rec3, bar, nullptr);
            commands::CommandRecording rec4;
            RunResult sp;
            if (special_run(data, spec, rec4, sp)) replays("special systems", rec4, sp, &special_setup_run);
            commands::CommandRecording rec5;
            RunResult nr;
            if (neutralize_run(data, spec, rec5, nr)) replays("neutralize hero", rec5, nr, &neutralize_setup_run);
            fleet_activation_check(data, spec);
            // [port] skirmish map -> planet type: the name after _MP_SPACE_ / _MP_LAND_ when it is a PLANET type.
            CHECK(game::skirmish_map_planet_type(data.rules, "_MP_LAND_GS_PLANET") == "GS_Planet");
            CHECK(game::skirmish_map_planet_type(data.rules, "Data\\Art\\Maps\\_mp_space_gs_planet.ted") == "GS_Planet");
            CHECK(game::skirmish_map_planet_type(data.rules, "_MP_SPACE_GS_FRIGATE").empty());  // not a planet
            CHECK(game::skirmish_map_planet_type(data.rules, "_MP_LAND_NOWHERE").empty());
            CHECK(game::skirmish_map_planet_type(data.rules, "GS_SPACE").empty());
            // #1055 (0xc7ca0 [H]): the map's own planet name (mini 09) first, case ignored; a name that is not a PLANET type
            // falls through to the stem rule.
            CHECK(game::skirmish_map_planet_type(data.rules, "_MP_SPACE_THEMAW", "gs_planet") == "GS_Planet");
            CHECK(game::skirmish_map_planet_type(data.rules, "_MP_LAND_GS_PLANET", "GS_Frigate") == "GS_Planet");
            CHECK(game::skirmish_map_planet_type(data.rules, "_MP_SPACE_THEMAW", "Nowhere").empty());
            CHECK(game::skirmish_galaxy_planet(data.rules, "_MP_SPACE_THEMAW", false, "GS_Planet") ==
                  game::skirmish_galaxy_planet(data.rules, "_MP_SPACE_GS_PLANET", false));
            // OI host.
            rate_lock_test(data, spec);
            attract_session_test(data, spec);
            attract_demo_script_test(data, spec);
            attract_controller_test(data);
            attract_camera_pure_test();
            attract_rec_test();
            // N1 / t09: saved games and GameSession save / load.
            save_files_test();
            cheat_test(data, spec, true);
            cheat_test(data, spec, false);
            save_load_test(data, spec);
            save_crc_record_test(data, spec);     // #957
            cohesion_load_test(data, spec);       // #912
            different_data_save_test(dir, spec);  // mcx3 t05
            game_options_load_test(data);         // #950
            ai_type_difficulty_row_test(dir, spec);  // gai1 t06
#ifdef ALAMO_GAME_HAVE_CONTROLS
            controls_test();
            hud_feeds_test(data, spec);
            tactical_hud_feed_test(data, spec);    // #802
            slot0_consolidation_test(data, spec);  // #1022
            hud_actions_test(data, spec);          // #803
            command_admission_1915_test(data, spec);         // #1915 (06)
            runtime_owner_read_guard_1920_test(data, spec);  // #1920 (09f)
#endif
        }
        std::error_code ec;
        remove_all_long(fs::path(path_from_utf8(dir)), ec);
    }
    if (!globals_only && alamo::test::run_retail_part()) {
        story_scripts_real_test();
        attract_rec_real_test();
        attract_camera_session_test();
        ship_names_real_test();           // ref5 t04
        planet_map_pads_real_test();      // #1024
        attract_demo_real_test();
        linked_banner_save_real_test();   // #921
        game_options_load_real_test();    // #914
#ifdef ALAMO_GAME_HAVE_CONTROLS
#ifdef ALAMO_GAME_HAVE_UI
        paused_production_real_test();    // #1125
#endif
        hero_roster_real_test();
        skirmish_map_real_test();         // skm1 t01 / t02
        skirmish_four_slot_real_test();   // skm2 t01 / t02
#endif
    }
    if (g_fail) {
        std::printf("alamo_game_session_tests: %d failure(s)\n", g_fail);
        return 1;
    }
    std::printf("alamo_game_session_tests: all passed\n");
    return 0;
}
