#include "tactical_battle_host_internal.hpp"

namespace alamo::sim {

using namespace bo3split;

// ---- battle host follow-up: TEAM containers (REMAINING_GAPS §3.4), landing reinforcement points (§3.3) --------------

std::string_view TacticalBattle::map_hint(objects::ObjectId id) const {
    const auto it = std::lower_bound(map_state_.map_hints.begin(), map_state_.map_hints.end(), id,
                                     [](const std::pair<objects::ObjectId, std::string>& e, objects::ObjectId v) { return e.first < v; });
    return it != map_state_.map_hints.end() && it->first == id ? std::string_view(it->second) : std::string_view();
}

objects::TypeIndex TacticalBattle::representative_type(objects::ObjectId id) const {
    if (id == objects::kNoObjectId) return objects::kNone;
    const Container* ct = teams_.find_container(id);
    if (!ct) return objects::kNone;
    return ct->team && ct->type != 0xFFFFFFFFu ? static_cast<objects::TypeIndex>(ct->type) : objects::kNone;
}

objects::TypeIndex TacticalBattle::team_company_type(objects::ObjectId id) const {
    if (id == objects::kNoObjectId) return objects::kNone;
    const Container* ct = teams_.find_container(id);
    if (!ct) return objects::kNone;
    return ct->team && ct->squad_type != 0xFFFFFFFFu ? static_cast<objects::TypeIndex>(ct->squad_type) : objects::kNone;
}

bool TacticalBattle::bt_team(uint32_t company_type, uint32_t first_member, uint32_t& object_type, uint32_t& behavior_type,
                             uint32_t& squad) const {
    const objects::GameObjectTypes& types = catalog_->types();
    object_type = behavior_type = 0xFFFFFFFFu;
    squad = 0;
    if (company_type >= types.size()) return false;
    // 0x2a00b0: the helper runs when the first spawned member's type has Create_Team (+0x67), or always in space.
    if (!space_ && !(first_member < types.size() && types.get(first_member, objects::tags::Create_Team))) return false;
    // Create_Team_Type (+0x1e50 / +0x1e58), else the type named "Team"; neither resolves -> nothing is created.
    const std::string_view name = types.get(company_type, objects::tags::Create_Team_Type);
    objects::TypeIndex tt = objects::kNone;
    if (!ascii_trim(name).empty()) tt = types.resolve_name(ascii_trim(name));
    const bool named = tt != objects::kNone && tt < types.size();
    if (!named) tt = types.resolve_name("Team");
    if (tt == objects::kNone || tt >= types.size()) return false;
    const int32_t k = types.get(company_type, objects::tags::Max_Squad_Size);  // company type +0x1e44, default 10
    squad = k > 0 ? static_cast<uint32_t>(k) : 10u;
    object_type = static_cast<uint32_t>(tt);
    behavior_type = named ? object_type : company_type;  // TEAM behaviour type: the company type without Create_Team_Type
    return true;
}

void TacticalBattle::bt_team_positions(TacticalMode& mode) {
    // A1_READINGS §29.4: each TEAM service (0x405b10) moves the container to the centre of its members' joint bounding box
    // [H]; [M] the members' boxes are taken as equal, so the centre of their positions' box is used. s78n t03 (TACTICAL_
    // COMBAT §5.4.4 item 2): only when the container has no locomotor or its vf +0x230 is false - space squadrons (the
    // FIGHTER_FLYING §4.10 B centre). A land squad container (LandTeamContainer) is never re-centred: its own mover places
    // it (MovementSystem, mv_squad_add). [port] A land squad whose members cannot steer (no mover) keeps this stand-in.
    objects::ObjectStore& st = mode.primary();
    // One pass over the units gives each container its members' box, in units_ order as the per-container scan below
    // takes them, when container ids are unique and no member is a container (then no box reads a position this
    // function writes). Otherwise the scan.
    {
        std::vector<objects::ObjectId>& ids = teams_.team_pos_ids;
        ids.clear();
        for (const Container& c : teams_.containers) ids.push_back(c.id);
        std::sort(ids.begin(), ids.end());
        bool simple = std::adjacent_find(ids.begin(), ids.end()) == ids.end();
        for (size_t i = 0; simple && i < units_.size(); ++i)
            if (std::binary_search(ids.begin(), ids.end(), units_[i].id)) simple = false;
        if (simple) {
            std::vector<TeamBox>& box = teams_.team_pos_boxes;
            box.assign(teams_.containers.size(), TeamBox{});
            for (const Unit& u : units_) {
                if (!u.alive || u.retreated || u.container == 0xFFFFFFFFu) continue;
                TeamBox& b = box[u.container];
                const Vec3 p = st.position(u.h);
                if (!b.any) {
                    b.lo = b.hi = p;
                    b.any = true;
                    continue;
                }
                b.lo = {std::min(b.lo.x, p.x), std::min(b.lo.y, p.y), std::min(b.lo.z, p.z)};
                b.hi = {std::max(b.hi.x, p.x), std::max(b.hi.y, p.y), std::max(b.hi.z, p.z)};
            }
            for (size_t ci = 0; ci < teams_.containers.size(); ++ci) {
                const Container& c = teams_.containers[ci];
                if (!c.team || c.removed || !st.alive(c.h)) continue;
                if (!space_ && movement_ && movement_->has_unit(c.id)) continue;
                const TeamBox& b = box[ci];
                if (b.any) st.set_position(c.h, Vec3{(b.lo.x + b.hi.x) * 0.5f, (b.lo.y + b.hi.y) * 0.5f, (b.lo.z + b.hi.z) * 0.5f});
            }
            return;
        }
    }
    for (const Container& c : teams_.containers) {
        if (!c.team || c.removed || !st.alive(c.h)) continue;
        if (!space_ && movement_ && movement_->has_unit(c.id)) continue;
        bool any = false;
        Vec3 lo{0.0f, 0.0f, 0.0f}, hi{0.0f, 0.0f, 0.0f};
        for (const Unit& u : units_)
            if (u.alive && !u.retreated && u.container != 0xFFFFFFFFu && teams_.containers[u.container].id == c.id) {
                const Vec3 p = st.position(u.h);
                if (!any) {
                    lo = hi = p;
                    any = true;
                    continue;
                }
                lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
                hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
            }
        if (any) st.set_position(c.h, Vec3{(lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f, (lo.z + hi.z) * 0.5f});
    }
}

void TacticalBattle::combat_team_positions(const objects::ObjectStore& store) {
    // s78n t03 (TACTICAL_COMBAT §5.4.4 item 2.1): TeamTargeting 0x62eeb0 scans and range-tests from the land container's
    // position - the same store position the fog test, the AI threat entry and Bribe's T read.
    combat_->clear_team_positions();
    if (space_) return;
    for (const Container& c : teams_.containers) {
        if (!c.team || c.removed || !store.alive(c.h)) continue;
        const Vec3 p = store.position(c.h);
        combat_->set_team_position(static_cast<uint32_t>(c.id), tactical::Vec3{p.x, p.y, p.z});
    }
}

void TacticalBattle::type_half_extents(uint32_t type, float& hx, float& hy) const {
    // s78n t09 (TACTICAL_COMBAT §5.4.6 item 1, 0x371be0): both Custom_Hard extents > 0 -> Scale_Factor x (X, Y), no model
    // read; else the mode's model (no fallback to another mode's): none -> (0, 0); else per axis the custom value when > 0,
    // else the collision-bound half x / y (ModelClass vf +0x58: avoid_model's bound_h) x Scale_Factor. [port] A named model
    // whose file does not load (no art data) takes per axis the custom value, else 0 (as drop_half_extents).
    hx = hy = 0.0f;
    const objects::GameObjectTypes& types = catalog_->types();
    if (type >= types.size()) return;
    const float sc = types.scale_factor(type);
    const float cx = types.get(type, objects::tags::Custom_Hard_XExtent), cy = types.get(type, objects::tags::Custom_Hard_YExtent);
    if (cx > 0.0f && cy > 0.0f) {
        hx = sc * cx;
        hy = sc * cy;
        return;
    }
    if (ascii_trim(types.get(type, space_ ? objects::tags::Space_Model_Name : objects::tags::Land_Model_Name)).empty()) return;
    const tactical::movement::AvoidModel* am = catalog_->avoid_model(type, space_);
    if (!am) {
        hx = cx > 0.0f ? sc * cx : 0.0f;
        hy = cy > 0.0f ? sc * cy : 0.0f;
        return;
    }
    hx = cx > 0.0f ? sc * cx : sc * std::fabs(am->bound_h.x);
    hy = cy > 0.0f ? sc * cy : sc * std::fabs(am->bound_h.y);
}

void TacticalBattle::mv_type_extents(tactical::movement::UnitDesc& d, uint32_t type) const {
    float hx = 0.0f, hy = 0.0f;
    type_half_extents(type, hx, hy);
    d.type_hx = hx;
    d.type_hy = hy;
    if (space_) {
        // #1480 (0x397780 -> 0x373b30 [H]): a space mover's radius - its occupancy disc, the free-spot clearance of
        // 0x59caa0 (x OccupationRadiusCoefficientSpace) - is Scale_Factor x the soft radius, else Space_Obstacle_Radius,
        // else the larger half extent of its space model. The UnitCollisionClass table gave every ship without a soft
        // radius 15, so a ship attacking a capital closed to a "free" spot inside its hull. [port] no radius tag and no
        // model data (no art): the table value stays (retail would read 0).
        mv::SpaceObstacleHooks hooks;
        const BattleCatalog* cat = catalog_;
        hooks.model_half_extents = [cat](uint32_t t, float& x, float& y) { return cat->space_model_half_extents(t, x, y); };
        const float r = mv::space_type_radius(catalog_->types(), type, &hooks);
        if (r > 0.0f) d.radius = r;
        // #1605: a demo's soft occupancy radius can be much smaller than the drawn hull.
        if (space_demo()) {
            if (const mv::AvoidModel* model = cat->avoid_model(type, true)) {
                const float scale = cat->types().scale_factor(type);
                d.type_hx = (model->bound_h.x + std::fabs(model->bound_c.x)) * scale;
                d.type_hy = (model->bound_h.y + std::fabs(model->bound_c.y)) * scale;
            }
        }
    }
    // s78n t26.1 (MOVEMENT §3.2.1 item 3, 0x3986b0(obj, 2)): the type has a DEPLOY unit ability (the droid has none, so it
    // deploys at every stop)
    d.deploy_ability = false;
    for (const ta::AbilityObjectDesc& o : tables_state_.data->abilities.objects) {
        if (o.object_type != static_cast<int32_t>(type)) continue;
        for (const ta::UnitAbilityRecord& r : o.unit_abilities) d.deploy_ability = d.deploy_ability || r.type == ta::kDeploy;
        break;
    }
}

void TacticalBattle::unit_half_extents(const Unit& u, float& hx, float& hy) const {
    // s78n t09 (TACTICAL_COMBAT §5.4.6 items 2 / 4, 0x396850 on a non-container): a Deploys walker in Walk state 0x18 / 0x19
    // takes 0x371d20 - the deployed pair when both deployed extents > 0, else 0x371be0 with the x / y replaced only when
    // Custom_Hard_XExtent_Deployed > 0 (the y test reads the x field) - and every other object 0x371be0.
    type_half_extents(u.type, hx, hy);
    deployed_half_extents(u.type, u.id, hx, hy);
}

void TacticalBattle::deployed_half_extents(uint32_t type, objects::ObjectId id, float& hx, float& hy) const {
    const objects::GameObjectTypes& types = catalog_->types();
    if (type >= types.size() || !types.get(type, objects::tags::Deploys) || !movement_ || !movement_->has_unit(id)) return;
    const mv::LocoState ds = movement_->deploy_state(id);
    if (ds != mv::LocoState::WalkDeploying && ds != mv::LocoState::WalkDeployed) return;
    const float sc = types.scale_factor(type);
    const float dx = types.get(type, objects::tags::Custom_Hard_XExtent_Deployed);
    const float dy = types.get(type, objects::tags::Custom_Hard_YExtent_Deployed);
    if (dx > 0.0f) {
        hx = sc * dx;
        hy = sc * dy;  // with dy <= 0: 0 (the deployed y is used only together with the deployed x)
    }
}

bool TacticalBattle::squad_joint_slots(const objects::ObjectStore& st, objects::ObjectId container,
                                       std::vector<tactical::abilities::SquadSlot>& slots, float& jiggle, Vec3& facing) const {
    // s78n t09 (TACTICAL_COMBAT §5.4.4 item 1, 0x404450): the container's member array (live members, team index order;
    // null / gone entries skipped), each member's slot (along +0x114, side +0x118) and its 0x396850 half-extents (hx with
    // the along offset, hy with the side offset), the container type's MaxJiggleDistance (+0x16ac) and its facing.
    // s78n review: index lookups only (this runs per fog query, in the parallel candidate filter too) - the movement
    // system's team container test and its (container, team index) member index, the store's id lookup and the units'
    // ascending-id binary search. Only mv_squad_add makes team container movers (removed with the container: unit_gone).
    slots.clear();
    jiggle = 0.0f;
    if (space_ || !movement_ || !movement_->is_land_team_container(container)) return false;
    const objects::ObjectHandle ch = st.find(container);
    if (!st.alive(ch)) return false;
    for (const mv::MovementSystem::LandTeamSlot& e : movement_->land_team(container)) {
        const auto it = std::lower_bound(units_.begin(), units_.end(), e.member, [](const Unit& u, objects::ObjectId v) { return u.id < v; });
        if (it == units_.end() || it->id != e.member || !it->alive || it->retreated) continue;
        tactical::abilities::SquadSlot s;
        s.along = e.slot.x;
        s.side = e.slot.y;
        unit_half_extents(*it, s.hx, s.hy);
        slots.push_back(s);
    }
    const objects::TypeIndex t = st.type(ch);
    if (!slots.empty() && t < catalog_->types().size()) jiggle = catalog_->types().get(t, objects::tags::MaxJiggleDistance);
    facing = st.facing(ch);
    return true;
}

bool TacticalBattle::squad_joint_box(const objects::ObjectStore& st, objects::ObjectId id, float& hx, float& hy) const {
    hx = hy = 0.0f;
    std::vector<tactical::abilities::SquadSlot> slots;
    float jiggle = 0.0f;
    Vec3 facing{1.0f, 0.0f, 0.0f};
    if (!squad_joint_slots(st, id, slots, jiggle, facing)) return false;
    tactical::abilities::squad_joint_half_extents(slots, jiggle, hx, hy);
    return true;
}

}  // namespace alamo::sim
