#include "stealth.hpp"

#include "../class_rules.hpp"
#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/abilities/x86_int.hpp"
#include "alamo/tactical/combat/combat_system.hpp"

namespace alamo::tactical::abilities {
namespace {

void detect(ClassHost& h, AbilityObject& o, uint32_t frame) {
    // 0x592ae0: the first live enemy (ascending id) within 3D distance < its detection range. #67 t02: Is_Stealthed is
    // read before the scan; stealthed before and not after -> the reveal (SFX_Stealth_Reveal, presentation).
    const combat::CombatSystem& cs = h.combat();
    const bool was_stealthed = stealthed_now(h, o, frame);
    const Vec3 p = h.position(o);
    const size_t count = cs.unit_count();
    for (size_t i = 0; i < count; ++i) {
        const ObjectId u = cs.unit_id_at(i);
        if (!h.alive_unit(u) || !h.enemy(o.owner, cs.owner(u))) continue;
        const AbilityObject* uo = h.obj(u);
        const float range = uo ? h.desc(*uo).stealth_detection_range : 0.0f;
        if (!(range > 0.0f)) continue;
        if (combat::distance3(cs.position(u), p) < range) {
            if (o.last_detected != frame) h.event(AbilityEventKind::StealthDetected, kStealth, o.id, u, frame);
            o.last_detected = frame;
            if (was_stealthed && !stealthed_now(h, o, frame)) h.event(AbilityEventKind::StealthRevealed, kStealth, o.id, u, frame);
            return;
        }
    }
}

bool apply(ClassCall& c, ObjectId, int32_t) {  // 0x5926e0 [H]
    if (!c.o.combat_unit) return false;
    begin_stealth(c, c.sp.trigger ? c.sp.trigger : uint8_t{kStealth});
    return true;
}

}  // namespace

void begin_stealth(ClassCall& c, uint8_t t) {
    auto& [h, o, sp, s, frame] = c;
    const UnitAbilityRecord* r = h.record_of(o, t);
    const float e = r ? r->expiration_seconds : 0.0f;
    // (1 + s), s = the owner player's stealth-duration list +0x268 (OI abilities: the Battlefield_Modifier entries,
    // its only writer, §2.3.11)
    float f = 1.0f + h.player_list(o.owner, PlayerList::StealthDuration);
    if (f <= 0.0f) f = 1.0f;
    o.stealth_frames = trunc_i32(static_cast<float>(h.config().fps) * f * e);
    o.stealthed = 1;
    o.last_detected = 0;
    if (o.combat_unit) h.combat().clear_targets(o.id);
    sp.applied = 1;
    sp.target = o.id;
    refresh_stealth_flag(h, o, frame);
    h.event(AbilityEventKind::StealthOn, t, o.id, kNoObject, frame);
}

void stealth_update(ClassCall& c) {  // 0x592e80
    auto& [h, o, sp, s, frame] = c;
    if (!o.stealthed) {
        sp.applied = 0;
        return;
    }
    o.stealth_frames = dec_wrap(o.stealth_frames);
    if (o.stealth_frames <= 0) {
        h.remove_special(o, sp, frame);
        return;
    }
    detect(h, o, frame);
    refresh_stealth_flag(h, o, frame);
}

void stealth_remove(ClassCall& c) {
    if (c.o.stealthed) break_stealth(c.h, c.o, c.frame);
}

bool stealthed_now(const ClassHost& h, const AbilityObject& o, uint32_t frame) {
    if (!o.stealthed) return false;
    const auto d = static_cast<uint32_t>(trunc_i32(static_cast<float>(h.config().fps) * h.config().stealth_detection_time));
    return o.last_detected + d < frame;
}

void refresh_stealth_flag(ClassHost& h, const AbilityObject& o, uint32_t frame) {
    if (o.combat_unit && !o.dead) h.combat().set_flag(o.id, combat::kUnitStealthed, stealthed_now(h, o, frame));
}

void break_stealth(ClassHost& h, AbilityObject& o, uint32_t frame) {
    o.stealth_frames = 0;
    o.stealthed = 0;
    for (SpecialState& sp : o.specials)
        if (sp.applied && h.desc(sp).cls == SpecialClass::Stealth) {
            sp.applied = 0;
            sp.target = kNoObject;
        }
    refresh_stealth_flag(h, o, frame);
    h.event(AbilityEventKind::StealthBroken, kStealth, o.id, kNoObject, frame);
}

const ClassRules kStealthRules{.apply = apply, .update = stealth_update, .remove = stealth_remove, .automatic = true};

}  // namespace alamo::tactical::abilities
