#pragma once
#include <cstdint>
#include <functional>
#include <span>
#include <string_view>
#include <vector>

#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/abilities/ability_events.hpp"
#include "alamo/tactical/combat/combat_data.hpp"

namespace alamo {
class StateHasher;
class CrcRegistry;
class ByteWriter;
class ByteReader;
}  // namespace alamo

namespace alamo::tactical::abilities {

using combat::kNoObject;
using combat::ObjectId;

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

// OI abilities: the host's commands and the queries only this system asks (all optional; unset ones use the documented
// fallbacks); relations, pads, garrison holders, ground height and clips are WorldQueries (AbilitySystem::set_world).
// Called from the serial tick phases; they must not create or remove objects.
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
    // Battlefield_Modifier list +0x1f8 (TacticalBattle::fog_add_reveal_multiplier / fog_remove_reveal_modifier).
    std::function<void(int32_t player, int32_t category, uint64_t source, float multiplier)> fow_reveal_add;
    std::function<void(int32_t player, uint64_t source)> fow_reveal_remove;
    // Force Sight (ForceSightAbilityClass, legacy docs/re/FOG_OF_WAR.md §3.3): (owner, true) when it starts channelling
    // (Reveal_All for the owner), (owner, false) when it ends / the user dies or is removed (Undo Reveal_All); from the
    // serial tick phases or the command / Lua call that activated it. Unset: no fog effect.
    std::function<void(int32_t player, bool on)> fog_reveal_all;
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
    // OI follow-up t01 (§4.14): the ModelAnimType id of an XML animation name (-1 unknown). Unset: names never resolve
    // (the melee / grenade animations leave no record).
    std::function<int32_t(std::string_view anim_name)> anim_type;
    // OI follow-up t01 (§4.14): the type sets Attack_Animation_Is_Overlay (weapon shots play Attack in the overlay slot,
    // which no gate reads). Unset: every weapon shot counts as an overlay (no record).
    std::function<bool(ObjectId id)> attack_overlay;
    // OI follow-up t03 (A1_READINGS §28.9): the shares of the obj +0x3a8 movement lock this system does not hold (script
    // Lock_Current_Orders) or the locomotor's forced-move term (a Divert / unload-exit path). Unset: none.
    std::function<bool(ObjectId id)> movement_locked;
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
