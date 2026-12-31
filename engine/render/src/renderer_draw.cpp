// Renderer: frame constants, build and record of the draw lists (split from renderer.cpp).
#include "alamo/render/renderer.hpp"
#include <algorithm>
#include <cassert>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <unordered_map>
#include "alamo/core/file_provider.hpp"
#include "alamo/core/hash.hpp"
#include "alamo/core/log.hpp"
#include "alamo/jobs/job_system.hpp"
#include "alamo/materials/constants.hpp"
#include "alamo/materials/params.hpp"
#include "alamo/render/convert.hpp"
#include "alamo/render/frustum.hpp"
#include "alamo/render/ssao.hpp"
#include "alamo/render/world.hpp"
#include "render_internal.hpp"
#include "fx2_reader.hpp"
#include "smaa.hpp"  // [port] SMAA
#include "taa.hpp"  // [port] TAA
#include "renderer_shared.hpp"

namespace alamo::render {
using namespace detail;
// record_items sets one dither value in both push blocks.
static_assert(materials::kPushDitherMask == shaderxlat::kPushDitherMask);

// ------------------------------------------------------------------------------ frame constants

const SceneLightConstants& RendererCore::scene_lights() {
    SlcCache& c = slc_cache_;
    const Lighting& l = lighting_;
    const bool same = c.valid && std::memcmp(&c.sun, &l.sun, sizeof c.sun) == 0 &&
                      std::memcmp(&c.fill[0], &l.fill[0], sizeof c.fill[0]) == 0 &&
                      std::memcmp(&c.fill[1], &l.fill[1], sizeof c.fill[1]) == 0 &&
                      std::memcmp(&c.flash, &l.flash, sizeof c.flash) == 0 &&
                      std::memcmp(&c.ambient, &l.ambient, sizeof c.ambient) == 0 &&
                      c.bombard.size() == l.bombard.size() &&  // #314 the bombardment lights are in the SH too
                      (l.bombard.empty() || std::memcmp(c.bombard.data(), l.bombard.data(), l.bombard.size() * sizeof(DirLight)) == 0);
    if (!same) {
        c.sun = l.sun;
        c.fill[0] = l.fill[0];
        c.fill[1] = l.fill[1];
        c.flash = l.flash;
        c.ambient = l.ambient;
        c.bombard = l.bombard;  // keeps its capacity: no allocation once it has held the most lights
        c.slc = scene_light_constants(l);
        c.valid = true;
    }
    return c.slc;
}

void RendererCore::frame_constants(const ViewMatrices& v, uint32_t extras, materials::FrameCB& cb) {
    fill_frame_cb(v, time_, cb);
    fill_frame_lights(lighting_, cb);
    const SceneLightConstants& slc = scene_lights();
    std::copy(slc.sph_all.begin(), slc.sph_all.end(), cb.sph_all);
    std::copy(slc.sph_fill.begin(), slc.sph_fill.end(), cb.sph_fill);
    if (extras & kFcbFog) apply_scene_fog(lighting_, cb);
    if (extras & kFcbFade) {
        distance_fade_vals(fade_begin_, fade_end_, cb.fog_vals_fade_vals.z, cb.fog_vals_fade_vals.w);
        cb.shadow_params.x = kShadowExtrusionDistance;  // SHADOW_EXTRUSION_DISTANCE, FrameCB.shadow_params.x
    }
    if (extras & kFcbWorld) {
        cb.cloud_tex_u = cloud_u_;
        cb.cloud_tex_v = cloud_v_;
        cb.fow_tex_u = fow_u_;
        cb.fow_tex_v = fow_v_;
    }
}

namespace {
bool sh_zero(const materials::float4* m, size_t count) {
    for (size_t i = 0; i < count; ++i)
        if (m[i].x != 0.0f || m[i].y != 0.0f || m[i].z != 0.0f || m[i].w != 0.0f) return false;
    return true;
}
bool sh_contract_ok(const materials::FrameCB& cb, const SceneLightConstants& slc) {
    const bool lit_all = !sh_zero(slc.sph_all.data(), slc.sph_all.size());
    const bool lit_fill = !sh_zero(slc.sph_fill.data(), slc.sph_fill.size());
    return !(lit_all && sh_zero(cb.sph_all, 12)) && !(lit_fill && sh_zero(cb.sph_fill, 12));
}
}  // namespace

bool RendererCore::frame_cb_sh_ok(const materials::FrameCB& cb, const Lighting& lighting) {
    return sh_contract_ok(cb, scene_light_constants(lighting));
}

bool RendererCore::upload_frame_cb(rhi::Frame& frame, const materials::FrameCB& cb, rhi::BufferRange& out) {
    if (!sh_contract_ok(cb, scene_lights()) && fcb_violations_.fetch_add(1) == 0)
        log::errorf("render", "FrameCB uploaded with zero SH under a lit scene (SH lighting contract)");
    const rhi::UniformAlloc a = frame.alloc_uniform(sizeof cb);
    if (!a) return false;
    std::memcpy(a.ptr, &cb, sizeof cb);
    out = {a.buffer, a.offset, sizeof cb};
    return true;
}

// ------------------------------------------------------------------------------------------ draw




namespace detail {

// Every corner of the box deeper than `depth` along the view direction (camera looks along -Z).
bool beyond_depth(const Mat4& view, const assets::Aabb& b, float depth) {
    for (int i = 0; i < 8; ++i) {
        const Float4 p{(i & 1) ? b.max.x : b.min.x, (i & 2) ? b.max.y : b.min.y, (i & 4) ? b.max.z : b.min.z, 1.0f};
        if (-(view * p).z <= depth) return false;
    }
    return true;
}

materials::CullMode mirrored_cull(materials::CullMode c) {
    return c == materials::CullMode::Front ? materials::CullMode::Back
                                           : (c == materials::CullMode::Back ? materials::CullMode::Front : c);
}

// RecordOptions::coverage_alpha [port]: "over" passes accumulate coverage (One / InvSrcAlpha), other blends keep
// the destination alpha (an additive glow quad would otherwise write its texture alpha over its whole square).
void coverage_alpha_key(materials::PsoKey& k) {
    if (!k.blend_enable) return;
    if (k.src_color == materials::BlendFactor::SrcAlpha && k.dst_color == materials::BlendFactor::OneMinusSrcAlpha &&
        k.color_op == materials::BlendOp::Add) {
        k.src_alpha = materials::BlendFactor::One;
        k.dst_alpha = materials::BlendFactor::OneMinusSrcAlpha;
        k.alpha_op = materials::BlendOp::Add;
    } else {
        k.color_write_mask = static_cast<uint8_t>(k.color_write_mask & 0x7u);
    }
}

bool is_cloud_slot(const materials::ResolvedPass& p, uint32_t slot) {
    for (const materials::SamplerBinding& sb : p.samplers)
        if (sb.slot == slot) return alamo::iequals(sb.texture_semantic, "CLOUD_TEXTURE");
    return false;
}
// FOW_TEXTURE semantic (or the FXOs' m_FOWTexture parameter, which carries it).
bool is_fow_binding(const materials::SamplerBinding& sb) {
    return alamo::iequals(sb.texture_semantic, "FOW_TEXTURE") || alamo::iequals(sb.texture_param, "m_FOWTexture");
}
bool is_fow_slot(const materials::ResolvedPass& p, uint32_t slot) {
    for (const materials::SamplerBinding& sb : p.samplers)
        if (sb.slot == slot) return is_fow_binding(sb);
    return false;
}

template <class F>
void for_range(jobs::JobSystem* js, bool parallel, uint32_t count, uint32_t grain, F&& fn) {
    if (parallel && js && count > grain) js->parallel_for(count, grain, fn);
    else if (count) fn(0u, count);
}

}  // namespace detail

RendererCore::Built& RendererCore::built(BuiltSlot slot) {
    std::unique_ptr<Built>& b = built_[slot];
    if (!b) b = std::make_unique<Built>();
    return *b;
}

namespace {
// Float4 index of a ring allocation: how the translated programs' push block names a register image.
uint32_t ring_register(const rhi::UniformAlloc& a) { return static_cast<uint32_t>(a.offset / sizeof(materials::float4)); }

// Set 0 of the translated mesh programs: both float bindings cover the whole frame ring (the push block names each draw's
// images in it), int / bool constants are uniform ranges.
VkDescriptorSet ring_constants(const rhi::Context& ctx, rhi::DescriptorAllocator& sets, const rhi::StandardLayouts& layouts, VkBuffer ring,
                               const rhi::BufferRange& vib = {}, const rhi::BufferRange& pib = {}) {
    const bool int_bool = vib.buffer || pib.buffer;
    const VkDescriptorSet set = sets.allocate(layouts.constants(int_bool, true));
    if (!set) return VK_NULL_HANDLE;
    rhi::write_constants_storage(ctx, set, ring, 0, VK_WHOLE_SIZE, ring, 0, VK_WHOLE_SIZE);
    if (int_bool) rhi::write_int_bool_constants(ctx, set, vib.buffer, vib.offset, pib.buffer, pib.offset);
    return set;
}
}  // namespace

bool RendererCore::xt_prepare(XTemplate& t, rhi::Frame& frame, uint32_t thread, const EngineFrame& f, const float (&pixel_offset)[4],
                          bool fog) {
    t.ok = false;
    t.set0 = t.set1 = VK_NULL_HANDLE;
    t.vs_base = t.ps_base = t.shared_bytes = 0;
    t.vib_r = t.pib_r = rhi::BufferRange{};
    if (!t.g || !t.pass || !t.tp || !t.model || !t.g->effect || !t.g->effect->effect || !t.pass->pass || !t.pass->pass->vs_plan ||
        !t.pass->pass->ps_plan)
        return false;
    const GpuSubmesh& g = *t.g;
    const GpuPass& p = *t.pass;
    const GpuModel& gm = *t.model;
    const materials::TranslatedProgram& tp = *t.tp;
    const fx::Effect& fxe = *g.effect->effect;
    const materials::ResolvedPass& rp = *p.pass;
    const bool ib = tp.vs_int_bool || tp.ps_int_bool;
    if (!t.analysed) xt_analyse(t, fxe, rp);
    if (t.params != g.params.get()) {  // material values changed: both frame images are stale
        t.params = g.params.get();
        t.slots[0].valid = t.slots[1].valid = false;
    }
    t.cur = nullptr;
    EngineFrame masked;
    mask_frame(f, t.frame_mask, masked);
    for (const XTemplate::Slot& s : t.slots)
        if (s.valid && std::memcmp(&s.frame, &masked, sizeof masked) == 0) t.cur = &s;
    if (!t.cur) {
        XTemplate::Slot& s = t.slots[t.next];
        t.next ^= 1u;
        xt_fill_slot(t, s, masked, fxe, rp, t.params, ib);
        t.cur = &s;
    }
    auto upload = [&](const rhi::UniformAlloc& a, const void* src) {
        if (!a) return false;
        std::memcpy(a.ptr, src, static_cast<size_t>(a.size));
        t.shared_bytes += static_cast<uint32_t>(a.size);
        return true;
    };
    auto upload_registers = [&](const materials::float4* c, const shaderxlat::ShaderInterface& iface, uint32_t& base) {
        const rhi::UniformAlloc a = frame.alloc_storage(iface.constant_registers() * sizeof *c);
        base = ring_register(a);
        return upload(a, c);
    };
    auto upload_int_bool = [&](const materials::IntBoolConstants& c, rhi::BufferRange& r) {
        const rhi::UniformAlloc a = frame.alloc_uniform(sizeof c);
        r = {a.buffer, a.offset, a.size};
        return upload(a, &c);
    };
    if (t.vs_static && !upload_registers(t.cur->vs.c, tp.vs.iface, t.vs_base)) return false;
    if (t.ps_static && !upload_registers(t.cur->ps.c, tp.ps.iface, t.ps_base)) return false;
    if (ib && !t.ib_draw) {
        if (tp.vs_int_bool && !upload_int_bool(t.cur->vib, t.vib_r)) return false;
        if (tp.ps_int_bool && !upload_int_bool(t.cur->pib, t.pib_r)) return false;
        const VkBuffer ring = tp.vs_int_bool ? t.vib_r.buffer : t.pib_r.buffer;
        t.set0 = ring_constants(*ctx_, frame.descriptors(thread), std_layouts_, ring, t.vib_r, t.pib_r);
        if (!t.set0) return false;
    }
    // Combined samplers (set 1): the same for every draw of the pass in this build.
    t.set1 = frame.descriptors(thread).allocate(std_layouts_.textures());
    if (!t.set1) return false;
    rhi::TextureBinding tb[rhi::kTextureSlots];
    uint32_t ntb = 0;
    const uint32_t aniso = aniso_cap();
    for (const shaderxlat::SamplerDesc& sd : tp.ps.iface.samplers) {
        if (sd.slot >= rhi::kTextureSlots || ntb >= rhi::kTextureSlots) continue;
        const GpuPass::XSlot* xs = nullptr;
        for (const GpuPass::XSlot& x : p.xslots)
            if (x.slot == sd.slot) xs = &x;
        VkImageView view_handle = white_.view;  // D3D9 default for a missing 2D texture: white
        if (sd.dim == shaderxlat::TextureDim::Cube) view_handle = white_cube_.view;
        else if (sd.dim == shaderxlat::TextureDim::Volume) view_handle = white_3d_.view;
        else if (cloud_view_ && (!xs || xs->tex < 0) && is_cloud_slot(rp, sd.slot))
            view_handle = cloud_view_;  // engine-bound CLOUD_TEXTURE (the world's clouds)
        else if (fow_view_ && (!xs || xs->tex < 0) && is_fow_slot(rp, sd.slot))
            view_handle = fow_view_;    // engine-bound FOW_TEXTURE (white while the fog of war is off)
        else if (xs && xs->tex >= 0 && static_cast<size_t>(xs->tex) < gm.textures.size() &&
                 gm.textures[static_cast<size_t>(xs->tex)].resident && gm.textures[static_cast<size_t>(xs->tex)].image)
            view_handle = gm.textures[static_cast<size_t>(xs->tex)].image.view;
        const materials::SamplerKey sk = xs ? xs->key : materials::SamplerKey{};
        tb[ntb++] = {sd.slot, view_handle, samplers_.get(to_rhi_sampler(sk, aniso, aniso_)), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    }
    if (ntb) rhi::write_textures(*ctx_, t.set1, std::span<const rhi::TextureBinding>(tb, ntb));
    shaderxlat::TranslatedPush push = rp.translated_push;
    // Scene fog (D3DRS_FOGENABLE from the scene, vertex fog from FOG_VALS) unless the pass sets FogEnable = FALSE;
    // same state as the hot-set path (Built::fog).
    push.flags &= ~(shaderxlat::kPushFog | (3u << shaderxlat::kFogTableShift));
    if (fog && !p.fog_off) {
        push.flags |= shaderxlat::kPushFog;
        push.fog_color[0] = lighting_.fog_color.x;
        push.fog_color[1] = lighting_.fog_color.y;
        push.fog_color[2] = lighting_.fog_color.z;
    }
    std::copy(pixel_offset, pixel_offset + 4, push.pixel_offset);
    t.push = push;
    t.ok = true;
    return true;
}

namespace {
// Items i and j (j = i + 1) form one instanced draw: everything but their DrawData (and, translated, their per-draw
// register images) equal, not in a back-to-front bucket (legacy docs/re/SPACE_AND_OPEN.md D.1: only the sorted buckets keep strict
// per-object order by depth; merging there is not done even though the order would be kept).
bool same_draw(const RendererCore::Built::Item& a, const RendererCore::Built::Item& b, const std::vector<RendererCore::Built::Group>& groups) {
    if (a.pipeline != b.pipeline || a.bucket != b.bucket || a.pass != b.pass || a.fading != b.fading) return false;
    if (a.bucket == PhaseBucket::Transparent || a.bucket == PhaseBucket::Heat) return false;
    // Q3: translated items (always the instanced form) share one call when they use the same program and register-image
    // template (their per-draw images are consecutive in the build's storage block); int / bool constants (per-draw
    // uniform images) are never merged.
    if (a.tp || b.tp) {
        if (a.tp != b.tp || a.xt != b.xt || a.tp->vs_int_bool || a.tp->ps_int_bool) return false;
    }
    return groups[a.group].g == groups[b.group].g;
}
}  // namespace

bool RendererCore::build(rhi::Frame& frame, const ViewMatrices& view, std::span<const Instance> instances, DrawMode mode,
                     const RecordOptions& opts, Built& out, DrawStats& st, bool main_list, const SideView& side) {
    using Group = Built::Group;
    using Item = Built::Item;
    using clock = std::chrono::steady_clock;
    using PassMemo = BuildCache::PassMemo;
    using SubMemo = BuildCache::SubMemo;
    using ModelMemo = BuildCache::ModelMemo;
    const auto t0 = clock::now();
    const bool par = opts.threads > 1 && desc_.js != nullptr;
    const uint32_t n_inst = static_cast<uint32_t>(instances.size());
    out.set0 = {};  // `out` is a reused list
    if (!bc_) bc_ = std::make_unique<BuildCache>();
    BuildCache& bc = *bc_;
    if (++bc.stamp == 0) {  // wrapped: no stale stamp may equal a new one
        for (BuildCache::MemoSet& s : bc.sets)
            for (ModelMemo& m : s.memos) {
                m.stamp = 0;
                for (PassMemo& pm : m.passes)
                    if (pm.xt) pm.xt->stamp = 0;
            }
        bc.stamp = 1;
    }
    const uint32_t stamp = bc.stamp;

    // ---- Per-model memo (persistent, serial, first-appearance order). Instances share models, so PipelineManager
    // (mutex) and the translation table are touched only while a model still waits for a pipeline / program.
    const int cfg = (mode == DrawMode::Lit ? 1 : 0) | (external_ ? 2 : 0) | (opts.mirrored ? 4 : 0) | (sky_build_ ? 8 : 0) |
                    (opts.coverage_alpha ? 16 : 0) | (!external_ && render_pass_ != rp_scene_ ? 32 : 0);  // [port] MSAA class
    BuildCache::MemoSet& ms = bc.sets[cfg];
    if (ms.render_pass != render_pass_) {  // colour format changed: every key differs
        ms.clear();
        ms.render_pass = render_pass_;
    }
    ms.models.clear();
    bc.inst_model.assign(n_inst, UINT32_MAX);
    bool memo_rebuilt = false;
    for (uint32_t i = 0; i < n_inst; ++i) {
        const GpuModel* m = instances[i].model;
        if (!m || !m->buffers_ready || !m->asset) continue;
        bool inserted = false;
        const uint32_t fresh = ms.free_slots.empty() ? static_cast<uint32_t>(ms.memos.size()) : ms.free_slots.back();
        const uint32_t slot = ms.index.find_or_insert(m, fresh, inserted);
        if (inserted) {
            if (!ms.free_slots.empty()) ms.free_slots.pop_back();
            else ms.memos.emplace_back();
        }
        bc.inst_model[i] = slot;
        ModelMemo& mm = ms.memos[slot];
        if (mm.stamp == stamp) continue;
        mm.stamp = stamp;
        ms.models.push_back(slot);
        if (mm.built && mm.uid == m->uid && m->uid != 0 && mm.model == m) continue;
        // (Re)build: the model was (re-)uploaded since (new uid) or was never seen.
        memo_rebuilt = true;
        mm.model = m;
        mm.uid = m->uid;
        mm.built = true;
        mm.resolved = false;
        mm.subs.assign(m->submeshes.size(), SubMemo{});
        mm.passes.clear();
        for (size_t si = 0; si < m->submeshes.size(); ++si) {
            const GpuSubmesh& g = m->submeshes[si];
            mm.subs[si].first_pass = static_cast<uint32_t>(mm.passes.size());
            if (mode != DrawMode::Lit || g.lit != LitStatus::Lit) continue;
            for (const GpuPass& p : g.passes) {
                PassMemo& pm = mm.passes.emplace_back();
                if (p.translated) {
                    pm.xt = std::make_unique<XTemplate>();
                    pm.xt->model = m;
                    pm.xt->g = &g;
                    pm.xt->pass = &p;
                }
            }
        }
    }
    // Resolution of the lit passes (both LIGHT_SCALE variants): until every wanted pipeline and translated program
    // exists, re-queried every build (same requests and results as a fresh per-build memo).
    for (uint32_t slot : ms.models) {
        ModelMemo& mm = ms.memos[slot];
        if (mm.resolved) continue;
        const GpuModel& m = *mm.model;
        bool done = true;
        for (size_t si = 0; si < m.submeshes.size(); ++si) {
            const GpuSubmesh& g = m.submeshes[si];
            SubMemo& sm = mm.subs[si];
            sm.lit = sm.translating = sm.no_translation = false;
            if (mode != DrawMode::Lit || g.lit != LitStatus::Lit) continue;
            sm.lit = true;
            for (size_t pi = 0; pi < g.passes.size(); ++pi) {
                const GpuPass& p = g.passes[pi];
                PassMemo& pm = mm.passes[sm.first_pass + pi];
                // Both variants: select_exact() picks one of the pair per draw. The fading one is only
                // requested when the pass can fade, so no pipeline is compiled that is never used.
                const bool can_fade = p.pass->fade_dynamic || p.pass->fade_expr;
                pm.tp = nullptr;
                if (p.translated) {
                    // Track B: translation job first (one per program pair), then the pipeline.
                    // Q3: mesh passes use the instanced form (storage-buffer register images, instanced runs).
                    pm.tp = translated_mesh_program(g.effect, *p.pass);
                    bool unusable = !dxc_ok_;
                    if (!pm.tp && !unusable) {
                        std::lock_guard<std::mutex> lock(xlat_mutex_);
                        auto it = xlat_.find(xlat_key_of(*p.pass, true));
                        unusable = it != xlat_.end() && it->second->state.load() == 2;
                    }
                    if (unusable) {
                        sm.lit = false;
                        sm.no_translation = true;
                    } else if (!pm.tp) {
                        sm.translating = true;
                        done = false;
                    }
                    if (pm.xt) pm.xt->tp = pm.tp;
                }
                for (int v = 0; v < 2; ++v) {
                    if (p.translated && !pm.tp) {
                        pm.pipe[v] = VK_NULL_HANDLE;
                        pm.hash[v] = 0;
                        continue;
                    }
                    materials::PsoKey k = p.translated ? translated_key(g, p, *pm.tp, v) : draw_key_variant(g, p, v);
                    if (opts.mirrored) k.cull = mirrored_cull(k.cull);
                    if (opts.coverage_alpha) coverage_alpha_key(k);
                    pm.hash[v] = materials::hash(k);
                    const bool wanted = (v == 0 || can_fade) && sm.lit;
                    pm.pipe[v] = wanted ? psos_.get(k) : VK_NULL_HANDLE;
                    if (wanted && !pm.pipe[v]) done = false;
                }
            }
        }
        mm.resolved = done;
    }
    if (side.prepare_only) {
        if (memo_rebuilt) ms.ranks_valid = false;  // the next full build ranks the new submeshes
        return true;
    }
    // Effect ranks and material-hash ranks of the build's models, both order-preserving, so the packed 64-bit
    // sort key below orders exactly like (effect, pass, material hash). Effect order = legacy docs/re/SPACE_AND_OPEN.md D.1: the
    // original's global effect list in first-creation order (GpuSubmesh::effect_order), effects outside the list
    // after it by name. Pure function of the model set + installed shader files (deterministic); recomputed only
    // when the set of models changes.
    if (memo_rebuilt || !ms.ranks_valid || ms.models != ms.last_models) {
        auto effect_less = [](const GpuSubmesh* a, const GpuSubmesh* b) {
            return a->effect_order != b->effect_order ? a->effect_order < b->effect_order : a->effect_name < b->effect_name;
        };
        std::vector<const GpuSubmesh*>& effect_names = bc.effect_names;
        effect_names.clear();
        rank_scratch_.clear();
        uint32_t max_passes = 0;
        for (uint32_t slot : ms.models)
            for (const GpuSubmesh& g : ms.memos[slot].model->submeshes) {
                if (!g.effect_name.empty()) effect_names.push_back(&g);
                rank_scratch_.push_back(g.material_hash);
                max_passes = std::max(max_passes, static_cast<uint32_t>(g.passes.size()));
            }
        std::sort(effect_names.begin(), effect_names.end(), effect_less);
        effect_names.erase(std::unique(effect_names.begin(), effect_names.end(),
                                       [](const GpuSubmesh* a, const GpuSubmesh* b) {
                                           return a->effect_order == b->effect_order && a->effect_name == b->effect_name;
                                       }),
                           effect_names.end());
        std::sort(rank_scratch_.begin(), rank_scratch_.end());
        rank_scratch_.erase(std::unique(rank_scratch_.begin(), rank_scratch_.end()), rank_scratch_.end());
        const std::vector<uint64_t>& mat_hashes = rank_scratch_;
        uint32_t sub_rank = 0;
        for (uint32_t slot : ms.models) {
            ModelMemo& mm = ms.memos[slot];
            for (size_t si = 0; si < mm.model->submeshes.size(); ++si) {
                const GpuSubmesh& g = mm.model->submeshes[si];
                SubMemo& sm = mm.subs[si];
                sm.rank = g.effect_name.empty()
                              ? 0u
                              : 1u + static_cast<uint32_t>(std::lower_bound(effect_names.begin(), effect_names.end(), &g, effect_less) -
                                                           effect_names.begin());
                sm.mat_rank = static_cast<uint32_t>(std::lower_bound(mat_hashes.begin(), mat_hashes.end(), g.material_hash) -
                                                    mat_hashes.begin());
                sm.sub_rank = sub_rank++;
            }
        }
        ms.effect_count = static_cast<uint32_t>(effect_names.size());
        ms.mat_count = static_cast<uint32_t>(mat_hashes.size());
        ms.sub_count = sub_rank;
        ms.max_passes = max_passes;
        ms.last_models = ms.models;
        ms.ranks_valid = true;
    }

    // ---- A1 (parallel, per-index outputs): cull, LOD, counts.
    using InstInfo = BuildCache::InstInfo;
    std::vector<InstInfo>& info = bc.info;
    info.assign(n_inst, InstInfo{});
    // Per-draw expression inputs (LIGHT_SCALE, TIME, VIEWINVERSE as a row-major D3DXMATRIX, FOW, team colour).
    float view_inv16[16];
    for (int r = 0; r < 4; ++r)
        for (int cc = 0; cc < 4; ++cc) view_inv16[r * 4 + cc] = view.view_inv.m[cc][r];
    auto expr_inputs = [&](const Instance& in) {
        materials::ExprInputs e;
        e.light_scale = in.light_scale;
        e.time = time_;
        e.view_inv = view_inv16;
        e.fow_tex_u = &fow_u_;
        e.fow_tex_v = &fow_v_;
        if (cloud_view_) {  // land world attached: FF texture transforms read the live cloud matrices
            e.cloud_tex_u = &cloud_u_;
            e.cloud_tex_v = &cloud_v_;
        }
        e.colorization = in.team_color_override ? &in.team_color : nullptr;
        return e;
    };
    // All chosen pipelines of a lit submesh ready? (variants chosen per pass with select_exact; bit pi of
    // `variants` = variant of pass pi, kept for the first 30 passes).
    auto lit_ready = [&](const GpuSubmesh& g, const ModelMemo& mm, const SubMemo& sm, const materials::ExprInputs& e,
                         uint32_t& variants) {
        variants = 0;
        for (size_t pi = 0; pi < g.passes.size(); ++pi) {
            const int v = pass_variant(g.passes[pi], e);
            if (!mm.passes[sm.first_pass + pi].pipe[v]) return false;
            if (v && pi < 30) variants |= 1u << pi;
        }
        return true;
    };
    // Per (instance, submesh) result of A1 for A2 (no second visibility / readiness / variant evaluation):
    // kSubGroup = drawn as a group, kSubLit = lit with every pipeline ready, low 30 bits = pass variants.
    constexpr uint32_t kSubGroup = 1u << 31, kSubLit = 1u << 30;
    std::vector<uint32_t>& sub_off = bc.sub_off;
    sub_off.resize(n_inst);
    uint32_t n_sub = 0;
    for (uint32_t i = 0; i < n_inst; ++i) {
        sub_off[i] = n_sub;
        if (bc.inst_model[i] != UINT32_MAX) n_sub += static_cast<uint32_t>(instances[i].model->submeshes.size());
    }
    std::vector<uint32_t>& sub_state = bc.sub_state;
    sub_state.assign(n_sub, 0);
    auto submesh_drawn = [&](const Instance& in, const GpuSubmesh& g, int lod) {
        const std::span<const uint8_t> hidden = in.mesh_hidden.empty() ? std::span<const uint8_t>(in.model->mesh_hidden) : in.mesh_hidden;
        if (g.mesh < hidden.size() && hidden[g.mesh]) return false;
        if (g.alt >= 0 && g.alt != in.alt) return false;  // R4: other damage alternates
        if (g.effect && !(side.buckets >> static_cast<uint32_t>(g.bucket) & 1u)) return false;
        if (in.no_shadow && g.effect && g.bucket == PhaseBucket::Shadow) return false;  // R5 stealth: shadow bit cleared
        if (g.silhouette && !in.silhouette) return false;  // #733 only with the object's OcclusionRenderPass pair
        return g.vertices && g.indices && (g.lod < 0 || g.lod == lod);
    };
    // Shadow-volume and Heat passes have no unlit stand-in, in any draw mode: while their pipelines compile
    // (Lit) or always (Unlit) they are skipped. An unlit draw would put them into Opaque / Transparent (a
    // shadow volume drawn white through the hull); Heat is never remapped, legacy docs/re/SPACE_AND_OPEN.md B.6.
    // #733 a silhouette variant has none either (it would cover the unit in white).
    auto no_fallback = [&](const GpuSubmesh& g) {
        return g.silhouette || (g.effect && (g.bucket == PhaseBucket::Heat || g.bucket == PhaseBucket::Shadow));
    };
    const std::vector<uint32_t>& inst_model = bc.inst_model;
    materials::FrameCB fcb;
    frame_constants(view, kFcbScene, fcb);
    const Frustum view_frustum = frustum_of(side.cull ? *side.cull : view.view_proj);
    // ShadowVolume.hlsl pushes vertices away from the sun. Expand each plane towards
    // the sun by the projected reach so a caster can leave the view before its shadow.
    const bool can_cast_shadows = main_list && !external_ && mode == DrawMode::Lit && shadows_enabled(opts);
    const auto& sun = fcb.light0_vector;
    const auto casts_into_view = [&](const Instance& in, const assets::Aabb& box) {
        const auto& m = in.transform.m;
        const float scale = std::sqrt(m[0][0] * m[0][0] + m[1][0] * m[1][0] + m[2][0] * m[2][0]);
        const float reach = fcb.shadow_params.x * std::max(1.0f, scale);  // a skinned volume reaches the plain distance
        Frustum f = view_frustum;
        for (auto& p : f.p) p[3] += reach * std::max(0.0f, -(p[0] * sun.x + p[1] * sun.y + p[2] * sun.z));
        return aabb_visible(f, box);
    };
    for_range(desc_.js, par, n_inst, 32, [&](uint32_t b, uint32_t e) {
        for (uint32_t ii = b; ii < e; ++ii) {
            if (inst_model[ii] == UINT32_MAX) continue;
            const Instance& in = instances[ii];
            InstInfo& o = info[ii];
            ++o.st.instances;
            const GpuModel& gm = *in.model;
            const assets::Aabb& local = in.has_user_bounds ? in.user_bounds : gm.bounds;  // #1237
            const assets::Aabb box = local.valid() ? assets::transform_aabb(in.transform, local) : assets::Aabb{};
            const bool shadow_only = opts.frustum_cull && box.valid() && !aabb_visible(view_frustum, box);
            if (shadow_only && (!can_cast_shadows || in.no_shadow || !casts_into_view(in, box))) {
                ++o.st.culled;
                continue;
            }
            // Culling frustum far plane = Object_Fade_End (legacy docs/re/RENDER.md 3.4 / camera +0x3c).
            // an Exclude_From_Distance_Fade type is never faded / culled by distance.
            if (opts.frustum_cull && fade_end_ > 0.0f && !in.no_distance_fade && box.valid() && beyond_depth(view.view, box, fade_end_)) {
                ++o.st.culled;
                continue;
            }
            int lod = gm.max_lod;
            const bool pick_lod = opts.dynamic_lod && gm.max_lod > 0;
            if (box.valid() && (pick_lod || side.min_pixels > 0.0f)) {
                const float coverage = screen_coverage(view.view_proj.m, box);
                if (coverage_pixels(coverage, side.target_size) < side.min_pixels) {
                    ++o.st.culled;
                    continue;
                }
                if (pick_lod) lod = choose_lod(gm.max_lod, lod_detail(in.lod_bias, coverage * side.lod_scale, opts.lod_detail));
            }
            o.lod = lod;
            const ModelMemo& mm = ms.memos[inst_model[ii]];
            const materials::ExprInputs ein = expr_inputs(in);
            for (size_t si = 0; si < gm.submeshes.size(); ++si) {
                const GpuSubmesh& g = gm.submeshes[si];
                if (shadow_only && (!g.effect || g.bucket != PhaseBucket::Shadow)) continue;
                if (!submesh_drawn(in, g, lod)) continue;
                if (mode == DrawMode::Lit) {
                    if (g.lit == LitStatus::NotDrawn) {
                        ++o.st.not_drawn;
                        continue;
                    }
                    if (g.lit == LitStatus::NoEffect) ++o.st.no_effect;
                    if (g.lit == LitStatus::Untranslated) ++o.st.untranslated;
                    if (g.lit == LitStatus::LayoutMismatch) ++o.st.layout_mismatch;
                }
                const bool lit = mm.subs[si].lit;
                uint32_t variants = 0;
                const bool ready = lit && lit_ready(g, mm, mm.subs[si], ein, variants);
                if (mode == DrawMode::Lit && mm.subs[si].no_translation) ++o.st.no_translation;
                if (lit && !ready) ++(mm.subs[si].translating ? o.st.translation_pending : o.st.pending_pipeline);  // never stall
                if (!ready && no_fallback(g)) continue;
                sub_state[sub_off[ii] + si] = kSubGroup | (ready ? kSubLit | variants : 0u);
                ++o.groups;
                if (g.skinned) o.bones += static_cast<uint32_t>(std::max<size_t>(in.model->asset->submeshes[g.submesh].bone_palette.size(), 1));
                o.items += ready ? static_cast<uint32_t>(g.passes.size()) : 1u;
            }
            if (shadow_only && !o.groups) ++o.st.culled;
        }
    });
    // ---- Serial prefix sums (deterministic placement in instance order).
    std::vector<uint32_t>& goff = bc.goff;
    std::vector<uint32_t>& ioff = bc.ioff;
    std::vector<uint32_t>& boff = bc.boff;
    goff.resize(n_inst);
    ioff.resize(n_inst);
    boff.resize(n_inst);
    uint32_t ng = 0, ni = 0, bones = 0;
    for (uint32_t i = 0; i < n_inst; ++i) {
        goff[i] = ng;
        ioff[i] = ni;
        boff[i] = bones;
        ng += info[i].groups;
        ni += info[i].items;
        bones += info[i].bones;
        const BuildCache::InstStats& s = info[i].st;
        st.instances += s.instances;
        st.culled += s.culled;
        st.not_drawn += s.not_drawn;
        st.no_effect += s.no_effect;
        st.untranslated += s.untranslated;
        st.layout_mismatch += s.layout_mismatch;
        st.pending_pipeline += s.pending_pipeline;
        st.translation_pending += s.translation_pending;
        st.no_translation += s.no_translation;
    }
    out.groups.resize(ng);
    out.items.resize(ni);
    // ---- A2 (parallel): groups and items written at their offsets.
    for_range(desc_.js, par, n_inst, 32, [&](uint32_t b, uint32_t e) {
        for (uint32_t ii = b; ii < e; ++ii) {
            const InstInfo& o = info[ii];
            if (o.lod == INT32_MIN || !o.groups) continue;
            const Instance& in = instances[ii];
            const GpuModel& gm = *in.model;
            const assets::ModelAsset& ma = *gm.asset;
            const ModelMemo& mm = ms.memos[inst_model[ii]];
            const materials::ExprInputs ein = expr_inputs(in);
            const std::span<const Mat3x4> bw = in.bone_world.empty() ? std::span<const Mat3x4>(ma.skeleton.bind_world) : in.bone_world;
            uint32_t gi = goff[ii], it = ioff[ii], bb = boff[ii];
            for (size_t si = 0; si < gm.submeshes.size(); ++si) {
                const GpuSubmesh& g = gm.submeshes[si];
                const uint32_t state = sub_state[sub_off[ii] + si];
                if (!(state & kSubGroup)) continue;  // A1: not drawn, NotDrawn, or no fallback while compiling
                const bool lit = (state & kSubLit) != 0;
                const assets::Submesh& sm = ma.submeshes[g.submesh];
                Group& gr = out.groups[gi];
                gr = Group{&in, ii, &g, {}, 0, 0, 0.0f, mm.subs[si].rank, mm.subs[si].mat_rank, mm.subs[si].sub_rank};
                gr.world = g.skinned ? in.transform : static_mesh_world(in, ma, bw, sm.attach_bone, view, lighting_.sun.direction);
                if (g.skinned) {
                    gr.bone_base = bb;
                    gr.bone_count = static_cast<uint32_t>(std::max<size_t>(sm.bone_palette.size(), 1));
                    bb += gr.bone_count;
                }
                const Float3 c{0.5f * (sm.bounds.min.x + sm.bounds.max.x), 0.5f * (sm.bounds.min.y + sm.bounds.max.y),
                               0.5f * (sm.bounds.min.z + sm.bounds.max.z)};
                const Float3 wc = gr.world.transform_point(c);
                const float dx = wc.x - view.eye.x, dy = wc.y - view.eye.y, dz = wc.z - view.eye.z;
                gr.depth_key = dx * dx + dy * dy + dz * dz;
                if (lit) {
                    for (size_t pi = 0; pi < g.passes.size(); ++pi) {
                        const PassMemo& pm = mm.passes[mm.subs[si].first_pass + pi];
                        const int v = pi < 30 ? static_cast<int>((state >> pi) & 1u) : pass_variant(g.passes[pi], ein);
                        out.items[it++] = {gi, static_cast<int>(pi), pm.pipe[v], g.bucket, v == 1, pm.hash[v], pm.tp,
                                           pm.tp ? pm.xt.get() : nullptr};
                    }
                } else {
                    const BlendMode bm = g.unlit_blend;
                    out.items[it++] = {gi, -1, (external_ ? unlit_ : render_pass_ != rp_scene_ ? unlit_ms_ : unlit_int_)[g.skinned ? 1 : 0][static_cast<int>(bm)],
                                       bm == BlendMode::Opaque ? PhaseBucket::Opaque : PhaseBucket::Transparent, false,
                                       static_cast<uint64_t>((g.skinned ? 3 : 0) + static_cast<int>(bm)), nullptr, nullptr};
                }
                ++gi;
            }
        }
    });
    const auto t1 = clock::now();

    // ---- C: legacy docs/re/RENDER.md 1.4 order with integer keys: buckets in enum order; Transparent/Heat back-to-front;
    // the others by effect (D.1 creation-order rank), pass, material. A stable sort over the instance-ordered list keeps
    // ties in instance order, so the result is identical for any thread count.
    // Packed form: one 64-bit key per item (bucket 4 bits | depth-writing 1 | effect rank | pass + 1 | material
    // rank; Transparent / Heat: bucket | inverted depth bits), sorted by a stable LSD radix sort that skips
    // the bytes no key differs in. The ranks are order-preserving, so the order equals the (k1, material hash)
    // comparison sort, which stays as the fallback when the fields do not fit 59 bits.
    const auto& groups = out.groups;
    {
        auto bits_for = [](uint64_t v) {
            uint32_t b = 0;
            while (v) {
                ++b;
                v >>= 1;
            }
            return b;
        };
        // Unlit stand-ins (no standard effect task) after every effect batch of their bucket (D.1 step 4): rank
        // size + 1, past the effect ranks 1..size. Within equal (effect, pass, material), group by deterministic
        // (sub_rank, fading) so identical opaque submeshes collapse into instanced draws.
        const uint64_t unlit_rank = static_cast<uint64_t>(ms.effect_count) + 1u;
        const uint64_t sub_fading_max = (static_cast<uint64_t>(ms.sub_count) << 1) | 1ull;
        const uint32_t be = bits_for(unlit_rank), bp = bits_for(ms.max_passes), bm = bits_for(ms.mat_count),
                       bs = bits_for(sub_fading_max);
        const bool packed = be + bp + bm + bs <= 59u;
        const uint32_t sm_shift = bs, sp = bs + bm, se = bs + bm + bp;  // shifts of material, pass and effect-rank fields
        std::vector<SortKey>& keys = sort_keys_;
        keys.resize(out.items.size());
        for_range(desc_.js, par, static_cast<uint32_t>(keys.size()), 1024, [&](uint32_t b, uint32_t e) {
            for (uint32_t i = b; i < e; ++i) {
                const Item& itm = out.items[i];
                const Group& gr = groups[itm.group];
                const bool back_to_front = itm.bucket == PhaseBucket::Transparent || itm.bucket == PhaseBucket::Heat;
                uint32_t bits = 0;
                if (back_to_front) std::memcpy(&bits, &gr.depth_key, 4);  // non-negative float: bit order == value order
                // Depth-writing translated PS (kPsoWritesDepth) after the others of the bucket: they
                // disable early-Z, so they are not interleaved with ordinary opaque batches.
                const uint64_t rank = itm.pass < 0 ? unlit_rank : gr.rank;
                const uint64_t wd = itm.tp && itm.tp->writes_depth ? 1u : 0u;
                const uint64_t pass1 = static_cast<uint32_t>(itm.pass + 1);
                if (packed) {
                    const uint64_t bucket = static_cast<uint64_t>(itm.bucket) << 60;
                    const uint64_t sf = (static_cast<uint64_t>(gr.sub_rank) << 1) | (itm.fading ? 1ull : 0ull);
                    keys[i] = {back_to_front
                                   ? bucket | (0xFFFFFFFFull - bits)
                                   : bucket | (wd << 59) | (rank << se) | (pass1 << sp) | (static_cast<uint64_t>(gr.mat_rank) << sm_shift) | sf,
                               0, i};
                } else {
                    const uint64_t bucket = static_cast<uint64_t>(itm.bucket) << 56;
                    keys[i] = back_to_front ? SortKey{bucket | (0xFFFFFFFFull - bits), 0, i}
                                            : SortKey{bucket | (wd << 52) | (rank << 32) | pass1, gr.g->material_hash, i};
                }
            }
        });
        if (packed) {
            uint64_t all_or = 0, all_and = ~0ull;
            for (const SortKey& k : keys) {
                all_or |= k.k1;
                all_and &= k.k1;
            }
            const uint64_t varying = all_or ^ all_and;
            sort_tmp_.resize(keys.size());
            for (uint32_t shift = 0; shift < 64; shift += 8) {
                if (((varying >> shift) & 0xFFu) == 0) continue;
                uint32_t count[257] = {};
                for (const SortKey& k : keys) ++count[((k.k1 >> shift) & 0xFFu) + 1];
                for (int d = 0; d < 256; ++d) count[d + 1] += count[d];
                for (const SortKey& k : keys) sort_tmp_[count[(k.k1 >> shift) & 0xFFu]++] = k;
                keys.swap(sort_tmp_);
            }
        } else {
            std::stable_sort(keys.begin(), keys.end(), [](const SortKey& a, const SortKey& b) {
                return a.k1 != b.k1 ? a.k1 < b.k1 : a.k2 < b.k2;
            });
        }
        out.items_tmp.resize(keys.size());
        for (size_t i = 0; i < keys.size(); ++i) out.items_tmp[i] = out.items[keys[i].index];
        out.items.swap(out.items_tmp);
    }
    const auto& items = out.items;
    // Instanced runs (serial, from the sorted list only: identical for any thread count).
    out.run_end.resize(items.size());
    for (size_t i = items.size(); i-- > 0;)
        out.run_end[i] = opts.instancing && i + 1 < items.size() && same_draw(items[i], items[i + 1], groups)
                             ? out.run_end[i + 1]
                             : static_cast<uint32_t>(i + 1);
    const auto t2 = clock::now();

    // ---- D: records straight into the frame ring (lock-free bump allocations). Per item in parallel;
    // materials interned serially in item order afterwards, so MaterialTable indices match any thread count.
    auto slot_of = [](const GpuModel& m, int ti) -> uint32_t {
        if (ti < 0 || static_cast<size_t>(ti) >= m.textures.size()) return materials::kNoTexture;
        const GpuTexture& t = m.textures[static_cast<size_t>(ti)];
        return t.resident ? t.slot : materials::kNoTexture;
    };
    out.fog = lighting_.fog_enabled;
    const size_t n = items.size();
    const rhi::UniformAlloc da = frame.alloc_storage(std::max<size_t>(n, 1) * sizeof(materials::DrawData));
    const rhi::UniformAlloc ba = frame.alloc_storage(std::max<uint32_t>(bones, 1) * sizeof(materials::BoneMatrix));
    if (!da || !ba) {
        log::errorf("render", "frame uniform ring exhausted (%zu draws, %u bones)", n, bones);
        return false;
    }
    auto* draws = static_cast<materials::DrawData*>(da.ptr);
    std::vector<materials::MeshMaterial>& mats = bc.mats;
    std::vector<uint32_t>& ff_slot = bc.ff_slot;
    std::vector<uint64_t>& mat_hash = bc.mat_hash;  // hashed here in parallel, interned serially below
    mats.resize(n);
    ff_slot.assign(n, UINT32_MAX);
    mat_hash.assign(n, 0);
    uint32_t nff = 0;  // FF records get their index in item order up front
    for (size_t i = 0; i < n; ++i)
        if (items[i].pass >= 0 && groups[items[i].group].g->passes[static_cast<size_t>(items[i].pass)].ff) ff_slot[i] = nff++;
    std::vector<materials::FfDrawData>& ff_tmp = bc.ff_tmp;
    ff_tmp.resize(nff);
    std::atomic<bool> xfail{false};
    float pixel_offset[4];
    translated_pixel_offset(view.width, view.height, pixel_offset);
    // Translated passes: their register-image templates (built once per frame inputs) and the per-build shared
    // uniforms / sets, one prep per distinct pass in first-use order.
    const uint32_t nslots = desc_.js ? desc_.js->slot_count() : 1u;
    if (bc.palettes.size() < nslots) bc.palettes.resize(nslots);
    if (bones > 0) {  // every slot can take the largest palette of the build (which worker gets which group varies per frame)
        size_t max_pal = 0;
        for (const Group& gr : groups)
            if (gr.g->skinned)
                max_pal = std::max<size_t>(max_pal, std::max<size_t>(gr.bone_count, gr.inst->model->asset->submeshes[gr.g->submesh].bone_palette.size()));
        for (std::vector<Mat3x4>& pal : bc.palettes) pal.reserve(max_pal);
    }
    bc.xts.clear();
    std::array<bool, kDrawCameras> translated_in{}, built_in{};  // the cameras the draws of each kind use
    for (size_t i = 0; i < n; ++i) {
        (items[i].tp ? translated_in : built_in)[draw_camera(*groups[items[i].group].g)] = true;
        XTemplate* xt = items[i].tp ? items[i].xt : nullptr;
        if (xt && xt->stamp != stamp) {
            xt->stamp = stamp;
            bc.xts.push_back(xt);
        }
    }
    const std::array<ViewMatrices, kDrawCameras> cameras{view, shadow_volume_view(view), silhouette_view(view)};
    std::array<EngineFrame, kDrawCameras> efs{};
    std::vector<uint32_t>& xreg_vs = bc.xreg_vs;
    std::vector<uint32_t>& xreg_ps = bc.xreg_ps;
    rhi::UniformAlloc xvs_block, xps_block;
    VkDescriptorSet xconstants = VK_NULL_HANDLE;
    if (!bc.xts.empty()) {
        xconstants = ring_constants(*ctx_, frame.descriptors(0), std_layouts_, da.buffer);
        if (!xconstants) return false;
        st.translated_constant_sets = 1;
        out.xset0.assign(n, VK_NULL_HANDLE);
        out.xset1.assign(n, VK_NULL_HANDLE);
        out.xpush.assign(n, shaderxlat::TranslatedPush{});
        for (size_t c = 0; c < kDrawCameras; ++c)
            if (translated_in[c]) engine_frame(cameras[c], scene_lights(), efs[c]);  // SH once per build (cached per light set)
        for_range(desc_.js, par, static_cast<uint32_t>(bc.xts.size()), 4, [&](uint32_t b, uint32_t e) {
            const uint32_t thread = par && desc_.js ? desc_.js->current_slot() : 0u;
            auto lease = frame.claim_writer(thread);
            for (uint32_t k = b; k < e; ++k)
                if (!xt_prepare(*bc.xts[k], frame, thread, efs[draw_camera(*bc.xts[k]->g)], pixel_offset, out.fog)) xfail = true;
        });
        // Q3: per-draw register images - one block per stage, images in item order (each instanced run's consecutive:
        // instance k of a run reads k images past the head's).
        xreg_vs.assign(n, 0);
        xreg_ps.assign(n, 0);
        uint32_t vs_registers = 0, ps_registers = 0;
        for (const XTemplate* xt : bc.xts) {
            st.translated_constant_bytes += xt->shared_bytes;
            st.translated_constant_sets += xt->set0 ? 1u : 0u;
        }
        for (size_t i = 0; i < n && !xfail; ++i) {
            const Item& it = items[i];
            if (!it.tp || !it.xt || !it.xt->ok) continue;
            if (!it.xt->vs_static) {
                xreg_vs[i] = vs_registers;
                vs_registers += it.tp->vs.iface.constant_registers();
            }
            if (!it.xt->ps_static) {
                xreg_ps[i] = ps_registers;
                ps_registers += it.tp->ps.iface.constant_registers();
            }
            const uint32_t int_bool_images = it.xt->ib_draw ? (it.tp->vs_int_bool ? 1u : 0u) + (it.tp->ps_int_bool ? 1u : 0u) : 0u;
            st.translated_constant_bytes += int_bool_images * sizeof(materials::IntBoolConstants);
            st.translated_constant_sets += int_bool_images ? 1u : 0u;
        }
        if (vs_registers) xvs_block = frame.alloc_storage(vs_registers * sizeof(materials::float4));
        if (ps_registers) xps_block = frame.alloc_storage(ps_registers * sizeof(materials::float4));
        if ((vs_registers && !xvs_block) || (ps_registers && !xps_block)) xfail = true;
        st.translated_constant_bytes += xvs_block.size + xps_block.size;
    }
    for_range(desc_.js, par, static_cast<uint32_t>(n), 256, [&](uint32_t b, uint32_t e) {
        const uint32_t thread = par && desc_.js ? desc_.js->current_slot() : 0u;
        auto lease = frame.claim_writer(thread);
        for (uint32_t i = b; i < e; ++i) {
            const Item& it = items[i];
            const Group& gr = groups[it.group];
            const GpuSubmesh& g = *gr.g;
            const GpuModel& gm = *gr.inst->model;
            materials::DrawData d{};
            store_rows(gr.world, d.world);
            d.light_scale = gr.inst->light_scale;
            d.material_index = 0;  // patched after interning (FF: final now)
            d.bone_base = gr.bone_base;
            d.flags = 0;
            d.pad = 0;
            if (it.pass < 0) {
                materials::MeshMaterial m{};
                m.diffuse = {1, 1, 1, 1};
                m.tex.x = materials::pack_texture(slot_of(gm, g.base_texture), materials::kSamplerWrapLinear);
                mats[i] = m;
            } else {
                const GpuPass& p = g.passes[static_cast<size_t>(it.pass)];
                uint32_t packed[4];
                for (int s = 0; s < 4; ++s) {
                    const uint32_t ts = (p.cloud_slots & (1u << s)) ? cloud_slot_ : slot_of(gm, p.tex[s]);
                    packed[s] = materials::pack_texture(ts, p.sampler[s]);
                }
                if (p.ff) {
                    materials::FfDrawData f = p.ff_data;
                    // Per-draw FF state (const, allocation-free, thread-safe), then the instance's hook.
                    if (p.ff_tpl || gr.inst->ff_hook) {
                        const materials::ExprInputs ein = expr_inputs(*gr.inst);
                        if (p.ff_tpl) p.ff_tpl->update(ein, f);
                        if (gr.inst->ff_hook && *gr.inst->ff_hook) (*gr.inst->ff_hook)(g, static_cast<size_t>(it.pass), ein, f);
                    }
                    // #733 the FIXEDFUNCTION technique's TEXTUREFACTOR is the effect's Color (expr0.xyzw = Color.xyzw).
                    if (g.silhouette) f.texture_factor = gr.inst->silhouette_color;
                    f.tex.x = packed[0];
                    f.tex.y = packed[1];
                    f.tex.z = packed[2];
                    ff_tmp[ff_slot[i]] = f;
                    d.material_index = ff_slot[i];
                } else {
                    materials::MeshMaterial m = g.material;
                    if (gr.inst->team_color_override) apply_team_color(m, g.effect_name, gr.inst->team_color);
                    for (const MaterialParamOverride& po : gr.inst->param_overrides)  // #733 (instance_param_override order)
                        if ((po.mesh < 0 || static_cast<uint32_t>(po.mesh) == g.mesh) &&
                            (po.effect.empty() || ascii_iequals(po.effect, g.effect_name)))
                            materials::set_mesh_material_param(m, po.param, po.value);
                    if (g.silhouette) materials::set_mesh_material_param(m, "Color", gr.inst->silhouette_color);  // #733
                    m.tex = {packed[0], packed[1], packed[2], packed[3]};
                    mats[i] = m;
                }
            }
            if (ff_slot[i] == UINT32_MAX) mat_hash[i] = alamo::fnv1a64(&mats[i], sizeof(materials::MeshMaterial));
            std::memcpy(&draws[i], &d, sizeof d);
            if (it.tp) {
                // Track B per draw: only the per-draw registers are written (the pass's template carries the
                // material / frame part); images without per-draw parameters, the combined samplers and the base
                // push block were prepared once for the pass above.
                XTemplate* xt = it.xt;
                if (xfail || !xt || !xt->ok || !xt->cur) {
                    xfail = true;
                    continue;
                }
                const GpuPass& p = g.passes[static_cast<size_t>(it.pass)];
                const materials::TranslatedProgram& tp = *it.tp;
                const bool vs_draw = !xt->vs_static, ps_draw = !xt->ps_static;
                const bool vib_draw = tp.vs_int_bool && xt->ib_draw, pib_draw = tp.ps_int_bool && xt->ib_draw;
                materials::IntBoolConstants *vib = nullptr, *pib = nullptr;
                VkDescriptorSet s0 = xt->set0 ? xt->set0 : xconstants;
                if (vib_draw || pib_draw) {  // per-draw int / bool constants stay uniform buffers: a set per draw
                    rhi::BufferRange vir, pir;
                    auto alloc = [&](rhi::BufferRange& r) {
                        const rhi::UniformAlloc a = frame.alloc_uniform(sizeof(materials::IntBoolConstants));
                        r = {a.buffer, a.offset, a.size};
                        return static_cast<materials::IntBoolConstants*>(a.ptr);
                    };
                    if (vib_draw) vib = alloc(vir);
                    if (pib_draw) pib = alloc(pir);
                    s0 = ring_constants(*ctx_, frame.descriptors(thread), std_layouts_, da.buffer, vir, pir);
                    if (!s0 || (vib_draw && !vib) || (pib_draw && !pib)) {
                        xfail = true;
                        continue;
                    }
                }
                shaderxlat::TranslatedPush push = xt->push;
                push.vs_constants = vs_draw ? ring_register(xvs_block) + xreg_vs[i] : xt->vs_base;
                push.ps_constants = ps_draw ? ring_register(xps_block) + xreg_ps[i] : xt->ps_base;
                push.flags |= (vs_draw ? shaderxlat::kPushInstancedVs : 0u) | (ps_draw ? shaderxlat::kPushInstancedPs : 0u);
                if (vs_draw || ps_draw || vib_draw || pib_draw) {
                    EngineParams ep;
                    const DrawCamera cam = draw_camera(g);
                    translated_draw_params(*gr.inst, g, cameras[cam], efs[cam], bc.palettes[thread], ep, xt->draw_mask);
                    const DrawLookupCtx ctx{&ep, g.params.get(), gr.inst, g.effect->effect.get(), xt->src.data(), &g};
                    // Straight into the frame ring (write-only: template copy + patched registers).
                    auto image = [](const rhi::UniformAlloc& block, uint32_t first, const shaderxlat::ShaderInterface& iface) {
                        return std::span(static_cast<materials::float4*>(block.ptr) + first, iface.constant_registers());
                    };
                    xt_images(*xt, *xt->cur, *g.effect->effect, *p.pass, draw_lookup(&ctx),
                              vs_draw ? image(xvs_block, xreg_vs[i], tp.vs.iface) : std::span<materials::float4>{},
                              ps_draw ? image(xps_block, xreg_ps[i], tp.ps.iface) : std::span<materials::float4>{}, vib, pib);
                }
                out.xset0[i] = s0;
                out.xset1[i] = xt->set1;
                out.xpush[i] = push;
            }
        }
    });
    if (xfail) {
        log::errorf("render", "frame ring / descriptor pools exhausted for translated draws");
        return false;
    }
    // Never read back from the mapped ring (write-combined / ReBAR memory): indices stay in a CPU array.
    // Interning stays serial in item order (indices identical for any thread count), but only distinct
    // materials reach the table: an item equal to the previous one (the sort groups by material) reuses
    // its index, the rest go through an open-addressing hash -> record table (hashes from the parallel loop
    // above, collisions resolved by content), so the indices equal MaterialTable::intern() per item.
    std::vector<materials::MeshMaterial>& records = bc.records;
    std::vector<uint32_t>& mat_index = bc.mat_index;
    records.clear();
    mat_index.resize(n);
    {
        size_t cap = 64;
        while (cap < 2 * n) cap *= 2;
        if (bc.intern.size() < cap) {
            bc.intern.assign(cap, BuildCache::InternSlot{});
            bc.intern_stamp = 0;
        }
        if (++bc.intern_stamp == 0) {
            std::fill(bc.intern.begin(), bc.intern.end(), BuildCache::InternSlot{});
            bc.intern_stamp = 1;
        }
    }
    const uint32_t istamp = bc.intern_stamp;
    const size_t imask = bc.intern.size() - 1;
    size_t prev = SIZE_MAX;
    for (size_t i = 0; i < n; ++i) {
        if (ff_slot[i] != UINT32_MAX) {
            mat_index[i] = ff_slot[i];
            continue;
        }
        uint32_t mi = 0;
        if (prev != SIZE_MAX && mat_hash[i] == mat_hash[prev] &&
            std::memcmp(&mats[i], &mats[prev], sizeof(materials::MeshMaterial)) == 0) {
            mi = mat_index[prev];
        } else {
            size_t j = static_cast<size_t>(mat_hash[i]) & imask;
            bool found = false;
            while (bc.intern[j].stamp == istamp) {
                if (std::memcmp(&records[bc.intern[j].index], &mats[i], sizeof(materials::MeshMaterial)) == 0) {
                    mi = bc.intern[j].index;
                    found = true;
                    break;
                }
                j = (j + 1) & imask;
            }
            if (!found) {
                mi = static_cast<uint32_t>(records.size());
                records.push_back(mats[i]);
                bc.intern[j] = {istamp, mi};
            }
        }
        mat_index[i] = mi;
        prev = i;
    }
    for_range(desc_.js, par, static_cast<uint32_t>(n), 1024, [&](uint32_t b, uint32_t e) {
        for (uint32_t i = b; i < e; ++i)
            if (ff_slot[i] == UINT32_MAX)
                std::memcpy(reinterpret_cast<uint8_t*>(&draws[i]) + offsetof(materials::DrawData, material_index), &mat_index[i], 4);
    });
    st.materials = static_cast<uint32_t>(records.size());

    auto* bone_data = static_cast<materials::BoneMatrix*>(ba.ptr);
    for_range(desc_.js, par, static_cast<uint32_t>(groups.size()), 64, [&](uint32_t b, uint32_t e) {
        const uint32_t thread = par && desc_.js ? desc_.js->current_slot() : 0u;
        auto lease = frame.claim_writer(thread);
        std::vector<Mat3x4>& palette = bc.palettes[thread];
        for (uint32_t gi = b; gi < e; ++gi) {
            const Group& gr = groups[gi];
            if (!gr.g->skinned) continue;
            const assets::ModelAsset& ma = *gr.inst->model->asset;
            const assets::Submesh& sm = ma.submeshes[gr.g->submesh];
            const std::span<const Mat3x4> bw =
                gr.inst->bone_world.empty() ? std::span<const Mat3x4>(ma.skeleton.bind_world) : gr.inst->bone_world;
            palette.assign(gr.bone_count, Mat3x4{});
            if (bw.size() == ma.skeleton.size() && !sm.bone_palette.empty())
                assets::compute_skin_palette(ma.skeleton, bw, sm.bone_palette, palette);
            for (uint32_t k = 0; k < gr.bone_count; ++k) {
                materials::BoneMatrix bm;
                store_rows(gr.world * palette[k], bm.rows);
                std::memcpy(&bone_data[gr.bone_base + k], &bm, sizeof bm);
            }
        }
    });

    if (main_list) {  // only the main pass (sky / reflection / refraction builds keep it)
        last_list_.resize(n);
        for (size_t i = 0; i < n; ++i) {
            const Group& gr = groups[items[i].group];
            last_list_[i] = {gr.inst_index, gr.g->submesh, items[i].pass, items[i].key_hash, mat_index[i]};
        }
    }

    auto storage = [&](const void* src, size_t bytes, rhi::BufferRange& r) {
        const rhi::UniformAlloc a = frame.alloc_storage(std::max<size_t>(bytes, 16));
        if (!a) return false;
        if (bytes) std::memcpy(a.ptr, src, bytes);
        r = {a.buffer, a.offset, std::max<VkDeviceSize>(bytes, 16)};
        return true;
    };
    rhi::BufferRange mats_r, ff_r;
    const materials::MeshMaterial empty_mat{};
    const materials::FfDrawData empty_ff{};
    if (!storage(records.empty() ? static_cast<const void*>(&empty_mat) : records.data(),
                 std::max<size_t>(records.size(), 1) * sizeof(materials::MeshMaterial), mats_r) ||
        !storage(ff_tmp.empty() ? static_cast<const void*>(&empty_ff) : ff_tmp.data(),
                 std::max<size_t>(ff_tmp.size(), 1) * sizeof(materials::FfDrawData), ff_r)) {
        log::errorf("render", "frame uniform ring exhausted (%zu draws, %u bones)", n, bones);
        return false;
    }
    const rhi::BufferRange draws_r{da.buffer, da.offset, std::max<size_t>(n, 1) * sizeof(materials::DrawData)};
    const rhi::BufferRange bones_r{ba.buffer, ba.offset, std::max<uint32_t>(bones, 1) * sizeof(materials::BoneMatrix)};
    const rhi::BufferRange sto[rhi::kHotStorageBuffers] = {draws_r, mats_r, bones_r, ff_r};
    built_in[kSceneCamera] = true;  // the TAA pass reads the scene's too
    for (size_t c = 0; c < kDrawCameras; ++c) {
        if (!built_in[c]) continue;
        if (c != kSceneCamera) frame_constants(cameras[c], kFcbScene, fcb);
        rhi::BufferRange frame_cb;
        if (!upload_frame_cb(frame, fcb, frame_cb)) return false;
        out.set0[c] = frame.descriptors(0).allocate(hot_.buffers());
        if (!out.set0[c]) return false;
        rhi::write_hot_buffers(*ctx_, out.set0[c], frame_cb, sto);
    }
    const auto t3 = clock::now();
    out.cull_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    out.sort_ms = std::chrono::duration<double, std::milli>(t2 - t1).count();
    out.fill_ms = std::chrono::duration<double, std::milli>(t3 - t2).count();
    return true;
}

void RendererCore::note_effects(const Built& b, size_t begin, size_t end) const {
    if (!crumbs_) return;
    const materials::MaterialEffect* last = nullptr;
    for (size_t i = begin; i < end; ++i) {
        const materials::MaterialEffect* effect = b.groups[b.items[i].group].g->effect.get();
        if (effect && effect != last) crumbs_->note_effect(effect->name);
        last = effect;
    }
}

void RendererCore::record_range(VkCommandBuffer cmd, const Built& b, size_t begin, size_t end, uint32_t width, uint32_t height,
                                bool set_viewport) const {
    note_effects(b, begin, end);
    record_items(cmd, b, begin, end, width, height, set_viewport);
}

void RendererCore::record_items(VkCommandBuffer cmd, const Built& b, size_t begin, size_t end, uint32_t width, uint32_t height,
                                bool set_viewport) const {
    const rhi::DeviceFns& fn = ctx_->vkd();
    if (set_viewport) {
        // State does not inherit into secondaries: same Y-flipped viewport as begin_pass.
        VkViewport vp{};
        vp.y = static_cast<float>(height);
        vp.width = static_cast<float>(width);
        vp.height = -static_cast<float>(height);
        vp.maxDepth = 1.0f;
        fn.vkCmdSetViewport(cmd, 0, 1, &vp);
        const VkRect2D sc{{0, 0}, {width, height}};
        fn.vkCmdSetScissor(cmd, 0, 1, &sc);
    }
    const VkFormat depth_vk = external_ || ds_format_ == VK_FORMAT_UNDEFINED ? desc_.depth_format : ds_format_;
    const rhi::Format depth_fmt = rhi::from_vk(depth_vk);
    VkPipeline bound = VK_NULL_HANDLE;
    bool dyn_set = false;
    materials::DynamicState dyn_bound{};
    const auto dynamic_of = [](const Built::Item& it, const GpuSubmesh& g) {
        materials::DynamicState d = it.pass < 0 ? materials::DynamicState{} : g.passes[static_cast<size_t>(it.pass)].pass->dynamic;
        // [port] A large face seen nearly edge-on: where its pixels fall differs a little between the passes
        // (docs/DECISIONS.md "Shadow volumes and silhouettes keep clear of their own surface").
        if (draw_camera(g) == kShadowCamera) d.slope_scaled_depth_bias += 0.25f;
        return d;
    };
    const auto dyn_differs = [](const materials::DynamicState& a, const materials::DynamicState& b_st) noexcept {
        return a.stencil_ref != b_st.stencil_ref || a.stencil_read_mask != b_st.stencil_read_mask ||
               a.stencil_write_mask != b_st.stencil_write_mask || a.blend_factor != b_st.blend_factor ||
               a.depth_bias != b_st.depth_bias || a.slope_scaled_depth_bias != b_st.slope_scaled_depth_bias;
    };
    VkDescriptorSet hot_bound = VK_NULL_HANDLE;  // set 0 of the hot interface currently bound (none after a translated draw)
    VkPipelineLayout bound_xlayout = VK_NULL_HANDLE;
    VkDescriptorSet bound_xset0 = VK_NULL_HANDLE, bound_xset1 = VK_NULL_HANDLE;
    VkBuffer bound_vb = VK_NULL_HANDLE, bound_ib = VK_NULL_HANDLE;
    VkIndexType bound_ib_type = VK_INDEX_TYPE_UINT16;
    bool bound_vb_zero = false;
    for (size_t i = begin; i < end;) {
        const Built::Item& it = b.items[i];
        const GpuSubmesh& g = *b.groups[it.group].g;
        if (it.pipeline != bound) {
            fn.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, it.pipeline);
            bound = it.pipeline;
        }
        if (it.tp) {
            // Track B: StandardLayouts interface, 64-byte push block per draw, mesh + zero buffer.
            const VkPipelineLayout tl = translated_layout(*it.tp);
            if (tl != bound_xlayout || hot_bound != VK_NULL_HANDLE) {
                const VkDescriptorSet xs[2] = {b.xset0[i], b.xset1[i]};
                fn.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, tl, 0, 2, xs, 0, nullptr);
                hot_bound = VK_NULL_HANDLE;
                bound_xlayout = tl;
                bound_xset0 = b.xset0[i];
                bound_xset1 = b.xset1[i];
            } else if (b.xset0[i] != bound_xset0 && b.xset1[i] != bound_xset1) {
                const VkDescriptorSet xs[2] = {b.xset0[i], b.xset1[i]};
                fn.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, tl, 0, 2, xs, 0, nullptr);
                bound_xset0 = b.xset0[i];
                bound_xset1 = b.xset1[i];
            } else if (b.xset0[i] != bound_xset0) {
                fn.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, tl, 0, 1, &b.xset0[i], 0, nullptr);
                bound_xset0 = b.xset0[i];
            } else if (b.xset1[i] != bound_xset1) {
                fn.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, tl, 1, 1, &b.xset1[i], 0, nullptr);
                bound_xset1 = b.xset1[i];
            }
            const materials::DynamicState dyn = dynamic_of(it, g);
            if (!dyn_set || dyn_differs(dyn, dyn_bound)) {
                cmd_set_dynamic_state(*ctx_, cmd, dyn, depth_fmt);
                dyn_bound = dyn;
                dyn_set = true;
            }
            if (g.vertices.handle != bound_vb || !bound_vb_zero) {
                const VkBuffer vbs[2] = {g.vertices.handle, zero_vb_.handle};
                const VkDeviceSize offs[2] = {0, 0};
                fn.vkCmdBindVertexBuffers(cmd, 0, 2, vbs, offs);
                bound_vb = g.vertices.handle;
                bound_vb_zero = true;
            }
            if (g.indices.handle != bound_ib || g.index_type != bound_ib_type) {
                fn.vkCmdBindIndexBuffer(cmd, g.indices.handle, 0, g.index_type);
                bound_ib = g.indices.handle;
                bound_ib_type = g.index_type;
            }
            shaderxlat::TranslatedPush push = b.xpush[i];
            push.flags |= shaderxlat::push_dither(b.dither_bits);
            fn.vkCmdPushConstants(cmd, tl, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push);
            // Q3: an instanced run of the instanced form (its head's push block names the run's first register images).
            const size_t run = std::min<size_t>(i < b.run_end.size() ? b.run_end[i] : i + 1, end);
            const uint32_t count = static_cast<uint32_t>(std::max<size_t>(run, i + 1) - i);
            fn.vkCmdDrawIndexed(cmd, g.index_count, count, 0, 0, 0);
            i += count;
            continue;
        }
        const VkDescriptorSet want = b.set0[draw_camera(g)];
        if (want != hot_bound) {
            const VkDescriptorSet sets[2] = {want, bindless_};
            fn.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 2, sets, 0, nullptr);
            hot_bound = want;
            bound_xlayout = VK_NULL_HANDLE;
            bound_xset0 = VK_NULL_HANDLE;
            bound_xset1 = VK_NULL_HANDLE;
        }
        const materials::DynamicState dyn = dynamic_of(it, g);
        if (!dyn_set || dyn_differs(dyn, dyn_bound)) {
            cmd_set_dynamic_state(*ctx_, cmd, dyn, depth_fmt);
            dyn_bound = dyn;
            dyn_set = true;
        }
        if (g.vertices.handle != bound_vb) {
            const VkDeviceSize zero = 0;
            fn.vkCmdBindVertexBuffers(cmd, 0, 1, &g.vertices.handle, &zero);
            bound_vb = g.vertices.handle;
        }
        if (g.indices.handle != bound_ib || g.index_type != bound_ib_type) {
            fn.vkCmdBindIndexBuffer(cmd, g.indices.handle, 0, g.index_type);
            bound_ib = g.indices.handle;
            bound_ib_type = g.index_type;
        }
        materials::PushConstants pc;
        bool fog_off = g.unlit_fog_off;
        if (it.pass >= 0) {
            const GpuPass& gp = g.passes[static_cast<size_t>(it.pass)];
            pc = gp.pass->push;
            fog_off = gp.fog_off;
            if (it.fading) pc.flags |= materials::kPushFading;
        } else {  // unlit stand-in: the material's alpha test
            pc.alpha_func = g.unlit_alpha_func;
            pc.alpha_ref = g.unlit_alpha_ref;
        }
        // Scene fog (D3DRS_FOGENABLE per scene) unless the pass sets FogEnable = FALSE (legacy docs/re/RENDER.md 2.4).
        pc.flags &= ~materials::kPushFog;
        if (b.fog && !fog_off) pc.flags |= materials::kPushFog;
        pc.flags |= shaderxlat::push_dither(b.dither_bits);
        // Instanced run: items i .. run_end - 1 (clamped to the range) in one call; instance k reads
        // DrawData[draw_index + k] (common.hlsli), so each keeps its own transform / material / bones / fade.
        const size_t run = std::min<size_t>(i < b.run_end.size() ? b.run_end[i] : i + 1, end);
        const uint32_t count = static_cast<uint32_t>(std::max<size_t>(run, i + 1) - i);
        pc.draw_index = static_cast<uint32_t>(i);
        fn.vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
        fn.vkCmdDrawIndexed(cmd, g.index_count, count, 0, 0, 0);
        i += count;
    }
}

