#include "alamo/render/particles/particle_still.hpp"

#include <algorithm>
#include <cmath>

namespace alamo::render::particles {

namespace {
// particles.hlsl track(): the 32 samples span the life, linear between them unless the track steps.
float track_at(const TrackTable& t, float life_fraction) {
    const float x = std::clamp(life_fraction, 0.0f, 1.0f) * static_cast<float>(kTrackSamples - 1);
    const auto i = std::min(static_cast<uint32_t>(x), kTrackSamples - 1);
    if (i + 1 >= kTrackSamples || t.interpolation == 2) return t.v[i];
    return std::lerp(t.v[i], t.v[i + 1], x - static_cast<float>(i));
}
}  // namespace

std::vector<StillParticle> still_particles(const SystemDef& system, double seconds) {
    std::vector<StillParticle> out;
    for (const EmitterDef& e : system.emitters) {
        if (!e.enabled || e.blend_mode != 1 || e.parent >= 0 || e.interval <= 0.0f || e.lifetime <= 0.0f) continue;
        const double since = seconds - static_cast<double>(e.initial_delay);
        if (since < 0.0) continue;
        const double interval = e.interval, lifetime = e.lifetime;
        const auto newest = static_cast<int64_t>(since / interval);
        const auto cells = std::max(e.texture_cells, 1u);
        const auto columns = std::max(static_cast<uint32_t>(std::lround(std::sqrt(static_cast<double>(cells)))), 1u);
        for (auto k = std::max<int64_t>(0, newest - static_cast<int64_t>(lifetime / interval)); k <= newest; ++k) {
            if (e.burst_count > 0 && k >= static_cast<int64_t>(e.burst_count)) break;
            const auto life = static_cast<float>((since - interval * static_cast<double>(k)) / lifetime);
            if (life >= 1.0f) continue;
            StillParticle p;
            p.emitter = &e;
            p.size = track_at(e.tracks[kScale], life);
            for (uint32_t c = 0; c < 4; ++c) p.color[c] = std::clamp(track_at(e.tracks[kRed + c], life), 0.0f, 1.0f);
            const auto cell = std::min(static_cast<uint32_t>(std::max(track_at(e.tracks[kTexture], life), 0.0f)), cells - 1u);
            const float side = 1.0f / static_cast<float>(columns);
            p.u0 = static_cast<float>(cell % columns) * side;
            p.v0 = static_cast<float>(cell / columns) * side;
            p.u1 = p.u0 + side;
            p.v1 = p.v0 + side;
            out.insert(out.end(), std::max(e.per_event, 1u), p);
        }
    }
    return out;
}

}  // namespace alamo::render::particles
