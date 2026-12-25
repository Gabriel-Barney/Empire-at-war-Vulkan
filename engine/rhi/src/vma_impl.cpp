// The single VMA implementation unit. Third-party code: its warnings are silenced locally so the
// rest of alamo_rhi stays /W4 clean.
#pragma warning(push, 0)

#define VMA_IMPLEMENTATION
// Allocator::shutdown counts live allocations and the GPU tests fail on the count; VMA's own assert would abort a Debug
// build before that report.
#define VMA_ASSERT_LEAK(expr) ((void)0)
#include <vk_mem_alloc.h>

#pragma warning(pop)
