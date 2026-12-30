// Lightweight self-registering test-case dispatch for consolidated per-module test executables.
// Each test TU replaces `int main()` with `ALAMO_TEST_MAIN("alamo_...")` (or `ALAMO_TEST_MAIN_ARGS("alamo_...")`
// when it reads argc/argv). The shared runner_main.cpp dispatches `--case <name> [extra args...]` with shifted argv
// so every CTest entry keeps its exact name, flags, labels, timeouts, and per-entry artifact/temp directories.
//
// Test-only code: nothing here may be used by engine libraries or read by sim code.
#pragma once
#include <string_view>
#include <vector>

namespace alamo::test {

using CaseFn = int (*)(int argc, char** argv);

struct CaseEntry {
    std::string_view name;
    CaseFn fn;
};

inline std::vector<CaseEntry>& case_registry() {
    static std::vector<CaseEntry> cases;
    return cases;
}

struct CaseRegistrar {
    CaseRegistrar(std::string_view name, CaseFn fn) {
        case_registry().push_back({name, fn});
    }
};

}  // namespace alamo::test

#define ALAMO_TEST_MAIN(case_name)                                                   \
    static int alamo_test_entry_fn_();                                               \
    static const ::alamo::test::CaseRegistrar alamo_test_reg_{                       \
        case_name, +[](int, char**) -> int { return alamo_test_entry_fn_(); }};      \
    static int alamo_test_entry_fn_()

#define ALAMO_TEST_MAIN_ARGS(case_name)                                              \
    static int alamo_test_entry_fn_(int argc, char** argv);                          \
    static const ::alamo::test::CaseRegistrar alamo_test_reg_{                       \
        case_name, &alamo_test_entry_fn_};                                           \
    static int alamo_test_entry_fn_(int argc, char** argv)
