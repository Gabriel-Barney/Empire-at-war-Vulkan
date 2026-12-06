#pragma once
// #1291 slice 1 (RE: the #1291 issue comment): the land setup-phase drag. While the fog setup phase runs, a left press on an
// own unit with movement picks it up (0x3bd630 qualify, 0x3c1400 grab anchor [H]); the unit follows the ground point under
// the cursor by the grab offset; the release drops it with command 31 SetupPhaseMove when the point is not fogged for the
// owner (0x3bd840: 0x4c0e00 on the owner's grid [H]). Render-free: the app feeds the ground points and the fog grid.

#include <cstdint>

#include "alamo/commands/command.hpp"

namespace alamo::tactical::fog {
class FogGrid;
}

namespace alamo::game {

struct SetupDrag {
    uint32_t unit = 0;
    float grab_x = 0, grab_y = 0;              // the ground point under the cursor at the pick-up (+0xf0)
    float start_x = 0, start_y = 0, start_z = 0;  // the unit's position at the pick-up (+0xfc)
    float facing_deg = 0;                      // the unit's facing at the pick-up, kept on the drop [port]
};

struct SetupDragPoint {
    float x = 0, y = 0, z = 0;
};

// The unit's start point moved by the cursor's ground offset since the pick-up (z: the start z; the sim snaps to the ground).
SetupDragPoint setup_drag_point(const SetupDrag& d, float ground_x, float ground_y);
// 0x3bd840 [H]: valid when the owner's fog grid exists and the point is not fogged on it (FogGrid::fogged_at = 0x4c0e00).
bool setup_drag_valid(const tactical::fog::FogGrid* owner_grid, float x, float y);
// Command 31 SetupPhaseMove: object, x, y, z, angle (degrees).
commands::EventData setup_move_event(uint32_t unit, const SetupDragPoint& p, float facing_deg);
// #1281 (0x3bd840 / 0x3bded0, 0x3bf660 [H]): the invalid-drag tint. The dragged unit on an invalid spot carries the steady
// Color_Flash (light mode 1, SetupPhaseInvalidDragColor, duration 1e18); on a valid spot mode 0; the drag's end clears it.
// `tinted` = the unit tinted now (0 none), `unit` = the dragged unit (0 none). Clear `clear` then start `start` (0 = none).
struct SetupTintStep {
    uint32_t clear = 0, start = 0, tinted = 0;
};
SetupTintStep setup_drag_tint(uint32_t tinted, uint32_t unit, bool valid);
inline constexpr float kSetupTintDuration = 1.0e18f;  // 0x3bd840: the record never runs out while the drag holds
// The yaw in degrees of a facing vector (atan2(y, x)); 0 for a zero vector.
float facing_degrees(float fx, float fy);

}  // namespace alamo::game
