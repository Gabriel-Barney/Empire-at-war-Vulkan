#include "../app/battle_debug.hpp"
#include "alamo/ui/hud_input.hpp"

#include <algorithm>

#include "alamo/game/world_pick.hpp"
#include "alamo/render/sim_snapshot.hpp"
#include "alamo/tactical/abilities/ability_types.hpp"
#include "alamo/test/stub_battle_view.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"

using namespace alamo;

static bool shows(const game::InspectorPanel& panel, std::string_view text) {
    return std::any_of(panel.rows.begin(), panel.rows.end(), [&](const auto& row) { return row.find(text) != std::string::npos; });
}

static void inspector_clicks() {
    ui::RouteHooks hooks;
    hooks.chord_orbit_enabled = true;
    constexpr auto left = ui::button_bit(ui::Button::Left), right = ui::button_bit(ui::Button::Right);
    for (auto first : {left, right}) {
        ui::InputRouter router;
        ui::RoutedInput routed;
        ui::InputState world;
        auto send = [&](uint8_t down) {
            ui::InputFrame raw;
            raw.buttons_down = down;
            router.route(raw, hooks, routed);
            const bool inspect = game::take_inspector_click(routed.world);
            world.update(routed.world);
            CHECK(!world.button(ui::Button::Left).click && !world.button(ui::Button::Right).click);
            return inspect;
        };
        CHECK(!send(first));
        CHECK(!send(left | right));
        CHECK(world.frame().chord_orbit_active);
        CHECK(!send(first));
        CHECK(!send(0));
        CHECK(!send(left));
        CHECK(send(0));
    }
}

ALAMO_TEST_MAIN("alamo_game_unit_inspector_tests") {
    inspector_clicks();
    game::BattleDebugFrame frame;
    const size_t empty = frame.retained_bytes();
    frame.drawing.cells.resize(100);
    CHECK(frame.retained_bytes() >= empty + 100 * sizeof(game::DebugDraw::FogCell));
    test::StubBattleView view;
    view.space = true;
    render::SimSnapshot snap;
    render::SnapshotTypeTable types;
    snap.objects.push_back({.id = 11, .type = 5, .owner = 2});
    auto& ship = view.unit(11);
    ship.combat = true;
    ship.health = 45;
    ship.max_health = 90;
    ship.target = 20;
    ship.movable = true;
    ship.movement.has_goal = true;
    ship.movement.goal = {100, 220};
    ship.queued.push_back({.kind = sim::BattleReadView::QueuedOrder::Kind::Attack, .target = 21});
    ship.abilities.insert(tactical::abilities::kPowerToWeapons);
    const auto inspect = [&] { return game::capture_inspector(view, snap, types, 11, {.ai = "plan Guard goal Defend", .script = "Carrier (yielded)"}); };
    const auto panel = inspect();
    CHECK(panel.id == 11);
    CHECK(shows(panel, "Space") && shows(panel, "player 2"));
    CHECK(shows(panel, "45 / 90"));
    CHECK(shows(panel, "Move to 100, 220"));
    CHECK(shows(panel, "Target  #20 (auto)"));
    CHECK(!shows(panel, "Order  Attack"));
    CHECK(shows(panel, "Attack #21"));
    CHECK(shows(panel, "POWER_TO_WEAPONS"));
    CHECK(shows(panel, "ready"));
    CHECK(shows(panel, "plan Guard goal Defend") && shows(panel, "Carrier (yielded)"));

    ship.orders.attack_target = 20;
    ship.orders.hardpoint = 2;
    const auto attack = inspect();
    CHECK(shows(attack, "Order  Attack #20 hardpoint 2"));
    CHECK(!shows(attack, "(auto)"));
    ship.orders = {};
    view.unit(11).container = 12;
    view.unit(11).queued.clear();
    view.unit(12).members = {11, 13};
    view.unit(12).orders.pending_ability = tactical::abilities::kTractorBeam;
    view.unit(12).orders.ability_target = 30;
    CHECK(shows(inspect(), "Pending  TRACTOR_BEAM on #30"));
    view.unit(12).queued.push_back({.kind = sim::BattleReadView::QueuedOrder::Kind::Move, .x = 2, .y = 3});
    snap.objects.push_back({.id = 12, .type = 6, .owner = 2});
    CHECK(shows(inspect(), "Team #12") && shows(inspect(), "2 members"));
    CHECK(shows(inspect(), "Move to 2, 3"));

    // Squad containers can be alive in the pick view with no model in the render snapshot.
    snap.objects.pop_back();
    game::PublishedPickView picks;
    auto& container = picks.objects.emplace_back();
    container.id = 12;
    container.type = 6;
    container.owner = 2;
    container.alive = true;
    const auto squad = [&] { return game::capture_inspector(view, snap, types, 12, {.picks = &picks}); };
    CHECK(shows(squad(), "Team #12") && shows(squad(), "player 2"));
    CHECK(shows(squad(), "Move to 2, 3"));
    container.alive = false;
    CHECK(shows(squad(), "gone"));

    view.space = false;
    snap.objects.push_back({.id = 19, .type = 7, .owner = 0, .health = 300});
    const auto structure = game::capture_inspector(view, snap, types, 19);
    CHECK(shows(structure, "Land") && shows(structure, "player 0"));
    CHECK(shows(structure, "300") && !shows(structure, "Move"));

    snap.objects.front().flags = render::kSnapDying;
    CHECK(shows(inspect(), "gone"));
    snap.objects.clear();
    CHECK(shows(inspect(), "gone"));
    CHECK(shows(panel, "45 / 90"));  // A retained publication still owns its text.
    return test::g_fail ? 1 : 0;
}
