// The single VMA implementation unit.
#define VMA_IMPLEMENTATION
// Allocator::shutdown counts live allocations and the GPU tests fail on the count; VMA's own assert would abort a Debug
// build before that report.
#define VMA_ASSERT_LEAK(expr) ((void)0)
#include <vk_mem_alloc.h>
