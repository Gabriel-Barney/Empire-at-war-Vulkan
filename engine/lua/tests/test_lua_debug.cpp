// The Lua debugger (alamo/lua/debug_server.hpp), driven through its socket by a scripted client.
//   * breakpoints are hit in a file chunk, in a script thread and in a coroutine the script made, show the right
//     values and let the script go on;
//   * a debugged run saves the same bytes as an undebugged one, garbage collections and coroutines included;
//   * a stop does not use up the runaway budget;
//   * only 127.0.0.1 is served, and a client that speaks something else is dropped.
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "alamo/core/bytes.hpp"
#include "alamo/lua/debug_server.hpp"
#include "alamo/lua/lua_vm.hpp"
#include "alamo/test/memory_files.hpp"
#include "alamo/test/support.hpp"
#include "dap_client.hpp"

using alamo::lua::DebugServer;
using alamo::lua::LuaHost;
using alamo::lua::LuaVm;
using alamo::lua::LuaVmOptions;
using alamo::test::DapClient;
using alamo::test::Json;
using alamo::test::object;

namespace {

constexpr const char* kPlan = "Data\\Scripts\\AI\\Plan.lua";
constexpr const char* kMyPlan = "C:/mods/My Mod/data/scripts/ai/plan.lua";  // the client's copy, another spelling

// Runs `client`, which begins with DapClient::start, beside `script`, which blocks at the stops.
void debugged(DebugServer& server, const std::function<void(DapClient&)>& client, const std::function<void()>& script) {
    auto c = std::make_unique<DapClient>(server.port());
    std::future<void> started = c->started.get_future();
    std::thread other([&] {
        client(*c);
        c.reset();  // the connection ends here, with the script perhaps still stopped
    });
    started.wait();
    script();
    other.join();
}

std::unique_ptr<DebugServer> listen() {
    std::string err;
    std::unique_ptr<DebugServer> server = DebugServer::listen(0, &err);
    CHECK(server != nullptr && err.empty());
    if (!server) std::exit(alamo::test::report("alamo_lua_debug_tests"));
    return server;
}

void expect(const std::string& actual, const std::string& wanted) {
    CHECK(actual == wanted);
    if (actual != wanted) std::printf("  '%s', not '%s'\n", actual.c_str(), wanted.c_str());
}

double number(LuaVm& vm, const char* name) {
    double v = -1;
    vm.get_number(name, v);
    return v;
}

void test_values() {
    alamo::test::section("values");
    const auto server = listen();
    LuaVm vm{LuaHost{}};
    debugged(
        *server,
        [](DapClient& c) {
            c.start(kMyPlan, {7});
            const Json stop = c.event("stopped");
            CHECK(stop.find("reason")->as_string() == "breakpoint");
            CHECK(stop.find("hitBreakpointIds")->items().size() == 1);
            expect(c.stack_text(), "attack:7 main chunk:11");
            CHECK(c.stack().items()[0].at("source.path")->as_string() == kMyPlan);

            expect(c.value(1, "Locals", "count"), "3");
            expect(c.value(1, "Locals", "name"), "\"X \\\"wing\\\"\"");
            expect(c.value(1, "Locals", "later"), "(absent)");  // declared on the stopped line
            expect(c.value(1, "Upvalues", "bonus"), "0.5");
            expect(c.value(1, "Globals", "score"), "43");
            expect(c.value(1, "Globals", "attack"), "function " + std::string(kPlan) + ":3");
            expect(c.value(1, "Globals", "Find_Player"), "Find_Player");  // an engine binding
            expect(c.value(2, "Locals", "bonus"), "0.5");

            const Json ship = c.variable(1, "Locals", "ship");
            CHECK(ship.find("value")->as_string() == "{4 fields}" && ship.find("type")->as_string() == "table");
            const Json fields = c.variables(DapClient::reference(ship));
            std::string listed;
            for (const Json& f : fields.items()) listed += f.find("name")->as_string() + "=" + f.find("value")->as_string() + ";";
            CHECK(listed == "[1]=true;[2]={1 field};hp=40;self={4 fields};");
            c.resume();
        },
        [&] {
            CHECK(vm.run(R"(score = 40
local bonus = 0.5
function attack(count, name)
    local ship = { true, { 7 }, hp = score }
    ship.self = ship
    score = score + count
    local later = score + bonus
    score = later
end
score = 40
attack(3, 'X "wing"')
)",
                         kPlan));
        });
    CHECK(number(vm, "score") == 43.5);
}

