// alamo_render_galactic - galactic view options of a running sim (route viewpoint, sides, neutral and friendly
// players). The game and the render tool both use these; the tool-and-test GalacticSession is in
// alamo_render_stand_ins (galactic_session.hpp).
#pragma once
#include <cstdint>
#include <string_view>
#include <vector>

#include "alamo/render/galactic/galactic_view.hpp"

namespace alamo::galactic {
class GalacticSim;
}

namespace alamo::render {

// Viewpoint (route colours) and neutral-player flags of a running sim: the first human player (else 0). Route sides
// (FIXPASS_GALACTIC 3.1) by faction NAME: GameConstants Good_Side_Name (GalacticRules constants) -> kRouteSideGood,
// `evil_side_name` (default "": GameConstants Evil_Side_Name from the GalacticRules constants; no built-in
// name) -> kRouteSideEvil, any other non-neutral faction -> kRouteSideOther (Corrupt).
GalacticViewOptions galactic_view_options(const galactic::GalacticSim& sim, std::string_view evil_side_name = {});
// Per player id: 1 when the player is not hostile to `viewpoint` (relation != Enemy, 0x2823e0 [H]; the route Ally rule).
std::vector<uint8_t> route_friendly_players(const galactic::GalacticSim& sim, int32_t viewpoint);

}  // namespace alamo::render
