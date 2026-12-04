// #926: the galactic click and drag routing (galactic_pick.hpp).
#include "alamo/game/galactic_pick.hpp"

namespace alamo::game {

GalacticPick galactic_pick(const GalacticPickInput& in) {
    GalacticPick out;
    std::vector<ui::PickSphere> as_planets;  // the move targets: revealed planets + their orbiting fleets as the planet
    for (const ui::PickSphere& s : in.items) {
        if (s.kind == ui::PickKind::Fleet) out.fleets.push_back(s);
        if (s.kind == ui::PickKind::Planet) {
            if (in.move_target(s.id)) as_planets.push_back(s);
        } else if (const uint32_t at = in.fleet_planet(s.id); at != 0 && in.move_target(at)) {
            ui::PickSphere p = s;
            p.id = at;
            p.kind = ui::PickKind::Planet;
            for (const ui::PickSphere& q : in.items)
                if (q.kind == ui::PickKind::Planet && q.id == at) p.owner = q.owner;
            as_planets.push_back(p);
        }
    }
    if (in.right.click) out.click_items = as_planets;
    else if (in.left.click && ui::pick_spheres(out.fleets, in.mouse)) out.click_items = out.fleets;
    else out.click_items.assign(in.items.begin(), in.items.end());
    if (in.left.drag_ended) {
        const auto from = ui::pick_spheres(out.fleets, in.drag_from);
        const auto to = ui::pick_spheres(as_planets, in.drag_to);
        if (from && to && out.fleets[*from].owner == in.local_player &&
            as_planets[*to].id != in.fleet_planet(out.fleets[*from].id))
            out.drag_move = GalacticDragMove{out.fleets[*from].id, as_planets[*to].id};
    }
    return out;
}

}  // namespace alamo::game
