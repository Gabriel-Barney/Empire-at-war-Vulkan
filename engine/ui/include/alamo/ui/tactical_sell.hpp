#pragma once

#include "alamo/commands/command.hpp"
#include "alamo/ui/command_bar.hpp"

namespace alamo::ui {

// #477: see TacticalHudFrame::sell.
struct HudSellButton {
    uint32_t object = 0;
    Vec2f anchor_px{};       // the object's projected point (pixels, +Y down)
    std::u32string name;     // the type's name (Text_ID)
    int32_t refund = 0;      // TacticalBattle::sell_refund
};

class TacticalSell {
public:
    void bind(CommandBar& bar);
    int32_t component() const { return component_; }
    bool draw(CommandBar& bar, const HudSellButton& offer);
    bool click(const ButtonClick& click, std::vector<commands::EventData>& out) const;

private:
    int32_t component_ = -1;
    uint32_t object_ = 0;
};

}  // namespace alamo::ui
