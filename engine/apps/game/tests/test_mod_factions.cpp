// alamo_game_mod_faction_tests: AI player types and default skirmish forces for factions the port does not
// hard-code (game_data.hpp resolve_ai_type / default_skirmish_fleet / default_skirmish_ground; skirmish_rules.hpp
// data_fallback_forces);
// q6: the skirmish buy-units list (skirmish_rules.hpp skirmish_buy_list) on synthetic, shipped and Thrawn's Revenge data.
//   * synthetic data in its own temp folder: an Empire with Basic_AI BasicEmpire, a Rebel a mod redefined (GenericAI),
//     mod factions with and without Space_ / Land_Skirmish_AI_Default_Forces, a campaign's AI_Player_Control pairs;
//     no rule keyed on a faction's name; the same forces and campaign AI types for stock and mod
//     factions (GameData::mod_layer removed, nothing read it); the skirmish galaxy planet;
//   * with ALAMO_FOC_DATA: the shipped factions start from their Space_ / Land_Skirmish_AI_Default_Forces and the shipped
//     campaigns' AI_Player_Control pairs are read, as retail.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <numeric>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "alamo/core/ascii.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/commands/recording.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "alamo/game/attract_mode.hpp"
#include "alamo/game/game_data.hpp"
#ifdef ALAMO_GAME_HAVE_AUDIO
#include "alamo/audio/audio_db.hpp"
#include "alamo/audio/sample_source.hpp"
#include "alamo/game/game_audio_host.hpp"
#endif
#include "alamo/game/game_session.hpp"
#include "alamo/lua/lua_vm.hpp"
#include "alamo/lua/story_model.hpp"
#include "alamo/sim/battle_catalog.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/sim/battle_tables.hpp"
#include "alamo/sim/story_session.hpp"
#include "alamo/sim/tactical_battle.hpp"
#include "alamo/tactical/movement/collision.hpp"
#include "alamo/tactical/movement/space_avoid.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"
#include "alamo/test/galactic_dummies.hpp"
#include "shared_game_data.hpp"

using namespace alamo;
namespace fs = std::filesystem;

using ::alamo::test::g_fail;

namespace {

using Names = std::vector<std::string>;

// A moving hyperspace ship / a ground company / a squadron of `faction` costing `cost`, plus `extra` tags.
std::string ship(const char* name, const char* faction, int cost, const std::string& extra = "", int tech = 1, int speed = 2) {
    return std::string(" <SpaceUnit Name=\"") + name + "\"><Hyperspace>Yes</Hyperspace><Hyperspace_Speed>1.0</Hyperspace_Speed><Max_Speed>" +
           std::to_string(speed) + "</Max_Speed><Tech_Level>" + std::to_string(tech) + "</Tech_Level><Affiliation>" + faction +
           "</Affiliation><Build_Cost_Credits>" + std::to_string(cost) + "</Build_Cost_Credits>" + extra + "</SpaceUnit>\n";
}
std::string company(const char* name, const char* faction, int cost) {
    return std::string(" <GroundCompany Name=\"") + name + "\"><Tech_Level>1</Tech_Level><Affiliation>" + faction + "</Affiliation><Build_Cost_Credits>" +
           std::to_string(cost) + "</Build_Cost_Credits></GroundCompany>\n";
}

std::string make_types() {
    // planets skirmish_galaxy_planet passes over before MF_Planet: a backdrop without Terrain, one that forbids a
    // unit, one without a surface (land only).
    std::string s = "<MF>\n <Planet Name=\"MF_Backdrop\"><Behavior>IDLE</Behavior></Planet>\n <Planet Name=\"MF_Locked_Planet\"><Behavior>PLANET</Behavior><Terrain>Temperate</Terrain>"
                    "<Planet_Restricted_Unit_Types>MF_Squadron</Planet_Restricted_Unit_Types></Planet>\n"
                    " <Planet Name=\"MF_Rock\"><Behavior>PLANET</Behavior><Terrain>Temperate</Terrain>"
                    "<Planet_Surface_Accessible>No</Planet_Surface_Accessible></Planet>\n"
                    " <Planet Name=\"MF_Planet\"><Behavior>PLANET</Behavior><Terrain>Temperate</Terrain></Planet>\n";
    s += ship("Star_Destroyer", "Empire", 3000);
    s += company("Imperial_Stormtrooper_Squad", "Empire", 100);
    s += ship("MF_Cruiser", "Chiss", 1000, "<Squadron_Capacity>4</Squadron_Capacity><CategoryMask>Capital</CategoryMask>");
    s += ship("MF_Frigate", "Chiss", 500, "<Squadron_Capacity>2</Squadron_Capacity><CategoryMask>Frigate | AntiFighter</CategoryMask>");
    s += ship("MF_Corvette", "Chiss", 200, "<Squadron_Capacity>1</Squadron_Capacity><CategoryMask>Corvette</CategoryMask>");
    s += " <Squadron Name=\"MF_Squadron\"><Affiliation>Chiss</Affiliation><Build_Cost_Credits>100</Build_Cost_Credits></Squadron>\n";
    s += company("MF_Trooper_Company", "Chiss", 150);
    s += ship("Y_B", "Yevetha", 300);
    s += ship("Y_A", "Yevetha", 300);
    s += ship("Y_D", "Yevetha", 600);
    s += ship("Y_C", "Yevetha", 900);
    // Left out of the fallback: hero, locked, free, tech 0, planet-bound, station (Max_Speed 0), no hyperspace, other faction.
    s += ship("Y_Hero", "Yevetha", 100, "<Is_Named_Hero>Yes</Is_Named_Hero>");
    s += ship("Y_Locked", "Yevetha", 50, "<Build_Initially_Locked>Yes</Build_Initially_Locked>");
    s += ship("Y_Free", "Yevetha", 0);
    s += ship("Y_Tech0", "Yevetha", 40, "", 0);
    s += ship("Y_Planet_Bound", "Yevetha", 40, "<Required_Planets>MF_Planet</Required_Planets>");
    s += ship("Y_Station", "Yevetha", 40, "", 1, 0);
    s += " <SpaceUnit Name=\"Y_Slow\"><Max_Speed>2</Max_Speed><Tech_Level>1</Tech_Level><Affiliation>Yevetha</Affiliation>"
         "<Build_Cost_Credits>10</Build_Cost_Credits></SpaceUnit>\n";
    s += ship("Y_Chiss_Ship", "Chiss", 20, "<CategoryMask>Fighter</CategoryMask>");  // bench_ship_fleet: a craft, never a ship
    s += company("Y_G1", "Yevetha", 200);
    s += company("Y_G2", "Yevetha", 100);
    // q6 buy list (SKIRMISH_SETUP §2.7): Hapan types, in this order (type index = type-manager order).
    auto unit = [&s](const char* tag, const char* name, const char* faction, int cost, const std::string& extra) {
        s += std::string(" <") + tag + " Name=\"" + name + "\">" + (faction ? std::string("<Affiliation>") + faction + "</Affiliation>" : std::string()) +
             "<Build_Cost_Credits>" + std::to_string(cost) + "</Build_Cost_Credits>" + extra + "</" + tag + ">\n";
    };
    const std::string space_tab = "<Build_Tab_Space_Units>Yes</Build_Tab_Space_Units>";
    unit("SpaceUnit", "H_Cheap", "Hapan", 100, space_tab);
    unit("SpaceUnit", "H_Big", "Hapan", 900, "<Available_In_Skirmish>Yes</Available_In_Skirmish><Can_Be_Only_One>Yes</Can_Be_Only_One>");  // both map kinds
    unit("SpaceUnit", "H_Mid_A", "Hapan", 500, space_tab);
    unit("SpaceUnit", "H_Mid_B", "Hapan, Empire", 500, space_tab);  // same cost: type order
    unit("GroundCompany", "H_Land", "Hapan", 200, "<Build_Tab_Land_Units>Yes</Build_Tab_Land_Units>");
    unit("SpaceUnit", "H_Hero", "Hapan", 300, space_tab + "<Is_Named_Hero>Yes</Is_Named_Hero>");
    unit("SpaceUnit", "H_Cine", "Hapan", 300, space_tab + "<Cinematic_Object_Only>Yes</Cinematic_Object_Only>");
    unit("SpaceUnit", "H_Free", "Hapan", 0, space_tab);
    unit("SpaceUnit", "H_No_Tab", "Hapan", 300, "<Build_Tab_Land_Units>Yes</Build_Tab_Land_Units>");  // land tab: land only
    unit("SpaceUnit", "H_Other", "Chiss", 300, space_tab);
    unit("SpaceUnit", "H_No_Affiliation", nullptr, 300, space_tab);
    s += " <SpecialStructure Name=\"H_Pad\"><Tactical_Buildable_Objects_Multiplayer>Hapan, H_Mid_B, H_Land, Chiss, H_Other"
         "</Tactical_Buildable_Objects_Multiplayer></SpecialStructure>\n";
    return s + "</MF>\n";
}

// Chiss is defined twice: the second definition's space list wins, its land list comes from the first.
const char* kFactions = R"(<Factions>
 <Faction Name="Empire"><Is_Playable>Yes</Is_Playable><Can_Control_Planets>Yes</Can_Control_Planets><Basic_AI>BasicEmpire</Basic_AI></Faction>
 <Faction Name="Rebel"><Is_Playable>Yes</Is_Playable><Can_Control_Planets>Yes</Can_Control_Planets><Basic_AI> GenericAI </Basic_AI></Faction>
 <Faction Name="Neutral"><Is_Neutral>Yes</Is_Neutral></Faction>
 <Faction Name="Chiss"><Is_Playable>Yes</Is_Playable><Can_Control_Planets>Yes</Can_Control_Planets><Basic_AI>ChissAI</Basic_AI>
  <Space_Skirmish_AI_Default_Forces> MF_Cruiser </Space_Skirmish_AI_Default_Forces>
  <Land_Skirmish_AI_Default_Forces>
   MF_Trooper_Company
  </Land_Skirmish_AI_Default_Forces></Faction>
 <Faction Name="Yevetha"><Is_Playable>Yes</Is_Playable><Can_Control_Planets>Yes</Can_Control_Planets><Basic_AI>YevethaAI</Basic_AI>
  <Space_Skirmish_AI_Default_Forces> Factions_Thing_To_Replace </Space_Skirmish_AI_Default_Forces>
  <Land_Skirmish_AI_Default_Forces> Y_A </Land_Skirmish_AI_Default_Forces></Faction>
 <Faction Name="Pirates"><Can_Control_Planets>Yes</Can_Control_Planets></Faction>
 <Faction Name="Hapan"><Is_Playable>Yes</Is_Playable><Can_Control_Planets>Yes</Can_Control_Planets></Faction>
</Factions>
)";
const char* kFactions2 = R"(<Factions>
 <Faction Name="CHISS"><Basic_AI>Ignored_Second_Basic_AI</Basic_AI>
  <Space_Skirmish_AI_Default_Forces> MF_Squadron, Missing_Type, MF_Squadron </Space_Skirmish_AI_Default_Forces></Faction>
