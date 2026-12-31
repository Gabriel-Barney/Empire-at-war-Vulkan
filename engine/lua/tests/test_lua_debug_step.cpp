// Stepping, breakpoint conditions, stops on script errors and watches of the Lua debugger, through its socket.
//   * a step ends where an editor's user expects it across calls, tail calls, engine calls, coroutines and ticks;
//   * an error stops where it is raised, with its stack;
//   * a watch shows values and changes nothing: what assigns or calls is refused.
#include <chrono>
#include <cstdlib>
#include <string>
#include <thread>

#include "alamo/lua/lua_vm.hpp"
#include "alamo/lua/script_remaining.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"
#include "dap_client.hpp"

using alamo::lua::LuaHost;
using alamo::lua::LuaVm;
using alamo::test::DapClient;
using alamo::test::debugged;
using alamo::test::expect;
using alamo::test::Json;
using alamo::test::listen;
using alamo::test::object;

namespace {

constexpr const char* kPlan = "Data\\Scripts\\AI\\Plan.lua";

double number(LuaVm& vm, const char* name) {
    double v = -1;
    vm.get_number(name, v);
    return v;
}

struct OtherScript final : alamo::lua::ScriptWrapperHost {
    LuaVm vm{LuaHost{}};
    LuaVm* script_vm(int32_t) override { return &vm; }
};

void test_steps() {
    alamo::test::section("steps");
    const auto server = listen();
    OtherScript other;
    LuaVm vm{LuaHost{}};
    attach_script_wrapper_host(vm, &other);
    set_script_wrapper_global(vm, "Other", 1);
    debugged(
        *server,
        [](DapClient& c) {
            c.start(kPlan, {15});
            c.event("stopped");
            expect(c.step("stepIn"), "outer:6");
            expect(c.step("next"), "outer:7");         // over a call
            expect(c.step("stepIn"), "outer:8");       // an engine function has no lines to step into
            expect(c.step("stepIn"), "inner:2");       // a tail call
            expect(c.step("next"), "inner:3");
            expect(c.step("stepOut"), "main chunk:16");
            expect(c.step("next"), "main chunk:17");
            expect(c.step("stepIn"), "work:11");  // into a coroutine
            expect(c.step("next"), "work:12");
            expect(c.step("next"), "main chunk:18");  // it yielded
            expect(c.step("stepIn"), "work:13");
            expect(c.step("stepOut"), "main chunk:19");  // it ended
            expect(c.step("stepIn"), "inner:2");         // a script function an engine function calls
            expect(c.step("stepOut"), "main chunk:20");
            expect(c.step("stepIn"), "inner:2");  // both calls of one line
            expect(c.step("next"), "inner:3");
            expect(c.step("next"), "main chunk:21");
            expect(c.step("next"), "main chunk:22");  // an engine binding that runs another script
            expect(c.step("stepIn"), "add:2");
            expect(c.step("stepOut"), "main chunk:23");
            c.ask("next", object({{"threadId", Json::number(1)}}));  // off the end of the script
        },
        [&] {
            CHECK(other.vm.run("function add(n)\n    total = (total or 0) + n\nend\n", "Data\\Scripts\\Other.lua"));
            CHECK(vm.run(R"(function inner(n)
    local twice = n * 2
    return twice
end
function outer(n)
    local a = inner(n)
    GetCurrentTime()
    return inner(a)
end
function work()
    local i = 1
    coroutine.yield(i)
    i = i + 1
end
result = outer(1)
co = coroutine.create(work)
coroutine.resume(co)
coroutine.resume(co)
table.foreach({ 1 }, inner)
both = inner(1) + inner(2)
Other.Call_Function("add", 1)
Other.Call_Function("add", 2)
done = 1
)",
                         kPlan));
            CHECK(vm.run("done = done + 1\n", kPlan));  // not part of the last step
        });
    CHECK(number(vm, "result") == 4 && number(vm, "both") == 6 && number(other.vm, "total") == 3 && number(vm, "done") == 2);
}

// A script thread that yields to the engine goes on at a later tick, and so does the step.
void test_steps_across_ticks() {
    alamo::test::section("steps across ticks");
    const auto server = listen();
    LuaVm vm{LuaHost{}};
    debugged(
        *server,
        [](DapClient& c) {
            c.start(kPlan, {6});
            c.event("stopped");
            c.set_breakpoints(kPlan, {});
            expect(c.step("next"), "think:7");
            expect(c.step("next"), "think:5");
            expect(c.step("next"), "think:6");
            expect(c.step("stepIn"), "pause:2");
            expect(c.step("stepOut"), "think:7");
            c.resume();
        },
        [&] {
            CHECK(vm.run(R"(function pause()
    coroutine.yield()
end
function think()
    for i = 1, 3 do
        pause()
        ticks = i
    end
end
function other()
    while true do coroutine.yield() end
end
)",
                         kPlan));
            CHECK(vm.create_thread("think") >= 0 && vm.create_thread("other") >= 0);
            for (int i = 0; i < 5; ++i) vm.service_threads();
        });
    CHECK(number(vm, "ticks") == 3 && vm.errors().empty());
}

