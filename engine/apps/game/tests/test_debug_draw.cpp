#include <cmath>

#include "../app/debug_draw.hpp"
#include "alamo/test/stub_battle_view.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"
#include "alamo/ui/hud_font.hpp"

using namespace alamo;
using test::g_fail;

static void test_targets_and_ranges() {
    test::StubBattleView battle;
    auto& ship = battle.units[3];
    ship.combat = true;
    ship.position = {10, 20, 30};
    ship.target = 7;
    auto& victim = battle.units[7];
    victim.combat = true;
    victim.position = {120, 30, 50};

    CHECK(game::build_debug_draw(battle, 0, {}).lines.empty());
    const auto targets = game::build_debug_draw(battle, 0, {.targets = true});
    CHECK(targets.lines.size() == 1);
    if (!targets.lines.empty()) {
        const auto& path = targets.lines.front().points;
        CHECK(path.size() == 2 && path.front().x == 10 && path.back().x == 120 && path.back().z == 50);
    }
    ship.desc_index = 1;
    battle.combat_tables.units.resize(2);
    auto& type = battle.combat_tables.units[1];
    type.max_attack_distance = 150;
    type.weapon_projectile = 0;
    type.hardpoints = {0};
    battle.combat_tables.hardpoints.emplace_back().fire_range = 250;
    auto& turret = ship.hardpoints.emplace_back();
    turret.kind = tactical::combat::HardpointKind::WeaponLaser;
    turret.target = 7;
    turret.placed = true;
    turret.world = {15, 20, 40};
    CHECK(game::build_debug_draw(battle, 0, {.targets = true}).lines.size() == 2);
    const auto ranges = game::build_debug_draw(battle, 0, {.ranges = true});
    CHECK(ranges.lines.empty() && ranges.circles.size() == 2);
    if (ranges.circles.size() == 2) {
        CHECK(ranges.circles[0].center.x == 10 && ranges.circles[0].radius == 150);
        CHECK(ranges.circles[1].center.x == 15 && ranges.circles[1].radius == 250);
    }
    turret.destroyed = true;
    victim.flags = tactical::combat::kUnitDead;
    const auto dead = game::build_debug_draw(battle, 0, {.targets = true, .ranges = true});
    CHECK(dead.lines.empty() && dead.circles.size() == 1);
}

static void test_movement(bool space) {
    test::StubBattleView battle;
    battle.space = space;
    auto& unit = battle.units[20];
    unit.movable = true;
    unit.movement.pos = {10, 0};
    unit.movement.z = 12;
    unit.movement.has_goal = true;
    unit.movement.goal = {100, 50};
    if (space) {
        unit.space_path = {{{0, 0}}, {{70, 0}}, {{100, 50}}};
        unit.movement.cohesion_group = 3;
    } else {
        unit.land_path = {{0, 0}, {70, 0}, {100, 50}};
        unit.movement.form_id = 3;
    }
    const auto route = game::build_debug_draw(battle, 0, {.paths = true});
    CHECK(route.lines.size() == 1 && route.circles.empty() && route.labels.empty());
    if (!route.lines.empty()) {
        const auto& p = route.lines.front().points;
        CHECK(p.size() >= 3 && p.front().x == 10 && p.back().x == 100 && p.back().y == 50);
        CHECK(!p.empty() && p.back().z == (space ? 12 : 1));
    }
    auto& wing = battle.units[21];
    wing = unit;
    wing.movement.goal.y = 80;
    const auto slots = game::build_debug_draw(battle, 0, {.slots = true});
    CHECK(slots.circles.size() == 2 && slots.labels.size() == 2 && slots.lines.empty());
    if (slots.circles.size() == 2) {
        CHECK(slots.circles[0].center.y == 50);
        CHECK(slots.circles[1].center.y == 80);
    }
    unit.movement.arrived = true;
    wing.movement.has_goal = false;
    const auto stopped = game::build_debug_draw(battle, 0, {.paths = true, .slots = true});
    CHECK(stopped.lines.empty() && stopped.circles.empty() && stopped.labels.empty());
}

static void test_land_team_slots() {
    test::StubBattleView battle;
    auto& squad = battle.units[10];
    squad.movable = true;
    squad.movement.has_goal = true;
    squad.movement.goal = {100, 200};
    squad.movement.yaw = 90;
    for (const int id : {11, 12}) {
        auto& member = battle.units[id];
        member.movable = true;
        member.container = 10;
        member.movement.has_goal = true;
        member.movement.goal = squad.movement.goal;
        member.team_slot = tactical::movement::V2{5, id == 11 ? 20.0f : -20.0f};
    }
    battle.units[11].movement.jiggle = {2, 1};
    const auto draw = game::build_debug_draw(battle, 0, {.paths = true, .slots = true});
    CHECK(draw.circles.size() == 3 && draw.labels.size() == 3 && draw.lines.size() == 3);
    if (draw.circles.size() != 3 || draw.labels.size() != 3 || draw.lines.size() != 3) return;
    // Facing +Y puts the squad's left along -X. Both members share the squad's order.
    const auto check = [&](size_t i, const char* label, float x, float y) {
        CHECK(draw.labels[i].text == label);
        CHECK(!draw.lines[i].points.empty());
        if (draw.lines[i].points.empty()) return;
        for (auto p : {draw.circles[i].center, draw.labels[i].at, draw.lines[i].points.back()})
            CHECK(std::fabs(p.x - x) < 0.001f && std::fabs(p.y - y) < 0.001f);
    };
    check(0, "10", 100, 200);
    check(1, "11", 79, 207);
    check(2, "12", 120, 205);
}

static void test_fog() {
    test::StubBattleView battle;
    tactical::fog::FogGrid grid;
    grid.init({-20, -10, 20, 10}, 20, 20, 1);
    grid.count_cell(0, 0);
    battle.player(1).fog_grid = &grid;
    CHECK(game::build_debug_draw(battle, 0, {.fog = true}).cells.empty());
    const auto fog = game::build_debug_draw(battle, 1, {.fog = true});
    grid.reset(false);
    CHECK(fog.cells.size() == 2);
    if (fog.cells.size() == 2) {
        CHECK(fog.cells[0].center.x == -10 && fog.cells[1].center.x == 10);
        CHECK(fog.cells[0].state != 0 && fog.cells[1].state == 0);
    }

    ui::HudDrawList hud;
    auto rasterizer = ui::make_box_rasterizer();
    ui::FontCache fonts(*rasterizer);
    ui::CameraParams camera;
    camera.eye = {0, 0, 100};
    game::draw_debug(fog, camera, hud, ui::HudCanvas::make(800, 600), fonts);
    const auto cells = hud.items(0, ui::HudList::Alpha);
    CHECK(cells.size() == 2 && ui::pack_rgba(cells[0].color) != ui::pack_rgba(cells[1].color));
    hud.clear();
    camera.eye.x = camera.target.x = 1000;
    game::draw_debug(fog, camera, hud, ui::HudCanvas::make(800, 600), fonts);
    CHECK(hud.total() == 0);
}

ALAMO_TEST_MAIN("alamo_game_debug_draw_tests") {
    test_targets_and_ranges();
    test_movement(false);
    test_movement(true);
    test_land_team_slots();
    test_fog();
    return test::report("alamo_game_debug_draw_tests");
}
