// Lua expressions the debugger evaluates in a stopped script: watches and breakpoint conditions.
//
// Only expressions that read values. What would call a function, assign a variable or create a table is refused, when
// the text is parsed if it shows there and otherwise when it is evaluated (a metamethod). Evaluating reads Lua's
// structures directly: nothing is pushed on a Lua stack, no string is interned and no metamethod runs, so the script
// goes on exactly as if it had not been looked at.
//
// Errors are std::runtime_error; what() is meant for the user.
#pragma once
#include <cstddef>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

struct CallInfo;  // lstate.h
struct lua_State;
struct lua_TObject;  // lobject.h

namespace alamo::lua::debug {

int current_pc(const CallInfo& call);  // of a Lua function in progress
std::string number_text(double v);    // as tostring prints it

struct Value {
    const lua_TObject* object = nullptr;  // a value in Lua's memory, valid until the script runs on. Null: `computed`
    std::variant<std::monostate, bool, double, std::string> computed = {};

    int type() const;                 // LUA_TNIL, ...
    bool truthy() const;              // as `if` takes it
    double number() const;            // only when type() is LUA_TNUMBER
    std::string_view string() const;  // only when type() is LUA_TSTRING; views this Value or Lua's memory
    void store(lua_TObject& out) const;  // not for a computed string, which Lua does not hold
};

// What a name means in one stack frame: its innermost local, else its upvalue, else a field of its function's globals.
struct Names {
    lua_State* L = nullptr;
    int ci = 0;  // index from L->base_ci. 0, or the frame of a C function: only the globals of L

    const lua_TObject* find(std::string_view name) const;  // never null; throws when reading the global calls a function
};

class Expression {
public:
    explicit Expression(std::string source);  // parses; needs no VM

    // On the thread that owns the VM, while the script is stopped.
    Value evaluate(const Names& names) const;

private:
    enum class Op {
        Constant, Name, Index, Negate, Not, And, Or, Add, Subtract, Multiply, Divide, Concat,
        Equal, NotEqual, Less, LessEqual, Greater, GreaterEqual,
    };
    struct Node {
        Op op = Op::Constant;
        int left = -1;  // operands, indices in nodes_
        int right = -1;
        size_t begin = 0;  // its text in source_
        size_t end = 0;
        int depth = 1;
        Value value = {};  // Constant; Name: the name
    };
    struct BinaryOperator;
    class Parser;
    class Evaluator;

    std::string source_;
    std::vector<Node> nodes_;
    int root_ = -1;
};

}  // namespace alamo::lua::debug
