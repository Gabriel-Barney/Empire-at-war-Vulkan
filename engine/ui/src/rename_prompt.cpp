// [port: Gabriel, 2026-11-13] Fleet / ship rename prompt (rename_prompt.hpp).
#include "alamo/ui/rename_prompt.hpp"

#include <algorithm>
#include <cmath>

#include "alamo/commands/command.hpp"
#include "alamo/ui/hud_canvas.hpp"
#include "alamo/ui/hud_components.hpp"
#include "alamo/ui/hud_font.hpp"

namespace alamo::ui {

namespace {

std::u32string u32(std::string_view ascii) { return std::u32string(ascii.begin(), ascii.end()); }

void rect(HudDrawList& dl, const HudCanvas& c, float x0, float y0, float x1, float y1, Rgba8 color) {
    HudQuad q;
    q.min = c.pixel_to_canvas(x0, y1);
    q.max = c.pixel_to_canvas(x1, y0);
    q.color = color;
    dl.add(kHudLayers - 1, HudList::Alpha, q);
}

}  // namespace

void RenamePrompt::open(uint32_t object, bool fleet, std::string_view current) {
    active_ = true;
    object_ = object;
    fleet_ = fleet;
    fleet_group_ = false;
    text_ = utf8_to_utf32(current);
    if (text_.size() > commands::kMaxObjectNameChars) text_.resize(commands::kMaxObjectNameChars);
}

void RenamePrompt::open_fleet_group(uint16_t group, std::string_view current) {
    active_ = true;
    object_ = group;
    fleet_ = true;
    fleet_group_ = true;
    const std::u32string all = utf8_to_utf32(current);
    text_.clear();
    for (const char32_t c : all) {
        if (!fits(c)) break;
        text_.push_back(c);
    }
}

bool RenamePrompt::fits(char32_t c) const {
    if (!fleet_group_) return text_.size() < commands::kMaxObjectNameChars;
    const auto v = static_cast<uint32_t>(c);
    const size_t bytes = v < 0x80u ? 1u : v < 0x800u ? 2u : v < 0x10000u ? 3u : 4u;
    return utf32_to_utf8(text_).size() + bytes <= commands::kFleetGroupNameMax;
}

std::string RenamePrompt::utf8() const { return utf32_to_utf8(text_); }

RenamePrompt::Result RenamePrompt::update(std::u32string_view typed, bool backspace, bool enter, bool escape) {
    if (!active_) return Result::None;
    if (escape) {
        active_ = false;
        return Result::Cancel;
    }
    for (const char32_t c : typed) {
        const auto v = static_cast<uint32_t>(c);
        // Printable only (the host's printable() already drops controls); no surrogates, nothing past U+10FFFF.
        if (v < 0x20 || (v >= 0x7F && v <= 0x9F) || (v >= 0xD800 && v <= 0xDFFF) || v > 0x10FFFF) continue;
        if (!fits(c)) break;
        text_.push_back(c);
    }
    if (backspace && !text_.empty()) text_.pop_back();
    if (enter) {
        active_ = false;
        return Result::Submit;
    }
    return Result::None;
}

void RenamePrompt::build(HudDrawList& dl, FontCache& fonts, const HudCanvas& c, double now) const {
    if (!active_) return;
    HudTextStyle st;
    st.font = fonts.font("Arial", 9.0f, c.screen_height);
    if (st.font < 0 || c.screen_width <= 72) return;
    st.color = {235, 235, 235, 255};
    st.outline = true;
    st.align = TextAlign::Center;
    const float lh = static_cast<float>(std::max(fonts.metrics(st.font).line_height, 12));
    const std::u32string hint = u32("Enter: save   Esc: cancel   empty: default name");
    const float pad = 10.0f;
    const float hint_width = static_cast<float>(fonts.measure(st.font, hint));
    const float w = std::min(std::max(460.0f, hint_width + 4.0f * pad), static_cast<float>(c.screen_width) - 32.0f);
    const float h = pad * 2.0f + lh * 3.0f + 8.0f;
    const float cx = static_cast<float>(c.screen_width) * 0.5f;
    const float x0 = cx - w * 0.5f, y0 = static_cast<float>(c.screen_height) * 0.22f;
    rect(dl, c, x0 - 2.0f, y0 - 2.0f, x0 + w + 2.0f, y0 + h + 2.0f, {150, 170, 200, 200});  // rim
    rect(dl, c, x0, y0, x0 + w, y0 + h, {10, 14, 22, 235});
    const auto line = [&](int row, const std::u32string& text, Rgba8 color) {
        HudTextStyle s = st;
        s.color = color;
        const float width = static_cast<float>(fonts.measure(st.font, text));
        if (width > 0.0f) s.width_scale = std::min(1.0f, (w - 4.0f * pad) / width);
        const float y = y0 + pad + (static_cast<float>(row) + 0.5f) * lh + (row >= 1 ? 4.0f : 0.0f) + (row >= 2 ? 4.0f : 0.0f);
        add_text(dl, kHudLayers - 1, HudList::Text, fonts, c, text, c.pixel_to_canvas(cx, y), s);
    };
    line(0, u32(fleet_group_ ? "Rename fleet group" : fleet_ ? "Rename fleet" : "Rename ship"), {255, 220, 120, 255});
    // The text field: a darker strip with the text and a caret blinking at 2 Hz (wall clock, presentation only).
    const float fy = y0 + pad + lh + 4.0f;
    rect(dl, c, x0 + pad, fy - 2.0f, x0 + w - pad, fy + lh + 2.0f, {0, 0, 0, 255});
    const bool caret = std::fmod(now, 1.0) < 0.5;
    std::u32string shown = text_;
    shown += caret ? U'|' : U' ';
    line(1, shown, {255, 255, 255, 255});
    line(2, hint, {170, 180, 195, 255});
}

}  // namespace alamo::ui
