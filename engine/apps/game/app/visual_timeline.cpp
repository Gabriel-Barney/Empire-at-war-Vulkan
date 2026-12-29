#include "visual_timeline.hpp"

#include <algorithm>
#include <format>
#include <utility>

#include "alamo/ui/hud_font.hpp"

namespace alamo::game {

VisualTimeline::VisualTimeline(visual_log::Log log) : log_(std::move(log)), tick_(log_.first_tick) {
    index();
}

bool VisualTimeline::seek(uint64_t tick) {
    if (tick < log_.first_tick || tick > log_.last_tick) return false;
    tick_ = tick;
    scroll_ = 0;
    return true;
}

void VisualTimeline::step(int direction) {
    if (direction > 0 && tick_ < log_.last_tick) seek(tick_ + 1);
    if (direction < 0 && tick_ > log_.first_tick) seek(tick_ - 1);
}

void VisualTimeline::select(std::optional<int32_t> object) {
    object_ = object;
    index();
}

bool VisualTimeline::channel(std::string_view name) {
    if (name != "all" && std::ranges::find(log_.entries, name, &visual_log::Entry::channel) == log_.entries.end()) return false;
    channel_ = name;
    index();
    return true;
}

// Entries are tick-sorted. Filter once per change and use the same range for text and world geometry.
void VisualTimeline::index() {
    scroll_ = 0;
    filtered_.clear();
    marks_.clear();
    for (const auto& entry : log_.entries) {
        if (object_ && entry.object != *object_) continue;
        if (channel_ != "all" && entry.channel != channel_) continue;
        filtered_.push_back(&entry);
        if (marks_.empty() || marks_.back() != entry.tick) marks_.push_back(entry.tick);
    }
}

std::span<const visual_log::Entry* const> VisualTimeline::notes() const {
    const auto rows = std::ranges::equal_range(filtered_, tick_, {}, &visual_log::Entry::tick);
    return {rows.begin(), rows.end()};
}

DebugDraw VisualTimeline::shapes(const ui::View& view) const {
    DebugDraw draw;
    for (const auto* entry : notes()) {
        if (!entry->line) continue;
        const auto& a = entry->from;
        const auto& b = entry->to;
        const ui::Vec3 from{a.x, a.y, a.z}, to{b.x, b.y, b.z};
        // The waypoint renderer requires both ends in front of the near plane. Leave a small
        // margin for rounding when a long order crosses it on a pitched camera.
        const float z0 = dot(from - view.eye, view.forward), z1 = dot(to - view.eye, view.forward);
        if (std::max(z0, z1) < view.znear) continue;
        auto& path = draw.lines.emplace_back();
        path.points = {from, to};
        if (std::min(z0, z1) < view.znear) {
            const float depth = std::min(view.znear + 0.01f, std::max(z0, z1));
            path.points[z0 < z1 ? 0 : 1] = from + (to - from) * ((depth - z0) / (z1 - z0));
        }
        path.color = entry->channel == "target" ? ui::Rgba8{255, 112, 80, 245} : ui::Rgba8{88, 240, 214, 245};
        path.width_px = 2;
        path.end_px = z1 < view.znear ? 0 : 7;
        if (object_ && z0 >= view.znear && draw.labels.empty()) {
            draw.circles.push_back({path.points.front(), 28, path.color});
            draw.labels.push_back({{a.x, a.y + 50, a.z}, std::format("#{}", entry->object), path.color});
        }
    }
    return draw;
}

bool VisualTimeline::input(const ui::InputFrame& frame) {
    const auto& key = frame.keys_pressed;
    if (key.test(ui::vk::kLeft)) step(-1);
    if (key.test(ui::vk::kRight)) step(1);
    if (key.test(ui::vk::kHome)) seek(log_.first_tick);
    if (key.test(ui::vk::kEnd)) seek(log_.last_tick);
    if (key.test(ui::vk::kUp)) {
        const auto it = std::ranges::lower_bound(marks_, tick_);
        if (it != marks_.begin()) seek(*std::prev(it));
    }
    if (key.test(ui::vk::kDown)) {
        const auto it = std::ranges::upper_bound(marks_, tick_);
        if (it != marks_.end()) seek(*it);
    }
    if (key.test(ui::vk::kPageUp)) scroll_ -= std::min<size_t>(scroll_, 5);
    if (key.test(ui::vk::kPageDown) && scroll_ + 5 < notes().size()) scroll_ += 5;
    if (key.test(ui::vk::kBack)) select(std::nullopt);
    if ((frame.buttons_released & ui::button_bit(ui::Button::Left)) && frame.mouse_inside &&
        frame.mouse_y >= 0 && static_cast<uint32_t>(frame.mouse_y) < frame.height / 10 && frame.width > 32) {
        const uint64_t width = frame.width - 32;
        const auto x = static_cast<uint64_t>(std::clamp<int64_t>(frame.mouse_x, 16, frame.width - 16) - 16);
        const uint64_t span = log_.last_tick - log_.first_tick;
        // Round to the nearest tick without multiplying the full tick count by the pixel offset.
        seek(log_.first_tick + span / width * x + (span % width * x + width / 2) / width);
        return true;
    }
    return false;
}

void VisualTimeline::draw(ui::HudDrawList& dl, const ui::HudCanvas& c, ui::FontCache& fonts) const {
    ui::HudTextStyle style;
    style.font = fonts.font("Consolas", 10, c.font_height());
    if (style.font < 0) return;
    const auto rows = notes();
    const float width = static_cast<float>(c.screen_width);
    const float step = static_cast<float>(std::max(12, fonts.metrics(style.font).line_height));
    constexpr ui::Rgba8 accent{115, 240, 214, 255}, normal{211, 225, 242, 255}, cursor{255, 206, 116, 255};
    const auto rect = [&](float x, float y, float w, float h, ui::Rgba8 color) {
        ui::HudQuad box;
        box.min = c.pixel_to_canvas(x, y + h);
        box.max = c.pixel_to_canvas(x + w, y);
        box.color = color;
        dl.add(ui::kHudLayers - 1, ui::HudList::Alpha, box);
    };
    const auto text = [&](float row, const std::string& s, ui::Rgba8 color) {
        style.color = color;
        const auto line = ui::utf8_to_utf32(s);
        style.width_scale = ui::fit_width_scale(static_cast<float>(fonts.measure(style.font, line)), width - 32);
        ui::add_text(dl, ui::kHudLayers - 1, ui::HudList::Text, fonts, c, line, c.pixel_to_canvas(16, row * step), style);
    };
    rect(0, 0, width, step * (3.8f + static_cast<float>(std::min<size_t>(rows.size() - scroll_, 5))), {8, 14, 23, 222});
    // [port-text-begin: the developer replay controls and event counts]
    text(0.8f, std::format("REPLAY    Tick {}    Range {}-{}    Unit {}    Channel {}    Notes {}    Marks {}",
                           tick_, log_.first_tick, log_.last_tick, object_ ? std::to_string(*object_) : "all",
                           channel_, rows.size(), marks_.size()), accent);
    text(1.8f, "Left/Right  Tick     Up/Down  Mark     PgUp/PgDn  Notes     Click unit     Backspace  Clear     Console  tick, unit, channel", normal);
    // [port-text-end]
    const auto x = [&](uint64_t t) {
        return 16 + (width - 32) * static_cast<float>(t - log_.first_tick) / static_cast<float>(std::max<uint64_t>(1, log_.last_tick - log_.first_tick));
    };
    rect(16, 2.9f * step, width - 32, 2, {89, 108, 136, 255});
    float previous = -1;
    for (const uint64_t mark : marks_) {
        const float at = x(mark);
        if (at < previous + 2) continue;
        rect(at, 2.65f * step, 2, 0.5f * step, accent);
        previous = at;
    }
    rect(x(tick_) - 2, 2.5f * step, 5, 0.85f * step, cursor);
    for (size_t i = scroll_; i < std::min(scroll_ + 5, rows.size()); ++i) {
        const auto& row = *rows[i];
        text(4.0f + static_cast<float>(i - scroll_), std::format("{:>3}   #{}   {}    {}", i + 1, row.object, row.channel, row.text), normal);
    }
}

}  // namespace alamo::game
