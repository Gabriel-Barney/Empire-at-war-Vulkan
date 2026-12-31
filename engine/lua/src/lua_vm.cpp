// LuaVm: state setup (libraries, overrides, engine globals), loading, script threads.
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <span>
#include <utility>

#include <lualib.h>

#include "alamo/core/file_provider.hpp"
#include "alamo/core/hash.hpp"
#include "alamo/core/log.hpp"
#include "alamo/core/profile.hpp"
#include "alamo/lua/script_loader.hpp"
#include "alamo/objects/type_remap.hpp"
#include "vm_internal.hpp"
extern int (*alamo_lua_coresume)(lua_State* co, int narg);  // lbaselib.c (CMakeLists.txt)
#ifdef ALAMO_DEV_TOOLS
#include "debugger.hpp"
extern void (*alamo_lua_raised)(lua_State* L);
#endif

#include "ldebug.h"  // luaG_inithooks (run coverage)
#include "ldo.h"     // luaD_rawrunprotected (finalize_for_close)
#include "lfunc.h"   // luaF_close
#include "lgc.h"     // patched internal headers (lua_src): alamo_luaC_collect, alamo_lua_gc_hook
#include "lstate.h"  // lua_State::ci / base_ci, global_State::tmudata

namespace alamo::lua {

namespace {

const char kThreadValuesKey[] = "alamo.threadvalues";

LuaVm::Impl* vm_of(lua_State* L) { return static_cast<LuaVm::Impl*>(lua_touserdata(L, lua_upvalueindex(1))); }

int raise(lua_State* L, const char* msg) {
    luaL_where(L, 1);
    lua_pushstring(L, msg);
    lua_concat(L, 2);
    return lua_error(L);
}

int panic(lua_State* L) {
    const char* msg = lua_tostring(L, -1);
    log::errorf("alamo lua", "unprotected error: %s", msg ? msg : "?");
    std::abort();
}

// Loads `name` (a script name through the roots, or a game-relative path) as a chunk on L's stack.
// Returns false with err set. All C++ temporaries die before returning.
bool load_script(lua_State* L, const LuaVm::Impl& vm, std::string_view name, bool as_path, char* err, size_t cap) noexcept {
    try {
        if (!vm.host.files) {
            std::snprintf(err, cap, "cannot load '%.*s': no file provider", static_cast<int>(name.size()), name.data());
            return false;
        }
        std::vector<uint8_t> bytes;
        std::string path;
        if (as_path && vm.host.files->read(name, bytes)) path = std::string(name);
        if (path.empty()) path = read_script(*vm.host.files, name, bytes);
        if (path.empty()) {
            std::snprintf(err, cap, "cannot find script '%.*s' in Data\\Scripts", static_cast<int>(name.size()), name.data());
            return false;
        }
        const std::string chunk_name = "@" + path;
        const int st = detail::load_chunk(L, std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()),
                                          chunk_name.c_str());
        if (st != 0) {
            const char* m = lua_tostring(L, -1);
            std::snprintf(err, cap, "%s", m ? m : "load error");
            lua_pop(L, 1);
            return false;
        }
        return true;
    } catch (const std::exception& e) {
        std::snprintf(err, cap, "cannot load script: %s", e.what());
        return false;
    }
}

// require(name), stock Lua 5.0.2 (legacy docs/re/LUA_API.md "require and _LOADED"), files through the FileProvider:
// _LOADED[name] truthy -> that value, nothing loaded; else the file is found (read_script: LUA_PATH order) and compiled,
// _REQUIREDNAME is saved, set to the name for the run and restored after it, a nil result becomes true, and only then
// _LOADED[name] := the result. A chunk that raises leaves no entry (a later require tries again); a cycle loads the file
// again (5.0.2 ends it with the C stack error).
int l_require(lua_State* L) {
    char err[640];
    if (lua_type(L, 1) != LUA_TSTRING) return raise(L, "require: expected a script name");
    lua_settop(L, 1);
    lua_pushstring(L, "_LOADED");
    lua_rawget(L, LUA_GLOBALSINDEX);
    if (lua_type(L, 2) != LUA_TTABLE) {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushstring(L, "_LOADED");
        lua_pushvalue(L, -2);
        lua_rawset(L, LUA_GLOBALSINDEX);
    }
    lua_pushvalue(L, 1);
    lua_rawget(L, 2);
    if (lua_toboolean(L, -1)) return 1;
    lua_pop(L, 1);
    if (!load_script(L, *vm_of(L), std::string_view(lua_tostring(L, 1), lua_strlen(L, 1)), false, err, sizeof err))
        return raise(L, err);
    if (vm_of(L)->options.legacy_require) {  // pre-mcx6 (LuaVmOptions::legacy_require): only to rebuild old saves' VMs
        lua_pushvalue(L, 1);
        lua_pushboolean(L, 1);
        lua_rawset(L, 2);
        lua_pushstring(L, "_REQUIREDNAME");
        lua_pushvalue(L, 1);
        lua_rawset(L, LUA_GLOBALSINDEX);
        lua_call(L, 0, 1);
        if (!lua_toboolean(L, -1)) {
            lua_pop(L, 1);
            lua_pushboolean(L, 1);
        }
        lua_pushvalue(L, 1);
        lua_pushvalue(L, -2);
        lua_rawset(L, 2);
        return 1;
    }
    // stack: name, _LOADED, chunk
    lua_pushstring(L, "_REQUIREDNAME");  // save the previous name below the chunk (lua_getglobal)
    lua_gettable(L, LUA_GLOBALSINDEX);
    lua_insert(L, -2);
    lua_pushstring(L, "_REQUIREDNAME");  // set the new one (lua_setglobal)
    lua_pushvalue(L, 1);
    lua_settable(L, LUA_GLOBALSINDEX);
    lua_call(L, 0, 1);                   // name, _LOADED, previous, result
    lua_insert(L, -2);                   // name, _LOADED, result, previous
    lua_pushstring(L, "_REQUIREDNAME");  // restore the previous name
    lua_insert(L, -2);
    lua_settable(L, LUA_GLOBALSINDEX);
    if (lua_isnil(L, -1)) {  // a nil (or no) result becomes true; false stays false
        lua_pop(L, 1);
        lua_pushboolean(L, 1);
    }
    lua_pushvalue(L, 1);  // mark it loaded, after the successful run
    lua_pushvalue(L, -2);
    lua_rawset(L, 2);
    return 1;
}

// loadfile(path): chunk, or nil + message.
int l_loadfile(lua_State* L) {
    char err[640];
    if (lua_type(L, 1) != LUA_TSTRING) return raise(L, "loadfile: expected a file name");
    if (!load_script(L, *vm_of(L), std::string_view(lua_tostring(L, 1), lua_strlen(L, 1)), true, err, sizeof err)) {
        lua_pushnil(L);
        lua_pushstring(L, err);
        return 2;
    }
    return 1;
}

// dofile(path): runs the chunk, returns its results.
int l_dofile(lua_State* L) {
    char err[640];
    if (lua_type(L, 1) != LUA_TSTRING) return raise(L, "dofile: expected a file name");
    lua_settop(L, 1);
    if (!load_script(L, *vm_of(L), std::string_view(lua_tostring(L, 1), lua_strlen(L, 1)), true, err, sizeof err))
        return raise(L, err);
    lua_call(L, 0, LUA_MULTRET);
    return lua_gettop(L) - 1;
}

void print_line(LuaVm::Impl& vm, const char* s) noexcept {
    try {
        log::write(log::Level::Info, "lua", s);
        vm.message(std::string("[print] ") + s);
    } catch (...) {
    }
}

// print(...): tab-separated tostring() of the arguments, to the engine log (never stdout).
int l_print(lua_State* L) {
    const int n = lua_gettop(L);
    lua_pushstring(L, "tostring");
    lua_rawget(L, LUA_GLOBALSINDEX);
    const int tostring_index = n + 1;
    int parts = 0;
    for (int i = 1; i <= n; ++i) {
        if (i > 1) {
            lua_pushstring(L, "\t");
            ++parts;
        }
        lua_pushvalue(L, tostring_index);
        lua_pushvalue(L, i);
        lua_call(L, 1, 1);
        if (lua_type(L, -1) != LUA_TSTRING) return raise(L, "`tostring' must return a string to `print'");
        ++parts;
    }
    if (parts == 0) lua_pushstring(L, "");
    else lua_concat(L, parts);
    print_line(*vm_of(L), lua_tostring(L, -1));
    return 0;
}

void set_function(lua_State* L, LuaVm::Impl& vm, const char* name, lua_CFunction fn) {
    lua_pushstring(L, name);
    lua_pushlightuserdata(L, &vm);
    lua_pushcclosure(L, fn, 1);
    lua_rawset(L, LUA_GLOBALSINDEX);
}

const char* reader_chunk(lua_State*, void* data, size_t* size) {
    auto* sv = static_cast<std::string_view*>(data);
    if (sv->empty()) {
        *size = 0;
        return nullptr;
    }
    const char* p = sv->data();
    *size = sv->size();
    *sv = std::string_view();
    return p;
}

// profiler zones around the mark / sweep part of every collection (alamo_lua_gc_hook, a build patch of
// lgc.c), on whichever thread runs it: "lua.gc" = all of them, "lua.gc.auto" = the automatic ones that run inside a
// script call (what the schedule in gc_schedule.cpp is meant to make rare). Wall-clock only.
thread_local int64_t t_gc_start = -1;
thread_local bool t_gc_scheduled = false;  // inside LuaVm::collect_detached on this thread
void gc_hook(lua_State*, int end) {
    static const profile::ZoneId all = profile::register_zone("lua.gc");
    static const profile::ZoneId automatic = profile::register_zone("lua.gc.auto");
    if (!end) {
        t_gc_start = profile::enabled() || detail::slow_call_ms() > 0 ? profile::now_ns() : -1;
        return;
    }
    if (t_gc_start >= 0) {
        const int64_t ns = profile::now_ns() - t_gc_start;
        profile::add_zone_ns(all, ns);
        if (!t_gc_scheduled) profile::add_zone_ns(automatic, ns);
        if (detail::slow_call_ms() > 0) detail::note_binding_time("<lua gc>", ns);  // ALAMO_LUA_SLOW_MS reports
    }
    t_gc_start = -1;
}

}  // namespace

