// Proves that the validation suite's two layer setups report the errors they are there for (docs/DEVELOPMENT.md "Test
// suites"). Each mode makes deliberate mistakes that only its setup can see, and passes when exactly those errors were
// reported: a setting the layer ignores, or a check it turned off, fails here instead of passing the game's smokes.
//   alamo_rhi_validation_probe sync  - overlapping writes with no barrier between them (recorded, never submitted)
//   alamo_rhi_validation_probe gpu   - a shader writes past its descriptor's range, but inside the buffer behind it
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/core/log.hpp"
#include "alamo/rhi/rhi.hpp"
#include "alamo/test/support.hpp"
#include "cs_main.h"

using namespace alamo;
using namespace alamo::rhi;

using ::alamo::test::g_fail;

namespace {

VkCommandPool create_pool(Context& ctx) {
    auto pci = vk_struct<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
    pci.queueFamilyIndex = ctx.graphics().family;
    VkCommandPool pool = VK_NULL_HANDLE;
    CHECK(ctx.vkd().vkCreateCommandPool(ctx.device(), &pci, nullptr, &pool) == VK_SUCCESS);
    return pool;
}

VkCommandBuffer begin_commands(Context& ctx, VkCommandPool pool) {
    auto ai = vk_struct<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
    ai.commandPool = pool;
    ai.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    CHECK(ctx.vkd().vkAllocateCommandBuffers(ctx.device(), &ai, &cmd) == VK_SUCCESS);
    const auto bi = vk_struct<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    CHECK(ctx.vkd().vkBeginCommandBuffer(cmd, &bi) == VK_SUCCESS);
    return cmd;
}

// A dispatch of cs_main, which writes 64 uints to a buffer of that size through a descriptor of `range` bytes.
struct ComputeWrite {
    static constexpr VkDeviceSize kBytes = 64 * 4;

    ComputeWrite(Context& c, VkDeviceSize range) : ctx(c) {
        const VkDescriptorSetLayoutBinding b{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        auto lci = vk_struct<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
        lci.bindingCount = 1;
        lci.pBindings = &b;
        CHECK(ctx.vkd().vkCreateDescriptorSetLayout(ctx.device(), &lci, nullptr, &set_layout) == VK_SUCCESS);
        layout = create_pipeline_layout(ctx, {&set_layout, 1}, 0, 0);
        CHECK(cache.init(ctx));
        const std::vector<uint32_t> cs = spirv_from_bytes({g_cs_main, sizeof(g_cs_main)});
        ComputePipelineDesc cd;
        cd.cs_spirv = cs;
        cd.entry = "cs_main";
        cd.layout = layout;
        cd.name = "validation probe";
        pipeline = cache.create_compute(cd);
        CHECK(pipeline != VK_NULL_HANDLE);
        CHECK(alloc.init(ctx));
        CHECK(alloc.create_buffer(kBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                  MemoryUsage::GpuOnly, buffer));
        CHECK(descriptors.init(ctx));
        set = descriptors.allocate(set_layout);
        CHECK(set != VK_NULL_HANDLE);
        if (g_fail) return;
        const VkDescriptorBufferInfo bi{buffer.handle, 0, range};
        auto w = vk_struct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
        w.dstSet = set;
        w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        w.pBufferInfo = &bi;
        ctx.vkd().vkUpdateDescriptorSets(ctx.device(), 1, &w, 0, nullptr);
    }
    ~ComputeWrite() {
        ctx.vkd().vkDestroyPipeline(ctx.device(), pipeline, nullptr);
        ctx.vkd().vkDestroyPipelineLayout(ctx.device(), layout, nullptr);
        ctx.vkd().vkDestroyDescriptorSetLayout(ctx.device(), set_layout, nullptr);
    }
    ComputeWrite(const ComputeWrite&) = delete;
    ComputeWrite& operator=(const ComputeWrite&) = delete;

    void record(VkCommandBuffer cmd) const {
        ctx.vkd().vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        ctx.vkd().vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr);
        ctx.vkd().vkCmdDispatch(cmd, 1, 1, 1);
    }

