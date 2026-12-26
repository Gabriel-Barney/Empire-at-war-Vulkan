#include "alamo/ui/tactical_hud.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <string>

#include "alamo/ui/hud_font.hpp"
#include "ui_strings.hpp"

namespace alamo::ui {

void show_queue_progress(ButtonRuntime& button, const HudQueueEntry& entry, bool building) {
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
    // 0x31a940 [H]: Tactical_Units fills tqueue05..09 from the bar's middle, Tactical_Upgrades tqueue00..04 from its left end.
    // A place is the entry's position in the player's whole queue. `index` counts only its own builder's, for the cancel.
    std::array<size_t, 2> queued{};
    for (const HudQueueEntry& e : entries) {
        if (e.queue >= queued.size()) continue;
        const size_t place = queued[e.queue]++;
        if (place >= kTacticalQueuePlaces) continue;
        const int32_t ci = queue_component_[place + (e.queue == 0 ? kTacticalQueuePlaces : 0)];
        if (ci < 0) continue;
        const ComponentPlacement& p = layout_.placement(static_cast<uint32_t>(ci));
        if (!p.placed) continue;
        ButtonRuntime& r = buttons_.state(static_cast<uint32_t>(ci));
        r.hidden = false;
        r.icon_override = e.icon;
        r.tint = constants_.right_queue_tint;  // both queues (0x31a940 [H])
        show_queue_progress(r, e, place == 0);
        const CommandBarComponent& c = (*table_)[static_cast<size_t>(ci)];
        const Vec2f size = buttons_.draw(dl_, *atlas_, fonts_, canvas_, static_cast<uint32_t>(ci), p.center, p.size,
                                         f.faction_alt, f.time, static_cast<int32_t>(layer_of(c, p)) - c.base_layer,
                                         HudButtons::Caption::OffsetYUp);
        hit(ci, layer_of(c, p), p.size.x > 0 ? p.rect_center : p.center, size);
        queue_slots_.push_back({ci, e});
        ++stats_.queue_entries;
    }
}

std::optional<TacticalHud::BuildSubject> TacticalHud::build_subject(int32_t component) const {
    for (const BuySlot& b : buy_slots_)
        if (b.component == component)
            return BuildSubject{b.option.type_index, b.option.cost, std::ranges::find(slot_component_, component) != slot_component_.end()};
    for (const QueueSlot& q : queue_slots_)
        if (q.component == component) return BuildSubject{q.entry.type_index, q.entry.cost, false};
    return std::nullopt;
}

// The pad (Blank_Texture_Name per faction) of a place in the selection panel. It has no rollover look: the component has no
// Mouse_Over_Texture_Name, and 0x34e280 draws Lower_Effect_Texture_Name only where the code asks for it [H].
TacticalHud::SlotRect TacticalHud::draw_slot_pad(int32_t component, int32_t faction_alt, Rgba8 tint) {
    const auto ci = static_cast<uint32_t>(component);
    const ComponentPlacement& p = layout_.placement(ci);
    const CommandBarComponent& c = (*table_)[ci];
    const uint32_t layer = layer_of(c, p);
    const std::string* pad =
        c.blank_texture.empty() ? nullptr : &c.blank_texture[std::min<size_t>(static_cast<size_t>(faction_alt), c.blank_texture.size() - 1)];
    Vec2f size = p.size.x > 0 ? p.size : Vec2f{40, 40};
    if (p.size.x <= 0)
        if (const AtlasEntry* e = pad ? atlas_->find(*pad) : nullptr)
            size = {static_cast<float>(e->width) * c.scale, static_cast<float>(e->height) * c.scale};
    if (!pad || !add_atlas_quad(dl_, layer, HudList::Alpha, *atlas_, *pad, p.center, size, 1.0f, tint))
        frame_rect(dl_, layer, p.center, size, kPanelBack, kPanelEdge);
    return {p.center, size, layer};
}

// The icon at its picture's own size x Scale (0x34e280 [H]). [port] A larger picture is fitted to the pad.
void TacticalHud::draw_slot_icon(int32_t component, const SlotRect& at, const std::string& icon, Rgba8 tint) {
    const float scale = (*table_)[static_cast<size_t>(component)].scale;
    if (const AtlasEntry* e = atlas_->find(icon)) {
        const Vec2f size{std::min(static_cast<float>(e->width) * scale, at.size.x), std::min(static_cast<float>(e->height) * scale, at.size.y)};
        add_atlas_quad(dl_, at.layer, HudList::Alpha, *atlas_, icon, at.center, size, 1.0f, tint);
    } else {
        add_atlas_quad(dl_, at.layer, HudList::Alpha, *atlas_, {}, at.center, {}, 1.0f, Rgba8{90, 110, 140, 255},
                       {at.size.x - 10.0f, at.size.y - 10.0f});
    }
}

void TacticalHud::clear_options() {
    for (const BuySlot& b : buy_slots_) buttons_.state(static_cast<uint32_t>(b.component)).disabled = false;
    buy_slots_.clear();
}

// Cost (text2), enabled state and tooltip of an option: Tooltip_Text[0..2] says why it is blocked (queue full / pop cap /
// funds). The type's own card is the encyclopedia pop-up (build_subject).
void TacticalHud::set_option(ButtonRuntime& r, const HudBuildOption& o) const {
    r.disabled = o.block != HudBuildOption::Block::None;
    r.text2 = o.cost >= 0 ? ascii32(std::to_string(o.cost)) : std::u32string();
    switch (o.block) {
        case HudBuildOption::Block::QueueFull: r.tooltip_index = 0; break;
        case HudBuildOption::Block::PopCap: r.tooltip_index = 1; break;
        case HudBuildOption::Block::Funds: r.tooltip_index = 2; break;
        default: r.tooltip_index = -1; break;
    }
}

// #1841, 0x31b590 and 0x309af0 [H]: the options of a builder that is not a build pad take the unit portraits' places, up to
// Tactical_Command_Bar_Buildable_Row_Count. The first two places stay free while the land or space weapon switch shows
// (pb_switch, sl_switch). A blocked option is greyed, but not its price when only the credits are short. There is no queued
// count: the queue shows it. [port] retail shows a structure's garrisoned units instead (0x31b590, garrison state 7); here
// its options win.
void TacticalHud::build_option_row(const TacticalHudFrame& f) {
    builder_ = f.builder;
    const size_t places = std::min(slot_component_.size(), static_cast<size_t>(std::max(0, constants_.tactical_build_buttons)));
    const int32_t space_switch = table_->find("sl_switch");
    const bool weapon = f.bombard.shown || (space_switch >= 0 && !buttons_.state(static_cast<uint32_t>(space_switch)).hidden);
    size_t s = weapon ? 2 : 0;
    for (const HudBuildOption& o : f.build_options) {
        if (s >= places) break;
        const int32_t ci = slot_component_[s++];
        if (ci < 0 || !layout_.placement(static_cast<uint32_t>(ci)).placed) continue;
        ButtonRuntime& r = buttons_.state(static_cast<uint32_t>(ci));
        r.tooltip_text.clear();
        set_option(r, o);
        const Rgba8 tint = r.disabled ? Rgba8{128, 128, 128, 255} : Rgba8{};
        const SlotRect at = draw_slot_pad(ci, 0, tint);  // the pad is not the faction's: its index is the build tab (HUD +0x21ac)
        draw_slot_icon(ci, at, o.icon, tint);
        const CommandBarComponent& c = (*table_)[static_cast<size_t>(ci)];
        HudTextStyle st;
        st.font = fonts_->component_font(c.font_name, c.font_point_size, FontUse::Text, canvas_.font_height());
        const uint8_t price = o.block == HudBuildOption::Block::Funds ? uint8_t{255} : tint.r;
        st.color = {price, price, price, 200};
        st.outline = c.text_outline;
        st.align = TextAlign::Center;
        add_text(dl_, at.layer, HudList::Text, *fonts_, canvas_, r.text2,
                 {at.center.x + c.text_offset2.x, at.center.y + c.text_offset2.y}, st);
        hit(ci, at.layer, at.center, at.size);
        buy_slots_.push_back({ci, o});
        ++stats_.build_options;
    }
}

// The ring of a build pad: Build_00..05 (i_build_buttons.alo bone grid, model units = canvas units) around the pad's
// projected pixel. Text2 = cost (Text_Offset2, Text_Color2 gold), text = queued count (> 1).
void TacticalHud::build_buy_buttons(const TacticalHudFrame& f) {
    for (int32_t ci : buy_component_)
        if (ci >= 0) buttons_.state(static_cast<uint32_t>(ci)).hidden = true;
    if (!f.has_build_anchor || f.builder == commands::kNoObject || f.builder == 0) return;
    builder_ = f.builder;
    static constexpr Vec2f kBone[6] = {{-54.0f, -67.0f}, {-0.5f, -67.0f}, {52.0f, -67.0f},
                                       {-54.0f, -120.0f}, {-0.5f, -120.0f}, {52.0f, -120.0f}};
    static constexpr Vec2f kHit{52.0f, 52.0f};          // bone meshes -25..27 x -30..22
    static constexpr Vec2f kHitOffset{1.0f, -4.0f};     // their centre relative to the bone
    const Vec2f anchor = canvas_.pixel_to_canvas(f.build_anchor_px.x, f.build_anchor_px.y);
    const size_t shown = std::min(buy_component_.size(), static_cast<size_t>(std::max(0, constants_.tactical_build_buttons)));  // #698
    for (size_t i = 0; i < f.build_options.size() && i < shown; ++i) {
        const int32_t ci = buy_component_[i];
        if (ci < 0) continue;
        const HudBuildOption& o = f.build_options[i];
        const auto u = static_cast<uint32_t>(ci);
        ButtonRuntime& r = buttons_.state(u);
        r.hidden = false;
        set_option(r, o);
        r.icon_override = o.icon;
        r.text.clear();
        if (o.queued > 1) {
            char buf[16];
            std::snprintf(buf, sizeof buf, "%u", o.queued);
            r.text = ascii32(buf);
        }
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
