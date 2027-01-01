#include "movement_system_internal.hpp"
#include "alamo/core/frames.hpp"

namespace alamo::tactical::movement {

// ---------------------------------------------------------------- S7 collision layer (TACTICAL_GAPS §6.7)
// Candidates of unit `ai` (§5.2 item 4): the layer-0x10 objects in the 160 x 160 square around it, ascending id (index).
void MovementSystem::land_candidates(size_t ai, std::vector<uint32_t>& out) const {
    layer_box_query(units_[ai].m.pos, 0.5f * kCollisionCrowdBox, out);
    std::erase(out, static_cast<uint32_t>(ai));
}

// s78n t18 (MOVEMENT §5.3.1 item 3): the MovingVsMoving predictor 0x442540 - both movers along their remaining paths at
// their assumed speeds, directional radii of their footprint rectangles with the lane rule, inside trunc(fps x
// MovingVsMovingLookAheadTime) frames (45), + 1.5 s when either can crush the other and that other scatters.
bool MovementSystem::mvm_contact(const Unit& a, const Unit& b) const {
    // Gates (MOVEMENT §5.3): garrison host either side; MovingVsMoving only between equal raised states
    if (pair_gated(a, b) || raised(a) != raised(b)) return false;
    const float fps_t = 30.0f * cfg_.constants.moving_vs_moving_look_ahead_time;
    int32_t frames = frames_trunc(fps_t);
    if ((crushes(a, b) && scatters(b)) || (crushes(b, a) && scatters(a))) frames += 45;
    std::vector<V2> sa, sb;
    const auto track = [this](const Unit& u, std::vector<V2>& scratch) {
        FootTrack t;
        t.pos = u.m.pos;
        t.yaw = u.m.yaw;
        const StackPoly sp = stack_poly(u, scratch);  // along the path stack
        t.path = sp.pts;
        t.next = sp.next;
        t.speed = u.m.speed;
        t.max_speed = u.d.team_container && u.team_cap < kInf ? u.team_cap : u.lp.max_speed;
        const V2 h = foot_half(u);
        t.hx = h.x;
        t.hy = h.y;
        return t;
    };
    return foot_moving_contact(track(a, sa), track(b, sb), frames);
}

// MovingVsStopped contact: distance along a's remaining path to touching b within the look-ahead, or -1. s78n t14 part B
// (MOVEMENT §5.3 0x683790): the look-ahead is max(MovingVsMovingLookAheadTime, the type's MovementPredictionInterval) -
// s78n t18 review: of every mover type (FoC: AT-AT and Veers 5.0, Pod Walker 12, SPMA-T 4.0, Juggernaut 3.0, T4-B 3.0),
// not only of squad containers - plus 1.5 s when the mover can push the obstacle (0x5c8900 crushes, 0x5c8890 scatters).
// s78n t18 (MOVEMENT §5.3.1 item 2, 0x441b60): the swept-point test of the mover's path against the obstacle's
// rectangle centre with the directional radii rho(mover, cos to the segment direction) + rho(obstacle, cos to its
// facing); hit when the path length d to the contact has d / max speed < the look-ahead frames. While the mover turns in
// place (the port's start turn) the test is one zero-length segment at its position with its facing as the axis and its
// box swollen toward a square by clamp(|heading error| / 90 degrees).
float MovementSystem::mvs_look_distance(const Unit& a, const Unit& b) const {
    // 0x683790: d / max speed < fps x max(MovingVsMovingLookAheadTime, the type's MovementPredictionInterval), + 1.5 s
    // when the mover can push the obstacle (it crushes it and the obstacle scatters)
    float secs = cfg_.constants.moving_vs_moving_look_ahead_time;
    secs = std::max(secs, a.d.movement_prediction_interval);
    if (crushes(a, b) && scatters(b)) secs += 1.5f;
    const float vmax = a.d.team_container && a.team_cap < kInf ? a.team_cap : a.lp.max_speed;
    return vmax * secs * 30.0f;
}

float MovementSystem::mvs_contact(const Unit& a, const Unit& b) const {
    if (!unit_moving(a)) return -1.0f;
    // Gates (MOVEMENT §5.3): garrison host either side; a raised mover takes only a raised obstacle
    if (pair_gated(a, b) || (raised(a) && !raised(b))) return -1.0f;
    const float look = mvs_look_distance(a, b);
    std::vector<V2> scratch;
    const StackPoly sp = stack_poly(a, scratch);  // the path stack (the top record, then the order path)
    if (!(look > 0.0f) || sp.next >= sp.pts.size()) return -1.0f;
    V2 ha = foot_half(a);
    float turn_yaw = kNoFacing;
    if (in_place_turn(a)) {  // vf +0x1b0 (states 0xF / 0x10 / 0x11)
        const float err = std::fabs(wrap_deg(heading_deg(sp.pts[sp.next] - a.m.pos) - a.m.yaw));
        const float k = std::clamp(err / 90.0f, 0.0f, 1.0f), mx = std::max(ha.x, ha.y);
        ha = {ha.x + (mx - ha.x) * k, ha.y + (mx - ha.y) * k};
        turn_yaw = a.m.yaw;
    }
    return foot_path_contact(a.m.pos, sp.pts, sp.next, ha, foot_of(b), look, turn_yaw,
                             cfg_.constants.approximation_forward_distance,  // mcx4 t11
                             cfg_.constants.thin_cos());  // #713
}

// StoppedVsStopped contact 0x686500 (MOVEMENT §5.3 / §5.3.1 item 1): the garrison-host gate (no hover test), then the
// overlap coefficient of the two footprint rectangles > MinimumStoppedVsStoppedOverlapCoefficient.
bool MovementSystem::svs_overlap(const Unit& a, const Unit& b) const {
    return !pair_gated(a, b) && foot_overlap_coefficient(foot_of(a), foot_of(b)) > cfg_.constants.minimum_stopped_vs_stopped_overlap;
}

// Collision checks (0x508170 side, §5.2): every FramesPerCollisionCheck frames per unit, ascending id; a qualifying
// pair without a collision object gets one (pair filter 0x5c7900), appended in list order.
void MovementSystem::detect_collisions(uint32_t frame) {
    const MovementConstants& k = cfg_.constants;
    std::vector<uint32_t> cand;
    for (size_t ai = 0; ai < units_.size(); ++ai) {
        Unit& a = units_[ai];
        // §4.3-4.6: air units take no part in land collision; FIGHTER_FLYING §7.5 item 1: a squad member is never a
        // collision checker (it is not registered)
        if (!land_layer_object(a)) continue;
        // s78n t20 batch 1 (MOVEMENT §5.2 items 2 / 5 / 7): the check runs on the locomotor's countdown, so an object without
        // a locomotor (a death-clone obstacle) is never a checker - only a candidate (and the pair filter's "neither side
        // has a locomotor" then never applies: the checker has one)
        if (a.d.no_locomotor) continue;
        // mov1 t04 (BKR1_RE_ANSWERS Q5 [H]): detection 0x508170 rebuilds the position approximation (and +0x28c) when the
        // countdown pack +0x275 has run out, then sets it to FramesPerPositionApproximationRebuild (8): a per-unit phase
        if (a.approx_countdown <= 0) {
            refresh_near_end(a);
            a.approx_countdown = static_cast<int32_t>(k.frames_per_position_approximation_rebuild);
        }
        --a.approx_countdown;
        if (a.check_countdown > 0) {
            --a.check_countdown;
            continue;
        }
        a.check_countdown = static_cast<int32_t>(k.frames_per_collision_check) - 1;
        ++stats_.collision_checks;
        land_candidates(ai, cand);
        // s78n t20 (MOVEMENT §5.2 item 7): the pair is classified from "Moving" alone (unit_moving: no order test) - a
        // unit on a pushed path, a StoppedVsStopped path or a detour is a checker and the moving side
        if (unit_moving(a)) {
            for (uint32_t bi : cand) {
                const Unit& b = units_[bi];
                // (the candidates are layer objects: FIGHTER_FLYING §7.8, a squad member is never one)
                if (!collision_classes_interact(a.d.collision_class, b.d.collision_class)) continue;
                if (coll_.has_pair(a.d.id, b.d.id)) continue;
                CollisionKind kind = CollisionKind::MovingVsMoving;
                if (unit_moving(b)) {
                    // s78n t23 (MOVEMENT §5.4.6): every Moving / Moving pair the predictor finds gets a record (crusher
                    // pairs and squad containers included)
                    if (!mvm_contact(a, b)) continue;
                } else {
                    // s78n t20 (MOVEMENT §5.4.5 item 4): a crusher takes a record with a standing unit it crushes like any
                    // pair (the detection has no crush test; the look-ahead adds 1.5 s when the victim scatters). The
                    // decision pushes a scattering victim once (a crush-flee path), then - or otherwise - the crusher
                    // drives on at full speed (state 4); the crush pass (§5.5) kills what it runs over.
                    if (mvs_contact(a, b) < 0.0f) continue;
                    kind = CollisionKind::MovingVsStopped;
                }
                coll_.add(kind, a.d.id, b.d.id, frame);
                ++stats_.collisions_created;
            }
        } else {
            for (uint32_t bi : cand) {
                const Unit& b = units_[bi];
                // a moving candidate is skipped: its own iteration finds the pair
                if (unit_moving(b) || !collision_classes_interact(a.d.collision_class, b.d.collision_class)) continue;
                // s78n t18 (MOVEMENT §5.3.1 item 1, 0x686500): the overlap coefficient of the two footprint rectangles
                if (!svs_overlap(a, b)) continue;
                if (coll_.has_pair(a.d.id, b.d.id)) continue;
                coll_.add(CollisionKind::StoppedVsStopped, a.d.id, b.d.id, frame);
                ++stats_.collisions_created;
            }
        }
    }
}

// Driver 0x50a780 (MOVEMENT §5.4.1): every record is serviced every frame. Validity first: a record whose participants
// are gone or left the layer is dropped. Then the records that do not take the quota pass - the decided
// MovingVsMoving ones and every StoppedVsStopped - are serviced in creation order; then the others in priority order, each
// record's state service - a state-None record is decided only while the dynamic pathfinder's quota allows, else it
// waits. `rng` = the battle's synced stream: s78n t23, the MovingVsMoving retry draws of §5.4.6 (mvm_fail and the passed
// retry frames of states 10 / 12), in service order. Last, the records' speed answers (vf +0x40, 0x509ea0) are folded per
// unit in list order: the lowest speed, and the "at once" flag of the last record that writes one (MovingVsStopped and
// MovingVsMoving; a StoppedVsStopped record answers max speed and leaves the flag).
void MovementSystem::drive_collisions(uint32_t frame, SimRng& rng) {
    for (Unit& u : units_) {
        u.coll_speed = kInf;
        u.coll_now = false;
    }
    const float half = 0.5f * kCollisionCrowdBox;
    std::vector<uint32_t> crowd;
    coll_.run(
        frame, [&](CollisionObject& c) { return collision_valid(c); },
        // vf +0x50 "takes the quota pass": MovingVsStopped always, StoppedVsStopped never, MovingVsMoving only in state 0
        // when the chooser asks for a set-up (s78n t23 review fix 2, MOVEMENT §5.4.1 "The stamp in full" item 5,
        // 0x6811c0: the chooser without side effects, mode != 0 - a Pass or a Path Around; a mode-0 result is decided
        // at once in the first pass); s78n t24 (MOVEMENT §5.4.7 item 2): TerrainCollision only in state 0
        [&](const CollisionObject& c) {
            if (c.kind == CollisionKind::Terrain) return c.state == CollisionState::Active;
            if (c.kind != CollisionKind::MovingVsMoving) return c.kind == CollisionKind::MovingVsStopped;
            if (c.state != CollisionState::Active) return false;
            const int32_t ia = find(c.a), ib = find(c.b);
            return mvm_choose(c, units_[static_cast<size_t>(ia)], units_[static_cast<size_t>(ib)], false).mode != 0;
        },
        [&](const CollisionObject& c) {
            // 5 x the land object-grid objects in the 160 x 160 box on the participants' XY midpoint (the
            // layer-0x10 box query - a squad counts once, as its container; both participants count). The keep pass
            // ran first, so both participants exist. (Not called for a one-participant Terrain record: its crowd is 0.)
            const V2 pa = units_[static_cast<size_t>(find(c.a))].m.pos, pb = units_[static_cast<size_t>(find(c.b))].m.pos;
            layer_box_query((pa + pb) * 0.5f, half, crowd);
            return static_cast<uint32_t>(crowd.size());
        },
        [&] { return planning_.land_quota_used < cfg_.constants.dynamic_land_complexity_quota; },
        [&](CollisionObject& c, bool full) { resolve_collision(c, full, frame, rng); });
    stats_.collisions_cancelled += coll_.last_cancelled();
    stats_.collisions_resolved += coll_.last_resolved();
}

// 0x509ea0 as the walk reads it - the lowest answer of each unit's records and the "at once" flag, folded right
// before the walk from every live record (after this tick's driver, detection and plans: a record detection just made
// answers its constructor values, 0 for a MovingVsMoving record, until the next driver services it).
void MovementSystem::fold_collision_answers() {
    // s78n t20 F6: the early arrival (resolve, record removed) set its mover's "at once" flag directly; [port] it is kept
    // through the fold below (before, the flag of any later record of that unit overwrote it)
    std::vector<uint32_t> early_now;
    for (uint32_t i = 0; i < units_.size(); ++i)
        if (units_[i].coll_now) early_now.push_back(i);
    for (const CollisionObject& c : coll_.list()) {
        Unit* a = unit_ptr(c.a);
        Unit* b = unit_ptr(c.b);
        if (!a || !b) continue;
        // max speed, flag untouched; a finished record is destroyed before the walk (driver step 3)
        if (c.kind == CollisionKind::StoppedVsStopped || c.state == CollisionState::Resolved) continue;
        a->coll_speed = std::min(a->coll_speed, record_answer(c, true));
        a->coll_now = c.now_a;
        b->coll_speed = std::min(b->coll_speed, record_answer(c, false));
        b->coll_now = c.now_b;
    }
    for (const uint32_t i : early_now) units_[i].coll_now = true;
}

void MovementSystem::resolve_collision(CollisionObject& c, bool full, uint32_t frame, SimRng& rng) {
    if (c.kind == CollisionKind::Terrain) {  // s78n t24 (MOVEMENT §5.4.7): one participant
        terrain_service(c, full, frame);
        return;
    }
    Unit& a = units_[static_cast<size_t>(find(c.a))];
    Unit& b = units_[static_cast<size_t>(find(c.b))];
    if (c.kind != CollisionKind::MovingVsMoving) {  // each service answers anew (0x67f080): max speed, no flag
        c.speed_a = c.speed_b = kInf;
        c.now_a = c.now_b = false;
    }
    switch (c.kind) {
        case CollisionKind::MovingVsMoving:  // s78n t23 (MOVEMENT §5.4.2 / §5.4.6): every pair
            mvm_service(c, a, b, full, frame, rng);
            return;
        case CollisionKind::MovingVsStopped:
            mvs_service(c, a, b, full, frame);  // s78n t18 (MOVEMENT §5.4.1)
            return;
        case CollisionKind::StoppedVsStopped:
            svs_service(c, a, b, frame);  // s78n t20 (MOVEMENT §5.4.3)
            return;
        case CollisionKind::Terrain: return;  // (above)
    }
}

// ---- s78n t18 (MOVEMENT §5.4.1 / §5.4.2): record life, the MovingVsStopped decision and the MovingVsMoving states ----

// A record is kept while both participants are layer objects; it then ends only by its state (MovingVsMoving
// too - its validity 0x680650, "either one not Moving", runs in its service).
bool MovementSystem::collision_valid(const CollisionObject& c) const {
    // s78n t24 (MOVEMENT §5.4.7 item 2): a Terrain record drops its unit when it is destroyed (vf +0x08) and is finished
    // with no participant (decision step 2 / service: state 3)
    if (c.kind == CollisionKind::Terrain) return find(c.a) >= 0 && land_layer_object(units_[static_cast<size_t>(find(c.a))]);
    const int32_t ia = find(c.a), ib = find(c.b);
    if (ia < 0 || ib < 0) return false;
    return land_layer_object(units_[static_cast<size_t>(ia)]) && land_layer_object(units_[static_cast<size_t>(ib)]);
}

float MovementSystem::record_answer(const CollisionObject& c, bool for_a) {
    if (c.kind == CollisionKind::MovingVsMoving && c.state == CollisionState::Active) return kInf;  // 0x680d00, state 0
    return for_a ? c.speed_a : c.speed_b;
}

bool MovementSystem::unit_moving(const Unit& u) const {
    // vf +0x1a8 0x42cc60: not suspended (pack +0x260; the port's speed factor 0) and (speed > 0 or a path record on its
    // stack); vf +0x1b0 0x42cd30: not suspended and turning in place (the start turn, the arrival turn, a container's
    // final-facing turn)
    return locomotor_moving(u) || (u.speed_factor > 0.0f && !u.d.no_locomotor && in_place_turn(u));
}

bool MovementSystem::locomotor_moving(const Unit& u) {
    // vf +0x1a8 0x42cc60 alone (unit_moving without vf +0x1b0)
    if (!(u.speed_factor > 0.0f) || u.d.no_locomotor) return false;  // s78n t20 batch 1: no locomotor, never Moving
    return u.m.speed > 0.0f || u.pushed || (u.has_goal && !u.need_path);
}

bool MovementSystem::locomotor_moving(ObjectId id) const {
    const Unit* u = unit_ptr(id);
    return u && locomotor_moving(*u);
}

bool MovementSystem::turning_in_place(ObjectId id) const {
    // vf +0x1b0 0x42cd30, the turning half of unit_moving. Space ships use
    // a timed turn rather than a walk state when aiming without translating.
    const Unit* u = unit_ptr(id);
    return u && u->speed_factor > 0.0f && !u->d.no_locomotor && (u->turning || in_place_turn(*u));
}

namespace bo3split {

uint8_t record_weight(CollisionKind k) {  // vf +0x30 (Terrain 4.0, the highest, MOVEMENT §5.4.7 item 2)
    switch (k) {
        case CollisionKind::MovingVsMoving: return 1;
        case CollisionKind::MovingVsStopped: return 2;
        case CollisionKind::StoppedVsStopped: return 3;
        case CollisionKind::Terrain: return 4;
    }
    return 0;
}
// s78n t20 batch 1 (MOVEMENT §5.4.4 item 5, 0x5c5910): a path record "on its last waypoint" after a cut - its index is past
// the end (a one-node or over-cut list), or it heads for its last point and the unit is already past that point's line
// (the line through it, normal = its segment's direction), so the index steps on. Then `next` = the point count.
bool record_finished(const std::vector<V2>& pts, uint32_t& next, V2 pos) {
    const size_t n = pts.size();
    if (static_cast<size_t>(next) + 1 == n && n >= 2) {
        const V2 nrm = normalize_retail(pts[n - 1] - pts[n - 2]);
        if (length_sq(nrm) > 0.0f && dot(pos - pts[n - 1], nrm) >= 0.0f) next = static_cast<uint32_t>(n);
    }
    if (static_cast<size_t>(next) < n) return false;
    next = static_cast<uint32_t>(n);
    return true;
}
}  // namespace bo3split

bool MovementSystem::claim(Unit& u, const CollisionObject& c, bool force, uint32_t frame) {
    const bool other = u.pushed && u.push_owner != kNoDetour && u.push_owner != c.seq;
    if (other && !force && !(record_weight(c.kind) > u.push_weight)) return false;
    if (other) {  // 0x559410: a claim by a new owner removes every collision-owned record of the unit
        end_push(u);
        u.around.clear();
        u.path_change = frame;
    }
    return true;
}

void MovementSystem::push_top(Unit& u, std::vector<V2> path, uint8_t kind, bool flee, const CollisionObject& c, uint32_t frame) {
    end_push(u);
    u.pushed = true;
    u.push_kind = kind;
    u.push_flee = flee;  // kind 7 (a crush-flee path), else kind 4
    u.push_owner = c.seq;
    u.push_weight = record_weight(c.kind);
    u.push_path = std::move(path);
    u.push_next = 1;
    u.around.clear();
    u.path_change = frame;  // pack +0x288 (a path record is pushed on its stack)
    u.approx_countdown = 0;  // a path push zeroes pack +0x275 (the next detection pass rebuilds)
    // s78n t23 (MOVEMENT §5.4.1 "The stamp in full" item 1): the push stamps the unit's held records (0x50a020). The
    // record that pushes is never stamped by its own detour - by the role test, the detour lands on its detourer.
    stamp_held(u, frame);
    if (u.d.team_container) {
        // s78n t14 (FIGHTER_FLYING §7.2 caller 4, 0x5ad140): a squad container's path that is not a formation path and
        // has >= 2 points re-lays toward wp1 - wp0. s78n t18 (MOVEMENT §5.4.1 "Push"): the path is marked started - a
        // standing container starts it at once, a moving one walks on along it (no braking coast, no arrival braking
        // carried over from the path below)
        if (u.push_path.size() >= 2) u.relay.push_back(u.push_path[1] - u.push_path[0]);
        u.coast = false;
        if (u.m.state == LocoState::WalkEndMove) u.m.state = LocoState::WalkMoving;
        else if (u.m.state != LocoState::WalkMoving) u.m.state = LocoState::WalkStopped;
    }
}

void MovementSystem::stamp_held(const Unit& u, uint32_t frame) {
    for (CollisionObject& o : coll_.list_mut()) {
        if (o.kind != CollisionKind::MovingVsMoving || (o.a != u.d.id && o.b != u.d.id)) continue;
        const ObjectId m = o.master == 0 ? o.a : o.b;
        if ((o.state == CollisionState::PathAround && m == u.d.id) || (o.state == CollisionState::Pass && m != u.d.id))
            o.redecide = frame + 2;
    }
}

// #715: the lead-in path of a land formation member to its form-up point (ShouldSkipLandFormup clear): a top record
// that no collision owns (owner kNoDetour, weight 0), kind kFormupRecord.
void MovementSystem::push_formup(Unit& u, V2 point, uint32_t frame) {
    if (!(length_sq(point - u.m.pos) > 0.0f)) return;  // already there
    end_push(u);
    u.pushed = true;
    u.push_kind = kFormupRecord;
    u.push_path = {u.m.pos, point};
    u.push_next = 1;
    u.around.clear();
    u.path_change = frame;
    u.approx_countdown = 0;
    if (u.d.team_container) {  // as push_top: a squad container starts the record at once (FIGHTER_FLYING §7.2 caller 4)
        u.relay.push_back(u.push_path[1] - u.push_path[0]);
        u.coast = false;
        if (u.m.state == LocoState::WalkEndMove) u.m.state = LocoState::WalkMoving;
        else if (u.m.state != LocoState::WalkMoving) u.m.state = LocoState::WalkStopped;
    }
}

bool MovementSystem::pop_top(Unit& u, bool walked, uint32_t frame) {
    const uint8_t kind = u.push_kind;
    const uint32_t resume = u.push_resume;
    end_push(u);
    u.around.clear();
    u.path_change = frame;  // the record is popped (pack +0x288)
    LandMotion& m = u.m;
    const size_t n = m.path.size();
    if (!walked || !u.has_goal || u.need_path) return false;
    // s78n t20 batch 1: an order path cut to its end underneath (0x54e780 leaves its index; MOVEMENT §5.4.4 item 5) has
    // no waypoint left - arrived where it stands
    if (n < 2 || m.next >= n) return true;
    // A detour rejoins the order path on the segment that ends at `resume` (the path size: it ended past the path end).
    if (kind == 2) m.next = std::max(m.next, std::min(resume, static_cast<uint32_t>(n)));
    if (m.next == 0) m.next = 1;
    // 0x620820: the waypoint index steps past every waypoint line the unit has already crossed (the line through the
    // waypoint, normal = the bisector of its two segments; the last waypoint: its segment's direction)
    while (static_cast<size_t>(m.next) + 1 < n) {
        const V2 w = m.path[m.next];
        const V2 nrm = normalize_retail(normalize_retail(w - m.path[m.next - 1]) + normalize_retail(m.path[m.next + 1] - w));
        if (!(length_sq(nrm) > 0.0f) || dot(m.pos - w, nrm) < 0.0f) break;
        ++m.next;
    }
    if (static_cast<size_t>(m.next) + 1 == n) {
        const V2 nrm = normalize_retail(m.path[n - 1] - m.path[n - 2]);
        if (length_sq(nrm) > 0.0f && dot(m.pos - m.path[n - 1], nrm) >= 0.0f) m.next = static_cast<uint32_t>(n);
    }
    return m.next >= n;
}

MovementSystem::StackPoly MovementSystem::stack_poly(const Unit& u, std::vector<V2>& scratch) const {
    const bool order = u.has_goal && !u.need_path && u.m.next < u.m.path.size();
    if (!u.pushed) return {u.m.path, order ? u.m.next : static_cast<uint32_t>(u.m.path.size())};
    scratch.clear();
    for (size_t i = u.push_next; i < u.push_path.size(); ++i) scratch.push_back(u.push_path[i]);
    if (order) {
        size_t from = u.m.next;
        if (u.push_kind == 2) from = std::max(from, static_cast<size_t>(u.push_resume));
        for (size_t i = from; i < u.m.path.size(); ++i) scratch.push_back(u.m.path[i]);
    }
    return {scratch, 0u};
}

void MovementSystem::stack_points(const Unit& u, std::vector<V2>& out) const {
    std::vector<V2> scratch;
    const StackPoly sp = stack_poly(u, scratch);
    std::vector<V2> pts{u.m.pos};
    for (size_t i = sp.next; i < sp.pts.size(); ++i)
        if (!(pts.back() == sp.pts[i])) pts.push_back(sp.pts[i]);
    out = std::move(pts);
}

V2 MovementSystem::type_half(const Unit& u) const {
    if (u.d.type_hx >= 0.0f && u.d.type_hy >= 0.0f) return {u.d.type_hx, u.d.type_hy};
    if (u.d.hard_x > 0.0f || u.d.hard_y > 0.0f) return {std::max(u.d.hard_x, 0.0f), std::max(u.d.hard_y, 0.0f)};
    return {u.d.radius, u.d.radius};  // [port] not given and no hard extents: the soft radius
}

SpaceHull MovementSystem::path_hull(const Unit& u) const {
    const V2 half = type_half(u);
    return {half.x, half.y};
}

// 0x396b70 (MOVEMENT §5.3 "When the deployed pair is used"): a squad container's joint slot box; else, deploying or
// deployed, the deployed Y alone when it is set (the per-axis 0x372100: no X test); else the normal half extents' y.
// Undeploying (0x1A) uses the normal extents.
float MovementSystem::half_width(const Unit& u) const {
    if (u.d.team_container && u.team_boxed) return u.team_box_hy;
    if (deployed_extents(u) && u.d.hard_y_deployed > 0.0f) return u.d.hard_y_deployed;
    if (u.d.hard_x > 0.0f || u.d.hard_y > 0.0f) return std::max(u.d.hard_y, 0.0f);
    return u.d.radius;
}

bool MovementSystem::set_collision_info(ObjectId id, const CollisionInfo& info) {
    Unit* u = unit_ptr(id);
    if (!u) return false;
    u->ci = info;
    return true;
}

bool MovementSystem::collision_info(ObjectId id, CollisionInfo& out) const {
    const Unit* u = unit_ptr(id);
    if (!u) return false;
    out = u->ci;
    return true;
}

std::span<const V2> MovementSystem::top_path(ObjectId id) const {
    const Unit* u = unit_ptr(id);
    if (!u || !u->pushed) return {};
    return u->push_path;
}

std::span<const HoldTag> MovementSystem::top_tags(ObjectId id) const {
    const Unit* u = unit_ptr(id);
    if (!u || !u->pushed) return {};
    return u->push_tags;
}

float MovementSystem::walk_max_speed(const Unit& u) const {
    if (u.d.team_container && u.team_cap < kInf) return u.team_cap * (u.pushed && u.push_flee ? cfg_.constants.fleeing_infantry_speed_bonus : 1.0f);
    return loco_max_speed(u);
}

V2 MovementSystem::wanted_dir(const Unit& u) const {
    // the locomotor's wanted facing (vf +0x1f8): the direction to its current waypoint (of the top of its path
    // stack), else its facing
    std::vector<V2> scratch;
    const StackPoly sp = stack_poly(u, scratch);
    if (sp.next < sp.pts.size()) {
        const V2 d = normalize_retail(sp.pts[sp.next] - u.m.pos);
        if (length_sq(d) > 0.0f) return d;
    }
    return dir_from_deg(u.m.yaw);
}

float MovementSystem::record_cap(const Unit& u) const {
    // 0x509ea0: the lowest speed its collision records answer it (as last serviced)
    float cap = kInf;
    for (const CollisionObject& c : coll_.list()) {
        if (c.kind == CollisionKind::StoppedVsStopped) continue;  // answers max speed
        if (c.a == u.d.id) cap = std::min(cap, record_answer(c, true));
        if (c.b == u.d.id) cap = std::min(cap, record_answer(c, false));
    }
    return cap;
}

// 0x683ee0 with r = 0x3969f0: b lies behind a's facing by more than the two footprint radii.
bool MovementSystem::mvs_behind(const Unit& a, const Unit& b) const {
    return dot(b.m.pos - a.m.pos, dir_from_deg(a.m.yaw)) < -(foot_radius(a) + foot_radius(b));
}

// 0x67eb90 with r = 0x397780: either one lies behind the other's facing by more than 1.3 x (r0 + r1).
bool MovementSystem::mvm_passed(const Unit& a, const Unit& b) const {
    const float r = 1.3f * (steer_radius(a) + steer_radius(b));
    return dot(b.m.pos - a.m.pos, dir_from_deg(a.m.yaw)) < -r || dot(a.m.pos - b.m.pos, dir_from_deg(b.m.yaw)) < -r;
}

// Slave speed 0x67f590(x, y) -> 0x67f130(x, y) (MOVEMENT §5.4.2). `touch`: the two footprints touch (the "at once" flag).
float MovementSystem::slave_speed(const Unit& x, const Unit& y, bool& touch) const {
    touch = false;
    const float vmax = walk_max_speed(x);
    const V2 fx = dir_from_deg(x.m.yaw), fy = dir_from_deg(y.m.yaw);
    const V2 rel = y.m.pos - x.m.pos;
    // separate lanes: the facings within 10 degrees of parallel or anti-parallel and y at least hy_x + hy_y to the side
    // (the half widths 0x396b70, with their deployed switch)
    if (std::fabs(dot(fx, fy)) >= 0.9848f && std::fabs(cross(fx, rel)) >= half_width(x) + half_width(y)) return vmax;
    return closing_speed(x, y, touch);
}

// 0x67f130(x, y): the speed at which x closes on y without running into it (MOVEMENT §5.4.2), no lane test.
float MovementSystem::closing_speed(const Unit& x, const Unit& y, bool& touch) const {
    touch = false;
    const float vmax = walk_max_speed(x);
    const V2 fx = dir_from_deg(x.m.yaw), fy = dir_from_deg(y.m.yaw);
    const V2 rel = y.m.pos - x.m.pos;
    const float v = x.m.speed;
    const float vmin = std::min(x.sp.min_speed, vmax);
    const V2 d = normalize_retail(rel);
    const float cy = y.m.speed * dot(fy, d), cx = -vmax * dot(fx, d);
    if (cx + cy >= 0.0f) return vmax;  // x is not closing even at full speed
    const float gap = foot_gap(foot_of(x), foot_of(y));
    if (gap == 0.0f) touch = true;
    float tau = gap / -(cx + cy);
    const float follow = cx == 0.0f ? 0.0f : std::clamp(std::fabs(cy / cx) * vmax * 0.8f, vmin, vmax);
    // s78n t18 review: a squad container's rate 0x5ab540 taken here (team_rate), not Unit::team_accel - that is the
    // walk's copy of the tick before (the driver runs first) and is not saved, so a loaded battle had 0 in its first tick
    const float rate = x.d.team_container ? team_rate(x) : 0.0f;
    const float dec = x.d.team_container ? (rate > 0.0f ? rate : vmax) : walk_decel(x, vmax);
    if (follow < v && dec > 0.0f) tau = std::max(0.0f, tau - (v - follow) / dec);
    const float k = std::clamp(tau / (30.0f * cfg_.constants.moving_vs_moving_look_ahead_time), 0.0f, 1.0f);
    if (cy > 0.0f) return gap <= 0.0f ? 0.0f : follow + (vmax - follow) * k;  // y moves away along the line
    return vmin + (vmax - vmin) * k;
}

// s78n t20 (MOVEMENT §5.4.6, 0x5c69f0; the MovingVsStopped answer 0x684660 in state 1).
float MovementSystem::follow_speed(const Unit& s, const CollisionObject& c) const {
    const float vf = s.formation_speed;
    if (!holds_path(s, c) || !s.in_formation || !(vf > 0.0f) || !(vf < kInf) || s.push_path.size() < 2) return kInf;
    float len = 0.0f;
    for (size_t i = 1; i < s.push_path.size(); ++i) len += distance(s.push_path[i - 1], s.push_path[i]);
    const float straight = distance(s.push_path.front(), s.push_path.back());
    if (!(straight > 0.0f)) return kInf;
    return std::min(walk_max_speed(s), vf * len / straight);
}

bool MovementSystem::on_blocked_cell(const Unit& u) const {
    if (u.d.no_locomotor) return false;  // s78n t20 batch 1: the test needs a locomotor (a clone stands on its own stamp)
    const bool order = u.has_goal && !u.pushed;  // the order path is the top record (or will be, once planned)
    if (order && (u.need_path || u.forced || u.m.next < u.m.escape_until)) return false;  // forced ([port] see the header)
    return !grid_.passable_world(u.m.pos, u.lp.mask);
}

void MovementSystem::collision_stop(Unit& u, const CollisionObject& c, uint32_t frame) {
    const bool own = u.push_owner == kNoDetour || u.push_owner == c.seq;  // 0x42cba0: the pack's path owner is 0 or c
    // 0x554480(pack, unit, id != 0): every record of the stack is destroyed
    end_push(u);
    // bkm1 t07 (MOVEMENT §3.5.2 G, §4.6.2): a new order that is not planned yet lives in its formation's block, not
    // on the path stack, so the Stop of the old path's records leaves it: the unit stands and plans it when its turn comes
    if (!(u.has_goal && u.need_path)) {
        if (u.has_goal) u.arrived = true;
        u.has_goal = false;
        u.need_path = false;
        if (u.start_frame == kStartPending) u.start_frame = 0;
    }
    u.m.path.clear();
    u.m.next = 0;
    u.m.escape_until = 0;
    u.around.clear();
    u.path_change = frame;  // pack +0x288: the stack changed
    u.fturn = u.path_started = false;
    if (own) {  // state 0x16, pack +0xec / +0xf0 := 0 at once
        u.m.speed = 0.0f;
        u.m.state = LocoState::WalkStopped;
        u.coast = false;
    } else {
        brake_to_stop(u, frame);
    }
}

// ---- s78n t24 (MOVEMENT §5.4.7): TerrainCollision ----

// The failed-step report 0x509090 (serial commit pass, ascending unit index): the step was not committed; the speed is
// zeroed at once and a one-participant record is made - every failed step makes one (no count, no duplicate rule).
// [port] it is decided by the next tick's driver pass (the frame order of the steps against the driver is not read).
void MovementSystem::terrain_report(Unit& u, uint32_t frame) {
    u.m.speed = 0.0f;
    coll_.add(CollisionKind::Terrain, u.d.id, kNoParticipant, frame);
    ++stats_.collisions_created;
    ++stats_.terrain_records;
}

// Decision 0x687ff0 (quota pass, full) / service 0x687ea0. The record answers max speed and no "at once" flag in every
// state (the steering vector is zero: team_steer_recs). [port] a failed Path Around stops the unit and the record is
// dropped at once (retail keeps it in its state 4 for ever, with no effect but its zero steering vector of weight 4).
void MovementSystem::terrain_service(CollisionObject& c, bool full, uint32_t frame) {
    using S = CollisionState;
    c.speed_a = c.speed_b = kInf;
    c.now_a = c.now_b = false;
    const int32_t iu = find(c.a);
    if (iu < 0) {  // no participant
        c.state = S::Resolved;
        return;
    }
    Unit& u = units_[static_cast<size_t>(iu)];
    if (u.d.no_locomotor) {  // state 2
        c.state = S::Resolved;
        return;
    }
    if (c.state == S::Resolving) {  // state 1: ends when no path record of the unit is owned by it
        if (!holds_path(u, c)) c.state = S::Resolved;
        return;
    }
    if (c.state != S::Active) return;
    // state 0: the own position impassable -> Stop (every path record destroyed), state 2
    if (on_blocked_cell(u)) {
        collision_stop(u, c, frame);
        ++stats_.terrain_stops_cell;
        c.state = S::Resolved;
        return;
    }
    if (!full) return;  // waits for the quota
    // Path Around (no obstacle, flag 0, kind 3, flags 0): D = r_u + 40, no last-point drop
    std::vector<V2> scratch;
    std::span<const V2> base;
    uint32_t cur = 0;
    const bool has_base = around_base(u, scratch, base, cur);
    if (path_around(c, u, nullptr, false, 3, 0, frame)) {
        // waypoint 0 := (1.0, 0.0). s78n t26.2 (MOVEMENT §5.4.7 item 6, §3.5.2 A / B.4): the detour record's speed fraction
        // 0 on waypoint 0 - the corner cap sends a moving unit to End Move, and the start rule (fraction 0 fails its
        // close-enough clause) turns it in place onto the first leg before it moves; a squad container: its start turn
        // (FIGHTER_FLYING §7.7 item 7)
        u.push_frac = {0.0f};
        if (u.d.team_container) u.m.state = LocoState::WalkStopped;
        ++stats_.terrain_detours;
        c.state = S::Resolving;
        return;
    }
    collision_stop(u, c, frame);  // failed: Stop, state 4 ([port] dropped)
    if (has_base) {
        ++stats_.terrain_stops_failed;
    } else {
        ++stats_.terrain_stops_nobase;
    }
    c.state = S::Resolved;
}

// mov1 t04 (BKR1_RE_ANSWERS Q5 [H]): pack +0x28c, written only by the position approximation 0x505fe0. Nothing
// is written while the locomotor is not moving or its speed is 0, nor with a missing or unstarted top record. Otherwise
// the walk is simulated along the top record from its current waypoint, then the record directly below it; +0x28c :=
// it ran out of path before the travelled distance reached L = max(MinLandPredictionDistance 60, 30 x max(the type's
// MovementPredictionInterval, LandPredictionTimeInterval 2.0) x max speed). [port] [M] the travelled distance is the
// remaining path length of the stack (unit -> top record -> the order path below; the port's stack has no third
// record), i.e. the simulated walk without its turn arcs; the rebuild runs on detection's countdown (detect_collisions),
// not at 0x50aad0's trim or the push search 0x441750.
void MovementSystem::refresh_near_end(Unit& u) const {
    if (!unit_moving(u) || !(u.m.speed > 0.0f)) return;
    const bool started = u.pushed || (u.d.team_container ? u.path_started : u.m.started);
    if (!started) return;
    std::vector<V2> pts;
    stack_points(u, pts);
    if (pts.size() < 2) return;  // no path record on the stack
    const MovementConstants& k = cfg_.constants;
    const float t = std::max(u.d.movement_prediction_interval, k.land_prediction_time_interval);
    const float look = std::max(k.min_land_prediction_distance, 30.0f * t * walk_max_speed(u));
    u.near_end = path_length(pts) < look;
}

// Destination blocked 0x684710(a, b): a's path approximation reaches the end of its path stack (pack +0x28c)
// and a's rectangle placed at the path end overlaps b's or that of a layer object standing within the 160 x 160 box
// around the end.
bool MovementSystem::destination_blocked(const Unit& a, const Unit& b) const {
    // s78n t20 batch 1: E = the end of the path stack (a collision-owned top record included), at or beyond the top
    // record's current waypoint line: n . (E - W) >= -0.1 (W = its current waypoint, n = the bisector of its two segments;
    // the last waypoint: its segment's direction)
    std::vector<V2> scratch;
    const StackPoly sp = stack_poly(a, scratch);
    if (sp.next >= sp.pts.size() || !near_path_end(a)) return false;
    const V2 e = sp.pts.back();
    const std::vector<V2>& top = a.pushed ? a.push_path : a.m.path;
    const uint32_t ti = a.pushed ? a.push_next : a.m.next;
    if (ti < top.size()) {
        const V2 w = top[ti];
        V2 nrm = normalize_retail(w - (ti > 0 ? top[ti - 1] : a.m.pos));
        if (static_cast<size_t>(ti) + 1 < top.size()) nrm = normalize_retail(nrm + normalize_retail(top[ti + 1] - w));
        if (length_sq(nrm) > 0.0f && dot(e - w, nrm) < -0.1f) return false;
    }
    // s78n t20 batch 1 (MOVEMENT §5.4.5 item 2): only objects with a locomotor count - a death clone never blocks the
    // destination
    const FootRect ra = foot_at(a, e);
    if (!b.d.no_locomotor && foot_overlap(ra, foot_of(b))) return true;
    std::vector<uint32_t> cand;
    layer_box_query(e, 0.5f * kCollisionCrowdBox, cand);
    for (uint32_t ci : cand) {
        const Unit& o = units_[ci];
        if (o.d.id == a.d.id || o.d.id == b.d.id || o.d.no_locomotor || unit_moving(o)) continue;
        if (foot_overlap(ra, foot_of(o))) return true;
    }
    return false;
}

// 0x6835c0: a holds no other record that is a StoppedVsStopped or a MovingVsStopped in which a is the obstacle, and the
// pair is not a Vehicle / Large / Giant mover against Infantry / Bike.
bool MovementSystem::side_step_ok(const Unit& a, const Unit& b, const CollisionObject& self) const {
    const int32_t ca = a.d.collision_class, cb = b.d.collision_class;
    if (ca >= kUccVehicle && ca <= kUccGiantVehicle && (cb == kUccInfantry || cb == kUccBike)) return false;
    for (const CollisionObject& c : coll_.list()) {
        if (c.seq == self.seq) continue;
        if (c.kind == CollisionKind::StoppedVsStopped && (c.a == a.d.id || c.b == a.d.id)) return false;
        if (c.kind == CollisionKind::MovingVsStopped && c.b == a.d.id) return false;
    }
    return true;
}

// 0x684100 on a unit's order path (its kind-1 record): 0x54e780 with keep = the whole list's length (from its first point,
// the part already walked included) less c; the waypoint index is not touched (s78n t20 batch 1, MOVEMENT §5.4.4 item 5).
bool MovementSystem::cut_order_path(Unit& u, float c, uint32_t frame) {
    LandMotion& m = u.m;
    if (!u.has_goal || u.need_path || m.path.size() < 2) return false;
    float total = 0.0f;
    for (size_t i = 1; i < m.path.size(); ++i) total += distance(m.path[i - 1], m.path[i]);
    (void)cut_points(m.path, total - c);
    u.goal = m.path.back();
    u.path_change = frame;
    return true;
}

// 0x684100 on the collision-owned top record (a's top path is no formation path): the same cut; the hold-line tags past
// the new end (and on an appended point, which carries no id) are dropped.
void MovementSystem::cut_top_path(Unit& u, float c, uint32_t frame) {
    float total = 0.0f;
    for (size_t i = 1; i < u.push_path.size(); ++i) total += distance(u.push_path[i - 1], u.push_path[i]);
    const bool added = cut_points(u.push_path, total - c);
    const size_t n = u.push_path.size();
    std::erase_if(u.push_tags, [&](const HoldTag& h) { return h.index >= n || (added && static_cast<size_t>(h.index) + 1 == n); });
    u.path_change = frame;
}

// s78n t20 batch 1 (MOVEMENT §5.4.4 item 5 "What the unit then does", the Walk step 0x620820 / container step 0x5adfb0):
// a top record left on its last waypoint by a cut is finished. A collision-owned one over a started order path (the unit
// not in End Move) is popped and the unit walks on along the order path; otherwise the unit goes to End Move and brakes
// from where it is (brake_to_stop; [port] a finished order path ends as arrived at once, the braking follows).
// s78n t23 step 0 (t21 review items 1 and 4): run at the walk step (tick_land, after the collision driver, for the units
// a cut marked), not during the decision: a decision that goes on after the cut (early arrival false) sees the finished
// top record, on which Path Around fails (§1.5.1 item 2). An order path with nothing left to walk under the popped record
// (an over-cut follower, keep <= 0) ends as arrived, braking or not.
void MovementSystem::cut_finished(Unit& u, uint32_t frame) {
    if (u.pushed) {
        if (!record_finished(u.push_path, u.push_next, u.m.pos)) return;
        const bool below = u.has_goal && !u.need_path && frame >= u.start_frame && u.m.next < u.m.path.size() &&
                           (!u.d.team_container || u.path_started);
        if (!below || u.m.state == LocoState::WalkEndMove) {
            const bool used_up = u.has_goal && !u.need_path && u.m.next >= u.m.path.size();
            end_push(u);
            u.around.clear();
            u.path_change = frame;
            if (used_up) {
                u.has_goal = false;
                u.arrived = true;
                u.exit_host = -1;
                land_arrival_turn(u);
                arrival_turn_rest(u);
            }
            brake_to_stop(u, frame);
            return;
        }
        if (!pop_top(u, true, frame)) return;  // walks on along the order path
    } else if (!u.has_goal || u.need_path || !record_finished(u.m.path, u.m.next, u.m.pos)) {
        return;
    }
    u.has_goal = false;  // the order path has no waypoint left: arrived where it stands
    u.arrived = true;
    walk_out_done(u);
    u.around.clear();
    u.path_change = frame;
    land_arrival_turn(u);
    arrival_turn_rest(u);
    brake_to_stop(u, frame);
}

// Early arrival 0x685e10 with the cut 0x684100 (MOVEMENT §5.4.4; called on the mover's final leg with a blocked
// destination). A = the mover's path stack from its position (length L, end E). Obstacles: the layer objects whose box
// meets the 160 x 160 square on E, plus b, without every Moving one (the mover itself drops out as Moving). The box: the
// mover TYPE's half extents 0x371be0 (a squad container: (0, 0), not its joint slot box) with hx + 5, turned along the path.
// Scan s = L, L - 5, ..., the last test at s = 0 (its own position): the first point P whose box overlaps no listed
// footprint (touching counts) and, with a target, lies within the attack range (+ the target's radius) of it. With a
// spare point v: P farther from E than v -> fail, nothing changed. Else the path is cut by c = (L - s) + 3.0 (0x54e780,
// keep measured from each record's first point): a collision-owned top record alone; on a formation path (the order
// path on top) a's order path and those of the formation's members whose slot is behind a's and within the two half
// widths sideways, by the same c. A record the cut leaves on its last waypoint is finished (cut_finished). True iff b is
// at or ahead of P: (b - P) . n >= -0.001. [port] the target's radius is added whenever the host reports a target (the
// weapon-list test is [M]).
bool MovementSystem::early_arrival(Unit& a, const Unit& b, bool have_v, V2 v, uint32_t frame) {
    std::vector<V2> pts;
    stack_points(a, pts);
    if (pts.size() < 2) return false;
    float total = 0.0f;
    for (size_t i = 1; i < pts.size(); ++i) total += distance(pts[i - 1], pts[i]);
    const V2 end = pts.back();
    const V2 th = type_half(a);
    std::vector<uint32_t> cand;
    layer_box_query(end, 0.5f * kCollisionCrowdBox, cand);
    std::vector<FootRect> blockers;
    // s78n t20 batch 1 (MOVEMENT §5.4.4 item 2): every object without a locomotor and every Moving one is dropped
    if (!b.d.no_locomotor && !unit_moving(b)) blockers.push_back(foot_of(b));
    for (uint32_t ci : cand) {
        const Unit& o = units_[ci];
        if (o.d.id == a.d.id || o.d.id == b.d.id || o.d.no_locomotor || unit_moving(o)) continue;
        blockers.push_back(foot_of(o));
    }
    const bool has_target = a.ci.target >= 0;
    const float range = has_target ? a.ci.attack_range + a.ci.target_radius : 0.0f;
    // the point of A at arc length s and the unit direction of its segment there
    const auto at_arc = [&](float s, V2& n) {
        float acc = 0.0f;
        for (size_t i = 1; i < pts.size(); ++i) {
            const float l = distance(pts[i - 1], pts[i]);
            if (acc + l >= s || i + 1 == pts.size()) {
                n = normalize_retail(pts[i] - pts[i - 1]);
                return l > 0.0f ? lerp(pts[i - 1], pts[i], std::clamp((s - acc) / l, 0.0f, 1.0f)) : pts[i - 1];
            }
            acc += l;
        }
        n = V2{};
        return pts.back();
    };
    for (float s = total;; s = std::max(0.0f, s - 5.0f)) {
        V2 n{};
        const V2 p = at_arc(s, n);
        if (!(length_sq(n) > 0.0f)) n = dir_from_deg(a.m.yaw);
        const FootRect box{p, n, th.x + 5.0f, th.y, false};
        bool clear = true;
        for (const FootRect& o : blockers) clear = clear && !foot_overlap(box, o);
        if (clear && has_target && distance(p, a.ci.target_pos) > range) clear = false;
        if (clear) {
            if (have_v && distance(p, end) > distance(v, end)) return false;  // the spare point is nearer the end
            const float c = (total - s) + 3.0f;
            if (a.pushed) {  // the top path is no formation path: a's top record only (s78n t20 batch 1)
                cut_top_path(a, c, frame);
                a.cut_pending = true;  // s78n t23 step 0: finished at the walk step (cut_finished)
                return dot(b.m.pos - p, n) >= -0.001f;
            }
            const float ax = a.form_slot.x, ay = a.form_slot.y, hwa = half_width(a);
            if (a.form_id != 0) {  // a formation path: the kind-1 records of the members behind a's slot in its lane too
                for (Unit& m : units_) {
                    if (m.form_id != a.form_id || m.d.id == a.d.id) continue;
                    if (!(m.form_slot.x < ax) || std::fabs(m.form_slot.y - ay) > half_width(m) + hwa) continue;
                    if (cut_order_path(m, c, frame)) m.cut_pending = true;
                }
            }
            if (cut_order_path(a, c, frame)) a.cut_pending = true;
            return dot(b.m.pos - p, n) >= -0.001f;
        }
        if (s == 0.0f) return false;  // even its own position fails: nothing changed
    }
}

}  // namespace alamo::tactical::movement
