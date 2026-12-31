// Who hears a story event: one table over every story event type (#1459, #2255 were bugs about exactly this).
// Each row starts a small campaign with three galactic plot sets (E = the Empire, the human; Z = the Underworld;
// N = the neutral player). Every plot waits for the row's event. A battle row also has two battle plots, one of the Empire
// (e) and one of the Underworld (z). The row raises the event once and names the plots that fired, in firing order.
#include <cstdio>
#include <filesystem>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "alamo/core/file_provider.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/core/log.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "alamo/jobs/job_system.hpp"
#include "alamo/lua/story_events.hpp"
#include "alamo/lua/story_model.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/object_types.hpp"
#include "alamo/sim/sim_host.hpp"
#include "alamo/sim/story_session.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"
#include "story_galaxy_fixture.hpp"

using namespace alamo;
using namespace alamo::sim;
namespace fs = std::filesystem;
using ::alamo::test::g_fail;
using ::alamo::test::write_file;

namespace story_test {
namespace {

using K = GalacticEventKind;
using Tac = TacticalStoryEvent;

struct World {
    objects::ObjectTypeDatabase db;
    objects::GameObjectTypes types;
    jobs::JobSystem js{jobs::JobSystemConfig{0}};
    GalacticRules galaxy = rules();
    fs::path root = fs::temp_directory_path() / "alamo_sim_story_audience";
};

static void make_types(World& w) {
    std::error_code ec;
    remove_all_long(w.root, ec);
    write_file(w.root / "Data/XML/GameObjectFiles.xml", "<GameObjectFiles><File>T.xml</File></GameObjectFiles>\n");
    // the galaxy rules' types in their order, so both index spaces agree (Is_Named_Hero is looked up by type index)
    write_file(w.root / "Data/XML/T.xml",
               "<T><Planet Name=\"PlanetA\"/><Planet Name=\"PlanetB\"/><Planet Name=\"PlanetC\"/><Planet Name=\"PlanetD\"/>\n"
               "<StarBase Name=\"SB1\"/>\n"
               "<SpaceUnit Name=\"Corvette\"><Behavior>SELECTABLE</Behavior><Is_Named_Hero>Yes</Is_Named_Hero></SpaceUnit>\n"
               "<GroundInfantry Name=\"Infantry\"/><GroundStructure Name=\"Barracks\"/><SpaceUnit Name=\"Fighters\"/>\n"
               "<Marker Name=\"Zone\"/></T>\n");
    const DirectoryProvider files(path_to_utf8(w.root));
    CHECK(w.db.load(files) && w.types.build(w.db));
    CHECK(w.db.find("Corvette") == tCorvette);
}

// One row's running campaign.
class Stage {
public:
    Stage(World& w, std::string_view type, const std::vector<const char*>& params) : w_(w), host_(w.types, w.js, config()) {
        std::string heard = " <Event Name=\"Heard\"><Event_Type>" + std::string(type) + "</Event_Type>";
        for (size_t i = 0; i < params.size(); ++i) {
            const std::string tag = "Event_Param" + std::to_string(i + 1) + ">";
            heard += "<" + tag + params[i] + "</" + tag;
        }
        if (type == "STORY_TRIGGER") heard += "<Prereq>Cause</Prereq>";
        const auto plot = [&](const std::string& name, const std::string& hearer, const std::string& more = {}) {
            write_file(w_.root / ("Data/XML/Story_Plots_" + name + ".xml"),
                       "<Story_Mode_Plots><Active_Plot>" + name + ".xml</Active_Plot></Story_Mode_Plots>\n");
            write_file(w_.root / ("Data/XML/" + name + ".xml"),
                       "<Story>\n" + heard + "<Story_Dialog>" + hearer + "</Story_Dialog></Event>\n"
                       " <Event Name=\"Cause\"><Event_Type>STORY_AI_NOTIFICATION</Event_Type><Event_Param2>CAUSE_" + hearer +
                       "</Event_Param2></Event>\n" + more + "</Story>\n");
        };
        const auto names_battle_plots = [](const std::string& who) {
            std::string out;
            for (const std::string battle : {"STORY_SPACE_TACTICAL", "STORY_LAND_TACTICAL"})
                out += " <Event Name=\"Go_" + battle + "\"><Event_Type>" + battle + "</Event_Type><Event_Param1>Story_Plots_Tac_" + who +
                       ".xml</Event_Param1></Event>\n";
            return out;
        };
        plot("Gal_E", "E", names_battle_plots("E"));
        plot("Gal_Zann", "Z", names_battle_plots("Zann"));
        plot("Gal_N", "N");
        plot("Tac_E", "e");
        plot("Tac_Zann", "z");
        files_ = std::make_unique<DirectoryProvider>(path_to_utf8(w_.root));  // the provider lists the folder when made
        CHECK(host_.start_galactic(w_.galaxy, setup()) != nullptr);
        StoryStart st;
        st.files = files_.get();
        st.plot_sets = {{pEmpire, "Story_Plots_Gal_E.xml"}, {pUnder, "Story_Plots_Gal_Zann.xml"}, {pNeutral, "Story_Plots_Gal_N.xml"}};
        CHECK(host_.start_story(st, nullptr) && host_.story());
        ticks(2);
    }

