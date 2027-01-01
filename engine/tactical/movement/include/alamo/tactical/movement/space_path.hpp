// Space navigation (docs/re/MOVEMENT.md §2).
//
// SpaceOccupancy - the object-tracking system (§2.2): static entries (SpaceObstacleBehavior
//   circles: asteroids, stations, the layer-8 static map) and per-ship tracks (the planned
//   trajectory, timestamped in frames, with the ship's SpaceHull) per SpaceLayer. Queries OR the SpaceCollisionType bits of
//   every hit, so the result does not depend on traversal order. The retail ring of 45 x 90-frame
//   time slices ORs the same entries; this port tests tracks directly over the look-ahead window
//   [now, now + count * interval]. Only hulls that are not round are tested slice by slice, because
//   their reach depends on where a slice ends. Tracks are linear between waypoints; before the first / after the
//   last waypoint the ship is stationary there (bit Static). A ship plans only around tracks of
//   its own layer plus every static entry (§2.2 "Layers").
//
// plan_space_path - kinematic time-parameterised A* (§2.1, 0x59a900) with the retry policy of §2.4 (0x417520):
//   state lattice (x cell, y cell, heading bucket); cell = floor((p - start) * 1.5 / D), bucket =
//   floor(heading * (N + 1) / 360), N = MaxRotationsSpace / rotation divisor (24 -> 15 deg turn
//   steps); D = max(speed, 300 * step scale), max(50, dist / 2) when dist < 2D; turn radius
//   R = speed * (360 / turn rate) / 2pi. A plan starts at the ship's own speed and ends at rest: each step runs
//   through 0x599170, which changes speed at the ship's acceleration or deceleration.
//   Operators in index order (0x596d40): 0 straight min(dist, D); 1 arc onto the tangent through the goal when the
//   heading error is in (0.01 deg, one step]; 2 / 3 arc left / right one step; 4 straight to the goal after op 1;
//   5 / 6 speed change to the plan / the wait speed (0.2 x) along the heading; 7 wait (100 frames at the wait speed),
//   after op 6; 8 / 9 turn in place to the escape headings (0x59d4a0; first expansion only, when the way the ship needs
//   to get up to speed and turn is blocked; 10 deg probes to each side). A ship more than one step of acceleration from
//   the plan speed must take op 5 first.
//   Cost g += frames * multiplier (op 1 0.99, op 4 0.98, arcs 1 + 0.5 / max(1, dist_to_goal / 400), wait 0.8);
//   h = distance / speed; f = g + w h with w = 1 / heuristic divisor until the node travelled the weighting distance.
//   Obstacle hits with bits outside the mask are free; inside the mask a hit rejects the step when it involves bits
//   other than Moving and lies beyond radius * 1.2 + R from the start (and always for ops 4, 15 and 16), else the
//   step costs x MinObstacleCostSpace / CurrentPathCostCoefficientSpace. Successors outside the
//   playable box cost x OffMapCostPenalty, or are rejected when start and goal are inside and the
//   step is far from the start. Open list = RetailHeap with capacity (a push
//   into a full heap is dropped); visited = hash on (cx, cy, bucket), probed only; closed states
//   re-expand only for the operators of reexpand_op; the budget counts pushes.
//   Try 1 ends on op 4 only and may wait. From try 2 the goal cell is enough and the waits are off. From try 3 rotation
//   divisor += 0.5, step scale += 0.5, budget x 1.7 and the facing is dropped; from try 4 weighting distance =
//   max(prev + 0.25 * dist, the longest way travelled) and heuristic divisor x 0.66; from try 5 the mask is Moving |
//   Static: fields only cost when the mask was full, and impassable asteroids no longer count (0x417520); from try 6 the
//   speed is halved. Moves shorter than 40 units skip planning.
// FACING MODE (request goal_facing set, tries 1 and 2): ops 10-22 (+ 23 / 24 = the escape turns on the first pop)
//   replace 0-9; goal test = goal cell AND (goal-facing bucket OR within MatchFacingDeltaSpace). Op 10 = full step D;
//   13 / 14 = arcs (as 2 / 3); 18 = wait (as 7); 19 / 20 = speed changes (as 5 / 6). The goal circles are the two
//   slow-turn circles (R x the wait-speed coefficient) tangent to the goal pose (left = traversed counter-clockwise,
//   0x59c640): 11 / 12 = along the tangent onto the left / right circle, up to D, when the tangent is within one turn
//   step of the heading; 15 / 16 = the rest of that tangent at the wait speed, after 11 / 12; 17 = the arc along the
//   circle onto the goal pose, after 15 / 16. 21 / 22 = the start arc: a slow turn left / right until the goal lies
//   straight ahead (0x59c1c0), then only op 19. Ops 11 / 12 / 15 / 16 cost x SpecialAlignedOperatorBonus, 17 / 21 / 22
//   x the wait-speed coefficient. h = (goal circle x angle x (FinalFacing180Penalty above pi) + tangent x
//   SpecialAlignedOperatorBonus) / speed for ops 11 / 12 / 15 / 16, else distance x SpecialAlignedOperatorBonus / speed.
// THREAT MODE (REMAINING_GAPS §4.2; request threat_mode()): D = ThreatExpansionDistance (600) and the operator set is
//   25-32 only: the compass table 0x140a43b80 (0,1) (1,1) (1,0) (1,-1) (0,-1) (-1,-1) (-1,0) (-1,1), not normalised;
//   d = min(distance to the goal, D), position += d x (dx, dy) (a diagonal covers d x sqrt 2), time += length / speed,
//   heading unchanged (planar port: the z := goal z step has no effect). A successor outside the playable box is
//   rejected; cost multiplier = ThreatCost::factor(successor) x the normal obstacle multiplier. [port]: the waypoint
//   heading of a compass step is its travel direction (the Hermite playback needs a tangent; the retail path
//   builder 0x597dc0 is not read for these ops). Arcs are collision-tested by their chord.
// When every try fails (retail outcome not traced), the port
// flies a rescue route: 8-connected A* over a 100-unit grid of the box around the static entries,
// string-pulled, straight legs with turn-in-place corners (PORT ADDITION [L]); only without a box
// or route does it fly the straight line.
//
// Path output (§2.4) and playback (§2.5): waypoints (position, heading, speed, time in frames);
// SimpleSpace replays them with a cubic Hermite curve (standard basis [M]), tangents = waypoint
// direction x speed x segment duration; speed = |derivative|, yaw = derivative direction, Z
// unchanged; zero-length segments interpolate yaw linearly.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include "alamo/core/bytes.hpp"
#include "alamo/core/parallel.hpp"
#include "alamo/core/sim_crc_fwd.hpp"
#include "alamo/tactical/movement/constants.hpp"
#include "alamo/tactical/movement/heap.hpp"