void test_coroutine() {
    alamo::test::section("coroutine");
    const auto server = listen();
    LuaVm vm{LuaHost{}};
    debugged(
        *server,
        [](DapClient& c) {
            c.start(kPlan, {4});
            for (const char* step : {"1", "2"}) {
                c.event("stopped");
                expect(c.stack_text(), "worker:4 resume:0 think:10");  // the coroutine, then the thread that resumed it
                expect(c.value(1, "Locals", "i"), step);
                expect(c.value(3, "Locals", "co"), "thread");
                c.resume();
            }
        },
        [&] {
            CHECK(vm.run(R"(total = 0
function worker()
    for i = 1, 2 do
        total = total + i
        coroutine.yield(i)
    end
end
function think()
    local co = coroutine.create(worker)
    while coroutine.resume(co) and total < 3 do coroutine.yield() end
end
)",
                         kPlan));
            CHECK(vm.create_thread("think") >= 0);
            for (int i = 0; i < 3; ++i) vm.service_threads();
        });
    CHECK(number(vm, "total") == 3 && vm.errors().empty());
}

// A script that makes garbage, grows stacks, nests coroutines and leaves one suspended. Returns the saved VM.
std::vector<uint8_t> play(const std::function<void(LuaVm&)>& before = {}) {
    LuaVm vm{LuaHost{}};
    CHECK(vm.run(R"(log = {}
function deep(n)
    if n == 0 then return 0 end
    return 1 + deep(n - 1)
end
function gather()
    for i = 1, 40 do
        local junk = {}
        for k = 1, 50 do junk[k] = "item " .. i .. ":" .. k end
        table.insert(log, junk[i])
        coroutine.yield(deep(i))
    end
end
function think()
    local co = coroutine.wrap(gather)
    while true do
        table.insert(log, co())
        coroutine.yield()
    end
end
)",
                 kPlan));
    CHECK(vm.create_thread("think") >= 0);
    if (before) before(vm);
    for (int i = 0; i < 30; ++i) vm.service_threads();
    CHECK(vm.errors().empty());
    alamo::ByteWriter out;
    vm.write(out);
    CHECK(vm.save_error().empty());
    return out.bytes();
}

void test_same_run() {
    alamo::test::section("same run");
    const std::vector<uint8_t> undebugged = play();
    CHECK(play() == undebugged);
    const auto server = listen();
    std::vector<uint8_t> stopped;
    debugged(
        *server,
        [](DapClient& c) {
            c.start(kPlan, {4, 10, 18});
            // 30 services: line 10 and line 18 once each, line 4 once per level of deep(1) .. deep(30)
            for (int i = 0; i < 30 + 30 + 30 * 31 / 2; ++i) {
                c.event("stopped");
                (void)c.stack_text();
                if (i % 20 == 0) (void)c.variable(1, "Globals", "log");
                c.resume();
            }
        },
        [&] { stopped = play(); });
    CHECK(stopped == undebugged);
}

void test_budget() {
    alamo::test::section("budget");
    LuaVmOptions options;
    options.script_budget = 5000;
    const auto spins = [&](DebugServer* server) {
        LuaVm vm(LuaHost{}, options);
        const auto script = [&] {
            CHECK(!vm.run("spins = 0\nwhile true do\n    spins = spins + 1\nend\n", kPlan));
            CHECK(vm.runaway_count() == 1);
        };
        if (!server) script();
        else
            debugged(
                *server,
                [](DapClient& c) {
                    c.start(kPlan, {3});
                    for (int i = 0; i < 20; ++i) {
                        c.event("stopped");
                        if (i < 19) c.resume();
                    }
                    c.set_breakpoints(kPlan, {});  // the rest runs free, still attached
                    c.resume();
                },
                script);
        return number(vm, "spins");
    };
    const double free = spins(nullptr);
    const auto server = listen();
    CHECK(free > 20 && spins(server.get()) == free);
}

void test_breakpoint_lines() {
    alamo::test::section("breakpoint lines");
    const std::string path = alamo::test::artifact_dir() + "/Snap.lua";
    alamo::test::write_file(path, "-- a comment\n\nvalue = 1\nif value then\n    value = 2\nend\n\n-- the end\n");
    const auto server = listen();
    DapClient c(server->port());
    c.ask("initialize");
    const Json set = c.set_breakpoints(path, {1, 3, 7, 40});
    const std::vector<Json>& b = set.find("breakpoints")->items();
    CHECK(b.size() == 4);
    CHECK(b[0].find("verified")->as_bool() && b[0].find("line")->as_number() == 3);
    CHECK(b[1].find("verified")->as_bool() && b[1].find("line")->as_number() == 3);
    CHECK(!b[3].find("verified")->as_bool() && b[3].find("message")->as_string() == "no code on or after this line");
    alamo::test::write_file(path, "value = = 1\n");
    const Json broken = c.set_breakpoints(path, {1});
    CHECK(!broken.find("breakpoints")->items()[0].find("verified")->as_bool());
}

