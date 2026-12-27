#include "alamo/tactical/movement/space_path.hpp"
#include "alamo/core/profile.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <utility>

namespace alamo::tactical::movement {

// ---------------------------------------------------------------- planner
// SpaceScratch::VisitTable - linear probing over a power-of-two slot array; clear() bumps a generation instead
// of touching the slots.
size_t SpaceScratch::VisitTable::slot_of(uint64_t key) const {
    // Fibonacci hashing: the product's top bits (every key bit reaches them)
    return static_cast<size_t>((key * 0x9E3779B97F4A7C15ull) >> shift_);
}

void SpaceScratch::VisitTable::next_gen() {
    if (++gen_ == 0) {  // wrapped: every slot reads as used by generation 0
        for (Slot& sl : slots_) sl.v.gen = 0;
        gen_ = 1;
    }
}

void SpaceScratch::VisitTable::clear(size_t expected) {
    // Cap initial active size to 16384 slots (256 KB, L2-resident) so retries with huge budgets don't thrash cache
    // when they visit fewer states; grow() still expands seamlessly if needed.
    const size_t target = std::min<size_t>(expected * 2, 16384u);
    size_t cap = 64;
    while (cap < target) cap *= 2;
    count_ = 0;
    n_ = cap;
    shift_ = 64u - static_cast<uint32_t>(std::countr_zero(cap));
    if (cap > slots_.size()) {
        slots_.assign(cap, Slot{});
        gen_ = 1;
        return;
    }
    next_gen();
}

SpaceScratch::Visit* SpaceScratch::VisitTable::find(uint64_t key) {
    if (n_ == 0) return nullptr;
    const size_t mask = n_ - 1;
    for (size_t i = slot_of(key);; i = (i + 1) & mask) {
        Slot& sl = slots_[i];
        if (sl.v.gen != gen_) return nullptr;
        if (sl.key == key) return &sl.v;
    }
}

SpaceScratch::VisitTable::Probe SpaceScratch::VisitTable::probe(uint64_t key) {
    if (n_ == 0) return {nullptr, 0};
    const size_t mask = n_ - 1;
    for (size_t i = slot_of(key);; i = (i + 1) & mask) {
        Slot& sl = slots_[i];
        if (sl.v.gen != gen_) return {nullptr, i};
        if (sl.key == key) return {&sl.v, i};
    }
}

void SpaceScratch::VisitTable::insert_at(size_t slot, uint64_t key, Visit v) {
    if (n_ == 0 || (count_ + 1) * 2 > n_) {
        emplace(key, v);
        return;
    }
    Slot& sl = slots_[slot];
    sl.key = key;
    sl.v.g = v.g;
    sl.v.closed = v.closed;
    sl.v.gen = gen_;
    ++count_;
}

void SpaceScratch::VisitTable::emplace(uint64_t key, Visit v) {
    if (n_ == 0 || (count_ + 1) * 2 > n_) grow();
    const size_t mask = n_ - 1;
    for (size_t i = slot_of(key);; i = (i + 1) & mask) {
        Slot& sl = slots_[i];
        if (sl.v.gen != gen_) {
            sl.key = key;
            sl.v.g = v.g;
            sl.v.closed = v.closed;
            sl.v.gen = gen_;
            ++count_;
            return;
        }
        if (sl.key == key) {
            sl.v.g = v.g;
            sl.v.closed = v.closed;
            return;
        }
    }
}

void SpaceScratch::VisitTable::grow() {
    moving_.clear();
    for (size_t i = 0; i < n_; ++i)
        if (slots_[i].v.gen == gen_) moving_.emplace_back(slots_[i].key, slots_[i].v);
    n_ = n_ == 0 ? 64 : n_ * 2;
    shift_ = 64u - static_cast<uint32_t>(std::countr_zero(n_));
    count_ = 0;
    if (n_ > slots_.size()) {
        slots_.assign(n_, Slot{});
        gen_ = 1;
    } else {
        next_gen();
    }
    for (const auto& [key, v] : moving_) emplace(key, v);
}

namespace {

constexpr float kTwoPi = 6.28318530717958647692f;

struct TryParams {
    float rot_div = 1.0f;
    float step_scale = 1.0f;
    uint32_t budget = 3500;
    float heuristic_div = 1.0f;
    float weight_dist = 0.0f;
    uint32_t mask = kSpaceDefaultMask;
    float speed = 0.0f;
    bool facing = false;       // the final facing is still required (tries 1 and 2)
    bool strict_goal = false;  // try 1: without a facing only op 4 ends the search
    bool waits = false;        // try 1 in space: ops 6, 7 and 18
    bool soft_static = false;  // from try 5: asteroids, ion storms and nebulae left the mask, but still cost
};

uint64_t vkey(int32_t cx, int32_t cy, int32_t b) {
    return (static_cast<uint64_t>(static_cast<uint32_t>(cx + (1 << 20)) & 0x1FFFFFu) << 40) |
           (static_cast<uint64_t>(static_cast<uint32_t>(cy + (1 << 20)) & 0x1FFFFFu) << 16) |
           static_cast<uint64_t>(static_cast<uint32_t>(b) & 0xFFFFu);
}

constexpr uint8_t kStartOp = 0xFF;  // the start node's operator (-1)

// 0x59e6b0: the operators that end at the wait speed; the others end at the plan speed.
bool wait_speed_op(uint8_t op) {
    return op == 6 || op == 7 || (op >= 15 && op <= 18) || (op >= 20 && op <= 22);
}
// 0x59a900: the operators whose successor may enter a state again: a closed one, or one with a better cost.
bool reexpand_op(uint8_t op) {
    return op == 1 || (op >= 5 && op <= 9) || op == 11 || op == 12 || op == 15 || op == 16 || (op >= 18 && op <= 22);
}
bool rejects_on_hit(uint8_t op) { return op == 4 || op == 15 || op == 16; }  // 0x599380
constexpr float kPi = 3.14159265358979323846f;
// REMAINING_GAPS §4.2: compass table 0x140a43b80 (ops 25-32), not normalised.
constexpr float kCompass[8][2] = {{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {1.0f, -1.0f},
                                  {0.0f, -1.0f}, {-1.0f, -1.0f}, {-1.0f, 0.0f}, {-1.0f, 1.0f}};
bool compass_op(uint8_t op) { return op >= 25 && op <= 32; }
bool turn_in_place_op(uint8_t op) { return op == 8 || op == 9 || op == 23 || op == 24; }
// Ops 17, 21 and 22 follow a slow turning circle.
bool circle_op(uint8_t op) { return op == 17 || op == 21 || op == 22; }

struct Search {
    const SpaceOccupancy& occ;
    const MovementConstants& k;
    const SpaceRequest& req;
    const TryParams& tp;
    SpaceScratch& sc;

    int32_t buckets = 24;
    float step_deg = 15.0f;
    float cos_far = -2.0f;  // cos(step_deg + 2 degrees), set by run()
    float D = 300.0f;
    float R = 0.0f;   // turning circle at the plan speed
    float rs = 0.0f;  // and at the wait speed
    float wait_speed = 0.0f;
    float accel = 0.0f, decel = 0.0f;
    float far_from_start_sq = 0.0f;
    float far_out_sq = 0.0f;
    bool endpoints_inside = true;
    int32_t gcx = 0, gcy = 0;
    float farthest = 0.0f;  // the longest way a pushed node had travelled
    uint32_t pushes = 0;
    float min_obs_factor = 0.0f;  // strict lower bound on motion_factor() for early visited-cell pruning
    bool facing = false;
    float goal_facing = 0.0f;
    int32_t goal_bucket = 0;
    V2 circ_c[2] = {};        // the slow circles through the goal pose: 0 = left (counter-clockwise), 1 = right
    float escape[2] = {};     // ops 8 / 9 (23 / 24): the signed turn to the first clear heading, 0 = none
    bool threat = false;      // REMAINING_GAPS §4.2: threat mode (ops 25-32 only)
    ThreatCost tcost{};

    int32_t cell(float v, float s) const { return static_cast<int32_t>(std::floor((v - s) * 1.5f / D)); }
    int32_t bucket(float h) const {
        return static_cast<int32_t>(std::floor(norm_deg(h) * static_cast<float>(buckets + 1) / 360.0f));
    }

    // 0x599380 / 0x59a630: tests a motion and returns its obstacle cost multiplier (<= 0: rejected).
    float motion_factor(V2 a, V2 b, float t0, float t1, uint8_t op) const {
        float f = 1.0f;
        const bool outside = !occ.inside_box(b);
        const float dist_start_sq = length_sq(b - req.start);
        if (outside) {
            if (endpoints_inside && (rejects_on_hit(op) || dist_start_sq > far_out_sq)) return -1.0f;
            f = k.off_map_cost_penalty;
        }
        const bool strict = rejects_on_hit(op) || (!req.land && dist_start_sq > far_from_start_sq);
        // Only what decides the result is looked for: a strict motion is rejected by a hit that is not a moving ship, any
        // other hit costs the same however many there are.
        const float obstacle = k.min_obstacle_cost_space / k.current_path_cost_coefficient_space;
        uint32_t bits = 0;
        const uint32_t soft = tp.soft_static ? (kSpaceAsteroid | kSpaceIonStorm | kSpaceNebula) & ~tp.mask : 0u;
        if (((tp.mask | soft) & 0x3Eu) != 0) {
            const uint32_t want = tp.mask | soft;
            // mcx4 t11: the static test is offset by SpaceStaticObstacleAvoidanceBonusDistance
            bits = occ.query_statics_only(a, b, req.radius + k.space_static_obstacle_avoidance_bonus_distance, req.self, want,
                                          strict ? tp.mask & ~kSpaceMoving : want) & want;
            if (strict && (bits & tp.mask & ~kSpaceMoving) != 0) return -1.0f;
        }
        uint32_t want = tp.mask & (kSpaceStatic | kSpaceMoving);
        if (bits != 0) want = strict ? want & kSpaceStatic : 0u;
        if (want != 0)
            bits |= occ.query_tracks_only(a, b, static_cast<float>(req.now) + t0, static_cast<float>(req.now) + t1, req.radius,
                                          req.layer, req.self, req.now, want, strict ? want & kSpaceStatic : want) & tp.mask;
        if (strict && (bits & tp.mask & ~kSpaceMoving) != 0) return -1.0f;
        return bits != 0 ? f * obstacle : f;
    }

    // 0x599170: covers `dist` from speed v0 toward the operator's speed. Adds the time and gives the speed at the end.
    // A leg too short for the whole change ends at v0 +- sqrt(2 a dist), as retail computes it.
    void travel(float dist, uint8_t op, float v0, float& dt, float& v) const {
        const float v1 = wait_speed_op(op) ? wait_speed : tp.speed;
        if (v0 == v1) {
            dt = dist / v0;
            v = v0;
            return;
        }
        const float a = v1 < v0 ? decel : accel;
        const float change = std::fabs(v0 * v0 - v1 * v1) / (a * 2.0f);
        if (dist <= change) {
            const float dv = std::sqrt(a * 2.0f * dist);
            v = v1 <= v0 ? v0 - dv : v0 + dv;
            dt = dv / a;
        } else {
            v = v1;
            dt = std::fabs(v1 - v0) / a + (dist - change) / std::max(v0, v1);
        }
    }

    // dir_from_deg(deg) through the scratch's memo (bit-identical: the same call on a miss)
    V2 dir(float deg) const {
        const uint32_t b = std::bit_cast<uint32_t>(deg);
        SpaceScratch::DirMemo& m = sc.dirs[(b * 2654435761u) >> 20];
        if (!m.used || m.bits != b) {
            m.d = dir_from_deg(deg);
            m.bits = b;
            m.used = true;
        }
        return m.d;
    }

    // 0x59c640: the tangent from p onto goal circle `side` (p itself inside the circle) and the arc from there to the
    // goal in the circle's direction, in radians.
    void goal_tangent(V2 p, int side, V2& t, float& angle) const {
        const V2 to = circ_c[side] - p;
        const float l = std::max(length(to), rs);
        const float tangent = std::sqrt(l * l - rs * rs);
        const float turn = dmath::acos(std::min(1.0f, tangent / l));
        t = p + rotated(unit(to), side == 0 ? -turn : turn) * tangent;
        const V2 from = unit(t - circ_c[side]), goal = unit(req.goal - circ_c[side]);
        angle = arc_angle(from, goal, side);
    }

    // 0x59c1c0: the arc along the slow circle on `side` of (p, heading) until the goal lies straight ahead: where it ends,
    // and its angle in radians. False when the goal is inside that circle.
    bool start_arc(V2 p, V2 fwd, int side, V2& out, float& angle) const {
        const V2 c = p + perp_left(fwd) * (side == 0 ? rs : -rs);
        const V2 from_goal = c - req.goal;
        const float l = length(from_goal);
        if (!(l >= rs) || !(l > 0.0f)) return false;
        const float tangent = std::sqrt(l * l - rs * rs);
        const float turn = dmath::acos(std::min(1.0f, tangent / l));
        out = req.goal + rotated(unit(from_goal), side == 0 ? turn : -turn) * tangent;
        const V2 ahead = req.goal - out;
        angle = arc_angle(fwd, length_sq(ahead) > 0.0f ? unit(ahead) : fwd, side);
        return true;
    }

    static V2 unit(V2 v) {
        const float l = length(v);
        return l > 0.0f ? v * (1.0f / l) : v;
    }
    static V2 rotated(V2 v, float rad) {
        float s = 0.0f, c = 1.0f;
        dmath::sincos(rad, s, c);
        return {v.x * c - v.y * s, v.x * s + v.y * c};
    }
    // The angle from unit vector a to b, turning left (side 0) or right.
    static float arc_angle(V2 a, V2 b, int side) {
        const float ang = dmath::acos(std::clamp(dot(a, b), -1.0f, 1.0f));
        return cross(a, b) * (side == 0 ? 1.0f : -1.0f) < 0.0f ? kTwoPi - ang : ang;
    }

    // Heuristic (frames). In facing mode ops 11, 12, 15 and 16 count the way over their goal circle, every other one the
    // distance x SpecialAlignedOperatorBonus.
    float hval(V2 pos, uint8_t op) const {
        if (!facing) return distance(pos, req.goal) / tp.speed;
        const bool left = op == 11 || op == 15;
        if (!left && op != 12 && op != 16) return distance(pos, req.goal) * k.special_aligned_operator_bonus / tp.speed;
        V2 t;
        float angle = 0.0f;
        goal_tangent(pos, left ? 0 : 1, t, angle);
        const float arc_len = angle * rs * (angle > kPi ? k.final_facing_180_penalty : 1.0f);
        return (arc_len + distance(pos, t) * k.special_aligned_operator_bonus) / tp.speed;
    }

    // 0x596d40: which operator may follow the one that made node `n`. A node whose speed is more than one step of
    // acceleration from the plan speed first changes speed; the same holds for the wait speed.
    bool allowed(const SpaceScratch::Node& n, uint8_t op) const {
        if (!tp.waits && (op == 6 || op == 7 || op == 18)) return false;
        if (wait_speed_op(op) && !(wait_speed > 0.0f)) return false;
        if (turn_in_place_op(op)) return true;
        // [port] Retail's gate below lets a ship whose acceleration is its full speed (no OverrideAcceleration) wait without
        // slowing down first. That wait is cheaper than flying on, so its whole way would be waits with a brake in each.
        if ((op == 7 || op == 18) && n.speed != wait_speed) return false;
        const bool off_plan = accel <= std::fabs(n.speed - tp.speed);
        const bool off_wait = accel <= std::fabs(n.speed - wait_speed);
        if (wait_speed_op(op)) {
            if (off_wait && op != 6 && op != 15 && op != 16 && op != 20) return false;
        } else if (off_plan && op != 5 && op != 19) {
            return false;
        }
        switch (n.op) {
            case 6: return op == 7;
            case 7: return op == 5 || op == 7;
            case 11: return op == 15;
            case 12: return op == 16;
            case 15: case 16: return op == 17;
            case 21: case 22: return op == 19;
            case kStartOp: return !(off_plan && off_wait) || op == (facing ? 19 : 5) || op == (facing ? 20 : 6);
            default: return true;
        }
    }

    // A successor before its cost: where it is, and the time and way from its parent.
    struct Step {
        V2 pos;
        float heading = 0.0f, dt = 0.0f, speed = 0.0f;
        float cost = 1.0f;  // the operator's multiplier (0x599380)
        float arc = 0.0f;   // ops 17, 21, 22: signed sweep in degrees
    };

    // Pushes a successor. The obstacle test runs only when the state can take it: a successor the visited table refuses
    // is dropped whatever its cost, so skipping the test changes nothing but time.
    void push(const SpaceScratch::Node& parent, int32_t parent_index, const Step& s, uint8_t op) {
        const float wh = wrap_deg(s.heading);
        const int32_t cx = cell(s.pos.x, req.start.x), cy = cell(s.pos.y, req.start.y);
        const uint64_t key = vkey(cx, cy, bucket(wh));
        const SpaceScratch::VisitTable::Probe pr = sc.visited.probe(key);
        SpaceScratch::Visit* const it = pr.visit;
        if (it && !reexpand_op(op) && (it->closed || parent.g + s.dt * s.cost * min_obs_factor > it->g)) return;
        float mult = motion_factor(parent.pos, s.pos, parent.time, parent.time + s.dt, op);
        if (mult <= 0.0f) return;
        mult *= s.cost;
        if (compass_op(op)) mult *= tcost.factor(s.pos);
        const float g = parent.g + s.dt * mult;
        if (it && it->g <= g && !reexpand_op(op)) return;
        // While only op 4 may end the search, the goal cell is not a state: every way into it stays open.
        if (facing || threat || !tp.strict_goal || cx != gcx || cy != gcy) {
            if (it) it->g = g;
            else sc.visited.insert_at(pr.slot, key, SpaceScratch::Visit{g, false});
        }
        SpaceScratch::Node n;
        n.pos = s.pos;
        n.heading = wh;
        n.time = parent.time + s.dt;
        n.g = g;
        n.speed = s.speed;
        n.parent = parent_index;
        n.op = op;
        n.arc = s.arc;
        n.key = key;
        const float travelled = n.time * tp.speed;
        farthest = std::max(farthest, travelled);
        const float w = travelled < tp.weight_dist ? 1.0f / tp.heuristic_div : 1.0f;
        sc.nodes.push_back(n);
        ++pushes;
        sc.heap.push(g + w * hval(s.pos, op), static_cast<int32_t>(sc.nodes.size() - 1));
    }

    // 0x5997a0: the arc from (p, fwd) onto the tangent through the goal. False when the goal is inside the circle.
    bool arc_to_goal(V2 p, V2 fwd, V2& np, float& nh) const {
        const V2 to = req.goal - p;
        const bool left = cross(fwd, to) >= 0.0f;
        const V2 c = p + perp_left(fwd) * (left ? R : -R);
        const V2 from_goal = c - req.goal;
        const float l = length(from_goal);
        if (!(l > R)) return false;
        const float s = R / l, cs = std::sqrt(std::max(0.0f, 1.0f - s * s));
        const V2 u = from_goal * (1.0f / l);
        const V2 t = left ? V2{u.x * cs - u.y * s, u.x * s + u.y * cs} : V2{u.x * cs + u.y * s, u.y * cs - u.x * s};
        np = req.goal + t * std::sqrt(l * l - R * R);
        nh = heading_deg(t * -1.0f);
        return true;
    }

    // Straight on along the node's heading.
    void straight(const SpaceScratch::Node& n, int32_t ni, V2 fwd, float dist, uint8_t op, float cost = 1.0f) {
        Step s;
        s.pos = n.pos + fwd * dist;
        s.heading = n.heading;
        s.cost = cost;
        travel(dist, op, n.speed, s.dt, s.speed);
        push(n, ni, s, op);
    }

    // Ops 17, 21 and 22: a slow circle over `angle` radians. [port] It takes the time of the wait speed whatever speed the
    // ship enters it with, as its turn steps do (chain_to_waypoints). Retail times it by the faster of the two speeds, so
    // a ship that need not slow down first would be through before its own steps.
    void circle(float angle, int side, Step& s) const {
        s.arc = angle * (360.0f / kTwoPi) * (side == 0 ? 1.0f : -1.0f);
        s.dt = angle * rs / wait_speed;
        s.speed = wait_speed;
    }

    // 0x596d40: operator `op` from node `n`.
    void expand(const SpaceScratch::Node& n, int32_t ni, V2 fwd, float dg, uint8_t op) {
        Step s;
        switch (op) {
            case 0: return straight(n, ni, fwd, std::min(dg, D), op);
            case 10: return straight(n, ni, fwd, D, op);
            case 7: case 18:
                return straight(n, ni, fwd, k.wait_operator_base_frame_time * wait_speed, op, k.wait_operator_cost_coefficient);
            case 1: {
                // A node whose heading is clearly more than step_deg (+ 2 degrees) off the goal cannot turn onto it in one
                // step: the dot product settles that without the atan2.
                const V2 to = req.goal - n.pos;
                if (dg > 1.0e-3f && dot(fwd, to) < cos_far * dg) return;
                const float err = std::fabs(wrap_deg(heading_deg(to) - n.heading));
                if (err < 0.01f || err > step_deg || !arc_to_goal(n.pos, fwd, s.pos, s.heading)) return;
                s.cost = 0.99f;
                travel(R * std::fabs(wrap_deg(s.heading - n.heading)) * kDegToRad, op, n.speed, s.dt, s.speed);
                break;
            }
            case 2: case 3: case 13: case 14: {
                const float turn = op == 2 || op == 13 ? step_deg : -step_deg;
                const float side = turn > 0.0f ? R : -R;
                s.heading = n.heading + turn;
                s.pos = n.pos + (perp_left(fwd) - perp_left(dir(s.heading))) * side;
                s.cost = 1.0f + 0.5f / std::max(1.0f, distance(s.pos, req.goal) / 400.0f);
                travel(R * step_deg * kDegToRad, op, n.speed, s.dt, s.speed);
                break;
            }
            case 4:
                // [port] Retail takes it from op 1 only, which wants the goal at least 0.01 degrees aside, so its try 1 never
                // ends on a goal dead ahead and its try 2 finds this same line.
                if (const V2 to = req.goal - n.pos;
                    n.op != 1 && !(dot(fwd, to) > 0.0f && std::fabs(cross(fwd, to)) < 0.01f * kDegToRad * dg)) return;
                s.pos = req.goal;
                s.heading = n.heading;
                s.cost = 0.98f;
                travel(dg, op, n.speed, s.dt, s.speed);
                break;
            case 5: case 6: case 19: case 20: {
                s.speed = wait_speed_op(op) ? wait_speed : tp.speed;
                if (s.speed == n.speed) return;
                const float a = s.speed <= n.speed ? decel : accel;
                s.pos = n.pos + fwd * (std::fabs(n.speed * n.speed - s.speed * s.speed) / (a * 2.0f));
                s.heading = n.heading;
                s.dt = std::fabs(s.speed - n.speed) / a;
                break;
            }
            case 8: case 9: case 23: case 24: {
                const float turn = escape[op == 8 || op == 23 ? 0 : 1];
                if (turn == 0.0f || !(req.turn_rate > 0.0f)) return;
                s.pos = n.pos;
                s.heading = n.heading + turn;
                s.dt = std::fabs(turn) / req.turn_rate;
                break;
            }
            case 11: case 12: {
                V2 t;
                float angle = 0.0f;
                goal_tangent(n.pos, op - 11, t, angle);
                const V2 to = t - n.pos;
                const float hd = heading_deg(to), err = std::fabs(wrap_deg(hd - n.heading));
                if (err < 0.01f || err > step_deg) return;
                const float l = length(to), dist = std::min(l, D);
                s.pos = n.pos + to * (dist / l);
                s.heading = hd;
                s.cost = k.special_aligned_operator_bonus;
                travel(dist, op, n.speed, s.dt, s.speed);
                break;
            }
            case 15: case 16: {
                if (n.op != op - 4) return;
                float angle = 0.0f;
                goal_tangent(n.pos, op - 15, s.pos, angle);
                s.heading = n.heading;
                s.cost = k.special_aligned_operator_bonus;
                travel(distance(n.pos, s.pos), op, n.speed, s.dt, s.speed);
                break;
            }
            case 17: {
                if (n.op != 15 && n.op != 16) return;
                V2 t;
                float angle = 0.0f;
                const int side = n.op - 15;
                goal_tangent(n.pos, side, t, angle);
                s.pos = req.goal;
                s.heading = goal_facing;
                s.cost = k.wait_operator_speed_coefficient;
                circle(angle, side, s);
                break;
            }
            case 21: case 22: {
                if (n.op != kStartOp && (n.parent < 0 || sc.nodes[static_cast<size_t>(n.parent)].op != kStartOp)) return;
                float angle = 0.0f;
                const int side = op - 21;
                if (!start_arc(n.pos, fwd, side, s.pos, angle)) return;
                s.heading = heading_deg(req.goal - s.pos);
                s.cost = k.wait_operator_speed_coefficient;
                circle(angle, side, s);
                break;
            }
            default: {  // 25-32: eight compass moves by min(distance, D)
                const float d = std::min(dg, D);
                const V2 move = V2{kCompass[op - 25][0], kCompass[op - 25][1]} * d;
                s.pos = n.pos + move;
                if (!occ.inside_box(s.pos)) return;
                s.heading = n.heading;
                s.dt = length(move) / tp.speed;
                s.speed = n.speed;
                break;
            }
        }
        push(n, ni, s, op);
    }

    // 0x59d4a0: ops 8 / 9 (23 / 24) turn in place to the first heading, in 10 degree steps to each side, on which the way
    // the ship needs to get up to speed and turn is clear. No turn when the way ahead is.
    void find_escapes(float v0) {
        const float reach = std::fabs(tp.speed * tp.speed - v0 * v0) / (accel * 2.0f) + R;
        for (int side = 0; side < 2; ++side) {
            for (float a = 0.0f; a < 180.0f; a += 10.0f) {
                const float turn = side == 0 ? a : -a;
                const float t0 = static_cast<float>(req.now) + (req.turn_rate > 0.0f ? a / req.turn_rate : 0.0f);
                const V2 e = req.start + dir_from_deg(req.start_heading + turn) * reach;
                uint32_t bits = occ.query_tracks_only(req.start, e, t0, t0 + reach / tp.speed, req.radius, req.layer, req.self,
                                                      req.now, tp.mask, tp.mask);
                if ((tp.mask & 0x3Eu) != 0)
                    bits |= occ.query_statics_only(req.start, e, req.radius + k.space_static_obstacle_avoidance_bonus_distance,
                                                   req.self, tp.mask, tp.mask);
                if ((bits & tp.mask) != 0) continue;
                if (a == 0.0f) return;
                escape[side] = turn;
                break;
            }
        }
    }

    bool run(std::vector<SpaceScratch::Node>& chain) {
        const float speed = tp.speed;
        {
            const float obs_m = k.current_path_cost_coefficient_space > 0.0f
                                    ? k.min_obstacle_cost_space / k.current_path_cost_coefficient_space
                                    : 1.0f;
            const float off_m = k.off_map_cost_penalty;
            float mmin = std::min(1.0f, obs_m);
            mmin = std::min(mmin, off_m);
            mmin = std::min(mmin, obs_m * off_m);
            min_obs_factor = mmin > 0.0f ? mmin * 0.9999f : 0.0f;
        }
        buckets = std::max<int32_t>(1, static_cast<int32_t>(std::floor(static_cast<float>(k.max_rotations_space) / tp.rot_div)));
        step_deg = 360.0f / static_cast<float>(buckets);
        // cos(step_deg + 2 degrees): see op 1 (no skip when that reaches 180)
        cos_far = step_deg + 2.0f < 180.0f ? dmath::cos((step_deg + 2.0f) * kDegToRad) : -2.0f;
        const float dist0 = distance(req.start, req.goal);
        D = std::max(speed, k.xy_expansion_distance_space * tp.step_scale);
        if (dist0 < 2.0f * D) D = std::max(50.0f, dist0 * 0.5f);
        threat = req.threat_mode();
        if (threat) {
            D = k.threat_expansion_distance;  // §4.2
            tcost = ThreatCost::make(req.threat, req.threat_threshold);
        }
        const float v0 = req.start_speed < 0.0f || threat ? speed : req.start_speed;  // [port] a compass move has no speed change
        accel = req.accel > 0.0f ? req.accel : speed;  // §2.1: default = speed
        decel = req.decel > 0.0f ? req.decel : speed;
        const float frames_per_turn = req.turn_rate > 0.0f ? 360.0f / req.turn_rate : 1.0e6f;
        R = speed * frames_per_turn / kTwoPi;
        rs = R * k.wait_operator_speed_coefficient;
        wait_speed = speed * k.wait_operator_speed_coefficient;
        const float far_from_start = req.radius * k.occupation_radius_coefficient_space + R;
        const float far_out = far_from_start + (speed - v0) * (speed - v0) / (accel * 2.0f) + 100.0f;
        far_from_start_sq = far_from_start * far_from_start;
        far_out_sq = far_out * far_out;
        endpoints_inside = occ.inside_box(req.start) && occ.inside_box(req.goal);
        gcx = cell(req.goal.x, req.start.x);
        gcy = cell(req.goal.y, req.start.y);
        // [port]: threat mode replaces the facing operators (its set is 25-32 only), so the facing goal test is off too.
        facing = tp.facing && req.goal_facing != kNoFacing && !threat;
        if (facing) {
            goal_facing = wrap_deg(req.goal_facing);
            goal_bucket = bucket(goal_facing);
            const V2 gl = perp_left(dir_from_deg(goal_facing));
            circ_c[0] = req.goal + gl * rs;
            circ_c[1] = req.goal - gl * rs;
        }

        chain.clear();
        SpaceScratch::Node s;
        s.pos = req.start;
        s.heading = wrap_deg(req.start_heading);
        s.speed = v0;
        s.op = kStartOp;
        s.key = vkey(0, 0, bucket(s.heading));
        const auto at_goal = [&](const SpaceScratch::Node& n) {
            return cell(n.pos.x, req.start.x) == gcx && cell(n.pos.y, req.start.y) == gcy &&
                   (!facing || bucket(n.heading) == goal_bucket ||
                    std::fabs(wrap_deg(n.heading - goal_facing)) < k.match_facing_delta_space);
        };
        if (at_goal(s)) {
            chain.push_back(s);
            return true;
        }

        if (sc.dirs.empty()) sc.dirs.resize(4096);
        sc.nodes.clear();
        sc.heap.clear();
        sc.heap.set_capacity(std::max<uint32_t>(tp.budget, 16u));
        sc.visited.clear(tp.budget);
        sc.nodes.push_back(s);
        sc.visited.emplace(s.key, SpaceScratch::Visit{0.0f, false});
        sc.heap.push(0.0f, 0);
        if (!threat) find_escapes(v0);

        bool first = true;
        int32_t found = -1;
        while (pushes < tp.budget && !sc.heap.empty()) {
            const int32_t ni = sc.heap.pop().value;
            const SpaceScratch::Node n = sc.nodes[static_cast<size_t>(ni)];
            const float dg = distance(n.pos, req.goal);
            // [port] threat mode has no op 4, so retail's try 1 always fails there and its try 2 is this one.
            if (at_goal(n) && (facing || threat || !tp.strict_goal || n.op == 4)) {
                found = ni;
                break;
            }
            if (SpaceScratch::Visit* vit = sc.visited.find(n.key)) vit->closed = true;
            const V2 fwd = dir(n.heading);
            if (threat) {  // §4.2: ops 25-32 only
                for (uint8_t op = 25; op <= 32; ++op) expand(n, ni, fwd, dg, op);
                continue;
            }
            const uint8_t lo = facing ? 10 : 0, hi = facing ? (first ? 24 : 22) : (first ? 9 : 7);
            for (uint8_t op = lo; op <= hi; ++op)
                if (allowed(n, op)) expand(n, ni, fwd, dg, op);
            first = false;
        }
        if (found < 0) return false;
        for (int32_t i = found; i >= 0; i = sc.nodes[static_cast<size_t>(i)].parent) chain.push_back(sc.nodes[static_cast<size_t>(i)]);
        std::reverse(chain.begin(), chain.end());
        return true;
    }
};

void straight_path(const SpaceRequest& req, float speed, std::vector<SpaceWaypoint>& out) {
    out.clear();
    const V2 d = req.goal - req.start;
    const float h = length_sq(d) > 0.0f ? heading_deg(d) : req.start_heading;
    SpaceWaypoint a;
    a.pos = req.start;
    a.heading = wrap_deg(req.start_heading);
    a.speed = speed;
    out.push_back(a);
    const float turn = std::fabs(wrap_deg(h - req.start_heading));
    float t = req.turn_rate > 0.0f ? turn / req.turn_rate : 0.0f;
    if (turn > 0.0f) {
        SpaceWaypoint b = a;
        b.heading = h;
        b.time = t;
        out.push_back(b);
    }
    SpaceWaypoint c;
    c.pos = req.goal;
    c.heading = h;
    c.speed = speed;
    t += speed > 0.0f ? length(d) / speed : 0.0f;
    c.time = t;
    out.push_back(c);
}

// 0x597dc0: the waypoints of a found path. Ops 17, 21 and 22 are cut into turn steps along their circle.
void chain_to_waypoints(const std::vector<SpaceScratch::Node>& chain, const SpaceRequest& req, float speed, float step_deg,
                        float wait_coefficient, std::vector<SpaceWaypoint>& out) {
    if (chain.size() == 1) return straight_path(req, speed, out);  // the start is in the goal cell
    out.clear();
    for (size_t ci = 0; ci < chain.size(); ++ci) {
        const SpaceScratch::Node& n = chain[ci];
        if (circle_op(n.op) && ci > 0 && req.turn_rate > 0.0f) {
            SpaceWaypoint w{chain[ci - 1].pos, chain[ci - 1].heading, speed * wait_coefficient, chain[ci - 1].time};
            const float turn = n.arc < 0.0f ? -step_deg : step_deg;
            const float r = w.speed / (req.turn_rate * kDegToRad) * (n.arc < 0.0f ? -1.0f : 1.0f);
            for (float left = std::fabs(n.arc); left > step_deg * 2.0f; left -= step_deg) {
                const V2 side = perp_left(dir_from_deg(w.heading));
                w.heading = wrap_deg(w.heading + turn);
                w.pos = w.pos + (side - perp_left(dir_from_deg(w.heading))) * r;
                w.time += step_deg / req.turn_rate;
                out.push_back(w);
            }
        }
        SpaceWaypoint w{n.pos, n.heading, n.speed, n.time};
        // §4.2 [port]: a compass step keeps the node heading; the waypoint takes its travel direction.
        if (compass_op(n.op) && ci > 0 && !(n.pos == chain[ci - 1].pos)) w.heading = heading_deg(n.pos - chain[ci - 1].pos);
        if (turn_in_place_op(n.op) && !out.empty()) out.back().speed = 0.0f;
        out.push_back(w);
    }
    const float accel = req.accel > 0.0f ? req.accel : speed, decel = req.decel > 0.0f ? req.decel : speed;
    if (req.threat_mode() && !(out.back().pos == req.goal)) {  // [port] a compass path ends in the goal cell, not at the goal
        const V2 d = req.goal - out.back().pos;
        out.push_back({req.goal, heading_deg(d), speed, out.back().time + length(d) / speed});
    }
    // The last leg brakes to the end speed, as far as it is long enough.
    const float end = req.land || req.threat_mode() ? speed : req.end_speed;
    if (out.size() > 1 && out.back().speed != end && out.back().speed > 0.0f) {
        SpaceWaypoint& w = out.back();
        const float v = w.speed;
        const float left = v * v - decel * 2.0f * distance(w.pos, out[out.size() - 2].pos);
        w.speed = left > 0.0f ? std::min(v, std::sqrt(left)) : std::min(v, end);
        w.time += std::max(0.0f, (v - w.speed) / decel - (v * v - w.speed * w.speed) / (decel * 2.0f) / v);
    }
    // 0x59e080: a leg that changes speed and hardly turns is split where the change ends (or starts, when it slows), so
    // the playback keeps the rate instead of stretching the change over the whole leg.
    const float cos_step = dmath::cos(step_deg * kDegToRad);
    for (size_t i = 0; i + 1 < out.size(); ++i) {
        const SpaceWaypoint a = out[i], b = out[i + 1];
        if (std::fabs(a.speed - b.speed) < 0.0001f || dot(dir_from_deg(a.heading), dir_from_deg(b.heading)) < cos_step) continue;
        const bool slows = b.speed < a.speed;
        const float change = std::fabs(b.speed * b.speed - a.speed * a.speed) / ((slows ? decel : accel) * 2.0f);
        const float l = distance(a.pos, b.pos);
        if (!(change + accel < l)) continue;
        const V2 d = (b.pos - a.pos) * (1.0f / l);
        SpaceWaypoint w;
        w.pos = slows ? b.pos - d * change : a.pos + d * change;
        w.heading = a.heading;
        w.speed = std::max(a.speed, b.speed);
        // [port] kept inside the leg: one that speeds up onto a goal the ship stops at would end before its split
        w.time = std::clamp(slows ? a.time + (l - change) / a.speed : b.time - (l - change) / b.speed, a.time, b.time);
        out.insert(out.begin() + static_cast<std::ptrdiff_t>(i) + 1, w);
        ++i;
    }
}

// Rescue route when every lattice try failed (PORT ADDITION [L]; the retail outcome after the
// last try is not traced): 8-connected A* over a 100-unit grid of the playable box whose cells are
// blocked when their centre is within radius + half a cell diagonal of a static entry (start and
// goal cells always open), string-pulled with static segment tests, flown as straight legs with
// turn-in-place corners (zero-length Hermite segments), so the ship never crosses a static entry
// the grid saw. False when the box is missing / too large or no route exists.
bool static_route(const SpaceOccupancy& occ, const SpaceRequest& req, float speed, SpaceScratch::StaticRouteScratch& sr,
                  std::vector<SpaceWaypoint>& out) {
    if (!occ.has_box()) return false;
    const float c = 100.0f;
    const V2 mn = occ.box_min();
    const int32_t W = static_cast<int32_t>(std::ceil((occ.box_max().x - mn.x) / c)) + 1;
    const int32_t H = static_cast<int32_t>(std::ceil((occ.box_max().y - mn.y) / c)) + 1;
    if (W <= 1 || H <= 1 || static_cast<int64_t>(W) * H > 250000) return false;
    auto cell_of = [&](V2 p) {
        const int32_t x = std::clamp(static_cast<int32_t>(std::floor((p.x - mn.x) / c + 0.5f)), 0, W - 1);
        const int32_t y = std::clamp(static_cast<int32_t>(std::floor((p.y - mn.y) / c + 0.5f)), 0, H - 1);
        return y * W + x;
    };
    auto centre = [&](int32_t i) { return V2{mn.x + static_cast<float>(i % W) * c, mn.y + static_cast<float>(i / W) * c}; };
    const int32_t si = cell_of(req.start), gi = cell_of(req.goal);
    const float inflate = req.radius + c * 0.7072f;
    const size_t total = static_cast<size_t>(W) * static_cast<size_t>(H);
    sr.blocked.assign(total, 0);
    occ.rasterize_static(mn, c, W, H, inflate, req.mask, si, gi, sr.blocked);
    if (sr.g.size() < total) {
        sr.g.resize(total);
        sr.parent.resize(total);
        sr.seen_gen.assign(total, 0);
        sr.closed_gen.assign(total, 0);
        sr.gen = 1;
    } else if (++sr.gen == 0) {
        std::fill(sr.seen_gen.begin(), sr.seen_gen.end(), 0u);
        std::fill(sr.closed_gen.begin(), sr.closed_gen.end(), 0u);
        sr.gen = 1;
    }
    const uint32_t gen = sr.gen;
    sr.heap.clear();
    const V2 gp = centre(gi);
    sr.g[static_cast<size_t>(si)] = 0.0f;
    sr.parent[static_cast<size_t>(si)] = -1;
    sr.seen_gen[static_cast<size_t>(si)] = gen;
    sr.heap.push(distance(centre(si), gp), si);
    bool found = false;
    while (!sr.heap.empty()) {
        const int32_t ci = sr.heap.pop().value;
        if (sr.closed_gen[static_cast<size_t>(ci)] == gen) continue;
        sr.closed_gen[static_cast<size_t>(ci)] = gen;
        if (ci == gi) {
            found = true;
            break;
        }
        const int32_t cx = ci % W, cy = ci / W;
        const float cg = sr.g[static_cast<size_t>(ci)];
        for (int32_t dy = -1; dy <= 1; ++dy) {
            for (int32_t dx = -1; dx <= 1; ++dx) {
                if (!dx && !dy) continue;
                const int32_t nx = cx + dx, ny = cy + dy;
                if (nx < 0 || ny < 0 || nx >= W || ny >= H) continue;
                const int32_t ni = ny * W + nx;
                const auto nidx = static_cast<size_t>(ni);
                if (sr.blocked[nidx] || sr.closed_gen[nidx] == gen) continue;
                if (dx && dy && (sr.blocked[static_cast<size_t>(cy * W + nx)] || sr.blocked[static_cast<size_t>(ny * W + cx)])) continue;
                const float ng = cg + ((dx && dy) ? 1.41421356f : 1.0f) * c;
                if (sr.seen_gen[nidx] == gen && !(ng < sr.g[nidx])) continue;
                sr.seen_gen[nidx] = gen;
                sr.g[nidx] = ng;
                sr.parent[nidx] = ci;
                sr.heap.push(ng + distance(centre(ni), gp), ni);
            }
        }
    }
    if (!found) return false;
    sr.pts.clear();
    for (int32_t i = gi; i >= 0; i = sr.parent[static_cast<size_t>(i)]) {
        sr.pts.push_back(centre(i));
        if (i == si) break;
    }
    std::reverse(sr.pts.begin(), sr.pts.end());
    sr.pts.front() = req.start;
    sr.pts.back() = req.goal;
    // String pull with the static segment test.
    sr.pulled.clear();
    sr.pulled.push_back(sr.pts.front());
    size_t i = 0;
    while (i + 1 < sr.pts.size()) {
        size_t j = i + 1;
        for (size_t k = sr.pts.size() - 1; k > i + 1; --k) {
            if ((occ.query_static(sr.pts[i], sr.pts[k], req.radius) & req.mask) == 0) {
                j = k;
                break;
            }
        }
        sr.pulled.push_back(sr.pts[j]);
        i = j;
    }
    out.clear();
    float t = 0.0f, heading = wrap_deg(req.start_heading);
    SpaceWaypoint w;
    w.pos = sr.pulled.front();
    w.heading = heading;
    w.speed = speed;
    out.push_back(w);
    for (size_t k = 1; k < sr.pulled.size(); ++k) {
        const V2 d = sr.pulled[k] - sr.pulled[k - 1];
        if (!(length_sq(d) > 0.0f)) continue;
        const float h = heading_deg(d);
        const float turn = std::fabs(wrap_deg(h - heading));
        if (turn > 0.0f) {
            t += req.turn_rate > 0.0f ? turn / req.turn_rate : 0.0f;
            w.pos = sr.pulled[k - 1];
            w.heading = h;
            w.time = t;
            out.push_back(w);
        }
        t += length(d) / speed;
        w.pos = sr.pulled[k];
        w.heading = h;
        w.time = t;
        out.push_back(w);
        heading = h;
    }
    return true;
}

// 0x417520's retry chain: the parameters of the try after `chain`'s.
TryParams next_try(const MovementConstants& k, const SpaceRequest& req, const SpaceTries& chain) {
    const uint32_t t = chain.done + 1;
    TryParams tp;
    for (uint32_t i = 3; i <= t; ++i) {
        tp.rot_div += k.space_failure_rotation_increment;
        tp.step_scale += k.space_failure_forward_increment;
        if (i >= 4) tp.heuristic_div *= k.current_path_cost_coefficient_space;
    }
    tp.budget = space_try_budget(k, chain);
    if (t >= 4) {
        const float further = k.space_failure_distance_cutoff_coefficient * distance(req.start, req.goal);
        tp.weight_dist = std::max(chain.weight_dist + further, chain.farthest);
    }
    tp.mask = t >= 5 ? kSpaceMoving | kSpaceStatic : req.mask;
    tp.soft_static = t >= 5 && req.mask == kSpaceDefaultMask;
    tp.speed = req.speed;
    for (uint32_t i = 6; i <= t; ++i) tp.speed *= 0.5f;
    tp.facing = t <= 2;
    tp.strict_goal = t == 1;
    tp.waits = t == 1 && !req.land;
    return tp;
}

}  // namespace

uint32_t space_try_budget(const MovementConstants& k, const SpaceTries& chain) {
    float budget = static_cast<float>(k.space_pathfind_max_expansions);
    for (uint32_t t = 3; t <= chain.done + 1; ++t) budget *= k.space_failure_max_expansions_coefficient;
    // a mod's large SpacePathingTries grows it past 2^32: undefined conversion
    return budget >= 4.0e9f ? 4000000000u : static_cast<uint32_t>(budget);
}

SpaceScratch& thread_space_scratch() {
    thread_local SpaceScratch sc;
    return sc;
}

bool plan_space_try(const SpaceOccupancy& occ, const MovementConstants& k, const SpaceRequest& req, SpaceScratch& sc,
                    SpaceTries& chain, SpacePath& out) {
    if (!(req.speed > 0.0f)) return true;
    if (chain.done > 0 && chain.done >= k.space_pathing_tries) {
        ALAMO_PROFILE_SCOPE("space.static_route");
        if (!static_route(occ, req, req.speed, sc.sroute, out.wps)) straight_path(req, req.speed, out.wps);
        out.ok = out.fallback = true;
        return true;
    }
    if (distance(req.start, req.goal) < 40.0f) {
        straight_path(req, req.speed, out.wps);
        out.ok = out.skipped = true;
        return true;
    }
    const TryParams tp = next_try(k, req, chain);
    Search search{occ, k, req, tp, sc};
    std::vector<SpaceScratch::Node> nodes;
    {
        ALAMO_PROFILE_SCOPE("space.try");
        out.ok = search.run(nodes);
    }
    out.tries = ++chain.done;
    out.pushes += search.pushes;
    chain.weight_dist = tp.weight_dist;
    chain.farthest = std::max(chain.farthest, search.farthest);
    if (out.ok) {
        chain_to_waypoints(nodes, req, tp.speed, search.step_deg, k.wait_operator_speed_coefficient, out.wps);
        return true;
    }
    return false;
}

bool plan_space_path(const SpaceOccupancy& occ, const MovementConstants& k, const SpaceRequest& req, SpaceScratch& sc,
                     SpacePath& out) {
    out = SpacePath{};
    SpaceTries chain;
    while (!plan_space_try(occ, k, req, sc, chain, out)) {
    }
    return out.ok;
}

bool plan_space_steering_route(const SpaceOccupancy& occ, const MovementConstants& k, const SpaceRequest& req,
                               SpaceScratch& sc, SpacePath& out) {
    out = SpacePath{};
    if (!(req.speed > 0.0f)) return false;
    const float dist = distance(req.start, req.goal);
    const bool threat = req.threat_mode();
    if (dist < 40.0f || (!threat && (occ.query_static(req.start, req.goal, req.radius) & req.mask) == 0)) {
        out.wps.push_back(SpaceWaypoint{req.start, wrap_deg(req.start_heading), req.speed, 0.0f});
        const V2 d = req.goal - req.start;
        const float h = length_sq(d) > 0.0f ? heading_deg(d) : wrap_deg(req.start_heading);
        out.wps.push_back(SpaceWaypoint{req.goal, h, req.speed, dist / req.speed});
        out.ok = true;
        out.skipped = dist < 40.0f;
        out.tries = 1;
        return true;
    }
    if (!threat) {
        if (static_route(occ, req, req.speed, sc.sroute, out.wps)) {
            out.ok = true;
            out.tries = 1;
            return true;
        }
    } else if (occ.has_box()) {
        // Threat-weighted 8-connected 2D navgrid A* (reuses StaticRouteScratch).
        const float c = std::max(100.0f, k.threat_expansion_distance * 0.25f);
        const V2 mn = occ.box_min();
        const int32_t W = static_cast<int32_t>(std::ceil((occ.box_max().x - mn.x) / c)) + 1;
        const int32_t H = static_cast<int32_t>(std::ceil((occ.box_max().y - mn.y) / c)) + 1;
        if (W > 1 && H > 1 && static_cast<int64_t>(W) * H <= 250000) {
            auto cell_of = [&](V2 p) {
                const int32_t x = std::clamp(static_cast<int32_t>(std::floor((p.x - mn.x) / c + 0.5f)), 0, W - 1);
                const int32_t y = std::clamp(static_cast<int32_t>(std::floor((p.y - mn.y) / c + 0.5f)), 0, H - 1);
                return y * W + x;
            };
            auto centre = [&](int32_t i) {
                return V2{mn.x + static_cast<float>(i % W) * c, mn.y + static_cast<float>(i / W) * c};
            };
            const int32_t si = cell_of(req.start), gi = cell_of(req.goal);
            const size_t total = static_cast<size_t>(W) * static_cast<size_t>(H);
            SpaceScratch::StaticRouteScratch& sr = sc.sroute;
            sr.blocked.assign(total, 0);
            occ.rasterize_static(mn, c, W, H, req.radius + c * 0.7072f, req.mask, si, gi, sr.blocked);
            if (sr.g.size() < total) {
                sr.g.resize(total);
                sr.parent.resize(total);
                sr.seen_gen.assign(total, 0);
                sr.closed_gen.assign(total, 0);
                sr.gen = 1;
            } else if (++sr.gen == 0) {
                std::fill(sr.seen_gen.begin(), sr.seen_gen.end(), 0u);
                std::fill(sr.closed_gen.begin(), sr.closed_gen.end(), 0u);
                sr.gen = 1;
            }
            const uint32_t gen = sr.gen;
            sr.heap.clear();
            const ThreatCost tcost = ThreatCost::make(req.threat, req.threat_threshold);
            const V2 gp = centre(gi);
            sr.g[static_cast<size_t>(si)] = 0.0f;
            sr.parent[static_cast<size_t>(si)] = -1;
            sr.seen_gen[static_cast<size_t>(si)] = gen;
            sr.heap.push(distance(centre(si), gp), si);
            bool found = false;
            while (!sr.heap.empty()) {
                const int32_t ci = sr.heap.pop().value;
                if (sr.closed_gen[static_cast<size_t>(ci)] == gen) continue;
                sr.closed_gen[static_cast<size_t>(ci)] = gen;
                if (ci == gi) {
                    found = true;
                    break;
                }
                const int32_t cx = ci % W, cy = ci / W;
                const float cg = sr.g[static_cast<size_t>(ci)];
                for (int32_t dy = -1; dy <= 1; ++dy) {
                    for (int32_t dx = -1; dx <= 1; ++dx) {
                        if (!dx && !dy) continue;
                        const int32_t nx = cx + dx, ny = cy + dy;
                        if (nx < 0 || ny < 0 || nx >= W || ny >= H) continue;
                        const int32_t ni = ny * W + nx;
                        const auto nidx = static_cast<size_t>(ni);
                        if (sr.blocked[nidx] || sr.closed_gen[nidx] == gen) continue;
                        if (dx && dy && (sr.blocked[static_cast<size_t>(cy * W + nx)] || sr.blocked[static_cast<size_t>(ny * W + cx)]))
                            continue;
                        const V2 np = centre(ni);
                        const float step_c = ((dx && dy) ? 1.41421356f : 1.0f) * c * tcost.factor(np);
                        const float ng = cg + step_c;
                        if (sr.seen_gen[nidx] == gen && !(ng < sr.g[nidx])) continue;
                        sr.seen_gen[nidx] = gen;
                        sr.g[nidx] = ng;
                        sr.parent[nidx] = ci;
                        sr.heap.push(ng + distance(np, gp), ni);
                    }
                }
            }
            if (found) {
                sr.pts.clear();
                for (int32_t i = gi; i >= 0; i = sr.parent[static_cast<size_t>(i)]) {
                    sr.pts.push_back(centre(i));
                    if (i == si) break;
                }
                std::reverse(sr.pts.begin(), sr.pts.end());
                sr.pts.front() = req.start;
                sr.pts.back() = req.goal;
                out.wps.clear();
                out.wps.reserve(sr.pts.size());
                float t = 0.0f;
                for (size_t i = 0; i < sr.pts.size(); ++i) {
                    const V2 d = i + 1 < sr.pts.size() ? sr.pts[i + 1] - sr.pts[i]
                                                       : (i > 0 ? sr.pts[i] - sr.pts[i - 1] : V2{});
                    const float h = length_sq(d) > 0.0f ? heading_deg(d) : wrap_deg(req.start_heading);
                    if (i > 0) t += distance(sr.pts[i - 1], sr.pts[i]) / req.speed;
                    out.wps.push_back(SpaceWaypoint{sr.pts[i], h, req.speed, t});
                }
                out.ok = true;
                out.tries = 1;
                return true;
            }
        }
    }
    straight_path(req, req.speed, out.wps);
    out.ok = true;
    out.tries = 1;
    return true;
}

// Whether an entry keeps a ship of `layer` out of its ground: `self` and its `group` do not.
static bool blocks_spot(const SpaceOccupancy::Covered& c, uint32_t layer, ObjectId self, std::span<const ObjectId> group,
                        uint32_t mask) {
    if (c.id == self || (c.layer != 0 ? c.layer & layer : c.bits & mask) == 0) return false;
    return std::find(group.begin(), group.end(), c.id) == group.end();
}

// 0x5d1d30: the room a ship of a group is given.
static float group_room(const MovementConstants& k, const SpaceGroupShip& s) {
    const float turn_radius = s.turn_rate > 0.0f ? s.speed / s.turn_rate * kRadToDeg : 0.0f;
    return s.footprint * k.occupation_radius_coefficient_space + turn_radius * k.wait_operator_speed_coefficient;
}

// Whether a ship with `room` around it can stand at `p`: inside the box, off the spots given out and off what it avoids.
static bool spot_free(SpaceOccupancy& occ, const SpaceGroupShip& s, V2 p, float room, uint32_t now,
                      std::span<const ObjectId> group, std::span<const ReservedSpot> taken) {
    if (!occ.inside_box(p)) return false;
    for (const ReservedSpot& r : taken)
        if (distance(p, r.pos) < r.radius + room) return false;
    for (const SpaceOccupancy::Covered& c : occ.covered_near(now, p, room))
        if (c.within(p, room) && blocks_spot(c, s.layer, s.id, group, s.mask)) return false;
    return true;
}

std::vector<SpaceGroupMove> place_space_group(SpaceOccupancy& occ, const MovementConstants& k, V2 goal,
                                              std::span<const SpaceGroupShip> ships, uint32_t now,
                                              std::vector<ReservedSpot>& taken, bool validate) {
    std::vector<SpaceGroupMove> out(ships.size());
    if (ships.empty()) return out;
    V2 centre{};
    float height = 0.0f;
    for (const SpaceGroupShip& s : ships) {
        centre = centre + s.pos;
        height += s.z;
    }
    centre = centre * (1.0f / static_cast<float>(ships.size()));
    height /= static_cast<float>(ships.size());
    std::vector<uint32_t> order(ships.size());
    std::vector<ObjectId> group;
    for (uint32_t i = 0; i < order.size(); ++i) {
        order[i] = i;
        group.push_back(ships[i].id);
    }
    // 0x5d1980: the ship nearest the centre first
    const auto off_centre = [&](uint32_t i) {
        const float up = ships[i].z - height;
        return length_sq(ships[i].pos - centre) + up * up;
    };
    std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return off_centre(a) < off_centre(b); });
    V2 base = goal;
    for (size_t n = 0; n < order.size(); ++n) {
        const SpaceGroupShip& s = ships[order[n]];
        V2 dir = normalize_retail(s.pos - centre);
        if (length_sq(dir) == 0.0f) dir = normalize_retail(s.pos - goal);
        const float room = group_room(k, s);
        const auto near = [&](V2 p) {
            return find_space_destination(occ, k, p, s.pos, s.radius, s.layer, s.id, now, taken, 0.0f, group, s.mask);
        };
        V2& spot = out[order[n]].destination;
        if (n == 0) {  // 0x59caa0 around the goal; what moves it aside moves the whole group
            const V2 want = ships.size() > 1 ? goal + dir * room : goal;
            spot = validate ? near(want) : want;
            base = goal + (spot - want);
        } else {  // 0x5d0d90: outward from the group's goal along the ship's own side of the group
            const auto free = [&](V2 p) {
                if (validate) return spot_free(occ, s, p, room, now, group, taken);
                return std::none_of(taken.begin(), taken.end(),
                                    [&](const ReservedSpot& r) { return distance(p, r.pos) < r.radius + room; });
            };
            const V2 step = dir * std::max(50.0f, room * 0.25f);
            constexpr int kSteps = 30;
            spot = base;
            int i = 0;
            for (; i < kSteps && !free(spot); ++i) spot = spot + step;
            if (i == kSteps) spot = near(base);
        }
        taken.push_back({spot, room});
    }
    // 0x5d4730: the ships start one after another, the foremost first (0x5d0740)
    const V2 way = base - centre;
    std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
        return dot(ships[a].pos - centre, way) > dot(ships[b].pos - centre, way);
    });
    for (uint32_t n = 0; n < order.size(); ++n) out[order[n]].delay = n * k.space_pathfind_frame_delay_delta;
    return out;
}

