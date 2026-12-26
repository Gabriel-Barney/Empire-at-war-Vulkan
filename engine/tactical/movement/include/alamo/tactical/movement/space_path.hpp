// Space navigation (docs/re/MOVEMENT.md §2).
//
// SpaceOccupancy - the object-tracking system (§2.2): static entries (SpaceObstacleBehavior
//   circles: asteroids, stations, the layer-8 static map) and per-ship tracks (the planned
//   trajectory, timestamped in frames) per SpaceLayer. Queries OR the SpaceCollisionType bits of
//   every hit, so the result does not depend on traversal order. The retail ring of 45 x 90-frame
//   time slices is an acceleration structure only (a query ORs the same entries); this port tests
//   tracks directly over the look-ahead window [now, now + count * interval] and keeps the ring
//   constants for that window. Tracks are linear between waypoints; before the first / after the
//   last waypoint the ship is stationary there (bit Static). A ship plans only around tracks of
//   its own layer plus every static entry (§2.2 "Layers").
//
// plan_space_path - kinematic time-parameterised A* (§2.1) with the retry policy of §2.4:
//   state lattice (x cell, y cell, heading bucket); cell = floor((p - start) * 1.5 / D), bucket =
//   floor(heading * (N + 1) / 360), N = MaxRotationsSpace / rotation divisor (24 -> 15 deg turn
//   steps); D = max(speed, 300 * step scale), max(50, dist / 2) when dist < 2D; turn radius
//   R = speed * (360 / turn rate) / 2pi. Operators in index order: 0 straight min(dist, D);
//   1 arc toward the goal when the heading error is in (0.01 deg, one step]; 2 / 3 arc left / right
//   one step; 4 straight to the goal (after op 1); 7 wait (100 frames at 0.2 x speed); 8 / 9 turn in
//   place to the escape headings (first expansion only, when the start overlaps an obstacle; 10 deg
//   probes up to +-180). Cost g += frames * multiplier (op 1 0.99, op 4 0.98, arcs
//   1 + 0.5 / max(1, dist_to_goal / 400), wait 0.8); h = distance / speed; f = g + w h with
//   w = 1 / heuristic divisor until the node travelled the weighting distance. Obstacle hits with
//   bits outside the mask are free; inside the mask a hit rejects the step when it involves bits
//   other than Moving and lies beyond radius * 1.2 + R from the start (and always for op 4), else the
//   step costs x MinObstacleCostSpace / CurrentPathCostCoefficientSpace. Successors outside the
//   playable box cost x OffMapCostPenalty, or are rejected when start and goal are inside and the
//   step is far from the start (and always for op 4). Open list = RetailHeap with capacity (a push
//   into a full heap is dropped); visited = hash on (cx, cy, bucket), probed only; closed states
//   re-expand only for ops 1, 4, 7, 8 when the new g is not worse; the budget counts pushes.
//   Retries (up to SpacePathingTries): from try 2 rotation divisor += 0.5, step scale += 0.5,
//   budget x 1.7, facing dropped; from try 3 weighting distance = max(prev + 0.25 * dist, best
//   progress) and heuristic divisor x 0.66; from try 4 the mask becomes Moving | Static; from try 5
//   the speed is halved. Moves shorter than 40 units skip planning.
// OI tactical (§2.1 operators): ops 5 / 6 (default mode) and 19 / 20 (facing mode) change the speed to max or
//   down to the wait speed along the heading: distance |v^2 - v0^2| / (2a), time |dv| / a (a = accel up / decel
//   down, <= 0 -> the speed: full change in one frame); op 5 needs v0 < max, op 6 v0 > wait speed. Closed states
//   re-expand only for ops 1, 4, 5, 6, 7, 8, 10, 11, 14, 15, 17-21 (the doc's list). FACING MODE (request
//   goal_facing set, try 1 only - the retries drop it): ops 10-22 (+ 23 / 24 = the escape turns on the first pop)
//   replace 0-9; goal test = goal cell AND (goal-facing bucket OR within MatchFacingDeltaSpace); h = (R x angle x
//   (FinalFacing180Penalty when angle > pi) + distance x SpecialAlignedOperatorBonus) / speed with angle = turn to
//   the goal direction + turn from it to the facing [port: one radius R]. Op 10 = full step D; 13 / 14 = arcs left /
//   right (as 2 / 3); 18 = wait (as 7). [port] geometry for the ops the doc only names: the goal-facing circles are
//   the two slow-turn circles (radius R x the wait-speed coefficient) tangent to the goal pose (left = traversed
//   counter-clockwise); 11 / 12 = straight tangent from the node onto the left / right circle, at full speed, only
//   when the node already heads along it (within one turn step), multiplier 0.6; 15 / 16 = the same at the wait
//   speed from a wait-speed node; 17 = the final arc along that circle from the tangent point onto the goal pose
//   (after 11 / 12 / 15 / 16), 21 / 22 = the same from any node lying on the left / right circle heading along it;
//   final arcs run at the wait speed with the wait-speed coefficient as multiplier, are collision-tested per turn
//   step and densified into turn-step waypoints (§2.4 "arc ops are densified").
// THREAT MODE (REMAINING_GAPS §4.2; request threat_mode()): D = ThreatExpansionDistance (600) and the operator set is
//   25-32 only: the compass table 0x140a43b80 (0,1) (1,1) (1,0) (1,-1) (0,-1) (-1,-1) (-1,0) (-1,1), not normalised;
//   d = min(distance to the goal, D), position += d x (dx, dy) (a diagonal covers d x sqrt 2), time += length / speed,
//   heading unchanged (planar port: the z := goal z step has no effect). A successor outside the playable box is
//   rejected; cost multiplier = ThreatCost::factor(successor) x the normal obstacle multiplier. [port]: the waypoint
//   heading of a compass step is its travel direction (the Hermite playback needs a tangent; the retail path
//   builder 0x597dc0 is not read for these ops). Arcs are collision-tested by their chord with
//   the radius inflated by the sagitta. When every try fails (retail outcome not traced), the port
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
#include <cstdint>
#include <map>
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

