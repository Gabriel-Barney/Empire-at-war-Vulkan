// The state the ability system keeps per object and per special ability of an object. Saved by ability_save.cpp and hashed by
// ability_crc.cpp field by field, in their own order.
#pragma once
#include <array>
#include <cstdint>
#include <utility>
#include <vector>

#include "alamo/tactical/abilities/ability_types.hpp"
#include "alamo/tactical/abilities/countdown.hpp"
#include "alamo/tactical/combat/combat_system.hpp"

namespace alamo::tactical::abilities {

using combat::kNoObject;
using combat::ObjectId;

inline constexpr uint32_t kNever = 0xFFFFFFFFu;
struct SpecialState {
    uint32_t desc = 0;
    uint32_t due = 0;
    uint8_t applied = 0;
    uint8_t fired = 0;
    uint8_t trigger = 0;  // unit-ability type that forwarded to it
    ObjectId target = kNoObject;
    int32_t hp = -1;
    int32_t frames = 0;
    int32_t cooldown = 0;
    int32_t player = -1;  // Force Sight: the player Reveal_All was applied for (not hashed: fog is not in the CRC)
    // ---- OI abilities: class state (TACTICAL_GAPS §2.3) ----
    uint32_t next = 0;    // class timer frame (fire / damage / creation / spawn frame)
    int32_t counter = 0;  // class counter (Berserker / Drain / Leech duration, Blast charge)
    uint8_t phase = 0;    // class state machine
    uint8_t direct = 0;   // ordered directly (pending context / no target): the auto-use pre-check is skipped
    uint8_t aura = 0;     // event-driven class applied (Combat_Bonus / Battlefield_Modifier / Base_Power ...)
    float radius = 0.0f;  // wave radius / sweep angle
    float value = 0.0f;   // stored damage D
    Vec3 point;           // target point
    std::vector<ObjectId> victims;  // per-cast id list (waves, lightning, drain; Cancel_Special: the disabled targets)
    // the target an abilities-disabled cancel removed this effect from (Restore re-applies it there on
    // enable); kNoObject = nothing to restore. Hashed and saved only when set.
    ObjectId restore = kNoObject;
};
struct AbilityObject {
    ObjectId id = kNoObject;
    uint32_t desc = 0;
    int32_t owner = -1;
    ObjectId container = kNoObject;
    uint8_t is_container = 0, combat_unit = 0, dead = 0;
    std::vector<ObjectId> members;
    std::array<int16_t, kAbilitySlots> record{};  // index into unit_abilities, -1 = empty slot
    std::array<uint8_t, kAbilitySlots> active{}, autofire{}, behavior{};
    Countdown cd;
    // pending targeted ability (CD +0x148 / +0x150 / +0x154)
    ObjectId pending_target = kNoObject;
    int32_t pending_hp = -1;
    uint32_t pending_crc = 0;
    int32_t pending_type = -1;
    // host-fed
    uint32_t nebula_frame = kNever, force_frame = kNever, ion_storm_frame = kNever;
    uint8_t locomotor_busy = 0, sap_disabled = 0, corrupted = 0, weapons_disabled = 0;
    int32_t garrison_count = 0;
    // state
    uint8_t gravity_well_destroyed = 0, tractored = 0, interdicting = 0;
    int32_t immobilize = 0;
    uint8_t stealthed = 0;
    int32_t stealth_frames = 0;
    uint32_t last_detected = 0;
    uint8_t bribed = 0;  // #475: obj +0x3cc, set by the Tactical_Bribe convert (0x5b07c0) [H]; the overhead bribed_icon
    // ion cannon shot [0] / lucky shot [1] per shooter (members get copies)
    std::array<ObjectId, 2> shot_target{kNoObject, kNoObject};
    std::array<int32_t, 2> shot_hp{-1, -1};
    std::array<int32_t, 2> shot_proj{-1, -1};
    uint8_t lucky_fired = 0;
    std::vector<SpecialState> specials;
    // ---- OI abilities ----
    uint32_t heal_due = 0;  // Force_Healing due frame, shared by every healing ability of the object (+0x25c)
    std::vector<std::pair<uint32_t, uint8_t>> autofire_map;  // SAP pack +0x100 map: ability name CRC -> on
    uint32_t hunt_due = 0;  // HUNT behaviour next service
    uint8_t deployed = 0, spread = 0, self_destruct = 0, confused = 0, barrage = 0, stunned = 0;
    uint32_t confuse_end = 0;
    ObjectId barrage_dummy = kNoObject;
    uint8_t pending_direct = 0;  // the pending ability came from a command (context flag +0x2e -> +0x11)
    // ---- REMAINING_GAPS §5 ----
    int32_t troopers_deployed = 0;  // §5.2 DEPLOY_TROOPERS behaviour data +0x40
    std::vector<ObjectId> troopers; // §5.2 trooper list +0x10 (bound ids)
    // ---- cu8f t06 ----
    std::vector<int32_t> trooper_squads;  // squad number of each trooper (parallel to `troopers`, CU8F §3.2)
    int32_t squads_formed = 0;            // squad numbers handed out (one per DEPLOY_TROOPERS spawn)
    uint8_t lure_on = 0;                  // LURE behaviour running (suspend counter 0; CU8F §3.1)
    int32_t lure_pulses = 0;              // LureDataPack +8: pulses made
    uint32_t lure_next = 0;               // LureDataPack +0xc: next pulse frame
    ObjectId lure_effect = kNoObject;     // LureDataPack +0x18: the Particle_Effect object
    // ---- OI follow-up t01 (§4.14 [port]): the clip the ability system last started in the owner's primary slot, on
    // sim frames (no playing clock is read). anim_type -1 = none (no play yet, or none with clip data).
    int32_t anim_type = -1;
    uint32_t anim_start = 0;  // frame of the play (the clip does not move in that frame)
    float anim_rate = 1.0f;   // clip frames per sim frame: fps / 30 x speed
    float anim_end = 0.0f;    // max(count - 2, 0): where a one-shot finishes
    uint8_t anim_loop = 0;
    uint8_t anim_then = 0;    // after a one-shot finishes: kAnimStay / kAnimIdle / kAnimHoldLoop
    uint8_t lock_flags = 0;   // OI follow-up t04: which 0x3a8e50 pairs hold a lock (kLock*)
    // ---- GRAVITY_CONTROL_FIELD (legacy docs/re/TRU1_GRAVITY_FIELD.md) ----
    uint32_t gravity_due = 0;            // generator: next service frame (interval 60)
    uint8_t gravity_on = 0;              // generator: powered state of the last service (pack +0x48)
    uint8_t in_gravity_field = 0;        // victim: obj +0x3a1 bit 0x40 (slowed by some generator)
    std::vector<ObjectId> gravity_list;  // generator: the units it slows, in the order they were added (pack +0x30)
    // ---- the timed DEPLOY_TROOPERS machine (owner) and the trooper's rope landing ----
    uint8_t troop_state = 0;   // owner: 0 idle, 1 wait stopped, 2 wait deployed, 3 Drop Rope, 4 spawn, 5 Deploy
                               // Troopers, 8 Lift Rope (0x591a90 states; 6 / 7 folded into 5 -> 8 [port])
    uint8_t troop_deploy = 0;  // owner: this deploy asked the locomotor to deploy (undeployed at the end)
    uint32_t troop_end = 0;    // owner: the frame the playing clip reports finished
    uint8_t rope_state = 0;    // trooper: 0 none, 1 hanging on the bone, 2 sliding down, 3 hanging, lock not taken yet
                               // (spawned this tick), 4 Rope Land playing
    uint32_t rope_end = 0;     // trooper: the frame its slide ends (2), or its Rope Land (4: unlocked, joins the
                               // coordinator)
    float rope_z = 0.0f;       // trooper: the bone height it was created at
    ObjectId rope_owner = kNoObject;
    uint8_t cable_holds = 0;   // cables holding this walker paralyzed (kLockCable while > 0; 0x3a8e50 counts)
};
struct Mine {  // ProximityMineBehavior (0x6373b0) on a spawned Mine_Type object
    uint32_t serial = 0;    // spawn request
    ObjectId id = kNoObject;
    int32_t owner = -1;
    Vec3 pos;
    float trigger = 0.0f;
    float detect = 0.0f;    // its own detection range (0x3979d0) [port: Trigger_Radius x 2]
    uint32_t arm = 0;
    uint8_t detected = 0, dead = 0;
};
// mcx4 (MCX4_T10_RE_ANSWERS §15): BuzzDroidsBehavior (vf6 0x6379a0) on a spawned Buzz_Droids Object_Type: its pack
// (+0x228), filled by the apply 0x71c430.
struct BuzzCloud {
    uint32_t serial = 0;     // spawn request
    ObjectId id = kNoObject;
    uint32_t made = 0;       // frame of the request (unbound past it: dropped)
    uint32_t end = 0;        // pack +8: active from this frame on
    float chase = 0.0f;      // +0xc Chase_Radius
    float radius = 0.0f;     // +0x10 Damage_Radius
    float own = 0.0f;        // +0x28 Own_Damage_Per_Second
    float enemy = 0.0f;      // +0x2c Enemy_Damage_Per_Second
    Vec3 point;              // +0x30 the target position
};
struct RemoteBomb {  // Remote_Bomb_Ability bombs waiting for DETONATE_REMOTE_BOMB (0x280ec0)
    int32_t player;
    uint32_t serial;  // combat projectile serial
};
inline constexpr uint8_t kAnimStay = 0;      // parks at its end (Super_Laser)
inline constexpr uint8_t kAnimIdle = 1;      // the owner returns to idle: the record ends
inline constexpr uint8_t kAnimHoldLoop = 2;  // begin -> hold: animation type + 1 loops (FB / FTK / Force_Revel)
// what the host plays when the one-shot finishes (anim_view treats them as kAnimIdle: the record ends).
inline constexpr uint8_t kAnimIdleLoop0 = 3;     // Idle (type 0) loop, 0xFFFF, blend 0.2 (FB / FTK release end)
inline constexpr uint8_t kAnimIdleService = 4;   // nothing: the IDLE behaviour replaces it (Force_Revel_End, Hack)
inline constexpr uint8_t kAnimWeaponShot = 5;    // a weapon shot's Attack (the host played it): never mirrored
inline constexpr uint32_t kDrawVariant = 0xFFFF;  // play_anim: index 0xFFFF (one synced draw when >= 2 variants)
inline constexpr uint8_t kLockGrenade = 1, kLockDeploy = 2, kLockSelfDestruct = 4, kLockConfuse = 8;
inline constexpr uint8_t kLockRemoteBomb = 16;  // the Remote_Bomb toss (LOB_SOLVER §3.5)
inline constexpr uint8_t kLockCable = 32;       // a cable-paralyzed walker (0x6f3800 -> 0x3a8e50(target, 1))
inline constexpr uint8_t kLockTroops = 64;      // DEPLOY_TROOPERS activate 0x58f6a0 .. release 0x58f600
inline constexpr uint8_t kLockRope = 128;       // a trooper on its rope until its LANDING ends
// The owner's primary slot as of the advance of `frame` (type -1 = none: every gate passes).
struct AnimView {
    int32_t type = -1;
    bool finished = false;
};
// an animation's timing on sim frames (§4.13). rate = clip frames per sim frame at speed 1 (clip fps / 30,
// the sim animation's clock); count = clip frames, end = max(count - 2, 0) (where a one-shot finishes); count = 0:
// no clip (rate 1, the fixed fallbacks).
struct ClipTiming {
    float rate = 1.0f;
    float count = 0.0f;
    float end = 0.0f;
};

struct PlayerEntry {  // Battlefield_Modifier player-list entry (append insert 0x38c850, permanent)
    int32_t player;
    uint8_t list;
    int32_t category;
    float value;
    ObjectId source;
    uint32_t crc;
};
inline constexpr uint8_t kSourceInterdict = 0, kSourceRetreatPrevention = 1, kSourceWeatherproof = 2;
struct SourceEntry {  // interdict / Retreat_Prevention list (+0x180), Weatherproof list (+0x410)
    int32_t player;
    ObjectId source;
    uint32_t crc;
    uint8_t kind;  // kSource*
};

}  // namespace alamo::tactical::abilities