</Factions>
)";

using ::alamo::test::write_file;

fs::path make_data() {
    const fs::path root = fs::temp_directory_path() / "alamo_game_mod_faction_tests";
    std::error_code ec;
    fs::remove_all(root, ec);
    const fs::path x = root / "Data/XML";
    write_file(x / "GameObjectFiles.xml", "<GameObjectFiles><File>MFTypes.xml</File></GameObjectFiles>\n");
    write_file(x / "MFTypes.xml", ::alamo::test::with_galactic_dummies(make_types()));
    write_file(x / "FactionFiles.xml", "<FactionFiles><File>MFFactions.xml</File><File>MFFactions2.xml</File></FactionFiles>\n");
    write_file(x / "MFFactions.xml", kFactions);
    write_file(x / "MFFactions2.xml", kFactions2);
    write_file(x / "TradeRouteFiles.xml", "<TradeRouteFiles></TradeRouteFiles>\n");
    write_file(x / "CampaignFiles.xml", "<Campaign_Files><File>MFCampaigns.xml</File></Campaign_Files>\n");
    write_file(x / "MFCampaigns.xml",
               "<Campaigns><Campaign Name=\"MF_GC\"><Locations>MF_Planet</Locations>"
               "<AI_Player_Control> Chiss, ChissCampaignAI </AI_Player_Control><AI_Player_Control>Empire, None</AI_Player_Control>"
               "<AI_Player_Control>Yevetha, Human</AI_Player_Control><AI_Player_Control>Rebel, None</AI_Player_Control>"
               "<AI_Player_Control>Pirates, None</AI_Player_Control></Campaign>"
               // a campaign set with one member per active player (a LOAD_CAMPAIGN target)
               "<Campaign Name=\"MF_Era_2_Empire\"><Campaign_Set>MF_Era_2</Campaign_Set><Locations>MF_Planet</Locations>"
               "<Starting_Active_Player>Empire</Starting_Active_Player></Campaign>"
               "<Campaign Name=\"MF_Era_2_Chiss\"><Campaign_Set>MF_Era_2</Campaign_Set><Locations>MF_Planet</Locations>"
               "<Starting_Active_Player>Chiss</Starting_Active_Player></Campaign></Campaigns>\n");
    write_file(x / "GameConstants.xml", "<GameConstants></GameConstants>\n");
    return root;
}

size_t forces_of(const galactic::GalacticSetup& g, int32_t player, PlanetIndex at) {
    return static_cast<size_t>(std::count_if(g.forces.begin(), g.forces.end(), [&](const auto& f) { return f.player == player && f.planet == at; }));
}

void test_synthetic() {
    const fs::path root = make_data();
    game::GameData d;
    std::string err;
    CHECK(game::load_game_data_dir(root.string(), d, &err));
    if (!err.empty()) std::printf("load: %s\n", err.c_str());

    // Forces as read from the faction files (last list wins, names as written).
    const auto chiss = d.skirmish_forces.find("CHISS");
    CHECK(chiss != d.skirmish_forces.end());
    if (chiss != d.skirmish_forces.end()) {
        CHECK((chiss->second.space == Names{"MF_Squadron", "Missing_Type", "MF_Squadron"}));
        CHECK((chiss->second.land == Names{"MF_Trooper_Company"}));
    }
    CHECK(d.skirmish_forces.count("EMPIRE") == 0 && d.skirmish_forces.count("PIRATES") == 0);

    CHECK(d.basic_ai.size() == 4);
    CHECK(d.basic_ai.count("CHISS") && d.basic_ai.at("CHISS") == "ChissAI");  // first definition wins (ai::load_faction_basic_ai)
    CHECK(d.basic_ai.count("REBEL") && d.basic_ai.at("REBEL") == "GenericAI");

    ai::AiDefinitions defs;
    for (const char* n : {"ChissAI", "ChissCampaignAI", "YevethaAI", "None"})
        defs.add_players(std::string("<AIPlayer><Name>") + n + "</Name></AIPlayer>", std::string(n) + ".xml");
    // Skirmish: Basic_AI for every faction alike (no built-in types by name). BasicEmpire is not in `defs`.
    CHECK(game::resolve_ai_type("Empire", d.basic_ai, nullptr, nullptr) == "BasicEmpire");
    CHECK(game::resolve_ai_type("Empire", d.basic_ai, nullptr, &defs).empty());  // undefined: no AI
    CHECK(game::resolve_ai_type("Underworld", d.basic_ai, nullptr, nullptr).empty());  // not in the data
    CHECK(game::resolve_ai_type("Chiss", d.basic_ai, nullptr, &defs) == "ChissAI");
    CHECK(game::resolve_ai_type("Yevetha", d.basic_ai, nullptr, &defs) == "YevethaAI");
    CHECK(game::resolve_ai_type("Rebel", d.basic_ai, nullptr, nullptr) == "GenericAI");
    CHECK(game::resolve_ai_type("Rebel", d.basic_ai, nullptr, &defs).empty());  // GenericAI undefined: no AI
    CHECK(game::resolve_ai_type("Pirates", d.basic_ai, nullptr, &defs).empty());
    CHECK(game::resolve_ai_type("Neutral", d.basic_ai, nullptr, &defs).empty());
    // Campaign: the AI_Player_Control pairs for every faction (no pair = no AI), stock or mod.
    const data::CampaignDef* c = d.db.find_campaign("MF_GC");
    CHECK(c != nullptr);
    if (c) {
        const std::vector<std::string>* pairs = &c->ai_player_control;
        CHECK(game::resolve_ai_type("Chiss", d.basic_ai, pairs, &defs) == "ChissCampaignAI");
        CHECK(game::resolve_ai_type("Empire", d.basic_ai, pairs, &defs) == "None");  // "Empire, None": no exception by name
        CHECK(game::resolve_ai_type("Yevetha", d.basic_ai, pairs, &defs).empty());  // Human
        CHECK(game::resolve_ai_type("Rebel", d.basic_ai, pairs, &defs) == "None");  // a real AIPlayerType
        CHECK(game::resolve_ai_type("Pirates", d.basic_ai, pairs, &defs).empty());  // no Basic_AI: as before
        const std::vector<std::string> none;
        CHECK(game::resolve_ai_type("Chiss", d.basic_ai, &none, &defs).empty());
    }

    // modc t45 (STORY_REWARDS_GALACTIC §2.1): LOAD_CAMPAIGN's P1 picks the set, P2 (a faction index: Empire 0, Rebel 1,
    // Neutral 2, Chiss 3) the member whose Starting_Active_Player it is; any case; unknown -> nullptr.
    {
        auto target = [&](std::string_view name, int32_t side) {
            const data::CampaignDef* t = game::load_campaign_target(d, name, side);
            return t ? t->name : std::string("-");
        };
        CHECK(d.rules.find_faction("Chiss") == 3);
        CHECK(target("MF_ERA_2_EMPIRE", 0) == "MF_Era_2_Empire");
        CHECK(target("mf_era_2_empire", 3) == "MF_Era_2_Chiss");  // the named campaign only selects the set
        CHECK(target("MF_Era_2_Chiss", 1) == "-");                // no member for Rebel
        CHECK(target("MF_Era_2_Chiss", 99) == "-" && target("MF_Era_9", 0) == "-");
    }

    // no built-in lists. Empire has no default forces in the data: the [port] fallback.
    CHECK((game::default_skirmish_fleet(d, "Empire") == Names{"Star_Destroyer"}));
    CHECK((game::default_skirmish_ground(d, "Empire") == Names{"Imperial_Stormtrooper_Squad"}));

    // the skirmish galaxy planet from the data (no planet by name).
    {
        const auto planet = [&](std::string_view map, bool land) {
            const uint32_t t = game::skirmish_galaxy_planet(d.rules, map, land);
            return t == galactic::kNoIndex ? std::string() : d.rules.types[t].name;
        };
        CHECK(planet("", false) == "MF_Rock");                             // MF_Locked_Planet forbids MF_Squadron
        CHECK(planet("", true) == "MF_Planet");                            // MF_Rock has no surface
        CHECK(planet("_MP_SPACE_MF_PLANET", false) == "MF_Planet");        // the map's own planet
        CHECK(planet("_MP_SPACE_MF_LOCKED_PLANET", false) == "MF_Rock");   // the map's planet forbids a unit
        CHECK(planet("_MP_LAND_MF_ROCK", true) == "MF_Planet");            // no surface for a land skirmish
        CHECK(planet("_MP_SPACE_NOWHERE", false) == "MF_Rock");
        game::SkirmishSetup sp;
        sp.human_faction = "Chiss";
        sp.ai_faction = "Yevetha";
        galactic::GalacticSetup gp;
        CHECK(game::make_skirmish_galaxy(d, sp, gp, &err) && !gp.planet_type.empty() && gp.planet_type[0] == d.rules.find_type("MF_Rock"));
    }
    // Chiss: squadrons only, no hyperspace -> the cheapest buildable hyperspace ship holding 2 squadrons leads.
    CHECK((game::default_skirmish_fleet(d, "Chiss") == Names{"MF_Frigate", "MF_Squadron", "MF_Squadron"}));
    CHECK((game::default_skirmish_ground(d, "Chiss") == Names{"MF_Trooper_Company"}));
    // Yevetha: placeholder list -> the fallback (cheapest two + median; heroes, locked, free, non-hyperspace left out).
    CHECK((game::data_fallback_forces(d.rules, d.types, "Yevetha", false) == Names{"Y_A", "Y_B", "Y_D"}));
    CHECK((game::default_skirmish_fleet(d, "Yevetha") == Names{"Y_A", "Y_B", "Y_D"}));
    CHECK((game::default_skirmish_ground(d, "Yevetha") == Names{"Y_G2", "Y_G1"}));  // its land list names a ship: dropped
    // Rebel: no list in the data, none of the base-game names defined, no affiliated type.
    CHECK(game::default_skirmish_fleet(d, "Rebel").empty());
    CHECK(game::data_fallback_forces(d.rules, d.types, "Nobody", true).empty());
    // bench_ship_fleet: 1 capital : 3 frigates : 6 corvettes, mixed in that pattern; the Fighter ship and the squadron never.
    {
        const Names ten = game::bench_ship_fleet(d.rules, d.types, "Chiss", 10);
        CHECK((ten == Names{"MF_Cruiser", "MF_Frigate", "MF_Frigate", "MF_Frigate", "MF_Corvette", "MF_Corvette", "MF_Corvette",
                            "MF_Corvette", "MF_Corvette", "MF_Corvette"}));
        const Names some = game::bench_ship_fleet(d.rules, d.types, "Chiss", 23);
        CHECK(some.size() == 23);
        CHECK(std::count(some.begin(), some.end(), "MF_Cruiser") == 3);  // floor shares 2 / 6 / 13, the remainder from the capitals on
        CHECK(std::count(some.begin(), some.end(), "MF_Frigate") == 7);
        CHECK(std::count(some.begin(), some.end(), "MF_Corvette") == 13);
        CHECK(std::count(some.begin(), some.end(), "Y_Chiss_Ship") == 0);
        CHECK(game::bench_ship_fleet(d.rules, d.types, "Yevetha", 5).empty());  // no categories: no ships
        CHECK(game::bench_ship_fleet(d.rules, d.types, "Chiss", 0).empty());
    }

    // The skirmish galaxy for two mod factions (space and land).
    game::SkirmishSetup s;
    s.human_faction = "Chiss";
    s.ai_faction = "Yevetha";
    s.planet_type = "MF_Planet";
    galactic::GalacticSetup g;
    err.clear();
    CHECK(game::make_skirmish_galaxy(d, s, g, &err));
    if (!err.empty()) std::printf("space skirmish: %s\n", err.c_str());
    CHECK(forces_of(g, 0, game::kSkirmishHumanPlanet) == 3 && forces_of(g, 1, game::kSkirmishBattlePlanet) == 3);
    // q6: a bought space fleet without a hyperspace member (Y_Slow) is led by the faction's cheapest hyperspace ship (Y_A),
    // put in front; a bought fleet that can jump is kept as bought.
    {
        game::SkirmishSetup b = s;
        b.human_faction = "Yevetha";
        b.ai_faction = "Chiss";
        b.units_human = {"Y_Slow", "Y_Slow"};
        err.clear();
        CHECK(game::make_skirmish_galaxy(d, b, g, &err));
        CHECK(forces_of(g, 0, game::kSkirmishHumanPlanet) == 3);
        for (const auto& f : g.forces)
            if (f.player == 0) {
                CHECK(d.rules.types[f.type].name == "Y_A");
                break;
            }
        b.units_human = {"Y_Slow", "Y_C"};
        CHECK(game::make_skirmish_galaxy(d, b, g, &err));
        CHECK(forces_of(g, 0, game::kSkirmishHumanPlanet) == 2);
        const uint32_t slow = d.rules.find_type("Y_Slow"), fac = d.rules.find_faction("Yevetha");
        CHECK(game::skirmish_hyperspace_leader(d.rules, d.types, fac, {slow}) == d.rules.find_type("Y_A"));
        CHECK(game::skirmish_hyperspace_leader(d.rules, d.types, fac, {slow, d.rules.find_type("Y_C")}) == galactic::kNoIndex);
        CHECK(game::skirmish_hyperspace_leader(d.rules, d.types, fac, {}) == galactic::kNoIndex);
    }
    // a slot whose faction has no forces (Rebel here) fails the setup, unless the map battle lets it start empty.
    {
        game::SkirmishSetup e = s;
        e.human_faction = "Rebel";
        err.clear();
        CHECK(!game::make_skirmish_galaxy(d, e, g, &err) && !err.empty());
        e.empty_slots_ok = true;
        err.clear();
        CHECK(game::make_skirmish_galaxy(d, e, g, &err) && err.empty());
        CHECK(forces_of(g, 0, game::kSkirmishHumanPlanet) == 0 && forces_of(g, 1, game::kSkirmishBattlePlanet) == 3);
    }
    // #699 (0x2926c0 [H]): with Create_Player_In_Multiplayer_Games set on some faction, the players after the slots are
    // exactly the tagged factions that are not Is_Playable, in faction-table order (Neutral before Pirates here); a tagged
    // playable faction (Hapan) gets none. Without the tag anywhere (above) the port keeps Neutral (+ Hostile).
    {
        auto faction_of = [&](const char* n) -> galactic::FactionRules& { return d.rules.factions[d.rules.find_faction(n)]; };
        err.clear();
        CHECK(game::make_skirmish_galaxy(d, s, g, &err));
        // the fallback: Neutral, then the native owner (the second, non-playable CHISS entry here)
        CHECK(g.players.size() == 4 && g.players[2].faction == d.rules.find_faction("Neutral") &&
              g.players[3].faction == d.rules.native_owner_faction());
        for (const char* n : {"Pirates", "Neutral", "Hapan"}) faction_of(n).create_player_mp = true;
        err.clear();
        CHECK(game::make_skirmish_galaxy(d, s, g, &err));
        std::vector<std::string> names;
        for (const auto& p : g.players) names.push_back(d.rules.factions[p.faction].name);
        CHECK((names == std::vector<std::string>{"Chiss", "Yevetha", "Neutral", "Pirates"}));  // ledger: verifies Faction.Create_Player_In_Multiplayer_Games
        CHECK(!g.players[2].ai && !g.players[3].ai);
        for (const char* n : {"Pirates", "Neutral", "Hapan"}) faction_of(n).create_player_mp = false;
    }
    s.land = true;
    err.clear();
    CHECK(game::make_skirmish_galaxy(d, s, g, &err));
    if (!err.empty()) std::printf("land skirmish: %s\n", err.c_str());
    CHECK(forces_of(g, 0, game::kSkirmishHumanPlanet) == 2 && forces_of(g, 1, game::kSkirmishBattlePlanet) == 2);
    if (g.forces.size() > 2) CHECK(d.rules.types[g.forces[2].type].name == "MF_Frigate");  // the human's carrier
    std::error_code ec;
    fs::remove_all(root, ec);
}

