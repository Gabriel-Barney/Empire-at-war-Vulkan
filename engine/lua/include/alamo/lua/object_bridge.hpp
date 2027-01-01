// L1 stage 2, binding family OBJECTS (src/bind_objects.cpp): what the object bindings need from the
// sim beyond LuaHost (store / types / rng).
//
// ObjectBridge is owned by the host (one per game mode, shared by every script VM of that mode) and
// attached to each VM with attach_object_bridge(). Without a bridge the object bindings still run
// on LuaHost::store: queries work, orders are not issued (their BlockingStatus is finished at once),
// script-only flags are not kept (setters are no-ops, getters return the defaults below).
//
// Per-object script state (ScriptObjectState) holds what scripts set or read that the ObjectStore does
// not model yet (hint, Hide, Set_Selectable, Make_Invulnerable, ability modes, ...). It is keyed by
// ObjectId in an ordered map: lookups only, plus prune() which walks ids ascending (deterministic).
// When the owning systems exist (selection, combat, abilities) these fields move there.
//
// Orders (Move_To, Attack_Target, Guard_Target, Stop, Activate_Ability, ...) are built as EventData and
// run through CommandPipeline::execute_direct (legacy docs/re/COMMANDS.md §5: AI/Lua orders bypass the
// queue) at tick = the VM frame (LuaVm::set_frame), issuer = the ordered object's owner (0 if none),
// source CommandSource::Script. Orders that have a per-object event in the original catalogue use it
// (MoveToObject, Attack, Facing, Garrison, SetUnitAbilityMode, SetAbilityAutofire, TacticalSell); the
// others, whose original Lua path calls the unit directly rather than through an event, use the
// port-only PortExtension event with subtype kLuaOrderSubtype + LuaOrder and the payload below.
//
// Stage 3 additions:
//   * proximity events (Event_Object_In_Range / Cancel_Event_Object_In_Range / Service_Wrapper): the
//     registrations live in the VM (Lua functions); candidates come from objects_in_range (the host's
//     spatial tree) or a brute-force walk of the VM's store; see bind_objects_proximity.cpp;
//   * reinforcements (Reinforce_Unit, Spawn_From_Reinforcement_Pool): host hooks below, with direct
//     spawn stand-ins until a tactical reinforcement system exists;
//   * hash(): ordered digest of the script state (for the host's CRC system, e.g. S4 "story").
//
// L1/S4 wave 2a additions (tactical hosts): `abilities` (S9 AbilitySystem) and `anim` (R3 AnimWorld). With
// an AbilitySystem that knows the object, the ability bindings act on it directly, as the original executes
// them immediately (legacy docs/re/ABILITIES_HARDPOINTS.md §2.9 / §5; no command queue, no script-state copy):
//   Has_Ability / Is_Ability_Active / Is_Ability_Ready / Is_Ability_Autofire -> has_ability / is_active /
//   is_ready / is_autofire; Activate_Ability by argument family (§2.9 table: toggle / optional target ->
//   set_unit_ability_mode, object target -> targeted_ability (command 40), position -> targeted_ability on
//   the host's Dummy_Barrage_Target (command 57, spawn_ability_target)); Cancel_Ability -> mode off;
//   Set_Single / Set_All_Abilities_Autofire -> set_autofire; Force_Ability_Recharge / Reset_Ability_Counter
//   -> force_recharge / reset_counter; Get_Hull / Get_Shield -> CombatSystem script_hull / shield_fraction;
//   Are_Engines_Online / Is_Under_Effects_Of_Ability -> combat + ability state. Objects the systems do not
//   know (and builds without engine/tactical/abilities) keep the stage-2 behaviour (type data, script state,
//   SetUnitAbilityMode / SetAbilityAutofire events on the direct path).
// With an AnimWorld that has the object's row: Play_Animation(name, loop[, index]) -> find_anim_type +
// AnimWorld::play (blend 0.33 s, speed 1: ANIM_PARTICLES §A.4); Get_Bone_Position(bone) ->
// AnimWorld::bone_world_position with object_to_world (default [port]: position, facing yaw, Scale_Factor).
#pragma once
#include <algorithm>
#include <cstdint>
#include <functional>
#include <iterator>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/core/bytes.hpp"
#include "alamo/core/parallel.hpp"
#include "alamo/lua/script_remaining.hpp"  // L1 final: RemainingObjectState (and script_hooks.hpp: ScriptHooks)
#include "alamo/objects/object_store.hpp"
#if ALAMO_LUA_HAVE_COMMANDS
#include "alamo/commands/port_subtypes.hpp"
#endif

namespace alamo {
class StateHasher;
}
namespace alamo::commands {
class CommandPipeline;
}
namespace alamo::tactical::abilities {
class AbilitySystem;
}
namespace alamo::anim {
class AnimWorld;
struct Mat34;
}  // namespace alamo::anim

