// What a stopped script looks like: its stack and the values in it (debugger.hpp).
//
// Everything is read straight from Lua's structures, on the thread that owns the VM (debug::while_stopped). Nothing is
// pushed on a Lua stack, no string is interned and no metamethod runs, so looking at a script changes nothing in it.
#pragma once
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "debugger.hpp"

struct Table;    // lobject.h
struct lua_TObject;

namespace alamo::lua::debug {

struct Frame {
    lua_State* L = nullptr;
    LuaVm::Impl* vm = nullptr;
    int ci = 0;          // index from L->base_ci; 0 = calls lost to a tail call
    std::string name;    // function
    std::string script;  // file chunk ("Data\Scripts\AI\Plan.lua"); empty for engine functions and loadstring chunks
    int line = 0;        // 0 = none
};

struct Variable {
    std::string name;
    std::string value;
    std::string type;
    int children = 0;  // Inspector::variables() reference, 0 = none
};

struct Scope {
    const char* name;
    int children;
};

class Inspector {
public:
    explicit Inspector(std::span<const Running> running);

    const std::vector<Frame>& frames() const { return frames_; }  // innermost first
    std::vector<Scope> scopes(int frame);
    std::vector<Variable> variables(int reference);
    // In a frame, or in the globals of the innermost one (-1). std::runtime_error says why there is no value.
    Variable evaluate(int frame, const std::string& expression);

private:
    using List = std::function<std::vector<Variable>()>;
    int add(List list);
    Variable describe(std::string name, const lua_TObject& value, LuaVm::Impl& vm);
    std::vector<Variable> locals(const Frame& frame);
    std::vector<Variable> upvalues(const Frame& frame);
    std::vector<Variable> fields(const Table& table, LuaVm::Impl& vm);

    std::vector<Frame> frames_;
    std::vector<List> lists_;  // reference - 1
};

// The lines of a script a breakpoint can stop on, ascending. False and `error` when it does not compile.
bool code_lines(std::string_view script, std::vector<int>& lines, std::string& error);

// UTF-8 for the client. Script text is Windows-1252 or UTF-8; a byte that is not UTF-8 is read as Latin-1.
std::string to_utf8(std::string_view text);

}  // namespace alamo::lua::debug