// q6: the skirmish buy-units list (SKIRMISH_SETUP §2.7, game::skirmish_buy_list).
Names buy_names(const game::GameData& d, const char* faction, bool land, bool heroes = false, bool mp_only = false) {
    game::SkirmishBuyOptions o;
    o.heroes = heroes;
    o.multiplayer_list_only = mp_only;
    Names out;
    for (const uint32_t t : game::skirmish_buy_list(d.rules, d.types, d.rules.find_faction(faction), land, o)) out.push_back(d.rules.types[t].name);
    return out;
}

void test_buy_list_synthetic() {
    const fs::path root = make_data();
    game::GameData d;
    std::string err;
    CHECK(game::load_game_data_dir(root.string(), d, &err));
    // Cost > 0, Affiliation (an empty one never matches), Available_In_Skirmish or the map kind's tab, not cinematic-only,
    // no named hero; most expensive first, equal costs in type order.
    CHECK((buy_names(d, "Hapan", false) == Names{"H_Big", "H_Mid_A", "H_Mid_B", "H_Cheap"}));
    CHECK((buy_names(d, "Hapan", false, true) == Names{"H_Big", "H_Mid_A", "H_Mid_B", "H_Hero", "H_Cheap"}));  // heroes option
    CHECK((buy_names(d, "Hapan", true) == Names{"H_Big", "H_No_Tab", "H_Land"}));
    CHECK((buy_names(d, "Empire", false) == Names{"H_Mid_B"}));
    CHECK((buy_names(d, "Chiss", false) == Names{"H_Other"}));  // the Chiss ships carry no tab
    // [port interim rule] only types named in some Tactical_Buildable_Objects_Multiplayer list (any faction row).
    CHECK((buy_names(d, "Hapan", false, false, true) == Names{"H_Mid_B"}));
    CHECK((buy_names(d, "Hapan", true, false, true) == Names{"H_Land"}));
    CHECK((buy_names(d, "Chiss", false, false, true) == Names{"H_Other"}));
    CHECK(game::skirmish_buy_list(d.rules, d.types, galactic::kNoIndex, false).empty());
    // mcx4 t04 (SKIRMISH_SETUP §2.7 "Buy limits 0xf0920", pre-game branch): cost <= budget; a Can_Be_Only_One type (H_Big)
    // already bought once is refused, any other type may be bought again.
    // ledger: verifies GameObjectType.Can_Be_Only_One
    {
        const uint32_t big = d.rules.find_type("H_Big"), mid = d.rules.find_type("H_Mid_A");
        CHECK(game::skirmish_buy_allowed(d.rules, d.types, big, 0, 900) && !game::skirmish_buy_allowed(d.rules, d.types, big, 0, 899));
        CHECK(!game::skirmish_buy_allowed(d.rules, d.types, big, 1, 100000));
        CHECK(game::skirmish_buy_allowed(d.rules, d.types, mid, 3, 500));
    }
    std::error_code ec;
    fs::remove_all(root, ec);
}

