#pragma once

#include <cstdint>
#include <memory>

#include "alamo/tactical/combat/weather.hpp"

namespace alamo::sim {

struct BattleWeather {
    tactical::combat::WeatherSystem system;
    std::shared_ptr<const tactical::combat::WeatherData> data;
    bool started = false;
    uint32_t bound = 0;  // the environment index the weather was (re)initialised for (not saved)
    uint32_t index = 0;       // the active environment (not saved; see environment_index)
    uint32_t saved = 0xFFFFFFFFu;  // the index Set_Cinematic_Environment(true) replaced (RtsScene +0xa4)

    const tactical::combat::WeatherSystem& current() const { return system; }
    uint32_t environment() const { return index; }
    void set_environment(uint32_t next) { index = next; }
    bool needs_start() const { return !started || bound != index; }

    // Bind even when the new environment has no scenario. Only a subsequent change can restart it.
    bool begin_scenario() {
        const bool restart = started;
        started = true;
        bound = index;
        return restart;
    }
};

}  // namespace alamo::sim