#include "alamo/tactical/movement/common.hpp"

namespace alamo::tactical::movement {

enum SpaceCollisionBits : uint32_t {
    kSpaceMoving = 0x1, kSpaceStatic = 0x2, kSpaceAsteroid = 0x4, kSpaceIonStorm = 0x8, kSpaceNebula = 0x10,
    kSpaceImpassableAsteroid = 0x20,
};
inline constexpr uint32_t kSpaceDefaultMask = 0x3F;

// SpaceLayerType bits (§2.2).
enum SpaceLayer : uint32_t {
    kLayerCapital = 0x1, kLayerFrigate = 0x2, kLayerCorvette = 0x4, kLayerFighter = 0x8, kLayerSuperCapital = 0x20,
};

struct SpaceWaypoint {
    V2 pos;
    float heading = 0.0f;  // degrees
    float speed = 0.0f;    // units / frame
    float time = 0.0f;     // frames since the path start
};

// The room a ship takes for the path search: `ahead` along its way, `side` across it. 0x6b24f0 weights the two by the
// bearing of what it may meet. They are the type's x and y (0x371be0). A type without hard extents takes its model's, and
// there retail does not turn the axes: half the width is ahead and half the length to the side (the one-axis getter
// 0x371f30 does turn them).
struct SpaceHull {
    float ahead = 0.0f, side = 0.0f;

