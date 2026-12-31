// The debugger's expressions (src/debug_expr.hpp), beside the VM that would run them.
//   * an expression without calls gives the value the VM gives, and an error where the VM raises one;
//   * what calls a function, assigns or creates a table is refused, with a message that says so;
//   * names resolve as in the frame: locals, upvalues, globals;
//   * evaluating changes nothing a save contains.
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <lua.h>

#include "alamo/core/bytes.hpp"
#include "alamo/lua/lua_vm.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"
#include "debug_expr.hpp"

using alamo::lua::LuaHost;
using alamo::lua::LuaVm;
using alamo::lua::debug::Expression;
using alamo::lua::debug::Names;
using alamo::lua::debug::Value;

namespace {

constexpr const char* kGlobals = R"(
one, two, zero, name, digits = 1, 2, 0, "Rebel", " 12 "
yes, no = true, false
t = { name = "tie", list = { 10, 20, 30 }, [1.5] = "half", [true] = "bool", [-3] = "minus", inner = { x = 5 } }
same_t = t
other = {}

base = { deep = "found", x = 1 }
middle = setmetatable({ x = 2 }, { __index = base })
derived = setmetatable({}, { __index = middle })
plain_meta = setmetatable({}, {})

calls = 0
local function called() calls = calls + 1; return calls end
lazy = setmetatable({ raw = 7 }, { __index = called })
behind = setmetatable({}, { __index = lazy })
local ops = { __eq = called, __lt = called, __add = called, __unm = called, __concat = called }
p, q = setmetatable({}, ops), setmetatable({}, ops)
le = setmetatable({}, { __le = called })
odd = setmetatable({}, { __index = 5 })
unshared = setmetatable({}, { __eq = function() calls = calls + 1 end, __lt = function() calls = calls + 1 end })

ring_a, ring_b = {}, {}
setmetatable(ring_a, { __index = ring_b })
setmetatable(ring_b, { __index = ring_a })
function f() calls = calls + 1 end
)";

std::string show(const Value& v) {
    char buf[64];
    switch (v.type()) {
    case LUA_TNIL: return "nil";
    case LUA_TBOOLEAN: return v.truthy() ? "true" : "false";
    case LUA_TNUMBER:
        if (std::isnan(v.number())) return "nan";
        std::snprintf(buf, sizeof buf, "%.17g", v.number());
        return buf;
    case LUA_TSTRING: return "'" + std::string(v.string()) + "'";
    default: return "type " + std::to_string(v.type());
    }
}

// The global `result`, read through Lua's own interface.
std::string show_result(lua_State* L) {
    lua_pushstring(L, "result");
    lua_rawget(L, LUA_GLOBALSINDEX);
    Value v;
    const int type = lua_type(L, -1);
    if (type == LUA_TBOOLEAN) v.computed = lua_toboolean(L, -1) != 0;
    if (type == LUA_TNUMBER) v.computed = static_cast<double>(lua_tonumber(L, -1));
    if (type == LUA_TSTRING) v.computed = std::string(lua_tostring(L, -1), lua_strlen(L, -1));
    lua_pop(L, 1);
    return type > LUA_TSTRING || type == LUA_TLIGHTUSERDATA ? "type " + std::to_string(type) : show(v);
}

// The value, or "error: ..." with where it was found.
std::string evaluated(const Names& names, const std::string& text) {
    try {
        const Expression e(text);
        try {
            return show(e.evaluate(names));
        } catch (const std::runtime_error& error) {
            return std::string("error: ") + error.what();
        }
    } catch (const std::runtime_error& error) {
        return std::string("refused: ") + error.what();
    }
}

void expect(const std::string& what, const std::string& actual, const std::string& wanted) {
    CHECK(actual == wanted);
    if (actual != wanted) std::printf("  %s\n    gave   %s\n    wanted %s\n", what.c_str(), actual.c_str(), wanted.c_str());
}

void define(LuaVm& vm, const std::string& script) {
    std::string err;
    const bool ran = vm.run(script, "test", &err);
    CHECK(ran);
    if (!ran) std::printf("  %s\n", err.c_str());
}

