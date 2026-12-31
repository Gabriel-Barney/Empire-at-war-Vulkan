// Sensor_Jamming_Ability (3.8): enemy missiles near the user lose their targets.
#include "sensor_jamming.hpp"

#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_parse.hpp"
#include "../class_rules.hpp"
#include "class_tools.hpp"

namespace alamo::tactical::abilities {
namespace {

bool apply(ClassCall& c, ObjectId, int32_t) {  // 0x719000 [H]
    auto& [h, o, sp, s, frame] = c;
    const UnitAbilityRecord* r63 = h.own_record(o, kSensorJamming);
    sp.frames = frames_of(r63 ? r63->expiration_seconds : class_fields<SensorJammingFields>(s).duration_secs, h.config().fps);
    sp.applied = 1;
    sp.target = o.id;
    if (o.combat_unit) h.combat().add_emitter_entry(o.id);  // OI abilities: Add_Emitter on every apply (§1.7)
    refresh_emitter(h, o);
    h.event(AbilityEventKind::EffectOn, kSensorJamming, o.id, kNoObject, frame);
    return true;
}

void update(ClassCall& c) {  // 0x719620
    auto& [h, o, sp, s, frame] = c;
    if (s.style == ActivationStyle::CombatAutomatic) sp.frames = 10;
    if (h.in_nebula_lockout(o, frame)) {
        h.remove_special(o, sp, frame);
        return;
    }
    if (o.combat_unit) h.combat().apply_jamming(o.owner, h.position(o), jamming_radius(h, o), frame);
    sp.frames = dec_wrap(sp.frames);
    if (sp.frames <= 0) h.remove_special(o, sp, frame);
}

void remove(ClassCall& c) {
    c.sp.frames = 0;
    refresh_emitter(c.h, c.o);
}

void parse(const ClassParse& p, SpecialAbilityDesc& s) {
    s.fields = SensorJammingFields{p.duration()};
    s.look.blob_material = p.text("Blob_Material_Name");
    p.blob_color(s.look);
    s.look.show_blob_to_enemies = p.flag("Show_Blob_To_Enemies");
    s.look.owner_particle_effect = p.text("Owner_Particle_Effect");
    const std::vector<std::string_view> bones = p.names("Owner_Particle_Bone_Name");
    if (!bones.empty()) s.look.owner_particle_bone = std::string(bones.front());
}

}  // namespace

void refresh_emitter(ClassHost& h, const AbilityObject& o) {
    if (!o.combat_unit || o.dead) return;
    combat::CombatSystem& cs = h.combat();
    const float passive = cs.data().units[cs.desc_index(o.id)].passive_missile_shield_radius;
    float r = passive;
    const auto take = [&](uint32_t t) {
        if (const UnitAbilityRecord* own = h.own_record(o, t); own && own->effective_radius > 0.0f) r = own->effective_radius;
    };
    take(kMissileShield);
    const bool jamming = applied_jamming(h, o) != nullptr;
    if (jamming) take(kSensorJamming);
    const bool emitter = h.active_state(o, kMissileShield) || passive > 0.0f || jamming;
    cs.set_emitter_radius(o.id, emitter ? r : 0.0f);
}

const SpecialState* applied_jamming(const ClassHost& h, const AbilityObject& o) {
    for (const SpecialState& sp : o.specials)
        if (sp.applied && h.desc(sp).cls == SpecialClass::SensorJamming) return &sp;
    return nullptr;
}

float jamming_radius(const ClassHost& h, const AbilityObject& o) {
    if (const UnitAbilityRecord* r63 = h.own_record(o, kSensorJamming)) return r63->effective_radius;
    return o.combat_unit ? h.combat().data().units[h.combat().desc_index(o.id)].passive_missile_shield_radius : 0.0f;
}

const ClassRules kSensorJammingRules{.apply = apply, .update = update, .remove = remove, .parse = parse, .automatic = true};

}  // namespace alamo::tactical::abilities
