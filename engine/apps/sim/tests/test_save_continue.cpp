// alamo_sim_save_continue_tests (serves map3): save and continue on every battle fixture.
// Each fixture (battle_test_fixture.hpp sessions: a space battle, a land invasion, a space battle with a retreat, a land
// battle whose map carries placement records - hints, a company with a hint, a marker name, a build pad with a base
// level on a planet with a ground structure - roadmap map3, and #146 a space battle whose ships turn POWER_TO_WEAPONS
// on, so checkpoints fall in its active time and then in its recharge; #418 a land battle given a BOMBARD_DELAY story
// reward, TacticalBattle::reward_bombard_delay, at a battle frame; #419 a space battle with a fighter carrier whose
// launched squadron is killed at a battle frame, so the bay launches it again; #419 a land battle whose defenders are
// ordered into a bunker, GARRISON_STRUCTURE, at a battle frame; #420 a land battle with a weather scenario running and a
// space skirmish battle whose Empire buys a tech upgrade at a battle frame; #420 a space battle under a story session
// whose plot has a story-clock event and the battle's win / lose counters) runs twice from the same start:
//   continuous   ticked straight through;
//   reloaded     at every 64-tick checkpoint (the CRC golden checkpoints, ALAMO_CRC 2) the session is saved, a fresh
//                session is built like a new game, the save is loaded into it (a battle is rebuilt, then its parts are
//                read) and the run goes on in the fresh session.
// The checkpoint CRC records of both runs agree (every registered system, at every checkpoint, including the record
// the fresh session takes of the loaded state), and so do the answers the battle's Lua finders give after a load:
// Find_Hint / Get_Hint (TacticalBattle::map_hint, which lua::ObjectBridge::map_hint reads), the marker names and the
// pads' base levels, for every object of the battle; no object created after the battle start (after a load included)
// answers a map hint. #146: every ship's POWER_TO_WEAPONS state (active, ready) after a load equals the continuous run's
// at that checkpoint, and the ability fixture reaches both an active and a recharging checkpoint. #418: the battle's
// BOMBARD_DELAY override after a load equals the continuous run's at that checkpoint, and is set at some. #419: every
// carrier's hangar state (state, entries, live / remaining, next spawn) after a load equals the continuous run's, and the
// hangar fixture checkpoints both a launched squadron and the re-launch wait; every holder's occupants and walking-in
// count after a load equal the continuous run's, and the garrison fixture checkpoints a garrisoned bunker. #420: the
// weather state (scenario, type, intensity, phase) and the skirmish production state (every player's battle tech level and
// queue) after a load equal the continuous run's; the weather fixture checkpoints rain, the skirmish fixture the bought
// tech level; the story plot's event states (fired, armed, fire count, count) after a load equal the continuous run's,
// and the story fixture checkpoints its clock event fired and, after the battle, a battle counter. On every running
// battle the save ledger self-check holds too
// (TacticalBattle::check_save_ledger: state_io walks exactly the SAVED members of tactical_battle_ledger.hpp).
// #920: a battle save with a damaged first-pass chunk (galactic.state, battles) fails to load naming that chunk, and
// no battle is rebuilt. #953: so does one with a trailing byte after any chunk the first pass reads to its end (every
// expected chunk but the bottom modes' "frame" / "objects"); a trailing byte after any other chunk fails the second pass.
// #916: a land battle on a planet with a persisted pad record of a type no pad lists (on the planet at the battle start,
// made during it, or removed during it) loads with the saving battle's type list.
// #942: every load (each fixture's reloads, the first-pass and pad-record tests) reads a copy of the save that went through
// its bytes (SaveFile::encode, then SaveFile::decode), so a chunk that only survives in memory fails; a decode failure
// names the fixture and tick.
// #943: after each of a fixture's reloads, the loaded session is saved again before any tick, and that save equals the
// file it was loaded from chunk by chunk (save_compare.hpp: same chunks, order, versions and bytes). This catches what a
// load leaves of the rebuild's setup and a read that does not match its write. A difference prints the fixture, the tick,
// the chunk and its first differing byte; one listed in kKnownResave (filed under #909) is printed, not failed.
// #944: the continuous run also saves at every checkpoint (which changes nothing: its checkpoint records are the golden).
// The reloaded run's save at each checkpoint (of the session loaded at the one before) equals the continuous run's save
// there, chunk by chunk; and a third run per fixture loads once, at its first battle checkpoint, and its save at every
// later checkpoint equals the continuous run's (as do its checkpoint records). This catches unsaved state that drives the
// simulation, hashed or not. Known differences are listed in kKnownDelayed, as for #943.
// #946: a space battle under a story whose plot names a tactical plot set (STORY_SPACE_TACTICAL) with a Lua script: main
// raises a story event at its first resume and after 20 services, a tactical story-clock event fires, and their rewards
// set and add to a flag a STORY_FLAG event waits for. The tactical plot's event states, the flag and the script's threads
// and service count after a load equal the continuous run's, and checkpoints (loads too) fall with main running.
// #954: no story Lua runs while a save loads (StorySession::script_runs, a probe, does not move across SimHost::load: the
// rebuilt battle's tactical scripts are made by name and filled from the save); a battle save whose "story.lua" chunk
// lacks the tactical scripts fails naming story.lua.
// #947: a space battle in an object-script session (SimConfig::object_scripts) whose Empire star base type names a Lua
// script: its main thread starts a second thread, and both count their services in globals main also stamps with the
// object's id. Every live object script of the battle (threads, next thread id, counters, errors) after a load equals the
// continuous run's; the "object_scripts" chunk is loaded at battle checkpoints, with both threads running. The #920 / #953
// first-pass tests run on this fixture too (a trailing byte after "object_scripts" fails pass 2 naming it).
// #948: a space battle with the tactical AI on (CampaignBattleOptions::tactical_ai, "battle.ai" in the checkpoint records):
// the Underworld runs a small synthetic AIPlayerType (a space goal set and template, no plans), with the AI lane off and,
// in a second fixture, on. The "battle.ai" chunk is in every battle save; a fourth run that never saves tells whether the
// continuous run's saves move its CRC (the chunk's write first syncs the AI lane: BattleAi::lane_sync). The first-pass
// tests run on both.
// #949: a land skirmish battle started directly on its map (CampaignBattles::start_map_battle, BattleConfig::skirmish_map;
// no fleet move, no conflict), saved and loaded mid-battle like the others; the first-pass tests run on it too.
// Modes:
//   (none)                        every fixture at 0 workers
//   --workers N [--crc-out F]     every fixture at N workers; --crc-out writes the continuous runs' checkpoint records
//   [--golden F]                  and --golden compares them with that file (alamo_add_worker_count_check: 0 / 1 / 4)
#include "battle_test_fixture.hpp"
#include "alamo/sim/battle_ai.hpp"
#include "alamo/sim/story_session.hpp"
#include "alamo/core/save_compare.hpp"  // #943: saves compared chunk by chunk
#include "alamo/lua/story_model.hpp"  // #420: the story fixture's plot readout
#include "campaign_transition_save_fixtures.hpp"  // #1937 (19a.3) / #1938 (19b): campaign transition save/continue fixtures

#include <bit>
#include <sstream>
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "alamo/tactical/hangar/hangar_system.hpp"
#include "alamo/test/runner.hpp"