    SpaceHull() = default;
    SpaceHull(float radius) : ahead(radius), side(radius) {}  // a circle
    SpaceHull(float a, float s) : ahead(a), side(s) {}
    bool round() const { return ahead == side; }
    float inner() const { return std::min(ahead, side); }
    float outer() const { return std::max(ahead, side); }
    // How far it reaches in the direction `to` when it lies along `axis` (both of any length).
    float reach(V2 axis, V2 to) const;
};

class SpaceOccupancy {
public:
    void set_box(V2 min_xy, V2 max_xy);
    bool has_box() const { return has_box_; }
    bool inside_box(V2 p) const {
        return !has_box_ || (p.x >= box_min_.x && p.x <= box_max_.x && p.y >= box_min_.y && p.y <= box_max_.y);
    }
    V2 box_min() const { return box_min_; }
    V2 box_max() const { return box_max_; }
    void set_window(uint32_t tree_count, uint32_t interval) {
        window_ = tree_count * interval;
        slice_ = static_cast<float>(std::max(interval, 1u));
    }

    void add_static(ObjectId id, V2 center, float radius, uint32_t bits = kSpaceStatic);
    bool remove_static(ObjectId id);
    bool has_static(ObjectId id) const;
    // moves static entry `from` to id `to` unchanged (a map placement's entry, ted_grid.hpp map_stamp_id, handed to
    // the object spawned for it; space_obstacles_sync removes it when that object is a battle unit that left). False (nothing changes) when `from` has no entry, `to`
    // already has one, or from == to.
    bool rekey_static(ObjectId from, ObjectId to);
    // the static entry ids, ascending (map placements' negative ids first). Hosts remove the objects that left.
    std::vector<ObjectId> static_ids() const;
    // The static entry of `id` (centre, radius, SpaceCollisionType bits); false when there is none.
    bool static_entry(ObjectId id, V2& center, float& radius, uint32_t& bits) const;
    // Replaces the track of `id`. `start_frame` = absolute frame of waypoint time 0.
    void set_track(ObjectId id, uint32_t layer, SpaceHull hull, uint32_t start_frame, std::vector<SpaceWaypoint> wps);
    // set_track(id, layer, hull, start_frame, {w}), refilling an existing track's storage (a parked unit's, every tick)
    void set_track_point(ObjectId id, uint32_t layer, SpaceHull hull, uint32_t start_frame, const SpaceWaypoint& w);
    void clear_track(ObjectId id);

    // OR of the bits of every entry the hull swept a -> b over absolute frames [t0, t1] touches. It lies along its way, or
    // along `facing` where it does not move. `layer`: tracks of that layer are tested; statics are tested when
    // `with_static`.
    uint32_t query_segment(V2 a, V2 b, float t0, float t1, SpaceHull hull, uint32_t layer, ObjectId self, bool with_static,
                           uint32_t now, V2 facing = {}) const;
    // The static bits of query_segment. Entries with no bit of `want` are skipped; the walk may end once it has a bit of
    // `stop` (the result then holds it, and maybe others).
    uint32_t query_statics_only(V2 a, V2 b, SpaceHull hull, ObjectId self, uint32_t want = ~0u, uint32_t stop = 0,
                                V2 facing = {}) const;
    // The track bits of query_segment. `want`: only those bits are looked for (the rest of the result is 0); `stop`: the
    // walk may end once it has found one of these (the result then holds it, and maybe others of `want`).
    uint32_t query_tracks_only(V2 a, V2 b, float t0, float t1, SpaceHull hull, uint32_t layer, ObjectId self, uint32_t now,
                               uint32_t want = kSpaceStatic | kSpaceMoving, uint32_t stop = 0, V2 facing = {}) const;
    uint32_t query_point(V2 p, float t, float radius, uint32_t layer, ObjectId self, uint32_t now) const {
        return query_segment(p, p, t, t, radius, layer, self, true, now);
    }
    // What every entry covers from frame `now` on (0x59caa0 and 0x5d0d90 ask for the time from now to 2^32): a static
    // entry, a parked ship or a leg still to be flown, each the ground its hull sweeps from a to b. `layer` 0 = a static
    // entry, on every layer.
    struct Covered {
        V2 a, b;
        SpaceHull hull;
        ObjectId id = 0;
        uint32_t layer = 0;
        uint32_t bits = 0;  // of a static entry
        V2 axis{};          // of a hull that is not round; of a leg it is the way of one frame
        float begin = 0.0f;          // the frame its leg begins
        float t0 = 0.0f, t1 = 0.0f;  // the frames in which it goes from a to b
        float slice = 1.0f;          // the frames of a slice it is tested in
        // The ground comes nearer to `p` than `reach`.
        bool within(V2 p, float reach) const { return maybe_within(p, reach) && (hull.round() || hull_within(p, reach)); }
        // The same with the hull taken for a circle, the larger one round it or the smaller one inside it.
        bool maybe_within(V2 p, float reach) const { return line_within(p, reach + hull.outer()); }
        bool surely_within(V2 p, float reach) const { return line_within(p, reach + hull.inner()); }
        float distance_to(V2 p) const { return std::sqrt(seg_point_dist_sq(a, b, p)); }  // from `p` to the line