namespace alamo::lua {

class LuaVm;

#if ALAMO_LUA_HAVE_COMMANDS  // the subtypes live in the commands table (port_subtypes.hpp)
// PortExtension subtype base for Lua object orders: subtype = kLuaOrderSubtype + LuaOrder.
inline constexpr uint16_t kLuaOrderSubtype = commands::port_subtype::kLuaOrderBase;
#endif
// Payload (24 bytes, little-endian): u32 object id | u32 target id (0x3FFFFF none) | f32 x | f32 y |
// f32 z | u32 arg. Floats are stored as their bit patterns.
enum class LuaOrder : uint8_t {
    MoveTo = 1,          // to the position x,y,z (Move_To with a position); arg = threat threshold T float bits (0 = off)
    AttackMove = 2,      // to target / position, engaging on the way
    Guard = 3,           // Guard_Target: target or position
    Stop = 4,            // Stop
    HyperspaceAway = 5,  // Hyperspace_Away (arg 1 = the optional boolean)
    CancelHyperspace = 6,  // Cancel_Hyperspace (L1/S4 wave 2a; the locomotor / reinforcement host handles it)
};
inline constexpr size_t kLuaOrderPayloadBytes = 24;

// ---- sp3 (AI lane, docs/SIMULATION.md "AI lane cycle", "AI lane boundary rules"): the ability / combat state the bindings read off the
// critical lane, and the writes they queue there ----
// One ability type of a captured object (AbilitySystem answers at the capture frame): has_ability, is_ready,
// can_activate(t, true, true), is_active, is_autofire, and the dry runs the lane's same-call answers predict from
// (set_unit_ability_mode on / off gates 1-3, targeted_ability's per-user checks).
struct LaneAbility {
    uint8_t type = 0;
    uint8_t has = 0, ready = 0, can = 0, active = 0, autofire = 0, mode_on = 0, mode_off = 0, targeted = 0;
};
// One object of the battle's ability or combat system as captured at the AI slot.
struct LaneObject {
    objects::ObjectId id = objects::kNoObjectId;
    objects::ObjectId container = objects::kNoObjectId;  // AbilitySystem::container_of
    uint8_t abilities = 0;  // the ability system knows it (the bindings' ability_system() answers)
    uint8_t combat = 0;     // the combat system has the unit (Get_Hull / Get_Shield / Set_Targeting_Priorities)
    uint8_t tractored = 0, ion_stunned = 0;
    uint8_t engine_hardpoints = 0, engines_live = 0;  // any ENGINE hard point; any of them functioning
    int32_t immobilize = 0;
    float hull = 0.0f, shield = 0.0f;  // CombatSystem::script_hull / shield_fraction
    uint32_t first = 0, count = 0;    // its LaneAbility entries (LaneAbilityView::types, ascending type)
};
struct LaneAbilityView {
    uint32_t frame = 0;                 // the ability frame of the capture
    std::vector<LaneObject> objects;    // ascending id
    std::vector<LaneAbility> types;
    const LaneObject* find(objects::ObjectId id) const {
        const auto it = std::lower_bound(objects.begin(), objects.end(), id, [](const LaneObject& o, objects::ObjectId v) { return o.id < v; });
        return it != objects.end() && it->id == id ? &*it : nullptr;
    }
    const LaneAbility* ability(const LaneObject& o, uint8_t type) const {
        for (uint32_t i = o.first; i < o.first + o.count; ++i)
            if (types[i].type == type) return &types[i];
        return nullptr;
    }
};
// A queued write: applied by the host at the start of the due tick, in its batch order, through the same calls the
// binding makes on the critical lane (ObjectBridge::lane_write). PortExtension subtype kLaneWriteSubtype, payload
// encode_lane_write.
enum class LaneWriteOp : uint8_t {
    SetAutofire = 1,      // AbilitySystem::set_autofire(ids, type, on)
    AbilityMode = 2,      // set_unit_ability_mode(ids, type, on, frame, target)
    Targeted = 3,         // targeted_ability(ids, type, target, -1, frame)
    DummyAbility = 4,     // spawn_ability_target(p, owner), then on the dummy: mode on (jet = on) or targeted
    ForceRecharge = 5,    // force_recharge(ids[0], type, seconds)
    ResetCounter = 6,     // reset_counters(ids[0]): every ability id (Reset_Ability_Counter; type unused)
    UnlockMovement = 7,   // lock_movement(ids[0], false, frame)
    PriorityOverride = 8, // CombatSystem::set_priority_override(ids[0], value)
    Stickiness = 9,       // CombatSystem::set_stickiness_override(id, seconds) for each combat unit of ids
    OrderReplaced = 10,   // ObjectBridge::raise_order_replaced(id) for each of ids
    HostFirst = 64,       // 64..255: the host's own hook writes (apply_lane_write leaves them to the host)
};
#if ALAMO_LUA_HAVE_COMMANDS
inline constexpr uint16_t kLaneWriteSubtype = commands::port_subtype::kLaneWrite;  // "AW"
#endif
struct LaneWrite {
    LaneWriteOp op = LaneWriteOp::SetAutofire;
    uint8_t type = 0;
    uint8_t on = 0;  // AbilityMode / SetAutofire; DummyAbility: 1 = jet pack (mode on)
    int32_t owner = -1;  // the first object's owner (the batch's player); DummyAbility: the dummy's owner
    int32_t value = -1;  // PriorityOverride: the set index; AbilityMode / Targeted / DummyAbility: the predicted count
    float seconds = -1.0f;
    objects::ObjectId target = objects::kNoObjectId;
    Vec3 p{};
    std::vector<objects::ObjectId> ids{};
    Vec3 q{};  // a second point (host writes: a facing)
};
std::vector<uint8_t> encode_lane_write(const LaneWrite& w);
bool decode_lane_write(std::span<const uint8_t> bytes, LaneWrite& out);  // false on malformed bytes
class ObjectBridge;
struct ScriptLockFact;  // below ObjectBridge
// The host's two halves (with ALAMO_LUA_HAVE_ABILITIES; without, an empty view and nothing applied): the capture of every
// object of `a` and of its combat system at `frame` (on the critical lane, at the AI slot), and the apply of a queued
// write at the due tick's `frame` through the calls the binding makes live. `host` = the VMs' bridge (its
// spawn_ability_target and raise_order_replaced). apply returns the count of a write with a predicted answer (compare
// LaneWrite::value), else -1.
void capture_lane_abilities(const tactical::abilities::AbilitySystem& a, uint32_t frame, LaneAbilityView& out,
                            const ParallelFor& pf = serial_for);  // per object through pf (per-index outputs, id order)
int32_t apply_lane_write(tactical::abilities::AbilitySystem& a, uint32_t frame, const LaneWrite& w, const ObjectBridge& host);

struct AbilityState {
    bool active = false;
    bool autofire = false;
};

struct ScriptObjectState {
    std::string hint;                 // script-set hint (Create_Cinematic_Transport); map hints come from ObjectBridge::map_hint
    bool hidden = false;              // Hide / Hide_Object
    int8_t selectable = -1;           // Set_Selectable; -1 = default (type has SELECTABLE behaviour)
    bool prevent_ai_usage = false;
    bool prevent_all_fire = false;
    bool prevent_opportunity_fire = false;
    bool invulnerable = false;        // Make_Invulnerable (Take_Damage is kind 0 and passes it)
    bool cannot_be_killed = false;    // Set_Cannot_Be_Killed: Take_Damage cannot reach 0
    bool locomotor_suspended = false;
    bool highlighted = false, highlighted_small = false;
    bool in_limbo = false;
    bool garrison_spawn = false;
    // Set_Check_Contested_Space(b) stores !b: every object starts with the bit SET (obj +0x3a2 & 0x40, initial byte 0x60;
    // STY1 t01), so the default state reads "checking" and a saved default stays all-zero.
    bool contested_check_off = false;
    bool capture_disabled = false;
    // mcx6 (MCX6_T05_CINEMATIC_BINDINGS §2): Do_End_Cinematic_Cleanup suspended this object's behaviours (0x38ed10, every
    // behaviour's suspend virtual); the battle host reads it every tick (no locomotor run, no weapon fire). Nothing clears
    // it. Saved (bridge version 4), hashed only when set.
    bool end_cinematic_suspended = false;
    bool orders_locked = false;
    bool has_orders = false;          // set by an issued order, cleared by Stop
    float max_speed_override = -1.0f; // Override_Max_Speed; < 0 = none
    float shield = -1.0f;             // shield fraction 0..1; < 0 = full (1 if the type has shields, else 0)
    float highlight_offset = 0.0f;
    // the Object_Highlight effect a Highlight(true) made ([port] not saved; Highlight(false) after a load finds
    // the effect attached to the object).
    objects::ObjectId highlight_effect = objects::kNoObjectId;
    int32_t importance = 0;
    objects::ObjectId attack_target = objects::kNoObjectId;
    std::string targeting_priorities;
    std::string animation;            // Play_Animation (name, loop, index): for the presentation side
    bool animation_loop = false;
    int32_t animation_index = -1;
    std::map<uint8_t, AbilityState> abilities;  // by UnitAbilityType id (legacy docs/re/OBJECT_TYPES.md §9.1.4)
};

// q6 (OBJECT_SCRIPTS §10.1): the outcome of Prevent_AI_Usage on the owner's AI free store. The warnings log and go on; the
// errors end the script after its pass.
enum class PreventAiResult : uint8_t {
    Done = 0,
    NoAiPlayer,      // warning "No AI Player active on the owner of this object." (a human or AI-less owner: no effect)
    NoAiPresence,    // error: the owner's AI has no presence in this mode
    NotInitialised,  // error: the owner's AI is not initialised yet
    NoFreeStore,     // warning "No freestore exists for this AI Player."
};

// Reinforce_Unit(type, location | false, player [, ignore_rules [, obey_zones]]) as the host sees it.
struct ReinforceRequest {
    uint32_t id = 0;                                  // the request's BlockingStatus id
    objects::TypeIndex type = objects::kNone;
    int32_t player = -1;
    bool has_location = false;                        // false: `false` given, the host picks the entry
    Vec3 position{};
    objects::ObjectId marker = objects::kNoObjectId;  // the location object (entry marker), if any
    bool ignore_rules = false;                        // 4th argument: retail sets a flag on the campaign galactic object ([L], unused)
    bool obey_zones = false;                          // 5th argument: land room rule + reinforcement points (docs/re/REINFORCE_UNIT.md)
};
struct ReinforceState {
    bool finished = false;
    std::vector<objects::ObjectId> units;  // BlockingStatus.Result(): the new units, creation order
};

// #825: what a binding creates through ObjectBridge::spawn.
//   Unit     Create_Generic_Object and individual company members at an exact position.
//            Null: fall back to ObjectStore::create (refused with battle_lifecycle).
//   PlacedUnit  Spawn_Unit of a single type, which can search for a free spot around the requested point.
//   Company  Spawn_Unit of a company type when the host lays out companies itself (a battle: members as battle units plus
//            their TEAM containers). Returns the object Spawn_Unit hands to Lua; null = not handled.
//   Effect   an effect object a binding creates for presentation (Highlight's Object_Highlight; the L1 systems only,
//            never a battle unit). Used only with battle_lifecycle.
//   Script   a script object of the L1 systems (Spawn_Special_Weapon, Build's under-construction object): as Effect, but
//            not behind the battle's lifecycle gate (the AI lane refuses it on its own, counted).
enum class ScriptSpawn : uint8_t { Unit, Company, Effect, Script, PlacedUnit };

class ObjectBridge {
public:
    // ---- host inputs ----
    commands::CommandPipeline* pipeline = nullptr;  // orders; nullptr = not issued
    // Parent-mode store (galactic, while a tactical battle runs): Mark_Parent_Mode_Object_For_Death.
    objects::ObjectStore* parent_store = nullptr;
    // Player relation for Find_Nearest(obj, player, false) ("enemies of player"). PROVISIONAL default
    // until the players family supplies diplomacy: a != b and both >= 0.
    std::function<bool(int32_t a, int32_t b)> is_enemy;
    // Change_Owner: hosts whose systems cache owners apply it (S4 story VMs: GalacticSim::change_owner;
    // tactical hosts: store + TreeSet::set_owner). Without a hook (or without a bridge) the binding calls
    // ObjectStore::set_owner on the VM's store. Returns success.
    std::function<bool(objects::ObjectHandle, int32_t new_owner)> change_owner;
    // Set_Garrison_Spawn(on): called after ScriptObjectState::garrison_spawn is stored. The stored flag
    // defaults to false while the original's garrison spawn defaults to enabled, so hosts take the
    // change from this hook rather than polling the flag. Unset: only the flag is stored.
    std::function<void(objects::ObjectHandle, bool)> garrison_spawn_changed;
    // L1/S4 wave 1 - containment and removal for stores whose membership lives outside the ObjectStore
    // (galactic: GalacticSim keeps fleet / planet membership, ships carry no store container):
    //   container_of: Get_Parent_Object / Get_Planet_Location (climbed) / Is_In_Garrison; null = none.
    //   contents_of:  Get_Contained_Object_Count, Contains_Object_Type, Contains_Hero,
    //                 Get_Contained_Heroes, Get_Garrisoned_Units, Destroy_Contained_Objects (in order).
    //   destroy_object: Despawn / Destroy_Contained_Objects (GalacticSim::destroy_object keeps its data
    //                 packs consistent and emits ObjectDestroyed); returns success.
    // Without hooks the bindings use the store's container links (walk in insertion order) and
    // ObjectStore::destroy.
    std::function<objects::ObjectHandle(objects::ObjectHandle)> container_of;
    std::function<std::vector<objects::ObjectHandle>(objects::ObjectHandle)> contents_of;
    std::function<bool(objects::ObjectHandle)> destroy_object;
    // BlockingStatus.IsFinished for orders (object id, order event serial). Default: finished at once
    // (PROVISIONAL until locomotion / combat report order completion).
    std::function<bool(objects::ObjectId object, uint32_t serial)> order_finished;
    // Event_Object_In_Range candidates: ids of objects of the VM's store within `radius` of `center`
    // (any order, may over-report: the binding re-tests the 3D distance and sorts by id). Hosts with a
    // spatial tree (engine/tactical TreeSet) plug a radius query in here. Without a hook every live
    // object of the store is tested.
    // hook-optional: a speed-up only; without it the binding tests every live object and answers the same.
    std::function<void(Vec3 center, float radius, std::vector<objects::ObjectId>& out)> objects_in_range;
    // Reinforce_Unit: true = the host accepted request `r`; the block finishes when the host calls
    // finish_reinforcement(r.id, units) or reinforcement_done answers. false = refused: Reinforce_Unit returns nil, as
    // retail does on every refusal (no room, no drop spot, Add_Reinforcement's `false` location; #1174,
    // docs/re/REINFORCE_UNIT.md). A tactical battle wires TacticalBattle::script_reinforce. Without a hook
    // [inferred stand-in]: with a location the units are created there at once (a company: container +
    // Company_Units, like Spawn_Unit), without one nothing is created; either way the block is finished immediately.
    std::function<bool(const ReinforceRequest& r)> reinforce;
    // #1174: asked by an unfinished reinforcement block's IsFinished / Result: true = the drop of request `id` has finished,
    // with its new units in `units` (the block is then finished with them). Unset: only finish_reinforcement finishes.
    std::function<bool(uint32_t id, std::vector<objects::ObjectId>& units)> reinforcement_done;
    // s78i t02 (TACTICAL_COMBAT §3.1.1 "other spawns"): the facing of the stand-in's Reinforce_Unit units = `player`'s
    // entry-facing record (the tactical mode's +0x288 table: start / spawn marker facing, +X when unset). Unset: +X.
    // A host with `reinforce` applies the record itself.
    std::function<Vec3(int32_t player)> reinforce_facing;
    // Spawn_From_Reinforcement_Pool(type, position, player): the host takes the unit out of the player's
    // tactical reinforcement pool and spawns it; returns the new top-level objects (empty = none in the
    // pool). Without a hook [inferred stand-in]: created directly like Spawn_Unit. Facing: toward the world
    // origin, as Spawn_Unit, in every mode (TACTICAL_COMBAT §3.1.1 "other spawns"); a host hook applies the same rule.
    std::function<std::vector<objects::ObjectHandle>(objects::TypeIndex type, int32_t player, Vec3 position)>
        spawn_from_pool;
    // #825: the one spawn hook - every object a binding creates goes through the host (a tactical battle: its trees, and
    // combat / movement for a battle unit), the kind saying which (ScriptSpawn above). Unset (default): ObjectStore::create
    // (Effect with battle_lifecycle: refused; Company: the binding's own layout).
    std::function<objects::ObjectHandle(const objects::SpawnParams& p, ScriptSpawn kind)> spawn;
    // Take_Damage(amount) without a hardpoint name through the host's damage system (a tactical battle: the
    // combat Take_Damage with kind 0, TacticalBattle::script_damage); `cannot_die` = the object's Set_Cannot_Be_Killed.
    // True = applied by the host (the death, if any, processed there); false or unset: the store-only health change.
    std::function<bool(objects::ObjectHandle unit, float amount, bool cannot_die)> take_damage;
    // Take_Damage(amount, name) with a name of the type's HardPoints (checked by the binding): the host damages that
    // hardpoint record (a tactical battle: combat Take_Damage kind 0 with the hardpoint index, shield first). True = applied;
    // false or unset: no damage (hardpoints are combat records, there is no object to damage).
    std::function<bool(objects::ObjectHandle unit, float amount, bool cannot_die, std::string_view hardpoint)> take_hardpoint_damage;
    // q6 (OBJECT_SCRIPTS §10.2): Make_Invulnerable(on), called after ScriptObjectState::invulnerable is stored: the host's
    // INVULNERABLE behaviour (a tactical battle: the combat gate that drops every damage kind but 0 and 13; a TEAM
    // container passes it to its members). Unset: only the flag is stored.
    std::function<void(objects::ObjectHandle, bool on)> invulnerable_changed;
    // STY1 t01 (legacy docs/re/STY1_OBJECT_SETTERS_RE_ANSWERS.md §1): Prevent_Opportunity_Fire(on), after the flag is stored: the host
    // writes the "incognito" bit (obj +0x3a1 & 0x10) on the object and its TEAM members. An edge, not a level (retail's
    // Take_Damage clears the bit on the first hit). Unset: only the flag is stored.
    std::function<void(objects::ObjectHandle, bool on)> opportunity_fire_changed;
    // q6 (OBJECT_SCRIPTS §10.1): Prevent_AI_Usage(on) on the owner's AI free store of the current mode (true: removed,
    // false: admitted by the normal rules); no object flag. Returns the outcome; unset: only the flag is stored.
    std::function<PreventAiResult(objects::ObjectHandle, bool on)> prevent_ai_usage;
    // EvaluatePerception on a tactical object in a game-object VM.
    std::function<bool(std::string_view, int32_t, objects::ObjectHandle, double&)> evaluate_object;
    std::function<bool(std::string_view, int32_t, double&)> evaluate_player;
    // q6 (OBJECT_SCRIPTS §10.3): whether the object has a model in this mode (decided from the type's model name, never from
    // loaded art); Hide on an object without one is a script error. Unset: every object has one.
    std::function<bool(objects::ObjectHandle)> has_model;
    // q6 (OBJECT_SCRIPTS §10.4 step 2): Spawn_Unit's facing for a point in this mode (a tactical battle: toward the map
    // origin). Unset: the location object's facing, else +X.
    std::function<Vec3(Vec3 position)> spawn_facing;
    // the representative type 0x3973b0 (legacy docs/re/LUA_API.md "Find_All_Objects_Of_Type and the sibling
    // finders"; A1_READINGS §29) that Find_All_Objects_Of_Type and Find_Nearest match on: a team container -> the
    // company's Create_Team_Type, else the company type; a transport -> its company type; a squadron fleet -> its
    // squadron type; else the object's own type. Unset, or kNone returned: the object's store type, which is the
    // representative type for every galactic object of the port model (GalacticSim::representative_type) and for
    // tactical objects other than team containers without a Create_Team_Type (store type "Team") and transports.
    std::function<objects::TypeIndex(objects::ObjectHandle)> representative_type;
    // q6 t28 (TERRAIN_WATER_POST 1.6): the object's map hint name (.ted chunk 0x482, loaded with the map object). Find_Hint,
    // Get_Hint and Find_All_Objects_With_Hint read ScriptObjectState::hint when a script set one (Create_Cinematic_Transport),
    // else this. Unset or "": no map hint.
    std::function<std::string_view(objects::ObjectHandle)> map_hint;
    // mcx8 t12 (legacy docs/re/MCX8_BINDINGS_OBJECTS.md §Get_Name): the object's ship name as stored (SelectionDataPack +0x40: a
    // random name from the GameConstants ShipNameTextFiles lists, or the parent-mode object's). Get_Name drops its first
    // and last character when it is longer than 2. Unset or "": no ship name (Get_Name answers "").
    std::function<std::string_view(objects::ObjectHandle)> ship_name;
    // mcx8 t12 (§Get_Game_Scoring_Type): a TEAM container's company type (team data +0x58, e.g. Imperial_Stormtrooper_Squad
    // for a Stormtrooper_Team container). Unset or kNone: the binding uses the representative type.
    std::function<objects::TypeIndex(objects::ObjectHandle)> team_company_type;
    // set by a tactical battle's bridge factory (sim make_object_bridge, battle_object_bridge.hpp): the battle owns
    // its objects' lifecycle, so spawn (Unit / Company) / take_damage / change_owner / destroy_object are the only
    // way a binding creates, damages, re-owns or removes one. A hook that declines (or is unset) is a refusal: no object,
    // no damage, no owner change, no removal - never the bare ObjectStore write the bindings fall back to otherwise.
    bool battle_lifecycle = false;

