// Binding registry, class table, the shared wrapper metatable and the dispatcher.
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <exception>
#include <map>
#include <unordered_map>

#include "alamo/lua/object_bridge.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "vm_internal.hpp"
#ifdef ALAMO_DEV_TOOLS
#include "debugger.hpp"
#endif

#include "lobject.h"
#include "lstate.h"
#include "ltable.h"

namespace alamo::lua {

namespace {

constexpr BindingInfo kTable[] = {
#include "binding_table.inc"
};

constexpr std::string_view kHostValues[] = {"AITarget",       "FreeStore", "LastService", "LastUnitService",
                                            "Object",         "PlanDefinitionLoad", "PlayerObject", "Target"};

// L1 final: class-less globals that are objects with methods get a port class (their methods are extras).
constexpr std::pair<std::string_view, const char*> kPortGlobalClasses[] = {{"GlobalValue", "GlobalValueClass"}};

// Wrapper classes that derive from another wrapper class (methods are inherited).
constexpr std::pair<std::string_view, std::string_view> kParents[] = {
    {"GalacticTaskForceClass", "TaskForceClass"},
    {"LandTaskForceClass", "TaskForceClass"},
    {"SpaceTaskForceClass", "TaskForceClass"},
};

constexpr std::string_view kFixedClasses[] = {"GameObjectTypeWrapper", "GameObjectWrapper", "LuaScriptClass",
                                              "LuaUserVar", "PlayerWrapper"};

// q6 t11 (legacy docs/re/LUA_API.md "Mode gates"): globals that are a script error outside their mode. The bindings that test it
// themselves with their own text (Find_Nearest, Create_Cinematic_Transport, Spawn_Special_Weapon, ...) are listed too:
// the dispatcher's test runs first.
constexpr std::string_view kTacticalGlobals[] = {
    "Allow_Localized_SFX",      "Are_On_Opposite_Sides_Of_Shield", "Camera_To_Follow",
    "Create_Cinematic_Transport", "Enable_Distance_Fog",           "Enable_Fog",
    "Find_Hint",                "Find_Nearest",                    "Find_Nearest_Space_Field",
    "Get_Most_Defended_Position", "Hide_Object",                   "Hide_Sub_Object",
    "Point_Camera_At",          "Project_By_Unit_Range",           "Promote_To_Space_Cinematic_Layer",
    "Reinforce_Unit",           "Rotate_Camera_By",                "Rotate_Camera_To",
    "Scroll_Camera_To",         "Set_Cinematic_Environment",       "Set_New_Environment",
    "Spawn_Special_Weapon",     "Start_Cinematic_Space_Retreat",   "Weather_Audio_Pause",
    "Zoom_Camera"};
constexpr std::string_view kGalacticGlobals[] = {"Find_Path"};
using detail::DeadRule;
using detail::ModeGate;
// Methods with a mode or object-kind gate the dispatcher tests ("Class.Method"). The galactic-object / planet / fleet
// gates of Get_Planet_Location, Is_Planet_Destroyed, Get_Next_Starbase_Type and Invade need the object, so a dead wrapper
// cannot fail them: Get_Planet_Location is gated on the mode here, the others in their bindings. Attack_Target tests its
// own gate (bind_objects_orders.cpp).
constexpr std::pair<std::string_view, ModeGate> kMethodGates[] = {
    {"GameObjectWrapper.Get_Energy", ModeGate::Tactical},     {"GameObjectWrapper.Get_Hull", ModeGate::Tactical},
    {"GameObjectWrapper.Get_Health", ModeGate::Tactical},  // the same function as Get_Hull (MCX8_BINDINGS_OBJECTS)
    {"GameObjectWrapper.Get_Shield", ModeGate::Tactical},     {"GameObjectWrapper.Hyperspace_Away", ModeGate::Tactical},
    {"GameObjectWrapper.Make_Invulnerable", ModeGate::Tactical}, {"GameObjectWrapper.Stop", ModeGate::Tactical},
    {"GameObjectWrapper.Teleport", ModeGate::Tactical},       {"GameObjectWrapper.Teleport_And_Face", ModeGate::Tactical},
    {"GameObjectWrapper.Get_Planet_Location", ModeGate::Galactic},
    {"PlayerWrapper.Get_Space_Station", ModeGate::Tactical},  {"TaskForceClass.Get_AI_Power_Vs_Unit", ModeGate::Tactical},
};
// Gated bindings that carry their own recovered text for the mode error (their implementations test the finer mode -
// space / land - themselves with the same text); the dispatcher's gate uses it instead of the generic "this command is
// only supported in ..." text. Keyed by the global or method name.
constexpr std::pair<std::string_view, const char*> kGateTexts[] = {
    {"Find_Nearest", "Find_Nearest - this function may only be used in tactical modes."},
    {"Promote_To_Space_Cinematic_Layer", "Command only valid in a tactical game."},  // mcx6 (MCX6_T05_CINEMATIC_BINDINGS §3)
    {"Find_Nearest_Space_Field", "Find_Nearest_Space_Field -- may only be used in space mode"},
    {"Are_On_Opposite_Sides_Of_Shield", "Are_On_Opposite_Sides_Of_Shield -- only valid in land mode"},
    {"Spawn_Special_Weapon", "Spawn_Special_Weapon -- only available in space tactical mode"},
    {"Create_Cinematic_Transport", "Create_Cinematic_Transport -- only available in land tactical mode"},
    {"Start_Cinematic_Space_Retreat", "Start_Cinematic_Space_Retreat -- only available in space tactical mode"},
    {"Get_Energy", "GameObjectWrapper::Get_Energy -- only valid in tactical mode"},
    {"Hyperspace_Away", "GameObjectWrapper::Hyperspace_Away -- only valid in space mode"},
    {"Get_AI_Power_Vs_Unit", "Get_AI_Power_Vs_Unit -- only valid in tactical mode"},
    // mcx8 t12 (legacy docs/re/MCX8_BINDINGS_OBJECTS.md, Hide_Object / Get_Hull / Get_Shield) [H]: Hide_Object's copy-pasted
    // prefix; Get_Health is registered to Get_Hull's function, so it prints "Get_Hull".
    {"Hide_Object", "LuaTransitionCinematicTargetKey -- Command only valid in a tactical game."},
    {"Get_Hull", "GameObjectWrapper::Get_Hull -- this command is only supported in tactical modes."},
    {"Get_Health", "GameObjectWrapper::Get_Hull -- this command is only supported in tactical modes."},
    {"Get_Shield", "GameObjectWrapper::Get_Shield -- this command is only supported in tactical modes."},
};
// legacy docs/re/LUA_API.md "Dead or null wrappers": GameObjectWrapper methods whose dead wrapper is not the silent default.
constexpr std::pair<std::string_view, DeadRule> kDeadRules[] = {
    // the implementation tests it
    {"Is_Valid", DeadRule::Binding}, {"Is_Pool_Safe", DeadRule::Binding}, {"Service_Wrapper", DeadRule::Binding},
    // q6 t03 unit orders (Attack_Target returns nothing, Move_Internal reports a script error after its mode gate)
    {"Attack_Target", DeadRule::Binding}, {"Move_To", DeadRule::Binding}, {"Attack_Move", DeadRule::Binding},
    {"Guard_Target", DeadRule::Binding},
    // q6 t12 (OBJECT_SCRIPTS §4.3): the proximity events do nothing on a dead object
    {"Event_Object_In_Range", DeadRule::Binding}, {"Cancel_Event_Object_In_Range", DeadRule::Binding},
    // error "already dead"
    {"Are_Engines_Online", DeadRule::Error}, {"Contains_Hero", DeadRule::Error}, {"Fire_Special_Weapon", DeadRule::Error},
    {"Get_Build_Pad_Contents", DeadRule::Error}, {"Get_Contained_Heroes", DeadRule::Error}, {"Get_Distance", DeadRule::Error},
    {"Get_Starbase_Level", DeadRule::Error}, {"Sell", DeadRule::Error},
    // warning "this object is dead!"
    {"Change_Owner", DeadRule::WarnNothing}, {"Despawn", DeadRule::WarnNothing},
    {"Mark_Parent_Mode_Object_For_Death", DeadRule::WarnNothing}, {"Set_Importance", DeadRule::WarnNothing},
    {"Set_Selectable", DeadRule::WarnNothing}, {"Take_Damage", DeadRule::Binding},  // warns after its count check
    {"Set_Targeting_Priorities", DeadRule::WarnNothing}, {"Set_Targeting_Stickiness_Time_Threshold", DeadRule::WarnNothing},
    {"Get_Rate_Of_Damage_Taken", DeadRule::WarnZero}, {"Get_Time_Till_Dead", DeadRule::WarnZero},
    // mcx8 t12 (legacy docs/re/MCX8_BINDINGS_OBJECTS.md) [H]: Take_Damage / Is_Ability_Ready test the argument count before the
    // dead wrapper, Get_Name answers "" for a dead wrapper (the bindings test it); a dead Get_Shield is 0, no message.
    {"Get_Name", DeadRule::Binding}, {"Is_Ability_Ready", DeadRule::Binding}, {"Get_Shield", DeadRule::SilentZero},
};

template <class List>
bool listed(const List& list, std::string_view name) {
    return std::find(std::begin(list), std::end(list), name) != std::end(list);
}

struct Registry {
    std::vector<std::string> classes;  // sorted
    std::vector<uint32_t> parent;
    std::vector<detail::MethodSlot> slots;
    std::vector<std::map<std::string, uint32_t, std::less<>>> methods_by_class;  // lookup only
    // per class, its methods and its ancestors' (the nearest class's slot): find_method's answer in one hash lookup
    struct NameHash {
        using is_transparent = void;
        size_t operator()(std::string_view v) const { return std::hash<std::string_view>{}(v); }
    };
    std::vector<std::unordered_map<std::string, uint32_t, NameHash, std::equal_to<>>> resolved_by_class;
    std::vector<detail::ImplFn> global_fn;  // per table row (globals only)
    std::vector<detail::ModeGate> global_gate;  // per table row (globals only)
    std::map<std::string, uint32_t, std::less<>> global_rows;
    // Classes whose wrappers are pinned in VM registry caches / globals for the VM's lifetime: their bound-method
    // closures can safely live in a strong cache so GC cycles don't wipe and reallocate hot method closures.
    std::vector<uint8_t> pinned_class;
    uint32_t user_var = detail::kNoClass;