namespace {

constexpr uint64_t kCheckpoint = 64;  // the golden checkpoint interval (docs/SIMULATION.md "CRC log formats")

struct Fixture {
    const char* name;
    bool land;
    float retreat_ratio;
    bool records;  // land map with placement records (hints, a hinted company, a marker name, a levelled pad)
    uint64_t ticks;
    uint64_t ability_frame = 0;  // #146: the battle frame at which every ship with POWER_TO_WEAPONS turns it on (0: never)
    uint64_t reward_frame = 0;   // #418: the battle frame of the BOMBARD_DELAY reward (0: never)
    float bombard_delay = 0.0f;  // its seconds
    uint64_t hangar_kill_frame = 0;  // #419: fighter data with a carrier; the battle frame its launched units are killed (0: no carrier)
    uint64_t garrison_frame = 0;     // #419: S4 data and a bunker; the battle frame the defenders are ordered into it (0: none)
    bool weather = false;            // #420: the land map's environment runs the Rain_Test weather scenario
    uint64_t skirmish_buy_frame = 0; // #420: a skirmish battle (production data); the frame the Empire buys S10_Tech_Upgrade
    bool story = false;              // #420: a story session (Story_Plots_SC.xml) runs from the start (story CRC on)
    uint64_t flagship_kill_frame = 0;  // #758: flagship data, an Underworld hero inside its lead; the frame the lead dies (0: none)
    bool tactical_plot = false;        // #946: the story's plot names a tactical plot set whose Lua script runs in the battle
    bool object_script = false;        // #947: object scripts on; the star base type names a Lua script (S10_Os_Probe)
    uint8_t tactical_ai = 0;           // #948: the tactical AI on (1: lane off, 2: lane on)
    bool map_battle = false;           // #949: a skirmish battle started on S10_Land_B (start_map_battle), production data
};

const Fixture kFixtures[] = {
    {"space", false, 0.0f, false, 2500},
    {"land", true, 0.0f, false, 3000},
    {"space_retreat", false, 0.95f, false, 2600},
    {"land_records", true, 0.0f, true, 3000},
    {"space_ability", false, 0.0f, false, 2500, 30},
    {"land_bombard_delay", true, 0.0f, false, 3000, 0, 40, 7.5f},
    {"space_hangar", false, 0.0f, false, 2500, 0, 0, 0.0f, 200},
    {"land_garrison", true, 0.0f, false, 3000, 0, 0, 0.0f, 0, 30},
    {"land_weather", true, 0.0f, false, 3000, 0, 0, 0.0f, 0, 0, true},
    {"space_skirmish", false, 0.0f, false, 2500, 0, 0, 0.0f, 0, 0, false, 2},
    {"space_story", false, 0.0f, false, 2500, 0, 0, 0.0f, 0, 0, false, 0, true},
    {"space_flagship", false, 0.0f, false, 2500, 0, 0, 0.0f, 0, 0, false, 0, false, 160},
    {"space_tactical_plot", false, 0.0f, false, 2500, 0, 0, 0.0f, 0, 0, false, 0, true, 0, true},
    {"space_object_script", false, 0.0f, false, 2500, 0, 0, 0.0f, 0, 0, false, 0, false, 0, false, true},
    {"space_tactical_ai", false, 0.0f, false, 2500, 0, 0, 0.0f, 0, 0, false, 0, false, 0, false, false, 1},
    {"space_tactical_ai_lane", false, 0.0f, false, 2500, 0, 0, 0.0f, 0, 0, false, 0, false, 0, false, false, 2},
    {"land_skirmish_map", true, 0.0f, false, 3000, 0, 0, 0.0f, 0, 0, false, 0, false, 0, false, false, 0, true},
};

// #420: the story fixture's file provider (made after its plots were written beside the default data)
std::unique_ptr<DirectoryProvider> g_story_files;

// #948: the tactical AI fixtures' setups (lane off / on), over g_ai_defs / g_ai_eqs (made once in main)
ai::AiDefinitions g_ai_defs;
ai::EquationSet g_ai_eqs;
std::shared_ptr<const TacticalAiSetup> g_tactical_ai, g_tactical_ai_lane;

// #948: a small space AIPlayerType for the Underworld (default_tactical_ai_type: its Basic_AI, AI_Player_Underworld): goals
// on enemy units, the tactical locations and two global ones, one template turning them on; no plans and no free-store
// script, so the AI's state is its goal system, UnitAI and perception (all in "battle.ai").
void make_tactical_ai(const Data& d) {
    g_ai_defs.add_goals(R"(<Goals>
  <Sc_Destroy_Unit><AIGoalApplicationFlags>Enemy_Unit | Enemy_Structure</AIGoalApplicationFlags><GameMode>Space</GameMode>
    <Category>Tactical_Targeted</Category><Reachability>Any</Reachability><Time_Limit>120</Time_Limit><Tracking_Duration>60</Tracking_Duration><Per_Failure_Desire_Adjust>-0.5</Per_Failure_Desire_Adjust></Sc_Destroy_Unit>
  <Sc_Sweep_Area><AIGoalApplicationFlags>Tactical_Location</AIGoalApplicationFlags><GameMode>Space</GameMode>
    <Category>Tactical_Targeted</Category><Reachability>Any</Reachability><Tracking_Duration>60</Tracking_Duration><Per_Failure_Desire_Adjust>-0.5</Per_Failure_Desire_Adjust></Sc_Sweep_Area>
  <Sc_Escort><AIGoalApplicationFlags>Global</AIGoalApplicationFlags><GameMode>Space</GameMode><Category>Defensive</Category></Sc_Escort>
  <Sc_Retreat><AIGoalApplicationFlags>Global</AIGoalApplicationFlags><GameMode>Space</GameMode><Category>Defensive</Category></Sc_Retreat>
</Goals>)", "Sc_Goals.xml");
    g_ai_defs.link();
    g_ai_defs.add_function_set("Sc_Space_Set", R"(<FunctionSet>
  <A><Goal>Sc_Destroy_Unit</Goal><Function>Sc_Destroy_Desire</Function></A>
  <B><Goal>Sc_Sweep_Area</Goal><Function>Sc_Sweep_Desire</Function></B>
  <C><Goal>Sc_Escort</Goal><Function>One</Function></C>
  <D><Goal>Sc_Retreat</Goal><Function>Sc_Want_Retreat</Function></D>
</FunctionSet>)", "Sc_Space_Set.xml");
    g_ai_defs.add_templates(R"(<AITemplates>
  <Sc_Space><Priority>1</Priority><Trigger>One</Trigger>
    <Turn_On><Goals><Category>Tactical_Targeted</Category><Category>Defensive</Category></Goals>
      <Plans><Goal_Category>Tactical_Targeted</Goal_Category><Goal_Category>Defensive</Goal_Category></Plans></Turn_On>
  </Sc_Space>
</AITemplates>)", "Sc_Templates.xml");
    g_ai_defs.add_players(R"(<AIPlayerType><Name>AI_Player_Underworld</Name>
  <GoalProposalFunctionSets>Sc_Space_Set</GoalProposalFunctionSets>
  <Templates><Space>Sc_Space</Space></Templates>
</AIPlayerType>)", "Sc_Player.xml");
    g_ai_eqs.add("One", "1.0");
    g_ai_eqs.add("Sc_Destroy_Desire", "2 - Variable_Target.Health");
    g_ai_eqs.add("Sc_Sweep_Desire", "(Variable_Target.EnemyForceUnnormalized > 0) * 0.5");
    g_ai_eqs.add("Sc_Want_Retreat", "(Game.Age > 75) * 3");
    g_ai_eqs.link();
    auto ts = std::make_shared<TacticalAiSetup>();
    ts->defs = &g_ai_defs;
    ts->equations = &g_ai_eqs;
    ts->files = d.files.get();
    ts->ai_lane = false;
    auto tl = std::make_shared<TacticalAiSetup>(*ts);
    tl->ai_lane = true;
    tl->campaign_ai_types = {"", "AI_Player_Underworld"};
    g_tactical_ai = std::move(ts);
    g_tactical_ai_lane = std::move(tl);
}

// #420: the weather fixture's tables (the Rain_Test scenario of test_battle_l1: CLEAR 4 s, RAIN 6 s), loaded once.
std::shared_ptr<const tactical::combat::WeatherData> g_weather;

constexpr auto kPowerToWeapons = static_cast<uint8_t>(tactical::abilities::kPowerToWeapons);

terrain::ObjectPlacement placement(const char* type, float x, float y, uint32_t owner) {
    terrain::ObjectPlacement p;
    p.type_crc = name_crc(type);
    p.owner = owner;
    p.position[0] = x;
    p.position[1] = y;
    return p;
}

// The land map with placement records: a company with a hint (its members inherit it), a
// trooper with an extra HINT, a hint and a marker name, and a hinted trooper of the attacker.
terrain::MapData records_map() {
    terrain::MapData m = land_map();
    terrain::ObjectPlacement::ExtraBehavior hint;
    hint.name_crc = name_crc("HINT");
    terrain::ObjectPlacement squad = placement("S10_Squad", 400.0f, 800.0f, 0);
    squad.hint = "squadhint";
    squad.extra_behaviors.push_back(hint);
    m.objects.push_back(squad);
    terrain::ObjectPlacement one = placement("S10_Trooper", 450.0f, 850.0f, 0);
    one.hint = "FalconGear1";
    one.extra_behaviors.push_back(hint);
    one.has_marker_name = true;
    one.marker_name = "inf4";
    m.objects.push_back(one);
    terrain::ObjectPlacement two = placement("S10_Trooper", 300.0f, 300.0f, 1);
    two.hint = "attackerhint";
    two.extra_behaviors.push_back(hint);
    two.has_marker_name = true;
    two.marker_name = "inf9";
    m.objects.push_back(two);
    // map3: a build pad with base level 1 (mini 0x0B; the planet's ground structure makes the battle's base level 1)
    terrain::ObjectPlacement pad = placement("S10_Build_Pad", 600.0f, 700.0f, 0);
    pad.placement_raw.push_back(terrain::RawMini{0x0B, {1}});
    m.objects.push_back(pad);
    return m;
}

// #419: the land map with a bunker (S4_Bunker, GARRISON_STRUCTURE) of the defender (player 0).
terrain::MapData garrison_map() {
    terrain::MapData m = land_map();
    m.objects.push_back(placement("S4_Bunker", 900.0f, 700.0f, 0));
    return m;
}

// #420: the weather fixture's land map: its one environment runs Rain_Test (as test_battle_l1's land map)
terrain::MapData weather_map() {
    terrain::MapData m = land_map();
    terrain::Environment env;
    env.weather_effect = "Rain_Test";
    m.environments.environments.push_back(env);
    return m;
}

// map3: the records fixture's extra types - a ground structure (its galactic copy at S10_B gives the land battle base
// level 1) and a build pad.
std::string records_types(std::string t) {
    const std::string end = "</S10>";
    const size_t at = t.rfind(end);
    if (at == std::string::npos) return t;
    t.insert(at, " <GroundStructure Name=\"S10_Barracks\"><Tactical_Health>500</Tactical_Health><Behavior>DUMMY_GROUND_STRUCTURE</Behavior>"
                 "</GroundStructure>\n <SpecialStructure Name=\"S10_Build_Pad\"><Behavior>TACTICAL_BUILD_OBJECTS</Behavior>"
                 "<Tactical_Health>500</Tactical_Health></SpecialStructure>\n");
    return t;
}

// #419: the hangar fixture's carrier waits 5 s before it launches again (150 frames: checkpoints fall in the wait) and
// holds two squadrons in reserve (so a killed squadron is launched again).
std::string hangar_types(std::string t) {
    const std::string from = "<Spawned_Squadron_Delay_Seconds>1.0</Spawned_Squadron_Delay_Seconds>";
    if (const size_t at = t.find(from); at != std::string::npos)
        t.replace(at, from.size(), "<Spawned_Squadron_Delay_Seconds>5.0</Spawned_Squadron_Delay_Seconds>"
                                   "<Reserve_Spawned_Units_Tech_0>S10_TIE_Squadron, 2</Reserve_Spawned_Units_Tech_0>");
    return t;
}

// #947: the object-script fixture's star base names S10_Os_Probe (its galactic copy attaches one too)
std::string object_script_types(std::string t) {
    const std::string at = "<StarBase Name=\"S10_Star_Base_1\">";
    if (const size_t i = t.find(at); i != std::string::npos) t.insert(i + at.size(), "<Lua_Script>S10_Os_Probe</Lua_Script>");
    return t;
}

// #947: the probe script, written before the data is indexed. main starts Ticker once, then both count their pumps; main
// stamps the object's id each pump (the Object wrapper after a load).
void object_script_files(const fs::path& root) {
    write_file(root / "Data/Scripts/GameObject/S10_Os_Probe.lua",
               "function Base_Definitions() ServiceRate = 0.1 pumps = 0 ticks = 0 last_id = -1 end\n"
               "function Ticker() while true do ticks = ticks + 1 coroutine.yield(true) end end\n"
               "function main() Create_Thread('Ticker')\n"
               "  while true do pumps = pumps + 1 last_id = Object.Get_Object_ID() coroutine.yield(true) end end\n");
}

// One session of a fixture, built as run_campaign builds it. `launch`: the new-game start (the Underworld fleet moves
// to B); a session that is going to load a save skips it (the save holds the galaxy).
struct Session {
    std::unique_ptr<jobs::JobSystem> js;
    std::unique_ptr<SimHost> host;
    galactic::GalacticSim* gs = nullptr;
    std::unique_ptr<CampaignBattles> battles;
    std::vector<ai::tactical::TacticalBudgetCategory> budget = std::vector<ai::tactical::TacticalBudgetCategory>(1);
    bool land = false, invaded = false;
    uint64_t ability_frame = 0, reward_frame = 0, hangar_kill_frame = 0, garrison_frame = 0, skirmish_buy_frame = 0;
    float bombard_delay = 0.0f;
    bool ability_sent = false;  // #146: the fixture's POWER_TO_WEAPONS order was given (a loaded session carries it over)
    bool reward_sent = false;   // #418: the BOMBARD_DELAY reward was given (likewise)
    bool hangar_killed = false; // #419: the carrier's launched units were killed (likewise)
    bool garrison_sent = false; // #419: the garrison orders were given (likewise)
    bool skirmish_bought = false; // #420: the skirmish purchase was ordered (likewise)
    uint64_t flagship_kill_frame = 0;
    bool flagship_killed = false;  // #758: the lead was killed (likewise)
    objects::TypeIndex tie_type = objects::kNone;  // #419: S10_TIE (the hangar fixture's data)
    objects::TypeIndex base_type = objects::kNone, tech_type = objects::kNone;  // #420: S10_Star_Base_1, S10_Tech_Upgrade
    size_t crc_seen = 0;  // records of crc_log() already collected

    Session(const Data& d, const Fixture& f, uint32_t workers, bool launch)
        : land(f.land), ability_frame(f.ability_frame), reward_frame(f.reward_frame), hangar_kill_frame(f.hangar_kill_frame),
          garrison_frame(f.garrison_frame), skirmish_buy_frame(f.skirmish_buy_frame), bombard_delay(f.bombard_delay),
          flagship_kill_frame(f.flagship_kill_frame) {
        invaded = f.map_battle;  // #949: no invasion order (the battle is started on its map)
        js = std::make_unique<jobs::JobSystem>(jobs::JobSystemConfig{static_cast<int32_t>(workers)});
        SimConfig cfg;
        cfg.seed = 2026;
        cfg.players = 4;
        cfg.story_crc = f.story;  // #420: the story session's state in the checkpoint records
        cfg.object_scripts = f.object_script;  // #947
        host = std::make_unique<SimHost>(d.types, *js, cfg);
        if (f.object_script) host->set_object_script_files(d.files.get());  // #947: before the galactic mode is pushed
        galactic::GalacticSetup setup = make_setup(d, f.land);
        if (f.records) setup.forces.push_back({0, 1, type_of(d, "S10_Barracks")});  // map3: battle base level 1
        if (f.skirmish_buy_frame > 0) {  // #420
            base_type = static_cast<objects::TypeIndex>(type_of(d, "S10_Star_Base_1"));
            tech_type = static_cast<objects::TypeIndex>(type_of(d, "S10_Tech_Upgrade"));
        }
        if (f.hangar_kill_frame > 0) {  // #419: the fighter carrier
            setup.forces.push_back({0, 1, type_of(d, "S10_Carrier")});
            tie_type = static_cast<objects::TypeIndex>(type_of(d, "S10_TIE"));
        }
        gs = host->start_galactic(d.rules, setup);
        CHECK(gs != nullptr);
        if (!gs) return;
        gs->set_emit_events(true);
        if (f.story) {  // #420: both sessions start the story (a load then replaces its state)
            StoryStart st;
            st.files = g_story_files.get();
            st.plot_sets = {{0, f.tactical_plot ? "Story_Plots_TP.xml" : "Story_Plots_SC.xml"}};  // #946: or the tactical plot's
            CHECK(host->start_story(st));
        }
        CampaignBattleOptions opt;
        opt.conflict.human_choice = galactic::BattleChoice::Fight;
        opt.battle.max_frames = 6000;
        opt.battle.retreat_ratio = f.retreat_ratio;
        opt.battle.fog = true;
        if (f.weather) opt.weather = g_weather;           // #420
        opt.battle.skirmish = f.skirmish_buy_frame > 0 || f.map_battle;  // #420, #949
        opt.battle.skirmish_map = f.map_battle;                           // #949
        opt.conflict.attach_to_flagship = f.flagship_kill_frame > 0;  // #758
        if (f.tactical_ai) opt.tactical_ai = f.tactical_ai == 2 ? g_tactical_ai_lane : g_tactical_ai;  // #948
        battles_budget_hook(opt, budget, *gs);
        const bool records = f.records, bunker = f.garrison_frame > 0, weather = f.weather;
        battles = std::make_unique<CampaignBattles>(*host, d.crules, *d.catalog,
                                                    [records, bunker, weather](const std::string& name, terrain::MapData& m) {
                                                        if (name == "S10_Space_B") m = space_map();
                                                        else if (name == "S10_Land_B")
                                                            m = records ? records_map() : bunker ? garrison_map() : weather ? weather_map() : land_map();
                                                        else return false;
                                                        return true;
                                                    },
                                                    opt);
        CHECK(battles->attach(nullptr));
        if (!launch) return;  // the save holds the galaxy (the caller carries `invaded` over)
        if (f.map_battle) {  // #949: the skirmish starts on S10_Land_B with each side's surface units (no galactic hop)
            galactic::BattleRequest r;
            r.info.kind = galactic::ConflictKind::Land;
            r.info.planet = 1;
            r.info.defender = 0;
            r.info.attacker = 1;
            r.info.map = r.map = "S10_Land_B";
            for (int32_t p = 0; p < 2; ++p) {
                galactic::BattleForces bf;
                bf.player = p;
                for (const objects::ObjectHandle h : gs->planets()[static_cast<size_t>(p == 0 ? 1 : 2)].surface)
                    if (gs->store().alive(h) && gs->store().owner(h) == p) bf.start.push_back(h);
                r.forces.push_back(std::move(bf));
            }
            CHECK(battles->start_map_battle(std::move(r)));
            return;
        }
        if (f.skirmish_buy_frame > 0) gs->add_credits(0, 1000.0f, false);  // #420: the purchase's credits
        if (f.land) {
            std::vector<objects::ObjectHandle> up;
            for (objects::ObjectHandle h : gs->planets()[2].surface)
                if (gs->store().owner(h) == 1) up.push_back(h);
            CHECK(gs->launch_units(1, 2, up) == commands::RejectReason::None);
        }
        if (f.flagship_kill_frame > 0) CHECK(gs->store().alive(board_flagship_hero(d, *gs, 1, 2)));  // #758
        const std::vector<uint32_t> uf = gs->fleets_at(2, 1);
        CHECK(!uf.empty());
        if (!uf.empty()) CHECK(gs->move_fleet(1, uf[0], 1) == commands::RejectReason::None);
    }

