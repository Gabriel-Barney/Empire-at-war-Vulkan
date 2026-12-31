// STY1 lane B tests: galactic / tutorial / Underworld / tactical story rewards (StorySession::apply_sty1_reward) and the
// exit-test coverage table of every Reward_Type / STORY_GENERIC name in the shipped FoC / EaW story XML.
//   * synthetic plots fire the rewards over the story_test galactic fixture: gates, refusals, tutorial state, save / hash,
//     identical results at 0 and 4 workers
//   * coverage (ALAMO_FOC_DATA / ALAMO_EAW_DATA, skipped when unset): every reward name has a row in story_reward_table()
//     and no Session-owned row lacks a handler; the table is printed (name, owner, note)
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <type_traits>
#include <vector>

#include "alamo/core/bytes.hpp"
#include "alamo/core/hash.hpp"
#include "alamo/core/file_provider.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/core/log.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "alamo/galactic/galactic_rules.hpp"
#include "alamo/jobs/job_system.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/object_types.hpp"
#include "alamo/vfs/vfs.hpp"
#include "alamo/sim/sim_host.hpp"
#include "alamo/lua/story_events.hpp"
#include "alamo/lua/story_model.hpp"
#include "alamo/sim/scenario.hpp"
#include "alamo/sim/story_rewards.hpp"
#include "alamo/lua/presentation.hpp"  // #51 t03
#include "alamo/sim/story_session.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"
#include "story_galaxy_fixture.hpp"
#include "story_perception.hpp"
#include "story_session_records.hpp"  // engine/apps/sim/src (#151)
#include "shared_sim_data.hpp"

using namespace alamo;
using namespace alamo::sim;
namespace fs = std::filesystem;
using ::alamo::test::g_fail;
using ::alamo::test::write_file;

namespace story_test {
namespace {

static const char* kPlotsFile =
    "<Story_Mode_Plots><Active_Plot>Story_Sty1.xml</Active_Plot><Suspended_Plot /></Story_Mode_Plots>\n";

static std::string ev(const char* name, const char* type, std::initializer_list<const char*> params, const char* prereq = "Begin") {
    std::string s = std::string(" <Event Name=\"") + name + "\"><Event_Type>STORY_TRIGGER</Event_Type><Reward_Type>" + type + "</Reward_Type>";
    int i = 1;
    for (const char* p : params) {
        s += "<Reward_Param" + std::to_string(i) + ">" + p + "</Reward_Param" + std::to_string(i) + ">";
        ++i;
    }
    return s + "<Prereq>" + prereq + "</Prereq></Event>\n";
}

static std::string sty1_plot() {
    std::string p = "<Story>\n <Event Name=\"Begin\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>0</Event_Param1></Event>\n";
    p += ev("Restrict_C", "SET_PLANET_RESTRICTED", {"PlanetC", "1"});
    p += " <Event Name=\"Wait\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>3</Event_Param1><Prereq>Restrict_C</Prereq></Event>\n";
    p += ev("Unrestrict_C", "SET_PLANET_RESTRICTED", {"PlanetC", "0"}, "Wait");
    p += ev("B_To_Under", "PLANET_FACTION", {"PlanetB", "Underworld"});
    p += ev("Bad_Faction", "PLANET_FACTION", {"PlanetB", "Nobody"});
    p += ev("Remove_Inf", "REMOVE_UNIT", {"Infantry"});
    p += ev("Force_Resp", "FORCE_RESPAWN", {"Corvette"});
    p += ev("Power_Grant", "NEW_POWER_FOR_ALL", {"Corvette", "Some_Ability"});
    p += ev("Power_Revoke", "REMOVE_POWER_FROM_ALL", {"Fighters", "Other_Ability"});
    p += ev("Move_Enemy", "MOVE_FLEET", {"PlanetD", "PlanetB", "FILTER_ENEMY_ONLY"});
    p += ev("No_Direct", "DISABLE_DIRECT_INVASION", {});
    p += ev("Spawn_Noop", "SET_PLANET_SPAWN", {"PlanetA"});
    p += ev("Load", "LOAD_CAMPAIGN", {"Tutorial_Campaign", "1", "2", "7"});  // P3 kept (0..2), P4 7 dropped (0..5)
    p += ev("Tut_Player", "TUTORIAL_PLAYER", {"Empire"});
    p += ev("Tut_Done", "FINISHED_TUTORIAL", {"Tutorial_One"});
    p += ev("Tut_Done2", "FINISHED_TUTORIAL", {"Tutorial_One"}, "Tut_Done");
    p += ev("Block_All", "DISABLE_EVENT", {"TUTORIAL_ALL"});
    p += ev("Allow_Btn", "ENABLE_EVENT", {"TUTORIAL_CLICK_GUI", "b_retreat"}, "Block_All");
    p += ev("Skirmish", "SKIRMISH_RULES", {"1"});
    p += ev("Filters", "RESET_GALACTIC_FILTERS", {});
    p += ev("Sandbox", "SET_SANDBOX_OBJECTIVES", {});
    p += ev("No_Inv_A", "ENABLE_INVASION", {"PlanetA", "0"});
    p += ev("No_Sab_A", "RESTRICT_SABOTAGE", {"PlanetA"});
    p += ev("No_Cor_D", "RESTRICT_CORRUPTION", {"PlanetD", "1"});
    p += ev("No_Combine", "ENABLE_FLEET_COMBINE", {"0"});
    p += ev("No_Bounty", "DISABLE_BOUNTY_COLLECTION", {});
    p += ev("Movie", "ENABLE_CAMPAIGN_VICTORY_MOVIE", {});
    p += ev("No_Reinf", "DISABLE_REINFORCEMENTS", {"1", "Underworld"});
    p += ev("No_Retreat", "DISABLE_RETREAT", {"Underworld", "1"});
    p += ev("Destroy_Bar", "DESTROY_OBJECT", {"Barracks"});
    p += ev("Own_SB", "CHANGE_OWNER", {"SB1", "Underworld"});
    p += ev("Ai_Flag", "TRIGGER_AI", {"Flag_X", "Underworld", "PlanetC"});
    p += ev("Ai_Flag_Bad", "TRIGGER_AI", {"Flag_Y"});
    p += ev("Ai_Flag_None", "TRIGGER_AI", {"Flag_Z", "Underworld"});  // no planet
    return p + "</Story>\n";
}

struct TypesWorld {
    objects::ObjectTypeDatabase db;
    objects::GameObjectTypes types;
};

static fs::path make_root(const char* name, std::unique_ptr<DirectoryProvider>& files, TypesWorld& w) {
    const fs::path root = fs::temp_directory_path() / name;
    std::error_code ec;
    remove_all_long(root, ec);
    write_file(root / "Data/XML/GameObjectFiles.xml", "<GameObjectFiles><File>S.xml</File></GameObjectFiles>\n");
    write_file(root / "Data/XML/S.xml",
               "<S><SpaceUnit Name=\"Sim_Dummy\"><Tactical_Health>10</Tactical_Health></SpaceUnit>\n"
               // indigenous spawners for the sandbox objectives (test_sandbox_spawner_reward)
               "<GroundStructure Name=\"Sim_Hut\"><LandBehavior>SPAWN_INDIGENOUS_UNITS</LandBehavior>"
               "<Enemy_Spawn_Text>TEXT_SIM_HUT</Enemy_Spawn_Text></GroundStructure>\n"
               "<GroundStructure Name=\"Sim_Den\"><LandBehavior>SPAWN_INDIGENOUS_UNITS</LandBehavior>"
               "<Enemy_Spawn_Text>TEXT_SIM_DEN</Enemy_Spawn_Text></GroundStructure>\n"
               "<GroundStructure Name=\"Sim_Mute\"><LandBehavior>SPAWN_INDIGENOUS_UNITS</LandBehavior></GroundStructure>\n"
               // per-faction spawn texts for the objective-list lines (test_sandbox_objective_lines_1239)
               "<GroundStructure Name=\"Sim_Lair\"><LandBehavior>SPAWN_INDIGENOUS_UNITS</LandBehavior>"
               "<Enemy_Spawn_Text>TEXT_LAIR_E0 TEXT_LAIR_E1</Enemy_Spawn_Text>"
               "<Friendly_Spawn_Text>TEXT_LAIR_F0, TEXT_LAIR_F1</Friendly_Spawn_Text></GroundStructure>\n"
               "<GroundStructure Name=\"Sim_Camp\"><LandBehavior>SPAWN_INDIGENOUS_UNITS</LandBehavior>"
               "<Enemy_Spawn_Text>TEXT_CAMP_E0</Enemy_Spawn_Text>"
               "<Friendly_Spawn_Text>TEXT_CAMP_F0 TEXT_CAMP_F1</Friendly_Spawn_Text></GroundStructure>\n"
               // side leaders for the sandbox leader objectives (test_sandbox_leader_objectives_1214)
               "<GroundInfantry Name=\"Sim_Mothma\"></GroundInfantry><GroundInfantry Name=\"Sim_Palpatine\"></GroundInfantry>\n"
               "<GroundInfantry Name=\"Sim_Tyber\"></GroundInfantry>\n"
               // map secondary structures for the sandbox objective 2 (test_sandbox_objective_2_1239)
               "<GroundStructure Name=\"Sim_Outfitter\"><LandBehavior>CAPTURE_POINT</LandBehavior>"
               "<Secondary_Objective> TEXT_SIM_SECONDARY_CAPTURE </Secondary_Objective></GroundStructure>\n"
               "<GroundStructure Name=\"Sim_Prison\"><Secondary_Objective>TEXT_SIM_SECONDARY_DESTROY</Secondary_Objective>"
               "</GroundStructure>\n"
               "</S>\n");
    write_file(root / "Data/XML/Story_Plots_Sty1.xml", kPlotsFile);
    write_file(root / "Data/XML/Story_Sty1.xml", sty1_plot());
    files = std::make_unique<DirectoryProvider>(path_to_utf8(root));
    CHECK(w.db.load(*files) && w.types.build(w.db));
    return root;
}

// #51 t03: LightningEffectTypes.xml -> Play_Lightning_Effect block lengths (lua::lightning_block_frames), by upper-cased
// name and case-insensitive tags; a missing tag takes the render library's default; the story session sets them as the
// presentation log's lightning_frames_of (an unknown name keeps the config default).
static void test_lightning_block_table_51() {
    std::unique_ptr<DirectoryProvider> files;
    TypesWorld w;
    const fs::path root = make_root("alamo_sim_story_lightning_51", files, w);
    write_file(root / "Data/XML/LightningEffectTypes.xml",
               "<LightningEffectTypes>\n"
               " <LightningEffect Name=\"Hack_Electicity_Zaps\"><Number_Bolts>23</Number_Bolts>"
               "<Bolt_Creation_Interval_Min>0.0005</Bolt_Creation_Interval_Min><Bolt_Creation_Interval_Max>0.1</Bolt_Creation_Interval_Max>"
               "<Fadeout_Time_Min>0.15</Fadeout_Time_Min><Fadeout_Time_Max>0.6</Fadeout_Time_Max></LightningEffect>\n"
               " <LightningEffect Name=\"Kessel_Mouse_Droid_Hack\"><number_bolts>3</number_bolts>"
               "<Bolt_Creation_Interval_Min>0.5</Bolt_Creation_Interval_Min><Bolt_Creation_Interval_Max>0.5</Bolt_Creation_Interval_Max>"
               "<Fadeout_Time_Min>10</Fadeout_Time_Min><Fadeout_Time_Max>11</Fadeout_Time_Max></LightningEffect>\n"
               " <LightningEffect Name=\"Corruption_Line\"><Replace_Faded>Yes</Replace_Faded></LightningEffect>\n"
               " <LightningEffect Name=\"Bare\"></LightningEffect>\n"
               " <LightningEffect Name=\"Prefix\"><Number_Bolts>2.7</Number_Bolts><Bolt_Creation_Interval_Min>1</Bolt_Creation_Interval_Min>"
               "<Bolt_Creation_Interval_Max>1</Bolt_Creation_Interval_Max><Fadeout_Time_Max>1</Fadeout_Time_Max></LightningEffect>\n"
               "</LightningEffectTypes>\n");
    files = std::make_unique<DirectoryProvider>(path_to_utf8(root));  // the provider lists the folder when made
    const std::map<std::string, uint32_t> t = lightning_block_table(*files);
    CHECK(t.size() == 5);
    CHECK(t.count("HACK_ELECTICITY_ZAPS") && t.at("HACK_ELECTICITY_ZAPS") == 52u);
    CHECK(t.count("KESSEL_MOUSE_DROID_HACK") && t.at("KESSEL_MOUSE_DROID_HACK") == 360u);
    CHECK(t.count("CORRUPTION_LINE") && t.at("CORRUPTION_LINE") == lua::kLightningNeverEnds);
    CHECK(t.count("BARE") && t.at("BARE") == 30u);      // 1 bolt, Fadeout_Time_Max 1 s
    CHECK(t.count("PREFIX") && t.at("PREFIX") == 60u);  // Number_Bolts "2.7" reads 2 (an integer prefix): 1 + 1 s
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 7;
    SimHost host(w.types, js, cfg);
    const GalacticRules rules_keep = rules();
    CHECK(host.start_galactic(rules_keep, setup()) != nullptr);
    StoryStart st;
    st.files = files.get();
    st.plot_sets = {{pEmpire, "Story_Plots_Sty1.xml"}};
    host.tick_once();
    CHECK(host.start_story(st, nullptr) && host.story());
    if (StorySession* ss = host.story()) {
        const lua::PresentationConfig& pc = ss->presentation()->config();
        CHECK(pc.lightning_frames_of && pc.lightning_frames_of("hack_electicity_zaps") == 52u);
        CHECK(pc.lightning_frames_of && pc.lightning_frames_of("No_Such_Effect") == pc.lightning_frames);
    }
    std::error_code ec;
    remove_all_long(root, ec);
}

static uint32_t fleet_of(const GalacticSim& gs, int32_t owner) {
    uint32_t r = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < gs.fleets().size(); ++i)
        if (gs.fleets()[i].alive && gs.fleets()[i].owner == owner) r = i;
    return r;
}

static void test_sty1_rewards() {
    std::unique_ptr<DirectoryProvider> files;
    TypesWorld w;
    const fs::path root = make_root("alamo_sim_story_rewards_sty1", files, w);
    std::string first_hash;
    for (int32_t workers : {0, 4}) {
        jobs::JobSystem js(jobs::JobSystemConfig{workers});
        SimConfig cfg;
        cfg.seed = 7;
        cfg.story_crc = true;
        SimHost host(w.types, js, cfg);
        GalacticRules rules_keep = rules();
        // #1412: the Corvette respawns only as a named hero (0x48eb10)
        if (rules_keep.special.types.size() <= tCorvette) rules_keep.special.types.resize(rules_keep.types.size());
        rules_keep.special.types[tCorvette].named_hero = true;
        GalacticSim* gs = host.start_galactic(rules_keep, setup());
        CHECK(gs != nullptr);
        if (!gs) return;
        // A queued respawn of the Corvette far in the future (FORCE_RESPAWN makes it due now).
        ObjectHandle corvette;
        for (const FleetState& f : gs->fleets())
            if (f.alive && f.owner == pUnder)
                for (const ObjectHandle h : f.contents)
                    if (gs->store().type(h) == tCorvette) corvette = h;
        CHECK(gs->store().exists(corvette));
        CHECK(gs->schedule_hero_respawn(corvette, rD, 1000.0f));
        CHECK(!gs->planets()[rD].respawns.empty() && gs->planets()[rD].respawns.front().due > 1000);
        CHECK(gs->planets()[rB].owner != pUnder);
        StoryStart st;
        st.files = files.get();
        st.plot_sets = {{pEmpire, "Story_Plots_Sty1.xml"}};
        host.tick_once();
        CHECK(host.start_story(st, nullptr) && host.story());
        StorySession* ss = host.story();
        if (!ss) return;
        for (int t = 0; t < 20; ++t) host.tick_once();
        // SET_PLANET_RESTRICTED: C is restricted until the 3 s wait ends.
        CHECK(ss->gates().has(rC, StoryGates::kRestricted) && gs->story_gates().has(rC, StoryGates::kRestricted));
        for (int t = 0; t < 400; ++t) host.tick_once();
        CHECK(!ss->gates().has(rC, StoryGates::kRestricted) && !gs->story_gates().has(rC, StoryGates::kRestricted));
        // PLANET_FACTION: B belongs to the Underworld.
        CHECK(gs->planets()[rB].owner == pUnder);
        // REMOVE_UNIT Infantry: gone.
        CHECK(gs->store().find_all_of_type(static_cast<objects::TypeIndex>(tInfantry)).empty());
        // FORCE_RESPAWN: the respawn entry is due now.
        CHECK(gs->planets()[rD].respawns.empty() || gs->planets()[rD].respawns.front().due <= 500);  // due now (or already served)
        // Power table.
        CHECK(ss->gates().powers.size() == 2 && !ss->gates().powers[0].revoked && ss->gates().powers[1].revoked);
        // Flags.
        const StoryGates& g = ss->gates();
        CHECK(g.direct_invasion_disabled && !g.fleet_combine && !g.bounty_collection && g.campaign_victory_movie);
        CHECK(g.has(rA, StoryGates::kNoInvasion) && g.has(rA, StoryGates::kNoSabotage) && g.has(rD, StoryGates::kNoCorruption));
        CHECK(!g.has(rA, StoryGates::kRestricted) && !g.is_default());
        // Tutorial state.
        const StoryTutorialState& tu = ss->tutorial();
        CHECK(tu.marked_players.size() == 1 && tu.marked_players[0] == pEmpire);
        CHECK(tu.finished.size() == 1 && tu.finished[0] == "Tutorial_One");
        CHECK(!tu.all_allowed && tu.skirmish_rules && tu.filter_resets == 1 && tu.sandbox_requests == 1);
        CHECK(ss->gui_event_allowed(1, "b_retreat") && !ss->gui_event_allowed(1, "b_other") && !ss->gui_event_allowed(2, "x"));
        CHECK(ss->gui_event_allowed(1, "b_option_g"));  // always allowed in "only listed" mode (retail 0x446220)
        // LOAD_CAMPAIGN.
        CHECK(ss->pending_load_campaign() && ss->pending_load_campaign()->upper_name == "TUTORIAL_CAMPAIGN" && ss->pending_load_campaign()->side == 1);
        const auto taken = ss->take_load_campaign();
        CHECK(taken && !ss->pending_load_campaign() && taken->difficulty == 2 && taken->tech == -1);
        // DISABLE_REINFORCEMENTS (Underworld only).
        CHECK(!ss->reinforcements_enabled(pUnder) && ss->reinforcements_enabled(pEmpire));
        // DISABLE_RETREAT: P1 faction, P2 flag; Underworld only.
        CHECK(!ss->retreat_enabled(pUnder) && ss->retreat_enabled(pEmpire));
        // Galactic DESTROY_OBJECT / CHANGE_OWNER (first instance): Barracks gone, SB1 handed over.
        CHECK(gs->store().find_all_of_type(static_cast<objects::TypeIndex>(tBarracks)).empty());
        for (const ObjectHandle h : gs->store().find_all_of_type(static_cast<objects::TypeIndex>(tSB1))) CHECK(gs->store().owner(h) == pUnder);
        {  // TRIGGER_AI: the flag is set for (Underworld, planet C); the one without a faction is dropped.
            const int32_t loc = static_cast<int32_t>(gs->store().id(gs->planets()[rC].object));
            CHECK(!ss->model(0).check_ai_flag(pUnder, "Flag_X", 0, false));
            CHECK(ss->model(0).check_ai_flag(pUnder, "Flag_X", loc, true) && !ss->model(0).check_ai_flag(pUnder, "Flag_X", loc, false));
            CHECK(!ss->model(0).check_ai_flag(pUnder, "Flag_Y", 0, false));
        }
        {  // a TRIGGER_AI without a planet is found by Check_Story_Flag with a nil location (-1)
            CHECK(ss->model(0).check_ai_flag(pUnder, "Flag_Z", -1, true) && !ss->model(0).check_ai_flag(pUnder, "Flag_Z", 0, false));
        }
        // Save: a deterministic image; hash identical across worker counts.
        ByteWriter w1, w2;
        ss->write(w1);
        ss->write(w2);
        CHECK(w1.bytes() == w2.bytes());
        StateHasher h1;
        ss->hash(h1);
        char buf[64];
        std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(h1.digest()));
        if (first_hash.empty()) first_hash = buf;
        CHECK(first_hash == buf);
        {  // the DISABLE_RETREAT switch survives a save (v5) and moves the story hash (a 0 alone would not).
            ByteReader rd(w1.bytes());
            CHECK(ss->read(rd));
            CHECK(!ss->retreat_enabled(pUnder) && ss->retreat_enabled(pEmpire));
            StateHasher h2;
            ss->hash(h2);
            CHECK(h2.digest() == h1.digest());
        }
        std::printf("  sty1 rewards: workers %d ok, story hash %s\n", workers, buf);
    }
    std::error_code ec;
    remove_all_long(root, ec);
}

