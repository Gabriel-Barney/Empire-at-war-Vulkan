#include "alamo/tactical/movement/space_path.hpp"
#include "alamo/core/sim_crc.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>

namespace alamo::tactical::movement {

namespace {

float seg_point_dist_sq(V2 a, V2 b, V2 c) {
    const V2 ab = b - a;
    const float l2 = length_sq(ab);
    float t = l2 > 0.0f ? dot(c - a, ab) / l2 : 0.0f;
    t = std::clamp(t, 0.0f, 1.0f);
    return length_sq(a + ab * t - c);
}

// min |d0 + v s|^2 over s in [0, du]
float min_dist_sq(V2 d0, V2 v, float du) {
    const float vv = length_sq(v);
    float s = 0.0f;
    if (vv > 0.0f && du > 0.0f) s = std::clamp(-dot(d0, v) / vv, 0.0f, du);
    return length_sq(d0 + v * s);
}

}  // namespace

// ---------------------------------------------------------------- occupancy
void SpaceOccupancy::set_box(V2 min_xy, V2 max_xy) {
    box_min_ = min_xy;
    box_max_ = max_xy;
    has_box_ = true;
}

void SpaceOccupancy::add_static(ObjectId id, V2 center, float radius, uint32_t bits) {
    index_.valid = false;
    put(statics_, id, Static{center, radius, bits});
}
bool SpaceOccupancy::remove_static(ObjectId id) {
    index_.valid = false;
    return erase(statics_, id);
}
bool SpaceOccupancy::has_static(ObjectId id) const { return find(statics_, id) != statics_.end(); }

bool SpaceOccupancy::rekey_static(ObjectId from, ObjectId to) {
    if (from == to || find(statics_, to) != statics_.end()) return false;
    const auto it = find(statics_, from);
    if (it == statics_.end()) return false;
    const Static s = it->second;
    index_.valid = false;
    statics_.erase(it);
    put(statics_, to, s);
    return true;
}

std::vector<ObjectId> SpaceOccupancy::static_ids() const {
    std::vector<ObjectId> out;
    out.reserve(statics_.size());
    for (const auto& kv : statics_) out.push_back(kv.first);
    return out;
}

bool SpaceOccupancy::static_entry(ObjectId id, V2& center, float& radius, uint32_t& bits) const {
    const auto it = find(statics_, id);
    if (it == statics_.end()) return false;
    center = it->second.c;
    radius = it->second.r;
    bits = it->second.bits;
    return true;
}

void SpaceOccupancy::set_track(ObjectId id, uint32_t layer, float radius, uint32_t start_frame, std::vector<SpaceWaypoint> wps) {
    index_.valid = false;
    if (wps.empty()) {
        erase(tracks_, id);
        return;
    }
    Track t{layer, radius, start_frame, std::move(wps), {}, {}, {}};
    make_pieces(t);
    put(tracks_, id, std::move(t));
}
void SpaceOccupancy::set_track_point(ObjectId id, uint32_t layer, float radius, uint32_t start_frame, const SpaceWaypoint& w) {
    const auto it = find(tracks_, id);
    if (it == tracks_.end()) {
        set_track(id, layer, radius, start_frame, {w});
        return;
    }
    index_.valid = false;
    Track& t = it->second;  // every field as set_track's fresh Track: the given ones, then make_pieces' (box, pieces, order)
    t.layer = layer;
    t.r = radius;
    t.start = start_frame;
    t.wps.assign(1, w);
    make_pieces(t);
}
void SpaceOccupancy::clear_track(ObjectId id) {
    index_.valid = false;
    erase(tracks_, id);
}

void SpaceOccupancy::make_pieces(Track& tr) {
    // Pieces: before the first waypoint, each segment, after the last (the values query_segment formed per call).
    const float base = static_cast<float>(tr.start);
    const size_t n = tr.wps.size();
    tr.pieces.clear();
    tr.pieces.reserve(n + 1);
    tr.lo = tr.hi = n != 0 ? tr.wps[0].pos : V2{};
    for (const SpaceWaypoint& w : tr.wps) {
        tr.lo = {std::min(tr.lo.x, w.pos.x), std::min(tr.lo.y, w.pos.y)};
        tr.hi = {std::max(tr.hi.x, w.pos.x), std::max(tr.hi.y, w.pos.y)};
    }
    for (size_t i = 0; i <= n && n != 0; ++i) {
        Piece p;
        p.bit = kSpaceStatic;
        if (i == 0) {
            p.ps = -3.0e38f;
            p.pe = base + tr.wps[0].time;
            p.p0 = tr.wps[0].pos;
        } else if (i == n) {
            p.ps = base + tr.wps[n - 1].time;
            p.pe = 3.0e38f;
            p.p0 = tr.wps[n - 1].pos;
        } else {
            p.seg = true;
            p.ps = base + tr.wps[i - 1].time;
            p.pe = base + tr.wps[i].time;
            p.p0 = tr.wps[i - 1].pos;
            const float d = p.pe - p.ps;
            if (d > 0.0f) p.pv = (tr.wps[i].pos - tr.wps[i - 1].pos) * (1.0f / d);
            if (!(tr.wps[i].pos == tr.wps[i - 1].pos)) p.bit = kSpaceMoving;
        }
        tr.pieces.push_back(p);
    }
    tr.pe_sorted = true;
    for (size_t i = 1; i < tr.pieces.size() && tr.pe_sorted; ++i)
        tr.pe_sorted = tr.pieces[i - 1].pe <= tr.pieces[i].pe;  // false on a NaN too
    if (!tr.pieces.empty() && tr.pieces.front().pe != tr.pieces.front().pe) tr.pe_sorted = false;
}

size_t SpaceOccupancy::first_live(const Track& t, float t0) {
    if (!t.pe_sorted) return 0;
    // the pieces before have pe < t0: the walk's `p.pe < t0` skips them, and none can end it (ps <= pe < t0 <= t1)
    const auto it = std::partition_point(t.pieces.begin(), t.pieces.end(), [t0](const Piece& p) { return p.pe < t0; });
    return static_cast<size_t>(it - t.pieces.begin());
}

uint32_t SpaceOccupancy::query_static(V2 a, V2 b, float radius) const {
    uint32_t bits = 0;
    if (statics_.empty()) return 0;
    const V2 qlo{std::min(a.x, b.x), std::min(a.y, b.y)}, qhi{std::max(a.x, b.x), std::max(a.y, b.y)};
    const bool indexed = index_.valid && !index_.s_start.empty() && std::isfinite(qlo.x) && std::isfinite(qlo.y) &&
                         std::isfinite(qhi.x) && std::isfinite(qhi.y) && std::isfinite(radius);
    if (indexed) {
        int32_t cx0 = 0, cy0 = 0, cx1 = -1, cy1 = -1;
        index_cells({qlo.x - radius, qlo.y - radius}, {qhi.x + radius, qhi.y + radius}, cx0, cy0, cx1, cy1);
        for (int32_t y = cy0; y <= cy1; ++y)
            for (int32_t x = cx0; x <= cx1; ++x) {
                const size_t c = static_cast<size_t>(y) * static_cast<size_t>(index_.nx) + static_cast<size_t>(x);
                for (uint32_t k = index_.s_start[c]; k < index_.s_start[c + 1]; ++k) {
                    const uint32_t e = index_.s_items[k];
                    if (x == std::max(index_.s_c0[e * 2], cx0) && y == std::max(index_.s_c0[e * 2 + 1], cy0)) {
                        const Static& s = statics_[e].second;
                        const float rr = radius + s.r;
                        if (seg_point_dist_sq(a, b, s.c) < rr * rr) bits |= s.bits;
                    }
                }
            }
        return bits;
    }
    for (const auto& [id, s] : statics_) {
        const float rr = radius + s.r;
        if (seg_point_dist_sq(a, b, s.c) < rr * rr) bits |= s.bits;
    }
    return bits;
}

void SpaceOccupancy::query_static_near(V2 p, float search_radius, ObjectId self, uint32_t mask,
                                       std::vector<StaticObs>& out) const {
    out.clear();
    if (statics_.empty() || mask == 0) return;
    const bool indexed = index_.valid && !index_.s_start.empty() && std::isfinite(p.x) && std::isfinite(p.y) &&
                         std::isfinite(search_radius);
    if (indexed) {
        int32_t cx0 = 0, cy0 = 0, cx1 = -1, cy1 = -1;
        index_cells({p.x - search_radius, p.y - search_radius}, {p.x + search_radius, p.y + search_radius}, cx0, cy0, cx1, cy1);
        for (int32_t y = cy0; y <= cy1; ++y) {
            const bool check_y = y > cy0;
            const size_t row = static_cast<size_t>(y) * static_cast<size_t>(index_.nx);
            for (int32_t x = cx0; x <= cx1; ++x) {
                const bool check_x = x > cx0;
                const size_t c = row + static_cast<size_t>(x);
                const uint32_t k1 = index_.s_start[c + 1];
                for (uint32_t k = index_.s_start[c]; k < k1; ++k) {
                    const Index::StaticHot& s = index_.s_hot[k];
                    if ((check_x && s.c0x != x) || (check_y && s.c0y != y)) continue;
                    if (s.id == self || (s.bits & mask) == 0) continue;
                    const float rr = search_radius + s.r;
                    if (length_sq(p - s.c) < rr * rr) out.push_back(StaticObs{s.id, s.c, s.r});
                }
            }
        }
        return;
    }
    for (const auto& [id, s] : statics_) {
        if (id == self || (s.bits & mask) == 0) continue;
        const float rr = search_radius + s.r;
        if (length_sq(p - s.c) < rr * rr) out.push_back(StaticObs{id, s.c, s.r});
    }
}

void SpaceOccupancy::rasterize_static(V2 origin, float cell, int32_t W, int32_t H, float inflate, uint32_t mask, int32_t si,
                                      int32_t gi, std::vector<uint8_t>& blocked) const {
    const float inv_cell = 1.0f / cell;
    for (const auto& [id, s] : statics_) {
        if ((s.bits & mask) == 0) continue;
        const float rr = inflate + s.r;
        if (!(rr > 0.0f) || !std::isfinite(rr)) continue;
        const float rr2 = rr * rr;
        const int32_t x0 = std::max(0, static_cast<int32_t>(std::floor((s.c.x - rr - origin.x) * inv_cell)) - 1);
        const int32_t x1 = std::min(W - 1, static_cast<int32_t>(std::ceil((s.c.x + rr - origin.x) * inv_cell)) + 1);
        const int32_t y0 = std::max(0, static_cast<int32_t>(std::floor((s.c.y - rr - origin.y) * inv_cell)) - 1);
        const int32_t y1 = std::min(H - 1, static_cast<int32_t>(std::ceil((s.c.y + rr - origin.y) * inv_cell)) + 1);
        for (int32_t y = y0; y <= y1; ++y) {
            const float py = origin.y + static_cast<float>(y) * cell;
            const float dy = py - s.c.y;
            const float dy2 = dy * dy;
            if (dy2 >= rr2) continue;
            const int32_t row = y * W;
            for (int32_t x = x0; x <= x1; ++x) {
                const int32_t idx = row + x;
                if (blocked[static_cast<size_t>(idx)] || idx == si || idx == gi) continue;
                const float dx = origin.x + static_cast<float>(x) * cell - s.c.x;
                if (dx * dx + dy2 < rr2) blocked[static_cast<size_t>(idx)] = 1;
            }
        }
    }
}

// the margin of the grid index and of query_segment's track cull. A query circle on [a, b] passes an entry's test
// only within radius + entry radius of the entry (a static's centre, a track piece's point inside the waypoint box); the
// margin covers the float rounding of the per-entry tests by orders of magnitude, so a skipped entry could not pass.
constexpr float kCullMargin = 16.0f;
constexpr float kMinIndexCell = 128.0f;
// limit: dynamic spatial index cells per axis; cell size grows with the extent
constexpr int32_t kMaxIndexCells = 128;  // per axis

void SpaceOccupancy::index_cells(V2 lo, V2 hi, int32_t& x0, int32_t& y0, int32_t& x1, int32_t& y1) const {
    const Index& g = index_;
    auto cell = [&g](float v, float o, int32_t n) {
        const float c = std::floor((v - o) * g.inv_cell);
        if (!(c > 0.0f)) return 0;  // also NaN
        return c >= static_cast<float>(n - 1) ? n - 1 : static_cast<int32_t>(c);
    };
    x0 = cell(lo.x, g.ox, g.nx);
    x1 = cell(hi.x, g.ox, g.nx);
    y0 = cell(lo.y, g.oy, g.ny);
    y1 = cell(hi.y, g.oy, g.ny);
    if (x1 < x0) std::swap(x0, x1);
    if (y1 < y0) std::swap(y0, y1);
}

constexpr size_t track_layer_bucket(uint32_t layer) {
    switch (layer) {
        case kLayerCapital: return 0;
        case kLayerFrigate: return 1;
        case kLayerCorvette: return 2;
        case kLayerFighter: return 3;
        case kLayerSuperCapital: return 4;
        default: return 5;
    }
}

void SpaceOccupancy::build_index(const ParallelFor* pf, float min_t) {
    if (index_.valid && index_.min_t <= min_t) return;
    index_ = Index{};
    index_.min_t = min_t;
    // Entry boxes, statics then tracks; a non-finite value anywhere keeps the full scan.
    std::vector<V2> lo, hi;
    lo.reserve(statics_.size() + tracks_.size());
    hi.reserve(statics_.size() + tracks_.size());
    for (const auto& [id, e] : statics_) {
        const float m = e.r + kCullMargin;
        lo.push_back({e.c.x - m, e.c.y - m});
        hi.push_back({e.c.x + m, e.c.y + m});
    }
    for (const auto& [id, t] : tracks_) {
        const float m = t.r + kCullMargin;
        lo.push_back({t.lo.x - m, t.lo.y - m});
        hi.push_back({t.hi.x + m, t.hi.y + m});
    }
    V2 mn{0.0f, 0.0f}, mx{0.0f, 0.0f};
    for (size_t i = 0; i < lo.size(); ++i) {
        if (!std::isfinite(lo[i].x) || !std::isfinite(lo[i].y) || !std::isfinite(hi[i].x) || !std::isfinite(hi[i].y)) return;
        mn = i == 0 ? lo[i] : V2{std::min(mn.x, lo[i].x), std::min(mn.y, lo[i].y)};
        mx = i == 0 ? hi[i] : V2{std::max(mx.x, hi[i].x), std::max(mx.y, hi[i].y)};
    }
    Index& g = index_;
    const float extent = std::max(mx.x - mn.x, mx.y - mn.y);
    const float cell = std::max(kMinIndexCell, extent / static_cast<float>(kMaxIndexCells));
    g.ox = mn.x;
    g.oy = mn.y;
    g.inv_cell = 1.0f / cell;
    g.nx = std::clamp(static_cast<int32_t>((mx.x - mn.x) * g.inv_cell) + 1, 1, kMaxIndexCells + 1);
    g.ny = std::clamp(static_cast<int32_t>((mx.y - mn.y) * g.inv_cell) + 1, 1, kMaxIndexCells + 1);
    const size_t cells = static_cast<size_t>(g.nx) * static_cast<size_t>(g.ny);
    auto fill_boxes = [&](const std::vector<size_t>& box_indices, const std::vector<V2>& box_lo, const std::vector<V2>& box_hi,
                          std::vector<uint32_t>& start, std::vector<uint32_t>& items, std::vector<int32_t>& c0) {
        const size_t count = box_indices.size();
        if (count == 0) return;
        start.assign(cells + 1, 0);
        c0.assign(count * 2, 0);
        std::vector<uint32_t> at;
        for (int pass = 0; pass < 2; ++pass) {
            if (pass == 1) {
                for (size_t c = 0; c < cells; ++c) start[c + 1] += start[c];
                items.assign(start[cells], 0);
                at.assign(start.begin(), start.end() - 1);
            }
            for (size_t e = 0; e < count; ++e) {
                const size_t bi = box_indices[e];
                int32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
                index_cells(box_lo[bi], box_hi[bi], x0, y0, x1, y1);
                c0[e * 2] = x0;
                c0[e * 2 + 1] = y0;
                for (int32_t y = y0; y <= y1; ++y)
                    for (int32_t x = x0; x <= x1; ++x) {
                        const size_t c = static_cast<size_t>(y) * static_cast<size_t>(g.nx) + static_cast<size_t>(x);
                        if (pass == 0) ++start[c + 1];
                        else items[at[c]++] = static_cast<uint32_t>(e);
                    }
            }
        }
    };
    auto fill_indices = [&](const std::vector<size_t>& box_indices, std::vector<uint32_t>& start, std::vector<uint32_t>& items,
                            std::vector<int32_t>& c0) { fill_boxes(box_indices, lo, hi, start, items, c0); };
    std::vector<size_t> s_boxes(statics_.size());
    for (size_t i = 0; i < statics_.size(); ++i) s_boxes[i] = i;
    fill_indices(s_boxes, g.s_start, g.s_items, g.s_c0);
    g.s_hot.resize(g.s_items.size());
    for (size_t k = 0; k < g.s_items.size(); ++k) {
        const uint32_t e = g.s_items[k];
        const auto& [sid, st] = statics_[e];
        g.s_hot[k] = Index::StaticHot{st.c, st.r, st.bits, sid, g.s_c0[e * 2], g.s_c0[e * 2 + 1]};
    }
    for (size_t i = 0; i < tracks_.size(); ++i) {
        const auto& [id, t] = tracks_[i];
        const size_t lb = track_layer_bucket(t.layer);
        g.t_layers[lb].cull.push_back(TrackCull{id, t.layer, static_cast<uint32_t>(i), t.r, t.lo, t.hi});
    }
    // The layer grids are independent (each reads the tracks, writes only its own grid): built one per task.
    // Static (stationary) pieces and moving pieces go into separate inline cell arrays (no indirection on query).
    auto build_layer = [&](size_t lb) {
        TrackLayerGrid& lg = g.t_layers[lb];
        std::vector<StaticPieceHot> sp_src;
        std::vector<V2> splo, sphi;
        std::vector<MovingPieceHot> mp_src;
        std::vector<V2> mplo, mphi;
        {
            size_t total_s = 0, total_m = 0;
            for (size_t e = 0; e < lg.cull.size(); ++e) {
                const size_t n = tracks_[lg.cull[e].track_idx].second.wps.size();
                total_s += 2;
                total_m += n > 0 ? n - 1 : 0;
            }
            sp_src.reserve(total_s);
            splo.reserve(total_s);
            sphi.reserve(total_s);
            mp_src.reserve(total_m);
            mplo.reserve(total_m);
            mphi.reserve(total_m);
        }
        for (size_t e = 0; e < lg.cull.size(); ++e) {
            const Track& t = tracks_[lg.cull[e].track_idx].second;
            const size_t n = t.wps.size();
            if (!t.pe_sorted || n == 0 || t.pieces.size() != n + 1) {
                lg.whole.push_back(static_cast<uint32_t>(e));
                continue;
            }
            const ObjectId tid = lg.cull[e].id;
            const float m = t.r + kCullMargin;
            for (size_t i = 0; i <= n; ++i) {
                const Piece& pc = t.pieces[i];
                if (pc.pe < min_t) continue;  // ended before any query this index will serve
                if (pc.bit == kSpaceStatic) {
                    sp_src.push_back(StaticPieceHot{pc.pe, pc.ps, pc.p0, t.r, tid, 0u, t.layer});
                    splo.push_back({pc.p0.x - m, pc.p0.y - m});
                    sphi.push_back({pc.p0.x + m, pc.p0.y + m});
                } else {
                    const V2 wa = t.wps[i == 0 ? 0 : i - 1].pos, wb = t.wps[i == n ? n - 1 : i].pos;
                    const V2 blo{std::min(wa.x, wb.x), std::min(wa.y, wb.y)}, bhi{std::max(wa.x, wb.x), std::max(wa.y, wb.y)};
                    mp_src.push_back(MovingPieceHot{pc.pe, pc.ps, pc.p0, pc.pv, blo, bhi, t.r, tid, 0u, t.layer});
                    mplo.push_back({blo.x - m, blo.y - m});
                    mphi.push_back({bhi.x + m, bhi.y + m});
                }
            }
        }
        auto scatter = [&](auto& src, const std::vector<V2>& blo, const std::vector<V2>& bhi,
                           std::vector<uint32_t>& start, auto& hot) {
            const size_t count = src.size();
            if (count == 0) return;
            start.assign(cells + 1, 0);
            std::vector<uint32_t> at;
            for (int pass = 0; pass < 2; ++pass) {
                if (pass == 1) {
                    for (size_t c = 0; c < cells; ++c) start[c + 1] += start[c];
                    hot.resize(start[cells]);
                    at.assign(start.begin(), start.end() - 1);
                }
                for (size_t e = 0; e < count; ++e) {
                    int32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
                    index_cells(blo[e], bhi[e], x0, y0, x1, y1);
                    if (pass == 0) {
                        src[e].c0 = static_cast<uint32_t>(x0) | (static_cast<uint32_t>(y0) << 16);
                        for (int32_t y = y0; y <= y1; ++y)
                            for (int32_t x = x0; x <= x1; ++x)
                                ++start[static_cast<size_t>(y) * static_cast<size_t>(g.nx) + static_cast<size_t>(x) + 1];
                    } else {
                        const auto& item = src[e];
                        for (int32_t y = y0; y <= y1; ++y)
                            for (int32_t x = x0; x <= x1; ++x)
                                hot[at[static_cast<size_t>(y) * static_cast<size_t>(g.nx) + static_cast<size_t>(x)]++] = item;
                    }
                }
            }
        };
        scatter(sp_src, splo, sphi, lg.sp_start, lg.sp_hot);
        scatter(mp_src, mplo, mphi, lg.mp_start, lg.mp_hot);
    };
    // each cell's pieces earliest-starting first: a query walks a cell until the first piece that starts after its
    // window (every later one starts after t1 too). Each cell is independent, so cells across all layers sort in parallel.
    const auto hot_cell = [&](size_t lb, size_t c) {
        TrackLayerGrid& lg = g.t_layers[lb];
        if (!lg.sp_start.empty()) {
            const uint32_t k0 = lg.sp_start[c], k1 = lg.sp_start[c + 1];
            if (k1 - k0 > 1) {
                std::sort(lg.sp_hot.begin() + k0, lg.sp_hot.begin() + k1, [](const StaticPieceHot& x, const StaticPieceHot& y) {
                    return x.ps < y.ps || (x.ps == y.ps && (x.id < y.id || (x.id == y.id && x.pe > y.pe)));
                });
            }
        }
        if (!lg.mp_start.empty()) {
            const uint32_t k0 = lg.mp_start[c], k1 = lg.mp_start[c + 1];
            if (k1 - k0 > 1) {
                std::sort(lg.mp_hot.begin() + k0, lg.mp_hot.begin() + k1, [](const MovingPieceHot& x, const MovingPieceHot& y) {
                    return x.ps < y.ps || (x.ps == y.ps && (x.id < y.id || (x.id == y.id && x.pe > y.pe)));
                });
            }
        }
    };
    const size_t units = kTrackLayerBuckets * cells;
    if (pf) {
        (*pf)(static_cast<uint32_t>(kTrackLayerBuckets), 1, [&](uint32_t b, uint32_t e) {
            for (uint32_t lb = b; lb < e; ++lb) build_layer(lb);
        });
        (*pf)(static_cast<uint32_t>(units), 512, [&](uint32_t b, uint32_t e) {
            for (uint32_t u = b; u < e; ++u) hot_cell(u / cells, u % cells);
        });
    } else {
        for (size_t lb = 0; lb < kTrackLayerBuckets; ++lb) build_layer(lb);
        for (size_t u = 0; u < units; ++u) hot_cell(u / cells, u % cells);
    }
    g.valid = true;
}

uint32_t SpaceOccupancy::query_statics_only(V2 a, V2 b, float radius, ObjectId self, uint32_t want, uint32_t stop) const {
    uint32_t bits = 0;
    if (statics_.empty()) return 0;
    const V2 qlo{std::min(a.x, b.x), std::min(a.y, b.y)}, qhi{std::max(a.x, b.x), std::max(a.y, b.y)};
    const bool indexed = index_.valid && !index_.s_start.empty() && std::isfinite(qlo.x) && std::isfinite(qlo.y) &&
                         std::isfinite(qhi.x) && std::isfinite(qhi.y) && std::isfinite(radius);
    if (!indexed) {
        for (const auto& [id, s] : statics_) {
            if (id == self) continue;
            const float rr = radius + s.r;
            if (seg_point_dist_sq(a, b, s.c) < rr * rr) bits |= s.bits;
        }
        return bits;
    }
    int32_t cx0 = 0, cy0 = 0, cx1 = -1, cy1 = -1;
    index_cells({qlo.x - radius, qlo.y - radius}, {qhi.x + radius, qhi.y + radius}, cx0, cy0, cx1, cy1);
    const V2 ab = b - a;
    const float l2 = length_sq(ab);
    for (int32_t y = cy0; y <= cy1; ++y) {
        const bool check_y = y > cy0;
        const size_t row = static_cast<size_t>(y) * static_cast<size_t>(index_.nx);
        for (int32_t x = cx0; x <= cx1; ++x) {
            const bool check_x = x > cx0;
            const size_t c = row + static_cast<size_t>(x);
            const uint32_t k1 = index_.s_start[c + 1];
            for (uint32_t k = index_.s_start[c]; k < k1; ++k) {
                const Index::StaticHot& s = index_.s_hot[k];
                if ((check_x && s.c0x != x) || (check_y && s.c0y != y)) continue;
                if (s.id == self || (s.bits & want) == 0) continue;
                const float rr = radius + s.r;
                if (qlo.x - s.c.x > rr || s.c.x - qhi.x > rr || qlo.y - s.c.y > rr || s.c.y - qhi.y > rr) continue;
                float t = l2 > 0.0f ? dot(s.c - a, ab) / l2 : 0.0f;
                t = std::clamp(t, 0.0f, 1.0f);
                if (length_sq(a + ab * t - s.c) < rr * rr) {
                    bits |= s.bits;
                    if ((bits & stop) != 0) return bits;
                }
            }
        }
    }
    return bits;
}

uint32_t SpaceOccupancy::query_tracks_only(V2 a, V2 b, float t0, float t1, float radius, uint32_t layer, ObjectId self,
                                           uint32_t now, uint32_t want, uint32_t stop) const {
    if (tracks_.empty() || layer == 0) return 0;
    if (t1 < t0) std::swap(t0, t1);
    const float horizon = static_cast<float>(now) + static_cast<float>(window_);
    if (t0 > horizon) return 0;
    uint32_t bits = 0;
    want &= kSpaceStatic | kSpaceMoving;  // the only bits a track piece carries
    if (want == 0) return 0;
    // the caller's answer is settled once it has every wanted bit or one of `stop`
    auto done = [&] { return (bits & want) == want || (bits & stop) != 0; };
    const V2 qlo{std::min(a.x, b.x), std::min(a.y, b.y)}, qhi{std::max(a.x, b.x), std::max(a.y, b.y)};
    const float qdt = t1 - t0;
    const V2 qv = qdt > 0.0f ? (b - a) * (1.0f / qdt) : V2{};
    auto q_at = [&](float u) { return qdt > 0.0f ? a + qv * (u - t0) : a; };
    const bool indexed = index_.valid && t0 >= index_.min_t && std::isfinite(qlo.x) && std::isfinite(qlo.y) &&
                         std::isfinite(qhi.x) && std::isfinite(qhi.y) && std::isfinite(radius);
    if (!indexed) {
        for (const auto& [id, tr] : tracks_) {
            if (done()) break;
            if (id == self || (tr.layer & layer) == 0) continue;
            const float rr = radius + tr.r;
            const float reach = rr + kCullMargin;
            if (qlo.x - tr.hi.x > reach || tr.lo.x - qhi.x > reach || qlo.y - tr.hi.y > reach || tr.lo.y - qhi.y > reach) continue;
            const float rr2 = rr * rr;
            for (size_t pi = first_live(tr, t0); pi < tr.pieces.size(); ++pi) {
                const Piece& p = tr.pieces[pi];
                if (p.ps > t1) break;
                if (p.pe < t0 || ((bits | ~want) & p.bit) != 0) continue;
                const float u0 = std::max(t0, p.ps), u1 = std::min(t1, p.pe);
                if (u0 > u1) continue;
                const V2 tp0 = p.seg ? p.p0 + p.pv * (u0 - p.ps) : p.p0;
                const V2 d0 = q_at(u0) - tp0;
                if (min_dist_sq(d0, qv - p.pv, u1 - u0) < rr2) {
                    bits |= p.bit;
                    if (done()) break;
                }
            }
        }
        return bits;
    }
    int32_t cx0 = 0, cy0 = 0, cx1 = -1, cy1 = -1;
    index_cells({qlo.x - radius, qlo.y - radius}, {qhi.x + radius, qhi.y + radius}, cx0, cy0, cx1, cy1);
    const float qv_len_sq = length_sq(qv);
    // Static (stationary) pieces are checked first (smaller, inline, and often settle the query immediately so moving
    // pieces are skipped entirely). Moving pieces run only if kSpaceMoving is still wanted.
    auto visit_layer = [&](size_t lb) {
        const TrackLayerGrid& lg = index_.t_layers[lb];
        if (lg.cull.empty() || done()) return;
        if (((want & ~bits) & kSpaceStatic) != 0 && !lg.sp_start.empty()) {
            const auto scan_static = [&]() -> bool {
                for (int32_t y = cy0; y <= cy1; ++y) {
                    const bool check_y = y > cy0;
                    const uint32_t uy = static_cast<uint32_t>(y);
                    const size_t row = static_cast<size_t>(y) * static_cast<size_t>(index_.nx);
                    for (int32_t x = cx0; x <= cx1; ++x) {
                        const bool check_x = x > cx0;
                        const uint32_t ux = static_cast<uint32_t>(x);
                        const size_t c = row + static_cast<size_t>(x);
                        const uint32_t k1 = lg.sp_start[c + 1];
                        for (uint32_t k = lg.sp_start[c]; k < k1; ++k) {
                            const StaticPieceHot& h = lg.sp_hot[k];
                            if (h.ps > t1) break;  // earliest-starting first: every later piece starts after t1
                            if (h.pe < t0) continue;
                            if ((check_x && (h.c0 & 0xFFFFu) != ux) || (check_y && (h.c0 >> 16) != uy)) continue;
                            if (h.id == self || (lb == 5 && (h.layer & layer) == 0)) continue;
                            const float rr = radius + h.r;
                            const float reach = rr + kCullMargin;
                            if (qlo.x - h.p0.x > reach || h.p0.x - qhi.x > reach || qlo.y - h.p0.y > reach || h.p0.y - qhi.y > reach)
                                continue;
                            float du;
                            V2 d0;
                            if (h.ps <= t0 && h.pe >= t1) {
                                du = qdt;
                                d0 = a - h.p0;
                            } else {
                                const float u0 = std::max(t0, h.ps), u1 = std::min(t1, h.pe);
                                if (u0 > u1) continue;
                                du = u1 - u0;
                                d0 = q_at(u0) - h.p0;
                            }
                            float s = 0.0f;
                            if (qv_len_sq > 0.0f && du > 0.0f) s = std::clamp(-dot(d0, qv) / qv_len_sq, 0.0f, du);
                            if (length_sq(d0 + qv * s) < rr * rr) return true;
                        }
                    }
                }
                return false;
            };
            if (scan_static()) {
                bits |= kSpaceStatic;
                if (done()) return;
            }
        }
        if (((want & ~bits) & kSpaceMoving) != 0 && !lg.mp_start.empty()) {
            const auto scan_moving = [&]() -> bool {
                for (int32_t y = cy0; y <= cy1; ++y) {
                    const bool check_y = y > cy0;
                    const uint32_t uy = static_cast<uint32_t>(y);
                    const size_t row = static_cast<size_t>(y) * static_cast<size_t>(index_.nx);
                    for (int32_t x = cx0; x <= cx1; ++x) {
                        const bool check_x = x > cx0;
                        const uint32_t ux = static_cast<uint32_t>(x);
                        const size_t c = row + static_cast<size_t>(x);
                        const uint32_t k1 = lg.mp_start[c + 1];
                        for (uint32_t k = lg.mp_start[c]; k < k1; ++k) {
                            const MovingPieceHot& h = lg.mp_hot[k];
                            if (h.ps > t1) break;  // earliest-starting first: every later piece starts after t1
                            if (h.pe < t0) continue;
                            if ((check_x && (h.c0 & 0xFFFFu) != ux) || (check_y && (h.c0 >> 16) != uy)) continue;
                            if (h.id == self || (lb == 5 && (h.layer & layer) == 0)) continue;
                            const float rr = radius + h.r;
                            const float reach = rr + kCullMargin;
                            if (qlo.x - h.hi.x > reach || h.lo.x - qhi.x > reach || qlo.y - h.hi.y > reach || h.lo.y - qhi.y > reach)
                                continue;
                            const float u0 = std::max(t0, h.ps), u1 = std::min(t1, h.pe);
                            if (u0 > u1) continue;
                            const V2 tp0 = h.p0 + h.pv * (u0 - h.ps);
                            const V2 d0 = q_at(u0) - tp0;
                            if (min_dist_sq(d0, qv - h.pv, u1 - u0) < rr * rr) return true;
                        }
                    }
                }
                return false;
            };
            if (scan_moving()) {
                bits |= kSpaceMoving;
                if (done()) return;
            }
        }
        for (const uint32_t e : lg.whole) {
            const TrackCull& tc = lg.cull[e];
            if (tc.id == self || (lb == 5 && (tc.layer & layer) == 0)) continue;
            const float rr = radius + tc.r;
            const float reach = rr + kCullMargin;
            if (qlo.x - tc.hi.x > reach || tc.lo.x - qhi.x > reach || qlo.y - tc.hi.y > reach || tc.lo.y - qhi.y > reach) continue;
            const Track& tr = tracks_[tc.track_idx].second;
            const float rr2 = rr * rr;
            for (size_t pi = first_live(tr, t0); pi < tr.pieces.size(); ++pi) {
                const Piece& p = tr.pieces[pi];
                if (p.ps > t1) break;
                if (p.pe < t0 || ((bits | ~want) & p.bit) != 0) continue;
                const float u0 = std::max(t0, p.ps), u1 = std::min(t1, p.pe);
                if (u0 > u1) continue;
                const V2 tp0 = p.seg ? p.p0 + p.pv * (u0 - p.ps) : p.p0;
                const V2 d0 = q_at(u0) - tp0;
                if (min_dist_sq(d0, qv - p.pv, u1 - u0) < rr2) {
                    bits |= p.bit;
                    if (done()) return;
                }
            }
        }
    };
    const size_t single = track_layer_bucket(layer);
    if (single < 5) {
        visit_layer(single);
        visit_layer(5);
    } else {
        static constexpr uint32_t kBits[5] = {kLayerCapital, kLayerFrigate, kLayerCorvette, kLayerFighter, kLayerSuperCapital};
        for (size_t lb = 0; lb < 5; ++lb)
            if ((layer & kBits[lb]) != 0) visit_layer(lb);
        visit_layer(5);
    }
    return bits;
}

uint32_t SpaceOccupancy::query_segment(V2 a, V2 b, float t0, float t1, float radius, uint32_t layer, ObjectId self, bool with_static,
                                       uint32_t now, float static_bonus) const {
    uint32_t bits = with_static ? query_statics_only(a, b, radius + static_bonus, self) : 0u;
    bits |= query_tracks_only(a, b, t0, t1, radius, layer, self, now);
    return bits;
}

bool SpaceOccupancy::any_point_hit(V2 p, float t, float radius, uint32_t layer, ObjectId self, uint32_t now) const {
    const bool indexed = index_.valid && std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(radius);
    int32_t cx0 = 0, cy0 = 0, cx1 = -1, cy1 = -1;
    if (indexed) index_cells({p.x - radius, p.y - radius}, {p.x + radius, p.y + radius}, cx0, cy0, cx1, cy1);
    auto check_static = [&](size_t e) -> bool {
        const auto& [id, s] = statics_[e];
        if (id == self || s.bits == 0) return false;
        const float rr = radius + s.r;
        return length_sq(p - s.c) < rr * rr;
    };
    if (!statics_.empty()) {
        if (!indexed || index_.s_start.empty()) {
            for (size_t e = 0; e < statics_.size(); ++e)
                if (check_static(e)) return true;
        } else {
            for (int32_t y = cy0; y <= cy1; ++y)
                for (int32_t x = cx0; x <= cx1; ++x) {
                    const size_t c = static_cast<size_t>(y) * static_cast<size_t>(index_.nx) + static_cast<size_t>(x);
                    for (uint32_t k = index_.s_start[c]; k < index_.s_start[c + 1]; ++k) {
                        const uint32_t e = index_.s_items[k];
                        if (x == std::max(index_.s_c0[e * 2], cx0) && y == std::max(index_.s_c0[e * 2 + 1], cy0) && check_static(e))
                            return true;
                    }
                }
        }
    }
    // the tracks: query_tracks_only of the point at one instant (its piece grid; a zero-length query's test is the
    // squared distance to the piece's point at t, as here before), any bit settling it
    constexpr uint32_t kAny = kSpaceStatic | kSpaceMoving;
    return query_tracks_only(p, p, t, t, radius, layer, self, now, kAny, kAny) != 0;
}

void SpaceOccupancy::hash(StateHasher& h) const {
    h.u32(static_cast<uint32_t>(statics_.size()));
    for (const auto& [id, s] : statics_) {
        h.i32(id);
        h.f32(s.c.x);
        h.f32(s.c.y);
        h.f32(s.r);
        h.u32(s.bits);
    }
    h.u32(static_cast<uint32_t>(tracks_.size()));
    for (const auto& [id, t] : tracks_) {
        h.i32(id);
        h.u32(t.layer);
        h.f32(t.r);
        h.u32(t.start);
        h.u32(static_cast<uint32_t>(t.wps.size()));
        for (const SpaceWaypoint& w : t.wps) {
            h.f32(w.pos.x);
            h.f32(w.pos.y);
            h.f32(w.heading);
            h.f32(w.speed);
            h.f32(w.time);
        }
    }
}

}  // namespace alamo::tactical::movement
