#pragma once

#include <array>
#include <span>

#include "alamo/ui/command_bar.hpp"
#include "alamo/ui/hud_action.hpp"

namespace alamo::ui {

// [port: Gabriel, 2026-11-13] Squadron wing buttons: the local player's fighter squadrons (and bomber squadrons) form one
// wing each; a column of buttons at the left edge selects a whole wing with one click (HudAction::WingSelect). Drawn
// only while the wing has a squadron. The original has no such buttons.
struct HudWing {
    std::u32string label;            // "FIGHTERS", "BOMBERS"
    std::u32string hotkey;           // key hint drawn after the label ("F2"); empty = none
    uint32_t squadrons = 0;          // squadrons in the wing (drawn as the count)
    std::vector<uint32_t> ids;       // every member of the wing's squadrons, ascending
    bool selected = false;           // the whole wing is in the selection (the selected look)
};

class WingButtons {
public:
    void bind(CommandBar& bar);
    uint32_t draw(CommandBar& bar, std::span<const HudWing> wings);
    void update(const RoutedInput& input, bool shift, bool ctrl, std::vector<HudAction>* actions);

private:
    struct Slot {
        int32_t hit = -1;
        std::vector<uint32_t> ids;
    };
    std::array<Slot, 4> slots_;
    int32_t font_component_ = -1;
    int32_t hover_ = -1;
};

}  // namespace alamo::ui
