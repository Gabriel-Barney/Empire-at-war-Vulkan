#include "alamo/ui/object_tooltip.hpp"

#include <algorithm>
#include <cmath>

namespace alamo::ui {

namespace {

float health_fraction(float health) { return std::isfinite(health) ? std::clamp(health, 0.0f, 1.0f) : 0.0f; }

}  // namespace

std::u32string hardpoint_tooltip_text(std::u32string_view name, float health) {
    const std::string percent = " - " + std::to_string(static_cast<int>(health_fraction(health) * 100.0f)) + "%";
    return std::u32string(name) + std::u32string(percent.begin(), percent.end());
}

ObjectTooltipLayout layout_object_tooltip(float text_width, float text_height, float small_height, float screen_w, float screen_h,
                                          float cursor_x, float cursor_y) {
    ObjectTooltipLayout l;
    l.pad_x = kObjectTooltipPad * screen_w;
    l.pad_y = kObjectTooltipPad * screen_h;
    l.edge_x = kObjectTooltipEdgeWidth * screen_w;
    l.edge_y = kObjectTooltipEdgeWidth * screen_h;
    l.bar_width = kObjectTooltipBarWidth * screen_w;
    l.bar_height = kObjectTooltipBarHeight * small_height;
    l.width = std::max(text_width, l.bar_width) + 2.0f * l.pad_x;
    l.height = text_height + small_height + 2.0f * l.pad_y;
    l.x = std::max(0.0f, std::min(cursor_x, kObjectTooltipScreenLimit * screen_w - l.width));
    l.y = std::max(0.0f, std::min(cursor_y + kObjectTooltipCursorDrop, kObjectTooltipScreenLimit * screen_h - l.height));
    l.text_y = l.y + l.pad_y;
    l.bar_x = l.x + l.pad_x;
    l.bar_y = l.text_y + text_height + 0.5f * (small_height - l.bar_height);
    return l;
}

void draw_object_tooltip(HudDrawList& dl, uint32_t layer, FontCache& fonts, const HudCanvas& canvas,
                         std::u32string_view text, float health, Vec2f cursor_px) {
    if (text.empty()) return;
    HudTextStyle st;
    st.font = fonts.component_font({}, 0.0f, FontUse::Tooltip, canvas.font_height());
    st.color = kObjectTooltipText;
    st.align = TextAlign::Left;
    const int32_t small = fonts.component_font({}, 0.0f, FontUse::TooltipSmall, canvas.font_height());
    if (st.font < 0 || small < 0) return;
    const auto text_h = static_cast<float>(fonts.metrics(st.font).line_height);
    const ObjectTooltipLayout l = layout_object_tooltip(
        static_cast<float>(fonts.measure(st.font, text)), text_h, static_cast<float>(fonts.metrics(small).line_height),
        static_cast<float>(canvas.screen_width), static_cast<float>(canvas.screen_height), cursor_px.x, cursor_px.y);
    // pixel rectangle -> canvas quad (+Y up)
    const auto quad = [&](float x, float y, float w, float h, Rgba8 c) {
        HudQuad q;
        const Vec2f a = canvas.pixel_to_canvas(x, y + h), b = canvas.pixel_to_canvas(x + w, y);
        q.min = a;
        q.max = b;
        q.color = c;
        dl.add(layer, HudList::Alpha, q);
    };
    quad(l.x, l.y, l.width, l.height, kObjectTooltipBack);
    quad(l.x, l.y, l.width, l.edge_y, kObjectTooltipEdge);
    quad(l.x, l.y + l.height - l.edge_y, l.width, l.edge_y, kObjectTooltipEdge);
    quad(l.x, l.y + l.edge_y, l.edge_x, l.height - 2.0f * l.edge_y, kObjectTooltipEdge);
    quad(l.x + l.width - l.edge_x, l.y + l.edge_y, l.edge_x, l.height - 2.0f * l.edge_y, kObjectTooltipEdge);
    add_text(dl, layer, HudList::Text, fonts, canvas, text, canvas.pixel_to_canvas(l.x + l.pad_x, l.text_y + 0.5f * text_h), st);
    quad(l.bar_x, l.bar_y, l.bar_width, l.bar_height, kObjectTooltipBarBack);
    if (const float f = health_fraction(health); f > 0.0f) quad(l.bar_x, l.bar_y, l.bar_width * f, l.bar_height, kObjectTooltipBarFill);
}

}  // namespace alamo::ui