    void tick() {
        host->tick_once();
        if (land && !invaded && host->modes().depth() == 1) {
            const std::vector<uint32_t> f = gs->fleets_at(1, 1);
            if (!f.empty() && !gs->fleets()[f[0]].moving) {
                CHECK(gs->invade(1, 1, {}) == commands::RejectReason::None);
                invaded = true;
            }
        }
        if (ability_frame > 0 && !ability_sent)
            if (TacticalBattle* b = battle(); b && b->frame() >= ability_frame) {
                // #146: SetUnitAbilityMode on for each player's ships that have the ability (one order per owner, ascending id)
                const objects::ObjectStore& st = host->tactical()->primary();
                std::map<int32_t, std::vector<uint32_t>> by_owner;
                for (const objects::ObjectHandle h : st.all_objects())
                    if (st.alive(h) && st.owner(h) >= 0 && TacticalBattleTestAccess::abilities(*b).has_ability(st.id(h), kPowerToWeapons))
                        by_owner[st.owner(h)].push_back(static_cast<uint32_t>(st.id(h)));
                for (auto& [owner, ids] : by_owner) {
                    std::sort(ids.begin(), ids.end());
                    commands::EventData ev(commands::EventType::SetUnitAbilityMode);
                    ev.set("ability", kPowerToWeapons).set("on", 1).set_ids("units", ids);
                    CHECK(host->execute_direct(static_cast<uint8_t>(owner), commands::CommandSource::Player, ev) == commands::RejectReason::None);
                }
                CHECK(!by_owner.empty());
                ability_sent = true;
            }
        if (reward_frame > 0 && !reward_sent)
            if (TacticalBattle* b = battle(); b && b->frame() >= reward_frame) {
                b->reward_bombard_delay(bombard_delay);  // #418: as the STY1 t06 BOMBARD_DELAY reward sets it
                reward_sent = true;
            }
        if (hangar_kill_frame > 0 && !hangar_killed)
            if (TacticalBattle* b = battle(); b && b->frame() >= hangar_kill_frame && b->hangars()) {
                // #419: the launched squadron's fighters die (ascending id; the counted unit is the squadron's TEAM container,
                // which goes with its members), so the bay waits to launch again. Every S10_TIE here is a carrier launch.
                const objects::ObjectStore& st = host->tactical()->primary();
                std::vector<objects::ObjectId> fighters;
                for (const objects::ObjectHandle h : st.all_objects())
                    if (st.alive(h) && st.type(h) == tie_type) fighters.push_back(st.id(h));
                std::sort(fighters.begin(), fighters.end());
                CHECK(!fighters.empty());
                for (const objects::ObjectId id : fighters) CHECK(b->script_damage(*host->tactical(), id, 1.0e9f, false));
                hangar_killed = true;
            }
        if (garrison_frame > 0 && !garrison_sent)
            if (TacticalBattle* b = battle(); b && b->frame() >= garrison_frame) {
                // #419: every GARRISON_UNIT of the defender (player 0, ascending id) is ordered into its bunker
                const objects::ObjectStore& st = host->tactical()->primary();
                objects::ObjectId holder = objects::kNoObjectId;
                std::vector<objects::ObjectId> units;
                for (const objects::ObjectHandle h : st.all_objects()) {
                    if (!st.alive(h) || st.owner(h) != 0) continue;
                    if (b->garrison().is_holder(st.id(h))) holder = st.id(h);
                    else if (b->garrison().is_unit(st.id(h))) units.push_back(st.id(h));
                }
                std::sort(units.begin(), units.end());
                CHECK(holder != objects::kNoObjectId && !units.empty());
                for (const objects::ObjectId u : units) {
                    commands::EventData ev(commands::EventType::Garrison);
                    ev.set("unit", static_cast<uint32_t>(u)).set("garrison", static_cast<uint32_t>(holder));
                    (void)host->execute_direct(0, commands::CommandSource::Player, ev);  // a full bunker refuses the rest
                }
                garrison_sent = true;
            }
        if (flagship_kill_frame > 0 && !flagship_killed)
            if (TacticalBattle* b = battle(); b && b->frame() >= flagship_kill_frame) {
                // #758: the Underworld lead dies (Die), so the battle is saved with its hero inside and released
                CHECK(b->contained().size() == 1);
                const objects::ObjectId lead = b->contained().empty() ? objects::kNoObjectId : b->contained_host(0);
                CHECK(lead != objects::kNoObjectId);
                if (lead != objects::kNoObjectId) TacticalBattleTestAccess::kill(*b, *host->tactical(), lead);
                flagship_killed = true;
            }
        if (skirmish_buy_frame > 0 && !skirmish_bought)
            if (TacticalBattle* b = battle(); b && b->frame() >= skirmish_buy_frame) {
                // #420: the Empire buys S10_Tech_Upgrade (Tactical_Build_Increments_Tech_Level, 2 s) at its star base
                const objects::ObjectStore& st = host->tactical()->primary();
                objects::ObjectId station = objects::kNoObjectId;
                for (const objects::ObjectHandle h : st.owned_by(0))
                    if (st.alive(h) && st.type(h) == base_type) station = st.id(h);
                CHECK(station != objects::kNoObjectId);
                commands::EventData ev(commands::EventType::Production);
                ev.set("type_index", static_cast<uint32_t>(tech_type)).set("location", static_cast<uint32_t>(station));
                CHECK(host->execute_direct(0, commands::CommandSource::Player, ev) == commands::RejectReason::None);
                skirmish_bought = true;
            }
    }

    TacticalBattle* battle() const {
        TacticalBattle* b = battles ? battles->battle() : nullptr;
        return b && host->tactical() && b->frame() >= 1 ? b : nullptr;
    }
};

// A checkpoint record with its system names (a fresh session may register them in another order).
struct Checkpoint {
    uint64_t tick = 0, combined = 0;
    uint32_t parity = 0;
    std::map<std::string, uint64_t> systems;
    friend bool operator==(const Checkpoint&, const Checkpoint&) = default;
};

void collect(Session& s, std::vector<Checkpoint>& out) {
    const CrcLog& log = s.host->crc_log();
    for (; s.crc_seen < log.records.size(); ++s.crc_seen) {
        const CrcRecord& r = log.records[s.crc_seen];
        if (r.tick % kCheckpoint != 0) continue;
        Checkpoint c;
        c.tick = r.tick;
        c.combined = r.combined;
        c.parity = r.parity;
        for (size_t i = 0; i < r.systems.size() && i < log.systems.size(); ++i) c.systems[log.systems[i]] = r.systems[i];
        out.push_back(std::move(c));
    }
}

// What the battle's Lua finders answer per object: Find_Hint / Get_Hint / Find_All_Objects_With_Hint read
// TacticalBattle::map_hint through lua::ObjectBridge::map_hint; the marker name is the placement's 0x46E record; the
// pad level is the map pad's base level (AI_GALACTIC_TOKENS 9.4, the persistence record's level).
std::vector<std::string> lookup_answers(const TacticalBattle& b, const TacticalMode& tm) {
    std::vector<std::string> out;
    const objects::ObjectStore& st = tm.primary();
    for (const objects::ObjectHandle h : st.all_objects()) {
        if (!st.exists(h)) continue;
        const objects::ObjectId id = st.id(h);
        const std::string_view hint = b.map_hint(id), marker = b.map_marker_name(id);
        const int32_t level = b.pad_base_level(id);
        if (hint.empty() && marker.empty() && level == 0) continue;
        out.push_back(std::to_string(id) + " hint '" + std::string(hint) + "' marker '" + std::string(marker) + "' pad " +
                      std::to_string(level));
    }
    std::sort(out.begin(), out.end());
    return out;
}

// #146: every object's POWER_TO_WEAPONS state at a checkpoint ("id active ready"), and whether any is active / recharging
// (neither active nor ready: this space map has no nebula, ion stun or force lockout).
struct AbilityReadout {
    std::vector<std::string> lines;
    bool any_active = false, any_recharging = false;
};
AbilityReadout ability_readout(TacticalBattle& b, const TacticalMode& tm) {
    AbilityReadout out;
    const tactical::abilities::AbilitySystem& ab = TacticalBattleTestAccess::abilities(b);
    const objects::ObjectStore& st = tm.primary();
    for (const objects::ObjectHandle h : st.all_objects()) {
        if (!st.alive(h)) continue;
        const objects::ObjectId id = st.id(h);
        if (!ab.has_ability(id, kPowerToWeapons)) continue;
        const bool active = ab.is_active(id, kPowerToWeapons), ready = ab.is_ready(id, kPowerToWeapons, b.frame());
        out.any_active = out.any_active || active;
        out.any_recharging = out.any_recharging || (!active && !ready);
        out.lines.push_back(std::to_string(id) + (active ? " active" : " -") + (ready ? " ready" : " -"));
    }
    std::sort(out.lines.begin(), out.lines.end());
    return out;
}

// #419: every carrier's hangar state ("id state s entries n [type live remaining]... next f"); `live` / `wait`: some entry
// has a launched unit alive / has fewer live than its start count with launches left (the bay waits to launch again).
std::vector<std::string> hangar_readout(const TacticalBattle& b, const TacticalMode& tm, bool& live, bool& wait) {
    std::vector<std::string> out;
    const tactical::hangar::HangarSystem* hs = b.hangars();
    if (!hs) return out;
    const objects::ObjectStore& st = tm.primary();
    for (const objects::ObjectHandle h : st.all_objects()) {
        if (!st.exists(h) || !hs->has_carrier(st.id(h))) continue;
        const objects::ObjectId id = st.id(h);
        std::string line = std::to_string(id) + " state " + std::to_string(hs->state(id)) + " entries " + std::to_string(hs->entry_count(id));
        for (uint32_t e = 0; e < hs->entry_count(id); ++e) {
            const int32_t n = hs->live(id, e), rem = hs->remaining(id, e);
            line += " [" + std::to_string(hs->entry_type(id, e)) + " " + std::to_string(n) + " " + std::to_string(rem) + "]";
            live = live || n > 0;
            wait = wait || (n < hs->max_alive(id, e) && rem != 0);
        }
        line += " next " + std::to_string(hs->next_spawn_frame(id));
        out.push_back(std::move(line));
    }
    std::sort(out.begin(), out.end());
    return out;
}

// #419: every garrison holder's state ("id walking-in n: occupant ids in entry order"); `occupied`: some holder has one.
std::vector<std::string> garrison_readout(const TacticalBattle& b, const TacticalMode& tm, bool& occupied) {
    std::vector<std::string> out;
    const tactical::garrison::GarrisonSystem& g = b.garrison();
    const objects::ObjectStore& st = tm.primary();
    for (const objects::ObjectHandle h : st.all_objects()) {
        if (!st.exists(h) || !g.is_holder(st.id(h))) continue;
        const objects::ObjectId id = st.id(h);
        std::string line = std::to_string(id) + " walking-in " + std::to_string(g.reserved(id)) + ":";
        for (const tactical::garrison::ObjectId o : g.occupants(id)) line += " " + std::to_string(o);
        occupied = occupied || !g.occupants(id).empty();
        out.push_back(std::move(line));
    }
    std::sort(out.begin(), out.end());
    return out;
}

// #915: every live combat unit's squadron share group ("id group"); `squads`: how many are in a squadron (a group set).
std::vector<std::string> share_groups(const TacticalBattle& b, const TacticalMode& tm, uint32_t& squads) {
    std::vector<std::string> out;
    const tactical::combat::CombatSystem& c = b.combat();
    const objects::ObjectStore& st = tm.primary();
    for (const objects::ObjectHandle h : st.all_objects()) {
        if (!st.alive(h) || !c.has_unit(st.id(h))) continue;
        const objects::ObjectId id = st.id(h);
        const auto g = c.share_group(id);
        squads += g != tactical::combat::kNoObject ? 1u : 0u;
        out.push_back(std::to_string(id) + " " + std::to_string(g));
    }
    std::sort(out.begin(), out.end());
    return out;
}

// #943: the known differences of a re-save before any tick (each filed as a sub-issue of #909): printed, not failed.
const std::vector<save_compare::KnownDifference> kKnownResave = {};
// #944: the known differences of a loaded run's later save from the continuous run's (likewise filed and printed).
const std::vector<save_compare::KnownDifference> kKnownDelayed = {};

// The chunk differences of a fixture's save comparisons: per chunk, how many comparisons it differed in and the first.
struct SaveDiffs {
    uint32_t compared = 0;
    struct Chunk {
        uint32_t count = 0;
        uint64_t first_tick = 0;
        save_compare::ChunkDifference first;
    };
    std::map<std::string, Chunk> chunks;

