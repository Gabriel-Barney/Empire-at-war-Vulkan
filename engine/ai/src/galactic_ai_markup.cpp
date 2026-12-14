#include "galactic_ai_impl.hpp"

namespace alamo::ai {

namespace {
// Apply_Markup target ids handed to the Lua side: (player + 1) << 20 | planet (planet-only ids come from
// AITargetLocationWrapper arguments).
constexpr int32_t kMarkupPlayerShift = 20;
constexpr int32_t kMarkupPlanetMask = (1 << kMarkupPlayerShift) - 1;
}  // namespace

// ================================================================ Apply_Markup host

int32_t GalacticAiWorld::Impl::markup_target_of_object(int32_t player, ObjectHandle object) {
    const PlanetIndex p = sim.planet_of(object);  // planets: the planet's AI target (data +0x354)
    if (p == kInvalidPlanet || player < 0) return -1;  // other objects: by name in 0x140b310a8 [port: none in galactic]
    return ((player + 1) << kMarkupPlayerShift) | static_cast<int32_t>(p);
}

int32_t GalacticAiWorld::Impl::markup_target_of_player(int32_t, int32_t) {
    return -1;  // galactic target lists hold planets only [port]
}

void GalacticAiWorld::Impl::add_markup(int32_t target, double delta) {
    if (target < 0) return;
    int32_t player = (target >> kMarkupPlayerShift) - 1;
    const int32_t planet = target & kMarkupPlanetMask;
    if (player < 0) player = script_player(current_plan);  // an AITarget argument: the calling plan's registry
    if (player < 0 || !valid_planet(static_cast<PlanetIndex>(planet))) return;
    markup[{player, planet}] += delta;
}

}  // namespace alamo::ai