namespace detail {

namespace {
// #1666: the coverage target of the entry that armed the hook on this thread (each VM runs on its owner thread only).
thread_local ScriptCoverage* t_coverage = nullptr;

// The one hook of a script state: line events go to the coverage and the debugger, the count event is a spent budget.
void script_hook(lua_State* L, lua_Debug* ar) {
    if (ar->event == LUA_HOOKLINE) {
        if (t_coverage && lua_getinfo(L, "S", ar)) t_coverage->line(ar->source, ar->currentline);
#ifdef ALAMO_DEV_TOOLS
        if (debug::attached()) debug::line(L, ar->currentline);
#endif
        return;
    }
    if (ar->event != LUA_HOOKCOUNT) return;
    // Spent budgets stay spent: from now on every instruction of this state raises again, until the entry that armed the
    // budget puts the hook back. So a Lua pcall, or a host call nested in the run that catches the error, cannot keep
    // an endless loop going.
    lua_sethook(L, script_hook, LUA_MASKCOUNT, 1);
    luaL_error(L, "%s: the script ran its instruction budget without yielding and was stopped", kRunawayTag.data());
}

// A coroutine made by the script shares its VM's coverage target. It still has no instruction budget.
int resume_coroutine(lua_State* co, int nargs) {
    if (lua_gethook(co)) return lua_resume(co, nargs);  // already running
#ifdef ALAMO_DEV_TOOLS
    const bool debugged = debug::attached() && debug::enter(co);
#else
    constexpr bool debugged = false;
#endif
    if (!t_coverage && !debugged) return lua_resume(co, nargs);
    lua_sethook(co, script_hook, LUA_MASKLINE, 0);
    luaG_inithooks(co);
    const int status = lua_resume(co, nargs);
#ifdef ALAMO_DEV_TOOLS
    if (debugged) debug::leave();
#endif
    lua_sethook(co, nullptr, 0, 0);
    return status;
}
}  // namespace

void install_lua_hooks() {
    static const bool installed = [] {
        alamo_lua_gc_hook = gc_hook;
        alamo_lua_coresume = resume_coroutine;
#ifdef ALAMO_DEV_TOOLS
        alamo_lua_raised = [](lua_State* L) {
            if (debug::attached()) debug::raised(L);
        };
#endif
        return true;
    }();
    (void)installed;
}

std::string binding_label(const BindingInfo& row) {
    return row.kind == BindingKind::Global ? std::string(row.name) : std::string(row.cls) + "." + row.name;
}

void fill_coverage(const ScriptCoverage& c, coverage::Tables& t) {
    for (const auto& [name, executed] : c.lines) {
        std::set<uint32_t>& to = t.lines[name];
        for (size_t i = 0; i < executed.size(); ++i)
            if (executed[i]) to.insert(static_cast<uint32_t>(i));
    }
    auto& calls = t.counts[static_cast<size_t>(coverage::Table::Bindings)];
    auto& gaps = t.counts[static_cast<size_t>(coverage::Table::BindingGaps)];
    const auto table = binding_table();
    for (size_t i = 0; i < c.rows.size() && i < table.size(); ++i) {
        if (!c.rows[i]) continue;
        const auto& row = table[i];
        const std::string label = binding_label(row);
        calls[{label, "", ""}] += c.rows[i];
        if (binding_effect_gap(row)) gaps[{label, to_string(row.effect), ""}] += c.rows[i];
    }
    for (const auto& [label, n] : c.extra) calls[{label, "", ""}] += n;
}

void ScriptCoverage::line(const char* source, int at) {
    if (!source || at <= 0) return;
    const char* name = source[0] == '@' ? source + 1 : source;  // "@path": a file chunk
    if (!last_name || std::strcmp(name, last_name->c_str()) != 0) {  // by value: a freed name's address can be reused
        auto it = lines.find(std::string_view(name));
        if (it == lines.end()) it = lines.emplace(std::string(name), std::vector<uint8_t>{}).first;
        last_name = &it->first;
        last_lines = &it->second;
    }
    const auto i = static_cast<size_t>(at);
    if (last_lines->size() <= i) last_lines->resize(i + 1, 0);
    (*last_lines)[i] = 1;
}

double slow_call_ms() {
    static const double ms = [] {
        const char* v = std::getenv("ALAMO_LUA_SLOW_MS");
        return v ? std::max(0.0, std::atof(v)) : 0.0;
    }();
    return ms;
}

namespace {
struct BindingTime {
    uint64_t calls = 0;
    int64_t ns = 0;
};
std::map<const char*, BindingTime>& binding_times() {
    thread_local std::map<const char*, BindingTime> t;  // labels are static strings: the pointer is the key
    return t;
}
}  // namespace

void note_binding_time(const char* label, int64_t ns) {
    BindingTime& b = binding_times()[label];
    ++b.calls;
    b.ns += ns;
}

std::string binding_time_report(size_t top) {
    std::vector<std::pair<const char*, BindingTime>> v(binding_times().begin(), binding_times().end());
    binding_times().clear();
    std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second.ns > b.second.ns; });
    std::string out;
    for (size_t i = 0; i < v.size() && i < top; ++i) {
        char line[64];
        std::snprintf(line, sizeof line, " %.1f ms / %llu", static_cast<double>(v[i].second.ns) / 1e6,
                      static_cast<unsigned long long>(v[i].second.calls));
        out += std::string(out.empty() ? "" : ",") + " " + v[i].first + line;
    }
    return out.empty() ? "" : " [bindings:" + out + "]";
}

