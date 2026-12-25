// GPU breadcrumbs (#1962): which pass the GPU was in when the device was lost. Each frame slot has two words per pass in
// host memory; the GPU writes the frame's number into the first when the pass begins and into the second when it ends.
//
//   crumbs.begin_frame(f->slot(), frame_number);
//   const PassMarks marks{timer_or_null, &crumbs};
//   { const GpuPassScope s(marks, cmd, "scene.opaque"); ... }    // outside rendering
//   crumbs.end_frame(cmd);
//   crumbs.read()                                                // at any time, also on a lost device
//
// Both words are written once everything recorded before them has finished, so the last pass begun and not ended is the one
// the GPU is in. VK_AMD_buffer_marker does that without holding any work back. Without it a marker is an execution barrier
// into a vkCmdFillBuffer: only transfer commands wait for it.
//
// Not thread-safe: the thread that records the frame's primary command buffer owns it.
#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/rhi/loss_report.hpp"
#include "alamo/rhi/memory.hpp"
#include "alamo/rhi/timer.hpp"
#include "alamo/rhi/vk.hpp"

namespace alamo::rhi {

class Breadcrumbs {
public:
    Breadcrumbs() = default;
    ~Breadcrumbs() { shutdown(); }
    Breadcrumbs(const Breadcrumbs&) = delete;
    Breadcrumbs& operator=(const Breadcrumbs&) = delete;

    // allow_marker_extension false: the portable path even where VK_AMD_buffer_marker is there (tests).
    bool init(Context& ctx, Allocator& alloc, uint32_t frames_in_flight, uint32_t max_passes = 64, bool allow_marker_extension = true);
    void shutdown();  // the GPU has finished with the last frame

    // The slot's previous frame has completed (FrameRing::begin_frame guarantees it).
    void begin_frame(uint32_t slot, uint64_t frame);
    // Outside rendering. Passes past max_passes are not marked (UINT32_MAX).
    uint32_t begin_pass(VkCommandBuffer cmd, const char* name);
    void end_pass(VkCommandBuffer cmd, uint32_t pass);
    // `pass` (its begin_pass name) of the current frame draws with this effect; repeats are ignored. The view must stay valid
    // until the next begin_frame().
    void note_effect(const char* pass, std::string_view effect);
    void end_frame(VkCommandBuffer cmd);  // after the last pass: the host may read what the GPU wrote

    std::vector<BreadcrumbFrame> read() const;  // the slots' frames, oldest first

private:
    struct Slot {
        uint64_t frame = 0;
        uint32_t mark = 0;                 // the word the GPU writes: unlike any this slot had before
        std::vector<const char*> passes;   // string literals
        struct Effect {
            const char* pass;
            const char* key;   // the noted view's data: tells a repeat without comparing text
            std::string name;  // its own copy: the material may be gone when the loss is reported
        };
        std::vector<Effect> effects;
    };
    void write(VkCommandBuffer cmd, uint32_t word);

    Context* ctx_ = nullptr;
    Allocator* alloc_ = nullptr;
    Buffer buffer_;
    std::vector<Slot> slots_;
    uint32_t max_passes_ = 0, current_ = 0, marks_ = 0;
    bool marker_ext_ = false;
};

// What GpuPassScope marks a pass in. Null: not that one.
struct PassMarks {
    GpuTimer* timer = nullptr;
    Breadcrumbs* crumbs = nullptr;
};

// One pass, timed and marked, ended by close() or the destructor. `name` must be a string literal.
class GpuPassScope {
public:
    GpuPassScope(const PassMarks& marks, VkCommandBuffer cmd, const char* name)
        : crumbs_(marks.crumbs), cmd_(cmd), pass_(crumbs_ ? crumbs_->begin_pass(cmd, name) : 0u), timer_(marks.timer, cmd, name) {}
    ~GpuPassScope() { close(); }
    GpuPassScope(const GpuPassScope&) = delete;
    GpuPassScope& operator=(const GpuPassScope&) = delete;

    void close() {
        timer_.close();
        if (crumbs_) crumbs_->end_pass(cmd_, pass_);
        crumbs_ = nullptr;
    }

private:
    Breadcrumbs* crumbs_;
    VkCommandBuffer cmd_;
    uint32_t pass_;
    GpuTimerScope timer_;
};

// Test hook: the GPU stops here for good (it waits for an event nobody sets), so the driver resets the device after its
// time limit. That reset is real: every program using the GPU sees it.
void cmd_hang_for_testing(const Context& ctx, VkCommandBuffer cmd);

}  // namespace alamo::rhi
