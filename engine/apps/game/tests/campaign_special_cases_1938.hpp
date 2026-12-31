// #1938 (Simulation 19b): Full campaign special-case lifecycle tests exercising
// StoryFeedbackRouter + MediaGateFence + SimOwner + CampaignPollChannel + CommandAdmissionQueue:
//   1. Linked battles (P13 banner -> linked battle -> last_battle_skipped_dialog -> STORY_GENERIC("battle_end_closed")
//      with zero lost or duplicated notifications across save/continue).
//   2. Scripted waits under delayed presentation, out-of-band cancellation, and stale callbacks from retired
//      (session_generation, mode_instance) proving ZERO old-mode messages mutate the resumed game.
//   3. Corruption mission + tactical story transitions across monotonic mode_instance (2 -> 3 -> 4 -> 5 -> 6),
//      rejecting outgoing mode callbacks (StaleMode / StaleGeneration) and matching uninterrupted story order.
//   4. Campaign victory end & clean SimOwner teardown (0 leaked Lua VMs, 0 dangling media gates or callbacks)
//      with structured transition & teardown trace output.
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "alamo/commands/command.hpp"
#include "alamo/commands/recording.hpp"
#include "alamo/core/hash.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/victory.hpp"
#include "alamo/game/campaign_poll.hpp"
#include "alamo/game/command_admission.hpp"
#include "alamo/game/game_data.hpp"
#include "alamo/game/game_session.hpp"
#include "alamo/game/media_gate.hpp"
#include "alamo/game/save_games.hpp"
#include "alamo/game/sim_owner.hpp"
#include "alamo/game/story_feedback.hpp"
#include "alamo/jobs/job_system.hpp"
#include "alamo/lua/lua_vm.hpp"
#include "alamo/lua/story_model.hpp"
#include "alamo/sim/campaign_battles.hpp"
#include "alamo/sim/campaign_missions.hpp"
#include "alamo/sim/story_session.hpp"
#include "alamo/terrain/ted.hpp"
#include "alamo/test/galactic_dummies.hpp"
#include "alamo/test/support.hpp"

namespace campaign_special_1938 {

using namespace alamo;
namespace fs = std::filesystem;
using ::alamo::test::write_file;

inline void stop_and_join(game::SimOwner& owner) {
    owner.request_stop();
    owner.join();
}

struct ScopedVmLeakCheck {
    static inline std::mutex mu;
    static inline std::unordered_map<uint64_t, bool> live;
    static inline size_t created = 0;
    static inline size_t closed = 0;
    lua::LuaVmTraceHook prev = nullptr;

    static void hook(const lua::LuaVmTraceRecord& rec) noexcept {
        try {
            std::lock_guard<std::mutex> lk(mu);
            if (rec.event == lua::LuaVmTraceEvent::Created) {
                live[rec.vm_id] = true;
                ++created;
            } else if (rec.event == lua::LuaVmTraceEvent::Closed) {
                live.erase(rec.vm_id);
                ++closed;
            }
        } catch (...) {
        }
    }

    ScopedVmLeakCheck() {
        std::lock_guard<std::mutex> lk(mu);
        live.clear();
        created = 0;
        closed = 0;
        prev = lua::set_lua_vm_trace_hook(&hook);
    }

    ~ScopedVmLeakCheck() { lua::set_lua_vm_trace_hook(prev); }

    void snapshot(size_t& out_created, size_t& out_closed, size_t& out_leaked) const {
        std::lock_guard<std::mutex> lk(mu);
        out_created = created;
        out_closed = closed;
        out_leaked = live.size();
    }
};

inline terrain::MapData make_synthetic_map(bool land) {
    terrain::MapData m;
    m.info.present = true;
    m.info.map_type = land ? 1u : 2u;
    if (land) {
        m.terrain.present = true;
        m.terrain.width = m.terrain.height = 63;
        m.terrain.heights.assign(63u * 63u, 0);
        m.terrain.material.assign(63u * 63u, 0);
        terrain::ObjectPlacement marker;
        marker.type_crc = name_crc("Defending Forces Position");
        marker.owner = 0;
        marker.position[0] = 900.0f;
        marker.position[1] = 700.0f;
        m.objects.push_back(marker);
    } else {
        m.space.present = true;
        for (int i = 0; i < 3; ++i) {
            m.space.playable_min[i] = -4000.0f;
            m.space.playable_max[i] = 4000.0f;
        }
        m.playable.present = m.playable.has_outer_box = true;
        for (int i = 0; i < 3; ++i) {
            m.playable.outer_min[i] = -4000.0f;
            m.playable.outer_max[i] = 4000.0f;
        }
    }
    return m;
}

inline void write_ted_file(const fs::path& path, const terrain::MapData& map) {
    const std::vector<uint8_t> bytes = terrain::write_ted(map);
    write_file(path, std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
}

struct CampaignDataFixture {
    fs::path root;
    game::GameData data;

    ~CampaignDataFixture() {
        std::error_code ec;
        remove_all_long(root, ec);
    }
};

inline bool build_campaign_fixture(CampaignDataFixture& out, const char* suffix) {
    out.root = fs::temp_directory_path() / (std::string("alamo_story_1938_") + suffix);
    std::error_code ec;
    remove_all_long(out.root, ec);
    const fs::path xml = out.root / "Data/XML";
    const fs::path maps = out.root / "Data/Art/Maps";
    const fs::path scripts = out.root / "Data/Scripts/Story";

    write_ted_file(maps / "SP_Space_B.ted", make_synthetic_map(false));
    write_ted_file(maps / "SP_Land_B.ted", make_synthetic_map(true));

    const char* kTypes = R"(<SP>
 <Planet Name="SP_A"><Behavior>PLANET</Behavior><Terrain>Temperate</Terrain><Planet_Credit_Value>10</Planet_Credit_Value>
  <Space_Tactical_Map>SP_Space_B</Space_Tactical_Map><Land_Tactical_Map>SP_Land_B</Land_Tactical_Map></Planet>
 <Planet Name="SP_B"><Behavior>PLANET</Behavior><Terrain>Temperate</Terrain><Planet_Credit_Value>10</Planet_Credit_Value>
  <Space_Tactical_Map>SP_Space_B</Space_Tactical_Map><Land_Tactical_Map>SP_Land_B</Land_Tactical_Map>
  <Corruption_1_Type>Corruption_Kidnapping</Corruption_1_Type><Corruption_1_Credit_Cost>100</Corruption_1_Credit_Cost>
  <Corruption_1_Tactical_Game_Mode>Land</Corruption_1_Tactical_Game_Mode>
  <Corruption_1_Tactical_Map_Name>SP_Land_B</Corruption_1_Tactical_Map_Name>
  <Corruption_1_Tactical_Script_Name>Story_Plots_1938_Corrupt_Tac.xml</Corruption_1_Tactical_Script_Name></Planet>
 <Projectile Name="SP_Laser"><Max_Speed>40</Max_Speed><Projectile_Damage>120</Projectile_Damage>
  <Projectile_Max_Flight_Distance>2500</Projectile_Max_Flight_Distance><Damage_Type>Damage_Default</Damage_Type></Projectile>
 <SpaceUnit Name="SP_Frigate"><Victory_Relevant>Yes</Victory_Relevant>
  <Tactical_Health>900</Tactical_Health><Max_Speed>3.0</Max_Speed><Max_Rate_Of_Turn>2.0</Max_Rate_Of_Turn>
  <Hyperspace>Yes</Hyperspace><Hyperspace_Speed>1.5</Hyperspace_Speed><AI_Combat_Power>1000</AI_Combat_Power>
  <CategoryMask>Frigate</CategoryMask><Population_Value>2</Population_Value><Armor_Type>Armor_Ship</Armor_Type>
  <Behavior>SELECTABLE</Behavior><SpaceBehavior>STARSHIP_LOCOMOTOR, REVEAL</SpaceBehavior>
  <Space_FOW_Reveal_Range>800</Space_FOW_Reveal_Range></SpaceUnit>
 <GroundInfantry Name="SP_Trooper"><Victory_Relevant>Yes</Victory_Relevant><Tactical_Health>100</Tactical_Health>
  <Max_Speed>1.0</Max_Speed><AI_Combat_Power>50</AI_Combat_Power><CategoryMask>Infantry</CategoryMask>
  <MovementClass>Infantry</MovementClass><Behavior>SELECTABLE</Behavior><LandBehavior>WALK_LOCOMOTOR</LandBehavior></GroundInfantry>
 <GroundInfantry Name="SP_Defiler"><Variant_Of_Existing_Type>SP_Trooper</Variant_Of_Existing_Type>
  <Is_Named_Hero>Yes</Is_Named_Hero></GroundInfantry>
</SP>
)";
    const char* kFactions = R"(<Factions>
 <Faction Name="Empire"><Is_Playable>Yes</Is_Playable><Basic_AI>BasicEmpire</Basic_AI><Can_Control_Planets>Yes</Can_Control_Planets>
  <Space_Tactical_Unit_Cap>20</Space_Tactical_Unit_Cap></Faction>
 <Faction Name="Underworld"><Is_Playable>Yes</Is_Playable><Basic_AI>BasicUnderworld</Basic_AI><Can_Control_Planets>Yes</Can_Control_Planets>
  <Space_Tactical_Unit_Cap>20</Space_Tactical_Unit_Cap></Faction>
 <Faction Name="Neutral"><Is_Neutral>Yes</Is_Neutral></Faction>
</Factions>
)";