const char* const kValues[] = {
    // literals
    "nil", "true", "false", "0", "12.5", ".5", "3.", "1e3", "2.5E-3", "'a'", R"("it's")", R"('\65\066\0677\n\t\\\'\q')",
    "'a\\\nb'", "[[long]]", "[[\nline\nline]]", "[[a [[b]] c]]", "[[]]", "''", "'nul\\0byte'",
    "one -- a comment", "one --[[ a [[nested]] comment ]] + two", "\n one\n+\ttwo ",
    // names and fields
    "one", "missing", "t", "f", "t.name", "t.missing", "t['name']", "t[\"na\" .. 'me']", "t.list[2]", "t.list[one + 1]",
    "t.list['2']", "t.list[99]", "t.list[0]", "t[1.5]", "t[yes]", "t[no]", "t[-3]", "t[nil]", "t[0/0]", "t[t]", "t.inner.x",
    "(t).name", "(nil or t).inner['x']", "t['never seen ' .. 'by this VM']", "derived.deep", "derived.x", "middle.x",
    "derived.missing", "plain_meta.x", "p.missing", "lazy.raw", "behind.raw",
    // arithmetic
    "1 + 2 * 3", "(1 + 2) * 3", "10 - 4 - 3", "2 / 4 / 2", "2 * 3 + 4 / 8", "-one", "- -one", "-(-3)", "-two * 3", "2 - -2",
    "'10' + 5", "digits * 2", "' 0x10 ' + 0", "-'3'", "-digits", "1 / zero", "-1 / zero", "zero / zero", "-0", "1 / -0",
    "-zero", "1 / -zero", "1e308 * 10", "0.1 + 0.2",
    // concatenation
    "1 .. 2", "'a' .. 'b' .. 'c'", "'n' .. 1 + 2 .. 'm'", "0.1 .. ''", "1e15 .. ''", "123456789012345678 .. ''", "-0.5 .. ''",
    "name .. ' ' .. two", "1 .. 2 == '12'", "1 / zero .. ''",
    // comparison
    "1 == 1", "1 == '1'", "'a' == 'a'", "name == 'Rebel'", "name ~= 'Rebel'", "nil == false", "missing == nil", "t == same_t",
    "t == other", "t ~= other", "t == nil", "f == f", "f == t", "yes == true", "no == nil", "zero / zero == zero / zero",
    "p == p", "p == unshared", "p == t", "1 < 2", "2 < 1", "2 <= 2", "3 > 2", "2 >= 3", "'a' < 'b'", "'B' < 'a'", "'a' < 'ab'",
    "'' < 'a'", "'\\200' > 'z'", "'a\\0b' < 'a\\0c'", "'a\\0' > 'a'", "'a' <= 'a'", "'10' < '9'", "1 < 2 == true",
    "0/0 < 1", "0/0 >= 1",
    // logic
    "not nil", "not 0", "not one == two", "not (one == two)", "yes and 1", "no and 1", "nil and 1", "no or 'x'", "0 or 'x'",
    "nil or false", "false or nil", "1 or 2 and 3", "nil and 1 or 2", "one == 1 and two == 2", "one > two or two > one",
    "not yes or yes", "no and missing.field", "yes or missing.field", "no and p == q", "yes or lazy.x", "one and two and t.name",
};

// The VM raises an error for these, and nothing in them calls a function.
const std::pair<const char*, const char*> kErrors[] = {
    {"missing.field", "attempt to index `missing' (a nil value)"},
    {"t.missing.field", "attempt to index `t.missing' (a nil value)"},
    {"t.list[1].x", "attempt to index `t.list[1]' (a number value)"},
    {"name.x", "attempt to index `name' (a string value)"},
    {"('a').x", "attempt to index `'a'' (a string value)"},
    {"f.x", "attempt to index `f' (a function value)"},
    {"odd.x", "attempt to index the __index of `odd' (a number value)"},
    {"ring_a.x", "loop in the __index tables of `ring_a'"},
    {"one + missing", "attempt to perform arithmetic on `missing' (a nil value)"},
    {"missing + name", "attempt to perform arithmetic on `missing' (a nil value)"},
    {"one * name", "attempt to perform arithmetic on `name' (a string value)"},
    {"t - 1", "attempt to perform arithmetic on `t' (a table value)"},
    {"-t", "attempt to perform arithmetic on `t' (a table value)"},
    {"-'x'", "attempt to perform arithmetic on `'x'' (a string value)"},
    {"'' + 1", "attempt to perform arithmetic on `''' (a string value)"},
    {"name .. nil", "attempt to concatenate `nil' (a nil value)"},
    {"t.inner .. 'x'", "attempt to concatenate `t.inner' (a table value)"},
    {"'x' .. yes", "attempt to concatenate `yes' (a boolean value)"},
    {"1 < '2'", "attempt to compare number with string in `1 < '2''"},
    {"1 > '2'", "attempt to compare string with number in `1 > '2''"},
    {"missing <= missing", "attempt to compare two nil values in `missing <= missing'"},
    {"yes < no", "attempt to compare two boolean values in `yes < no'"},
    {"t >= other", "attempt to compare two table values in `t >= other'"},
    {"p < unshared", "attempt to compare two table values in `p < unshared'"},
    {"yes and missing.field", "attempt to index `missing' (a nil value)"},
};

