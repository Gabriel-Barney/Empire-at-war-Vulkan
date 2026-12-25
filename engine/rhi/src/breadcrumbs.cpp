#include "alamo/rhi/breadcrumbs.hpp"

#include <algorithm>
#include <cstring>

#include "alamo/rhi/context.hpp"
#include "alamo/rhi/sync.hpp"

namespace alamo::rhi {

bool Breadcrumbs::init(Context& ctx, Allocator& alloc, uint32_t frames_in_flight, uint32_t max_passes, bool allow_marker_extension) {
    shutdown();
    const VkDeviceSize bytes = VkDeviceSize{frames_in_flight} * max_passes * 2 * sizeof(uint32_t);
    if (!bytes || !alloc.create_buffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, MemoryUsage::Readback, buffer_, "breadcrumbs")) return false;
    std::memset(buffer_.mapped(), 0, bytes);
    alloc.flush(buffer_.alloc);
    ctx_ = &ctx;
    alloc_ = &alloc;
    slots_.resize(frames_in_flight);
    max_passes_ = max_passes;
    marker_ext_ = allow_marker_extension && ctx.vkd().vkCmdWriteBufferMarkerAMD != nullptr;
    return true;
}

void Breadcrumbs::shutdown() {
    if (alloc_) alloc_->destroy(buffer_);
    alloc_ = nullptr;
    ctx_ = nullptr;
    slots_.clear();
    open_.clear();
    current_ = marks_ = 0;
}

void Breadcrumbs::begin_frame(uint32_t slot, uint64_t frame) {
    if (slot >= slots_.size()) return;
    current_ = slot;
    open_.clear();
    slots_[slot].frame = frame;
    slots_[slot].mark = ++marks_;
    slots_[slot].passes.clear();
    slots_[slot].effects.clear();
}

void Breadcrumbs::write(VkCommandBuffer cmd, uint32_t word) {
    const DeviceFns& fn = ctx_->vkd();
    const VkDeviceSize offset = (VkDeviceSize{current_} * max_passes_ * 2 + word) * sizeof(uint32_t);
    const uint32_t mark = slots_[current_].mark;
    if (marker_ext_) {
        // Not vkCmdWriteBufferMarker2AMD: AMD's driver hands that one out only with VK_KHR_synchronization2 enabled by name.
        fn.vkCmdWriteBufferMarkerAMD(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, buffer_.handle, offset, mark);
        return;
    }
    const VkMemoryBarrier2 after_all = memory_barrier(VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_NONE, VK_PIPELINE_STAGE_2_CLEAR_BIT,
                                                      VK_ACCESS_2_NONE);
    cmd_barrier(fn, cmd, {}, {}, {&after_all, 1});
    fn.vkCmdFillBuffer(cmd, buffer_.handle, offset, sizeof(uint32_t), mark);
    // A stuck frame never gets to end_frame(). Once a pass is enough: the barrier covers the end markers before it too.
    if (word % 2 == 0) show_host(cmd);
}

uint32_t Breadcrumbs::begin_pass(VkCommandBuffer cmd, const char* name) {
    if (slots_.empty() || slots_[current_].mark == 0 || slots_[current_].passes.size() >= max_passes_) return UINT32_MAX;
    std::vector<const char*>& passes = slots_[current_].passes;
    const auto pass = static_cast<uint32_t>(passes.size());
    passes.push_back(name);
    open_.push_back(pass);
    write(cmd, pass * 2);
    return pass;
}

void Breadcrumbs::end_pass(VkCommandBuffer cmd, uint32_t pass) {
    if (pass == UINT32_MAX) return;
    std::erase(open_, pass);
    write(cmd, pass * 2 + 1);
}

void Breadcrumbs::note_effect(std::string_view effect) {
    if (open_.empty()) return;
    std::vector<Slot::Effect>& effects = slots_[current_].effects;
    const uint32_t pass = open_.back();
    if (std::none_of(effects.rbegin(), effects.rend(), [&](const Slot::Effect& e) { return e.pass == pass && e.name == effect; }))
        effects.push_back({pass, std::string(effect)});
}

void Breadcrumbs::show_host(VkCommandBuffer cmd) {
    const VkPipelineStageFlags2 written = marker_ext_ ? VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT : VK_PIPELINE_STAGE_2_CLEAR_BIT;
    const VkBufferMemoryBarrier2 to_host = buffer_barrier(buffer_.handle, written, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                                          VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
    cmd_barrier(ctx_->vkd(), cmd, {}, {&to_host, 1});
}

void Breadcrumbs::end_frame(VkCommandBuffer cmd) {
    if (!slots_.empty()) show_host(cmd);
}

std::vector<BreadcrumbFrame> Breadcrumbs::read() const {
    std::vector<BreadcrumbFrame> out;
    if (slots_.empty()) return out;
    alloc_->invalidate(buffer_.alloc);
    const auto* words = static_cast<const volatile uint32_t*>(buffer_.mapped());  // the GPU may be writing still
    for (size_t s = 0; s < slots_.size(); ++s) {
        const Slot& slot = slots_[s];
        if (slot.mark == 0) continue;
        BreadcrumbFrame f;
        f.frame = slot.frame;
        for (size_t p = 0; p < slot.passes.size(); ++p) {
            const volatile uint32_t* w = words + (s * max_passes_ + p) * 2;
            Breadcrumb& crumb = f.passes.emplace_back();
            crumb.pass = slot.passes[p];
            crumb.begun = w[0] == slot.mark;
            crumb.ended = w[1] == slot.mark;
            for (const Slot::Effect& e : slot.effects)
                if (e.pass == p) crumb.effects.push_back(e.name);
        }
        out.push_back(std::move(f));
    }
    std::sort(out.begin(), out.end(), [](const BreadcrumbFrame& a, const BreadcrumbFrame& b) { return a.frame < b.frame; });
    return out;
}

}  // namespace alamo::rhi
