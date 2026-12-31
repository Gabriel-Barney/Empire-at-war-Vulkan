// The questions about a type that several systems ask (GameObjectTypes), each as a table over synthetic types.
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <string_view>
#include <vector>

#include "alamo/core/file_provider.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"

namespace fs = std::filesystem;
using namespace alamo;
using namespace alamo::objects;
using ::alamo::test::g_fail;
using ::alamo::test::write_file;

namespace {

struct World {
    ObjectTypeDatabase raw;
    GameObjectTypes types;
    TypeIndex operator[](std::string_view name) const { return raw.find(name); }
};

constexpr const char* kTypes = R"(<R>
 <SpaceUnit Name="Plain"/>
 <SpaceUnit Name="Fighter"/>
 <GroundInfantry Name="Trooper"/>
 <SpaceUnit Name="Both"/>
 <Squadron Name="Squadron"><Squadron_Units>Fighter, Fighter, Both, Unknown</Squadron_Units></Squadron>
 <GroundCompany Name="Company"><Company_Units>Trooper, Both, None</Company_Units></GroundCompany>
 <GroundCompany Name="Company_Variant"><Variant_Of_Existing_Type>Company</Variant_Of_Existing_Type></GroundCompany>
 <SpaceUnit Name="Named_Hero"><Is_Named_Hero>Yes</Is_Named_Hero></SpaceUnit>
 <SpaceUnit Name="Generic_Hero"><Is_Generic_Hero>Yes</Is_Generic_Hero></SpaceUnit>
 <SpaceUnit Name="Hero_Variant"><Variant_Of_Existing_Type>Named_Hero</Variant_Of_Existing_Type></SpaceUnit>
 <GroundCompany Name="Hero_Team"><Company_Units>Trooper, Named_Hero, Nobody, Generic_Hero, Hero_Variant</Company_Units></GroundCompany>
 <GroundCompany Name="Hero_Leading"><Is_Named_Hero>Yes</Is_Named_Hero><Company_Units>Named_Hero</Company_Units></GroundCompany>
 <Squadron Name="Hero_Squadron"><Squadron_Units>Named_Hero</Squadron_Units></Squadron>
 <SpaceUnit Name="Former_Hero"><Variant_Of_Existing_Type>Named_Hero</Variant_Of_Existing_Type><Is_Named_Hero>No</Is_Named_Hero></SpaceUnit>
 <Squadron Name="Both_Lists"><Company_Units>Trooper</Company_Units><Squadron_Units>Fighter, Fighter</Squadron_Units></Squadron>
 <GroundInfantry Name="Teamed"><Create_Team>Yes</Create_Team><AI_Combat_Power>10</AI_Combat_Power></GroundInfantry>
 <GroundInfantry Name="Loner"><AI_Combat_Power>10</AI_Combat_Power></GroundInfantry>
 <GroundCompany Name="Half_Team"><Company_Units>Teamed, Loner, Loner, Loner</Company_Units><Max_Squad_Size>2</Max_Squad_Size></GroundCompany>
 <GroundCompany Name="Full_Team"><Company_Units>Teamed, Loner</Company_Units><Max_Squad_Size>5</Max_Squad_Size></GroundCompany>
 <GroundCompany Name="Default_Size"><Company_Units>Teamed, Loner</Company_Units></GroundCompany>
 <GroundCompany Name="Zero_Size"><Company_Units>Teamed, Loner</Company_Units><Max_Squad_Size>0</Max_Squad_Size></GroundCompany>
 <GroundCompany Name="Team_Not_First"><Company_Units>Loner, Teamed</Company_Units><Max_Squad_Size>1</Max_Squad_Size></GroundCompany>
 <GroundCompany Name="Unknown_First"><Company_Units>Nobody, Teamed</Company_Units><Max_Squad_Size>1</Max_Squad_Size></GroundCompany>
 <Squadron Name="Team_Squadron"><Squadron_Units>Teamed, Loner</Squadron_Units><Max_Squad_Size>1</Max_Squad_Size></Squadron>
 <SpaceUnit Name="Carrier">
  <Starting_Spawned_Units_Tech_0>Fighter, 2</Starting_Spawned_Units_Tech_0>
  <Starting_Spawned_Units_Tech_1>Fighter, 0, Nobody, 3, Plain, -1</Starting_Spawned_Units_Tech_1>
  <Starting_Spawned_Units_Tech_2>Fighter, Plain, 4, 5, Both, 1x</Starting_Spawned_Units_Tech_2>
  <Starting_Spawned_Units_Tech_3>Fighter, +2, Plain, 0000000003, Both, 1234567890</Starting_Spawned_Units_Tech_3>
  <Starting_Spawned_Units_Tech_4>Fighter, -2147483648, Plain, 2147483648, Both, +-2</Starting_Spawned_Units_Tech_4>
  <Reserve_Spawned_Units_Tech_0>Fighter, 1</Reserve_Spawned_Units_Tech_0>
  <Reserve_Spawned_Units_Tech_0>Plain, 6</Reserve_Spawned_Units_Tech_0>
 </SpaceUnit>
 <SpaceUnit Name="Every_Mode"><Behavior>SELECTABLE</Behavior></SpaceUnit>
 <SpaceUnit Name="By_Mode"><Behavior>TARGETING</Behavior><GalacticBehavior>PLANET</GalacticBehavior>
  <LandBehavior>SELECTABLE</LandBehavior><SpaceBehavior>WEAPON, SELECTABLE</SpaceBehavior></SpaceUnit>
 <SpaceUnit Name="Space_Model"><Space_Model_Name> a.alo </Space_Model_Name><Land_Model_Name>  </Land_Model_Name></SpaceUnit>
 <SpaceUnit Name="Other_Models"><Land_Model_Name>b.alo</Land_Model_Name><Galactic_Model_Name>c.alo</Galactic_Model_Name></SpaceUnit>
 <SpaceUnit Name="Half_Scale"><Scale_Factor>0.5</Scale_Factor></SpaceUnit>
 <SpaceUnit Name="Zero_Scale"><Scale_Factor>0</Scale_Factor></SpaceUnit>
 <SpaceUnit Name="Negative_Scale"><Scale_Factor>-2</Scale_Factor></SpaceUnit>
</R>)";