namespace {

// One arc of an attacking group (0x5d31e0) around the target. Its radius is negative on the far side. An angle is counted
// from the side the group comes from, clockwise as the group looks at the target.
struct AttackArc {
    SpaceOccupancy& occ;
    const MovementConstants& k;
    V2 target, centre;
    uint32_t now;
    std::span<const ObjectId> group;
    std::vector<ReservedSpot>& taken;
    float radius = 0.0f;

    static constexpr float kGap = 1.02f;  // between two neighbours

    float room(const SpaceAttackShip& s) const { return group_room(k, s.ship); }
    V2 at(float angle) const {
        const V2 out = normalize_retail(centre - target) * radius;
        const float c = dmath::cos(angle), s = dmath::sin(angle);
        return target + V2{out.x * c - out.y * s, out.x * s + out.y * c};
    }
    bool free(const SpaceAttackShip& s, float angle, float room) const {
        return spot_free(occ, s.ship, at(angle), room, now, group, taken);
    }
    // The angle between two ships that stand `room` apart.
    float spacing(float room) const {
        const float half = room * kGap * 0.5f;
        return dmath::acos(std::sqrt(std::max(0.0f, radius * radius - half * half)) / std::fabs(radius)) * 2.0f;
    }
    // How far to the left of its course `s` turns before it flies to the target (0x5cf4a0).
    float drift(const SpaceAttackShip& s) const {
        const float off = wrap_deg(s.yaw_deg - heading_deg(target - centre));
        const float turn = s.ship.turn_rate > 0.0f ? s.ship.speed / s.ship.turn_rate * kRadToDeg : 0.0f;
        return std::copysign((1.0f - dmath::cos(std::min(std::fabs(off), 180.0f - std::fabs(off)) * kDegToRad)) * turn, off);
    }

