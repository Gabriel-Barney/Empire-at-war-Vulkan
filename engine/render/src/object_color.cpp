#include "alamo/render/object_appearance.hpp"

#include <algorithm>

namespace alamo::render {

std::optional<materials::float4> ObjectLighting::silhouette(const SnapshotObject& o, const SnapshotTypeInfo* type,
                                                            const SnapshotTypeTable& table) {
    if (!type || !type->occlusion_silhouette || (o.flags & (kSnapDeathClone | kSnapCorpse))) return std::nullopt;
    const auto owner = table.owner_color(o.owner, o.type);
    return materials::float4{owner.x, owner.y, owner.z, 128.0f / 255.0f};
}

ObjectColor ObjectLighting::evaluate(const SnapshotObject& o, const SnapshotTypeInfo* type, const ObjectSprings& s,
                                     bool hovered) const {
    ObjectColor result;
    auto& light = result.light_scale;
    const auto multiply = [&](materials::float4 c) {
        light = {light.x * c.x, light.y * c.y, light.z * c.z, light.w * c.w};
    };
    light = {1, 1, 1, (o.fade < 1.0f ? o.fade : 1.0f) * s.fog.value};
    if (s.stealth.tinted() && type) {
        const bool cloak = s.stealth.cloak();
        if (cloak ? type->has_cloak_color : type->has_stealth_color) {
            multiply(s.stealth.tint(cloak ? type->cloak_color : type->stealth_color));
            result.stealth_tinted = true;
        }
    }
    if (type && type->dynamic_transform) {
        multiply({s.dyn_color[0].value, s.dyn_color[1].value, s.dyn_color[2].value, s.dyn_color[3].value});
        result.dynamic_transformed = true;
    }
    if (o.bribed && o.owner >= 0 && static_cast<size_t>(o.owner) < bribed_colors.size()) {
        multiply(bribed_colors[static_cast<size_t>(o.owner)]);
        result.bribed_tinted = true;
    }
    if (const float f = std::clamp(s.nebula.value, 0.0f, 1.0f); nebula_color && f > 0.01f) {
        const auto k = [f](float c) { return 1.0f + (c - 1.0f) * f; };
        multiply({k(nebula_color->x), k(nebula_color->y), k(nebula_color->z), k(nebula_color->w)});
        result.nebula_tinted = true;
    }
    const float base[3] = {light.x, light.y, light.z};
    float rgb[3];
    if (o.weakness_marked && weak_darken > 0.0f) {
        light_cycle_rgb(base, weak_color, weak_phase, weak_darken, rgb);
        light = {rgb[0], rgb[1], rgb[2], light.w};
        result.weakness_cycled = true;
    } else if (pulses) {
        const auto it = pulses->find(static_cast<uint64_t>(o.id));
        if (it != pulses->end() && light_pulse_rgb(it->second, pulse_now, base, rgb))
            light = {rgb[0], rgb[1], rgb[2], light.w};
    }
    if (hovered) {
        const float k = hover_brighten(hover_scale, 1.0f);
        light = {light.x * k, light.y * k, light.z * k, light.w};
    }
    return result;
}

}  // namespace alamo::render
