// alamo_rhi tests (no framework; non-zero exit on failure).
//   alamo_rhi_tests cpu  - format tables, ring allocator, sampler keys, queue-family choice, cache header
//   alamo_rhi_tests gpu  - headless device: memory wrapper, uploads (transfer queue + single queue,
//                          multi-threaded), offscreen clear + triangle + textured draws read back,
//                          frame ring pacing, pipeline cache round trip. Prints SKIP and exits 0
//                          when no Vulkan 1.3 device exists. When VK_LAYER_PATH holds the Khronos
//                          validation layer it is required, and any validation message fails the run.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "alamo/core/file_provider.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/core/log.hpp"
#include "alamo/rhi/rhi.hpp"
#include "alamo/test/support.hpp"

#ifdef ALAMO_RHI_HAVE_SHADERS
#include "bl_ps.h"
#include "cs_main.h"
#include "cube_ps.h"
#include "vol_ps.h"
#include "discard_ps.h"
#include "fs_ps.h"
#include "fs_vs.h"
#include "tri_ps.h"
#include "tri_vs.h"
#endif

// <windows.h> has a CopyImage of its own, so only what the tests need of it.
extern "C" __declspec(dllimport) int __stdcall SetWindowPos(void* hwnd, void* after, int x, int y, int cx, int cy, unsigned flags);

using namespace alamo;
using namespace alamo::rhi;

using ::alamo::test::g_fail;

namespace {

// =============================================================================================
// CPU tests
// =============================================================================================

void test_formats() {
    CHECK(format_info(Format::BC1).bytes_per_block == 8);
    CHECK(format_info(Format::BC3).bytes_per_block == 16);
    CHECK(to_vk(Format::BC1) == VK_FORMAT_BC1_RGBA_UNORM_BLOCK);
    CHECK(to_vk(Format::BC2) == VK_FORMAT_BC2_UNORM_BLOCK);
    CHECK(to_vk(Format::BC3) == VK_FORMAT_BC3_UNORM_BLOCK);
    CHECK(to_vk(Format::BGRA8) == VK_FORMAT_B8G8R8A8_UNORM);
    CHECK(to_vk(Format::R8G8) == VK_FORMAT_R8G8_UNORM);
    CHECK(to_vk(static_cast<Format>(200)) == VK_FORMAT_UNDEFINED);
    for (uint32_t i = 1; i < static_cast<uint32_t>(Format::Count); ++i)
        CHECK(from_vk(to_vk(static_cast<Format>(i))) == static_cast<Format>(i));
    CHECK(from_vk(VK_FORMAT_R64_SFLOAT) == Format::Undefined);

    CHECK(subresource_size(Format::BC1, 4, 4) == 8);
    CHECK(subresource_size(Format::BC1, 8, 8) == 32);
    CHECK(subresource_size(Format::BC1, 2, 2) == 8);   // partial block still costs a block
    CHECK(subresource_size(Format::BC1, 1, 1) == 8);
    CHECK(subresource_size(Format::BC3, 5, 9) == 2 * 3 * 16);
    CHECK(subresource_size(Format::RGBA8, 3, 5) == 60);
    CHECK(subresource_size(Format::RGBA32F, 3, 5) == 240 && to_vk(Format::RGBA32F) == VK_FORMAT_R32G32B32A32_SFLOAT);
    CHECK(subresource_size(Format::RG32F, 2, 2) == 32 && to_vk(Format::RG32F) == VK_FORMAT_R32G32_SFLOAT);
    CHECK(subresource_size(Format::RGBA16F, 2, 2) == 32);
    CHECK(subresource_size(Format::R16F, 3, 2) == 12 && to_vk(Format::R16F) == VK_FORMAT_R16_SFLOAT);
    CHECK(subresource_size(Format::RG16F, 3, 2) == 24 && to_vk(Format::RG16F) == VK_FORMAT_R16G16_SFLOAT);
    CHECK(subresource_size(Format::B4G4R4A4, 3, 3) == 18 && to_vk(Format::B4G4R4A4) == VK_FORMAT_B4G4R4A4_UNORM_PACK16);
    CHECK(to_vk(Format::R4G4B4A4) == VK_FORMAT_R4G4B4A4_UNORM_PACK16 && subresource_size(Format::R4G4B4A4, 2, 1) == 4);
    CHECK(volume_mip_size(Format::RGBA8, 4, 4, 4, 0) == 256 && volume_mip_size(Format::RGBA8, 4, 4, 4, 1) == 32);
    CHECK(volume_chain_size(Format::RGBA8, 4, 4, 4, 3) == 256 + 32 + 4);
    CHECK(volume_chain_size(Format::BC1, 8, 8, 2, 2) == 2 * 32 + 8);
    CHECK(max_mip_count_3d(4, 4, 64) == 7 && max_mip_count_3d(16, 2, 1) == 5);
    CHECK(subresource_size(Format::R8, 7, 3) == 21);
    CHECK(row_pitch(Format::R8G8, 7) == 14);
    CHECK(row_pitch(Format::BC2, 9) == 3 * 16);
    CHECK(block_rows(Format::BC1, 9) == 3);
    CHECK(block_rows(Format::RGBA8, 9) == 9);

    CHECK(max_mip_count(1, 1) == 1);
    CHECK(max_mip_count(256, 128) == 9);
    CHECK(max_mip_count(300, 7) == 9);
    CHECK(mip_extent(5, 1) == 2);
    CHECK(mip_extent(1, 3) == 1);
    CHECK(mip_extent(1024, 40) == 1);

    // 256x256 BC1 full chain: 32768 + 8192 + 2048 + 512 + 128 + 32 + 8 + 8 + 8 = 43704
    CHECK(mip_chain_size(Format::BC1, 256, 256, 9) == 43704);
    CHECK(mip_chain_size(Format::RGBA8, 4, 4, 3) == 64 + 16 + 4);
    CHECK(mip_chain_size(Format::RGBA8, 4, 4, 3, 6) == 6 * 84);

    CHECK(aspect_mask(Format::D24S8) == (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT));
    CHECK(aspect_mask(Format::D32F) == VK_IMAGE_ASPECT_DEPTH_BIT);
    CHECK(aspect_mask(Format::RGBA8) == VK_IMAGE_ASPECT_COLOR_BIT);
    CHECK(align_up(13, 16) == 16 && align_up(32, 16) == 32 && align_up(0, 256) == 0);

    // Swizzles for the D3D9 single/dual-channel formats.
    const VkComponentMapping l8 = component_mapping(Swizzle::RRR1);
    CHECK(l8.r == VK_COMPONENT_SWIZZLE_R && l8.g == VK_COMPONENT_SWIZZLE_R && l8.b == VK_COMPONENT_SWIZZLE_R &&
          l8.a == VK_COMPONENT_SWIZZLE_ONE);
    const VkComponentMapping al = component_mapping(Swizzle::RRRG);
    CHECK(al.r == VK_COMPONENT_SWIZZLE_R && al.b == VK_COMPONENT_SWIZZLE_R && al.a == VK_COMPONENT_SWIZZLE_G);
    const VkComponentMapping a8 = component_mapping(Swizzle::A8);
    CHECK(a8.r == VK_COMPONENT_SWIZZLE_ZERO && a8.g == VK_COMPONENT_SWIZZLE_ZERO && a8.a == VK_COMPONENT_SWIZZLE_R);
    const VkComponentMapping x8 = component_mapping(Swizzle::X8);
    CHECK(x8.r == VK_COMPONENT_SWIZZLE_IDENTITY && x8.a == VK_COMPONENT_SWIZZLE_ONE);
    const VkComponentMapping a4 = component_mapping(Swizzle::ARGB4_IN_BGRA4);
    CHECK(a4.r == VK_COMPONENT_SWIZZLE_G && a4.g == VK_COMPONENT_SWIZZLE_R && a4.b == VK_COMPONENT_SWIZZLE_A &&
          a4.a == VK_COMPONENT_SWIZZLE_B);
    const VkComponentMapping id = component_mapping(Swizzle::Identity);
    CHECK(id.r == VK_COMPONENT_SWIZZLE_IDENTITY && id.a == VK_COMPONENT_SWIZZLE_IDENTITY);

    // D3D9 depth bias -> Vulkan constant factor (units of r).
    const DepthBias d24 = depth_bias_from_d3d9(-0.0001f, 1.5f, Format::D24S8);
    CHECK(d24.constant_factor == -0.0001f * 16777216.0f && d24.slope_factor == 1.5f && d24.clamp == 0.0f);
    CHECK(depth_bias_from_d3d9(1.0f / 65536.0f, 0, Format::D16).constant_factor == 1.0f);
    CHECK(depth_bias_from_d3d9(1.0f / 16777216.0f, 0, Format::D32F).constant_factor == 1.0f);
    CHECK(depth_bias_from_d3d9(0, 0, Format::D32FS8).constant_factor == 0.0f);
}

// VK_EXT_depth_bias_control: which unit a device's features give, and what is recorded with and without the command.
void test_depth_bias_unit() {
    VkPhysicalDeviceDepthBiasControlFeaturesEXT f{};
    f.floatRepresentation = f.leastRepresentableValueForceUnormRepresentation = f.depthBiasExact = VK_TRUE;
    CHECK(pick_depth_bias_unit(f).representation == VK_DEPTH_BIAS_REPRESENTATION_LEAST_REPRESENTABLE_VALUE_FORMAT_EXT);
    CHECK(!pick_depth_bias_unit(f).exact);  // depthBiasControl itself is off
    f.depthBiasControl = VK_TRUE;
    const DepthBiasUnit as_float = pick_depth_bias_unit(f);
    CHECK(as_float.representation == VK_DEPTH_BIAS_REPRESENTATION_FLOAT_EXT && as_float.exact);
    f.floatRepresentation = f.depthBiasExact = VK_FALSE;
    const DepthBiasUnit as_unorm = pick_depth_bias_unit(f);
    CHECK(as_unorm.representation == VK_DEPTH_BIAS_REPRESENTATION_LEAST_REPRESENTABLE_VALUE_FORCE_UNORM_EXT && !as_unorm.exact);
    f.leastRepresentableValueForceUnormRepresentation = VK_FALSE;
    CHECK(pick_depth_bias_unit(f).representation == VK_DEPTH_BIAS_REPRESENTATION_LEAST_REPRESENTABLE_VALUE_FORMAT_EXT);

    for (const Format format : {Format::D16, Format::D24S8, Format::D32FS8})
        CHECK(depth_bias_from_d3d9(-0.0001f, 1.5f, format, as_float).constant_factor == -0.0001f);
    CHECK(depth_bias_from_d3d9(-0.0001f, 1.5f, Format::D32FS8, as_unorm).constant_factor == -0.0001f * 16777216.0f);

    struct Recorded {
        int plain = 0, extended = 0;
        float constant = 0, slope = 0;
        DepthBiasUnit unit;
    };
    static Recorded rec;
    DeviceFns fn;
    fn.vkCmdSetDepthBias = [](VkCommandBuffer, float constant, float, float slope) {
        ++rec.plain;
        rec.constant = constant;
        rec.slope = slope;
    };
    rec = {};
    cmd_set_d3d9_depth_bias(fn, VK_NULL_HANDLE, 0.5f, 2.0f, Format::D16, as_float);  // the plain command has no such unit
    CHECK(rec.plain == 1 && rec.constant == 32768.0f && rec.slope == 2.0f);
    fn.vkCmdSetDepthBias2EXT = [](VkCommandBuffer, const VkDepthBiasInfoEXT* info) {
        ++rec.extended;
        rec.constant = info->depthBiasConstantFactor;
        rec.slope = info->depthBiasSlopeFactor;
        const auto* unit = static_cast<const VkDepthBiasRepresentationInfoEXT*>(info->pNext);
        CHECK(unit && unit->sType == VK_STRUCTURE_TYPE_DEPTH_BIAS_REPRESENTATION_INFO_EXT);
        if (unit) rec.unit = {unit->depthBiasRepresentation, unit->depthBiasExact == VK_TRUE};
    };
    rec = {};
    cmd_set_d3d9_depth_bias(fn, VK_NULL_HANDLE, 0.5f, 2.0f, Format::D16, as_float);
    CHECK(rec.plain == 0 && rec.extended == 1 && rec.constant == 0.5f && rec.slope == 2.0f);
    CHECK(rec.unit.representation == VK_DEPTH_BIAS_REPRESENTATION_FLOAT_EXT && rec.unit.exact);
}

void test_ring() {
    RingAllocator r(100);
    auto a = r.allocate(40);
    CHECK(a && *a == 0);
    const uint64_t m1 = r.marker();
    auto b = r.allocate(40);
    CHECK(b && *b == 40);
    const uint64_t m2 = r.marker();
    CHECK(!r.allocate(30));  // only 20 left
    CHECK(r.used() == 80);
    r.retire(m1);
    CHECK(r.used() == 40);
    auto c = r.allocate(30);  // does not fit in [80,100): wraps to 0, tail gap counts as used
    CHECK(c && *c == 0);
    CHECK(r.used() == 40 + 20 + 30);
    CHECK(!r.allocate(20));
    r.retire(m2);
    auto d = r.allocate(16, 16);  // phys 30 -> aligned 32
    CHECK(d && *d == 32);
    CHECK(!r.allocate(101));
    r.retire(r.marker());
    CHECK(r.empty());
    // Full-capacity allocation after draining.
    RingAllocator full(64);
    CHECK(full.allocate(64) && full.used() == 64);
    CHECK(!full.allocate(1));
    full.retire(full.marker());
    CHECK(full.allocate(64));

    // Empty ring with the head mid-ring: a large request restarts at 0 instead of failing.
    RingAllocator e(100);
    CHECK(e.allocate(60));
    e.retire(e.marker());
    auto big = e.allocate(80);
    CHECK(big && *big == 0 && e.used() == 80);
    const uint64_t mk = e.marker();
    CHECK(mk > 60);  // positions stay monotonic
    e.retire(mk);
    CHECK(e.empty());
    // Randomized FIFO check: live regions never overlap.
    RingAllocator q(1000);
    struct Live {
        uint64_t off, size, marker;
    };
    std::vector<Live> live;
    uint64_t seed = 12345;
    for (int i = 0; i < 5000; ++i) {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        const uint64_t size = 1 + (seed >> 33) % 200;
        const uint64_t align = 1ull << ((seed >> 20) % 5);
        if (auto o = q.allocate(size, align)) {
            CHECK(*o % align == 0 && *o + size <= 1000);
            for (const Live& l : live) CHECK(*o + size <= l.off || l.off + l.size <= *o);
            live.push_back({*o, size, q.marker()});
        } else {
            CHECK(!live.empty() || size > 1000);
            const size_t n = std::max<size_t>(1, live.size() / 2);
            q.retire(live[n - 1].marker);
            live.erase(live.begin(), live.begin() + static_cast<std::ptrdiff_t>(n));
        }
    }
}

void test_sampler_keys() {
    SamplerKey a;
    SamplerKey b;
    CHECK(a == b && a.hash() == b.hash());
    b.lod_bias = 0.5f;
    CHECK(!(a == b));
    SamplerKey c = b;
    c.lod_bias = 0.5001f;  // quantized to 1/256
    CHECK(b == c);
    SamplerKey an0, an1;
    an0.max_anisotropy = 0;
    an1.max_anisotropy = 1;
    CHECK(an0 == an1);  // both "off"
    SamplerKey cmp_off;
    cmp_off.compare_op = VK_COMPARE_OP_GREATER;  // ignored while compare is disabled
    CHECK(cmp_off == SamplerKey{});
    CHECK(SamplerKey::point_clamp().pack() != SamplerKey::linear_clamp().pack());
    CHECK(SamplerKey::point_wrap().pack() != SamplerKey::linear_wrap().pack());

    // Round trip of every field.
    SamplerKey k;
    k.min_filter = VK_FILTER_NEAREST;
    k.mag_filter = VK_FILTER_LINEAR;
    k.mip_mode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    k.address_u = VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    k.address_v = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    k.address_w = VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
    k.max_anisotropy = 8;
    k.compare_enable = true;
    k.compare_op = VK_COMPARE_OP_GREATER_OR_EQUAL;
    k.border = VK_BORDER_COLOR_INT_OPAQUE_WHITE;
    k.lod_bias = -1.25f;
    k.min_lod = 2.0f;
    k.max_lod = 7.5f;
    const SamplerKey u = SamplerKey::unpack(k.pack());
    CHECK(u.min_filter == k.min_filter && u.mag_filter == k.mag_filter && u.mip_mode == k.mip_mode);
    CHECK(u.address_u == k.address_u && u.address_v == k.address_v && u.address_w == k.address_w);
    CHECK(u.max_anisotropy == 8 && u.compare_enable && u.compare_op == k.compare_op && u.border == k.border);
    CHECK(u.lod_bias == -1.25f && u.min_lod == 2.0f && u.max_lod == 7.5f);
    CHECK(u.pack() == k.pack());
    CHECK(SamplerKey::unpack(SamplerKey{}.pack()).max_lod == VK_LOD_CLAMP_NONE);

    // Distinct states -> distinct packs and (here) distinct hashes.
    std::set<uint64_t> packs, hashes;
    for (int f = 0; f < 2; ++f)
        for (int m = 0; m < 2; ++m)
            for (int au = 0; au < 5; ++au)
                for (int av = 0; av < 5; ++av)
                    for (int an = 0; an <= 16; an += 4)
                        for (int lb = -2; lb <= 2; ++lb) {
                            SamplerKey s;
                            s.min_filter = s.mag_filter = f ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
                            s.mip_mode = m ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
                            s.address_u = static_cast<VkSamplerAddressMode>(au);
                            s.address_v = static_cast<VkSamplerAddressMode>(av);
                            s.max_anisotropy = static_cast<uint8_t>(an);
                            s.lod_bias = static_cast<float>(lb) * 0.25f;
                            packs.insert(s.pack());
                            hashes.insert(s.hash());
                        }
    CHECK(packs.size() == 2u * 2 * 5 * 5 * 5 * 5);
    CHECK(hashes.size() == packs.size());
}

VkQueueFamilyProperties fam(VkQueueFlags flags, uint32_t count = 1, VkExtent3D gran = {1, 1, 1}) {
    VkQueueFamilyProperties p{};
    p.queueFlags = flags;
    p.queueCount = count;
    p.minImageTransferGranularity = gran;
    return p;
}

void test_queue_selection() {
    constexpr VkQueueFlags G = VK_QUEUE_GRAPHICS_BIT, C = VK_QUEUE_COMPUTE_BIT, T = VK_QUEUE_TRANSFER_BIT;
    {  // AMD-like: universal, async compute (not used), SDMA
        const VkQueueFamilyProperties f[] = {fam(G | C | T), fam(C | T, 4), fam(T, 2)};
        const QueueFamilies q = select_queue_families(f, {});
        CHECK(q.graphics == 0 && q.transfer == 2);
        const QueueFamilies q2 = select_queue_families(f, {}, false);
        CHECK(q2.graphics == 0 && q2.transfer == 0);
    }
    {  // single universal family
        const VkQueueFamilyProperties f[] = {fam(G | C | T, 16)};
        const QueueFamilies q = select_queue_families(f, {});
        CHECK(q.graphics == 0 && q.transfer == 0);
    }
    {  // transfer family with coarse granularity is not used; graphics-only family loses to universal
        const VkQueueFamilyProperties f[] = {fam(G | T), fam(G | C | T), fam(T, 1, {8, 8, 1})};
        const QueueFamilies q = select_queue_families(f, {});
        CHECK(q.graphics == 1 && q.transfer == 1);
    }
    {  // presentation restricts the graphics family
        const VkQueueFamilyProperties f[] = {fam(G | C | T), fam(G | C | T)};
        const bool present[] = {false, true};
        CHECK(select_queue_families(f, present).graphics == 1);
        const bool none[] = {false, false};
        CHECK(!select_queue_families(f, none).valid());
    }
    {  // no graphics at all
        const VkQueueFamilyProperties f[] = {fam(C | T)};
        CHECK(!select_queue_families(f, {}).valid());
    }
}

void test_cache_header() {
    uint8_t uuid[VK_UUID_SIZE];
    for (uint32_t i = 0; i < VK_UUID_SIZE; ++i) uuid[i] = static_cast<uint8_t>(i * 7 + 1);
    std::vector<uint8_t> blob(64, 0);
    auto put = [&](size_t off, uint32_t v) {
        for (int i = 0; i < 4; ++i) blob[off + static_cast<size_t>(i)] = static_cast<uint8_t>(v >> (8 * i));
    };
    put(0, 32);
    put(4, VK_PIPELINE_CACHE_HEADER_VERSION_ONE);
    put(8, 0x1002);
    put(12, 0x7550);
    std::memcpy(blob.data() + 16, uuid, VK_UUID_SIZE);
    CHECK(pipeline_cache_header_matches(blob, 0x1002, 0x7550, uuid));
    CHECK(!pipeline_cache_header_matches(blob, 0x10DE, 0x7550, uuid));
    CHECK(!pipeline_cache_header_matches(blob, 0x1002, 0x7551, uuid));
    uint8_t other[VK_UUID_SIZE] = {};
    CHECK(!pipeline_cache_header_matches(blob, 0x1002, 0x7550, other));
    CHECK(!pipeline_cache_header_matches(std::span<const uint8_t>(blob.data(), 20), 0x1002, 0x7550, uuid));
    put(0, 200);  // header larger than blob
    CHECK(!pipeline_cache_header_matches(blob, 0x1002, 0x7550, uuid));
}

// On-disk pipeline cache wrapper: length + checksum around the driver blob.
void test_cache_file_wrap() {
    std::vector<uint8_t> blob(300);
    for (size_t i = 0; i < blob.size(); ++i) blob[i] = static_cast<uint8_t>(i * 13 + 5);
    const std::vector<uint8_t> file = pipeline_cache_wrap(blob);
    CHECK(file.size() == blob.size() + kPipelineCacheFileHeader);
    std::span<const uint8_t> out;
    CHECK(pipeline_cache_unwrap(file, out));
    CHECK(out.size() == blob.size() && std::memcmp(out.data(), blob.data(), blob.size()) == 0);
    // Truncated anywhere (header or body), trailing garbage, flipped body/header bytes: rejected.
    for (size_t n : {size_t{0}, size_t{3}, kPipelineCacheFileHeader - 1, kPipelineCacheFileHeader, file.size() - 1}) {
        std::span<const uint8_t> o2;
        CHECK(!pipeline_cache_unwrap(std::span<const uint8_t>(file.data(), n), o2));
        CHECK(o2.empty());
    }
    std::vector<uint8_t> longer = file;
    longer.push_back(0);
    CHECK(!pipeline_cache_unwrap(longer, out));
    for (size_t pos : {size_t{0}, size_t{5}, size_t{9}, size_t{17}, kPipelineCacheFileHeader + 100}) {
        std::vector<uint8_t> bad = file;
        bad[pos] ^= 0x40;
        std::span<const uint8_t> o3;
        CHECK(!pipeline_cache_unwrap(bad, o3));
    }
    // A size field that would overflow size arithmetic is rejected, not wrapped.
    std::vector<uint8_t> huge = file;
    for (size_t i = 8; i < 16; ++i) huge[i] = 0xFF;
    CHECK(!pipeline_cache_unwrap(huge, out));
    // An empty driver blob round-trips.
    const std::vector<uint8_t> empty = pipeline_cache_wrap({});
    std::span<const uint8_t> e;
    CHECK(pipeline_cache_unwrap(empty, e) && e.empty());
}

// Deferred slot reuse: a released slot only comes back after collect() sees its retire value.
void test_bindless_slots() {
    BindlessSlotAllocator a;
    a.init(5, 1);  // slot 0 reserved (white)
    CHECK(a.capacity() == 5 && a.available() == 4 && a.high_water() == 1 && a.live() == 0);
    CHECK(a.allocate() == 1 && a.allocate() == 2 && a.allocate() == 3 && a.allocate() == 4);
    CHECK(a.allocate() == kInvalidBindlessSlot);  // exhausted
    CHECK(a.live() == 4 && a.available() == 0 && a.high_water() == 5);
    std::printf("  (4 bindless release errors are expected next)\n");
    std::fflush(stdout);
    CHECK(!a.release(0, 1));  // reserved
    CHECK(!a.release(9, 1));  // out of range
    CHECK(a.release(2, 10));  // in use by frames up to 10
    CHECK(!a.release(2, 10));  // double release
    CHECK(a.pending() == 1 && a.live() == 3);
    CHECK(a.allocate() == kInvalidBindlessSlot);  // pending slots are not reusable: still exhausted
    CHECK(a.collect(9) == 0 && a.allocate() == kInvalidBindlessSlot);
    CHECK(a.release(4, 11));
    CHECK(a.release(1, 10));
    std::vector<uint32_t> retired;
    CHECK(a.collect(10, &retired) == 2);
    CHECK(retired.size() == 2 && retired[0] == 2 && retired[1] == 1);  // release order
    CHECK(a.pending() == 1 && a.available() == 2);
    CHECK(a.allocate() == 2 && a.allocate() == 1 && a.allocate() == kInvalidBindlessSlot);
    CHECK(a.collect(11) == 1 && a.allocate() == 4);
    CHECK(a.live() == 4 && a.pending() == 0 && a.available() == 0);
    CHECK(!a.release(3 + 3, 0));  // out of range again (errors counted above: 0, 9, 2, 6)
    // Release before any frame (value 0) retires on the first collect.
    CHECK(a.release(3, 0) && a.collect(0) == 1 && a.allocate() == 3);
    // Retired slots are reused before fresh ones (oldest retirement first).
    BindlessSlotAllocator b;
    b.init(4, 0);
    CHECK(b.allocate() == 0 && b.allocate() == 1 && b.release(1, 1) && b.release(0, 1) && b.collect(1) == 2);
    CHECK(b.high_water() == 2 && b.available() == 4);
    CHECK(b.allocate() == 1 && b.allocate() == 0 && b.allocate() == 2 && b.allocate() == 3);
    CHECK(b.allocate() == kInvalidBindlessSlot && b.high_water() == 4);
    BindlessSlotAllocator empty;
    CHECK(empty.allocate() == kInvalidBindlessSlot && empty.collect(100) == 0);
}

// Steady streaming (1 release + 1 allocate per frame, 2 frames in flight) for 1e6 frames: storage
// and the high-water mark stay bounded by the live + pending peak, never creeping to capacity.
void test_bindless_slots_long_run() {
    constexpr uint32_t kCapacity = 64, kReserved = 1, kLive = 5, kInFlight = 2;
    BindlessSlotAllocator a;
    a.init(kCapacity, kReserved);
    std::vector<uint32_t> live;  // FIFO of live slots
    for (uint32_t i = 0; i < kLive; ++i) live.push_back(a.allocate());
    const size_t bytes0 = a.storage_bytes();
    bool ok = true;
    size_t head = 0;
    for (uint64_t frame = 1; frame <= 1000000 && ok; ++frame) {
        if (!a.release(live[head], frame)) ok = false;
        a.collect(frame > kInFlight ? frame - kInFlight : 0);
        const uint32_t s = a.allocate();
        if (s == kInvalidBindlessSlot || s < kReserved) ok = false;
        live[head] = s;
        head = (head + 1) % live.size();
        if (a.storage_bytes() != bytes0 || a.high_water() > kReserved + kLive + kInFlight) ok = false;
    }
    CHECK(ok);
    CHECK(a.storage_bytes() == bytes0 && bytes0 <= 2 * kCapacity * (1 + 4 + 16));
    CHECK(a.high_water() <= kReserved + kLive + kInFlight && a.live() == kLive && a.pending() <= kInFlight);
}

void test_surface_platforms() {
    CHECK(std::strcmp(platform_surface_extension(), "VK_KHR_win32_surface") == 0);
}

void test_surface_format() {
    constexpr VkColorSpaceKHR kSrgb = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, kHdr = VK_COLOR_SPACE_HDR10_ST2084_EXT;
    constexpr VkSurfaceFormatKHR rgba{VK_FORMAT_R8G8B8A8_UNORM, kSrgb}, bgra{VK_FORMAT_B8G8R8A8_UNORM, kSrgb},
        srgb{VK_FORMAT_B8G8R8A8_SRGB, kSrgb}, ten{VK_FORMAT_A2B10G10R10_UNORM_PACK32, kSrgb}, hdr{VK_FORMAT_A2B10G10R10_UNORM_PACK32, kHdr};
    const auto picks = [](std::initializer_list<VkSurfaceFormatKHR> offered, uint32_t bits, const VkSurfaceFormatKHR& want) {
        const VkSurfaceFormatKHR got = pick_surface_format({offered.begin(), offered.size()}, bits);
        CHECK(got.format == want.format && got.colorSpace == want.colorSpace);
    };
    for (const uint32_t bits : {0u, 10u, 12u}) picks({srgb, rgba, bgra, hdr, ten}, bits, ten);
    for (const uint32_t bits : {6u, 8u}) picks({srgb, rgba, ten, bgra}, bits, bgra);
    picks({srgb, hdr, bgra}, 10, bgra);  // 10 bits in another colour space is not the original's picture
    picks({srgb, rgba}, 10, rgba);
    picks({srgb, hdr}, 10, srgb);        // none of ours: the surface's first
    picks({ten}, 8, ten);
}

// Mouse state through the window procedure entry (hidden window; message ids from WinUser.h).
void test_window_mouse() {
    Window w;
    WindowDesc wd;
    wd.visible = false;
    wd.width = 320;
    wd.height = 200;
    CHECK(w.create(wd));
    if (!w.native_handle()) return;
    constexpr uint32_t kMove = 0x0200, kLDown = 0x0201, kLUp = 0x0202, kRDown = 0x0204, kRUp = 0x0205, kWheel = 0x020A;
    w.handle_message(kMove, 0, (40 & 0xFFFF) | (25 << 16));
    CHECK(w.mouse_x() == 40 && w.mouse_y() == 25);
    w.handle_message(kMove, 0, 0xFFFF | (7 << 16));  // x = -1 (outside, while captured)
    CHECK(w.mouse_x() == -1 && w.mouse_y() == 7);
    w.handle_message(kLDown, 1, 0);
    CHECK(w.mouse_down(MouseButton::Left) && w.mouse_pressed(MouseButton::Left) && !w.mouse_pressed(MouseButton::Left));
    w.handle_message(kRDown, 2, 0);
    w.handle_message(kLUp, 0, 0);
    CHECK(!w.mouse_down(MouseButton::Left) && w.mouse_released(MouseButton::Left) && w.mouse_down(MouseButton::Right));
    w.handle_message(kRUp, 0, 0);
    CHECK(!w.mouse_down(MouseButton::Right) && w.mouse_released(MouseButton::Right));
    w.handle_message(kWheel, static_cast<uintptr_t>(120u << 16), 0);
    w.handle_message(kWheel, static_cast<uintptr_t>(240u << 16), 0);
    w.handle_message(kWheel, static_cast<uintptr_t>(0xFF88u << 16), 0);  // -120
    CHECK(w.take_wheel() == 2.0f && w.take_wheel() == 0.0f);
    w.destroy();
}

// Integration fixes: WM_CHAR / WM_UNICHAR text input (UTF-16 pairs joined, lone surrogates dropped, UTF-8 view, cap).
void test_window_text() {
    Window w;  // handle_message needs no native window for text
    constexpr uint32_t kChar = 0x0102, kUniChar = 0x0109;
    for (const uint32_t u : {0x41u, 0xE9u, 0x08u, 0xD83Du, 0xDE00u, 0xDC00u /* lone low */, 0xD800u /* lone high */, 0x5Au})
        CHECK(w.handle_message(kChar, u, 0) == 0);
    CHECK(w.handle_message(kUniChar, 0xFFFF /* UNICODE_NOCHAR */, 0) == 1);
    CHECK(w.handle_message(kUniChar, 0x1F680, 0) == 0);
    const std::u32string t = w.take_text();
    CHECK(t == std::u32string({U'A', U'é', U'\b', U'\U0001F600', U'Z', U'\U0001F680'}));
    CHECK(w.take_text().empty());
    w.handle_message(kChar, 0x41, 0);
    w.handle_message(kChar, 0xE9, 0);
    w.handle_message(kChar, 0xD83D, 0);
    w.handle_message(kChar, 0xDE00, 0);
    CHECK(w.take_text_utf8() == "A\xC3\xA9\xF0\x9F\x98\x80");
    for (uint32_t i = 0; i < Window::kMaxTextPerFrame + 10; ++i) w.handle_message(kChar, 0x30u + (i % 10), 0);
    const std::u32string capped = w.take_text();
    CHECK(capped.size() == Window::kMaxTextPerFrame && capped.front() == U'0');  // the 10 oldest dropped
}

// [port] WM_ACTIVATEAPP (0x001C): app_active() follows it; take_activation_changed() reports each change once.
void test_window_activation() {
    Window w;
    constexpr uint32_t kActivateApp = 0x001C;
    CHECK(w.app_active() && !w.take_activation_changed());
    w.handle_message(kActivateApp, 0, 0);
    CHECK(!w.app_active() && w.take_activation_changed() && !w.take_activation_changed());
    w.handle_message(kActivateApp, 0, 0);  // no change
    CHECK(!w.app_active() && !w.take_activation_changed());
    w.handle_message(kActivateApp, 1, 0);
    CHECK(w.app_active() && w.take_activation_changed());
}

// #1962: the report of a lost device, from plain data.
void test_loss_report() {
    LossReport r;
    r.facts = {{"reason", "GPU device lost"}, {"screen", "battle"}};
    CHECK(format_loss_report(r) ==
          "reason: GPU device lost\nscreen: battle\n"
          "\nlast GPU pass begun and not ended: unknown, no breadcrumbs\n"
          "\nfault details (VK_EXT_device_fault): the extension was not available\n"
          "\nlast 0 log lines:\n");
    // The GPU stopped in frame 7's opaque pass; frame 8 waits behind it.
    r.frames = {{7, {{"frame", true, false, {}}, {"world", true, true, {}}, {"scene", true, false, {}}, {"scene.opaque", true, false, {"MESHGLOSS", "MESHBUMP"}}, {"hud", false, false, {}}}},
                {8, {{"frame", false, false, {}}}}};
    r.fault.status = DeviceFault::Status::Read;
    r.fault.description = "page fault";
    r.fault.addresses = {{"invalid read", 0x1000, 0x100}};
    r.fault.vendors = {{"shader engine", 2, 3}};
    r.fault.vendor_binary = {1};
    r.vendor_binary_file = "x_gpu.bin";
    r.log = {"[warn] vk: first", "[error] rhi: second"};
    CHECK(open_pass(r.frames).pass == &r.frames[0].passes[3]);
    CHECK(format_loss_report(r) ==
          "reason: GPU device lost\nscreen: battle\n"
          "\nlast GPU pass begun and not ended: scene.opaque (frame 7), or the pass recorded right after it\n"
          "effects it drew with: MESHGLOSS, MESHBUMP\n"
          "GPU passes of the frames in flight, oldest first:\n"
          "  frame 7: frame [OPEN], world, scene [OPEN], scene.opaque [OPEN], hud [not begun]\n"
          "  frame 8: not begun, 1 passes recorded\n"
          "\nfault details (VK_EXT_device_fault): page fault\n"
          "  address 0x0000000000001000 (precision 0x0000000000000100): invalid read\n"
          "  vendor code 0x0000000000000002, data 0x0000000000000003: shader engine\n"
          "  vendor binary: x_gpu.bin\n"
          "\nlast 2 log lines:\n  [warn] vk: first\n  [error] rhi: second\n");
    r.frames = {{7, {{"frame", true, true, {}}}}};
    CHECK(format_loss_report(r).find("not ended: none, every pass that began had ended\n") != std::string::npos);
}

int run_cpu() {
    test_window_mouse();
    test_window_activation();
    test_window_text();
    test_formats();
    test_depth_bias_unit();
    test_ring();
    test_sampler_keys();
    test_queue_selection();
    test_cache_header();
    test_cache_file_wrap();
    test_bindless_slots();
    test_bindless_slots_long_run();
    test_surface_platforms();
    test_surface_format();
    test_loss_report();
    if (g_fail) {
        std::printf("alamo_rhi_tests cpu: %d failure(s)\n", g_fail);
        return 1;
    }
    std::printf("alamo_rhi_tests cpu: OK\n");
    return 0;
}

// =============================================================================================
// GPU tests
// =============================================================================================

#ifdef ALAMO_RHI_HAVE_SHADERS

constexpr uint32_t kSize = 64;

struct Rgba {
    uint8_t r, g, b, a;
};
bool close_to(Rgba p, Rgba q) {
    auto d = [](uint8_t x, uint8_t y) { return x > y ? x - y : y - x; };
    return d(p.r, q.r) <= 2 && d(p.g, q.g) <= 2 && d(p.b, q.b) <= 2 && d(p.a, q.a) <= 2;
}

// Whether the driver lists a device extension, whatever the Context made of it.
bool driver_offers(const Context& ctx, const char* name) {
    uint32_t n = 0;
    ctx.vki().vkEnumerateDeviceExtensionProperties(ctx.physical_device(), nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> list(n);
    ctx.vki().vkEnumerateDeviceExtensionProperties(ctx.physical_device(), nullptr, &n, list.data());
    return std::any_of(list.begin(), list.end(), [&](const VkExtensionProperties& e) { return std::strcmp(e.extensionName, name) == 0; });
}

struct Gpu {
    Context ctx;
    Allocator alloc;
    StandardLayouts layouts;
    SamplerCache samplers;
    PipelineCache cache;
    DescriptorAllocator descriptors;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline tri = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
    Image target;
    Buffer readback;
    std::vector<uint32_t> tri_vs, tri_ps, fs_vs, fs_ps;

    Rgba pixel(uint32_t x, uint32_t y) const {
        const auto* p = static_cast<const uint8_t*>(readback.mapped()) + (static_cast<size_t>(y) * kSize + x) * 4;
        return {p[0], p[1], p[2], p[3]};
    }
};

void record_begin(Gpu& g, VkCommandBuffer cmd, float r, float gr, float b) {
    const DeviceFns& fn = g.ctx.vkd();
    cmd_barrier(fn, cmd, transition(g.target.handle, ImageState::Undefined, ImageState::ColorAttachment));
    auto ca = vk_struct<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
    ca.imageView = g.target.view;
    ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    ca.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    ca.clearValue.color = {{r, gr, b, 1.0f}};
    auto ri = vk_struct<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
    ri.renderArea = {{0, 0}, {kSize, kSize}};
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &ca;
    fn.vkCmdBeginRendering(cmd, &ri);
    const VkViewport vp{0, 0, static_cast<float>(kSize), static_cast<float>(kSize), 0, 1};
    const VkRect2D sc{{0, 0}, {kSize, kSize}};
    fn.vkCmdSetViewport(cmd, 0, 1, &vp);
    fn.vkCmdSetScissor(cmd, 0, 1, &sc);
}

void record_end_readback(Gpu& g, VkCommandBuffer cmd) {
    const DeviceFns& fn = g.ctx.vkd();
    fn.vkCmdEndRendering(cmd);
    cmd_barrier(fn, cmd, transition(g.target.handle, ImageState::ColorAttachment, ImageState::TransferSrc));
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {kSize, kSize, 1};
    fn.vkCmdCopyImageToBuffer(cmd, g.target.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g.readback.handle, 1, &copy);
    const VkMemoryBarrier2 mb = memory_barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                               VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
    cmd_barrier(fn, cmd, {}, {}, std::span<const VkMemoryBarrier2>(&mb, 1));
}

struct PushData {
    float color[4];
    float lod;
};

void record_triangle(Gpu& g, VkCommandBuffer cmd, const float color[4]) {
    const DeviceFns& fn = g.ctx.vkd();
    fn.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g.tri);
    PushData pd{{color[0], color[1], color[2], color[3]}, 0.0f};
    fn.vkCmdPushConstants(cmd, g.layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pd), &pd);
    fn.vkCmdDraw(cmd, 3, 1, 0, 0);
}

