#include "alamo/game/game_info.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <tuple>

#include "alamo/core/ascii.hpp"
#include "alamo/data/values.hpp"
#include "alamo/ui/gui_menus.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "alamo/game/hud_feeds.hpp"
#include "alamo/game/story_script.hpp"
#include "alamo/tactical/abilities/ability_types.hpp"
#include "alamo/ui/hud_abilities.hpp"
#ifdef ALAMO_SIM_HAVE_STORY
#include "alamo/lua/story_model.hpp"
#include "alamo/sim/story_session.hpp"
#endif

namespace alamo::game {

namespace {

std::u32string u32(std::string_view s) { return ui::utf8_to_utf32(s); }

std::u32string number(double v, int decimals = 0) {
    char b[64];
    std::snprintf(b, sizeof b, "%.*f", decimals, v);
    return u32(b);
}

// A text id resolved through the MasterTextFile, else the id itself (#1486: unescape \n/\t for mod descriptions).
std::u32string text_or(const ui::TextDatabase& text, std::string_view id) {
    if (const std::u16string* s = text.find(id)) return ui::gui_unescape(ui::utf16_to_utf32(*s));
    return u32(id);
}

// Whitespace / comma separated words.
std::vector<std::string> words(std::string_view s) {
    std::vector<std::string> out;
    std::string cur;
    for (const char c : s) {
        if (c == ' ' || c == ',' || c == '\t' || c == '\n' || c == '\r') {
            if (!cur.empty()) out.push_back(std::move(cur));
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    if (!cur.empty()) out.push_back(std::move(cur));
    return out;
}

std::string icon_of(std::span<const ui::HudTypeInfo> hud_types, objects::TypeIndex t) {
    return t < hud_types.size() ? hud_types[t].icon_name : std::string();
}

// t40: the button art of a type's Unit_Abilities_Data, list order; a later entry of a type replaces the earlier one, as on
// the object (AbilitySystem). Alternate_Icon_Name wins over the type's art, as on the command bar (t42).
std::vector<std::string> ability_icons(const GameData& d, objects::TypeIndex t) {
    const objects::ObjectTypeDatabase& raw = d.types.raw();
    const objects::FieldColumns& fc = raw.fields();
    std::vector<uint8_t> slots;
    std::vector<std::string> out;
    for (const objects::FieldIndex sub : d.types.get_sub_objects(t, "Unit_Abilities_Data")) {
        uint8_t type = 0;
        std::string alternate;
        for (objects::FieldIndex f = sub + 1; f < fc.size() && fc.depth[f] > fc.depth[sub]; ++f) {
            if (fc.parent[f] != sub) continue;
            if (ascii_iequals(raw.tag_name(f), "Type")) {
                for (const std::string& w : words(fc.text[f])) type = tactical::abilities::ability_type_from_name(w);
            } else if (ascii_iequals(raw.tag_name(f), "Alternate_Icon_Name")) {
                for (const std::string& w : words(fc.text[f])) alternate = w;
            }
        }
        if (type == 0) continue;
        std::string icon = alternate.empty() ? ui::ability_icon(type) : std::move(alternate);
        const auto it = std::find(slots.begin(), slots.end(), type);
        if (it != slots.end()) {
            out[static_cast<size_t>(it - slots.begin())] = std::move(icon);
        } else {
            slots.push_back(type);
            out.push_back(std::move(icon));
        }
    }
    return out;
}

}  // namespace

std::u32string type_label(const GameData& d, const ui::TextDatabase& text, objects::TypeIndex t) {
    if (t == objects::kNone || t >= d.types.size()) return {};
    if (const std::string_view id = d.types.get_string(t, "Text_ID"); !id.empty())
        if (const std::u16string* s = text.find(id)) return ui::utf16_to_utf32(*s);
    return u32(d.rules.types.size() > t ? d.rules.types[t].name : std::string());
}

// ---- encyclopedia -----------------------------------------------------------------------------------------------
ui::EncyclopediaEntry encyclopedia_entry(const GameData& d, const ui::TextDatabase& text, std::span<const ui::HudTypeInfo> hud_types,
                                         objects::TypeIndex t, bool skirmish_battle) {
    ui::EncyclopediaEntry e;
    if (t == objects::kNone || t >= d.types.size()) return e;
    e.header = type_label(d, text, t);
    e.icon = icon_of(hud_types, t);
    const galactic::TypeInfo* ti = t < d.rules.types.size() ? &d.rules.types[t] : nullptr;
    if (ti && ti->build_cost > 0) e.cost = number(ti->build_cost);
    if (ti && ti->kind == galactic::UnitKind::Planet) {
        // #1030 (0x2e2910 -> header 0x2eb890 [H]): the header number is the planet's Additional_Population_Capacity (green
        // when > 0), the weather icon sits at the right (Encyclopedia_Weather_Icon). No income row and no weather text: the
        // income is the header's "$ %d" (planet state, App::planet_popup_state) and the weather text is the weather icon's
        // own pop-up (weather_entry).
        const int32_t capacity = static_cast<int32_t>(d.types.get_float(t, "Additional_Population_Capacity"));
        e.population = std::max(capacity, 0);
        e.population_gain = capacity > 0;
        e.cost.clear();
        for (const std::string& w : words(d.types.get_string(t, "Encyclopedia_Weather_Icon"))) e.abilities = {w};
    } else {
        // t40 (HUD_GAPS §2.2, captures C3_*tooltip*): class, ability icons and the Strong / Weak icon rows, no stat rows.
        e.population = static_cast<int32_t>(d.types.get_float(t, "Population_Value"));
        for (const std::string& id : words(d.types.get_string(t, "Encyclopedia_Unit_Class")))
            if (const std::u16string* s = text.find(id)) e.unit_class = ui::utf16_to_utf32(*s);
        e.abilities = ability_icons(d, t);
        auto icons = [&](const char* tag) {
            std::vector<std::string> out;
            for (const std::string& w : words(d.types.get_string(t, tag)))
                if (const uint32_t o = d.rules.find_type(w); o != galactic::kNoIndex)
                    if (std::string i = icon_of(hud_types, static_cast<objects::TypeIndex>(o)); !i.empty()) out.push_back(std::move(i));
            return out;
        };
        e.strong = icons("Encyclopedia_Good_Against");
        e.weak = icons("Encyclopedia_Vulnerable_To");
        e.strong_label = text_or(text, "TEXT_GOOD_AGAINST");
        e.weak_label = text_or(text, "TEXT_VULNERABLE_TO");
    }
    const std::string_view text_tag = encyclopedia_text_tag(skirmish_battle, !words(d.types.get_string(t, "MP_Encyclopedia_Text")).empty());
    for (const std::string& id : encyclopedia_text_ids(d.types.get_string(t, text_tag), d.types.get_string(t, "Hero_Ability"))) {
        if (!e.description.empty()) e.description += U"\n";
        e.description += text_or(text, id);
    }
    return e;
}

// #1030 (0x2f0af0 [H], hovering a planet's map weather icon): e_topbar2, the weather icon, the weather name (header) and,
// under e_line, the weather info.
ui::EncyclopediaEntry weather_entry(const GameData& d, const ui::TextDatabase& text, objects::TypeIndex t) {
    ui::EncyclopediaEntry e;
    if (t == objects::kNone || t >= d.types.size()) return e;
    for (const std::string& w : words(d.types.get_string(t, "Encyclopedia_Weather_Icon"))) e.icon = w;
    // mcx4 t14 (MCX4_T14_RE_ANSWERS "GameObjectType.Encyclopedia_Weather_Name family"): the first word of each field.
    const WeatherLines wl = planet_weather_lines(d.types.get_string(t, "Encyclopedia_Weather_Name"),   // ledger: consumes GameObjectType.Encyclopedia_Weather_Name
                                                 d.types.get_string(t, "Encyclopedia_Weather_Info"));  // ledger: consumes GameObjectType.Encyclopedia_Weather_Info
    if (!wl.name.empty()) e.header = text_or(text, std::string(wl.name));
    if (!wl.info.empty()) e.description = text_or(text, std::string(wl.info));
    return e;
}

// ---- holocron ---------------------------------------------------------------------------------------------------
void Holocron::sample(const galactic::GalacticSim& g) {
    const int32_t day = g.galactic_day();
    if (!days_.empty() && days_.back() == day) return;
    if (players_.empty()) {
        // #997 (docs/re/HOLOCRON_CHART_PLAYERS.md): retail charts only the Rebel, Empire and Underworld players.
        std::vector<std::string_view> factions(g.players().size());
        for (size_t p = 0; p < g.players().size(); ++p)
            if (const uint32_t f = g.players()[p].faction; f < g.rules().factions.size()) factions[p] = g.rules().factions[f].name;
        players_ = holocron_chart_players(factions);
        econ_.assign(players_.size(), {});
        mil_.assign(players_.size(), {});
        planets_.assign(players_.size(), {});
    }
    days_.push_back(day);
    const objects::ObjectStore& st = g.store();
    for (size_t k = 0; k < players_.size(); ++k) {
        const int32_t p = players_[k];
        float power = 0.0f;
        auto add = [&](objects::ObjectHandle h) {
            if (st.alive(h) && static_cast<size_t>(st.type(h)) < g.rules().types.size()) power += g.rules().types[st.type(h)].ai_combat_power;
        };
        for (const galactic::FleetState& f : g.fleets())
            if (f.alive && f.owner == p)
                for (const objects::ObjectHandle h : f.contents) add(h);
        for (const galactic::PlanetState& pl : g.planets())
            for (const objects::ObjectHandle h : pl.surface)
                if (st.alive(h) && st.owner(h) == p) add(h);
        econ_[k].push_back(g.credits(p));
        mil_[k].push_back(power);
        planets_[k].push_back(static_cast<float>(g.planets_owned(p)));
    }
}

void Holocron::sample(const render::GalacticPanelSnapshot& snap) {
    const int32_t day = snap.economy.galactic_day;
    if (!days_.empty() && days_.back() == day) return;
    if (players_.empty()) {
        std::vector<std::string_view> factions(snap.diplomacy.players.size());
        for (size_t p = 0; p < snap.diplomacy.players.size(); ++p) factions[p] = snap.diplomacy.players[p].faction_name;
        players_ = holocron_chart_players(factions);
        econ_.assign(players_.size(), {});
        mil_.assign(players_.size(), {});
        planets_.assign(players_.size(), {});
    }
    days_.push_back(day);
    for (size_t k = 0; k < players_.size(); ++k) {
        const int32_t p = players_[k];
        float credits = 0.0f, power = 0.0f;
        int32_t owned = 0;
        if (p >= 0 && static_cast<size_t>(p) < snap.economy.chart_stats.size()) {
            const auto& cs = snap.economy.chart_stats[static_cast<size_t>(p)];
            credits = cs.credits;
            power = cs.combat_power;
            owned = cs.planets_owned;
        }
        econ_[k].push_back(credits);
        mil_[k].push_back(power);
        planets_[k].push_back(static_cast<float>(owned));
    }
}

ui::DroidLogInfo Holocron::droid_log(const GameSession& s, const GameData& d, const ui::TextDatabase& text,
                                     std::span<const std::u32string> advisor_rows, std::span<const ui::Rgba8> advisor_colors) const {
    ui::DroidLogInfo out;
    (void)d;
    const galactic::GalacticSim* g = s.galaxy();
    if (!g) return out;
    std::vector<std::u32string> lines;
    // ui4 t11 (P4_SIM_SYSTEMS §2.7.2): the rows of every advisor line shown in galactic mode ("Day N", the text, the
    // separator), oldest first; retail has no battle entry of its own. [port] the last 120 rows.
    // docs/re/DROID_LOG.md [H]: the advisor line push 0x49810 is the append's only caller, so story dialogs (the
    // Story_Dialog file names) never reach the Droid Log; they are the holocron's story page.
    const size_t first = advisor_rows.size() > 120 ? advisor_rows.size() - 120 : 0;
    for (size_t i = first; i < advisor_rows.size(); ++i) {
        lines.push_back(advisor_rows[i]);
        out.colors.push_back(i < advisor_colors.size() ? advisor_colors[i] : ui::Rgba8{0, 0, 0, 0});
    }
    out.entries = std::move(lines);
    // mcx4 t14 (MCX4_T14_RE_ANSWERS "Faction.Helper_Icon_Name", droid log 0x9db60): the local faction's helper droid picture.
    if (const int32_t me = s.local_player(); me >= 0 && static_cast<size_t>(me) < g->players().size())
        if (const uint32_t f = g->players()[static_cast<size_t>(me)].faction; f < d.rules.factions.size())
            out.picture = std::string(d.rules.factions[f].xml_text("Helper_Icon_Name"));  // ledger: consumes Faction.Helper_Icon_Name
    // #724 (0x9db60 [H]): the planet-ability legend rows IDC_PA_ICONn / IDC_PA_TEXTn, text localised with the id fallback.
    const data::GameConstants& gc = d.db.constants();
    const auto gcv = [&gc](std::string_view tag) {
        const auto v = gc.get(tag);
        return v ? *v : std::string_view();
    };
    for (const PlanetAbilityRow& r : planet_ability_legend(gcv("Planet_Ability_Icon_Names"),  // ledger: consumes GameConstants.Planet_Ability_Icon_Names
                                                           gcv("Planet_Ability_Text_IDs"),    // ledger: consumes GameConstants.Planet_Ability_Text_IDs
                                                           gcv("Planet_Ability_RGBs"))) {     // ledger: consumes GameConstants.Planet_Ability_RGBs
        out.legend.emplace_back(r.icon, text_or(text, r.text_id));
        out.legend_colors.push_back(r.color);
    }
    return out;
}

ui::DroidLogInfo Holocron::droid_log(const render::GalacticPanelSnapshot& snap, const GameData& d, const ui::TextDatabase& text,
                                     std::span<const std::u32string> advisor_rows, std::span<const ui::Rgba8> advisor_colors) const {
    ui::DroidLogInfo out;
    std::vector<std::u32string> lines;
    const size_t first = advisor_rows.size() > 120 ? advisor_rows.size() - 120 : 0;
    for (size_t i = first; i < advisor_rows.size(); ++i) {
        lines.push_back(advisor_rows[i]);
        out.colors.push_back(i < advisor_colors.size() ? advisor_colors[i] : ui::Rgba8{0, 0, 0, 0});
    }
    out.entries = std::move(lines);
    if (const auto* pe = snap.diplomacy.find_player(snap.local_player); pe && pe->faction < d.rules.factions.size())
        out.picture = std::string(d.rules.factions[pe->faction].xml_text("Helper_Icon_Name"));
    const data::GameConstants& gc = d.db.constants();
    const auto gcv = [&gc](std::string_view tag) {
        const auto v = gc.get(tag);
        return v ? *v : std::string_view();
    };
    for (const PlanetAbilityRow& r : planet_ability_legend(gcv("Planet_Ability_Icon_Names"),
                                                           gcv("Planet_Ability_Text_IDs"),
                                                           gcv("Planet_Ability_RGBs"))) {
        out.legend.emplace_back(r.icon, text_or(text, r.text_id));
        out.legend_colors.push_back(r.color);
    }
    return out;
}

ui::DataChartInfo Holocron::chart(const galactic::GalacticSim& g, const GameData& d, const ui::TextDatabase& text) const {
    ui::DataChartInfo c;
    c.first_cycle = days_.empty() ? 0 : days_.front();
    static constexpr ui::Rgba8 kColors[] = {{80, 160, 255, 255}, {255, 80, 64, 255}, {96, 220, 96, 255}, {255, 200, 64, 255}, {200, 120, 255, 255}};
    for (size_t k = 0; k < players_.size(); ++k) {
        const int32_t p = players_[k];
        const uint32_t f = g.players()[static_cast<size_t>(p)].faction;
        std::u32string name = u32("Player " + std::to_string(p));
        ui::Rgba8 col = kColors[k % std::size(kColors)];
        if (f < d.rules.factions.size()) {
            const galactic::FactionRules& fr = d.rules.factions[f];
            std::tie(name, col) = ui::chart_faction(text, fr.name, fr.text_id, fr.xml_text("Color"), col);
        }
        c.economy.push_back({name, col, econ_[k]});
        c.military.push_back({name, col, mil_[k]});
        c.planets.push_back({name, col, planets_[k]});
    }
    return c;
}

ui::DataChartInfo Holocron::chart(const render::GalacticPanelSnapshot& snap, const GameData& d, const ui::TextDatabase& text) const {
    ui::DataChartInfo c;
    c.first_cycle = days_.empty() ? 0 : days_.front();
    static constexpr ui::Rgba8 kColors[] = {{80, 160, 255, 255}, {255, 80, 64, 255}, {96, 220, 96, 255}, {255, 200, 64, 255}, {200, 120, 255, 255}};
    for (size_t k = 0; k < players_.size(); ++k) {
        const int32_t p = players_[k];
        std::u32string name = u32("Player " + std::to_string(p));
        ui::Rgba8 col = kColors[k % std::size(kColors)];
        if (const auto* pe = snap.diplomacy.find_player(p); pe && pe->faction < d.rules.factions.size()) {
            const galactic::FactionRules& fr = d.rules.factions[pe->faction];
            std::tie(name, col) = ui::chart_faction(text, fr.name, fr.text_id, fr.xml_text("Color"), col);
        }
        c.economy.push_back({name, col, econ_[k]});
        c.military.push_back({name, col, mil_[k]});
        c.planets.push_back({name, col, planets_[k]});
    }
    return c;
}

ui::TechTreeInfo Holocron::tech_tree(const galactic::GalacticSim& g, const GameData& d, std::span<const ui::HudTypeInfo> hud_types,
                                     int32_t player, bool space) const {
    ui::TechTreeInfo t;
    const uint32_t f = g.players()[static_cast<size_t>(player)].faction;
    // the faction's own Tech_Tree_Dialog_Name (FoC IDD_TECH_TREE_REBEL / _EMPIRE / _BLACKMARKET), not its name.
    t.dialog = f < d.rules.factions.size() ? d.rules.factions[f].tech_tree_dialog : std::string();
    t.space = space;
    const int32_t level = g.players()[static_cast<size_t>(player)].tech_level;
    const GameData* dp = &d;
    std::vector<std::string> icons(hud_types.size());
    for (size_t i = 0; i < hud_types.size(); ++i) icons[i] = hud_types[i].icon_name;
    t.item = [dp, level, icons](std::string_view type, ui::TechTreeItem& out) {
        const uint32_t ti = dp->rules.find_type(type);
        if (ti == galactic::kNoIndex) return false;
        out.icon = ti < icons.size() ? icons[ti] : std::string();
        const int32_t need = dp->rules.types[ti].tech_level;
        out.state = need <= level ? ui::TechState::Researched : need == level + 1 ? ui::TechState::Available : ui::TechState::Locked;
        return true;
    };
    return t;
}

ui::TechTreeInfo Holocron::tech_tree(const render::GalacticPanelSnapshot& snap, const GameData& d,
                                     std::span<const ui::HudTypeInfo> hud_types, int32_t player, bool space) const {
    ui::TechTreeInfo t;
    const auto* pe = snap.diplomacy.find_player(player);
    const uint32_t f = pe ? pe->faction : galactic::kNoIndex;
    t.dialog = f < d.rules.factions.size() ? d.rules.factions[f].tech_tree_dialog : std::string();
    t.space = space;
    const int32_t level = pe ? pe->tech_level : 0;
    const GameData* dp = &d;
    std::vector<std::string> icons(hud_types.size());
    for (size_t i = 0; i < hud_types.size(); ++i) icons[i] = hud_types[i].icon_name;
    t.item = [dp, level, icons](std::string_view type, ui::TechTreeItem& out) {
        const uint32_t ti = dp->rules.find_type(type);
        if (ti == galactic::kNoIndex) return false;
        out.icon = ti < icons.size() ? icons[ti] : std::string();
        const int32_t need = dp->rules.types[ti].tech_level;
        out.state = need <= level ? ui::TechState::Researched : need == level + 1 ? ui::TechState::Available : ui::TechState::Locked;
        return true;
    };
    return t;
}

ui::SummaryInfo Holocron::summary(const galactic::GalacticSim& g, const GameData& d, const ui::TextDatabase& text,
                                  std::span<const ui::HudTypeInfo> hud_types, int32_t player) const {
    ui::SummaryInfo s;
    const objects::ObjectStore& st = g.store();
    double t_income = 0, t_base = 0, t_trade = 0;
    uint32_t pop = 0;
    const uint32_t mining_tag = galactic::economy_mining_tag();
    for (PlanetIndex i = 0; i < g.planets().size(); ++i) {
        const galactic::PlanetState& p = g.planets()[i];
        if (!p.is_planet || p.owner != player) continue;
        const objects::TypeIndex pt = p.type < d.types.size() ? static_cast<objects::TypeIndex>(p.type) : objects::kNone;
        const std::u32string name = pt != objects::kNone ? type_label(d, text, pt) : u32(i < g.map().planets.name.size() ? g.map().planets.name[i] : "");
        const std::string icon = icon_of(hud_types, pt);
        // Production: the queue heads (0 ground, 1 space).
        ui::SummaryProductionRow pr;
        pr.icon = icon;
        pr.name = name;
        if (!p.queue[1].empty()) {
            pr.space_icon = icon_of(hud_types, static_cast<objects::TypeIndex>(p.queue[1].front().type));
            pr.space_text = type_label(d, text, static_cast<objects::TypeIndex>(p.queue[1].front().type));
        }
        if (!p.queue[0].empty()) {
            pr.ground_icon = icon_of(hud_types, static_cast<objects::TypeIndex>(p.queue[0].front().type));
            pr.ground_text = type_label(d, text, static_cast<objects::TypeIndex>(p.queue[0].front().type));
        }
        // #459 (docs/re/HOLOCRON_SUMMARY_SORT.md, 0x11c020 [H]): the UPGRADES slots IDC_HERO<row>_ICON0..7 show the first 8
        // persistent upgrade objects' icons (no owner filter).
        // [M] the type's +0x120 text as each icon's tooltip is not shown (SummaryProductionRow carries icons only).
        const game::UpgradeColumn upgrades = game::upgrade_column(p.upgrade_objects);
        for (const uint32_t t : upgrades.types) pr.heroes.push_back(icon_of(hud_types, static_cast<objects::TypeIndex>(t)));
        uint32_t units = 0;
        auto hero = [&](objects::ObjectHandle h) {
            if (!st.alive(h) || st.owner(h) != player) return;
            ++units;
        };
        for (const objects::ObjectHandle h : p.surface) hero(h);
        const uint32_t land_units = units;
        ui::SummaryFleetRow fr;
        fr.icon = icon;
        fr.name = name;
        uint32_t space_fleets = 0;
        for (const uint32_t fi : p.orbit) {
            const galactic::FleetState& f = g.fleets()[fi];
            if (!f.alive || f.owner != player) continue;
            ++space_fleets;
            for (const objects::ObjectHandle h : f.contents) hero(h);
            if (!f.contents.empty() && fr.fleets.size() < 15) fr.fleets.push_back(icon_of(hud_types, st.type(f.contents.front())));
        }
        pr.pop = number(units);
        pop += units;
        s.production.push_back(std::move(pr));
        s.fleets.push_back(std::move(fr));
        // Economy: base value + the income list by kind.
        // P4 host: the mining column = this planet's entries tagged TEXT_ECONOMY_MINING_FACILITIES (P4_SIM_SYSTEMS §4.3).
        double trade = 0, other = 0, mining = 0;
        for (const galactic::IncomeEntry& e : p.income) {
            (e.kind == galactic::kIncomeTrade ? trade : other) += e.value;
            if (e.kind == galactic::kIncomeAbility && e.tag == mining_tag) mining += e.value;
        }
        const double base = p.base_value;
        ui::SummaryEconomyRow er;
        er.icon = icon;
        er.name = name;
        er.base = number(base);
        er.trade = number(trade);
        er.mining = number(mining);
        er.total = number(base + trade + other);
        // ui4 t07 (HUD_GAPS §10.2): the sort values of the planet's rows, by key. #429 (docs/re/HOLOCRON_SUMMARY_SORT.md,
        // 0x10b0f0 [H]): 7 producing counts each queue whose head type has an icon (0..2); #459: 8 = the planet's persistent
        // upgrade objects (no owner filter). [port] 6 / 9 / 10 = own units / own land units / own fleets (retail's differ;
        // 9 and 10 have no button in FoC).
        std::array<double, ui::kSummarySortKeys> sv{};
        sv[2] = base;
        sv[3] = trade;
        sv[4] = mining;
        sv[5] = base + trade + other;
        sv[6] = static_cast<double>(units);
        sv[7] = (s.production.back().space_icon.empty() ? 0.0 : 1.0) + (s.production.back().ground_icon.empty() ? 0.0 : 1.0);
        sv[8] = static_cast<double>(upgrades.count);
        sv[9] = static_cast<double>(land_units);
        sv[10] = static_cast<double>(space_fleets);
        s.production.back().sort = sv;
        s.fleets.back().sort = sv;
        er.sort = sv;
        s.economy.push_back(std::move(er));
        t_income += base + trade + other;
        t_base += base;
        t_trade += trade;
    }
    s.pop_total = number(pop);
    s.total_income = number(t_income);
    s.total_base = number(t_base);
    s.total_trade = number(t_trade);
    s.total_mining = number(g.mining_income(player));  // P4 host: GalacticSim::mining_income (P4_SIM_SYSTEMS §4.3)
    return s;
}

ui::SummaryInfo Holocron::summary(const render::GalacticPanelSnapshot& snap, const GameData& d, const ui::TextDatabase& text,
                                  std::span<const ui::HudTypeInfo> hud_types, int32_t player) const {
    ui::SummaryInfo s;
    double t_income = 0, t_base = 0, t_trade = 0;
    uint32_t pop = 0;
    for (PlanetIndex i = 0; i < snap.planets.planets.size(); ++i) {
        const auto& p = snap.planets.planets[i];
        if (!p.is_planet || p.owner != player) continue;
        const objects::TypeIndex pt = p.type < d.types.size() ? static_cast<objects::TypeIndex>(p.type) : objects::kNone;
        const std::u32string name = pt != objects::kNone ? type_label(d, text, pt) : u32(p.row_name);
        const std::string icon = icon_of(hud_types, pt);
        ui::SummaryProductionRow pr;
        pr.icon = icon;
        pr.name = name;
        if (i < snap.queues.planets.size()) {
            const auto& pq = snap.queues.planets[i];
            if (!pq.space_queue.empty()) {
                pr.space_icon = icon_of(hud_types, static_cast<objects::TypeIndex>(pq.space_queue.front().type));
                pr.space_text = type_label(d, text, static_cast<objects::TypeIndex>(pq.space_queue.front().type));
            }
            if (!pq.ground_queue.empty()) {
                pr.ground_icon = icon_of(hud_types, static_cast<objects::TypeIndex>(pq.ground_queue.front().type));
                pr.ground_text = type_label(d, text, static_cast<objects::TypeIndex>(pq.ground_queue.front().type));
            }
        }
        for (size_t u = 0; u < p.upgrade_types.size() && u < 8; ++u)
            pr.heroes.push_back(icon_of(hud_types, static_cast<objects::TypeIndex>(p.upgrade_types[u])));
        uint32_t units = 0;
        for (const auto& su : p.surface)
            if (su.owner == player) ++units;
        const uint32_t land_units = units;
        ui::SummaryFleetRow fr;
        fr.icon = icon;
        fr.name = name;
        uint32_t space_fleets = 0;
        for (const auto& fl : snap.fleets.fleets) {
            if (fl.planet != i || fl.moving || fl.owner != player) continue;
            ++space_fleets;
            for (const auto& m : fl.members)
                if (m.owner == player) ++units;
            if (!fl.members.empty() && fr.fleets.size() < 15)
                fr.fleets.push_back(icon_of(hud_types, static_cast<objects::TypeIndex>(fl.members.front().type)));
        }
        pr.pop = number(units);
        pop += units;
        s.production.push_back(std::move(pr));
        s.fleets.push_back(std::move(fr));
        const double base = static_cast<double>(p.income.base_value);
        const double trade = p.income.trade;
        const double mining = p.income.mining;
        const double other = p.income.other;
        ui::SummaryEconomyRow er;
        er.icon = icon;
        er.name = name;
        er.base = number(base);
        er.trade = number(trade);
        er.mining = number(mining);
        er.total = number(base + trade + other);
        std::array<double, ui::kSummarySortKeys> sv{};
        sv[2] = base;
        sv[3] = trade;
        sv[4] = mining;
        sv[5] = base + trade + other;
        sv[6] = static_cast<double>(units);
        sv[7] = (s.production.back().space_icon.empty() ? 0.0 : 1.0) + (s.production.back().ground_icon.empty() ? 0.0 : 1.0);
        sv[8] = static_cast<double>(p.upgrade_types.size());
        sv[9] = static_cast<double>(land_units);
        sv[10] = static_cast<double>(space_fleets);
        s.production.back().sort = sv;
        s.fleets.back().sort = sv;
        er.sort = sv;
        s.economy.push_back(std::move(er));
        t_income += base + trade + other;
        t_base += base;
        t_trade += trade;
    }
    s.pop_total = number(pop);
    s.total_income = number(t_income);
    s.total_base = number(t_base);
    s.total_trade = number(t_trade);
    s.total_mining = number(snap.economy.mining_income);
    return s;
}

// ---- story ------------------------------------------------------------------------------------------------------
namespace {
// A text id through the text system's add-if-missing lookup (0x1fa460, GALACTIC_DIALOGS §2.7): a missing id shows as itself.
std::u32string lookup(const ui::TextDatabase& text, std::string_view id) { return ui::utf16_to_utf32(text.text(id)); }
// The TEXT command's text: looked up, then printed with Story_Var as the argument when it is set (0x1089e0).
std::u32string text_line(const ui::TextDatabase& text, std::string_view id, std::string_view var) {
    std::u32string t = lookup(text, id);
    return var.empty() ? t : story_var_printf(t, u32(var));
}
}  // namespace

// The story dialog script chapter (story_script.hpp, from the loaded scripts) as dialog lines: TEXT looked up (Story_Var
// printf), TEXTCOLOR colours, WAIT times, SFX / DIALOG cues, IMAGE; `extra` (the event's Add_Dialog_Text lines, already
// formatted) as they are at EXTRA_TEXT, nowhere else. False when the script is not loaded or the chapter is missing.
bool story_dialog_chapter(const StoryDialogCache& cache, const ui::TextDatabase& text, std::string_view dialog, int32_t chapter,
                          std::string_view var, const std::vector<std::string>& extra, ui::StoryDialogInfo& out, StoryMovie* movie) {
    StoryScript sc;
    if (!cache.chapter(dialog, chapter, sc)) return false;
    if (!sc.title.empty()) out.title = lookup(text, sc.title);
    auto push = [&out](std::u32string l, const uint8_t* rgba, double at) {
        out.lines.push_back(std::move(l));
        out.line_colors.push_back(ui::Rgba8{rgba[0], rgba[1], rgba[2], rgba[3]});
        out.line_at.push_back(at);
    };
    for (const StoryScriptLine& l : sc.lines) {
        if (l.kind == StoryScriptLine::Kind::Extra) {
            for (const std::string& e : extra) push(u32(e), l.rgba, l.at);
        } else {
            push(l.kind == StoryScriptLine::Kind::Text ? text_line(text, l.text_id, var) : std::u32string(), l.rgba, l.at);
        }
    }
    for (const StoryScriptCue& c : sc.cues)
        out.cues.push_back({c.at, c.kind == StoryScriptCue::Kind::Speech ? ui::StoryDialogCue::Kind::Speech : ui::StoryDialogCue::Kind::Sfx, c.event});
    if (!sc.image.empty()) out.image = sc.image;
    if (movie && !sc.movie.empty()) *movie = {sc.movie, sc.movie_loop};
    return true;
}

void sync_story_script_names(std::span<const std::string> names, const GameData& d, StoryDialogCache& cache) {
    if (!d.files) return;
    for (const std::string& name : names) cache.load(*d.files, name);
}

void sync_story_scripts(const GameSession& s, const GameData& d, StoryDialogCache& cache, StoryScriptLoads& loads) {
#ifdef ALAMO_SIM_HAVE_STORY
    const sim::StorySession* story = s.host().story();
    if (!story || !d.files) return;
    auto drain = [&](const lua::StoryModel& m, size_t& cursor) {
        const std::vector<std::string>& names = m.dialog_loads();
        if (cursor < names.size()) {
            sync_story_script_names(std::span<const std::string>(names).subspan(cursor), d, cache);
            cursor = names.size();
        }
    };
    loads.cursor.resize(story->plot_set_count(), 0);
    for (size_t set = 0; set < story->plot_set_count(); ++set) drain(story->model(set), loads.cursor[set]);
    const lua::StoryModel* tac = story->tactical_model();
    if (tac != loads.tactical) {
        loads.tactical = tac;
        loads.tactical_cursor = 0;
    }
    if (tac) drain(*tac, loads.tactical_cursor);
#else
    (void)s;
    (void)d;
    (void)cache;
    (void)loads;
#endif
}

std::vector<ui::StoryDialogInfo> build_story_dialogs(std::span<const CopiedStoryDialogEntry> entries, const StoryDialogCache& cache,
                                                     const ui::TextDatabase& text, std::vector<StoryMovie>* movies,
                                                     std::vector<StoryDialogMeta>* meta) {
    std::vector<ui::StoryDialogInfo> out;
    out.reserve(entries.size());
    for (const CopiedStoryDialogEntry& e : entries) {
        ui::StoryDialogInfo i;
        i.tag = e.tag;
        StoryMovie movie;
        if (!story_dialog_chapter(cache, text, e.dialog, e.chapter, e.var, e.lines, i, &movie)) {
            // [port] no loaded chapter (the original shows nothing): the Lua lines, else the dialog name.
            for (const std::string& l : e.lines) i.lines.push_back(u32(l));
            if (i.lines.empty()) i.lines.push_back(u32(e.dialog));
        }
        if (!movie.name.empty() && movies) movies->push_back(movie);
        if (i.title.empty() && e.chapter >= 0) i.title = U"Chapter " + number(e.chapter);
        i.accept = true;
        i.close = true;
        if (meta) {
            StoryDialogMeta md;
            md.popup = e.popup;
            md.sfx = e.sfx;
            md.random_plot = ascii_istarts_with(e.plot_name, "random_plot");
            md.dialog = e.dialog;
            md.tag = e.tag;
            md.chapter = e.chapter;
            md.holocron_id = e.holocron_id;
            meta->push_back(std::move(md));
        }
        out.push_back(std::move(i));
    }
    return out;
}

#ifdef ALAMO_SIM_HAVE_STORY
CopiedStoryDialogEntry copy_story_dialog_entry(const lua::StoryHolocron& holo, const lua::StoryDialogEntry& e) {
    const size_t at = holo.index_of(e.holocron_id);
    const lua::StoryHolocronEntry* rec = at < holo.size() ? &holo.entries()[at] : nullptr;
    CopiedStoryDialogEntry cp;
    cp.dialog = e.dialog;
    cp.tag = e.tag;
    cp.plot_name = e.plot_name;
    cp.var = rec ? rec->var : std::string();
    cp.chapter = e.chapter;
    cp.holocron_id = e.holocron_id;
    cp.popup = e.popup;
    cp.sfx = e.sfx;
    if (rec) cp.lines = holo.lines(*rec);
    return cp;
}

std::vector<HolocronRecord> copy_holocron_records(const lua::StoryHolocron& holo) {
    std::vector<HolocronRecord> records;
    records.reserve(holo.size());
    for (const lua::StoryHolocronEntry& e : holo.entries()) {
        HolocronRecord r;
        r.id = e.id;
        r.dialog = e.dialog;
        r.var = e.var;
        r.tag = e.tag;
        r.chapter = e.chapter;
        r.completed = e.completed;
        r.read = e.read;
        r.lines = holo.lines(e);
        records.push_back(std::move(r));
    }
    return records;
}
#endif

std::vector<ui::StoryDialogInfo> new_story_dialogs(const GameSession& s, const StoryDialogCache& cache, const ui::TextDatabase& text, size_t& cursor,
                                                   std::vector<StoryMovie>* movies, std::vector<StoryDialogMeta>* meta) {
#ifdef ALAMO_SIM_HAVE_STORY
    const sim::StorySession* story = s.host().story();
    const lua::StoryHolocron* holo = story ? story->holocron() : nullptr;
    if (!holo) return {};
    // Fire step 6 records of EVERY plot set in firing order (the holocron list is global, GALACTIC_DIALOGS §2.8).
    const std::vector<lua::StoryDialogEntry>& log = holo->log();
    std::vector<CopiedStoryDialogEntry> entries;
    if (cursor < log.size()) entries.reserve(log.size() - cursor);
    for (; cursor < log.size(); ++cursor) entries.push_back(copy_story_dialog_entry(*holo, log[cursor]));
    return build_story_dialogs(entries, cache, text, movies, meta);
#else
    (void)s;
    (void)cache;
    (void)text;
    (void)cursor;
    (void)movies;
    (void)meta;
    return {};
#endif
}

HolocronSummaryView holocron_summary_from_records(const std::vector<HolocronRecord>& records, const StoryDialogCache& cache,
                                                  const ui::TextDatabase& text, bool completed, uint64_t selected_id) {
    HolocronSummaryView v;
    v.info.completed = completed;  // (Abandon: permanently disabled, P4_SIM_SYSTEMS §9.1)
    v.info.has_completed = false;
    if (records.empty()) return v;
    const HolocronSummaryFill f = fill_holocron_summary(cache, records, completed, selected_id);
    v.info.has_completed = f.has_completed;
    for (const HolocronRow& row : f.rows) {
        const HolocronRecord& r = records[row.record];
        // [port] a chapter without TEXT (or a script that did not load) has no label in the original: its tag stands in.
        v.info.goals.push_back(row.text_id.empty() ? u32(r.tag) : lookup(text, row.text_id));
        v.info.goal_colors.push_back(ui::Rgba8{row.rgba[0], row.rgba[1], row.rgba[2], row.rgba[3]});
        v.row_ids.push_back(r.id);
    }
    v.info.selected = f.selected;
    if (f.selected < 0) return v;
    const size_t rec = f.rows[static_cast<size_t>(f.selected)].record;
    v.selected_index = rec;
    if (!f.title_id.empty()) v.info.title = lookup(text, f.title_id);
    for (const HolocronRecapLine& l : f.recap) {
        v.info.recap.push_back(l.kind == StoryScriptLine::Kind::Text    ? text_line(text, l.text, records[rec].var)
                               : l.kind == StoryScriptLine::Kind::Extra ? u32(l.text)
                                                                        : std::u32string());
        v.info.recap_colors.push_back(ui::Rgba8{l.rgba[0], l.rgba[1], l.rgba[2], l.rgba[3]});
    }
    return v;
}

HolocronSummaryView holocron_summary(const GameSession& s, const StoryDialogCache& cache, const ui::TextDatabase& text, bool completed,
                                     uint64_t selected_id) {
#ifdef ALAMO_SIM_HAVE_STORY
    const sim::StorySession* story = s.host().story();
    const lua::StoryHolocron* holo = story ? story->holocron() : nullptr;
    if (!holo) {
        HolocronSummaryView v;
        v.info.completed = completed;
        v.info.has_completed = false;
        return v;
    }
    return holocron_summary_from_records(copy_holocron_records(*holo), cache, text, completed, selected_id);
#else
    (void)s;
    (void)cache;
    (void)text;
    (void)selected_id;
    HolocronSummaryView v;
    v.info.completed = completed;
    v.info.has_completed = false;
    return v;
#endif
}

// ---- campaign end -----------------------------------------------------------------------------------------------
ui::CampaignScoreInfo campaign_score(const GameSession& s, const galactic::GalacticSim& g, const ui::TextDatabase& text, bool victory,
                                     const BattleTally& tally, const ScoringStats& stats) {
    ui::CampaignScoreInfo c;
    c.victory = victory;
    if (stats.ok) {
        c.military = game::score_efficiency_percent(stats.military);  // #470: truncated
        c.conquest = game::score_efficiency_percent(stats.conquest);
        c.kill = game::score_efficiency_percent(stats.kill);
        if (!stats.title_key.empty()) c.rank_title = lookup(text, stats.title_key);
        return c;
    }
    const int32_t me = s.local_player();
    uint32_t fought = 0, won = 0;
    if (const sim::CampaignBattles* b = s.battles())
        for (const galactic::ConflictLogEntry& e : b->conflicts().log()) {
            if (e.attacker != me && e.defender != me) continue;
            ++fought;
            if (e.winner == me) ++won;
        }
    uint32_t planets = 0;
    for (const galactic::PlanetState& p : g.planets()) planets += p.is_planet ? 1u : 0u;
    // [port] without the scoring script's stats: the port's own ratios, truncated as retail's are (#470).
    c.military = fought ? game::score_efficiency_percent(static_cast<double>(won) / fought) : 0;
    c.conquest = planets ? game::score_efficiency_percent(static_cast<double>(g.planets_owned(me)) / planets) : 0;
    const uint32_t all = tally.kills + tally.losses;
    c.kill = all ? game::score_efficiency_percent(static_cast<double>(tally.kills) / all) : 0;
    return c;
}

ui::CampaignScoreInfo campaign_score(const render::GalacticPanelSnapshot& snap, const ui::TextDatabase& text, bool victory,
                                     const BattleTally& tally, const ScoringStats& stats) {
    ui::CampaignScoreInfo c;
    c.victory = victory;
    if (stats.ok) {
        c.military = game::score_efficiency_percent(stats.military);
        c.conquest = game::score_efficiency_percent(stats.conquest);
        c.kill = game::score_efficiency_percent(stats.kill);
        if (!stats.title_key.empty()) c.rank_title = lookup(text, stats.title_key);
        return c;
    }
    const int32_t me = snap.local_player;
    uint32_t fought = 0, won = 0;
    for (const galactic::ConflictLogEntry& e : snap.advisor.conflict_log) {
        if (e.attacker != me && e.defender != me) continue;
        ++fought;
        if (e.winner == me) ++won;
    }
    uint32_t planets = 0, owned = 0;
    for (const auto& p : snap.planets.planets) {
        if (!p.is_planet) continue;
        ++planets;
        if (p.owner == me) ++owned;
    }
    c.military = fought ? game::score_efficiency_percent(static_cast<double>(won) / fought) : 0;
    c.conquest = planets ? game::score_efficiency_percent(static_cast<double>(owned) / planets) : 0;
    const uint32_t all = tally.kills + tally.losses;
    c.kill = all ? game::score_efficiency_percent(static_cast<double>(tally.kills) / all) : 0;
    return c;
}

// ---- P4 host: FoC galactic special panels ----------------------------------------------------------------------------
namespace {
const char* corruption_name(int8_t t) {
    static const char* const kNames[] = {"Intimidation", "Piracy", "Kidnapping", "Racketeering", "Corrupt Militia", "Bribery", "Black Market",
                                         "Bonded Citizens"};
    return t >= 0 && t < 8 ? kNames[t] : "Corruption";
}
std::u32string fraction(const char* label, int32_t have, int32_t need) { return u32(label) + number(have) + U"/" + number(need); }
}  // namespace

std::vector<ui::NeutralizeHeroRow> neutralize_dialog_rows(const GameData& d, const ui::TextDatabase& text,
                                                          std::span<const galactic::NeutralizeCandidate> rows, float credits) {
    std::vector<ui::NeutralizeHeroRow> out;
    for (size_t i = 0; i < rows.size(); ++i) {
        const galactic::NeutralizeCandidate& c = rows[i];
        ui::NeutralizeHeroRow r;
        r.candidate = static_cast<int32_t>(i);
        if (c.type < d.types.size()) {
            const auto type = static_cast<objects::TypeIndex>(c.type);
            r.name = type_label(d, text, type);
            r.icon = data::trim(d.types.get_string(type, "Icon_Name"));
        }
        r.price = static_cast<int32_t>(std::lround(c.price()));
        r.enabled = neutralize_row_enabled(c, credits);
        r.prompt_body = i == 1 && scripted_prompt(d, rows);
        out.push_back(std::move(r));
    }
    return out;
}

std::vector<ui::SliceDialogRow> slice_dialog_rows(const galactic::GalacticSim& g, const GameData& d, const ui::TextDatabase& text,
                                                  int32_t player, PlanetIndex planet, uint32_t hero_id) {
    std::vector<ui::SliceDialogRow> out;
    const float credits = g.credits(player);
    for (const galactic::SliceEntry& e : slice_rows(g, player, planet, hero_id))
        out.push_back({e.type, type_label(d, text, static_cast<objects::TypeIndex>(e.type)), static_cast<int32_t>(std::lround(e.price)),
                       e.chance, e.price <= credits});
    return out;
}

std::vector<ui::SliceDialogRow> slice_dialog_rows(const render::GalacticPanelSnapshot& snap, const GameData& d,
                                                  const ui::TextDatabase& text) {
    std::vector<ui::SliceDialogRow> out;
    const float credits = snap.economy.local_credits;
    for (const galactic::SliceEntry& e : snap.actions.special_dialog.slice)
        out.push_back({e.type, type_label(d, text, static_cast<objects::TypeIndex>(e.type)), static_cast<int32_t>(std::lround(e.price)),
                       e.chance, e.price <= credits});
    return out;
}

CorruptionChoiceArt corruption_art(const GameData& d) {
    // mcx4 t14 (MCX4_T14_RE_ANSWERS "GameConstants.Corruption_Choice_Name family"): per choice the icon, name,
    // benefit text and mission requirement icon from the GameConstants lists.
    const data::GameConstants& gc = d.db.constants();
    const auto gcv = [&gc](std::string_view tag) {
        const auto v = gc.get(tag);
        return v ? *v : std::string_view();
    };
    CorruptionChoiceArt art = CorruptionChoiceArt::from(
        gcv("Corruption_Choice_Icon_Name"),                // ledger: consumes GameConstants.Corruption_Choice_Icon_Name
        gcv("Corruption_Choice_Name"),                     // ledger: consumes GameConstants.Corruption_Choice_Name
        gcv("Corruption_Choice_Benefit"),                  // ledger: consumes GameConstants.Corruption_Choice_Benefit
        gcv("Corruption_Mission_Requirement_Icon_Name"));  // ledger: consumes GameConstants.Corruption_Mission_Requirement_Icon_Name
    const auto words = [&gcv](std::string_view tag) { return CorruptionChoiceArt::from(gcv(tag), {}, {}, {}).icon; };
    art.encyclopedia = words("Corruption_Choice_Encyclopedia");             // ledger: consumes GameConstants.Corruption_Choice_Encyclopedia
    art.planet_name = words("Corruption_Planet_Icon_Encyclopedia_Name");    // ledger: consumes GameConstants.Corruption_Planet_Icon_Encyclopedia_Name
    art.planet_desc = words("Corruption_Planet_Icon_Encyclopedia_Desc");    // ledger: consumes GameConstants.Corruption_Planet_Icon_Encyclopedia_Desc
    // #724 (0x2ed780 [H]): the requirements pop-up's art and layout.
    const auto word = [&gcv](std::string_view tag) { return std::string(ascii_trim(gcv(tag))); };
    art.enc_header = word("Corruption_Encyclopedia_Header");          // ledger: consumes GameConstants.Corruption_Encyclopedia_Header
    art.enc_backdrop = word("Corruption_Encyclopedia_Backdrop");      // ledger: consumes GameConstants.Corruption_Encyclopedia_Backdrop
    art.enc_money = word("Corruption_Encyclopedia_Money_Icon");       // ledger: consumes GameConstants.Corruption_Encyclopedia_Money_Icon
    art.enc_complete = word("Corruption_Encyclopedia_Complete");      // ledger: consumes GameConstants.Corruption_Encyclopedia_Complete
    art.enc_incomplete = word("Corruption_Encyclopedia_Incomplete");  // ledger: consumes GameConstants.Corruption_Encyclopedia_Incomplete
    const auto num = [&gcv](std::string_view tag, float fallback) {
        const std::string s(ascii_trim(gcv(tag)));
        char* end = nullptr;
        const float v = s.empty() ? fallback : std::strtof(s.c_str(), &end);
        return end == s.c_str() ? fallback : v;
    };
    art.enc_left_edge = num("Corruption_Encyclopedia_Left_Edge", 101.0f);  // ledger: consumes GameConstants.Corruption_Encyclopedia_Left_Edge
    art.enc_spacing = num("Corruption_Encyclopedia_Spacing", 50.0f);       // ledger: consumes GameConstants.Corruption_Encyclopedia_Spacing
    return art;
}

SpecialPanelData special_panel(const galactic::GalacticSim& g, const GameData& d, const ui::TextDatabase& text,
                               std::span<const ui::HudTypeInfo> hud_types, int32_t player, uint32_t kind, PlanetIndex planet,
                               uint32_t hero_id) {
    SpecialPanelData out;
    if (planet >= g.planets().size() || player < 0 || static_cast<size_t>(player) >= g.players().size()) return out;
    const objects::ObjectStore& st = g.store();
    const objects::ObjectHandle hero = hero_id ? st.find(static_cast<objects::ObjectId>(hero_id)) : objects::ObjectHandle{};
    const float credits = g.credits(player);
    const galactic::PlanetState& ps = g.planets()[planet];
    out.subtitle = ps.type < d.types.size() ? type_label(d, text, static_cast<objects::TypeIndex>(ps.type))
                                            : u32(planet < g.map().planets.name.size() ? g.map().planets.name[planet] : std::string());
    if (st.alive(hero)) out.hero = type_label(d, text, st.type(hero));
    const galactic::SpecialRules& sp = g.rules().special;
    switch (kind) {
        case galactic::kSpecialBlackMarket:
            out.title = text_or(text, "TEXT_BLACK_MARKET_TITLE");  // #318: 0x1403c6680 [H]
            out.market_tech = text_or(text, "TEXT_TECH");
            out.market_slots = text_or(text, "TEXT_BLACK_MARKET_SLOTS");
            out.market_purchased = text_or(text, "TEXT_BLACK_MARKET_PURCHASED");
            for (const galactic::BlackMarketOffer& o : g.bm_offers(player, planet, hero)) {
                if (o.item >= sp.items.size() || out.market.size() >= 5) continue;
                const galactic::BlackMarketItemDef& it = sp.items[o.item];
                ui::BlackMarketItem m;
                m.item = o.item;
                m.icon = it.icon;
                m.name = it.localized_name.empty() ? u32(it.name) : text_or(text, it.localized_name);
                if (!it.localized_description.empty()) m.description = text_or(text, it.localized_description);
                m.cost = static_cast<int32_t>(std::lround(o.price));
                m.enabled = !o.purchased && o.price <= credits;
                m.purchased = o.purchased;
                // the item faction's Tech_Level_Icon_Name picks the market_tech_level alternate (by prefix).
                m.tech_icon = it.faction < g.rules().factions.size() ? g.rules().factions[it.faction].tech_level_icon : std::string();
                out.market.push_back(std::move(m));
            }
            break;
        case galactic::kSpecialSabotage:
            // #318 (0x1403c82f0 [H]): bm_title is cleared; bm_title01 / bm_text_steal hold these two texts.
            out.sabotage_building = text_or(text, "TEXT_SABOTAGE_BUILDING");
            out.sabotage_description = text_or(text, "TEXT_SABOTAGE_DESCRIPTION");
            for (const galactic::SabotageTarget& t : g.sabotage_targets(player, planet, hero)) {
                ui::SabotageTarget r;
                r.object = static_cast<uint32_t>(st.id(t.structure));
                r.icon = icon_of(hud_types, static_cast<objects::TypeIndex>(t.type));
                r.name = type_label(d, text, static_cast<objects::TypeIndex>(t.type));
                r.cost = t.cost;
                r.enabled = static_cast<float>(t.cost) <= credits;
                // above the base cost: the planet's earlier sabotages scale it (sabotage_cost_with); the tutorial cost is
                // never scaled.
                r.raised = g.sabotage_count(planet) > 0 && !g.players()[static_cast<size_t>(player)].sabotage_tutorial;
                out.sabotage.push_back(std::move(r));
            }
            break;
        case galactic::kSpecialCorruption: {
            // #318 (0x1403c6eb0 [H]): the choice-mode title and each choice's requirement label.
            out.title = text_or(text, "TEXT_CORRUPTION_TITLE");
            out.corruption_requirement = text_or(text, "TEXT_CORRUPTION_REQUIREMENT");
            // mcx4 t14 (MCX4_T14_RE_ANSWERS "GameConstants.Corruption_Choice_Name family"): per choice the icon, name,
            // benefit text and mission requirement icon from the GameConstants lists.
            const CorruptionChoiceArt art = corruption_art(d);
            for (const galactic::CorruptionChoiceDef& c : g.corruption_choices(planet)) {
                if (out.corruption.size() >= 3) break;
                const galactic::CorruptionRequirements r = g.corruption_requirements(player, planet, c);
                ui::CorruptionOption o;
                o.corruption_type = c.type;
                o.title = u32(corruption_name(c.type));
                if (const std::string_view id = CorruptionChoiceArt::at(art.name, c.type); !id.empty() && text.find(id)) o.title = text_or(text, id);
                o.icon = std::string(CorruptionChoiceArt::at(art.icon, c.type));
                if (const std::string_view id = CorruptionChoiceArt::at(art.benefit, c.type); !id.empty() && text.find(id))
                    o.lines.push_back(text_or(text, id));
                if (const std::string_view ic = CorruptionChoiceArt::at(art.requirement_icon, c.type); !ic.empty())
                    o.requirements.emplace_back(ic);
                o.cost = static_cast<int32_t>(std::lround(c.credit_cost));
                // #724 (0x2e0c20 [H]): the button's pop-up, the briefing or the type's encyclopedia text as its body.
                const CorruptionChoiceTip tip = corruption_choice_tip(art, c.type, c.mission_briefing);
                o.tooltip.icon = std::string(tip.icon);
                o.tooltip.header = tip.title_id.empty() ? o.title : text_or(text, tip.title_id);
                if (!tip.body_id.empty()) o.tooltip.description = text_or(text, tip.body_id);
                // [port] the requirement rows below fill corrupt_text01x..03x (retail shows the requirements as icons; the
                // panel keeps 4 lines, corrupt_text04x is TEXT_CORRUPTION_REQUIREMENT).
                if (r.mission_need > 0) o.lines.push_back(fraction("Missions ", r.mission_have, r.mission_need));
                if (r.units_need > 0) o.lines.push_back(fraction("Units ", r.units_have, r.units_need));
                if (r.planets_need > 0) o.lines.push_back(fraction("Planets ", r.planets_have, r.planets_need));
                if (const galactic::CorruptionChoiceDef* m = g.corruption_choice(planet, c.type); m && m->tactical)
                    o.lines.push_back(u32(m->tactical_space ? "Space mission: " : "Land mission: ") + u32(m->tactical_map));
                o.enabled = r.all();
                out.corruption.push_back(std::move(o));
            }
            break;
        }
        case galactic::kSpecialHack: {
            out.title = U"Hack Super Weapon";
            const objects::ObjectHandle w = g.hack_find_super_weapon(planet);
            out.hack_cost = number(g.hack_cost());
            if (st.alive(w)) {
                out.hack_target = static_cast<uint32_t>(st.id(w));
                out.hack_lines.push_back(type_label(d, text, st.type(w)));
            }
            out.hack_enabled = st.alive(w) && g.hack_cost() <= credits;
            break;
        }
        default: break;
    }
    return out;
}

SpecialPanelData special_panel(const render::GalacticPanelSnapshot& snap, const GameData& d, const ui::TextDatabase& text,
                               std::span<const ui::HudTypeInfo> hud_types, uint32_t kind, PlanetIndex planet) {
    SpecialPanelData out;
    const int32_t player = snap.local_player;
    if (planet >= snap.planets.planets.size() || !snap.diplomacy.find_player(player)) return out;
    const float credits = snap.economy.local_credits;
    const auto& ps = snap.planets.planets[planet];
    out.subtitle = ps.type < d.types.size() ? type_label(d, text, static_cast<objects::TypeIndex>(ps.type)) : u32(ps.row_name);
    const auto& sd = snap.actions.special_dialog;
    if (sd.hero_type < d.types.size()) out.hero = type_label(d, text, static_cast<objects::TypeIndex>(sd.hero_type));
    const galactic::SpecialRules& sp = d.rules.special;
    switch (kind) {
        case galactic::kSpecialBlackMarket:
            out.title = text_or(text, "TEXT_BLACK_MARKET_TITLE");
            out.market_tech = text_or(text, "TEXT_TECH");
            out.market_slots = text_or(text, "TEXT_BLACK_MARKET_SLOTS");
            out.market_purchased = text_or(text, "TEXT_BLACK_MARKET_PURCHASED");
            for (const auto& o : sd.black_market) {
                if (o.item >= sp.items.size() || out.market.size() >= 5) continue;
                const galactic::BlackMarketItemDef& it = sp.items[o.item];
                ui::BlackMarketItem m;
                m.item = o.item;
                m.icon = it.icon;
                m.name = it.localized_name.empty() ? u32(it.name) : text_or(text, it.localized_name);
                if (!it.localized_description.empty()) m.description = text_or(text, it.localized_description);
                m.cost = static_cast<int32_t>(std::lround(o.price));
                m.enabled = !o.purchased && o.price <= credits;
                m.purchased = o.purchased;
                m.tech_icon = o.faction < d.rules.factions.size() ? d.rules.factions[o.faction].tech_level_icon : std::string();
                out.market.push_back(std::move(m));
            }
            break;
        case galactic::kSpecialSabotage: {
            out.sabotage_building = text_or(text, "TEXT_SABOTAGE_BUILDING");
            out.sabotage_description = text_or(text, "TEXT_SABOTAGE_DESCRIPTION");
            const auto* pe = snap.diplomacy.find_player(player);
            const bool raised = ps.corruption.sabotage_count > 0 && (!pe || !pe->sabotage_tutorial);
            for (const auto& t : sd.sabotage) {
                ui::SabotageTarget r;
                r.object = t.object;
                r.icon = icon_of(hud_types, static_cast<objects::TypeIndex>(t.type));
                r.name = type_label(d, text, static_cast<objects::TypeIndex>(t.type));
                r.cost = t.cost;
                r.enabled = static_cast<float>(t.cost) <= credits;
                r.raised = raised;
                out.sabotage.push_back(std::move(r));
            }
            break;
        }
        case galactic::kSpecialCorruption: {
            out.title = text_or(text, "TEXT_CORRUPTION_TITLE");
            out.corruption_requirement = text_or(text, "TEXT_CORRUPTION_REQUIREMENT");
            const CorruptionChoiceArt art = corruption_art(d);
            for (const auto& c : ps.corruption.choices) {
                if (out.corruption.size() >= 3) break;
                ui::CorruptionOption o;
                o.corruption_type = c.type;
                o.title = u32(corruption_name(c.type));
                if (const std::string_view id = CorruptionChoiceArt::at(art.name, c.type); !id.empty() && text.find(id)) o.title = text_or(text, id);
                o.icon = std::string(CorruptionChoiceArt::at(art.icon, c.type));
                if (const std::string_view id = CorruptionChoiceArt::at(art.benefit, c.type); !id.empty() && text.find(id))
                    o.lines.push_back(text_or(text, id));
                if (const std::string_view ic = CorruptionChoiceArt::at(art.requirement_icon, c.type); !ic.empty())
                    o.requirements.emplace_back(ic);
                o.cost = static_cast<int32_t>(std::lround(c.credit_cost));
                const CorruptionChoiceTip tip = corruption_choice_tip(art, c.type, c.mission_briefing);
                o.tooltip.icon = std::string(tip.icon);
                o.tooltip.header = tip.title_id.empty() ? o.title : text_or(text, tip.title_id);
                if (!tip.body_id.empty()) o.tooltip.description = text_or(text, tip.body_id);
                if (c.mission_need > 0) o.lines.push_back(fraction("Missions ", c.mission_have, c.mission_need));
                if (c.units_need > 0) o.lines.push_back(fraction("Units ", c.units_have, c.units_need));
                if (c.planets_need > 0) o.lines.push_back(fraction("Planets ", c.planets_have, c.planets_need));
                if (c.tactical)
                    o.lines.push_back(u32(c.tactical_space ? "Space mission: " : "Land mission: ") + u32(c.tactical_map));
                o.enabled = c.all_met;
                out.corruption.push_back(std::move(o));
            }
            break;
        }
        case galactic::kSpecialHack:
            out.title = U"Hack Super Weapon";
            out.hack_cost = number(sd.hack_cost);
            if (sd.hack_target != 0 && sd.hack_target_type < d.types.size()) {
                out.hack_target = sd.hack_target;
                out.hack_lines.push_back(type_label(d, text, static_cast<objects::TypeIndex>(sd.hack_target_type)));
            }
            out.hack_enabled = sd.hack_target != 0 && sd.hack_cost <= credits;
            break;
        default: break;
    }
    return out;
}

}  // namespace alamo::game
