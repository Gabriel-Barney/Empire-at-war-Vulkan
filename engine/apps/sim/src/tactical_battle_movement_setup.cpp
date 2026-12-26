#include "tactical_battle_internal.hpp"
#include "alamo/core/frames.hpp"

namespace alamo::sim {

// cu8j t02 (MOVEMENT §4.7.1 locomotor table): the active locomotor's vf +0x220 (admitted) and vf +0x238 (kind) by its
// behaviour token, the mode's behaviour list first (as locomotor_kind_from_type). Walk / Bike / LandTeamInfantry /
// LandTeamContainer: kind 1; SimpleSpace / Fighter / Flying / LandBomber: kind 2; JetPack: kind 1 [port: on the ground,
// as spawned]; Team: kind 2 when a member admits (-1 here); Starship / Fleet / Simple and no locomotor: not admitted.
std::string_view TacticalBattle::mv_locomotor_token(uint32_t type) const {
    const objects::GameObjectTypes& types = catalog_->types();
    if (type >= types.size()) return {};
    for (const objects::ListTag* tag : {space_ ? &objects::tags::SpaceBehavior : &objects::tags::LandBehavior, &objects::tags::Behavior}) {
        for (const std::string_view raw : types.get(type, *tag)) {
            const std::string_view t = ascii_trim(raw);
            constexpr std::string_view kSuffix = "LOCOMOTOR";  // any *_LOCOMOTOR token is the locomotor slot
            if (t.size() >= kSuffix.size() && ascii_iequals(t.substr(t.size() - kSuffix.size()), kSuffix)) return t;
        }
    }
    return {};
}

int8_t TacticalBattle::mv_adopt_kind(uint32_t type) {
    const objects::GameObjectTypes& types = catalog_->types();
    if (type >= types.size()) return 0;
    if (queries_.adopt_kind.size() < types.size()) queries_.adopt_kind.resize(types.size(), int8_t{0});
    if (queries_.adopt_kind[type] != 0) return static_cast<int8_t>(queries_.adopt_kind[type] - 1);
    int8_t k = 0;
    const std::string_view t = mv_locomotor_token(type);
    if (ascii_iequals(t, "WALK_LOCOMOTOR") || ascii_iequals(t, "BIKE_LOCOMOTOR") || ascii_iequals(t, "JETPACK_LOCOMOTOR") ||
        ascii_iequals(t, "LAND_TEAM_INFANTRY_LOCOMOTOR") || ascii_iequals(t, "LAND_TEAM_CONTAINER_LOCOMOTOR"))
        k = 1;
    else if (ascii_iequals(t, "SIMPLE_SPACE_LOCOMOTOR") || ascii_iequals(t, "FIGHTER_LOCOMOTOR") ||
             ascii_iequals(t, "FLYING_LOCOMOTOR") || ascii_iequals(t, "LANDBOMBER_LOCOMOTOR"))
        k = 2;
    else if (ascii_iequals(t, "TEAM_LOCOMOTOR"))
        k = -1;
    queries_.adopt_kind[type] = static_cast<int8_t>(k + 1);
    return k;
}

// cu8l t01 (CU8K_T02_T06_RE §1.2 / §1.5 / §4 rule 1): the locomotors whose behaviour init (vf9, run by the behaviour
// attach 0x38cb30 at creation) registers the object itself - a new coordinator holding a Move_To its own position:
// LandTeamContainer (0x5abac0) on land, SimpleSpace (0x625090) in space.
bool TacticalBattle::mv_self_registers(uint32_t type) const {
    const std::string_view t = mv_locomotor_token(type);
    return ascii_iequals(t, space_ ? std::string_view("SIMPLE_SPACE_LOCOMOTOR") : std::string_view("LAND_TEAM_CONTAINER_LOCOMOTOR"));
}

void TacticalBattle::mv_register_land_team(TacticalMode& mode, size_t ci, uint32_t object_type, std::span<const objects::ObjectId> members) {
    if (space_ || !movement_ || ci >= teams_.containers.size() || !mv_self_registers(object_type)) return;
    if (mv_squad_add(mode, ci, object_type)) {
        const mv::ObjectId self[] = {teams_.containers[ci].id};
        (void)movement_->hold_from_birth(self);
    } else {
        (void)movement_->hold_from_birth(members);
    }
}

bool TacticalBattle::mv_adopt(const TacticalMode& mode, objects::ObjectHandle h, SimRng& rng, bool leave) {
    if (!movement_) return false;
    const objects::ObjectStore& st = mode.primary();
    if (!st.alive(h)) return false;
    const objects::ObjectId id = st.id(h);
    if (const Unit* u = unit_by_id(id); u && u->container != kNoContainer) return false;  // a TEAM member: never
    int8_t kind = mv_adopt_kind(static_cast<uint32_t>(st.type(h)));
    if (kind < 0) {  // TEAM_LOCOMOTOR (0x6305a0): vf +0x220 = any member's, vf +0x238 = 2
        kind = 0;
        for (size_t ci = 0; ci < teams_.containers.size() && kind == 0; ++ci) {
            if (teams_.containers[ci].id != id) continue;
            for (const Unit& m : units_)
                if (m.container == ci && m.alive && !m.retreated && mv_adopt_kind(m.type) > 0) {
                    kind = 2;
                    break;
                }
        }
    }
    if (kind != (space_ ? 2 : 1)) return false;
    int32_t r = 0;
    if (!movement_->has_unit(id))
        // [port] an object outside the movement system (a TEAM container, an inert map object) keeps no coordinator record:
        // each adopt draws.
        r = mv::MovementSystem::formation_ctor_draw(rng);
    else if (!(leave ? movement_->stop_and_hold(id, rng, &r) : movement_->adopt(id, rng, &r)))
        return false;
    else if (movement_->view(id).locomotor != mv::LocomotorKind::Fighter)
        return true;
    // a first lock's adopt leaves the formation of an order that stands
    if (space_ && (leave || !movement_->fighter_formation(id))) fighter_hold(st, h, r);
    return true;
}

// cu8l t02 (CU8K_T02_T06_RE §3 "movement lock", rule 6; A1_READINGS §28.8): the first lock 0x3a8e50 (counter 0 -> 1). An
// object in a formation is split off (0x4f84e0: one draw; the adopt then finds it in a coordinator: no second draw [M]);
// one in a coordinator without a formation draws nothing; one without a coordinator is adopted (0x39bcb0 predicate: one
// draw when admitted). [port] A TEAM member draws nothing (its container holds the formation); a TEAM container is read
// from its members (the movement system's units): any of them waiting for a composition or held by an adopt -> no draw,
// any in a formation -> the split's draw, else the container's adopt.
bool TacticalBattle::mv_first_lock(const TacticalMode& mode, objects::ObjectId id, SimRng& rng) {
    using Hold = mv::MovementSystem::CoordinatorHold;
    if (!movement_ || finished_) return false;
    if (const Unit* u = unit_by_id(id)) {
        if (!u->alive || u->retreated || u->container != kNoContainer) return false;
        if (u->movable && movement_->split_from_formation(id, rng)) return true;
        if (u->movable && movement_->coordinator_hold(id) != Hold::None) return false;
        return mv_adopt(mode, u->h, rng);
    }
    for (size_t ci = 0; ci < teams_.containers.size(); ++ci) {
        if (teams_.containers[ci].id != id || teams_.containers[ci].removed) continue;
        if (movement_->has_unit(id)) {  // a land squad container is a mover with its own coordinator
            if (movement_->split_from_formation(id, rng)) return true;
            if (movement_->coordinator_hold(id) != Hold::None) return false;
            return mv_adopt(mode, teams_.containers[ci].h, rng);
        }
        Hold hold = Hold::None;
        for (const Unit& m : units_)
            if (m.container == ci && m.alive && !m.retreated && m.movable) {
                const Hold mh = movement_->coordinator_hold(m.id);
                if (mh == Hold::NoFormation) hold = Hold::NoFormation;
                else if (mh == Hold::Formation && hold == Hold::None) hold = Hold::Formation;
            }
        if (hold == Hold::NoFormation) return false;
        if (hold == Hold::Formation) {
            (void)mv::MovementSystem::formation_ctor_draw(rng);  // the container's split
            return true;
        }
        return mv_adopt(mode, teams_.containers[ci].h, rng);
    }
    return false;
}

void TacticalBattle::script_first_lock(TacticalMode& mode, objects::ObjectId id) {
    if (bt_.synced_rng()) (void)mv_first_lock(mode, id, *bt_.synced_rng());
}

bool TacticalBattle::select_all_entry(objects::ObjectId id, int32_t owner, std::vector<objects::ObjectId>& members) const {
    if (owner >= 0 && owner == retreating_player()) return false;  // the retreat coordinator's list [port: the whole side]
    if (garrison_holder_of(id) != objects::kNoObjectId) return false;  // garrisoned: parent = the host
    const auto it = std::lower_bound(units_.begin(), units_.end(), id, [](const Unit& u, objects::ObjectId v) { return u.id < v; });
    if (it != units_.end() && it->id == id && it->container != kNoContainer) return false;  // a TEAM member
    for (size_t ci = 0; ci < teams_.containers.size(); ++ci) {
        if (teams_.containers[ci].id != id || !teams_.containers[ci].team) continue;
        for (const Unit& u : units_)
            if (u.container == ci && u.alive && !u.retreated) members.push_back(u.id);
        break;
    }
    return true;
}

// FIGHTER_FLYING §6.3.1 type data: Uses_Multiple_Locomotors (+0x74), Stationary_Space_Layer (+0x16e0), the query
// half-extents 0x396850 and the land model's (type +0x2a0, no fallback to other modes' models) box z for the hit value.
// s78n t10 (TACTICAL_COMBAT §5.4.6 port spec item 1): the half-extents are 0x371be0 - both Custom_Hard extents > 0 ->
// x Scale_Factor; else no land model -> (0, 0); else per axis the custom value or the |collision-bound half x / y|
// (AvoidModel::bound_h, not |max| of the all-mesh bind-pose box), x Scale_Factor - and the hit value reads the collision
// bound's centre z and half z, so clearance_top = (c.z + h.z) x Scale_Factor + O.z. No team or deployed branch: flyers
// and Corvette-layer objects are neither. [port] a named land model that does not load (no art data): per axis the
// custom value, else 0, and no hit value. Pure function of the type and the model files: cached per type, not saved.
bool TacticalBattle::clearance_info(objects::ObjectId id, mv::ClearanceInfo& out) {
    const Unit* u = unit_by_id(id);
    const objects::GameObjectTypes& types = catalog_->types();
    if (!u || u->type >= types.size()) return false;
    const uint32_t t = u->type;
    avoidance_.ensure_clearance(types.size());
    if (!avoidance_.known[t]) {
        mv::ClearanceInfo ci;
        ci.uses_multiple_locomotors = types.get(t, objects::tags::Uses_Multiple_Locomotors);
        ci.stationary_space_layer = static_cast<uint32_t>(types.get(t, objects::tags::Stationary_Space_Layer));
        ci.scale_factor = types.columns().scale_factor[t];
        const mv::AvoidModel* am = catalog_->avoid_model(t, false);
        const bool named = !ascii_trim(types.get(t, objects::tags::Land_Model_Name)).empty();
        ci.has_box = am != nullptr;
        if (am) {
            ci.box_lo_z = am->bound_c.z;
            ci.box_hi_z = am->bound_h.z;
        }
        ci.half = mv::clearance_half_extents(types.get(t, objects::tags::Custom_Hard_XExtent), types.get(t, objects::tags::Custom_Hard_YExtent),
                                             ci.scale_factor, am != nullptr || named, am ? am->bound_h.x : 0.0f,
                                             am ? am->bound_h.y : 0.0f);
        avoidance_.clearance[t] = ci;
        avoidance_.known[t] = 1u;
    }
    out = avoidance_.clearance[t];
    return true;
}

// SPACE_AVOIDANCE §2 / §3 / §7: the avoidance tree members of a space battle. Membership (§2.1, decided by the type:
// not Is_Asteroid_Field / Is_Ion_Storm / Is_Nebula, Space_Layer with a bit other than Land) is a pure function of the
// type, so evaluating it over the live objects equals the retail insert-at-spawn / remove-at-destroy set [port: the
// Uses_Multiple_Locomotors branch of 0x397900 is land-only]. Positions / facings are the committed store values; the
// model is the type's Space_Model_Name collision data (BattleCatalog::avoid_model). [port] the model-level collide
// switch (off while contained) is not modelled: space members are never garrisoned. S7 t08 (SPACE_AVOIDANCE §5.5): no
// other game-object path switches it off (capture points and orbital props keep colliding), so nothing else to filter.
void TacticalBattle::avoid_snapshot(const objects::ObjectStore& store) {
    const objects::GameObjectTypes& types = catalog_->types();
    avoidance_.begin_snapshot(types.size());
    for (const ObjectHandle h : store.objects_newest_first()) {
        if (!store.alive(h)) continue;
        const uint32_t t = store.type(h);
        if (t >= types.size()) continue;
        if (avoidance_.types[t] < 0) {
            const bool member = !types.get(t, objects::tags::Is_Asteroid_Field) && !types.get(t, objects::tags::Is_Ion_Storm) &&
                                !types.get(t, objects::tags::Is_Nebula) && (types.get(t, objects::tags::Space_Layer) & ~uint64_t{0x10}) != 0;
            const bool shielded = types.has_behavior(t, objects::BehaviorSet::Union, objects::beh::Shielded);
            avoidance_.types[t] = static_cast<int8_t>(member ? (shielded ? 2 : 1) : 0);
        }
        if (avoidance_.types[t] == 0) continue;
        mv::AvoidObstacle o;
        o.id = store.id(h);
        const Vec3 p = store.position(h), f = store.facing(h);
        o.pos = {p.x, p.y, p.z};
        o.facing = {f.x, f.y};
        o.scale = types.columns().scale_factor[t];
        o.model = catalog_->avoid_model(t, true);
        o.skip_shield = avoidance_.types[t] == 2;
        mv::avoid_place(o);
        avoidance_.members.push_back(o);
    }
    std::sort(avoidance_.members.begin(), avoidance_.members.end(),
              [](const mv::AvoidObstacle& a, const mv::AvoidObstacle& b) { return a.id < b.id; });
    avoidance_.grid.build(avoidance_.members);
}

// refixf t02 (MOVEMENT §2.2 [H]): SpaceObstacleBehaviorClass inserts its object into the space occupancy as a static entry on
// attach and removes it on detach. Map placements enter through mv::space_from_map (ids mv::map_stamp_id(placement)); S7 t13:
// bt_map_load moves each entry to the object spawned for it (SpaceOccupancy::rekey_static; a Map_Load_Spawn_Table pick is
// re-sized by the type spawned, a placeholder that spawns nothing loses its entry), so a map-adopted unit's entry leaves with
// it. Battle units whose type has SPACE_OBSTACLE (the starbase, space structures, upgraded / built stations) enter here under
// their object id, so the destination search (§2.4) and the planner keep ships off them. Before, the starbase was no obstacle:
// an Attack_Move / Move_To on it (one order per task-force unit) sent each ship to its exact centre, the ships stacked on one
// point and Project_By_Unit_Range gave nil (foc-station seeds 1 and 4). [port] attach = the first sync (end of setup, end of
// each tick) with the unit live, detach = the first sync after it died or retreated; footprint as space_from_map (radius) at
// the attach position + Space_Obstacle_Offset rotated by the facing [M: rotation sense]. a type without an XML radius
// gets its space model's collision-bound extent (MOVEMENT §2.2); the model's collide switch is not consulted (SPACE_AVOIDANCE
// §5.5).
void TacticalBattle::space_obstacles_sync(const TacticalMode& mode) {
    if (!space_ || !movement_) return;
    mv::SpaceOccupancy& occ = movement_->space();
    const objects::ObjectStore& st = mode.primary();
    // an entry re-keyed by bt_map_load to an object that is not a battle unit (an asteroid / prop with
    // SPACE_OBSTACLE) leaves with that object, as land_obstacles_sync does for stamps (ascending id).
    for (const mv::ObjectId id : occ.static_ids())
        if (id > 0 && !st.alive(st.find(id))) occ.remove_static(id);
    for (const Unit& u : units_) {
        if (!u.alive || u.retreated || !st.alive(u.h)) {
            occ.remove_static(u.id);
            continue;
        }
        if (!occ.has_static(u.id)) space_obstacle_attach(mode, u.h);
    }
}

bool TacticalBattle::space_obstacle_attach(const TacticalMode& mode, objects::ObjectHandle h) {
    const objects::ObjectStore& st = mode.primary();
    if (!space_ || !movement_ || !st.alive(h)) return false;
    const objects::GameObjectTypes& types = catalog_->types();
    mv::SpaceObstacleHooks so_hooks;
    const BattleCatalog* so_cat = catalog_;
    so_hooks.model_half_extents = [so_cat](uint32_t t, float& hx, float& hy) { return so_cat->space_model_half_extents(t, hx, hy); };
    const auto t = static_cast<uint32_t>(st.type(h));
    float r = 0.0f;
    uint32_t bits = 0;
    if (!mv::space_obstacle_footprint(types, t, r, bits, &so_hooks)) return false;
    const Vec3 p = st.position(h), f = st.facing(h);
    const float len = dmath::sqrt(f.x * f.x + f.y * f.y);
    const mv::V2 fu{len > 0.0f ? f.x / len : 1.0f, len > 0.0f ? f.y / len : 0.0f};
    movement_->space().add_static(st.id(h), mv::space_obstacle_center(types, t, {p.x, p.y}, fu), r, bits);
    return true;
}

// S8 t02 (MOVEMENT §1.3 [H]): LandObstacleBehaviorClass stamps its object's footprint into the passability grid on attach and
// unstamps it on detach. Map placements are stamped at setup (mv::stamp_map_obstacles) and their stamps move to the objects
// spawned for them in bt_map_load; everything spawned later (the starbase / structures / persisted pad children at setup,
// built pads, reinforcement structures, script spawns, death clones whose type has LAND_OBSTACLE) is stamped here under its
// object id, and every stamped object that left the store (died, sold, removed) is unstamped. [port] attach / detach = this
// sync: end of setup (also after the structures deploy, before the start forces: their spawn ring search sees the
// structures), end of each tick (the next tick's pathing and targeting see the change). Gone first (ascending id), then new
// (the store's LAND_OBSTACLE attach order); footprint as stamp_map_obstacles at the object's position, yaw (facing = Rz(yaw)
// (0, -1), as map placements) and height, with the same hooks (land_stamp_hooks: Obstacle_Proxy_Type and the
// Fine_Tune_Occupied_Passability ray apply to every stamp). A death clone is in the LAND_OBSTACLE table iff it kept
// the behaviour through TacticalMode::spawn_death_clone's strip (Death_Clone_Is_Obstacle, MOVEMENT §1.3 [H]). Placement
// stamps never stay under a placement id here: bt_map_load hands each to its object or unstamps it (skipped company,
// no-spawn placeholder).
namespace {
bool land_obstacle_footprint_for(const objects::ObjectStore& st, objects::ObjectHandle h, const objects::GameObjectTypes& types,
                                 const mv::MapStampHooks& hooks, std::vector<uint8_t>& none_cache, mv::ObstacleFootprint& out) {
    const auto t = static_cast<uint32_t>(st.type(h));
    if (t >= types.size() || none_cache[t]) return false;
    const Vec3 p = st.position(h), f = st.facing(h);
    // yaw of the facing Rz(yaw) (0, -1) = (sin yaw, -cos yaw): the map placements' convention (bt_map_load yaw_facing)
    const float yaw = (f.x == 0.0f && f.y == 0.0f) ? 0.0f : dmath::atan2(f.x, -f.y) * (180.0f / dmath::kPiF);
    if (!mv::land_obstacle_footprint(types, t, {p.x, p.y}, yaw, p.z, &hooks, out)) {
        none_cache[t] = 1;  // const type data (sizes, proxy, ray model): never retried
        return false;
    }
    // S8 t13 (MOVEMENT §1.3 "proxy bits"): the bits come from the object's own live behaviours (0x397350), never the proxy.
    out.bits = mv::land_obstacle_bits(static_cast<uint32_t>(types.get(t, objects::tags::OverridePassability)), true,
                                      st.has_behavior(h, kWallBehavior));
    return true;
}
}  // namespace

void TacticalBattle::land_obstacles_sync(const TacticalMode& mode, const ParallelFor& pf) {
    if (space_ || !movement_) return;
    const objects::ObjectStore& st = mode.primary();
    mv::PassabilityGrid& grid = movement_->grid();
    for (const mv::ObjectId id : grid.stamped_ids())
        if (id > 0 && !st.alive(st.find(id))) grid.unstamp(id);
    // #109: batch multiple new LAND_OBSTACLE attaches (e.g., the 20 prebuilt skirmish base structures) into one
    // PassabilityGrid::stamp_all call so all Fine_Tune ray samples run in one parallel loop instead of one per building.
    std::vector<objects::ObjectHandle> pending;
    for (const objects::ObjectHandle h : st.behavior_table(objects::beh::LandObstacle).insertion)
        if (st.alive(h) && !grid.stamped(st.id(h))) pending.push_back(h);
    if (pending.size() <= 1) {
        for (const objects::ObjectHandle h : pending) land_obstacle_attach(mode, h, pf);
        return;
    }
    const objects::GameObjectTypes& types = catalog_->types();
    if (deployment_.land_obstacle_none.size() != types.size()) deployment_.land_obstacle_none.assign(types.size(), 0);
    const mv::MapStampHooks hooks = land_stamp_hooks(catalog_);
    std::vector<std::pair<mv::ObjectId, mv::ObstacleFootprint>> batch;
    batch.reserve(pending.size());
    for (const objects::ObjectHandle h : pending) {
        mv::ObstacleFootprint fp;
        if (land_obstacle_footprint_for(st, h, types, hooks, deployment_.land_obstacle_none, fp)) batch.emplace_back(st.id(h), std::move(fp));
    }
    if (!batch.empty()) (void)grid.stamp_all(batch, pf);
}

bool TacticalBattle::land_obstacle_attach(const TacticalMode& mode, objects::ObjectHandle h, const ParallelFor& pf) {
    const objects::ObjectStore& st = mode.primary();
    if (space_ || !movement_ || !st.alive(h)) return false;
    const objects::GameObjectTypes& types = catalog_->types();
    if (deployment_.land_obstacle_none.size() != types.size()) deployment_.land_obstacle_none.assign(types.size(), 0);
    const mv::MapStampHooks hooks = land_stamp_hooks(catalog_);
    mv::ObstacleFootprint fp;
    if (!land_obstacle_footprint_for(st, h, types, hooks, deployment_.land_obstacle_none, fp)) return false;
    // the Fine_Tune rays (a whole-mesh test per 10-unit sample; a skirmish base structure has ~400 samples on
    // ~14k triangles) run through pf. The hook is const catalog data (as stamp_map_obstacles).
    movement_->grid().stamp(st.id(h), fp, pf);
    return true;
}

}  // namespace alamo::sim
