#pragma once
#include <cstdint>
#include <span>

#include "alamo/tactical/combat/combat_data.hpp"
#include "alamo/tactical/geometry.hpp"

namespace alamo::tactical::abilities {

using combat::kNoObject;
using combat::ObjectId;

enum class AbilityEventKind : uint8_t {
    Activated,       // Set_Unit_Ability_Active(on) succeeded
    Deactivated,     // ... (off)
    Ready,           // signal 0x2c: recharge finished and Can_Activate passes
    Ended,           // signal 0x29: active phase expired / special effect removed
    Unhandled,       // type or special class without behaviour in this module (host / later work)
    TargetIssued,    // command 40/57 accepted for this user: attack order + pending ability
    PendingFired,    // the pending targeted ability applied (target in range)
    // Disable_Movement counter 0 -> 1. The host runs the first lock's split / adopt (0x3a8e50, MovementSystem::
    // split_from_formation, else the adopt) when no other share of the counter (script, landing) holds the unit.
    Immobilised,
    Released,        // ... 1 -> 0
    InterdictOn,     // radar map event Interdict_Activated (TRU1_GRAVITY_FIELD 1.2; radar entry: rad1 t06)
    InterdictOff,
    StealthOn,
    StealthBroken,
    StealthDetected,
    EffectOn,        // special ability applied (beam / particle visuals)
    Zap,             // laser defense destroyed a projectile (target = shooter of it)
    Redirected,      // Take_Damage listener cancelled a hit
    Blocked,
    // Last functioning ENGINE hardpoint went offline (movement: x Engines_Disabled_Speed_Modifier). `value` 1 = it was
    // destroyed (Locomotor_Set_Engines(destroyed = 1): EngineControl::destroy, permanent), 0 = disabled by the
    // station-upgrade copy (destroyed = 0, t < 0: EngineControl::disable(id, -1)) (legacy docs/re/HARDPOINT_DISABLED.md §9.1).
    EnginesOffline,
    SelfDamage,      // STIM_PACK self damage
    // An instant ability (0x3a3e20: FOW_REVEAL_PING, or one whose Spawned_Object_Type is no projectile) was used. The host
    // spawns the record's Spawned_Object_Type (record(id, type)->spawned_object_type) at `target`'s position (the user's
    // own when target = id) for the user's owner; the object then lives by its own type's behaviours.
    SpawnObject,
    // ---- OI abilities: host actions, in event order after the tick (the sim state is already changed) ----
    MoveOrder,      // move `id` to `point` (0x2a7b80: HUNT, JET_PACK, CONFUSE, BERSERKER, distract) - not an order cancel
    // stop `id` (0x426d50 / 0x39bcb0: DEPLOY, mines, melee holds); `value`: kStopPlain / kStopHold / kStopAdopt /
    // kStopLeave. `id` may be a TEAM container (kStopHold: the Hack / Repair release of a squad member's team).
    StopOrder,
    OwnerChanged,   // `id` now belongs to player `value` (Hack, Tactical_Bribe, convert): store / trees / movement
    Deployed,       // DEPLOY on (`value` 1) / off (0): the host's DeployedBehavior / model state
    MineTriggered,  // mine `id` (bound object, may be kNoObject) triggered at `point`: dies and detonates [M]
    Stunned,        // land stun of `id` (`value` frames; 0 = released): movement frozen while combat().stunned()
    // An ENGINE hardpoint of `id` was repaired to max (Set_System_Online online, 0x393980; no live-count check): the
    // host calls EngineControl::repair_online (online := 1, permanent := 0, timer := -1, signal 0x17 when they were
    // off). TURBO / SPOILER_LOCK stay off (legacy docs/re/HARDPOINT_DISABLED.md §9.1).
    EnginesOnline,
    // legacy docs/re/STATION_HANGARS_SOUND.md §1.1: remove `id` silently (Kill 0x391310 flag 1: no death clone / explosion /
    // survivors). Starbase_Upgrade_Ability: the upgrade object after its one service, whether or not the upgrade ran.
    RemoveSilently,
    // S8 t10 (LOB_SOLVER §3.5 "MARKER removal"): the Remote_Bomb toss 0x71a200 ran against `target` (after the spawn
    // attempt, whether or not a bomb spawned). When `target` is a ground-point MARKER (a Dummy_Barrage_Target) the host
    // kills it (0x391310(marker, 1): ordinary Destroy_Object). Not raised when the toss never happens (interrupted, null
    // target lookup, refused apply): the marker then stays.
    MarkerTossed,
    // s78l t05 (TACTICAL_COMBAT §5.4.1): Tactical_Bribe apply refused for too few credits - the "cannot" event (ability
    // +0x1b8); `id` the user, `target` the target. No conversion, no recharge [M: whether the order is consumed].
    BribeRefused,
    // cu8f t06 (CU8F_T04_T06_RE §3.1, LURE victim 0x62b270): `id` (a unit, or each live member of a lured team that is not
    // movement-locked) accepted the lure's ordered attack on `target` (the lure owner; the combat order is already
    // issued) and joins a new movement coordinator moving (type 3) toward it: the host runs an attack-move to `point` (the
    // owner's position) with `target` as the goal object, keeping the attack order.
    Lured,
    // TRU1 t03 (legacy docs/re/TRU1_GRAVITY_FIELD.md), presentation only: generator `id` came under base power (`value` 1: the
    // local player's SFXEvent_HUD_Gravity_Control_Generator_On, radar map event Interdict_Activated) or lost it (`value` 0:
    // ..._Off); unit `target` entered (`value` 1: attach the generator type's Gravity_Control_Field_Effect) or left (`value`
    // 0: remove it) generator `id`'s field.
    GravityFieldPower,
    GravitySlow,
    // r3g t02 (REMAINING_GAPS §5.2, DEPLOY_TROOPERS 0x591a90 state 5): trooper `id` of owner `target` is released from its
    // Owner_Attachment_Bone (0x392160) and its LANDING behaviour starts (the rope slide down, Rope Land); the host drops
    // the bone attachment. The trooper stays movement-locked until its landing ends (`value` = the frame its slide ends
    // and Rope Land starts; #57 t02: the clip's variant is drawn then, so the landing's end is not known yet).
    TrooperReleased,
    // mcx4 t13 (presentation; MCX4_T13_RE_ANSWERS "Tactical_Bribe_Ability.SFXEvent_Success family", 0x5b07c0): the bribe
    // was paid for and the target `target` is converted; `id` the user.
    BribeApplied,
    // #67 t02 (presentation; legacy docs/re/ABILITY_VISUALS.md §1.4, 0x592ae0 [H]): `id` was stealthed before this
    // detection scan and is not after it (`target` = the detector): SFX_Stealth_Reveal by name, 2D, any owner.
    StealthRevealed,
    Cancelled,  // signal 0x2b: nebula entry interrupted an active ability
};
// The last AbilityEventKind: the save reader accepts kinds up to it (keep it the enum's last entry).
inline constexpr AbilityEventKind kLastAbilityEventKind = AbilityEventKind::Cancelled;
// The enumerator's name ("Activated", "EffectOn", ...); "" out of range. Run coverage (#1666).
const char* ability_event_kind_name(AbilityEventKind k);

// StopOrder `value` (MOVEMENT §4.7.2 / §4.7.5): a plain stop; the stop-and-hold 0x3a9880 (leave every
// coordinator, then the adopt 0x39bcb0: one FormationClass ctor draw; DEPLOY 0x3a1ce0 since skai t19); a stop followed
// by the adopt only when no coordinator is left (no sender since skai t19).
inline constexpr int32_t kStopPlain = 0;
inline constexpr int32_t kStopHold = 1;
inline constexpr int32_t kStopAdopt = 2;
// cu8l t02 (A1_READINGS §28.9 "Stop"): the coordinator-system stop 0x4261f0 (INTERDICT / MISSILE_SHIELD with
// Disable_Movement): stop and leave every coordinator, no adopt (so the first lock that follows adopts: one draw).
inline constexpr int32_t kStopLeave = 3;

// vis1 t06 (ABILITY_PARTICLES §2-§4): one target visual a special's class ran (the target half of the activation
// presentation 0x48e4d0, or the stun apply's Stunned_Effect). Presentation only: never hashed, saved or read by the sim.
enum class AbilityVisualKind : uint8_t {
    TargetParticle,  // the special's Target_Particle_Effect on `target` (Force_Healing heal / harm, Force_Lightning, Hack, Repair)
    StunnedEffect,   // Stun_Ability's Stunned_Effect on `target` (each victim the wave stunned)
    Bribed,          // #1294 a Tactical_Bribe success on `target` (0x5b07c0): Bribed_Effect / Bribed_Effect_Small
};
struct AbilityVisualEvent {
    AbilityVisualKind kind = AbilityVisualKind::TargetParticle;
    uint32_t frame = 0;
    ObjectId owner = kNoObject;
    ObjectId target = kNoObject;
    uint32_t special = 0;  // AbilityData::specials index
    uint32_t serial = 0;   // 1, 2, ... in record order (the host's cursor; restarts with a new system)
};
// an EffectOn event (the activation presentation 0x48e4d0) as kept for the host after clear_events
// (AbilitySystem::activation_events). Presentation only.
struct AbilityActivation {
    uint32_t frame = 0;
    uint8_t type = 0;  // AbilityEvent::type (unit-ability type)
    ObjectId id = kNoObject;
    ObjectId target = kNoObject;
    uint32_t serial = 0;  // 1, 2, ... in event order (the host's cursor; restarts with a new system)
    // the AbilityData::specials index of the user's special the unit ability forwarded to (its light
    // effects); UINT32_MAX when none.
    uint32_t special = 0xFFFFFFFFu;
};
// r3h t01 (ABILITIES_HARDPOINTS §4.15): a clip the ability system starts on an object's model (Play_Animation 0x3a92f0 /
// ModelClass play 0x265560 calls of the special-ability classes), for the host's animation world. The variant is already
// resolved (the ability system made any synced 0xFFFF draw), so the host plays it without drawing. Taken by the host in
// the tick that made it (AbilitySystem::take_anim_plays); never hashed or saved.
inline constexpr int32_t kAbilityPlayDefaultIdle = -2;  // AbilityAnimPlay::type: the default idle (0x395920), index 0
struct AbilityAnimPlay {
    ObjectId id = kNoObject;
    int32_t type = -1;      // ModelAnimType id, or kAbilityPlayDefaultIdle (index 0, Loop_Idle_Anim_00, speed 1, blend 0)
    uint32_t variant = 0;
    uint8_t loop = 0;
    uint8_t direct = 0;     // ModelClass play called directly (Super_Laser): no lock test, no Berserker redirect
    // 1 = only when the primary clip is idle-like (0x27b5e0) or this same type, finished (Redirect_Blaster's
    // Idle_Blockblaster, 0x709c90); the host tests its own world.
    uint8_t only_from_idle = 0;
    float blend = 0.0f;     // seconds (0 = hard cut)
    float speed = 1.0f;
    uint32_t frame = 0;     // the sim frame of the play
};

// an applied special of an object (AbilitySystem::applied_specials).
struct AppliedSpecialView {
    uint32_t special = 0;  // AbilityData::specials index
    ObjectId target = kNoObject;
    std::span<const ObjectId> victims;  // the cast's victim list (Drain_Life...); valid until the next tick
    uint8_t phase = 0;                  // #1294 the class phase (Blast: 0 charging, 1 charged; Cable: its state 3 / 4 / 5)
    // #734 Earthquake / Telekinesis: the apply frame (the target behaviour's state 1 / 2 is `phase`); else the class counter
    // (#1294 Cable: its services in the state).
    uint32_t start_frame = 0;
};

struct AbilityEvent {
    AbilityEventKind kind = AbilityEventKind::Activated;
    uint8_t type = 0;  // unit-ability type (0 if not tied to one)
    ObjectId id = kNoObject;
    ObjectId target = kNoObject;
    uint32_t frame = 0;
    Vec3 point;         // OI abilities: MoveOrder / MineTriggered position
    int32_t value = 0;  // OI abilities: OwnerChanged owner, Deployed state, Stunned frames
};

}  // namespace alamo::tactical::abilities
