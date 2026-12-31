// Breakpoints and the stop / resume hand-over of the Lua debugger (debugger.hpp).
#include "debugger.hpp"

#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

#include "alamo/core/ascii.hpp"
#include "alamo/core/log.hpp"
#include "debug_expr.hpp"
#include "vm_internal.hpp"

// Lua internals (the patched copies in the build dir). Included last, as in vm_persist.cpp.
#include "lobject.h"
#include "lstate.h"

// CMakeLists.txt patches on lbaselib.c
extern int alamo_lua_catches(lua_CFunction f);   // pcall, xpcall
extern int alamo_lua_rethrows(lua_CFunction f);  // the function coroutine.wrap returns

namespace alamo::lua::debug {

namespace {

struct Script {
    ScriptPath path;
    std::vector<Breakpoint> breakpoints;
};
using Scripts = std::vector<Script>;

struct Session {
    std::mutex turn;  // held by the script thread that is stopped

    std::mutex m;  // everything below
    std::condition_variable changed;
    std::function<void(const Stop&, std::span<const Running>)> on_stop;
    std::shared_ptr<const Scripts> scripts = std::make_shared<const Scripts>();
    bool stopped = false;
    Step step = Step::None;  // how the stopped script goes on
    const std::function<void(std::span<const Running>)>* read = nullptr;  // while_stopped's, until it has run
    std::exception_ptr read_error;

