#include "alamo/game/galactic_ability_fx.hpp"

#include <algorithm>

#include "alamo/core/ascii.hpp"
#include "alamo/data/values.hpp"
#include "alamo/objects/ability_element.hpp"
#include "alamo/objects/type_tags.hpp"

namespace alamo::game {

namespace {

// The light effect fields, as the tactical ability table reads them (ability_data.cpp, every special ability).
tactical::abilities::LightEffectDesc light(const objects::AbilityElement& e, std::string_view prefix) {
    const std::string p(prefix);
    tactical::abilities::LightEffectDesc l;
    l.type = tactical::abilities::light_effect_type_from_name(e.text(p + "_Light_Effect_Type"));
    float c[3];
    if (data::parse_floats(e.text(p + "_Light_Effect_Color"), c, 3) == 3) std::copy(c, c + 3, l.color);
    if (data::parse_floats(e.text(p + "_Light_Effect_Color2"), c, 3) == 3) std::copy(c, c + 3, l.color2);
    l.duration = data::parse_float_or(e.text(p + "_Light_Effect_Duration"), 0.0f);
    const std::string_view n = e.text(p + "_Light_Effect_Pulse_Count");
    l.pulses = n.empty() ? 1 : static_cast<int32_t>(data::parse_float_or(n, 1.0f));
    return l;
}

GalacticAbilityParticle particle(const objects::GameObjectTypes& types, const objects::AbilityElement& e, std::string_view effect_tag,
                                 std::string_view bone_tag) {
    GalacticAbilityParticle out;
    out.type = std::string(e.text(effect_tag));
    if (out.type.empty()) return out;
    for (std::string_view list : e.texts(bone_tag))
        for (std::string_view b : data::split_list(list)) out.bones.emplace_back(b);
    const objects::TypeIndex pt = types.resolve_name(out.type);
    if (pt != objects::kNone && pt < types.size()) {
        const int32_t life = types.get(pt, objects::tags::Particle_Lifetime_Frames);
        if (life > 0) out.lifetime_frames = life;
    }
    return out;
}

}  // namespace

GalacticAbilityFx galactic_ability_fx(const objects::GameObjectTypes& types, objects::TypeIndex hero_type, std::string_view ability) {
    GalacticAbilityFx out;
    if (hero_type >= types.size() || ability.empty()) return out;
    for (const objects::FieldIndex f : types.get_sub_objects(hero_type, "Abilities")) {
        if (!ascii_iequals(objects::ability_name(types.raw(), f), ability)) continue;
        const objects::AbilityElement e(types.raw(), f, objects::AbilityValues::Every);
        out.owner_light = light(e, "Owner");
        out.target_light = light(e, "Target");
        out.owner_particle = particle(types, e, "Owner_Particle_Effect", "Owner_Particle_Bone_Name");
        out.target_particle = particle(types, e, "Target_Particle_Effect", "Target_Particle_Bone_Name");
        break;
    }
    return out;
}

}  // namespace alamo::game
