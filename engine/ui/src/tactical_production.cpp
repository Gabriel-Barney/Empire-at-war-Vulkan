#include "alamo/ui/tactical_hud.hpp"

#include <algorithm>
#include <cstdio>
#include <string>

#include "alamo/ui/hud_font.hpp"
#include "ui_strings.hpp"

namespace alamo::ui {

void show_queue_progress(ButtonRuntime& button, const HudQueueEntry& entry) {
    const bool building = entry.index == 0;
    button.build_fill = building ? std::clamp(entry.progress, 0.0f, 1.0f) * 100.0f : 100.0f;
    button.text.clear();
    if (building) button.text = ascii32(std::to_string(static_cast<int32_t>(button.build_fill)) + "%");
    else if (entry.count > 1) button.text = ascii32(std::to_string(entry.count));
}

void TacticalHud::build_queue(const TacticalHudFrame& f) {
    queue_slots_.clear();
    if (!f.providers.build_queue) return;
    std::vector<HudQueueEntry> entries;
    f.providers.build_queue(entries);
    for (size_t i = 0; i < entries.size() && i < queue_component_.size(); ++i) {
        const int32_t ci = queue_component_[i];
        if (ci < 0) continue;
        const ComponentPlacement& p = layout_.placement(static_cast<uint32_t>(ci));
        if (!p.placed) continue;
        const HudQueueEntry& e = entries[i];
        ButtonRuntime& r = buttons_.state(static_cast<uint32_t>(ci));
        r.hidden = false;
        r.icon_override = e.icon;
        show_queue_progress(r, e);
        const CommandBarComponent& c = (*table_)[static_cast<size_t>(ci)];
        const Vec2f size = buttons_.draw(dl_, *atlas_, fonts_, canvas_, static_cast<uint32_t>(ci), p.center, p.size,
                                         f.faction_alt, f.time, static_cast<int32_t>(layer_of(c, p)) - c.base_layer);
        hit(ci, layer_of(c, p), p.size.x > 0 ? p.rect_center : p.center, size);
        queue_slots_.push_back({ci, e});
        ++stats_.queue_entries;
    }
}

// Tactical buy buttons Build_00..05 (i_build_buttons.alo bone grid, model units = canvas units) around the builder's
// projected pixel, or the [port] bottom-centre point without one. Text2 = cost (Text_Offset2, Text_Color2 gold), text =
// queued count (> 1); a blocked option is disabled with Tooltip_Text[0..2] (queue full / pop cap / funds) or no tooltip.
void TacticalHud::build_buy_buttons(const TacticalHudFrame& f) {
    buy_slots_.clear();
    builder_ = f.builder;
    for (int32_t ci : buy_component_)
        if (ci >= 0) buttons_.state(static_cast<uint32_t>(ci)).hidden = true;
    if (f.builder == commands::kNoObject || f.builder == 0 || f.build_options.empty()) return;
    static constexpr Vec2f kBone[6] = {{-54.0f, -67.0f}, {-0.5f, -67.0f}, {52.0f, -67.0f},
                                       {-54.0f, -120.0f}, {-0.5f, -120.0f}, {52.0f, -120.0f}};
    static constexpr Vec2f kHit{52.0f, 52.0f};          // bone meshes -25..27 x -30..22
    static constexpr Vec2f kHitOffset{1.0f, -4.0f};     // their centre relative to the bone
    const Vec2f anchor = f.has_build_anchor ? canvas_.pixel_to_canvas(f.build_anchor_px.x, f.build_anchor_px.y)
                                            : Vec2f{0.0f, -0.5f * canvas_.height + 430.0f};
    const size_t shown = std::min(buy_component_.size(), static_cast<size_t>(std::max(0, constants_.tactical_build_buttons)));  // #698
    for (size_t i = 0; i < f.build_options.size() && i < shown; ++i) {
        const int32_t ci = buy_component_[i];
        if (ci < 0) continue;
        const HudBuildOption& o = f.build_options[i];
        const auto u = static_cast<uint32_t>(ci);
        ButtonRuntime& r = buttons_.state(u);
        r.hidden = false;
        r.disabled = o.block != HudBuildOption::Block::None;
        r.icon_override = o.icon;
        r.text.clear();
        if (o.queued > 1) {
            char buf[16];
            std::snprintf(buf, sizeof buf, "%u", o.queued);
            r.text = ascii32(buf);
        }
        r.text2 = o.cost >= 0 ? ascii32(std::to_string(o.cost)) : std::u32string();
        switch (o.block) {
            case HudBuildOption::Block::QueueFull: r.tooltip_index = 0; break;
            case HudBuildOption::Block::PopCap: r.tooltip_index = 1; break;
            case HudBuildOption::Block::Funds: r.tooltip_index = 2; break;
            case HudBuildOption::Block::None: r.tooltip_index = 0; break;  // the type's own tooltip (tooltip_key)
            default: r.tooltip_index = -1; break;
        }
        r.tooltip_key = o.block == HudBuildOption::Block::None ? o.tooltip_key : std::string();
        const CommandBarComponent& c = (*table_)[u];
        const Vec2f center{anchor.x + kBone[i].x, anchor.y + kBone[i].y};
        const uint32_t layer = static_cast<uint32_t>(std::clamp(std::max(c.base_layer, kShellLayerMin), 0, static_cast<int32_t>(kHudLayers) - 1));
        buttons_.draw(dl_, *atlas_, fonts_, canvas_, u, center, kHit, f.faction_alt, f.time, static_cast<int32_t>(layer) - c.base_layer);
        hit(ci, layer, {center.x + kHitOffset.x, center.y + kHitOffset.y}, kHit);
        buy_slots_.push_back({ci, o});
        ++stats_.build_options;
    }
}

}  // namespace alamo::ui
