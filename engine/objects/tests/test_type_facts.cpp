// The questions about a type that several systems ask (GameObjectTypes), each as a table over synthetic types.
#include <cstdio>
#include <filesystem>
#include <string_view>
#include <vector>

#include "alamo/core/file_provider.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/objects/game_object_types.hpp"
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
 <SpaceUnit Name="Former_Hero"><Variant_Of_Existing_Type>Named_Hero</Variant_Of_Existing_Type><Is_Named_Hero>No</Is_Named_Hero></SpaceUnit>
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

}  // namespace

int main() {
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
    fs::remove_all(root, ec);
    std::printf(g_fail ? "FAILED\n" : "ok\n");
    return g_fail ? 1 : 0;
}
