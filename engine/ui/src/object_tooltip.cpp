#include "alamo/ui/object_tooltip.hpp"

#include <algorithm>
#include <cmath>

namespace alamo::ui {

namespace {

std::u32string ascii32(const std::string& s) { return std::u32string(s.begin(), s.end()); }

}  // namespace

std::vector<ObjectTooltipLine> object_tooltip_lines(const ObjectTooltipInfo& info, const ObjectTooltipWords& words) {
    std::vector<ObjectTooltipLine> out;
    const float h = std::isfinite(info.health) ? std::clamp(info.health, 0.0f, 1.0f) : 0.0f;
    const int pct = static_cast<int>(h * 100.0f);  // "%d%%" of the health x 100 (truncated)
    ObjectTooltipLine first;
    first.text = info.name + U" - " + ascii32(std::to_string(pct)) + U"%";
    if (info.flagship && !info.hardpoint) first.text += U" - " + words.flagship;
    out.push_back(std::move(first));
    if (info.hardpoint) return out;
    for (const ObjectTooltipContent& c : info.contents) {
        ObjectTooltipLine l;
        l.small = true;
        l.text = words.contains + c.name;
        if (c.count > 1) l.text += U" x " + ascii32(std::to_string(c.count));
        out.push_back(std::move(l));
    }
    return out;
}

std::vector<ObjectTooltipContent> group_tooltip_contents(std::span<const std::u32string> names) {
    std::vector<ObjectTooltipContent> out;
    for (const std::u32string& n : names) {
        auto it = std::find_if(out.begin(), out.end(), [&n](const ObjectTooltipContent& c) { return c.name == n; });
        if (it != out.end()) ++it->count;
        else out.push_back({n, 1});
    }
    return out;
}

ObjectTooltipLayout layout_object_tooltip(std::span<const float> widths, std::span<const float> heights, bool bar,
                                          float small_height, float screen_w, float screen_h, float cursor_x, float cursor_y) {
    ObjectTooltipLayout l;
    l.pad_x = kObjectTooltipPad * screen_w;
    l.pad_y = kObjectTooltipPad * screen_h;
    l.edge_x = kObjectTooltipEdgeWidth * screen_w;
    l.edge_y = kObjectTooltipEdgeWidth * screen_h;
    float w = 0.0f, h = 0.0f;
    for (size_t i = 0; i < widths.size() && i < heights.size(); ++i) {
        l.line_top.push_back(h);
        w = std::max(w, widths[i]);
        h += heights[i];
    }
    l.bar = bar;
    if (bar) {
        l.bar_width = kObjectTooltipBarWidth * screen_w;
        l.bar_height = kObjectTooltipBarHeight * small_height;
        w = std::max(w, l.bar_width);
        l.bar_y = h + 0.5f * (small_height - l.bar_height);
        h += small_height;
    }
    l.width = w + 2.0f * l.pad_x;
    l.height = h + 2.0f * l.pad_y;
    l.x = std::max(0.0f, std::min(cursor_x, kObjectTooltipScreenLimit * screen_w - l.width));
    l.y = std::max(0.0f, std::min(cursor_y + kObjectTooltipCursorDrop, kObjectTooltipScreenLimit * screen_h - l.height));
    for (float& t : l.line_top) t += l.y + l.pad_y;
    l.bar_x = l.x + l.pad_x;
    l.bar_y += l.y + l.pad_y;
    return l;
}

void draw_object_tooltip(HudDrawList& dl, uint32_t layer, FontCache& fonts, const HudCanvas& canvas,
                         std::span<const ObjectTooltipLine> lines, bool bar, float health, Vec2f cursor_px) {
    if (lines.empty()) return;
    const int32_t normal = fonts.component_font({}, 0.0f, FontUse::Tooltip, canvas.font_height());
    const int32_t small = fonts.component_font({}, 0.0f, FontUse::TooltipSmall, canvas.font_height());
    if (normal < 0 || small < 0) return;
    std::vector<float> widths, heights;
    for (const ObjectTooltipLine& ln : lines) {
        const int32_t f = ln.small ? small : normal;
        widths.push_back(static_cast<float>(fonts.measure(f, ln.text)));
        heights.push_back(static_cast<float>(fonts.metrics(f).line_height));
    }
    const float small_h = static_cast<float>(fonts.metrics(small).line_height);
    const float sw = static_cast<float>(canvas.screen_width), sh = static_cast<float>(canvas.screen_height);
    const ObjectTooltipLayout l = layout_object_tooltip(widths, heights, bar, small_h, sw, sh, cursor_px.x, cursor_px.y);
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
    HudTextStyle st;
    st.color = kObjectTooltipText;
    st.align = TextAlign::Left;
    for (size_t i = 0; i < lines.size() && i < l.line_top.size(); ++i) {
        st.font = lines[i].small ? small : normal;
        const Vec2f anchor = canvas.pixel_to_canvas(l.x + l.pad_x, l.line_top[i] + 0.5f * heights[i]);
        add_text(dl, layer, HudList::Text, fonts, canvas, lines[i].text, anchor, st);
    }
    if (l.bar) {
        const float f = std::isfinite(health) ? std::clamp(health, 0.0f, 1.0f) : 0.0f;
        quad(l.bar_x, l.bar_y, l.bar_width, l.bar_height, kObjectTooltipBarBack);
        if (f > 0.0f) quad(l.bar_x, l.bar_y, l.bar_width * f, l.bar_height, kObjectTooltipBarFill);
    }
}

}  // namespace alamo::ui