    write_file(xml / "GameObjectFiles.xml", "<GameObjectFiles><File>SPTypes.xml</File></GameObjectFiles>\n");
    write_file(xml / "SPTypes.xml", alamo::test::with_galactic_dummies(kTypes));
    write_file(xml / "HardPointDataFiles.xml", "<Hard_Point_Files></Hard_Point_Files>\n");
    write_file(xml / "FactionFiles.xml", "<FactionFiles><File>SPFactions.xml</File></FactionFiles>\n");
    write_file(xml / "SPFactions.xml", kFactions);
    write_file(xml / "TradeRouteFiles.xml",
               "<TradeRouteFiles><File>SPTradeRoutes.xml</File></TradeRouteFiles>\n");
    write_file(xml / "SPTradeRoutes.xml",
               "<TradeRoutes><TradeRoute Name=\"SP_AB\"><Point_A>SP_A</Point_A><Point_B>SP_B</Point_B></TradeRoute></TradeRoutes>\n");
    write_file(xml / "CampaignFiles.xml", "<CampaignFiles><File>SPCampaigns.xml</File></CampaignFiles>\n");
    write_file(
        xml / "SPCampaigns.xml",
        "<Campaigns>\n"
        " <Campaign Name=\"GC_1938_LINKED\"><Locations>SP_A, SP_B</Locations><Trade_Routes>SP_AB</Trade_Routes>\n"
        "  <Is_Listed>Yes</Is_Listed><Starting_Active_Player>Empire</Starting_Active_Player>\n"
        "  <Starting_Credits>Empire, 1000</Starting_Credits><Starting_Credits>Underworld, 1000</Starting_Credits>\n"
        "  <Starting_Tech_Level>Empire, 1</Starting_Tech_Level><Starting_Tech_Level>Underworld, 1</Starting_Tech_Level>\n"
        "  <Story_Name>Empire, Story_Plots_1938_Linked.xml</Story_Name>\n"
        "  <Starting_Forces>Empire, SP_B, SP_Frigate</Starting_Forces>\n"
        "  <Starting_Forces>Underworld, SP_A, SP_Frigate</Starting_Forces>\n"
        " </Campaign>\n"
        " <Campaign Name=\"GC_1938_WAITS\"><Locations>SP_A, SP_B</Locations><Trade_Routes>SP_AB</Trade_Routes>\n"
        "  <Is_Listed>Yes</Is_Listed><Starting_Active_Player>Empire</Starting_Active_Player>\n"
        "  <Starting_Credits>Empire, 1000</Starting_Credits><Starting_Credits>Underworld, 1000</Starting_Credits>\n"
        "  <Starting_Tech_Level>Empire, 1</Starting_Tech_Level><Starting_Tech_Level>Underworld, 1</Starting_Tech_Level>\n"
        "  <Story_Name>Empire, Story_Plots_1938_Waits.xml</Story_Name>\n"
        "  <Starting_Forces>Empire, SP_B, SP_Frigate</Starting_Forces>\n"
        "  <Starting_Forces>Underworld, SP_A, SP_Frigate</Starting_Forces>\n"
        " </Campaign>\n"
        " <Campaign Name=\"GC_1938_MULTI\"><Locations>SP_A, SP_B</Locations><Trade_Routes>SP_AB</Trade_Routes>\n"
        "  <Is_Listed>Yes</Is_Listed><Starting_Active_Player>Underworld</Starting_Active_Player>\n"
        "  <Starting_Credits>Underworld, 2000</Starting_Credits><Starting_Credits>Empire, 1000</Starting_Credits>\n"
        "  <Starting_Tech_Level>Underworld, 1</Starting_Tech_Level><Starting_Tech_Level>Empire, 1</Starting_Tech_Level>\n"
        "  <Story_Name>Underworld, Story_Plots_1938_Multi.xml</Story_Name>\n"
        "  <Starting_Forces>Empire, SP_B, SP_Frigate</Starting_Forces>\n"
        "  <Starting_Forces>Empire, SP_B, SP_Trooper</Starting_Forces>\n"
        "  <Starting_Forces>Underworld, SP_A, SP_Defiler</Starting_Forces>\n"
        "  <Starting_Forces>Underworld, SP_A, SP_Frigate</Starting_Forces>\n"
        " </Campaign>\n"
        "</Campaigns>\n");
    write_file(xml / "GameConstants.xml",
               "<GameConstants><Damage_Types>Damage_Default</Damage_Types>"
               "<Armor_Types>Armor_Default, Armor_Ship</Armor_Types></GameConstants>\n");

