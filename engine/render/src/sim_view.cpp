#include "alamo/render/sim_view.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <limits>
#include <tuple>
#include <string_view>
#include <utility>

#include "alamo/core/ascii.hpp"
#include "alamo/render/lod.hpp"

namespace alamo::render {

namespace {

// R3 muzzle bone test: the named bone, else the bone index, else (own weapon) every bone named Muzzle*.
bool muzzle_bone(const assets::Skeleton& sk, const SnapshotMuzzle& m, int32_t bone) {
    if (bone <= 0 || static_cast<size_t>(bone) >= sk.names.size()) return false;
    if (!m.bone.empty()) return sk.find(m.bone) == bone;
    if (m.bone_index >= 0) return m.bone_index == bone;
    const std::string& n = sk.names[static_cast<size_t>(bone)];
    return ascii_istarts_with(n, "MUZZLE");
}

}  // namespace

// --------------------------------------------------------------------------------- streamed models
uint32_t StreamedSimModels::handle(const std::string& name) {
    auto [it, inserted] = by_name_.try_emplace(ascii_upper(name), 0u);
    if (inserted) {
        it->second = streamer_->request(name);
        handles_.push_back(it->second);
    }
    return it->second;
}

const GpuModel* StreamedSimModels::type_model(objects::TypeIndex type) {
    if (!table_->valid(type) || (*table_)[type].model.empty()) return nullptr;
    const std::string& name = (*table_)[type].model;
    if (type_cached_.size() <= type) {
        type_cached_.resize(table_->size(), 0u);
        type_handle_.resize(table_->size());
    }
    auto& [cached_name, h] = type_handle_[type];
    if (!type_cached_[type] || cached_name != name) {
        cached_name = name;
        h = handle(name);
        type_cached_[type] = 1u;
    }
    return streamer_->state(h) == ModelStreamer::State::Ready ? streamer_->model(h) : nullptr;
}

const GpuModel* StreamedSimModels::named_model(const std::string& name) {
    if (name.empty()) return nullptr;
    const uint32_t h = handle(name);
    return streamer_->state(h) == ModelStreamer::State::Ready ? streamer_->model(h) : nullptr;
}

void StreamedSimModels::request(const InterpolatedFrame& frame) {
    for (const SnapshotObject& o : frame.objects) (void)type_model(o.type);
    for (const SnapshotProjectile& p : frame.projectiles) (void)type_model(p.type);
}

uint32_t StreamedSimModels::ready() const {
    uint32_t n = 0;
    for (uint32_t h : handles_) n += streamer_->state(h) == ModelStreamer::State::Ready ? 1u : 0u;
    return n;
}

uint32_t StreamedSimModels::failed() const {
    uint32_t n = 0;
    for (uint32_t h : handles_) n += streamer_->state(h) == ModelStreamer::State::Failed ? 1u : 0u;
    return n;
}

// --------------------------------------------------------------------------------------- instances
const TypeRenderInfo& SimInstanceBuilder::render_info(objects::TypeIndex type) {
    auto [it, inserted] = type_info_.try_emplace(type);
    if (inserted) {
        if (resolver_ && table_->valid(type)) it->second = resolver_->render_info((*table_)[type].name_crc);
        if (table_->valid(type)) it->second.lod_bias = (*table_)[type].lod_bias;
    }
    return it->second;
}

std::map<objects::ObjectId, SimInstanceBuilder::ObjState>::const_iterator SimInstanceBuilder::find_state(objects::ObjectId id) const {
    if (cursor_.ok) {
        if (cursor_.it->first == id) return cursor_.it;
        if (const auto nx = std::next(cursor_.it); nx != states_.end() && nx->first == id) {
            cursor_.it = nx;
            return nx;
        }
    }
    const auto it = states_.find(id);
    if (it != states_.end()) {
        cursor_.it = it;
        cursor_.ok = true;
    }
    return it;
}

const HardpointVisibility* SimInstanceBuilder::hardpoint_state(objects::ObjectId id) const {
    const auto it = find_state(id);
    return it == states_.end() ? nullptr : &it->second.vis;
}

std::span<const uint8_t> SimInstanceBuilder::mesh_mask(objects::ObjectId id) const {
    const auto it = find_state(id);
    if (it == states_.end()) return {};
    return it->second.use_combined ? std::span<const uint8_t>(it->second.combined) : it->second.vis.mask();
}

std::span<const float> SimInstanceBuilder::proxy_color(objects::ObjectId id) const {
    const auto it = find_state(id);
    return it == states_.end() ? std::span<const float>() : std::span<const float>(it->second.glow_color);
}

float SimInstanceBuilder::proxy_color_seconds(objects::ObjectId id) const {
    const auto it = find_state(id);
    return it == states_.end() ? 0.0f : it->second.glow_seconds;
}

float SimInstanceBuilder::fog_alpha(objects::ObjectId id) const {
    const auto it = find_state(id);
    return it == states_.end() ? 1.0f : it->second.fog_alpha;
}

float SimInstanceBuilder::nebula_factor(objects::ObjectId id) const {
    const auto it = find_state(id);
    return it == states_.end() ? 0.0f : std::clamp(it->second.nebula.value, 0.0f, 1.0f);
}

float SimInstanceBuilder::stealth_value(objects::ObjectId id) const {
    const auto it = find_state(id);
    return it == states_.end() ? 0.0f : it->second.stealth.value();
}

bool SimInstanceBuilder::stealth_shadow_dropped(objects::ObjectId id) const {
    const auto it = find_state(id);
    return it != states_.end() && it->second.stealth.shadow_dropped();
}

int SimInstanceBuilder::applied_alt(objects::ObjectId id, int fallback) const {
    const auto it = find_state(id);
    return it == states_.end() ? fallback : it->second.alt;
}

void SimInstanceBuilder::build(const InterpolatedFrame& frame, SimModelSource& models, std::vector<Instance>& main,
                               std::vector<Instance>& background, SimInstanceStats* stats) {
    SimInstanceStats st;
    ++generation_;
    cursor_.ok = false;  // states_ changes below
    main.clear();
    background.clear();
    const auto& current = frame.current();
    const auto& events = frame.events();
    const FogFrameInput* fog = ghosts_enabled_ && current.fog && current.fog->usable() ? current.fog.get() : nullptr;
    if (!fog) ghosts_.clear();
    size_t mz = 0;  // cursor into events.muzzles (ascending id, like the objects)
    // states_ walked beside the objects (both ascending id): `st_at` is lower_bound of the next id; an id below the last
    // one (not expected) takes the plain lookup.
    auto st_at = states_.begin();
    objects::ObjectId last_id = std::numeric_limits<objects::ObjectId>::min();  // ids are >= 1
    bool walk = true;
    // 0x44f00 [H]: nothing brightens unless the object under the cursor is SELECTABLE itself.
    const auto selectable = [&](const SnapshotObject& o) { return table_->valid(o.type) && (*table_)[o.type].selectable; };
    const SnapshotObject* pointed = nullptr;
    if (hover_ != objects::kNoObjectId)
        for (const SnapshotObject& o : frame.objects)
            if (o.id == hover_ && selectable(o)) pointed = &o;
    const auto hovered = [&](const SnapshotObject& o) {
        return pointed && selectable(o) && (o.id == hover_ || (o.squad != objects::kNoObjectId && o.squad == pointed->squad));
    };
    for (const SnapshotObject& o : frame.objects) {
        ++st.objects;
        if (o.id <= last_id) walk = false;  // a repeat or a step back: the plain lookup from here
        last_id = o.id;
        std::map<objects::ObjectId, ObjState>::iterator sit;
        bool fresh = false;
        if (walk) {
            while (st_at != states_.end() && st_at->first < o.id) ++st_at;
            fresh = st_at == states_.end() || st_at->first != o.id;
            sit = fresh ? states_.try_emplace(st_at, o.id) : st_at;
            st_at = std::next(sit);
        } else {
            std::tie(sit, fresh) = states_.try_emplace(o.id);
        }
        ObjState& s = sit->second;
        s.seen = generation_;
        if (fresh) s.vis.reset(o.hardpoint_count);
        // R5: this tick's destruction events first, in event order (B.10 order of overlapping subtrees).
        for (const SnapshotHardpointEvent& e : events.hardpoint_events)
            if (e.id == o.id && e.index < o.hardpoint_count && !s.vis.destroyed(e.index)) {
                s.vis.set_destroyed(e.index, true);
                ++st.hardpoint_events;
            }
        // Destroyed hardpoints are sticky (B.10: never repaired); applied before the model is ready too.
        for (uint32_t k = 0; k < o.hardpoint_count; ++k) {
            const size_t idx = static_cast<size_t>(o.hardpoint_first) + k;
            if (idx < current.hardpoint_destroyed.size() && current.hardpoint_destroyed[idx] && !s.vis.destroyed(k))
                s.vis.set_destroyed(k, true);
        }
        for (uint32_t k = 0; k < o.hardpoint_count; ++k) st.hardpoints_destroyed += s.vis.destroyed(k) ? 1u : 0u;
        // R3 muzzles of this object (events.muzzles ascends by id).
        while (mz < events.muzzles.size() && events.muzzles[mz].id < o.id) ++mz;
        size_t mz_end = mz;
        while (mz_end < events.muzzles.size() && events.muzzles[mz_end].id == o.id) ++mz_end;
        const std::span<const SnapshotMuzzle> muzzles(events.muzzles.data() + mz, mz_end - mz);
        // R5 HideWhenFogged fade (local player), stepped once per new sim tick.
        const bool fog_hidden = (o.flags & kSnapFogHidden) != 0;
        st.fog_hidden += fog_hidden ? 1u : 0u;
        // R5 last-seen ghosts.
        const SnapshotTypeInfo* tinfo = table_->valid(o.type) ? &(*table_)[o.type] : nullptr;
        const bool ghost_type = fog && tinfo && (tinfo->ghost_last_state || tinfo->ghost_initial_state);
        bool ghosted = false;
        if (o.script_hidden) {
            ghosts_.erase(o.id);  // q6 t19 (OBJECT_SCRIPTS §10.3): a Lua-hidden model leaves no last-seen ghost (0x4eb020)
        } else if (ghost_type) {
            if (!fog_hidden) {
                if (ghosts_.erase(o.id)) {  // the ghost stood at full alpha: no fade-in pop
                    s.fog_alpha = 1.0f;
                    s.fog_vel = 0.0f;
                }
            } else if (!ghosts_.count(o.id)) {
                if (s.have_last && tinfo->ghost_last_state) ghosts_[o.id] = Ghost{s.last, s.last_mask};
                else if (fresh && tinfo->ghost_initial_state) ghosts_[o.id] = Ghost{o, {}};
            }
            ghosted = fog_hidden && ghosts_.count(o.id) != 0;
        }
        {
            // 0x53ddc0: the critically damped spring of smooth time 0.25 s, once per sim tick; instant for types with
            // Last_State_Visible_Under_FOW (type +0x88, they leave a ghost instead).
            const float target = fog_hidden ? 0.0f : 1.0f;
            if (fresh || fog_smooth_time_ <= 0.0f || (tinfo && tinfo->ghost_last_state)) {
                s.fog_alpha = target;
                s.fog_vel = 0.0f;
            } else if (frame.tick > s.fog_tick) {
                SmoothSpring sp{s.fog_alpha, s.fog_vel};
                smooth_damp_steps(sp, target, fog_smooth_time_, frame.tick - s.fog_tick);
                s.fog_alpha = std::clamp(sp.value, 0.0f, 1.0f);
                s.fog_vel = sp.velocity;
            }
            s.fog_tick = frame.tick;
        }
        // R5 stealth spring (ABILITY_VISUALS 1.1, 0x592e80 / 0x714b40): target 1 while the stealth flag is set, else 0; smooth
        // time = the snapshot's override (the 0.3 s break), else the type's Stealth_Transition_Time /
        // Force_Cloak_Transition_In_Secs (no value: instant). Stepped once per new sim tick; a new object starts converged.
        const bool stealth_on = (o.flags & kSnapStealthMeshes) != 0;
        {
            const bool cloak_now = stealth_on ? o.ability_active(kAbilityForceCloak) : s.stealth.cloak();
            if (!s.stealth_init) {
                s.stealth.snap(stealth_on, cloak_now);
                s.stealth_init = true;
            } else if (frame.tick > s.stealth_tick) {
                const float type_time = tinfo ? (cloak_now ? tinfo->cloak_time : tinfo->stealth_time) : 0.0f;
                s.stealth.step(stealth_on, cloak_now, o.stealth_time > 0.0f ? o.stealth_time : type_time, frame.tick - s.stealth_tick);
            }
            s.stealth_tick = frame.tick;
        }
        {  // #734 the in-nebula factor (0x437b60): a new object starts converged
            const float target = o.in_nebula ? 1.0f : 0.0f;
            if (!s.nebula_init) {
                s.nebula = SmoothSpring{target, 0.0f};
                s.nebula_init = true;
            } else if (frame.tick > s.nebula_tick) {
                smooth_damp_steps(s.nebula, target, kNebulaFadeTime, frame.tick - s.nebula_tick);
            }
            s.nebula_tick = frame.tick;
        }
        // #733 DYNAMIC_TRANSFORM (init 0x638050, service 0x638100 [H]): the pack starts at the start colour / scale with
        // (int)(FPS x Delay) frames to wait; each later frame counts one down, or once none is left steps the colour
        // spring (smooth time Dynamic_Transform_Seconds) and the scale spring (smooth time 1 s, pack +0x50 = 1). Stepped
        // once per new sim tick; a new object starts at the start values.
        if (tinfo && tinfo->dynamic_transform) {
            if (!s.dyn_init) {
                s.dyn_delay = static_cast<int32_t>(30.0f * tinfo->dt_delay);  // [M: FPS 30]
                for (int k = 0; k < 4; ++k) s.dyn_color[k] = SmoothSpring{tinfo->dt_start_color[k], 0.0f};
                s.dyn_scale = SmoothSpring{tinfo->dt_start_scale, 0.0f};
                s.dyn_init = true;
            } else {
                for (uint64_t t = s.dyn_tick; t < frame.tick; ++t) {
                    if (s.dyn_delay > 0) {
                        --s.dyn_delay;
                        continue;
                    }
                    for (int k = 0; k < 4; ++k) smooth_damp(s.dyn_color[k], tinfo->dt_end_color[k], tinfo->dt_seconds);
                    smooth_damp(s.dyn_scale, tinfo->dt_end_scale, 1.0f);
                }
            }
            s.dyn_tick = frame.tick;
        }
        s.use_combined = false;
        if (o.flags & kSnapContained) {
            ++st.contained;
            continue;
        }
        if (o.script_hidden) {  // the model hide switch (0x264c80)
            ++st.script_hidden;
            continue;
        }
        if (!(o.fade > 0.0f)) {
            ++st.faded_out;
            continue;
        }
        if (ghosted) continue;  // drawn as its ghost below
        if (s.fog_alpha < kFogHideAlpha) {
            ++st.fog_faded_out;
            continue;
        }
        const GpuModel* m = models.type_model(o.type);
        if (!m) {
            ++st.no_model;
            continue;
        }
        if (m->asset && s.bound != m) {  // bind the (type, model) hardpoint layout once the model is ready
            const TypeRenderInfo& ti = render_info(o.type);
            HardpointLayoutPtr& lay = layouts_[{o.type, m->uid}];
            if (!lay) {
                if (ti.hardpoints_known)
                    lay = std::make_shared<const HardpointLayout>(build_hardpoint_layout(*m->asset, ti.hardpoint_defs, show_damage_));
                else
                    lay = std::make_shared<const HardpointLayout>(fallback_hardpoint_layout(
                        *m->asset, show_damage_ ? hidden_mesh_mask(*m->asset, nullptr) : m->mesh_hidden, o.hardpoint_count));
            }
            s.vis.init(lay);
            s.bound = m;
        }
        Instance in;
        in.model = m;
        // #733 the DYNAMIC_TRANSFORM scale replaces the type's (0x3ac530 takes pack +0x40 over type +0x658 [H]).
        const float scale = tinfo && tinfo->dynamic_transform ? s.dyn_scale.value : tinfo ? tinfo->scale : 1.0f;
        in.transform = object_transform(o, scale);  // + movement roll / pitch
        in.motion_id = motion_key(1, static_cast<uint64_t>(o.id));
        in.light_scale = {1, 1, 1, (o.fade < 1.0f ? o.fade : 1.0f) * s.fog_alpha};
        if (s.stealth.tinted() && tinfo) {  // R5: LIGHT_SCALE *= lerp(white, Stealth_Color, v) (0x3a0c20)
            const bool cloak = s.stealth.cloak();
            if (cloak ? tinfo->has_cloak_color : tinfo->has_stealth_color) {
                const materials::float4 tint = s.stealth.tint(cloak ? tinfo->cloak_color : tinfo->stealth_color);
                in.light_scale = {in.light_scale.x * tint.x, in.light_scale.y * tint.y, in.light_scale.z * tint.z,
                                  in.light_scale.w * tint.w};
                ++st.stealth_tinted;
            }
        }
        if (tinfo && tinfo->dynamic_transform) {  // #733 the pack colour multiplies the model colour (0x3a0c20 [H])
            in.light_scale = {in.light_scale.x * s.dyn_color[0].value, in.light_scale.y * s.dyn_color[1].value,
                              in.light_scale.z * s.dyn_color[2].value, in.light_scale.w * s.dyn_color[3].value};
            ++st.dynamic_transformed;
        }
        if (o.bribed && o.owner >= 0 && static_cast<size_t>(o.owner) < bribed_colors_.size()) {  // #732 (0x3a0c20)
            const materials::float4& c = bribed_colors_[static_cast<size_t>(o.owner)];
            in.light_scale = {in.light_scale.x * c.x, in.light_scale.y * c.y, in.light_scale.z * c.z, in.light_scale.w * c.w};
            ++st.bribed_tinted;
        }
        if (const float nf = std::clamp(s.nebula.value, 0.0f, 1.0f); nebula_on_ && nf > 0.01f) {  // #734 (0x3a0c20, space)
            const auto k = [nf](float c) { return 1.0f + (c - 1.0f) * nf; };
            in.light_scale = {in.light_scale.x * k(nebula_color_.x), in.light_scale.y * k(nebula_color_.y),
                              in.light_scale.z * k(nebula_color_.z), in.light_scale.w * k(nebula_color_.w)};
            ++st.nebula_tinted;
        }
        if (o.weakness_marked && weak_darken_ > 0.0f) {  // #1343 the Find_Weakness cycle (0x392ba0 mode 4)
            const float base[3] = {in.light_scale.x, in.light_scale.y, in.light_scale.z};
            float rgb[3];
            light_cycle_rgb(base, weak_color_, weak_phase_, weak_darken_, rgb);
            in.light_scale = {rgb[0], rgb[1], rgb[2], in.light_scale.w};
            ++st.weakness_cycled;
        } else if (pulses_)  // a running light effect replaces the colour multiplier's RGB
            if (const auto it = pulses_->find(static_cast<uint64_t>(o.id)); it != pulses_->end()) {
                const float base[3] = {in.light_scale.x, in.light_scale.y, in.light_scale.z};
                float rgb[3];
                if (light_pulse_rgb(it->second, pulse_now_, base, rgb)) in.light_scale = {rgb[0], rgb[1], rgb[2], in.light_scale.w};
            }
        if (hovered(o)) {  // Mouse_Over_Highlight_Scale
            const float k = hover_brighten(hover_scale_, 1.0f);
            in.light_scale = {in.light_scale.x * k, in.light_scale.y * k, in.light_scale.z * k, in.light_scale.w};
        }
        in.no_shadow = s.stealth.shadow_dropped();  // R5: the model's stencil-shadow bit is cleared while stealthed
        st.stealth_no_shadow += in.no_shadow ? 1u : 0u;
        // a blob-shadow type at this detail has its stencil shadow off (the terrain blob replaces it).
        if (blob_detail_ > 0 && tinfo && blob_detail_ < tinfo->blob_below_detail) in.no_shadow = true;
        in.no_distance_fade = tinfo && tinfo->no_distance_fade;  // mcx4 t15
        if (tinfo && tinfo->has_user_bounds) {  // #1237
            in.has_user_bounds = true;
            in.user_bounds = {{tinfo->user_bound_min[0], tinfo->user_bound_min[1], tinfo->user_bound_min[2]},
                              {tinfo->user_bound_max[0], tinfo->user_bound_max[1], tinfo->user_bound_max[2]}};
        }
        in.team_color_override = true;
        in.team_color = o.team_color;
        // #733 the occlusion silhouette (0x3a9630 [H]): the type's Occlusion_Silhouette_Enabled, never on a death clone
        // (object +0x3a0 bits 0x80 / 0x40: kSnapDeathClone, a corpse) [M: the port's corpse is the death clone kept after
        // the store object went]. The colour is the owner's (0x33e340, or the MP player colour 0x281940) with
        // alpha 0x80 (0x1f9590). The GameConstants switch is RendererDesc::occlusion_silhouettes.
        in.silhouette = tinfo && tinfo->occlusion_silhouette && (o.flags & (kSnapDeathClone | kSnapCorpse)) == 0;
        if (in.silhouette) {
            const materials::float4 owner = table_->owner_color(o.owner, o.type);
            in.silhouette_color = {owner.x, owner.y, owner.z, 128.0f / 255.0f};
            ++st.silhouettes;
        }
        in.lod_bias = o.lod_bias;
        in.mesh_hidden = s.vis.mask();
        // R1/R4: damage-state model alternate (_ALTn meshes), applied only while the model has that alternate (0x12dca0).
        if (o.alt <= 0 || o.alt <= m->max_alt) s.alt = o.alt;
        in.alt = s.alt;
        st.alt_nonzero += s.alt != 0 ? 1u : 0u;
        if (pose_) in.bone_world = pose_(o.id, *m);  // R3: animated pose (empty = bind)
        // #728 HOLSTER_WEAPON (0x635950 [H]): the bone between its holstered and drawn translations, in its own frame
        // [M: the translation's frame]; at 0 / 0 / 0 (the FoC drawn value) the model's own pose.
        if (tinfo && m->asset && o.holster >= 0.0f && !tinfo->holster_bone.empty()) {
            const float a = std::clamp(o.holster, 0.0f, 1.0f);
            assets::Mat3x4 tr;
            for (int k = 0; k < 3; ++k)
                tr.m[k][3] = tinfo->holster_holstered_at[k] + (tinfo->holster_drawn_at[k] - tinfo->holster_holstered_at[k]) * a;
            const int32_t hb = m->asset->skeleton.find(tinfo->holster_bone);
            if ((tr.m[0][3] != 0.0f || tr.m[1][3] != 0.0f || tr.m[2][3] != 0.0f) &&
                bone_offset_pose(m->asset->skeleton, in.bone_world, hb, tr, s.holster)) {
                in.bone_world = s.holster;
                ++st.holsters_posed;
            }
        }
        // #728 TurretBehavior: the turret bone yawed, the barrel bone pitched, on top of the unit's pose.
        if (tinfo && m->asset && (o.turret_pitch != 0.0f || o.turret_yaw != 0.0f) &&
            (!tinfo->turret_bone.empty() || !tinfo->barrel_bone.empty())) {
            const assets::Skeleton& sk = m->asset->skeleton;
            const int32_t tb = tinfo->turret_bone.empty() ? -1 : sk.find(tinfo->turret_bone);
            const int32_t bb = tinfo->barrel_bone.empty() ? -1 : sk.find(tinfo->barrel_bone);
            if (turret_pose(sk, in.bone_world, tb, bb, o.turret_pitch, o.turret_yaw, s.turret)) {
                in.bone_world = s.turret;
                ++st.turrets_posed;
            }
        }
        // R3: the clip's per-bone visibility, then the muzzle flashes, on top of the hardpoint mask (meshes and proxies by
        // their own bone).
        if (m->asset) {
            const assets::ModelAsset& ma = *m->asset;
            const std::span<const uint8_t> bv = visibility_ ? visibility_(o.id, *m) : std::span<const uint8_t>();
            const bool use_bv = !bv.empty() && bv.size() == ma.skeleton.names.size();
            bool own_muzzle = false;
            for (const SnapshotMuzzle& mzl : muzzles) own_muzzle = own_muzzle || mzl.hardpoint < 0;
            const bool stealth = (o.flags & kSnapStealthMeshes) != 0;  // R5: BASEMESH hidden, STEALTH shown (§3.7)
            const std::span<const std::string> script_hidden =
                hidden_meshes_ ? hidden_meshes_(o.id) : std::span<const std::string>();  // mcx6 t04
            if (use_bv || own_muzzle || stealth || !script_hidden.empty()) {
                const std::span<const uint8_t> base = s.vis.mask();
                const size_t n = std::max(base.size(), ma.meshes.size());
                s.combined.assign(n, 0);
                std::copy(base.begin(), base.end(), s.combined.begin());
                if (base.size() < ma.meshes.size())  // no layout yet: the model's default mask
                    for (size_t i = 0; i < ma.meshes.size() && i < m->mesh_hidden.size(); ++i) s.combined[i] = m->mesh_hidden[i];
                const HardpointLayout* lay = s.vis.layout();
                uint32_t hidden = 0;
                bool changed = false;
                if (use_bv) {
                    for (size_t i = 0; i < ma.meshes.size(); ++i) {
                        const uint32_t b = ma.meshes[i].attach_bone;
                        if (b < bv.size() && bv[b] == 0 && s.combined[i] == 0) {
                            s.combined[i] = 1;
                            ++hidden;
                        }
                    }
                    for (size_t p = 0; lay && p < ma.proxies.size() && p < lay->proxies; ++p) {
                        const size_t sub = lay->proxy_index(static_cast<uint32_t>(p));
                        const uint32_t b = ma.proxies[p].bone;
                        if (sub < s.combined.size() && b < bv.size() && bv[b] == 0 && s.combined[sub] == 0) {
                            s.combined[sub] = 1;
                            changed = true;
                        }
                    }
                }
                for (const SnapshotMuzzle& mzl : muzzles) {
                    if (mzl.hardpoint >= 0) continue;
                    for (size_t i = 0; i < ma.meshes.size(); ++i)
                        if (muzzle_bone(ma.skeleton, mzl, static_cast<int32_t>(ma.meshes[i].attach_bone)) && s.combined[i] != 0) {
                            s.combined[i] = 0;
                            changed = true;
                            ++st.muzzle_meshes;
                        }
                    for (size_t p = 0; lay && p < ma.proxies.size() && p < lay->proxies; ++p) {
                        const size_t sub = lay->proxy_index(static_cast<uint32_t>(p));
                        if (muzzle_bone(ma.skeleton, mzl, static_cast<int32_t>(ma.proxies[p].bone)) && sub < s.combined.size() && s.combined[sub] != 0) {
                            s.combined[sub] = 0;
                            changed = true;
                            ++st.muzzle_meshes;
                        }
                    }
                }
                if (stealth) {
                    // R5 stealth mesh swap (ABILITIES_HARDPOINTS §3.7 apply: BASEMESH hidden-flag set, STEALTH mesh shown)
                    // [port: the swap is instant; the Stealth_Transition_Time fade spring is render-side and untraced].
                    for (size_t i = 0; i < ma.meshes.size(); ++i) {
                        const std::string& nm = ma.meshes[i].name;
                        if (ascii_icontains(nm, "BASEMESH") && s.combined[i] == 0) {
                            s.combined[i] = 1;
                            ++hidden;
                        } else if (ascii_icontains(nm, "STEALTH") && s.combined[i] != 0) {
                            s.combined[i] = 0;
                            changed = true;
                        }
                    }
                    // Hardpoint meshes too (0x3a8140): the sub-objects named like each hardpoint's attached model.
                    if (lay) {
                        const uint32_t hp_hidden = hide_hardpoint_meshes(ma, *lay, s.combined);
                        if (hp_hidden) {
                            changed = true;
                            st.stealth_hardpoints_hidden += hp_hidden;
                        }
                    }
                    ++st.stealthed;
                }
                // Hide_Sub_Object hides the named sub-mesh of this object, whatever the masks above say.
                for (size_t i = 0; i < ma.meshes.size() && !script_hidden.empty(); ++i) {
                    if (s.combined[i] != 0) continue;
                    for (const std::string& name : script_hidden)
                        if (ascii_iequals(ma.meshes[i].name, name)) {
                            s.combined[i] = 1;
                            ++hidden;
                            ++st.script_hidden_meshes;
                            break;
                        }
                }
                if (hidden || changed) {
                    s.use_combined = true;
                    in.mesh_hidden = s.combined;
                    st.bone_hidden_meshes += hidden;
                }
            }
        }
        // Show_Emitter's particle groups (set_emitter_source), before the glow rule, which owns pe / pte of its units.
        if (emitters_ && m->asset && s.vis.layout()) {
            EmitterOverride eo = emitters_(o.id);
            if ((o.engine_flags & kEngineGlowUnit) != 0) {
                eo.show = static_cast<uint8_t>(eo.show & ~0x03u);
                eo.hide = static_cast<uint8_t>(eo.hide & ~0x03u);
            }
            if ((eo.show | eo.hide) != 0) {
                const assets::ModelAsset& ma = *m->asset;
                const HardpointLayout& lay = *s.vis.layout();
                if (!s.use_combined) {
                    const std::span<const uint8_t> base = s.vis.mask();
                    s.combined.assign(base.begin(), base.end());
                }
                bool changed = false;
                for (size_t p = 0; p < ma.proxies.size() && p < lay.proxies; ++p) {
                    const size_t sub = lay.proxy_index(static_cast<uint32_t>(p));
                    if (sub >= s.combined.size()) continue;
                    const uint8_t g = particle_emitter_groups(ma.proxies[p].name);
                    const uint8_t want = (g & eo.hide) != 0 ? uint8_t{1} : (g & eo.show) != 0 ? uint8_t{0} : s.combined[sub];
                    if (want != s.combined[sub]) {
                        s.combined[sub] = want;
                        changed = true;
                    }
                }
                s.use_combined = true;
                in.mesh_hidden = s.combined;
                st.script_emitters += changed ? 1u : 0u;
            }
        }
        // #1294 the named proxy the proxy source hides (a Personal_Flame_Thrower whose flaming stopped, 0x7061b0).
        if (hidden_proxy_ && m->asset && s.vis.layout()) {
            const std::string_view name = hidden_proxy_(o.id);
            if (!name.empty()) {
                const assets::ModelAsset& ma = *m->asset;
                const HardpointLayout& lay = *s.vis.layout();
                if (!s.use_combined) {
                    const std::span<const uint8_t> base = s.vis.mask();
                    s.combined.assign(base.begin(), base.end());
                }
                for (size_t p = 0; p < ma.proxies.size() && p < lay.proxies; ++p) {
                    const size_t sub = lay.proxy_index(static_cast<uint32_t>(p));
                    if (sub < s.combined.size() && s.combined[sub] == 0 && ascii_iequals(ma.proxies[p].name, name)) {
                        s.combined[sub] = 1;
                        ++st.hidden_proxies;
                    }
                }
                s.use_combined = true;
                in.mesh_hidden = s.combined;
            }
        }
        // #733 the shield look on top of the masks above. A BASE_SHIELD generator (Set_State 0x56b540 [H]) shows its
        // SHIELD sub-object and shield_cone while the shield is on and hides them otherwise, and colours every MeshShield
        // material with Shield_Upgraded_Color while the pack's upgraded byte is set, else Shield_Normal_Color (0x56b2d0).
        // A shielded unit hides its Shield_Sub_Mesh while the shield is down (Set_Shield 0x549810 [H]).
        s.overrides.clear();
        if (m->asset && tinfo && (o.shield_look & (kShieldLookBase | kShieldLookDown)) != 0) {
            const assets::ModelAsset& ma = *m->asset;
            const bool base = (o.shield_look & kShieldLookBase) != 0;
            const bool down = (o.shield_look & kShieldLookDown) != 0 && !tinfo->shield_sub_mesh.empty();
            if (base || down) {
                if (!s.use_combined) {
                    const std::span<const uint8_t> mask = in.mesh_hidden.empty() ? std::span<const uint8_t>(m->mesh_hidden) : in.mesh_hidden;
                    s.combined.assign(mask.begin(), mask.end());
                }
                if (s.combined.size() < ma.meshes.size()) s.combined.resize(ma.meshes.size(), 0);
                for (size_t i = 0; i < ma.meshes.size(); ++i) {
                    const std::string& nm = ma.meshes[i].name;
                    uint8_t want = s.combined[i];
                    if (base && (ascii_iequals(nm, "SHIELD") || ascii_iequals(nm, "shield_cone")))
                        want = (o.shield_look & kShieldLookBaseOn) != 0 ? uint8_t{0} : uint8_t{1};
                    if (down && ascii_iequals(nm, tinfo->shield_sub_mesh)) want = 1;
                    if (want != s.combined[i]) {
                        s.combined[i] = want;
                        ++st.shield_meshes;
                    }
                }
                s.use_combined = true;
                in.mesh_hidden = s.combined;
            }
            if (base) {
                const float* c = (o.shield_look & kShieldLookUpgraded) != 0 ? tinfo->shield_upgraded_color : tinfo->shield_normal_color;
                s.overrides.push_back({-1, "MeshShield", "Color", {c[0], c[1], c[2], c[3]}});
                in.param_overrides = s.overrides;
                ++st.shield_colored;
            }
        }
        // #733 TREAD_SCROLL (0x629760 [H]): the Tread_L / Tread_R UVOffset.x from the move since the last drawn frame.
        // [port] stepped per drawn frame on the interpolated transform (retail: per sim frame); the sum over a tick is the
        // same for a straight move.
        if (m->asset && tinfo && tinfo->tread_scroll_rate != 0.0f) {
            const assets::ModelAsset& ma = *m->asset;
            int32_t tl = -1, tr = -1;
            for (size_t i = 0; i < ma.meshes.size(); ++i) {
                if (tl < 0 && ascii_iequals(ma.meshes[i].name, "Tread_L")) tl = static_cast<int32_t>(i);
                if (tr < 0 && ascii_iequals(ma.meshes[i].name, "Tread_R")) tr = static_cast<int32_t>(i);
            }
            if (tl >= 0) {
                // 0x629cc0: |Tread_L's position - the model's| in world units [M: the sub-object's bone in the bind pose].
                const assets::Skeleton& sk = ma.skeleton;
                const uint32_t b = ma.meshes[static_cast<size_t>(tl)].attach_bone;
                float d = 0.0f;
                if (b < sk.bind_world.size() && !sk.bind_world.empty()) {
                    const assets::Float3 a = sk.bind_world[b].translation(), r = sk.bind_world[0].translation();
                    const float dx = a.x - r.x, dy = a.y - r.y, dz = a.z - r.z;
                    d = std::sqrt(dx * dx + dy * dy + dz * dz) * scale;
                }
                if (s.tread_init) {
                    s.tread_offset[0] = tread_scroll_step(s.tread_prev, in.transform, d, 1.0f, tinfo->tread_scroll_rate, s.tread_offset[0]);
                    s.tread_offset[1] = tread_scroll_step(s.tread_prev, in.transform, d, -1.0f, tinfo->tread_scroll_rate, s.tread_offset[1]);
                }
                s.tread_prev = in.transform;
                s.tread_init = true;
                s.overrides.push_back({tl, "", "UVOffset", {s.tread_offset[0], 0.0f, 0.0f, 0.0f}});
                if (tr >= 0) s.overrides.push_back({tr, "", "UVOffset", {s.tread_offset[1], 0.0f, 0.0f, 0.0f}});
                in.param_overrides = s.overrides;
                ++st.treads_scrolled;
            }
        }
        // bkx1 t05 (BKX1_RENDER_RE §1): the SimpleSpace engine glow - the engine particle proxies by name
        // prefix (pe / pte / pi) hidden or shown on top of the mask above (engine_glow: TURBO picks pte over pe, engines
        // off hide G, ion stun shows pi). Only pi is ever un-hidden here: pe / pte keep the mask above, so a destroyed engine
        // hard point's Hide_Engine_Particles stays. #76 t01: the glow brightness (EngineGlow::tint) goes to the G group's
        // particle systems as their RGBA (Instance::proxy_color, the scalar setter index 4).
        // [port] retail's group walk also recurses into Model_To_Attach models (0x266790 / 0x266630 [H]); the port makes
        // no particle systems for attached models' proxies (sync_sim_frame syncs the objects' own models), so there is
        // nothing to switch there.
        s.glow_color.clear();
        s.glow_seconds = 0.0f;
        if ((o.engine_flags & kEngineGlowUnit) != 0 && m->asset && s.vis.layout()) {
            const EngineGlow glow = engine_glow(o.engine_flags, o.engine_timer_frames, o.engine_speed_ratio, o.ability_active(9),
                                                (o.flags & kSnapDying) != 0, o.ability_active(43));  // 9: TURBO, 43: SPOILER_LOCK
            const assets::ModelAsset& ma = *m->asset;
            const HardpointLayout& lay = *s.vis.layout();
            if (glow.applies && glow.tint >= 0.0f) {
                s.glow_color.assign(ma.proxies.size(), -1.0f);
                for (size_t p = 0; p < ma.proxies.size(); ++p)
                    if ((particle_glow_group(ma.proxies[p].name) & glow.tint_group) != 0) s.glow_color[p] = glow.tint;
                s.glow_seconds = glow.tint_seconds;
                in.proxy_color = s.glow_color;
                in.proxy_color_seconds = glow.tint_seconds;
            }
            if (glow.applies && (glow.hide | glow.show) != 0) {
                if (!s.use_combined) {
                    const std::span<const uint8_t> base = s.vis.mask();
                    s.combined.assign(base.begin(), base.end());
                }
                bool changed = false;
                for (size_t p = 0; p < ma.proxies.size() && p < lay.proxies; ++p) {
                    const size_t sub = lay.proxy_index(static_cast<uint32_t>(p));
                    if (sub >= s.combined.size()) continue;
                    const uint8_t g = particle_glow_group(ma.proxies[p].name);
                    const uint8_t want = (g & glow.hide) != 0                ? uint8_t{1}
                                         : (g & glow.show & kGlowPi) != 0 ? uint8_t{0}
                                                                           : s.combined[sub];
                    if (want != s.combined[sub]) {
                        s.combined[sub] = want;
                        changed = true;
                    }
                }
                if (changed || s.use_combined) {
                    s.use_combined = true;
                    in.mesh_hidden = s.combined;
                    st.engine_glow_changed += changed ? 1u : 0u;
                }
            }
        }
        const bool bg = (o.flags & kSnapBackground) != 0;
        std::vector<Instance>& dst = bg ? background : main;
        dst.push_back(in);
        ++st.drawn;
        st.background += bg ? 1u : 0u;
        // R5: the last visible state (ghost source) - position / facing / alternate / effective mask of this frame.
        if (ghost_type && !fog_hidden) {
            s.have_last = true;
            s.last = o;
            const std::span<const uint8_t> mk = s.use_combined ? std::span<const uint8_t>(s.combined) : s.vis.mask();
            s.last_mask.assign(mk.begin(), mk.end());
        }
        // Model_To_Attach at Attachment_Bone, HardPoints order, after the owner.
        const HardpointLayout* lay = s.vis.layout();
        if (lay && s.attach_masks.size() != lay->hardpoints) s.attach_masks.assign(lay->hardpoints, {});
        if (lay && s.attach_turret.size() != lay->hardpoints) s.attach_turret.assign(lay->hardpoints, {});
        for (uint32_t h = 0; lay && m->asset && h < lay->hardpoints && h < lay->attach_model.size(); ++h) {
            if (lay->attach_model[h].empty() || !s.vis.attachment_visible(h)) continue;
            if (stealth_on) {  // R5 stealth: the hardpoint's model is hidden with its mesh (ABILITY_VISUALS 1.3)
                ++st.stealth_hardpoints_hidden;
                continue;
            }
            const GpuModel* am = models.named_model(lay->attach_model[h]);
            if (!am) continue;
            Instance at = in;
            at.model = am;
            at.mesh_hidden = {};
            at.proxy_color = {};  // the owner's list is indexed by the owner's proxies
            at.proxy_color_seconds = 0.0f;
            at.motion_id = motion_key(1, static_cast<uint64_t>(o.id), h + 1);
            at.bone_world = {};
            at.alt = 0;
            at.transform = attachment_transform(*m->asset, in.transform, in.bone_world, lay->attach_bone[h]);  // R3: posed bone
            // R3 T6: the attached model's own idle clip (scene model).
            if (attach_pose_) {
                at.bone_world = attach_pose_(*am, frame.tick);
                st.attachment_posed += at.bone_world.empty() ? 0u : 1u;
            }
            // #728 HP turret (legacy docs/re/TACTICAL_COMBAT.md, slew 0x381ff0 [H]): the turret bone turns about Z by the yaw, the
            // barrel bone about Y by the pitch, on top of the attached model's own pose.
            if (const size_t ti = (static_cast<size_t>(o.hardpoint_first) + h) * 2;
                am->asset && h < lay->turret_bone.size() && ti + 1 < current.hardpoint_turret.size() &&
                (current.hardpoint_turret[ti] != 0.0f || current.hardpoint_turret[ti + 1] != 0.0f)) {
                const assets::Skeleton& sk = am->asset->skeleton;
                const int32_t tb = lay->turret_bone[h].empty() ? -1 : sk.find(lay->turret_bone[h]);
                const int32_t bb = lay->barrel_bone[h].empty() ? -1 : sk.find(lay->barrel_bone[h]);
                if (turret_pose(sk, at.bone_world, tb, bb, current.hardpoint_turret[ti], current.hardpoint_turret[ti + 1],
                                s.attach_turret[h])) {
                    at.bone_world = s.attach_turret[h];
                    ++st.turrets_posed;
                }
            }
            // R3: muzzles on a hardpoint's attached model (fire bones of Model_To_Attach).
            bool hp_muzzle = false;
            for (const SnapshotMuzzle& mzl : muzzles) hp_muzzle = hp_muzzle || mzl.hardpoint == static_cast<int32_t>(h);
            if (hp_muzzle && am->asset) {
                const assets::ModelAsset& aa = *am->asset;
                std::vector<uint8_t>& mk = s.attach_masks[h];
                mk.assign(am->mesh_hidden.begin(), am->mesh_hidden.end());
                mk.resize(aa.meshes.size(), 0);
                bool changed = false;
                for (const SnapshotMuzzle& mzl : muzzles) {
                    if (mzl.hardpoint != static_cast<int32_t>(h)) continue;
                    for (size_t i = 0; i < aa.meshes.size(); ++i)
                        if (muzzle_bone(aa.skeleton, mzl, static_cast<int32_t>(aa.meshes[i].attach_bone)) && mk[i] != 0) {
                            mk[i] = 0;
                            changed = true;
                            ++st.muzzle_meshes;
                        }
                }
                if (changed) at.mesh_hidden = mk;
            }
            dst.push_back(at);
            ++st.attachments;
        }
    }
    // R5 ghosts: drawn while their position stays fogged for the local player; dropped once it is seen.
    for (auto it = ghosts_.begin(); it != ghosts_.end();) {
        const SnapshotObject& g = it->second.obj;
        if (!fog || fog_point_visible(*fog, g.position.x, g.position.y)) {
            it = ghosts_.erase(it);
            continue;
        }
        if (const GpuModel* m = models.type_model(g.type)) {
            Instance in;
            in.model = m;
            const float scale = table_->valid(g.type) ? (*table_)[g.type].scale : 1.0f;
            in.transform = object_transform(g, scale);
            in.team_color_override = true;
            in.team_color = g.team_color;
            in.lod_bias = g.lod_bias;
            in.alt = g.alt;
            const std::vector<uint8_t>& mk = it->second.mask;
            in.mesh_hidden = mk.empty() ? std::span<const uint8_t>() : std::span<const uint8_t>(mk);
            ((g.flags & kSnapBackground) ? background : main).push_back(in);
            ++st.ghosts;
        }
        ++it;
    }
    // Projectiles after the objects (ascending serial): lasers into lasers_, model projectiles into the main list.
    lasers_.clear();
    for (const SnapshotProjectile& p : frame.projectiles) {
        ++st.projectiles;
        if (projectile_fogged(frame, p)) {
            ++st.projectiles_fogged;
            continue;
        }
        Laser laser;
        if (table_->valid(p.type) && projectile_laser(p, (*table_)[p.type], laser)) {
            lasers_.push_back(laser);
            ++st.projectiles_drawn;
            ++st.projectiles_lasers;
            continue;
        }
        const GpuModel* m = models.type_model(p.type);
        if (!m) continue;
        Instance in;
        in.model = m;
        in.transform = projectile_transform(p, table_->valid(p.type) ? &(*table_)[p.type] : nullptr);
        in.motion_id = motion_key(2, p.serial);
        main.push_back(in);
        ++st.projectiles_drawn;
    }
    for (auto it = states_.begin(); it != states_.end();) it = it->second.seen != generation_ ? states_.erase(it) : std::next(it);
    if (stats) *stats = st;
}

assets::Mat3x4 projectile_transform(const SnapshotProjectile& p, const SnapshotTypeInfo* type) {
    return object_transform(p.position, p.direction, type ? type->scale : 1.0f);
}

bool projectile_laser(const SnapshotProjectile& p, const SnapshotTypeInfo& type, Laser& out) {
    if (type.projectile_custom_render != 1 && type.projectile_custom_render != 2) return false;
    if (!(type.projectile_width > 0.0f) || !(type.projectile_length >= 0.0f)) return false;
    out = Laser{};
    out.kind = type.projectile_custom_render == 1 ? LaserKind::Beam : LaserKind::Kite;
    out.position = {p.position.x, p.position.y, p.position.z};
    out.direction = {p.direction.x, p.direction.y, p.direction.z};
    out.width = type.projectile_width;
    out.length = type.projectile_length * type.scale;  // the render object's world transform carries Scale_Factor [M]
    out.slot_col = type.projectile_slot[0];
    out.slot_row = type.projectile_slot[1];
    for (int k = 0; k < 4; ++k) out.color[k] = type.projectile_color[k];
    return true;
}

bool projectile_fogged(const InterpolatedFrame& frame, const SnapshotProjectile& p) {
    const auto& fog = frame.current().fog;
    return fog && fog->drawn() && !fog_point_visible(*fog, p.position.x, p.position.y);
}

// ------------------------------------------------------------------------------------------ camera
CameraParams camera_params(const OrbitCamera& cam, float znear, float zfar) {
    CameraParams p;
    p.target = cam.target;
    p.yaw = cam.yaw;
    p.pitch = cam.pitch;
    p.distance = cam.distance;
    p.fov_x = cam.fov_x;
    p.znear = znear;
    p.zfar = zfar;
    return p;
}

OrbitCamera orbit_camera(const CameraParams& p) {
    OrbitCamera c;
    c.target = p.target;
    c.yaw = p.yaw;
    c.pitch = p.pitch;
    c.distance = p.distance;
    c.fov_x = p.fov_x;
    c.radius = p.distance;
    return c;
}

ViewMatrices camera_view(const CameraParams& p, uint32_t width, uint32_t height) {
    return make_view(orbit_camera(p), width, height, p.znear, p.zfar);
}

// --------------------------------------------------------------------------------------- debug box
std::shared_ptr<assets::ModelAsset> debug_box_model(const std::string& name, float e) {
    auto m = std::make_shared<assets::ModelAsset>();
    m->name = name;
    assets::Skeleton& sk = m->skeleton;
    sk.names = {"ROOT"};
    sk.parents = {-1};
    sk.visible = {1};
    sk.billboard_mode = {0};
    sk.bind_local = {assets::Mat3x4{}};
    sk.finalize();
    assets::MeshInfo mi;
    mi.name = "BOX";
    mi.attach_bone = 0;
    mi.first_submesh = 0;
    mi.submesh_count = 1;
    m->meshes.push_back(mi);
    assets::Submesh sm;
    sm.mesh = 0;
    sm.vertex_format = "alD3dVertNU2C";
    sm.layout = assets::VertexLayout::Static;
    sm.attach_bone = 0;
    // Per face: outward normal n, in-plane axis u, v = n x u; corners (-u-v, +u-v, +u+v, -u+v) are
    // counter-clockwise seen from outside. Grey levels per face so the shape reads without lighting.
    struct Face {
        float n[3], u[3];
        uint8_t grey;
    };
    const Face faces[6] = {{{1, 0, 0}, {0, 1, 0}, 200},  {{-1, 0, 0}, {0, -1, 0}, 200}, {{0, 1, 0}, {-1, 0, 0}, 170},
                           {{0, -1, 0}, {1, 0, 0}, 170}, {{0, 0, 1}, {1, 0, 0}, 255},  {{0, 0, -1}, {-1, 0, 0}, 110}};
    sm.vertex_count = 24;
    sm.vertices.resize(24 * 64);
    std::vector<uint16_t> idx;
    for (int f = 0; f < 6; ++f) {
        const Face& fc = faces[f];
        const float v[3] = {fc.n[1] * fc.u[2] - fc.n[2] * fc.u[1], fc.n[2] * fc.u[0] - fc.n[0] * fc.u[2],
                            fc.n[0] * fc.u[1] - fc.n[1] * fc.u[0]};
        const float su[4] = {-1, 1, 1, -1}, sv[4] = {-1, -1, 1, 1};
        for (int k = 0; k < 4; ++k) {
            assets::StaticVertex st{};
            for (int a = 0; a < 3; ++a) {
                st.position[a] = e * (fc.n[a] + su[k] * fc.u[a] + sv[k] * v[a]);
                st.normal[a] = fc.n[a];
                st.tangent[a] = fc.u[a];
                st.binormal[a] = v[a];
            }
            st.uv0[0] = su[k] > 0 ? 1.0f : 0.0f;
            st.uv0[1] = sv[k] > 0 ? 0.0f : 1.0f;
            st.color[0] = st.color[1] = st.color[2] = fc.grey;
            st.color[3] = 255;
            std::memcpy(sm.vertices.data() + static_cast<size_t>(f * 4 + k) * 64, &st, 64);
        }
        const auto b = static_cast<uint16_t>(f * 4);
        for (uint16_t i : {uint16_t{0}, uint16_t{1}, uint16_t{2}, uint16_t{0}, uint16_t{2}, uint16_t{3}})
            idx.push_back(static_cast<uint16_t>(b + i));
    }
    sm.index_type = assets::IndexType::U16;
    sm.index_count = static_cast<uint32_t>(idx.size());
    sm.indices.resize(idx.size() * 2);
    std::memcpy(sm.indices.data(), idx.data(), idx.size() * 2);
    sm.bounds = {{-e, -e, -e}, {e, e, e}};
    m->submeshes.push_back(std::move(sm));
    m->bounds = {{-e, -e, -e}, {e, e, e}};
    m->sphere = {{0, 0, 0}, e * 1.7320508f};
    return m;
}

float tread_scroll_step(const assets::Mat3x4& prev, const assets::Mat3x4& cur, float d, float side, float rate, float offset) {
    const float x = side * d;
    float move = 0.0f;
    for (int r = 0; r < 3; ++r)  // (cur (x, 0, 0) - prev (x, 0, 0)) . -Y(cur)
        move += ((cur.m[r][0] * x + cur.m[r][3]) - (prev.m[r][0] * x + prev.m[r][3])) * -cur.m[r][1];
    float v = move * rate + offset;
    if (v > 1.0f) v = std::fmod(v - 1.0f, 1.0f);
    else if (v < 0.0f) v = 1.0f - std::fmod(-v, 1.0f);
    return v;
}

}  // namespace alamo::render
