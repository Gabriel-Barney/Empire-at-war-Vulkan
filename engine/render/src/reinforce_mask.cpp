// #1917 (07a): owner-captured space reinforcement prevention inputs and main-thread cached overlay mask.
#include "alamo/render/reinforce_mask.hpp"

#include <cstring>
#include <utility>

#ifdef ALAMO_SIM_HAVE_BATTLES
#include "alamo/sim/battle_read_view.hpp"
#endif

namespace alamo::render {

namespace {

bool float_bits_equal(float a, float b) {
    uint32_t ua = 0, ub = 0;
    std::memcpy(&ua, &a, sizeof(ua));
    std::memcpy(&ub, &b, sizeof(ub));
    return ua == ub;
}

bool circles_bits_equal(const std::vector<ReinforceCircle>& a, const std::vector<ReinforceCircle>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (!float_bits_equal(a[i].x, b[i].x) || !float_bits_equal(a[i].y, b[i].y) ||
            !float_bits_equal(a[i].radius, b[i].radius) || !float_bits_equal(a[i].radius_sq, b[i].radius_sq)) {
            return false;
        }
    }
    return true;
}

uint64_t fnv1a_mix(uint64_t h, uint64_t v) {
    h ^= v;
    h *= 1099511628211ull;
    return h;
}

}  // namespace

uint64_t reinforce_circles_digest(std::span<const ReinforceCircle> circles) {
    uint64_t h = 14695981039346656037ull;
    h = fnv1a_mix(h, static_cast<uint64_t>(circles.size()));
    for (const ReinforceCircle& c : circles) {
        uint32_t bx = 0, by = 0, br = 0, br2 = 0;
        std::memcpy(&bx, &c.x, sizeof(bx));
        std::memcpy(&by, &c.y, sizeof(by));
        std::memcpy(&br, &c.radius, sizeof(br));
        std::memcpy(&br2, &c.radius_sq, sizeof(br2));
        h = fnv1a_mix(h, (static_cast<uint64_t>(bx) << 32) | by);
        h = fnv1a_mix(h, (static_cast<uint64_t>(br) << 32) | br2);
    }
    return h;
}

size_t reinforce_overlay_bytes(const PublishedReinforceOverlay& o) {
    return sizeof(PublishedReinforceOverlay) + o.circles.size() * sizeof(ReinforceCircle);
}

std::shared_ptr<const PublishedReinforceOverlay> capture_reinforce_overlay(const sim::BattleReadView& battle,
                                                                           int32_t local_player) {
    auto out = std::make_shared<PublishedReinforceOverlay>();
    out->local_player = local_player;
#ifdef ALAMO_SIM_HAVE_BATTLES
    tactical::fog::ReinforceOverlaySource src;
    if (battle.fog_reinforce_source(local_player, src) && src.valid && src.width > 0 && src.height > 0) {
        out->valid = true;
        out->local_player = src.player;
        out->width = static_cast<uint32_t>(src.width);
        out->height = static_cast<uint32_t>(src.height);
        out->min_x = src.box.x0;
        out->min_y = src.box.y0;
        out->max_x = src.box.x1;
        out->max_y = src.box.y1;
        out->cell_w = src.cell_w;
        out->cell_h = src.cell_h;
        out->circles = std::move(src.circles);
        out->circles_digest = reinforce_circles_digest(out->circles);
    }
#else
    (void)battle;
#endif
    return out;
}

std::shared_ptr<const PublishedReinforceOverlay> capture_reinforce_overlay(
    const tactical::fog::FogOfWar& fog, int32_t local_player,
    std::span<const tactical::fog::PreventionCircle> circles) {
    auto out = std::make_shared<PublishedReinforceOverlay>();
    out->local_player = local_player;
    const tactical::fog::FogGrid* g = fog.started() ? fog.grid(local_player) : nullptr;
    if (!g) return out;
    out->valid = true;
    out->width = static_cast<uint32_t>(g->width());
    out->height = static_cast<uint32_t>(g->height());
    out->min_x = g->box().x0;
    out->min_y = g->box().y0;
    out->max_x = g->box().x1;
    out->max_y = g->box().y1;
    out->cell_w = g->cell_w();
    out->cell_h = g->cell_h();
    fog.filter_reinforce_circles(local_player, circles, out->circles);
    out->circles_digest = reinforce_circles_digest(out->circles);
    return out;
}

