// Internals shared by the VM, the dispatcher and the binding implementations.
//
// Error discipline: Lua 5.0 raises errors with longjmp, which skips C++ destructors. So no Lua error
// is ever raised while a C++ object with a destructor is alive in a binding:
//   * binding implementations (ImplFn) never call lua_error / luaL_check*. q6 t11 (legacy docs/re/LUA_API.md "Binding error
//     model across all bindings"): a binding never raises a Lua error at all. An error-level diagnostic is
//     Call::script_error_stop (log, set the script's stop flag, return no values), a warning Call::script_warning (log
//     only);
//   * the dispatcher's outermost frame (no C++ locals) raises the Lua error for the port's own failures only (an
//     unbound binding, a C++ exception) after the implementation has returned and destroyed everything.
// Only allocation failures inside lua_push* can still longjmp out of an implementation.
#pragma once
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

// The vendored VM is compiled as C++ (engine/lua/CMakeLists.txt), so its headers are included with
// C++ linkage - no extern "C".
#include <lauxlib.h>
#include <lua.h>

LUA_API void alamo_lua_createtable(lua_State* L, int narray, int nrec);  // CMakeLists.txt patch on lapi.c

#include "alamo/core/bytes.hpp"
#include "alamo/core/profile.hpp"
#include "alamo/core/run_coverage.hpp"
#include "alamo/lua/ai_tactical_bridge.hpp"
#include "alamo/lua/bindings.hpp"
#include "alamo/lua/lua_vm.hpp"
#include "alamo/lua/presentation.hpp"