    // ---- L1/S4 wave 2a: tactical systems (see the header comment) ----
    // S9 ability system of the battle (object ids = store ids). Used only in builds where engine/lua links
    // engine/tactical/abilities (ALAMO_LUA_HAVE_ABILITIES); otherwise ignored.
    tactical::abilities::AbilitySystem* abilities = nullptr;
    // Frame passed to the AbilitySystem (its combat tick frame). Unset: the VM frame (LuaVm::set_frame).
    std::function<uint32_t()> ability_frame;
    // Command 57: a position-targeted ability (Activate_Ability(name, position)) targets a Dummy_Barrage_Target
    // the host spawns at the point (an object id is consumed). Returns its id, or kNoObjectId to refuse. Unset:
    // the SetUnitAbilityMode event with the position goes to the pipeline instead [port].
    std::function<objects::ObjectId(Vec3 position, int32_t owner)> spawn_ability_target;
    // sp3 (AI lane): set by a host whose VMs run off the critical lane (BattleAi with TacticalAiConfig::ai_lane). The
    // ability / combat bindings then read the object's record in `lane_abilities` (captured at the AI slot; an object
    // missing from it is unknown to both systems) instead of `abilities`, and hand their writes to `lane_write`, which
    // queues them for the due tick; a write's same-call answer is predicted from the record's dry runs. Null: live.
    const LaneAbilityView* lane_abilities = nullptr;
    std::function<void(const LaneWrite&)> lane_write;
    // R3 animation world of the mode (rows by store id). Used only with ALAMO_LUA_HAVE_ANIM.
    anim::AnimWorld* anim = nullptr;
    // Global frame for AnimWorld::play. Unset: the VM frame.
    std::function<uint64_t()> anim_frame;
    // Object -> world transform for Get_Bone_Position (ANIM_PARTICLES §A: "position, facing, Scale_Factor; the
    // caller's"). Unset [port]: translation = store position, rotation = yaw of the store facing (XY, x forward,
    // z up), uniform scale = the type's Scale_Factor (0 -> 1). hook-optional: that default is the spec's transform.
    std::function<bool(objects::ObjectHandle, anim::Mat34& out)> object_to_world;
    // Generic bone read (hosts without an AnimWorld, tests). Checked first. True = `out` written. hook-optional: a host
    // with an AnimWorld (`anim`) answers through it.
    std::function<bool(objects::ObjectHandle, std::string_view bone, Vec3& out)> bone_position;

