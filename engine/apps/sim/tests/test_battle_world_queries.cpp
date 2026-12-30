// #2328: the questions the tactical systems ask about the battle, and which of them are the same question.
#include "battle_test_fixture.hpp"
#include "alamo/test/runner.hpp"

namespace {

using TA = TacticalBattleTestAccess;
using Id = objects::ObjectId;

std::string world_types(std::string types) {
    types.insert(types.find("</S10>"), R"(
 <GroundInfantry Name="Guest"><Variant_Of_Existing_Type>S10_Trooper</Variant_Of_Existing_Type>
  <LandBehavior>WALK_LOCOMOTOR, GARRISON_UNIT</LandBehavior><Garrison_Category>Infantry</Garrison_Category></GroundInfantry>
 <GroundCompany Name="Guests"><Company_Units>Guest</Company_Units><Population_Value>1</Population_Value></GroundCompany>
 <SpecialStructure Name="Bunker"><Tactical_Health>500</Tactical_Health><CategoryMask>Structure</CategoryMask>
  <Behavior>SELECTABLE</Behavior><LandBehavior>GARRISON_STRUCTURE</LandBehavior><Garrison_Category>Infantry</Garrison_Category>
  <Num_Garrison_Slots>4</Num_Garrison_Slots></SpecialStructure>
 <SpecialStructure Name="BuildPad"><Behavior>TACTICAL_BUILD_OBJECTS</Behavior><Capture_Point_Radius>100</Capture_Point_Radius>
  <Tactical_Buildable_Objects_Campaign>Empire, Building</Tactical_Buildable_Objects_Campaign></SpecialStructure>
 <SpecialStructure Name="Building"><Tactical_Health>100</Tactical_Health><Tactical_Build_Time_Seconds>2</Tactical_Build_Time_Seconds>
  </SpecialStructure>
)");
    return types;
}

Id find(const objects::ObjectStore& st, objects::TypeIndex type) {
    for (const objects::ObjectHandle h : st.all_objects())
        if (st.alive(h) && st.type(h) == type) return st.id(h);
    return objects::kNoObjectId;
}

// "Not an enemy" and "allied" (0x39a230, relation 0) part for a neutral player and for an owner outside the table, so
// they are two questions.
void check_relations(TacticalBattle& b, int32_t players) {
    std::printf("%s\n", "relations: not hostile is not the same question as allied");
    const auto& combat = b.combat();
    const auto& world = b.garrison().world();
    int differ = 0;
    for (int32_t p = -1; p <= players; ++p)
        for (int32_t q = -1; q <= players; ++q) {
            CHECK(world.hostile(p, q) == combat.is_enemy(p, q));
            CHECK(world.allied(p, q) == (TA::relation(b, p, q) == 0));
            CHECK(world.neutral_player(p) == TA::owner_neutral(b, p));
            if (world.hostile(p, q) == world.allied(p, q)) {
                ++differ;
                CHECK(TA::relation(b, p, q) == 2 || p < 0 || q < 0 || p >= players || q >= players);
            }
        }
    CHECK(differ > 0);
}

void queries(const Data& d) {
    GameRandom random;
    random.seed_session(2026);
    SimRng& rng = random.synced();
    GameModeManager modes(d.types, 4);
    GameMode& gm = modes.push(ModeKind::Galactic);
    gm.primary().bind_sync_rng(&rng);
    galactic::GalacticSim gs(d.rules, gm.primary(), rng);
    auto setup = make_setup(d, true);
    setup.forces = {{0, 1, type_of(d, "Guests")}, {1, 2, type_of(d, "Guests")}};
    CHECK(gs.start(setup));
    galactic::BattleRequest req;
    req.info.kind = galactic::ConflictKind::Land;
    req.info.planet = 1;
    req.info.attacker = 1;
    req.info.defender = 0;
    req.map = "S10_Land_B";
    req.forces.resize(2);
    req.forces[0].player = 0;
    req.forces[0].start = gs.planets()[1].surface;
    req.forces[1].player = 1;
    auto map = land_map();
    float x = 600.0f;
    for (const char* name : {"Bunker", "BuildPad"}) {
        terrain::ObjectPlacement p;
        p.type_crc = name_crc(name);
        p.owner = d.rules.find_faction("Empire");
        p.position[0] = x;
        p.position[1] = 600.0f;
        map.objects.push_back(p);
        x += 500.0f;
    }
    auto& mode = static_cast<TacticalMode&>(modes.push(ModeKind::Land));
    objects::ObjectStore& st = mode.primary();
    st.bind_sync_rng(&rng);
    TacticalBattle b(*d.catalog, gs, d.crules, req, BattleConfig{}, serial_for);
    b.setup(mode, std::move(map), rng, 4, serial_for);

    const auto players = static_cast<int32_t>(gs.players().size());
    CHECK(players >= 3 && TA::owner_neutral(b, gs.neutral_player()) && !TA::owner_neutral(b, 0) && !TA::owner_neutral(b, -1));
    b.set_relation(0, gs.neutral_player(), galactic::Relation::Neutral);
    b.set_relation(1, 0, galactic::Relation::Ally);  // one way only
    CHECK(b.bt_allied(1, 0) && !b.bt_allied(0, 1));
    check_relations(b, players);

    std::printf("%s\n", "pads: contents that died this tick still count as contents, not as an occupant");
    const Id pad = find(st, type_of(d, "BuildPad"));
    CHECK(pad != objects::kNoObjectId && !b.pad_occupied(pad) && b.pad_contents(pad) == objects::kNoObjectId);
    CHECK(b.pad_build(mode, pad, type_of(d, "Building"), false) == 1);
    const Id building = b.pad_contents(pad);
    CHECK(building != objects::kNoObjectId && b.pad_occupied(pad));
    TA::combat(b).kill_unit(building, tactical::combat::kNoObject, tactical::combat::kKindNormal, b.frame());
    CHECK(b.pad_contents(pad) == building && !b.pad_occupied(pad) && !b.garrison().world().pad_occupied(pad));

    std::printf("%s\n", "garrisons: the holder of a unit");
    const Id guest = find(st, type_of(d, "Guest")), bunker = find(st, type_of(d, "Bunker"));
    CHECK(guest != objects::kNoObjectId && bunker != objects::kNoObjectId && b.garrison_holder_of(guest) == objects::kNoObjectId);
    CHECK(TA::board(b, mode, bunker, guest) && b.garrison_holder_of(guest) == bunker);
    CHECK(b.garrison().world().garrison_holder(guest) == bunker);
}

}  // namespace

ALAMO_TEST_MAIN("alamo_sim_world_queries_tests") {
    g_temp_prefix = "alamo_sim_world_queries_tests";
    const auto d = make_data({}, {.types = world_types});
    queries(*d);
    return g_fail ? 1 : 0;
}
