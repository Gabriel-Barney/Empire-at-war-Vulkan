#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/abilities/countdown.hpp"
#include "alamo/tactical/combat/combat_system.hpp"

namespace alamo {
class StateHasher;
class CrcRegistry;
class ByteWriter;
class ByteReader;
}  // namespace alamo

namespace alamo::tactical::abilities {

using combat::kNoObject;
using combat::ObjectId;

struct AbilityConfig {
    GameMode mode = GameMode::Space;
    bool skirmish = true;                       // Skirmish_Automatic styles; black-market gate passes
    uint32_t fps = combat::kDefaultFps;
    float nebula_ability_disable_time = 5.0f;   // GameConstants Nebula_Ability_Disable_Time
    float force_ability_disable_time = 0.0f;    // Force_Ability_Disable_Time
    float ion_storm_shield_disable_time = 5.0f; // Ion_Storm_Shield_Disable_Time
    int32_t max_remote_bombs_per_player = 20;   // Max_Remote_Bombs_Per_Player (GC +0x12138; FoC 20)
    // trl2 t03 (TACTICAL_GAPS §2.3.4): the EARTHQUAKE_TARGET / TELEKINESIS_TARGET ramp-in time in seconds, GameConstants
    // Earthquake_Transition_Time (+0x2d8, FoC 2.0) / Telekinesis_Transition_Time (+0x2c4, FoC 0.75); no damage before it.
    float earthquake_transition_time = 2.0f;
    float telekinesis_transition_time = 0.75f;
    float stealth_detection_time = 0.0f;        // GameConstants +0x12094 (not in vanilla XML) [L]
    float stealth_fire_fade = 0.3f;             // break on firing (0x3a06a0)
    uint64_t corvette_category = 0;             // CategoryMask bit of "Corvette" (tractor x2 rule)
    bool abilities_enabled = true;              // global abilities-off flag (0x37c270)
};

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
    // Fog follow-up: FOW_REVEAL_PING activated (legacy docs/re/FOG_OF_WAR.md §3.3). The host spawns the record's
    // Spawned_Object_Type (record(id, type)->spawned_object_type) at `target`'s position (the user's own when
    // target = id) for the user's owner; the spawned object reveals through its own REVEAL behaviour [M].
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
};
// The last AbilityEventKind: the save reader accepts kinds up to it (keep it the enum's last entry).
inline constexpr AbilityEventKind kLastAbilityEventKind = AbilityEventKind::StealthRevealed;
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

