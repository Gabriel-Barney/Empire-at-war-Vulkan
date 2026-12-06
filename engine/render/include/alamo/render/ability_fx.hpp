// alamo_render_sim - vis1 t06 ability target / status particles (legacy docs/re/ABILITY_PARTICLES.md). Presentation only.
//
// Retail creates these as particle GameObjects attached to the target; the port draws them as render particles
// (ABILITY_VISUALS §6.4 decision, ABILITY_PARTICLES §10): SnapshotEffect entries the particle attachment syncs.
//   * state effects (Earthquake / Telekinesis dust while the special is applied on its target, Infection_Particle while
//     the victim's infection is active): listed every capture under attached_effect_key(target, percent);
//   * one-shots (Target_Particle_Effect of Force_Healing / Force_Lightning / Hack / Repair, Stun_Ability's Stunned_Effect):
//     each occurrence gets its own system (SnapshotEffect::fx_seq), listed until Particle_Lifetime_Frames have passed
//     (a type without a lifetime: while its target exists).
// vis1 t08 adds (no CRC change either):
//   * Projectile_Stun_Spawn_Effect (§3): a one-shot on each victim of a land stun detonation
//     (CombatSystem::stun_visual_events), at the status bone list, like Stunned_Effect;
//   * Drain_Effect_Name (§5): one lightning-only SnapshotBeam (kBeamDrain) per Drain_Life victim while the drain runs,
//     from Drain_Source_Bone_Name to Drain_Target_Bone_Name;
//   * Heal_Range_Blob_Material (§8): SnapshotJamming::heal_blobs, drawn by heal_range_blobs under a selected owner of the
//     local player;
//   * Base_Shield_Penetration_Particle (§6): a world-placed SimWorldEffect at the dome contact
//     (CombatSystem::base_shield_contact) while the unit straddles a hostile shield.
#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <span>

#include "alamo/render/jam_fx.hpp"
#include "alamo/render/sim_snapshot.hpp"

namespace alamo::sim {
class BattleReadView;
}
namespace alamo::objects {
class GameObjectTypes;
}
namespace alamo::tactical::abilities {
struct SpecialAbilityDesc;
}

namespace alamo::render {

// SnapshotEffect::percent of the state effects [port: free keys below kEffectLobChargeup 239].
inline constexpr uint8_t kEffectTargetState = 238;  // Earthquake / Telekinesis Target_Particle_Effect
inline constexpr uint8_t kEffectInfection = 237;    // Infection_Particle
inline constexpr uint8_t kEffectLeech = 236;        // #1294 Leech_Shields Leech_Effect
inline constexpr uint8_t kEffectBlastCharging = 235;  // #1294 Blast Charging_Effect
inline constexpr uint8_t kEffectBlastCharged = 234;   // #1294 Blast Charged_Effect

// One capture's ability visuals as plain data (apply_battle_ability_fx fills it from the battle).
struct AbilityFxInput {
    struct State {
        objects::ObjectId target = objects::kNoObjectId;
        uint8_t percent = kEffectTargetState;
        std::string particle;  // particle / GameObjectType name
        std::string bones;     // candidate bones, comma separated (first the model has, else the root)
    };
    struct OneShot {
        uint32_t frame = 0;
        objects::ObjectId target = objects::kNoObjectId;
        std::string particle;
        std::string bones;
        uint32_t lifetime = 0;  // Particle_Lifetime_Frames; 0 = while the target exists (one such per target and asset)
    };
    uint32_t frame = 0;  // battle frame of the capture
    std::vector<State> states;
    std::vector<OneShot> shots;  // new occurrences since the last capture
};

class AbilityFxTracker {
public:
    void reset();
    // Starts `in.shots`, drops one-shots whose lifetime ended or whose target left the snapshot, and appends the state
    // effects and the live one-shots to `snap` (asset: the particle type's model through `table`, else the name).
    void apply(const AbilityFxInput& in, SimSnapshot& snap, const SnapshotTypeTable* table);
    size_t live() const { return live_.size(); }

