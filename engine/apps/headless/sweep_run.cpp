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
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/core/ascii.hpp"
#include "alamo/core/compat_issue.hpp"
#include "alamo/core/galaxy.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/data/game_database.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "alamo/galactic/galactic_rules.hpp"
#include "alamo/game/open_game_data.hpp"
#include "alamo/jobs/jobs.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/object_types.hpp"
#include "alamo/sim/battle_script_sweep.hpp"
#include "alamo/sim/battle_sweep.hpp"
#include "alamo/sim/campaign_battles.hpp"
#include "alamo/sim/session_assembly.hpp"
#include "alamo/sim/sim_host.hpp"
#include "alamo/terrain/ted.hpp"
#include "alamo/vfs/mod_environment.hpp"
#include "audit_out.hpp"
#include "speech_frames.hpp"

namespace {

using namespace alamo;
namespace fs = std::filesystem;

// #1858: frames a scripted object is fielded: its script's first resume is the first service after the spawn.
constexpr uint32_t kScriptFrames = 30;

struct Args {
    std::string kind, game_dir, map, factions, out, exit_at;
    std::vector<std::string> game_args, types;
    int32_t workers = 0;
    uint32_t seed = 1, limit = 0, group = 3, batch = 25;
    bool resume = false, quiet = false;
    bool scripts = false;  // --sweep-scripts (#1858): every scripted type of the battle kind, not the unit groups
};

// ---- synthetic data: a box space map, two sides and eight ship types. Planted: SWP_Dud_Frigate's only weapon is out of
// reach of any target (Fire_Range_Distance 1), so it never fires; SWP_Stalled_Frigate is too slow to leave its spot; the
// unarmed, untargetable SWP_Spawner_Dummy is as slow, but SELF_DESTRUCT is its only ability, so its class skips moving;
// SWP_Misread_Corvette is a plain corvette whose Max_Speed the sweep reads at half (SweepLimits::misread_type);
// SWP_Turbo_Corvette's TURBO (x1.5 SPEED for 2 s, 3 s recharge) is measured, and SWP_Misread_Turbo_Corvette's, the same
// ability, is read with half its bonus and duration (SweepLimits::misread_ability_type) ----
const char* kTypes = R"(<SWP>
 <Planet Name="SWP_Planet"><Behavior>PLANET</Behavior><Terrain>Temperate</Terrain></Planet>
 <Projectile Name="SWP_Laser_Proj"><Max_Speed>40</Max_Speed><Projectile_Damage>120</Projectile_Damage>
  <Projectile_Max_Flight_Distance>2500</Projectile_Max_Flight_Distance><Damage_Type>Damage_Laser</Damage_Type></Projectile>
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
 <SpaceUnit Name="SWP_Misread_Corvette"><Variant_Of_Existing_Type>SWP_Corvette</Variant_Of_Existing_Type></SpaceUnit>
 <SpaceUnit Name="SWP_Turbo_Corvette"><Variant_Of_Existing_Type>SWP_Corvette</Variant_Of_Existing_Type>
  <Behavior>DUMMY_STARSHIP, SELECTABLE, DAMAGE_TRACKING, ABILITY_COUNTDOWN</Behavior>
  <Unit_Abilities_Data SubObjectList="Yes"><Unit_Ability><Type>TURBO</Type><Expiration_Seconds>2</Expiration_Seconds>
   <Recharge_Seconds>3</Recharge_Seconds><Mod_Multiplier>SPEED_MULTIPLIER, 1.5</Mod_Multiplier></Unit_Ability></Unit_Abilities_Data>
 </SpaceUnit>
 <SpaceUnit Name="SWP_Misread_Turbo_Corvette"><Variant_Of_Existing_Type>SWP_Turbo_Corvette</Variant_Of_Existing_Type></SpaceUnit>
 <SpaceUnit Name="SWP_Stalled_Frigate"><Variant_Of_Existing_Type>SWP_Frigate</Variant_Of_Existing_Type>
  <Max_Speed>0.001</Max_Speed></SpaceUnit>
 <SpaceUnit Name="SWP_Spawner_Dummy"><Behavior>DUMMY_STARSHIP</Behavior><Victory_Relevant>No</Victory_Relevant>
  <Tactical_Health>100</Tactical_Health><Max_Speed>0.001</Max_Speed><Max_Rate_Of_Turn>2.0</Max_Rate_Of_Turn>
  <CategoryMask>Corvette</CategoryMask><Armor_Type>Armor_Ship</Armor_Type><Is_Valid_Target>No</Is_Valid_Target>
  <Behavior>SELECTABLE</Behavior><SpaceBehavior>STARSHIP_LOCOMOTOR</SpaceBehavior>
  <Custom_Soft_Footprint_Radius>30</Custom_Soft_Footprint_Radius>
  <Unit_Abilities_Data SubObjectList="Yes"><Unit_Ability><Type>SELF_DESTRUCT</Type><Expiration_Seconds>600</Expiration_Seconds>
   <Recharge_Seconds>600</Recharge_Seconds></Unit_Ability></Unit_Abilities_Data>
 </SpaceUnit>
</SWP>
)";
// #1858: scripted markers for --sweep synthetic --sweep-scripts, the scoring script that sets SWP_MOD_ID and their scripts.
// SWP_Scoring_Reader's top level reads SWP_MOD_ID as TR's ModContentLoader reads MOD_ID: before #1855 is fixed the
// top level does not see the session's GlobalValues and fails. SWP_Base_Error's Base_Definitions fails (two types share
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
    {"GameObject/SWP_Clean.lua", "function Base_Definitions()\n  ServiceRate = 1\nend\nfunction main()\nend\n"},
};
const char* kHardpoints = R"(<HardPoints>
 <HardPoint Name="HP_SWP_Laser_A"><Type>HARD_POINT_WEAPON_LASER</Type><Health>150</Health>
  <Is_Targetable>Yes</Is_Targetable><Is_Destroyable>Yes</Is_Destroyable>
  <Fire_Projectile_Type>SWP_Laser_Proj</Fire_Projectile_Type><Fire_Min_Recharge_Seconds>2.0</Fire_Min_Recharge_Seconds>
  <Fire_Max_Recharge_Seconds>3.0</Fire_Max_Recharge_Seconds><Fire_Pulse_Count>2</Fire_Pulse_Count>
  <Fire_Pulse_Delay_Seconds>0.2</Fire_Pulse_Delay_Seconds><Fire_Range_Distance>1400</Fire_Range_Distance>
  <Fire_Cone_Width>360</Fire_Cone_Width><Fire_Cone_Height>180</Fire_Cone_Height></HardPoint>
 <HardPoint Name="HP_SWP_Laser_B"><Variant_Of_Existing_Type>HP_SWP_Laser_A</Variant_Of_Existing_Type><Health>100</Health></HardPoint>
 <HardPoint Name="HP_SWP_Dud"><Variant_Of_Existing_Type>HP_SWP_Laser_A</Variant_Of_Existing_Type>
  <Fire_Range_Distance>1</Fire_Range_Distance></HardPoint>
