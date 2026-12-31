// host side of the tactical world pick (HUD_GAPS §2.2) and #1916 (07) displayed-pose picking (PublishedPickView).
#include "alamo/game/world_pick.hpp"
#include "alamo/objects/game_object_types.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <unordered_map>

#include "alamo/core/ascii.hpp"
#include "alamo/game/hud_feeds.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/sim/game_modes.hpp"
#include "alamo/sim/sim_host.hpp"
#include "alamo/tactical/abilities/ability_types.hpp"
#include "alamo/tactical/movement/passability.hpp"
#include "alamo/tactical/movement/space_avoid.hpp"
#include "alamo/tactical/movement/unit_params.hpp"
#include "alamo/terrain/ted.hpp"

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

bool PublishedPickView::sw_can_target(uint32_t weapon, uint32_t target) const {
    const auto* object = find(target);
    return weapon != 0 && object && object->special_weapon_source == weapon;
}

bool PublishedPickView::pickable_target(const PublishedPickObject& o) const {
    if (!o.alive || !o.active || o.contained || o.script_hidden || o.marker || o.is_corpse || o.is_death_clone) return false;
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

std::vector<uint32_t> PublishedPickView::select_all_ids() const {
    std::vector<uint32_t> ids;
    for (const PublishedPickObject& o : objects) {
        if (!o.alive || o.owner != local_player || o.contained) continue;
        const PublishedPickObject* unit = o.squad_container == objects::kNoObjectId ? &o : find(static_cast<uint32_t>(o.squad_container));
        if (unit && unit->select_all) ids.push_back(o.id);
    }
    return ids;
}

std::optional<std::vector<uint32_t>> predicted_selection(const commands::EventData& ev, const PublishedPickView* view,
                                                         const SelectionReconciler& local) {
    if (ev.type() == commands::EventType::Select) return ev.ids("ids");
    if (!view) return std::nullopt;
    if (ev.type() == commands::EventType::SelectAll) return view->select_all_ids();
    if (ev.type() != commands::EventType::ControlGroup || ev.u("assign") != 0) return std::nullopt;
    const auto slot = static_cast<uint8_t>(ev.u("group") % 10u);
    const std::vector<uint32_t>* fresh = local.local_group(slot);
    std::vector<uint32_t> ids;
    for (const uint32_t id : fresh ? std::span<const uint32_t>(*fresh) : view->control_group(slot))
        if (const PublishedPickObject* o = view->find(id); o && o->alive && o->owner == view->local_player) ids.push_back(id);
    return ids;
}

bool PublishedPickView::can_garrison(uint32_t unit, uint32_t holder) const {
    const uint64_t key = (static_cast<uint64_t>(unit) << 32) | static_cast<uint64_t>(holder);
    return std::binary_search(land_targeting.garrison_pairs.begin(), land_targeting.garrison_pairs.end(), key);
}

bool PublishedPickView::setup_drop_clear(uint32_t unit, float x, float y) const {
    if (space) return true;
    if (!std::isfinite(x) || !std::isfinite(y)) return false;
    const PublishedPickObject* po = find(unit);
    if (!po || !po->alive) return true;
    const sim::DropBox slot{x, y, po->drop_half_x, po->drop_half_y, 0.0f};
    for (const PublishedDropBlocker& b : land_targeting.drop_blockers) {
        if (b.id == unit) continue;
        if (sim::drop_boxes_overlap(slot, b.box)) return false;
    }
    return true;
}

bool PublishedPickView::bombardment_target_valid(Vec3 target, const std::function<bool(float, float)>& fog_visible) const {
    if (fog_visible && !fog_visible(target.x, target.y)) return false;
    for (const PublishedCircleObstacle& sh : land_targeting.base_shields) {
        const float dx = target.x - sh.center.x;
        const float dy = target.y - sh.center.y;
        const float dz = target.z - sh.center.z;
        if (sh.radius > 0.0f && dx * dx + dy * dy + dz * dz < sh.radius * sh.radius) return false;
    }
    return true;
}

bool PublishedPickView::bombing_run_target_valid(Vec3 target, const std::function<bool(float, float)>& fog_visible) const {
    if (!bombardment_target_valid(target, fog_visible)) return false;
    for (const PublishedCircleObstacle& pr : land_targeting.bombing_preventions) {
        const float dx = target.x - pr.center.x;
        const float dy = target.y - pr.center.y;
        const float dz = target.z - pr.center.z;
        if (pr.radius > 0.0f && dx * dx + dy * dy + dz * dz <= pr.radius * pr.radius) return false;
    }
    return true;
}

commands::RejectReason PublishedPickView::reinforce_block(objects::ObjectId galactic_id) const {
    const PublishedReserveInfo* r = find_reserve(galactic_id);
    return r ? r->block_reason : commands::RejectReason::InvalidUnit;
}

const PublishedReserveInfo* PublishedPickView::find_reserve(objects::ObjectId galactic_id) const {
    for (const PublishedReserveInfo& r : land_targeting.reserves)
        if (r.galactic_id == galactic_id) return &r;
    return nullptr;
}

bool PublishedPickView::land_drop_valid(objects::ObjectId galactic_id, float x, float y,
                                        const std::function<bool(float, float)>& fog_visible,
                                        const std::function<bool(float, float, uint32_t)>& passable_at) const {
    if (!std::isfinite(x) || !std::isfinite(y)) return false;
    const PublishedReserveInfo* r = find_reserve(galactic_id);
    if (!r) return false;
    // [port] A space drop's map bounds and occupancy sweep are left to the simulation, which can still refuse the order.
    if (space) {
        const auto prevents = [&](const sim::LandDropRadiusObject& o) {  // sim::space_drop_prevented
            const float dx = x - o.x, dy = y - o.y;
            return !o.allied && o.prevention > 0.0f && dx * dx + dy * dy < o.prevention * o.prevention;
        };
        return (!fog_visible || fog_visible(x, y)) && std::none_of(land_targeting.drop_radii.begin(), land_targeting.drop_radii.end(), prevents);
    }
    const float yaw = land_targeting.player_drop_yaw;
    const sim::LandDropLayout lay = sim::land_drop_layout(r->shape, x, y, yaw);
    if (!lay.ok) return false;
    for (size_t i = 0; i < lay.slots.size(); ++i) {
        const sim::LandDropSlot& s = lay.slots[i];
        if (land_targeting.has_playable_box &&
            (s.x < land_targeting.playable_min_x || s.x > land_targeting.playable_max_x ||
             s.y < land_targeting.playable_min_y || s.y > land_targeting.playable_max_y))
            return false;
        const uint32_t mask = i < r->member_movement_masks.size() ? r->member_movement_masks[i] : mv::kPassClear;
        if (passable_at && !passable_at(s.x, s.y, mask)) return false;
        if (fog_visible && !fog_visible(s.x, s.y)) return false;
    }
    const sim::DropBox formation{x, y, lay.half_x, lay.half_y, yaw};
    for (const PublishedDropBlocker& b : land_targeting.drop_blockers) {
        if (!sim::drop_boxes_overlap(formation, b.box)) continue;
        for (const sim::LandDropSlot& s : lay.slots)
            if (sim::drop_boxes_overlap(sim::DropBox{s.x, s.y, s.hx, s.hy, s.yaw_deg}, b.box)) return false;
    }
    for (const sim::LandDropSlot& s : lay.slots)
        if (!sim::land_drop_radius_ok(s.x, s.y, land_targeting.drop_radii, land_targeting.use_reinforcement_points)) return false;
    return true;
}

std::optional<std::pair<float, float>> PublishedPickView::ability_radii(uint32_t unit, uint8_t ability_type) const {
    for (const PublishedAbilityRadii& r : land_targeting.ability_radii)
        if (r.unit_id == unit && r.ability_type == ability_type) return std::make_pair(r.effective, r.decal);
    return std::nullopt;
}

void read_reticle_hardpoints(const sim::BattleReadView& battle, uint32_t ship, int32_t local_player, std::vector<ReticleHardpoint>& out) {
    const auto id = static_cast<sim::BattleReadView::ObjectId>(ship);
    const uint32_t n = battle.hardpoint_count(id);
    if (n == 0) return;
    const int32_t owner = battle.combat_owner(id);
    const bool enemy = owner != local_player && battle.is_enemy(local_player, owner);
    const tactical::combat::CombatData& cd = battle.combat_data();
    const uint32_t desc = battle.combat_desc_index(id);
    for (uint32_t hp = 0; hp < n; ++hp) {
        if (!battle.hardpoint_targetable(id, hp)) continue;  // destroyed or not Is_Targetable (§1.2)
        const bool disabled = battle.hardpoint_disabled(id, hp);  // legacy docs/re/HARDPOINT_DISABLED.md: grey / Friendly_Disabled
        if (enemy && disabled) continue;                          // §1.2: no reticle for an enemy ship's disabled hard point
        ReticleHardpoint p{ship, hp};
        if (desc < cd.units.size() && hp < cd.units[desc].hardpoints.size() && cd.units[desc].hardpoints[hp] < cd.hardpoints.size())
            p.offset = cd.hardpoints[cd.units[desc].hardpoints[hp]].attach_offset;
        const float max = battle.hardpoint_max(id, hp);
        p.health = max > 0.0f ? std::clamp(battle.hardpoint_health(id, hp) / max, 0.0f, 1.0f) : 1.0f;
        p.kind = static_cast<uint8_t>(battle.hardpoint_kind(id, hp));
        p.disabled = disabled;
        p.repairing = !enemy && battle.hardpoint_repaired_by(id, hp, local_player);  // §1.3 blink
        out.push_back(p);
    }
}

std::span<const ReticleHardpoint> PublishedPickView::hardpoints_of(uint32_t ship) const {
    const auto [first, last] = std::ranges::equal_range(hardpoints, ship, {}, &ReticleHardpoint::ship);
    return {first, last};
}

size_t PublishedPickView::retained_bytes() const {
    size_t n = sizeof(PublishedPickView) + hostile_players.size() * sizeof(int32_t) +
               objects.size() * sizeof(PublishedPickObject) + hardpoints.size() * sizeof(ReticleHardpoint) +
               land_targeting.reserves.size() * sizeof(PublishedReserveInfo) +
               land_targeting.base_shields.size() * sizeof(PublishedCircleObstacle) +
               land_targeting.bombing_preventions.size() * sizeof(PublishedCircleObstacle) +
               land_targeting.drop_radii.size() * sizeof(sim::LandDropRadiusObject) +
               land_targeting.drop_blockers.size() * sizeof(PublishedDropBlocker) +
               land_targeting.ability_radii.size() * sizeof(PublishedAbilityRadii) +
               land_targeting.garrison_pairs.size() * sizeof(uint64_t);
    for (const PublishedReserveInfo& r : land_targeting.reserves) {
        n += r.shape.members.size() * sizeof(uint32_t) + r.shape.hx.size() * sizeof(float) +
             r.shape.hy.size() * sizeof(float) + r.member_movement_masks.size() * sizeof(uint32_t);
    }
    for (const auto& g : control_groups) n += g.size() * sizeof(uint32_t);
    return n;
}

std::vector<MouseSphere> mouse_spheres(const objects::GameObjectTypes& types) {
    std::vector<MouseSphere> r(types.size());
    for (objects::TypeIndex t = 0; t < types.size(); ++t) {
        const float v = types.get_float(t, "Mouse_Collide_Override_Sphere_Radius");
        if (v > 0.0f && std::isfinite(v)) r[t] = {v, types.get(t, objects::tags::Ranged_Target_Z_Adjust)};
    }
    return r;
}

PublishedPickView capture_pick_view(const sim::TacticalMode& mode, const sim::BattleReadView* battle,
                                    const objects::GameObjectTypes& types, std::span<const MouseSphere> spheres,
                                    int32_t local_player,
                                    const std::function<bool(objects::ObjectId)>& script_hidden,
                                    uint64_t tick, uint64_t generation, uint64_t mode_instance,
                                    const std::array<std::vector<uint32_t>, 10>* control_groups, uint32_t space_weapon) {
    PublishedPickView out;
    out.tick = tick;
    out.generation = generation;
    out.mode_instance = mode_instance;
    out.local_player = local_player;
    out.space = battle ? battle->is_space() : (mode.kind() == objects::ModeKind::Space);
    out.fleet_groups_enabled = battle && battle->fleet_groups_enabled();
    out.fog_setup_phase = battle && battle->fog_setup_phase();
    out.special_weapons_allowed = battle && local_player >= 0 && battle->special_weapons_allowed(local_player);
    if (battle && local_player >= 0) {
        PublishedLandTargeting& lt = out.land_targeting;
        if (!out.space) {
            lt.bombing_run_available = battle->bombing_run_available(local_player);
            lt.bombing_run_bomber_type = battle->bombing_run_bomber_type(local_player);
            lt.bombardment_shown = battle->bombardment_shown(local_player);
            lt.bombardment_ship_type = battle->bombardment_ship_type(local_player);
            lt.player_drop_yaw = battle->player_drop_yaw(local_player);
            float mn[2] = {}, mx[2] = {};
            if (battle->map().playable_box(mn, mx)) {
                lt.has_playable_box = true;
                lt.playable_min_x = mn[0];
                lt.playable_min_y = mn[1];
                lt.playable_max_x = mx[0];
                lt.playable_max_y = mx[1];
            }
            lt.use_reinforcement_points = battle->use_reinforcement_points();
        } else {
            lt.player_drop_yaw = battle->space_drop_facing_deg(local_player);
        }
        const mv::MovementClassTable mv_classes;
        for (const sim::BattleReadView::Reserve& r : battle->reserves(local_player)) {
            PublishedReserveInfo info;
            info.galactic_id = r.galactic_id;
            info.type = r.type;
            info.block_reason = battle->reinforce_block(local_player, r.galactic_id);
            if (!out.space) {
                info.shape = battle->land_drop_shape(r.type);
                info.member_movement_masks.reserve(info.shape.members.size());
                for (const uint32_t mt : info.shape.members) {
                    const uint32_t mask = mt < types.size() ? mv_classes.mask(mv::unit_desc_from_type(types, mt).movement_class)
                                                            : mv::kPassClear;
                    info.member_movement_masks.push_back(mask);
                }
            }
            lt.reserves.push_back(std::move(info));
        }
        if (!out.space || !lt.reserves.empty()) lt.drop_radii = battle->land_drop_radius_objects(mode.primary(), local_player);
    }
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
    std::vector<objects::ObjectId> local_units;
    std::vector<objects::ObjectId> garrison_candidates;
    static const objects::BehaviorTypeId kBaseShield = objects::behavior_type_id("BASE_SHIELD");
    static const objects::BehaviorTypeId kGarrisonUnit = objects::behavior_type_id("GARRISON_UNIT");
    static const objects::BehaviorTypeId kGarrisonStruct = objects::behavior_type_id("GARRISON_STRUCTURE");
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
        if (ty < spheres.size()) po.sphere = spheres[ty];
        if (mv::AvoidObstacle o; mode.obstacle_of(h, o, false)) {
            po.model = mode.model_ref(ty, false).model;
            po.scale = o.scale;
            po.skip_shield = o.skip_shield;
        }
        po.selectable = st.has_behavior(h, objects::beh::Selectable);
        po.select_all = po.owner == local_player && sim::SimHost::select_all_candidate(st, h);
        po.is_death_clone = (st.flags(h) & objects::kFlagDeathClone) != 0;
        po.is_corpse = !po.alive;
        if (ty < types.size()) {
            po.marker = types.get(ty, objects::tags::Is_Marker);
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
            po.stealthed = battle->is_stealthed(oid, battle->frame());  // 0x39b140: any cloak, but not one just detected
            const objects::ObjectId team = battle->container_of(oid);
            if (team != objects::kNoObjectId && team != tactical::abilities::kNoObject) po.squad_container = team;
            po.has_movement = battle->has_movement(oid);
            if (po.has_movement) po.movement_mask = battle->movement_mask(oid);
            if (space_weapon && out.pickable_target(po) &&
                battle->sw_can_target(mode, static_cast<objects::ObjectId>(space_weapon), oid))
                po.special_weapon_source = space_weapon;
            po.can_repair_hardpoints = battle->can_repair_hardpoints(oid);
            if (local_player >= 0 && po.alive) {
                if (const auto refund = battle->sell_refund(st, static_cast<uint8_t>(local_player), oid)) {
                    po.sellable = true;
                    po.sell_refund = *refund;
                }
            }
            if (!out.space) {
                battle->drop_half_extents(ty, po.drop_half_x, po.drop_half_y);
                sim::DropBox xb;
                if (battle->land_drop_blocker(st, h, true, xb)) out.land_targeting.drop_blockers.push_back({id, xb});
                if (po.active && kBaseShield != objects::kNoBehavior && st.has_behavior(h, kBaseShield)) {
                    if (!battle->has_combat_unit(oid) || battle->base_shield_on(oid)) {
                        const float sr = ty < types.size() ? types.get_float(ty, "Base_Shield_Radius") : 0.0f;
                        if (sr > 0.0f) out.land_targeting.base_shields.push_back({po.position, sr});
                    }
                }
                if (po.active && local_player >= 0 && po.owner != local_player && ty < types.size()) {
                    const float br = types.get_float(ty, "Bombing_Run_Prevention_Radius");
                    if (br > 0.0f) out.land_targeting.bombing_preventions.push_back({po.position, br});
                }
                if (po.alive && ((kGarrisonUnit != objects::kNoBehavior && st.has_behavior(h, kGarrisonUnit)) ||
                                 (kGarrisonStruct != objects::kNoBehavior && st.has_behavior(h, kGarrisonStruct)))) {
                    po.garrison_holder = true;
                    garrison_candidates.push_back(oid);
                }
                if (local_player >= 0 && po.alive && po.owner == local_player) {
                    local_units.push_back(oid);
                    for (uint8_t ab = 1; ab <= tactical::abilities::kMaxAbilityType; ++ab) {
                        if (!battle->has_ability(oid, ab)) continue;
                        po.has_abilities = true;
                        if (ability_shows_rings(ab)) {
                            if (const auto rad = battle->ability_radii(oid, ab))
                                out.land_targeting.ability_radii.push_back({id, ab, rad->effective, rad->decal});
                        }
                    }
                }
            }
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
    if (battle && out.space)
        for (const PublishedPickObject& o : out.objects)
            if (o.alive && !o.fog_hidden && (!o.stealthed || !o.enemy_to_local)) read_reticle_hardpoints(*battle, o.id, local_player, out.hardpoints);
    if (battle && !out.space && !local_units.empty() && !garrison_candidates.empty()) {
        for (const objects::ObjectId u : local_units) {
            bool any_holder = false;
            for (const objects::ObjectId holder : garrison_candidates) {
                if (u == holder) continue;
                if (battle->can_garrison(u, holder)) {
                    out.land_targeting.garrison_pairs.push_back(
                        (static_cast<uint64_t>(static_cast<uint32_t>(u)) << 32) | static_cast<uint32_t>(holder));
                    any_holder = true;
                }
            }
            if (any_holder) {
                if (const auto it = std::lower_bound(out.objects.begin(), out.objects.end(), static_cast<uint32_t>(u),
                                                     [](const PublishedPickObject& o, uint32_t key) { return o.id < key; });
                    it != out.objects.end() && it->id == static_cast<uint32_t>(u)) {
                    it->can_be_garrisoned = true;
                }
            }
        }
        std::sort(out.land_targeting.garrison_pairs.begin(), out.land_targeting.garrison_pairs.end());
    }
    if (battle && local_player >= 0) {
        for (const int32_t p : seen_players)
            if (p != local_player && battle->is_enemy(local_player, p)) out.hostile_players.push_back(p);
    }
    return out;
}

namespace {

// 0x38f900: the mesh at `o` against the ray. [port] query mask 1 (hull meshes); a shielded type's SHIELD mesh gets mask 0
// (never part of the pick).
ui::PreciseOutcome pick_mesh(const mv::AvoidObstacle& o, const tactical::Ray& ray, float& t) {
    const tactical::Vec3 e = ray.origin + ray.dir * ray.max_t;
    mv::AvoidSegmentHit hit;
    if (!mv::avoid_precise_segment(o, {ray.origin.x, ray.origin.y, ray.origin.z}, {e.x, e.y, e.z}, 1u, 0u, hit)) return ui::PreciseOutcome::Miss;
    t = hit.t * ray.max_t;
    return ui::PreciseOutcome::Hit;
}

DisplayedPose capture_pose(const PublishedPickObject& o) { return {o.id, o.position, std::atan2(o.facing.y, o.facing.x), true}; }

ui::PreciseOutcome pick_published_mesh(const PublishedPickObject& o, const DisplayedPose& pose, const tactical::Ray& ray, float& t) {
    if (!o.model) return ray_aabb(ray, pose.position, o.half_extents, t) ? ui::PreciseOutcome::Hit : ui::PreciseOutcome::Miss;
    mv::AvoidObstacle at;
    at.pos = {pose.position.x, pose.position.y, pose.position.z};
    at.facing = {std::cos(pose.yaw), std::sin(pose.yaw)};
    at.scale = o.scale;
    at.model = o.model.get();
    at.skip_shield = o.skip_shield;
    return pick_mesh(at, ray, t);
}

float pick_sphere(const MouseSphere& s, const Vec3& position, tactical::Vec3& centre) {
    centre = {position.x, position.y, position.z + s.raise};
    return s.radius;
}

}  // namespace

std::optional<ui::PickHit> pick_displayed_world(const PublishedPickView& view, std::span<const DisplayedPose> displayed_poses,
                                                const ui::View& camera_view, const tactical::Ray& ray,
                                                const std::function<bool(const PublishedPickObject&)>& skip) {
    (void)camera_view;
    std::optional<ui::PickHit> best;
    for (const PublishedPickObject& o : view.objects) {
        if (!view.pickable_target(o) || (skip && skip(o))) continue;
        const DisplayedPose* shown = find_pose(displayed_poses, o.id);
        if (shown && !shown->visible) continue;
        const DisplayedPose pose = shown ? *shown : capture_pose(o);
        float t = 0.0f;
        bool hit = pick_published_mesh(o, pose, ray, t) == ui::PreciseOutcome::Hit;
        if (tactical::Vec3 centre; !hit && o.sphere.radius > 0.0f) {
            const float radius = pick_sphere(o.sphere, pose.position, centre);
            hit = ui::ray_sphere(ray, centre, radius, t);
        }
        if (hit && (!best || t < best->t || (t == best->t && o.id < best->id))) best = ui::PickHit{o.id, t};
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

ui::WorldPickTests displayed_pick_tests(std::shared_ptr<const PublishedPickView> pv, std::span<const DisplayedPose> displayed_poses) {
    if (!pv) return {};
    ui::WorldPickTests t;
    std::unordered_map<uint32_t, DisplayedPose> pose_map;
    pose_map.reserve(displayed_poses.size());
    for (const DisplayedPose& p : displayed_poses) pose_map.emplace(p.id, p);
    const auto pose_of = [pose_map = std::make_shared<const std::unordered_map<uint32_t, DisplayedPose>>(std::move(pose_map))](
                             const PublishedPickObject& o) {
        const auto it = pose_map->find(o.id);
        return it != pose_map->end() ? it->second : capture_pose(o);
    };
    t.precise = [pv, pose_of](uint32_t id, const tactical::Ray& ray, float& out) {
        const PublishedPickObject* po = pv->find(id);
        return po ? pick_published_mesh(*po, pose_of(*po), ray, out) : ui::PreciseOutcome::NotModelled;
    };
    t.sphere = [pv, pose_of](uint32_t id, tactical::Vec3& centre) {
        const PublishedPickObject* po = pv->find(id);
        return po ? pick_sphere(po->sphere, pose_of(*po).position, centre) : 0.0f;
    };
    t.skip = [pv, pose_of](uint32_t id) {
        const PublishedPickObject* po = pv->find(id);
        return po && (!pose_of(*po).visible || !pv->pickable_target(*po));
    };
    return t;
}

ui::WorldPickTests tactical_pick_tests(const sim::TacticalMode& mode, std::shared_ptr<const sim::BattleReadView> battle,
                                       std::span<const MouseSphere> spheres, std::function<bool(objects::ObjectId)> script_hidden,
                                       int32_t local_player) {
    ui::WorldPickTests t;
    const sim::TacticalMode* tm = &mode;
    t.precise = [tm](uint32_t id, const tactical::Ray& ray, float& out) {
        const objects::ObjectStore& st = tm->primary();
        const objects::ObjectHandle h = st.find(static_cast<objects::ObjectId>(id));
        if (!st.exists(h)) return ui::PreciseOutcome::NotModelled;
        mv::AvoidObstacle o;
        if (!tm->obstacle_of(h, o, false)) return ui::PreciseOutcome::NotModelled;  // const read: no cache fill
        return pick_mesh(o, ray, out);
    };
    t.sphere = [tm, spheres](uint32_t id, tactical::Vec3& centre) {
        const objects::ObjectStore& st = tm->primary();
        const objects::ObjectHandle h = st.find(static_cast<objects::ObjectId>(id));
        if (!st.exists(h)) return 0.0f;
        const objects::TypeIndex ty = st.type(h);
        return ty < spheres.size() ? pick_sphere(spheres[ty], st.position(h), centre) : 0.0f;
    };
    t.skip = [tm, battle = std::move(battle), hidden = std::move(script_hidden), local_player](uint32_t id) {
        const auto oid = static_cast<objects::ObjectId>(id);
        if (hidden && hidden(oid)) return true;  // Lua Hide(true)
        const objects::ObjectStore& st = tm->primary();
        const objects::ObjectHandle h = st.find(oid);
        if (!st.exists(h)) return false;
        if (st.object_types().get(st.type(h), objects::tags::Is_Marker)) return true;
        if (!battle) return false;
        if (battle->contained_by(oid) != objects::kNoObjectId) return true;
        const int32_t owner = st.owner(h);
        if (local_player < 0 || owner < 0 || owner == local_player || !battle->is_enemy(local_player, owner)) return false;
        return (battle->has_fog() && battle->fog_object_hidden(local_player, oid, false)) || battle->is_stealthed(oid, battle->frame());
    };
    return t;
}

}  // namespace alamo::game
