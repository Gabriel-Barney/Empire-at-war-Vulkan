// L1 final (roadmap L1: the last 13 globals / 50 methods of logs/lua_binding_coverage.txt): host contract of the
// "remaining" binding family (src/bind_script_remaining.cpp). Specs: legacy docs/re/LUA_API.md (error strings),
// legacy docs/re/L1_S4_REMAINING.md (RE, in progress), legacy docs/re/AI_TACTICAL.md, legacy docs/re/AI_GALACTIC.md, legacy docs/re/TACTICAL_COMBAT.md, legacy docs/re/OBJECT_TYPES.md.
//
// Bound by the family (vm_internal.hpp impl_script_remaining):
//   globals  Are_On_Opposite_Sides_Of_Shield, Find_Best_Local_Threat_Center, Find_Nearest_Space_Field, Force_Weather,
//            Is_Point_In_Asteroid_Field / _Ion_Storm / _Nebula, _ProduceObject; the singleton objects Budget,
//            DiscreteDistribution, WeightedTypeList, SFXManager and GlobalValue are callable no-ops [port: LuaUserVar's
//            default call returns nothing] (GlobalValue also gets Get / Set, see below; plan hosts replace Budget per
//            plan with ai_bridge.hpp set_budget_global).
//   GameObjectWrapper  Build, Can_Garrison_Fire, Divert, Is_On_Diversion, Enable_Behavior, Enable_Dynamic_LOD,
//            Explore_Area, Force_Test_Space_Conflict, Get_AI_Power_Vs_Unit, Get_Affiliated_Indigenous_Type,
//            Get_All_Projectile_Types, Get_Current_Projectile_Type, Get_Build_Pad_Contents, Lock_Build_Pad_Contents,
//            Get_Energy, Get_Final_Blow_Player, Get_Rate_Of_Damage_Taken, Get_Time_Till_Dead, Is_In_Asteroid_Field,
//            Is_In_Ion_Storm, Is_In_Nebula, Release, Set_Prefer_Ground_Over_Space,
//            Set_Targeting_Stickiness_Time_Threshold
//   GameObjectTypeWrapper  Get_Bribe_Cost, Is_Obsolete
//   PlayerWrapper  Get_GameSpy_Stats_Player_ID, Give_Random_Sliceable_Tech
//   TaskForceClass  Add_Force, Add / Remove / Clear_Opportunity_Fire_Event_Subscription(s), Can_Garrison, Garrison,
//            Leave_Garrison, Get_AI_Power_Vs_Unit, Get_Type_Of_Unit, Set_All_Abilities_Autofire,
//            Set_Single_Ability_Autofire, Set_Targeting_Stickiness_Time_Threshold
//   Land/SpaceTaskForceClass  Find_Closest_Enemy;  LandTaskForceClass  Bombing_Run, Fire_Orbital_Bombardment
//   GalacticTaskForceClass  Refit_To_Definition;  FindTargetClass  Best_Of
//   LuaScriptWrapper  Call_Function, Get_Variable, Set_Variable, Is_Valid (ScriptWrapperHost below)
//   extras (not in the RE table): GlobalValueClass.Get / Set
//
// Host contract. Every hook is optional; without one the binding answers with the "not available" result named next
// to it (or the documented data fallback, marked [port]). The battle / galactic hosts set what their systems answer:
//   * ScriptHooks (script_hooks.hpp, by domain) on ObjectBridge::script_hooks - tactical systems (space fields, weather,
//     shields, diversion, builds / build pads, combat queries, land strikes) and the galactic tech / bribe queries;
//   * AiScriptHost / AiTacticalScriptHost virtuals with defaults (ai_bridge.hpp, ai_tactical_bridge.hpp) - task-force
//     membership, Best_Of, Refit_To_Definition, AI power, explore, bombing run / orbital bombardment;
//   * GlobalValueStore (below) - the session-wide GlobalValue table for VMs without an AI host;
//   * ScriptWrapperHost (below) - the VMs a LuaScriptWrapper refers to.
// Error discipline: as script_gaps.hpp ("SCRIPT ERROR: ..." / "SCRIPT WARNING: ..." messages, nil result) where the
// original logs; the argument errors legacy docs/re/LUA_API.md lists as raising helpers are script errors too
// (Call::script_error_stop, no Lua error: q6 t11, the rule of every family).
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "alamo/lua/ai_bridge.hpp"
#include "alamo/lua/script_hooks.hpp"  // #825: the hooks by domain
#include "alamo/objects/object_store.hpp"

namespace alamo {
class StateHasher;
class ByteWriter;
class ByteReader;
}