    // 1. Linked battle campaign plot (P13 banner -> linked battle -> battle_end_closed -> flag)
    write_file(xml / "Story_Plots_1938_Linked.xml",
               "<Story_Mode_Plots><Active_Plot>Story_1938_Linked.xml</Active_Plot></Story_Mode_Plots>\n");
    write_file(xml / "Story_1938_Linked.xml",
               "<Story>\n"
               " <Event Name=\"LinkStart\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>0.5</Event_Param1>"
               "<Reward_Type>LINK_TACTICAL</Reward_Type><Reward_Param1>SP_B</Reward_Param1><Reward_Param2>SPACE</Reward_Param2>"
               "<Reward_Param3>Underworld</Reward_Param3><Reward_Param4>SP_Space_B</Reward_Param4>"
               "<Reward_Param5>Empire</Reward_Param5><Reward_Param6></Reward_Param6><Reward_Param7>Story_Plots_1938_Linked_Tac.xml</Reward_Param7>"
               "<Reward_Param8>0</Reward_Param8><Reward_Param9>1</Reward_Param9><Reward_Param10>1</Reward_Param10>"
               "<Reward_Param11>1</Reward_Param11><Reward_Param12>RETREAT_PLAYER</Reward_Param12>"
               "<Reward_Param13>1</Reward_Param13><Reward_Param14>0</Reward_Param14></Event>\n"
               " <Event Name=\"OnBattleEndClosed\"><Event_Type>STORY_GENERIC</Event_Type><Event_Param1>battle_end_closed</Event_Param1>"
               "<Prereq>LinkStart</Prereq><Reward_Type>INCREMENT_FLAG</Reward_Type><Reward_Param1>BattleEndClosedCount</Reward_Param1>"
               "<Reward_Param2>1</Reward_Param2></Event>\n"
               " <Event Name=\"InitClosedFlag\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>0</Event_Param1>"
               "<Reward_Type>SET_FLAG</Reward_Type><Reward_Param1>BattleEndClosedCount</Reward_Param1><Reward_Param2>0</Reward_Param2></Event>\n"
               "</Story>\n");
    write_file(xml / "Story_Plots_1938_Linked_Tac.xml",
               "<Story_Mode_Plots><Active_Plot>Story_1938_Linked_Tac.xml</Active_Plot></Story_Mode_Plots>\n");
    write_file(xml / "Story_1938_Linked_Tac.xml",
               "<Story>\n"
               " <Event Name=\"TacWin\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>0.5</Event_Param1>"
               "<Reward_Type>VICTORY</Reward_Type><Reward_Param1>Empire</Reward_Param1><Reward_Param2>1</Reward_Param2></Event>\n"
               "</Story>\n");

    // 2. Scripted waits plot (pausing movie -> STORY_MOVIE_DONE -> blocking speech -> STORY_SPEECH_DONE -> dialog -> VICTORY)
    write_file(xml / "Story_Plots_1938_Waits.xml",
               "<Story_Mode_Plots><Lua_Script>Story_1938_Waits</Lua_Script><Active_Plot>Story_1938_Waits.xml</Active_Plot></Story_Mode_Plots>\n");
    write_file(xml / "Story_1938_Waits.xml",
               "<Story>\n"
               " <Event Name=\"InitFlags\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>0</Event_Param1>"
               "<Reward_Type>SET_FLAG</Reward_Type><Reward_Param1>WaitStage</Reward_Param1><Reward_Param2>0</Reward_Param2></Event>\n"
               " <Event Name=\"OnMovie\"><Event_Type>STORY_MOVIE_DONE</Event_Type><Event_Param1>Movie_1938</Event_Param1>"
               "<Reward_Type>INCREMENT_FLAG</Reward_Type><Reward_Param1>WaitStage</Reward_Param1><Reward_Param2>1</Reward_Param2></Event>\n"
               " <Event Name=\"OnSpeech\"><Event_Type>STORY_SPEECH_DONE</Event_Type><Event_Param1>Speech_1938</Event_Param1>"
               "<Reward_Type>INCREMENT_FLAG</Reward_Type><Reward_Param1>WaitStage</Reward_Param1><Reward_Param2>10</Reward_Param2></Event>\n"
               " <Event Name=\"OnStaleTrap\"><Event_Type>STORY_GENERIC</Event_Type><Event_Param1>Stale_Mutate_Trap</Event_Param1>"
               "<Perpetual>True</Perpetual><Reward_Type>INCREMENT_FLAG</Reward_Type><Reward_Param1>WaitStage</Reward_Param1>"
               "<Reward_Param2>1000</Reward_Param2></Event>\n"
               "</Story>\n");
    write_file(scripts / "Story_1938_Waits.lua",
               "function Base_Definitions() ServiceRate = 0.2 polls = 0 end\n"
               "function main() while true do polls = polls + 1 coroutine.yield(true) end end\n");

    // 3. Multi-transition campaign plot (mode 2 -> corruption mission mode 3 -> galaxy mode 4 -> linked tactical story mode 5 -> galaxy mode 6 -> campaign victory)
    write_file(xml / "Story_Plots_1938_Multi.xml",
               "<Story_Mode_Plots><Lua_Script>Story_1938_Multi</Lua_Script><Active_Plot>Story_1938_Multi.xml</Active_Plot></Story_Mode_Plots>\n");
    write_file(xml / "Story_1938_Multi.xml",
               "<Story>\n"
               " <Event Name=\"InitMulti\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>0</Event_Param1>"
               "<Reward_Type>SET_FLAG</Reward_Type><Reward_Param1>MultiProgress</Reward_Param1><Reward_Param2>0</Reward_Param2></Event>\n"
               " <Event Name=\"OnCorruptDone\"><Event_Type>STORY_CORRUPTION_TACTICAL_COMPLETE</Event_Type>"
               "<Event_Param1>SP_B</Event_Param1>"
               "<Reward_Type>INCREMENT_FLAG</Reward_Type><Reward_Param1>MultiProgress</Reward_Param1><Reward_Param2>1</Reward_Param2></Event>\n"
               " <Event Name=\"TriggerLinked2\"><Event_Type>STORY_TRIGGER</Event_Type><Prereq>OnCorruptDone</Prereq>"
               "<Reward_Type>LINK_TACTICAL</Reward_Type><Reward_Param1>SP_B</Reward_Param1><Reward_Param2>SPACE</Reward_Param2>"
               "<Reward_Param3>Underworld</Reward_Param3><Reward_Param4>SP_Space_B</Reward_Param4>"
               "<Reward_Param5>Empire</Reward_Param5><Reward_Param6></Reward_Param6>"
               "<Reward_Param7>Story_Plots_1938_Multi_Tac.xml</Reward_Param7><Reward_Param8>0</Reward_Param8>"
               "<Reward_Param9>1</Reward_Param9><Reward_Param13>0</Reward_Param13></Event>\n"
               " <Event Name=\"OnMode6Closed\"><Event_Type>STORY_GENERIC</Event_Type><Event_Param1>battle_end_closed</Event_Param1>"
               "<Prereq>TriggerLinked2</Prereq><Reward_Type>VICTORY</Reward_Type><Reward_Param1>Underworld</Reward_Param1></Event>\n"
               " <Event Name=\"StaleMultiTrap\"><Event_Type>STORY_GENERIC</Event_Type><Event_Param1>Old_Mode_Callback</Event_Param1>"
               "<Perpetual>True</Perpetual><Reward_Type>INCREMENT_FLAG</Reward_Type><Reward_Param1>MultiProgress</Reward_Param1>"
               "<Reward_Param2>999</Reward_Param2></Event>\n"
               "</Story>\n");
    write_file(scripts / "Story_1938_Multi.lua",
               "function Base_Definitions() ServiceRate = 0.2 heartbeats = 0 end\n"
               "function main() while true do heartbeats = heartbeats + 1 coroutine.yield(true) end end\n");