void log_slow_call(const SlowCallTimer& t, std::string_view what) {
    if (const double ms = t.over(); ms > 0) {
        char line[48];
        std::snprintf(line, sizeof line, " %.1f ms", ms);
        log::write(log::Level::Warn, "lua", "slow call: " + std::string(what) + line + binding_time_report());
    } else if (slow_call_ms() > 0) {
        binding_times().clear();
    }
}

BudgetSave arm_script_budget(lua_State* L, LuaVm::Impl& vm) {
    const int budget = vm.options.script_budget;
    ScriptCoverage* const coverage = vm.coverage_recorder && vm.coverage_recorder->lines_enabled() ? vm.coverage.get() : nullptr;
    BudgetSave saved{lua_gethook(L), lua_gethookmask(L), lua_gethookcount(L), false, t_coverage};
#ifdef ALAMO_DEV_TOOLS
    if (debug::attached()) {
        debug::enter(L, vm);
        saved.debugged = true;
    }
#endif
    // A nested entry on a state whose budget is already armed (a host call made from inside a running script) counts
    // against the outer budget: re-arming would give the outer run a fresh budget after every nested call.
    if (saved.hook == script_hook && (saved.mask & LUA_MASKCOUNT)) return saved;
    // #1666: with coverage or a debugger the hook also takes line events. The count part keeps the budget: Lua
    // decrements the count on every instruction either way. A coroutine the script makes itself starts without a hook
    // (Lua 5.0 luaE_newthread) and gets no budget; resume_coroutine can still hook its lines.
    if (coverage || saved.debugged) {
        lua_sethook(L, script_hook, LUA_MASKLINE | (budget > 0 ? LUA_MASKCOUNT : 0), budget > 0 ? budget : 0);
        luaG_inithooks(L);  // else the first instruction's line event is spent initialising the hook (lvm.c traceexec)
        t_coverage = coverage;
        saved.armed = true;
    } else if (budget > 0) {
        lua_sethook(L, script_hook, LUA_MASKCOUNT, budget);
        saved.armed = true;
    }
    return saved;
}

void restore_script_budget(lua_State* L, const BudgetSave& saved) {
#ifdef ALAMO_DEV_TOOLS
    if (saved.debugged) debug::leave();
#endif
    if (!saved.armed) return;
    lua_sethook(L, saved.hook, saved.mask, saved.count);
    if (saved.mask & LUA_MASKLINE) luaG_inithooks(L);
    t_coverage = saved.coverage;
}

}  // namespace detail