namespace detail {
void count_items(const RendererCore::Built& bl, size_t b, size_t e, DrawStats& st) {
    for (size_t i = b; i < e; ++i) {
        const RendererCore::Built::Item& it = bl.items[i];
        const GpuSubmesh& g = *bl.groups[it.group].g;
        ++st.draws;
        st.triangles += g.index_count / 3;
        if (it.pass < 0) ++st.unlit_draws;
        else if (it.tp) ++st.translated_draws;
        else if (g.passes[static_cast<size_t>(it.pass)].ff) ++st.ff_draws;
        else ++st.lit_draws;
        if (g.skinned) ++st.skinned_draws;
        if (it.bucket == PhaseBucket::Transparent || it.bucket == PhaseBucket::Heat) ++st.transparent_draws;
        if (it.bucket == PhaseBucket::Shadow) ++st.shadow_volumes;
        if (it.bucket == PhaseBucket::Heat) ++st.heat_draws;
    }
    for (size_t i = b; i < e;) {  // calls as record_range issues them for [b, e)
        const size_t run = std::max<size_t>(std::min<size_t>(i < bl.run_end.size() ? bl.run_end[i] : i + 1, e), i + 1);
        ++st.draw_calls;
        if (run - i > 1) ++st.instanced_calls;
        if (run - i > 1 && bl.items[i].tp) ++st.translated_instanced_calls;
        i = run;
    }
}
// First item index whose bucket is >= b (items are sorted by bucket).
size_t bucket_begin(const std::vector<RendererCore::Built::Item>& items, PhaseBucket b) {
    size_t i = 0;
    while (i < items.size() && items[i].bucket < b) ++i;
    return i;
}
}  // namespace detail

