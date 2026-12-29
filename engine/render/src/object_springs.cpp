#include "alamo/render/object_appearance.hpp"

#include <algorithm>

namespace alamo::render {

float ObjectSprings::step(const SnapshotObject& o, const SnapshotTypeInfo* type, uint64_t tick, float fog_time) {
    const uint64_t steps = tick > last_tick ? tick - last_tick : 0;
    const float target = (o.flags & kSnapFogHidden) ? 0.0f : 1.0f;
    if (!initialized || fog_time <= 0.0f || (type && type->ghost_last_state)) {
        fog = {target, 0};
    } else if (steps) {
        smooth_damp_steps(fog, target, fog_time, steps);
        fog.value = std::clamp(fog.value, 0.0f, 1.0f);
    }
    // The fade out keeps the ability kind it faded in with.
    const bool on = (o.flags & kSnapStealthMeshes) != 0;
    const bool cloak = on ? o.ability_active(kAbilityForceCloak) : stealth.cloak();
    const float in_nebula = o.in_nebula ? 1.0f : 0.0f;
    if (!initialized) {
        stealth.snap(on, cloak);
        nebula = {in_nebula, 0};
    } else if (steps) {
        const float type_time = type ? (cloak ? type->cloak_time : type->stealth_time) : 0.0f;
        stealth.step(on, cloak, o.stealth_time > 0.0f ? o.stealth_time : type_time, steps);
        smooth_damp_steps(nebula, in_nebula, kNebulaFadeTime, steps);
    }
    last_tick = tick;
    initialized = true;

    if (!type || !type->dynamic_transform) return type ? type->scale : 1.0f;
    if (!dyn_init) {
        dyn_delay = static_cast<int32_t>(30.0f * type->dt_delay);  // [M: FPS 30]
        for (int k = 0; k < 4; ++k) dyn_color[k] = {type->dt_start_color[k], 0};
        dyn_scale = {type->dt_start_scale, 0};
        dyn_init = true;
    } else {
        for (uint64_t t = dyn_tick; t < tick; ++t) {
            if (dyn_delay > 0) {
                --dyn_delay;
                continue;
            }
            for (int k = 0; k < 4; ++k) smooth_damp(dyn_color[k], type->dt_end_color[k], type->dt_seconds);
            smooth_damp(dyn_scale, type->dt_end_scale, 1.0f);
        }
    }
    dyn_tick = tick;
    return dyn_scale.value;
}

}  // namespace alamo::render