// OI abilities: an object the host creates for an ability AFTER the tick, in request order (each consumes an object
// id; objects are never created inside the combat tick). Draws that pick positions are made in the tick.
enum class SpawnPurpose : uint8_t {
    InstantEffect,  // 0x3a3e20 Spawned_Object_Type that is not a known projectile (it detonates / acts on its own) [M]
    Mine,           // Proximity_Mines Mine_Type: bind_spawn() makes it a mine (trigger radius, arm frame)
    Wingman,        // REPLENISH_WINGMEN member of `container`
    Troopers,       // DEPLOY_TROOPERS member i of Spawned_Object_Type at Owner_Attachment_Bone i (REMAINING_GAPS §5.2)
    // Vehicle_Thief: the victim's capture variant, owner = the victim's owner. s78n t12 (HERO_CLASH §8.4.3): the host
    // kills the victim after a successful spawn and boards the thief into the variant; without a variant type the
    // thief boards the victim itself (no spawn, no kill).
    CaptureVariant,
    Summon,         // Summon / Spawn / Buzz_Droids / Radioactive Object_Type after its delay
    BarrageTarget,  // BARRAGE Dummy_Barrage_Target owned by the shooter's first enemy (the host issues the attack)
    // Starbase_Upgrade_Ability service (0x70ec20 -> Do_Starbase_Upgrade 0x70f070, legacy docs/re/STATION_HANGARS_SOUND.md §1.2):
    // `source` = the station S to replace, `target` = the upgrade object, `object_type` = -1 (the host resolves S's
    // Next_Level_Base; none -> no upgrade), position / facing / owner = S's. Emitted before the RemoveSilently event
    // of the upgrade object. Host order (§1.6): spawn S' -> hangar::complete_station_upgrade (hardpoint copy by index,
    // +0x3CB spawn flag copy, S dropped from the hangar) -> move S's contents to S' in list order (the upgrade object
    // included) -> per player (index order) selection and control groups -> tech +1 for the upgrade object's owner,
    // then for every ally (player order), each with its tactical production builder id S -> S' -> remove S silently
    // -> 2D announcement (own / ally / enemy) -> remove the upgrade object silently. Hull, shields, cooldowns and
    // hangar counts are not carried over.
    StationUpgrade,
    // cu8f t06 (CU8F_T04_T06_RE §3.1, LURE activate 0x62b190 -> 0x62af80): the LURE record's Particle_Effect at the owner
    // (position, facing, owner's player), once per team: for an owner outside a team or the first member of its team.
    // `object_type` -1 (the host resolves record(source, LURE)->particle_effect); bind_spawn() records the object, and
    // the LURE deactivation (or the owner's death [port]) raises RemoveSilently for it.
    LureEffect,
    // mcx4 t06 (Spawn_Ability update 0x71e290, MCX4_RE_ANSWERS_TACTICAL §14): the bomber `object_type` for the owner at
    // `position` (the user's Spawn_Bone_Name, or its position), facing the user's; the host calls bind_spawn, and the
    // ability then orders it to move to and attack `target`, and detonates it when it stops.
    Bomber,
};
struct SpawnRequest {
    uint32_t serial = 0;
    SpawnPurpose purpose = SpawnPurpose::InstantEffect;
    int32_t object_type = -1;  // host TypeIndex (-1: the host resolves it from the record / ability)
    Vec3 position, facing{1.0f, 0.0f, 0.0f};
    int32_t owner = -1;
    ObjectId source = kNoObject;  // the user
    ObjectId target = kNoObject;  // the victim (capture variant) / the container (wingman)
    uint8_t ability_type = 0;
    float fuse_seconds = -1.0f;   // BOMB countdown for spawned bombs
    // Troopers (REMAINING_GAPS §5.2): index into the record's Owner_Attachment_Bone list. The host spawns `object_type`
    // at `position` (the bone) with the owner's facing, runs locomotor vf +0x200, plays anim 0x5f (0 when missing),
    // attaches it at that bone of `source` (0x38d320), sets obj +0x3a2 |= 2, then calls bind_spawn (trooper list).
    int32_t bone = -1;
    // Troopers: the deploying unit's squad number (one squad per DEPLOY_TROOPERS spawn, CU8F_T04_T06_RE §3.2).
    int32_t squad = -1;
    // LureEffect: the lure was deactivated before the host bound the effect. The original creates the effect
    // inside the activation, so its deactivation always kills it; here the object exists only after this tick's host
    // pass, so bind_spawn refuses a cancelled request and the host removes the new object silently (it keeps its id).
    bool cancelled = false;
};

// s78n t02 (TACTICAL_COMBAT §5.4.4 item 1, 0x404450): one member of a land squad container for the joint box - its
// formation slot offset (container frame: `along` its facing, `side` across; pack +0x114 / +0x118) and its footprint
// half-extents (0x396850: Custom_Hard_X/YExtent x Scale_Factor, model-box fallback).
struct SquadSlot {
    float along = 0.0f, side = 0.0f, hx = 0.0f, hy = 0.0f;
};
// The joint box 0x404450: [min x, max x] x [min y, max y] starts at (0, 0, 0, 0) (the container's own point) and grows to
// hold every slot +/- its half-extents; half-extent = half the span + `jiggle` (the container type's MaxJiggleDistance).
void squad_joint_half_extents(std::span<const SquadSlot> slots, float jiggle, float& hx, float& hy);

