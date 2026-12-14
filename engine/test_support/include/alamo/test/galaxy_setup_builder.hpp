#pragma once

#include <alamo/galactic/campaign.hpp>

#include <initializer_list>
#include <string_view>

namespace alamo::test {

// Insert in fixture order: planet and route indices participate in checkpoint hashes.
// Each test supplies its own players, planet types and starting forces.
class GalaxySetupBuilder {
public:
    GalaxySetupBuilder(galactic::GalacticSetup& setup, std::string_view campaign) : setup_(setup) {
        setup_.map.campaign_name = campaign;
    }

    void planet(std::string_view name, Vec3 position, uint32_t flags = kPlanetHasPlanetBehavior) {
        const PlanetIndex i = setup_.map.planets.add(name);
        setup_.map.planets.position[i] = position;
        setup_.map.planets.flags[i] = flags;
    }

    void route(std::string_view name, PlanetIndex a, PlanetIndex b, float speed = 5.0f, float gain = 0.0f) {
        const uint32_t i = setup_.map.routes.add(name);
        setup_.map.routes.point_a[i] = a;
        setup_.map.routes.point_b[i] = b;
        setup_.map.routes.hs_speed_factor[i] = speed;
        setup_.map.routes.credit_gain_factor[i] = gain;
    }

    void forces(int32_t player, PlanetIndex planet, std::initializer_list<uint32_t> types) {
        for (const uint32_t type : types) setup_.forces.push_back({player, planet, type});
    }

private:
    galactic::GalacticSetup& setup_;
};

// Place units at a planet in an already running campaign. A missing unit has no command id.
class PlanetForces {
public:
    PlanetForces(galactic::GalacticSim& sim, PlanetIndex planet) : sim_(sim), planet_(planet) {}

    uint32_t spawn(int32_t player, std::string_view type) {
        const auto h = sim_.spawn_unit(player, planet_, sim_.rules().find_type(type));
        return sim_.store().exists(h) ? static_cast<uint32_t>(sim_.store().id(h)) : 0u;
    }

private:
    galactic::GalacticSim& sim_;
    PlanetIndex planet_;
};

}  // namespace alamo::test
