// The Galactic HUD from a simulation without a renderer or game data.
#include "alamo/game/galactic_hud_feed.hpp"
#include "alamo/game/presentation_lifetime.hpp"
#include "alamo/ui/hud_font.hpp"

#include <cstdio>

using namespace alamo;
using namespace alamo::galactic;

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return 1; } } while (false)

static int fleet_drop() {
    // A world drag ends over a revealed planet. The local selection and the two
    // commands must agree before any HUD action reads the selection.
    game::SessionPresentation session;
    auto& panels = session.panels;
    ui::PickSphere fleet, planet;
    fleet.id = 7;
    fleet.owner = 0;
    fleet.kind = ui::PickKind::Fleet;
    fleet.radius = 5;
    planet.id = 42;
    planet.kind = ui::PickKind::Planet;
    planet.center.x = 100;
    planet.radius = 10;
    const ui::PickSphere items[]{fleet, planet};
    game::GalacticPickInput drag;
    drag.items = items;
    drag.fleet_planet = [](uint32_t) { return 1u; };
    drag.move_target = [](uint32_t id) { return id == 42; };
    ui::InputState input;
    ui::InputFrame mouse;
    mouse.buttons_down = mouse.buttons_pressed = ui::button_bit(ui::Button::Left);
    input.update(mouse);
    mouse.buttons_pressed = 0;
    mouse.mouse_x = 100;
    input.update(mouse);
    drag.left = input.button(ui::Button::Left);
    CHECK(drag.left.dragging && !game::galactic_pick(drag).drag_move);
    mouse.buttons_down = 0;
    mouse.buttons_released = ui::button_bit(ui::Button::Left);
    input.update(mouse);
    drag.left = input.button(ui::Button::Left);
    drag.drag_from = {{static_cast<float>(drag.left.drag.x0), 0, 50}, {0, 0, -1}, 100};
    drag.drag_to = {{static_cast<float>(drag.left.drag.x1), 0, 50}, {0, 0, -1}, 100};
    const auto drop = game::galactic_pick(drag);
    const auto orders = game::GalacticPanels::world_orders(session.orders, drop);
    CHECK(session.orders.selection() == std::vector<uint32_t>{7});
    CHECK(orders.size() == 2 && orders[0] == commands::ev::select({7}) &&
          orders[1] == commands::ev::move_object_to_object(7, 42));
    mouse.buttons_released = 0;
    input.update(mouse);
    drag.left = input.button(ui::Button::Left);
    CHECK(game::GalacticPanels::world_orders(session.orders, game::galactic_pick(drag)).empty());

    // Only a drop that issued an order gets a sound. A session change cancels a drag.
    using Cue = game::GalacticPanels::DragCue;
    CHECK(panels.drag_cue(true, false) == Cue::Start);
    CHECK(panels.drag_cue(true, false) == Cue::None);
    CHECK(panels.drag_cue(false, true) == Cue::Drop);
    CHECK(panels.drag_cue(true, false) == Cue::Start);
    CHECK(panels.drag_cue(false, false) == Cue::None);
    CHECK(panels.drag_cue(true, false) == Cue::Start);
    session.end_session();
    CHECK(panels.drag_cue(false, true) == Cue::None);
    return 0;
}

static int special_panels() {
    ui::ComponentTable table;
    ui::TextureAtlas atlas;
    auto raster = ui::make_box_rasterizer();
    ui::FontCache fonts(*raster);
    game::SessionPresentation session;
    auto& panels = session.panels;
    for (auto* panel : panels.all()) panel->init(table, atlas, fonts);
    panels.build_special({}, kSpecialBlackMarket, 42, {});
    CHECK(panels.market.open() && panels.special_open());
    panels.build_special({}, kSpecialCorruption, 42, {});
    CHECK(!panels.market.open() && panels.corruption.open());
    session.end_battle();
    CHECK(panels.corruption.open());
    session.end_session();
    CHECK(!panels.special_open());
    return 0;
}