</HardPoints>
)";
const char* kFactions = R"(<Factions>
 <Faction Name="Sweep_Blue"><Is_Playable>Yes</Is_Playable><Can_Control_Planets>Yes</Can_Control_Planets></Faction>
 <Faction Name="Sweep_Red"><Is_Playable>Yes</Is_Playable><Can_Control_Planets>Yes</Can_Control_Planets></Faction>
 <Faction Name="Neutral"><Is_Neutral>Yes</Is_Neutral></Faction>
</Factions>
)";

struct Data {
    std::unique_ptr<FileProvider> files;
    data::GameDatabase db;
    objects::ObjectTypeDatabase raw;
    objects::GameObjectTypes types;
    galactic::GalacticRules rules;
    galactic::ConflictRules crules;
    std::unique_ptr<sim::BattleCatalog> catalog;
    galactic::GalacticSetup setup;
    terrain::MapData map;
    std::string map_name;
    bool land = false, synthetic = false;
};

void write_file(const fs::path& p, const std::string& s) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << s;
}

bool synthetic_files(Data& d) {
    const fs::path root = fs::temp_directory_path() / "alamo_sweep_synthetic";
    std::error_code ec;
    remove_all_long(root, ec);
    const fs::path x = root / "Data/XML";
    write_file(x / "GameObjectFiles.xml", "<GameObjectFiles><File>SWPTypes.xml</File><File>SWPScripted.xml</File></GameObjectFiles>\n");
    write_file(x / "SWPTypes.xml", kTypes);
    write_file(x / "SWPScripted.xml", kScriptTypes);
    for (const auto& [file, text] : kScripts) write_file(root / "Data/Scripts" / file, text);
    write_file(x / "HardPointDataFiles.xml", "<Hard_Point_Files><File>SWPHardPoints.xml</File></Hard_Point_Files>\n");
    write_file(x / "SWPHardPoints.xml", kHardpoints);
    write_file(x / "FactionFiles.xml", "<FactionFiles><File>SWPFactions.xml</File></FactionFiles>\n");
    write_file(x / "SWPFactions.xml", kFactions);
    write_file(x / "TradeRouteFiles.xml", "<TradeRouteFiles></TradeRouteFiles>\n");
    write_file(x / "CampaignFiles.xml", "<CampaignFiles></CampaignFiles>\n");
    write_file(x / "GameConstants.xml", "<GameConstants>\n <Damage_Types>Damage_Default, Damage_Laser</Damage_Types>\n"
                                        " <Armor_Types>Armor_Default, Armor_Ship</Armor_Types>\n"
                                        " <Game_Scoring_Script_Name>SWP_Scoring</Game_Scoring_Script_Name>\n</GameConstants>\n");
    d.files = std::make_unique<DirectoryProvider>(path_to_utf8(root));
    d.map.space.present = true;
    d.map.playable.present = d.map.playable.has_outer_box = true;
    for (int i = 0; i < 3; ++i) {
        d.map.space.playable_min[i] = d.map.playable.outer_min[i] = -4000.0f;
        d.map.space.playable_max[i] = d.map.playable.outer_max[i] = 4000.0f;
    }
    d.map_name = "SWP_Space";
    return true;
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
        g.players.push_back(p);
    }
    galactic::PlayerSetup n;
    n.faction = d.rules.neutral_faction();
    g.players.push_back(n);
    return true;
}

