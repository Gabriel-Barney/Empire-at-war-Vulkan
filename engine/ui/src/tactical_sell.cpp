#include "alamo/ui/tactical_sell.hpp"

#include "ui_strings.hpp"

namespace alamo::ui {

void TacticalSell::bind(CommandBar& bar) {
    component_ = bar.reserve_component("tactical_sell");
    object_ = 0;
}

// #477 tactical_sell (docs/re/TACTICAL_COMMANDBAR_COMPONENTS.md "Tactical sell" [H text, M click path]): 0x2dd250's
// TextButton at the object's projected point (0x2fcf70). [port] the drag offset is not ported.
bool TacticalSell::draw(CommandBar& bar, const HudSellButton& offer) {
    object_ = 0;
    if (component_ < 0 || offer.object == 0) return false;
    const auto caption = sell_button_text(text_or_key(bar.text_database(), "TEXT_BUTTON_SELL"), offer.name, offer.refund);
    const Vec2f size = bar.text_button_size(component_, caption);
    if (size.x <= 0.0f) return false;
    bar.draw_text_button(component_, caption, bar.canvas().pixel_to_canvas(offer.anchor_px.x, offer.anchor_px.y), size);
    object_ = offer.object;
    return true;
}

// #477 A left click sells the button's object (command 34). [M click path]
bool TacticalSell::click(const ButtonClick& click, std::vector<commands::EventData>& out) const {
    if (component_ < 0 || click.component != component_ || click.button != Button::Left) return false;
    if (object_ != 0) out.push_back(commands::ev::tactical_sell(object_));
    return true;
}

}  // namespace alamo::ui
