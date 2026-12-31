#include "toss.hpp"

#include "alamo/tactical/combat/combat_system.hpp"

namespace alamo::tactical::abilities {

TossFields toss_fields(const ClassParse& p) {
    // Grenade_Attack +0x1c0 is Grenade_Toss_Anim; Toss_Anim (+0x190) belongs to Remote_Bomb (xml_field_tables.md).
    return {p.first_text({"Grenade_Toss_Anim", "Toss_Anim"}), p.first_number({"Grenade_Spawn_Frame", "Spawn_Frame"}), p.spawn_bone()};
}

void toss_start(ClassCall& c, ObjectId target, uint8_t lock) {
    auto& [h, o, sp, s, frame] = c;
    h.snap_face(o, target);  // yaw snapped to the target's raw position
    h.stop_order(o.id, frame, kStopHold);  // stop-and-hold 0x3a9880 (0x7009de / 0x719db2, CU8K_T02_T06_RE §2)
    h.lock_pair(o, lock, true, frame);  // stop, lock (0x3a8e50 1; A1_READINGS §28.9)
    // Disable TARGETING (slot 9) only: the targets are kept.
    if (o.combat_unit) h.combat().set_flag(o.id, combat::kUnitTargetingSuspended, true);
    sp.applied = 1;
    sp.target = target;
    sp.phase = 0;
    sp.next = frame;
    sp.counter = 0;
}

void toss_end(ClassCall& c, uint8_t lock) {
    // S8 t06 (0x700d00, 0x719ee0 end / interruption): TARGETING and the locomotor enabled, unlock (A1_READINGS §28.9)
    c.h.lock_pair(c.o, lock, false, c.frame);
    if (c.o.combat_unit && c.h.combat().has_unit(c.o.id))
        c.h.combat().set_flag(c.o.id, combat::kUnitTargetingSuspended, false);  // S8 t25
    clear_effect(c.sp);
}

Vec3 toss_point(const ClassCall& c, const TossFields& t) {
    if (Vec3 p; !t.bone.empty() && c.h.host().bone_position && c.h.host().bone_position(c.o.id, t.bone, p) > 0) return p;
    return c.o.combat_unit ? c.h.combat().target_point(c.o.id) : c.h.position(c.o);
}

}  // namespace alamo::tactical::abilities
