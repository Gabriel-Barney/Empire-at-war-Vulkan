// alamo_render soft shadow tests [port] (no framework; non-zero exit on failure). Playtest 3: with Soft Shadows on, the whole
// land frame was darkened. Cause: StencilDarkenFinalBlur multiplies the frame by the blurred ALPHA of the back buffer
// (alpha 0 = shadowed), and the port's passes write alpha (texture alpha of terrain, units, decorations, water, particles),
// so every pixel whose alpha ended below 1 took the shadow colour. The original keeps unshadowed alpha at 1 (RGB-only writes,
// legacy docs/re/TERRAIN_WATER_POST.md 4.3).
//   GPU (skips without a Vulkan 1.3 device): a plane under a shadow volume whose pass leaves alpha < 1 outside the shadow
//     (an alpha-writing overlay quad): the soft frame must equal the hard frame outside the shadow and darken the shadow.
//   Detail options [port] (t11): output gamma over a flat frame (as it is at 1, c^(1/g) otherwise, alpha kept; dithered,
//     so the frame's mean keeps the fraction of a step; stretched into a wider image), Shader detail 0 (no shadow volumes, hard darken) and Water detail
//     (reflection / refraction targets recorded: 2 both, 1 reflection, 0 none).
//   Real data (ALAMO_FOC_DATA): _MP_LAND_ENDOR, shadows off / hard / soft at the same camera -> logs/render_shadow_*.png; the
//     soft frame must not be darker than the hard one anywhere beyond the blur (fraction of pixels darker than hard by > 8 %
//     of the luma stays under 1.5 %) and its mean luma stays within 3 % of hard.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "alamo/assets/asset_cache.hpp"
#include "alamo/data/game_database.hpp"
#include "alamo/jobs/job_system.hpp"
#include "alamo/render/camera.hpp"
#include "alamo/render/map_scene.hpp"
#include "alamo/render/pipelines.hpp"
#include "alamo/render/frame_fade.hpp"
#include "alamo/render/png.hpp"
#include "alamo/render/renderer.hpp"
#include "alamo/render/world.hpp"
#include "alamo/rhi/rhi.hpp"
#include "alamo/vfs/vfs.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"
#include "alamo/render/test/gpu.hpp"
#include "alamo/render/test/pass_log.hpp"

using namespace alamo;