void test_members(const World& w) {
    static constexpr struct {
        const char* type;
        bool company, squadron;
    } kRows[] = {{"Plain", false, false}, {"Fighter", false, true},  {"Trooper", true, false},
                 {"Both", true, true},    {"Company", false, false}, {"Squadron", false, false}};
    for (const auto& r : kRows) {
        CHECK(w.types.company_member(w[r.type]) == r.company);
        CHECK(w.types.squadron_member(w[r.type]) == r.squadron);
    }
}

void test_heroes(const World& w) {
    static constexpr struct {
        const char* type;
        bool hero;
    } kRows[] = {{"Plain", false}, {"Named_Hero", true}, {"Generic_Hero", true}, {"Hero_Variant", true}, {"Former_Hero", false}};
    for (const auto& r : kRows) CHECK(w.types.is_hero(w[r.type]) == r.hero);
}

void test_member_names(const World& w) {
    static constexpr struct {
        const char* type;
        size_t count;
        const char* first;
    } kRows[] = {{"Plain", 0, ""},          {"Company", 3, "Trooper"},    {"Company_Variant", 3, "Trooper"},
                 {"Squadron", 4, "Fighter"}, {"Both_Lists", 1, "Trooper"}, {"Unknown_First", 2, "Nobody"}};
    for (const auto& r : kRows) {
        const auto names = w.types.member_names(w[r.type]);
        CHECK(names.size() == r.count);
        CHECK(names.empty() || names.front() == r.first);
    }
}

// AI_Combat_Power is the members' sum by the time the types are loaded: 10 per known member here.
void test_tactical_combat_power(const World& w) {
    static constexpr struct {
        const char* type;
        float power;
    } kRows[] = {{"Plain", 0.0f},      {"Teamed", 10.0f},         {"Half_Team", 20.0f},     {"Full_Team", 20.0f},
                 {"Default_Size", 20.0f}, {"Zero_Size", 0.0f},     {"Team_Not_First", 20.0f}, {"Unknown_First", 10.0f},
                 {"Team_Squadron", 10.0f}};
    for (const auto& r : kRows) CHECK(w.types.tactical_combat_power(w[r.type]) == r.power);
}

void test_named_heroes(const World& w) {
    const struct {
        const char* type;
        std::vector<TypeIndex> heroes;
    } rows[] = {{"Plain", {}},
                {"Named_Hero", {w["Named_Hero"]}},
                {"Generic_Hero", {}},
                {"Hero_Team", {w["Named_Hero"], w["Hero_Variant"]}},
                {"Hero_Leading", {w["Hero_Leading"], w["Named_Hero"]}},
                {"Hero_Squadron", {}}};
    for (const auto& r : rows) CHECK(w.types.named_heroes(w[r.type]) == r.heroes);
    CHECK(w.types.named_heroes(kNone).empty());
}

