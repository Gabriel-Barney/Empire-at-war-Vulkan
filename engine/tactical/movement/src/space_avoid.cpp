// Space avoidance tree and precise model test (legacy docs/re/SPACE_AVOIDANCE.md). See space_avoid.hpp.
#include "alamo/tactical/movement/space_avoid.hpp"

#include <algorithm>
#include <cmath>
#include <mutex>

#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#define ALAMO_AVOID_RAY_SSE2 1
#endif

namespace alamo::tactical::movement {

namespace {
float avoid_dot(F3 a, F3 b) { return (a.x * b.x + a.y * b.y) + a.z * b.z; }
F3 avoid_cross(F3 a, F3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
float avoid_axis(F3 v, int32_t i) { return i == 0 ? v.x : (i == 1 ? v.y : v.z); }
}  // namespace

void avoid_place(AvoidObstacle& o) {
    float fx = o.facing.x, fy = o.facing.y;
    const float len2 = fx * fx + fy * fy;
    if (!(len2 > 0.0f)) {
        fx = 1.0f;
        fy = 0.0f;
    } else {
        const float inv = 1.0f / std::sqrt(len2);
        fx = fx * inv;
        fy = fy * inv;
    }
    o.facing = {fx, fy};
    if (!o.model) {  // §3.1 case 2: [P, P + 0.1]
        const F3 q{o.pos.x + 0.1f, o.pos.y + 0.1f, o.pos.z + 0.1f};
        o.box_c = {(q.x + o.pos.x) * 0.5f, (q.y + o.pos.y) * 0.5f, (q.z + o.pos.z) * 0.5f};
        o.box_h = {std::fabs(q.x - o.pos.x) * 0.5f, std::fabs(q.y - o.pos.y) * 0.5f, std::fabs(q.z - o.pos.z) * 0.5f};
        return;
    }
    // §3.1 case 3: centre_i = M_i0 c.x + M_i1 c.y + M_i2 c.z + M_i3, half_i = |M_i0 h.x| + |M_i1 h.y| + |M_i2 h.z|.
    const float s = o.scale;
    const float m[3][3] = {{-fy * s, -fx * s, 0.0f}, {fx * s, -fy * s, 0.0f}, {0.0f, 0.0f, s}};
    const F3 c = o.model->bound_c, h = o.model->bound_h;
    const float p[3] = {o.pos.x, o.pos.y, o.pos.z};
    float bc[3], bh[3];
    for (int32_t i = 0; i < 3; ++i) {
        bc[i] = ((m[i][0] * c.x + m[i][1] * c.y) + m[i][2] * c.z) + p[i];
        bh[i] = (std::fabs(m[i][0] * h.x) + std::fabs(m[i][1] * h.y)) + std::fabs(m[i][2] * h.z);
    }
    o.box_c = {bc[0], bc[1], bc[2]};
    o.box_h = {bh[0], bh[1], bh[2]};
}

F3 avoid_to_world(const AvoidObstacle& o, F3 m) {
    const float s = o.scale, fx = o.facing.x, fy = o.facing.y;
    return {(-fy * s) * m.x + (-fx * s) * m.y + o.pos.x, (fx * s) * m.x + (-fy * s) * m.y + o.pos.y, s * m.z + o.pos.z};
}

F3 avoid_to_model(const AvoidObstacle& o, F3 w) {
    const float s = o.scale, fx = o.facing.x, fy = o.facing.y;
    const F3 d{w.x - o.pos.x, w.y - o.pos.y, w.z - o.pos.z};
    return {(-fy * d.x + fx * d.y) / s, (-fx * d.x - fy * d.y) / s, d.z / s};
}

namespace {
// 0x20c850 with the fraction: see avoid_segment_box; `t_out` = the hit fraction (0 for a start inside).
bool segment_box_t(F3 o, F3 d, F3 lo, F3 hi, float t_best, bool& inside, float& t_out) {
    if (o.x >= lo.x && o.x <= hi.x && o.y >= lo.y && o.y <= hi.y && o.z >= lo.z && o.z <= hi.z) {
        inside = true;
        t_out = 0.0f;
        return true;
    }
    float t = -1.0f;
    int32_t axis = -1;
    for (int32_t i = 0; i < 3; ++i) {
        const float oi = avoid_axis(o, i), di = avoid_axis(d, i), l = avoid_axis(lo, i), hh = avoid_axis(hi, i);
        float ti = -1.0f;
        if (di != 0.0f) {
            if (oi < l) ti = (l - oi) / di;
            else if (oi > hh) ti = (hh - oi) / di;
        }
        if (axis < 0 || ti > t) {  // the largest t, first maximum
            t = ti;
            axis = i;
        }
    }
    if (t < 0.0f) return false;
    for (int32_t i = 0; i < 3; ++i) {
        if (i == axis) continue;
        const float q = avoid_axis(o, i) + avoid_axis(d, i) * t;
        if (q < avoid_axis(lo, i) || q > avoid_axis(hi, i)) return false;
    }
    t_out = t;
    return t < t_best;
}

// 0x20c410 with the fraction: see avoid_segment_triangle.
bool segment_triangle_t(F3 o, F3 d, F3 a, F3 b, F3 c, float t_best, float& t_out) {
    const F3 e1 = f3_sub(b, a), e2 = f3_sub(c, a);
    const F3 pv = avoid_cross(d, e2);
    const float det = avoid_dot(e1, pv);
    if (!(std::fabs(det) >= 1e-4f)) return false;
    const float inv = 1.0f / det;
    const F3 tv = f3_sub(o, a);
    const float u = avoid_dot(tv, pv) * inv;
    if (u < 0.0f || u > 1.0f) return false;
    const F3 qv = avoid_cross(tv, e1);
    const float v = avoid_dot(d, qv) * inv;
    if (v < 0.0f || u + v > 1.0f) return false;
    const float t = avoid_dot(e2, qv) * inv;
    if (!(t > 0.0f && t < t_best)) return false;
    t_out = t;
    return true;
}
}  // namespace

struct AvoidModel::Mesh::LazyIndex {
    std::once_flag bvh_once;
    std::once_flag ray_once;
    std::vector<AvoidModel::Mesh::Node> nodes;
    std::vector<uint32_t> order;
    std::vector<float> ray_blocks;
};

namespace {
// #111 triangle index (AvoidModel::Mesh::nodes). Leaves hold at most kLeafTris triangles; a mesh of no more is not indexed.
constexpr uint32_t kLeafTris = 8;

struct IndexTri {
    F3 lo, hi, c;  // box and centre of the triangle
    uint32_t tri;  // its number in Mesh::tris / 3
};

// limit: guard the index traversal's stack (a median split is at most ~32 levels deep; deeper: the plain loop)
constexpr uint32_t kMaxTraversalStack = 128;

// Node `node` over tris[b, e): its box; a leaf when few enough (or every centre equal), else split at the median centre
// along the longest centre extent (ties by triangle number, so the build is deterministic).
void build_node(std::vector<AvoidModel::Mesh::Node>& nodes, std::vector<uint32_t>& order, std::vector<IndexTri>& t,
                uint32_t node, uint32_t b, uint32_t e) {
    F3 lo = t[b].lo, hi = t[b].hi, clo = t[b].c, chi = t[b].c;
    for (uint32_t i = b + 1; i < e; ++i) {
        lo = {std::min(lo.x, t[i].lo.x), std::min(lo.y, t[i].lo.y), std::min(lo.z, t[i].lo.z)};
        hi = {std::max(hi.x, t[i].hi.x), std::max(hi.y, t[i].hi.y), std::max(hi.z, t[i].hi.z)};
        clo = {std::min(clo.x, t[i].c.x), std::min(clo.y, t[i].c.y), std::min(clo.z, t[i].c.z)};
        chi = {std::max(chi.x, t[i].c.x), std::max(chi.y, t[i].c.y), std::max(chi.z, t[i].c.z)};
    }
    nodes[node].lo = lo;
    nodes[node].hi = hi;
    const F3 ext{chi.x - clo.x, chi.y - clo.y, chi.z - clo.z};
    const int32_t axis = ext.x >= ext.y && ext.x >= ext.z ? 0 : (ext.y >= ext.z ? 1 : 2);
    if (e - b <= kLeafTris || !(avoid_axis(ext, axis) > 0.0f)) {
        nodes[node].first = static_cast<uint32_t>(order.size());
        nodes[node].count = e - b;
        for (uint32_t i = b; i < e; ++i) order.push_back(t[i].tri);
        return;
    }
    const uint32_t mid = b + (e - b) / 2;
    std::nth_element(t.begin() + b, t.begin() + mid, t.begin() + e, [axis](const IndexTri& x, const IndexTri& y) {
        const float cx = avoid_axis(x.c, axis), cy = avoid_axis(y.c, axis);
        return cx < cy || (cx == cy && x.tri < y.tri);
    });
    const auto child = static_cast<uint32_t>(nodes.size());
    nodes.resize(nodes.size() + 2);  // indices only from here: the resize moves the nodes
    nodes[node].first = child;
    nodes[node].count = 0;
    build_node(nodes, order, t, child, b, mid);
    build_node(nodes, order, t, child + 1, mid, e);
}

void build_mesh_bvh(const std::vector<F3>& tris, std::vector<AvoidModel::Mesh::Node>& nodes, std::vector<uint32_t>& order) {
    nodes.clear();
    order.clear();
    const auto count = static_cast<uint32_t>(tris.size() / 3);
    if (count <= kLeafTris) return;
    std::vector<IndexTri> t(count);
    for (uint32_t i = 0; i < count; ++i) {
        const F3 a = tris[3 * i], b = tris[3 * i + 1], c = tris[3 * i + 2];
        t[i].lo = {std::min({a.x, b.x, c.x}), std::min({a.y, b.y, c.y}), std::min({a.z, b.z, c.z})};
        t[i].hi = {std::max({a.x, b.x, c.x}), std::max({a.y, b.y, c.y}), std::max({a.z, b.z, c.z})};
        t[i].c = {(t[i].lo.x + t[i].hi.x) * 0.5f, (t[i].lo.y + t[i].hi.y) * 0.5f, (t[i].lo.z + t[i].hi.z) * 0.5f};
        t[i].tri = i;
    }
    order.reserve(count);
    nodes.resize(1);
    build_node(nodes, order, t, 0, 0, count);
}

void build_mesh_ray_blocks(const std::vector<F3>& tris, std::vector<float>& ray_blocks) {
    const auto count = static_cast<uint32_t>(tris.size() / 3);
    ray_blocks.assign(static_cast<size_t>((count + 3) / 4) * 36, 0.0f);
    for (uint32_t i = 0; i < count; ++i) {
        const F3 a = tris[3 * i], e1 = f3_sub(tris[3 * i + 1], a), e2 = f3_sub(tris[3 * i + 2], a);
        float* blk = ray_blocks.data() + static_cast<size_t>(i / 4) * 36 + (i % 4);
        const float v[9] = {a.x, a.y, a.z, e1.x, e1.y, e1.z, e2.x, e2.y, e2.z};
        for (int k = 0; k < 9; ++k) blk[4 * k] = v[k];
    }
}

// Whether the segment o + t d, t in [0, 1], can meet [lo, hi] grown by `margin` on every side (slab test in double). A
// triangle the exact test hits has its hit point on the segment and, up to the test's float rounding, inside its own
// box: the margin covers that rounding with a wide factor. The one exception is a segment lying (to rounding) in a
// triangle's plane, where det, u, v and t are all rounding noise and the exact test can report a "hit" away from the
// triangle; such a numerical hit may be culled. It needs the segment's direction and position both within float
// noise of the plane; none showed in the comparison test or in the measured runs (CRC logs unchanged).
bool segment_may_touch(F3 o, F3 d, F3 lo, F3 hi, double margin) {
    double t0 = 0.0, t1 = 1.0;
    for (int32_t a = 0; a < 3; ++a) {
        const double oa = avoid_axis(o, a), da = avoid_axis(d, a);
        const double l = static_cast<double>(avoid_axis(lo, a)) - margin, h = static_cast<double>(avoid_axis(hi, a)) + margin;
        if (da == 0.0) {
            if (oa < l || oa > h) return false;
            continue;
        }
        double ta = (l - oa) / da, tb = (h - oa) / da;
        if (ta > tb) std::swap(ta, tb);
        t0 = std::max(t0, ta);
        t1 = std::min(t1, tb);
        if (t0 > t1) return false;
    }
    return true;
}

// Calls visit(i) for the triangles of `mesh` (number i: points tris[3i .. 3i + 2]) that the segment o -> o + d may hit,
// stopping when visit returns true (then true). No index: every triangle in order.
template <class Visit>
bool visit_triangles(const AvoidModel::Mesh& mesh, F3 o, F3 d, Visit&& visit) {
    const std::vector<AvoidModel::Mesh::Node>* nodes_ptr = &mesh.nodes;
    const std::vector<uint32_t>* order_ptr = &mesh.order;
    if (mesh.nodes.empty() && mesh.lazy) {
        AvoidModel::Mesh::LazyIndex& lz = *mesh.lazy;
        std::call_once(lz.bvh_once, [&] { build_mesh_bvh(mesh.tris, lz.nodes, lz.order); });
        nodes_ptr = &lz.nodes;
        order_ptr = &lz.order;
    }
    const auto& nodes = *nodes_ptr;
    const auto& order = *order_ptr;
    if (nodes.empty()) {
        for (size_t i = 0; i + 2 < mesh.tris.size(); i += 3)
            if (visit(static_cast<uint32_t>(i / 3))) return true;
        return false;
    }
    const auto mag = [](F3 v) { return std::max(std::fabs(v.x), std::max(std::fabs(v.y), std::fabs(v.z))); };
    const F3 root_ext{nodes[0].hi.x - nodes[0].lo.x, nodes[0].hi.y - nodes[0].lo.y,
                      nodes[0].hi.z - nodes[0].lo.z};
    const double margin = 1e-4 * (static_cast<double>(mag(o)) + mag(d) + mag(root_ext) + mag(nodes[0].lo)) + 1e-3;
    uint32_t stack[kMaxTraversalStack];
    uint32_t top = 0;
    stack[top++] = 0;
    while (top > 0) {
        const AvoidModel::Mesh::Node& n = nodes[stack[--top]];
        if (!segment_may_touch(o, d, n.lo, n.hi, margin)) continue;
        if (n.count > 0) {
            for (uint32_t k = n.first; k < n.first + n.count; ++k)
                if (visit(order[k])) return true;
            continue;
        }
        if (top > kMaxTraversalStack - 2) {  // never for a median split: every triangle of the mesh (a superset)
            for (size_t i = 0; i + 2 < mesh.tris.size(); i += 3)
                if (visit(static_cast<uint32_t>(i / 3))) return true;
            return false;
        }
        stack[top++] = n.first + 1;
        stack[top++] = n.first;
    }
    return false;
}
}  // namespace

void avoid_build_index(AvoidModel& model) {
    for (AvoidModel::Mesh& m : model.meshes) {
        m.lazy.reset();
        build_mesh_ray_blocks(m.tris, m.ray_blocks);
        build_mesh_bvh(m.tris, m.nodes, m.order);
    }
}

void avoid_enable_lazy_index(AvoidModel& model) {
    for (AvoidModel::Mesh& m : model.meshes) {
        m.nodes.clear();
        m.order.clear();
        m.ray_blocks.clear();
        m.lazy = std::make_shared<AvoidModel::Mesh::LazyIndex>();
    }
}

bool avoid_segment_box(F3 o, F3 d, F3 lo, F3 hi, float t_best, bool& inside) {
    float t = 0.0f;
    return segment_box_t(o, d, lo, hi, t_best, inside, t);
}

bool avoid_segment_triangle(F3 o, F3 d, F3 a, F3 b, F3 c, float t_best) {
    float t = 0.0f;
    return segment_triangle_t(o, d, a, b, c, t_best, t);
}

bool avoid_precise(const AvoidObstacle& o, F3 a, F3 b, bool& inside) {
    if (!o.model) return false;
    const AvoidModel& m = *o.model;
    const F3 ma = avoid_to_model(o, a), mb = avoid_to_model(o, b);
    const F3 d = f3_sub(mb, ma);
    if (m.has_collision_box) {  // §5.3: the box path only (the collide switch is not consulted)
        const F3 lo = f3_sub(m.cbox_c, m.cbox_h), hi = f3_add(m.cbox_c, m.cbox_h);
        return avoid_segment_box(ma, d, lo, hi, 1.0f, inside);
    }
    if (!o.collide) return false;  // §5.5
    for (const AvoidModel::Mesh& mesh : m.meshes) {  // ALO order; hits are ORed, any one decides the boolean
        if (mesh.shield && o.skip_shield) continue;
        bool private_inside = false;  // the broad phase's own record
        if (!avoid_segment_box(ma, d, mesh.lo, mesh.hi, 1.0f, private_inside)) continue;
        const std::vector<F3>& tr = mesh.tris;
        if (visit_triangles(mesh, ma, d, [&](uint32_t i) { return avoid_segment_triangle(ma, d, tr[3 * i], tr[3 * i + 1], tr[3 * i + 2], 1.0f); }))
            return true;
    }
    return false;
}

namespace {
constexpr int32_t kAvoidGridCells = 64;  // limit: dynamic cells per axis of the avoidance grid (cell size grows with the extent)
// the overlap test compares |c_q - c_l| with h_q + h_l in floats: boxes grown by this pass every member it can accept
float avoid_margin(float c, float h) { return 1.0f + (std::fabs(c) + std::fabs(h)) * 1.0e-4f; }
}  // namespace

void AvoidGrid::build(std::span<const AvoidObstacle> members) {
    start.clear();
    items.clear();
    nx = ny = 0;
    if (members.size() < 16) return;
    float lx = 0.0f, ly = 0.0f, hx = 0.0f, hy = 0.0f;
    for (size_t i = 0; i < members.size(); ++i) {
        const AvoidObstacle& o = members[i];
        if (!std::isfinite(o.box_c.x) || !std::isfinite(o.box_c.y) || !std::isfinite(o.box_h.x) || !std::isfinite(o.box_h.y)) return;
        const float mx = std::fabs(o.box_h.x) + avoid_margin(o.box_c.x, o.box_h.x), my = std::fabs(o.box_h.y) + avoid_margin(o.box_c.y, o.box_h.y);
        if (i == 0) {
            lx = o.box_c.x - mx, ly = o.box_c.y - my, hx = o.box_c.x + mx, hy = o.box_c.y + my;
        } else {
            lx = std::min(lx, o.box_c.x - mx), ly = std::min(ly, o.box_c.y - my);
            hx = std::max(hx, o.box_c.x + mx), hy = std::max(hy, o.box_c.y + my);
        }
    }
    const float cell = std::max(1.0f, std::max(hx - lx, hy - ly) / static_cast<float>(kAvoidGridCells));
    x0 = lx;
    y0 = ly;
    inv = 1.0f / cell;
    nx = std::clamp(static_cast<int32_t>((hx - lx) * inv) + 1, 1, kAvoidGridCells + 1);
    ny = std::clamp(static_cast<int32_t>((hy - ly) * inv) + 1, 1, kAvoidGridCells + 1);
    const auto cells = static_cast<size_t>(nx) * static_cast<size_t>(ny);
    auto span_of = [&](const AvoidObstacle& o, int32_t& cx0, int32_t& cy0, int32_t& cx1, int32_t& cy1) {
        const float mx = std::fabs(o.box_h.x) + avoid_margin(o.box_c.x, o.box_h.x), my = std::fabs(o.box_h.y) + avoid_margin(o.box_c.y, o.box_h.y);
        cx0 = std::clamp(static_cast<int32_t>(std::floor((o.box_c.x - mx - x0) * inv)), 0, nx - 1);
        cy0 = std::clamp(static_cast<int32_t>(std::floor((o.box_c.y - my - y0) * inv)), 0, ny - 1);
        cx1 = std::clamp(static_cast<int32_t>(std::floor((o.box_c.x + mx - x0) * inv)), 0, nx - 1);
        cy1 = std::clamp(static_cast<int32_t>(std::floor((o.box_c.y + my - y0) * inv)), 0, ny - 1);
    };
    start.assign(cells + 1, 0);
    for (const AvoidObstacle& o : members) {
        int32_t cx0 = 0, cy0 = 0, cx1 = 0, cy1 = 0;
        span_of(o, cx0, cy0, cx1, cy1);
        for (int32_t y = cy0; y <= cy1; ++y)
            for (int32_t x = cx0; x <= cx1; ++x) ++start[static_cast<size_t>(y) * static_cast<size_t>(nx) + static_cast<size_t>(x) + 1];
    }
    for (size_t c = 0; c < cells; ++c) start[c + 1] += start[c];
    items.assign(start[cells], 0);
    std::vector<uint32_t> at(start.begin(), start.end() - 1);
    for (size_t i = 0; i < members.size(); ++i) {
        int32_t cx0 = 0, cy0 = 0, cx1 = 0, cy1 = 0;
        span_of(members[i], cx0, cy0, cx1, cy1);
        for (int32_t y = cy0; y <= cy1; ++y)
            for (int32_t x = cx0; x <= cx1; ++x) items[at[static_cast<size_t>(y) * static_cast<size_t>(nx) + static_cast<size_t>(x)]++] = static_cast<uint32_t>(i);
    }
}

bool space_avoid(std::span<const AvoidObstacle> members, const AvoidGrid& grid, F3 centre, F3 half, F3 a, F3 b, F3& hit_pos) {
    if (!grid.on() || !std::isfinite(centre.x) || !std::isfinite(centre.y) || !std::isfinite(half.x) || !std::isfinite(half.y))
        return space_avoid(members, centre, half, a, b, hit_pos);
    const float mx = std::fabs(half.x) + avoid_margin(centre.x, half.x), my = std::fabs(half.y) + avoid_margin(centre.y, half.y);
    const int32_t cx0 = std::clamp(static_cast<int32_t>(std::floor((centre.x - mx - grid.x0) * grid.inv)), 0, grid.nx - 1);
    const int32_t cy0 = std::clamp(static_cast<int32_t>(std::floor((centre.y - my - grid.y0) * grid.inv)), 0, grid.ny - 1);
    const int32_t cx1 = std::clamp(static_cast<int32_t>(std::floor((centre.x + mx - grid.x0) * grid.inv)), 0, grid.nx - 1);
    const int32_t cy1 = std::clamp(static_cast<int32_t>(std::floor((centre.y + my - grid.y0) * grid.inv)), 0, grid.ny - 1);
    thread_local std::vector<uint32_t> cand;
    cand.clear();
    for (int32_t y = cy0; y <= cy1; ++y)
        for (int32_t x = cx0; x <= cx1; ++x) {
            const size_t c = static_cast<size_t>(y) * static_cast<size_t>(grid.nx) + static_cast<size_t>(x);
            cand.insert(cand.end(), grid.items.begin() + grid.start[c], grid.items.begin() + grid.start[c + 1]);
        }
    std::sort(cand.begin(), cand.end());
    cand.erase(std::unique(cand.begin(), cand.end()), cand.end());
    bool inside = false;  // hit-record byte 1: shared across candidates, never reset (§5.7)
    for (const uint32_t i : cand) {
        const AvoidObstacle& o = members[i];
        if (std::fabs(centre.x - o.box_c.x) > half.x + o.box_h.x || std::fabs(centre.y - o.box_c.y) > half.y + o.box_h.y ||
            std::fabs(centre.z - o.box_c.z) > half.z + o.box_h.z)
            continue;
        if (avoid_precise(o, a, b, inside) && !inside) {
            hit_pos = o.pos;
            return true;
        }
    }
    return false;
}

bool space_avoid(std::span<const AvoidObstacle> members, F3 centre, F3 half, F3 a, F3 b, F3& hit_pos) {
    bool inside = false;  // hit-record byte 1: shared across candidates, never reset (§5.7)
    for (const AvoidObstacle& o : members) {
        // §4 overlap (0x20bb60): disjoint iff |c_q - c_l| > h_q + h_l on some axis.
        if (std::fabs(centre.x - o.box_c.x) > half.x + o.box_h.x || std::fabs(centre.y - o.box_c.y) > half.y + o.box_h.y ||
            std::fabs(centre.z - o.box_c.z) > half.z + o.box_h.z)
            continue;
        if (avoid_precise(o, a, b, inside) && !inside) {
            hit_pos = o.pos;
            return true;
        }
    }
    return false;
}

bool avoid_precise_segment(const AvoidObstacle& o, F3 a, F3 b, uint32_t mask, uint32_t shield_mask, AvoidSegmentHit& hit) {
    if (!o.model) return false;
    const AvoidModel& m = *o.model;
    const F3 ma = avoid_to_model(o, a), mb = avoid_to_model(o, b);
    const F3 d = f3_sub(mb, ma);
    if (m.has_collision_box) {
        const F3 lo = f3_sub(m.cbox_c, m.cbox_h), hi = f3_add(m.cbox_c, m.cbox_h);
        bool inside = false;
        float t = 0.0f;
        if (!segment_box_t(ma, d, lo, hi, hit.t, inside, t)) return false;
        hit.t = t;
        hit.mesh = -1;
        return true;
    }
    if (!o.collide) return false;
    bool any = false;
    for (size_t k = 0; k < m.meshes.size(); ++k) {  // ALO order, one shared record: the nearest hit survives
        const AvoidModel::Mesh& mesh = m.meshes[k];
        const uint32_t mesh_mask = (mesh.shield && o.skip_shield) ? shield_mask : 1u;
        if ((mask & mesh_mask) == 0) continue;
        bool private_inside = false;
        float tb = 0.0f;
        if (!segment_box_t(ma, d, mesh.lo, mesh.hi, 1.0f, private_inside, tb)) continue;
        const std::vector<F3>& tr = mesh.tris;
        visit_triangles(mesh, ma, d, [&](uint32_t i) {  // the nearest t: no visiting order changes the minimum
            float t = 0.0f;
            if (segment_triangle_t(ma, d, tr[3 * i], tr[3 * i + 1], tr[3 * i + 2], hit.t, t)) {
                hit.t = t;
                hit.mesh = static_cast<int32_t>(k);
                any = true;
            }
            return false;
        });
    }
    return any;
}

#ifdef ALAMO_AVOID_RAY_SSE2
namespace {
// #109: segment_triangle_t(o, d, ..., t_best 1) for four triangles of Mesh::ray_blocks at once, true when any lane hits.
// Each lane is the scalar test's IEEE operations in its order (x64 scalar float code is SSE too; /fp:precise, no FMA), and
// the lane masks take the scalar comparisons as written, NaN included (a NaN u or v passes, a NaN det or t fails).
bool ray_any_blocks(const std::vector<float>& blocks, F3 o, F3 d) {
    const __m128 dx = _mm_set1_ps(d.x), dy = _mm_set1_ps(d.y), dz = _mm_set1_ps(d.z);
    const __m128 ox = _mm_set1_ps(o.x), oy = _mm_set1_ps(o.y), oz = _mm_set1_ps(o.z);
    const __m128 zero = _mm_setzero_ps(), one = _mm_set1_ps(1.0f), eps = _mm_set1_ps(1e-4f);
    const __m128 abs_mask = _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF));
    for (size_t b = 0; b + 36 <= blocks.size(); b += 36) {
        const float* p = blocks.data() + b;
        const __m128 ax = _mm_loadu_ps(p), ay = _mm_loadu_ps(p + 4), az = _mm_loadu_ps(p + 8);
        const __m128 e1x = _mm_loadu_ps(p + 12), e1y = _mm_loadu_ps(p + 16), e1z = _mm_loadu_ps(p + 20);
        const __m128 e2x = _mm_loadu_ps(p + 24), e2y = _mm_loadu_ps(p + 28), e2z = _mm_loadu_ps(p + 32);
        // pv = avoid_cross(d, e2)
        const __m128 pvx = _mm_sub_ps(_mm_mul_ps(dy, e2z), _mm_mul_ps(dz, e2y));
        const __m128 pvy = _mm_sub_ps(_mm_mul_ps(dz, e2x), _mm_mul_ps(dx, e2z));
        const __m128 pvz = _mm_sub_ps(_mm_mul_ps(dx, e2y), _mm_mul_ps(dy, e2x));
        // det = avoid_dot(e1, pv); !(fabs(det) >= 1e-4) fails
        const __m128 det = _mm_add_ps(_mm_add_ps(_mm_mul_ps(e1x, pvx), _mm_mul_ps(e1y, pvy)), _mm_mul_ps(e1z, pvz));
        __m128 ok = _mm_cmpge_ps(_mm_and_ps(det, abs_mask), eps);
        if (_mm_movemask_ps(ok) == 0) continue;
        const __m128 inv = _mm_div_ps(one, det);
        // tv = o - a; u = avoid_dot(tv, pv) * inv; u < 0 || u > 1 fails
        const __m128 tvx = _mm_sub_ps(ox, ax), tvy = _mm_sub_ps(oy, ay), tvz = _mm_sub_ps(oz, az);
        const __m128 u = _mm_mul_ps(_mm_add_ps(_mm_add_ps(_mm_mul_ps(tvx, pvx), _mm_mul_ps(tvy, pvy)), _mm_mul_ps(tvz, pvz)), inv);
        ok = _mm_andnot_ps(_mm_or_ps(_mm_cmplt_ps(u, zero), _mm_cmpgt_ps(u, one)), ok);
        if (_mm_movemask_ps(ok) == 0) continue;
        // qv = avoid_cross(tv, e1); v = avoid_dot(d, qv) * inv; v < 0 || u + v > 1 fails
        const __m128 qvx = _mm_sub_ps(_mm_mul_ps(tvy, e1z), _mm_mul_ps(tvz, e1y));
        const __m128 qvy = _mm_sub_ps(_mm_mul_ps(tvz, e1x), _mm_mul_ps(tvx, e1z));
        const __m128 qvz = _mm_sub_ps(_mm_mul_ps(tvx, e1y), _mm_mul_ps(tvy, e1x));
        const __m128 v = _mm_mul_ps(_mm_add_ps(_mm_add_ps(_mm_mul_ps(dx, qvx), _mm_mul_ps(dy, qvy)), _mm_mul_ps(dz, qvz)), inv);
        ok = _mm_andnot_ps(_mm_or_ps(_mm_cmplt_ps(v, zero), _mm_cmpgt_ps(_mm_add_ps(u, v), one)), ok);
        if (_mm_movemask_ps(ok) == 0) continue;
        // t = avoid_dot(e2, qv) * inv; !(t > 0 && t < 1) fails
        const __m128 t = _mm_mul_ps(_mm_add_ps(_mm_add_ps(_mm_mul_ps(e2x, qvx), _mm_mul_ps(e2y, qvy)), _mm_mul_ps(e2z, qvz)), inv);
        ok = _mm_and_ps(ok, _mm_and_ps(_mm_cmpgt_ps(t, zero), _mm_cmplt_ps(t, one)));
        if (_mm_movemask_ps(ok) != 0) return true;
    }
    return false;
}
}  // namespace
#endif

