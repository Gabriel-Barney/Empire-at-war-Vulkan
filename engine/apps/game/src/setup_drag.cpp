#include "alamo/game/setup_drag.hpp"

#include <algorithm>
#include <cmath>

#include "alamo/tactical/fog/fog_grid.hpp"

namespace alamo::game {

SetupDragPoint setup_drag_point(const SetupDrag& d, float ground_x, float ground_y) {
    return {d.start_x + (ground_x - d.grab_x), d.start_y + (ground_y - d.grab_y), d.start_z};
}

bool setup_drag_valid(const tactical::fog::FogGrid* owner_grid, float x, float y) {
    return owner_grid && owner_grid->valid() && !owner_grid->fogged_at(x, y);
}

bool setup_drag_valid_cells(bool valid, uint32_t width, uint32_t height, float x0, float y0, float x1, float y1,
                            float cell_w, float cell_h, std::span<const uint8_t> state, float x, float y) {
    if (!valid || width == 0 || height == 0 || !(cell_w > 0.0f) || !(cell_h > 0.0f) || !(x1 > x0) || !(y1 > y0))
        return false;
    const uint64_t cells = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
    if (state.size() != cells || !std::isfinite(x) || !std::isfinite(y)) return false;
    if (x < x0 || x > x1 || y < y0 || y > y1) return false;
    constexpr float kInset = 0.001f;
    const float cx = std::clamp(x, x0 + kInset, x1 - kInset);
    const float cy = std::clamp(y, y0 + kInset, y1 - kInset);
    const auto col = static_cast<int64_t>(static_cast<int32_t>((cx - x0) / cell_w));
    const auto row = static_cast<int64_t>(static_cast<int32_t>((y1 - cy) / cell_h));
    const int64_t idx = std::clamp<int64_t>(row * static_cast<int64_t>(width) + col, 0, static_cast<int64_t>(cells) - 1);
    return state[static_cast<size_t>(idx)] != 0;
}

commands::EventData setup_move_event(uint32_t unit, const SetupDragPoint& p, float facing_deg) {
    commands::EventData ev(commands::EventType::SetupPhaseMove);
    ev.set("object", unit).set_f("x", p.x).set_f("y", p.y).set_f("z", p.z).set_f("angle", facing_deg);
    return ev;
}

SetupTintStep setup_drag_tint(uint32_t tinted, uint32_t unit, bool valid) {
    SetupTintStep s;
    const uint32_t want = unit != 0 && !valid ? unit : 0;
    s.tinted = want;
    if (want == tinted) return s;
    s.clear = tinted;
    s.start = want;
    return s;
}

float facing_degrees(float fx, float fy) {
    if (fx == 0.0f && fy == 0.0f) return 0.0f;
    return std::atan2(fy, fx) * (180.0f / 3.14159265358979f);
}

}  // namespace alamo::game
