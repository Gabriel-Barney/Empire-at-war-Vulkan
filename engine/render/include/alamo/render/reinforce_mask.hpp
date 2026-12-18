// #1917 (07a): owner-captured space reinforcement prevention inputs and main-thread cached overlay mask.
//
// Design:
//   * On each relevant space tick, the simulation owner captures the local player's grid geometry and ONLY
//     non-allied prevention circles (applying the exact FogOfWar::allied rule, including out-of-range fallback)
//     into an immutable PublishedReinforceOverlay published alongside the snapshot.
//   * Hidden ticks never rasterize or copy a full W x H reinforcement mask grid.
//   * On the main thread, ReinforceMaskCache rasterizes and caches the mask separately from the fog texture,
//     sharing the exact cell-centre and strict-< squared-distance math with engine/tactical/fog, rebuilding only
//     when visible AND (generation, mode_instance, local_player, grid geometry, filtered circles) change.
//   * Toggling the overlay off -> on -> off while paused (zero sim ticks) updates the displayed overlay on the
//     very next draw frame without waiting for a tick.
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "alamo/render/fog_view.hpp"
#include "alamo/tactical/fog/fog_of_war.hpp"

namespace alamo::sim {
class BattleReadView;
}

namespace alamo::render {

using ReinforceCircle = tactical::fog::ReinforceBlockerCircle;

// Immutable space reinforcement overlay inputs published per tick on PublishedSnapshot.
struct PublishedReinforceOverlay {
    bool valid = false;  // false = unavailable grid; true with empty circles = valid grid with zero blockers
    int32_t local_player = -1;
    uint32_t width = 0, height = 0;
    float min_x = 0.0f, min_y = 0.0f, max_x = 0.0f, max_y = 0.0f;
    float cell_w = 0.0f, cell_h = 0.0f;
    std::vector<ReinforceCircle> circles;  // non-allied prevention circles only (GOM order)
    uint64_t circles_digest = 0;           // FNV-1a digest over circles' raw IEEE-754 bytes

    size_t cells() const { return static_cast<size_t>(width) * static_cast<size_t>(height); }
};

uint64_t reinforce_circles_digest(std::span<const ReinforceCircle> circles);
size_t reinforce_overlay_bytes(const PublishedReinforceOverlay& o);

// Owner-side capture from a BattleReadView (live or stub). Always returns a non-null immutable payload.
std::shared_ptr<const PublishedReinforceOverlay> capture_reinforce_overlay(const sim::BattleReadView& battle,
                                                                           int32_t local_player);
// Direct capture from a FogOfWar system + raw PreventionCircle list using the exact FogOfWar::allied rule.
std::shared_ptr<const PublishedReinforceOverlay> capture_reinforce_overlay(
    const tactical::fog::FogOfWar& fog, int32_t local_player,
    std::span<const tactical::fog::PreventionCircle> circles);

// Tracks the last snapshot/publication identity applied to FogRenderer so BattleView::pre_frame updates
// once per new snapshot, session/mode change, or overlay toggle.
struct FogSyncKey {
    uint64_t generation = 0;
    uint64_t mode_instance = 0;
    uint64_t tick = ~uint64_t{0};
    uint64_t published = 0;
    bool valid = false;

    void reset() { *this = {}; }
    bool matches(uint64_t gen, uint64_t mode, uint64_t t, uint64_t pub) const {
        return valid && generation == gen && mode_instance == mode && tick == t && published == pub;
    }
    void set(uint64_t gen, uint64_t mode, uint64_t t, uint64_t pub) {
        generation = gen;
        mode_instance = mode;
        tick = t;
        published = pub;
        valid = true;
    }
};

struct ReinforceMaskCacheStats {
    uint64_t queries = 0;       // visible update() calls
    uint64_t hits = 0;          // visible calls reusing the cached mask without rasterizing
    uint64_t rebuilds = 0;      // full mask rasterizations performed
    uint64_t hidden_skips = 0;  // update() calls skipped because visible == false
    uint64_t unavailable = 0;   // visible calls with null / invalid overlay
};

// Main-thread cached rasterizer of PublishedReinforceOverlay, stored separately from FogRenderer's GPU texture.
class ReinforceMaskCache {
public:
    // Rebuilds the mask only when `visible` is true AND the cache key
    // (generation, mode_instance, local_player, grid geometry, filtered circles) changed.
    // Returns true when a valid mask is ready in mask().
    bool update(uint64_t generation, uint64_t mode_instance, const PublishedReinforceOverlay* overlay, bool visible);
    void reset();

    bool has_mask() const { return has_mask_; }
    std::span<const uint8_t> mask() const {
        return has_mask_ ? std::span<const uint8_t>(fog_input_.reinforce) : std::span<const uint8_t>{};
    }
    uint64_t revision() const { return revision_; }

    // Produces a FogFrameInput for FogRenderer::update/build without copying base_fog's state/fade planes or the
    // cached mask vector. Falls back to `base_fog` unchanged when hidden, unavailable, or mismatched in dimensions.
    const FogFrameInput& fog_input_for(const FogFrameInput& base_fog, bool visible);

    const ReinforceMaskCacheStats& stats() const { return stats_; }

private:
    struct Key {
        uint64_t generation = 0;
        uint64_t mode_instance = 0;
        int32_t local_player = -1;
        uint32_t width = 0, height = 0;
        float min_x = 0.0f, min_y = 0.0f, max_x = 0.0f, max_y = 0.0f;
        float cell_w = 0.0f, cell_h = 0.0f;
        uint64_t circles_digest = 0;
        std::vector<ReinforceCircle> circles;

        bool matches(uint64_t gen, uint64_t mode, const PublishedReinforceOverlay& o) const;
        void assign(uint64_t gen, uint64_t mode, const PublishedReinforceOverlay& o);
    };

    bool has_mask_ = false;
    bool has_key_ = false;
    uint64_t revision_ = 0;
    Key key_;
    FogFrameInput fog_input_;
    ReinforceMaskCacheStats stats_;
};

}  // namespace alamo::render
