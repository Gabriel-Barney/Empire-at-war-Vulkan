// alamo_render - lens flares (LensFlares.xml <LensFlare> / <Flare>; docs/re/LENS_FLARES_AND_LIGHT_SOURCES.md 1). See
// lens_flares.hpp.
#include "alamo/render/lens_flares.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

#include "alamo/core/ascii.hpp"
#include "alamo/data/values.hpp"
#include "alamo/data/xml.hpp"

namespace alamo::render {

namespace {

// One <Flare>: every field from its own defaults (Parse_Database_Entry 0x4831a0 resets the record per Flare).
Flare parse_flare(const data::XmlNode& e) {
    Flare f;
    for (data::XmlNode c = e.first_child(); c; c = c.next_sibling()) {
        const std::string_view n = c.name(), t = c.text();
        if (ascii_iequals(n, "Diffuse")) {
            if (const auto v = data::parse_vec3(t)) f.diffuse = {v->x, v->y, v->z};
        } else if (ascii_iequals(n, "Radius")) {
            if (const auto v = data::parse_float(t)) f.radius = *v;
        } else if (ascii_iequals(n, "Fraction")) {
            if (const auto v = data::parse_float(t)) f.fraction = *v;
        } else if (ascii_iequals(n, "Slot_X")) {
            if (const auto v = data::parse_int(t)) f.slot_x = *v;
        } else if (ascii_iequals(n, "Slot_Y")) {
            if (const auto v = data::parse_int(t)) f.slot_y = *v;
        } else if (ascii_iequals(n, "Num_Slots")) {
            if (const auto v = data::parse_int(t)) f.num_slots = *v;
        }
    }
    return f;
}

uint32_t d3dcolor(const Float3& c, float k) {
    auto byte = [k](float x) {
        const float v = std::clamp(x * k, 0.0f, 1.0f) * 255.0f + 0.5f;
        return static_cast<uint32_t>(v);
    };
    return 0xFF000000u | (byte(c.x) << 16) | (byte(c.y) << 8) | byte(c.z);
}

Float3 xform(const Mat4& m, const Float3& p) {
    const Float4 r = m * Float4{p.x, p.y, p.z, 1.0f};
    return {r.x, r.y, r.z};
}

}  // namespace

bool LensFlareLibrary::load(std::span<const uint8_t> xml) {
    const data::XmlDocument doc = data::XmlDocument::parse(xml, "LensFlares.xml");
    if (!doc.ok()) return false;
    for (data::XmlNode e = doc.root().first_child(); e; e = e.next_sibling()) {
        if (!ascii_iequals(e.name(), "LensFlare")) continue;
        LensFlareType t;
        t.name = std::string(e.attribute("Name"));
        if (t.name.empty()) continue;
        for (data::XmlNode c = e.first_child(); c; c = c.next_sibling())
            if (ascii_iequals(c.name(), "Flare")) t.flares.push_back(parse_flare(c));
        add(std::move(t));
    }
    return true;
}

void LensFlareLibrary::add(LensFlareType t) {
    for (LensFlareType& x : types_)
        if (ascii_iequals(x.name, t.name)) {
            x = std::move(t);
            return;
        }
    types_.push_back(std::move(t));
}

const LensFlareType* LensFlareLibrary::find(std::string_view name) const {
    for (const LensFlareType& t : types_)
        if (ascii_iequals(t.name, name)) return &t;
    return nullptr;
}

float lens_flare_visibility(const ViewMatrices& view, const Float3& light) {
    // The view direction is the camera's -Z (view_inv column 2 points backwards).
    const Float3 fwd{-view.view_inv.m[0][2], -view.view_inv.m[1][2], -view.view_inv.m[2][2]};
    Float3 d{light.x - view.eye.x, light.y - view.eye.y, light.z - view.eye.z};
    const float l = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z), lf = std::sqrt(fwd.x * fwd.x + fwd.y * fwd.y + fwd.z * fwd.z);
    if (!(l > 1e-6f) || !(lf > 1e-6f)) return 0.0f;
    const float c = (d.x * fwd.x + d.y * fwd.y + d.z * fwd.z) / (l * lf);
    if (c < kLensFlareConeCos) return 0.0f;
    const float x = std::clamp((c - kLensFlareConeCos) / (1.0f - kLensFlareConeCos), 0.0f, 1.0f);
    return x * x * (3.0f - 2.0f * x);
}

float lens_flare_fade(float current, float target, float dt) {
    if (target >= current) return target;
    return std::max(target, current - kLensFlareFadeRate * std::max(dt, 0.0f));
}

