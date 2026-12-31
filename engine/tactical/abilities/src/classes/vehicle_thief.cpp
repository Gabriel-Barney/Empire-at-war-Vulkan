// Vehicle_Thief_Ability (TACTICAL_GAPS §2.3.10, HERO_CLASH §8.4.3): the victim is replaced by its capture variant, which the user boards.
#include "vehicle_thief.hpp"

#include "alamo/tactical/combat/combat_system.hpp"
#include "../class_parse.hpp"
#include "../class_rules.hpp"
#include "class_tools.hpp"

namespace alamo::tactical::abilities {
namespace {

bool apply(ClassCall& c, ObjectId target, int32_t) {
    auto& [h, o, sp, s, frame] = c;
    const combat::CombatSystem& cs = h.combat();
    if (!h.alive_unit(target)) return false;
    // in [min, max] (2-D - radius)
    const float d = combat::distance_xy(h.position(o), cs.position(target)) - cs.data().units[cs.desc_index(target)].radius;
    if (d < s.min_range || d > s.max_range) return false;
    if (!(h.draw_unit() < class_fields<VehicleThiefFields>(s).chance)) return false;
    // the victim's capture variant (+0xda8; the host resolves it), at the victim with its owner (one id). The victim is not
    // killed here: the host spawns the variant, kills the victim only when that spawn succeeded (without a death clone) and
    // boards the thief; a victim type without a variant is boarded itself. CAPTURE_VEHICLE on in every case.
    SpawnRequest q;
    q.purpose = SpawnPurpose::CaptureVariant;
    q.position = cs.position(target);
    q.facing = cs.facing(target);
    q.owner = cs.owner(target);
    q.source = o.id;
    q.target = target;
    q.ability_type = kCaptureVehicle;
    h.request_spawn(q);
    if (h.has(o, kCaptureVehicle)) h.set_active(o, kCaptureVehicle, true, frame, kNoObject);
    h.event(AbilityEventKind::EffectOn, kCaptureVehicle, o.id, target, frame);
    return true;
}

void parse(const ClassParse& p, SpecialAbilityDesc& s) { s.fields = VehicleThiefFields{p.activation_chance().value}; }

}  // namespace

// The accept does not read +0x3b4 (HERO_CLASH §5.2 table).
const ClassRules kVehicleThiefRules{.accepts = accepts_enemy, .apply = apply, .parse = parse, .service_frames = 0};

}  // namespace alamo::tactical::abilities
