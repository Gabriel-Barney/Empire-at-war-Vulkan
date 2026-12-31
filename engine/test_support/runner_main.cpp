// Shared main() for consolidated per-module unit-test executables (alamo_test_runner).
// Dispatches `--case <name> [extra args...]` with argv shifted to `{ argv[0], extra..., nullptr }` so individual
// test cases receive the exact argc/argv layout they had as standalone executables, or `--cases a,b,c` to run multiple
// cases in one process (reusing process-scoped read-only caches while resetting g_fail/g_checks per case).
// Uses std::printf only (no stderr) to match support.hpp and keep alamo_core_stderr_lint clean.
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"

#include <algorithm>
#include <cstdio>
#include <string_view>
#include <vector>

namespace {

const alamo::test::CaseEntry* find_case(const std::vector<alamo::test::CaseEntry>& cases, std::string_view wanted,
                                        int& match_count) {
    const alamo::test::CaseEntry* match = nullptr;
    match_count = 0;
    for (const auto& c : cases) {
        if (c.name == wanted) {
            match = &c;
            ++match_count;
        }
    }
    return match;
}

int run_batch(const std::vector<alamo::test::CaseEntry>& cases, char* argv0, std::string_view list) {
    if (list.empty()) {
        std::printf("FAIL: --cases requires a non-empty comma-separated list\n");
        return 2;
    }

    std::vector<const alamo::test::CaseEntry*> selected;
    size_t pos = 0;
    while (pos <= list.size()) {
        const size_t comma = list.find(',', pos);
        const std::string_view name =
            (comma == std::string_view::npos) ? list.substr(pos) : list.substr(pos, comma - pos);
        if (name.empty()) {
            std::printf("FAIL: empty case name in --cases '%.*s'\n", static_cast<int>(list.size()), list.data());
            return 2;
        }
        int match_count = 0;
        const alamo::test::CaseEntry* match = find_case(cases, name, match_count);
        if (match_count == 0) {
            std::printf("FAIL: unknown test case '%.*s' (%zu registered)\n", static_cast<int>(name.size()), name.data(),
                        cases.size());
            return 2;
        }
        if (match_count > 1) {
            std::printf("FAIL: duplicate test case registration '%.*s' (%d matches)\n", static_cast<int>(name.size()),
                        name.data(), match_count);
            return 2;
        }
        selected.push_back(match);
        if (comma == std::string_view::npos) break;
        pos = comma + 1;
    }

    int failed_cases = 0;
    int skipped_cases = 0;
    int total_checks = 0;
    char* sub_argv[2] = {argv0, nullptr};

    for (const alamo::test::CaseEntry* entry : selected) {
        alamo::test::g_fail = 0;
        alamo::test::g_checks = 0;
        std::printf("== batch case: %.*s\n", static_cast<int>(entry->name.size()), entry->name.data());
        const int rc = entry->fn(1, sub_argv);
        const int case_fail = alamo::test::g_fail;
        const int case_checks = alamo::test::g_checks;
        total_checks += case_checks;
        if (rc == alamo::test::kSkipReturnCode && case_fail == 0) {
            ++skipped_cases;
            std::printf("batch case %.*s: skipped (rc=%d, %d checks)\n", static_cast<int>(entry->name.size()),
                        entry->name.data(), rc, case_checks);
        } else if (rc != 0 || case_fail != 0) {
            ++failed_cases;
            std::printf("FAIL batch case %.*s: rc=%d fail=%d checks=%d\n", static_cast<int>(entry->name.size()),
                        entry->name.data(), rc, case_fail, case_checks);
        } else {
            std::printf("PASS batch case %.*s (%d checks)\n", static_cast<int>(entry->name.size()), entry->name.data(),
                        case_checks);
        }
    }

    const int passed_cases = static_cast<int>(selected.size()) - failed_cases - skipped_cases;
    std::printf("batch: %d/%zu cases passed, %d failed, %d skipped (%d checks)\n", passed_cases, selected.size(),
                failed_cases, skipped_cases, total_checks);
    if (failed_cases > 0) return 1;
    if (skipped_cases > 0) return alamo::test::kSkipReturnCode;
    return 0;
}

}  // namespace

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

    if (argc == 3 && std::string_view(argv[1]) == "--cases") {
        return run_batch(cases, argv[0], argv[2]);
    }

    if (argc < 3 || std::string_view(argv[1]) != "--case") {
        std::printf("usage: %s --case <name> [args...] | --cases <a,b,...> | --list\n",
                    argc > 0 ? argv[0] : "test_runner");
        return 2;
    }

    const std::string_view wanted = argv[2];
    int match_count = 0;
    const alamo::test::CaseEntry* match = find_case(cases, wanted, match_count);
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