// #1605: follow the opening fleets through the controller's five-second delay and Attack_Move.
// The controller orders only the attackers on EotH Defence. Exclude bases and later fighter launches.
void test_menu_flybys(const game::GameData& data) {
    const auto config = game::load_attract_config(data.db.constants());
    CHECK(config.maps.size() >= 4);
    uint32_t seed = 1;
    for (const std::string& map : config.maps) {
        game::SessionSpec spec;
        spec.kind = game::SessionKind::Skirmish;
        spec.attract = true;
        spec.seed = ++seed;
        spec.skirmish_map = map;
        commands::CommandRecording rec;
        auto run = [&](int workers, CrcLog& log) {
            jobs::JobSystem js(jobs::JobSystemConfig{workers});
            game::GameSession session(data, js, spec);
            const bool replay = workers != 0;
            CHECK(session.start(nullptr, replay ? &rec : nullptr, replay ? nullptr : &rec));
            if (!session.started()) return;
            const auto destroyer = data.types.raw().find("Imperial_II_Star_Destroyer");
            struct Ship {
                objects::ObjectId id;
                bool ordered, orinda_destroyer;
                Vec3 start;
                Vec3 facing{};
                bool advanced = false, idle = false;
            };
            std::vector<Ship> fleet;
            size_t ordered = 0, destroyers = 0;
            namespace mv = tactical::movement;
            float worst = 0.0f;
            int last_tick = 0;
            float least_dot = 1.0f;
            float idle_dot = 1.0f;
            size_t measured = 0;
            // TR cycles scenes at 90 seconds. Inspect every tick through the close passes.
            std::vector<mv::FootRect> hulls;
            for (int tick = 1; tick <= 90 * 30; ++tick) {
                session.tick();
                const auto* mode = session.host().tactical();
                const auto* battle = session.battle();
                if (tick > 600 && !battle) break;  // combat can finish before the menu timer
                CHECK(mode && battle);
                if (!mode || !battle) return;
                last_tick = tick;
                const auto& store = mode->primary();
                if (tick <= 60) {
                    for (const auto& u : battle->units()) {
                        if (!store.alive(u.h) || battle->movement().view(u.id).max_speed <= 0.0f) continue;
                        if (std::any_of(fleet.begin(), fleet.end(), [&](const Ship& s) { return s.id == u.id; })) continue;
                        const bool moves = map != "End_Demo_Attract_EotH_Defence" || store.owner(u.h) == 1;
                        const bool isd = map == "End_Demo_Attract_Space_Orinda" && u.type == destroyer;
                        fleet.push_back({u.id, moves, isd, {}});
                        if (moves) ++ordered;
                        if (isd) ++destroyers;
                    }
                }
                hulls.clear();
                for (Ship& ship : fleet) {
                    const auto h = store.find(ship.id);
                    if (tick <= 120) CHECK(store.alive(h));
                    if (!store.alive(h) || store.dying(h)) continue;
                    const Vec3 p = store.position(h);
                    const Vec3 f = store.facing(h);
                    const auto& movement = battle->movement();
                    const bool idle = !movement.has_goal_of(ship.id) && !movement.turning_in_place(ship.id);
                    if (tick > 60) {
                        const float alignment = f.x * ship.facing.x + f.y * ship.facing.y;
                        least_dot = std::min(least_dot, alignment);
                        if (idle && ship.idle) idle_dot = std::min(idle_dot, alignment);
                    }
                    if (tick == 60) {
                        const auto type = data.types.name(store.type(h));
                        if (type == "Skirmish_Assertor_Star_Dreadnought") CHECK(f.x > 0.95f);  // Hapan station to the east
                        if (ship.orinda_destroyer) CHECK(f.x > 0.7f);  // their marker's yaw 0; two turn towards the enemy
                        if (type == "Home_One_Type") CHECK(f.y > 0.95f);
                        if (type == "Secutor_Star_Destroyer") CHECK(f.x < -0.5f);
                    }
                    ship.idle = idle;
                    ship.facing = f;
                    // Independently check the oriented model bounds, including their offset from
                    // the unit pivot. The two fleets can meet well after the opening flyby.
                    mv::AvoidObstacle o{};
                    if (mode->obstacle_of(h, o, true) && o.model) {
                        if (tick == 120) ++measured;
                        const auto& half = o.model->bound_h;
                        const mv::FootRect box{{o.box_c.x, o.box_c.y}, o.facing, half.y * o.scale, half.x * o.scale, false};
                        for (const auto& other : hulls) worst = std::max(worst, mv::foot_overlap_coefficient(box, other));
                        hulls.push_back(box);
                    }
                    if (tick == 120) ship.start = p;  // placement has settled, orders haven't fired
                    if (tick > 120 && tick <= 600 && ship.ordered) {
                        const float dx = p.x - ship.start.x, dy = p.y - ship.start.y;
                        if (dx * dx + dy * dy > 100.0f * 100.0f) ship.advanced = true;
                        if (tick == 360 && ship.orinda_destroyer) CHECK(dy < -100.0f);
                    }
                }
            }
            std::printf("%s through tick %d, maximum hull overlap %.5f, minimum heading dot %.6f, idle %.6f\n",
                        map.c_str(), last_tick, worst, least_dot, idle_dot);
            for (const Ship& ship : fleet)
                if (ship.ordered) CHECK(ship.advanced);
            CHECK(worst < 0.001f);     // rounding tolerance on the projected intervals
            CHECK(least_dot > 0.99f);  // no sudden heading jumps between ticks
            CHECK(idle_dot > 0.99999f);  // no uncommanded turn while parked
            CHECK(ordered >= 3 && measured == fleet.size());
            if (map == "End_Demo_Attract_Space_Orinda") CHECK(destroyers == 3);
            log = session.host().crc_log();
            std::printf("%s (%d workers): %zu ships, %zu ordered, %zu CRCs\n", map.c_str(), workers, fleet.size(), ordered, log.records.size());
        };
        CrcLog live, replay;
        run(0, live);
        run(2, replay);
        CHECK(!live.records.empty() && live.records.size() == replay.records.size() && !first_divergence(live, replay).diverged);
    }
}

#ifdef ALAMO_GAME_HAVE_AUDIO
// #1656: use the same installed mod stack for hardpoints, event definitions and sample archives.
void test_fire_audio(const game::GameData& data) {
    audio::AudioDatabase db;
    CHECK(db.load(*data.files));
    std::vector<uint32_t> types(data.types.size()), index;
    std::iota(types.begin(), types.end(), 0u);
    const auto tables = data.catalog->build_battle(types, index);
    const auto& combat = tables.combat;
    CHECK(tables.hardpoint_effects.size() == combat.hardpoints.size());
    if (tables.hardpoint_effects.size() != combat.hardpoints.size()) return;

    // Independent examples from the fighter, corvette, frigate and ground definitions.
    bool fighter = false, corvette = false, ion = false, infantry = false;
    size_t resolved = 0, silent = 0, unknown = 0;
    std::set<uint32_t> events;
    for (uint32_t t : types) {
        const auto& unit = combat.units[index[t]];
        const auto own = data.types.get_string(t, "SFXEvent_Fire");
        auto check = [&](std::string_view source, std::string_view hardpoint) {
            const auto event = game::GameAudioHost::fire_event(hardpoint, own);
            if (event.empty()) {
                ++silent;
                std::printf("TR no fire event: %s / %s\n", std::string(data.types.name(t)).c_str(), std::string(source).c_str());
                return;
            }
            const auto id = db.find_sfx(event);
            if (id == audio::kNoEvent) {
                ++unknown;
                std::printf("TR unknown fire event: %s / %s / %s\n", std::string(data.types.name(t)).c_str(),
                            std::string(source).c_str(), std::string(event).c_str());
                return;
            }
            ++resolved;
            events.insert(id);
        };
        if (unit.weapon_projectile >= 0) {
            check("unit", {});
            if (data.types.name(t) == "Backwater_Soldier_Grenadier") infantry = own == "Unit_Grenade_Throw";
        }
        for (uint32_t i : unit.hardpoints) {
            const auto& hp = combat.hardpoints[i];
            if (hp.projectile < 0 && hp.blast_projectile < 0) continue;
            const auto& sound = tables.hardpoint_effects[i].fire_sfx;
            check(hp.name, sound);
            if (hp.name == "HP_Xwing_00") fighter = sound == "Unit_X_Wing_Fire";
            if (hp.name == "HP_Corellian_Corvette_01") corvette = sound == "Unit_Rebel_Ship_Laser_Fire";
            if (hp.name == "HP_MC80_Liberty_Ion_01") ion = sound == "Unit_Ion_Fire";
        }
    }
    CHECK(fighter && corvette && ion && infantry);
    // TR adds a second sample to the stock ion event and inherits the Preset_GUNS mix.
    const auto ion_id = db.find_sfx("Unit_Ion_Fire");
    CHECK(ion_id != audio::kNoEvent);
    if (ion_id != audio::kNoEvent) {
        const auto& e = db.sfx()[ion_id];
        const std::vector<std::string> expected{"GUN_Ion_1.wav", "GUN_Ion_2.wav"};
        CHECK(e.samples == expected);
        CHECK(e.min_volume == 75 && e.max_volume == 75 && e.min_pitch == 95 && e.max_pitch == 105 && e.max_instances == 3);
    }

    audio::GameSampleConfig config;
    if (data.vfs) config.sfx_megs = audio::GameSampleSource::default_sfx_megs(*data.vfs, config.language);
    audio::GameSampleSource samples(*data.files, config);
    size_t missing = 0, checked = 0;
    for (uint32_t id : events) {
        const auto& e = db.sfx()[id];
        for (const auto& file : e.samples) {
            ++checked;
            if (samples.exists({e.is_3d ? audio::Bus::Sfx3D : audio::Bus::Sfx2D, file})) continue;
            ++missing;
            std::printf("TR missing sample: %s / %s\n", e.name.c_str(), file.c_str());
        }
    }
    std::printf("TR fire audio: %zu resolved, %zu silent, %zu unknown, %zu events, %zu samples, %zu missing\n",
                resolved, silent, unknown, events.size(), checked, missing);
    // TR 3.5.1 has 83 unit and 340 hardpoint rows without a declared sound. Allow the mod to fill these in.
    CHECK(silent <= 423);
    CHECK(unknown == 0 && checked > 0 && missing == 0);
}
#endif

game::SessionSpec tr_campaign() {
    game::SessionSpec spec;
    spec.kind = game::SessionKind::Campaign;
    spec.campaign = "KnownSmall_Era_1_Rebel";
    spec.faction = "Rebel";
    return spec;
}

// Starts it and lets its scripts set the galaxy up.
bool start_tr_campaign(game::GameSession& s) {
    CHECK(s.start());
    for (int i = 0; i < 300 && s.started(); ++i) s.tick();
    return s.started();
}

PlanetIndex planet_named(const galactic::GalacticSim& g, std::string_view name) {
    const auto& names = g.map().planets.name;
    const auto it = std::find_if(names.begin(), names.end(), [&](const std::string& n) { return ascii_iequals(n, name); });
    CHECK(it != names.end());
    return it == names.end() ? kInvalidPlanet : static_cast<PlanetIndex>(it - names.begin());
}