// OI abilities: host queries (all optional; unset ones use the documented fallbacks). Called from the serial tick
// phases; they must not create or remove objects.
struct AbilityHost {
    // FOW_Point_Test / FOW_Object_Hidden for `player` with `force` (fallback: nothing fogged / hidden).
    std::function<bool(int32_t player, Vec3 p, bool force)> point_fogged;
    std::function<bool(int32_t player, ObjectId id, bool force)> object_hidden;
    // The mode's map rectangle (vf +0x1f8, else the playable box 0x2cea10); fallback: the units' bounding box.
    std::function<bool(Vec3& lo, Vec3& hi)> map_rect;
    std::function<bool(ObjectId id)> moving;     // locomotor moving (fallback: position changed since last tick)
    // #1820 (HUNT 0x628b40): the locomotor's own idle state, FighterIdle 0x1c or WalkStopped 0x16. A fighter in it still
    // flies, so `moving` alone never lets it hunt. Unset = never.
    std::function<bool(ObjectId id)> idling;
    // #44 t04 (R3G_ANIM_TIMED_RE §2 step 1, MOVEMENT §5.3 vf +0x1b0): turning in place (a Walk start / arrival turn, a
    // container's final-facing turn) at speed 0; unset = never turning
    std::function<bool(ObjectId id)> turning;
    // #44 t03 (CableAttackAbility state 3, 0x6f3180 read 2026-11-23 [H]): the cable user's locomotor is circling (state 0x26,
    // FlyCircling); a user without a locomotor of its own answers true. Unset = always circling.
    std::function<bool(ObjectId id)> circling;
    std::function<float(float x, float y)> ground_height;  // terrain z for mines (fallback: the point's z)
    // Battlefield_Modifier list +0x1f8 (TacticalBattle::fog_add_reveal_multiplier / fog_remove_reveal_modifier).
    std::function<void(int32_t player, int32_t category, uint64_t source, float multiplier)> fow_reveal_add;
    std::function<void(int32_t player, uint64_t source)> fow_reveal_remove;
    // tru3 t05 (Garrison_Upgrade_Ability apply 0x6ffc60 / remove 0x6ffe30): append `types` (list order) to `player`'s
    // skirmish garrison list (add), or erase the first occurrence of each (remove). Unset: no effect.
    std::function<void(int32_t player, const std::vector<int32_t>& types, bool add)> garrison_types;
    // ---- REMAINING_GAPS §5 ----
    // §5.1: the first occupant of `vehicle`'s container list (obj +0xf8 -> list +0x20), kNoObject when empty. Unset:
    // no occupant (EJECT_VEHICLE_THIEF does nothing).
    std::function<ObjectId(ObjectId vehicle)> first_occupant;
    // §5.2: the member types (host TypeIndex, list order) of `type`'s Company_Units (+0x958), else Squadron_Units
    // (+0x978); false when it has neither (DEPLOY_TROOPERS fails, state 10). Unset: [port] `type` is its own single
    // member.
    std::function<bool(int32_t type, std::vector<int32_t>& members)> company_members;
    // §5.2: world position of bone `bone` of `owner`'s RENDER model (0x12d2a0 / 0x12d2c0): > 0 found (writes `pos`),
    // 0 the model lacks the bone (skipped), < 0 no model (DEPLOY_TROOPERS fails, state 10). Unset: [port] every bone
    // is found at the owner's position.
    std::function<int(ObjectId owner, std::string_view bone, Vec3& pos)> bone_position;
    // Starbase_Upgrade_Ability (legacy docs/re/STATION_HANGARS_SOUND.md §1.2 step 1): the parent container (obj +0x2b0) of an upgrade
    // object that is not itself a station, kNoObject when none (no upgrade). Unset: [port] the object's team container,
    // else the lowest-id live DUMMY_STAR_BASE unit (UnitDesc::repairs_hardpoints) of the same owner.
    std::function<ObjectId(ObjectId upgrade)> upgrade_container;
    // DEPLOY_SQUAD (75) with the hangar module (legacy docs/re/STATION_HANGARS_SOUND.md §2.5, ABILITIES_HARDPOINTS §2.4 / §2.5):
    // gate = the carrier's SPAWN_SQUADRON state is 4 (hangar::HangarSystem::deploy_ready); handler = reset it and set
    // its next-ready frame (hangar::HangarSystem::deploy_squad(id, frame, Recharge_Seconds)), then the recharge starts.
    // Unset: [port] no state gate, and the generic countdown path (Unhandled event) as before.
    std::function<bool(ObjectId carrier)> squadron_deploy_ready;
    std::function<void(ObjectId carrier, uint32_t frame, float recharge_seconds)> squadron_deploy;
    // FIGHTER_FLYING §6.5: Cable_Ability start (CableAttackAbilityClass 0x6f34d0): after the recharge starts, the user
    // (a unit or its team container) starts circling the cable target between Activation_Min_Range and
    // Activation_Max_Range of the ability record (the host: MovementSystem::start_circling). Unset: no circling.
    std::function<void(ObjectId user, ObjectId target, float r_min, float r_max)> cable_attack;
    // #266 (0x6f3180 state 4 [H]): at Drop + Pull, before the wrapping, the cable calls the user's locomotor vf +0x280
    // (Stop_Circling: the host's MovementSystem::stop_circling; a team container: its members). Unset: nothing.
    std::function<void(ObjectId user)> cable_stop_circling;
    // OI t03 (ABILITIES_HARDPOINTS §4.13 [port]): frame count and fps of animation `anim_type` (a ModelAnimType id; < 0:
    // the XML name `anim_name`, e.g. an Attack_Animation / Toss_Anim value) of `id`'s sim model, variant `variant`.
    // Static model data only, never a playing clock. False when the object has no model or the model lacks the clip.
    // Unset: no clips (every animation-driven timing uses its fixed fallback).
    std::function<bool(ObjectId id, int32_t anim_type, std::string_view anim_name, uint32_t variant, uint32_t& frame_count,
                       float& fps)>
        anim_clip;
    // r3h t03 (ABILITIES_HARDPOINTS §4.15): the number of variants of animation `anim_type` on `id`'s sim model (the same
    // static model data as anim_clip; 0 = no clip). A 0xFFFF play draws one synced Get_Int(0, n - 1) when n >= 2. Unset:
    // [port] one variant when anim_clip finds variant 0 (no draw).
    std::function<uint32_t(ObjectId id, int32_t anim_type)> anim_variants;
    // OI follow-up t01 (§4.14): the ModelAnimType id of an XML animation name (-1 unknown). Unset: names never resolve
    // (the melee / grenade animations leave no record).
    std::function<int32_t(std::string_view anim_name)> anim_type;
    // OI follow-up t01 (§4.14): the type sets Attack_Animation_Is_Overlay (weapon shots play Attack in the overlay slot,
    // which no gate reads). Unset: every weapon shot counts as an overlay (no record).
    std::function<bool(ObjectId id)> attack_overlay;
    // OI follow-up t03 (A1_READINGS §28.9): the shares of the obj +0x3a8 movement lock this system does not hold (script
    // Lock_Current_Orders) or the locomotor's forced-move term (a Divert / unload-exit path). Unset: none.
    std::function<bool(ObjectId id)> movement_locked;
    // S8 t06 (LOB_SOLVER §3.5, L1_S4_REMAINING §3.5 garrison fire): the garrison host (obj +0x2b0) of a garrisoned unit,
    // kNoObject when not inside. Unset: [port] a garrisoned unit (combat kUnitGarrisoned) is its own container.
    std::function<ObjectId(ObjectId unit)> garrison_holder;
    // The garrison host's position and its gun bones (Num_Garrison_Guns FP_0<i>_ALT<a> of the current ALT state) in the
    // host's current pose: world position and x-axis yaw (LOB_SOLVER §5.1 "Garrison pick inputs"), bone order;
    // false / empty = none. Unset: none (the thrower's own Spawn_Bone is used).
    std::function<bool(ObjectId holder, Vec3& holder_pos, std::vector<combat::GarrisonFireBone>& bones)> garrison_fire_bones;
    // S8 t11 (MOVEMENT §3.2 "Deploy states", AI_TACTICAL §7.3.3 item 3): DEPLOY's 0x3a1ce0 -> 0x391260 -> the Walk
    // locomotor's Deploy(on) (vf +0x118). True when the request changed the locomotor's deploy state. Set: the host owns the
    // deploy state and reports every change with set_deploy_state() (DEPLOY Is_Active = Walk state 0x19); unset: [port] the
    // deploy is instant (Is_Active follows the request).
    std::function<bool(ObjectId id, bool on, uint32_t frame)> deploy;
    // mdu1 t01 (SKAI_T19_MDU_DEPLOY_BLOCK Q1 steps 2-3): DEPLOY's stop-and-hold applied at once, inside the activation call
    // and before `deploy` - `id` leaves every coordinator (its formation and land attack block stay behind) and is adopted.
    // The toggle 0x3a4070 (HUNT, LURE, ...) holds the same way, before an order of the same tick moves the unit (#1820).
    // True when the host did it. Unset or false: the StopOrder event (kStopHold) carries it to the host after the pass.
    std::function<bool(ObjectId id, uint32_t frame)> stop_hold_now;
    // S8 t10 (LOB_SOLVER §3.5 "Facing at apply"): 0x3a8710 - snap `id`'s yaw to `yaw_deg` at once (no turn rate; roll and
    // pitch 0). Unset: [port] the facing is not changed.
    std::function<void(ObjectId id, float yaw_deg)> snap_yaw;
    // mcx4 t23 (MCX4_T10_RE_ANSWERS §12a): Redirect_Blaster's Turn_To_Face_Unblockable_Shots - a facing order to the
    // victim's locomotor (behaviour 1, vf +0x218) toward the level unit vector `dir`. Unset: the order is not given.
    std::function<void(ObjectId id, Vec3 dir)> face_direction;
    // `id`'s current primary clip type (0x3956a0) in the host's animation world, -1 none / unknown. Unset: -1.
    std::function<int32_t(ObjectId id)> primary_clip;
    // mcx4 (MCX4_T10_RE_ANSWERS §15, 0x3a8f90): put `id` at `pos` at once (a buzz-droid cloud's chase step). The ability
    // system also moves the combat position. Unset: only the combat position moves.
    std::function<void(ObjectId id, Vec3 pos)> place;
    // s78l t05 (TACTICAL_COMBAT §5.4.1, Tactical_Bribe 0x5b0ec0 / 0x5b07c0): the current battle's planet is corrupted
    // (0x28a890 -> +0xb8 -> +0x2f4 != -1 [M]). Unset: uncorrupted (Bribe_Modifier_On_Uncorrupted_Planets).
    std::function<bool()> battle_planet_corrupted;
    // The bribe payment: false when `player`'s credits (player +0x70) are below `cost` (nothing changes), else deducts
    // `cost` and returns true. Unset: [port] bribes are free.
    std::function<bool(int32_t player, float cost)> pay_credits;
    // s78m t08 (TACTICAL_COMBAT §5.4.2 step 5 and "Where P_T is"): `container` is a land squad team container (TEAM with
    // a LAND_TEAM_CONTAINER locomotor: vf +0x230 true, moving or not): writes its position (the one movement uses) and
    // returns true. Unset / false: [port] Tactical_Bribe's container test (R + 10) is skipped and the member alone counts.
    std::function<bool(ObjectId container, Vec3& pos)> land_squad_container;
    // s78m t05 (TACTICAL_COMBAT §5.4.3 item 4, AI_TACTICAL §7.5.1): 0x39a230 - player `b` is allied with player `a`
    // (relation a -> b == 0: own player included, a neutral relation 2 is not). Read by the Combat_Bonus accept. Unset:
    // [port] not enemies in the combat relation table (`allied`).
    std::function<bool(int32_t a, int32_t b)> allied_players;
    // s78n t05 (HERO_CLASH §7, TACTICAL_COMBAT §5.4.3 item 1; 0x395c10 step 6): `id` is a build pad whose
    // under-construction or finished content is set and alive. Read by the Tactical_Bribe accept (step 6, on T). Unset:
    // no build pads.
    std::function<bool(ObjectId id)> occupied_build_pad;
    // s78n t02 (TACTICAL_COMBAT §5.4.4 item 1, 0x404450): a land squad container's joint box for the too-close test
    // (slot 46): every member's formation slot offset in the container's frame with its footprint half-extents, the
    // container type's MaxJiggleDistance and the container's facing (yaw as a vector). Unset / false: [port] E_T = 0 (the
    // port's movement keeps no per-squad slot layout).
    std::function<bool(ObjectId container, std::vector<SquadSlot>& slots, float& jiggle, Vec3& facing)> land_squad_slots;
    // s78n t04 (TACTICAL_COMBAT §5.4.4 item 3a): Combat_Bonus Specific_Faction - a faction name's index in the host's
    // faction registry (-1 unknown) and a player's faction index (-1 unknown). Unset `faction_index`: every name is
    // unknown (the ability behaves as without the tag, and nothing is logged).
    std::function<int32_t(std::string_view name)> faction_index;
    std::function<int32_t(int32_t player)> player_faction;
    // s78n t04 (§5.4.4 item 3c, apply 0x6fa920 step 1): the player an Enhance_Defense source's owner stands for - the owner,
    // or the battle's defender (0x28a910) when the owner is the neutral player (0x294aa0); -1 = no entry. Unset: [port]
    // the owner.
    std::function<int32_t(int32_t owner)> defense_player;
    // TRU1 t03 (legacy docs/re/TRU1_GRAVITY_FIELD.md §1.3): player `p`'s faction is Is_Neutral (faction +0x108); the gravity
    // control field skips such a player in both branches. Unset: no neutral players.
    std::function<bool(int32_t p)> neutral_player;
};

