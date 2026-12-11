#include "alamo/ui/tactical_hud.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>

#include "alamo/core/ascii.hpp"
#include "alamo/ui/gui_dialog.hpp"
#include "alamo/ui/hud_font.hpp"
#include "alamo/ui/picking.hpp"
#include "ui_strings.hpp"

namespace alamo::ui {

CommandButton command_button_of(std::string_view n) {
    struct Entry {
        std::string_view name;
        CommandButton id;
        bool any_case;  // the tactical c_ / b_ buttons and the switches; the galactic and menu names are exact
    };
    // [name-ok-begin: CommandBarComponents names of the retail command bar (HUD_GAPS §5 / §9, TACTICAL_HOTKEYS)]
    static constexpr Entry kButtons[] = {
        {"b_option_t", CommandButton::OptionsMenu, false},       {"b_option_g", CommandButton::OptionsMenu, false},
        {"c_button00", CommandButton::AttackToggle, true},        {"c_button01", CommandButton::AttackMoveToggle, true},
        {"c_button02", CommandButton::MoveToggle, true},          {"c_button03", CommandButton::WaypointToggle, true},
        {"c_button04", CommandButton::Stop, true},                {"c_button05", CommandButton::GuardToggle, true},
        {"b_reinforcement", CommandButton::Reinforcement, true},  {"b_camera_t", CommandButton::MovieMode, true},
        {"b_special_weapon2", CommandButton::Beacon, true},       {"b_beacon_t", CommandButton::Beacon, true},
        {"b_droid_help_tactical", CommandButton::DroidHelp, true}, {"b_special_weapon", CommandButton::SpecialWeapon, true},
        {"pb_switch", CommandButton::Bombard, true},              {"deathstar_switch", CommandButton::DeathStar, true},
        {"advanced_planetary", CommandButton::AdvancedPlanetary, false}, {"back_button", CommandButton::BackButton, false},
        {"b_zoom_adv_map", CommandButton::ZoomAdvMap, false},     {"b_story_arc_g", CommandButton::StoryArc, false},
        {"b_fast_forward", CommandButton::FastForward, false},    {"b_fast_forward_t", CommandButton::FastForward, false},
    };
    // [name-ok-end]
    for (const Entry& e : kButtons)
        if (e.any_case ? ascii_iequals(n, e.name) : n == e.name) return e.id;
    return CommandButton::Other;
}

namespace {
constexpr Rgba8 kPanelBack{12, 18, 28, 190}, kPanelEdge{150, 170, 190, 230};
constexpr Vec2f kSlotFallback{40, 40};

// A rectangle outline of 2-unit lines plus a translucent fill (the [port] stand-in frame).
void dot(HudDrawList& dl, uint32_t layer, Vec2f c, float half, Rgba8 color) {
    HudQuad q;
    q.min = {c.x - half, c.y - half};
    q.max = {c.x + half, c.y + half};
    q.color = color;
    dl.add(layer, HudList::Alpha, q);
}

std::vector<uint32_t> capped(std::vector<uint32_t> ids, size_t n = 127) {
    if (ids.size() > n) ids.resize(n);
    return ids;
}
// MasterTextFile text of `key` - a missing key shows as TextDatabase::text gives it, no text database the key
// itself (as the tooltips), never an English stand-in.
std::u32string text_or(const TextDatabase* text, const char* key) {
    return text ? utf16_to_utf32(text->text(key)) : ascii32(key);
}
}  // namespace

std::vector<SelectedGroup> group_selection(std::span<const HudUnit> units, size_t max_groups) {
    std::vector<SelectedGroup> groups;
    std::map<std::pair<uint32_t, std::u32string>, size_t> by_type;  // lookup only: (type, name)
    std::vector<double> hsum, ssum;
    std::vector<uint32_t> scount;
    for (const HudUnit& u : units) {  // ascending id: first occurrence = lowest id
        if (!u.selected) continue;
        auto it = by_type.find({u.type, u.name});
        if (it == by_type.end()) {
            if (groups.size() >= max_groups) continue;
            it = by_type.emplace(std::pair{u.type, u.name}, groups.size()).first;
            groups.push_back(SelectedGroup{u.type, {}, 1.0f, -1.0f});
            groups.back().name = u.name;
            hsum.push_back(0.0);
            ssum.push_back(0.0);
            scount.push_back(0);
        }
        const size_t g = it->second;
        groups[g].ids.push_back(u.id);
        hsum[g] += u.health;
        if (u.shield >= 0.0f) {
            ssum[g] += u.shield;
            ++scount[g];
        }
    }
    for (size_t g = 0; g < groups.size(); ++g) {
        std::sort(groups[g].ids.begin(), groups[g].ids.end());
        groups[g].health = static_cast<float>(hsum[g] / static_cast<double>(groups[g].ids.size()));
        if (scount[g]) groups[g].shield = static_cast<float>(ssum[g] / static_cast<double>(scount[g]));
    }
    return groups;
}

std::vector<SelectedGroup> group_selection_fleets(std::span<const HudUnit> units, std::span<const HudFleetGroup> fleets,
                                                  size_t slots) {
    std::vector<SelectedGroup> out;
    std::vector<bool> taken(units.size(), false);
    std::vector<HudUnit> part;
    const auto add = [&out](std::vector<SelectedGroup> gs, uint16_t fleet) {
        for (SelectedGroup& g : gs) {
            g.fleet = fleet;
            out.push_back(std::move(g));
        }
    };
    for (const HudFleetGroup& f : fleets) {  // each group's selected members, by type
        part.clear();
        for (size_t i = 0; i < units.size(); ++i)
            if (units[i].selected && !taken[i] && std::binary_search(f.members.begin(), f.members.end(), units[i].id)) {
                part.push_back(units[i]);
                taken[i] = true;
            }
        add(group_selection(part), f.id);
    }
    part.clear();
    for (size_t i = 0; i < units.size(); ++i)
        if (units[i].selected && !taken[i]) part.push_back(units[i]);
    add(group_selection(part), 0);
    fold_selection_overflow(out, slots);
    return out;
}

void fold_selection_overflow(std::vector<SelectedGroup>& groups, size_t slots) {
    if (slots == 0 || groups.size() <= slots) return;
    SelectedGroup rest;  // "+N": every unit from the last slot on
    rest.overflow = true;
    rest.health = -1.0f;
    for (size_t k = slots - 1; k < groups.size(); ++k) rest.ids.insert(rest.ids.end(), groups[k].ids.begin(), groups[k].ids.end());
    std::sort(rest.ids.begin(), rest.ids.end());
    groups.resize(slots - 1);
    groups.push_back(std::move(rest));
}

std::vector<uint32_t> portrait_select_ids(const SelectedGroup& group, std::span<const uint32_t> selection, bool shift, bool ctrl) {
    std::vector<uint32_t> ids;
    if (shift) {  // [port] shift: remove the group from the selection
        for (uint32_t id : selection)
            if (!std::binary_search(group.ids.begin(), group.ids.end(), id)) ids.push_back(id);
    } else if (ctrl) {  // [port] ctrl: the group's first unit only
        if (!group.ids.empty()) ids.push_back(group.ids.front());
    } else {
        ids = group.ids;
    }
    return capped(std::move(ids));
}

HudAction wing_select_action(int32_t wing, std::span<const uint32_t> ids, bool shift, bool ctrl) {
    return HudAction(hud_act::WingSelect{wing, std::vector<uint32_t>(ids.begin(), ids.end()), shift, ctrl}, kWingHitBase + wing);
}

DragBoxColors drag_box_colors(Rgba8 color, float flicker) {
    const float f = std::isfinite(flicker) ? std::clamp(flicker, 0.0f, kDragBoxFlickerMax) : 0.0f;
    DragBoxColors c;
    c.outline = color;
    c.fill = {color.r, color.g, color.b, static_cast<uint8_t>(std::lround((0.2f + f) * 255.0f))};
    return c;
}

uint32_t add_drag_box(HudDrawList& dl, const HudCanvas& canvas, const DragRect& rect, uint32_t layer, const DragBoxColors& colors) {
    if (canvas.screen_width == 0 || canvas.screen_height == 0) return 0;
    const PixelBounds b = drag_select_bounds(rect);
    uint32_t n = 0;
    // Pixel-edge rectangle (+Y down) -> canvas quad (+Y up, min = bottom-left).
    auto quad = [&](float px0, float py0, float px1, float py1, Rgba8 c) {
        if (px1 <= px0 || py1 <= py0) return;
        HudQuad q;
        q.min = canvas.pixel_to_canvas(px0, py1);
        q.max = canvas.pixel_to_canvas(px1, py0);
        q.color = c;
        q.page = kHudPageWhite;
        dl.add(layer, HudList::Alpha, q);
        ++n;
    };
    quad(b.x0 + 1.0f, b.y0 + 1.0f, b.x1 - 1.0f, b.y1 - 1.0f, colors.fill);
    quad(b.x0, b.y0, b.x1, b.y0 + 1.0f, colors.outline);                                      // top
    if (b.y1 - 1.0f > b.y0) quad(b.x0, b.y1 - 1.0f, b.x1, b.y1, colors.outline);              // bottom
    quad(b.x0, b.y0 + 1.0f, b.x0 + 1.0f, b.y1 - 1.0f, colors.outline);                        // left
    if (b.x1 - 1.0f > b.x0) quad(b.x1 - 1.0f, b.y0 + 1.0f, b.x1, b.y1 - 1.0f, colors.outline);  // right
    return n;
}

std::u32string hud_thousands(int64_t v) {
    char raw[32];
    std::snprintf(raw, sizeof raw, "%lld", static_cast<long long>(v));
    const size_t n = std::strlen(raw), lead = raw[0] == '-' ? 1u : 0u;
    std::u32string o;
    for (size_t k = 0; k < n; ++k) {
        if (k > lead && (n - k) % 3 == 0) o.push_back(U',');
        o.push_back(static_cast<char32_t>(raw[k]));
    }
    return o;
}

std::u32string hud_credits_text(int64_t credits) { return U"$ " + hud_thousands(credits); }

std::u32string hud_tech_text(const TextDatabase* text, int32_t tech) {
    if (tech < 0) return {};
    char n[16];
    std::snprintf(n, sizeof n, " %d", tech);
    return text_or(text, "TEXT_TECH") + ascii32(n);  // no English stand-in
}

std::u32string hud_objective_text(const TextDatabase* text, const HudObjective& o) {
    if (!o.text.empty()) return o.text;
    return text ? gui_unescape(utf16_to_utf32(text->text(o.text_key))) : utf8_to_utf32(o.text_key);
}

std::u32string hud_pop_text(int32_t used, int32_t cap) {
    if (used < 0) return {};
    char n[32];
    if (cap >= 0) std::snprintf(n, sizeof n, "%d/%d", used, cap);
    else std::snprintf(n, sizeof n, "%d", used);
    return ascii32(n);
}

commands::EventData reinforce_event(uint32_t unit, Vec3 p) {
    commands::EventData e(commands::EventType::Reinforce);
    e.set("unit", unit).set_f("x", p.x).set_f("y", p.y).set_f("z", p.z);
    return e;
}

commands::EventData ability_mode_event(std::span<const uint32_t> units, uint8_t ability, bool on) {
    commands::EventData e(commands::EventType::SetUnitAbilityMode);
    e.set("ability", ability).set("on", on ? 1u : 0u).set("play_response", 1u);
    e.set_ids("units", capped(std::vector<uint32_t>(units.begin(), units.end())));
    return e;
}

commands::EventData ability_autofire_event(std::span<const uint32_t> units, uint8_t ability, bool on) {
    commands::EventData e(commands::EventType::SetAbilityAutofire);
    e.set_ids("units", capped(std::vector<uint32_t>(units.begin(), units.end())));
    e.set("ability", ability).set("on", on ? 1u : 0u);
    return e;
}

void TacticalHud::init(const ComponentTable& table, const TextureAtlas& atlas, FontCache& fonts, const TextDatabase* text) {
    table_ = &table;
    atlas_ = &atlas;
    fonts_ = &fonts;
    text_ = text;
    world_.bind(table);
    buttons_.bind(table);
    buttons_.apply_associated_text(text);  // #698
    slot_component_.assign(48, -1);
    health_component_.assign(48, -1);
    shield_component_.assign(48, -1);
    special_button_.assign(48, -1);
    special_border_.assign(24, -1);
    queue_component_.assign(kTacticalQueueSlots, -1);
    reinforce_component_.clear();
    for (int i = 0; i < 48; ++i) {
        const auto s = static_cast<size_t>(i);
        slot_component_[s] = find_fmt(table, "s_select_%02d", i);
        health_component_[s] = find_fmt(table, "s_health_%02d", i);
        shield_component_[s] = find_fmt(table, "s_shield_%02d", i);
        special_button_[s] = find_fmt(table, "special_button_%02d", i);
    }
    for (int i = 0; i < 24; ++i) special_border_[static_cast<size_t>(i)] = find_fmt(table, "special_border_%02d", i);
    for (int i = 0; i < kTacticalQueueSlots; ++i) queue_component_[static_cast<size_t>(i)] = find_fmt(table, "tqueue%02d", i);
    for (int i = 0; i < kTacticalBuyButtons; ++i) buy_component_[static_cast<size_t>(i)] = find_fmt(table, "Build_%02d", i);
    for (int r = 0; r < kReinforceRows; ++r)
        for (int c = 0; c < kReinforceColumns; ++c) reinforce_component_.push_back(find_fmt(table, "r_%02d%02d", r, c));
    radar_ = table.find("radar");
    radar_blip_ = table.find("radar_blip");
    credits_ = table.find("Text_Credits_tactical");
    planet_text_ = table.find("Text_Planet_tactical");
    movie_ = table.find("Movie_tactical");
    tech_text_ = table.find("Text_Tactical_Tech");
    // i_tactical_controls.alo has a Text_Planetary_Pop bone (icon + count) and no Text_Pop_Cap bone.
    pop_text_ = table.find("Text_Planetary_Pop");
    if (pop_text_ < 0) pop_text_ = table.find("Text_Pop_Cap");
    shell_ = table.find("i_main_skirmish");
    retreat_ = table.find("b_retreat");
    special_weapon_ = table.find("b_special_weapon");
    pb_switch_ = table.find("pb_switch");
    pb_recharge_ = table.find("pb_switch_recharge");
    ds_switch_ = table.find("deathstar_switch");
    reinforce_button_ = table.find("b_reinforcement");
    beacon_button_ = table.find("b_special_weapon2");
    beacon_t_ = table.find("b_beacon_t");
    camera_t_ = table.find("b_camera_t");
    reinforce_counter_ = table.find("reinforcement_counter");
    reinforce_list_open_ = false;
    garrison_respawn_ = table.find("garrison_respawn_counter");
    sell_ = table.find("tactical_sell");
    palette_button_ = table.find("cs_ability_button");
    palette_text_ = table.find("cs_ability_text");
    bribe_ = table.find("bribe_display");
    flytext_ = table.find("generic_flytext");
    sidebar_ = table.find("skirmish_upgrade");
    sidebar_list_.clear();
    r_pop_icon_ = table.find("r_pop_icon");
    r_pop_text_ = table.find("r_pop_text");
    reinforce_shell_ = table.find("i_main_reinforce");
    r_close_ = table.find("r_close");
    reinforce_alt_ = 0;
    for (int i = 0; i < 6; ++i) order_button_[i] = find_fmt(table, "c_button%02d", i);
    pause_ = table.find("b_play_pause_t");
    pause_g_ = table.find("b_play_pause");
    pause_text_ = table.find("text_attack");
    resume_ = table.find("attack_button");
    pause_shell_ = table.find("pause_shell");
    pause_shell_on_ = false;
    obj_back_ = table.find("objective_back");
    obj_header_ = table.find("objective_header_text");
    obj_text_ = table.find("objective_text");
    obj_icon_ = table.find("objective_icon");
    // Components drawn by a panel / the world layer, not by build_buttons.
    dynamic_.assign(table.size(), 0);
    auto mark = [&](int32_t i) {
        if (i >= 0) dynamic_[static_cast<size_t>(i)] = 1;
    };
    for (const auto* v : {&slot_component_, &health_component_, &shield_component_, &special_button_, &special_border_,
                          &queue_component_, &reinforce_component_})
        for (int32_t i : *v) mark(i);
    for (int32_t i : buy_component_) mark(i);
    for (int32_t i : {radar_, radar_blip_, credits_, pause_text_, resume_, obj_back_, obj_header_, obj_text_, obj_icon_, movie_,
                      garrison_respawn_, sell_, sidebar_, palette_button_, palette_text_, bribe_})
        mark(i);
    for (uint32_t i = 0; i < table.size(); ++i) {
        const std::string& n = table[i].name;
        auto starts = [&](std::string_view p) { return ascii_istarts_with(n, p); };  // p: lower-case prefixes
        if (starts("st_") || starts("tooltip_") || starts("encyclopedia_") || starts("generic_flytext") ||
            starts("reinforcement_window"))
            dynamic_[i] = 1;
    }
    // [port] mission / mode specific components the code shows on demand (Death Star countdown and fire switches,
    // story holocron tab, movie window): hidden until the host / Lua clears ButtonRuntime::hidden.
    for (const char* n : {"DS_Countdown_Timer", "deathstar_switch", "pb_switch", "sl_switch", "pb_switch_recharge",
                          "sl_switch_recharge", "b_story_arc_t", "Movie_tactical"}) {
        const int32_t i = table.find(n);
        if (i >= 0) buttons_.state(static_cast<uint32_t>(i)).hidden = true;
    }
    resize(canvas_.screen_width, canvas_.screen_height);
}

void TacticalHud::resize(uint32_t width, uint32_t height) {
    resize_canvas(canvas_, fonts_, width, height);
    if (table_) {
        apply_tactical_fallback_layout(*table_, canvas_, layout_);
        layout_.update(canvas_, *table_);
    }
}

void TacticalHud::hit(int32_t component, uint32_t layer, Vec2f center, Vec2f size, uint32_t slot) {
    hits_.push_back(make_hit_box(component, layer, center, size, slot));
}

int32_t TacticalHud::hit_test(int32_t px, int32_t py) const { return topmost_hit(hits_, canvas_, px, py); }

std::vector<uint32_t> TacticalHud::selection_ids() const {
    std::vector<uint32_t> ids;
    for (const SelectedGroup& g : groups_) ids.insert(ids.end(), g.ids.begin(), g.ids.end());
    std::sort(ids.begin(), ids.end());
    return ids;
}

Vec2f TacticalHud::component_size(uint32_t component, const ComponentPlacement& p) const {
    return component_art_size((*table_)[component], p, *atlas_, {});
}

std::vector<HudAbilityButton> selection_ability_buttons(std::span<const SelectedGroup> groups, const HudProviders& providers,
                                                        size_t max) {
    std::vector<HudAbilityButton> buttons;
    if (!providers.abilities) return buttons;
    std::vector<HudAbility> list;
    for (const SelectedGroup& g : groups) {
        list.clear();
        providers.abilities(g, list);
        for (const HudAbility& a : list) {
            auto it = std::find_if(buttons.begin(), buttons.end(),
                                   [&](const HudAbilityButton& s) { return s.ability.ability_type == a.ability_type; });
            if (it == buttons.end()) {
                if (buttons.size() >= max) continue;
                buttons.push_back({a, {}});
                it = buttons.end() - 1;
            } else {  // merged: ready when any group is; active when any is
                it->ability.recharge = std::max(it->ability.recharge, a.recharge);
                it->ability.active = it->ability.active || a.active;
                it->ability.enabled = it->ability.enabled || a.enabled;
            }
            it->users.insert(it->users.end(), g.ids.begin(), g.ids.end());
        }
    }
    for (HudAbilityButton& b : buttons) std::sort(b.users.begin(), b.users.end());
    return buttons;
}

// An ability button's click: right = autofire toggle; left = targeting mode (targeted) or the mode toggle.
void ability_button_click(const HudAbilityButton& a, int32_t component, const std::string& name, Button button, bool queued,
                          std::vector<commands::EventData>& out, std::vector<HudAction>* actions) {
    if (button == Button::Right) {
        out.push_back(ability_autofire_event(a.users, a.ability.ability_type, !a.ability.autofire));
    } else if (a.ability.targeted) {
        hud_act::BeginAbilityTargeting t;
        t.ability_type = a.ability.ability_type;
        t.target_kind = a.ability.target_kind != 0 ? a.ability.target_kind : -1;  // TargetingController: -1 = by type
        t.users = a.users;
        t.queued = queued;  // [port: Gabriel] queue modifier at the click (the host may apply its own binding)
        if (actions) actions->push_back(HudAction(std::move(t), component, name));
    } else {
        out.push_back(ability_mode_event(a.users, a.ability.ability_type, !a.ability.active));
    }
}

std::vector<size_t> fleet_selected_counts(std::span<const HudUnit> units, std::span<const HudFleetGroup> fleets) {
    std::vector<size_t> n(fleets.size(), 0);
    for (size_t k = 0; k < fleets.size(); ++k)
        for (const HudUnit& u : units)
            if (u.selected && std::binary_search(fleets[k].members.begin(), fleets[k].members.end(), u.id)) ++n[k];
    return n;
}

HudFleetTabState fleet_tab_state(std::span<const HudFleetGroup> fleets, std::span<const size_t> selected, uint16_t id) {
    HudFleetTabState t;
    size_t selected_here = 0, groups_selected = 0;
    bool oldest = true;  // no earlier group has a selected member
    for (size_t k = 0; k < fleets.size(); ++k) {
        const size_t n_sel = k < selected.size() ? selected[k] : 0;
        if (n_sel > 0) ++groups_selected;
        if (fleets[k].id == id) {
            t.group = &fleets[k];
            selected_here = n_sel;
        } else if (!t.group && n_sel > 0) {
            oldest = false;
        }
    }
    t.merge = oldest && groups_selected >= 2;
    t.split = t.group && selected_here > 0 && selected_here < t.group->members.size();
    return t;
}

std::vector<uint32_t> fleet_tab_select_ids(std::span<const uint32_t> members, std::span<const uint32_t> selection, bool shift) {
    std::vector<uint32_t> ids = shift ? std::vector<uint32_t>(selection.begin(), selection.end()) : std::vector<uint32_t>{};
    for (const uint32_t id : members)
        if (std::find(ids.begin(), ids.end(), id) == ids.end()) ids.push_back(id);
    return capped(std::move(ids));
}

Vec2f radar_clip_position(Vec2f p, float min_x, float min_y, float max_x, float max_y) {
    constexpr float kInset = 400.0f;
    auto clamp_axis = [](float v, float lo, float hi) {
        if (lo > hi) return 0.5f * (lo + hi);
        return std::clamp(v, lo, hi);
    };
    return {clamp_axis(p.x, min_x + kInset, max_x - kInset), clamp_axis(p.y, min_y + kInset, max_y - kInset)};
}

float radar_range_radius(const HudUnit& u, const HudTypeInfo& t, bool allied_local, bool reinforce_list_open) {
    if (t.radar_icon.empty() && !t.radar_model_blip) return 0.0f;  // the dot path skips the range (595026 / 595072)
    float r = 0.0f;
    if (t.base_shield_range > 0.0f && u.shield_on) r = t.radar_range_icon.empty() ? 0.0f : t.base_shield_range;
    else if (t.reinforce_range > 0.0f && allied_local && reinforce_list_open) r = t.reinforce_range;
    return std::fabs(r) > 1e-4f ? r : 0.0f;
}

bool radar_blip_shown(const HudUnit& u, const HudTypeInfo* t, bool hostile) {
    if (t && (!t->visible_on_radar || t->radar_field)) return false;  // #1021: fields are discs, not blips (0x35b4d0 [H])
    if (t && hostile && !t->visible_on_enemy_radar) return false;
    if (hostile && u.jammed) return false;  // R5 sensor jamming: the jammer's side drops these units from the enemy radar (0x35b4d0)
    if (hostile && u.stealthed) return false;  // R5 stealth: the same filter drops hostile Is_Stealthed units (ABILITY_VISUALS 1.4)
    // q6 t19 (OBJECT_SCRIPTS §10.3): a Lua-hidden unit (model hidden) has no blip unless Visible_On_Radar_When_Fogged.
    if (u.script_hidden && !(t && t->visible_on_radar_when_fogged)) return false;
    // map1 t01 (0x35b4d0): an object in a container (obj +0x3A7) never has a blip; one the fog hides from the local
    // player (its HIDE_WHEN_FOGGED state not visible) has none unless its type is Visible_On_Radar_When_Fogged. #1069 [M]:
    // retail tests the render object's hidden flag (0x264cb0), so one the renderer keeps drawn as a fog ghost keeps it.
    if (u.contained) return false;
    return !(u.fog_hidden && !u.fog_ghost && !(t && t->visible_on_radar_when_fogged));
}

std::vector<HudQuad> radar_grid_quads(Vec2f center, Vec2f size, float upp_x, float upp_y) {
    constexpr int kTiles = 25;                     // 0x26b5d0(R, 25): the UV repeat
    constexpr Rgba8 kLine{255, 255, 255, 55};      // the texture's line texels (white, alpha 55), vertex colour white
    std::vector<HudQuad> out;
    if (!(size.x > 0.0f) || !(size.y > 0.0f)) return out;
    const float left = center.x - 0.5f * size.x, top = center.y + 0.5f * size.y;  // +Y up: the top edge is max y
    const float lw = std::min(std::max(upp_x, 0.0f), size.x / kTiles), lh = std::min(std::max(upp_y, 0.0f), size.y / kTiles);
    out.reserve(2 * kTiles);
    for (int i = 0; i < kTiles; ++i) {  // the left column of each tile
        HudQuad q;
        const float x = left + size.x * static_cast<float>(i) / kTiles;
        q.min = {x, center.y - 0.5f * size.y};
        q.max = {x + lw, top};
        q.color = kLine;
        q.page = kHudPageWhite;
        out.push_back(q);
    }
    for (int i = 0; i < kTiles; ++i) {  // the top row of each tile
        HudQuad q;
        const float y = top - size.y * static_cast<float>(i) / kTiles;
        q.min = {left, y - lh};
        q.max = {left + size.x, y};
        q.color = kLine;
        q.page = kHudPageWhite;
        out.push_back(q);
    }
    return out;
}

HudAction radar_jump_action(int32_t component, Vec2f world) { return HudAction(hud_act::RadarCameraJump{world.x, world.y}, component); }

MoveAck radar_move_click(Vec2f world, float ground_z, bool space, bool ctrl, bool alt, std::vector<commands::EventData>& out) {
    MoveAck ack;
    ack.point = {world.x, world.y, ground_z};
    ack.space = space;
    ack.guard = ctrl && alt;
    ack.attack = ctrl && !alt;
    uint8_t flags = move_flag::kPlayerOrder;
    if (ack.guard) flags |= move_flag::kGuardMove;
    if (ack.attack) flags |= move_flag::kAttackMove;
    out.push_back(commands::ev::move_to_position(world.x, world.y, ground_z, flags));
    return ack;
}

HudAction fleet_rename_action(int32_t component, uint16_t id, const std::string& name) {
    return HudAction(hud_act::FleetGroupRename{id, name}, component);
}

commands::EventData fleet_button_event(bool merge) { return merge ? commands::fleet_order::merge() : commands::fleet_order::create(); }

HudAction tactical_cancel_action(int32_t component, const std::string& name, const HudQueueEntry& e) {
    return HudAction(hud_act::TacticalCancel{e.location, e.type_index, e.queue, e.index}, component, name);
}

HudAction tactical_buy_action(int32_t component, const std::string& name, uint32_t builder, const HudBuildOption& o, bool shift,
                              bool ctrl) {
    (void)ctrl;
    return HudAction(hud_act::TacticalBuy{builder, o.type_index, shift}, component, name);
}

HudAction reinforcement_group_action(int32_t component, const std::string& name, const HudReinforcement& r) {
    return HudAction(hud_act::ReinforcementGroup{r.unit}, component, name);
}

HudAction begin_reinforcement_action(int32_t component, const std::string& name, const HudReinforcement& r) {
    return HudAction(hud_act::BeginReinforcement{r.unit}, component, name);
}

bool TacticalHud::activate_ability(uint8_t ability_type, bool queued, std::vector<commands::EventData>& out,
                                   std::vector<HudAction>* actions) const {
    if (!table_ || ability_type == 0) return false;
    for (const AbilitySlot& a : ability_slots_) {
        if (a.ability.ability_type != ability_type) continue;
        if (!a.ability.enabled || a.users.empty()) return false;
        if (a.component >= 0)
            if (const ButtonRuntime* r = buttons_.find_state(static_cast<uint32_t>(a.component)); r && (r->disabled || r->hidden)) return false;
        ability_button_click(a, a.component, a.component >= 0 ? (*table_)[static_cast<uint32_t>(a.component)].name : std::string(),
                             Button::Left, queued, out, actions);
        return true;
    }
    return false;
}

bool TacticalHud::order_button_live(uint32_t button) const {
    if (button >= 6 || order_button_[button] < 0) return false;
    const ButtonRuntime* r = buttons_.find_state(static_cast<uint32_t>(order_button_[button]));
    return !r || (!r->hidden && !r->disabled);
}

void TacticalHud::update_input(const RoutedInput& routed, bool shift, bool ctrl, double now,
                               std::vector<commands::EventData>& out, std::vector<HudAction>* actions) {
    if (!table_) return;
    std::vector<ButtonClick> clicks;
    buttons_.update(routed.hover_component, routed.hud, shift, ctrl, now, clicks);
    auto act = [&](HudAction a) {
        if (actions) actions->push_back(std::move(a));
    };
    // Radar camera (legacy docs/re/UI.md §1.7; #1054 the radar's handlers 0xa1b8a8 -> 0x2fdce0 [H]): the left press jumps
    // the camera to the pressed point (0x346850), the left release over the radar to the release point (0x346880), even
    // within one frame; while held, nothing follows the cursor until it is more than kRadarDragPixels from the press
    // (dispatcher 0x2f6c30), then the camera follows it every frame.
    constexpr int32_t kRadarDragPixels = 12;
    auto radar_jump_at = [&](int32_t x, int32_t y) {
        if (!radar_view_.valid()) return;
        const Vec2f cp = canvas_.pixel_to_canvas(static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f);
        act(radar_jump_action(radar_, radar_view_.to_world(cp)));
    };
    for (const HudPointerEvent& e : routed.hud) {
        if (e.button != Button::Left) continue;
        if (e.kind == HudPointerEvent::Kind::Press) {
            radar_press_ = radar_ >= 0 && e.component == radar_;
            radar_drag_ = false;
            radar_press_x_ = e.x;
            radar_press_y_ = e.y;
            if (radar_press_) radar_jump_at(e.x, e.y);
        } else if (e.kind == HudPointerEvent::Kind::Release) {
            if (radar_press_ && e.component == radar_) radar_jump_at(e.x, e.y);
            radar_press_ = radar_drag_ = false;
        }
    }
    if (radar_press_ && routed.owner[static_cast<size_t>(Button::Left)] == PointerTarget::Hud) {
        const int32_t dx = routed.world.mouse_x - radar_press_x_, dy = routed.world.mouse_y - radar_press_y_;
        if (!radar_drag_ && dx * dx + dy * dy > kRadarDragPixels * kRadarDragPixels) radar_drag_ = true;
        if (radar_drag_) radar_jump_at(routed.world.mouse_x, routed.world.mouse_y);
    } else if (routed.owner[static_cast<size_t>(Button::Left)] != PointerTarget::Hud) {
        radar_press_ = radar_drag_ = false;
    }

    // [port: Gabriel] squadron wing buttons (build_wings): hover look, left click -> WingSelect.
    wing_hover_ = routed.hover_component >= kWingHitBase &&
                          routed.hover_component < kWingHitBase + static_cast<int32_t>(wing_ids_.size())
                      ? routed.hover_component - kWingHitBase
                      : -1;
    for (const HudPointerEvent& e : routed.hud) {
        if (e.kind != HudPointerEvent::Kind::Click || e.button != Button::Left || e.component < kWingHitBase) continue;
        const auto w = static_cast<size_t>(e.component - kWingHitBase);
        if (w >= wing_ids_.size() || wing_ids_[w].empty()) continue;
        act(wing_select_action(static_cast<int32_t>(w), wing_ids_[w], shift, ctrl));
    }

    // [port: Gabriel 2026-12-04] #157 the fleet cohesion line: hover look, left click -> FleetCohesionToggle.
    cohesion_hover_ = routed.hover_component == kCohesionHitId;
    for (const HudPointerEvent& e : routed.hud)
        if (e.kind == HudPointerEvent::Kind::Click && e.button == Button::Left && e.component == kCohesionHitId)
            act(HudAction(hud_act::FleetCohesionToggle{}, kCohesionHitId));

    // #296 the ability palette (build_palette): the row under the cursor, and a click on a row's button or bar. The click is
    // the command bar's ability button click for that ability (0x346ea0 serves the special buttons and the palette's
    // clones alike [M]): left activates or starts targeting, right toggles autofire. Its users are the selection's users of
    // the ability plus the palette's unit (0x31b590 adds the unit to the ability's list while the palette is open [H]).
    const auto palette_row = [](int32_t component) {
        return component >= kPaletteHitBase && component < kPaletteHitBase + 4 ? (component - kPaletteHitBase) / 2 : -1;
    };
    palette_hover_ = palette_row(routed.hover_component);
    for (const HudPointerEvent& e : routed.hud) {
        const int32_t row = palette_row(e.component);
        if (e.kind != HudPointerEvent::Kind::Click || row < 0 || (e.button != Button::Left && e.button != Button::Right)) continue;
        if (palette_unit_ == 0 || static_cast<size_t>(row) >= palette_rows_.size()) continue;
        HudAbilityButton a;
        a.ability = palette_rows_[static_cast<size_t>(row)];
        for (const AbilitySlot& s : ability_slots_)
            if (s.ability.ability_type == a.ability.ability_type) a.users = s.users;
        a.users.push_back(palette_unit_);
        std::sort(a.users.begin(), a.users.end());
        a.users.erase(std::unique(a.users.begin(), a.users.end()), a.users.end());
        if (a.ability.enabled)
            ability_button_click(a, palette_button_, (*table_)[static_cast<uint32_t>(palette_button_)].name, e.button, shift,
                                 out, actions);
    }

    // [port: Gabriel] fleet group header tabs (#174): left click selects the whole group; shift adds it to the selection.
    // Right click (#176): the host opens the rename prompt for the group.
    const auto in_range = [this](int32_t component, int32_t base) {
        return component >= base && component - base < static_cast<int32_t>(fleet_tab_ids_.size());
    };
    for (const HudPointerEvent& e : routed.hud) {
        if (e.kind != HudPointerEvent::Kind::Click || e.button != Button::Left) continue;
        // #177: Merge / Split act on the synced selection (the sim's), as the N / U / Y hotkeys do.
        if (in_range(e.component, kFleetMergeHitBase)) out.push_back(fleet_button_event(true));
        else if (in_range(e.component, kFleetSplitHitBase)) out.push_back(fleet_button_event(false));
    }
    for (const HudPointerEvent& e : routed.hud) {
        if (e.kind != HudPointerEvent::Kind::Click || !in_range(e.component, kFleetTabHitBase)) continue;
        if (e.button == Button::Right) {
            const auto& [gid, gname] = fleet_tab_group_[static_cast<size_t>(e.component - kFleetTabHitBase)];
            act(fleet_rename_action(e.component, gid, gname));
            continue;
        }
        if (e.button != Button::Left) continue;
        const std::vector<uint32_t>& m = fleet_tab_ids_[static_cast<size_t>(e.component - kFleetTabHitBase)];
        out.push_back(commands::ev::select(fleet_tab_select_ids(m, selection_ids(), shift)));
    }

    for (const ButtonClick& k : clicks) {
        const auto ci = static_cast<uint32_t>(k.component);
        const CommandBarComponent& c = (*table_)[ci];
        // Selection portraits.
        bool handled = false;
        for (size_t s = 0; s < groups_.size() && s < slot_component_.size(); ++s) {
            if (slot_component_[s] != k.component || k.button != Button::Left) continue;
            handled = true;
            out.push_back(commands::ev::select(portrait_select_ids(groups_[s], selection_ids(), k.shift, k.ctrl)));
        }
        if (handled) continue;
        // Ability buttons.
        for (const AbilitySlot& a : ability_slots_) {
            if (a.component != k.component) continue;
            handled = true;
            if (a.ability.enabled) ability_button_click(a, a.component, c.name, k.button, k.shift, out, actions);
            break;
        }
        if (handled) continue;
        // Build queue: left click cancels the entry (CommandBarClass::Cancel_Production, legacy docs/re/UI.md §2.3) -> TacticalCancel.
        for (const QueueSlot& q : queue_slots_) {
            if (q.component != k.component) continue;
            handled = true;
            if (k.button == Button::Left) {
                act(tactical_cancel_action(k.component, c.name, q.entry));
                buttons_.play_sfx("GUI_Cancel_SFX", k.component);  // CommandBarClass::Cancel_Production (legacy docs/re/UI.md §3.6)
            }
            break;
        }
        if (handled) continue;
        // Buy buttons: left click on an enabled option -> TacticalBuy (disabled ones never click).
        for (const BuySlot& b : buy_slots_) {
            if (b.component != k.component) continue;
            handled = true;
            if (k.button == Button::Left && b.option.block == HudBuildOption::Block::None)
                act(tactical_buy_action(k.component, c.name, builder_, b.option, k.shift, k.ctrl));
            break;
        }
        if (handled) continue;
        for (const ReinforceSlot& r : reinforce_slots_) {
            if (r.component != k.component) continue;
            handled = true;
            if (k.button == Button::Left && r.entry.available) act(begin_reinforcement_action(k.component, c.name, r.entry));
            if (k.button == Button::Right && !r.entry.group.empty()) act(reinforcement_group_action(k.component, c.name, r.entry));
            break;
        }
        if (handled) continue;
        if (k.component == radar_ && radar_view_.valid()) {
            const Vec2f w = radar_view_.to_world(canvas_.pixel_to_canvas(static_cast<float>(k.x) + 0.5f,
                                                                         static_cast<float>(k.y) + 0.5f));
            if (k.button == Button::Right && !groups_.empty())
                move_acks_.push_back(radar_move_click(w, radar_ground_z_, space_, k.ctrl, routed.world.keys_down.test(vk::kAlt), out));
            continue;
        }
        if (k.component == r_close_ && k.button == Button::Left) {  // #1485: Close button on i_main_reinforce
            reinforce_list_open_ = false;
            continue;
        }
        if (k.component == retreat_ && k.button == Button::Left) {
            out.push_back(commands::ev::retreat(true));
            continue;
        }
        // #477 tactical_sell: a left click sells the button's object (command 34). [M click path]
        if (k.component == sell_ && k.button == Button::Left) {
            if (sell_drawn_ != 0) out.push_back(commands::ev::tactical_sell(sell_drawn_));
            continue;
        }
        // [port: Gabriel] Game Paused banner: Resume Game -> HudAction::ResumeGame (the host unpauses).
        if (k.component == resume_ && k.button == Button::Left) {
            if (paused_) act(HudAction(hud_act::ResumeGame{}, k.component, c.name));
            continue;
        }
        // [port: Gabriel] pause button (b_play_pause_t / b_play_pause): pause / resume through the command stream.
        if ((k.component == pause_ || k.component == pause_g_) && k.button == Button::Left) {
            out.push_back(pause_event(!paused_));
            continue;
        }
        act(HudAction(hud_act::ButtonPress{command_button_of(c.name), k.button, k.shift, k.ctrl}, k.component, c.name));
    }
    if (tooltip_modal_) tooltip_.clear();  // #71 t06: the last build's HUD modal (pause banner) holds it off
    else tooltip_.update(buttons_, *table_, tooltip_cfg_, now);
}

void TacticalHud::build(const TacticalHudFrame& frame, std::span<const HudUnit> units, std::span<const HudTypeInfo> types,
                        const FlyTextList* flytext) {
    dl_.clear();
    blobs_.clear();
    hits_.clear();
    wing_ids_.clear();
    fleet_tab_ids_.clear();
    fleet_tab_group_.clear();
    slot_rects_.clear();
    stats_ = {};
    if (!table_ || !atlas_ || !fonts_) return;
    faction_alt_ = frame.faction_alt;
    radar_ground_z_ = frame.ground_z;
    space_ = !frame.world.land;  // #847 the radar move's ack scale
    paused_ = frame.paused;
    for (int32_t pc : {pause_, pause_g_})
        if (pc >= 0) buttons_.state(static_cast<uint32_t>(pc)).selected = frame.paused;
    // #1037: pause_shell (Hidden True in the data) is shown while the Game Paused banner is up.
    pause_shell_on_ = frame.paused && frame.pause_banner;
    if (pause_shell_ >= 0) layout_.set_shell_active(static_cast<uint32_t>(pause_shell_), pause_shell_on_);
    layout_.update(canvas_, *table_);
    WorldHudContext wc = frame.world;
    wc.canvas = &canvas_;
    world_.build(wc, units, types, *atlas_, *fonts_, dl_, &blobs_, flytext);
    stats_.world = world_.stats();
    groups_ = frame.fleet_groups_on ? group_selection_fleets(units, frame.fleet_groups, panel_slot_count())
                                    : group_selection(units);
    fleet_selected_ = frame.fleet_groups_on ? fleet_selected_counts(units, frame.fleet_groups) : std::vector<size_t>{};
    build_fleet_outlines(frame, units, types);
    if (frame.fleet_groups_on && !frame.world.targeting_active && !frame.world.cinematic)
        for (const HudFleetGoal& g : frame.fleet_preview) {  // #179: a faint circle per destination slot
            const auto it = std::lower_bound(units.begin(), units.end(), g.id, [](const HudUnit& u, uint32_t v) { return u.id < v; });
            if (it == units.end() || it->id != g.id) continue;
            static const HudTypeInfo kNoType{};
            const HudTypeInfo& t = it->type < types.size() ? types[it->type] : kNoType;
            SelectionBlob sb;
            sb.id = g.id;
            sb.center = {g.x, g.y, it->position.z + t.select_box_z_adjust};
            sb.radius = t.select_box_scale > 0.0f ? selection_blob_radius(t, frame.world.land) : 10.0f;
            sb.land = frame.world.land;
            if (!t.selection_blob_material.empty()) sb.material = t.selection_blob_material;
            else if (frame.world.selection_material)
                sb.material = frame.world.selection_material(frame.world.local_player, frame.world.land, t.is_hero, false);
            if (frame.world.selection_color) sb.color = frame.world.selection_color(frame.world.local_player);
            sb.alpha = 0.4f;
            blobs_.push_back(std::move(sb));
            ++stats_.fleet_preview;
        }
    // ui3 t07 (HUD_GAPS §2.1): Tooltip_Text entry 1 in tactical land mode when the component has a second entry, else
    // entry 0; the groups that pick an entry by state (buy buttons, the bombing-run button) override it below.
    for (uint32_t i = 0; i < table_->size(); ++i)
        if ((*table_)[i].tooltip_text.size() > 1) buttons_.state(i).tooltip_index = frame.world.land ? 1 : 0;
    if (!frame.world.interface_hidden) {
        build_markers(frame, units, dl_);
        build_skeleton(frame);
        build_radar(frame, units, types);
        build_panel(frame, types);
        build_fleet_tabs(frame);
        build_abilities(frame);
        build_queue(frame);
        build_reinforcements(frame);
        build_buy_buttons(frame);
        // Planet panel texts (drawn by build_buttons as TextButtons at their bones).
        auto set_text = [&](int32_t ci, std::u32string t) {
            if (ci >= 0) buttons_.state(static_cast<uint32_t>(ci)).text = std::move(t);
        };
        set_text(planet_text_, frame.planet_name);
        set_text(tech_text_, hud_tech_text(text_, frame.tech));
        set_text(pop_text_, hud_pop_text(frame.pop, frame.pop_cap));
        apply_order_buttons(frame.order_buttons);
        apply_bombing_run_button(frame.bombing_run);
        apply_bombard_switch(frame.bombard);
        apply_tsw_switch(frame.tsw);
        apply_command_buttons(frame.command_buttons);
        build_buttons(frame);
        build_bombard_recharge();
        build_garrison_respawn(frame);
        build_sell(frame);
        build_palette(frame);
        build_bribe(frame);
        build_fly_texts(frame);
        build_sidebar(frame);
        // C2 (FIXPASS_GALACTIC §4.2): the name's line is centred on the bone (250, 745 vs bone 252, 744). Drawn here because the
        // generic button text hangs a Max_Text_Width block below its anchor, half a line low (QA D12 on the galactic strip).
        if (planet_text_ >= 0 && !frame.planet_name.empty()) {
            const auto u = static_cast<uint32_t>(planet_text_);
            const ComponentPlacement& p = layout_.placement(u);
            const CommandBarComponent& c = (*table_)[u];
            HudTextStyle st;
            st.font = font_of(planet_text_, 10.0f);
            if (p.placed && st.font >= 0 && !buttons_.state(u).hidden) {
                st.color = c.has_text_color ? c.text_color : Rgba8{};
                st.outline = c.text_outline;
                st.align = TextAlign::Center;
                // t47 [port]: one line, narrowed into Max_Text_Width; a wrapped name covered the rows next to it.
                st.width_scale = fit_width_scale(measure_text_block(*fonts_, canvas_, frame.planet_name, 0.0f, st).width, c.max_text_width);
                const TextBlock tb = measure_text_block(*fonts_, canvas_, frame.planet_name, 0.0f, st);
                add_text_block(dl_, layer_of(c, p), HudList::Text, *fonts_, canvas_, frame.planet_name,
                               {p.center.x, p.center.y + 0.5f * tb.height}, 0.0f, st);
                // [port: Gabriel 2026-11-13] fleet cohesion: one line above the name, same style. #597: +Y is up, so the
                // line sits over the name (it was drawn below, over the Tech / population row at bone y 216), and it is
                // squeezed to no less than kCohesionMinWidthScale of its natural width (it was 0.5 into the name's
                // Max_Text_Width), overhanging that width centred. #1094: kCohesionLift name lines over the name's top, so
                // the line clears the panel's top frame (it was a quarter line up, on the frame) and stays under the
                // advisor movie's bone.
                // #157: the line is a button - a left click toggles Loose / Tight as O does; it turns light blue under the cursor.
                if (!frame.cohesion_text.empty()) {
                    st.width_scale = 1.0f;
                    const float natural = measure_text_block(*fonts_, canvas_, frame.cohesion_text, 0.0f, st).width;
                    st.width_scale = std::max(kCohesionMinWidthScale, fit_width_scale(natural, c.max_text_width));
                    const TextBlock cb = measure_text_block(*fonts_, canvas_, frame.cohesion_text, 0.0f, st);
                    const Vec2f top{p.center.x, p.center.y + 0.5f * tb.height + kCohesionLift * tb.height + cb.height};
                    if (cohesion_hover_) st.color = Rgba8{120, 190, 255, 255};  // the wing buttons' selected edge
                    add_text_block(dl_, layer_of(c, p), HudList::Text, *fonts_, canvas_, frame.cohesion_text, top, 0.0f, st);
                    hit(kCohesionHitId, layer_of(c, p), {top.x, top.y - 0.5f * cb.height}, {cb.width, cb.height});
                }
            }
        }
        // FIXPASS_GALACTIC §4.2 (capture C2): the advisor *_LOOP movie in Movie_tactical (Icon, Size 200 x 200) with its
        // bone at the movie's BOTTOM-LEFT corner (the projector beam starts at the droid), straight alpha for an Alpha
        // movie, no frame of its own; nothing while no loop plays (advisor_page < 0).
        if (movie_ >= 0 && frame.advisor_page >= 0 && frame.advisor_page < static_cast<int32_t>(kHudPageCount)) {
            const auto mu = static_cast<uint32_t>(movie_);
            const ComponentPlacement& p = layout_.placement(mu);
            if (p.placed) {
                const CommandBarComponent& c = (*table_)[mu];
                const Vec2f sz = c.size.x > 0 && c.size.y > 0 ? c.size : Vec2f{200.0f, 200.0f};
                Vec2f mn, mx;
                advisor_movie_rect(p.center, frame.advisor_offset, sz, mn, mx);  // #725 CB_Movie_Offset
                add_movie_quad(dl_, layer_of(c, p), mn, mx, static_cast<uint16_t>(frame.advisor_page), frame.advisor_alpha,
                               frame.advisor_color);  // #734 CB_Movie_Color
                stats_.advisor_movie = true;
            }
        }
        build_objectives(frame);
        build_wings(frame);
        build_pause_banner(frame);
        // legacy docs/re/UI.md §1.1 5h: the drag rectangle is queued with the main HUD pass (not while the interface is hidden).
        if (frame.drag_select) stats_.drag_box = add_drag_box(dl_, canvas_, frame.drag_rect, kDragBoxLayer, frame.drag_colors) > 0;
        // #71 t06 (legacy docs/re/HUD_GAPS.md §2.1 [H]): no component tooltip while a HUD modal is up (HUD +0x26a0 > 0: the
        // pause shell - here the pause banner).
        tooltip_modal_ = frame.dialog_has_focus || (frame.paused && frame.pause_banner);
        if (tooltip_modal_) {
            tooltip_.clear();
        } else {
            if (!frame.object_tooltip.empty()) {  // #1249 under a component tooltip (drawn after it)
                draw_object_tooltip(dl_, kObjectTooltipLayer, *fonts_, canvas_, frame.object_tooltip, frame.object_tooltip_bar,
                                    frame.object_tooltip_health, frame.cursor_px);
                stats_.object_tooltip = true;
            }
            tooltip_.update(buttons_, *table_, tooltip_cfg_, frame.time);
            stats_.tooltip = tooltip_.draw(dl_, *atlas_, *fonts_, canvas_, *table_, buttons_, text_, frame.cursor_px,
                                           frame.faction_alt, tooltip_cfg_);
        }
    }
    // #598: a fleet tab counts once the whole HUD is built and its centre still hits it (nothing drawn later covers it).
    for (const HudHitBox& h : hits_) {
        if (h.component < kFleetTabHitBase || h.component - kFleetTabHitBase >= static_cast<int32_t>(fleet_tab_ids_.size())) continue;
        const Vec2f px = canvas_.canvas_to_pixel(0.5f * (h.min.x + h.max.x), 0.5f * (h.min.y + h.max.y));
        if (topmost_hit(hits_, canvas_, static_cast<int32_t>(px.x), static_cast<int32_t>(px.y)) == h.component) ++stats_.fleet_tabs;
    }
    stats_.hit_boxes = static_cast<uint32_t>(hits_.size());
    stats_.quads = static_cast<uint32_t>(dl_.total());
}

void TacticalHud::build_markers(const TacticalHudFrame& f, std::span<const HudUnit> units, HudDrawList& dl) {
    const View& v = f.world.view;
    stats_.waypoint_dots = add_waypoint_lines(dl, canvas_, v, f.waypoints, 0);
    if (f.move_acks) stats_.ack_dots = f.move_acks->draw(dl, canvas_, v, 0);
    if (f.reticles && !f.hardpoints.empty()) {
        const std::vector<HudHardPoint> shown = filter_hardpoints(f.hardpoints, units);
        stats_.reticles = add_hardpoint_reticles(dl, *atlas_, canvas_, v, *f.reticles, shown, 1, f.images, f.time);
    }
    // [port: Gabriel] queued orders of the selected units (sim queued_orders(unit), from the host).
    if (!f.order_queues.empty()) {
        const QueueMarkerStats qs = add_queue_markers(dl, fonts_, canvas_, v, f.order_queues, 1);
        stats_.queue_dots = qs.dots;
        stats_.queue_markers = qs.markers;
    }
}

void TacticalHud::build_skeleton(const TacticalHudFrame& f) {
    // [port] stand-in for the i_main_skirmish shell model: a translucent bottom band (layer 2, drawn after the
    // first half of the shell models in the original order) when the shell models are not drawn.
    const float hw = 0.5f * canvas_.width, hh = 0.5f * canvas_.height;
    if (!f.shells_loaded)
        frame_rect(dl_, 2, {0.0f, -hh + 104.0f}, {canvas_.width + 4.0f, 208.0f}, Rgba8{8, 12, 20, 150}, kPanelEdge);
    // Credits / top bar.
    if (f.credits >= 0) {
        const CommandBarComponent* c = credits_ >= 0 ? &(*table_)[static_cast<size_t>(credits_)] : nullptr;
        const ComponentPlacement p = credits_ >= 0 ? layout_.placement(static_cast<uint32_t>(credits_)) : ComponentPlacement{};
        const Vec2f at = p.placed ? p.center : Vec2f{hw - 70.0f, hh - 16.0f};
        const uint32_t layer = c ? layer_of(*c, p) : 2u;
        if (c && !c->icon_texture.empty())
            add_atlas_quad(dl_, layer, HudList::Alpha, *atlas_, c->icon_texture[0], {at.x + 14.0f, at.y}, {}, c->scale, Rgba8{});
        HudTextStyle st;
        st.font = fonts_->component_font(c ? std::string_view(c->font_name) : std::string_view(), c ? c->font_point_size : 0.0f,
                                         FontUse::Text, canvas_.font_height());
        st.color = c && c->has_text_color ? c->text_color : Rgba8{255, 212, 33, 255};
        st.outline = true;
        st.align = c && c->right_justified ? TextAlign::Right : TextAlign::Left;
        const Vec2f off = c ? c->text_offset : Vec2f{};
        add_text(dl_, layer, HudList::Text, *fonts_, canvas_, hud_credits_text(f.credits), {at.x + off.x, at.y - off.y}, st);
        if (credits_ >= 0 && c && !c->tooltip_text.empty()) {
            const Vec2f sz = p.size.x > 0 ? p.size : Vec2f{90, 20};
            hit(credits_, layer, p.size.x > 0 ? p.rect_center : at, sz);
        }
    }
}

void TacticalHud::build_radar(const TacticalHudFrame& f, std::span<const HudUnit> units, std::span<const HudTypeInfo> types) {
    radar_view_ = {};
    radar_models_.clear();
    if (radar_ < 0) return;
    const CommandBarComponent& rc = (*table_)[static_cast<size_t>(radar_)];
    const ComponentPlacement& p = layout_.placement(static_cast<uint32_t>(radar_));
    if (!p.placed) return;
    const Vec2f size = p.size.x > 0 ? p.size : rc.has_size ? rc.size : Vec2f{171, 175};
    const Vec2f center = p.size.x > 0 ? p.rect_center : p.center;
    const uint32_t layer = std::max(3u, layer_of(rc, p));
    if (!f.shells_loaded) frame_rect(dl_, 2, center, {size.x + 10.0f, size.y + 10.0f}, kPanelBack, kPanelEdge);
    // The radar's base. #1069 (the base layer R+0xc8, 0x2696f0 [H]): in space, with no terrain, the opaque SPACE terrain
    // colour (RadarSettings::space_fill); the fog in the radar picture lays Space_FOW_Color over it. Land: [port] a dark
    // fill under the terrain picture.
    const Rgba8 base = f.world.land ? Rgba8{4, 10, 18, 200} : f.radar_settings ? f.radar_settings->space_fill : RadarSettings{}.space_fill;
    add_atlas_quad(dl_, layer, HudList::Alpha, *atlas_, {}, center, {}, 1.0f, base, size);
    // Terrain + fog of war + the field layer: the dynamic radar page.
    if (f.radar_image && !f.radar_image->empty()) {
        HudQuad q;
        q.min = {center.x - 0.5f * size.x, center.y - 0.5f * size.y};
        q.max = {center.x + 0.5f * size.x, center.y + 0.5f * size.y};
        q.page = kHudPageRadar;
        dl_.add(layer, HudList::Alpha, q);
    }
    // #1021: the backdrop grid over them, under the blips (Space_ / Land_Backdrop_Texture_Name; "" = none).
    const std::string backdrop = f.radar_settings ? (f.world.land ? f.radar_settings->land_backdrop : f.radar_settings->space_backdrop)
                                                  : RadarSettings{}.space_backdrop;
    if (!backdrop.empty())
        for (const HudQuad& q : radar_grid_quads(center, size, canvas_.units_per_pixel_x, canvas_.units_per_pixel_y)) {
            dl_.add(layer, HudList::Alpha, q);
            ++stats_.radar_grid_lines;
        }
    hit(radar_, layer, center, size);
    radar_view_.center = center;
    radar_view_.size = size;
    radar_view_.min_x = f.map_min_x;
    radar_view_.min_y = f.map_min_y;
    radar_view_.max_x = f.map_max_x;
    radar_view_.max_y = f.map_max_y;
    if (!radar_view_.valid()) return;
    // Blips (radar_blip, layer 5): every unit in its team colour; selected units colorized (Radar_Colorize_Selected_Units).
    const CommandBarComponent* bc = radar_blip_ >= 0 ? &(*table_)[static_cast<size_t>(radar_blip_)] : nullptr;
    const uint32_t blayer = bc ? std::max<uint32_t>(static_cast<uint32_t>(bc->base_layer), layer + 1) : 5u;
    // Per type (legacy docs/re/UI.md §1.7): Is_Visible_On_Radar / Is_Visible_On_Enemy_Radar, Radar_Icon_Name at Radar_Icon_Size
    // (logical -1..1 radar space -> canvas: x size / 2) [port: tinted with the blip colour]; no icon: the dot.
    for (const HudUnit& u : units) {
        const HudTypeInfo* t = u.type < types.size() ? &types[u.type] : nullptr;
        const bool hostile = hud_hostile(f.world, u.owner);
        if (!radar_blip_shown(u, t, hostile)) continue;
        // #726: a Radar_Clip_To_Visible_Region type is clamped inside the region instead of dropped. [port] retail clamps in
        // its model / region branch (SPACE_OBSTACLE, or In_Background with the foreground flag); the port clamps every
        // flagged type (vanilla: only Death_Star_Planet_Destruction).
        const Vec2f wp = t && t->radar_clip ? radar_clip_position({u.position.x, u.position.y}, f.map_min_x, f.map_min_y, f.map_max_x, f.map_max_y)
                                            : Vec2f{u.position.x, u.position.y};
        const Vec2f c = radar_view_.to_canvas(wp.x, wp.y);
        if (!radar_view_.inside(c)) continue;
        // #1069 (0x35b4d0 [H]): the owner's colour (a neutral owner: the neutral faction's Color), the selection colour for
        // selected units, white for In_Background objects.
        Rgba8 col = u.selected && f.radar_colorize_selected ? f.radar_selected_color
                    : u.background                           ? Rgba8{255, 255, 255, 255}
                    : f.radar_neutral && f.radar_neutral(u.owner) ? f.radar_neutral_color
                                                                  : u.team_color;
        col.a = 255;
        bool drawn = false;
        // a Radar_Register_As_Foreground_Object blip one layer above the others
        const uint32_t ulayer = t && t->radar_foreground && blayer + 1 < kHudLayers ? blayer + 1 : blayer;
        if (t && !t->radar_icon.empty()) {
            const float k = f.world.land ? t->radar_scale_land : t->radar_scale_space;  // Radar_Icon_Scale_*
            // 0x26ba90 (icon record, +0x3d set): Radar_Icon_Size is a half-extent in the radar's -1..1 space, so the quad
            // spans size x the radar's canvas size.
            const Vec2f sz = t->radar_icon_size.x > 0.0f && t->radar_icon_size.y > 0.0f
                                 ? Vec2f{t->radar_icon_size.x * radar_view_.size.x * k, t->radar_icon_size.y * radar_view_.size.y * k}
                                 : Vec2f{};
            // mcx4 t14 (MCX4_PRES_RE_ANSWERS_3 Q12, 0x35b4d0 / 0x26ba90): with Radar_Show_Facing the quad turns by
            // yaw - 90 degrees counter-clockwise (an angle of exactly 0 is not turned); Radar_Rotate_Icon shifts the UVs.
            const float a = t->radar_show_facing ? u.yaw_deg : 0.0f;
            if (a != 0.0f || t->radar_rotate) {
                const float th = a != 0.0f ? a * 0.017453292519943295f - 1.5707963267948966f : 0.0f;
                drawn = add_atlas_quad_turned(dl_, ulayer, HudList::Alpha, *atlas_, t->radar_icon, c, sz, 1.0f, col, th, t->radar_rotate);
            } else {
                drawn = add_atlas_quad(dl_, ulayer, HudList::Alpha, *atlas_, t->radar_icon, c, sz, 1.0f, col);
            }
            if (drawn) ++stats_.radar_icons;
        }
        if (!drawn) dot(dl_, ulayer, c, u.selected ? 2.5f : 1.5f, col);
        ++stats_.radar_blips;
        // #1238 (0x35b4d0 / 0x26ba90 [H]): the range disc over the blip, after it on the same layer: the range icon's art in
        // the blip colour at alpha 100, 2 x radius world units across, turned with the blip's facing.
        if (t && !t->radar_range_icon.empty()) {
            const bool allied = u.owner >= 0 && !hostile && !(f.radar_neutral && f.radar_neutral(u.owner));
            const float r = radar_range_radius(u, *t, allied, reinforce_list_open_);
            const float wx = f.map_max_x - f.map_min_x, wy = f.map_max_y - f.map_min_y;
            if (r > 0.0f && wx > 0.0f && wy > 0.0f) {
                const Vec2f sz{2.0f * r * radar_view_.size.x / wx, 2.0f * r * radar_view_.size.y / wy};
                const Rgba8 range_col{col.r, col.g, col.b, 100};
                const float a = t->radar_show_facing ? u.yaw_deg : 0.0f;
                const bool ok = a != 0.0f ? add_atlas_quad_turned(dl_, ulayer, HudList::Alpha, *atlas_, t->radar_range_icon, c, sz, 1.0f,
                                                                  range_col, a * 0.017453292519943295f - 1.5707963267948966f, false)
                                          : add_atlas_quad(dl_, ulayer, HudList::Alpha, *atlas_, t->radar_range_icon, c, sz, 1.0f, range_col);
                if (ok) ++stats_.radar_ranges;
            }
        }
    }
    // Pings: the event type's .alo (Event_Model_Name, legacy docs/re/UI.md §1.7) goes to radar_models() for the host's HudModelDrawer;
    // [port] an expanding, fading ring of dots stands in when the type has no model or the host draws no models. Story blips
    // draw the radar_blip art (#320).
    if (f.radar_events) {
        for (const RadarEvent& e : f.radar_events->items()) {
            const Vec2f c = radar_view_.to_canvas(e.x, e.y);
            if (!radar_view_.inside(c)) continue;
            if (e.marker) {
                // #320 (docs/re/RADAR_BLIPS_AND_BOX.md, 0x2de700 / 0x315c40 [H]): the radar_blip component (i_radar_focus.tga,
                // 30 x 30) with alpha = the pulse and scale = pulse / 512 + 0.5; white [M: the component has no Color].
                const float v = std::clamp(e.pulse, 0.0f, 255.0f);
                add_atlas_quad(dl_, blayer, HudList::Alpha, *atlas_, "i_radar_focus.tga", c, {}, v / 512.0f + 0.5f,
                               Rgba8{255, 255, 255, static_cast<uint8_t>(v)}, Vec2f{30.0f, 30.0f});
                ++stats_.radar_events;
                continue;
            }
            const RadarEventType* et = f.radar_settings ? f.radar_settings->event(e.type) : nullptr;
            if (et && !et->model.empty()) {
                // Event_Model_Scale is in the RadarMap.xml's logical screen space (-1..1 = the screen): the vanilla models are one
                // ~20-60 unit quad, so x 0.001..0.003 only gives a visible ping (10 .. 90 canvas units) against the screen
                // half width (against the radar half width a click would be 1.7 units) [M].
                radar_models_.push_back({et->model, c, et->scale * 0.5f * canvas_.width, e.age, e.id});
                ++stats_.radar_models;
                if (f.radar_event_models) {
                    ++stats_.radar_events;
                    continue;
                }
            }
            const float t = e.persistent ? std::fmod(e.age, 1.0f) : std::clamp(e.age / std::max(e.duration, 1e-3f), 0.0f, 1.0f);
            const float r = 3.0f + 9.0f * t;
            const auto a = static_cast<uint8_t>(std::lround(255.0f * (1.0f - 0.8f * t)));
            const Rgba8 ring{255, 255, 255, a};
            for (int d = 0; d < 12; ++d) {
                const float ang = static_cast<float>(d) * (6.28318530717958647692f / 12.0f);
                const Vec2f pnt{c.x + r * std::cos(ang), c.y + r * std::sin(ang)};
                if (radar_view_.inside(pnt)) dot(dl_, blayer, pnt, 1.0f, ring);
            }
            ++stats_.radar_events;
        }
    }
    // Camera footprint (the view's clipped ground polygon, or a small heading indicator at the pivot when looking away).
    // #1069 (0x26b700 [H]): solid white 1 px lines clipped to the radar rectangle.
    if (f.radar_footprint) {
        const float x0 = center.x - 0.5f * size.x, x1 = center.x + 0.5f * size.x, y0 = center.y - 0.5f * size.y, y1 = center.y + 0.5f * size.y;
        const float thick = std::max(canvas_.units_per_pixel_y, 1e-3f);
        auto draw_clipped = [&](Vec2f a, Vec2f b) {
            float t0 = 0.0f, t1 = 1.0f;
            const float dx = b.x - a.x, dy = b.y - a.y;
            const float pk[4] = {-dx, dx, -dy, dy}, qk[4] = {a.x - x0, x1 - a.x, a.y - y0, y1 - a.y};
            bool visible = true;
            for (int k = 0; k < 4 && visible; ++k) {
                if (pk[k] == 0.0f) {
                    visible = qk[k] >= 0.0f;
                    continue;
                }
                const float r = qk[k] / pk[k];
                if (pk[k] < 0.0f) t0 = std::max(t0, r);
                else t1 = std::min(t1, r);
                visible = t0 <= t1;
            }
            if (!visible) return;
            const Vec2f c0{a.x + dx * t0, a.y + dy * t0}, c1{a.x + dx * t1, a.y + dy * t1};
            const float len = std::hypot(c1.x - c0.x, c1.y - c0.y);
            if (!(len > 0.0f)) return;
            add_atlas_quad_turned(dl_, blayer, HudList::Alpha, *atlas_, {}, {0.5f * (c0.x + c1.x), 0.5f * (c0.y + c1.y)}, {}, 1.0f,
                                  Rgba8{255, 255, 255, 255}, std::atan2(c1.y - c0.y, c1.x - c0.x), false, Vec2f{len, thick});
            ++stats_.radar_frame_lines;
        };
        const Vec3 pivot = f.has_radar_pivot ? f.radar_pivot : (f.world.view.eye + f.world.view.forward * 1000.0f);
        const float map_span = std::max(radar_view_.max_x - radar_view_.min_x, radar_view_.max_y - radar_view_.min_y);
        RadarFootprint fp = tactical_radar_footprint(f.world.view, f.ground_z, pivot, map_span * 2.5f);
        if (f.radar_settings && (f.world.land ? f.radar_settings->land_guide_rectangle : f.radar_settings->space_guide_rectangle))
            radar_guide_rectangle(fp);  // #1252
        if (fp.has_polygon) {
            for (uint32_t i = 0; i < fp.count; ++i) {
                const Vec2f a = radar_view_.to_canvas(fp.verts[i].x, fp.verts[i].y);
                const Vec2f b = radar_view_.to_canvas(fp.verts[(i + 1) % fp.count].x, fp.verts[(i + 1) % fp.count].y);
                draw_clipped(a, b);
            }
        } else {
            // Small heading chevron at pivot when no usable ground quad exists (e.g. looking upward in space)
            const Vec2f c = radar_view_.to_canvas(fp.pivot.x, fp.pivot.y);
            const float r = std::max(thick * 6.0f, std::min(size.x, size.y) * 0.045f);
            const Vec2f fwd{fp.heading.x, fp.heading.y};
            const Vec2f right{fwd.y, -fwd.x};
            const Vec2f tip{c.x + fwd.x * r, c.y + fwd.y * r};
            const Vec2f left_wing{c.x - fwd.x * r * 0.6f - right.x * r * 0.65f, c.y - fwd.y * r * 0.6f - right.y * r * 0.65f};
            const Vec2f right_wing{c.x - fwd.x * r * 0.6f + right.x * r * 0.65f, c.y - fwd.y * r * 0.6f + right.y * r * 0.65f};
            draw_clipped(left_wing, tip);
            draw_clipped(tip, right_wing);
        }
    }
}

void TacticalHud::build_panel(const TacticalHudFrame& f, std::span<const HudTypeInfo> types) {
    static const HudTypeInfo kNoType{};
    for (const int32_t ci : slot_component_)  // [port] #157: no name left on a slot from an earlier selection
        if (ci >= 0) buttons_.state(static_cast<uint32_t>(ci)).tooltip_text.clear();
    for (size_t s = 0; s < groups_.size() && s < slot_component_.size(); ++s) {
        const int32_t ci = slot_component_[s];
        if (ci < 0) continue;
        const ComponentPlacement& p = layout_.placement(static_cast<uint32_t>(ci));
        if (!p.placed) continue;
        const CommandBarComponent& c = (*table_)[static_cast<size_t>(ci)];
        const SelectedGroup& g = groups_[s];
        const HudTypeInfo& t = g.type < types.size() ? types[g.type] : kNoType;
        const uint32_t layer = layer_of(c, p);
        // Pad (Blank_Texture_Name per faction), portrait (type Icon_Name), count text, health / shield bars.
        const std::string* pad =
            c.blank_texture.empty() ? nullptr : &c.blank_texture[std::min<size_t>(f.faction_alt, c.blank_texture.size() - 1)];
        Vec2f size = p.size.x > 0 ? p.size : kSlotFallback;
        if (p.size.x <= 0)
            if (const AtlasEntry* e = pad ? atlas_->find(*pad) : nullptr)
                size = {static_cast<float>(e->width) * c.scale, static_cast<float>(e->height) * c.scale};
        const ButtonVisual vis = buttons_.visual(static_cast<uint32_t>(ci));
        if ((vis == ButtonVisual::MouseOver || vis == ButtonVisual::Pressed) && !c.lower_effect_texture.empty())
            add_atlas_quad(dl_, layer, HudList::Additive, *atlas_, c.lower_effect_texture[0], p.center, {}, c.scale, Rgba8{});
        if (!pad || !add_atlas_quad(dl_, layer, HudList::Alpha, *atlas_, *pad, p.center, size, 1.0f, Rgba8{}))
            frame_rect(dl_, layer, p.center, size, kPanelBack, kPanelEdge);
        if (slot_rects_.size() <= s) slot_rects_.resize(s + 1);
        slot_rects_[s] = SlotRect{p.center, size, layer};
        buttons_.state(static_cast<uint32_t>(ci)).tooltip_text = g.name;  // [port] #157 a named ship's portrait: its name
        if (g.overflow) {  // [port: Gabriel] fleet groups (#174): "+N", the units past the last slot
            HudTextStyle st;
            st.font = fonts_->component_font(c.font_name, c.font_point_size, FontUse::Text, canvas_.font_height());
            st.color = c.has_text_color ? c.text_color : Rgba8{};
            st.outline = c.text_outline;
            st.align = TextAlign::Center;
            char buf[16];
            std::snprintf(buf, sizeof buf, "+%zu", g.ids.size());
            add_text(dl_, layer, HudList::Text, *fonts_, canvas_, ascii32(buf), p.center, st);
            hit(ci, layer, p.center, size, static_cast<uint32_t>(s));
            ++stats_.panel_slots;
            continue;
        }
        if (t.icon_name.empty() ||
            !add_atlas_quad(dl_, layer, HudList::Alpha, *atlas_, t.icon_name, p.center, {size.x - 6.0f, size.y - 6.0f}, 1.0f,
                            Rgba8{}))
            add_atlas_quad(dl_, layer, HudList::Alpha, *atlas_, {}, p.center, {}, 1.0f, Rgba8{90, 110, 140, 255}, {size.x - 10.0f, size.y - 10.0f});
        if (vis == ButtonVisual::MouseOver || vis == ButtonVisual::Pressed)
            frame_rect(dl_, layer, p.center, size, Rgba8{255, 255, 255, vis == ButtonVisual::Pressed ? uint8_t{60} : uint8_t{30}},
                       Rgba8{220, 230, 255, 255});
        if (g.ids.size() > 1) {
            HudTextStyle st;
            st.font = fonts_->component_font(c.font_name, c.font_point_size, FontUse::Text, canvas_.font_height());
            st.color = c.has_text_color ? c.text_color : Rgba8{};
            st.outline = c.text_outline;
            st.align = TextAlign::Right;
            char buf[16];
            std::snprintf(buf, sizeof buf, "%zu", g.ids.size());
            add_text(dl_, layer, HudList::Text, *fonts_, canvas_, ascii32(buf),
                     {p.center.x + 0.5f * size.x - 3.0f, p.center.y - 0.5f * size.y + 7.0f}, st);
        }
        hit(ci, layer, p.center, size, static_cast<uint32_t>(s));
        // Bars under the portrait (their own bones when the shell is loaded).
        const int32_t bars[2] = {health_component_[s], shield_component_[s]};
        const float vals[2] = {g.health, g.shield};
        const Rgba8 fb[2] = {Rgba8{40, 220, 40, 255}, Rgba8{60, 140, 255, 255}};
        for (int k = 0; k < 2; ++k) {
            if (vals[k] < 0.0f) continue;
            Vec2f at{p.center.x, p.center.y - 0.5f * size.y - 3.0f - static_cast<float>(k) * 5.0f};
            Vec2f bar_size{size.x - 6.0f, 3.0f};
            uint32_t bl = layer + 1;
            const CommandBarComponent* bc = bars[k] >= 0 ? &(*table_)[static_cast<size_t>(bars[k])] : nullptr;
            if (bc) {
                const ComponentPlacement& bp = layout_.placement(static_cast<uint32_t>(bars[k]));
                if (bp.placed && bp.from_bone) {
                    at = bp.center;
                    if (bp.size.x > 0) bar_size = {bp.size.x - 2.0f, std::max(2.0f, bp.size.y - 4.0f)};
                }
                bl = std::max(layer_of(*bc, bp), layer + 1);
            }
            const std::string* ov = bc && !bc->bar_overlay.empty() ? &bc->bar_overlay.back() : nullptr;
            if (!ov || !add_atlas_quad_clipped(dl_, bl, HudList::Alpha, *atlas_, *ov, at, {}, bc->scale, vals[k], Rgba8{}))
                add_atlas_quad_clipped(dl_, bl, HudList::Alpha, *atlas_, {}, at, {}, 1.0f, vals[k], fb[k], bar_size);
        }
        ++stats_.panel_slots;
    }
}

void TacticalHud::build_abilities(const TacticalHudFrame& f) {
    ability_slots_.clear();
    for (int32_t ci : special_button_)
        if (ci >= 0) buttons_.state(static_cast<uint32_t>(ci)).hidden = true;
    // [port] abilities of the selection (selection_ability_buttons): one button per distinct ability type.
    for (HudAbilityButton& b : selection_ability_buttons(groups_, f.providers, special_button_.size())) {
        AbilitySlot s;
        static_cast<HudAbilityButton&>(s) = std::move(b);
        ability_slots_.push_back(std::move(s));
    }
    std::vector<uint8_t> column_used(special_border_.size(), 0);
    for (size_t i = 0; i < ability_slots_.size(); ++i) {
        AbilitySlot& s = ability_slots_[i];
        s.component = special_button_[i];
        if (s.component < 0) continue;
        const auto ci = static_cast<uint32_t>(s.component);
        const ComponentPlacement& p = layout_.placement(ci);
        if (!p.placed) continue;
        ButtonRuntime& r = buttons_.state(ci);
        r.hidden = false;
        r.disabled = !s.ability.enabled;
        r.selected = s.ability.active;
        r.icon_override = s.ability.icon;
        r.tooltip_key = s.ability.tooltip_key;  // the ability's own text ("" = the component's Tooltip_Text)
        r.build_fill = s.ability.recharge < 1.0f ? std::clamp(s.ability.recharge, 0.0f, 1.0f) * 100.0f : -1.0f;
        r.overlay = s.ability.autofire;
        const CommandBarComponent& c = (*table_)[ci];
        // [port] Can_Animate on special_button_NN (sa_ami_outline frames, Animate_Upper_Effect): the autofire outline
        // animates while autofire is on.
        if (c.can_animate) {
            if (s.ability.autofire && r.anim_start < 0.0) {
                r.anim = "autofire";
                r.anim_start = f.time;
            } else if (!s.ability.autofire && r.anim == "autofire") {
                r.anim.clear();
                r.anim_start = -1.0;
            }
        }
        const Vec2f size = buttons_.draw(dl_, *atlas_, fonts_, canvas_, ci, p.center, p.size, f.faction_alt, f.time,
                                         static_cast<int32_t>(layer_of(c, p)) - c.base_layer);
        // [port] i_special_border_button_dark is the icon's size, so HudButtons::draw takes it for a full-art variant and
        // drops the icon. It is only the button's dark back: the disabled ability keeps its icon, dimmed, on top.
        if (r.disabled && !c.disabled_texture.empty() && !s.ability.icon.empty())
            add_atlas_quad(dl_, layer_of(c, p), HudList::Alpha, *atlas_, s.ability.icon,
                           {p.center.x + c.icon_offset.x, p.center.y + c.icon_offset.y}, {}, c.scale, Rgba8{128, 128, 128, 255});  // +Y up (#1136)
        hit(s.component, layer_of(c, p), p.size.x > 0 ? p.rect_center : p.center, size);
        if (i / 2 < column_used.size()) column_used[i / 2] = 1;
        ++stats_.ability_buttons;
    }
    // special_border_NN behind the used columns: full / left / centre / right pieces (Icon_Alternate 0..3).
    for (size_t k = 0; k < special_border_.size(); ++k) {
        if (!column_used[k] || special_border_[k] < 0) continue;
        const auto ci = static_cast<uint32_t>(special_border_[k]);
        const ComponentPlacement& p = layout_.placement(ci);
        if (!p.placed) continue;
        const bool left = k == 0 || !column_used[k - 1], right = k + 1 >= column_used.size() || !column_used[k + 1];
        const int32_t piece = left && right ? 0 : left ? 1 : right ? 3 : 2;
        const CommandBarComponent& c = (*table_)[ci];
        ButtonRuntime& r = buttons_.state(ci);
        r.hidden = false;
        r.alt = piece;
        buttons_.draw(dl_, *atlas_, fonts_, canvas_, ci, p.size.x > 0 ? p.rect_center : p.center, p.size, f.faction_alt, f.time,
                      static_cast<int32_t>(layer_of(c, p)) - c.base_layer);
    }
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
        r.build_fill = std::clamp(e.progress, 0.0f, 1.0f) * 100.0f;
        r.text.clear();
        if (e.count > 1) {
            char buf[16];
            std::snprintf(buf, sizeof buf, "%u", e.count);
            r.text = ascii32(buf);
        }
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
    const size_t shown = std::min(buy_component_.size(), static_cast<size_t>(std::max(0, f.build_buttons)));  // #698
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

TacticalHud::ReinforceListToggle TacticalHud::toggle_reinforce_list(bool allowed) {
    // 0x2e5580 [H]: a shown i_main_reinforce is hidden (vf +0x78(1)); a hidden one is shown when the mode allows it.
    if (reinforce_list_open_) {
        reinforce_list_open_ = false;
        return ReinforceListToggle::Closed;
    }
    if (!allowed) return ReinforceListToggle::Refused;
    reinforce_list_open_ = true;
    return ReinforceListToggle::Opened;
}

void TacticalHud::build_reinforcements(const TacticalHudFrame& f) {
    reinforce_slots_.clear();
    if (!f.providers.reinforcements || !reinforce_list_open_) return;  // #463: the pad is drawn only while the list is open
    std::vector<HudReinforcement> entries;
    f.providers.reinforcements(entries);
    // #1485 (0x316260 [H]): reinforcement_window_ALT0..4 selects min((n - 1) / 4, 4) rows of 4.
    reinforce_alt_ = entries.empty() ? 0 : std::min<int32_t>(static_cast<int32_t>((entries.size() - 1) / kReinforceColumns), kReinforceRows - 1);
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
        reinforce_slots_.push_back({ci, e});
        ++stats_.reinforcements;
    }
}

bool order_button_enabled(uint32_t button, const HudOrderButtons& s) {
    if (s.controls_locked) return false;
    switch (button) {
        case 0: return s.can_attack;                 // attack
        case 1: case 5: return s.can_attack || s.can_move;  // attack-move, guard
        case 2: case 3: case 4: return s.can_move;   // move, waypoint, full stop
        default: return true;
    }
}

void TacticalHud::apply_order_buttons(const HudOrderButtons& s) {
    for (uint32_t k = 0; k < 6; ++k) {
        const int32_t ci = order_button_[k];
        if (ci < 0) continue;
        ButtonRuntime& r = buttons_.state(static_cast<uint32_t>(ci));
        r.hidden = r.script_visible == 0;
        r.disabled = r.script_enabled >= 0 ? r.script_enabled == 0 : !order_button_enabled(k, s);
    }
}

// HUD_GAPS §9.2: the land bombing-run button (0x312570): never hidden, disabled := !ready, alternate icon 3, tooltip 3,
// the cooldown on the Build_Texture_Name dial. Lua GUI_Component_Visibility / _Enable (mods) override like the order buttons.
void TacticalHud::apply_bombing_run_button(const HudBombingRunButton& s) {
    if (!s.present || special_weapon_ < 0) return;
    const auto ci = static_cast<uint32_t>(special_weapon_);
    const CommandBarComponent& c = (*table_)[ci];
    ButtonRuntime& r = buttons_.state(ci);
    r.hidden = script_hidden(r.script_visible, s.hidden);
    r.disabled = script_disabled(r.script_enabled, s.disabled);
    if (s.icon >= 0 && c.icon_alternate_texture.size() > static_cast<size_t>(s.icon))
        r.icon_override = c.icon_alternate_texture[static_cast<size_t>(s.icon)];
    r.tooltip_index = s.tooltip >= 0 && c.tooltip_text.size() > static_cast<size_t>(s.tooltip) ? s.tooltip : -1;
    r.build_fill = s.dial < 0.0f ? -1.0f : std::clamp(s.dial, 0.0f, 1.0f) * 100.0f;
}

// #717 0x314360 [H]: pb_switch / pb_switch_recharge hidden unless `shown`; the switch enabled with Icon_Alternate_Texture_Name
// entry 0 when ready, else disabled with its Icon_Texture_Name (0x34c340). [port] the original also raises the two bones of
// the command-bar shell under them (z 8 shown, -10 hidden); the port's shell keeps them in place.
void TacticalHud::apply_bombard_switch(const HudBombardSwitch& s) {
    if (!s.present) return;
    if (pb_switch_ >= 0) {
        const auto ci = static_cast<uint32_t>(pb_switch_);
        const CommandBarComponent& c = (*table_)[ci];
        ButtonRuntime& r = buttons_.state(ci);
        r.hidden = script_hidden(r.script_visible, !s.shown);
        r.disabled = script_disabled(r.script_enabled, !s.ready);
        r.icon_override = s.ready && !c.icon_alternate_texture.empty() ? c.icon_alternate_texture[0] : std::string();
    }
    if (pb_recharge_ >= 0) {
        ButtonRuntime& r = buttons_.state(static_cast<uint32_t>(pb_recharge_));
        r.hidden = script_hidden(r.script_visible, !s.shown);
    }
    bombard_recharge_ = std::clamp(s.recharge, 0.0f, 1.0f);
}

// #718 0x31acd0 [H]: deathstar_switch. [port] the original also raises its bone in the command-bar shell while shown
// (z 8) and shows the HUD's +0x2050 object; the port's shell keeps it in place.
void TacticalHud::apply_tsw_switch(const HudTswSwitch& s) {
    if (!s.present || ds_switch_ < 0) return;
    const auto ci = static_cast<uint32_t>(ds_switch_);
    const CommandBarComponent& c = (*table_)[ci];
    ButtonRuntime& r = buttons_.state(ci);
    r.hidden = script_hidden(r.script_visible, !s.shown);
    r.disabled = script_disabled(r.script_enabled, !s.ready || s.pressed);
    if (!s.pressed) r.icon_override = s.ready && !c.icon_alternate_texture.empty() ? c.icon_alternate_texture[0] : std::string();
}

// pb_switch_recharge (a Smooth_Bar Bar): Bar_Texture_Name under the Bar_Overlay_Name clipped to the fill (0x351a90 [M]).
void TacticalHud::build_bombard_recharge() {
    if (pb_recharge_ < 0) return;
    const auto ci = static_cast<uint32_t>(pb_recharge_);
    const ButtonRuntime* r = buttons_.find_state(ci);
    const ComponentPlacement& p = layout_.placement(ci);
    if (!r || r->hidden || !p.placed) return;
    const CommandBarComponent& c = (*table_)[ci];
    const uint32_t layer = layer_of(c, p);
    const Vec2f at = p.size.x > 0 ? p.rect_center : p.center;
    if (!c.bar_texture.empty()) add_atlas_quad(dl_, layer, HudList::Alpha, *atlas_, c.bar_texture.front(), at, {}, c.scale, Rgba8{});
    const std::string* ov = c.bar_overlay.empty() ? nullptr : &c.bar_overlay.back();
    const Vec2f fb = p.size.x > 0 ? Vec2f{p.size.x - 2.0f, std::max(2.0f, p.size.y - 4.0f)} : Vec2f{40.0f, 4.0f};
    if (!ov || !add_atlas_quad_clipped(dl_, layer + 1, HudList::Alpha, *atlas_, *ov, at, {}, c.scale, bombard_recharge_, Rgba8{}))
        add_atlas_quad_clipped(dl_, layer + 1, HudList::Alpha, *atlas_, {}, at, {}, 1.0f, bombard_recharge_, Rgba8{40, 220, 40, 255}, fb);
    stats_.bombard_bar = true;
}

// #474 garrison_respawn_counter (docs/re/TACTICAL_COMMANDBAR_COMPONENTS.md "Garrison respawn counter"): shown with the
// re-delivery fill on its Build_Texture_Name dial (0x311a60 [H]) while the timer runs, hidden otherwise. 0x318720 places it
// at (30 - W/2, H/2 - 60) in the centred GUI space, i.e. 30 right and 60 down from the top-left corner [M].
void TacticalHud::build_garrison_respawn(const TacticalHudFrame& f) {
    if (garrison_respawn_ < 0) return;
    const auto ci = static_cast<uint32_t>(garrison_respawn_);
    ButtonRuntime& r = buttons_.state(ci);
    r.hidden = r.script_visible >= 0 ? r.script_visible == 0 : f.garrison_respawn < 0.0f;
    if (r.hidden) return;
    // A script-forced counter with no timer running gets no dial (-1), as the bombing-run button.
    r.build_fill = f.garrison_respawn < 0.0f ? -1.0f : std::clamp(f.garrison_respawn, 0.0f, 1.0f) * 100.0f;
    const CommandBarComponent& c = (*table_)[ci];
    const ComponentPlacement& p = layout_.placement(ci);
    const Vec2f center{-0.5f * canvas_.width + 30.0f, 0.5f * canvas_.height - 60.0f};
    const uint32_t layer = layer_of(c, p);
    Vec2f size = buttons_.draw(dl_, *atlas_, fonts_, canvas_, ci, center, p.size, f.faction_alt, f.time,
                               static_cast<int32_t>(layer) - c.base_layer);
    if (p.size.x > 0) size = p.size;
    hit(garrison_respawn_, layer, center, size);
    ++stats_.buttons;
}

std::u32string tactical_sell_text(std::u32string_view sell, std::u32string_view name, int32_t refund) {
    char n[16];
    std::snprintf(n, sizeof n, "%d", refund);
    std::u32string t = U" ";
    t += sell;
    t += U' ';
    t += name;
    t += U" ($ ";
    t += ascii32(n);
    t += U") ";
    return t;
}

// #477 tactical_sell (docs/re/TACTICAL_COMMANDBAR_COMPONENTS.md "Tactical sell" [H text, M click path]): 0x2dd250's
// TextButton at the object's projected point (0x2fcf70), width from the text. [port] the button is the Icon_Texture_Name
// (Mouse_Over_Texture_Name while hovered) stretched to the text's width at its atlas height x Scale; the drag offset is
// not ported.
void TacticalHud::build_sell(const TacticalHudFrame& f) {
    sell_drawn_ = 0;
    if (sell_ < 0 || f.sell.object == 0) return;
    const auto ci = static_cast<uint32_t>(sell_);
    const CommandBarComponent& c = (*table_)[ci];
    const std::u32string caption = tactical_sell_text(text_or(text_, "TEXT_BUTTON_SELL"), f.sell.name, f.sell.refund);
    HudTextStyle st;
    st.font = font_of(sell_, 6.0f);
    if (st.font < 0) return;
    st.color = c.has_text_color ? c.text_color : Rgba8{};
    st.outline = c.text_outline;
    st.emboss = c.text_emboss;
    st.align = TextAlign::Center;
    const TextBlock tb = measure_text_block(*fonts_, canvas_, caption, 0.0f, st);
    const bool over = buttons_.hover() == sell_;
    auto first = [](const std::vector<std::string>& v) -> const std::string* { return v.empty() || v[0].empty() ? nullptr : &v[0]; };
    const std::string* tex = over ? first(c.mouse_over_texture) : nullptr;
    if (!tex) tex = first(c.icon_texture);
    const AtlasEntry* e = tex ? atlas_->find(*tex) : nullptr;
    const Vec2f size{tb.width, std::max(e ? static_cast<float>(e->height) * c.scale : 0.0f, tb.height)};
    const Vec2f center = canvas_.pixel_to_canvas(f.sell.anchor_px.x, f.sell.anchor_px.y);
    const auto layer = static_cast<uint32_t>(std::clamp(c.base_layer, 0, static_cast<int32_t>(kHudLayers) - 1));
    if (e) add_atlas_quad(dl_, layer, HudList::Alpha, *atlas_, *tex, center, size, 1.0f, Rgba8{});
    add_text(dl_, layer, HudList::Text, *fonts_, canvas_, caption, center, st);
    hit(sell_, layer, center, size);
    sell_drawn_ = f.sell.object;
    stats_.sell_button = true;
}

// #296 cs_ability_button / cs_ability_text, the tactical special ability palette (docs/re/TACTICAL_COMMANDBAR_COMPONENTS.md
// "Ability palette"; 0x307de0 builds it, 0x2ff5a0 refreshes and closes it [H]). One row per ability of the unit's slots
// 0 and 1 (row 1 only when slot 1 has one): the button with the ability's icon and its recharge dial, and right of it a
// blank bar with the ability's name. Button row 0 sits at the click point + the button's Offset; the bar at + Default_Offset.x;
// row 1 Default_Offset.y lower. Both bars are as wide as the wider name + cs_ability_text's Size.x. Closed (nothing drawn,
// palette_closed()) once the cursor is more than kPaletteReach from row 0's button, or when the unit has no ability.
// [port] a slot is the unit's command-bar button order (abilities_from_s9: ascending ability type), as st_ability_icon
// (#476); the GUI units of 0x261a70 are canvas units [M]; the bar's left edge is at its point (the w / 2 pivot 0x307de0
// gives it) [M]; the row under the cursor draws Mouse_Over_Texture_Name (the hit ids are not components, so HudButtons
// does not track it).
void TacticalHud::build_palette(const TacticalHudFrame& f) {
    palette_unit_ = 0;
    palette_rows_.clear();
    palette_closed_ = false;
    if (f.palette.unit == 0 || palette_button_ < 0 || palette_text_ < 0) return;
    if (f.providers.abilities) {
        SelectedGroup g;
        g.ids = {f.palette.unit};
        f.providers.abilities(g, palette_rows_);
    }
    if (palette_rows_.size() > 2) palette_rows_.resize(2);
    const auto bi = static_cast<uint32_t>(palette_button_), ti = static_cast<uint32_t>(palette_text_);
    const CommandBarComponent& b = (*table_)[bi];
    const CommandBarComponent& t = (*table_)[ti];
    const Vec2f click = canvas_.pixel_to_canvas(f.palette.click_px.x, f.palette.click_px.y);
    const Vec2f anchor{click.x + b.offset.x, click.y + b.offset.y};
    const Vec2f cursor = canvas_.pixel_to_canvas(f.cursor_px.x, f.cursor_px.y);
    if (palette_rows_.empty() || std::hypot(cursor.x - anchor.x, cursor.y - anchor.y) > kPaletteReach) {
        palette_rows_.clear();
        palette_closed_ = true;
        return;
    }
    palette_unit_ = f.palette.unit;
    // 0x34c050: Default_Offset_Widescreen replaces Default_Offset at an aspect of 1.75 or more when it is set.
    const Vec2f step = b.has_default_offset_widescreen && canvas_.height > 0.0f && canvas_.width / canvas_.height >= 1.75f
                           ? b.default_offset_widescreen
                           : b.default_offset;
    HudTextStyle st = button_text_style(t, *fonts_, canvas_);
    st.align = TextAlign::Left;
    std::vector<std::u32string> names;
    float w = 0.0f;
    for (const HudAbility& a : palette_rows_) {
        names.push_back(a.name_key.empty() ? std::u32string() : text_or(text_, a.name_key.c_str()));
        if (st.font >= 0) w = std::max(w, measure_text_block(*fonts_, canvas_, names.back(), 0.0f, st).width);
    }
    w += t.has_size ? t.size.x : 0.0f;
    const auto first = [](const std::vector<std::string>& v) -> const std::string* {
        return v.empty() || v[0].empty() ? nullptr : &v[0];
    };
    const auto layer_b = static_cast<uint32_t>(std::clamp(b.base_layer, 0, static_cast<int32_t>(kHudLayers) - 1));
    const auto layer_t = static_cast<uint32_t>(std::clamp(t.base_layer, 0, static_cast<int32_t>(kHudLayers) - 1));
    ButtonRuntime& r = buttons_.state(bi);
    const ButtonRuntime keep = r;
    for (size_t row = 0; row < palette_rows_.size(); ++row) {
        const HudAbility& a = palette_rows_[row];
        const bool over = palette_hover_ == static_cast<int32_t>(row);
        const Vec2f at{anchor.x, anchor.y + static_cast<float>(row) * step.y};
        // The name bar: Icon_Texture_Name (Mouse_Over_Texture_Name under the cursor) stretched to w, left edge at its point.
        const std::string* tex = over ? first(t.mouse_over_texture) : nullptr;
        if (!tex) tex = first(t.icon_texture);
        const AtlasEntry* e = tex ? atlas_->find(*tex) : nullptr;
        const Vec2f bar_size{w, e ? static_cast<float>(e->height) * t.scale : 0.0f};
        const Vec2f bar{at.x + step.x + 0.5f * w, at.y};
        if (e) add_atlas_quad(dl_, layer_t, HudList::Alpha, *atlas_, *tex, bar, bar_size, 1.0f, Rgba8{});
        if (st.font >= 0 && !names[row].empty())
            add_text(dl_, layer_t, HudList::Text, *fonts_, canvas_, names[row],
                     {at.x + step.x + t.text_offset.x, at.y - t.text_offset.y}, st);
        hit(kPaletteHitBase + static_cast<int32_t>(row) * 2 + 1, layer_t, bar, bar_size);
        // The button: the ability's icon, its recharge dial while it recharges, the selected look while it is active.
        r = keep;
        r.hidden = false;
        r.disabled = !a.enabled;
        r.selected = a.active;
        r.icon_override = a.icon;
        r.build_fill = a.recharge < 1.0f ? std::clamp(a.recharge, 0.0f, 1.0f) * 100.0f : -1.0f;
        r.overlay = a.autofire;
        const Vec2f size = buttons_.draw(dl_, *atlas_, fonts_, canvas_, bi, at, {}, f.faction_alt, f.time, 0);
        if (over)
            if (const std::string* mo = first(b.mouse_over_texture))
                add_atlas_quad(dl_, layer_b, HudList::Alpha, *atlas_, *mo, at, {}, b.scale, Rgba8{});
        hit(kPaletteHitBase + static_cast<int32_t>(row) * 2, layer_b, at, size);
        ++stats_.palette_rows;
    }
    r = keep;
    r.hidden = true;  // the component itself is only drawn as these rows
}

// #296 bribe_display (0x339; docs/re/TACTICAL_COMMANDBAR_COMPONENTS.md "bribe_display" [H]): 0x3e3f20 fills it while a
// Tactical_Bribe targeting runs over an accepted target - text TEXT_BRIBE_DISPLAY_TEXT, text 2 the cost ("%d") - and shows
// it only for a cost above 0; 0x3ddee0 places it: centre = cursor + (w / 2 + 20, -(h / 2 + 20)) in GUI space (y down),
// moved w + 40 left when it would pass the right edge and h + 40 down when it would pass the bottom edge.
// [M] its size is the Icon_Texture_Name (I_bribe.tga) at Scale; GUI units are canvas units.
void TacticalHud::build_bribe(const TacticalHudFrame& f) {
    if (bribe_ < 0 || f.bribe_cost <= 0) return;
    const auto ci = static_cast<uint32_t>(bribe_);
    const CommandBarComponent& c = (*table_)[ci];
    const std::string* tex = c.icon_texture.empty() || c.icon_texture[0].empty() ? nullptr : &c.icon_texture[0];
    const AtlasEntry* e = tex ? atlas_->find(*tex) : nullptr;
    const Vec2f size = e ? Vec2f{static_cast<float>(e->width) * c.scale, static_cast<float>(e->height) * c.scale} : Vec2f{};
    const Vec2f cur = canvas_.pixel_to_canvas(f.cursor_px.x, f.cursor_px.y);
    const float hw = 0.5f * canvas_.width, hh = 0.5f * canvas_.height;
    Vec2f at{cur.x + 0.5f * size.x + 20.0f, cur.y + 0.5f * size.y + 20.0f};  // canvas +Y up: GUI "- (h / 2 + 20)"
    if (at.x + 0.5f * size.x > hw) at.x -= size.x + 40.0f;
    if (at.y - 0.5f * size.y < -hh) at.y -= size.y + 40.0f;
    ButtonRuntime& r = buttons_.state(ci);
    const ButtonRuntime keep = r;
    r.hidden = false;
    r.text = text_or(text_, "TEXT_BRIBE_DISPLAY_TEXT");
    char n[16];
    std::snprintf(n, sizeof n, "%d", f.bribe_cost);
    r.text2 = ascii32(n);
    buttons_.draw(dl_, *atlas_, fonts_, canvas_, ci, at, {}, f.faction_alt, f.time, 0);
    r = keep;
    r.hidden = true;  // only drawn here, at the cursor
    stats_.bribe_display = true;
}

FlyTextLook fly_text_look(int32_t age) {
    FlyTextLook l;
    if (age < 0 || age > kFlyTextFrames) return l;
    l.alive = true;
    const int32_t fade = std::max(age - 30, 0);
    l.alpha = static_cast<uint8_t>(static_cast<int32_t>((1.0f - static_cast<float>(fade) / 30.0f) * 255.0f));
    l.rise = static_cast<float>(age) / 60.0f * 70.0f;
    return l;
}

// #478 / #548 skirmish_upgrade (0x232; docs/re/TACTICAL_COMMANDBAR_COMPONENTS.md "skirmish_upgrade (0x232)"): the lists
// (UpgradeSidebar::update, 0x317480) and each slot drawn where 0x301190 puts it: the component's icon slot with the
// slot's icon (the interdictor: Icon_Alternate_Texture_Name[0]), its Blank_Texture_Name piece (none for a Tray = False
// slot), the build fill and the "%d%%" text. [port] Anchor: good_hero_frame's x (HUD +0x10e8) is taken as the canvas's
// right edge, where the port pins the local hero bar [L]; the 1024 x 768 GUI units map 1:1 to canvas units [M]. No hit
// boxes: the interdictor slot's tooltip (TEXT_ENCYCLOPEDIA_RETREAT_UNAVAILABLE) and the p_icon_corrupt.alo models of the
// Tray = False slots are not drawn (#548).
void TacticalHud::build_sidebar(const TacticalHudFrame& f) {
    if (sidebar_ < 0) return;
    if (!f.sidebar) {
        sidebar_list_.clear();
        return;
    }
    sidebar_list_.update(*f.sidebar);
    const auto ci = static_cast<uint32_t>(sidebar_);
    const CommandBarComponent& c = (*table_)[ci];
    UpgradeSidebar::Layout l;
    l.offset = c.offset;
    // 0x301190: Default_Offset_Widescreen replaces Default_Offset at an aspect of 1.75 or more when it is set.
    l.step = c.has_default_offset_widescreen && canvas_.height > 0.0f && canvas_.width / canvas_.height >= 1.75f
                 ? c.default_offset_widescreen
                 : c.default_offset;
    if (c.has_size) l.gap = c.size.x;
    l.icons_per_column = std::max(f.icons_per_column, 1);
    l.anchor_x = 0.5f * canvas_.width;
    ButtonRuntime& r = buttons_.state(ci);
    const ButtonRuntime keep = r;
    for (const UpgradeSidebar::Placed& p : sidebar_list_.place(l)) {
        const UpgradeSidebar::Slot& s = *p.slot;
        r = keep;
        r.hidden = false;
        r.icon_override = s.kind == UpgradeSidebar::Kind::Interdictor
                              ? (c.icon_alternate_texture.empty() ? std::string() : c.icon_alternate_texture.front())
                              : s.icon;
        r.no_blank = p.segment < 0;
        r.alt = std::max(p.segment, 0);
        r.icon_scale = c.has_size && c.size.y > 0.0f ? c.size.y : 1.0f;
        r.build_fill = std::clamp(s.fill, 0.0f, 1.0f) * 100.0f;
        r.text = s.text;
        buttons_.draw(dl_, *atlas_, fonts_, canvas_, ci, p.at, {}, f.faction_alt, f.time, 0);
        ++stats_.sidebar_slots;
    }
    r = keep;
    r.hidden = true;  // the component itself is only drawn as these slots
}

// #664 generic_flytext: each record's text in the component's font and colour (EmpireAtWar-Medium 7, yellow, embossed),
// centred on its projected point plus the rise, at its alpha.
void TacticalHud::build_fly_texts(const TacticalHudFrame& f) {
    if (flytext_ < 0 || f.fly_texts.empty() || !fonts_) return;
    const CommandBarComponent& c = (*table_)[static_cast<size_t>(flytext_)];
    HudTextStyle st;
    st.font = font_of(flytext_, 7.0f);
    if (st.font < 0) return;
    st.outline = c.text_outline;
    st.emboss = c.text_emboss;
    st.align = TextAlign::Center;
    const auto layer = static_cast<uint32_t>(std::clamp(c.base_layer, 0, static_cast<int32_t>(kHudLayers) - 1));
    for (const HudFlyText& t : f.fly_texts) {
        st.color = c.has_text_color ? c.text_color : Rgba8{255, 255, 0, 255};
        st.color.a = static_cast<uint8_t>(st.color.a * t.alpha / 255);
        st.emboss_color.a = static_cast<uint8_t>(st.emboss_color.a * t.alpha / 255);
        const Vec2f at = canvas_.pixel_to_canvas(t.anchor_px.x, t.anchor_px.y);
        add_text(dl_, layer, HudList::Text, *fonts_, canvas_, t.text, {at.x, at.y + t.rise * canvas_.units_per_pixel_y}, st);
        ++stats_.fly_texts;
    }
}

void TacticalHud::apply_command_buttons(const HudCommandButtons& s) {
    if (!s.present) return;
    auto set = [&](int32_t ci, bool enabled, bool selected) {
        if (ci < 0) return;
        ButtonRuntime& r = buttons_.state(static_cast<uint32_t>(ci));
        r.hidden = script_hidden(r.script_visible, false);
        r.disabled = script_disabled(r.script_enabled, s.controls_locked || !enabled);
        r.selected = selected;
    };
    set(retreat_, s.retreat_enabled, false);
    if (retreat_ >= 0)
        buttons_.state(static_cast<uint32_t>(retreat_)).build_fill = s.retreat_dial < 0.0f ? -1.0f : std::clamp(s.retreat_dial, 0.0f, 1.0f) * 100.0f;
    set(reinforce_button_, s.reinforce_enabled, s.reinforce_selected);
    set(beacon_button_, s.beacon_enabled, s.beacon_selected);
    set(beacon_t_, s.beacon_enabled, s.beacon_selected);
    if (camera_t_ >= 0) buttons_.state(static_cast<uint32_t>(camera_t_)).selected = s.movie_mode;
    auto text = [&](int32_t ci, bool shown, std::u32string t) {
        if (ci < 0) return;
        ButtonRuntime& r = buttons_.state(static_cast<uint32_t>(ci));
        r.hidden = r.script_visible >= 0 ? r.script_visible == 0 : !shown;
        r.text = std::move(t);
    };
    char n[32];
    std::snprintf(n, sizeof n, "%u", s.reinforce_count);
    text(reinforce_counter_, s.reinforce_count > 0, ascii32(n));
    const bool pop = s.pop_used >= 0 && s.pop_cap >= 0;
    if (pop) std::snprintf(n, sizeof n, "%d/%d", s.pop_used, s.pop_cap);
    // #463: the pop count sits on the reinforcement list (0x2e5580 fills r_pop_text when it opens).
    text(r_pop_text_, pop && reinforce_list_open_, pop ? ascii32(n) : std::u32string());
    text(r_pop_icon_, pop && reinforce_list_open_, {});
    // #1485 (0x316260 [H]): Close button at the bottom of i_main_reinforce.
    text(r_close_, reinforce_list_open_, reinforce_list_open_ ? text_or(text_, "TEXT_BUTTON_CLOSE") : std::u32string());
}

void TacticalHud::build_buttons(const TacticalHudFrame& f) {
    for (uint32_t i = 0; i < table_->size(); ++i) {
        if (dynamic_[i]) continue;
        const CommandBarComponent& c = (*table_)[i];
        if (c.type != ComponentType::Button && c.type != ComponentType::TextButton && c.type != ComponentType::Icon) continue;
        const ComponentPlacement& p = layout_.placement(i);
        if (!p.placed) continue;
        const ButtonRuntime* r = buttons_.find_state(i);
        if (r ? r->hidden : c.hidden) continue;
        const bool has_art = !c.blank_texture.empty() || !c.icon_texture.empty() || !c.icon_alternate_texture.empty() ||
                             (r && (!r->icon_override.empty() || !r->text.empty()));
        if (!has_art && c.tooltip_text.empty()) continue;
        const uint32_t layer = layer_of(c, p);
        // The planet name is drawn by the caller (centred on its bone); the button keeps its hit box.
        std::u32string held;
        if (static_cast<int32_t>(i) == planet_text_) held.swap(buttons_.state(i).text);
        Vec2f size = buttons_.draw(dl_, *atlas_, fonts_, canvas_, i, p.center, p.size, f.faction_alt, f.time,
                                   static_cast<int32_t>(layer) - c.base_layer);
        if (static_cast<int32_t>(i) == planet_text_) held.swap(buttons_.state(i).text);
        if (p.size.x > 0) size = p.size;
        hit(static_cast<int32_t>(i), layer, p.size.x > 0 ? p.rect_center : p.center, size);
        ++stats_.buttons;
    }
}

int32_t TacticalHud::font_of(int32_t component, float fallback_points) const {
    const CommandBarComponent* c = component >= 0 ? &(*table_)[static_cast<size_t>(component)] : nullptr;
    // no component in the data: the port's size for this text
    return fonts_->component_font(c ? std::string_view(c->font_name) : std::string_view(), c ? c->font_point_size : fallback_points,
                                  FontUse::Text, canvas_.font_height());
}

namespace {
// Upper-cases ASCII letters (the original draws the banner / header captions in capitals).
std::u32string upper32(std::u32string s) {
    for (char32_t& c : s)
        if (c >= U'a' && c <= U'z') c = static_cast<char32_t>(c - U'a' + U'A');
    return s;
}
}  // namespace

// [port: Gabriel, original screenshot] pause_shell stand-in: the i_attack_mode.alo shell is drawn as flat frames -
// a yellow bar at the top centre with TEXT_GAME_PAUSED and the red TEXT_BUTTON_RESUME_GAME button under it. Sizes
// and colours measured from the original at a 1365 x 768 canvas.
// #1037: with the pause_shell model loaded and shown (pause_shell_shown, the host's ShellSet), the shell draws the metal
// frame, the yellow bar, the red button and the piping; the texts sit on its text_attack / attack_button bones, the
// button's hit box is the bone's placeholder (else the stand-in size), and a hovered button gets attack_button's
// Mouse_Over_Texture_Name (i_attack_mode_rollover.tga) when the atlas has it. Without the shell, the stand-in below.
void TacticalHud::build_pause_banner(const TacticalHudFrame& f) {
    if (!f.paused || !f.pause_banner) return;
    constexpr uint32_t kLayer = 11;
    const float hh = 0.5f * canvas_.height;
    Vec2f bar_c{0.0f, hh - 17.0f};
    const Vec2f bar_sz{424.0f, 34.0f};
    Vec2f btn_c{6.0f, hh - 55.0f}, btn_sz{168.0f, 26.0f};
    const bool over = resume_ >= 0 && buttons_.hover() == resume_;
    const ComponentPlacement* pt = pause_text_ >= 0 ? &layout_.placement(static_cast<uint32_t>(pause_text_)) : nullptr;
    const ComponentPlacement* pb = resume_ >= 0 ? &layout_.placement(static_cast<uint32_t>(resume_)) : nullptr;
    const bool shell = f.shells_loaded && pause_shell_ >= 0 && layout_.shell_active(static_cast<uint32_t>(pause_shell_)) && pt &&
                       pt->placed && pb && pb->placed;
    if (shell) {
        bar_c = pt->size.x > 0 ? pt->rect_center : pt->center;
        btn_c = pb->size.x > 0 ? pb->rect_center : pb->center;
        if (pb->size.x > 0 && pb->size.y > 0) btn_sz = pb->size;
        const CommandBarComponent& bc = (*table_)[static_cast<size_t>(resume_)];
        if (over && !bc.mouse_over_texture.empty())
            add_atlas_quad(dl_, kLayer, HudList::Alpha, *atlas_, bc.mouse_over_texture[0], btn_c, btn_sz, 1.0f, Rgba8{});
        stats_.pause_shell = true;
    } else {
        const Rgba8 metal{36, 40, 46, 235}, metal_edge{96, 102, 110, 255};
        frame_rect(dl_, kLayer, {bar_c.x, bar_c.y + 2.0f}, {bar_sz.x + 14.0f, bar_sz.y + 10.0f}, metal, metal_edge);
        frame_rect(dl_, kLayer, bar_c, bar_sz, Rgba8{196, 176, 8, 245}, Rgba8{250, 228, 40, 255});
        frame_rect(dl_, kLayer, btn_c, {btn_sz.x + 10.0f, btn_sz.y + 8.0f}, metal, metal_edge);
        frame_rect(dl_, kLayer, btn_c, btn_sz, over ? Rgba8{170, 24, 24, 245} : Rgba8{120, 10, 12, 245}, Rgba8{230, 60, 50, 255});
    }
    HudTextStyle st;
    st.font = font_of(pause_text_, 9.0f);
    st.align = TextAlign::Center;
    st.color = Rgba8{214, 92, 26, 255};
    add_text(dl_, kLayer, HudList::Text, *fonts_, canvas_, upper32(text_or(text_, "TEXT_GAME_PAUSED")), bar_c, st);
    const CommandBarComponent* rc = resume_ >= 0 ? &(*table_)[static_cast<size_t>(resume_)] : nullptr;
    st.font = font_of(resume_, 9.0f);
    st.color = over ? Rgba8{255, 150, 140, 255} : (rc && rc->has_text_color ? rc->text_color : Rgba8{255, 64, 64, 255});
    st.emboss = rc ? rc->text_emboss : true;
    add_text(dl_, kLayer, HudList::Text, *fonts_, canvas_,
             upper32(text_or(text_, "TEXT_BUTTON_RESUME_GAME")), btn_c, st);
    if (resume_ >= 0) hit(resume_, kLayer, btn_c, btn_sz);
    stats_.pause_banner = true;
}

// [port: Gabriel, original screenshot] Mission Objectives box: objective_back width (Size x 266), right edge 24 units
// inside the canvas, bottom 30 units above the canvas bottom; header + 1-unit rule + "n. text" lines wrapped to the
// box (objective_text Size y = line spacing, objective_header_text Size y = header spacing).
// #691 the two sections of the objectives panel 0x2fdef0 [H]: while any objective is a battle-info line, its
// TEXT_TEST_BATTLE_INFO_HEADER section comes first with those lines ("n. " = the line's place in the whole list + 1),
// then the TEXT_TEST_OBJECTIVE_HEADER section (always) with the other objectives and their completed / failed marks.
// Retail numbers those by the serial Add_Objective gave them (a per-list counter, 0x326460 +0xd0); the port has no
// serial and uses the place in the list + 1 too, the same while nothing is removed [M: the counter's first value].
void TacticalHud::build_objectives(const TacticalHudFrame& f) {
    if (f.objectives.empty() || f.objectives_hidden) return;
    const CommandBarComponent* back = obj_back_ >= 0 ? &(*table_)[static_cast<size_t>(obj_back_)] : nullptr;
    const CommandBarComponent* hdr = obj_header_ >= 0 ? &(*table_)[static_cast<size_t>(obj_header_)] : nullptr;
    const CommandBarComponent* txt = obj_text_ >= 0 ? &(*table_)[static_cast<size_t>(obj_text_)] : nullptr;
    const CommandBarComponent* ico = obj_icon_ >= 0 ? &(*table_)[static_cast<size_t>(obj_icon_)] : nullptr;
    const float width = back && back->has_size && back->size.x > 100.0f ? back->size.x : 266.0f;
    const float pad_x = back && back->offset.x > 0 ? back->offset.x : 5.0f, pad_y = 4.0f;
    const float header_h = hdr && hdr->has_size && hdr->size.y > 0 ? hdr->size.y : 18.0f;
    const float line_h = txt && txt->has_size && txt->size.y > 0 ? txt->size.y : 16.0f;
    const int32_t hf = font_of(obj_header_, 8.0f), tf = font_of(obj_text_, 7.0f);
    if (hf < 0 || tf < 0) return;
    struct Line {
        std::u32string text;
        HudObjective::State state;
        bool first;
    };
    std::vector<Line> battle_info_lines, objective_lines;
    const float wrap_px = (width - 2.0f * pad_x - 12.0f) / canvas_.units_per_pixel_x;
    int n = 0;
    for (const HudObjective& o : f.objectives) {
        const std::u32string t = hud_objective_text(text_, o);
        char num[16];
        std::snprintf(num, sizeof num, "%d. ", ++n);
        bool first = true;
        for (std::u32string& w : wrap_text(*fonts_, tf, ascii32(num) + t, wrap_px)) {
            (o.battle_info ? battle_info_lines : objective_lines).push_back({std::move(w), o.state, first});
            first = false;
        }
        ++stats_.objectives;
        if (o.battle_info) ++stats_.battle_info;
    }
    stats_.objective_lines = static_cast<uint32_t>(battle_info_lines.size() + objective_lines.size());
    const float section_h = header_h + 4.0f;  // a header and the gap under its rule
    const float info_h = battle_info_lines.empty() ? 0.0f : section_h + line_h * static_cast<float>(battle_info_lines.size());
    const float height = pad_y + info_h + section_h + line_h * static_cast<float>(objective_lines.size()) + pad_y;
    const float right = 0.5f * canvas_.width - 24.0f, bottom = -0.5f * canvas_.height + 30.0f;
    const float left = right - width, top = bottom + height;
    const auto layer = [](const CommandBarComponent* c, int32_t def) {
        return static_cast<uint32_t>(std::clamp(c ? c->base_layer : def, 0, static_cast<int32_t>(kHudLayers) - 1));
    };
    const uint32_t bl = layer(back, 3), tl = layer(txt, 4);
    {  // translucent backing [port: the original's dark box]
        HudQuad q;
        q.min = {left, bottom};
        q.max = {right, top};
        q.color = Rgba8{0, 0, 0, 110};
        dl_.add(bl, HudList::Alpha, q);
    }
    HudTextStyle hs;
    hs.font = hf;
    hs.color = hdr && hdr->has_text_color ? hdr->text_color : Rgba8{};
    hs.outline = hdr ? hdr->text_outline : true;
    hs.align = TextAlign::Left;
    std::u32string header = f.objectives_header;
    if (header.empty()) header = text_or(text_, "TEXT_TEST_OBJECTIVE_HEADER");
    float y = top - pad_y;  // the top of the next section
    const auto draw_line = [&](const Line& l, float ly, bool marks) {
        const bool done = l.state == HudObjective::State::Complete, failed = l.state == HudObjective::State::Failed;
        HudTextStyle st;
        st.font = tf;
        st.color = txt && txt->has_text_color ? txt->text_color : Rgba8{};
        if (done) st.color = txt && txt->has_text_color2 ? txt->text_color2 : Rgba8{128, 128, 128, 255};
        if (failed) st.color = hdr && hdr->has_text_color2 ? hdr->text_color2 : Rgba8{255, 0, 0, 255};
        st.outline = txt ? txt->text_outline : true;
        st.align = TextAlign::Left;
        if (marks && l.first && ico && (done || failed)) {
            const std::vector<std::string>& v = done ? ico->icon_texture : ico->icon_alternate_texture;
            if (!v.empty())
                add_atlas_quad(dl_, tl, HudList::Alpha, *atlas_, v[0], {left - 8.0f, ly}, {12.0f, 12.0f}, 1.0f, Rgba8{},
                               {12.0f, 12.0f});
        }
        add_text(dl_, tl, HudList::Text, *fonts_, canvas_, l.text, {left + pad_x + 6.0f, ly}, st);
    };
    // One section: the header, the rule under it and its lines; marks = the completed / failed icons.
    const auto section = [&](std::u32string title, const std::vector<Line>& rows, bool marks) {
        const float hy = y - 0.5f * header_h;
        add_text(dl_, tl, HudList::Text, *fonts_, canvas_, upper32(std::move(title)), {left + pad_x, hy}, hs);
        {  // rule under the header
            HudQuad q;
            q.min = {left + pad_x - 2.0f, hy - 0.5f * header_h - 1.0f};
            q.max = {right - 2.0f, hy - 0.5f * header_h};
            q.color = Rgba8{200, 204, 210, 220};
            dl_.add(tl, HudList::Alpha, q);
        }
        float ly = hy - 0.5f * header_h - 4.0f - 0.5f * line_h;
        for (const Line& l : rows) {
            draw_line(l, ly, marks);
            ly -= line_h;
        }
        y -= section_h + line_h * static_cast<float>(rows.size());
    };
    if (!battle_info_lines.empty()) section(text_or(text_, "TEXT_TEST_BATTLE_INFO_HEADER"), battle_info_lines, false);
    section(std::move(header), objective_lines, true);
}

// [port: Gabriel, 2026-11-13] Squadron wing buttons (HudWing): a column at the left edge of the canvas, 40 units below
// its middle, one 172 x 24 button per wing that has a squadron: "LABEL  n" (n = squadrons) and the key hint at the right.
// Selected look while the whole wing is selected, brighter while hovered. Hit ids kWingHitBase + wing index.
// #602 (from build_fleet_outlines) a fleet group's ground outline: centred on its live members' centroid and enclosing
// every member and its own selection circle, plus a small margin. Empty with no live member.
std::optional<FleetOutline> fleet_outline(const HudFleetGroup& g, std::span<const HudUnit> units, std::span<const HudTypeInfo> types) {
    constexpr float kMargin = 12.0f;
    std::vector<const HudUnit*> live;
    for (const uint32_t id : g.members) {
        const auto it = std::lower_bound(units.begin(), units.end(), id, [](const HudUnit& u, uint32_t v) { return u.id < v; });
        if (it != units.end() && it->id == id) live.push_back(&*it);
    }
    if (live.empty()) return std::nullopt;
    Vec3 c{};
    for (const HudUnit* u : live) {
        c.x += u->position.x;
        c.y += u->position.y;
        c.z += u->position.z;
    }
    const float n = static_cast<float>(live.size());
    c = {c.x / n, c.y / n, c.z / n};
    float r = 0.0f;
    for (const HudUnit* u : live) {
        const HudTypeInfo* t = u->type < types.size() ? &types[u->type] : nullptr;
        const float own = t && t->select_box_scale > 0.0f ? t->select_box_scale * t->scale : 0.0f;
        const float dx = u->position.x - c.x, dy = u->position.y - c.y;
        r = std::max(r, std::sqrt(dx * dx + dy * dy) + own);
    }
    return FleetOutline{c, r + kMargin};
}

// [port: Gabriel, 2026-11-22, #178] A selected locked fleet group (any member selected) gets one ground outline
// (fleet_outline): a selection circle in the local player's selection material (the unit circles' drawing). Not while
// targeting or in a cinematic, as the unit circles.
void TacticalHud::build_fleet_outlines(const TacticalHudFrame& f, std::span<const HudUnit> units,
                                       std::span<const HudTypeInfo> types) {
    if (!f.fleet_groups_on || f.world.targeting_active || f.world.cinematic) return;
    for (size_t k = 0; k < f.fleet_groups.size() && k < fleet_selected_.size(); ++k) {
        const HudFleetGroup& g = f.fleet_groups[k];
        if (!g.locked || fleet_selected_[k] == 0) continue;
        const std::optional<FleetOutline> o = fleet_outline(g, units, types);
        if (!o) continue;
        SelectionBlob sb;
        sb.id = 0;
        sb.center = o->centre;
        sb.radius = o->radius;
        sb.land = f.world.land;
        if (f.world.selection_material) sb.material = f.world.selection_material(f.world.local_player, f.world.land, false, false);
        if (f.world.selection_color) sb.color = f.world.selection_color(f.world.local_player);
        blobs_.push_back(std::move(sb));
        ++stats_.fleet_outlines;
    }
}

size_t TacticalHud::panel_slot_count() const {
    size_t n = 0;
    while (n < slot_component_.size() && slot_component_[n] >= 0) ++n;
    return n;
}

// [port: Gabriel, 2026-11-22, #172 / #174] Fleet groups in the selected-unit bar: each run of panel slots holding one
// group's units gets a frame (one per row the run spans) and, over the top of its first row (#598), a header tab with the
// group's number, its name and a lock when locked. The tab is a hit box (kFleetTabHitBase + tab index) that selects every member.
void TacticalHud::build_fleet_tabs(const TacticalHudFrame& f) {
    if (!f.fleet_groups_on) return;
    const int32_t font = font_of(obj_text_, 8.0f);
    const size_t n = std::min({groups_.size(), slot_component_.size(), slot_rects_.size()});
    for (size_t s = 0; s < n;) {
        const uint16_t id = groups_[s].fleet;
        size_t e = s + 1;
        while (e < n && groups_[e].fleet == id && !groups_[e].overflow) ++e;
        if (id == 0 || groups_[s].overflow || slot_rects_[s].size.x <= 0.0f) {
            s = e;
            continue;
        }
        const HudFleetTabState ts = fleet_tab_state(f.fleet_groups, fleet_selected_, id);
        const HudFleetGroup* fg = ts.group;
        const bool locked = fg && fg->locked;
        const bool merge_button = ts.merge;
        const bool split_button = ts.split;
        const Rgba8 edge = locked ? Rgba8{230, 190, 80, 255} : Rgba8{120, 170, 230, 255};
        bool first = true;
        for (size_t a = s; a < e;) {  // one frame per row of the run
            const SlotRect& r0 = slot_rects_[a];
            Vec2f lo{r0.center.x - 0.5f * r0.size.x, r0.center.y - 0.5f * r0.size.y};
            Vec2f hi{r0.center.x + 0.5f * r0.size.x, r0.center.y + 0.5f * r0.size.y};
            size_t b = a + 1;
            for (; b < e && slot_rects_[b].size.x > 0.0f && std::fabs(slot_rects_[b].center.y - r0.center.y) < 1.0f; ++b) {
                const SlotRect& r = slot_rects_[b];
                lo.x = std::min(lo.x, r.center.x - 0.5f * r.size.x);
                hi.x = std::max(hi.x, r.center.x + 0.5f * r.size.x);
            }
            const uint32_t layer = r0.layer + 1;
            frame_rect(dl_, layer, {0.5f * (lo.x + hi.x), 0.5f * (lo.y + hi.y)}, {hi.x - lo.x + 4.0f, hi.y - lo.y + 4.0f},
                       Rgba8{0, 0, 0, 0}, edge);
            if (first) {
                first = false;
                // #598: the tab lies inside the frame, over the top of the run's own first row and as wide as that row.
                // The band above the row is the ability row (in the fallback layout and on the shipped shell), where the
                // tab covered the ability buttons; a tab wider than its run covered the next run's tab. Merge / Split sit
                // at the tab's right end when the row has room for them and a 32-unit label, else in a strip under it.
                constexpr float kButtonW = 34.0f, kButtonH = 12.0f, kLabelMin = 32.0f;
                const float nbuttons = (merge_button ? 1.0f : 0.0f) + (split_button ? 1.0f : 0.0f);
                const Vec2f tab_size{hi.x - lo.x + 4.0f, 14.0f};
                const Vec2f tab{0.5f * (lo.x + hi.x), hi.y - 0.5f * tab_size.y};  // under the frame's top edge
                const bool inline_buttons = tab_size.x >= kLabelMin + nbuttons * (kButtonW + 2.0f);
                const Vec2f button_size{
                    inline_buttons ? kButtonW : std::min(kButtonW, (tab_size.x - 2.0f) / std::max(nbuttons, 1.0f) - 2.0f), kButtonH};
                const float button_y = inline_buttons ? tab.y : tab.y - 0.5f * tab_size.y - 1.0f - 0.5f * kButtonH;
                frame_rect(dl_, layer, tab, tab_size, locked ? Rgba8{70, 52, 18, 230} : Rgba8{22, 40, 66, 230}, edge);
                float text_x = tab.x - 0.5f * tab_size.x + 4.0f;
                if (locked) {  // a small padlock: shackle over a body
                    const Vec2f body{text_x + 3.0f, tab.y - 1.5f};
                    frame_rect(dl_, layer, {body.x, body.y + 4.0f}, {4.0f, 4.0f}, Rgba8{0, 0, 0, 0}, edge);
                    frame_rect(dl_, layer, body, {6.0f, 5.0f}, edge, edge);
                    text_x += 9.0f;
                }
                if (font >= 0) {
                    HudTextStyle st;
                    st.font = font;
                    st.outline = true;
                    st.align = TextAlign::Left;
                    st.color = Rgba8{236, 240, 246, 255};
                    char num[16];
                    std::snprintf(num, sizeof num, "%u", static_cast<unsigned>(id));
                    std::u32string label = ascii32(num);
                    // #598: narrowed into the tab (the name dropped when even half width does not fit).
                    const float room = tab.x + 0.5f * tab_size.x - 2.0f - text_x -
                                       (inline_buttons ? nbuttons * (kButtonW + 2.0f) : 0.0f);
                    if (fg && !fg->name.empty()) {
                        const std::u32string named = label + U" " + fg->name;
                        if (0.5f * measure_text_block(*fonts_, canvas_, named, 0.0f, st).width <= room) label = named;
                    }
                    st.width_scale = fit_width_scale(measure_text_block(*fonts_, canvas_, label, 0.0f, st).width, room);
                    add_text(dl_, layer, HudList::Text, *fonts_, canvas_, label, {text_x, tab.y}, st);
                }
                hit(kFleetTabHitBase + static_cast<int32_t>(fleet_tab_ids_.size()), layer, tab, tab_size);
                // #177: Merge / Split buttons from the tab's right end (above the tab's own hit box).
                float bx = tab.x + 0.5f * tab_size.x - 1.0f;
                const auto button = [&](int32_t hit_base, const char* text) {
                    const Vec2f bc{bx - 0.5f * button_size.x, button_y};
                    bx -= button_size.x + 2.0f;
                    frame_rect(dl_, layer + 1, bc, button_size, Rgba8{40, 62, 92, 240}, Rgba8{170, 200, 240, 255});
                    if (font >= 0) {
                        HudTextStyle bst;
                        bst.font = font;
                        bst.outline = true;
                        bst.align = TextAlign::Center;
                        bst.color = Rgba8{236, 240, 246, 255};
                        bst.width_scale =
                            fit_width_scale(measure_text_block(*fonts_, canvas_, ascii32(text), 0.0f, bst).width, button_size.x - 2.0f);
                        add_text(dl_, layer + 1, HudList::Text, *fonts_, canvas_, ascii32(text), bc, bst);
                    }
                    hit(hit_base + static_cast<int32_t>(fleet_tab_ids_.size()), layer + 1, bc, button_size);
                };
                if (split_button) button(kFleetSplitHitBase, "Split");
                if (merge_button) button(kFleetMergeHitBase, "Merge");
                std::vector<uint32_t> members;
                if (fg) members = fg->members;
                else
                    for (size_t k = s; k < e; ++k) members.insert(members.end(), groups_[k].ids.begin(), groups_[k].ids.end());
                fleet_tab_ids_.push_back(std::move(members));
                fleet_tab_group_.emplace_back(id, fg ? utf32_to_utf8(fg->name) : std::string{});
            }
            a = b;
        }
        s = e;
    }
}

void TacticalHud::build_wings(const TacticalHudFrame& f) {
    const int32_t font = font_of(obj_text_, 8.0f);
    if (font < 0) return;
    constexpr uint32_t kLayer = 4;
    const Vec2f size{172.0f, 24.0f};
    const float x = -0.5f * canvas_.width + 14.0f + 0.5f * size.x;
    float y = 40.0f;
    for (size_t w = 0; w < f.wings.size() && w < kMaxWings; ++w) {
        const HudWing& wing = f.wings[w];
        wing_ids_.push_back(wing.squadrons > 0 ? wing.ids : std::vector<uint32_t>{});
        if (wing.squadrons == 0 || wing.ids.empty()) continue;
        const bool over = wing_hover_ == static_cast<int32_t>(w);
        const Rgba8 back = wing.selected ? Rgba8{30, 70, 120, 230} : over ? Rgba8{52, 58, 66, 230} : Rgba8{24, 28, 34, 210};
        const Rgba8 edge = wing.selected ? Rgba8{120, 190, 255, 255} : Rgba8{96, 102, 110, 255};
        const Vec2f c{x, y};
        frame_rect(dl_, kLayer, c, size, back, edge);
        HudTextStyle st;
        st.font = font;
        st.outline = true;
        st.align = TextAlign::Left;
        st.color = over || wing.selected ? Rgba8{255, 255, 255, 255} : Rgba8{214, 220, 228, 255};
        char n[16];
        std::snprintf(n, sizeof n, "  %u", wing.squadrons);
        add_text(dl_, kLayer, HudList::Text, *fonts_, canvas_, wing.label + ascii32(n), {c.x - 0.5f * size.x + 8.0f, c.y}, st);
        if (!wing.hotkey.empty()) {
            st.align = TextAlign::Right;
            st.color = Rgba8{150, 160, 172, 255};
            add_text(dl_, kLayer, HudList::Text, *fonts_, canvas_, wing.hotkey, {c.x + 0.5f * size.x - 8.0f, c.y}, st);
        }
        hit(kWingHitBase + static_cast<int32_t>(w), kLayer, c, size);
        ++stats_.wings;
        y -= size.y + 6.0f;
    }
}

}  // namespace alamo::ui
