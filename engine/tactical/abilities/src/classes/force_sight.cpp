// Force_Sight_Ability (ForceSightAbilityClass 0x713ba0, legacy docs/re/FOG_OF_WAR.md §3.3): Reveal_All for the user's player
// while it channels (Force_Sight_Duration_In_Secs [M]).
#include "force_sight.hpp"

#include "../class_parse.hpp"
#include "../class_rules.hpp"
#include "class_tools.hpp"

namespace alamo::tactical::abilities {
namespace {

constexpr int32_t kAnimRevealBegin = 0x69, kAnimRevealLoop = 0x6a, kAnimRevealEnd = 0x6b;  // §4.14

void reveal(ClassCall& c, bool on) {
    if (c.h.host().fog_reveal_all && c.sp.player >= 0) c.h.host().fog_reveal_all(c.sp.player, on);
}

bool apply(ClassCall& c, ObjectId, int32_t) {
    auto& [h, o, sp, s, frame] = c;
    // §4.14 gates: busy -> refused; Force_Revel_Begin / Loop -> already running; Force_Revel_End -> refused
    const AnimView v = h.anim_before(o, frame);
    if (h.anim_busy(o, frame) || v.type == kAnimRevealEnd) return false;
    if (v.type == kAnimRevealBegin || v.type == kAnimRevealLoop) return true;
    if (sp.applied) return false;
    // OI abilities: the apply stops the unit (animation 0x69, §2.3.10); Force Reveal begin 0x713a90 is a
    // stop-and-hold 0x3a9880 (MOVEMENT §4.7.2): one ctor draw.
    h.stop_order(o.id, frame, kStopHold);
    h.play_anim(o, kAnimRevealBegin, {}, kDrawVariant, false, 1.0f, kAnimHoldLoop, frame);  // §4.14: Begin, then the Loop
    sp.frames = frames_of(class_fields<ForceSightFields>(s).duration_secs, h.config().fps);
    sp.applied = 1;
    sp.target = o.id;
    sp.player = o.owner;
    h.start_recharge(o, sp.trigger ? sp.trigger : uint8_t{kForceSight});  // [port] at the activation
    reveal(c, true);
    h.event(AbilityEventKind::EffectOn, kForceSight, o.id, kNoObject, frame);
    return true;
}

void update(ClassCall& c) {
    c.sp.frames = dec_wrap(c.sp.frames);
    if (c.sp.frames <= 0) c.h.remove_special(c.o, c.sp, c.frame);
}

void remove(ClassCall& c) {  // 0x713d20: Undo Reveal_All for the player it was applied for
    reveal(c, false);
    c.sp.player = -1;
    c.sp.frames = 0;
    c.h.play_anim(c.o, kAnimRevealEnd, {}, kDrawVariant, false, 1.0f, kAnimIdleService, c.frame, 0.5f);  // §4.14: End, then IDLE
}

void parse(const ClassParse& p, SpecialAbilityDesc& s) { s.fields = ForceSightFields{p.number("Force_Sight_Duration_In_Secs")}; }

}  // namespace

const ClassRules kForceSightRules{.apply = apply, .update = update, .remove = remove, .parse = parse};

}  // namespace alamo::tactical::abilities