// #2287: danger does not bind a hidden fleet, so Han Solo's shortest way to Bomis Koori leads over Deep Space, which the
// campaign's story closes. He flies past it.
void test_hidden_fleet_passes_closed_system(const game::GameData& m) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::GameSession s(m, js, tr_campaign());
    if (!start_tr_campaign(s)) return;
    galactic::GalacticSim& g = *s.host().galactic_mode()->sim();
    const PlanetIndex endor = planet_named(g, "Endor"), closed = planet_named(g, "Katana_Space"), target = planet_named(g, "Bomis_Koori");
    if (std::max({endor, closed, target}) == kInvalidPlanet) return;
    const std::vector<uint32_t> fleets = g.fleets_at(endor, g.local_player());
    const auto han = std::find_if(fleets.begin(), fleets.end(), [&](uint32_t f) {
        return m.rules.types[g.store().type(g.fleets()[f].contents.front())].name == "Han_Solo_Team";
    });
    CHECK(han != fleets.end() && g.is_planet_hidden(closed));
    if (han == fleets.end()) return;
    CHECK(g.move_fleet(g.local_player(), *han, target) == commands::RejectReason::None);
    CHECK(g.fleets()[*han].path == (std::vector<PlanetIndex>{endor, closed, target}));
    for (int i = 0; i < 6000 && g.fleets()[*han].moving; ++i) s.tick();
    CHECK(!g.fleets()[*han].moving && g.fleets()[*han].planet == target);
}

// #1819: the mod's own script gives AI planets their structures and moves a planet to another owner. Bakura starts as retail
// shows it. When the Empire takes Thyferra, the Warlords' starbase there goes (retail has no object the script could move to
// another Warlords planet, 0x400b40) and the script builds the Empire's own.
void test_ai_planet_structures(const game::GameData& m) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::GameSession s(m, js, tr_campaign());
    if (!start_tr_campaign(s)) return;
    const galactic::GalacticSim& g = *s.galaxy();
    const PlanetIndex bakura = planet_named(g, "Bakura"), thyferra = planet_named(g, "Thyferra"), rintonne = planet_named(g, "Rintonne");
    if (std::max({bakura, thyferra, rintonne}) == kInvalidPlanet) return;

    std::multiset<std::string> orbit;
    for (const objects::ObjectHandle h : g.planets()[bakura].structures)
        if (!g.is_live_ground_structure(h)) orbit.insert(m.rules.types[g.store().type(h)].name);
    CHECK(g.planets()[bakura].starbase_level == 3 && g.ground_structure_count(bakura) == 3);
    CHECK(orbit.count("Greater_Maldrood_Shipyard_Level_Two") == 1 && orbit.count("Secondary_Golan_One") == 1);

    const int32_t warlords = g.player_of_faction("Warlords"), empire = g.player_of_faction("Empire");
    CHECK(g.planets()[thyferra].owner == warlords && g.planets()[thyferra].starbase_level == 4);
    CHECK(g.planets()[rintonne].owner == warlords && g.planets()[rintonne].starbase_level == 3);
    std::vector<uint32_t> bases;
    for (PlanetIndex p = 0; p < g.planets().size(); ++p) bases.push_back(g.starbase_type(p));

    // regime-isard.lua's call, in the first campaign script that has the mod's planet library.
    bool ran = false;
    sim::StorySession& story = *s.host().story();
    for (size_t set = 0; set < story.plot_set_count() && !ran; ++set)
        for (uint32_t plot = 0; plot < story.model(set).plot_count() && !ran; ++plot) {
            lua::LuaVm* vm = story.model(set).script_vm(plot);
            if (!vm || !vm->run("assert(ChangePlanetOwnerAndPopulate)", "probe")) continue;
            std::string err;
            ran = vm->run("local e = Find_Player('Empire') ChangePlanetOwnerAndPopulate(FindPlanet('Thyferra'), e, 2000, e, false)", "handover", &err);
            if (!ran) std::printf("TR handover: %s\n", err.c_str());
        }
    CHECK(ran);
    s.tick();
    CHECK(g.planets()[thyferra].owner == empire && g.planets()[thyferra].starbase_owner == empire && g.planets()[thyferra].starbase_level == 4);
    for (PlanetIndex p = 0; p < g.planets().size(); ++p)
        if (p != thyferra) CHECK(g.starbase_type(p) == bases[p]);
}

// The type of a unit the player starts with.
uint32_t own_type(const galactic::GalacticSim& g, int32_t me, galactic::UnitKind kind) {
    const auto& types = g.rules().types;
    for (const objects::ObjectHandle h : g.store().owned_by(me)) {
        const uint32_t t = g.store().type(h);
        if (t < types.size() && types[t].kind == kind && !types[t].named_hero) return t;
    }
    return galactic::kNoIndex;
}

// Sends one ship from a planet of the player's: an arrival starts the battle.
void attack_orbit(galactic::GalacticSim& g, int32_t me, PlanetIndex at) {
    const auto home = std::find_if(g.planets().begin(), g.planets().end(), [&](const galactic::PlanetState& p) { return p.is_planet && p.owner == me; });
    const objects::ObjectHandle ship =
        g.spawn_unit(me, static_cast<PlanetIndex>(home - g.planets().begin()), own_type(g, me, galactic::UnitKind::SpaceUnit));
    const auto fleet = std::find_if(g.fleets().begin(), g.fleets().end(), [&](const galactic::FleetState& f) {
        return f.alive && std::find(f.contents.begin(), f.contents.end(), ship) != f.contents.end();
    });
    CHECK(ship && fleet != g.fleets().end() &&
          g.move_fleet_direct(me, static_cast<uint32_t>(fleet - g.fleets().begin()), at) == commands::RejectReason::None);
}

void clear_orbit(galactic::GalacticSim& g, PlanetIndex at) {
    for (const uint32_t f : g.fleets_at(at, g.planets()[at].owner)) {
        const std::vector<objects::ObjectHandle> ships = g.fleets()[f].contents;
        for (const objects::ObjectHandle h : ships) g.destroy_object(h);
    }
    CHECK(g.replace_starbase(at, galactic::kNoIndex));
}

// Invades with one company; the orbit must be clear.
void attack_surface(game::GameSession& s, galactic::GalacticSim& g, int32_t me, PlanetIndex at) {
    const objects::ObjectHandle company = g.spawn_unit(me, at, own_type(g, me, galactic::UnitKind::GroundUnit));
    CHECK(g.launch_units(me, at, std::vector<objects::ObjectHandle>{company}) == commands::RejectReason::None);
    s.tick();
    commands::EventData invade(commands::EventType::Invade);
    invade.set("planet", static_cast<uint32_t>(g.store().id(g.planets()[at].object)));
    CHECK(s.submit(std::move(invade)).ok());
}

// Plays until a battle starts.
void play_to_battle(game::GameSession& s) {
    for (int i = 0; i < 3000 && !s.in_battle(); ++i) {
        if (s.battle_choice_pending()) (void)s.choose_battle(galactic::BattleChoice::Fight);
        s.tick();
    }
}

// Plays until a battle starts; true when it is the one at `at`.
bool fight_at(game::GameSession& s, PlanetIndex at) {
    play_to_battle(s);
    return s.in_battle() && s.battles()->conflicts().active_request().info.planet == at;
}

// #1819: what stands on an AI planet is what its battle gets: the starbase and the orbital structures in space, the ground
// buildings on land.
void test_ai_planet_battle_entry(const game::GameData& m, std::string_view name, bool space) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::GameSession s(m, js, tr_campaign());
    if (!start_tr_campaign(s)) return;
    galactic::GalacticSim& g = *s.host().galactic_mode()->sim();
    const objects::ObjectStore& galaxy = g.store();
    const PlanetIndex at = planet_named(g, name);
    if (at == kInvalidPlanet) return;
    const galactic::PlanetState& planet = g.planets()[at];
    const int32_t me = s.local_player();
    if (space) {
        attack_orbit(g, me, at);
    } else {
        clear_orbit(g, at);
        attack_surface(s, g, me, at);
    }
    CHECK(fight_at(s, at));
    if (!s.in_battle()) return;

    const auto type_name = [&](objects::ObjectHandle h) { return m.rules.types[galaxy.type(h)].name; };
    std::multiset<std::string> on_planet, in_battle;
    if (space) on_planet.insert(type_name(planet.starbase));
    for (const objects::ObjectHandle h : planet.structures)  // but not the mod's bookkeeping markers, which have no battle model
        if (const std::string n = type_name(h); g.is_live_ground_structure(h) != space && n != "AI_Category_Dummy" && !n.starts_with("INFLUENCE_"))
            on_planet.insert(n);
    std::set<objects::ObjectId> sources;
    const objects::ObjectStore& battle = s.host().modes().top_tactical()->primary();
    for (const objects::ObjectHandle h : battle.all_objects())
        if (battle.alive(h)) sources.insert(battle.parent_mode_id(h));
    for (const objects::ObjectId id : sources)
        if (const objects::ObjectHandle h = galaxy.find(id);
            h && (h == planet.starbase || std::find(planet.structures.begin(), planet.structures.end(), h) != planet.structures.end()))
            in_battle.insert(type_name(h));
    std::printf("TR %.*s, %s battle: %zu structures on the planet, %zu in the battle\n", static_cast<int>(name.size()), name.data(), space ? "space" : "land",
                on_planet.size(), in_battle.size());
    CHECK(on_planet.size() >= 2 && in_battle == on_planet);
}

