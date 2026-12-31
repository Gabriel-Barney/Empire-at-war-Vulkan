// The rules of one special-ability class: what the ability system calls, defined by the class's module under src/classes/ and
// listed in special_classes.inc. The ability system keeps the order of the calls, the activation gates, saves and hashes.
#pragma once
#include "alamo/tactical/abilities/class_host.hpp"
#include "alamo/tactical/combat/combat_events.hpp"

namespace alamo::tactical::abilities {

// One special ability of one object while the system serves it.
struct ClassCall {
    ClassHost& h;
    AbilityObject& o;
    SpecialState& sp;
    const SpecialAbilityDesc& s;
    uint32_t frame;
};

struct ClassParse;  // class_parse.hpp

struct ClassRules {
    // vfunc +0x28: may `user` aim the ability at `target`. Null: any target.
    bool (*accepts)(const ClassHost& h, const AbilityObject& user, const SpecialAbilityDesc& s, ObjectId target,
                    uint32_t frame) = nullptr;
    // vf30: starts the effect; false: refused. Null: always refused.
    bool (*apply)(ClassCall& c, ObjectId target, int32_t hp) = nullptr;
    // vf4, at the class's service interval while applied.
    void (*update)(ClassCall& c) = nullptr;
    // The class's part of the end of the effect, called with `applied` already 0. Null: clear_effect.
    void (*remove)(ClassCall& c) = nullptr;
    // A shot of `source` hits the user, whose ability has the Take_Damage style and lists `source` as a target. True: the hit is
    // handled, neither the next listener nor the damage follows. Null: no listener.
    bool (*take_damage)(ClassCall& c, ObjectId source, const combat::ListenerShot& shot, SimRng& rng) = nullptr;
    // The class's own XML fields (SpecialAbilityDesc::fields).
    void (*parse)(const ClassParse& p, SpecialAbilityDesc& s) = nullptr;
    // vf18: another combat unit was added while this effect is applied. Null: not told.
    void (*unit_added)(ClassCall& c, AbilityObject& added) = nullptr;
    // Whether the user, listing this ability and in a land battle (else `clip` is -1), is busy with it while its primary slot
    // shows `clip` (0x39a350). Null: never.
    bool (*keeps_busy)(const ClassHost& h, const SpecialAbilityDesc& s, const SpecialState& sp, int32_t clip) = nullptr;
    // The bomber the user asked for (SpawnPurpose::Bomber, the only purpose offered here; the system binds the others itself)
    // was created. Returns whether this ability takes it. Null: never.
    bool (*bound)(SpecialState& sp, ObjectId id) = nullptr;
    // Any object is leaving the battle, whether or not the effect is applied. Null: not told.
    void (*object_removed)(SpecialState& sp, ObjectId id) = nullptr;
    // What the class has put into the battle (mines, clouds), once a tick before the units, the classes in enum order.
    void (*service)(ClassHost& h, uint32_t frame) = nullptr;
    // The faction the ability names, "" = none; the host resolves it (ClassHost::named_faction).
    std::string_view (*faction_name)(const SpecialAbilityDesc& s) = nullptr;
    // The object that acts for `user` (its clip and effects; Team_Member_With_Ability). Null: the user.
    ObjectId (*actor)(const ClassHost& h, const AbilityObject& user, const SpecialAbilityDesc& s) = nullptr;
    // What an apply at `target` costs the player, -1 = unknown. Null: nothing.
    float (*credits)(const ClassHost& h, const AbilityObject& user, ObjectId target) = nullptr;
    // vfunc +0x18 (TACTICAL_GAPS §1.4): frames between updates, 0 = never served.
    int32_t service_frames = 1;
    int32_t services_per_second = 0;  // > 0: every FPS / this frames instead
    // An automatic Activation_Style applies it, to its own user, when the unit is added.
    bool automatic = false;
    // Another clip played over this animation type ends the effect first. -1: none.
    int32_t ends_with_clip = -1;
    // Its apply is gated by the user's Attack clip, so the clips of weapon shots are recorded too.
    bool watches_shot_clips = false;
    // The user's speed while the effect is applied (AbilitySystem::speed_override). Null: its own.
    float (*speed)(const SpecialAbilityDesc& s) = nullptr;
};

inline void clear_effect(SpecialState& sp) {
    sp.applied = 0;
    sp.phase = 0;
    sp.counter = 0;
    sp.victims.clear();
}

const ClassRules* class_rules(SpecialClass cls);  // null: Unsupported

// The class's part of the end of an effect.
inline void end_effect(ClassCall& c) {
    if (const ClassRules* rules = class_rules(c.s.cls); rules && rules->remove) rules->remove(c);
    else clear_effect(c.sp);
}

#define ALAMO_SPECIAL_CLASS(name, tag) extern const ClassRules k##name##Rules;
#include "alamo/tactical/abilities/special_classes.inc"
#undef ALAMO_SPECIAL_CLASS

void service_classes(ClassHost& h, uint32_t frame);  // every ClassRules::service

}  // namespace alamo::tactical::abilities