void record_textured(Gpu& g, VkCommandBuffer cmd, const Image& tex, float lod) {
    const DeviceFns& fn = g.ctx.vkd();
    VkDescriptorSet set = g.descriptors.allocate(g.layouts.textures());
    CHECK(set != VK_NULL_HANDLE);
    const TextureBinding tb{0, tex.view, g.samplers.get(SamplerKey::point_clamp())};
    write_textures(g.ctx, set, {&tb, 1});
    fn.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g.fs);
    fn.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g.layout, kSetTextures, 1, &set, 0, nullptr);
    PushData pd{{1, 1, 1, 1}, lod};
    fn.vkCmdPushConstants(cmd, g.layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pd), &pd);
    fn.vkCmdDraw(cmd, 3, 1, 0, 0);
}

// Draw the textured full-screen triangle at `lod` and read the target back (blocking).
bool draw_textured(Gpu& g, const Image& tex, float lod) {
    g.descriptors.reset();
    return g.ctx.immediate_submit([&](VkCommandBuffer cmd) {
        record_begin(g, cmd, 0, 0, 0);
        record_textured(g, cmd, tex, lod);
        record_end_readback(g, cmd);
    });
}

bool make_pipelines(Gpu& g) {
    g.tri_vs = spirv_from_bytes({g_tri_vs, sizeof(g_tri_vs)});
    g.tri_ps = spirv_from_bytes({g_tri_ps, sizeof(g_tri_ps)});
    g.fs_vs = spirv_from_bytes({g_fs_vs, sizeof(g_fs_vs)});
    g.fs_ps = spirv_from_bytes({g_fs_ps, sizeof(g_fs_ps)});
    g.layout = g.layouts.create_pipeline_layout(sizeof(PushData));
    if (!g.layout) return false;
    const VkFormat color = VK_FORMAT_R8G8B8A8_UNORM;
    GraphicsPipelineDesc d;
    d.vs_spirv = g.tri_vs;
    d.fs_spirv = g.tri_ps;
    d.vs_entry = "tri_vs";
    d.fs_entry = "tri_ps";
    d.raster.cull = VK_CULL_MODE_NONE;
    d.color_formats = {&color, 1};
    d.layout = g.layout;
    d.name = "test triangle";
    g.tri = g.cache.create_graphics(d);
    d.vs_spirv = g.fs_vs;
    d.fs_spirv = g.fs_ps;
    d.vs_entry = "fs_vs";
    d.fs_entry = "fs_ps";
    d.name = "test fullscreen";
    g.fs = g.cache.create_graphics(d);
    return g.tri && g.fs;
}

// #2078 Allocation, Buffer and Image own what they hold: they only move, a move empties the source, and an assignment, a
// create over a live object and the destructor each release exactly once. VMA's count is the proof, and the validation
// layer reports a second vkDestroy* or a view left behind.
template <class T>
constexpr bool kMoveOnly = !std::is_copy_constructible_v<T> && !std::is_copy_assignable_v<T> &&
                           std::is_nothrow_move_constructible_v<T> && std::is_nothrow_move_assignable_v<T>;
static_assert(kMoveOnly<Allocation> && kMoveOnly<Buffer> && kMoveOnly<Image>);
static_assert(std::is_trivially_copyable_v<BufferRef> && std::is_trivially_copyable_v<ImageRef>);

void test_ownership(Gpu& g) {
    const uint64_t before = g.alloc.stats().allocation_count;
    const auto live = [&] { return g.alloc.stats().allocation_count - before; };
    const auto buffer = [&](Buffer& out) {
        CHECK(g.alloc.create_buffer(256, VK_BUFFER_USAGE_TRANSFER_DST_BIT, MemoryUsage::Upload, out));
    };
    {
        Buffer a, b;
        buffer(a);
        const VkBuffer first = a.handle;
        b = std::move(a);
        CHECK(!a && !a.alloc && !a.mapped() && a.size == 0 && b.handle == first && b.mapped() && b.size == 256 && live() == 1);
        g.alloc.destroy(a);  // empty: nothing to release
        CHECK(live() == 1);
        Buffer& self = b;
        b = std::move(self);
        CHECK(b.handle == first && live() == 1);
        buffer(a);
        a = std::move(b);  // over a live buffer
        CHECK(a.handle == first && !b && live() == 1);
        buffer(a);  // created over a live buffer
        CHECK(a && live() == 1);
        std::vector<Buffer> grown;
        for (int i = 0; i < 9; ++i) buffer(grown.emplace_back());
        CHECK(live() == 10);
        g.alloc.destroy(a);
        g.alloc.destroy(a);
        CHECK(live() == 9);
    }
    CHECK(live() == 0);
    {
        ImageDesc d;
        d.width = d.height = 4;
        d.mips = 0;
        d.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;  // with mips: a second view for the attachment
        Image a, b;
        CHECK(g.alloc.create_image(d, a) && a.view != a.attachment_view);
        b = std::move(a);
        CHECK(!a && !a.view && !a.attachment_view && a.width == 0 && b.width == 4 && live() == 1);
        CHECK(g.alloc.create_image(d, b) && live() == 1);
    }
    CHECK(live() == 0);
    {
        const VkMemoryRequirements reqs{4096, 256, 0xFFFFFFFFu};
        Allocation a;
        CHECK(g.alloc.allocate(reqs, MemoryUsage::Readback, a));
        Allocation b = std::move(a);
        CHECK(!a && !a.mapped && b && live() == 1);
        CHECK(g.alloc.allocate(reqs, MemoryUsage::Readback, b) && live() == 1);
    }
    CHECK(live() == 0);
}

