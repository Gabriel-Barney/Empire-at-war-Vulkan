#include "alamo/rhi/upload.hpp"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <utility>

#include "alamo/core/log.hpp"
#include "alamo/rhi/context.hpp"

namespace alamo::rhi {

namespace {
// Satisfies every bufferOffset rule we hit: texel/block size (1..16) and the transfer-queue 4-byte rule.
constexpr uint64_t kStagingAlign = 16;

// The two halves of a queue-family ownership transfer, from the barrier one queue would use. Layouts and ranges
// stay equal in both, as the pairing requires.
template <class Barrier>
Barrier release_half(Barrier b, uint32_t src_family, uint32_t dst_family) {
    b.dstStageMask = VK_PIPELINE_STAGE_2_NONE;
    b.dstAccessMask = VK_ACCESS_2_NONE;
    b.srcQueueFamilyIndex = src_family;
    b.dstQueueFamilyIndex = dst_family;
    return b;
}
template <class Barrier>
Barrier acquire_half(Barrier b, uint32_t src_family, uint32_t dst_family) {
    b.srcStageMask = VK_PIPELINE_STAGE_2_NONE;
    b.srcAccessMask = VK_ACCESS_2_NONE;
    b.srcQueueFamilyIndex = src_family;
    b.dstQueueFamilyIndex = dst_family;
    return b;
}

template <class T>
void move_append(std::vector<T>& to, std::vector<T>& from) {
    to.insert(to.end(), std::make_move_iterator(from.begin()), std::make_move_iterator(from.end()));
}

// One range when the (distinct) subresources fill a mip x layer block, as every whole-image upload does; else one each.
std::vector<VkImageSubresourceRange> covering_ranges(const Image& dst, std::span<const SubresourceData> subs) {
    uint32_t m0 = subs[0].mip, m1 = m0, l0 = subs[0].layer, l1 = l0;
    for (const SubresourceData& s : subs) {
        m0 = std::min(m0, s.mip);
        m1 = std::max(m1, s.mip);
        l0 = std::min(l0, s.layer);
        l1 = std::max(l1, s.layer);
    }
    const uint32_t mips = m1 - m0 + 1, layers = l1 - l0 + 1;
    if (subs.size() == static_cast<size_t>(mips) * layers) return {{dst.aspect, m0, mips, l0, layers}};
    std::vector<VkImageSubresourceRange> out;
    out.reserve(subs.size());
    for (const SubresourceData& s : subs) out.push_back({dst.aspect, s.mip, 1, s.layer, 1});
    return out;
}
}  // namespace

bool UploadBatch::submit() { return up_.submit_batch(*this); }

Uploader::~Uploader() { shutdown(); }

bool Uploader::init(Context& ctx, Allocator& alloc, const UploaderDesc& desc) {
    shutdown();
    ctx_ = &ctx;
    alloc_ = &alloc;
    dedicated_ = desc.use_transfer_queue && ctx.has_transfer_queue();
    src_family_ = dedicated_ ? ctx.transfer().family : ctx.graphics().family;
    dst_family_ = ctx.graphics().family;
    const uint64_t cap = std::max<uint64_t>(desc.ring_bytes, 1ull << 20);
    if (!alloc.create_buffer(cap, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, MemoryUsage::Upload, ring_buffer_, "upload ring"))
        return false;
    ring_ptr_ = static_cast<uint8_t*>(ring_buffer_.mapped());
    if (!ring_ptr_) {
        log::errorf("rhi", "upload ring is not host mapped");
        shutdown();
        return false;
    }
    ring_.reset(cap);
    chunk_limit_ = cap / 4;
    // Starts at 1 so a failed submit can hand its ring records an already-signalled value.
    last_value_ = last_submitted_ = 1;
    if (!timeline_.init(ctx, 1, "upload timeline")) {
        shutdown();
        return false;
    }
    auto pci = vk_struct<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT | VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    pci.queueFamilyIndex = src_family_;
    if (!vk_check(ctx.vkd().vkCreateCommandPool(ctx.device(), &pci, nullptr, &pool_), "vkCreateCommandPool(upload)")) {
        pool_ = VK_NULL_HANDLE;
        shutdown();
        return false;
    }
    return true;
}

void Uploader::shutdown() {
    if (!ctx_) return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        flush_locked();
    }
    if (timeline_.handle() && last_submitted_ > 1) timeline_.wait(last_submitted_);
    if (stats_.submits)
        log::infof("rhi", "uploads: %llu in %llu submits, %.1f MiB", static_cast<unsigned long long>(stats_.uploads),
                   static_cast<unsigned long long>(stats_.submits), static_cast<double>(stats_.bytes) / (1 << 20));
    stats_ = {};
    if (pool_) ctx_->vkd().vkDestroyCommandPool(ctx_->device(), pool_, nullptr);
    pool_ = VK_NULL_HANDLE;
    cmds_.clear();
    pending_.clear();
    records_.clear();
    last_use_.clear();
    graphics_owned_.clear();
    failed_.clear();
    fault_submits_ = 0;
    fault_waits_ = false;
    timeline_.shutdown();
    if (ring_buffer_) alloc_->destroy(ring_buffer_);
    ring_ptr_ = nullptr;
    ring_.reset(0);
    last_value_ = last_submitted_ = acquired_through_ = 0;
    ctx_ = nullptr;
    alloc_ = nullptr;
}

