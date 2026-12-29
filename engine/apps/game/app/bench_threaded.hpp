// Main-thread consumers of dedicated host publications.
#pragma once

#include "dedicated_session.hpp"
#include "game_render.hpp"

namespace alamo::game {

uint32_t drain_benchmark_into(ThreadedBenchReplay& replay, BattleView& view,
                              std::vector<BenchReplayRuntime::PendingTick>* pending = nullptr, bool remaining = false);
uint32_t drain_live_skirmish_into(LiveSessionHost& live, BattleView& bview);
uint32_t drain_live_campaign_into(LiveSessionHost& live, GalacticView& gview, BattleView& bview, bool& out_discontinuity);

}  // namespace alamo::game
