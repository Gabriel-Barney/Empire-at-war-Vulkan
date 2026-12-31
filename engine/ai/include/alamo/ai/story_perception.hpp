#pragma once

#include <cstdint>

namespace alamo::ai {

// Snapshot before perception work starts. FoC 0x6e1f00 counts every holocron entry, including completed goals.
// 0x6e2110 uses the signed global frame difference and multiplies in float before widening to double.
struct StoryPerception {
    uint32_t goal_count = 0;
    double seconds_since_popup = 0;

    static StoryPerception at(uint32_t frame, uint32_t count = 0, uint32_t last_added = 0) {
        return {count, static_cast<float>(static_cast<int32_t>(frame - last_added)) * (1.0f / 30.0f)};
    }
};

}  // namespace alamo::ai
