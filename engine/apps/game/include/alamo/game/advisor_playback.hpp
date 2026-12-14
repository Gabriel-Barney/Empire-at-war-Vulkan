#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "alamo/game/external_hologram.hpp"

namespace alamo::game {

// The story dialog, Light_Loop and external hologram share one advisor movie slot.
// A story movie still owns it if the dialog has no portrait page (-1).
class AdvisorPlayback {
public:
    void begin_story(int32_t page) {
        light_loop = false;
        story_page_ = page;
    }
    void end_story() { story_page_.reset(); }
    bool story_playing() const { return story_page_.has_value(); }
    bool in_portrait() const { return story_page_.value_or(-1) >= 0; }
    uint16_t image_page(uint16_t hud_page) const {
        return in_portrait() ? static_cast<uint16_t>(*story_page_) : hud_page;
    }

    bool light_loop = false;
    bool light_loop_failed = false;  // do not retry a failed open
    ExternalHologram hologram;
    uint32_t hologram_ticket = 0;  // speech queue ticket
    std::string hologram_movie;
    uint8_t hints_mode = 255;  // faction hints loaded for one mode, clock owned by StoryPresenter
    std::vector<std::string> hints;

private:
    std::optional<int32_t> story_page_;
};

}  // namespace alamo::game