    void add(uint64_t tick, const SaveFile& want, const SaveFile& got) {
        ++compared;
        for (save_compare::ChunkDifference& c : save_compare::compare_saves(want, got)) note(tick, std::move(c));
    }
    void note(uint64_t tick, save_compare::ChunkDifference c) {
        Chunk& k = chunks[c.chunk];
        if (k.count++ == 0) {
            k.first_tick = tick;
            k.first = std::move(c);
        }
    }
    // Prints every differing chunk (fixture, first tick, chunk, first differing byte); the unknown ones fail.
    void report(const char* fixture, const char* what, std::span<const save_compare::KnownDifference> known) const {
        std::printf("  %s: %s: %u compared, %zu chunk(s) differ\n", fixture, what, compared, chunks.size());
        for (const auto& [name, k] : chunks) {
            const int issue = save_compare::known_issue(known, fixture, name);
            const std::string tag = issue ? " - known difference #" + std::to_string(issue) : std::string();
            std::printf("    %s: tick %" PRIu64 ": %s (%u of %u)%s\n", fixture, k.first_tick, k.first.text().c_str(), k.count, compared,
                        tag.c_str());
            if (!issue) CHECK(false);
        }
    }
};

// #947: every live object script of the battle's store ("os id threads [id function started killed]... next n pumps p ticks
// t id i errors e"); `running`: some script has main and Ticker started, not killed, has pumped and stamped its id.
std::vector<std::string> object_script_readout(const SimHost& host, const TacticalMode& tm, bool& running) {
    std::vector<std::string> out;
    const ObjectScriptHost* os = host.object_scripts();
    if (!os) return out;
    const objects::ObjectStore& st = tm.primary();
    for (const objects::ObjectHandle h : st.all_objects()) {
        if (!st.exists(h)) continue;
        const lua::LuaVm* cvm = os->vm_of(st, h);
        if (!cvm) continue;
        lua::LuaVm* vm = const_cast<lua::LuaVm*>(cvm);  // get_number is a raw global lookup (no metamethods, no change)
        std::string line = "os " + std::to_string(st.id(h)) + " threads";
        bool main_up = false, ticker_up = false;
        for (const lua::LuaVm::ThreadInfo& t : vm->thread_list()) {
            line += " [" + std::to_string(t.id) + " " + t.function + (t.started ? " started" : "") + (t.killed ? " killed" : "") + "]";
            main_up = main_up || (t.function == "main" && t.started && !t.killed);
            ticker_up = ticker_up || (t.function == "Ticker" && t.started && !t.killed);
        }
        double pumps = -1.0, ticks = -1.0, id = -2.0;
        (void)vm->get_number("pumps", pumps);
        (void)vm->get_number("ticks", ticks);
        (void)vm->get_number("last_id", id);
        line += " next " + std::to_string(vm->next_thread_id()) + " pumps " + std::to_string(static_cast<int64_t>(pumps)) + " ticks " +
                std::to_string(static_cast<int64_t>(ticks)) + " id " + std::to_string(static_cast<int64_t>(id)) + " errors " +
                std::to_string(vm->errors().size());
        running = running || (main_up && ticker_up && pumps > 0.0 && ticks > 0.0 && id == static_cast<double>(st.id(h)));
        out.push_back(std::move(line));
    }
    std::sort(out.begin(), out.end());
    return out;
}

// #952: every movement unit's pair gate ("gate id host hidden") and the combat's hero clash pairs ("clash a b"), in order;
// `gated`: how many gates name a garrison host.
std::vector<std::string> gates_and_clashes(const TacticalBattle& b, const TacticalMode& tm, uint32_t& gated) {
    std::vector<std::string> out;
    const objects::ObjectStore& st = tm.primary();
    for (const objects::ObjectHandle h : st.all_objects()) {
        tactical::movement::ObjectId host = -1;
        bool hidden = false;
        if (!st.exists(h) || !b.movement().pair_gate(st.id(h), host, hidden)) continue;
        gated += host != -1 ? 1u : 0u;
        out.push_back("gate " + std::to_string(st.id(h)) + " " + std::to_string(host) + (hidden ? " hidden" : ""));
    }
    std::sort(out.begin(), out.end());
    for (const auto& [x, y] : b.combat().hero_clashes()) out.push_back("clash " + std::to_string(x) + " " + std::to_string(y));
    return out;
}

struct RunResult {
    std::vector<Checkpoint> checkpoints;
    SaveDiffs resave;  // #943: each loaded session's save before any tick against the file it was loaded from
    std::map<uint64_t, SaveFile> saves;  // #944: the continuous run's save at each checkpoint (where saving is allowed)
    SaveDiffs delayed;                   // #944: a loaded run's later saves against the continuous run's
    uint64_t first_load_tick = 0;        // the tick of the run's first load (0: none yet)
    std::map<uint64_t, std::vector<std::string>> answers;  // checkpoint tick -> lookup answers (the reloaded run: after the load)
    std::map<uint64_t, std::vector<std::string>> abilities;  // #146: checkpoint tick -> POWER_TO_WEAPONS states (likewise)
    std::map<uint64_t, float> bombard_delays;                 // #418: checkpoint tick -> the BOMBARD_DELAY override (likewise)
    std::map<uint64_t, std::vector<std::string>> hangar;      // #419: checkpoint tick -> every carrier's hangar state (likewise)
    std::map<uint64_t, std::vector<std::string>> garrisons;   // #419: checkpoint tick -> every holder's occupants (likewise)
    bool garrisoned_seen = false;                             // #419: some holder had an occupant
    std::map<uint64_t, std::string> weather;                  // #420: checkpoint tick -> the weather state (likewise)
    std::map<uint64_t, std::string> skirmish;                 // #420: checkpoint tick -> tech levels and queues (likewise)
    std::map<uint64_t, std::vector<std::string>> story;       // #420: checkpoint tick -> the plot's event states (every checkpoint)
    bool story_clock_seen = false, story_battle_seen = false; // #420: the clock event fired / a battle counter counted
    bool tac_thread_seen = false, tac_clock_seen = false, tac_flag_seen = false;  // #946: main running / Tac_Clock / Tac_Flag fired
    std::map<uint64_t, std::vector<std::string>> object_scripts;  // #947: checkpoint tick -> the battle's object scripts (likewise)
    bool object_script_running_seen = false;                      // #947: both threads running, pumped, the id stamped
    uint32_t object_script_loads = 0;  // #947: battle loads of a save with the "object_scripts" chunk, a script live after
    uint32_t ai_saves = 0, ai_battle_loads = 0;  // #948: battle saves with the "battle.ai" chunk / battle loads with an AI after
    size_t ai_decisions = 0;                      // #948: the AI's decision log at the continuous run's checkpoints (max)
    bool rain_seen = false, tech_seen = false;                // #420: rain at a checkpoint / the bought tech level
    bool ability_active_seen = false, ability_recharge_seen = false, bombard_delay_seen = false;
    bool hangar_live_seen = false, hangar_wait_seen = false;  // #419: a launched unit alive / a launch pending
    uint32_t loads_inside = 0, loads_released = 0;  // #758: battle loads with the flagship record inside / released
    uint32_t battle_checkpoints = 0, reloads = 0, battle_reloads = 0, refused = 0;
    uint32_t ledger_checks = 0;
    uint32_t share_mismatches = 0, share_squads_seen = 0;  // #915: loads whose share groups differ from the saving run's
    uint32_t gate_mismatches = 0, gated_seen = 0;  // #952: loads whose pair gates / hero clash pairs differ (and gates with a host)
    uint64_t load_script_runs = 0;  // #954: story Lua runs during the run's loads (the probe: none)
    bool ledger_ok = true, load_ok = true;
    uint64_t last_tick = 0;

    // #420: the story plot's event states ("plot event fired armed fires count"), at every checkpoint (galactic too)
    void record_story(uint64_t tick, const SimHost& host) {
        const StorySession* s = host.story();
        if (!s || s->plot_set_count() == 0) return;
        std::vector<std::string> lines;
        const lua::StoryModel& m = s->model(0);
        for (uint32_t i = 0; i < m.plot_count(); ++i) {
            const lua::StoryPlot& p = m.plot(i);
            for (size_t e = 0; e < p.events.size() && e < p.state.size(); ++e) {
                const lua::StoryEventState& st = p.state[e];
                lines.push_back(p.name + " " + p.events[e].name + " " + (st.fired ? "fired" : "-") + " " + (st.armed ? "armed" : "-") + " " +
                                std::to_string(st.fire_count) + " " + std::to_string(st.count));
                if (st.fired && p.events[e].name == "Clock") story_clock_seen = true;
                if (st.count > 0 || (st.fired && p.events[e].name != "Clock" && p.events[e].name != "Go_Space")) story_battle_seen = true;
            }
        }
        if (const lua::StoryModel* t = s->tactical_model()) record_tactical(*t, lines);  // #946
        story[tick] = std::move(lines);
    }

    // #946: the tactical plot set's event states, its flag and every plot script's threads and service count
    void record_tactical(const lua::StoryModel& m, std::vector<std::string>& lines) {
        for (uint32_t i = 0; i < m.plot_count(); ++i) {
            const lua::StoryPlot& p = m.plot(i);
            for (size_t e = 0; e < p.events.size() && e < p.state.size(); ++e) {
                const lua::StoryEventState& st = p.state[e];
                lines.push_back("tac " + p.name + " " + p.events[e].name + " " + (st.fired ? "fired" : "-") + " " + (st.armed ? "armed" : "-") +
                                " " + std::to_string(st.fire_count) + " " + std::to_string(st.count));
                if (st.fired && p.events[e].name == "Tac_Clock") tac_clock_seen = true;
                if (st.fired && p.events[e].name == "Tac_Flag") tac_flag_seen = true;
            }
            lua::LuaVm* vm = m.script_vm(i);
            if (!vm) continue;
            std::string line = "tac vm " + p.name + " threads";
            bool main_running = false;
            for (const lua::LuaVm::ThreadInfo& t : vm->thread_list()) {
                line += " [" + std::to_string(t.id) + " " + t.function + (t.started ? " started" : "") + (t.killed ? " killed" : "") + "]";
                main_running = main_running || (t.function == "main" && t.started && !t.killed);
            }
            double services = -1.0;
            (void)vm->get_number("services", services);
            line += " next " + std::to_string(vm->next_thread_id()) + " services " + std::to_string(static_cast<int64_t>(services)) +
                    " errors " + std::to_string(vm->errors().size());
            lines.push_back(std::move(line));
            tac_thread_seen = tac_thread_seen || (main_running && services > 0.0);
        }
        lines.push_back("tac flag TAC_FLAG " + std::to_string(m.flag("TAC_FLAG")));
    }

