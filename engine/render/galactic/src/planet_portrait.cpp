// Planet portraits (see planet_portrait.hpp).
#include "alamo/render/galactic/planet_portrait.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include "alamo/core/ascii.hpp"
#include "alamo/data/values.hpp"
#include "alamo/render/camera.hpp"
#include "alamo/render/sim_view.hpp"
#include "alamo/rhi/context.hpp"
#include "alamo/rhi/sync.hpp"

namespace alamo::render {

namespace {
// The type name of a portrait name, or `name` itself when it is already a bare type name.
std::string_view type_of(std::string_view name) { return is_planet_portrait_name(name) ? planet_portrait_type(name) : name; }
assets::Float3 turned(const assets::Float3& p) {
    const float c = std::cos(kPlanetSceneTurn), s = std::sin(kPlanetSceneTurn);
    return {c * p.x - s * p.y, s * p.x + c * p.y, p.z};
}

// The portrait is drawn with RecordOptions::coverage_alpha over (0, 0, 0, 0): colour premultiplied, alpha = the
// coverage of the opaque and alpha-blended passes, additive light (the planet's glow quad) in the colour only.
// The GUI blends straight alpha (SrcAlpha / InvSrcAlpha), so [port]: alpha = max(coverage, brightest channel) and
// the colour divided by it; the result composites as colour + dialog x (1 - alpha): opaque pixels unchanged, the
// glow added over the dialog (dimming it by the glow's brightness), black background fully transparent.
void straight_alpha(std::vector<uint8_t>& px) {
    for (size_t i = 0; i + 3 < px.size(); i += 4) {
        const uint32_t a = std::max<uint32_t>({px[i + 3], px[i], px[i + 1], px[i + 2]});
        px[i + 3] = static_cast<uint8_t>(a);
        if (a == 0 || a == 255) continue;
        for (size_t c = 0; c < 3; ++c)
            px[i + c] = static_cast<uint8_t>(std::min<uint32_t>(255u, (px[i + c] * 255u + a / 2u) / a));
    }
}
}  // namespace

bool is_planet_portrait_name(std::string_view name) {
    return ascii_istarts_with(name, kPlanetPortraitPrefix) && name.size() > kPlanetPortraitPrefix.size();
}
std::string planet_portrait_name(std::string_view planet_type) { return std::string(kPlanetPortraitPrefix) + std::string(planet_type); }
std::string_view planet_portrait_type(std::string_view name) {
    return is_planet_portrait_name(name) ? name.substr(kPlanetPortraitPrefix.size()) : std::string_view{};
}

PlanetPortraits::PlanetPortraits(Renderer& r, rhi::Allocator& alloc, rhi::FrameRing& ring, GalacticModelSource& models,
                                 const GalacticTypeTable& types)
    : r_(&r), alloc_(&alloc), ring_(&ring), models_(&models), types_(&types) {}

PlanetSceneConstants load_planet_scene_constants(const data::XmlNode& root) {
    PlanetSceneConstants c;
    if (!root) return c;
    float v[4];
    // Battle_Load_Planet_Viewport: kept, not applied yet (planet_portrait.hpp [port]).
    if (data::parse_floats(root.child_text("Battle_Load_Planet_Viewport"), v, 4) == 4) std::copy(v, v + 4, c.viewport);
    // ledger: consumes GameConstants.Battle_Load_Planet_Direction
    if (data::parse_floats(root.child_text("Battle_Load_Planet_Direction"), v, 3) == 3) c.direction = {v[0], v[1], v[2]};
    // ledger: consumes GameConstants.Battle_Load_Planet_Ambient
    if (data::parse_floats(root.child_text("Battle_Load_Planet_Ambient"), v, 3) == 3) c.ambient = {v[0], v[1], v[2]};
    return c;
}

CameraParams planet_scene_camera(const assets::Aabb& b, const PlanetSceneConstants& c) {
    CameraParams cp;
    cp.target = {0, 0, 0};             // the model's translation [H]
    cp.fov_x = std::atan(0.5f);        // 0x261ab0(-0.25, 0.25, ...): fov = atan(right - left) [H]
    cp.znear = 1.0f;
    cp.zfar = 10000.0f;
    float half = 0.0f;                 // |half-extent| of the turned model's world box
    if (b.valid()) {
        assets::Float3 mn{1e30f, 1e30f, 1e30f}, mx{-1e30f, -1e30f, -1e30f};
        for (int k = 0; k < 8; ++k) {
            const assets::Float3 p = turned({(k & 1) ? b.max.x : b.min.x, (k & 2) ? b.max.y : b.min.y, (k & 4) ? b.max.z : b.min.z});
            mn = {std::min(mn.x, p.x), std::min(mn.y, p.y), std::min(mn.z, p.z)};
            mx = {std::max(mx.x, p.x), std::max(mx.y, p.y), std::max(mx.z, p.z)};
        }
        const float hx = 0.5f * (mx.x - mn.x), hy = 0.5f * (mx.y - mn.y), hz = 0.5f * (mx.z - mn.z);
        half = std::sqrt(hx * hx + hy * hy + hz * hz);
    }
    const float d = std::max(half, 1e-3f) * 0.5f / std::tan(0.5f * cp.fov_x);  // [H] the extra x 0.5
    const assets::Float3 dir = c.direction;
    const float len = std::sqrt(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
    if (len > 1e-6f) {
        cp.yaw = std::atan2(dir.y, dir.x);
        cp.pitch = std::atan2(dir.z, std::sqrt(dir.x * dir.x + dir.y * dir.y));
    }
    cp.distance = std::max(len, 1e-6f) * d;  // Direction is not normalised [H]
    return cp;
}

Lighting planet_scene_lighting(const PlanetSceneConstants& c) {
    Lighting l = Lighting::space_default();
    constexpr float kDeg = 0.017453292f;
    l.set_sun_angles(-30.0f * kDeg, 45.0f * kDeg);  // 0x276d80(-0.5236, 0.7854) [H]
    l.sun.color = l.sun.specular = {1, 1, 1};       // [M] never set: the default white
    l.sun.intensity = 0.5f;                         // 0x276f90 [H]
    l.fill[0].intensity = l.fill[1].intensity = 0.0f;
    l.ambient = c.ambient;
    l.clear_color = {0, 0, 0};
    l.fog_enabled = false;
    l.environment = "battle load planet scene";
    l.skydome[0].clear();
    l.skydome[1].clear();
    return l;
}

PlanetPortraits::~PlanetPortraits() { destroy(); }

const PlanetPortraits::Job* PlanetPortraits::find(std::string_view name) const {
    auto it = jobs_.find(ascii_upper(type_of(name)));
    return it == jobs_.end() ? nullptr : it->second.get();
}

std::shared_ptr<const assets::TextureAsset> PlanetPortraits::texture(std::string_view name) {
    const std::string_view t = type_of(name);
    if (t.empty()) return nullptr;
    auto [it, inserted] = jobs_.try_emplace(ascii_upper(t));
    if (inserted) {
        it->second = std::make_unique<Job>();
        it->second->type = std::string(t);
        const objects::TypeIndex ti = types_->find(t);
        if (ti == objects::kNone || !types_->valid(ti) || (*types_)[ti].model.empty()) it->second->state = State::Failed;
    }
    return it->second->state == State::Ready ? it->second->tex : nullptr;
}

bool PlanetPortraits::failed(std::string_view name) const {
    const Job* j = find(name);
    return j && j->state == State::Failed;
}

void PlanetPortraits::free_gpu(Job& j) {
    if (j.color) alloc_->destroy(j.color);
    if (j.pixels) alloc_->destroy(j.pixels);
    if (j.depth) alloc_->destroy(j.depth);
    if (j.readback.handle) alloc_->destroy(j.readback);
}

void PlanetPortraits::collect(Job& j) {
    if (j.state != State::InFlight || ring_->completed_value() < j.frame) return;
    if (j.incomplete) {  // pipelines were still compiling: draw again (images kept)
        j.state = State::Queued;
        return;
    }
    alloc_->invalidate(j.readback.alloc);
    const auto* px = static_cast<const uint8_t*>(j.readback.mapped());
    auto tex = std::make_shared<assets::TextureAsset>();
    const uint32_t n = kPlanetPortraitSize;
    tex->name = planet_portrait_name(j.type);
    tex->format = assets::TextureFormat::RGBA8;
    tex->width = tex->height = n;
    tex->mip_levels = 1;
    tex->data.assign(px, px + static_cast<size_t>(n) * n * 4);
    straight_alpha(tex->data);
    assets::TextureLevel l;
    l.width = l.height = n;
    l.size = tex->data.size();
    tex->levels = {l};
    j.tex = std::move(tex);
    j.state = State::Ready;
    free_gpu(j);
}

bool PlanetPortraits::render_job(Job& j, rhi::Frame& frame, VkCommandBuffer cmd) {
    const objects::TypeIndex ti = types_->find(j.type);
    const std::string& model = (*types_)[ti].model;
    const GpuModel* m = models_->model(model);
    if (!m || !m->resident()) {
        if (models_->model_failed(model) || ++j.waited > kModelWaitFrames) {
            j.state = State::Failed;
            free_gpu(j);
        }
        return true;
    }
    const uint32_t n = kPlanetPortraitSize;
    if (!j.color) {
        rhi::ImageDesc cd;
        cd.format = rhi::from_vk(r_->color_format());
        cd.width = cd.height = n;
        cd.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        cd.name = "planet_portrait";
        rhi::ImageDesc dd = cd;
        dd.format = rhi::from_vk(r_->depth_format());
        dd.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        dd.name = "planet_portrait_depth";
        rhi::ImageDesc pd = cd;
        pd.format = rhi::Format::RGBA8;
        pd.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;  // sampled: for its view
        pd.name = "planet_portrait_pixels";
        if (!alloc_->create_image(cd, j.color) || !alloc_->create_image(dd, j.depth) || !alloc_->create_image(pd, j.pixels) ||
            !alloc_->create_buffer(static_cast<VkDeviceSize>(n) * n * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, rhi::MemoryUsage::Readback,
                                   j.readback)) {
            j.state = State::Failed;
            free_gpu(j);
            return false;
        }
    }
    // #1246: the battle load screen's planet scene (planet_scene_camera / planet_scene_lighting).
    const ViewMatrices vm = camera_view(planet_scene_camera(m->drawn_bounds(), scene_), n, n);
    Instance in;
    in.model = m;
    in.transform = object_transform({0, 0, 0}, {std::sin(kPlanetSceneTurn), -std::cos(kPlanetSceneTurn), 0.0f}, 1.0f);
    r_->prepare_pipelines(*m);

    const rhi::DeviceFns& fn = alloc_->context().vkd();
    PassTarget pt;
    pt.color = j.color.handle;
    pt.color_view = j.color.attachment_view ? j.color.attachment_view : j.color.view;
    pt.depth = j.depth.handle;
    pt.depth_view = j.depth.attachment_view ? j.depth.attachment_view : j.depth.view;
    pt.extent = {n, n};
    pt.clear[0] = pt.clear[1] = pt.clear[2] = pt.clear[3] = 0.0f;
    pt.color_after = rhi::ImageState::TransferSrc;
    const Lighting lit = planet_scene_lighting(scene_);
    const Lighting saved = r_->lighting();
    r_->set_lighting(lit);
    begin_pass(fn, cmd, pt);
    DrawStats st;
    RecordOptions ro;
    ro.coverage_alpha = true;  // alpha = coverage; additive light becomes alpha in collect() [port]
    const bool ok = r_->draw(frame, cmd, vm, std::span<const Instance>(&in, 1), DrawMode::Lit, ro, &st);
    end_pass(fn, cmd, pt);
    r_->set_lighting(saved);
    rhi::CopyImage drawn{j.color.handle, pt.extent, j.color.vk_format(), VK_IMAGE_ASPECT_COLOR_BIT, pt.color_after, pt.color_after};
    rhi::CopyImage pixels{j.pixels.handle, pt.extent, j.pixels.vk_format(), VK_IMAGE_ASPECT_COLOR_BIT, rhi::ImageState::Undefined,
                          rhi::ImageState::TransferSrc};
    rhi::cmd_stretch_rect(fn, cmd, drawn, pixels);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {n, n, 1};
    fn.vkCmdCopyImageToBuffer(cmd, j.pixels.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, j.readback.handle, 1, &copy);
    const VkBufferMemoryBarrier2 hb = rhi::buffer_barrier(j.readback.handle, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                                          VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
    rhi::cmd_barrier(fn, cmd, {}, std::span<const VkBufferMemoryBarrier2>(&hb, 1));
    j.frame = frame.number();
    j.incomplete = !ok || st.pending_pipeline != 0 || st.translation_pending != 0 || st.draws == 0;
    j.state = State::InFlight;
    return ok;
}

void PlanetPortraits::record(rhi::Frame& frame, VkCommandBuffer cmd) {
    for (auto& [k, j] : jobs_) collect(*j);
    for (auto& [k, j] : jobs_)
        if (j->state == State::Queued) (void)render_job(*j, frame, cmd);
}

void PlanetPortraits::destroy() {
    for (auto& [k, j] : jobs_) free_gpu(*j);
    jobs_.clear();
}

}  // namespace alamo::render