void Uploader::retire_locked() {
    // Injected device loss: the timeline looks stuck, so nothing retires.
    const uint64_t done = fault_waits_ ? 0 : timeline_.value();
    while (!records_.empty() && records_.front().value && records_.front().value <= done) {
        ring_.retire(records_.front().end);
        records_.pop_front();
    }
}

void Uploader::inject_faults_for_testing(uint32_t fail_submits, bool fail_waits) {
    std::lock_guard<std::mutex> lock(mutex_);
    fault_submits_ = fail_submits;
    fault_waits_ = fail_waits;
}

bool Uploader::reserve(Work& work, uint64_t handle, uint64_t size, uint64_t& offset) {
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
        retire_locked();
        if (auto o = ring_.allocate(size, kStagingAlign)) {
            records_.push_back(Record{ring_.marker(), 0});
            work.records.push_back(&records_.back());
            work.bytes += size;
            offset = *o;
            stats_.bytes += size;
            return true;
        }
        if (size + kStagingAlign > ring_.capacity()) return false;
        if (!work.records.empty()) {  // free our own reservations first, or we could wait on ourselves
            // A failed partial submit dropped recorded copies (and the image's UNDEFINED ->
            // TRANSFER_DST barrier): the whole upload fails rather than finishing with holes.
            append_locked(work, handle);
            if (!flush_locked()) {
                log::errorf("rhi", "upload: partial submit failed; upload abandoned");
                return false;
            }
            continue;
        }
        if (records_.empty()) return false;
        const uint64_t v = records_.front().value;
        if (v > last_value_) {  // the open batch holds the space
            flush_locked();
        } else if (v) {
            const bool fail = fault_waits_;
            lock.unlock();
            const bool ok = !fail && timeline_.wait(v);
            lock.lock();
            if (!ok) {  // device lost (or the wait failed otherwise): the ring will never drain
                log::errorf("rhi", "upload: waiting for ring space failed (device lost?); upload abandoned");
                return false;
            }
        } else {
            submitted_cv_.wait(lock);  // another thread is still filling the oldest reservation
        }
    }
}

void Uploader::abandon(Work& work) {
    if (work.records.empty()) return;
    std::lock_guard<std::mutex> lock(mutex_);
    // Nothing reads these ring bytes: hand them the last really submitted value (already signalled
    // or pending), exactly as a failed submit does.
    for (Record* r : work.records) r->value = last_submitted_;
    work = {};
    submitted_cv_.notify_all();
}

