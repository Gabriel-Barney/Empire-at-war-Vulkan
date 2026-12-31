#pragma once

#include "alamo/ai/story_perception.hpp"
#include "alamo/lua/story_model.hpp"
#include "alamo/sim/story_session.hpp"

namespace alamo::sim {

inline ai::StoryPerception story_perception(const StorySession* story, uint32_t frame) {
    const auto* goals = story ? story->holocron() : nullptr;
    if (!goals) return ai::StoryPerception::at(frame);
    return ai::StoryPerception::at(frame, static_cast<uint32_t>(goals->size()), goals->last_add_frame());
}

}  // namespace alamo::sim
