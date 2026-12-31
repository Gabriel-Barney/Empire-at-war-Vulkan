#include "alamo/sim/battle_visuals.hpp"
#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "alamo/tactical/abilities/ability_types.hpp"

namespace alamo::sim {
namespace ab = tactical::abilities;
using objects::ObjectId;

ObjectLook combat_look(const tactical::combat::CombatSystem& combat, ObjectId id, uint32_t frame) {
    ObjectLook out;
    if (!combat.has_unit(id)) return out;
    if (combat.max_shield_of(id) > 0.0f) {
        out.shield = combat.shield_fraction(id);
        out.shield_down = !(out.shield > 0.0f) || combat.shield_lockout(id, frame);
    }
    out.combat_unit = true;
    out.ion_stunned = combat.ion_stunned(id, frame);
    const auto base = combat.base_shield_look(id);
    out.base_state = base.state;
    out.upgraded = base.upgraded;
    if (combat.alive(id)) {
        out.max_health = combat.max_health(id);
        if (out.max_health > 0) {
            out.health = combat.health(id);
            out.bar_health = combat.script_hull(id);
        }
    }
    return out;
}

void collect_beams(const ab::AbilitySystem& a, const tactical::combat::CombatSystem& combat, ObjectId id,
                   std::vector<BeamInput>& out) {
    out.clear();
    if (!a.has_object(id)) return;
    for (const uint8_t kind : {ab::kCableAttack, ab::kTractorBeam, ab::kEnergyWeapon, ab::kSuperLaser, ab::kLaserDefense, ab::kLeechShields}) {
        if (!a.has_ability(id, kind)) continue;
        const auto* rec = a.record(id, kind);
        if (!rec || !rec->gui_name_crc) continue;
        BeamInput beam{kind, rec->gui_name_crc};
        if (kind == ab::kLaserDefense) {  // a Zap event outlives removal
            out.push_back(beam);
            continue;
        }
        if (!a.special_applied(id, beam.crc)) continue;
        beam.target = a.special_target(id, beam.crc);
        if (beam.target == ab::kNoObject) continue;
        if (kind == ab::kSuperLaser) {
            const auto mx = a.countdown_maximum(id, kind);
            if (mx > 0 && !(a.countdown_phase(id, kind) == 1 && a.countdown_counter(id, kind) < mx)) continue;
        }
        if (kind == ab::kCableAttack) {  // #1294 CableAttack +0x138 / +0x13c
            std::vector<ab::AppliedSpecialView> applied;
            a.applied_specials(id, applied);
            for (const auto& v : applied) {
                const auto* d = a.special_desc(v.special);
                if (d && d->cls == ab::SpecialClass::Cable) {
                    beam.phase = v.phase;
                    beam.counter = static_cast<int32_t>(v.start_frame);
                }
            }
        }
        if (kind == ab::kEnergyWeapon) {  // ordered hardpoint or the best (0x394610)
            int32_t hp = combat.current_target(id) == beam.target ? combat.ordered_hardpoint(id) : -1;
            if (hp < 0) hp = combat.choose_target_hardpoint(id, beam.target);
            if (hp >= 0 && static_cast<uint32_t>(hp) < combat.hardpoint_count(beam.target) &&
                !combat.hardpoint_destroyed(beam.target, static_cast<uint32_t>(hp))) beam.hardpoint = hp;
        }
        out.push_back(beam);
    }
}

uint32_t active_zap(const ab::AbilitySystem& a, ObjectId id) {
    if (!a.has_object(id) || !a.has_ability(id, ab::kLaserDefense)) return 0;
    const auto* rec = a.record(id, ab::kLaserDefense);
    return rec && rec->gui_name_crc && a.special_applied(id, rec->gui_name_crc) ? rec->gui_name_crc : 0;
}

}  // namespace alamo::sim