uint64_t Uploader::append_locked(Work& work, uint64_t handle) {
    // A batch runs all its barriers around all its copies, so it holds one upload per destination.
    if (open_handles_.contains(handle)) flush_locked();
    const uint64_t value = last_value_ + 1;
    for (Record* r : work.records) r->value = value;
    move_append(open_.image_pre, work.image_pre);
    move_append(open_.image_post, work.image_post);
    move_append(open_.buffer_post, work.buffer_post);
    move_append(open_.images, work.images);
    move_append(open_.buffers, work.buffers);
    move_append(open_.records, work.records);
    open_.bytes += work.bytes;
    open_handles_.insert(handle);
    work = {};
    submitted_cv_.notify_all();
    return value;
}

UploadTicket Uploader::complete(Work& work, uint64_t handle, UploadBatch* batch) {
    std::lock_guard<std::mutex> lock(mutex_);
    const uint64_t value = append_locked(work, handle);
    if (batch && (batch->values_.empty() || batch->values_.back() != value)) batch->values_.push_back(value);
    // A quarter of the ring starts copying at once: the GPU works while the batch fills, and the ring keeps space.
    if ((!batch || open_.bytes >= chunk_limit_) && !flush_locked()) return {};
    ++stats_.uploads;
    return UploadTicket{value};
}

bool Uploader::submit_batch(UploadBatch& batch) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (batch.values_.empty()) return true;
    if (batch.values_.back() > last_value_) flush_locked();
    const bool ok = std::none_of(batch.values_.begin(), batch.values_.end(), [&](uint64_t v) { return failed_.contains(v); });
    batch.values_.clear();
    return ok;
}

Uploader::CmdSlot* Uploader::command_slot_locked() {
    const uint64_t done = timeline_.value();
    for (CmdSlot& s : cmds_)
        if (s.value <= done) return &s;
    auto ai = vk_struct<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
    ai.commandPool = pool_;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    CmdSlot s;
    if (!vk_check(ctx_->vkd().vkAllocateCommandBuffers(ctx_->device(), &ai, &s.cmd), "vkAllocateCommandBuffers(upload)"))
        return nullptr;
    ctx_->set_name(VK_OBJECT_TYPE_COMMAND_BUFFER, reinterpret_cast<uint64_t>(s.cmd), "upload");
    cmds_.push_back(s);
    return &cmds_.back();
}

bool Uploader::flush_locked() {
    if (open_.records.empty()) return true;
    const Work work = std::exchange(open_, {});
    const std::unordered_set<uint64_t> handles = std::exchange(open_handles_, {});
    const uint64_t value = ++last_value_;
    const DeviceFns& fn = ctx_->vkd();
    CmdSlot* slot = command_slot_locked();
    bool ok = slot != nullptr;
    std::vector<PendingAcquire> acquires;  // committed only if the submit succeeds
    if (ok) {
        VkCommandBuffer cmd = slot->cmd;
        auto bi = vk_struct<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        fn.vkBeginCommandBuffer(cmd, &bi);
        cmd_barrier(fn, cmd, work.image_pre);
        const VkBuffer staging = ring_buffer_.handle;
        for (const ImageCopies& c : work.images)
            fn.vkCmdCopyBufferToImage(cmd, staging, c.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                      static_cast<uint32_t>(c.regions.size()), c.regions.data());
        for (const BufferCopies& c : work.buffers)
            fn.vkCmdCopyBuffer(cmd, staging, c.buffer, static_cast<uint32_t>(c.regions.size()), c.regions.data());
        if (dedicated_) {
            std::vector<VkImageMemoryBarrier2> images;
            std::vector<VkBufferMemoryBarrier2> buffers;
            for (const VkImageMemoryBarrier2& b : work.image_post) {
                images.push_back(release_half(b, src_family_, dst_family_));
                acquires.push_back(PendingAcquire{value, true, acquire_half(b, src_family_, dst_family_), {}});
            }
            for (const VkBufferMemoryBarrier2& b : work.buffer_post) {
                buffers.push_back(release_half(b, src_family_, dst_family_));
                acquires.push_back(PendingAcquire{value, false, {}, acquire_half(b, src_family_, dst_family_)});
            }
            cmd_barrier(fn, cmd, images, buffers);
        } else {
            cmd_barrier(fn, cmd, work.image_post, work.buffer_post);
        }
        fn.vkEndCommandBuffer(cmd);

        auto cbi = vk_struct<VkCommandBufferSubmitInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO);
        cbi.commandBuffer = cmd;
        const VkSemaphoreSubmitInfo sig = semaphore_info(timeline_.handle(), value, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
        auto si = vk_struct<VkSubmitInfo2>(VK_STRUCTURE_TYPE_SUBMIT_INFO_2);
        si.commandBufferInfoCount = 1;
        si.pCommandBufferInfos = &cbi;
        si.signalSemaphoreInfoCount = 1;
        si.pSignalSemaphoreInfos = &sig;
        if (fault_submits_) {
            --fault_submits_;
            log::errorf("rhi", "upload submit: injected failure (test)");
            ok = false;
        } else {
            const Queue& q = dedicated_ ? ctx_->transfer() : ctx_->graphics();
            ok = vk_check(q.submit({&si, 1}), "upload submit");
        }
    }
    // A failed value is skipped, never reused: tickets of the batch may already be out, and the next submit's
    // signal passes it. Host-signalling it could overtake pending lower values. The ring records and the command
    // buffer get the last value that was really submitted, which is already signalled or will be.
    if (ok) {
        last_submitted_ = value;
        ++stats_.submits;
        pending_.insert(pending_.end(), acquires.begin(), acquires.end());
        for (const uint64_t h : handles) last_use_[h] = value;
        // The release to graphics is now submitted, so the transfer family no longer owns the buffer, whether or not
        // record_acquires has run yet.
        if (dedicated_)
            for (const VkBufferMemoryBarrier2& b : work.buffer_post) graphics_owned_.insert(reinterpret_cast<uint64_t>(b.buffer));
    } else {
        failed_.insert(value);
    }
    if (slot) slot->value = last_submitted_;
    for (Record* r : work.records) r->value = last_submitted_;
    submitted_cv_.notify_all();
    return ok;
}