void test_type_counts(const World& w) {
    static constexpr const ListTag &kTech0 = tags::Starting_Spawned_Units[0], &kTech1 = tags::Starting_Spawned_Units[1],
                                   &kTech2 = tags::Starting_Spawned_Units[2], &kOdd = tags::Starting_Spawned_Units[3],
                                   &kLimits = tags::Starting_Spawned_Units[4], &kReserve = tags::Reserve_Spawned_Units[0];
    using enum CountRule;
    const TypeIndex fighter = w["Fighter"], plain = w["Plain"], both = w["Both"];
    const struct {
        const char* type;
        const ListTag& tag;
        CountRule rule;
        std::vector<TypeCount> entries;
    } rows[] = {{"Plain", kTech0, Integer, {}},
                {"Carrier", kTech0, Integer, {{fighter, 2}}},
                {"Carrier", kTech0, Signed, {{fighter, 2}}},
                {"Carrier", kTech0, NineDigits, {{fighter, 2}}},
                {"Carrier", kTech1, Integer, {{fighter, 0}, {kNone, 3}, {plain, -1}}},
                {"Carrier", kTech1, Signed, {{fighter, 0}, {kNone, 3}, {plain, -1}}},
                {"Carrier", kTech1, NineDigits, {{fighter, 0}, {kNone, 3}}},
                {"Carrier", kTech2, Integer, {{plain, 4}}},  // a name without a whole count, a count without a name
                {"Carrier", kReserve, Integer, {{fighter, 1}, {plain, 6}}},
                {"Carrier", kOdd, Integer, {{plain, 3}, {both, 1234567890}}},
                {"Carrier", kOdd, Signed, {{fighter, 2}, {plain, 3}, {both, 1234567890}}},
                {"Carrier", kOdd, NineDigits, {}},
                {"Carrier", kLimits, Integer, {{fighter, std::numeric_limits<int32_t>::min()}}},
                {"Carrier", kLimits, Signed, {}},
                {"Carrier", kLimits, NineDigits, {}}};
    for (const auto& r : rows) {
        const std::vector<TypeCount> got = w.types.get_type_counts(w[r.type], r.tag, r.rule);
        CHECK(std::ranges::equal(got, r.entries, [](const TypeCount& a, const TypeCount& b) { return a.type == b.type && a.count == b.count; }));
    }
}

void test_object_behaviors(const World& w) {
    using enum BehaviorSet;
    static constexpr struct {
        const char* type;
        BehaviorTypeId id;
        bool galactic, land, space, any;
    } kRows[] = {{"Plain", beh::Selectable, false, false, false, false}, {"Every_Mode", beh::Selectable, true, true, true, true},
                 {"By_Mode", beh::Targeting, true, true, true, true},    {"By_Mode", beh::Planet, true, false, false, true},
                 {"By_Mode", beh::Selectable, false, true, true, true},  {"By_Mode", beh::Weapon, false, false, true, true},
                 {"By_Mode", kNoBehavior, false, false, false, false}};
    for (const auto& r : kRows) {
        const auto has = [&](BehaviorSet mode) { return w.types.object_has_behavior(w[r.type], mode, r.id); };
        CHECK(has(Galactic) == r.galactic && has(Land) == r.land && has(Space) == r.space && has(Union) == r.any);
    }
}

void test_models(const World& w) {
    static constexpr struct {
        const char* type;
        bool galactic, land, space;
    } kRows[] = {{"Plain", false, false, false}, {"Space_Model", false, false, true}, {"Other_Models", true, true, false}};
    for (const auto& r : kRows) {
        const TypeIndex t = w[r.type];
        CHECK(w.types.has_model(t, ModeKind::Galactic) == r.galactic);
        CHECK(w.types.has_model(t, ModeKind::Land) == r.land);
        CHECK(w.types.has_model(t, ModeKind::Space) == r.space);
    }
}

void test_scale(const World& w) {
    static constexpr struct {
        const char* type;
        float scale;
    } kRows[] = {{"Plain", 1.0f}, {"Half_Scale", 0.5f}, {"Zero_Scale", 1.0f}, {"Negative_Scale", 1.0f}};
    for (const auto& r : kRows) CHECK(w.types.scale_factor(w[r.type]) == r.scale);
}

}  // namespace

ALAMO_TEST_MAIN("alamo_objects_type_facts_tests") {
    const fs::path root = fs::temp_directory_path() / "alamo_objects_type_facts";
    std::error_code ec;
    fs::remove_all(root, ec);
    write_file(root / "Data/XML/GameObjectFiles.xml", "<L><File>T.xml</File></L>");
    write_file(root / "Data/XML/T.xml", kTypes);
    const DirectoryProvider files(path_to_utf8(root));
    World w;
    CHECK(w.raw.load(files));
    CHECK(w.types.build(w.raw, &files));
    test_members(w);
    test_heroes(w);
    test_member_names(w);
    test_tactical_combat_power(w);
    test_named_heroes(w);
    test_type_counts(w);
    test_object_behaviors(w);
    test_models(w);
    test_scale(w);
    fs::remove_all(root, ec);
    std::printf(g_fail ? "FAILED\n" : "ok\n");
    return g_fail ? 1 : 0;
}