bool lens_flare_vertices(const Flare& f, const Float3& light, const ViewMatrices& view, float znear, float intensity,
                         PrimVertex (&out)[4]) {
    if (f.num_slots <= 0 || !(f.radius > 0.0f)) return false;
    // View space (camera at the origin looking down -Z): the light and the screen centre on the plane one unit past the
    // near plane, the quad centre between them at Fraction.
    const Float3 lv = xform(view.view, light);
    if (!(lv.z < -1e-6f)) return false;  // behind the camera
    // The light and the screen centre unprojected onto the near plane, the centre between them at Fraction, then pushed
    // one unit along the view direction (so a Fraction 0 flare sits at near / (near + 1) of the light's screen offset).
    const float depth = znear + 1.0f, s = znear / -lv.z;
    const float cx = lv.x * s * (1.0f - f.fraction), cy = lv.y * s * (1.0f - f.fraction);
    const float r = f.radius;
    const float n = static_cast<float>(f.num_slots), u0 = static_cast<float>(f.slot_x) / n, v0 = static_cast<float>(f.slot_y) / n,
                du = 1.0f / n;
    const Float3 corner[4] = {{cx - r, cy + r, -depth}, {cx + r, cy + r, -depth}, {cx + r, cy - r, -depth}, {cx - r, cy - r, -depth}};
    const float uv[4][2] = {{u0, v0}, {u0 + du, v0}, {u0 + du, v0 + du}, {u0, v0 + du}};
    const uint32_t color = d3dcolor(f.diffuse, intensity);
    for (int i = 0; i < 4; ++i) {
        const Float3 w = xform(view.view_inv, corner[i]);
        out[i].pos[0] = w.x;
        out[i].pos[1] = w.y;
        out[i].pos[2] = w.z;
        out[i].color = color;
        out[i].uv[0] = uv[i][0];
        out[i].uv[1] = uv[i][1];
    }
    return true;
}

void LensFlareGeometry::build(std::span<const LensFlareSource> lights, const ViewMatrices& view, float znear, float dt) {
    vertices.clear();
    indices.clear();
    sources = quads = hidden = 0;
    std::map<uint64_t, float> next;
    for (const LensFlareSource& s : lights) {
        if (!s.type) continue;
        ++sources;
        const auto it = fade_.find(s.key);
        const float vis = lens_flare_visibility(view, s.position);
        // Outside the cone the intensity is cut to 0 at once; inside it follows the visibility with the fade.
        const float k = vis > 0.0f ? lens_flare_fade(it == fade_.end() ? 0.0f : it->second, vis, dt) : 0.0f;
        next[s.key] = k;
        if (!(k > 0.0f)) {
            ++hidden;
            continue;
        }
        for (const Flare& f : s.type->flares) {
            PrimVertex q[4];
            if (!lens_flare_vertices(f, s.position, view, znear, k, q)) continue;
            const uint32_t base = static_cast<uint32_t>(vertices.size());
            vertices.insert(vertices.end(), q, q + 4);
            for (uint32_t i : kLaserKiteIndices) indices.push_back(base + i);
            ++quads;
        }
    }
    fade_ = std::move(next);
}

}  // namespace alamo::render

// ------------------------------------------------------------------------------------------ renderer side
#include <cstring>
#include <memory>
#include <string>

#include "alamo/core/log.hpp"
#include "alamo/render/hardpoints.hpp"
#include "alamo/render/renderer.hpp"
#include "render_internal.hpp"