// The mod's land battle script asks the galaxy which heroes are in orbit and adds their companies to the reserves: Ackbar
// (`in_orbit`) brings Wedge's Rogue team, which lands and takes an order as any other. It asks for the human player too, who
// has a galactic AI by the campaign's type SandboxHuman.
void test_orbit_hero_brings_company(const game::GameData& m, bool in_orbit) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::GameSession s(m, js, tr_campaign());
    if (!start_tr_campaign(s)) return;
    galactic::GalacticSim& g = *s.host().galactic_mode()->sim();
    const int32_t me = s.local_player();
    const PlanetIndex at = planet_named(g, "Duro");
    const objects::TypeIndex ackbar = m.types.resolve_name("Ackbar_Home_One"), rogues = m.types.resolve_name("Wedge_Antilles_Rogue_Team");
    CHECK(ackbar != objects::kNone && rogues != objects::kNone);
    if (at == kInvalidPlanet || rogues == objects::kNone) return;
    const auto fleet = std::find_if(g.fleets().begin(), g.fleets().end(), [&](const galactic::FleetState& f) {
        return f.alive && f.owner == me &&
               std::any_of(f.contents.begin(), f.contents.end(), [&](objects::ObjectHandle h) { return g.store().type(h) == ackbar; });
    });
    CHECK(fleet != g.fleets().end());
    if (fleet == g.fleets().end()) return;
    const objects::ObjectHandle ship =
        *std::find_if(fleet->contents.begin(), fleet->contents.end(), [&](objects::ObjectHandle h) { return g.store().type(h) == ackbar; });
    const auto in_orbit_now = [&] {
        const std::vector<uint32_t> fleets = g.fleets_at(at, me);
        return std::any_of(fleets.begin(), fleets.end(), [&](uint32_t f) {
            const auto& contents = g.fleets()[f].contents;
            return std::find(contents.begin(), contents.end(), ship) != contents.end();
        });
    };
    clear_orbit(g, at);
    if (in_orbit) {
        CHECK(g.move_fleet_direct(me, static_cast<uint32_t>(fleet - g.fleets().begin()), at) == commands::RejectReason::None);
        for (int i = 0; i < 6000 && !in_orbit_now(); ++i) s.tick();
    }
    CHECK(in_orbit_now() == in_orbit);
    attack_surface(s, g, me, at);
    CHECK(fight_at(s, at));
    if (!s.in_battle()) return;
    for (int i = 0; i < 300; ++i) s.tick();
    const auto waiting = [&] {
        std::vector<objects::ObjectId> out;
        for (const auto& r : sim::LiveBattleReadView(*s.battle()).reserves(me))
            if (r.type == rogues) out.push_back(r.galactic_id);
        return out;
    };
    const std::vector<objects::ObjectId> team = waiting();
    CHECK(team.size() == (in_orbit ? 1u : 0u));
    if (team.size() != 1) return;

    const sim::TacticalMode& mode = *s.host().modes().top_tactical();
    const objects::ObjectStore& battle = mode.primary();
    std::set<uint32_t> members;
    for (const auto& [type, count] : m.crules.type(rogues).members) members.insert(type);
    const auto landed = [&] {
        std::vector<objects::ObjectId> out;
        for (const objects::ObjectHandle h : battle.all_objects())
            if (battle.alive(h) && battle.owner(h) == me && members.count(static_cast<uint32_t>(battle.type(h))) &&
                s.battle()->movement().has_unit(battle.id(h)))
                out.push_back(battle.id(h));
        return out;
    };
    CHECK(!members.empty() && landed().empty());
    // The first valid drop point around the player's objects (his reinforcement points are among them).
    const auto drop_point = [&]() -> std::optional<Vec3> {
        for (const objects::ObjectHandle h : battle.all_objects()) {
            if (!battle.alive(h) || battle.owner(h) != me) continue;
            const Vec3 c = battle.position(h);
            for (float dx = -400.0f; dx <= 400.0f; dx += 50.0f)
                for (float dy = -400.0f; dy <= 400.0f; dy += 50.0f)
                    if (s.battle()->reinforce_point_ok(mode, me, team[0], c.x + dx, c.y + dy)) return Vec3{c.x + dx, c.y + dy, c.z};
        }
        return std::nullopt;
    };
    const std::optional<Vec3> drop = drop_point();
    CHECK(drop.has_value());
    if (!drop) return;
    CHECK(s.submit(commands::EventData(commands::EventType::Reinforce).set("unit", static_cast<uint32_t>(team[0])).set_f("x", drop->x).set_f("y", drop->y)).ok());
    for (int i = 0; i < 1800 && s.in_battle() && landed().size() < members.size(); ++i) s.tick();
    CHECK(s.in_battle());
    if (!s.in_battle()) return;
    CHECK(waiting().empty());
    for (int i = 0; i < 300 && s.in_battle(); ++i) s.tick();  // out of the landing craft
    const std::vector<objects::ObjectId> units = landed();
    CHECK(!units.empty());
    if (units.empty() || !s.in_battle()) return;
    const Vec3 before = battle.position(battle.find(units[0]));
    commands::EventData move(commands::EventType::MoveToPositionFacing);
    move.set_f("x", before.x + 200.0f).set_f("y", before.y).set_f("angle", 0.0f).set_ids("units", {static_cast<uint32_t>(units[0])});
    CHECK(s.submit(std::move(move)).ok());
    float moved = 0.0f;
    for (int i = 0; i < 300; ++i) {
        s.tick();
        if (!s.in_battle() || !battle.alive(battle.find(units[0]))) break;
        const Vec3 p = battle.position(battle.find(units[0]));
        moved = std::max(moved, std::abs(p.x - before.x) + std::abs(p.y - before.y));
    }
    std::printf("TR Rogue team: %zu units landed, the first moved %.0f\n", units.size(), static_cast<double>(moved));
    CHECK(moved > 50.0f);
}

// #2179: the mod names a plots file for each fighting faction and one for every space battle: all of them run, each for the
// player whose galactic plot named it, and none of their scripts fails.
void test_space_battle_plots(const game::GameData& m) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::GameSession s(m, js, tr_campaign());
    if (!start_tr_campaign(s)) return;
    galactic::GalacticSim& g = *s.host().galactic_mode()->sim();
    const PlanetIndex at = planet_named(g, "Duro");
    if (at == kInvalidPlanet) return;
    attack_orbit(g, s.local_player(), at);
    CHECK(fight_at(s, at));
    if (!s.in_battle()) return;
    const sim::StorySession& story = *s.host().story();
    const size_t before = story.lua_messages().size();
    std::map<std::string, std::string> files;  // file -> the faction it runs for
    for (const sim::TacticalPlots& f : story.tactical_plots()) {
        const std::string faction = ascii_upper(g.rules().factions[g.players()[static_cast<size_t>(f.player)].faction].name);
        std::printf("TR space battle: %s runs %s\n", faction.c_str(), f.file.c_str());
        files[ascii_upper(f.file.substr(f.file.find_last_of('\\') + 1))] = faction;
    }
    const std::string own = "STORY_PLOTS_GENERIC_SPACE_";
    size_t factions = 0;
    for (const auto& [file, faction] : files) {
        if (!file.starts_with(own)) continue;
        ++factions;
        // the campaign gives the neutral forces' plots the Underworld's file
        CHECK(file == own + (faction == "INDEPENDENT_FORCES" ? "UNDERWORLD" : faction) + ".XML");
    }
    CHECK(files.count(own + "REBEL.XML") == 1 && factions > 2 && files["STORY_PLOTS_TACTICAL_UNIVERSAL_SPACE.XML"] == "INDEPENDENT_FORCES");
    for (int i = 0; i < 600 && s.in_battle(); ++i) s.tick();
    for (size_t i = before; i < story.lua_messages().size(); ++i) std::printf("  story: %s\n", story.lua_messages()[i].c_str());
    CHECK(s.in_battle() && story.lua_messages().size() == before);
}

// The Fleet Builder's battle, in its setup. The mod's own tactical script runs `code`.
bool start_fleet_builder(game::GameSession& s) {
    CHECK(s.start());
    if (!s.started()) return false;
    play_to_battle(s);
    for (int i = 0; i < 200 && s.in_battle(); ++i) s.tick();
    CHECK(s.in_battle());
    return s.in_battle();
}
bool run_battle_script(game::GameSession& s, const char* code) {
    const lua::StoryModel* model = s.host().story() ? s.host().story()->tactical_model() : nullptr;
    for (uint32_t plot = 0; model && plot < model->plot_count(); ++plot)
        if (lua::LuaVm* vm = model->script_vm(plot)) {
            std::string err;
            const bool ran = vm->run(code, "test", &err);
            if (!ran) std::printf("TR battle script: %s\n", err.c_str());
            return ran;
        }
    return false;
}
game::SessionSpec fleet_builder() {
    game::SessionSpec spec;
    spec.kind = game::SessionKind::Campaign;
    spec.seed = 1;
    spec.campaign = "Campaign_InstantAction_Rebel";
    spec.faction = "Rebel";
    return spec;
}
objects::ObjectHandle battle_object(const objects::ObjectStore& battle, const game::GameData& m, std::string_view type) {
    for (const objects::ObjectHandle h : battle.all_objects())
        if (battle.alive(h) && ascii_iequals(m.rules.types[battle.type(h)].name, type)) return h;
    return {};
}

// #2254: the mod spreads its ship names over fifteen ShipNameTextFiles elements; these two types are in the first and the third.
void test_ship_names(const game::GameData& m) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::GameSession s(m, js, fleet_builder());
    if (!start_fleet_builder(s)) return;
    CHECK(run_battle_script(s, "local at = Find_First_Object('Attacker Entry Position') "
                               "Spawn_Unit(Find_Object_Type('MC80B'), at, Find_Player('Rebel')) "
                               "Spawn_Unit(Find_Object_Type('Imperial_I_Star_Destroyer'), at, Find_Player('Empire'))"));
    for (int i = 0; i < 5; ++i) s.tick();
    const objects::ObjectStore& battle = s.host().modes().top_tactical()->primary();
    for (const char* type : {"MC80B", "Imperial_I_Star_Destroyer"}) {
        const objects::ObjectHandle ship = battle_object(battle, m, type);
        const std::string name(s.host().ship_name_of(battle, ship));
        std::printf("TR ship names: %s is %s\n", type, name.empty() ? "nameless" : name.c_str());
        CHECK(ship && name.size() > 2);
    }
}

// #1841: through the setup, in which the mod's script has allied every faction, an AI player's ship stays where it arrived
// (retail, two runs: the Imperial I does not move). The mod's battle start button makes the factions enemies: then it attacks.
void test_setup_ai_waits(const game::GameData& m) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::GameSession s(m, js, fleet_builder());
    if (!start_fleet_builder(s)) return;
    CHECK(run_battle_script(s, "Spawn_Unit(Find_Object_Type('MC80B'), Find_First_Object('Attacker Entry Position'), Find_Player('Rebel')) "
                               "Spawn_Unit(Find_Object_Type('Imperial_I_Star_Destroyer'), Find_Hint('STORY_TRIGGER_ZONE_00', "
                               "'instantaction-faction-switcher'), Find_Player('Empire'))"));
    const objects::ObjectStore& battle = s.host().modes().top_tactical()->primary();
    const objects::ObjectHandle ship = battle_object(battle, m, "Imperial_I_Star_Destroyer");
    CHECK(static_cast<bool>(ship));
    if (!ship) return;
    const auto travelled = [&](int ticks) {
        const auto from = battle.position(ship);
        for (int i = 0; i < ticks && s.in_battle(); ++i) s.tick();
        const auto to = battle.position(ship);
        return s.in_battle() && battle.alive(ship) ? std::hypot(to.x - from.x, to.y - from.y) : 0.0f;
    };
    travelled(300);  // it arrives
    const float setup = travelled(1500);
    s.host().story()->notify_ui({sim::StoryUiEvent::ClickGui, s.local_player(), 0, "b_camera_t", true});
    const float fight = travelled(4000);  // it turns and fires from where it is until the MC80B is gone, then flies on
    std::printf("TR Fleet Builder: the AI's Imperial I moved %.0f in the setup, %.0f in the fight\n", static_cast<double>(setup),
                static_cast<double>(fight));
    CHECK(setup < 1.0f && fight > 100.0f);
}

