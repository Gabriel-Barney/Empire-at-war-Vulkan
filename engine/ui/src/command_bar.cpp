#include "alamo/ui/command_bar.hpp"

#include <algorithm>
#include <string>

#include "alamo/data/values.hpp"
#include "alamo/ui/galactic_hud.hpp"
#include "ui_strings.hpp"

namespace alamo::ui {

void CommandBar::bind(const ComponentTable& table, const TextureAtlas& atlas, FontCache& fonts, const TextDatabase* text) {
    table_ = &table;
    atlas_ = &atlas;
    fonts_ = &fonts;
    text_ = text;
    buttons_.bind(table);
    buttons_.apply_associated_text(text);
    dynamic_.assign(table.size(), 0);
    next_hit_ = static_cast<int32_t>(table.size());
    pause_banner_ = {table.find("pause_shell"), table.find("text_attack"), table.find("attack_button")};
    for (const int32_t i : {pause_banner_.text, pause_banner_.resume})
        if (i >= 0) dynamic_[static_cast<size_t>(i)] = 1;
}

int32_t CommandBar::reserve_component(std::string_view name) {
    const int32_t component = table_->find(name);
    if (component >= 0) dynamic_[static_cast<size_t>(component)] = 1;
    return component;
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

static HudTextStyle text_button_style(const CommandBarComponent& c, int32_t font) {
    HudTextStyle st;
    st.font = font;
    st.color = c.has_text_color ? c.text_color : Rgba8{};
    st.outline = c.text_outline;
    st.emboss = c.text_emboss;
    st.align = TextAlign::Center;
    return st;
}

static const std::string* first_name(const std::vector<std::string>& v) { return v.empty() || v[0].empty() ? nullptr : &v[0]; }

Vec2f CommandBar::text_button_size(int32_t component, std::u32string_view caption) const {
    const CommandBarComponent& c = (*table_)[static_cast<size_t>(component)];
    const HudTextStyle st = text_button_style(c, font_of(component, 6.0f));
    if (st.font < 0) return {};
    const std::string* tex = first_name(c.icon_texture);
    const AtlasEntry* e = tex ? atlas_->find(*tex) : nullptr;
    const TextBlock tb = measure_text_block(*fonts_, canvas_, caption, 0.0f, st);
    return {tb.width, std::max(e ? static_cast<float>(e->height) * c.scale : 0.0f, tb.height)};
}

// [port] the button is its Icon_Texture_Name (Mouse_Over_Texture_Name while hovered, Disabled_Texture_Name while disabled)
// stretched to `size`.
void CommandBar::draw_text_button(int32_t component, std::u32string_view caption, Vec2f center, Vec2f size, bool disabled,
                                  std::optional<Rgba8> color) {
    const CommandBarComponent& c = (*table_)[static_cast<size_t>(component)];
    HudTextStyle st = text_button_style(c, font_of(component, 6.0f));
    if (st.font < 0) return;
    if (color) st.color = *color;
    const std::string* tex = disabled ? first_name(c.disabled_texture) : buttons_.hover() == component ? first_name(c.mouse_over_texture) : nullptr;
    if (!tex) tex = first_name(c.icon_texture);
    const auto layer = static_cast<uint32_t>(std::clamp(c.base_layer, 0, static_cast<int32_t>(kHudLayers) - 1));
    if (tex && atlas_->find(*tex)) add_atlas_quad(dl_, layer, HudList::Alpha, *atlas_, *tex, center, size, 1.0f, Rgba8{});
    add_text(dl_, layer, HudList::Text, *fonts_, canvas_, caption, center, st);
    hit(component, layer, center, size);
}

std::u32string sell_button_text(std::u32string_view sell, std::u32string_view name, int32_t refund) {
    std::u32string t = U" ";
    t += sell;
    t += U' ';
    t += name;
    t += U" ($ ";
    t += ascii32(std::to_string(refund));
    t += U") ";
    return t;
}

// [port: Gabriel, original screenshot] pause_shell stand-in: the i_attack_mode.alo shell is drawn as flat frames -
// a yellow bar at the top centre with TEXT_GAME_PAUSED and the red TEXT_BUTTON_RESUME_GAME button under it. Sizes
// and colours measured from the original at a 1365 x 768 canvas.
// Retail shows it in both modes (0x31f870 [H]), the caption in Battle_Pending_Message_Color.
// #1037: with the pause_shell model loaded and shown (the host's ShellSet), the shell draws the metal
// frame, the yellow bar, the red button and the piping; the texts sit on its text_attack / attack_button bones, the
// button's hit box is the bone's placeholder (else the stand-in size), and a hovered button gets attack_button's
// Mouse_Over_Texture_Name (i_attack_mode_rollover.tga) when the atlas has it. Without the shell, the stand-in below.
bool CommandBar::build_pause_banner(bool shells_loaded) {
    PauseBanner& b = pause_banner_;
    if (!b.shown) return false;
    constexpr uint32_t kLayer = 11;
    const float hh = 0.5f * canvas_.height;
    Vec2f bar_c{0.0f, hh - 17.0f};
    const Vec2f bar_sz{424.0f, 34.0f};
    Vec2f btn_c{6.0f, hh - 55.0f}, btn_sz{168.0f, 26.0f};
    const bool over = b.resume >= 0 && buttons_.hover() == b.resume;
    const ComponentPlacement* pt = b.text >= 0 ? &layout_.placement(static_cast<uint32_t>(b.text)) : nullptr;
    const ComponentPlacement* pb = b.resume >= 0 ? &layout_.placement(static_cast<uint32_t>(b.resume)) : nullptr;
    b.from_shell = shells_loaded && b.shell >= 0 && layout_.shell_active(static_cast<uint32_t>(b.shell)) && pt && pt->placed && pb &&
                   pb->placed;
    if (b.from_shell) {
        bar_c = pt->size.x > 0 ? pt->rect_center : pt->center;
        btn_c = pb->size.x > 0 ? pb->rect_center : pb->center;
        if (pb->size.x > 0 && pb->size.y > 0) btn_sz = pb->size;
        const CommandBarComponent& bc = (*table_)[static_cast<size_t>(b.resume)];
        if (over && !bc.mouse_over_texture.empty())
            add_atlas_quad(dl_, kLayer, HudList::Alpha, *atlas_, bc.mouse_over_texture[0], btn_c, btn_sz, 1.0f, Rgba8{});
    } else {
        const Rgba8 metal{36, 40, 46, 235}, metal_edge{96, 102, 110, 255};
        frame_rect(dl_, kLayer, {bar_c.x, bar_c.y + 2.0f}, {bar_sz.x + 14.0f, bar_sz.y + 10.0f}, metal, metal_edge);
        frame_rect(dl_, kLayer, bar_c, bar_sz, Rgba8{196, 176, 8, 245}, Rgba8{250, 228, 40, 255});
        frame_rect(dl_, kLayer, btn_c, {btn_sz.x + 10.0f, btn_sz.y + 8.0f}, metal, metal_edge);
        frame_rect(dl_, kLayer, btn_c, btn_sz, over ? Rgba8{170, 24, 24, 245} : Rgba8{120, 10, 12, 245}, Rgba8{230, 60, 50, 255});
    }
    HudTextStyle st;
    st.font = font_of(b.text, 9.0f);
    st.align = TextAlign::Center;
    st.color = constants_.battle_pending_color;
    add_text(dl_, kLayer, HudList::Text, *fonts_, canvas_, upper32(text_or_key(text_, "TEXT_GAME_PAUSED")), bar_c, st);
    const CommandBarComponent* rc = b.resume >= 0 ? &(*table_)[static_cast<size_t>(b.resume)] : nullptr;
    st.font = font_of(b.resume, 9.0f);
    st.color = over ? Rgba8{255, 150, 140, 255} : (rc && rc->has_text_color ? rc->text_color : Rgba8{255, 64, 64, 255});
    st.emboss = rc ? rc->text_emboss : true;
    add_text(dl_, kLayer, HudList::Text, *fonts_, canvas_,
             upper32(text_or_key(text_, "TEXT_BUTTON_RESUME_GAME")), btn_c, st);
    if (b.resume >= 0) hit(b.resume, kLayer, btn_c, btn_sz);
    return true;
}

void CommandBar::show_pause_banner(bool shown) {
    pause_banner_.shown = shown;
    set_shell(pause_banner_.shell, shown);
}

}  // namespace alamo::ui
