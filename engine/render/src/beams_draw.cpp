// alamo_render - ability beams, renderer side (legacy docs/re/ABILITY_VISUALS.md 4.1 draw 0x37fa50): Engine\PrimAdditive batches per
// texture in the Transparent bucket. The CPU side (animation, geometry) is in beams.cpp. #319: the tactical waypoint lines
// (waypoint_lines.hpp) are drawn here too, after the beams, with Engine\PrimAlpha (0x3e9e0's render mode 2).
#include <algorithm>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "alamo/core/ascii.hpp"
#include "alamo/core/log.hpp"
#include "alamo/render/beams.hpp"
#include "alamo/render/renderer.hpp"
#include "alamo/render/waypoint_lines.hpp"
#include "render_internal.hpp"

namespace alamo::render {

// A Prim effect's first fixed-function pass and its draw template.
struct BeamPrimFx {
    std::shared_ptr<const materials::MaterialEffect> fx;
    const materials::ResolvedPass* pass = nullptr;
    std::shared_ptr<const materials::FfDrawTemplate> tpl;
};

struct RendererCore::BeamRenderState {
    TextureSource source;
    LightningLibrary lightning;
    BeamAnimator anim;
    CableAnimator cables;  // #1294 Cable_Ability ropes (kBeamCable instances)
    BeamGeometry geo;
    BeamPrimFx add;    // Engine\PrimAdditive: the beams
    BeamPrimFx alpha;  // Engine\PrimAlpha: the waypoint lines (no pass: not drawn)
    std::vector<WaypointLine> waypoints;
    WaypointLineGeometry wgeo;
    std::map<std::string, GpuTexture> tex;  // lower-case texture name -> texture (loaded on first use)
    rhi::Buffer vb[4];                      // per frame-ring slot: vertices then 32-bit indices
    VkDeviceSize vb_size[4] = {};
};

namespace {
// The first fixed-function pass of a Prim effect and its draw template; false (with a warning) when there is none.
bool load_prim_fx(EffectCache& effects, const char* name, BeamPrimFx& out) {
    out.fx = effects.get(name);
    if (out.fx)
        for (const materials::ResolvedPass& p : out.fx->passes) {
            if (p.restore_only) continue;
            if (p.fixed_function && p.ff) out.pass = &p;
            break;
        }
    if (!out.pass || !out.fx->effect) {
        log::warnf("render", "beams: Engine\\%s has no fixed-function pass", name);
        out.pass = nullptr;
        return false;
    }
    auto tpl = std::make_shared<materials::FfDrawTemplate>();
    const materials::ParamStore store;
    std::string err;
    if (!tpl->build(*out.pass->ff, *out.fx->effect, store.lookup(), true, &err)) {
        log::warnf("render", "beams: %s template: %s", name, err.c_str());
        out.pass = nullptr;
        return false;
    }
    out.tpl = std::move(tpl);
    return true;
}
}  // namespace

bool RendererCore::init_beams(const TextureSource& textures, const LightningLibrary* lightning) {
    if (!ctx_ || !desc_.effects) return false;
    shutdown_beams();
    auto st = std::make_shared<BeamRenderState>();
    if (!load_prim_fx(*desc_.effects, "PrimAdditive", st->add)) {
        log::warnf("render", "beams: ability beams not drawn");
        return false;
    }
    if (!load_prim_fx(*desc_.effects, "PrimAlpha", st->alpha)) log::warnf("render", "beams: waypoint lines not drawn");
    st->source = textures;
    st->lightning = lightning ? *lightning : LightningLibrary::builtin();
    st->anim.set_lightning(&st->lightning);
    beams_ = std::move(st);
    return true;
}

void RendererCore::release_beams() { shutdown_beams(); }

bool RendererCore::beams_ready() const { return beams_ && beams_->add.pass && beams_->add.tpl; }

const BeamGeometry& RendererCore::last_beam_geometry() const {
    static const BeamGeometry kEmpty;
    return beams_ ? beams_->geo : kEmpty;
}

const WaypointLineGeometry& RendererCore::last_waypoint_geometry() const {
    static const WaypointLineGeometry kEmpty;
    return beams_ ? beams_->wgeo : kEmpty;
}

void RendererCore::set_beams(std::span<const BeamInstance> beams, uint64_t tick) {
    if (!beams_) {
        beams_active_ = false;
        return;
    }
    std::vector<BeamInstance> ribbons, ropes;
    for (const BeamInstance& b : beams) (b.kind == kBeamCable ? ropes : ribbons).push_back(b);
    beams_->anim.step(tick, ribbons);
    beams_->cables.step(tick, ropes);
    beams_active_ = !beams_->anim.draws().empty() || !beams_->cables.draws().empty() || !beams_->waypoints.empty();
}

void RendererCore::set_waypoint_lines(std::span<const WaypointLine> lines) {
    if (!beams_) return;
    beams_->waypoints.assign(lines.begin(), lines.end());
    beams_active_ = !beams_->anim.draws().empty() || !beams_->cables.draws().empty() || !beams_->waypoints.empty();
}

void RendererCore::shutdown_beams() {
    if (beams_) {
        for (auto& [name, t] : beams_->tex)
            if (t.image) release_texture(t.resident ? t.slot : 0u, &t.image);
        for (rhi::Buffer& b : beams_->vb) release_buffer(b);
    }
    beams_.reset();
    beams_active_ = false;
}

void RendererCore::draw_beams(rhi::Frame& frame, VkCommandBuffer cmd, const ViewMatrices& view, DrawStats& st) {
    if (!beams_ || !beams_->add.pass) return;
    BeamRenderState& bs = *beams_;
    bs.geo.build(bs.anim.draws(), view, bs.cables.draws());
    if (bs.alpha.pass) bs.wgeo.build(bs.waypoints, view);
    else bs.wgeo = {};
    if (bs.geo.batches.empty() && bs.wgeo.indices.empty()) return;
    // Textures: loaded on first use, resident once the upload landed (a batch whose texture is not resident waits).
    auto resident = [&](const std::string& name) -> const GpuTexture* {
        const std::string key = ascii_lower(name);
        auto it = bs.tex.find(key);
        if (it == bs.tex.end()) {
            GpuTexture t;
            t.name = name;
            t.role = assets::TextureRole::Color;
            std::shared_ptr<const assets::TextureAsset> a = bs.source ? bs.source(t.name, t.role) : nullptr;
            assets::TextureAsset fb;
            if (!a) {
                fb = assets::make_fallback_texture(t.role);
                t.fallback = true;
                log::warnf("render", "beams: texture %s not found, using a fallback", t.name.c_str());
            }
            if (!upload_texture(t, a ? *a : fb)) return nullptr;
            it = bs.tex.emplace(key, std::move(t)).first;
        }
        GpuTexture& t = it->second;
        if (t.image && !t.resident && up_->ready(t.ticket)) {
            t.slot = allocate_texture_slot(t.image.view, "beam");
            t.resident = true;
        }
        return t.resident ? &t : nullptr;
    };
    struct Ready {
        uint32_t first_index, index_count;
        const GpuTexture* tex;
        bool alpha;  // waypoint lines and #1294 ALPHA cables (PrimAlpha), else a beam batch (PrimAdditive)
        bool lines = false;  // the waypoint lines
    };
    std::vector<Ready> ready;
    for (const BeamGeometry::Batch& batch : bs.geo.batches) {
        const GpuTexture* t = resident(batch.texture);
        if (!t) {
            ++st.beam_pending;
            continue;
        }
        // a cable batch in PrimAlpha falls back to PrimAdditive when Engine\PrimAlpha has no pass
        ready.push_back({batch.first_index, batch.index_count, t, batch.alpha && bs.alpha.pass != nullptr, false});
    }
    // the waypoint lines follow the beam data in the buffer (vertex and index offsets shifted by the beams')
    const auto wv0 = static_cast<uint32_t>(bs.geo.vertices.size()), wi0 = static_cast<uint32_t>(bs.geo.indices.size());
    if (!bs.wgeo.indices.empty()) {
        if (const GpuTexture* t = resident(waypoint_texture_))  // #734 WaypointLineTextureName
            ready.push_back({wi0, static_cast<uint32_t>(bs.wgeo.indices.size()), t, true, true});
        else
            ++st.beam_pending;
    }
    if (ready.empty()) return;
    const VkDeviceSize vbytes = (bs.geo.vertices.size() + bs.wgeo.vertices.size()) * sizeof(PrimVertex);
    const VkDeviceSize ibytes = (bs.geo.indices.size() + bs.wgeo.indices.size()) * sizeof(uint32_t);
    const VkDeviceSize ib_off = (vbytes + 63) / 64 * 64, need = ib_off + ibytes;
    const uint32_t slot = frame.slot() % 4;
    rhi::Buffer& buf = bs.vb[slot];
    if (bs.vb_size[slot] < need) {
        if (buf) alloc_->destroy(buf);  // this slot's previous frame has completed
        const VkDeviceSize size = std::max<VkDeviceSize>(need + need / 2, 16 * 1024);
        if (!alloc_->create_buffer(size, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT, rhi::MemoryUsage::Dynamic,
                                   buf, "render.beams") ||
            !buf.mapped()) {
            if (buf) alloc_->destroy(buf);
            bs.vb_size[slot] = 0;
            ++st.beam_pending;
            return;
        }
        bs.vb_size[slot] = size;
    }
    auto* base = static_cast<uint8_t*>(buf.mapped());
    std::memcpy(base, bs.geo.vertices.data(), bs.geo.vertices.size() * sizeof(PrimVertex));
    std::memcpy(base + bs.geo.vertices.size() * sizeof(PrimVertex), bs.wgeo.vertices.data(), bs.wgeo.vertices.size() * sizeof(PrimVertex));
    auto* ib = reinterpret_cast<uint32_t*>(base + ib_off);
    std::memcpy(ib, bs.geo.indices.data(), bs.geo.indices.size() * sizeof(uint32_t));
    for (size_t i = 0; i < bs.wgeo.indices.size(); ++i) ib[wi0 + i] = wv0 + bs.wgeo.indices[i];
    alloc_->flush(buf.alloc);
    std::vector<FfGeoDraw> draws;
    draws.reserve(ready.size());
    const auto ib_first = static_cast<uint32_t>(ib_off / sizeof(uint32_t));
    bool lines_drawn = false;
    for (const Ready& r : ready) {
        const BeamPrimFx& fx = r.alpha ? bs.alpha : bs.add;
        FfGeoDraw g;
        g.fx = fx.fx;
        g.pass = fx.pass;
        g.tpl = fx.tpl.get();
        g.layout = materials::VertexLayout::PrimVert;
        g.vb = buf.handle;
        g.vb_offset = 0;
        g.ib = buf.handle;
        g.first_index = ib_first + r.first_index;
        g.index_count = r.index_count;
        g.tex[0] = r.tex->slot;
        g.sampler[0] = materials::kSamplerWrapLinear;  // mode 1 tiles U (0 .. 200 per segment)
        g.cull_none = true;
        g.no_depth_write = true;
        g.fog = true;
        draws.push_back(std::move(g));
        lines_drawn = lines_drawn || r.lines;
    }
    const uint32_t drawn = ff_geometry_draws(frame, cmd, view, std::span<const FfGeoDraw>(draws.data(), draws.size()));
    if (drawn == draws.size()) {
        st.beam_ribbons += bs.geo.ribbons;
        st.beam_dots += bs.geo.dots;
        st.beam_bolts += bs.geo.bolts;
        st.beam_cables += bs.geo.cables;
        if (lines_drawn) {
            st.waypoint_lines += bs.wgeo.lines;
            st.waypoint_pieces += bs.wgeo.pieces;
        }
        st.draws += drawn;
        st.ff_draws += drawn;
    } else {
        st.beam_pending += static_cast<uint32_t>(draws.size()) - drawn;
    }
}

}  // namespace alamo::render