bool ReinforceMaskCache::Key::matches(uint64_t gen, uint64_t mode, const PublishedReinforceOverlay& o) const {
    return generation == gen && mode_instance == mode && local_player == o.local_player && width == o.width &&
           height == o.height && float_bits_equal(min_x, o.min_x) && float_bits_equal(min_y, o.min_y) &&
           float_bits_equal(max_x, o.max_x) && float_bits_equal(max_y, o.max_y) &&
           float_bits_equal(cell_w, o.cell_w) && float_bits_equal(cell_h, o.cell_h) &&
           circles_digest == o.circles_digest && circles_bits_equal(circles, o.circles);
}

void ReinforceMaskCache::Key::assign(uint64_t gen, uint64_t mode, const PublishedReinforceOverlay& o) {
    generation = gen;
    mode_instance = mode;
    local_player = o.local_player;
    width = o.width;
    height = o.height;
    min_x = o.min_x;
    min_y = o.min_y;
    max_x = o.max_x;
    max_y = o.max_y;
    cell_w = o.cell_w;
    cell_h = o.cell_h;
    circles_digest = o.circles_digest;
    circles = o.circles;
}

bool ReinforceMaskCache::update(uint64_t generation, uint64_t mode_instance, const PublishedReinforceOverlay* overlay,
                                bool visible) {
    if (!visible) {
        ++stats_.hidden_skips;
        return false;
    }
    ++stats_.queries;
    if (!overlay || !overlay->valid) {
        ++stats_.unavailable;
        if (has_mask_ || has_key_) {
            has_mask_ = false;
            has_key_ = false;
            fog_input_.reinforce.clear();
            ++revision_;
        }
        return false;
    }
    if (has_key_ && has_mask_ && key_.matches(generation, mode_instance, *overlay)) {
        ++stats_.hits;
        return true;
    }
    const tactical::fog::FogBox box{overlay->min_x, overlay->min_y, overlay->max_x, overlay->max_y};
    if (!tactical::fog::build_reinforce_overlay_mask(static_cast<int32_t>(overlay->width),
                                                     static_cast<int32_t>(overlay->height), box, overlay->cell_w,
                                                     overlay->cell_h, overlay->circles, fog_input_.reinforce)) {
        ++stats_.unavailable;
        has_mask_ = false;
        has_key_ = false;
        ++revision_;
        return false;
    }
    key_.assign(generation, mode_instance, *overlay);
    has_mask_ = true;
    has_key_ = true;
    ++revision_;
    ++stats_.rebuilds;
    return true;
}

void ReinforceMaskCache::reset() {
    has_mask_ = false;
    has_key_ = false;
    key_ = {};
    fog_input_ = {};
    ++revision_;
}

const FogFrameInput& ReinforceMaskCache::fog_input_for(const FogFrameInput& base_fog, bool visible) {
    if (!visible || !has_mask_ || !base_fog.usable()) return base_fog;
    const size_t n = base_fog.cells();
    if (fog_input_.reinforce.size() != n || key_.width != base_fog.width || key_.height != base_fog.height) {
        return base_fog;
    }
    fog_input_.valid = base_fog.valid;
    fog_input_.player = base_fog.player;
    fog_input_.width = base_fog.width;
    fog_input_.height = base_fog.height;
    fog_input_.x0 = base_fog.x0;
    fog_input_.y0 = base_fog.y0;
    fog_input_.x1 = base_fog.x1;
    fog_input_.y1 = base_fog.y1;
    fog_input_.cell_w = base_fog.cell_w;
    fog_input_.cell_h = base_fog.cell_h;
    fog_input_.frame = base_fog.frame;
    fog_input_.last_decay = base_fog.last_decay;
    fog_input_.regrow_step = base_fog.regrow_step;
    fog_input_.fow_active = base_fog.fow_active;
    fog_input_.render_option = base_fog.render_option;
    fog_input_.setup_phase = base_fog.setup_phase;
    fog_input_.reveal_all = base_fog.reveal_all;
    // FogRenderer::build checks usable() (state/fade sizes == cells) then immediately replaces intensity with
    // reinforce when space_reinforce is active, so resize without copying base_fog's state/fade planes.
    if (fog_input_.state.size() != n) fog_input_.state.assign(n, 0);
    if (fog_input_.fade.size() != n) fog_input_.fade.assign(n, 0);
    return fog_input_;
}

}  // namespace alamo::render
