#include "alamo/ui/ability_palette.hpp"

#include <algorithm>
#include <cmath>

#include "alamo/ui/hud_font.hpp"
#include "alamo/ui/tactical_hud.hpp"
#include "ui_strings.hpp"

namespace alamo::ui {

void AbilityPalette::bind(CommandBar& bar) {
    button_ = bar.reserve_component("cs_ability_button");
    text_ = bar.reserve_component("cs_ability_text");
    button_name_ = button_ < 0 ? "" : bar.components()[static_cast<size_t>(button_)].name;
    for (auto& row : hits_) row = {bar.allocate_hit_id(), bar.allocate_hit_id()};
    rows_.clear();
    hover_ = -1;
    closed_ = false;
}

int32_t AbilityPalette::row_at(int32_t component) const {
    for (size_t i = 0; i < rows_.size(); ++i)
        if (component == hits_[i].icon || component == hits_[i].label) return static_cast<int32_t>(i);
    return -1;
}

void AbilityPalette::update(const RoutedInput& routed, std::span<const HudAbilityButton> selection, bool shift,
                            std::vector<commands::EventData>& out, std::vector<HudAction>* actions) {
    // #296 the ability palette: the row under the cursor, and a click on a row's button or bar. The click is
    // the command bar's ability button click for that ability (0x346ea0 serves the special buttons and the palette's
    // clones alike [M]): left activates or starts targeting, right toggles autofire. Its users are the selection's users of
    // the ability plus the palette's unit (0x31b590 adds the unit to the ability's list while the palette is open [H]).
    hover_ = row_at(routed.hover_component);
    for (const HudPointerEvent& e : routed.hud) {
        const int32_t row = row_at(e.component);
        if (e.kind != HudPointerEvent::Kind::Click || row < 0 || (e.button != Button::Left && e.button != Button::Right)) continue;
        HudAbilityButton a;
        a.ability = rows_[static_cast<size_t>(row)];
        for (const HudAbilityButton& s : selection)
            if (s.ability.ability_type == a.ability.ability_type) a.users = s.users;
        a.users.push_back(unit_);
        std::sort(a.users.begin(), a.users.end());
        a.users.erase(std::unique(a.users.begin(), a.users.end()), a.users.end());
        if (a.ability.enabled) ability_button_click(a, button_, button_name_, e.button, shift, out, actions);
    }
}

// #296 cs_ability_button / cs_ability_text, the tactical special ability palette (docs/re/TACTICAL_COMMANDBAR_COMPONENTS.md
// "Ability palette"; 0x307de0 builds it, 0x2ff5a0 refreshes and closes it [H]). One row per ability of the unit's slots
// 0 and 1 (row 1 only when slot 1 has one): the button with the ability's icon and its recharge dial, and right of it a
// blank bar with the ability's name. Button row 0 sits at the click point + the button's Offset; the bar at + Default_Offset.x;
// row 1 Default_Offset.y lower. Both bars are as wide as the wider name + cs_ability_text's Size.x. Closed (nothing drawn,
// closed()) once the cursor is more than kPaletteReach from row 0's button, or when the unit has no ability.
// [port] a slot is the unit's command-bar button order (group_abilities: ascending ability type), as st_ability_icon
// (#476); the GUI units of 0x261a70 are canvas units [M]; the bar's left edge is at its point (the w / 2 pivot 0x307de0
// gives it) [M]; the row under the cursor draws Mouse_Over_Texture_Name (the hit ids are not components, so HudButtons
// does not track it).
uint32_t AbilityPalette::draw(CommandBar& surface, const HudAbilityPalette& request, const HudProviders& providers,
                              Vec2f cursor_px, uint8_t faction_alt, double time) {
    const auto& canvas = surface.canvas();
    rows_.clear();
    closed_ = false;
    if (request.unit == 0 || button_ < 0 || text_ < 0) return 0;
    if (providers.abilities) {
        SelectedGroup g;
        g.ids = {request.unit};
        providers.abilities(g, rows_);
    }
    if (rows_.size() > hits_.size()) rows_.resize(hits_.size());
    const auto bi = static_cast<uint32_t>(button_), ti = static_cast<uint32_t>(text_);
    const CommandBarComponent& b = surface.components()[bi];
    const CommandBarComponent& t = surface.components()[ti];
    const Vec2f click = canvas.pixel_to_canvas(request.click_px.x, request.click_px.y);
    const Vec2f anchor{click.x + b.offset.x, click.y + b.offset.y};
    const Vec2f cursor = canvas.pixel_to_canvas(cursor_px.x, cursor_px.y);
    if (rows_.empty() || std::hypot(cursor.x - anchor.x, cursor.y - anchor.y) > kPaletteReach) {
        rows_.clear();
        closed_ = true;
        return 0;
    }
    unit_ = request.unit;
    // 0x34c050: Default_Offset_Widescreen replaces Default_Offset at an aspect of 1.75 or more when it is set.
    const Vec2f step = b.has_default_offset_widescreen && canvas.height > 0.0f && canvas.width / canvas.height >= 1.75f
                           ? b.default_offset_widescreen
                           : b.default_offset;
    HudTextStyle st = button_text_style(t, surface.fonts(), canvas);
    st.align = TextAlign::Left;
    std::vector<std::u32string> names;
    float w = 0.0f;
    for (const HudAbility& a : rows_) {
        names.push_back(a.name_key.empty() ? std::u32string() : text_or_key(surface.text_database(), a.name_key.c_str()));
        if (st.font >= 0) w = std::max(w, measure_text_block(surface.fonts(), canvas, names.back(), 0.0f, st).width);
    }
    w += t.has_size ? t.size.x : 0.0f;
    const auto first = [](const std::vector<std::string>& v) -> const std::string* {
        return v.empty() || v[0].empty() ? nullptr : &v[0];
    };
    const auto layer_b = static_cast<uint32_t>(std::clamp(b.base_layer, 0, static_cast<int32_t>(kHudLayers) - 1));
    const auto layer_t = static_cast<uint32_t>(std::clamp(t.base_layer, 0, static_cast<int32_t>(kHudLayers) - 1));
    ButtonRuntime& r = surface.buttons().state(bi);
    const ButtonRuntime keep = r;
    for (size_t row = 0; row < rows_.size(); ++row) {
        const HudAbility& a = rows_[row];
        const bool over = hover_ == static_cast<int32_t>(row);
        const Vec2f at{anchor.x, anchor.y + static_cast<float>(row) * step.y};
        // The name bar: Icon_Texture_Name (Mouse_Over_Texture_Name under the cursor) stretched to w, left edge at its point.
        const std::string* tex = over ? first(t.mouse_over_texture) : nullptr;
        if (!tex) tex = first(t.icon_texture);
        const AtlasEntry* e = tex ? surface.atlas().find(*tex) : nullptr;
        const Vec2f bar_size{w, e ? static_cast<float>(e->height) * t.scale : 0.0f};
        const Vec2f bar{at.x + step.x + 0.5f * w, at.y};
        if (e) add_atlas_quad(surface.drawing(), layer_t, HudList::Alpha, surface.atlas(), *tex, bar, bar_size, 1.0f, Rgba8{});
        if (st.font >= 0 && !names[row].empty())
            add_text(surface.drawing(), layer_t, HudList::Text, surface.fonts(), canvas, names[row],
                     {at.x + step.x + t.text_offset.x, at.y - t.text_offset.y}, st);
        surface.hit(hits_[row].label, layer_t, bar, bar_size);
        // The button: the ability's icon, its recharge dial while it recharges, the selected look while it is active.
        r = keep;
        r.hidden = false;
        r.disabled = !a.enabled;
        r.selected = a.active;
        r.icon_override = a.icon;
        r.build_fill = a.recharge < 1.0f ? std::clamp(a.recharge, 0.0f, 1.0f) * 100.0f : -1.0f;
        r.overlay = a.autofire;
        const Vec2f size = surface.buttons().draw(surface.drawing(), surface.atlas(), &surface.fonts(), canvas, bi, at, {}, faction_alt, time, 0);
        if (over)
            if (const std::string* mo = first(b.mouse_over_texture))
                add_atlas_quad(surface.drawing(), layer_b, HudList::Alpha, surface.atlas(), *mo, at, {}, b.scale, Rgba8{});
        surface.hit(hits_[row].icon, layer_b, at, size);
    }
    r = keep;
    r.hidden = true;  // the component itself is only drawn as these rows
    return static_cast<uint32_t>(rows_.size());
}

}  // namespace alamo::ui