void test_memory(Gpu& g) {
    const MemoryStats before = g.alloc.stats();
    Buffer b[4];
    const MemoryUsage usages[4] = {MemoryUsage::GpuOnly, MemoryUsage::Upload, MemoryUsage::Dynamic, MemoryUsage::Readback};
    for (int i = 0; i < 4; ++i) {
        CHECK(g.alloc.create_buffer(4096, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, usages[i], b[i]));
        CHECK(b[i].alloc.size >= 4096);
    }
    CHECK(b[1].mapped() && b[2].mapped() && b[3].mapped());
    // Dynamic (frame uniform ring) must be HOST_COHERENT: it is written without flushes.
    CHECK(g.ctx.memory_properties().memoryTypes[b[2].alloc.memory_type].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    CHECK(g.alloc.stats().allocation_count == before.allocation_count + 4);
    // Map/unmap through the wrapper (ref-counted, also fine on persistently mapped memory).
    void* p = g.alloc.map(b[1].alloc);
    CHECK(p == b[1].mapped());
    std::memset(p, 0xAB, 4096);
    CHECK(g.alloc.flush(b[1].alloc));
    g.alloc.unmap(b[1].alloc);
    // Raw allocation for a caller-bound resource.
    VkMemoryRequirements reqs{65536, 256, 0xFFFFFFFFu};
    Allocation raw;
    CHECK(g.alloc.allocate(reqs, MemoryUsage::Readback, raw));
    CHECK(raw && raw.mapped && raw.memory && raw.size >= 65536);
    CHECK(g.alloc.invalidate(raw));
    g.alloc.free(raw);
    CHECK(!raw);
    // Caller-bound buffer: raw allocation + vkBindBufferMemory from the table.
    {
        const DeviceFns& fn = g.ctx.vkd();
        auto bci = vk_struct<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
        bci.size = 1024;
        bci.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        VkBuffer vb = VK_NULL_HANDLE;
        CHECK(fn.vkCreateBuffer(g.ctx.device(), &bci, nullptr, &vb) == VK_SUCCESS);
        VkMemoryRequirements mr{};
        fn.vkGetBufferMemoryRequirements(g.ctx.device(), vb, &mr);
        Allocation ba;
        CHECK(g.alloc.allocate(mr, MemoryUsage::Upload, ba));
        CHECK(fn.vkBindBufferMemory(g.ctx.device(), vb, ba.memory, ba.offset) == VK_SUCCESS);
        fn.vkDestroyBuffer(g.ctx.device(), vb, nullptr);
        g.alloc.free(ba);
    }
    for (auto& x : b) g.alloc.destroy(x);
    CHECK(g.alloc.stats().allocation_count == before.allocation_count);
}

void test_triangle(Gpu& g) {
    const float green[4] = {0, 1, 0, 1};
    CHECK(g.ctx.immediate_submit([&](VkCommandBuffer cmd) {
        record_begin(g, cmd, 0, 0, 1);
        record_triangle(g, cmd, green);
        record_end_readback(g, cmd);
    }));
    const Rgba G{0, 255, 0, 255}, B{0, 0, 255, 255};
    CHECK(close_to(g.pixel(2, 2), B));
    CHECK(close_to(g.pixel(61, 61), B));
    CHECK(close_to(g.pixel(32, 32), G));
    CHECK(close_to(g.pixel(32, 20), G));
    CHECK(close_to(g.pixel(20, 20), B));
    CHECK(close_to(g.pixel(22, 40), G));
    CHECK(close_to(g.pixel(10, 40), B));
    CHECK(close_to(g.pixel(32, 60), B));
    uint32_t greens = 0;
    for (uint32_t y = 0; y < kSize; ++y)
        for (uint32_t x = 0; x < kSize; ++x) greens += close_to(g.pixel(x, y), G) ? 1u : 0u;
    // Area: base 32 px, height 32 px -> 512 px (edge rules shift a few).
    CHECK(greens > 480 && greens < 544);
    std::printf("  triangle: %u green pixels\n", greens);
}

std::vector<uint8_t> rgba_mips() {
    // mip0 4x4 quadrants red/green/blue/white, mip1 2x2 yellow, mip2 1x1 magenta.
    std::vector<uint8_t> d;
    for (uint32_t y = 0; y < 4; ++y)
        for (uint32_t x = 0; x < 4; ++x) {
            const bool right = x >= 2, bottom = y >= 2;
            Rgba c = !bottom ? (!right ? Rgba{255, 0, 0, 255} : Rgba{0, 255, 0, 255})
                             : (!right ? Rgba{0, 0, 255, 255} : Rgba{255, 255, 255, 255});
            d.insert(d.end(), {c.r, c.g, c.b, c.a});
        }
    for (int i = 0; i < 4; ++i) d.insert(d.end(), {255, 255, 0, 255});
    d.insert(d.end(), {255, 0, 255, 255});
    return d;
}

void check_rgba_texture(Gpu& g, const Image& tex) {
    CHECK(draw_textured(g, tex, 0.0f));
    CHECK(close_to(g.pixel(16, 16), Rgba{255, 0, 0, 255}));
    CHECK(close_to(g.pixel(48, 16), Rgba{0, 255, 0, 255}));
    CHECK(close_to(g.pixel(16, 48), Rgba{0, 0, 255, 255}));
    CHECK(close_to(g.pixel(48, 48), Rgba{255, 255, 255, 255}));
    CHECK(draw_textured(g, tex, 1.0f));
    CHECK(close_to(g.pixel(5, 50), Rgba{255, 255, 0, 255}));
    CHECK(draw_textured(g, tex, 2.0f));
    CHECK(close_to(g.pixel(40, 9), Rgba{255, 0, 255, 255}));
}

// Uploads through the FrameRing path: acquires recorded in the frame command buffer and the frame
// submit waiting on the upload timeline.
void test_upload_frame_path(Gpu& g, bool use_transfer_queue) {
    Uploader up;
    UploaderDesc ud;
    ud.use_transfer_queue = use_transfer_queue;
    CHECK(up.init(g.ctx, g.alloc, ud));
    FrameRing ring;
    FrameRingDesc fd;
    fd.frames_in_flight = 2;
    fd.recording_threads = 2;
    CHECK(ring.init(g.ctx, g.alloc, fd));

    ImageDesc id;
    id.format = Format::RGBA8;
    id.width = id.height = 4;
    id.mips = 3;
    id.name = "test rgba";
    Image tex;
    CHECK(g.alloc.create_image(id, tex));
    const std::vector<uint8_t> data = rgba_mips();
    const UploadTicket t = up.upload_image_chain(tex, data);
    CHECK(t);
    CHECK(up.wait(t));
    CHECK(up.is_complete(t));
    CHECK(!use_transfer_queue || !g.ctx.has_transfer_queue() || !up.ready(t));  // needs the acquire first

    // Frame 1: acquire + triangle; frame 2: secondary thread primary; frame 3: textured draw.
    for (int frame = 0; frame < 3; ++frame) {
        Frame* f = ring.begin_frame();
        CHECK(f != nullptr);
        if (!f) break;
        CHECK(f->number() == static_cast<uint64_t>(frame + 1));
        const AcquireResult acq = up.record_acquires(f->cmd());
        if (up.dedicated_queue()) CHECK(frame != 0 || acq.barriers == 1);  // one for all mips
        UniformAlloc ua = f->alloc_uniform(100);
        CHECK(ua && ua.offset % g.ctx.caps().min_uniform_buffer_offset_alignment == 0);
        CHECK(f->alloc_uniform(100).offset >= ua.offset + 100);
        CHECK(!f->alloc_uniform(~VkDeviceSize{0} - 4));  // off + size would wrap: rejected
        CHECK(!f->alloc_storage(~VkDeviceSize{0}));
        const UniformAlloc sa = f->alloc_storage(48);
        CHECK(sa && sa.offset % g.ctx.caps().min_storage_buffer_offset_alignment == 0 &&
              sa.offset % g.ctx.caps().min_uniform_buffer_offset_alignment == 0);
        std::vector<VkSemaphoreSubmitInfo> waits;
        if (acq.wait_value)
            waits.push_back(semaphore_info(up.timeline(), acq.wait_value, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT));
        VkCommandBuffer extra = VK_NULL_HANDLE;
        if (frame < 2) {
            const float c[4] = {1, 0, 0, 1};
            record_begin(g, f->cmd(), 0, 0, 0);
            record_triangle(g, f->cmd(), c);
            if (frame == 1) {  // read back from a second thread's primary (recorded on another thread)
                g.ctx.vkd().vkCmdEndRendering(f->cmd());
                std::thread th([&] {
                    extra = f->primary(1);
                    cmd_barrier(g.ctx.vkd(), extra,
                                transition(g.target.handle, ImageState::ColorAttachment, ImageState::ColorAttachment));
                    auto ca = vk_struct<VkRenderingAttachmentInfo>(VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
                    ca.imageView = g.target.view;
                    ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                    ca.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
                    ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                    auto ri = vk_struct<VkRenderingInfo>(VK_STRUCTURE_TYPE_RENDERING_INFO);
                    ri.renderArea = {{0, 0}, {kSize, kSize}};
                    ri.layerCount = 1;
                    ri.colorAttachmentCount = 1;
                    ri.pColorAttachments = &ca;
                    g.ctx.vkd().vkCmdBeginRendering(extra, &ri);
                    record_end_readback(g, extra);
                    g.ctx.vkd().vkEndCommandBuffer(extra);
                });
                th.join();
            } else {
                record_end_readback(g, f->cmd());
            }
        } else {
            CHECK(up.ready(t));
            record_begin(g, f->cmd(), 0, 0, 0);
            VkDescriptorSet set = f->descriptors(0).allocate(g.layouts.textures());
            CHECK(set != VK_NULL_HANDLE);
            const TextureBinding tb{0, tex.view, g.samplers.get(SamplerKey::point_clamp())};
            write_textures(g.ctx, set, {&tb, 1});
            g.ctx.vkd().vkCmdBindPipeline(f->cmd(), VK_PIPELINE_BIND_POINT_GRAPHICS, g.fs);
            g.ctx.vkd().vkCmdBindDescriptorSets(f->cmd(), VK_PIPELINE_BIND_POINT_GRAPHICS, g.layout, kSetTextures, 1,
                                                &set, 0, nullptr);
            PushData pd{{1, 1, 1, 1}, 0.0f};
            g.ctx.vkd().vkCmdPushConstants(f->cmd(), g.layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                                           0, sizeof(pd), &pd);
            g.ctx.vkd().vkCmdDraw(f->cmd(), 3, 1, 0, 0);
            record_end_readback(g, f->cmd());
        }
        FrameSubmit fs;
        fs.waits = waits;
        if (extra) fs.extra = {&extra, 1};
        CHECK(ring.end_frame(*f, fs));
        CHECK(ring.wait_idle());
        if (frame < 2) {
            CHECK(close_to(g.pixel(32, 32), Rgba{255, 0, 0, 255}));
            CHECK(close_to(g.pixel(2, 2), Rgba{0, 0, 0, 255}));
        } else {
            CHECK(close_to(g.pixel(16, 16), Rgba{255, 0, 0, 255}));
            CHECK(close_to(g.pixel(48, 48), Rgba{255, 255, 255, 255}));
        }
    }
    CHECK(ring.completed_value() == 3);
    ring.shutdown();
    // Also through the blocking helper + all mips.
    check_rgba_texture(g, tex);
    g.alloc.destroy(tex);
    up.shutdown();
}

void test_upload_bc1(Gpu& g, Uploader& up) {
    if (!g.ctx.caps().texture_bc) {
        std::printf("  BC1: textureCompressionBC unsupported, skipped\n");
        return;
    }
    ImageDesc id;
    id.format = Format::BC1;
    id.width = id.height = 8;
    id.mips = 0;  // full chain: 8x8, 4x4, 2x2, 1x1
    Image tex;
    CHECK(g.alloc.create_image(id, tex));
    CHECK(tex.mips == 4);
    auto block = [](uint16_t c) {
        return std::vector<uint8_t>{static_cast<uint8_t>(c), static_cast<uint8_t>(c >> 8), static_cast<uint8_t>(c),
                                    static_cast<uint8_t>(c >> 8), 0, 0, 0, 0};
    };
    std::vector<uint8_t> mip0, mip1 = block(0x07E0), mip2 = block(0x001F), mip3 = block(0xFFFF);
    for (int i = 0; i < 4; ++i) {
        const auto b = block(0xF800);
        mip0.insert(mip0.end(), b.begin(), b.end());
    }
    const SubresourceData subs[] = {{0, 0, mip0}, {1, 0, mip1}, {2, 0, mip2}, {3, 0, mip3}};
    const UploadTicket t = up.upload_image(tex, subs);
    CHECK(t && up.finish(t) && up.ready(t));
    CHECK(draw_textured(g, tex, 0.0f));
    CHECK(close_to(g.pixel(30, 30), Rgba{255, 0, 0, 255}));
    CHECK(draw_textured(g, tex, 1.0f));
    CHECK(close_to(g.pixel(30, 30), Rgba{0, 255, 0, 255}));
    CHECK(draw_textured(g, tex, 2.0f));
    CHECK(close_to(g.pixel(30, 30), Rgba{0, 0, 255, 255}));
    CHECK(draw_textured(g, tex, 3.0f));
    CHECK(close_to(g.pixel(30, 30), Rgba{255, 255, 255, 255}));
    // Wrong size is rejected.
    std::printf("  (an upload_image size error is expected next)\n");
    std::fflush(stdout);
    const SubresourceData bad[] = {{0, 0, mip1}};
    CHECK(!up.upload_image(tex, bad));
    g.alloc.destroy(tex);
}

// Several threads stream buffers through a small ring (forces chunking, wrap-around and waits).
void test_upload_threads(Gpu& g, bool use_transfer_queue, bool batched) {
    Uploader up;
    UploaderDesc ud;
    ud.ring_bytes = 1ull << 20;
    ud.use_transfer_queue = use_transfer_queue;
    CHECK(up.init(g.ctx, g.alloc, ud));
    constexpr int kThreads = 4, kPerThread = 6;
    // Batched: small enough that threads share open batches (a quarter of the ring submits one).
    const size_t kBytes = (batched ? size_t{50} : size_t{300}) * 1024 + 12;
    std::vector<Buffer> bufs(kThreads * kPerThread);
    for (auto& b : bufs)
        CHECK(g.alloc.create_buffer(kBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                    MemoryUsage::GpuOnly, b));
    std::vector<UploadTicket> tickets(bufs.size());
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t)
        threads.emplace_back([&, t] {
            std::vector<uint8_t> data(kBytes);
            UploadBatch batch(up);
            for (int i = 0; i < kPerThread; ++i) {
                const size_t idx = static_cast<size_t>(t * kPerThread + i);
                for (size_t k = 0; k < kBytes; ++k) data[k] = static_cast<uint8_t>((k * 31 + idx * 7) >> 2);
                tickets[idx] = up.upload_buffer(bufs[idx], 0, data, VK_PIPELINE_STAGE_2_COPY_BIT,
                                                VK_ACCESS_2_TRANSFER_READ_BIT, batched ? &batch : nullptr);
            }
        });
    for (auto& th : threads) th.join();
    uint64_t last = 0;
    for (const auto& tk : tickets) {
        CHECK(tk);
        last = std::max(last, tk.value);
    }
    CHECK(up.finish(UploadTicket{last}));
    for (const auto& tk : tickets) CHECK(up.ready(tk));

    Buffer rb;
    CHECK(g.alloc.create_buffer(kBytes * bufs.size(), VK_BUFFER_USAGE_TRANSFER_DST_BIT, MemoryUsage::Readback, rb));
    CHECK(g.ctx.immediate_submit([&](VkCommandBuffer cmd) {
        for (size_t i = 0; i < bufs.size(); ++i) {
            const VkBufferCopy c{0, i * kBytes, kBytes};
            g.ctx.vkd().vkCmdCopyBuffer(cmd, bufs[i].handle, rb.handle, 1, &c);
        }
        const VkMemoryBarrier2 mb = memory_barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                                   VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
        cmd_barrier(g.ctx.vkd(), cmd, {}, {}, std::span<const VkMemoryBarrier2>(&mb, 1));
    }));
    g.alloc.invalidate(rb.alloc);
    const auto* p = static_cast<const uint8_t*>(rb.mapped());
    size_t bad = 0;
    for (size_t i = 0; i < bufs.size(); ++i)
        for (size_t k = 0; k < kBytes; ++k)
            if (p[i * kBytes + k] != static_cast<uint8_t>((k * 31 + i * 7) >> 2)) ++bad;
    CHECK(bad == 0);
    std::printf("  threaded upload (%s%s): %zu buffers x %zu bytes, last ticket %llu, %zu bad bytes\n",
                up.dedicated_queue() ? "transfer queue" : "graphics queue", batched ? ", batched" : "", bufs.size(), kBytes,
                static_cast<unsigned long long>(last), bad);
    g.alloc.destroy(rb);
    for (auto& b : bufs) g.alloc.destroy(b);
    up.shutdown();
}

Image make_rgba_texture(Gpu& g, Uploader& up) {
    ImageDesc id;
    id.format = Format::RGBA8;
    id.width = id.height = 4;
    id.mips = 3;
    Image tex;
    CHECK(g.alloc.create_image(id, tex));
    const std::vector<uint8_t> data = rgba_mips();
    const UploadTicket t = up.upload_image_chain(tex, data);
    CHECK(t && up.finish(t));
    return tex;
}

// Track A hot-set layouts: bindless Texture2D[] (update-after-bind) + Samplers[4] + 16-byte push.
void test_hot_set(Gpu& g) {
    Uploader up;
    CHECK(up.init(g.ctx, g.alloc));
    Image tex = make_rgba_texture(g, up);
    HotSetLayouts hot;
    CHECK(hot.init(g.ctx, 1024));
    CHECK(hot.texture_capacity() == 1024);
    VkPipelineLayout layout = hot.create_pipeline_layout();
    const VkFormat color = VK_FORMAT_R8G8B8A8_UNORM;
    const std::vector<uint32_t> bl_ps = spirv_from_bytes({g_bl_ps, sizeof(g_bl_ps)});
    GraphicsPipelineDesc d;
    d.vs_spirv = g.fs_vs;
    d.fs_spirv = bl_ps;
    d.vs_entry = "fs_vs";
    d.fs_entry = "bl_ps";
    d.raster.cull = VK_CULL_MODE_NONE;
    d.color_formats = {&color, 1};
    d.layout = layout;
    VkPipeline pipe = layout ? g.cache.create_graphics(d) : VK_NULL_HANDLE;
    CHECK(pipe != VK_NULL_HANDLE);

    DescriptorAllocator bindless;
    CHECK(bindless.init(g.ctx, hot.bindless_pool_ratios()));
    VkDescriptorSet set1 = bindless.allocate(hot.textures());
    CHECK(set1 != VK_NULL_HANDLE);
    DescriptorAllocator per_frame;
    CHECK(per_frame.init(g.ctx));
    CHECK(per_frame.allocate(hot.buffers()) != VK_NULL_HANDLE);  // set 0 comes from the frame allocator
    const VkSampler smp[4] = {g.samplers.get(SamplerKey::point_clamp()), g.samplers.get(SamplerKey::point_wrap()),
                              g.samplers.get(SamplerKey::linear_clamp()), g.samplers.get(SamplerKey::linear_wrap())};
    write_bindless_samplers(g.ctx, set1, smp);
    write_bindless_texture(g.ctx, set1, 7, tex.view);

    auto draw = [&](uint32_t index, bool write_after_bind) {
        return g.ctx.immediate_submit([&](VkCommandBuffer cmd) {
            const DeviceFns& fn = g.ctx.vkd();
            record_begin(g, cmd, 0, 0, 0);
            fn.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
            fn.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 1, 1, &set1, 0, nullptr);
            const uint32_t pc[4] = {index, 7, 0, 0};  // DrawIndex, AlphaFunc (always), AlphaRef, Flags (sampler 0)
            fn.vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16, pc);
            fn.vkCmdDraw(cmd, 3, 1, 0, 0);
            record_end_readback(g, cmd);
            // Update-after-bind: the slot is written after the set was bound, before submit.
            if (write_after_bind) write_bindless_texture(g.ctx, set1, index, tex.view);
        });
    };
    if (pipe) {
        CHECK(draw(7, false));
        CHECK(close_to(g.pixel(16, 16), Rgba{255, 0, 0, 255}));
        CHECK(close_to(g.pixel(48, 48), Rgba{255, 255, 255, 255}));
        CHECK(draw(1000, true));
        CHECK(close_to(g.pixel(48, 16), Rgba{0, 255, 0, 255}));
        CHECK(close_to(g.pixel(16, 48), Rgba{0, 0, 255, 255}));
    }
    g.ctx.wait_idle();
    per_frame.shutdown();
    bindless.shutdown();
    if (pipe) g.ctx.vkd().vkDestroyPipeline(g.ctx.device(), pipe, nullptr);
    if (layout) g.ctx.vkd().vkDestroyPipelineLayout(g.ctx.device(), layout, nullptr);
    hot.shutdown();
    up.forget(tex.handle);
    g.alloc.destroy(tex);
    up.shutdown();
}

// BindlessTextureTable through a FrameRing: release fenced by the frame timeline, the default
// (white) descriptor written into the slot on retirement, then reuse.
void test_bindless_recycle(Gpu& g) {
    Uploader up;
    CHECK(up.init(g.ctx, g.alloc));
    Image tex = make_rgba_texture(g, up);
    Image white;
    {
        ImageDesc id;
        id.format = Format::RGBA8;
        id.width = id.height = 1;
        CHECK(g.alloc.create_image(id, white));
        const uint8_t px[4] = {255, 255, 255, 255};
        const UploadTicket t = up.upload_image_chain(white, px);
        CHECK(t && up.finish(t));
    }
    HotSetLayouts hot;
    CHECK(hot.init(g.ctx, 4));
    VkPipelineLayout layout = hot.create_pipeline_layout();
    const VkFormat color = VK_FORMAT_R8G8B8A8_UNORM;
    const std::vector<uint32_t> bl_ps = spirv_from_bytes({g_bl_ps, sizeof(g_bl_ps)});
    GraphicsPipelineDesc d;
    d.vs_spirv = g.fs_vs;
    d.fs_spirv = bl_ps;
    d.vs_entry = "fs_vs";
    d.fs_entry = "bl_ps";
    d.raster.cull = VK_CULL_MODE_NONE;
    d.color_formats = {&color, 1};
    d.layout = layout;
    VkPipeline pipe = layout ? g.cache.create_graphics(d) : VK_NULL_HANDLE;
    CHECK(pipe != VK_NULL_HANDLE);
    DescriptorAllocator bindless;
    CHECK(bindless.init(g.ctx, hot.bindless_pool_ratios()));
    VkDescriptorSet set1 = bindless.allocate(hot.textures());
    CHECK(set1 != VK_NULL_HANDLE);
    const VkSampler smp[4] = {g.samplers.get(SamplerKey::point_clamp()), g.samplers.get(SamplerKey::point_wrap()),
                              g.samplers.get(SamplerKey::linear_clamp()), g.samplers.get(SamplerKey::linear_wrap())};
    if (set1) {
        write_bindless_samplers(g.ctx, set1, smp);
        write_bindless_texture(g.ctx, set1, 0, white.view);  // reserved slot 0
    }
    BindlessTextureTable table;
    CHECK(table.init(g.ctx, set1, hot.texture_capacity(), white.view, 1));
    FrameRing ring;
    FrameRingDesc fd;
    fd.uniform_bytes = 0;
    CHECK(ring.init(g.ctx, g.alloc, fd));

    auto frame_draw = [&](uint32_t index) {
        Frame* f = ring.begin_frame();
        if (!f) return false;
        table.collect(ring.completed_value());
        const DeviceFns& fn = g.ctx.vkd();
        VkCommandBuffer cmd = f->cmd();
        record_begin(g, cmd, 0, 0, 0);
        fn.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        fn.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 1, 1, &set1, 0, nullptr);
        const uint32_t pc[4] = {index, 7, 0, 0};
        fn.vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16, pc);
        fn.vkCmdDraw(cmd, 3, 1, 0, 0);
        record_end_readback(g, cmd);
        return ring.end_frame(*f);
    };
    if (pipe && set1 && ring.frames_in_flight()) {
        const uint32_t s = table.allocate(tex.view);
        CHECK(s == 1);
        CHECK(frame_draw(s) && ring.wait_idle());
        CHECK(close_to(g.pixel(16, 16), Rgba{255, 0, 0, 255}) && close_to(g.pixel(48, 16), Rgba{0, 255, 0, 255}));
        // Released while frame current_value() may still read it: not reusable yet.
        CHECK(table.release(s, ring.current_value()));
        CHECK(table.collect(ring.current_value() - 1) == 0 && table.slots().pending() == 1);
        CHECK(table.allocate(tex.view) == 2 && table.allocate(tex.view) == 3);
        CHECK(table.allocate(tex.view) == kInvalidBindlessSlot);  // 4 slots, 0 reserved, 1 pending
        // The next frame's begin_frame/collect retires it (frame 1 completed) and writes white.
        CHECK(frame_draw(s) && ring.wait_idle());
        CHECK(table.slots().pending() == 0 && table.slots().available() == 1);
        CHECK(close_to(g.pixel(16, 16), Rgba{255, 255, 255, 255}) && close_to(g.pixel(48, 16), Rgba{255, 255, 255, 255}));
        CHECK(table.allocate(tex.view) == s);  // reused
        CHECK(frame_draw(s) && ring.wait_idle());
        CHECK(close_to(g.pixel(16, 16), Rgba{255, 0, 0, 255}));

        // A streaming thread releases/allocates its slots (2, 3) with retire_value() while this
        // thread begins and records frames: the tag is never older than a frame being recorded.
        CHECK(ring.retire_value() == ring.current_value() + 1);
        std::atomic<uint64_t> recording{0};
        std::atomic<bool> stop{false}, stream_ok{true};
        std::atomic<uint32_t> cycles{0};
        std::thread streamer([&] {
            uint32_t owned[2] = {2, 3};
            uint64_t last = 0;
            while (!stop.load()) {
                for (uint32_t& o : owned) {
                    const uint64_t rec = recording.load();  // a frame begun (maybe still recording)
                    const uint64_t r = ring.retire_value();
                    if (r <= rec || r < last) stream_ok = false;
                    last = r;
                    if (!table.release(o, r)) stream_ok = false;
                    uint32_t n = kInvalidBindlessSlot;
                    while (n == kInvalidBindlessSlot && !stop.load()) {
                        n = table.allocate(tex.view);
                        if (n == kInvalidBindlessSlot) std::this_thread::yield();
                    }
                    if (n == kInvalidBindlessSlot) return;  // stopping; o stays pending
                    if (n == s) stream_ok = false;           // the main thread's live slot
                    o = n;
                    cycles.fetch_add(1);
                }
            }
        });
        bool frames_ok = true;
        for (int i = 0; i < 40 && frames_ok; ++i) {
            Frame* f = ring.begin_frame();
            if (!f) {
                frames_ok = false;
                break;
            }
            recording.store(f->number());
            table.collect(ring.completed_value());
            const DeviceFns& fn = g.ctx.vkd();
            VkCommandBuffer cmd = f->cmd();
            record_begin(g, cmd, 0, 0, 0);
            fn.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
            fn.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 1, 1, &set1, 0, nullptr);
            const uint32_t pc[4] = {s, 7, 0, 0};
            fn.vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16, pc);
            fn.vkCmdDraw(cmd, 3, 1, 0, 0);
            record_end_readback(g, cmd);
            frames_ok = ring.end_frame(*f);
        }
        stop = true;
        streamer.join();
        CHECK(frames_ok && stream_ok.load() && ring.wait_idle());
        std::printf("  bindless streaming: %u release/allocate cycles over 40 frames\n", cycles.load());
        // Everything the streamer released retires once the GPU is idle (tags <= last begun + 1).
        table.collect(ring.retire_value());
        CHECK(table.slots().pending() == 0 && table.slots().live() + table.slots().available() == 3);
        CHECK(close_to(g.pixel(16, 16), Rgba{255, 0, 0, 255}));
    }
    ring.shutdown();
    table.shutdown();
    g.ctx.wait_idle();
    bindless.shutdown();
    if (pipe) g.ctx.vkd().vkDestroyPipeline(g.ctx.device(), pipe, nullptr);
    if (layout) g.ctx.vkd().vkDestroyPipelineLayout(g.ctx.device(), layout, nullptr);
    hot.shutdown();
    up.forget(tex.handle);
    up.forget(white.handle);
    g.alloc.destroy(tex);
    g.alloc.destroy(white);
    up.shutdown();
}

// Q3: command buffers preallocated per (frame slot, thread): frames within the preallocated counts never allocate
// (command_buffer_growth() stays 0); a frame needing one more secondary grows that slot's list once.
void test_frame_preallocation(Gpu& g) {
    FrameRing ring;
    FrameRingDesc fd;
    fd.frames_in_flight = 2;
    fd.recording_threads = 2;
    fd.primaries_per_thread = 2;
    fd.secondaries_per_thread = 3;
    fd.uniform_bytes = 0;
    CHECK(ring.init(g.ctx, g.alloc, fd));
    const VkFormat color = VK_FORMAT_R8G8B8A8_UNORM;
    auto inh = vk_struct<VkCommandBufferInheritanceRenderingInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO);
    inh.colorAttachmentCount = 1;
    inh.pColorAttachmentFormats = &color;
    inh.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    const DeviceFns& fn = g.ctx.vkd();
    auto frame = [&](uint32_t secondaries_thread1) {
        Frame* f = ring.begin_frame();
        if (!f) return false;
        bool ok = true;
        // Thread 0: its second primary (the first is cmd()); thread 1: one primary + n secondaries.
        for (uint32_t t = 0; t < 2; ++t) {
            VkCommandBuffer p = f->primary(t);
            ok = ok && p != VK_NULL_HANDLE;
            if (p) fn.vkEndCommandBuffer(p);
        }
        for (uint32_t k = 0; k < 3; ++k) {
            VkCommandBuffer s = f->secondary(0, inh);
            ok = ok && s != VK_NULL_HANDLE;
            if (s) fn.vkEndCommandBuffer(s);
        }
        for (uint32_t k = 0; k < secondaries_thread1; ++k) {
            VkCommandBuffer s = f->secondary(1, inh);
            ok = ok && s != VK_NULL_HANDLE;
            if (s) fn.vkEndCommandBuffer(s);
        }
        return ring.end_frame(*f) && ok;
    };
    bool ok = true;
    for (int i = 0; i < 8; ++i) ok = ok && frame(3);
    CHECK(ok && ring.wait_idle());
    CHECK(ring.command_buffer_growth() == 0);
    for (int i = 0; i < 4; ++i) ok = ok && frame(4);  // one secondary over on thread 1: each slot grows once
    CHECK(ok && ring.wait_idle());
    CHECK(ring.command_buffer_growth() == 2);
    std::printf("  frame ring: 8 frames within the preallocated buffers, growth %llu after 4 frames with one more\n",
                static_cast<unsigned long long>(ring.command_buffer_growth()));
    ring.shutdown();
}

