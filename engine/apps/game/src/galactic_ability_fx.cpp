#include "alamo/game/galactic_ability_fx.hpp"

#include <algorithm>

#include "alamo/core/ascii.hpp"
#include "alamo/data/values.hpp"
#include "alamo/objects/type_tags.hpp"

namespace alamo::game {

namespace {

// The direct children `tag` of sub-object field `f`, in order (a list tag may repeat).
std::vector<std::string_view> child_texts(const objects::ObjectTypeDatabase& db, objects::FieldIndex f, std::string_view tag) {
    std::vector<std::string_view> out;
    const objects::FieldColumns& fc = db.fields();
    if (f >= fc.size()) return out;
    const objects::FieldIndex end = db.types().field_end[fc.type[f]];
    for (objects::FieldIndex g = f + 1; g < end && fc.depth[g] > fc.depth[f]; ++g)
        if (fc.parent[g] == f && ascii_iequals(db.tag_name(g), tag)) out.push_back(fc.text[g]);
    return out;
}

std::string_view last_text(const objects::ObjectTypeDatabase& db, objects::FieldIndex f, std::string_view tag) {
    const std::vector<std::string_view> all = child_texts(db, f, tag);
    return all.empty() ? std::string_view{} : ascii_trim(all.back());
}

std::string_view name_attr(const objects::ObjectTypeDatabase& db, objects::FieldIndex f) {
    const objects::FieldColumns& fc = db.fields();
    if (f >= fc.size()) return {};
    for (uint32_t a = 0; a < fc.attr_count[f]; ++a) {
        const objects::XmlAttr& at = db.attributes()[fc.attr_begin[f] + a];
        if (ascii_iequals(at.name, "Name")) return ascii_trim(at.value);
    }
    return {};
}

// The light effect fields, as the tactical ability table reads them (ability_data.cpp, every special ability).
tactical::abilities::LightEffectDesc light(const objects::ObjectTypeDatabase& db, objects::FieldIndex f, std::string_view prefix) {
    const std::string p(prefix);
    tactical::abilities::LightEffectDesc l;
    l.type = tactical::abilities::light_effect_type_from_name(last_text(db, f, p + "_Light_Effect_Type"));
    float c[3];
    if (data::parse_floats(last_text(db, f, p + "_Light_Effect_Color"), c, 3) == 3) std::copy(c, c + 3, l.color);
    if (data::parse_floats(last_text(db, f, p + "_Light_Effect_Color2"), c, 3) == 3) std::copy(c, c + 3, l.color2);
    l.duration = data::parse_float_or(last_text(db, f, p + "_Light_Effect_Duration"), 0.0f);
    const std::string_view n = last_text(db, f, p + "_Light_Effect_Pulse_Count");
    l.pulses = n.empty() ? 1 : static_cast<int32_t>(data::parse_float_or(n, 1.0f));
    return l;
}

GalacticAbilityParticle particle(const objects::GameObjectTypes& types, objects::FieldIndex f, std::string_view effect_tag,
                                 std::string_view bone_tag) {
    const objects::ObjectTypeDatabase& db = types.raw();
    GalacticAbilityParticle out;
    out.type = std::string(last_text(db, f, effect_tag));
    if (out.type.empty()) return out;
    for (std::string_view list : child_texts(db, f, bone_tag))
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
    const objects::ObjectTypeDatabase& db = types.raw();
    for (const objects::FieldIndex f : types.get_sub_objects(hero_type, "Abilities")) {
        if (!ascii_iequals(name_attr(db, f), ability)) continue;
        out.owner_light = light(db, f, "Owner");
        out.target_light = light(db, f, "Target");
        out.owner_particle = particle(types, f, "Owner_Particle_Effect", "Owner_Particle_Bone_Name");
        out.target_particle = particle(types, f, "Target_Particle_Effect", "Target_Particle_Bone_Name");
        break;
    }
    return out;
}

}  // namespace alamo::game