// A restricted destination refuses a move (sim level, no story needed).
static void test_sty1_gate_refusals() {
    std::unique_ptr<DirectoryProvider> files;
    TypesWorld w;
    const fs::path root = make_root("alamo_sim_story_rewards_gates", files, w);
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    SimHost host(w.types, js, cfg);
    const GalacticRules rules_keep = rules();
    GalacticSim* gs = host.start_galactic(rules_keep, setup());
    CHECK(gs != nullptr);
    if (!gs) return;
    host.tick_once();
    const uint32_t fleet = fleet_of(*gs, pUnder);
    CHECK(fleet != 0xFFFFFFFFu);
    if (fleet == 0xFFFFFFFFu) return;
    StoryGates g;
    g.set(rB, StoryGates::kRestricted, true);
    gs->set_story_gates(g);
    CHECK(gs->move_fleet(pUnder, fleet, rB) != RejectReason::None);
    g.set(rB, StoryGates::kRestricted, false);
    gs->set_story_gates(g);
    CHECK(gs->move_fleet(pUnder, fleet, rB) == RejectReason::None);
    std::error_code ec;
    remove_all_long(root, ec);
}


// every Session and Model row of the coverage table has a handler registered by its owner, and every registered
// name is a row of that owner (no handler for a name the table gives to someone else); names register once. The Ui rows
// are checked by the game's tests (alamo_game_story_present_tests), which link the presenter.
static void test_reward_handlers_registered() {
    size_t session = 0, model = 0;
    for (const StoryRewardRow& row : story_reward_table()) {
        const std::string name(row.name);
        if (row.owner == StoryRewardOwner::Session) {
            ++session;
            if (!StorySession::has_reward_handler(row.name)) std::printf("    Session row without a handler: %s\n", name.c_str());
            CHECK(StorySession::has_reward_handler(row.name));
        } else if (row.owner == StoryRewardOwner::Model) {
            ++model;
            if (!lua::StoryModel::has_reward_handler(row.name)) std::printf("    Model row without a handler: %s\n", name.c_str());
            CHECK(lua::StoryModel::has_reward_handler(row.name));
        }
    }
    CHECK(session > 60 && model > 10);
    const auto owned_by = [](const std::vector<std::string_view>& names, StoryRewardOwner owner, const char* who) {
        std::set<std::string_view> seen;
        for (const std::string_view n : names) {
            const StoryRewardRow* row = find_story_reward(n);
            const bool ok = row && row->owner == owner && row->name == n && seen.insert(n).second;
            if (!ok) std::printf("    %s registers %.*s: no %s row, or twice\n", who, static_cast<int>(n.size()), n.data(), who);
            CHECK(ok);
        }
        return seen.size();
    };
    CHECK(owned_by(StorySession::reward_names(), StoryRewardOwner::Session, "session") == session);
    CHECK(owned_by(lua::StoryModel::reward_names(), StoryRewardOwner::Model, "model") == model);
    CHECK(!StorySession::has_reward_handler("credits") && !lua::StoryModel::has_reward_handler("CREDITS"));  // exact names
}