UploadStats Uploader::stats() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return stats_;
}

UploadTicket Uploader::upload_buffer(const Buffer& dst, VkDeviceSize dst_offset, std::span<const uint8_t> data,
                                     VkPipelineStageFlags2 dst_stages, VkAccessFlags2 dst_access, UploadBatch* batch) {
    // Overflow-safe form of dst_offset + size > dst.size.
    if (!ctx_ || !dst || data.empty() || data.size() > dst.size || dst_offset > dst.size - data.size()) {
        log::errorf("rhi", "upload_buffer: bad arguments");
        return {};
    }
    const uint64_t handle = reinterpret_cast<uint64_t>(dst.handle);
    if (dedicated_ && (dst_offset != 0 || data.size() != dst.size)) {
        // A partial update on the transfer family would need a graphics-side release first to keep
        // the untouched bytes valid; that is only safe if graphics never owned the buffer.
        std::lock_guard<std::mutex> lock(mutex_);
        if (open_handles_.contains(handle)) flush_locked();  // its release decides the owner
        if (graphics_owned_.contains(handle)) {
            log::errorf("rhi", "upload_buffer: partial re-upload of a graphics-owned buffer through the transfer "
                               "queue is not supported (overwrite it whole, or use an Uploader with "
                               "use_transfer_queue = false)");
            return {};
        }
    }
    Work work;
    for (uint64_t pos = 0; pos < data.size();) {
        const uint64_t n = std::min<uint64_t>(chunk_limit_, data.size() - pos);
        uint64_t off = 0;
        if (!reserve(work, handle, n, off)) {
            abandon(work);
            return {};
        }
        std::memcpy(ring_ptr_ + off, data.data() + pos, static_cast<size_t>(n));
        alloc_->flush(ring_buffer_.alloc, off, n);
        if (work.buffers.empty()) work.buffers.push_back({dst.handle, {}});
        work.buffers.back().regions.push_back({off, dst_offset + pos, n});
        pos += n;
    }
    work.buffer_post.push_back(buffer_barrier(dst.handle, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                              dst_stages, dst_access, dst_offset, data.size()));
    return complete(work, handle, batch);
}

