// alamo_game_galactic_pick_tests (#926, data-free): the galactic click and drag routing (galactic_pick.hpp) on hand-built
// pick spheres, rays straight down the -Z axis:
//   * a left click on a fleet inside / in front of its planet's sphere offers the fleets alone (the fleet, not the planet);
//   * a right click on a fleet orbiting a revealed planet resolves to that planet (with the planet's owner); on a fleet
//     orbiting an unrevealed planet, or on the unrevealed planet, it offers no move target;
//   * a left drag from an own fleet to a different revealed planet (or a fleet orbiting it) yields (fleet, planet); a drag
//     to an unrevealed planet, back to the source planet, or from a foreign fleet yields nothing.
#include <cstdio>
#include <memory>
#include <optional>
#include <vector>

#include "alamo/galactic/campaign.hpp"
#include "alamo/game/galactic_admission.hpp"
#include "alamo/game/galactic_pick.hpp"
#include "alamo/game/hud_feeds.hpp"
#include "alamo/objects/object_store.hpp"
#include "alamo/objects/object_types.hpp"
#include "alamo/render/galactic/galactic_panel_snapshot.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"

using namespace alamo;
using ::alamo::test::g_fail;

namespace {

constexpr int32_t kLocal = 0, kOther = 2;
constexpr uint32_t kHome = 10, kEnemy = 20, kHidden = 30;          // planets
constexpr uint32_t kOwnFleet = 100, kForeign = 200, kOwnAtHidden = 300;  // fleets

ui::PickSphere sphere(uint32_t id, float x, float y, float z, float r, int32_t owner, ui::PickKind kind) {
    ui::PickSphere s;
    s.id = id;
    s.center = {x, y, z};
    s.radius = r;
    s.owner = owner;
    s.kind = kind;
    return s;
}

// Home (revealed, local) with an own fleet inside and in front of its sphere; Enemy (revealed, foreign) with a foreign
// fleet beside it; Hidden (unrevealed) with an own fleet beside it.
const std::vector<ui::PickSphere> kItems = {
    sphere(kHome, 0, 0, 0, 50, kLocal, ui::PickKind::Planet),
    sphere(kEnemy, 500, 0, 0, 50, kOther, ui::PickKind::Planet),
    sphere(kHidden, -500, 0, 0, 50, -1, ui::PickKind::Planet),
    sphere(kOwnFleet, 0, 30, 20, 10, kLocal, ui::PickKind::Fleet),
    sphere(kForeign, 560, 0, 0, 10, kOther, ui::PickKind::Fleet),
    sphere(kOwnAtHidden, -560, 0, 0, 10, kLocal, ui::PickKind::Fleet),
};

tactical::Ray down(float x, float y) { return {{x, y, 1000.0f}, {0.0f, 0.0f, -1.0f}, 2000.0f}; }

game::GalacticPickInput input() {
    game::GalacticPickInput in;
    in.items = kItems;
    in.local_player = kLocal;
    in.fleet_planet = [](uint32_t fleet) -> uint32_t {
        switch (fleet) {
            case kOwnFleet: return kHome;
            case kForeign: return kEnemy;
            case kOwnAtHidden: return kHidden;
            default: return 0;
        }
    };
    in.move_target = [](uint32_t planet) { return planet == kHome || planet == kEnemy; };
    return in;
}

game::GalacticPick click(bool right, float x, float y) {
    game::GalacticPickInput in = input();
    in.mouse = down(x, y);
    (right ? in.right : in.left).click = true;
    return game::galactic_pick(in);
}

std::optional<ui::PickSphere> hit(const game::GalacticPick& p, float x, float y) {
    const auto i = ui::pick_spheres(p.click_items, down(x, y));
    return i ? std::optional<ui::PickSphere>(p.click_items[*i]) : std::nullopt;
}

std::optional<game::GalacticDragMove> drag(float x0, float y0, float x1, float y1) {
    game::GalacticPickInput in = input();
    in.mouse = down(x1, y1);
    in.left.drag_ended = true;
    in.drag_from = down(x0, y0);
    in.drag_to = down(x1, y1);
    return game::galactic_pick(in).drag_move;
}

void left_click() {
    // the scene is the playtest's: the plain nearest-sphere pick gives the planet (its sphere is entered first)
    const auto plain = ui::pick_spheres(kItems, down(0, 30));
    CHECK(plain && kItems[*plain].id == kHome);
    const game::GalacticPick p = click(false, 0, 30);
    const auto h = hit(p, 0, 30);
    CHECK(h && h->id == kOwnFleet && h->kind == ui::PickKind::Fleet);
    CHECK(p.click_items.size() == 3);  // the fleets alone
    for (const ui::PickSphere& s : p.click_items) CHECK(s.kind == ui::PickKind::Fleet);
    // a left click that hits no fleet: every sphere (the planet is picked)
    const game::GalacticPick q = click(false, 0, 0);
    CHECK(q.click_items.size() == kItems.size());
    const auto hp = hit(q, 0, 0);
    CHECK(hp && hp->id == kHome && hp->kind == ui::PickKind::Planet);
    CHECK(!q.drag_move);
    // no click: every sphere
    game::GalacticPickInput idle = input();
    idle.mouse = down(0, 30);
    CHECK(game::galactic_pick(idle).click_items.size() == kItems.size());
    CHECK(game::galactic_pick(idle).fleets.size() == 3);
}

void right_click() {
    // a fleet orbiting a revealed planet -> that planet, with the planet's owner
    const auto e = hit(click(true, 560, 0), 560, 0);
    CHECK(e && e->id == kEnemy && e->kind == ui::PickKind::Planet && e->owner == kOther);
    const auto h = hit(click(true, 0, 30), 0, 30);
    CHECK(h && h->id == kHome && h->kind == ui::PickKind::Planet);
    // the revealed planet itself
    const auto p = hit(click(true, 500, 0), 500, 0);
    CHECK(p && p->id == kEnemy);
    // a fleet orbiting an unrevealed planet, and the unrevealed planet: no move target
    CHECK(!hit(click(true, -560, 0), -560, 0));
    CHECK(!hit(click(true, -500, 0), -500, 0));
    for (const ui::PickSphere& s : click(true, 0, 0).click_items) CHECK(s.kind == ui::PickKind::Planet && s.id != kHidden);
}

void drags() {
    // own fleet -> a different revealed planet, or a drop on a fleet orbiting it
    const auto a = drag(0, 30, 500, 0);
    CHECK(a && a->fleet == kOwnFleet && a->planet == kEnemy);
    const auto b = drag(0, 30, 560, 0);
    CHECK(b && b->fleet == kOwnFleet && b->planet == kEnemy);
    const auto c = drag(-560, 0, 0, 0);  // own fleet at the hidden planet -> home
    CHECK(c && c->fleet == kOwnAtHidden && c->planet == kHome);
    // nothing: an unrevealed planet, back to the source planet, from a foreign fleet, from a planet, onto nothing
    CHECK(!drag(0, 30, -500, 0));
    CHECK(!drag(0, 30, 0, 0));
    CHECK(!drag(560, 0, 0, 0));
    CHECK(!drag(500, 0, 0, 0));
    CHECK(!drag(0, 30, 250, 250));
    // a release that ended no drag: nothing
    game::GalacticPickInput in = input();
    in.drag_from = down(0, 30);
    in.drag_to = down(500, 0);
    in.left.click = true;
    CHECK(!game::galactic_pick(in).drag_move);
}

// #1936 (18b): picking, drag moves, drag route previews, and slot-0 consolidation driven strictly from a copied
// GalacticPanelSnapshot AFTER mutating and destroying the source GalacticSim must match inline GalacticSim helpers.
void copied_snapshot_pick_drag_route_and_consolidation() {
    using namespace alamo::galactic;
    GalacticRules rules;
    rules.factions.resize(2);
    rules.factions[0].name = "Empire";
    rules.factions[0].can_control_planets = rules.factions[0].is_playable = true;
    rules.factions[1].name = "Rebel";
    rules.factions[1].can_control_planets = rules.factions[1].is_playable = true;

    rules.types.resize(3);
    rules.types[0].name = "Planet_Test";
    rules.types[0].kind = UnitKind::Planet;
    rules.types[1].name = "Ship_A";
    rules.types[1].kind = UnitKind::SpaceUnit;
    rules.types[1].hyperspace = true;
    rules.types[1].hyperspace_speed = 1.0f;
    rules.types[1].affiliation = {0, 1};
    rules.types[2].name = "Ship_B";
    rules.types[2].kind = UnitKind::SpaceUnit;
    rules.types[2].hyperspace = true;
    rules.types[2].hyperspace_speed = 1.0f;
    rules.types[2].affiliation = {0, 1};

    GalacticSetup setup;
    const auto r_home = setup.map.planets.add("Home");
    const auto r_enemy = setup.map.planets.add("Enemy");
    const auto r_hidden = setup.map.planets.add("Hidden");
    setup.map.planets.flags[r_home] = kPlanetHasPlanetBehavior;
    setup.map.planets.flags[r_enemy] = kPlanetHasPlanetBehavior;
    setup.map.planets.flags[r_hidden] = kPlanetHasPlanetBehavior;
    setup.map.planets.position[r_home] = {0.0f, 0.0f, 0.0f};
    setup.map.planets.position[r_enemy] = {500.0f, 0.0f, 0.0f};
    setup.map.planets.position[r_hidden] = {-500.0f, 0.0f, 0.0f};
    setup.map.max_fleet_move_distance = 600.0f;
    setup.planet_type = {0, 0, 0};
    setup.players.resize(2);
    setup.players[0].faction = 0;
    setup.players[0].human = true;
    setup.players[0].credits = 1000.0f;
    setup.players[1].faction = 1;
    setup.players[1].credits = 1000.0f;
    setup.forces = {{0, r_home, 1}, {1, r_enemy, 1}};

    objects::GameObjectTypes raw_types;
    objects::IdCounter ids;
    objects::ObjectStore store{objects::ModeKind::Galactic, objects::StoreKind::Primary, raw_types, &ids};
    SimRng rng{0x4242u};
    auto sim = std::make_unique<GalacticSim>(rules, store, rng);
    CHECK(sim->start(setup));
    sim->set_planet_revealed(r_home, true);
    sim->set_planet_revealed(r_enemy, true);
    sim->set_planet_revealed(r_hidden, false);

    // Spawn two separate slot-0 fleets for player 0 at Home (stealth split then un-stealth) so slot0_consolidation
    // produces a real merge command, plus an own fleet at Hidden.
    const auto s2 = sim->spawn_unit(0, r_home, 2);
    CHECK(s2);
    sim->set_galactic_stealth(s2, true);
    const auto s3 = sim->spawn_unit(0, r_home, 1);
    CHECK(s3);
    sim->set_galactic_stealth(s2, false);
    const auto hidden_ship = sim->spawn_unit(0, r_hidden, 1);
    CHECK(hidden_ship);

    const uint32_t home_id = static_cast<uint32_t>(store.id(sim->planets()[r_home].object));
    const uint32_t enemy_id = static_cast<uint32_t>(store.id(sim->planets()[r_enemy].object));
    const uint32_t hidden_id = static_cast<uint32_t>(store.id(sim->planets()[r_hidden].object));
    const auto home_fleets = sim->fleets_at(r_home, 0);
    const auto enemy_fleets = sim->fleets_at(r_enemy, 1);
    const auto hidden_fleets = sim->fleets_at(r_hidden, 0);
    CHECK(home_fleets.size() >= 2 && !enemy_fleets.empty() && !hidden_fleets.empty());
    const uint32_t f1_id = static_cast<uint32_t>(store.id(sim->fleets()[home_fleets.front()].object));
    const uint32_t f_enemy_id = static_cast<uint32_t>(store.id(sim->fleets()[enemy_fleets.front()].object));
    const uint32_t f_hidden_id = static_cast<uint32_t>(store.id(sim->fleets()[hidden_fleets.front()].object));

    // Reference inline results BEFORE snapshot capture / mutation.
    const std::vector<commands::EventData> inline_consolidation = game::slot0_consolidation(*sim, 0, r_home);
    CHECK(!inline_consolidation.empty());
    const PlayerView inline_pv = sim->player_view(0, false);
    PathRequest inline_req;
    inline_req.source = r_home;
    inline_req.destination = r_enemy;
    inline_req.always_accept_destination = true;
    PathScratch inline_scratch;
    std::vector<PlanetIndex> inline_route;
    CHECK(find_fleet_path(sim->graph(), inline_pv, inline_req, inline_scratch, inline_route));
    CHECK(inline_route.size() == 2 && inline_route[0] == r_home && inline_route[1] == r_enemy);

    // Capture immutable GalacticPanelSnapshot.
    render::GalacticPanelCaptureContext ctx;
    ctx.tick = 10;
    ctx.local_player = 0;
    render::GalacticPanelSnapshot snap;
    render::build_galactic_panel_snapshot(*sim, ctx, snap);

    // Build pick spheres purely from copied snapshot data.
    std::vector<ui::PickSphere> items;
    for (const auto& pe : snap.planets.planets) {
        items.push_back(sphere(pe.id, pe.position.x, pe.position.y, pe.position.z, 50.0f, pe.owner, ui::PickKind::Planet));
    }
    items.push_back(sphere(f1_id, 0.0f, 30.0f, 20.0f, 10.0f, 0, ui::PickKind::Fleet));
    items.push_back(sphere(f_enemy_id, 560.0f, 0.0f, 0.0f, 10.0f, 1, ui::PickKind::Fleet));
    items.push_back(sphere(f_hidden_id, -560.0f, 0.0f, 0.0f, 10.0f, 0, ui::PickKind::Fleet));

    // Mutate AND destroy source GalacticSim before running any copied-data pick/route/consolidation queries.
    sim->set_planet_revealed(r_home, false);
    sim->set_planet_revealed(r_enemy, false);
    sim->set_planet_revealed(r_hidden, true);
    sim->change_owner(sim->planets()[r_home].object, 1);
    sim->change_owner(sim->planets()[r_enemy].object, 0);
    sim.reset();

    // 1. Move target reveal checks strictly from copied snapshot.
    CHECK(game::galactic_move_target_revealed(snap, home_id));
    CHECK(game::galactic_move_target_revealed(snap, enemy_id));
    CHECK(!game::galactic_move_target_revealed(snap, hidden_id));
    CHECK(game::galactic_move_target_revealed(snap, 999999u));  // non-planet id passes through

    // 2. Picking and drag moves driven purely by copied snapshot.
    auto make_snap_input = [&]() {
        game::GalacticPickInput in;
        in.items = items;
        in.local_player = 0;
        in.fleet_planet = [&snap](uint32_t fleet) -> uint32_t {
            const auto* fe = snap.fleets.find_fleet(fleet);
            if (!fe) return 0;
            const auto* pe = snap.planets.at(fe->planet);
            return pe ? pe->id : 0;
        };
        in.move_target = [&snap](uint32_t planet) { return game::galactic_move_target_revealed(snap, planet); };
        return in;
    };
    {
        auto in = make_snap_input();
        in.mouse = down(0, 30);
        in.left.click = true;
        const auto h = hit(game::galactic_pick(in), 0, 30);
        CHECK(h && h->id == f1_id && h->kind == ui::PickKind::Fleet);
    }
    {
        auto in = make_snap_input();
        in.mouse = down(560, 0);
        in.right.click = true;
        const auto h = hit(game::galactic_pick(in), 560, 0);
        CHECK(h && h->id == enemy_id && h->kind == ui::PickKind::Planet);
    }
    {
        auto in = make_snap_input();
        in.mouse = down(-500, 0);
        in.right.click = true;
        CHECK(!hit(game::galactic_pick(in), -500, 0));
    }
    {
        auto in = make_snap_input();
        in.left.drag_ended = true;
        in.drag_from = down(0, 30);
        in.drag_to = down(500, 0);
        in.mouse = down(500, 0);
        const auto dm = game::galactic_pick(in).drag_move;
        CHECK(dm && dm->fleet == f1_id && dm->planet == enemy_id);
    }
    {
        auto in = make_snap_input();
        in.left.drag_ended = true;
        in.drag_from = down(0, 30);
        in.drag_to = down(-500, 0);
        in.mouse = down(-500, 0);
        CHECK(!game::galactic_pick(in).drag_move);
    }

    // 3. Drag route preview from copied snapshot matches inline pathfinder.
    const auto snap_route = game::galactic_drag_route_preview(snap, f1_id, enemy_id);
    CHECK(snap_route == inline_route);
    CHECK(game::galactic_drag_route_preview(snap, f1_id, home_id).empty());
    CHECK(game::galactic_drag_route_preview(snap, f1_id, hidden_id).empty());

    // 4. Slot-0 consolidation from copied snapshot matches inline slot0_consolidation identically.
    const auto snap_consolidation = game::galactic_slot0_consolidation(snap, 0, home_id);
    CHECK(snap_consolidation == inline_consolidation);
}

}  // namespace

ALAMO_TEST_MAIN("alamo_game_galactic_pick_tests") {
    left_click();
    right_click();
    drags();
    copied_snapshot_pick_drag_route_and_consolidation();
    return ::alamo::test::report("alamo_game_galactic_pick_tests");
}