class SpaceOccupancy {
public:
    void set_box(V2 min_xy, V2 max_xy);
    bool has_box() const { return has_box_; }
    bool inside_box(V2 p) const {
        return !has_box_ || (p.x >= box_min_.x && p.x <= box_max_.x && p.y >= box_min_.y && p.y <= box_max_.y);
    }
    V2 box_min() const { return box_min_; }
    V2 box_max() const { return box_max_; }
    void set_window(uint32_t tree_count, uint32_t interval) { window_ = tree_count * interval; }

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
    void set_track(ObjectId id, uint32_t layer, float radius, uint32_t start_frame, std::vector<SpaceWaypoint> wps);
    // set_track(id, layer, radius, start_frame, {w}), refilling an existing track's storage (a parked unit's, every tick)
    void set_track_point(ObjectId id, uint32_t layer, float radius, uint32_t start_frame, const SpaceWaypoint& w);
    void clear_track(ObjectId id);

    // OR of the bits of every entry the circle (radius) swept a -> b over absolute frames [t0, t1]
    // touches. `layer`: tracks of that layer are tested; statics are tested when `with_static`, with the circle's radius
    // grown by `static_bonus` (SpaceStaticObstacleAvoidanceBonusDistance in the planner, MOVEMENT §2.2).
    uint32_t query_segment(V2 a, V2 b, float t0, float t1, float radius, uint32_t layer, ObjectId self, bool with_static,
                           uint32_t now, float static_bonus = 0.0f) const;
    // The static bits of query_segment. Entries with no bit of `want` are skipped; the walk may end once it has a bit of
    // `stop` (the result then holds it, and maybe others).
    uint32_t query_statics_only(V2 a, V2 b, float radius, ObjectId self, uint32_t want = ~0u, uint32_t stop = 0) const;
    // The track bits of query_segment. `want`: only those bits are looked for (the rest of the result is 0); `stop`: the
    // walk may end once it has found one of these (the result then holds it, and maybe others of `want`).
    uint32_t query_tracks_only(V2 a, V2 b, float t0, float t1, float radius, uint32_t layer, ObjectId self, uint32_t now,
                               uint32_t want = kSpaceStatic | kSpaceMoving, uint32_t stop = 0) const;
    uint32_t query_point(V2 p, float t, float radius, uint32_t layer, ObjectId self, uint32_t now) const {
        return query_segment(p, p, t, t, radius, layer, self, true, now);
    }
    // Every entry as it stands at frame `now`: query_point(p, now, radius, layer, self, now) != 0 exactly when some circle
    // with an id other than `self` and a matching `layer` (0 = a static entry, on every layer) has |p - c| < radius + r.
    struct Circle {
        V2 c;
        float r = 0.0f;
        ObjectId id = 0;
        uint32_t layer = 0;
    };
    // Returns every one with its edge within `reach` of `p`, and maybe others. The span is good until the next mutation or
    // call. Derived state: never saved or hashed.
    std::span<const Circle> circles_near(uint32_t now, V2 p, float reach);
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
        uint32_t bit = 0;
        bool seg = false;  // a segment between two waypoints (the point moves); else before the first / after the last
    };
    struct Track {
        uint32_t layer;
        float r;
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
        float r = 0.0f;
        V2 lo, hi;
    };
    // Stationary track piece (kSpaceStatic, pv == 0, lo == hi == p0): 32 bytes, stored inline per cell (no indirection).
    struct StaticPieceHot {
        float pe, ps;
        V2 p0;
        float r;
        ObjectId id;
        uint32_t c0;     // first cell: x | (y << 16)
        uint32_t layer;  // tested only in bucket 5
    };
    // Moving track piece (kSpaceMoving, seg == true): 56 bytes, stored inline per cell (no indirection).
    struct MovingPieceHot {
        float pe, ps;
        V2 p0, pv;
        V2 lo, hi;
        float r;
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
    // uniform grid over the entries' boxes (statics: centre +- radius + margin; tracks: waypoint box +- radius +
    // margin). Per kind, the entries overlapping each cell (CSR, entry index order) and each entry's first cell.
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
    std::vector<Circle> circles_;  // every entry at frame circles_now_ while circles_valid_
    uint32_t circles_now_ = 0;
    bool circles_valid_ = false;
    // Those within near_reach_ of near_at_: the units of one order ask about neighbouring points, one after the other.
    std::vector<Circle> near_;
    V2 near_at_;
    float near_reach_ = -1.0f;
    void build_circles(uint32_t now);
    void changed() { index_.valid = circles_valid_ = false; }  // every mutation drops the derived state
    V2 box_min_, box_max_;
    bool has_box_ = false;
    uint32_t window_ = 45u * 90u;
};

