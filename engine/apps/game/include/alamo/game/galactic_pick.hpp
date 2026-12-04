// #926: the galactic click and drag routing (OI host, playtest "fleets can't move between planets") [port]. The order
// translator picks the nearest sphere, so a fleet orbiting inside / in front of its planet's sphere lost the left click
// to the planet, and a right click on the fleet icons around the destination hit a fleet (no order). The host hands the
// translator a per-click list instead:
//   left click   the fleets alone when the cursor's ray hits one, else every sphere;
//   right click  the revealed planets plus every fleet orbiting a revealed planet, re-labelled as that planet (GRC 1.1:
//                only planets with the raw revealed byte are move targets);
//   left drag    from an own fleet onto a revealed planet other than the one it orbits (a drop on a fleet orbiting it
//                counts): select the fleet and move it there (the original drag-to-move).
// Presentation-side input: the caller samples the input, builds the rays and submits the orders.
#pragma once
#ifdef ALAMO_GAME_HAVE_UI
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <vector>

#include "alamo/ui/input.hpp"
#include "alamo/ui/picking.hpp"

namespace alamo::game {

struct GalacticPickInput {
    std::span<const ui::PickSphere> items;  // the galactic view's pick spheres (planets and fleets)
    tactical::Ray mouse;                    // the cursor's ray this frame
    tactical::Ray drag_from;                // left drag: the press pixel's ray (read when left.drag_ended)
    tactical::Ray drag_to;                  // left drag: the release pixel's ray (read when left.drag_ended)
    ui::ButtonState left, right;
    int32_t local_player = 0;
    std::function<uint32_t(uint32_t fleet)> fleet_planet;  // the planet a fleet orbits, 0 when none. Required.
    std::function<bool(uint32_t planet)> move_target;      // the planet is a revealed move target. Required.
};

struct GalacticDragMove {
    uint32_t fleet = 0;
    uint32_t planet = 0;
};

struct GalacticPick {
    std::vector<ui::PickSphere> click_items;  // OrderContext::galactic_items for this frame (a span: keep this alive)
    std::vector<ui::PickSphere> fleets;       // the fleets alone, in `items` order (the drag preview's list too)
    std::optional<GalacticDragMove> drag_move;  // the caller submits Select{fleet} then MoveObjectToObject(fleet, planet)
};

GalacticPick galactic_pick(const GalacticPickInput& in);

}  // namespace alamo::game
#endif
