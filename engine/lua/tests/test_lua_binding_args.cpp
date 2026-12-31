// #1710. Exercise the registered methods through Lua. A script error requests exit without unwinding Lua.
// Retail messages (including spelling and method names) are from docs/re/lua_api.json, arg_contract.
#include <cstdio>
#include <string>

#include "alamo/lua/ai_bridge.hpp"
#include "alamo/lua/lua_vm.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"

using namespace alamo::lua;
using ::alamo::test::g_fail;

namespace {

void rejects(LuaVm& vm, const std::string& call, const std::string& message) {
    const auto before = vm.messages().size();
    std::string error;
    const bool ran = vm.run(call, "binding_args", &error);
    const bool stopped = ran && vm.exit_requested() && vm.messages().size() == before + 1 &&
                         vm.messages().back() == "SCRIPT ERROR: " + message;
    if (!stopped) {
        const auto& got = vm.messages().size() > before ? vm.messages().back() : error;
        std::printf("%s expected SCRIPT ERROR: %s, got %s (exit %d)\n", call.c_str(), message.c_str(), got.c_str(), vm.exit_requested());
    }
    CHECK(stopped);
    reset_script_threads(vm);
}

void accepts(LuaVm& vm, const std::string& call) {
    std::string error;
    const bool ok = vm.run(call, "binding_args", &error) && !vm.exit_requested();
    if (!ok) {
        const auto& why = error.empty() && !vm.messages().empty() ? vm.messages().back() : error;
        std::printf("Rejected %s: %s\n", call.c_str(), why.c_str());
    }
    CHECK(ok);
}

void return_counts() {
    LuaVm vm(LuaHost{});
    set_budget_global(vm, 1);
    set_task_force_global(vm, "TF", 1, AiTaskForceKind::Generic);
    accepts(vm, "function no_results(...) assert(arg.n == 0) end");
    accepts(vm, "no_results(Script.Debug_Should_Issue_Event_Alert())");
    accepts(vm, "no_results(TF.Withdraw_Units())");
    accepts(vm, "no_results(Budget.Allocate_Resources(1))");
    accepts(vm, "no_results(Budget.Flush_All_Resources())");
    accepts(vm, "no_results(Budget.Flush_Unallocated_Resources())");
    accepts(vm, "assert(Budget.Get_Spendable_Resources() == 0)");
}

void budget_counts() {
    LuaVm vm(LuaHost{});
    set_budget_global(vm, 1);
    rejects(vm, "Budget.Flush_All_Resources(1)", "BudgetWrapper::Release_Resources -- Invalid number of parameters: 1 should be 0.");
    rejects(vm, "Budget.Flush_Unallocated_Resources(1)",
            "BudgetWrapper::Flush_Unallocated_Resources -- Invalid number of parameters: 1 should be 0.");
    accepts(vm, "Budget.Flush_All_Resources() Budget.Flush_Unallocated_Resources()");
    for (const std::string method : {"Allocate_Resources", "Wait_For_Spendable_Resources", "Wait_For_Unallocated_Resources"}) {
        const std::string message = "BudgetWrapper::" + method + " -- Invalid number of parameters: ";
        rejects(vm, "Budget." + method + "()", message + "0 should be 1.");
        rejects(vm, "Budget." + method + "(1, 2)", message + "2 should be 1.");
        accepts(vm, "Budget." + method + "(1)");
    }
    for (const std::string method : {"Give_Resources_To_Goal", "Take_Resources_From_Goal"}) {
        const std::string message = "BudgetWrapper::" + method + " -- Invalid number of parameters: ";
        rejects(vm, "Budget." + method + "(1)", message + "1 should be 2.");
        rejects(vm, "Budget." + method + "(1, 'Goal', 3)", message + "3 should be 2.");
        accepts(vm, "Budget." + method + "(1, 'Goal')");
    }
}

void free_store_counts() {
    LuaVm vm(LuaHost{});
    set_free_store_global(vm, 1, false);
    rejects(vm, "FreeStore.Is_Object_On_Free_Store()", "AIFreeStoreClass::Is_Object_On_Free_Store -- Only 0 parameters provided, needed 1");
    accepts(vm, "FreeStore.Is_Object_On_Free_Store(nil, 2)");
    set_free_store_global(vm, 1, true);
    rejects(vm, "FreeStore.Is_Unit_In_Transit()", "GalacticFreeStoreClass::Is_Unit_In_Transit -- Only 0 parameters provided, needed 1");
    rejects(vm, "FreeStore.Is_Unit_Safe()", "GalacticFreeStoreClass::Lua_Is_Unit_Safe -- Only 0 parameters provided, needed 1");
    rejects(vm, "FreeStore.Move_Object(nil)", "GalacticFreeStoreClass::Move_To -- Only 1 parameters provided, needed 2");
    set_ai_target_global(vm, "Target", 1);
    rejects(vm, "Target.Get_Distance(Target, 1)", "AITargetLocationWrapper::Get_Distance -- invalid number of parameters. Expceted 1, got 2.");
    accepts(vm, "Target.Get_Distance(Target)");
}

void task_force_counts() {
    LuaVm vm(LuaHost{});
    set_task_force_global(vm, "TF", 1, AiTaskForceKind::Generic);
    rejects(vm, "TF.Release_Forces()", "Release_Forces - Invalid number of parameters. Expected 1, got 0.");
    rejects(vm, "TF.Release_Forces(0.5, 1)", "Release_Forces - Invalid number of parameters. Expected 1, got 2.");
    rejects(vm, "TF.Release_Unit(nil, 1)", "TaskForceClass::Release_Unit -- invalid number of parameters. Expected 1, got 2.");
    rejects(vm, "TF.Set_Plan_Result(true, 2)", "Set_Plan_Result - invalid number of parameters; expected 1, got 2");
    rejects(vm, "TF.Test_Target_Contrast(true, 2)", "Test_Target_Contrast - invalid number of parameters; expected 1, got 2");
    accepts(vm, "TF.Release_Forces(0.5) TF.Set_Plan_Result(true) TF.Test_Target_Contrast(false)");
    accepts(vm, "TF.Set_As_Goal_System_Removable(true, 2)");
}

void tactical_counts() {
    LuaVm vm(LuaHost{});
    set_ai_target_global(vm, "Target", 1);
    for (const auto kind : {AiTaskForceKind::Land, AiTaskForceKind::Space}) {
        set_task_force_global(vm, "TF", 1, kind);
        const std::string cls = kind == AiTaskForceKind::Land ? "LandTaskForceClass" : "SpaceTaskForceClass";
        rejects(vm, "TF.Withdraw_Units()", cls + "::Withdraw_Units -- No retreat coordinator!  What's going on?");
        for (const std::string method : {"Build", "Reinforce"}) {
            const std::string message = cls + "::" + method + " -- invalid number of parameters. Expected 1 or 2, got ";
            rejects(vm, "TF." + method + "()", message + "0.");
            rejects(vm, "TF." + method + "(Target, 1, 2)", message + "3.");
        }
        rejects(vm, "TF.Explore_Area(Target, 1)", cls + "::Explore_Area -- invalid number of parameters. Expected 1, got 2.");
        rejects(vm, "TF.Get_Distance()", "Get_Distance -- Invalid number of parameters. Expected 1, got 0.");
        accepts(vm, "TF.Build('Unit') TF.Build('Unit', Target) TF.Reinforce(Target) TF.Reinforce(Target, 1)");
        accepts(vm, "TF.Explore_Area(Target) TF.Get_Distance(Target)");
    }
}

}  // namespace

ALAMO_TEST_MAIN("alamo_lua_binding_args_tests") {
    return_counts();
    budget_counts();
    free_store_counts();
    task_force_counts();
    tactical_counts();
    return ::alamo::test::report("alamo_lua_binding_args_tests");
}
