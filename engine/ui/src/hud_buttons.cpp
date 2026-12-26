#include "alamo/ui/hud_buttons.hpp"

#include <algorithm>
#include <cmath>

#include "alamo/data/values.hpp"
#include "alamo/data/xml.hpp"
#include "alamo/data/xml_values.hpp"
#include "alamo/ui/gui_dialog.hpp"
#include "alamo/ui/hud_action.hpp"
#include "alamo/ui/hud_font.hpp"
#include "ui_strings.hpp"

namespace alamo::ui {

namespace {

constexpr Vec2f kFallbackButton{32, 32};

const std::string* pick(const std::vector<std::string>& v, int32_t i) {
    if (v.empty()) return nullptr;
    const auto n = static_cast<int32_t>(v.size());
    return &v[static_cast<size_t>(std::clamp(i, 0, n - 1))];
}

Vec2f offset_down(Vec2f c, Vec2f off) { return {c.x + off.x, c.y - off.y}; }  // Default primary and all secondary captions

// A text with line breaks on a component without Max_Text_Width. Retail draws such a text as clones of the component,
// one per line (0x34b350), each at render offset (0, k x line height) (0x2e4260, the sabotage description 0x3c82f0 [H]).
// The draw position update adds that offset only when the component sets Offset_Render (0x34e280 / 0x34f1b0 [H]), so
// without it every line lands on the first. Line k's centre is k line heights below `at` (the first line's centre).
void add_text_lines(HudDrawList& dl, uint32_t layer, FontCache& fonts, const HudCanvas& canvas, const CommandBarComponent& c,
                    std::u32string_view text, Vec2f at, const HudTextStyle& st) {
    if (st.font < 0) return;
    const float s = st.scale > 0.0f ? st.scale : 1.0f;
    const float lh = static_cast<float>(fonts.metrics(st.font).line_height) * canvas.units_per_pixel_y * s;
    size_t k = 0, from = 0;
    while (from <= text.size()) {
        size_t end = text.find(U'\n', from);
        if (end == std::u32string_view::npos) end = text.size();
        const std::u32string_view line = text.substr(from, end - from);
        const float dy = c.offset_render ? static_cast<float>(k) * lh : 0.0f;
        if (!line.empty()) add_text(dl, layer, HudList::Text, fonts, canvas, line, {at.x, at.y - dy}, st);
        ++k;
        from = end + 1;
    }
}
// #1136: the art offsets (Icon_ / Mouse_Over_ / Disabled_ / Lower_Effect_ / Upper_Effect_ / Overlay_ / Build_Dial_Offset)
// are +Y up, the bone frame: b_space_tab (0 -26) and b_planet_tab (0 32) meet between their bones [H].
Vec2f offset_up(Vec2f c, Vec2f off) { return {c.x + off.x, c.y + off.y}; }

Vec2f atlas_size(const TextureAtlas& atlas, const std::string* tex) {
    const AtlasEntry* e = tex && !tex->empty() ? atlas.find(*tex) : nullptr;
    return e ? Vec2f{static_cast<float>(e->width), static_cast<float>(e->height)} : Vec2f{};
}

Rgba8 with_alpha(Rgba8 c, float a) {
    c.a = static_cast<uint8_t>(std::lround(std::clamp(a, 0.0f, 1.0f) * static_cast<float>(c.a)));
    return c;
}

Rgba8 mul(Rgba8 a, Rgba8 b) {
    auto m = [](uint8_t x, uint8_t y) { return static_cast<uint8_t>((static_cast<uint32_t>(x) * y + 127u) / 255u); };
    return {m(a.r, b.r), m(a.g, b.g), m(a.b, b.b), m(a.a, b.a)};
}

// FoC's 24 x 37 pressed button still shows two arrows. Keep its bevel and fit three copies
// of the left arrow (pixels [4,12) x [9,28)) into the original 16-pixel-wide symbol.
void draw_fast_arrows(HudDrawList& dl, uint32_t layer, const TextureAtlas& atlas, const AtlasEntry& art,
                      Vec2f center, float scale, Rgba8 tint) {
    const float w = static_cast<float>(atlas.texture_width), h = static_cast<float>(atlas.texture_height);
    if (w <= 0 || h <= 0) return;
    HudQuad arrow;
    arrow.page = kHudPageAtlas;
    arrow.color = tint;
    arrow.base_mip_only = true;
    const float x = static_cast<float>(art.x), y = static_cast<float>(art.y);
    arrow.uv0 = {(x + 4) / w, (y + 9) / h};
    arrow.uv1 = {(x + 12) / w, (y + 28) / h};
    const float step = 16.0f * scale / 3;
    for (int i = 0; i < 3; ++i) {
        const float left = center.x - 8 * scale + static_cast<float>(i) * step;
        arrow.min = {left, center.y - 9.5f * scale};
        arrow.max = {left + step, center.y + 9.5f * scale};
        dl.add(layer, HudList::Alpha, arrow);
    }
}

}  // namespace

HudTextStyle button_text_style(const CommandBarComponent& c, FontCache& fonts, const HudCanvas& canvas) {
    HudTextStyle st;
    // Retail's component init (0x3492e0 [H]) keeps Scale (field 0x398) on the instance and measures and draws the text
    // with it (0x34c8e0), so a Font_Point_Size 24 label at Scale 0.4 shows at about 10 pt (Thrawn's Revenge's GC menu).
    // [port] A sized font is rasterised at the scaled size, so it stays sharp; an unsized one is drawn scaled.
    const float scale = c.scale > 0.0f ? c.scale : 1.0f;
    const bool sized = c.font_point_size > 0.0f;
    st.font = fonts.component_font(c.font_name, sized ? c.font_point_size * scale : c.font_point_size, FontUse::Button,
                                   canvas.font_height());
    if (!sized) st.scale = scale;
    st.color = c.has_text_color ? c.text_color : Rgba8{};
    st.outline = c.text_outline;
    st.emboss = c.text_emboss;
    st.align = c.left_justified ? TextAlign::Left : c.right_justified ? TextAlign::Right : TextAlign::Center;
    return st;
}

float blink_alpha(const CommandBarComponent& c, double start, double now) {
    if (start < 0.0) return 1.0f;
    const double t = now - start;
    const double duration = c.blink_duration > 0.0f ? static_cast<double>(c.blink_duration) : 3.0;
    if (t < 0.0 || (duration < 65536.0 && t > duration)) return 1.0f;
    const double half = c.blink_rate > 0.0f ? static_cast<double>(c.blink_rate) : 0.25;
    if (c.blink_fade) {
        constexpr double kPi = 3.14159265358979323846;
        return static_cast<float>(0.5 + 0.5 * std::cos(t / half * kPi));
    }
    return (static_cast<int64_t>(std::floor(t / half)) % 2) == 0 ? 1.0f : 0.0f;
}

const ButtonRuntime* HudButtons::find_state(uint32_t component) const {
    const auto it = runtime_.find(component);
    return it == runtime_.end() ? nullptr : &it->second;
}

void HudButtons::apply_associated_text(const TextDatabase* text) {
    if (!table_) return;
    for (size_t i = 0; i < table_->size(); ++i) {
        // ledger: consumes CommandBarComponent.Associated_Text
        const std::string_view key = (*table_)[i].raw_value("Associated_Text");
        if (key.empty()) continue;
        const std::u16string* s = text ? text->find(key) : nullptr;
        state(static_cast<uint32_t>(i)).text = s ? gui_unescape(utf16_to_utf32(*s)) : utf8_to_utf32(key);
    }
}

void HudButtons::reset_script_state() {
    for (auto& [component, r] : runtime_) {
        const CommandBarComponent* c = table_ && component < table_->size() ? &(*table_)[component] : nullptr;
        if (r.script_visible >= 0) r.hidden = c && c->hidden;
        if (r.script_enabled >= 0) r.disabled = c && c->disabled;
        r.script_visible = r.script_enabled = -1;
        r.flash = false;
        r.blink_start = -1.0;
    }
}

ButtonRuntime& HudButtons::state(uint32_t component) {
    auto it = runtime_.find(component);
    if (it == runtime_.end()) {
        ButtonRuntime r;
        if (table_ && component < table_->size()) {
            r.hidden = (*table_)[component].hidden;
            r.disabled = (*table_)[component].disabled;
        }
        it = runtime_.emplace(component, std::move(r)).first;
    }
    return it->second;
}

void HudButtons::update(int32_t hover, std::span<const HudPointerEvent> events, bool shift, bool ctrl, double now,
                        std::vector<ButtonClick>& clicks) {
    auto usable = [&](int32_t c) {
        if (c < 0 || !table_ || static_cast<size_t>(c) >= table_->size()) return false;
        const ButtonRuntime* r = find_state(static_cast<uint32_t>(c));
        return !(r ? r->hidden : (*table_)[static_cast<size_t>(c)].hidden);
    };
    auto enabled = [&](int32_t c) {
        const ButtonRuntime* r = find_state(static_cast<uint32_t>(c));
        return !(r ? r->disabled : (*table_)[static_cast<size_t>(c)].disabled);
    };
    if (!usable(hover)) hover = -1;
    if (hover != hover_) {
        hover_ = hover;
        hover_since_ = now;
        if (hover >= 0 && sfx_) {
            const CommandBarComponent& c = (*table_)[static_cast<size_t>(hover)];
            if (!c.mouse_over_sfx.empty()) sfx_(c.mouse_over_sfx, hover);
        }
    }
    for (const HudPointerEvent& e : events) {
        if (e.kind == HudPointerEvent::Kind::Press && e.button == Button::Left) pressed_ = usable(e.component) ? e.component : -1;
        if (e.kind == HudPointerEvent::Kind::Release && e.button == Button::Left) pressed_ = -1;
        if (e.kind != HudPointerEvent::Kind::Click || !usable(e.component)) continue;
        if (!enabled(e.component)) continue;
        const CommandBarComponent& c = (*table_)[static_cast<size_t>(e.component)];
        if (e.button == Button::Left) {
            if (!is_fast_forward_button(c.name)) {
                if (c.toggle) {
                    ButtonRuntime& r = runtime_[static_cast<uint32_t>(e.component)];
                    r.selected = !r.selected;
                } else if (c.tab && !c.group.empty()) {
                    select_tab(static_cast<uint32_t>(e.component));
                }
            }
            if (sfx_ && !c.click_sfx.empty()) sfx_(c.click_sfx, e.component);
        } else if (e.button == Button::Right) {
            if (sfx_ && !c.right_click_sfx.empty()) sfx_(c.right_click_sfx, e.component);
        }
        ButtonClick k;
        k.component = e.component;
        k.button = e.button;
        k.shift = shift;
        k.ctrl = ctrl;
        k.x = e.x;
        k.y = e.y;
        clicks.push_back(k);
    }
}

// A Tab component of a Group (TR's GC menu: Difficulty_Select, Era_Select, Faction_Select, Map_Select) is selected by
// its click, a FORCE_CLICK_GUI included, and the group's other tabs are cleared: retail draws the clicked one with its
// Selected_Texture_Name [M: from the retail TR capture; the reader of the Tab flag is not traced]. [port] Only groups
// with two or more tabs: a lone tab (FoC's b_filters0..3, one group each) is left to its host.
void HudButtons::select_tab(uint32_t component) {
    if (!table_ || component >= table_->size()) return;
    const CommandBarComponent& c = (*table_)[component];
    size_t members = 0;
    for (size_t k = 0; k < table_->size(); ++k) members += (*table_)[k].tab && (*table_)[k].group == c.group ? 1 : 0;
    if (members < 2) return;
    for (size_t k = 0; k < table_->size(); ++k) {
        const CommandBarComponent& o = (*table_)[k];
        if (!o.tab || o.group != c.group) continue;
        if (k == component) state(component).selected = true;
        else if (const auto it = runtime_.find(static_cast<uint32_t>(k)); it != runtime_.end()) it->second.selected = false;
    }
}

ButtonVisual HudButtons::visual(uint32_t component) const {
    const ButtonRuntime* r = find_state(component);
    const CommandBarComponent* c = table_ && component < table_->size() ? &(*table_)[component] : nullptr;
    if (r ? r->disabled : c && c->disabled) return ButtonVisual::Disabled;
    const auto id = static_cast<int32_t>(component);
    const bool speed_button = c && is_fast_forward_button(c->name);
    // Pressed uses the same art as Selected. A held click has not changed the speed yet.
    if (!speed_button && pressed_ == id && hover_ == id) return ButtonVisual::Pressed;
    if (speed_button ? fast_forward_ : r && r->selected) return ButtonVisual::Selected;
    return hover_ == id ? ButtonVisual::MouseOver : ButtonVisual::Normal;
}

void collect_story_gui_clicks(std::span<const HudPointerEvent> events, const ComponentTable& table,
                              const HudButtons& buttons, std::vector<std::string_view>& out) {
    for (const HudPointerEvent& e : events) {
        if (e.forced || e.kind != HudPointerEvent::Kind::Click || e.button != Button::Left || e.component < 0) continue;
        const auto idx = static_cast<size_t>(e.component);
        if (idx >= table.size() || buttons.visual(static_cast<uint32_t>(idx)) == ButtonVisual::Disabled) continue;
        out.push_back(table[idx].name);
    }
}

namespace {
// A raw Yes / True / 1 flag (fields CommandBarComponent does not model).
bool raw_flag(const CommandBarComponent& c, std::string_view upper_tag) {
    const std::string_view v = c.raw_value(upper_tag);
    return data::parse_flag_char(v);
}
}  // namespace

TextBlock HudButtons::fitted_line(HudDrawList& dl, uint32_t layer, FontCache& fonts, const HudCanvas& canvas,
                                  std::u32string_view text, Vec2f center, float max_width, HudTextStyle style) {
    style.align = TextAlign::Center;
    style.width_scale = fit_width_scale(measure_text_block(fonts, canvas, text, 0.0f, style).width, max_width);
    const TextBlock extent = measure_text_block(fonts, canvas, text, 0.0f, style);
    return add_text_block(dl, layer, HudList::Text, fonts, canvas, text,
                          {center.x, center.y + 0.5f * extent.height}, 0.0f, style);
}

Vec2f HudButtons::draw(HudDrawList& dl, const TextureAtlas& atlas, FontCache* fonts, const HudCanvas& canvas,
                       uint32_t component, Vec2f center, Vec2f size, int32_t faction_alt, double now, int32_t layer_bias,
                       Caption caption) const {
    if (!table_ || component >= table_->size()) return {};
    const CommandBarComponent& c = (*table_)[component];
    ButtonRuntime def;
    def.hidden = c.hidden;
    def.disabled = c.disabled;
    const ButtonRuntime* rp = find_state(component);
    const ButtonRuntime& r = rp ? *rp : def;
    if (r.hidden) return {};
    const uint32_t layer = static_cast<uint32_t>(std::clamp(c.base_layer + layer_bias, 0, static_cast<int32_t>(kHudLayers) - 1));
    const int32_t alt = r.alt >= 0 ? r.alt : faction_alt;
    const ButtonVisual vis = visual(component);
    const float blink = blink_alpha(c, r.blink_start, now);
    const Rgba8 base = mul(c.has_color ? c.color : Rgba8{}, with_alpha(r.tint, blink));
    // #767 Scale_Duration (0x34ff70 [H]): a running scale-up draws at Scale x elapsed / Scale_Duration (FoC 0.125 s).
    float sc = c.scale * r.draw_scale;
    if (r.scale_up_start >= 0.0)
        if (const float dur = data::parse_float_or(c.raw_value("SCALE_DURATION"), 0.0f); dur > 0.0f)
            sc *= static_cast<float>(std::clamp((now - r.scale_up_start) / static_cast<double>(dur), 0.0, 1.0));

    const std::string* blank = r.no_blank ? nullptr : pick(c.blank_texture, alt);
    std::string icon_name = r.icon_override;
    if (icon_name.empty() && !r.no_data_icon) {
        if (const std::string* i = pick(c.icon_texture, 0)) icon_name = *i;
        else if (const std::string* ia = pick(c.icon_alternate_texture, alt)) icon_name = *ia;
    }
    Vec2f box = size;
    if (box.x <= 0 || box.y <= 0) box = atlas_size(atlas, blank);
    if (box.x <= 0 || box.y <= 0) box = atlas_size(atlas, icon_name.empty() ? nullptr : &icon_name);
    if (box.x <= 0 || box.y <= 0) box = kFallbackButton;
    box = {box.x * (size.x > 0 ? 1.0f : sc), box.y * (size.y > 0 ? 1.0f : sc)};
    // #1136 Swap_Texture (b_space_tab / b_planet_tab): each tab's icon is a picture of both tabs, drawn in one place, so a
    // selected Swap_Texture button with no Selected_Texture_Name draws no icon and the other tab's picture shows [M: the
    // retail captures show the unselected tab's picture; the reader is not traced].
    if (r.selected && c.selected_texture.empty() && raw_flag(c, "SWAP_TEXTURE")) icon_name.clear();

    // Lower effect.
    if (r.lower_effect)
        if (const std::string* le = pick(c.lower_effect_texture, 0))
            add_atlas_quad(dl, layer, c.lower_effect_additive ? HudList::Additive : HudList::Alpha, atlas, *le,
                           offset_up(center, c.lower_effect_offset), {}, sc, base);
    // Background.
    if (blank) add_atlas_quad(dl, layer, HudList::Alpha, atlas, *blank, center, {}, sc, base);
    // State texture: replaces the icon when it is a full-art variant (same atlas size), else a frame on top.
    const std::vector<std::string>* state_list = nullptr;
    Vec2f state_off{};
    switch (vis) {
        case ButtonVisual::Disabled:
            if (r.disabled_keeps_icon) break;  // #1097: the icon stays, under the runtime tint
            state_list = &c.disabled_texture;
            state_off = c.disabled_offset;
            break;
        case ButtonVisual::Pressed:
        case ButtonVisual::Selected: state_list = &c.selected_texture; break;
        case ButtonVisual::MouseOver:
            state_list = &c.mouse_over_texture;
            state_off = c.mouse_over_offset;
            break;
        case ButtonVisual::Normal: break;
    }
    const std::string* state_tex = state_list ? pick(*state_list, alt) : nullptr;
    const Vec2f icon_sz = atlas_size(atlas, icon_name.empty() ? nullptr : &icon_name);
    const Vec2f state_sz = atlas_size(atlas, state_tex);
    // #1601: some atlases mark even black-backed unit frames as having alpha.
    // Keep the portrait under the organiser and reserve pad corners.
    const bool frame = r.unit_frame && vis != ButtonVisual::Disabled;
    const AtlasEntry* state_entry = state_tex ? atlas.find(*state_tex) : nullptr;
    const bool state_opaque = state_entry && !state_entry->alpha;
    const bool replaces = !frame && state_tex && icon_sz.x > 0 && state_sz.x == icon_sz.x && state_sz.y == icon_sz.y &&
                          !(state_opaque && !r.icon_override.empty());
    Rgba8 icon_col = base;
    if (vis == ButtonVisual::Disabled && c.disabled_darken) icon_col = mul(icon_col, Rgba8{128, 128, 128, 255});
    const Vec2f icon_at = offset_up(center, c.icon_offset);
    // Can_Animate: the current frame replaces the icon, or goes over it (Animate_Upper_Effect).
    const int32_t af = c.can_animate && r.anim_start >= 0.0
                           ? anim_frame(c, r.anim_start, now, c.icon_alternate_texture.size(), r.anim_loop || c.loop_anim)
                           : -1;
    const std::string* frame_tex = af >= 0 ? &c.icon_alternate_texture[static_cast<size_t>(af)] : nullptr;
    const bool upper_frame = frame_tex && raw_flag(c, "ANIMATE_UPPER_EFFECT");
    if (frame_tex && !upper_frame && r.icon_override.empty()) icon_name = *frame_tex;
    // #767 Cross_Fade (0x352d80 / 0x350360 [H]): when the icon changes, the old one fades out and the new one in over
    // 0.1 s. [M] on the alpha byte (retail fades the alpha or the colour channels).
    float icon_fade = 1.0f;
    if (raw_flag(c, "CROSS_FADE")) {
        IconFade& fd = fades_[component];
        if (fd.last != icon_name) {
            if (!fd.last.empty()) {
                fd.from = fd.last;
                fd.start = now;
            }
            fd.last = icon_name;
        }
        if (fd.start >= 0.0) {
            const double t = (now - fd.start) / kCrossFadeSeconds;
            if (t >= 1.0 || t < 0.0) {
                fd.start = -1.0;
            } else {
                icon_fade = static_cast<float>(t);
                if (!fd.from.empty() && !replaces)
                    add_atlas_quad(dl, layer, HudList::Alpha, atlas, fd.from, icon_at, {}, sc * r.icon_scale,
                                   with_alpha(icon_col, 1.0f - icon_fade));
            }
        }
    }
    if (!icon_name.empty() && !replaces)
        add_atlas_quad(dl, layer, HudList::Alpha, atlas, icon_name, icon_at, {}, sc * r.icon_scale, with_alpha(icon_col, icon_fade));
    if (frame_tex && upper_frame) add_atlas_quad(dl, layer, HudList::Alpha, atlas, *frame_tex, icon_at, {}, sc, base);
    // #1468: retail's draw (0x34e280 [H]) queues the Selected_Texture_Name in blend mode Selected_Alpha + 1, or 2 under
    // Swap_Texture (mode 1 additive, 2 alpha: the icon's own mode is 2, or 1 under Draw_Additive). So a selected frame
    // without Selected_Alpha glows: TR's GC-menu disabled_era_NN / disabled_faction_NN red bars (i_button_disabled_rect).
    const bool selected_additive = (vis == ButtonVisual::Selected || vis == ButtonVisual::Pressed) && c.selected_additive();
    const HudList state_list_kind = (frame || state_opaque || selected_additive) && !replaces ? HudList::Additive : HudList::Alpha;
    if (state_tex)
        add_atlas_quad(dl, layer, state_list_kind, atlas, *state_tex,
                       replaces ? icon_at : offset_up(center, state_off), {}, sc, base);
    if (vis == ButtonVisual::Selected && atlas.base_command_bar && is_fast_forward_button(c.name) &&
        state_entry && state_entry->width == 24 && state_entry->height == 37)
        draw_fast_arrows(dl, layer, atlas, *state_entry, replaces ? icon_at : center, sc, base);
    // Flash.
    if (r.flash)
        if (const std::string* fl = pick(c.flash_texture, alt))
            if ((static_cast<int64_t>(std::floor(now / 0.25)) % 2) == 0)
                add_atlas_quad(dl, layer, HudList::Alpha, atlas, *fl, center, {}, sc, base);
    // Build / recharge dials (radial wipe lists). cu9h t03 (CU9H_T02_BOMBING_HUD_RUN item 1b): a dial at value v leaves the
    // first v % clockwise from 12 o'clock uncovered and draws the texture over the rest, so the wipe gets 100 - v (v = 100:
    // nothing drawn). 0x34e280 [H]: both are drawn additively (list mode 1), and the button's tint (0x351750) leaves them alone.
    // The art is a glow of low alpha, which alpha blending hides (#1842). 0x3515d0 cuts v to whole per cent.
    const auto dial = [&](float value, const std::string& texture, Vec2f offset) {
        if (value < 0.0f) return;
        add_atlas_quad(dl, layer, HudList::Additive, atlas, texture, offset_up(center, offset), {}, sc, Rgba8{}, {},
                       100.0f - std::floor(std::min(value, 100.0f)));
    };
    if (const std::string* bt = pick(c.build_texture, 0)) {
        dial(r.build_fill, *bt, c.build_dial_offset);
        dial(r.build_fill2, *bt, c.build_dial2_offset);
    }
    if (r.overlay)
        if (const std::string* ov = pick(c.overlay_texture, 0))
            add_atlas_quad(dl, layer, HudList::Alpha, atlas, *ov, offset_up(center, c.overlay_offset), {}, sc, base);
    if (r.overlay2)
        if (const std::string* ov = pick(c.overlay2_texture, 0))
            add_atlas_quad(dl, layer, HudList::Alpha, atlas, *ov, offset_up(center, c.overlay2_offset), {}, sc, base);
    if (r.upper_effect)
        if (const std::string* ue = pick(c.upper_effect_texture, 0))
            add_atlas_quad(dl, layer, HudList::Alpha, atlas, *ue, offset_up(center, c.upper_effect_offset), {}, sc, base);
    // Text.
    if (fonts && (!r.text.empty() || !r.text2.empty())) {
        HudTextStyle st = button_text_style(c, *fonts, canvas);
        st.color = with_alpha(r.text_color_set ? r.text_color : st.color, blink);
        st.width_scale = r.text_width_scale;  // #75 t04
        if (caption != Caption::Separate && !r.text.empty()) {
            const Vec2f at = caption == Caption::OffsetYUp ? offset_up(center, c.text_offset) : offset_down(center, c.text_offset);
            if (c.max_text_width > 0.0f)
                add_text_block(dl, layer, HudList::Text, *fonts, canvas, r.text, at, c.max_text_width, st);
            else if (r.text.find(U'\n') != std::u32string::npos)
                add_text_lines(dl, layer, *fonts, canvas, c, r.text, at, st);
            else
                add_text(dl, layer, HudList::Text, *fonts, canvas, r.text, at, st);
        }
        if (!r.text2.empty()) {
            HudTextStyle st2 = st;
            if (c.has_text_color2) st2.color = with_alpha(c.text_color2, blink);
            add_text(dl, layer, HudList::Text, *fonts, canvas, r.text2, offset_down(center, c.text_offset2), st2);
        }
    }
    return box;
}

int32_t anim_frame(const CommandBarComponent& c, double start, double now, size_t frames, bool loop) {
    if (frames == 0 || start < 0.0 || now < start) return frames && start >= 0.0 ? 0 : -1;
    const double fps = c.anim_fps > 0.0f ? static_cast<double>(c.anim_fps) : 10.0;
    const auto k = static_cast<int64_t>(std::floor((now - start) * fps));
    const auto n = static_cast<int64_t>(frames);
    const bool ping = n > 1 && raw_flag(c, "ANIMATE_BACK");
    const int64_t period = ping ? 2 * n - 2 : n;
    if (!loop && k >= period) return -1;
    const int64_t i = k % period;
    return static_cast<int32_t>(ping && i >= n ? period - i : i);
}

void HudButtons::play_anim(uint32_t component, double now, bool loop, std::string name) {
    ButtonRuntime& r = state(component);
    r.anim = std::move(name);
    r.anim_loop = loop;
    r.anim_start = now;
}

void HudButtons::stop_anim(uint32_t component) {
    ButtonRuntime& r = state(component);
    r.anim.clear();
    r.anim_loop = false;
    r.anim_start = -1.0;
}

TooltipConfig tooltip_config_from(const data::XmlNode& root) {
    TooltipConfig cfg;
    auto ms = [&](std::string_view tag, double& out) {
        const std::string_view t = root.child_text(tag);
        if (!t.empty()) out = static_cast<double>(data::parse_float_or(t, static_cast<float>(out * 1000.0))) / 1000.0;
    };
    ms("Tooltip_Delay", cfg.delay);
    ms("Encyclopedia_Delay", cfg.encyclopedia_delay);
    ms("Long_Encyclopedia_Delay", cfg.long_encyclopedia_delay);
    if (const std::string_view t = root.child_text("Encyclopedia_Fade_Rate"); !t.empty())
        cfg.encyclopedia_fade_rate = data::parse_float_or(t, cfg.encyclopedia_fade_rate);
    if (const std::string_view t = root.child_text("Encyclopedia_Min_Display_Time"); !t.empty())
        cfg.encyclopedia_min_display =
            static_cast<double>(data::parse_float_or(t, static_cast<float>(cfg.encyclopedia_min_display)));
    // the encyclopedia pop-up layout (HUD_GAPS §2.2).
    const auto num = [&root](std::string_view tag, float& out) {
        if (const std::string_view t = root.child_text(tag); !t.empty()) out = data::parse_float_or(t, out);
    };
    num("Encyclopedia_Population_Offset", cfg.enc_population_x);
    num("Encyclopedia_Name_Offset", cfg.enc_name_x);
    num("Encyclopedia_Cost_Offset", cfg.enc_cost_x);
    num("Encyclopedia_Icon_X_Offset", cfg.enc_icon_x);
    num("Encyclopedia_Icon_Y_Offset", cfg.enc_icon_y);
    num("Encyclopedia_Class_Y_Offset", cfg.enc_class_y);
    // ledger: consumes GameConstants.Droid_Encyclopedia_Offset
    if (float d[2] = {0.0f, 0.0f}; data::parse_floats(root.child_text("Droid_Encyclopedia_Offset"), d, 2) == 2)
        cfg.droid_encyclopedia_offset = {d[0], d[1]};
    return cfg;
}

bool parse_rgba8(std::string_view text, Rgba8& out) {
    float v[4] = {0.0f, 0.0f, 0.0f, 255.0f};
    if (data::parse_floats(text, v, 4) < 3) return false;
    const auto byte = [](float f) { return static_cast<uint8_t>(std::clamp(std::lround(f), 0L, 255L)); };
    out = Rgba8{byte(v[0]), byte(v[1]), byte(v[2]), byte(v[3])};
    return true;
}

// FIXPASS_GALACTIC §4.2 (capture C2): both command bars anchor the movie at its bottom-left corner.
bool draw_advisor_movie(HudDrawList& dl, const ComponentTable& table, const HudLayout& layout, int32_t component,
                        const AdvisorMovieFrame& movie, const HudConstants& constants) {
    if (component < 0 || movie.page < 0 || movie.page >= static_cast<int32_t>(kHudPageCount)) return false;
    const auto index = static_cast<uint32_t>(component);
    const ComponentPlacement& p = layout.placement(index);
    if (!p.placed) return false;
    const CommandBarComponent& c = table[index];
    const Vec2f size = c.size.x > 0 && c.size.y > 0 ? c.size : Vec2f{200.0f, 200.0f};
    Vec2f mn, mx;
    const Vec2f offset{constants.cb_movie_offset.x + movie.commandbar_offset.x, constants.cb_movie_offset.y + movie.commandbar_offset.y};
    advisor_movie_rect(p.center, offset, size, mn, mx);
    add_movie_quad(dl, layer_of(c, p), mn, mx, static_cast<uint16_t>(movie.page), movie.alpha, constants.cb_movie_color);
    return true;
}

HudConstants hud_constants_from(const data::XmlNode& root) {
    HudConstants c;
    if (const std::string_view t = root.child_text("Health_Bar_Spacing"); !t.empty())
        c.health_bar_spacing = data::parse_float_or(t, c.health_bar_spacing);
    if (const std::string_view t = root.child_text("Radar_Colorize_Selected_Units"); !t.empty())
        c.radar_colorize_selected = data::parse_bool_or(t, c.radar_colorize_selected);
    parse_rgba8(root.child_text("Radar_Selected_Units_Color"), c.radar_selected_color);
    parse_rgba8(root.child_text("Battle_Pending_Message_Color"), c.battle_pending_color);
    parse_rgba8(root.child_text("Droid_Date_Color"), c.droid_date_color);
    parse_rgba8(root.child_text("Droid_Seperator_Color"), c.droid_separator_color);
    const auto last = [&root](std::string_view tag) {
        const data::XmlNode n = data::xml_values::last_child(root, tag);
        return n ? n.text_trimmed() : std::string_view();
    };
    if (const std::string_view t = last("Win_Lose_Message_Font"); !t.empty()) c.win_lose_font = std::string(t);
    if (const std::string_view t = last("Win_Lose_Message_Font_Size"); !t.empty())
        c.win_lose_font_size = data::parse_float_or(t, c.win_lose_font_size);
    parse_rgba8(last("Win_Message_Color"), c.win_message_color);
    parse_rgba8(last("Lose_Message_Color"), c.lose_message_color);
    // ledger: consumes GameConstants.SpaceReinforceFeedbackOnlyWhileDragging
    if (const std::string_view t = last("SpaceReinforceFeedbackOnlyWhileDragging"); !t.empty())
        c.space_reinforce_feedback_only_while_dragging = data::parse_bool_or(t, c.space_reinforce_feedback_only_while_dragging);
    // ledger: consumes GameConstants.Left_Queue_Tint
    parse_rgba8(last("Left_Queue_Tint"), c.left_queue_tint);
    // ledger: consumes GameConstants.Right_Queue_Tint
    parse_rgba8(last("Right_Queue_Tint"), c.right_queue_tint);
    parse_rgba8(last("ReinforcementOverlayGoodColor"), c.reinforcement_overlay_good);
    parse_rgba8(last("ReinforcementOverlayBadColor"), c.reinforcement_overlay_bad);
    // ledger: consumes GameConstants.SetupPhaseInvalidDragColor
    parse_rgba8(last("SetupPhaseInvalidDragColor"), c.setup_invalid_drag_color);
    parse_rgba8(last("Good_Ground_Color_Tint"), c.good_ground_tint);
    parse_rgba8(last("High_Ground_Color_Tint"), c.high_ground_tint);
    parse_rgba8(last("Slow_Ground_Color_Tint"), c.slow_ground_tint);
    parse_rgba8(last("Lava_Ground_Color_Tint"), c.lava_ground_tint);
    parse_rgba8(last("Infantry_Ground_Color_Tint"), c.infantry_ground_tint);
    if (const std::string_view t = last("CB_Flash_Count"); !t.empty())
        c.cb_flash_count = static_cast<int32_t>(data::parse_float_or(t, static_cast<float>(c.cb_flash_count)));
    // #698 the command bar's build button counts (HudConstants::strategic_build_buttons / tactical_build_buttons)
    if (const std::string_view t = last("Strategic_Command_Bar_Buildable_Row_Count"); !t.empty())
        c.strategic_build_buttons = std::max(0, static_cast<int32_t>(data::parse_float_or(t, static_cast<float>(c.strategic_build_buttons))));
    if (const std::string_view t = last("Tactical_Command_Bar_Buildable_Row_Count"); !t.empty())
        c.tactical_build_buttons = std::max(0, static_cast<int32_t>(data::parse_float_or(t, static_cast<float>(c.tactical_build_buttons))));
    // ledger: consumes GameConstants.Min_Accuracy_For_Icon
    // ledger: consumes GameConstants.Min_Sight_Range_For_Icon
    if (const std::string_view t = last("Min_Accuracy_For_Icon"); !t.empty())
        c.min_accuracy_for_icon = data::parse_float_or(t, c.min_accuracy_for_icon);
    if (const std::string_view t = last("Min_Sight_Range_For_Icon"); !t.empty())
        c.min_sight_range_for_icon = data::parse_float_or(t, c.min_sight_range_for_icon);
    // ledger: consumes GameConstants.Team_Healthbar_Offset
    if (const std::string_view t = last("Team_Healthbar_Offset"); !t.empty())
        c.team_healthbar_offset = data::parse_float_or(t, c.team_healthbar_offset);
    // ledger: consumes GameConstants.WaypointLineLandDashLength
    if (const std::string_view t = last("WaypointLineLandDashLength"); !t.empty())
        c.waypoint_dash_length = data::parse_float_or(t, c.waypoint_dash_length);
    // ledger: consumes GameConstants.WaypointLineLandGapLength
    if (const std::string_view t = last("WaypointLineLandGapLength"); !t.empty())
        c.waypoint_gap_length = data::parse_float_or(t, c.waypoint_gap_length);
    // ledger: consumes GameConstants.WaypointLineTextureName
    if (const std::string_view t = last("WaypointLineTextureName"); !t.empty()) c.waypoint_texture = std::string(t);
    // ledger: consumes GameConstants.Use_Neutral_UI_Color
    if (const std::string_view t = last("Use_Neutral_UI_Color"); !t.empty())
        c.use_neutral_ui_color = data::parse_bool_or(t, c.use_neutral_ui_color);
    // ledger: consumes GameConstants.Neutral_UI_Color
    parse_rgba8(last("Neutral_UI_Color"), c.neutral_ui_color);
    // ledger: consumes GameConstants.CB_Movie_Offset
    c.cb_movie_offset = advisor_movie_offset(last("CB_Movie_Offset"));
    // ledger: consumes GameConstants.CB_Movie_Color
    parse_rgba8(last("CB_Movie_Color"), c.cb_movie_color);
    // ledger: consumes GameConstants.WaypointLineLandDashVelocity
    if (const std::string_view t = last("WaypointLineLandDashVelocity"); !t.empty())
        c.waypoint_dash_velocity = data::parse_float_or(t, c.waypoint_dash_velocity);
    // ledger: consumes GameConstants.Icons_Per_Column
    if (const std::string_view t = last("Icons_Per_Column"); !t.empty())
        c.icons_per_column = static_cast<int32_t>(data::parse_float_or(t, static_cast<float>(c.icons_per_column)));
    // mcx4 t14 (MCX4_T14_RE_ANSWERS font families): the default fonts
    const auto face = [&last](std::string_view tag, std::string& v) {
        if (const std::string_view t = last(tag); !t.empty()) v = std::string(t);
    };
    const auto pts = [&last](std::string_view tag, float& v) {
        if (const std::string_view t = last(tag); !t.empty()) v = data::parse_float_or(t, v);
    };
    face("Command_Bar_Default_Font_Name", c.fonts.text_face);  // ledger: consumes GameConstants.Command_Bar_Default_Font_Name
    pts("Command_Bar_Default_Font_Size", c.fonts.text_size);   // ledger: consumes GameConstants.Command_Bar_Default_Font_Size
    face("Text_Button_Default_Font_Name", c.fonts.button_face);  // ledger: consumes GameConstants.Text_Button_Default_Font_Name
    pts("Text_Button_Default_Font_Size", c.fonts.button_size);   // ledger: consumes GameConstants.Text_Button_Default_Font_Size
    face("Game_Object_Name_Font_Name", c.fonts.world_face);  // ledger: consumes GameConstants.Game_Object_Name_Font_Name
    pts("Game_Object_Name_Font_Size", c.fonts.world_size);   // ledger: consumes GameConstants.Game_Object_Name_Font_Size
    face("Tool_Tip_Font_Name", c.fonts.tooltip_face);  // ledger: consumes GameConstants.Tool_Tip_Font_Name
    pts("Tool_Tip_Font_Size", c.fonts.tooltip_size);   // ledger: consumes GameConstants.Tool_Tip_Font_Size
    // #1249 the simple object tooltip's small font (0x3b1a60 [H]; FoC Arial 5)
    face("Tool_Tip_Small_Font_Name", c.fonts.tooltip_small_face);  // ledger: consumes GameConstants.Tool_Tip_Small_Font_Name
    pts("Tool_Tip_Small_Font_Size", c.fonts.tooltip_small_size);   // ledger: consumes GameConstants.Tool_Tip_Small_Font_Size
    pts("Text_Reveal_Rate", c.text_reveal_rate);  // ledger: consumes GameConstants.Text_Reveal_Rate
    const auto count = [&last](std::string_view tag, int32_t& v) {
        if (const std::string_view t = last(tag); !t.empty()) v = data::parse_int_or(t, v);
    };
    // ledger: consumes GameConstants.Num_Structures_For_Medium_Planet_Name
    count("Num_Structures_For_Medium_Planet_Name", c.medium_planet_structures);
    // ledger: consumes GameConstants.Num_Structures_For_Large_Planet_Name
    count("Num_Structures_For_Large_Planet_Name", c.large_planet_structures);
    // mcx4 t14 (MCX4_PRES_RE_ANSWERS_2 Q1): the countdown timer column
    const auto num = [&last](std::string_view tag, float& v) {
        if (const std::string_view t = last(tag); !t.empty()) v = data::parse_float_or(t, v);
    };
    // ledger: consumes GameConstants.Game_Play_UI_Countdown_Font_Name
    if (const std::string_view t = last("Game_Play_UI_Countdown_Font_Name"); !t.empty()) c.countdown_font = std::string(t);
    num("Game_Play_UI_Countdown_Font_Size", c.countdown_font_size);  // ledger: consumes GameConstants.Game_Play_UI_Countdown_Font_Size
    num("GUI_Tactical_Countdown_Timers_Screen_X", c.tactical_countdown_x);  // ledger: consumes GameConstants.GUI_Tactical_Countdown_Timers_Screen_X
    num("GUI_Tactical_Countdown_Timers_Screen_Y", c.tactical_countdown_y);  // ledger: consumes GameConstants.GUI_Tactical_Countdown_Timers_Screen_Y
    num("GUI_Strategic_Countdown_Timers_Screen_X", c.strategic_countdown_x);  // ledger: consumes GameConstants.GUI_Strategic_Countdown_Timers_Screen_X
    num("GUI_Strategic_Countdown_Timers_Screen_Y", c.strategic_countdown_y);  // ledger: consumes GameConstants.GUI_Strategic_Countdown_Timers_Screen_Y
    // ledger: consumes GameConstants.GUI_Strategic_Countdown_Timers_Screen_Spacing
    num("GUI_Strategic_Countdown_Timers_Screen_Spacing", c.strategic_countdown_spacing);
    return c;
}

void TooltipState::update(const HudButtons& buttons, const ComponentTable& table, const TooltipConfig& cfg, double now) {
    component_ = -1;
    const int32_t h = buttons.hover();
    if (h < 0 || static_cast<size_t>(h) >= table.size()) return;
    const ButtonRuntime* r = buttons.find_state(static_cast<uint32_t>(h));
    if (table[static_cast<size_t>(h)].tooltip_text.empty() && (!r || (r->tooltip_key.empty() && r->tooltip_text.empty()))) return;
    if (buttons.pressed() >= 0) return;  // no tooltip while a button is held
    if (now - buttons.hover_since() + 1e-9 < cfg.delay) return;
    component_ = h;
}

std::string TooltipState::key(const HudButtons& buttons, const ComponentTable& table) const {
    if (component_ < 0 || static_cast<size_t>(component_) >= table.size()) return {};
    const CommandBarComponent& c = table[static_cast<size_t>(component_)];
    const ButtonRuntime* r = buttons.find_state(static_cast<uint32_t>(component_));
    const int32_t i = r ? r->tooltip_index : 0;
    if (i < 0) return {};
    if (r && !r->tooltip_key.empty()) return r->tooltip_key;  // ability / unit text
    if (c.tooltip_text.empty()) return {};
    return *pick(c.tooltip_text, i);
}

bool TooltipState::draw(HudDrawList& dl, const TextureAtlas& atlas, FontCache& fonts, const HudCanvas& canvas,
                        const ComponentTable& table, const HudButtons& buttons, const TextDatabase* text, Vec2f cursor_px,
                        int32_t faction_alt, const TooltipConfig& cfg) const {
    const std::string k = key(buttons, table);
    const ButtonRuntime* rt = component_ >= 0 ? buttons.find_state(static_cast<uint32_t>(component_)) : nullptr;
    const std::u32string literal = rt ? rt->tooltip_text : std::u32string();  // [port] a player-given name
    if (k.empty() && literal.empty()) return false;
    // a runtime tooltip_key may list several keys separated by spaces (ability name + description): one line each.
    std::u32string body;
    size_t at = 0;
    while (at < k.size()) {
        size_t e = k.find(' ', at);
        if (e == std::string::npos) e = k.size();
        if (e > at) {
            const std::string one = k.substr(at, e - at);
            if (!body.empty()) body += U'\n';
            body += text ? utf16_to_utf32(text->text(one)) : ascii32(one);
        }
        at = e + 1;
    }
    if (!literal.empty()) {
        if (!body.empty()) body += U'\n';
        body += literal;
    }
    return draw_text(dl, atlas, fonts, canvas, table, body, cursor_px, faction_alt, cfg);
}

bool TooltipState::draw_text(HudDrawList& dl, const TextureAtlas& atlas, FontCache& fonts, const HudCanvas& canvas,
                             const ComponentTable& table, const std::u32string& body, Vec2f cursor_px,
                             int32_t faction_alt, const TooltipConfig& cfg) {
    if (body.empty()) return false;
    const CommandBarComponent* back = table.get("tooltip_back");
    const CommandBarComponent* font_c = table.get("tooltip_left_text");
    const uint32_t layer = back ? static_cast<uint32_t>(back->base_layer) : 10u;
    HudTextStyle st;
    st.font = fonts.component_font(font_c ? std::string_view(font_c->font_name) : std::string_view(),
                                   font_c ? font_c->font_point_size : 0.0f, FontUse::Tooltip, canvas.font_height());
    // [port] the tooltip text uses the frame's light colour: tooltip_left_text's Color is a dark blue meant for the
    // encyclopedia panel; white keeps it readable on i_tooltip_back.
    st.color = Rgba8{230, 230, 230, 255};
    st.align = TextAlign::Left;
    const float wrap = font_c && font_c->max_text_width > 0 ? font_c->max_text_width : cfg.default_wrap_units;
    const TextBlock tb = measure_text_block(fonts, canvas, body, wrap, st);
    const float pad = 6.0f;
    const Vec2f size{tb.width + 2 * pad, tb.height + 2 * pad};
    // HUD_GAPS §2.1: below-right of the cursor (left edge cursor + 8 px, top edge cursor - 24 px); flips left of the
    // cursor (by width + 16 px) at the right edge and above it (by height + 48 px) at the bottom; then kept inside.
    const Vec2f cur = canvas.pixel_to_canvas(cursor_px.x, cursor_px.y);
    const Vec2f d = canvas.pixel_to_canvas(cursor_px.x + 8.0f, cursor_px.y + 24.0f);
    const float ox = std::fabs(d.x - cur.x), oy = std::fabs(d.y - cur.y);  // 8 px, 24 px in canvas units
    const float hw = 0.5f * canvas.width, hh = 0.5f * canvas.height;
    Vec2f min{cur.x + ox, cur.y - oy - size.y};
    if (min.x + size.x > hw) min.x -= size.x + 2.0f * ox;
    if (min.y < -hh) min.y += size.y + 2.0f * oy;
    min.x = std::clamp(min.x, -hw + kTooltipFrameMargin, hw - size.x - kTooltipFrameMargin);  // the rim stays on screen too
    min.y = std::clamp(min.y, -hh + kTooltipFrameMargin, hh - size.y - kTooltipFrameMargin);
    const Vec2f center{min.x + 0.5f * size.x, min.y + 0.5f * size.y};
    add_tooltip_box(dl, layer, atlas, back, faction_alt, center, size, Rgba8{});
    add_text_block(dl, layer, HudList::Text, fonts, canvas, body, {min.x + pad, min.y + size.y - pad}, wrap, st);
    return true;
}

void add_tooltip_box(HudDrawList& dl, uint32_t layer, const TextureAtlas& atlas, const CommandBarComponent* back,
                     int32_t faction_alt, Vec2f center, Vec2f size, Rgba8 back_color) {
    if (const std::string* fr = back ? pick(back->icon_alternate_texture, faction_alt) : nullptr) {
        const auto expanded = [size](float margin) { return Vec2f{size.x + 2 * margin, size.y + 2 * margin}; };
        float outline = kTooltipFrameMargin;
        if (back->lower_effect_additive && layer > 0) {
            // #1780 [measured]: at 1440p the outer 7 px add 23 gray levels
            // (171 × 34/255). PrimAdditive adds RGB directly, ignoring alpha.
            add_atlas_quad(dl, layer - 1, HudList::Additive, atlas, *fr, center, expanded(4.0f), 1.0f, Rgba8{34, 34, 34, 255});
            outline = 0.5f;
        }
        add_atlas_quad(dl, layer, HudList::Alpha, atlas, *fr, center, expanded(outline), 1.0f, Rgba8{});
    }
    const std::string* bt = back ? pick(back->blank_texture, 0) : nullptr;
    if (!bt || !add_atlas_quad(dl, layer, HudList::Alpha, atlas, *bt, center, size, 1.0f, back_color))
        add_atlas_quad(dl, layer, HudList::Alpha, atlas, {}, center, {}, 1.0f, Rgba8{22, 33, 73, back_color.a}, size);
}

std::map<std::string, std::string> parse_dialog_tooltips(const data::XmlNode& root) {
    std::map<std::string, std::string> out;
    const data::XmlNode tips = root.child("Tooltips");
    for (data::XmlNode t : tips.children()) {
        const std::string_view id = t.child_text("TextID");
        if (!id.empty()) out[std::string(t.name())] = std::string(id);
    }
    return out;
}

}  // namespace alamo::ui