    // the lookup answers and ability readout of a battle at checkpoint `tick`
    void record(uint64_t tick, TacticalBattle& b, const TacticalMode& tm, const SimHost& host) {
        answers[tick] = lookup_answers(b, tm);
        object_scripts[tick] = object_script_readout(host, tm, object_script_running_seen);  // #947
        AbilityReadout a = ability_readout(b, tm);
        ability_active_seen = ability_active_seen || a.any_active;
        ability_recharge_seen = ability_recharge_seen || a.any_recharging;
        abilities[tick] = std::move(a.lines);
        const float bd = TacticalBattleTestAccess::bombard_delay_override(b);
        bombard_delays[tick] = bd;
        bombard_delay_seen = bombard_delay_seen || bd > 0.0f;
        hangar[tick] = hangar_readout(b, tm, hangar_live_seen, hangar_wait_seen);
        garrisons[tick] = garrison_readout(b, tm, garrisoned_seen);
        {  // #420: the weather state, the floats bit-exact
            const tactical::combat::WeatherSystem& w = b.weather();
            const float in = w.intensity();
            const auto bits = std::bit_cast<uint32_t>(in);
            weather[tick] = std::to_string(w.active() ? 1 : 0) + " type " + std::to_string(static_cast<int>(w.type())) + " intensity " +
                            std::to_string(bits) + " phase " + std::to_string(w.phase_index()) + (w.transitioning() ? " easing" : "");
            rain_seen = rain_seen || (w.type() == tactical::combat::WeatherType::Rain && in > 0.0f);
        }
        {  // #420: every player's battle tech level and production queue
            std::string line;
            for (int32_t p = 0; p < 3; ++p) {  // the test galaxy's three players (make_setup: Empire, Underworld, Neutral)
                line += "p" + std::to_string(p) + " tech " + std::to_string(b.battle_tech_level(p));
                if (b.production())
                    for (const tactical::hangar::BuildOrder& o : b.production()->queue(p))
                        line += " [" + std::to_string(o.id) + " " + std::to_string(o.type) + " " + std::to_string(o.builder) + "]";
                line += "; ";
            }
            skirmish[tick] = line;
            tech_seen = tech_seen || b.hangar_rules().tech_bonus(0) > 0;  // the upgrade's +1 (no other source here)
        }
    }
};

void check_ledger(const TacticalBattle& b, RunResult& r, const char* fixture) {
    std::string err;
    ++r.ledger_checks;
    if (!b.check_save_ledger(&err)) {
        if (r.ledger_ok) std::printf("  %s: save ledger: %s\n", fixture, err.c_str());
        r.ledger_ok = false;
    }
}

// #942: `out` is `save` after a trip through its bytes (encode, then decode), the copy every load in this test reads.
// `what` names the fixture and tick a decode failure is reported with.
bool through_bytes(const SaveFile& save, SaveFile& out, const std::string& what) {
    std::string err;
    const std::vector<uint8_t> bytes = save.encode();
    if (SaveFile::decode(bytes, out, &err)) return true;
    std::printf("  %s: the save's %zu bytes do not decode: %s\n", what.c_str(), bytes.size(), err.c_str());
    return false;
}

// #944: a loaded run's save at `tick` (`got`; null: refused, `why`) against the continuous run's save there.
void compare_delayed(RunResult& r, uint64_t tick, const SaveFile* got, const std::string& why, const RunResult& reference) {
    const auto it = reference.saves.find(tick);
    if (got && it != reference.saves.end()) r.delayed.add(tick, it->second, *got);
    else if (got || it != reference.saves.end()) {
        ++r.delayed.compared;
        r.delayed.note(tick, {"(save)", got ? "allowed, refused in the continuous run" : "refused (" + why + "), allowed in the continuous run"});
    }
}

// The runs of a fixture: continuous (ticked straight through, saved at every checkpoint), reloaded (saved and loaded into
// a fresh session at every checkpoint) and #944 loaded once (at its first battle checkpoint, then saved at every later one).
// #948: NoSave, the continuous run without its checkpoint saves (does saving move the CRC?).
enum class Mode { Continuous, Reload, LoadOnce, NoSave };

// `reference`: the continuous run, whose saves a loaded run's saves are compared with (#944).
RunResult run(const Data& d, const Fixture& f, uint32_t workers, Mode mode, const RunResult* reference = nullptr) {
    RunResult r;
    auto s = std::make_unique<Session>(d, f, workers, true);
    if (!s->gs) return r;
    const bool continuous = mode == Mode::Continuous;
    for (uint64_t t = 0; t < f.ticks; ++t) {
        s->tick();
        collect(*s, r.checkpoints);
        const uint64_t tick = s->host->frame();
        r.last_tick = tick;
        if (tick % kCheckpoint != 0) continue;
        if (continuous) r.record_story(tick, *s->host);  // #420
        TacticalBattle* b = s->battle();
        if (b) {
            ++r.battle_checkpoints;
            check_ledger(*b, r, f.name);
            if (continuous) r.record(tick, *b, *s->host->tactical(), *s->host);
        }
        if (mode == Mode::NoSave) continue;  // #948
        std::string why;
        const bool allowed = s->host->save_allowed(&why);
        SaveFile save;
        if (allowed && !s->host->save(save, &why)) {
            std::printf("  %s: save at tick %" PRIu64 " failed: %s\n", f.name, tick, why.c_str());
            r.load_ok = false;
            break;
        }
        if (allowed && b && save.find("battle.ai")) ++r.ai_saves;  // #948
        if (continuous) {  // #944: the reference saves (saving changes nothing: the checkpoint records stay the golden's)
            // #948: the AI's goal decisions so far (read after the save, whose "battle.ai" write synced the lane)
            if (const BattleAi* ai = allowed && b ? s->battles->tactical_ai() : nullptr)
                r.ai_decisions = std::max(r.ai_decisions, ai->world().decision_log().size());
            if (allowed) r.saves.emplace(tick, std::move(save));
            continue;
        }
        if (r.first_load_tick > 0 && reference) compare_delayed(r, tick, allowed ? &save : nullptr, why, *reference);  // #944
        if (!allowed) {
            ++r.refused;
            continue;
        }
        if (mode == Mode::LoadOnce && (r.first_load_tick > 0 || !b)) continue;  // #944: one load, at the first battle checkpoint
        std::vector<std::string> share_want;  // #915: the saving run's share groups (the loaded battle has them before a tick)
        uint32_t squads = 0;
        if (b) share_want = share_groups(*b, *s->host->tactical(), squads);
        uint32_t gated = 0;  // #952
        const std::vector<std::string> gates_want = b ? gates_and_clashes(*b, *s->host->tactical(), gated) : std::vector<std::string>{};
        SaveFile copy;
        if (!through_bytes(save, copy, std::string(f.name) + " at tick " + std::to_string(tick))) {
            r.load_ok = false;
            break;
        }
        auto fresh = std::make_unique<Session>(d, f, workers, false);
        if (!fresh->gs) break;
        fresh->invaded = s->invaded;  // the test's own invasion order, given once (the save holds its effect)
        fresh->ability_sent = s->ability_sent;  // #146: likewise the ability order
        fresh->reward_sent = s->reward_sent;    // #418: and the reward
        fresh->hangar_killed = s->hangar_killed;  // #419: and the kill
        fresh->garrison_sent = s->garrison_sent;  // #419: and the garrison orders
        fresh->skirmish_bought = s->skirmish_bought;  // #420: and the purchase
        fresh->flagship_killed = s->flagship_killed;  // #758: and the lead's death
        LoadReport rep;
        const StorySession* story = fresh->host->story();
        const uint64_t runs_before = story ? story->script_runs() : 0;  // #954
        if (!fresh->host->load(copy, &why, &rep)) {
            std::printf("  %s: load at tick %" PRIu64 " failed: %s\n", f.name, tick, rep.text().c_str());
            r.load_ok = false;
            break;
        }
        if (story) r.load_script_runs += story->script_runs() - runs_before;
        CHECK(fresh->host->frame() == tick);
        {  // #943: the loaded session saved before any tick is the file it was loaded from
            SaveFile again;
            std::string refused;
            if (fresh->host->save(again, &refused)) r.resave.add(tick, copy, again);
            else {
                ++r.resave.compared;
                r.resave.note(tick, {"(save)", "refused: " + refused});
            }
        }
        ++r.reloads;
        if (r.first_load_tick == 0) r.first_load_tick = tick;
        s = std::move(fresh);
        r.record_story(tick, *s->host);  // #420: the loaded story state
        if (TacticalBattle* lb = s->battle()) {
            ++r.battle_reloads;
            for (const TacticalBattle::ContainedUnit& c : lb->contained()) {  // #758
                r.loads_inside += c.state == TacticalBattle::ContainedState::Inside ? 1u : 0u;
                r.loads_released += c.state == TacticalBattle::ContainedState::Released ? 1u : 0u;
            }
            check_ledger(*lb, r, f.name);
            uint32_t got_squads = 0;
            const std::vector<std::string> share_got = share_groups(*lb, *s->host->tactical(), got_squads);
            r.share_squads_seen += got_squads;
            if (share_got != share_want) {
                if (r.share_mismatches == 0) {
                    std::printf("  %s: share groups differ after the load at tick %" PRIu64 " (%zu vs %zu):\n", f.name, tick,
                                share_want.size(), share_got.size());
                    for (size_t i = 0, shown = 0; i < std::max(share_want.size(), share_got.size()) && shown < 6; ++i) {
                        const char* w = i < share_want.size() ? share_want[i].c_str() : "-";
                        const char* g = i < share_got.size() ? share_got[i].c_str() : "-";
                        if (std::string_view(w) == g) continue;
                        std::printf("    want %-24s got %s\n", w, g);
                        ++shown;
                    }
                }
                ++r.share_mismatches;
            }
            // #952: the pair gates and hero clash pairs are the saving run's before a tick (the load's finalize step)
            if (gates_and_clashes(*lb, *s->host->tactical(), r.gated_seen) != gates_want && r.gate_mismatches++ == 0)
                std::printf("  %s: pair gates / hero clash pairs differ after the load at tick %" PRIu64 "\n", f.name, tick);
            if (s->battles->tactical_ai()) ++r.ai_battle_loads;  // #948
            const ObjectScriptHost* os = s->host->object_scripts();  // #947
            if (copy.find("object_scripts") && os && os->live(s->host->tactical()->primary()) > 0) ++r.object_script_loads;
            r.record(tick, *lb, *s->host->tactical(), *s->host);
        }
    }
    return r;
}

// The first difference of two checkpoint lists, by tick (the reloaded run has the loaded state's record twice).
std::string first_difference(const std::vector<Checkpoint>& want, const std::vector<Checkpoint>& got) {
    std::map<uint64_t, const Checkpoint*> by_tick;
    for (const Checkpoint& c : want) by_tick[c.tick] = &c;
    for (const Checkpoint& c : got) {
        const auto it = by_tick.find(c.tick);
        if (it == by_tick.end()) return "tick " + std::to_string(c.tick) + " is not a checkpoint of the continuous run";
        if (*it->second == c) continue;
        std::ostringstream o;
        o << "tick " << c.tick << ":";
        for (const auto& [name, v] : it->second->systems) {
            const auto g = c.systems.find(name);
            if (g == c.systems.end()) o << " " << name << " missing";
            else if (g->second != v) o << " " << name;
        }
        for (const auto& [name, v] : c.systems)
            if (!it->second->systems.count(name)) o << " " << name << " extra";
        if (it->second->parity != c.parity) o << " parity";
        return o.str();
    }
    std::map<uint64_t, bool> seen;
    for (const Checkpoint& c : got) seen[c.tick] = true;
    for (const Checkpoint& c : want)
        if (!seen.count(c.tick)) return "checkpoint " + std::to_string(c.tick) + " missing from the reloaded run";
    return {};
}

std::string checkpoints_text(const std::vector<Checkpoint>& cps) {
    std::ostringstream o;
    for (const Checkpoint& c : cps) {
        o << c.tick << " " << std::hex << c.combined << " " << c.parity;
        for (const auto& [name, v] : c.systems) o << " " << name << "=" << v;
        o << std::dec << "\n";
    }
    return o.str();
}

std::string test_fixture(const Data& d, const Fixture& f, uint32_t workers) {
    const RunResult a = run(d, f, workers, Mode::Continuous);
    const RunResult b = run(d, f, workers, Mode::Reload, &a);
    const RunResult c = run(d, f, workers, Mode::LoadOnce, &a);  // #944
    std::printf("  %s (%u workers): %zu checkpoints (%u in battle), %u reloads (%u in battle, %u refused), %u ledger checks\n", f.name,
                workers, a.checkpoints.size(), a.battle_checkpoints, b.reloads, b.battle_reloads, b.refused,
                a.ledger_checks + b.ledger_checks);
    CHECK(a.battle_checkpoints >= 4);   // the fixture's battle spans several checkpoints
    CHECK(b.battle_reloads >= 4);       // and was saved / rebuilt / loaded at them
    CHECK(a.ledger_ok && b.ledger_ok);  // state_io walks the ledger's SAVED members
    CHECK(b.load_ok);
    CHECK(a.last_tick == b.last_tick);
    if (f.flagship_kill_frame > 0) {  // #758: saved and loaded with the hero inside its lead and after its release
        std::printf("  %s: %u loads with the hero inside, %u after its release\n", f.name, b.loads_inside, b.loads_released);
        CHECK(b.loads_inside >= 1 && b.loads_released >= 1);
    }
    b.resave.report(f.name, "re-saved before a tick", kKnownResave);  // #943
    CHECK(b.resave.compared == b.reloads);
    // #944: a run loaded at t, saved at the next checkpoint, against the continuous run's save there; and one run loaded
    // once, at its first battle checkpoint, against it at every later checkpoint (its CRC records too)
    CHECK(a.load_ok && c.load_ok);
    b.delayed.report(f.name, "loaded at a checkpoint, saved at the next", kKnownDelayed);
    const std::string loaded_once = "loaded once at tick " + std::to_string(c.first_load_tick) + ", saved at every later checkpoint";
    c.delayed.report(f.name, loaded_once.c_str(), kKnownDelayed);
    c.resave.report(f.name, "loaded once, re-saved before a tick", kKnownResave);
    CHECK(b.delayed.compared + 1 >= b.reloads);
    CHECK(c.reloads == 1 && c.battle_reloads == 1);
    CHECK(c.delayed.compared >= 3);
    CHECK(c.last_tick == a.last_tick);
    const std::string once_diff = first_difference(a.checkpoints, c.checkpoints);
    if (!once_diff.empty()) std::printf("  %s: checkpoint CRCs differ after the one load: %s\n", f.name, once_diff.c_str());
    CHECK(once_diff.empty());
    const std::string diff = first_difference(a.checkpoints, b.checkpoints);
    if (!diff.empty()) std::printf("  %s: checkpoint CRCs differ after a load: %s\n", f.name, diff.c_str());
    CHECK(diff.empty());
    uint32_t compared = 0, hinted = 0, padded = 0;
    // map3: the map load names every object with a hint, a marker name or a pad level; an object created later (also one
    // created after a load, which a rebuild-era id table would have named) answers none of them.
    std::map<std::string, bool> first_ids;
    if (!a.answers.empty())
        for (const std::string& line : a.answers.begin()->second) first_ids[line.substr(0, line.find(' '))] = true;
    for (const auto& [tick, got] : b.answers)
        for (const std::string& line : got)
            if (!first_ids.count(line.substr(0, line.find(' ')))) {
                std::printf("  %s: tick %" PRIu64 ": an object created after the map load answers '%s'\n", f.name, tick, line.c_str());
                CHECK(false);
            }
    for (const auto& [tick, want] : a.answers) {
        const auto it = b.answers.find(tick);
        if (it == b.answers.end()) continue;  // no battle at that checkpoint of the reloaded run
        ++compared;
        hinted += want.empty() ? 0u : 1u;
        for (const std::string& line : want) padded += line.size() > 6 && line.compare(line.size() - 6, 6, " pad 1") == 0 ? 1u : 0u;
        if (it->second != want) {
            std::printf("  %s: lookup answers differ after the load at tick %" PRIu64 " (%zu vs %zu):\n", f.name, tick,
                        want.size(), it->second.size());
            for (size_t i = 0; i < std::max(want.size(), it->second.size()) && i < 6; ++i)
                std::printf("    want %-48s got %s\n", i < want.size() ? want[i].c_str() : "-",
                            i < it->second.size() ? it->second[i].c_str() : "-");
            CHECK(false);
            break;
        }
    }
    CHECK(compared == b.battle_reloads);
    for (const auto& [tick, want] : a.abilities) {  // #146: the ability states a load gives back
        const auto it = b.abilities.find(tick);
        if (it == b.abilities.end() || it->second == want) continue;
        std::printf("  %s: POWER_TO_WEAPONS states differ after the load at tick %" PRIu64 " (%zu vs %zu):\n", f.name, tick, want.size(),
                    it->second.size());
        for (size_t i = 0; i < std::max(want.size(), it->second.size()) && i < 6; ++i)
            std::printf("    want %-24s got %s\n", i < want.size() ? want[i].c_str() : "-", i < it->second.size() ? it->second[i].c_str() : "-");
        CHECK(false);
        break;
    }
    if (f.ability_frame > 0) {  // the ability fixture is saved and loaded while the ability runs and while it recharges
        if (!(a.ability_active_seen && a.ability_recharge_seen && b.ability_active_seen && b.ability_recharge_seen))
            std::printf("  %s: active seen %d/%d, recharge seen %d/%d\n", f.name, a.ability_active_seen, b.ability_active_seen,
                        a.ability_recharge_seen, b.ability_recharge_seen);
        CHECK(a.ability_active_seen && a.ability_recharge_seen && b.ability_active_seen && b.ability_recharge_seen);
    }
    for (const auto& [tick, want] : a.bombard_delays) {  // #418: the BOMBARD_DELAY override a load gives back
        const auto it = b.bombard_delays.find(tick);
        if (it == b.bombard_delays.end() || it->second == want) continue;
        std::printf("  %s: BOMBARD_DELAY override differs after the load at tick %" PRIu64 ": want %.2f, got %.2f\n", f.name, tick,
                    static_cast<double>(want), static_cast<double>(it->second));
        CHECK(false);
        break;
    }
    for (const auto& [tick, want] : a.hangar) {  // #419: the hangar state a load gives back
        const auto it = b.hangar.find(tick);
        if (it == b.hangar.end() || it->second == want) continue;
        std::printf("  %s: hangar states differ after the load at tick %" PRIu64 ":\n", f.name, tick);
        for (size_t i = 0; i < std::max(want.size(), it->second.size()) && i < 4; ++i)
            std::printf("    want %-40s got %s\n", i < want.size() ? want[i].c_str() : "-", i < it->second.size() ? it->second[i].c_str() : "-");
        CHECK(false);
        break;
    }
    for (const auto& [tick, want] : a.garrisons) {  // #419: the garrison state a load gives back
        const auto it = b.garrisons.find(tick);
        if (it == b.garrisons.end() || it->second == want) continue;
        std::printf("  %s: garrisons differ after the load at tick %" PRIu64 ":\n", f.name, tick);
        for (size_t i = 0; i < std::max(want.size(), it->second.size()) && i < 4; ++i)
            std::printf("    want %-40s got %s\n", i < want.size() ? want[i].c_str() : "-", i < it->second.size() ? it->second[i].c_str() : "-");
        CHECK(false);
        break;
    }
    for (const auto& [tick, want] : a.weather) {  // #420: the weather state a load gives back
        const auto it = b.weather.find(tick);
        if (it == b.weather.end() || it->second == want) continue;
        std::printf("  %s: weather differs after the load at tick %" PRIu64 ": want %s, got %s\n", f.name, tick, want.c_str(),
                    it->second.c_str());
        CHECK(false);
        break;
    }
    for (const auto& [tick, want] : a.skirmish) {  // #420: the tech levels and queues a load gives back
        const auto it = b.skirmish.find(tick);
        if (it == b.skirmish.end() || it->second == want) continue;
        std::printf("  %s: skirmish production differs after the load at tick %" PRIu64 ":\n    want %s\n    got  %s\n", f.name, tick,
                    want.c_str(), it->second.c_str());
        CHECK(false);
        break;
    }
    for (const auto& [tick, want] : a.story) {  // #420: the plot state a load gives back
        const auto it = b.story.find(tick);
        if (it == b.story.end() || it->second == want) continue;
        std::printf("  %s: story event states differ after the load at tick %" PRIu64 ":\n", f.name, tick);
        for (size_t i = 0; i < std::max(want.size(), it->second.size()) && i < 4; ++i)
            std::printf("    want %-48s got %s\n", i < want.size() ? want[i].c_str() : "-", i < it->second.size() ? it->second[i].c_str() : "-");
        CHECK(false);
        break;
    }
    if (f.story) {
        std::printf("  %s: story clock event seen %d / %d, a battle counter %d / %d\n", f.name, a.story_clock_seen ? 1 : 0,
                    b.story_clock_seen ? 1 : 0, a.story_battle_seen ? 1 : 0, b.story_battle_seen ? 1 : 0);
        CHECK(a.story_clock_seen && b.story_clock_seen && a.story_battle_seen && b.story_battle_seen);
    }
    if (f.story) {  // #954: no story Lua ran during any load (the tactical plot fixture's battle loads included)
        std::printf("  %s: story Lua runs during the loads: %" PRIu64 " / %" PRIu64 "\n", f.name, b.load_script_runs, c.load_script_runs);
        CHECK(b.load_script_runs == 0 && c.load_script_runs == 0);
    }
    if (f.tactical_plot) {  // #946: checkpoints (and loads) with the tactical script's main thread running, after its events
        std::printf("  %s: tactical main thread running seen %d / %d, Tac_Clock %d / %d, Tac_Flag %d / %d\n", f.name,
                    a.tac_thread_seen ? 1 : 0, b.tac_thread_seen ? 1 : 0, a.tac_clock_seen ? 1 : 0, b.tac_clock_seen ? 1 : 0,
                    a.tac_flag_seen ? 1 : 0, b.tac_flag_seen ? 1 : 0);
        CHECK(a.tac_thread_seen && b.tac_thread_seen && a.tac_clock_seen && b.tac_clock_seen && a.tac_flag_seen && b.tac_flag_seen);
    }
    for (const auto& [tick, want] : a.object_scripts) {  // #947: the object scripts a load gives back
        const auto it = b.object_scripts.find(tick);
        if (it == b.object_scripts.end() || it->second == want) continue;
        std::printf("  %s: object scripts differ after the load at tick %" PRIu64 ":\n", f.name, tick);
        for (size_t i = 0; i < std::max(want.size(), it->second.size()) && i < 4; ++i)
            std::printf("    want %-48s got %s\n", i < want.size() ? want[i].c_str() : "-", i < it->second.size() ? it->second[i].c_str() : "-");
        CHECK(false);
        break;
    }
    if (f.object_script) {  // #947: loaded at battle checkpoints with the script's threads running
        std::printf("  %s: object script running seen %d / %d, battle loads with a live object script %u / %u\n", f.name,
                    a.object_script_running_seen ? 1 : 0, b.object_script_running_seen ? 1 : 0, b.object_script_loads,
                    c.object_script_loads);
        CHECK(a.object_script_running_seen && b.object_script_running_seen && b.object_script_loads >= 4 && c.object_script_loads == 1);
    }
    if (f.tactical_ai) {  // #948: the AI chunk at every battle checkpoint, an AI after every battle load; saving and the CRC
        const RunResult n = run(d, f, workers, Mode::NoSave);
        const std::string moved = first_difference(n.checkpoints, a.checkpoints);
        std::printf("  %s: battle saves with battle.ai %u / %u, battle loads with an AI %u / %u, AI decisions %zu; the continuous "
                    "run's saves %s\n",
                    f.name, a.ai_saves, a.battle_checkpoints, b.ai_battle_loads, b.battle_reloads, a.ai_decisions,
                    moved.empty() ? "move no checkpoint CRC" : ("move its CRC (" + moved + ")").c_str());
        CHECK(a.ai_saves == a.battle_checkpoints && b.ai_battle_loads == b.battle_reloads && c.ai_battle_loads == 1);
        CHECK(a.ai_decisions > 0);  // the AI's goal system runs (the fixture is not an idle AI)
        CHECK(n.checkpoints.size() == a.checkpoints.size());
        CHECK(moved.empty());
    }
    if (f.weather) {
        std::printf("  %s: rain seen %d / after a load %d\n", f.name, a.rain_seen ? 1 : 0, b.rain_seen ? 1 : 0);
        CHECK(a.rain_seen && b.rain_seen);
    }
    if (f.skirmish_buy_frame > 0) {
        std::printf("  %s: bought tech level seen %d / after a load %d\n", f.name, a.tech_seen ? 1 : 0, b.tech_seen ? 1 : 0);
        CHECK(a.tech_seen && b.tech_seen);
    }
    if (f.garrison_frame > 0) {  // the garrison fixture is saved and loaded with the bunker occupied
        std::printf("  %s: a garrisoned holder seen %d / after a load %d\n", f.name, a.garrisoned_seen ? 1 : 0, b.garrisoned_seen ? 1 : 0);
        CHECK(a.garrisoned_seen && b.garrisoned_seen);
    }
    CHECK(b.gate_mismatches == 0);  // #952: and its pair gates and hero clash pairs
    if (f.garrison_frame > 0) {  // #952: loads with walkers gated on the bunker (the check above is not vacuous)
        std::printf("  %s: pair gates naming a host after a load %u\n", f.name, b.gated_seen);
        CHECK(b.gated_seen > 0);
    }
    CHECK(b.share_mismatches == 0);  // #915: a loaded battle has the saving run's squadron share groups before its next tick
    if (f.hangar_kill_frame > 0) {   // #915: saved and loaded with a launched squadron's members in their group
        std::printf("  %s: squadron members seen after a load %u\n", f.name, b.share_squads_seen);
        CHECK(b.share_squads_seen > 0);
    }
    if (f.hangar_kill_frame > 0) {  // the hangar fixture is saved and loaded with a squadron out and with the bay waiting
        std::printf("  %s: hangar launched seen %d / %d, re-launch wait seen %d / %d\n", f.name, a.hangar_live_seen ? 1 : 0,
                    b.hangar_live_seen ? 1 : 0, a.hangar_wait_seen ? 1 : 0, b.hangar_wait_seen ? 1 : 0);
        CHECK(a.hangar_live_seen && b.hangar_live_seen && a.hangar_wait_seen && b.hangar_wait_seen);
    }
    if (f.reward_frame > 0) {  // the reward fixture is saved and loaded while the override is set
        std::printf("  %s: BOMBARD_DELAY %.2f s seen at a checkpoint %d / after a load %d\n", f.name, static_cast<double>(f.bombard_delay),
                    a.bombard_delay_seen ? 1 : 0, b.bombard_delay_seen ? 1 : 0);
        CHECK(a.bombard_delay_seen && b.bombard_delay_seen);
    }
    if (f.records) CHECK(hinted == compared && compared > 0);  // the records fixture has hints at every checkpoint
    if (f.records) CHECK(padded == compared);                  // and its pad keeps its base level
    return "# " + std::string(f.name) + "\n" + checkpoints_text(a.checkpoints);
}

// #920: a battle save whose first-pass chunk is damaged. The load fails naming that chunk, and the battle is not rebuilt
// (the first pass's failure stops the load before the rebuild callbacks). Run on the space fixture, (#947) on the
// object-script fixture, whose battle save carries an "object_scripts" chunk, and (#948) on the tactical AI fixtures
// ("battle.ai"), and (#949) on the skirmish map battle.
void test_first_pass_failure(const Data& d, const Fixture& f, uint32_t workers) {
    auto s = std::make_unique<Session>(d, f, workers, true);
    if (!s->gs) return;
    for (uint64_t t = 0; t < f.ticks && !s->battle(); ++t) s->tick();
    CHECK(s->battle() != nullptr);
    if (!s->battle()) return;
    SaveFile save;
    std::string why;
    CHECK(s->host->save(save, &why));
    if (f.object_script) CHECK(save.find("object_scripts") != nullptr);  // #947: its trailing byte is a case below
    if (f.tactical_ai) CHECK(save.find("battle.ai") != nullptr);         // #948: likewise
    for (const char* chunk : {"galactic.state", "battles"}) {
        SaveFile bad = save;
        const SaveChunk* c = bad.find(chunk);
        CHECK(c != nullptr);
        if (!c) continue;
        CHECK(bad.replace(chunk, c->version, ByteWriter{}));  // an empty payload: the chunk's read fails
        SaveFile copy;
        const bool decoded = through_bytes(bad, copy, std::string(f.name) + " first pass, " + chunk + " damaged, at tick " +
                                                          std::to_string(s->host->frame()));
        CHECK(decoded);
        if (!decoded) continue;
        auto fresh = std::make_unique<Session>(d, f, workers, false);
        if (!fresh->gs) continue;
        LoadReport rep;
        const bool loaded = fresh->host->load(copy, &why, &rep);
        const bool named = std::find(rep.failed.begin(), rep.failed.end(), chunk) != rep.failed.end();
        const bool rebuilt = fresh->battles->battle() != nullptr || fresh->host->modes().depth() != 1;
        std::printf("  %s: first pass, %s damaged: load %d, reason '%s', rebuilt %d\n", f.name, chunk, loaded ? 1 : 0,
                    rep.text().c_str(), rebuilt ? 1 : 0);
        CHECK(!loaded);
        CHECK(named);
        CHECK(!rebuilt);
    }
    // #953: one trailing byte after any chunk's data fails the load naming that chunk. A chunk the first pass reads must
    // be read to its end there, so the battle is not rebuilt; the chunks pass 1 does not read to their end (the bottom
    // modes' "frame" / "objects", sim_host_save.cpp kFirstPassPartialChunks) are left out, and the chunks pass 1 does not
    // read at all (the upper modes' "spatial" and battle.* chunks, "object_scripts") are refused by pass 2 after the
    // rebuild.
    size_t first_pass_cases = 0;
    for (const SaveChunk& original : save.chunks()) {
        const std::string chunk = original.name;
        if (chunk == "session" || chunk == "frame" || chunk == "objects") continue;
        const bool pass2_only = chunk == "spatial" || chunk == "object_scripts" || chunk.starts_with("battle.");
        SaveFile bad = save;
        ByteWriter w;
        w.raw(original.data).u8(0);
        CHECK(bad.replace(chunk, original.version, w));
        SaveFile copy;
        const bool decoded = through_bytes(bad, copy, std::string(f.name) + " first pass, " + chunk + " + 1 byte, at tick " +
                                                          std::to_string(s->host->frame()));
        CHECK(decoded);
        if (!decoded) continue;
        auto fresh = std::make_unique<Session>(d, f, workers, false);
        if (!fresh->gs) continue;
        LoadReport rep;
        const bool loaded = fresh->host->load(copy, &why, &rep);
        const bool named = std::find(rep.failed.begin(), rep.failed.end(), chunk) != rep.failed.end();
        const bool rebuilt = fresh->battles->battle() != nullptr || fresh->host->modes().depth() != 1;
        if (loaded || !named || (!pass2_only && rebuilt))
            std::printf("  %s: first pass, %s + 1 byte: load %d, reason '%s', rebuilt %d\n", f.name, chunk.c_str(), loaded ? 1 : 0,
                        rep.text().c_str(), rebuilt ? 1 : 0);
        CHECK(!loaded);
        CHECK(named);
        if (!pass2_only) {
            CHECK(!rebuilt);
            ++first_pass_cases;
        }
    }
    std::printf("  %s: first pass, a trailing byte refused before the rebuild in %zu chunks\n", f.name, first_pass_cases);
    CHECK(first_pass_cases >= 5);  // rng, commands, players, galactic.state, battles at least
}

// #916: the records fixture's data plus a pad record type (S10_Pad_Turret, which no pad lists and the battle does not
// use otherwise) and a type a later setup step adds: the trooper's Destruction_Survivors (S10_Pad_Survivor, added by
// oi_add_ability_types after the pad types).
std::string pad_record_types(std::string t) {
    t = records_types(std::move(t));
    const std::string trooper = "<GroundInfantry Name=\"S10_Trooper\">";
    if (const size_t at = t.find(trooper); at != std::string::npos)
        t.insert(at + trooper.size(), "<Destruction_Survivors>S10_Pad_Survivor, 1.0</Destruction_Survivors>");
    const std::string end = "</S10>";
    if (const size_t at = t.rfind(end); at != std::string::npos)
        t.insert(at, " <GroundInfantry Name=\"S10_Pad_Survivor\"><Tactical_Health>10</Tactical_Health></GroundInfantry>\n"
                     " <GroundStructure Name=\"S10_Pad_Turret\"><Tactical_Health>500</Tactical_Health></GroundStructure>\n");
    return t;
}

// #916: the land battle of the records fixture on a planet with a persisted pad record whose type no pad lists.
// `at_start`: the record is on the planet when the battle starts (its setup adds the type to the tables, before the
// survivor type), else it is made during the battle (as pad_persist does after a build of an unlisted type: the saved
// battle never had the type); `removed`: a start record is gone at the save (its object was sold or died). The battle
// is saved and loaded; the loaded battle's type list is the saving battle's.
void test_pad_record_types(const Data& d, uint32_t workers) {
    const Fixture& f = kFixtures[3];  // land_records
    const uint32_t turret = type_of(d, "S10_Pad_Turret"), survivor = type_of(d, "S10_Pad_Survivor");
    CHECK(turret < d.types.size() && survivor < d.types.size());
    if (turret >= d.types.size() || survivor >= d.types.size()) return;
    galactic::PersistedBuiltObject rec;
    rec.type = turret;
    rec.x = rec.y = -12345.0f;  // at no pad (nothing is recreated: only the type list is under test)
    rec.owner = 0;
    for (const auto& [at_start, removed] : {std::pair{true, false}, std::pair{false, false}, std::pair{true, true}}) {
        auto s = std::make_unique<Session>(d, f, workers, true);
        if (!s->gs) return;
        std::vector<galactic::PersistedBuiltObject>* recs = s->gs->built_objects(1);  // S10_B, the invaded planet
        CHECK(recs != nullptr);
        if (!recs) return;
        if (at_start) recs->push_back(rec);
        for (uint64_t t = 0; t < f.ticks && !s->battle(); ++t) s->tick();
        TacticalBattle* b = s->battle();
        CHECK(b != nullptr);
        if (!b) return;
        const std::vector<uint32_t>& used = b->types_used();
        const auto at_turret = std::find(used.begin(), used.end(), turret), at_survivor = std::find(used.begin(), used.end(), survivor);
        CHECK(at_survivor != used.end());
        CHECK((at_turret != used.end()) == at_start);
        if (at_start) CHECK(at_turret < at_survivor);  // the record's type comes before the later setup step's
        if (!at_start) recs->push_back(rec);
        if (removed) recs->clear();
        for (int k = 0; k < 10; ++k) s->tick();
        std::string why;
        CHECK(s->host->save_allowed(&why));
        SaveFile save;
        CHECK(s->host->save(save, &why));
        const std::vector<uint32_t> want = s->battle() ? s->battle()->types_used() : std::vector<uint32_t>{};
        SaveFile copy;
        const bool decoded = through_bytes(save, copy, std::string(f.name) + " pad record, at tick " + std::to_string(s->host->frame()));
        CHECK(decoded);
        if (!decoded) return;
        auto fresh = std::make_unique<Session>(d, f, workers, false);
        if (!fresh->gs) return;
        LoadReport rep;
        const bool loaded = fresh->host->load(copy, &why, &rep);
        const TacticalBattle* lb = fresh->battles->battle();
        const bool same = lb && lb->types_used() == want;
        std::printf("  pad record %s the battle: load %d (%s), type lists equal %d\n",
                    removed ? "before and removed during" : at_start ? "before" : "made during", loaded ? 1 : 0, rep.text().c_str(),
                    same ? 1 : 0);
        CHECK(loaded);
        CHECK(same);
    }
}

// #954: a battle save of the tactical plot fixture whose "story.lua" chunk lacks the tactical set's scripts (the battle's
// tactical scripts then have nothing to be filled from) fails to load naming story.lua; so does one whose tactical set
// lists no scripts.
void test_tactical_scripts_missing(const Data& d, uint32_t workers) {
    const Fixture* fp = nullptr;
    for (const Fixture& f : kFixtures)
        if (f.tactical_plot) fp = &f;
    CHECK(fp != nullptr);
    if (!fp) return;
    const Fixture& f = *fp;
    auto s = std::make_unique<Session>(d, f, workers, true);
    if (!s->gs) return;
    for (uint64_t t = 0; t < f.ticks && (!s->battle() || s->battle()->frame() < 70); ++t) s->tick();
    CHECK(s->battle() != nullptr && s->host->story() && s->host->story()->tactical_model());
    if (!s->battle()) return;
    SaveFile save;
    std::string why;
    CHECK(s->host->save(save, &why));
    const SaveChunk* c = save.find("story.lua");
    CHECK(c != nullptr);
    if (!c) return;
    ByteReader r(c->data);  // the story.lua layout: version, galactic set count, per set its script count (none here)
    const uint32_t version = r.u32(), nsets = r.u32(), nscripts = r.u32();
    CHECK(r.ok() && nsets == 1 && nscripts == 0 && r.boolean());  // the fixture's galactic plot has no script
    for (const bool listed : {false, true}) {
        ByteWriter w;
        w.u32(version).u32(nsets).u32(nscripts).boolean(listed);
        if (listed) w.u32(0);  // a tactical set with no scripts
        SaveFile bad = save;
        CHECK(bad.replace("story.lua", c->version, w));
        SaveFile copy;
        const bool decoded = through_bytes(bad, copy, std::string(f.name) + " without tactical scripts");
        CHECK(decoded);
        if (!decoded) continue;
        auto fresh = std::make_unique<Session>(d, f, workers, false);
        if (!fresh->gs) continue;
        LoadReport rep;
        const bool loaded = fresh->host->load(copy, &why, &rep);
        const bool named = std::find(rep.failed.begin(), rep.failed.end(), "story.lua") != rep.failed.end();
        std::printf("  tactical scripts %s: load %d, reason '%s'\n", listed ? "listed as none" : "missing", loaded ? 1 : 0, rep.text().c_str());
        CHECK(!loaded);
        CHECK(named);
    }
}

}  // namespace

