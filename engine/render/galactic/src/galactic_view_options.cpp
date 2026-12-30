#include "alamo/render/galactic/galactic_view_options.hpp"

#include <string>

#include "alamo/core/ascii.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/galactic_rules.hpp"

namespace alamo::render {

namespace {
// Faction name vs Good_Side_Name / Evil_Side_Name: case-insensitive, surrounding blanks ignored.
bool same_name(std::string_view a, std::string_view b) { return ascii_iequals(ascii_trim(a), ascii_trim(b)); }
}  // namespace

std::vector<uint8_t> route_friendly_players(const galactic::GalacticSim& sim, int32_t viewpoint) {
    std::vector<uint8_t> out(sim.players().size(), 0);
    for (size_t p = 0; p < out.size(); ++p)
        out[p] = sim.relation(viewpoint, static_cast<int32_t>(p)) != galactic::Relation::Enemy ? 1 : 0;
    return out;
}

GalacticViewOptions galactic_view_options(const galactic::GalacticSim& sim, std::string_view evil_side_name) {
    GalacticViewOptions o;
    o.viewpoint = 0;
    for (size_t p = 0; p < sim.players().size(); ++p)
        if (sim.players()[p].human) {
            o.viewpoint = static_cast<int32_t>(p);
            break;
        }
    const galactic::GalacticRules& rules = sim.rules();
    if (evil_side_name.empty()) evil_side_name = rules.constants.evil_side_name;
    for (const galactic::PlayerState& p : sim.players()) {
        const bool known = p.faction < rules.factions.size();
        o.neutral.push_back((known && rules.factions[p.faction].is_neutral) ? 1 : 0);
        // Route slot by faction (FIXPASS_GALACTIC 3.1): Good_Side_Name -> Good, Evil_Side_Name -> Evil, other -> Corrupt.
        uint8_t side = kRouteSideNone;
        if (known && !rules.factions[p.faction].is_neutral) {
            const std::string& fn = rules.factions[p.faction].name;
            side = same_name(fn, rules.constants.good_side_name) ? kRouteSideGood
                   : same_name(fn, evil_side_name)               ? kRouteSideEvil
                                                                 : kRouteSideOther;
        }
        o.side.push_back(side);
    }
    o.friendly = route_friendly_players(sim, o.viewpoint);
    return o;
}

}  // namespace alamo::render