    private:
        bool line_within(V2 p, float reach) const { return reach > 0.0f && seg_point_dist_sq(a, b, p) < reach * reach; }
        bool hull_within(V2 p, float reach) const;
    };
    // Returns every one with its edge within `reach` of `p`, and maybe others. The span is good until the next mutation or
    // call. Derived state: never saved or hashed.
    std::span<const Covered> covered_near(uint32_t now, V2 p, float reach);
    // Static entries only (no time).
    uint32_t query_static(V2 a, V2 b, float radius) const;
    struct StaticObs {
        ObjectId id = 0;
        V2 c;
        float r = 0.0f;
    };
    // Collects static obstacles matching `mask` whose circle overlaps `p` within `search_radius` (excluding `self`).
    void query_static_near(V2 p, float search_radius, ObjectId self, uint32_t mask, std::vector<StaticObs>& out) const;
    // Rasterize static entries matching `mask` into a W x H grid of cells of size `cell` starting at `origin`,
    // marking cells whose centre is strictly within `inflate + entry.r` (leaving `si` and `gi` open).
    void rasterize_static(V2 origin, float cell, int32_t W, int32_t H, float inflate, uint32_t mask, int32_t si, int32_t gi,
                          std::vector<uint8_t>& blocked) const;
    // builds the uniform-grid index query_segment uses to visit only the entries near the query. Call it from one
    // thread before parallel queries; every mutation drops it and query_segment falls back to the full scan. Each entry
    // that can pass the per-entry test is visited exactly once, with the same test, and the result is an OR of bits, so the
    // index changes no result. Derived state: never saved or hashed.
    void build_index(const ParallelFor* pf = nullptr, float min_t = -3.0e38f);  // `pf`: parallel build; `min_t`: drop pieces ending before min_t
    bool index_valid() const { return index_.valid; }