// L8 stored as R8 and sampled through an RRR1 view.
void test_swizzle(Gpu& g) {
    Uploader up;
    CHECK(up.init(g.ctx, g.alloc));
    ImageDesc id;
    id.format = Format::R8;
    id.width = id.height = 2;
    id.swizzle = Swizzle::RRR1;
    Image tex;
    CHECK(g.alloc.create_image(id, tex));
    const uint8_t texels[4] = {10, 80, 160, 240};
    const UploadTicket t = up.upload_image_chain(tex, texels);
    CHECK(t && up.finish(t));
    CHECK(draw_textured(g, tex, 0.0f));
    CHECK(close_to(g.pixel(16, 16), Rgba{10, 10, 10, 255}));
    CHECK(close_to(g.pixel(48, 16), Rgba{80, 80, 80, 255}));
    CHECK(close_to(g.pixel(16, 48), Rgba{160, 160, 160, 255}));
    CHECK(close_to(g.pixel(48, 48), Rgba{240, 240, 240, 255}));
    up.forget(tex.handle);
    g.alloc.destroy(tex);
    up.shutdown();
}

void test_compute(Gpu& g) {
    const DeviceFns& fn = g.ctx.vkd();
    VkDescriptorSetLayoutBinding b{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    auto lci = vk_struct<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    lci.bindingCount = 1;
    lci.pBindings = &b;
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    CHECK(fn.vkCreateDescriptorSetLayout(g.ctx.device(), &lci, nullptr, &dsl) == VK_SUCCESS);
    VkPipelineLayout layout = create_pipeline_layout(g.ctx, {&dsl, 1}, 0, 0);
    const std::vector<uint32_t> cs = spirv_from_bytes({g_cs_main, sizeof(g_cs_main)});
    ComputePipelineDesc cd;
    cd.cs_spirv = cs;
    cd.entry = "cs_main";
    cd.layout = layout;
    cd.name = "test compute";
    VkPipeline pipe = g.cache.create_compute(cd);
    CHECK(pipe != VK_NULL_HANDLE);
    constexpr uint32_t kCount = 256;
    Buffer out, rb;
    CHECK(g.alloc.create_buffer(kCount * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                MemoryUsage::GpuOnly, out));
    CHECK(g.alloc.create_buffer(kCount * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, MemoryUsage::Readback, rb));
    g.descriptors.reset();
    VkDescriptorSet set = g.descriptors.allocate(dsl);
    CHECK(set != VK_NULL_HANDLE);
    VkDescriptorBufferInfo bi{out.handle, 0, VK_WHOLE_SIZE};
    auto w = vk_struct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
    w.dstSet = set;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    w.pBufferInfo = &bi;
    fn.vkUpdateDescriptorSets(g.ctx.device(), 1, &w, 0, nullptr);
    if (pipe) {
        CHECK(g.ctx.immediate_submit([&](VkCommandBuffer cmd) {
            fn.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
            fn.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr);
            fn.vkCmdDispatch(cmd, kCount / 64, 1, 1);
            const VkMemoryBarrier2 m1 = memory_barrier(VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                                                       VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
            cmd_barrier(fn, cmd, {}, {}, std::span<const VkMemoryBarrier2>(&m1, 1));
            const VkBufferCopy c{0, 0, kCount * 4};
            fn.vkCmdCopyBuffer(cmd, out.handle, rb.handle, 1, &c);
            const VkMemoryBarrier2 m2 = memory_barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                                       VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
            cmd_barrier(fn, cmd, {}, {}, std::span<const VkMemoryBarrier2>(&m2, 1));
        }));
        g.alloc.invalidate(rb.alloc);
        const auto* v = static_cast<const uint32_t*>(rb.mapped());
        uint32_t bad = 0;
        for (uint32_t i = 0; i < kCount; ++i) bad += v[i] == i * 3 + 1 ? 0u : 1u;
        CHECK(bad == 0);
    }
    g.alloc.destroy(out);
    g.alloc.destroy(rb);
    if (pipe) fn.vkDestroyPipeline(g.ctx.device(), pipe, nullptr);
    if (layout) fn.vkDestroyPipelineLayout(g.ctx.device(), layout, nullptr);
    fn.vkDestroyDescriptorSetLayout(g.ctx.device(), dsl, nullptr);
}

// HLSL discard -> OpDemoteToHelperInvocation (needs shaderDemoteToHelperInvocation).
void test_discard(Gpu& g) {
    const std::vector<uint32_t> ps = spirv_from_bytes({g_discard_ps, sizeof(g_discard_ps)});
    const VkFormat color = VK_FORMAT_R8G8B8A8_UNORM;
    GraphicsPipelineDesc d;
    d.vs_spirv = g.fs_vs;
    d.fs_spirv = ps;
    d.vs_entry = "fs_vs";
    d.fs_entry = "discard_ps";
    d.raster.cull = VK_CULL_MODE_NONE;
    d.color_formats = {&color, 1};
    d.layout = g.layout;
    VkPipeline pipe = g.cache.create_graphics(d);
    CHECK(pipe != VK_NULL_HANDLE);
    if (!pipe) return;
    CHECK(g.ctx.immediate_submit([&](VkCommandBuffer cmd) {
        const DeviceFns& fn = g.ctx.vkd();
        record_begin(g, cmd, 0, 0, 1);
        fn.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        PushData pd{{0, 1, 0, 1}, 0.0f};
        fn.vkCmdPushConstants(cmd, g.layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pd), &pd);
        fn.vkCmdDraw(cmd, 3, 1, 0, 0);
        record_end_readback(g, cmd);
    }));
    CHECK(close_to(g.pixel(10, 30), Rgba{0, 0, 255, 255}));  // discarded: clear colour
    CHECK(close_to(g.pixel(50, 30), Rgba{0, 255, 0, 255}));
    g.ctx.vkd().vkDestroyPipeline(g.ctx.device(), pipe, nullptr);
}

// Cube image (6 layers, CUBE view) sampled by direction; faces +X,-X,+Y,-Y,+Z,-Z.
void test_cube(Gpu& g) {
    Uploader up;
    CHECK(up.init(g.ctx, g.alloc));
    ImageDesc id;
    id.format = Format::RGBA8;
    id.width = id.height = 2;
    id.layers = 6;
    id.cube = true;
    Image cube;
    CHECK(g.alloc.create_image(id, cube));
    const Rgba faces[6] = {{255, 0, 0, 255},   {0, 255, 0, 255},   {0, 0, 255, 255},
                           {255, 255, 255, 255}, {255, 255, 0, 255}, {255, 0, 255, 255}};
    std::vector<uint8_t> data;
    for (const Rgba& c : faces)
        for (int t = 0; t < 4; ++t) data.insert(data.end(), {c.r, c.g, c.b, c.a});
    const UploadTicket t = up.upload_image_chain(cube, data);
    CHECK(t && up.finish(t));
    ImageDesc bad = id;
    bad.layers = 5;
    Image tmp;
    std::printf("  (a create_image cube error is expected next)\n");
    std::fflush(stdout);
    CHECK(!g.alloc.create_image(bad, tmp));

    const std::vector<uint32_t> ps = spirv_from_bytes({g_cube_ps, sizeof(g_cube_ps)});
    const VkFormat color = VK_FORMAT_R8G8B8A8_UNORM;
    GraphicsPipelineDesc d;
    d.vs_spirv = g.fs_vs;
    d.fs_spirv = ps;
    d.vs_entry = "fs_vs";
    d.fs_entry = "cube_ps";
    d.raster.cull = VK_CULL_MODE_NONE;
    d.color_formats = {&color, 1};
    d.layout = g.layout;
    VkPipeline pipe = g.cache.create_graphics(d);
    CHECK(pipe != VK_NULL_HANDLE);
    const float dirs[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    for (int f = 0; f < 6 && pipe; ++f) {
        g.descriptors.reset();
        CHECK(g.ctx.immediate_submit([&](VkCommandBuffer cmd) {
            const DeviceFns& fn = g.ctx.vkd();
            VkDescriptorSet set = g.descriptors.allocate(g.layouts.textures());
            const TextureBinding tb{0, cube.view, g.samplers.get(SamplerKey::point_clamp()),
                                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            write_textures(g.ctx, set, {&tb, 1});
            record_begin(g, cmd, 0, 0, 0);
            fn.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
            fn.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g.layout, kSetTextures, 1, &set, 0, nullptr);
            PushData pd{{dirs[f][0], dirs[f][1], dirs[f][2], 0}, 0.0f};
            fn.vkCmdPushConstants(cmd, g.layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pd), &pd);
            fn.vkCmdDraw(cmd, 3, 1, 0, 0);
            record_end_readback(g, cmd);
        }));
        CHECK(close_to(g.pixel(32, 32), faces[f]));
    }
    if (pipe) g.ctx.vkd().vkDestroyPipeline(g.ctx.device(), pipe, nullptr);
    up.forget(cube.handle);
    g.alloc.destroy(cube);
    up.shutdown();
}

// Track-B layout for translated shaders: int/bool UBOs at set 0 bindings 2/3, 64-byte push range.
void test_translated_layout(Gpu& g) {
    StandardLayouts sl;
    CHECK(sl.init(g.ctx, kLayoutIntBoolConstants));
    CHECK(sl.constants(true) != VK_NULL_HANDLE && sl.constants(false) != VK_NULL_HANDLE);
    VkPipelineLayout pl = sl.create_pipeline_layout(kTranslatedPushBytes, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, true);
    CHECK(pl != VK_NULL_HANDLE);
    Buffer ub;
    CHECK(g.alloc.create_buffer(4096, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, MemoryUsage::Dynamic, ub));
    g.descriptors.reset();
    VkDescriptorSet set = g.descriptors.allocate(sl.constants(true));
    CHECK(set != VK_NULL_HANDLE);
    write_constants(g.ctx, set, ub.handle, 0, kVSConstantsBytes, ub.handle, 0, kPSConstantsBytes);
    write_int_bool_constants(g.ctx, set, ub.handle, 0, ub.handle, 512);
    StandardLayouts plain;
    CHECK(plain.init(g.ctx));
    CHECK(plain.constants(true) == VK_NULL_HANDLE);
    if (pl) g.ctx.vkd().vkDestroyPipelineLayout(g.ctx.device(), pl, nullptr);
    g.ctx.wait_idle();
    g.alloc.destroy(ub);
    plain.shutdown();
    sl.shutdown();
}

// Volume texture: 4x4x4 with one colour per slice, mip 1 2x2x2 with one colour per slice.
void test_volume(Gpu& g) {
    Uploader up;
    CHECK(up.init(g.ctx, g.alloc));
    ImageDesc id;
    id.format = Format::RGBA8;
    id.width = id.height = id.depth = 4;
    id.mips = 2;
    Image vol;
    CHECK(g.alloc.create_image(id, vol));
    CHECK(vol.depth == 4);
    const Rgba s0[4] = {{255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}, {255, 255, 255, 255}};
    const Rgba s1[2] = {{255, 255, 0, 255}, {255, 0, 255, 255}};
    std::vector<uint8_t> data;
    for (const Rgba& c : s0)
        for (int t = 0; t < 16; ++t) data.insert(data.end(), {c.r, c.g, c.b, c.a});
    for (const Rgba& c : s1)
        for (int t = 0; t < 4; ++t) data.insert(data.end(), {c.r, c.g, c.b, c.a});
    const UploadTicket t = up.upload_image_chain(vol, data);
    CHECK(t && up.finish(t));
    const std::vector<uint32_t> ps = spirv_from_bytes({g_vol_ps, sizeof(g_vol_ps)});
    const VkFormat color = VK_FORMAT_R8G8B8A8_UNORM;
    GraphicsPipelineDesc d;
    d.vs_spirv = g.fs_vs;
    d.fs_spirv = ps;
    d.vs_entry = "fs_vs";
    d.fs_entry = "vol_ps";
    d.raster.cull = VK_CULL_MODE_NONE;
    d.color_formats = {&color, 1};
    d.layout = g.layout;
    VkPipeline pipe = g.cache.create_graphics(d);
    CHECK(pipe != VK_NULL_HANDLE);
    auto draw = [&](float w, float lod) {
        g.descriptors.reset();
        return g.ctx.immediate_submit([&](VkCommandBuffer cmd) {
            const DeviceFns& fn = g.ctx.vkd();
            VkDescriptorSet set = g.descriptors.allocate(g.layouts.textures());
            const TextureBinding tb{0, vol.view, g.samplers.get(SamplerKey::point_clamp()),
                                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            write_textures(g.ctx, set, {&tb, 1});
            record_begin(g, cmd, 0, 0, 0);
            fn.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
            fn.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g.layout, kSetTextures, 1, &set, 0, nullptr);
            PushData pd{{w, 0, 0, 0}, lod};
            fn.vkCmdPushConstants(cmd, g.layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pd), &pd);
            fn.vkCmdDraw(cmd, 3, 1, 0, 0);
            record_end_readback(g, cmd);
        });
    };
    for (int z = 0; z < 4 && pipe; ++z) {
        CHECK(draw((static_cast<float>(z) + 0.5f) / 4.0f, 0.0f));
        CHECK(close_to(g.pixel(20, 40), s0[z]));
    }
    if (pipe) {
        CHECK(draw(0.2f, 1.0f));
        CHECK(close_to(g.pixel(20, 40), s1[0]));
        CHECK(draw(0.8f, 1.0f));
        CHECK(close_to(g.pixel(20, 40), s1[1]));
        g.ctx.vkd().vkDestroyPipeline(g.ctx.device(), pipe, nullptr);
    }
    up.forget(vol.handle);
    g.alloc.destroy(vol);
    up.shutdown();
}

// D3D A4R4G4B4 texels stored as B4G4R4A4 and fixed up by the view swizzle.
void test_argb4(Gpu& g) {
    Uploader up;
    CHECK(up.init(g.ctx, g.alloc));
    ImageDesc id;
    id.format = Format::B4G4R4A4;
    id.width = id.height = 2;
    id.swizzle = Swizzle::ARGB4_IN_BGRA4;
    Image tex;
    CHECK(g.alloc.create_image(id, tex));
    // A=F R=F G=0 B=8 | A=8 R=0 G=F B=0 | A=F R=1 G=2 B=3 | A=0 R=F G=F B=F  (little-endian u16)
    const uint16_t texels[4] = {0xFF08, 0x80F0, 0xF123, 0x0FFF};
    uint8_t bytes[8];
    std::memcpy(bytes, texels, 8);
    const UploadTicket t = up.upload_image_chain(tex, bytes);
    CHECK(t && up.finish(t));
    CHECK(draw_textured(g, tex, 0.0f));
    CHECK(close_to(g.pixel(16, 16), Rgba{255, 0, 136, 255}));
    CHECK(close_to(g.pixel(48, 16), Rgba{0, 255, 0, 136}));
    CHECK(close_to(g.pixel(16, 48), Rgba{17, 34, 51, 255}));
    CHECK(close_to(g.pixel(48, 48), Rgba{255, 255, 255, 0}));
    up.forget(tex.handle);
    g.alloc.destroy(tex);
    up.shutdown();
}

// Copies g.target (after a stretch into it) to the readback buffer.
void record_target_readback(Gpu& g, VkCommandBuffer cmd) {
    const DeviceFns& fn = g.ctx.vkd();
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {kSize, kSize, 1};
    fn.vkCmdCopyImageToBuffer(cmd, g.target.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g.readback.handle, 1, &copy);
    const VkMemoryBarrier2 mb = memory_barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                               VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
    cmd_barrier(fn, cmd, {}, {}, std::span<const VkMemoryBarrier2>(&mb, 1));
}

// What the last vkCmdBeginRendering call and the barriers since reset() asked for, seen by stubs that record nothing.
struct RenderingProbe {
    static inline VkRenderingAttachmentInfo color, depth;
    static inline std::vector<VkImageMemoryBarrier2> barriers;
    static DeviceFns hook(DeviceFns fn) {
        reset();
        fn.vkCmdPipelineBarrier2 = [](VkCommandBuffer, const VkDependencyInfo* di) {
            barriers.insert(barriers.end(), di->pImageMemoryBarriers, di->pImageMemoryBarriers + di->imageMemoryBarrierCount);
        };
        fn.vkCmdBeginRendering = [](VkCommandBuffer, const VkRenderingInfo* ri) {
            if (ri->colorAttachmentCount) color = ri->pColorAttachments[0];
            if (ri->pDepthAttachment) depth = *ri->pDepthAttachment;
        };
        fn.vkCmdEndRendering = [](VkCommandBuffer) {};
        fn.vkCmdSetViewport = [](VkCommandBuffer, uint32_t, uint32_t, const VkViewport*) {};
        fn.vkCmdSetScissor = [](VkCommandBuffer, uint32_t, uint32_t, const VkRect2D*) {};
        return fn;
    }
    static void reset() {
        color = depth = {};
        barriers.clear();
    }
};

// RenderTarget (colour + depth-stencil, scaled), begin_rendering, StretchRect copy and blit.
void test_render_target(Gpu& g) {
    const Format ds = pick_depth_stencil_format(g.ctx);
    CHECK(ds == Format::D24S8 || ds == Format::D32FS8);
    std::printf("  depth-stencil format: %s\n", format_info(ds).name);
    RenderTarget scene, quarter;
    RenderTargetDesc sd;
    sd.scale = 0.5f;  // colour only: the test pipelines have no depth format
    sd.name = "test scene RT";
    CHECK(scene.init(g.alloc, sd, {128, 128}));
    CHECK(scene.extent().width == 64 && scene.extent().height == 64 && scene.has_color() && !scene.has_depth());
    RenderTargetDesc qd;
    qd.scale = 0.125f;
    CHECK(quarter.init(g.alloc, qd, {128, 128}));
    CHECK(quarter.extent().width == 16);
    const float red[4] = {1, 0, 0, 1};
    const DeviceFns& fn = g.ctx.vkd();
    // Same size -> vkCmdCopyImage2.
    CHECK(g.ctx.immediate_submit([&](VkCommandBuffer cmd) {
        ClearValues cv;
        cv.color[0] = 0;
        cv.color[1] = 0;
        cv.color[2] = 1;
        scene.begin_rendering(fn, cmd, &cv);
        record_triangle(g, cmd, red);
        scene.end_rendering(fn, cmd);
        CopyImage src{scene.color().handle, scene.extent(), scene.color().vk_format(), VK_IMAGE_ASPECT_COLOR_BIT,
                      scene.color_state(), ImageState::ShaderRead};
        CopyImage dst{g.target.handle, {kSize, kSize}, g.target.vk_format(), VK_IMAGE_ASPECT_COLOR_BIT,
                      ImageState::Undefined, ImageState::TransferSrc};
        cmd_stretch_rect(fn, cmd, src, dst);
        scene.set_color_state(ImageState::ShaderRead);
        record_target_readback(g, cmd);
    }));
    CHECK(close_to(g.pixel(32, 32), Rgba{255, 0, 0, 255}));
    CHECK(close_to(g.pixel(2, 2), Rgba{0, 0, 255, 255}));
    // Downscale (blit, linear) into the 16x16 target, then upscale (blit, nearest) back for readback.
    CHECK(g.ctx.immediate_submit([&](VkCommandBuffer cmd) {
        CopyImage src{scene.color().handle, scene.extent(), scene.color().vk_format(), VK_IMAGE_ASPECT_COLOR_BIT,
                      scene.color_state(), ImageState::ShaderRead};
        quarter.copy_from(fn, cmd, src, VK_FILTER_LINEAR, ImageState::TransferSrc);
        CopyImage q{quarter.color().handle, quarter.extent(), quarter.color().vk_format(), VK_IMAGE_ASPECT_COLOR_BIT,
                    quarter.color_state(), ImageState::ShaderRead};
        CopyImage dst{g.target.handle, {kSize, kSize}, g.target.vk_format(), VK_IMAGE_ASPECT_COLOR_BIT,
                      ImageState::TransferSrc, ImageState::TransferSrc};
        cmd_stretch_rect(fn, cmd, q, dst, VK_FILTER_NEAREST);
        quarter.set_color_state(ImageState::ShaderRead);
        record_target_readback(g, cmd);
    }));
    CHECK(close_to(g.pixel(32, 36), Rgba{255, 0, 0, 255}));
    CHECK(close_to(g.pixel(2, 2), Rgba{0, 0, 255, 255}));
    // #1349: a target already in the attachment state still gets a barrier when a new rendering instance starts on it - the
    // same layout, the previous instance's attachment writes before this one's load / clear, reads and writes. The calls
    // go to stubs (nothing is recorded).
    {
        const DeviceFns probe = RenderingProbe::hook(fn);
        const std::vector<VkImageMemoryBarrier2>& seen = RenderingProbe::barriers;
        scene.set_color_state(ImageState::ShaderRead);
        scene.begin(probe, VK_NULL_HANDLE, {});  // no depth image: colour only
        CHECK(seen.size() == 1 && seen[0].newLayout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
              scene.color_state() == ImageState::ColorAttachment);
        RenderingProbe::reset();
        scene.begin(probe, VK_NULL_HANDLE, {});
        CHECK(seen.size() == 1 && seen[0].oldLayout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
              seen[0].newLayout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
              (seen[0].srcStageMask & VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT) != 0 &&
              seen[0].srcAccessMask == VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT &&
              seen[0].dstAccessMask == (VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT));
    }
    g.ctx.wait_idle();
    CHECK(scene.resize({256, 256}) && scene.extent().width == 128);
    CHECK(!scene.resize({256, 256}));
    CHECK(scene.color_state() == ImageState::Undefined);
    quarter.shutdown();
    scene.shutdown();
}

// #1952: the load choice of a pass, and a don't-care pass that writes every pixel.
void test_load_ops(Gpu& g) {
    RenderTarget rt;
    RenderTargetDesc d;
    d.width = d.height = kSize;
    CHECK(rt.init(g.alloc, d, {kSize, kSize}));
    const DeviceFns probe = RenderingProbe::hook(g.ctx.vkd());
    rt.set_color_state(ImageState::ShaderRead);
    rt.begin_rendering(probe, VK_NULL_HANDLE, LoadOp::DontCare);
    CHECK(RenderingProbe::color.loadOp == VK_ATTACHMENT_LOAD_OP_DONT_CARE && RenderingProbe::color.storeOp == VK_ATTACHMENT_STORE_OP_STORE);
    // The barrier still leaves the tracked state, so the writes wait for the earlier sampling.
    CHECK(RenderingProbe::barriers.size() == 1 && RenderingProbe::barriers[0].oldLayout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL &&
          (RenderingProbe::barriers[0].srcStageMask & VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT) != 0);
    rt.begin_rendering(probe, VK_NULL_HANDLE, LoadOp::Load);
    CHECK(RenderingProbe::color.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD);
    const ClearValues blue{{0, 0, 1, 1}};
    rt.begin_rendering(probe, VK_NULL_HANDLE, &blue);
    CHECK(RenderingProbe::color.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR && RenderingProbe::color.clearValue.color.float32[2] == 1.0f);
    rt.set_color_state(ImageState::Undefined);  // nothing was recorded

    // Green everywhere, then a full-screen pass that does not care about it: a copy of `src` in every pixel.
    RenderTarget src;
    CHECK(src.init(g.alloc, d, {kSize, kSize}));
    const DeviceFns& fn = g.ctx.vkd();
    const float red[4] = {1, 0, 0, 1};
    const ClearValues green{{0, 1, 0, 1}};
    g.descriptors.reset();
    CHECK(g.ctx.immediate_submit([&](VkCommandBuffer cmd) {
        src.begin_rendering(fn, cmd, &blue);
        record_triangle(g, cmd, red);
        src.end_rendering(fn, cmd);
        src.transition_color(fn, cmd, ImageState::ShaderRead);
        rt.begin_rendering(fn, cmd, &green);
        rt.end_rendering(fn, cmd);
        rt.begin_rendering(fn, cmd, LoadOp::DontCare);
        record_textured(g, cmd, src.color(), 0.0f);
        rt.end_rendering(fn, cmd);
        const CopyImage from{rt.color().handle, rt.extent(), rt.color().vk_format(), VK_IMAGE_ASPECT_COLOR_BIT, rt.color_state(),
                             ImageState::ShaderRead};
        const CopyImage to{g.target.handle, {kSize, kSize}, g.target.vk_format(), VK_IMAGE_ASPECT_COLOR_BIT, ImageState::Undefined,
                           ImageState::TransferSrc};
        cmd_stretch_rect(fn, cmd, from, to);
        record_target_readback(g, cmd);
    }));
    int other = 0;
    for (uint32_t y = 0; y < kSize; ++y)
        for (uint32_t x = 0; x < kSize; ++x)
            other += !close_to(g.pixel(x, y), Rgba{255, 0, 0, 255}) && !close_to(g.pixel(x, y), Rgba{0, 0, 255, 255});
    CHECK(other == 0 && close_to(g.pixel(32, 32), Rgba{255, 0, 0, 255}));
}