// Every Session-owned table row reaches a handler (the apply_reward chain notes "has no handler" for one that does not).
static void test_session_rows_have_handlers() {
    std::unique_ptr<DirectoryProvider> files;
    TypesWorld w;
    const fs::path root = make_root("alamo_sim_story_rewards_rows", files, w);
    std::string plot = "<Story>\n <Event Name=\"Begin\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>0</Event_Param1></Event>\n";
    size_t n = 0;
    for (const StoryRewardRow& row : story_reward_table()) {
        if (row.owner != StoryRewardOwner::Session) continue;
        const std::string name = "E" + std::to_string(n++);
        plot += ev(name.c_str(), std::string(row.name).c_str(), {});
    }
    plot += ev("EUnknown", "STORYB_NOT_A_REWARD", {});  // an unknown Reward_Type is logged, not silent
    plot += "</Story>\n";
    write_file(root / "Data/XML/Story_Sty1.xml", plot);
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    SimHost host(w.types, js, cfg);
    const GalacticRules rules_keep = rules();
    GalacticSim* gs = host.start_galactic(rules_keep, setup());
    CHECK(gs != nullptr);
    if (!gs) return;
    StoryStart st;
    st.files = files.get();
    st.plot_sets = {{pEmpire, "Story_Plots_Sty1.xml"}};
    host.tick_once();
    CHECK(host.start_story(st, nullptr) && host.story());
    if (!host.story()) return;
    for (int t = 0; t < 10; ++t) host.tick_once();
    size_t no_handler = 0;
    for (const std::string& m : host.story()->lua_messages())
        if (m.find("has no handler") != std::string::npos) {
            ++no_handler;
            std::printf("    %s\n", m.c_str());
        }
    CHECK(n > 40 && no_handler == 0);
    size_t unknown = 0;
    for (const std::string& m : host.story()->lua_messages())
        unknown += m.find("reward STORYB_NOT_A_REWARD unknown") != std::string::npos ? 1u : 0u;
    CHECK(unknown == 1);
    std::error_code ec;
    remove_all_long(root, ec);
}

// mcx6 (legacy docs/re/STORY_REWARDS_GALACTIC.md §1.10 - §1.21): the former Missing rewards in the galactic mode, their save (v6)
// and hash, at 0 and 4 workers. The battle side (FORCE_RETREAT accepted / refused, SET_HEALTH, SET_SPAWN, SET_PLANET_SPAWN)
// is in test_battle_tru1.cpp.
static std::string mcx6_plot() {
    std::string p = "<Story>\n <Event Name=\"Begin\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>0</Event_Param1></Event>\n";
    // PICK_PLANET: the first planet (row order) hostile to the local player (Empire) is PlanetD (the Underworld's); the
    // placeholder in a later event's Reward_Param3 becomes PlanetD (upper-case compare).
    p += ev("Pick", "PICK_PLANET", {"FILTER_ENEMY_ONLY", "placeholder_x"});
    p += ev("Use_Pick", "STATISTIC_CHANGE", {"CREDIT_VALUE", "77", "Placeholder_X"}, "Pick");
    p += ev("Pick_None", "PICK_PLANET", {"FILTER_ENEMY_ONLY"});  // P2 missing: silent
    // mcx6 review (§1.16): a matching ENTRY of an event's planet-name list is replaced too (separators kept).
    p += " <Event Name=\"Far\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>99999</Event_Param1></Event>\n";
    p += " <Event Name=\"List_Target\"><Event_Type>STORY_ENTER</Event_Type><Event_Param1>PlanetA, placeholder_x PlanetB</Event_Param1>"
         "<Prereq>Far</Prereq></Event>\n";
    // STATISTIC_CHANGE: political control and max starbase level of PlanetA; no planet at all: logged.
    p += ev("Pol_A", "STATISTIC_CHANGE", {"POLITICAL_CONTROL", "3", "PlanetA"});
    p += ev("Sb_A", "STATISTIC_CHANGE", {"MAX_STARBASE_LEVEL", "2", "PlanetA"});
    p += ev("Stat_None", "STATISTIC_CHANGE", {"CREDIT_VALUE", "5"});
    // Galactic-mode FORCE_RETREAT / SET_SPAWN / SET_HEALTH / SET_WEATHER: logs; SET_HEALTH writes galactic health.
    p += ev("Retreat_Gal", "FORCE_RETREAT", {"Underworld"});
    p += ev("Retreat_None", "FORCE_RETREAT", {});
    p += ev("Retreat_Bad", "FORCE_RETREAT", {"Nobody"});
    p += ev("Spawn_Gal", "SET_SPAWN", {"T_HUT"});
    p += ev("Health_Gal", "SET_HEALTH", {"Corvette", "50"});
    p += ev("Health_Bad", "SET_HEALTH", {"No_Such_Type", "50"});
    p += ev("Weather", "SET_WEATHER", {});
    p += ev("Weather_Ok", "SET_WEATHER", {"Rain"});
    p += ev("Info", "INFORMATION", {"anything"});
    p += ev("Sfx", "SFX", {"Unit_Select_SFX"});
    // Story-manager flags and planet lists.
    p += ev("No_Sabotage", "ENABLE_SABOTAGE", {"0"});
    p += ev("No_Cine", "ENABLE_COMBAT_CINEMATIC", {"0"});
    p += ev("No_Bm_B", "RESTRICT_BLACK_MARKET", {"PlanetB"});
    p += ev("No_Ab_C", "RESTRICT_ALL_ABILITIES", {"PlanetC", "1"});
    p += ev("Spawn_B1", "SET_PLANET_SPAWN", {"PlanetB", "T_HUT", "0.25"});
    p += ev("Spawn_B2", "SET_PLANET_SPAWN", {"PlanetB", "T_HUT", "0.75"}, "Spawn_B1");  // the same key: overwritten
    p += ev("Spawn_D", "SET_PLANET_SPAWN", {"PlanetD", "T_HUT", "1.0"});
    p += ev("Random", "RANDOM_STORY", {});
    // SWITCH_SIDES last: one step to the Underworld (an AI player: the human flags stay), then back to the Empire by name.
    p += ev("Switch_1", "SWITCH_SIDES", {}, "Use_Pick");
    p += ev("Switch_2", "SWITCH_SIDES", {"Empire"}, "Switch_1");
    return p + "</Story>\n";
}

static void test_mcx6_rewards() {
    std::unique_ptr<DirectoryProvider> files;
    TypesWorld w;
    const fs::path root = make_root("alamo_sim_story_rewards_mcx6", files, w);
    write_file(root / "Data/XML/Story_Sty1.xml", mcx6_plot());
    std::string first_hash;
    for (int32_t workers : {0, 4}) {
        jobs::JobSystem js(jobs::JobSystemConfig{workers});
        SimConfig cfg;
        cfg.seed = 7;
        cfg.story_crc = true;
        SimHost host(w.types, js, cfg);
        const GalacticRules rules_keep = rules();
        GalacticSim* gs = host.start_galactic(rules_keep, setup());
        CHECK(gs != nullptr);
        if (!gs) return;
        CHECK(gs->local_player() == pEmpire);
        StoryStart st;
        st.files = files.get();
        st.plot_sets = {{pEmpire, "Story_Plots_Sty1.xml"}};
        host.tick_once();
        CHECK(host.start_story(st, nullptr) && host.story());
        StorySession* ss = host.story();
        if (!ss) return;
        const size_t plots_before = ss->model(0).plot_count();
        for (int t = 0; t < 20; ++t) host.tick_once();
        auto logged = [ss](std::string_view what) {
            size_t n = 0;
            for (const std::string& m : ss->lua_messages()) n += m.find(what) != std::string::npos ? 1u : 0u;
            return n;
        };
        // PICK_PLANET + STATISTIC_CHANGE CREDIT_VALUE through the substituted placeholder.
        CHECK(logged("Replacing all instances of PLACEHOLDER_X with planet PlanetD") == 1);
        // ... with retail's per-replacement lines (the list entry first, then the base's Reward_Param).
        CHECK(logged("EVENT List_Target, replacing placeholder_x with PlanetD") == 1);
        CHECK(logged("EVENT Use_Pick, Param 3, replacing Placeholder_X with PlanetD") == 1);
        {
            bool listed = false;
            for (uint32_t pi = 0; pi < ss->model(0).plot_count(); ++pi)
                for (const lua::StoryEventDef& e : ss->model(0).plot(pi).events)
                    if (e.name == "List_Target") listed = !e.event_params.empty() && e.event_params[0].text == "PlanetA, PlanetD PlanetB";
            CHECK(listed);
        }
        CHECK(gs->planets()[rD].base_value == 77);
        CHECK(ss->definition_edits().size() >= 1 && ss->definition_edits()[0].kind == 1 && ss->definition_edits()[0].b == "PlanetD");
        // STATISTIC_CHANGE POLITICAL_CONTROL / MAX_STARBASE_LEVEL; none: logged.
        CHECK(gs->story_gates().stat(gs->story_gates().political_control, rA) == 3);
        {  // PlanetB keeps the map's value (absent / negative -> 5)
            const auto& msb = gs->map().planets.max_space_base;
            CHECK(gs->max_starbase_level(rA) == 2 && gs->max_starbase_level(rB) == (rB < msb.size() && msb[rB] >= 0 ? msb[rB] : 5));
        }
        CHECK(logged("Reward Statistic Change - No planet specified") == 1);
        // The galactic mode's FORCE_RETREAT / SET_SPAWN / SET_HEALTH / SET_WEATHER.
        CHECK(logged("Force retreat failed due to no retreat coordinator") == 1);
        CHECK(logged("Force retreat failed due to incomplete parameters") == 1);
        CHECK(logged("Force retreat failed due to invalid faction Nobody") == 1);
        CHECK(logged("Set spawn failed due to incomplete parameters") == 1);
        CHECK(logged("Set health of CORVETTE, to 50 percent") == 1 && logged("Can't find type NO_SUCH_TYPE") == 1);
        CHECK(logged("Set weather failed due to incomplete parameters") == 1);
        CHECK(logged("not implemented") == 0);  // no reward of the plot is skipped
        // Flags and planet lists (the sim's copy too).
        const StoryGates& g = gs->story_gates();
        CHECK(!g.sabotage_enabled && !g.combat_cinematic);
        CHECK(g.has(rB, StoryGates::kNoBlackMarket) && g.has(rC, StoryGates::kNoAbilities) && !g.has(rB, StoryGates::kNoAbilities));
        CHECK(g.planet_spawn.size() == 2);
        if (g.planet_spawn.size() == 2) {
            CHECK(g.planet_spawn[0].planet == rB && g.planet_spawn[0].key == "T_HUT" && g.planet_spawn[0].chance == 0.75f);
            CHECK(g.planet_spawn[1].planet == rD && g.planet_spawn[1].crc == crc32("T_HUT", 5));
        }
        // ENABLE_SABOTAGE off: the human's sabotage is refused (the AI's path does not read it).
        CHECK(gs->sabotage_execute_structure(pEmpire, rD, ObjectHandle{}, ObjectHandle{}, 0.0f, 0.0f) == RejectReason::NotAllowed);
        // RANDOM_STORY: Random_Plot_1 joined the local player's plot set (1 or 2 STORY_CONSTRUCT triggers on Corvette).
        CHECK(ss->random_story_count() == 1 && ss->model(0).plot_count() == plots_before + 1);
        if (ss->model(0).plot_count() == plots_before + 1) {
            const lua::StoryPlot& rp = ss->model(0).plot(static_cast<uint32_t>(plots_before));
            CHECK(rp.name == "Random_Plot_1" && rp.active && rp.events.size() >= 3);
            CHECK(!rp.events.empty() && rp.events[0].name == "RANDOM_TRIGGER_0" && rp.events[0].type == "STORY_CONSTRUCT");
            CHECK(!rp.events.empty() && rp.events.back().reward_type == "CREDITS");
        }
        // SWITCH_SIDES: Underworld (has an AI: the human flags stay), then back to the Empire (no AI: the only human).
        CHECK(logged("Switched to player index 1") == 1 && logged("Switched to player index 0") == 1);
        CHECK(gs->local_player() == pEmpire && gs->players()[pEmpire].human && !gs->players()[pUnder].human);
        // Save v6: a deterministic image; read back in place keeps the hash.
        ByteWriter w1, w2;
        ss->write(w1);
        ss->write(w2);
        CHECK(w1.bytes() == w2.bytes());
        StateHasher h1;
        ss->hash(h1);
        char buf[64];
        std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(h1.digest()));
        if (first_hash.empty()) first_hash = buf;
        CHECK(first_hash == buf);
        {
            ByteReader rd(w1.bytes());
            CHECK(ss->read(rd));
            StateHasher h2;
            ss->hash(h2);
            CHECK(h2.digest() == h1.digest());
            CHECK(!gs->story_gates().sabotage_enabled && gs->story_gates().planet_spawn.size() == 2);
        }
        {  // ... and into a freshly started session: the RANDOM_STORY plot and the substitution are replayed.
            SimHost host2(w.types, js, cfg);
            GalacticSim* gs2 = host2.start_galactic(rules_keep, setup());
            CHECK(gs2 != nullptr);
            if (!gs2) return;
            host2.tick_once();
            CHECK(host2.start_story(st, nullptr) && host2.story());
            StorySession* s2 = host2.story();
            if (!s2) return;
            ByteReader rd(w1.bytes());
            CHECK(s2->read(rd));
            CHECK(s2->model(0).plot_count() == plots_before + 1 && s2->definition_edits() == ss->definition_edits());
            CHECK(s2->random_story_count() == 1 && s2->gates().max_starbase == ss->gates().max_starbase);
            bool substituted = false;
            for (uint32_t p = 0; p < s2->model(0).plot_count(); ++p)
                for (const lua::StoryEventDef& e : s2->model(0).plot(p).events)
                    if (e.name == "Use_Pick") substituted = e.reward_params.size() > 2 && e.reward_params[2].text == "PlanetD";
            CHECK(substituted);
            // mcx6 review: the RANDOM_STORY stream is saved state - the next generated plot is the same in the writer and in
            // the loaded session (it drew the free RNG before, which a load does not restore).
            CHECK(ss->model(0).trigger_event_by_name("Random") == 1 && s2->model(0).trigger_event_by_name("Random") == 1);
            CHECK(ss->random_story_count() == 2 && s2->random_story_count() == 2);
            CHECK(ss->definition_edits().size() == 3 && s2->definition_edits() == ss->definition_edits());
            // A read replaces the session's edits with the save's: the writer, one RANDOM_STORY plot further on, reads its
            // earlier save - the second plot is undone and the state hashes as when it was saved.
            ByteReader back(w1.bytes());
            CHECK(ss->read(back));
            CHECK(ss->model(0).plot_count() == plots_before + 1 && ss->random_story_count() == 1 && ss->definition_edits().size() == 2);
            StateHasher h3;
            ss->hash(h3);
            CHECK(h3.digest() == h1.digest());
        }
        std::printf("  mcx6 rewards: workers %d ok, story hash %s\n", workers, buf);
    }
    std::error_code ec;
    remove_all_long(root, ec);
}

