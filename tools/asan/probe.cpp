// alamo_asan_probe: prints which AddressSanitizer runtime it loaded, then reads one element past a heap block, which must
// stop it with a report (tools/asan/check.cmake, CTest alamo_asan_probe; the asan preset only).
#include <windows.h>

#include <cstdio>
#include <vector>

__declspec(noinline) int read_past_the_end(const int* p, size_t n) {
    return p[n];
}

int main(int argc, char**) {
    char path[MAX_PATH] = "";
    GetModuleFileNameA(GetModuleHandleA("clang_rt.asan_dynamic-x86_64.dll"), path, MAX_PATH);
    std::printf("runtime: %s\n", path);
    std::fflush(stdout);
    const std::vector<int> v(static_cast<size_t>(argc) + 7);
    std::printf("no report: %d\n", read_past_the_end(v.data(), v.size()));
    return 0;
}
