// #888 (#829 step 2, architecture roadmap #794 ARCH5): the galactic victory monitor behind its part (galactic_parts.hpp
// GalacticVictory). The records, the event-driven claims, the story hold and its deferred tests, over a small read host.
//
//   VictoryHost             what the monitor reads of the galaxy: the player list (faction, human, AI), the mode frame,
//                           and the condition test of one (side, condition, player) (victory.hpp victory_condition_met
//                           for the live sim).
//   GalacticVictoryMonitor  the monitor over one (host, state): setup 0x289a90 (records), the test wrapper 0x28f570, the
//                           declaration, the claims 0x343b90, the hold (+0x5c) and the replay 0x3440a0.
//
// GalacticSim is the live host (victory.cpp; its victory_* members forward here); tests use a fake one
// (engine/galactic/tests/test_victory_monitor.cpp). The order of every state write and condition test is the one of the
// GalacticSim members it replaces (set_victory_rules, victory_ai_player, victory_declared, victory_test, victory_tests,
// victory_hold_raise, victory_hold_release, claim_victory, story_victory). The state is saved and hashed by GalacticSim
// as before.
#pragma once
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string_view>

#include "alamo/galactic/galactic_parts.hpp"
#include "alamo/galactic/victory_rules.hpp"

namespace alamo::galactic {

class VictoryHost {
public:
    virtual ~VictoryHost() = default;
    virtual size_t player_count() const = 0;
    // No records for this player: it has no faction, or an Is_Neutral one (0x289a90 +0x108).
    virtual bool no_victory_faction(int32_t player) const = 0;
    virtual std::string_view faction_name(int32_t player) const = 0;
    virtual bool human(int32_t player) const = 0;  // Is_Human
    virtual bool ai(int32_t player) const = 0;     // has an AI system
    virtual int32_t frame() const = 0;             // the galactic mode frame
    // The condition test of `player` against `side` (victory.hpp victory_condition_met).
    virtual bool condition_met(const VictorySide& side, VictoryCondition k, int32_t player) const = 0;
};

class GalacticVictoryMonitor {
public:
    static constexpr uint8_t kStoryClaim = 0x10;  // SUB_TACTICAL_STORY_MODE_TRIGGERED_VICTORY (GalacticSim::kVictoryStoryClaim)

    GalacticVictoryMonitor(const VictoryHost& host, GalacticVictory& state) : host_(host), s_(state) {}

    // Records (setup 0x289a90, per player): none for a player without a victory faction; the Human_ list for the
    // starting_active_faction's player(s) (without one: the Is_Human players); every other player the AI_ list plus one
    // implicit Opponent_Controls_No_Planets when that list is non-empty.
    void set_rules(VictoryRules rules);
    // The read-only queries take the state as const (the sim's const members call them without a monitor).
    // [port] (headless AI-vs-AI): AI-controlled, not human and not on the Human_ side.
    static bool ai_player(const VictoryHost& host, const GalacticVictory& state, int32_t player);
    // {type, player} has a record, or is the story claim.
    static bool registered(const GalacticVictory& state, int32_t player, uint8_t type);
    // The first claim whose {type, player} is registered, else null.
    static const VictoryClaim* declared(const GalacticVictory& state);
    // Test wrapper 0x28f570 (GalacticSim::victory_test).
    bool test(int32_t player, VictoryCondition type);
    // Every player in player order, `types` in order per player; the first pass stops the walk.
    void tests(std::initializer_list<VictoryCondition> types);
    // 0x343b90: one claim per {player, type}, stamped with the host frame. Ignored for an invalid player.
    void claim(int32_t player, uint8_t type, int32_t countdown);
    // The story VICTORY reward: release every level (no replay), then claim kStoryClaim, countdown 7 s (1 s when
    // short_silent). False for an invalid player (nothing changes).
    bool story(int32_t player, bool short_silent);
    void hold_raise();
    // Release one level; at 0 the deferred tests are replayed in queue order and the first declaration stops the replay.
    void hold_release();

private:
    static bool valid_player(const VictoryHost& host, int32_t p) { return p >= 0 && static_cast<size_t>(p) < host.player_count(); }
    bool valid_player(int32_t p) const { return valid_player(host_, p); }
    const VictorySide& side_of(const VictoryRecord& r) const;

    const VictoryHost& host_;
    GalacticVictory& s_;
};

}  // namespace alamo::galactic