    // ---- #825: the mode's host hooks, by domain (script_hooks.hpp: special weapons, movement, combat, environment, build
    // pads, land strikes, galactic; the cinematic transports and the fog) ----
    // Null: those bindings answer as a mode without the systems, or use their documented data fallback. hash() folds in
    // the cinematic transports' machines when the hooks have some (nothing is added while the list is empty), and the
    // per-object remaining_state after everything else, only when non-empty (existing CRCs unchanged).
    ScriptHooks* script_hooks = nullptr;
    RemainingObjectState& remaining_state(objects::ObjectId id) {
        ObjectScriptEntry& e = objects_[id];
        e.has_remaining = true;
        return e.remaining;
    }
    const RemainingObjectState* find_remaining_state(objects::ObjectId id) const {
        const auto it = objects_.find(id);
        return it == objects_.end() || !it->second.has_remaining ? nullptr : &it->second.remaining;
    }

    // ---- reinforcement requests (ids from 1, never reused) ----
    uint32_t new_reinforcement() {
        const uint32_t id = next_reinforcement_++;
        reinforcements_[id];
        return id;
    }
    void finish_reinforcement(uint32_t id, std::vector<objects::ObjectId> units) {
        ReinforceState& s = reinforcements_[id];
        s.finished = true;
        s.units = std::move(units);
    }
    const ReinforceState* reinforcement(uint32_t id) const {
        const auto it = reinforcements_.find(id);
        return it == reinforcements_.end() ? nullptr : &it->second;
    }

