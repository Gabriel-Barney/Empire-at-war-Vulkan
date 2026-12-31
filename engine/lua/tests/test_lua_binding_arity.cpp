// Port against retail argument counts (docs/MODS.md "Binding effect ledger"). Every implemented binding with a retail
// count (BindingInfo::retail_known: docs/re/lua_api.json's arg_count, or the count messages of its arg_contract) accepts
// the same range in the port (BindingInfo::args, found from the code by engine/lua/tools/gen_bindings.py), or is in
// kAllowed. The list may only shrink: an entry whose ranges agree, or that names no such binding, fails the test. A
// retail message that is stale is corrected by an arg_count in lua_api.json (the count test read in the decompile), not by an entry here.
#include <algorithm>
#include <array>
#include <cstdio>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/lua/bindings.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"

using namespace alamo::lua;
using ::alamo::test::g_fail;

namespace {

// Empty since #1710 gave the port retail's count checks. A new entry needs a reason (a comment above it) and stays in
// sorted order.
constexpr std::array<std::string_view, 0> kAllowed{};

std::string key_of(const BindingInfo& b) {
    return b.kind == BindingKind::Global ? std::string(b.name) : std::string(b.cls) + "." + b.name;
}

std::string range(ArgRange r) {
    if (r.max == kArgsAny) return std::to_string(r.min) + "+";
    return r.min == r.max ? std::to_string(r.min) : std::to_string(r.min) + "-" + std::to_string(r.max);
}

}  // namespace

ALAMO_TEST_MAIN("alamo_lua_binding_arity_tests") {
    size_t compared = 0;
    std::vector<std::string_view> used;
    for (const BindingInfo& b : binding_table()) {
        if (b.traced && b.retail_returns == 0) {
            if (b.returns) std::printf("%s: port returns a value, retail returns none\n", key_of(b).c_str());
            CHECK(!b.returns);
        }
        if (!b.retail_known || !binding_implemented(b)) continue;
        ++compared;
        const std::string k = key_of(b);
        const auto it = std::find(kAllowed.begin(), kAllowed.end(), k);
        const bool listed = it != kAllowed.end();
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
    CHECK(std::is_sorted(kAllowed.begin(), kAllowed.end()));
    CHECK(compared >= 150);  // the counts are still found
    std::printf("%zu bindings compared, %zu differ\n", compared, used.size());
    std::printf(g_fail ? "alamo_lua_binding_arity_tests: %d FAILED\n" : "alamo_lua_binding_arity_tests: OK\n", g_fail);
    return g_fail ? 1 : 0;
}
