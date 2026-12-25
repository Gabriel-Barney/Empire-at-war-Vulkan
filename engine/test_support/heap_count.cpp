// heap_leak.hpp: what this exe's heap holds now. In Release the global operator new and delete are replaced to count
// live blocks; in Debug the CRT keeps the count itself.
#include "alamo/test/heap_leak.hpp"

#include <crtdbg.h>
#include <malloc.h>

#include <atomic>
#include <cstdlib>
#include <new>

#include <windows.h>
// after windows.h
#include <psapi.h>

#ifndef _DEBUG
namespace {

std::atomic<int64_t> g_blocks{0};
std::atomic<int64_t> g_bytes{0};

void* counted(void* p, size_t bytes) {
    if (!p) throw std::bad_alloc();
    g_blocks.fetch_add(1, std::memory_order_relaxed);
    g_bytes.fetch_add(static_cast<int64_t>(bytes), std::memory_order_relaxed);
    return p;
}

void uncount(size_t bytes) {
    g_blocks.fetch_sub(1, std::memory_order_relaxed);
    g_bytes.fetch_sub(static_cast<int64_t>(bytes), std::memory_order_relaxed);
}

}  // namespace

// The standard library's other forms forward to these four. The AddressSanitizer runtime has its own array and sized forms,
// which do not, so those are here too.
void* operator new(size_t size) {
    void* p = std::malloc(size ? size : 1);
    return counted(p, p ? _msize(p) : 0);
}
void operator delete(void* p) noexcept {
    if (!p) return;
    uncount(_msize(p));
    std::free(p);
}
void* operator new(size_t size, std::align_val_t align) {
    const size_t a = static_cast<size_t>(align);
    void* p = _aligned_malloc(size ? size : 1, a);
    return counted(p, p ? _aligned_msize(p, a, 0) : 0);
}
void operator delete(void* p, std::align_val_t align) noexcept {
    if (!p) return;
    uncount(_aligned_msize(p, static_cast<size_t>(align), 0));
    _aligned_free(p);
}
void* operator new[](size_t size) { return operator new(size); }
void* operator new[](size_t size, std::align_val_t align) { return operator new(size, align); }
void operator delete[](void* p) noexcept { operator delete(p); }
void operator delete[](void* p, std::align_val_t align) noexcept { operator delete(p, align); }
void operator delete(void* p, size_t) noexcept { operator delete(p); }
void operator delete[](void* p, size_t) noexcept { operator delete(p); }
void operator delete(void* p, size_t, std::align_val_t align) noexcept { operator delete(p, align); }
void operator delete[](void* p, size_t, std::align_val_t align) noexcept { operator delete(p, align); }
#endif

namespace alamo::test {

HeapUse heap_in_use() {
#ifdef _DEBUG
    _CrtMemState s{};
    _CrtMemCheckpoint(&s);
    return {static_cast<int64_t>(s.lCounts[_NORMAL_BLOCK]), static_cast<int64_t>(s.lSizes[_NORMAL_BLOCK])};
#else
    return {g_blocks.load(std::memory_order_relaxed), g_bytes.load(std::memory_order_relaxed)};
#endif
}

uint64_t private_bytes() {
    PROCESS_MEMORY_COUNTERS_EX c{};
    c.cb = sizeof c;
    if (!K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&c), sizeof c)) return 0;
    return c.PrivateUsage;
}

}  // namespace alamo::test