// ---------------------------------------------------------------- Impl

void LuaVm::Impl::message(std::string line) {
    constexpr size_t kMaxVmMessages = 8192;  // limit: dynamic diagnostic log window
    if (messages.size() >= kMaxVmMessages)
        messages.erase(messages.begin(), messages.begin() + static_cast<std::ptrdiff_t>(kMaxVmMessages / 2));
    messages.push_back(std::move(line));
}

void LuaVm::Impl::error(std::string line) {
    constexpr size_t kMaxVmErrors = 1024;  // limit: dynamic diagnostic error log window
    if (errors.size() >= kMaxVmErrors)
        errors.erase(errors.begin(), errors.begin() + static_cast<std::ptrdiff_t>(kMaxVmErrors / 2));
    errors.push_back(std::move(line));
}

// Preserve the original Lua diagnostic. Its optional "path:line: " prefix links the failure to the audit inventory.
void LuaVm::Impl::record_failure(std::string_view text) {
    if (!coverage_recorder) return;
    const auto kind = detail::is_runaway_error(text) ? IssueKind::ScriptRunaway : IssueKind::ScriptError;
    std::string source;
    if (const auto end = text.find(": "); end != std::string_view::npos && end > 0) {
        const auto colon = text.rfind(':', end - 1);
        if (colon != std::string_view::npos && text.find_first_not_of("0123456789", colon + 1) == end)
            source = text.substr(0, colon);
    }
    coverage_recorder->issue({kind, IssueSeverity::Warning, false, std::string(text), source, kNoLayer, std::string(text)});
}

void LuaVm::Impl::kill_thread(int32_t id) {
    const auto it = threads.find(id);
    if (it != threads.end()) it->second.killed = true;
}

void LuaVm::Impl::reap() {
    for (auto it = threads.begin(); it != threads.end();) {
        if (!it->second.killed) {
            ++it;
            continue;
        }
        luaL_unref(L, LUA_REGISTRYINDEX, it->second.ref);
        lua_pushstring(L, kThreadValuesKey);
        lua_rawget(L, LUA_REGISTRYINDEX);
        lua_pushnumber(L, it->first);
        lua_pushnil(L);
        lua_rawset(L, -3);
        lua_pop(L, 1);
        it = threads.erase(it);
    }
}

int32_t LuaVm::Impl::start_thread(lua_State* from, int fn_index, int args_first, int nargs, std::string name) {
    if (lua_type(from, fn_index) != LUA_TFUNCTION) return -1;
    lua_State* co = lua_newthread(from);
    const int ref = luaL_ref(from, LUA_REGISTRYINDEX);
    lua_pushvalue(from, fn_index);
    lua_xmove(from, co, 1);
    for (int i = 0; i < nargs; ++i) {
        lua_pushvalue(from, args_first + i);
        lua_xmove(from, co, 1);
    }
    const int32_t id = next_thread++;
    ThreadRec& t = threads[id];
    t.co = co;
    t.ref = ref;
    t.function = std::move(name);
    t.nargs = nargs;
    return id;
}

// ---------------------------------------------------------------- LuaVm

namespace {
std::atomic<uint64_t> g_next_vm_id{1};
std::atomic<uint64_t> g_live_vms{0};
std::atomic<LuaVmTraceHook> g_trace_hook{nullptr};

void emit_vm_trace(uint64_t id, std::thread::id owner, LuaVmTraceEvent ev, bool finalized) noexcept {
    if (const LuaVmTraceHook hook = g_trace_hook.load(std::memory_order_acquire))
        hook(LuaVmTraceRecord{id, std::this_thread::get_id(), owner, ev, finalized});
}
}  // namespace

LuaVmTraceHook set_lua_vm_trace_hook(LuaVmTraceHook hook) noexcept {
    return g_trace_hook.exchange(hook, std::memory_order_acq_rel);
}

uint64_t live_lua_vm_count() noexcept { return g_live_vms.load(std::memory_order_acquire); }

LuaVm::LuaVm(const LuaHost& host_in, LuaVmOptions options_in)
    : impl_(std::make_unique<Impl>()),
      owner_(std::this_thread::get_id()),
      id_(g_next_vm_id.fetch_add(1, std::memory_order_relaxed)) {
    detail::install_lua_hooks();
    Impl& vm = *impl_;
    vm.owner = this;
    vm.host = host_in;
    vm.options = std::move(options_in);
    vm.unbound.assign(binding_table().size(), 0);
    if (coverage::recorder()) {  // #1666 run coverage
        if ((vm.coverage_recorder = coverage::shared_recorder())) {
            vm.coverage = std::make_unique<detail::ScriptCoverage>();
            vm.coverage->rows.assign(binding_table().size(), 0);
            vm.coverage_recorder->attach(&vm, [&vm](coverage::Tables& t) { detail::fill_coverage(*vm.coverage, t); });
        }
    }
    lua_State* L = lua_open();
    if (!L) {
        log::errorf("alamo lua", "cannot create a Lua state");
        std::abort();
    }
    vm.L = L;
    lua_atpanic(L, panic);
    // The original's script libraries: base (with coroutine), table, string. No io/os/debug/loadlib.
    luaopen_base(L);
    luaopen_table(L);
    luaopen_string(L);
    lua_settop(L, 0);
    if (vm.options.math_library) detail::install_math_library(L, vm);
    // File and console access go through the engine.
    set_function(L, vm, "require", l_require);
    set_function(L, vm, "loadfile", l_loadfile);
    set_function(L, vm, "dofile", l_dofile);
    set_function(L, vm, "print", l_print);
    lua_pushstring(L, kThreadValuesKey);
    lua_newtable(L);
    lua_rawset(L, LUA_REGISTRYINDEX);
    detail::install_metatable(L, vm);
    detail::install_globals(L, vm);
    lua_settop(L, 0);
    g_live_vms.fetch_add(1, std::memory_order_relaxed);
    emit_vm_trace(id_, owner_, LuaVmTraceEvent::Created, false);
}