    // ---- S7 t15 A1: "unit ability finished" (object signal 0x29, ABILITIES_HARDPOINTS §2.6 / MOVEMENT §3.1.1 step 6) ----
    // A blocking GameObjectWrapper.Activate_Ability (AbilityBlockStatus, count 1) waits for the unit's next signal 0x29 (or
    // its death / removal). The bridge counts the signals of the units such a block watches: watch_ability(id) (at block
    // creation) returns the unit's count, which the block keeps; the host calls ability_finished(id) for every signal, in
    // its order (ids no block watches are ignored, so a battle without blocking Activate_Ability keeps its CRCs). The
    // block is finished once ability_signals(id) moved past its value.
    // S7 t26 (AI_TACTICAL §7.3.3 item 2): the block listens to signals 0x29, 0xb and 0x10 alike (the first ends it), so the
    // count is of all three: ability_finished (0x29) and order_replaced (0xb: a new order replaces the unit's order);
    // 0x10 (death / removal) the block reads from the store.
    uint32_t watch_ability(objects::ObjectId id) { return ability_signals_[id]; }
    void ability_finished(objects::ObjectId id) {
        if (const auto it = ability_signals_.find(id); it != ability_signals_.end()) ++it->second;
    }
    void order_replaced(objects::ObjectId id) { ability_finished(id); }
    // S7 t31 (§7.3.3 item 1): Activate_Ability raises 0xb on the unit (and each TEAM member) before executing the ids of
    // the list. Set: the host's raiser (the battle's listeners: every script world and the story bridge, each adds the
    // TEAM container); unset: this bridge's order_replaced for the unit and its container.
    std::function<void(objects::ObjectId)> raise_order_replaced;
    uint32_t ability_signals(objects::ObjectId id) const {
        const auto it = ability_signals_.find(id);
        return it == ability_signals_.end() ? 0u : it->second;
    }

