#include "movement_system_internal.hpp"

namespace alamo::tactical::movement {

void MovementSystem::crush_pass(const std::vector<WalkResult>& res) {
    // OI tactical: SquashBehavior (vf6 0x629fa0, §5.5), serial, crushers in ascending id.
    std::vector<uint32_t> cand;
    std::vector<uint8_t> crushed(units_.size(), 0);
    for (size_t ci = 0; ci < units_.size(); ++ci) {
        Unit& cr = units_[ci];
        if (!cr.d.crusher || !res[ci].moved || !ground_collider(cr)) continue;  // crush runs only while the crusher moves
        const float r = std::max(cr.d.radius, 1.0f);
        const Box2 cbox{{cr.m.pos.x - r, cr.m.pos.y - r}, {cr.m.pos.x + r, cr.m.pos.y + r}};
        const tactical::Aabb q{{cbox.min.x, cbox.min.y, -1.0f}, {cbox.max.x, cbox.max.y, 1.0f}};
        cand.clear();
        for (EntityHandle h : tree_.query_aabb(q, QueryFilter{}, qctx_)) {
            const int32_t vi = find(static_cast<ObjectId>(h));
            if (vi >= 0 && static_cast<size_t>(vi) != ci) cand.push_back(static_cast<uint32_t>(vi));
        }
        // Players in index order, then ascending id within a player.
        std::sort(cand.begin(), cand.end(), [this](uint32_t a, uint32_t b) {
            const int32_t oa = units_[a].d.owner, ob = units_[b].d.owner;
            return oa != ob ? oa < ob : units_[a].d.id < units_[b].d.id;
        });
        for (uint32_t vi : cand) {
            Unit& v = units_[vi];
            // s78n t14 part B: a squad container is no victim (its members are; the container is pushed, see resolve_blocker)
            if (crushed[vi] || !crushes(cr, v) || !ground_collider(v) || v.d.team_container) continue;
            const float vr = std::max(v.d.radius, 1.0f);
            const Box2 vbox{{v.m.pos.x - vr, v.m.pos.y - vr}, {v.m.pos.x + vr, v.m.pos.y + vr}};
            if (find_crush_victims(std::span<const Box2>(&cbox, 1), std::span<const Box2>(&vbox, 1)).empty()) continue;
            crushed[vi] = 1;
            const V2 away = v.m.pos - cr.m.pos;
            if (length_sq(away) > 0.0f) v.m.yaw = wrap_deg(heading_deg(away));  // faces away from the crusher
            crush_.push_back({cr.d.id, v.d.id});
        }
    }
}

float MovementSystem::air_plan_speed(const Unit& u) const {
    const float vmax = loco_max_speed(u);
    return u.formation_speed > 0.0f ? std::min(vmax, u.formation_speed) : vmax;
}

void MovementSystem::fill_air_request(const Unit& u, uint32_t frame, SpaceRequest& q) const {
    q.self = u.d.id;
    q.start = u.m.pos;
    q.goal = u.goal;
    q.start_heading = u.m.yaw;
    // FIGHTER_FLYING §6: the formation speed caps the plan ([port] a formation speed <= 0, e.g. the loiter's
    // Min_Speed of a type without one, keeps max speed). S7 t14 (MOVEMENT §3.1.1): the request record takes
    // vf74 / vf75, so a jetpack in its airborne kind (0 / 0xF..0x13) plans with Alternate_Max_Speed /
    // _Rate_Of_Turn. S7 t15 (§3.1.1 [H]): acceleration / deceleration are vf91 / vf92 = the common getters:
    // the override x (effective max speed / Max_Speed), else the NORMAL effective max speed (configure's
    // lp.accel / lp.decel), never the alternate one, airborne or not.
    q.speed = std::min(air_plan_speed(u), u.air_fit);  // #649: the type-2 re-plan's speed fit (3e38 = none)
    q.turn_rate = loco_turn_rate(u);
    q.radius = u.d.radius;
    q.hull = path_hull(u);
    q.layer = u.d.space_layer;
    q.now = frame;
    q.accel = u.lp.accel;
    q.decel = u.lp.decel;
    q.land = true;  // [port] planned from the plan speed: how a jetpack's take-off turn meets the start leg is not traced
    q.goal_facing = u.facing;
    q.threat_threshold = u.threat;
    q.space_layer_type = u.d.space_layer_type;
}

bool MovementSystem::air_request(ObjectId id, uint32_t frame, SpaceRequest& out) const {
    const Unit* u = unit_ptr(id);
    if (!u || !is_air(*u)) return false;
    out = SpaceRequest{};
    fill_air_request(*u, frame, out);
    return true;
}

void MovementSystem::plan_land(uint32_t frame, const ParallelFor& pf) {
    std::vector<uint32_t> req;
    for (uint32_t i = 0; i < units_.size(); ++i) {
        Unit& u = units_[i];
        if (!u.need_path || frame < u.start_frame) continue;
        // s78n t26.1 (MOVEMENT §3.2.1 item 2, the plan 0x41c1a0 gate): a formation whose every member is a `Deploys`
        // type that is deployed or deploying and not an auto-deployer gets no path - no state change; the plan is tried
        // again ([port] every tick, retail at every formation update), so the formation waits (the group move admits
        // such a unit only while it deploys; once deployed the gate still holds until a DEPLOY-off or garrison undeploy).
        if (deploy_gate_holds(u)) continue;
        // s78n t20 (MOVEMENT §4.3.1 item 6, the plan 0x41c1a0): a one-member formation whose goal lies inside its own
        // footprint radius 0x3969f0 (2-D) signals "arrived" and stops: a unit ordered onto its own footprint does not move
        if (u.self_arrive && !is_air(u) && u.d.locomotor == LocomotorKind::Default && distance(u.m.pos, u.self_goal) < foot_radius(u)) {
            u.need_path = false;
            u.has_goal = false;
            u.arrived = true;
            u.m.path.clear();
            u.m.next = 0;
            u.around.clear();
            u.path_change = frame;
            walk_out_done(u);
            if (!u.d.team_container) {  // (a moving container brakes to a stop at its rate, team_walk)
                u.m.speed = 0.0f;
                u.m.state = LocoState::WalkStopped;
            }
            continue;
        }
        req.push_back(i);
    }
    if (req.empty()) return;
    // s78p: a member with a lane takes it as its path (no search of its own) while its goal is still the stop point
    // the order gave it and both its position and that goal pass its class ([port] else it plans singly, as before: the
    // search's start escape and goal snap). The lane is the formation path's copy
    std::vector<uint8_t> use_lane(req.size(), 0);
    for (size_t r = 0; r < req.size(); ++r) {
        const Unit& u = units_[req[r]];
        use_lane[r] = !u.lane.empty() && u.lane.size() >= 2 && !u.forced && !is_air(u) && u.mslot.stop == u.goal &&
                              grid_.passable_world(u.m.pos, u.lp.mask) && grid_.passable_world(u.goal, u.lp.mask)
                          ? 1
                          : 0;
    }
    std::vector<LandPath> out(req.size());
    std::vector<SpacePath> air_out(req.size());  // §4.3-4.6: timed paths of land air units
    MovementConstants air_k = cfg_.constants;     // the planner's land branches (MOVEMENT §2.1)
    air_k.xy_expansion_distance_space = air_k.xy_expansion_distance_land;
    air_k.wait_operator_speed_coefficient = air_k.land_wait_operator_speed_coefficient;
    air_k.min_obstacle_cost_space = air_k.min_obstacle_cost_land;
    pf(static_cast<uint32_t>(req.size()), 1, [&](uint32_t b, uint32_t e) {
        LandPathScratch sc;
        SpaceScratch ssc;
        for (uint32_t r = b; r < e; ++r) {
            const Unit& u = units_[req[r]];
            const ThreatFn tf = owner_threat(u);
            if (is_air(u)) {
                SpaceRequest q;
                fill_air_request(u, frame, q);
                q.threat = tf ? &tf : nullptr;
                plan_space_path(air_, air_k, q, ssc, air_out[r]);
                continue;
            }
            if (u.forced || use_lane[r]) continue;  // the straight path is built below; s78p: the lane
            LandPathRequest q;
            q.start = u.m.pos;
            q.goal = u.goal;
            q.mask = plan_mask(u);  // 0x414720 - the class without the Shield bit when the goal allows
            // s78n t03 [port]: a squad container plans without clearance (its planner footprint is untraced; its radius is
            // the joint box's, for the formation layout).
            q.clearance_radius = u.d.radius > kCellSize && !u.d.team_container ? u.d.radius : 0.0f;
            if (u.threat != kThreatOff && u.d.space_layer_type == 0) q.threat = ThreatCost::make(tf ? &tf : nullptr, u.threat);
            find_land_path(grid_, regions_, q, sc, out[r]);
        }
    });
    // s78n t26.3 (MOVEMENT §5.3.2 "Freshness"): the corridor test reads the layer flags of the last tracker update, so a unit
    // is Static for every corner pass of this plan when it was not moving at the tracker (members planned earlier in the
    // loop do not turn Moving for the later ones). mov1 t08 / mov2 t04 (BKR1 Q6 [H]): the flags are taken at the start of
    // the tick (tick_land's tracker snapshot), before this tick's driver; the footprints are the units' places then (the
    // driver and detection move nobody).
    for (size_t r = 0; r < req.size(); ++r) {
        Unit& u = units_[req[r]];
        u.need_path = false;
        ++stats_.paths_planned;
        // the path set resets the stack (0x554480): a record pushed onto the old order path after the
        // order (a TerrainCollision detour while the new order waited) goes with it; a failed plan sets no path (review)
        // (#715: not the formation member's lead-in to its form-up point, pushed at the order over this lane)
        if (u.pushed && u.push_kind != kFormupRecord && !is_air(u) && (u.forced || use_lane[r] || out[r].ok)) end_push(u);
        std::vector<V2> lane;
        lane.swap(u.lane);  // s78p: a lane is taken by this plan or dropped
        u.slot_on = false;  // set again below when the lane is the new order path
        u.around.clear();  // a new path (pack +0x288 := NOW), planned around nobody
        u.path_change = frame;
        u.approx_countdown = 0;  // a path push zeroes pack +0x275
        u.cut_pending = false;   // the plan (after the driver) replaced the path a cut left
        if (is_air(u)) {
            u.air_fit = kInf;  // #649: retail's fit is the one request's speed (0x417520's local), not kept
            if (air_out[r].fallback) ++stats_.space_fallbacks;
            if (!air_out[r].ok || air_out[r].wps.empty()) {
                ++stats_.path_failures;
                u.has_goal = false;
                u.failed = true;
                continue;
            }
            u.wps = std::move(air_out[r].wps);
            on_air_path(u, frame);
            continue;
        }
        if (u.forced) {
            // s78k t01 (MOVEMENT §6.1 "Flag 0x20 path (land)" [H]): no route - the path is start -> destination, and its
            // skip-passability flag (path +0x5c) holds for the whole path (escape_until past the last waypoint).
            // s78l t02 c ("Forced-path destination check and fallback"): the destination's cell must pass the movement
            // class (0x50e180: a point test, outside the grid = blocked); else the ring search 0x440f90 places it; no
            // spot -> no path, the unit does not move.
            if (!grid_.passable_world(u.goal, u.lp.mask)) {
                V2 spot;
                if (!forced_spot(u, u.goal, spot)) {
                    ++stats_.path_failures;
                    u.has_goal = false;
                    u.failed = true;
                    u.m.path.clear();
                    u.m.next = 0;
                    u.m.speed = 0.0f;
                    continue;
                }
                u.goal = spot;
            }
            u.m.path = {u.m.pos, u.goal};
            u.m.next = 1;
            u.m.escape_until = 2u;
            u.m.frac.clear();  // a new record - fractions (1.0, 1.0), turn-done clear
            u.m.turn_done = false;
            // bkm1 t06 (MOVEMENT §3.5.2 "waypoint z" item 3): 0x40ed70 stores both ends with their heights ([port] the unit's
            // height and the terrain's at the destination); only the 3-D length reads them (C.11 never sums its one segment)
            u.m.end_z = 0.0f;
            corner_pass(u);  // s78n t26.3
            plan_deploy_cap(u, frame, path_length_3d(u.m.path, u.z, terrain(u.goal)));  // s78n t26.1
            set_path_started(u);  // s78n t26.4
            continue;
        }
        if (use_lane[r]) {
            // s78p (MOVEMENT §3.5.2 G): the path set of the member's lane; the corner pass runs on the lane (§3.5.2 D)
            // and the walk-deployed cap's d is the formation path's 3-D length (§3.2.1 item 2). mov2 t01 (§4.3.3 item 1
            // [H]): the path is the formation path's copy (waypoint 0 the formation's start), the slot shape and end shift
            // ride with it (slot_on)
            u.m.path = std::move(lane);
            u.slot_on = true;
            u.m.end_z = u.lane_z;  // a slot-leg path keeps G's height on its last point
            u.m.end_at = u.m.path.back();
            u.lane_z = 0.0f;
            u.m.next = 1;
            u.m.escape_until = 0;
            u.m.frac.clear();
            u.m.turn_done = false;
            ++stats_.lanes_taken;
            corner_pass(u);
            plan_deploy_cap(u, frame, u.lane_d);
            set_path_started(u);
            continue;
        }
        if (out[r].ok) {
            u.m.path = std::move(out[r].points);
            u.m.end_z = 0.0f;  // the pathfinder stores z = 0 at every point
            u.m.next = 1;
            u.m.escape_until = out[r].start_blocked ? 2u : 0u;
            u.m.frac.clear();  // a new record - fractions (1.0, 1.0), turn-done clear
            u.m.turn_done = false;
            u.goal = out[r].goal_used;
            corner_pass(u);  // s78n t26.3
            plan_deploy_cap(u, frame);  // s78n t26.1
            set_path_started(u);  // s78n t26.4
        } else {
            ++stats_.path_failures;
            u.has_goal = false;
            u.failed = true;
            u.m.path.clear();
            u.m.next = 0;
            u.m.speed = 0.0f;
        }
    }
}

// s78n t26.1 (MOVEMENT §3.2.1 item 1, s78n t26 RE 2): a move that finishes ends the garrison-host gate; a unit that walked
// out of a garrison host is reported (GarrisonUnitBehavior 0x443d10 on the move-finished signal outside states 1 / 2 calls
// the host's vf +0xf8, 0x6360b0: the cap test with d = 0; [M] the exit).
void MovementSystem::walk_out_done(Unit& u) {
    if (u.exit_host >= 0) exit_arrivals_.push_back({u.d.id, u.exit_host});
    u.exit_host = -1;
}

std::vector<std::pair<ObjectId, ObjectId>> MovementSystem::take_exit_arrivals() {
    std::vector<std::pair<ObjectId, ObjectId>> out;
    out.swap(exit_arrivals_);
    return out;
}

// s78n t26.1 (MOVEMENT §3.2.1 item 5, the push 0x6859a0 and the StoppedVsStopped chooser 0x687010 rule 3): deployed or
// deploying with M <= 0. (Path Around's obstacle set 0x67d580 has no M clause: around_obstacles.)
bool MovementSystem::deploy_immobile(const Unit& x) {
    return x.d.max_walk_deployed <= 0.0f && (x.deploy == LocoState::WalkDeploying || x.deploy == LocoState::WalkDeployed);
}

// s78n t26.1 (MOVEMENT §3.2.1 item 3, Walk 0x19 with M > 0 and a top path): speed 0, the path started, state 0x12 and the
// flag set, with no length test and no start turn; the frame ends (true). Retail 0x19 = deploy WalkDeployed with the walk
// stopped; a unit already walking deployed (a Walk move state) is not in it.
bool MovementSystem::deploy_branch(Unit& u) {
    if (u.deploy != LocoState::WalkDeployed || u.m.state != LocoState::WalkStopped) return false;
    u.m.speed = 0.0f;
    u.m.started = true;  // bkm3 review: path +0x6d := 1 (an unstarted order path would otherwise cycle 0x12 <-> 0x16 forever)
    u.walk_deployed = true;
    u.m.state = LocoState::WalkStartMove;
    return true;
}

// s78n t26.1 (MOVEMENT §3.2.1 item 2): the plan's gate - every member of u's formation (form_id; a unit without one alone)
// is a `Deploys` type, deployed (0x39a390) or deploying (0x18), and not an auto-deployer.
bool MovementSystem::deploy_gate_holds(const Unit& u) const {
    if (cfg_.mode != MoveMode::Land) return false;
    const auto manual_dep = [](const Unit& x) {
        return x.d.deploys && !auto_deployer(x) && (deployed_d(x) || x.deploy == LocoState::WalkDeploying);
    };
    if (!manual_dep(u)) return false;
    if (u.form_id == 0) return true;
    for (const Unit& o : units_)
        if (o.form_id == u.form_id && !manual_dep(o)) return false;
    return true;
}

// s78n t26.1 (MOVEMENT §3.2.1 item 2, the plan's member loop): an auto-deployer takes the cap test 0x3ac100 with d = the
// summed 3-D length of the formation path when the path is set. s78p: `d` >= 0 is that length for a member on a
// lane (Unit::lane_d); else ([port] a unit alone, or one that planned singly) its own planned path's.
void MovementSystem::plan_deploy_cap(Unit& u, uint32_t frame, float d) {
    if (!auto_deployer(u) || u.d.locomotor != LocomotorKind::Default || is_air(u)) return;
    deploy_cap_unit(u, d >= 0.0f ? d : path_length_3d(u.m.path), frame);
}

// s78n t26.4 (MOVEMENT §3.5.2 G, s78n t26 RE 2): the path set (0x42c680 / push 0x554310) does not set the started byte
// +0x6d; 0x410170 sets it when the unit is aligned - waypoint 0's speed fraction > 0 and |delta| <= R or <= CE (delta from
// the facing to the wanted yaw of path index 0: [port] the first leg's heading, the lane term is 0 at its start point and
// the collision vector is not asked at the plan) - and keeps the locomotor state and speed. Only a unit moving in 0x12 -
// 0x14 is affected: a standing one starts its path at its walk's 0x16 either way (then start rule A). A moving unit that is
// not aligned coasts in End Move (C.1 / C.4), stops at 0x15 and starts the path from 0x16. [port] A squad container keeps
// its own path_started (team_walk); the Walk byte is set for it and for every non-Walk locomotor. s78n t26.5 (FIGHTER_FLYING
// §7.7 item 5, MOVEMENT §3.5.2 G / E): a standing squad container starts its new path from 0x16. a moving one is
// aligned by 0x410170's TEAM rule when waypoint 0's fraction is > 0 (it walks on in its state); otherwise it brakes at its
// rate in End Move along its facing (Unit::coast).
void MovementSystem::set_path_started(Unit& u) const {
    LandMotion& m = u.m;
    m.started = true;
    if (u.d.team_container) {
        // mov2 t09 (MOVEMENT §3.5.2 G "Retail measurement", the 0x410170 read [H]): an object with a TEAM behaviour (obj
        // +0x348, a squad container) is aligned at once when its new path's waypoint 0 fraction is > 0, whatever the
        // angle - a container re-ordered while marching keeps its state and speed (0x13 at full speed) and turns on the
        // move (retail 12 / 12); only one with waypoint 0 at fraction 0 coasts to a stop and starts from 0x16
        // (MOV2_RE_QUESTIONS Q1: the TEAM test comes before 0x410170's state switch, so any moving state counts)
        if (m.speed > 0.0f && !m.path.empty() && wp_frac(m, 0) > 0.0f) {
            u.path_started = true;
            u.coast = false;
            return;
        }
        u.path_started = false;
        u.coast = m.speed > 0.0f;
        if (!u.coast) m.state = LocoState::WalkStopped;
        return;
    }
    if (is_air(u) || (u.d.locomotor != LocomotorKind::Default && u.d.locomotor != LocomotorKind::Bike)) return;
    const bool moving = m.speed > 0.0f && (m.state == LocoState::WalkStartMove || m.state == LocoState::WalkMoving ||
                                           m.state == LocoState::WalkEndMove);
    if (!moving) return;
    bool aligned = false;
    if (m.path.size() >= 2 && wp_frac(m, 0) > 0.0f) {
        const V2 d = m.path[1] - m.path[0];
        const float err = length_sq(d) > 0.0f ? std::fabs(wrap_deg(heading_deg(d) - m.yaw)) : 0.0f;
        aligned = err <= u.lp.turn_rate || err <= u.lp.close_enough_angle;
    }
    m.started = aligned;
}

// s78n t26.3 (MOVEMENT §3.5.2 D, s78n t26 RE 2): the corner-speed pass 0x5070b0 of the Walk path set vf +0x190 0x42c680
// and of the squad container's 0x5ad140 - land mode, a formation path (every land order composes a formation: form_id;
// [port] the flag-0x20 straight path too, it is the formation's path) of a Walk unit or a squad container. The input is
// the unit's own path: s78p for a member of a formation of 2+ its lane 0x413340 (formation_lane on the
// formation path's copy it walks, with the pull-in, one point per waypoint); a unit alone (or one that planned singly) its own planned path. vmax = the effective max speed (a container: its
// team speed), vmin = Min_Speed x mode, R, f_min, a = the deceleration (a container: its rate 0x5ab540, team_rate); probe
// segment max(2, 10 x 0x397830) = max(2, the soft radius) ([port] UnitDesc::radius stands for Scale_Factor x the
// radius), a container max(2, max(HX, HY) / 2). Line test = 0x5a4c10 for the unit's movement class; corridor 0x5093c0 =
// per probe segment a zero-width rectangle (centre the midpoint, half length |seg| / 2), failed by any land layer object
// other than the unit whose footprint rectangle overlaps it and that was Static (not moving, unit_moving) before the plan
// (Unit::trk_static: the flags of the last tracker update, taken before the last walk). The splice
// (item 1) is not reachable: the plan resets the stack before the path set (§3.5.2 G), as plan_land replaces the path.
void MovementSystem::corner_pass(Unit& u) {
    if (cfg_.mode != MoveMode::Land || u.form_id == 0 || is_air(u) || u.m.path.size() < 2) return;
    if (u.d.locomotor != LocomotorKind::Default && !u.d.team_container) return;
    CornerPassIn in;
    in.yaw0 = u.m.yaw;
    in.rate = u.lp.turn_rate;
    in.vmin = std::max(u.d.min_speed, 0.0f) * mode_mult();
    in.f_min = u.d.min_speed_fraction_for_turn;
    float hx = 0.0f, hy = 0.0f;
    if (u.d.team_container) {
        const float cap = u.team_cap < kInf ? u.team_cap : u.lp.max_speed;
        in.vmax = u.speed_factor > 0.0f ? cap : 0.0f;
        const float rate = team_rate(u);
        in.decel = rate > 0.0f ? rate : cap;
        in.seg = team_joint_box(u.d.id, hx, hy) ? std::max(2.0f, 0.5f * std::max(hx, hy)) : std::max(2.0f, u.d.radius);
    } else {
        in.vmax = u.team_cap < kInf && u.speed_factor > 0.0f ? u.team_cap : u.lp.max_speed;
        in.decel = walk_decel(u, in.vmax);  // s78n t26 closing review: a Walk_Transition unit's vf +0x2e0
        in.seg = std::max(2.0f, u.d.radius);
    }
    struct Ctx {
        const MovementSystem* sys;
        const Unit* u;
        mutable std::vector<uint32_t> cand;
    } ctx{this, &u, {}};
    in.ctx = &ctx;
    in.line_ok = [](const void* c, V2 a, V2 b) {
        const Ctx& x = *static_cast<const Ctx*>(c);
        return line_passable(x.sys->grid_, a, b, x.u->lp.mask);
    };
    in.corridor_ok = [](const void* c, const std::vector<V2>& probe) {
        const Ctx& x = *static_cast<const Ctx*>(c);
        for (size_t k = 0; k + 1 < probe.size(); ++k) {
            const V2 a = probe[k], b = probe[k + 1];
            const float len = distance(a, b);
            FootRect seg;
            seg.c = (a + b) * 0.5f;
            seg.a = len > 0.0f ? V2{(b.x - a.x) / len, (b.y - a.y) / len} : V2{1.0f, 0.0f};
            seg.hx = 0.5f * len;
            seg.hy = 0.0f;
            x.sys->layer_box_query(seg.c, seg.hx, x.cand);
            for (const uint32_t oi : x.cand) {
                const Unit& o = x.sys->units_[oi];
                if (o.d.id == x.u->d.id || !o.trk_static) continue;
                if (foot_overlap(seg, x.sys->foot_of(o))) return false;  // a Static record (flag 2)
            }
        }
        return true;
    };
    CornerPassStats st;
    // s78p: corner 0 is the unit's own position. mov2 t01 (MOVEMENT §4.3.3 item 1 [H]): a member walking the formation
    // path's copy takes its corner fractions from its lane (formation_lane: one point per waypoint, so the fractions index
    // the path's waypoints)
    std::vector<float> f;
    if (slot_walk(u)) {
        std::vector<V2> poly = formation_lane(grid_, u.m.path, u.mslot.shape(), u.lp.mask);
        poly[0] = u.m.pos;
        f = corner_fractions(poly, in, &st);
    } else if (u.m.path[0] == u.m.pos) {
        f = corner_fractions(u.m.path, in, &st);
    } else {
        std::vector<V2> poly = u.m.path;
        poly[0] = u.m.pos;
        f = corner_fractions(poly, in, &st);
    }
    stats_.corner_zero += st.zero;
    stats_.corner_zero_first += st.zero_first;  // mov3 t05
    stats_.corner_zero_corridor += st.zero_corridor;
    stats_.corner_zero_line += st.zero_line;
    stats_.corner_zero_fmin += st.zero_fmin;
    stats_.corner_slowed += st.slowed;
    stats_.corner_stepdowns += st.stepdowns;
    // every entry 1.0 is the default record (an empty vector)
    if (std::all_of(f.begin(), f.end(), [](float v) { return v == 1.0f; })) f.clear();
    u.m.frac = std::move(f);
}

void MovementSystem::tick_land(uint32_t frame, SimRng& rng, const ParallelFor& pf) {
    // s78n t26.4 (MOVEMENT §3.5.2 C.4, s78n t26 RE 2): the object service's snapshot before the behaviours - the End Move
    // coast vector is the whole previous frame's 2-D displacement P(end of N - 1) - P(end of N - 2)
    for (Unit& u : units_) {
        u.m.last_dir = u.m.pos - u.prev_pos;
        u.prev_pos = u.m.pos;
        walk_transition_fill(u);  // s78n t26 closing review: the Walk_Transition clip data (serial: the hook)
    }
    rebuild_regions_if_dirty(pf);
    tree_.maintain(static_cast<double>(frame) / 30.0);  // shape only; query results do not depend on it
    // mov1 t08 (BKR1_RE_ANSWERS Q1 / Q6 [H]; design note legacy docs/PHASE4.md "mov1"): retail's land frame 0x3639d0 is
    // tracker update 0x539b20 -> object walks -> collision driver 0x50a780 (detection 0x508170 at its end) -> movement
    // coordinators 0x426eb0 (every plan). The port's tick is that cycle started at the driver: the driver (services
    // only), detection (a new record waits for the next driver), the plans (they read the tracker flags of the snapshot
    // the last tick took before its walk - mov2 t04: a unit that arrived in that walk still counts as Moving, one the
    // driver just stopped too), the answer fold, the tracker snapshot (Unit::trk_static), then the walk.
    drive_collisions(frame, rng);  // S7: cancel / priority sort / resolve (TACTICAL_GAPS §6.7)
    detect_collisions(frame);      // S7: checks create collision objects
    plan_land(frame, pf);
    fold_collision_answers();
    for (Unit& u : units_) u.trk_static = !unit_moving(u);  // the tracker update before the walk
    // s78n t23 step 0 (MOVEMENT §5.4.4 item 5): a record a cut left on its last waypoint is finished at the walk step
    // (serial, ascending index, before the parallel walk: a pop walks on along the order path in this tick's walk)
    for (Unit& u : units_) {
        if (!u.cut_pending) continue;
        u.cut_pending = false;
        cut_finished(u, frame);
    }
    team_caps();  // serial, before the parallel walk reads Unit::team_cap
    team_speed_steps();  // the squad containers' acceleration and straggler cap (serial, start-of-tick positions)
    // each squad container's state at the start of the tick, for its steering members (anchor_at: index into
    // snaps, -1 none).
    std::vector<int32_t> anchor_at(units_.size(), -1);
    std::vector<TeamSnap> snaps;
    // s78n t14 part B (FIGHTER_FLYING §7.5): the squad containers' collision objects after this tick's driver, and the
    // start-of-tick positions (the members' steering vectors read other units, which the parallel walk moves).
    std::vector<SteerRec> recs;
    team_steer_recs(recs);
    std::vector<SteerPos> pos0;  // s78n t18 review: with the heights (the side steps' 3-D distance)
    if (!recs.empty()) {
        pos0.reserve(units_.size());
        for (const Unit& u : units_) pos0.push_back({u.m.pos, u.z, u.m.yaw});
    }
    // s78n t18 (MOVEMENT §5.4.1): each unit's own records - a Walk unit that is no squad member adds the vector to its
    // heading (a container uses none; its members read its records through their TeamSnap).
    std::vector<std::pair<uint32_t, uint32_t>> own(units_.size(), std::pair<uint32_t, uint32_t>{0u, 0u});
    for (size_t r0 = 0; r0 < recs.size();) {
        size_t r1 = r0;
        while (r1 < recs.size() && recs[r1].container == recs[r0].container) ++r1;
        if (const int32_t ui = find(recs[r0].container); ui >= 0)
            own[static_cast<size_t>(ui)] = {static_cast<uint32_t>(r0), static_cast<uint32_t>(r1)};
        r0 = r1;
    }
    for (size_t i = 0; i < units_.size(); ++i) {
        const Unit& u = units_[i];
        if (u.anchor < 0) continue;
        const int32_t ci = find(u.anchor);
        if (ci < 0) continue;
        const Unit& k = units_[static_cast<size_t>(ci)];
        TeamSnap t;
        t.pos = k.m.pos;
        t.yaw = k.m.yaw;
        t.speed = k.m.speed;
        t.state = k.m.state;
        t.has_goal = k.has_goal;
        t.laid_out = k.laid_out;  // s78n t14
        t.has_target = k.team_target;
        t.z = k.z;
        t.fleeing = k.pushed && k.push_flee;  // s78n t14 part B (0x39a5b0)
        const auto lo = std::lower_bound(recs.begin(), recs.end(), u.anchor,
                                         [](const SteerRec& e, ObjectId c) { return e.container < c; });
        auto hi = lo;
        while (hi != recs.end() && hi->container == u.anchor) ++hi;
        t.rec_begin = static_cast<uint32_t>(lo - recs.begin());
        t.rec_end = static_cast<uint32_t>(hi - recs.begin());
        anchor_at[i] = static_cast<int32_t>(snaps.size());
        snaps.push_back(t);
    }
    // OI tactical: formation jiggle (0x42c270, §3.5 step 6) - serial, ascending id, before the parallel walk. a
    // steering member refreshes its jiggle while its team moves (0x62d620 calls 0x42c270 before reading it).
    for (size_t i = 0; i < units_.size(); ++i) {
        Unit& u = units_[i];
        if (anchor_at[i] >= 0) {
            // s78n t14 (FIGHTER_FLYING §7.3): 0x62d620 (which refreshes the jiggle) runs while the container turns in place,
            // moves or brakes, and not in a start-delay frame.
            const TeamSnap& k = snaps[static_cast<size_t>(anchor_at[i])];
            const bool turn_or_move = k.state == LocoState::WalkStartTurn || k.state == LocoState::WalkTurning ||
                                      k.state == LocoState::WalkMoving;
            if (!turn_or_move && k.state != LocoState::WalkEndMove) continue;
            if (turn_or_move && u.start_delay > 0) continue;
        } else if (!u.in_formation || !u.has_goal || u.need_path || frame < u.start_frame || is_air(u)) {
            continue;
        }
        if (!(u.m.speed > 0.0f) || !(u.lp.max_speed > 0.0f)) continue;  // a moving frame
        const float rag = u.d.formation_raggedness, mx = u.d.max_jiggle_distance;
        if (!(rag > 0.0f) || !(mx > 0.0f)) continue;
        const float frac = u.m.speed / u.lp.max_speed;
        u.jiggle.x = std::clamp(u.jiggle.x + rng.range_float(-1.0f, 1.0f) * frac * rag, -mx, mx);
        u.jiggle.y = std::clamp(u.jiggle.y + rng.range_float(-1.0f, 1.0f) * frac * rag, -mx, mx);
    }
    std::vector<WalkResult> res(units_.size());
    // s78n t18 (MOVEMENT §5.4.1 "How Walk combines the vector"): a Walk unit with collision records adds the steering vector
    // 0x509810 to its wanted direction (start-of-tick positions; its new speed for the 0x5c6d40 ratio).
    struct AvoidCtx {
        const MovementSystem* sys;
        const Unit* u;
        float vmax;
        std::span<const SteerRec> recs;
        std::span<const SteerPos> pos;
    };
    // s78n t26.4 (MOVEMENT §5.4.1 "How Walk combines" items 2 - 3, §3.5.2 C): the extras of unit i's walk on its top record -
    // the lane term ([port] on every record of a unit with an order: the formation update 0x41dbb0 writes it for a member
    // with a path; the jiggle and the formation speed only on the order path of a formation member), the steering vector,
    // the "at once" flag, the forced flag, Movement_Directions_Count.
    const auto walk_extras = [&](uint32_t i, bool order_rec, WalkExtras& x, AvoidCtx& actx) {
        const Unit& u = units_[i];
        actx = AvoidCtx{this, &u, u.lp.max_speed, {}, pos0};
        if (own[i].second > own[i].first) {
            actx.recs = std::span<const SteerRec>(recs).subspan(own[i].first, own[i].second - own[i].first);
            x.avoid = [](const void* c, V2 dir) -> V2 {
                const AvoidCtx& k = *static_cast<const AvoidCtx*>(c);
                return k.sys->member_avoid(*k.u, k.u->m.pos, k.u->m.speed, k.vmax, dir, k.recs, k.pos);
            };
            x.avoid_ctx = &actx;
        }
        x.cap_now = u.coll_now;  // s78n t20 (MOVEMENT §3.5 step 2): the collision cap's "at once" flag
        if (u.wt.on) x.wt = &u.wt;  // s78n t26 closing review: Walk_Transition (MOVEMENT §3.4, §3.5.2 F)
        if (u.d.locomotor == LocomotorKind::Bike && deploy_clip_) x.bike = &u.wt;  // anm1 t02: the Bike's clip data
        x.lane = u.has_goal;
        x.directions = u.d.movement_directions;
        x.side_error_min = cfg_.constants.formation_minimum_side_error;  // mcx4 t11
        x.side_error_max = cfg_.constants.formation_maximum_side_error;
        if (u.d.locomotor == LocomotorKind::Bike) {  // mcx4 t11 (0x63abe0): the bike's sideways speed (writes only unit i)
            x.lateral = &units_[i].sm.lateral;
            x.lateral_accel = u.d.lateral_accel;
        }
        if (order_rec) {
            x.formation_path = u.in_formation;
            if (u.in_formation) x.jiggle = u.jiggle;  // OI tactical: formation members
            x.formation = u.formation_speed;
            x.forced = u.forced;
        }
        // mov2 t01 (MOVEMENT §4.3.3 items 1 - 3 [H]): u.m is the order path here (a pushed record is swapped in after); when
        // it is the formation path's copy, its end shift rides with it (the walked record, or the started path below a
        // collision-owned one) and, walked itself, its slot shape steers the lane term
        if (slot_walk(u)) {
            x.end_shift = u.mslot.end_shift;
            if (order_rec) {
                x.slot_walk = true;
                x.slot = u.mslot.shape();
            }
        }
    };
    // The walk of one unit that is no squad member / container (the parallel pass; also the serial start-turn
    // pass below, for a start turn that ends in Start Move). Writes only units_[i] and res[i].
    const auto walk_one = [&](uint32_t i) {
        Unit& u = units_[i];
        const bool bike = u.d.locomotor == LocomotorKind::Bike;
        const float yaw0 = u.m.yaw;
        const float v0 = u.m.speed;  // anm1 t02: the Bike's 0x23 clip test reads the speed before the step
        AvoidCtx actx{this, &u, u.lp.max_speed, {}, pos0};
        // a1k t03 (A1_READINGS §40.3): the collision-owned record is the top of the path stack; the order path waits
        // under it. s78n t20 (MOVEMENT §1.5.1 item 5): it is walked as the order path is - the collision records'
        // speed answer, the steering vector, the team cap - without the formation speed or jiggle.
        // s78n t26.1 (MOVEMENT §3.2.1 item 5): a deployed unit with M > 0 walks a push deployed (the 0x19 branch first)
        if (u.pushed && (u.deploy == LocoState::None || deploy_walks(u))) {
            if (deploy_branch(u)) return;
            WalkExtras x;
            walk_extras(i, false, x, actx);
            std::swap(u.m.path, u.push_path);
            std::swap(u.m.next, u.push_next);
            std::swap(u.m.frac, u.push_frac);  // the record's fractions and turn-done byte
            std::swap(u.m.turn_done, u.push_turn_done);
            const bool order_started = u.m.started;
            u.m.started = true;  // a collision-owned record is started (MOVEMENT §5.4.1 "Push")
            const uint32_t escape = u.m.escape_until;
            u.m.escape_until = 0;
            // s78n t26.4 (MOVEMENT §3.5.2 C.4 / C.11): a started order path under the record (Q) - no End Move for the
            // record's end, and the walk pops the record and goes on along Q in the same call
            LandMotion q;
            const bool below = u.has_goal && !u.need_path && frame >= u.start_frame && order_started && !u.push_path.empty();
            if (below) {
                q.path = std::move(u.push_path);
                q.next = u.push_next;
                q.frac = std::move(u.push_frac);
                q.turn_done = u.push_turn_done;
                q.started = true;
                x.below = &q;
                x.below_kind = u.push_kind;
                x.below_resume = u.push_resume;
                x.below_forced = u.forced;
            }
            // s78n t14 part B: on a crush-flee path (0x39a5b0) the speed (0x370f00) and with it the acceleration /
            // deceleration (0x372fe0 / 0x373080: x effective / Max_Speed) x Fleeing_Infantry_Speed_Bonus.
            LocomotorParams plp = u.lp;
            if (u.team_cap < kInf && u.speed_factor > 0.0f) plp.max_speed = u.team_cap;
            if (u.push_flee) {
                const float fb = cfg_.constants.fleeing_infantry_speed_bonus;
                plp.max_speed *= fb;
                plp.accel *= fb;
                plp.decel *= fb;
            }
            x.vmax_u = plp.max_speed;  // C.1: never the deployed speed
            if (u.walk_deployed) plp.max_speed = u.d.deployed_walk_speed;  // s78n t26.1
            actx.vmax = plp.max_speed;
            res[i] = walk_step(u.m, plp, u.coll_speed, &grid_, &x);
            if (below) {
                u.push_path = std::move(q.path);
                u.push_next = q.next;
                u.push_frac = std::move(q.frac);
                u.push_turn_done = q.turn_done;
            }
            u.m.escape_until = escape;
            if (res[i].popped) {
                // u.m is the order path now (walked on in this call); the finished record is popped (0x557b10)
                end_push(u);
                u.around.clear();
                u.path_change = frame;
            } else {
                u.m.started = order_started;
                std::swap(u.m.path, u.push_path);
                std::swap(u.m.next, u.push_next);
                std::swap(u.m.frac, u.push_frac);
                std::swap(u.m.turn_done, u.push_turn_done);
            }
            start_turn_mark(u, res[i]);  // s78n t26.2
            if (bike) bike_frame(u, yaw0, v0, true);
            return;
        }
        // s78n t18 / t20 batch 2 (MOVEMENT §5.3 "Hover in full", Walk service 0x61e930): while rising (2) / lowering
        // (3) the Walk state machine does not run (no turn, no speed step, no horizontal move). T = the ground height
        // at (x, y). Rising: z >= T + Hover_Height on entry -> z := that, raised (1), speed 0; else z += the effective
        // max speed, and z > T + Hover_Height -> z := that, raised, speed 0 (landing exactly costs one more frame;
        // speed 0: the rise never ends). Lowering: z <= T on entry -> grounded (0); else z -= the speed, clamped at
        // T with state 0 (it lands on the frame it reaches T: the spec gives no extra frame here). hover_off = z - T,
        // the height above the ground (hashed, saved).
        const bool hovers = u.d.hover_height > 0.0f && u.d.locomotor == LocomotorKind::Default;
        if (hovers && u.hover >= 2) {
            const float step = u.lp.max_speed;
            const float ground = height_ ? height_(u.m.pos.x, u.m.pos.y) : 0.0f;
            const bool rising = u.hover == 2;
            const float target = rising ? ground + u.d.hover_height : ground;
            const auto reached = [&](float z) { return rising ? z >= target : z <= target; };
            bool done = reached(u.z);
            if (!done) {
                u.z = rising ? u.z + step : u.z - step;
                done = rising ? u.z > target : u.z <= target;
            }
            if (done) {
                u.z = target;
                u.hover = rising ? uint8_t{1} : uint8_t{0};
                u.m.speed = 0.0f;
            }
            u.hover_off = u.z - ground;
            return;
        }
        // s78k t01 / s78l t02 (MOVEMENT §3.5.1): the arrival turn runs in the serial pass below (it reads the clip
        // data hook).
        if (u.aturn != LocoState::None && !u.has_goal && u.d.locomotor == LocomotorKind::Default) return;
        // a Walk in a deploy state does not move (MovementSystem::deploy). s78n t26.1 (MOVEMENT §3.2.1 item 3):
        // but 0x19 with M > 0 and a path walks deployed.
        if (u.deploy != LocoState::None && !deploy_walks(u)) {
            if (bike) bike_frame(u, yaw0, v0, false);
            return;
        }
        // a team member walks at the team speed (team_caps) - the container's effective max speed
        // replaces its own (no member factor enters), in a formation or not; a stunned member (factor 0) stays put.
        // s78n t26.1 / t26.2 (MOVEMENT §3.2.1 item 3, §3.5.2 B.1): walking deployed, the speed controller's vmax is
        // Deployed_Walk_Speed (raw); the acceleration / deceleration are the unit's own
        LocomotorParams lp = u.lp;
        if (u.team_cap < kInf && u.speed_factor > 0.0f) lp.max_speed = u.team_cap;
        const float vmax_u = lp.max_speed;
        if (u.walk_deployed) lp.max_speed = u.d.deployed_walk_speed;
        if (!u.has_goal || u.need_path || frame < u.start_frame) {
            // s78n t26.4 (MOVEMENT §3.5.2 C.1 / C.4, G): no started path (no order - a stop on a record owned by another,
            // a cut, a halt -, a new order not planned yet, a start delay): a moving unit goes to End Move at T = a and
            // coasts along its last frame's displacement to 0x15 (then idle); a standing one does nothing
            // s78n t26.4 fix (MOVEMENT §3.5.2 G, §4.6.2): a new order that is not planned yet (its composition waits for
            // the next coordinator update, or the re-plan for the next plan pass) leaves the old order path on top of the
            // stack - retail's stack reset 0x554480 runs only in the plan member loop, together with the path set - so a
            // moving unit walks on along it until then, as before the order. [port] its arrival on that path is not the
            // new order's (r.arrived is dropped); a standing unit does nothing (the start delay of a new path applies at
            // speed 0 only).
            if (u.has_goal && u.m.speed > 0.0f && !u.m.path.empty() && u.m.next < u.m.path.size()) {
                WalkExtras x;
                walk_extras(i, false, x, actx);
                x.vmax_u = vmax_u;
                actx.vmax = lp.max_speed;
                res[i] = walk_step(u.m, lp, u.coll_speed, &grid_, &x);
                res[i].arrived = false;
                start_turn_mark(u, res[i]);
                if (bike) bike_frame(u, yaw0, v0, true);
                return;
            }
            if (u.m.speed > 0.0f) {
                LandMotion c;
                c.pos = u.m.pos;
                c.yaw = u.m.yaw;
                c.speed = u.m.speed;
                c.state = u.m.state;
                c.last_dir = u.m.last_dir;
                c.started = false;
                c.wt_clip = u.m.wt_clip;  // s78n t26 closing review: the Walk_Transition clip state runs on
                c.wt_pos = u.m.wt_pos;
                c.wt_rate = u.m.wt_rate;
                c.wt_f4 = u.m.wt_f4;
                c.wt_f0 = u.m.wt_f0;
                WalkExtras x;
                walk_extras(i, false, x, actx);
                x.lane = false;
                x.vmax_u = vmax_u;
                actx.vmax = lp.max_speed;
                res[i] = walk_step(c, lp, u.coll_speed, &grid_, &x);
                u.m.pos = c.pos;
                u.m.yaw = c.yaw;
                u.m.speed = c.speed;
                u.m.state = c.state;
                u.m.wt_clip = c.wt_clip;
                u.m.wt_pos = c.wt_pos;
                u.m.wt_rate = c.wt_rate;
                u.m.wt_f4 = c.wt_f4;
                u.m.wt_f0 = c.wt_f0;
                if (bike) bike_frame(u, yaw0, v0, true);
                return;
            }
            if (bike) bike_frame(u, yaw0, v0, false);
            return;
        }
        if (deploy_branch(u)) return;
        WalkExtras x;
        walk_extras(i, true, x, actx);
        x.vmax_u = vmax_u;
        // s78n t18 / t20 batch 2 (Walk Start Move 0x61ff40): a Hover_Height unit that is not raised rises first; the
        // frame ends. A turn in place (0xf-0x11) comes before Start Move, so it runs on the ground: the start rule is
        // tried on a copy, and a frame that only turns is kept (the walk's own result), one that would move rises.
        if (hovers && u.hover != 1) {
            LandMotion probe = u.m;
            const WalkResult pr = walk_step(probe, u.lp, kInf, &grid_, &x);
            if (pr.turn) {
                u.m = std::move(probe);
                res[i] = pr;
                start_turn_mark(u, pr);  // s78n t26.2
            } else {
                u.hover = 2;
                u.m.speed = 0.0f;
            }
            return;
        }
        // s78n t18 (0x509ea0): the collision records' speed answer is a target the walk brakes toward at its rate. s78n
        // t26.2 (MOVEMENT §3.5.2 B.2 / B.6): the formation speed is the order path's (a formation path) target, apart from
        // the collision cap
        actx.vmax = lp.max_speed;
        res[i] = walk_step(u.m, lp, u.coll_speed, &grid_, &x);
        start_turn_mark(u, res[i]);  // s78n t26.2
        if (bike) bike_frame(u, yaw0, v0, true);  // §4.5: states 0x20-0x25 and the lean (writes only u)
    };
    pf(static_cast<uint32_t>(units_.size()), 64, [&](uint32_t b, uint32_t e) {
        for (uint32_t i = b; i < e; ++i) {
            Unit& u = units_[i];
            if (is_air(u) || u.d.no_locomotor) continue;  // §4.3-4.6: serial pass below; s78n t20 batch 1: no locomotor
            if (anchor_at[i] >= 0) {  // a squad member steers to its slot around its container
                steer_member(u, snaps[static_cast<size_t>(anchor_at[i])], recs, pos0);
                continue;
            }
            // s78n t18 (FIGHTER_FLYING §7.7 items 3 - 6): a squad container's own walk - its pushed path (the team speed,
            // x Fleeing_Infantry_Speed_Bonus with the rate and the turn rate on a crush-flee path) or its order path
            if (u.d.team_container) {
                res[i] = team_walk(u, frame);
                if (res[i].popped) {  // s78n t26.5 (MOVEMENT §3.5.2 C.4 / E): the pushed record ended, walked on along the order path
                    end_push(u);
                    u.around.clear();
                    u.path_change = frame;
                }
                continue;
            }
            // s78n t26.2 (MOVEMENT §3.5.2 A): a start turn in place runs in the serial pass below (it reads the clip data
            // hook), the move step that follows it too
            if (u.aturn != LocoState::None && u.aturn_start && u.d.locomotor == LocomotorKind::Default) continue;
            walk_one(i);
        }
    });
    team_relay_pass(frame);  // the squad containers' re-lays (serial, ascending id)
    // s78l t02 (MOVEMENT §3.5.1 states 0x0F-0x15): the arrival turns, serial in ascending id; their clip plays become
    // this tick's turn clip events. s78n t26.2 (MOVEMENT §3.5.2 A): the start turns in place too (the wanted yaw re-read
    // from the top path every frame; nothing left to walk drops the turn); one that ends goes to Start Move and runs its
    // move step here, in the same tick ([port] placement: retail runs 0x12 in the same frame, inside the Walk service).
    for (uint32_t i = 0; i < units_.size(); ++i) {
        Unit& u = units_[i];
        if (u.aturn == LocoState::None || u.d.locomotor != LocomotorKind::Default || is_air(u)) continue;
        if (u.aturn_start) {
            float want = 0.0f;
            WalkExtras sx;
            AvoidCtx sctx{this, &u, u.lp.max_speed, {}, pos0};
            walk_extras(i, !u.pushed, sx, sctx);
            if (!start_turn_want(u, frame, sx, want)) {
                arrival_reset(u);
                if (u.m.state == LocoState::WalkStartTurn || u.m.state == LocoState::WalkTurning || u.m.state == LocoState::WalkEndTurn)
                    u.m.state = LocoState::WalkStopped;
                continue;
            }
            u.turn_to = want;
            arrival_turn_frame(u, frame);
            if (u.tplay_set) {
                u.tplay_set = false;
                tevents_.push_back(u.tplay);
            }
            if (u.aturn == LocoState::None && u.m.state == LocoState::WalkStartMove) walk_one(i);
            continue;
        }
        if (u.has_goal) continue;
        if (u.pushed && (u.deploy == LocoState::None || deploy_walks(u))) continue;  // the pushed walk runs (parallel pass)
        arrival_turn_frame(u, frame);
        if (u.tplay_set) {
            u.tplay_set = false;
            tevents_.push_back(u.tplay);
        }
    }
    // the stages after the walk, in the order of land_tail_stages() (docs/re/MOVEMENT.md §3.3 table)
    for (const LandStageInfo& stage : land_tail_stages()) {
        switch (stage.stage) {
            case LandStage::Special: tick_special(frame, rng); break;  // §4.3, 4.4, 4.6
            case LandStage::Deploy: tick_deploy(frame); break;         // Walk deploy states
            case LandStage::Turrets: tick_turrets(frame); break;       // TURRET service of the Deploys units
            case LandStage::Commit: land_commit(frame, res); break;
            case LandStage::Crush: crush_pass(res); break;  // OI tactical
            case LandStage::Despawn:
                for (ObjectId id : despawned_) remove_unit(id);  // §4.6: bombers at path end (reported, then dropped)
                break;
            case LandStage::Count: break;
        }
    }
}

std::span<const MovementSystem::LandStageInfo> MovementSystem::land_tail_stages() {
    static constexpr LandStageInfo kStages[] = {
        {LandStage::Special, "special", "tick_special"}, {LandStage::Deploy, "deploy", "tick_deploy"},
        {LandStage::Turrets, "turrets", "tick_turrets"}, {LandStage::Commit, "commit", "land_commit"},
        {LandStage::Crush, "crush", "crush_pass"},       {LandStage::Despawn, "despawn", "despawned_"},
    };
    static_assert(sizeof(kStages) / sizeof(kStages[0]) == static_cast<size_t>(LandStage::Count));
    return kStages;
}

void MovementSystem::land_commit(uint32_t frame, const std::vector<WalkResult>& res) {
    for (size_t i = 0; i < units_.size(); ++i) {
        Unit& u = units_[i];
        if (is_air(u)) {
            update_tree(u);
            continue;
        }
        if (u.d.no_locomotor) continue;  // s78n t20 batch 1: a death clone stands where it was placed
        const WalkResult& r = res[i];
        bool popped_arrival = false;
        if (u.pushed) {
            // the pushed path ended -> the move underneath continues (an idle unit stays at the spot). s78n t24
            // (MOVEMENT §5.4.7): a failed step makes a TerrainCollision record (the blocked-frames cut of a1k is gone)
            if (r.blocked) {
                ++stats_.blocked_steps;
                terrain_report(u, frame);
            } else if (r.arrived) {
                // s78n t20 (MOVEMENT §1.5.1 item 5): popped; the order path resumes past the waypoint lines already
                // crossed, and a unit that is past its last waypoint's line has arrived where it stands
                popped_arrival = pop_top(u, true, frame);
                if (popped_arrival) {
                    u.has_goal = false;
                    u.arrived = true;
                    walk_out_done(u);
                    if (!u.d.team_container) {
                        u.m.speed = 0.0f;
                        u.m.state = LocoState::WalkStopped;
                    }
                    land_arrival_turn(u);
                }
            }
        } else {
            // s78n t26.4 (MOVEMENT §3.5.1 "Arrival turn, details" item 1): the walk's own 0x15 reports the arrival - End Move at
            // a speed <= the deceleration on the last waypoint, or within 5 before its line (the t20 commit-loop rule is
            // gone). a squad container's arrival is its own state 0x15 (team_walk)
            if (r.arrived && u.has_goal) {
                u.has_goal = false;
                u.arrived = true;
                u.around.clear();  // the path is popped
                u.path_change = frame;
                walk_out_done(u);  // (MOVEMENT §5.3: the walk-out move arrived)
                land_arrival_turn(u);  // state 0x15
            }
            // s78n t24 (MOVEMENT §5.4.7): a failed step makes a TerrainCollision record; there is no count of blocked frames
            // and no re-plan of the order path (the a1k blocked-frames re-plan is gone)
            if (r.blocked) {
                ++stats_.blocked_steps;
                terrain_report(u, frame);
            }
        }
        // s78n t26.4 (MOVEMENT §3.5.2 C): the walk's counters
        if (r.coast) ++stats_.walk_coasts;
        if (r.restart) ++stats_.walk_restarts;
        stats_.walk_tau_skips += r.tau_skips;
        stats_.walk_degen_skips += r.degen_skips;
        // s78n t20 batch 2 (MOVEMENT §5.3 "Hover in full", commit 0x42d6a0): a raised hover unit stands at G + Hover_Height;
        // a rising / lowering one keeps the z its hover step wrote
        // trn1 t03 (MOVEMENT §3.6, 0x42d6a0 -> 0x42bb40): the conform's ground (water plane for a Water class, + the length
        // tilt's lift) and attitude.
        if (height_) {
            const float g = conform(u);
            if (u.hover < 2) u.z = g + (u.hover == 1 ? u.d.hover_height : 0.0f);
        }
        update_tree(u);
    }
}

float MovementSystem::conform(Unit& u) const {
    // 0x42bb40 [H]. Ground G(q) = the terrain height at q, raised to the water plane for a movement class with the Water
    // bit where the plane lies above it. z = G(p). With L = Overall_Length x Scale_Factor > 0: front / back = p +- d L/2
    // along the facing d (0x2bab90 rotation of (1, 0) by the yaw), each cut at the first impassable cell of the unit's
    // class (0x5a4c10); pitch = -atan2(G(front) - G(back), |front - back|_xy) in degrees (0 when x and the heights both
    // match, the 0x20acd0 test); z += |G(front) - G(back)| / 5. With W = Overall_Width x Scale_Factor > 0, the same across
    // d rotated by +90 degrees gives the roll, from the + side to the - side; a cut of the - ray moves the + point to
    // p - d' t (retail writes the cut into the other point; kept).
    constexpr float kDeg = 0.017453292f, kRad = 57.295776f;
    const bool water = water_ && (u.lp.mask & kPassWater) != 0u;
    const auto ground = [&](V2 q) {
        const float h = height_(q.x, q.y);
        return water && h < water_height_ ? water_height_ : h;
    };
    const auto angle = [](V2 a, float az, V2 b, float bz) {
        if (az == bz && a.x == b.x) return 0.0f;
        const float dx = b.x - a.x, dy = b.y - a.y;
        return -(dmath::atan2(bz - az, dmath::sqrt(dy * dy + dx * dx)) * kRad);
    };
    const auto rotate = [](V2 v, float rad) {
        const float c = dmath::cos(rad), s = dmath::sin(rad);
        return V2{c * v.x - s * v.y, c * v.y + s * v.x};
    };
    const V2 p = u.m.pos;
    float z = ground(p);
    u.conform_pitch = 0.0f;
    u.conform_roll = 0.0f;
    const V2 d = rotate(V2{1.0f, 0.0f}, u.m.yaw * kDeg);
    if (const float len = u.d.overall_length; len > 0.0f) {
        const float half = len / 2.0f;
        V2 front = d * half + p;
        if (const float t = passability_ray(grid_, p, d, half, u.lp.mask); t < half) front = d * t + p;
        V2 back = d * (-len / 2.0f) + p;
        if (const float t = passability_ray(grid_, p, d * -1.0f, half, u.lp.mask); t < half) back = p - d * t;
        const float hf = ground(front), hb = ground(back);
        u.conform_pitch = angle(back, hb, front, hf);
        z = std::fabs(hf - hb) / 5.0f + z;
    }
    if (const float wid = u.d.overall_width; wid > 0.0f) {
        const V2 e = rotate(d, 1.5707964f);
        const float half = wid / 2.0f;
        V2 plus = e * half + p;
        if (const float t = passability_ray(grid_, p, e, half, u.lp.mask); t < half) plus = e * t + p;
        const V2 minus = e * (-wid / 2.0f) + p;
        if (const float t = passability_ray(grid_, p, e * -1.0f, half, u.lp.mask); t < half) plus = p - e * t;
        u.conform_roll = angle(plus, ground(plus), minus, ground(minus));
    }
    return z;
}

}  // namespace alamo::tactical::movement