namespace alamo::lua {

struct AiArg;  // ai_bridge.hpp
class AiScriptHost;
class GlobalValueStore;
class LuaPlayerWorld;
class ObjectBridge;
class ScriptWrapperHost;
class StoryModel;
class StoryTable;

namespace detail {

// OPT2 t08 (measurement): profiler zone "lua.exec" = time of the outermost Lua execution on this thread (a chunk run,
// a call, a thread service, an AI event / global call); a call made inside it (a binding calling another VM) is part of
// it. Wall-clock and write-only like every profiler zone.
class ExecZone {
public:
    ExecZone() noexcept : outer_(depth()++ == 0), scope_(outer_ ? zone() : profile::kNoZone) {}
    ~ExecZone() { --depth(); }
    ExecZone(const ExecZone&) = delete;
    ExecZone& operator=(const ExecZone&) = delete;

private:
    static int& depth() noexcept {
        thread_local int d = 0;
        return d;
    }
    static profile::ZoneId zone() noexcept {
        static const profile::ZoneId z = profile::register_zone("lua.exec");
        return z;
    }
    bool outer_;
    profile::Scope scope_;
};

// [port] diagnostic: ALAMO_LUA_SLOW_MS=<ms> logs (Warn, "lua") every thread resume / AI event call that takes longer, with
// the script function and where it yielded. Wall-clock and write-only (a log line), so the simulation never sees it; unset
// or 0 = off. Finds the script behind a periodic hitch (a mod's AI plan that walks every object once in a while).
double slow_call_ms();  // the threshold, read once; 0 = off

class SlowCallTimer {
public:
    SlowCallTimer() noexcept : start_(slow_call_ms() > 0 ? profile::now_ns() : -1) {}
    // Milliseconds since construction when over the threshold, else 0.
    double over() const noexcept {
        if (start_ < 0) return 0;
        const double ms = static_cast<double>(profile::now_ns() - start_) / 1e6;
        return ms >= slow_call_ms() ? ms : 0;
    }

private:
    int64_t start_;
};
// With the threshold set, every engine binding call adds its time to a per-thread table (label -> calls, ns);
// binding_time_report() returns the heaviest entries since the last report and clears the table.
void note_binding_time(const char* label, int64_t ns);
std::string binding_time_report(size_t top = 6);
// Logs "slow call: <what> <ms>" when `t` is over the threshold.
void log_slow_call(const SlowCallTimer& t, std::string_view what);

// the runaway-script guard (LuaVmOptions::script_budget). A count hook armed on the lua_State that is about
// to run raises a Lua error tagged kRunawayTag after `budget` VM instructions; the error unwinds to the resume / pcall
// that started the run (only Lua's own frames: the hook fires inside luaV_execute). Armed around each entry and put
// back afterwards, so no hook is left on a state between runs (a saved state may not carry one, vm_persist.cpp). An entry
// nested in a run on the same state (its budget already armed) does not re-arm: it counts against the outer budget. Once
// a budget is spent the hook raises on every further instruction of that state until the arming entry restores it.
inline constexpr std::string_view kRunawayTag = "script_runaway";

// #1666 run coverage (alamo/core/run_coverage.hpp) of one VM, made when a coverage Recording is in scope at the VM's
// construction: the lines its scripts executed and its binding calls. Only the VM's owner thread writes it.
struct ScriptCoverage {
    std::map<std::string, std::vector<uint8_t>, std::less<>> lines;  // chunk name -> executed[line]
    const std::string* last_name = nullptr;  // the line hook's last chunk: most lines follow one of the same chunk
    std::vector<uint8_t>* last_lines = nullptr;
    std::vector<uint64_t> rows;                         // calls per binding row (binding_table())
    std::map<std::string, uint64_t, std::less<>> extra;  // calls of bindings without a row, by label
    void line(const char* source, int line);
};

void fill_coverage(const ScriptCoverage& c, coverage::Tables& t);
// "Name" for a global binding row, "Class.Name" for a method row (the unbound_hits / coverage spelling)
std::string binding_label(const BindingInfo& row);

// A state has one hook, so line coverage and the debugger (debugger.hpp) share it: with either on it also takes line
// events until the entry that armed it restores.
struct BudgetSave {
    lua_Hook hook = nullptr;
    int mask = 0;
    int count = 0;
    bool armed = false;  // this entry armed the budget (restore puts the saved hook back)
    ScriptCoverage* coverage = nullptr;  // the line hook's target before this entry armed
    bool debugged = false;  // this entry is on the debugger's list of running states
};
// Before `vm` runs `L`: its script_budget, coverage and the debugger. With none of them nothing is armed.
BudgetSave arm_script_budget(lua_State* L, LuaVm::Impl& vm);
void restore_script_budget(lua_State* L, const BudgetSave& saved);
inline bool is_runaway_error(std::string_view message) { return message.find(kRunawayTag) != std::string_view::npos; }

inline constexpr uint32_t kNoBinding = 0xFFFFFFFFu;
inline constexpr uint32_t kNoClass = 0xFFFFFFFFu;

// Every engine userdata (globals, game objects, types, players, the Script object).
struct Ud {
    uint32_t cls = kNoClass;      // class id (class_names())
    uint32_t binding = kNoBinding;  // global row for callable globals
    uint64_t value = 0;           // ObjectHandle value / TypeIndex
    int32_t id = 0;               // object id / player id
    int32_t reserved = 0;
};

struct Call;
using ImplFn = int (*)(Call&);

struct ImplEntry {
    BindingKind kind;
    const char* cls;  // Method owner; "" for globals
    const char* name;
    ImplFn fn;
};
std::span<const ImplEntry> implementations();  // bind_registry.cpp: all families below, concatenated in this order
// One table per binding family, each in its own file so families can be worked on in parallel.
std::span<const ImplEntry> impl_core();          // bind_engine.cpp: threads, random, debug, basic object/type/player
std::span<const ImplEntry> impl_objects();       // bind_objects.cpp: finding, spawning and commanding game objects
std::span<const ImplEntry> impl_players();       // bind_players.cpp: players, factions, credits, AI, perception
std::span<const ImplEntry> impl_story();         // bind_story.cpp: story events/flags, objectives, radar blips, timers
std::span<const ImplEntry> impl_presentation();  // bind_presentation.cpp: camera, cinematics, fades, fog, audio, UI
std::span<const ImplEntry> impl_ai();            // bind_ai.cpp: task forces, AI targets, plan budget, free store (A2)
std::span<const ImplEntry> impl_ai_tactical();   // bind_ai_tactical.cpp: land/space task-force orders, tactical queries (A1)
std::span<const ImplEntry> impl_script_gaps();   // bind_script_gaps.cpp: special weapons, TSW, cinematics, markup, parent mode (L1/S4 wave 2b)
std::span<const ImplEntry> impl_fog();           // bind_fog.cpp: FogOfWar.* and LuaFOWCellsClass.Undo_Reveal (fog follow-up)
std::span<const ImplEntry> impl_script_remaining();  // bind_script_remaining.cpp: the last unbound globals / methods (L1 final)

// L1/S4 wave 2b (legacy docs/re/SCRIPT_GAPS.md §1.4 / §1.5): Land/SpaceTaskForceClass.Fire_Special_Weapon(type_name, target) on the
// task force's units (unit-list order). For the tactical AI family's binding (bind_ai_tactical.cpp): pass the task
// force's units (AiScriptHost::tf_units) and its player (§1.5 upgrade gate; -1 = the first unit's owner). Pushes the
// result (the firing unit, or false / nothing on a script error) and returns the value count, like an ImplFn.
int task_force_fire_special_weapon(Call& c, bool space, const std::vector<objects::ObjectHandle>& units, int32_t player);
// bind_script_remaining_wrappers.cpp: the neutral player id (the galactic sim's, else the first neutral-faction player); -1 unknown.
int32_t neutral_player_id(Call& c);
// storyb t17 (legacy docs/re/STORYB_T17_SPAWNS_AND_DEATH.md §1.2 / §1.3 / §2.2 [H]): an effect object of `type` made for `parent` in the
// parent's store, at the parent's position and facing (+ `z_offset` and the type's Layer_Z_Adjust when `layer_z`), owned
// by `owner`. When the parent has a model (object_has_model) it is attached to it (dies with it, objects::SpawnParams::
// attach_parent); [port] the render attachment to a bone is not kept: the object draws at its own position.
objects::ObjectHandle spawn_attached_effect(Call& c, objects::ObjectHandle parent, objects::TypeIndex type, int32_t owner,
                                            float z_offset, bool layer_z);
// [port] retail tests the object's render model (obj +0x2a0); the port: the type names a model for the store's mode and
// is not a MARKER (markers make no model in the game).
bool object_has_model(Call& c, objects::ObjectHandle h);
// bind_script_remaining.cpp: calls GameObjectWrapper.<name> of `unit` with `nargs` arguments at stack index `first` (the
// task-force variants delegate to the object bindings). The results are dropped; returns the first result's truth (false
// on an error, whose message is discarded [port: the original logs per unit]).
bool call_object_method(Call& c, objects::ObjectHandle unit, const char* name, int first, int nargs);
// bind_objects_abilities.cpp, S7 t15 A1: GameObjectWrapper.Activate_Ability of `unit` with the script arguments at `first` (the
// task-force Activate_Ability, AI_TACTICAL §7.3); results dropped. True when the activation went through (the S9 command
// accepted the unit, or the event path issued it); false for a dead unit, an argument error or a refused activation.
bool object_activate_ability(Call& c, objects::ObjectHandle unit, int first, int nargs);
// bind_objects_orders.cpp: TaskForceClass.Set_Targeting_Priorities(set [, type or category filter]) applied to `units` through
// the object binding (script argument 1 = set name, 2 = optional filter).
void task_force_set_targeting_priorities(Call& c, const std::vector<objects::ObjectHandle>& units);

// OI lua (A1 ask 2). bind_ai.cpp: script argument i as an AI wrapper - an AITargetLocationWrapper -> its game object,
// a task force -> its first live unit. Returns 0 when the argument is not an AI wrapper, 1 when it is (out = null
// when it resolves to no live object, or no AI host is attached). The objects family's position arguments use it.
int ai_wrapper_object(Call& c, int i, objects::ObjectHandle& out);
// An AITargetLocationWrapper with no live object (a region / marker target): its host position [port]. False otherwise.
bool ai_target_position(Call& c, int i, Vec3& out);
// q6 t03 (legacy docs/re/LUA_API.md "Unit order bindings: target arguments"): argument i as an AITargetLocationWrapper.
//   is_target: the argument is one (false: anything else, nothing else filled);
//   dead:      no AI host, the target is not valid (the original's AI target +0x38 null), or its object is gone [port];
//   object:    its live game object (AI target vf+0x30), null for a region / marker target;
//   has_position / position: the object's position, else the host's target_position (vf+0x68).
struct AiTargetArg {
    bool is_target = false;
    bool dead = false;
    objects::ObjectHandle object{};
    bool has_position = false;
    Vec3 position{};
};
AiTargetArg ai_target_arg(Call& c, int i);
// A task force at argument i (any TaskForceClass kind): true and its live units in host order (empty without a host).
bool ai_task_force_units(Call& c, int i, std::vector<objects::ObjectHandle>& out);
// mcx8 t12, bind_ai.cpp: GiveDesireBonus through the attached AI host (AiScriptHost::give_desire_bonus). Pushes the
// blocking status and returns 1 when the host took it; 0 (nothing pushed) without a host or when it declined.
int ai_give_desire_bonus(Call& c, int32_t player, std::string_view goal, objects::ObjectHandle target, double bonus,
                         double seconds);
// bind_ai_tactical.cpp: EvaluatePerception(name, player [, target at target_index; 0 = none]) through the attached
// tactical AI host (AI targets and task forces accepted). Pushes the result and returns 1; -2 = no tactical host.
int tactical_evaluate_perception(Call& c, std::string_view name, int32_t player, int target_index);
// #1403 bind_ai_tactical.cpp: EvaluateTypeList's tactical evaluation through the attached tactical AI host
// (AiTacticalScriptHost::evaluate_type_list, target at target_index). 1 = out filled, 0 = failed, -2 = no host / not handled.
int tactical_evaluate_type_list(Call& c, int32_t player, int target_index,
                                const std::vector<AiTacticalScriptHost::TypeListQuery>& entries, std::vector<uint8_t>& out);
// lua_vm.cpp: the process-wide hooks of the patched Lua. Call before the first lua_State of a thread.
void install_lua_hooks();
// bindings.cpp: == and tostring() of engine userdata. They read only and run no Lua code.
bool same_userdata(const Ud& a, const Ud& b);
void describe_userdata(LuaVm::Impl& vm, const Ud& ud, char* buf, size_t cap);
// refixf t03, bind_fog.cpp: FOW_Object_Hidden 0x35f470(player, object, force) through the attached fog hooks
// (fog_bridge.hpp FogScriptHooks::object_hidden); false without fog.
bool object_fogged_for(Call& c, int32_t player, objects::ObjectHandle h, bool force);

// Class registry (sorted names; ids are indices). Built once from the binding table.
const std::vector<std::string>& class_names();
uint32_t class_id(std::string_view cls);

// q6 t11 (legacy docs/re/LUA_API.md "Mode gates", "Dead or null wrappers"): what the dispatcher checks before the implementation runs.
// The mode gate is tested first (an error), then the dead-wrapper rule of a GameObjectWrapper method.
enum class ModeGate : uint8_t {
    None,
    Tactical,  // error in a galactic mode (the VM's store, or the parent store for a parent-mode wrapper)
    Galactic,  // error in a tactical mode
};
enum class DeadRule : uint8_t {
    Silent,       // the default: returns nothing, no message, no flag
    Binding,      // the implementation tests it (Is_Valid = false, the unit orders, the proximity events)
    Error,        // script error "this object is already dead" (Call::script_error_stop)
    WarnNothing,  // warning "this object is dead!", returns nothing
    WarnZero,     // warning "this object is dead!", returns 0
    SilentZero,   // no message, returns 0 (Get_Shield, legacy docs/re/MCX8_BINDINGS_OBJECTS.md)
};

struct MethodSlot {
    uint32_t row = kNoBinding;  // binding row, kNoBinding for extra (implemented-only) methods
    uint32_t cls = kNoClass;    // owner
    uint32_t name_offset = 0;   // byte offset of method name inside `label`
    ImplFn fn = nullptr;        // nullptr = unbound stub
    std::string label;          // "GameObjectWrapper.Get_Position"
    ModeGate gate = ModeGate::None;
    DeadRule dead = DeadRule::Silent;  // GameObjectWrapper methods only
};
ModeGate global_gate(uint32_t row);
const std::vector<MethodSlot>& method_slots();
// Walks cls, its parents, then LuaUserVar. Returns an index into method_slots() or kNoBinding.
uint32_t find_method(uint32_t cls, std::string_view name);
ImplFn global_impl(uint32_t row);
// Row of a global by name (kNoBinding if not in the table).
uint32_t global_row(std::string_view name);

// #109 (chunk_cache.cpp): lua_load of a source chunk through the process-wide compiled-chunk cache. The heap after it
// is the parse's, object for object (serials, byte count, collector order, the parser's garbage), hit or miss.
int load_chunk(lua_State* L, std::string_view source, const char* chunk_name);

}  // namespace detail

struct ThreadRec {
    lua_State* co = nullptr;
    int ref = LUA_NOREF;  // keeps the coroutine alive (registry)
    std::string function;
    int nargs = 0;
    bool started = false;
    bool killed = false;
};

struct LuaVm::Impl {
    LuaVm* owner = nullptr;
    // Find_Nearest's candidates (bind_objects_globals.cpp): the objects of nearest_store at its stamp nearest_stamp that pass the
    // tests no call argument changes, newest first (rebuilt when the store's stamp moves)
    const void* nearest_store = nullptr;
    uint64_t nearest_stamp = 0;
    std::vector<objects::ObjectHandle> nearest_list;
    lua_State* L = nullptr;
    LuaHost host;
    LuaVmOptions options;
    double time = 0.0;
    uint32_t frame = 0;
    std::vector<std::string> messages, errors;
    uint32_t runaways = 0;          // runs stopped by options.script_budget
    std::vector<uint32_t> unbound;  // per binding row (binding_table())
    uint64_t unbound_total = 0;
    // #1666: null unless a coverage Recording was in scope when the VM was made; outside the Lua state (not saved)
    std::unique_ptr<detail::ScriptCoverage> coverage;
    std::shared_ptr<alamo::coverage::Recorder> coverage_recorder;
    // #109: LuaVm::set_bindings_blocked, and the binding calls it refused.
    bool bindings_blocked = false;
    uint64_t blocked_calls = 0;
    std::map<int32_t, ThreadRec> threads;  // id order = service order
    int32_t next_thread = 0;
    int32_t current_thread = -1;
    bool exit_requested = false;
    bool mp_free_random_warned = false;
    // L1/S4 wave 2b (Get_Parent_Mode_Object): which store host.store is while a binding runs - 0 the VM's own, 1 the
    // parent mode's (ObjectBridge::parent_store, swapped in by the dispatcher for a method of a parent-mode wrapper).
    // GameObjectWrapper Ud::reserved holds the store tag of its object.
    int32_t store_tag = 0;
    std::string save_error;  // N1: why the last LuaVm::write could not save ("" = it saved)
    bool touched = false;    // LuaVm::fresh() is !touched
    bool finalized_for_close = false;  // #1907: owner finalized all userdata; lua_close only frees memory
    // #918: the log of a VM with neither an attached log nor a host one (presentation_of), made on first use. Outside
    // the Lua state, so not in the saved image (nothing reads it but presentation(vm)).
    std::unique_ptr<PresentationLog> own_presentation;
    // Direct mirrors of registry host attachments (kept in sync by attach_* and LuaVm::read) so hot bindings
    // avoid hashing registry key strings on every call. Never saved independently (registry stays authoritative).
    struct AttachedHosts {
        ObjectBridge* objects = nullptr;
        LuaPlayerWorld* players = nullptr;
        AiScriptHost* ai = nullptr;
        AiTacticalScriptHost* ai_tactical = nullptr;
        GlobalValueStore* global_values = nullptr;
        ScriptWrapperHost* script_host = nullptr;
        StoryModel* story = nullptr;
        StoryTable* story_table = nullptr;
        int32_t ai_script_id = -1;
    };
    AttachedHosts attached;
    // Stamp-validated lookup indices for FindPlanet / Find_First_Object / Find_All_Objects_Of_Type / Get_All_Planets
    // (rebuilt lazily when store or store->stamp() moves; vectors stay in canonical newest-first order).
    struct QueryEntry {
        objects::ObjectHandle h{};
        uint32_t member = objects::kNone;
    };
    struct QueryCache {
        const void* store = nullptr;
        uint64_t stamp = 0;
        const void* rep_bridge = nullptr;
        bool rep_has_hook = false;
        bool own_seen = false;
        bool own_built = false;
        bool rep_built = false;
        bool planets_built = false;
        std::unordered_map<uint32_t, QueryEntry> first_own_type;
        std::unordered_map<uint32_t, std::vector<QueryEntry>> by_rep_type;
        std::vector<objects::ObjectHandle> planets;
    };
    QueryCache query_cache;

