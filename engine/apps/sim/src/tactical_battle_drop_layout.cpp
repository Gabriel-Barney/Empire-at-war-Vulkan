#include "tactical_battle_internal.hpp"
#include "alamo/sim/reinforcement.hpp"
#include "alamo/core/frames.hpp"

namespace alamo::sim {

namespace bo3split {

// 0x20acd0: yaw of the vector 0 -> (x, y) in degrees, [0, 360); 0 for the zero vector.
float drop_yaw_of(float x, float y) {
    if (x == 0.0f && y == 0.0f) return 0.0f;
    float d = dmath::atan2(y, x) * 57.295776f;
    if (d < 0.0f) d += 360.0f;
    return d;
}
}  // namespace bo3split

namespace bo3split {

Off2 drop_rotate(float deg, float x, float y) {
    float sn = 0.0f, cs = 1.0f;
    dmath::sincos(deg * (dmath::kPiF / 180.0f), sn, cs);
    return {x * cs - y * sn, x * sn + y * cs};
}
}  // namespace bo3split

namespace bo3split {

// 0x40f970(cell = (a, b), n): rows of perRow slots, centred; output in world units (x 20), bounds in cell units.
bool drop_grid(float a, float b, uint32_t n, std::vector<Off2>& out, float& bx, float& by) {
    out.clear();
    if (b == 0.0f || n == 0) return false;
    const float side = std::sqrt(std::max(1.0f, static_cast<float>(n) * b * a * 1.8f));
    const float fr = side / b;
    const uint32_t per_row = fr >= 1.0f ? static_cast<uint32_t>(fr) : 1u;
    const uint32_t rows = (n + per_row - 1u) / per_row;
    float x = (static_cast<float>(rows) * a - a) / 2.0f;
    uint32_t left = n;
    for (uint32_t r = 0; r < rows; ++r) {
        const uint32_t k = std::min(per_row, left);
        const float gap = (side - static_cast<float>(k) * b) / static_cast<float>(k + 1u);
        float y = gap - side / 2.0f;
        for (uint32_t j = 0; j < k; ++j) {
            y += b / 2.0f;
            out.push_back({x * 20.0f, y * 20.0f});
            y += b / 2.0f + gap;
        }
        left -= k;
        x -= a;
    }
    bx = static_cast<float>(rows) * a / 2.0f;
    by = side / 2.0f;
    return true;
}
}  // namespace bo3split

namespace bo3split {

// 0x5abc00((ex, ey), g, s): ceil(sqrt(s)) columns along y per row, rows across x (row 0 = front, most +x), centred.
// Bounds (cell units): the slots' joint box half extents x 0.05.
void drop_team(float ex, float ey, float g, uint32_t s, std::vector<Off2>& out, float& bx, float& by) {
    out.clear();
    uint32_t c = static_cast<uint32_t>(std::sqrt(static_cast<float>(s)));
    if (c * c != s) ++c;
    if (c == 0) c = 1;
    const uint32_t rows = (s + c - 1u) / c;
    const float px = 2.0f * ex + g, py = 2.0f * ey + g;
    float lo_x = 0.0f, hi_x = 0.0f, lo_y = 0.0f, hi_y = 0.0f;
    uint32_t left = s;
    for (uint32_t r = 0; r < rows; ++r) {
        const uint32_t k = std::min(c, left);
        const float x = (static_cast<float>(rows - 1u) / 2.0f - static_cast<float>(r)) * px;
        for (uint32_t j = 0; j < k; ++j) {
            const float y = k == 1u ? 0.0f : -static_cast<float>(k - 1u) * py / 2.0f + static_cast<float>(j) * py;
            out.push_back({x, y});
            hi_x = std::max(hi_x, x + ex);
            lo_x = std::min(lo_x, x - ex);
            hi_y = std::max(hi_y, y + ey);
            lo_y = std::min(lo_y, y - ey);
        }
        left -= k;
    }
    bx = (hi_x - lo_x) / 2.0f * 0.05f;
    by = (hi_y - lo_y) / 2.0f * 0.05f;
}
}  // namespace bo3split

namespace bo3split {

bool drop_token_is(std::string_view list, std::string_view token) {  // case-insensitive token in a , / space list
    size_t i = 0;
    auto sep = [](char ch) { return ch == ',' || ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n'; };
    while (i < list.size()) {
        while (i < list.size() && sep(list[i])) ++i;
        size_t j = i;
        while (j < list.size() && !sep(list[j])) ++j;
        if (ascii_iequals(list.substr(i, j - i), token)) return true;
        i = j;
    }
    return false;
}
}  // namespace bo3split

LandDropLayout land_drop_layout(const LandDropShape& shape, float px, float py, float yaw_deg, float team_factor) {
    LandDropLayout out;
    const size_t n = shape.members.size();
    if (n == 0 || shape.hx.size() != n || shape.hy.size() != n) return out;
    const float fx = shape.hx[0], fy = shape.hy[0], fs = shape.formation_spacing;
    std::vector<Off2> local;
    float bx = 0.0f, by = 0.0f;
    if (!shape.create_team) {  // vehicles: one grid over all members, cell = (2 hx / 20 + FS, 2 hy / 20 + FS) of F
        if (!drop_grid(2.0f * fx / 20.0f + fs, 2.0f * fy / 20.0f + fs, static_cast<uint32_t>(n), local, bx, by)) return out;
    } else {
        const uint32_t sq = std::min<uint32_t>(std::max<uint32_t>(shape.squad, 1u), static_cast<uint32_t>(n));
        const uint32_t teams = (static_cast<uint32_t>(n) + sq - 1u) / sq;
        std::vector<Off2> team, offs;
        float tbx = 0.0f, tby = 0.0f;
        if (shape.container_locomotor)
            drop_team(fx, fy, 20.0f * fs, sq, team, tbx, tby);
        else if (!drop_grid(2.0f * fx / 20.0f + fs, 2.0f * fy / 20.0f + fs, sq, team, tbx, tby))
            return out;
        if (!drop_grid(team_factor * tbx, team_factor * tby, teams, offs, bx, by)) return out;
        local.resize(n);
        for (size_t i = 0; i < n; ++i) {
            const size_t t = i / sq, j = i - t * sq;
            const Off2 o = offs[t];
            const Off2 m = drop_rotate(drop_yaw_of(o[0], o[1]), team[j][0], team[j][1]);  // each team faces its offset
            local[i] = {o[0] + m[0], o[1] + m[1]};
        }
        for (uint32_t t = 0; t < teams; ++t) {  // one exit target per team (0x643130)
            const Off2 r = drop_rotate(yaw_deg, offs[t][0], offs[t][1]);
            out.group_x.push_back(px + r[0]);
            out.group_y.push_back(py + r[1]);
        }
    }
    out.half_x = bx * 20.0f;
    out.half_y = by * 20.0f;
    out.slots.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const Off2 r = drop_rotate(yaw_deg, local[i][0], local[i][1]);
        LandDropSlot& sl = out.slots[i];
        sl.type = shape.members[i];
        sl.x = px + r[0];
        sl.y = py + r[1];
        sl.hx = shape.hx[i];
        sl.hy = shape.hy[i];
        sl.yaw_deg = drop_yaw_of(r[0], r[1]);
        if (!shape.create_team) {  // vehicles: one exit target per member
            out.group_x.push_back(sl.x);
            out.group_y.push_back(sl.y);
        }
    }
    out.ok = true;
    return out;
}

bool drop_boxes_overlap(const DropBox& a, const DropBox& b) {
    const Off2 ax = drop_rotate(a.yaw_deg, 1.0f, 0.0f), ay = drop_rotate(a.yaw_deg, 0.0f, 1.0f);
    const Off2 bu = drop_rotate(b.yaw_deg, 1.0f, 0.0f), bv = drop_rotate(b.yaw_deg, 0.0f, 1.0f);
    const float dx = b.cx - a.cx, dy = b.cy - a.cy;
    const Off2 axes[4] = {ax, ay, bu, bv};
    for (const Off2& u : axes) {
        const float ra = a.hx * std::fabs(ax[0] * u[0] + ax[1] * u[1]) + a.hy * std::fabs(ay[0] * u[0] + ay[1] * u[1]);
        const float rb = b.hx * std::fabs(bu[0] * u[0] + bu[1] * u[1]) + b.hy * std::fabs(bv[0] * u[0] + bv[1] * u[1]);
        if (std::fabs(dx * u[0] + dy * u[1]) >= ra + rb) return false;  // separating axis
    }
    return true;
}

bool land_drop_radius_ok(float x, float y, std::span<const LandDropRadiusObject> objects, bool use_reinforcement_points) {
    bool enabled = !use_reinforcement_points;
    for (const LandDropRadiusObject& o : objects) {
        const float dx = x - o.x, dy = y - o.y, d2 = dx * dx + dy * dy;
        if (o.allied) {
            if (o.enabling > 0.0f && d2 <= o.enabling * o.enabling) enabled = true;
        } else if (o.prevention > 0.0f && d2 < o.prevention * o.prevention && (!o.powered || o.owner_base_power)) {
            return false;  // prevention: a POWERED object blocks only while its owner has base power
        }
    }
    return enabled;
}

void drop_half_extents(const objects::GameObjectTypes& types, const BattleCatalog* catalog, uint32_t type, float& hx, float& hy) {
    hx = hy = 0.0f;
    if (type >= types.size()) return;
    const float sc = types.scale_factor(type);
    const float cx = types.get(type, objects::tags::Custom_Hard_XExtent), cy = types.get(type, objects::tags::Custom_Hard_YExtent);
    if (cx > 0.0f && cy > 0.0f) {
        hx = cx * sc;
        hy = cy * sc;
        return;
    }
    // s78n t10 (TACTICAL_COMBAT §5.4.6 item 1 and port spec item 2, 0x371be0 with the land model; replaces a1h t06's
    // |max| of the bind-pose box with a fallback to the other modes' models): no land model (0x3729f0 reads the land slot
    // only) -> (0, 0), even with one custom set; else per axis the hard extent when > 0, else the |collision-bound half|
    // of the land model. [port] a named land model that does not load (no art data, or no catalog): per axis the hard
    // extent, else 0.
    if (ascii_trim(types.get(type, objects::tags::Land_Model_Name)).empty()) return;
    const tactical::movement::AvoidModel* am = catalog ? catalog->avoid_model(type, false) : nullptr;
    hx = (cx > 0.0f ? cx : am ? std::fabs(am->bound_h.x) : 0.0f) * sc;
    hy = (cy > 0.0f ? cy : am ? std::fabs(am->bound_h.y) : 0.0f) * sc;
}

void drop_deployed_extents(const objects::GameObjectTypes& types, const BattleCatalog* catalog, uint32_t type, float& hx, float& hy) {
    drop_half_extents(types, catalog, type, hx, hy);
    if (type >= types.size()) return;
    const float dx = types.get(type, objects::tags::Custom_Hard_XExtent_Deployed);
    if (!(dx > 0.0f)) return;  // 0x371d20: the deployed pair applies only when the deployed x extent is set
    const float sc = types.scale_factor(type);
    hx = dx * sc;
    hy = types.get(type, objects::tags::Custom_Hard_YExtent_Deployed) * sc;  // also when <= 0
}

LandDropShape land_drop_shape(const objects::GameObjectTypes& types, const BattleCatalog* catalog, const galactic::ConflictRules& rules,
                              uint32_t company_type) {
    LandDropShape s;
    const galactic::ConflictTypeInfo& ti = rules.type(company_type);
    if (ti.members.empty()) {
        s.members.push_back(company_type);
    } else {
        for (const auto& [mt, n] : ti.members)
            for (int32_t i = 0; i < n; ++i) s.members.push_back(mt);
    }
    if (s.members.empty()) return s;
    if (const uint32_t f = s.members.front(); f < types.size()) s.create_team = types.get(f, objects::tags::Create_Team);  // original member
    // a1h t06 (TACTICAL_GAPS §4.2.2 item 2): a member without a land model that names a Unique_Ground_Unit (+0x1b60; FoC:
    // General_Veers -> Veers_AT_AT_Walker) is laid out, passability-tested and box-tested as that type.
    auto trimmed = [](std::string_view v) {
        while (!v.empty() && (v.front() == ' ' || v.front() == '\t' || v.front() == '\r' || v.front() == '\n')) v.remove_prefix(1);
        while (!v.empty() && (v.back() == ' ' || v.back() == '\t' || v.back() == '\r' || v.back() == '\n')) v.remove_suffix(1);
        return v;
    };
    for (uint32_t& t : s.members) {
        if (t >= types.size() || !trimmed(types.get(t, objects::tags::Land_Model_Name)).empty()) continue;
        const std::string_view name = trimmed(types.get(t, objects::tags::Unique_Ground_Unit));
        const objects::TypeIndex u = name.empty() ? objects::kNone : types.resolve_name(name);
        if (u != objects::kNone && u < types.size()) t = u;
    }
    for (const uint32_t t : s.members) {
        float hx = 0.0f, hy = 0.0f;
        drop_half_extents(types, catalog, t, hx, hy);
        s.hx.push_back(hx);
        s.hy.push_back(hy);
    }
    if (const uint32_t f = s.members.front(); f < types.size()) s.formation_spacing = types.get(f, objects::tags::FormationSpacing);
    if (company_type < types.size()) {
        const int32_t k = types.get(company_type, objects::tags::Max_Squad_Size);  // +0x1e44, default 10 (bt_team)
        s.squad = k > 0 ? static_cast<uint32_t>(k) : 10u;
        std::string_view name = types.get(company_type, objects::tags::Create_Team_Type);
        while (!name.empty() && (name.front() == ' ' || name.front() == '\t' || name.front() == '\r' || name.front() == '\n')) name.remove_prefix(1);
        while (!name.empty() && (name.back() == ' ' || name.back() == '\t' || name.back() == '\r' || name.back() == '\n')) name.remove_suffix(1);
        const objects::TypeIndex tt = name.empty() ? objects::kNone : types.resolve_name(name);
        // LandBehavior (+0x718) lists LAND_TEAM_CONTAINER_LOCOMOTOR (its behaviour id is shared with the other
        // locomotors, so the list text is read).
        if (tt != objects::kNone && tt < types.size())
            s.container_locomotor = drop_token_is(types.get_string(tt, objects::tags::LandBehavior), "LAND_TEAM_CONTAINER_LOCOMOTOR");
    }
    return s;
}

LandDropShape TacticalBattle::land_drop_shape(uint32_t company_type) const {
    return sim::land_drop_shape(catalog_->types(), catalog_, *rules_, company_type);
}

void TacticalBattle::drop_half_extents(uint32_t type, float& hx, float& hy) const {
    sim::drop_half_extents(catalog_->types(), catalog_, type, hx, hy);
}

bool TacticalBattle::mv_squad_add(TacticalMode& mode, size_t ci, uint32_t object_type) {
    // s78n t03 (TACTICAL_COMBAT §5.4.4 item 2, MOVEMENT §3.7, FIGHTER_FLYING §7): the LandTeamContainer locomotor. The
    // container (created at its members' mean with the first member's facing) becomes a mover of its own: free-position
    // search at add_unit, its own path and walk at the team speed (apply_speed_factors), its members steering to slots.
    if (space_ || !movement_ || ci >= teams_.containers.size()) return false;
    const objects::GameObjectTypes& types = catalog_->types();
    if (object_type >= types.size()) return false;
    const Container& ct = teams_.containers[ci];
    std::vector<mv::ObjectId> ids;
    std::vector<const Unit*> mem;
    for (const Unit& u : units_) {  // ascending id = the chunk's list order (team index order)
        if (u.container != ci) continue;
        if (!u.alive || u.retreated || !u.movable || !movement_->has_unit(u.id) || u.type >= types.size()) return false;
        if (movement_->view(u.id).locomotor != mv::LocomotorKind::Default || types.get(u.type, objects::tags::Uses_Multiple_Locomotors))
            return false;
        ids.push_back(u.id);
        mem.push_back(&u);
    }
    if (ids.empty()) return false;
    // Slots (pack +0x114 / +0x118): the drop layout 0x5abc00 with the first member's half-extents and g = 20 x its
    // FormationSpacing (TACTICAL_GAPS §4.2.1), x along the container's facing, y across. s78n t14 (FIGHTER_FLYING §7.2): it
    // only seeds set_land_team - the container's first tick lays the slots out by its ContainerArrangement (Rows 0x5ac970 /
    // Dartboard 0x5ac2a0, MovementSystem::lay_out_land_team) with its own facing.
    const uint32_t f = mem.front()->type;
    float fx = 0.0f, fy = 0.0f;
    type_half_extents(f, fx, fy);
    std::vector<Off2> offs;
    float bx = 0.0f, by = 0.0f;
    drop_team(fx, fy, 20.0f * types.get(f, objects::tags::FormationSpacing), static_cast<uint32_t>(ids.size()), offs, bx, by);
    if (offs.size() != ids.size()) return false;
    std::vector<mv::V2> slots(ids.size());
    std::vector<ta::SquadSlot> box(ids.size());
    for (size_t i = 0; i < ids.size(); ++i) {
        slots[i] = {offs[i][0], offs[i][1]};
        box[i].along = offs[i][0];
        box[i].side = offs[i][1];
        unit_half_extents(*mem[i], box[i].hx, box[i].hy);
    }
    float jx = 0.0f, jy = 0.0f;
    ta::squad_joint_half_extents(box, types.get(object_type, objects::tags::MaxJiggleDistance), jx, jy);
    const objects::ObjectStore& st = mode.primary();
    const Vec3 p = st.position(ct.h);
    mv::UnitDesc d = mv::unit_desc_from_type(types, object_type);
    const mv::UnitDesc fm = mv::unit_desc_from_type(types, f);
    d.id = ct.id;
    d.pos = {p.x, p.y};
    d.z = p.z;
    d.yaw_deg = yaw_of(st.facing(ct.h));
    d.owner = ct.owner;
    d.team_container = true;
    d.team_member = false;
    d.locomotor = mv::LocomotorKind::Default;
    d.uses_multiple_locomotors = d.has_secondary_locomotor = false;
    // s78n t14 part B (FIGHTER_FLYING §7.5 item 1): the container keeps its type's UnitCollisionClass, Is_Squashable and
    // MovementPredictionInterval - it is a land collision checker / partner, and a crusher pushes it aside (crush-flee).
    d.crusher = d.supercrusher = false;
    d.turret = false;
    d.movement_class = fm.movement_class;  // [port] the container type's +0x1688 [M]: the first member's class
    // s78n t20 (MOVEMENT §5.4.4 item 3): the container TYPE's extents 0x371be0 - FoC's team container types set no hard
    // extents and [port] their models are not checked: (0, 0)
    d.type_hx = d.type_hy = 0.0f;
    // The formation layout reads the container's hard radius 0x397780: sqrt(hx^2 + hy^2) of the joint box.
    const float r = dmath::sqrt(jx * jx + jy * jy);
    if (r > 0.0f) d.radius = r;
    if (types.get_string(object_type, objects::tags::Max_Speed).empty()) {  // [port] untagged: the members' minimum (the team cap rules)
        float mn = 3.0e38f;
        for (const Unit* u : mem) mn = std::min(mn, mv::unit_desc_from_type(types, u->type).max_speed);
        d.max_speed = mn;
    }
    if (!movement_->add_unit(d)) return false;
    if (!movement_->set_land_team(ct.id, ids, slots)) {
        (void)movement_->remove_unit(ct.id);
        return false;
    }
    for (const Unit* u : mem) mv_team_shape(*u);  // the layout's per-member half-extents
    const mv::UnitView v = movement_->view(ct.id);
    if (v.pos.x != p.x || v.pos.y != p.y)  // the free-position search moved it off a blocked centroid
        mode.primary().set_position(ct.h, Vec3{v.pos.x, v.pos.y, map_state_.map.terrain.sample_height(v.pos.x, v.pos.y)});
    return true;
}

void TacticalBattle::mv_team_shape(const Unit& u) {
    // s78n t14 (FIGHTER_FLYING §7.2): Rows reads each member's half-extents 0x396b70 / 0x396a30 (unit_half_extents),
    // Dartboard member 0's type half-extents 0x371be0 (type_half_extents).
    if (space_ || !movement_ || !movement_->has_unit(u.id)) return;
    float hx = 0.0f, hy = 0.0f, thx = 0.0f, thy = 0.0f;
    unit_half_extents(u, hx, hy);
    type_half_extents(u.type, thx, thy);
    (void)movement_->set_team_member_shape(u.id, hx, hy, thx, thy);
}

float TacticalBattle::drop_yaw(uint8_t side) const {
    if (side >= side_count()) return 0.0f;  // third players: no record written (skirmish slots 2.. have one)
    const Vec3 f = deployment_.drop_facing[side];
    return f.x == 0.0f && f.y == 0.0f ? 0.0f : yaw_of(f);
}

Vec3 TacticalBattle::player_drop_facing(int32_t player) const {
    for (uint8_t side = 0; side < side_count(); ++side) {
        if (side_player(side) != player) continue;
        const Vec3 f = deployment_.drop_facing[side];
        return f.x == 0.0f && f.y == 0.0f ? facing_of_yaw(0.0f) : f;
    }
    return facing_of_yaw(0.0f);  // a third player: no record written (yaw 0)
}

bool find_free_placement(float px, float py, const FreePlacementBox& local, std::span<const FreePlacementBox> blockers, float radius,
                         float& out_x, float& out_y, float start_deg, const std::function<bool(float x, float y)>& accept) {
    const float step = 1.2f * std::max(std::fabs(local.max_x - local.min_x), std::fabs(local.max_y - local.min_y));
    for (float r = 0.0f; r < radius; r += step) {
        for (int32_t k = 0; k <= 16; ++k) {
            float sn = 0.0f, cs = 1.0f;
            dmath::sincos((start_deg + static_cast<float>(k) * 22.5f) * (dmath::kPiF / 180.0f), sn, cs);
            const float qx = px + r * cs, qy = py + r * sn;
            const FreePlacementBox q{qx + local.min_x, qy + local.min_y, qx + local.max_x, qy + local.max_y};
            bool blocked = accept && !accept(qx, qy);
            for (const FreePlacementBox& o : blockers)
                if (q.min_x < o.max_x && o.min_x < q.max_x && q.min_y < o.max_y && o.min_y < q.max_y) {
                    blocked = true;
                    break;
                }
            if (!blocked) {
                out_x = qx;
                out_y = qy;
                return true;
            }
            if (r == 0.0f) break;  // the centre is one test
        }
        if (!(step > 0.0f)) break;
    }
    return false;
}

bool TacticalBattle::space_member_spots(TacticalMode& mode, const Participant& p, float x, float y, std::vector<Vec3>& out) const {
    out.clear();
    const objects::GameObjectTypes& types = catalog_->types();
    const std::vector<uint32_t> members = spawn_types(p);
    const Vec3 at{x, y, 0.0f};
    if (members.size() <= 1) {  // a single unit: at P
        out.assign(members.size(), at);
        return true;
    }
    auto has_model = [&](uint32_t t) {
        std::string_view v = types.get(t, objects::tags::Space_Model_Name);
        while (!v.empty() && (v.front() == ' ' || v.front() == '\t' || v.front() == '\r' || v.front() == '\n')) v.remove_prefix(1);
        return !v.empty();
    };
    constexpr uint64_t kLayer20 = 0x20;  // Space_Layer 0x20: placed at P, never a blocker
    // Member boxes first: a member whose model is named but not loaded sends the whole drop to the rows of 6 [port].
    std::vector<FreePlacementBox> local(members.size());
    std::vector<uint8_t> at_p(members.size(), 0);
    for (size_t i = 0; i < members.size(); ++i) {
        const uint32_t t = members[i];
        if (t >= types.size() || !has_model(t) || types.get(t, objects::tags::Space_Layer) == kLayer20) {
            at_p[i] = 1;
            continue;
        }
        const BattleCatalog::ModelInfo* m = catalog_->model_info(t, true);
        if (!m || !m->has_bounds) return false;
        local[i] = {m->min[0], m->min[1], m->max[0], m->max[1]};
    }
    // Blockers: the object tree (all owners): live, not dying, not Is_Decoration, no TRANSPORT_LANDING / LAND_OBSTACLE /
    // PROJECTILE, Space_Layer != 0x20, with a model; their tree box in x / y [M: the type byte +0x3e test is not applied].
    const objects::ObjectStore& st = mode.primary();
    std::vector<FreePlacementBox> blockers;
    for (const objects::ObjectHandle h : st.all_objects()) {
        if (!st.alive(h) || st.dying(h)) continue;
        const objects::TypeIndex t = st.type(h);
        if (t >= types.size() || types.get(t, objects::tags::Is_Decoration) || !has_model(t)) continue;
        if (st.has_behavior(h, objects::beh::TransportLanding) || st.has_behavior(h, objects::beh::LandObstacle) ||
            st.has_behavior(h, objects::beh::Projectile))
            continue;
        if (types.get(t, objects::tags::Space_Layer) == kLayer20) continue;
        const tactical::Aabb b = mode.bounds_of(h);
        blockers.push_back({b.min.x, b.min.y, b.max.x, b.max.y});
    }
    // Members one at a time: each placed member blocks the later ones.
    for (size_t i = 0; i < members.size(); ++i) {
        if (at_p[i]) {
            out.push_back(at);
            continue;
        }
        float qx = 0.0f, qy = 0.0f;
        if (!find_free_placement(x, y, local[i], blockers, 2500.0f, qx, qy)) {
            qx = x;  // none: (0, 0, 0), replaced by P (z 0)
            qy = y;
        }
        out.push_back(Vec3{qx, qy, 0.0f});
        blockers.push_back({qx + local[i].min_x, qy + local[i].min_y, qx + local[i].max_x, qy + local[i].max_y});
    }
    return true;
}

std::vector<LandDropRadiusObject> TacticalBattle::land_drop_radius_objects(const objects::ObjectStore& st, int32_t player) const {
    std::vector<LandDropRadiusObject> radius;
    if (!catalog_) return radius;
    const objects::GameObjectTypes& types = catalog_->types();
    for (const objects::ObjectHandle h : st.all_objects()) {  // GOM order
        // 4. radius inputs (GOM list +0x2f0): dying / removing (+0x3a0 & 0x42) skipped.
        if (!st.alive(h) || !st.active(h)) continue;
        const objects::TypeIndex t = st.type(h);
        if (t >= types.size()) continue;
        const int32_t o = st.owner(h);
        const Vec3 q = st.position(h);
        LandDropRadiusObject ro;
        ro.x = q.x;
        ro.y = q.y;
        ro.allied = o >= 0 && (o == player || !combat_->is_enemy(player, o));  // 0x2823c0 / 0x39a230
        ro.enabling = types.get(t, objects::tags::Reinforcement_Enabling_Radius);
        ro.prevention = types.get(t, objects::tags::Reinforcement_Prevention_Radius);
        ro.powered = st.has_behavior(h, objects::beh::Powered);
        ro.owner_base_power = o >= 0 && combat_->has_base_power(o);
        if (ro.enabling > 0.0f || ro.prevention > 0.0f) radius.push_back(ro);
    }
    return radius;
}

// ---- land drop validity (header; TACTICAL_GAPS §4.2.1 tests 1-4, §4.2.2 items 2-4) ----
bool TacticalBattle::land_drop_valid(const TacticalMode& mode, int32_t player, objects::ObjectId key, float x, float y, bool human,
                                     bool use_reinforcement_points) const {
    if (space_ || !movement_) return true;  // land only
    if (!std::isfinite(x) || !std::isfinite(y)) return false;
    const ReinforcementDrop drop{parts_, player, key, x, y};
    const Participant* part = drop.reserve();
    if (!part) return false;
    const float yaw = drop_yaw(part->side);
    const LandDropLayout lay = land_drop_layout(land_drop_shape(part->type), x, y, yaw);
    const objects::GameObjectTypes& types = catalog_->types();
    const objects::ObjectStore& st = mode.primary();
    const mv::PassabilityGrid& grid = movement_->grid();
    float mn[2], mx[2];
    const bool box = map_state_.map.playable_box(mn, mx);
    // 1-2. passable for the member's movement class (inside the playable box [port]); not fogged for the player.
    const auto clear = [&](const LandDropSlot& s) {
        const mv::UnitDesc md = mv::unit_desc_from_type(types, s.type);
        return grid.passable_world({s.x, s.y}, movement_->classes().mask(md.movement_class)) &&
               !fog_point_fogged(player, s.x, s.y, true);
    };
    if (!land_slots_valid(lay, box, mn, mx, types.size(), clear)) return false;
    return drop.land_clear(lay, yaw, st.all_objects(), land_drop_radius_objects(st, player), use_reinforcement_points,
                           [&](objects::ObjectHandle h, DropBox& box_out) { return land_drop_blocker(st, h, human, box_out); });
}

bool TacticalBattle::land_drop_blocker(const objects::ObjectStore& st, objects::ObjectHandle h, bool human, DropBox& xb) const {
    static const objects::BehaviorTypeId kMine = objects::behavior_type_id("PROXIMITY_MINE");
    static const objects::BehaviorTypeId kLanding = objects::behavior_type_id("TRANSPORT_LANDING");
    if (!st.alive(h)) return false;
    const objects::GameObjectTypes& types = catalog_->types();
    const objects::TypeIndex t = st.type(h);
    if (t >= types.size()) return false;
    const Vec3 q = st.position(h);
    // a1h t06 (§4.2.2 item 4): the object tree GOM +0xd8 - Collidable_By_Projectile_Living (a death clone: _Dead),
    // any owner; never proximity mines; an AI issuer ignores movers; a human issuer ignores landing transports (item 3).
    if (!types.get(t, st.dying(h) ? objects::tags::Collidable_By_Projectile_Dead : objects::tags::Collidable_By_Projectile_Living)) return false;
    if (kMine != objects::kNoBehavior && st.has_behavior(h, kMine)) return false;
    const bool obstacle = st.has_behavior(h, objects::beh::LandObstacle);
    if (!human && st.has_behavior(h, objects::beh::Locomotor) && !obstacle) return false;
    // a1i t05 (A1_READINGS §35.4 item 2): a persistent cinematic landing (pack +0xc9) still blocks a human drop.
    if (human && kLanding != objects::kNoBehavior && st.has_behavior(h, kLanding) && !st.landing_persist(h)) return false;
    // Footprint 0x38de80: centre + R(yaw)(Custom_Hard_X/YExtent_Offset) x Scale_Factor, half extents 0x371be0, along yaw.
    const Vec3 f = st.facing(h);
    xb = DropBox{};
    xb.yaw_deg = f.x == 0.0f && f.y == 0.0f ? 0.0f : yaw_of(f);
    const float sc = types.scale_factor(t);
    const float ox = types.get(t, objects::tags::Custom_Hard_XExtent_Offset) * sc, oy = types.get(t, objects::tags::Custom_Hard_YExtent_Offset) * sc;
    float sn = 0.0f, cs = 1.0f;
    dmath::sincos(xb.yaw_deg * (dmath::kPiF / 180.0f), sn, cs);
    xb.cx = q.x + ox * cs - oy * sn;
    xb.cy = q.y + ox * sn + oy * cs;
    // a1i t05 (§35.4 item 1, 0x396850 rule 2): a Deploys type with a locomotor while it deploys / is deployed uses
    // its deployed extents. s78n t10 (TACTICAL_COMBAT §5.4.6 item 4.3): Walk state 0x18 Deploying or 0x19 Deployed of
    // a movement-backed unit (as unit_half_extents), else [port] DEPLOY active. [M, not ported] a land squad
    // container's joint box as a blocker (whether 0x3b6170's tree query returns containers was not traced).
    bool dep = false;
    if (types.get(t, objects::tags::Deploys) && st.has_behavior(h, objects::beh::Locomotor)) {
        if (movement_ && movement_->has_unit(st.id(h))) {
            const mv::LocoState ds = movement_->deploy_state(st.id(h));
            dep = ds == mv::LocoState::WalkDeploying || ds == mv::LocoState::WalkDeployed;
        } else {
            dep = abilities_ && abilities_->deployed(st.id(h));
        }
    }
    if (dep)
        sim::drop_deployed_extents(types, catalog_, t, xb.hx, xb.hy);
    else
        sim::drop_half_extents(types, catalog_, t, xb.hx, xb.hy);
    return true;
}

bool TacticalBattle::setup_drop_clear(const TacticalMode& mode, objects::ObjectId unit, float x, float y) const {
    if (space_ || !movement_) return true;  // land only
    if (!std::isfinite(x) || !std::isfinite(y)) return false;
    const objects::ObjectStore& st = mode.primary();
    const objects::ObjectHandle uh = st.find(unit);
    if (!st.alive(uh)) return true;
    const objects::TypeIndex ut = st.type(uh);
    if (ut >= catalog_->types().size()) return true;
    DropBox slot{x, y, 0.0f, 0.0f, 0.0f};
    sim::drop_half_extents(catalog_->types(), catalog_, ut, slot.hx, slot.hy);
    for (const objects::ObjectHandle h : st.all_objects()) {  // GOM order
        if (h == uh) continue;  // a member of the dragged group (param_11)
        DropBox xb;
        if (!land_drop_blocker(st, h, true, xb)) continue;
        if (drop_boxes_overlap(slot, xb)) return false;
    }
    return true;
}

}  // namespace alamo::sim