    // 0x5d11e0: the free angle nearest to the middle, in steps of 4 degrees to both sides.
    float nearest_free(const SpaceAttackShip& s, float room) const {
        constexpr float kStep = 4.0f * kDegToRad;
        float a = 0.0f;
        while (std::fabs(a) < kPi * 0.5f && !free(s, a, room)) a = a > 0.0f ? -a : kStep - a;
        return a;
    }
    // 0x5d07e0: the middle of the first free stretch of `width`, from one end of the arc on, else of the widest one.
    float free_stretch(const SpaceAttackShip& s, float room, float share, float width) const {
        const float step = std::copysign(4.0f * kDegToRad, share);
        float from = 0.0f, to = 0.0f, begin = 0.0f;
        bool open = false;
        for (float a = std::copysign(width * 0.5f, -share); std::fabs(a) <= kPi * 0.5f; a += step) {
            if (free(s, a, room)) {
                if (!open) begin = a;
                open = true;
                if (std::fabs(a - begin) >= width) return (a + begin) * 0.5f;
            } else if (open) {
                open = false;
                if (const float end = a - share; std::fabs(end - begin) > std::fabs(to - from)) {
                    from = begin;
                    to = end;
                }
            }
        }
        return (from + to) * 0.5f;
    }
    // 0x5cfce0, 0x5cf810: the angle of the group's middle.
    float middle(std::span<const SpaceAttackShip* const> ships) const {
        float width = 0.0f, side = 0.0f;
        for (const SpaceAttackShip* s : ships) {
            width += room(*s) * 2.0f * kGap;
            side += drift(*s);
        }
        const float n = static_cast<float>(ships.size());
        const float share = width / n / std::fabs(radius), half = width / n * 0.5f, dist = distance(centre, target);
        if (ships.size() == 1 || dist > radius * 3.0f) return nearest_free(*ships[0], half);
        width /= std::fabs(radius);
        const float want = -side / n / dist;
        const float left = free_stretch(*ships[0], half, share, width), right = free_stretch(*ships[0], half, -share, width);
        return std::fabs(want - left) < std::fabs(want - right) ? left : right;
    }

