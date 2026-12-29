// The match rules of the story event types (include/alamo/lua/story_events.hpp, which gives each type's parameters). Behaviour:
// legacy docs/re/STORY.md §5 and the documents named there; port choices are marked [port], the documents' own uncertainty
// marks [M]/[L] kept. Lua's Set_Event_Parameter stores objects and types as their type name, so those parameters read like XML text.
// [port] every evaluation fires at most once (the original calls Fire inside its loops, so a list that matches twice fires
// twice; no shipped event has such a list).
#include "alamo/lua/story_events.hpp"

#include <algorithm>
#include <cstdlib>

#include "alamo/lua/story_model.hpp"
#include "story_text.hpp"

namespace alamo::lua {

namespace {

constexpr int32_t kFilterNone = 0, kFilterFriendlyOnly = 1;  // enum_value's FILTER_* numbers

bool list_has(const std::vector<std::string>& list, std::string_view name) {
    for (const std::string& s : list)
        if (ascii_iequals(s, name)) return true;
    return false;
}
// The list parameter `text` names `name` (case ignored).
bool lists(std::string_view text, std::string_view name) {
    return any_entry(text, [name](std::string_view entry) { return ascii_iequals(entry, name); });
}
bool list_empty(std::string_view text) {
    return !any_entry(text, [](std::string_view) { return true; });
}
// The list parameter `text` is empty or names `name`.
bool empty_or_lists(std::string_view text, std::string_view name) { return list_empty(text) || lists(text, name); }

bool is_first_param(const StoryMatch& m, std::string_view value) {
    for (size_t i = 0; i < m.params.size(); ++i)
        if (!m.params[i].empty() && (i > 0 || !same_value(m.param(0), value))) return false;
    return true;
}

// A list parameter as written: the story keyword values compare exactly.
std::vector<std::string> raw_list(std::string_view s) {
    std::vector<std::string> out;
    any_entry(s, [&](std::string_view entry) {
        out.emplace_back(entry);
        return false;
    });
    return out;
}

// Shared name -> int enum table (0x45c3f0; unknown -> 0). Numbers are accepted as themselves [port].
int32_t enum_value(std::string_view s) {
    static constexpr std::pair<std::string_view, int32_t> kNames[] = {
        // FILTER_NONE ... FILTER_FRIENDLY_AND_ENEMY = 0..6 (name order [M]: as listed in Story XML docs)
        {"FILTER_NONE", 0}, {"FILTER_FRIENDLY_ONLY", 1}, {"FILTER_NEUTRAL_ONLY", 2}, {"FILTER_ENEMY_ONLY", 3},
        {"FILTER_FRIENDLY_AND_NEUTRAL", 4}, {"FILTER_ENEMY_AND_NEUTRAL", 5}, {"FILTER_FRIENDLY_AND_ENEMY", 6},
        {"GREATER_THAN", 1}, {"LESS_THAN", 2}, {"EQUAL_TO", 3}, {"NOT_EQUAL_TO", 4},
        {"GREATER_THAN_EQUAL_TO", 5}, {"LESS_THAN_EQUAL_TO", 6}};
    s = ascii_trim(s);
    for (const auto& [n, v] : kNames)
        if (ascii_iequals(n, s)) return v;
    return parse_int(s, 0);
}

// Comparison switch: 1 >, 2 <, 3 ==, 5 >=, 6 <=; 4 (NOT_EQUAL_TO) and anything else: no case.
bool compare(double a, int32_t op, double b) {
    switch (op) {
        case 1: return a > b;
        case 2: return a < b;
        case 3: return a == b;
        case 5: return a >= b;
        case 6: return a <= b;
        default: return false;
    }
}

// Corruption type keyword (the CRC-keyed story keyword map 0x140b30728, legacy docs/re/SCRIPT_GAPS.md §4.7; exact, not upper-cased):
// CORRUPTION_NONE -1, INTIMIDATION 0 .. BONDED_CITIZENS 7, CORRUPTION_ANY 8; unknown -> 0. Empty -> the ctor default 8.
int32_t corruption_keyword(std::string_view s) {
    static constexpr std::string_view kNames[] = {"INTIMIDATION",    "PIRACY",  "KIDNAPPING",   "RACKETEERING",
                                                  "CORRUPT_MILITIA", "BRIBERY", "BLACK_MARKET", "BONDED_CITIZENS"};
    if (s.empty() || s == "CORRUPTION_ANY") return 8;
    if (s == "CORRUPTION_NONE") return -1;
    for (int32_t i = 0; i < 8; ++i)
        if (s == kNames[i]) return i;
    return 0;
}

// the story keyword map (0x140b30728; 0x45c3f0, and inline in the WIN/LOSE_BATTLES parse 0x466f40) for the
// battle words, exact names (the map is keyed by the CRC of the text as written): location GROUND 0, SPACE 1, EITHER 2;
// composition FRIENDLY_CONTAINS 1, FRIENDLY_ONLY_CONTAINS 2, ENEMY_CONTAINS 3, ENEMY_ONLY_CONTAINS 4; CLASS_FIGHTER 0 ..
// CLASS_SUPER 6 (legacy docs/re/STORY.md §5). Any other word goes through enum_value (the map's other names; numbers as themselves
// [port]); unknown -> 0.
int32_t battle_keyword(std::string_view s) {
    static constexpr std::pair<std::string_view, int32_t> kNames[] = {
        {"GROUND", 0}, {"SPACE", 1}, {"EITHER", 2},
        {"FRIENDLY_CONTAINS", 1}, {"FRIENDLY_ONLY_CONTAINS", 2}, {"ENEMY_CONTAINS", 3}, {"ENEMY_ONLY_CONTAINS", 4},
        {"CLASS_FIGHTER", 0}, {"CLASS_BOMBER", 1}, {"CLASS_TRANSPORT", 2}, {"CLASS_CORVETTE", 3},
        {"CLASS_FRIGATE", 4}, {"CLASS_CAPITAL", 5}, {"CLASS_SUPER", 6}};
    s = ascii_trim(s);
    for (const auto& [n, v] : kNames)
        if (s == n) return v;
    return enum_value(s);
}

// Param3 of WIN/LOSE_BATTLES against a space battle's ships (mcx6 Q14): the first value is the test (keyword), the rest
// Ship_Class values. FRIENDLY_* reads the local list when the plot's player is the local player, else the other list
// (ENEMY_* the opposite); CONTAINS = every listed class is in the side's list (an empty side fails), ONLY_CONTAINS = every
// entry of the side's list is listed (an empty side passes; a -1 entry never is). A test value outside 1..4 tests nothing.
bool composition_holds(const std::vector<std::string>& p3, int32_t op, const StoryBattleResult& e, int32_t plot_player) {
    if (op < 1 || op > 4) return true;
    const bool friendly_test = op <= 2;
    const bool plot_is_local = plot_player == e.local_player;
    const std::vector<int32_t>& side = friendly_test == plot_is_local ? e.local_classes : e.other_classes;
    std::vector<int32_t> classes;
    for (size_t i = 1; i < p3.size(); ++i) classes.push_back(battle_keyword(p3[i]));
    const auto all_in = [](const std::vector<int32_t>& a, const std::vector<int32_t>& b) {
        return std::all_of(a.begin(), a.end(), [&](int32_t c) { return std::find(b.begin(), b.end(), c) != b.end(); });
    };
    return op == 1 || op == 3 ? all_in(classes, side) : all_in(side, classes);
}

}  // namespace

std::string_view StoryMatch::param(size_t i) const { return text_at(params, i); }

// FILTER semantics (0x455ce0; legacy docs/re/SCRIPT_GAPS.md §4.5): the comparison is by FACTION - the plot player's faction vs the
// object owner's; without a faction for either, by player.
bool StoryMatch::filter_accepts(size_t i, int32_t absent, int32_t owner, bool neutral) const {
    const std::string_view text = param(i);
    const int32_t filter = text.empty() ? absent : enum_value(text);
    bool friendly = false;
    if (owner >= 0 && player >= 0) {
        const int32_t a = faction_of ? faction_of(owner) : -1, b = faction_of ? faction_of(player) : -1;
        friendly = a >= 0 && b >= 0 ? a == b : owner == player;
    }
    switch (filter) {
        case 1: return friendly;
        case 2: return neutral;
        case 3: return !friendly && !neutral;
        case 4: return friendly || neutral;
        case 5: return !friendly;
        case 6: return !neutral;
        default: return true;
    }
}

bool name_listed(const StoryMatch& m, const StoryName& e) { return empty_or_lists(m.param(0), e.name); }

bool name_is_first_param(const StoryMatch& m, const StoryName& e) { return is_first_param(m, e.name); }
bool ui_name_is_first_param(const StoryMatch& m, const StoryName& e) {
    if (e.name.empty()) return std::ranges::all_of(m.params, [](const auto& p) { return p.empty(); });
    return is_first_param(m, e.name);
}

bool winner_matches(const StoryMatch& m, const StoryName& e) { return !m.param(0).empty() && ascii_iequals(m.param(0), e.name); }

bool object_counted(const StoryMatch& m, const StoryObject& e) {
    const std::vector<std::string> names = name_list(m.param(0));
    size_t idx = names.size();
    for (size_t i = 0; i < names.size(); ++i)
        if (ascii_iequals(names[i], e.name)) idx = i;
    if (idx == names.size()) return false;
    if (!e.has_object) return true;
    if (!m.filter_accepts(2, kFilterFriendlyOnly, e.owner, e.owner_neutral)) return false;
    std::vector<int32_t>& countdowns = m.state.countdowns;
    if (countdowns.size() != names.size()) {
        const std::vector<std::string> counts = name_list(m.param(1));
        countdowns.assign(names.size(), 1);
        for (size_t i = 0; i < counts.size() && i < names.size(); ++i) countdowns[i] = parse_int(counts[i], 1);
    }
    return --countdowns[idx] <= 0;
}

bool planets_counted(const StoryMatch& m, const StoryPlanet&) { return ++m.state.count >= parse_int(m.param(0), 1); }

bool planet_is_first_param(const StoryMatch& m, const StoryPlanet& e) { return is_first_param(m, e.planet); }

// P5 / P6 / P7 are atoi(value) != 0 ("True" reads 0): P5 only when it has exactly one value, P6 / P7 from the first value.
bool fleet_matches(const StoryMatch& m, const StoryFleet& e) {
    if (e.planet.empty()) return false;
    const std::vector<std::string> p5 = raw_list(m.param(4)), p6 = raw_list(m.param(5)), p7 = raw_list(m.param(6));
    const bool hidden_ok = p5.size() == 1 && parse_int(p5[0], 0) != 0;
    const bool exact = !p6.empty() && parse_int(p6[0], 0) != 0;
    const bool raid_only = !p7.empty() && parse_int(p7[0], 0) != 0;
    const bool visible = hidden_ok || e.no_fleet || !e.hidden;
    if (list_empty(m.param(0))) return visible;  // "any planet": P2, P3, P4, P6 and P7 are not tested
    if (!lists(m.param(0), e.planet)) return false;
    if (!e.no_fleet) {
        if (!m.filter_accepts(1, kFilterNone, e.owner, e.owner_neutral)) return false;
        const std::vector<std::string> all = name_list(m.param(2));
        if (raid_only) {
            if (!e.raid) return false;
        } else if (all.empty()) {
            if (!visible) return false;
        } else {
            for (const std::string& u : all)
                if (!list_has(e.units, u)) return false;  // hidden fleets pass
            if (exact && static_cast<size_t>(std::max(e.direct, 0)) != all.size()) return false;
        }
    }
    return list_empty(m.param(3)) || any_entry(m.param(3), [&](std::string_view u) { return list_has(e.orbit_units, u); });
}

bool move_matches(const StoryMatch& m, const StoryMove& e) {
    const bool unit = list_empty(m.param(0)) || any_entry(m.param(0), [&](std::string_view u) { return list_has(e.units, u); });
    return unit && empty_or_lists(m.param(1), e.planet);
}

bool base_level_reached(const StoryMatch& m, const StoryBaseLevel& e) {
    if (!lists(m.param(0), e.planet)) return false;
    if (ascii_iequals(m.param(2), "GROUND") && e.starbase) return false;
    if (ascii_iequals(m.param(2), "SPACE") && !e.starbase) return false;
    return static_cast<uint32_t>(parse_int(m.param(1), 0)) <= static_cast<uint32_t>(e.base_level);
}

bool death_counted(const StoryMatch& m, const StoryDeath& e) {
    const std::vector<std::string> names = name_list(m.param(0));
    const auto name = std::find_if(names.begin(), names.end(), [&](const std::string& n) { return ascii_iequals(n, e.name); });
    if (name == names.end()) return false;
    std::vector<int32_t>& countdowns = m.state.countdowns;
    if (countdowns.empty()) {  // the counters grow to P3's length
        const std::vector<std::string> counts = name_list(m.param(2));
        countdowns.assign(std::max(names.size(), counts.size()), 1);
        for (size_t k = 0; k < counts.size(); ++k) countdowns[k] = parse_int(counts[k], 0);
    }
    const std::vector<std::string> planets = name_list(m.param(1));
    if (planets.empty()) return --countdowns[static_cast<size_t>(name - names.begin())] <= 0;
    if (!e.at_planet || !m.filter_accepts(3, kFilterNone, e.planet_owner, e.planet_owner_neutral)) return false;
    for (size_t j = 0; j < planets.size(); ++j) {
        if (!ascii_iequals(planets[j], e.planet)) continue;
        return j < countdowns.size() && --countdowns[j] <= 0;  // past the counters: undefined in the original
    }
    return false;
}

bool battles_counted(const StoryMatch& m, const StoryBattleResult& e) {
    const int32_t where = e.location == 1 ? 0 : e.location == 2 ? 1 : -1;
    const std::vector<std::string> p3 = raw_list(m.param(2));
    const int32_t op = p3.size() >= 2 ? battle_keyword(p3[0]) : 0;
    if (where == 1 && op != 0 && (e.planet.empty() || !composition_holds(p3, op, e, m.player))) return false;
    const int32_t want = m.param(1).empty() ? 2 : battle_keyword(m.param(1));
    if (want != where && want != 2) return false;
    return ++m.state.count >= parse_int(m.param(0), 1) && empty_or_lists(m.param(3), e.planet);
}

bool battle_begins(const StoryMatch& m, const StoryPlanet& e) { return e.planet.empty() || empty_or_lists(m.param(1), e.planet); }

bool battle_map_matches(const StoryMatch& m, const StoryBattleMap& e) {
    const std::string_view k = m.param(2);
    const int32_t kind = ascii_iequals(k, "SPACE") ? 1 : ascii_iequals(k, "EITHER") ? 2 : (ascii_iequals(k, "GROUND") || ascii_iequals(k, "LAND")) ? 0 : parse_int(k, 0);
    if (kind != (e.space ? 1 : 0) || !lists(m.param(0), e.planet)) return false;
    const std::vector<std::string> heroes = name_list(m.param(1));
    if (heroes.empty()) return true;
    for (size_t i = 0; i < heroes.size(); ++i)
        if (e.hero_at_planet && e.hero_at_planet(heroes[i], i)) return true;
    return false;
}

bool corruption_matches(const StoryMatch& m, const StoryCorruption& e) {
    const int32_t want = corruption_keyword(m.param(1));
    return (e.type == want || (want == 8 && e.type != -1)) && lists(m.param(0), e.planet);
}

bool tech_level_reached(const StoryMatch& m, const StoryTechLevel& e) {
    const int32_t want = parse_int(m.param(0), 0);
    if (want != -1) return e.level >= want;
    if (m.state.seen_level < 0) {
        m.state.seen_level = e.level;  // first observation [M]
        return false;
    }
    return e.level != m.state.seen_level;
}

bool credits_compare(const StoryMatch& m, const StoryCredits& e) {
    const int32_t op = enum_value(m.param(1));
    return compare(e.credits, op == 0 ? 1 : op, parse_float(m.param(0), 0.0));
}

}  // namespace alamo::lua