    Registry() {
        std::vector<std::string> names(std::begin(kFixedClasses), std::end(kFixedClasses));
        for (const BindingInfo& b : kTable)
            if (*b.cls) names.emplace_back(b.cls);
        for (const detail::ImplEntry& e : detail::implementations())
            if (*e.cls) names.emplace_back(e.cls);
        std::sort(names.begin(), names.end());
        names.erase(std::unique(names.begin(), names.end()), names.end());
        classes = names;
        user_var = id("LuaUserVar");
        parent.assign(classes.size(), user_var);
        parent[user_var] = detail::kNoClass;
        for (const auto& [c, p] : kParents)
            if (id(c) != detail::kNoClass) parent[id(c)] = id(p);
        methods_by_class.resize(classes.size());

        global_fn.assign(std::size(kTable), nullptr);
        global_gate.assign(std::size(kTable), detail::ModeGate::None);
        for (uint32_t row = 0; row < std::size(kTable); ++row) {
            const BindingInfo& b = kTable[row];
            if (b.kind == BindingKind::Global) {
                global_rows.emplace(b.name, row);
                global_fn[row] = find_impl(BindingKind::Global, "", b.name);
                if (listed(kTacticalGlobals, b.name)) global_gate[row] = detail::ModeGate::Tactical;
                if (listed(kGalacticGlobals, b.name)) global_gate[row] = detail::ModeGate::Galactic;
            } else {
                add_slot(row, id(b.cls), b.name, find_impl(BindingKind::Method, b.cls, b.name));
            }
        }
        for (const detail::ImplEntry& e : detail::implementations()) {
            if (e.kind != BindingKind::Method) continue;
            const uint32_t c = id(e.cls);
            if (methods_by_class[c].count(e.name)) continue;
            add_slot(detail::kNoBinding, c, e.name, e.fn);
        }
        resolved_by_class.resize(classes.size());
        for (uint32_t cls = 0; cls < classes.size(); ++cls)
            for (uint32_t c = cls; c != detail::kNoClass && c < classes.size(); c = parent[c])
                for (const auto& [name, slot] : methods_by_class[c]) resolved_by_class[cls].emplace(name, slot);  // nearest first
        pinned_class.assign(classes.size(), 0);
        // Pin only low-cardinality / singleton wrapper classes in the strong method cache (upvalue 3). High-cardinality
        // or transient wrappers (GameObjectWrapper, GameObjectTypeWrapper, AITargetLocationWrapper, StoryEventWrapper,
        // TaskForceClass subclasses, BudgetWrapper) stay in the weak ("kv") cache (upvalue 2) so transient wrappers do
        // not inflate Lua 5.0's stop-the-world GC mark graph.
        static constexpr std::string_view kPinnedClasses[] = {
            "PlayerWrapper", "LuaScriptClass", "StoryPlotWrapper", "GalacticFreeStoreClass", "AIFreeStoreClass"};
        for (const std::string_view pc : kPinnedClasses)
            if (const uint32_t cid = id(pc); cid != detail::kNoClass) pinned_class[cid] = 1;
    }
    uint32_t id(std::string_view c) const {
        const auto it = std::lower_bound(classes.begin(), classes.end(), c);
        return (it != classes.end() && *it == c) ? static_cast<uint32_t>(it - classes.begin()) : detail::kNoClass;
    }
    static detail::ImplFn find_impl(BindingKind kind, std::string_view cls, std::string_view name) {
        for (const detail::ImplEntry& e : detail::implementations())
            if (e.kind == kind && cls == e.cls && name == e.name) return e.fn;
        return nullptr;
    }
    void add_slot(uint32_t row, uint32_t cls, std::string_view name, detail::ImplFn fn) {
        detail::MethodSlot s;
        s.row = row;
        s.cls = cls;
        s.name_offset = static_cast<uint32_t>(classes[cls].size() + 1);
        s.fn = fn;
        s.label = classes[cls] + "." + std::string(name);
        for (const auto& [label, gate] : kMethodGates)
            if (label == s.label) s.gate = gate;
        if (classes[cls] == "GameObjectWrapper")
            for (const auto& [method, rule] : kDeadRules)
                if (method == name) s.dead = rule;
        methods_by_class[cls].emplace(std::string(name), static_cast<uint32_t>(slots.size()));
        slots.push_back(std::move(s));
    }
};

const Registry& reg() {
    static const Registry r;
    return r;
}

}  // namespace

std::span<const BindingInfo> binding_table() { return kTable; }

const char* to_string(BindingEffect e) {
    switch (e) {
        case BindingEffect::Full: return "full";
        case BindingEffect::Recorded: return "recorded";
        case BindingEffect::NoopRetail: return "noop-retail";
        case BindingEffect::NoopGap: return "noop-gap";
        case BindingEffect::Partial: return "partial";
    }
    return "?";
}

bool binding_effect_gap(const BindingInfo& b) {
    if (b.effect == BindingEffect::NoopGap || b.effect == BindingEffect::Partial) return true;
    return b.effect == BindingEffect::Recorded && (b.consumer == nullptr || b.consumer[0] == '\0');
}

bool is_host_value_global(std::string_view name) {
    return std::find(std::begin(kHostValues), std::end(kHostValues), name) != std::end(kHostValues);
}

// binding-effect: Declare_Goal_Type noop-retail not registered by the exe, so the global stays nil (legacy docs/re/MCX8_BINDINGS_PLAYERS_STORY.md "Declare_Goal_Type") [H]
bool is_unregistered_global(std::string_view name) { return name == "Declare_Goal_Type"; }

bool binding_implemented(const BindingInfo& b) {
    const Registry& r = reg();
    if (b.kind == BindingKind::Global) {
        if (is_unregistered_global(b.name)) return true;  // nil, as retail
        const auto it = r.global_rows.find(std::string_view(b.name));
        return it != r.global_rows.end() && r.global_fn[it->second] != nullptr;
    }
    const uint32_t s = detail::find_method(r.id(b.cls), b.name);
    return s != detail::kNoBinding && r.slots[s].fn != nullptr && r.slots[s].cls == r.id(b.cls);
}

BindingCoverage binding_coverage() {
    BindingCoverage c;
    for (const BindingInfo& b : kTable) {
        c.calls_total += b.calls;
        const bool host = b.kind == BindingKind::Global && is_host_value_global(b.name);
        const bool impl = !host && binding_implemented(b);
        if (b.kind == BindingKind::Global) {
            ++c.globals;
            if (host) ++c.host_values;
            if (impl) ++c.globals_implemented;
        } else {
            ++c.methods;
            if (impl) ++c.methods_implemented;
        }
        if (impl) c.calls_implemented += b.calls;
    }
    for (const detail::MethodSlot& s : reg().slots)
        if (s.row == detail::kNoBinding) ++c.extra_methods;
    return c;
}

std::string binding_coverage_report() {
    const BindingCoverage c = binding_coverage();
    std::string out;
    char line[512];
    std::snprintf(line, sizeof line,
                  "Lua binding coverage (docs/re/lua_api.json)\n"
                  "globals %u: implemented %u, host values %u, unbound %u\n"
                  "methods %u: implemented %u, unbound %u (+%u implemented methods missing from the RE table)\n"
                  "RE call sites covered: %llu of %llu\n\n",
                  c.globals, c.globals_implemented, c.host_values, c.globals - c.globals_implemented - c.host_values,
                  c.methods, c.methods_implemented, c.methods - c.methods_implemented, c.extra_methods,
                  static_cast<unsigned long long>(c.calls_implemented), static_cast<unsigned long long>(c.calls_total));
    out += line;
    for (const BindingInfo& b : kTable) {
        const char* status = (b.kind == BindingKind::Global && is_host_value_global(b.name)) ? "host-value"
                             : binding_implemented(b)                                          ? "implemented"
                                                                                               : "unbound";
        if (b.kind == BindingKind::Global)
            std::snprintf(line, sizeof line, "global %-12s %-40s calls %5u  class %s\n", status, b.name, b.calls,
                          *b.cls ? b.cls : "-");
        else
            std::snprintf(line, sizeof line, "method %-12s %s.%s  calls %u\n", status, b.cls, b.name, b.calls);
        out += line;
    }
    for (const detail::MethodSlot& s : reg().slots)
        if (s.row == detail::kNoBinding) out += "method extra        " + s.label + "\n";
    return out;
}

namespace detail {

const std::vector<std::string>& class_names() { return reg().classes; }
uint32_t class_id(std::string_view cls) { return reg().id(cls); }
const std::vector<MethodSlot>& method_slots() { return reg().slots; }

uint32_t find_method(uint32_t cls, std::string_view name) {
    const Registry& r = reg();
    if (cls == kNoClass || cls >= r.resolved_by_class.size()) return kNoBinding;
    const auto it = r.resolved_by_class[cls].find(name);
    return it != r.resolved_by_class[cls].end() ? it->second : kNoBinding;
}

ImplFn global_impl(uint32_t row) { return row < reg().global_fn.size() ? reg().global_fn[row] : nullptr; }
ModeGate global_gate(uint32_t row) { return row < reg().global_gate.size() ? reg().global_gate[row] : ModeGate::None; }

uint32_t global_row(std::string_view name) {
    const auto it = reg().global_rows.find(name);
    return it == reg().global_rows.end() ? kNoBinding : it->second;
}

uint32_t cls_game_object() {
    static const uint32_t c = class_id("GameObjectWrapper");
    return c;
}
uint32_t cls_type() {
    static const uint32_t c = class_id("GameObjectTypeWrapper");
    return c;
}
uint32_t cls_player() {
    static const uint32_t c = class_id("PlayerWrapper");
    return c;
}
uint32_t cls_script() {
    static const uint32_t c = class_id("LuaScriptClass");
    return c;
}
uint32_t cls_user_var() {
    static const uint32_t c = class_id("LuaUserVar");
    return c;
}
uint32_t cls_position() {
    static const uint32_t c = class_id("PositionWrapper");
    return c;
}
uint32_t cls_target() {
    static const uint32_t c = class_id("AITargetLocationWrapper");
    return c;
}

int32_t to_int(double d) {
    if (!(d == d)) return 0;
    if (d >= 2147483647.0) return 2147483647;
    if (d <= -2147483648.0) return -2147483647 - 1;
    return static_cast<int32_t>(d);
}

int Call::script_error_stop(const char* fmt, ...) {
    char buf[640];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
#ifdef ALAMO_DEV_TOOLS
    if (debug::attached()) debug::script_stopped(buf);
#endif
    vm->message(std::string("SCRIPT ERROR: ") + buf);
    if (vm->coverage_recorder) vm->coverage_recorder->count(coverage::Table::BindingRejections, label, buf);
    vm->exit_requested = true;
    return 0;
}

int Call::script_warning(Warning kind, const char* fmt, ...) {
    char buf[640];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    vm->message(std::string("SCRIPT WARNING: ") + buf);
    if (kind == Warning::InvalidArgument && vm->coverage_recorder)
        vm->coverage_recorder->count(coverage::Table::BindingRejections, label, buf);
    return 0;
}

const Ud* Call::userdata(int i, uint32_t cls) const {
    if (!has(i)) return nullptr;
    const ::TObject* o = L->base + (idx(i) - 1);
    if (o >= L->top || !ttisuserdata(o) || uvalue(o)->uv.len != sizeof(Ud)) return nullptr;
    const auto* ud = static_cast<const Ud*>(static_cast<const void*>(uvalue(o) + 1));
    return ud->cls == cls ? ud : nullptr;
}

objects::ObjectHandle object_handle(const Ud& ud) { return objects::ObjectHandle{ud.value}; }

// L1/S4 wave 2b: a wrapper of another store (Ud::reserved = its store tag, LuaVm::Impl::store_tag) is not alive for
// the store the binding runs on: its handle means nothing there.
bool object_alive(const LuaVm::Impl& vm, const Ud& ud) {
    const objects::ObjectStore* st = vm.host.store;
    const objects::ObjectHandle h = object_handle(ud);
    return store_tag_of(ud) == vm.store_tag && st && h && st->alive(h) && st->id(h) == ud.id;
}

namespace {

// The parent mode's store (Get_Parent_Mode_Object wrappers): the attached ObjectBridge's parent_store.
objects::ObjectStore* parent_store_of(LuaVm::Impl& vm) {
    const ObjectBridge* b = vm.attached.objects;
    return b ? b->parent_store : nullptr;
}

// The store a game-object wrapper belongs to, from outside a binding (tostring).
const objects::ObjectStore* wrapper_store(LuaVm::Impl& vm, const Ud& ud) {
    if (store_tag_of(ud) == vm.store_tag) return vm.host.store;
    return store_tag_of(ud) == kParentStoreTag ? parent_store_of(vm) : nullptr;
}

bool alive_in(const objects::ObjectStore* st, const Ud& ud) {
    const objects::ObjectHandle h = object_handle(ud);
    return st && h && st->alive(h) && st->id(h) == ud.id;
}

const char kMetaKey[] = "alamo.meta";
const char kObjCacheKey[] = "alamo.objcache";
const char kGlobalNamesKey[] = "alamo.gnames";  // install_globals: the engine globals' names, row order
const char kObjCacheParentKey[] = "alamo.objcache.parent";  // wave 2b: parent-mode wrappers (Get_Parent_Mode_Object)
const char kTypeCacheKey[] = "alamo.typecache";
const char kWrapCacheKey[] = "alamo.wrapcache";  // class id -> (key -> wrapper): players, plots, events, ...

LuaVm::Impl* vm_of(lua_State* L) { return static_cast<LuaVm::Impl*>(lua_touserdata(L, lua_upvalueindex(1))); }

// The only place errors are raised: no C++ object with a destructor is alive here.
int raise(lua_State* L, const char* msg) {
    luaL_where(L, 1);
    lua_pushstring(L, msg);
    lua_concat(L, 2);
    return lua_error(L);
}

struct Invocation {
    LuaVm::Impl* vm;
    const Ud* self;
    ImplFn fn;
    uint32_t counter;   // unbound counter slot: the binding row (kNoBinding = none)
    const char* label;  // binding name for messages
    ModeGate gate;      // tested first
    bool object;        // a GameObjectWrapper method: `dead` applies
    DeadRule dead;
    const char* method; // method name (dead / gate messages)
    int first;
    int nargs;
};

// The mode the gate tests: the VM's store (the parent store inside a parent-mode wrapper's method). No store: no gate.
bool gate_fails(const LuaVm::Impl& vm, ModeGate gate) {
    const objects::ObjectStore* st = vm.host.store;
    if (gate == ModeGate::None || !st) return false;
    const bool galactic = st->mode() == objects::ModeKind::Galactic;
    return gate == ModeGate::Tactical ? galactic : !galactic;
}

// L1/S4 wave 2b: a method of a parent-mode wrapper runs with host.store = the parent mode's store (restored after).
struct StoreSwap {
    LuaVm::Impl* vm;
    objects::ObjectStore* store;
    int32_t tag;
    bool swapped;
    StoreSwap(LuaVm::Impl* v, const Ud* self) : vm(v), store(nullptr), tag(0), swapped(false) {
        if (self && (self->reserved & kParentStoreTag) != 0 && self->cls == cls_game_object() &&
            store_tag_of(*self) == kParentStoreTag && v->store_tag != kParentStoreTag) {
            store = v->host.store;
            tag = v->store_tag;
            v->host.store = parent_store_of(*v);
            v->store_tag = kParentStoreTag;
            swapped = true;
        }
    }
    ~StoreSwap() {
        if (swapped) {
            vm->host.store = store;
            vm->store_tag = tag;
        }
    }
    StoreSwap(const StoreSwap&) = delete;
    StoreSwap& operator=(const StoreSwap&) = delete;
};

// #109: the bindings a VM with its bindings blocked (LuaVm::set_bindings_blocked) may still call. Each reads or writes
// only the VM's own state (its registry tables, time, messages; _ScriptMessage also writes the process log) or reads
// the type table, which is complete once built (GameObjectTypes::build) and read-only after: no store, RNG, player
// world, bridge or AI host. They are the calls the shipped plans make while they load (PGBaseDefinitions'
// Base_Definitions resets ThreadValue and GetEvent; the plans' Definitions read the time, print, and build their
// weighted type lists).
bool load_safe_binding(std::string_view label) {
    static constexpr std::string_view kSafe[] = {
        "ThreadValue",    "ThreadValue.Set", "ThreadValue.Reset",           "GetEvent.Reset",
        "GetCurrentTime", "_ScriptMessage",  "Find_Object_Type",            "WeightedTypeListClass.Create",
        "WeightedTypeListClass.Parse"};
    for (const std::string_view s : kSafe)
        if (label == s) return true;
    return false;
}

// q6 t11 (legacy docs/re/LUA_API.md "Binding error model across all bindings"): the mode gate (a script error), then a dead
// GameObjectWrapper's rule, then the implementation. Only the port's own failures return -1 (raised by the caller): an
// unbound binding or a C++ exception; `err` then holds the message.
int invoke(lua_State* L, const Invocation& inv, char* err, size_t cap) noexcept {
    if (inv.vm->bindings_blocked && !load_safe_binding(inv.label)) {  // #109 (LuaVm::set_bindings_blocked)
        ++inv.vm->blocked_calls;
        std::snprintf(err, cap, "%s: no engine calls while the script is built ahead", inv.label);
        return -1;
    }
    if (detail::ScriptCoverage* cov = inv.vm->coverage.get()) {  // #1666 run coverage
        if (inv.counter < cov->rows.size()) ++cov->rows[inv.counter];
        else ++cov->extra[inv.label];
    }
    const StoreSwap swap(inv.vm, inv.self);
    Call c{L, inv.vm, inv.self, inv.first, inv.nargs, inv.label};
    if (gate_fails(*inv.vm, inv.gate)) {
        for (const auto& [name, text] : kGateTexts)
            if (name == inv.method) return c.script_error_stop("%s", text);
        const char* who = inv.object ? "GameObjectWrapper::" : "";
        return c.script_error_stop(inv.gate == ModeGate::Tactical ? "%s%s -- this command is only supported in tactical modes."
                                                                   : "%s%s -- this command is only supported in galactic mode",
                                   who, inv.method);
    }
    if (inv.object && inv.dead != DeadRule::Binding && !object_alive(*inv.vm, *inv.self)) {
        switch (inv.dead) {
            case DeadRule::Error:
                return c.script_error_stop("GameObjectWrapper::%s -- this object is already dead.", inv.method);
            case DeadRule::WarnNothing:
                return c.script_warning("GameObjectWrapper::%s -- this object is dead!", inv.method);
            case DeadRule::WarnZero:
                c.script_warning("GameObjectWrapper::%s -- this object is dead!", inv.method);
                lua_pushnumber(L, 0);
                return 1;
            case DeadRule::SilentZero:
                lua_pushnumber(L, 0);
                return 1;
            default:
                return 0;  // silent: nothing
        }
    }
    if (!inv.fn) {
        if (inv.counter < inv.vm->unbound.size()) ++inv.vm->unbound[inv.counter];
        ++inv.vm->unbound_total;
        std::snprintf(err, cap, "unbound: %s", inv.label);
        return -1;
    }
    try {
        static const bool kTiming = slow_call_ms() > 0;
        if (!kTiming) return inv.fn(c);
        const int64_t t0 = profile::now_ns();
        const int n = inv.fn(c);
        note_binding_time(inv.label, profile::now_ns() - t0);
        return n;
    } catch (const std::exception& e) {
        std::snprintf(err, cap, "%s: %s", inv.label, e.what());
    } catch (...) {
        std::snprintf(err, cap, "%s: C++ exception", inv.label);
    }
    return -1;
}

// __call(ud, ...): engine globals.
int mt_call(lua_State* L) {
    char err[640];
    const ::CClosure* cl = &ci_func(L->ci)->c;
    auto* vm = static_cast<LuaVm::Impl*>(pvalue(&cl->upvalue[0]));
    const Ud* ud = (L->top > L->base && ttisuserdata(L->base) && uvalue(L->base)->uv.len == sizeof(Ud))
                       ? static_cast<const Ud*>(static_cast<const void*>(uvalue(L->base) + 1))
                       : nullptr;
    if (!ud || ud->binding == kNoBinding) return raise(L, "this engine object is not callable");
    const char* name = binding_table()[ud->binding].name;
    const Invocation inv{vm,   ud,    global_impl(ud->binding), ud->binding, name, global_gate(ud->binding),
                         false, DeadRule::Silent, name, 2, static_cast<int>(L->top - L->base) - 1};
    const int n = invoke(L, inv, err, sizeof err);
    if (n < 0) return raise(L, err);
    return n;
}

// Bound method closure: upvalues (vm, receiver, slot).
int method_call(lua_State* L) {
    char err[640];
    const ::CClosure* cl = &ci_func(L->ci)->c;
    auto* vm = static_cast<LuaVm::Impl*>(pvalue(&cl->upvalue[0]));
    const auto* ud = static_cast<const Ud*>(static_cast<const void*>(uvalue(&cl->upvalue[1]) + 1));
    const auto slot = static_cast<uint32_t>(nvalue(&cl->upvalue[2]));
    static const MethodSlot* const kSlots = method_slots().data();
    static const uint32_t kGameObjCls = cls_game_object();
    const MethodSlot& s = kSlots[slot];
    const char* name = s.label.c_str() + s.name_offset;
    // the gate and the dead-wrapper rule of the slot (kMethodGates / kDeadRules above). The receiver's class
    // decides whether the dead rule applies (a GameObjectWrapper); the slot's class only names the rule.
    const bool object = ud->cls == kGameObjCls;
    // An extra (implemented-only) method is never unbound, so it has no counter.
    const Invocation inv{vm, ud, s.fn, s.row, s.label.c_str(), s.gate, object, s.dead, name, 1, static_cast<int>(L->top - L->base)};
    const int n = invoke(L, inv, err, sizeof err);
    if (n < 0) return raise(L, err);
    return n;
}

// __index(ud, key): a closure bound to the receiver, or nil.
// Upvalue 1 = &vm, upvalue 2 = weak ("kv") bound-method cache (transient wrappers), upvalue 3 = strong bound-method
// cache (wrappers permanently pinned in VM registry caches / globals). Strong caching prevents GC cycles from wiping
// hot dot-call closures on planets/units/players/globals, cutting both post-GC re-allocation churn and GC pressure.
int mt_index(lua_State* L) {
    if (L->top - L->base < 2 || !ttisuserdata(L->base) || uvalue(L->base)->uv.len != sizeof(Ud) || !ttisstring(L->base + 1)) {
        setnilvalue(L->top);
        L->top++;
        return 1;
    }
    const ::TObject* arg1 = L->base;
    const ::TObject* arg2 = L->base + 1;
    const auto* ud = static_cast<const Ud*>(static_cast<const void*>(uvalue(arg1) + 1));
    ::TString* ts = tsvalue(arg2);
    static const uint32_t kPosCls = cls_position();
    static const Registry& r = reg();
    const bool cacheable = ud->cls != kPosCls;
    const bool pinned = ud->binding != kNoBinding || (ud->cls < r.pinned_class.size() && r.pinned_class[ud->cls] != 0);
    const int cache_uv = pinned ? lua_upvalueindex(3) : lua_upvalueindex(2);
    const ::TObject* inner_val = nullptr;
    if (cacheable) {
        const ::CClosure* cl = &ci_func(L->ci)->c;
        ::Table* outer = hvalue(&cl->upvalue[pinned ? 2 : 1]);
        inner_val = luaH_get(outer, arg1);
        if (ttistable(inner_val)) {
            const ::TObject* fn_val = luaH_getstr(hvalue(inner_val), ts);
            if (ttisfunction(fn_val)) {
                setobj2s(L->top, fn_val);
                L->top++;
                return 1;
            }
        } else {
            inner_val = nullptr;
        }
    }
    const uint32_t slot = find_method(ud->cls, std::string_view(getstr(ts), ts->tsv.len));
    if (slot == kNoBinding) {
        setnilvalue(L->top);
        L->top++;
        return 1;
    }
    int inner_idx = 0;
    if (inner_val) {
        setobj2s(L->top, inner_val);
        L->top++;
        inner_idx = static_cast<int>(L->top - L->base);
    }
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_pushvalue(L, 1);
    lua_pushnumber(L, static_cast<lua_Number>(slot));
    lua_pushcclosure(L, method_call, 3);
    if (cacheable) {
        if (inner_idx == 0) {
            alamo_lua_createtable(L, 0, 4);
            inner_idx = lua_gettop(L);
            lua_pushvalue(L, 1);
            lua_pushvalue(L, inner_idx);
            lua_rawset(L, cache_uv);
            // Closure is right below inner_idx; move inner_idx below closure so closure stays on top.
            lua_insert(L, inner_idx - 1);
            inner_idx = inner_idx - 1;
        }
        lua_pushvalue(L, 2);
        lua_pushvalue(L, -2);
        lua_rawset(L, inner_idx);
    }
    return 1;
}

int mt_eq(lua_State* L) {
    bool eq = false;
    if (L->top - L->base >= 2 && ttisuserdata(L->base) && ttisuserdata(L->base + 1) &&
        uvalue(L->base)->uv.len == sizeof(Ud) && uvalue(L->base + 1)->uv.len == sizeof(Ud)) {
        const auto* a = static_cast<const Ud*>(static_cast<const void*>(uvalue(L->base) + 1));
        const auto* b = static_cast<const Ud*>(static_cast<const void*>(uvalue(L->base + 1) + 1));
        eq = same_userdata(*a, *b);
    }
    setbvalue(L->top, eq ? 1 : 0);
    L->top++;
    return 1;
}

int mt_tostring(lua_State* L) {
    char buf[320] = "userdata";
    if (const auto* ud = static_cast<const Ud*>(lua_touserdata(L, 1))) describe_userdata(*vm_of(L), *ud, buf, sizeof buf);
    lua_pushstring(L, buf);
    return 1;
}

void push_registry_table(lua_State* L, const char* key) {
    lua_pushstring(L, key);
    lua_rawget(L, LUA_REGISTRYINDEX);
}

// Non-allocating interned string lookup in G(L)->strt (matches luaS_newlstr / vm_persist.cpp).
::TString* find_string_noalloc(lua_State* L, std::string_view s) {
    ::lu_hash h = static_cast<::lu_hash>(s.size());
    const size_t step = (s.size() >> 5) + 1;
    for (size_t l1 = s.size(); l1 >= step; l1 -= step)
        h = h ^ ((h << 5) + (h >> 2) + static_cast<::lu_hash>(static_cast<unsigned char>(s[l1 - 1])));
    const ::stringtable& tb = G(L)->strt;
    for (::GCObject* o = tb.hash[h & static_cast<::lu_hash>(tb.size - 1)]; o != nullptr; o = o->gch.next) {
        ::TString* ts = gcotots(o);
        if (ts->tsv.len == s.size() && std::memcmp(s.data(), getstr(ts), s.size()) == 0) return ts;
    }
    return nullptr;
}

::Table* registry_table_noalloc(lua_State* L, std::string_view key) {
    ::TString* k = find_string_noalloc(L, key);
    if (!k) return nullptr;
    const ::TObject* v = luaH_getstr(hvalue(registry(L)), k);
    return ttistable(v) ? hvalue(v) : nullptr;
}

void prune_obj_cache_table(::Table* t, const objects::ObjectStore* st) {
    if (!t) return;
    const uint32_t obj_cls = cls_game_object();
    auto prune_val = [st, obj_cls](::TObject* val) {
        if (!ttisuserdata(val) || uvalue(val)->uv.len != sizeof(Ud)) return;
        const auto* ud = static_cast<const Ud*>(static_cast<const void*>(uvalue(val) + 1));
        if (ud->cls == obj_cls && (!st || !st->exists(object_handle(*ud)))) setnilvalue(val);
    };
    for (int i = 0; i < t->sizearray; ++i) prune_val(&t->array[i]);
    if (t->lsizenode > 0) {
        const int n = sizenode(t);
        for (int i = 0; i < n; ++i) prune_val(gval(gnode(t, i)));
    }
}

}  // namespace

void clear_registry_entry_noalloc(lua_State* L, std::string_view key) {
    ::TString* k = find_string_noalloc(L, key);
    if (!k) return;
    const ::TObject* v = luaH_getstr(hvalue(registry(L)), k);
    if (!ttisnil(v)) setnilvalue(const_cast<::TObject*>(v));
}

bool same_userdata(const Ud& a, const Ud& b) {
    return a.cls == b.cls && a.binding == b.binding && a.value == b.value && a.id == b.id && a.reserved == b.reserved;
}

void describe_userdata(LuaVm::Impl& vm, const Ud& ud, char* buf, size_t cap) {
    const auto* types = vm.host.types;
    if (ud.cls == cls_game_object()) {
        const objects::ObjectStore* st = wrapper_store(vm, ud);
        const bool alive = alive_in(st, ud);
        std::string_view type_name = "?";
        if (alive && types) {
            const uint32_t mt = member_view_type(vm, ud);  // a member view prints its member type
            const objects::TypeIndex t = mt != objects::kNone ? mt : st->type(object_handle(ud));
            if (t < types->raw().type_count()) type_name = types->name(t);
        }
        std::snprintf(buf, cap, "GameObject %.*s (id %d)%s", static_cast<int>(type_name.size()),
                      type_name.data(), ud.id, alive ? "" : " [dead]");
    } else if (ud.cls == cls_type()) {
        std::string_view n = "?";
        if (types && ud.value < types->raw().type_count()) n = types->name(static_cast<objects::TypeIndex>(ud.value));
        std::snprintf(buf, cap, "GameObjectType %.*s", static_cast<int>(n.size()), n.data());
    } else if (ud.cls == cls_player()) {
        std::snprintf(buf, cap, "Player %d", ud.id);
    } else if (ud.cls == cls_script()) {
        std::snprintf(buf, cap, "%s", vm.options.script_name.c_str());
    } else if (ud.binding != kNoBinding) {
        std::snprintf(buf, cap, "%s", binding_table()[ud.binding].name);
    } else {
        std::snprintf(buf, cap, "%s", class_names()[ud.cls].c_str());
    }
}

void install_metatable(lua_State* L, LuaVm::Impl& vm) {
    lua_newtable(L);
    // __index carries a weak ("kv") cache (upvalue 2) for transient wrappers and a strong cache (upvalue 3)
    // for registry-pinned wrappers so GC cycles don't wipe hot dot-call closures.
    lua_pushstring(L, "__index");
    lua_pushlightuserdata(L, &vm);
    lua_newtable(L);
    lua_newtable(L);
    lua_pushstring(L, "__mode");
    lua_pushstring(L, "kv");
    lua_rawset(L, -3);
    lua_setmetatable(L, -2);
    lua_newtable(L);
    lua_pushcclosure(L, mt_index, kIndexUpvalues);
    lua_rawset(L, -3);
    const std::pair<const char*, lua_CFunction> fns[] = {
        {"__call", mt_call}, {"__eq", mt_eq}, {"__tostring", mt_tostring}};
    for (const auto& [name, fn] : fns) {
        lua_pushstring(L, name);
        lua_pushlightuserdata(L, &vm);
        lua_pushcclosure(L, fn, 1);
        lua_rawset(L, -3);
    }
    lua_pushstring(L, kMetaKey);
    lua_pushvalue(L, -2);
    lua_rawset(L, LUA_REGISTRYINDEX);
    // PGBase's Flush_G keeps a global table of this name (its wrapper metatable).
    lua_pushstring(L, "LuaWrapperMetaTable");
    lua_pushvalue(L, -2);
    lua_rawset(L, LUA_GLOBALSINDEX);
    lua_pop(L, 1);
    for (const char* key : {kObjCacheKey, kObjCacheParentKey, kTypeCacheKey, kWrapCacheKey}) {
        lua_pushstring(L, key);
        lua_newtable(L);
        lua_rawset(L, LUA_REGISTRYINDEX);
    }
}

void push_engine_userdata(lua_State* L, const Ud& ud) {
    void* mem = lua_newuserdata(L, sizeof(Ud));
    std::memcpy(mem, &ud, sizeof(Ud));
    push_registry_table(L, kMetaKey);
    lua_setmetatable(L, -2);
}

void install_globals(lua_State* L, LuaVm::Impl& /*vm*/, bool with_script) {
    // The rows and their classes, worked out once (every VM start installs them: TR's control switches start ~20 AI
    // VMs in a tick); installed in table order, as before.
    struct Row {
        uint32_t row = 0;
        uint32_t cls = 0;
    };
    static const std::vector<Row> rows = [] {
        std::vector<Row> out;
        const auto table = binding_table();
        for (uint32_t row = 0; row < table.size(); ++row) {
            const BindingInfo& b = table[row];
            if (b.kind != BindingKind::Global || is_host_value_global(b.name)) continue;
            if (is_unregistered_global(b.name)) continue;
            uint32_t cls = *b.cls ? class_id(b.cls) : cls_user_var();
            for (const auto& [name, c] : kPortGlobalClasses)
                if (name == b.name && class_id(c) != kNoClass) cls = class_id(c);
            out.push_back({row, cls});
        }
        return out;
    }();
    const auto table = binding_table();
    // A reinstall (with_script false: an object script instance taken again from the pool) keeps a global that still
    // holds the same engine userdata (payload and metatable): putting a new one there changes nothing a script can see,
    // and TR's story spawns attach hundreds of instances a tick.
    push_registry_table(L, kMetaKey);
    const int meta = lua_gettop(L);
    const auto push_ud_meta = [L, meta](const Ud& ud) {
        void* mem = lua_newuserdata(L, sizeof(Ud));
        std::memcpy(mem, &ud, sizeof(Ud));
        lua_pushvalue(L, meta);
        lua_setmetatable(L, -2);
    };
    // A reinstall reads the names from a registry array (made at this VM's first reinstall): no name is hashed and
    // looked up in the string table again.
    int names = 0;
    if (!with_script) {
        push_registry_table(L, kGlobalNamesKey);
        if (lua_type(L, -1) != LUA_TTABLE) {
            lua_pop(L, 1);
            lua_newtable(L);
            for (size_t i = 0; i < rows.size(); ++i) {
                lua_pushstring(L, table[rows[i].row].name);
                lua_rawseti(L, -2, static_cast<int>(i + 1));
            }
            lua_pushstring(L, kGlobalNamesKey);
            lua_pushvalue(L, -2);
            lua_rawset(L, LUA_REGISTRYINDEX);
        }
        names = lua_gettop(L);
    }
    for (size_t i = 0; i < rows.size(); ++i) {
        const Row& r = rows[i];
        Ud ud;
        ud.cls = r.cls;
        ud.binding = r.row;
        if (names) lua_rawgeti(L, names, static_cast<int>(i + 1));
        else lua_pushstring(L, table[r.row].name);
        if (!with_script) {
            lua_pushvalue(L, -1);
            lua_rawget(L, LUA_GLOBALSINDEX);
            bool same = false;
            if (lua_type(L, -1) == LUA_TUSERDATA && lua_getmetatable(L, -1)) {
                const auto* old = static_cast<const Ud*>(lua_touserdata(L, -2));
                same = lua_rawequal(L, -1, meta) && old->cls == ud.cls && old->binding == ud.binding && old->value == ud.value &&
                       old->id == ud.id && old->reserved == ud.reserved;
                lua_pop(L, 1);  // the metatable
            }
            lua_pop(L, 1);  // the old value
            if (same) {
                lua_pop(L, 1);  // the name
                continue;
            }
        }
        push_ud_meta(ud);
        lua_rawset(L, LUA_GLOBALSINDEX);
    }
    if (!with_script) {
        lua_pop(L, 2);  // the names and the metatable table
        return;
    }
    Ud script;
    script.cls = cls_script();
    lua_pushstring(L, "Script");
    push_ud_meta(script);
    lua_rawset(L, LUA_GLOBALSINDEX);
    lua_pop(L, 1);  // the metatable table
}

namespace {

// Pushes the cached wrapper for `key` in the cache table on top of the stack (which is replaced by
// the wrapper), creating it from `ud` when absent or stale (same key, different payload).
void push_cached_in_cache(lua_State* L, int cache_idx, lua_Number key, const Ud& ud) {
    const ::TObject* tbl_obj = cache_idx > 0 ? (L->base + (cache_idx - 1)) : (L->top + cache_idx);
    if (ttistable(tbl_obj)) {
        ::TObject k;
        setnvalue(&k, key);
        const ::TObject* v = luaH_get(hvalue(tbl_obj), &k);
        if (ttisuserdata(v)) {
            const auto* old = static_cast<const Ud*>(static_cast<const void*>(uvalue(v) + 1));
            if (old->cls == ud.cls && old->binding == ud.binding && old->value == ud.value && old->id == ud.id) {
                setobj2s(L->top, v);
                L->top++;
                return;
            }
        }
    }
    push_engine_userdata(L, ud);
    lua_pushnumber(L, key);
    lua_pushvalue(L, -2);
    lua_rawset(L, cache_idx);
}

void push_cached_in_top(lua_State* L, lua_Number key, const Ud& ud) {
    const int cache_idx = lua_gettop(L);
    push_cached_in_cache(L, cache_idx, key, ud);
    lua_remove(L, cache_idx);
}

void push_cached(lua_State* L, const char* cache_key, lua_Number key, const Ud& ud) {
    push_registry_table(L, cache_key);
    push_cached_in_top(L, key, ud);
}

}  // namespace

void push_cached_userdata(lua_State* L, const Ud& ud, lua_Number key) {
    push_registry_table(L, kWrapCacheKey);
    lua_rawgeti(L, -1, static_cast<int>(ud.cls));
    if (lua_type(L, -1) != LUA_TTABLE) {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_rawseti(L, -3, static_cast<int>(ud.cls));
    }
    lua_remove(L, -2);
    push_cached_in_top(L, key, ud);
}

std::vector<objects::ObjectHandle> script_objects(const objects::ObjectStore& st) {
    std::vector<objects::ObjectHandle> out;
    out.reserve(st.all_objects().size());
    for (const objects::ObjectHandle h : st.all_objects())
        if (script_visible(st, h)) out.push_back(h);
    return out;
}

void push_object_cache_table(lua_State* L, const LuaVm::Impl& vm) {
    push_registry_table(L, vm.store_tag == kParentStoreTag ? kObjCacheParentKey : kObjCacheKey);
}

void push_object_in_cache(lua_State* L, LuaVm::Impl& vm, objects::ObjectHandle h, int cache_idx) {
    const objects::ObjectStore* st = vm.host.store;
    if (!st || !h || !st->exists(h)) {
        lua_pushnil(L);
        return;
    }
    Ud ud;
    ud.cls = cls_game_object();
    ud.value = h.value;
    ud.id = st->id(h);
    ud.reserved = vm.store_tag;
    push_cached_in_cache(L, cache_idx, static_cast<lua_Number>(ud.id), ud);
}

void push_object(lua_State* L, LuaVm::Impl& vm, objects::ObjectHandle h) {
    const objects::ObjectStore* st = vm.host.store;
    if (!st || !h || !st->exists(h)) {
        lua_pushnil(L);
        return;
    }
    Ud ud;
    ud.cls = cls_game_object();
    ud.value = h.value;
    ud.id = st->id(h);
    ud.reserved = vm.store_tag;  // wave 2b: inside a parent-mode wrapper's method, objects of the parent store
    push_cached(L, vm.store_tag == kParentStoreTag ? kObjCacheParentKey : kObjCacheKey, static_cast<lua_Number>(ud.id), ud);
}

// Wave 2b: the wrapper of an object of the parent mode's store (Get_Parent_Mode_Object).
void push_parent_object(lua_State* L, LuaVm::Impl& vm, objects::ObjectHandle h) {
    const objects::ObjectStore* st = parent_store_of(vm);
    if (!st || !h || !st->exists(h)) {
        lua_pushnil(L);
        return;
    }
    Ud ud;
    ud.cls = cls_game_object();
    ud.value = h.value;
    ud.id = st->id(h);
    ud.reserved = kParentStoreTag;
    push_cached(L, kObjCacheParentKey, static_cast<lua_Number>(ud.id), ud);
}
objects::ObjectStore* parent_store(LuaVm::Impl& vm) { return parent_store_of(vm); }

// company member views (vm_internal.hpp).
lua_Number object_cache_key(const Ud& ud) {
    if (!is_member_view(ud)) return static_cast<lua_Number>(ud.id);
    const auto id = static_cast<lua_Number>(ud.id);  // < 2^32
    const auto index = static_cast<lua_Number>(member_index(ud));
    if (member_index(ud) < 256u) return -(id * 256.0 + index + 1.0);  // < 2^40 + 256
    return -(1099511627776.0 + id * 65536.0 + index);                 // 2^40 + ... < 2^49: exact
}

void push_member_view_in_cache(lua_State* L, LuaVm::Impl& vm, objects::ObjectHandle h, uint32_t index, int cache_idx) {
    const objects::ObjectStore* st = vm.host.store;
    if (!st || !h || !st->exists(h) || index >= kMaxMemberViews) {
        lua_pushnil(L);
        return;
    }
    Ud ud;
    ud.cls = cls_game_object();
    ud.value = h.value;
    ud.id = st->id(h);
    ud.reserved = vm.store_tag | kMemberViewFlag | static_cast<int32_t>(index << 16);
    push_cached_in_cache(L, cache_idx, object_cache_key(ud), ud);
}

void push_member_view(lua_State* L, LuaVm::Impl& vm, objects::ObjectHandle h, uint32_t index) {
    const objects::ObjectStore* st = vm.host.store;
    if (!st || !h || !st->exists(h) || index >= kMaxMemberViews) {
        lua_pushnil(L);
        return;
    }
    Ud ud;
    ud.cls = cls_game_object();
    ud.value = h.value;
    ud.id = st->id(h);
    ud.reserved = vm.store_tag | kMemberViewFlag | static_cast<int32_t>(index << 16);
    push_cached(L, vm.store_tag == kParentStoreTag ? kObjCacheParentKey : kObjCacheKey, object_cache_key(ud), ud);
}

uint32_t member_view_type(const LuaVm::Impl& vm, const Ud& ud) {
    if (ud.cls != cls_game_object() || !is_member_view(ud) || store_tag_of(ud) != vm.store_tag) return objects::kNone;
    const objects::ObjectStore* st = vm.host.store;
    const objects::GameObjectTypes* types = vm.host.types;
    const objects::ObjectHandle h = object_handle(ud);
    if (!st || !types || !st->exists(h)) return objects::kNone;
    const std::span<const objects::TypeIndex> members = types->company_unit_refs(st->type(h));
    const uint32_t i = member_index(ud);
    return i < members.size() ? members[i] : objects::kNone;
}

void rekey_type_cache(lua_State* L) {
    push_registry_table(L, kTypeCacheKey);
    const int old = lua_gettop(L);
    lua_newtable(L);
    const int fresh = lua_gettop(L);
    lua_pushnil(L);
    while (lua_next(L, old) != 0) {  // the old table's node order: deterministic for one restored heap
        const Ud* ud = static_cast<const Ud*>(lua_touserdata(L, -1));
        if (ud && ud->cls == cls_type()) {
            lua_pushnumber(L, static_cast<lua_Number>(ud->value));
            lua_pushvalue(L, -2);
            lua_rawset(L, fresh);
        }
        lua_pop(L, 1);  // the value; the key stays for lua_next
    }
    lua_pushstring(L, kTypeCacheKey);
    lua_pushvalue(L, fresh);
    lua_rawset(L, LUA_REGISTRYINDEX);
    lua_settop(L, old - 1);
}

void push_type(lua_State* L, LuaVm::Impl& vm, uint32_t type_index) {
    if (!vm.host.types || type_index >= vm.host.types->raw().type_count()) {
        lua_pushnil(L);
        return;
    }
    Ud ud;
    ud.cls = cls_type();
    ud.value = type_index;
    push_cached(L, kTypeCacheKey, static_cast<lua_Number>(type_index), ud);
}

// Players live for the whole session: one wrapper per player id, kept for the VM's lifetime, so
// script tables keyed by players (PGCommands' AttackedTable-style idioms) hit.
void push_player(lua_State* L, LuaVm::Impl& /*vm*/, int32_t player_id) {
    Ud ud;
    ud.cls = cls_player();
    ud.id = player_id;
    push_cached_userdata(L, ud, static_cast<lua_Number>(player_id));
}

lua_CFunction index_metamethod() { return mt_index; }

// N1: the bound method closures mt_index pushes (a script can keep one, e.g. local f = obj.Get_Position).
std::span<const NamedCFunction> runtime_cfunctions_bindings() {
    static const NamedCFunction fns[] = {{"~method_call", method_call}};
    return fns;
}

}  // namespace detail

void LuaVm::reinstall_engine_globals() {
    check_owner();
    detail::install_globals(impl_->L, *impl_, false);
    lua_settop(impl_->L, 0);
}

void LuaVm::rebind_host(const LuaHost& host_in) {
    check_owner();
    const bool moved = impl_->host.store != host_in.store;
    impl_->host = host_in;
    if (!moved) return;
    impl_->query_cache.store = nullptr;
    impl_->nearest_store = nullptr;
    lua_State* L = impl_->L;
    for (const char* key : {detail::kObjCacheKey, detail::kObjCacheParentKey}) {
        lua_pushstring(L, key);
        lua_newtable(L);
        lua_rawset(L, LUA_REGISTRYINDEX);
    }
}

void LuaVm::prune_dead_object_wrappers() {
    check_owner();
    lua_State* L = impl_->L;
    detail::prune_obj_cache_table(detail::registry_table_noalloc(L, detail::kObjCacheKey), impl_->host.store);
    detail::prune_obj_cache_table(detail::registry_table_noalloc(L, detail::kObjCacheParentKey),
                                  detail::parent_store_of(*impl_));
}

void LuaVm::clear_transient_ai_caches() {
    check_owner();
    ::Table* wrap = detail::registry_table_noalloc(impl_->L, detail::kWrapCacheKey);
    if (!wrap) return;
    static constexpr std::string_view kTransientClasses[] = {
        "TaskForceClass", "GalacticTaskForceClass", "SpaceTaskForceClass", "LandTaskForceClass",
        "AITargetLocationWrapper"};
    for (const std::string_view name : kTransientClasses) {
        const uint32_t cid = detail::class_id(name);
        if (cid == detail::kNoClass) continue;
        const ::TObject* v = luaH_getnum(wrap, static_cast<int>(cid));
        if (!ttisnil(v)) setnilvalue(const_cast<::TObject*>(v));
    }
}

}  // namespace alamo::lua