    // Places all of `ships`, the middle one first, then to the left and to the right of it. False: they do not fit, or
    // the arc is out of reach. `next` is the radius of the next arc.
    bool place(std::vector<const SpaceAttackShip*> ships, float want, float& next, std::span<std::optional<V2>> out,
               const SpaceAttackShip* base) {
        float reach = ships[0]->stand_off, nearest = 0.0f, widest = 0.0f;
        for (const SpaceAttackShip* s : ships) {
            reach = std::min(reach, s->stand_off);
            nearest = std::max(nearest, s->nearest);
            widest = std::max(widest, room(*s));
        }
        const auto inward = [&](float r) { return std::fabs(r - widest) < widest ? -widest : r - widest; };
        radius = std::min(inward(want), reach);
        if (radius < -reach) return false;
        if (std::fabs(radius) < nearest) radius = std::copysign(nearest, radius);
        if (radius == 0.0f) return false;
        next = inward(radius);
        const V2 left = perp_left(normalize_retail(target - centre));
        std::stable_sort(ships.begin(), ships.end(), [&](const SpaceAttackShip* a, const SpaceAttackShip* b) {
            return dot(a->ship.pos - centre, left) + drift(*a) > dot(b->ship.pos - centre, left) + drift(*b);
        });
        const float base_angle = middle(ships);
        const size_t mid = ships.size() / 2;
        float before = 0.0f, after = 0.0f;
        for (size_t i = 0; i < ships.size(); ++i)
            if (i != mid) (i < mid ? before : after) += room(*ships[i]) * 2.0f * kGap;
        const float limit = dmath::atan2(before + after + room(*ships[mid]), std::fabs(radius));
        const float side = radius > 0.0f ? 1.0f : -1.0f;
        constexpr float kStep = 5.0f * kDegToRad;
        const size_t given = taken.size();
        const auto give = [&](const SpaceAttackShip* s, float angle) {
            taken.push_back({at(angle), room(*s)});
            out[static_cast<size_t>(s - base)] = at(angle);
        };
        const auto fail = [&] {
            taken.resize(given);
            for (const SpaceAttackShip* s : ships) out[static_cast<size_t>(s - base)].reset();
            return false;
        };
        float angle = base_angle + side * spacing((before - after) * 0.5f) * 0.5f;
        while (std::fabs(angle - base_angle) < limit && !free(*ships[mid], angle, room(*ships[mid])))
            angle = angle > 0.0f ? -angle : kStep - angle;
        if (!(std::fabs(angle - base_angle) < limit)) return fail();
        give(ships[mid], angle);
        const auto along = [&](int step) {
            const float turn = static_cast<float>(step) * side;
            float a = angle;
            for (size_t i = mid + static_cast<size_t>(step), prev = mid; i < ships.size(); prev = i, i += static_cast<size_t>(step)) {
                a += turn * spacing(room(*ships[prev]) + room(*ships[i]));
                while (std::fabs(a - base_angle) < limit && !free(*ships[i], a, room(*ships[i]))) a += turn * kStep;
                if (!(std::fabs(a - base_angle) < limit)) return false;
                give(ships[i], a);
            }
            return true;
        };
        return (along(-1) && along(1)) || fail();
    }
};

}  // namespace

