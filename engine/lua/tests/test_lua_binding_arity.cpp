// Port against retail argument counts (docs/MODS.md "Binding effect ledger"). Every implemented binding with a retail
// count (BindingInfo::retail_known: docs/re/lua_api.json's arg_count, or the count messages of its arg_contract) accepts
// the same range in the port (BindingInfo::args, found from the code by engine/lua/tools/gen_bindings.py), or is in
// kAllowed. The list may only shrink: an entry whose ranges agree, or that names no such binding, fails the test, and so
// does a list longer than kAllowedMax (lower it with the list, never raise it). A retail message that is stale is
// corrected by an arg_count in lua_api.json (the count test read in the decompile), not by an entry here.
#include <algorithm>
#include <cstdio>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/lua/bindings.hpp"
#include "alamo/test/support.hpp"

using namespace alamo::lua;
using ::alamo::test::g_fail;

namespace {

// #1710: the port checks no count, or a looser one, where retail's count test rejects the call.
constexpr std::string_view kAllowed[] = {
    "AIFreeStoreClass.Is_Object_On_Free_Store",
    "AITargetLocationWrapper.Get_Distance",
    "BudgetWrapper.Allocate_Resources",
    "BudgetWrapper.Flush_All_Resources",
    "BudgetWrapper.Flush_Unallocated_Resources",
    "BudgetWrapper.Give_Resources_To_Goal",
    "BudgetWrapper.Take_Resources_From_Goal",
    "BudgetWrapper.Wait_For_Spendable_Resources",
    "BudgetWrapper.Wait_For_Unallocated_Resources",
    "GalacticFreeStoreClass.Is_Unit_In_Transit",
    "GalacticFreeStoreClass.Is_Unit_Safe",
    "GalacticFreeStoreClass.Move_Object",
    "GameObjectWrapper.Disable_Capture",
    "GameObjectWrapper.Make_Invulnerable",
    "GameObjectWrapper.Prevent_All_Fire",
    "GameObjectWrapper.Prevent_Opportunity_Fire",
    "GameObjectWrapper.Set_Cannot_Be_Killed",
    "GameObjectWrapper.Set_Check_Contested_Space",
    "GameObjectWrapper.Set_In_Limbo",
    "GameObjectWrapper.Suspend_Locomotor",
    "LandTaskForceClass.Build",
    "LandTaskForceClass.Explore_Area",
    "LandTaskForceClass.Get_Distance",
    "LandTaskForceClass.Reinforce",
    "LuaCreateThread.Is_Thread_Active",
    "SpaceTaskForceClass.Build",
    "SpaceTaskForceClass.Explore_Area",
    "SpaceTaskForceClass.Get_Distance",
    "SpaceTaskForceClass.Reinforce",
    "TaskForceClass.Release_Forces",
    "TaskForceClass.Release_Unit",
    "TaskForceClass.Set_Plan_Result",
    "TaskForceClass.Test_Target_Contrast",
};
constexpr size_t kAllowedMax = 33;

std::string key_of(const BindingInfo& b) {
    return b.kind == BindingKind::Global ? std::string(b.name) : std::string(b.cls) + "." + b.name;
}

std::string range(ArgRange r) {
    if (r.max == kArgsAny) return std::to_string(r.min) + "+";
    return r.min == r.max ? std::to_string(r.min) : std::to_string(r.min) + "-" + std::to_string(r.max);
}

}  // namespace

int main() {
    size_t compared = 0;
    std::vector<std::string_view> used;
    for (const BindingInfo& b : binding_table()) {
        if (!b.retail_known || !binding_implemented(b)) continue;
        ++compared;
        const std::string k = key_of(b);
        const auto it = std::find(std::begin(kAllowed), std::end(kAllowed), k);
        const bool listed = it != std::end(kAllowed);
        if (b.args == b.retail_args) {
            if (listed) std::printf("allowed difference %s: the ranges agree now; remove it\n", k.c_str());
            CHECK(!listed);
            continue;
        }
        if (listed) used.push_back(*it);
        else std::printf("%s: port %s arguments, retail %s\n", k.c_str(), range(b.args).c_str(), range(b.retail_args).c_str());
        CHECK(listed);
    }
    for (const std::string_view a : kAllowed) {
        const bool seen = std::find(used.begin(), used.end(), a) != used.end();
        if (!seen) std::printf("allowed difference %.*s names no implemented binding whose ranges differ\n", static_cast<int>(a.size()), a.data());
        CHECK(seen);
    }
    CHECK(std::size(kAllowed) <= kAllowedMax);
    CHECK(std::is_sorted(std::begin(kAllowed), std::end(kAllowed)));
    CHECK(compared >= 150);  // the counts are still found
    std::printf("%zu bindings compared, %zu differ\n", compared, used.size());
    std::printf(g_fail ? "alamo_lua_binding_arity_tests: %d FAILED\n" : "alamo_lua_binding_arity_tests: OK\n", g_fail);
    return g_fail ? 1 : 0;
}