// OI abilities: the per-player tactical lists Battlefield_Modifier writes (§2.3.11) besides the reveal range.
enum class PlayerList : uint8_t {
    ReinforcementTime = 0,    // +0x230: integer frame delta round(F x m) - F
    StealthDuration = 1,      // +0x268: m - 1 (stealth apply, max-then-sum)
    CaptureTime = 2,          // +0x188 -> +0x288: m - 1
    ReinforcementDeploy = 3,  // +0x18c -> +0x2a8: m - 1
};

// cu8f t06 (CU8F_T04_T06_RE §3.3 [H]): the per-player tactical bool lists the Battlefield_Modifier Enable_* fields write
// (each gate is the AND of its list's values; the caller decides what an empty list means: allowed in a campaign battle,
// disallowed in a skirmish). Values are the stored list numbers (after PlayerList's 0..3).
enum class PlayerGate : uint8_t {
    BombingRuns = 4,     // +0x1c8: Enable_Bombing_Runs; Lua PlayerWrapper.Disable_Bombing_Run (0x527550)
    SpecialWeapons = 5,  // +0x1e0: Enable_Special_Weapons (0x527620)
    Bombardment = 6,     // +0x250: Enable_Planetary_Bombardment; Lua Disable_Orbital_Bombardment (0x5275a0)
};

}  // namespace alamo::tactical::abilities