    Context& ctx;
    PipelineCache cache;
    Allocator alloc;
    DescriptorAllocator descriptors;
    Buffer buffer;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;
};

// One missing barrier between two transfer writes, one between a transfer write and a shader write: the layer has a
// setting of its own for what shaders access.
void missing_barrier(Context& ctx) {
    const DeviceFns& fn = ctx.vkd();
    ComputeWrite write(ctx, ComputeWrite::kBytes);
    const VkCommandPool pool = create_pool(ctx);
    if (g_fail) return;
    const VkCommandBuffer cmd = begin_commands(ctx, pool);
    fn.vkCmdFillBuffer(cmd, write.buffer.handle, 0, ComputeWrite::kBytes, 1);
    CHECK(ctx.validation_errors() == 0);
    fn.vkCmdFillBuffer(cmd, write.buffer.handle, 0, ComputeWrite::kBytes, 2);
    CHECK(ctx.validation_errors() == 1);
    write.record(cmd);
    CHECK(ctx.validation_errors() == 2);
    CHECK(fn.vkEndCommandBuffer(cmd) == VK_SUCCESS);
    fn.vkDestroyCommandPool(ctx.device(), pool, nullptr);
}

// The descriptor covers 63 of the 64 uints: one error per dispatch, and the write reaches nothing else.
void write_past_descriptor(Context& ctx) {
    const DeviceFns& fn = ctx.vkd();
    ComputeWrite write(ctx, ComputeWrite::kBytes - 4);
    const VkCommandPool pool = create_pool(ctx);
    TimelineSemaphore done;
    CHECK(done.init(ctx));
    if (g_fail) return;
    // Each waits for its fence and frees the command buffer at once. Without the idle in Queue::submit the layer loses
    // some of the errors: a race, so one report would prove nothing.
    constexpr uint32_t kSubmits = 20;
    for (uint32_t i = 0; i < kSubmits; ++i) CHECK(ctx.immediate_submit([&](VkCommandBuffer cmd) { write.record(cmd); }));
    CHECK(ctx.validation_errors() == kSubmits);

    // The same without the idle until an error is lost, to notice a layer that no longer loses any.
    Queue queue = ctx.graphics();
    queue.idle_after_submit = false;
    constexpr uint32_t kRounds = 500;
    bool lost = false;
    uint32_t round = 0;
    while (!lost && round < kRounds && !g_fail) {
        ++round;
        const uint32_t before = ctx.validation_errors();
        auto ci = vk_struct<VkCommandBufferSubmitInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO);
        ci.commandBuffer = begin_commands(ctx, pool);
        write.record(ci.commandBuffer);
        CHECK(fn.vkEndCommandBuffer(ci.commandBuffer) == VK_SUCCESS);
        const VkSemaphoreSubmitInfo signal = semaphore_info(done.handle(), round, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
        auto si = vk_struct<VkSubmitInfo2>(VK_STRUCTURE_TYPE_SUBMIT_INFO_2);
        si.commandBufferInfoCount = 1;
        si.pCommandBufferInfos = &ci;
        si.signalSemaphoreInfoCount = 1;
        si.pSignalSemaphoreInfos = &signal;
        CHECK(queue.submit({&si, 1}) == VK_SUCCESS);
        CHECK(done.wait(round));
        fn.vkFreeCommandBuffers(ctx.device(), pool, 1, &ci.commandBuffer);
        CHECK(ctx.wait_idle() == VK_SUCCESS);
        lost = ctx.validation_errors() == before;
    }
    std::printf("without the idle: %s after %u submits\n", lost ? "an error lost" : "no error lost", round);
    if (!lost && round == kRounds) std::printf("FAIL: the layer no longer loses errors here: is Queue::idle_after_submit still needed?\n");
    CHECK(lost);
    fn.vkDestroyCommandPool(ctx.device(), pool, nullptr);

    // The layer's setup warnings share one id. Only its fixed notice is left out of the count.
    const uint32_t warnings = ctx.validation_warnings();
    ctx.on_debug_message(VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT, VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT,
                         "MessageID = 0x24b5c69f | probe: a check was turned off. [Disabling gpuav_descriptor_checks]");
    CHECK(ctx.validation_warnings() == warnings + 1);
}

int run(void (*mistake)(Context&), std::string_view expected) {
    // The game's device (game_main.cpp), headless: the layer turns checks off when the device lacks a feature they use.
    ContextDesc desc;
    desc.validation = Validation::Required;
    desc.upscaler_features = true;
    uint32_t expected_errors = 0, other = 0;
    log::set_sink([&](log::Level level, std::string_view channel, std::string_view message) {
        std::printf("[%.*s] %.*s\n", static_cast<int>(channel.size()), channel.data(), static_cast<int>(message.size()), message.data());
        if (channel != "vk" || level < log::Level::Warn || message.find("probe:") != message.npos) return;
        ++(level == log::Level::Error && message.find(expected) != message.npos ? expected_errors : other);
    });
    Context ctx;
    if (!ctx.init(desc)) {
        std::printf("FAIL: no Vulkan 1.3 device with the validation layer\n");
        return 1;
    }
    mistake(ctx);
    const ShutdownReport report = report_shutdown(ctx);
    log::set_sink(nullptr);
    if (expected_errors == 0)
        std::printf("FAIL: \"%.*s\" was not reported: this validation setup is not active\n", static_cast<int>(expected.size()), expected.data());
    CHECK(expected_errors > 0);
    CHECK(other == 0);
    CHECK(!report.clean());  // what fails a smoke run
    return g_fail ? 1 : 0;
}

}  // namespace

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "";
    if (mode == "sync") return run(missing_barrier, "SYNC-HAZARD-WRITE-AFTER-WRITE");
    if (mode == "gpu") return run(write_past_descriptor, "access out of bounds");
    std::fprintf(stderr, "usage: alamo_rhi_validation_probe sync|gpu\n");
    return 2;
}