namespace alamo::render {

bool RendererCore::init_lens_flares(const TextureSource& textures, const LensFlareLibrary& library) {
    if (!ctx_ || !desc_.effects) return false;
    shutdown_lens_flares();
    flare_lib_ = library;
    flare_fx_ = desc_.effects->get("PrimAdditive");
    flare_pass_ = nullptr;
    if (flare_fx_)
        for (const materials::ResolvedPass& p : flare_fx_->passes) {
            if (p.restore_only) continue;
            if (p.fixed_function && p.ff) flare_pass_ = &p;
            break;
        }
    if (!flare_pass_ || !flare_fx_->effect) {
        log::warnf("render", "lens flares: Engine\\PrimAdditive has no fixed-function pass; flares not drawn");
        return false;
    }
    auto tpl = std::make_shared<materials::FfDrawTemplate>();
    const materials::ParamStore store;
    std::string err;
    if (!tpl->build(*flare_pass_->ff, *flare_fx_->effect, store.lookup(), true, &err)) {
        log::warnf("render", "lens flares: PrimAdditive template: %s", err.c_str());
        return false;
    }
    flare_tpl_ = std::move(tpl);
    flare_tex_.name = kLensFlareTexture;
    flare_tex_.role = assets::TextureRole::Color;
    std::shared_ptr<const assets::TextureAsset> a = textures ? textures(flare_tex_.name, flare_tex_.role) : nullptr;
    assets::TextureAsset fb;
    if (!a) {
        fb = assets::make_fallback_texture(flare_tex_.role);
        flare_tex_.fallback = true;
        log::warnf("render", "lens flares: texture %s not found, using a fallback", flare_tex_.name.c_str());
    }
    if (!upload_texture(flare_tex_, a ? *a : fb)) return false;
    flares_init_ = true;
    return true;
}

void RendererCore::shutdown_lens_flares() {
    if (flare_tex_.image) release_texture(flare_tex_.resident ? flare_tex_.slot : 0u, &flare_tex_.image);
    flare_tex_ = GpuTexture{};
    for (rhi::Buffer& b : flare_vb_) {
        release_buffer(b);
        b = rhi::Buffer{};
    }
    for (VkDeviceSize& s : flare_vb_size_) s = 0;
    flare_tpl_.reset();
    flare_pass_ = nullptr;
    flare_fx_.reset();
    flare_src_.clear();
    flare_time_ = -1.0f;
    flares_init_ = false;
}

void RendererCore::collect_lens_flares(std::span<const Instance> sky, const ViewMatrices& view, bool space) {
    flare_src_.clear();
    if (!flares_init_ || flare_lib_.size() == 0) return;
    for (size_t i = 0; i < sky.size(); ++i) {
        const Instance& s = sky[i];
        if (!s.model || !s.model->asset) continue;
        const assets::ModelAsset& m = *s.model->asset;
        for (uint32_t p = 0; p < m.proxies.size(); ++p) {
            const assets::Proxy& px = m.proxies[p];
            if (px.hidden) continue;
            const LensFlareType* t = flare_lib_.find(px.name);
            if (!t) continue;
            // The proxy bone's world position (land skydomes follow the camera, as build_sky places them).
            Mat3x4 owner = s.transform;
            if (!space) {
                Mat3x4 tr;
                tr.m[0][3] = view.eye.x;
                tr.m[1][3] = view.eye.y;
                tr.m[2][3] = view.eye.z;
                owner = tr * s.transform;
            }
            const Mat3x4 w = attachment_transform(m, owner, s.bone_world, static_cast<int32_t>(px.bone));
            LensFlareSource src;
            src.type = t;
            src.position = {w.m[0][3], w.m[1][3], w.m[2][3]};
            src.key = (static_cast<uint64_t>(i) << 32) | p;
            flare_src_.push_back(src);
        }
    }
}

void RendererCore::draw_lens_flares(rhi::Frame& frame, VkCommandBuffer cmd, const ViewMatrices& background, DrawStats& st) {
    const float dt = flare_time_ < 0.0f ? 0.0f : std::max(0.0f, time_ - flare_time_);
    flare_time_ = time_;
    flare_geo_.build(flare_src_, background, kBackgroundNear, dt);
    st.lens_flare_sources += flare_geo_.sources;
    if (flare_geo_.quads == 0) return;
    if (flare_tex_.image && !flare_tex_.resident && up_->ready(flare_tex_.ticket)) {
        flare_tex_.slot = allocate_texture_slot(flare_tex_.image.view, "lens flare");
        flare_tex_.resident = true;
    }
    if (!flares_init_ || !flare_tex_.resident) {
        ++st.lens_flare_pending;
        return;
    }
    // One per-slot dynamic buffer: the vertices, then the 32-bit indices.
    const VkDeviceSize vb = flare_geo_.vertices.size() * sizeof(PrimVertex);
    const VkDeviceSize ib_off = (vb + 63) / 64 * 64, need = ib_off + flare_geo_.indices.size() * sizeof(uint32_t);
    const uint32_t slot = frame.slot() % 4;
    rhi::Buffer& buf = flare_vb_[slot];
    if (flare_vb_size_[slot] < need) {
        if (buf) alloc_->destroy(buf);  // this slot's previous frame has completed
        const VkDeviceSize size = std::max<VkDeviceSize>(need + need / 2, 4 * 1024);
        if (!alloc_->create_buffer(size, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT, rhi::MemoryUsage::Dynamic,
                                   buf, "render.lens_flares") ||
            !buf.mapped()) {
            if (buf) alloc_->destroy(buf);
            flare_vb_size_[slot] = 0;
            ++st.lens_flare_pending;
            return;
        }
        flare_vb_size_[slot] = size;
    }
    auto* base = static_cast<uint8_t*>(buf.mapped());
    std::memcpy(base, flare_geo_.vertices.data(), static_cast<size_t>(vb));
    std::memcpy(base + ib_off, flare_geo_.indices.data(), flare_geo_.indices.size() * sizeof(uint32_t));
    alloc_->flush(buf.alloc);
    FfGeoDraw g;
    g.fx = flare_fx_;
    g.pass = flare_pass_;
    g.tpl = flare_tpl_.get();
    g.layout = materials::VertexLayout::PrimVert;
    g.vb = buf.handle;
    g.ib = buf.handle;
    g.first_index = static_cast<uint32_t>(ib_off / sizeof(uint32_t));
    g.index_count = static_cast<uint32_t>(flare_geo_.indices.size());
    g.tex[0] = flare_tex_.slot;
    g.sampler[0] = materials::kSamplerWrapLinear;  // stage-0 address WRAP
    g.cull_none = true;
    g.no_depth_write = true;
    g.fog = false;  // the background scene has no fog
    if (ff_geometry_draws(frame, cmd, background, std::span<const FfGeoDraw>(&g, 1)) == 1) {
        st.lens_flare_quads += flare_geo_.quads;
        ++st.draws;
        ++st.ff_draws;
    } else {
        ++st.lens_flare_pending;
    }
}

}  // namespace alamo::render