// mcx6 review: RANDOM_STORY and PICK_PLANET while a battle is attached change the tactical plot set; the edits are saved
// with the battle, so a save taken then loads (pass 1 keeps them, the rebuilt battle's pass 2 applies them), and they go
// with the battle's plot set at its end.
static void test_mcx6_tactical_edits() {
    std::unique_ptr<DirectoryProvider> files;
    TypesWorld w;
    const fs::path root = make_root("alamo_sim_story_rewards_mcx6_tac", files, w);
    write_file(root / "Data/XML/Story_Plots_Mcx6_Tac.xml", "<Story_Mode_Plots><Active_Plot>Story_Mcx6_Tac.xml</Active_Plot></Story_Mode_Plots>\n");
    std::string tac = "<Story>\n <Event Name=\"Begin\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>99999</Event_Param1></Event>\n";
    tac += ev("Tac_Random", "RANDOM_STORY", {});
    tac += ev("Tac_Pick", "PICK_PLANET", {"FILTER_ENEMY_ONLY", "tac_place"});
    tac += ev("Tac_Use", "STATISTIC_CHANGE", {"CREDIT_VALUE", "5", "TAC_PLACE"});
    tac += ev("Tac_Skirmish", "SKIRMISH_RULES", {"1"});
    write_file(root / "Data/XML/Story_Mcx6_Tac.xml", tac + "</Story>\n");
    files = std::make_unique<DirectoryProvider>(path_to_utf8(root));  // the provider lists the folder when made
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 7;
    cfg.story_crc = true;
    const GalacticRules rules_keep = rules();
    StoryStart st;
    st.files = files.get();
    st.plot_sets = {{pEmpire, "Story_Plots_Sty1.xml"}};
    BattleRequest req;
    req.info.kind = ConflictKind::Space;
    req.info.planet = rA;
    req.info.attacker = pEmpire;
    req.info.defender = pUnder;
    auto battle_start = [&](objects::ObjectStore& ts) {
        StoryBattleStart bs;
        bs.request = &req;
        bs.store = &ts;
        bs.local_player = pEmpire;
        bs.plots_file = "Story_Plots_Mcx6_Tac.xml";
        return bs;
    };
    SimHost host(w.types, js, cfg);
    GalacticSim* gs = host.start_galactic(rules_keep, setup());
    CHECK(gs != nullptr);
    if (!gs) return;
    host.tick_once();
    CHECK(host.start_story(st, nullptr) && host.story());
    StorySession* ss = host.story();
    if (!ss) return;
    GameMode& mode = host.start_game(ModeKind::Space);
    std::vector<std::string> diag;
    const bool began = ss->begin_battle(battle_start(mode.primary()), host.frame(), &diag);
    for (const std::string& d : diag) std::printf("  mcx6 tactical diag: %s\n", d.c_str());
    CHECK(began && ss->tactical_model());
    if (!ss->tactical_model()) return;
    lua::StoryModel& tm = *ss->tactical_model();
    const size_t tac_plots = tm.plot_count(), gal_plots = ss->model(0).plot_count();
    CHECK(tm.trigger_event_by_name("Tac_Random") == 1 && tm.trigger_event_by_name("Tac_Pick") == 1 && tm.trigger_event_by_name("Tac_Skirmish") == 1);
    CHECK(tm.plot_count() == tac_plots + 1 && ss->model(0).plot_count() == gal_plots && ss->random_story_count() == 1);
    CHECK(ss->definition_edits().size() == 2);
    for (const StorySession::DefinitionEdit& e : ss->definition_edits()) CHECK(e.tactical);
    ByteWriter wr;
    ss->write(wr);
    StateHasher h1;
    ss->hash(h1);
    {  // a fresh session: pass 1 (no battle yet), the battle rebuilt (resume), pass 2
        SimHost host2(w.types, js, cfg);
        GalacticSim* gs2 = host2.start_galactic(rules_keep, setup());
        CHECK(gs2 != nullptr);
        if (!gs2) return;
        host2.tick_once();
        CHECK(host2.start_story(st, nullptr) && host2.story());
        StorySession* s2 = host2.story();
        if (!s2) return;
        ByteReader pass1(wr.bytes());
        CHECK(s2->read(pass1) && s2->definition_edits() == ss->definition_edits());
        GameMode& mode2 = host2.start_game(ModeKind::Space);
        CHECK(s2->begin_battle(battle_start(mode2.primary()), host2.frame(), &diag) && s2->tactical_model());
        ByteReader pass2(wr.bytes());
        CHECK(s2->read(pass2));
        const lua::StoryModel* t2 = s2->tactical_model();
        CHECK(t2 && t2->plot_count() == tac_plots + 1 && s2->model(0).plot_count() == gal_plots);
        CHECK(s2->tutorial().skirmish_rules);
        bool substituted = false;
        if (t2)
            for (uint32_t p = 0; p < t2->plot_count(); ++p)
                for (const lua::StoryEventDef& e : t2->plot(p).events)
                    if (e.name == "Tac_Use") substituted = e.reward_params.size() > 2 && e.reward_params[2].text == "PlanetD";
        CHECK(substituted);
    }
    // The battle ends: its tactical edits go with its plot set (the counter stays), and SKIRMISH_RULES is off (#2189).
    CHECK(ss->tutorial().skirmish_rules);
    ss->end_battle(pEmpire, host.frame());
    CHECK(!ss->tutorial().skirmish_rules);
    CHECK(ss->definition_edits().empty() && ss->random_story_count() == 1);
    CHECK(host.end_game_mode());
    std::error_code ec;
    remove_all_long(root, ec);
}

static objects::ObjectHandle spawn_at(objects::ObjectStore& st, objects::TypeIndex type, int32_t owner, Vec3 p) {
    objects::SpawnParams sp;
    sp.type = type;
    sp.owner = owner;
    sp.position = p;
    sp.facing = {1.0f, 0.0f, 0.0f};
    return st.create(sp);
}

// #2179: a battle runs the plots of every file named (0x32e5f0, 0x455710 [H]), each for the player whose galactic plot named
// it, then its own mission's for the local player (0x4d7820 [H]). They load in the order of the galactic plot table, in which
// Gal_Zann.xml comes before Gal_E.xml. A plot file two of them list runs once, for the later one.
static void test_battle_plots_of_every_player() {
    std::unique_ptr<DirectoryProvider> files;
    TypesWorld w;
    const fs::path root = make_root("alamo_sim_story_battle_plots", files, w);
    const auto plots = [&](const std::string& name, const std::string& entries) {
        write_file(root / ("Data/XML/Story_Plots_" + name + ".xml"), "<Story_Mode_Plots>" + entries + "</Story_Mode_Plots>\n");
    };
    const auto plot = [&](const std::string& name, const std::string& events) {
        write_file(root / ("Data/XML/" + name + ".xml"),
                   "<Story>\n <Event Name=\"Begin\"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>99999</Event_Param1></Event>\n" + events + "</Story>\n");
    };
    const auto own = [&](const std::string& who, const char* pay) {
        plots("Gal_" + who, "<Active_Plot>Gal_" + who + ".xml</Active_Plot>");
        plot("Gal_" + who, " <Event Name=\"Go\"><Event_Type>STORY_SPACE_TACTICAL</Event_Type><Event_Param1>Story_Plots_Tac_" + who + ".xml</Event_Param1><Perpetual>True</Perpetual></Event>\n");
        plots("Tac_" + who, "<Active_Plot>Tac_" + who + ".xml</Active_Plot><Lua_Script>Shared</Lua_Script><Active_Plot>Shared.xml</Active_Plot>");
        plot("Tac_" + who, ev("Pay", "CREDITS", {pay}) +
                               " <Event Name=\"Friend\"><Event_Type>STORY_REINFORCE</Event_Type><Event_Param1>Any_Ship</Event_Param1></Event>\n"
                               " <Event Name=\"Heard\"><Event_Type>STORY_SPEECH_DONE</Event_Type><Event_Param1>LINE</Event_Param1>"
                               "<Story_Dialog>Report</Story_Dialog></Event>\n"
                               " <Event Name=\"Near\"><Event_Type>STORY_UNIT_PROXIMITY</Event_Type><Event_Param1>Sim_Mothma</Event_Param1><Event_Param2>Sim_Dummy</Event_Param2><Event_Param3>100</Event_Param3></Event>\n");
    };
    own("E", "10");
    own("Zann", "20");
    plot("Shared", ev("Pay", "CREDITS", {"100"}));
    plots("Mission", "<Active_Plot>Mission.xml</Active_Plot>");
    plot("Mission", ev("Pay", "CREDITS", {"1000"}));
    write_file(root / "Data/Scripts/Story/Shared.lua", "function Base_Definitions() ServiceRate = 0.1 end\nfunction main() while true do coroutine.yield(true) end end\n");
    files = std::make_unique<DirectoryProvider>(path_to_utf8(root));  // the provider lists the folder when made
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 7;
    cfg.story_crc = true;
    const GalacticRules rules_keep = rules();
    StoryStart st;
    st.files = files.get();
    st.plot_sets = {{pEmpire, "Story_Plots_Gal_E.xml"}, {pUnder, "Story_Plots_Gal_Zann.xml"}};
    BattleRequest req;
    req.info.kind = ConflictKind::Space;
    req.info.planet = rA;
    req.info.attacker = pEmpire;
    req.info.defender = pNeutral;
    const auto begin = [&](SimHost& host, StorySession& s, bool mission) {
        StoryBattleStart bs;
        bs.request = &req;
        bs.store = &host.start_game(ModeKind::Space).primary();
        bs.local_player = pEmpire;
        if (mission) bs.plots_file = "Story_Plots_Mission.xml";
        std::vector<std::string> diag;
        const bool ok = s.begin_battle(bs, host.frame(), &diag);
        for (const std::string& d : diag) std::printf("  battle plots diag: %s\n", d.c_str());
        return ok;
    };
    const auto start = [&](SimHost& host) {
        CHECK(host.start_galactic(rules_keep, setup()) != nullptr);
        host.tick_once();
        CHECK(host.start_story(st, nullptr) && host.story());
        return host.story();
    };
    const auto pay = [](SimHost& host, StorySession& s) {  // what each player gets when every running plot pays
        const GalacticSim& g = *host.galactic_mode()->sim();
        const float e = g.credits(pEmpire), u = g.credits(pUnder);
        s.tactical_model()->trigger_event_by_name("Pay");
        return std::pair{g.credits(pEmpire) - e, g.credits(pUnder) - u};
    };
    const std::vector<TacticalPlots> named{{pUnder, "Story_Plots_Tac_Zann.xml"}, {pEmpire, "Story_Plots_Tac_E.xml"}};
    const auto running = [](const StorySession& s) { return std::vector<TacticalPlots>(s.tactical_plots().begin(), s.tactical_plots().end()); };
    SimHost host(w.types, js, cfg);
    StorySession* ss = start(host);
    if (!ss) return;
    CHECK(begin(host, *ss, false) && ss->tactical_model());
    if (!ss->tactical_model()) return;
    CHECK(running(*ss) == named && ss->tactical_player() == pEmpire);
    CHECK(pay(host, *ss) == std::pair(110.0f, 20.0f));  // the shared plot is the Empire's
    CHECK(ss->tactical_model()->dispatch({lua::story_type::kReinforce, {.name = "Any_Ship", .owner = pUnder}}) == 1);  // "friendly" is judged by the plot's player
    StoryUiNotification spoken;
    spoken.kind = StoryUiEvent::SpeechDone;
    spoken.player = pEmpire;
    spoken.name = "LINE";
    spoken.tactical = true;
    ss->notify_ui(spoken);
    objects::ObjectStore& field = host.modes().top_tactical()->primary();
    for (const auto& [type, owner] : {std::pair{"Sim_Mothma", pEmpire}, std::pair{"Sim_Mothma", pUnder}, std::pair{"Sim_Dummy", pNeutral}})
        CHECK(spawn_at(field, w.types.resolve_name(type), owner, {}));
    ss->service(host.frame(), 1.0, false);
    size_t heard = 0;
    std::vector<std::string> near;
    for (const lua::StoryFired& f : ss->tactical_model()->fired()) {
        heard += f.event_name == "Heard" ? 1 : 0;
        if (f.event_name == "Near") near.push_back(f.plot_name);
    }
    CHECK(heard == 2);
    // Both tactical plots add to the same holocron. Their records outlive the battle and its scripts.
    CHECK(story_perception(ss, static_cast<uint32_t>(host.frame())).goal_count == 2);
    CHECK(near == std::vector<std::string>{"Tac_E.xml"});  // the local player's plots only (0x3271d0)
    size_t shared_scripts = 0;
    for (const std::string& line : {ss->log_text()})
        shared_scripts += line.find("Story_Plots_Tac_E.xml (4 plots, 1 scripts)") != std::string::npos ? 1 : 0;
    CHECK(shared_scripts == 1);
    ss->end_battle(pEmpire, host.frame());
    CHECK(host.end_game_mode());

    std::vector<TacticalPlots> with_mission = named;
    with_mission.push_back({pEmpire, "Story_Plots_Mission.xml"});
    CHECK(begin(host, *ss, true) && running(*ss) == with_mission && ss->tactical_plots_file() == "Story_Plots_Mission.xml");
    ByteWriter wr;
    ss->write(wr);
    StateHasher saved, loaded;
    ss->hash(saved);
    SimHost host2(w.types, js, cfg);
    StorySession* s2 = start(host2);
    if (!s2) return;
    ByteReader pass1(wr.bytes()), pass2(wr.bytes());
    CHECK(s2->read(pass1) && begin(host2, *s2, true) && s2->read(pass2));  // pass 1, the battle rebuilt, pass 2
    s2->hash(loaded);
    CHECK(running(*s2) == with_mission && saved.digest() == loaded.digest());
    CHECK(story_perception(s2, static_cast<uint32_t>(host2.frame())).goal_count == 2);
    CHECK(pay(host, *ss) == std::pair(1110.0f, 20.0f) && pay(host2, *s2) == std::pair(1110.0f, 20.0f));
    std::error_code ec;
    remove_all_long(root, ec);
}

