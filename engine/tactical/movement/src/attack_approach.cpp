// the attack approach on land, pure geometry (docs/re/MOVEMENT.md §4.3.2 items 2-4, 6 and 7).
#include "alamo/tactical/movement/attack_approach.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>

#include "alamo/tactical/movement/corridor.hpp"
#include "alamo/tactical/movement/formation.hpp"
#include "alamo/tactical/movement/land_path.hpp"
#include "alamo/tactical/movement/movement_system.hpp"
#include "alamo/tactical/movement/path_around.hpp"

namespace alamo::tactical::movement {

// §4.3.2 item 2, the coefficient loop (float32: six tries for 0.2).
std::vector<float> attack_arc_tries(float base) {
    std::vector<float> out;
    for (float f = base; f > -1.0f && out.size() < 64; f -= 0.2f) out.push_back(f);
    return out;
}

// §4.3.2 item 4, step(a, b) as written in 0x43b520.
float arc_step(float a, float b, float rho) {
    const float ab = a + b;
    return dmath::acos(dmath::sqrt(rho * rho - ab * ab / 4.0f) / rho);
}

V2 rot(V2 v, float th) {
    float s = 0.0f, c = 0.0f;
    dmath::sincos(th, s, c);
    return {v.x * c - v.y * s, v.x * s + v.y * c};
}

// 0x43b520, one ring (§4.3.2 item 4).
bool ring_place(std::span<RingForm> prefix, V2 c, V2 u, V2 d0, float rho_k, float half_arc, const SlotTestFn& test, bool commit) {
    const size_t n = prefix.size();
    if (n == 0) return true;
    // Left-most first: ascending projection on the right-hand normal of d0 (retail std::sort; [port] stable, id tie-break).
    std::vector<uint32_t> ord(n);
    std::iota(ord.begin(), ord.end(), 0u);
    const V2 rn{d0.y, -d0.x};
    std::stable_sort(ord.begin(), ord.end(), [&](uint32_t a, uint32_t b) {
        const float pa = dot(prefix[a].centroid, rn);
        const float pb = dot(prefix[b].centroid, rn);
        if (pa != pb) return pa < pb;
        return prefix[a].id < prefix[b].id;
    });
    std::vector<float> th(n, 0.0f);
    const auto pass = [&](const RingForm& f, float t) { return test ? test(f, arc_point(c, u, rho_k, t)) : true; };

    // Middle formation: 0 (odd n) or 2 step(HY_m, 0) (even n), then alternately on both sides in 5 deg steps.
    const size_t m = n >> 1;
    const RingForm& fm = prefix[ord[m]];
    const float t0 = (n & 1u) ? 0.0f : 2.0f * arc_step(fm.hy, 0.0f, rho_k);
    if (!(t0 <= half_arc)) return false;
    bool placed = false;
    for (float t = t0; t <= half_arc; t += kAttackArcStepRad) {
        if (pass(fm, t)) {
            th[m] = t;
            placed = true;
            break;
        }
        if (t != 0.0f && pass(fm, -t)) {
            th[m] = -t;
            placed = true;
            break;
        }
    }
    if (!placed) return false;

    // Left neighbours m - 1 .. 0: the factor 2 only on the first one (as coded), 5 deg further out on a failed test.
    float prev = th[m];
    float prev_hy = fm.hy;
    for (size_t i = m; i-- > 0;) {
        const RingForm& f = prefix[ord[i]];
        float t = prev - (i + 1 == m ? 2.0f : 1.0f) * arc_step(f.hy, prev_hy, rho_k);
        for (;;) {
            if (!(t >= -half_arc)) return false;
            if (pass(f, t)) break;
            t -= kAttackArcStepRad;
        }
        th[i] = t;
        prev = t;
        prev_hy = f.hy;
    }
    // Right neighbours m + 1 .. n - 1: the mirror image.
    prev = th[m];
    prev_hy = fm.hy;
    for (size_t i = m + 1; i < n; ++i) {
        const RingForm& f = prefix[ord[i]];
        float t = prev + (i == m + 1 ? 2.0f : 1.0f) * arc_step(f.hy, prev_hy, rho_k);
        for (;;) {
            if (!(t <= half_arc)) return false;
            if (pass(f, t)) break;
            t += kAttackArcStepRad;
        }
        th[i] = t;
        prev = t;
        prev_hy = f.hy;
    }
    if (commit) {
        for (size_t i = 0; i < n; ++i) {
            prefix[ord[i]].theta = th[i];
            prefix[ord[i]].rho = rho_k;
        }
    }
    return true;
}

// 0x43d380, the rings of one coefficient try (§4.3.2 item 3).
bool ring_layout(std::span<RingForm> l, V2 c, V2 u, V2 d0, float r, float f, float r_t, const SlotTestFn& test, bool commit) {
    const float r_min = std::max(r_t, r * f);
    const float half_arc = attack_half_arc(f);
    float rho = r;
    size_t start = 0;
    while (start < l.size()) {
        size_t fit = 0;
        float h = 0.0f;      // the largest HX of the prefix being examined
        float h_fit = 0.0f;  // ... of the longest prefix that fitted
        for (size_t k = 1; start + k <= l.size(); ++k) {
            h = std::max(h, l[start + k - 1].hx);
            if (rho - 2.0f * h < r_t) break;
            if (!ring_place(l.subspan(start, k), c, u, d0, rho - h, half_arc, test, false)) break;
            fit = k;
            h_fit = h;
        }
        if (fit == 0) return false;
        if (commit && !ring_place(l.subspan(start, fit), c, u, d0, rho - h_fit, half_arc, test, true)) return false;
        start += fit;
        rho -= 2.0f * h;  // h of the last prefix examined
        if (rho < r_min) break;
    }
    return start == l.size();
}

// a member's slot position on the laid-out path (§4.3.2 item 7).
bool trim_point(std::span<const V2> path, float s, float depth, float lateral, bool extend, V2& out) {
    if (path.empty()) return false;
    const float q = s + depth;
    // First / last non-zero segments and the total length (summed in path order, as the walk below).
    size_t first = 0, last = 0;
    float total = 0.0f;
    for (size_t i = 1; i < path.size(); ++i) {
        const float l = distance(path[i - 1], path[i]);
        if (!(l > 0.0f)) continue;
        if (first == 0) first = i;
        last = i;
        total += l;
    }
    if (first == 0) {
        if (!(q <= 0.0f) && !extend) return false;
        out = path[0];
        return true;
    }
    const auto dir_of = [&](size_t i) {
        const V2 d = path[i] - path[i - 1];
        const float l = length(d);
        return V2{d.x / l, d.y / l};
    };
    V2 p, dir;
    if (q < 0.0f) {
        dir = dir_of(first);
        p = path[first - 1] + dir * q;
    } else if (q > total) {
        if (!extend) return false;
        dir = dir_of(last);
        p = path[last] + dir * (q - total);
    } else {
        float acc = 0.0f;
        size_t seg = last;
        for (size_t i = first; i <= last; ++i) {
            const float l = distance(path[i - 1], path[i]);
            if (!(l > 0.0f)) continue;
            if (q <= acc + l) {
                seg = i;
                break;
            }
            acc += l;
        }
        const float l = distance(path[seg - 1], path[seg]);
        dir = dir_of(seg);
        p = lerp(path[seg - 1], path[seg], std::min(1.0f, (q - acc) / l));
    }
    out = p + formation_right(dir) * lateral;
    return true;
}

// 0x410e90, the fire trim (§4.3.2 item 7). `guard` = start back by guard_range (BKR1 Q7 (a): only a
// guard of a LAND_OBSTACLE object; the caller passes false for every other block, guard or not).
float fire_trim(std::span<const V2> path, std::span<const TrimMember> members, bool guard, float guard_range,
                const MemberFireFn& can_fire) {
    const float len = path_length(path);
    float s = len;
    float good = guard ? std::max(0.0f, len - guard_range) : len;
    for (;;) {
        bool all = true;
        for (const TrimMember& m : members) {
            if (!m.tested) continue;
            V2 p;
            if (!trim_point(path, s, m.depth, m.lateral, false, p)) continue;  // beyond L: not tested at this s
            if (can_fire && !can_fire(m, p)) {
                all = false;
                break;
            }
        }
        if (!all) return good;
        good = s;
        if (!(s > 0.0f)) return 0.0f;
        s = std::max(0.0f, s - kFireTrimStep);
    }
}

// §4.3.2 item 6, the slot leg point Q'.
bool slot_leg_point(V2 g, V2 v, float theta, float q, V2& out) {
    if (!(q > 0.0f)) return false;
    out = g + rot(v * -1.0f, theta) * q;
    return true;
}


// ================================================================ s78n t25.2: the attack block in MovementSystem
// (MOVEMENT §4.3.2 items 1-2, 4-8; §4.3.1 item 7 (b)). Every function below runs from move() (serial).

namespace {

constexpr float kLineReachPiece = 40.0f;  // 0x5a5810: pieces of 40 or more are halved (BKR1 Q7 (c) [H])

// The cell walk 0x5a51f0 of a short piece: the distance from a toward b to the entry of the first cell the line test
// refuses (the thin cell walk of line_passable); the full length when the line is clear, 0 when a's own cell is refused.
float walk_reach(const PassabilityGrid& grid, V2 a, V2 b, uint32_t mask, bool& ok) {
    int32_t fx = 0, fy = 0;
    bool hit = false;
    walk_cells(a, b, [&](int32_t cx, int32_t cy) {
        if (grid.passable_cell(cx, cy, mask)) return true;
        fx = cx;
        fy = cy;
        hit = true;
        return false;
    });
    const float len = distance(a, b);
    ok = !hit;
    if (!hit || !(len > 0.0f)) return hit ? 0.0f : len;
    const V2 d = (b - a) * (1.0f / len);
    const float x0 = static_cast<float>(fx) * kCellSize - kHalfCell, y0 = static_cast<float>(fy) * kCellSize - kHalfCell;
    const float x1 = x0 + kCellSize, y1 = y0 + kCellSize;
    float t = 0.0f;
    if (d.x > 0.0f) t = std::max(t, (x0 - a.x) / d.x);
    else if (d.x < 0.0f) t = std::max(t, (x1 - a.x) / d.x);
    if (d.y > 0.0f) t = std::max(t, (y0 - a.y) / d.y);
    else if (d.y < 0.0f) t = std::max(t, (y1 - a.y) / d.y);
    return std::min(t, len);
}

// cmb2 t01 (BKR1 Q7 (c) [H], 0x5a4c10 -> 0x5a5810): the reach of one piece a -> b. a's cell off the grid -> 0 (failure);
// a's cell enterable for the class and in the same region as b's cell (0x50e780) -> the whole piece with no cell walk (blocked
// cells inside one region do not shorten it); else a piece shorter than 40 gets the cell walk, a longer one is halved at its
// midpoint and the first half decides: failure -> its partial reach; success -> its length + the second half's reach.
float piece_reach(const PassabilityGrid& grid, const RegionMap& regions, V2 a, V2 b, uint32_t mask, bool& ok) {
    const int32_t ax = world_to_cell(a.x), ay = world_to_cell(a.y);
    const int32_t ra = regions.region_at(ax, ay);
    ok = false;
    if (ra < 0) return 0.0f;
    if (grid.passable_cell(ax, ay, mask) && ra == regions.region_at(world_to_cell(b.x), world_to_cell(b.y))) {
        ok = true;
        return distance(a, b);
    }
    if (distance(a, b) < kLineReachPiece) return walk_reach(grid, a, b, mask, ok);
    const V2 mid = (a + b) * 0.5f;
    const float first = piece_reach(grid, regions, a, mid, mask, ok);
    if (!ok) return first;
    return first + piece_reach(grid, regions, mid, b, mask, ok);
}

// The unit direction of a path's first / last non-zero segment ((0, 0) when it has none). [port] the port's paths may
// start with the start point and its cell centre; a zero first segment is skipped.
V2 first_dir(std::span<const V2> p) {
    for (size_t i = 1; i < p.size(); ++i)
        if (length_sq(p[i] - p[i - 1]) > 0.0f) return normalize_retail(p[i] - p[i - 1]);
    return {};
}
V2 last_dir(std::span<const V2> p) {
    for (size_t i = p.size(); i-- > 1;)
        if (length_sq(p[i] - p[i - 1]) > 0.0f) return normalize_retail(p[i] - p[i - 1]);
    return {};
}
}  // namespace

// cmb3 t03 (BKR2 Q7 item 4 [H]): the slot leg (0x417520) takes the literal first segment (p[1] - p[0]) and last
// segment, normalised; a zero segment gives (0, 0), so a zero last segment means no leg and a zero first segment fails the
// dot test (> 0). Every pathfinder waypoint has z = 0 (MOVEMENT §3.5.2 "Waypoint z" items 1 - 2; G's z is appended only after
// the leg path), so retail's 3-D unit vectors equal these 2-D ones.
V2 literal_first_dir(std::span<const V2> p) { return p.size() >= 2 ? normalize_retail(p[1] - p[0]) : V2{}; }
V2 literal_last_dir(std::span<const V2> p) { return p.size() >= 2 ? normalize_retail(p[p.size() - 1] - p[p.size() - 2]) : V2{}; }

size_t attack_reference_index(std::span<const V2> xy, std::span<const float> z) {
    if (xy.empty()) return 0;
    V2 mean{};
    float mz = 0.0f;
    for (size_t i = 0; i < xy.size(); ++i) {
        mean = mean + xy[i];
        mz += z[i];
    }
    mean = mean * (1.0f / static_cast<float>(xy.size()));
    mz /= static_cast<float>(xy.size());
    size_t ref = 0;
    float best = 3.0e38f;
    for (size_t i = 0; i < xy.size(); ++i) {
        const float dz = z[i] - mz;
        const float d = length_sq(xy[i] - mean) + dz * dz;
        if (d < best) {
            best = d;
            ref = i;
        }
    }
    return ref;
}

float slot_leg_reach(const PassabilityGrid& grid, const RegionMap& regions, V2 g, V2 q, uint32_t mask) {
    if (!(distance(g, q) > 0.0f)) return 0.0f;
    bool ok = false;
    return piece_reach(grid, regions, g, q, mask, ok);
}

// the box loop of place_formation (0x43d6a0; the union of the slot rectangles), factored out for 0x438c10.
bool MovementSystem::formation_box(const std::vector<uint32_t>& idx, const LandForm& f, V2 axis, float& x0, float& x1,
                                   float& y0, float& y1) const {
    x0 = 3.0e38f;
    x1 = -3.0e38f;
    y0 = 3.0e38f;
    y1 = -3.0e38f;
    const V2 right = formation_right(axis);
    const float ca = std::fabs(dot(f.fwd, axis)), sa = std::fabs(dot(f.fwd, right));
    for (const Slot& s : f.slots) {
        const Unit& m = units_[idx[s.member]];
        const V2 h = foot_half(m);
        const V2 off = slot_world(V2{}, f.fwd, s);
        const float ox = dot(off, axis), oy = dot(off, right), ex = ca * h.x + sa * h.y, ey = sa * h.x + ca * h.y;
        x0 = std::min(x0, ox - ex);
        x1 = std::max(x1, ox + ex);
        y0 = std::min(y0, oy - ey);
        y1 = std::max(y1, oy + ey);
    }
    return !f.slots.empty();
}

const LandAttackUnit* MovementSystem::attack_entry(const MoveOrder& order, ObjectId id) const {
    for (const LandAttackUnit& e : order.attack.units)
        if (e.id == id) return &e;
    return nullptr;
}

// s78n t25.2 (§4.3.2 item 6, §4.3.1 item 7 (b)): G is re-validated against the lead's zone (0x50f480(G, lead, 30): a
// target on ground the lead cannot enter gives the reachable cell next to it nearest to the lead); the start is the
// members' centroid when the lead reaches it by a straight line or a path <= 1.9 x the distance, else the lead's
// position; the path start -> G as plan_land plans (the formation's class `mask`, 0x4779e0; [port] the lead's clearance).
bool MovementSystem::attack_path(const Unit& lead, uint32_t mask, V2 centroid, V2& g, std::vector<V2>& path) const {
    if (!zone_connected(regions_, mask, lead.m.pos, g)) {
        V2 v;
        if (!zone_validate(regions_, g, lead.m.pos, mask, v)) return false;
        g = v;
    }
    LandPathScratch sc;
    V2 start = lead.m.pos;
    if (!(centroid == lead.m.pos)) {
        if (line_passable(grid_, lead.m.pos, centroid, mask)) {
            start = centroid;
        } else {
            LandPathRequest q;
            q.start = lead.m.pos;
            q.goal = centroid;
            q.mask = mask;
            q.snap_goal = false;
            LandPath lp;
            find_land_path(grid_, regions_, q, sc, lp);
            if (lp.ok && path_length(lp.points) <= 1.9f * distance(lead.m.pos, centroid)) start = centroid;
        }
    }
    LandPathRequest q;
    q.start = start;
    q.goal = g;
    q.mask = mask;
    q.clearance_radius = lead.d.radius > kCellSize && !lead.d.team_container ? lead.d.radius : 0.0f;  // as plan_land
    LandPath lp;
    find_land_path(grid_, regions_, q, sc, lp);
    if (!lp.ok || lp.points.empty()) return false;
    path = std::move(lp.points);
    return true;
}

// 0x43a070, the attack-arc slot test (§4.3.2 item 5) of formation f with (HX, HY) at the slot point p, for
// the formation's class 0x4779e0 (LandForm::mask, s78n t26 review round 2): p passable, zone-connected to the lead, the
// terrain line p -> C clear (every crossed cell, the last included: a target on a stamped cell never gets a slot), and
// the object test - the layer objects within sqrt(HX^2 + HY^2) + E of p, without the target, the order's units, objects
// with a path record (an object without a locomotor always counts) and, for an all-Infantry / Bike or all-Giant
// formation that is not all squad containers, single Infantry-class units; a blocker's footprint (half extents + S)
// overlaps some member's slot rectangle (centre p + the slot offsets on a = unit(C - p), half extents + S) that cannot
// crush it; no UnitCollisionClass test. Pass iff the sum of the blockers' (hx + S)(hy + S) < 0.15 HX HY.
bool MovementSystem::arc_slot_test(const MoveOrder& order, const std::vector<uint32_t>& idx, const LandForm& f, float hx,
                                   float hy, V2 p) const {
    const Unit& lead = units_[idx[f.members[0]]];
    const uint32_t mask = f.best;  // 0x43a070 calls 0x4779e0 itself (not 0x414720's plan class)
    const V2 c = order.attack.c;
    if (!grid_.passable_world(p, mask)) return false;
    if (!zone_connected(regions_, mask, p, lead.m.pos)) return false;
    if (!line_passable(grid_, p, c, mask)) return false;
    const float sp = cfg_.constants.between_formation_spacing, ext = cfg_.constants.destination_query_extension;
    V2 a = normalize_retail(c - p);
    if (!(length_sq(a) > 0.0f)) a = {1.0f, 0.0f};
    bool all_inf = true, all_giant = true, all_containers = true;
    for (const Slot& s : f.slots) {
        const Unit& m = units_[idx[s.member]];
        const int32_t cls = m.d.collision_class;
        all_inf = all_inf && (cls == kUccInfantry || cls == kUccBike);
        all_giant = all_giant && cls == kUccGiantVehicle;
        all_containers = all_containers && m.d.team_container;
    }
    const bool skip_infantry = (all_inf || all_giant) && !all_containers;
    std::vector<uint32_t> cand;
    layer_box_query(p, std::sqrt(hx * hx + hy * hy) + ext, cand);
    float sum = 0.0f;
    for (const uint32_t ci : cand) {
        if (std::find(idx.begin(), idx.end(), ci) != idx.end()) continue;  // the order's own units
        const Unit& o = units_[ci];
        if (o.d.id == order.attack.target) continue;
        if (!o.d.no_locomotor && (o.has_goal || o.pushed)) continue;  // a path record on its stack: under way
        if (skip_infantry && o.d.collision_class == kUccInfantry && !o.d.team_container) continue;
        FootRect ro = foot_of(o);
        ro.hx += sp;
        ro.hy += sp;
        bool blocker = false;
        for (const Slot& s : f.slots) {
            const Unit& m = units_[idx[s.member]];
            if (crushes(m, o)) continue;
            const V2 h = foot_half(m);
            if (foot_overlap(FootRect{slot_world(p, a, s), a, h.x + sp, h.y + sp, false}, ro)) {
                blocker = true;
                break;
            }
        }
        if (blocker) {
            const V2 h = foot_half(o);
            sum += (h.x + sp) * (h.y + sp);
        }
    }
    return sum < 0.15f * hx * hy;
}

// 0x438c10 (§4.3.2 item 2) at a new non-guard attack order. L = the formations whose lead is a Land layer
// object and that have a member not in range (slots 44 / 45 at order time); R = the minimum engagement range over the
// order's units; the reference formation (nearest to the mean of L's centroids, strict <, first wins; 3-D) is
// test-planned (attack_path); fewer than 2 points or a zero last segment -> nothing written. L sorted rear-most first
// (ascending (centroid - path start) . d0; [port] stable, lead-id tie-break), the six coefficient tries of ring_layout
// on the ring axis u = -d1 around C, the first success re-run with commit and written to every member of each formation.
// (HX, HY) = formation_box on unit(C - centroid) ([port] 0x411640's mode-0 plan axis; the layout's fwd points at the
// order's destination). No try succeeds -> nothing is written: the blocks stay plain.
// s78n t25.4 (item 2, guard): a guard block's L = the formations whose lead is farther from C than min(the lead's attack
// range, Land_Guard_Range) (cmb1 t05 retag [H], BKR1 Q7 (b): 2-D, strict, members[0]); the rest as for an attack (R = the minimum
// engagement range, which the host caps at Land_Guard_Range for a guard block, item 1).
void MovementSystem::attack_slots(const MoveOrder& order, const std::vector<uint32_t>& idx, const std::vector<LandForm>& forms) {
    std::vector<uint32_t> l;
    const V2 c = order.attack.c;
    for (uint32_t i = 0; i < forms.size(); ++i) {
        const LandForm& f = forms[i];
        const Unit& lead = units_[idx[f.members[0]]];
        if (!land_layer_object(lead)) continue;
        bool out = false;
        if (order.attack.guard) {  // s78n t25.4
            const LandAttackUnit* e = attack_entry(order, lead.d.id);
            const float lim = std::min(e ? e->range : 0.0f, cfg_.constants.land_guard_range);
            out = distance(lead.m.pos, c) > lim;
        } else {
            for (const uint32_t m : f.members) {
                const LandAttackUnit* e = attack_entry(order, units_[idx[m]].d.id);
                out = out || !e || !e->in_range;
            }
        }
        if (out) l.push_back(i);
        else ++stats_.attack_in_range;
    }
    if (l.empty()) return;
    const auto unslotted = [&](const LandForm& rf) {
        stats_.attack_unslotted += static_cast<uint32_t>(l.size());
        if (!grid_.passable_world(c, rf.best)) stats_.attack_unslotted_cell += static_cast<uint32_t>(l.size());
    };
    float r = 3.0e38f;
    for (const uint32_t i : idx)
        if (const LandAttackUnit* e = attack_entry(order, units_[i].d.id)) r = std::min(r, e->engage);
    // cmb2 t02 (BKR2 Q7 item 3 [H]): 0x41a9b0's points carry z (the members' 3-D mean; [port] a member's z is the terrain
    // height under it) and the reference is the formation nearest their mean by the 3-D distance (strict <, first wins)
    std::vector<V2> lxy;
    std::vector<float> lz;
    for (const uint32_t i : l) {
        float z = 0.0f;
        for (const uint32_t m : forms[i].members) z += terrain(units_[idx[m]].m.pos);
        lxy.push_back(forms[i].centroid);
        lz.push_back(forms[i].members.empty() ? 0.0f : z / static_cast<float>(forms[i].members.size()));
    }
    const uint32_t ref = l[attack_reference_index(lxy, lz)];
    const Unit& rlead = units_[idx[forms[ref].members[0]]];
    if (!(r < 3.0e38f)) {
        unslotted(forms[ref]);
        return;
    }
    V2 g = order.attack.g;
    std::vector<V2> path;
    if (!attack_path(rlead, forms[ref].mask, forms[ref].centroid, g, path) || path.size() < 2) {
        unslotted(forms[ref]);
        return;
    }
    // s78o: the first / last non-zero segment, as attack_plan takes them ([port] the port's paths may start with the
    // start point and its cell centre): a zero first segment no longer gives d0 = (0, 0) and the rear-most / left-to-right
    // ring order by id alone (crossed slots); no non-zero segment -> unslotted below
    const V2 d0 = first_dir(path);
    const V2 d1 = last_dir(path);
    if (!(length_sq(d1) > 0.0f)) {
        unslotted(forms[ref]);
        return;
    }
    const V2 base = path[0];
    std::stable_sort(l.begin(), l.end(), [&](uint32_t x, uint32_t y) {
        const float px = dot(forms[x].centroid - base, d0), py = dot(forms[y].centroid - base, d0);
        if (px != py) return px < py;
        return units_[idx[forms[x].members[0]]].d.id < units_[idx[forms[y].members[0]]].d.id;
    });
    std::vector<RingForm> rings;
    rings.reserve(l.size());
    for (const uint32_t i : l) {
        const LandForm& f = forms[i];
        V2 axis = normalize_retail(c - f.centroid);
        if (!(length_sq(axis) > 0.0f)) axis = d1;
        float x0 = 0.0f, x1 = 0.0f, y0 = 0.0f, y1 = 0.0f;
        formation_box(idx, f, axis, x0, x1, y0, y1);
        RingForm rf;
        rf.index = i;
        rf.id = units_[idx[f.members[0]]].d.id;
        rf.centroid = f.centroid;
        rf.hx = 0.5f * (x1 - x0);
        rf.hy = 0.5f * (y1 - y0);
        rings.push_back(rf);
    }
    const V2 u = d1 * -1.0f;
    const float r_t = std::sqrt(order.attack.t_hx * order.attack.t_hx + order.attack.t_hy * order.attack.t_hy);
    const SlotTestFn test = [&](const RingForm& rf, V2 p) { return arc_slot_test(order, idx, forms[rf.index], rf.hx, rf.hy, p); };
    for (const float f : attack_arc_tries(cfg_.constants.base_land_targeting_arc_angle_coefficient)) {
        if (!ring_layout(rings, c, u, d0, r, f, r_t, test, false)) continue;
        if (!ring_layout(rings, c, u, d0, r, f, r_t, test, true)) break;  // (the same tests: never)
        for (const RingForm& rf : rings) {
            for (const uint32_t m : forms[rf.index].members) {
                Unit& x = units_[idx[m]];
                x.atk_theta = rf.theta;
                x.atk_rho = rf.rho;
            }
            ++stats_.attack_slotted;
        }
        return;
    }
    unslotted(forms[ref]);
}

// #649 (#482 slice 2): 0x417520's speed fit (the type-2 branch, after the request fill 0x59d120; read 2026-11-26, [H]
// structure and constants). With the start at least 40 from the goal (3-D [port] 2-D), the request speed v (from the
// formation speed F +0x20c) is fitted until a pass changes it by at most 0.001:
// - R = v / (0.017453292 x the type's turn rate) (0x372560: +0x38c x the difficulty factor [port] loco_turn_rate);
// - not a TEAM lead (behaviour 0x16 absent; [L] the block byte +0x5c unset): the start S is the lead's position, moved on
//   along its heading by |speed^2 - v^2| / 2a when it is slower than v (a = the locomotor's vf +0x2d8, accel). The goal
//   inside either turn circle (S +- R x the left normal), or behind (heading . (goal - S) < -0.001) and nearer than 2R:
//   v' = v x clamp(|goal - S| x 0.9 / 2R, 0.1, 1), at least 0.1 x the first v;
// - a > 0: with d = |goal - the lead| (the lead's own position) and d < v^2 / a + R, v'' = v x 0.9^k for the least k with
//   d >= R(v'') + v''^2 / a, or the first step below 0.1 x v; v' = min(v', v'').
// Branch 2 may end one x0.9 step below 0.1 x v (retail's break keeps that step), so the fit can fall under 0.1 x cruise.
// [port] at most 256 passes (retail loops until it settles; each pass lowers v by >= 0.001, so a real type settles long
// before: parity tier 1, the same request speed). [L] not modelled: the block byte +0x5c (R x 3, the block's
// +0x44 in the request), +0x5d (the request's own speed instead of F +0x20c) and the +0x54 speed fallback when nothing fits.
float speed_fit(const SpeedFit& in) {
    constexpr float kRad = kDegToRad;
    const float v0 = in.cruise;
    // [port] a cruise or turn rate <= 0 gets no fit (retail's R = v / 0 is infinite there; no type reaches it)
    if (!(v0 > 0.0f) || !(in.turn_rate > 0.0f) || distance(in.pos, in.goal) < 40.0f) return v0;
    const V2 fwd = dir_from_deg(in.yaw_deg);  // dmath::sincos (docs/SIMULATION.md: no CRT trig in sim code)
    const V2 left{-fwd.y, fwd.x};
    float v = v0;
    for (int pass = 0; pass < 256; ++pass) {
        float r = v / (kRad * in.turn_rate);
        const float room = in.facing ? 3.0f : 1.0f;
        float s = v;
        if (!in.team && !in.facing) {
            V2 st = in.pos;
            if (in.speed < v && in.accel > 0.0f) st = st + fwd * (std::fabs(in.speed * in.speed - v * v) / (in.accel * 2.0f));
            const float d1 = distance(in.goal, st + left * r);
            const float d2 = distance(in.goal, st - left * r);
            const V2 to = in.goal - st;
            const float dist = length(to);
            const bool behind = dot(fwd, to) < -0.001f && dist < r * 2.0f;
            if (d1 < r || d2 < r || behind) {
                const float f = std::max(0.1f, dist * 0.9f / (r * 2.0f));
                if (f * v <= v) s = f * v;
                s = std::max(s, v0 * 0.1f);
            }
        }
        if (in.accel > 0.0f) {
            const float d = distance(in.pos, in.goal);
            float w = v;
            if (d < v * v / in.accel + r * room) {
                do {
                    w *= 0.9f;
                    if (w < v * 0.1f) break;
                    r = w / (kRad * in.turn_rate);
                } while (d < r * room + w * w / in.accel);
            }
            s = std::min(s, w);
        }
        if (std::fabs(s - v) <= 0.001f) break;
        v = s;
    }
    return v;
}

// #648 (#482 slice 1): 0x417520's type-2 branch (formation type 2, reason >= 2 [H], read 2026-11-24 / 26), the goal part:
// - T = the top block, the order's object block; its goal G (0x5833e0: the object's goal point, staged by 0x40e260 when the
//   formation has more than one member: LandAttack::g);
// - land mode (the mode manager's vf +0xe0 == 1) and an object block: P = G + unit(object - lead) x 0x373b30(T's type)
//   [H]; 0x373b30 = Scale_Factor (+0x658) x the type's radius override (+0x16b8, else +0x16f0) or else the model box's
//   larger half extent (0x373b50 [H]); [M] the port takes the target's footprint half extents (LandAttack::t_hx / t_hy,
//   0x396850), the larger one;
// - the members' goal F +0x200 = 0x583150(P) [H]: P clamped to the map box (x, y; z to +-5000) [port: the land air box,
//   the map's playable box, which may be tighter than retail's map-object box; the port's goals are 2-D];
// - every member re-plans on the land air path (need_path: plan_space_path on air_). Members kept by a re-path keep theirs.
// [L] not modelled: the block flag 0x10 skip (T +0x48 bit 4), the non-object (0x59caa0) branch (a land attack order
// always tops an object block), the goal height (type
// +0x16dc), the retry ladder (#650: the §2.4 chain) and the request byte +0x284. The speed fit (#649): speed_fit.
void MovementSystem::air_formation_goal(const MoveOrder& order, const std::vector<uint32_t>& idx, const LandForm& f,
                                        const std::vector<uint8_t>& kept) {
    const Unit& lead = units_[idx[f.members[0]]];
    const V2 d = order.attack.c - lead.m.pos;
    const float len = std::sqrt(length_sq(d));
    V2 p = order.attack.g;
    if (len > 0.0f) {
        const float r = std::max(order.attack.t_hx, order.attack.t_hy);
        p = p + d * (r / len);
    }
    if (air_.has_box()) {
        const V2 lo = air_.box_min(), hi = air_.box_max();
        p = {std::clamp(p.x, lo.x, hi.x), std::clamp(p.y, lo.y, hi.y)};
    }
    ++stats_.air_formation_goals;
    // #649: the speed fit of the request, from the lead toward P at the formation's plan speed
    SpeedFit in;
    in.pos = lead.m.pos;
    in.goal = p;
    in.yaw_deg = lead.m.yaw;
    in.speed = lead.m.speed;
    in.cruise = air_plan_speed(lead);  // [port] F +0x20c as the plan request takes it (capped by the lead's own max speed)
    in.turn_rate = loco_turn_rate(lead);
    in.accel = lead.lp.accel;
    in.team = lead.d.team_container;
    const float fit = speed_fit(in);
    const float cap = fit < in.cruise ? fit : 3.0e38f;
    if (fit < in.cruise) ++stats_.air_speed_fits;
    for (const uint32_t m : f.members) {
        Unit& x = units_[idx[m]];
        if (m < kept.size() && kept[m]) continue;
        x.air_fit = cap;
        x.goal = p;
        x.self_goal = p;
        x.has_goal = true;
        x.need_path = true;
        x.arrived = false;
        x.failed = false;
        x.forced = false;
    }
}

// one formation's attack plan (§4.3.2 items 6 - 7; 0x41c1a0 -> 0x417520 -> 0x40eb90 / 0x410e90), run at the
// order ([port] retail plans at the formation update that follows). Non-guard with the fire hook set and every member
// able to fire from where it stands (0x40edd0): the members stop as halt() stops them (End Move braking, the path stack
// cleared), arrived, the slot kept; no path. Else the path to G (attack_path; failure: the members are stopped and
// failed, the block kept); with a slot (the lead's rho > 0) the slot leg Q' = G + q rot(-v, theta) (v = the first path's
// last segment, q = slot_leg_reach toward G + rho rot(-v, theta)) is taken when a path start -> Q' succeeds and its first
// segment points the same way as the first path's (dot > 0): start -> ... -> Q' -> G. The fire trim (trim gate and hook
// set) cuts the path to fire_trim's keep length (cut_points); each member's goal is its slot point at arc length keep
// on the uncut path (trim_point, extended, no cell snap): the point the trim tested, also at keep 0 (the path cut to its
// first node, "the formation can fire from where it stands": every member keeps its own slot around the start). [port] the members then plan singly to those goals in plan_land (no shared
// formation path). An air lead keeps the plain move the slot loop gave at the order; #648: its type-2 goal at a
// re-plan, behind the flag (air_formation_goal).
// s78n t26 review round 3: no item-6 stop when T is unseen (LandAttack::unseen: 0x40edd0's fog / stealth terms, FIGHTER_FLYING
// §4.11 E [H]); the members a re-path keeps (G 5, `kept`) get no goal and are not stopped by a failed plan.
bool MovementSystem::attack_plan(const MoveOrder& order, const std::vector<uint32_t>& idx, const LandForm& f, uint32_t frame,
                                 const std::vector<uint8_t>& kept, std::span<const FormationMember> mem, std::span<const Unit> snap) {
    const Unit& lead = units_[idx[f.members[0]]];
    // #89 [H]: an air lead's locomotor gives formation type 2 (FLYING_LOCOMOTOR vf +0x238 = 0x18cec0 returns 2; Walk's
    // 0x18ceb0 returns 1; 0x43c1b0 stores it as the type). 0x417520's land branch and 0x41c1a0's item-6 stop are type 1
    // only, and the type-2 branch returns 0 at the order. #648: its goal at the later updates, behind the flag.
    if (is_air(lead)) {
        if (cfg_.air_formation_approach && order.attack.replan && order.attack.target >= 0) air_formation_goal(order, idx, f, kept);
        return false;
    }
    const ObjectId target = order.attack.target;
    const bool guard = order.attack.guard;
    std::vector<ObjectId> ids;
    for (const uint32_t m : f.members) ids.push_back(units_[idx[m]].d.id);
    if (eng_->has_fire_test() && !guard && !order.attack.unseen) {
        bool all = true;
        for (const uint32_t m : f.members) {
            const Unit& x = units_[idx[m]];
            if (!eng_->can_fire_from(x.d.id, x.m.pos.x, x.m.pos.y, target, false, order.attack.c.x, order.attack.c.y,
                                     order.attack.cz)) {
                all = false;
                break;
            }
        }
        if (all) {
            halt(ids, frame);
            for (const uint32_t m : f.members) {
                Unit& x = units_[idx[m]];
                x.has_goal = false;
                x.need_path = false;
                x.arrived = true;
                x.failed = false;
            }
            ++stats_.attack_stops;
            return false;
        }
    }
    V2 g = order.attack.g;
    const V2 g_ordered = g;  // attack_path's zone re-validation 0x50f480 may replace it (then z = 0)
    std::vector<V2> path;
    float fz = 0.0f;  // the stored height of the path's last point (a slot leg's G)
    if (f.members.size() > 1) ++stats_.formation_paths;  // s78p
    if (!attack_path(lead, f.mask, f.centroid, g, path)) {
        if (f.members.size() > 1) {
            --stats_.formation_paths;
            ++stats_.formation_path_failures;
        }
        // the plan fails: no path is set. cmb2 t03 (BKR2 Q7 item 6 [H]): the movers are listed for the host, which keeps the
        // block and retries the plan once 2 x FPS < now - the failure frame (TacticalBattle::AttackBlock::retry).
        // mov2 t12 (BKR2 Q7 item 6 [H]): the members keep their current path stacks - each is restored to what it
        // was before this order's set-up (`snap`: goal, path, push record, start, facings, pending composition), keeping
        // only the new block's formation and attack-slot data. (Before t12: stopped and failed.)
        for (const uint32_t m : f.members) attack_failed_.push_back(units_[idx[m]].d.id);
        for (const uint32_t m : f.members) {
            if (kept[m] || m >= snap.size()) continue;
            Unit& x = units_[idx[m]];
            const Unit now = x;
            x = snap[m];
            x.atk_theta = now.atk_theta;
            x.atk_rho = now.atk_rho;
            x.atk_form = now.atk_form;
            x.atk_target = now.atk_target;
            x.form_id = now.form_id;
            x.form_slot = now.form_slot;
            x.form_rank = now.form_rank;
            x.form_first = now.form_first;
            x.coord_id = now.coord_id;
        }
        return true;
    }
    const uint32_t mask = f.mask;  // s78n t26 review round 2: the formation class 0x4779e0
    if (lead.atk_rho > 0.0f && path.size() >= 2) {
        const V2 v = literal_last_dir(path);  // cmb3 t03
        bool taken = false;
        if (length_sq(v) > 0.0f) {
            const float q = slot_leg_reach(grid_, regions_, g, g + rot(v * -1.0f, lead.atk_theta) * lead.atk_rho, mask);
            V2 qp;
            if (slot_leg_point(g, v, lead.atk_theta, q, qp)) {
                LandPathRequest rq;
                rq.start = path[0];
                rq.goal = qp;
                rq.mask = mask;
                rq.clearance_radius = lead.d.radius > kCellSize && !lead.d.team_container ? lead.d.radius : 0.0f;
                LandPathScratch sc;
                LandPath lp;
                find_land_path(grid_, regions_, rq, sc, lp);
                if (lp.ok && lp.points.size() >= 2 && dot(literal_first_dir(lp.points), literal_first_dir(path)) > 0.0f) {
                    path = std::move(lp.points);
                    path.push_back(g);
                    // bkm1 t06 (MOVEMENT §3.5.2 "waypoint z" item 3): G goes in with its xyz, Q' and the rest z = 0;
                    // G's z = the target's (C's) height ([port] the terrain height at a staged G); a G replaced by the
                    // zone re-validation has z = 0
                    fz = !(g == g_ordered) ? 0.0f : g == order.attack.c ? order.attack.cz : terrain(g);
                    taken = true;
                }
            }
        }
        ++(taken ? stats_.attack_legs : stats_.attack_leg_refused);
    }
    float b0 = 0.0f;  // the front row's slot depth (MOVEMENT §4.3.3 item 2: retail's front row is depth 0)
    for (const Slot& s : f.slots) b0 = std::min(b0, s.back);
    std::vector<V2> uncut;  // the path before the fire trim's cut (empty: no trim)
    float goal_s = 0.0f;
    if (order.attack.trim && eng_->has_fire_test()) {
        std::vector<TrimMember> tm;
        // s78o: a member without TARGETING (the host's LandAttackUnit::targeting) is not tested. bkm1 t02 (review):
        // each at its depth behind the front row (b0), as its lane end (set_lanes) - the point tested is where it stops
        for (const Slot& s : f.slots) {
            const LandAttackUnit* e = attack_entry(order, units_[idx[s.member]].d.id);
            tm.push_back({s.member, -(s.back - b0), s.lateral, e == nullptr || e->targeting});
        }
        const float total = path_length(path);
        // cmb1 t05 (BKR1 Q7 (a) [H]): 0x410e90's guard range is Land_Guard_Range (GC +0x11ec4); the trim starts at the path
        // length L for every block except a guard whose object has LAND_OBSTACLE: then the range is Land_Guard_Range +
        // 0x397780(T) and the start max(0, L - range)
        const bool obstacle = guard && order.attack.guard_obstacle;
        const float guard_range = cfg_.constants.land_guard_range + (obstacle ? order.attack.t_radius : 0.0f);
        const V2 c = order.attack.c;
        const float keep = fire_trim(path, tm, obstacle, guard_range, [&](const TrimMember& m, V2 p) {
            // guard (item 7): within the guard range of T (2-D) and the line of fire clear; else the fire test
            if (guard && distance(p, c) > guard_range) return false;
            return eng_->can_fire_from(units_[idx[m.member]].d.id, p.x, p.y, target, guard, g.x, g.y, order.attack.cz);  // to G
        });
        // the member goals are the slot points the trim tested: on the uncut path at arc length keep (at keep 0 the cut
        // path is its first node alone and has no direction; the uncut one extends backwards along its first segment)
        uncut = path;
        cut_points(path, keep);
        // the cut 0x54e780 interpolates z between the two waypoints it cuts between ([port] by the 2-D fraction);
        // a cut before the last segment leaves only z = 0 points
        if (fz != 0.0f) {
            const size_t n0 = uncut.size();
            if (path.size() < n0) {
                fz = 0.0f;
            } else if (n0 >= 2 && !(path.back() == uncut.back())) {
                const float l0 = distance(uncut[n0 - 2], uncut[n0 - 1]);
                fz = l0 > 0.0f ? fz * (distance(uncut[n0 - 2], path.back()) / l0) : 0.0f;
            }
        }
        goal_s = keep;
        ++stats_.attack_trims;
        if (!(keep > 0.0f)) ++stats_.attack_trims_first;
        stats_.attack_trim_sum += total - keep;
    }
    const std::vector<V2>& lay = uncut.empty() ? path : uncut;
    if (uncut.empty()) goal_s = path_length(path);
    for (const Slot& s : f.slots) {
        Unit& x = units_[idx[s.member]];
        if (is_air(x) || kept[s.member]) continue;
        V2 goal = path.back();
        trim_point(lay, goal_s, -(s.back - b0), s.lateral, true, goal);
        x.goal = goal;
        x.self_goal = goal;
        x.has_goal = true;
        x.need_path = true;
        x.arrived = false;
        x.failed = false;
        x.forced = false;
        x.self_arrive = false;
        x.facing = kNoFacing;
        x.final_facing = kNoFacing;
        x.lane.clear();
        if (x.d.locomotor != LocomotorKind::Default) x.sm.dest = goal;
    }
    // s78p (MOVEMENT §3.5.2 D / G): the members of a formation of 2+ follow their lanes on the formation path (the slot
    // leg's and the fire trim's cut path), each ending at its slot point above ([port] the members planned singly before)
    if (f.members.size() > 1 && path.size() >= 2) set_lanes(idx, f, path, kept, mem, fz);
    return false;
}

void MovementSystem::set_lanes(const std::vector<uint32_t>& idx, const LandForm& f, std::span<const V2> fpath,
                               const std::vector<uint8_t>& kept, std::span<const FormationMember> mem, float fz, float facing_deg) {
    const float d = path_length_3d(fpath, 0.0f, fz);
    // The corridor squeeze 0x412210 of the formation on its path (land formations: type 1, the clearance probe [M]): W = 2 x
    // the layout's half-width +0x254 (x 20), D = the slots' depth in cells ([port] for 2 x +0x250 / 20), the formation's
    // class. Each narrower width-table entry gets its own pack (F +0xe0[k]): the layout again with half the entry's width
    // ([port] along the path's first direction, as the full pack) - fewer members per row, so a narrow stretch is walked in
    // more columns of single file instead of side by side.
    const float hw = formation_half_width(mem, f.members, cfg_.constants);
    float b0 = 0.0f, b1 = 0.0f;
    for (const Slot& s : f.slots) {
        b0 = std::min(b0, s.back);
        b1 = std::max(b1, s.back);
    }
    CorridorParams cp;
    cp.width = 2.0f * hw * kCellSize;
    cp.depth_cells = (b1 - b0) / kCellSize + 1.0f;
    cp.type = kCorridorProbe;
    cp.mask = f.mask;
    const CorridorSqueeze sq = squeeze_corridor(grid_, fpath, cp);
    V2 fwd0 = lane_dir(fpath, 0);
    if (length_sq(fwd0) == 0.0f) fwd0 = f.fwd;
    // mcx4 t11 (MCX4_T11_T12_RE_ANSWERS §B4, 0x411980 from the layout 0x40eb90): the final-facing rotation of the slots,
    // with the formation speed 0x41b2a0 = the slowest member's max speed
    float vmin = -1.0f;
    for (const Slot& s : f.slots) {
        const float v = units_[idx[s.member]].lp.max_speed;
        if (vmin == -1.0f || v < vmin) vmin = v;
    }
    const FinalFacing ff = final_formation_facing(fpath, facing_deg, hw, vmin, cfg_.constants);
    // packs[e][n]: slot n's member's offset (+ = left) in entry e's pack
    std::vector<std::vector<float>> packs(sq.table.size());
    for (size_t e = 1; e < sq.table.size(); ++e) {
        const std::vector<Slot> narrow =
            layout_formation(mem, f.members, fwd0, cfg_.constants, RankKey::AttackRange, 0.5f * sq.table[e]);
        packs[e].assign(f.slots.size(), 0.0f);
        for (size_t n = 0; n < f.slots.size(); ++n)
            for (const Slot& q : narrow)
                if (q.member == f.slots[n].member) packs[e][n] = -q.lateral;
    }
    for (size_t n = 0; n < f.slots.size(); ++n) {
        const Slot& s = f.slots[n];
        Unit& x = units_[idx[s.member]];
        if (is_air(x) || x.forced || !x.has_goal || (s.member < kept.size() && kept[s.member])) continue;
        MemberSlot ms;
        ms.left = -s.lateral;
        ms.shift = sq.shift;
        ms.entry = sq.entry;
        ms.entry_left.assign(packs.size(), 0.0f);
        for (size_t e = 1; e < packs.size(); ++e) ms.entry_left[e] = packs[e][n];
        if (ff.on()) {  // the slot offset (depth, lateral) turns by r(s)
            ms.depth = -(s.back - b0);
            ms.rot_full = ff.full;
            ms.rot_start = ff.start;
            ms.rot_rate = ff.rate;
        }
        // bkm1 t02 (MOVEMENT §4.3.3 item 2): the depth behind the front row (retail's front row is depth 0, the
        // port's layout centres its rows). mov2 t01 (§4.3.3 items 1 - 3 [H]): the member walks a copy of the formation path,
        // steered to its slot lateral, its end lines moved by +0x68; it stops at lane_end
        const LaneShape sh = ms.shape();
        ms.end_shift = lane_end_shift(fpath, sh, s.back - b0);
        ms.stop = lane_end(fpath, sh, s.back - b0);
        x.goal = ms.stop;  // its stop point (MOVEMENT §4.3.3; an attack member: around the cut end)
        x.lane.assign(fpath.begin(), fpath.end());
        x.mslot = std::move(ms);
        x.slot_on = false;  // the plan takes the path
        x.lane_d = d;
        x.lane_z = fz;  // [port] G's stored height (a slot-leg path) stays on the copy's last point
        x.self_goal = x.goal;
        if (x.d.locomotor != LocomotorKind::Default) x.sm.dest = x.goal;
        ++stats_.lanes_set;
    }
}

}  // namespace alamo::tactical::movement