    StorySession& story() { return *host_.story(); }
    GalacticSim& galaxy() { return *host_.galactic_mode()->sim(); }
    uint64_t frame() const { return host_.frame(); }
    void ticks(int n) {
        for (int i = 0; i < n; ++i) host_.tick_once();
    }
    void event(K kind, int32_t player, int32_t value = 0, uint32_t type = kNoIndex) {
        GalacticEvent e;
        e.kind = kind;
        e.player = player;
        e.planet = rB;
        e.value = value;
        e.type = type;
        galaxy().post_event(e);
    }
    void begin_battle(ConflictKind kind = ConflictKind::Space) {
        BattleRequest req;
        req.info.kind = kind;
        req.info.planet = rB;
        req.info.attacker = pEmpire;
        req.info.defender = pUnder;
        StoryBattleStart bs;
        bs.request = &req;
        field_ = &host_.start_game(kind == ConflictKind::Space ? ModeKind::Space : ModeKind::Land).primary();
        bs.store = field_;
        bs.local_player = pEmpire;
        bs.fog_point_visible = [](int32_t player, double, double, double) { return player == pEmpire; };
        bs.fog_object_visible = [](int32_t player, int32_t) { return player == pEmpire; };
        mine = spawn("Corvette", pEmpire, 0.0f);
        spawn("Corvette", pUnder, 500.0f);
        zone = spawn("Zone", -1, 60.0f);
        CHECK(story().begin_battle(bs, host_.frame(), nullptr) && story().tactical_model());
    }
    void end_battle(int32_t winner) { story().end_battle(winner, host_.frame()); }

    // The plots whose event fired, in firing order: the campaign's one holocron list, newest record first.
    std::string heard() {
        std::string out;
        for (const lua::StoryHolocronEntry& e : story().holocron()->entries()) out.insert(0, e.dialog + (out.empty() ? "" : " "));
        return out;
    }

    int32_t mine = 0, zone = 0;  // object ids in the battle

private:
    static SimConfig config() {
        SimConfig cfg;
        cfg.seed = 7;
        return cfg;
    }
    int32_t spawn(std::string_view type, int32_t owner, float x) {
        objects::SpawnParams sp;
        sp.type = w_.types.resolve_name(type);
        sp.owner = owner;
        sp.position = {x, 0.0f, 0.0f};
        sp.facing = {1.0f, 0.0f, 0.0f};
        return field_->id(field_->create(sp));
    }