LuaVm::~LuaVm() {
    const bool finalized = impl_ && impl_->finalized_for_close;
#ifndef NDEBUG
    if (impl_ && impl_->L && !finalized && !on_owner_thread()) {
        emit_vm_trace(id_, owner_, LuaVmTraceEvent::Closed, finalized);
        log::errorf("alamo lua", "LuaVm destroyed from a thread that does not own it");
        std::abort();
    }
#endif
    emit_vm_trace(id_, owner_, LuaVmTraceEvent::Closed, finalized);
    if (impl_ && impl_->coverage_recorder) impl_->coverage_recorder->detach(impl_.get());
    if (impl_ && impl_->L) {
        lua_close(impl_->L);
        impl_->L = nullptr;
    }
    g_live_vms.fetch_sub(1, std::memory_order_release);
}

void LuaVm::claim_ownership() {
    const bool finalized = impl_ && impl_->finalized_for_close;
    owner_ = std::this_thread::get_id();
    emit_vm_trace(id_, owner_, LuaVmTraceEvent::Claimed, finalized);
    if (finalized) {
        log::errorf("alamo lua", "LuaVm claimed after finalize_for_close()");
        std::abort();
    }
}

void LuaVm::check_owner() const {
    const bool finalized = impl_ && impl_->finalized_for_close;
    emit_vm_trace(id_, owner_, LuaVmTraceEvent::Call, finalized);
    if (!on_owner_thread()) {
        log::errorf("alamo lua", "LuaVm used from a thread that does not own it");
        std::abort();
    }
    if (finalized) {
        log::errorf("alamo lua", "LuaVm used after finalize_for_close()");
        std::abort();
    }
}

LuaHost& LuaVm::host() {
    check_owner();
    return impl_->host;
}

lua_State* LuaVm::state() {
    check_owner();
    return impl_->L;
}

bool LuaVm::compile(std::string_view chunk, std::string_view chunk_name, std::string* err) {
    check_owner();
    lua_State* L = impl_->L;
    std::string_view data = chunk;
    const std::string name = "@" + std::string(chunk_name);
    const int st = lua_load(L, reader_chunk, &data, name.c_str());
    if (st != 0) {
        if (err) *err = lua_tostring(L, -1) ? lua_tostring(L, -1) : "load error";
        lua_pop(L, 1);
        return false;
    }
    lua_pop(L, 1);
    return true;
}

namespace {
void list_functions(const Proto* p, std::vector<ChunkFunction>& out) {
    ChunkFunction f;
    f.line = static_cast<uint32_t>(p->lineDefined);
    for (int i = 0; i < p->sizelineinfo; ++i)
        if (p->lineinfo[i] > 0) f.lines.push_back(static_cast<uint32_t>(p->lineinfo[i]));
    std::sort(f.lines.begin(), f.lines.end());
    f.lines.erase(std::unique(f.lines.begin(), f.lines.end()), f.lines.end());
    out.push_back(std::move(f));
    for (int i = 0; i < p->sizep; ++i) list_functions(p->p[i], out);
}
}  // namespace

bool LuaVm::compile_functions(std::string_view chunk, std::string_view chunk_name, std::vector<ChunkFunction>& out,
                              std::string* err) {
    check_owner();
    out.clear();
    lua_State* L = impl_->L;
    std::string_view data = chunk;
    const std::string name = "@" + std::string(chunk_name);
    if (lua_load(L, reader_chunk, &data, name.c_str()) != 0) {
        if (err) *err = lua_tostring(L, -1) ? lua_tostring(L, -1) : "load error";
        lua_pop(L, 1);
        return false;
    }
    list_functions(clvalue(L->top - 1)->l.p, out);
    lua_pop(L, 1);
    std::stable_sort(out.begin() + 1, out.end(), [](const ChunkFunction& a, const ChunkFunction& b) { return a.line < b.line; });
    return true;
}

bool LuaVm::run(std::string_view chunk, std::string_view chunk_name, std::string* err) {
    check_owner();
    const detail::ExecZone zone;
    impl_->touched = true;
    lua_State* L = impl_->L;
    const std::string name = "@" + std::string(chunk_name);
    int st = detail::load_chunk(L, chunk, name.c_str());
    if (st != 0 && impl_->coverage_recorder && lua_type(L, -1) == LUA_TSTRING) impl_->record_failure(lua_tostring(L, -1));
    if (st == 0) st = protected_call(L, 0, 0);
    if (st != 0) {
        const char* m = lua_tostring(L, -1);
        if (err) *err = m ? m : "error";
        lua_pop(L, 1);
        return false;
    }
    return true;
}

bool LuaVm::require(std::string_view name, std::string* err) {
    check_owner();
    const detail::ExecZone zone;
    impl_->touched = true;
    lua_State* L = impl_->L;
    lua_pushstring(L, "require");
    lua_rawget(L, LUA_GLOBALSINDEX);
    lua_pushlstring(L, name.data(), name.size());
    const int st = protected_call(L, 1, 0);
    if (st != 0) {
        const char* m = lua_tostring(L, -1);
        if (err) *err = m ? m : "error";
        lua_pop(L, 1);
        return false;
    }
    return true;
}

bool LuaVm::call(std::string_view global_function, std::string* err) {
    check_owner();
    const detail::ExecZone zone;
    impl_->touched = true;
    lua_State* L = impl_->L;
    lua_pushlstring(L, global_function.data(), global_function.size());
    lua_rawget(L, LUA_GLOBALSINDEX);
    if (lua_type(L, -1) != LUA_TFUNCTION) {
        lua_pop(L, 1);
        if (err) *err = std::string(global_function) + " is not a global function";
        return false;
    }
    const detail::SlowCallTimer slow;
    const int st = protected_call(L, 0, 0);
    detail::log_slow_call(slow, global_function);
    if (st != 0) {
        const char* m = lua_tostring(L, -1);
        if (err) *err = m ? m : "error";
        lua_pop(L, 1);
        return false;
    }
    return true;
}