std::vector<std::optional<V2>> place_space_attack(SpaceOccupancy& occ, const MovementConstants& k, V2 target,
                                                  std::span<const SpaceGroupShip> holding,
                                                  std::span<const SpaceAttackShip> ships, uint32_t now,
                                                  std::vector<ReservedSpot>& taken) {
    std::vector<std::optional<V2>> out(ships.size());
    if (ships.empty()) return out;
    std::vector<ObjectId> group;
    std::vector<const SpaceAttackShip*> left;
    V2 centre{};
    for (const SpaceAttackShip& s : ships) {
        group.push_back(s.ship.id);
        left.push_back(&s);
        centre = centre + s.ship.pos;
    }
    for (const SpaceGroupShip& s : holding) {
        taken.push_back({s.pos, group_room(k, s)});
        centre = centre + s.pos;
    }
    centre = centre * (1.0f / static_cast<float>(ships.size() + holding.size()));
    AttackArc arc{occ, k, target, centre, now, group, taken};
    // 0x5d0740: the farthest from the target first
    std::stable_sort(left.begin(), left.end(), [&](const SpaceAttackShip* a, const SpaceAttackShip* b) {
        return dot(a->ship.pos - b->ship.pos, centre - target) > 0.0f;
    });
    float ring = 100000.0f, widest = 0.0f;
    while (!left.empty()) {
        // 0x5d1a50: how many fit on half the circle
        size_t fit = 0;
        float width = 0.0f, reach = std::fabs(ring);
        for (size_t i = 0; i < left.size(); ++i) {
            width += arc.room(*left[i]);
            reach = std::min(reach, left[i]->stand_off);
            if (width <= reach * kPi) fit = i + 1;
        }
        float next = ring;
        size_t placed = 0;
        for (size_t end = fit + 1, n = fit; n > placed && n < end; n = (placed + end) / 2) {
            if (arc.place({left.begin(), left.begin() + static_cast<std::ptrdiff_t>(n)}, ring, next, out, ships.data())) {
                placed = n;
                if (n == fit) break;
                // the largest number is searched by halves, so the ships of this trial give their spots back
                for (size_t i = 0; i < n; ++i) out[static_cast<size_t>(left[i] - ships.data())].reset();
                taken.resize(taken.size() - n);
            } else {
                end = n;
            }
        }
        if (placed > 0) {
            if (placed != fit)
                arc.place({left.begin(), left.begin() + static_cast<std::ptrdiff_t>(placed)}, ring, next, out, ships.data());
            left.erase(left.begin(), left.begin() + static_cast<std::ptrdiff_t>(placed));
        } else {
            next -= 200.0f;
        }
        ring = next;
        widest = std::max(widest, ring);
        if (ring < -widest) break;
    }
    return out;
}

