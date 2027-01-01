#include "movement_system_internal.hpp"

namespace alamo::tactical::movement {

// ---- s78n t20 (MOVEMENT §1.5.1): the Path Around call of the dynamic land pathfinder ----

uint32_t MovementSystem::starved_partner_count(const Unit& u) const {
    uint32_t n = 0;
    for (const CollisionObject& c : coll_.list())
        if (c.kind == CollisionKind::MovingVsMoving && c.state == CollisionState::Starved && (c.master == 0 ? c.a : c.b) == u.d.id) ++n;
    return n;
}

bool MovementSystem::master_list_partner(const Unit& u, const Unit& o) const {
    for (const CollisionObject& c : coll_.list()) {
        if (c.kind != CollisionKind::MovingVsMoving || (c.state != CollisionState::Pass && c.state != CollisionState::Starved)) continue;
        const ObjectId mid = c.master == 0 ? c.a : c.b, sid = c.master == 0 ? c.b : c.a;
        if (mid == u.d.id && sid == o.d.id) return true;
    }
    return false;
}

bool MovementSystem::shares_open_record(const Unit& u, const Unit& o) const {
    // record vf +0x58: MovingVsStopped state 0 / 1, MovingVsMoving state 0 / 1 / 4 (Pass)
    for (const CollisionObject& c : coll_.list()) {
        if (!((c.a == u.d.id && c.b == o.d.id) || (c.a == o.d.id && c.b == u.d.id))) continue;
        if (c.kind == CollisionKind::StoppedVsStopped) return false;
        return c.state == CollisionState::Active || c.state == CollisionState::PathAround || c.state == CollisionState::Pass;
    }
    return false;
}

uint8_t MovementSystem::unit_relation(const Unit& p0, const Unit& p1, bool own_clause) const {
    RelationInput in;
    in.p0_moving = unit_moving(p0);
    if (!in.p0_moving) return kRelStanding;
    in.p0_cap = record_cap(p0);
    in.h0 = wanted_dir(p0);
    in.h1 = wanted_dir(p1);
    const auto speed = [this](const Unit& x) { return x.in_formation && x.formation_speed < kInf ? x.formation_speed : walk_max_speed(x); };
    in.v0 = speed(p0);
    in.v1 = speed(p1);
    in.rel = p1.m.pos - p0.m.pos;
    in.hw1 = half_width(p1);
    for (const CollisionObject& c : coll_.list()) {
        if (!((c.a == p0.d.id && c.b == p1.d.id) || (c.a == p1.d.id && c.b == p0.d.id))) continue;
        in.own_record = own_clause && c.kind == CollisionKind::MovingVsMoving &&
                        (c.state == CollisionState::Active || c.state == CollisionState::PathAround || c.state == CollisionState::Pass);
        break;
    }
    return relation_code(in);
}

FootRect MovementSystem::unit_swept_box(const Unit& o, const Unit& u, uint8_t rel) const {
    SweptInput in;
    in.pos = o.m.pos;
    in.yaw = o.m.yaw;
    const V2 h = foot_half(o);
    in.hx = h.x;
    in.hy = h.y;
    std::vector<V2> poly;
    if (unit_moving(o)) {
        // turning in place by more than 10 degrees: a square along its wanted facing
        V2 wanted{};
        if (o.m.state == LocoState::WalkStartTurn) wanted = wanted_dir(o);
        else if (o.aturn != LocoState::None) wanted = dir_from_deg(o.turn_to);
        else if (o.fturn) wanted = dir_from_deg(land_wanted_yaw(o));
        if (length_sq(wanted) > 0.0f && std::fabs(wrap_deg(heading_deg(wanted) - o.m.yaw)) > 10.0f) {
            in.turning = true;
            in.wanted = wanted;
        } else {
            // closing on the pathing unit: swept along its path by L = min(max(0, (d - r_u - r_o) / c), 30 x
            // MovingVsMovingLookAheadTime) frames x its max speed; in relation 0x10 / 0x20 on its final leg: the whole path
            const float vo = walk_max_speed(o), vu = walk_max_speed(u);
            const V2 to_u = u.m.pos - o.m.pos;
            const V2 rel_v = dir_from_deg(o.m.yaw) * vo - dir_from_deg(u.m.yaw) * vu;
            const float closing = dot(rel_v, normalize_retail(to_u));
            stack_points(o, poly);
            if ((rel == kRelSameWay || rel == kRelSameWaySlower) && near_path_end(o)) {
                in.sweep = path_length(poly);
            } else if (vo > 0.0f && vu > 0.0f && closing > 0.0f) {
                const float frames = std::min(std::max(0.0f, (length(to_u) - foot_radius(u) - foot_radius(o)) / closing),
                                              30.0f * cfg_.constants.moving_vs_moving_look_ahead_time);
                in.sweep = frames * vo;
            }
            in.poly = poly;
        }
    }
    return swept_box(in);
}

// Obstacle set 0x67d580 (MOVEMENT §1.5.1 item 3) over the layer objects around u, ascending id. Never: u itself, anything
// u can crush, a pair that fails the class table, [port] a gated pair (its own garrison host). Always: the forced id.
// Mask bit 0 (u Infantry or Giant): Infantry-class objects not in a hero clash are no obstacles. Otherwise by the
// relation code of (object, u): standing -> an obstacle, subject to `flags` (1: a non-enemy only when it shares an
// undecided / detouring record with u; 2: the same for every standing unit; 4: the obstacle classes 2 - 4 are ignored;
// a deployed / deploying unit always is one); held, head-on, crossing, same way and slower -> an obstacle; same way and
// not slower -> ignored, unless it is on its final leg, not behind u's facing and the pair has such a record. s78n t23
// (MOVEMENT §5.4.6): the slaves of u's MovingVsMoving records in state 4 (Pass) where u is the master are always obstacles;
// mov1 t01 (BKR1 Q1 [H]): so are the slaves of u's state-15 (Starved) records where u is the master (0x505630).
void MovementSystem::around_obstacles(const Unit& u, const Unit* forced, uint8_t flags, float half, std::vector<AroundObstacle>& out,
                                      std::vector<uint32_t>& ids) const {
    out.clear();
    ids.clear();
    std::vector<uint32_t> cand;
    layer_box_query(u.m.pos, half, cand);
    const int32_t cu = u.d.collision_class;
    const bool skip_infantry = cu == kUccInfantry || cu == kUccGiantVehicle;
    const V2 fu = dir_from_deg(u.m.yaw);
    for (uint32_t ci : cand) {
        const Unit& o = units_[ci];
        if (o.d.id == u.d.id) continue;
        const uint8_t rel = unit_relation(o, u);
        const bool is_forced = (forced && forced->d.id == o.d.id) || master_list_partner(u, o);
        if (!is_forced) {
            if (crushes(u, o) || !collision_classes_interact(cu, o.d.collision_class) || pair_gated(u, o)) continue;
            if (skip_infantry && o.d.collision_class == kUccInfantry && !o.ci.hero_clash) continue;
            if (rel == kRelStanding) {
                const bool deployed = o.deploy == LocoState::WalkDeploying || o.deploy == LocoState::WalkDeployed;
                if (!deployed) {
                    const int32_t co = o.d.collision_class;
                    if ((flags & 4u) && co >= kUccLowObstacle && co <= kUccHighObstacle) continue;
                    const bool open_only = (flags & 2u) || ((flags & 1u) && !hostile(u.d.owner, o.d.owner));
                    if (open_only && !shares_open_record(u, o)) continue;
                }
            } else if (rel == kRelSameWay) {
                if (!(near_path_end(o) && !(dot(o.m.pos - u.m.pos, fu) < 0.0f) && shares_open_record(u, o))) continue;
            }
        }
        AroundObstacle ob;
        ob.id = o.d.id;
        ob.shape = unit_swept_box(o, u, rel);
        ob.foot_hx = foot_half(o).x;
        ob.front_free = rel == kRelHeld || rel == kRelHeadOn || rel == kRelCrossing || rel == kRelSameWaySlower;
        out.push_back(ob);
        ids.push_back(ci);
    }
}

// bkm1 t07 (MOVEMENT §3.5.2 G, §4.6.2): a new order that is not planned yet (need_path) leaves the old order path as
// the stack's kind-1 record until the plan's stack reset, so it is the base too.
bool MovementSystem::around_base(const Unit& u, std::vector<V2>& scratch, std::span<const V2>& base, uint32_t& cur) const {
    if (!u.has_goal || u.m.next == 0 || u.m.next >= u.m.path.size()) return false;  // a kind-1 record
    if (!u.pushed) {
        base = u.m.path;
        cur = u.m.next - 1;
    } else {
        // s78n t23 step 0 (§1.5.1 item 2, t21 review item 4): a top record left on its last waypoint (a cut, finished at
        // the walk step) fails
        if (u.push_next == 0 || u.push_path.empty() || u.push_next >= u.push_path.size()) return false;
        scratch = u.push_path;
        const V2 dir = normalize_retail(u.m.path[u.m.next] - u.m.path[u.m.next - 1]);
        scratch.push_back(scratch.back() + dir);  // 1 unit past its end along the order path's current segment
        base = scratch;
        cur = u.push_next - 1;
    }
    return static_cast<size_t>(cur) + 1 < base.size();
}

// 0x67d580(request, object, 1) - the goal-spot filter of 0x679aa0 (MOVEMENT §5.4.7 "Rejoin candidates of a
// kind-3 Path Around" item 2; relation mask 0x10): never an obstacle - u, anything u crushes, a class-exempt or gated
// pair; always - the forced object, the slaves of u's Pass / Starved records where u is master; then by the relation (object, u): standing, held, head-on, crossing, same
// way slower -> an obstacle; same way not slower -> not, unless it is on its final approach, not behind u's facing and
// the pair has an undecided / detouring record. Infantry are obstacles here even for an Infantry / Giant u (the mask
// has no bit 0).
bool MovementSystem::goal_obstacle(const Unit& u, const Unit& o, const Unit* forced) const {
    if (o.d.id == u.d.id) return false;
    if (crushes(u, o) || !collision_classes_interact(u.d.collision_class, o.d.collision_class) || pair_gated(u, o)) return false;
    // s78o (MOVEMENT §5.4.7 "Rejoin candidates" item 2): the forced object (0x67d580's object argument, a flag-1
    // detour's obstacle) is an obstacle before the partner and relation tests (today only MvM detours pass flag 1, and
    // their obstacle is a MovingVsMoving partner already)
    // mov1 t01 (BKR1_RE_ANSWERS Q1 [H]): the "always" list of 0x67d580 is the forced list (the forced id plus
    // 0x505e10, the slaves of u's Pass records) and the 0x505630 partners (the S of u's Starved records), not any MvM partner
    if (forced && o.d.id == forced->d.id) return true;
    if (master_list_partner(u, o)) return true;
    if (unit_relation(o, u) != kRelSameWay) return true;
    return near_path_end(o) && !(dot(o.m.pos - u.m.pos, dir_from_deg(u.m.yaw)) < 0.0f) && shares_open_record(u, o);
}

// 0x679aa0: the candidate is taken at the nearest passable point Q of the unit's region within LandDestinationProximity
// (60), when the unit's rectangle placed at Q, axis along Q - E (its facing when zero), overlaps no layer object that
// the goal-spot filter counts as an obstacle (goal_obstacle). mov2 t08 (legacy docs/re/MOV2_T05_TERRAIN_STOPS.md [H]):
// with a tracker (goals 2 - 11 of a Path Around: the window the last failed goal built) the objects met are the
// tracker's (their tracker rectangles, 0x6b4cb0), not the layer's; a rejected candidate is not a goal.
bool MovementSystem::rejoin_accept(const Unit& u, V2 cand, V2 path_end, V2& q, const Unit* forced, const RejoinTracker* trk) const {
    q = cand;
    const int32_t comp = regions_.component_at(u.slot, world_to_cell(u.m.pos.x), world_to_cell(u.m.pos.y));
    const int32_t cx = world_to_cell(cand.x), cy = world_to_cell(cand.y);
    if (!grid_.passable_cell(cx, cy, u.lp.mask) || (comp >= 0 && regions_.component_at(u.slot, cx, cy) != comp)) {
        const float reach = cfg_.constants.land_destination_proximity;
        if (comp < 0 || !snap_to_component(grid_, regions_, cand, u.lp.mask, comp, static_cast<int32_t>(reach / kCellSize), q)) return false;
        if (distance(q, cand) > reach) return false;
    }
    FootRect r = foot_at(u, q);
    const V2 axis = normalize_retail(q - path_end);
    if (length_sq(axis) > 0.0f) r.a = axis;
    if (trk && trk->set) {
        for (size_t i = 0; i < trk->rects.size(); ++i) {
            const Unit& o = units_[trk->units[i]];
            if (o.d.id != u.d.id && foot_overlap(r, trk->rects[i]) && goal_obstacle(u, o, forced)) return false;
        }
        return true;
    }
    std::vector<uint32_t> near_units;
    layer_box_query(q, foot_radius(u), near_units);
    for (uint32_t ci : near_units) {
        const Unit& o = units_[ci];
        if (o.d.id != u.d.id && foot_overlap(r, foot_of(o)) && goal_obstacle(u, o, forced)) return false;
    }
    return true;
}

bool MovementSystem::rejoin_search(const Unit& u, std::span<const V2> base, uint32_t cur, float d,
                                   const std::function<int(const Rejoin&)>& fn, const Unit* forced, const RejoinTracker* trk) const {
    // 0x675ed0: at most 11 accepted goals (0x676020 cmp r12d, 0xa); the generator itself has no count
    // limit: retail MOVEMENT §1.5.1 (0x675ed0: at most 11 rejoin goals)
    constexpr uint32_t kMaxGoals = 11;
    uint32_t goals = 0;
    int verdict = kRejoinNext;
    const auto offer = [&](const Rejoin& r) {
        if (goals++ >= kMaxGoals) {
            verdict = kRejoinFail;
            return true;
        }
        verdict = fn(r);
        return verdict != kRejoinNext;
    };
    const V2 end = base.back();
    // (a) along the base path, from the unit's progress + D + 2.0 in steps of 10 to the path end (no count limit)
    std::vector<RejoinPoint> pts;
    rejoin_on_path(base, cur, u.m.pos, d, UINT32_MAX, pts);
    for (const RejoinPoint& p : pts) {
        Rejoin r;
        r.on_path = !u.pushed;
        r.resume = u.pushed ? u.m.next : p.next;  // (a detour off an older collision path resumes the order path by its lines)
        if (rejoin_accept(u, p.p, end, r.q, forced, trk) && offer(r)) return verdict == kRejoinTaken;
    }
    // 0x679e20: a land path from the end E to the spot no longer than 2 x the straight line
    LandPathScratch sc;
    const auto reachable = [&](V2 spot) {
        if (line_passable(grid_, end, spot, u.lp.mask)) return true;
        LandPathRequest q;
        q.start = end;
        q.goal = spot;
        q.mask = u.lp.mask;
        q.snap_goal = false;
        LandPath lp;
        find_land_path(grid_, regions_, q, sc, lp);
        return lp.ok && path_length(lp.points) <= 2.0f * distance(end, spot);
    };
    // (b) past the end E: toward the unit's target up to its distance, else along the last segment up to
    // LandTemporaryDestinationProximity (20), in steps of 10; each step 0x679aa0 and 0x679e20 - a failed 0x679e20 ends (b)
    V2 dir = normalize_retail(base[base.size() - 1] - base[base.size() - 2]);
    float limit = cfg_.constants.land_temporary_destination_proximity;
    if (u.ci.target >= 0 && length_sq(u.ci.target_pos - end) > 0.0f) {
        dir = normalize_retail(u.ci.target_pos - end);
        limit = distance(u.ci.target_pos, end);
    }
    if (!(length_sq(dir) > 0.0f)) dir = dir_from_deg(u.m.yaw);
    const uint32_t past = u.pushed ? u.m.next : static_cast<uint32_t>(u.m.path.size());
    for (float s = 10.0f; s <= limit; s += 10.0f) {
        const V2 spot = end + dir * s;
        Rejoin r;
        r.resume = past;
        r.src = 1;
        if (!rejoin_accept(u, spot, end, r.q, forced, trk)) continue;
        if (!reachable(spot)) break;
        if (offer(r)) return verdict == kRejoinTaken;
    }
    // (c) the ring search 0x440f90 around E (full circle from dir; occupancy margin max(6 x FormationSpacing, 0.25 r_u);
    // any layer object but u occupies): each free reachable spot not behind E along dir is a goal, in ring order (the
    // search resumes after a goal that fails); 0x679e20 only, not 0x679aa0. The rings exhausted fail the call.
    const float ru = foot_radius(u);
    const float reach = ru + std::max(6.0f * u.d.formation_spacing, 0.25f * ru);
    const int32_t comp = regions_.component_at(u.slot, world_to_cell(u.m.pos.x), world_to_cell(u.m.pos.y));
    std::vector<uint32_t> occ;
    RingSetup ring;
    ring.centre = end;
    ring.dir = dir;
    ring.r = ru;
    V2 spot;
    const bool stopped = ring_search(
        ring,
        [&](V2 p, uint32_t) {
            const int32_t cx = world_to_cell(p.x), cy = world_to_cell(p.y);
            if (!grid_.in_range(cx, cy) || !grid_.passable_cell(cx, cy, u.lp.mask)) return false;
            if (comp >= 0 && regions_.component_at(u.slot, cx, cy) != comp) return false;
            if (dot(p - end, dir) < 0.0f) return false;
            layer_box_query(p, reach + 1.0f, occ);
            for (uint32_t ci : occ)
                if (units_[ci].d.id != u.d.id && ring_blocked(p, reach, foot_of(units_[ci]))) return false;
            if (!reachable(p)) return false;
            Rejoin r;
            r.q = p;
            r.resume = past;
            r.src = 2;
            return offer(r);
        },
        spot);
    return stopped && verdict == kRejoinTaken;
}

std::vector<MovementSystem::RejoinGoal> MovementSystem::rejoin_goals(ObjectId id, float d, uint32_t fail_at,
                                                                    ObjectId forced) const {
    std::vector<RejoinGoal> out;
    const Unit* u = unit_ptr(id);
    if (!u) return out;
    const Unit* f = forced != 0 ? unit_ptr(forced) : nullptr;
    std::vector<V2> scratch;
    std::span<const V2> base;
    uint32_t cur = 0;
    if (!around_base(*u, scratch, base, cur)) return out;
    (void)rejoin_search(*u, base, cur, d, [&](const Rejoin& r) {
        out.push_back({r.q, r.src});
        return fail_at != 0 && out.size() == fail_at ? kRejoinFail : kRejoinNext;
    }, f);
    return out;
}

bool MovementSystem::debug_coast(ObjectId id, bool spent_push) {
    Unit* u = unit_ptr(id);
    if (!u || !u->d.team_container || !(u->m.speed > 0.0f)) return false;
    u->coast = true;
    if (spent_push) {
        const V2 at = u->m.pos;
        u->pushed = true;
        u->push_path = {at - dir_from_deg(u->m.yaw) * 10.0f, at};
        u->push_next = 2;
        u->push_frac.assign(2, 1.0f);
        u->push_turn_done = false;
        u->push_kind = 1;
        u->push_tags.clear();
    }
    return true;
}

bool MovementSystem::spare_point(const Unit& a, const Unit& b, V2& v) const {
    v = V2{};
    std::vector<V2> scratch;
    std::span<const V2> base;
    uint32_t cur = 0;
    if (!around_base(a, scratch, base, cur)) return false;
    const V2 dd = a.m.pos - b.m.pos;
    const float dz = a.z - b.z;
    const float d = std::sqrt(dd.x * dd.x + dd.y * dd.y + dz * dz) + foot_radius(a) + foot_radius(b);
    return rejoin_search(a, base, cur, d, [&](const Rejoin& r) {
        v = r.q;
        return kRejoinTaken;
    });
}

// Path Around 0x5c80e0 (MOVEMENT §1.5.1). The detour goes on top of the unit's path stack; the ordered path stays
// underneath, untouched, and resumes at the first waypoint line not yet crossed when the detour ends (pop_top). The
// complexity (the vertex count of every A* pass) goes to the quota counter. [port] not modelled: the escape vertices of
// a start inside a same-way obstacle and the formation-path refusal 0x41cf40 (the terrain corners are 0x677e40's
// with the concave candidates and the pruning masks, terrain_corners). Kind 3 (TerrainCollision, no obstacle) adds 40.0 to D and skips the last-point drop.
// ("Crosses an obstacle" = the segment meets its tracker rectangle, touching counts: §1.5.1 item 4a, path_around.cpp.)
bool MovementSystem::path_around(const CollisionObject& c, Unit& u, const Unit* o, bool flag, uint8_t kind, uint8_t flags,
                                 uint32_t frame, std::vector<V2>* probe, float probe_d) {
    const MovementConstants& k = cfg_.constants;
    if (!(walk_max_speed(u) > 0.0f)) return false;
    std::vector<V2> scratch;
    std::span<const V2> base;
    uint32_t cur = 0;
    if (!around_base(u, scratch, base, cur)) return false;
    // Distance D past which the detour rejoins the path
    const float ru = foot_radius(u);
    float d = ru;
    FootRect obox{};
    if (o) {
        obox = unit_swept_box(*o, u, unit_relation(*o, u));
        const float ro = foot_radius(*o);
        if (!flag) {
            V2 exit;
            if (ray_leaves_rect(obox, u.m.pos, wanted_dir(u), exit)) d = distance(exit, u.m.pos) + ru;
            else d = distance(u.m.pos, o->m.pos) + ru + ro;
        } else {
            const V2 front = obox.c + obox.a * obox.hx;
            d = std::max(distance(u.m.pos, o->m.pos), distance(front, u.m.pos)) + ru + ro;
        }
    }
    if (kind == 3) d += 40.0f;  // s78n t24 (§1.5.1 item 1, §5.4.7 item 3.5): TerrainCollision, D = r_u + 40
    if (probe) d = probe_d;     // 0x685490 computes its own D
    // The obstacle set, once for the call: every layer object the largest window can reach (the rejoin point lies within
    // D + the candidates' reach of the unit; the window adds its bound, its growth and the retries)
    std::vector<AroundObstacle> obs;
    std::vector<uint32_t> obs_units;
    around_obstacles(u, flag ? o : nullptr, flags, d + 160.0f + 40.0f * kCellSize, obs, obs_units);
    const V2 hu = foot_half(u);
    // s78n t23 (MOVEMENT §5.4.6, record vf +0x80 0x67ee60): a MovingVsMoving record in state 4 (Pass) refuses a detour
    // whose first segment makes more than 120 degrees with u's facing; the call then fails
    const bool refuse_back = c.kind == CollisionKind::MovingVsMoving && c.state == CollisionState::Pass;
    bool searched = false, done = false;
    RejoinTracker trk;  // the goal loop's tracker, kept from one failed goal to the next
    rejoin_search(u, base, cur, d, [&](const Rejoin& rj) {
        AroundRequest q;
        q.start = u.m.pos;
        q.goal = rj.q;
        q.mask = u.lp.mask;
        q.giant = u.d.collision_class == kUccGiantVehicle;
        q.f = std::max(u.d.box_expansion, 0.0f);
        q.grow = half_width(u) + 0.5f;
        q.tracker = std::min(hu.x, hu.y) + 0.5f + q.f;
        q.mover_hx = hu.x;
        q.obstacles = obs;
        if (height_) q.height = height_;
        AroundResult res;
        searched = true;
        const bool ok = around_search(grid_, k, q, res);
        planning_.land_quota_used += res.complexity;
        // mov2 t08 (legacy docs/re/MOV2_T05_TERRAIN_STOPS.md [H]: one tracker pointer kept across the goals, rebuilt with each window):
        // a goal that builds no window leaves the last window's tracker in place ([port] [M]: an empty one would accept
        // every later candidate)
        if (res.windowed) {
            trk.set = true;
            trk.rects.clear();
            trk.units.clear();
            for (const uint32_t wi : res.window) {
                trk.rects.push_back(rect_grown(obs[wi].shape, q.tracker));
                trk.units.push_back(obs_units[wi]);
            }
        }
        // s78n t24 (§5.4.7 "Rejoin candidates" item 3): an A* failure fails the call; an earlier failure tries the next goal
        if (!ok || res.points.size() < 2) return res.graph ? kRejoinFail : kRejoinNext;
        // Last-point drop: the last corner sees the next original waypoint N -> the rejoin point is removed
        if (kind != 3 && res.points.size() > 2 && rj.on_path && rj.resume < u.m.path.size()) {
            const V2 p = res.points[res.points.size() - 2];
            bool drop = line_passable(grid_, p, u.m.path[rj.resume], u.lp.mask);
            if (drop && flag && o) {
                const V2 front = obox.c + obox.a * obox.hx;
                drop = dot(p - (front - obox.a * (hu.x + foot_half(*o).x)), obox.a) > 60.0f;
            }
            if (drop) res.points.pop_back();
        }
        if (refuse_back && dot(normalize_retail(res.points[1] - res.points[0]), dir_from_deg(u.m.yaw)) < -0.5f)
            return kRejoinFail;  // refused: the search ends, nothing changed
        if (probe) {  // 0x685490's local path - never pushed
            *probe = std::move(res.points);
            done = true;
            return kRejoinTaken;
        }

        // 0x6744a0: the path's id list - every obstacle of the window that is not moving or lies behind the detour's end
        const V2 last = res.points.back();
        const V2 last_dir = normalize_retail(last - res.points[res.points.size() - 2]);
        std::vector<ObjectId> around;
        for (uint32_t wi : res.window) {
            const Unit& w = units_[obs_units[wi]];
            if (!unit_moving(w) || dot(w.m.pos - last, last_dir) < 0.0f) around.push_back(w.d.id);
        }
        (void)claim(u, c, true, frame);  // forced: an owner of higher weight is released
        const uint32_t npts = static_cast<uint32_t>(res.points.size());
        push_top(u, std::move(res.points), 2, kind == 7, c, frame);
        u.push_resume = rj.resume;
        for (const HoldTag& t : res.tags)
            if (t.index < npts) u.push_tags.push_back(t);
        u.around = std::move(around);
        u.around_frame = frame;
        done = true;
        return kRejoinTaken;
    }, flag ? o : nullptr, &trk);  // + the tracker; s78o: a flag-1 call's obstacle is the goal-spot filter's forced object
    if (searched && !probe) ++stats_.dynamic_repaths;
    return done;
}

// mov1 t06 (BKR2_RE_ANSWERS Q3 [H]): 0x685490(record, a, b). D = |X - a| + r_a, X = where a's travel ray leaves
// b's swept rectangle (as Path Around flag 0), 0 when the ray does not leave it (no |a - b| + r_a + r_b fallback). A
// Path Around search with flags 2 and no forced id whose path is never pushed (a probe line). No path, or a without a
// locomotor: false. Then the layer objects in the box of half size max(80, 1.75 D) around a, nearest first (3-D distance,
// strict <: ties keep the box order): the first o != a whose owner is hostile to a's and whose footprint the probe path
// meets (0x441b60, the MovingVsStopped swept test) is the answer - a's formation (none: false) gets a kind-3 attack block
// on o (formation_attacks_, flags 0) and the call is true. No such o: false. b itself is not excluded.
bool MovementSystem::test_step10_probe(ObjectId mover, ObjectId obstacle, uint32_t frame) {
    Unit* a = unit_ptr(mover);
    const Unit* b = unit_ptr(obstacle);
    if (!a || !b) return false;
    for (const CollisionObject& c : coll_.list())
        if (c.kind == CollisionKind::MovingVsStopped && c.a == mover && c.b == obstacle) return mvs_hostile_in_way(c, *a, *b, frame);
    return false;
}

bool MovementSystem::mvs_hostile_in_way(const CollisionObject& c, Unit& a, const Unit& b, uint32_t frame) {
    float d = 0.0f;
    {
        const FootRect obox = unit_swept_box(b, a, unit_relation(b, a));
        V2 exit;
        if (ray_leaves_rect(obox, a.m.pos, wanted_dir(a), exit)) d = distance(exit, a.m.pos) + foot_radius(a);
    }
    std::vector<V2> probe;
    if (!path_around(c, a, &b, false, 4, 2, frame, &probe, d) || probe.size() < 2) return false;
    if (a.d.no_locomotor) return false;
    std::vector<uint32_t> cand;
    layer_box_query(a.m.pos, std::max(80.0f, 1.75f * d), cand);
    const auto dist3 = [&](const Unit& o) {
        const V2 dd = o.m.pos - a.m.pos;
        const float dz = o.z - a.z;
        return std::sqrt(dd.x * dd.x + dd.y * dd.y + dz * dz);
    };
    std::stable_sort(cand.begin(), cand.end(), [&](uint32_t x, uint32_t y) { return dist3(units_[x]) < dist3(units_[y]); });
    for (const uint32_t ci : cand) {
        const Unit& o = units_[ci];
        if (o.d.id == a.d.id || !hostile(a.d.owner, o.d.owner)) continue;
        if (foot_path_contact(probe[0], probe, 1, foot_half(a), foot_of(o), 3.0e38f, kNoFacing,
                              cfg_.constants.approximation_forward_distance,  // mcx4 t11
                              cfg_.constants.thin_cos()) < 0.0f)  // #713
            continue;
        if (a.form_id == 0) return false;  // no formation (pack +0x1f0 null)
        formation_attacks_.push_back({a.d.id, o.d.id});
        return true;
    }
    return false;
}

bool MovementSystem::mvs_path_around(const CollisionObject& c, Unit& a, const Unit& b, uint8_t p, uint32_t frame) {
    return path_around(c, a, &b, false, 4, p, frame) || path_around(c, a, &b, false, 4, static_cast<uint8_t>(p | 4u), frame);
}

// MovingVsStopped decision 0x684f90 (MOVEMENT §5.4.1; a = mover, b = obstacle), first match wins. s78n t20 batch 1: the
// death-clone obstacle clauses of steps 2 and 8 (§5.4.5 item 2). Step 10 is 0x685490 (BKR2 Q3). The spare point 0x5c6ba0 and the Path Around calls are §1.5.1's; §5.4.5 - the target
// clause of step 4, the hero-clash test of step 8 and the crusher's record (set_collision_info gives the target, the
// range, "short-range" and the clash state).
void MovementSystem::mvs_decide(CollisionObject& c, Unit& a, Unit& b, uint32_t frame) {
    using S = CollisionState;
    // 1. the contact test no longer holds
    const float contact = mvs_contact(a, b);
    if (contact < 0.0f) {
        c.state = S::Resolved;
        return;
    }
    const int32_t ca = a.d.collision_class, cb = b.d.collision_class;
    const bool inf_a = ca == kUccInfantry, inf_b = cb == kUccInfantry;
    const bool crush = crushes(a, b);
    // 2. a forced top path (flag 0x20: garrison exit, unload; a collision-owned record on top is not forced), against b with
    // a locomotor or a death clone (s78n t20 batch 1, MOVEMENT §5.4.5 item 2)
    if (a.forced && !a.pushed && a.has_goal && (!b.d.no_locomotor || b.d.death_clone_obstacle)) {
        if (inf_a && inf_b) c.state = S::Repulsion;
        else c.state = push_aside(c, a, b, crush, frame) ? S::Resolved : S::TryAgainLater;
        return;
    }
    // 3. the path was already planned around b after b last changed paths
    if (b.path_change < a.around_frame && std::find(a.around.begin(), a.around.end(), b.d.id) != a.around.end()) {
        c.state = S::Resolved;
        return;
    }
    // 4. tgt := a's current target is b and (a's attack range < b's footprint radius, or a is short-range). An Infantry /
    // Bike mover takes Repulsion at once against Infantry when it is no squad container and (b is none either, or tgt) -
    // or, being Infantry, whenever tgt (a melee squad closing on its target)
    const bool tgt = a.ci.target == b.d.id && (a.ci.attack_range < foot_radius(b) || a.ci.short_range);
    if ((inf_a || ca == kUccBike) && ((inf_b && !a.d.team_container && (!b.d.team_container || tgt)) || (inf_a && tgt))) {
        c.state = S::Repulsion;
        return;
    }
    // 5. a Giant Vehicle that cannot crush pushes infantry / bikes (and anything while it turns in place)
    const bool scat = crush && scatters(b);
    bool push_tried = false;
    if (ca == kUccGiantVehicle && !crush && (inf_b || cb == kUccBike || in_place_turn(a))) {  // vf +0x1b0
        push_tried = true;
        if (push_aside(c, a, b, false, frame)) {
            c.state = S::Resolved;
            return;
        }
    }
    // 6. destination blocked: the early-arrival cut, then Path Around; destination free: Repulsion for two Infantry
    // classes, else Path Around
    bool alt = true;  // mov1 t06 (BKR2 Q3 [H]): false only when step 6 ran the spare-point search and it failed
    if (!crush && destination_blocked(a, b)) {
        bool to_push = false;
        if (side_step_ok(a, b, c)) {
            V2 spare;
            alt = spare_point(a, b, spare);  // 0x5c6ba0: the first accepted rejoin point
            if (early_arrival(a, b, alt, spare, frame)) {
                a.coll_now = true;  // +0x84: the re-routed mover takes a lower target speed at once
                ++stats_.early_arrivals;
                c.state = S::Resolved;
                return;
            }
            to_push = !alt;  // no spare point: straight to step 8
        }
        if (!to_push && mvs_path_around(c, a, b, 0, frame)) {
            c.state = S::PathAround;
            return;
        }
    } else {
        if (inf_a && inf_b) {
            c.state = S::Repulsion;
            return;
        }
        if (!crush && mvs_path_around(c, a, b, 0, frame)) {
            c.state = S::PathAround;
            return;
        }
    }
    // 8. a non-hostile blocker (or one that scatters from the crusher) is pushed - not by a single infantry mover, nor by
    // a bike against infantry, and never a blocker in a hero clash (+0x3b4; only this step tests it). s78n t20 batch 1
    // (MOVEMENT §5.4.5 item 2): any mover pushes a death clone (hostile or not, single infantry included) - it is killed
    const bool friendly = !hostile(a.d.owner, b.d.owner) || scat;
    const bool shove_ok = friendly && !(inf_a && !a.d.team_container) && !(ca == kUccBike && inf_b);
    if ((shove_ok || b.d.death_clone_obstacle) && (!crush || scat) && !b.ci.hero_clash && !push_tried &&
        push_aside(c, a, b, crush, frame)) {
        c.state = S::Resolved;
        return;
    }
    // 9. the crusher drives on (one push attempt per record)
    if (crush) {
        c.state = S::Crusher;
        return;
    }
    // 10. (BKR2_RE_ANSWERS Q3 [H]) only with alt: a pair with a class above Bike takes a second Path
    // Around (0x685920(a, b, 1): standing friends are no obstacles), else 0x685490 - a hostile unit on a probe detour
    // gives a's formation an attack block on it (state 8: max speed, ended at the next service; [port] Resolved at once,
    // one frame early). The step-3 walk-through stand-in is gone; the host issues the attack block from formation_attacks()
    // (TacticalBattle::land_engage_service).
    if (alt && (ca > kUccBike || cb > kUccBike)) {
        if (mvs_path_around(c, a, b, 1, frame)) {
            c.state = S::PathAround;
            return;
        }
        if (mvs_hostile_in_way(c, a, b, frame)) {
            c.state = S::Resolved;
            return;
        }
    }
    // 7 Try Again Later: the mover is held at speed 0 and the record is re-decided every 30 frames
    c.state = S::TryAgainLater;
}

// Per-state service 0x684cf0 (every frame) and the speed answer 0x684660.
void MovementSystem::mvs_service(CollisionObject& c, Unit& a, Unit& b, bool full, uint32_t frame) {
    using S = CollisionState;
    // s78n t23 step 0 (MOVEMENT §5.4.1 driver item 2, t21 review item 5): a state-0 record without quota is not serviced
    // (a state-0 MvS service does nothing - no validity either); it answers max speed meanwhile
    if (c.state == S::Active && !full) {
        ++stats_.quota_deferrals;
        return;
    }
    // s78n t20 (MOVEMENT §5.4.1 "The impassable-cell rule in full" item 1; validity, first in every state): a first, b
    // only when a passed; the unit on an impassable cell is stopped and the record ends (6)
    if (Unit* const s = on_blocked_cell(a) ? &a : on_blocked_cell(b) ? &b : nullptr) {
        collision_stop(*s, c, frame);
        c.state = S::Resolved;
        return;
    }
    if (c.state == S::TryAgainLater) {
        if (mvs_behind(a, b)) {
            c.state = S::Resolved;
            return;
        }
        if (frame >= c.retry) {  // re-decided at most every 30 frames (the first time at once)
            c.retry = frame + 30;
            c.state = S::Active;
        }
    }
    if (c.state == S::Active) {
        if (!full) {  // a retry that came due without quota: decided on a later frame
            ++stats_.quota_deferrals;
            return;
        }
        mvs_decide(c, a, b, frame);
    }
    switch (c.state) {
        case S::PathAround:  // a no longer holds the path made for this record (vf +0x1c0(record id))
            if (!holds_path(a, c)) c.state = S::Resolved;
            else if (!crushes(a, b)) c.speed_a = follow_speed(a, c);  // 0x684660 state 1 -> 0x5c69f0
            break;
        case S::Repulsion:  // the obstacle is behind, or the mover has no path left; the contact is not re-tested
            if (mvs_behind(a, b) || !(a.has_goal || a.pushed)) c.state = S::Resolved;
            break;
        case S::Crusher:  // never re-decided: ends when the contact test fails
            if (mvs_contact(a, b) < 0.0f) c.state = S::Resolved;
            break;
        case S::TryAgainLater:  // speed 0 with no "at once" flag: the mover brakes at its rate
            if (!crushes(a, b)) c.speed_a = 0.0f;
            break;
        default: break;
    }
}

}  // namespace alamo::tactical::movement
