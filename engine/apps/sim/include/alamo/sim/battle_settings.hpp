// #1515: the battle settings value (BattleConfig::settings, tactical_battle.hpp).
#pragma once
#include <cstdint>

#include "alamo/tactical/services/service_graph.hpp"  // RunMode

namespace alamo::sim {

// [port] #2185, #2217: live play flies retail's planned paths and steers only a battle with this many ships or more, where
// planning no longer fits the tick (docs/DECISIONS.md "Live play and battle saves").
inline constexpr uint32_t kLiveSteeringShips = 100;

// #1515: how a battle runs its tick (SP5, docs/SIMULATION.md "Services chain") and the opt-in simulation modes, set by the
// host where it builds the battle (BattleConfig::settings): alamo_headless from its flags, alamo_game's live-play modes,
// tests per battle. Not saved: a load passes the same settings again.
struct BattleSettings {
    // the services graph's run mode. The run mode and the debug write check never change results when the declarations
    // are right (the checks prove them).
    tactical::services::RunMode mode = tactical::services::RunMode::Parallel;
    // Debug write check (serial; a violation is counted and printed): one tick in this many and each of the first `check`
    // ticks (svc::Checker::due, by the battle's frame). 0 = off, 1 (or true: --svc-check) = every tick. Debug builds
    // (NDEBUG unset), where a violation also asserts, sample by default: a checked tick writes the whole battle once per
    // service, which made every tick's check nearly all of a Debug battle's time.
#ifdef NDEBUG
    uint32_t check = 0;
#else
    uint32_t check = 16;
#endif
    // A per-unit service loop forks through the tick's ParallelFor only with at least this many units (below it the
    // fork costs more than the loop). Wall clock only: results do not depend on it (tests set 1 to force the forks).
    uint32_t parallel_min = 256;
    // SP5 t03 (docs/SIMULATION.md "Counter-based random streams"): bit (1 << StreamId) set = that service draws from
    // counter-based streams (stream_rng(BattleConfig::session_seed, frame, id, entity)) instead of the synced RNG. Unlike
    // the fields above this CHANGES per-seed outcomes (draw order, tier 3): the same for a save and its load (headless
    // --svc-streams). 0 = every service on the synced RNG (retail order; the goldens). A default is switched only after
    // the Q4 harness A/B (DECISIONS "Parallel sim redesign").
    uint32_t streams = 0;
    bool space_steering = false;  // MovementConfig::space_steering (--space-steering): 2D navgrid + ORCA/RVO
    uint32_t space_steering_ships = 0;  // MovementConfig::space_steering_ships
    bool parallel_combat = false; // CombatConfig::parallel_units (--parallel-combat): parallel weapons + per-unit RNG
    friend bool operator==(const BattleSettings&, const BattleSettings&) = default;
};

}  // namespace alamo::sim
