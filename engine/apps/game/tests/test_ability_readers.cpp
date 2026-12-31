// #2319: what every reader of ability XML makes of the elements shipped data seldom writes: an unnamed ability, an empty
// value, a repeated tag, a value beside child elements, TBD, an unknown Activation_Style. The readers disagree. The tables
// below hold each one's answer, so a change to one of them is a declared behaviour change. Data-free.
#include <cstdio>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/core/hash.hpp"
#include "alamo/data/game_database.hpp"
#include "alamo/data/xml.hpp"
#include "alamo/game/galactic_ability_fx.hpp"
#include "alamo/game/game_audio_host.hpp"
#include "alamo/galactic/conflict_rules.hpp"
#include "alamo/galactic/galactic_rules.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/render/sim_beams.hpp"
#include "alamo/sim/battle_catalog.hpp"
#include "alamo/sim/battle_income.hpp"
#include "alamo/sim/battle_tables.hpp"
#include "alamo/tactical/abilities/ability_types.hpp"
#include "alamo/test/memory_files.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"
#include "alamo/ui/hud_world.hpp"

using namespace alamo;
using ::alamo::test::g_fail;
namespace ta = alamo::tactical::abilities;

namespace {

// Everything the readers make of one type, "T", whose definition holds `body`.
struct Data {
    test::MemoryFiles files;
    objects::ObjectTypeDatabase raw;
    objects::GameObjectTypes types;
    data::GameDatabase db;
    galactic::GalacticRules rules;
    galactic::ConflictRules conflicts;
    sim::BattleTables tables;
    std::vector<ui::HudTypeInfo> hud;
    render::BeamStyleTable beams;
    objects::TypeIndex t = objects::kNone;