bool load(Data& d, const Args& a, std::string& err, bool& skipped) {
    d.synthetic = a.kind == "synthetic";
    d.land = a.kind == "land";
    if (d.synthetic) synthetic_files(d);
    else {
        const std::string root = game::game_data_root(a.game_dir);
        std::error_code ec;
        if (root.empty() || !fs::is_directory(path_from_utf8(root) / "Data", ec)) {
            skipped = true;
            return false;
        }
        IssueSink issues;
        game::OpenedGameData opened = game::open_game_data(root, a.game_args, issues);
        if (!opened.ok()) {
            err = opened.error;
            return false;
        }
        d.files = std::move(opened.env);
    }
    std::vector<std::string> diag;
    if (!sim::load_session_data(*d.files, {&d.db, &d.raw, &d.types, &d.rules, &d.crules, &d.catalog}, sim::session_data_stage(&diag)).ok()) {
        err = "game data not loaded" + (diag.empty() ? std::string() : ": " + diag.front());
        return false;
    }
    if (!d.synthetic) {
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

// A unit type of the battle kind: space the galactic SpaceUnit and Squadron types, land the GroundUnit types.
bool unit_fits(const Data& d, uint32_t t) {
    const galactic::UnitKind k = d.rules.types[t].kind;
    return d.land ? k == galactic::UnitKind::GroundUnit : k == galactic::UnitKind::SpaceUnit || k == galactic::UnitKind::Squadron;
}

// #1858: the Lua_Script of type `t` ("" none), as the object-script host trims it (".lua" optional).
std::string script_of(const Data& d, uint32_t t) {
    std::string_view n = ascii_trim(d.types.get(t, objects::tags::Lua_Script));
    if (n.size() > 4 && ascii_iends_with(n, ".lua")) n.remove_suffix(4);
    return std::string(n);
}

// #1858: a scripted type of the battle kind. Land takes the galactic GroundUnit and GroundStructure types and a type with
// a LandBehavior and no SpaceBehavior; space the SpaceUnit, Squadron and StarBase types and a type with a SpaceBehavior
// and no LandBehavior; a type that is neither (a marker, a prop, an upgrade) fits both.
bool script_fits(const Data& d, uint32_t t) {
    using galactic::UnitKind;
    if (script_of(d, t).empty()) return false;
    const UnitKind k = d.rules.types[t].kind;
    const bool land_behavior = !d.types.get(t, objects::tags::LandBehavior).empty();
    const bool space_behavior = !d.types.get(t, objects::tags::SpaceBehavior).empty();
    const bool land = k == UnitKind::GroundUnit || k == UnitKind::GroundStructure || (k == UnitKind::Other && land_behavior && !space_behavior);
    const bool space = k == UnitKind::SpaceUnit || k == UnitKind::Squadron || k == UnitKind::StarBase ||
                       (k == UnitKind::Other && space_behavior && !land_behavior);
    return !(d.land ? space : land);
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
        if (wanted && (!a.limit || out.size() < a.limit)) out.emplace_back(t, !ti.company_units.empty());
    }
    for (size_t i = 0; i < a.types.size(); ++i)
        if (!matched[i]) {
            err = "--sweep-types " + a.types[i] + " names no " + (a.scripts ? "scripted " : "") + (d.land ? "land" : "space") + " type";
            break;
        }
    return out;
}

// One session: the galaxy, then a map battle with no forces held open, the map's units of both sides removed.
struct Session {
    std::unique_ptr<sim::SimHost> host;
    std::unique_ptr<sim::CampaignBattles> battles;

    bool start(Data& d, jobs::JobSystem& js, const Args& a, std::string& err) {
        battles.reset();
        host.reset();
        sim::SessionOptions so;
        so.config.seed = a.seed;
        so.config.players = 4;
        so.config.object_scripts = true;  // object scripts' Lua errors are counted per group
        so.object_script_files = d.files.get();
        if (const auto scoring = d.db.constants().get("Game_Scoring_Script_Name")) {  // the mod's GlobalValues (MOD_ID ...)
            so.scoring_files = d.files.get();
            so.scoring_script = std::string(*scoring);
        }
        sim::CampaignBattleOptions& bo = so.battle;
        bo.conflict.human_choice = galactic::BattleChoice::Fight;
        bo.battle.max_frames = 0;
        bo.battle.order_interval = 0;      // no stand-in orders: the sweep gives every order
        bo.battle.reinforce_interval = 0;
        const terrain::MapData* mp = &d.map;
        so.map_loader = [mp](const std::string&, terrain::MapData& m) {
            m = *mp;
            return true;
        };
        sim::SessionHooks hooks;
        hooks.battle_options = [&d](sim::SimHost&, galactic::GalacticSim&, sim::CampaignBattleOptions& b) {
            sim::load_tactical_systems(*d.files, d.rules, &d.db.constants(), b, headless::clash_speech_frames(*d.files));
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
        return true;
    }
};

std::string json_string(std::string_view s) {
    std::string o = "\"";
    for (const char c : s) {
        if (c == '"' || c == '\\') o += '\\';
        if (static_cast<unsigned char>(c) < 0x20) {
            char buf[8];
            std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned>(c));
            o += buf;
        } else o += c;
    }
    return o + "\"";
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
             ", \"shots\": " + std::to_string(r.weapons[i].shots) + ", \"shot_damage\": " + measure_json(r.weapons[i].damage) +
             ", \"interval\": " + measure_json(r.weapons[i].interval) + ", \"range\": " + measure_json(r.weapons[i].range) + "}";
    o += "], \"abilities\": [";
    for (size_t i = 0; i < r.abilities.size(); ++i) {
        const sim::SweepAbility& a = r.abilities[i];
        o += (i ? ", " : "") + std::string("{\"ability\": ") + json_string(a.ability) + ", \"used\": " + (a.used ? "true" : "false") +
             ", \"duration\": " + measure_json(a.duration) + ", \"recharge\": " + measure_json(a.recharge) + ", \"stats\": [";
        for (size_t k = 0; k < a.stats.size(); ++k)
            o += (k ? ", " : "") + std::string("{\"stat\": ") + json_string(a.stats[k].stat) + ", \"change\": " + measure_json(a.stats[k].change) + "}";
        o += "]}";
    }
    char dmg[48];
    std::snprintf(dmg, sizeof dmg, "%.1f", r.damage);
    o += std::string("], \"damage\": ") + dmg + ", \"survivors\": " + std::to_string(r.survivors) + ", \"non_finite\": " +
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
           (r.created ? "true" : "false") + ", \"attached\": " + (r.attached ? "true" : "false") + ", \"errors\": " +
           json_strings(r.errors) + ", \"error\": " + json_string(r.error) + ", \"failed\": " + json_strings(r.failed) + "}";
}

// FILE.progress: "begin\tTYPE" before a group, "done\tTYPE\tJSON" after it.
struct Progress {
    std::map<std::string, std::string> done;  // type -> its entry
    std::ofstream out;
    std::function<std::string(const std::string&)> crash = crash_json;  // the entry of a type begun and never finished

    void read(const std::string& path) {
        std::ifstream in(path_from_host_string(path), std::ios::binary);
        std::string begun;
        for (std::string line; std::getline(in, line);) {
            const size_t t1 = line.find('\t');
            if (t1 == std::string::npos) continue;
            const size_t t2 = line.find('\t', t1 + 1);
            const std::string what = line.substr(0, t1), type = line.substr(t1 + 1, t2 == std::string::npos ? std::string::npos : t2 - t1 - 1);
            if (what == "begin") {
                if (!begun.empty()) done[begun] = crash(begun);
                begun = type;
            } else if (what == "done" && t2 != std::string::npos) {
                done[type] = line.substr(t2 + 1);
                if (begun == type) begun.clear();
            }
        }
        if (!begun.empty()) done[begun] = crash(begun);
    }
    void note(const std::string& line) {
        if (!out.is_open()) return;
        out << line << '\n';
        out.flush();
    }
};

int run(const Args& a) {
    Data d;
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
    const std::vector<std::pair<uint32_t, bool>> types = sweep_types(d, a, err);
    if (!err.empty()) {
        std::fprintf(stderr, "sweep %s: %s\n", a.kind.c_str(), err.c_str());
        return 2;
    }
    Progress progress;
    if (a.scripts)
        progress.crash = [&d](const std::string& type) {
            sim::ScriptSweepResult r;
            r.type = type;
            if (const uint32_t t = d.rules.find_type(type); t != galactic::kNoIndex) r.script = script_of(d, t);
            r.error = "the process ended while the object was fielded";
            r.failed = {"crash"};
            return script_json(r);
        };
    const std::string progress_path = a.out.empty() ? std::string() : a.out + ".progress";
    if (!progress_path.empty()) {
        if (a.resume) progress.read(progress_path);
        progress.out.open(path_from_host_string(progress_path), a.resume ? std::ios::binary | std::ios::app : std::ios::binary | std::ios::trunc);
        for (const auto& [type, entry] : progress.done)  // a crash found by this resume is recorded once
            if (entry.find("\"crash\"") != std::string::npos) progress.note("done\t" + type + "\t" + entry);
    }
    // #1865 --audit-out: what this process's groups ran, as the alamo.run_coverage document (written when it goes)
    const alamo_headless::AuditOut coverage("sweep " + a.kind + (a.scripts ? " scripts " : " ") + d.map_name);
    jobs::JobSystem js(jobs::JobSystemConfig{a.workers});
    Session session;
    bool live = false;
    uint32_t in_battle = 0;  // groups fielded in the current battle
    sim::SweepLimits lim;
    lim.group = a.group;
    if (d.synthetic) {  // the planted misreads (SweepLimits::misread_type): the sweep reads their data at half
        lim.misread_type = "SWP_Misread_Corvette";
        lim.misread_ability_type = "SWP_Misread_Turbo_Corvette";
        lim.misread_scale = 0.5f;
    }
    std::vector<std::string> entries;
    size_t failed = 0;
    for (const auto& [type, company] : types) {
        const std::string name = d.rules.types[type].name;
        if (const auto it = progress.done.find(name); it != progress.done.end()) {
            entries.push_back(it->second);
            failed += it->second.find("\"failed\": []") == std::string::npos;
            continue;
        }
        if (!live || in_battle >= a.batch) {  // a fresh battle every --sweep-batch groups: a long one slows down
            if (!(live = session.start(d, js, a, err))) {
                std::fprintf(stderr, "sweep %s: %s\n", a.kind.c_str(), err.c_str());
                return 2;
            }
            in_battle = 0;
        }
        ++in_battle;
        progress.note("begin\t" + name);
        if (ascii_iequals(name, a.exit_at)) std::_Exit(70);  // --sweep-exit-at: as a crash while the group is fielded
        std::string entry, error;
        std::vector<std::string> failures;
        if (a.scripts) {
            sim::ScriptSweepResult r = sim::sweep_script(*session.host, *session.battles, type, company, kScriptFrames);
            r.type = name;
            r.script = script_of(d, type);
            entry = script_json(r);
            error = r.error;
            failures = r.failed;
        } else {
            sim::SweepResult r = sim::sweep_group(*session.host, *session.battles, type, company, type, company, lim);
            r.type = name;
            entry = result_json(r);
            error = r.error;
            failures = r.failed;
        }
        if (!error.empty() || !session.battles->battle()) live = false;  // the next group starts a fresh battle
        progress.note("done\t" + name + "\t" + entry);
        entries.push_back(entry);
        failed += !failures.empty();
        if (!a.quiet) {
            std::string f;
            for (const std::string& s : failures) f += (f.empty() ? "" : ", ") + s;
            std::printf("  %s: %s\n", name.c_str(), f.empty() ? "ok" : ("FAILED " + f).c_str());
        }
    }
    std::printf("sweep %s%s on %s: %zu types, %zu with failed invariants\n", a.kind.c_str(), a.scripts ? " scripts" : "",
                d.map_name.c_str(), entries.size(), failed);
    if (a.out.empty()) return 0;
    const auto list = [&](bool mine) {
        std::string o = "[";
        for (size_t i = 0; mine && i < entries.size(); ++i) o += (i ? ",\n    " : "\n    ") + entries[i];
        return o + (mine && !entries.empty() ? "\n  ]" : "]");
    };
    const std::string doc = "{\n  \"schema\": \"alamo.sweep\",\n  \"version\": 2,\n  \"run\": " +
                            json_string("sweep " + a.kind + (a.scripts ? " scripts " : " ") + d.map_name) + ",\n  \"kind\": " +
                            json_string(a.kind) + ",\n  \"map\": " + json_string(d.map_name) + ",\n  \"types\": " + list(!a.scripts) +
                            ",\n  \"scripts\": " + list(a.scripts) + "\n}\n";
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

}  // namespace

int sweep_main(int argc, char** argv) {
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
    if (a.kind != "space" && a.kind != "land" && a.kind != "synthetic") {
        std::fprintf(stderr, "--sweep space|land|synthetic (sweep_run.hpp)\n");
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