// #2147: two Freerunner companies travel with a ship into a space battle: each is there as its transport and no tank is.
void test_companies_in_space_battle(const game::GameData& m) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::GameSession s(m, js, tr_campaign());
    if (!start_tr_campaign(s)) return;
    galactic::GalacticSim& g = *s.host().galactic_mode()->sim();
    const int32_t me = s.local_player();
    const PlanetIndex at = planet_named(g, "Duro");
    const auto home = static_cast<PlanetIndex>(
        std::find_if(g.planets().begin(), g.planets().end(), [&](const galactic::PlanetState& p) { return p.is_planet && p.owner == me; }) - g.planets().begin());
    const objects::TypeIndex company = m.types.resolve_name("New_Republic_Freerunner_Company"), transport = m.types.resolve_name("Gallofree_Transport_Tanks"),
                             tank = m.types.resolve_name("Freerunner");
    CHECK(company != objects::kNone && transport != objects::kNone && tank != objects::kNone);
    if (at == kInvalidPlanet || company == objects::kNone) return;
    const objects::ObjectHandle ship = g.spawn_unit(me, home, own_type(g, me, galactic::UnitKind::SpaceUnit));
    const std::vector<objects::ObjectHandle> companies = {g.spawn_unit(me, home, company), g.spawn_unit(me, home, company)};
    CHECK(ship && companies[0] && companies[1]);
    const uint32_t fleet = g.lift_into_new_fleet(me, home, std::vector<objects::ObjectHandle>{ship, companies[0], companies[1]});
    CHECK(g.move_fleet_direct(me, fleet, at) == commands::RejectReason::None);
    CHECK(fight_at(s, at));
    if (!s.in_battle()) return;
    s.tick();
    const objects::ObjectStore& battle = s.host().modes().top_tactical()->primary();
    std::multiset<objects::ObjectId> flying;
    size_t tanks = 0;
    for (const objects::ObjectHandle h : battle.all_objects()) {
        if (!battle.alive(h) || battle.owner(h) != me) continue;
        if (battle.type(h) == transport) flying.insert(battle.parent_mode_id(h));
        tanks += battle.type(h) == tank ? 1u : 0u;
    }
    std::printf("TR companies in space: %zu transports, %zu tanks\n", flying.size(), tanks);
    CHECK(tanks == 0 && flying == (std::multiset<objects::ObjectId>{g.store().id(companies[0]), g.store().id(companies[1])}));
}

void test_ai_planets(const game::GameData& m) {
    test_hidden_fleet_passes_closed_system(m);
    test_ai_planet_structures(m);
    for (const char* planet : {"Bakura", "Duro"})
        for (const bool space : {true, false}) test_ai_planet_battle_entry(m, planet, space);
}

// #2178: every player's plots hear of every battle. In the base game a story campaign's first mission still gets its own
// plots (`mission`), an attack in a sandbox campaign (no `mission`) none, and nothing goes wrong in a script.
void test_base_campaign_battle(const game::GameData& d, const char* campaign, const char* faction, std::string_view mission) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::SessionSpec spec = tr_campaign();
    spec.campaign = campaign;
    spec.faction = faction;
    game::GameSession s(d, js, spec);
    CHECK(s.start());
    if (!s.started()) return;
    galactic::GalacticSim& g = *s.host().galactic_mode()->sim();
    if (mission.empty()) {
        const auto enemy = std::find_if(g.planets().begin(), g.planets().end(), [&](const galactic::PlanetState& p) {
            return p.is_planet && p.owner != s.local_player() && p.owner >= 0 && p.owner != g.neutral_player() && p.starbase_level > 0;
        });
        CHECK(enemy != g.planets().end());
        if (enemy == g.planets().end()) return;
        attack_orbit(g, s.local_player(), static_cast<PlanetIndex>(enemy - g.planets().begin()));
    }
    play_to_battle(s);
    CHECK(s.in_battle());
    if (!s.in_battle()) return;
    const sim::StorySession& story = *s.host().story();
    std::vector<sim::TacticalPlots> own;
    if (!mission.empty()) own.push_back({s.local_player(), std::string(mission)});
    for (const sim::TacticalPlots& f : story.tactical_plots()) std::printf("%s: first battle: player %d runs %s\n", campaign, f.player, f.file.c_str());
    CHECK(std::ranges::equal(story.tactical_plots(), own));
    for (int i = 0; i < 300 && s.in_battle(); ++i) s.tick();
    for (const std::string& m : story.lua_messages()) std::printf("  story: %s\n", m.c_str());
    CHECK(story.lua_messages().empty());
}

// All base-FoC checks on a single shared_foc_data() load: shipped skirmish forces, AI_Player_Control resolution,
// campaign battle plots (#2178), multiplayer extra factions (#699), and skirmish buy lists (SKIRMISH_SETUP §2.7).
void test_foc() {
    std::string err;
    const game::GameData* d_ptr = alamo::test::shared_foc_data(&err);
    if (!d_ptr) {
        if (err.empty()) {
            std::printf("shipped FoC data: skipped (ALAMO_FOC_DATA not set)\n");
            return;
        }
        std::printf("FAIL load_game_data (FoC): %s\n", err.c_str());
        ++g_fail;
        return;
    }
    const game::GameData& d = *d_ptr;
    for (const galactic::FactionRules& f : d.rules.factions) {
        if (!f.is_playable) continue;
        const auto it = d.skirmish_forces.find(ascii_upper(f.name));
        CHECK(it != d.skirmish_forces.end());
        if (it == d.skirmish_forces.end()) continue;
        const Names fleet = game::default_skirmish_fleet(d, f.name), ground = game::default_skirmish_ground(d, f.name);
        std::printf("shipped %s: fleet", f.name.c_str());
        for (const std::string& n : fleet) std::printf(" %s", n.c_str());
        std::printf("; ground");
        for (const std::string& n : ground) std::printf(" %s", n.c_str());
        std::printf("\n");
        CHECK(ground == it->second.land);  // as written: every name is a ground unit
        // Space: the list as written, behind a [port] hyperspace leader when the list has no hyperspace member.
        CHECK(fleet.size() >= it->second.space.size() && it->second.space.size() >= 1);
        CHECK(std::equal(it->second.space.begin(), it->second.space.end(), fleet.end() - static_cast<std::ptrdiff_t>(it->second.space.size())));
    }
    CHECK(d.ai != nullptr);
    const ai::AiDefinitions* defs = d.ai ? &d.ai->defs : nullptr;
    // the types the port's old built-in table gave (Empire -> BasicEmpire, Rebel -> BasicRebel, Underworld ->
    // AI_Player_Underworld, others none) come from the shipped Basic_AI in skirmishes. Campaigns read their
    // AI_Player_Control pairs (no pair = no AI), as ai::campaign_ai_type.
    const auto old_table = [](const std::string& f) -> std::string {
        if (f == "Empire") return "BasicEmpire";
        if (f == "Rebel") return "BasicRebel";
        if (f == "Underworld") return "AI_Player_Underworld";
        return {};
    };
    for (const galactic::FactionRules& f : d.rules.factions) {
        CHECK(game::resolve_ai_type(f.name, d.basic_ai, nullptr, defs) == old_table(f.name));
        for (const data::CampaignDef& c : d.db.campaigns()) {
            std::string want = d.basic_ai.count(ascii_upper(f.name)) ? ai::campaign_ai_type(c.ai_player_control, d.basic_ai, f.name, false) : std::string();
            if (defs && !want.empty() && !defs->find_player(want)) want.clear();
            if (game::resolve_ai_type(f.name, d.basic_ai, &c.ai_player_control, defs) != want) {
                std::printf("FAIL campaign %s faction %s\n", c.name.c_str(), f.name.c_str());
                ++g_fail;
            }
        }
    }
    test_base_campaign_battle(d, "Sandbox_Equal_Footing_Empire", "Empire", "");
    test_base_campaign_battle(d, "Full_Story_Campaign_Underworld", "Underworld", "Story_Plots_Underworld_M01_LAND.xml");
    auto count = [&](const game::GameData& g, const char* f, bool land, bool heroes, bool mp) { return buy_names(g, f, land, heroes, mp).size(); };
    for (const char* f : {"Empire", "Rebel", "Underworld"}) {
        const Names sp = buy_names(d, f, false), ld = buy_names(d, f, true);
        std::printf("buy list FoC %s: space %zu (heroes on %zu, MP-listed %zu), land %zu (heroes on %zu, MP-listed %zu); first: %s / %s\n", f,
                    sp.size(), count(d, f, false, true, false), count(d, f, false, false, true), ld.size(), count(d, f, true, true, false),
                    count(d, f, true, false, true), sp.empty() ? "-" : sp[0].c_str(), ld.empty() ? "-" : ld[0].c_str());
    }
    // #699 (0x2926c0 [H]): FoC tags Pirates, Neutral, Hostile, Sarlacc (Factions.xml) and Hutts (Expansion_Factions.xml), none playable: a skirmish gets
    // those five players after the slots, in FactionFiles order (#685 row 3).
    {
        std::vector<std::string> mp;
        for (const uint32_t f : d.rules.multiplayer_extra_factions()) mp.push_back(d.rules.factions[f].name);
        CHECK((mp == std::vector<std::string>{"Pirates", "Neutral", "Hostile", "Sarlacc", "Hutts"}));
    }
    // §2.7: Empire space 23 rows, 20 without named heroes.
    CHECK(count(d, "Empire", false, true, false) == 23 && count(d, "Empire", false, false, false) == 20);
    const Names e = buy_names(d, "Empire", false);
    CHECK(std::find(e.begin(), e.end(), "Executor_Super_Star_Destroyer") != e.end());  // a story type with a tab and a cost
}