ALAMO_TEST_MAIN_ARGS("alamo_sim_save_continue_tests") {
    uint32_t workers = 0;
    size_t shard_index = 0, shard_total = 1;
    std::string out_path, golden;
    for (int i = 1; i + 1 < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--workers") workers = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        else if (a == "--crc-out") out_path = argv[++i];
        else if (a == "--golden") golden = argv[++i];
        else if (a == "--shard") {
            const char* spec = argv[++i];
            const char* slash = std::strchr(spec, '/');
            char* end1 = nullptr;
            char* end2 = nullptr;
            const bool valid_digits = slash && spec[0] >= '0' && spec[0] <= '9' && slash[1] >= '0' && slash[1] <= '9';
            const unsigned long idx = valid_digits ? std::strtoul(spec, &end1, 10) : 0;
            const unsigned long tot = valid_digits ? std::strtoul(slash + 1, &end2, 10) : 0;
            if (!valid_digits || end1 == spec || end1 != slash || !end2 || end2 == slash + 1 || *end2 != '\0' || tot == 0 ||
                idx >= tot) {
                std::printf("alamo_sim_save_continue_tests: invalid --shard '%s' (expected <i>/<N> with 0 <= i < N)\n",
                            spec);
                return 2;
            }
            shard_index = static_cast<size_t>(idx);
            shard_total = static_cast<size_t>(tot);
        }
    }
    const size_t total_fixtures = std::size(kFixtures);
    size_t fix_begin = 0, fix_end = total_fixtures;
    if (shard_total == 2 && total_fixtures == 17) {
        // Fixtures 12..16 carry the tactical-AI, object-script, first-pass-failure and #1779 checks,
        // so splitting 0..11 vs 12..16 balances wall-clock runtime across the two halves (~1:1).
        constexpr size_t kHalfSplit = 12;
        fix_begin = (shard_index == 0) ? 0 : kHalfSplit;
        fix_end = (shard_index == 0) ? kHalfSplit : total_fixtures;
    } else {
        const size_t fix_base = total_fixtures / shard_total;
        const size_t fix_rem = total_fixtures % shard_total;
        fix_begin = shard_index * fix_base + std::min(shard_index, fix_rem);
        fix_end = fix_begin + fix_base + (shard_index < fix_rem ? 1 : 0);
    }

    static std::string prefix;  // a data folder per shard & worker count (the ctest entries run side by side)
    prefix = "alamo_sim_save_continue" +
             (shard_total > 1 ? ("_s" + std::to_string(shard_index)) : std::string()) +
             "_w" + std::to_string(workers);
    g_temp_prefix = prefix.c_str();
    std::printf("REF2 t01: save and continue at every %" PRIu64 "-tick checkpoint, %u workers (shard %zu/%zu: fixtures %zu..%zu)\n",
                kCheckpoint, workers, shard_index, shard_total, fix_begin, fix_end);
    auto d = make_data();
    // map3: the records fixture's data adds a ground structure and a build pad (its own temp folder)
    static std::string records_prefix;
    records_prefix = prefix + "_records";
    g_temp_prefix = records_prefix.c_str();
    auto dr = make_data({}, {.types = records_types});
    // #916: the records data with an unlisted pad record type and a trooper survivor type
    static std::string pad_record_prefix;
    pad_record_prefix = prefix + "_pad_record";
    g_temp_prefix = pad_record_prefix.c_str();
    auto dp = make_data({}, {.types = pad_record_types});
    // #419: the hangar fixture's data (the fighter types: a TIE squadron and a carrier with one bay)
    static std::string hangar_prefix;
    hangar_prefix = prefix + "_hangar";
    g_temp_prefix = hangar_prefix.c_str();
    auto dh = make_data({.fighters = true}, {.types = hangar_types});
    // #419: the garrison fixture's data (S4: troopers are GARRISON_UNIT, the S4_Bunker type)
    static std::string garrison_prefix;
    garrison_prefix = prefix + "_garrison";
    g_temp_prefix = garrison_prefix.c_str();
    auto dg = make_data({.s4 = true});
    // #420: the skirmish fixture's data (station production: the star base lists S10_Tech_Upgrade)
    static std::string skirmish_prefix;
    skirmish_prefix = prefix + "_skirmish";
    g_temp_prefix = skirmish_prefix.c_str();
    auto dk = make_data({.prod = true});
    // #758: the flagship fixture's data (a hero team whose member has Attach_To_Flagship_During_Space_Battle)
    static std::string flagship_prefix;
    flagship_prefix = prefix + "_flagship";
    g_temp_prefix = flagship_prefix.c_str();
    auto df = make_data({}, {.types = flagship_hero_types});
    // #947: the object-script fixture's data (the star base names S10_Os_Probe, whose file is written before the index)
    static std::string object_script_prefix;
    object_script_prefix = prefix + "_object_script";
    g_temp_prefix = object_script_prefix.c_str();
    auto dos = make_data({}, {.types = object_script_types, .data_extra = object_script_files});
    g_temp_prefix = prefix.c_str();
    make_tactical_ai(*d);  // #948
    {  // #420: the weather tables beside the default data (only the weather fixture's battles get them)
        const fs::path x = d->root / "Data/XML";
        write_file(x / "WeatherScenarios.xml",
                   "<Weather_Scenarios><Weather_Scenario name=\"Rain_Test\"><Phase name=\"CLEAR\"><Emitter_Intensity>0.0</Emitter_Intensity>"
                   "<Duration>4</Duration><Ease_Out_Duration>2</Ease_Out_Duration></Phase><Phase name=\"RAIN\"><Emitter_Intensity>1.0"
                   "</Emitter_Intensity><Duration>6</Duration><Ease_Out_Duration>2</Ease_Out_Duration></Phase></Weather_Scenario>"
                   "</Weather_Scenarios>\n");
        write_file(x / "WeatherModifiers.xml",
                   "<WeatherModifies><WeatherModifier name=\"rain\"><Sight_Range_Modifier name=\"Infantry\">0.5f</Sight_Range_Modifier>"
                   "</WeatherModifier></WeatherModifies>\n");
        auto wd = std::make_shared<tactical::combat::WeatherData>();
        const DirectoryProvider files(path_to_utf8(d->root));  // a fresh index: the files were written after make_data
        CHECK(tactical::combat::load_weather_data(files, *wd));
        g_weather = std::move(wd);
        // #420: the story fixture's plot: a story-clock event (5 s) and the space battle's win / lose counters
        write_file(x / "Story_Plots_SC.xml", "<Story_Mode_Plots><Active_Plot>Story_SC.xml</Active_Plot></Story_Mode_Plots>\n");
        write_file(x / "Story_SC.xml",
                   "<Story>\n"
                   " <Event Name=\"Clock\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>5</Event_Param1></Event>\n"
                   " <Event Name=\"Won_Space\"><Event_Type>STORY_WIN_BATTLES</Event_Type><Event_Param1>1</Event_Param1>"
                   "<Event_Param2>SPACE</Event_Param2></Event>\n"
                   " <Event Name=\"Lost_Space\"><Event_Type>STORY_LOSE_BATTLES</Event_Type><Event_Param1>1</Event_Param1>"
                   "<Event_Param2>SPACE</Event_Param2></Event>\n"
                   "</Story>\n");
        // #946: the tactical plot fixture's story: its galactic plot names a tactical plot set (STORY_SPACE_TACTICAL) whose plot
        // runs a Lua script. main's first resume raises TAC_START (Tac_Start sets TAC_FLAG 1); the tactical story clock
        // (Tac_Clock, 3 s) and the script's 20th service (TAC_PING) each add 1; Tac_Flag fires at 3.
        write_file(x / "Story_Plots_TP.xml", "<Story_Mode_Plots><Active_Plot>Story_TP.xml</Active_Plot></Story_Mode_Plots>\n");
        write_file(x / "Story_TP.xml",
                   "<Story>\n"
                   " <Event Name=\"Go_Space\"><Event_Type>STORY_SPACE_TACTICAL</Event_Type><Event_Param1>Story_Plots_TP_Tac.xml"
                   "</Event_Param1></Event>\n"
                   " <Event Name=\"Clock\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>5</Event_Param1></Event>\n"
                   " <Event Name=\"Won_Space\"><Event_Type>STORY_WIN_BATTLES</Event_Type><Event_Param1>1</Event_Param1>"
                   "<Event_Param2>SPACE</Event_Param2></Event>\n"
                   " <Event Name=\"Lost_Space\"><Event_Type>STORY_LOSE_BATTLES</Event_Type><Event_Param1>1</Event_Param1>"
                   "<Event_Param2>SPACE</Event_Param2></Event>\n"
                   "</Story>\n");
        write_file(x / "Story_Plots_TP_Tac.xml",
                   "<Story_Mode_Plots><Lua_Script>Story_TP_Tac</Lua_Script><Active_Plot>Story_TP_Tac.xml</Active_Plot></Story_Mode_Plots>\n");
        write_file(x / "Story_TP_Tac.xml",
                   "<Story>\n"
                   " <Event Name=\"Tac_Start\"><Event_Type>STORY_AI_NOTIFICATION</Event_Type><Event_Param2>TAC_START</Event_Param2>"
                   "<Reward_Type>SET_FLAG</Reward_Type><Reward_Param1>TAC_FLAG</Reward_Param1><Reward_Param2>1</Reward_Param2></Event>\n"
                   " <Event Name=\"Tac_Clock\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>3</Event_Param1>"
                   "<Reward_Type>INCREMENT_FLAG</Reward_Type><Reward_Param1>TAC_FLAG</Reward_Param1><Reward_Param2>1</Reward_Param2></Event>\n"
                   " <Event Name=\"Tac_Ping\"><Event_Type>STORY_AI_NOTIFICATION</Event_Type><Event_Param2>TAC_PING</Event_Param2>"
                   "<Reward_Type>INCREMENT_FLAG</Reward_Type><Reward_Param1>TAC_FLAG</Reward_Param1><Reward_Param2>1</Reward_Param2></Event>\n"
                   " <Event Name=\"Tac_Flag\"><Event_Type>STORY_FLAG</Event_Type><Event_Param1>TAC_FLAG</Event_Param1>"
                   "<Event_Param2>3</Event_Param2></Event>\n"
                   "</Story>\n");
        write_file(d->root / "Data/Scripts/Story/Story_TP_Tac.lua",
                   "function Base_Definitions() ServiceRate = 0.1 services = 0 end\n"
                   "function main() Story_Event('TAC_START')\n"
                   "  while true do services = services + 1\n"
                   "    if services == 20 then Story_Event('TAC_PING') end\n"
                   "    coroutine.yield(true) end end\n");
        campaign_save_fixtures::write_campaign_transition_story_files(d->root);
        g_story_files = std::make_unique<DirectoryProvider>(path_to_utf8(d->root));
    }
    std::string text;
    const auto data_of = [&](const Fixture& f) -> const Data& {
        return f.records                ? *dr
               : f.hangar_kill_frame > 0  ? *dh
               : f.garrison_frame > 0     ? *dg
               : f.skirmish_buy_frame > 0 || f.map_battle ? *dk
               : f.flagship_kill_frame > 0 ? *df
               : f.object_script          ? *dos
                                          : *d;
    };
    for (size_t fi = fix_begin; fi < fix_end; ++fi) {
        const Fixture& f = kFixtures[fi];
        text += test_fixture(data_of(f), f, workers);
    }
    for (size_t fi = fix_begin; fi < fix_end; ++fi) {  // #920 / #953: space; #947 / #948 / #949: object-script, AI, map battle
        const Fixture& f = kFixtures[fi];
        if (std::string_view(f.name) == "space" || f.object_script || f.tactical_ai || f.map_battle)
            test_first_pass_failure(data_of(f), f, workers);
    }
    if (fix_begin <= 3 && 3 < fix_end) test_pad_record_types(*dp, workers);  // #916 (uses kFixtures[3] = land_records)
    for (size_t fi = fix_begin; fi < fix_end; ++fi) {
        if (kFixtures[fi].tactical_plot) {
            test_tactical_scripts_missing(*d, workers);  // #954
            break;
        }
    }
    std::printf("19a.3 / 19b: campaign transition save-and-continue fixtures (%u workers, shard %zu/%zu)\n", workers,
                shard_index, shard_total);
    const std::string ct_crc = campaign_save_fixtures::run_all_campaign_transition_fixtures(
        *d, *dg, *g_story_files, workers, shard_index, shard_total);
    if (workers > 0) {
        std::string ct_crc_w0;
        if (!golden.empty()) {
            std::ifstream ct_in(golden + ".ct", std::ios::binary);
            if (ct_in) {
                std::stringstream ss;
                ss << ct_in.rdbuf();
                ct_crc_w0 = ss.str();
            }
        }
        if (ct_crc_w0.empty()) {
            ct_crc_w0 = campaign_save_fixtures::run_all_campaign_transition_fixtures(
                *d, *dg, *g_story_files, 0, shard_index, shard_total);
        }
        if (ct_crc != ct_crc_w0) {
            std::printf("  19a.3 / 19b: campaign transition CRCs differ between 0 and %u workers\n", workers);
            CHECK(false);
        }
    }
    // #1779: the same profile from a campaign assignment alone must reproduce
    // the playable faction's complete checkpoint sequence at every worker count.
    bool has_ai_lane = false;
    for (size_t fi = fix_begin; fi < fix_end; ++fi)
        if (kFixtures[fi].tactical_ai == 2) has_ai_lane = true;
    if (has_ai_lane) {
        auto& underworld = d->rules.factions[d->rules.find_faction("Underworld")];
        underworld.is_playable = false;
        underworld.basic_ai.clear();
        for (size_t fi = fix_begin; fi < fix_end; ++fi)
            if (kFixtures[fi].tactical_ai == 2) CHECK(text.find(test_fixture(*d, kFixtures[fi], workers)) != std::string::npos);
    }
    if (!out_path.empty()) {
        std::ofstream o(out_path, std::ios::binary | std::ios::trunc);
        o << text;
        CHECK(static_cast<bool>(o));
        std::ofstream o_ct(out_path + ".ct", std::ios::binary | std::ios::trunc);
        o_ct << ct_crc;
        CHECK(!ct_crc.empty() && static_cast<bool>(o_ct));
    }
    if (!golden.empty()) {
        std::ifstream in(golden, std::ios::binary);
        std::stringstream want;
        want << in.rdbuf();
        CHECK(!want.str().empty());
        if (want.str() != text) {
            std::printf("checkpoint records differ from the 0-worker run (%s)\n", golden.c_str());
            ++g_fail;
        }
    }
    std::error_code ec;
    remove_all_long(d->root, ec);
    remove_all_long(dr->root, ec);
    remove_all_long(dp->root, ec);
    remove_all_long(dh->root, ec);
    remove_all_long(dg->root, ec);
    remove_all_long(dk->root, ec);
    remove_all_long(df->root, ec);
    remove_all_long(dos->root, ec);
    if (g_fail) {
        std::printf("%d check(s) FAILED\n", g_fail);
        return 1;
    }
    std::printf("all save-and-continue checks passed\n");
    return 0;
}
