// The heap leak gate (#2074): a unit of work that can be repeated must leave the heap as it found it.
//
//   check_steady_state("LuaVm create / run / close", [&] { ... });
//
// The unit runs a few times first, which fills caches and lazily made statics, then `cycles` more, and the blocks still
// allocated must not have grown. AddressSanitizer has no leak detection on Windows, so nothing else finds these
// (docs/DECISIONS.md "Memory safety, leaks and ownership").
//
//   Debug    the CRT debug heap (_CrtMemCheckpoint): operator new, malloc and realloc of this exe
//   Release  live operator new blocks (heap_count.cpp; link alamo_test_heap_count)
//
// The CRT is static, so allocations inside DLLs are on other heaps and never counted. Whatever a unit starts (threads,
// job systems) must end inside it, and a job system it uses must start inside it: a worker allocates its scratch arena
// when its thread first runs, which on a loaded machine can be after the warm-up. Joining the workers frees it.
#pragma once
#include <cstdint>
#include <cstdio>
#include <utility>

#include "alamo/test/support.hpp"

namespace alamo::test {

struct HeapUse {
    int64_t blocks = 0;
    int64_t bytes = 0;
};
HeapUse heap_in_use();

// This process's private bytes (0 when Windows does not say).
uint64_t private_bytes();

template <class Unit>
void check_steady_state(const char* what, Unit&& unit, int warm_up = 2, int cycles = 4) {
    for (int i = 0; i < warm_up; ++i) unit();
    const HeapUse before = heap_in_use();
    for (int i = 0; i < cycles; ++i) unit();
    const HeapUse after = heap_in_use();
    const int64_t blocks = after.blocks - before.blocks, bytes = after.bytes - before.bytes;
    std::printf("steady state: %s: %+lld block(s), %+lld byte(s) over %d cycles\n", what, static_cast<long long>(blocks),
                static_cast<long long>(bytes), cycles);
    ++g_checks;
    if (blocks > 0 || bytes > 0) {
        std::printf("FAIL %s leaves heap behind\n", what);
        ++g_fail;
    }
}

}  // namespace alamo::test
