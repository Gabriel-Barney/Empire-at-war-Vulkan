// #1911 (04b): Ordered transient effect stream and cursor-based consumption.
// Moves one-tick transient effects (zaps computed from consecutive captures, ability changes, hardpoint events,
// muzzles, foot plants, one-tick world effects) and accumulated particle tick steps into SnapshotExchange's ordered
// event stream with origin tick and owned immutable payload so effects fire exactly once across skipped draws,
// repeated draws, and minimized windows.
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "alamo/render/sim_snapshot.hpp"
#include "alamo/render/snapshot_exchange.hpp"

namespace alamo::render {

// Reserved SnapshotEvent::kind values for ordered presentation streams (04b, 05a, 05b).
inline constexpr uint32_t kSnapshotEventTransientEffects = 1;
inline constexpr uint32_t kSnapshotEventAudioCues = 2;
inline constexpr uint32_t kSnapshotEventBattleNotices = 3;

// Owned immutable per-tick transient effect batch committed into SnapshotExchange before exposing event_cursor.
struct TransientEffectBatch {
    uint64_t origin_tick = 0;
    uint32_t tick_steps = 0;  // simulation ticks elapsed since prior capture (for accumulated particle steps)
    std::vector<SnapshotHardpointEvent> hardpoint_events;
    std::vector<SnapshotMuzzle> muzzles;
    std::vector<SnapshotFootPlant> foot_plants;
    std::vector<SnapshotAbilityEvent> ability_events;
    std::vector<SnapshotBeam> zaps;  // one-tick kBeamLaserZap beams computed from consecutive captures
    std::vector<SimWorldEffect> world_effects;

    bool has_effects() const {
        return !hardpoint_events.empty() || !muzzles.empty() || !foot_plants.empty() || !ability_events.empty() ||
               !zaps.empty() || !world_effects.empty();
    }
    size_t owned_bytes() const;
};

// Tick-tagged effect records merged across all newly acquired ticks up to an acquired cursor.
struct ConsumedTransientEffects {
    uint32_t particle_steps = 0;
    std::vector<uint64_t> ticks;  // ascending origin_tick of each consumed batch
    std::vector<SnapshotHardpointEvent> hardpoint_events;
    std::vector<SnapshotMuzzle> muzzles;
    std::vector<SnapshotFootPlant> foot_plants;
    std::vector<SnapshotAbilityEvent> ability_events;
    std::vector<SnapshotBeam> zaps;
    std::vector<SimWorldEffect> world_effects;

    bool empty() const {
        return particle_steps == 0 && hardpoint_events.empty() && muzzles.empty() && foot_plants.empty() &&
               ability_events.empty() && zaps.empty() && world_effects.empty();
    }
};

// Extracts one-tick transient effects from `snap` (whose zaps and ability changes were computed from consecutive
// captures) into an immutable owned SnapshotEvent tagged with `origin_tick` and `tick_steps`.
SnapshotEvent make_transient_effect_event(const SimSnapshot& snap, uint64_t origin_tick, uint32_t tick_steps);

// Typed accessor for kSnapshotEventTransientEffects events.
inline std::shared_ptr<const TransientEffectBatch> transient_effect_batch(const SnapshotEvent& ev) {
    if (ev.kind != kSnapshotEventTransientEffects || !ev.data) return nullptr;
    return std::static_pointer_cast<const TransientEffectBatch>(ev.data);
}

// Consumer-side cursor ensuring one-tick effects fire strictly in ascending sequence/tick order, never duplicate on
// repeated frames, and preserve accumulated particle steps across skipped draws and minimized windows.
class TransientEffectCursor {
public:
    void reset();

    // Consumes all committed transient effect batches with sequence in (consumed_cursor, acquired_cursor].
    // Repeated calls with the same acquired_cursor produce an empty batch and zero new particle steps.
    ConsumedTransientEffects consume(SnapshotExchange& exchange, uint64_t acquired_cursor, bool acknowledge = true);

    // Drains pending events while minimized (no draw), preserving accumulated particle steps without replaying
    // stale one-tick transient bursts when drawing resumes.
    uint32_t drain_without_draw(SnapshotExchange& exchange, bool acknowledge = true);

    // Returns and clears accumulated particle tick steps ready for ParticleWorld::update.
    uint32_t take_particle_steps();
    uint32_t pending_particle_steps() const { return pending_particle_steps_; }
    uint64_t consumed_cursor() const { return consumed_cursor_; }

private:
    uint64_t consumed_cursor_ = 0;
    uint32_t pending_particle_steps_ = 0;
};

// Replaces one-tick transient fields on `frame` with cursor-consumed batches while keeping continuous beams intact.
void apply_transient_effects_to_frame(InterpolatedFrame& frame, const ConsumedTransientEffects& consumed);

}  // namespace alamo::render