// ---------------------------------------------------------------------------------------------- coverage
static void grab_tag(const std::string& t, const char* tag, std::set<std::string>& out) {
    const std::string open = std::string("<") + tag + ">", close = std::string("</") + tag + ">";
    size_t pos = 0;
    while ((pos = t.find(open, pos)) != std::string::npos) {
        const size_t b = pos + open.size(), e = t.find(close, b);
        if (e == std::string::npos) break;
        std::string v = t.substr(b, e - b);
        v.erase(0, v.find_first_not_of(" \t\r\n"));
        v.erase(v.find_last_not_of(" \t\r\n") + 1);
        for (char& c : v) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        if (!v.empty()) out.insert(v);
        pos = e;
    }
}

static void test_coverage() {
    const std::string foc = ::alamo::test::env_or_empty("ALAMO_FOC_DATA");
    const std::string eaw = ::alamo::test::env_or_empty("ALAMO_EAW_DATA");
    if (foc.empty() && eaw.empty()) {
        std::printf("  sty1 coverage: ALAMO_FOC_DATA / ALAMO_EAW_DATA unset, skipped\n");
        return;
    }
    std::set<std::string> rewards, generics;
    size_t xml_files = 0;
    auto scan_vfs = [&](const vfs::Vfs& vfs_files) {
        for (const std::string& path : vfs_files.list("Data\\XML\\*.XML")) {
            std::vector<uint8_t> bytes;
            if (!vfs_files.read(path, bytes)) continue;
            const std::string t(bytes.begin(), bytes.end());
            ++xml_files;
            if (t.find("Reward_Type") == std::string::npos && t.find("STORY_GENERIC") == std::string::npos) continue;
            grab_tag(t, "Reward_Type", rewards);
            // STORY_GENERIC events: the Event_Param1 names (listed for lane C, which owns their raising).
            size_t pos = 0;
            while ((pos = t.find("STORY_GENERIC", pos)) != std::string::npos) {
                const size_t end_ev = t.find("</Event>", pos);
                const size_t p1 = t.find("<Event_Param1>", pos);
                if (p1 != std::string::npos && end_ev != std::string::npos && p1 < end_ev) {
                    const size_t b = p1 + 14, e = t.find("</Event_Param1>", b);
                    if (e != std::string::npos) {
                        std::string v = t.substr(b, e - b);
                        for (char& c : v) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                        if (!v.empty()) generics.insert(v);
                    }
                }
                pos += 13;
            }
        }
    };
    if (!foc.empty()) {
        if (const vfs::Vfs* shared_foc = ::alamo::sim::testing::shared_sim_foc_vfs()) scan_vfs(*shared_foc);
    }
    if (!eaw.empty()) {
        vfs::VfsConfig cfg;
        cfg.foc_root = eaw;
        cfg.eaw_root = std::string();  // this game's own files only
        std::string err;
        auto vfs_files = vfs::Vfs::create(cfg, &err);
        CHECK(vfs_files != nullptr);
        if (vfs_files) scan_vfs(*vfs_files);
    }
    CHECK(xml_files > 100);
    std::printf("  sty1 coverage: %zu Reward_Type names, %zu STORY_GENERIC names in the shipped XML\n", rewards.size(), generics.size());
    size_t missing = 0;
    for (const std::string& r : rewards) {
        const StoryRewardRow* row = find_story_reward(r);
        if (!row) {
            ++missing;
            std::printf("    MISSING %s\n", r.c_str());
            continue;
        }
        CHECK(row->owner != StoryRewardOwner::Missing);  // base data uses no reward the port lacks
        const std::string_view owner = story_reward_owner_name(row->owner);
        std::printf("    %-34s %-8.*s %.*s\n", r.c_str(), static_cast<int>(owner.size()), owner.data(),
                    static_cast<int>(row->note.size()), row->note.data());
    }
    CHECK(missing == 0);
    std::printf("    STORY_GENERIC names (raised by lane C / the UI):");
    for (const std::string& g : generics) std::printf(" %s", g.c_str());
    std::printf("\n");
}

// #2521: the Game leaves read the global holocron, even for a chapter with no popup. Objectives are separate.
static void test_story_goal_clock() {
    std::unique_ptr<DirectoryProvider> files;
    TypesWorld w;
    const fs::path root = make_root("alamo_sim_story_goal_clock", files, w);
    write_file(root / "Data/XML/Story_Sty1.xml", R"(<Story>
        <Event Name="Add"><Event_Type>STORY_TRIGGER</Event_Type><Story_Dialog>Dialog</Story_Dialog>
            <Story_Tag>Goal</Story_Tag><Story_Dialog_Popup>False</Story_Dialog_Popup></Event>
        <Event Name="Done"><Event_Type>STORY_TRIGGER</Event_Type><Reward_Type>STORY_GOAL_COMPLETED</Reward_Type>
            <Reward_Param1>Goal</Reward_Param1></Event>
        <Event Name="Remove"><Event_Type>STORY_TRIGGER</Event_Type><Reward_Type>REMOVE_STORY_GOAL</Reward_Type>
            <Reward_Param1>Goal</Reward_Param1></Event>
        <Event Name="Popup"><Event_Type>STORY_TRIGGER</Event_Type><Story_Dialog>Dialog</Story_Dialog>
            <Story_Dialog_Popup>True</Story_Dialog_Popup></Event>
    </Story>)");
    std::vector<uint8_t> first;
    for (int32_t workers : {0, 4}) {
        jobs::JobSystem js(jobs::JobSystemConfig{workers});
        SimConfig cfg;
        cfg.seed = 7;
        SimHost host(w.types, js, cfg);
        const GalacticRules rules_keep = rules();
        CHECK(host.start_galactic(rules_keep, setup()));
        StoryStart st;
        st.files = files.get();
        st.plot_sets = {{pEmpire, "Story_Plots_Sty1.xml"}};
        host.tick_once();
        CHECK(host.start_story(st, nullptr) && host.story());
        if (!host.story()) return;
        StorySession& story = *host.story();
        auto& model = story.model(0);
        const auto snapshot = [&host] { return story_perception(host.story(), static_cast<uint32_t>(host.frame())); };
        CHECK(snapshot().goal_count == 0);
        host.tick_once();
        CHECK(model.trigger_event_by_name("Add") == 1);
        CHECK(snapshot().goal_count == 1 && snapshot().seconds_since_popup == 0);
        for (int i = 0; i < 90; ++i) host.tick_once();
        model.add_objective("Battle info", true);
        CHECK(model.trigger_event_by_name("Done") == 1);
        CHECK(model.holocron().size() == 1 && model.holocron().entries().front().completed);
        CHECK(snapshot().goal_count == 1 && snapshot().seconds_since_popup == 90.0f * (1.0f / 30.0f));
        CHECK(model.trigger_event_by_name("Remove") == 1 && snapshot().goal_count == 0);
        ByteWriter saved;
        story.write(saved);
        if (first.empty()) first = saved.bytes();
        CHECK(first == saved.bytes());
        CHECK(model.trigger_event_by_name("Popup") == 1 && snapshot().seconds_since_popup == 0);
        ByteReader rd(saved.bytes());
        CHECK(story.read(rd));
        CHECK(snapshot().goal_count == 0 && snapshot().seconds_since_popup == 90.0f * (1.0f / 30.0f));
    }
    std::error_code ec;
    remove_all_long(root, ec);
}

// the story ledger. Every name of retail's Reward_Type enum has a row; every row is a retail name or a Retail
// (ignored) one; the Missing rows are exactly the not-yet-implemented rewards (the list only shrinks: mcx6). Events: one
// row per retail event type, codes unique.
static void test_story_ledger() {
    size_t retail = 0, missing = 0;
    for (const RetailStoryReward& r : retail_story_rewards()) {
        ++retail;
        const StoryRewardRow* row = find_story_reward(r.name);
        if (!row) std::printf("    retail reward without a ledger row: %.*s\n", static_cast<int>(r.name.size()), r.name.data());
        CHECK(row != nullptr);
    }
    CHECK(retail == 140);
    for (const StoryRewardRow& row : story_reward_table()) {
        if (row.owner == StoryRewardOwner::Missing) ++missing;
        if (row.owner != StoryRewardOwner::Retail) CHECK(find_retail_story_reward(row.name) != nullptr);
    }
    CHECK(missing == 0);  // every retail reward is implemented (the list started at 18, docs/MODS.md "Story ledger")
    CHECK(find_story_reward("SWITCH_SIDES") && find_story_reward("SWITCH_SIDES")->owner == StoryRewardOwner::Session);
    CHECK(find_story_reward("INFORMATION") && find_story_reward("INFORMATION")->owner == StoryRewardOwner::Retail);
    for (const char* ui : {"SFX", "FLASH_TERRAIN", "FLASH_UNIT", "DUAL_FLASH"})
        CHECK(find_story_reward(ui) && find_story_reward(ui)->owner == StoryRewardOwner::Ui);
    CHECK(find_story_reward("ENABLE_OVERWHELMING_ODDS") && find_story_reward("ENABLE_OVERWHELMING_ODDS")->owner == StoryRewardOwner::Retail);
    CHECK(find_retail_story_reward("no_such_reward") == nullptr && find_retail_story_reward("credits") != nullptr);
    const auto event_types = lua::story_event_types();
    std::set<uint8_t> codes;
    for (const lua::StoryEventInfo* e : event_types) CHECK(codes.insert(e->code).second);
    CHECK(event_types.size() == 60);
    const lua::StoryEventInfo* win = lua::find_story_event_type("story_win_battles");
    CHECK(win && win->support == lua::StorySupport::Full && win->note.empty());  // the orbit record
    for (const lua::StoryEventInfo* e : event_types) CHECK(e->support != lua::StorySupport::Partial);
    const lua::StoryEventInfo* inc = lua::find_story_event_type("STORY_CORRUPTION_INCREASED");
    CHECK(inc && inc->support == lua::StorySupport::Retail);
    std::printf("  story ledger: %zu retail rewards, %zu missing; %zu event types\n", retail, missing, event_types.size());
}