void test_conditions() {
    alamo::test::section("conditions");
    const auto server = listen();
    LuaVm vm{LuaHost{}};
    const auto set = [](DapClient& c, const char* condition) {
        Json list = Json::array();
        list.push(object({{"line", Json::number(4)}, {"condition", Json::string(condition)}}));
        const Json body = c.ask("setBreakpoints", object({{"source", object({{"path", Json::string(kPlan)}})}, {"breakpoints", list}}));
        return body.find("breakpoints")->items()[0];
    };
    debugged(
        *server,
        [&](DapClient& c) {
            c.ask("initialize");
            c.event("initialized");
            for (const char* refused : {"i = 3", "Done()", "i =="}) {
                const Json b = set(c, refused);
                CHECK(!b.find("verified")->as_bool() && !b.find("message")->as_string().empty());
            }
            set(c, "i == 3 and names[i] == 'c'");
            c.ask("configurationDone");
            c.started->count_down();
            CHECK(!c.event("stopped").find("description"));
            expect(c.value(1, "Locals", "i"), "3");
            set(c, "names[i].x == 1");  // fails when i is 4: the script stops and says why
            c.resume();
            CHECK(c.event("stopped").find("description")->as_string().find("attempt to index") != std::string::npos);
            set(c, "false");
            c.resume();
        },
        [&] {
            CHECK(vm.run(R"(names = { "a", "b", "c", nil, "e" }
sum = 0
for i = 1, 5 do
    sum = sum + i
end
)",
                         kPlan));
        });
    CHECK(number(vm, "sum") == 15);
}

void test_errors() {
    alamo::test::section("errors");
    static constexpr const char* kScript = R"(function fail(t)
    local n = t.x + 1
end
ok = pcall(fail, {})
co = coroutine.create(fail)
coroutine.resume(co, {})
GameRandom("no")
pcall(coroutine.wrap(fail), {})
coroutine.wrap(fail)({})
)";
    const auto server = listen();
    for (const bool all : {false, true}) {
        LuaVm vm{LuaHost{}};
        debugged(
            *server,
            [all](DapClient& c) {
                Json filters = Json::array();
                filters.push(Json::string("uncaught"));
                if (all) filters.push(Json::string("all"));
                c.ask("setExceptionBreakpoints", object({{"filters", filters}}));
                c.start(kPlan, {});
                const auto stopped = [&](const char* text, const char* stack) {
                    const Json stop = c.event("stopped");
                    CHECK(stop.find("reason")->as_string() == "exception");
                    CHECK(stop.find("text")->as_string().find(text) != std::string::npos);
                    expect(c.stack_text(), stack);
                };
                if (all) {
                    stopped("Plan.lua:2: attempt to perform arithmetic", "fail:2 pcall:0 main chunk:4");
                    c.resume();
                }
                stopped("Plan.lua:2: attempt to perform arithmetic", "fail:2 resume:0 main chunk:6");
                expect(c.evaluate("t.x"), "nil");
                expect(c.step("next"), "main chunk:7");
                c.resume();
                stopped("GameRandom -- ", "GameRandom:0 main chunk:7");
                c.resume();
                if (all) {
                    stopped("Plan.lua:2: attempt to perform arithmetic", "fail:2 (anonymous):0 pcall:0 main chunk:8");
                    c.resume();
                }
                stopped("Plan.lua:2: attempt to perform arithmetic", "fail:2 (anonymous):0 main chunk:9");  // once
                c.resume();
                stopped("cannot resume dead coroutine", "ended:0 main chunk:3");
                c.resume();
            },
            [&] {
                CHECK(!vm.run(kScript, kPlan));
                CHECK(!vm.run("ended = coroutine.wrap(function() end)\nended()\nended()\n", kPlan));
                LuaVm ahead{LuaHost{}};  // built ahead: the refused engine call is no error of the script
                ahead.set_bindings_blocked(true);
                CHECK(!ahead.run("Find_Player('REBEL')\n", kPlan));
            });
    }
}

void test_watches() {
    alamo::test::section("watches");
    const auto server = listen();
    LuaVm vm{LuaHost{}};
    debugged(
        *server,
        [](DapClient& c) {
            c.start(kPlan, {5});
            c.event("stopped");
            expect(c.evaluate("n * 2 + ship.hp"), "46");
            expect(c.evaluate("ship.name .. '!'"), "\"X-wing!\"");
            expect(c.evaluate("ship.missing == nil"), "true");
            expect(c.evaluate("Find_Player == Find_Player and Find_Player ~= Find_Object_Type"), "true");
            for (const char* refused : {"n = 5", "check(1)", "ship.missing.x", "n +"})
                CHECK(c.evaluate(refused).starts_with("refused: ") && c.evaluate(refused).size() > 20);
            const Json table = c.ask("evaluate", object({{"expression", Json::string("ship")}, {"frameId", Json::number(1)}}));
            CHECK(c.variables(DapClient::reference(table)).items().size() == 2);
            // without a frame: the globals
            CHECK(c.ask("evaluate", object({{"expression", Json::string("n")}})).find("result")->as_string() == "nil");
            c.resume();
        },
        [&] {
            CHECK(vm.run(R"(ship = { hp = 40, name = "X-wing" }
function check(n)
    count = (count or 0) + 1
    local double = n * 2
    return double
end
check(3)
)",
                         kPlan));
        });
    CHECK(number(vm, "count") == 1);
}

}  // namespace

ALAMO_TEST_MAIN("alamo_lua_debug_step_tests") {
    std::thread([] {  // a script nobody continues would wait for ever
        std::this_thread::sleep_for(std::chrono::seconds(60));
        std::printf("FAIL: the debugger tests hang\n");
        std::fflush(stdout);
        std::_Exit(1);
    }).detach();
    test_steps();
    test_steps_across_ticks();
    test_conditions();
    test_errors();
    test_watches();
    return alamo::test::report("alamo_lua_debug_step_tests");
}
