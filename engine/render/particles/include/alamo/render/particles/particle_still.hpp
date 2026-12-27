// A particle system drawn as flat quads by a caller without a ParticleWorld (the HUD's hero glow, #2282). It covers what
// such a system uses: additive particles that stay where they are, in an endless emission; every other emitter is left out.
#pragma once
#include <vector>

#include "alamo/render/particles/particle_data.hpp"

namespace alamo::render::particles {

struct StillParticle {
    const EmitterDef* emitter = nullptr;  // its texture
    float size = 0;                       // side length
    float color[4] = {0, 0, 0, 0};        // 0..1
    float u0 = 0, v0 = 0, u1 = 1, v1 = 1;  // the texture cell
};

// The live particles `seconds` after the start, oldest first. Deterministic: a time gives the same particles again.
std::vector<StillParticle> still_particles(const SystemDef& system, double seconds);

}  // namespace alamo::render::particles
