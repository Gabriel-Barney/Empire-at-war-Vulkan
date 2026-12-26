#include "alamo/tactical/movement/space_path.hpp"
#include "alamo/core/profile.hpp"

#include <algorithm>
#include <array>
#include <atomic>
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
    bool facing = false;  // OI tactical: final facing still required (try 1)
};

uint64_t vkey(int32_t cx, int32_t cy, int32_t b) {
    return (static_cast<uint64_t>(static_cast<uint32_t>(cx + (1 << 20)) & 0x1FFFFFu) << 40) |
           (static_cast<uint64_t>(static_cast<uint32_t>(cy + (1 << 20)) & 0x1FFFFFu) << 16) |
           static_cast<uint64_t>(static_cast<uint32_t>(b) & 0xFFFFu);
}

// §2.1: a closed state is re-expanded only by ops 1, 4, 5, 6, 7, 8, 10, 11, 14, 15 and 17-21 (OI tactical: the doc's
// list; the S7 port also listed 9).
bool reexpand_op(uint8_t op) {
    return op == 1 || op == 4 || op == 5 || op == 6 || op == 7 || op == 8 || op == 10 || op == 11 || op == 14 || op == 15 ||
           (op >= 17 && op <= 21);
}
bool rejects_on_hit(uint8_t op) { return op == 4 || op == 15 || op == 16; }  // "they also reject ops 4, 15 and 16"
constexpr float kPi = 3.14159265358979323846f;
// REMAINING_GAPS §4.2: compass table 0x140a43b80 (ops 25-32), not normalised.
constexpr float kCompass[8][2] = {{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {1.0f, -1.0f},
                                  {0.0f, -1.0f}, {-1.0f, -1.0f}, {-1.0f, 0.0f}, {-1.0f, 1.0f}};
bool compass_op(uint8_t op) { return op >= 25 && op <= 32; }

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
    float R = 0.0f;
    float wait_speed = 0.0f;
    float sagitta = 0.0f;
    float far_from_start = 0.0f;
    float far_from_start_sq = 0.0f;
    float far_out_sq = 0.0f;
    bool endpoints_inside = true;
    int32_t gcx = 0, gcy = 0;
    float dist0 = 0.0f;
    float best_progress = 0.0f;
    uint32_t pushes = 0;
    float min_obs_factor = 0.0f;  // strict lower bound on motion_factor_r() for early visited-cell pruning
    // OI tactical: speed change and facing mode
    float accel = 0.0f, decel = 0.0f;
    bool facing = false;
    float goal_facing = 0.0f;
    int32_t goal_bucket = 0;
    float rs = 0.0f;          // slow-turn radius (goal-facing circles)
    float sagitta_s = 0.0f;   // sagitta of one turn step on the slow circles
    V2 circ_c[2] = {};        // 0 = left (counter-clockwise), 1 = right (clockwise)
    bool threat = false;      // REMAINING_GAPS §4.2: threat mode (ops 25-32 only)
    ThreatCost tcost{};
    // SIMP sp2: a speculative try (try number `self`) stops early once a lower try succeeded (*stop < self); its result
    // is then never used. Scheduling only: a try that runs to its end is unaffected.
    const std::atomic<uint32_t>* stop = nullptr;
    const std::atomic<uint8_t>* stale = nullptr;  // set: this speculative try's parameters are known wrong (stop early)
    uint32_t self = 0;
    bool aborted = false;

    int32_t cell(float v, float s) const { return static_cast<int32_t>(std::floor((v - s) * 1.5f / D)); }
    int32_t bucket(float h) const {
        return static_cast<int32_t>(std::floor(norm_deg(h) * static_cast<float>(buckets + 1) / 360.0f));
    }
    float weight(float travelled) const { return travelled < tp.weight_dist ? 1.0f / tp.heuristic_div : 1.0f; }

    // Validates a motion and returns its cost multiplier (<= 0: rejected).
    float motion_factor(V2 a, V2 b, float t0, float t1, uint8_t op) const { return motion_factor_r(a, b, t0, t1, op, sagitta); }
    float motion_factor_r(V2 a, V2 b, float t0, float t1, uint8_t op, float inflate) const {
        float f = 1.0f;
        const bool outside = !occ.inside_box(b);
        const float dist_start_sq = length_sq(b - req.start);
        if (outside) {
            if (rejects_on_hit(op)) return -1.0f;
            if (endpoints_inside && dist_start_sq > far_out_sq) return -1.0f;
        }
        const bool use_static = (tp.mask & 0x3Eu) != 0;
        const bool far = dist_start_sq > far_from_start_sq;
        // mcx4 t11 (MOVEMENT §2.2 obstacle test item 1): the static test is offset by SpaceStaticObstacleAvoidanceBonusDistance
        uint32_t bits = 0;
        if (use_static) {
            // only whether a masked bit hits, and whether a non-moving one does, matter below: the first non-moving hit
            // settles both
            bits = occ.query_statics_only(a, b, req.radius + inflate + k.space_static_obstacle_avoidance_bonus_distance, req.self,
                                          tp.mask, tp.mask & ~kSpaceMoving) & tp.mask;
            if (bits != 0 && (rejects_on_hit(op) || ((bits & ~kSpaceMoving) != 0 && far))) return -1.0f;
        }
        // Only what decides the result is looked for: with a reject-on-hit op, or near the start, any hit settles it (and
        // with a static hit already in, near the start, the tracks change nothing); far from the start a non-moving hit
        // rejects, while a moving one only needs finding when nothing has hit yet.
        uint32_t want = tp.mask & (kSpaceStatic | kSpaceMoving), settle = want;
        if (!rejects_on_hit(op) && far) {
            settle = kSpaceStatic;
            if (bits != 0) want &= kSpaceStatic;
        } else if (bits != 0) {
            want = 0;
        }
        if (want != 0)
            bits |= occ.query_tracks_only(a, b, static_cast<float>(req.now) + t0, static_cast<float>(req.now) + t1,
                                          req.radius + inflate, req.layer, req.self, req.now, want, settle) & tp.mask;
        if (bits != 0) {
            if (rejects_on_hit(op) || ((bits & ~kSpaceMoving) != 0 && far)) return -1.0f;
            f *= k.min_obstacle_cost_space / k.current_path_cost_coefficient_space;
        }
        if (outside) f *= k.off_map_cost_penalty;
        return f;
    }

    // Heuristic (frames): distance / speed; facing mode: (R x turn angle (x 1.5 beyond pi) + distance x 0.6) / speed.
    float hval(V2 pos, float heading) const {
        const float dg = distance(pos, req.goal);
        if (!facing) return dg / tp.speed;
        const float to = dg > 0.0f ? heading_deg(req.goal - pos) : heading;
        const float a = (std::fabs(wrap_deg(to - heading)) + std::fabs(wrap_deg(goal_facing - to))) * kDegToRad;
        float arc_len = R * a;
        if (a > kPi) arc_len *= k.final_facing_180_penalty;
        return (arc_len + dg * k.special_aligned_operator_bonus) / tp.speed;
    }

    // `mult_of()` gives the cost multiplier (<= 0: rejected); it is called only after the budget and closed-state
    // tests, because a successor those reject is dropped whatever its cost (motion_factor is a pure occupancy query, so
    // skipping it changes nothing but time).
    template <class M>
    void push(const SpaceScratch::Node& parent, int32_t parent_index, V2 pos, float heading, float dt, float dist, M&& mult_of,
              uint8_t op, float node_speed, float min_mult_factor = 0.0f, const SpaceScratch::Node* arc = nullptr) {
        if (pushes >= tp.budget) return;
        const float wh = wrap_deg(heading);
        const uint64_t key = vkey(cell(pos.x, req.start.x), cell(pos.y, req.start.y), bucket(wh));
        const SpaceScratch::VisitTable::Probe pr = sc.visited.probe(key);
        SpaceScratch::Visit* const it = pr.visit;
        if (it && it->closed && !reexpand_op(op)) return;
        if (it && min_mult_factor > 0.0f && parent.g + dt * min_mult_factor > it->g) return;
        const float mult = mult_of();
        if (mult <= 0.0f) return;
        SpaceScratch::Node n;
        if (arc) {
            n.arc_c = arc->arc_c;
            n.arc_r = arc->arc_r;
            n.arc_sweep = arc->arc_sweep;
        }
        n.pos = pos;
        n.heading = wh;
        n.time = parent.time + dt;
        n.g = parent.g + dt * mult;
        n.travelled = parent.travelled + dist;
        n.parent = parent_index;
        n.op = op;
        n.speed = node_speed;
        n.key = key;
        if (it) {
            if (it->closed) {
                if (n.g > it->g) return;  // (a non-re-expanding op returned above)
                it->closed = false;
                it->g = n.g;
            } else {
                if (!(n.g < it->g)) return;
                it->g = n.g;
            }
        } else {
            sc.visited.insert_at(pr.slot, key, SpaceScratch::Visit{n.g, false});
        }
        const float h = hval(pos, n.heading);
        sc.nodes.push_back(n);
        ++pushes;
        sc.heap.push(n.g + weight(n.travelled) * h, static_cast<int32_t>(sc.nodes.size() - 1));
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

    // Arc of `ang` degrees (positive = left) from (p, h).
    void arc(V2 p, float h, float ang, V2& np, float& nh) const {
        const V2 left = perp_left(dir(h));
        nh = h + ang;
        const V2 nleft = perp_left(dir(nh));
        if (ang >= 0.0f) {
            const V2 c = p + left * R;
            np = c - nleft * R;
        } else {
            const V2 c = p - left * R;
            np = c + nleft * R;
        }
    }

    // OI tactical: ops 5 / 6 / 19 / 20 - speed change along the heading (§2.1).
    void speed_change(const SpaceScratch::Node& n, int32_t ni, float v1, uint8_t op) {
        const float v0 = n.speed;
        const float a = v1 > v0 ? accel : decel;
        if (!(a > 0.0f)) return;
        const float dist = std::fabs(v1 * v1 - v0 * v0) / (2.0f * a);
        const float dt = std::fabs(v1 - v0) / a;
        const V2 np = n.pos + dir(n.heading) * dist;
        push(n, ni, np, n.heading, dt, dist, [&] { return motion_factor(n.pos, np, n.time, n.time + dt, op); }, op, v1,
             min_obs_factor);
    }

    // Tangent point from p onto goal circle `side` such that p -> T joins the circle in its direction of travel.
    bool tangent_point(V2 p, int side, V2& t) const {
        const V2 cc = circ_c[side];
        const V2 d = p - cc;
        const float l2 = length_sq(d);
        if (!(l2 > rs * rs)) return false;
        const float l = std::sqrt(l2);
        const V2 u = d * (1.0f / l);
        const V2 v = perp_left(u);
        const float cr = rs / l;
        const float sr = std::sqrt(std::max(0.0f, 1.0f - cr * cr));
        for (const float sg : {1.0f, -1.0f}) {
            const V2 tp_ = cc + (u * cr + v * (sg * sr)) * rs;
            const V2 radial = tp_ - cc;
            const V2 vel = side == 0 ? perp_left(radial) : perp_left(radial) * -1.0f;
            if (dot(tp_ - p, vel) > 0.0f) {
                t = tp_;
                return true;
            }
        }
        return false;
    }

    // Ops 11 / 12 (full speed) and 15 / 16 (wait speed): straight tangent onto a goal circle.
    void tangent_op(const SpaceScratch::Node& n, int32_t ni, int side, uint8_t op, float v) {
        V2 t;
        if (!tangent_point(n.pos, side, t)) return;
        const float L = distance(n.pos, t);
        if (!(L > 0.0f)) return;
        const float hd = heading_deg(t - n.pos);
        if (std::fabs(wrap_deg(hd - n.heading)) > step_deg) return;  // must already head along it [port]
        const float dt = L / v;
        push(n, ni, t, hd, dt, L, [&] { return k.special_aligned_operator_bonus * motion_factor(n.pos, t, n.time, n.time + dt, op); },
             op, v, k.special_aligned_operator_bonus * min_obs_factor);
    }

    // Ops 17 / 21 / 22: final arc along goal circle `side` from n.pos onto the goal pose, at the wait speed.
    void final_arc(const SpaceScratch::Node& n, int32_t ni, int side, uint8_t op) {
        if (!(wait_speed > 0.0f)) return;
        const V2 cc = circ_c[side];
        const float o = side == 0 ? 1.0f : -1.0f;
        const float a0 = heading_deg(n.pos - cc);
        const float sweep = norm_deg(o * (heading_deg(req.goal - cc) - a0));  // [0, 360) in the travel direction
        const float L = rs * sweep * kDegToRad;
        const float dt = L / wait_speed;
        const uint32_t steps = std::max<uint32_t>(1u, static_cast<uint32_t>(std::ceil(sweep / step_deg)));
        const auto mult = [&] {  // evaluated by push() only when the state can take it
            float f = 0.0f;
            V2 prev = n.pos;
            for (uint32_t j = 1; j <= steps; ++j) {
                const V2 pj = j == steps ? req.goal : cc + dir_from_deg(a0 + o * sweep * static_cast<float>(j) / static_cast<float>(steps)) * rs;
                const float t0 = n.time + dt * static_cast<float>(j - 1) / static_cast<float>(steps);
                const float t1 = n.time + dt * static_cast<float>(j) / static_cast<float>(steps);
                const float m = motion_factor_r(prev, pj, t0, t1, op, sagitta_s);
                if (m <= 0.0f) return -1.0f;  // a blocked step: no push
                f = std::max(f, m);
                prev = pj;
            }
            return k.wait_operator_speed_coefficient * f;
        };
        SpaceScratch::Node arc;
        arc.arc_c = cc;
        arc.arc_r = rs;
        arc.arc_sweep = o * sweep;
        push(n, ni, req.goal, goal_facing, dt, L, mult, op, wait_speed, k.wait_operator_speed_coefficient * min_obs_factor, &arc);
    }

    bool on_circle(const SpaceScratch::Node& n, int side) const {
        const V2 cc = circ_c[side];
        const float d = distance(n.pos, cc);
        if (std::fabs(d - rs) > 0.05f * rs + 1.0f) return false;
        const V2 radial = n.pos - cc;
        const V2 vel = side == 0 ? perp_left(radial) : perp_left(radial) * -1.0f;
        return length_sq(vel) > 0.0f && std::fabs(wrap_deg(heading_deg(vel) - n.heading)) <= step_deg;
    }

    // OI tactical: facing-mode expansion, ops 10-22 in index order (+ 23 / 24 on the first pop), §2.1.
    void expand_facing(const SpaceScratch::Node& n, int32_t ni, V2 fwd, float dg, bool first, const bool* have_escape,
                       const float* escape) {
        const float speed = tp.speed;
        {  // op 10: full step D
            const V2 np = n.pos + fwd * D;
            const float dt = D / speed;
            push(n, ni, np, n.heading, dt, D, [&] { return motion_factor(n.pos, np, n.time, n.time + dt, 10); }, 10, speed,
                 min_obs_factor);
        }
        for (int side = 0; side < 2; ++side) tangent_op(n, ni, side, static_cast<uint8_t>(11 + side), speed);  // ops 11 / 12
        for (int side = 0; side < 2; ++side) {  // ops 13 / 14: arcs left / right one turn step
            V2 np;
            float nh;
            arc(n.pos, n.heading, side == 0 ? step_deg : -step_deg, np, nh);
            const float L = R * step_deg * kDegToRad;
            const float dt = L / speed;
            const float m = 1.0f + 0.5f / std::max(1.0f, dg / 400.0f);
            const auto op = static_cast<uint8_t>(13 + side);
            push(n, ni, np, nh, dt, L, [&] { return m * motion_factor(n.pos, np, n.time, n.time + dt, op); }, op, speed,
                 m * min_obs_factor);
        }
        if (wait_speed > 0.0f && n.speed <= wait_speed)  // ops 15 / 16: tangents at the wait speed
            for (int side = 0; side < 2; ++side) tangent_op(n, ni, side, static_cast<uint8_t>(15 + side), wait_speed);
        const bool after_tangent = n.op == 11 || n.op == 12 || n.op == 15 || n.op == 16;
        const int tangent_side = (n.op == 11 || n.op == 15) ? 0 : 1;
        if (after_tangent) final_arc(n, ni, tangent_side, 17);  // op 17
        // op 18: wait. [port] the step is clamped to the goal distance, so at the goal (dg 0) it would be a pure
        // delay with the pose unchanged (retail always travels WaitOperatorBaseFrameTime at the wait speed); such a step is
        // not generated (a jetpack's playback would see two identical poses and drop to 0x16 in the air, §3.1.1).
        if (req.wait_operators && wait_speed > 0.0f && dg > 0.0f) {
            const float dt = k.wait_operator_base_frame_time;
            const float L = std::min(wait_speed * dt, dg);
            const V2 np = n.pos + fwd * L;
            push(n, ni, np, n.heading, dt, L,
                 [&] { return k.wait_operator_cost_coefficient * motion_factor(n.pos, np, n.time, n.time + dt, 18); }, 18, wait_speed,
                 k.wait_operator_cost_coefficient * min_obs_factor);
        }
        if (n.speed < speed) speed_change(n, ni, speed, 19);                                  // op 19
        if (n.speed > wait_speed && wait_speed > 0.0f) speed_change(n, ni, wait_speed, 20);  // op 20
        for (int side = 0; side < 2; ++side)  // ops 21 / 22
            if (!(after_tangent && side == tangent_side) && on_circle(n, side)) final_arc(n, ni, side, static_cast<uint8_t>(21 + side));
        if (first) {  // ops 23 / 24: turn in place to the escape headings
            for (int side = 0; side < 2; ++side) {
                if (!have_escape[side]) continue;
                const float ang = std::fabs(wrap_deg(escape[side] - n.heading));
                const float dt = req.turn_rate > 0.0f ? ang / req.turn_rate : 0.0f;
                push(n, ni, n.pos, escape[side], dt, 0.0f, [] { return 1.0f; }, static_cast<uint8_t>(23 + side), 0.0f);
            }
        }
    }

    // REMAINING_GAPS §4.2 (0x596d40 cases 0x19-0x20, cost 0x599380): eight compass moves by min(distance, D).
    void expand_compass(const SpaceScratch::Node& n, int32_t ni, float dg) {
        const float d = std::min(dg, D);
        for (uint8_t c = 0; c < 8; ++c) {
            const V2 step{kCompass[c][0] * d, kCompass[c][1] * d};
            const V2 np = n.pos + step;
            if (!occ.inside_box(np)) continue;  // reject a successor outside the playable box
            const float L = length(step);
            const float dt = L / tp.speed;
            const auto op = static_cast<uint8_t>(25 + c);
            push(n, ni, np, n.heading, dt, L, [&] {
                const float m = motion_factor(n.pos, np, n.time, n.time + dt, op);
                return m <= 0.0f ? -1.0f : tcost.factor(np) * m;  // a rejected move is not pushed
            }, op, tp.speed, min_obs_factor);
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
        // cos(step_deg + 2 degrees): see the op 1 test (no skip when that reaches 180)
        cos_far = step_deg + 2.0f < 180.0f ? dmath::cos((step_deg + 2.0f) * kDegToRad) : -2.0f;
        dist0 = distance(req.start, req.goal);
        D = std::max(speed, k.xy_expansion_distance_space * tp.step_scale);
        if (dist0 < 2.0f * D) D = std::max(50.0f, dist0 * 0.5f);
        threat = req.threat_mode();
        if (threat) {
            D = k.threat_expansion_distance;  // §4.2
            tcost = ThreatCost::make(req.threat, req.threat_threshold);
        }
        const float frames_per_turn = req.turn_rate > 0.0f ? 360.0f / req.turn_rate : 1.0e6f;
        R = speed * frames_per_turn / kTwoPi;
        wait_speed = speed * k.wait_operator_speed_coefficient;
        sagitta = R * (1.0f - dmath::cos(step_deg * 0.5f * kDegToRad));
        far_from_start = req.radius * k.occupation_radius_coefficient_space + R;
        far_from_start_sq = far_from_start * far_from_start;
        far_out_sq = (far_from_start + 100.0f) * (far_from_start + 100.0f);
        endpoints_inside = occ.inside_box(req.start) && occ.inside_box(req.goal);
        gcx = cell(req.goal.x, req.start.x);
        gcy = cell(req.goal.y, req.start.y);
        accel = req.accel > 0.0f ? req.accel : speed;  // §2.1: default = speed
        decel = req.decel > 0.0f ? req.decel : speed;
        // [port]: threat mode replaces the facing operators (its set is 25-32 only), so the facing goal test is off too.
        facing = tp.facing && req.goal_facing != kNoFacing && !req.threat_mode();
        if (facing) {
            goal_facing = wrap_deg(req.goal_facing);
            goal_bucket = bucket(goal_facing);
            rs = R * k.wait_operator_speed_coefficient;  // slow-turn radius
            sagitta_s = rs * (1.0f - dmath::cos(step_deg * 0.5f * kDegToRad));
            const V2 gl = perp_left(dir_from_deg(goal_facing));
            circ_c[0] = req.goal + gl * rs;
            circ_c[1] = req.goal - gl * rs;
        }

        if (sc.dirs.empty()) sc.dirs.resize(4096);
        sc.nodes.clear();
        sc.heap.clear();
        sc.heap.set_capacity(std::max<uint32_t>(tp.budget, 16u));
        sc.visited.clear(tp.budget);
        SpaceScratch::Node s;
        s.pos = req.start;
        s.heading = wrap_deg(req.start_heading);
        s.speed = speed;
        s.key = vkey(cell(s.pos.x, req.start.x), cell(s.pos.y, req.start.y), bucket(s.heading));
        sc.nodes.push_back(s);
        sc.visited.emplace(s.key, SpaceScratch::Visit{0.0f, false});
        sc.heap.push(hval(s.pos, s.heading), 0);
        pushes = 1;

        // Escape headings when the start overlaps an obstacle (§2.1 "Escape headings").
        bool overlapped = (occ.query_point(req.start, static_cast<float>(req.now), req.radius, req.layer, req.self, req.now) &
                           tp.mask & ~kSpaceMoving) != 0;
        float escape[2] = {0.0f, 0.0f};
        bool have_escape[2] = {false, false};
        if (overlapped) {
            for (int side = 0; side < 2; ++side) {
                for (float a = 10.0f; a <= 180.0f; a += 10.0f) {
                    const float hh = s.heading + (side == 0 ? a : -a);
                    const V2 e = req.start + dir_from_deg(hh) * (req.radius * 2.0f + D);
                    if ((occ.query_static(req.start + dir_from_deg(hh) * req.radius, e, req.radius) & tp.mask) == 0) {
                        escape[side] = hh;
                        have_escape[side] = true;
                        break;
                    }
                }
            }
        }

        const float arc_L = R * step_deg * kDegToRad;
        const float arc_dt = arc_L / speed;
        bool first = true;
        int32_t found = -1;
        uint32_t polls = 0;
        while (!sc.heap.empty()) {
            if (stop && (++polls & 127u) == 0 &&
                (stop->load(std::memory_order_relaxed) < self || (stale && stale->load(std::memory_order_relaxed) != 0))) {
                aborted = true;
                return false;
            }
            const int32_t ni = sc.heap.pop().value;
            const SpaceScratch::Node n = sc.nodes[static_cast<size_t>(ni)];
            const uint64_t key = n.key;  // push formed it from this pos and heading
            if (SpaceScratch::Visit* vit = sc.visited.find(key)) {
                if (vit->closed || n.g > vit->g) continue;
                vit->closed = true;
            }
            const float dg = distance(n.pos, req.goal);
            best_progress = std::max(best_progress, dist0 - dg);  // furthest progress toward the goal
            if (cell(n.pos.x, req.start.x) == gcx && cell(n.pos.y, req.start.y) == gcy &&
                (!facing || bucket(n.heading) == goal_bucket ||
                 std::fabs(wrap_deg(n.heading - goal_facing)) <= k.match_facing_delta_space)) {
                found = ni;
                break;
            }
            if (pushes >= tp.budget) break;
            const V2 fwd = dir(n.heading);
            if (threat) {  // §4.2: ops 25-32 only
                expand_compass(n, ni, dg);
                first = false;
                continue;
            }
            if (facing) {
                expand_facing(n, ni, fwd, dg, first, have_escape, escape);
                first = false;
                continue;
            }
            // The heading to the goal decides op 1 (|herr| <= step_deg) and op 4 (after op 1, or at the start). Elsewhere a
            // node whose forward direction is clearly more than step_deg (+2 degrees) off the goal direction cannot take
            // op 1: the dot-product test settles that without the atan2, and both are then unused.
            const V2 gd = req.goal - n.pos;
            const bool need_h = n.op == 1 || ni == 0 || !(dg > 1.0e-3f && dot(fwd, gd) < cos_far * dg);
            float hgoal = 0.0f, herr = 1.0e30f;  // unused unless need_h (herr: neither op 1 nor op 4 applies)
            if (need_h) {
                hgoal = heading_deg(gd);
                herr = wrap_deg(hgoal - n.heading);
            }
            // op 0: straight ahead by min(distance to goal, D)
            {
                const float L = std::min(dg, D);
                const V2 np = n.pos + fwd * L;
                const float dt = L / speed;
                push(n, ni, np, n.heading, dt, L, [&] { return motion_factor(n.pos, np, n.time, n.time + dt, 0); }, 0, speed,
                     min_obs_factor);
            }
            // op 1: arc toward the goal
            if (std::fabs(herr) > 0.01f && std::fabs(herr) <= step_deg) {
                V2 np;
                float nh;
                arc(n.pos, n.heading, herr, np, nh);
                const float L = R * std::fabs(herr) * kDegToRad;
                const float dt = L / speed;
                push(n, ni, np, nh, dt, L, [&] { return 0.99f * motion_factor(n.pos, np, n.time, n.time + dt, 1); }, 1, speed,
                     0.99f * min_obs_factor);
            }
            // ops 2 / 3: arcs left / right one turn step
            for (int side = 0; side < 2; ++side) {
                V2 np;
                float nh;
                arc(n.pos, n.heading, side == 0 ? step_deg : -step_deg, np, nh);
                const float m = 1.0f + 0.5f / std::max(1.0f, dg / 400.0f);
                push(n, ni, np, nh, arc_dt, arc_L,
                     [&] { return m * motion_factor(n.pos, np, n.time, n.time + arc_dt, static_cast<uint8_t>(2 + side)); },
                     static_cast<uint8_t>(2 + side), speed, m * min_obs_factor);
            }
            // op 4: straight to the goal, after op 1
            if (n.op == 1 || (ni == 0 && std::fabs(herr) <= 0.01f)) {
                const float dt = dg / speed;
                push(n, ni, req.goal, hgoal, dt, dg,
                     [&] { return 0.98f * motion_factor(n.pos, req.goal, n.time, n.time + dt, 4); }, 4, speed,
                     0.98f * min_obs_factor);
            }
            // OI tactical: ops 5 / 6 - speed up to max (after a wait / slow-down), slow down to the wait speed.
            if (n.speed < speed) speed_change(n, ni, speed, 5);
            if (n.speed > wait_speed && wait_speed > 0.0f) speed_change(n, ni, wait_speed, 6);
            // op 7: wait (slow straight for WaitOperatorBaseFrameTime frames); not at the goal (see op 18)
            if (req.wait_operators && wait_speed > 0.0f && dg > 0.0f) {
                const float dt = k.wait_operator_base_frame_time;
                const float L = std::min(wait_speed * dt, dg);
                const V2 np = n.pos + fwd * L;
                push(n, ni, np, n.heading, dt, L,
                     [&] { return k.wait_operator_cost_coefficient * motion_factor(n.pos, np, n.time, n.time + dt, 7); }, 7, wait_speed,
                     k.wait_operator_cost_coefficient * min_obs_factor);
            }
            // ops 8 / 9: turn in place to the escape headings (first expansion only)
            if (first) {
                for (int side = 0; side < 2; ++side) {
                    if (!have_escape[side]) continue;
                    const float ang = std::fabs(wrap_deg(escape[side] - n.heading));
                    const float dt = req.turn_rate > 0.0f ? ang / req.turn_rate : 0.0f;
                    push(n, ni, n.pos, escape[side], dt, 0.0f, [] { return 1.0f; }, static_cast<uint8_t>(8 + side), 0.0f);
                }
            }
            first = false;
        }
        if (found < 0) return false;
        chain.clear();
        for (int32_t i = found; i >= 0; i = sc.nodes[static_cast<size_t>(i)].parent) chain.push_back(sc.nodes[static_cast<size_t>(i)]);
        std::reverse(chain.begin(), chain.end());
        return true;
    }
};

void chain_to_waypoints(const std::vector<SpaceScratch::Node>& chain, const SpaceRequest& req, float speed, float step_deg,
                        std::vector<SpaceWaypoint>& out) {
    out.clear();
    for (size_t ci = 0; ci < chain.size(); ++ci) {
        const SpaceScratch::Node& n = chain[ci];
        if (n.arc_r > 0.0f && ci > 0 && step_deg > 0.0f) {
            // OI tactical: final arcs are densified into turn-step increments (§2.4).
            const SpaceScratch::Node& p = chain[ci - 1];
            const float sweep = std::fabs(n.arc_sweep);
            const float o = n.arc_sweep < 0.0f ? -1.0f : 1.0f;
            const uint32_t steps = std::max<uint32_t>(1u, static_cast<uint32_t>(std::ceil(sweep / step_deg)));
            const float a0 = heading_deg(p.pos - n.arc_c);
            for (uint32_t j = 1; j < steps; ++j) {
                const float a = a0 + o * sweep * static_cast<float>(j) / static_cast<float>(steps);
                SpaceWaypoint w;
                w.pos = n.arc_c + dir_from_deg(a) * n.arc_r;
                w.heading = wrap_deg(a + o * 90.0f);
                w.speed = n.speed;
                w.time = p.time + (n.time - p.time) * static_cast<float>(j) / static_cast<float>(steps);
                out.push_back(w);
            }
        }
        SpaceWaypoint w;
        w.pos = n.pos;
        w.heading = n.heading;
        // §4.2 [port]: a compass step keeps the node heading; the waypoint takes its travel direction.
        if (compass_op(n.op) && ci > 0 && !(n.pos == chain[ci - 1].pos)) w.heading = heading_deg(n.pos - chain[ci - 1].pos);
        w.speed = n.speed > 0.0f ? n.speed : speed;
        w.time = n.time;
        out.push_back(w);
    }
    if (out.empty()) return;
    out.front().speed = speed;
    if (!(out.back().pos == req.goal)) {
        const V2 d = req.goal - out.back().pos;
        SpaceWaypoint w;
        w.pos = req.goal;
        w.heading = heading_deg(d);
        w.speed = speed;
        w.time = out.back().time + length(d) / speed;
        out.push_back(w);
    }
}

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

}  // namespace

namespace {

// §2.4 retry chain: try t's parameters from try t-1's and the best progress of tries 1..t-1.
void next_try(TryParams& tp, float& budget_f, uint32_t t, float dist, float best_progress, const MovementConstants& k,
              const SpaceRequest& req) {
    if (t >= 2) {
        tp.rot_div += k.space_failure_rotation_increment;
        tp.step_scale += k.space_failure_forward_increment;
        budget_f *= k.space_failure_max_expansions_coefficient;
        // sp2 review: clamped before the cast (a mod's large SpacePathingTries grows it past 2^32: undefined conversion).
        tp.budget = budget_f >= 4.0e9f ? 4000000000u : static_cast<uint32_t>(budget_f);
    }
    if (t >= 3) {
        tp.weight_dist = std::max(tp.weight_dist + k.space_failure_distance_cutoff_coefficient * dist, best_progress);
        tp.heuristic_div *= k.current_path_cost_coefficient_space;
    }
    if (t >= 4) tp.mask = kSpaceMoving | kSpaceStatic;
    if (t >= 5) tp.speed = req.speed * 0.5f;
    tp.facing = t == 1;  // OI tactical: from try 2 the facing requirement is dropped
}

bool same_params(const TryParams& a, const TryParams& b) {
    const auto f = [](float x, float y) { return std::bit_cast<uint32_t>(x) == std::bit_cast<uint32_t>(y); };
    return f(a.rot_div, b.rot_div) && f(a.step_scale, b.step_scale) && a.budget == b.budget && f(a.heuristic_div, b.heuristic_div) &&
           f(a.weight_dist, b.weight_dist) && a.mask == b.mask && f(a.speed, b.speed) && a.facing == b.facing;
}

// One try's outcome (sp2: a speculative try keeps its own until the in-order walk takes or rejects it).
struct TryResult {
    TryParams tp;
    bool done = false;  // ran to its end (not stopped early)
    bool ok = false;
    uint32_t pushes = 0;
    float best_progress = 0.0f;
    float step_deg = 0.0f;
    std::vector<SpaceScratch::Node> chain;
};

void run_try(const SpaceOccupancy& occ, const MovementConstants& k, const SpaceRequest& req, SpaceScratch& sc, TryResult& r,
             const std::atomic<uint32_t>* stop, uint32_t self, const std::atomic<uint8_t>* stale = nullptr) {
    Search s{occ, k, req, r.tp, sc};
    s.stop = stop;
    s.stale = stale;
    s.self = self;
    r.ok = s.run(r.chain);
    r.done = !s.aborted;
    r.pushes = s.pushes;
    r.best_progress = s.best_progress;
    r.step_deg = s.step_deg;
}

}  // namespace

bool plan_space_path(const SpaceOccupancy& occ, const MovementConstants& k, const SpaceRequest& req, SpaceScratch& sc,
                     SpacePath& out) {
    return plan_space_path(occ, k, req, sc, out, nullptr);
}

SpaceScratch& thread_space_scratch() {
    thread_local SpaceScratch sc;
    return sc;
}

void plan_space_path_try1(const SpaceOccupancy& occ, const MovementConstants& k, const SpaceRequest& req, SpaceScratch& sc,
                          SpacePath& out, SpaceTry1State& state) {
    out = SpacePath{};
    state = SpaceTry1State{};
    const float dist = distance(req.start, req.goal);
    if (!(req.speed > 0.0f)) {
        state.done = true;
        return;
    }
    if (dist < 40.0f) {
        straight_path(req, req.speed, out.wps);
        out.ok = true;
        out.skipped = true;
        state.done = true;
        return;
    }
    TryParams tp;
    tp.budget = k.space_pathfind_max_expansions;
    tp.mask = req.mask;
    tp.speed = req.speed;
    float budget_f = static_cast<float>(tp.budget);
    next_try(tp, budget_f, 1, dist, 0.0f, k, req);
    TryResult cur;
    cur.tp = tp;
    {
        ALAMO_PROFILE_SCOPE("space.try1");
        run_try(occ, k, req, sc, cur, nullptr, 0);
    }
    out.tries = 1;
    out.pushes = cur.pushes;
    state.pushes = cur.pushes;
    state.best_progress = std::max(0.0f, cur.best_progress);
    if (cur.ok) {
        chain_to_waypoints(cur.chain, req, cur.tp.speed, cur.step_deg, out.wps);
        out.ok = true;
        state.done = true;
    }
}

bool plan_space_path_retries(const SpaceOccupancy& occ, const MovementConstants& k, const SpaceRequest& req, SpaceScratch& sc,
                             const SpaceTry1State& state, SpacePath& out, const ParallelFor* pf) {
    if (state.done) return out.ok;
    const float dist = distance(req.start, req.goal);
    TryParams tp;
    tp.budget = k.space_pathfind_max_expansions;
    tp.mask = req.mask;
    tp.speed = req.speed;
    float budget_f = static_cast<float>(tp.budget);
    next_try(tp, budget_f, 1, dist, 0.0f, k, req);
    float best_progress = state.best_progress;
    out.tries = 1;
    out.pushes = state.pushes;
    const uint32_t tries = std::max<uint32_t>(1, k.space_pathing_tries);
    std::vector<TryResult> spec;
    if (pf && tries >= 2) spec.resize(tries - 1);
    constexpr uint32_t kWaveTries = 8;
    const auto wave = [&](uint32_t from) {
        const uint32_t last = std::min(tries, from + kWaveTries - 1);
        TryParams stp = tp;
        float sbf = budget_f;
        for (uint32_t u = from; u <= last; ++u) {
            if (u > from) next_try(stp, sbf, u, dist, best_progress, k, req);
            spec[u - 2] = TryResult{};
            spec[u - 2].tp = stp;
        }
        std::atomic<uint32_t> lowest_ok{std::numeric_limits<uint32_t>::max()};
        // stale[u - from]: try u's speculative parameters are certainly not the chain's. Try `from`'s (failed) best progress
        // above u's speculative weight_dist (the only parameter progress feeds: max(..., best progress so far)) makes
        // the chain's weight_dist for u at least that progress, so u's speculative one is wrong and its result would be
        // dropped (same_params): it stops early instead. Scheduling only: a try that runs to its end is unaffected.
        std::array<std::atomic<uint8_t>, kWaveTries> stale{};
        (*pf)(last - from + 1, 1, [&](uint32_t b, uint32_t e) {
            SpaceScratch& s2 = thread_space_scratch();
            for (uint32_t i = b; i < e; ++i) {
                const uint32_t self = from + i;
                if (lowest_ok.load(std::memory_order_relaxed) < self || stale[i].load(std::memory_order_relaxed) != 0) continue;
                TryResult& r = spec[self - 2];
                run_try(occ, k, req, s2, r, &lowest_ok, self, &stale[i]);
                if (r.done && r.ok) {
                    uint32_t lo = lowest_ok.load(std::memory_order_relaxed);
                    while (self < lo && !lowest_ok.compare_exchange_weak(lo, self, std::memory_order_relaxed)) {
                    }
                } else if (r.done && self == from) {  // only try `from` runs the chain's own parameters
                    for (uint32_t u = self + 1; u <= last; ++u)
                        if (r.best_progress > spec[u - 2].tp.weight_dist) stale[u - from].store(1, std::memory_order_relaxed);
                }
            }
        });
    };
    TryResult cur;
    for (uint32_t t = 2; t <= tries; ++t) {
        next_try(tp, budget_f, t, dist, best_progress, k, req);
        TryResult* r = nullptr;
        if (!spec.empty()) {
            TryResult& sp = spec[t - 2];
            if (!(sp.done && same_params(sp.tp, tp)) && t < tries) {
                ALAMO_PROFILE_SCOPE("space.wave");
                wave(t);
            }
            if (sp.done && same_params(sp.tp, tp)) r = &sp;
        }
        if (!r) {
            ALAMO_PROFILE_SCOPE("space.retry");
            cur.tp = tp;
            run_try(occ, k, req, sc, cur, nullptr, 0);
            r = &cur;
        }
        out.tries = t;
        out.pushes += r->pushes;
        best_progress = std::max(best_progress, r->best_progress);
        if (r->ok) {
            chain_to_waypoints(r->chain, req, r->tp.speed, r->step_deg, out.wps);
            out.ok = true;
            return true;
        }
    }
    out.ok = true;
    out.fallback = true;
    {
        ALAMO_PROFILE_SCOPE("space.static_route");
        if (!static_route(occ, req, req.speed, sc.sroute, out.wps)) straight_path(req, req.speed, out.wps);
    }
    return true;
}

bool plan_space_path(const SpaceOccupancy& occ, const MovementConstants& k, const SpaceRequest& req, SpaceScratch& sc,
                     SpacePath& out, const ParallelFor* pf) {
    SpaceTry1State st;
    plan_space_path_try1(occ, k, req, sc, out, st);
    if (st.done) return out.ok;
    return plan_space_path_retries(occ, k, req, sc, st, out, pf);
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

V2 find_space_destination(SpaceOccupancy& occ, const MovementConstants& k, V2 goal, V2 approach_from, float radius,
                          uint32_t layer, ObjectId self, uint32_t now, std::span<const ReservedSpot> reserved,
                          float start_radius) {
    const float clear = std::max(radius * k.occupation_radius_coefficient_space, 1.0f);
    float r = (start_radius >= 0.0f ? start_radius : radius) * 1.34f;
    if (start_radius < 0.0f && r < clear) r = clear;
    constexpr int kRings = 40;
    const float reach = std::max(std::fabs(r), std::fabs(r + static_cast<float>(kRings) * k.destination_search_radius_increment_space));
    // More than the rounding of any position or distance below.
    const float slack = 1.0f + 1e-5f * (std::fabs(goal.x) + std::fabs(goal.y) + reach);
    // Every candidate is tested at the same frame, so the entries are fixed circles here, as the reserved spots are. A
    // ring's candidates are at most its radius from the goal, so only the circles that come that near matter: `blockers`
    // holds those within `covered`, and the few searches that go further out collect again.
    struct Blocker {
        V2 c;
        float rr = 0.0f;  // a point nearer than this to `c` is taken
    };
    std::vector<Blocker> blockers;
    float covered = -1.0f;
    const auto cover = [&](float ring) {
        if (ring <= covered) return;
        covered = 4.0f * (ring + std::fabs(k.destination_search_radius_increment_space));
        blockers.clear();
        const auto near_goal = [&](V2 c, float rr) {
            const float limit = covered + slack + rr;
            return length_sq(c - goal) <= limit * limit;
        };
        for (const ReservedSpot& spot : reserved)
            if (near_goal(spot.pos, clear + spot.radius)) blockers.push_back({spot.pos, clear + spot.radius});
        for (const SpaceOccupancy::Circle& c : occ.circles_near(now, goal, covered + slack + clear))
            if (near_goal(c.c, clear + c.r) && c.id != self && (c.layer == 0 || (c.layer & layer) != 0))
                blockers.push_back({c.c, clear + c.r});
    };
    cover(std::fabs(r));
    // Neighbouring candidates mostly hit the same entry, so the last one hit is tried first.
    const auto blocked = [&](V2 p, float inset) {
        for (size_t i = 0; i < blockers.size(); ++i) {
            const float rr = blockers[i].rr - inset;
            if (rr > 0.0f && length_sq(p - blockers[i].c) < rr * rr) {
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
