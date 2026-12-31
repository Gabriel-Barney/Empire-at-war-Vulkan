#include "team_action.hpp"

#include "../class_parse.hpp"
#include "../class_rules.hpp"
#include "alamo/core/frames.hpp"
#include "alamo/tactical/abilities/ability_data.hpp"
#include "class_tools.hpp"

namespace alamo::tactical::abilities {

namespace {

inline constexpr uint32_t kActionFrames = 60;  // [port] the length without a clip (§4.13 fallback)

}  // namespace

// ledger: consumes Hack_Ability.Team_Member_With_Ability
ObjectId acting_member(const ClassHost& h, const AbilityObject& user, const SpecialAbilityDesc& s) {
    // MCX4_T10_RE_ANSWERS §15: slot 10 gives the resolved Team_Member_With_Ability type only for a user in a team; slot 11
    // the first member of that type in the team container's list. [port] A container user looks in its own list.
    const int32_t type = class_fields<TeamActionFields>(s).member_type;
    if (type < 0) return user.id;
    const AbilityObject* team = user.is_container ? &user : (user.container != kNoObject ? h.obj(user.container) : nullptr);
    if (!team) return user.id;
    for (const ObjectId m : team->members) {
        const AbilityObject* mo = h.obj(m);
        if (mo && !mo->dead && h.desc(*mo).object_type == type) return m;
    }
    return user.id;
}

bool team_action_apply(ClassCall& c, ObjectId target, int32_t clip, uint8_t recharges) {
    auto& [h, o, sp, s, frame] = c;
    if (!h.alive_unit(target) || !h.range_ok(o, s, target)) return false;
    sp.applied = 1;
    sp.target = target;
    // Hack: animation 0x5a (HACKING); Repair plays 0x5b (REPAIRING, apply 0x70c580: random variant, blend
    // 0.1) and its update 0x70cb90 repairs when 0x5b has finished. Its end on sim frames, else kActionFrames (§4.13).
    // [port] retail refuses the apply when the model lacks the clip (0x397ae0 == 0); the port cannot tell a model
    // without the clip from a host without clip data and keeps the fallback.
    // The clip (0xFFFF: one synced draw when >= 2 variants; blend 0.1, [port] Hack's blend taken as Repair's) and its timing
    // are the acting member's (slots 10 / 11 0x701ab0 / 0x701ad0).
    const ObjectId actor = acting_member(h, o, s);
    const uint32_t v = h.variant_count(actor, clip) > 0 ? h.resolve_variant(actor, clip, kDrawVariant) : 0u;
    const ClipTiming ct = h.clip_timing(actor, clip, {}, v);
    sp.next = frame + (ct.count > 0.0f ? static_cast<uint32_t>(frames_ceil(ct.end / ct.rate)) : kActionFrames);
    if (ct.count > 0.0f) h.queue_play(actor, clip, v, false, 0.1f, 1.0f, frame);
    h.start_recharge(o, recharges);
    h.stop_order(o.id, frame);
    h.event(AbilityEventKind::EffectOn, sp.trigger, o.id, target, frame);
    // vis1 t06 (ABILITY_PARTICLES §2.4): the presentation on the target once per apply.
    if (!s.look.target_particle_effect.empty()) h.visual(AbilityVisualKind::TargetParticle, frame, o.id, target, sp.desc);
    return true;
}

void team_action_end(ClassCall& c) {
    // cu8l t02 (CU8K_T02_T06_RE §3 row 0x48cecb, rule 7): Hack / Repair release the user at their end (0x48ce70:
    // leave the coordinator, adopt): the user, or its team container for a squad member (one draw). [port] a
    // stop-and-hold (the user has stood still since the apply's stop).
    c.h.stop_order(c.o.container != kNoObject ? c.o.container : c.o.id, c.frame, kStopHold);
    c.h.remove_special(c.o, c.sp, c.frame);
}

void team_action_parse(const ClassParse& p, SpecialAbilityDesc& s) {
    s.fields = TeamActionFields{p.object_type("Team_Member_With_Ability")};
    p.lightning(s.look);  // #1241 (presentation only): +0x180, readers 0x7013d0 / 0x70c580 [H]
}

}  // namespace alamo::tactical::abilities
