#include "alamo/ui/hud_world.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <string>

#include "alamo/core/hash.hpp"
#include "alamo/data/values.hpp"
#include "alamo/ui/hud_font.hpp"

namespace alamo::ui {

namespace {

constexpr Rgba8 kHostileBracket{255, 64, 64, 255};
// [port] fallback bar sizes (canvas units) per class when the atlas has no bar texture.
constexpr Vec2f kFallbackBar[3] = {{32, 4}, {48, 5}, {64, 6}};
constexpr Vec2f kFallbackBracket[3] = {{6, 16}, {8, 24}, {10, 32}};
constexpr Rgba8 kFallbackHealth{40, 220, 40, 255}, kFallbackShield{60, 140, 255, 255}, kFallbackPower{240, 200, 40, 255};
constexpr Rgba8 kFallbackFrame{0, 0, 0, 200};

const std::string* pick(const std::vector<std::string>& v, size_t i) {
    if (v.empty()) return nullptr;
    return &v[std::min(i, v.size() - 1)];
}

// A single cursor can overlap several squadron frames. Prefer the closest portrait centre.
struct IconHover {
    Vec2f centre{};
    float size = 0.0f, distance_sq = 0.0f;
    bool selected = false;

    void consider(const std::optional<Vec2f>& cursor, Vec2f c, float s, const HudUnit& u) {
        if (!cursor) return;
        const float dx = cursor->x - c.x, dy = cursor->y - c.y;
        if (std::fabs(dx) > s * 0.5f || std::fabs(dy) > s * 0.5f) return;
        const float distance = dx * dx + dy * dy;
        if (size == 0.0f || distance < distance_sq) *this = {c, s, distance, u.selected};
    }
};

// #1781, #1825 (0x311ab0, 0x34e280): the component's colour is the owner's, for the blank and the portrait alike (retail TR
// captures of 2026-12-25). The state art goes over them in its own colours.
void draw_unit_icon(HudDrawList& dl, const TextureAtlas& atlas, const WorldHudContext& ctx, const HudUnit& u,
                    std::string_view icon, Vec2f c, float s, const CommandBarComponent* grab, bool enemy, IconHover& hover) {
    Rgba8 tint = u.team_color;
    if (grab) tint.a = grab->color.a;
    const bool framed = grab && add_atlas_frame(dl, 0, HudList::Alpha, atlas, grab->blank_texture.front(), c, {s, s}, tint);
    if (!framed) add_atlas_quad(dl, 0, HudList::Alpha, atlas, {}, c, {}, 1.0f, Rgba8{0, 0, 0, 160}, {s, s});
    add_atlas_quad(dl, 0, HudList::Alpha, atlas, icon, c, {s - 4.0f, s - 4.0f}, 1.0f, framed ? tint : Rgba8{});
    if (framed) {
        hover.consider(ctx.icon_cursor, c, s, u);
        if (!u.selected) return;
        const auto* state = pick(grab->selected_texture, 0);
        const HudList list = grab->selected_additive() ? HudList::Additive : HudList::Alpha;
        if (state && add_atlas_frame(dl, 0, list, atlas, *state, c, {s, s})) return;
    }
    const Rgba8 fc = u.selected ? ctx.unit_icon_selected : enemy ? ctx.unit_icon_hostile : ctx.unit_icon_own;
    const float e = 1.0f;  // border width (canvas units)
    add_atlas_quad(dl, 0, HudList::Alpha, atlas, {}, {c.x, c.y + 0.5f * s - 0.5f * e}, {}, 1.0f, fc, {s, e});
    add_atlas_quad(dl, 0, HudList::Alpha, atlas, {}, {c.x, c.y - 0.5f * s + 0.5f * e}, {}, 1.0f, fc, {s, e});
    add_atlas_quad(dl, 0, HudList::Alpha, atlas, {}, {c.x - 0.5f * s + 0.5f * e, c.y}, {}, 1.0f, fc, {e, s});
    add_atlas_quad(dl, 0, HudList::Alpha, atlas, {}, {c.x + 0.5f * s - 0.5f * e, c.y}, {}, 1.0f, fc, {e, s});
}

}  // namespace

BracketSize bracket_size(const HudTypeInfo& t, bool land) {
    if (t.gui_bracket_size >= 0 && t.gui_bracket_size <= 2) return static_cast<BracketSize>(t.gui_bracket_size);
    return land ? t.land_class : t.space_class;
}

BracketClasses derive_bracket_classes(std::span<const std::string_view> cats) {
    auto has = [&](std::string_view token) {
        return std::any_of(cats.begin(), cats.end(), [&](std::string_view t) { return iequals(data::trim(t), token); });
    };
    BracketClasses c;
    c.land = has("Infantry") ? BracketSize::Small : has("Structure") ? BracketSize::Large : BracketSize::Medium;
    c.space = has("Fighter") || has("Bomber") ? BracketSize::Small
              : has("Capital") || has("Super") || has("Structure") ? BracketSize::Large
                                                                   : BracketSize::Medium;
    return c;
}

void FlyTextList::update(float dt) {
    for (FlyText& f : items_) f.age += dt;
    items_.erase(std::remove_if(items_.begin(), items_.end(), [](const FlyText& f) { return f.age >= f.lifetime; }),
                 items_.end());
}

UnitScreenBounds unit_screen_bounds(const View& v, const HudUnit& u, const HudTypeInfo& t) {
    UnitScreenBounds b;
    float sx = 0, sy = 0;
    if (!project(v, u.position, sx, sy)) return b;
    // [port] no model radius from the host: the selection circle's half-size (Select_Box_Scale x Scale_Factor) is the
    // closest per-type size the HUD has; 10 world units only when that is 0 too.
    const float box = t.select_box_scale * (t.scale > 0.0f ? t.scale : 1.0f);
    const float base = u.radius > 0.0f ? u.radius : box > 0.0f ? box : 10.0f;
    const float r = base * (t.bounds_scale > 0.0f ? t.bounds_scale : 1.0f);
    float ex = 0, ey = 0;
    float rp = 0.0f;
    if (project(v, u.position + v.right * r, ex, ey)) rp = std::sqrt((ex - sx) * (ex - sx) + (ey - sy) * (ey - sy));
    b.radius_px = std::max(rp, 6.0f);
    b.cx = sx;
    b.cy = sy;
    const auto w = static_cast<float>(v.width), h = static_cast<float>(v.height);
    b.visible = sx + b.radius_px >= 0.0f && sx - b.radius_px <= w && sy + b.radius_px >= 0.0f && sy - b.radius_px <= h;
    return b;
}

bool record_anchor(const View& v, const HudUnit& u, const HudTypeInfo& t, UnitScreenBounds& out) {
    out = {};
    if (!u.has_box) return false;
    const float gbs = t.bounds_scale > 0.0f ? t.bounds_scale : 1.0f;
    float lift = 0.0f;
    if (std::fabs(gbs - 1.0f) < 1e-3f) {  // the largest corner extent along camera-up (a centred box: the sum below)
        for (const Vec3& a : u.box_axes) lift += std::fabs(dot(a, v.up));
    } else {  // the half-diagonal
        float d2 = 0.0f;
        for (const Vec3& a : u.box_axes) d2 += dot(a, a);
        lift = std::sqrt(d2);
    }
    float sx = 0, sy = 0;
    if (!project(v, u.box_center + v.up * (lift * gbs), sx, sy)) return true;
    out.cx = sx;
    out.cy = sy;
    out.visible = sx >= 0.0f && sy >= 0.0f && sx <= static_cast<float>(v.width) && sy <= static_cast<float>(v.height);
    return true;
}

bool unit_icon_centre(const WorldHudContext& ctx, const HudCanvas& cv, const HudUnit& u, const HudTypeInfo& t, float size, Vec2f& centre) {
    HudUnit marker = u;
    if (u.icon_anchored) marker.position = u.icon_anchor;
    const UnitScreenBounds ib = unit_screen_bounds(ctx.view, marker, t);
    if (!ib.visible) return false;
    if (!t.squadron_member) {  // #1825 (0x3120c0 [H]): a hero's portrait, 0.048 of the screen's height under the object
        centre = cv.pixel_to_canvas(ib.cx, ib.cy);
        centre.y -= 0.048f * cv.height;
        return true;
    }
    const float lift_px = ib.radius_px + ctx.health_bar_spacing_px + 0.5f * size / cv.units_per_pixel_y + 4.0f;
    centre = cv.pixel_to_canvas(ib.cx, ib.cy - lift_px);
    return true;
}

bool land_unit_icon(const HudUnit& u, const HudTypeInfo& t) { return (t.is_hero || t.generic_hero) && u.contained; }
bool space_unit_icon(const HudTypeInfo& t) { return t.squadron_member || t.is_hero || t.generic_hero || t.show_hero_head; }

std::string weather_status_icon(std::string_view icon_name, float accuracy, float sight, float min_accuracy, float min_sight) {
    if (icon_name.empty() || !(accuracy < min_accuracy || sight < min_sight)) return {};
    return "i_pa" + std::string(icon_name.substr(std::min<size_t>(14, icon_name.size())));
}

void assign_unit_icons(std::span<HudUnit> units, std::span<const UnitIconLink> links) {
    struct Member {
        uint32_t squad = 0;
        size_t unit = 0;
    };
    if (links.empty()) {
        for (HudUnit& u : units) {
            u.unit_icon = false;
            u.icon_anchored = false;
        }
        return;
    }
    thread_local std::vector<UnitIconLink> sorted;
    sorted.assign(links.begin(), links.end());
    std::stable_sort(sorted.begin(), sorted.end(), [](const UnitIconLink& a, const UnitIconLink& b) { return a.unit < b.unit; });
    thread_local std::vector<Member> members;
    members.clear();
    members.reserve(sorted.size());
    size_t cursor = 0;
    uint32_t prev_id = 0;
    bool ascending = true;
    for (size_t i = 0; i < units.size(); ++i) {
        const uint32_t uid = units[i].id;
        units[i].unit_icon = false;
        units[i].icon_anchored = false;
        if (i > 0 && uid < prev_id) ascending = false;
        prev_id = uid;
        if (ascending) {
            while (cursor < sorted.size() && sorted[cursor].unit < uid) ++cursor;
            if (cursor < sorted.size() && sorted[cursor].unit == uid) members.push_back({sorted[cursor].squad, i});
        } else {
            const auto it = std::lower_bound(sorted.begin(), sorted.end(), uid,
                                             [](const UnitIconLink& l, uint32_t id) { return l.unit < id; });
            if (it != sorted.end() && it->unit == uid) members.push_back({it->squad, i});
        }
    }
    std::stable_sort(members.begin(), members.end(), [](const Member& a, const Member& b) { return a.squad < b.squad; });
    for (size_t first = 0; first < members.size();) {
        size_t end = first;
        float sx = 0.0f, sy = 0.0f, sz = 0.0f, health = 0.0f;
        bool fogged = true;
        for (; end < members.size() && members[end].squad == members[first].squad; ++end) {
            const HudUnit& m = units[members[end].unit];
            fogged = fogged && m.fog_hidden;
            sx += m.position.x;
            sy += m.position.y;
            sz += m.position.z;
            health += m.health;
        }
        const float inv = 1.0f / static_cast<float>(end - first);
        HudUnit& lead = units[members[first].unit];
        lead.unit_icon = true;
        lead.icon_anchored = true;
        lead.icon_fogged = fogged;
        lead.icon_anchor = Vec3{sx * inv, sy * inv, sz * inv};
        lead.icon_health = health * inv;
        first = end;
    }
}

void WorldHud::bind(const ComponentTable& table) {
    table_ = &table;
    static constexpr const char* kSuffix[3] = {"_small", "_medium", "_large"};
    for (int i = 0; i < 3; ++i) {
        bracket_[i] = table.find(std::string("st_bracket") + kSuffix[i]);
        health_[i] = table.find(i == 0 ? std::string("st_health") : std::string("st_health") + kSuffix[i]);
        shield_[i] = table.find(i == 0 ? std::string("st_shields") : std::string("st_shields") + kSuffix[i]);
    }
    power_ = table.find("st_power");
    group_ = table.find("st_control_group");
    flytext_ = table.find("generic_flytext");
    bribed_ = table.find("bribed_icon");
    bomb_ = table.find("remote_bomb_icon");
    garrison_flag_ = table.find("st_garrison_icon");
    grab_bar_ = table.find("st_grab_bar");
    garrison_slot_ = table.find("garrison_slot_icon");
    ability_icon_ = table.find("st_ability_icon");
    weather_icon_ = table.find("lt_weather_icon");
    surface_icon_ = table.find("surface_mod_icon");
}

WorldHud::BarBox WorldHud::bars(const WorldHudContext& ctx, const HudUnit& u, BracketSize sz, const UnitScreenBounds& b,
                                const TextureAtlas& atlas, HudDrawList& dl, bool centred) {
    BarBox health_box;
    const HudCanvas& cv = *ctx.canvas;
    const auto si = static_cast<size_t>(sz);
    struct BarSpec {
        int32_t comp;
        float value;
        Rgba8 fallback;
    };
    const BarSpec specs[3] = {{health_[si], u.health, kFallbackHealth},
                              {shield_[si], u.shield, kFallbackShield},
                              {power_, u.power, kFallbackPower}};
    // One bar's look: #1121 (setter 0x351a90 [H]) the frame and overlay of level ceil(Max_Bar_Level x fraction), also with
    // Smooth_Bar (which only crops the overlay to the fraction): the overlay's colour shows the health (FoC: red .. green).
    struct BarLook {
        const CommandBarComponent* c = nullptr;
        float frac = 0.0f;
        const std::string* frame = nullptr;
        const std::string* fill = nullptr;
        const AtlasEntry* fe = nullptr;
        const AtlasEntry* le = nullptr;
        float h_px = 0.0f;
    };
    const auto look = [&](const BarSpec& s) {
        BarLook l;
        l.frac = std::clamp(s.value, 0.0f, 1.0f);
        l.c = s.comp >= 0 && table_ ? &(*table_)[static_cast<size_t>(s.comp)] : nullptr;
        const int32_t max_level = l.c ? std::max(l.c->max_bar_level, 1) : 10;
        const auto level = static_cast<size_t>(std::clamp(static_cast<int32_t>(std::ceil(l.frac * static_cast<float>(max_level))), 0, max_level));
        l.frame = l.c ? pick(l.c->bar_texture, level) : nullptr;
        l.fill = l.c ? pick(l.c->bar_overlay, level) : nullptr;
        // Bar height in canvas units: the frame's atlas height, else the fill's, else the fallback.
        l.fe = l.frame ? atlas.find(*l.frame) : nullptr;
        l.le = l.fill ? atlas.find(*l.fill) : nullptr;
        const Vec2f fb = kFallbackBar[si];
        const float scale = l.c ? l.c->scale : 1.0f;
        l.h_px = (l.fe ? static_cast<float>(l.fe->height) : l.le ? static_cast<float>(l.le->height) : fb.y) * scale / cv.units_per_pixel_y;
        return l;
    };
    // Stack upwards from the top of the screen bounds (pixel y decreases going up).
    float y_px = b.cy - b.radius_px - ctx.health_bar_spacing_px;
    for (const BarSpec& s : specs) {
        if (s.value < 0.0f) continue;
        const BarLook l = look(s);
        const float frac = l.frac;
        const CommandBarComponent* c = l.c;
        const uint32_t layer = c ? static_cast<uint32_t>(c->base_layer) : 0u;
        const float scale = c ? c->scale : 1.0f;
        const std::string* frame = l.frame;
        const std::string* fill = l.fill;
        const AtlasEntry* fe = l.fe;
        const AtlasEntry* le = l.le;
        const Vec2f fb = kFallbackBar[si];
        const float h_px = l.h_px;
        if (centred && &s == &specs[0]) {
            // #1057 / #1121 (0x31de70 [H]): centred on the anchor; with a shield bar, the shield is centred there and the
            // health bar moves down by the shield's height x Health_Bar_Spacing (retail's capture: shield above health [M]).
            y_px = b.cy + 0.5f * h_px;
            if (specs[1].value >= 0.0f) y_px += look(specs[1]).h_px * ctx.health_bar_spacing_px;
        }
        const Vec2f center = cv.pixel_to_canvas(b.cx, y_px - 0.5f * h_px);
        const Vec2f frame_size = fe ? Vec2f{} : Vec2f{fb.x + 2.0f, fb.y + 2.0f};
        if (&s == &specs[0]) {
            const float w_units = fe ? static_cast<float>(fe->width) * scale : frame_size.x;
            health_box = {true, b.cx, y_px - 0.5f * h_px, w_units / cv.units_per_pixel_x, h_px};
        }
        if (!frame || !add_atlas_quad(dl, layer, HudList::Alpha, atlas, *frame, center, {}, scale, Rgba8{}))
            add_atlas_quad(dl, layer, HudList::Alpha, atlas, {}, center, {}, 1.0f, kFallbackFrame, frame_size);
        const bool smooth = c ? c->smooth_bar : true;
        const Vec2f fill_fb = le ? Vec2f{} : fb;
        if (fill && le) {
            if (smooth) {
                add_atlas_quad_clipped(dl, layer, HudList::Alpha, atlas, *fill, {center.x - 0.0f, center.y}, {}, scale, frac,
                                       Rgba8{});
            } else {
                add_atlas_quad(dl, layer, HudList::Alpha, atlas, *fill, center, {}, scale, Rgba8{});
            }
        } else {
            // White fallback, clipped to the fraction, left-aligned inside the frame.
            add_atlas_quad_clipped(dl, layer, HudList::Alpha, atlas, {}, center, {}, 1.0f, frac, s.fallback, fill_fb);
        }
        ++stats_.bars;
        health_box.top = y_px - h_px;
        y_px -= h_px + ctx.health_bar_spacing_px;
        if (centred && &s == &specs[0] && specs[1].value >= 0.0f) y_px = b.cy + 0.5f * look(specs[1]).h_px;  // #1121: the shield on the anchor
    }
    return health_box;
}

void WorldHud::status_icons(const HudUnit& u, bool allied, const BarBox& bar, const HudCanvas& cv, const TextureAtlas& atlas,
                            HudDrawList& dl) {
    // #475 (TACTICAL_COMMANDBAR_COMPONENTS.md "Overhead status record", 0x2e7fd0 / 0x31de70 [H]). Each component draws its
    // Icon_Texture_Name (the slot icon's Icon_Alternate_Texture_Name 0 when lit) at its atlas size x Scale; a missing
    // component or texture draws nothing.
    struct Icon {
        const CommandBarComponent* c = nullptr;
        const std::string* tex = nullptr;
        float w = 0, h = 0;  // pixels
    };
    auto icon = [&](int32_t comp, bool alternate) {
        Icon ic;
        if (comp < 0 || !table_) return ic;
        const CommandBarComponent& c = (*table_)[static_cast<size_t>(comp)];
        const std::string* tex = pick(alternate ? c.icon_alternate_texture : c.icon_texture, 0);
        const AtlasEntry* e = tex ? atlas.find(*tex) : nullptr;
        if (!e) return ic;
        ic = {&c, tex, static_cast<float>(e->width) * c.scale / cv.units_per_pixel_x,
              static_cast<float>(e->height) * c.scale / cv.units_per_pixel_y};
        return ic;
    };
    auto draw = [&](const Icon& ic, float px, float py) {
        if (!ic.tex) return;
        add_atlas_quad(dl, static_cast<uint32_t>(ic.c->base_layer), HudList::Alpha, atlas, *ic.tex, cv.pixel_to_canvas(px, py), {},
                       ic.c->scale, Rgba8{});
        ++stats_.status_icons;
    };
    // bribed_icon (allied) and st_garrison_icon (allied) share the spot right of the health bar, x + bar_w/2 + icon_w/2 at the
    // bar's y; remote_bomb_icon follows, one bribed-icon width further right while that shows.
    const float right = bar.cx + 0.5f * bar.w;
    float bomb_left = right;
    if (allied && u.bribed) {
        const Icon ic = icon(bribed_, false);
        draw(ic, right + 0.5f * ic.w, bar.cy);
        bomb_left += ic.w;
    }
    if (allied && u.garrison_flag) {
        const Icon ic = icon(garrison_flag_, false);
        draw(ic, right + 0.5f * ic.w, bar.cy);
    }
    if (u.bomb) {
        const Icon ic = icon(bomb_, false);
        draw(ic, bomb_left + 0.5f * ic.w, bar.cy);
    }
    // #296 surface_mod_icon: the unit's HudUnit::surface_icon (the component's own Icon_Texture_Name is a placeholder) at
    // its atlas size x the component's Scale, left of the health bar: x - bar_w/2 - icon_w/2 at the bar's y (0x31de70 slot
    // [9] [H]).
    if (!u.surface_icon.empty() && surface_icon_ >= 0 && table_) {
        const CommandBarComponent& c = (*table_)[static_cast<size_t>(surface_icon_)];
        if (const AtlasEntry* e = atlas.find(u.surface_icon)) {
            const float w = static_cast<float>(e->width) * c.scale / cv.units_per_pixel_x;
            add_atlas_quad(dl, static_cast<uint32_t>(c.base_layer), HudList::Alpha, atlas, u.surface_icon,
                           cv.pixel_to_canvas(bar.cx - 0.5f * bar.w - 0.5f * w, bar.cy), {}, c.scale, Rgba8{});
            ++stats_.status_icons;
        }
    }
    // garrison_slot_icon: one per Num_Garrison_Slots, the first `garrison_used` lit (alternate texture 0, radio_on), the
    // rest the Icon (radio_off); a row centred on the bar, one icon width apart. [port] the row sits just under the health
    // bar (retail's y offset constant DAT_140b2767c is not read).
    if (u.garrison_slots > 0) {
        const Icon off = icon(garrison_slot_, false), on = icon(garrison_slot_, true);
        const float step = off.tex ? off.w : on.w;
        const float n = static_cast<float>(u.garrison_slots);
        for (uint8_t i = 0; i < u.garrison_slots; ++i) {
            const Icon& ic = i < u.garrison_used ? on : off;
            draw(ic, bar.cx + (static_cast<float>(i) - 0.5f * (n - 1.0f)) * step, bar.cy + 0.5f * bar.h + 0.5f * ic.h);
        }
    }
}

void WorldHud::ability_icons(const HudUnit& u, bool allied, const BarBox& bar, const HudCanvas& cv, const TextureAtlas& atlas,
                             HudDrawList& dl) {
    // #476 st_ability_icon (0x2e7fd0 / 0x31de70 [H]): allied units only. Slot 0's icon, then slot 1's as a second layer on
    // the same button (the first layer when slot 0 has none), each at its atlas size x the component's Scale on its
    // Base_Layer. The button is centred on the bar, 3 px plus half the first layer's height above it; the second layer
    // shares that centre. [port] above the top of the bar stack rather than the health bar alone: the port stacks the
    // shield and power bars over the health bar (retail's placement of those is not traced), which the icon would cover.
    // The component's own Icon_Texture_Name is not drawn.
    // #296 lt_weather_icon (0x31de70 [H]): any unit with the status record, its texture HudUnit::weather_icon at its atlas
    // size x the component's Scale, 3 px plus half its height above the bar, centred on the bar. While the ability icon
    // shows too, both move apart by (weather_w / 2 + ability_w / 2) / 2: the ability icon left, the weather icon right.
    const CommandBarComponent* wc = weather_icon_ >= 0 && table_ ? &(*table_)[static_cast<size_t>(weather_icon_)] : nullptr;
    const AtlasEntry* we = wc && !u.weather_icon.empty() ? atlas.find(u.weather_icon) : nullptr;
    const CommandBarComponent* ac = allied && ability_icon_ >= 0 && table_ ? &(*table_)[static_cast<size_t>(ability_icon_)] : nullptr;
    const AtlasEntry* ae = nullptr;  // the ability button's first layer
    if (ac)
        for (const std::string& tex : u.ability_icon)
            if (!ae && !tex.empty()) ae = atlas.find(tex);
    float shift = 0.0f;  // pixels
    if (we && ae)
        shift = 0.5f * (0.5f * static_cast<float>(we->width) * wc->scale + 0.5f * static_cast<float>(ae->width) * ac->scale) /
                cv.units_per_pixel_x;
    if (we) {
        const float h = static_cast<float>(we->height) * wc->scale / cv.units_per_pixel_y;
        add_atlas_quad(dl, static_cast<uint32_t>(wc->base_layer), HudList::Alpha, atlas, u.weather_icon,
                       cv.pixel_to_canvas(bar.cx + shift, bar.top - 3.0f - 0.5f * h), {}, wc->scale, Rgba8{});
        ++stats_.weather_icons;
    }
    if (!ac || !ae) return;
    std::optional<Vec2f> centre;
    for (const std::string& tex : u.ability_icon) {
        const AtlasEntry* e = tex.empty() ? nullptr : atlas.find(tex);
        if (!e) continue;
        if (!centre) {
            const float h = static_cast<float>(e->height) * ac->scale / cv.units_per_pixel_y;
            centre = cv.pixel_to_canvas(bar.cx - shift, bar.top - 3.0f - 0.5f * h);
        }
        add_atlas_quad(dl, static_cast<uint32_t>(ac->base_layer), HudList::Alpha, atlas, tex, *centre, {}, ac->scale, Rgba8{});
        ++stats_.ability_icons;
    }
}

// The control group's digit as `c`'s text, centred on `anchor`.
void WorldHud::group_number(const CommandBarComponent* c, int8_t group, Vec2f anchor, const HudCanvas& cv, FontCache& fonts,
                            HudDrawList& dl) {
    if (group < 0 || group > 9) return;
    HudTextStyle st;
    st.font = fonts.component_font(c ? std::string_view(c->font_name) : std::string_view(), c ? c->font_point_size : 9.0f,
                                   FontUse::World, cv.font_height());
    st.color = c && c->has_text_color ? c->text_color : Rgba8{};
    st.outline = c ? c->text_outline : true;
    st.emboss = c ? c->text_emboss : false;
    st.align = TextAlign::Center;
    const char32_t digit = U'0' + static_cast<char32_t>(group);
    add_text(dl, c ? static_cast<uint32_t>(c->base_layer) : 0u, HudList::Text, fonts, cv, std::u32string_view(&digit, 1), anchor, st);
    ++stats_.group_numbers;
}

void WorldHud::status_record(const WorldHudContext& ctx, const HudUnit& u, const HudTypeInfo& t, const UnitScreenBounds& b,
                             bool centred, bool hostile, bool stealth_hidden, const TextureAtlas& atlas, FontCache& fonts,
                             HudDrawList& dl) {
    const HudCanvas& cv = *ctx.canvas;
    BarBox hb;
    if (!t.hide_health_bar && !stealth_hidden) {
        // #475: the status icons hang off the health bar; [port] none without one.
        hb = bars(ctx, u, bracket_size(t, ctx.land), b, atlas, dl, centred);
        if (hb.valid) {
            const bool allied = u.owner >= 0 && !hostile;
            status_icons(u, allied, hb, cv, atlas, dl);
            ability_icons(u, allied, hb, cv, atlas, dl);
        }
    }
    // #1058 control-group number: "%d" of the Ctrl+N group (obj +0x331; a squad's from its container) at the health
    // bar's anchor (0x2e7fd0) + st_control_group Text_Offset (0, -32) [H], canvas +Y up, so it sits below the bar,
    // near the ring centre [M]. Without a bar, where the health bar would be [port].
    if (u.control_group >= 0 && u.control_group <= 9) {
        const CommandBarComponent* gc = group_ >= 0 && table_ ? &(*table_)[static_cast<size_t>(group_)] : nullptr;
        const Vec2f off = gc ? gc->text_offset : Vec2f{0, -32};
        const float bx = hb.valid ? hb.cx : b.cx;
        const float by = hb.valid ? hb.cy : centred ? b.cy : b.cy - b.radius_px - ctx.health_bar_spacing_px;
        const Vec2f anchor = cv.pixel_to_canvas(bx + off.x / cv.units_per_pixel_x, by - off.y / cv.units_per_pixel_y);
        group_number(gc, u.control_group, anchor, cv, fonts, dl);
    }
}

float selection_blob_radius(const HudTypeInfo& t, bool land) {
    // #1019 / #1121 (0x3c2710 sizes both blobs: land 0x12f570, space 0x13a460 [H]): s = Select_Box_Scale x Scale_Factor
    // is the quad's full width, so the half-size is s / 2 in both modes.
    (void)land;
    return 0.5f * t.select_box_scale * t.scale;
}

ReinforceRegionStep ReinforceRegions::update(std::span<const ReinforceRegionPoint> points, bool land, bool list_open,
                                            bool placing) {
    ReinforceRegionStep out;
    std::vector<uint32_t> now;
    const bool gate = land && (list_open || placing);
    for (const ReinforceRegionPoint& p : points) {
        if (!gate || !p.allied || p.material.empty() || p.id == 0) continue;
        now.push_back(p.id);
        SelectionBlob b;
        b.id = p.id;
        b.center = p.position;
        b.radius = p.radius;  // the blob is 2 x radius wide (0x38cd10 [H])
        b.land = true;
        b.material = p.material;
        out.blobs.push_back(std::move(b));
    }
    std::sort(now.begin(), now.end());
    now.erase(std::unique(now.begin(), now.end()), now.end());
    std::set_difference(now.begin(), now.end(), shown_.begin(), shown_.end(), std::back_inserter(out.start));
    std::set_difference(shown_.begin(), shown_.end(), now.begin(), now.end(), std::back_inserter(out.stop));
    shown_ = std::move(now);
    return out;
}

void WorldHud::build(const WorldHudContext& ctx, std::span<const HudUnit> units, std::span<const HudTypeInfo> types,
                     const TextureAtlas& atlas, FontCache& fonts, HudDrawList& dl, std::vector<SelectionBlob>* blobs,
                     const FlyTextList* flytext) {
    stats_ = {};
    if (!ctx.canvas || ctx.interface_hidden) return;
    const HudCanvas& cv = *ctx.canvas;
    static const HudTypeInfo kNoType{};
    auto hostile = [&](int32_t owner) {
        return ctx.hostile ? ctx.hostile(owner) : (owner >= 0 && owner != ctx.local_player);
    };
    std::vector<uint32_t> team_blobs;  // #1081: the ids that already gave a blob (a squad's container gives one)
    // #1057: land squads. The selection add puts a member's TEAM container in the selection (0x2bd360 [H]) and the record
    // update skips a member whose parent is a team (0x31de70 [H]), so a squad has one status record: the container's, with
    // its members' mean health, built here from the members (the container has no HudUnit of its own).
    const auto squad_member = [&](const HudUnit& u) { return ctx.land && u.team != 0 && u.team_type < types.size() && !u.contained; };
    struct TeamRecord {
        HudUnit u;
        float health = 0.0f;
        uint32_t members = 0;
    };
    std::vector<TeamRecord> teams;
    for (const HudUnit& u : units) {
        if (!squad_member(u)) continue;
        auto it = std::find_if(teams.begin(), teams.end(), [&](const TeamRecord& r) { return r.u.id == u.team; });
        if (it == teams.end()) {
            TeamRecord r;
            r.u.id = u.team;
            r.u.type = u.team_type;
            r.u.owner = u.owner;
            r.u.position = u.team_position;
            teams.push_back(std::move(r));
            it = teams.end() - 1;
        }
        HudUnit& t = it->u;
        t.fog_hidden = u.fog_hidden && (it->members == 0 || t.fog_hidden);  // [port] while no member is seen
        it->health += u.health;
        ++it->members;
        t.selected = t.selected || u.selected;
        t.hovered = t.hovered || u.hovered;
        t.stealthed = t.stealthed || u.stealthed;
        t.bribed = t.bribed || u.bribed;
        t.bomb = t.bomb || u.bomb;
        t.garrison_flag = t.garrison_flag || u.garrison_flag;  // the start-force flag (obj +0x3a2 & 2) of the squad
        if (t.control_group < 0) t.control_group = u.control_group;
        if (t.weather_icon.empty()) t.weather_icon = u.weather_icon;  // 0x2f9950 on the object or any member [H]
        if (t.surface_icon.empty()) t.surface_icon = u.surface_icon;
        for (size_t k = 0; k < 2; ++k)
            if (t.ability_icon[k].empty()) t.ability_icon[k] = u.ability_icon[k];
    }
    const auto* grab = !ctx.land && grab_bar_ >= 0 && table_ ? &(*table_)[static_cast<size_t>(grab_bar_)] : nullptr;
    const auto* blank = grab ? pick(grab->blank_texture, 0) : nullptr;
    const auto* tile = blank ? atlas.find(*blank) : nullptr;
    const float frame_size = tile && tile->height ? static_cast<float>(tile->width) * grab->scale : 0.0f;
    IconHover hover;
    for (const HudUnit& u : units) {
        const HudTypeInfo& t = u.type < types.size() ? types[u.type] : kNoType;
        // Selection circle (3D): selected, owned by the local player [port: allies not shown], not while targeting
        // or in a cinematic, type with Select_Box_Scale > 0. #1081: a member of a TEAM container is selected as the
        // container (0x2bd360 [H]), so the blob is the container's - once per squad, at the container - when the container's
        // type has Select_Box_Scale; else the member's own (a space squadron's container has none).
        if (blobs && u.selected && u.owner == ctx.local_player && !ctx.targeting_active && !ctx.cinematic) {
            const bool by_team = u.team != 0 && u.team_type < types.size() && types[u.team_type].select_box_scale > 0.0f;
            const uint32_t blob_id = by_team ? u.team : u.id;
            const HudTypeInfo& st = by_team ? types[u.team_type] : t;
            const bool done = std::find(team_blobs.begin(), team_blobs.end(), blob_id) != team_blobs.end();
            if (st.select_box_scale > 0.0f && !done) {
                team_blobs.push_back(blob_id);
                SelectionBlob sb;
                sb.id = blob_id;
                sb.center = by_team ? u.team_position : u.position;
                sb.center.z += st.select_box_z_adjust;
                sb.radius = selection_blob_radius(st, ctx.land);
                sb.land = ctx.land;
                if (!st.selection_blob_material.empty()) sb.material = st.selection_blob_material;
                else if (ctx.selection_material) sb.material = ctx.selection_material(u.owner, ctx.land, st.is_hero, u.garrison_flag);
                if (ctx.selection_color) sb.color = ctx.selection_color(u.owner);
                blobs->push_back(std::move(sb));
                ++stats_.blobs;
            }
        }
        // #731 highlight blob (0x3c19c0 / 0x3c2710 [H]): a type with Highlight_Blob_Material_Name gets a second ring, made
        // once and shown while the object is the local player's, not hidden in a container (+0x3a7) and no cinematic runs;
        // selection and hover play no part. Per object (not per team), side Select_Box_Scale x Scale_Factor as the
        // selection circle, colour Selection_Blob_RGBA. [port] retail also hides it while the controls are locked.
        if (blobs && !t.highlight_blob_material.empty() && u.owner == ctx.local_player && !u.contained && !ctx.cinematic &&
            t.select_box_scale > 0.0f) {
            SelectionBlob hb;
            hb.id = u.id;
            hb.center = u.position;
            hb.center.z += t.select_box_z_adjust;
            hb.radius = selection_blob_radius(t, ctx.land);
            hb.land = ctx.land;
            hb.material = t.highlight_blob_material;
            hb.highlight = true;
            if (ctx.selection_color) hb.color = ctx.selection_color(u.owner);
            blobs->push_back(std::move(hb));
            ++stats_.highlight_blobs;
        }
        // R5 stealth (ABILITY_VISUALS 1.4): health bars (and the icon that carries one) are hidden for hostile stealthed objects.
        const bool stealth_hidden = u.stealthed && hostile(u.owner);
        // [port] world unit icon (HudUnit::unit_icon): frame + Icon_Name + health bar, centred above the bounds. #1059: in land
        // retail's only typed world icon is the grab bar of a hero inside a container (0x312b90 [H]); #1548: in space only
        // fighter squadrons and command/hero ships get a battlefield portrait icon, never ordinary ships.
        if (u.unit_icon && !t.icon_name.empty() && !stealth_hidden && !(u.icon_fogged && u.owner != ctx.local_player) &&
            (ctx.land ? land_unit_icon(u, t) : space_unit_icon(t))) {
            const float icon_health = u.icon_anchored ? u.icon_health : u.health;  // a squadron's icon: the squadron's
            Vec2f c;
            const bool framed = frame_size > 4.0f && std::isfinite(frame_size);
            const float s = framed ? frame_size : ctx.unit_icon_size;
            if (unit_icon_centre(ctx, cv, u, t, s, c)) {
                draw_unit_icon(dl, atlas, ctx, u, t.icon_name, c, s, framed ? grab : nullptr, hostile(u.owner), hover);
                // #1148: only a squadron's icon carries a bar (the squadron's), with the start-force flag (st_garrison_icon,
                // own and allied) at its right end; a ship's icon on its hull has none (retail-422-byss-enemy-hover-zoom [M]).
                if (t.squadron_member) {
                    // #2282: and its group's digit as the grab bar's text (st_grab_bar Text_Offset from the icon's centre,
                    // +Y up), seen in retail; the squadron has no other record.
                    if (const CommandBarComponent* gb = !ctx.land && grab_bar_ >= 0 && table_ ? &(*table_)[static_cast<size_t>(grab_bar_)] : nullptr;
                        gb && u.owner == ctx.local_player)
                        group_number(gb, u.control_group, {c.x + gb->text_offset.x, c.y + gb->text_offset.y}, cv, fonts, dl);
                    const Vec2f bar_at{c.x, c.y - 0.5f * s - 3.0f};
                    add_atlas_quad_clipped(dl, 0, HudList::Alpha, atlas, {}, bar_at, {}, 1.0f, std::clamp(icon_health, 0.0f, 1.0f),
                                           kFallbackHealth, {s, 2.0f});
                    if (u.garrison_flag && !hostile(u.owner) && garrison_flag_ >= 0 && table_) {
                        const CommandBarComponent& fc_c = (*table_)[static_cast<size_t>(garrison_flag_)];
                        const std::string* tex = pick(fc_c.icon_texture, 0);
                        if (const AtlasEntry* fe = tex ? atlas.find(*tex) : nullptr) {
                            const float w = static_cast<float>(fe->width) * fc_c.scale;
                            add_atlas_quad(dl, 0, HudList::Alpha, atlas, *tex, {c.x + 0.5f * s + 0.5f * w, bar_at.y}, {}, fc_c.scale, Rgba8{});
                            ++stats_.status_icons;
                        }
                    }
                }
                ++stats_.unit_icons;
            }
        }
        // #1057: a squad member has no record of its own (0x31de70 skips an object whose parent is a team [H]); the squad's
        // one record is drawn below. A space squadron's is its icon (#2282).
        if (squad_member(u) || (!ctx.land && t.squadron_member && u.team != 0)) continue;
        // 0x31de70 [H]: the records are the selection's and the hovered object's.
        if ((!u.selected && !u.hovered) || u.fog_hidden) continue;
        const UnitScreenBounds b = unit_screen_bounds(ctx.view, u, t);
        // #1121 (0x2e7fd0 [H]): with a model box the record sits on the box anchor, bars centred, and is hidden when that
        // point is off screen; the brackets keep the bounding sphere.
        UnitScreenBounds anchor;
        const bool boxed = record_anchor(ctx.view, u, t, anchor);
        if (boxed && anchor.visible) {
            status_record(ctx, u, t, anchor, true, hostile(u.owner), stealth_hidden, atlas, fonts, dl);
            ++stats_.box_records;
        }
        if (!b.visible) {
            ++stats_.offscreen;
            continue;
        }
        const BracketSize sz = bracket_size(t, ctx.land);
        const auto si = static_cast<size_t>(sz);
        // Bracket: two corner pieces at the left / right bound.
        const CommandBarComponent* bc =
            bracket_[si] >= 0 && table_ ? &(*table_)[static_cast<size_t>(bracket_[si])] : nullptr;
        Rgba8 color = bc && bc->has_color ? bc->color : Rgba8{0, 255, 0, 255};
        if (hostile(u.owner)) color = kHostileBracket;
        const uint32_t layer = bc ? static_cast<uint32_t>(bc->base_layer) : 0u;
        const float scale = bc ? bc->scale : 1.0f;
        // The vanilla st_bracket_* pieces (i_icon_select_*_{l,r}.tga) are in no MTD atlas or MEG, so the original
        // draws no bracket there; a flat stand-in only without a component table (tests) [port: Gabriel playtest - the
        // stand-in boxes read as a thick "II" over the ship].
        for (int side = 0; side < 2; ++side) {
            const float px = side == 0 ? b.cx - b.radius_px : b.cx + b.radius_px;
            const Vec2f c = cv.pixel_to_canvas(px, b.cy);
            const std::string* tex = bc ? pick(bc->icon_alternate_texture, static_cast<size_t>(side)) : nullptr;
            if (tex && add_atlas_quad(dl, layer, HudList::Alpha, atlas, *tex, c, {}, scale, color)) continue;
            if (!bc) add_atlas_quad(dl, layer, HudList::Alpha, atlas, {}, c, {}, 1.0f, color, kFallbackBracket[si]);
        }
        ++stats_.brackets;
        if (!boxed) status_record(ctx, u, t, b, false, hostile(u.owner), stealth_hidden, atlas, fonts, dl);
    }
    if (grab && hover.size > 0.0f && !hover.selected)
        if (const auto* state = pick(grab->mouse_over_texture, 0))
            add_atlas_frame(dl, 0, HudList::Additive, atlas, *state, hover.centre, {hover.size, hover.size});
    // #1057 (0x31de70 [H]): one record per squad, at its TEAM container.
    for (TeamRecord& r : teams) {
        if ((!r.u.selected && !r.u.hovered) || r.u.fog_hidden) continue;
        const HudTypeInfo& tt = types[r.u.type];
        r.u.health = r.health / static_cast<float>(r.members);  // 0x396df0 -> 0x405230: the members' mean
        // 0x2e7fd0: the container's position + camera-up x (Team_Healthbar_Offset x GUI_Bounds_Scale), the bar centred there.
        const float lift = ctx.team_healthbar_offset * (tt.bounds_scale > 0.0f ? tt.bounds_scale : 1.0f);
        UnitScreenBounds b;
        b.visible = project(ctx.view, r.u.position + ctx.view.up * lift, b.cx, b.cy) && b.cx >= 0.0f && b.cy >= 0.0f &&
                    b.cx <= static_cast<float>(ctx.view.width) && b.cy <= static_cast<float>(ctx.view.height);
        if (!b.visible) {
            ++stats_.offscreen;
            continue;
        }
        status_record(ctx, r.u, tt, b, true, hostile(r.u.owner), r.u.stealthed && hostile(r.u.owner), atlas, fonts, dl);
        ++stats_.team_records;
    }
    // Fly-text: re-projected every frame (+0x2af8 list), rising [port].
    if (flytext) {
        const CommandBarComponent* fc = flytext_ >= 0 && table_ ? &(*table_)[static_cast<size_t>(flytext_)] : nullptr;
        HudTextStyle st;
        st.font = fonts.component_font(fc ? std::string_view(fc->font_name) : std::string_view(), fc ? fc->font_point_size : 0.0f,
                                       FontUse::World, cv.font_height());
        st.outline = fc ? fc->text_outline : false;
        st.emboss = fc ? fc->text_emboss : true;
        st.align = TextAlign::Center;
        const uint32_t layer = fc ? static_cast<uint32_t>(fc->base_layer) : 1u;
        for (const FlyText& f : flytext->items()) {
            float sx = 0, sy = 0;
            if (!project(ctx.view, f.anchor, sx, sy)) continue;
            sx += f.offset_px.x;
            sy += f.offset_px.y - f.rise_px_per_s * f.age;
            if (sx < 0 || sy < 0 || sx > static_cast<float>(ctx.view.width) || sy > static_cast<float>(ctx.view.height)) continue;
            st.color = f.color;
            add_text(dl, layer, HudList::Text, fonts, cv, f.text, cv.pixel_to_canvas(sx, sy), st);
            ++stats_.flytexts;
        }
    }
}

std::optional<size_t> pick_hud_unit(std::span<const HudUnit> units, const View& view, int32_t px, int32_t py, bool skip_neutral) {
    std::vector<PickSphere> spheres;
    std::vector<size_t> index;
    spheres.reserve(units.size());
    index.reserve(units.size());
    for (size_t i = 0; i < units.size(); ++i) {
        const HudUnit& u = units[i];
        if (skip_neutral && u.owner < 0) continue;
        PickSphere ps;
        ps.id = u.id;
        ps.center = u.position;
        ps.radius = u.radius > 0.0f ? u.radius : 10.0f;
        ps.owner = u.owner;
        spheres.push_back(ps);
        index.push_back(i);
    }
    const std::optional<size_t> hit = pick_spheres(spheres, pixel_ray(view, px, py));
    if (!hit) return std::nullopt;
    return index[*hit];
}

}  // namespace alamo::ui