UploadTicket Uploader::upload_image(const Image& dst, std::span<const SubresourceData> subs, ImageState final_state,
                                    UploadBatch* batch) {
    if (!ctx_ || !dst || subs.empty()) return {};
    const FormatInfo& fi = format_info(dst.format);
    std::vector<uint8_t> listed(static_cast<size_t>(dst.mips) * dst.layers, 0);
    for (const SubresourceData& sub : subs) {
        if (sub.mip >= dst.mips || sub.layer >= dst.layers || listed[static_cast<size_t>(sub.layer) * dst.mips + sub.mip]++) {
            log::errorf("rhi", "upload_image: subresource mip %u layer %u out of range or listed twice", sub.mip, sub.layer);
            return {};
        }
        const uint64_t expect = volume_mip_size(dst.format, dst.width, dst.height, dst.depth, sub.mip);
        if (sub.bytes.size() != expect) {
            log::errorf("rhi", "upload_image: mip %u has %zu bytes, expected %llu", sub.mip, sub.bytes.size(),
                        static_cast<unsigned long long>(expect));
            return {};
        }
    }
    const uint64_t handle = reinterpret_cast<uint64_t>(dst.handle);
    const std::vector<VkImageSubresourceRange> ranges = covering_ranges(dst, subs);
    Work work;
    for (const VkImageSubresourceRange& range : ranges)
        work.image_pre.push_back(image_barrier(dst.handle, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                               VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE, VK_PIPELINE_STAGE_2_COPY_BIT,
                                               VK_ACCESS_2_TRANSFER_WRITE_BIT, range));
    for (const SubresourceData& sub : subs) {
        const uint32_t w = mip_extent(dst.width, sub.mip);
        const uint32_t h = mip_extent(dst.height, sub.mip);
        const uint32_t dz = mip_extent(dst.depth, sub.mip);  // 3D: slices of this mip (1 for 2D)
        const uint64_t slice_bytes = subresource_size(dst.format, w, h);
        const uint64_t pitch = row_pitch(dst.format, w);
        const uint32_t rows = block_rows(dst.format, h);
        const uint32_t rows_per = static_cast<uint32_t>(std::max<uint64_t>(1, chunk_limit_ / pitch));
        for (uint32_t z = 0; z < dz; ++z) {
            for (uint32_t r0 = 0; r0 < rows;) {
                const uint32_t n = std::min(rows_per, rows - r0);
                const uint64_t bytes = pitch * n;
                uint64_t off = 0;
                if (!reserve(work, handle, bytes, off)) {
                    abandon(work);
                    return {};
                }
                std::memcpy(ring_ptr_ + off, sub.bytes.data() + slice_bytes * z + pitch * r0, static_cast<size_t>(bytes));
                alloc_->flush(ring_buffer_.alloc, off, bytes);
                const uint32_t y = r0 * fi.block_h;
                VkBufferImageCopy region{};
                region.bufferOffset = off;
                region.imageSubresource = {dst.aspect, sub.mip, sub.layer, 1};
                region.imageOffset = {0, static_cast<int32_t>(y), static_cast<int32_t>(z)};
                region.imageExtent = {w, std::min(n * static_cast<uint32_t>(fi.block_h), h - y), 1};
                if (work.images.empty()) work.images.push_back({dst.handle, {}});
                work.images.back().regions.push_back(region);
                r0 += n;
            }
        }
    }
    const StateInfo fin = state_info(final_state);
    for (const VkImageSubresourceRange& range : ranges)
        work.image_post.push_back(image_barrier(dst.handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, fin.layout,
                                                VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                                fin.stages ? fin.stages : VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, fin.access,
                                                range));
    return complete(work, handle, batch);
}