    World& w_;
    std::unique_ptr<DirectoryProvider> files_;
    SimHost host_;
    objects::ObjectStore* field_ = nullptr;
};

struct Row {
    const char* type;
    const char* raised_by;
    std::vector<const char*> params;
    std::function<void(Stage&)> raise;
    const char* hearers;
};

static constexpr const char* kSets = "E Z N";                 // every galactic plot, one plot set after the other
static constexpr const char* kTable = "Z E N";                // every galactic plot, in the order of the table the sets share
static constexpr const char* kBattle = "z e";                 // every plot of the battle
static constexpr const char* kSetsThenBattle = "E Z N z e";
static constexpr const char* kNobody = "";
static constexpr const char* kAnySide = "FILTER_NONE";
static constexpr int32_t kLand = 1, kSpace = 2;  // a battle result's value

static std::function<void(Stage&)> galactic(K kind, int32_t player, int32_t value = 0, uint32_t type = kNoIndex) {
    return [=](Stage& s) { s.event(kind, player, value, type); };
}
static std::function<void(Stage&)> ui(StoryUiEvent kind, const char* name) {
    return [=](Stage& s) { s.story().notify_ui({kind, pEmpire, 0, name}); };
}
static std::function<void(Stage&)> battle_ui(StoryUiEvent kind, const char* name, int32_t player = pEmpire) {
    return [=](Stage& s) {
        s.begin_battle();
        s.story().notify_ui({kind, player, kind == StoryUiEvent::SelectUnit ? s.mine : 0, name, true});
    };
}
static std::function<void(Stage&)> battle(Tac kind, const char* name = "") {
    return [=](Stage& s) {
        s.begin_battle();
        s.story().notify_tactical({kind, s.mine, s.zone, -1, name});
    };
}
static std::function<void(Stage&)> corruption_mission(int32_t winner) {
    return [=](Stage& s) {
        s.begin_battle();
        s.story().set_corruption_mission(pUnder, 2);
        s.end_battle(winner);
    };
}
static void in_battle(Stage& s) { s.begin_battle(); }
static void wait(Stage& s) { s.ticks(40); }
static void wait_in_battle(Stage& s) {
    s.begin_battle();
    s.ticks(40);
}

static std::vector<Row> rows() {
    return {
        // the galaxy: every player's plots hear what happens to any player
        {"STORY_ENTER", "a fleet arrives", {}, galactic(K::FleetArrived, pUnder, kArriveFinal), kSets},
        {"STORY_MOVE", "a fleet arrives", {"", "PlanetB"}, galactic(K::FleetArrived, pUnder, kArriveFinal), kSets},
        {"STORY_FLEET_BOUNCED", "a fleet is turned back", {}, galactic(K::FleetBounced, pUnder), kSets},
        {"STORY_LAND_ON", "units land", {}, galactic(K::UnitsLanded, pUnder), kSets},
        {"STORY_DEPLOY", "units land", {"", "PlanetB"}, galactic(K::UnitsLanded, pUnder), kSets},
        {"STORY_LAND_ON", "a ground ability", {}, galactic(K::SpecialApplied, pUnder, 0, tInfantry), kSets},
        {"STORY_DEPLOY", "a ground ability", {"Infantry"}, galactic(K::SpecialApplied, pUnder, 0, tInfantry), kSets},
        {"STORY_CONQUER", "a planet changes hands", {"PlanetB", "1", kAnySide}, galactic(K::PlanetOwnerChanged, pUnder), kSets},
        {"STORY_CONQUER_COUNT", "a planet changes hands", {"1"}, galactic(K::PlanetOwnerChanged, pUnder), kSets},
        {"STORY_CONSTRUCT", "production ends", {"Fighters", "1", kAnySide}, galactic(K::ProductionCompleted, pUnder, 0, tFighters), kSets},
        {"STORY_CONSTRUCT_LEVEL", "a starbase is built", {"PlanetB", "1", "SPACE"}, galactic(K::ProductionCompleted, pUnder, 0, tSB1), kSets},
        {"STORY_DESTROY", "a unit dies in the galaxy", {"Corvette"}, galactic(K::ObjectDestroyed, pUnder, 0, tCorvette), kSets},
        {"STORY_DEFEAT_HERO", "a hero dies in the galaxy", {"Corvette", "1", kAnySide}, galactic(K::ObjectDestroyed, pUnder, 0, tCorvette), kSets},
        {"STORY_PLANET_DESTROYED", "a planet is destroyed", {}, [](Stage& s) { s.galaxy().set_destroyed(rB, true); }, kSets},
        {"STORY_PLANET_DESTROYED", "a planet is destroyed in its battle", {}, [](Stage& s) {
             s.begin_battle();
             s.galaxy().set_destroyed(rB, true);
             s.story().planet_destroyed_in_battle(rB, pUnder, s.frame());
         }, kBattle},
        {"STORY_CORRUPTION_CHANGED", "corruption changes", {"PlanetB"}, galactic(K::CorruptionChanged, pUnder, 2), kSets},
        {"STORY_GALACTIC_SABOTAGE", "a structure is sabotaged", {}, galactic(K::GalacticSabotage, pUnder, 0, tBarracks), kSets},
        {"STORY_GENERIC", "corruption begins", {"increase_corruption"}, galactic(K::CorruptionStarted, pUnder, 1), kSets},
        {"STORY_GENERIC", "a hero is neutralized", {"hero_neutralized"}, galactic(K::HeroNeutralized, pUnder), kSets},
        // a player's own figures
        {"STORY_TECH_LEVEL", "a player's tech level", {"3"}, [](Stage& s) { s.galaxy().set_tech_level(pUnder, 3); }, "Z"},
        {"STORY_BEGIN_ERA", "a player's tech level", {"3"}, [](Stage& s) { s.galaxy().set_tech_level(pUnder, 3); }, "Z"},
        {"STORY_ACCUMULATE", "a player's credits", {"6000"}, [](Stage& s) { s.galaxy().add_credits(pUnder, 2000.0f, false); }, "Z"},
        // a battle's result: the plots of the player it is about; everyone's when it names no player
        {"STORY_WIN_BATTLES", "a battle is won", {"1"}, galactic(K::BattleWon, pUnder, kSpace), "Z"},
        {"STORY_LOSE_BATTLES", "a battle is lost", {"1"}, galactic(K::BattleLost, pUnder, kSpace), "Z"},
        {"STORY_RETREAT", "a fleet retreats", {"PlanetB"}, galactic(K::BattleRetreat, pUnder, kSpace), "Z"},
        {"STORY_GENERIC", "a fleet retreats", {"retreat_complete"}, galactic(K::BattleRetreat, pUnder, kSpace), "Z"},
        {"STORY_INVASION_BOUNCED", "an invasion fails", {}, galactic(K::BattleLost, pUnder, kLand), "Z"},
        {"STORY_WIN_BATTLES", "a battle nobody won", {"1"}, galactic(K::BattleWon, -1, kSpace), kSets},
        {"STORY_LOSE_BATTLES", "a battle nobody lost", {"1"}, galactic(K::BattleLost, -1, kSpace), kSets},
        // a battle begins or ends
        {"STORY_SPACE_TACTICAL", "a space battle begins", {}, in_battle, kTable},
        {"STORY_LAND_TACTICAL", "a land battle begins", {}, [](Stage& s) { s.begin_battle(ConflictKind::Land); }, kTable},
        {"STORY_LOAD_TACTICAL_MAP", "a battle map loads", {"PlanetB", "", "SPACE"},
         [](Stage& s) { s.story().load_tactical_map(rB, true, s.frame()); }, kSets},
        {"STORY_VICTORY", "a battle ends", {"Underworld"}, [](Stage& s) {
             s.begin_battle();
             s.end_battle(pUnder);
         }, kBattle},
        {"STORY_CORRUPTION_TACTICAL_COMPLETE", "a corruption mission is won", {"PlanetB"}, corruption_mission(pUnder), kSets},
        {"STORY_CORRUPTION_TACTICAL_FAILED", "a corruption mission is lost", {"PlanetB"}, corruption_mission(pEmpire), kSets},
        // the galactic screen: every plot hears the local player's actions (#1459)
        {"STORY_SELECT_UNIT", "a galactic selection", {"Corvette", "1", kAnySide}, ui(StoryUiEvent::SelectUnit, "Corvette"), kSets},
        {"STORY_SELECT_PLANET", "a galactic selection", {"PlanetB"}, ui(StoryUiEvent::SelectPlanet, "PlanetB"), kSets},
        {"STORY_ZOOM_INTO_PLANET", "a zoom", {"PlanetB"}, ui(StoryUiEvent::ZoomIntoPlanet, "PlanetB"), kSets},
        {"STORY_ZOOM_OUT_PLANET", "a zoom", {"PlanetB"}, ui(StoryUiEvent::ZoomOutPlanet, "PlanetB"), kSets},
        {"STORY_CLICK_GUI", "a click", {"b_x"}, ui(StoryUiEvent::ClickGui, "b_x"), kSets},
        {"STORY_SPEECH_DONE", "a speech ends", {"LINE"}, ui(StoryUiEvent::SpeechDone, "LINE"), kSets},
        {"STORY_MOVIE_DONE", "a movie ends", {"FILM"}, ui(StoryUiEvent::MovieDone, "FILM"), kSets},
        {"STORY_GENERIC", "the screen", {"battle_end_closed"}, ui(StoryUiEvent::Generic, "battle_end_closed"), kSets},
        {"STORY_MISSION_LOST", "the screen", {}, ui(StoryUiEvent::MissionLost, "M1"), kSets},
        {"STORY_BUY_BLACK_MARKET", "a purchase", {"Item"}, ui(StoryUiEvent::BuyBlackMarket, "Item"), kSets},
        {"STORY_GALACTIC_SABOTAGE", "the screen (the galaxy raises it)", {}, ui(StoryUiEvent::GalacticSabotage, "Barracks"), kNobody},
        {"STORY_OPEN_CORRUPTION", "the corruption dialog", {}, ui(StoryUiEvent::OpenCorruption, "PlanetB"), kSets},
        // the battle screen: selections and clicks stay in the battle
        {"STORY_SELECT_UNIT", "a battle selection", {"Corvette", "1", kAnySide}, battle_ui(StoryUiEvent::SelectUnit, ""), kBattle},
        {"STORY_CLICK_GUI", "a battle click", {"b_x"}, battle_ui(StoryUiEvent::ClickGui, "b_x"), kBattle},
        {"STORY_CLICK_GUI", "another player's battle click", {"b_x"}, battle_ui(StoryUiEvent::ClickGui, "b_x", pUnder), kNobody},
        {"STORY_SPEECH_DONE", "a speech ends in a battle", {"LINE"}, battle_ui(StoryUiEvent::SpeechDone, "LINE"), kSetsThenBattle},
        {"STORY_GENERIC", "the battle", {"start_hyperspace"}, battle_ui(StoryUiEvent::Generic, "start_hyperspace", -1), kSetsThenBattle},
        {"STORY_MOVIE_DONE", "a movie ends in a battle", {"FILM"}, battle_ui(StoryUiEvent::MovieDone, "FILM"), kSets},
        // the battle: every plot of the battle, whichever player's (#2255)
        {"STORY_TACTICAL_DESTROY", "a unit dies in the battle", {"Corvette"}, battle(Tac::Destroyed), kBattle},
        {"STORY_DEFEAT_HERO", "a hero dies in the battle", {"Corvette", "1", kAnySide}, battle(Tac::Destroyed), kBattle},
        {"STORY_ATTACK_HARDPOINT", "a hardpoint is shot off", {"HP_1", "1", kAnySide}, battle(Tac::HardpointDestroyed, "HP_1"), kBattle},
        {"STORY_REINFORCE", "a reinforcement", {"Corvette", "1", kAnySide}, battle(Tac::Reinforced), kBattle},
        {"STORY_UNIT_ARRIVED", "a unit arrives", {"Corvette", "1", kAnySide}, battle(Tac::UnitArrived), kBattle},
        {"STORY_FULL_STOP", "a unit stops", {"Corvette", "1", kAnySide}, battle(Tac::FullStop), kBattle},
        {"STORY_GARRISON_UNIT", "a unit garrisons", {"Corvette", "1", kAnySide}, battle(Tac::Garrisoned), kBattle},
        {"STORY_CAPTURE_STRUCTURE", "a structure is captured", {"Corvette", "Empire"}, battle(Tac::StructureCaptured), kBattle},
        {"STORY_COMMAND_UNIT", "an order", {"Corvette", "Zone", "50"}, battle(Tac::UnitCommanded), kBattle},
        {"STORY_GUARD_UNIT", "a guard order", {"Corvette", "Zone"}, battle(Tac::UnitGuarding), kBattle},
        {"STORY_DESTROY_BASE", "a base is destroyed", {"Corvette"}, battle(Tac::BaseDestroyed), kBattle},
        {"STORY_CHECK_DESTROYED", "a side without buildings", {"Underworld", "DESTROY_ALL_STRUCTURES"}, in_battle, kBattle},
        {"STORY_FOG_OBJECT_REVEAL", "the local player sees an object", {"Zone"}, in_battle, kBattle},
        {"STORY_FOG_POSITION_REVEAL", "the local player sees a place", {"60 0 0"}, in_battle, kBattle},
        {"STORY_UNIT_PROXIMITY", "a unit of the local player comes close", {"", "Zone", "100"}, in_battle, "e"},
        // the clock, the flags, prerequisites and scripts
        {"STORY_ELAPSED", "the clock", {"1"}, wait, kSets},
        {"STORY_ELAPSED", "the clock in a battle", {"1"}, wait_in_battle, kBattle},
        {"STORY_OBJECTIVE_TIMEOUT", "the clock", {"1"}, wait, kSets},
        {"STORY_OBJECTIVE_TIMEOUT", "the clock in a battle", {"1"}, wait_in_battle, kBattle},
        {"STORY_FLAG", "a flag", {"DOOR", "1"}, [](Stage& s) { s.story().model(1).set_flag("DOOR", 1); }, kSets},
        {"STORY_FLAG", "a flag in a battle", {"DOOR", "1"}, [](Stage& s) {
             s.begin_battle();
             s.story().model(1).set_flag("DOOR", 1);
         }, kSetsThenBattle},
        {"STORY_AI_NOTIFICATION", "a galactic script", {"", "NOTE"}, [](Stage& s) { s.story().galactic_story_table()->story_event("note"); }, kTable},
        {"STORY_AI_NOTIFICATION", "a battle script", {"", "NOTE"}, [](Stage& s) {
             s.begin_battle();
             s.story().tactical_model()->story_event("note");
         }, kBattle},
        {"STORY_TRIGGER", "its prerequisite", {}, [](Stage& s) { s.story().galactic_story_table()->story_event("CAUSE_Z"); }, "Z"},
        // types nothing raises
        {"STORY_CAPTURE_HERO", "a captured hero", {"Corvette", "1", kAnySide}, battle(Tac::HeroCaptured), kNobody},
        {"STORY_DIFFICULTY_LEVEL", "nothing", {}, wait, kNobody},
        {"STORY_CORRUPTION_INCREASED", "corruption begins", {}, galactic(K::CorruptionStarted, pUnder, 1), kNobody},
    };
}

static void test_who_hears_each_type() {
    World w;
    make_types(w);
    std::set<std::string_view> covered, heard_types;
    for (const Row& row : rows()) {
        covered.insert(row.type);
        Stage stage(w, row.type, row.params);
        const std::string early = stage.heard();  // nothing before the row raises it
        if (!early.empty()) std::printf("  %s, %s: heard early by [%s]\n", row.type, row.raised_by, early.c_str());
        CHECK(early.empty());
        row.raise(stage);
        stage.ticks(1);
        const std::string heard = stage.heard();
        if (heard != row.hearers) std::printf("  %s, %s: heard by [%s], expected [%s]\n", row.type, row.raised_by, heard.c_str(), row.hearers);
        CHECK(heard == row.hearers);
        if (!heard.empty()) heard_types.insert(row.type);
    }
    for (const lua::StoryEventInfo* e : lua::story_event_types()) {
        if (!covered.contains(e->name)) std::printf("  no row for %.*s\n", static_cast<int>(e->name.size()), e->name.data());
        CHECK(covered.contains(e->name));
        const bool raised = e->audience != lua::StoryAudience::Nobody || e == &lua::story_type::kTrigger;  // fires as it is armed
        CHECK(heard_types.contains(e->name) == raised);
    }
    CHECK(covered.size() == lua::story_event_types().size());
    std::error_code ec;
    remove_all_long(w.root, ec);
}

}  // namespace
}  // namespace story_test

ALAMO_TEST_MAIN("alamo_sim_story_audience_tests") {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    log::set_min_level(log::Level::Error);
    story_test::test_who_hears_each_type();
    if (g_fail) std::printf("FAILED\n");
    else std::printf("story audience tests passed\n");
    return g_fail ? 1 : 0;
}