    // ---- per-object script state ----
    ScriptObjectState& state(objects::ObjectId id) {
        ObjectScriptEntry& e = objects_[id];
        e.has_object = true;
        return e.object;
    }
    const ScriptObjectState* find_state(objects::ObjectId id) const {
        const auto it = objects_.find(id);
        return it == objects_.end() || !it->second.has_object ? nullptr : &it->second.object;
    }
    void set_hint(objects::ObjectId id, std::string hint) { state(id).hint = std::move(hint); }
    // Drops the state of ids no longer registered in `store` (call after its flush).
    void prune(const objects::ObjectStore& store) {
        for (auto it = objects_.begin(); it != objects_.end();)
            it = store.find(it->first) ? std::next(it) : objects_.erase(it);
        for (auto it = ability_signals_.begin(); it != ability_signals_.end();)
            it = store.find(it->first) ? std::next(it) : ability_signals_.erase(it);
        for (auto it = hidden_sub_objects_.begin(); it != hidden_sub_objects_.end();)
            it = store.find(it->first) ? std::next(it) : hidden_sub_objects_.erase(it);
    }
    size_t state_count() const {  // objects with a ScriptObjectState
        size_t n = 0;
        for (const auto& [id, e] : objects_) n += e.has_object ? 1u : 0u;
        return n;
    }
    // Hide_Sub_Object (legacy docs/re/STORYB_T17_HIDDEN_UNITS.md §1.1: the named sub-mesh of an object is hidden): per object
    // the hidden mesh names, upper case, sorted. Presentation only: drawn by the renderer (render, shadow and selection
    // passes), saved with the bridge (version 3 and up), kept apart from the per-object script states so it is not in the
    // state hash (it adds no ScriptObjectState entry). Empty span: nothing hidden.
    void set_sub_object_hidden(objects::ObjectId id, const std::string& mesh_upper, bool hide);
    std::span<const std::string> hidden_sub_objects(objects::ObjectId id) const {
        const auto it = hidden_sub_objects_.find(id);
        return it == hidden_sub_objects_.end() ? std::span<const std::string>() : std::span<const std::string>(it->second);
    }
    const std::map<objects::ObjectId, std::vector<std::string>>& hidden_sub_object_map() const { return hidden_sub_objects_; }
    // every object with a script lock or a Divert (ascending id; struct ScriptLockFact below).
    std::vector<ScriptLockFact> script_lock_facts() const;