    explicit Data(const std::string& body) {
        files.add_object_types("<Objects><SpaceUnit Name=\"T\"><Is_Named_Hero>Yes</Is_Named_Hero>" + body +
                               "</SpaceUnit><SpaceUnit Name=\"U1\"/><SpaceUnit Name=\"U2\"/></Objects>");
        CHECK(raw.load(files));
        CHECK(types.build(raw));
        t = types.resolve_name("T");
        galactic::load_special_rules(files, db, types, rules);
        galactic::load_conflict_rules(files, db, types, rules, conflicts);
        std::vector<uint32_t> index;
        tables = sim::BattleCatalog(types, &files, nullptr).build_battle({static_cast<uint32_t>(t)}, index);
        hud = ui::build_hud_type_table(types);
        beams.build(types, {});
    }
    const galactic::TypeSpecial& special() const { return rules.special.type(static_cast<uint32_t>(t)); }
};

std::string number(double v) {
    char b[32];
    std::snprintf(b, sizeof b, "%g", v);
    return b;
}

std::string glow_of(const Data& d) {
    const ui::HudTypeInfo& h = d.hud.at(d.t);
    return std::string(h.space_glow ? "space" : "") + (h.land_glow ? "land" : "");
}

std::string abilities(const std::string& elements) { return "<Abilities SubObjectList=\"Yes\">" + elements + "</Abilities>"; }

// ---- one scalar field per reader --------------------------------------------------------------------------------------

struct Reader {
    const char* name;
    const char* element;
    const char* field;
    const char* first;   // the two values the variants write
    const char* second;
    const char* rest;    // other fields the reader needs before it reports this one
    std::string (*read)(const Data&);
    // once | twice | value then empty | empty then value | value beside a child element | TBD | without a Name
    const char* expected[7];
};

const Reader kReaders[] = {
    {"galactic special rules", "Planet_Income_Bonus_Ability", "Percentage_Income_Modifier", "0.25", "0.5", "",
     [](const Data& d) { return number(d.rules.special.abilities.at(0).income_percentage); },
     {"0.25", "0.5", "0.25", "0.5", "0.25", "0", "0.25"}},
    {"galactic stealth", "Galactic_Stealth_Ability", "Evade_Detection_Chance", "0.25", "0.5", "",
     [](const Data& d) { return number(d.special().evade_detection_chance); },
     {"0.25", "0.5", "0", "0.5", "0.25", "0", "0.25"}},
    {"galactic hero detection", "Detect_Hero_Ability", "Detection_Chance", "0.25", "0.5", "",
     [](const Data& d) { return number(d.special().detection_chance); },
     {"0.25", "0.5", "0", "0.5", "0.25", "0", "0.25"}},
    {"conflict strength", "Combat_Bonus_Ability", "Unit_Strength_Factor", "0.25", "0.5",
     "<Unit_Strength_Category>Frigate</Unit_Strength_Category>",
     [](const Data& d) {
         const auto& pairs = d.conflicts.types.at(d.t).strength_bonus;
         return pairs.empty() ? std::string("none") : number(pairs.front().second);
     },
     {"0.25", "0.5", "none", "0.5", "0.25", "none", "0.25"}},
    {"tactical bounty", "Bounty_On_Faction_Ability", "Bounty_Percentage_Amount", "0.25", "0.5", "",
     [](const Data& d) { return number(sim::parse_bounty_on_faction(d.types, static_cast<uint32_t>(d.t)).at(0).percentage); },
     {"0.25", "0.5", "0", "0.5", "0.25", "0", "0.25"}},
    {"tactical income", "Income_Stream_Ability", "Base_Income_Value", "0.25", "0.5", "",
     [](const Data& d) { return number(sim::parse_income_stream(d.types, static_cast<uint32_t>(d.t)).value); },
     {"0.25", "0.5", "0", "0.5", "0.25", "0", "0.25"}},
    {"tactical abilities", "Force_Lightning_Ability", "Activation_Max_Range", "0.25", "0.5", "",
     [](const Data& d) { return number(d.tables.abilities.specials.at(0).max_range); },
     {"0.25", "0.5", "0.25", "0.5", "0", "0", "0"}},
    {"battle catalog", "Battlefield_Modifier_Ability", "Disable_Reinforcement_Vulnerability", "Yes", "No", "",
     [](const Data& d) { return number(d.tables.special_disable_reinforcement_vulnerability.at(0)); },
     {"1", "0", "1", "0", "0", "1", "1"}},
    {"HUD hero glow", "Combat_Bonus_Ability", "Activation_Style", "Space_Automatic", "Ground_Automatic", "", glow_of,
     {"space", "land", "", "land", "space", "", "space"}},
    {"galactic effects", "Planet_Destruction_Ability", "Owner_Light_Effect_Duration", "0.25", "0.5", "",
     [](const Data& d) { return number(game::galactic_ability_fx(d.types, d.t, "A").owner_light.duration); },
     {"0.25", "0.5", "0", "0.5", "0.25", "0", "0"}},
    {"ability sounds", "Planet_Destruction_Ability", "SFXEvent_Activate", "S1", "S2", "",
     [](const Data& d) { return game::GameAudioHost::ability_sfx_named(d.types, d.t, "A").activate; },
     {"S1", "S2", "", "S2", "S1", "TBD", ""}},
    {"special sounds", "Laser_Defense_Ability", "SFXEvent_Fire", "S1", "S2", "",
     [](const Data& d) {
         return std::string(game::GameAudioHost::special_line(d.types, d.t, "Laser_Defense_Ability", "SFXEvent_Fire"));
     },
     {"S1", "S2", "", "S2", "S1", "TBD", "S1"}},
    // The beam table takes the first occurrence, and keeps the constants' width (30) when that one is empty.
    {"beam styles", "Energy_Weapon_Attack_Ability", "Beam_Width", "0.25", "0.5", "",
     [](const Data& d) {
         const render::BeamStyle* s = d.beams.find(name_crc("A"));
         return s ? number(s->width) : std::string("none");
     },
     {"0.25", "0.25", "0.25", "30", "0.25", "30", "none"}},
};

void test_scalar_fields() {
    for (const Reader& r : kReaders) {
        const std::string open = "<" + std::string(r.field) + ">", close = "</" + std::string(r.field) + ">";
        const std::string first = open + r.first + close, second = open + r.second + close, empty = open + close;
        const std::string variants[] = {first, first + second, first + empty, empty + second,
                                        open + r.first + "<Child>9</Child>" + close, open + "TBD" + close, first};
        static_assert(std::size(variants) == std::size(Reader{}.expected));
        for (size_t v = 0; v < std::size(variants); ++v) {
            const std::string name = v == 6 ? "" : " Name=\"A\"";
            const Data d(abilities("<" + std::string(r.element) + name + ">" + r.rest + variants[v] + "</" + r.element + ">"));
            const std::string got = r.read(d);
            if (got != r.expected[v])
                std::printf("%s%s, %s: got '%s', expected '%s'\n", r.name, name.empty() ? " (unnamed)" : "", variants[v].c_str(),
                            got.c_str(), r.expected[v]);
            CHECK(got == r.expected[v]);
        }
    }
}

// ---- the name ---------------------------------------------------------------------------------------------------------

void test_names() {
    const auto element = [](const char* tag, const char* attributes) {
        return abilities("<" + std::string(tag) + " " + attributes + "><SFXEvent_Activate>S</SFXEvent_Activate>"
                         "<Owner_Light_Effect_Type>1</Owner_Light_Effect_Type></" + tag + ">");
    };
    const auto galactic_name = [&](const char* attributes) {
        return Data(element("Planet_Income_Bonus_Ability", attributes)).rules.special.abilities.at(0).name;
    };
    const auto tactical_name = [&](const char* attributes) {
        return Data(element("Force_Lightning_Ability", attributes)).tables.abilities.specials.at(0).name;
    };
    const auto entry_names = [&](const char* attributes) {
        const Data d(element("Force_Lightning_Ability", attributes));
        std::string out;
        for (const std::string& n : d.special().ability_entry_names) out += "[" + n + "]";
        return out;
    };
    const auto sounds = [&](const char* attributes, const char* name) {
        const Data d(element("Planet_Destruction_Ability", attributes));
        const bool sfx = !game::GameAudioHost::ability_sfx_named(d.types, d.t, name).activate.empty();
        CHECK(sfx == !game::galactic_ability_fx(d.types, d.t, name).empty());  // the light comes from the same entry
        return sfx;
    };
    const auto beam = [&](const char* attributes, const char* name) {
        return Data(element("Energy_Weapon_Attack_Ability", attributes)).beams.find(name_crc(name)) != nullptr;
    };
    // no Name, an empty one
    CHECK(galactic_name("").empty() && galactic_name("Name=\"\"").empty());
    CHECK(tactical_name("").empty() && tactical_name("Name=\"\"").empty());
    CHECK(entry_names("").empty() && entry_names("Name=\"\"") == "[]");
    CHECK(!sounds("", "") && !sounds("Name=\"\"", "") && !beam("", "") && !beam("Name=\"\"", ""));
    // blanks around it: the tactical table and the beams keep them
    const char* padded = "Name=\" A \"";
    CHECK(galactic_name(padded) == "A" && entry_names(padded) == "[A]" && tactical_name(padded) == " A ");
    CHECK(sounds(padded, "A") && !sounds(padded, " A ") && !beam(padded, "A") && beam(padded, " A "));
    // written twice: the first, or the last
    const char* twice = "Name=\"A\" name=\"B\"";
    CHECK(tactical_name(twice) == "A" && sounds(twice, "A") && !sounds(twice, "B"));
    CHECK(galactic_name(twice) == "B" && beam(twice, "B") && !beam(twice, "A") && entry_names(twice) == "[A][B]");
}

// ---- Activation_Style and Initially_Enabled -----------------------------------------------------------------------------

void test_styles() {
    struct Row {
        const char* fields;
        int galactic, tactical;  // Activation_Style values, 0 = none
        const char* glow;
    };
    // A Planet_Income_Bonus_Ability without a usable style is Galactic_Automatic (3) in the galactic rules.
    const Row rows[] = {
        {"", 3, 0, ""},
        {"<Activation_Style> space_automatic </Activation_Style>", 4, 4, "space"},
        {"<Activation_Style>Combat_Automatic</Activation_Style>", 2, 2, "spaceland"},
        {"<Activation_Style>Space_Automatik</Activation_Style>", 3, 0, ""},
        {"<Activation_Style>Space_Automatic</Activation_Style><Activation_Style>Space_Automatik</Activation_Style>", 3, 0, ""},
        {"<Activation_Style>Space_Automatic</Activation_Style><Activation_Style/>", 4, 4, ""},
        {"<Activation_Style>Space_Automatic</Activation_Style><Initially_Enabled>No</Initially_Enabled>", 4, 4, ""},
    };
    for (const Row& r : rows) {
        const Data d(abilities("<Planet_Income_Bonus_Ability Name=\"A\">" + std::string(r.fields) + "</Planet_Income_Bonus_Ability>"));
        const int galactic = static_cast<int>(d.rules.special.abilities.at(0).style);
        const int tactical = static_cast<int>(d.tables.abilities.specials.at(0).style);
        const std::string glow = glow_of(d);
        if (galactic != r.galactic || tactical != r.tactical || glow != r.glow)
            std::printf("%s: galactic %d, tactical %d, glow '%s'\n", r.fields, galactic, tactical, glow.c_str());
        CHECK(galactic == r.galactic && tactical == r.tactical && glow == r.glow);
    }
    // The words the HUD takes for a bool are not the rules' ones ("1" or a first Y / T).
    struct Enabled {
        const char* text;
        bool rules, hud;
    };
    for (const Enabled& e : {Enabled{"On", false, true}, Enabled{"Maybe", false, true}, Enabled{"10", false, true},
                             Enabled{"TBD", true, true}, Enabled{"Off", false, false}, Enabled{"yes", true, true}}) {
        const Data d(abilities("<Planet_Income_Bonus_Ability Name=\"A\"><Activation_Style>Space_Automatic</Activation_Style><Initially_Enabled>" +
                               std::string(e.text) + "</Initially_Enabled></Planet_Income_Bonus_Ability>"));
        CHECK(d.rules.special.abilities.at(0).initially_enabled == e.rules);
        CHECK(d.tables.abilities.specials.at(0).initially_enabled == e.rules);
        CHECK(d.hud.at(d.t).space_glow == e.hud);
    }
}

// ---- lists and whole numbers ----------------------------------------------------------------------------------------------

void test_lists_and_integers() {
    // A repeated list tag: appended, except in the galactic rules, where the last one replaces the others.
    const Data production(abilities("<Reduce_Production_Price_Ability Name=\"A\"><Applicable_Unit_Types>U1</Applicable_Unit_Types>"
                                    "<Applicable_Unit_Types>U2</Applicable_Unit_Types></Reduce_Production_Price_Ability>"));
    CHECK(production.rules.special.production.at(0).applicable_types.size() == 1);
    CHECK(production.tables.abilities.specials.at(0).applicable_types.size() == 2);
    const Data bounty(abilities("<Bounty_On_Faction_Ability Name=\"A\"><Target_Faction_Names>Empire, Rebel Alliance</Target_Faction_Names>"
                                "<Target_Faction_Names>Pirates</Target_Faction_Names></Bounty_On_Faction_Ability>"));
    const std::vector<sim::BountyOnFactionDef> defs = sim::parse_bounty_on_faction(bounty.types, static_cast<uint32_t>(bounty.t));
    CHECK(defs.at(0).factions == (std::vector<std::string>{"empire", "rebel alliance", "pirates"}));  // split at commas only
    const Data fx(abilities("<Planet_Destruction_Ability Name=\"A\"><Owner_Particle_Effect>P</Owner_Particle_Effect>"
                            "<Owner_Particle_Bone_Name>B1</Owner_Particle_Bone_Name><Owner_Particle_Bone_Name>B2</Owner_Particle_Bone_Name>"
                            "</Planet_Destruction_Ability>"));
    CHECK(game::galactic_ability_fx(fx.types, fx.t, "A").owner_particle.bones.size() == 2);

    // Stacking_Category "1e1": the galactic rules go through a float, the others stop at the first non-digit.
    const auto with_category = [](const std::string& tag) {
        return Data(abilities("<" + tag + " Name=\"A\"><Stacking_Category>1e1</Stacking_Category></" + tag + ">"));
    };
    const Data reduce = with_category("Reduce_Production_Price_Ability");
    CHECK(reduce.rules.special.production.at(0).stacking_category == 10 && reduce.tables.abilities.specials.at(0).stacking_category == 1);
    const Data stacked_bounty = with_category("Bounty_On_Faction_Ability");
    CHECK(sim::parse_bounty_on_faction(stacked_bounty.types, static_cast<uint32_t>(stacked_bounty.t)).at(0).category == 1);
    const Data income = with_category("Income_Stream_Mod_Ability");
    CHECK(sim::parse_income_stream(income.types, static_cast<uint32_t>(income.t)).mods.at(0).category == 1);

    // Owner_Light_Effect_Pulse_Count without a number: 0 pulses in the tactical table, 1 in the galactic effects.
    const Data pulses(abilities("<Planet_Destruction_Ability Name=\"A\"><Owner_Light_Effect_Pulse_Count>many</Owner_Light_Effect_Pulse_Count>"
                                "</Planet_Destruction_Ability>"));
    CHECK(pulses.tables.abilities.specials.at(0).owner_light.pulses == 0);
    CHECK(game::galactic_ability_fx(pulses.types, pulses.t, "A").owner_light.pulses == 1);
}

// ---- Unit_Ability ---------------------------------------------------------------------------------------------------------

void test_unit_abilities() {
    struct Row {
        const char* fields;
        int tactical, slot, sounds;  // ability types, 0 = none
    };
    const Row rows[] = {
        {"<Type>STEALTH</Type>", ta::kStealth, ta::kStealth, ta::kStealth},
        {"<Type>STEALTH</Type><Type>SPRINT</Type>", ta::kSprint, ta::kSprint, ta::kSprint},
        {"<Type>STEALTH</Type><Type/>", ta::kStealth, 0, 0},
        {"<Type>STEALTH<Child>1</Child></Type>", 0, ta::kStealth, ta::kStealth},
        {"<Type>NO_SUCH_ABILITY</Type>", 0, 0, 0},
        {"", 0, 0, 0},
    };
    for (const Row& r : rows) {
        const Data d("<Unit_Abilities_Data SubObjectList=\"Yes\"><Unit_Ability>" + std::string(r.fields) + "</Unit_Ability></Unit_Abilities_Data>");
        const auto& units = d.tables.abilities.objects.at(0).unit_abilities;
        const int tactical = units.empty() ? 0 : units.front().type;
        const int slot = d.hud.at(d.t).ability_slots[0];
        int sounds = 0;  // the ability type the sounds find the record by
        for (uint8_t type = 1; type <= ta::kMaxAbilityType; ++type)
            if (!game::GameAudioHost::ability_record_line(d.types, d.t, type, "Type").empty()) sounds = type;
        if (tactical != r.tactical || slot != r.slot || sounds != r.sounds)
            std::printf("%s: tactical %d, slot %d, sounds %d\n", r.fields, tactical, slot, sounds);
        CHECK(tactical == r.tactical && slot == r.slot && sounds == r.sounds);
    }
}

}  // namespace

ALAMO_TEST_MAIN("alamo_game_ability_readers_tests") {
    test_scalar_fields();
    test_names();
    test_styles();
    test_lists_and_integers();
    test_unit_abilities();
    std::printf(g_fail == 0 ? "ability reader tests passed\n" : "%d ability reader check(s) FAILED\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
