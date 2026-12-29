#include "debug_draw.hpp"

#include <cmath>

#include "alamo/sim/battle_read_view.hpp"
#include "alamo/terrain/ted.hpp"
#include "alamo/ui/hud_font.hpp"

namespace alamo::game {
namespace {

void target_line(DebugDraw& out, const sim::BattleReadView& battle, ui::Vec3 from, objects::ObjectId target) {
    if (!battle.has_combat_unit(target) || (battle.combat_flags(target) & tactical::combat::kUnitDead)) return;
    auto& line = out.lines.emplace_back();
    line.points = {from, battle.combat_position(target)};
    line.color = {255, 70, 90, 220};
    line.width_px = 2;
    line.end_px = 6;
}

// Nominal weapon distances from the type tables. The live attack_range query refreshes a sim cache.
void weapon_range(DebugDraw& out, ui::Vec3 from, float min_radius, float max_radius) {
    if (max_radius > 0) out.circles.push_back({from, max_radius, {255, 203, 67, 170}});
    if (min_radius > 0) out.circles.push_back({from, min_radius, {255, 130, 45, 170}});
}

void combat_shapes(DebugDraw& out, const sim::BattleReadView& battle, DebugLayers layers) {
    const auto& data = battle.combat_data();
    const size_t count = battle.combat_unit_count();
    for (size_t i = 0; i < count; ++i) {
        const auto id = battle.combat_unit_at(i);
        if (battle.combat_flags(id) & tactical::combat::kUnitDead) continue;
        const auto origin = battle.combat_position(id);
        if (layers.targets) target_line(out, battle, origin, battle.current_target(id));
        const auto index = battle.combat_desc_index(id);
        const auto* type = index < data.units.size() ? &data.units[index] : nullptr;
        if (layers.ranges && type && (type->weapon_projectile >= 0 || !type->weapon_projectiles.empty()))
            weapon_range(out, origin, type->min_attack_distance, type->max_attack_distance);
        for (uint32_t hp = 0; hp < battle.hardpoint_count(id); ++hp) {
            if (!tactical::combat::is_weapon(battle.hardpoint_kind(id, hp)) ||
                battle.hardpoint_destroyed(id, hp) || battle.hardpoint_disabled(id, hp)) continue;
            ui::Vec3 point = origin;
            battle.hardpoint_world(id, static_cast<int32_t>(hp), point);
            if (layers.targets) target_line(out, battle, point, battle.hardpoint_target(id, hp));
            if (!layers.ranges || !type || hp >= type->hardpoints.size()) continue;
            const auto k = type->hardpoints[hp];
            if (k >= data.hardpoints.size()) continue;
            const auto& weapon = data.hardpoints[k];
            weapon_range(out, point, weapon.fire_min_range, weapon.fire_range);
        }
    }
}

void movement_shapes(DebugDraw& out, const sim::BattleReadView& battle, DebugLayers layers) {
    for (const auto id : battle.movement_unit_ids()) {
        const auto mv = battle.movement_view(id);
        if (!mv.has_goal || mv.arrived) continue;
        const auto at = [&](tactical::movement::V2 p) {
            const float z = battle.is_space() ? mv.z : battle.map().terrain.sample_height(p.x, p.y) + 1;
            return ui::Vec3{p.x, p.y, z};
        };
        auto destination = mv.goal;
        objects::ObjectId container;
        tactical::movement::V2 slot;
        if (!battle.is_space() && battle.team_slot(id, container, slot)) {
            // Steering members share the container's goal. Project their current layout onto it.
            const auto forward = tactical::movement::dir_from_deg(battle.movement_view(container).yaw);
            const auto offset = slot + mv.jiggle;
            destination = destination + forward * offset.x + perp_left(forward) * offset.y;
        }
        const auto goal = at(destination);
        if (layers.slots) {
            constexpr ui::Rgba8 color{145, 255, 95, 255};
            out.circles.push_back({goal, battle.is_space() ? 25.0f : 6.0f, color});
            out.labels.push_back({goal, std::to_string(id), color});
        }
        if (!layers.paths) continue;
        std::vector<ui::Vec3> path;
        for (const auto p : battle.land_path(id)) path.push_back(at(p));
        if (path.empty())
            for (const auto p : tactical::movement::sample_space_path(battle.space_path(id), 40.0f))
                path.push_back(at(p));
        auto& line = out.lines.emplace_back();
        line.points = ui::remaining_route({mv.pos.x, mv.pos.y, mv.z}, path, goal);
        line.color = {70, 225, 255, 230};
        line.width_px = 2;
        line.end_px = 5;
    }
}

void fog_cells(DebugDraw& out, const sim::BattleReadView& battle, int32_t player) {
    const auto* grid = battle.fog_grid(player);
    if (!grid) return;
    out.cell_width = grid->cell_w();
    out.cell_height = grid->cell_h();
    out.cells.reserve(grid->cells());
    for (uint32_t i = 0; i < grid->cells(); ++i) {
        ui::Vec3 p{};
        grid->cell_centre(i, p.x, p.y);
        if (!battle.is_space()) p.z = battle.map().terrain.sample_height(p.x, p.y);
        out.cells.push_back({p, grid->state_at(i)});
    }
}

}  // namespace

DebugDraw build_debug_draw(const sim::BattleReadView& battle, int32_t local_player, DebugLayers layers) {
    DebugDraw out;
    if (layers.targets || layers.ranges) combat_shapes(out, battle, layers);
    if (layers.paths || layers.slots) movement_shapes(out, battle, layers);
    if (layers.fog) fog_cells(out, battle, local_player);
    return out;
}

void draw_debug(const DebugDraw& draw, const ui::CameraParams& camera, ui::HudDrawList& dl,
                const ui::HudCanvas& canvas, ui::FontCache& fonts) {
    const auto view = ui::make_view(camera, canvas.screen_width, canvas.screen_height);
    const auto frustum = ui::view_frustum(view);
    const ui::Vec3 right{draw.cell_width * 0.45f, 0, 0}, up{0, draw.cell_height * 0.45f, 0};
    for (const auto& [p, state] : draw.cells) {
        if (!tactical::overlaps(frustum, {p - right - up, p + right + up})) continue;
        const auto project = [&](ui::Vec3 point, ui::Vec2f& corner) {
            float x, y;
            if (!ui::project(view, point, x, y)) return false;
            corner = canvas.pixel_to_canvas(x, y);
            return true;
        };
        ui::HudQuad q;
        q.has_corners = true;
        if (!project(p - right + up, q.corners[0]) || !project(p + right + up, q.corners[1]) ||
            !project(p + right - up, q.corners[2]) || !project(p - right - up, q.corners[3])) continue;
        if (state == tactical::fog::kStateFogged) q.color = {145, 105, 245, 90};
        else if (state >= tactical::fog::kStateFirstReveal) q.color = {50, 225, 245, 65};
        else q.color = {255, 195, 50, 85};
        dl.add(0, ui::HudList::Alpha, q);
    }
    ui::HudWaypointLine ring;
    ring.width_px = 1.5f;
    for (const auto& circle : draw.circles) {
        const ui::Vec3 half{circle.radius, circle.radius, 0};
        if (!tactical::overlaps(frustum, {circle.center - half, circle.center + half})) continue;
        ring.points.clear();
        ring.color = circle.color;
        constexpr int sides = 48;
        for (int i = 0; i < sides; ++i) {
            const float angle = static_cast<float>(i) * (2 * ui::kPi / sides);
            ring.points.push_back(circle.center + ui::Vec3{std::cos(angle), std::sin(angle), 0} * circle.radius);
        }
        ring.points.push_back(ring.points.front());
        ui::add_waypoint_lines(dl, canvas, view, {&ring, 1});
    }
    ui::add_waypoint_lines(dl, canvas, view, draw.lines);
    if (draw.labels.empty()) return;
    ui::HudTextStyle style;
    style.font = fonts.font("Consolas", 8, canvas.font_height());
    if (style.font < 0) return;
    style.outline = true;
    style.align = ui::TextAlign::Center;
    for (const auto& label : draw.labels) {
        float x, y;
        if (!ui::project(view, label.at, x, y)) continue;
        style.color = label.color;
        ui::add_text(dl, 0, ui::HudList::Text, fonts, canvas, ui::utf8_to_utf32(label.text), canvas.pixel_to_canvas(x, y), style);
    }
}

}  // namespace alamo::game
