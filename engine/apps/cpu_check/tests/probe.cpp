// alamo_cpu_check_probe: says when its static initialiser and main ran (test_cpu_check.cpp).
#include <cstdio>

namespace {
struct AtStart {
    AtStart() { std::puts("static initialiser"); }
};
const AtStart g_at_start;
}  // namespace

int main() {
    std::puts("main");
    return 0;
}