void test_values() {
    alamo::test::section("values and errors, as the VM gives them");
    LuaVm vm{LuaHost{}};
    define(vm, kGlobals);
    const Names names{vm.state()};
    for (const char* text : kValues) {
        define(vm, std::string("result = ") + text);
        expect(text, evaluated(names, text), show_result(vm.state()));
    }
    for (const auto& [text, message] : kErrors) {
        CHECK(!vm.run(std::string("result = ") + text, "test"));
        expect(text, evaluated(names, text), std::string("error: ") + message);
    }

    // A value in Lua's memory is given as such, so that the client can open it.
    CHECK(Expression("t").evaluate(names).object == names.find("t"));
    CHECK(Expression("t.inner").evaluate(names).object != nullptr);
    CHECK(Expression("1 + 1").evaluate(names).object == nullptr);

    // The longest chain of __index tables is the VM's.
    for (int tables = 100; tables <= 105; ++tables) {
        define(vm, "chain = { x = 1 } for i = 2, " + std::to_string(tables) + " do chain = setmetatable({}, { __index = chain }) end");
        const bool found = vm.run("result = chain.x", "test");
        CHECK(found == (tables <= 102));
        CHECK((evaluated(names, "chain.x") == "1") == found);
    }
}

void test_refused() {
    alamo::test::section("refused");
    constexpr const char* kReads = "; the debugger only reads values";
    const auto refused = [](const std::string& text, const std::string& message) {
        expect(text, evaluated({}, text), "refused: " + message);  // while parsing: there is no VM
    };
    for (const char* call : {"f()", "f(1, 2)", "f 'x'", "f \"x\"", "f [[x]]", "f { 1 }", "1 + f()", "no and f()"})
        refused(call, std::string("`f(...)' would call a function") + kReads);
    refused("t.list.get(1)", std::string("`t.list.get(...)' would call a function") + kReads);
    refused("Object:Get_Hull()", std::string("`Object:Get_Hull(...)' would call a function") + kReads);
    refused("(f)(1)", std::string("`(f)(...)' would call a function") + kReads);
    refused("2 ^ 3", std::string("`^' would call the global function __pow") + kReads);
    for (const char* assignment : {"one = 2", "t.name = 'x'", "t[1] = 2", "(one = 2)", "t[one = 2]"})
        refused(assignment, std::string("`=' would assign a variable") + kReads + " (use == to compare)");
    refused("{ 1, 2 }", std::string("a table constructor would create a table") + kReads);
    refused("one == {}", std::string("a table constructor would create a table") + kReads);
    refused("function() end", std::string("a function literal would create a function") + kReads);
    for (const char* keyword : {"local", "if", "while", "for", "repeat", "return", "do", "break"})
        refused(std::string(keyword) + " x", "`" + std::string(keyword) + "' begins a statement; the debugger only evaluates expressions");
    refused("...", "`...' is not a value in Lua 5.0; the extra arguments are in the table `arg'");
    refused("5 % 2", "Lua 5.0 has no % operator");
    refused("#t", "Lua 5.0 has no # operator");
    refused("5 // 2", "Lua 5.0 has no // operator");
    refused("one != 2", "Lua has no != operator (use ~=)");

    refused("", "the expression is empty");
    refused("  -- nothing", "the expression is empty");
    refused("one +", "the expression is incomplete");
    refused("(one", "the expression is incomplete");
    refused("t[1", "the expression is incomplete");
    refused("one two", "unexpected `two'");
    refused("one, two", "unexpected `,'");
    refused("one)", "unexpected `)'");
    refused("0x10", "unexpected `x10'");
    refused("one == \xC3\xA9", "unexpected `\xC3\xA9'");
    refused("'a'.x", "unexpected `.'");
    refused("t.end", "expected a field name after `.'");
    refused("t.1", "unexpected `.1'");
    refused("'open", "unfinished string");
    refused("'open\n'", "unfinished string");
    refused("'open\\", "unfinished string");
    refused("'\\256'", "escape sequence too large in a string");
    refused("[[open", "unfinished long string or comment");
    refused("1e", "malformed number `1e'");
    refused("1..2", "malformed number near `1..' (put a space before ..)");

    const std::string deep = "the expression is nested too deeply";
    refused(std::string(100'000, '('), deep);
    std::string nots, chain = "t", sum = "1", joined = "1";
    for (int i = 0; i < 50'000; ++i) {
        nots += "not ";
        chain += ".t";
        sum += "+1";
        joined += " .. 1";
    }
    refused(nots + "t", deep);
    refused(chain, deep);
    refused(sum, deep);
    refused(joined, deep);
    CHECK(evaluated({}, std::string(150, '(') + "7" + std::string(150, ')')) == "7");
}

void test_metamethods() {
    alamo::test::section("metamethods");
    LuaVm vm{LuaHost{}};
    define(vm, kGlobals);
    const Names names{vm.state()};
    const std::pair<const char*, const char*> kCalls[] = {
        {"lazy.x", "__index"},  {"behind.x", "__index"}, {"p == q", "__eq"}, {"p ~= q", "__eq"},     {"p < q", "__lt"},
        {"p >= q", "__lt"},     {"le <= le", "__le"},    {"p + 1", "__add"}, {"1 + p", "__add"},     {"-p", "__unm"},
        {"p .. 'x'", "__concat"}, {"1 .. p", "__concat"},
    };
    for (const auto& [text, event] : kCalls)
        expect(text, evaluated(names, text),
               "error: `" + std::string(text) + "' would call the metamethod " + event + "; the debugger only reads values");
    expect("engine userdata", evaluated(names, "Find_Player.x"),
           "error: cannot read `Find_Player.x': it is an engine call; the debugger only reads values");
    double calls = -1;
    CHECK(vm.get_number("calls", calls) && calls == 0);

    define(vm, "setmetatable(_G, { __index = { fallback = 7 } })");
    expect("fallback", evaluated(names, "fallback"), "7");
    expect("nowhere", evaluated(names, "nowhere"), "nil");
    define(vm, "setmetatable(_G, { __index = function() error('called') end })");
    expect("one", evaluated(names, "one"), "1");
    expect("nowhere", evaluated(names, "nowhere"),
           "error: `nowhere' would call the metamethod __index; the debugger only reads values");
}

std::vector<std::string> g_seen;

// look("expression"): evaluates it in the frame of the script that calls this.
int look(lua_State* L) {
    lua_Debug ar;
    if (lua_getstack(L, 1, &ar)) g_seen.push_back(evaluated({L, ar.i_ci}, lua_tostring(L, 1)));
    return 0;
}

void test_names() {
    alamo::test::section("names of a frame");
    LuaVm vm{LuaHost{}};
    lua_register(vm.state(), "look", look);
    define(vm, R"(
x, only_global = "global", "g"
local up = { v = "upvalue" }
local function inner(x)
    look("x")
    do
        local x = "block"
        look("x")
        local x = x .. " again"
        look("x")
    end
    look("x")
    look("up.v")
    look("only_global")
    look("later")
    local later = up
    look("later == up")
    for i = 4, 4 do look("i * 2") end
end
inner("argument")
look("x")
coroutine.wrap(function() local x = "coroutine"; look("x") end)()
local other = function() look("x"); look("only_global") end
setfenv(other, { x = "own globals", look = look })
other()
)");
    const std::vector<std::string> wanted = {
        "'argument'", "'block'", "'block again'", "'argument'",  "'upvalue'",     "'g'", "nil",
        "true",       "8",       "'global'",      "'coroutine'", "'own globals'", "nil"};
    CHECK(g_seen == wanted);
    if (g_seen != wanted)
        for (const std::string& s : g_seen) std::printf("  %s\n", s.c_str());
}

void test_untouched() {
    alamo::test::section("the VM is untouched");
    LuaVm vm{LuaHost{}};
    define(vm, kGlobals);
    const auto saved = [&] {
        alamo::ByteWriter w;
        vm.write(w);
        CHECK(vm.save_error().empty());
        return w.bytes();
    };
    const std::vector<uint8_t> bytes = saved();
    const LuaVm::HeapInfo heap = vm.heap_info();
    const int top = lua_gettop(vm.state());
    const Names names{vm.state()};
    // p.missing: Lua itself would note in the metatable of p, which is saved, that it has no __index.
    for (const char* text : kValues) evaluated(names, text);
    for (const auto& [text, message] : kErrors) evaluated(names, text);
    for (const char* text : {"p == q", "p < q", "le <= le", "lazy.x", "plain_meta == other", "'new ' .. 'string'", "Find_Player.x"})
        evaluated(names, text);
    const LuaVm::HeapInfo after = vm.heap_info();
    CHECK(after.serial == heap.serial && after.bytes == heap.bytes);
    CHECK(after.threshold == heap.threshold && after.strings == heap.strings);
    CHECK(lua_gettop(vm.state()) == top);
    CHECK(saved() == bytes);
}

}  // namespace

ALAMO_TEST_MAIN("alamo_lua_debug_expr_tests") {
    test_values();
    test_refused();
    test_metamethods();
    test_names();
    test_untouched();
    return alamo::test::report("alamo_lua_debug_expr_tests");
}