// #151: the story save records and their one field list each (src/story_session_records.hpp). The save bytes are the
// ones write() put before #151 (story saves v8 / v9 load unchanged); the CRC reads the same fields in the same order
// and widths; each field reaches the save, each hashed one the CRC, a save-only one leaves the CRC alone; a record
// round-trips.
static void test_story_records_151() {
    namespace io = alamo::sim::save_io;
    namespace rec = alamo::sim::story_records;
    auto save = [](const auto& x) {
        ByteWriter w;
        io::Out a(w);
        rec::visit(a, x);
        return w.bytes();
    };
    auto crc = [](const auto& x) {
        StateHasher h;
        io::Hash a(h);
        rec::visit(a, x);
        return h.digest();
    };
    auto round_trip = [&save](const auto& x) {
        const std::vector<uint8_t> bytes = save(x);
        ByteReader r(bytes);
        io::In a(r);
        std::remove_cvref_t<decltype(x)> back;
        rec::visit(a, back);
        return r.ok() && r.done() && back == x;
    };
    {  // a plot definition edit: every field saved and hashed
        const StorySession::DefinitionEdit e{1, 3, "PLACEHOLDER_X", "PlanetD", true};
        ByteWriter pin;
        pin.u8(1).u32(3).str("PLACEHOLDER_X").str("PlanetD").boolean(true);
        CHECK(save(e) == pin.bytes());
        StateHasher want;
        want.u8(1);
        want.u32(3);
        want.str("PLACEHOLDER_X");
        want.str("PlanetD");
        want.boolean(true);
        CHECK(crc(e) == want.digest());
        CHECK(round_trip(e));
        auto changed = [&](auto edit) {
            StorySession::DefinitionEdit x = e;
            edit(x);
            CHECK(save(x) != save(e) && crc(x) != crc(e) && round_trip(x));
        };
        changed([](auto& x) { x.kind = 0; });
        changed([](auto& x) { x.set = 4; });
        changed([](auto& x) { x.a = "PLACEHOLDER_Y"; });
        changed([](auto& x) { x.b = "PlanetE"; });
        changed([](auto& x) { x.tactical = false; });
    }
    {  // a plot set's fields: identity numbers and poll state hashed; file, counts and fired-log cursor saved only
        const rec::PlotSetFields s{2, 5, "Story_Plots_Sty1.xml", 7, 3, true, 1250.5f, 11};
        ByteWriter pin;
        pin.i32(2).u32(5).str("Story_Plots_Sty1.xml").u32(7).u32(3).boolean(true).f32(1250.5f).u64(11);
        CHECK(save(s) == pin.bytes());
        StateHasher want;
        want.i32(2);
        want.u32(5);
        want.boolean(true);
        want.f32(1250.5f);
        CHECK(crc(s) == want.digest());
        CHECK(round_trip(s));
        auto changed = [&](auto edit, bool hashed) {
            rec::PlotSetFields x = s;
            edit(x);
            CHECK(save(x) != save(s) && (crc(x) != crc(s)) == hashed && round_trip(x));
        };
        changed([](auto& x) { x.player = 1; }, true);
        changed([](auto& x) { x.number = 6; }, true);
        changed([](auto& x) { x.credits_seen = false; }, true);
        changed([](auto& x) { x.last_credits = 10.0f; }, true);
        changed([](auto& x) { x.file = "Story_Plots_Other.xml"; }, false);
        changed([](auto& x) { x.plot_count = 8; }, false);
        changed([](auto& x) { x.script_count = 4; }, false);
        changed([](auto& x) { x.fired_seen = 12; }, false);
    }
    std::printf("  story records: definition edit and plot set field lists ok\n");
}

// mcx4 t09 (legacy docs/re/MCX4_GAL2_RE_ANSWERS.md Q5): the sandbox plot's spawner objectives in a campaign land battle. At story
// time 2 s each spawner type hostile to the local player with an Enemy_Spawn_Text gets its CHECK_DESTROYED /
// STORY_TRIGGER pair; once no live spawner of the type is left, Indigenous_Spawn_Destruction_Reward goes to the local
// player, once per type. A type without the text and every space battle pay nothing.
// ledger: verifies GameConstants.Indigenous_Spawn_Destruction_Reward
static void test_sandbox_spawner_reward() {
    std::unique_ptr<DirectoryProvider> files;
    TypesWorld w;
    const fs::path root = make_root("alamo_sim_story_rewards_sandbox", files, w);
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 7;
    GalacticRules r = rules();
    r.constants.indigenous_spawn_destruction_reward = 500;
    StoryStart st;
    st.files = files.get();
    st.plot_sets = {{pEmpire, "Story_Plots_Sty1.xml"}};
    const objects::TypeIndex hut = w.types.resolve_name("Sim_Hut"), den = w.types.resolve_name("Sim_Den"),
                             mute = w.types.resolve_name("Sim_Mute");
    CHECK(hut != objects::kNone && den != objects::kNone && mute != objects::kNone);
    for (const bool space : {false, true}) {
        SimHost host(w.types, js, cfg);
        GalacticSetup su = setup();
        su.players[0].credits = 100.0f;
        GalacticSim* gs = host.start_galactic(r, su);
        CHECK(gs != nullptr);
        if (!gs) return;
        host.tick_once();
        CHECK(host.start_story(st, nullptr) && host.story());
        StorySession* ss = host.story();
        if (!ss) return;
        BattleRequest req;
        req.info.kind = space ? ConflictKind::Space : ConflictKind::Land;
        req.info.planet = rD;
        req.info.attacker = pEmpire;
        req.info.defender = pUnder;
        GameMode& mode = host.start_game(space ? ModeKind::Space : ModeKind::Land);
        objects::ObjectStore& ts = mode.primary();
        const objects::ObjectHandle h1 = spawn_at(ts, hut, pUnder, {0, 0, 0}), h2 = spawn_at(ts, hut, pUnder, {50, 0, 0});
        const objects::ObjectHandle d1 = spawn_at(ts, den, pUnder, {100, 0, 0}), m1 = spawn_at(ts, mute, pUnder, {150, 0, 0});
        StoryBattleStart bs;
        bs.request = &req;
        bs.store = &ts;
        bs.local_player = pEmpire;
        std::vector<std::string> diag;
        ss->begin_battle(bs, host.frame(), &diag);
        const auto run = [&host](int n) {
            for (int i = 0; i < n; ++i) host.tick_once();
        };
        const auto credits = [gs] { return static_cast<double>(gs->credits(pEmpire)); };
        run(70);  // past story time 2 s: the objectives exist
        const double c0 = credits();
        ts.destroy(h1);
        run(3);
        const double c1 = credits();  // one Sim_Hut lives on
        ts.destroy(h2);
        run(3);
        const double c2 = credits();
        ByteWriter saved;  // mid-battle save: Sim_Hut paid, Sim_Den / Sim_Mute alive (story save v9 keeps the objectives)
        ss->write(saved);
        ts.destroy(d1);
        run(3);
        const double c3 = credits();
        ts.destroy(m1);
        run(3);
        const double c4 = credits();
        std::printf("  mcx4 sandbox spawners (%s): +%.0f +%.0f +%.0f +%.0f\n", space ? "space" : "land", c1 - c0, c2 - c1, c3 - c2,
                    c4 - c3);
        if (space) {
            CHECK(c4 == c0);
        } else {
            CHECK(c1 == c0 && c2 - c1 == 500.0 && c3 - c2 == 500.0 && c4 == c3);  // once per type; Sim_Mute has no text
        }
        ss->end_battle(pEmpire, host.frame());
        CHECK(host.end_game_mode());
        if (space) continue;
        // The save loads (pass 1, the battle rebuilt, pass 2): the restored objectives pay Sim_Den once and Sim_Hut never
        // again.
        SimHost host2(w.types, js, cfg);
        GalacticSim* gs2 = host2.start_galactic(r, su);
        CHECK(gs2 != nullptr);
        if (!gs2) return;
        host2.tick_once();
        CHECK(host2.start_story(st, nullptr) && host2.story());
        StorySession* s2 = host2.story();
        if (!s2) return;
        ByteReader pass1(saved.bytes());
        CHECK(s2->read(pass1));
        GameMode& mode2 = host2.start_game(ModeKind::Land);
        objects::ObjectStore& ts2 = mode2.primary();
        const objects::ObjectHandle d2 = spawn_at(ts2, den, pUnder, {100, 0, 0});
        spawn_at(ts2, mute, pUnder, {150, 0, 0});
        StoryBattleStart bs2 = bs;
        bs2.store = &ts2;
        s2->begin_battle(bs2, host2.frame(), &diag);
        ByteReader pass2(saved.bytes());
        CHECK(s2->read(pass2));
        const auto run2 = [&host2](int n) {
            for (int i = 0; i < n; ++i) host2.tick_once();
        };
        run2(3);
        const double r0 = static_cast<double>(gs2->credits(pEmpire));
        ts2.destroy(d2);
        run2(3);
        const double r1 = static_cast<double>(gs2->credits(pEmpire));
        std::printf("  mcx4 sandbox spawners after load: +%.0f then +%.0f\n", r0 - 100.0, r1 - r0);
        CHECK(r0 == 100.0 && r1 - r0 == 500.0);
        s2->end_battle(pEmpire, host2.frame());
        CHECK(host2.end_game_mode());
    }
    std::error_code ec;
    remove_all_long(root, ec);
}

// The events of retail SANDBOX_STANDARD.XML that objectives 1 / 3 / 4 use (same names, types, prereqs, empty params).
static const char* kSandboxStandard = R"(<Story>
 <Event Name="Sandbox_Objective_Display"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>0</Event_Param1><Reward_Type>ENABLE_OBJECTIVE_DISPLAY</Reward_Type></Event>
 <Event Name="Sandbox_Set_Sandbox_Objectives"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>2</Event_Param1><Reward_Type>SET_SANDBOX_OBJECTIVES</Reward_Type></Event>
 <Event Name="Sandbox_Objective_1"><Event_Type>STORY_TRIGGER</Event_Type><Reward_Type>ADD_OBJECTIVE</Reward_Type><Reward_Param1></Reward_Param1><Prereq>Sandbox_Set_Sandbox_Objectives</Prereq></Event>
 <Event Name="Sandbox_Objective_1_Complete"><Event_Type>STORY_VICTORY</Event_Type><Event_Param1></Event_Param1><Reward_Type>OBJECTIVE_COMPLETE</Reward_Type><Reward_Param1></Reward_Param1><Prereq>Sandbox_Objective_1</Prereq></Event>
 <Event Name="Sandbox_Objective_3_Enable"><Event_Type>STORY_TRIGGER</Event_Type></Event>
 <Event Name="Sandbox_Objective_3"><Event_Type>STORY_TRIGGER</Event_Type><Reward_Type>ADD_OBJECTIVE</Reward_Type><Reward_Param1></Reward_Param1><Prereq>Sandbox_Objective_1 Sandbox_Objective_3_Enable</Prereq></Event>
 <Event Name="Sandbox_Objective_3_Complete"><Event_Type>STORY_TRIGGER</Event_Type><Event_Param1></Event_Param1><Reward_Type>OBJECTIVE_COMPLETE</Reward_Type><Reward_Param1></Reward_Param1><Prereq>Sandbox_Objective_3 Sandbox_Objective_1_Complete</Prereq></Event>
 <Event Name="Sandbox_Objective_3_Failed"><Event_Type>STORY_TACTICAL_DESTROY</Event_Type><Event_Param1></Event_Param1><Event_Param3></Event_Param3><Reward_Type>OBJECTIVE_FAILED</Reward_Type><Reward_Param1></Reward_Param1><Prereq>Sandbox_Objective_3</Prereq></Event>
 <Event Name="Sandbox_Objective_4_Enable"><Event_Type>STORY_TRIGGER</Event_Type></Event>
 <Event Name="Sandbox_Objective_4"><Event_Type>STORY_TRIGGER</Event_Type><Reward_Type>ADD_OBJECTIVE</Reward_Type><Reward_Param1></Reward_Param1><Prereq>Sandbox_Objective_1 Sandbox_Objective_4_Enable</Prereq></Event>
 <Event Name="Sandbox_Objective_4_Complete"><Event_Type>STORY_TACTICAL_DESTROY</Event_Type><Event_Param1></Event_Param1><Event_Param3></Event_Param3><Reward_Type>OBJECTIVE_COMPLETE</Reward_Type><Reward_Param1></Reward_Param1><Prereq>Sandbox_Objective_4</Prereq></Event>