bool LuaVm::has_function(std::string_view name) {
    check_owner();
    lua_State* L = impl_->L;
    lua_pushlstring(L, name.data(), name.size());
    lua_rawget(L, LUA_GLOBALSINDEX);
    const bool is_function = lua_type(L, -1) == LUA_TFUNCTION;
    lua_pop(L, 1);
    return is_function;
}

bool LuaVm::get_number(std::string_view name, double& out) {
    check_owner();
    lua_State* L = impl_->L;
    lua_pushlstring(L, name.data(), name.size());
    lua_rawget(L, LUA_GLOBALSINDEX);
    const bool is_number = lua_type(L, -1) == LUA_TNUMBER;
    if (is_number) out = static_cast<double>(lua_tonumber(L, -1));
    lua_pop(L, 1);
    return is_number;
}

void LuaVm::set_number(std::string_view name, double value) {
    check_owner();
    lua_State* L = impl_->L;
    lua_pushlstring(L, name.data(), name.size());
    lua_pushnumber(L, static_cast<lua_Number>(value));
    lua_rawset(L, LUA_GLOBALSINDEX);
}

int32_t LuaVm::create_thread(std::string_view global_function) {
    check_owner();
    impl_->touched = true;
    lua_State* L = impl_->L;
    lua_pushlstring(L, global_function.data(), global_function.size());
    lua_rawget(L, LUA_GLOBALSINDEX);
    const int top = lua_gettop(L);
    const int32_t id = impl_->start_thread(L, top, top + 1, 0, std::string(global_function));
    lua_settop(L, top - 1);
    return id;
}

size_t LuaVm::service_threads() {
    check_owner();
    const detail::ExecZone zone;
    Impl& vm = *impl_;
    vm.touched = true;
    std::vector<int32_t> ids;
    ids.reserve(vm.threads.size());
    for (const auto& [id, t] : vm.threads)
        if (!t.killed) ids.push_back(id);
    for (const int32_t id : ids) {
        if (vm.exit_requested) break;
        const auto it = vm.threads.find(id);
        if (it == vm.threads.end() || it->second.killed) continue;
        ThreadRec& t = it->second;  // std::map: stable across insertions made by the script
        const int nargs = t.started ? 0 : t.nargs;
        t.started = true;
        vm.current_thread = id;
        const detail::BudgetSave saved = detail::arm_script_budget(t.co, vm);  // per resume
        if (detail::slow_call_ms() > 0) (void)detail::binding_time_report(0);  // this resume's bindings only
        const detail::SlowCallTimer slow;
        const int st = lua_resume(t.co, nargs);
        detail::restore_script_budget(t.co, saved);
        if (const double ms = slow.over(); ms > 0) {
            lua_Debug where{};
            std::string at;
            for (int level = 1; level <= 8 && lua_getstack(t.co, level, &where) && lua_getinfo(t.co, "Sl", &where); ++level)
                at += (at.empty() ? "" : " < ") + std::string(where.short_src) + ":" + std::to_string(where.currentline);
            if (at.empty()) at = "returned";
            {  // the script's own name: tostring(Script), as PGBase's debug lines print it
                const int top = lua_gettop(vm.L);
                lua_pushstring(vm.L, "tostring");
                lua_rawget(vm.L, LUA_GLOBALSINDEX);
                lua_pushstring(vm.L, "Script");
                lua_rawget(vm.L, LUA_GLOBALSINDEX);
                if (lua_type(vm.L, -2) == LUA_TFUNCTION && lua_pcall(vm.L, 1, 1, 0) == 0 && lua_isstring(vm.L, -1))
                    at = std::string(lua_tostring(vm.L, -1)) + ": " + at;
                lua_settop(vm.L, top);
            }
            char line[96];
            std::snprintf(line, sizeof line, "%.1f ms", ms);
            log::write(log::Level::Warn, "lua", "slow resume: thread " + t.function + " " + line + " (yielded at " + at + ")" + detail::binding_time_report());
        }
        vm.current_thread = -1;
        if (st != 0) {
            const char* m = lua_tostring(t.co, -1);
            if (m && detail::is_runaway_error(m)) ++vm.runaways;
            if (m) vm.record_failure(m);
            vm.error("thread " + std::to_string(id) + " (" + t.function + "): " + (m ? m : "error"));
            log::write(log::Level::Warn, "lua", vm.errors.back());
            t.killed = true;
        } else {
            lua_Debug ar;
            if (lua_getstack(t.co, 0, &ar) == 0) {
                t.killed = true;  // returned
            } else if (lua_gettop(t.co) >= 1 && lua_type(t.co, -1) == LUA_TBOOLEAN && !lua_toboolean(t.co, -1)) {
                t.killed = true;  // coroutine.yield(false): PGBase ScriptExit
            }
        }
        lua_settop(t.co, 0);
    }
    if (vm.exit_requested)
        for (auto& [id, t] : vm.threads) t.killed = true;
    vm.reap();
    return vm.threads.size();
}

size_t LuaVm::thread_count() const {
    check_owner();
    size_t n = 0;
    for (const auto& [id, t] : impl_->threads) n += t.killed ? 0u : 1u;
    return n;
}

bool LuaVm::thread_active(int32_t id) const {
    check_owner();
    const auto it = impl_->threads.find(id);
    return it != impl_->threads.end() && !it->second.killed;
}

bool LuaVm::exit_requested() const {
    check_owner();
    return impl_->exit_requested;
}

std::vector<LuaVm::ThreadInfo> LuaVm::thread_list() const {
    check_owner();
    std::vector<ThreadInfo> out;
    out.reserve(impl_->threads.size());
    for (const auto& [id, t] : impl_->threads) out.push_back(ThreadInfo{id, t.function, t.started, t.killed});  // id order
    return out;
}

int32_t LuaVm::next_thread_id() const {
    check_owner();
    return impl_->next_thread;
}

const LuaVmOptions& LuaVm::options() const {
    check_owner();
    return impl_->options;
}

bool LuaVm::fresh() const {
    check_owner();
    return !impl_->touched;
}

