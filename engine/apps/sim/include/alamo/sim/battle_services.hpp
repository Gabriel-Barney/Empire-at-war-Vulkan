#pragma once

#include <cstdint>
#include <memory>

#include "alamo/core/parallel.hpp"
#include "alamo/core/sim_rng.hpp"
#include "alamo/sim/battle_settings.hpp"
#include "alamo/tactical/services/service_graph.hpp"

namespace alamo::sim {

class TacticalBattle;
class TacticalMode;

struct BattleServices {
    struct TickContext {
        TacticalMode* mode = nullptr;
        SimRng* rng = nullptr;
        const ParallelFor* pf = nullptr;
        double sim_time = 0.0;
        uint64_t global_frame = 0;
    };
    TickContext tick{};
    std::unique_ptr<tactical::services::ServiceGraph> graph;
    const TacticalBattle* owner = nullptr;  // the graph's lambdas capture this; rebuilt if the object moved
    tactical::services::RunMode mode;
    uint32_t parallel_min;
    uint32_t streams;  // services on counter-based streams (bit per StreamId)
    std::unique_ptr<tactical::services::Checker> checker;

    explicit BattleServices(const BattleSettings& settings)
        : mode(settings.mode), parallel_min(settings.parallel_min), streams(settings.streams) {}

    bool uses_stream(uint32_t stream) const { return (streams & (1u << stream)) != 0; }
    bool needs_graph(const TacticalBattle* battle) const { return !graph || owner != battle; }
    uint64_t violations() const { return checker ? checker->violations : 0; }
};

}  // namespace alamo::sim