UploadTicket Uploader::upload_image_chain(const Image& dst, std::span<const uint8_t> data, ImageState final_state,
                                          UploadBatch* batch) {
    const uint64_t total = dst.depth > 1 ? volume_chain_size(dst.format, dst.width, dst.height, dst.depth, dst.mips)
                                         : mip_chain_size(dst.format, dst.width, dst.height, dst.mips, dst.layers);
    if (data.size() != total) {
        log::errorf("rhi", "upload_image_chain: %zu bytes, expected %llu", data.size(),
                    static_cast<unsigned long long>(total));
        return {};
    }
    std::vector<SubresourceData> subs;
    subs.reserve(static_cast<size_t>(dst.mips) * dst.layers);
    uint64_t pos = 0;
    for (uint32_t l = 0; l < dst.layers; ++l)
        for (uint32_t m = 0; m < dst.mips; ++m) {
            const uint64_t n = volume_mip_size(dst.format, dst.width, dst.height, dst.depth, m);  // depth 1 = 2D
            subs.push_back({m, l, data.subspan(static_cast<size_t>(pos), static_cast<size_t>(n))});
            pos += n;
        }
    return upload_image(dst, subs, final_state, batch);
}

bool Uploader::is_complete(UploadTicket t) {
    if (!t.value) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    if (t.value > last_value_) flush_locked();
    return !failed_.contains(t.value) && timeline_.value() >= t.value;
}

bool Uploader::wait(UploadTicket t, uint64_t timeout_ns) {
    if (!t.value) return false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (t.value > last_value_) flush_locked();
        if (failed_.contains(t.value)) return false;
    }
    return timeline_.wait(t.value, timeout_ns);
}

bool Uploader::ready(UploadTicket t) const {
    if (!t.value) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    if (failed_.contains(t.value)) return false;
    // One queue: the frame's submit comes after the batch's, so submitted is enough.
    return t.value <= (dedicated_ ? acquired_through_ : last_value_);
}

AcquireResult Uploader::record_acquires(VkCommandBuffer graphics_cmd) {
    AcquireResult res;
    std::lock_guard<std::mutex> lock(mutex_);
    flush_locked();
    const uint64_t done = timeline_.value();
    for (auto it = last_use_.begin(); it != last_use_.end();) {  // completed uploads need no forget() wait
        if (it->second <= done) it = last_use_.erase(it);
        else ++it;
    }
    if (!dedicated_) return res;
    std::vector<VkImageMemoryBarrier2> images;
    std::vector<VkBufferMemoryBarrier2> buffers;
    auto keep = pending_.begin();
    for (auto it = pending_.begin(); it != pending_.end(); ++it) {
        if (it->value <= done) {
            if (it->is_image) {
                images.push_back(it->image);
            } else {
                buffers.push_back(it->buffer);
                graphics_owned_.insert(reinterpret_cast<uint64_t>(it->buffer.buffer));
            }
            res.wait_value = std::max(res.wait_value, it->value);
        } else {
            *keep++ = *it;
        }
    }
    pending_.erase(keep, pending_.end());
    cmd_barrier(ctx_->vkd(), graphics_cmd, images, buffers);
    res.barriers = static_cast<uint32_t>(images.size() + buffers.size());
    acquired_through_ = std::max(acquired_through_, done);
    return res;
}

void Uploader::forget_handle(uint64_t handle, bool is_image) {
    uint64_t wait_value = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (open_handles_.contains(handle)) flush_locked();
        if (auto it = last_use_.find(handle); it != last_use_.end()) {
            wait_value = it->second;
            last_use_.erase(it);
        }
        pending_.erase(std::remove_if(pending_.begin(), pending_.end(),
                                      [&](const PendingAcquire& p) {
                                          const uint64_t h = p.is_image ? reinterpret_cast<uint64_t>(p.image.image)
                                                                        : reinterpret_cast<uint64_t>(p.buffer.buffer);
                                          return p.is_image == is_image && h == handle;
                                      }),
                       pending_.end());
        if (!is_image) graphics_owned_.erase(handle);
    }
    if (wait_value) timeline_.wait(wait_value);
}

void Uploader::forget(VkBuffer buffer) { forget_handle(reinterpret_cast<uint64_t>(buffer), false); }
void Uploader::forget(VkImage image) { forget_handle(reinterpret_cast<uint64_t>(image), true); }

bool Uploader::finish(UploadTicket t) {
    if (!wait(t)) return false;
    if (!dedicated_) return true;
    // The timeline value was observed on the host before this submit, which orders the release
    // before the acquire.
    return ctx_->immediate_submit([this](VkCommandBuffer cmd) { record_acquires(cmd); });
}

}  // namespace alamo::rhi