    void message(std::string line);
    void error(std::string line);
    void record_failure(std::string_view text);
    void kill_thread(int32_t id);  // marks; removal happens in reap()
    void reap();
    // Starts a thread running the function at absolute stack index fn_index of `from` with `nargs`
    // arguments copied from args_first... Returns the id, or -1 if fn_index is not a function.
    int32_t start_thread(lua_State* from, int fn_index, int args_first, int nargs, std::string name);
};

namespace detail {

// The log a presentation call of `vm` records into: the attached one (attach_presentation), else the host's
// (LuaHost::presentation), else the VM's own (Impl::own_presentation). None of them is in the VM's saved image.
PresentationLog& presentation_of(LuaVm::Impl& vm);

// One binding invocation. Script argument i (1-based) is at stack index first + i - 1.
struct Call {
    lua_State* L;
    LuaVm::Impl* vm;
    const Ud* self;  // the receiver (methods) or the global userdata (calls)
    int first;
    int nargs;
    const char* label = "";  // qualified binding name for the runtime diagnostics

    int idx(int i) const { return first + i - 1; }
    bool has(int i) const { return i >= 1 && i <= nargs; }
    bool is_number(int i) const { return has(i) && lua_type(L, idx(i)) == LUA_TNUMBER; }
    bool is_string(int i) const { return has(i) && lua_type(L, idx(i)) == LUA_TSTRING; }
    double number(int i) const { return lua_tonumber(L, idx(i)); }
    std::string_view string(int i) const {
        const char* s = lua_tostring(L, idx(i));
        return s ? std::string_view(s, lua_strlen(L, idx(i))) : std::string_view();
    }
    const Ud* userdata(int i, uint32_t cls) const;  // nullptr unless an engine userdata of `cls`
    // q6 t03 / t11 (legacy docs/re/LUA_API.md "What an error does to the script", "Binding error model across all bindings"): the
    // original's script error 0x248190, used for every error-level diagnostic of every binding. Logs "SCRIPT ERROR:
    // <text>" and sets the script's exited flag (+0x121, LuaVm::Impl::exit_requested, the flag ScriptExit sets), with no
    // Lua error: the binding returns nothing (returns 0), pcall succeeds, the calling thread runs on to its next yield,
    // and service_threads then resumes no other thread of the script and kills them all at the end of the pass; the
    // hosts release the script on exit_requested(). A binding that carries on after an error (a loop entry, a defaulted
    // argument) ignores the return value.
    int script_error_stop(const char* fmt, ...);
    // The original's warning 0x248620: logs "SCRIPT WARNING: <text>", sets no flag, returns 0 (nothing).
    enum class Warning { General, InvalidArgument };
    int script_warning(Warning kind, const char* fmt, ...);
    template <class... Args>
    int script_warning(const char* fmt, Args... args) {
        return script_warning(Warning::General, fmt, args...);
    }
};

// Pushers. Wrappers are cached per VM: the same engine entity gives the SAME userdata every time, so
// scripts can key tables by wrappers (Lua 5.0 table lookup is raw identity; __eq is not consulted).
//   objects: cache keyed by object id (ids are never reused), kept for the VM's lifetime (dead entries are not
//            dropped: cu14 t09); a stale entry (same id, other handle) is replaced;
//   types:   keyed by type index, kept for the VM's lifetime;
//   players and the other entity wrappers (story plots/events, ...): push_cached_userdata, keyed by
//            (class, key), kept for the VM's lifetime (their entities live as long as the session).
// Value wrappers (PositionWrapper, BlockingStatus, created instances) are new userdata per call.
void push_object(lua_State* L, LuaVm::Impl& vm, objects::ObjectHandle h);
// Fast batch path for Find_All_Objects_Of_Type / Get_All_Planets: fetch the object-cache table once, then push
// wrappers through it without re-probing LUA_REGISTRYINDEX on each object.
void push_object_cache_table(lua_State* L, const LuaVm::Impl& vm);
void push_object_in_cache(lua_State* L, LuaVm::Impl& vm, objects::ObjectHandle h, int cache_idx);
void push_member_view_in_cache(lua_State* L, LuaVm::Impl& vm, objects::ObjectHandle h, uint32_t index, int cache_idx);
// Whether a Lua search can see object `h`. Not the map decorations (objects::kFlagMapDecoration), which retail keeps in
// the secondary store no search reads [port]. Not a planet's primary starbase on the galactic map: retail has no object
// for it, 0x400b40 only writes its type, level and owner into the planet's data (+0x140, +0x148, +0x13c); the port keeps
// one (GalacticSim::starbase_type) (#1819).
inline bool script_visible(const objects::ObjectStore& st, objects::ObjectHandle h) {
    if ((st.flags(h) & objects::kFlagMapDecoration) != 0) return false;
    return st.mode() != objects::ModeKind::Galactic || !st.has_behavior(h, objects::beh::DummyStarBase);
}
// storyb t16 [port]: the store's objects a Lua search walks (script_visible), in store order.
std::vector<objects::ObjectHandle> script_objects(const objects::ObjectStore& st);
// L1/S4 wave 2b: the wrapper of object `h` of the parent mode's store (ObjectBridge::parent_store; nil without
// one). Its methods run on that store (the dispatcher swaps LuaVm::Impl::host.store, kParentStoreTag).
void push_parent_object(lua_State* L, LuaVm::Impl& vm, objects::ObjectHandle h);
objects::ObjectStore* parent_store(LuaVm::Impl& vm);  // nullptr without a bridge / parent store
// Pushes the cached wrapper of class ud.cls under `key` (exact integer in a double), creating it from
// `ud` when absent or when the cached payload differs.
void push_cached_userdata(lua_State* L, const Ud& ud, lua_Number key);
void push_type(lua_State* L, LuaVm::Impl& vm, uint32_t type_index);
// #144: after a heap read under a TypeRemapScope the type wrapper cache (keyed by type index) is keyed again by each
// wrapper's current index, so push_type finds the restored wrapper of a type.
void rekey_type_cache(lua_State* L);
void push_player(lua_State* L, LuaVm::Impl& vm, int32_t player_id);
bool object_alive(const LuaVm::Impl& vm, const Ud& ud);
objects::ObjectHandle object_handle(const Ud& ud);
// Saturating double -> int32 (truncation toward zero; NaN -> 0).
int32_t to_int(double d);

// GetEvent queue (one per VM, FIFO, kept in the Lua registry): appends the value at `fn_index` (a
// function, or a global function NAME resolved when GetEvent pops it) with the table at
// `params_index` as its GetEvent.Params() (0 = no parameters). bind_engine.cpp.
void queue_event(lua_State* L, int fn_index, int params_index);
// skai t15 (SKAI_T15_UNIT_DAMAGED §2.2): the same with a tag kept on the entry (field 3), and whether an entry with that
// tag is still waiting (not yet popped by GetEvent).
void queue_event_tagged(lua_State* L, int fn_index, int params_index, const std::string& tag);
bool queue_has_tag(lua_State* L, const std::string& tag);

// BlockingStatus kinds (Ud::reserved of a BlockingStatus userdata; BlockOnCommand polls IsFinished):
// 0 order / 1 reinforcement / 2 forever are answered by bind_objects_queries.cpp; the galactic waits by the
// players family (bind_players.cpp, galactic_block_finished; always finished in builds without it).
inline constexpr int32_t kBlockOrder = 0, kBlockReinforcement = 1, kBlockForever = 2;
inline constexpr int32_t kBlockStarbaseLevel = 3;    // WaitForStarbase(planet, level): id = planet object id, value = level
inline constexpr int32_t kBlockGroundbaseLevel = 4;  // WaitForGroundbase(planet, level)
// (5 = kBlockBombingRun, script_remaining.hpp.) S7 t15 A1: AbilityBlockStatus of GameObjectWrapper.Activate_Ability (count
// 1): id = object, value = ObjectBridge::watch_ability at creation; finished once the bridge counted a later signal 0x29 of
// the object, or the object is dead / dying / removed (bind_objects_queries.cpp).
inline constexpr int32_t kBlockAbility = 6;
bool galactic_block_finished(Call& c);  // c.self = the BlockingStatus

// OI follow-up t03/t04 (A1_READINGS §28.9): the object's movement lock (0x39ad40) as the bindings see it - a script
// Lock_Current_Orders, an ability's Disable_Movement share, or a running Divert move (bind_objects_state.cpp).
bool movement_locked(Call& c, objects::ObjectId id);

// --- P4 lua: FoC galactic special systems (bind_players.cpp; stubs without the players family) ---------------------
// GameObjectWrapper.Activate_Ability in a galactic script (Activate_Ability_Galactic 0x570670, P4_SIM_SYSTEMS 6.1): true
// when the VM's store is the galactic sim's (the trigger path ran; the caller returns a finished BlockingStatus), false
// otherwise (the caller continues with its tactical paths).
bool galactic_activate_ability(Call& c);
// L1P4_LUA_GAPS 1.1: the optional argument of the galactic Activate_Ability (GameObjectWrapper and GalacticTaskForce,
// bind_ai.cpp): 0 or 1 arguments, an object type given as a GameObjectTypeWrapper or a type name (case-insensitive).
// `filter` = that type (objects::kNone without an argument). False after a script error (logged, no unwind): more than
// one argument, an unknown type name, any other value (explicit nil included); the caller then fires nothing.
bool galactic_ability_type_arg(Call& c, const char* who, uint32_t& filter);
// GalacticSim::ground_activated_trigger(unit, planet row) for each pair still alive, in order (galactic scripts only).
// The task-force orders (Land_Units, GalacticTaskForce Activate_Ability) fire it in the AI host (engine/ai).
void galactic_trigger(Call& c, const std::vector<std::pair<objects::ObjectHandle, uint32_t>>& units);
// The campaign Must_Be_Bought_On_Black_Market gate of a unit ability (ABILITIES_HARDPOINTS 2.4, 0x39bbd0 =
// GalacticSim::bm_allows_unit_ability with special_name_crc(ability_name)); true without a galactic sim.
bool black_market_allows(Call& c, int32_t player, std::string_view ability_name, bool must_be_bought);
// --- end P4 lua ---

// Spawn_Unit at a planet in a galactic script (the VM's store is the galactic sim's, `location` is one of its
// planets): GalacticSim::spawn_unit, so the unit lives in the sim like a produced one (space units in the owner's orbit
// fleet, companies landed or in a new fleet, ground units on the surface, structures on the planet; one object per
// company: the members are the company's views, no member objects). Null when not handled (no galactic sim, not a
// planet, a type without a galactic role): the caller then creates the object directly.
objects::ObjectHandle galactic_spawn_unit(Call& c, uint32_t type, int32_t player, objects::ObjectHandle location);
// the container of an object of the galactic sim's store (GalacticSim::container_of: a unit's fleet, a
// stationary fleet's planet, a landed unit's / structure's planet), for VMs without an ObjectBridge::container_of hook
// (the galactic AI's plan and free-store VMs: the sim keeps fleet membership outside the store's container links).
// False when the VM's store is not a galactic sim's store.
bool galactic_container_of(Call& c, objects::ObjectHandle object, objects::ObjectHandle& out);

// Store tag of a GameObjectWrapper's object (Ud::reserved, LuaVm::Impl::store_tag): 0 the VM's store, 1 the parent
// mode's store (L1/S4 wave 2b, Get_Parent_Mode_Object).
inline constexpr int32_t kParentStoreTag = 1;

// refix t04 (L1P4_LUA_GAPS 1.3): company member views. The original's galactic company is a transport object carrying
// one object per Company_Units entry; the port's is ONE object of the company type (campaign.hpp "Company transports").
// A member view is a GameObjectWrapper of that company object standing for its Company_Units entry `index`: Ud::reserved
// = store tag (low byte) | kMemberViewFlag | index << 16. Galactic Find_All_Objects_Of_Type returns views for the entries
// that pass its filters (member type, category / properties masks, owner), Find_First_Object for member type
// names; Get_Type gives the member type, Get_Parent_Object the company's plain wrapper (the
// original's transport), the galactic Activate_Ability does nothing (a unit inside a transport). Every other method acts
// on the company object [port]. Views are cached in the object cache under object_cache_key (negative keys).
inline constexpr int32_t kStoreTagMask = 0xff;
inline constexpr int32_t kMemberViewFlag = 0x100;
// member views are made on demand for any Company_Units entry (the original keeps one object per entry, no
// cap); the index has 16 bits in Ud::reserved, so entries from 65536 on get no view (nil) - far above any company.
inline constexpr uint32_t kMaxMemberViews = 65536;  // limit: guard (16-bit index in Ud::reserved)
inline int32_t store_tag_of(const Ud& ud) { return ud.reserved & kStoreTagMask; }
inline bool is_member_view(const Ud& ud) { return (ud.reserved & kMemberViewFlag) != 0; }
inline uint32_t member_index(const Ud& ud) { return static_cast<uint32_t>(ud.reserved) >> 16; }
// The object-cache key of a GameObjectWrapper: its id, or for a member view -(id * 256 + index + 1) (index < 256, the
// keys used before mcx5) or -(2^40 + id * 65536 + index) (index >= 256): disjoint ranges, exact in a lua_Number.
lua_Number object_cache_key(const Ud& ud);
// Pushes the cached member view of company object `h`, Company_Units entry `index` (nil for a missing object).
void push_member_view(lua_State* L, LuaVm::Impl& vm, objects::ObjectHandle h, uint32_t index);
// A member view's member type (the company type's Company_Units[index]); objects::kNone for a plain wrapper.
uint32_t member_view_type(const LuaVm::Impl& vm, const Ud& ud);

void install_metatable(lua_State* L, LuaVm::Impl& vm);  // also sets global LuaWrapperMetaTable
void push_engine_userdata(lua_State* L, const Ud& ud);   // new userdata with the shared metatable
// with_script = false: only the binding-table globals (LuaVm::reinstall_engine_globals), not the `Script` object.
void install_globals(lua_State* L, LuaVm::Impl& vm, bool with_script = true);
// bind_engine.cpp: drops the GetEvent queue and the last event's parameters (LuaVm::pool_kill_threads).
void reset_event_queue(lua_State* L);
// bindings.cpp: sets registry[key] = nil without allocating or interning `key` when absent.
void clear_registry_entry_noalloc(lua_State* L, std::string_view key);
// bind_objects_proximity.cpp / lua_vm.cpp: per-VM Event_Object_In_Range registry table key.
inline constexpr char kProxKey[] = "alamo.objects.prox";
void install_math_library(lua_State* L, LuaVm::Impl& vm);  // math_lib.cpp

// ---- N1 save / load (vm_persist.cpp) ----
// C functions pushed at run time (not reachable from a fresh VM's globals / registry), by a stable name: a saved
// closure of one of them is restored by that name. Every family that pushes such a closure lists it here.
struct NamedCFunction {
    const char* name;
    lua_CFunction fn;
};
std::span<const NamedCFunction> runtime_cfunctions_bindings();      // bindings.cpp: bound method closures
std::span<const NamedCFunction> runtime_cfunctions_presentation();  // bind_presentation.cpp: block status tables

// The whole Lua heap of L (layout: vm_persist.cpp). vm_self = the light userdata the engine's closures carry (the
// VM's Impl). thread_index[i] = object index of threads[i] (coroutine states the engine holds). False + err when
// the state cannot be saved (w then holds nothing usable).
bool write_heap(lua_State* L, const void* vm_self, const std::vector<lua_State*>& threads,
                std::vector<uint32_t>& thread_index, ByteWriter& w, std::string& err);
// Parses and validates a heap written by write_heap (the rest of r: requires r.done()), then builds it as a NEW state
// (`out`); L_old is only read (registry attachments are taken from it). thread_states[i] = the state of object
// thread_index[i]. False + err on bad data; nothing is then allocated and L_old is untouched.
bool read_heap(ByteReader& r, lua_State* L_old, void* vm_self, lua_CFunction panic,
               const std::vector<uint32_t>& thread_index, std::vector<lua_State*>& thread_states, lua_State*& out,
               std::string& err);
LuaVm::HeapInfo heap_stats(lua_State* L);  // LuaVm::heap_info (reads the patched lstate.h G(L))
// The persistence name table's aliases ("name=saved name": names of a C function that is saved under another name,
// e.g. the shared dispatchers, or functions the linker folded together). Diagnostics / tests.
std::vector<std::string> cfunction_aliases();
lua_CFunction index_metamethod();  // the wrappers' __index; its closure holds kIndexUpvalues values (bindings.cpp)
constexpr int kIndexUpvalues = 3;  // the VM, then its weak and strong method cache tables

// A host pointer kept in the VM registry under a string key, as a light userdata (nullptr stores nil: detached). The
// attach_* functions set it, the families read it back (nullptr when nothing is attached).
inline void set_registry_ptr(lua_State* L, const char* key, void* p) {
    lua_pushstring(L, key);
    if (p)
        lua_pushlightuserdata(L, p);
    else
        lua_pushnil(L);
    lua_rawset(L, LUA_REGISTRYINDEX);
}
template <class T>
T* registry_ptr(lua_State* L, const char* key) {
    lua_pushstring(L, key);
    lua_rawget(L, LUA_REGISTRYINDEX);
    void* p = lua_type(L, -1) == LUA_TLIGHTUSERDATA ? lua_touserdata(L, -1) : nullptr;
    lua_pop(L, 1);
    return static_cast<T*>(p);
}

// Fixed class ids used by the implementations.
uint32_t cls_game_object();
uint32_t cls_type();
uint32_t cls_player();
uint32_t cls_script();
uint32_t cls_user_var();
uint32_t cls_position();  // PositionWrapper
uint32_t cls_target();    // AITargetLocationWrapper
// bind_ai.cpp: any task force class (TaskForceClass, GalacticTaskForceClass, SpaceTaskForceClass, LandTaskForceClass).
bool is_task_force_class(uint32_t cls);
// bind_ai.cpp: script argument i as the AI host sees it - a live game object, an AI target, a task force or a player
// (nothing present for a missing argument, a dead object or any other value).
AiArg ai_arg(Call& c, int i);

// bind_objects.cpp: a PositionWrapper is a value userdata (a new one per push; __eq compares the bits): x / y float
// bits in Ud::value (x low, y high), z float bits in Ud::id.
void push_position(lua_State* L, Vec3 p);
Vec3 position_of(const Ud& u);

// the small result helpers every binding family shares (were copied into each bind_*.cpp).
inline int push_nil(Call& c) {
    lua_pushnil(c.L);
    return 1;
}
inline int push_bool(Call& c, bool b) {
    lua_pushboolean(c.L, b ? 1 : 0);
    return 1;
}
inline bool is_bool(const Call& c, int i) { return c.has(i) && lua_type(c.L, c.idx(i)) == LUA_TBOOLEAN; }

// "something which defines a position" (legacy docs/re/LUA_API.md), one rule for every binding family (bind_objects.cpp):
//   GameObjectWrapper        alive: its position (`object` = it); dead: Dead;
//   PositionWrapper          its value;
//   AITargetLocationWrapper  its live object's position (`object` = it), else the AI host's target position (a region or
//                            marker target), else Dead (no AI host, an invalid target);
//   task force               its first live unit (`object` = it) [port], else Dead;
//   anything else            NotPosition.
// A family that accepts fewer kinds tests the argument's class itself before converting it.
enum class PosArg : uint8_t { Ok, Dead, NotPosition };
PosArg position_arg(Call& c, int i, Vec3& out, objects::ObjectHandle* object = nullptr);

}  // namespace detail
}  // namespace alamo::lua