V2 find_space_destination(SpaceOccupancy& occ, const MovementConstants& k, V2 goal, V2 approach_from, float radius,
                          uint32_t layer, ObjectId self, uint32_t now, std::span<const ReservedSpot> reserved,
                          float start_radius, std::span<const ObjectId> group, uint32_t mask) {
    const float clear = std::max(radius * k.occupation_radius_coefficient_space, 1.0f);
    float r = (start_radius >= 0.0f ? start_radius : radius) * 1.34f;
    if (start_radius < 0.0f && r < clear) r = clear;
    constexpr int kRings = 40;
    const float reach = std::max(std::fabs(r), std::fabs(r + static_cast<float>(kRings) * k.destination_search_radius_increment_space));
    // More than the rounding of any position or distance below.
    const float slack = 1.0f + 1e-5f * (std::fabs(goal.x) + std::fabs(goal.y) + reach);
    // Every candidate is tested against the same span of time, so the entries are fixed ground here, as the reserved spots
    // are. A ring's candidates are at most its radius from the goal, so only the entries that come that near matter:
    // `blockers` holds those within `covered`, and the few searches that go further out collect again.
    std::vector<SpaceOccupancy::Covered> blockers;
    float covered = -1.0f;
    const auto cover = [&](float ring) {
        if (ring <= covered) return;
        covered = 4.0f * (ring + std::fabs(k.destination_search_radius_increment_space));
        blockers.clear();
        const float limit = covered + slack + clear;
        for (const ReservedSpot& spot : reserved) {
            const SpaceOccupancy::Covered c{spot.pos, spot.pos, spot.radius};
            if (c.within(goal, limit)) blockers.push_back(c);
        }
        for (const SpaceOccupancy::Covered& c : occ.covered_near(now, goal, limit))
            if (c.within(goal, limit) && blocks_spot(c, layer, self, group, mask)) blockers.push_back(c);
    };
    cover(std::fabs(r));
    // Neighbouring candidates mostly hit the same entry, so the last one hit is tried first.
    const auto blocked = [&](V2 p, float inset) {
        for (size_t i = 0; i < blockers.size(); ++i) {
            if (blockers[i].within(p, clear - inset)) {
                std::swap(blockers[0], blockers[i]);
                return true;
            }
        }
        return false;
    };
    const auto is_free = [&](V2 p) { return occ.inside_box(p) && !blocked(p, 0.0f); };
    if (is_free(goal)) return goal;
    const V2 ad = approach_from - goal;
    const float base = length_sq(ad) > 0.0f ? heading_deg(ad) : 0.0f;
    // Most candidates lie deep inside the hull at the goal. An estimate of the point (the angle advanced by one rotation per
    // step instead of the sines below) settles those: it is off by less than `slack`, so what it rejects the point itself
    // would be rejected for, and every other candidate gets the exact test.
    const V2 fwd = dir_from_deg(base);
    for (int ring = 0; ring < kRings; ++ring, r += k.destination_search_radius_increment_space) {
        const uint32_t count = static_cast<uint32_t>(std::floor(kTwoPi * r / clear)) + 1u;
        cover(std::fabs(r));
        const double step = dmath::kTwoPi / static_cast<double>(count);
        const double step_cos = dmath::cos(step), step_sin = dmath::sin(step);
        double c = 1.0, s = 0.0;  // of the candidate's angle from `base`
        for (uint32_t i = 0; i < count; ++i) {
            const float ec = static_cast<float>(c), es = static_cast<float>(s);
            const double turned = c * step_cos - s * step_sin;
            s = s * step_cos + c * step_sin;
            c = turned;
            const V2 estimate = goal + V2{fwd.x * ec - fwd.y * es, fwd.y * ec + fwd.x * es} * (r * (0.5f + 0.25f * (1.0f + ec)));
            if (blocked(estimate, slack)) continue;
            const float a = 360.0f * static_cast<float>(i) / static_cast<float>(count);
            const float rad = r * (0.5f + 0.25f * (1.0f + dmath::cos(a * kDegToRad)));
            const V2 p = goal + dir_from_deg(base + a) * rad;
            if (is_free(p)) return p;
        }
    }
    return goal;
}