int main() {
    CHECK(special_panels() == 0);
    CHECK(fleet_drop() == 0);
    game::GameData data;
    auto& rules = data.rules;
    rules.factions.resize(3);
    rules.factions[0].name = "Empire";
    rules.factions[1].name = "Rebel";
    for (size_t i = 0; i < 2; ++i) rules.factions[i].can_control_planets = rules.factions[i].is_playable = true;
    rules.factions[2].name = "Neutral";
    rules.factions[2].is_neutral = true;
    rules.types.resize(6);
    rules.types[0].kind = UnitKind::Planet;
    rules.types[0].max_space_base = 3;
    rules.types[0].ground_structure_slots = 4;
    rules.types[1].kind = UnitKind::SpaceUnit;
    rules.types[1].hyperspace = true;
    rules.types[1].hyperspace_speed = 1.0f;
    rules.types[2].kind = UnitKind::StarBase;
    rules.types[2].base_level = 1;
    rules.types[3].kind = UnitKind::GroundUnit;
    rules.types[4].kind = UnitKind::GroundUnit;
    rules.types[4].company_transport = 1;
    rules.types[4].always_spawn_in_orbit = true;
    rules.types[5].kind = UnitKind::Squadron;
    rules.types[1].squadron_capacity = 1;
    rules.special.types.resize(6);
    rules.special.types[1].ability_entry_names = {"Destroy"};
    rules.special.activated_destroy_planet = {"Destroy"};
    GalacticSetup setup;
    for (const char* name : {"Home", "Away", "Far", "Beyond"}) {
        const auto row = setup.map.planets.add(name);
        setup.map.planets.flags[row] = kPlanetHasPlanetBehavior;
        setup.planet_type.push_back(0);
    }
    setup.map.planets.position[1].x = 50.0f;
    setup.map.planets.position[2].x = 500.0f;
    setup.map.planets.position[3].x = 100.0f;
    setup.map.max_fleet_move_distance = 60.0f;  // Beyond requires transit through hostile Away
    setup.players.resize(3);
    for (uint32_t i = 0; i < 3; ++i) setup.players[i].faction = i;
    setup.players[0].human = true;
    setup.players[0].credits = 1500.0f;
    setup.forces = {{0, 0, 2}, {0, 0, 1}, {0, 0, 1}, {0, 0, 3}, {1, 1, 2}, {1, 1, 1}, {1, 2, 2}, {1, 2, 1}};
    objects::IdCounter ids;
    objects::ObjectStore store{objects::ModeKind::Galactic, objects::StoreKind::Primary, data.types, &ids};
    SimRng rng{0x1234u};
    GalacticSim sim{rules, store, rng};
    std::vector<std::string> diag;
    CHECK(sim.start(std::move(setup), &diag));
    sim.reveal_all_planets();
    // The siphon is visible even in fog. Only the player receiving it sees the smuggler badge.
    sim.set_siphon(0, 1, 0.25f, 100);
    sim.set_siphon(1, 0, 0.25f, 100);
    sim.set_siphon(2, 0, 0.25f, 100);
    VisibilityKey spy;
    spy.object = 4242;
    CHECK(sim.add_visibility_modifier(1, 0, spy, kVisMaximum, -1.0f));

    std::vector<ui::HudTypeInfo> types(6);
    types[4].icon_name = "transport";
    types[1].icon_name = "ship";
    types[3].icon_name = "trooper";
    ui::TextDatabase text;
    game::SessionPresentation campaign;
    campaign.holocron.sample(sim);
    campaign.holocron.sample(sim);
    CHECK(campaign.holocron.samples() == 1);
    const auto chart = campaign.holocron.chart(sim, data, text);
    CHECK(chart.economy.size() == 2 && chart.military.size() == 2 && chart.planets.size() == 2);
    campaign.end_session();
    CHECK(campaign.holocron.chart(sim, data, text).economy.empty());

    ui::HudConstants constants;
    game::GalacticHudFeed feed(data, types, text, constants);
    game::GalacticHudView view;
    view.local_player = 0;
    std::vector<game::GalacticHudPlanet> shown(4);
    for (PlanetIndex i = 0; i < shown.size(); ++i) {
        shown[i].row = i;
        shown[i].id = store.id(sim.planets()[i].object);
        shown[i].starbase_level = 1;
    }
    shown[2].fogged = true;
    ui::GalacticHudFrame frame;
    std::vector<ui::GalacticPlanetInfo> planets;
    feed.fill(&sim, shown, view, planets, frame);
    CHECK(frame.planets.size() == 4);
    const auto& home = planets[0];
    CHECK(home.name == U"Home" && home.space_max == 3 && home.ground_max == 4);
    CHECK(home.smuggled && !home.smuggler);
    CHECK(planets[1].smuggler && !planets[1].smuggled);
    CHECK(planets[2].smuggler && !planets[2].smuggled);
    CHECK(home.garrison_icon == "trooper");
    CHECK(home.stacks.size() == 2);
    CHECK(home.stacks[0].icon == "ship" && home.stacks[0].units == 2);
    CHECK(home.stacks[1].icon == "trooper");
    CHECK(!planets[1].fogged && planets[1].stacks.size() == 1);
    CHECK(planets[1].stacks.front().icon == "ship");
    CHECK(planets[2].fogged && planets[2].stacks.empty() && !planets[2].building);
    view.selected_fleet = home.stacks[0].fleet;
    feed.fill(&sim, shown, view, planets, frame);
    CHECK(planets[0].stacks[0].selected);
    CHECK(frame.slot_sources.size() == 1 && frame.slot_sources[0].fleet == view.selected_fleet &&
          frame.slot_sources[0].planet == planets[0].planet && !frame.slot_sources[0].unit);
    CHECK(frame.providers.fleet_destination);
    CHECK(frame.providers.fleet_destination({}, planets[0].planet));
    CHECK(frame.providers.fleet_destination({}, planets[1].planet));
    const auto stranded = static_cast<uint32_t>(store.id(sim.planets()[0].surface.front()));
    CHECK(frame.providers.fleet_destination({&stranded, 1}, planets[0].planet));
    CHECK(!frame.providers.fleet_destination({&stranded, 1}, planets[1].planet));
    CHECK(!frame.providers.fleet_destination({}, planets[2].planet));  // disconnected
    CHECK(!frame.providers.fleet_destination({&planets[1].stacks.front().fleet, 1}, planets[1].planet));  // foreign
    StoryGates gates;
    gates.set(1, StoryGates::kRestricted, true);
    sim.set_story_gates(gates);
    CHECK(!frame.providers.fleet_destination({}, planets[1].planet));
    sim.set_story_gates({});
    view.selected_planet = planets[0].planet;
    view.zoomed = true;
    feed.fill(&sim, shown, view, planets, frame);
    CHECK(frame.organize_open && frame.planets[0].selected && frame.structure_slots == 4);
    CHECK(frame.garrison_shown && frame.garrison_known && frame.garrison.size() == 1);
    CHECK(frame.garrison.front().icon == "trooper" && !frame.garrison.front().foreign);
    CHECK(!frame.garrison.front().selected);
    // #1598: the selection can change while the campaign is paused on this planet.
    const auto fleet_id = view.selected_fleet;
    const auto* home_fleet = game::fleet_by_id(sim, fleet_id);
    CHECK(home_fleet && home_fleet->contents.size() == 2);
    const auto second = static_cast<uint32_t>(store.id(home_fleet->contents.back()));
    view.selected_fleet = stranded;
    view.selection = {stranded, second};
    feed.fill(&sim, shown, view, planets, frame);
    CHECK(frame.garrison.front().selected);
    std::vector<ui::GalacticFleet> panes;
    frame.providers.fleets(view.selected_planet, panes);
    CHECK(panes.size() == 1 && panes.front().units.size() == 2);
    CHECK(!panes.front().units.front().selected && panes.front().units.back().selected);
    view.selection.clear();
    view.selected_fleet = fleet_id;
    feed.fill(&sim, shown, view, planets, frame);
    CHECK(!frame.garrison.front().selected);
    panes.clear();
    frame.providers.fleets(view.selected_planet, panes);
    CHECK(panes.size() == 1 && panes.front().units.size() == 2 && !panes.front().units.back().selected);
    CHECK(frame.credits == static_cast<int64_t>(sim.credits(0)) && frame.day == sim.galactic_day());
    ui::GalacticSpecialAbility row;
    CHECK(frame.providers.drag_special_ability(view.selected_fleet, view.selected_planet, row));
    CHECK(row.text_key == "TEXT_TOOLTIP_ABILITY_DESTROY_PLANET_NAME" && row.icon == "ship");
    row = {};
    CHECK(frame.providers.drag_special_ability(view.selected_fleet, view.selected_planet, row) && row.icon == "ship");
    CHECK(sim.spawn_unit(0, 0, 4));
    feed.reset();
    view.selected_planet = planets[0].planet;
    view.map_open = true;
    feed.fill(&sim, shown, view, planets, frame);
    CHECK(frame.advanced_map_open && frame.planet_map.planet == view.selected_planet);
    CHECK(!frame.planet_map.foreign && frame.planet_map.units == 1 && frame.planet_map.structure_cap == 4);
    CHECK(frame.planet_map.orbit.size() == 1);
    CHECK(frame.planet_map.orbit.front().icon == "transport");
    const auto* fleet = game::fleet_by_id(sim, view.selected_fleet);
    CHECK(fleet && fleet->slot == 0);
    const auto preview = game::fleet_preview_units(sim, 0, *fleet);
    CHECK(preview.size() == planets[0].stacks.front().units && preview.size() == 3);
    CHECK(game::fleet_preview_units(sim, 0, sim.fleets()[sim.fleet_containing(preview.back())]) == preview);
    const auto unit = static_cast<uint32_t>(store.id(preview.front()));
    view.selection = {unit};
    view.selected_fleet = unit;
    feed.fill(&sim, shown, view, planets, frame);
    CHECK(frame.slot_sources.size() == 1 && frame.slot_sources.front().unit == unit &&
          frame.slot_sources.front().fleet == static_cast<uint32_t>(store.id(sim.fleets()[sim.fleet_containing(preview.front())].object)));
    // #1614: a stranded squadron can travel with the carrier in the same map button.
    const auto fighter = sim.spawn_unit(0, 0, 5);
    CHECK(fighter);
    sim.set_galactic_stealth(fighter, true);
    feed.reset();
    feed.fill(&sim, shown, view, planets, frame);
    const auto& button = planets[0].stacks.front();
    CHECK(button.merged_fleets.size() == 2);
    const uint32_t squadron = button.merged_fleets.back();
    const uint32_t carrier = button.fleet;
    view.selection = {squadron};
    view.selected_fleet = squadron;
    feed.fill(&sim, shown, view, planets, frame);
    CHECK(!frame.providers.fleet_destination({}, planets[1].planet));
    const uint32_t drag[]{squadron, carrier};
    CHECK(frame.providers.fleet_destination(drag, planets[1].planet));
    CHECK(!frame.providers.fleet_destination({}, planets[1].planet));
    view.selection.push_back(carrier);
    feed.fill(&sim, shown, view, planets, frame);
    CHECK(frame.providers.fleet_destination({}, planets[1].planet));
    CHECK(!frame.providers.fleet_destination({}, planets[2].planet));
    // Changing the lead of a mixed-stealth group preserves the same transit options.
    const uint32_t reversed[]{carrier, squadron};
    const bool through_away = frame.providers.fleet_destination({}, planets[3].planet);
    CHECK(frame.providers.fleet_destination(reversed, planets[3].planet) == through_away);
    gates = {};
    gates.fleet_combine = false;
    sim.set_story_gates(gates);
    CHECK(!frame.providers.fleet_destination({}, planets[1].planet));
    CHECK(!frame.providers.fleet_destination(reversed, planets[1].planet));
    sim.set_story_gates({});
    view.selection.push_back(stranded);
    feed.fill(&sim, shown, view, planets, frame);
    CHECK(!frame.providers.fleet_destination({}, planets[1].planet));
    view.selection.clear();
    view.selected_fleet = 0;
    feed.fill(&sim, shown, view, planets, frame);
    CHECK(frame.slot_sources.empty() && !frame.show_fleet_slots);
    // #1600: allied fleets have separate buttons even without enemy fleet-count visibility.
    sim.set_relation(0, 1, Relation::Ally);
    CHECK(sim.spawn_unit(1, 2, 4));
    feed.reset();
    feed.fill(&sim, shown, view, planets, frame);
    CHECK(!sim.can_see_planet_info(0, 2, GalacticSim::PlanetInfo::NumFleets));
    CHECK(planets[2].stacks.size() == 2 && planets[2].stacks[0].fleet != planets[2].stacks[1].fleet);
    for (const auto& stack : planets[2].stacks) {
        const auto* ally = game::fleet_by_id(sim, stack.fleet);
        CHECK(ally && stack.units == 1 && game::fleet_preview_units(sim, 0, *ally) == ally->contents);
    }
    return 0;
}
