// Breakpoints and the stop / resume hand-over of the Lua debugger (debugger.hpp).
#include "debugger.hpp"

#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <exception>
#include <memory>
#include <mutex>
#include <utility>

#include "alamo/core/ascii.hpp"
#include "alamo/core/log.hpp"
#include "vm_internal.hpp"

// Lua internals (the patched copies in the build dir). Included last, as in vm_persist.cpp.
#include "lobject.h"
#include "lstate.h"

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
    const std::function<void(std::span<const Running>)>* read = nullptr;  // while_stopped's, until it has run
    std::exception_ptr read_error;

    std::atomic<uint64_t> scripts_version{1};  // moves with `scripts`
    std::atomic<bool> pause{false};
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

void stop(const Stop& why) {
    Session& s = session();
    const std::lock_guard turn(s.turn);
    std::unique_lock lock(s.m);
    if (!attached()) return;  // the client left while this thread waited for its turn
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

void leave() noexcept { t_running.pop_back(); }

void line(lua_State* L, int line) noexcept {
    if (t_running.empty()) return;
    // An exception must not unwind through Lua's own frames.
    try {
        Session& s = session();
        if (s.pause.load(std::memory_order_relaxed) && s.pause.exchange(false)) return stop({"pause", {}});
        Stop hit{"breakpoint", {}};
        for (const Breakpoint& b : breakpoints_of(getstr(ci_func(L->ci)->l.p->source)))
            if (b.line == line) hit.breakpoints.push_back(b.id);
        if (!hit.breakpoints.empty()) stop(hit);
    } catch (const std::exception& e) {
        log::errorf("lua", "debugger: %s", e.what());
    }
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

bool stopped() {
    Session& s = session();
    const std::lock_guard lock(s.m);
    return s.stopped;
}

bool resume() {
    Session& s = session();
    const std::lock_guard lock(s.m);
    if (!std::exchange(s.stopped, false)) return false;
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
