#pragma once

#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "alamo/tactical/combat/combat_system.hpp"
#include "alamo/tactical/combat/hero_clash.hpp"

namespace alamo::sim {

struct BattleHeroClash {
    std::vector<tactical::combat::DamageRequest> hits;
    tactical::combat::HeroClashManager manager;
    std::shared_ptr<const tactical::combat::HeroClashData> data;

    void set_data(std::shared_ptr<const tactical::combat::HeroClashData> entries,
                  std::vector<std::pair<int32_t, int32_t>> types) {
        data = std::move(entries);
        manager.set_data(data.get(), std::move(types));
    }

    bool update(uint32_t frame, tactical::combat::HeroClashHost& host, SimRng& rng) {
        manager.update(frame, host, rng);
        (void)manager.take_ended();  // [port] end events are diagnostics (win speech is audio only)
        return manager.take_changed();
    }
};

}  // namespace alamo::sim