void test_eaw() {
    std::string err;
    const game::GameData* base = alamo::test::shared_eaw_data(&err);
    if (!base) {
        if (err.empty()) {
            std::printf("base game story campaigns: skipped (ALAMO_EAW_DATA not set)\n");
            return;
        }
        std::printf("FAIL load_game_data (EaW): %s\n", err.c_str());
        ++g_fail;
        return;
    }
    test_base_campaign_battle(*base, "Full_Story_Campaign_Rebel", "Rebel", "Story_Plots_Rebel_ActI_M01_SPACE.xml");
    test_base_campaign_battle(*base, "Full_Story_Campaign_Empire", "Empire", "Story_Plots_Empire_ActI_M02_LAND.xml");
}

void test_tr_buy_list(const game::GameData& m) {
    auto count = [&](const game::GameData& g, const char* f, bool land, bool heroes, bool mp) { return buy_names(g, f, land, heroes, mp).size(); };
    for (const char* f : {"Empire", "Rebel"}) {
        const Names sp = buy_names(m, f, false, false, true), ld = buy_names(m, f, true, false, true);
        std::printf("buy list TR %s: space %zu -> %zu, land %zu -> %zu (heroes on, rules 1-4 only: %zu / %zu); first: %s / %s\n", f,
                    count(m, f, false, false, false), sp.size(), count(m, f, true, false, false), ld.size(), count(m, f, false, true, false),
                    count(m, f, true, true, false), sp.empty() ? "-" : sp[0].c_str(), ld.empty() ? "-" : ld[0].c_str());
        for (const std::string& n : sp)
            if (n.rfind("Option_", 0) == 0 || n.rfind("Cheat_", 0) == 0 || n.rfind("ZLayer_", 0) == 0 || n == "Dummy_Treaty_Victory") {
                std::printf("FAIL TR %s space list keeps marker %s\n", f, n.c_str());
                ++g_fail;
            }
    }
    // §2.7: rules 1-4 list the TR option / cheat markers (Empire space 407 rows with heroes); the interim rule keeps 106 / 38.
    const Names all = buy_names(m, "Empire", false, true, false);
    CHECK(std::find(all.begin(), all.end(), "Cheat_Give_Credits") != all.end());
    CHECK(count(m, "Empire", false, true, false) == 407 && count(m, "Empire", true, true, false) == 63);
    CHECK(count(m, "Empire", false, true, true) == 106 && count(m, "Empire", true, true, true) == 38);
}

void test_tr_battles(const game::GameData& m) {
    for (const bool in_orbit : {true, false}) test_orbit_hero_brings_company(m, in_orbit);
    test_space_battle_plots(m);
    test_ship_names(m);
    test_setup_ai_waits(m);
    test_companies_in_space_battle(m);
#ifdef ALAMO_GAME_HAVE_AUDIO
    test_fire_audio(m);
#endif
    test_tr_buy_list(m);
}

enum class TrPart { All, AiPlanets, Battles, Flybys };

void run_tr(TrPart part) {
    const std::string foc = alamo::test::foc_data_root();
    if (foc.empty() || !fs::exists(fs::path(foc) / "Data")) {
        std::printf("Thrawn's Revenge: skipped (ALAMO_FOC_DATA not set)\n");
        return;
    }
    std::string tr = alamo::test::env_or_empty("ALAMO_TR_DATA");
    const size_t at = foc.find("\\steamapps\\common\\");
    if (tr.empty() && at != std::string::npos) tr = foc.substr(0, at) + "\\steamapps\\workshop\\content\\32470\\1125571106";
    std::error_code ec;
    if (tr.empty() || !fs::is_directory(fs::path(tr) / "Data" / "XML", ec)) {
        std::printf("buy list (Thrawn's Revenge): skipped (mod not found)\n");
        return;
    }
    game::GameData m;
    std::string err;
    const bool ok = game::load_game_data(foc, {"MODPATH=" + tr}, m, &err);
    CHECK(ok);
    if (!err.empty()) std::printf("TR load: %s\n", err.c_str());
    if (!ok) return;
    if (part == TrPart::All || part == TrPart::AiPlanets) test_ai_planets(m);
    if (part == TrPart::All || part == TrPart::Battles) test_tr_battles(m);
    if (part == TrPart::All || part == TrPart::Flybys) test_menu_flybys(m);
}

// #1624 / #1626 / #1627: the menu starts a one-planet loader. Its Lua script chooses
// the real campaign and passes the difficulty on to it through LOAD_CAMPAIGN.
void test_fotr_start(const game::GameData& data, const char* loader, size_t pick, int32_t difficulty,
                     const char* expected, const char* faction, const char* opponent, size_t planets) {
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    game::SessionSpec spec;
    spec.campaign = loader;
    spec.difficulty = difficulty;
    {
        game::GameSession start(data, js, spec);
        CHECK(start.start());
        if (!start.started()) return;
        for (int i = 0; i < 180 && !start.special_dialog(); ++i) start.tick();
        CHECK(start.neutralize_rows().size() == 6);
        CHECK(start.pause_for_story());
        CHECK(start.special_dialog() && start.special_dialog()->resume_on_pick);
        start.tick();
        CHECK(start.paused() && start.neutralize_hero(pick));
        CHECK(!start.pause_requested());
        auto* story = start.host().story();
        CHECK(story);
        if (!story) return;
        std::optional<sim::StoryLoadCampaign> load;
        for (int i = 0; i < 120 && !load; ++i) {
            start.tick();
            load = story->take_load_campaign();
        }
        CHECK(load && load->difficulty == difficulty);
        if (!load) return;
        const auto* target = game::load_campaign_target(data, load->name, load->side);
        CHECK(target && ascii_iequals(target->name, expected) && ascii_iequals(target->starting_active_player, faction));
        if (!target) return;
        spec.campaign = target->name;
        spec.difficulty = load->difficulty;
    }
    game::GameSession session(data, js, spec);
    CHECK(session.start());
    const auto* g = session.galaxy();
    CHECK(g && session.story_running());
    if (!g) return;
    const int32_t human = session.local_player(), ai = g->player_of_faction(opponent);
    CHECK(human == g->player_of_faction(faction) && g->credits(human) == 10000.0f);
    CHECK(g->planets().size() == planets);
    for (int i = 0; i < 600; ++i) session.tick();
    const auto* row = g->ai_difficulty(ai);
    std::printf("FotR %s: %zu planets, credits %.0f, %zu fleets, %llu unlocks, opponent %s\n", expected, g->planets().size(),
                static_cast<double>(g->credits(human)), g->fleets().size(), static_cast<unsigned long long>(session.special_stats().types_unlocked),
                row ? row->name.c_str() : "(none)");
    CHECK(row && ascii_iequals(row->name, game::difficulty_name(difficulty)));
    CHECK(session.ticks() == 600 && session.special_stats().types_unlocked > 0);
    CHECK(std::any_of(g->fleets().begin(), g->fleets().end(), [human](const auto& f) { return f.alive && f.owner == human; }));
    // Queue an affordable build through the normal recorded order path.
    for (PlanetIndex p = 0; p < g->planets().size(); ++p) {
        if (g->planets()[p].owner != human) continue;
        for (const uint32_t type : g->buildable(p, human)) {
            if (g->queue_kind(type) < 0 || g->can_enqueue(human, p, type) != commands::RejectReason::None) continue;
            const auto q = static_cast<uint32_t>(g->queue_kind(type));
            const size_t before = g->queue_of(p, q).size();
            const auto planet = static_cast<uint32_t>(g->store().id(g->planets()[p].object));
            CHECK(session.submit(commands::ev::production(static_cast<uint16_t>(type), planet)).ok());
            CHECK(session.tick() && g->queue_of(p, q).size() == before + 1);
            return;
        }
    }
    CHECK(false);  // no production available
}

void test_fotr() {
    const std::string foc = alamo::test::foc_data_root();
    if (foc.empty()) return;
    const std::string mod = alamo::test::env_or_empty("ALAMO_FOTR_DATA");
    const fs::path path = !mod.empty() ? fs::path(mod) : fs::path(foc).parent_path().parent_path().parent_path() / "workshop/content/32470/1976399102";
    if (!fs::is_directory(path / "Data/XML")) {
        std::printf("FotR: skipped (mod not found)\n");
        return;
    }
    game::GameData data;
    std::string err;
    if (!game::load_game_data(foc, {"MODPATH=" + path.string()}, data, &err)) {
        std::printf("FotR load: %s\n", err.c_str());
        ++g_fail;
        return;
    }
    test_fotr_start(data, "Known_Galaxy_Small_Republic", 5, 2, "Known_Galaxy_Small_Era_5_Empire", "Empire", "Rebel", 92);
    test_fotr_start(data, "CloneWars_Small_CIS", 2, 0, "Clone_Wars_Small_Era_2_Rebel", "Rebel", "Empire", 81);
}

}  // namespace

ALAMO_TEST_MAIN_ARGS("alamo_game_mod_faction_tests") {
    std::string only;
    if (argc == 3 && std::string_view(argv[1]) == "--only") {
        only = argv[2];
    } else if (argc != 1) {
        std::printf("usage: alamo_game_mod_faction_tests [--only synthetic|foc|eaw|fotr|tr_ai_planets|tr_battles|tr_flybys]\n");
        return 2;
    }
    if (!only.empty()) {
        if (only == "synthetic") {
            test_synthetic();
            test_buy_list_synthetic();
        } else if (only == "foc") {
            test_foc();
        } else if (only == "eaw") {
            test_eaw();
        } else if (only == "fotr") {
            test_fotr();
        } else if (only == "tr_ai_planets") {
            run_tr(TrPart::AiPlanets);
        } else if (only == "tr_battles") {
            run_tr(TrPart::Battles);
        } else if (only == "tr_flybys") {
            run_tr(TrPart::Flybys);
        } else {
            std::printf("unknown --only part '%s'\n", only.c_str());
            return 2;
        }
        std::printf(g_fail ? "alamo_game_mod_faction_tests (%s): %d FAILED\n" : "alamo_game_mod_faction_tests (%s): OK\n",
                    only.c_str(), g_fail);
        return g_fail ? 1 : 0;
    }
    if (alamo::test::run_synthetic_part()) {
        test_synthetic();
        test_buy_list_synthetic();  // q6
    }
    if (alamo::test::run_retail_part()) {
        test_foc();
        test_eaw();
        test_fotr();
        run_tr(TrPart::All);
    }
    std::printf(g_fail ? "alamo_game_mod_faction_tests: %d FAILED\n" : "alamo_game_mod_faction_tests: OK\n", g_fail);
    return g_fail ? 1 : 0;
}
