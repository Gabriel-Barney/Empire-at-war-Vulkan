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
    return it->second.mask.hidden(it->second.vis);
}

std::span<const float> SimInstanceBuilder::proxy_color(objects::ObjectId id) const {
    const auto it = find_state(id);
    return it == states_.end() ? std::span<const float>() : std::span<const float>(it->second.mask.glow_color);
}

float SimInstanceBuilder::proxy_color_seconds(objects::ObjectId id) const {
    const auto it = find_state(id);
    return it == states_.end() ? 0.0f : it->second.mask.glow_seconds;
}

float SimInstanceBuilder::fog_alpha(objects::ObjectId id) const {
    const auto it = find_state(id);
    return it == states_.end() ? 1.0f : it->second.springs.fog.value;
}

float SimInstanceBuilder::nebula_factor(objects::ObjectId id) const {
    const auto it = find_state(id);
    return it == states_.end() ? 0.0f : std::clamp(it->second.springs.nebula.value, 0.0f, 1.0f);
}

float SimInstanceBuilder::stealth_value(objects::ObjectId id) const {
    const auto it = find_state(id);
    return it == states_.end() ? 0.0f : it->second.springs.stealth.value();
}

bool SimInstanceBuilder::stealth_shadow_dropped(objects::ObjectId id) const {
    const auto it = find_state(id);
    return it != states_.end() && it->second.springs.stealth.shadow_dropped();
}

int SimInstanceBuilder::applied_alt(objects::ObjectId id, int fallback) const {
    const auto it = find_state(id);
    return it == states_.end() ? fallback : it->second.mask.alt;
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
                    s.springs.fog = {1.0f, 0.0f};
                }
            } else if (!ghosts_.count(o.id)) {
                if (s.have_last && tinfo->ghost_last_state) ghosts_[o.id] = Ghost{s.last, s.last_mask};
                else if (fresh && tinfo->ghost_initial_state) ghosts_[o.id] = Ghost{o, {}};
            }
            ghosted = fog_hidden && ghosts_.count(o.id) != 0;
        }
        const float scale = s.springs.step(o, tinfo, frame.tick, fog_smooth_time_);
        s.mask.use_combined = false;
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
        if (s.springs.fog.value < kFogHideAlpha) {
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
        in.transform = object_transform(o, scale);  // + movement roll / pitch
        in.motion_id = motion_key(1, static_cast<uint64_t>(o.id));
        const auto color = lighting_.evaluate(o, tinfo, s.springs, hovered(o));
        in.light_scale = color.light_scale;
        st.stealth_tinted += color.stealth_tinted;
        st.dynamic_transformed += color.dynamic_transformed;
        st.bribed_tinted += color.bribed_tinted;
        st.nebula_tinted += color.nebula_tinted;
        st.weakness_cycled += color.weakness_cycled;
        in.no_shadow = s.springs.stealth.shadow_dropped();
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
        if (const auto outline = ObjectLighting::silhouette(o, tinfo, *table_)) {
            in.silhouette = true;
            in.silhouette_color = *outline;
            ++st.silhouettes;
        }
        in.lod_bias = o.lod_bias;
        const auto pose = s.pose.apply(o, tinfo, *m, pose_ ? pose_(o.id, *m) : std::span<const Mat3x4>());
        in.bone_world = pose.bones;
        st.holsters_posed += pose.holster;
        st.turrets_posed += pose.turret;

        MaskInputs inputs;
        inputs.muzzles = muzzles;
        if (m->asset) {
            if (visibility_) inputs.bones = visibility_(o.id, *m);
            if (hidden_meshes_) inputs.hidden_meshes = hidden_meshes_(o.id);
            if (s.vis.layout() && emitters_) inputs.emitters = emitters_(o.id);
            if (s.vis.layout() && hidden_proxy_) inputs.hidden_proxy = hidden_proxy_(o.id);
        }
        const auto mask = s.mask.apply(o, tinfo, *m, s.vis, inputs);
        in.alt = s.mask.alt;
        st.alt_nonzero += in.alt != 0 ? 1u : 0u;
        in.mesh_hidden = mask.hidden;
        in.proxy_color = s.mask.glow_color;
        in.proxy_color_seconds = s.mask.glow_seconds;
        st.bone_hidden_meshes += mask.bone_hidden_meshes;
        st.muzzle_meshes += mask.muzzle_meshes;
        st.stealthed += mask.stealthed;
        st.stealth_hardpoints_hidden += mask.stealth_hardpoints_hidden;
        st.script_hidden_meshes += mask.script_hidden_meshes;
        st.script_emitters += mask.script_emitters;
        st.hidden_proxies += mask.hidden_proxies;
        st.shield_meshes += mask.shield_meshes;
        st.engine_glow_changed += mask.engine_glow_changed;
        s.overrides.clear();
        if (mask.shield_color) {
            s.overrides.push_back({-1, "MeshShield", "Color", *mask.shield_color});
            in.param_overrides = s.overrides;
            ++st.shield_colored;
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
        const bool bg = (o.flags & kSnapBackground) != 0;
        std::vector<Instance>& dst = bg ? background : main;
        dst.push_back(in);
        ++st.drawn;
        st.background += bg ? 1u : 0u;
        // R5: the last visible state (ghost source) - position / facing / alternate / effective mask of this frame.
        if (ghost_type && !fog_hidden) {
            s.have_last = true;
            s.last = o;
            s.last_mask.assign(in.mesh_hidden.begin(), in.mesh_hidden.end());
        }
        // Model_To_Attach at Attachment_Bone, HardPoints order, after the owner.
        const HardpointLayout* lay = s.vis.layout();
        if (lay && s.attach_masks.size() != lay->hardpoints) s.attach_masks.assign(lay->hardpoints, {});
        if (lay && s.attach_turret.size() != lay->hardpoints) s.attach_turret.assign(lay->hardpoints, {});
        for (uint32_t h = 0; lay && m->asset && h < lay->hardpoints && h < lay->attach_model.size(); ++h) {
            if (lay->attach_model[h].empty() || !s.vis.attachment_visible(h)) continue;
            if (o.flags & kSnapStealthMeshes) {  // R5 stealth: the hardpoint's model is hidden with its mesh (ABILITY_VISUALS 1.3)
                ++st.stealth_hardpoints_hidden;
                continue;
            }
            const GpuModel* am = models.named_model(lay->attach_model[h]);
            if (!am) continue;
            Instance at = in;
            at.model = am;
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
            const auto attached = attachment_pose(*am, *lay, h, o.hardpoint_first, current.hardpoint_turret,
                                                  at.bone_world, s.attach_turret[h]);
            at.bone_world = attached.bones;
            st.turrets_posed += attached.turret;
            at.mesh_hidden = attachment_mask(*am, h, muzzles, s.attach_masks[h], st.muzzle_meshes);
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