    std::atomic<uint64_t> scripts_version{1};  // moves with `scripts`
    std::atomic<bool> pause{false};
    std::atomic<StopOnError> stop_on_error{StopOnError::Never};
    std::atomic<uint64_t> stops{0};  // moves with each stop and when the client leaves: older steps are over
};

Session& session() {
    static Session s;
    return s;
}

thread_local std::vector<Running> t_running;

// The breakpoints of the chunk this thread ran last. Compared by name: a freed name's address can be reused.
struct ChunkCache {
    uint64_t version = 0;
    std::shared_ptr<const Scripts> scripts;
    std::string chunk;
    std::vector<Breakpoint> breakpoints;
};
thread_local ChunkCache t_chunk;

const std::vector<Breakpoint>& breakpoints_of(const char* chunk) {
    Session& s = session();
    ChunkCache& c = t_chunk;
    const uint64_t version = s.scripts_version.load(std::memory_order_acquire);
    if (c.version == version && c.chunk == chunk) return c.breakpoints;
    if (c.version != version) {
        const std::lock_guard lock(s.m);
        c.scripts = s.scripts;
        c.version = version;
    }
    c.chunk = chunk;
    c.breakpoints.clear();
    if (!c.scripts->empty()) {
        const ScriptPath path(c.chunk);
        for (const Script& script : *c.scripts)
            if (script.path.matches(path))
                c.breakpoints.insert(c.breakpoints.end(), script.breakpoints.begin(), script.breakpoints.end());
    }
    return c.breakpoints;
}

// A Lua state by its VM and creation serial: its address can be another script's later.
struct StateId {
    uint64_t vm = 0;
    unsigned serial = 0;
    bool operator==(const StateId&) const = default;
};
StateId id_of(const Running& r) { return {r.vm->owner->id(), r.L->alamo_serial}; }

// The step the scripts of this thread are in.
struct Stepping {
    Step kind = Step::None;
    uint64_t stop = 0;             // Session::stops when it began
    std::optional<StateId> state;  // what it began in; nothing once that has ended
    int depth = 0;
    int caller_pc = -1;
    std::vector<StateId> callers;  // the states that waited for it
};
thread_local Stepping t_step;
thread_local bool t_raised = false;  // an error was raised since the last line

// The calls in progress on L, with those lost to tail calls.
int depth(const lua_State* L) {
    int n = 0;
    for (const CallInfo* ci = L->ci; ci > L->base_ci; --ci) n += 1 + ((ci->state & CI_C) ? 0 : ci->u.l.tailcalls);
    return n;
}

// Where the function that called the running one is. Two calls on one line differ in it.
int caller_pc(const lua_State* L) {
    const CallInfo* caller = L->ci - 1;
    return caller > L->base_ci && !(caller->state & CI_C) ? current_pc(*caller) : -1;
}

bool step_ends() {
    const Stepping& step = t_step;
    if (step.kind == Step::None || step.stop != session().stops.load(std::memory_order_relaxed)) return false;
    const lua_State* L = t_running.back().L;
    const StateId now = id_of(t_running.back());
    if (now == step.state) {
        if (step.kind == Step::In) return true;
        const int calls = depth(L);
        return calls < step.depth || (step.kind == Step::Over && calls == step.depth && caller_pc(L) == step.caller_pc);
    }
    if (std::ranges::find(t_running, step.state, id_of) != t_running.end()) return step.kind == Step::In;
    return std::ranges::find(step.callers, now) != step.callers.end();
}

void stop(const Stop& why) {
    Session& s = session();
    const std::lock_guard turn(s.turn);
    std::unique_lock lock(s.m);
    if (!attached()) return;  // the client left while this thread waited for its turn
    ++s.stops;
    s.on_stop(why, t_running);
    s.stopped = true;
    while (s.stopped) {
        s.changed.wait(lock, [&] { return !s.stopped || s.read; });
        if (!s.read) continue;
        try {
            (*s.read)(t_running);
        } catch (...) {
            s.read_error = std::current_exception();
        }
        s.read = nullptr;
        s.changed.notify_all();
    }
    const lua_State* L = t_running.back().L;
    t_step = {s.step, s.stops, id_of(t_running.back()), depth(L), caller_pc(L), {}};
    for (const Running& r : t_running)
        if (id_of(r) != t_step.state) t_step.callers.push_back(id_of(r));
}

// A condition that cannot be evaluated stops too, and says why.
bool holds(const Breakpoint& b, const Names& names, std::string& problem) {
    if (!b.condition) return true;
    try {
        return b.condition->evaluate(names).truthy();
    } catch (const std::runtime_error& e) {
        problem = std::string("breakpoint condition: ") + e.what();
        return true;
    }
}

bool runs(const CallInfo* ci, int (*is)(lua_CFunction)) { return ci_func(ci)->c.isC && is(ci_func(ci)->c.f); }

// A pcall of the script itself is waiting below. What the engine or a coroutine.resume catches has ended the script.
bool caught() {
    for (auto r = t_running.rbegin(); r != t_running.rend(); ++r) {
        for (const CallInfo* ci = r->L->ci; ci > r->L->base_ci + r->base; --ci)
            if (runs(ci, alamo_lua_catches)) return true;
        const auto resumer = r + 1;
        if (resumer == t_running.rend() || resumer->L == r->L || !runs(resumer->L->ci, alamo_lua_rethrows)) return false;
    }
    return false;
}

void error(std::string message, bool is_caught) {
    // A script that is built ahead with engine calls refused fails when it needs one, and is then built again.
    if (t_running.back().vm->bindings_blocked) return;
    const StopOnError when = session().stop_on_error.load(std::memory_order_relaxed);
    if (when == StopOnError::Always || (when == StopOnError::Uncaught && !is_caught)) stop({"exception", {}, std::move(message)});
}

// An exception must not unwind through Lua's own frames.
template <class F>
void guarded(F&& f) noexcept {
    if (t_running.empty()) return;  // began before the client attached
    try {
        f();
    } catch (const std::exception& e) {
        log::errorf("lua", "debugger: %s", e.what());
    }
}

}  // namespace

ScriptPath::ScriptPath(std::string_view path) {
    if (path.starts_with('@')) path.remove_prefix(1);
    text_ = ascii_lower(path);
    std::replace(text_.begin(), text_.end(), '/', '\\');
    for (const std::string_view extension : {".lua", ".lc"})
        if (text_.ends_with(extension)) {
            text_.resize(text_.size() - extension.size());
            break;
        }
    constexpr std::string_view kRoot = "data\\scripts\\";
    const size_t root = text_.rfind(kRoot);
    rooted_ = root != std::string::npos && (root == 0 || text_[root - 1] == '\\');
    if (rooted_) text_.erase(0, root + kRoot.size());
}

bool ScriptPath::matches(const ScriptPath& other) const {
    if (rooted_ && other.rooted_) return text_ == other.text_;
    const auto name = [](const std::string& s) { return std::string_view(s).substr(s.rfind('\\') + 1); };
    return name(text_) == name(other.text_);
}

void enter(lua_State* L, LuaVm::Impl& vm) {
    // A suspended or new coroutine is about to be resumed, so all of its frames belong to this entry. Anything else is
    // a call on top of what L runs now.
    const bool resumed = L->ci == L->base_ci || (L->ci->state & CI_YIELD);
    t_running.push_back({L, &vm, resumed ? 0 : static_cast<int>(L->ci - L->base_ci)});
}

bool enter(lua_State* coroutine) {
    if (t_running.empty()) return false;
    t_running.push_back({coroutine, t_running.back().vm, 0});
    return true;
}

void leave() noexcept {
    const Running last = t_running.back();
    t_running.pop_back();
    if (t_step.kind == Step::None || last.base > 0 || (last.L->ci->state & CI_YIELD)) return;
    // This script has ended. What runs on the same state later is not part of the step.
    const StateId ended = id_of(last);
    std::erase(t_step.callers, ended);
    if (t_step.state == ended) t_step.state.reset();
    if (!t_step.state && t_step.callers.empty()) t_step.kind = Step::None;
}

void line(lua_State* L, int line) noexcept {
    guarded([&] {
        t_raised = false;
        Session& s = session();
        if (s.pause.load(std::memory_order_relaxed) && s.pause.exchange(false)) return stop({"pause", {}, {}});
        Stop hit{"breakpoint", {}, {}};
        for (const Breakpoint& b : breakpoints_of(getstr(ci_func(L->ci)->l.p->source)))
            if (b.line == line && holds(b, {L, static_cast<int>(L->ci - L->base_ci)}, hit.text)) hit.breakpoints.push_back(b.id);
        if (!hit.breakpoints.empty()) stop(hit);
        else if (step_ends()) stop({"step", {}, {}});
    });
}

void raised(lua_State* L) noexcept {
    guarded([&] {
        if (t_running.back().L != L) return;  // a coroutine that began before the client attached
        if (std::exchange(t_raised, true) && runs(L->ci, alamo_lua_rethrows)) return;  // known from inside the coroutine
        const TObject* value = L->top - 1;
        error(ttisstring(value) ? svalue(value) : "error object: a " + std::string(lua_typename(L, ttype(value))), caught());
    });
}

void script_stopped(const char* message) noexcept {
    guarded([&] { error(message, false); });
}

void attach(std::function<void(const Stop&, std::span<const Running>)> on_stop) {
    Session& s = session();
    const std::lock_guard lock(s.m);
    s.on_stop = std::move(on_stop);
    g_attached.store(true, std::memory_order_relaxed);
}

void detach() {
    Session& s = session();
    const std::lock_guard lock(s.m);
    g_attached.store(false, std::memory_order_relaxed);
    s.on_stop = nullptr;
    s.scripts = std::make_shared<const Scripts>();
    s.scripts_version.fetch_add(1, std::memory_order_release);
    s.pause = false;
    s.stop_on_error = StopOnError::Never;
    ++s.stops;
    s.step = Step::None;
    s.stopped = false;
    s.changed.notify_all();
}

void set_breakpoints(std::string_view path, std::vector<Breakpoint> breakpoints) {
    Session& s = session();
    const ScriptPath key(path);
    const std::lock_guard lock(s.m);
    auto next = std::make_shared<Scripts>(*s.scripts);
    std::erase_if(*next, [&](const Script& script) { return script.path == key; });
    if (!breakpoints.empty()) next->push_back({key, std::move(breakpoints)});
    s.scripts = std::move(next);
    s.scripts_version.fetch_add(1, std::memory_order_release);
}

void pause() { session().pause = true; }

void set_stop_on_error(StopOnError when) { session().stop_on_error = when; }

bool stopped() {
    Session& s = session();
    const std::lock_guard lock(s.m);
    return s.stopped;
}

bool resume(Step step) {
    Session& s = session();
    const std::lock_guard lock(s.m);
    if (!std::exchange(s.stopped, false)) return false;
    s.step = step;
    s.changed.notify_all();
    return true;
}

bool while_stopped(const std::function<void(std::span<const Running>)>& read) {
    Session& s = session();
    std::unique_lock lock(s.m);
    if (!s.stopped) return false;
    s.read = &read;
    s.changed.notify_all();
    s.changed.wait(lock, [&] { return s.read == nullptr; });
    if (s.read_error) std::rethrow_exception(std::exchange(s.read_error, nullptr));
    return true;
}

}  // namespace alamo::lua::debug