    write_file(xml / "Story_Plots_1938_Corrupt_Tac.xml",
               "<Story_Mode_Plots><Active_Plot>Story_1938_Corrupt_Tac.xml</Active_Plot></Story_Mode_Plots>\n");
    write_file(xml / "Story_1938_Corrupt_Tac.xml",
               "<Story>\n"
               " <Event Name=\"CorruptHold\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>0</Event_Param1>"
               "<Reward_Type>ENABLE_VICTORY</Reward_Type><Reward_Param1>0</Reward_Param1></Event>\n"
               " <Event Name=\"CorruptWin\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>0.5</Event_Param1>"
               "<Reward_Type>VICTORY</Reward_Type><Reward_Param1>Underworld</Reward_Param1><Reward_Param2>1</Reward_Param2></Event>\n"
               "</Story>\n");

    write_file(xml / "Story_Plots_1938_Multi_Tac.xml",
               "<Story_Mode_Plots><Lua_Script>Story_1938_Multi_Tac</Lua_Script><Active_Plot>Story_1938_Multi_Tac.xml</Active_Plot></Story_Mode_Plots>\n");
    write_file(xml / "Story_1938_Multi_Tac.xml",
               "<Story>\n"
               " <Event Name=\"TacHold\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>0</Event_Param1>"
               "<Reward_Type>ENABLE_VICTORY</Reward_Type><Reward_Param1>0</Reward_Param1></Event>\n"
               " <Event Name=\"OnTacLua\"><Event_Type>STORY_AI_NOTIFICATION</Event_Type><Event_Param2>TAC_DONE_1938</Event_Param2>"
               "<Reward_Type>INCREMENT_FLAG</Reward_Type><Reward_Param1>MultiProgress</Reward_Param1><Reward_Param2>10</Reward_Param2></Event>\n"
               " <Event Name=\"TacStoryWin\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>0.8</Event_Param1>"
               "<Reward_Type>VICTORY</Reward_Type><Reward_Param1>Underworld</Reward_Param1><Reward_Param2>1</Reward_Param2></Event>\n"
               "</Story>\n");
    write_file(scripts / "Story_1938_Multi_Tac.lua",
               "function Base_Definitions() ServiceRate = 0.1 n = 0 end\n"
               "function main() while true do n = n + 1 if n == 3 then Story_Event('TAC_DONE_1938') end coroutine.yield(true) end end\n");

    std::string err;
    return game::load_game_data_dir(path_to_utf8(out.root), out.data, &err);
}

// Helper: drives one galactic poll frame on CampaignPollChannel and waits for owner tick seq to advance (or timeout).
inline bool pump_campaign_poll_frame(game::SimOwner& owner, game::CampaignPollChannel& poll, uint64_t gen,
                                     uint64_t& frame_id, uint32_t& now_ms, uint64_t want_min_seq, uint32_t timeout_ms = 2000) {
    const uint32_t active_mode = poll.active_mode_instance();
    ++frame_id;
    now_ms += 34u;  // > 33 ms so CampaignPollChannel arms/ticks cleanly
    if (!poll.post_begin(gen, active_mode, frame_id, now_ms)) return false;
    const auto pub = owner.wait_publication(want_min_seq, timeout_ms);
    (void)poll.post_after_present(gen, active_mode, frame_id, now_ms + 1u);
    return pub != nullptr;
}