    // ---- diagnostics ----
    uint32_t orders_issued = 0;  // events built by the bindings (also counted without a pipeline)

    // Ordered digest of the script state (per-object states in id order, reinforcement requests in id
    // order, order counter). Not registered anywhere by itself: the host folds it into its CRC system.
    void hash(StateHasher& h) const;

    // N1 save / load (contract: alamo/core/save_file.hpp; S4 session chunk "story.bridge"): u32 version, orders_issued,
    // the per-object script states and the remaining family's per-object states (ascending id), the next
    // reinforcement id and the requests (ascending id), then (version 2) the watched units' ability-signal counts. Not saved: the host hooks and pointers above (the reader's own)
    // and the tactical hooks' CinematicTransports (saved by their owner, CinematicTransports::write). read() replaces
    // the saved fields (hash() then equals the writer's when the host restored the transports too); false and
    // unchanged on bad data. Reads its own fields only (the owner checks done() of its chunk).
    void write(ByteWriter& w) const;
    bool read(ByteReader& r);

private:
    // #825: one per-object script state map. An entry holds the object's ScriptObjectState (state(), the "object part")
    // and / or its RemainingObjectState (remaining_state(), L1 final); each part exists from its accessor's first call, as
    // the two maps this one replaced did, so find_*, the save (two sections, each with its count) and the hash (the
    // remaining block only when some entry has that part) keep their bytes.
    struct ObjectScriptEntry {
        ScriptObjectState object;
        RemainingObjectState remaining;
        bool has_object = false;
        bool has_remaining = false;
    };
    std::map<objects::ObjectId, ObjectScriptEntry> objects_;
    uint32_t remaining_count() const {  // objects with a RemainingObjectState
        uint32_t n = 0;
        for (const auto& [id, e] : objects_) n += e.has_remaining ? 1u : 0u;
        return n;
    }
    std::map<uint32_t, ReinforceState> reinforcements_;
    uint32_t next_reinforcement_ = 1;
    std::map<objects::ObjectId, uint32_t> ability_signals_;  // S7 t15 A1: watched units' signal 0x29 counts
    std::map<objects::ObjectId, std::vector<std::string>> hidden_sub_objects_;  // never empty lists
};

// sp3 (AI lane): script_movement_locked's inputs for one object - Lock_Current_Orders, and a Divert with its goal. A host
// whose VMs run off the critical lane publishes these (ObjectBridge::script_lock_facts, ascending id) with the AI's batch
// and answers its movement lock from the copy.
struct ScriptLockFact {
    objects::ObjectId id = objects::kNoObjectId;
    uint8_t locked = 0;
    Diversion diversion = Diversion::None;
    Vec3 goal{};
};
// A Pending Divert does not lock here: the battle would refuse the queued order itself.
inline bool script_movement_locked(std::span<const ScriptLockFact> facts, objects::ObjectId id,
                                   const std::function<bool(objects::ObjectId, Vec3&)>& goal) {
    const auto it = std::lower_bound(facts.begin(), facts.end(), id, [](const ScriptLockFact& f, objects::ObjectId v) { return f.id < v; });
    if (it == facts.end() || it->id != id) return false;
    if (it->locked) return true;
    if (it->diversion != Diversion::Active || !goal) return false;
    Vec3 g{};
    return goal(id, g) && g.x == it->goal.x && g.y == it->goal.y;
}

// OI follow-up t03 (A1_READINGS §28.9): this bridge's shares of the obj +0x3a8 movement lock (0x39ad40) - a script
// Lock_Current_Orders, or the locomotor's forced-move term while the unit's current move is the one a Divert started
// (`goal` reports the unit's current move goal in XY, false when it has none) or while a Divert is Pending. The abilities
// hold the other share.
inline bool script_movement_locked(const ObjectBridge& b, objects::ObjectId id,
                                   const std::function<bool(objects::ObjectId, Vec3&)>& goal) {
    if (const ScriptObjectState* s = b.find_state(id); s && s->orders_locked) return true;
    const RemainingObjectState* r = b.find_remaining_state(id);
    if (!r) return false;
    if (r->diversion == Diversion::Pending) return true;
    if (r->diversion != Diversion::Active || !goal) return false;
    Vec3 g{};
    return goal(id, g) && g.x == r->divert_goal.x && g.y == r->divert_goal.y;
}

// Attaches (nullptr: detaches) the bridge to a VM. The bridge must outlive the attachment.
void attach_object_bridge(LuaVm& vm, ObjectBridge* bridge);
ObjectBridge* attached_object_bridge(LuaVm& vm);  // nullptr when none is attached

// UnitAbilityType names (legacy docs/re/OBJECT_TYPES.md §9.1.4 = engine/tactical/abilities AbilityType). With
// ALAMO_LUA_HAVE_ABILITIES the lookup is S9's ability_type_from_name (one table for the engine); the local
// table below is the fallback for builds without it, and the tests check both tables agree.
uint8_t unit_ability_id(std::string_view name);  // case-insensitive, 0 if unknown
std::string_view unit_ability_name(uint8_t id);  // local table ("" for 0 / out of range)

}  // namespace alamo::lua
