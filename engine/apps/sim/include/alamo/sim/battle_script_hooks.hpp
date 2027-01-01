#pragma once
// #815 (ARCH3): one wiring of the battle script hooks. Every Lua VM that runs inside a tactical battle - the tactical story
// VMs and the game-object script VMs (one bridge, CampaignBattles::story_bridge_begin) and the tactical AI VMs (BattleAi) -
// gets its battle hooks of lua::ObjectBridge, lua::ScriptHooks (its domain structs) and lua::FogScriptHooks
// from wire_battle_script_hooks. Which VM gets which hook is battle_script_hook_table() (battle_script_hooks.cpp); the
// wiring reads it, and alamo_sim_battle_story_tests checks the wired sets against it.
//
// Not here: the lifecycle hooks of make_object_bridge (battle_object_bridge.hpp, already one function), the pointers a host
// sets (pipeline, anim, script_hooks, fog, transports), and the AI lane's layers on top of the live hooks
// (BattleAi: the captured-view reads, wrap_lane_hooks' queued writes).
#include <cstdint>
#include <functional>
#include <span>
#include <string_view>

#include "alamo/lua/fog_bridge.hpp"
#include "alamo/lua/object_bridge.hpp"
#include "alamo/lua/script_gaps.hpp"
#include "alamo/lua/script_remaining.hpp"

namespace alamo::sim {

class SimHost;
class TacticalBattle;
class TacticalMode;

// The VM a bridge serves. ObjectScripts: the story bridge when the host also runs game-object scripts (the story hooks plus
// the table's object_scripts column).
enum class BattleVm : uint8_t { Story, ObjectScripts, Ai };

// How a VM gets a hook: not at all, from the battle (the one implementation in battle_script_hooks.cpp), or from the VM
// host's own function in BattleScriptHookSource.
enum class HookWire : uint8_t { none, battle, host };

struct BattleScriptHookRow {
    std::string_view name;  // "Struct.hook": ObjectBridge, a domain struct of lua::ScriptHooks, FogScriptHooks
    HookWire story;
    HookWire object_scripts;  // added to the story hooks when the host runs object scripts
    HookWire ai;
    // #816: why a hook the story or object-script VMs get is not wired for the AI VMs (empty: wired for them, or story-only
    // host plumbing with no AI counterpart). kNoShippedAiCaller: #808's script scan found no battle-AI caller.
    std::string_view ai_unwired_reason{};
};
inline constexpr std::string_view kNoShippedAiCaller = "no shipped AI script reaches it; behaviour change without evidence";
std::span<const BattleScriptHookRow> battle_script_hook_table();
// The row's wire for `vm` (ObjectScripts: the story column, else the object_scripts column); none for an unknown hook.
HookWire battle_script_hook_wire(BattleVm vm, std::string_view name);

// Where the hooks find the battle when a script calls one.
struct BattleScriptHookSource {
    std::function<TacticalBattle*()> battle;  // null: the hook gives its "no battle" answer
    std::function<TacticalMode*()> mode;      // the battle's mode; null likewise
    // a script handle's battle object id (the story VMs: the mode store's slot id; the AI VMs: kNoObjectId unless it exists)
    std::function<objects::ObjectId(objects::ObjectHandle)> id_of;
    SimHost* host = nullptr;  // random(), frame(), ship names
    // The VM host's own hooks (HookWire::host rows).
    std::function<bool(objects::ObjectHandle, Vec3)> move_to;
    std::function<void()> resume_hyperspace_in;
    std::function<int()> battle_planet_corruption;
    std::function<lua::PreventAiResult(objects::ObjectHandle, bool)> prevent_ai_usage;
    std::function<bool(std::string_view, int32_t, objects::ObjectHandle, double&)> evaluate_object;
    std::function<bool(std::string_view, int32_t, double&)> evaluate_player;
    std::function<void(bool fow_active, bool render_option)> fog_set_globals;
};

struct BattleScriptHookSlots {
    lua::ObjectBridge& bridge;
    lua::ScriptHooks& hooks;  // #825: every domain struct's hooks
    lua::FogScriptHooks* fog = nullptr;
};

// Sets every hook the table gives `vm`; leaves the others as they are.
void wire_battle_script_hooks(BattleVm vm, BattleScriptHookSource source, const BattleScriptHookSlots& out);

}  // namespace alamo::sim
