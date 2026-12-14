#include "alamo/ui/tactical_hud.hpp"

#include <algorithm>
#include <cstdio>

#include "alamo/data/values.hpp"
#include "alamo/ui/hud_font.hpp"
#include "ui_strings.hpp"

namespace alamo::ui {

HudAction reinforcement_group_action(int32_t component, const std::string& name, const HudReinforcement& r) {
    return HudAction(hud_act::ReinforcementGroup{r.unit}, component, name);
}

HudAction begin_reinforcement_action(int32_t component, const std::string& name, const HudReinforcement& r) {
    return HudAction(hud_act::BeginReinforcement{r.unit}, component, name);
}

const HudReinforcement* TacticalHud::reinforcement_at(int32_t component) const {
    if (!pad_.open || component < 0) return nullptr;
    for (const ReinforceSlot& slot : pad_.slots)
        if (slot.component == component) return &slot.entry;
    return nullptr;
}

const HudReinforcement* TacticalHud::draggable_reinforcement(int32_t component) const {
    const auto* entry = reinforcement_at(component);
    if (!entry || !entry->available) return nullptr;
    const auto& button = (*table_)[static_cast<size_t>(component)];
    return data::parse_flag_char(button.raw_value("DRAG_AND_DROP")) ? entry : nullptr;
}

void TacticalHud::press_reinforcement(int32_t component, std::vector<HudAction>* actions) {
    if (!actions) return;
    if (const auto* entry = draggable_reinforcement(component)) {
        pad_.dragged = entry->unit;
        actions->push_back(begin_reinforcement_action(component, (*table_)[static_cast<size_t>(component)].name, *entry));
    }
}

TacticalHud::ReinforceListToggle TacticalHud::toggle_reinforce_list(bool allowed) {
    // 0x2e5580 [H]: a shown i_main_reinforce is hidden (vf +0x78(1)); a hidden one is shown when the mode allows it.
    if (pad_.open) {
        pad_.open = false;
        return ReinforceListToggle::Closed;
    }
    if (!allowed) return ReinforceListToggle::Refused;
    pad_.open = true;
    return ReinforceListToggle::Opened;
}

void TacticalHud::build_reinforcements(const TacticalHudFrame& f) {
    if (!pad_.open) return;  // #463: the pad is drawn only while the list is open
    std::vector<HudReinforcement> entries;
    if (f.providers.reinforcements) f.providers.reinforcements(entries);
    // #1485 (0x316260 [H]): reinforcement_window_ALT0..4 selects min((n - 1) / 4, 4) rows of 4.
    pad_.alt = entries.empty() ? 0 : std::min<int32_t>(static_cast<int32_t>((entries.size() - 1) / kReinforceColumns), kReinforceRows - 1);
    // #1603: r_close is below the fifth row on i_main_reinforce. Lift it by
    // one row per hidden row (0x316260, docs/re/REINFORCE_UNIT.md).
    if (r_close_ >= 0 && reinforce_shell_ >= 0) {
        const auto close = static_cast<uint32_t>(r_close_);
        if (layout_.placement(close).shell == reinforce_shell_)
            layout_.shift_y(close, 46.0f * static_cast<float>(kReinforceRows - 1 - pad_.alt));
    }
    for (size_t i = 0; i < entries.size() && i < reinforce_component_.size(); ++i) {
        const int32_t ci = reinforce_component_[i];
        if (ci < 0) continue;
        const ComponentPlacement& p = layout_.placement(static_cast<uint32_t>(ci));
        if (!p.placed) continue;
        const HudReinforcement& e = entries[i];
        ButtonRuntime& r = buttons_.state(static_cast<uint32_t>(ci));
        r.hidden = false;
        // Display-only cargo has no command id. Keep its portrait clear of the disabled overlay.
        r.disabled = !e.available && e.unit != 0;
        r.icon_override = e.icon;
        r.unit_frame = true;  // #1603: keep the reserve visible under the rollover corners
        r.text.clear();
        if (e.count > 1) {  // #1483 (0x316260 [H]): a stack of the type's reserves reads L"x%d"; one shows no text
            char buf[16];
            std::snprintf(buf, sizeof buf, "x%u", e.count);
            r.text = ascii32(buf);
        }
        const CommandBarComponent& c = (*table_)[static_cast<size_t>(ci)];
        // #1603: TR's pad Text_Offset (14, -17) places xN below and right of the icon centre.
        const uint32_t layer = layer_of(c, p);
        const Vec2f size = buttons_.draw(dl_, *atlas_, fonts_, canvas_, static_cast<uint32_t>(ci), p.center, p.size,
                                         f.faction_alt, f.time, static_cast<int32_t>(layer) - c.base_layer, HudButtons::Caption::OffsetYUp);
        const Vec2f pad_center = p.size.x > 0 ? p.rect_center : p.center;
        hit(ci, layer, pad_center, size);
        if (!e.group.empty() && fonts_) {  // #645 opt-in group label
            HudTextStyle st;
            st.font = font_of(ci, 6.0f);
            if (st.font >= 0) {
                st.color = Rgba8{220, 220, 220, 255};
                st.outline = true;
                st.align = TextAlign::Center;
                // Stay inside the pad and leave the bottom third for the count.
                const float width = std::max(1.0f, size.x - 4.0f);
                const float height = std::max(1.0f, size.y * 2.0f / 3.0f - 2.0f);
                const float text_height = measure_text_block(*fonts_, canvas_, e.group, width, st).height;
                if (text_height > height) st.scale = height / text_height;
                add_text_block(dl_, layer, HudList::Text, *fonts_, canvas_, e.group,
                               {pad_center.x, pad_center.y + 0.5f * size.y - 2.0f}, width, st);
            }
        }
        pad_.slots.push_back({ci, e});
        ++stats_.reinforcements;
    }
}

}  // namespace alamo::ui