void LuaVm::pool_kill_threads() {
    check_owner();
    Impl& vm = *impl_;
    vm.exit_requested = true;
    for (auto& [id, t] : vm.threads) t.killed = true;
    vm.reap();
    vm.next_thread = 0;
    vm.current_thread = -1;
    lua_State* L = vm.L;
    lua_pushstring(L, kThreadValuesKey);
    lua_newtable(L);
    lua_rawset(L, LUA_REGISTRYINDEX);
    detail::reset_event_queue(L);
    detail::clear_registry_entry_noalloc(L, detail::kProxKey);
}

void LuaVm::collect_garbage() {
    check_owner();
    lua_State* L = impl_->L;
    lua_settop(L, 0);
    lua_setgcthreshold(L, 0);
}

void LuaVm::pool_handout() {
    check_owner();
    impl_->exit_requested = false;
    impl_->current_thread = -1;
}

void LuaVm::set_time(double seconds) {
    check_owner();
    impl_->time = seconds;
}

void LuaVm::set_frame(uint32_t frame) {
    check_owner();
    impl_->frame = frame;
}

void LuaVm::post_event(std::string_view name) {
    check_owner();
    lua_State* L = impl_->L;
    lua_pushlstring(L, name.data(), name.size());
    detail::queue_event(L, lua_gettop(L), 0);
    lua_pop(L, 1);
}

void LuaVm::set_object_global(std::string_view name, objects::ObjectHandle h) {
    check_owner();
    lua_State* L = impl_->L;
    lua_pushlstring(L, name.data(), name.size());
    detail::push_object(L, *impl_, h);
    lua_rawset(L, LUA_GLOBALSINDEX);
}

const std::vector<std::string>& LuaVm::messages() const {
    check_owner();
    return impl_->messages;
}

const std::vector<std::string>& LuaVm::errors() const {
    check_owner();
    return impl_->errors;
}

void LuaVm::clear_diagnostics() {
    check_owner();
    impl_->messages.clear();
    impl_->errors.clear();
}

uint32_t LuaVm::runaway_count() const {
    check_owner();
    return impl_->runaways;
}

int LuaVm::protected_call(lua_State* L, int nargs, int nresults) {
    check_owner();
    const detail::BudgetSave saved = detail::arm_script_budget(L, *impl_);
    const int st = lua_pcall(L, nargs, nresults, 0);
    detail::restore_script_budget(L, saved);
    if (st != 0) {
        const char* m = lua_tostring(L, -1);
        if (m && detail::is_runaway_error(m)) ++impl_->runaways;
        if (m) impl_->record_failure(m);
    }
    return st;
}

std::vector<UnboundHit> LuaVm::unbound_hits() const {
    check_owner();
    std::vector<UnboundHit> out;
    const auto table = binding_table();
    for (size_t i = 0; i < impl_->unbound.size(); ++i) {
        if (impl_->unbound[i] == 0) continue;
        UnboundHit h;
        h.count = impl_->unbound[i];
        h.name = detail::binding_label(table[i]);
        out.push_back(std::move(h));
    }
    std::sort(out.begin(), out.end(), [](const UnboundHit& a, const UnboundHit& b) { return a.name < b.name; });
    return out;
}

uint64_t LuaVm::unbound_total() const {
    check_owner();
    return impl_->unbound_total;
}

void LuaVm::set_bindings_blocked(bool blocked) {
    check_owner();
    impl_->bindings_blocked = blocked;
}

uint64_t LuaVm::blocked_calls() const {
    check_owner();
    return impl_->blocked_calls;
}

// ---------------------------------------------------------------- N1 save / load
//
// Layout (little-endian): u32 version, u8 saved (0: str reason - read() refuses it), u64 FNV-1a 64 of the rest of the
// record (alamo/core/hash.hpp), f64 time, u32 frame, i32 next thread id, u8 exit requested, u8 multiplayer Free_Random warned, u32 thread count, per thread (id order):
// i32 id, i32 registry ref, str function, i32 nargs, u8 started, u8 killed, u32 coroutine object index; then the
// heap (detail::write_heap, vm_persist.cpp) to the end of the chunk.

namespace {
constexpr uint32_t kVmSaveVersion = 1;
}

void LuaVm::write(ByteWriter& w) const {
    check_owner();
    const Impl& vm = *impl_;
    std::string err;
    ByteWriter heap;
    std::vector<lua_State*> cos;
    for (const auto& [id, t] : vm.threads) cos.push_back(t.co);
    std::vector<uint32_t> co_index;
    bool ok = vm.current_thread == -1 && vm.store_tag == 0;
    if (!ok) err = "write() called while a script runs";
    else ok = detail::write_heap(vm.L, &vm, cos, co_index, heap, err);
    w.u32(kVmSaveVersion);
    if (!ok) {
        impl_->save_error = err.empty() ? std::string("unknown error") : err;
        log::write(log::Level::Error, "lua", "cannot save script '" + vm.options.script_name + "': " + impl_->save_error);
        w.boolean(false).str(impl_->save_error);
        return;
    }
    impl_->save_error.clear();
    ByteWriter body;
    body.f64(vm.time).u32(vm.frame).i32(vm.next_thread).boolean(vm.exit_requested).boolean(vm.mp_free_random_warned);
    body.u32(static_cast<uint32_t>(vm.threads.size()));
    size_t k = 0;
    for (const auto& [id, t] : vm.threads) {
        body.i32(id).i32(t.ref).str(t.function).i32(t.nargs).boolean(t.started).boolean(t.killed).u32(co_index[k++]);
    }
    body.raw(heap.bytes());
    // A checksum of the rest: any damaged byte is refused before the heap is rebuilt.
    w.boolean(true).u64(fnv1a64(body.bytes().data(), body.size())).raw(body.bytes());
}

