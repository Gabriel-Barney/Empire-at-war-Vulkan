#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "alamo/galactic/conflict_types.hpp"

namespace alamo::sim {

// The tactical verdict before a possible galactic auto-resolve. Neither saved nor hashed.
struct TacticalConclusion {
    uint32_t frames;
    std::optional<std::string> winner;  // faction name, absent when no player won
    uint8_t victory;
    bool starbase_lost;

    std::string victory_name() const {
        switch (victory) {
            case galactic::kVictoryAllDestroyed: return "all-destroyed";
            case galactic::kVictoryAllRetreated: return "all-retreated";
            case galactic::kVictoryStarbaseDestroyed: return "starbase-destroyed";
            default: return std::to_string(victory);
        }
    }
};

}  // namespace alamo::sim