// #1953: a multisampled pass that resolves its colour and depth when it ends.
void test_resolve_at_end(Gpu& g) {
    const Format ds = pick_depth_stencil_format(g.ctx);
    if (ds == Format::Undefined || !(g.ctx.caps().framebuffer_samples & VK_SAMPLE_COUNT_4_BIT)) {
        std::printf("  resolve at end: no 4x colour + depth-stencil, skipped\n");
        return;
    }
    RenderTarget ms, out;
    RenderTargetDesc d;
    d.depth = ds;
    d.width = d.height = kSize;
    CHECK(out.init(g.alloc, d, {kSize, kSize}));
    d.samples = VK_SAMPLE_COUNT_4_BIT;
    CHECK(ms.init(g.alloc, d, {kSize, kSize}));
    RenderingOps clear_and_resolve;
    clear_and_resolve.color_load = clear_and_resolve.depth_load = LoadOp::Clear;
    clear_and_resolve.clear = {{0, 0, 1, 1}, 0.75f, 0};
    clear_and_resolve.resolve_color = &out;
    clear_and_resolve.resolve_depth = &out;

    {
        const DeviceFns probe = RenderingProbe::hook(g.ctx.vkd());
        RenderingOps last = clear_and_resolve;
        last.store_color = last.store_depth = false;
        ms.begin(probe, VK_NULL_HANDLE, last);
        const VkRenderingAttachmentInfo &c = RenderingProbe::color, &z = RenderingProbe::depth;
        CHECK(c.resolveMode == VK_RESOLVE_MODE_AVERAGE_BIT && c.resolveImageView == out.color().attachment_view &&
              c.storeOp == VK_ATTACHMENT_STORE_OP_DONT_CARE);
        CHECK(z.resolveMode == VK_RESOLVE_MODE_SAMPLE_ZERO_BIT && z.resolveImageView == out.depth().attachment_view &&
              z.storeOp == VK_ATTACHMENT_STORE_OP_DONT_CARE);
        CHECK(RenderingProbe::barriers.size() == 4);  // both images of both targets
        for (const VkImageMemoryBarrier2& b : RenderingProbe::barriers)
            CHECK((b.dstStageMask & VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT) != 0);  // where a resolve reads and writes
        // After the pass: later depth tests wait for the resolve, which does not run in their stages.
        RenderingProbe::reset();
        ms.end_rendering(probe, VK_NULL_HANDLE);
        CHECK(RenderingProbe::barriers.size() == 2);
        for (const VkImageMemoryBarrier2& b : RenderingProbe::barriers)
            CHECK(b.srcStageMask == VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT &&
                  (b.dstStageMask & VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT) != 0);
        RenderingProbe::reset();
        ms.begin(probe, VK_NULL_HANDLE, {});
        ms.end_rendering(probe, VK_NULL_HANDLE);
        CHECK(RenderingProbe::barriers.size() == 2);  // no resolve: only the target's own two before the pass
        for (RenderTarget* t : {&ms, &out}) {         // nothing was recorded
            t->set_color_state(ImageState::Undefined);
            t->set_depth_state(ImageState::Undefined);
        }
    }

    GraphicsPipelineDesc pd;
    pd.vs_spirv = g.tri_vs;
    pd.fs_spirv = g.tri_ps;
    pd.vs_entry = "tri_vs";
    pd.fs_entry = "tri_ps";
    pd.raster.cull = VK_CULL_MODE_NONE;
    pd.depth.depth_test = pd.depth.depth_write = true;
    pd.samples = VK_SAMPLE_COUNT_4_BIT;
    const VkFormat color = ms.color().vk_format();
    pd.color_formats = {&color, 1};
    pd.depth_format = pd.stencil_format = to_vk(ds);
    pd.layout = g.layout;
    const VkPipeline pipe = g.cache.create_graphics(pd);
    Buffer zb;
    CHECK(g.alloc.create_buffer(kSize * kSize * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, MemoryUsage::Readback, zb));
    CHECK(pipe != VK_NULL_HANDLE);
    const DeviceFns& fn = g.ctx.vkd();
    // One pass that clears, draws and resolves; then (`again`) an empty one that loads what the first stored and resolves it.
    for (const bool again : {false, true}) {
        if (!pipe || !zb) break;
        CHECK(g.ctx.immediate_submit([&](VkCommandBuffer cmd) {
            ms.begin(fn, cmd, clear_and_resolve);
            const VkViewport vp{0, 0, static_cast<float>(kSize), static_cast<float>(kSize), 0, 1};
            const VkRect2D sc{{0, 0}, {kSize, kSize}};
            fn.vkCmdSetViewport(cmd, 0, 1, &vp);
            fn.vkCmdSetScissor(cmd, 0, 1, &sc);
            fn.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
            const PushData push{{1, 0, 0, 1}, 0.0f};
            fn.vkCmdPushConstants(cmd, g.layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push);
            fn.vkCmdDraw(cmd, 3, 1, 0, 0);
            ms.end_rendering(fn, cmd);
            if (again) {
                RenderingOps load;
                load.resolve_color = load.resolve_depth = &out;
                load.store_color = load.store_depth = false;
                ms.begin(fn, cmd, load);
                ms.end_rendering(fn, cmd);
            }
            out.transition_depth(fn, cmd, ImageState::TransferSrc);
            VkBufferImageCopy copy{};
            copy.imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
            copy.imageExtent = {kSize, kSize, 1};
            fn.vkCmdCopyImageToBuffer(cmd, out.depth().handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, zb.handle, 1, &copy);
            const CopyImage src{out.color().handle, out.extent(), out.color().vk_format(), VK_IMAGE_ASPECT_COLOR_BIT,
                                out.color_state(), ImageState::ShaderRead};
            const CopyImage dst{g.target.handle, {kSize, kSize}, g.target.vk_format(), VK_IMAGE_ASPECT_COLOR_BIT,
                                ImageState::Undefined, ImageState::TransferSrc};
            cmd_stretch_rect(fn, cmd, src, dst);
            out.set_color_state(ImageState::ShaderRead);
            record_target_readback(g, cmd);
        }));
        CHECK(close_to(g.pixel(32, 32), Rgba{255, 0, 0, 255}));
        CHECK(close_to(g.pixel(2, 2), Rgba{0, 0, 255, 255}));
        int averaged = 0;  // edge pixels: some samples red, some blue
        for (uint32_t x = 0; x < kSize; ++x) averaged += g.pixel(x, 24).r > 20 && g.pixel(x, 24).r < 235;
        CHECK(averaged > 0);
        g.alloc.invalidate(zb.alloc);
        const auto depth_at = [&](uint32_t x, uint32_t y) {
            const uint8_t* texel = static_cast<const uint8_t*>(zb.mapped()) + (static_cast<size_t>(y) * kSize + x) * 4;
            if (ds == Format::D32FS8) {
                float z = 0;
                std::memcpy(&z, texel, 4);
                return z;
            }
            uint32_t z = 0;
            std::memcpy(&z, texel, 4);
            return static_cast<float>(z & 0xFFFFFFu) / 16777215.0f;
        };
        CHECK(depth_at(32, 32) == 0.0f && std::fabs(depth_at(2, 2) - 0.75f) < 1e-6f);
    }
    g.ctx.wait_idle();
    if (pipe) fn.vkDestroyPipeline(g.ctx.device(), pipe, nullptr);
    g.alloc.destroy(zb);
}

// The 16-bit float targets: cleared and drawn as a colour attachment, then sampled, and their texels copied out.
void test_half_targets(Gpu& g) {
    const DeviceFns& fn = g.ctx.vkd();
    struct Case {
        Format format;
        uint32_t channels;
    };
    for (const Case& c : {Case{Format::R16F, 1}, Case{Format::RG16F, 2}}) {
        CHECK(g.ctx.format_supported(to_vk(c.format), VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT));
        RenderTarget rt;
        RenderTargetDesc d;
        d.color = c.format;
        d.width = d.height = kSize;
        d.name = format_info(c.format).name;
        CHECK(rt.init(g.alloc, d, {kSize, kSize}));
        const VkFormat vk = to_vk(c.format);
        GraphicsPipelineDesc pd;
        pd.vs_spirv = g.tri_vs;
        pd.fs_spirv = g.tri_ps;
        pd.vs_entry = "tri_vs";
        pd.fs_entry = "tri_ps";
        pd.raster.cull = VK_CULL_MODE_NONE;
        pd.color_formats = {&vk, 1};
        pd.layout = g.layout;
        const VkPipeline pipe = g.cache.create_graphics(pd);
        const uint32_t texel = format_info(c.format).bytes_per_block;
        Buffer rb;
        CHECK(g.alloc.create_buffer(kSize * kSize * texel, VK_BUFFER_USAGE_TRANSFER_DST_BIT, MemoryUsage::Readback, rb));
        CHECK(pipe != VK_NULL_HANDLE);
        if (pipe && rt.has_color() && rb) {
            g.descriptors.reset();
            CHECK(g.ctx.immediate_submit([&](VkCommandBuffer cmd) {
                ClearValues cv;
                cv.color[0] = 0.25f;
                cv.color[1] = 0.5f;
                rt.begin_rendering(fn, cmd, &cv);
                const PushData push{{1.0f, -300.5f, 0.0f, 1.0f}, 0.0f};  // outside 0..1, signed: a motion vector
                fn.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
                fn.vkCmdPushConstants(cmd, g.layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push);
                fn.vkCmdDraw(cmd, 3, 1, 0, 0);
                rt.end_rendering(fn, cmd);
                rt.transition_color(fn, cmd, ImageState::ShaderRead);
                record_begin(g, cmd, 0, 0, 0);
                record_textured(g, cmd, rt.color(), 0.0f);
                record_end_readback(g, cmd);
                rt.transition_color(fn, cmd, ImageState::TransferSrc);
                VkBufferImageCopy copy{};
                copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                copy.imageExtent = {kSize, kSize, 1};
                fn.vkCmdCopyImageToBuffer(cmd, rt.color().handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb.handle, 1, &copy);
                const VkMemoryBarrier2 mb = memory_barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                                           VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
                cmd_barrier(fn, cmd, {}, {}, std::span<const VkMemoryBarrier2>(&mb, 1));
            }));
            const uint8_t clear_g = c.channels > 1 ? 128 : 0;
            CHECK(close_to(g.pixel(2, 2), Rgba{64, clear_g, 0, 255}));  // missing channels sample as (0, 0, 1)
            CHECK(close_to(g.pixel(32, 32), Rgba{255, 0, 0, 255}));
            g.alloc.invalidate(rb.alloc);
            const auto half = [&](uint32_t x, uint32_t y, uint32_t channel) {
                uint16_t v = 0;
                std::memcpy(&v, static_cast<const uint8_t*>(rb.mapped()) + (static_cast<size_t>(y) * kSize + x) * texel + channel * 2, 2);
                return v;
            };
            CHECK(half(2, 2, 0) == 0x3400 && half(32, 32, 0) == 0x3C00);                             // 0.25, 1.0
            if (c.channels > 1) CHECK(half(2, 2, 1) == 0x3800 && half(32, 32, 1) == 0xDCB2);  // 0.5, -300.5
        }
        g.ctx.wait_idle();
        if (pipe) fn.vkDestroyPipeline(g.ctx.device(), pipe, nullptr);
        g.alloc.destroy(rb);
        rt.shutdown();
    }
}

// Two-sided stencil with dynamic stencil ops: front faces increment, back faces decrement (wrap).
void test_stencil(Gpu& g) {
    const Format ds = pick_depth_stencil_format(g.ctx);
    if (ds == Format::Undefined) return;
    RenderTarget rt;
    RenderTargetDesc d;
    d.color = Format::Undefined;
    d.depth = ds;
    d.width = d.height = kSize;
    CHECK(rt.init(g.alloc, d, {kSize, kSize}));
    GraphicsPipelineDesc pd;
    pd.vs_spirv = g.tri_vs;
    pd.vs_entry = "tri_vs";
    pd.raster.cull = VK_CULL_MODE_NONE;
    pd.depth.stencil_test = true;
    pd.dynamic_stencil_op = true;
    pd.depth_format = to_vk(ds);
    pd.stencil_format = to_vk(ds);
    pd.layout = g.layout;
    pd.raster.front_face = VK_FRONT_FACE_CLOCKWISE;  // the test triangle is clockwise: front facing
    VkPipeline front = g.cache.create_graphics(pd);
    pd.raster.front_face = VK_FRONT_FACE_COUNTER_CLOCKWISE;  // same triangle seen as a back face
    VkPipeline back = g.cache.create_graphics(pd);
    CHECK(front && back);
    Buffer rb;
    CHECK(g.alloc.create_buffer(kSize * kSize, VK_BUFFER_USAGE_TRANSFER_DST_BIT, MemoryUsage::Readback, rb));
    const DeviceFns& fn = g.ctx.vkd();
    CHECK(rt.depth().attachment_view && rt.depth().attachment_view != rt.depth().view);  // depth+stencil view
    if (front && back) {
        CHECK(g.ctx.immediate_submit([&](VkCommandBuffer cmd) {
            ClearValues cv;
            cv.stencil = 0;
            rt.begin_rendering(fn, cmd, &cv);
            fn.vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, 0);
            fn.vkCmdSetStencilCompareMask(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, 0xFF);
            fn.vkCmdSetStencilWriteMask(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, 0xFF);
            fn.vkCmdSetStencilOp(cmd, VK_STENCIL_FACE_FRONT_BIT, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_INCREMENT_AND_WRAP,
                                 VK_STENCIL_OP_KEEP, VK_COMPARE_OP_ALWAYS);
            fn.vkCmdSetStencilOp(cmd, VK_STENCIL_FACE_BACK_BIT, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_DECREMENT_AND_WRAP,
                                 VK_STENCIL_OP_KEEP, VK_COMPARE_OP_ALWAYS);
            fn.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, front);
            fn.vkCmdDraw(cmd, 3, 1, 0, 0);  // +1
            fn.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, back);
            fn.vkCmdDraw(cmd, 3, 1, 0, 0);  // -1
            fn.vkCmdDraw(cmd, 3, 1, 0, 0);  // -1 -> wraps to 255
            rt.end_rendering(fn, cmd);
            rt.transition_depth(fn, cmd, ImageState::TransferSrc);
            VkBufferImageCopy copy{};
            copy.imageSubresource = {VK_IMAGE_ASPECT_STENCIL_BIT, 0, 0, 1};
            copy.imageExtent = {kSize, kSize, 1};
            fn.vkCmdCopyImageToBuffer(cmd, rt.depth().handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb.handle, 1, &copy);
            const VkMemoryBarrier2 mb = memory_barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                                       VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
            cmd_barrier(fn, cmd, {}, {}, std::span<const VkMemoryBarrier2>(&mb, 1));
        }));
        g.alloc.invalidate(rb.alloc);
        const auto* st = static_cast<const uint8_t*>(rb.mapped());
        CHECK(st[32 * kSize + 32] == 255);  // +1 (front) -1 -1 (back), wrapped
        CHECK(st[2 * kSize + 2] == 0);
        std::printf("  two-sided stencil: inside %u, outside %u\n", st[32 * kSize + 32], st[2 * kSize + 2]);
    }
    g.ctx.wait_idle();
    if (front) fn.vkDestroyPipeline(g.ctx.device(), front, nullptr);
    if (back) fn.vkDestroyPipeline(g.ctx.device(), back, nullptr);
    g.alloc.destroy(rb);
    rt.shutdown();
}

// The depth offset a D3D9 bias really gives on D32F, at a far and a near depth. With a constant and exact unit of
// VK_EXT_depth_bias_control it is the D3D9 value at both; the plain command gives it only from depth 0.5 on, and an
// eighth of it at 0.1.
void test_depth_bias_offset(Gpu& g) {
    RenderTarget rt;
    RenderTargetDesc d;
    d.color = Format::Undefined;
    d.depth = Format::D32F;
    d.width = d.height = kSize;
    CHECK(rt.init(g.alloc, d, {kSize, kSize}));
    GraphicsPipelineDesc pd;
    pd.vs_spirv = g.tri_vs;
    pd.vs_entry = "tri_vs";
    pd.raster.cull = VK_CULL_MODE_NONE;
    pd.raster.depth_bias = true;
    pd.depth.depth_test = pd.depth.depth_write = true;
    pd.depth.depth_op = VK_COMPARE_OP_ALWAYS;
    pd.depth_format = to_vk(Format::D32F);
    pd.layout = g.layout;
    const VkPipeline pipe = g.cache.create_graphics(pd);
    Buffer rb;
    CHECK(g.alloc.create_buffer(kSize * kSize * sizeof(float), VK_BUFFER_USAGE_TRANSFER_DST_BIT, MemoryUsage::Readback, rb));
    CHECK(pipe != VK_NULL_HANDLE);
    const DeviceFns& fn = g.ctx.vkd();
    constexpr float kBias = 0.001f;
    const auto offset_at = [&](const DeviceFns& bias_fn, DepthBiasUnit unit, float depth) {
        CHECK(g.ctx.immediate_submit([&](VkCommandBuffer cmd) {
            rt.begin_rendering(fn, cmd, LoadOp::Clear);
            const VkViewport vp{0, 0, static_cast<float>(kSize), static_cast<float>(kSize), depth, depth};
            fn.vkCmdSetViewport(cmd, 0, 1, &vp);
            cmd_set_d3d9_depth_bias(bias_fn, cmd, kBias, 0.0f, Format::D32F, unit);
            fn.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
            fn.vkCmdDraw(cmd, 3, 1, 0, 0);
            rt.end_rendering(fn, cmd);
            rt.transition_depth(fn, cmd, ImageState::TransferSrc);
            VkBufferImageCopy copy{};
            copy.imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
            copy.imageExtent = {kSize, kSize, 1};
            fn.vkCmdCopyImageToBuffer(cmd, rt.depth().handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb.handle, 1, &copy);
            const VkMemoryBarrier2 mb = memory_barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                                       VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
            cmd_barrier(fn, cmd, {}, {}, std::span<const VkMemoryBarrier2>(&mb, 1));
        }));
        g.alloc.invalidate(rb.alloc);
        return static_cast<const float*>(rb.mapped())[32 * kSize + 32] - depth;
    };
    const auto is = [](float offset, float expected) { return std::fabs(offset - expected) < 1e-6f; };
    if (pipe) {
        DeviceFns plain = fn;
        plain.vkCmdSetDepthBias2EXT = nullptr;
        const float far_plain = offset_at(plain, {}, 0.9f), near_plain = offset_at(plain, {}, 0.1f);
        CHECK(is(far_plain, kBias) && is(near_plain, kBias / 8.0f));
        const DeviceCaps& caps = g.ctx.caps();
        CHECK((fn.vkCmdSetDepthBias2EXT != nullptr) == driver_offers(g.ctx, VK_EXT_DEPTH_BIAS_CONTROL_EXTENSION_NAME));
        std::printf("  depth bias %.6f: plain command %.6f at 0.9, %.6f at 0.1", static_cast<double>(kBias),
                    static_cast<double>(far_plain), static_cast<double>(near_plain));
        if (fn.vkCmdSetDepthBias2EXT) {
            const float far_unit = offset_at(fn, caps.depth_bias_unit, 0.9f), near_unit = offset_at(fn, caps.depth_bias_unit, 0.1f);
            std::printf("; VK_EXT_depth_bias_control (representation %d, exact %d) %.6f, %.6f\n",
                        static_cast<int>(caps.depth_bias_unit.representation), caps.depth_bias_unit.exact,
                        static_cast<double>(far_unit), static_cast<double>(near_unit));
            const bool constant = caps.depth_bias_unit.representation != VK_DEPTH_BIAS_REPRESENTATION_LEAST_REPRESENTABLE_VALUE_FORMAT_EXT;
            if (constant && caps.depth_bias_unit.exact) CHECK(is(far_unit, kBias) && is(near_unit, kBias));
        } else {
            std::printf("; VK_EXT_depth_bias_control not offered\n");
        }
    }
    g.ctx.wait_idle();
    if (pipe) fn.vkDestroyPipeline(g.ctx.device(), pipe, nullptr);
    g.alloc.destroy(rb);
    rt.shutdown();
}

void test_timer(Gpu& g) {
    GpuTimer timer;
    if (!timer.init(g.ctx, 2)) {
        std::printf("  timestamps: graphics queue has no timestampValidBits, skipped\n");
        return;
    }
    const float green[4] = {0, 1, 0, 1};
    for (int run = 0; run < 2; ++run) {
        CHECK(g.ctx.immediate_submit([&](VkCommandBuffer cmd) {
            timer.begin_frame(cmd, 0);
            const uint32_t all = timer.begin_scope(cmd, "frame");
            const uint32_t draw = timer.begin_scope(cmd, "triangle");
            record_begin(g, cmd, 0, 0, 1);
            for (int i = 0; i < 200; ++i) record_triangle(g, cmd, green);
            g.ctx.vkd().vkCmdEndRendering(cmd);
            timer.end_scope(cmd, draw);
            for (int part = 0; part < 2; ++part) {  // a repeated name
                const GpuTimerScope again(&timer, cmd, "repeated");
                record_begin(g, cmd, 0, 0, 1);
                record_triangle(g, cmd, green);
                g.ctx.vkd().vkCmdEndRendering(cmd);
            }
            const GpuTimerScope none(nullptr, cmd, "none");  // no timer: records nothing
            timer.end_scope(cmd, all);
        }));
        CHECK(timer.collect(0));  // the submit has completed: no stall
        const auto& r = timer.results();
        CHECK(r.size() == 3);
        if (r.size() == 3) {
            CHECK(r[0].name == "frame" && r[1].name == "triangle" && r[2].name == "repeated");
            CHECK(r[2].begin_ticks >= r[1].end_ticks && r[2].end_ticks <= r[0].end_ticks);  // back to back: no overlap
            CHECK(r[2].ms > 0.0 && r[1].ms + r[2].ms <= r[0].ms);
            CHECK(r[0].end_ticks > r[0].begin_ticks && r[1].end_ticks > r[1].begin_ticks);
            CHECK(r[1].begin_ticks >= r[0].begin_ticks && r[1].end_ticks <= r[0].end_ticks);
            CHECK(r[0].ms > 0.0 && r[1].ms > 0.0);
            if (run == 1)
                std::printf("  timestamps: frame %.4f ms, 200 triangles %.4f ms (%u valid bits, %.2f ns/tick)\n", r[0].ms,
                            r[1].ms, g.ctx.caps().timestamp_valid_bits, static_cast<double>(g.ctx.caps().timestamp_period_ns));
        }
    }
    timer.shutdown();
}

