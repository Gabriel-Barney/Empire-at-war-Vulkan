#include "alamo/game/setup_drag.hpp"

#include <cmath>

#include "alamo/tactical/fog/fog_grid.hpp"

namespace alamo::game {

SetupDragPoint setup_drag_point(const SetupDrag& d, float ground_x, float ground_y) {
    return {d.start_x + (ground_x - d.grab_x), d.start_y + (ground_y - d.grab_y), d.start_z};
}

bool setup_drag_valid(const tactical::fog::FogGrid* owner_grid, float x, float y) {
    return owner_grid && owner_grid->valid() && !owner_grid->fogged_at(x, y);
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
