#include "alamo/ui/wing_buttons.hpp"

#include <cstdio>

#include "alamo/ui/hud_font.hpp"
#include "ui_strings.hpp"

namespace alamo::ui {

void WingButtons::bind(CommandBar& bar) {
    font_component_ = bar.components().find("objective_text");
    for (auto& slot : slots_) {
        slot.hit = bar.allocate_hit_id();
        slot.ids.clear();
    }
    hover_ = -1;
}

void WingButtons::update(const RoutedInput& input, bool shift, bool ctrl, std::vector<HudAction>* actions) {
    hover_ = input.hover_component;
    if (!actions) return;
    for (const auto& event : input.hud) {
        if (event.kind != HudPointerEvent::Kind::Click || event.button != Button::Left) continue;
        for (size_t w = 0; w < slots_.size(); ++w) {
            const auto& slot = slots_[w];
            if (event.component == slot.hit && !slot.ids.empty())
                actions->emplace_back(hud_act::WingSelect{static_cast<int32_t>(w), slot.ids, shift, ctrl}, slot.hit);
        }
    }
}

// [port: Gabriel, 2026-11-13] Squadron wing buttons (HudWing): a column at the left edge of the canvas, 40 units below
// its middle, one 172 x 24 button per wing that has a squadron: "LABEL  n" (n = squadrons) and the key hint at the right.
// Selected look while the whole wing is selected, brighter while hovered.
uint32_t WingButtons::draw(CommandBar& bar, std::span<const HudWing> wings) {
    for (auto& slot : slots_) slot.ids.clear();
    if (wings.empty()) return 0;
    const int32_t font = bar.font_of(font_component_, 8.0f);
    if (font < 0) return 0;
    uint32_t drawn = 0;
    constexpr uint32_t kLayer = 4;
    const Vec2f size{172.0f, 24.0f};
    const float x = -0.5f * bar.canvas().width + 14.0f + 0.5f * size.x;
    float y = 40.0f;
    for (size_t w = 0; w < wings.size() && w < slots_.size(); ++w) {
        const HudWing& wing = wings[w];
        if (wing.squadrons == 0 || wing.ids.empty()) continue;
        slots_[w].ids = wing.ids;
        const bool over = hover_ == slots_[w].hit;
        const Rgba8 back = wing.selected ? Rgba8{30, 70, 120, 230} : over ? Rgba8{52, 58, 66, 230} : Rgba8{24, 28, 34, 210};
        const Rgba8 edge = wing.selected ? Rgba8{120, 190, 255, 255} : Rgba8{96, 102, 110, 255};
        const Vec2f c{x, y};
        frame_rect(bar.drawing(), kLayer, c, size, back, edge);
        HudTextStyle st;
        st.font = font;
        st.outline = true;
        st.align = TextAlign::Left;
        st.color = over || wing.selected ? Rgba8{255, 255, 255, 255} : Rgba8{214, 220, 228, 255};
        char n[16];
        std::snprintf(n, sizeof n, "  %u", wing.squadrons);
        add_text(bar.drawing(), kLayer, HudList::Text, bar.fonts(), bar.canvas(), wing.label + ascii32(n), {c.x - 0.5f * size.x + 8.0f, c.y}, st);
        if (!wing.hotkey.empty()) {
            st.align = TextAlign::Right;
            st.color = Rgba8{150, 160, 172, 255};
            add_text(bar.drawing(), kLayer, HudList::Text, bar.fonts(), bar.canvas(), wing.hotkey, {c.x + 0.5f * size.x - 8.0f, c.y}, st);
        }
        bar.hit(slots_[w].hit, kLayer, c, size);
        ++drawn;
        y -= size.y + 6.0f;
    }
    return drawn;
}

}  // namespace alamo::ui
