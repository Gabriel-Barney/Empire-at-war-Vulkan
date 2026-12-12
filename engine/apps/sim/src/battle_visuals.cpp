#include "alamo/sim/battle_read_view.hpp"
#include "alamo/sim/tactical_battle.hpp"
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
        if (out.max_health > 0) out.health = combat.health(id);
    }
    return out;
}

ObjectLook LiveBattleReadView::object_look(ObjectId id) const {
    auto out = combat_look(b_->combat(), id, frame());
    const auto& a = b_->abilities();
    if (!a.has_object(id)) return out;
    out.bribed = a.bribed(id);
    a.active_ability_bits(id, out.ability_bits);
    out.stealth_applied = a.is_stealthed(id, frame());
    for (const uint8_t type : {ab::kStealth, ab::kForceCloak}) {
        const auto* rec = a.has_ability(id, type) ? a.record(id, type) : nullptr;
        if (!rec) continue;
        if (a.special_applied(id, rec->gui_name_crc)) out.stealth_applied = true;
        else if (a.is_active(id, type)) out.stealth_broken = true;
    }
    return out;
}

void LiveBattleReadView::weakness_marks(std::vector<ObjectId>& out) const { b_->abilities().weakness_marks(out); }

std::string_view LiveBattleReadView::ability_particle(ObjectId id, uint8_t type) const {
    const auto* rec = b_->abilities().record(id, type);
    return rec ? std::string_view(rec->particle_effect) : std::string_view{};
}

bool LiveBattleReadView::turret_pose(ObjectId id, uint32_t hp, float& pitch, float& yaw) const {
    return b_->combat().hardpoint_turret_pose(id, hp, pitch, yaw);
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

void LiveBattleReadView::beam_inputs(ObjectId id, std::vector<BeamInput>& out) const {
    collect_beams(b_->abilities(), b_->combat(), id, out);
}

uint32_t active_zap(const ab::AbilitySystem& a, ObjectId id) {
    if (!a.has_object(id) || !a.has_ability(id, ab::kLaserDefense)) return 0;
    const auto* rec = a.record(id, ab::kLaserDefense);
    return rec && rec->gui_name_crc && a.special_applied(id, rec->gui_name_crc) ? rec->gui_name_crc : 0;
}

uint32_t LiveBattleReadView::zap_source(ObjectId id) const { return active_zap(b_->abilities(), id); }

JammerLook LiveBattleReadView::jammer(ObjectId id) const {
    JammerLook out;
    out.jammed = b_->combat().has_unit(id) && b_->combat().is_jammed(id, frame());
    if (b_->abilities().has_object(id)) {
        out.stealthed = b_->abilities().is_stealthed(id, frame());
        out.special = b_->abilities().jamming_special(id, out.radius);
    }
    return out;
}

VisualEvents LiveBattleReadView::visual_events() const {
    const auto& a = b_->abilities();
    const auto& cfg = a.config();
    return {cfg.fps, cfg.earthquake_transition_time, cfg.telekinesis_transition_time, a.visual_events(), b_->combat().stun_visual_events()};
}

void LiveBattleReadView::applied_specials(ObjectId id, std::vector<ab::AppliedSpecialView>& out) const {
    b_->abilities().applied_specials(id, out);
}

EffectLook LiveBattleReadView::effect_look(ObjectId id, std::vector<ab::AppliedSpecialView>& applied) const {
    const auto& a = b_->abilities();
    const auto& combat = b_->combat();
    EffectLook out;
    a.applied_specials(id, applied);
    if (!applied.empty()) {
        out.animation = a.anim_type_at(id, frame());
        out.clip_frame = a.anim_clip_frame(id, frame());
    }
    if (combat.has_unit(id)) {
        out.infected = combat.infection_attached(id) && combat.infection_suspend_count(id) == 0;
        out.contact = combat.base_shield_straddled(id) != tactical::combat::kNoObject &&
                      combat.base_shield_contact(id, out.point, out.normal);
    }
    return out;
}

ObjectId LiveBattleReadView::special_actor(ObjectId id, uint32_t special) const {
    return b_->abilities().special_actor(id, special);
}

}  // namespace alamo::sim