struct SpaceRequest {
    ObjectId self = 0;
    V2 start, goal;
    float start_heading = 0.0f;  // degrees
    float speed = 0.0f;          // units / frame
    float turn_rate = 0.0f;      // degrees / frame
    float radius = 0.0f;
    uint32_t layer = kLayerFrigate;
    uint32_t mask = kSpaceDefaultMask;
    uint32_t now = 0;            // absolute frame of the path start
    bool wait_operators = true;
    // OI tactical: speed-change operators and facing mode.
    float accel = 0.0f;          // units / frame^2 (<= 0: = speed)
    float decel = 0.0f;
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
        float heading = 0.0f, g = 0.0f, time = 0.0f, travelled = 0.0f, speed = 0.0f;
        int32_t parent = -1;
        uint8_t op = 0;
        // OI tactical: final arcs (ops 17 / 21 / 22): circle centre, radius (0 = not an arc) and signed sweep (deg).
        V2 arc_c;
        float arc_r = 0.0f, arc_sweep = 0.0f;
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
// SIMP sp2: the same, with the retries run in parallel through `pf` (null: serial). Try 1 runs alone; when it fails,
// tries 2..N run at once with the parameters the serial chain would give them if no try improved on try 1's best
// progress, and a try past the lowest success stops early. The tries are then walked in order like the serial loop: a
// speculative try is used only when its parameters equal the serial chain's (bit for bit), else that try and the ones
// after it run again in parallel from there. So the result (waypoints, tries, pushes, fallback) is the serial loop's
// for any worker count and timing.
bool plan_space_path(const SpaceOccupancy& occ, const MovementConstants& k, const SpaceRequest& req, SpaceScratch& scratch,
                     SpacePath& out, const ParallelFor* pf);
// plan_space_path split for tick_space: each ship's task runs try 1, then, only if that failed, retries 2..N (in
// parallel waves on `pf` once few ships remain). Output is bit-for-bit identical to plan_space_path.
struct SpaceTry1State {
    float best_progress = 0.0f;
    uint32_t pushes = 0;
    bool done = false;  // true if finished on try 1 (or skipped/invalid)
};
void plan_space_path_try1(const SpaceOccupancy& occ, const MovementConstants& k, const SpaceRequest& req, SpaceScratch& scratch,
                          SpacePath& out, SpaceTry1State& state);
bool plan_space_path_retries(const SpaceOccupancy& occ, const MovementConstants& k, const SpaceRequest& req, SpaceScratch& scratch,
                             const SpaceTry1State& state, SpacePath& out, const ParallelFor* pf);
// [port] Space steering mode (--space-steering): plans a 2D static/threat-aware waypoint polyline (fast direct check
// when clear of static obstacles, else 8-connected 100-unit navgrid with optional ThreatCost weighting).
bool plan_space_steering_route(const SpaceOccupancy& occ, const MovementConstants& k, const SpaceRequest& req,
                               SpaceScratch& scratch, SpacePath& out);

// Destination search (§2.4, 0x59caa0): goal if free, else biased rings starting at radius * 1.34,
// +50 per ring, 40 rings; `reserved` = other group members' destinations (with their radii),
// walked in list order. Returns the point used (the goal when nothing is free).
struct ReservedSpot {
    V2 pos;
    float radius = 0.0f;
};
// #1407 `start_radius` >= 0: the first ring's radius before x 1.34 (0x59caa0 param_6), unclamped; the space attack
// approach (0x417520 type 2) passes 0, so ring 0 is the goal itself and the rings grow by the increment from there.
// < 0 (default): the unit's radius, at least the clearance.
V2 find_space_destination(SpaceOccupancy& occ, const MovementConstants& k, V2 goal, V2 approach_from, float radius,
                          uint32_t layer, ObjectId self, uint32_t now, std::span<const ReservedSpot> reserved,
                          float start_radius = -1.0f);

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
