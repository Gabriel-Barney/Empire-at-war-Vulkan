#pragma once

#include <cstdint>
#include <functional>
#include <vector>

#include "alamo/sim/reinforcement.hpp"

namespace alamo::sim {

struct BattleDeployment {
    // limit: retail MCX5_RE_ANSWERS Q4.1 (staging seats at most 8 slots, 0x1013f0 [M]; battle players are dynamic)
    static constexpr uint8_t kMaxSides = 8;
    using Landing = ReinforcementLanding;
    using ArrivalRec = ReinforcementArrival;

    std::vector<uint8_t> land_obstacle_none;  // per type, 1 = no footprint (no XML size, no model); derived, not saved
    std::vector<Vec3> drop_pos;  // a1g t04 follow-up: order_reinforce's land layout slots for deploy (transient)
    bool deploy_unload = false;  // deploy places a landing object's company (keeps the side facing; transient)
    std::vector<Vec3> drop_face;  // per member (deploy's member index), the landing unload facing (transient)
    std::vector<Landing> landings;                        // live landing objects
    bool deploy_script = false;          // deploy() for a script spawn (no team helper adopt; transient)
    // per side (kMaxSides; sides 2.. only in a skirmish map battle with more than two slots)
    Vec3 anchor[kMaxSides]{}, facing[kMaxSides]{};
    Vec3 drop_facing[kMaxSides]{};  // the sides' entry-facing records (mode +0x288; zero = yaw 0), see drop_yaw
    uint32_t placed[kMaxSides] = {};
    std::function<bool()> arrival_hold;  // story t12
    std::vector<ArrivalRec> arrivals;  // saved (battle state version 11)
    std::vector<uint32_t> cancelled_reinforcements;  // participant signals pending the next arrival service

    bool held(bool space) const { return space && arrival_hold && arrival_hold(); }
};

}  // namespace alamo::sim
