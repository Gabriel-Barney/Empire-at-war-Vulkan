#include "menu_dialogs.hpp"

#include <algorithm>
#include <cstdio>

#include "alamo/core/ascii.hpp"
#include "alamo/ui/hud_components.hpp"
#include "ui_strings.hpp"

namespace alamo::ui {
using namespace menu_detail;

namespace {
// legacy docs/re/UI.md 9.4: a map without a name key lists as its file name, directory and ".TED" dropped, cut to 22 characters + "..." when
// longer than 25.
std::string map_file_label(std::string_view map) {
    if (const size_t s = map.find_last_of("\\/"); s != std::string_view::npos) map.remove_prefix(s + 1);
    if (map.size() >= 4 && ascii_iequals(map.substr(map.size() - 4), ".TED")) map.remove_suffix(4);
    if (map.size() > 25) return std::string(map.substr(0, 22)) + "...";
    return std::string(map);
}
}  // namespace

std::u32string FrontEnd::Skirmish::skirmish_row_text(FrontEnd& host, const SkirmishMapInfo& m) const {
    if (!m.label.empty()) return m.label;
    if (m.name_key.empty()) return ascii32(map_file_label(m.map));
    // "(%d) %s": the player count and the localised name; the raw key when the text database has no entry (legacy docs/re/UI.md 9.3).
    std::u32string t = host.gui_->text_db() && host.gui_->text_db()->find(m.name_key) ? host.gui_->caption_text(m.name_key) : utf8_to_utf32(m.name_key);
    return ascii32("(" + std::to_string(m.players ? m.players : m.max_players) + ") ") + t;
}

// The rows of the active tab and game type (legacy docs/re/UI.md 9.4: a space map is listed under Space, the others under Land; ccpgt t02:
// Capture Control Points lists the land maps with the CONTROL tag), each by row text case-insensitively, ties by map id. The selection is the map selected last for that game type when it is listed
// (legacy docs/re/UI.md 9.5 / 9.7), else row 0 (as retail's 0xfb950; no map is preferred by name). The row selected becomes the
// map remembered for the type.
void FrontEnd::Skirmish::fill_skirmish_maps(FrontEnd& host, GuiDialog& d) {
    struct Row {
        size_t index;
        std::u32string text;
    };
    std::vector<Row> rows;
    const auto listed = [this](const SkirmishMapInfo& m) {
        if (m.custom != custom_tab_) return false;
        if (game_type_ == kSkirmishGameSpace) return m.space;
        return !m.space && (game_type_ != kSkirmishGameControl || m.control);
    };
    for (size_t i = 0; i < maps_.size(); ++i)
        if (listed(maps_[i])) rows.push_back({i, skirmish_row_text(host, maps_[i])});
    std::sort(rows.begin(), rows.end(), [&](const Row& a, const Row& b) {
        const SkirmishMapInfo &ma = maps_[a.index], &mb = maps_[b.index];
        if (a.text != b.text) {
            const bool ab = row_text_less(a.text, b.text), ba = row_text_less(b.text, a.text);
            if (ab != ba) return ab;
        }
        if (ma.map != mb.map) return ma.map < mb.map;
        return a.index < b.index;
    });
    map_view_.clear();
    std::vector<std::u32string> items;
    int32_t sel = rows.empty() ? -1 : 0;
    int32_t last = -1;
    const size_t slot = game_type_ == kSkirmishGameSpace ? 1 : 0;
    const std::string& last_map = last_map_[slot];
    for (size_t r = 0; r < rows.size(); ++r) {
        const SkirmishMapInfo& m = maps_[rows[r].index];
        map_view_.push_back(rows[r].index);
        items.push_back(std::move(rows[r].text));
        if (last < 0 && !last_map.empty() && ascii_iequals(m.map, last_map)) last = static_cast<int32_t>(r);
    }
    if (last >= 0) sel = last;
    d.set_items("IDC_STAGING_MAP_LIST", std::move(items), sel);
    if (sel >= 0) last_map_[slot] = maps_[map_view_[static_cast<size_t>(sel)]].map;
    fill_skirmish_preview(host, d);
}

int32_t FrontEnd::Skirmish::skirmish_map_row(std::string_view map) const {
    for (size_t r = 0; r < map_view_.size(); ++r)
        if (ascii_iequals(maps_[map_view_[r]].map, map)) return static_cast<int32_t>(r);
    return -1;
}

void FrontEnd::Skirmish::fill_skirmish_game_types(FrontEnd& host, GuiDialog& d) {
    // legacy docs/re/UI.md 9.7: game types 2 Land, 3 Space and 4 Capture Control Points, each named by the text database's game
    // type entry. The rows stay in that order whatever their text (#1117: retail lists Land, Space, Land Control): the rc
    // marks the list LBS_SORT, but the list gadget keeps rows in insertion order (UI.md 3.7.1 [M]; the LBS_SORT GC map list
    // is unsorted in retail too). The row of the type selected last is selected.
    struct Row {
        int32_t type;
        std::u32string text;
    };
    std::vector<Row> rows{{kSkirmishGameLand, host.text_or("TEXT_GAME_TYPE_TEAM_LAND", host.gui_->port_text(U"Land"))},
                          {kSkirmishGameSpace, host.text_or("TEXT_GAME_TYPE_TEAM_SPACE", host.gui_->port_text(U"Space"))},
                          {kSkirmishGameControl, host.text_or("TEXT_GAME_TYPE_CAPTURE_CONTROL_POINTS", host.gui_->port_text(U"Capture Control Points"))}};
    game_type_rows_.clear();
    std::vector<std::u32string> items;
    for (Row& r : rows) {
        game_type_rows_.push_back(r.type);
        items.push_back(std::move(r.text));
    }
    d.set_items("IDC_GAME_TYPE_LIST", std::move(items), skirmish_game_type_row(game_type_));
}

int32_t FrontEnd::Skirmish::skirmish_game_type_row(int32_t type) const {
    for (size_t r = 0; r < game_type_rows_.size(); ++r)
        if (game_type_rows_[r] == type) return static_cast<int32_t>(r);
    return -1;
}

void FrontEnd::Skirmish::fill_skirmish_colours(GuiDialog& d) {
    char id[32];
    for (int32_t p = 0; p < skirmish_slots_; ++p) {  // the shown slots
        std::snprintf(id, sizeof id, "IDC_PLAYER_COLOR_%d", p);
        const bool has = !colour_palette_.empty();
        d.show(id, has);
        if (!has) continue;
        // legacy docs/re/UI.md 3.7.1: one U+25A0 per palette entry, drawn in the entry's colour.
        d.set_items(id, std::vector<std::u32string>(colour_palette_.size(), std::u32string(1, 0x25A0)),
                    skirmish_slot_open(d, p) ? -1 : std::min(slot_colour_[p], static_cast<int32_t>(colour_palette_.size()) - 1));
        if (GuiControl* c = d.get(id)) c->item_colors = colour_palette_;
    }
}

int32_t FrontEnd::Skirmish::skirmish_colour(int32_t slot) const {
    return slot >= 0 && slot < skirmish_slots_ && !colour_palette_.empty() ? std::min(slot_colour_[slot], static_cast<int32_t>(colour_palette_.size()) - 1) : -1;
}

// IDC_IMAGE and its start numbers for the selected row (legacy docs/re/UI.md 9.6 / 9.6.1); IDC_SCENARIO_DESCRIPTION_TEXT_BOX is switched
// off and never filled (9.6.2).
void FrontEnd::Skirmish::fill_skirmish_preview(FrontEnd& host, GuiDialog& d) {
    const GuiControl* list = d.get("IDC_STAGING_MAP_LIST");
    const SkirmishMapInfo* m = list && list->selected >= 0 && static_cast<size_t>(list->selected) < map_view_.size()
                                   ? &maps_[map_view_[static_cast<size_t>(list->selected)]]
                                   : nullptr;
    SkirmishPreview pv;
    if (m && host.p_.skirmish_preview) pv = host.p_.skirmish_preview(*m);
    d.set_image("IDC_IMAGE", pv.texture);
    if (GuiControl* c = d.get("IDC_IMAGE")) {
        c->image_frame = true;
        c->markers.clear();
        for (size_t i = 0; i < pv.starts.size(); ++i)  // start i shows the number i + 1, opaque white
            c->markers.push_back({pv.starts[i], ascii32(std::to_string(i + 1)), Rgba8{255, 255, 255, 255}});
    }
    mark_skirmish_starts(host, d);
    d.set_text("IDC_SCENARIO_DESCRIPTION_TEXT_BOX", std::u32string());
    d.show("IDC_SCENARIO_DESCRIPTION_TEXT_BOX", false);
}

// #2176 (0x103a40, 0x102320 [H]): under the number of start i stands the preview icon of team i's faction; a team without
// players, or whose players have different factions, shows none.
void FrontEnd::Skirmish::mark_skirmish_starts(const FrontEnd& host, GuiDialog& d) const {
    GuiControl* image = d.get("IDC_IMAGE");
    if (!image) return;
    const auto selected = [&](const char* row, int32_t slot) {
        char id[32];
        std::snprintf(id, sizeof id, row, slot);
        const GuiControl* c = d.get(id);
        return c ? c->selected : -1;
    };
    for (size_t i = 0; i < image->markers.size(); ++i) {
        int32_t faction = -1;
        bool mixed = false;
        for (int32_t p = 0; p < skirmish_slots_; ++p) {
            if (skirmish_slot_open(d, p) || selected("IDC_PLAYER_TEAM_%d", p) != static_cast<int32_t>(i)) continue;
            const int32_t f = selected("IDC_PLAYER_FACTION_%d", p);
            mixed = mixed || (faction != -1 && f != faction);
            faction = f;
        }
        const bool known = !mixed && faction >= 0 && static_cast<size_t>(faction) < host.p_.skirmish_factions.size();
        image->markers[i].icon = known ? host.p_.skirmish_factions[static_cast<size_t>(faction)].map_preview_icon : std::string();
    }
}

// legacy docs/re/UI.md 9.7: the picks are stored as they are, then in slot order slot 0 keeps its colour and each later slot whose colour
// an earlier slot uses takes the lowest colour index no earlier slot uses; the combos show the result.
void FrontEnd::Skirmish::resolve_skirmish_colours(GuiDialog& d) {
    const int32_t kUsed = skirmish_slots_;  // every shown slot
    const auto palette = static_cast<int32_t>(colour_palette_.size());
    for (int32_t p = 1; p < kUsed; ++p) {
        if (skirmish_slot_open(d, p)) continue;  // no player: not in the rule, shown blank
        const auto taken = [&](int32_t col) {
            for (int32_t q = 0; q < p; ++q)
                if (!skirmish_slot_open(d, q) && slot_colour_[q] == col) return true;
            return false;
        };
        if (!taken(slot_colour_[p])) continue;
        for (int32_t col = 0; col < palette; ++col)
            if (!taken(col)) {
                slot_colour_[p] = col;
                break;
            }
    }
    char id[32];
    for (int32_t p = 0; p < kUsed; ++p) {
        std::snprintf(id, sizeof id, "IDC_PLAYER_COLOR_%d", p);
        const GuiControl* c = d.get(id);
        const int32_t want = skirmish_slot_open(d, p) ? -1 : slot_colour_[p];
        if (c && c->selected != want) d.set_selected(id, want);
    }
}

// ---- the skirmish options dialog ----
namespace {
const char* win_condition_key(int32_t w) {
    switch (w) {
        case kWinAllUnits: return "TEXT_WIN_CONDITION_ALL_ENEMY_UNITS_DESTROYED";
        case kWinAllStructures: return "TEXT_WIN_CONDITION_ALL_ENEMY_STRUCTURES_DESTROYED";
        case kWinCommandHq: return "TEXT_WIN_CONDITION_ENEMY_COMMAND_HQ_DESTROYED";
        case kWinControlPoints: return "TEXT_WIN_CONDITION_CONTROL_POINT_DOMINATION";
        default: return "TEXT_WIN_CONDITION_SPACE_ENEMY_STARBASE_DESTROYED";
    }
}
}  // namespace

void FrontEnd::Skirmish::fill_skirmish_options(FrontEnd& host, GuiDialog& d, const SkirmishOptionsSetup& o) {
    const int32_t lo = std::max(0, o.min_credits / kCreditStep), hi = std::max(lo, o.max_credits / kCreditStep);
    d.set_range("IDC_SKIRMISH_CREDITS_SLIDER", lo, hi);
    d.set_value("IDC_SKIRMISH_CREDITS_SLIDER", std::clamp(o.credits / kCreditStep, lo, hi));
    d.set_checked("IDC_ALLOW_HEROES", o.heroes);
    d.set_checked("IDC_ALLOW_STARTING_UNIT_PURCHASE", o.starting_units);
    d.set_checked("IDC_ALLOW_SUPER_WEAPONS", o.super_weapons);
    d.set_checked("IDC_PRE_BUILT_BASE", o.prebuilt_base);
    // legacy docs/re/UI.md 9.7 (0x4ace40): the rows of the game type; the value steps to the type's default when it is not one of them
    // (0x4ad000). CBS_SORT is not acted on by the gadget (legacy docs/re/UI.md 3.7.1 [M]): the rows stay in condition order.
    skirmish_win_rows_ = game_type_ == kSkirmishGameControl ? std::vector<int32_t>{kWinControlPoints}
                         : game_type_ == kSkirmishGameSpace ? std::vector<int32_t>{kWinAllUnits, kWinStarbase}
                                                            : std::vector<int32_t>{kWinAllUnits, kWinAllStructures, kWinCommandHq};
    // mcx4 t14 (0x4acf00 / 0x4ad000): the type's default is MP_Default_Land / Space_Tactical_Win_Condition; one the rows
    // lack steps to the next row above it, wrapping to the first [M: step order].
    const int32_t fallback = game_type_ == kSkirmishGameControl ? kWinControlPoints : game_type_ == kSkirmishGameSpace ? o.space_default_win : o.land_default_win;
    int32_t sel = -1;
    for (size_t i = 0; i < skirmish_win_rows_.size(); ++i)
        if (skirmish_win_rows_[i] == o.win_condition) sel = static_cast<int32_t>(i);
    for (size_t i = 0; i < skirmish_win_rows_.size() && sel < 0; ++i)
        if (skirmish_win_rows_[i] == fallback) sel = static_cast<int32_t>(i);
    for (size_t i = 0; i < skirmish_win_rows_.size() && sel < 0; ++i)
        if (skirmish_win_rows_[i] > fallback) sel = static_cast<int32_t>(i);
    if (sel < 0 && !skirmish_win_rows_.empty()) sel = 0;
    std::vector<std::u32string> rows;
    for (const int32_t w : skirmish_win_rows_) rows.push_back(host.text(win_condition_key(w)));
    d.set_items("IDC_WIN_CONDITION_COMBO", std::move(rows), sel);
    skirmish_options_rules(d);
}

void FrontEnd::Skirmish::skirmish_options_rules(GuiDialog& d) const {
    if (const GuiControl* c = d.get("IDC_SKIRMISH_CREDITS_SLIDER")) d.set_text("IDC_SKIRMISH_CREDITS_VALUE", ascii32(std::to_string(c->value * kCreditStep)));
    // 0x4aceb0: the HQ condition forces the pre-built base on and disables the box; the Space type unchecks and disables it.
    const GuiControl* w = d.get("IDC_WIN_CONDITION_COMBO");
    const int32_t win = w && w->selected >= 0 && static_cast<size_t>(w->selected) < skirmish_win_rows_.size()
                            ? skirmish_win_rows_[static_cast<size_t>(w->selected)]
                            : 0;
    if (game_type_ == kSkirmishGameSpace) d.set_checked("IDC_PRE_BUILT_BASE", false);
    if (win == kWinCommandHq) d.set_checked("IDC_PRE_BUILT_BASE", true);
    d.enable("IDC_PRE_BUILT_BASE", game_type_ != kSkirmishGameSpace && win != kWinCommandHq);
}

SkirmishOptionsSetup FrontEnd::Skirmish::read_skirmish_options(FrontEnd& host, const GuiDialog& d) const {
    SkirmishOptionsSetup o = host.p_.skirmish_option_defaults;
    if (const GuiControl* c = d.get("IDC_SKIRMISH_CREDITS_SLIDER")) o.credits = c->value * kCreditStep;
    if (const GuiControl* c = d.get("IDC_ALLOW_HEROES")) o.heroes = c->checked;
    if (const GuiControl* c = d.get("IDC_ALLOW_STARTING_UNIT_PURCHASE")) o.starting_units = c->checked;
    if (const GuiControl* c = d.get("IDC_ALLOW_SUPER_WEAPONS")) o.super_weapons = c->checked;
    if (const GuiControl* c = d.get("IDC_PRE_BUILT_BASE")) o.prebuilt_base = c->checked;
    if (const GuiControl* c = d.get("IDC_WIN_CONDITION_COMBO"); c && c->selected >= 0 && static_cast<size_t>(c->selected) < skirmish_win_rows_.size())
        o.win_condition = skirmish_win_rows_[static_cast<size_t>(c->selected)];
    o.set = true;
    return o;
}

// ui1 t07 [port] (legacy docs/re/UI.md 9.6.1: the map's start positions cap IDC_PLAYER_TEAM_n; the original's slot name rows are not
// recovered): one row per player the selected map takes (2..8). Slot 0 is the local player, slot 1 an AI, slots 2.. a
// "Closed" / "AI" choice (Closed first, so the default game stays one against one); teams 1..N. #435
// (docs/re/SKIRMISH_DEFAULT_TEAMS.md [H]): slot 0 team 1, slot 1 team 2 (the local team XOR 1), every later slot team 1
// (a new slot record's team is 0 and opening the slot does not set it).
// #435 (docs/re/SKIRMISH_DEFAULT_TEAMS.md [H]): the team row a slot opens on. The staging setup 0xf1230 gives the local
// record team 0 and the AI record team 0 XOR 1 (0 when there is only one team); a slot opened later gets a fresh record
// (0x2c1f0: team 0) whose team the open handler 0xf2690 leaves alone.
namespace {
int32_t skirmish_default_team(int32_t slot) { return slot == 1 ? 1 : 0; }
}  // namespace

void FrontEnd::Skirmish::fill_skirmish_slots(FrontEnd& host, GuiDialog& d) {
    const GuiControl* list = d.get("IDC_STAGING_MAP_LIST");
    const SkirmishMapInfo* m = list && list->selected >= 0 && static_cast<size_t>(list->selected) < map_view_.size()
                                   ? &maps_[map_view_[static_cast<size_t>(list->selected)]]
                                   : nullptr;
    const uint32_t players = m ? (m->players ? m->players : m->max_players) : 2u;
    skirmish_slots_ = std::clamp(static_cast<int32_t>(players), 2, 8);
    // 0xfa1c0 [H]: each row is "%ls %d" of TEXT_MP_TEAM_NUMBER ("Team 1"); the bare number without that text.
    std::vector<std::u32string> teams;
    const std::u32string team_word = host.gui_->text_db() && host.gui_->text_db()->find("TEXT_MP_TEAM_NUMBER") ? host.text("TEXT_MP_TEAM_NUMBER") : std::u32string();
    for (int32_t t = 1; t <= skirmish_slots_; ++t)
        teams.push_back(team_word.empty() ? ascii32(std::to_string(t)) : team_word + U" " + ascii32(std::to_string(t)));
    char id[32];
    for (int32_t p = 0; p < 8; ++p) {
        const bool used = p < skirmish_slots_;
        for (const char* row : {"IDC_PLAYER_NAME_%d", "IDC_PLAYER_FACTION_%d", "IDC_PLAYER_COLOR_%d", "IDC_PLAYER_TEAM_%d"}) {
            std::snprintf(id, sizeof id, row, p);
            d.show(id, used);
        }
        if (!used) continue;
        std::snprintf(id, sizeof id, "IDC_PLAYER_NAME_%d", p);
        const GuiControl* name = d.get(id);
        // skm1 t06 (SKIRMISH_SETUP §1, staging open path 0xf1230): an AI slot picks its difficulty (slot +0x158) from
        // TEXT_EASY / MEDIUM / HARD_AI_PLAYER, Easy first (the slot's 0 of 0x2c1f0 [H]); slots 2.. start
        // TEXT_OPEN_PLAYER (no player) [port: slot 0 is the local player, slot 1 always an AI].
        const std::u32string easy = host.text("TEXT_EASY_AI_PLAYER"), medium = host.text("TEXT_MEDIUM_AI_PLAYER"), hard = host.text("TEXT_HARD_AI_PLAYER");
        if (p == 0) d.set_items(id, {host.gui_->port_text(U"Player")}, 0);
        else if (p == 1) d.set_items(id, {easy, medium, hard}, name && name->items.size() == 3 ? std::clamp(name->selected, 0, 2) : 0);
        else d.set_items(id, {host.text("TEXT_OPEN_PLAYER"), easy, medium, hard}, name && name->items.size() == 4 ? std::clamp(name->selected, 0, 3) : 0);
        std::snprintf(id, sizeof id, "IDC_PLAYER_FACTION_%d", p);
        const GuiControl* fc = d.get(id);
        // modc t47 (SKIRMISH_SETUP §2.8): slot 0 = the profile's faction row; the AI slot = that row XOR 1, 0 when the list
        // has no such row [port: slots 2.. row p % 2].
        const auto nfac = static_cast<int32_t>(skirmish_factions_.size());
        const int32_t want = p == 0 ? local_faction_row_ : p == 1 ? (local_faction_row_ ^ 1) : p % 2;
        const int32_t fdefault = nfac == 0 ? -1 : want < nfac ? want : 0;
        const int32_t fsel = fc && fc->selected >= 0 && fc->items.size() == skirmish_factions_.size() ? fc->selected : fdefault;
        d.set_items(id, skirmish_factions_, fsel);
        std::snprintf(id, sizeof id, "IDC_PLAYER_TEAM_%d", p);
        const GuiControl* tc = d.get(id);
        const int32_t tsel = tc && tc->selected >= 0 && tc->items.size() == teams.size() ? tc->selected : skirmish_default_team(p);
        d.set_items(id, teams, tsel);
        if (skirmish_slot_open(d, p)) {  // 0xfe7c0 [H]: an Open slot's faction and team boxes are cleared (blank)
            for (const char* row : {"IDC_PLAYER_FACTION_%d", "IDC_PLAYER_TEAM_%d"}) {
                std::snprintf(id, sizeof id, row, p);
                d.set_selected(id, -1);
            }
        }
    }
    fill_skirmish_colours(d);
    mark_skirmish_starts(host, d);
}

// Slots 2.. on their first row (TEXT_OPEN_PLAYER): no player.
bool FrontEnd::Skirmish::skirmish_slot_open(const GuiDialog& d, int32_t slot) const {
    if (slot < 2) return false;
    char id[32];
    std::snprintf(id, sizeof id, "IDC_PLAYER_NAME_%d", slot);
    const GuiControl* nm = d.get(id);
    return !nm || nm->selected < 1;
}

void FrontEnd::Skirmish::fill_skirmish(FrontEnd& host, GuiDialog& d) {
    maps_ = host.p_.skirmish_maps ? host.p_.skirmish_maps() : std::vector<SkirmishMapInfo>{};
    colour_palette_ = host.p_.player_colors ? host.p_.player_colors() : std::vector<Rgba8>{};
    for (int32_t i = 0; i < 8; ++i) slot_colour_[i] = i;  // the default colour is the slot index
    // modc t47 (SKIRMISH_SETUP §2.8): the local slot opens on the profile's faction and colour; the AI slot takes colour 1,
    // or 2 when the local colour is 1 [port: slots 2.. keep their index].
    const SkirmishProfile prof = host.p_.skirmish_profile ? host.p_.skirmish_profile() : SkirmishProfile{};
    local_faction_row_ = 0;
    for (size_t i = 0; i < host.p_.skirmish_factions.size(); ++i)
        if (!prof.faction.empty() && host.p_.skirmish_factions[i].name == prof.faction) local_faction_row_ = static_cast<int32_t>(i);
    if (prof.colour >= 0 && prof.colour <= 8) {
        slot_colour_[0] = prof.colour;
        slot_colour_[1] = prof.colour == 1 ? 2 : 1;
    }
    custom_tab_ = false;  // the Official tab is active when the dialog opens
    fill_skirmish_game_types(host, d);
    fill_skirmish_maps(host, d);
    d.show("IDC_SELECT_OFFICIAL_MAPS", true);
    d.show("IDC_SELECT_CUSTOM_MAPS", true);
    std::vector<std::u32string> factions;
    for (const SkirmishFaction& f : host.p_.skirmish_factions)
        factions.push_back(!f.text_id.empty() && host.gui_->text_db() && host.gui_->text_db()->find(f.text_id) ? host.gui_->caption_text(f.text_id)
                                                                                                     : host.faction_label(f.name));
    skirmish_factions_ = std::move(factions);
    fill_skirmish_slots(host, d);
}

bool FrontEnd::Skirmish::handles(std::string_view n) const {
    return ascii_iequals(n, kSkirmish) || ascii_iequals(n, kSkirmishAdvanced);
}

void FrontEnd::Skirmish::setup(FrontEnd& host, GuiDialog& d) {
    const std::string_view n = d.name();
    if (ascii_iequals(n, kSkirmish)) {
        fill_skirmish(host, d);
    } else {
        fill_skirmish_options(host, d, skirmish_options_.set ? skirmish_options_ : host.p_.skirmish_option_defaults);
    }
}

void FrontEnd::Skirmish::event(FrontEnd& host, const GuiEvent& e, std::vector<MenuAction>& out) {
    const std::string_view n = e.dialog;
    if (e.kind == GuiEvent::Kind::Cancel) {
        if (ascii_iequals(n, kSkirmish)) host.go(kSingle);
        else host.pop();
        return;
    }
    GuiDialog* d = host.gui_->find(n);
    if (e.kind == GuiEvent::Kind::Clicked) {
        const std::string_view c = e.control;
        auto is = [&](std::string_view id) { return ascii_iequals(c, id); };
        if (ascii_iequals(n, kSkirmishAdvanced) && d) {  // skm1 t02
            if (is("IDC_BUTTON_ACCEPT")) {
                skirmish_options_ = read_skirmish_options(host, *d);
                host.pop();
            } else if (is("IDC_CANCEL_BUTTON")) {
                host.pop();
            } else if (is("IDC_DEFAULTS_BUTTON")) {
                fill_skirmish_options(host, *d, host.p_.skirmish_option_defaults);
            } else if (is("IDC_ALLOW_HEROES") || is("IDC_ALLOW_STARTING_UNIT_PURCHASE") || is("IDC_ALLOW_SUPER_WEAPONS") ||
                       is("IDC_PRE_BUILT_BASE")) {
                skirmish_options_rules(*d);
            }
        } else if (ascii_iequals(n, kSkirmish) && d) {
            if (is("IDC_CANCEL_BUTTON")) host.go(kSingle);
            else if (is("IDC_SELECT_OPTIONS")) host.push(kSkirmishAdvanced);  // retail 0xea8d0 picks the skirmish dialog
            else if (is("IDC_SELECT_OFFICIAL_MAPS") || is("IDC_SELECT_CUSTOM_MAPS")) {
                custom_tab_ = is("IDC_SELECT_CUSTOM_MAPS");
                fill_skirmish_maps(host, *d);
            } else if (is("IDC_SKIRMISH_START_GAME_BUTTON")) {
                const GuiControl* list = d->get("IDC_STAGING_MAP_LIST");
                if (list && list->selected >= 0 && static_cast<size_t>(list->selected) < map_view_.size()) {
                    MenuAction a = act(MenuAction::Kind::StartSkirmish);
                    a.map = maps_[map_view_[static_cast<size_t>(list->selected)]].map;
                    a.game_type = game_type_;
                    a.skirmish_options = skirmish_options_;  // skm1 t02 (set = false: the host's defaults)
                    for (int32_t p = 0; p < skirmish_slots_; ++p) {
                        char id[32];
                        std::snprintf(id, sizeof id, "IDC_PLAYER_NAME_%d", p);
                        const GuiControl* nm = d->get(id);
                        if (p >= 2 && (!nm || nm->selected < 1)) continue;  // Open (no player)
                        // the slot's AI difficulty (slot 1: rows Easy / Medium / Hard; slots 2..: Open first)
                        const int32_t row = nm && nm->selected >= 0 ? nm->selected : (p >= 2 ? 2 : 1);
                        a.difficulties.push_back(p == 0 ? 1 : std::clamp(p >= 2 ? row - 1 : row, 0, 2));
                        if (p == 1) a.difficulty = a.difficulties.back();
                        a.colors.push_back(slot_colour_[p]);
                        std::snprintf(id, sizeof id, "IDC_PLAYER_FACTION_%d", p);
                        const GuiControl* f = d->get(id);
                        const size_t fi = f && f->selected >= 0 ? static_cast<size_t>(f->selected) : 0;
                        a.factions.push_back(fi < host.p_.skirmish_factions.size() ? host.p_.skirmish_factions[fi].name : std::string());
                        std::snprintf(id, sizeof id, "IDC_PLAYER_TEAM_%d", p);
                        const GuiControl* t = d->get(id);
                        a.teams.push_back((t && t->selected >= 0 ? t->selected : skirmish_default_team(p)) + 1);
                    }
                    out.push_back(std::move(a));
                }
            }
        }
        return;
    }
    if (!d) return;
    if (ascii_iequals(n, kSkirmish) && e.kind == GuiEvent::Kind::SelectionChanged) {
        if (e.control == "IDC_GAME_TYPE_LIST" && e.value >= 0 && static_cast<size_t>(e.value) < game_type_rows_.size()) {
            if (const int32_t t = game_type_rows_[static_cast<size_t>(e.value)]; t != game_type_) {
                game_type_ = t;
                skirmish_options_.win_condition = 0;  // skm1 t02 (legacy docs/re/UI.md 9.7, 0x4acf00 keep = 1): the type's default condition
                // [port] the pre-built base the Space type forced off is not carried to a land type
                if (t != kSkirmishGameSpace) skirmish_options_.prebuilt_base = host.p_.skirmish_option_defaults.prebuilt_base;
                fill_skirmish_maps(host, *d);
            }
        } else if (e.control == "IDC_STAGING_MAP_LIST") {
            // legacy docs/re/UI.md 9.7: every selection change stores the row's map for the current game type.
            if (e.value >= 0 && static_cast<size_t>(e.value) < map_view_.size())
                last_map_[game_type_ == kSkirmishGameSpace ? 1 : 0] = maps_[map_view_[static_cast<size_t>(e.value)]].map;
            fill_skirmish_preview(host, *d);
            fill_skirmish_slots(host, *d);  // ui1 t07
        } else if (ascii_istarts_with(e.control, "IDC_PLAYER_NAME_")) {
            fill_skirmish_slots(host, *d);  // an Open slot clears its row, an opened one fills it (0xfe7c0 [H])
            resolve_skirmish_colours(*d);
        } else if (ascii_istarts_with(e.control, "IDC_PLAYER_FACTION_") || ascii_istarts_with(e.control, "IDC_PLAYER_TEAM_")) {
            mark_skirmish_starts(host, *d);
        } else if (ascii_istarts_with(e.control, "IDC_PLAYER_COLOR_") && e.control.size() == 18 && e.value >= 0 &&
                   static_cast<size_t>(e.value) < colour_palette_.size()) {
            // legacy docs/re/UI.md 9.7: the pick is stored as it is, then the clash rule runs in slot order.
            const int32_t slot = e.control.back() - '0';
            if (slot >= 0 && slot < skirmish_slots_) {
                slot_colour_[slot] = e.value;
                resolve_skirmish_colours(*d);
            }
        }
    }
    else if (ascii_iequals(n, kSkirmishAdvanced) && (e.kind == GuiEvent::Kind::ValueChanged || e.kind == GuiEvent::Kind::SelectionChanged ||
                                                    e.kind == GuiEvent::Kind::Checked))
        skirmish_options_rules(*d);  // skm1 t02
}

}  // namespace alamo::ui
