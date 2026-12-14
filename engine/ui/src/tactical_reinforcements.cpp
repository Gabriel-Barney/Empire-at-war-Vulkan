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

void TacticalHud::press_reinforcement(int32_t component, std::vector<HudAction>* actions) {
    if (!pad_.open || !actions) return;
    for (const ReinforceSlot& slot : pad_.slots) {
        if (slot.component != component || !slot.entry.available) continue;
        const auto& button = (*table_)[static_cast<size_t>(component)];
        if (!data::parse_flag_char(button.raw_value("DRAG_AND_DROP"))) return;
        pad_.dragged = slot.entry.unit;
        actions->push_back(begin_reinforcement_action(component, button.name, slot.entry));
        return;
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
    pad_.slots.clear();
    if (!f.providers.reinforcements || !pad_.open) return;  // #463: the pad is drawn only while the list is open
    std::vector<HudReinforcement> entries;
    f.providers.reinforcements(entries);
    // #1485 (0x316260 [H]): reinforcement_window_ALT0..4 selects min((n - 1) / 4, 4) rows of 4.
    pad_.alt = entries.empty() ? 0 : std::min<int32_t>(static_cast<int32_t>((entries.size() - 1) / kReinforceColumns), kReinforceRows - 1);
    for (size_t i = 0; i < entries.size() && i < reinforce_component_.size(); ++i) {
        const int32_t ci = reinforce_component_[i];
        if (ci < 0) continue;
        const ComponentPlacement& p = layout_.placement(static_cast<uint32_t>(ci));
        if (!p.placed) continue;
        const HudReinforcement& e = entries[i];
        ButtonRuntime& r = buttons_.state(static_cast<uint32_t>(ci));
        r.hidden = false;
        r.disabled = !e.available;
        r.icon_override = e.icon;
        r.text.clear();
        if (e.count > 1) {  // #1483 (0x316260 [H]): a stack of the type's reserves reads L"x%d"; one shows no text
            char buf[16];
            std::snprintf(buf, sizeof buf, "x%u", e.count);
            r.text = ascii32(buf);
        }
        const CommandBarComponent& c = (*table_)[static_cast<size_t>(ci)];
        const Vec2f size = buttons_.draw(dl_, *atlas_, fonts_, canvas_, static_cast<uint32_t>(ci), p.center, p.size,
                                         f.faction_alt, f.time, static_cast<int32_t>(layer_of(c, p)) - c.base_layer);
        hit(ci, layer_of(c, p), p.size.x > 0 ? p.rect_center : p.center, size);
        if (!e.group.empty() && fonts_) {  // #645 the group label under the pad
            HudTextStyle st;
            st.font = font_of(ci, 6.0f);
            if (st.font >= 0) {
                st.color = Rgba8{220, 220, 220, 255};
                st.outline = true;
                st.align = TextAlign::Center;
                const Vec2f at = p.size.x > 0 ? p.rect_center : p.center;
                add_text(dl_, layer_of(c, p), HudList::Text, *fonts_, canvas_, e.group, {at.x, at.y - 0.5f * size.y - 4.0f}, st);
            }
        }
        pad_.slots.push_back({ci, e});
        ++stats_.reinforcements;
    }
}

}  // namespace alamo::ui
