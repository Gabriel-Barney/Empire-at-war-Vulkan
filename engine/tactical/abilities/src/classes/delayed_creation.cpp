#include "delayed_creation.hpp"

#include <algorithm>

#include "class_tools.hpp"
#include "creations.hpp"

namespace alamo::tactical::abilities {

bool creation_apply(ClassCall& c, ObjectId target, uint8_t recharges, int32_t clip) {
    auto& [h, o, sp, s, frame] = c;
    if (!h.range_ok(o, s, target)) return false;
    // cu8l t02 (CU8K_T02_T06_RE §2 rows 0x71ce72 / 0x712727): one draw when not a squad member. [port] Radioactive's hold is
    // at the apply (retail: when the throw starts, anim 0x70).
    h.stop_order(o.id, frame, kStopHold);
    h.queue_play(o.id, clip, kDrawVariant, false, 0.0f, 1.0f, frame);
    sp.applied = 1;
    sp.point = target_position(c, target);
    sp.next = frame + static_cast<uint32_t>(
                          std::max(0, frames_of(class_fields<DelayedCreationFields>(s).delay_secs, h.config().fps)));
    h.start_recharge(o, recharges);
    h.event(AbilityEventKind::EffectOn, recharges, o.id, target, frame);
    return true;
}

void creation_update(ClassCall& c) {
    if (c.frame < c.sp.next) return;
    if (c.s.spawn_type >= 0) c.h.request_spawn(creation_of(c, SpawnPurpose::Summon, c.sp.point, c.sp.trigger));
    c.h.remove_special(c.o, c.sp, c.frame);
}

void creation_parse(const ClassParse& p, SpecialAbilityDesc& s) {
    s.spawn_type = p.created_type();
    s.fields = DelayedCreationFields{p.creation_delay()};
}

}  // namespace alamo::tactical::abilities
