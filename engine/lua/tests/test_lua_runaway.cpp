// the runaway-script guard (LuaVmOptions::script_budget, docs/MODS.md "Fault containment and the no-abort rule" P6).
//   * a script thread that never yields is stopped after the budget, reported as script_runaway, counted, and the
//     other threads and the VM go on; the same budget stops the same thread at the same instruction (pure count);
//   * a well-behaved thread that yields every resume runs far more instructions in total than one budget: the budget
//     is per resume, not per thread;
//   * a chunk whose main part never ends (run), a global call (call) and a host call through protected_call stop the
//     same way; budget 0 is no limit;
//   * no hook is left on the state afterwards: the VM still saves (vm_persist refuses a state with a debug hook);
//   * a host callback called through protected_call from inside a running script counts against that run's budget, so
//     an endless loop calling a well-behaved guarded callback stops; a Lua pcall around the spent budget does not keep
//     the loop going either;
//   * #1666: with a run coverage Recording in scope the same hook also counts lines: a runaway stops at the same count,
//     no hook is left, the executed lines and the binding calls are recorded, and a chunk from the compiled-chunk cache
//     keeps its line numbers.
#include <cstdint>
#include <cstdio>
#include <memory>
#include <set>
#include <string>

#include "alamo/core/bytes.hpp"
#include "alamo/core/run_coverage.hpp"
#include "alamo/lua/lua_vm.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"

#include <lua.h>

using alamo::lua::LuaHost;
using alamo::lua::LuaVm;
using alamo::lua::LuaVmOptions;
using ::alamo::test::g_fail;

