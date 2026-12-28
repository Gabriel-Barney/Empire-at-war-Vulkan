// The Lua debugger's stop and resume logic, between the VM's hook (lua_vm.cpp) and the protocol (debug_server.cpp).
//
// Script threads call the first group of functions, the server's thread the second. A script that stops blocks inside
// line(), raised() or script_stopped() and runs the closures the server hands to while_stopped(), so Lua memory is only
// ever read by the thread that owns the VM. When two threads run scripts (the AI lane beside the simulation), one is
// shown at a time and the other waits at its own stop for its turn.
#pragma once
#include <atomic>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/lua/lua_vm.hpp"

namespace alamo::lua::debug {

// A script file as a breakpoint and a Lua chunk both name it. Two paths with a Data\Scripts folder match on what is
// below it, others on the file name. Case, slashes and .lua / .lc do not matter.
class ScriptPath {
public:
    explicit ScriptPath(std::string_view path);
    bool matches(const ScriptPath& other) const;
    bool operator==(const ScriptPath&) const = default;

private:
    std::string text_;     // lower case, backslashes, no extension
    bool rooted_ = false;  // text_ is relative to Data\Scripts
};

class Expression;  // debug_expr.hpp

struct Breakpoint {
    int id = 0;
    int line = 0;
    std::shared_ptr<const Expression> condition;  // null: always
};

struct Stop {
    std::string reason;  // "breakpoint", "step", "pause" or "exception" (DAP StoppedEvent)
    std::vector<int> breakpoints;
    std::string text;  // the script error, or why a condition could not be evaluated
};

// How a stopped script goes on. A step ends at the next line that runs in the same function or its caller (Over), in any
// function (In) or in the caller (Out), or in the script that resumed the coroutine when that yields or ends first.
enum class Step { None, In, Over, Out };

enum class StopOnError { Never, Uncaught, Always };

// One host call or coroutine resume in progress on this thread, outermost first.
struct Running {
    lua_State* L = nullptr;
    LuaVm::Impl* vm = nullptr;
    int base = 0;  // its frames are the CallInfo entries of L above this index
};

// ---- script threads ----
inline std::atomic<bool> g_attached{false};
inline bool attached() noexcept { return g_attached.load(std::memory_order_relaxed); }
void enter(lua_State* L, LuaVm::Impl& vm);
bool enter(lua_State* coroutine);  // resumed by a script; false when that began before the client attached
void leave() noexcept;
void line(lua_State* L, int line) noexcept;  // may block
void raised(lua_State* L) noexcept;             // a script error, on L's top, before it unwinds; may block
void script_stopped(const char* message) noexcept;  // an engine call that ends the script without a Lua error; may block

// ---- the server ----
// `on_stop` runs on the stopped script's thread, before it waits.
void attach(std::function<void(const Stop&, std::span<const Running>)> on_stop);
void detach();  // forgets the breakpoints and lets a stopped script run on
void set_breakpoints(std::string_view path, std::vector<Breakpoint> breakpoints);  // replaces the file's
void pause();                                                                      // at the next line of any script
void set_stop_on_error(StopOnError when);
bool stopped();
bool resume(Step step = Step::None);  // false when nothing is stopped
// Runs `read` on the stopped script's thread and waits for it; what it throws is thrown here. False when nothing is
// stopped.
bool while_stopped(const std::function<void(std::span<const Running>)>& read);

}  // namespace alamo::lua::debug