namespace {

using ::alamo::test::g_fail;

using Gpu = render::test::GpuCore;

using Offscreen = render::test::OffscreenColorOnly;  // alamo/render/offscreen.hpp

bool frame(Gpu& g, render::Renderer& r, Offscreen& o, const render::ViewMatrices& vm, std::span<const render::Instance> inst,
           const render::RecordOptions& ro, render::DrawStats& st, const float (&clear)[4], std::span<const render::Instance> sky = {},
           float gamma = 1.0f, const render::FrameFade::Step* fade = nullptr, bool* fade_ok = nullptr) {
    rhi::Frame* f = g.ring.begin_frame();
    if (!f) return false;
    VkCommandBuffer cmd = f->cmd();
    const rhi::DeviceFns& fn = g.ctx.vkd();
    const rhi::AcquireResult acq = g.up.record_acquires(cmd);
    render::PassTarget pt;
    pt.color = o.color.handle;
    pt.color_view = o.color.view;
    pt.extent = {o.w, o.h};
    std::memcpy(pt.clear, clear, sizeof pt.clear);
    pt.color_after = rhi::ImageState::TransferSrc;
    const bool drawn = r.render(*f, cmd, pt, vm, inst, render::DrawMode::Lit, ro, &st, nullptr, sky);
    if (fade) {  // #66 the game's order: world, frame fade, HUD, gamma
        const bool fok = r.apply_frame_fade(*f, cmd, o.color.handle, o.color.view, o.color.vk_format(), {o.w, o.h},
                                            rhi::ImageState::TransferSrc, rhi::ImageState::TransferSrc, fade->alpha, fade->capture);
        if (fade_ok) *fade_ok = fok;
    }
    // The game's order: world, HUD, then the finished frame through gamma into another image (here for the readback).
    render::Offscreen shown;
    CHECK(shown.create(g.alloc, o.w, o.h));
    rhi::CopyImage src;
    src.image = o.color.handle;
    src.extent = {o.w, o.h};
    src.format = o.color.vk_format();
    src.before = src.after = rhi::ImageState::TransferSrc;
    rhi::CopyImage dst = src;
    dst.image = shown.color.handle;
    dst.format = shown.color.vk_format();
    dst.before = rhi::ImageState::Undefined;
    CHECK(r.draw_output(*f, cmd, src, o.color.view, dst, shown.color.view, gamma));
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {o.w, o.h, 1};
    fn.vkCmdCopyImageToBuffer(cmd, shown.color.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, o.readback.handle, 1,
                              &copy);
    const VkBufferMemoryBarrier2 hb = rhi::buffer_barrier(o.readback.handle, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                                          VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
    rhi::cmd_barrier(fn, cmd, {}, std::span<const VkBufferMemoryBarrier2>(&hb, 1));
    VkSemaphoreSubmitInfo wait = rhi::semaphore_info(g.up.timeline(), acq.wait_value, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
    rhi::FrameSubmit fs;
    if (acq.wait_value) fs.waits = {&wait, 1};
    if (!g.ring.end_frame(*f, fs)) return false;
    g.ring.wait_idle();
    shown.destroy(g.alloc);
    g.alloc.invalidate(o.readback.alloc);
    return drawn;
}

// #1950 #1955 The game's present: a 16-bit frame through `gamma` into a swapchain image (rhi::kSwapchainFormats) of its own size
// and of other ones (a 4:3 frame on a wide window). Every pixel is the linear blit of the gammaed frame, within the rounding and
// the dither, and no image copy is recorded. At gamma 1 and its own size an 8-bit image gets the frame's 8-bit levels unchanged.
void present_gamma(Gpu& g, render::Renderer& r, float gamma, rhi::Format format) {
    constexpr uint32_t kW = 8, kH = 6;
    const bool ten = format == rhi::Format::RGB10A2;
    std::vector<uint16_t> px(static_cast<size_t>(kW) * kH * 4);  // 8-bit levels
    for (size_t i = 0; i < px.size(); ++i) px[i] = static_cast<uint16_t>(257 * (i % 4 == 3 ? 255 : (i * 97 + i * i * 13) % 256));
    rhi::Buffer staging;
    CHECK(g.alloc.create_buffer(px.size() * sizeof px[0], VK_BUFFER_USAGE_TRANSFER_SRC_BIT, rhi::MemoryUsage::Upload, staging, "test.gamma_frame"));
    std::memcpy(staging.mapped(), px.data(), px.size() * sizeof px[0]);
    g.alloc.flush(staging.alloc);
    const rhi::DeviceFns& fn = g.ctx.vkd();
    for (const auto& [width, height] : {std::pair{kW, kH}, std::pair{kW * 2 + 4, kH}, std::pair{kW + 3, kH * 2 + 1}}) {
        render::Offscreen frame_image, swap;
        CHECK(frame_image.create(g.alloc, kW, kH, {.format = rhi::Format::RGBA16}) &&
              swap.create(g.alloc, width, height, {.format = format, .name = "test.swapchain"}));
        rhi::Frame* f = g.ring.begin_frame();
        CHECK(f != nullptr);
        if (!f) return;
        VkCommandBuffer cmd = f->cmd();
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {kW, kH, 1};
        rhi::cmd_barrier(fn, cmd, rhi::transition(frame_image.color.handle, rhi::ImageState::Undefined, rhi::ImageState::TransferDst));
        fn.vkCmdCopyBufferToImage(cmd, staging.handle, frame_image.color.handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        rhi::CopyImage src;
        src.image = frame_image.color.handle;
        src.extent = {kW, kH};
        src.format = frame_image.color.vk_format();
        src.before = rhi::ImageState::TransferDst;
        rhi::CopyImage dst;
        dst.image = swap.color.handle;
        dst.extent = {width, height};
        dst.format = swap.color.vk_format();
        dst.after = rhi::ImageState::TransferSrc;
        render::test::ImageCopyCounter copies(g.ctx);
        CHECK(r.draw_output(*f, cmd, src, frame_image.color.view, dst, swap.color.view, gamma));
        CHECK(copies.take() == 0);
        copy.imageExtent = {width, height, 1};
        fn.vkCmdCopyImageToBuffer(cmd, swap.color.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, swap.readback.handle, 1, &copy);
        const VkBufferMemoryBarrier2 hb = rhi::buffer_barrier(swap.readback.handle, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                                              VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
        rhi::cmd_barrier(fn, cmd, {}, std::span<const VkBufferMemoryBarrier2>(&hb, 1));
        CHECK(g.ring.end_frame(*f, {}));
        g.ring.wait_idle();
        g.alloc.invalidate(swap.readback.alloc);
        const double levels = ten ? 1023.0 : 255.0;
        const auto got = [&](uint32_t x, uint32_t y, uint32_t c) {
            const uint8_t* p = swap.px(x, y);
            uint32_t word = 0;
            std::memcpy(&word, p, sizeof word);
            return static_cast<double>(ten ? word >> (10 * c) & 1023u : p[2 - c]);  // R in the low bits; bytes B, G, R, A
        };
        const auto gammaed = [&](double x, double y, uint32_t c) {  // the nearest texel, clamped to the edge
            const size_t column = static_cast<size_t>(std::clamp(x, 0.0, kW - 1.0)), row = static_cast<size_t>(std::clamp(y, 0.0, kH - 1.0));
            return levels * std::pow(px[(row * kW + column) * 4 + c] / 65535.0, 1.0 / gamma);
        };
        double worst = 0;
        for (uint32_t y = 0; y < height; ++y)
            for (uint32_t x = 0; x < width; ++x)
                for (uint32_t c = 0; c < 3; ++c) {
                    const double u = (x + 0.5) * kW / width - 0.5, v = (y + 0.5) * kH / height - 0.5;
                    const double left = std::floor(u), top = std::floor(v);
                    const double upper = std::lerp(gammaed(left, top, c), gammaed(left + 1, top, c), u - left);
                    const double lower = std::lerp(gammaed(left, top + 1, c), gammaed(left + 1, top + 1, c), u - left);
                    worst = std::max(worst, std::fabs(got(x, y, c) - std::lerp(upper, lower, v - top)));
                }
        std::printf("present gamma %.0f, %.0f levels, %ux%u -> %ux%u: worst %.3f levels off the blit of the gammaed frame\n", gamma, levels, kW, kH, width, height, worst);
        CHECK(worst < (gamma == 1.0f && !ten && width == kW && height == kH ? 1e-9 : 1.1));  // 0.5 rounding + 0.45 dither + the GPU's own rounding
        frame_image.destroy(g.alloc);
        swap.destroy(g.alloc);
    }
    g.alloc.destroy(staging);
}

double luma(const uint8_t* p) { return 0.299 * p[0] + 0.587 * p[1] + 0.114 * p[2]; }

bool save_png(const std::string& path, const std::vector<uint8_t>& img, uint32_t w, uint32_t h) {
    std::vector<uint8_t> rgba = img;
    for (size_t i = 3; i < rgba.size(); i += 4) rgba[i] = 255;
    return render::write_png_rgba(path, w, h, rgba);
}

void land_map(Gpu& g, [[maybe_unused]] const std::string& src_dir, const char* root) {
    vfs::VfsConfig cfg;
    cfg.foc_root = root;
    std::string err;
    auto files = vfs::Vfs::create(cfg, &err);
    CHECK(files != nullptr);
    if (!files) return;
    render::EffectCache effects(files.get());
    assets::AssetCache cache(*files, effects.model_load_options());
    jobs::JobSystem js;
    render::Renderer rr;
    render::RendererDesc rd;
    rd.color_format = VK_FORMAT_R8G8B8A8_UNORM;
    rd.effects = &effects;
    rd.js = &js;
    rd.pipeline_cache_dir = std::filesystem::temp_directory_path() / "alamo_render_test_shadow_pso";
    CHECK(rr.init(g.ctx, g.alloc, g.up, rd));
    rr.set_frame_ring(&g.ring);
    data::GameDatabase db;
    CHECK(db.load(*files));
    render::GameTypeResolver resolver(db);
    CHECK(resolver.load_render_xml(*files));
    const uint32_t W = 1280, H = 720;
    Offscreen o;
    CHECK(o.create(g, W, H));
    {
        render::ModelStreamer streamer(rr, cache, js);
        const alamo::ParallelFor pf = jobs::make_parallel_for(js);
        render::MapScene scene;
        const char* map = std::getenv("ALAMO_SHADOW_TEST_MAP");
        if (!map || !*map) map = "_MP_LAND_ENDOR";
        const bool loaded = scene.load(*files, map, &resolver, pf, &err);
        CHECK(loaded);
        if (loaded && scene.start(rr, streamer, cache, {}, &err)) {
            rr.set_object_fade(render::MapScene::kLandObjectFadeBegin, render::MapScene::kLandObjectFadeEnd);
            const render::Float3 cc = scene.clear_color();
            const float clear[4] = {cc.x, cc.y, cc.z, 1.0f};
            render::OrbitCamera cam = scene.tactical_camera(static_cast<float>(W) / static_cast<float>(H));
            cam.distance *= 0.6f;
            render::RecordOptions ro;
            ro.threads = js.thread_count();
            ro.bloom_strength = 0.0f;  // isolate the darken
            render::DrawStats st;
            const render::ViewMatrices vm = render::make_view(cam, W, H, render::MapScene::kNear, render::MapScene::kFar);
            for (int k = 0; k < 3000 && !scene.ready(); ++k) {
                streamer.update();
                scene.update(rr, streamer);
                CHECK(frame(g, rr, o, vm, scene.instances(), ro, st, clear, scene.sky()));
            }
            bool done = false;
            for (int k = 0; k < 200 && !done; ++k) {
                streamer.update();
                scene.update(rr, streamer);
                render::RecordOptions soft = ro;
                soft.soft_shadows = true;
                CHECK(frame(g, rr, o, vm, scene.instances(), soft, st, clear, scene.sky()));
                const render::WorldStats& ws = scene.world().stats();
                done = k > 2 && st.pending_pipeline == 0 && st.translation_pending == 0 && st.post_pending == 0 && ws.terrain_pending == 0 &&
                       ws.water_pending == 0;
                if (!done) {
                    rr.wait_translations();
                    rr.wait_pipelines();
                }
            }
            CHECK(done);
            const size_t bytes = static_cast<size_t>(W) * H * 4;
            std::vector<uint8_t> img[3];  // off, hard, soft
            uint32_t volumes[3] = {};
            for (int mode = 0; mode < 3; ++mode) {
                render::RecordOptions r2 = ro;
                r2.shadows = mode != 0;
                r2.soft_shadows = mode == 2;
                for (int k = 0; k < 64; ++k) {  // until the mode's darken / blur pipelines exist
                    CHECK(frame(g, rr, o, vm, scene.instances(), r2, st, clear, scene.sky()));
                    if (st.post_pending == 0 && st.pending_pipeline == 0 && st.translation_pending == 0) break;
                    rr.wait_translations();
                    rr.wait_pipelines();
                }
                CHECK(st.post_pending == 0);
                volumes[mode] = st.shadow_volumes;
                CHECK(mode == 0 || st.darkened == (st.shadow_volumes > 0));
                CHECK(mode != 2 || st.soft_shadows == (st.shadow_volumes > 0));
                img[mode].assign(o.data(), o.data() + bytes);
            }
            CHECK(save_png(::alamo::test::artifact_dir() + "/render_shadow_off.png", img[0], W, H));
            CHECK(save_png(::alamo::test::artifact_dir() + "/render_shadow_hard.png", img[1], W, H));
            CHECK(save_png(::alamo::test::artifact_dir() + "/render_shadow_soft.png", img[2], W, H));
            double mean[3] = {0, 0, 0};
            size_t darker = 0, soft_darker = 0;
            for (size_t i = 0; i + 3 < bytes; i += 4) {
                for (int m = 0; m < 3; ++m) mean[m] += luma(&img[m][i]);
                const double off = luma(&img[0][i]), hard = luma(&img[1][i]), soft = luma(&img[2][i]);
                if (hard < off * 0.92) ++darker;
                if (soft < hard * 0.92 - 2.0) ++soft_darker;
            }
            const double n = static_cast<double>(bytes / 4);
            for (double& m : mean) m /= n;
            std::printf("land map shadows: volumes off/hard/soft %u/%u/%u; mean luma off %.2f / hard %.2f / soft %.2f; pixels darkened by hard %.2f %%, "
                        "pixels darker in soft than hard %.2f %%\n",
                        volumes[0], volumes[1], volumes[2], mean[0], mean[1], mean[2], 100.0 * static_cast<double>(darker) / n,
                        100.0 * static_cast<double>(soft_darker) / n);
            // Shader detail 0 = the fixed-function path: no shadow volumes, hard darken only.
            {
                render::RecordOptions fixed = ro;
                fixed.soft_shadows = true;
                fixed.shader_detail = 0;
                for (int k = 0; k < 8; ++k) CHECK(frame(g, rr, o, vm, scene.instances(), fixed, st, clear, scene.sky()));
                CHECK(st.shadow_volumes == 0 && !st.darkened && !st.soft_shadows);
                std::vector<uint8_t> f(o.data(), o.data() + bytes);
                size_t differ = 0;
                for (size_t i = 0; i + 3 < bytes; i += 4) differ += std::abs(luma(&f[i]) - luma(&img[0][i])) > 2.0 ? 1u : 0u;
                std::printf("shader detail 0: %.2f %% of the pixels differ from shadows off\n", 100.0 * static_cast<double>(differ) / (static_cast<double>(bytes) / 4.0));
                fixed.shader_detail = 1;  // dx8: shadows are back (soft needs the blur effect, any level >= 1 keeps it)
                for (int k = 0; k < 8; ++k) CHECK(frame(g, rr, o, vm, scene.instances(), fixed, st, clear, scene.sky()));
                CHECK(st.shadow_volumes > 0 && st.darkened);
            }
            // Water detail: the reflection / refraction targets the frame records (shader detail < 3 caps it).
            scene.world().set_crop_water_views(false);  // this camera sees no water: record them anyway
            const render::WorldStats& wst = scene.world().stats();
            if (wst.water_patches > 0) {
                struct Case { int water, shader; bool refl, refr; };
                const Case cases[] = {{2, 3, true, true}, {1, 3, true, false}, {0, 3, false, false}, {2, 2, true, false}, {2, 0, false, false}};
                for (const Case& c : cases) {
                    render::RecordOptions wo = ro;
                    wo.water_detail = c.water;
                    wo.shader_detail = c.shader;
                    for (int k = 0; k < 4; ++k) CHECK(frame(g, rr, o, vm, scene.instances(), wo, st, clear, scene.sky()));
                    CHECK(wst.reflection == c.refl && wst.refraction == c.refr);
                }
            } else {
                std::printf("water detail: %s has no water, skipped\n", map);
            }
            // [port] MSAA 4x: the stencil darken, the soft-shadow blur (its mid-scene resolve) and the water passes (single-sample
            // reflection / refraction targets beside the multisampled scene) run, and the soft frame stays the 1x soft frame.
            if (rr.msaa_samples(4) == 4) {
                render::RecordOptions mo = ro;
                mo.soft_shadows = true;
                mo.msaa = 4;
                for (int k = 0; k < 64; ++k) {  // until the multisampled pipelines exist
                    CHECK(frame(g, rr, o, vm, scene.instances(), mo, st, clear, scene.sky()));
                    if (k > 1 && st.post_pending == 0 && st.pending_pipeline == 0 && st.translation_pending == 0) break;
                    rr.wait_translations();
                    rr.wait_pipelines();
                }
                CHECK(st.msaa == 4 && st.post_pending == 0 && st.darkened && st.soft_shadows);
                {  // #1953: the mask resolve ends the darken pass, the frame's resolve the last scene pass
                    render::test::PassLog log(g.ctx);
                    CHECK(frame(g, rr, o, vm, scene.instances(), mo, st, clear, scene.sky()) && st.soft_shadows);
                    std::printf("MSAA 4x soft shadows: %zu rendering scopes, %d resolve, %d of them without a draw\n", log.passes().size(),
                                log.resolves(), log.empty_resolves());
                    CHECK(log.resolves() == 2 && log.empty_resolves() == 0);
                }
                CHECK(wst.water_patches == 0 || (wst.reflection && wst.refraction));
                double mean_ms = 0, diff = 0;
                for (size_t i = 0; i + 3 < bytes; i += 4) {
                    mean_ms += luma(o.data() + i);
                    diff += std::fabs(luma(o.data() + i) - luma(&img[2][i]));
                }
                mean_ms /= n;
                diff /= n;
                CHECK(save_png(::alamo::test::artifact_dir() + "/render_shadow_soft_msaa4.png", std::vector<uint8_t>(o.data(), o.data() + bytes), W, H));
                std::printf("MSAA 4x soft shadows: mean luma %.2f (1x %.2f), mean |1x - 4x| luma %.2f\n", mean_ms, mean[2], diff);
                CHECK(std::fabs(mean_ms - mean[2]) < mean[2] * 0.02);
                CHECK(diff < 3.0);
                render::RecordOptions back = ro;
                CHECK(frame(g, rr, o, vm, scene.instances(), back, st, clear, scene.sky()) && st.msaa == 1);
            }
            CHECK(volumes[1] > 0);  // the camera sees shadow casters
            CHECK(mean[2] > mean[1] * 0.97);
            CHECK(static_cast<double>(soft_darker) / n < 0.015);
        } else {
            std::printf("map: %s\n", err.c_str());
        }
        g.ring.wait_idle();
        scene.stop(rr);
        streamer.destroy_all();
    }
    o.destroy(g);
    rr.shutdown();
}

int run_gpu(const std::string& src_dir) {
    const bool do_vk = alamo::test::run_vulkan_part();
    const bool do_rvk = alamo::test::run_retail_vulkan_part();
    if (!do_vk && !do_rvk) return 0;
    const bool strict = render::setup_validation_env(src_dir);
    {
        rhi::Loader probe;
        if (!probe.open()) {
            std::printf("SKIP gpu: no Vulkan loader\n");
            return 0;
        }
    }
    Gpu g;
    rhi::ContextDesc cd;
    cd.app_name = "alamo_render_shadow_tests";
    cd.validation = strict ? rhi::Validation::Required : rhi::Validation::IfAvailable;
    if (!g.ctx.init(cd)) {
        std::printf(strict ? "FAIL gpu: no context with validation\n" : "SKIP gpu: no suitable Vulkan 1.3 device\n");
        return strict ? 1 : 0;
    }
    std::printf("gpu: %s, validation %s%s\n", g.ctx.caps().name.c_str(), g.ctx.validation_enabled() ? "on" : "off", strict ? " (required)" : "");
    CHECK(!strict || g.ctx.validation_enabled());
    rhi::FrameRingDesc fd;
    fd.frames_in_flight = 2;
    fd.uniform_bytes = 64ull << 20;
    fd.recording_threads = jobs::JobSystem::default_worker_count() + 1;
    CHECK(g.alloc.init(g.ctx) && g.up.init(g.ctx, g.alloc) && g.ring.init(g.ctx, g.alloc, fd));
    if (do_vk) {   // ---- output gamma over a flat frame
        render::Renderer r;
        render::RendererDesc rd;
        rd.color_format = render::scene_color_format(g.ctx);  // as the game: the frame stays in it until draw_output
        rd.translated = false;
        const bool ok = r.init(g.ctx, g.alloc, g.up, rd);
        CHECK(ok);
        Offscreen o;
        const rhi::Format format = rhi::from_vk(rd.color_format);
        CHECK(o.create(g, 64, 48, format));
        if (ok) {
            r.set_frame_ring(&g.ring);
            render::OrbitCamera cam;
            const render::ViewMatrices v = render::make_view(cam, 64, 48);
            const float clear[4] = {0.25f, 0.5f, 1.0f, 1.0f};
            render::RecordOptions ro;
            render::DrawStats st;
            auto mid = [&](float gamma) {
                CHECK(frame(g, r, o, v, {}, ro, st, clear, {}, gamma));
                return o.data() + (static_cast<size_t>(24) * 64 + 32) * 4;
            };
            // Dithered: the frame's mean keeps the fraction of a step that one rounded value would lose (no banding).
            const auto check_mean = [&](double want0, double want1) {
                double sum[2] = {0, 0};
                bool two_levels = false;
                const uint32_t n = o.w * o.h;
                for (uint32_t i = 0; i < n; ++i) {
                    const uint8_t* q = o.data() + static_cast<size_t>(i) * 4;
                    sum[0] += q[0];
                    sum[1] += q[1];
                    two_levels = two_levels || q[0] != o.data()[0];
                    CHECK(q[2] == 255);  // an exact level (1^x) stays exact
                }
                std::printf("mean: %.3f (want %.3f), %.3f (want %.3f)\n", sum[0] / n, want0, sum[1] / n, want1);
                CHECK(two_levels && std::fabs(sum[0] / n - want0) < 0.1 && std::fabs(sum[1] / n - want1) < 0.1);
            };
            const uint8_t* p = mid(1.0f);
            CHECK(std::abs(p[0] - 64) <= 1 && std::abs(p[1] - 128) <= 1 && p[2] == 255);
            check_mean(63.75, 127.5);  // the frame keeps the fraction of a step
            p = mid(2.0f);  // brighter: c^(1/2)
            std::printf("gamma 2: (%d,%d,%d) alpha %d\n", p[0], p[1], p[2], p[3]);
            CHECK(render::write_png_rgba(::alamo::test::artifact_dir() + "/gamma.png", o.w, o.h,
                                         {o.data(), static_cast<size_t>(o.w) * o.h * 4}));
            CHECK(std::abs(p[0] - 128) <= 2 && std::abs(p[1] - 180) <= 2 && p[2] == 255);
            check_mean(255.0 * std::sqrt(0.25), 255.0 * std::sqrt(0.5));
            p = mid(0.5f);  // darker: c^2
            CHECK(std::abs(p[0] - 16) <= 2 && std::abs(p[1] - 64) <= 2 && p[2] == 255);
            const uint8_t alpha = p[3];
            CHECK(alpha == 255);
            p = mid(1.0f);  // back to identity: the frame itself was never changed
            CHECK(std::abs(p[0] - 64) <= 1);
            for (const rhi::Format format : {rhi::Format::BGRA8, rhi::Format::RGB10A2})
                for (const float gamma : {1.0f, 2.0f}) present_gamma(g, r, gamma, format);
            // #66 FrameEffectAlpha: a request captures the frame it is made in (red); the next frames (blue) get the
            // capture blended over them with alpha 0.6, then 0.2; then the fade is over.
            render::FrameFade fade;
            const float red[4] = {1.0f, 0.0f, 0.0f, 1.0f}, blue[4] = {0.0f, 0.0f, 1.0f, 1.0f};
            auto faded = [&](const float (&c)[4], bool* fok) {
                const render::FrameFade::Step s = fade.frame(1.0f / 15);  // t += 0.1
                CHECK(frame(g, r, o, v, {}, ro, st, c, {}, 1.0f, &s, fok));
                if (s.capture && !*fok) fade.capture_failed();
                return o.data() + (static_cast<size_t>(24) * 64 + 32) * 4;
            };
            bool fok = false;
            fade.request();
            p = faded(red, &fok);  // the capture frame is drawn as is
            CHECK(fok && p[0] == 255 && p[2] == 0);
            p = faded(blue, &fok);
            std::printf("frame fade 0.6: (%d,%d,%d)\n", p[0], p[1], p[2]);
            CHECK(render::write_png_rgba(::alamo::test::artifact_dir() + "/fade.png", o.w, o.h,
                                         {o.data(), static_cast<size_t>(o.w) * o.h * 4}));
            CHECK(fok && std::abs(p[0] - 153) <= 2 && std::abs(p[2] - 102) <= 2);
            p = faded(blue, &fok);
            std::printf("frame fade 0.2: (%d,%d,%d)\n", p[0], p[1], p[2]);
            CHECK(fok && std::abs(p[0] - 51) <= 2 && std::abs(p[2] - 204) <= 2);
            p = faded(blue, &fok);  // t = 0.3 >= 0.25: over
            CHECK(fok && p[0] == 0 && p[2] == 255 && !fade.active());

            // An old capture is unusable at a different extent. Recreate both images, then
            // return to the original size and check that the smaller capture is ignored too.
            for (const uint32_t width : {48u, 64u}) {
                g.ring.wait_idle();
                o.destroy(g);
                if (!o.create(g, width, 48, format)) {
                    CHECK(false);
                    break;
                }
                const auto resized = render::make_view(cam, width, 48);
                const render::FrameFade::Step blend{.alpha = 0.5f};
                CHECK(frame(g, r, o, resized, {}, ro, st, clear, {}, 2.0f, &blend, &fok));
                CHECK(fok && std::abs(o.data()[0] - 128) <= 2 && o.data()[2] == 255);
                const render::FrameFade::Step capture{.capture = true};
                CHECK(frame(g, r, o, resized, {}, ro, st, red, {}, 1.0f, &capture, &fok) && fok);
                CHECK(frame(g, r, o, resized, {}, ro, st, blue, {}, 1.0f, &blend, &fok) && fok);
                CHECK(std::abs(o.data()[0] - 128) <= 1 && std::abs(o.data()[2] - 128) <= 1);
            }
            g.ring.wait_idle();
        }
        o.destroy(g);
        r.shutdown();
    }
    if (do_rvk) {
        const char* root = std::getenv("ALAMO_FOC_DATA");
        if (root && *root) {
            land_map(g, src_dir, root);
        } else {
            std::printf("real data: ALAMO_FOC_DATA not set, land map skipped\n");
        }
    }
    g.ring.wait_idle();
    g.ring.shutdown();
    g.up.shutdown();
    g.alloc.shutdown();
    CHECK(rhi::report_shutdown(g.ctx).clean());
    return 0;
}

}  // namespace

ALAMO_TEST_MAIN("alamo_render_shadow_tests") {
    if (run_gpu(ALAMO_RENDER_SOURCE_DIR) != 0) ++g_fail;  // a GPU failure (e.g. no context with validation required)
    std::printf("%s (%d failures)\n", g_fail ? "FAILED" : "PASSED", g_fail);
    return g_fail ? 1 : 0;
}
