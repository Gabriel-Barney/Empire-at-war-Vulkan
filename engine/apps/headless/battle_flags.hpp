// #1515: the battle settings of one alamo_headless run, from its flags, given to every battle the run builds
// (BattleConfig::settings) and to every tactical AI setup (TacticalAiSetup's AI lane and amortization). Not saved,
// except the AI lane (save_run.cpp record_ai_lane): a load passes the same flags again.
#pragma once
#include <cstdint>
#include <optional>

#ifdef ALAMO_SIM_HAVE_BATTLES
#include "alamo/sim/battle_settings.hpp"
#endif

struct BattleFlags {
#ifdef ALAMO_SIM_HAVE_BATTLES
    // --svc-mode, --svc-check, --svc-parallel-min, --svc-streams, --space-steering, --space-steering-ships, --parallel-combat
    alamo::sim::BattleSettings battle;
#endif
    bool ai_lane = false;          // --ai-lane
    std::optional<uint32_t> k_ai;  // --ai-lane-k K (unset: TacticalAiSetup's default)
    bool amortize_ai = false;      // --ai-amortize

    // the AI fields into a TacticalAiSetup (a template, so this header needs no tactical AI)
    template <class Setup>
    void apply_ai(Setup& s) const {
        s.ai_lane = ai_lane;
        if (k_ai) s.k_ai = *k_ai;
        s.amortize_ai = amortize_ai;
    }
};
