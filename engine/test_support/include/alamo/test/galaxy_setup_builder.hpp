#pragma once

#include <alamo/galactic/campaign.hpp>

#include <string_view>

namespace alamo::test {

// Insert in fixture order: planet and route indices participate in checkpoint hashes.
// Each test supplies its own players, planet types and starting forces.
class GalaxySetupBuilder {
public:
    GalaxySetupBuilder(galactic::GalacticSetup& setup, std::string_view campaign) : map_(setup.map) {
        map_.campaign_name = campaign;
    }

    void planet(std::string_view name, Vec3 position, uint32_t flags = kPlanetHasPlanetBehavior) {
        const PlanetIndex i = map_.planets.add(name);
        map_.planets.position[i] = position;
        map_.planets.flags[i] = flags;
    }

    void route(std::string_view name, PlanetIndex a, PlanetIndex b, float speed = 5.0f, float gain = 0.0f) {
        const uint32_t i = map_.routes.add(name);
        map_.routes.point_a[i] = a;
        map_.routes.point_b[i] = b;
        map_.routes.hs_speed_factor[i] = speed;
        map_.routes.credit_gain_factor[i] = gain;
    }

private:
    GalaxyMap& map_;
};

}  // namespace alamo::test