void test_sources() {
    alamo::test::section("sources");
    alamo::test::MemoryFiles files;
    const std::string script = "function go()\n    done = 1\nend\n";
    files.add("Data\\Scripts\\Library\\Lib.lua", script);
    LuaHost host;
    host.files = &files;
    LuaVm vm(host);
    const auto server = listen();
    debugged(
        *server,
        [&](DapClient& c) {
            c.start("lib.lua", {2});  // no Data\Scripts folder: the file name decides
            c.event("stopped");
            CHECK(c.stack().items()[0].at("source.path")->as_string() == "lib.lua");
            c.resume();
        },
        [&] { CHECK(vm.require("Lib") && vm.call("go")); });
    std::atomic<bool> seen = false;
    debugged(
        *server,
        [&](DapClient& c) {
            c.start(kPlan, {});
            c.ask("pause", object({{"threadId", Json::number(1)}}));
            CHECK(c.event("stopped").find("reason")->as_string() == "pause");
            const Json source = *c.stack().items()[0].find("source");
            CHECK(source.find("name")->as_string() == "Lib.lua" && source.find("sourceReference")->as_number() == 1);
            const Json content = c.ask("source", object({{"sourceReference", *source.find("sourceReference")}}));
            CHECK(content.find("content")->as_string() == script);
            const Json set = c.set_breakpoints(source.find("path")->as_string(), {1}, 1);
            CHECK(set.find("breakpoints")->items()[0].find("verified")->as_bool());
            c.set_breakpoints(source.find("path")->as_string(), {}, 1);
            c.resume();
            seen = true;
        },
        [&] {
            while (!seen) CHECK(vm.call("go"));  // the pause stops at the next line that runs
        });
    // The client sends the breakpoints of such a script again in its next session, with the old reference.
    debugged(
        *server,
        [](DapClient& c) {
            c.start("Data\\Scripts\\Library\\Lib.lua", {2}, 7);
            CHECK(c.event("stopped").find("reason")->as_string() == "breakpoint");
            c.resume();
        },
        [&] { CHECK(vm.call("go")); });
}

void test_leaving() {
    alamo::test::section("leaving");
    auto server = listen();
    LuaVm vm{LuaHost{}};
    const char* const script = "steps = 0\nfor i = 1, 5 do\n    steps = steps + 1\nend\n";
    // A client that goes away without a word, and one that says so, both let the stopped script finish.
    for (const bool polite : {false, true}) {
        debugged(
            *server,
            [&](DapClient& c) {
                c.start(kPlan, {3});
                c.event("stopped");
                CHECK(!c.send("evaluate").find("success")->as_bool());
                CHECK(!c.send("launch").find("success")->as_bool());
                if (polite) c.ask("disconnect");
            },
            [&] { CHECK(vm.run(script, kPlan)); });
        CHECK(number(vm, "steps") == 5);
    }
    // Something that is not a debugger.
    DapClient browser(server->port());
    browser.send_text("GET / HTTP/1.1\r\nHost: localhost\r\n\r\n");
    CHECK(browser.dropped());
    // Another address of this machine.
    CHECK(!DapClient(server->port(), INADDR_LOOPBACK + 1).connected());
    // A taken port.
    std::string err;
    CHECK(DebugServer::listen(server->port(), &err) == nullptr && err.find("cannot listen") != std::string::npos);
    CHECK(DebugServer::open("70000", false) == nullptr && DebugServer::open("x", false) == nullptr);
    // The run ends with a client still connected.
    DapClient last(server->port());
    last.start(kPlan, {});
    server.reset();
    last.event("terminated");
    CHECK(last.dropped());
}

// Two script threads (the AI lane beside the simulation): their stops are shown one after the other.
void test_two_threads() {
    alamo::test::section("two threads");
    const auto server = listen();
    const auto script = [](const char* name) {
        LuaVmOptions options;
        options.script_name = name;
        LuaVm vm(LuaHost{}, options);
        CHECK(vm.run("n = 0\nfor i = 1, 10 do\n    n = n + i\nend\n", kPlan));
        CHECK(number(vm, "n") == 55);
    };
    debugged(
        *server,
        [](DapClient& c) {
            c.start(kPlan, {3});
            int first = 0;
            for (int i = 0; i < 20; ++i) {
                c.event("stopped");
                const std::string thread = c.ask("threads").find("threads")->items()[0].find("name")->as_string();
                CHECK(thread == "Lua: first" || thread == "Lua: second");
                first += thread == "Lua: first";
                c.resume();
            }
            CHECK(first == 10);
        },
        [&] {
            std::thread lane([&] { script("second"); });
            script("first");
            lane.join();
        });
}

}  // namespace

int main() {
    std::thread([] {  // a script nobody continues would wait for ever
        std::this_thread::sleep_for(std::chrono::seconds(60));
        std::printf("FAIL: the debugger tests hang\n");
        std::fflush(stdout);
        std::_Exit(1);
    }).detach();
    test_values();
    test_coroutine();
    test_same_run();
    test_budget();
    test_breakpoint_lines();
    test_sources();
    test_leaving();
    test_two_threads();
    return alamo::test::report("alamo_lua_debug_tests");
}