namespace alamo::lua {

class LuaVm;

// Space field kinds (Find_Nearest_Space_Field's "space field category mask": "Asteroid | Nebula | Ion_Storm").
inline constexpr uint32_t kFieldAsteroid = 1u, kFieldIonStorm = 2u, kFieldNebula = 4u;
// Parses a field mask string ('|' / ',' / space separated, case-insensitive: Asteroid, Asteroid_Field, Ion_Storm,
// IonStorm, Nebula); unknown words are ignored. 0 = nothing recognised.
uint32_t parse_space_field_mask(std::string_view text);

// BlockingStatus kind of a started bombing run (Ud::reserved; Ud::id = the player; vm_internal.hpp kinds 0..4 taken).
inline constexpr int32_t kBlockBombingRun = 5;

// Divert (§2.3): the unit's current move carries move flag 0x40. The values are bytes of the saves.
enum class Diversion : uint8_t {
    None = 0,
    Active = 1,   // the unit's move to RemainingObjectState::divert_goal
    Pending = 2,  // the host queued the order (AI lane): a diversion for the scripts, no move of the unit yet
};

// Per-object script state of the family (ObjectBridge::remaining_state, ordered by id).
struct RemainingObjectState {
    bool dynamic_lod = true;              // Enable_Dynamic_LOD (model +0x198, default on: legacy docs/re/RENDER.md)
    bool build_pad_locked = false;        // Lock_Build_Pad_Contents
    int8_t prefer_ground = -1;            // Set_Prefer_Ground_Over_Space; -1 = never set (record only)
    float stickiness = -1.0f;             // last Set_Targeting_Stickiness_Time_Threshold value; record only (the live
                                          // threshold is the combat system's, spawn 0.0)
    std::map<int32_t, bool> behaviors;    // Enable_Behavior calls (behaviour id -> last state; the effect is the store's counter)
    Diversion diversion = Diversion::None;
    Vec3 divert_goal{};                   // the goal reported right after the diversion move (Active)
    objects::ObjectId pad_uc = objects::kNoObjectId;     // Build without a host: the pad's under-construction object
};

// ---- GlobalValue (§1.5): string -> value map, saved with the game ----
class GlobalValueStore {
public:
    AiGlobalValue get(std::string_view name) const;  // Nil when unknown
    const AiGlobalValue* get_ptr(std::string_view name) const;  // nullptr when unknown (zero-copy)
    void set(std::string_view name, const AiGlobalValue& v);  // Nil erases
    void set(std::string_view name, AiGlobalValue&& v);       // move overload (avoids table deep copy)
    size_t size() const { return values_.size(); }
    void clear() { values_.clear(); }                 // game teardown / new game
    void hash(StateHasher& h) const;                  // name order
    void write(ByteWriter& w) const;                  // save (name order)
    bool read(ByteReader& r);                         // load (replaces the contents)

private:
    struct NameHash {
        using is_transparent = void;
        size_t operator()(std::string_view s) const noexcept { return std::hash<std::string_view>{}(s); }
    };
    struct NameEqual {
        using is_transparent = void;
        bool operator()(std::string_view a, std::string_view b) const noexcept { return a == b; }
    };
    std::unordered_map<std::string, AiGlobalValue, NameHash, NameEqual> values_;
};
// Hash layout of one value: kind (u8), number (f64), text (str); a Table adds its entry count and each key / value.
void hash_global_value(StateHasher& h, const AiGlobalValue& v);
// The process-wide store (0x140b0a060): standalone VMs only.
GlobalValueStore& process_global_values();
// GlobalValue.Get / Set resolve: the attached store, else the attached AI host (ai_bridge.hpp; [port] the AI worlds
// keep their own map so their CRC sections stay theirs), else the host fallback, else process_global_values(). nullptr detaches.
void attach_global_values(LuaVm& vm, GlobalValueStore* store);

// ---- LuaScriptWrapper: a handle on another script VM ----
class ScriptWrapperHost {
public:
    virtual ~ScriptWrapperHost() = default;
    // The live VM of script `id`, nullptr once it is gone (Is_Valid false). Every VM returned must be owned by the
    // calling VM's thread (the sim thread).
    virtual LuaVm* script_vm(int32_t id) = 0;
    // OI lua (STRATEGIC_GAPS §5.2): the id of the script running in `vm`, -1 when unknown. A script object (`Script`)
    // copied out of `vm` into another VM (LuaScriptWrapper Set_Variable / Call_Function arguments / results) becomes a
    // LuaScriptWrapper of this id there (nil for -1).
    virtual int32_t script_id(const LuaVm& /*vm*/) { return -1; }
};
// nullptr detaches. No production runtime attaches one (#2038): no binding hands a script its first LuaScriptWrapper
// (set_script_wrapper_global has no engine caller, GlobalValue refuses userdata, and copy_value only re-wraps a wrapper
// or a `Script` it already has), and docs/re/lua_api.json counts no LuaScriptWrapper call in the vanilla FoC or
// Thrawn's Revenge scripts. Attach a host together with the entry point that gives out wrappers, once the RE finds it.
void attach_script_wrapper_host(LuaVm& vm, ScriptWrapperHost* host);
// Pushes a LuaScriptWrapper for script `id` into `vm` and stores it in the global `name`.
void set_script_wrapper_global(LuaVm& vm, std::string_view name, int32_t id);

}  // namespace alamo::lua
