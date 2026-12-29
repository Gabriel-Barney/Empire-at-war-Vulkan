// The sell button of the galactic HUD (g_ground_sell, docs/re/GALACTIC_SELL.md "The sell button").
#include "alamo/ui/galactic_hud.hpp"

#include <algorithm>
#include <string>

namespace alamo::ui {

uint32_t GalacticHud::sell_target(int32_t component) const {
    if (component < 0) return 0;
    if (const PadSlot* p = organiser_.pad_of(component)) return p->foreign || p->empty || p->is_queue ? 0 : p->unit;
    const auto k = static_cast<size_t>(std::find(structure_pad_.begin(), structure_pad_.end(), component) - structure_pad_.begin());
    return k < sell_.structures.size() ? sell_.structures[k] : 0;
}

bool GalacticHud::over_sale(int32_t component) const {
    return sell_.object != 0 && std::find(structure_pad_.begin(), structure_pad_.end(), component) != structure_pad_.end() &&
           sell_target(component) == sell_.object;
}

bool GalacticHud::sell_click(const ButtonClick& k, std::vector<commands::EventData>& out) {
    if (k.component >= 0 && k.component == sell_.component) {
        if (k.button == Button::Left && sell_.enabled) {
            out.push_back(commands::ev::galactic_sell(sell_.object));
            buttons_.play_sfx("GUI_Structure_Sold", k.component);
            sell_.close();
        }
        return true;
    }
    if (k.button == Button::Right)
        if (const uint32_t object = sell_target(k.component)) sell_.open(object);
    return false;
}

void GalacticHud::build_sell(const GalacticHudFrame& f) {
    sell_.enabled = false;
    if (sell_.object == 0 || sell_.component < 0) return;
    const auto offer = f.organize_open && f.providers.sell_offer ? f.providers.sell_offer(sell_.object) : std::nullopt;
    if (!offer) return sell_.close();
    const std::u32string caption = offer->in_production
                                       ? U" " + text_or("TEXT_PRODUCTION_IN_PROGRESS01", U"Production in progress") + U" "
                                       : sell_button_text(text_or("TEXT_BUTTON_SELL", U"Sell"), offer->name, offer->refund);
    const Vec2f size = text_button_size(sell_.component, caption);
    const Vec2f cursor = canvas_.pixel_to_canvas(f.cursor_px.x, f.cursor_px.y);
    if (!sell_.at) {  // 0x2f6c30: right of and below the cursor, on the screen
        const Vec2f room{std::max(0.0f, 0.5f * (canvas_.width - size.x)), std::max(0.0f, 0.5f * (canvas_.height - size.y))};
        sell_.at = Vec2f{std::clamp(cursor.x + 8.0f + 0.5f * size.x, -room.x, room.x),
                         std::clamp(cursor.y - 18.0f - 0.5f * size.y, -room.y, room.y)};
    }
    const Vec2f d{cursor.x - sell_.at->x, cursor.y - sell_.at->y};
    if (d.x * d.x + d.y * d.y > 5.0f * size.x * size.y) return sell_.close();
    // 0x2e8fb0 sets the colour itself: the shipped Text_Color has alpha 0.
    const Rgba8 color = offer->in_production ? Rgba8{0x80, 0x80, 0x80, 255} : Rgba8{255, 255, 255, 255};
    draw_text_button(sell_.component, caption, *sell_.at, size, offer->in_production, color);
    sell_.enabled = !offer->in_production;
    stats_.sell_button = true;
}

}  // namespace alamo::ui