bool avoid_ray_any(const AvoidObstacle& o, F3 a, F3 b) {
    if (!o.model) return false;
    const F3 ma = avoid_to_model(o, a), mb = avoid_to_model(o, b);
    const F3 d = f3_sub(mb, ma);
    for (const AvoidModel::Mesh& mesh : o.model->meshes) {  // ORed: any hit decides
        if (!mesh.bone_visible || (mesh.shield && o.skip_shield)) continue;
        bool inside = false;
        float tb = 0.0f;
        if (!segment_box_t(ma, d, mesh.lo, mesh.hi, 1.0f, inside, tb)) continue;  // AABB pretest
        // not through the index: the stamper's vertical rays meet slanted vertical faces edge-on, where the exact test is
        // rounding noise (visit_triangles); this runs at map setup, not per tick
#ifdef ALAMO_AVOID_RAY_SSE2
        const std::vector<float>* rb = &mesh.ray_blocks;
        if (rb->empty() && mesh.lazy) {
            AvoidModel::Mesh::LazyIndex& lz = *mesh.lazy;
            std::call_once(lz.ray_once, [&] { build_mesh_ray_blocks(mesh.tris, lz.ray_blocks); });
            rb = &lz.ray_blocks;
        }
        if (!rb->empty() && rb->size() == (mesh.tris.size() / 3 + 3) / 4 * 36) {
            if (ray_any_blocks(*rb, ma, d)) return true;
            continue;
        }
#endif
        for (size_t i = 0; i + 2 < mesh.tris.size(); i += 3) {
            float t = 0.0f;
            if (segment_triangle_t(ma, d, mesh.tris[i], mesh.tris[i + 1], mesh.tris[i + 2], 1.0f, t)) return true;
        }
    }
    return false;
}

}  // namespace alamo::tactical::movement