</Story>
)";

// #1214 (SET_SANDBOX_OBJECTIVES 0x32bd10): a campaign battle that is not the story's linked one loads sandbox_standard.xml
// as a tactical plot (space and land). At story time 2 s objective 1 is TEXT_TACTICAL_PRIMARY_<LAND|SPACE>_<ATTACK|DEFEND>;
// with a side leader present, objective 3 protects the local side's leader when the opponent has a
// Galactic_Kill_Enemy_Leader condition, objective 4 asks to kill the enemy leaders present. The local player is the
// Empire (Evil_Side_Name), the opponent the Underworld. Cases:
//  A land, opponent with Kill_Enemy_Leader, Palpatine and Tyber present: LAND_ATTACK, PROTECT_EVIL_LEADER,
//    KILL_CORRUPT_LEADER; a mid-battle save keeps the filled-in events; Tyber's death completes objective 4 and
//    Palpatine's fails objective 3.
//  B space, no Kill_Enemy_Leader, Mothma present: SPACE_ATTACK, no protect objective, KILL_EVIL_LEADER (sic).
//  C land, Mothma only (the good leader is never looked for on land): objective 1 only.
// The land cases also list TEXT_TACTICAL_PLANETARY_CREDIT_BONUS (battle info, test_sandbox_objective_lines_1239): D is not
// the Empire's.
// ledger: verifies GameConstants.Good_Side_Leader_Name
// ledger: verifies GameConstants.Evil_Side_Leader_Name
// ledger: verifies GameConstants.Corrupt_Side_Leader_Name
static void test_sandbox_leader_objectives_1214() {
    std::unique_ptr<DirectoryProvider> files;
    TypesWorld w;
    const fs::path root = make_root("alamo_sim_story_rewards_sandbox_1214", files, w);
    write_file(root / "Data/XML/SANDBOX_STANDARD.XML", kSandboxStandard);
    files = std::make_unique<DirectoryProvider>(path_to_utf8(root));
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 7;
    GalacticRules r = rules();
    r.constants.good_side_name = "REBEL";
    r.constants.evil_side_name = "EMPIRE";
    r.constants.corrupt_side_name = "UNDERWORLD";
    r.constants.good_side_leader_name = "Sim_Mothma";
    r.constants.evil_side_leader_name = "Sim_Palpatine";
    r.constants.corrupt_side_leader_names = {"Sim_Tyber", "Sim_Tyber_Team"};
    StoryStart st;
    st.files = files.get();
    st.plot_sets = {{pEmpire, "Story_Plots_Sty1.xml"}};
    const objects::TypeIndex mothma = w.types.resolve_name("Sim_Mothma"), palpatine = w.types.resolve_name("Sim_Palpatine"),
                             tyber = w.types.resolve_name("Sim_Tyber");
    CHECK(mothma != objects::kNone && palpatine != objects::kNone && tyber != objects::kNone);
    const auto state_of = [](const lua::StoryModel* m, const char* text) {
        if (!m) return -1;
        for (const lua::StoryObjective& o : m->objectives())
            if (o.text == text) return static_cast<int>(o.state);
        return -1;  // absent
    };
    const auto texts = [](const lua::StoryModel* m) {
        std::string s;
        if (m)
            for (const lua::StoryObjective& o : m->objectives()) s += (s.empty() ? "" : ", ") + o.text + "=" + std::to_string(int(o.state));
        return s;
    };
    constexpr int kActive = 0, kComplete = 1, kFailed = 2;
    for (int c = 0; c < 3; ++c) {
        const bool space = c == 1;
        GalacticSetup su = setup();
        if (c == 0) su.victory.ai.conditions = {VictoryCondition::KillEnemyLeader};  // the Underworld (AI side)
        SimHost host(w.types, js, cfg);
        GalacticSim* gs = host.start_galactic(r, su);
        CHECK(gs != nullptr);
        if (!gs) return;
        host.tick_once();
        CHECK(host.start_story(st, nullptr) && host.story());
        StorySession* ss = host.story();
        if (!ss) return;
        BattleRequest req;
        req.info.kind = space ? ConflictKind::Space : ConflictKind::Land;
        req.info.planet = rD;
        req.info.attacker = pEmpire;
        req.info.defender = pUnder;
        GameMode& mode = host.start_game(space ? ModeKind::Space : ModeKind::Land);
        objects::ObjectStore& ts = mode.primary();
        if (c == 0) {
            spawn_at(ts, palpatine, pEmpire, {0, 0, 0});
            spawn_at(ts, tyber, pUnder, {50, 0, 0});
        } else {
            spawn_at(ts, mothma, pUnder, {0, 0, 0});
        }
        StoryBattleStart bs;
        bs.request = &req;
        bs.store = &ts;
        bs.local_player = pEmpire;
        std::vector<std::string> diag;
        CHECK(ss->begin_battle(bs, host.frame(), &diag) && ss->tactical_model());
        const auto run = [&host](int n) {
            for (int i = 0; i < n; ++i) host.tick_once();
        };
        run(70);  // past story time 2 s
        const lua::StoryModel* m = ss->tactical_model();
        std::printf("  #1214 sandbox leaders case %c: %s\n", 'A' + c, texts(m).c_str());
        const char* win = space ? "TEXT_TACTICAL_PRIMARY_SPACE_ATTACK" : "TEXT_TACTICAL_PRIMARY_LAND_ATTACK";
        CHECK(state_of(m, win) == kActive);
        if (c == 1) {
            CHECK(m && m->objectives().size() == 2 && state_of(m, "TEXT_TACTICAL_PRIMARY_KILL_EVIL_LEADER") == kActive);
        } else if (c == 2) {
            CHECK(m && m->objectives().size() == 2 && state_of(m, "TEXT_TACTICAL_PLANETARY_CREDIT_BONUS") == kActive);
        } else {
            CHECK(m && m->objectives().size() == 4 && state_of(m, "TEXT_TACTICAL_PRIMARY_PROTECT_EVIL_LEADER") == kActive &&
                  state_of(m, "TEXT_TACTICAL_PRIMARY_KILL_CORRUPT_LEADER") == kActive);
            ByteWriter saved;  // mid-battle save: the filled-in parameters travel with the plot (story save v11)
            ss->write(saved);
            // The save loads (pass 1, the battle rebuilt, pass 2), then the leaders die there.
            SimHost host2(w.types, js, cfg);
            GalacticSim* gs2 = host2.start_galactic(r, su);
            CHECK(gs2 != nullptr);
            if (!gs2) return;
            host2.tick_once();
            CHECK(host2.start_story(st, nullptr) && host2.story());
            StorySession* s2 = host2.story();
            if (!s2) return;
            ByteReader pass1(saved.bytes());
            CHECK(s2->read(pass1));
            GameMode& mode2 = host2.start_game(ModeKind::Land);
            objects::ObjectStore& ts2 = mode2.primary();
            const objects::ObjectHandle hp2 = spawn_at(ts2, palpatine, pEmpire, {0, 0, 0});
            const objects::ObjectHandle ht2 = spawn_at(ts2, tyber, pUnder, {50, 0, 0});
            StoryBattleStart bs2 = bs;
            bs2.store = &ts2;
            CHECK(s2->begin_battle(bs2, host2.frame(), &diag));
            ByteReader pass2(saved.bytes());
            CHECK(s2->read(pass2));
            const auto run2 = [&host2](int n) {
                for (int i = 0; i < n; ++i) host2.tick_once();
            };
            run2(3);
            const lua::StoryModel* m2 = s2->tactical_model();
            CHECK(m2 && m2->objectives().size() == 4);
            s2->notify_tactical({TacticalStoryEvent::Destroyed, ts2.id(ht2), 0, -1, "", -1.0});
            ts2.destroy(ht2);
            run2(3);
            const int kill_after_load = state_of(m2, "TEXT_TACTICAL_PRIMARY_KILL_CORRUPT_LEADER");
            s2->notify_tactical({TacticalStoryEvent::Destroyed, ts2.id(hp2), 0, -1, "", -1.0});
            ts2.destroy(hp2);
            run2(3);
            const int protect_after_load = state_of(m2, "TEXT_TACTICAL_PRIMARY_PROTECT_EVIL_LEADER");
            std::printf("  #1214 after load: %s\n", texts(m2).c_str());
            CHECK(kill_after_load == kComplete && protect_after_load == kFailed);
            s2->end_battle(pEmpire, host2.frame());
            CHECK(host2.end_game_mode());
        }
        ss->end_battle(pEmpire, host.frame());
        CHECK(host.end_game_mode());
    }
    std::error_code ec;
    remove_all_long(root, ec);
}

