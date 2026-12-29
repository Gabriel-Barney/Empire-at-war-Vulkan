#include "bench_threaded.hpp"
#include "alamo/render/galactic/galactic_view_options.hpp"

#include <cmath>
#include <cstdio>
#include <sstream>

#include "alamo/core/bytes.hpp"
#include "alamo/sim/battle_ai.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/sim/sim_host.hpp"
#include "alamo/lua/presentation.hpp"
#include "alamo/lua/story_model.hpp"
#include "alamo/sim/story_session.hpp"

namespace alamo::game {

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
    if (auto st = std::static_pointer_cast<SharedCampaignCapture>(live.host_context())) {
        std::optional<GalacticView::PaletteUpdate> u;
        {
            std::lock_guard<std::mutex> lk(st->palette_mu);
            u.swap(st->palette_update);
        }
        if (u) gview.apply_palette(std::move(*u));
    }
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