// #1962: the markers come back from the GPU, and while a pass is stuck (it waits for an event the test sets later) they
// name it: begun, not ended, everything after it not begun.
void test_breadcrumbs(Gpu& g, bool extension) {
    if (extension && !g.ctx.vkd().vkCmdWriteBufferMarkerAMD) {
        std::printf("  breadcrumbs: no VK_AMD_buffer_marker, only the portable markers tested\n");
        return;
    }
    const DeviceFns& fn = g.ctx.vkd();
    FrameRing ring;
    FrameRingDesc rd;
    rd.frames_in_flight = 2;
    Breadcrumbs crumbs;
    CHECK(ring.init(g.ctx, g.alloc, rd) && crumbs.init(g.ctx, g.alloc, 2, 4, extension));
    CHECK(crumbs.read().empty());
    const auto eci = vk_struct<VkEventCreateInfo>(VK_STRUCTURE_TYPE_EVENT_CREATE_INFO);
    VkEvent go = VK_NULL_HANDLE;
    CHECK(fn.vkCreateEvent(g.ctx.device(), &eci, nullptr, &go) == VK_SUCCESS);
    const float green[4] = {0, 1, 0, 1};
    const auto frame = [&](uint64_t number, bool stuck) {
        Frame* f = ring.begin_frame();
        CHECK(f != nullptr);
        if (!f) return;
        const VkCommandBuffer cmd = f->cmd();
        crumbs.begin_frame(f->slot(), number);
        const PassMarks marks{g.ctx, nullptr, &crumbs};
        {
            const GpuPassScope outer(marks, cmd, "frame");
            for (const char* pass : {"first", "second", "third", "past the limit"}) {
                const GpuPassScope scope(marks, cmd, pass);
                if (stuck && std::strcmp(pass, "second") == 0)
                    fn.vkCmdWaitEvents(cmd, 1, &go, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, nullptr, 0, nullptr, 0, nullptr);
                if (std::strcmp(pass, "second") == 0)
                    for (int twice = 0; twice < 2; ++twice) crumbs.note_effect("MESHGLOSS");
                record_begin(g, cmd, 0, 0, 1);
                record_triangle(g, cmd, green);
                fn.vkCmdEndRendering(cmd);
            }
            crumbs.note_effect("in the frame, outside its passes");
        }
        crumbs.end_frame(cmd);
        CHECK(ring.end_frame(*f));
    };
    const auto text = [&] {
        std::string out;
        for (const BreadcrumbFrame& f : crumbs.read()) {
            out += std::to_string(f.frame) + ":";
            for (const Breadcrumb& c : f.passes) out += " " + c.pass + (c.ended ? "=ended" : c.begun ? "=open" : "=waiting");
            out += "\n";
        }
        return out;
    };
    const std::string done = " frame=ended first=ended second=ended third=ended\n";
    for (uint64_t n = 5; n < 8; ++n) frame(n, false);  // the third reuses the first one's slot
    CHECK(ring.wait_idle() && text() == "6:" + done + "7:" + done);

    frame(8, true);
    const std::string stuck = "7:" + done + "8: frame=open first=ended second=open third=waiting\n";
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);  // far below the driver's time limit
    while (text() != stuck && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));  // time for a later marker to come through, if one could
    CHECK(text() == stuck);
    const std::vector<BreadcrumbFrame> frames = crumbs.read();
    const OpenPass open = open_pass(frames);
    CHECK(open.pass && open.pass->pass == "second" && open.frame->frame == 8);
    CHECK(open.pass && open.pass->effects == std::vector<std::string>{"MESHGLOSS"});
    CHECK(fn.vkSetEvent(g.ctx.device(), go) == VK_SUCCESS);
    CHECK(ring.wait_idle() && text() == "7:" + done + "8:" + done);

    // What a frame's worth of markers costs the GPU (the budget in #1962 is 0.05 ms a frame).
    Breadcrumbs many;
    GpuTimer timer;
    if (many.init(g.ctx, g.alloc, 1, 64, extension) && timer.init(g.ctx, 1)) {
        CHECK(g.ctx.immediate_submit([&](VkCommandBuffer cmd) {
            timer.begin_frame(cmd, 0);
            many.begin_frame(0, 1);
            const GpuTimerScope time(&timer, cmd, "markers");
            for (int i = 0; i < 32; ++i) {
                const GpuPassScope scope({g.ctx, nullptr, &many}, cmd, "pass");
            }
        }));
        CHECK(timer.collect(0) && timer.results().size() == 1);
        if (!timer.results().empty())
            std::printf("  breadcrumbs (%s): 32 passes cost %.4f ms of GPU time\n", extension ? "VK_AMD_buffer_marker" : "portable", timer.results()[0].ms);
    }
    CHECK(!g.ctx.device_lost() && g.ctx.read_device_fault().status != DeviceFault::Status::Read);
    fn.vkDestroyEvent(g.ctx.device(), go, nullptr);
}

void test_pipeline_feedback(Gpu& g) {
    PipelineCache fresh;  // empty, in memory only
    CHECK(fresh.init(g.ctx));
    const VkFormat color = VK_FORMAT_R8G8B8A8_UNORM;
    GraphicsPipelineDesc d;
    d.vs_spirv = g.tri_vs;
    d.fs_spirv = g.tri_ps;
    d.vs_entry = "tri_vs";
    d.fs_entry = "tri_ps";
    d.raster.cull = VK_CULL_MODE_NONE;
    d.color_formats = {&color, 1};
    d.layout = g.layout;
    PipelineFeedback f1, f2;
    d.feedback = &f1;
    VkPipeline p1 = fresh.create_graphics(d);
    d.feedback = &f2;
    VkPipeline p2 = fresh.create_graphics(d);
    CHECK(p1 && p2);
    CHECK(f1.stage_count == 2 && f2.stage_count == 2);
    std::printf("  pipeline feedback: first valid=%d hit=%d %.3f ms, second valid=%d hit=%d %.3f ms\n", f1.valid(),
                f1.cache_hit(), f1.duration_ms(), f2.valid(), f2.cache_hit(), f2.duration_ms());
    if (f2.valid()) {
        CHECK(!f1.cache_hit());
        if (!f2.cache_hit()) std::printf("  pipeline feedback: driver does not report APPLICATION_PIPELINE_CACHE_HIT\n");
    } else {
        std::printf("  pipeline feedback: driver leaves feedback invalid\n");
    }
    ComputePipelineDesc cd;
    const std::vector<uint32_t> cs = spirv_from_bytes({g_cs_main, sizeof(g_cs_main)});
    VkDescriptorSetLayoutBinding b{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    auto lci = vk_struct<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    lci.bindingCount = 1;
    lci.pBindings = &b;
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    CHECK(g.ctx.vkd().vkCreateDescriptorSetLayout(g.ctx.device(), &lci, nullptr, &dsl) == VK_SUCCESS);
    VkPipelineLayout cl = create_pipeline_layout(g.ctx, {&dsl, 1}, 0, 0);
    PipelineFeedback fc;
    cd.cs_spirv = cs;
    cd.entry = "cs_main";
    cd.layout = cl;
    cd.feedback = &fc;
    VkPipeline pc = fresh.create_compute(cd);
    CHECK(pc && fc.stage_count == 1);
    // Cache-level stats: every creation is counted, also without a per-desc feedback pointer.
    d.feedback = nullptr;
    VkPipeline p3 = fresh.create_graphics(d);
    CHECK(p3 != VK_NULL_HANDLE);
    const PipelineCacheStats st = fresh.stats();
    std::printf("  pipeline cache stats: %llu created, %llu hits, %llu misses, %llu unknown, %.3f ms\n",
                static_cast<unsigned long long>(st.created), static_cast<unsigned long long>(st.hits),
                static_cast<unsigned long long>(st.misses), static_cast<unsigned long long>(st.unknown), st.total_ms);
    CHECK(st.created == 4 && st.failed == 0 && st.hits + st.misses + st.unknown == 4);
    if (f1.valid()) CHECK(st.misses >= 1);
    if (f2.valid() && f2.cache_hit()) CHECK(st.hits >= 1);
    CHECK(st.total_ms >= 0.0);
    fresh.reset_stats();
    CHECK(fresh.stats().created == 0 && fresh.stats().hits == 0);
    CHECK(g.cache.stats().created > 0);  // the shared cache counted make_pipelines etc.
    const DeviceFns& fn = g.ctx.vkd();
    for (VkPipeline p : {p1, p2, pc, p3})
        if (p) fn.vkDestroyPipeline(g.ctx.device(), p, nullptr);
    fn.vkDestroyPipelineLayout(g.ctx.device(), cl, nullptr);
    fn.vkDestroyDescriptorSetLayout(g.ctx.device(), dsl, nullptr);
    fresh.shutdown(false);
}

// forget() before destroy, and the partial re-upload guard on the transfer queue.
void test_upload_lifetime(Gpu& g) {
    Uploader up;
    CHECK(up.init(g.ctx, g.alloc));
    std::vector<uint8_t> data(4096, 0x5A);
    Buffer b;
    CHECK(g.alloc.create_buffer(data.size(), VK_BUFFER_USAGE_TRANSFER_DST_BIT, MemoryUsage::GpuOnly, b));
    const UploadTicket t = up.upload_buffer(b, 0, data);
    CHECK(t);
    up.forget(b.handle);  // waits for the copy and drops the pending acquire
    CHECK(up.is_complete(t));
    g.alloc.destroy(b);
    AcquireResult acq{};
    CHECK(g.ctx.immediate_submit([&](VkCommandBuffer cmd) { acq = up.record_acquires(cmd); }));
    CHECK(acq.barriers == 0);

    if (up.dedicated_queue()) {
        // Ownership is tracked at submit: a partial upload right after a whole one (release
        // submitted, record_acquires not run yet) is rejected too.
        Buffer d;
        CHECK(g.alloc.create_buffer(data.size(), VK_BUFFER_USAGE_TRANSFER_DST_BIT, MemoryUsage::GpuOnly, d));
        const UploadTicket td = up.upload_buffer(d, 0, data);
        CHECK(td);
        std::printf("  (an upload_buffer partial re-upload error is expected next)\n");
        std::fflush(stdout);
        CHECK(!up.upload_buffer(d, 16, std::span<const uint8_t>(data.data(), 64)));
        CHECK(up.finish(td));
        up.forget(d.handle);
        g.alloc.destroy(d);

        Buffer c;
        CHECK(g.alloc.create_buffer(data.size(), VK_BUFFER_USAGE_TRANSFER_DST_BIT, MemoryUsage::GpuOnly, c));
        const UploadTicket t1 = up.upload_buffer(c, 0, data);
        CHECK(t1 && up.finish(t1));  // now owned by graphics
        std::printf("  (an upload_buffer partial re-upload error is expected next)\n");
        std::fflush(stdout);
        CHECK(!up.upload_buffer(c, 16, std::span<const uint8_t>(data.data(), 64)));
        const UploadTicket t2 = up.upload_buffer(c, 0, data);  // whole overwrite is fine
        CHECK(t2 && up.finish(t2));
        up.forget(c.handle);
        g.alloc.destroy(c);
    }
    up.shutdown();
}

// `bytes` of whatever record(cmd, readback buffer) copies.
template <class Record>
std::vector<uint8_t> read_back(Gpu& g, uint64_t bytes, Record&& record) {
    Buffer rb;
    CHECK(g.alloc.create_buffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, MemoryUsage::Readback, rb));
    CHECK(g.ctx.immediate_submit([&](VkCommandBuffer cmd) {
        record(cmd, rb.handle);
        const VkMemoryBarrier2 mb = memory_barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                                   VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
        cmd_barrier(g.ctx.vkd(), cmd, {}, {}, std::span<const VkMemoryBarrier2>(&mb, 1));
    }));
    g.alloc.invalidate(rb.alloc);
    const auto* p = static_cast<const uint8_t*>(rb.mapped());
    std::vector<uint8_t> out(p, p + bytes);
    g.alloc.destroy(rb);
    return out;
}

std::vector<uint8_t> read_buffer(Gpu& g, const Buffer& b) {
    return read_back(g, b.size, [&](VkCommandBuffer cmd, VkBuffer out) {
        const VkBufferCopy c{0, 0, b.size};
        g.ctx.vkd().vkCmdCopyBuffer(cmd, b.handle, out, 1, &c);
    });
}

// Every mip of every layer of `img` (in ShaderRead, left in TransferSrc) in upload_image_chain order.
std::vector<uint8_t> read_image_chain(Gpu& g, const Image& img, uint64_t bytes) {
    std::vector<VkBufferImageCopy> regions;
    uint64_t pos = 0;
    for (uint32_t l = 0; l < img.layers; ++l)
        for (uint32_t m = 0; m < img.mips; ++m) {
            VkBufferImageCopy r{};
            r.bufferOffset = pos;
            r.imageSubresource = {img.aspect, m, l, 1};
            r.imageExtent = {mip_extent(img.width, m), mip_extent(img.height, m), mip_extent(img.depth, m)};
            regions.push_back(r);
            pos += volume_mip_size(img.format, img.width, img.height, img.depth, m);
        }
    CHECK(pos == bytes);
    return read_back(g, bytes, [&](VkCommandBuffer cmd, VkBuffer out) {
        cmd_barrier(g.ctx.vkd(), cmd, transition(img.handle, ImageState::ShaderRead, ImageState::TransferSrc, img.range()));
        g.ctx.vkd().vkCmdCopyImageToBuffer(cmd, img.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, out,
                                           static_cast<uint32_t>(regions.size()), regions.data());
    });
}

// #1958 Uploads sharing one submit: contents, and every way an open batch gets submitted.
void test_upload_batch(Gpu& g, bool use_transfer_queue) {
    Uploader up;
    UploaderDesc ud;
    ud.ring_bytes = 1ull << 20;  // 256 KiB chunks
    ud.use_transfer_queue = use_transfer_queue;
    CHECK(up.init(g.ctx, g.alloc, ud));
    auto pattern = [](uint64_t n, uint32_t seed) {
        std::vector<uint8_t> d(static_cast<size_t>(n));
        for (size_t i = 0; i < d.size(); ++i) d[i] = static_cast<uint8_t>((i * 131 + seed * 17) >> 3);
        return d;
    };
    auto make_buffer = [&](VkDeviceSize n) {
        Buffer b;
        CHECK(g.alloc.create_buffer(n, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, MemoryUsage::GpuOnly, b));
        return b;
    };
    auto make_image = [&](uint32_t w, uint32_t h, uint32_t depth, uint32_t mips, uint32_t layers) {
        ImageDesc d;
        d.width = w;
        d.height = h;
        d.depth = depth;
        d.mips = mips;
        d.layers = layers;
        d.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        Image img;
        CHECK(g.alloc.create_image(d, img));
        return img;
    };
    auto drop_buffer = [&](Buffer& b) {
        up.forget(b.handle);
        g.alloc.destroy(b);
    };
    auto drop_image = [&](Image& img) {
        up.forget(img.handle);
        g.alloc.destroy(img);
    };
    auto submits = [&] { return up.stats().submits; };

    // Buffers, a mipped 2D image, a mipped array and a mipped volume in one submit, byte-identical.
    {
        Buffer a = make_buffer(4096), b = make_buffer(1000);
        Image flat = make_image(64, 32, 1, 0, 1), array = make_image(16, 16, 1, 0, 6), volume = make_image(8, 8, 8, 0, 1);
        const auto da = pattern(4096, 1), db = pattern(1000, 2);
        const auto df = pattern(mip_chain_size(flat.format, 64, 32, flat.mips), 3);
        const auto dr = pattern(mip_chain_size(array.format, 16, 16, array.mips, 6), 4);
        const auto dv = pattern(volume_chain_size(volume.format, 8, 8, 8, volume.mips), 5);
        CHECK(flat.mips == 7 && array.mips == 5 && volume.mips == 4);
        UploadBatch batch(up);
        const UploadTicket t = up.upload_buffer(a, 0, da, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, &batch);
        CHECK(t && !up.ready(t));
        CHECK(up.upload_buffer(b, 0, db, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, &batch).value == t.value);
        CHECK(up.upload_image_chain(flat, df, ImageState::ShaderRead, &batch).value == t.value);
        CHECK(up.upload_image_chain(array, dr, ImageState::ShaderRead, &batch).value == t.value);
        CHECK(up.upload_image_chain(volume, dv, ImageState::ShaderRead, &batch).value == t.value);
        CHECK(submits() == 0);
        CHECK(batch.submit() && submits() == 1);
        CHECK(batch.submit() && submits() == 1);  // nothing open
        CHECK(up.finish(t) && up.ready(t) && submits() == 1);
        CHECK(up.stats().uploads == 5 && up.stats().bytes == da.size() + db.size() + df.size() + dr.size() + dv.size());
        CHECK(read_buffer(g, a) == da && read_buffer(g, b) == db);
        CHECK(read_image_chain(g, flat, df.size()) == df);
        CHECK(read_image_chain(g, array, dr.size()) == dr);
        CHECK(read_image_chain(g, volume, dv.size()) == dv);
        for (Buffer* x : {&a, &b}) drop_buffer(*x);
        for (Image* x : {&flat, &array, &volume}) drop_image(*x);
    }
    // Some subresources only (no single mip x layer block), one listed twice, and none.
    {
        Image img = make_image(4, 4, 1, 2, 2);
        const auto m0 = pattern(64, 6), m1 = pattern(16, 7);
        const SubresourceData corner[] = {{0, 0, m0}, {1, 1, m1}}, rest[] = {{1, 0, m1}, {0, 1, m0}};
        const SubresourceData twice[] = {{0, 0, m0}, {0, 0, m0}};
        CHECK(up.finish(up.upload_image(img, corner)) && up.finish(up.upload_image(img, rest)));
        std::vector<uint8_t> want;
        for (const auto* d : {&m0, &m1, &m0, &m1}) want.insert(want.end(), d->begin(), d->end());
        CHECK(read_image_chain(g, img, want.size()) == want);
        std::printf("  (an upload_image listed-twice error is expected next)\n");
        std::fflush(stdout);
        CHECK(!up.upload_image(img, twice) && !up.upload_image(img, {}));
        drop_image(img);
    }
    // Larger than a chunk and than the ring: partial submits inside a batch, the last part left open.
    {
        Image big = make_image(1024, 512, 1, 0, 1);
        const auto d = pattern(mip_chain_size(big.format, 1024, 512, big.mips), 8);
        UploadBatch batch(up);
        const UploadTicket t = up.upload_image_chain(big, d, ImageState::ShaderRead, &batch);
        CHECK(t && batch.submit() && up.finish(t));
        CHECK(read_image_chain(g, big, d.size()) == d);
        drop_image(big);
    }
    // A quarter of the ring staged submits the batch without being asked.
    {
        Buffer b = make_buffer(256 * 1024);
        UploadBatch batch(up);
        const uint64_t before = submits();
        CHECK(up.upload_buffer(b, 0, pattern(b.size, 9), VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, &batch));
        CHECK(submits() == before + 1);
        drop_buffer(b);
    }
    // Each of these submits an open batch; the batch object itself is only submitted by its destructor.
    {
        Buffer b = make_buffer(256), other = make_buffer(256);
        UploadBatch batch(up);
        uint32_t seed = 10;
        auto open = [&](std::vector<uint8_t>& data) {
            data = pattern(b.size, seed++);
            const uint64_t before = submits();
            const UploadTicket t = up.upload_buffer(b, 0, data, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, &batch);
            CHECK(t && !up.ready(t) && submits() == before);
            return t;
        };
        std::vector<uint8_t> data;
        uint64_t n = submits();
        CHECK(up.wait(open(data)) && submits() == ++n);
        CHECK(g.ctx.immediate_submit([&](VkCommandBuffer cmd) { up.record_acquires(cmd); }));
        CHECK(read_buffer(g, b) == data);
        CHECK(up.finish(open(data)) && submits() == ++n);
        CHECK(read_buffer(g, b) == data);
        const UploadTicket polled = open(data);  // a poll loop makes progress without anyone else
        while (!up.is_complete(polled)) std::this_thread::yield();
        CHECK(submits() == ++n && up.finish(polled));
        const UploadTicket framed = open(data);
        CHECK(g.ctx.immediate_submit([&](VkCommandBuffer cmd) { up.record_acquires(cmd); }));
        CHECK(submits() == ++n && up.finish(framed) && read_buffer(g, b) == data);
        const UploadTicket joined = open(data);  // a plain upload takes the open batch along
        const UploadTicket plain = up.upload_buffer(other, 0, data);
        CHECK(plain.value == joined.value && submits() == ++n && up.finish(plain));
        const UploadTicket dropped = open(data);
        up.forget(b.handle);  // submits, waits, drops the acquire: the buffer can go
        CHECK(submits() == ++n && up.is_complete(dropped));
        AcquireResult acq{};
        CHECK(g.ctx.immediate_submit([&](VkCommandBuffer cmd) { acq = up.record_acquires(cmd); }));
        CHECK(acq.barriers == 0);
        g.alloc.destroy(b);
        drop_buffer(other);
    }
    // One destination twice in an open batch (disjoint mips): the first upload goes out alone.
    {
        Image img = make_image(4, 4, 1, 2, 1);
        const auto want = pattern(64 + 16, 30);
        const std::span<const uint8_t> all(want);
        const SubresourceData m0{0, 0, all.first(64)}, m1{1, 0, all.subspan(64)};
        UploadBatch batch(up);
        const uint64_t before = submits();
        const UploadTicket t0 = up.upload_image(img, {&m0, 1}, ImageState::ShaderRead, &batch);
        const UploadTicket t1 = up.upload_image(img, {&m1, 1}, ImageState::ShaderRead, &batch);
        CHECK(t0 && t1.value == t0.value + 1 && submits() == before + 1);
        CHECK(batch.submit() && submits() == before + 2 && up.finish(t1));
        CHECK(read_image_chain(g, img, want.size()) == want);
        drop_image(img);
    }
    // A failed submit fails every ticket already given out, for good, and the batch says so.
    {
        Buffer a = make_buffer(256), b = make_buffer(256);
        const auto d = pattern(256, 40);
        UploadBatch batch(up);
        const UploadTicket lost = up.upload_buffer(a, 0, d, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, &batch);
        CHECK(lost);
        std::printf("  (an injected upload failure message is expected next)\n");
        std::fflush(stdout);
        up.inject_faults_for_testing(1);
        CHECK(!batch.submit());
        const UploadTicket next = up.upload_buffer(b, 0, d, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, &batch);
        CHECK(next.value > lost.value && batch.submit() && up.finish(next) && up.ready(next));
        CHECK(!up.wait(lost) && !up.finish(lost) && !up.is_complete(lost) && !up.ready(lost));
        CHECK(read_buffer(g, b) == d);
        // The failed submit was a partial one of somebody else's large upload: the open batch went with it.
        Buffer big = make_buffer(2u << 20);
        const UploadTicket shared = up.upload_buffer(a, 0, d, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, &batch);
        up.inject_faults_for_testing(1);
        CHECK(shared && !up.upload_buffer(big, 0, pattern(big.size, 41)) && !batch.submit() && !up.ready(shared));
        for (Buffer* x : {&a, &b, &big}) drop_buffer(*x);
    }
    // Teardown with a batch open: shutdown submits and waits; the batch object goes after it.
    Buffer last = make_buffer(256);
    {
        UploadBatch batch(up);
        const auto d = pattern(256, 50);
        CHECK(up.upload_buffer(last, 0, d, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, &batch));
        up.shutdown();
        CHECK(batch.submit());
    }
    g.alloc.destroy(last);
}

// Device-loss-like failures through the injection hook: failed submits (final and partial) fail
// the whole upload, and a stuck timeline makes a ring-space wait return instead of spinning.
void test_upload_faults(Gpu& g) {
    Uploader up;
    UploaderDesc ud;
    ud.ring_bytes = 1ull << 20;  // chunks of 256 KiB: a 2 MiB upload needs partial submits
    CHECK(up.init(g.ctx, g.alloc, ud));
    constexpr size_t kBig = 2u << 20, kSmall = 600u * 1024;
    std::vector<uint8_t> data(kBig);
    for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<uint8_t>(i * 7 + 3);
    Buffer a, b, c;
    for (Buffer* x : {&a, &c})
        CHECK(g.alloc.create_buffer(kBig, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                    MemoryUsage::GpuOnly, *x));
    CHECK(g.alloc.create_buffer(kSmall, VK_BUFFER_USAGE_TRANSFER_DST_BIT, MemoryUsage::GpuOnly, b));
    const std::span<const uint8_t> big(data), small(data.data(), kSmall);
    std::printf("  (upload failure messages are expected next)\n");
    std::fflush(stdout);
    // Overflow-safe bounds: dst_offset + size would wrap.
    CHECK(!up.upload_buffer(b, ~VkDeviceSize{0} - 8, small.first(64)));
    // Final submit fails -> ticket 0.
    up.inject_faults_for_testing(1);
    CHECK(!up.upload_buffer(b, 0, small));
    // First partial submit of a multi-chunk upload fails -> the whole upload fails (ticket 0).
    up.inject_faults_for_testing(1);
    CHECK(!up.upload_buffer(a, 0, big));
    // Recovered: the abandoned ring space retires and uploads work again.
    up.inject_faults_for_testing(0);
    const UploadTicket t0 = up.upload_buffer(a, 0, big);
    CHECK(t0 && up.finish(t0));
    const UploadTicket t1 = up.upload_buffer(b, 0, small);  // holds 600 KiB of the ring
    CHECK(t1);
    // "Device lost": the timeline stops advancing and waits fail. The next upload fills the rest of
    // the ring, submits it, then has to wait for t1's space: it must give up, not spin.
    up.inject_faults_for_testing(0, true);
    CHECK(!up.upload_buffer(c, 0, big));
    up.inject_faults_for_testing(0);
    CHECK(up.finish(t1));
    const UploadTicket t2 = up.upload_buffer(c, 0, big);
    CHECK(t2 && up.finish(t2));
    // Content check of the recovered uploads.
    Buffer rb;
    CHECK(g.alloc.create_buffer(kBig * 2, VK_BUFFER_USAGE_TRANSFER_DST_BIT, MemoryUsage::Readback, rb));
    CHECK(g.ctx.immediate_submit([&](VkCommandBuffer cmd) {
        const VkBufferCopy c0{0, 0, kBig};
        const VkBufferCopy c1{0, kBig, kBig};
        g.ctx.vkd().vkCmdCopyBuffer(cmd, a.handle, rb.handle, 1, &c0);
        g.ctx.vkd().vkCmdCopyBuffer(cmd, c.handle, rb.handle, 1, &c1);
        const VkMemoryBarrier2 mb = memory_barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                                   VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
        cmd_barrier(g.ctx.vkd(), cmd, {}, {}, std::span<const VkMemoryBarrier2>(&mb, 1));
    }));
    g.alloc.invalidate(rb.alloc);
    const auto* p = static_cast<const uint8_t*>(rb.mapped());
    CHECK(std::memcmp(p, data.data(), kBig) == 0 && std::memcmp(p + kBig, data.data(), kBig) == 0);
    g.alloc.destroy(rb);
    for (Buffer* x : {&a, &b, &c}) {
        up.forget(x->handle);
        g.alloc.destroy(*x);
    }
    up.shutdown();
}