inline void run_campaign_special_cases_1938() {
    alamo::test::section("#1938 (19b): campaign special cases on SimOwner + CampaignPollChannel + MediaGateFence + StoryFeedbackRouter");
    CampaignDataFixture fx;
    CHECK(build_campaign_fixture(fx, "lifecycle"));
    std::vector<std::string> trace;

    // ----------------------------------------------------------------------------------
    // Case 1: Linked battle (P13 banner -> linked battle -> last_battle_skipped_dialog ->
    // STORY_GENERIC("battle_end_closed") via StoryFeedbackRouter + CommandAdmissionQueue,
    // zero lost or duplicated notifications across save/continue).
    // ----------------------------------------------------------------------------------
    {
        ScopedVmLeakCheck vm_check;
        const std::string save_file = path_to_utf8(fx.root / "linked_1938.alsv");
        game::SessionSpec spec;
        spec.kind = game::SessionKind::Campaign;
        spec.campaign = "GC_1938_LINKED";
        spec.seed = 1938;
        spec.ask_battle_choice = true;
        spec.battle_max_frames = 300;

        // Run A (gen 1): reach linked battle, return to galaxy (mode 2 -> 3 -> 4), observe last_battle_skipped_dialog,
        // save right after return, then route battle_end_closed via StoryFeedbackRouter + CommandAdmissionQueue.
        jobs::JobSystem js1(jobs::JobSystemConfig{2});
        game::CampaignPollChannel poll1;
        game::MediaGateFence fence1;
        game::CommandAdmissionQueue admit1;
        game::StoryFeedbackRouter router1;
        router1.set_active_context(1, 2, false);

        std::atomic<bool> saw_banner{false};
        std::atomic<bool> banner_begun{false};
        std::atomic<bool> saw_battle{false};
        std::atomic<bool> saw_skipped_dialog{false};
        std::atomic<uint64_t> cur_mode{2};
        std::atomic<uint64_t> last_tick{0};

        game::SimOwner owner1;
        poll1.set_wake_callback([&owner1]() { owner1.wake(); });

        game::SimOwnerConfig cfg1;
        cfg1.data = &fx.data;
        cfg1.sim_js = &js1;
        cfg1.spec = spec;
        cfg1.campaign_poll = &poll1;
        cfg1.media_gate = &fence1;
        cfg1.session_generation = 1;
        cfg1.mode_instance = 0;

        game::SimOwnerHooks hooks1;
        hooks1.on_after_tick = [&](const game::GameSession& s, uint64_t tick, std::string&) {
            last_tick.store(tick, std::memory_order_release);
            cur_mode.store(s.active_mode_instance(), std::memory_order_release);
            if (s.linked_banner_pending()) saw_banner.store(true, std::memory_order_release);
            if (s.in_battle()) saw_battle.store(true, std::memory_order_release);
            if (!s.in_battle() && s.battles() && s.battles()->battles_fought() >= 1 &&
                s.battles()->missions().linked_presentation().last_battle_skipped_dialog) {
                saw_skipped_dialog.store(true, std::memory_order_release);
            }
            return true;
        };

        std::string err;
        CHECK(owner1.start(cfg1, hooks1, &err));
        uint64_t fid = 0;
        uint32_t now_ms = 0;
        uint64_t seq = 0;

        // Advance galactic ticks until P13 linked banner comes up (mode 2).
        for (int step = 0; step < 80 && !saw_banner.load(std::memory_order_acquire); ++step) {
            ++seq;
            CHECK(pump_campaign_poll_frame(owner1, poll1, 1, fid, now_ms, seq));
        }
        CHECK(saw_banner.load(std::memory_order_acquire));
        CHECK(cur_mode.load(std::memory_order_acquire) == 2);
        trace.push_back("linked:gen1:mode=2:banner_up");

        // Send Begin on owner thread and wait for linked battle to enter (mode 3) and return to galaxy (mode 4).
        CHECK(owner1.enqueue_session_op([&](game::GameSession& s) {
            CHECK(s.begin_linked());
            banner_begun.store(true, std::memory_order_release);
        }));
        const auto battle_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
        while (!saw_skipped_dialog.load(std::memory_order_acquire) &&
               std::chrono::steady_clock::now() < battle_deadline) {
            if (!saw_battle.load(std::memory_order_acquire)) {
                ++fid;
                now_ms += 34u;
                poll1.post_begin(1, poll1.active_mode_instance(), fid, now_ms);
                poll1.post_after_present(1, poll1.active_mode_instance(), fid, now_ms + 1u);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        CHECK(banner_begun.load(std::memory_order_acquire));
        CHECK(saw_battle.load(std::memory_order_acquire));
        CHECK(saw_skipped_dialog.load(std::memory_order_acquire));
        CHECK(cur_mode.load(std::memory_order_acquire) == 4);
        trace.push_back("linked:gen1:mode=2->3->4:last_battle_skipped_dialog=1");

        // Park and save right after linked battle return BEFORE routing battle_end_closed.
        CHECK(owner1.park(5000));
        bool saved_ok = false;
        CHECK(owner1.enqueue_session_op([&](game::GameSession& s) {
            SaveFile sf;
            std::string why;
            if (s.save(sf, game::SaveMeta{}, &why) && game::write_save_file(sf, save_file, &why)) saved_ok = true;
        }));
        owner1.resume_parked();
        // Pump one poll frame to drain op and save.
        const uint64_t tick_after_return = last_tick.load(std::memory_order_acquire);
        const auto wait_save = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!saved_ok && std::chrono::steady_clock::now() < wait_save) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        CHECK(saved_ok);
        trace.push_back("linked:gen1:saved_after_return@tick=" + std::to_string(tick_after_return));

        // Route STORY_GENERIC("battle_end_closed") in gen 1 + inject duplicate & stale mode 3 callback.
        router1.set_active_context(1, 4, false);
        sim::StoryUiNotification closed_n;
        closed_n.kind = sim::StoryUiEvent::Generic;
        closed_n.name = "battle_end_closed";
        CHECK(router1.submit_notification({0, 1, 3, tick_after_return, 9001, closed_n}, admit1).result ==
              game::StoryFeedbackResult::StaleMode);
        CHECK(router1.submit_notification({0, 1, 4, tick_after_return, 9001, closed_n}, admit1).submitted());
        CHECK(router1.submit_notification({0, 1, 4, tick_after_return, 9001, closed_n}, admit1).result ==
              game::StoryFeedbackResult::Duplicate);

        std::atomic<bool> drained1{false};
        CHECK(owner1.enqueue_session_op([&](game::GameSession& s) {
            const auto d = admit1.drain_on_owner(s, 1, 4);
            CHECK(d.commands_scheduled == 1 && d.refused == 0);
            drained1.store(true, std::memory_order_release);
        }));
        const auto wait_d1 = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!drained1.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < wait_d1)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        CHECK(drained1.load(std::memory_order_acquire));

        const uint64_t base_seq = owner1.latest_publication() ? owner1.latest_publication()->timing.sequence : 0;
        for (int i = 1; i <= 5; ++i) CHECK(pump_campaign_poll_frame(owner1, poll1, 1, fid, now_ms, base_seq + static_cast<uint64_t>(i)));

        int64_t flag_gen1 = -1;
        CHECK(owner1.enqueue_session_op([&](game::GameSession& s) {
            if (const sim::StorySession* st = s.host().story(); st && st->plot_set_count() > 0)
                flag_gen1 = st->model(0).flag("BattleEndClosedCount");
        }));
        CHECK(owner1.park(5000));
        owner1.resume_parked();
        stop_and_join(owner1);
        CHECK(flag_gen1 == 1);

        // Run B (gen 2): restore from save_file, reject stale gen 1 callback, deliver battle_end_closed once.
        jobs::JobSystem js2(jobs::JobSystemConfig{2});
        game::CampaignPollChannel poll2;
        game::MediaGateFence fence2;
        game::CommandAdmissionQueue admit2;
        game::StoryFeedbackRouter router2;
        router2.set_active_context(2, 4, false);

        game::SimOwner owner2;
        poll2.set_wake_callback([&owner2]() { owner2.wake(); });
        game::SimOwnerConfig cfg2;
        cfg2.data = &fx.data;
        cfg2.sim_js = &js2;
        cfg2.save_path = save_file;
        cfg2.campaign_poll = &poll2;
        cfg2.media_gate = &fence2;
        cfg2.session_generation = 2;
        cfg2.mode_instance = 0;

        CHECK(owner2.start(cfg2, {}, &err));
        CHECK(poll2.active_mode_instance() == 4);
        CHECK(!poll2.post_begin(1, 4, 1, 100));  // stale gen 1 rejected by CampaignPollChannel
        CHECK(router2.submit_notification({0, 1, 4, tick_after_return, 9001, closed_n}, admit2).result ==
              game::StoryFeedbackResult::StaleGeneration);
        CHECK(router2.submit_notification({0, 2, 3, tick_after_return, 9001, closed_n}, admit2).result ==
              game::StoryFeedbackResult::StaleMode);
        CHECK(router2.submit_notification({0, 2, 4, tick_after_return, 9001, closed_n}, admit2).submitted());
        CHECK(router2.submit_notification({0, 2, 4, tick_after_return, 9001, closed_n}, admit2).result ==
              game::StoryFeedbackResult::Duplicate);

        std::atomic<bool> drained2{false};
        CHECK(owner2.enqueue_session_op([&](game::GameSession& s) {
            CHECK(s.battles() && s.battles()->missions().linked_presentation().last_battle_skipped_dialog);
            const auto d = admit2.drain_on_owner(s, 2, 4);
            CHECK(d.commands_scheduled == 1 && d.refused == 0);
            drained2.store(true, std::memory_order_release);
        }));
        const auto wait_d2 = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!drained2.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < wait_d2)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        CHECK(drained2.load(std::memory_order_acquire));

        uint64_t fid2 = 0;
        uint32_t now_ms2 = 0;
        for (int i = 1; i <= 5; ++i) CHECK(pump_campaign_poll_frame(owner2, poll2, 2, fid2, now_ms2, static_cast<uint64_t>(i)));

        int64_t flag_gen2 = -1;
        CHECK(owner2.enqueue_session_op([&](game::GameSession& s) {
            if (const sim::StorySession* st = s.host().story(); st && st->plot_set_count() > 0)
                flag_gen2 = st->model(0).flag("BattleEndClosedCount");
        }));
        CHECK(owner2.park(5000));
        owner2.resume_parked();
        stop_and_join(owner2);
        CHECK(flag_gen2 == 1 && flag_gen2 == flag_gen1);
        CHECK(fence1.active_gate_count() == 0 && fence2.active_gate_count() == 0);

        size_t vc = 0, vcl = 0, vl = 0;
        vm_check.snapshot(vc, vcl, vl);
        CHECK(vl == 0 && vc == vcl);
        trace.push_back("linked:gen2:restored_mode=4:closed_count=1:stale_dropped=2:vms_leaked=" + std::to_string(vl));
    }

    // ----------------------------------------------------------------------------------
    // Case 2: Scripted waits under delayed presentation, out-of-band cancellation, and
    // stale callbacks from retired (session_generation, mode_instance).
    // ----------------------------------------------------------------------------------
    {
        ScopedVmLeakCheck vm_check;
        const std::string wait_save = path_to_utf8(fx.root / "waits_1938.alsv");
        game::SessionSpec spec;
        spec.kind = game::SessionKind::Campaign;
        spec.campaign = "GC_1938_WAITS";
        spec.seed = 1939;

        jobs::JobSystem js(jobs::JobSystemConfig{2});
        game::CampaignPollChannel poll;
        game::MediaGateFence fence;

        game::SimOwner owner;
        poll.set_wake_callback([&owner]() { owner.wake(); });
        game::SimOwnerConfig cfg;
        cfg.data = &fx.data;
        cfg.sim_js = &js;
        cfg.spec = spec;
        cfg.campaign_poll = &poll;
        cfg.media_gate = &fence;
        cfg.session_generation = 1;
        cfg.mode_instance = 0;

        std::string err;
        CHECK(owner.start(cfg, {}, &err));
        uint64_t fid = 0;
        uint32_t now_ms = 0;
        CHECK(pump_campaign_poll_frame(owner, poll, 1, fid, now_ms, 1));
        CHECK(pump_campaign_poll_frame(owner, poll, 1, fid, now_ms, 2));

        // Open a PausingMovie gate on (gen=1, mode=2); delay main-thread ack while owner enters gate hold!
        const game::MediaGateOpId movie_op =
            fence.open_gate(game::MediaGateRequest::pausing_movie(1, 2, 2, "Movie_1938"));
        CHECK(movie_op != game::kNoMediaGateOpId);
        // Post a poll begin so owner advances into MediaGateFence wait.
        ++fid;
        now_ms += 34u;
        CHECK(poll.post_begin(1, 2, fid, now_ms));
        const auto hold_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!owner.is_holding_tick() && std::chrono::steady_clock::now() < hold_deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        CHECK(owner.is_holding_tick());
        CHECK(owner.ticks_completed() == 2);

        // Delayed presentation: ack without feedback refused; stale gen/mode ack refused; then supply_feedback_and_ack releases!
        CHECK(fence.acknowledge(movie_op, 1, 2) == game::MediaGateAckStatus::MissingRequiredFeedback);
        CHECK(fence.supply_feedback_and_ack(movie_op, 0, 2, game::make_movie_done_feedback("Movie_1938")) ==
              game::MediaGateAckStatus::StaleGeneration);
        CHECK(fence.supply_feedback_and_ack(movie_op, 1, 1, game::make_movie_done_feedback("Movie_1938")) ==
              game::MediaGateAckStatus::StaleMode);
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        CHECK(owner.ticks_completed() == 2);  // still held during delayed presentation
        CHECK(fence.supply_feedback_and_ack(movie_op, 1, 2, game::make_movie_done_feedback("Movie_1938")) ==
              game::MediaGateAckStatus::Acknowledged);
        // Now owner drains STORY_MOVIE_DONE and steps tick 3!
        CHECK(owner.wait_publication(3, 3000) != nullptr);
        CHECK(poll.post_after_present(1, 2, fid, now_ms + 1u));
        CHECK(pump_campaign_poll_frame(owner, poll, 1, fid, now_ms, 4));
        CHECK(pump_campaign_poll_frame(owner, poll, 1, fid, now_ms, 5));

        int64_t stage_after_movie = -1;
        bool saved_wait = false;
        CHECK(owner.park(5000));
        CHECK(owner.enqueue_session_op([&](game::GameSession& s) {
            if (const sim::StorySession* st = s.host().story(); st && st->plot_set_count() > 0)
                stage_after_movie = st->model(0).flag("WaitStage");
            SaveFile sf;
            std::string why;
            if (s.save(sf, game::SaveMeta{}, &why) && game::write_save_file(sf, wait_save, &why)) saved_wait = true;
        }));
        owner.resume_parked();
        const auto wait_sv = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!saved_wait && std::chrono::steady_clock::now() < wait_sv)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        CHECK(saved_wait && stage_after_movie == 1);
        trace.push_back("waits:gen1:delayed_movie_ack_released:WaitStage=1");

        // Now open a BlockingSpeech gate and test OUT-OF-BAND CANCELLATION while owner is blocked in the wait!
        const game::MediaGateOpId speech_op =
            fence.open_gate(game::MediaGateRequest::blocking_speech(1, 2, 5, "Speech_1938"));
        CHECK(speech_op != game::kNoMediaGateOpId);
        ++fid;
        now_ms += 34u;
        CHECK(poll.post_begin(1, 2, fid, now_ms));
        const auto hold2 = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!owner.is_holding_tick() && std::chrono::steady_clock::now() < hold2)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        CHECK(owner.is_holding_tick());
        const auto t_cancel = std::chrono::steady_clock::now();
        fence.request_cancel();
        stop_and_join(owner);
        const auto cancel_ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t_cancel).count();
        CHECK(cancel_ms < 500 && !owner.running() && !owner.failed());
        fence.reset();
        CHECK(fence.active_gate_count() == 0 && fence.pending_reserved_feedback_count() == 0);
        trace.push_back("waits:gen1:oob_cancel_ms=" + std::to_string(cancel_ms) + ":dangling_gates=0");

        // Resume from save on gen=2, inject stale gen=1 / old-mode callbacks (including Stale_Mutate_Trap!),
        // and prove ZERO old-mode messages mutate the resumed game!
        jobs::JobSystem js2(jobs::JobSystemConfig{2});
        game::CampaignPollChannel poll2;
        game::MediaGateFence fence2;
        game::CommandAdmissionQueue admit2;
        game::StoryFeedbackRouter router2;
        router2.set_active_context(2, 2, false);

        game::SimOwner owner2;
        poll2.set_wake_callback([&owner2]() { owner2.wake(); });
        game::SimOwnerConfig cfg2;
        cfg2.data = &fx.data;
        cfg2.sim_js = &js2;
        cfg2.save_path = wait_save;
        cfg2.campaign_poll = &poll2;
        cfg2.media_gate = &fence2;
        cfg2.session_generation = 2;
        cfg2.mode_instance = 0;

        CHECK(owner2.start(cfg2, {}, &err));
        sim::StoryUiNotification trap;
        trap.kind = sim::StoryUiEvent::Generic;
        trap.name = "Stale_Mutate_Trap";
        CHECK(router2.submit_notification({0, 1, 2, 5, 111, trap}, admit2).result ==
              game::StoryFeedbackResult::StaleGeneration);
        CHECK(router2.submit_notification({0, 2, 1, 5, 112, trap}, admit2).result ==
              game::StoryFeedbackResult::StaleMode);
        CHECK(admit2.inbox_size() == 0);
        CHECK(!poll2.post_begin(1, 2, 1, 100));
        CHECK(!poll2.post_begin(2, 1, 2, 100));

        // Deliver valid gen=2 SPEECH_DONE via MediaGateFence -> WaitStage becomes 1 + 10 = 11 (NOT 1011!).
        const game::MediaGateOpId sp2 =
            fence2.open_gate(game::MediaGateRequest::blocking_speech(2, 2, 5, "Speech_1938"));
        CHECK(sp2 != game::kNoMediaGateOpId);
        CHECK(fence2.supply_feedback_and_ack(sp2, 1, 2, game::make_speech_done_feedback("Speech_1938")) ==
              game::MediaGateAckStatus::StaleGeneration);
        CHECK(fence2.supply_feedback_and_ack(sp2, 2, 2, game::make_speech_done_feedback("Speech_1938")) ==
              game::MediaGateAckStatus::Acknowledged);

        uint64_t fid2 = 0;
        uint32_t now_ms2 = 0;
        for (int i = 1; i <= 4; ++i) CHECK(pump_campaign_poll_frame(owner2, poll2, 2, fid2, now_ms2, static_cast<uint64_t>(i)));

        int64_t stage_gen2 = -1;
        CHECK(owner2.enqueue_session_op([&](game::GameSession& s) {
            if (const sim::StorySession* st = s.host().story(); st && st->plot_set_count() > 0)
                stage_gen2 = st->model(0).flag("WaitStage");
        }));
        CHECK(owner2.park(5000));
        owner2.resume_parked();
        stop_and_join(owner2);
        CHECK(stage_gen2 == 11);  // 1 (movie) + 10 (speech); 0 mutations from stale trap (+1000)!

        size_t vc = 0, vcl = 0, vl = 0;
        vm_check.snapshot(vc, vcl, vl);
        CHECK(vl == 0 && vc == vcl && vc >= 2);
        trace.push_back("waits:gen2:resumed_WaitStage=11:stale_mutations=0:vms_created=" + std::to_string(vc) +
                        ":vms_closed=" + std::to_string(vcl) + ":vms_leaked=" + std::to_string(vl));
    }

    // ----------------------------------------------------------------------------------
    // Case 3 & 4: Corruption mission + tactical story across monotonic mode_instance
    // (2 -> 3 -> 4 -> 5 -> 6), outgoing mode callbacks rejected (StaleMode / StaleGeneration),
    // ordered story notifications match uninterrupted inline play, campaign end (+1/-1) &
    // clean SimOwner teardown (0 leaked Lua VMs, 0 dangling media gates or callbacks).
    // ----------------------------------------------------------------------------------
    {
        ScopedVmLeakCheck vm_check;
        game::SessionSpec spec;
        spec.kind = game::SessionKind::Campaign;
        spec.campaign = "GC_1938_MULTI";
        spec.seed = 1940;
        spec.battle_max_frames = 300;

        // First collect uninterrupted inline reference story notifications & final victory outcome.
        std::vector<std::string> ref_story_events;
        int32_t ref_vic_uw = 0, ref_vic_emp = 0;
        int64_t ref_progress = -1;
        {
            jobs::JobSystem rjs(jobs::JobSystemConfig{0});
            game::GameSession rs(fx.data, rjs, spec);
            std::vector<std::string> diag;
            CHECK(rs.start(&diag));
            CHECK(rs.active_mode_instance() == 2);
            bool sent_corrupt = false;
            bool sent_closed = false;
            for (int t = 0; t < 600; ++t) {
                CHECK(rs.tick());
                if (!sent_corrupt && t == 3) {
                    const galactic::GalacticSim* g = rs.galaxy();
                    CHECK(g != nullptr);
                    objects::ObjectHandle hero{};
                    const objects::TypeIndex dt = fx.data.types.resolve_name("SP_Defiler");
                    for (objects::ObjectHandle h : g->planets()[0].surface)
                        if (g->store().alive(h) && g->store().type(h) == dt) hero = h;
                    CHECK(g->store().alive(hero));
                    const uint32_t hid = static_cast<uint32_t>(g->store().id(hero));
                    const uint32_t pb = static_cast<uint32_t>(g->store().id(g->planets()[1].object));
                    CHECK(rs.submit(sim::corruption_command(hid, pb, 2)).ok());
                    sent_corrupt = true;
                }
                if (!sent_closed && rs.active_mode_instance() == 6) {
                    sim::StoryUiNotification n;
                    n.kind = sim::StoryUiEvent::Generic;
                    n.name = "battle_end_closed";
                    CHECK(rs.notify_story_ui(n));
                    sent_closed = true;
                }
                if (rs.galaxy() && galactic::check_victory(*rs.galaxy()).finished()) break;
            }
            if (const sim::StorySession* st = rs.host().story(); st && st->plot_set_count() > 0) {
                for (const lua::StoryFired& f : st->model(0).fired()) ref_story_events.push_back(f.event_name);
                ref_progress = st->model(0).flag("MultiProgress");
            }
            CHECK(rs.galaxy() != nullptr);
            ref_vic_emp = galactic::victory_outcome(*rs.galaxy(), 0);
            ref_vic_uw = galactic::victory_outcome(*rs.galaxy(), 1);
            CHECK(ref_vic_uw == 1 && ref_vic_emp == -1 && ref_progress == 11);
        }

        // Now run the exact same multi-transition campaign on dedicated SimOwner + CampaignPollChannel +
        // MediaGateFence + StoryFeedbackRouter, verifying monotonic modes 2 -> 3 -> 4 -> 5 -> 6 and rejecting
        // outgoing callbacks at every transition!
        jobs::JobSystem js(jobs::JobSystemConfig{2});
        game::CampaignPollChannel poll;
        game::MediaGateFence fence;
        game::CommandAdmissionQueue admit;
        game::StoryFeedbackRouter router;
        router.set_active_context(1, 2, false);

        std::mutex mode_mu;
        std::vector<uint64_t> mode_history{2};
        std::atomic<uint64_t> latest_mode{2};
        std::atomic<bool> campaign_finished{false};
        std::atomic<bool> in_battle_flag{false};

        game::SimOwner owner;
        poll.set_wake_callback([&owner]() { owner.wake(); });
        game::SimOwnerConfig cfg;
        cfg.data = &fx.data;
        cfg.sim_js = &js;
        cfg.spec = spec;
        cfg.campaign_poll = &poll;
        cfg.media_gate = &fence;
        cfg.session_generation = 1;
        cfg.mode_instance = 0;

        std::atomic<uint32_t> stale_rejected{0};
        sim::StoryUiNotification old_trap;
        old_trap.kind = sim::StoryUiEvent::Generic;
        old_trap.name = "Old_Mode_Callback";

        game::SimOwnerHooks hooks;
        hooks.on_after_tick = [&](const game::GameSession& s, uint64_t, std::string&) {
            const uint64_t m = s.active_mode_instance();
            in_battle_flag.store(s.in_battle(), std::memory_order_release);
            const uint64_t prev_m = latest_mode.load(std::memory_order_acquire);
            if (m != prev_m) {
                latest_mode.store(m, std::memory_order_release);
                {
                    std::lock_guard<std::mutex> lk(mode_mu);
                    mode_history.push_back(m);
                }
                // Immediately advance active context and verify outgoing mode & old-gen callbacks are rejected.
                router.set_active_context(1, m, false);
                if (router.submit_notification({0, 1, prev_m, 1, 500 + m, old_trap}, admit).result ==
                    game::StoryFeedbackResult::StaleMode) {
                    stale_rejected.fetch_add(1, std::memory_order_relaxed);
                }
                if (router.submit_notification({0, 0, m, 1, 600 + m, old_trap}, admit).result ==
                    game::StoryFeedbackResult::StaleGeneration) {
                    stale_rejected.fetch_add(1, std::memory_order_relaxed);
                }
            }
            if (s.galaxy() && galactic::check_victory(*s.galaxy()).finished()) {
                campaign_finished.store(true, std::memory_order_release);
            }
            return true;
        };

        std::string err;
        CHECK(owner.start(cfg, hooks, &err));
        uint64_t fid = 0;
        uint32_t now_ms = 0;
        for (int i = 1; i <= 3; ++i) CHECK(pump_campaign_poll_frame(owner, poll, 1, fid, now_ms, static_cast<uint64_t>(i)));

        // Trigger corruption mission from mode 2 -> mode 3 -> mode 4 -> auto-linked tactical story mode 5 -> mode 6!
        std::atomic<bool> corrupt_submitted{false};
        CHECK(owner.enqueue_session_op([&](game::GameSession& s) {
            const galactic::GalacticSim* g = s.galaxy();
            CHECK(g != nullptr);
            objects::ObjectHandle hero{};
            const objects::TypeIndex dt = fx.data.types.resolve_name("SP_Defiler");
            for (objects::ObjectHandle h : g->planets()[0].surface)
                if (g->store().alive(h) && g->store().type(h) == dt) hero = h;
            CHECK(g->store().alive(hero));
            const uint32_t hid = static_cast<uint32_t>(g->store().id(hero));
            const uint32_t pb = static_cast<uint32_t>(g->store().id(g->planets()[1].object));
            CHECK(s.submit(sim::corruption_command(hid, pb, 2)).ok());
            corrupt_submitted.store(true, std::memory_order_release);
        }));

        uint64_t last_checked_mode = 2;
        bool sent_mode6_closed = false;

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        while (!campaign_finished.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline) {
            const uint64_t m = latest_mode.load(std::memory_order_acquire);
            if (m != last_checked_mode) {
                CHECK(m > last_checked_mode);  // strictly monotonic
                CHECK(!poll.post_begin(1, static_cast<uint32_t>(last_checked_mode), ++fid, now_ms + 34u));
                last_checked_mode = m;
            }
            if (m == 6 && !sent_mode6_closed) {
                sim::StoryUiNotification closed_n;
                closed_n.kind = sim::StoryUiEvent::Generic;
                closed_n.name = "battle_end_closed";
                CHECK(router.submit_notification({0, 1, 6, 1, 700, closed_n}, admit).submitted());
                CHECK(owner.enqueue_session_op([&](game::GameSession& s) {
                    const auto d = admit.drain_on_owner(s, 1, 6);
                    CHECK(d.commands_scheduled == 1 && d.refused == 0);
                }));
                sent_mode6_closed = true;
            }
            if (!in_battle_flag.load(std::memory_order_acquire)) {
                ++fid;
                now_ms += 34u;
                poll.post_begin(1, poll.active_mode_instance(), fid, now_ms);
                poll.post_after_present(1, poll.active_mode_instance(), fid, now_ms + 1u);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }

        CHECK(corrupt_submitted.load(std::memory_order_acquire));
        CHECK(sent_mode6_closed);
        CHECK(campaign_finished.load(std::memory_order_acquire));

        std::vector<std::string> owner_story_events;
        int32_t owner_vic_uw = 0, owner_vic_emp = 0;
        int64_t owner_progress = -1;
        CHECK(owner.park(5000));
        CHECK(owner.enqueue_session_op([&](game::GameSession& s) {
            if (const sim::StorySession* st = s.host().story(); st && st->plot_set_count() > 0) {
                for (const lua::StoryFired& f : st->model(0).fired()) owner_story_events.push_back(f.event_name);
                owner_progress = st->model(0).flag("MultiProgress");
            }
            CHECK(s.galaxy() != nullptr);
            owner_vic_emp = galactic::victory_outcome(*s.galaxy(), 0);
            owner_vic_uw = galactic::victory_outcome(*s.galaxy(), 1);
        }));
        owner.resume_parked();
        // Wait briefly for the op to run, then cleanly tear down SimOwner.
        const auto wait_op = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (owner_vic_uw == 0 && std::chrono::steady_clock::now() < wait_op)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        stop_and_join(owner);

        std::vector<uint64_t> modes_copy;
        {
            std::lock_guard<std::mutex> lk(mode_mu);
            modes_copy = mode_history;
        }
        const std::vector<uint64_t> want_modes{2, 3, 4, 5, 6};
        CHECK(modes_copy == want_modes);
        const uint32_t stale_total = stale_rejected.load(std::memory_order_acquire);
        CHECK(stale_total == 8);
        CHECK(owner_story_events == ref_story_events);
        CHECK(owner_progress == ref_progress && owner_progress == 11);
        CHECK(owner_vic_uw == ref_vic_uw && owner_vic_uw == 1);
        CHECK(owner_vic_emp == ref_vic_emp && owner_vic_emp == -1);
        CHECK(fence.active_gate_count() == 0 && fence.pending_reserved_feedback_count() == 0);
        CHECK(admit.inbox_size() == 0);

        size_t vc = 0, vcl = 0, vl = 0;
        vm_check.snapshot(vc, vcl, vl);
        CHECK(vl == 0 && vc == vcl && vc >= 4);

        std::ostringstream ms;
        for (size_t i = 0; i < modes_copy.size(); ++i) {
            if (i) ms << "->";
            ms << modes_copy[i];
        }
        trace.push_back("multi:modes=" + ms.str() + ":stale_rejected=" + std::to_string(stale_total) +
                        ":story_events=" + std::to_string(owner_story_events.size()) +
                        ":progress=" + std::to_string(owner_progress) + ":victory=(emp=" +
                        std::to_string(owner_vic_emp) + ",uw=" + std::to_string(owner_vic_uw) +
                        "):vms_created=" + std::to_string(vc) + ":vms_closed=" + std::to_string(vcl) +
                        ":vms_leaked=" + std::to_string(vl));
    }

    std::printf("  [19b transition & teardown trace]\n");
    for (const std::string& line : trace) std::printf("    %s\n", line.c_str());
}

}  // namespace campaign_special_1938
