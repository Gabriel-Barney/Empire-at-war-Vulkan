#pragma once
#include <atomic>

#include "alamo/ui/input.hpp"
#include "debug_draw.hpp"
#include "unit_inspector.hpp"

namespace alamo::game {

// Written by the display, sampled by the owner between ticks. Neither side waits for the other.
static_assert(std::atomic<DebugLayers>::is_always_lock_free);
struct BattleDebugRequest {
    std::atomic<DebugLayers> layers{};
    std::atomic<objects::ObjectId> inspect_id{0};
};

struct BattleDebugFrame {
    DebugDraw drawing;
    InspectorPanel inspector;

    size_t retained_bytes() const {
        size_t n = sizeof(*this) + drawing.lines.capacity() * sizeof(ui::HudWaypointLine) +
                   drawing.circles.capacity() * sizeof(DebugDraw::Circle) + drawing.labels.capacity() * sizeof(DebugDraw::Label) +
                   drawing.cells.capacity() * sizeof(DebugDraw::FogCell) + inspector.rows.capacity() * sizeof(std::string);
        for (const auto& line : drawing.lines) n += line.points.capacity() * sizeof(ui::Vec3);
        for (const auto& label : drawing.labels) n += label.text.capacity();
        for (const auto& row : inspector.rows) n += row.capacity();
        return n;
    }
};

// The router owns HUD presses and cancels both halves of an orbit chord before we see the world release.
inline bool take_inspector_click(ui::InputFrame& world) {
    constexpr auto left = ui::button_bit(ui::Button::Left);
    const bool released = (world.buttons_released & left) != 0;
    world.buttons_pressed &= ~left;
    world.buttons_down &= ~left;
    world.buttons_released &= ~left;
    return released;
}

}  // namespace alamo::game
