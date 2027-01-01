// alamo_tactical_movement tests (no framework; non-zero exit on failure).
// S7 movement & pathing (docs/re/MOVEMENT.md): heap tie rules, movement classes, grid + stamping,
// region decomposition vs a cell BFS, land paths on random mazes (validity, reachability,
// near-optimality, determinism), smoothing and clearance, locomotion, formations, collision
// helpers, the collision-object layer (priority sort, crowd refresh, cancellation, budget fallback) and group moves, space occupancy / planner / Hermite playback, the space
// fighter locomotor (legacy docs/re/FIGHTER_FLYING.md: primitives, cell grids, Moving, squadron orbit, attack run, dogfight lock), determinism across
// 1 / 4 / N threads with golden CRCs, and (ALAMO_FOC_DATA) every shipped land and space map.
#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "alamo/test/fake_world.hpp"
#include "alamo/core/bytes.hpp"
#include "alamo/core/crc_dump.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/core/sim_rng.hpp"
#include "alamo/tactical/movement/movement_system.hpp"
#include "alamo/test/land_battle.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"
#include "alamo/test/thread_parallel_for.hpp"

#ifdef ALAMO_MOVEMENT_HAVE_TERRAIN
#include <filesystem>
#include <fstream>

#include "alamo/core/file_provider.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/object_types.hpp"
#include "alamo/tactical/movement/ted_grid.hpp"
#endif
#if defined(ALAMO_MOVEMENT_HAVE_DATA) && defined(ALAMO_MOVEMENT_HAVE_TERRAIN)
#include "alamo/core/hash.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/object_types.hpp"
#include "alamo/tactical/movement/ted_grid.hpp"
#include "alamo/vfs/vfs.hpp"
#define MOVEMENT_REAL_DATA 1
#endif

using namespace alamo;
using namespace alamo::tactical::movement;

using ::alamo::test::g_fail;

static ParallelFor make_thread_pf(unsigned threads) { return ::alamo::test::make_thread_parallel_for(threads); }

// ---------------------------------------------------------------- helpers
static PassabilityGrid random_maze(uint32_t w, uint32_t h, uint32_t seed, int32_t wall_pct) {
    PassabilityGrid g;
    g.init(w, h);
    SimRng rng(seed);
    std::vector<uint32_t> v(static_cast<size_t>(w) * h, kPassClear);
    // Random blobs of walls / water / steep.
    const uint32_t blobs = w * h * static_cast<uint32_t>(wall_pct) / 400;
    for (uint32_t b = 0; b < blobs; ++b) {
        const int32_t cx = rng.range_int(0, static_cast<int32_t>(w) - 1), cy = rng.range_int(0, static_cast<int32_t>(h) - 1);
        const int32_t r = rng.range_int(0, 2);
        const int32_t kind = rng.range_int(0, 9);
        const uint32_t bits = kind < 6 ? kPassImpassable : (kind < 8 ? kPassWater : kPassSteep);
        for (int32_t y = cy - r; y <= cy + r; ++y)
            for (int32_t x = cx - r; x <= cx + r; ++x)
                if (x >= 0 && y >= 0 && x < static_cast<int32_t>(w) && y < static_cast<int32_t>(h)) v[static_cast<size_t>(y) * w + static_cast<size_t>(x)] = bits;
    }
    g.set_base(v);
    return g;
}

// 4-connected BFS component labels over covered cells (x < w-1, y < h-1) passable for mask.
static std::vector<int32_t> cell_components(const PassabilityGrid& g, uint32_t mask) {
    const int32_t W = static_cast<int32_t>(g.width()), H = static_cast<int32_t>(g.height());
    std::vector<int32_t> c(static_cast<size_t>(W) * static_cast<size_t>(H), -1);
    int32_t next = 0;
    std::deque<std::pair<int32_t, int32_t>> q;
    for (int32_t y = 0; y < H - 1; ++y) {
        for (int32_t x = 0; x < W - 1; ++x) {
            if (c[static_cast<size_t>(y * W + x)] >= 0 || !g.passable_cell(x, y, mask)) continue;
            c[static_cast<size_t>(y * W + x)] = next;
            q.push_back({x, y});
            while (!q.empty()) {
                auto [px, py] = q.front();
                q.pop_front();
                const int32_t dx[4] = {1, -1, 0, 0}, dy[4] = {0, 0, 1, -1};
                for (int k = 0; k < 4; ++k) {
                    const int32_t nx = px + dx[k], ny = py + dy[k];
                    if (nx < 0 || ny < 0 || nx >= W - 1 || ny >= H - 1) continue;
                    if (c[static_cast<size_t>(ny * W + nx)] >= 0 || !g.passable_cell(nx, ny, mask)) continue;
                    c[static_cast<size_t>(ny * W + nx)] = next;
                    q.push_back({nx, ny});
                }
            }
            ++next;
        }
    }
    return c;
}

// 8-connected (no corner cutting) Dijkstra distance in world units between cell centres.
static float octile_distance(const PassabilityGrid& g, uint32_t mask, int32_t sx, int32_t sy, int32_t tx, int32_t ty) {
    const int32_t W = static_cast<int32_t>(g.width()), H = static_cast<int32_t>(g.height());
    std::vector<float> d(static_cast<size_t>(W) * static_cast<size_t>(H), 3e38f);
    RetailHeap<int32_t> heap;
    d[static_cast<size_t>(sy * W + sx)] = 0.0f;
    heap.push(0.0f, sy * W + sx);
    while (!heap.empty()) {
        auto it = heap.pop();
        const int32_t ci = it.value;
        if (it.f > d[static_cast<size_t>(ci)]) continue;
        const int32_t cx = ci % W, cy = ci / W;
        if (cx == tx && cy == ty) return it.f * kCellSize;
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx) {
                if (!dx && !dy) continue;
                const int32_t nx = cx + dx, ny = cy + dy;
                if (!g.passable_cell(nx, ny, mask)) continue;
                if (dx && dy && (!g.passable_cell(cx + dx, cy, mask) || !g.passable_cell(cx, cy + dy, mask))) continue;
                const float nd = it.f + ((dx && dy) ? 1.41421356f : 1.0f);
                if (nd < d[static_cast<size_t>(ny * W + nx)]) {
                    d[static_cast<size_t>(ny * W + nx)] = nd;
                    heap.push(nd, ny * W + nx);
                }
            }
    }
    return -1.0f;
}

static bool path_valid(const PassabilityGrid& g, const std::vector<V2>& p, uint32_t mask, size_t from = 0) {
    for (size_t i = from + 1; i < p.size(); ++i)
        if (!segment_passable(g, p[i - 1], p[i], mask)) return false;
    return true;
}

static UnitDesc land_unit(ObjectId id, V2 pos, int32_t cls, float speed, float radius, int32_t ucc) {
    UnitDesc d;
    d.id = id;
    d.pos = pos;
    d.max_speed = speed;
    d.turn_rate = 10.0f;
    d.movement_class = cls;
    d.collision_class = ucc;
    d.radius = radius;
    d.type_name = "TEST_UNIT";
    return d;
}

// ---------------------------------------------------------------- 1. heap
static void test_heap() {
    RetailHeap<int> h;
    h.push(1.0f, 10);
    h.push(1.0f, 11);
    h.push(1.0f, 12);
    // Root 10; on pop, 12 moves to the root and does not sift (left child 11 is not strictly smaller).
    CHECK(h.pop().value == 10);
    CHECK(h.pop().value == 12);
    CHECK(h.pop().value == 11);
    // A pushed equal key never rises above an existing equal key.
    RetailHeap<int> h2;
    h2.push(2.0f, 1);
    h2.push(1.0f, 2);
    h2.push(1.0f, 3);
    CHECK(h2.pop().value == 2);
    CHECK(h2.pop().value == 3);
    CHECK(h2.pop().value == 1);
    // Right child replaces the left only when strictly smaller.
    RetailHeap<int> h3;
    for (int i = 0; i < 7; ++i) h3.push(static_cast<float>(i / 2), i);
    std::vector<int> order;
    while (!h3.empty()) order.push_back(h3.pop().value);
    CHECK((order == std::vector<int>{0, 1, 3, 2, 5, 4, 6}));
    // Capacity: a push into a full heap is dropped.
    RetailHeap<int> h4(2);
    CHECK(h4.push(1.0f, 1) && h4.push(2.0f, 2) && !h4.push(0.0f, 3));
    CHECK(h4.size() == 2 && h4.pop().value == 1);
    // Random stress: pops are non-decreasing.
    RetailHeap<int> h5;
    SimRng r(7);
    for (int i = 0; i < 2000; ++i) h5.push(static_cast<float>(r.range_int(0, 50)), i);
    float last = -1.0f;
    bool sorted = true;
    while (!h5.empty()) {
        const float f = h5.pop().f;
        sorted = sorted && f >= last;
        last = f;
    }
    CHECK(sorted);
}

// ---------------------------------------------------------------- 2. movement classes
static const char* kVanillaDefs = R"(<?xml version="1.0" ?>
<MovementClassType>
	<Infantry> Clear | Shield | InfantryOnly </Infantry>
	<InfantryNoShield> Clear | InfantryOnly </InfantryNoShield>
	<Wheeled> Clear | Shield </Wheeled>
	<WheeledNoShield> Clear </WheeledNoShield>
	<Walker> Clear | Shield </Walker>
	<WalkerNoShield> Clear </WalkerNoShield>
	<Tracked> Clear | Shield </Tracked>
	<TrackedNoShield> Clear </TrackedNoShield>
	<Flying> Clear | Steep | Water | RebelWall | EmpireWall | Shield | Obstacle | InfantryOnly </Flying>
	<Hover> Clear | Water | Shield </Hover>
	<HoverNoShield> Clear | Water </HoverNoShield>
	<LargeWalker> Clear | RebelWall | Shield </LargeWalker>
	<LargeWalkerNoShield> Clear | RebelWall </LargeWalkerNoShield>
	<Space> Clear | Steep | Obstacle | Water | RebelWall | EmpireWall | Shield | InfantryOnly </Space>
	<Lancet> Clear | Water | RebelWall | EmpireWall | Shield | InfantryOnly | Steep</Lancet>
	<Spotter> Clear | Shield | InfantryOnly | Water </Spotter>
	<LargeHover> Clear | EmpireWall | Shield | Water </LargeHover>
	<BombingRun> Clear | Steep | Obstacle | Water | RebelWall | EmpireWall | Shield | InfantryOnly | Impassable</BombingRun>
</MovementClassType>)";

static void test_classes() {
    MovementClassTable vanilla;
    MovementClassTable loaded;
    for (int32_t c = 0; c < 18; ++c) loaded.set_mask(c, 0);
    CHECK(loaded.load_xml(kVanillaDefs));
    for (int32_t c = 0; c < 18; ++c) CHECK(loaded.mask(c) == vanilla.mask(c));
    CHECK(vanilla.mask(-1) == kPassClear);
    CHECK(vanilla.mask(0) == (kPassClear | kPassShield | kPassInfantryOnly));
    CHECK(vanilla.mask(17) == 0x1FFu);
    CHECK(passable(kPassClear, vanilla.mask(7)));
    CHECK(!passable(kPassWater, vanilla.mask(7)));
    CHECK(passable(kPassWater, vanilla.mask(9)));
    CHECK(!passable(kPassInfantryOnly, vanilla.mask(7)) && passable(kPassInfantryOnly, vanilla.mask(0)));
    CHECK(!passable(kOutOfRangeCell, vanilla.mask(17)));
    uint32_t bits = 0;
    CHECK(!parse_passability_bits("Clear | Bogus", bits));
    CHECK(parse_passability_bits(" clear|WATER ", bits) && bits == (kPassClear | kPassWater));
}

// ---------------------------------------------------------------- 3. grid
#ifdef ALAMO_MOVEMENT_HAVE_TERRAIN
// #334 (the world reader 0x3b8cd0, case 0x104 [H]): a map with only the legacy 0x104 chunk - one byte per cell, x outer and y
// from h - 1 down - seeds the grid's base bits 0 -> Clear, 1 -> Steep, 2 -> Obstacle, anything else -> 0xFFFFFFFF.
static void test_legacy_passability_grid() {
    terrain::MapData map;
    map.terrain.present = true;
    map.terrain.width = 3;
    map.terrain.height = 2;
    map.legacy_passability = {1, 0, 0, 2, 7, 0};  // x0: (0,1) Steep (0,0) Clear; x1: (1,1) Clear (1,0) Obstacle; x2: (2,1) 7
    const PassabilityGrid g = grid_from_map(map);
    std::printf("legacy 0x104 grid (#334): (0,1) %#x (0,0) %#x (1,0) %#x (2,1) %#x\n", g.base(0, 1), g.base(0, 0), g.base(1, 0),
                g.base(2, 1));
    CHECK(g.base(0, 1) == kPassSteep && g.base(0, 0) == kPassClear && g.base(1, 1) == kPassClear && g.base(1, 0) == kPassObstacle &&
          g.base(2, 1) == 0xFFFFFFFFu && g.base(2, 0) == kPassClear);
}
#endif

static void test_grid() {
    CHECK(world_to_cell(-10.0f) == 0 && world_to_cell(9.99f) == 0 && world_to_cell(10.0f) == 1 && world_to_cell(-10.01f) == -1);
    PassabilityGrid g;
    g.init(32, 32);
    CHECK(g.effective(0, 0) == kPassClear && g.effective(-1, 0) == kOutOfRangeCell && g.effective(32, 0) == kOutOfRangeCell);
    g.set_base(3, 3, kPassWater);
    CHECK(g.effective(3, 3) == kPassWater);
    g.set_base(4, 4, kPassClear | kPassSteep);  // any non-Clear bit clears Clear
    CHECK(g.effective(4, 4) == kPassSteep);
    // Playable box (#334, 0x3b8cd0 [H]): cell centres on or outside the edge -> Obstacle (cell 2's centre is 40, 25's 500).
    g.set_playable_box({40.0f, 40.0f}, {500.0f, 500.0f});
    CHECK(g.effective(1, 5) == kPassObstacle && g.effective(2, 5) == kPassObstacle && g.effective(3, 5) == kPassClear &&
          g.effective(24, 5) == kPassClear && g.effective(25, 5) == kPassObstacle && g.effective(26, 5) == kPassObstacle);
    CHECK(g.effective(10, 2) == kPassObstacle && g.effective(10, 3) == kPassClear && g.effective(10, 25) == kPassObstacle);
    g.clear_playable_box();
    // Stamping: a 40 x 20 footprint at (200, 200), yaw 0, offset -half.
    const uint64_t v0 = g.version();
    ObstacleFootprint fp = make_footprint({200.0f, 200.0f}, 0.0f, 40.0f, 20.0f, -20.0f, -10.0f, 0, 0, 1.0f, 0);
    const uint32_t n = g.stamp(77, fp);
    CHECK(n == 6);  // x 180..220 (cells 9, 10, 11) x y 190..210 (cells 10, 11)
    CHECK(g.effective(10, 10) == kPassObstacle && g.effective(9, 10) == kPassObstacle && g.effective(11, 11) == kPassObstacle);
    CHECK(g.effective(12, 10) == kPassClear && g.version() != v0);
    // Overlapping stamp with another bit, then unstamp the first: exact restore.
    ObstacleFootprint fp2 = make_footprint({220.0f, 200.0f}, 90.0f, 20.0f, 20.0f, -10.0f, -10.0f, 0, 0, 1.0f, kPassRebelWall);
    CHECK(g.stamp(78, fp2) > 0);
    CHECK(g.effective(11, 10) == (kPassObstacle | kPassRebelWall));
    CHECK(g.unstamp(77));
    CHECK(g.effective(11, 10) == kPassRebelWall && g.effective(9, 10) == kPassClear);
    CHECK(g.unstamp(78) && !g.unstamp(78));
    CHECK(g.effective(11, 10) == kPassClear);
    // S8 t13 (MOVEMENT §1.3 "Unstamp", corrected): every unstamp recomputes the cell from base | the remaining occupants'
    // bits, in any order, also when the removed occupant shared a bit with a remaining one. Checked against a grid
    // stamped with only the remaining occupants.
    {
        const ObstacleFootprint a = make_footprint({200.0f, 200.0f}, 0.0f, 40.0f, 40.0f, -20.0f, -20.0f, 0, 0, 1.0f,
                                                   kPassObstacle | kPassRebelWall);
        const ObstacleFootprint b = make_footprint({210.0f, 200.0f}, 0.0f, 40.0f, 40.0f, -20.0f, -20.0f, 0, 0, 1.0f, kPassShield);
        const ObstacleFootprint c = make_footprint({190.0f, 210.0f}, 0.0f, 40.0f, 40.0f, -20.0f, -20.0f, 0, 0, 1.0f, kPassObstacle);
        const ObstacleFootprint* fps[3] = {&a, &b, &c};
        const uint32_t orders[6][3] = {{0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};
        bool same = true;
        for (const auto& ord : orders) {
            PassabilityGrid live;
            live.init(32, 32);
            live.set_base(10, 10, kPassSteep);
            for (uint32_t k = 0; k < 3; ++k) live.stamp(static_cast<ObjectId>(k + 1), *fps[k]);
            for (uint32_t removed = 0; removed < 3; ++removed) {
                live.unstamp(static_cast<ObjectId>(ord[removed] + 1));
                PassabilityGrid ref;  // only the occupants still stamped
                ref.init(32, 32);
                ref.set_base(10, 10, kPassSteep);
                for (uint32_t k = removed + 1; k < 3; ++k) ref.stamp(static_cast<ObjectId>(ord[k] + 1), *fps[ord[k]]);
                for (int32_t y = 0; y < 32; ++y)
                    for (int32_t x = 0; x < 32; ++x) same = same && live.effective(x, y) == ref.effective(x, y);
            }
        }
        CHECK(same);
        PassabilityGrid two;  // a shared bit stays while one holder remains; the other's own bit leaves
        two.init(32, 32);
        two.stamp(1, a);
        two.stamp(3, c);
        CHECK(two.effective(10, 10) == (kPassObstacle | kPassRebelWall) && two.unstamp(1) && two.effective(10, 10) == kPassObstacle);
    }
    // stamp_all (cells sampled through a ParallelFor, here one that runs the entries back to front) gives the
    // grid and stamps of the stamp() loop, also with a fine-tune ray, a repeated id and an id stamped before.
    {
        std::vector<std::pair<ObjectId, ObstacleFootprint>> list;
        for (uint32_t k = 0; k < 9; ++k) {
            ObstacleFootprint f = make_footprint({60.0f + 25.0f * static_cast<float>(k), 150.0f + 7.0f * static_cast<float>(k)},
                                                 static_cast<float>(k) * 35.0f, 50.0f, 30.0f, -25.0f, -15.0f, 0, 0, 1.0f,
                                                 k % 2 ? kPassRebelWall : 0u);
            if (k % 3 == 0) f.fine_tune = [](V2 p) { return (static_cast<int32_t>(p.x / 10.0f) + static_cast<int32_t>(p.y / 10.0f)) % 2 == 0; };
            list.emplace_back(static_cast<ObjectId>(k == 7 ? 2 : k), std::move(f));
        }
        const ParallelFor backwards = [](uint32_t n, uint32_t, const RangeFn& fn) {
            for (uint32_t i = n; i-- > 0;) fn(i, i + 1);
        };
        PassabilityGrid ser, par;
        for (PassabilityGrid* q : {&ser, &par}) {
            q->init(32, 32);
            q->set_base(8, 9, kPassSteep);
            q->stamp(4, make_footprint({40.0f, 40.0f}, 0.0f, 30.0f, 30.0f, -15.0f, -15.0f, 0, 0, 1.0f, 0));
        }
        std::vector<uint32_t> counts;
        for (const auto& [id, f] : list) counts.push_back(ser.stamp(id, f));
        CHECK(par.stamp_all(list, backwards) == counts);
        bool same = ser.stamped_ids() == par.stamped_ids();
        for (const ObjectId id : ser.stamped_ids()) {
            const auto a = ser.stamp_cells(id), b = par.stamp_cells(id);
            same = same && std::equal(a.begin(), a.end(), b.begin(), b.end());
        }
        const auto ea = ser.effective_values(), eb = par.effective_values();
        CHECK(same && std::equal(ea.begin(), ea.end(), eb.begin(), eb.end()));
        // stamp() with a ParallelFor (the fine-tune samples' rays through it, here back to front) stamps the same
        // cells as the serial stamp().
        PassabilityGrid one;
        one.init(32, 32);
        one.set_base(8, 9, kPassSteep);
        one.stamp(4, make_footprint({40.0f, 40.0f}, 0.0f, 30.0f, 30.0f, -15.0f, -15.0f, 0, 0, 1.0f, 0));
        std::vector<uint32_t> counts_pf;
        for (const auto& [id, f] : list) counts_pf.push_back(one.stamp(id, f, backwards));
        bool same_pf = counts_pf == counts && ser.stamped_ids() == one.stamped_ids();
        for (const ObjectId id : ser.stamped_ids()) {
            const auto a = ser.stamp_cells(id), b = one.stamp_cells(id);
            same_pf = same_pf && std::equal(a.begin(), a.end(), b.begin(), b.end());
        }
        const auto ec = one.effective_values();
        CHECK(same_pf && std::equal(ea.begin(), ea.end(), ec.begin(), ec.end()));
    }
    // Rotated footprint: 60 x 10 at yaw 90 covers a vertical strip.
    ObstacleFootprint fp3 = make_footprint({300.0f, 300.0f}, 90.0f, 60.0f, 10.0f, 0.0f, -5.0f, 0, 0, 1.0f, 0);
    g.stamp(79, fp3);
    CHECK(g.effective(15, 15) == kPassObstacle && g.effective(15, 18) == kPassObstacle && g.effective(18, 15) == kPassClear);
    // per-object cell query (0x59efa0) and rekey (map placement stamp -> object id).
    CHECK(g.occupies(79, 15, 15) && g.occupies(79, 15, 18) && !g.occupies(79, 18, 15) && !g.occupies(79, 16, 15));
    CHECK(g.occupies_world(79, {300.0f, 330.0f}) && !g.occupies_world(79, {340.0f, 300.0f}));
    CHECK(!g.occupies(80, 15, 15) && !g.occupies(79, -1, 15) && !g.occupies(79, 15, 99));
    CHECK(g.stamp_cells(79).size() == 4 && g.stamp_cells(80).empty());  // y 300..360: cells 15..18 of column 15
    {
        ObstacleFootprint wall = make_footprint({100.0f, 100.0f}, 0.0f, 40.0f, 20.0f, -20.0f, -10.0f, 0, 0, 1.0f, 0);
        PassabilityGrid a, b;
        a.init(32, 32);
        b.init(32, 32);
        a.stamp(-5, wall);  // map placement 4
        b.stamp(12, wall);  // stamped under the object id directly
        b.stamp(-6, wall);
        a.stamp(-6, wall);
        const uint64_t va = a.version();
        CHECK(a.occupies(-5, 5, 5) && !a.occupies(12, 5, 5));
        CHECK(!a.rekey(-5, -5) && !a.rekey(-9, 13) && !a.rekey(-5, -6));  // same id, unknown id, target taken
        CHECK(a.rekey(-5, 12));
        CHECK(a.occupies(12, 5, 5) && !a.occupies(-5, 5, 5) && !a.stamped(-5) && a.stamped(12) && a.version() == va);
        StateHasher ha, hb;
        a.hash(ha);
        b.hash(hb);
        CHECK(ha.digest() == hb.digest());  // same as stamping under the object id
        CHECK(a.unstamp(12) && a.effective(5, 5) == kPassObstacle && a.unstamp(-6) && a.effective(5, 5) == kPassClear);
    }
    {  // stamped ids ascending (placement ids first); a footprint on no cell is still a stamp (stamped, no cells)
        PassabilityGrid z;
        z.init(16, 16);
        const ObstacleFootprint off = make_footprint({-400.0f, 100.0f}, 0.0f, 20.0f, 20.0f, -10.0f, -10.0f, 0, 0, 1.0f, 0);
        const ObstacleFootprint on = make_footprint({100.0f, 100.0f}, 0.0f, 20.0f, 20.0f, -10.0f, -10.0f, 0, 0, 1.0f, 0);
        const uint64_t zv = z.version();
        CHECK(z.stamp(30, off) == 0 && z.stamped(30) && z.stamp_cells(30).empty() && !z.occupies(30, 0, 5) && z.version() == zv);
        CHECK(z.stamp(4, on) > 0 && z.stamp(-2, on) > 0);
        CHECK((z.stamped_ids() == std::vector<ObjectId>{-2, 4, 30}));
        CHECK(z.unstamp(30) && z.unstamp(4) && z.effective(5, 5) == kPassObstacle && (z.stamped_ids() == std::vector<ObjectId>{-2}));
    }
    {  // space static entries handed from a placement id to the object id
        SpaceOccupancy occ;
        occ.add_static(-4, {10.0f, 20.0f}, 50.0f, kSpaceStatic);
        occ.add_static(9, {500.0f, 0.0f}, 5.0f, kSpaceStatic);
        CHECK(!occ.rekey_static(-4, -4) && !occ.rekey_static(-7, 12) && !occ.rekey_static(-4, 9));  // same, unknown, taken
        CHECK(occ.rekey_static(-4, 12) && !occ.has_static(-4) && occ.has_static(12));
        V2 c{};
        float r = 0.0f;
        uint32_t bits = 0;
        CHECK(occ.static_entry(12, c, r, bits) && c.x == 10.0f && c.y == 20.0f && r == 50.0f && bits == kSpaceStatic);
        CHECK(!occ.static_entry(-4, c, r, bits));
        CHECK((occ.query_static({40.0f, 20.0f}, {40.0f, 20.0f}, 1.0f) & kSpaceStatic) != 0);
        CHECK(occ.remove_static(12) && occ.query_static({40.0f, 20.0f}, {40.0f, 20.0f}, 1.0f) == 0);
    }
    // Water rule: a low object over water does not block.
    PassabilityGrid gw;
    gw.init(16, 16);
    gw.set_base(5, 5, kPassWater);
    gw.set_water_height(10.0f);
    ObstacleFootprint low = make_footprint({100.0f, 100.0f}, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0, 0, 1.0f, 0);
    low.terrain_z = 0.0f;
    low.obstacle_height = 2.0f;
    CHECK(gw.stamp(1, low) == 0 && gw.effective(5, 5) == kPassWater);
    low.obstacle_height = 20.0f;
    CHECK(gw.stamp(1, low) == 1 && gw.effective(5, 5) == (kPassWater | kPassObstacle));
}

// ---------------------------------------------------------------- 4. regions
// #109: MovementSystem::set_grid with a region map built elsewhere (the battle setup's job) gives the world set_grid's own
// build; a map built for other masks is not adopted (the world builds its own).
static void test_set_grid_prebuilt_regions() {
    MovementConfig mc;
    mc.mode = MoveMode::Land;
    const std::vector<uint32_t> masks = mc.classes.distinct_masks();
    const std::vector<uint32_t> fewer(masks.begin(), masks.end() - 1);
    const PassabilityGrid g = random_maze(61, 47, 4, 30);
    MovementSystem own(mc), adopted(mc), other(mc);
    own.set_grid(g);
    RegionMap rm, rf;
    rm.build(g, masks);
    rf.build(g, fewer);
    adopted.set_grid(g, std::move(rm), masks);
    other.set_grid(g, std::move(rf), fewer);
    for (const MovementSystem* w : {&adopted, &other}) {
        const RegionMap& a = own.regions();
        const RegionMap& b = w->regions();
        bool same = a.region_count() == b.region_count() && a.grid_version() == b.grid_version();
        for (int32_t y = 0; y < 47 && same; ++y)
            for (int32_t x = 0; x < 61 && same; ++x) {
                same = a.region_at(x, y) == b.region_at(x, y);
                for (const uint32_t m : masks)
                    same = same && a.mask_slot(m) == b.mask_slot(m) && a.component_at(a.mask_slot(m), x, y) == b.component_at(b.mask_slot(m), x, y) &&
                           a.clearance(a.mask_slot(m), x, y) == b.clearance(b.mask_slot(m), x, y);
            }
        CHECK(same);
    }
}

static void test_regions() {
    const MovementClassTable cls;
    const auto masks = cls.distinct_masks();
    for (uint32_t seed = 1; seed <= 6; ++seed) {
        const uint32_t W = 40 + seed * 7, H = 35 + seed * 5;
        PassabilityGrid g = random_maze(W, H, seed, 30);
        RegionMap rm;
        rm.build(g, masks);
        bool uniform = true, uncovered_ok = true, sym = true, aspect_ok = true;
        for (int32_t y = 0; y < static_cast<int32_t>(H); ++y)
            for (int32_t x = 0; x < static_cast<int32_t>(W); ++x) {
                const int32_t r = rm.region_at(x, y);
                if (x == static_cast<int32_t>(W) - 1 || y == static_cast<int32_t>(H) - 1) {
                    uncovered_ok = uncovered_ok && r == -1;
                    continue;
                }
                if (r < 0 || !rm.region(r).contains(x, y) || rm.region(r).bits != g.effective(x, y)) uniform = false;
            }
        for (uint32_t r = 0; r < rm.region_count(); ++r) {
            const Region& R = rm.region(static_cast<int32_t>(r));
            if (R.w > 2 * R.h || R.h > 2 * R.w) aspect_ok = false;
            if ((R.w == 1 && R.h == 2) || (R.w == 2 && R.h == 1)) aspect_ok = false;
            for (int32_t n : rm.neighbors(static_cast<int32_t>(r))) {
                const auto back = rm.neighbors(n);
                if (std::find(back.begin(), back.end(), static_cast<int32_t>(r)) == back.end()) sym = false;
            }
        }
        CHECK(uniform && uncovered_ok && sym && aspect_ok);
        // Region components == cell components (covered cells), for every mask.
        for (uint32_t mask : masks) {
            const int32_t slot = rm.mask_slot(mask);
            const auto cc = cell_components(g, mask);
            bool same = true;
            std::vector<int32_t> map_a(W * H, -2), map_b(W * H, -2);
            for (int32_t y = 0; y + 1 < static_cast<int32_t>(H); ++y)
                for (int32_t x = 0; x + 1 < static_cast<int32_t>(W); ++x) {
                    const int32_t a = cc[static_cast<size_t>(y) * W + static_cast<size_t>(x)];
                    const int32_t b = rm.component_at(slot, x, y);
                    if ((a < 0) != (b < 0)) {
                        same = false;
                        continue;
                    }
                    if (a < 0) continue;
                    if (map_a[static_cast<size_t>(a)] == -2) map_a[static_cast<size_t>(a)] = b;
                    if (map_b[static_cast<size_t>(b)] == -2) map_b[static_cast<size_t>(b)] = a;
                    if (map_a[static_cast<size_t>(a)] != b || map_b[static_cast<size_t>(b)] != a) same = false;
                }
            CHECK(same);
        }
        // Clearance: 0 on blocked cells, >= 10 next to one.
        const int32_t slot = rm.mask_slot(cls.mask(7));
        bool clear_ok = true;
        for (int32_t y = 0; y < static_cast<int32_t>(H); ++y)
            for (int32_t x = 0; x < static_cast<int32_t>(W); ++x) {
                const float c = rm.clearance(slot, x, y);
                if (!g.passable_cell(x, y, cls.mask(7)) ? c != 0.0f : c < 10.0f) clear_ok = false;
            }
        CHECK(clear_ok);
    }
}

// ---------------------------------------------------------------- 5. land paths
static void test_land_paths() {
    const MovementClassTable cls;
    const auto masks = cls.distinct_masks();
    uint32_t total = 0, reachable = 0, ok_paths = 0, valid = 0, near_opt = 0, unreachable_fail = 0, deterministic = 0;
    double ratio_sum = 0.0;
    float worst = 0.0f;
    for (uint32_t seed = 11; seed <= 16; ++seed) {
        const uint32_t W = 64, H = 64;
        PassabilityGrid g = random_maze(W, H, seed, 12);
        RegionMap rm;
        rm.build(g, masks);
        LandPathScratch sc;
        SimRng r(seed * 31);
        const uint32_t mask = cls.mask(seed % 2 ? 7 : 0);
        const auto cc = cell_components(g, mask);
        for (int k = 0; k < 100; ++k) {
            const int32_t sx = r.range_int(0, static_cast<int32_t>(W) - 2), sy = r.range_int(0, static_cast<int32_t>(H) - 2);
            const int32_t tx = r.range_int(0, static_cast<int32_t>(W) - 2), ty = r.range_int(0, static_cast<int32_t>(H) - 2);
            if (!g.passable_cell(sx, sy, mask) || !g.passable_cell(tx, ty, mask)) continue;
            ++total;
            const V2 s = cell_center(sx, sy) + V2{3.0f, -4.0f}, t = cell_center(tx, ty) + V2{-2.0f, 5.0f};
            const bool reach = cc[static_cast<size_t>(sy) * W + static_cast<size_t>(sx)] == cc[static_cast<size_t>(ty) * W + static_cast<size_t>(tx)];
            LandPathRequest q;
            q.start = s;
            q.goal = t;
            q.mask = mask;
            q.snap_goal = false;
            LandPath p;
            const bool ok = find_land_path(g, rm, q, sc, p);
            if (!reach) {
                if (!ok) ++unreachable_fail;
                continue;
            }
            ++reachable;
            if (!ok) continue;
            ++ok_paths;
            if (path_valid(g, p.points, mask) && p.points.front() == s && p.points.back() == t) {
                ++valid;
            } else {
                std::printf("invalid path seed %u (%zu points):", seed, p.points.size());
                for (size_t i = 0; i < p.points.size(); ++i) {
                    const bool segok = i == 0 || segment_passable(g, p.points[i - 1], p.points[i], mask);
                    std::printf(" %s(%.3f,%.3f)", segok ? "" : "!", static_cast<double>(p.points[i].x), static_cast<double>(p.points[i].y));
                }
                std::printf("\n");
            }
            const float ref = octile_distance(g, mask, sx, sy, tx, ty);
            const float len = path_length(p.points);
            if (ref > 0.0f) {
                const float ratio = len / (ref + kCellSize);
                ratio_sum += ratio;
                worst = std::max(worst, ratio);
                if (ratio <= 1.35f) ++near_opt;
            } else {
                ++near_opt;
            }
            LandPath p2;
            find_land_path(g, rm, q, sc, p2);
            if (p2.points == p.points) ++deterministic;
        }
    }
    std::printf("land paths: %u queries, %u reachable, %u found, %u valid, %u near-optimal (mean ratio %.3f, worst %.3f), "
                "%u unreachable rejected, %u deterministic\n",
                total, reachable, ok_paths, valid, near_opt, reachable ? ratio_sum / reachable : 0.0, static_cast<double>(worst),
                unreachable_fail, deterministic);
    CHECK(total > 100 && ok_paths == reachable && valid == ok_paths && deterministic == ok_paths);
    CHECK(unreachable_fail + reachable == total);
    CHECK(near_opt * 100 >= ok_paths * 95);

    // Smoothing: open field -> straight line; L corridor -> one corner.
    PassabilityGrid open;
    open.init(64, 64);
    RegionMap rmo;
    rmo.build(open, masks);
    LandPathScratch sc;
    LandPathRequest q;
    q.start = {25.0f, 33.0f};
    q.goal = {1100.0f, 900.0f};
    q.mask = cls.mask(7);
    LandPath p;
    CHECK(find_land_path(open, rmo, q, sc, p) && p.points.size() == 2);
    PassabilityGrid corr;
    corr.init(64, 64);
    std::vector<uint32_t> v(64 * 64, kPassImpassable);
    for (size_t x = 2; x < 50; ++x) v[5 * 64 + x] = kPassClear;   // horizontal corridor y = 5
    for (size_t y = 5; y < 50; ++y) v[y * 64 + 49] = kPassClear;  // vertical corridor x = 49
    corr.set_base(v);
    RegionMap rmc;
    rmc.build(corr, masks);
    q.start = cell_center(3, 5);
    q.goal = cell_center(49, 45);
    CHECK(find_land_path(corr, rmc, q, sc, p));
    if (!(path_valid(corr, p.points, q.mask) && p.points.size() == 3)) {
        std::printf("corridor path (%zu, valid %d):", p.points.size(), path_valid(corr, p.points, q.mask) ? 1 : 0);
        for (V2 pt : p.points) std::printf(" (%.1f,%.1f)", static_cast<double>(pt.x), static_cast<double>(pt.y));
        std::printf("\n");
    }
    CHECK(path_valid(corr, p.points, q.mask) && p.points.size() == 3);
    // Unsmoothed region path is longer in vertices.
    q.smooth = false;
    LandPath raw;
    CHECK(find_land_path(corr, rmc, q, sc, raw) && raw.points.size() >= p.points.size() && path_valid(corr, raw.points, q.mask));
    // Cell A* variant.
    q.smooth = true;
    q.use_cell_astar = true;
    LandPath pc;
    CHECK(find_land_path(corr, rmc, q, sc, pc) && path_valid(corr, pc.points, q.mask) && pc.points.size() == 3);
    // Goal snapping: a blocked goal snaps to the nearest reachable cell.
    q.use_cell_astar = false;
    q.goal = cell_center(55, 30);
    CHECK(find_land_path(corr, rmc, q, sc, p) && path_valid(corr, p.points, q.mask));
    CHECK(world_to_cell(p.goal_used.x) == 49 && world_to_cell(p.goal_used.y) == 30);

    // Clearance: a 1-cell gap in a wall (short) vs a wide detour.
    PassabilityGrid cg;
    cg.init(80, 80);
    std::vector<uint32_t> cv(80 * 80, kPassClear);
    for (int y = 0; y < 70; ++y) cv[static_cast<size_t>(y) * 80 + 40] = kPassImpassable;  // wall x = 40, open above y = 70
    cv[static_cast<size_t>(20) * 80 + 40] = kPassClear;                                   // 1-cell gap at y = 20
    cg.set_base(cv);
    RegionMap rmg;
    rmg.build(cg, masks);
    LandPathRequest qc;
    qc.start = cell_center(30, 20);
    qc.goal = cell_center(50, 20);
    qc.mask = cls.mask(7);
    LandPath small;
    CHECK(find_land_path(cg, rmg, qc, sc, small) && path_length(small.points) < 450.0f);
    qc.clearance_radius = 30.0f;
    qc.goal = cell_center(50, 60);  // detour length within 1.4x
    qc.start = cell_center(30, 60);
    LandPath big;
    CHECK(find_land_path(cg, rmg, qc, sc, big) && path_valid(cg, big.points, qc.mask));
    CHECK(big.clearance_replanned);
    bool kept_clear = true;
    const int32_t slot = rmg.mask_slot(qc.mask);
    for (size_t i = 1; i < big.points.size(); ++i) {
        walk_cells(big.points[i - 1], big.points[i], [&](int32_t x, int32_t y) {
            if (rmg.clearance(slot, x, y) < 30.0f && std::abs(y - 60) > 2) kept_clear = false;
            return true;
        });
    }
    CHECK(kept_clear);
    std::printf("clearance: small-unit path %.0f, large-unit path %.0f (%zu points)\n", static_cast<double>(path_length(small.points)),
                static_cast<double>(path_length(big.points)), big.points.size());
}

// ---------------------------------------------------------------- 6. locomotion
static void test_locomotion() {
    // Unit kinematics.
    LandMotion m;
    m.pos = {0.0f, 0.0f};
    m.path = {{0.0f, 0.0f}, {100.0f, 0.0f}, {100.0f, 100.0f}};
    m.next = 1;
    LocomotorParams p;
    p.max_speed = 4.0f;
    p.accel = 0.5f;
    p.decel = 1.0f;
    p.turn_rate = 15.0f;
    p.mask = kPassClear;
    float prev_speed = 0.0f;
    bool accel_ok = true, arrived = false;
    int frames = 0;
    for (; frames < 400 && !arrived; ++frames) {
        const WalkResult r = walk_step(m, p, 3.0e38f, nullptr);
        if (m.speed > prev_speed + p.accel + 1e-5f || m.speed > p.max_speed + 1e-5f) accel_ok = false;
        prev_speed = m.speed;
        arrived = r.arrived;
    }
    // s78n t26.4 (MOVEMENT 3.5.2 C): no snap - the unit arrives at 0x15 where it stands, past the last line (or within 5
    // before it); it turns at 15 degrees a frame at the corner and travels along its facing
    std::printf("locomotion: arrived after %d frames at (%.4f, %.4f)\n", frames, static_cast<double>(m.pos.x), static_cast<double>(m.pos.y));
    CHECK(arrived && accel_ok && m.speed == 0.0f && m.state == LocoState::WalkStopped && m.next == 3);
    CHECK(m.pos.y > 95.0f && std::fabs(m.pos.x - 100.0f) < 16.0f);  // the swing: under the turn radius v / R = 4 / 15deg = 15.3
    CHECK(frames > 50 && frames < 90);  // 200 units at <= 4 / frame with accel ramp
    // two-sided. Along the last segment (+y, the last line y = 100): from 5 before it (0x15) to the coast
    // past it, v^2 / (2a) = 16 / 2 = 8; across (+x), the swing lies outside the corner (x >= 100) and under the turn radius
    // v / R = 4 / (15 deg in rad) = 15.28. The run is a pure function of its inputs, so the end point and the frame count
    // are also checked as measured.
    std::printf("locomotion: end (%.6f, %.6f)\n", static_cast<double>(m.pos.x), static_cast<double>(m.pos.y));
    CHECK(m.pos.y >= 95.0f && m.pos.y <= 100.0f + 8.0f && m.pos.x >= 100.0f && m.pos.x <= 100.0f + 4.0f / (15.0f * kDegToRad));
    CHECK(frames == 57 && std::fabs(m.pos.x - 111.2592f) < 1e-3f && std::fabs(m.pos.y - 98.6733f) < 1e-3f);
    // Passability check before commit: a blocked cell stops the unit.
    PassabilityGrid g;
    g.init(16, 16);
    g.set_base(5, 0, kPassImpassable);
    LandMotion b;
    b.pos = {40.0f, 0.0f};
    b.path = {{40.0f, 0.0f}, {200.0f, 0.0f}};
    b.next = 1;
    bool blocked = false;
    for (int i = 0; i < 60 && !blocked; ++i) blocked = walk_step(b, p, 3.0e38f, &g).blocked;
    CHECK(blocked && b.pos.x < 90.0f && g.passable_world(b.pos, kPassClear));
    // Speed cap 0 holds the unit.
    LandMotion c = m;
    c.path = {{100.0f, 100.0f}, {300.0f, 100.0f}};
    c.next = 1;
    c.state = LocoState::WalkStopped;
    walk_step(c, p, 0.0f, nullptr);
    CHECK(c.pos == m.pos);
}

// ---------------------------------------------------------------- 7. formations
static void test_formations() {
    MovementConstants k;
    std::vector<FormationMember> m;
    // Two clusters of 30 big units each, far apart.
    for (int i = 0; i < 60; ++i) {
        FormationMember f;
        f.id = 100 + i;
        f.pos = (i % 2 ? V2{5000.0f, 5000.0f} : V2{0.0f, 0.0f}) + V2{static_cast<float>(i % 7) * 30.0f, static_cast<float>(i / 7) * 30.0f};
        f.radius = 30.0f;
        f.max_speed = 2.0f;
        m.push_back(f);
    }
    const auto buckets = kmeans_buckets(m, k.max_formation_area);
    bool pure = true;
    for (const auto& b : buckets) {
        const bool far = m[b[0]].pos.x > 2000.0f;
        for (uint32_t i : b) pure = pure && ((m[i].pos.x > 2000.0f) == far);
    }
    CHECK(buckets.size() >= 2 && pure);

    // Rank / rows (MOVEMENT §4.3 item 1 and its "Correction, s78n t19" [H]: the rank key 0x3749d0 is the attack range):
    // hero first, shortest range in front, left/right order kept. The max speeds run the other way and are not read.
    std::vector<FormationMember> s;
    const float ranges[8] = {3.0f, 1.0f, 2.0f, 1.0f, 3.0f, 2.0f, 2.5f, 1.0f};
    for (int i = 0; i < 8; ++i) {
        FormationMember f;
        f.id = 10 + i;
        f.pos = {static_cast<float>(i) * 40.0f, 0.0f};  // laterally spread along +x
        f.attack_range = ranges[i];
        f.max_speed = 4.0f - ranges[i];
        f.radius = 8.0f;
        f.spacing = 1.0f;
        f.type_name = i % 2 ? "Unit_B" : "unit_a";
        s.push_back(f);
    }
    s[4].hero = true;
    std::vector<uint32_t> all{0, 1, 2, 3, 4, 5, 6, 7};
    const auto ranked = rank_members(s, all);
    CHECK(ranked.front().member == 4);  // hero first
    // 4 distinct non-hero ranges (1, 2, 2.5, 3) -> tolerance grows to 15 (range units): one rank behind the hero.
    bool one_rank = true;
    for (size_t i = 1; i < ranked.size(); ++i) one_rank = one_rank && ranked[i].rank == 1;
    CHECK(one_rank);
    const V2 fwd{0.0f, 1.0f};  // moving +y: right = +x
    const auto slots = layout_formation(s, all, fwd, k);
    CHECK(slots.size() == 8 && slots[0].member == 4 && slots[0].row == 0);
    // Lateral order within each row follows the units' current x (left/right order kept).
    bool order_kept = true;
    for (size_t i = 1; i < slots.size(); ++i)
        if (slots[i].row == slots[i - 1].row && !(s[slots[i].member].pos.x > s[slots[i - 1].member].pos.x && slots[i].lateral > slots[i - 1].lateral))
            order_kept = false;
    CHECK(order_kept);
    // Distinct slots.
    bool distinct = true;
    for (size_t i = 0; i < slots.size(); ++i)
        for (size_t j = i + 1; j < slots.size(); ++j)
            if (std::fabs(slots[i].lateral - slots[j].lateral) < 1.0f && std::fabs(slots[i].back - slots[j].back) < 1.0f) distinct = false;
    CHECK(distinct);
    // With fewer distinct ranges (no tolerance growth) the shortest range is in front (the slower units are behind).
    for (int i = 0; i < 8; ++i) {
        s[static_cast<size_t>(i)].attack_range = i < 4 ? 300.0f : 100.0f;
        s[static_cast<size_t>(i)].max_speed = i < 4 ? 1.0f : 2.0f;
    }
    s[4].hero = false;
    const auto r2 = rank_members(s, all);
    CHECK(s[r2.front().member].attack_range == 100.0f && r2.front().rank == 0 && r2.back().rank == 1);
    // Equal range ties: case-insensitive type name, then id.
    CHECK(s[r2[0].member].type_name == "unit_a" || s[r2[0].member].type_name == "Unit_B");
    // Real ranges (infantry 100 / 150, tank 300, artillery 600 / 800): five ranks for every tolerance up to the cap, rows
    // front to back by range - the infantry in front, the artillery at the back (each member in its own rank's row here).
    {
        const float rr[5] = {800.0f, 100.0f, 300.0f, 600.0f, 150.0f};
        std::vector<FormationMember> rm;
        for (int i = 0; i < 5; ++i) {
            FormationMember f;
            f.id = 40 + i;
            f.pos = {static_cast<float>(i) * 40.0f, 0.0f};
            f.attack_range = rr[i];
            f.max_speed = 1.0f + static_cast<float>(i);
            f.radius = 8.0f;
            f.spacing = 1.0f;
            rm.push_back(f);
        }
        const std::vector<uint32_t> five{0, 1, 2, 3, 4};
        const auto rk = rank_members(rm, five);
        CHECK(rk.size() == 5 && rk[0].member == 1 && rk[1].member == 4 && rk[2].member == 2 && rk[3].member == 3 && rk[4].member == 0);
        CHECK(rk[0].rank == 0 && rk[4].rank == 4);
        const auto sl = layout_formation(rm, five, fwd, k);
        bool front_to_back = sl.size() == 5;
        for (size_t i = 0; i + 1 < sl.size() && front_to_back; ++i)
            front_to_back = rm[sl[i].member].attack_range < rm[sl[i + 1].member].attack_range && sl[i].back < sl[i + 1].back;
        CHECK(front_to_back);
        // RankKey::MaxSpeed (the [port] space key) ranks by speed: member 0 (speed 1) in front
        CHECK(rank_members(rm, five, RankKey::MaxSpeed).front().member == 0);
    }
    // Recruitment: a Solo seed stays alone; far units are not recruited.
    std::vector<FormationMember> rec(4);
    for (int i = 0; i < 4; ++i) {
        rec[static_cast<size_t>(i)].id = i;
        rec[static_cast<size_t>(i)].pos = {static_cast<float>(i) * 50.0f, 0.0f};
        rec[static_cast<size_t>(i)].collision_class = 7;
    }
    rec[3].pos = {2000.0f, 0.0f};
    std::vector<uint32_t> b{0, 1, 2, 3};
    const auto forms = split_into_formations(rec, b, k);
    CHECK(forms.size() == 2);
    rec[1].grouping = kGroupingSolo;
    CHECK(split_into_formations(rec, b, k).size() >= 3);
    CHECK(formation_side_correction(0.05f) == 0.0f && formation_side_correction(3.1f) == 0.1f && formation_side_correction(-3.1f) == -0.1f);
}

// ---------------------------------------------------------------- 7b. double-click move (legacy docs/re/P1_DOUBLE_CLICK_MOVE.md §4)
static void test_double_click() {
    CHECK(kMoveFlagAttackMove == 0x01 && kMoveFlagGuardMove == 0x02 && kMoveFlagPlayerOrder == 0x04 && kMoveFlagDoubleClick == 0x80);
    MovementConstants k;
    CHECK(k.double_click_move_max_speed_ratio == 1.25f);
    // Recruitment test: symmetric ratio against the seed; zero-speed candidates are not tested.
    std::vector<FormationMember> m(5);
    const float sp[5] = {2.0f, 2.5f, 2.6f, 1.5f, 0.0f};  // seed 2.0: 2.5 ok (1.25), 2.6 no, 1.5 no (1.333), 0 ok
    for (size_t i = 0; i < 5; ++i) {
        m[i].id = static_cast<ObjectId>(i);
        m[i].max_speed = sp[i];
        m[i].collision_class = 7;
    }
    const float xs[5] = {0.0f, -10.0f, 10.0f, -20.0f, 20.0f};  // centroid 0: member 0 seeds
    for (size_t i = 0; i < 5; ++i) m[i].pos = {xs[i], 0.0f};
    const std::vector<uint32_t> b{0, 1, 2, 3, 4};
    CHECK(split_into_formations(m, b, k).size() == 1);  // no speed test without 0x80
    const auto f = split_into_formations(m, b, k, {}, k.double_click_move_max_speed_ratio);
    // {0, 1, 4}; then 2 seeds (nearest the centroid) and rejects 3 (2.6 / 1.5 > 1.25).
    CHECK(f.size() == 3 && (f[0] == std::vector<uint32_t>{0, 1, 4}) && (f[1] == std::vector<uint32_t>{2}));

    // System: 3 fast (speeder-like, 3.0) + 3 slow (walker-like, 1.0) vehicles side by side on an open grid.
    const auto run = [](uint8_t flags, int32_t cls, std::vector<UnitView>& out) {
        MovementSystem sys{MovementConfig{}};
        PassabilityGrid g;
        g.init(80, 80);
        sys.set_grid(std::move(g));
        for (uint32_t i = 0; i < 6; ++i)
            CHECK(sys.add_unit(land_unit(static_cast<ObjectId>(1 + i), cell_center(10 + static_cast<int32_t>(i) * 2, 10), cls,
                                         i % 2 ? 1.0f : 3.0f, 12.0f, kUccVehicle)));
        SimRng rng(77);
        MoveOrder o;
        o.units = sys.unit_ids();
        o.destination = cell_center(10, 60);
        o.flags = flags;
        sys.move(o, rng, 0);
        out.clear();
        for (ObjectId id : sys.unit_ids()) out.push_back(sys.view(id));
    };
    std::vector<UnitView> plain, dbl;
    run(kMoveFlagPlayerOrder, 7, plain);
    run(kMoveFlagPlayerOrder | kMoveFlagDoubleClick, 7, dbl);
    bool one = true, bands = true;
    float slow = 3.0e38f, fast = 0.0f;  // effective speeds (land mode multiplier applied)
    for (const UnitView& v : plain) {
        slow = std::min(slow, v.max_speed);
        fast = std::max(fast, v.max_speed);
    }
    CHECK(fast > slow * k.double_click_move_max_speed_ratio);
    for (const UnitView& v : plain) one = one && v.formation_speed == slow;  // one formation at the slowest speed
    for (const UnitView& v : dbl) bands = bands && v.formation_speed == v.max_speed;  // fast and slow bands
    CHECK(one && bands);
    // mov1 t05 (BKR1_RE_ANSWERS Q3 [H]): the destination check 0x439360 ranks every Land-layer formation (+0x22c ->
    // FormationClass +0x23c), whatever its movement class: without 0x80 one formation (rank 0); with 0x80 the fast band
    // gets rank 0 (0x43b420, fastest first). Every unit of the order shares one coordinator (0x426140).
    for (const int32_t cls : {static_cast<int32_t>(MovementClass::LargeHover), 0}) {
        run(kMoveFlagPlayerOrder, cls, plain);
        run(kMoveFlagPlayerOrder | kMoveFlagDoubleClick, cls, dbl);
        bool idx_plain = true, idx_dbl = true, coord = plain[0].coord_id != 0;
        float fast_h = 0.0f;
        for (const UnitView& v : dbl) fast_h = std::max(fast_h, v.max_speed);
        for (const UnitView& v : plain) idx_plain = idx_plain && v.form_rank == 0;
        for (const UnitView& v : dbl) idx_dbl = idx_dbl && v.form_rank == (v.max_speed == fast_h ? 0 : 1);
        for (const UnitView& v : dbl) coord = coord && v.coord_id == dbl[0].coord_id;
        CHECK(idx_plain && idx_dbl && coord);
    }
}

// ---------------------------------------------------------------- 7c. recruitment across classes (s78n t26 review round 2)
// MOVEMENT §4.2 step 2 item 4 [H]: a candidate joins when it has the seed's locomotor kind (vf +0x240 / +0x238), both are
// zone-connected to the destination and a straight line or a path <= 1.4 x the distance joins it to the nearest member;
// the movement masks need not agree (§4.3.1 item 7 (c): the formation's class is the 0x4779e0 class of the mask
// intersection). So two infantry squads and a tank one formation: one formation id, the slowest member's speed.
static void test_formation_recruit() {
    const auto run = [](const std::vector<UnitDesc>& units, const std::vector<uint32_t>* walls, std::vector<UnitView>& out) {
        MovementSystem sys{MovementConfig{}};
        PassabilityGrid g;
        g.init(80, 80);
        if (walls) g.set_base(*walls);
        sys.set_grid(std::move(g));
        for (const UnitDesc& d : units) CHECK(sys.add_unit(d));
        SimRng rng(77);
        MoveOrder o;
        o.units = sys.unit_ids();
        o.destination = cell_center(12, 60);
        o.flags = kMoveFlagPlayerOrder;
        sys.move(o, rng, 0);
        out.clear();
        for (ObjectId id : sys.unit_ids()) out.push_back(sys.view(id));
    };
    const int32_t kInf = static_cast<int32_t>(MovementClass::Infantry), kTracked = static_cast<int32_t>(MovementClass::Tracked);
    std::vector<UnitDesc> mixed{land_unit(1, cell_center(10, 10), kInf, 1.5f, 8.0f, kUccInfantry),
                                land_unit(2, cell_center(12, 10), kInf, 1.5f, 8.0f, kUccInfantry),
                                land_unit(3, cell_center(14, 10), kTracked, 1.0f, 12.0f, kUccVehicle)};
    std::vector<UnitView> v;
    run(mixed, nullptr, v);
    bool one = v.size() == 3 && v[0].form_id != 0;
    float slow = 3.0e38f;
    for (const UnitView& x : v) slow = std::min(slow, x.max_speed);
    for (const UnitView& x : v) one = one && x.form_id == v[0].form_id && x.formation_speed == slow && x.has_goal;
    std::printf("  recruitment: infantry x2 + tracked -> form ids %u %u %u, formation speed %.4f (slowest %.4f)\n", v[0].form_id,
                v[1].form_id, v[2].form_id, static_cast<double>(v[0].formation_speed), static_cast<double>(slow));
    CHECK(one);
    // A flying unit (locomotor kind 2) beside them is not recruited by the ground seed: a formation of its own.
    std::vector<UnitDesc> air = mixed;
    UnitDesc fl = land_unit(4, cell_center(13, 11), static_cast<int32_t>(MovementClass::Flying), 3.0f, 8.0f, kUccVehicle);
    fl.locomotor = LocomotorKind::Flying;
    air.push_back(fl);
    run(air, nullptr, v);
    CHECK(v.size() == 4 && v[0].form_id == v[1].form_id && v[1].form_id == v[2].form_id && v[3].form_id != v[0].form_id);
    // A wall between two tanks 80 apart (within 100) with the way round > 1.4 x 80: no line, no short path -> two formations;
    // a gap in the wall next to them (a path <= 1.4 x the distance) -> one formation.
    std::vector<uint32_t> wall(80 * 80, kPassClear);
    for (int y = 0; y < 40; ++y) wall[static_cast<size_t>(y) * 80 + 12] = kPassImpassable;  // x = 12, open from y = 40
    std::vector<UnitDesc> two{land_unit(1, cell_center(10, 10), kTracked, 1.0f, 12.0f, kUccVehicle),
                              land_unit(2, cell_center(14, 10), kTracked, 1.0f, 12.0f, kUccVehicle)};
    run(two, &wall, v);
    const bool split = v.size() == 2 && v[0].form_id != v[1].form_id;
    wall[static_cast<size_t>(11) * 80 + 12] = kPassClear;  // a 1-cell gap at y = 11
    wall[static_cast<size_t>(12) * 80 + 12] = kPassClear;
    run(two, &wall, v);
    const bool joined = v.size() == 2 && v[0].form_id == v[1].form_id;
    std::printf("  recruitment: wall without a near gap -> split %d; a gap beside them -> joined %d\n", split ? 1 : 0, joined ? 1 : 0);
    CHECK(split && joined);
}

// ---------------------------------------------------------------- 8. collision helpers
static void test_collision_helpers() {
    CHECK(collision_classes_interact(kUccInfantry, kUccVehicle));
    CHECK(!collision_classes_interact(kUccLowObstacle, kUccVehicle) && collision_classes_interact(kUccLowObstacle, kUccInfantry));
    CHECK(!collision_classes_interact(kUccMediumObstacle, kUccGiantVehicle) && collision_classes_interact(kUccHighObstacle, kUccGiantVehicle));
    float t = 0.0f;
    CHECK(predict_moving_contact({0, 0}, {2, 0}, {100, 0}, {-2, 0}, 10.0f, 45.0f, t) && std::fabs(t - 22.5f) < 1e-3f);
    CHECK(!predict_moving_contact({0, 0}, {2, 0}, {100, 50}, {-2, 0}, 10.0f, 45.0f, t));
    CHECK(!predict_moving_contact({0, 0}, {-2, 0}, {100, 0}, {2, 0}, 10.0f, 45.0f, t));
    const std::vector<V2> path{{0, 0}, {100, 0}, {100, 100}};
    const float d = path_contact_distance({0, 0}, path, 1, {100, 50}, 10.0f, 1000.0f);
    CHECK(std::fabs(d - 140.0f) < 1e-3f);
    CHECK(path_contact_distance({0, 0}, path, 1, {300, 300}, 10.0f, 1000.0f) < 0.0f);
    CHECK(overlap_ratio({0, 0}, 10, {30, 0}, 10) == 0.0f && std::fabs(overlap_ratio({0, 0}, 10, {10, 0}, 10) - 0.5f) < 1e-6f);
    {  // s78n t18 (MOVEMENT 5.3.1): footprint rectangles and the three contact tests
        const auto nearf = [](float x, float y, float eps = 1e-4f) { return std::fabs(x - y) <= eps; };
        const FootRect r1 = foot_rect({0.0f, 0.0f}, 0.0f, 10.0f, 5.0f);
        // R(rect, n) = |a . n| hx + |b . n| hy
        CHECK(nearf(foot_extent(r1, {1.0f, 0.0f}), 10.0f) && nearf(foot_extent(r1, {0.0f, 1.0f}), 5.0f));
        const FootRect r2 = foot_rect({12.0f, 0.0f}, 0.0f, 10.0f, 5.0f);
        // overlap coefficient: x axis 1 - 12 / 20, y axis 1 -> 0.4; gap 0
        CHECK(foot_overlap(r1, r2) && nearf(foot_overlap_coefficient(r1, r2), 0.4f) && foot_gap(r1, r2) == 0.0f);
        const FootRect r3 = foot_rect({25.0f, 0.0f}, 0.0f, 10.0f, 5.0f);
        CHECK(!foot_overlap(r1, r3) && foot_overlap_coefficient(r1, r3) == 0.0f && nearf(foot_gap(r1, r3), 5.0f));
        const FootRect touch = foot_rect({20.0f, 0.0f}, 0.0f, 10.0f, 5.0f);  // touching counts as overlap; coefficient 0
        CHECK(foot_overlap(r1, touch) && foot_overlap_coefficient(r1, touch) == 0.0f && foot_gap(r1, touch) == 0.0f);
        const FootRect r4 = foot_rect({12.0f, 0.0f}, 90.0f, 10.0f, 5.0f);  // turned: its x extent is 5 -> 1 - 12 / 15
        CHECK(nearf(foot_overlap_coefficient(r1, r4), 0.2f, 1e-3f));
        CHECK(nearf(foot_overlap_coefficient(r1, r1), 1.0f));
        // directional radius rho = hy + (hx - hy) cos^2
        CHECK(foot_rho(10.0f, 5.0f, 1.0f) == 10.0f && foot_rho(10.0f, 5.0f, 0.0f) == 5.0f &&
              nearf(foot_rho(10.0f, 5.0f, 0.70710678f), 7.5f));
        // the swept point against a radius running linearly r0 -> r1
        CHECK(std::fabs(foot_swept_contact({-100.0f, 0.0f}, {100.0f, 0.0f}, 18.0f, 18.0f) - 0.82) < 1e-6);
        CHECK(foot_swept_contact({-10.0f, 0.0f}, {100.0f, 0.0f}, 18.0f, 18.0f) == 0.0);       // already inside
        CHECK(foot_swept_contact({-100.0f, 30.0f}, {200.0f, 0.0f}, 18.0f, 18.0f) < 0.0);      // passes 30 to the side
        CHECK(std::fabs(foot_swept_contact({-100.0f, 0.0f}, {0.0f, 0.0f}, 0.0f, 200.0f) - 0.5) < 1e-6);  // the radius grows
        // MovingVsStopped: a (10, 5) mover along +x; head-on against an (8, 4) box end-on: hx_a + hx_b = 18 -> 82;
        // against its side (the box turned 90 degrees): hx_a + hy_b = 14 -> 86
        const std::vector<V2> px{{0.0f, 0.0f}, {200.0f, 0.0f}};
        const V2 ha{10.0f, 5.0f};
        CHECK(nearf(foot_path_contact({0.0f, 0.0f}, px, 1, ha, foot_rect({100.0f, 0.0f}, 0.0f, 8.0f, 4.0f), 1000.0f), 82.0f, 1e-2f));
        CHECK(nearf(foot_path_contact({0.0f, 0.0f}, px, 1, ha, foot_rect({100.0f, 0.0f}, 90.0f, 8.0f, 4.0f), 1000.0f), 86.0f, 1e-2f));
        CHECK(foot_path_contact({0.0f, 0.0f}, px, 1, ha, foot_rect({100.0f, 0.0f}, 0.0f, 8.0f, 4.0f), 80.0f) < 0.0f);  // beyond the look-ahead
        // beside the path: hy_a + hy_b = 9 abeam, a little more ahead of abeam (the cos^2 blend): 8.5 touches, 10.5 not
        CHECK(foot_path_contact({0.0f, 0.0f}, px, 1, ha, foot_rect({100.0f, 8.5f}, 0.0f, 8.0f, 4.0f), 1000.0f) >= 0.0f);
        CHECK(foot_path_contact({0.0f, 0.0f}, px, 1, ha, foot_rect({100.0f, 10.5f}, 0.0f, 8.0f, 4.0f), 1000.0f) < 0.0f);
        // turning in place: one zero-length segment at the mover's position
        CHECK(foot_path_contact({0.0f, 0.0f}, px, 1, ha, foot_rect({17.0f, 0.0f}, 0.0f, 8.0f, 4.0f), 1000.0f, 0.0f) == 0.0f);
        CHECK(foot_path_contact({0.0f, 0.0f}, px, 1, ha, foot_rect({19.0f, 0.0f}, 0.0f, 8.0f, 4.0f), 1000.0f, 0.0f) < 0.0f);
        // #713 (ApproximationSmoothCosAngle, 0x505fe0's thinning): the path bends 2.3 degrees at (100, 0) toward +y (dot
        // 0.9992). A box 10.5 above the bend is missed by the unthinned approximation (abeam at 10.5, as above); thinned at
        // FoC's 0.9962 the bend point goes, the sweep runs (0, 0) -> (200, 4) and passes 8.5 from it (contact). A stricter
        // value (0.9999) keeps the bend and misses it again.
        // ledger: verifies GameConstants.ApproximationSmoothCosAngle
        {
            const std::vector<V2> bent{{0.0f, 0.0f}, {100.0f, 0.0f}, {200.0f, 4.0f}};
            const FootRect box = foot_rect({100.0f, 10.5f}, 0.0f, 8.0f, 4.0f);
            const float plain = foot_path_contact({0.0f, 0.0f}, bent, 1, ha, box, 1000.0f, kNoFacing, 2.0f);
            const float foc = foot_path_contact({0.0f, 0.0f}, bent, 1, ha, box, 1000.0f, kNoFacing, 2.0f, 0.9962f);
            const float strict = foot_path_contact({0.0f, 0.0f}, bent, 1, ha, box, 1000.0f, kNoFacing, 2.0f, 0.9999f);
            std::printf("  #713 approximation thinning: unthinned %.2f, 0.9962 %.2f, 0.9999 %.2f\n", static_cast<double>(plain),
                        static_cast<double>(foc), static_cast<double>(strict));
            CHECK(plain < 0.0f && foc >= 0.0f && strict < 0.0f);
            // a straight path: thinning keeps only the end point and gives the unthinned answer
            CHECK(nearf(foot_path_contact({0.0f, 0.0f}, px, 1, ha, foot_rect({100.0f, 0.0f}, 0.0f, 8.0f, 4.0f), 1000.0f, kNoFacing, 2.0f, 0.9962f),
                        82.0f, 1e-2f));
        }
        // MovingVsMoving: two (5, 5) movers head-on at speed 2 each, 100 apart: touch at 10 after 22.5 frames (< 45);
        // 300 apart: not inside 45 frames, inside 90
        const std::vector<V2> pp{{0.0f, 0.0f}, {400.0f, 0.0f}};
        const auto track = [](V2 pos, float yaw, const std::vector<V2>& path, float hx, float hy) {
            FootTrack t;
            t.pos = pos;
            t.yaw = yaw;
            t.path = path;
            t.next = 1;
            t.speed = 2.0f;
            t.max_speed = 2.0f;
            t.hx = hx;
            t.hy = hy;
            return t;
        };
        const std::vector<V2> q1{{100.0f, 0.0f}, {-300.0f, 0.0f}}, q2{{300.0f, 0.0f}, {-100.0f, 0.0f}};
        CHECK(foot_moving_contact(track({0.0f, 0.0f}, 0.0f, pp, 5.0f, 5.0f), track({100.0f, 0.0f}, 180.0f, q1, 5.0f, 5.0f), 45));
        CHECK(!foot_moving_contact(track({0.0f, 0.0f}, 0.0f, pp, 5.0f, 5.0f), track({300.0f, 0.0f}, 180.0f, q2, 5.0f, 5.0f), 45));
        CHECK(foot_moving_contact(track({0.0f, 0.0f}, 0.0f, pp, 5.0f, 5.0f), track({300.0f, 0.0f}, 180.0f, q2, 5.0f, 5.0f), 90));
        // lane rule: (10, 5) movers passing on parallel lines 12 apart keep their side radius hy (5 + 5 < 12): no contact;
        // 9 apart they touch
        const std::vector<V2> l12{{100.0f, 12.0f}, {-300.0f, 12.0f}}, l9{{100.0f, 9.0f}, {-300.0f, 9.0f}};
        CHECK(!foot_moving_contact(track({0.0f, 0.0f}, 0.0f, pp, 10.0f, 5.0f), track({100.0f, 12.0f}, 180.0f, l12, 10.0f, 5.0f), 45));
        CHECK(foot_moving_contact(track({0.0f, 0.0f}, 0.0f, pp, 10.0f, 5.0f), track({100.0f, 9.0f}, 180.0f, l9, 10.0f, 5.0f), 45));
        // neither moves: the rectangle overlap
        FootTrack s1 = track({0.0f, 0.0f}, 0.0f, pp, 10.0f, 5.0f), s2 = track({12.0f, 0.0f}, 0.0f, pp, 10.0f, 5.0f);
        s1.next = s2.next = 2;
        CHECK(foot_moving_contact(s1, s2, 45));
        s2.pos = {25.0f, 0.0f};
        CHECK(!foot_moving_contact(s1, s2, 45));
    }
    // (the dynamic local pathfinder: test_path_around)
    // Crush victims.
    const std::vector<Box2> crushers{{{0, 0}, {10, 10}}};
    const std::vector<Box2> victims{{{20, 20}, {30, 30}}, {{5, 5}, {6, 6}}, {{9, -5}, {12, 0}}};
    const auto hit = find_crush_victims(crushers, victims);
    CHECK((hit == std::vector<uint32_t>{1, 2}));
}

// ---------------------------------------------------------------- S7 collision layer (TACTICAL_GAPS §6.7)
static void test_collision_layer() {
    // Pair filter: unordered, one collision per pair.
    {
        CollisionLayer L;
        CHECK(L.add(CollisionKind::MovingVsStopped, 3, 7, 0) == 0);
        CHECK(L.has_pair(7, 3) && L.has_pair(3, 7) && !L.has_pair(3, 8));
        CHECK(L.add(CollisionKind::MovingVsMoving, 7, 3, 1) == UINT32_MAX && L.list().size() == 1);
    }
    const auto keep_all = [](CollisionObject&) { return true; };
    const auto all_quota = [](const CollisionObject&) { return true; };  // every record takes the quota pass
    const auto full_budget = [] { return true; };
    const auto no_resolve = [](CollisionObject&, bool) {};
    // Priority order: ascending crowd - age, ties in insertion order -> older and less crowded first.
    {
        CollisionLayer L;
        // crowd counts per pair (keyed by participant a)
        const auto count = [](const CollisionObject& c) -> uint32_t { return c.a == 3 ? 4u : 2u; };
        L.add(CollisionKind::MovingVsMoving, 1, 2, 5);    // seq 0: crowd 10, created 5
        L.add(CollisionKind::MovingVsMoving, 3, 4, 0);    // seq 1: crowd 20, created 0
        L.add(CollisionKind::MovingVsStopped, 5, 6, 0);   // seq 2: crowd 10, created 0
        L.add(CollisionKind::StoppedVsStopped, 7, 8, 0);  // seq 3: crowd 10, created 0 (ties with seq 2)
        L.run(10, keep_all, all_quota, count, full_budget, no_resolve);
        std::vector<uint32_t> order;
        for (const CollisionLayer::Step& s : L.last_order()) order.push_back(s.seq);
        // priorities: seq0 10-5 = 5, seq1 20-10 = 10, seq2 10-10 = 0, seq3 0
        CHECK((order == std::vector<uint32_t>{2, 3, 0, 1}));
        CHECK(L.list()[0].priority == 5.0f && L.list()[1].priority == 10.0f && L.list()[2].priority == 0.0f);
        CHECK(collision_priority(10.0f, 10, 5) == 5.0f && collision_priority(0.0f, 7, 7) == 0.0f);
        // The list itself stays in insertion order.
        CHECK(L.list()[0].seq == 0 && L.list()[3].seq == 3);
    }
    // Crowd refresh: on the first run, then every 30 frames (now >= refresh frame); the age keeps counting.
    {
        CollisionLayer L;
        uint32_t calls = 0, objects = 2;
        const auto count = [&](const CollisionObject&) {
            ++calls;
            return objects;
        };
        L.add(CollisionKind::StoppedVsStopped, 1, 2, 100);
        bool ok = true;
        for (uint32_t f = 100; f <= 161; ++f) {
            objects = 2 + (f - 100);  // the box keeps filling up; only a refresh sees it
            L.run(f, keep_all, all_quota, count, full_budget, no_resolve);
            const CollisionObject& c = L.list()[0];
            const uint32_t last_refresh = 100 + ((f - 100) / 30) * 30;
            ok = ok && c.crowd == static_cast<float>(5 * (2 + (last_refresh - 100))) && c.crowd_frame == last_refresh + 30 &&
                 c.priority == c.crowd - static_cast<float>(f - 100);
        }
        CHECK(ok && calls == 3);  // frames 100, 130, 160
        CHECK(L.list()[0].crowd == 5.0f * 62.0f);
    }
    // Cancellation: collisions whose keep test fails leave in list order (pair freed); Resolved ones leave after the pass.
    {
        CollisionLayer L;
        for (ObjectId i = 0; i < 4; ++i) L.add(CollisionKind::MovingVsStopped, 10 + i, 20 + i, 0);
        const auto count = [](const CollisionObject&) { return 2u; };
        std::vector<uint32_t> kept_calls;
        const auto keep = [&](CollisionObject& c) {
            kept_calls.push_back(c.seq);
            return c.seq != 1;
        };
        const auto resolve = [](CollisionObject& c, bool) {
            if (c.seq == 3) c.state = CollisionState::Resolved;
        };
        L.run(4, keep, all_quota, count, full_budget, resolve);
        CHECK((kept_calls == std::vector<uint32_t>{0, 1, 2, 3}));  // keep tests run in list order
        CHECK(L.last_cancelled() == 1 && L.last_resolved() == 1 && L.list().size() == 2);
        CHECK(L.list()[0].seq == 0 && L.list()[1].seq == 2);
        CHECK(!L.has_pair(11, 21) && !L.has_pair(13, 23) && L.has_pair(12, 22));
        CHECK(L.last_order().size() == 3);  // the cancelled one is not resolved
        // A freed pair can be found again; it is a new collision (new seq, new creation frame).
        CHECK(L.add(CollisionKind::MovingVsMoving, 21, 11, 9) == 4 && L.list().back().created == 9);
    }
    // Budget: full resolution while the quota allows, in priority order; the rest fall back.
    {
        CollisionLayer L;
        uint32_t quota = 0;
        const auto budget = [&] { return quota < 100; };
        std::vector<std::pair<uint32_t, bool>> seen;
        const auto resolve = [&](CollisionObject& c, bool full) {
            seen.push_back({c.seq, full});
            if (full) quota += 40;  // each full search adds its complexity
        };
        // seq i created at frame 10 - 2i: the higher seqs are older, so the priority order is 4, 3, 2, 1, 0.
        for (uint32_t i = 0; i < 5; ++i) L.add(CollisionKind::MovingVsStopped, static_cast<ObjectId>(i), 100, 10 - 2 * i);
        L.run(20, keep_all, all_quota, [](const CollisionObject&) { return 2u; }, budget, resolve);
        CHECK((seen == std::vector<std::pair<uint32_t, bool>>{{4, true}, {3, true}, {2, true}, {1, false}, {0, false}}));
        bool same = L.last_order().size() == seen.size();
        for (size_t i = 0; same && i < seen.size(); ++i)
            same = L.last_order()[i].seq == seen[i].first && L.last_order()[i].full == seen[i].second;
        CHECK(same);
    }
    // s78n t20 (MOVEMENT 5.4.1 "Per-frame driver"): the records that do not take the quota pass (vf +0x50 false: a decided
    // MovingVsMoving, every StoppedVsStopped) are serviced first, in creation order and whatever their priority, each with
    // `full`; the others follow in priority order under the budget. The crowd / priority of a pass-1 record is not touched.
    {
        CollisionLayer L;
        L.add(CollisionKind::MovingVsStopped, 1, 2, 0);    // seq 0: undecided, old (priority 10 - 50)
        L.add(CollisionKind::MovingVsMoving, 3, 4, 49);    // seq 1: decided below, young
        L.add(CollisionKind::MovingVsStopped, 5, 6, 40);   // seq 2
        L.add(CollisionKind::StoppedVsStopped, 7, 8, 50);  // seq 3: never in the quota pass
        L.add(CollisionKind::MovingVsMoving, 9, 10, 45);   // seq 4: undecided -> quota pass
        const auto quota = [](const CollisionObject& c) {
            return c.kind == CollisionKind::MovingVsStopped || (c.kind == CollisionKind::MovingVsMoving && c.state == CollisionState::Active);
        };
        L.run(49, keep_all, quota, [](const CollisionObject&) { return 2u; }, full_budget, [](CollisionObject& c, bool) {
            if (c.seq == 1) c.state = CollisionState::SpeedSlave;  // the MovingVsMoving record is decided
        });
        uint32_t budget_calls = 0;
        std::vector<std::pair<uint32_t, bool>> seen;
        L.run(50, keep_all, quota, [](const CollisionObject&) { return 2u; }, [&] { return ++budget_calls <= 1; },
              [&](CollisionObject& c, bool full) { seen.push_back({c.seq, full}); });
        // pass 1: seq 1 (decided MvM), seq 3 (SvS), creation order, full; pass 2 by priority: seq 0 (10 - 50), seq 2 (10 -
        // 10), seq 4 (10 - 5); the budget lets only the first decide
        CHECK((seen == std::vector<std::pair<uint32_t, bool>>{{1, true}, {3, true}, {0, true}, {2, false}, {4, false}}));
        CHECK(budget_calls == 3);  // asked only for the quota pass
        CHECK(L.list()[3].crowd == 0.0f && L.list()[3].crowd_frame == 50);  // the SvS record: no crowd refresh, no priority
    }
    // Hash: covers the state.
    {
        CollisionLayer L1, L2;
        L1.add(CollisionKind::MovingVsStopped, 1, 2, 0);
        L2.add(CollisionKind::MovingVsStopped, 1, 2, 0);
        StateHasher h1, h2;
        L1.hash(h1);
        L2.hash(h2);
        CHECK(h1.digest() == h2.digest());
        L2.run(1, keep_all, all_quota, [](const CollisionObject&) { return 2u; }, full_budget, [](CollisionObject& c, bool) {
            c.state = CollisionState::TryAgainLater;
            c.retry = 5;
        });
        StateHasher h3;
        L2.hash(h3);
        CHECK(h1.digest() != h3.digest());
    }
}

// s78n t20 (MOVEMENT 1.5.1, 5.4.2, 5.4.3; path_around.hpp): the relation code, the swept box, the ring search and its
// occupancy test, the rejoin candidates and the dynamic pathfinder's visibility-graph search.
static void test_path_around() {
    // ---- relation code 0x679750(p0, p1)
    {
        RelationInput in;
        in.h0 = {1.0f, 0.0f};
        in.h1 = {1.0f, 0.0f};
        in.v0 = 1.0f;
        in.v1 = 2.0f;
        in.rel = {50.0f, 0.0f};
        in.hw1 = 6.0f;
        CHECK(relation_code(in) == kRelStanding);  // p0 does not move
        in.p0_moving = true;
        in.p0_cap = 0.0f;
        CHECK(relation_code(in) == kRelHeld);  // held at speed 0 by its records
        in.p0_cap = 3.0e38f;
        CHECK(relation_code(in) == kRelSameWaySlower);  // within 60 degrees, p0 slower
        in.v0 = 2.0f;
        CHECK(relation_code(in) == kRelSameWay);        // not slower (equal counts)
        in.h1 = dir_from_deg(59.0f);
        CHECK(relation_code(in) == kRelSameWay);
        in.h1 = dir_from_deg(61.0f);
        CHECK(relation_code(in) == kRelCrossing);  // past 60 degrees with p1 ahead: crossing
        in.h1 = dir_from_deg(119.0f);
        CHECK(relation_code(in) == kRelCrossing);
        in.h1 = dir_from_deg(121.0f);
        CHECK(relation_code(in) == kRelHeadOn);  // within 60 degrees of opposed
        in.rel = {5.9f, 40.0f};  // p1 less than its half width ahead of p0 along h0
        CHECK(relation_code(in) == kRelSameWay);
        in.own_record = true;  // ... unless the pair's own record is an undecided / detouring MovingVsMoving
        CHECK(relation_code(in) == kRelHeadOn);
        in.rel = {6.0f, 40.0f};
        in.own_record = false;
        CHECK(relation_code(in) == kRelHeadOn);
    }
    // ---- swept box 0x677650
    {
        SweptInput in;
        in.pos = {500.0f, 400.0f};
        in.hx = 10.0f;
        in.hy = 6.0f;
        FootRect r = swept_box(in);
        CHECK(r.c == in.pos && r.hx == 11.0f && r.hy == 7.0f && r.a == (V2{1.0f, 0.0f}));
        in.turning = true;
        in.wanted = {0.0f, 1.0f};
        r = swept_box(in);
        CHECK(r.hx == 11.0f && r.hy == 11.0f && r.a == (V2{0.0f, 1.0f}));  // a square of the larger extent + 1
        in.turning = false;
        const std::vector<V2> straight{{500.0f, 400.0f}, {600.0f, 400.0f}};
        in.poly = straight;
        in.sweep = 30.0f;
        r = swept_box(in);
        // rear centre = 1 + hx behind its position, front centre = chord + hx + 1 ahead (MOVEMENT 5.4.6 "Pass hold lines")
        CHECK(std::fabs(r.c.x - r.hx - (500.0f - 11.0f)) < 1e-3f && std::fabs(r.c.x + r.hx - (500.0f + 30.0f + 11.0f)) < 1e-3f && r.hy == 7.0f);
        const std::vector<V2> bend{{500.0f, 400.0f}, {510.0f, 400.0f}, {510.0f, 420.0f}};
        in.poly = bend;
        r = swept_box(in);  // 10 along +x, 20 along +y: the chord (10, 20); the corner (510, 400) lies 8.94 beside it
        const float chord = std::sqrt(500.0f);
        CHECK(std::fabs(r.hx - (11.0f + 0.5f * chord)) < 1e-3f && std::fabs(r.hy - (7.0f + 200.0f / chord)) < 1e-3f);
        CHECK(std::fabs(r.a.x - 10.0f / chord) < 1e-4f && std::fabs(r.a.y - 20.0f / chord) < 1e-4f);
        V2 exit;
        const FootRect box{{500.0f, 400.0f}, {1.0f, 0.0f}, 11.0f, 7.0f, false};
        CHECK(ray_leaves_rect(box, {440.0f, 400.0f}, {1.0f, 0.0f}, exit) && std::fabs(exit.x - 511.0f) < 1e-4f && exit.y == 400.0f);
        CHECK(!ray_leaves_rect(box, {440.0f, 400.0f}, {-1.0f, 0.0f}, exit) && !ray_leaves_rect(box, {440.0f, 420.0f}, {1.0f, 0.0f}, exit));
        // s78n t20 (MOVEMENT §1.5.1 item 4a, 0x6b1d00): a closed separating-axis test, touching counts
        CHECK(segment_meets_rect(box, {480.0f, 400.0f}, {520.0f, 400.0f}));
        CHECK(segment_meets_rect(box, {489.0f, 393.0f}, {511.0f, 393.0f}));  // along its edge
        CHECK(segment_meets_rect(box, {480.0f, 400.0f}, {489.0f, 400.0f}));  // ending on its side
        CHECK(segment_meets_rect(box, {505.0f, 401.0f}, {505.0f, 401.0f}));  // a point inside
        CHECK(!segment_meets_rect(box, {480.0f, 400.0f}, {488.0f, 400.0f}));
        CHECK(!segment_meets_rect(box, {480.0f, 380.0f}, {530.0f, 392.0f}));  // passes below the corner (511, 393)
        CHECK(segment_meets_rect(box, {501.0f, 383.0f}, {521.0f, 403.0f}));   // through the corner (511, 393) exactly
    }
    // ---- ring search 0x440f90: rings 0, 1, 2.8, 5.4, 8.8, 13, 18 (step 1, + 0.8 per ring, capped at min(1.5 r, 10)); n =
    // trunc(2 pi R / r) + 1 samples, at least 4 after ring 0; counter-clockwise from the search direction; a sample past
    // the cone sits at the outside radius
    {
        const float r = std::sqrt(136.0f);  // footprint radius of (10, 6)
        RingSetup s;
        s.centre = {100.0f, 100.0f};
        s.dir = {0.0f, 1.0f};
        s.r = r;
        std::vector<std::vector<V2>> rings;
        V2 out;
        CHECK(!ring_search(s, [&](V2 p, uint32_t ring) {
            if (rings.size() <= ring) rings.resize(ring + 1);
            rings[ring].push_back(p);
            return false;
        }, out));
        CHECK(rings.size() == 20 && rings[0].size() == 1 && rings[0][0] == s.centre);
        float want = 0.0f, step = 1.0f;
        bool radii = true, counts = true;
        for (uint32_t k = 0; k < 20; ++k) {
            radii = radii && std::fabs(distance(rings[k][0], s.centre) - want) < 1e-3f;
            const uint32_t n = k == 0 ? 1u : std::max(4u, static_cast<uint32_t>(2.0f * 3.1415927f * want / r) + 1u);
            counts = counts && rings[k].size() == n;
            want += step;
            step = std::min(step + 0.8f, 10.0f);
        }
        CHECK(radii && counts);
        CHECK(std::fabs(distance(rings[5][0], s.centre) - 13.0f) < 1e-3f && std::fabs(distance(rings[6][0], s.centre) - 18.0f) < 1e-3f);
        // sample 0 lies along the direction (+y), sample 1 counter-clockwise from it (toward -x)
        CHECK(std::fabs(rings[6][0].x - 100.0f) < 1e-3f && rings[6][0].y > 100.0f && rings[6][1].x < 100.0f);
        // a cone of 3 pi / 4 with the outside radius 0.75 (StoppedVsStopped, not Infantry)
        s.cone = 2.3561945f;
        s.outside = 0.75f;
        std::vector<V2> ring6;
        (void)ring_search(s, [&](V2 p, uint32_t ring) {
            if (ring == 6) ring6.push_back(p);
            return false;
        }, out);
        bool cone = ring6.size() == rings[6].size();
        for (size_t i = 0; cone && i < ring6.size(); ++i) {
            const float th = 2.0f * 3.1415927f * static_cast<float>(i) / static_cast<float>(ring6.size());
            cone = std::fabs(distance(ring6[i], s.centre) - (th <= s.cone ? 18.0f : 0.75f)) < 1e-3f;
        }
        CHECK(cone);
        // Occupancy (MOVEMENT 5.4.3): a record blocks a sample when its centre is within (r_X + margin) + rho of the
        // sample swept one unit along world +x; rho = 10 seen end-on, 6 seen from the side
        const FootRect rec{{0.0f, 0.0f}, {1.0f, 0.0f}, 10.0f, 6.0f, false};
        CHECK(ring_blocked({21.6f, 0.0f}, r, rec) && !ring_blocked({22.7f, 0.0f}, r, rec));  // 11.66 + 10 = 21.66
        CHECK(ring_blocked({0.0f, 17.6f}, r, rec) && !ring_blocked({0.0f, 17.7f}, r, rec));  // 11.66 + 6 = 17.66
        CHECK(ring_blocked({-22.6f, 0.0f}, r, rec) && !ring_blocked({-22.7f, 0.0f}, r, rec));  // the +x sweep: 1 wider on that side
    }
    // ---- s78n t20 batch 1: the path record cut 0x54e780(points, keep) - keep measured from the first point
    {
        const std::vector<V2> line{{0.0f, 0.0f}, {10.0f, 0.0f}, {20.0f, 0.0f}};
        std::vector<V2> p = line;
        CHECK(cut_points(p, 15.0f) && p.size() == 3 && p[1] == (V2{10.0f, 0.0f}) && p[2] == (V2{15.0f, 0.0f}));
        p = line;
        CHECK(!cut_points(p, 10.0f) && p.size() == 2 && p[1] == (V2{10.0f, 0.0f}));  // on a point: none added
        p = line;
        CHECK(!cut_points(p, 0.0f) && p.size() == 1 && p[0] == (V2{0.0f, 0.0f}));  // keep <= 0: a one-node path
        p = line;
        CHECK(!cut_points(p, -4.0f) && p.size() == 1);
        p = line;
        CHECK(!cut_points(p, 20.0f) && p == line);  // keep >= the total: unchanged
        p = line;
        CHECK(!cut_points(p, 25.0f) && p == line);
        p = {{0.0f, 0.0f}, {0.0f, 0.0f}, {10.0f, 0.0f}};  // a zero-length segment is skipped
        CHECK(cut_points(p, 4.0f) && p.size() == 3 && p[2] == (V2{4.0f, 0.0f}));
        p = {{3.0f, 4.0f}};
        CHECK(!cut_points(p, -1.0f) && p.size() == 1);  // fewer than 2 points: left alone
    }
    // ---- rejoin candidates along the path (0x67ad20 a)
    {
        const std::vector<V2> line{{0.0f, 0.0f}, {300.0f, 0.0f}};
        std::vector<RejoinPoint> pts;
        const float d = 71.0f + std::sqrt(136.0f);  // 82.66
        rejoin_on_path(line, 0, {50.0f, 3.0f}, d, 11, pts);
        CHECK(pts.size() == 11);  // 134.66, 144.66, ... (17 below 300, 11 tried)
        bool ok = pts.size() == 11;
        for (size_t i = 0; ok && i < pts.size(); ++i)
            ok = std::fabs(pts[i].p.x - (50.0f + d + 2.0f + 10.0f * static_cast<float>(i))) < 1e-3f && pts[i].p.y == 0.0f && pts[i].next == 1;
        CHECK(ok);
        rejoin_on_path(line, 0, {250.0f, 0.0f}, 30.0f, 11, pts);
        CHECK(pts.size() == 2 && std::fabs(pts[0].p.x - 282.0f) < 1e-3f && std::fabs(pts[1].p.x - 292.0f) < 1e-3f);  // < the length
        rejoin_on_path(line, 0, {280.0f, 0.0f}, 30.0f, 11, pts);
        CHECK(pts.empty());
        rejoin_on_path(line, 1, {280.0f, 0.0f}, 5.0f, 11, pts);  // on the last waypoint: none
        CHECK(pts.empty());
        const std::vector<V2> corner{{0.0f, 0.0f}, {100.0f, 0.0f}, {100.0f, 200.0f}};
        rejoin_on_path(corner, 0, {50.0f, 0.0f}, 30.0f, 3, pts);  // 82, 92 on the first segment, 102 on the second
        CHECK(pts.size() == 3 && pts[0].next == 1 && pts[1].next == 1 && pts[2].next == 2);
        CHECK(std::fabs(pts[2].p.x - 100.0f) < 1e-3f && std::fabs(pts[2].p.y - 2.0f) < 1e-3f);
        rejoin_on_path(corner, 1, {100.0f, 50.0f}, 30.0f, 2, pts);  // arcs run from the current waypoint
        CHECK(pts.size() == 2 && pts[0].next == 2 && std::fabs(pts[0].p.y - 82.0f) < 1e-3f);
    }
    // ---- window 0x67a0d0
    {
        CellBox w = around_window({200.0f, 200.0f}, {600.0f, 200.0f}, 3, false, 100, 100);  // cells (10, 10) -> (30, 10)
        CHECK(w.x0 == 7 && w.x1 == 33 && w.y0 == 4 && w.y1 == 16);  // 27 x 7: ratio 3.86 -> k = 3 on both y sides
        w = around_window({200.0f, 200.0f}, {600.0f, 200.0f}, 3, true, 100, 100);  // Giant: + 2
        CHECK(w.x0 == 5 && w.x1 == 35 && w.y0 == 3 && w.y1 == 17);  // 31 x 11: ratio 2.82 -> k = 2
        w = around_window({200.0f, 200.0f}, {200.0f, 600.0f}, 3, false, 100, 100);
        CHECK(w.x0 == 4 && w.x1 == 13 && w.y0 == 7 && w.y1 == 36);  // 7 x 27: k = 3 on x0 and on y1 (as coded)
        w = around_window({20.0f, 20.0f}, {60.0f, 60.0f}, 3, false, 100, 100);
        CHECK(w.x0 == 0 && w.y0 == 0 && w.x1 == 6 && w.y1 == 6);  // clamped to the grid
    }
    // ---- mov1 t03 (BKR1_RE_ANSWERS Q4 [H]): 0x677e40's terrain corners over a 7 x 7 window
    {
        constexpr int32_t kW = 7;
        const auto run_corners = [](const std::vector<std::pair<int32_t, int32_t>>& blocked) {
            std::vector<uint8_t> open(kW * kW, 1);
            for (const auto& [x, y] : blocked) open[static_cast<size_t>(y * kW + x)] = 0;
            return terrain_corners(kW, kW, open, open);  // every open cell reached (nothing here splits the window)
        };
        const auto has = [](const std::vector<uint32_t>& v, int32_t x, int32_t y) {
            return std::find(v.begin(), v.end(), static_cast<uint32_t>(y * kW + x)) != v.end();
        };
        // all open: outside the window counts as blocked, so the four window corners are concave candidates; nothing else
        CHECK((run_corners({}) == std::vector<uint32_t>{0, 6, 42, 48}));
        // an L of blocked cells: the inner corner (3, 3) (two perpendicular orthogonals blocked) is a vertex - the convex-only
        // rule had none there - and the outer end (5, 3) of the bar is a convex corner
        const std::vector<uint32_t> l = run_corners({{2, 2}, {3, 2}, {4, 2}, {2, 3}, {2, 4}});
        CHECK(has(l, 3, 3) && has(l, 5, 3) && !has(l, 3, 4));
        // a one-cell-thick diagonal wall (1, 2) (2, 3) (3, 4): the lone convex corners beside its middle cell, (3, 2) with
        // M = 0x20 and (1, 4) with M = 0x04, are dropped by pass 2; the corners at its ends stay
        const std::vector<uint32_t> d = run_corners({{1, 2}, {2, 3}, {3, 4}});
        CHECK(!has(d, 3, 2) && !has(d, 1, 4) && has(d, 2, 1) && has(d, 4, 3));
        // a diagonal staircase (the triangle x + y <= 4 blocked): each open step cell x + y = 5 (concave, M 0x0B) is an inner
        // L whose two open-side neighbours are candidates - pass 1 drops it; each x + y = 6 cell (convex, M exactly 0x01)
        // sits against a blocked diagonal whose cross diagonals are blocked - pass 2 drops it
        std::vector<std::pair<int32_t, int32_t>> tri;
        for (int32_t y = 0; y < kW; ++y)
            for (int32_t x = 0; x < kW; ++x)
                if (x + y <= 4) tri.emplace_back(x, y);
        const std::vector<uint32_t> st = run_corners(tri);
        CHECK(!has(st, 2, 3) && !has(st, 3, 2) && !has(st, 3, 3) && !has(st, 2, 4));
        // an unreached open cell is never a vertex (pass 1)
        std::vector<uint8_t> open(kW * kW, 1), reach(kW * kW, 1);
        reach[0] = 0;
        CHECK((terrain_corners(kW, kW, open, reach) == std::vector<uint32_t>{6, 42, 48}));
    }
    // ---- the search: one standing obstacle (10, 6) on the mover's line
    MovementConstants k;
    {
        PassabilityGrid g;
        g.init(64, 64);
        const float r_u = std::sqrt(136.0f);
        // the rejoin distance of the call: the travel ray leaves the obstacle's swept box (11, 7) at x = 511
        const V2 start{440.0f, 400.0f}, goal{440.0f + (511.0f - 440.0f) + r_u + 2.0f, 400.0f};
        CHECK(std::fabs(goal.x - 524.6619f) < 1e-3f);
        SweptInput si;
        si.pos = {500.0f, 400.0f};
        si.hx = 10.0f;
        si.hy = 6.0f;
        const std::vector<AroundObstacle> obs{{77, swept_box(si), 10.0f, false}};
        AroundRequest q;
        q.start = start;
        q.goal = goal;
        q.grow = 6.0f + 0.5f;     // the mover's half width + 0.5: rect1 half extents (17.5, 13.5)
        q.tracker = 6.0f + 0.5f;  // min(10, 6) + 0.5
        q.mover_hx = 10.0f;
        q.obstacles = obs;
        AroundResult res;
        CHECK(around_search(g, k, q, res));
        // + the four window-corner cells (concave: two sides outside the window), 0x677e40's terrain vertices
        CHECK(res.vertices == 10 && res.complexity == 10 && !res.crossing && res.window.size() == 1);
        // around the -b side: the two side routes tie and the heap rules take the one expanded first
        CHECK(res.points.size() == 4 && res.points[0] == start && res.points[3] == goal);
        if (res.points.size() == 4) {
            CHECK(res.points[1] == (V2{482.5f, 386.5f}) && res.points[2] == (V2{517.5f, 386.5f}));
            const float want = std::sqrt(42.5f * 42.5f + 13.5f * 13.5f) + 35.0f +
                               std::sqrt((goal.x - 517.5f) * (goal.x - 517.5f) + 13.5f * 13.5f);
            CHECK(std::fabs(res.cost - want) < 1e-3f && std::fabs(want - 94.87f) < 0.01f);
        }
        // the front corner (+a -b) carries the obstacle's id and hold line: corner - (hx_o + hx_u) a, direction a
        CHECK(res.tags.size() == 1);
        if (res.tags.size() == 1)
            CHECK(res.tags[0].index == 2 && res.tags[0].obstacle == 77 && res.tags[0].pt == (V2{497.5f, 386.5f}) && res.tags[0].dir == (V2{1.0f, 0.0f}));
        // no obstacle: start and goal see each other
        q.obstacles = {};
        CHECK(around_search(g, k, q, res) && res.points.size() == 2 && res.vertices == 6 && res.complexity == 6);
        // a goal inside the obstacle's grown rectangle: refused (the caller moves on to the next candidate)
        q.obstacles = obs;
        q.goal = {515.0f, 400.0f};
        CHECK(!around_search(g, k, q, res));
        // a start inside it: the search starts at the nearest corner; the output begins with the real start and the foot
        // of the start on the first segment
        q.start = {484.0f, 388.0f};
        q.goal = goal;
        CHECK(around_search(g, k, q, res));
        CHECK(res.points.size() >= 3 && res.points.front() == q.start && res.points.back() == goal);
        if (res.points.size() >= 3) CHECK(std::fabs(res.points[1].x - 484.0f) < 1e-3f && std::fabs(res.points[1].y - 386.5f) < 1e-3f);
    }
    // ---- s78n t20 (MOVEMENT §1.5.1 item 4a, its worked example moved to (500, 400)): one standing obstacle, rect1 = rect2
    // = tracker = [-10, 10] x [-5, 5], a = +x; corners k0 (+a +b) = (10, 5), k1 (+a -b), k2 (-a -b), k3 (-a +b) = (-10, 5);
    // S = (20, 0), G = (-30, 0). No edge from a corner into its inward 44-degree cone (d . n >= 0.71934, n = the unit
    // vector of (-sa a - sb b)); crossing = touching the tracker rectangle of an obstacle that is neither end's own.
    {
        PassabilityGrid g;
        g.init(64, 64);
        const V2 o{500.0f, 400.0f};
        std::vector<AroundObstacle> obs{{3, FootRect{o, {1.0f, 0.0f}, 10.0f, 5.0f, false}, 10.0f, false}};
        AroundRequest q;
        q.start = o + V2{20.0f, 0.0f};
        q.goal = o + V2{-30.0f, 0.0f};
        q.grow = 0.0f;
        q.tracker = 0.0f;
        q.obstacles = obs;
        const AroundVertexRef s{-1, 0, q.start}, gl{-1, 0, q.goal}, k0{0, 0, {}}, k1{0, 1, {}}, k2{0, 2, {}}, k3{0, 3, {}};
        CHECK(around_edge_class(g, q, s, k0) == 2);   // d . n = -0.316: an edge at x 1
        CHECK(around_edge_class(g, q, s, k3) == 1);   // 0.814: none in either pass (the segment runs through the rectangle)
        CHECK(around_edge_class(g, q, k0, gl) == 1);  // 0.789: none
        CHECK(around_edge_class(g, q, k3, gl) == 2);  // -0.514
        CHECK(around_edge_class(g, q, k0, k3) == 2);  // a side of one rectangle: no cone test, its own rectangle is free
        CHECK(around_edge_class(g, q, k0, k2) == 1);  // a diagonal
        CHECK(around_edge_class(g, q, s, gl) == 3);   // two obstacle-less vertices: no cone, the tracker rectangle is met
        const AroundVertexRef s2{-1, 0, o + V2{20.0f, 10.0f}};
        CHECK(around_edge_class(g, q, s2, k0) == 2);  // d . n = -0.949 (straight along the outward diagonal)
        AroundResult res;
        CHECK(around_search(g, k, q, res) && !res.crossing && res.points.size() == 4);
        if (res.points.size() == 4) {
            CHECK(res.points[0] == q.start && res.points[3] == q.goal && res.points[1].x == 510.0f && res.points[2].x == 490.0f);
            CHECK(std::fabs(res.points[1].y - 400.0f) == 5.0f && res.points[2].y == res.points[1].y);
        }
        CHECK(std::fabs(res.cost - (std::sqrt(125.0f) + 20.0f + std::sqrt(425.0f))) < 1e-3f && std::fabs(res.cost - 51.80f) < 0.01f);
        // a third obstacle B whose tracker rectangle touches the side k0 - k3 (y = 405): that side crosses it; the far
        // side k1 - k2 does not
        obs.push_back({4, FootRect{o + V2{0.0f, 10.0f}, {1.0f, 0.0f}, 3.0f, 5.0f, false}, 3.0f, false});
        q.obstacles = obs;
        CHECK(around_edge_class(g, q, k0, k3) == 3 && around_edge_class(g, q, k1, k2) == 2);
        // ... and the front side (k0 - k1) of an obstacle in relation 2 / 4 / 8 / 0x20 costs 1 whatever it meets
        obs[1].shape.c = o + V2{12.0f, 0.0f};
        q.obstacles = obs;
        CHECK(around_edge_class(g, q, k0, k1) == 3);
        obs[0].front_free = true;
        q.obstacles = obs;
        CHECK(around_edge_class(g, q, k0, k1) == 2);
    }
    // ---- pass 2: a wall with a gap that a standing obstacle's grown rectangle covers - no way around it, so the second
    // pass crosses it at x DynamicObstacleOverlapPenalty on the crossing segment only
    {
        PassabilityGrid g;
        g.init(64, 64);
        std::vector<uint32_t> cells(64 * 64, kPassClear);
        for (int y = 0; y < 64; ++y)
            if (y < 19 || y > 21) cells[static_cast<size_t>(y) * 64 + 25] = kPassImpassable;  // x = 500, gap y 370 .. 430
        g.set_base(cells);
        SweptInput si;
        si.pos = {500.0f, 400.0f};
        si.hx = 10.0f;
        si.hy = 26.0f;  // rect1 (17.5, 33.5): wider than the gap
        const std::vector<AroundObstacle> obs{{5, swept_box(si), 10.0f, false}};
        AroundRequest q;
        q.start = {440.0f, 400.0f};
        q.goal = {560.0f, 400.0f};
        q.grow = 6.5f;
        q.tracker = 6.5f;
        q.obstacles = obs;
        AroundResult res;
        CHECK(around_search(g, k, q, res));
        CHECK(res.crossing && res.complexity == 2 * res.vertices && res.vertices >= 6);
        const FootRect rect1 = rect_grown(obs[0].shape, q.grow);
        uint32_t crossing = 0;
        float want = 0.0f;
        for (size_t i = 1; i < res.points.size(); ++i) {
            const bool x = segment_meets_rect(rect1, res.points[i - 1], res.points[i]);
            crossing += x ? 1u : 0u;
            want += distance(res.points[i - 1], res.points[i]) * (x ? k.dynamic_obstacle_overlap_penalty : 1.0f);
        }
        CHECK(crossing == 1 && std::fabs(res.cost - want) < 1e-2f);
        // cheaper than crossing in one straight segment (15 x 120): only the stretch across the rectangle is paid for
        CHECK(res.cost < 15.0f * 120.0f && res.points.size() == 4);
        std::printf("path around: pass 2 through a covered gap - %zu points, cost %.2f, %u vertices\n", res.points.size(),
                    static_cast<double>(res.cost), res.vertices);
    }
    // ---- s78n t20 F3 [port]: a start inside a long obstacle's grown rectangle (67.5, 13.5) with a wall cell (22, 19)
    // beside it: the search starts at a vertex the start sees, and every leg of the output (the start's first leg and
    // the foot included) passes the grid
    {
        PassabilityGrid g;
        g.init(64, 64);
        std::vector<uint32_t> cells(64 * 64, kPassClear);
        cells[static_cast<size_t>(19) * 64 + 22] = kPassImpassable;
        g.set_base(cells);
        SweptInput si;
        si.pos = {500.0f, 400.0f};
        si.hx = 60.0f;
        si.hy = 6.0f;
        const std::vector<AroundObstacle> obs{{9, swept_box(si), 60.0f, false}};
        AroundRequest q;
        q.start = {465.0f, 390.0f};
        q.goal = {380.0f, 400.0f};
        q.grow = 6.5f;
        q.tracker = 6.5f;
        q.mover_hx = 10.0f;
        q.obstacles = obs;
        AroundResult res;
        const bool found = around_search(g, k, q, res);
        bool legs = res.points.size() >= 2;
        for (size_t i = 1; i < res.points.size(); ++i) legs = legs && line_passable(g, res.points[i - 1], res.points[i], q.mask);
        CHECK(found && legs && res.points.front() == q.start && res.points.back() == q.goal);
        std::printf("path around (s78n t20 F3): a start inside, a wall cell beside it - %zu points, first leg to "
                    "(%.1f, %.1f)\n", res.points.size(), res.points.size() >= 2 ? static_cast<double>(res.points[1].x) : 0.0,
                    res.points.size() >= 2 ? static_cast<double>(res.points[1].y) : 0.0);
    }
    // ---- a goal walled in: five windows without a feasible flood fill
    {
        PassabilityGrid g;
        g.init(64, 64);
        std::vector<uint32_t> cells(64 * 64, kPassClear);
        for (int y = 17; y <= 23; ++y)
            for (int x = 27; x <= 33; ++x)
                if (x == 27 || x == 33 || y == 17 || y == 23) cells[static_cast<size_t>(y) * 64 + static_cast<size_t>(x)] = kPassImpassable;
        g.set_base(cells);
        AroundRequest q;
        q.start = {440.0f, 400.0f};
        q.goal = {600.0f, 400.0f};  // cell (30, 20), inside the ring of walls
        AroundResult res;
        CHECK(!around_search(g, k, q, res) && res.complexity == 0 && res.points.empty());
    }
}

// s78n t20 (MOVEMENT 4.3.1 item 4, 0x43d6a0): the try offsets of one formation's destination check, against the spec's own
// procedure - t = 0 at first; tries with k mod 8 < 4 use t and then t += 7; tries 4 .. 7 use t - 28 plus min(HX + S, HY + S)
// on the four world axes; the order's first formation, until impassable ground was met, halves the v term and gives it
// the factor +1 (even k) / -0.75 (odd k).
static void test_destination_offsets() {
    const V2 v{-1.0f, 0.0f};  // one formation: back along the final direction +x
    const float m = 20.0f;
    const V2 axes[4] = {{1.0f, 0.0f}, {0.0f, 1.0f}, {-1.0f, 0.0f}, {0.0f, -1.0f}};
    for (int mode = 0; mode < 2; ++mode) {
        const bool first = mode == 0;
        float t = 0.0f;
        bool ok = true;
        for (uint32_t k = 0; k < 40; ++k) {
            const float half = first ? 0.5f * ((k % 2u) == 0u ? 1.0f : -0.75f) : 1.0f;
            V2 want;
            if (k % 8u < 4u) {
                want = v * (t * half);
                t += 7.0f;
            } else {
                want = v * ((t - 28.0f) * half) + axes[k % 8u - 4u] * m;
            }
            const V2 got = destination_try_offset(k, first, v, m);
            ok = ok && std::fabs(got.x - want.x) < 1e-4f && std::fabs(got.y - want.y) < 1e-4f;
        }
        CHECK(ok);
    }
    // the list of the spec: 0, 2.625 beyond, 7 short, 7.875 beyond, four sideways, 14 short, 13.125 beyond, 21 short,
    // 18.375 beyond (v points back, so "short" is +v and "beyond" is -v)
    const float along[12] = {0.0f, 2.625f, -7.0f, 7.875f, 0.0f, 0.0f, 0.0f, 0.0f, -14.0f, 13.125f, -21.0f, 18.375f};
    for (uint32_t k = 0; k < 12; ++k) CHECK(std::fabs(destination_try_offset(k, true, v, m).x - (k % 8u == 4u ? m : k % 8u == 6u ? -m : along[k])) < 1e-4f);
    const V2 k12 = destination_try_offset(12, true, v, m), k13 = destination_try_offset(13, true, v, m), k22 = destination_try_offset(22, true, v, m);
    CHECK(std::fabs(k12.x - (-14.0f + m)) < 1e-4f && k12.y == 0.0f);          // 14 short + m east
    CHECK(std::fabs(k13.x - 10.5f) < 1e-4f && std::fabs(k13.y - m) < 1e-4f);  // 10.5 beyond + m north
    CHECK(std::fabs(k22.x - (-28.0f - m)) < 1e-4f && k22.y == 0.0f);          // 28 short + m west
    // not the first formation: t v and (t - 28) v as they are
    CHECK(std::fabs(destination_try_offset(1, false, v, m).x + 7.0f) < 1e-4f && std::fabs(destination_try_offset(3, false, v, m).x + 21.0f) < 1e-4f);
    CHECK(std::fabs(destination_try_offset(13, false, v, m).x + 28.0f) < 1e-4f);
}

// s78n t20 (MOVEMENT 3.5 step 2, 1.5.1 item 5): the walk step's "at once" collision cap and the record on top of a
// started path (no braking for its end, the speed kept when its last waypoint is passed; popped in the walk).
static void test_walk_step_t20() {
    LocomotorParams p;
    p.max_speed = 1.0f;
    p.accel = 0.1f;
    p.decel = 0.1f;
    p.turn_rate = 10.0f;
    const auto walker = [] {
        LandMotion m;
        m.pos = {0.0f, 0.0f};
        m.path = {{0.0f, 0.0f}, {400.0f, 0.0f}};
        m.next = 1;
        m.speed = 1.0f;
        m.state = LocoState::WalkMoving;
        return m;
    };
    {  // the cap 0.2 is taken at the deceleration without the flag, in one frame with it
        LandMotion a = walker(), b = walker();
        WalkExtras now;
        now.cap_now = true;
        walk_step(a, p, 0.2f, nullptr, nullptr);
        walk_step(b, p, 0.2f, nullptr, &now);
        CHECK(std::fabs(a.speed - 0.9f) < 1e-6f && b.speed == 0.2f);
        // the flag never raises the speed: a higher target is still reached at the acceleration
        b.speed = 0.1f;
        walk_step(b, p, 0.6f, nullptr, &now);
        CHECK(std::fabs(b.speed - 0.2f) < 1e-6f);
    }
    {  // s78n t26.4 (MOVEMENT 3.5.2 C.4 / C.11, 3.5.1 "Arrival turn, details" item 1): a 6-unit record alone enters End
       // Move when v^2 / (2a) = 5 exceeds the rest, brakes at a to v = a, crosses its last line, coasts and arrives at 0x15
       // (speed 0, no snap onto its point); on top of a started path (Q below) it keeps full speed, and the call that finds
       // the record finished pops it and goes on along Q (no braking, no turn in that call)
        LandMotion a = walker(), b = walker();
        a.path = b.path = {{0.0f, 0.0f}, {6.0f, 0.0f}};
        LandMotion q;
        q.path = {{0.0f, 0.0f}, {400.0f, 0.0f}};
        q.next = 1;
        WalkExtras top;
        top.below = &q;
        WalkResult ra, rb;
        float min_b = 1.0f;
        uint32_t fa = 0, fb = 0;
        for (; fa < 200 && !ra.arrived; ++fa) ra = walk_step(a, p, 3.0e38f, nullptr, nullptr);
        for (; fb < 200 && !rb.popped; ++fb) {
            rb = walk_step(b, p, 3.0e38f, nullptr, &top);
            min_b = std::min(min_b, b.speed);
        }
        std::printf("t20 walk step: record alone arrives after %u frames at x %.6f; on a started path popped after %u frames at x %.6f\n",
                    fa, static_cast<double>(a.pos.x), fb, static_cast<double>(b.pos.x));
        CHECK(ra.arrived && a.speed == 0.0f && a.state == LocoState::WalkStopped && a.next == 2 && fa > 6);
        CHECK(std::fabs(a.pos.x - 6.0f) < 0.01f);  // crossed its line at 6 (a.last_dir is zero: the coast stays put)
        CHECK(rb.popped && fb <= 7 && min_b == 1.0f && b.speed == 1.0f && b.state == LocoState::WalkMoving);
        CHECK(b.path.size() == 2 && b.path[1] == (V2{400.0f, 0.0f}) && b.next == 1 && b.pos.x > 6.0f);
        CHECK(q.path.size() == 2 && q.path[1] == (V2{6.0f, 0.0f}));  // the finished record, for the caller to pop
    }
}

// Collision objects inside MovementSystem: creation, crowd box / refresh, cancellation, budget fallback.
static void test_collision_system() {
    // StoppedVsStopped (MOVEMENT 5.4.3): two overlapping parked units of radius 40. No instant displacement: the
    // cheaper one to move - both would back straight away from the other; unit 2 already faces that way, unit 1 would
    // have to turn 180 degrees first - walks a path to the first free spot of the ring search around itself (rings 0, 1,
    // 2.8, 5.4, 8.8, 13, 18, 23.8, 30.4, 37.8, 46, 55, 64.8, 74.8, 84.8: the step grows by 0.8 up to 10; the first ring
    // whose sample along its escape direction is more than 40 + 40 from the other's centre, 5 behind it, is 84.8). The
    // record is Resolving while it walks and gone when the path is popped.
    {
        auto s = test::land_battle(40, 40, {land_unit(1, {400.0f, 400.0f}, 7, 1.0f, 40.0f, kUccVehicle),
                                            land_unit(2, {405.0f, 400.0f}, 7, 1.0f, 40.0f, kUccVehicle)});
        SimRng rng(1);
        s.tick(0, rng);
        // mov1 t08 (BKR1 Q1 / Q6 [H]): detection runs at the end of the driver, so the record waits in state 0 for the next
        // tick's driver
        CHECK(s.collisions().list().size() == 1 && s.collisions().list()[0].state == CollisionState::Active);
        s.tick(1, rng);
        CHECK(s.collisions().list().size() == 1);
        if (s.collisions().list().size() == 1) {
            const CollisionObject& c = s.collisions().list()[0];
            CHECK(c.kind == CollisionKind::StoppedVsStopped && c.a == 1 && c.b == 2 && c.created == 0 && c.retry == 30);
            // a StoppedVsStopped record never takes the quota pass: no crowd, no priority; decided on its first service
            CHECK(c.crowd == 0.0f && c.crowd_frame == 0 && c.state == CollisionState::Resolving && c.master == 1);
        }
        // nobody was displaced in the decision frame; unit 2 holds the record's path (kind 3) to the spot
        // s78n t26.4 (MOVEMENT 5.4.3 "The move", 3.5.2 C.6 / C.7): its first step - turned by at most the rate toward
        // the wanted direction (the path's plus the side-step away from unit 1) and moved along the new facing
        CHECK(s.view(1).pos == (V2{400.0f, 400.0f}) && distance(s.view(2).pos, V2{405.0f, 400.0f}) <= 1.56f + 1e-3f &&
              s.view(2).pos.x > 405.0f);
        CHECK(s.view(2).pushed && s.view(2).push_kind == 3 && !s.view(1).pushed);
        float ring = 0.0f, step = 1.0f;
        while (5.0f + ring <= 80.0f) {
            ring += step;
            step = std::min(step + 0.8f, 10.0f);
        }
        CHECK(std::fabs(ring - 84.8f) < 1e-3f);
        const std::span<const V2> top = s.top_path(2);
        CHECK(top.size() >= 2 && std::fabs(top.back().x - (405.0f + ring)) < 1e-2f && std::fabs(top.back().y - 400.0f) < 1e-3f);
        uint32_t f = 2;
        for (; f < 300 && !s.collisions().list().empty(); ++f) s.tick(f, rng);
        CHECK(s.collisions().list().empty() && s.stats().collisions_created == 1 && s.stats().collisions_resolved == 1 &&
              s.stats().collisions_cancelled == 0);
        // past the spot's line (+x), off the line by the side-steps (no lane term without an order, no snap)
        CHECK(s.view(1).pos == (V2{400.0f, 400.0f}) && !s.view(2).pushed && s.view(2).pos.x > 405.0f + ring - 5.0f);
        // two-sided along the last segment (+x, the spot's line x = 405 + ring): from 5 before the line
        // (0x15) to the coast past it, v^2 / (2a) = vmax / 2 = 0.78 (1.0 x LandSpeedMultiplier 1.56; decel unset = vmax,
        // §3.4); the end point itself is deterministic and checked as measured
        const V2 e2 = s.view(2).pos;
        std::printf("StoppedVsStopped: unit 2 ended at (%.4f, %.4f), %.4f past the spot's line\n", static_cast<double>(e2.x),
                    static_cast<double>(e2.y), static_cast<double>(e2.x - (405.0f + ring)));
        CHECK(e2.x >= 405.0f + ring - 5.0f && e2.x <= 405.0f + ring + 0.5f * 1.56f + 1e-4f);
        CHECK(std::fabs(e2.x - 489.3083f) < 1e-3f && std::fabs(e2.y - 360.0799f) < 1e-3f);
        CHECK(overlap_ratio(s.view(1).pos, 40.0f, s.view(2).pos, 40.0f) <= 0.15f);
        // no new record afterwards (they no longer overlap)
        for (uint32_t n = 0; n < 20; ++n) s.tick(++f, rng);
        CHECK(s.collisions().list().empty() && s.stats().collisions_created == 1);
    }
    // s78n t18 (MOVEMENT 5.4.1): a MovingVsStopped record lives across frames in its state - Path Around while the mover
    // holds the detour made for it - and ends by its state: once the mover is stopped (no path left) it is Resolved.
    {
        auto s = test::land_battle(60, 40, {land_unit(1, cell_center(5, 20), 7, 1.5f, 18.0f, kUccVehicle),
                                            land_unit(2, cell_center(12, 20), 7, 1.5f, 18.0f, kUccVehicle)});  // parked on the line
        SimRng rng(2);
        MoveOrder o;
        o.units = {1};
        o.destination = cell_center(55, 20);
        s.move(o, rng, 0);
        uint32_t f = 0, seq = UINT32_MAX, kept = 0;
        for (; f < 200; ++f) {
            s.tick(f, rng);
            if (s.collisions().list().size() == 1 && s.collisions().list()[0].kind == CollisionKind::MovingVsStopped &&
                s.collisions().list()[0].a == 1 && s.collisions().list()[0].b == 2) {
                if (seq == UINT32_MAX) seq = s.collisions().list()[0].seq;
                if (s.collisions().list()[0].seq == seq && ++kept == 3) break;  // persisted across frames
            }
        }
        CHECK(seq != UINT32_MAX && kept == 3 && s.collisions().list()[0].state == CollisionState::PathAround);
        CHECK(s.stats().dynamic_repaths == 1);  // one search for the record, not one per check
        const uint32_t resolved0 = s.stats().collisions_resolved;
        const ObjectId one = 1;
        s.stop(std::span<const ObjectId>(&one, 1));
        s.tick(++f, rng);
        CHECK(s.collisions().list().empty() && s.stats().collisions_resolved == resolved0 + 1 && s.stats().collisions_cancelled == 0);
    }
    // Quota (MOVEMENT 5.4.1 driver step 2): with a zero quota a record is never decided - it stays in state
    // None, which answers max speed, so the mover walks on through the blocker's footprint; no dynamic search runs and
    // nothing is displaced (retail has no instant shove).
    {
        MovementConfig cfg;
        cfg.constants.dynamic_land_complexity_quota = 0;
        auto s = test::land_battle(60, 40, {land_unit(1, cell_center(5, 20), 7, 1.5f, 18.0f, kUccVehicle),
                                            land_unit(2, cell_center(30, 20), 7, 1.5f, 18.0f, kUccVehicle)}, cfg);
        SimRng rng(3);
        MoveOrder o;
        o.units = {1};
        o.destination = cell_center(55, 20);
        s.move(o, rng, 0);
        bool all_fallback = true;
        bool ground = true;
        for (uint32_t f = 0; f < 3000; ++f) {
            s.tick(f, rng);
            for (const CollisionLayer::Step& st : s.collisions().last_order()) all_fallback = all_fallback && !st.full;
            ground = ground && s.grid().passable_world(s.view(1).pos, s.mask_of(1));
            if (!s.view(1).has_goal) break;
        }
        CHECK(all_fallback && s.stats().dynamic_repaths == 0 && s.stats().quota_deferrals > 0);
        CHECK(ground && s.view(1).arrived && distance(s.view(1).pos, cell_center(55, 20)) < 1.0f);
        CHECK(s.view(2).pos == cell_center(30, 20));  // the blocker stands where it stood
    }
}

// ---------------------------------------------------------------- land scenario (group moves + collisions)
static void build_land_scenario(MovementSystem& sys, uint32_t units) {
    PassabilityGrid g = random_maze(96, 96, 99, 20);
    // Clear spawn and destination areas.
    for (int32_t y = 4; y < 22; ++y)
        for (int32_t x = 4; x < 30; ++x) g.set_base(x, y, kPassClear);
    for (int32_t y = 70; y < 90; ++y)
        for (int32_t x = 60; x < 90; ++x) g.set_base(x, y, kPassClear);
    g.set_playable_box({20.0f, 20.0f}, {1880.0f, 1880.0f});
    sys.set_grid(std::move(g));
    for (uint32_t i = 0; i < units; ++i) {
        const int32_t cls = i % 3 == 0 ? 7 : 0;
        const float r = cls == 7 ? 18.0f : 6.0f;
        UnitDesc d = land_unit(static_cast<ObjectId>(1 + i * 3), cell_center(5 + static_cast<int32_t>(i % 12) * 2, 5 + static_cast<int32_t>(i / 12) * 2),
                               cls, cls == 7 ? 1.4f : 1.0f, r, cls == 7 ? kUccVehicle : kUccInfantry);
        d.hero = i == 5;
        CHECK(sys.add_unit(d));
    }
}

// bkm2 t01 / t02 (MOVEMENT §5.4.7 items 3.4 / 3.5 / 4): the units stopped by their own TerrainCollision
// record, observed per tick through the public views. A Terrain record in state None (0, waiting for its decision)
// before a tick that is gone after it, while its unit walks no detour (a taken detour moves the record to Resolving and
// keeps it), stopped its unit: own cell impassable, Path Around failed, or no base path. One unit can lose several
// records in one tick (no duplicate rule, item 1: the first decision stops it and clears its paths, the next one then
// has no base path). The kinds are the stats counters that moved in that tick, named only when one unit stopped in it.
// Observation only: nothing here feeds the simulation.
namespace {
struct TerrainStop {
    ObjectId id = -1;
    uint32_t frame = 0;
    std::string kind;  // one letter per record: 'c' own cell, 'f' failed detour, 'n' no base path; "?" several units
};
struct TerrainStopLog {
    std::vector<TerrainStop> stops;
    std::vector<std::pair<uint32_t, ObjectId>> waiting;  // scratch: (record seq, unit) in state None before the tick
};
}  // namespace
static void terrain_stops_before(const MovementSystem& sys, TerrainStopLog& t) {
    t.waiting.clear();
    for (const CollisionObject& c : sys.collisions().list())
        if (c.kind == CollisionKind::Terrain && c.state == CollisionState::Active) t.waiting.push_back({c.seq, c.a});
}
static void terrain_stops_after(const MovementSystem& sys, TerrainStopLog& t, uint32_t frame, const MovementStats& s0) {
    const MovementStats& s1 = sys.stats();
    const uint32_t dc = s1.terrain_stops_cell - s0.terrain_stops_cell, df = s1.terrain_stops_failed - s0.terrain_stops_failed,
                   dn = s1.terrain_stops_nobase - s0.terrain_stops_nobase;
    const size_t first = t.stops.size();
    for (const auto& [seq, id] : t.waiting) {
        bool kept = false;
        for (const CollisionObject& c : sys.collisions().list()) kept = kept || c.seq == seq;
        if (kept || !sys.has_unit(id) || sys.view(id).pushed) continue;
        bool seen = false;
        for (size_t i = first; i < t.stops.size(); ++i) seen = seen || t.stops[i].id == id;
        if (!seen) t.stops.push_back({id, frame, "?"});
    }
    if (t.stops.size() == first + 1) t.stops.back().kind = std::string(dc, 'c') + std::string(df, 'f') + std::string(dn, 'n');
    if ((dc + df + dn > 0 || t.stops.size() != first) && std::getenv("BKM2_DEBUG")) {
        std::printf("  [stop] frame %u: d cell %u failed %u nobase %u, waiting", frame, dc, df, dn);
        for (const auto& [seq, id] : t.waiting) std::printf(" %d(#%u)", id, seq);
        std::printf(", found");
        for (size_t i = first; i < t.stops.size(); ++i) std::printf(" %d", t.stops[i].id);
        std::printf("; records now:");
        for (const CollisionObject& c : sys.collisions().list())
            if (c.kind == CollisionKind::Terrain) std::printf(" %d/%u/c%u", c.a, static_cast<unsigned>(c.state), c.created);
        std::printf("\n");
    }
}

// Runs until every unit stopped; returns frames. Checks passability every frame.
static uint32_t run_land(MovementSystem& sys, uint32_t first, uint32_t max_frames, SimRng& rng, const ParallelFor& pf,
                         bool& on_ground, CrcLog* log = nullptr, CrcRegistry* reg = nullptr, TerrainStopLog* stops = nullptr) {
    on_ground = true;
    uint32_t f = first;
    MovementStats s0;
    for (; f < first + max_frames; ++f) {
        if (stops) {
            terrain_stops_before(sys, *stops);
            s0 = sys.stats();
        }
        sys.tick(f, rng, pf);
        if (stops) terrain_stops_after(sys, *stops, f, s0);
        bool any = false;
        for (ObjectId id : sys.unit_ids()) {
            const UnitView v = sys.view(id);
            if (!sys.grid().passable_world(v.pos, sys.mask_of(id))) on_ground = false;
            any = any || v.has_goal;
        }
        if (log && reg) log->records.push_back(reg->capture(f));
        if (!any) break;
    }
    return f - first;
}

// mov1 t04 (BKR1_RE_ANSWERS Q5 [H]): pack +0x28c. A vehicle (max speed 1.5 x 1.56 = 2.34: L = max(60, 30 x 2.0 x
// 2.34) = 140.4) ordered 400 along x: the byte is false while the rest of its path is longer than L, turns true within
// one rebuild (8 frames) of the rest dropping below L, and is not written while the unit stands (sticky).
static void test_mov1_near_end() {
    MovementSystem s{MovementConfig{}};
    PassabilityGrid g;
    g.init(60, 40);
    s.set_grid(std::move(g));
    s.add_unit(land_unit(1, cell_center(5, 20), 7, 1.5f, 18.0f, kUccVehicle));
    SimRng rng(7);
    MoveOrder o;
    o.units = {1};
    o.destination = cell_center(25, 20);
    s.move(o, rng, 0);
    const float vmax = s.view(1).max_speed, look = std::max(60.0f, 60.0f * vmax);
    uint32_t first_true = 0, below = 0;
    bool early = false;
    for (uint32_t f = 0; f < 600 && !s.view(1).arrived; ++f) {
        s.tick(f, rng, serial_for);
        const UnitView v = s.view(1);
        const float rest = distance(v.pos, cell_center(25, 20));
        if (below == 0 && rest < look && v.speed > 0.0f) below = f;
        if (v.near_end && first_true == 0) first_true = f;
        early = early || (v.near_end && rest > look + 1e-3f);
    }
    std::printf("mov1 near_end: L %.2f, rest below L at frame %u, byte set at frame %u\n", static_cast<double>(look), below, first_true);
    CHECK(s.view(1).arrived && below > 0 && first_true >= below && first_true <= below + 8 && !early);
    CHECK(s.view(1).near_end);  // standing: not rewritten
}

static void test_land_group() {
    MovementSystem sys{MovementConfig{}};
    build_land_scenario(sys, 36);
    SimRng rng(1234);
    MoveOrder o;
    o.units = sys.unit_ids();
    o.destination = cell_center(75, 80);
    o.flags = kMoveFlagQueue;
    sys.move(o, rng, 0);
    CHECK(rng.draws() >= 36);  // one start delay per unit
    bool ground = true;
    // s78n t23 review fix 2: 6101 frames. Units 13 and 49 stand from frame ~300 to ~4800 as M of Starved records (state
    // 15, MOVEMENT 5.4.6) with 85: M stands while it has more than one collision record (13 is also S of a Path Around
    // record of 19), and a Starved record has no contact or end test of its own - it ends by validity when 85 stops at
    // its goal. Retail-literal by the spec; the bound allows that one hold.
    // s78n t26 review round 2: with infantry and vehicles in one formation (MOVEMENT §4.2 step 2 item 4 [H]: recruitment
    // by locomotor kind, not by movement mask) the run ends in a jam of four units in the maze, from frame ~1000 to the
    // cap: vehicle 19 is M of a Starved record (state 15) with its formation mate 55 and also M of a Pass record (state 4)
    // with 37 of another formation; state 15 answers M 0 and path-arounds it only while M has exactly one collision
    // record (MOVEMENT §5.4.6 state table, row 15 [H]), so 19 stands; the Pass records hold their S (37 behind 19, 55 behind
    // 37, 16 held by 55) at speed 0 while M passes, and no record of the four ends (Starved has no contact or end test;
    // no jam breaker in retail, RE f36dc98b). The jammed units are counted apart and checked to be exactly that cycle.
    // s78p: with one formation path per formation and each member on its lane the formations no longer cross in
    // the maze, so the cycle does not form; all 36 arrive at frame ~8460 (the lanes are longer than the singly planned
    // paths). The cap is 9000; the jam bound stays for the record.
    // the run is deterministic, so its counts are checked exactly as measured (dev 7f063b20, MSVC and
    // clang): see the checks below the summary line.
    TerrainStopLog tlog;
    const uint32_t frames = run_land(sys, 0, 9000, rng, serial_for, ground, nullptr, nullptr, &tlog);
    uint32_t arrived = 0, near = 0;
    std::vector<ObjectId> far_ids;
    for (ObjectId id : sys.unit_ids()) {
        const UnitView v = sys.view(id);
        if (v.arrived) ++arrived;
        if (distance(v.pos, cell_center(75, 80)) < 400.0f) ++near;
        else far_ids.push_back(id);
        if (!v.arrived && std::getenv("MOVEMENT_DEBUG"))
            std::printf("  unit %d at (%.1f,%.1f) goal (%.1f,%.1f) has_goal %d failed %d speed %.2f pushed %d path %zu\n", id,
                        static_cast<double>(v.pos.x), static_cast<double>(v.pos.y), static_cast<double>(v.goal.x),
                        static_cast<double>(v.goal.y), v.has_goal ? 1 : 0, v.failed ? 1 : 0, static_cast<double>(v.speed), v.pushed ? 1 : 0,
                        sys.land_path(id).size());
    }
    const MovementStats& st = sys.stats();
    // s78n t24 (MOVEMENT §5.4.7 item 3.5 and "Rejoin candidates of a kind-3 Path Around" item 5): a failed step makes a
    // TerrainCollision record; when its Path Around fails, the unit is stopped where it stands, its order is lost, and it
    // counts as arrived (the formation's member is done). Retail: no retry. Those units are counted apart; every other
    // unit arrives at the destination.
    const uint32_t stops = st.terrain_stops_failed + st.terrain_stops_nobase + st.terrain_stops_cell;
    std::printf("land group: 36 units, %u frames, %u arrived, %u near destination; paths %u (fail %u), replans %u, "
                "collision checks %u, dynamic repaths %u, quota deferrals %u, early arrivals %u, blocked steps %u; terrain "
                "records %u, detours %u, stops %u (failed detour %u, no base %u, cell %u)\n",
                frames, arrived, near, st.paths_planned, st.path_failures, st.replans, st.collision_checks, st.dynamic_repaths,
                st.quota_deferrals, st.early_arrivals, st.blocked_steps, st.terrain_records, st.terrain_detours, stops,
                st.terrain_stops_failed, st.terrain_stops_nobase, st.terrain_stops_cell);
    uint32_t jammed = 0;
    bool cycle = true;
    for (ObjectId id : sys.unit_ids()) {
        const UnitView v = sys.view(id);
        if (v.arrived) continue;
        ++jammed;
        // held at speed 0 by a MovingVsMoving record in state 15 (as its M, which has another record) or in Pass (as S)
        bool held = false;
        for (const CollisionObject& c : sys.collisions().list()) {
            if (c.kind != CollisionKind::MovingVsMoving || (c.a != id && c.b != id)) continue;
            const bool is_a = c.a == id;
            const bool zero = (is_a ? c.speed_a : c.speed_b) == 0.0f;
            const bool is_m = (c.master == 0) == is_a;
            if (c.state == CollisionState::Starved && is_m && zero) {
                uint32_t n = 0;
                for (const CollisionObject& k : sys.collisions().list()) n += (k.a == id || k.b == id) ? 1u : 0u;
                held = held || n > 1;
            }
            if (c.state == CollisionState::Pass && !is_m && zero) held = true;
        }
        cycle = cycle && held && v.has_goal && v.speed == 0.0f;
    }
    std::printf("land group: %u unit(s) jammed in a Starved / Pass cycle (MOVEMENT 5.4.6 row 15), cycle %d\n", jammed, cycle ? 1 : 0);
    // mov3 t05 (BKR2_RE_ANSWERS Q1): the zero-fraction corners split (corner 0 / later; corridor alone / line test / f_min)
    std::printf("land group: corner fractions 0: %u (corner 0: %u; corridor alone %u, line test %u, below f_min %u), slowed %u\n",
                st.corner_zero, st.corner_zero_first, st.corner_zero_corridor, st.corner_zero_line, st.corner_zero_fmin,
                st.corner_slowed);
    CHECK(st.corner_zero == st.corner_zero_corridor + st.corner_zero_line + st.corner_zero_fmin);
    for (const TerrainStop& t : tlog.stops) {
        const UnitView v = sys.view(t.id);
        std::printf("land group: unit %d stopped by its TerrainCollision record(s) at frame %u (kinds %s) at (%.3f, %.3f), %.1f "
                    "from the destination\n",
                    t.id, t.frame, t.kind.c_str(), static_cast<double>(v.pos.x), static_cast<double>(v.pos.y),
                    static_cast<double>(distance(v.pos, cell_center(75, 80))));
    }
    for (ObjectId id : far_ids) std::printf("land group: unit %d ended 400 or more from the destination\n", id);
    // exact, as measured (a port measurement; retail's count for this maze is unknown). The jam check is
    // PROVISIONAL: the Starved / Pass cycle of the s78n t26 review formed without the formation path / lanes
    // (s78p) and may have been a port artefact rather than retail; with them no unit jams. Every unit arrives
    // (36), one of them only as "done": unit 1 is stopped at frame 365 by its own TerrainCollision records (MOVEMENT
    // §5.4.7 item 7: its order is lost and the member counts as arrived) - it had two records waiting (no duplicate rule,
    // item 1); the first decision's kind-3 Path Around failed (the "failed detour" stop), which cleared its paths, so the
    // second found no base path (the "no base" stop). It is the one unit that ends 400 or more from the destination.
    // mov1 (2026-11-17, BKR1 / BKR2 answers ported; a port measurement, MSVC and clang): the jam check is final - a starved
    // M with other records detours (0x505630 counts only its state-15 master records), and with 0x677e40's concave terrain
    // corners and the retail tick order every unit arrives, all 36 near the destination, at frame 1955; no terrain stop
    // (3 records, 3 detours); before mov1: 8402 frames, 2 terrain stops of unit 1.
    // mov2 t04 (2026-11-17, the corner pass reads the tracker flags taken before the last walk): 2025 frames, all 36 near
    // the destination, 9 terrain records and 9 detours, no stop. mov2 (2026-11-20, MSVC): with the rejoin tracker (t08)
    // alone unit 16 was stopped by a failed detour (1977 frames); with the members walking copies of the formation path
    // (t01), the 3-D recruitment (t03) and the rest of mov2: 2072 frames, all 36 near, 9 records / 9 detours, no stop.
    // #282 (2026-11-23, MSVC; a 0x15 restart short of the last waypoint ends its frame, 0x61fc30 [H]): 2093 frames, all 36
    // near, 11 records / 11 detours, no stop.
    CHECK(ground && frames == 2093 && arrived == 36 && jammed == 0 && cycle);
    CHECK(near == 36 && stops == 0);
    CHECK(st.terrain_records == 11 && st.terrain_detours == 11);
    CHECK(tlog.stops.empty() && far_ids.empty());

    // Head-on corridor: two units swap ends through a 3-cell-wide corridor.
    MovementSystem s2{MovementConfig{}};
    PassabilityGrid g;
    g.init(60, 20);
    std::vector<uint32_t> v(60 * 20, kPassImpassable);
    for (int y = 8; y <= 10; ++y)
        for (int x = 2; x < 58; ++x) v[static_cast<size_t>(y) * 60 + static_cast<size_t>(x)] = kPassClear;
    g.set_base(v);
    s2.set_grid(std::move(g));
    s2.add_unit(land_unit(1, cell_center(4, 9), 0, 1.0f, 6.0f, kUccInfantry));
    s2.add_unit(land_unit(2, cell_center(55, 9), 0, 1.0f, 6.0f, kUccInfantry));
    MoveOrder a, b;
    a.units = {1};
    a.destination = cell_center(55, 9);
    b.units = {2};
    b.destination = cell_center(4, 9);
    s2.move(a, rng, 0);
    s2.move(b, rng, 0);
    bool g2 = true;
    const uint32_t f2 = run_land(s2, 0, 3000, rng, serial_for, g2);
    CHECK(g2 && s2.view(1).arrived && s2.view(2).arrived && f2 < 3000);
    CHECK(distance(s2.view(1).pos, cell_center(55, 9)) < 1.0f && distance(s2.view(2).pos, cell_center(4, 9)) < 1.0f);

    // Stopped blocker on the path: path around (dynamic pathfinder) and arrive.
    MovementSystem s3{MovementConfig{}};
    PassabilityGrid g3;
    g3.init(60, 40);
    s3.set_grid(std::move(g3));
    s3.add_unit(land_unit(1, cell_center(5, 20), 7, 1.5f, 18.0f, kUccVehicle));
    s3.add_unit(land_unit(2, cell_center(30, 20), 7, 1.5f, 18.0f, kUccVehicle));  // parked on the line
    MoveOrder c;
    c.units = {1};
    c.destination = cell_center(55, 20);
    s3.move(c, rng, 0);
    bool g3ok = true;
    run_land(s3, 0, 2000, rng, serial_for, g3ok);
    CHECK(g3ok && s3.view(1).arrived && distance(s3.view(1).pos, cell_center(55, 20)) < 1.0f && s3.stats().dynamic_repaths >= 1);
    CHECK(distance(s3.view(2).pos, cell_center(30, 20)) < 1.0f);  // the blocker was not pushed

    // Destination occupied by a stopped unit (MOVEMENT 5.4.1 0x684710 / 0x685e10): the early-arrival cut - the
    // path ends at the last point where the mover's box (hx + 5, hy) is clear of the standing unit (18 + 5 + 18 = 41,
    // found in steps of 5, cut 3 more).
    MovementSystem s4{MovementConfig{}};
    PassabilityGrid g4;
    g4.init(40, 40);
    s4.set_grid(std::move(g4));
    s4.add_unit(land_unit(1, cell_center(5, 5), 7, 1.5f, 18.0f, kUccVehicle));
    MoveOrder d;
    d.units = {1};
    d.destination = cell_center(30, 30);
    s4.move(d, rng, 0);
    // (the blocker comes after the order - the destination check 0x439360 of the order would move the goal off
    // a unit that already stands there)
    // mov1 t04 (BKR1 Q5 [H]): a destination counts as blocked only once the mover's approximation byte +0x28c (rebuilt
    // every 8 frames) says its path ends within L = max(60, 60 x max speed), so the blocker comes inside that range
    for (uint32_t f = 0; f < 2000 && !s4.view(1).arrived; ++f) {
        if (s4.view(2).id != 2 && distance(s4.view(1).pos, cell_center(30, 30)) < 75.0f)
            CHECK(s4.add_unit(land_unit(2, cell_center(30, 30), 7, 1.5f, 18.0f, kUccVehicle)));
        s4.tick(f, rng, serial_for);
    }
    // s78n t18 review: the bound the comment derives - the first clear point is 41 .. 46 before the standing unit (steps of
    // 5 from the path end), the cut takes 3 more, and the walker stops on the cut path's end: 44 .. 49
    const float d4 = distance(s4.view(1).pos, cell_center(30, 30));
    std::printf("early arrival: stopped %.3f before the standing unit (cuts %u, dynamic re-paths %u)\n", static_cast<double>(d4),
                s4.stats().early_arrivals, s4.stats().dynamic_repaths);
    CHECK(s4.view(1).arrived && d4 >= 44.0f - 1e-3f && d4 <= 49.0f + 1e-3f && s4.stats().early_arrivals == 1);

    // a1j t02 (A1_READINGS §36.4): a Giant Vehicle pushes a stopped unit it does not crush aside (0x684f90 -> 0x6859a0)
    // and keeps its path: no path-around, it arrives at its destination, the parked infantry stands off the line.
    MovementSystem s5{MovementConfig{}};
    PassabilityGrid g5;
    g5.init(60, 40);
    s5.set_grid(std::move(g5));
    s5.add_unit(land_unit(1, cell_center(5, 20), 11, 1.0f, 30.0f, kUccGiantVehicle));
    s5.add_unit(land_unit(2, cell_center(30, 20), 0, 1.5f, 5.0f, kUccInfantry));  // parked on the line
    MoveOrder e;
    e.units = {1};
    e.destination = cell_center(55, 20);
    s5.move(e, rng, 0);
    bool g5ok = true;
    run_land(s5, 0, 3000, rng, serial_for, g5ok);
    const V2 pushed = s5.view(2).pos;
    std::printf("giant push: arrived %d, dynamic re-paths %u, infantry moved to (%.1f, %.1f)\n", s5.view(1).arrived ? 1 : 0,
                s5.stats().dynamic_repaths, static_cast<double>(pushed.x), static_cast<double>(pushed.y));
    CHECK(g5ok && s5.view(1).arrived && distance(s5.view(1).pos, cell_center(55, 20)) < 1.0f && s5.stats().dynamic_repaths == 0);
    CHECK(std::fabs(pushed.y - cell_center(30, 20).y) > 5.0f);
}

// a1k t03 (A1_READINGS §40): the push's free-position search 0x440f90, the pushed move and what follows it.
static void test_push_search() {
    // A Giant Vehicle (radius 30) on the line y = row 20 meets parked infantry (radius 5) on the line. The infantry is on
    // the line (cross = 0: the right side, d = heading - 45 degrees); the search samples the 45-degree arc from d and the
    // first spot off the pusher's path (clearance 30 + 5 + 4 = 39) is ring 12 (radius 60.3) at theta 0, i.e. d itself.
    {
        MovementSystem s{MovementConfig{}};
        PassabilityGrid g;
        g.init(60, 40);
        s.set_grid(std::move(g));
        s.add_unit(land_unit(1, cell_center(5, 20), 11, 1.0f, 30.0f, kUccGiantVehicle));
        s.add_unit(land_unit(2, cell_center(30, 20), 0, 1.5f, 5.0f, kUccInfantry));
        SimRng rng(5);
        MoveOrder o;
        o.units = {1};
        o.destination = cell_center(55, 20);
        s.move(o, rng, 0);
        const V2 b0 = cell_center(30, 20);
        uint32_t f = 0, push_frame = 0, end_frame = 0;
        bool order_kept = true;
        for (; f < 3000; ++f) {
            s.tick(f, rng);
            const UnitView v = s.view(2);
            if (v.pushed && push_frame == 0) push_frame = f;
            if (push_frame && !v.pushed && end_frame == 0) end_frame = f;
            order_kept = order_kept && !v.has_goal && !v.arrived;  // a pushed move is no order
            if (end_frame && !s.view(1).has_goal) break;
        }
        const V2 spot = s.view(2).pos;
        const float ring = 60.3f * 0.70710678f;  // R12 at -45 degrees
        std::printf("push search: pushed at %u, reached the spot at %u, spot (%.2f, %.2f) from (%.2f, %.2f)\n", push_frame,
                    end_frame, static_cast<double>(spot.x), static_cast<double>(spot.y), static_cast<double>(b0.x),
                    static_cast<double>(b0.y));
        CHECK(s.stats().pushes == 1 && s.stats().push_failures == 0 && push_frame > 0 && end_frame > push_frame);
        // s78n t26.4 (MOVEMENT 3.5.1 item 1, 3.5.2 C.7): where 0x15 stopped it on its push path (no snap), within a
        // step plus the side-step drift of the spot
        // two-sided along the push path's last segment b0 -> spot T (open ground: one straight leg, unit
        // dir): from 5 before T's line (0x15's -5) to the coast past it, v^2 / (2a) = vmax / 2 = 1.17 (Infantry 1.5 x
        // LandSpeedMultiplier 1.56 = 2.34; decel unset = vmax, §3.4); across, the side-step drift is the measured exact value
        const V2 tgt{b0.x + ring, b0.y - ring};
        const V2 pdir = normalize_retail(tgt - b0);
        const float along = dot(spot - tgt, pdir), across = dot(spot - tgt, V2{-pdir.y, pdir.x});
        std::printf("push search: end %.4f along the last segment past the spot's line, %.4f across\n", static_cast<double>(along),
                    static_cast<double>(across));
        CHECK(along >= -5.0f && along <= 0.5f * 2.34f + 1e-4f);
        CHECK(std::fabs(spot.x - 643.97f) < 5e-3f && std::fabs(spot.y - 358.45f) < 5e-3f);
        CHECK(order_kept && s.view(1).arrived && distance(s.view(1).pos, cell_center(55, 20)) < 1.0f && s.stats().dynamic_repaths == 0);
        // No return move (MinimumPushReturnDistance / RepushDistance have no reader): the idle unit stays at the spot.
        for (uint32_t n = 0; n < 300; ++n) s.tick(++f, rng);
        CHECK(distance(s.view(2).pos, spot) < 0.01f && !s.view(2).pushed && !s.view(2).has_goal);
    }
    // No free spot: a one-cell corridor leaves no reachable sample off the pusher's path (clearance 10 + 5 + 4 = 19 >
    // the half corridor): the push fails every time and the blocker is never moved (the decision falls through to the
    // path-around / try-again rules; their fallback, not the push, is what lets the Giant Vehicle creep past).
    {
        MovementSystem s{MovementConfig{}};
        PassabilityGrid g;
        g.init(60, 40);
        std::vector<uint32_t> v(60 * 40, kPassImpassable);
        for (int x = 2; x < 58; ++x) v[static_cast<size_t>(20) * 60 + static_cast<size_t>(x)] = kPassClear;
        g.set_base(v);
        s.set_grid(std::move(g));
        s.add_unit(land_unit(1, cell_center(5, 20), 0, 1.0f, 10.0f, kUccGiantVehicle));
        s.add_unit(land_unit(2, cell_center(30, 20), 0, 1.5f, 5.0f, kUccInfantry));
        SimRng rng(6);
        MoveOrder o;
        o.units = {1};
        o.destination = cell_center(55, 20);
        s.move(o, rng, 0);
        bool never_pushed = true;
        for (uint32_t f = 0; f < 1500; ++f) {
            s.tick(f, rng);
            never_pushed = never_pushed && !s.view(2).pushed;
        }
        std::printf("push search, no spot: %u failed pushes, giant at x %.1f\n", s.stats().push_failures,
                    static_cast<double>(s.view(1).pos.x));
        CHECK(never_pushed && s.stats().pushes == 0 && s.stats().push_failures > 0);
        CHECK(distance(s.view(2).pos, cell_center(30, 20)) < 0.01f);
    }
    // The move under the push resumes: the blocker holds an order that has not started yet (path not planned, start
    // frame 900), so it is stopped and gets pushed; the pushed path is walked first, the order stays underneath and
    // runs from the spot when it starts. A new order (or stop) ends a pushed move.
    {
        MovementSystem s{MovementConfig{}};
        PassabilityGrid g;
        g.init(60, 40);
        s.set_grid(std::move(g));
        s.add_unit(land_unit(1, cell_center(5, 20), 11, 1.0f, 30.0f, kUccGiantVehicle));
        s.add_unit(land_unit(2, cell_center(30, 20), 0, 1.5f, 5.0f, kUccInfantry));
        SimRng rng(7);
        MoveOrder o;
        o.units = {1};
        o.destination = cell_center(55, 20);
        s.move(o, rng, 0);
        s.coordinator_update(0, 0, rng);  // each order composes at its own (next) coordinator update
        MoveOrder later;
        later.units = {2};
        later.destination = cell_center(30, 35);
        s.move(later, rng, 900);
        s.coordinator_update(900, 900, rng);
        CHECK(s.view(2).has_goal && s.view(2).start_frame >= 900);
        uint32_t push_frame = 0, end_frame = 0;
        bool kept = true;
        uint32_t f = 0;
        for (; f < 3000; ++f) {
            s.tick(f, rng);
            const UnitView v = s.view(2);
            if (v.pushed && push_frame == 0) push_frame = f;
            if (push_frame && !v.pushed && end_frame == 0) end_frame = f;
            if (push_frame && !end_frame) kept = kept && v.has_goal && distance(v.goal, cell_center(30, 35)) < 1.0f;
            if (v.arrived) break;
        }
        std::printf("push resume: pushed at %u, spot reached at %u, order arrived at %u\n", push_frame, end_frame, f);
        CHECK(push_frame > 0 && push_frame < 900 && end_frame > push_frame && end_frame < 900 && kept);
        CHECK(s.view(2).arrived && distance(s.view(2).pos, cell_center(30, 35)) < 1.0f && f > 900);
        // A stop during a pushed move ends it.
        MovementSystem s2{MovementConfig{}};
        PassabilityGrid g2;
        g2.init(60, 40);
        s2.set_grid(std::move(g2));
        s2.add_unit(land_unit(1, cell_center(5, 20), 11, 1.0f, 30.0f, kUccGiantVehicle));
        s2.add_unit(land_unit(2, cell_center(30, 20), 0, 0.2f, 5.0f, kUccInfantry));  // slow: still walking when stopped
        MoveOrder o2;
        o2.units = {1};
        o2.destination = cell_center(55, 20);
        s2.move(o2, rng, 0);
        bool stopped = false;
        for (uint32_t n = 0; n < 2000 && !stopped; ++n) {
            s2.tick(n, rng);
            if (s2.view(2).pushed) {
                const ObjectId two = 2;
                s2.stop(std::span<const ObjectId>(&two, 1));
                stopped = true;
            }
        }
        CHECK(stopped && !s2.view(2).pushed);
    }
}

// ---------------------------------------------------------------- space
static void test_space() {
    SpaceOccupancy occ;
    occ.set_box({-3000.0f, -3000.0f}, {3000.0f, 3000.0f});
    occ.add_static(-1, {0.0f, 0.0f}, 400.0f, kSpaceStatic | kSpaceAsteroid);
    CHECK(occ.query_static({-1000.0f, 0.0f}, {1000.0f, 0.0f}, 10.0f) == (kSpaceStatic | kSpaceAsteroid));
    CHECK(occ.query_static({-1000.0f, 500.0f}, {1000.0f, 500.0f}, 10.0f) == 0);
    // A moving track in layer 2 crossing a segment at the right time.
    std::vector<SpaceWaypoint> tw(2);
    tw[0].pos = {1000.0f, -1000.0f};
    tw[1].pos = {1000.0f, 1000.0f};
    tw[1].time = 200.0f;
    occ.set_track(5, kLayerFrigate, 50.0f, 100, tw);
    CHECK(occ.query_segment({900.0f, 0.0f}, {1100.0f, 0.0f}, 190.0f, 210.0f, 10.0f, kLayerFrigate, 9, false, 100) == kSpaceMoving);
    CHECK(occ.query_segment({900.0f, 0.0f}, {1100.0f, 0.0f}, 100.0f, 120.0f, 10.0f, kLayerFrigate, 9, false, 100) == 0);
    CHECK(occ.query_segment({900.0f, 0.0f}, {1100.0f, 0.0f}, 190.0f, 210.0f, 10.0f, kLayerCapital, 9, false, 100) == 0);  // other layer
    CHECK(occ.query_point({1000.0f, 1000.0f}, 900.0f, 10.0f, kLayerFrigate, 9, 100) == kSpaceStatic);  // parked after its path
    occ.clear_track(5);

    // Plan around the asteroid.
    MovementConstants k;
    SpaceRequest q;
    q.self = 1;
    q.start = {-1500.0f, 0.0f};
    q.goal = {1500.0f, 0.0f};
    q.start_heading = 0.0f;
    q.speed = 6.0f;
    q.turn_rate = 1.5f;
    q.radius = 60.0f;
    q.hull = 60.0f;
    q.layer = kLayerFrigate;
    SpaceScratch sc;
    SpacePath p;
    CHECK(plan_space_path(occ, k, q, sc, p) && p.ok && !p.fallback && p.wps.size() >= 3);
    bool clear = true;
    float t_prev = -1.0f;
    bool times = true;
    for (size_t i = 0; i < p.wps.size(); ++i) {
        if (p.wps[i].time < t_prev) times = false;
        t_prev = p.wps[i].time;
    }
    // Hermite playback stays clear of the asteroid and reaches the goal.
    SpacePose last;
    float max_step = 0.0f;
    V2 prev = q.start;
    for (float t = 0.0f; t <= p.wps.back().time + 1.0f; t += 1.0f) {
        const SpacePose s = eval_space_path(p.wps, t);
        if (distance(s.pos, {0.0f, 0.0f}) < 400.0f + 30.0f) clear = false;
        max_step = std::max(max_step, distance(prev, s.pos));
        prev = s.pos;
        last = s;
    }
    std::printf("space path: %zu waypoints, %.0f frames, tries %u, pushes %u, max step %.2f\n", p.wps.size(),
                static_cast<double>(p.wps.back().time), p.tries, p.pushes, static_cast<double>(max_step));
    CHECK(clear && times && last.done && last.pos == q.goal && max_step < 2.0f * q.speed);
    // Short moves skip planning; retries kick in with a tiny budget.
    q.goal = {-1480.0f, 10.0f};
    CHECK(plan_space_path(occ, k, q, sc, p) && p.skipped);
    MovementConstants tight = k;
    tight.space_pathfind_max_expansions = 20;
    q.goal = {1500.0f, 0.0f};
    CHECK(plan_space_path(occ, tight, q, sc, p) && p.tries > 1);
    // Destination search: a goal inside the asteroid moves to a free ring point biased toward the ship.
    const V2 dst = find_space_destination(occ, k, {0.0f, 0.0f}, {-2000.0f, 0.0f}, 60.0f, kLayerFrigate, 1, 0, {});
    CHECK(distance(dst, {0.0f, 0.0f}) >= 400.0f + 72.0f && dst.x < 0.0f);
    // #1407 the space attack approach (0x417520 -> 0x59caa0, start radius 0): rings 0, 50, 100, ... from the goal, so the
    // first free point toward the ship is the 500 ring (450 < 400 + 72), not the 80.4 + 50 n ring of the default.
    const V2 dst0 = find_space_destination(occ, k, {0.0f, 0.0f}, {-2000.0f, 0.0f}, 60.0f, kLayerFrigate, 1, 0, {}, 0.0f);
    CHECK(std::fabs(distance(dst0, {0.0f, 0.0f}) - 500.0f) < 0.01f && dst0.x < 0.0f && std::fabs(dst0.y) < 0.01f);
    // Hermite: zero-length segment interpolates yaw.
    std::vector<SpaceWaypoint> turn(2);
    turn[0].heading = 0.0f;
    turn[1].heading = 90.0f;
    turn[1].time = 10.0f;
    CHECK(std::fabs(eval_space_path(turn, 5.0f).heading - 45.0f) < 1e-4f);
    // Path line samples: a turn in place adds nothing; a 90-degree curve is cut into 9 pieces (heading rule beats
    // ceil(141 / 25) = 6) that leave the chord; the ends are the waypoints; empty in, empty out.
    {
        std::vector<SpaceWaypoint> curve(3);
        curve[0].heading = 0.0f;
        curve[1].heading = 0.0f;  // same position as [0]: a turn in place
        curve[1].time = 2.0f;
        curve[2].pos = {100.0f, 100.0f};
        curve[2].heading = 90.0f;
        curve[2].time = 17.0f;
        curve[1].speed = curve[2].speed = 10.0f;
        const std::vector<V2> s = sample_space_path(curve, 25.0f);
        CHECK(s.size() == 10 && s.front() == V2{} && s.back() == curve[2].pos);
        float off = 0.0f;
        for (const V2 sp : s) off = std::max(off, std::fabs(sp.x - sp.y));
        CHECK(off > 10.0f);
        CHECK(sample_space_path({}, 25.0f).empty());
    }
}

// StableRows keeps a vector's order through inserts and erases anywhere, while the rows left in it stay where they are; an
// erased row lets go of what it owned, and its place is used again.
static void test_stable_rows() {
    StableRows<std::shared_ptr<int>> rows;
    std::vector<std::shared_ptr<int>> want;
    std::map<int, const void*> where;  // value -> its row's address
    SimRng r(77);
    bool same = rows.empty();
    for (int n = 0; n < 3000; ++n) {
        const bool grow = want.empty() || r.range_int(0, 99) < (n < 1500 ? 65 : 45);
        const auto at = static_cast<size_t>(r.range_int(0, static_cast<int32_t>(want.size()) - (grow ? 0 : 1)));
        if (grow) {
            const auto value = std::make_shared<int>(n);
            where[n] = &rows.insert(at, value);
            want.insert(want.begin() + static_cast<std::ptrdiff_t>(at), value);
        } else {
            const std::shared_ptr<int> gone = want[at];
            rows.erase(at);
            want.erase(want.begin() + static_cast<std::ptrdiff_t>(at));
            same = same && gone.use_count() == 1;
        }
        same = same && rows.size() == want.size();
        size_t i = 0;
        for (const std::shared_ptr<int>& row : std::as_const(rows)) {
            same = same && row == want[i] && &row == &rows[i] && &row == where[*row];
            ++i;
        }
        same = same && i == want.size();
    }
    CHECK(same && where.size() > 1000 && want.size() > 64);  // several chunks, most places used more than once
}

// find_space_destination's rings, each candidate tried in turn.
template <class Free>
static V2 first_free_on_rings(const MovementConstants& k, V2 goal, V2 from, float clear, float r, const Free& free) {
    if (free(goal)) return goal;
    for (int ring = 0; ring < 40; ++ring, r += k.destination_search_radius_increment_space) {
        const uint32_t count = static_cast<uint32_t>(std::floor(static_cast<float>(dmath::kTwoPi) * r / clear)) + 1u;
        for (uint32_t i = 0; i < count; ++i) {
            const float a = 360.0f * static_cast<float>(i) / static_cast<float>(count);
            const V2 q = goal + dir_from_deg(heading_deg(from - goal) + a) * (r * (0.5f + 0.25f * (1.0f + dmath::cos(a * kDegToRad))));
            if (free(q)) return q;
        }
    }
    return goal;
}

// #2305: a goal deep inside a hull. The search passes over the candidates an estimate settles together, and still takes the
// first free one; around the largest hull no ring reaches the edge.
static void test_space_destination_in_hull() {
    const MovementConstants k;
    const V2 from{-3000.0f, 700.0f};
    for (const float hull : {60.0f, 350.0f, 900.0f, 1700.0f, 2600.0f})
        for (const V2 off : {V2{}, V2{40.0f, -25.0f}, V2{0.8f * hull, 0.3f * hull}})
            for (const float unit : {3.0f, 25.0f, 110.0f}) {
                SpaceOccupancy occ;
                occ.set_box({-9000.0f, -9000.0f}, {9000.0f, 9000.0f});
                occ.add_static(-1, off, hull, kSpaceStatic);
                occ.add_static(-2, off + V2{-hull - 150.0f, 0.0f}, 130.0f, kSpaceStatic);
                const float clear = std::max(unit * k.occupation_radius_coefficient_space, 1.0f);
                const auto free = [&](V2 p) { return occ.query_static(p, p, clear) == 0; };
                const V2 want = first_free_on_rings(k, {}, from, clear, std::max(unit * 1.34f, clear), free);
                CHECK(find_space_destination(occ, k, {}, from, unit, kLayerFrigate, 1, 0, {}) == want);
                CHECK((want == V2{}) == (hull > 2000.0f && length(off) < 100.0f));
            }
}

// SpaceOccupancy::build_index (query_segment visits only the entries near the query) answers every query as the
// full scan does: random statics and tracks, random segments, layers, self ids and times, static / no static; a mutation
// drops the index (full scan again) until the next build; a non-finite query scans everything.
static void test_space_index() {
    SimRng r(1234);
    auto rf = [&r](float lo, float hi) { return r.range_float(lo, hi); };
    SpaceOccupancy occ;
    occ.set_box({-6000.0f, -6000.0f}, {6000.0f, 6000.0f});
    for (int32_t i = 0; i < 40; ++i)
        occ.add_static(-1 - i, {rf(-5000.0f, 5000.0f), rf(-5000.0f, 5000.0f)}, rf(20.0f, 600.0f),
                       i % 3 == 0 ? (kSpaceStatic | kSpaceAsteroid) : kSpaceStatic);
    for (int32_t i = 0; i < 30; ++i) {
        std::vector<SpaceWaypoint> wps(static_cast<size_t>(r.range_int(1, 5)));
        float t = 0.0f;
        V2 p{rf(-5000.0f, 5000.0f), rf(-5000.0f, 5000.0f)};
        for (SpaceWaypoint& w : wps) {
            w.pos = p;
            w.time = t;
            p = p + V2{rf(-900.0f, 900.0f), rf(-900.0f, 900.0f)};
            t += rf(10.0f, 200.0f);
        }
        const SpaceHull round{rf(20.0f, 150.0f)};
        occ.set_track(10 + i, i % 2 ? kLayerFrigate : kLayerCapital, i % 3 ? round : SpaceHull{round.side * 0.3f, round.side},
                      static_cast<uint32_t>(r.range_int(0, 300)), wps);
    }
    auto compare = [&](const SpaceOccupancy& indexed, int32_t n) {
        bool same = true;
        int32_t hits = 0;
        for (int32_t k = 0; k < n; ++k) {
            const V2 a{rf(-6500.0f, 6500.0f), rf(-6500.0f, 6500.0f)};
            const V2 b = k % 4 == 0 ? a : a + V2{rf(-2500.0f, 2500.0f), rf(-2500.0f, 2500.0f)};
            const float t0 = rf(0.0f, 900.0f), t1 = t0 + rf(-50.0f, 300.0f);
            const SpaceHull radius{rf(0.0f, 300.0f), rf(0.0f, 300.0f)};
            const uint32_t layer = k % 3 == 0 ? kLayerFrigate : (k % 3 == 1 ? kLayerCapital : (kLayerFrigate | kLayerCapital));
            const ObjectId self = k % 5 == 0 ? static_cast<ObjectId>(10 + k % 30) : (k % 5 == 1 ? static_cast<ObjectId>(-1 - k % 40) : 999);
            const bool with_static = k % 2 == 0;
            const auto now = static_cast<uint32_t>(r.range_int(0, 600));
            const uint32_t x = indexed.query_segment(a, b, t0, t1, radius, layer, self, with_static, now);
            same = same && x == occ.query_segment(a, b, t0, t1, radius, layer, self, with_static, now);
            hits += x != 0 ? 1 : 0;
        }
        return same && hits > n / 20;
    };
    CHECK(!occ.index_valid());
    SpaceOccupancy ix = occ;
    ix.build_index();
    CHECK(ix.index_valid() && compare(ix, 4000));
    // A mutation drops the index; queries stay right; the rebuild indexes the new entries.
    ix.add_static(-100, {0.0f, 0.0f}, 300.0f, kSpaceStatic);
    occ.add_static(-100, {0.0f, 0.0f}, 300.0f, kSpaceStatic);
    CHECK(!ix.index_valid() && compare(ix, 500));
    ix.build_index();
    std::vector<SpaceWaypoint> w2(2);
    w2[0].pos = {-4000.0f, 4000.0f};
    w2[1].pos = {4000.0f, -4000.0f};
    w2[1].time = 400.0f;
    ix.clear_track(12);
    occ.clear_track(12);
    ix.set_track(77, kLayerFrigate, 80.0f, 50, w2);
    occ.set_track(77, kLayerFrigate, 80.0f, 50, w2);
    CHECK(!ix.index_valid());
    ix.build_index();
    CHECK(ix.index_valid() && compare(ix, 2000));
    // The entries as circles at one frame answer a point as the query does (ix indexed, occ scanned).
    {
        bool same = true;
        int32_t hits = 0, moved = 0;
        V2 p;
        for (int32_t n = 0; n < 3000; ++n) {
            const auto now = static_cast<uint32_t>(n / 10 * 3);
            // half the frames ask about neighbouring points, as the units of one order do
            if (n % 10 == 0 || n / 10 % 2 == 0) p = {rf(-5500.0f, 5500.0f), rf(-5500.0f, 5500.0f)};
            else p = p + V2{rf(-90.0f, 90.0f), rf(-90.0f, 90.0f)};
            const float radius = rf(1.0f, 200.0f), at = static_cast<float>(now), end = 4294967296.0f;
            const uint32_t layer = n % 3 == 0 ? kLayerFrigate : (n % 3 == 1 ? kLayerCapital : kLayerFighter);
            const ObjectId self = n % 2 ? static_cast<ObjectId>(10 + n % 30) : static_cast<ObjectId>(-1 - n % 40);
            bool hit = false;
            for (const SpaceOccupancy::Covered& c : occ.covered_near(now, p, radius))
                hit = hit || (c.id != self && (c.layer == 0 || (c.layer & layer) != 0) && c.within(p, radius));
            same = same && hit == (ix.query_segment(p, p, at, end, radius, layer, self, true, now) != 0) &&
                   hit == (occ.query_segment(p, p, at, end, radius, layer, self, true, now) != 0);
            hits += hit ? 1 : 0;
            // the destination search returns what trying every ring point with that query does
            MovementConstants mk;
            const float unit = rf(5.0f, 60.0f), clear = std::max(unit * mk.occupation_radius_coefficient_space, 1.0f);
            const float start = n % 5 == 0 ? 0.0f : -1.0f;  // 0: from the goal outward (#1407)
            const V2 from{rf(-5500.0f, 5500.0f), rf(-5500.0f, 5500.0f)};
            std::vector<ReservedSpot> reserved(static_cast<size_t>(n % 4));
            for (ReservedSpot& s : reserved) s = {p + V2{rf(-150.0f, 150.0f), rf(-150.0f, 150.0f)}, rf(5.0f, 80.0f)};
            const auto free = [&](V2 q) {
                for (const ReservedSpot& s : reserved)
                    if (length_sq(q - s.pos) < (clear + s.radius) * (clear + s.radius)) return false;
                return occ.inside_box(q) && occ.query_segment(q, q, at, end, clear, layer, self, true, now) == 0;
            };
            const V2 want = first_free_on_rings(mk, p, from, clear, start < 0.0f ? std::max(unit * 1.34f, clear) : start, free);
            same = same && find_space_destination(occ, mk, p, from, unit, layer, self, now, reserved, start) == want;
            moved += want == p ? 0 : 1;
        }
        CHECK(same && hits > 300 && moved > 300);
    }
    // Every mutation drops the circles kept for the frame: the next question at the same frame sees it.
    {
        SpaceOccupancy o;
        const auto taken = [&o](ObjectId self) {
            bool hit = false;
            for (const SpaceOccupancy::Covered& c : o.covered_near(100, {}, 10.0f))
                hit = hit || (c.id != self && c.within({}, 10.0f));
            CHECK(hit == (o.query_point({}, 100.0f, 10.0f, kLayerFrigate, self, 100) != 0));
            return hit;
        };
        SpaceWaypoint here, away;
        away.pos = {900.0f, 0.0f};
        CHECK(!taken(999));
        o.add_static(-1, {}, 50.0f, kSpaceStatic);
        CHECK(taken(999) && taken(-2));
        CHECK(o.rekey_static(-1, -2) && !taken(-2) && taken(-1));
        CHECK(o.remove_static(-2) && !taken(999));
        o.set_track(5, kLayerFrigate, 50.0f, 0, {here});
        CHECK(taken(999));
        o.set_track_point(5, kLayerFrigate, 50.0f, 0, away);
        CHECK(!taken(999));
        o.set_track_point(5, kLayerFrigate, 50.0f, 0, here);
        CHECK(taken(999));
        o.clear_track(5);
        CHECK(!taken(999));
        o.add_static(-1, {}, 50.0f, kSpaceStatic);
        CHECK(taken(999));
        ByteWriter saved;
        SpaceOccupancy{}.write(saved);
        ByteReader load(saved.bytes());
        CHECK(o.read(load) && !taken(999));
    }
    // Non-finite query: the full scan (no cell lookup).
    const float inf = std::numeric_limits<float>::infinity();
    CHECK(ix.query_segment({-inf, 0.0f}, {0.0f, 0.0f}, 0.0f, 10.0f, 10.0f, kLayerFrigate, 999, true, 0) ==
          occ.query_segment({-inf, 0.0f}, {0.0f, 0.0f}, 0.0f, 10.0f, 10.0f, kLayerFrigate, 999, true, 0));
    // An empty occupancy indexes to nothing.
    SpaceOccupancy empty;
    empty.build_index();
    CHECK(empty.query_segment({0.0f, 0.0f}, {100.0f, 0.0f}, 0.0f, 10.0f, 50.0f, kLayerFrigate, 1, true, 0) == 0);

    // SpaceScratch::VisitTable: find after emplace, overwrite, growth past the sized capacity, clear forgets everything.
    SpaceScratch::VisitTable vt;
    CHECK(vt.find(5) == nullptr);
    bool ok = true;
    for (uint32_t round = 0; round < 300; ++round) {
        vt.clear(8);
        const uint64_t base = static_cast<uint64_t>(round) * 1000003ull;
        const uint32_t n = round % 7 == 0 ? 500u : 20u;  // some rounds grow the table
        for (uint32_t i = 0; i < n; ++i) vt.emplace(base + i * 977ull, {static_cast<float>(i), i % 2 == 0});
        vt.emplace(base, {-1.0f, true});  // overwrite
        for (uint32_t i = 0; i < n; ++i) {
            const SpaceScratch::Visit* v = vt.find(base + i * 977ull);
            ok = ok && v && v->g == (i == 0 ? -1.0f : static_cast<float>(i)) && v->closed == (i == 0 || i % 2 == 0);
        }
        ok = ok && vt.find(base + 1) == nullptr && vt.find(base + 977ull * n) == nullptr;
        if (round > 0) ok = ok && vt.find((static_cast<uint64_t>(round) - 1) * 1000003ull + 977ull) == nullptr;  // last round's
    }
    CHECK(ok);
}

static void build_space_scenario(MovementSystem& sys, uint32_t ships) {
    SpaceOccupancy& occ = sys.space();
    occ.set_box({-5000.0f, -5000.0f}, {5000.0f, 5000.0f});
    SimRng r(77);
    for (int i = 0; i < 12; ++i) {
        const V2 c{static_cast<float>(r.range_int(-2500, 2500)), static_cast<float>(r.range_int(-2500, 2500))};
        occ.add_static(-1 - i, c, static_cast<float>(r.range_int(100, 350)), kSpaceStatic | kSpaceAsteroid);
    }
    for (uint32_t i = 0; i < ships; ++i) {
        UnitDesc d;
        d.id = static_cast<ObjectId>(10 + i);
        d.pos = {-4200.0f + static_cast<float>(i % 4) * 300.0f, -4200.0f + static_cast<float>(i / 4) * 300.0f};
        d.max_speed = i % 3 == 0 ? 2.5f : 4.0f;
        d.turn_rate = i % 3 == 0 ? 0.5f : 1.5f;
        d.radius = i % 3 == 0 ? 120.0f : 50.0f;
        d.space_layer = i % 3 == 0 ? kLayerCapital : kLayerFrigate;
        d.type_name = i % 3 == 0 ? "Capital" : "Frigate";
        CHECK(sys.add_unit(d));
    }
}

static uint32_t run_space(MovementSystem& sys, uint32_t first, uint32_t max_frames, SimRng& rng, const ParallelFor& pf,
                          CrcLog* log = nullptr, CrcRegistry* reg = nullptr) {
    uint32_t f = first;
    for (; f < first + max_frames; ++f) {
        sys.tick(f, rng, pf);
        if (log && reg) log->records.push_back(reg->capture(f));
        bool any = false;
        for (ObjectId id : sys.unit_ids()) any = any || sys.view(id).has_goal;
        if (!any) break;
    }
    return f - first;
}

// #1242 (ObjectTrackingSystemClass 0x53a900 / 0x53acf0 -> 0x539470 [H]): in space a Use_Special_Submit_Rules object keeps
// no tracking record - parked, on its path or parked again - so the other units' planning does not see it; the same
// ship without the flag is seen. Its own move is unchanged. The same for a planned and a steered ship.
static void test_space_special_submit(bool steering) {
    for (const bool special : {false, true}) {
        MovementConfig cfg;
        cfg.mode = MoveMode::Space;
        cfg.space_steering = steering;
        MovementSystem sys(cfg);
        sys.space().set_box({-5000.0f, -5000.0f}, {5000.0f, 5000.0f});
        UnitDesc t;
        t.id = 1;
        t.pos = {0.0f, 0.0f};
        t.max_speed = 4.0f;
        t.turn_rate = 1.5f;
        t.radius = 50.0f;
        t.space_layer = kLayerFrigate;
        t.type_name = "Transport";
        t.special_submit = special;
        CHECK(sys.add_unit(t));
        UnitDesc o = t;
        o.id = 2;
        o.pos = {2000.0f, 0.0f};
        o.special_submit = false;
        o.type_name = "Frigate";
        CHECK(sys.add_unit(o));
        const auto seen = [&](V2 p, uint32_t frame) { return sys.space().query_point(p, static_cast<float>(frame), 10.0f, kLayerFrigate, 2, frame) != 0; };
        CHECK(seen({0.0f, 0.0f}, 0) == !special);  // parked at spawn (the stop submit)
        SimRng rng(3);
        MoveOrder m;
        m.units = {1};
        m.destination = {0.0f, 1500.0f};
        sys.move(m, rng, 0);
        uint32_t f = 0;
        bool on_path_seen = false;
        for (; f < 3000 && !sys.view(1).arrived; ++f) {
            sys.tick(f, rng, serial_for);
            if (f == 60) on_path_seen = seen(sys.view(1).pos, f + 1);
        }
        CHECK(sys.view(1).arrived && distance(sys.view(1).pos, V2{0.0f, 1500.0f}) < 1.0f);  // its own move as before
        CHECK(on_path_seen == !special);  // the path submit
        CHECK(seen(sys.view(1).pos, f + 1) == !special);  // parked again
        std::printf("%s space special submit %s: arrived at frame %u\n", steering ? "steered" : "planned", special ? "on" : "off", f);
    }
}

// #1653: a turn banks the model without changing the ship's level course.
static void test_space_bank() {
    const auto check_turn = [](bool steering, float sign, bool wide = false) {
        MovementConfig cfg;
        cfg.mode = MoveMode::Space;
        cfg.constants.space_speed_multiplier = 1.0f;  // TR
        cfg.space_steering = steering;
        MovementSystem sys(cfg);
        sys.space().set_box({-5000.0f, -5000.0f}, {5000.0f, 5000.0f});
        UnitDesc ship;
        ship.id = 1;
        ship.max_speed = 4.0f;
        ship.yaw_deg = steering ? sign * 179.99f : 0.0f;  // cross the yaw wrap in steering
        ship.turn_rate = 0.2f;
        ship.max_rate_of_roll = wide ? 200.0f : 0.2f;
        ship.bank_turn_angle = wide ? 200.0f : 20.0f;
        ship.radius = 20.0f;
        ship.space_layer = kLayerFrigate;
        CHECK(sys.add_unit(ship));
        SimRng rng(3);
        MoveOrder m;
        m.units = {1};
        m.destination = {0.0f, sign * (steering ? -1200.0f : 1200.0f)};
        sys.move(m, rng, 0);
        if (wide) {
            sys.tick(0, rng, serial_for);
            CHECK(sys.view(1).roll == -200.0f);
            sys.tick(1, rng, serial_for);
            CHECK(sys.view(1).roll == -40.0f);  // -200 wraps to +160 before the second step
            return;
        }
        for (uint32_t i = 0; i < 100; ++i) {
            sys.tick(i, rng, serial_for);
            const auto pose = sys.view(1);
            CHECK(pose.pitch == 0.0f && std::fabs(pose.roll) <= 20.0f);
        }
        // The timed planner can swing away first. Measure its executed turn.
        const float direction = steering ? sign : std::copysign(1.0f, sys.view(1).yaw);
        // At full turn rate the bank approaches 20 degrees by 1% per tick. The planner first gets up to speed.
        if (steering) CHECK(std::fabs(sys.view(1).roll + direction * 12.679f) < 0.02f);
        else CHECK(sys.view(1).roll * direction < -10.0f);
        ByteWriter save;
        sys.write(save);
        MovementSystem resumed(cfg);
        ByteReader reader(save.bytes());
        CHECK(resumed.read(reader) && reader.done());
        CHECK(resumed.view(1).roll == sys.view(1).roll);
        SimRng saved_rng = rng;
        for (uint32_t i = 100; i < 296; ++i) {
            sys.tick(i, rng, serial_for);
            resumed.tick(i, saved_rng, serial_for);
            CHECK(resumed.view(1).roll == sys.view(1).roll);
        }
        const float bank = resumed.view(1).roll;
        if (steering) CHECK(std::fabs(bank + sign * 19.338f) < 0.02f);
        resumed.stop(std::array<ObjectId, 1>{1});
        resumed.tick(296, saved_rng, serial_for);
        CHECK(std::fabs(resumed.view(1).roll - (bank - std::copysign(0.2f, bank))) < 0.0001f);
        for (uint32_t i = 297; i < 400; ++i) resumed.tick(i, saved_rng, serial_for);
        CHECK(resumed.view(1).roll == 0.0f);
    };
    for (bool steering : {true, false}) {
        check_turn(steering, 1.0f);
        check_turn(steering, -1.0f);
    }
    check_turn(true, 1.0f, true);
}

// #1612: the nearest legal velocity can be zero where two parked ships' avoidance
// circles meet. The route ahead is open to the right of the nearer frigate.
static void test_space_steering_corner() {
    MovementConfig cfg;
    cfg.mode = MoveMode::Space;
    cfg.space_steering = true;
    MovementSystem sys(cfg);
    sys.space().set_box({-5000.0f, -5000.0f}, {5000.0f, 5000.0f});
    auto add = [&](ObjectId id, V2 pos, float radius) {
        UnitDesc ship;
        ship.id = id;
        ship.pos = pos;
        ship.yaw_deg = -68.67f;
        ship.max_speed = 3.5f;
        ship.turn_rate = 0.45f;
        ship.radius = radius;
        ship.space_layer = kLayerFrigate;
        CHECK(sys.add_unit(ship));
    };
    add(1, {}, 309.48f);
    const V2 frigate{60.21f, 507.59f}, capital{-507.26f, 406.27f};
    add(2, frigate, 177.3f);
    add(3, capital, 309.48f);
    SimRng rng(3);
    MoveOrder move;
    move.units = {1};
    move.destination = {40.0f, 2000.0f};
    sys.move(move, rng, 0);
    float clearance = 1.0e9f;
    for (uint32_t frame = 0; frame < 1800 && !sys.view(1).arrived; ++frame) {
        sys.tick(frame, rng, serial_for);
        const V2 pos = sys.view(1).pos;
        clearance = std::min(clearance, length(pos - frigate) - (309.48f + 177.3f));
        clearance = std::min(clearance, length(pos - capital) - 2.0f * 309.48f);
    }
    CHECK(sys.view(1).arrived && length(sys.view(1).pos - move.destination) < 16.0f);
    CHECK(clearance >= 0.0f);
    CHECK(sys.view(2).pos == frigate && sys.view(3).pos == capital);
}

// #2185, #2217: moves of ships that turn from a standstill, recorded in retail (positions, headings and speeds per
// frame). A ship speeds up on its old heading, sweeps the turn at full speed, and brakes at its rate onto the goal.
static void test_space_retail_turn() {
    struct Pose {
        uint32_t frame;
        float x, y, yaw, speed;
    };
    struct Kind {
        float speed, turn_rate, accel, decel, radius;
        uint32_t layer;
    };
    const Kind nebulon{3.85f, 0.4f, 0.175f, 0.35f, 112.0f, kLayerCorvette};
    const Kind victory{3.5f, 0.375f, 0.175f, 0.35f, 230.0f, kLayerFrigate};
    const Kind mc80{2.8f, 0.2f, 0.15f, 0.3f, 312.0f, kLayerCapital};
    const auto fly = [](const Kind& kind, Pose from, V2 goal, std::initializer_list<V2> standing, std::initializer_list<Pose> recorded) {
        MovementConfig cfg;
        cfg.mode = MoveMode::Space;
        cfg.constants.space_speed_multiplier = 1.0f;  // as the recorded mod sets it
        MovementSystem sys(cfg);
        sys.space().set_box({-16000.0f, -16000.0f}, {16000.0f, 16000.0f});
        UnitDesc ship;
        ship.id = 1;
        ship.pos = {from.x, from.y};
        ship.yaw_deg = from.yaw;
        ship.max_speed = kind.speed;
        ship.turn_rate = kind.turn_rate;
        ship.accel = kind.accel;
        ship.decel = kind.decel;
        ship.radius = kind.radius;
        ship.space_layer = kind.layer;
        CHECK(sys.add_unit(ship));
        for (const V2& at : standing) {
            ++ship.id;
            ship.pos = at;
            CHECK(sys.add_unit(ship));
        }
        SimRng rng(3);
        MoveOrder m;
        m.units = {1};
        m.destination = goal;
        sys.move(m, rng, from.frame);
        uint32_t frame = from.frame;
        for (const Pose& want : recorded) {
            V2 before = sys.view(1).pos;
            for (; frame < want.frame; ++frame) {
                before = sys.view(1).pos;
                sys.tick(frame, rng, serial_for);
            }
            const UnitView v = sys.view(1);
            const float off = distance(v.pos, {want.x, want.y}), turn = std::fabs(wrap_deg(v.yaw - want.yaw));
            const float speed = distance(v.pos, before);
            const bool ok = off < 1.0f && turn < 0.1f && std::fabs(speed - want.speed) < (want.speed < 1.0f ? 0.2f : 0.02f);
            if (!ok)
                std::printf("retail turn, frame %u: %.1f units and %.2f degrees off, speed %.3f for %.3f\n", want.frame,
                            static_cast<double>(off), static_cast<double>(turn), static_cast<double>(speed),
                            static_cast<double>(want.speed));
            CHECK(ok);
        }
    };
    fly(nebulon, {4102, -1271.93f, 2317.14f, 293.01f, 0.0f}, {-2426.58f, 632.86f}, {},
        {{4103, -1271.89f, 2317.06f, 293.01f, 0.088f},
         {4122, -1258.24f, 2284.93f, 293.01f, 3.413f},
         {4142, -1232.35f, 2212.84f, 285.81f, 3.85f},
         {4202, -1217.10f, 1984.04f, 261.81f, 3.85f},
         {4242, -1259.90f, 1836.62f, 245.80f, 3.85f},
         {4282, -1341.67f, 1706.72f, 229.81f, 3.85f},
         {4482, -1888.09f, 1164.29f, 224.62f, 3.85f},
         {4642, -2326.53f, 731.60f, 224.62f, 3.85f},
         {4684, -2426.58f, 632.86f, 224.62f, 0.338f}});
    fly(nebulon, {7478, -4896.54f, -1841.94f, 225.06f, 0.0f}, {-2414.12f, 300.08f}, {},
        {{7497, -4918.85f, -1864.29f, 225.06f, 3.237f},
         {7577, -5070.87f, -2126.72f, 255.86f, 3.85f},
         {7677, -5032.37f, -2501.98f, 295.85f, 3.85f},
         {7777, -4761.67f, -2764.69f, 335.86f, 3.85f},
         {7877, -4385.43f, -2791.95f, 15.86f, 3.85f},
         {7977, -4079.70f, -2570.98f, 55.85f, 3.85f},
         {8077, -3885.47f, -2238.60f, 59.90f, 3.85f},
         {8477, -3113.25f, -906.21f, 59.90f, 3.85f},
         {8847, -2414.12f, 300.08f, 59.90f, 0.0f}});
    // past ships that stand still: beside the first one, then around all three
    const V2 a{-807.95f, 2423.15f}, b{-952.12f, 3113.83f}, c{-1114.94f, 3146.71f};
    fly(nebulon, {4056, -1271.92f, 2317.14f, 293.01f, 0.0f}, {437.82f, 8332.60f}, {a},
        {{4076, -1258.24f, 2284.93f, 293.01f, 3.413f},
         {4256, -707.28f, 1943.77f, 4.20f, 3.85f},
         {4436, -212.21f, 2362.31f, 76.21f, 3.85f},
         {4496, -182.57f, 2591.23f, 83.83f, 3.85f},
         {5276, 140.05f, 5576.85f, 83.83f, 3.85f},
         {6002, 437.82f, 8332.60f, 83.85f, 0.145f}});
    fly(nebulon, {1376, -1271.92f, 2317.14f, 293.01f, 0.0f}, {57.76f, 2099.10f}, {a, b, c},
        {{1396, -1258.24f, 2284.93f, 293.01f, 3.413f},
         {1576, -707.28f, 1943.77f, 4.20f, 3.85f},
         {1756, -28.22f, 2081.08f, 11.84f, 3.85f},
         {1785, 57.76f, 2099.10f, 11.81f, 0.103f}});
    fly(nebulon, {2628, 57.76f, 2099.10f, 11.81f, 0.0f}, {-2652.46f, 2176.76f}, {a, b, c},
        {{2648, 92.02f, 2106.26f, 11.81f, 3.412f},
         {2828, 533.69f, 2580.47f, 83.00f, 3.85f},
         {3008, 219.28f, 3147.40f, 155.01f, 3.85f},
         {3128, -229.29f, 3155.23f, 201.99f, 3.85f},
         {3548, -1728.67f, 2549.79f, 201.99f, 3.85f},
         {3813, -2652.46f, 2176.76f, 201.96f, 0.087f}});
    fly(victory, {16833, 208.21f, 2738.44f, 293.01f, 0.0f}, {77.05f, 5133.84f}, {},
        {{16834, 208.24f, 2738.36f, 293.01f, 0.087f},
         {16850, 218.09f, 2715.17f, 293.01f, 2.888f},
         {16930, 384.03f, 2494.53f, 321.88f, 3.5f},
         {17030, 708.37f, 2380.55f, 359.39f, 3.5f},
         {17230, 1229.11f, 2771.35f, 74.39f, 3.5f},
         {17600, 750.28f, 3939.87f, 119.42f, 3.5f},
         {17997, 77.05f, 5133.85f, 119.43f, 0.206f}});
    fly(mc80, {2152, -333.99f, 1662.14f, 293.01f, 0.0f}, {10000.14f, -1611.46f}, {},
        {{2153, -333.96f, 1662.07f, 293.01f, 0.075f},
         {2162, -331.06f, 1655.24f, 293.01f, 1.425f},
         {2232, -240.29f, 1488.38f, 305.27f, 2.8f},
         {2332, -42.35f, 1292.36f, 325.29f, 2.8f},
         {2472, 318.37f, 1145.02f, 344.11f, 2.8f},
         {5472, 8397.31f, -1155.12f, 344.11f, 2.8f},
         {6072, 10000.14f, -1611.46f, 344.13f, 0.241f}});
}

// #2217, 0x5cfba0: a ship goes around a field between it and its goal, but leaves one it is in, enters one it is sent into,
// and flies through asteroids that do not hurt it. Nothing leads through a solid obstacle.
static void test_space_fields() {
    for (const bool steering : {false, true}) {
        const auto deepest = [steering](V2 start, V2 goal, uint32_t bits, bool hurt) {
            MovementConfig cfg;
            cfg.mode = MoveMode::Space;
            cfg.space_steering = steering;
            MovementSystem sys(cfg);
            sys.space().set_box({-8000.0f, -8000.0f}, {8000.0f, 8000.0f});
            sys.space().add_static(-1, {}, 700.0f, bits);
            alamo::test::fake_world(sys).asteroid_damage_fn = [hurt](int32_t) { return hurt; };
            UnitDesc ship;
            ship.id = 1;
            ship.pos = start;
            ship.max_speed = 4.0f;
            ship.turn_rate = 0.5f;
            ship.accel = ship.decel = 0.2f;
            ship.radius = 100.0f;
            ship.space_layer = kLayerFrigate;
            CHECK(sys.add_unit(ship));
            SimRng rng(3);
            MoveOrder move;
            move.units = {1};
            move.destination = goal;
            sys.move(move, rng, 0);
            CHECK(sys.view(1).goal == goal || bits == kSpaceStatic);
            float nearest = length(start);
            for (uint32_t f = 0; f < 4000 && sys.view(1).has_goal; ++f) {
                sys.tick(f, rng, serial_for);
                nearest = std::min(nearest, length(sys.view(1).pos));
            }
            CHECK(sys.stats().space_fallbacks == 0 && sys.view(1).arrived);
            return nearest;
        };
        const V2 west{-3000.0f, 0.0f}, east{3000.0f, 0.0f}, inside{100.0f, 0.0f};
        for (const uint32_t field : {kSpaceAsteroid, kSpaceIonStorm, kSpaceNebula}) {
            CHECK(deepest(west, east, field, true) > 790.0f);
            CHECK(deepest(inside, east, field, true) <= 100.0f);
            CHECK(deepest(west, inside, field, true) < 101.0f);
        }
        CHECK(deepest(west, east, kSpaceAsteroid, false) < 5.0f);
        CHECK(deepest(west, east, kSpaceNebula, false) > 790.0f);
        CHECK(deepest(west, inside, kSpaceStatic, true) > 790.0f);
    }
}

// #2217, 0x5d2a60 / 0x5d4730: a group keeps its arrangement, and its ships start two frames apart, the foremost first.
static void test_space_group_placement() {
    MovementConfig cfg;
    cfg.mode = MoveMode::Space;
    MovementSystem sys(cfg);
    sys.space().set_box({-20000.0f, -20000.0f}, {20000.0f, 20000.0f});
    MoveOrder move;
    for (int32_t i = 0; i < 9; ++i) {
        UnitDesc ship;
        ship.id = 1 + i;
        ship.pos = {static_cast<float>(i % 3) * 700.0f, static_cast<float>(i / 3) * 700.0f};
        ship.max_speed = 4.0f;
        ship.turn_rate = 0.5f;
        ship.radius = 150.0f;
        ship.space_layer = kLayerFrigate;
        CHECK(sys.add_unit(ship));
        move.units.push_back(ship.id);
    }
    move.destination = {9000.0f, 700.0f};
    SimRng rng(3);
    sys.move(move, rng, 0);
    const V2 centre{700.0f, 700.0f};
    for (ObjectId a : move.units) {
        const UnitView u = sys.view(a);
        if (a != 5) {  // the middle ship leads: the others stay on their own side of the goal
            const V2 side = u.pos - centre, slot = u.goal - move.destination;
            CHECK(dot(side, slot) > 0.999f * length(side) * length(slot));
        }
        for (ObjectId b : move.units) CHECK(a == b || distance(u.goal, sys.view(b).goal) > 300.0f);
    }
    std::vector<uint32_t> started(10, 0);
    for (uint32_t f = 0; f < 60; ++f) {
        sys.tick(f, rng, serial_for);
        for (ObjectId a : move.units)
            if (started[static_cast<size_t>(a)] == 0 && sys.view(a).speed > 0.0f) started[static_cast<size_t>(a)] = f + 1;
    }
    for (ObjectId front : {3, 6, 9})
        for (ObjectId back : {1, 4, 7}) CHECK(started[static_cast<size_t>(front)] != 0 && started[static_cast<size_t>(front)] < started[static_cast<size_t>(back)]);
}

// #2217, 0x5d4730 / 0x5d05c0: two moves of six frigates and two star destroyers, recorded in retail. The ships keep their
// arrangement and arrive together, each at its own speed. The trace does not hold the ordered point; the two below fit all
// eight speeds of a move. #2620, 0x417520: five ships find their place taken when they plan their path, by a ship of the
// group that planned before them, and end on a ring around it.
static void test_space_group_retail() {
    struct Ship {
        V2 pos;
        float z, yaw, speed;
        V2 stop;
    };
    const auto fly = [](V2 goal, const std::vector<Ship>& recorded) {
        MovementConfig cfg;
        cfg.mode = MoveMode::Space;
        cfg.constants.space_speed_multiplier = 1.0f;  // as the recorded mod sets it
        MovementSystem sys(cfg);
        sys.space().set_box({-16000.0f, -16000.0f}, {16000.0f, 16000.0f});
        MoveOrder move;
        for (const Ship& s : recorded) {
            const bool destroyer = move.units.size() >= 6;
            UnitDesc ship;
            ship.id = 1 + static_cast<ObjectId>(move.units.size());
            ship.pos = s.pos;
            ship.z = s.z;
            ship.yaw_deg = s.yaw;
            ship.max_speed = destroyer ? 3.5f : 3.85f;
            ship.turn_rate = destroyer ? 0.375f : 0.4f;
            ship.accel = 0.175f;
            ship.decel = 0.35f;
            ship.radius = destroyer ? 229.9f : 79.7f;  // Nebulon-B with the engine at HP_E_BONE (#2628)
            ship.type_hx = ship.type_hy = 0.45f;
            ship.space_layer = destroyer ? kLayerFrigate : kLayerCorvette;
            CHECK(sys.add_unit(ship));
            move.units.push_back(ship.id);
        }
        move.destination = goal;
        SimRng rng(3);
        sys.move(move, rng, 0);
        std::vector<float> fastest(recorded.size(), 0.0f);
        for (uint32_t f = 0; f < 1600; ++f) {
            sys.tick(f, rng, serial_for);
            for (size_t i = 0; i < recorded.size(); ++i) fastest[i] = std::max(fastest[i], sys.view(move.units[i]).speed);
        }
        for (size_t i = 0; i < recorded.size(); ++i) {
            CHECK(std::fabs(fastest[i] - recorded[i].speed) < 0.002f);
            const UnitView u = sys.view(move.units[i]);
            CHECK(u.arrived && u.goal == u.pos);
            CHECK(distance(u.pos, recorded[i].stop) < 1.5f);
        }
    };
    fly({-180.2f, 9294.0f}, {{{-326.98f, 5113.49f}, -520.0f, 246.62f, 3.8500f, {-197.79f, 9184.62f}},
                             {{-72.44f, 5171.55f}, -580.0f, 246.11f, 3.7958f, {265.22f, 9233.28f}},
                             {{-112.49f, 5064.30f}, -460.0f, 179.57f, 3.6204f, {24.19f, 9150.99f}},
                             {{-518.22f, 5375.19f}, -460.0f, 175.86f, 3.4003f, {-642.12f, 9677.83f}},
                             {{-416.42f, 5300.64f}, -580.0f, 94.53f, 3.1552f, {-437.24f, 9532.42f}},
                             {{-429.90f, 5201.50f}, -400.0f, 105.38f, 3.2559f, {-312.56f, 9249.75f}},
                             {{77.05f, 5133.84f}, -320.0f, 119.43f, 3.3261f, {12.29f, 9272.53f}},
                             {{-268.51f, 5268.64f}, -440.0f, 109.78f, 3.2080f, {-281.10f, 9333.49f}}});
    fly({3827.3f, 9294.9f}, {{{-197.79f, 9184.62f}, -520.0f, 72.45f, 3.3835f, {3728.50f, 9042.33f}},
                             {{265.22f, 9233.28f}, -580.0f, 69.75f, 3.0293f, {4316.49f, 9187.88f}},
                             {{24.19f, 9150.99f}, -460.0f, 78.91f, 3.2310f, {4064.71f, 9110.15f}},
                             {{-642.12f, 9677.83f}, -460.0f, 84.57f, 3.7976f, {3515.36f, 9543.75f}},
                             {{-437.24f, 9532.42f}, -580.0f, 90.24f, 3.6593f, {3715.39f, 9393.32f}},
                             {{-312.56f, 9249.75f}, -400.0f, 87.91f, 3.5205f, {3488.80f, 8953.81f}},
                             {{12.29f, 9272.53f}, -320.0f, 89.76f, 3.2640f, {3933.46f, 9272.25f}},
                             {{-281.10f, 9333.49f}, -440.0f, 89.61f, 3.5000f, {3578.09f, 9010.20f}}});
}

// #2620: the places of two orders are taken before their ships plan, both on the same tick. Each ship steps towards the other,
// so the second one has to look again. They still move on their own orders: `order_goal` is the place asked for.
static void test_space_places_same_tick() {
    MovementConfig cfg;
    cfg.mode = MoveMode::Space;
    MovementSystem sys(cfg);
    sys.space().set_box({-9000.0f, -9000.0f}, {9000.0f, 9000.0f});
    SimRng rng(3);
    const V2 from[] = {{-800.0f, 3000.0f}, {800.0f, -3000.0f}}, asked[] = {{0.0f, 0.0f}, {0.0f, 195.0f}};
    for (const ObjectId id : {1, 2}) {
        UnitDesc d;
        d.id = id;
        d.pos = from[id - 1];
        d.max_speed = 4.0f;
        d.turn_rate = 1.5f;
        d.radius = 100.0f;
        d.type_hx = d.type_hy = 10.0f;
        d.space_layer = kLayerFrigate;
        CHECK(sys.add_unit(d));
        MoveOrder o;
        o.units = {id};
        o.destination = asked[id - 1];
        o.flags = kMoveFlagSkipValidation;  // the order itself does not look for a free place
        sys.move(o, rng, 0);
        CHECK(sys.view(id).goal == asked[id - 1]);
    }
    sys.space().add_static(-1, {0.0f, -170.0f}, 60.0f, kSpaceStatic);
    sys.space().add_static(-2, {0.0f, 365.0f}, 60.0f, kSpaceStatic);
    for (uint32_t f = 0; f < 1600; ++f) sys.tick(f, rng, serial_for);
    for (const ObjectId id : {1, 2}) {
        const UnitView u = sys.view(id);
        CHECK(u.arrived && u.pos == u.goal && !(u.goal == asked[id - 1]) && u.order_goal == asked[id - 1]);
    }
    CHECK(distance(sys.view(1).goal, sys.view(2).goal) > 120.0f);  // the radius x OccupationRadiusCoefficientSpace
}

// #2217, 0x371be0: four frigates of two orders, recorded in retail, with the ships' real sizes. Two cross the way of the
// other two. The path search takes a ship at its hard extents (0.45 units here), not at its soft radius, so none goes
// around another: the closest two pass 57 units apart, 97 less than their radii.
static void test_space_retail_crossing() {
    struct Pose {
        uint32_t frame;
        float x, y, yaw, speed;
    };
    struct Ship {
        V2 pos;
        float z, yaw;
        std::vector<Pose> recorded;  // the first frame it moves, on its way, where the first two pass, at its end
    };
    // the first two are ordered at frame 10632, the other two at 10658
    const std::vector<Ship> ships{
        {{-1507.1646f, 6001.0664f}, -460.0f, 43.9705f,
         {{10633, -1507.10f, 6001.13f, 43.97f, 0.087f}, {10720, -1274.61f, 6147.70f, 16.95f, 3.574f},
          {10840, -847.91f, 6168.19f, 359.64f, 3.574f}, {11062, -54.44f, 6163.24f, 359.64f, 3.574f},
          {11200, 438.79f, 6160.16f, 359.64f, 3.574f}, {11453, 1322.29f, 6154.64f, 359.81f, 0.097f}}},
        {{-1714.3721f, 6159.8721f}, -460.0f, 47.4960f,
         {{10635, -1714.31f, 6159.94f, 47.49f, 0.088f}, {10720, -1484.85f, 6330.18f, 21.90f, 3.850f},
          {10840, -1028.01f, 6364.18f, 358.64f, 3.850f}, {11062, -173.55f, 6343.95f, 358.64f, 3.850f},
          {11200, 357.60f, 6331.38f, 358.64f, 3.850f}, {11403, 1115.09f, 6313.44f, 358.55f, 0.100f}}},
        {{-326.9085f, 4576.1709f}, -520.0f, 93.6178f,
         {{10661, -326.91f, 4576.26f, 93.62f, 0.087f}, {10720, -332.12f, 4764.70f, 90.72f, 3.850f},
          {10840, -337.93f, 5226.67f, 90.72f, 3.850f}, {11062, -348.68f, 6081.30f, 90.72f, 3.849f},
          {11200, -355.36f, 6612.56f, 90.72f, 3.850f}, {11457, -367.52f, 7580.01f, 90.72f, 0.267f}}},
        {{-72.4212f, 4634.3179f}, -580.0f, 97.7364f,
         {{10659, -72.43f, 4634.40f, 97.74f, 0.088f}, {10720, -83.76f, 4827.82f, 90.60f, 3.794f},
          {10840, -88.50f, 5283.08f, 90.60f, 3.794f}, {11062, -97.27f, 6125.31f, 90.60f, 3.794f},
          {11200, -102.72f, 6648.86f, 90.60f, 3.794f}, {11467, -113.02f, 7638.04f, 90.59f, 0.049f}}}};
    const auto fly = [&](const ParallelFor& pf) {
        MovementConfig cfg;
        cfg.mode = MoveMode::Space;
        cfg.constants.space_speed_multiplier = 1.0f;  // as the recorded mod sets it
        MovementSystem sys(cfg);
        sys.space().set_box({-16000.0f, -16000.0f}, {16000.0f, 16000.0f});
        for (const Ship& s : ships) {
            UnitDesc d;
            d.id = 1 + static_cast<ObjectId>(&s - ships.data());
            d.pos = s.pos;
            d.z = s.z;
            d.yaw_deg = s.yaw;
            d.max_speed = 3.85f;
            d.turn_rate = 0.4f;
            d.accel = 0.175f;
            d.decel = 0.35f;
            d.radius = 77.3f;
            d.type_hx = d.type_hy = 0.45f;
            d.space_layer = kLayerCorvette;
            CHECK(sys.add_unit(d));
        }
        SimRng rng(3);
        StateHasher states;
        float closest = 1e9f;
        uint32_t closest_at = 0;
        std::vector<uint32_t> started(ships.size(), 0);
        for (uint32_t frame = 10632; frame < 11470; ++frame) {
            for (const auto& [at, first, goal] : {std::tuple{10632u, 1, V2{1234.14f, 6222.20f}}, {10658u, 3, V2{-259.25f, 7604.69f}}}) {
                if (at != frame) continue;
                MoveOrder m;
                m.units = {first, first + 1};
                m.destination = goal;
                sys.move(m, rng, frame);
            }
            std::vector<V2> before;
            for (size_t i = 0; i < ships.size(); ++i) before.push_back(sys.view(static_cast<ObjectId>(i + 1)).pos);
            sys.tick(frame, rng, pf);
            sys.hash_units(states);
            for (size_t i = 0; i < ships.size(); ++i) {
                const UnitView v = sys.view(static_cast<ObjectId>(i + 1));
                const float speed = distance(v.pos, before[i]);
                if (started[i] == 0 && speed > 0.0f) started[i] = frame + 1;
                for (size_t j = 0; j < i; ++j) {
                    const float d = distance(v.pos, sys.view(static_cast<ObjectId>(j + 1)).pos);
                    if (d < closest) closest_at = frame + 1;
                    closest = std::min(closest, d);
                }
                for (const Pose& want : ships[i].recorded)
                    if (want.frame == frame + 1)
                        CHECK(distance(v.pos, {want.x, want.y}) < 0.2f && std::fabs(wrap_deg(v.yaw - want.yaw)) < 0.25f &&
                              std::fabs(speed - want.speed) < (want.speed < 1.0f ? 0.2f : 0.02f));
            }
        }
        for (size_t i = 0; i < ships.size(); ++i) CHECK(started[i] == ships[i].recorded.front().frame);
        CHECK(std::fabs(closest - 57.21f) < 0.2f && closest_at == 11062);
        return states.digest();
    };
    const uint64_t alone = fly(serial_for);
    for (unsigned workers : {1u, 4u, 7u}) CHECK(fly(make_thread_pf(workers)) == alone);
}

// #2667: the two hard extents cross at right angles, so their combined reach is 110 on every bearing.
// At these speeds the closest pass is after 40 million frames, beyond the first repeating float slice.
static void test_space_slow_hulls() {
    const SpaceHull hull{100.0f, 10.0f};
    const float end = 80000000.0f;
    SpaceOccupancy parked, moving;
    parked.set_track_point(1, kLayerFrigate, hull, 0, {{}, 90.0f});
    moving.set_track(1, kLayerFrigate, hull, 0, {{{0.0f, -40.0f}, 90.0f, 1e-6f, 0.0f}, {{0.0f, 40.0f}, 90.0f, 1e-6f, end}});
    for (SpaceOccupancy* occ : {&parked, &moving}) {
        const auto pass = [&](float y) {
            return occ->query_tracks_only({-400.0f, y}, {400.0f, y}, 0.0f, end, hull, kLayerFrigate, 9, 0);
        };
        for (int indexed = 0; indexed < 2; ++indexed) {
            if (indexed) occ->build_index();
            CHECK(pass(111.0f) == 0);
            CHECK(pass(109.0f) == (occ == &parked ? kSpaceStatic : kSpaceMoving));
        }
    }
    // With both long axes across the way the reach only grows to 200 in the middle of the pass.
    CHECK(parked.query_tracks_only({-400.0f, 199.0f}, {400.0f, 199.0f}, 0.0f, end, {10.0f, 100.0f},
                                 kLayerFrigate, 9, 0) == kSpaceStatic);
}

// #2217, 0x6b24f0: the reach of a hull that is not round depends on the bearing. This one takes 10 units ahead and 100 to
// the side; a circle of 10 meets it.
static void test_space_hull_bearing() {
    const SpaceHull hull{10.0f, 100.0f};
    CHECK(hull.reach({1.0f, 0.0f}, {-3.0f, 0.0f}) == 10.0f && hull.reach({1.0f, 0.0f}, {0.0f, 2.0f}) == 100.0f);
    CHECK(std::fabs(hull.reach({2.0f, 0.0f}, {1.0f, 1.0f}) - 55.0f) < 1e-3f);  // half way between the two at 45 degrees
    CHECK(hull.reach({}, {1.0f, 0.0f}) == 100.0f && hull.reach({1.0f, 0.0f}, {}) == 100.0f);
    SpaceOccupancy parked, flying, fixed;
    parked.set_track_point(1, kLayerFrigate, hull, 0, {{0.0f, 0.0f}, 90.0f});  // looks along +y
    flying.set_track(1, kLayerFrigate, hull, 0, {{{0.0f, -9000.0f}, 90.0f, 1.0f, 0.0f}, {{0.0f, 9000.0f}, 90.0f, 1.0f, 18000.0f}});
    fixed.add_static(-1, {0.0f, 0.0f}, 10.0f, kSpaceStatic);
    for (int indexed = 0; indexed < 2; ++indexed) {
        for (SpaceOccupancy* occ : {&parked, &flying, &fixed})
            if (indexed) occ->build_index();
        const auto at = [&](const SpaceOccupancy& occ, V2 p, float t) { return occ.query_point(p, t, 10.0f, kLayerFrigate, 9, 0) != 0; };
        CHECK(!at(parked, {0.0f, 21.0f}, 0.0f) && at(parked, {0.0f, 19.0f}, 0.0f));
        CHECK(!at(parked, {111.0f, 0.0f}, 0.0f) && at(parked, {109.0f, 0.0f}, 0.0f));
        CHECK(!at(parked, {47.0f, 47.0f}, 0.0f) && at(parked, {45.0f, 45.0f}, 0.0f));  // 65 at 45 degrees
        CHECK(!at(flying, {0.0f, -8979.0f}, 0.0f) && at(flying, {109.0f, -9000.0f}, 0.0f));
        // Seen from a point beside its long leg the ship comes from ahead and leaves astern. It is tested in slices of 90
        // frames (0x5d7c00), so it is as wide as it is when it passes.
        const auto beside = [&](float x) {
            return flying.query_segment({x, 0.0f}, {x, 0.0f}, 0.0f, 18000.0f, 10.0f, kLayerFrigate, 9, true, 0) != 0;
        };
        CHECK(beside(80.0f) && !beside(111.0f));
        // The hull that asks lies along its own way, or as it looks when it stands. A static entry is tested once for the
        // whole way, however long.
        const auto past = [&](float half, V2 facing) {
            return fixed.query_segment({90.0f, -half}, {90.0f, half}, 0.0f, 10.0f, hull, kLayerFrigate, 9, true, 0, facing) != 0;
        };
        CHECK(past(10.0f, {}) && !past(5000.0f, {}));
        CHECK(past(0.0f, {0.0f, 1.0f}) && !past(0.0f, {1.0f, 0.0f}));
        const auto stands = [&](V2 facing) {  // 100 ahead of the parked ship
            return parked.query_segment({0.0f, 100.0f}, {0.0f, 100.0f}, 0.0f, 0.0f, hull, kLayerFrigate, 9, true, 0, facing) != 0;
        };
        CHECK(stands({1.0f, 0.0f}) && !stands({0.0f, 1.0f}));
    }
    // A short test looks to where the track is at the two ends of the slice (0x6b24f0), far ahead and far astern here, and not
    // to where it passes.
    SpaceOccupancy passing;
    passing.set_track(1, kLayerFrigate, hull, 0, {{{-180.0f, 0.0f}, 0.0f, 4.0f, 0.0f}, {{180.0f, 0.0f}, 0.0f, 4.0f, 90.0f}});
    const auto meets = [&](V2 p, float from) {
        return passing.query_segment(p, p, from, from + 1.0f, 10.0f, kLayerFrigate, 9, true, 0) != 0;
    };
    CHECK(meets({0.0f, 20.0f}, 45.0f) && !meets({0.0f, 80.0f}, 45.0f));
    CHECK(meets({-170.0f, 30.0f}, 9.0f) && meets({170.0f, 30.0f}, 80.0f));
    // The ground it covers from now on, for a ship that looks for a place, is seen the same way.
    for (const float y : {20.0f, 30.0f, 50.0f, 80.0f}) {
        bool covered = false;
        for (const SpaceOccupancy::Covered& c : passing.covered_near(45, {0.0f, y}, 10.0f)) covered |= c.within({0.0f, y}, 10.0f);
        CHECK(covered == (passing.query_segment({0.0f, y}, {0.0f, y}, 45.0f, 1e6f, 10.0f, kLayerFrigate, 9, true, 45) != 0));
    }
    // A unit's type extents: x ahead, y to the side.
    MovementConfig cfg;
    cfg.mode = MoveMode::Space;
    MovementSystem sys(cfg);
    UnitDesc d;
    d.id = 1;
    d.radius = 50.0f;
    d.turn_rate = 0.5f;
    d.type_hx = hull.ahead;
    d.type_hy = hull.side;
    d.space_layer = kLayerFrigate;
    CHECK(sys.add_unit(d));
    SimRng none(1);
    sys.tick(0, none, serial_for);
    const auto near_unit = [&](V2 p) { return sys.space().query_point(p, 1.0f, 10.0f, kLayerFrigate, 9, 1) != 0; };
    CHECK(near_unit({19.0f, 0.0f}) && !near_unit({21.0f, 0.0f}) && near_unit({0.0f, 109.0f}) && !near_unit({0.0f, 111.0f}));
    // Once it turns in place it lies as it will after the turn.
    CHECK(sys.turn_in_place(1, 90.0f, 1));
    CHECK(near_unit({0.0f, 19.0f}) && !near_unit({0.0f, 21.0f}) && near_unit({109.0f, 0.0f}));
    // A long test leaves out the slices in which the two are too far apart. That changes no answer: it finds what one test
    // for each slice finds. The hull is a little smaller or larger there, for the rounding.
    SimRng rng(2217);
    const auto f = [&](float lo, float hi) { return rng.range_float(lo, hi); };
    int hits = 0;
    for (int round = 0; round < 4000; ++round) {
        const SpaceHull own{f(5.0f, 200.0f), f(5.0f, 200.0f)}, other{f(5.0f, 200.0f), f(5.0f, 200.0f)};
        const float t0 = f(0.0f, 500.0f), t1 = t0 + f(1.0f, 1500.0f);
        const V2 a{f(-600.0f, 600.0f), f(-600.0f, 600.0f)}, b{f(-600.0f, 600.0f), f(-600.0f, 600.0f)};
        SpaceOccupancy occ;
        occ.set_track(1, kLayerFrigate, other, 0, {{{f(-600.0f, 600.0f), f(-600.0f, 600.0f)}, 0.0f, 1.0f, 0.0f},
                                                   {{f(-600.0f, 600.0f), f(-600.0f, 600.0f)}, 0.0f, 1.0f, 2100.0f}});
        const bool whole = occ.query_tracks_only(a, b, t0, t1, own, kLayerFrigate, 9, 0) != 0;
        bool less = false, more = false;
        for (float from = t0; from < t1;) {
            const float to = std::min(t1, (std::floor(from / 90.0f) + 1.0f) * 90.0f);
            const auto at = [&](float u) { return a + (b - a) * ((u - t0) / (t1 - t0)); };
            const auto part = [&](float by) {
                return occ.query_tracks_only(at(from), at(to), from, to, {own.ahead + by, own.side + by}, kLayerFrigate, 9, 0) != 0;
            };
            less |= part(-0.5f);
            more |= part(0.5f);
            from = to;
        }
        CHECK((whole || !less) && (more || !whole));
        hits += whole;
    }
    CHECK(hits > 1000 && hits < 3000);  // both answers are common
}

// #2217: ships that meet on their way go around each other. Every ship arrives, no two hulls of one layer ever touch, and
// no ship swings from side to side.
static void test_space_ships_meet() {
    struct Ship {
        V2 from, to;
        float yaw;
    };
    std::vector<Ship> crossing, closing;
    for (int i = 0; i < 4; ++i) {
        const float lane = -1500.0f + static_cast<float>(i) * 1000.0f;
        crossing.push_back({{-5000.0f, lane}, {5000.0f, lane}, 0.0f});
        crossing.push_back({{lane, -5000.0f}, {lane, 5000.0f}, 90.0f});
    }
    for (int i = 0; i < 8; ++i) {  // to one side of a ship at the centre, each past its neighbour's way
        const float at = 115.0f + 20.0f * static_cast<float>(i);
        closing.push_back({dir_from_deg(at) * 6000.0f, dir_from_deg(at + (i % 2 ? 35.0f : -35.0f)) * 2200.0f, 50.0f * static_cast<float>(i)});
    }
    for (const std::vector<Ship>& ships : {crossing, closing}) {
        MovementConfig cfg;
        cfg.mode = MoveMode::Space;
        MovementSystem sys(cfg);
        sys.space().set_box({-16000.0f, -16000.0f}, {16000.0f, 16000.0f});
        SimRng rng(3);
        std::vector<ObjectId> ids;
        for (const Ship& ship : ships) {
            UnitDesc d;
            d.id = static_cast<ObjectId>(ids.size() + 1);
            d.pos = ship.from;
            d.yaw_deg = ship.yaw;
            d.max_speed = 3.2f;
            d.turn_rate = 0.35f;
            d.accel = 0.1f;
            d.decel = 0.2f;
            d.radius = 330.0f;
            d.space_layer = kLayerFrigate;
            CHECK(sys.add_unit(d));
            ids.push_back(d.id);
            MoveOrder o;
            o.units = {d.id};
            o.destination = ship.to;
            sys.move(o, rng, 0);
        }
        std::vector<float> yaw, side(ids.size(), 0.0f);
        for (const Ship& ship : ships) yaw.push_back(ship.yaw);
        size_t arrived = 0, reversals = 0;
        float gap = 1e9f;
        for (uint32_t f = 0; f < 6000 && arrived < ids.size(); ++f) {
            sys.tick(f, rng, serial_for);
            arrived = 0;
            for (size_t i = 0; i < ids.size(); ++i) {
                const UnitView u = sys.view(ids[i]);
                arrived += u.arrived;
                for (size_t j = 0; j < i; ++j) gap = std::min(gap, distance(u.pos, sys.view(ids[j]).pos) - 660.0f);
                const float turn = wrap_deg(u.yaw - yaw[i]);
                yaw[i] = u.yaw;
                if (std::fabs(turn) < 0.02f) continue;
                reversals += turn * side[i] < 0.0f;
                side[i] = turn;
            }
        }
        std::printf("space ships meet: %zu/%zu arrived, closest hulls %.0f, %zu turn reversals\n", arrived, ids.size(), gap, reversals);
        CHECK(arrived == ids.size() && gap > -1.0f && reversals <= 3 * ids.size());
    }
}

static uint64_t state_hash(const MovementSystem& m) {
    StateHasher h;
    m.hash_units(h);
    return h.digest();
}

// #2217: steering takes over while many ships are on the field, and hands them back. No ship jumps, turns faster than it can
// or loses its order at either change. A battle save made on either side of a change goes on exactly as the battle it was made
// in, also across the next change, and loads under settings that steer from another number on.
static void test_space_steering_ships() {
    const auto config = [](uint32_t from) {
        MovementConfig cfg;
        cfg.mode = MoveMode::Space;
        cfg.space_steering = true;
        cfg.space_steering_ships = from;
        cfg.constants.space_speed_multiplier = 1.0f;
        return cfg;
    };
    const auto run = [](MovementSystem& sys, SimRng& rng, uint32_t from, uint32_t to) {
        for (uint32_t f = from; f < to; ++f) {
            std::vector<UnitView> before;
            for (ObjectId id : sys.unit_ids()) before.push_back(sys.view(id));
            sys.tick(f, rng, serial_for);
            for (size_t i = 0; i < before.size(); ++i) {
                const UnitView u = sys.view(sys.unit_ids()[i]);
                CHECK(distance(u.pos, before[i].pos) < 4.1f && std::fabs(wrap_deg(u.yaw - before[i].yaw)) < 0.6f);
            }
        }
    };
    const auto ship = [](ObjectId id, V2 pos) {
        UnitDesc d;
        d.id = id;
        d.pos = pos;
        d.max_speed = 4.0f;
        d.turn_rate = 0.5f;
        d.accel = d.decel = 0.2f;
        d.radius = 100.0f;
        d.space_layer = kLayerFrigate;
        return d;
    };
    MovementSystem sys(config(4));
    sys.space().set_box({-9000.0f, -9000.0f}, {9000.0f, 9000.0f});
    SimRng rng(3);
    MoveOrder move;
    for (ObjectId id = 1; id <= 3; ++id) {
        CHECK(sys.add_unit(ship(id, {-4000.0f, static_cast<float>(id) * 600.0f})));
        move.units.push_back(id);
    }
    move.destination = {4000.0f, -3000.0f};
    sys.move(move, rng, 0);
    run(sys, rng, 0, 400);  // planned
    CHECK(sys.stats().paths_planned == 3);
    ByteWriter planned;
    sys.write(planned);
    CHECK(sys.add_unit(ship(4, {0.0f, 7000.0f})));
    run(sys, rng, 400, 700);  // steered
    {
        MovementSystem copy(config(4));
        ByteReader reader(planned.bytes());
        CHECK(copy.read(reader) && copy.add_unit(ship(4, {0.0f, 7000.0f})));
        SimRng next(5);
        run(copy, next, 400, 700);
        CHECK(state_hash(copy) == state_hash(sys));
        MovementSystem steered(config(1));
        ByteReader again(planned.bytes());
        CHECK(steered.read(again));
        run(steered, next, 400, 2000);
        for (uint32_t f = 2000; f < 4000; ++f) steered.tick(f, next, serial_for);  // steering snaps onto the goal at the end
        for (ObjectId id : move.units) CHECK(steered.view(id).arrived && !steered.view(id).has_goal);
    }
    CHECK(sys.stats().paths_planned == 6);
    // steering ends below three quarters of the number that starts it, so one ship lost changes nothing
    CHECK(sys.remove_unit(4));
    run(sys, rng, 700, 720);
    CHECK(sys.stats().paths_planned == 6);
    ByteWriter w;
    sys.write(w);
    CHECK(sys.remove_unit(3));
    move.units.pop_back();
    uint64_t hash = 0;
    for (const uint32_t loaded : {0u, 4u, 100u}) {  // the battle itself, its save, its save under other settings
        MovementSystem other(config(loaded));
        ByteReader reader(w.bytes());
        if (loaded != 0) CHECK(other.read(reader));
        if (loaded == 4) CHECK(other.remove_unit(3));
        MovementSystem& now = loaded != 0 ? other : sys;
        SimRng next(5);
        run(now, next, 720, 4000);  // planned again
        CHECK(now.stats().paths_planned == (loaded == 100 ? 9u : 8u));
        if (loaded == 0) hash = state_hash(now);
        if (loaded == 4) CHECK(state_hash(now) == hash);
        for (ObjectId id : move.units) {
            const UnitView u = now.view(id);
            CHECK(u.arrived && !u.has_goal && distance(u.pos, u.goal) < 1.0f);
        }
    }
}

// #1836: a modded ship can need less than 0.001 units/tick to turn onto a close final waypoint.
static void test_space_slow_approach() {
    MovementConfig cfg;
    cfg.mode = MoveMode::Space;
    cfg.space_steering = true;
    MovementSystem sys(cfg);
    sys.space().set_box({-5000.0f, -5000.0f}, {5000.0f, 5000.0f});
    UnitDesc ship;
    ship.id = 1;
    ship.max_speed = 4.0f;
    ship.turn_rate = 0.005f;
    ship.space_layer = kLayerFrigate;
    CHECK(sys.add_unit(ship));
    SimRng rng(3);
    MoveOrder move;
    move.units = {1};
    move.destination = {0, 16};
    sys.move(move, rng, 0);
    sys.tick(0, rng, serial_for);
    CHECK(sys.view(1).yaw > 0.0f);
}

static void test_space_arrival() {
    for (bool steering : {false, true}) {
        const auto arrive = [steering](float facing, float rate, float expected) {
            MovementConfig cfg;
            cfg.mode = MoveMode::Space;
            cfg.space_steering = steering;
            MovementSystem sys(cfg);
            sys.space().set_box({-5000.0f, -5000.0f}, {5000.0f, 5000.0f});
            UnitDesc ship;
            ship.id = 1;
            ship.max_speed = 4.0f;
            ship.turn_rate = rate;
            ship.max_rate_of_roll = 0.2f;
            ship.bank_turn_angle = 20.0f;
            ship.radius = 50.0f;
            ship.space_layer = kLayerFrigate;
            ship.space_layer_type = 0;
            CHECK(sys.add_unit(ship));
            SimRng rng(3);
            MoveOrder m;
            m.units = {1};
            m.destination = {400.0f, 0.0f};
            m.facing_deg = facing;
            // The playback planner normally incorporates facing into the path. Threat mode leaves
            // the final turn to arrival. Steering has a straight approach without a threat route.
            if (!steering) m.threat_threshold = 1.0f;
            sys.move(m, rng, 0);
            uint32_t stop = 0;  // ticks through the last flight frame; a facing the ship has no room for slows the flight
            do sys.tick(stop++, rng, serial_for);
            while (stop < 1000 && sys.view(1).speed > 0.0f);
            CHECK(stop > 80 && distance(sys.view(1).pos, m.destination) < 0.01f);
            CHECK(sys.view(1).speed == 0.0f && sys.view(1).yaw == 0.0f);
            ByteWriter save;
            sys.write(save);
            MovementSystem resumed(cfg);
            ByteReader reader(save.bytes());
            CHECK(resumed.read(reader) && reader.done());
            SimRng copy = rng;
            uint32_t f = stop;
            do {
                StateHasher a, b;
                sys.hash_units(a);
                resumed.hash_units(b);
                CHECK(a.digest() == b.digest() && rng == copy);
                if (sys.view(1).arrived) break;
                sys.tick(f, rng, serial_for);
                resumed.tick(f, copy, serial_for);
                ++f;
            } while (f < stop + 20);
            const auto v = sys.view(1);
            CHECK(v.arrived && !v.has_goal && v.speed == 0.0f);
            CHECK(std::fabs(v.yaw - expected) < 0.0001f);
            if (expected != 0.0f) {
                CHECK(v.roll * expected < 0.0f);
                for (uint32_t i = 0; i < 12; ++i) sys.tick(f + i, rng, serial_for);
                CHECK(sys.view(1).roll == 0.0f);
            }
            CHECK(sys.space().query_point(v.pos, static_cast<float>(f), 10.0f, kLayerFrigate, 2, f) != 0);
            return f - stop;  // the frames of the turn in place
        };
        CHECK(arrive(kNoFacing, 1.5f, 0.0f) == 0);
        CHECK(arrive(30.0f, 0.0f, 0.0f) == 0);
        CHECK(arrive(0.009f, 1.5f, 0.0f) == 0);
        CHECK(arrive(0.01f, 1.5f, 0.0f) == 0);
        CHECK(arrive(0.011f, 1.5f, 0.011f) == 1);
        CHECK(arrive(355.0f, 1.5f, -5.0f) == 9);  // MSVC baseline with frigate slowdown
    }
}

static void test_space_group() {
    MovementConfig cfg;
    cfg.mode = MoveMode::Space;
    MovementSystem sys(cfg);
    build_space_scenario(sys, 12);
    SimRng rng(5);
    MoveOrder o;
    o.units = sys.unit_ids();
    o.destination = {3800.0f, 3600.0f};
    o.facing_deg = 45.0f;
    sys.move(o, rng, 0);
    const uint32_t frames = run_space(sys, 0, 12000, rng, serial_for);
    uint32_t arrived = 0;
    bool facing = true;
    for (ObjectId id : sys.unit_ids()) {
        const UnitView v = sys.view(id);
        if (v.arrived && distance(v.pos, v.goal) < 2.0f) ++arrived;
        if (std::fabs(wrap_deg(v.yaw - 45.0f)) > 0.01f) facing = false;
    }
    std::printf("space group: 12 ships, %u frames, %u arrived, %u paths, %u fallbacks\n", frames, arrived,
                sys.stats().paths_planned, sys.stats().space_fallbacks);
    CHECK(arrived == 12 && facing && frames < 12000);
}

// [port] #2217: a tick plans about 48,000 nodes at most and one ship's tries add 16,000 at most, so a burst of orders and a
// ship without a way are spread over ticks. Every ship is planned, with the same paths on any pool.
static void test_space_plan_budget() {
    const alamo::ParallelFor reversed = [](uint32_t n, uint32_t, const alamo::RangeFn& fn) {
        for (uint32_t i = n; i-- > 0;) fn(i, i + 1);
    };
    uint64_t hashes[2] = {};
    for (const bool backwards : {false, true}) {
        MovementConfig cfg;
        cfg.mode = MoveMode::Space;
        MovementSystem sys(cfg);
        sys.space().set_box({-9000.0f, -9000.0f}, {9000.0f, 9000.0f});
        for (ObjectId i = 0; i < 12; ++i)  // rocks all round a free place
            sys.space().add_static(-10 - i, V2{6000.0f, 6000.0f} + dir_from_deg(30.0f * static_cast<float>(i)) * 1000.0f, 400.0f, kSpaceStatic);
        sys.space().add_static(-2, {-5500.0f, -1500.0f}, 1500.0f, kSpaceStatic);
        constexpr ObjectId kShips = 300, kStuck = kShips + 1;
        for (ObjectId id = 1; id <= kStuck; ++id) {
            UnitDesc d;
            d.id = id;
            d.pos = {-8000.0f + static_cast<float>(id % 20) * 250.0f, -8000.0f + static_cast<float>(id / 20) * 250.0f};
            d.max_speed = 4.0f;
            d.turn_rate = 1.5f;
            d.radius = 20.0f;
            d.space_layer = kLayerFrigate;
            sys.add_unit(d);
        }
        SimRng rng(3);
        for (ObjectId id : sys.unit_ids()) {
            MoveOrder o;
            o.units = {id};
            o.destination = id == kStuck ? V2{6000.0f, 6000.0f} : sys.view(id).pos + V2{0.0f, 9000.0f};
            o.flags = id == kStuck ? kMoveFlagSkipValidation : 0u;  // in between the rocks
            sys.move(o, rng, 0);
        }
        uint32_t ticks = 0, most = 0;
        bool resumed = false;
        uint64_t resumed_hash = 0;
        constexpr uint32_t kEnd = 140;
        for (; ticks < 120 && sys.stats().paths_planned < kStuck; ++ticks) {
            const uint32_t before = sys.stats().paths_planned;
            sys.tick(ticks, rng, backwards ? reversed : alamo::ParallelFor(serial_for));
            most = std::max(most, sys.stats().paths_planned - before);
            // a save between two tries of one chain goes on with the next one
            if (!resumed && sys.stats().paths_planned == kShips) {
                resumed = true;
                ByteWriter w;
                sys.write(w);
                ByteReader r(w.bytes());
                MovementSystem copy(cfg);
                CHECK(copy.read(r) && state_hash(copy) == state_hash(sys));
                SimRng other(3);
                for (uint32_t f = ticks + 1; f <= kEnd; ++f) copy.tick(f, other, serial_for);
                resumed_hash = state_hash(copy);
            }
        }
        CHECK(most > 0 && most < kShips / 2 && ticks > 3 && ticks < 120 && resumed);
        CHECK(sys.stats().paths_planned == kStuck && sys.stats().space_fallbacks == 1 && sys.view(kStuck).has_goal);
        const uint32_t planned_in = ticks;
        for (; ticks <= kEnd; ++ticks) sys.tick(ticks, rng, serial_for);
        hashes[backwards] = state_hash(sys);
        CHECK(resumed_hash == hashes[backwards]);
        std::printf("space plan budget: %u paths in %u ticks, at most %u in one, %d resumed, %u fallbacks\n", sys.stats().paths_planned, planned_in, most, resumed, sys.stats().space_fallbacks);
    }
    CHECK(hashes[0] == hashes[1]);
}

// #2217: ships that get new orders faster than the tick can plan them all still start, one after the other.
static void test_space_plan_queue() {
    MovementConfig cfg;
    cfg.mode = MoveMode::Space;
    MovementSystem sys(cfg);
    sys.space().set_box({-9000.0f, -9000.0f}, {9000.0f, 9000.0f});
    constexpr ObjectId kShips = 120;
    for (ObjectId id = 1; id <= kShips; ++id) {
        UnitDesc d;
        d.id = id;
        d.pos = {-8000.0f + static_cast<float>(id % 20) * 250.0f, -8000.0f + static_cast<float>(id / 20) * 250.0f};
        d.max_speed = 4.0f;
        d.turn_rate = 1.5f;
        d.radius = 20.0f;
        d.space_layer = kLayerFrigate;
        sys.add_unit(d);
    }
    SimRng rng(3);
    std::vector<bool> started(kShips + 1, false);
    for (uint32_t f = 0; f < 120; ++f) {
        if (f % 5 == 0)
            for (ObjectId id : sys.unit_ids()) {
                MoveOrder o;
                o.units = {id};
                o.destination = {-8000.0f + static_cast<float>(id % 20) * 250.0f, 1000.0f + static_cast<float>(id / 20) * 250.0f};
                sys.move(o, rng, f);
            }
        sys.tick(f, rng, serial_for);
        for (ObjectId id : sys.unit_ids())
            if (sys.view(id).speed > 0.0f) started[static_cast<size_t>(id)] = true;
    }
    CHECK(std::count(started.begin(), started.end(), true) == kShips);
}

// #2217, 0x5d2060: ships that attack one target stop side by side on an arc around it, each at least its own room from the
// next, in the order they come from left to right. More than half a circle holds go on a smaller one.
static void test_space_attack_arc() {
    const MovementConstants k;
    const auto place = [&](uint32_t count, float radius, float stand_off, SpaceOccupancy& occ, std::vector<SpaceAttackShip>& ships) {
        ships.clear();
        for (uint32_t i = 0; i < count; ++i) {
            SpaceAttackShip s;
            s.ship.id = static_cast<ObjectId>(i + 1);
            s.ship.pos = {-6000.0f - 40.0f * static_cast<float>(i % 3), 260.0f * (static_cast<float>(i) - 0.5f * static_cast<float>(count - 1))};
            s.ship.radius = s.ship.footprint = radius;
            s.ship.speed = 3.85f;
            s.ship.turn_rate = 0.4f;
            s.ship.layer = kLayerCorvette;
            s.stand_off = stand_off;
            ships.push_back(s);
        }
        std::vector<ReservedSpot> taken;
        return place_space_attack(occ, k, {}, {}, ships, 0, taken);
    };
    const auto closest = [](const std::vector<std::optional<V2>>& at) {
        float d = 1.0e9f;
        for (size_t i = 0; i < at.size(); ++i)
            for (size_t j = 0; j < i; ++j)
                if (at[i] && at[j]) d = std::min(d, distance(*at[i], *at[j]));
        return d;
    };
    SpaceOccupancy occ;
    occ.set_box({-9000.0f, -9000.0f}, {9000.0f, 9000.0f});
    std::vector<SpaceAttackShip> ships;
    const auto arc = place(8, 112.0f, 2500.0f, occ, ships);
    float widest = 0.0f;
    for (size_t i = 0; i < arc.size(); ++i) {
        CHECK(arc[i] && std::fabs(length(*arc[i]) - 2500.0f) < 1.0f && arc[i]->x < 0.0f);
        if (i > 0 && arc[i] && arc[i - 1]) {
            CHECK(arc[i]->y > arc[i - 1]->y);
            widest = std::max(widest, distance(*arc[i], *arc[i - 1]));
        }
    }
    CHECK(closest(arc) > 224.0f && widest < closest(arc) * 1.01f);

    // one ship alone: straight at the target, or beside what stands there
    CHECK(distance(*place(1, 112.0f, 2500.0f, occ, ships)[0], {-2500.0f, 0.0f}) < 1.0f);
    occ.add_static(-1, {-2500.0f, 0.0f}, 300.0f, kSpaceStatic);
    const auto beside = place(1, 112.0f, 2500.0f, occ, ships);
    CHECK(beside[0] && std::fabs(length(*beside[0]) - 2500.0f) < 1.0f && distance(*beside[0], {-2500.0f, 0.0f}) > 412.0f);

    const auto rings = place(11, 112.0f, 1200.0f, occ, ships);
    size_t inner = 0;
    for (const auto& at : rings) {
        CHECK(at && length(*at) < 1201.0f);
        inner += at && length(*at) < 1199.0f;
    }
    CHECK(inner > 0 && inner < rings.size() && closest(rings) > 224.0f);
    std::printf("attack arc: %.0f apart, %zu of 11 on smaller arcs, %.0f apart\n", static_cast<double>(closest(arc)), inner,
                static_cast<double>(closest(rings)));
}

// #2305: the arc collects the ground near its circle once for all the ships of an order. `kPlaces` was recorded with a
// search that asked the whole occupancy about every place, over crowded maps, so a place taken or left differently shows.
static void test_space_attack_crowds() {
    SimRng r(2305);
    const auto rf = [&r](float lo, float hi) { return r.range_float(lo, hi); };
    const auto offset = [&rf](float most) {
        const float x = rf(-most, most);
        return V2{x, rf(-most, most)};
    };
    const auto anywhere = [&offset] { return offset(4000.0f); };
    const MovementConstants k;
    StateHasher places;
    size_t placed = 0, unplaced = 0, behind = 0;
    for (int n = 0; n < 300; ++n) {
        SpaceOccupancy occ;
        occ.set_box({-5000.0f, -5000.0f}, {5000.0f, 5000.0f});
        for (int32_t i = 0; i < 12; ++i) {
            const V2 at = anywhere();
            occ.add_static(-1 - i, at, rf(50.0f, 700.0f), i % 3 == 0 ? kSpaceAsteroid : kSpaceStatic);
        }
        for (int32_t i = 0; i < 40; ++i) {
            std::vector<SpaceWaypoint> way(static_cast<size_t>(r.range_int(1, 4)));
            V2 at = anywhere();
            float time = 0.0f;
            for (SpaceWaypoint& w : way) {
                w.pos = at;
                w.time = time;
                at = at + offset(900.0f);
                time += rf(10.0f, 200.0f);
            }
            occ.set_track(1 + i, i % 2 ? kLayerFrigate : kLayerCapital, rf(20.0f, 300.0f), static_cast<uint32_t>(i), way);
        }
        std::vector<SpaceAttackShip> ships(static_cast<size_t>(r.range_int(1, 10)));
        for (size_t i = 0; i < ships.size(); ++i) {
            SpaceAttackShip& s = ships[i];
            s.ship.id = static_cast<ObjectId>(i < 4 ? 2 + 2 * i : 100 + i);  // some have a track of their own
            s.ship.pos = V2{-4500.0f, 0.0f} + anywhere() * 0.3f;
            s.ship.radius = s.ship.footprint = rf(20.0f, 300.0f);
            s.ship.speed = 3.5f;
            s.ship.turn_rate = 0.4f;
            s.ship.layer = kLayerFrigate;
            s.ship.mask = i % 2 ? kSpaceDefaultMask : kSpaceStatic;
            s.yaw_deg = rf(-180.0f, 180.0f);
            s.stand_off = rf(500.0f, 3000.0f);
            s.nearest = n % 4 == 0 ? 400.0f : 0.0f;
        }
        const V2 target = anywhere();
        std::vector<ReservedSpot> taken{{target + V2{-1500.0f, 0.0f}, 200.0f}};
        float outermost = 0.0f;
        V2 centre{};
        for (const SpaceAttackShip& s : ships) {
            outermost = std::max(outermost, s.stand_off);
            centre = centre + s.ship.pos * (1.0f / static_cast<float>(ships.size()));
        }
        (void)occ.covered_near(100, target, outermost * 0.5f);  // what it keeps reaches the ships' places, but not their room
        for (const auto& at : place_space_attack(occ, k, target, {}, ships, 100, taken)) {
            places.boolean(at.has_value());
            if (!at) {
                ++unplaced;
                continue;
            }
            places.f32(at->x);
            places.f32(at->y);
            ++placed;
            behind += dot(*at - target, centre - target) < 0.0f ? 1u : 0u;
        }
    }
    constexpr uint64_t kPlaces = 0x3367ae97e91fe68dull;
    std::printf("attack crowds: %zu placed, %zu behind the target, %zu not, 0x%016llx\n", placed, behind, unplaced,
                static_cast<unsigned long long>(places.digest()));
    CHECK(placed > 1000 && behind > 20 && unplaced > 20);
    CHECK(places.digest() == kPlaces);
}

// #2268: four boosted Nebulon-Bs of Thrawn's Revenge ordered onto one hard point of a Golan-I, recorded in retail (r7). They
// stop 2218 from its bone, 0.9 x (range 2450 + radius 14).
static void test_space_attack_retail_places() {
    const V2 bone{-1618.0f, -1288.0f};
    const V2 from[] = {{6245.3f, 924.4f}, {6129.7f, 751.5f}, {6126.5f, -194.5f}, {6963.7f, -277.0f}};
    const V2 stop[] = {{453.4f, -493.7f}, {541.8f, -781.3f}, {590.4f, -1078.1f}, {596.3f, -1421.8f}};
    SpaceOccupancy occ;
    occ.set_box({-16000.0f, -16000.0f}, {16000.0f, 16000.0f});
    std::vector<SpaceAttackShip> ships;
    for (const V2 at : from) {
        SpaceAttackShip s;
        s.ship.id = static_cast<ObjectId>(ships.size() + 1);
        s.ship.pos = at;
        s.ship.radius = 77.0f;
        s.ship.footprint = 0.64f;
        s.ship.speed = 5.1205f;
        s.ship.turn_rate = 0.4f;
        s.ship.layer = kLayerCorvette;
        s.yaw_deg = 180.0f;
        s.stand_off = 2218.5f;
        ships.push_back(s);
    }
    std::vector<ReservedSpot> taken;
    const auto arc = place_space_attack(occ, MovementConstants{}, bone, {}, ships, 0, taken);
    // The last one stands 44 further along the same circle in retail; why is not known.
    const float within[] = {2.0f, 2.0f, 2.0f, 50.0f};
    for (size_t i = 0; i < arc.size(); ++i) CHECK(arc[i] && distance(*arc[i], stop[i]) < within[i]);
}

// #2217: a fleet of Thrawn's Revenge attacks a station, recorded in retail.
static void test_space_attack_retail() {
    const V2 station{-3495.7f, -1693.3f};
    // Four Nebulon-Bs, engines boosted. Retail holds them when they are in range, before they reach their goals: these are
    // where their last straight leg meets the arc.
    const MovementConstants k;
    SpaceOccupancy occ;
    occ.set_box({-16000.0f, -16000.0f}, {16000.0f, 16000.0f});
    const V2 from[] = {{6077.09f, 546.32f}, {6148.78f, 526.62f}, {5890.65f, -14.04f}, {6975.34f, -304.69f}};
    const V2 stop[] = {{-1482.0f, -796.0f}, {-1404.0f, -997.0f}, {-1296.0f, -1537.0f}, {-1296.0f, -1849.0f}};
    std::vector<SpaceAttackShip> ships;
    for (const V2 at : from) {
        SpaceAttackShip s;
        s.ship.id = static_cast<ObjectId>(ships.size() + 1);
        s.ship.pos = at;
        s.ship.radius = 60.0f;
        s.ship.footprint = 0.64f;
        s.ship.speed = 5.1205f;
        s.ship.turn_rate = 0.4f;
        s.ship.layer = kLayerCorvette;
        s.yaw_deg = 180.0f;
        s.stand_off = 2205.0f;
        ships.push_back(s);
    }
    std::vector<ReservedSpot> taken;
    const auto arc = place_space_attack(occ, k, station, {}, ships, 0, taken);
    for (size_t i = 0; i < arc.size(); ++i) {
        CHECK(arc[i] && distance(*arc[i], stop[i]) < 220.0f);
        if (i > 0 && arc[i] && arc[i - 1]) CHECK(arc[i]->y < arc[i - 1]->y);
    }

    // The ships of the order arrive together at the station (0x5d05c0). The last ship here stands for the one that sets their
    // time, which the recording does not show.
    struct Ship {
        V2 pos;
        float z, max_speed, speed;
    };
    const Ship recorded[] = {{{6622.38f, 1090.59f}, -200.0f, 5.6f, 2.6072f},  {{5767.75f, 297.41f}, -220.0f, 3.5f, 2.3422f},
                             {{6622.38f, 4.27f}, -320.0f, 5.6f, 2.5377f},     {{7477.00f, 797.45f}, -160.0f, 3.5f, 2.7766f},
                             {{7477.00f, 1297.48f}, -280.0f, 3.5f, 2.8099f}, {{6148.78f, 526.62f}, -220.0f, 5.1205f, 2.4501f},
                             {{6077.09f, 546.32f}, -400.0f, 5.1205f, 2.4355f}, {{5890.65f, -14.04f}, -340.0f, 5.1205f, 2.3581f},
                             {{6975.34f, -304.69f}, -280.0f, 5.1205f, 2.6035f}, {{10745.0f, -1693.3f}, 0.0f, 3.5f, 3.5f}};
    MovementConfig cfg;
    cfg.mode = MoveMode::Space;
    cfg.constants.space_speed_multiplier = 1.0f;
    MovementSystem sys(cfg);
    sys.space().set_box({-16000.0f, -16000.0f}, {16000.0f, 16000.0f});
    MoveOrder order;
    order.search_from_goal = true;
    order.skip_destination_check = true;
    order.attack_target = station;
    for (const Ship& s : recorded) {
        UnitDesc d;
        d.id = 1 + static_cast<ObjectId>(order.units.size());
        d.pos = s.pos;
        d.z = s.z;
        d.yaw_deg = 180.0f;
        d.max_speed = s.max_speed;
        const bool nebulon = s.max_speed == 5.1205f;
        d.turn_rate = nebulon ? 0.4f : 0.45f;
        d.accel = 0.25f;
        d.decel = 0.5f;
        d.radius = 60.0f;
        d.space_layer = nebulon ? kLayerCorvette : s.max_speed > 5.0f ? kLayerFrigate : kLayerCapital;
        CHECK(sys.add_unit(d));
        order.units.push_back(d.id);
        const V2 out = normalize_retail(s.pos - station) * 2205.0f;
        order.attackers.emplace(d.id, MoveOrder::SpaceAttacker{station + out, station, 2205.0f, 0.0f});
    }
    order.destination = order.attackers.at(1).point;
    SimRng rng(3);
    sys.move(order, rng, 0);
    const auto fly = [&](uint32_t from, uint32_t to) {
        std::vector<float> fastest(std::size(recorded), 0.0f);
        for (uint32_t f = from; f < to; ++f) {
            sys.tick(f, rng, serial_for);
            for (size_t i = 0; i < fastest.size(); ++i) fastest[i] = std::max(fastest[i], sys.view(order.units[i]).speed);
        }
        return fastest;
    };
    const auto paced = fly(0, 300);
    for (size_t i = 0; i < paced.size(); ++i) CHECK(std::fabs(paced[i] - recorded[i].speed) < 0.01f);
    // #2268: retail placed the Nebulon-Bs again soon after their start (0x5d55f0); from then on they flew at full speed, the
    // others went on as before.
    MoveOrder again = order;
    again.attack_again = true;
    again.units.assign(order.units.begin() + 5, order.units.begin() + 9);
    std::erase_if(again.attackers, [&](const auto& a) { return a.first < again.units.front() || a.first > again.units.back(); });
    sys.move(again, rng, 300);
    const auto after = fly(300, 500);
    for (size_t i = 0; i < after.size(); ++i) CHECK(std::fabs(after[i] - (i >= 5 && i < 9 ? 5.1205f : recorded[i].speed)) < 0.01f);
}

// A long flight past a field with a pocket that opens toward the ship: three tries run out of nodes. The fourth is not greedy
// yet (0x59a900 takes the divisor of the try before), so the way does not lead into the pocket and out again.
static void test_space_fourth_try() {
    SpaceOccupancy occ;
    occ.set_box({-12000.0f, -12000.0f}, {22000.0f, 12000.0f});
    ObjectId id = 100;
    for (float y = -3500.0f; y <= 3500.0f; y += 400.0f) occ.add_static(++id, {8000.0f, y}, 300.0f);
    for (const float x : {6000.0f, 6400.0f, 6800.0f, 7200.0f, 7600.0f})
        for (const float y : {-3500.0f, 3500.0f}) occ.add_static(++id, {x, y}, 300.0f);
    SpaceRequest q;
    q.self = 1;
    q.goal = {18000.0f, 0.0f};
    q.speed = 5.4f;
    q.turn_rate = 0.4f;
    q.accel = q.decel = 0.1f;
    q.radius = 86.0f;
    q.hull = 86.0f;
    q.layer = kLayerFrigate;
    SpaceScratch sc;
    SpacePath p;
    CHECK(plan_space_path(occ, MovementConstants{}, q, sc, p) && p.tries == 4);
    float way = 0.0f;
    for (size_t i = 1; i < p.wps.size(); ++i) way += distance(p.wps[i - 1].pos, p.wps[i].pos);
    CHECK(way < 1.2f * distance(q.start, q.goal));  // 1.39 with the fourth try's own divisor
}

// The times of a path never go back, also when a ship reaches a slow circle at speed: one that need not slow down first
// (no OverrideAcceleration), or one so near its goal that its speed is cut. The playback looks a time up by bisection.
static void test_space_facing_times() {
    SpaceOccupancy occ;
    occ.set_box({-9000.0f, -9000.0f}, {9000.0f, 9000.0f});
    MovementConstants k;
    SpaceScratch scratch;
    uint32_t paths = 0, circles = 0;
    for (const float accel : {0.0f, 0.1f}) {
        for (const float reach : {80.0f, 200.0f, 900.0f, 3000.0f}) {
            for (float at = 0.0f; at < 360.0f; at += 24.0f) {
                for (const float facing : {0.0f, 100.0f, -130.0f}) {
                    SpaceRequest q;
                    q.goal = dir_from_deg(at) * reach;
                    q.goal_facing = facing;
                    q.speed = 3.0f;
                    q.start_speed = accel > 0.0f ? 0.0f : 3.0f;
                    q.turn_rate = 0.5f;
                    q.radius = 50.0f;
                    q.hull = 50.0f;
                    q.layer = kLayerFrigate;
                    q.accel = accel;
                    q.decel = accel * 2.0f;
                    SpacePath path;
                    CHECK(plan_space_path(occ, k, q, scratch, path));
                    bool ordered = true;
                    for (size_t i = 1; i < path.wps.size(); ++i) ordered = ordered && path.wps[i].time >= path.wps[i - 1].time;
                    CHECK(ordered);
                    ++paths;
                    circles += path.wps.size() > 6;
                }
            }
        }
    }
    CHECK(circles > paths / 4);
}

// A ship whose old path ends while its new order still waits for a path has not arrived.
static void test_space_order_during_flight() {
    MovementConfig cfg;
    cfg.mode = MoveMode::Space;
    MovementSystem sys(cfg);
    sys.space().set_box({-9000.0f, -9000.0f}, {9000.0f, 9000.0f});
    MoveOrder o;
    for (ObjectId id = 1; id <= 10; ++id) {
        UnitDesc d;
        d.id = id;
        d.pos = {id == 1 ? 0.0f : 1500.0f + 200.0f * static_cast<float>(id), 0.0f};
        d.max_speed = 4.0f;
        d.turn_rate = 1.0f;
        d.radius = 50.0f;
        d.space_layer = kLayerFrigate;
        CHECK(sys.add_unit(d));
        o.units.push_back(id);
    }
    SimRng rng(3);
    MoveOrder first;
    first.units = {1};
    first.destination = {800.0f, 0.0f};
    sys.move(first, rng, 0);
    uint32_t frame = 0;
    while (sys.view(1).pos.x < 795.0f && frame < 1000) sys.tick(frame++, rng, serial_for);
    CHECK(sys.view(1).has_goal);
    o.destination = {6500.0f, 0.0f};
    sys.move(o, rng, frame);  // ship 1 is the last in line: it gets its path 18 frames later
    bool waited = false;
    for (const uint32_t until = frame + 60; frame < until; ++frame) {
        sys.tick(frame, rng, serial_for);
        waited = waited || sys.view(1).speed == 0.0f;
        CHECK(sys.view(1).has_goal && !sys.view(1).arrived);
    }
    CHECK(waited);
    while (sys.view(1).has_goal && frame < 5000) sys.tick(frame++, rng, serial_for);
    CHECK(sys.view(1).arrived && sys.view(1).pos.x > 3000.0f);
}

// s78n t10 (TACTICAL_COMBAT §5.4.6 port spec item 4, MOVEMENT §4.6.4): the space composition's recruit test reads the
// world AABB 0x3982b0 of the seed and the candidate (the host's model data through set_model_bound_fn) and compares the
// box centres: |cc - cs| <= max(2 es, 0.33 D) + ec per axis. Seed S at (0, 0), candidate C at (0, 150), both role 0, goal
// (300, 0): D = 300, reach 99. One draw per formation, so the draw count is the formation count.
static void test_space_compose_boxes() {
    // Facing +x (yaw 0) the model's half x lies across (world y) and its half y along (world x): models face -Y.
    AvoidModel m30, m60, mshift;
    m30.bound_h = {30.0f, 30.0f, 10.0f};
    m60.bound_h = {60.0f, 30.0f, 10.0f};  // world half y 60
    mshift.bound_h = {30.0f, 30.0f, 10.0f};
    mshift.bound_c = {-25.0f, 0.0f, 0.0f};  // world centre y = 150 - 25 = 125
    struct Case {
        const AvoidModel* c_model;  // candidate's model (the seed has m30); null with `hook` = a type without a model
        bool hook;
        float c_radius;
        int formations;
    };
    const Case cases[] = {
        {&m30, true, 8.0f, 2},     // 150 > 99 + 30
        {&m60, true, 8.0f, 1},     // 150 <= 99 + 60
        {&mshift, true, 8.0f, 1},  // box centre at y 125 <= 99 + 30
        {nullptr, true, 8.0f, 2},  // no model: the 0.1 box at the position, 150.05 > 99 + 0.05
        {&m60, false, 8.0f, 2},    // no hook: the older stand-in, the radius - 150 > 99 + 8
        {&m30, false, 60.0f, 1},   // no hook: 150 <= 99 + 60 (the radius, not the model)
    };
    for (const Case& c : cases) {
        MovementConfig cfg;
        cfg.mode = MoveMode::Space;
        MovementSystem sys(cfg);
        sys.space().set_box({-5000.0f, -5000.0f}, {5000.0f, 5000.0f});
        for (const ObjectId id : {ObjectId{1}, ObjectId{2}}) {
            UnitDesc d;
            d.id = id;
            d.pos = id == 1 ? V2{0.0f, 0.0f} : V2{0.0f, 150.0f};
            d.max_speed = 4.0f;
            d.turn_rate = 1.5f;
            d.radius = id == 1 ? 8.0f : c.c_radius;
            d.space_layer = kLayerFrigate;
            d.space_layer_type = 0;  // role 0
            CHECK(sys.add_unit(d));
        }
        if (c.hook)
            sys.set_model_bound_fn([&](ObjectId id, const AvoidModel*& model, float& scale) {
                model = id == 1 ? &m30 : c.c_model;
                scale = 1.0f;
                return true;
            });
        SimRng rng(31);
        MoveOrder o;
        o.units = {1, 2};
        o.destination = {300.0f, 0.0f};
        sys.move(o, rng, 100);
        CHECK(rng.draws() == 0 && sys.pending_compositions() == 1);
        sys.coordinator_update(100, 100, rng);
        CHECK(sys.pending_compositions() == 0);
        CHECK(rng.draws() == static_cast<uint64_t>(c.formations));
    }
    {  // a hook that has no data for the candidate (false): that candidate keeps the stand-in, the seed its box
        MovementConfig cfg;
        cfg.mode = MoveMode::Space;
        MovementSystem sys(cfg);
        sys.space().set_box({-5000.0f, -5000.0f}, {5000.0f, 5000.0f});
        for (const ObjectId id : {ObjectId{1}, ObjectId{2}}) {
            UnitDesc d;
            d.id = id;
            d.pos = id == 1 ? V2{0.0f, 0.0f} : V2{0.0f, 150.0f};
            d.max_speed = 4.0f;
            d.turn_rate = 1.5f;
            d.radius = id == 1 ? 8.0f : 55.0f;
            d.space_layer = kLayerFrigate;
            CHECK(sys.add_unit(d));
        }
        sys.set_model_bound_fn([&](ObjectId id, const AvoidModel*& model, float& scale) {
            model = &m30;
            scale = 1.0f;
            return id == 1;
        });
        SimRng rng(31);
        MoveOrder o;
        o.units = {1, 2};
        o.destination = {300.0f, 0.0f};
        sys.move(o, rng, 100);
        sys.coordinator_update(100, 100, rng);
        CHECK(rng.draws() == 1);  // 150 <= max(2 x 30, 99) + 55
    }
}

// bkm1 t05 (MOVEMENT §4.3 item 1 with its s78n t19 correction [H]): a space formation ranks its rows by the attack
// range 0x3749d0 (shortest range in front), as on land. Two fighters of one formation with equal speed and type: by the
// older speed key the tie goes to the lower id (1 in front); by range the 80-range unit 2 leads, 200-range unit 1 behind.
static void test_space_rank_key() {
    MovementConfig cfg;
    cfg.mode = MoveMode::Space;
    MovementSystem sys(cfg);
    sys.space().set_box({-5000.0f, -5000.0f}, {5000.0f, 5000.0f});
    for (const ObjectId id : {ObjectId{1}, ObjectId{2}}) {
        UnitDesc d;
        d.id = id;
        d.pos = id == 1 ? V2{0.0f, 0.0f} : V2{0.0f, 40.0f};
        d.max_speed = 4.0f;
        d.turn_rate = 1.5f;
        d.radius = 8.0f;
        d.locomotor = LocomotorKind::Fighter;
        d.space_layer = kLayerFighter;
        d.space_layer_type = 0;
        CHECK(sys.add_unit(d));
    }
    alamo::test::fake_world(sys).attack_range_fn = ([](ObjectId id) { return id == 2 ? 80.0f : 200.0f; });
    SimRng rng(31);
    MoveOrder o;
    o.units = {1, 2};
    o.destination = {1000.0f, 20.0f};
    o.flags = kMoveFlagSkipValidation;  // the slot points themselves
    sys.move(o, rng, 100);
    const UnitView a = sys.view(1), b = sys.view(2);
    CHECK(b.goal.x > a.goal.x);  // unit 2 (range 80) is the front row
}

// ---------------------------------------------------------------- OI tactical (PHASE4 S7 open items)
static void test_oi_land() {
    // PathFrameDelay stagger (§1.6) with the FormationClass ctor draw (correcting cu8i t02): the order draws
    // nothing; the next coordinator update draws r' = int(0, PathFrameDelay) per staggered formation (formation order),
    // then one int(1, FPS) per formation. The plan gate is now + accumulated PathFrameDelay + r' - 2 FPS, so the first
    // plan frame is now + acc + r' + 1; the ctor draw only sets the next-check timer.
    {
        MovementSystem sys{MovementConfig{}};
        PassabilityGrid g;
        g.init(64, 64);
        sys.set_grid(std::move(g));
        UnitDesc a = land_unit(1, cell_center(10, 10), 0, 1.0f, 6.0f, kUccInfantry);
        a.grouping = kGroupingSolo;
        a.path_frame_delay = 40;
        UnitDesc b = land_unit(2, cell_center(10, 30), 0, 1.0f, 6.0f, kUccInfantry);
        b.grouping = kGroupingSolo;
        b.path_frame_delay = 4;
        CHECK(sys.add_unit(a) && sys.add_unit(b));
        SimRng rng(77), ref(77);
        MoveOrder o;
        o.units = {1, 2};
        o.destination = cell_center(50, 20);
        sys.move(o, rng, 100);
        CHECK(rng.draws() == 0 && sys.pending_compositions() == 1);  // composed at the next coordinator update
        CHECK(sys.view(1).start_frame == kStartPending && sys.has_coordinator(1) && sys.has_coordinator(2));
        sys.coordinator_update(100, 100, rng);
        // Formation order = seed nearest the bucket centroid first (equal here: the earlier unit, id 1).
        const int32_t p1 = ref.range_int(0, 40), p2 = ref.range_int(0, 4);
        const int32_t d1 = ref.range_int(1, 30), d2 = ref.range_int(1, 30);
        CHECK(rng.draws() == ref.draws() && rng.state() == ref.state());  // two r', then two int(1, FPS)
        CHECK(d1 >= 1 && d1 <= 30 && d2 >= 1 && d2 <= 30 && sys.pending_compositions() == 0);
        CHECK(sys.view(1).start_frame == static_cast<uint32_t>(100 + p1 + 1));
        CHECK(sys.view(2).start_frame == static_cast<uint32_t>(100 + 40 + p2 + 1));
        // Queued orders keep the per-unit delay (no stagger accumulator) and create no formation: no ctor draw.
        MoveOrder q = o;
        q.flags = kMoveFlagQueue;
        SimRng r2(5), r2ref(5);
        sys.move(q, r2, 200);
        CHECK(sys.pending_compositions() == 0);
        CHECK(sys.view(1).start_frame == 200 + static_cast<uint32_t>(r2ref.range_int(0, 6)));
        CHECK(sys.view(2).start_frame == 200 + static_cast<uint32_t>(r2ref.range_int(0, 6)));
        CHECK(r2.draws() == r2ref.draws());
    }
    // cu8j t01 [M]: an unstaggered formation created at frame <= 2 FPS plans at frame 61 (F +0x1dc = 0); later, at once.
    {
        MovementSystem sys{MovementConfig{}};
        PassabilityGrid g;
        g.init(64, 64);
        sys.set_grid(std::move(g));
        CHECK(sys.add_unit(land_unit(1, cell_center(12, 10), 0, 1.0f, 6.0f, kUccInfantry)));
        SimRng rng(3), ref(3);
        MoveOrder o;
        o.units = {1};
        o.destination = cell_center(40, 10);
        sys.move(o, rng, 10);
        sys.coordinator_update(10, 10, rng);
        ref.range_int(1, 30);
        CHECK(sys.view(1).start_frame == 61 && rng.state() == ref.state() && rng.draws() == 1);
        sys.move(o, rng, 70);
        sys.coordinator_update(70, 70, rng);
        CHECK(sys.view(1).start_frame == 70 && rng.draws() == 2);
        // Global frame (the battle's) decides the gate, not the movement frame.
        sys.move(o, rng, 5);
        sys.coordinator_update(5, 200, rng);
        CHECK(sys.view(1).start_frame == 5 && rng.draws() == 3);
    }
    // the FormationClass ctor draw is one int(1, FPS); a unit with an order has a coordinator, others
    // (and unknown ids) do not. Adopt (0x39bcb0) draws once for a coordinator-less unit and nothing for one with a
    // coordinator; stop-and-hold (0x3a9880) leaves the coordinator first, so it always draws.
    {
        MovementSystem sys{MovementConfig{}};
        PassabilityGrid g;
        g.init(64, 64);
        sys.set_grid(std::move(g));
        CHECK(sys.add_unit(land_unit(1, cell_center(12, 10), 0, 1.0f, 6.0f, kUccInfantry)) &&
              sys.add_unit(land_unit(2, cell_center(14, 10), 0, 1.0f, 6.0f, kUccInfantry)));
        SimRng rng(11), ref(11);
        MoveOrder o;
        o.units = {2};
        o.destination = cell_center(40, 10);
        sys.move(o, rng, 100);
        sys.coordinator_update(100, 100, rng);
        ref.range_int(1, 30);  // unit 2's formation
        CHECK(rng.state() == ref.state() && rng.draws() == ref.draws());
        CHECK(!sys.has_coordinator(1) && sys.has_coordinator(2) && !sys.has_coordinator(99));
        const int32_t r = MovementSystem::formation_ctor_draw(rng);
        CHECK(r == ref.range_int(1, 30) && r >= 1 && r <= 30 && rng.state() == ref.state());
        CHECK(sys.adopt(1, rng) && sys.has_coordinator(1));
        ref.range_int(1, 30);
        CHECK(!sys.adopt(1, rng) && !sys.adopt(2, rng) && !sys.adopt(99, rng) && rng.state() == ref.state());
        CHECK(sys.stop_and_hold(2, rng) && !sys.view(2).has_goal && sys.has_coordinator(2));
        CHECK(sys.stop_and_hold(1, rng) && sys.has_coordinator(1));
        ref.range_int(1, 30);
        ref.range_int(1, 30);
        CHECK(rng.state() == ref.state() && rng.draws() == ref.draws());
    }
    // cu8l t01 (CU8K_T02_T06_RE §4 rules 1 / 4): a land team container's own coordinator from birth (hold_from_birth with
    // its members): no draw at registration, the adopt then finds a coordinator; at the next coordinator update one
    // int(1, FPS) per held container, in registration order, no r' (even with a member PathFrameDelay) and no start
    // change; a container whose members were ordered first composes nothing (the order's own composition draws).
    {
        MovementSystem sys{MovementConfig{}};
        PassabilityGrid g;
        g.init(64, 64);
        sys.set_grid(std::move(g));
        for (int32_t i = 1; i <= 6; ++i) {
            UnitDesc d = land_unit(i, cell_center(10 + 2 * i, 10), 0, 1.0f, 6.0f, kUccInfantry);
            d.path_frame_delay = 4;
            d.team_member = true;
            CHECK(sys.add_unit(d));
        }
        SimRng rng(21), ref(21);
        const ObjectId c1[] = {1, 2}, c2[] = {3, 4, 99}, c3[] = {5, 6}, none[] = {98};
        CHECK(sys.hold_from_birth(c1) && sys.hold_from_birth(c2) && sys.hold_from_birth(c3) && !sys.hold_from_birth(none));
        CHECK(rng.draws() == 0 && sys.pending_compositions() == 3 && sys.has_coordinator(1) && sys.has_coordinator(4));
        CHECK(!sys.adopt(1, rng) && rng.draws() == 0);
        const uint32_t s1 = sys.view(1).start_frame;
        const ObjectId stop2[] = {3, 4};  // container 2 leaves its birth coordinator first (a stop): it composes nothing
        sys.stop(stop2);
        sys.coordinator_update(1, 1, rng);
        ref.range_int(1, 30);  // container 1
        ref.range_int(1, 30);  // container 3
        CHECK(rng.state() == ref.state() && rng.draws() == ref.draws() && sys.pending_compositions() == 0);
        CHECK(sys.view(1).start_frame == s1 && !sys.view(1).has_goal && !sys.has_coordinator(1) && !sys.has_coordinator(5));
    }
    {  // an order before the update: the birth coordinator composes nothing, the order's own composition draws as alone.
        const auto run = [](bool born) {
            MovementSystem sys{MovementConfig{}};
            PassabilityGrid g;
            g.init(64, 64);
            sys.set_grid(std::move(g));
            for (int32_t i = 1; i <= 2; ++i) CHECK(sys.add_unit(land_unit(i, cell_center(10 + 2 * i, 10), 0, 1.0f, 6.0f, kUccInfantry)));
            const ObjectId c[] = {1, 2};
            if (born) CHECK(sys.hold_from_birth(c));
            SimRng rng(9);
            MoveOrder o;
            o.units = {1, 2};
            o.destination = cell_center(40, 40);
            sys.move(o, rng, 1);
            sys.coordinator_update(1, 1, rng);
            CHECK(sys.pending_compositions() == 0 && sys.view(1).start_frame != kStartPending);
            return rng.state();
        };
        CHECK(run(true) == run(false));
    }
    {  // space: a SimpleSpace ship's birth coordinator is one space composition (one draw), its start untouched.
        MovementConfig cfg;
        cfg.mode = MoveMode::Space;
        MovementSystem sys{cfg};
        UnitDesc d;
        d.id = 7;
        d.pos = {100.0f, 100.0f};
        d.max_speed = 2.0f;
        d.radius = 20.0f;
        CHECK(sys.add_unit(d));
        SimRng rng(5), ref(5);
        const ObjectId one[] = {7};
        CHECK(sys.hold_from_birth(one) && rng.draws() == 0 && sys.has_coordinator(7));
        const uint32_t s0 = sys.view(7).start_frame;
        sys.coordinator_update(1, 1, rng);
        ref.range_int(1, 30);
        CHECK(rng.state() == ref.state() && rng.draws() == ref.draws() && sys.pending_compositions() == 0);
        CHECK(sys.view(7).start_frame == s0 && !sys.has_coordinator(7));
    }
    // cu8l t02 (CU8K_T02_T06_RE §3 rule 6, A1_READINGS §28.8 / §28.9): the first lock's split and the coordinator-system
    // stop. A composed group move: each member is in a formation, the split draws one int(1, FPS) and leaves the unit
    // alone with its move (still in a coordinator: no second split); waiting for the composition or held by an adopt: no
    // formation, no draw; stop_and_leave drops every coordinator without a draw.
    {
        MovementSystem sys{MovementConfig{}};
        PassabilityGrid g;
        g.init(64, 64);
        sys.set_grid(std::move(g));
        for (int32_t i = 1; i <= 3; ++i) CHECK(sys.add_unit(land_unit(i, cell_center(10 + 2 * i, 10), 0, 1.0f, 6.0f, kUccInfantry)));
        using Hold = MovementSystem::CoordinatorHold;
        SimRng rng(31), ref(31);
        MoveOrder o;
        o.units = {1, 2};
        o.destination = cell_center(40, 40);
        sys.move(o, rng, 100);
        CHECK(sys.coordinator_hold(1) == Hold::NoFormation && sys.coordinator_hold(3) == Hold::None);
        CHECK(sys.coordinator_hold(99) == Hold::None);
        CHECK(!sys.split_from_formation(1, rng) && rng.draws() == 0);  // waiting for its composition
        sys.coordinator_update(100, 100, rng);
        ref.range_int(1, 30);  // the order's formation
        CHECK(sys.coordinator_hold(1) == Hold::Formation && sys.view(1).has_goal);
        CHECK(sys.split_from_formation(1, rng));
        ref.range_int(1, 30);  // the split's formation
        CHECK(rng.state() == ref.state() && rng.draws() == ref.draws());
        CHECK(sys.view(1).has_goal && sys.has_coordinator(1) && sys.coordinator_hold(1) == Hold::NoFormation);
        CHECK(!sys.split_from_formation(1, rng) && !sys.adopt(1, rng) && rng.draws() == ref.draws());
        CHECK(!sys.split_from_formation(3, rng) && sys.adopt(3, rng));  // no formation: the adopt draws
        ref.range_int(1, 30);
        CHECK(sys.coordinator_hold(3) == Hold::NoFormation && !sys.split_from_formation(3, rng));
        CHECK(sys.stop_and_leave(2) && !sys.view(2).has_goal && !sys.has_coordinator(2) && !sys.stop_and_leave(99));
        CHECK(sys.stop_and_leave(3) && !sys.has_coordinator(3));
        CHECK(rng.state() == ref.state() && rng.draws() == ref.draws());
    }
    // Formation jiggle (§3.5 step 6): 2 synced draws per moving member per frame, offset clamped to MaxJiggleDistance;
    // members without FormationRaggedness draw nothing.
    {
        MovementSystem sys{MovementConfig{}};
        PassabilityGrid g;
        g.init(80, 40);
        sys.set_grid(std::move(g));
        UnitDesc a = land_unit(1, cell_center(5, 18), 0, 1.0f, 6.0f, kUccInfantry);
        a.formation_raggedness = 2.5f;
        a.max_jiggle_distance = 3.0f;
        UnitDesc b = land_unit(2, cell_center(5, 21), 0, 1.0f, 6.0f, kUccInfantry);  // no raggedness
        CHECK(sys.add_unit(a) && sys.add_unit(b));
        SimRng rng(9);
        MoveOrder o;
        o.units = {1, 2};
        o.destination = cell_center(70, 20);
        sys.move(o, rng, 0);
        sys.coordinator_update(0, 0, rng);  // the composition's draws before the jiggle count
        const uint64_t after_move = rng.draws();
        uint32_t moving_frames = 0;
        float max_off = 0.0f;
        bool ground = true;
        for (uint32_t f = 0; f < 3000; ++f) {
            const bool was_moving = sys.view(1).has_goal && sys.view(1).speed > 0.0f && f >= sys.view(1).start_frame;
            sys.tick(f, rng, serial_for);
            if (was_moving) ++moving_frames;
            max_off = std::max({max_off, std::fabs(sys.view(1).jiggle.x), std::fabs(sys.view(1).jiggle.y)});
            if (!sys.grid().passable_world(sys.view(1).pos, sys.mask_of(1))) ground = false;
            if (!sys.view(1).has_goal && !sys.view(2).has_goal) break;
        }
        std::printf("jiggle: %u moving frames, %llu draws, max offset %.3f\n", moving_frames,
                    static_cast<unsigned long long>(rng.draws() - after_move), static_cast<double>(max_off));
        CHECK(moving_frames > 50 && rng.draws() - after_move == 2ull * moving_frames);
        CHECK(max_off > 0.0f && max_off <= 3.0f);
        CHECK(ground && sys.view(1).arrived && sys.view(2).arrived);
        CHECK(sys.view(2).jiggle == (V2{0.0f, 0.0f}));
    }
    // Side-error steering (§4.4; the lane term of MOVEMENT §5.4.1 "How Walk combines" item 2): a member 12 units
    // off its segment converges back; without it the unit walks along its facing, parallel to the segment (the wanted yaw
    // is the segment direction, MOVEMENT §3.5.2 C.7).
    {
        LocomotorParams p;
        p.max_speed = 2.0f;
        p.turn_rate = 30.0f;
        p.mask = kPassClear;
        LandMotion m;
        m.pos = {0.0f, 12.0f};
        m.path = {{0.0f, 0.0f}, {400.0f, 0.0f}};
        m.next = 1;
        LandMotion plain = m;
        WalkExtras x;
        x.lane = true;
        float e_prev = 12.0f;
        bool monotone = true;
        for (int i = 0; i < 60; ++i) {
            walk_step(m, p, 3.0e38f, nullptr, &x);
            walk_step(plain, p, 3.0e38f, nullptr);
            if (!(m.pos.y <= e_prev + 1e-4f)) monotone = false;
            e_prev = m.pos.y;
        }
        CHECK(monotone && m.pos.y < plain.pos.y && m.pos.y >= 0.0f);
        // Inside the dead band (|error| <= 0.1) nothing changes.
        LandMotion band = plain;
        band.pos = {100.0f, 0.05f};
        LandMotion band2 = band;
        walk_step(band, p, 3.0e38f, nullptr, &x);
        walk_step(band2, p, 3.0e38f, nullptr);
        CHECK(band.pos == band2.pos);
    }
    // Crush (§5.5): a moving SQUASH unit crushes hostile squashable movers it overlaps (players ascending, ids
    // ascending); friendly or non-squashable units are left alone; supercrusher-only victims need a supercrusher.
    {
        MovementSystem sys{MovementConfig{}};
        PassabilityGrid g;
        g.init(80, 40);
        sys.set_grid(std::move(g));
        // (MOVEMENT 5.4.5 item 4: a victim whose faction scatters from crushers is pushed out of the way on a
        // crush-flee path; these victims belong to one that does not - FoC: the Empire - so the crusher drives over them)
        sys.set_scatters_fn([](int32_t) { return false; });
        UnitDesc atat = land_unit(1, cell_center(5, 20), 11, 1.0f, 30.0f, kUccGiantVehicle);
        atat.crusher = true;
        atat.owner = 0;
        CHECK(sys.add_unit(atat));
        auto inf = [&](ObjectId id, int32_t x, int32_t owner, bool sq, bool sq_super) {
            UnitDesc d = land_unit(id, cell_center(x, 20), 0, 1.0f, 5.0f, kUccInfantry);
            d.owner = owner;
            d.squashable = sq;
            d.squashable_by_supercrusher = sq_super;
            CHECK(sys.add_unit(d));
        };
        inf(10, 20, 1, true, false);   // hostile, squashable -> crushed
        inf(11, 30, 0, true, false);   // friendly -> not crushed
        inf(12, 40, 1, false, false);  // hostile, not squashable -> not crushed
        inf(13, 50, 1, false, true);   // supercrusher-only -> not crushed by a plain crusher
        SimRng rng(3);
        MoveOrder o;
        o.units = {1};
        o.destination = cell_center(70, 20);
        // (an ordinary order: on a forced path, flag 0x20, decision step 2 pushes every blocker aside instead)
        sys.move(o, rng, 0);
        std::vector<CrushEvent> all;
        for (uint32_t f = 0; f < 2000 && sys.view(1).has_goal; ++f) {
            sys.tick(f, rng, serial_for);
            for (const CrushEvent& e : sys.crush_events()) {
                all.push_back(e);
                if (e.victim == 10) {
                    // The victim turned to face away from the crusher.
                    const V2 away = sys.view(10).pos - sys.view(1).pos;
                    CHECK(std::fabs(wrap_deg(sys.view(10).yaw - heading_deg(away))) < 1e-3f);
                }
                sys.remove_unit(e.victim);  // the host kills it (1,000,000 damage)
            }
        }
        CHECK(all.size() == 1 && all[0].crusher == 1 && all[0].victim == 10);
        CHECK(sys.has_unit(11) && sys.has_unit(12) && sys.has_unit(13));
        // a1j t02 (A1_READINGS §36.4): the friendly trooper on the line was pushed aside, not crushed.
        const V2 p11 = sys.view(11).pos;
        CHECK(std::fabs(p11.y - cell_center(30, 20).y) > 5.0f);
        // Hostility comes from the host (combat relations).
        alamo::test::fake_world(sys).hostile_fn = ([](int32_t, int32_t) { return true; });
        sys.set_owner(1, 5);
        MoveOrder back = o;
        const V2 from = sys.view(1).pos;
        back.destination = from + (p11 - from) * 1.5f;  // straight back over the pushed trooper
        sys.move(back, rng, 3000);
        all.clear();
        for (uint32_t f = 3000; f < 6000 && sys.view(1).has_goal; ++f) {
            sys.tick(f, rng, serial_for);
            for (const CrushEvent& e : sys.crush_events()) {
                all.push_back(e);
                sys.remove_unit(e.victim);
            }
        }
        CHECK(all.size() == 1 && all[0].victim == 11);  // now hostile and squashable
    }
    // Secondary occupants (§1.1 step 3) and Fine_Tune trimming (§1.3).
    {
        PassabilityGrid g;
        g.init(20, 20);
        StateHasher h0;
        g.hash(h0);
        ObstacleFootprint fp = make_footprint({100.0f, 100.0f}, 0.0f, 40.0f, 40.0f, -20.0f, -20.0f, 0.0f, 0.0f, 1.0f, kPassShield);
        CHECK(g.stamp_secondary(7, fp) > 0);
        CHECK((g.effective(5, 5) & kPassShield) != 0 && (g.effective(5, 5) & kPassClear) == 0);
        CHECK(g.passable_cell(5, 5, MovementClassTable{}.mask(0)) && !g.passable_cell(5, 5, MovementClassTable{}.mask(1)));
        CHECK(g.stamp(7, make_footprint({100.0f, 100.0f}, 0.0f, 20.0f, 20.0f, -10.0f, -10.0f, 0.0f, 0.0f, 1.0f, 0)) > 0);
        CHECK((g.effective(5, 5) & (kPassShield | kPassObstacle)) == (kPassShield | kPassObstacle));
        g.unstamp(7);
        CHECK(g.effective(5, 5) == kPassShield);
        CHECK(g.unstamp_secondary(7) && g.effective(5, 5) == kPassClear);
        StateHasher h1;
        g.hash(h1);
        CHECK(h0.digest() == h1.digest());  // unchanged format and state without secondary occupants
        CHECK(g.stamp_secondary_circle(8, {200.0f, 200.0f}, 45.0f, kPassShield) == 21);  // cells within 2.25 cells
        // Fine tune: only samples whose ray hits the mesh (here: x < 100) are stamped.
        ObstacleFootprint ft = make_footprint({100.0f, 300.0f}, 0.0f, 60.0f, 20.0f, -30.0f, -10.0f, 0.0f, 0.0f, 1.0f, 0);
        PassabilityGrid g2;
        g2.init(20, 20);
        const uint32_t full = g2.stamp(1, ft);
        ft.fine_tune = [](V2 xy) { return xy.x < 100.0f; };
        const uint32_t trimmed = g2.stamp(1, ft);
        CHECK(trimmed > 0 && trimmed < full);
        CHECK(g2.effective(6, 15) == kPassClear);  // x = 120: trimmed away
    }
}

static void test_oi_space() {
    // Facing mode (§2.1 ops 10-24): the plan ends exactly on the goal with the goal facing (final arc, densified).
    SpaceOccupancy occ;
    occ.set_box({-3000.0f, -3000.0f}, {3000.0f, 3000.0f});
    MovementConstants k;
    SpaceRequest q;
    q.self = 1;
    q.start = {-1500.0f, 0.0f};
    q.goal = {1500.0f, 200.0f};
    q.speed = 5.0f;
    q.turn_rate = 1.5f;
    q.radius = 50.0f;
    q.hull = 50.0f;
    q.goal_facing = 90.0f;
    SpaceScratch sc;
    SpacePath p;
    CHECK(plan_space_path(occ, k, q, sc, p) && p.ok && !p.fallback);
    const SpaceWaypoint& last = p.wps.back();
    std::printf("facing mode: tries %u, pushes %u, %zu waypoints, final heading %.3f\n", p.tries, p.pushes, p.wps.size(),
                static_cast<double>(last.heading));
    CHECK(p.tries == 1 && last.pos == q.goal && std::fabs(wrap_deg(last.heading - 90.0f)) <= 10.0f);
    bool times = true;
    for (size_t i = 1; i < p.wps.size(); ++i) times = times && p.wps[i].time >= p.wps[i - 1].time;
    CHECK(times);
    // Playback ends on the goal with the waypoint heading; consecutive poses stay close (no jumps).
    V2 prev = q.start;
    float max_step = 0.0f;
    for (float t = 0.0f; t <= last.time + 1.0f; t += 1.0f) {
        const SpacePose s = eval_space_path(p.wps, t);
        max_step = std::max(max_step, distance(prev, s.pos));
        prev = s.pos;
    }
    CHECK(max_step < 2.0f * q.speed && prev == q.goal);
    // Without a facing the plan is the plain one (no facing-mode ops): the goal is reached with any heading.
    q.goal_facing = kNoFacing;
    SpacePath p2;
    CHECK(plan_space_path(occ, k, q, sc, p2) && p2.ok && p2.wps.back().pos == q.goal);
    // Speed-change operators: waypoint speeds are the max or the wait speed only (ops 5 / 6 / 7), and the ship ends at rest.
    bool speeds_ok = true;
    for (const SpaceWaypoint& w : p2.wps) speeds_ok = speeds_ok && (w.speed == q.speed || w.speed == q.speed * k.wait_operator_speed_coefficient || &w == &p2.wps.back());
    CHECK(speeds_ok && p2.wps.back().speed == 0.0f);
}

// ---------------------------------------------------------------- space fighters (legacy docs/re/FIGHTER_FLYING.md §1-§5)
static FighterKin fighter_kin() {
    FighterKin k;  // X-wing-like, space multiplier 1.2 applied where the getters do
    k.turn = 3.6f;
    k.roll = 6.0f;
    k.lift = 4.8f;
    k.bank = 40.0f;
    k.thrust = 1.0f;
    k.min_speed = 3.0f;
    k.max_speed = 4.8f;
    return k;
}

static UnitDesc fighter_desc(ObjectId id, V2 pos, float yaw, int32_t owner) {
    UnitDesc d;
    d.id = id;
    d.pos = pos;
    d.yaw_deg = yaw;
    d.max_speed = 4.0f;
    d.turn_rate = 3.0f;
    d.radius = 8.0f;
    d.space_layer = kLayerFighter;
    d.space_layer_type = 0;
    d.locomotor = LocomotorKind::Fighter;
    d.max_lift = 4.0f;
    d.max_rate_of_roll = 5.0f;
    d.bank_turn_angle = 40.0f;
    d.min_speed = 2.5f;
    d.strafe_distance = 500.0f;
    d.owner = owner;
    return d;
}

static MovementConfig fighter_cfg() {
    MovementConfig cfg;
    cfg.mode = MoveMode::Space;
    return cfg;
}
static void fighter_box(MovementSystem& sys) { sys.space().set_box({-4000.0f, -4000.0f}, {4000.0f, 4000.0f}); }

static void test_fighter_primitives() {
    const FighterKin k = fighter_kin();
    // §1.1 wraps and the angle helpers.
    CHECK(fighter_wrap180(180.0f) == 180.0f && fighter_wrap180(-180.0f) == 180.0f && fighter_wrap180(190.0f) == -170.0f);
    CHECK(fighter_wrap360(360.0f) == 0.0f && fighter_wrap360(-10.0f) == 350.0f);
    CHECK(fighter_sin(1.0e-30f) == 1.0e-30f && fighter_cos(1.0e-30f) == 1.0f);
    CHECK(fighter_vector_angles({}, {0.0f, 5.0f, 0.0f}).pitch == 0.0f && fighter_vector_angles({}, {0.0f, 5.0f, 3.0f}).pitch < 0.0f);
    CHECK(std::fabs(fighter_vector_angles({}, {1.0f, 0.0f, -1.0f}).pitch - 45.0f) < 1e-4f);  // positive = below
    // §3.9 cone: positive RelYaw = left, positive RelPitch = below; the range is 3-D.
    RelAngles rel;
    const FAttitude level{};
    CHECK(fighter_cone({100.0f, 50.0f, 0.0f}, {}, level, 45.0f, 45.0f, 1.0e6f, rel) && rel.yaw > 26.0f && rel.yaw < 27.0f);
    CHECK(!fighter_cone({100.0f, 150.0f, 0.0f}, {}, level, 45.0f, 45.0f, 1.0e6f, rel) && rel.yaw > 56.0f);
    CHECK(!fighter_cone({100.0f, 0.0f, -120.0f}, {}, level, 45.0f, 45.0f, 1.0e6f, rel) && rel.pitch > 50.0f);
    CHECK(!fighter_cone({10.0f, 0.0f, 0.0f}, {}, level, 45.0f, 45.0f, 25.0f, rel));  // 100 > 25: out of range
    FAttitude turned{0.0f, 0.0f, 90.0f};  // facing +y: a point at +y is dead ahead
    CHECK(fighter_cone({0.0f, 100.0f, 0.0f}, {}, turned, 1.0f, 1.0f, 1.0e6f, rel) && std::fabs(rel.yaw) < 1e-3f);
    // §2 step 4 pitch fold: >= 90 (not > 90).
    FAttitude o = fighter_fold_pitch360({10.0f, 90.0f, 30.0f}, 4.0f);
    CHECK(o.roll == 190.0f && o.pitch == 86.0f && o.yaw == 210.0f);
    o = fighter_fold_pitch360({0.0f, 270.0f, 0.0f}, 4.0f);  // -90 folds the other way
    CHECK(o.pitch == 274.0f && o.yaw == 180.0f && o.roll == 180.0f);
    CHECK(fighter_fold_pitch360({0.0f, 89.5f, 0.0f}, 4.0f).pitch == 89.5f);
    // §3.2 yaw with bank: the roll leads, the yaw follows only when banked to the turning side.
    FAttitude yb{};
    float b = k.turn;
    fighter_yaw_bank_step(yb, k, 30.0f, b);
    CHECK(yb.roll == 354.0f && yb.yaw == 3.6f && b == 0.0f);
    FAttitude wrong{20.0f, 0.0f, 0.0f};  // banked right for a left turn: no yaw this frame
    b = k.turn;
    fighter_yaw_bank_step(wrong, k, 30.0f, b);
    CHECK(wrong.yaw == 0.0f && b == 0.0f && wrong.roll == 14.0f);
    // §3.4 speed step: +thrust per frame along the forward.
    FighterBody body;
    b = k.thrust;
    fighter_speed_step(body, 4.8f, b);
    CHECK(body.v.x == 1.0f && body.v.y == 0.0f && body.v.z == 0.0f && b == 0.0f);
    // §3.1 loop rule: a target more than 170 deg behind -> half loop in pitch (nose up for RelPitch <= 0), no yaw.
    FighterBody lb;
    lb.v = {4.8f, 0.0f, 0.0f};
    float tb = k.turn, thb = k.thrust, pb = k.lift;
    fighter_steer_to(lb, k, {-500.0f, 0.0f, 0.0f}, 4.8f, tb, thb, pb, false);
    CHECK(lb.loop && lb.o.yaw == 0.0f && std::fabs(fighter_wrap180(lb.o.pitch) + k.lift) < 1e-4f);
    // The flag keeps the loop going while the target stays behind (|RelYaw| >= 90), up to the fold.
    bool folded = false;
    for (int i = 0; i < 60 && !folded; ++i) {
        lb.o = fighter_fold_pitch360(lb.o, k.lift);
        folded = lb.o.yaw == 180.0f;
        if (folded) break;
        CHECK(lb.loop);
        tb = k.turn, thb = k.thrust, pb = k.lift;
        fighter_steer_to(lb, k, {-500.0f, 0.0f, 0.0f}, 4.8f, tb, thb, pb, false);
        lb.p = f3_add(lb.p, lb.v);
    }
    CHECK(folded);  // the Immelmann reverses the heading (yaw + 180 at the fold)
    // Idle (state 0x1C) never loops; a target at 100 deg turns flat.
    FighterBody ib;
    tb = k.turn, thb = k.thrust, pb = k.lift;
    fighter_steer_to(ib, k, {-500.0f, 0.0f, 0.0f}, 4.8f, tb, thb, pb, true);
    CHECK(!ib.loop);
    FighterBody fb;
    tb = k.turn, thb = k.thrust, pb = k.lift;
    fighter_steer_to(fb, k, {-100.0f, 500.0f, 0.0f}, 4.8f, tb, thb, pb, false);
    CHECK(!fb.loop && fighter_wrap180(fb.o.roll) < 0.0f);  // left turn: rolls negative first
    // Turn radius and the look-ahead (no usable path: one turn radius in a squadron, max(1.1 la, 5) solo).
    CHECK(std::fabs(fighter_turn_radius(3.6f, 4.8f) - 76.3944f) < 1e-3f);
    const F3 la1 = fighter_lookahead({}, 0, {}, {2.0f, 0.0f, 0.0f}, false, 4.8f, 3.6f);
    const F3 la2 = fighter_lookahead({}, 0, {}, {2.0f, 0.0f, 0.0f}, true, 4.8f, 3.6f);
    CHECK(std::fabs(la1.x - 76.3944f) < 1e-2f && std::fabs(la2.x - 5.28f) < 1e-3f);
    // §4.1 pass test: the bisector plane at the corner.
    std::vector<SpaceWaypoint> path(3);
    path[1].pos = {100.0f, 0.0f};
    path[2].pos = {100.0f, 100.0f};
    CHECK(fighter_waypoint_passed(path, 0, {95.0f, 10.0f, 0.0f}) && !fighter_waypoint_passed(path, 0, {50.0f, 0.0f, 0.0f}));
    CHECK(!fighter_waypoint_passed(path, 2, {500.0f, 500.0f, 0.0f}));  // complete: nothing to pass
    // Solo on the second-to-last waypoint: aims exactly at the last one.
    const F3 last = fighter_lookahead(path, 1, {90.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, true, 4.8f, 3.6f);
    CHECK(last.x == 100.0f && last.y == 100.0f);
    // §3.6 station_speed: ahead of the slot -> slower, behind -> faster, within tolerance -> v.
    StationInput si;
    si.v = 4.8f;
    si.lo = 2.4f;
    si.hi = 7.2f;
    si.leader_v = {4.8f, 0.0f, 0.0f};
    si.slot_self = {-30.0f, 0.0f, 0.0f};
    si.speed = 4.8f;
    si.error = 100.0f;
    si.p = {10.0f, 0.0f, 0.0f};  // 40 ahead of its slot
    CHECK(fighter_station_speed(si) < 4.8f);
    si.p = {-80.0f, 0.0f, 0.0f};  // 50 behind
    CHECK(fighter_station_speed(si) > 4.8f);
    si.error = 10.0f;  // the formation is within tolerance
    CHECK(fighter_station_speed(si) == 4.8f);
    // §4.2 leader orbit aim: 60 units out, 10 / r radians ahead.
    F3 d{};
    const float v = fighter_squad_idle({60.0f, 0.0f, 0.0f}, {60.0f, 0.0f, 0.0f}, d, true, 3.0f);
    CHECK(v == 0.5f && std::fabs(f3_length(d) - 60.0f) < 1e-3f && d.y > 0.0f);
}

static void test_fighter_grids() {
    const FighterAlliedFn allied = [](int32_t a, int32_t b) { return a == b; };
    FighterCellGrids g;
    g.build({-1000.0f, -1000.0f}, {1000.0f, 1000.0f});
    CHECK(g.dogfight.nx() == 5 && g.dogfight.ny() == 5 && g.parking.nx() == 16 && g.parking.ny() == 16);
    // Staggered centres: odd rows shift by half a cell.
    const F3 c00 = g.dogfight.centre({0, 0}, 7.0f), c01 = g.dogfight.centre({0, 1}, 7.0f);
    CHECK(c00.x == -800.0f && c00.y == -800.0f && c00.z == 7.0f && c01.x == -600.0f && c01.y == -400.0f);
    CHECK((g.dogfight.home({-610.0f, -390.0f, 0.0f}) == FighterCell{0, 1}));  // x - size / 2 on odd rows
    CHECK((g.dogfight.home({-5000.0f, 5000.0f, 0.0f}) == FighterCell{0, 4}));  // clamped
    // Join order, leave, duplicates refused.
    FighterCell s5, s3, s9;
    CHECK(g.dogfight.join(5, 0, {2, 2}, s5, allied) && g.dogfight.join(3, 1, {2, 2}, s3, allied) &&
          g.dogfight.join(9, 0, {2, 2}, s9, allied));
    FighterCell dup = s5;
    CHECK(!g.dogfight.join(5, 0, {2, 2}, dup, allied));
    auto ids = [&](FighterCell c) {
        std::vector<ObjectId> r;
        for (const auto& e : g.dogfight.entries(c)) r.push_back(e.id);
        return r;
    };
    CHECK((ids({2, 2}) == std::vector<ObjectId>{5, 3, 9}));
    g.dogfight.leave(3, s3);
    CHECK(!s3.valid() && (ids({2, 2}) == std::vector<ObjectId>{5, 9}));
    CHECK(g.dogfight.join(3, 1, {2, 2}, s3, allied) && (ids({2, 2}) == std::vector<ObjectId>{5, 9, 3}));
    // Dogfight lookup snaps to an occupied neighbour (key 0).
    FighterCell none;
    const F3 near32 = f3_add(g.dogfight.centre({3, 2}, 0.0f), F3{100.0f, 0.0f, 0.0f});
    CHECK((g.dogfight.lookup(77, 0, near32, 0.0f, none, false, allied).cell == FighterCell{2, 2}) && !none.valid());
    // Parking: capacity 1, one squadron per cell; a second registration takes a neighbour and sets D.
    FighterCell pa, pb, pc;
    const F3 ref = g.parking.centre({8, 8}, 0.0f);
    const FighterCellGrid::Lookup la = g.parking.lookup(100, 0, ref, 0.0f, pa, true, allied);
    CHECK((la.cell == FighterCell{8, 8}) && la.set_dest && (pa == FighterCell{8, 8}));
    FighterCell tmp;
    CHECK(!g.parking.join(101, 0, {8, 8}, tmp, allied) && !g.parking.join(102, 1, {8, 8}, tmp, allied));
    const FighterCellGrid::Lookup lb = g.parking.lookup(101, 0, ref, 0.0f, pb, true, allied);
    CHECK(lb.cell.valid() && !(lb.cell == FighterCell{8, 8}) && std::abs(lb.cell.i - 8) <= 1 && std::abs(lb.cell.j - 8) <= 1 &&
          lb.set_dest && pb == lb.cell);
    // Already assigned: the stored cell is returned (D rewritten), nothing joins twice.
    const FighterCellGrid::Lookup again = g.parking.lookup(100, 0, {0.0f, 0.0f, 0.0f}, 0.0f, pa, true, allied);
    CHECK((again.cell == FighterCell{8, 8}) && again.set_dest && g.parking.entries({8, 8}).size() == 1);
    // A hostile neighbour's cell is not a candidate either.
    const FighterCellGrid::Lookup lc = g.parking.lookup(102, 1, ref, 0.0f, pc, true, allied);
    CHECK(lc.cell.valid() && !(lc.cell == pa) && !(lc.cell == pb));
    StateHasher h1, h2;
    g.hash(h1);
    g.parking.leave(102, pc);
    g.hash(h2);
    CHECK(h1.digest() != h2.digest());
}

// A solo fighter flies a planned path reactively (no Hermite playback) and idles past its destination.
static void test_fighter_moving() {
    MovementSystem sys(fighter_cfg());
    fighter_box(sys);
    CHECK(sys.add_unit(fighter_desc(1, {-2000.0f, 0.0f}, 0.0f, 0)));
    CHECK(sys.view(1).loco_state == LocoState::FighterIdle);
    SimRng rng(5);
    MoveOrder o;
    o.units = {1};
    o.destination = {2000.0f, 800.0f};
    sys.move(o, rng, 0);
    CHECK(sys.view(1).loco_state == LocoState::FighterMoving);
    uint32_t f = 0;
    bool hermite_free = true, speed_ok = true, att_ok = true;
    float min_roll = 0.0f;
    for (; f < 3000; ++f) {
        sys.tick(f, rng);
        const UnitView v = sys.view(1);
        speed_ok = speed_ok && v.speed <= 4.8f + 1e-4f;
        float ar = 1.0f, ap = 1.0f;  // the render attitude = the view's roll / pitch
        att_ok = att_ok && sys.attitude(1, ar, ap) && ar == v.roll && ap == v.pitch;
        min_roll = std::min(min_roll, ar);
        if (f == 1) {
            const auto wps = sys.space_path(1);
            hermite_free = !wps.empty() && distance(v.pos, eval_space_path(wps, 2.0f).pos) > 0.01f;
        }
        if (v.loco_state == LocoState::FighterIdle) break;
    }
    const UnitView v = sys.view(1);
    const FighterState* fs = sys.fighter_state(1);
    std::printf("fighter moving: idle at frame %u, %.1f from the destination\n", f, static_cast<double>(distance(v.pos, o.destination)));
    CHECK(v.arrived && !v.has_goal && v.loco_state == LocoState::FighterIdle && distance(v.pos, o.destination) < 60.0f);
    CHECK(hermite_free && speed_ok && fs && fs->dest.x == o.destination.x);
    CHECK(att_ok && min_roll < 0.0f);  // the left turn toward +y banks negative (FIGHTER_FLYING §3.2)
    float ur = 1.0f, up = 1.0f;
    CHECK(!sys.attitude(99, ur, up) && ur == 0.0f && up == 0.0f);
    for (uint32_t g = 1; g <= 30; ++g) sys.tick(f + g, rng);  // solo idle: brakes by Max_Thrust (SpaceIdleMovementSpeed 0)
    CHECK(sys.view(1).speed == 0.0f && std::fabs(sys.view(1).pitch) < 1e-3f);
}

static std::vector<ObjectId> fighter_squad(MovementSystem& sys, ObjectId container, ObjectId first, V2 at, float yaw, int32_t owner,
                                           uint32_t n) {
    FighterSquadDesc sq;
    sq.id = container;
    for (uint32_t i = 0; i < n; ++i) {
        const ObjectId id = first + static_cast<ObjectId>(i);
        const float side = (i % 2 ? 1.0f : -1.0f) * static_cast<float>((i + 1) / 2) * 30.0f;
        CHECK(sys.add_unit(fighter_desc(id, {at.x - std::fabs(side), at.y + side}, yaw, owner)));
        sq.members.push_back(id);
        sq.slots.push_back({-std::fabs(side), side, 0.0f});
    }
    CHECK(sys.set_fighter_squad(sq));
    return sq.members;
}

// #88 (TRL2_A_RE_ANSWERS Q4.2 [H]): the space retreat start turn (locomotor vf +0x218) on fighters. FIGHTER_LOCOMOTOR
// 0x5cb490 stores the heading as the Dead_Stop orientation (roll 0, pitch 0, yaw in [0, 360)) only in state 0x1F and
// otherwise does nothing; TEAM_LOCOMOTOR forwards the call to every member.
static void test_fighter_retreat_turn() {
    MovementSystem sys(fighter_cfg());
    fighter_box(sys);
    (void)fighter_squad(sys, 600, 1, {-800.0f, 0.0f}, 0.0f, 0, 3);
    CHECK(sys.add_unit(fighter_desc(30, {500.0f, 500.0f}, 45.0f, 0)));
    SimRng rng(88);
    for (uint32_t f = 0; f < 5; ++f) sys.tick(f, rng);
    // a solo fighter that is not in Dead_Stop: nothing (its stored orientation and state stay)
    const FAttitude s30 = sys.fighter_state(30)->stored;
    const LocoState l30 = sys.view(30).loco_state;
    CHECK(!sys.turn_in_place(30, 120.0f, 5));
    CHECK(sys.fighter_state(30)->stored.yaw == s30.yaw && sys.view(30).loco_state == l30);
    // in Dead_Stop: the heading (-90 -> 270) is its stored orientation, roll and pitch 0
    CHECK(sys.fighter_dead_stop(30));
    CHECK(sys.turn_in_place(30, -90.0f, 5));
    const FAttitude& a = sys.fighter_state(30)->stored;
    CHECK(a.yaw == 270.0f && a.pitch == 0.0f && a.roll == 0.0f && sys.view(30).loco_state == LocoState::FighterDeadStop);
    // the squadron: members 1 and 2 in Dead_Stop take 45, member 3 (not) keeps its own
    CHECK(sys.fighter_dead_stop(1) && sys.fighter_dead_stop(2));
    const FAttitude s3 = sys.fighter_state(3)->stored;
    CHECK(sys.turn_in_place(600, 45.0f, 5));
    CHECK(sys.fighter_state(1)->stored.yaw == 45.0f && sys.fighter_state(2)->stored.yaw == 45.0f &&
          sys.fighter_state(3)->stored.yaw == s3.yaw);
    // ... and Dead_Stop turns them toward it over the next frames (FIGHTER_FLYING §4.6: settled -> yaw steps to stored)
    const float y0 = sys.view(30).yaw;
    for (uint32_t f = 5; f < 40; ++f) sys.tick(f, rng);
    std::printf("fighter retreat turn: solo fighter yaw %.1f -> %.1f (stored 270)\n", static_cast<double>(y0),
                static_cast<double>(sys.view(30).yaw));
    CHECK(std::fabs(fighter_wrap180(sys.view(30).yaw - 270.0f)) < std::fabs(fighter_wrap180(y0 - 270.0f)));
}

// #1419 (MOVEMENT §4.6.4): the formation places a squadron once. Its fighters fly their own offsets en route.
static void test_squadron_move_slot() {
    MovementSystem sys(fighter_cfg());
    fighter_box(sys);
    MoveOrder o;
    const auto first = fighter_squad(sys, 500, 1, {-1800.0f, 100.0f}, 0.0f, 0, 3);
    const auto second = fighter_squad(sys, 600, 4, {-1800.0f, -100.0f}, 0.0f, 0, 3);
    o.units = first;
    o.units.insert(o.units.end(), second.begin(), second.end());
    o.destination = {1800.0f, 0.0f};
    SimRng rng(1);
    sys.move(o, rng, 100);
    for (uint32_t f = 101; f <= 120; ++f) sys.tick(f, rng);
    const auto a = sys.space_path_end(first.front()), b = sys.space_path_end(second.front());
    CHECK(a && b && a != b);
    for (ObjectId id : first) CHECK(sys.view(id).has_goal && sys.space_path_end(id) == a);
    for (ObjectId id : second) CHECK(sys.view(id).has_goal && sys.space_path_end(id) == b);
}

// §4.2 squadron idle: one parking cell, the leader orbits its centre at radius ~60, members hold their slots.
static void test_fighter_orbit() {
    MovementSystem sys(fighter_cfg());
    fighter_box(sys);
    const std::vector<ObjectId> m = fighter_squad(sys, 500, 1, {100.0f, 100.0f}, 0.0f, 0, 3);
    SimRng rng(1);
    sys.tick(0, rng);  // builds the grids
    sys.stop(m);
    const FighterSquad* sq = sys.fighter_squad(500);
    CHECK(sq && sq->park.valid());
    const F3 d = sys.fighter_state(1)->dest;
    CHECK(d == sq->dest && sys.fighter_state(2)->dest == d && sys.fighter_state(3)->dest == d);
    CHECK(sys.fighter_grids().parking.entries(sq->park).size() == 1);
    float rmin = 1e9f, rmax = 0.0f, member_max = 0.0f;
    for (uint32_t f = 1; f < 3000; ++f) {
        sys.tick(f, rng);
        if (f < 1500) continue;
        const UnitView l = sys.view(1);
        const float r = std::sqrt((l.pos.x - d.x) * (l.pos.x - d.x) + (l.pos.y - d.y) * (l.pos.y - d.y));
        rmin = std::min(rmin, r);
        rmax = std::max(rmax, r);
        for (ObjectId id : {ObjectId{2}, ObjectId{3}}) member_max = std::max(member_max, distance(sys.view(id).pos, l.pos));
    }
    std::printf("fighter orbit: leader radius %.1f..%.1f, members within %.1f of the leader\n", static_cast<double>(rmin),
                static_cast<double>(rmax), static_cast<double>(member_max));
    CHECK(rmin > 50.0f && rmax < 70.0f && member_max < 120.0f);
    CHECK(sys.view(1).loco_state == LocoState::FighterIdle && sys.view(1).speed < 0.6f);
}

// §4.4 attack run on a ship: approach, firing pass inside the strafe circle, break-off, re-attack.
static void test_fighter_attack_run() {
    MovementSystem sys(fighter_cfg());
    fighter_box(sys);
    UnitDesc ship;
    ship.id = 50;
    ship.radius = 100.0f;
    ship.max_speed = 0.0f;
    ship.owner = 1;
    CHECK(sys.add_unit(ship));
    CHECK(sys.add_unit(fighter_desc(1, {-2500.0f, 300.0f}, 0.0f, 0)));
    FighterTarget t;
    t.id = 50;
    CHECK(sys.set_fighter_target(1, t));
    SimRng rng(2);
    std::vector<FighterPhase> seq;
    uint32_t passes = 0;
    bool pass_inside = true, z_ok = true;
    for (uint32_t f = 0; f < 4000; ++f) {
        sys.tick(f, rng);
        const UnitView v = sys.view(1);
        if (seq.empty() || seq.back() != v.fighter_phase) {
            seq.push_back(v.fighter_phase);
            if (v.fighter_phase == FighterPhase::Pass) ++passes;
        }
        if (v.fighter_phase == FighterPhase::Pass || v.fighter_phase == FighterPhase::BreakOff)
            pass_inside = pass_inside && length(v.pos) <= 600.0f + 5.0f;
        z_ok = z_ok && std::fabs(v.z) < 600.0f;
    }
    // The cycle: ... Approach -> Pass -> BreakOff -> Approach -> Pass ...
    bool cycle = false;
    for (size_t i = 0; i + 3 < seq.size(); ++i)
        cycle = cycle || (seq[i] == FighterPhase::Approach && seq[i + 1] == FighterPhase::Pass &&
                          seq[i + 2] == FighterPhase::BreakOff && seq[i + 3] == FighterPhase::Approach);
    std::printf("fighter attack run: %zu phase changes, %u firing passes\n", seq.size(), passes);
    CHECK(sys.view(1).loco_state == LocoState::FighterDirectedCombat && cycle && passes >= 3 && pass_inside && z_ok);
    // The target dies: no target -> idle (solo: D = P + V).
    t.dying = true;
    CHECK(sys.set_fighter_target(1, t));
    sys.tick(4000, rng);
    CHECK(sys.view(1).loco_state == LocoState::FighterIdle);
}

// §4.5 dogfight: cell travel, provocation, the 300-frame mutual lock and the chase.
static void test_fighter_dogfight() {
    MovementSystem sys(fighter_cfg());
    fighter_box(sys);
    fighter_squad(sys, 600, 1, {-200.0f, 0.0f}, 0.0f, 0, 2);
    fighter_squad(sys, 700, 11, {200.0f, 0.0f}, 180.0f, 1, 2);
    FighterTarget ta, tb;
    ta.id = 700;
    tb.id = 600;
    CHECK(sys.set_fighter_target(600, ta) && sys.set_fighter_target(700, tb));
    SimRng rng(3);
    uint32_t lock_frame = 0, f = 0;
    ObjectId locker = -1, victim = -1;
    for (; f < 600 && locker < 0; ++f) {
        sys.tick(f, rng);
        for (ObjectId id : {ObjectId{1}, ObjectId{2}, ObjectId{11}, ObjectId{12}}) {
            const FighterState* fs = sys.fighter_state(id);
            if (fs->lock >= 0 && fs->lock_start == f) {
                locker = id;
                victim = fs->lock;
                lock_frame = f;
                break;
            }
        }
    }
    CHECK(locker >= 0);
    if (locker < 0) return;
    // Both squadrons travelled to one dogfight cell (A wrote B's cell, B joined it, then A joined at the fight).
    const FighterSquad* a = sys.fighter_squad(600);
    const FighterSquad* b = sys.fighter_squad(700);
    CHECK(a->dog.valid() && a->dog == b->dog && sys.fighter_grids().dogfight.entries(a->dog).size() == 2);
    bool held = true, victim_free = true, chased = false;
    for (f = lock_frame + 1; f < lock_frame + kFighterLockFrames; ++f) {
        sys.tick(f, rng);
        const FighterState* fa = sys.fighter_state(locker);
        const FighterState* fb = sys.fighter_state(victim);
        held = held && fa->lock == victim && fa->lock_start == lock_frame && fa->lock_frames == 300;
        victim_free = victim_free && fb->lock == -1 && fb->lock_start == lock_frame;
        chased = chased || sys.view(locker).fighter_phase == FighterPhase::Chase;
    }
    const FighterState* fa = sys.fighter_state(locker);
    std::printf("fighter dogfight: %d locked %d at frame %u (held %d, victim free %d)\n", locker, victim, lock_frame,
                held ? 1 : 0, victim_free ? 1 : 0);
    CHECK(held && victim_free && chased && fa->lock_start + fa->lock_frames == lock_frame + 300);
    // Provocation: B switches to a non-team target while still in the cell; A (lower ids, served first) orders B back.
    FighterTarget pt;
    pt.point = true;
    pt.pos = {0.0f, 3000.0f, 0.0f};
    CHECK(sys.set_fighter_target(700, pt));
    sys.tick(f++, rng);
    bool provoked = false;
    for (const FighterEvent& e : sys.fighter_events()) provoked = provoked || (e.kind == FighterEvent::Provoke && e.who == 700 && e.target == 600);
    CHECK(provoked && sys.fighter_squad(700)->target.id == 600);
    // Retarget: A (served first) loses its target inside the cell and takes the first hostile entry in join order (B).
    CHECK(sys.set_fighter_target(600, FighterTarget{}));
    sys.tick(f++, rng);
    bool retargeted = false;
    for (const FighterEvent& e : sys.fighter_events()) retargeted = retargeted || (e.kind == FighterEvent::Retarget && e.who == 600 && e.target == 700);
    CHECK(retargeted && sys.fighter_squad(600)->target.id == 700 && sys.view(1).loco_state == LocoState::FighterDirectedCombat);
    // Removing a squadron: the attacker's target becomes dying -> it retargets or idles.
    CHECK(sys.remove_fighter_squad(700) && sys.fighter_squad(600)->target.dying);
    sys.tick(f++, rng);
    CHECK(sys.view(1).loco_state == LocoState::FighterIdle && sys.fighter_grids().dogfight.entries(a->dog).empty());
}

static CrcLog fighter_crc_run(const ParallelFor& pf) {
    MovementSystem sys(fighter_cfg());
    fighter_box(sys);
    sys.space().add_static(-1, {0.0f, 1500.0f}, 300.0f, kSpaceStatic | kSpaceAsteroid);
    fighter_squad(sys, 600, 1, {-800.0f, 0.0f}, 0.0f, 0, 3);
    fighter_squad(sys, 700, 11, {800.0f, 0.0f}, 180.0f, 1, 3);
    UnitDesc ship;
    ship.id = 50;
    ship.pos = {0.0f, -1500.0f};
    ship.radius = 120.0f;
    ship.max_speed = 2.0f;
    ship.turn_rate = 1.0f;
    ship.owner = 1;
    CHECK(sys.add_unit(ship));
    CHECK(sys.add_unit(fighter_desc(30, {-2500.0f, -2500.0f}, 45.0f, 0)));
    CHECK(sys.add_unit(fighter_desc(31, {2500.0f, 2500.0f}, 225.0f, 1)));
    CrcRegistry reg;
    sys.register_crc(reg, "movement");
    CrcLog log;
    log.systems = reg.names();
    SimRng rng(17);
    FighterTarget t;
    t.id = 700;
    sys.set_fighter_target(600, t);
    t.id = 50;
    sys.set_fighter_target(30, t);
    MoveOrder o;
    o.units = {31};
    o.destination = {-2000.0f, 1500.0f};
    sys.move(o, rng, 0);
    MoveOrder os;
    os.units = {50};
    os.destination = {1500.0f, -1500.0f};
    sys.move(os, rng, 0);
    for (uint32_t f = 0; f < 900; ++f) {
        if (f == 450) {
            const ObjectId stop[] = {11, 12, 13};
            sys.stop(stop);
            sys.fighter_dead_stop(31);
        }
        sys.tick(f, rng, pf);
        log.records.push_back(reg.capture(f));
    }
    return log;
}

// Golden digest of the fighter scenario (FIGHTER_FLYING 2026-10-29); written by MSVC. the
// fighter 31's move now builds a fighter formation, hashed with the fighters ("FFOR"); without that section the digest is
// still the 2026-10-29 value 0x5a7df50c208f33b1 (the motion is unchanged).
// cu8j t01 (2026-11-08): the fighter formations compose at the next coordinator update (one draw each, first check at
// creation + 30 + r) and the hash gains the pending composition / adopt state.
// #2185: retail's planner operators. #2217: a track's hull is hashed as two numbers.
// #1419: the opposing squadrons turn their slots with the frame-start leader, including in the orbit after tick 450.
static constexpr uint64_t kGoldenFighter = 0xbdd6bebf84b1ee6dull;

static void test_fighter_determinism() {
    const unsigned hw = std::max(2u, std::thread::hardware_concurrency());
    const CrcLog f1 = fighter_crc_run(serial_for);
    const CrcLog f4 = fighter_crc_run(make_thread_pf(4));
    const CrcLog fn = fighter_crc_run(make_thread_pf(hw));
    CHECK(!f1.records.empty() && !first_divergence(f1, f4).diverged && !first_divergence(f1, fn).diverged);
    const uint64_t g = f1.records.back().combined;
    std::printf("fighter determinism: %zu ticks final %016llx (1/4/%u threads identical)\n", f1.records.size(),
                static_cast<unsigned long long>(g), hw);
    if (kGoldenFighter != 0) CHECK(g == kGoldenFighter);
}

// ---------------------------------------------------------------- determinism
static CrcLog land_crc_run(const ParallelFor& pf) {
    MovementSystem sys{MovementConfig{}};
    build_land_scenario(sys, 36);
    CrcRegistry reg;
    sys.register_crc(reg, "movement");
    const auto dump = reg.dump_system("movement");
    CHECK(dump.digest == reg.hash_system(0));
    CHECK(dump.text().find("position.x=140") != std::string::npos);
    CrcLog log;
    log.systems = reg.names();
    SimRng rng(4321);
    MoveOrder o;
    o.units = sys.unit_ids();
    o.destination = cell_center(75, 80);
    o.flags = kMoveFlagQueue;
    sys.move(o, rng, 0);
    bool ground = true;
    run_land(sys, 0, 700, rng, pf, ground, &log, &reg);
    MoveOrder back;
    back.units = sys.unit_ids();
    back.destination = cell_center(12, 12);
    sys.move(back, rng, 700);
    run_land(sys, 700, 700, rng, pf, ground, &log, &reg);
    return log;
}

static CrcLog space_crc_run(const ParallelFor& pf) {
    MovementConfig cfg;
    cfg.mode = MoveMode::Space;
    MovementSystem sys(cfg);
    build_space_scenario(sys, 12);
    CrcRegistry reg;
    sys.register_crc(reg, "movement");
    CrcLog log;
    log.systems = reg.names();
    SimRng rng(9);
    MoveOrder o;
    o.units = sys.unit_ids();
    o.destination = {3800.0f, 3600.0f};
    sys.move(o, rng, 0);
    run_space(sys, 0, 1500, rng, pf, &log, &reg);
    return log;
}

// Golden digests of the final record (written by MSVC). OI tactical (2026-10-28): land moved
// (PathFrameDelay stagger draws on the plain return move, hash adds jiggle / formation flag / crush events), space moved
// (hash format; ops 5 / 6 and the doc's re-expansion list). S7 collision layer (2026-10-29): land moved (persistent
// collision objects hashed, priority-ordered resolution; units act on their own check frames); space unchanged.
// cu8i t02 (2026-11-08): land moved (the return move's formations draw the FormationClass ctor int(1, 30) and start at
// now + acc + r - 30, not before now); space unchanged.
// cu8j t01 (2026-11-08): both moved: the hash gains the units' pending composition / adopt state, the compositions (and
// their draws) come at the next coordinator update, land orders before frame 61 plan at 61, space ships draw per formation.
// s78n t20 F5 (2026-11-10): moved (checked orders take no cell snap; the exact single-member goal is hashed).
// s78n t20 batch A (2026-11-10): moved (the path stack top, the destination check, Path Around, the early-arrival cut,
// StoppedVsStopped; MOVEMENT 1.5.1 / 4.3.1 / 5.4.3 - 5.4.5). s78n t20 batch 2 item 2.1 (2026-11-10): moved - the return
// move's 11 formations fail all 41 passes of the destination check and now take its forced pass (MOVEMENT 4.3.1 item 3)
// instead of keeping the ordered point.
// s78n t20 batch 1 item 1.4 (2026-11-10): moved (the early-arrival cut 0x54e780 on the path stack top, MOVEMENT 5.4.4
// item 5); merged with batch 2.
// s78n t23 (2026-11-10): land moved (MovingVsMoving chooser and states for every pair, MOVEMENT 5.4.2 / 5.4.6; the
// finished records leave the speed fold).
// s78n t23 review fix 1: the re-decide stamp by role (MOVEMENT 5.4.1 "The stamp in full" items 2 - 3).
// s78n t23 review fix 2: a re-decided record waits (case 0 in its stamped frame; a set-up decision under quota).
// s78n t23 follow-ups (MOVEMENT 5.4.2 / 5.4.6 "State 2 service", RE 2): MovingVsMoving answers start at 0; case 6 resets
// before its chooser re-run.
// s78n t24 (MOVEMENT §5.4.7): TerrainCollision replaces the blocked-frames re-plan; the rejoin generator scans the whole
// path (11 accepted goals); MovingVsMoving answers follow the role slots.
// s78n t26.2 (MOVEMENT §3.5.2 A / B): the speed controller (End Move T = a, 0x15 restarts), the start turn in place.
// s78n t26 closing review (FIGHTER_FLYING §7.5 item 4): formation mates side-step by their footprint overlap.
static constexpr uint64_t kGoldenLand = 0x115781e4407dc80full;  // #334: playable-box edge cells are Obstacle; #282 (MSVC): a 0x15 restart ends its frame; mov2 t01 / t03 / t08 / t09 and review fixes: formation path copies, 3-D recruitment, rejoin tracker, squad re-order at speed; tracker snapshot before the walk; mov1: Starved count, tie-break extent, terrain corners, +0x28c, overtake rank, step 10, SvS kept, tick order; sp6: tree-hash layout (movement / combat / objects hashes); bkm1: lane fallback / stop point, shield-free class, recruitment, stored z, secondary facing; s78p: formation path and lanes; s78n t26 review round 2 (mixed formations, range rank); closing review; t26.4 the move step C; t26.3 the corner pass
static constexpr uint64_t kGoldenSpace = 0xf80441abf55bda72ull;  // #2620: ships look for a free place again when they plan; #2185 / #2217: retail's planner operators, group placement, starts and pace, the budget per tick, a track's hull hashed as two numbers

static void test_determinism() {
    const unsigned hw = std::max(2u, std::thread::hardware_concurrency());
    const CrcLog l1 = land_crc_run(serial_for);
    const CrcLog l4 = land_crc_run(make_thread_pf(4));
    const CrcLog ln = land_crc_run(make_thread_pf(hw));
    CHECK(!l1.records.empty());
    CHECK(!first_divergence(l1, l4).diverged && !first_divergence(l1, ln).diverged);
    const CrcLog s1 = space_crc_run(serial_for);
    const CrcLog s4 = space_crc_run(make_thread_pf(4));
    const CrcLog sn = space_crc_run(make_thread_pf(hw));
    CHECK(!s1.records.empty());
    CHECK(!first_divergence(s1, s4).diverged && !first_divergence(s1, sn).diverged);
    const uint64_t gl = l1.records.back().combined, gs = s1.records.back().combined;
    std::printf("determinism: land %zu ticks final %016llx, space %zu ticks final %016llx (1/4/%u threads identical)\n",
                l1.records.size(), static_cast<unsigned long long>(gl), s1.records.size(), static_cast<unsigned long long>(gs), hw);
    if (kGoldenLand != 0) CHECK(gl == kGoldenLand);
    if (kGoldenSpace != 0) CHECK(gs == kGoldenSpace);
}

// ---------------------------------------------------------------- real data
#ifdef MOVEMENT_REAL_DATA
static void test_real_data() {
    const char* root = std::getenv("ALAMO_FOC_DATA");
    if (!root || !*root) {
        std::printf("real data: ALAMO_FOC_DATA not set, skipped\n");
        return;
    }
    vfs::VfsConfig cfg;
    cfg.foc_root = root;
    std::string err;
    auto fs = vfs::Vfs::create(cfg, &err);
    CHECK(fs != nullptr);
    if (!fs) return;
    const auto t0 = std::chrono::steady_clock::now();
    MovementConfig mc;
    {
        std::vector<uint8_t> bytes;
        CHECK(fs->read("Data\\XML\\MovementClassTypeDefs.xml", bytes));
        CHECK(mc.classes.load_xml(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size())));
        const MovementClassTable vanilla;
        for (int32_t c = 0; c < 18; ++c) CHECK(mc.classes.mask(c) == vanilla.mask(c));
    }
    objects::ObjectTypeDatabase raw;
    objects::GameObjectTypes types;
    const bool have_types = raw.load(*fs) && types.build(raw, fs.get());
    CHECK(have_types);
    if (have_types) {  // Uses_Multiple_Locomotors type data (FoC: the jetpack users; Bossk has no secondary)
        const auto desc = [&types](const char* name) { return unit_desc_from_type(types, types.resolve_name(name)); };
        const UnitDesc dt2 = desc("Dark_Trooper_PhaseII"), boba = desc("Boba_Fett"), bossk = desc("Bossk");
        const UnitDesc dt1 = desc("Dark_Trooper_PhaseI");
        CHECK(dt2.uses_multiple_locomotors && dt2.has_secondary_locomotor && dt2.secondary_locomotor == LocomotorKind::Jetpack &&
              dt2.max_speed == 1.0f && dt2.alt_max_speed == 2.5f && dt2.alt_turn_rate == 2.0f && dt2.hover_offset == 70.0f);  // t14: unset turn = 2.0
        CHECK(boba.uses_multiple_locomotors && boba.secondary_locomotor == LocomotorKind::Jetpack && boba.alt_max_speed == 2.5f &&
              boba.alt_turn_rate == 6.0f);
        CHECK(bossk.uses_multiple_locomotors && !bossk.has_secondary_locomotor);
        const UnitDesc dt3 = desc("Dark_Trooper_PhaseIII");  // Alternate 1.8, turn unset -> 2.0 (MOVEMENT §3.1.1)
        CHECK(dt3.has_secondary_locomotor && dt3.alt_max_speed == 1.8f && dt3.alt_turn_rate == 2.0f);
        CHECK(!dt1.uses_multiple_locomotors && !dt1.has_secondary_locomotor);
        CHECK(locomotor_kind_from_type(types, types.resolve_name("Dark_Trooper_PhaseII"), MoveMode::Land) == LocomotorKind::Default);
        // s78n t18 review (MOVEMENT 5.3 "Hover state"): the FoC hover types are the Lancet and the HTT (Hover_Height 80, Walk
        // locomotor: raised from their first move on - no MovingVsStopped record against grounded standing units, no
        // MovingVsMoving record with grounded movers). MAL_Rocket_Vehicle's tag is commented out in
        // UNITS_LAND_UNDERWORLD_MAL.XML (<!--<Hover_Height>3.0</Hover_Height> -->): not read, the MAL does not hover.
        const UnitDesc mal = desc("MAL_Rocket_Vehicle"), lancet = desc("Lancet_Air_Artillery"), htt = desc("Gallofree_HTT_Transport");
        CHECK(mal.hover_height == 0.0f && lancet.hover_height == 80.0f && htt.hover_height == 80.0f);
        for (const char* name : {"MAL_Rocket_Vehicle", "Lancet_Air_Artillery", "Gallofree_HTT_Transport"}) {
            CHECK(types.resolve_name(name) < types.size());
            CHECK(locomotor_kind_from_type(types, types.resolve_name(name), MoveMode::Land) == LocomotorKind::Default);
        }
    }
    const auto maps = fs->list("Data\\Art\\Maps\\*.ted");
    uint32_t land_maps = 0, space_maps = 0, land_units = 0, land_arrived = 0, off_ground = 0, stamped_total = 0, land_stopped = 0;
    uint32_t space_units = 0, space_arrived = 0, space_hits = 0, space_crossings = 0, space_obstacles = 0, plan_fail = 0, plan_invalid = 0, plans = 0;
    uint32_t group_units = 0, group_arrived = 0, space_fallbacks = 0;
    struct NotArrived {
        std::string map;
        ObjectId id = -1;
        std::string kind = "-";
    };
    std::vector<NotArrived> not_arrived;  // bkm2 t02
    uint32_t all_stops = 0, stopped_units = 0;  // terrain stops observed per unit (TerrainStopLog), every map
    for (const std::string& path : maps) {
        std::vector<uint8_t> bytes;
        terrain::MapData map;
        if (!fs->read(path, bytes) || !terrain::parse_ted(bytes, map)) continue;
        if (!map.is_space()) {
            if (map.terrain.width < 8) continue;
            ++land_maps;
            PassabilityGrid g = grid_from_map(map);
            if (have_types) stamped_total += stamp_map_obstacles(g, map, types);
            MovementSystem sys(mc);
            sys.set_grid(std::move(g));
            const PassabilityGrid& grid = sys.grid();
            const RegionMap& rm = sys.regions();
            SimRng r(name_crc(path));
            const int32_t classes[3] = {0, 7, 9};
            ObjectId next_id = 1;
            std::vector<std::pair<ObjectId, V2>> goals;
            LandPathScratch sc;
            for (int32_t cls : classes) {
                const uint32_t mask = mc.classes.mask(cls);
                const int32_t slot = rm.mask_slot(mask);
                for (int k = 0; k < 8; ++k) {
                    int32_t sx = 0, sy = 0, tx = 0, ty = 0;
                    bool found = false;
                    for (int tries = 0; tries < 4000 && !found; ++tries) {
                        sx = r.range_int(0, static_cast<int32_t>(grid.width()) - 2);
                        sy = r.range_int(0, static_cast<int32_t>(grid.height()) - 2);
                        tx = r.range_int(0, static_cast<int32_t>(grid.width()) - 2);
                        ty = r.range_int(0, static_cast<int32_t>(grid.height()) - 2);
                        const int32_t a = rm.component_at(slot, sx, sy), b = rm.component_at(slot, tx, ty);
                        found = a >= 0 && a == b && grid.passable_cell(sx, sy, mask) && grid.passable_cell(tx, ty, mask) &&
                                (std::abs(sx - tx) + std::abs(sy - ty)) > 20;
                    }
                    if (!found) continue;
                    LandPathRequest q;
                    q.start = cell_center(sx, sy);
                    q.goal = cell_center(tx, ty);
                    q.mask = mask;
                    LandPath p;
                    ++plans;
                    if (!find_land_path(grid, rm, q, sc, p)) {
                        ++plan_fail;
                        continue;
                    }
                    if (!path_valid(grid, p.points, mask)) ++plan_invalid;
                    UnitDesc d = land_unit(next_id, q.start, cls, cls == 0 ? 1.0f : 1.6f, cls == 0 ? 6.0f : 16.0f,
                                           cls == 0 ? kUccInfantry : kUccVehicle);
                    sys.add_unit(d);
                    goals.push_back({next_id, q.goal});
                    ++next_id;
                }
            }
            for (const auto& [id, goal] : goals) {
                MoveOrder o;
                o.units = {id};
                o.destination = goal;
                sys.move(o, r, 0);
            }
            bool ground = true;
            SimRng tick_rng(1);
            TerrainStopLog tlog;
            run_land(sys, 0, 12000, tick_rng, serial_for, ground, nullptr, nullptr, &tlog);
            if (!ground) ++off_ground;
            uint32_t arrived = 0;
            for (const auto& [id, goal] : goals) {
                const UnitView v = sys.view(id);
                // Arrived at the goal, or early at a blocked destination (contact + LandDestinationProximity).
                if (v.arrived && distance(v.pos, goal) < 160.0f) {
                    ++arrived;
                    continue;
                }
                // each unit that did not arrive was stopped by its own TerrainCollision record
                const auto it = std::find_if(tlog.stops.begin(), tlog.stops.end(), [&](const TerrainStop& t) { return t.id == id; });
                const std::string m = path.substr(path.find_last_of('\\') + 1);
                const std::string kind = it != tlog.stops.end() ? it->kind : std::string("-");
                std::printf("  not arrived: %s unit %d, own terrain stop %d (frame %u, kinds %s), has_goal %d\n", m.c_str(), id,
                            it != tlog.stops.end() ? 1 : 0, it != tlog.stops.end() ? it->frame : 0u, kind.c_str(), v.has_goal ? 1 : 0);
                not_arrived.push_back({m, id, kind});
            }
            for (const TerrainStop& t : tlog.stops)
                all_stops += t.kind.find('?') == std::string::npos ? static_cast<uint32_t>(t.kind.size()) : 0u;
            stopped_units += static_cast<uint32_t>(tlog.stops.size());
            land_units += static_cast<uint32_t>(goals.size());
            land_arrived += arrived;
            land_stopped += sys.stats().terrain_stops_failed + sys.stats().terrain_stops_nobase + sys.stats().terrain_stops_cell;
            if (arrived != goals.size()) {
                std::printf("  %s: %u / %zu arrived (paths %u, replans %u, failures %u)\n", path.c_str(), arrived, goals.size(),
                            sys.stats().paths_planned, sys.stats().replans, sys.stats().path_failures);
                for (const auto& [id, goal] : goals) {
                    const UnitView v = sys.view(id);
                    if (v.arrived && distance(v.pos, goal) < 160.0f) continue;
                    std::printf("    unit %d mask %x at (%.1f,%.1f) cell %d,%d goal (%.1f,%.1f) used (%.1f,%.1f) arrived %d failed %d pushed %d\n",
                                id, sys.mask_of(id), static_cast<double>(v.pos.x), static_cast<double>(v.pos.y), world_to_cell(v.pos.x),
                                world_to_cell(v.pos.y), static_cast<double>(goal.x), static_cast<double>(goal.y),
                                static_cast<double>(v.goal.x), static_cast<double>(v.goal.y), v.arrived ? 1 : 0, v.failed ? 1 : 0, v.pushed ? 1 : 0);
                }
            }
            // Group move: 12 infantry from the first unit's start to the last unit's goal.
            if (!goals.empty()) {
                MovementSystem gs(mc);
                gs.set_grid(grid_from_map(map));
                if (have_types) stamp_map_obstacles(gs.grid(), map, types);
                gs.rebuild_regions_if_dirty();
                const V2 s0 = sys.view(goals.front().first).goal;  // arrival point of unit 1 (passable)
                const uint32_t mask = mc.classes.mask(0);
                const int32_t slot = gs.regions().mask_slot(mask);
                const int32_t comp = gs.regions().component_at(slot, world_to_cell(s0.x), world_to_cell(s0.y));
                std::vector<ObjectId> ids;
                for (int32_t dy = -3; dy <= 3 && ids.size() < 12; ++dy)
                    for (int32_t dx = -3; dx <= 3 && ids.size() < 12; ++dx) {
                        const int32_t cx = world_to_cell(s0.x) + dx * 2, cy = world_to_cell(s0.y) + dy * 2;
                        if (!gs.grid().passable_cell(cx, cy, mask) || gs.regions().component_at(slot, cx, cy) != comp) continue;
                        const ObjectId id = static_cast<ObjectId>(100 + ids.size());
                        gs.add_unit(land_unit(id, cell_center(cx, cy), 0, 1.0f, 6.0f, kUccInfantry));
                        ids.push_back(id);
                    }
                // Destination: a far passable cell of the same component.
                V2 dst = s0;
                for (int tries = 0; tries < 4000; ++tries) {
                    const int32_t tx = r.range_int(0, static_cast<int32_t>(grid.width()) - 2);
                    const int32_t ty = r.range_int(0, static_cast<int32_t>(grid.height()) - 2);
                    if (gs.regions().component_at(slot, tx, ty) == comp && distance(cell_center(tx, ty), s0) > 1500.0f) {
                        dst = cell_center(tx, ty);
                        break;
                    }
                }
                MoveOrder o;
                o.units = ids;
                o.destination = dst;
                gs.move(o, r, 0);
                bool gground = true;
                run_land(gs, 0, 12000, tick_rng, serial_for, gground);
                if (!gground) ++off_ground;
                uint32_t ga = 0;
                for (ObjectId id : ids)
                    if (gs.view(id).arrived) ++ga;
                group_units += static_cast<uint32_t>(ids.size());
                group_arrived += ga;
                if (ga != ids.size()) {
                    std::printf("  %s: group %u / %zu arrived\n", path.c_str(), ga, ids.size());
                    if (std::getenv("MOVEMENT_DEBUG"))
                        for (ObjectId id : ids) {
                            const UnitView v = gs.view(id);
                            if (v.arrived) continue;
                            std::printf("    unit %d at (%.1f,%.1f) goal (%.1f,%.1f) has_goal %d failed %d speed %.2f pushed %d, "
                                        "collisions %zu\n",
                                        id, static_cast<double>(v.pos.x), static_cast<double>(v.pos.y), static_cast<double>(v.goal.x),
                                        static_cast<double>(v.goal.y), v.has_goal ? 1 : 0, v.failed ? 1 : 0,
                                        static_cast<double>(v.speed), v.pushed ? 1 : 0, gs.collisions().list().size());
                            for (const CollisionObject& c : gs.collisions().list())
                                std::printf("      collision %u kind %u state %u %d-%d created %u retry %u\n", c.seq,
                                            static_cast<unsigned>(c.kind), static_cast<unsigned>(c.state), c.a, c.b, c.created, c.retry);
                        }
                }
            }
        } else {
            ++space_maps;
            MovementConfig scfg = mc;
            scfg.mode = MoveMode::Space;
            MovementSystem sys(scfg);
            space_obstacles += space_from_map(sys.space(), map, have_types ? &types : nullptr);
            const SpaceOccupancy& occ = sys.space();
            SimRng r(name_crc(path));
            const V2 bmin = occ.box_min(), bmax = occ.box_max();
            auto random_free = [&](float rad, V2& out) {
                for (int tries = 0; tries < 2000; ++tries) {
                    const V2 p{bmin.x + (bmax.x - bmin.x) * (0.1f + 0.8f * r.inline_unit_float()),
                               bmin.y + (bmax.y - bmin.y) * (0.1f + 0.8f * r.inline_unit_float())};
                    if (occ.query_static(p, p, rad * 2.0f) == 0) {
                        out = p;
                        return true;
                    }
                }
                return false;
            };
            std::vector<ObjectId> ids;
            for (uint32_t i = 0; i < 8; ++i) {
                UnitDesc d;
                d.id = static_cast<ObjectId>(1 + i);
                d.max_speed = i % 2 ? 3.0f : 5.0f;
                d.turn_rate = i % 2 ? 0.6f : 2.0f;
                d.radius = i % 2 ? 100.0f : 40.0f;
                d.space_layer = i % 2 ? kLayerCapital : kLayerCorvette;
                if (!random_free(d.radius, d.pos)) continue;
                sys.add_unit(d);
                ids.push_back(d.id);
            }
            for (ObjectId id : ids) {
                V2 g;
                if (!random_free(100.0f, g)) continue;
                MoveOrder o;
                o.units = {id};
                o.destination = g;
                sys.move(o, r, 0);
            }
            const auto solid = [&](V2 p) { return occ.query_static(p, p, 0.0f) & (kSpaceStatic | kSpaceImpassableAsteroid); };
            SimRng tick_rng(2);
            std::vector<V2> start(ids.size());
            for (size_t i = 0; i < ids.size(); ++i) start[i] = sys.view(ids[i]).pos;
            for (uint32_t f = 0; f < 15000; ++f) {
                sys.tick(f, tick_rng, serial_for);
                bool any = false;
                for (size_t i = 0; i < ids.size(); ++i) {
                    const UnitView v = sys.view(ids[i]);
                    any = any || v.has_goal;
                    // The ship's centre never enters a solid obstacle (unless it started inside one).
                    if (const uint32_t bits = solid(v.pos); bits != 0 && !solid(start[i])) {
                        ++(bits & kSpaceStatic ? space_hits : space_crossings);
                        if (std::getenv("MOVEMENT_DEBUG"))
                            std::printf("  %s ship %d frame %u at (%.0f,%.0f) %.0f from start, fallbacks %u, wps %zu\n", path.c_str(),
                                        ids[i], f, static_cast<double>(v.pos.x), static_cast<double>(v.pos.y),
                                        static_cast<double>(distance(v.pos, start[i])), sys.stats().space_fallbacks,
                                        sys.space_path(ids[i]).size());
                    }
                }
                if (!any) break;
            }
            for (size_t i = 0; i < ids.size(); ++i) {
                const UnitView v = sys.view(ids[i]);
                if (v.arrived) ++space_arrived;
            }
            space_fallbacks += sys.stats().space_fallbacks;
            space_units += static_cast<uint32_t>(ids.size());
        }
    }
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::printf("real maps: %u land maps (%u obstacle stamps), %u plans (%u failed, %u invalid), %u / %u units arrived, "
                "group %u / %u, %u maps left passable ground; %u space maps (%u static obstacles), %u / %u ships arrived, "
                "%u obstacle-centre frames, %u in impassable asteroids, %u planner fallbacks; %.1f s\n",
                land_maps, stamped_total, plans, plan_fail, plan_invalid, land_arrived, land_units, group_arrived, group_units,
                off_ground, space_maps, space_obstacles, space_arrived, space_units, space_hits, space_crossings, space_fallbacks, secs);
    CHECK(land_maps >= 40 && space_maps >= 20);
    CHECK(plan_fail == 0 && plan_invalid == 0 && off_ground == 0);
    // s78n t26.4 (MOVEMENT 5.4.7 item 3): a unit whose blocked step gets no TerrainCollision detour is stopped where it
    // stands (no retry) - every unit that did not arrive was stopped so (a full-speed swing at a detour corner into a
    // wall's clearance, then no rejoin; see legacy docs/PHASE4.md s78n t26.4).
    // exact, as measured (dev 7f063b20, MSVC and clang): 3 of 3240 do not arrive - EM01_TRAIL_OF_A_JEDI unit
    // 18, EM08_SITH_TOMBS unit 15, _MP_LAND_NABOO unit 13 - and each was stopped by its own TerrainCollision record whose
    // kind-3 Path Around failed (kind 'f'); no other unit on any map was stopped by a terrain record. A port measurement:
    // why these three swing into the clearance (and whether retail does) is not settled (b0041's replay / RE part is open).
    std::printf("real maps: %u units stopped by a failed TerrainCollision detour (%u stop(s) of %u unit(s) observed per unit)\n",
                land_stopped, all_stops, stopped_units);
    // mov1 (2026-11-17): with the BKR1 / BKR2 rules and the retail tick order 2 of 3240 stopped by a failed TerrainCollision
    // detour (EM08_SITH_TOMBS unit 13, _LAND_PLANET_SALEUCAMI_INTIMIDATION unit 17). mov2 t08 / t11 (2026-11-20, MSVC; the
    // previous window's tracker for rejoin goals 2 - 11, legacy docs/re/MOV2_T05_TERRAIN_STOPS.md [H]): EM08 13 arrives; Saleucami
    // 14 and 17 stop by the ring rule (a failed kind-3 detour); and TM05_IMPERIAL_POLICY 13 / 14 / 22 stand in a static
    // MovingVsMoving ring for the rest of the run (14 held on its Path Around hold line for 22, 22 creeping at the closing
    // speed toward the standing 13 with Min_Speed 0, 13 a state-6 follower of the standing 14). MOV2_RE_QUESTIONS Q4 [H per
    // step]: retail has no breaker for such a ring (no timer or counter in states 1 / 6, no re-decide stamp without a path
    // push, starvation only from states 2 / 14), so retail holds too; the port keeps it (MOVEMENT §5.4.6 "A static ring
    // whose links are not all hold lines").
    // #282 (2026-11-23, MSVC; a 0x15 restart short of the last waypoint ends its frame, 0x61fc30 [H]): with the restarts a
    // frame later the TM05 approach differs and the ring no longer forms (13 / 14 / 22 arrive), so this run no longer
    // exercises the §5.4.6 static ring; Saleucami 14 and 17 still stop by the ring rule: 3238 of 3240 arrive.
    // #334 (2026-11-25, MSVC; the playable-box edge cells are Obstacle, 0x3b8cd0 [H]): TM01_GAINING_GROUND unit 13 now also
    // stops by a failed kind-3 detour (frame 531): 3237 of 3240 arrive.
    CHECK(group_arrived == group_units && land_units - land_arrived == 3u && land_stopped == 3u && all_stops == 3u && stopped_units == 3u);
    CHECK(not_arrived.size() == 3);
    if (not_arrived.size() == 3) {
        CHECK(not_arrived[0].map == "TM01_GAINING_GROUND.TED" && not_arrived[0].id == 13 && not_arrived[0].kind == "f");
        CHECK(not_arrived[1].map == "_LAND_PLANET_SALEUCAMI_INTIMIDATION.TED" && not_arrived[1].id == 14 && not_arrived[1].kind == "f");
        CHECK(not_arrived[2].map == "_LAND_PLANET_SALEUCAMI_INTIMIDATION.TED" && not_arrived[2].id == 17 && not_arrived[2].kind == "f");
    }
    CHECK(space_arrived == space_units && space_hits == 0);
    // Exact, as measured (#2185): one ship on _SPACE_PLANET_VERGESSOASTEROIDS_01 stands enclosed by impassable asteroids. Its
    // first four tries end without a way out; from the fifth on no asteroid is an obstacle (0x417520), and it cuts a corner.
    CHECK(space_crossings == 23);
}
#endif

#ifdef ALAMO_MOVEMENT_HAVE_TERRAIN
// S7 t07 / t08 (MOVEMENT §2.2, SPACE_AVOIDANCE §5.5): SPACE_OBSTACLE footprints. XML radius first (Custom_Soft_Footprint_Radius,
// then Space_Obstacle_Radius), else the larger model half extent from the host hook, x Scale_Factor; no radius and no model
// data: no entry. A capture-point pod is an obstacle like any other (the collide switch is not consulted). Map placements
// add Space_Obstacle_Offset along the placement facing Rz(yaw) (0, -1).
static void test_space_obstacle_footprint() {
    const std::filesystem::path root = std::filesystem::temp_directory_path() / "alamo_tactical_movement_space_obstacle";
    std::error_code ec;
    remove_all_long(root, ec);
    auto put = [](const std::filesystem::path& p, const std::string& s) {
        std::filesystem::create_directories(p.parent_path());
        std::ofstream(p, std::ios::binary) << s;
    };
    put(root / "Data/XML/GameObjectFiles.xml", "<L><File>SO.xml</File></L>");
    put(root / "Data/XML/SO.xml",
        "<R>\n"
        "<SpaceStructure Name=\"Pod\"><Behavior>SPACE_OBSTACLE</Behavior><Scale_Factor>1.75</Scale_Factor></SpaceStructure>\n"
        "<SpaceStructure Name=\"Cap_Pod\"><Behavior>SPACE_OBSTACLE, CAPTURE_POINT</Behavior><Space_Layer>StaticObject</Space_Layer>"
        "</SpaceStructure>\n"
        "<SpaceProp Name=\"Field\"><Behavior>SPACE_OBSTACLE</Behavior><Is_Asteroid_Field>Yes</Is_Asteroid_Field>"
        "<Is_Impassable_Asteroid>Yes</Is_Impassable_Asteroid><Space_Obstacle_Radius>700</Space_Obstacle_Radius></SpaceProp>"
        "<SpaceProp Name=\"Storm\"><Behavior>SPACE_OBSTACLE</Behavior><Is_Ion_Storm>Yes</Is_Ion_Storm>"
        "<Space_Obstacle_Radius>700</Space_Obstacle_Radius></SpaceProp>"
        "<SpaceProp Name=\"Cloud\"><Behavior>SPACE_OBSTACLE</Behavior><Is_Nebula>Yes</Is_Nebula>"
        "<Space_Obstacle_Radius>700</Space_Obstacle_Radius></SpaceProp>"
        "<SpaceProp Name=\"Rock\"><Behavior>SPACE_OBSTACLE</Behavior><Is_Impassable_Asteroid>true</Is_Impassable_Asteroid>"
        "<Space_Obstacle_Radius>300</Space_Obstacle_Radius><Space_Obstacle_Offset>100 0 0</Space_Obstacle_Offset></SpaceProp>\n"
        "<SpaceStructure Name=\"Soft\"><Behavior>SPACE_OBSTACLE</Behavior><Custom_Soft_Footprint_Radius>60</Custom_Soft_Footprint_Radius>"
        "<Space_Obstacle_Radius>300</Space_Obstacle_Radius><Scale_Factor>2</Scale_Factor></SpaceStructure>\n"
        "<SpaceUnit Name=\"Ship\"><Space_Layer>Frigate</Space_Layer></SpaceUnit>\n"
        "</R>");
    DirectoryProvider dp(path_to_utf8(root));
    objects::ObjectTypeDatabase raw;
    objects::GameObjectTypes types;
    CHECK(raw.load(dp) && types.build(raw, &dp));
    const uint32_t pod = types.resolve_name("Pod"), cap = types.resolve_name("Cap_Pod"), rock = types.resolve_name("Rock"),
                   soft = types.resolve_name("Soft"), ship = types.resolve_name("Ship");
    CHECK(pod < types.size() && cap < types.size() && rock < types.size() && soft < types.size() && ship < types.size());
    if (pod >= types.size() || cap >= types.size() || rock >= types.size() || soft >= types.size() || ship >= types.size()) return;
    uint32_t hook_calls = 0;
    SpaceObstacleHooks hooks;
    hooks.model_half_extents = [&hook_calls, pod, cap](uint32_t t, float& hx, float& hy) {
        ++hook_calls;
        if (t == pod) {
            hx = 40.0f, hy = -55.0f;  // the larger |half extent| decides
            return true;
        }
        if (t == cap) {
            hx = hy = 1.0f;  // a model without a collision mesh: centre 0, half 1
            return true;
        }
        return false;
    };
    float r = 0.0f;
    uint32_t bits = 0;
    CHECK(!space_obstacle_footprint(types, pod, r, bits));  // no XML radius, no model data: skipped (as before)
    CHECK(space_obstacle_footprint(types, pod, r, bits, &hooks) && r == 55.0f * 1.75f && bits == kSpaceStatic);
    CHECK(space_obstacle_footprint(types, cap, r, bits, &hooks) && r == 1.0f && bits == kSpaceStatic);
    hook_calls = 0;
    CHECK(space_obstacle_footprint(types, rock, r, bits, &hooks) && r == 300.0f && bits == kSpaceImpassableAsteroid);
    // 0x6b3b00: one bit each, a field before the impassable tag
    for (const auto& [name, want] : {std::pair{"Field", kSpaceAsteroid}, {"Storm", kSpaceIonStorm}, {"Cloud", kSpaceNebula}})
        CHECK(space_obstacle_footprint(types, types.resolve_name(name), r, bits, &hooks) && r == 700.0f && bits == want);
    CHECK(space_obstacle_footprint(types, soft, r, bits, &hooks) && r == 120.0f);  // Custom_Soft_Footprint_Radius first
    CHECK(hook_calls == 0);  // an XML radius never asks for the model
    CHECK(!space_obstacle_footprint(types, ship, r, bits, &hooks));  // no SPACE_OBSTACLE behaviour
    SpaceObstacleHooks unknown;
    unknown.model_half_extents = [](uint32_t, float&, float&) { return false; };
    CHECK(!space_obstacle_footprint(types, pod, r, bits, &unknown));
    // Map placements.
    terrain::MapData map;
    auto place = [&](uint32_t t, float x, float y, float yaw) {
        terrain::ObjectPlacement o;
        o.type_crc = types.raw().types().name_crc[t];
        o.position[0] = x, o.position[1] = y;
        o.rotation_deg[2] = yaw;
        map.objects.push_back(o);
    };
    place(pod, 0.0f, 0.0f, 0.0f);         // id -1, r 96.25 at (0, 0)
    place(rock, 1000.0f, 0.0f, 0.0f);     // id -2, facing (1, 0): centre (1100, 0)
    place(rock, -1000.0f, 0.0f, 270.0f);  // id -3, facing (0, -1): centre (-1000, -100)
    place(ship, 0.0f, 2000.0f, 0.0f);     // not an obstacle
    SpaceOccupancy plain;
    CHECK(space_from_map(plain, map, &types) == 2);  // the pod needs model data
    CHECK(!plain.has_static(-1) && plain.has_static(-2) && plain.has_static(-3));
    SpaceOccupancy occ;
    CHECK(space_from_map(occ, map, &types, &hooks) == 3);
    CHECK(occ.has_static(-1) && occ.has_static(-2) && occ.has_static(-3) && !occ.has_static(-4));
    CHECK((occ.query_static({90.0f, 0.0f}, {90.0f, 0.0f}, 1.0f) & kSpaceStatic) != 0);   // inside 96.25
    CHECK(occ.query_static({100.0f, 0.0f}, {100.0f, 0.0f}, 1.0f) == 0);                  // outside 96.25 + 1
    CHECK((occ.query_static({1390.0f, 0.0f}, {1390.0f, 0.0f}, 1.0f) & kSpaceImpassableAsteroid) != 0);  // 1100 + 290
    CHECK(occ.query_static({790.0f, 0.0f}, {790.0f, 0.0f}, 1.0f) == 0);  // 310 from the offset centre
    CHECK((occ.query_static({-1000.0f, -390.0f}, {-1000.0f, -390.0f}, 1.0f) & kSpaceImpassableAsteroid) != 0);
    CHECK(occ.query_static({-1000.0f, 210.0f}, {-1000.0f, 210.0f}, 1.0f) == 0);
    remove_all_long(root, ec);
    std::printf("space obstacle footprint: XML radius / model extent / offset placements ok\n");
}
#endif

#ifdef ALAMO_MOVEMENT_HAVE_TERRAIN
// S8 t02 (MOVEMENT §1.3): one object's LAND_OBSTACLE footprint (land_obstacle_footprint) is the footprint stamp_map_obstacles
// gives a placement of the type at the same spot (XML size, else model extents; none without either); the stamp ids of
// both map adapters are map_stamp_id(placement).
static void test_land_obstacle_footprint() {
    const std::filesystem::path root = std::filesystem::temp_directory_path() / "alamo_tactical_movement_land_obstacle";
    std::error_code ec;
    remove_all_long(root, ec);
    auto put = [](const std::filesystem::path& p, const std::string& s) {
        std::filesystem::create_directories(p.parent_path());
        std::ofstream(p, std::ios::binary) << s;
    };
    put(root / "Data/XML/GameObjectFiles.xml", "<L><File>LO.xml</File></L>");
    put(root / "Data/XML/LO.xml",
        "<R>\n"
        "<GroundStructure Name=\"Bunker\"><LandBehavior>LAND_OBSTACLE</LandBehavior><Obstacle_Width>60</Obstacle_Width>"
        "<Obstacle_Height>40</Obstacle_Height><Obstacle_X_Offset>-30</Obstacle_X_Offset><Obstacle_Y_Offset>-20</Obstacle_Y_Offset>"
        "<OverridePassability>RebelWall</OverridePassability></GroundStructure>\n"
        "<GroundStructure Name=\"Modelled\"><LandBehavior>LAND_OBSTACLE</LandBehavior><Scale_Factor>2</Scale_Factor></GroundStructure>\n"
        "<GroundStructure Name=\"Bare\"><LandBehavior>LAND_OBSTACLE</LandBehavior></GroundStructure>\n"
        // a build pad (proxy target), a barracks stamped through it, a type without a land model, fine-tune off
        "<GroundStructure Name=\"Pad\"><LandBehavior>LAND_OBSTACLE</LandBehavior><Obstacle_Width>40</Obstacle_Width>"
        "<Obstacle_Height>40</Obstacle_Height><Obstacle_X_Offset>-20</Obstacle_X_Offset><Obstacle_Y_Offset>-20</Obstacle_Y_Offset>"
        "<Scale_Factor>3</Scale_Factor></GroundStructure>\n"
        "<GroundStructure Name=\"Barracks\"><LandBehavior>LAND_OBSTACLE</LandBehavior><Obstacle_Width>200</Obstacle_Width>"
        "<Obstacle_Height>200</Obstacle_Height><Obstacle_X_Offset>-100</Obstacle_X_Offset><Obstacle_Y_Offset>-100</Obstacle_Y_Offset>"
        "<Obstacle_Proxy_Type>Pad</Obstacle_Proxy_Type><OverridePassability>RebelWall</OverridePassability>"
        "<Scale_Factor>1.5</Scale_Factor></GroundStructure>\n"
        "<GroundStructure Name=\"NoModel\"><LandBehavior>LAND_OBSTACLE</LandBehavior><Obstacle_Width>40</Obstacle_Width>"
        "<Obstacle_Height>40</Obstacle_Height></GroundStructure>\n"
        "<GroundStructure Name=\"FineOff\"><LandBehavior>LAND_OBSTACLE</LandBehavior><Obstacle_Width>40</Obstacle_Width>"
        "<Obstacle_Height>40</Obstacle_Height><Fine_Tune_Occupied_Passability>No</Fine_Tune_Occupied_Passability></GroundStructure>\n"
        // no Land_Model_Name with fine-tune off (both sizes / one size), one XML size + model box, a wall, a proxy
        // with its own OverridePassability
        "<GroundStructure Name=\"OffBoth\"><LandBehavior>LAND_OBSTACLE</LandBehavior><Obstacle_Width>40</Obstacle_Width>"
        "<Obstacle_Height>20</Obstacle_Height><Obstacle_X_Offset>-20</Obstacle_X_Offset><Obstacle_Y_Offset>-10</Obstacle_Y_Offset>"
        "<Fine_Tune_Occupied_Passability>No</Fine_Tune_Occupied_Passability></GroundStructure>\n"
        "<GroundStructure Name=\"OffOne\"><LandBehavior>LAND_OBSTACLE</LandBehavior><Obstacle_Width>40</Obstacle_Width>"
        "<Fine_Tune_Occupied_Passability>No</Fine_Tune_Occupied_Passability></GroundStructure>\n"
        "<GroundStructure Name=\"WidthOnly\"><LandBehavior>LAND_OBSTACLE</LandBehavior><Obstacle_Width>80</Obstacle_Width>"
        "</GroundStructure>\n"
        "<GroundStructure Name=\"WallSeg\"><LandBehavior>LAND_OBSTACLE, WALL</LandBehavior><Obstacle_Width>40</Obstacle_Width>"
        "<Obstacle_Height>40</Obstacle_Height></GroundStructure>\n"
        "<GroundStructure Name=\"ShieldPad\"><LandBehavior>LAND_OBSTACLE</LandBehavior><Obstacle_Width>40</Obstacle_Width>"
        "<Obstacle_Height>40</Obstacle_Height><OverridePassability>Shield</OverridePassability></GroundStructure>\n"
        "<GroundStructure Name=\"PadUser\"><LandBehavior>LAND_OBSTACLE</LandBehavior><Obstacle_Proxy_Type>ShieldPad</Obstacle_Proxy_Type>"
        "</GroundStructure>\n"
        "</R>");
    DirectoryProvider dp(path_to_utf8(root));
    objects::ObjectTypeDatabase raw;
    objects::GameObjectTypes types;
    CHECK(raw.load(dp) && types.build(raw, &dp));
    const uint32_t bunker = types.resolve_name("Bunker"), modelled = types.resolve_name("Modelled"), bare = types.resolve_name("Bare");
    CHECK(bunker < types.size() && modelled < types.size() && bare < types.size());
    if (bunker >= types.size() || modelled >= types.size() || bare >= types.size()) return;
    MapStampHooks hooks;
    hooks.model_half_extents = [modelled](uint32_t t, float& hx, float& hy, float& hz) {
        if (t != modelled) return false;
        hx = 15.0f, hy = -10.0f, hz = 8.0f;
        return true;
    };
    ObstacleFootprint fp;
    CHECK(land_obstacle_footprint(types, bunker, {200.0f, 200.0f}, 90.0f, 3.0f, nullptr, fp));
    CHECK(fp.width == 60.0f && fp.height == 40.0f && fp.x_offset == -30.0f && fp.y_offset == -20.0f && fp.bits == kPassRebelWall &&
          fp.yaw_deg == 90.0f && fp.terrain_z == 3.0f && fp.obstacle_height == 1.0e6f && !fp.fine_tune);
    CHECK(!land_obstacle_footprint(types, modelled, {0.0f, 0.0f}, 0.0f, 0.0f, nullptr, fp));  // no XML size, no model data
    CHECK(land_obstacle_footprint(types, modelled, {300.0f, 100.0f}, 0.0f, 0.0f, &hooks, fp));
    // The model's y is the rectangle's x (nose -Y along the yaw).
    CHECK(fp.width == 40.0f && fp.height == 60.0f && fp.x_offset == -20.0f && fp.y_offset == -30.0f && fp.bits == kPassObstacle &&
          fp.obstacle_height == 16.0f);
    CHECK(!land_obstacle_footprint(types, bare, {0.0f, 0.0f}, 0.0f, 0.0f, &hooks, fp));
    CHECK(!land_obstacle_footprint(types, static_cast<uint32_t>(types.size()), {0.0f, 0.0f}, 0.0f, 0.0f, &hooks, fp));
    // The same cells as the map adapter's stamp of a placement there.
    terrain::MapData map;
    auto place = [&](uint32_t t, float x, float y, float yaw) {
        terrain::ObjectPlacement o;
        o.type_crc = types.raw().types().name_crc[t];
        o.position[0] = x, o.position[1] = y;
        o.rotation_deg[2] = yaw;
        map.objects.push_back(o);
    };
    place(bare, 100.0f, 100.0f, 0.0f);    // no footprint: not stamped
    place(bunker, 200.0f, 200.0f, 30.0f);  // stamp id map_stamp_id(1) = -2
    place(modelled, 300.0f, 100.0f, 0.0f);
    PassabilityGrid g;
    g.init(32, 32);
    CHECK(stamp_map_obstacles(g, map, types, &hooks) == 2);
    CHECK(map_stamp_id(0) == -1 && map_stamp_id(1) == -2 && !g.stamped(map_stamp_id(0)) && g.stamped(map_stamp_id(1)) &&
          g.stamped(map_stamp_id(2)));
    PassabilityGrid h;
    h.init(32, 32);
    CHECK(land_obstacle_footprint(types, bunker, {200.0f, 200.0f}, 30.0f, 0.0f, &hooks, fp) && h.stamp(41, fp) > 0);
    const std::span<const uint32_t> a = g.stamp_cells(map_stamp_id(1)), b = h.stamp_cells(41);
    CHECK(!a.empty() && std::equal(a.begin(), a.end(), b.begin(), b.end()));
    CHECK(g.rekey(map_stamp_id(1), 41) && g.unstamp(map_stamp_id(2)));
    StateHasher hg, hh;
    g.hash(hg);
    h.hash(hh);
    CHECK(hg.digest() == hh.digest());  // the placement's stamp handed to its object = the object stamped at its spot

    // S8 t09 (MOVEMENT §1.3): Fine_Tune_Occupied_Passability on every stamp (one stamper for placements and run-time
    // objects), Obstacle_Proxy_Type, and the "fine-tune, no proxy, no model: not stamped" rule.
    const uint32_t pad = types.resolve_name("Pad"), barracks = types.resolve_name("Barracks"), nomodel = types.resolve_name("NoModel"),
                   fineoff = types.resolve_name("FineOff");
    CHECK(pad < types.size() && barracks < types.size() && nomodel < types.size() && fineoff < types.size());
    if (pad >= types.size() || barracks >= types.size() || nomodel >= types.size() || fineoff >= types.size()) return;
    CHECK(land_obstacle_footprint_type(types, barracks) == pad && land_obstacle_footprint_type(types, pad) == pad &&
          land_obstacle_footprint_type(types, modelled) == modelled);
    bool pad_has_model = true;
    uint32_t ray_type = 0xFFFFFFFFu;
    float ray_scale = 0.0f;
    uint32_t rays = 0;
    MapStampHooks ft = hooks;
    ft.ray_model = [&](uint32_t t) {
        if (t == modelled || t == fineoff) return StampRayModel::Model;
        if (t == pad) return pad_has_model ? StampRayModel::Model : StampRayModel::None;
        if (t == nomodel) return StampRayModel::None;
        return StampRayModel::Unknown;
    };
    // Fake collision mesh: the half of the model on the -x side of its origin (world x < object x at yaw 0).
    ft.mesh_ray_hit = [&](uint32_t t, const StampPose& pose, V2 xy) {
        ray_type = t;
        ray_scale = pose.scale;
        ++rays;
        return xy.x < pose.position.x;
    };
    // A run-time stamp of the modelled type is trimmed by the ray.
    ObstacleFootprint full, trimmed;
    CHECK(land_obstacle_footprint(types, modelled, {300.0f, 300.0f}, 0.0f, 0.0f, &hooks, full) && !full.fine_tune);
    CHECK(land_obstacle_footprint(types, modelled, {300.0f, 300.0f}, 0.0f, 0.0f, &ft, trimmed) && trimmed.fine_tune);
    PassabilityGrid rt;
    rt.init(32, 32);
    const uint32_t n_full = rt.stamp(50, full), n_trim = rt.stamp(51, trimmed);
    CHECK(rays > 0 && ray_type == modelled && ray_scale == 2.0f);
    CHECK(n_trim > 0 && n_trim < n_full);
    for (uint32_t c : rt.stamp_cells(51)) CHECK(static_cast<int32_t>(c % 32u) <= world_to_cell(300.0f));
    // The same trimmed cells for a map placement there (stamp_map_obstacles uses the same stamper and hooks).
    {
        terrain::MapData m2;
        terrain::ObjectPlacement o;
        o.type_crc = types.raw().types().name_crc[modelled];
        o.position[0] = 300.0f, o.position[1] = 300.0f;
        m2.objects.push_back(o);
        o.type_crc = types.raw().types().name_crc[nomodel];  // fine-tune, no proxy, no model: not stamped
        o.position[0] = 100.0f, o.position[1] = 500.0f;
        m2.objects.push_back(o);
        PassabilityGrid pg;
        pg.init(32, 32);
        CHECK(stamp_map_obstacles(pg, m2, types, &ft) == 1 && !pg.stamped(map_stamp_id(1)));
        const std::span<const uint32_t> pc = pg.stamp_cells(map_stamp_id(0)), rc = rt.stamp_cells(51);
        CHECK(std::equal(pc.begin(), pc.end(), rc.begin(), rc.end()));
    }
    CHECK(!land_obstacle_footprint(types, nomodel, {100.0f, 500.0f}, 0.0f, 0.0f, &ft, fp));
    CHECK(land_obstacle_footprint(types, nomodel, {100.0f, 500.0f}, 0.0f, 0.0f, &hooks, fp) && !fp.fine_tune);  // no ray hook: Unknown
    CHECK(land_obstacle_footprint(types, fineoff, {300.0f, 300.0f}, 0.0f, 0.0f, &ft, fp) && !fp.fine_tune);
    // Proxy: the pad's sizes / offsets / scale and fine-tune flag, the barracks' own bits, the ray against the pad's model.
    rays = 0;
    CHECK(land_obstacle_footprint(types, barracks, {400.0f, 400.0f}, 0.0f, 0.0f, &ft, fp));
    CHECK(fp.width == 40.0f && fp.height == 40.0f && fp.x_offset == -20.0f && fp.y_offset == -20.0f && fp.bits == kPassRebelWall &&
          fp.fine_tune);
    PassabilityGrid pr;
    pr.init(32, 32);
    const uint32_t n_proxy = pr.stamp(60, fp);
    CHECK(n_proxy > 0 && rays > 0 && ray_type == pad && ray_scale == 3.0f);
    pad_has_model = false;  // the proxy's model has no render object: no ray, every sample stamps
    rays = 0;
    CHECK(land_obstacle_footprint(types, barracks, {400.0f, 400.0f}, 0.0f, 0.0f, &ft, fp) && !fp.fine_tune);
    CHECK(pr.stamp(60, fp) > n_proxy && rays == 0);
    // A grid with no cells still records the stamp (header promise; it was dropped before).
    PassabilityGrid empty;
    CHECK(empty.stamp(7, fp) == 0 && empty.stamped(7) && empty.stamp_cells(7).empty() && empty.stamp_secondary(7, fp) == 0 &&
          empty.secondary_stamped(7) && empty.unstamp(7) && !empty.stamped(7));

    // S8 t13 (MOVEMENT §1.3 "A type without Land_Model_Name", "proxy bits").
    const uint32_t off_both = types.resolve_name("OffBoth"), off_one = types.resolve_name("OffOne"),
                   width_only = types.resolve_name("WidthOnly"), wall_seg = types.resolve_name("WallSeg"),
                   shield_pad = types.resolve_name("ShieldPad"), pad_user = types.resolve_name("PadUser");
    CHECK(off_both < types.size() && off_one < types.size() && width_only < types.size() && wall_seg < types.size() &&
          shield_pad < types.size() && pad_user < types.size());
    if (off_both >= types.size() || off_one >= types.size() || width_only >= types.size() || wall_seg >= types.size() ||
        shield_pad >= types.size() || pad_user >= types.size())
        return;
    MapStampHooks nm;  // every type known to have no land model except WidthOnly (model box 15 x 10, no collision ray)
    nm.ray_model = [&](uint32_t t) { return t == width_only ? StampRayModel::Model : StampRayModel::None; };
    nm.model_half_extents = [&](uint32_t t, float& hx, float& hy, float& hz) {
        if (t != width_only) return false;
        hx = 15.0f, hy = 10.0f, hz = 4.0f;
        return true;
    };
    PassabilityGrid ng;
    ng.init(32, 32);
    // Fine-tune on, no proxy, no model: never stamped (NoModel above). Fine-tune off: the explicit rectangle, no ray.
    CHECK(land_obstacle_footprint(types, off_both, {300.0f, 300.0f}, 0.0f, 0.0f, &nm, fp) && !fp.fine_tune && fp.width == 40.0f &&
          fp.height == 20.0f && fp.x_offset == -20.0f && fp.y_offset == -10.0f && fp.bits == kPassObstacle);
    CHECK(ng.stamp(70, fp) == 6);  // x 280..320 (cells 14..16) x y 290..310 (cells 15..16)
    // ... and with only one explicit size: zero samples, but stamped (retail sets "stamped" and never retries).
    CHECK(land_obstacle_footprint(types, off_one, {300.0f, 300.0f}, 0.0f, 0.0f, &nm, fp) && fp.width == 40.0f && fp.height == 0.0f);
    CHECK(ng.stamp(71, fp) == 0 && ng.stamped(71) && ng.stamp_cells(71).empty());
    // Without model data in the run (Unknown) one size is still no footprint [port].
    CHECK(!land_obstacle_footprint(types, off_one, {300.0f, 300.0f}, 0.0f, 0.0f, nullptr, fp));
    // Each size getter separately: XML width 80, model height 2 x 15 (its x), offsets from the model box (-10, -15).
    CHECK(land_obstacle_footprint(types, width_only, {300.0f, 300.0f}, 0.0f, 0.0f, &nm, fp) && fp.width == 80.0f &&
          fp.height == 30.0f && fp.x_offset == -10.0f && fp.y_offset == -15.0f && fp.obstacle_height == 4.0f && !fp.fine_tune);
    // Bits: the object's own behaviours (WALL adds EmpireWall), never the proxy's OverridePassability.
    CHECK(land_obstacle_footprint(types, wall_seg, {300.0f, 300.0f}, 0.0f, 0.0f, nullptr, fp) &&
          fp.bits == (kPassObstacle | kPassEmpireWall));
    CHECK(land_obstacle_footprint(types, shield_pad, {300.0f, 300.0f}, 0.0f, 0.0f, nullptr, fp) && fp.bits == kPassShield);
    CHECK(land_obstacle_footprint(types, pad_user, {300.0f, 300.0f}, 0.0f, 0.0f, &nm, fp) && fp.width == 40.0f &&
          fp.bits == kPassObstacle && !fp.fine_tune);  // a proxy without a model: no ray, every sample stamps
    CHECK(land_obstacle_bits(0, true, false) == kPassObstacle && land_obstacle_bits(0, true, true) == (kPassObstacle | kPassEmpireWall) &&
          land_obstacle_bits(kPassRebelWall, true, true) == kPassRebelWall && land_obstacle_bits(0, false, false) == 0);
    remove_all_long(root, ec);
    std::printf("land obstacle footprint: object footprint = placement stamp, fine-tune / proxy ok\n");
}
#endif

// the land tick's stages after the walk run in the order docs/re/MOVEMENT.md §3.3 gives ("Port land tick: the
// stages after the walk", the rows between the land-tail-stages markers); a reorder has to change both.
static void test_land_tail_stages() {
    std::printf("REF2 t07: the land tick's stages after the walk against docs/re/MOVEMENT.md 3.3\n");
    const std::span<const MovementSystem::LandStageInfo> stages = MovementSystem::land_tail_stages();
    CHECK(stages.size() == static_cast<size_t>(MovementSystem::LandStage::Count));
    for (size_t i = 0; i < stages.size(); ++i) CHECK(static_cast<size_t>(stages[i].stage) < stages.size());
    std::ifstream f(std::string(ALAMO_DOCS_RE_DIR) + "/MOVEMENT.md", std::ios::binary);
    CHECK(static_cast<bool>(f));
    std::vector<std::pair<std::string, std::string>> doc;  // (stage, port function) per table row, in row order
    bool in = false;
    for (std::string line; std::getline(f, line);) {
        if (line.find("<!-- land-tail-stages: begin -->") != std::string::npos) in = true;
        else if (line.find("<!-- land-tail-stages: end -->") != std::string::npos) in = false;
        else if (in && line.size() > 2 && line[0] == '|' && std::isdigit(static_cast<unsigned char>(line[2]))) {
            std::vector<std::string> cells;
            size_t at = 1;
            for (size_t bar; (bar = line.find('|', at)) != std::string::npos; at = bar + 1) {
                std::string c = line.substr(at, bar - at);
                const size_t b = c.find_first_not_of(" `"), e = c.find_last_not_of(" `");
                cells.push_back(b == std::string::npos ? std::string() : c.substr(b, e - b + 1));
            }
            if (cells.size() >= 3) doc.emplace_back(cells[1], cells[2]);
        }
    }
    CHECK(doc.size() == stages.size());
    for (size_t i = 0; i < std::min(doc.size(), stages.size()); ++i) {
        const bool same = doc[i].first == stages[i].name && doc[i].second == stages[i].function;
        if (!same)
            std::printf("  row %zu: docs/re says %s (%s), the code runs %s (%s)\n", i + 1, doc[i].first.c_str(), doc[i].second.c_str(),
                        stages[i].name, stages[i].function);
        CHECK(same);
    }
}

ALAMO_TEST_MAIN("alamo_tactical_movement_tests") {
    std::setvbuf(stdout, nullptr, _IONBF, 0);  // unbuffered: a crash keeps the log
    if (::alamo::test::run_synthetic_part()) {
        test_heap();
        test_classes();
        test_grid();
#ifdef ALAMO_MOVEMENT_HAVE_TERRAIN
        test_legacy_passability_grid();
#endif
        test_regions();
        test_set_grid_prebuilt_regions();
        test_land_paths();
        test_locomotion();
        test_formations();
        test_double_click();
        test_formation_recruit();  // s78n t26 review round 2
        test_collision_helpers();
        test_collision_layer();  // S7 collision priority sort
        test_path_around();          // s78n t20
        test_destination_offsets();  // s78n t20
        test_walk_step_t20();        // s78n t20
        test_collision_system();
        test_mov1_near_end();
        test_land_group();
        test_push_search();
        test_space();
        for (const bool steering : {false, true}) test_space_special_submit(steering);  // #1242
        test_stable_rows();
        test_space_index();
        test_space_destination_in_hull();
        test_space_bank();
        test_space_steering_corner();
        test_space_slow_approach();
        test_space_retail_turn();  // #2185
        test_space_fields();         // #2217
        test_space_group_placement();
        test_space_group_retail();
        test_space_retail_crossing();  // #2217
        test_space_slow_hulls();
        test_space_hull_bearing();  // #2217
        test_space_ships_meet();
        test_space_steering_ships();
        test_space_arrival();
        test_space_places_same_tick();
        test_space_plan_budget();
        test_space_plan_queue();
        test_space_facing_times();
        test_space_fourth_try();
        test_space_attack_arc();
        test_space_attack_crowds();
        test_space_attack_retail_places();
        test_space_attack_retail();
        test_space_order_during_flight();
        test_space_group();
        test_oi_land();  // OI tactical
        test_space_compose_boxes();  // s78n t10
        test_space_rank_key();       // bkm1 t05
        test_oi_space();
        test_determinism();
        test_fighter_primitives();  // FIGHTER_FLYING §1-§5
        test_fighter_grids();
        test_fighter_moving();
        test_squadron_move_slot();
        test_fighter_orbit();
        test_fighter_attack_run();
        test_fighter_dogfight();
        test_fighter_determinism();
        test_fighter_retreat_turn();  // #88
        test_land_tail_stages();  // REF2 t07
#ifdef ALAMO_MOVEMENT_HAVE_TERRAIN
        test_space_obstacle_footprint();  // S7 t07 / t08
        test_land_obstacle_footprint();   // S8 t02
#endif
    }
    if (::alamo::test::run_retail_part()) {
#ifdef MOVEMENT_REAL_DATA
        test_real_data();
#endif
    }
    if (g_fail) {
        std::printf("%d check(s) failed\n", g_fail);
        return 1;
    }
    std::printf("all movement tests passed\n");
    return 0;
}
