// #888: the galactic victory monitor over a VictoryHost (victory_monitor.hpp). Moved from victory.cpp / strategic.cpp
// (GalacticSim::set_victory_rules, victory_test, victory_tests, victory_hold_release, claim_victory, story_victory):
// same steps, same order.
#include "alamo/galactic/victory_monitor.hpp"

#include <algorithm>
#include <utility>
#include <vector>

#include "alamo/core/ascii.hpp"

namespace alamo::galactic {

namespace {

const VictorySide& no_filter_side() {
    static const VictorySide s;
    return s;
}

}  // namespace

const VictorySide& GalacticVictoryMonitor::side_of(const VictoryRecord& r) const {
    if (r.implicit) return no_filter_side();  // the implicit type 1: no faction filter
    return r.human_side ? s_.rules.human : s_.rules.ai;
}

void GalacticVictoryMonitor::set_rules(VictoryRules rules) {
    s_.rules = std::move(rules);
    s_.records.clear();
    const size_t n = host_.player_count();
    s_.side.assign(n, 0);
    for (size_t i = 0; i < n; ++i) {
        const int32_t p = static_cast<int32_t>(i);
        if (host_.no_victory_faction(p)) continue;  // 0x289a90: no records for an Is_Neutral faction (+0x108)
        const bool human = s_.rules.starting_active_faction.empty()
                               ? host_.human(p)  // [port] hand-built rules without a Starting_Active_Player
                               : ascii_iequals(host_.faction_name(p), s_.rules.starting_active_faction);
        s_.side[i] = human ? 1 : 2;
        const VictorySide& side = human ? s_.rules.human : s_.rules.ai;
        for (VictoryCondition k : side.conditions) {
            if (k == VictoryCondition::Unknown) continue;
            VictoryRecord r;
            r.player = p;
            r.type = k;
            r.human_side = human;
            s_.records.push_back(r);
        }
        if (!human && !side.conditions.empty()) {  // the implicit type 1, only when the AI list is non-empty
            VictoryRecord r;
            r.player = p;
            r.type = VictoryCondition::OpponentControlsNoPlanets;
            r.implicit = true;
            s_.records.push_back(r);
        }
    }
}

bool GalacticVictoryMonitor::ai_player(const VictoryHost& host, const GalacticVictory& state, int32_t player) {
    if (!valid_player(host, player)) return false;
    const uint8_t side = static_cast<size_t>(player) < state.side.size() ? state.side[static_cast<size_t>(player)] : uint8_t{0};
    return host.ai(player) && !host.human(player) && side != 1;
}

bool GalacticVictoryMonitor::registered(const GalacticVictory& state, int32_t player, uint8_t type) {
    if (type == kStoryClaim) return true;  // the VICTORY reward adds its own record
    for (const VictoryRecord& r : state.records)
        if (r.player == player && static_cast<uint8_t>(r.type) == type) return true;
    return false;
}

const VictoryClaim* GalacticVictoryMonitor::declared(const GalacticVictory& state) {
    for (const VictoryClaim& c : state.claims)
        if (registered(state, c.player, c.type)) return &c;
    return nullptr;
}

bool GalacticVictoryMonitor::test(int32_t player, VictoryCondition type) {
    const uint8_t t = static_cast<uint8_t>(type);
    if (!valid_player(player) || !registered(s_, player, t) || type == VictoryCondition::StoryTriggered) return false;
    if (s_.hold > 0) {  // 0x344710 gate: defer {type, player}, no duplicates (0x341f40)
        const std::pair<int32_t, uint8_t> e{player, t};
        if (std::find(s_.deferred.begin(), s_.deferred.end(), e) == s_.deferred.end()) s_.deferred.push_back(e);
        return false;
    }
    if (const VictoryClaim* d = declared(s_)) return d->player == player && d->type == t;
    // [port] a player with two records of the type (an AI list that names type 1 and the implicit one): any passing
    // record declares, with that record's countdown (both 30).
    for (const VictoryRecord& r : s_.records) {
        if (r.player != player || r.type != type) continue;
        if (!host_.condition_met(side_of(r), type, player)) continue;
        claim(player, t, r.countdown);
        return true;
    }
    return false;
}

void GalacticVictoryMonitor::tests(std::initializer_list<VictoryCondition> types) {
    if (s_.records.empty()) return;
    const size_t n = host_.player_count();
    for (size_t i = 0; i < n; ++i)
        for (VictoryCondition k : types)
            if (test(static_cast<int32_t>(i), k)) return;  // first pass wins
}

void GalacticVictoryMonitor::claim(int32_t player, uint8_t type, int32_t countdown) {
    if (!valid_player(player)) return;
    for (const VictoryClaim& c : s_.claims)
        if (c.player == player && c.type == type) return;
    VictoryClaim c;
    c.player = player;
    c.type = type;
    c.frame = host_.frame();
    c.countdown = countdown;
    s_.claims.push_back(c);
}

bool GalacticVictoryMonitor::story(int32_t player, bool short_silent) {
    if (!valid_player(player)) return false;
    s_.hold = 0;  // 0x343f80(..., 0): every level, no replay
    claim(player, kStoryClaim, short_silent ? 30 : 210);
    return true;
}

void GalacticVictoryMonitor::hold_raise() { s_.hold = s_.hold < 0 ? 1 : s_.hold + 1; }

void GalacticVictoryMonitor::hold_release() {
    if (s_.hold <= 0) return;
    if (--s_.hold > 0) return;
    // 0x3440a0 replay 1: the deferred tests, in queue order, against the state now; the first declaration stops.
    const std::vector<std::pair<int32_t, uint8_t>> queue = std::move(s_.deferred);
    s_.deferred.clear();
    for (const auto& e : queue)
        if (test(e.first, static_cast<VictoryCondition>(e.second))) break;
}

}  // namespace alamo::galactic