SpacePose eval_space_path(std::span<const SpaceWaypoint> wps, float t) {
    SpacePose out;
    if (wps.empty()) {
        out.done = true;
        return out;
    }
    if (t >= wps.back().time || wps.size() == 1) {
        out.pos = wps.back().pos;
        out.heading = wps.back().heading;
        out.speed = 0.0f;
        out.done = t >= wps.back().time;
        return out;
    }
    if (t <= wps.front().time) {
        out.pos = wps.front().pos;
        out.heading = wps.front().heading;
        out.speed = wps.front().speed;
        return out;
    }
    // Bracketing pair: wps[k].time <= t < wps[k + 1].time.
    size_t lo = 0, hi = wps.size() - 1;
    while (hi - lo > 1) {
        const size_t mid = (lo + hi) / 2;
        if (wps[mid].time <= t) lo = mid;
        else hi = mid;
    }
    const SpaceWaypoint& a = wps[lo];
    const SpaceWaypoint& b = wps[hi];
    const float dur = b.time - a.time;
    const float s = dur > 0.0f ? (t - a.time) / dur : 1.0f;
    if (a.pos == b.pos) {
        out.pos = a.pos;
        out.heading = wrap_deg(a.heading + wrap_deg(b.heading - a.heading) * s);
        out.speed = 0.0f;
        return out;
    }
    const V2 m0 = dir_from_deg(a.heading) * (a.speed * dur);
    const V2 m1 = dir_from_deg(b.heading) * (b.speed * dur);
    const float s2 = s * s, s3 = s2 * s;
    const float h00 = 2.0f * s3 - 3.0f * s2 + 1.0f, h10 = s3 - 2.0f * s2 + s;
    const float h01 = -2.0f * s3 + 3.0f * s2, h11 = s3 - s2;
    out.pos = a.pos * h00 + m0 * h10 + b.pos * h01 + m1 * h11;
    const float d00 = 6.0f * s2 - 6.0f * s, d10 = 3.0f * s2 - 4.0f * s + 1.0f;
    const float d01 = -6.0f * s2 + 6.0f * s, d11 = 3.0f * s2 - 2.0f * s;
    const V2 dp = (a.pos * d00 + m0 * d10 + b.pos * d01 + m1 * d11) * (1.0f / dur);
    out.speed = length(dp);
    out.heading = length_sq(dp) > 0.0f ? heading_deg(dp) : a.heading;
    return out;
}