// #1239 (0x329530 / 0x32bd10 [H]): the map's secondary structure (the last Map_Load_Spawn_Table pick) picks the land
// sandbox plot when the local player is not the planet owner (the defender), and fills its objective 2: the type's
// Secondary_Objective text, completed by capturing a CAPTURE_POINT structure (sandbox_land_capture.xml) or destroying
// any other (sandbox_land_destroy.xml). The local player is the Empire. Cases:
//  A land attack, Sim_Outfitter (CAPTURE_POINT): sandbox_land_capture.xml, objective 2 active, _2_Complete's params are
//    the type name and the local faction.
//  B land attack, Sim_Prison: sandbox_land_destroy.xml, objective 2 active and completed by the structure's death.
//  C space, Sim_Outfitter: sandbox_standard.xml, objective 1 only.
//  D land defence (the Empire owns the planet), Sim_Prison: sandbox_standard.xml, objective 1 only.
// The land cases also list TEXT_TACTICAL_PLANETARY_CREDIT_BONUS (battle info, test_sandbox_objective_lines_1239): D's
// owner in the galaxy is the Underworld.
// ledger: verifies GameObjectType.Secondary_Objective
static void test_sandbox_objective_2_1239() {
    std::unique_ptr<DirectoryProvider> files;
    TypesWorld w;
    const fs::path root = make_root("alamo_sim_story_rewards_sandbox_1239", files, w);
    const std::string standard = kSandboxStandard;
    const auto with_objective_2 = [&standard](const char* complete_type, const char* complete_params) {
        const std::string objective_2 = std::string(
            " <Event Name=\"Sandbox_Objective_2\"><Event_Type>STORY_TRIGGER</Event_Type><Reward_Type>ADD_OBJECTIVE</Reward_Type>"
            "<Reward_Param1></Reward_Param1><Prereq>Sandbox_Objective_1</Prereq></Event>\n"
            " <Event Name=\"Sandbox_Objective_2_Complete\"><Event_Type>") + complete_type + "</Event_Type>" + complete_params +
            "<Reward_Type>OBJECTIVE_COMPLETE</Reward_Type><Reward_Param1></Reward_Param1><Prereq>Sandbox_Objective_2</Prereq></Event>\n";
        const size_t at = standard.find(" <Event Name=\"Sandbox_Objective_3_Enable\">");
        return standard.substr(0, at) + objective_2 + standard.substr(at);
    };
    write_file(root / "Data/XML/SANDBOX_STANDARD.XML", standard);
    write_file(root / "Data/XML/SANDBOX_LAND_CAPTURE.XML",
               with_objective_2("STORY_CAPTURE_STRUCTURE", "<Event_Param1></Event_Param1><Event_Param2></Event_Param2>"));
    write_file(root / "Data/XML/SANDBOX_LAND_DESTROY.XML",
               with_objective_2("STORY_TACTICAL_DESTROY", "<Event_Param1></Event_Param1><Event_Param3></Event_Param3>"));
    files = std::make_unique<DirectoryProvider>(path_to_utf8(root));
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 7;
    const GalacticRules r = rules();
    StoryStart st;
    st.files = files.get();
    st.plot_sets = {{pEmpire, "Story_Plots_Sty1.xml"}};
    const objects::TypeIndex outfitter = w.types.resolve_name("Sim_Outfitter"), prison = w.types.resolve_name("Sim_Prison");
    CHECK(outfitter != objects::kNone && prison != objects::kNone);
    const auto state_of = [](const lua::StoryModel* m, const char* text) {
        if (!m) return -1;
        for (const lua::StoryObjective& o : m->objectives())
            if (o.text == text) return static_cast<int>(o.state);
        return -1;  // absent
    };
    const auto event_param = [](const lua::StoryModel* m, std::string_view plot, const char* event, size_t i) {
        if (!m) return std::string("<no model>");
        for (uint32_t p = 0; p < m->plot_count(); ++p) {
            if (m->plot(p).name != plot) continue;
            const uint32_t e = m->find_event(p, event);
            if (e == UINT32_MAX) return std::string("<no event>");
            const std::vector<lua::StoryParam>& v = m->plot(p).events[e].event_params;
            return i < v.size() ? v[i].text : std::string();
        }
        return std::string("<no plot>");
    };
    constexpr int kActive = 0, kComplete = 1;
    for (int c = 0; c < 4; ++c) {
        const bool space = c == 2;
        SimHost host(w.types, js, cfg);
        GalacticSim* gs = host.start_galactic(r, setup());
        CHECK(gs != nullptr);
        if (!gs) return;
        host.tick_once();
        CHECK(host.start_story(st, nullptr) && host.story());
        StorySession* ss = host.story();
        if (!ss) return;
        BattleRequest req;
        req.info.kind = space ? ConflictKind::Space : ConflictKind::Land;
        req.info.planet = rD;
        req.info.attacker = c == 3 ? pUnder : pEmpire;
        req.info.defender = c == 3 ? pEmpire : pUnder;
        GameMode& mode = host.start_game(space ? ModeKind::Space : ModeKind::Land);
        objects::ObjectStore& ts = mode.primary();
        const objects::TypeIndex sec = (c == 0 || c == 2) ? outfitter : prison;
        const objects::ObjectHandle hs = spawn_at(ts, sec, pUnder, {0, 0, 0});
        StoryBattleStart bs;
        bs.request = &req;
        bs.store = &ts;
        bs.local_player = pEmpire;
        bs.map_secondary_type = sec;
        std::vector<std::string> diag;
        CHECK(ss->begin_battle(bs, host.frame(), &diag) && ss->tactical_model());
        const auto run = [&host](int n) {
            for (int i = 0; i < n; ++i) host.tick_once();
        };
        run(70);  // past story time 2 s
        const lua::StoryModel* m = ss->tactical_model();
        std::string list;
        if (m)
            for (const lua::StoryObjective& o : m->objectives()) list += (list.empty() ? "" : ", ") + o.text;
        std::printf("  #1239 sandbox objective 2 case %c: %s\n", 'A' + c, list.c_str());
        if (c == 0) {
            CHECK(m && m->objectives().size() == 3 && state_of(m, "TEXT_TACTICAL_PRIMARY_LAND_ATTACK") == kActive &&
                  state_of(m, "TEXT_SIM_SECONDARY_CAPTURE") == kActive);
            CHECK(event_param(m, "sandbox_land_capture.xml", "Sandbox_Objective_2_Complete", 0) == "Sim_Outfitter");
            CHECK(!event_param(m, "sandbox_land_capture.xml", "Sandbox_Objective_2_Complete", 1).empty() &&
                  event_param(m, "sandbox_land_capture.xml", "Sandbox_Objective_2_Complete", 2).empty());
        } else if (c == 1) {
            CHECK(m && m->objectives().size() == 3 && state_of(m, "TEXT_SIM_SECONDARY_DESTROY") == kActive);
            CHECK(event_param(m, "sandbox_land_destroy.xml", "Sandbox_Objective_2_Complete", 0) == "Sim_Prison" &&
                  event_param(m, "sandbox_land_destroy.xml", "Sandbox_Objective_2_Complete", 2) == "1");
            ss->notify_tactical({TacticalStoryEvent::Destroyed, ts.id(hs), 0, -1, "", -1.0});
            ts.destroy(hs);
            run(3);
            CHECK(state_of(m, "TEXT_SIM_SECONDARY_DESTROY") == kComplete);
        } else {
            const char* win = space ? "TEXT_TACTICAL_PRIMARY_SPACE_ATTACK" : "TEXT_TACTICAL_PRIMARY_LAND_DEFEND";
            CHECK(m && m->objectives().size() == (space ? 1u : 2u) && state_of(m, win) == kActive);
            CHECK(event_param(m, "sandbox_standard.xml", "Sandbox_Objective_2_Complete", 0) == "<no event>");
        }
        ss->end_battle(pEmpire, host.frame());
        CHECK(host.end_game_mode());
    }
    std::error_code ec;
    remove_all_long(root, ec);
}

// #1239 (0x32bd10, decompiled.c 560945-561055 [H]; the index [M]): at story time 2 s of a campaign land battle the
// sandbox adds its objective-list lines through 0x326460: TEXT_TACTICAL_PLANETARY_CREDIT_BONUS (battle info) when the
// planet's owner is not the local player and the local player was not paid that planet type's capture bonus, then per
// first spawner of each type its Friendly_Spawn_Text (allied, battle info) or Enemy_Spawn_Text (enemy, a numbered
// objective), entry [local faction index] clamped to the last. Sim_Lair is the Underworld's, Sim_Camp the Empire's.
//  A the Empire (faction 0) attacks D (the Underworld's): the credit line, TEXT_LAIR_E0 numbered, TEXT_CAMP_F0 info.
//  B the Underworld (faction 1, the human player) defends D: no credit line, TEXT_LAIR_F1 info, TEXT_CAMP_E0 numbered
//    (one entry: the clamp).
//  C as A after the Empire was paid D's planet type: no credit line.
// ledger: verifies GameObjectType.Friendly_Spawn_Text
static void test_sandbox_objective_lines_1239() {
    std::unique_ptr<DirectoryProvider> files;
    TypesWorld w;
    const fs::path root = make_root("alamo_sim_story_rewards_lines_1239", files, w);
    write_file(root / "Data/XML/SANDBOX_STANDARD.XML", kSandboxStandard);
    files = std::make_unique<DirectoryProvider>(path_to_utf8(root));
    jobs::JobSystem js(jobs::JobSystemConfig{0});
    SimConfig cfg;
    cfg.seed = 7;
    const GalacticRules r = rules();
    StoryStart st;
    st.files = files.get();
    st.plot_sets = {{pEmpire, "Story_Plots_Sty1.xml"}};
    const objects::TypeIndex lair = w.types.resolve_name("Sim_Lair"), camp = w.types.resolve_name("Sim_Camp");
    CHECK(lair != objects::kNone && camp != objects::kNone);
    // the line's section: 1 battle info, 0 numbered, -1 absent
    const auto info_of = [](const lua::StoryModel* m, const char* text) {
        if (!m) return -1;
        for (const lua::StoryObjective& o : m->objectives())
            if (o.text == text) return o.battle_info ? 1 : 0;
        return -1;
    };
    for (int c = 0; c < 3; ++c) {
        const bool under = c == 1;
        GalacticSetup su = setup();
        su.players[0].human = !under;
        su.players[1].human = under;
        su.players[1].ai = !under;
        SimHost host(w.types, js, cfg);
        GalacticSim* gs = host.start_galactic(r, su);
        CHECK(gs != nullptr);
        if (!gs) return;
        const int32_t local = under ? pUnder : pEmpire;
        CHECK(gs->local_player() == local && gs->planets()[rD].owner == pUnder);
        if (c == 2) {
            // the Empire takes D and loses it again: its capture bonus for D's type is paid
            CHECK(gs->change_owner(gs->planets()[rD].object, pEmpire) && gs->change_owner(gs->planets()[rD].object, pUnder));
            const std::vector<uint32_t>& paid = gs->players()[pEmpire].capture_bonus_types;
            CHECK(paid.size() == 1 && paid[0] == gs->planets()[rD].type && gs->planets()[rD].owner == pUnder);
        }
        host.tick_once();
        CHECK(host.start_story(st, nullptr) && host.story());
        StorySession* ss = host.story();
        if (!ss) return;
        BattleRequest req;
        req.info.kind = ConflictKind::Land;
        req.info.planet = rD;
        req.info.attacker = pEmpire;
        req.info.defender = pUnder;
        GameMode& mode = host.start_game(ModeKind::Land);
        objects::ObjectStore& ts = mode.primary();
        spawn_at(ts, lair, pUnder, {0, 0, 0});
        spawn_at(ts, lair, pUnder, {40, 0, 0});  // the second of a type adds nothing
        spawn_at(ts, camp, pEmpire, {80, 0, 0});
        StoryBattleStart bs;
        bs.request = &req;
        bs.store = &ts;
        bs.local_player = local;
        // #1347: the weather line - A the host's rain text, B the clear record's none, C no host hook
        if (c == 0) ss->set_weather_objective_hook([] { return std::string("TEXT_TACTICAL_WEATHER_OBJECTIVE_RAIN"); });
        else if (c == 1) ss->set_weather_objective_hook([] { return std::string(); });
        else ss->set_weather_objective_hook({});
        std::vector<std::string> diag;
        CHECK(ss->begin_battle(bs, host.frame(), &diag) && ss->tactical_model());
        for (int i = 0; i < 70; ++i) host.tick_once();  // past story time 2 s
        const lua::StoryModel* m = ss->tactical_model();
        if (c == 0 && m) {  // battle info, added before the credit-bonus and spawn-text lines
            size_t wi = SIZE_MAX, ci = SIZE_MAX;
            for (size_t i = 0; i < m->objectives().size(); ++i) {
                if (m->objectives()[i].text == "TEXT_TACTICAL_WEATHER_OBJECTIVE_RAIN") wi = i;
                if (m->objectives()[i].text == "TEXT_TACTICAL_PLANETARY_CREDIT_BONUS") ci = i;
            }
            CHECK(wi != SIZE_MAX && ci != SIZE_MAX && wi < ci && m->objectives()[wi].battle_info);
        } else
            CHECK(info_of(m, "TEXT_TACTICAL_WEATHER_OBJECTIVE_RAIN") == -1);
        std::string list;
        if (m)
            for (const lua::StoryObjective& o : m->objectives()) list += (list.empty() ? "" : ", ") + o.text + (o.battle_info ? "(i)" : "");
        std::printf("  #1239 objective lines case %c: %s\n", 'A' + c, list.c_str());
        const int credit = info_of(m, "TEXT_TACTICAL_PLANETARY_CREDIT_BONUS");
        if (c == 1) {
            CHECK(credit == -1 && info_of(m, "TEXT_LAIR_F1") == 1 && info_of(m, "TEXT_CAMP_E0") == 0);
            CHECK(info_of(m, "TEXT_LAIR_F0") == -1 && info_of(m, "TEXT_LAIR_E0") == -1 && info_of(m, "TEXT_CAMP_F1") == -1);
        } else {
            CHECK(credit == (c == 0 ? 1 : -1));
            CHECK(info_of(m, "TEXT_LAIR_E0") == 0 && info_of(m, "TEXT_CAMP_F0") == 1);
            CHECK(info_of(m, "TEXT_LAIR_E1") == -1 && info_of(m, "TEXT_LAIR_F0") == -1 && info_of(m, "TEXT_CAMP_F1") == -1);
        }
        ss->end_battle(local, host.frame());
        CHECK(host.end_game_mode());
    }
    std::error_code ec;
    remove_all_long(root, ec);
}

}  // namespace
}  // namespace story_test

ALAMO_TEST_MAIN("alamo_sim_story_rewards_tests") {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const log::Level prev_log_level = log::min_level();
    struct RestoreLogLevel {
        log::Level level;
        ~RestoreLogLevel() { log::set_min_level(level); }
    } restore_log{prev_log_level};
    log::set_min_level(log::Level::Error);
    if (::alamo::test::run_synthetic_part()) {
        story_test::test_sty1_gate_refusals();
        story_test::test_sty1_rewards();
        story_test::test_lightning_block_table_51();  // #51 t03
        story_test::test_reward_handlers_registered();  // ref5 t02
        story_test::test_session_rows_have_handlers();
        story_test::test_mcx6_rewards();
        story_test::test_mcx6_tactical_edits();
        story_test::test_battle_plots_of_every_player();
        story_test::test_sandbox_spawner_reward();
        story_test::test_sandbox_leader_objectives_1214();
        story_test::test_sandbox_objective_2_1239();
        story_test::test_sandbox_objective_lines_1239();
        story_test::test_story_ledger();
        story_test::test_story_goal_clock();
        story_test::test_story_records_151();
    }
    if (::alamo::test::run_retail_part()) {
        story_test::test_coverage();
    }
    if (g_fail) std::printf("FAILED\n");
    else std::printf("story rewards tests passed\n");
    return g_fail ? 1 : 0;
}
