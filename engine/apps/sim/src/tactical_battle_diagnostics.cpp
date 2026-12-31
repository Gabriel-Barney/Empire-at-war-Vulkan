#include "battle_hooks.hpp"
#include "tactical_battle_internal.hpp"
#include "alamo/core/frames.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/galactic_rules.hpp"
#include "alamo/tactical/combat/combat_system.hpp"

namespace alamo::sim {

bool TacticalBattle::test_attack_idle(objects::ObjectId id, bool arg, SimRng& rng) {
    if (!hooks_ || !hooks_->world() || !hooks_->world()->contains(id)) return false;
    hooks_->attack_idle(id, arg, frame_, rng);
    return true;
}

bool TacticalBattle::test_crush(objects::ObjectId crusher, objects::ObjectId victim) {
    if (!unit_by_id(crusher) || !combat_->alive(victim)) return false;
    events_.oi_crush.push_back(mv::CrushEvent{crusher, victim});
    oi_apply_crush(frame_);
    return true;
}

bool TacticalBattle::test_play_clip(objects::ObjectId id, int32_t clip_type) {
    if (!hooks_ || !hooks_->world() || !hooks_->world()->contains(id)) return false;
    anim::PlayRequest r;
    r.type = clip_type;
    r.index = 0;
    r.loop = true;
    return hooks_->world()->play(id, r, nullptr, hooks_->global_frame()) == anim::PlayResult::Played;
}

// ---- reporting / CRC ----------------------------------------------------------------------------------------------

bool TacticalBattle::unit_attitude(objects::ObjectId id, float& roll_rad, float& pitch_rad) const {
    float r = 0.0f, p = 0.0f;
    bool ok = movement_ && movement_->attitude(id, r, p);
    if (const SpinWreck* w = spin_wreck(id)) {  // #357: a spin-away wreck's simulated roll / pitch
        r = w->roll;
        p = w->pitch;
        ok = true;
    }
    constexpr float kDegToRad = 0.017453292f;  // FIGHTER_FLYING §1.1 k
    roll_rad = r * kDegToRad;
    pitch_rad = p * kDegToRad;
    if (!ok && hit_particle_pitch(id, pitch_rad)) {  // #733: a hit particle turned to its hit normal
        roll_rad = 0.0f;
        return true;
    }
    return ok;
}

bool TacticalBattle::map_placement_pose(objects::ObjectId id, MapPlacementPose& out) const {
    const auto it = std::lower_bound(map_state_.map_poses.begin(), map_state_.map_poses.end(), id, [](const MapPose& e, objects::ObjectId v) { return e.id < v; });
    if (it == map_state_.map_poses.end() || it->id != id) return false;
    out.tilt_x = it->tilt_x;
    out.tilt_y = it->tilt_y;
    out.alt = it->alt;
    out.spawn_health = it->spawn_health;
    return true;
}

std::string TacticalBattle::faction_name(int32_t p) const {
    if (p < 0 || static_cast<size_t>(p) >= galaxy_->players().size()) return "-";
    const uint32_t f = galaxy_->players()[static_cast<size_t>(p)].faction;
    return f < galaxy_->rules().factions.size() ? galaxy_->rules().factions[f].name : "?";
}

TacticalConclusion TacticalBattle::conclusion() const {
    TacticalConclusion end{frame_, std::nullopt, result_.victory, result_.starbase_destroyed};
    if (result_.winner >= 0 && static_cast<size_t>(result_.winner) < galaxy_->players().size())
        end.winner = faction_name(result_.winner);
    return end;
}

std::string TacticalBattle::summary(const TacticalConclusion& end) const {
    return std::string(space_ ? "space" : "land") + " battle " + req_.map + ": " + std::to_string(end.frames) + " frames, " +
           std::to_string(stats_.spawned) + " spawned (" + std::to_string(stats_.reinforcements) + " reinforcements), " +
           std::to_string(stats_.deaths) + " deaths, " + std::to_string(combat_ ? combat_->stats().scans : 0) + " scans, " + std::to_string(stats_.shots) + " shots / " + std::to_string(stats_.hits) +
           " hits, " + std::to_string(stats_.hardpoints_destroyed) + " hardpoints destroyed, " + std::to_string(stats_.activations) +
           " ability activations, " + std::to_string(stats_.particles) + " particle objects, " + std::to_string(stats_.props + stats_.death_clones) +
           " props/clones, winner " + end.winner.value_or("-") + ", victory " + end.victory_name() + ", retreated " +
           faction_name(result_.retreated) + ", galactic losses " + std::to_string(result_.destroyed.size()) +
           (end.starbase_lost ? " + starbase" : "") +
           (skirmish_land() ? ", skirmish base " + std::to_string(stats_.skirmish_prebuilt) + " pre-built of " + std::to_string(stats_.skirmish_pads) +
                                  " pads, " + std::to_string(stats_.pad_builds) + " structures started"
                            : std::string());
}

}  // namespace alamo::sim
