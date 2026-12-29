#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

#include "alamo/sim/tactical_conclusion.hpp"

namespace alamo_headless {

struct SkirmishVerdict {
    std::optional<alamo::sim::TacticalConclusion> battle;
    size_t lua_errors = 0, retail_lua_errors = 0;
    unsigned long prebuilt = 0, pads = 0, shots = 0;
    uint64_t orders = 0;
    double start_off[2] = {-1.0, -1.0};

    bool ended_before(unsigned long limit) const { return battle && battle->winner && battle->frames < limit; }
    bool station_held() const {
        return !battle || battle->victory != alamo::galactic::kVictoryAllRetreated || battle->starbase_lost;
    }
    bool combat() const { return orders && shots; }
    bool lua_ok() const { return lua_errors == retail_lua_errors; }
    bool land_base() const {
        for (double distance : start_off)
            if (!(distance >= 0 && distance <= 100)) return false;
        return prebuilt >= 20 && pads >= prebuilt && combat() && lua_ok();
    }

    // The three scripted goals required of a campaign-rules land battle.
    static constexpr std::array<std::string_view, 3> goals{
        "Need_To_Secure_Contestable_Land", "Need_To_Secure_Contestable_Escorted_Land", "Need_To_PreDefend_Structure"};
    std::array<unsigned long, goals.size()> proposals{};
    void observe_stat(std::string_view key, uint32_t count) {
        constexpr std::string_view prefix = "~ proposed ";
        if (!key.starts_with(prefix)) return;
        for (size_t i = 0; i < goals.size(); ++i)
            if (key.substr(prefix.size()) == goals[i]) proposals[i] += count;
    }
    bool all_proposed() const {
        for (auto n : proposals)
            if (!n) return false;
        return true;
    }
};

}  // namespace alamo_headless
