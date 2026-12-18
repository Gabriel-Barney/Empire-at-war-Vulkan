// host side of the tactical world pick (HUD_GAPS §2.2) and #1916 (07) displayed-pose picking (PublishedPickView).
#include "alamo/game/world_pick.hpp"
#include "alamo/objects/game_object_types.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <unordered_map>

#include "alamo/core/ascii.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/sim/game_modes.hpp"
#include "alamo/tactical/movement/space_avoid.hpp"

namespace alamo::game {

namespace mv = tactical::movement;

namespace {

bool ray_aabb(const tactical::Ray& ray, const Vec3& center, const Vec3& half, float& t_out) {
    float tmin = 0.0f;
    float tmax = ray.max_t;
    const float o[3] = {ray.origin.x, ray.origin.y, ray.origin.z};
    const float d[3] = {ray.dir.x, ray.dir.y, ray.dir.z};
    const float lo[3] = {center.x - half.x, center.y - half.y, center.z - half.z};
    const float hi[3] = {center.x + half.x, center.y + half.y, center.z + half.z};
    for (int i = 0; i < 3; ++i) {
        if (std::fabs(d[i]) < 1e-8f) {
            if (o[i] < lo[i] || o[i] > hi[i]) return false;
        } else {
            float inv = 1.0f / d[i];
            float t1 = (lo[i] - o[i]) * inv;
            float t2 = (hi[i] - o[i]) * inv;
            if (t1 > t2) std::swap(t1, t2);
            tmin = std::max(tmin, t1);
            tmax = std::min(tmax, t2);
            if (tmin > tmax) return false;
        }
    }
    t_out = tmin;
    return true;
}

bool category_contains(std::string_view mask, std::string_view token) {
    size_t i = 0;
    while (i < mask.size()) {
        while (i < mask.size() && (mask[i] == ' ' || mask[i] == '\t' || mask[i] == '|' || mask[i] == ',')) ++i;
        const size_t start = i;
        while (i < mask.size() && mask[i] != ' ' && mask[i] != '\t' && mask[i] != '|' && mask[i] != ',') ++i;
        if (i > start && ascii_iequals(mask.substr(start, i - start), token)) return true;
    }
    return false;
}

const DisplayedPose* find_pose(std::span<const DisplayedPose> poses, uint32_t id) {
    for (const DisplayedPose& p : poses)
        if (p.id == id) return &p;
    return nullptr;
}

}  // namespace

const PublishedPickObject* PublishedPickView::find(uint32_t id) const {
    const auto it = std::lower_bound(objects.begin(), objects.end(), id,
                                     [](const PublishedPickObject& o, uint32_t key) { return o.id < key; });
    return (it != objects.end() && it->id == id) ? &*it : nullptr;
}

bool PublishedPickView::is_enemy(int32_t player) const {
    return std::binary_search(hostile_players.begin(), hostile_players.end(), player);
}

bool PublishedPickView::pickable_target(const PublishedPickObject& o) const {
    if (!o.alive || !o.active || o.contained || o.script_hidden || o.is_corpse || o.is_death_clone) return false;
    // Hidden/stealthed enemy objects are not pickable targets.
    if (o.enemy_to_local && (o.fog_hidden || o.stealthed)) return false;
    return true;
}

bool PublishedPickView::selectable_by_local(const PublishedPickObject& o) const {
    if (!pickable_target(o)) return false;
    if (local_player < 0 || o.owner != local_player) return false;
    return o.selectable && !o.not_really_selectable;
}

void PublishedPickView::squad_members(uint32_t id, std::vector<uint32_t>& out) const {
    const PublishedPickObject* obj = find(id);
    if (!obj || obj->squad_container == objects::kNoObjectId) return;
    const objects::ObjectId container = obj->squad_container;
    for (const PublishedPickObject& other : objects)
        if (other.alive && other.squad_container == container) out.push_back(other.id);
    if (!out.empty() && std::find(out.begin(), out.end(), id) == out.end()) out.push_back(id);
}

std::span<const uint32_t> PublishedPickView::control_group(uint8_t slot) const {
    return slot < control_groups.size() ? std::span<const uint32_t>(control_groups[slot]) : std::span<const uint32_t>();
}

size_t PublishedPickView::retained_bytes() const {
    size_t n = sizeof(PublishedPickView) + hostile_players.size() * sizeof(int32_t) +
               objects.size() * sizeof(PublishedPickObject);
    for (const auto& g : control_groups) n += g.size() * sizeof(uint32_t);
    return n;
}

std::vector<float> mouse_sphere_radii(const objects::GameObjectTypes& types) {
    std::vector<float> r(types.size(), 0.0f);
    for (objects::TypeIndex t = 0; t < types.size(); ++t) {
        const float v = types.get_float(t, "Mouse_Collide_Override_Sphere_Radius");
        r[t] = (v > 0.0f && std::isfinite(v)) ? v : 0.0f;
    }
    return r;
}

PublishedPickView capture_pick_view(const sim::TacticalMode& mode, const sim::BattleReadView* battle,
                                    const objects::GameObjectTypes& types, std::span<const float> radii,
                                    int32_t local_player,
                                    const std::function<bool(objects::ObjectId)>& script_hidden,
                                    uint64_t tick, uint64_t generation, uint64_t mode_instance,
                                    const std::array<std::vector<uint32_t>, 10>* control_groups) {
    PublishedPickView out;
    out.tick = tick;
    out.generation = generation;
    out.mode_instance = mode_instance;
    out.local_player = local_player;
    out.space = battle ? battle->is_space() : (mode.kind() == objects::ModeKind::Space);
    out.fleet_groups_enabled = battle && battle->fleet_groups_enabled();
    if (control_groups) {
        for (size_t i = 0; i < out.control_groups.size(); ++i) {
            out.control_groups[i] = (*control_groups)[i];
            std::sort(out.control_groups[i].begin(), out.control_groups[i].end());
        }
    }

    const objects::ObjectStore& st = mode.primary();
    const tactical::SpatialTree& all_tree = mode.trees().all();
    const std::span<const objects::ObjectHandle> all = st.all_objects();
    out.objects.reserve(all.size());

    // Precompute fleet group centroids for pure formation offsets.
    struct CentroidAccum {
        double x = 0.0, y = 0.0;
        uint32_t n = 0;
        bool locked = false;
    };
    std::unordered_map<uint32_t, CentroidAccum> group_centroids;
    if (battle && out.fleet_groups_enabled) {
        for (const sim::FleetGroup& g : battle->fleet_groups()) {
            CentroidAccum acc;
            acc.locked = g.locked;
            for (const sim::FleetMember& m : g.members) {
                const objects::ObjectHandle mh = st.find(m.id);
                if (!st.alive(mh)) continue;
                const Vec3 p = st.position(mh);
                acc.x += p.x;
                acc.y += p.y;
                ++acc.n;
            }
            if (acc.n > 0) {
                acc.x /= static_cast<double>(acc.n);
                acc.y /= static_cast<double>(acc.n);
            }
            group_centroids.emplace(static_cast<uint32_t>(g.id), acc);
        }
    }

    std::set<int32_t> seen_players;
    for (const objects::ObjectHandle h : all) {
        if (!st.exists(h)) continue;
        const objects::ObjectId oid = st.id(h);
        const uint32_t id = static_cast<uint32_t>(oid);
        const objects::TypeIndex ty = st.type(h);

        PublishedPickObject po;
        po.id = id;
        po.handle = h.value;
        po.type = ty;
        po.owner = st.owner(h);
        po.position = st.position(h);
        po.facing = st.facing(h);
        po.alive = st.alive(h);
        po.active = st.active(h);
        if (const tactical::Aabb* box = all_tree.bounds(id)) {
            po.half_extents = {0.5f * (box->max.x - box->min.x), 0.5f * (box->max.y - box->min.y),
                               0.5f * (box->max.z - box->min.z)};
        }
        if (ty < radii.size()) po.pick_radius = radii[ty];
        po.selectable = st.has_behavior(h, objects::beh::Selectable);
        po.is_death_clone = (st.flags(h) & objects::kFlagDeathClone) != 0;
        po.is_corpse = !po.alive;
        if (ty < types.size()) {
            po.not_really_selectable = types.get_bool(ty, "Not_Really_Selectable");
            const std::string_view cat = types.get_string(ty, "CategoryMask");
            po.is_structure = category_contains(cat, "Structure") || category_contains(cat, "SpaceStructure") ||
                              category_contains(cat, "LandStructure");
            po.is_hero = category_contains(cat, "LandHero") || category_contains(cat, "SpaceHero") ||
                         category_contains(cat, "Hero");
            po.has_hardpoints = !types.get_list(ty, "HardPoints").empty();
        }
        po.script_hidden = script_hidden && script_hidden(oid);

        if (po.owner >= 0) seen_players.insert(po.owner);
        if (battle) {
            if (local_player >= 0 && po.owner >= 0) {
                po.enemy_to_local = po.owner != local_player && battle->is_enemy(local_player, po.owner);
                po.ally_to_local = po.owner == local_player || !po.enemy_to_local;
            }
            po.contained = battle->contained_by(oid) != objects::kNoObjectId;
            if (local_player >= 0 && battle->has_fog()) po.fog_hidden = battle->fog_object_hidden(local_player, oid, false);
            po.stealthed = battle->ability_active(oid, tactical::abilities::kStealth);
            const objects::ObjectId team = battle->container_of(oid);
            if (team != objects::kNoObjectId && team != tactical::abilities::kNoObject) po.squad_container = team;
            if (out.fleet_groups_enabled) {
                if (const sim::FleetGroup* fg = battle->fleet_group_of(oid)) {
                    po.fleet_group_id = static_cast<uint32_t>(fg->id);
                    po.fleet_group_locked = fg->locked;
                    const auto cit = group_centroids.find(po.fleet_group_id);
                    if (cit != group_centroids.end() && cit->second.n > 0) {
                        po.formation_offset_x = po.position.x - static_cast<float>(cit->second.x);
                        po.formation_offset_y = po.position.y - static_cast<float>(cit->second.y);
                    }
                }
            }
        }
        out.objects.push_back(po);
    }

    std::sort(out.objects.begin(), out.objects.end(),
              [](const PublishedPickObject& a, const PublishedPickObject& b) { return a.id < b.id; });
    if (battle && local_player >= 0) {
        for (const int32_t p : seen_players)
            if (p != local_player && battle->is_enemy(local_player, p)) out.hostile_players.push_back(p);
    }
    return out;
}

std::optional<ui::PickHit> pick_displayed_world(
    const PublishedPickView& view, std::span<const DisplayedPose> displayed_poses, const ui::View& camera_view,
    const tactical::Ray& ray, uint32_t ignore,
    const std::function<ui::PreciseOutcome(const PublishedPickObject&, const Vec3& displayed_pos,
                                           const tactical::Ray&, float& t)>& precise) {
    (void)camera_view;
    std::optional<ui::PickHit> best;
    for (const PublishedPickObject& o : view.objects) {
        if (o.id == ignore || !view.pickable_target(o)) continue;
        Vec3 pos = o.position;
        if (const DisplayedPose* dp = find_pose(displayed_poses, o.id)) {
            if (!dp->visible) continue;
            pos = dp->position;
        }
        float hit_t = std::numeric_limits<float>::infinity();
        bool hit = false;
        if (precise) {
            float pt = 0.0f;
            const ui::PreciseOutcome outcome = precise(o, pos, ray, pt);
            if (outcome == ui::PreciseOutcome::Hit) {
                hit = true;
                hit_t = pt;
            } else if (outcome == ui::PreciseOutcome::NotModelled) {
                float bt = 0.0f;
                if (ray_aabb(ray, pos, o.half_extents, bt)) {
                    hit = true;
                    hit_t = bt;
                }
            }
        } else {
            float bt = 0.0f;
            if (ray_aabb(ray, pos, o.half_extents, bt)) {
                hit = true;
                hit_t = bt;
            }
        }
        if (!hit && o.pick_radius > 0.0f) {
            float st = 0.0f;
            if (ui::ray_sphere(ray, {pos.x, pos.y, pos.z}, o.pick_radius, st)) {
                hit = true;
                hit_t = st;
            }
        }
        if (hit && (!best || hit_t < best->t || (hit_t == best->t && o.id < best->id))) {
            best = ui::PickHit{o.id, hit_t};
        }
    }
    return best;
}

std::vector<uint32_t> box_select_displayed(const PublishedPickView& view,
                                           std::span<const DisplayedPose> displayed_poses, const ui::View& camera_view,
                                           const ui::DragRect& rect) {
    const ui::PixelBounds b = ui::drag_select_bounds(rect);
    std::vector<uint32_t> out;
    for (const PublishedPickObject& o : view.objects) {
        if (!view.selectable_by_local(o)) continue;
        Vec3 pos = o.position;
        if (const DisplayedPose* dp = find_pose(displayed_poses, o.id)) {
            if (!dp->visible) continue;
            pos = dp->position;
        }
        float sx = 0.0f, sy = 0.0f;
        if (!ui::project(camera_view, {pos.x, pos.y, pos.z}, sx, sy)) continue;
        if (sx >= b.x0 && sx <= b.x1 && sy >= b.y0 && sy <= b.y1) {
            out.push_back(o.id);
            view.squad_members(o.id, out);
        }
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

ui::WorldPickTests displayed_pick_tests(std::shared_ptr<const PublishedPickView> pv, std::span<const DisplayedPose> displayed_poses,
                                        const sim::TacticalMode* precise_mode) {
    if (!pv) return {};
    ui::WorldPickTests t;
    std::unordered_map<uint32_t, DisplayedPose> pose_map;
    pose_map.reserve(displayed_poses.size());
    for (const DisplayedPose& p : displayed_poses) pose_map.emplace(p.id, p);

    t.precise = [pv, pose_map, precise_mode](uint32_t id, const tactical::Ray& ray, float& out) {
        const PublishedPickObject* po = pv->find(id);
        if (!po) return ui::PreciseOutcome::NotModelled;
        Vec3 pos = po->position;
        if (const auto it = pose_map.find(id); it != pose_map.end()) pos = it->second.position;
        if (precise_mode) {
            const objects::ObjectStore& st = precise_mode->primary();
            const objects::ObjectHandle h = st.find(static_cast<objects::ObjectId>(id));
            mv::AvoidObstacle o;
            if (st.exists(h) && precise_mode->obstacle_of(h, o, false)) {
                // Shift obstacle center from capture pose to displayed interpolated pose!
                const Vec3 delta{pos.x - po->position.x, pos.y - po->position.y, pos.z - po->position.z};
                const tactical::Ray shifted{{ray.origin.x - delta.x, ray.origin.y - delta.y, ray.origin.z - delta.z},
                                            ray.dir, ray.max_t};
                const tactical::Vec3 e = shifted.origin + shifted.dir * shifted.max_t;
                const mv::F3 a{shifted.origin.x, shifted.origin.y, shifted.origin.z}, b{e.x, e.y, e.z};
                mv::AvoidSegmentHit hit;
                if (!mv::avoid_precise_segment(o, a, b, 1u, 0u, hit)) return ui::PreciseOutcome::Miss;
                out = hit.t * ray.max_t;
                return ui::PreciseOutcome::Hit;
            }
        }
        return ray_aabb(ray, pos, po->half_extents, out) ? ui::PreciseOutcome::Hit : ui::PreciseOutcome::Miss;
    };
    t.sphere = [pv, pose_map](uint32_t id, tactical::Vec3& centre) {
        const PublishedPickObject* po = pv->find(id);
        if (!po || !(po->pick_radius > 0.0f)) return 0.0f;
        Vec3 pos = po->position;
        if (const auto it = pose_map.find(id); it != pose_map.end()) pos = it->second.position;
        centre = {pos.x, pos.y, pos.z};
        return po->pick_radius;
    };
    t.skip = [pv, pose_map](uint32_t id) {
        const PublishedPickObject* po = pv->find(id);
        if (!po) return false;
        if (const auto it = pose_map.find(id); it != pose_map.end() && !it->second.visible) return true;
        return !pv->pickable_target(*po);
    };
    return t;
}

ui::WorldPickTests displayed_pick_tests(const PublishedPickView& view, std::span<const DisplayedPose> displayed_poses,
                                        const sim::TacticalMode* precise_mode) {
    return displayed_pick_tests(std::make_shared<const PublishedPickView>(view), displayed_poses, precise_mode);
}

ui::WorldPickTests tactical_pick_tests(const sim::TacticalMode& mode, const sim::TacticalBattle* battle,
                                       std::span<const float> radii, std::function<bool(objects::ObjectId)> script_hidden) {
    ui::WorldPickTests t;
    const sim::TacticalMode* tm = &mode;
    t.precise = [tm](uint32_t id, const tactical::Ray& ray, float& out) {
        const objects::ObjectStore& st = tm->primary();
        const objects::ObjectHandle h = st.find(static_cast<objects::ObjectId>(id));
        if (!st.exists(h)) return ui::PreciseOutcome::NotModelled;
        mv::AvoidObstacle o;
        if (!tm->obstacle_of(h, o, false)) return ui::PreciseOutcome::NotModelled;  // const read: no cache fill
        const tactical::Vec3 e = ray.origin + ray.dir * ray.max_t;
        const mv::F3 a{ray.origin.x, ray.origin.y, ray.origin.z}, b{e.x, e.y, e.z};
        mv::AvoidSegmentHit hit;
        // [port] query mask 1 (hull meshes); a shielded type's SHIELD mesh gets mask 0 here (never part of the pick).
        if (!mv::avoid_precise_segment(o, a, b, 1u, 0u, hit)) return ui::PreciseOutcome::Miss;
        out = hit.t * ray.max_t;
        return ui::PreciseOutcome::Hit;
    };
    t.sphere = [tm, radii](uint32_t id, tactical::Vec3& centre) {
        const objects::ObjectStore& st = tm->primary();
        const objects::ObjectHandle h = st.find(static_cast<objects::ObjectId>(id));
        if (!st.exists(h)) return 0.0f;
        const objects::TypeIndex ty = st.type(h);
        if (ty >= radii.size() || !(radii[ty] > 0.0f)) return 0.0f;
        const auto p = st.position(h);
        centre = {p.x, p.y, p.z};
        return radii[ty];
    };
    if (battle || script_hidden) {
        t.skip = [battle, hidden = std::move(script_hidden)](uint32_t id) {
            const auto oid = static_cast<objects::ObjectId>(id);
            if (battle && sim::LiveBattleReadView(*battle).contained_by(oid) != objects::kNoObjectId) return true;
            return hidden && hidden(oid);  // Lua Hide(true)
        };
    }
    return t;
}

}  // namespace alamo::game
