// Shared main() for consolidated per-module unit-test executables (alamo_test_runner).
// Dispatches `--case <name> [extra args...]` with argv shifted to `{ argv[0], extra..., nullptr }` so individual
// test cases receive the exact argc/argv layout they had as standalone executables. Uses std::printf only (no stderr)
// to match support.hpp and keep alamo_core_stderr_lint clean.
#include "alamo/test/runner.hpp"

#include <algorithm>
#include <cstdio>
#include <string_view>
#include <vector>

int main(int argc, char** argv) {
    const auto& cases = alamo::test::case_registry();
    if (argc >= 2 && std::string_view(argv[1]) == "--list") {
        std::vector<std::string_view> names;
        names.reserve(cases.size());
        for (const auto& c : cases) names.push_back(c.name);
        std::sort(names.begin(), names.end());
        for (const auto& name : names) std::printf("%.*s\n", static_cast<int>(name.size()), name.data());
        return 0;
    }

    if (argc < 3 || std::string_view(argv[1]) != "--case") {
        std::printf("usage: %s --case <name> [args...] | --list\n", argc > 0 ? argv[0] : "test_runner");
        return 2;
    }

    const std::string_view wanted = argv[2];
    const alamo::test::CaseEntry* match = nullptr;
    int match_count = 0;
    for (const auto& c : cases) {
        if (c.name == wanted) {
            match = &c;
            ++match_count;
        }
    }
    if (match_count == 0) {
        std::printf("FAIL: unknown test case '%.*s' (%zu registered)\n",
                    static_cast<int>(wanted.size()), wanted.data(), cases.size());
        return 2;
    }
    if (match_count > 1) {
        std::printf("FAIL: duplicate test case registration '%.*s' (%d matches)\n",
                    static_cast<int>(wanted.size()), wanted.data(), match_count);
        return 2;
    }

    std::vector<char*> sub_argv;
    sub_argv.reserve(static_cast<size_t>(argc - 1));
    sub_argv.push_back(argv[0]);
    for (int i = 3; i < argc; ++i) sub_argv.push_back(argv[i]);
    sub_argv.push_back(nullptr);

    return match->fn(argc - 2, sub_argv.data());
}