std::vector<V2> sample_space_path(std::span<const SpaceWaypoint> wps, float step) {
    std::vector<V2> out;
    if (wps.empty()) return out;
    out.push_back(wps.front().pos);
    const float st = step > 0.0f ? step : 1.0f;
    for (size_t i = 0; i + 1 < wps.size(); ++i) {
        const SpaceWaypoint& a = wps[i];
        const SpaceWaypoint& b = wps[i + 1];
        if (a.pos == b.pos) continue;  // a turn in place
        const float dur = b.time - a.time;
        uint32_t pieces = 1;
        if (dur > 0.0f) {
            const float by_len = std::ceil(length(b.pos - a.pos) / st);
            const float by_turn = std::ceil(std::fabs(wrap_deg(b.heading - a.heading)) / 10.0f);
            pieces = static_cast<uint32_t>(std::clamp(std::max(by_len, by_turn), 1.0f, 32.0f));
        }
        for (uint32_t j = 1; j < pieces; ++j) {
            const float t = a.time + dur * static_cast<float>(j) / static_cast<float>(pieces);
            const V2 p = eval_space_path(wps, t).pos;
            if (!(p == out.back())) out.push_back(p);
        }
        if (!(b.pos == out.back())) out.push_back(b.pos);
    }
    return out;
}

}  // namespace alamo::tactical::movement
