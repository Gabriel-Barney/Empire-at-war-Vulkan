#include "alamo/ui/command_bar.hpp"

#include "alamo/data/values.hpp"
#include "alamo/ui/galactic_hud.hpp"

namespace alamo::ui {

void CommandBar::bind(const ComponentTable& table, const TextureAtlas& atlas, FontCache& fonts, const TextDatabase* text) {
    table_ = &table;
    atlas_ = &atlas;
    fonts_ = &fonts;
    text_ = text;
    buttons_.bind(table);
    buttons_.apply_associated_text(text);
    dynamic_.assign(table.size(), 0);
}

void CommandBar::resize(uint32_t width, uint32_t height) {
    resize_canvas(canvas_, fonts_, width, height);
    if (!table_) return;
    if (mode_ == Mode::Galactic)
        apply_galactic_fallback_layout(*table_, canvas_, layout_);
    else
        apply_tactical_fallback_layout(*table_, canvas_, layout_);
    layout_.update(canvas_, *table_);
}

void CommandBar::clear_frame() {
    dl_.clear();
    hits_.clear();
    shell_vis_.clear();
}

void CommandBar::set_shell(int32_t component, bool visible) {
    if (component < 0) return;
    const auto index = static_cast<uint32_t>(component);
    layout_.set_shell_active(index, visible);
    if (mode_ == Mode::Galactic) shell_vis_.push_back({index, visible});
}

void CommandBar::update_layout() {
    if (!table_) return;
    if (mode_ == Mode::Galactic) {
        // HUD_GAPS §5.2: a Lua GUI_Component_Visibility on a shell (mods only: Thrawn's Revenge shows its Galactic Conquest
        // menu, s_shield_24 and its submenus, this way) overrides the HUD's own choice, as it does for the other components.
        // Without an override (none yet, or a new game: HudButtons::reset_script_state) such a Dialog_Scene shell is its Hidden.
        for (const uint32_t ci : layout_.shells()) {
            if (const ButtonRuntime* r = buttons_.find_state(ci); r && r->script_visible >= 0)
                set_shell(static_cast<int32_t>(ci), r->script_visible == 1);
            else if (ci < table_->size() && data::parse_flag_char((*table_)[ci].raw_value("DIALOG_SCENE")))
                set_shell(static_cast<int32_t>(ci), !(*table_)[ci].hidden);
        }
    }
    layout_.update(canvas_, *table_);
}

uint32_t CommandBar::draw_components(int32_t faction_alt, double time, bool bones_only, int32_t separate_caption) {
    if (!table_) return 0;
    uint32_t count = 0;
    for (uint32_t i = 0; i < table_->size(); ++i) {
        if (dynamic_[i]) continue;
        const CommandBarComponent& c = (*table_)[i];
        if (c.type != ComponentType::Button && c.type != ComponentType::TextButton && c.type != ComponentType::Icon) continue;
        const ComponentPlacement& p = layout_.placement(i);
        if (!p.placed || (bones_only && !p.from_bone)) continue;
        const ButtonRuntime* r = buttons_.find_state(i);
        if (r ? r->hidden : c.hidden) continue;
        const bool has_art = !c.blank_texture.empty() || !c.icon_texture.empty() || !c.icon_alternate_texture.empty() ||
                             (r && (!r->icon_override.empty() || !r->text.empty()));
        if (!has_art && c.tooltip_text.empty()) continue;
        const uint32_t layer = layer_of(c, p);
        const auto caption = static_cast<int32_t>(i) == separate_caption ? HudButtons::Caption::Separate : HudButtons::Caption::Normal;
        Vec2f size = buttons_.draw(dl_, *atlas_, fonts_, canvas_, i, p.center, p.size, faction_alt, time,
                                   static_cast<int32_t>(layer) - c.base_layer, caption);
        if (p.size.x > 0) size = p.size;
        hit(static_cast<int32_t>(i), layer, p.size.x > 0 ? p.rect_center : p.center, size, 0, &p);
        ++count;
    }
    return count;
}

bool CommandBar::draw_tooltip(double time, Vec2f cursor_px, int32_t faction_alt) {
    if (!table_) return false;
    tooltip_.update(buttons_, *table_, tooltip_cfg_, time);
    return fonts_ && tooltip_.draw(dl_, *atlas_, *fonts_, canvas_, *table_, buttons_, text_, cursor_px, faction_alt, tooltip_cfg_);
}

void CommandBar::hit(int32_t component, uint32_t layer, Vec2f center, Vec2f size, uint32_t slot, const ComponentPlacement* from) {
    HudHitBox h = make_hit_box(component, layer, center, size, slot);
    if (mode_ == Mode::Galactic && from && from->from_bone) {
        h.shell = from->shell;
        h.z = from->z;
        h.mesh = from->mesh;
    }
    hits_.push_back(h);
}

Vec2f CommandBar::component_size(uint32_t component, const ComponentPlacement& p) const {
    const Vec2f fallback = mode_ == Mode::Galactic ? Vec2f{40.0f, 40.0f} : Vec2f{};
    return component_art_size((*table_)[component], p, *atlas_, fallback);
}

int32_t CommandBar::font_of(int32_t component, float fallback_points) const {
    if (!fonts_ || (component < 0 && mode_ == Mode::Galactic)) return -1;
    const CommandBarComponent* c = component >= 0 ? &(*table_)[static_cast<size_t>(component)] : nullptr;
    // no component in the data: the port's size for this text
    return fonts_->component_font(c ? std::string_view(c->font_name) : std::string_view(), c ? c->font_point_size : fallback_points,
                                  FontUse::Text, canvas_.font_height());
}

}  // namespace alamo::ui