namespace {

// LuaVm::read after the version / checksum: the engine fields, then the heap; commits only when everything is valid.
bool read_vm_body(LuaVm::Impl& vm, ByteReader& r) {
    const double time = r.f64();
    const uint32_t frame = r.u32();
    const int32_t next_thread = r.i32();
    const bool exit_requested = r.boolean();
    const bool warned = r.boolean();
    const uint32_t n = r.u32();
    if (!r.ok() || next_thread < 0 || n > r.remaining() / 22) return false;
    std::map<int32_t, ThreadRec> threads;
    std::vector<int32_t> ids;
    std::vector<uint32_t> co_index;
    for (uint32_t i = 0; i < n; ++i) {
        const int32_t id = r.i32();
        ThreadRec t;
        t.ref = r.i32();
        t.function = r.str();
        t.nargs = r.i32();
        t.started = r.boolean();
        t.killed = r.boolean();
        const uint32_t co = r.u32();
        if (!r.ok() || id < 0 || id >= next_thread || (!ids.empty() && id <= ids.back()) || t.ref <= 0 || t.nargs < 0)
            return false;
        ids.push_back(id);
        co_index.push_back(co);
        threads.emplace(id, std::move(t));
    }
    lua_State* L = nullptr;
    std::vector<lua_State*> states;
    std::string err;
    if (!detail::read_heap(r, vm.L, &vm, panic, co_index, states, L, err)) {
        log::write(log::Level::Warn, "lua", "cannot load script '" + vm.options.script_name + "': " + err);
        return false;
    }
    // Commit: the restored state replaces the VM's own (closed; nothing outside Impl points into it).
    size_t k = 0;
    for (auto& [id, t] : threads) t.co = states[k++];
    lua_State* old = vm.L;
    vm.L = L;
    vm.threads = std::move(threads);
    vm.time = time;
    vm.frame = frame;
    vm.next_thread = next_thread;
    vm.exit_requested = exit_requested;
    vm.mp_free_random_warned = warned;
    vm.current_thread = -1;
    vm.store_tag = 0;
    vm.save_error.clear();
    vm.touched = true;
    vm.query_cache.store = nullptr;
    vm.nearest_store = nullptr;
    // Read "alamo.ai.script" from the registry without lua_pushstring() so we never intern a new string into
    // non-AI VMs on load (which would grow their serialized string table and shift GC thresholds).
    vm.attached.ai_script_id = -1;
    lua_pushnil(vm.L);
    while (lua_next(vm.L, LUA_REGISTRYINDEX) != 0) {
        if (lua_type(vm.L, -2) == LUA_TSTRING) {
            const size_t len = lua_strlen(vm.L, -2);
            const char* key = lua_tostring(vm.L, -2);
            if (len == 15 && std::memcmp(key, "alamo.ai.script", 15) == 0 && lua_type(vm.L, -1) == LUA_TNUMBER) {
                vm.attached.ai_script_id = detail::to_int(lua_tonumber(vm.L, -1));
                lua_pop(vm.L, 2);
                break;
            }
        }
        lua_pop(vm.L, 1);
    }
    lua_close(old);
    if (objects::active_type_remap()) detail::rekey_type_cache(vm.L);  // #144
    return true;
}

}  // namespace

bool LuaVm::read(ByteReader& r) {
    check_owner();
    if (r.u32() != kVmSaveVersion || !r.ok()) return false;
    const bool saved = r.boolean();
    if (!r.ok() || !saved) return false;
    const uint64_t sum = r.u64();
    const std::span<const uint8_t> rest = r.raw(r.remaining());
    if (!r.ok() || fnv1a64(rest.data(), rest.size()) != sum) return false;
    ByteReader body(rest);
    return read_vm_body(*impl_, body);
}

const std::string& LuaVm::save_error() const {
    check_owner();
    return impl_->save_error;
}

LuaVm::HeapInfo LuaVm::heap_info() const {
    check_owner();
    return detail::heap_stats(impl_->L);
}

bool LuaVm::gc_busy() const {
    check_owner();
    const lua_State* L = impl_->L;
    return L->ci != L->base_ci || impl_->current_thread >= 0;
}

void LuaVm::collect_detached(uint32_t threshold_percent) {  // no check_owner(): see the header
    if (impl_ && impl_->finalized_for_close) {
        log::errorf("alamo lua", "LuaVm collected after finalize_for_close()");
        std::abort();
    }
    lua_State* L = impl_->L;
    t_gc_scheduled = true;
    alamo_luaC_collect(L, 0);
    t_gc_scheduled = false;
    const uint64_t t = static_cast<uint64_t>(G(L)->GCthreshold) * std::max<uint32_t>(threshold_percent, 100u) / 100u;
    G(L)->GCthreshold = static_cast<lu_mem>(std::min<uint64_t>(t, MAX_LUMEM));
}

void LuaVm::run_finalizers() {
    check_owner();
    lua_State* L = impl_->L;
    if (G(L)->tmudata) luaC_callGCTM(L);
}

namespace {
void call_all_finalizers(lua_State* L, void*) { luaC_callGCTM(L); }
}  // namespace

void LuaVm::finalize_for_close() {
    check_owner();
    lua_State* L = G(impl_->L)->mainthread;
    // lua_close's steps before close_state (lstate.c): a second lua_close then finds nothing left to finalize.
    luaF_close(L, L->stack);
    luaC_separateudata(L);
    L->errfunc = 0;
    do {
        L->ci = L->base_ci;
        L->base = L->top = L->ci->base;
        L->nCcalls = 0;
    } while (luaD_rawrunprotected(L, call_all_finalizers, nullptr) != 0);
    // lua_close finalizes only the userdata that were finalizable when it started; one a finalizer created is freed
    // unfinalized. Mark those finalized (lgc.c markfinalized: bit 1 of `marked` cleared) so the later lua_close, on
    // whichever thread, runs no Lua code either.
    for (GCObject* o = G(L)->rootudata; o != nullptr; o = o->gch.next)
        gcotou(o)->uv.marked = static_cast<lu_byte>(gcotou(o)->uv.marked & ~(1u << 1));
    impl_->finalized_for_close = true;
    emit_vm_trace(id_, owner_, LuaVmTraceEvent::Finalized, true);
}

int LuaVm::resolve_method(std::string_view cls, std::string_view name) const {
    const uint32_t c = detail::class_id(cls);
    if (c == detail::kNoClass) return -1;
    const uint32_t s = detail::find_method(c, name);
    if (s == detail::kNoBinding) return -1;
    return detail::method_slots()[s].fn ? 1 : 0;
}

}  // namespace alamo::lua