bool RendererCore::draw(rhi::Frame& frame, VkCommandBuffer cmd, const ViewMatrices& view, std::span<const Instance> instances,
                    DrawMode mode, DrawStats* stats) {
    return draw(frame, cmd, view, instances, mode, RecordOptions{}, stats);
}

bool RendererCore::draw(rhi::Frame& frame, VkCommandBuffer cmd, const ViewMatrices& view, std::span<const Instance> instances,
                    DrawMode mode, const RecordOptions& opts, DrawStats* stats) {
    // Inline single pass into the caller's attachments: no stencil, no heat target, so the Shadow and
    // Heat buckets are skipped (render() draws them).
    if (ring_) collect_released();
    latch_anisotropy(frame);
    // Same world constants as render(): never views / slots of a world that was shut down.
    if (world_ && mode == DrawMode::Lit) world_frame_constants();
    else reset_world_constants();
    DrawStats st;
    Built& b = built(kBuiltDraw);
    external_ = true;
    render_pass_ = render_pass_id(desc_.color_format, desc_.depth_format);
    const bool ok = build(frame, view, instances, mode, opts, b, st);
    external_ = false;
    render_pass_ = rp_main_;
    if (!ok) return false;
    const size_t s0 = bucket_begin(b.items, PhaseBucket::Shadow), s1 = bucket_begin(b.items, PhaseBucket::Water);
    const size_t h0 = bucket_begin(b.items, PhaseBucket::Heat);
    record_range(cmd, b, 0, s0, view.width, view.height, true);
    record_range(cmd, b, s1, h0, view.width, view.height, false);
    count_items(b, 0, s0, st);
    count_items(b, s1, h0, st);
    st.not_drawn += static_cast<uint32_t>((s1 - s0) + (b.items.size() - h0));
    if (stats) *stats = st;
    return true;
}

}  // namespace alamo::render
