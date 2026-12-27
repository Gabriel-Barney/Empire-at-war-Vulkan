// #2307: characterise registration order at each battle unit entry point.
// These are the port's current rows. In particular the movement owner after leaving a garrison is unexplained.
#include "battle_test_fixture.hpp"

namespace {

using TA = TacticalBattleTestAccess;
using S = TA::ArrivalStep;
using Id = objects::ObjectId;

std::string arrival_types(std::string types) {
    types.insert(types.find("</S10>"), R"(
 <GroundInfantry Name="Joiner"><Variant_Of_Existing_Type>S10_Trooper</Variant_Of_Existing_Type>
  <Behavior>SELECTABLE, WEAPON, DAMAGE_TRACKING</Behavior><LandBehavior>WALK_LOCOMOTOR, GARRISON_UNIT</LandBehavior>
  <Garrison_Category>Infantry</Garrison_Category><Is_Squashable>Yes</Is_Squashable>
  <UnitCollisionClass>Infantry</UnitCollisionClass></GroundInfantry>
 <GroundCompany Name="Joiners"><Company_Units>Joiner</Company_Units><Population_Value>1</Population_Value></GroundCompany>
 <GroundInfantry Name="TeamJoiner"><Variant_Of_Existing_Type>Joiner</Variant_Of_Existing_Type><Create_Team>Yes</Create_Team></GroundInfantry>
 <Team Name="Team"><Behavior>TEAM</Behavior></Team>
 <SpecialStructure Name="Bunker"><Tactical_Health>500</Tactical_Health><CategoryMask>Structure</CategoryMask>
  <Behavior>SELECTABLE</Behavior><LandBehavior>GARRISON_STRUCTURE</LandBehavior><Garrison_Category>Infantry</Garrison_Category>
  <Num_Garrison_Slots>4</Num_Garrison_Slots></SpecialStructure>
 <SpecialStructure Name="BuildPad"><Behavior>TACTICAL_BUILD_OBJECTS</Behavior><Capture_Point_Radius>100</Capture_Point_Radius>
  <Tactical_Buildable_Objects_Campaign>Empire, Building</Tactical_Buildable_Objects_Campaign></SpecialStructure>
 <SpecialStructure Name="Building"><Tactical_Health>100</Tactical_Health><Tactical_Build_Time_Seconds>2</Tactical_Build_Time_Seconds>
  <Behavior>DAMAGE_TRACKING</Behavior><Tactical_Buildable_Constructed>Bunker</Tactical_Buildable_Constructed></SpecialStructure>
)");
    return types;
}

Id find(const objects::ObjectStore& st, objects::TypeIndex type, int32_t owner) {
    for (const objects::ObjectHandle h : st.all_objects())
        if (st.alive(h) && st.type(h) == type && st.owner(h) == owner) return st.id(h);
    return objects::kNoObjectId;
}

// #2307: drive the same enemy crusher over the tile twice. Only the second pass gives the
// returned mover the owner it still has in the store. The movement tick reports, but does not apply, a crush.
void check_crush(TacticalBattle& b, Id victim, int32_t owner) {
    namespace mv = tactical::movement;
    auto& movement = TA::movement(b);
    movement.set_scatters_fn([](int32_t) { return false; });
    mv::UnitDesc crusher;
    crusher.id = 200;
    crusher.owner = 1;
    crusher.pos = mv::cell_center(12, 20);
    crusher.max_speed = 5.0f;
    crusher.turn_rate = 10.0f;
    crusher.movement_class = 11;
    crusher.collision_class = mv::kUccGiantVehicle;
    crusher.radius = 30.0f;
    crusher.crusher = true;
    SimRng rng(3);
    uint32_t frame = 1;
    for (const bool restore_owner : {false, true}) {
        CHECK(movement.teleport(victim, mv::cell_center(20, 20), 0.0f, 0.0f, frame));
        if (restore_owner) CHECK(movement.set_owner(victim, owner));
        CHECK(movement.add_unit(crusher));
        mv::MoveOrder order;
        order.units = {crusher.id};
        order.destination = mv::cell_center(40, 20);
        movement.move(order, rng, frame);
        movement.coordinator_update(frame, frame, rng);
        bool crushed = false;
        for (uint32_t i = 0; i < 400 && movement.view(crusher.id).has_goal; ++i) {
            movement.tick(frame++, rng, serial_for);
            for (const auto& e : movement.crush_events())
                if (e.crusher == crusher.id && e.victim == victim) crushed = true;
        }
        CHECK(movement.view(crusher.id).pos.x > mv::cell_center(20, 20).x);
        std::printf("  garrison exit movement owner %d, crush event %s\n", restore_owner ? owner : -1, crushed ? "yes" : "no");
        CHECK(crushed == restore_owner);
        CHECK(movement.remove_unit(crusher.id));
    }
}

void arrivals(const Data& d) {
    GameRandom random;
    random.seed_session(2026);
    SimRng& rng = random.synced();
    GameModeManager modes(d.types, 4);
    GameMode& gm = modes.push(ModeKind::Galactic);
    gm.primary().bind_sync_rng(&rng);
    galactic::GalacticSim gs(d.rules, gm.primary(), rng);
    auto setup = make_setup(d, true);
    const auto company = type_of(d, "Joiners");
    const auto trooper = type_of(d, "Joiner");
    setup.forces = {{0, 1, company}, {1, 2, company}};
    CHECK(gs.start(setup));
    galactic::BattleRequest req;
    req.info.kind = galactic::ConflictKind::Land;
    req.info.planet = 1;
    req.info.attacker = 1;
    req.info.defender = 0;
    req.linked = true;  // retain the attacker's map placement alongside the defender's
    req.map = "S10_Land_B";
    req.forces.resize(2);
    req.forces[0].player = 0;
    req.forces[0].start = gs.planets()[1].surface;
    req.forces[1].player = 1;
    req.forces[1].reserve = gs.planets()[2].surface;

    auto map = land_map();
    float x = 600.0f;
    for (const char* name : {"Joiner", "Bunker", "BuildPad", "TeamJoiner"}) {
        terrain::ObjectPlacement p;
        p.type_crc = name_crc(name);
        p.owner = d.rules.find_faction(std::string_view(name) == "Joiner" ? "Underworld" : "Empire");
        p.position[0] = x;
        p.position[1] = 600.0f;
        map.objects.push_back(p);
        x += 500.0f;
    }
    auto& mode = static_cast<TacticalMode&>(modes.push(ModeKind::Land));
    objects::ObjectStore& st = mode.primary();
    st.bind_sync_rng(&rng);
    std::vector<TA::ArrivalNote> trace;
    TacticalBattle b(*d.catalog, gs, d.crules, req, BattleConfig{}, serial_for);
    TA::set_arrival_trace(b, &trace);
    b.setup(mode, std::move(map), rng, 4, serial_for);

    CHECK(rng.draws() == 15);  // cumulative draws from the original registration paths at 33cf7d3f

    const Id deployed = find(st, trooper, 0);
    const Id placed = find(st, trooper, 1);
    const Id bunker = find(st, type_of(d, "Bunker"), 0);
    const Id pad = find(st, type_of(d, "BuildPad"), 0);
    CHECK(pad != objects::kNoObjectId);
    const auto reserve = b.script_spawn_from_pool(mode, company, 1, {1700, 1100, 0}, rng);
    CHECK(rng.draws() == 17);
    CHECK(reserve.size() == 1);
    if (reserve.empty()) return;
    CHECK(b.pad_build(mode, pad, type_of(d, "Building"), false) == 1);
    CHECK(rng.draws() == 18);
    const Id building = b.pad_contents(pad);
    objects::SpawnParams sp;
    sp.type = trooper;
    sp.owner = 1;
    sp.position = {800, 1200, 0};
    sp.facing = {1, 0, 0};
    const Id spawned = st.id(b.script_spawn(mode, sp));
    CHECK(rng.draws() == 20);
    const Id launched = TA::launch_member(b, mode, company, trooper, rng);
    CHECK(rng.draws() == 22);
    const Id team = TA::launch_member(b, mode, company, type_of(d, "TeamJoiner"), rng);
    CHECK(rng.draws() == 24);

    struct Row {
        const char* cause;
        Id id;
        int32_t owner;
        std::vector<S> steps;
    };
    const std::vector<S> early{S::Movement, S::Abilities, S::Range, S::Hangar, S::Garrison, S::SpecialWeapons};
    std::vector<S> force{S::Movement, S::Abilities, S::Hangar, S::Range, S::Garrison, S::SpecialWeapons};
#ifdef ALAMO_SIM_HAVE_AI_TACTICAL
    force.push_back(S::DamageTracking);
#endif
    const std::vector<S> fixed{S::Abilities, S::Range, S::Hangar, S::Garrison, S::SpecialWeapons};
    const std::vector<S> late{S::Abilities, S::Range, S::Hangar, S::Garrison, S::SpecialWeapons, S::Movement};
    const auto check = [&](const Row& row) {
        std::printf("  %s id %u\n", row.cause, static_cast<unsigned>(row.id));
        CHECK(row.id != objects::kNoObjectId && TA::combat(b).has_unit(row.id));
        std::vector<S> got;
        for (const auto& n : trace) {
            if (n.id != row.id) continue;
            got.push_back(n.step);
            if (n.step == S::Movement || n.step == S::Abilities) CHECK(n.owner == row.owner);
        }
        CHECK(got == row.steps);
        CHECK(TA::movement(b).has_unit(row.id) == (std::find(row.steps.begin(), row.steps.end(), S::Movement) != row.steps.end()));
    };
    for (const Row& row : {Row{"start", deployed, 0, force}, Row{"reserve", st.id(reserve[0]), 1, force},
                           Row{"mobile map", placed, 1, early}, Row{"fixed map", bunker, 0, fixed},
                           Row{"pad", building, 0, fixed}, Row{"script spawn", spawned, 1, late},
                           Row{"launch without team", launched, 1, late}, Row{"team launch", team, 1, early}})
        check(row);

    // s4_register only adds movable occupants. Today's late movers arrive after that check.
    CHECK(b.garrison().is_unit(deployed) && b.garrison().is_unit(placed) && b.garrison().is_unit(team));
    CHECK(!b.garrison().is_unit(spawned) && !b.garrison().is_unit(launched));
    trace.clear();
    CHECK(TA::board(b, mode, bunker, deployed));
    CHECK(!TA::movement(b).has_unit(deployed));
    CHECK(b.eject_garrison(mode, bunker) == 1);
    check({"garrison exit", deployed, -1, {S::Movement}});
    CHECK(TA::combat(b).is_enemy(1, st.owner(st.find(deployed))));
    CHECK(!TA::combat(b).is_enemy(1, -1));  // the movement crush test asks this relation with the new mover's owner
    CHECK(rng.draws() == 27);
    check({"wingman joining team", TA::wingman(b, mode, team, rng), 1, early});
    CHECK(rng.draws() == 29);
    TA::set_arrival_trace(b, nullptr);
    check_crush(b, deployed, st.owner(st.find(deployed)));
}

}  // namespace

int main() {
    g_temp_prefix = "alamo_sim_unit_arrival_tests";
    const auto d = make_data({}, {.types = arrival_types});
    arrivals(*d);
    return g_fail ? 1 : 0;
}