    void hash(StateHasher& h) const;
    // N1 stage 2 save / load (src/movement_save.cpp): everything (static entries and tracks by ascending id, box, look-
    // ahead window). False (unchanged) on bad data.
    void write(ByteWriter& w) const;
    bool read(ByteReader& r);

private:
    struct Static {
        V2 c;
        float r;
        uint32_t bits;
    };
    // query_segment's per-piece values (start / end frame, start point, velocity, bit) formed once in set_track
    // with the same float expressions the query used to form per call, plus the waypoints' bounding box for a cull.
    struct Piece {
        float ps = 0.0f, pe = 0.0f;
        V2 p0, pv;
        V2 axis;  // the hull's: the way, or the heading where the ship does not move
        uint32_t bit = 0;
        bool seg = false;  // a segment between two waypoints (the point moves); else before the first / after the last
    };
    struct Track {
        uint32_t layer;
        SpaceHull hull;
        uint32_t start;
        std::vector<SpaceWaypoint> wps;
        std::vector<Piece> pieces;  // derived from the fields above (make_pieces), never saved or hashed
        V2 lo, hi;                  // waypoint bounding box
        // pieces' end times are non-decreasing (no NaN): a query starts at the first piece ending at or after its window
        // (first_live) instead of walking the path's past pieces; it would skip each of them anyway (pe < t0).
        bool pe_sorted = false;
    };
    // Index of the first piece a query window starting at t0 can touch (pe >= t0); 0 when the pieces are not sorted.
    static size_t first_live(const Track& t, float t0);
    static void make_pieces(Track& t);
    // id-sorted contiguous arrays (ascending id, the order the std::maps had) instead of tree nodes: the
    // planner's inner loop walks every entry per query.
    template <class T>
    using IdVec = std::vector<std::pair<ObjectId, T>>;
    template <class V>
    static auto lower(V& v, ObjectId id) {
        return std::lower_bound(v.begin(), v.end(), id, [](const auto& e, ObjectId k) { return e.first < k; });
    }
    template <class V>
    static auto find(V& v, ObjectId id) {
        const auto it = lower(v, id);
        return it != v.end() && it->first == id ? it : v.end();
    }
    template <class T>
    static void put(IdVec<T>& v, ObjectId id, T value) {  // insert or replace, keeping the order
        const auto it = lower(v, id);
        if (it != v.end() && it->first == id) it->second = std::move(value);
        else v.emplace(it, id, std::move(value));
    }
    template <class T>
    static bool erase(IdVec<T>& v, ObjectId id) {
        const auto it = find(v, id);
        if (it == v.end()) return false;
        v.erase(it);
        return true;
    }
    struct TrackCull {
        ObjectId id = 0;
        uint32_t layer = 0;
        uint32_t track_idx = 0;  // index into tracks_
        float r = 0.0f;          // the outer one of the hull
        V2 lo, hi;
    };
    // Stationary track piece (kSpaceStatic, pv == 0, lo == hi == p0): 44 bytes, stored inline per cell (no indirection).
    struct StaticPieceHot {
        float pe, ps;
        V2 p0;
        SpaceHull hull;
        V2 axis;
        ObjectId id;
        uint32_t c0;     // first cell: x | (y << 16)
        uint32_t layer;  // tested only in bucket 5
    };
    // Moving track piece (kSpaceMoving, seg == true): 60 bytes, stored inline per cell (no indirection).
    struct MovingPieceHot {
        float pe, ps;
        V2 p0, pv;  // the hull lies along pv
        V2 lo, hi;
        SpaceHull hull;
        ObjectId id;
        uint32_t c0;     // first cell: x | (y << 16)
        uint32_t layer;  // tested only in bucket 5
    };
    struct TrackLayerGrid {
        std::vector<TrackCull> cull;
        // query_tracks_only's piece grids: static (stationary) and moving pieces separated, each cell sorted latest-ending first
        std::vector<uint32_t> sp_start;
        std::vector<StaticPieceHot> sp_hot;
        std::vector<uint32_t> mp_start;
        std::vector<MovingPieceHot> mp_hot;
        std::vector<uint32_t> whole;  // indices into cull for tracks that cannot be split
    };
    // 0: Capital, 1: Frigate, 2: Corvette, 3: Fighter, 4: SuperCapital, 5: other/multi-layer
    static constexpr size_t kTrackLayerBuckets = 6;
    // uniform grid over the entries' boxes (statics: centre +- radius + margin; tracks: waypoint box +- outer
    // radius + margin). Per kind, the entries overlapping each cell (CSR, entry index order) and each entry's first cell.
    struct Index {
        bool valid = false;
        float min_t = -3.0e38f;
        float ox = 0.0f, oy = 0.0f, inv_cell = 0.0f;
        int32_t nx = 0, ny = 0;
        std::vector<uint32_t> s_start, s_items;
        std::vector<int32_t> s_c0;  // per static entry: first cell x, first cell y
        // s_items' entries with what query_statics_only tests (copies of statics_ and s_c0), contiguous per cell
        struct StaticHot {
            V2 c;
            float r;
            uint32_t bits;
            ObjectId id;
            int32_t c0x, c0y;
        };
        std::vector<StaticHot> s_hot;
        std::array<TrackLayerGrid, kTrackLayerBuckets> t_layers;
    };
    // Cell range of [lo, hi] clamped to the grid (index_.nx / ny > 0).
    void index_cells(V2 lo, V2 hi, int32_t& x0, int32_t& y0, int32_t& x1, int32_t& y1) const;
    IdVec<Static> statics_;
    IdVec<Track> tracks_;
    Index index_;
    std::vector<Covered> covered_;  // every entry from frame covered_now_ on while covered_valid_
    uint32_t covered_now_ = 0;
    bool covered_valid_ = false;
    // Those within near_reach_ of near_at_: the units of one order ask about neighbouring points, one after the other.
    std::vector<Covered> near_;
    V2 near_at_;
    float near_reach_ = -1.0f;
    void build_covered(uint32_t now);
    void changed() { index_.valid = covered_valid_ = false; }  // every mutation drops the derived state
    V2 box_min_, box_max_;
    bool has_box_ = false;
    uint32_t window_ = 45u * 90u;
    float slice_ = 90.0f;  // frames in a slice of it
};

struct SpaceRequest {
    ObjectId self = 0;
    V2 start, goal;
    float start_heading = 0.0f;  // degrees
    float speed = 0.0f;          // units / frame
    float turn_rate = 0.0f;      // degrees / frame
    float radius = 0.0f;         // the room it keeps at its start, on the rescue route and when it is steered
    SpaceHull hull;              // what the search tests its way with; a point if it is not set
    uint32_t layer = kLayerFrigate;
    uint32_t mask = kSpaceDefaultMask;
    uint32_t now = 0;            // absolute frame of the path start
    // OI tactical: speed-change operators and facing mode.
    float accel = 0.0f;          // units / frame^2 (<= 0: = speed)
    float decel = 0.0f;
    float start_speed = -1.0f;   // at `start` (< 0: = speed)
    float end_speed = 0.0f;      // at the goal: 0, or SpaceIdleMovementSpeed with ShouldUseSpaceIdleMovement (0x597dc0)
    bool land = false;           // a land air unit: no waits, far static hits only cost, no braking at the goal
    float goal_facing = 1e18f;   // degrees; 1e18 (kNoFacing) = no final facing required
    // REMAINING_GAPS §4.2: threat mode (+0x121). On when threat_threshold != kThreatOff AND space_layer_type == 0
    // (the raw Space_Layer, None / unset: fighters and the few types tagged None; never corvettes and up).
    float threat_threshold = kThreatOff;  // order threshold T
    uint32_t space_layer_type = 0;        // raw Space_Layer (UnitDesc::space_layer_type)
    const ThreatFn* threat = nullptr;     // threat grid point query for the owner (nullptr: no grid, cost x 1)
    bool threat_mode() const { return threat_threshold != kThreatOff && space_layer_type == 0; }
};

struct SpacePath {
    bool ok = false;
    bool fallback = false;       // every try failed: straight line
    bool skipped = false;        // shorter than 40 units: no planning
    uint32_t tries = 0;
    uint32_t pushes = 0;         // total over the tries
    std::vector<SpaceWaypoint> wps;
};

struct SpaceScratch {
    struct Node {
        V2 pos;
        float heading = 0.0f, g = 0.0f, time = 0.0f, speed = 0.0f;
        int32_t parent = -1;
        uint8_t op = 0;
        float arc = 0.0f;  // ops 17 / 21 / 22: the signed sweep along the slow circle, degrees
        uint64_t key = 0;  // the visited key of (pos, heading), as push formed it (the pop reads it back)
    };
    std::vector<Node> nodes;
    RetailHeap<int32_t> heap;
    // dir_from_deg results by the angle's bits: a pure function's cache (a search asks for the same headings over
    // and over), so it changes no result. Sized on first use; never cleared.
    struct DirMemo {
        uint32_t bits = 0;
        bool used = false;
        V2 d;
    };
    std::vector<DirMemo> dirs;
    struct Visit {
        float g;
        bool closed;
        uint16_t gen = 0;  // VisitTable's: the slot is used when gen == its generation (kept in the padding: 16-byte slots)
    };
    // the visited states, an open-addressing table (probed only, never iterated, so the layout cannot change a
    // result; it replaced a std::unordered_map whose per-node allocations and clear() were a large part of a long search).
    class VisitTable {
    public:
        struct Probe {
            Visit* visit;  // non-null if key is present
            size_t slot;   // empty slot index if !visit (valid until the next mutation)
        };
        // Empties the table, sized for about `expected` keys (it still grows past that).
        void clear(size_t expected);
        Visit* find(uint64_t key);
        Probe probe(uint64_t key);
        void insert_at(size_t slot, uint64_t key, Visit v);
        void emplace(uint64_t key, Visit v);

