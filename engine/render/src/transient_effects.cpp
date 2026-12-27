#include "alamo/render/transient_effects.hpp"

#include <iterator>
#include <utility>

#include "alamo/render/beams.hpp"

namespace alamo::render {

namespace {
template <class T>
size_t vec_bytes(const std::vector<T>& v) {
    return v.size() * sizeof(T);
}
}  // namespace

size_t TransientEffectBatch::owned_bytes() const {
    size_t n = sizeof(TransientEffectBatch);
    n += vec_bytes(hardpoint_events);
    n += vec_bytes(muzzles);
    for (const SnapshotMuzzle& m : muzzles) n += m.bone.size();
    n += vec_bytes(foot_plants);
    for (const SnapshotFootPlant& fp : foot_plants) n += fp.trigger.size();
    n += vec_bytes(ability_events);
    n += vec_bytes(zaps);
    for (const SnapshotBeam& b : zaps) n += b.style.texture.size();
    n += vec_bytes(world_effects);
    for (const SimWorldEffect& w : world_effects) n += w.asset.size();
    return n;
}

SnapshotEvent make_transient_effect_event(const SimSnapshot& snap, uint64_t origin_tick, uint32_t tick_steps) {
    auto batch = std::make_shared<TransientEffectBatch>();
    batch->origin_tick = origin_tick;
    batch->tick_steps = tick_steps;
    batch->hardpoint_events = snap.hardpoint_events;
    batch->muzzles = snap.muzzles;
    batch->foot_plants = snap.foot_plants;
    batch->ability_events = snap.ability_events;
    batch->world_effects = snap.world_effects;
    for (const SnapshotBeam& b : snap.beams) {
        if (b.kind == kBeamLaserZap) batch->zaps.push_back(b);
    }

    SnapshotEvent ev;
    ev.tick = origin_tick;
    ev.kind = kSnapshotEventTransientEffects;
    ev.data_bytes = batch->owned_bytes();
    ev.data = std::move(batch);
    return ev;
}

void TransientEffectCursor::reset() {
    consumed_cursor_ = 0;
    pending_particle_steps_ = 0;
}

ConsumedTransientEffects TransientEffectCursor::consume(SnapshotExchange& exchange, uint64_t acquired_cursor,
                                                        bool acknowledge) {
    ConsumedTransientEffects out;
    if (acquired_cursor <= consumed_cursor_) return out;

    std::vector<SnapshotEvent> raw;
    exchange.peek_events(acquired_cursor, raw);
    for (const SnapshotEvent& ev : raw) {
        if (ev.sequence <= consumed_cursor_) continue;
        const auto batch = transient_effect_batch(ev);
        if (!batch) continue;
        out.ticks.push_back(batch->origin_tick);
        out.particle_steps += batch->tick_steps;
        pending_particle_steps_ += batch->tick_steps;
        out.hardpoint_events.insert(out.hardpoint_events.end(), batch->hardpoint_events.begin(),
                                    batch->hardpoint_events.end());
        out.muzzles.insert(out.muzzles.end(), batch->muzzles.begin(), batch->muzzles.end());
        out.foot_plants.insert(out.foot_plants.end(), batch->foot_plants.begin(), batch->foot_plants.end());
        out.ability_events.insert(out.ability_events.end(), batch->ability_events.begin(), batch->ability_events.end());
        out.zaps.insert(out.zaps.end(), batch->zaps.begin(), batch->zaps.end());
        out.world_effects.insert(out.world_effects.end(), batch->world_effects.begin(), batch->world_effects.end());
    }
    consumed_cursor_ = acquired_cursor;
    if (acknowledge) exchange.acknowledge_events(acquired_cursor);
    return out;
}

uint32_t TransientEffectCursor::drain_without_draw(SnapshotExchange& exchange, bool acknowledge) {
    const SnapshotExchange::Pair pair = exchange.acquire();
    if (pair.event_cursor <= consumed_cursor_) return 0;
    const ConsumedTransientEffects drained = consume(exchange, pair.event_cursor, acknowledge);
    return drained.particle_steps;
}

uint32_t TransientEffectCursor::take_particle_steps() {
    const uint32_t steps = pending_particle_steps_;
    pending_particle_steps_ = 0;
    return steps;
}

void apply_transient_effects_to_frame(InterpolatedFrame& frame, ConsumedTransientEffects consumed) {
    auto& events = frame.consumed.emplace();
    events.hardpoint_events = std::move(consumed.hardpoint_events);
    events.muzzles = std::move(consumed.muzzles);
    events.foot_plants = std::move(consumed.foot_plants);
    events.ability_events = std::move(consumed.ability_events);
    events.world_effects = std::move(consumed.world_effects);
    // Keep continuous beams from the sampled snapshot; replace one-tick kBeamLaserZap records with cursor-consumed zaps.
    events.beams.reserve(frame.current().beams.size() + consumed.zaps.size());
    for (const auto& b : frame.current().beams)
        if (b.kind != kBeamLaserZap) events.beams.push_back(b);
    events.beams.insert(events.beams.end(), std::make_move_iterator(consumed.zaps.begin()),
                        std::make_move_iterator(consumed.zaps.end()));
}

}  // namespace alamo::render