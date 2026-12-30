// Data-free (#1243): the g_planet_fleet emblem index of 0x3d18f0 (docs/re/stored_gameobject_rows.md) -
// game::galactic_faction_emblem by the GameConstants side names, game::galactic_fleet_emblem by the first direct member
// type with a Galactic_Fleet_Override_Icon_Index.
#include <array>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include "alamo/core/file_provider.hpp"
#include "alamo/game/hud_feeds.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/object_types.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"

using namespace alamo;
using ::alamo::test::g_fail;

namespace {

class MemoryProvider final : public FileProvider {
public:
    void add(const std::string& path, const std::string& text) {
        files_[normalize_path(path)] = std::vector<uint8_t>(text.begin(), text.end());
    }
    bool read(std::string_view path, std::vector<uint8_t>& out) const override {
        auto it = files_.find(normalize_path(path));
        if (it == files_.end()) return false;
        out = it->second;
        return true;
    }
    bool exists(std::string_view path) const override { return files_.count(normalize_path(path)) != 0; }
    std::string origin(std::string_view path) const override { return exists(path) ? "mem:" + std::string(path) : ""; }

private:
    std::map<std::string, std::vector<uint8_t>> files_;
};

// GameConstants as FoC sets them (REBEL / EMPIRE / UNDERWORLD) and a mod that renames its sides.
void test_faction_emblem() {
    galactic::EconomyConstants foc;
    foc.good_side_name = "REBEL";
    foc.evil_side_name = "EMPIRE";
    foc.corrupt_side_name = "UNDERWORLD";
    CHECK(game::galactic_faction_emblem("Rebel", foc) == 0);
    CHECK(game::galactic_faction_emblem("Empire", foc) == 1);
    CHECK(game::galactic_faction_emblem("Pirates", foc) == 2);
    CHECK(game::galactic_faction_emblem("Pirate", foc) == 2);
    CHECK(game::galactic_faction_emblem("Underworld", foc) == 3);
    CHECK(game::galactic_faction_emblem("Hutts", foc) == 4);

    galactic::EconomyConstants mod;  // the sides follow GameConstants, not FoC's names
    mod.good_side_name = "New_Republic";
    mod.evil_side_name = "Imperial_Remnant";
    CHECK(game::galactic_faction_emblem("new_republic", mod) == 0);
    CHECK(game::galactic_faction_emblem("Imperial_Remnant", mod) == 1);
    CHECK(game::galactic_faction_emblem("Rebel", mod) == 4);
    CHECK(game::galactic_faction_emblem("Underworld", mod) == 4);  // no Corrupt_Side_Name: no faction matches it

    std::printf("faction emblem: GameConstants sides 0 / 1 / 3, Pirate 2, other 4\n");
}

// ledger: verifies GameObjectType.Galactic_Fleet_Override_Icon_Index
void test_fleet_emblem() {
    MemoryProvider files;
    files.add("Data\\XML\\GameObjectFiles.xml", "<L><File>E1243.xml</File></L>");
    files.add("Data\\XML\\E1243.xml", R"(<?xml version="1.0"?>
<E>
 <SpaceUnit Name="E_Star_Destroyer"></SpaceUnit>
 <SpaceUnit Name="E_Death_Star"><Galactic_Fleet_Override_Icon_Index>4</Galactic_Fleet_Override_Icon_Index></SpaceUnit>
 <SpaceUnit Name="E_Emblem_Zero"><Galactic_Fleet_Override_Icon_Index>0</Galactic_Fleet_Override_Icon_Index></SpaceUnit>
</E>
)");
    objects::ObjectTypeDatabase raw;
    CHECK(raw.load(files));
    objects::GameObjectTypes types;
    CHECK(types.build(raw, &files));
    const objects::TypeIndex isd = types.resolve_name("E_Star_Destroyer");
    const objects::TypeIndex ds = types.resolve_name("E_Death_Star");
    const objects::TypeIndex zero = types.resolve_name("E_Emblem_Zero");
    CHECK(isd != objects::kNone && ds != objects::kNone && zero != objects::kNone);
    if (isd == objects::kNone || ds == objects::kNone || zero == objects::kNone) return;

    CHECK(types.get(isd, objects::tags::Galactic_Fleet_Override_Icon_Index) == -1);  // unset: no override
    // A fleet holding the Death Star shows emblem 4 wherever it sits in the fleet.
    CHECK(game::galactic_fleet_emblem(types, std::array{isd, ds}, 1) == 4);
    CHECK(game::galactic_fleet_emblem(types, std::array{ds, isd}, 1) == 4);
    // Without one, the owner faction's emblem.
    CHECK(game::galactic_fleet_emblem(types, std::array{isd, isd}, 1) == 1);
    CHECK(game::galactic_fleet_emblem(types, std::span<const objects::TypeIndex>{}, 3) == 3);
    // The first member with an index wins; 0 is an index, only -1 is "none".
    CHECK(game::galactic_fleet_emblem(types, std::array{isd, zero, ds}, 1) == 0);
    CHECK(game::galactic_fleet_emblem(types, std::array{objects::kNone, ds}, 1) == 4);  // a bad index is skipped

    std::printf("fleet emblem: first member's Galactic_Fleet_Override_Icon_Index, else the faction's\n");
}

}  // namespace

ALAMO_TEST_MAIN("alamo_game_galactic_emblem_tests") {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    test_faction_emblem();
    test_fleet_emblem();
    return g_fail == 0 ? 0 : 1;
}