    private:
        struct Slot {
            uint64_t key = 0;
            Visit v{0.0f, false};  // v.gen: the slot is used when v.gen == gen_
        };
        size_t slot_of(uint64_t key) const;
        void grow();
        void next_gen();  // every slot reads as empty
        std::vector<Slot> slots_;  // storage; the table uses its first n_ (a power of two), so a big search's
        size_t n_ = 0;             // storage does not make every later, small one probe a large, cold array
        uint16_t gen_ = 0;
        uint32_t shift_ = 64;  // 64 - log2(n_)
        size_t count_ = 0;
        std::vector<std::pair<uint64_t, Visit>> moving_;  // grow()'s entries in flight
    };
    VisitTable visited;
    // Reusable scratch for static_route() fallback (avoids 2.5 MB of heap allocs + zero-fills per fallback ship).
    struct StaticRouteScratch {
        std::vector<uint8_t> blocked;
        std::vector<float> g;
        std::vector<int32_t> parent;
        std::vector<uint32_t> seen_gen;
        std::vector<uint32_t> closed_gen;
        uint32_t gen = 0;
        RetailHeap<int32_t> heap;
        std::vector<V2> pts;
        std::vector<V2> pulled;
    };
    StaticRouteScratch sroute;
};

bool plan_space_path(const SpaceOccupancy& occ, const MovementConstants& k, const SpaceRequest& req, SpaceScratch& scratch,
                     SpacePath& out);
// The calling thread's planner scratch, kept between plans (its buffers stay allocated). A plan clears what it reads, so
// which scratch a plan uses never changes its result. One plan at a time per thread: never hold it across a plan.
SpaceScratch& thread_space_scratch();
// The same plan one try at a time, so plan_timed_paths can spread a long retry chain over ticks. `chain` holds what the next try
// needs of the ones before it; true: the plan is finished and `out` is its result. Only a try's cost bound is known before it
// runs: space_try_budget is the most nodes the next one adds. The rescue route after the last try is a step of its own: it
// costs about as much as that try.
struct SpaceTries {
    uint32_t done = 0;         // tries that failed
    float weight_dist = 0.0f;  // the weighting distance of the last one
    float farthest = 0.0f;     // the longest way any of them travelled
};
// What a ship keeps between the ticks that plan its path.
struct SpacePlan {
    SpaceTries tries;                    // those that failed so far
    uint32_t avoid = kSpaceDefaultMask;  // SpaceCollisionType bits, set by the order (block +0x4c)
    uint32_t since = 0;                  // the frame it began to wait for a path; another order does not begin again
    V2 asked;                            // the place its order gave it; each plan looks for a free one from here
};
uint32_t space_try_budget(const MovementConstants& k, const SpaceTries& chain);
bool plan_space_try(const SpaceOccupancy& occ, const MovementConstants& k, const SpaceRequest& req, SpaceScratch& scratch,
                    SpaceTries& chain, SpacePath& out);
// [port] Space steering mode (--space-steering): plans a 2D static/threat-aware waypoint polyline (fast direct check
// when clear of static obstacles, else 8-connected 100-unit navgrid with optional ThreatCost weighting).
bool plan_space_steering_route(const SpaceOccupancy& occ, const MovementConstants& k, const SpaceRequest& req,
                               SpaceScratch& scratch, SpacePath& out);

// Destination search (§2.4, 0x59caa0): goal if free, else biased rings starting at radius * 1.34,
// +50 per ring, 40 rings; `reserved` = other group members' destinations (with their radii),
// walked in list order; `group` = ships whose own tracks do not count, `mask` = the SpaceCollisionType
// bits that block. Returns the point used (the goal when nothing is free).
struct ReservedSpot {
    V2 pos;
    float radius = 0.0f;
};
// #1407 `start_radius` >= 0: the first ring's radius before x 1.34 (0x59caa0 param_6), unclamped; the space attack
// approach (0x417520 type 2) passes 0, so ring 0 is the goal itself and the rings grow by the increment from there.
// < 0 (default): the unit's radius, at least the clearance.
V2 find_space_destination(SpaceOccupancy& occ, const MovementConstants& k, V2 goal, V2 approach_from, float radius,
                          uint32_t layer, ObjectId self, uint32_t now, std::span<const ReservedSpot> reserved,
                          float start_radius = -1.0f, std::span<const ObjectId> group = {},
                          uint32_t mask = kSpaceDefaultMask);
// Whether that search would take `p` itself.
bool space_place_free(SpaceOccupancy& occ, const MovementConstants& k, V2 p, float radius, uint32_t layer, ObjectId self,
                      uint32_t now, uint32_t mask);
// The destinations and start delays of one order's ships of one space layer (0x5d2a60, 0x5d4730). The group keeps its
// arrangement: the ship nearest the centre goes beside the goal, every other one to the first free spot outward from it on
// its own side. `taken` = spots already given out, in and out; without `validate` only those keep a ship away.
struct SpaceGroupShip {
    ObjectId id = 0;
    V2 pos;
    float z = 0.0f;
    float radius = 0.0f, speed = 0.0f, turn_rate = 0.0f;
    float footprint = 0.0f;  // 0x3969f0: the radius of its hard extents
    uint32_t layer = 0;
    uint32_t mask = kSpaceDefaultMask;
};
struct SpaceGroupMove {
    V2 destination;
    uint32_t delay = 0;
};
std::vector<SpaceGroupMove> place_space_group(SpaceOccupancy& occ, const MovementConstants& k, V2 goal,
                                              std::span<const SpaceGroupShip> ships, uint32_t now,
                                              std::vector<ReservedSpot>& taken, bool validate);
// Where one order's ships of one space layer stop to attack `target` (0x5d2060, 0x5d31e0): side by side on an arc around
// it, on the side they come from; those that do not fit on it on a smaller one, at last behind the target. `holding` = the
// order's ships that stay where they are. `taken` as above. No spot: every arc is taken.
struct SpaceAttackShip {
    SpaceGroupShip ship;
    float yaw_deg = 0.0f;
    float stand_off = 0.0f;  // the distance it attacks from
    float nearest = 0.0f;    // its minimum attack distance
};
std::vector<std::optional<V2>> place_space_attack(SpaceOccupancy& occ, const MovementConstants& k, V2 target,
                                                  std::span<const SpaceGroupShip> holding,
                                                  std::span<const SpaceAttackShip> ships, uint32_t now,
                                                  std::vector<ReservedSpot>& taken);

struct SpacePose {
    V2 pos;
    float heading = 0.0f;
    float speed = 0.0f;
    bool done = false;  // t >= last waypoint time
};
// Hermite playback at `t` frames since the path start.
SpacePose eval_space_path(std::span<const SpaceWaypoint> wps, float t);
// [port: Gabriel, 2026-11-13] unit path lines (game HUD, display only - nothing in the sim reads it): positions along
// the playback curve of `wps` (eval_space_path), so the line shows the turns the ship flies. Each waypoint pair is cut
// into max(ceil(chord / step), ceil(heading change / 10 degrees)) pieces (1..32); the first point is wps.front().pos,
// the last wps.back().pos, and a turn in place (same position) adds no point. Empty for an empty path.
std::vector<V2> sample_space_path(std::span<const SpaceWaypoint> wps, float step);

}  // namespace alamo::tactical::movement