    // apply_battle_ability_fx: the serial of the last AbilitySystem::visual_events entry taken, and of the last
    // CombatSystem::stun_visual_events entry.
    uint32_t visual_serial = 0;
    uint32_t stun_serial = 0;

private:
    struct Live {
        uint32_t seq = 0;
        objects::ObjectId target = objects::kNoObjectId;
        std::string asset, bones;
        uint32_t start = 0, end = 0;  // end = UINT32_MAX: while the target exists
    };
    std::vector<Live> live_;
    uint32_t next_seq_ = 1;
};

// vis1 t08 (§8): the Force_Healing range blobs of `frame` to draw: a square of side 2 x Heal_Range centred on the owner,
// only for owners in `selected` (ascending ids) that `local_player` owns and that are drawable (not dying, contained,
// a corpse or faded out). Colour Blob_Color with alpha 1 (0x6fc3d0); ascending owner id.
std::vector<JamBlob> heal_range_blobs(const InterpolatedFrame& frame, std::span<const uint32_t> selected, int32_t local_player);
// The world effect key of a unit's shield penetration particle (SimWorldEffect::key).
inline uint64_t shield_penetration_key(objects::ObjectId id) { return (static_cast<uint64_t>(static_cast<uint32_t>(id)) << 8) | 0x02u; }
// #76 t08 (TRU1_A_RE_ANSWERS A2 step 3 [H]): the penetration particle's angles = those of the dome hit normal (0x20acd0:
// yaw = atan2(ny, nx) in [0, 360), 0 when nx = ny = 0; pitch = -atan2(nz, |n.xy|), 0 when nz = nx = 0; roll 0) with
// pitch + 90: rotation_deg = (0, pitch + 90, yaw), for terrain::placement_transform. Its up axis then lies along n.
void shield_penetration_pose(Vec3 normal, float (&rotation_deg)[3]);

// #734 the EARTHQUAKE_TARGET / TELEKINESIS_TARGET pose of the target (RE comment on #734). Retail moves the target's sim
// position (0x3a8f90) and orientation (0x3a8710); [port] the port adds it to the drawn snapshot object only:
//   * the earthquake hops draw from the synced stream 0x140a13e24, so moving the sim would move every later draw (a
//     flag-gated tier-2 change, docs/SIMULATION.md); here a hash of (target, hop) stands in for the draw;
//   * the sim keeps no ramp-out state (state 3 of either behaviour): the drawn pose ends with the effect.
// GameConstants values; the defaults are FoC's ([L] the retail ctor defaults are not traced).
struct TargetPoseConstants {
    float earthquake_shake_speed = 1.0f;                // Earthquake_Shake_Speed: hop length in frames at full intensity
    float earthquake_shake_magnitude[3] = {0.0f, 0.0f, 0.7f};  // Earthquake_Shake_Magnitude: per-axis hop range
    float telekinesis_hover_height = 22.0f;             // Telekinesis_Hover_Height
    float telekinesis_max_bob_height = 3.0f;            // Telekinesis_Max_Bob_Height
    float telekinesis_max_wobble_angle = 5.0f;          // Telekinesis_Max_Wobble_Angle (degrees)
    float telekinesis_wobble_cycle_time = 1.5f;         // Telekinesis_Wobble_Cycle_Time (seconds)
    float telekinesis_wobble_fade_time = 1.0f;          // Telekinesis_Wobble_Fade_Time (seconds)
};
struct TargetPose {
    Vec3 offset{};       // added to the position
    float roll = 0.0f;   // radians, added to SnapshotObject::roll / pitch
    float pitch = 0.0f;
};
// Earthquake (0x633730 [H]): intensity s ramps 0 -> 1 over `transition` seconds from the apply frame `start`. Each hop lasts
// round(Earthquake_Shake_Speed / max(s, 0.2)) frames (at least 1, s taken at the hop's start); its target is
// M_c x s x u per axis, u in [-1, 1]; between hops the offset lerps from the previous target to the next.
TargetPose earthquake_pose(const TargetPoseConstants& c, float transition, objects::ObjectId target, uint32_t start,
                           uint32_t frame, uint32_t fps);
// Telekinesis (0x63f210 / 0x63f730 [H]): `phase` 1 lifts by s x Telekinesis_Hover_Height (s over `transition` seconds);
// phase 2, from the frame s reached 1 ([port] start + ceil(transition x fps)), hovers at Hover_Height + sin(2 pi p) x
// Max_Bob_Height and tilts cos / sin(2 pi p) x Max_Wobble_Angle x fade, p = elapsed / Wobble_Cycle_Time, fade = elapsed /
// Wobble_Fade_Time up to 1. [M] retail's two tilt angles (+0x34, +0x38) are taken as roll and pitch.
TargetPose telekinesis_pose(const TargetPoseConstants& c, float transition, uint8_t phase, uint32_t start, uint32_t frame,
                            uint32_t fps);

#ifdef ALAMO_SIM_HAVE_BATTLES
// #734: adds earthquake_pose / telekinesis_pose to every drawn target of an applied Earthquake / Telekinesis special
// (after the battle state; presentation only).
void apply_battle_target_poses(const sim::BattleReadView& battle, const TargetPoseConstants& c, SimSnapshot& snap);
// The state effects one applied special lists on its target (none without a target): Earthquake / Telekinesis
// Target_Particle_Effect at its bone candidates (§2.2); #1294 Leech_Shields Leech_Effect (0x7177a0 attaches it to the
// victim with 0x38d580 while the leech runs, 0x717c70 destroys it [H]; [port] at the root: 0x38d580's standard attach-bone
// list DAT_140b271e0 is not traced).
void special_target_states(const tactical::abilities::SpecialAbilityDesc& d, objects::ObjectId target,
                           std::vector<AbilityFxInput::State>& out);
// The state effects one applied special lists on its owner: #1294 Blast's Charging_Effect while it charges (phase 0,
// 0x71c0b0), its Charged_Effect once charged (phase 1, 0x71c190), attached with 0x38d580 [H] ([port] at the root).
void special_owner_states(const tactical::abilities::SpecialAbilityDesc& d, objects::ObjectId owner, uint8_t phase,
                          std::vector<AbilityFxInput::State>& out);
// The particle and bone candidates of one ability visual event of kind `kind` (AbilityVisualKind): TargetParticle
// the special's Target_Particle_Effect at its bones (§2), StunnedEffect Stunned_Effect at `status_bones` (§4), #1294
// Bribed the Tactical_Bribe Bribed_Effect_Small at the root (0x5b07c0 attaches it with 0x38d580 [H]; [port] that call's
// attach-bone list is not traced, and Bribed_Effect, the standalone credit model, is not drawn yet).
// #1294 (0x6fd880 [H]): Force_Lightning's bolts show while the caster plays FL_Attack (anim type 0x28) from the clip
// frame Start_Lightning_Frame_Number on (`clip_frame` = AbilitySystem::anim_clip_frame; retail 0x395550 <= the row).
bool force_lightning_shows(int32_t anim_type, float clip_frame, float start_frame);
void visual_particle(uint8_t kind, const tactical::abilities::SpecialAbilityDesc& d, std::string_view status_bones,
                     std::string& particle, std::string& bones);
// Fills the input from the battle (const reads between ticks): applied Earthquake / Telekinesis specials, active
// infections (Infection_Particle of the first special that names one [port]: the victim keeps no infector type),
// the abilities' visual events after tracker.visual_serial (a particle name that is no object type: none, as retail's
// unknown type); then tracker.apply. `status_bones` = GameConstants
// Object_Visual_Status_Particle_Attach_Bone_Names (stun / infection placement); `types` gives Particle_Lifetime_Frames.
void apply_battle_ability_fx(const sim::BattleReadView& battle, AbilityFxTracker& tracker, std::string_view status_bones,
                             const objects::GameObjectTypes* types, SimSnapshot& snap, const SnapshotTypeTable* table);
#endif

}  // namespace alamo::render