namespace {

bool contains(const std::string& s, const char* needle) { return s.find(needle) != std::string::npos; }

std::unique_ptr<LuaVm> make_vm(int budget) {
    LuaVmOptions opt;
    opt.script_budget = budget;
    return std::make_unique<LuaVm>(LuaHost{}, opt);
}

double number(LuaVm& vm, const char* name) {
    double v = -1;
    vm.get_number(name, v);
    return v;
}

void test_threads() {
    auto vm = make_vm(100'000);
    CHECK(vm->run(R"(
        spins = 0
        steps = 0
        function Forever()
            while true do spins = spins + 1 end
        end
        function Polite()
            while true do
                for i = 1, 20000 do steps = steps + 1 end
                coroutine.yield()
            end
        end
    )", "runaway_threads"));
    const int32_t bad = vm->create_thread("Forever");
    const int32_t good = vm->create_thread("Polite");
    CHECK(bad >= 0 && good >= 0);
    for (int i = 0; i < 20; ++i) vm->service_threads();
    CHECK(!vm->thread_active(bad));
    CHECK(vm->thread_active(good));
    CHECK(vm->runaway_count() == 1);
    CHECK(vm->errors().size() == 1 && contains(vm->errors()[0], "script_runaway"));
    // 20 resumes of 20000 loop steps: several budgets' worth in total, never one budget in a single resume.
    CHECK(number(*vm, "steps") == 20 * 20000.0);
    const double spins = number(*vm, "spins");
    CHECK(spins > 0 && spins < 100'000);

    // Deterministic: a second VM stops the runaway at the same count.
    auto again = make_vm(100'000);
    CHECK(again->run("spins = 0 function Forever() while true do spins = spins + 1 end end", "runaway_again"));
    again->create_thread("Forever");
    again->service_threads();
    CHECK(number(*again, "spins") == spins);

    // No hook left behind: the state saves.
    alamo::ByteWriter w;
    vm->write(w);
    CHECK(vm->save_error().empty());
    if (!vm->save_error().empty()) std::printf("  save_error: %s\n", vm->save_error().c_str());
}

void test_host_calls() {
    auto vm = make_vm(100'000);
    std::string err;
    CHECK(!vm->run("local n = 0 while true do n = n + 1 end", "runaway_chunk", &err));
    CHECK(contains(err, "script_runaway"));
    CHECK(vm->run("function Spin() while true do end end function Fine() fine = 1 end", "runaway_defs"));
    err.clear();
    CHECK(!vm->call("Spin", &err) && contains(err, "script_runaway"));
    CHECK(vm->call("Fine") && number(*vm, "fine") == 1);
    lua_State* L = vm->state();
    lua_pushstring(L, "Spin");
    lua_rawget(L, LUA_GLOBALSINDEX);
    CHECK(vm->protected_call(L, 0, 0) != 0);
    CHECK(lua_isstring(L, -1) && contains(lua_tostring(L, -1), "script_runaway"));
    lua_pop(L, 1);
    CHECK(vm->runaway_count() == 3);

    // Budget 0: no limit (a long but finite loop runs to the end).
    auto open = make_vm(0);
    CHECK(open->run("n = 0 for i = 1, 300000 do n = n + 1 end", "no_budget"));
    CHECK(number(*open, "n") == 300000 && open->runaway_count() == 0);
}

LuaVm* g_nested_vm = nullptr;
int g_nested_calls = 0;
int g_nested_failures = 0;

// A host binding that calls back into Lua (Fine) under the guard and swallows an error, as the AI / story hooks do.
int guarded_callback(lua_State* L) {
    lua_pushstring(L, "Fine");
    lua_rawget(L, LUA_GLOBALSINDEX);
    ++g_nested_calls;
    if (g_nested_vm->protected_call(L, 0, 0) != 0) {
        ++g_nested_failures;
        lua_pop(L, 1);
    }
    return 0;
}

void test_nested() {
    auto vm = make_vm(100'000);
    g_nested_vm = vm.get();
    lua_State* L = vm->state();
    lua_register(L, "Guarded_Callback", guarded_callback);
    CHECK(vm->run("fine = 0 function Fine() for i = 1, 10 do fine = fine + 1 end end function Spin() while true do end end",
                  "nested_defs"));
    // One callback from a short chunk: it runs and the chunk ends normally.
    CHECK(vm->run("Guarded_Callback()", "nested_once") && number(*vm, "fine") == 10);
    // An endless loop calling the guarded callback: the nested calls share the outer budget, so the loop is stopped.
    std::string err;
    CHECK(!vm->run("while true do Guarded_Callback() end", "nested_loop", &err) && contains(err, "script_runaway"));
    CHECK(g_nested_calls > 1 && g_nested_calls < 100'000);
    // An endless loop around a Lua pcall of a runaway function: the spent budget raises again outside the pcall.
    err.clear();
    CHECK(!vm->run("while true do pcall(Spin) end", "pcall_loop", &err) && contains(err, "script_runaway"));
    // No hook left behind, and the VM still runs scripts afterwards (and saves once the test's C function is gone).
    CHECK(lua_gethook(L) == nullptr && vm->run("after = 1", "after_runaway") && number(*vm, "after") == 1);
    lua_pushstring(L, "Guarded_Callback");
    lua_pushnil(L);
    lua_rawset(L, LUA_GLOBALSINDEX);
    alamo::ByteWriter w;
    vm->write(w);
    CHECK(vm->save_error().empty());
    g_nested_vm = nullptr;
}

namespace cov = alamo::coverage;

void test_coverage() {
    // The budget counts the same instructions with the line events on: the runaway stops at the same place.
    double plain_spins = 0;
    {
        auto vm = make_vm(100'000);
        CHECK(vm->run("spins = 0 function Forever() while true do spins = spins + 1 end end", "cov_plain"));
        vm->create_thread("Forever");
        vm->service_threads();
        plain_spins = number(*vm, "spins");
    }
    cov::Tables t;
    {
        cov::Recording rec;
        auto vm = make_vm(100'000);
        CHECK(vm->run("spins = 0\nfunction Forever()\n  while true do\n    spins = spins + 1\n  end\nend\n", "cov_runaway"));
        const int32_t bad = vm->create_thread("Forever");
        vm->service_threads();
        CHECK(!vm->thread_active(bad) && vm->runaway_count() == 1 && number(*vm, "spins") == plain_spins);
        std::string err;
        CHECK(!vm->run("local n = 0\nwhile true do\n  n = n + 1\nend\n", "cov_chunk_loop", &err) && contains(err, "script_runaway"));
        CHECK(vm->run("a = GetCurrentTime()\nb = 2\n\nc = 3\n", "cov_lines"));
        CHECK(vm->run("local co = coroutine.create(function()\n"
                      "  coroutine.yield()\n  return 42\nend)\n"
                      "assert(coroutine.resume(co))\nassert(coroutine.resume(co))\n", "cov_resume"));
        lua_State* L = vm->state();
        CHECK(lua_gethook(L) == nullptr);
        alamo::ByteWriter w;
        vm->write(w);
        CHECK(vm->save_error().empty());
        t = rec.snapshot();
    }
    CHECK(cov::recorder() == nullptr);
    CHECK((t.lines["cov_runaway"] == std::set<uint32_t>{1, 2, 3, 4, 6}));
    CHECK((t.lines["cov_chunk_loop"] == std::set<uint32_t>{1, 2, 3}));
    CHECK((t.lines["cov_lines"] == std::set<uint32_t>{1, 2, 4}));
    CHECK(t.lines["cov_resume"].contains(2) && t.lines["cov_resume"].contains(3));
    // The coroutine and main chunk report the same budget diagnostic without a source location.
    CHECK(t.issues.count(alamo::IssueKind::ScriptRunaway) == 1);
    CHECK(!t.issues.empty() && t.issues.issues().front().count == 2);
    const auto& calls = t.counts[static_cast<size_t>(cov::Table::Bindings)];
    const auto now = calls.find({"GetCurrentTime", "", ""});
    CHECK(now != calls.end() && now->second == 1);

    // The compiled-chunk cache: a cache hit has the miss's line numbers.
    const bool was = LuaVm::set_chunk_cache_enabled(true);
    std::set<uint32_t> lines[2];
    for (std::set<uint32_t>& l : lines) {
        cov::Recording rec;
        auto vm = make_vm(100'000);
        CHECK(vm->run("x = 1\nfunction G()\n  return 2\nend\ny = G()\n", "cov_cached"));
        l = rec.snapshot().lines["cov_cached"];
    }
    LuaVm::set_chunk_cache_enabled(was);
    CHECK((lines[0] == std::set<uint32_t>{1, 2, 3, 4, 5}) && lines[1] == lines[0]);
}

}  // namespace

ALAMO_TEST_MAIN("alamo_lua_runaway_tests") {
    test_threads();
    test_host_calls();
    test_nested();
    test_coverage();  // #1666
    std::printf(g_fail ? "alamo_lua_runaway_tests: %d FAILED\n" : "alamo_lua_runaway_tests: OK\n", g_fail);
    return g_fail ? 1 : 0;
}