// Pools never grow for a layout that cannot fit an empty pool, and max_pools caps growth.
void test_descriptor_limits(Gpu& g) {
    const DeviceFns& fn = g.ctx.vkd();
    auto make_layout = [&](VkDescriptorType type, uint32_t count) {
        VkDescriptorSetLayoutBinding b{0, type, count, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        auto ci = vk_struct<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
        ci.bindingCount = 1;
        ci.pBindings = &b;
        VkDescriptorSetLayout l = VK_NULL_HANDLE;
        CHECK(fn.vkCreateDescriptorSetLayout(g.ctx.device(), &ci, nullptr, &l) == VK_SUCCESS);
        return l;
    };
    const VkDescriptorSetLayout sampled = make_layout(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1);  // ratio 0
    const VkDescriptorSetLayout wide = make_layout(VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1024);
    const VkDescriptorSetLayout ubo = make_layout(VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1);
    std::printf("  (DescriptorAllocator never-fit / exhaustion errors may follow)\n");
    std::fflush(stdout);
    for (VkDescriptorSetLayout layout : {sampled, wide}) {
        DescriptorPoolRatios r;
        r.sets = 4;
        r.uniform_buffers = 1;
        r.combined_image_samplers = 1;  // far fewer than `wide` needs; no sampled images at all
        r.storage_buffers = 0;
        DescriptorAllocator da;
        CHECK(da.init(g.ctx, r));
        uint32_t got = 0;
        for (int i = 0; i < 100; ++i) got += da.allocate(layout) ? 1u : 0u;
        CHECK(da.failed_allocations() + got == 100);
        if (layout == wide) {
            // Cannot fit an empty pool on any driver: fails every time without adding pools.
            CHECK(got == 0);
            CHECK(da.pool_count() == 1);
        } else {
            // Byte-budget pools (e.g. AMD) may serve a type the ratios omit; growth stays capped.
            CHECK(got != 0 || da.pool_count() == 1);
            CHECK(da.pool_count() <= r.max_pools);
        }
        std::printf("  descriptor never-fit (%s): %u of 100 allocated by the driver, %zu pool(s)\n",
                    layout == sampled ? "zero ratio" : "too wide", got, da.pool_count());
        CHECK(da.allocate(ubo) != VK_NULL_HANDLE);  // a fitting layout still works
        da.shutdown();
    }
    {
        DescriptorPoolRatios r;
        r.sets = 2;
        r.max_pools = 3;
        DescriptorAllocator da;
        CHECK(da.init(g.ctx, r));
        uint32_t got = 0;
        for (int i = 0; i < 20; ++i) got += da.allocate(g.layouts.constants()) ? 1u : 0u;
        CHECK(got >= 6);
        CHECK(da.pool_count() <= 3);
        da.reset();
        CHECK(da.allocate(g.layouts.constants()) != VK_NULL_HANDLE);
        CHECK(da.pool_count() <= 3);
        std::printf("  descriptor exhaustion: %u of 20 allocated, %zu pools (cap 3)\n", got, da.pool_count());
        da.shutdown();
    }
    fn.vkDestroyDescriptorSetLayout(g.ctx.device(), sampled, nullptr);
    fn.vkDestroyDescriptorSetLayout(g.ctx.device(), wide, nullptr);
    fn.vkDestroyDescriptorSetLayout(g.ctx.device(), ubo, nullptr);
}

// PipelineCache::init on truncated / corrupt / headerless files starts empty instead of feeding
// the bytes to the driver; save() leaves no temp files behind. `deep`: the cache lives in a folder
// nested beyond 300 characters (Windows MAX_PATH), created and cleaned up through long_path().
// `prefixed`: PipelineCache gets the "\\?\" form (long_path) instead of the plain long path.
void test_pipeline_cache_files(Gpu& g, bool deep, bool prefixed = false) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path root = fs::temp_directory_path() / ("alamo_rhi_cache_" + std::to_string(g.ctx.caps().device_id) +
                                                       (deep ? "_deep" : "") + (prefixed ? "_prefixed" : ""));
    fs::path dir = root;
    if (deep)
        while (dir.native().size() <= 320) dir /= "nested_pipeline_cache_level_0123456789";
    remove_all_long(root, ec);
    CHECK(fs::create_directories(long_path(dir), ec) && !ec);
    const fs::path file = prefixed ? long_path(dir / "pipelines.cache") : dir / "pipelines.cache";
    auto read_all = [&]() {
        std::ifstream in(long_path(file), std::ios::binary);
        return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    };
    auto write_all = [&](std::span<const uint8_t> bytes) {
        std::ofstream out(long_path(file), std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    };
    auto loads = [&]() {
        PipelineCache pc;
        const bool ok = pc.init(g.ctx, file);
        CHECK(ok);
        const bool loaded = ok && pc.loaded_from_disk();
        pc.shutdown(false);
        return loaded;
    };
    {
        PipelineCache pc;
        CHECK(pc.init(g.ctx, file));
        CHECK(pc.save());
        CHECK(pc.save());  // twice: unique temp names, rename over the existing file
        pc.shutdown(false);
    }
    {
        // Concurrent saves from two caches on the same file: distinct temp files, the last rename wins.
        PipelineCache a, b;
        CHECK(a.init(g.ctx, file) && b.init(g.ctx, file));
        bool ok_a = false, ok_b = false;
        std::thread ta([&] { ok_a = a.save(); });
        std::thread tb([&] { ok_b = b.save(); });
        ta.join();
        tb.join();
        CHECK(ok_a && ok_b);  // MoveFileEx over a closed target does not fail; neither save may
        a.shutdown(false);
        b.shutdown(false);
    }
    const std::vector<uint8_t> good = read_all();
    std::span<const uint8_t> blob;
    CHECK(pipeline_cache_unwrap(good, blob));
    CHECK(loads());
    write_all(std::span<const uint8_t>(good.data(), good.size() / 2));  // truncated
    CHECK(!loads());
    std::vector<uint8_t> bad = good;
    bad.back() ^= 0xFF;  // body corrupted
    write_all(bad);
    CHECK(!loads());
    write_all(blob);  // raw driver blob without the alamo header (old format)
    CHECK(!loads());
    const std::vector<uint8_t> junk(777, 0xA5);
    write_all(junk);
    CHECK(!loads());
    write_all({});
    CHECK(!loads());
    size_t leftovers = 0;
    const std::vector<fs::path> entries = list_directory(dir, ec);
    for (const fs::path& e : entries)
        if (e.extension() == ".tmp") ++leftovers;
    CHECK(!ec && entries.size() == 1 && leftovers == 0);
    remove_all_long(root, ec);
    CHECK(!ec && !fs::exists(long_path(root), ec));
}

// Optional-feature fallbacks: non-solid fill, LOD bias range, MIRROR_CLAMP_TO_EDGE, cube arrays.
void test_caps_fallbacks(Gpu& g) {
    const DeviceCaps& caps = g.ctx.caps();
    std::printf("  caps: fillModeNonSolid %d, samplerMirrorClampToEdge %d, imageCubeArray %d, maxSamplerLodBias %.1f\n",
                caps.fill_mode_non_solid, caps.sampler_mirror_clamp_to_edge, caps.image_cube_array,
                static_cast<double>(caps.max_sampler_lod_bias));
    const VkFormat color = VK_FORMAT_R8G8B8A8_UNORM;
    GraphicsPipelineDesc d;
    d.vs_spirv = g.tri_vs;
    d.fs_spirv = g.tri_ps;
    d.vs_entry = "tri_vs";
    d.fs_entry = "tri_ps";
    d.raster.cull = VK_CULL_MODE_NONE;
    d.raster.polygon = VK_POLYGON_MODE_LINE;  // FILL when fillModeNonSolid is missing
    d.color_formats = {&color, 1};
    d.layout = g.layout;
    VkPipeline p = g.cache.create_graphics(d);
    CHECK(p != VK_NULL_HANDLE);
    if (p) g.ctx.vkd().vkDestroyPipeline(g.ctx.device(), p, nullptr);

    SamplerCache sc;
    sc.init(g.ctx);
    SamplerKey bias;
    bias.lod_bias = 100.0f;  // beyond any maxSamplerLodBias: clamped
    CHECK(sc.get(bias) != VK_NULL_HANDLE);
    bias.lod_bias = -100.0f;
    CHECK(sc.get(bias) != VK_NULL_HANDLE);
    SamplerKey mirror;
    mirror.address_u = mirror.address_v = VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
    CHECK(sc.get(mirror) != VK_NULL_HANDLE);
    sc.shutdown();

    ImageDesc id;
    id.format = Format::RGBA8;
    id.width = id.height = 2;
    id.layers = 12;
    id.cube = true;
    Image img;
    if (!caps.image_cube_array) {
        std::printf("  (a create_image cube array error is expected next)\n");
        std::fflush(stdout);
    }
    const bool made = g.alloc.create_image(id, img);
    CHECK(made == caps.image_cube_array);
    if (made) g.alloc.destroy(img);
}

bool layer_path_has_validation() {
    const char* p = std::getenv("VK_LAYER_PATH");
    if (!p || !*p) return false;
    std::error_code ec;
    std::string s(p);
    // VK_LAYER_PATH is a ';'-separated path list.
    const char sep = ';';
    size_t start = 0;
    while (start <= s.size()) {
        const size_t end = std::min(s.find(sep, start), s.size());
        const std::string dir = s.substr(start, end - start);
        if (!dir.empty() && std::filesystem::exists(std::filesystem::path(dir) / "VkLayer_khronos_validation.json", ec))
            return true;
        start = end + 1;
    }
    return false;
}

// [port: Gabriel 2026-11-13] Exclusive full screen: a presentation context enables VK_EXT_full_screen_exclusive when the
// driver lists it; a swapchain asked for it builds (application-controlled when the surface supports it, else plain), a
// hidden window never holds exclusive mode, frames still acquire and present, and switching it off rebuilds cleanly.
// No validation errors (warnings too when the layer is required).
void test_exclusive_swapchain(bool strict) {
    Window w;
    WindowDesc wd;
    wd.visible = false;
    wd.width = 320;
    wd.height = 200;
    if (!w.create(wd)) {
        std::printf("  exclusive swapchain: SKIP (no window)\n");
        return;
    }
    Context ctx;
    ContextDesc cd;
    cd.app_name = "alamo_rhi_tests_present";
    cd.presentation = true;
    cd.validation = strict ? Validation::Required : Validation::IfAvailable;
    if (!ctx.init(cd)) {
        std::printf("  exclusive swapchain: SKIP (no presentation device)\n");
        return;
    }
    std::printf("  exclusive swapchain: VK_EXT_full_screen_exclusive %s\n", ctx.caps().full_screen_exclusive ? "enabled" : "not offered");
    // VVL 1.3.296 predates VK_KHR_present_id2 / VK_KHR_present_wait2, so both stay off under validation.
    if (ctx.validation_enabled()) CHECK(!ctx.caps().present_id2 && !ctx.caps().present_wait2);
    {
        Swapchain sc;
        SwapchainDesc sd;
        sd.hinstance = w.native_instance();
        sd.hwnd = w.native_handle();
        sd.width = wd.width;
        sd.height = wd.height;
        sd.exclusive_fullscreen = true;
        CHECK(sc.init(ctx, sd));
        CHECK(sc.valid() && !sc.exclusive());  // a hidden window cannot take the monitor
        CHECK(!sc.acquire_exclusive());
        if (ctx.validation_enabled()) {
            CHECK(!sc.present_id2_active() && !sc.present_wait2_active());
            CHECK(sc.wait_for_present2(sc.generation(), 1, 0) == VK_ERROR_OUT_OF_DATE_KHR);
        }
        auto sci = vk_struct<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
        VkSemaphore acquired = VK_NULL_HANDLE;
        CHECK(vk_check(ctx.vkd().vkCreateSemaphore(ctx.device(), &sci, nullptr, &acquired), "semaphore"));
        auto frame = [&] {  // acquire, move the image to PRESENT_SRC, present
            uint32_t image = 0;
            const SwapchainStatus as = sc.acquire(acquired, image);
            CHECK(as == SwapchainStatus::Ok || as == SwapchainStatus::Suboptimal);
            if (as != SwapchainStatus::Ok && as != SwapchainStatus::Suboptimal) return;
            const VkSemaphoreSubmitInfo wait = semaphore_info(acquired, 0, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
            const VkSemaphoreSubmitInfo signal = semaphore_info(sc.render_finished(image), 0, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
            VkCommandBuffer cmd = VK_NULL_HANDLE;
            auto pci = vk_struct<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
            pci.queueFamilyIndex = ctx.graphics().family;
            VkCommandPool pool = VK_NULL_HANDLE;
            CHECK(vk_check(ctx.vkd().vkCreateCommandPool(ctx.device(), &pci, nullptr, &pool), "pool"));
            auto ai = vk_struct<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
            ai.commandPool = pool;
            ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            ai.commandBufferCount = 1;
            CHECK(vk_check(ctx.vkd().vkAllocateCommandBuffers(ctx.device(), &ai, &cmd), "cmd"));
            auto bi = vk_struct<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
            ctx.vkd().vkBeginCommandBuffer(cmd, &bi);
            cmd_barrier(ctx.vkd(), cmd, transition(sc.image(image), ImageState::Undefined, ImageState::Present));
            ctx.vkd().vkEndCommandBuffer(cmd);
            auto cbi = vk_struct<VkCommandBufferSubmitInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO);
            cbi.commandBuffer = cmd;
            auto si = vk_struct<VkSubmitInfo2>(VK_STRUCTURE_TYPE_SUBMIT_INFO_2);
            si.waitSemaphoreInfoCount = 1;
            si.pWaitSemaphoreInfos = &wait;
            si.commandBufferInfoCount = 1;
            si.pCommandBufferInfos = &cbi;
            si.signalSemaphoreInfoCount = 1;
            si.pSignalSemaphoreInfos = &signal;
            CHECK(vk_check(ctx.graphics().submit({&si, 1}), "submit"));
            const SwapchainStatus ps = sc.present(image);
            CHECK(ps == SwapchainStatus::Ok || ps == SwapchainStatus::Suboptimal || ps == SwapchainStatus::OutOfDate);
            ctx.wait_idle();
            ctx.vkd().vkDestroyCommandPool(ctx.device(), pool, nullptr);
        };
        frame();
        sc.set_exclusive_fullscreen(false);
        CHECK(sc.recreate(wd.width, wd.height) && sc.valid() && !sc.exclusive());
        frame();
        sc.set_exclusive_fullscreen(true);
        CHECK(sc.recreate(wd.width, wd.height) && sc.valid());
        frame();
        ctx.wait_idle();
        ctx.vkd().vkDestroySemaphore(ctx.device(), acquired, nullptr);
        sc.shutdown();
    }
    const ShutdownReport report = report_shutdown(ctx);
    w.destroy();
    CHECK(report.errors == 0 && report.leaked_allocations == 0);
    CHECK(!strict || report.clean());
}

// #2198: one validation message, as a messenger callback sees it: the names of its objects and the labels open around it.
struct Message {
    std::vector<std::pair<VkObjectType, std::string>> names;
    std::vector<std::string> labels;
    std::string log;  // the line the engine logged for it
    uint32_t count = 0;

    std::string name(VkObjectType type) const {
        const auto it = std::find_if(names.begin(), names.end(), [type](const auto& n) { return n.first == type; });
        return it == names.end() ? std::string("(not in the message)") : it->second;
    }
};

// Makes invalid calls on purpose and returns the message each raises. The layer drops the call (the callback returns
// VK_TRUE), so the driver never sees it. While one lives, nothing is printed; its end resets the counts.
class MessageProbe {
public:
    explicit MessageProbe(Context& ctx) : ctx_(ctx) {
        CHECK(ctx.validation_errors() == 0 && ctx.validation_warnings() == 0);
        auto ci = vk_struct<VkDebugUtilsMessengerCreateInfoEXT>(VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT);
        ci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
        ci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        ci.pUserData = &message_;
        ci.pfnUserCallback = [](VkDebugUtilsMessageSeverityFlagBitsEXT, VkDebugUtilsMessageTypeFlagsEXT,
                                const VkDebugUtilsMessengerCallbackDataEXT* data, void* user) -> VkBool32 {
            Message& m = *static_cast<Message*>(user);
            ++m.count;
            for (uint32_t i = 0; i < data->objectCount; ++i)
                m.names.emplace_back(data->pObjects[i].objectType, data->pObjects[i].pObjectName ? data->pObjects[i].pObjectName : "");
            for (uint32_t i = 0; i < data->cmdBufLabelCount; ++i) m.labels.emplace_back(data->pCmdBufLabels[i].pLabelName);
            return VK_TRUE;
        };
        CHECK(ctx.vki().vkCreateDebugUtilsMessengerEXT(ctx.instance(), &ci, nullptr, &messenger_) == VK_SUCCESS);
        log::set_sink([this](log::Level, std::string_view, std::string_view message) { message_.log = message; });
    }
    ~MessageProbe() {
        CHECK(message_.count == 0);
        log::set_sink(nullptr);
        ctx_.vki().vkDestroyDebugUtilsMessengerEXT(ctx_.instance(), messenger_, nullptr);
        ctx_.reset_validation_counts();
    }
    MessageProbe(const MessageProbe&) = delete;
    MessageProbe& operator=(const MessageProbe&) = delete;

    // An empty viewport.
    Message in(VkCommandBuffer cmd) {
        return raise([&] {
            const VkViewport empty{0, 0, 0, 1, 0, 1};
            ctx_.vkd().vkCmdSetViewport(cmd, 0, 1, &empty);
        });
    }
    // Destroying with an allocator what was created without one.
    std::string name_of(VkImageView view) {
        return raise([&] { ctx_.vkd().vkDestroyImageView(ctx_.device(), view, &kAllocator); }).name(VK_OBJECT_TYPE_IMAGE_VIEW);
    }
    std::string name_of(VkSampler sampler) {
        return raise([&] { ctx_.vkd().vkDestroySampler(ctx_.device(), sampler, &kAllocator); }).name(VK_OBJECT_TYPE_SAMPLER);
    }
    // Writing a descriptor to a binding no layout has.
    std::string name_of(VkDescriptorSet set) {
        return raise([&] {
                   auto w = vk_struct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
                   const VkDescriptorImageInfo none{};
                   w.dstSet = set;
                   w.dstBinding = 1000;
                   w.descriptorCount = 1;
                   w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                   w.pImageInfo = &none;
                   ctx_.vkd().vkUpdateDescriptorSets(ctx_.device(), 1, &w, 0, nullptr);
               })
            .name(VK_OBJECT_TYPE_DESCRIPTOR_SET);
    }

private:
    template <class F>
    Message raise(F&& invalid_call) {
        CHECK(message_.count == 0);  // nothing but the calls made here is invalid
        invalid_call();
        CHECK(message_.count == 1);
        return std::exchange(message_, {});
    }
    static inline const VkAllocationCallbacks kAllocator{
        nullptr, [](void*, size_t, size_t, VkSystemAllocationScope) -> void* { return nullptr; },
        [](void*, void*, size_t, size_t, VkSystemAllocationScope) -> void* { return nullptr; }, [](void*, void*) {}, nullptr, nullptr};

    Context& ctx_;
    VkDebugUtilsMessengerEXT messenger_ = VK_NULL_HANDLE;
    Message message_;
};

struct FrameResult {
    bool begun = false, submitted = false;
    SwapchainStatus acquired = SwapchainStatus::Ok, presented = SwapchainStatus::Ok;
};

// Acquires an image, moves it to PRESENT_SRC and presents it.
FrameResult present_frame(Context& ctx, FrameRing& ring, Swapchain& sc) {
    FrameResult r;
    Frame* f = ring.begin_frame();
    r.begun = f != nullptr;
    if (!f) return r;
    uint32_t image = 0;
    r.acquired = sc.acquire(f->acquire_semaphore(), image);
    if (swapchain_failed(r.acquired)) return r;
    cmd_barrier(ctx.vkd(), f->cmd(), transition(sc.image(image), ImageState::Undefined, ImageState::Present));
    const VkSemaphoreSubmitInfo wait = semaphore_info(f->acquire_semaphore(), 0, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
    const VkSemaphoreSubmitInfo signal = semaphore_info(sc.render_finished(image), 0, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
    FrameSubmit fs;
    fs.waits = {&wait, 1};
    fs.signals = {&signal, 1};
    r.submitted = ring.end_frame(*f, fs);
    if (r.submitted) r.presented = sc.present(image);
    return r;
}

// #1945 the swapchain replaced over and over (new size, vsync, exclusive full screen) with presents still in flight. With
// present fences nothing is left to retire; without them the semaphores are retired until every new image was acquired.
void test_swapchain_replacement(bool strict) {
    static constexpr const char* kMaintenance[] = {VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME, VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME};
    struct Run {
        bool validate, hide;
    };
    bool presented = false;
    for (const Run run : {Run{true, false}, Run{true, true}, Run{false, false}, Run{false, true}}) {
        Window w;
        WindowDesc wd;
        wd.visible = false;
        wd.width = 320;
        wd.height = 200;
        Context ctx;
        ContextDesc cd;
        cd.app_name = "alamo_rhi_tests_replace";
        cd.presentation = true;
        cd.validation = !run.validate ? Validation::Off : strict ? Validation::Required : Validation::IfAvailable;
        if (run.hide) cd.hidden_extensions = kMaintenance;
        const bool started = w.create(wd) && ctx.init(cd);
        if (!started && !presented) {
            std::printf("  swapchain replacement: SKIP (no window or presentation device)\n");
            return;
        }
        CHECK(started);  // the first run did, and hiding an optional extension must not stop a later one
        if (!started) return;
        presented = true;
        const bool fences = ctx.caps().swapchain_maintenance1;
        CHECK(fences == (!run.hide && (driver_offers(ctx, kMaintenance[0]) ||
                                       (!ctx.validation_enabled() && driver_offers(ctx, kMaintenance[1])))));
        double recreate_ms = 0;
        constexpr int kReplacements = 12;  // every combination of the choices below
        {
            Allocator alloc;
            CHECK(alloc.init(ctx));
            Swapchain sc;
            SwapchainDesc sd;
            sd.hinstance = w.native_instance();
            sd.hwnd = w.native_handle();
            sd.width = wd.width;
            sd.height = wd.height;
            CHECK(sc.init(ctx, sd));
            if (ctx.validation_enabled()) CHECK(MessageProbe(ctx).name_of(sc.view(0)) == "swapchain");
            FrameRing ring;
            CHECK(ring.init(ctx, alloc, {}));
            for (int i = 0; i < kReplacements; ++i) {
                // Every fourth swapchain is replaced before it presented anything.
                for (uint32_t k = 0; i % 4 != 3 && k < sc.image_count() + 2; ++k) {
                    const FrameResult r = present_frame(ctx, ring, sc);
                    CHECK(r.submitted && !swapchain_failed(r.presented));
                }
                CHECK(ring.wait_idle());
                SetWindowPos(w.native_handle(), nullptr, 0, 0, 300 + 10 * (i % 7), 200 + 10 * (i % 5),
                             0x0002 | 0x0004 | 0x0010);  // SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE
                w.pump();
                sc.set_present_mode(i % 2 ? PresentMode::Fifo : PresentMode::Immediate);
                sc.set_exclusive_fullscreen(i % 3 == 0);
                const auto t0 = std::chrono::steady_clock::now();
                CHECK(sc.recreate(w.width(), w.height()) && sc.valid());
                recreate_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                CHECK(sc.extent().width == w.width() && sc.extent().height == w.height());
                CHECK((sc.retired_semaphores() == 0) == fences);
            }
            for (uint32_t k = 0; k < 2 * sc.image_count(); ++k) CHECK(present_frame(ctx, ring, sc).submitted);
            CHECK(sc.retired_semaphores() == 0);
            ring.shutdown();
            sc.shutdown();
            alloc.shutdown();
        }
        std::printf("  swapchain replacement: validation %s, %s, %.2f ms each\n", ctx.validation_enabled() ? "on" : "off",
                    !fences ? "retired semaphores" : ctx.device_extension_enabled(kMaintenance[0]) ? "present fences (EXT)" : "present fences (KHR)",
                    recreate_ms / kReplacements);
        const ShutdownReport report = report_shutdown(ctx);
        w.destroy();
        CHECK(report.errors == 0 && report.leaked_allocations == 0);
        CHECK(!strict || report.clean());
    }
}

// VK_EXT_memory_budget: one entry per heap and a start-up log line with it; without it the device still starts, allocates
// and says there is no budget.
void test_memory_budget(bool strict) {
    static constexpr const char* kBudget[] = {VK_EXT_MEMORY_BUDGET_EXTENSION_NAME};
    for (const bool hide : {false, true}) {
        Context ctx;
        ContextDesc cd;
        cd.app_name = "alamo_rhi_tests_budget";
        cd.validation = strict ? Validation::Required : Validation::IfAvailable;
        if (hide) cd.hidden_extensions = kBudget;
        std::string line;
        log::set_sink([&line](log::Level, std::string_view, std::string_view message) {
            if (message.starts_with("video memory:")) line = message;
        });
        const bool started = ctx.init(cd);
        log::set_sink(nullptr);
        CHECK(started);
        if (!started) return;
        std::printf("  %s\n", line.c_str());
        CHECK(ctx.caps().memory_budget == (!hide && driver_offers(ctx, kBudget[0])));
        CHECK((line.find("no budget") == line.npos) == ctx.caps().memory_budget && !line.empty());
        Allocator alloc;
        CHECK(alloc.init(ctx));
        Buffer b;
        CHECK(alloc.create_buffer(64u << 20, VK_BUFFER_USAGE_TRANSFER_DST_BIT, MemoryUsage::GpuOnly, b));
        const std::vector<HeapBudget> heaps = ctx.memory_budget();
        CHECK(heaps.size() == (ctx.caps().memory_budget ? ctx.memory_properties().memoryHeapCount : 0u));
        uint64_t used = 0;
        for (const HeapBudget& h : heaps) {
            CHECK(h.size > 0 && h.budget > 0);
            used += h.usage;
        }
        CHECK(heaps.empty() || used >= (64u << 20));
        alloc.destroy(b);
        alloc.shutdown();
        const ShutdownReport report = report_shutdown(ctx);
        CHECK(report.errors == 0 && report.leaked_allocations == 0);
        CHECK(!strict || report.clean());
    }
}

// #1961 device loss injected into the submit, the acquire, the present, a frame-ring wait and an upload: each reports
// DeviceLost, the flag sticks, nothing reaches the queue afterwards, waits return, and everything still shuts down clean.
void test_device_loss(bool strict) {
    struct At {
        DeviceOp op;
        bool upload;       // in an upload, not a frame
        const char* call;  // the call that reports it
    };
    for (const At at : {At{DeviceOp::Submit, false, "vkQueueSubmit2"}, At{DeviceOp::Acquire, false, "vkAcquireNextImageKHR"},
                        At{DeviceOp::Present, false, "vkQueuePresentKHR"}, At{DeviceOp::Wait, false, "vkWaitSemaphores"},
                        At{DeviceOp::Submit, true, "vkQueueSubmit2"}}) {
        Window w;
        WindowDesc wd;
        wd.visible = false;
        wd.width = 320;
        wd.height = 200;
        Context ctx;
        ContextDesc cd;
        cd.app_name = "alamo_rhi_tests_loss";
        cd.presentation = true;
        cd.validation = strict ? Validation::Required : Validation::IfAvailable;
        if (!w.create(wd) || !ctx.init(cd)) {
            std::printf("  device loss: SKIP (no window or presentation device)\n");
            return;
        }
        CHECK(!ctx.device_lost() && std::strcmp(ctx.device_loss().call(), "") == 0);
        {
            Allocator alloc;
            CHECK(alloc.init(ctx));
            Swapchain sc;
            SwapchainDesc sd;
            sd.hinstance = w.native_instance();
            sd.hwnd = w.native_handle();
            sd.width = wd.width;
            sd.height = wd.height;
            CHECK(sc.init(ctx, sd));
            if (ctx.validation_enabled()) CHECK(MessageProbe(ctx).name_of(sc.view(0)) == "swapchain");
            FrameRing ring;
            FrameRingDesc rd;
            rd.frames_in_flight = 1;  // begin_frame() waits for the frame before it
            CHECK(ring.init(ctx, alloc, rd));
            Uploader up;
            CHECK(up.init(ctx, alloc));
            const auto frame = [&] { return present_frame(ctx, ring, sc); };
            for (int i = 0; i < 3; ++i) {
                const FrameResult r = frame();
                CHECK(r.begun && r.submitted && !swapchain_failed(r.acquired) && !swapchain_failed(r.presented));
            }
            std::printf("  (a device lost message is expected next)\n");
            std::fflush(stdout);
            if (at.upload) {
                Buffer b;
                CHECK(alloc.create_buffer(256, VK_BUFFER_USAGE_TRANSFER_DST_BIT, MemoryUsage::GpuOnly, b));
                ctx.device_loss().inject_for_testing(at.op);
                CHECK(!up.upload_buffer(b, 0, std::vector<uint8_t>(256, 1)));
                alloc.destroy(b);
            } else {
                ctx.device_loss().inject_for_testing(at.op);
                const FrameResult r = frame();
                CHECK(r.begun == (at.op != DeviceOp::Wait));
                CHECK((r.acquired == SwapchainStatus::DeviceLost) == (at.op == DeviceOp::Acquire));
                CHECK(r.submitted == (at.op == DeviceOp::Present));
                CHECK((r.presented == SwapchainStatus::DeviceLost) == (at.op == DeviceOp::Present));
            }
            CHECK(ctx.device_lost() && std::strcmp(ctx.device_loss().call(), at.call) == 0);
            // Nothing after it: no frame, submit, acquire, present or upload gets through, and the first call stays named.
            CHECK(!frame().submitted);
            CHECK(ctx.graphics().submit({}) == VK_ERROR_DEVICE_LOST && ctx.transfer().submit({}) == VK_ERROR_DEVICE_LOST);
            uint32_t image = 0;
            CHECK(sc.acquire(VK_NULL_HANDLE, image) == SwapchainStatus::DeviceLost && sc.present(0) == SwapchainStatus::DeviceLost);
            CHECK(!ctx.immediate_submit([](VkCommandBuffer) {}));
            CHECK(!ring.wait_idle() && ctx.wait_idle() == VK_ERROR_DEVICE_LOST);
            CHECK(std::strcmp(ctx.device_loss().call(), at.call) == 0);
            up.shutdown();
            ring.shutdown();
            sc.shutdown();
            alloc.shutdown();
        }
        const ShutdownReport report = report_shutdown(ctx);
        w.destroy();
        CHECK(report.errors == 0 && report.leaked_allocations == 0);
        CHECK(!strict || report.clean());
        CHECK(ctx.init(cd) && !ctx.device_lost());  // a new device starts without the loss
    }
}

// #2073 the leak gate itself: a VkBuffer nobody destroys, then a buffer still alive when its Allocator shuts down, must
// each make the report unclean. Only the leaked buffers' own messages are expected.
void test_leak_gate(bool strict) {
    for (const bool through_allocator : {false, true}) {
        Buffer kept;  // outlives its allocator and the device: its destructor must not touch either
        Context ctx;
        ContextDesc cd;
        cd.app_name = "alamo_rhi_tests_leak";
        cd.validation = strict ? Validation::Required : Validation::IfAvailable;
        CHECK(ctx.init(cd));
        if (!ctx.valid()) return;
        uint32_t others = 0;
        log::set_sink([&others](log::Level level, std::string_view, std::string_view message) {
            const bool own = message.find("VkBuffer") != message.npos || message.find("1 live allocation") != message.npos;
            if (level < log::Level::Warn || own) return;
            ++others;
            std::printf("  leak gate: unexpected: %.*s\n", static_cast<int>(message.size()), message.data());
        });
        if (through_allocator) {
            Allocator alloc;
            CHECK(alloc.init(ctx));
            CHECK(alloc.create_buffer(256, VK_BUFFER_USAGE_TRANSFER_DST_BIT, MemoryUsage::GpuOnly, kept, "leaked on purpose"));
            alloc.shutdown();
        } else {
            auto bci = vk_struct<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
            bci.size = 256;
            bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            VkBuffer leaked = VK_NULL_HANDLE;
            CHECK(ctx.vkd().vkCreateBuffer(ctx.device(), &bci, nullptr, &leaked) == VK_SUCCESS);
        }
        CHECK(ctx.shutdown_report().leaked_objects == 0);  // only destruction reports it
        ctx.shutdown();
        log::set_sink(nullptr);
        const ShutdownReport r = ctx.shutdown_report();
        std::printf("  leak gate (%s): %u object(s), %llu allocation(s) reported\n", through_allocator ? "Allocator" : "VkBuffer",
                    r.leaked_objects, static_cast<unsigned long long>(r.leaked_allocations));
        CHECK(others == 0 && r.warnings == 0);
        CHECK(r.leaked_allocations == (through_allocator ? 1u : 0u));
        CHECK(r.leaked_objects == (r.validated ? 1u : 0u) && r.errors == r.leaked_objects);
        CHECK(!r.clean() || (!r.validated && !through_allocator));
    }
}

// #2198: a message raised in a pass reports the pass, in a primary and in a secondary command buffer, and nothing once the
// pass is closed.
void test_pass_labels(Gpu& g) {
    using Labels = std::vector<std::string>;
    FrameRing ring;
    CHECK(ring.init(g.ctx, g.alloc));
    Frame* f = ring.begin_frame();
    CHECK(f != nullptr);
    if (!f) return;
    const VkCommandBuffer cmd = f->cmd();
    const VkFormat color = VK_FORMAT_R8G8B8A8_UNORM;
    auto inh = vk_struct<VkCommandBufferInheritanceRenderingInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO);
    inh.colorAttachmentCount = 1;
    inh.pColorAttachmentFormats = &color;
    inh.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    const VkCommandBuffer secondary = f->secondary(0, inh);
    CHECK(secondary != VK_NULL_HANDLE);
    if (!secondary) return;
    {
        MessageProbe probe(g.ctx);
        const PassMarks marks{g.ctx};  // neither timed nor marked
        {
            const GpuPassScope frame(marks, cmd, "frame");
            GpuPassScope opaque(marks, cmd, "scene.opaque");
            const Message m = probe.in(cmd);
            CHECK(m.labels == (Labels{"scene.opaque", "frame"}));  // the innermost first
            CHECK(m.log.ends_with(" (pass: frame > scene.opaque)"));
            CHECK(m.name(VK_OBJECT_TYPE_COMMAND_BUFFER) == "frame primary");
            CHECK(probe.in(secondary).labels.empty());  // the primary's labels do not reach it
            {
                const DebugLabelScope label(g.ctx, secondary, "scene.opaque");
                const Message n = probe.in(secondary);
                CHECK(n.labels == Labels{"scene.opaque"} && n.name(VK_OBJECT_TYPE_COMMAND_BUFFER) == "frame secondary");
            }
            CHECK(probe.in(secondary).labels.empty());
            opaque.close();
            opaque.close();  // ends nothing more
            CHECK(probe.in(cmd).labels == Labels{"frame"});
        }
        const Message m = probe.in(cmd);
        CHECK(m.labels.empty() && !m.log.empty() && m.log.find("(pass:") == m.log.npos);
    }
    // The layer reports a label left open at the end of a secondary, and one closed without a begin.
    CHECK(g.ctx.vkd().vkEndCommandBuffer(secondary) == VK_SUCCESS);
    CHECK(ring.end_frame(*f) && ring.wait_idle());
    CHECK(g.ctx.validation_errors() == 0 && g.ctx.validation_warnings() == 0);
}

// #2198: views, samplers, descriptor sets and one-off command buffers are named in messages about them.
void test_object_names(Gpu& g) {
    ImageDesc id;
    id.format = Format::RGBA8;
    id.width = id.height = 4;
    id.layers = 2;  // so its attachment view is a view of its own
    id.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    id.name = "reflection";
    Image image;
    CHECK(g.alloc.create_image(id, image) && image.attachment_view != image.view);
    SamplerCache samplers;
    samplers.init(g.ctx);
    SamplerKey key = SamplerKey::point_clamp();
    key.address_v = VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    key.mag_filter = VK_FILTER_LINEAR;
    DescriptorAllocator sets;
    CHECK(sets.init(g.ctx, {}, "test sets"));
    {
        MessageProbe probe(g.ctx);
        CHECK(probe.name_of(image.view) == "reflection" && probe.name_of(image.attachment_view) == "reflection");
        CHECK(probe.name_of(samplers.get(SamplerKey::linear_wrap())) == "linear/linear/linear repeat/repeat/repeat");
        CHECK(probe.name_of(samplers.get(key)) == "point/linear/point clamp/mirror/clamp");
        CHECK(probe.name_of(sets.allocate(g.layouts.textures())) == "test sets");
        CHECK(g.ctx.immediate_submit([&](VkCommandBuffer cmd) {
            CHECK(probe.in(cmd).name(VK_OBJECT_TYPE_COMMAND_BUFFER) == "immediate submit");
        }));
    }
    // A reset clears the names of the sets it frees: the layer would keep them for ever.
    auto& fn = const_cast<InstanceFns&>(g.ctx.vki());
    const auto set_name = fn.vkSetDebugUtilsObjectNameEXT;
    static uint32_t cleared;
    cleared = 0;
    fn.vkSetDebugUtilsObjectNameEXT = [](VkDevice, const VkDebugUtilsObjectNameInfoEXT* info) {
        cleared += info->objectType == VK_OBJECT_TYPE_DESCRIPTOR_SET && !info->pObjectName ? 1u : 0u;
        return VK_SUCCESS;
    };
    sets.reset();
    sets.reset();  // nothing left to clear
    fn.vkSetDebugUtilsObjectNameEXT = set_name;
    CHECK(cleared == 1);
    CHECK(g.ctx.validation_errors() == 0 && g.ctx.validation_warnings() == 0);
}

// #2198: without VK_EXT_debug_utils no label or name function is called, and everything still works. The same calls with it
// begin as many labels as they end in each command buffer.
void test_debug_utils_missing() {
    static constexpr const char* kDebugUtils[] = {VK_EXT_DEBUG_UTILS_EXTENSION_NAME};
    static std::map<VkCommandBuffer, int> open;
    static uint32_t begins, ends;
    static std::set<std::string> names;
    for (const bool hide : {false, true}) {
        open.clear();
        names.clear();
        begins = ends = 0;
        Context ctx;
        ContextDesc cd;
        cd.app_name = "alamo_rhi_tests_debug_utils";
        cd.validation = Validation::Off;  // as in a player's game
        if (hide) cd.hidden_extensions = kDebugUtils;
        CHECK(ctx.init(cd));
        if (!ctx.device()) return;
        auto& fn = const_cast<InstanceFns&>(ctx.vki());
        fn.vkSetDebugUtilsObjectNameEXT = [](VkDevice, const VkDebugUtilsObjectNameInfoEXT* info) {
            names.insert(info->pObjectName);
            return VK_SUCCESS;
        };
        fn.vkCmdBeginDebugUtilsLabelEXT = [](VkCommandBuffer cmd, const VkDebugUtilsLabelEXT*) {
            ++begins;
            ++open[cmd];
        };
        fn.vkCmdEndDebugUtilsLabelEXT = [](VkCommandBuffer cmd) {
            ++ends;
            CHECK(--open[cmd] >= 0);
        };
        {
            Allocator alloc;
            Uploader up;
            FrameRing ring;
            SamplerCache samplers;
            StandardLayouts layouts;
            Image image;
            Buffer buffer;
            samplers.init(ctx);
            CHECK(alloc.init(ctx) && up.init(ctx, alloc) && ring.init(ctx, alloc) && layouts.init(ctx));
            ImageDesc id;
            id.format = Format::RGBA8;
            id.width = id.height = 4;
            id.name = "image";
            const std::vector<uint8_t> bytes(64);
            CHECK(alloc.create_image(id, image) && samplers.get(SamplerKey::linear_wrap()));
            CHECK(alloc.create_buffer(bytes.size(), VK_BUFFER_USAGE_TRANSFER_DST_BIT, MemoryUsage::GpuOnly, buffer, "buffer"));
            CHECK(up.finish(up.upload_buffer(buffer, 0, bytes)));
            Frame* f = ring.begin_frame();
            CHECK(f && f->descriptors().allocate(layouts.textures()));
            if (f) {
                {
                    const PassMarks marks{ctx};
                    const GpuPassScope frame(marks, f->cmd(), "frame");
                    GpuPassScope pass(marks, f->cmd(), "pass");
                    pass.close();
                    const VkFormat color = VK_FORMAT_R8G8B8A8_UNORM;
                    auto inh = vk_struct<VkCommandBufferInheritanceRenderingInfo>(
                        VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO);
                    inh.colorAttachmentCount = 1;
                    inh.pColorAttachmentFormats = &color;
                    inh.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
                    const VkCommandBuffer secondary = f->secondary(0, inh);
                    { const DebugLabelScope label(ctx, secondary, "pass"); }
                    CHECK(ctx.vkd().vkEndCommandBuffer(secondary) == VK_SUCCESS);
                }
                CHECK(ring.end_frame(*f) && ring.wait_idle());
            }
        }
        const uint32_t labels = hide ? 0u : 3u;
        CHECK(begins == labels && ends == labels && open.size() == (hide ? 0u : 2u));
        for (const auto& [cmd, n] : open) CHECK(n == 0);
        CHECK(names.empty() == hide);
        if (!hide)
            for (const char* name : {"image", "frame primary", "frame secondary", "frame descriptors", "upload"}) CHECK(names.contains(name));
        CHECK(report_shutdown(ctx).leaked_allocations == 0);
    }
}

int run_gpu() {
    if (!alamo::test::run_vulkan_part()) return 0;
    const bool strict = layer_path_has_validation();
    {
        Loader probe;
        if (!probe.open()) {
            std::printf("SKIP alamo_rhi gpu: no Vulkan loader\n");
            return strict ? 1 : 0;
        }
    }
    Gpu g;
    ContextDesc cd;
    cd.app_name = "alamo_rhi_tests";
    cd.validation = strict ? Validation::Required : Validation::IfAvailable;
    if (!g.ctx.init(cd)) {
        if (strict) {
            // Distinguish "layer missing" (a failure) from "no device" (a skip).
            Loader l;
            l.open();
            uint32_t n = 0;
            l.global().vkEnumerateInstanceLayerProperties(&n, nullptr);
            std::vector<VkLayerProperties> layers(n);
            l.global().vkEnumerateInstanceLayerProperties(&n, layers.data());
            bool found = false;
            for (uint32_t i = 0; i < n; ++i) found |= std::strcmp(layers[i].layerName, "VK_LAYER_KHRONOS_validation") == 0;
            if (!found) {
                std::printf("FAIL: VK_LAYER_PATH has the validation layer but the loader cannot enable it\n");
                return 1;
            }
        }
        std::printf("SKIP alamo_rhi gpu: no suitable Vulkan 1.3 device\n");
        return 0;
    }
    std::printf("device: %s, api %u.%u.%u, validation %s%s, transfer queue %s, BC %s\n",
                g.ctx.caps().name.c_str(), VK_API_VERSION_MAJOR(g.ctx.caps().api_version),
                VK_API_VERSION_MINOR(g.ctx.caps().api_version), VK_API_VERSION_PATCH(g.ctx.caps().api_version),
                g.ctx.validation_enabled() ? "on" : "off", strict ? " (required)" : "",
                g.ctx.has_transfer_queue() ? "yes" : "no",
                g.ctx.caps().texture_bc ? "yes" : "no");
    CHECK(!strict || g.ctx.validation_enabled());
    if (g.ctx.validation_enabled()) {
        // VVL 1.3.296 predates VK_KHR_present_id2 / VK_KHR_present_wait2, so both stay off under validation.
        CHECK(!g.ctx.caps().present_id2 && !g.ctx.caps().present_wait2);
        // The messenger must count validation messages: inject one through VK_EXT_debug_utils.
        auto submit = reinterpret_cast<PFN_vkSubmitDebugUtilsMessageEXT>(
            g.ctx.loader().global().vkGetInstanceProcAddr(g.ctx.instance(), "vkSubmitDebugUtilsMessageEXT"));
        CHECK(submit != nullptr);
        if (submit) {
            const log::Level old = log::min_level();
            log::set_min_level(log::Level::Error);
            auto cb = vk_struct<VkDebugUtilsMessengerCallbackDataEXT>(VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CALLBACK_DATA_EXT);
            cb.pMessage = "alamo_rhi_tests: injected validation warning (expected)";
            submit(g.ctx.instance(), VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT,
                   VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT, &cb);
            log::set_min_level(old);
            CHECK(g.ctx.validation_warnings() == 1);
            g.ctx.reset_validation_counts();
        }
    }

    CHECK(g.alloc.init(g.ctx));
    CHECK(g.layouts.init(g.ctx));
    g.samplers.init(g.ctx);
    CHECK(g.descriptors.init(g.ctx));
    const std::filesystem::path cache_file =
        std::filesystem::temp_directory_path() / ("alamo_rhi_test_" + std::to_string(g.ctx.caps().device_id) + ".cache");
    std::error_code ec;
    std::filesystem::remove(cache_file, ec);
    CHECK(g.cache.init(g.ctx, cache_file));
    CHECK(!g.cache.loaded_from_disk());
    CHECK(make_pipelines(g));

    ImageDesc td;
    td.format = Format::RGBA8;
    td.width = td.height = kSize;
    td.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    td.name = "test target";
    CHECK(g.alloc.create_image(td, g.target));
    CHECK(g.alloc.create_buffer(kSize * kSize * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, MemoryUsage::Readback, g.readback,
                                "test readback"));

    if (g.tri && g.fs && g.target && g.readback) {
        test_memory(g);
        test_ownership(g);
        test_triangle(g);
        std::printf("  frame ring + uploads (transfer queue requested)\n");
        test_upload_frame_path(g, true);
        std::printf("  frame ring + uploads (graphics queue)\n");
        test_upload_frame_path(g, false);
        {
            Uploader up;
            CHECK(up.init(g.ctx, g.alloc));
            test_upload_bc1(g, up);
            up.shutdown();
        }
        for (const bool batched : {false, true}) {
            test_upload_threads(g, true, batched);
            test_upload_threads(g, false, batched);
        }
        test_hot_set(g);
        test_bindless_recycle(g);
        test_frame_preallocation(g);
        test_swizzle(g);
        test_compute(g);
        test_upload_lifetime(g);
        test_upload_batch(g, true);
        test_upload_batch(g, false);
        test_discard(g);
        test_cube(g);
        test_translated_layout(g);
        test_volume(g);
        test_argb4(g);
        test_render_target(g);
        test_load_ops(g);
        test_resolve_at_end(g);
        test_half_targets(g);
        test_stencil(g);
        test_depth_bias_offset(g);
        test_timer(g);
        test_breadcrumbs(g, true);
        test_breadcrumbs(g, false);
        if (g.ctx.validation_enabled()) {
            test_pass_labels(g);
            test_object_names(g);
        }
        test_pipeline_feedback(g);

        VkSampler s1 = g.samplers.get(SamplerKey::linear_wrap());
        VkSampler s2 = g.samplers.get(SamplerKey{});
        SamplerKey aniso;
        aniso.max_anisotropy = 16;
        CHECK(s1 && s1 == s2 && g.samplers.get(aniso) != s1);
        CHECK(g.samplers.size() == 5);  // point_clamp/point_wrap/linear_clamp (draws, hot set) + linear_wrap + aniso
        test_upload_faults(g);
        test_descriptor_limits(g);
        test_pipeline_cache_files(g, false);
        test_pipeline_cache_files(g, true);
        test_pipeline_cache_files(g, true, true);  // "\\?\" path through init/save/load
        test_caps_fallbacks(g);
    }

    // Pipeline cache round trip.
    CHECK(g.cache.save());
    g.cache.shutdown(false);
    CHECK(std::filesystem::exists(cache_file, ec));
    CHECK(g.cache.init(g.ctx, cache_file));
    CHECK(g.cache.loaded_from_disk());
    g.cache.shutdown(false);
    std::filesystem::remove(cache_file, ec);

    g.ctx.wait_idle();
    const DeviceFns& fn = g.ctx.vkd();
    if (g.tri) fn.vkDestroyPipeline(g.ctx.device(), g.tri, nullptr);
    if (g.fs) fn.vkDestroyPipeline(g.ctx.device(), g.fs, nullptr);
    if (g.layout) fn.vkDestroyPipelineLayout(g.ctx.device(), g.layout, nullptr);
    g.alloc.destroy(g.target);
    g.alloc.destroy(g.readback);
    g.descriptors.shutdown();
    g.samplers.shutdown();
    g.layouts.shutdown();
    CHECK(g.alloc.stats().allocation_count == 0);
    g.alloc.shutdown();
    const ShutdownReport report = report_shutdown(g.ctx);
    CHECK(report.errors == 0 && report.leaked_allocations == 0);
    CHECK(!strict || report.clean());
    test_leak_gate(strict);
    test_device_loss(strict);
    test_exclusive_swapchain(strict);
    test_swapchain_replacement(strict);
    test_memory_budget(strict);
    test_debug_utils_missing();

    if (g_fail) {
        std::printf("alamo_rhi_tests gpu: %d failure(s)\n", g_fail);
        return 1;
    }
    std::printf("alamo_rhi_tests gpu: OK\n");
    return 0;
}

#else

int run_gpu() {
    if (!alamo::test::run_vulkan_part()) return 0;
    std::printf("SKIP alamo_rhi gpu: built without DXC test shaders\n");
    return 0;
}

#endif

}  // namespace

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "all";
    if (mode == "cpu") return run_cpu();
    if (mode == "gpu") return alamo::test::run_vulkan_part() ? run_gpu() : 0;
    const int a = alamo::test::run_synthetic_part() ? run_cpu() : 0;
    const int b = alamo::test::run_vulkan_part() ? run_gpu() : 0;
    return a | b;
}
