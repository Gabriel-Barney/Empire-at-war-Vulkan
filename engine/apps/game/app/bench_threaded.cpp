#include "bench_threaded.hpp"

namespace alamo::game {

uint32_t drain_benchmark_into(ThreadedBenchReplay& replay, BattleView& view,
                              std::vector<BenchReplayRuntime::PendingTick>* pending, bool remaining) {
    return replay.drain([&view](const BattleCaptureOutput& tick) { view.accept_published(tick); }, pending, remaining);
}

uint32_t drain_live_skirmish_into(LiveSessionHost& live, BattleView& bview) {
    uint32_t drained = 0;
    if (SimOwner* owner = live.owner()) {
        while (auto pub = owner->pop_publication()) {
            if (!pub->payload) continue;
            const auto res = std::static_pointer_cast<const BattleCaptureOutput>(pub->payload);
            bview.accept_published(*res);
            if (pub->timing.sequence > 0) ++drained;
        }
    }
    if (auto step_pub = live.take_step_publication()) {
        if (step_pub->payload) {
            const auto res = std::static_pointer_cast<const BattleCaptureOutput>(step_pub->payload);
            bview.accept_published(*res);
            ++drained;
        }
    }
    return drained;
}

uint32_t drain_live_campaign_into(LiveSessionHost& live, GalacticView& gview, BattleView& bview, bool& out_discontinuity) {
    uint32_t drained = 0;
    out_discontinuity = false;
    if (auto update = take_campaign_palette(live)) gview.apply_palette(std::move(*update));
    auto accept = [&](const std::shared_ptr<const SimOwnerPublication>& pub) {
        if (!pub) return;
        if (pub->discontinuity) out_discontinuity = true;
        if (!pub->payload) return;
        if (pub->in_battle) {
            const auto res = std::static_pointer_cast<const BattleCaptureOutput>(pub->payload);
            bview.accept_published(*res);
        } else {
            const auto snap = std::static_pointer_cast<const render::GalacticSnapshot>(pub->payload);
            gview.accept_published(snap, pub->discontinuity);
        }
        if (pub->timing.sequence > 0) ++drained;
    };
    if (SimOwner* owner = live.owner()) {
        while (auto pub = owner->pop_publication()) accept(pub);
    }
    if (auto step_pub = live.take_step_publication()) accept(step_pub);
    return drained;
}

}  // namespace alamo::game
