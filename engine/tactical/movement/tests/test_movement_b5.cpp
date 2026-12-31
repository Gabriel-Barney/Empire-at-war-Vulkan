// alamo_tactical_movement_b5_tests (no framework; non-zero exit on failure).
// s78n t25.1 (t20 batch 5): the attack approach on land, pure geometry (docs/re/MOVEMENT.md §4.3.2 items 2-4, 6, 7):
// the coefficient tries, the chord step, one ring (0x43b520), the ring layout (0x43d380), the trim point, the fire trim
// (0x410e90) and the slot leg point. Hand numbers are derived in the comments from the spec's rules; each test checks the
// rule's output against them.
// the attack block in MovementSystem (MoveOrder::attack): the attack slots 0x438c10 with the slot test 0x43a070,
// the per-formation attack plan (the "every member can fire" stop, the slot leg, the fire trim), the re-plan route, the
// solo rule (§4.2 item 6) and the slot state of Unit (kept by halt, cleared by stop / teleport / plain orders).
#include <cmath>
#include <cstdio>
#include <utility>
#include <vector>

#include "alamo/test/fake_world.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/core/sim_rng.hpp"
#include "alamo/tactical/movement/attack_approach.hpp"
#include "alamo/tactical/movement/movement_system.hpp"
#include "alamo/tactical/movement/path_around.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"
#include "alamo/test/thread_parallel_for.hpp"

using namespace alamo;
using namespace alamo::tactical::movement;

using ::alamo::test::g_fail;

namespace {

bool close_to(float a, float b, float tol) { return std::fabs(a - b) <= tol; }
bool close2(V2 a, V2 b, float tol) { return close_to(a.x, b.x, tol) && close_to(a.y, b.y, tol); }

constexpr float kTol = 2e-6f;  // float acos near 1 is good to about 1e-6 rad at these ring sizes

// §4.3.2 item 2: f = 0.2, f -= 0.2 while f > -1.0 in float32 -> six tries; item 3: A = (1 - f) x 90 deg.
void test_arc_tries() {
    ::alamo::test::section("arc_tries");
    const std::vector<float> t = attack_arc_tries();
    CHECK(t.size() == 6);
    const float want[6] = {0.2f, 0.0f, -0.2f, -0.4f, -0.6f, -0.8f};
    const float deg[6] = {72.0f, 90.0f, 108.0f, 126.0f, 144.0f, 162.0f};
    for (size_t i = 0; i < 6 && i < t.size(); ++i) {
        CHECK(close_to(t[i], want[i], 1e-6f));
        CHECK(close_to(attack_half_arc(t[i]) * kRadToDeg, deg[i], 1e-4f));
    }
    CHECK(t.size() == 6 && t[1] == 0.0f);
    std::printf("arc tries: %zu, last %.9g\n", t.size(), t.empty() ? 0.0 : static_cast<double>(t.back()));
}

// §4.3.2 item 4: step(a, b) = acos(sqrt(rho^2 - (a + b)^2 / 4) / rho) = asin((a + b) / (2 rho)).
// (15, 15, 240): asin(0.0625) = 0.0625408; (15, 0, 240): asin(0.03125) = 0.0312551 (hand).
void test_arc_step() {
    ::alamo::test::section("arc_step");
    const float a = arc_step(15.0f, 15.0f, 240.0f);
    const float b = arc_step(15.0f, 0.0f, 240.0f);
    CHECK(close_to(a, 0.0625408f, kTol));
    CHECK(close_to(b, 0.0312551f, kTol));
    CHECK(arc_step(0.0f, 0.0f, 240.0f) == 0.0f);
    CHECK(std::isnan(arc_step(300.0f, 300.0f, 240.0f)));  // a + b > 2 rho: NaN, every |theta| <= A test then fails
    std::printf("arc_step(15,15,240) %.7f, arc_step(15,0,240) %.7f\n", static_cast<double>(a), static_cast<double>(b));
}

// The approach in these scenes runs along +x onto C = (1000, 0): d0 = d1 = (1, 0), u = -d1 = (-1, 0). The right-hand
// normal of d0 is (0, -1), so the left-most formation is the one with the largest y.
constexpr V2 kC{1000.0f, 0.0f};
constexpr V2 kU{-1.0f, 0.0f};
constexpr V2 kD0{1.0f, 0.0f};

std::vector<RingForm> forms_left_to_right(uint32_t n, float hx, float hy) {
    // Given right-most first, so the sort has work to do: form i sits at y = 30 i (index n - 1 is the left-most).
    std::vector<RingForm> f(n);
    for (uint32_t i = 0; i < n; ++i) {
        f[i].index = i;
        f[i].id = static_cast<ObjectId>(100 + i);
        f[i].centroid = {0.0f, 30.0f * static_cast<float>(i)};
        f[i].hx = hx;
        f[i].hy = hy;
    }
    return f;
}

// §4.3.2 item 4, every test passing, HY 15, rho_k 240, A 72 deg (hand, s = step(15, 15) = 0.0625408, s0 = step(15, 0)):
// n = 1: 0. n = 2: middle (right) 2 s0 = 0.0625102, left 2 s0 - 2 s = -0.0625713. n = 3: -2 s, 0, +2 s = +-0.1250815.
// n = 4: middle (index 2) 0.0625102, index 1 at -0.0625713, index 0 at -0.0625713 - s = -0.1251121 (factor 1), index 3 at
// 0.0625102 + 2 s = 0.1875917: the factor 2 is only on the first neighbour, so the ring is not symmetric.
void test_ring_place() {
    ::alamo::test::section("ring_place");
    const float a72 = attack_half_arc(0.2f);
    const SlotTestFn all = [](const RingForm&, V2) { return true; };
    const float want[5][4] = {
        {0, 0, 0, 0},
        {0.0f, 0, 0, 0},
        {0.0625102f, -0.0625713f, 0, 0},
        {0.1250815f, 0.0f, -0.1250815f, 0},
        {0.1875917f, 0.0625102f, -0.0625713f, -0.1251121f},
    };
    for (uint32_t n = 1; n <= 4; ++n) {
        std::vector<RingForm> f = forms_left_to_right(n, 15.0f, 15.0f);
        CHECK(ring_place(f, kC, kU, kD0, 240.0f, a72, all, false));
        bool untouched = true;
        for (const RingForm& r : f) untouched = untouched && r.theta == 0.0f && r.rho == 0.0f;
        CHECK(untouched);  // no commit: nothing written
        CHECK(ring_place(f, kC, kU, kD0, 240.0f, a72, all, true));
        // f[i] is at y = 30 i: f[0] is the right-most (largest angle), f[n - 1] the left-most (most negative angle).
        for (uint32_t i = 0; i < n; ++i) {
            CHECK(close_to(f[i].theta, want[n][i], kTol));
            CHECK(f[i].rho == 240.0f);
        }
        std::printf("ring n=%u:", n);
        for (const RingForm& r : f) std::printf(" %.7f", static_cast<double>(r.theta));
        std::printf("\n");
    }
    // A negative angle lies on the approach's left (+y), where the left-most formation stands.
    {
        std::vector<RingForm> f = forms_left_to_right(2, 15.0f, 15.0f);
        CHECK(ring_place(f, kC, kU, kD0, 240.0f, a72, all, true));
        CHECK(arc_point(kC, kU, f[1].rho, f[1].theta).y > 0.0f && arc_point(kC, kU, f[0].rho, f[0].theta).y < 0.0f);
    }
    // The comparator is the right-normal projection, not the input order: the same forms given left-most first.
    {
        std::vector<RingForm> f = forms_left_to_right(3, 15.0f, 15.0f);
        std::swap(f[0], f[2]);
        CHECK(ring_place(f, kC, kU, kD0, 240.0f, a72, all, true));
        CHECK(close_to(f[0].theta, -0.1250815f, kTol) && f[1].theta == 0.0f && close_to(f[2].theta, 0.1250815f, kTol));
    }
    // Equal projections: the id breaks the tie (lower id first = left).
    {
        std::vector<RingForm> f = forms_left_to_right(2, 15.0f, 15.0f);
        f[0].centroid = f[1].centroid;
        f[0].id = 7;
        f[1].id = 5;
        CHECK(ring_place(f, kC, kU, kD0, 240.0f, a72, all, true));
        CHECK(close_to(f[1].theta, -0.0625713f, kTol) && close_to(f[0].theta, 0.0625102f, kTol));
    }
}

// §4.3.2 item 4, the 5 deg search: a lone formation blocked at 0, +5 and -5 deg takes +10 deg (0.1745329, hand: the
// order is 0, +5, -5, +10, ...). Blocked everywhere within +-72 deg: the ring fails and nothing is written.
void test_ring_place_search() {
    ::alamo::test::section("ring_place_search");
    const float a72 = attack_half_arc(0.2f);
    std::vector<V2> tried;
    // |P.y| at 240: 0, 20.9 (5 deg), 41.7 (10 deg): blocked below 30.
    const SlotTestFn mid = [&](const RingForm&, V2 p) {
        tried.push_back(p);
        return std::fabs(p.y) >= 30.0f;
    };
    std::vector<RingForm> f = forms_left_to_right(1, 15.0f, 15.0f);
    CHECK(ring_place(f, kC, kU, kD0, 240.0f, a72, mid, true));
    CHECK(close_to(f[0].theta, 0.1745329f, kTol) && f[0].rho == 240.0f);
    CHECK(tried.size() == 4);
    if (tried.size() == 4) CHECK(tried[0].y == 0.0f && tried[1].y < -20.0f && tried[2].y > 20.0f && tried[3].y < -40.0f);
    std::printf("lone blocked at 0 / +-5 deg: theta %.7f after %zu tests\n", static_cast<double>(f[0].theta), tried.size());

    std::vector<RingForm> g = forms_left_to_right(1, 15.0f, 15.0f);
    const SlotTestFn none = [](const RingForm&, V2) { return false; };
    CHECK(!ring_place(g, kC, kU, kD0, 240.0f, a72, none, true));
    CHECK(g[0].theta == 0.0f && g[0].rho == 0.0f);

    // Even n: the middle is tried at theta_0, then -theta_0. The middle (the right one of two) blocked on the right side
    // takes -theta_0 = -0.0625102; its left neighbour then starts at -0.0625102 - 2 step(15, 15) = -0.1875918 (hand).
    std::vector<RingForm> h = forms_left_to_right(2, 15.0f, 15.0f);
    const SlotTestFn right_blocked = [](const RingForm& r, V2 p) { return !(r.index == 0 && p.y < 0.0f); };
    CHECK(ring_place(h, kC, kU, kD0, 240.0f, a72, right_blocked, true));
    CHECK(close_to(h[0].theta, -0.0625102f, kTol) && close_to(h[1].theta, -0.1875918f, kTol));
    // Even n whose middle starts beyond A fails at once: HY 150 on a ring of 100 (2 asin(0.75) = 1.696 > 72 deg).
    std::vector<RingForm> k = forms_left_to_right(2, 15.0f, 150.0f);
    CHECK(!ring_place(k, kC, kU, kD0, 100.0f, a72, {}, true));
    // A neighbour pushed below -A fails: the left one of two blocked everywhere on the left.
    std::vector<RingForm> e = forms_left_to_right(2, 15.0f, 15.0f);
    const SlotTestFn left_blocked = [](const RingForm& r, V2) { return r.index != 1; };
    CHECK(!ring_place(e, kC, kU, kD0, 240.0f, a72, left_blocked, true));
}

// §4.3.2 item 3, test always true, R 255, r_T = sqrt(50) = 7.0711, f 0.2 (A 72 deg, R_min 51):
// three forms HX 15, HY 150 (rear-most first): k = 3 fails (left neighbour at -2 asin(150 / 240) = -77.36 deg), so forms
// 1-2 go on ring 255 - 15 = 240 (middle 2 asin(75 / 240) = +0.6356 on the right, left one -0.7146) and form 3 on ring
// 210 (rho := 255 - 2 x 15 = 225, rho_k 210, theta 0) (hand). Three forms HX 15, HY 15: all on ring 240.
void test_ring_layout() {
    ::alamo::test::section("ring_layout");
    const float rt = std::sqrt(50.0f);
    const SlotTestFn all = [](const RingForm&, V2) { return true; };
    {
        std::vector<RingForm> l = forms_left_to_right(3, 15.0f, 150.0f);
        l[0].centroid = {-100.0f, -50.0f};  // rear-most, right
        l[1].centroid = {-90.0f, 50.0f};    // left
        l[2].centroid = {-10.0f, 0.0f};     // front
        CHECK(ring_layout(l, kC, kU, kD0, 255.0f, 0.2f, rt, all, false));
        CHECK(l[0].rho == 0.0f && l[1].rho == 0.0f && l[2].rho == 0.0f);  // no commit: nothing written
        CHECK(ring_layout(l, kC, kU, kD0, 255.0f, 0.2f, rt, all, true));
        CHECK(l[0].rho == 240.0f && l[1].rho == 240.0f && l[2].rho == 210.0f);
        CHECK(close_to(l[0].theta, 0.6356f, 1e-4f) && close_to(l[1].theta, -0.7146f, 1e-4f) && l[2].theta == 0.0f);
        std::printf("ring layout HY 150: (%.4f, %.0f) (%.4f, %.0f) (%.4f, %.0f)\n", static_cast<double>(l[0].theta),
                    static_cast<double>(l[0].rho), static_cast<double>(l[1].theta), static_cast<double>(l[1].rho),
                    static_cast<double>(l[2].theta), static_cast<double>(l[2].rho));
    }
    {
        std::vector<RingForm> l = forms_left_to_right(3, 15.0f, 15.0f);
        CHECK(ring_layout(l, kC, kU, kD0, 255.0f, 0.2f, rt, all, true));
        CHECK(l[0].rho == 240.0f && l[1].rho == 240.0f && l[2].rho == 240.0f);
    }
    // rho := rho - 2h with h of the LAST prefix examined: HX 15, 15, 40 (HY 150): k = 3 (h 40, rho_k 215) fails (left
    // neighbour -2 asin(300 / 430) = -88.4 deg), forms 1-2 go on ring 240, rho := 255 - 80 = 175 (not 255 - 30 = 225), and
    // form 3 lands on ring 175 - 40 = 135 (hand).
    {
        std::vector<RingForm> l = forms_left_to_right(3, 15.0f, 150.0f);
        l[2].hx = 40.0f;
        CHECK(ring_layout(l, kC, kU, kD0, 255.0f, 0.2f, rt, all, true));
        CHECK(l[0].rho == 240.0f && l[1].rho == 240.0f && l[2].rho == 135.0f);
    }
    // rho < R_min stops: f 0.6 (A 36 deg, R_min 153), HX 40, HY 150: two forms never share a ring (2 asin(75 / 215) =
    // 40.8 deg > 36), form 1 on 215, rho := 175, form 2 on 135, rho := 95 < 153: a third form is left -> fail (hand).
    {
        std::vector<RingForm> two = forms_left_to_right(2, 40.0f, 150.0f);
        CHECK(ring_layout(two, kC, kU, kD0, 255.0f, 0.6f, rt, all, true));
        CHECK(two[0].rho == 215.0f && two[1].rho == 135.0f);
        std::vector<RingForm> three = forms_left_to_right(3, 40.0f, 150.0f);
        CHECK(!ring_layout(three, kC, kU, kD0, 255.0f, 0.6f, rt, all, false));
    }
    // rho - 2h < r_T: one formation too deep for the ring stops at k = 1 -> the try fails.
    {
        std::vector<RingForm> l = forms_left_to_right(1, 130.0f, 15.0f);
        CHECK(!ring_layout(l, kC, kU, kD0, 255.0f, 0.2f, rt, all, false));
    }
    // A slot test that fails everywhere: no ring fits -> fail; nothing written by the commit run.
    {
        std::vector<RingForm> l = forms_left_to_right(2, 15.0f, 15.0f);
        CHECK(!ring_layout(l, kC, kU, kD0, 255.0f, 0.2f, rt, [](const RingForm&, V2) { return false; }, true));
        CHECK(l[0].rho == 0.0f && l[1].rho == 0.0f);
    }
}

// The member slot position on a path (§4.3.2 item 7) on (0,0), (10,0), (10,10): the right of (1,0) is (0,-1), the right
// of (0,1) is (1,0) (formation_right). s 12, depth -4, lateral 1 -> q 8 -> (8, -1); s 14, depth 0, lateral 1 -> (11, 4);
// s 20, depth +5 -> beyond L, not tested, with extend (10, 15); s 2, depth -6 -> q -4 -> (-4, 0) (hand).
void test_trim_point() {
    ::alamo::test::section("trim_point");
    const std::vector<V2> path{{0, 0}, {10, 0}, {10, 0}, {10, 10}};  // with a zero-length segment, which is skipped
    V2 p;
    CHECK(trim_point(path, 12.0f, -4.0f, 1.0f, false, p) && close2(p, {8, -1}, 1e-5f));
    CHECK(trim_point(path, 14.0f, 0.0f, 1.0f, false, p) && close2(p, {11, 4}, 1e-5f));
    CHECK(!trim_point(path, 20.0f, 5.0f, 0.0f, false, p));
    CHECK(trim_point(path, 20.0f, 5.0f, 0.0f, true, p) && close2(p, {10, 15}, 1e-5f));
    CHECK(trim_point(path, 2.0f, -6.0f, 0.0f, false, p) && close2(p, {-4, 0}, 1e-5f));
    CHECK(trim_point(path, 20.0f, 0.0f, 0.0f, false, p) && close2(p, {10, 10}, 1e-5f));  // q = L exactly: tested
    const std::vector<V2> empty;
    CHECK(!trim_point(empty, 0.0f, 0.0f, 0.0f, true, p));
    const std::vector<V2> dot1{{3, 4}};
    CHECK(trim_point(dot1, 0.0f, 0.0f, 5.0f, false, p) && close2(p, {3.0f, 4.0f}, 0.0f));
    CHECK(!trim_point(dot1, 0.0f, 1.0f, 0.0f, false, p));
}

// 0x410e90 (§4.3.2 item 7, worked case item 9), path (0,0) -> (1000,0), the member can fire when |p - (1000,0)| <= 255:
// one member at depth 0 passes from s = 1000 down to 750 and fails at 740 -> keep 750; with a rear row at depth -15 the
// rear row fails at s = 750 (p 735) -> keep 760. The structure case: path (0,0) -> (940,0), |p - (1000,0)| <= 290, the
// rear row passes down to s = 730 (p 715, 285) and fails at 720 -> keep 730. A test failing at s = L cuts nothing
// (keep L); always true -> keep 0 (the first node) (hand).
void test_fire_trim() {
    ::alamo::test::section("fire_trim");
    const V2 t{1000.0f, 0.0f};
    const auto within = [&](float r) { return [t, r](const TrimMember&, V2 p) { return distance(p, t) <= r; }; };
    const std::vector<V2> path{{0, 0}, {1000, 0}};
    const std::vector<TrimMember> one{{0, 0.0f, 0.0f, true}};
    const std::vector<TrimMember> squad{{0, 0.0f, 0.0f, true}, {1, -15.0f, 0.0f, true}};
    const float k1 = fire_trim(path, one, false, 0.0f, within(255.0f));
    const float k2 = fire_trim(path, squad, false, 0.0f, within(255.0f));
    CHECK(k1 == 750.0f);
    CHECK(k2 == 760.0f);
    const std::vector<V2> spath{{0, 0}, {940, 0}};
    const float k3 = fire_trim(spath, squad, false, 0.0f, within(290.0f));
    CHECK(k3 == 730.0f);
    CHECK(fire_trim(path, squad, false, 0.0f, [](const TrimMember&, V2) { return false; }) == 1000.0f);
    CHECK(fire_trim(path, squad, false, 0.0f, [](const TrimMember&, V2) { return true; }) == 0.0f);
    std::printf("fire trim: one member keeps %.1f, with the rear row %.1f, structure case %.1f\n", static_cast<double>(k1),
                static_cast<double>(k2), static_cast<double>(k3));
    // The cut with the existing record cut 0x54e780: keep 760 -> (0,0), (760,0); keep 0 -> the first node only.
    {
        std::vector<V2> pts = path;
        CHECK(cut_points(pts, k2) && pts.size() == 2 && close2(pts[1], {760.0f, 0.0f}, 1e-3f));
        std::vector<V2> first = path;
        cut_points(first, 0.0f);
        CHECK(first.size() == 1);
    }
    // A member beyond L (depth +20) is not tested while s + 20 > L: the test never sees a point past the end; it passes
    // down to s = 730 (p 750) and fails at 720 -> keep 730 (hand).
    {
        float max_x = 0.0f;
        const std::vector<TrimMember> ahead{{0, 20.0f, 0.0f, true}};
        const float k = fire_trim(path, ahead, false, 0.0f, [&](const TrimMember&, V2 p) {
            max_x = std::fmax(max_x, p.x);
            return distance(p, t) <= 255.0f;
        });
        CHECK(k == 730.0f && max_x == 1000.0f);
    }
    // Untested members are skipped; the lateral offset is applied (right of +x is -y).
    {
        const std::vector<TrimMember> side{{0, 0.0f, 10.0f, true}, {1, 0.0f, 0.0f, false}};
        bool saw_untested = false;
        float y = 0.0f;
        fire_trim(path, side, false, 0.0f, [&](const TrimMember& m, V2 p) {
            saw_untested = saw_untested || m.member == 1;
            y = p.y;
            return true;
        });
        CHECK(!saw_untested && y == -10.0f);
    }
    // Guard (the [L] reading of item 7): path (0,0) -> (400,0), guard range 150, |p - (400,0)| <= 150 -> keep 250; a member
    // failing at the path end keeps max(0, L - 150) = 250 instead of L (hand).
    {
        const std::vector<V2> gpath{{0, 0}, {400, 0}};
        const V2 gt{400.0f, 0.0f};
        CHECK(fire_trim(gpath, one, true, 150.0f, [gt](const TrimMember&, V2 p) { return distance(p, gt) <= 150.0f; }) == 250.0f);
        CHECK(fire_trim(gpath, one, true, 150.0f, [](const TrimMember&, V2) { return false; }) == 250.0f);
        CHECK(fire_trim(gpath, one, true, 500.0f, [](const TrimMember&, V2) { return false; }) == 0.0f);
    }
}

// §4.3.2 item 6: Q' = G + q rot(-v, theta); G (1000, 0), v (1, 0), theta 0.3, q 240 -> (1000 - 240 cos 0.3, -240 sin 0.3)
// = (770.7192, -70.9248) (hand). q <= 0: no leg.
void test_slot_leg() {
    ::alamo::test::section("slot_leg");
    V2 q;
    CHECK(slot_leg_point({1000.0f, 0.0f}, {1.0f, 0.0f}, 0.3f, 240.0f, q));
    CHECK(close2(q, {770.7192f, -70.9248f}, 1e-3f));
    CHECK(!slot_leg_point({1000.0f, 0.0f}, {1.0f, 0.0f}, 0.3f, 0.0f, q));
    // rot / arc_point: the ring point at theta 0 is C + rho u; rot by pi/2 turns (1, 0) into (0, 1).
    CHECK(close2(arc_point(kC, kU, 240.0f, 0.0f), {760.0f, 0.0f}, 1e-4f));
    CHECK(close2(rot({1.0f, 0.0f}, dmath::kHalfPiF), {0.0f, 1.0f}, 1e-6f));
    std::printf("slot leg Q' (%.4f, %.4f)\n", static_cast<double>(q.x), static_cast<double>(q.y));
}

// #106 / cmb3 t03 (BKR2 Q7 item 4 [H]): the slot leg reads the literal first and last segments. A repeated point makes
// that segment zero, which gives (0, 0) (no leg; the dot test fails), not the next non-zero segment's direction. Paths
// from find_land_path never repeat a point (test_scene_zero_first_segment), so the rule is pinned here directly.
void test_literal_dirs() {
    ::alamo::test::section("literal_dirs");
    constexpr float kDirTol = 1e-2f;  // normalize_retail is fast_rsqrt_retail: the unit vectors are approximate
    const std::vector<V2> bent{{0.0f, 0.0f}, {3.0f, 4.0f}, {3.0f, 10.0f}};
    CHECK(close2(literal_first_dir(bent), {0.6f, 0.8f}, kDirTol));
    CHECK(close2(literal_last_dir(bent), {0.0f, 1.0f}, kDirTol));
    const std::vector<V2> zero_last{{0.0f, 0.0f}, {10.0f, 0.0f}, {10.0f, 0.0f}};
    CHECK(literal_last_dir(zero_last) == V2{});  // the non-zero rule would give (1, 0)
    CHECK(close2(literal_first_dir(zero_last), {1.0f, 0.0f}, kDirTol));
    const std::vector<V2> zero_first{{5.0f, 5.0f}, {5.0f, 5.0f}, {9.0f, 5.0f}};
    CHECK(literal_first_dir(zero_first) == V2{});  // the non-zero rule would give (1, 0)
    CHECK(close2(literal_last_dir(zero_first), {1.0f, 0.0f}, kDirTol));
    const std::vector<V2> one{{1.0f, 1.0f}};
    CHECK(literal_first_dir(one) == V2{} && literal_last_dir(one) == V2{});
}

// cmb2 t01 (BKR1 Q7 (c) [H]): the slot leg's reach. Open 40 x 20 grid, class mask Clear; G = (100, 100), Q = (400, 100).
// (a) a cell on the line blocked after the regions were built: G and Q still share a region -> q = rho (300), no walk;
// (b) the regions rebuilt: different regions -> halving down to pieces < 40, the walk stops at the blocked cell's entry
//     (cell 12 spans x 230 .. 250: q = 130); (c) G's own cell blocked -> 0; (d) G off the grid -> 0; (e) all clear -> 300.
void test_slot_leg_reach() {
    ::alamo::test::section("slot_leg_reach");
    PassabilityGrid g;
    g.init(40, 20);
    const uint32_t masks[] = {kPassClear};
    RegionMap open;
    open.build(g, masks);
    const V2 G{100.0f, 100.0f}, Q{400.0f, 100.0f};
    const bool same = open.region_at(5, 5) >= 0 && open.region_at(5, 5) == open.region_at(20, 5);
    CHECK(same);
    const float clear = slot_leg_reach(g, open, G, Q, kPassClear);
    CHECK(clear == 300.0f);
    g.set_base(12, 5, kPassObstacle);
    const float shortcut = slot_leg_reach(g, open, G, Q, kPassClear);
    CHECK(shortcut == 300.0f);
    RegionMap rebuilt;
    rebuilt.build(g, masks);
    CHECK(rebuilt.region_at(5, 5) != rebuilt.region_at(20, 5));
    const float walked = slot_leg_reach(g, rebuilt, G, Q, kPassClear);
    CHECK(std::fabs(walked - 130.0f) < 1e-3f);
    g.set_base(5, 5, kPassObstacle);
    RegionMap blocked;
    blocked.build(g, masks);
    const float at_once = slot_leg_reach(g, blocked, G, Q, kPassClear);
    CHECK(at_once == 0.0f);
    const float off = slot_leg_reach(g, blocked, {-100.0f, 100.0f}, Q, kPassClear);
    CHECK(off == 0.0f);
    std::printf("slot leg reach: same region %d, clear %.4f, blocked cell inside one region %.4f, regions rebuilt %.4f, "
                "G blocked %.4f, G off the grid %.4f\n",
                same ? 1 : 0, static_cast<double>(clear), static_cast<double>(shortcut), static_cast<double>(walked),
                static_cast<double>(at_once), static_cast<double>(off));
}

// ================================================================ s78n t25.2: MovementSystem scenes (MOVEMENT §4.3.2)
// Open grid of 100 x 60 cells; every scene is translated by kO = (100, 600) (the spec's worked case has the attacker at
// the origin). Attackers are vehicles with foot half extents 15 x 15 (HX = HY = 15). The fire hook is geometric:
// |p - C| <= engage (the host's real one is CombatSystem::can_hit_from, t25.3).
constexpr V2 kO{100.0f, 600.0f};

PassabilityGrid scene_grid() {
    PassabilityGrid g;
    g.init(100, 60);
    return g;
}

void scene_system(MovementSystem& sys) {
    sys.set_grid(scene_grid());
    sys.set_height_fn([](float, float) { return 0.0f; });
}

UnitDesc attacker(ObjectId id, V2 pos, float half = 15.0f) {
    UnitDesc d;
    d.id = id;
    d.pos = pos;
    d.max_speed = 1.0f;
    d.turn_rate = 6.0f;
    d.alt_max_speed = 1.0f;
    d.alt_turn_rate = 6.0f;
    d.accel = d.decel = 0.05f;
    d.movement_class = 2;
    d.collision_class = kUccVehicle;
    d.radius = 12.0f;
    d.hard_x = half;
    d.hard_y = half;
    d.owner = 1;
    d.type_name = "B5_ATTACKER";
    return d;
}

LandAttackUnit entry(ObjectId id, float engage, bool in_range = false) {
    LandAttackUnit e;
    e.id = id;
    e.range = engage;
    e.engage = engage;
    e.in_range = in_range;
    return e;
}

MoveOrder attack_order(std::vector<ObjectId> ids, ObjectId target, V2 c, float t_half, float engage, bool in_range = false) {
    MoveOrder o;
    o.units = ids;
    o.destination = c;
    o.attack.target = target;
    o.attack.c = c;
    o.attack.g = c;
    o.attack.t_hx = o.attack.t_hy = t_half;
    for (const ObjectId id : ids) o.attack.units.push_back(entry(id, engage, in_range));
    return o;
}

void geometric_fire(MovementSystem& sys, V2 c, float engage) {
    alamo::test::set_fire_test<V2>(alamo::test::fake_world(sys), [c, engage](ObjectId, V2 p, ObjectId, bool, V2, float) { return distance(p, c) <= engage; });
}

// §4.3.2 item 9, the unit case: one attacker at the origin, a unit with half extents 5 standing at (1000, 0), engage
// 250 + 5 = 255. R = 255, h = HX = 15 -> ring 240; the first try puts it at theta 0. Plan: G = (1000, 0), v = (1, 0),
// Q = G + 240 rot(-v, 0) = (760, 0), line clear -> q = 240, Q' = (760, 0), the second path start -> Q' points the same way:
// taken, path (0,0) -> (760,0) -> (1000,0), L = 1000. Trim (one member at depth 0): s = 1000 .. 750 pass (|p - C| = 250 <=
// 255), 740 fails (260) -> keep 750: goal (750, 0) (hand).
// rho is 240 to float rounding (the union box is taken on unit(C - centroid): HX = 15 x |fwd . axis| = 15 - 1 ulp-ish).
void test_scene_unit_target() {
    ::alamo::test::section("scene_unit_target");
    MovementSystem sys{MovementConfig{}};
    scene_system(sys);
    CHECK(sys.add_unit(attacker(10, kO)));
    UnitDesc t = attacker(900, kO + V2{1000.0f, 0.0f}, 5.0f);
    t.owner = 2;
    CHECK(sys.add_unit(t));
    const V2 c = kO + V2{1000.0f, 0.0f};
    geometric_fire(sys, c, 255.0f);
    SimRng rng(7);
    sys.move(attack_order({10}, 900, c, 5.0f, 255.0f), rng, 1);
    const UnitView v = sys.view(10);
    CHECK(v.atk_theta == 0.0f && close_to(v.atk_rho, 240.0f, 1e-3f) && v.atk_form == v.form_id && v.atk_form != 0 && v.atk_target == 900);
    CHECK(sys.stats().attack_orders == 1 && sys.stats().attack_slotted == 1 && sys.stats().attack_legs == 1 &&
          sys.stats().attack_leg_refused == 0 && sys.stats().attack_trims == 1);
    CHECK(close2(v.goal, kO + V2{750.0f, 0.0f}, 0.01f) && v.has_goal && !v.arrived);
    CHECK(close_to(sys.stats().attack_trim_sum, 250.0f, 0.01f));
    // the target is not moved and has no block
    CHECK(sys.view(900).atk_form == 0 && sys.view(900).atk_rho == 0.0f);
    std::printf("unit target: theta %.7f rho %.4f goal (%.4f, %.4f), legs %u\n", static_cast<double>(v.atk_theta),
                static_cast<double>(v.atk_rho), static_cast<double>(v.goal.x - kO.x), static_cast<double>(v.goal.y - kO.y),
                sys.stats().attack_legs);
}

// §4.3.2 item 9, the structure case: the target's cells x = 53 .. 57, y = 28 .. 32 (world (1000, 0) +- 50 in the scene
// frame) stamped impassable, half extents 40 x 40, engage 250 + 40 = 290. The line P -> C ends on the stamped cell for
// every P: no slot (rho 0). The plan's G is re-validated to the ring cell of the lead's zone nearest the lead: (940, 0)
// (§4.3.1 item 7); without a fire hook the goal is that point. Trim: |p - C| <= 290 down to s = 710 (p.x = 710), 700 fails
// -> goal (710, 0) (hand: a single member at depth 0; the squad's 730 of the spec is its rear row, t25.1).
void test_scene_structure() {
    ::alamo::test::section("scene_structure");
    for (const bool hook : {false, true}) {
        MovementSystem sys{MovementConfig{}};
        scene_system(sys);
        for (int32_t y = 28; y <= 32; ++y)
            for (int32_t x = 53; x <= 57; ++x) sys.grid().set_base(x, y, kPassImpassable);
        CHECK(sys.add_unit(attacker(10, kO)));
        const V2 c = kO + V2{1000.0f, 0.0f};
        if (hook) geometric_fire(sys, c, 290.0f);
        SimRng rng(7);
        sys.move(attack_order({10}, 901, c, 40.0f, 290.0f), rng, 1);
        const UnitView v = sys.view(10);
        CHECK(v.atk_rho == 0.0f && v.atk_theta == 0.0f && v.atk_form != 0 && v.atk_target == 901);
        CHECK(sys.stats().attack_unslotted == 1 && sys.stats().attack_unslotted_cell == 1 && sys.stats().attack_slotted == 0);
        CHECK(sys.stats().attack_legs == 0 && sys.stats().attack_leg_refused == 0);
        const V2 want = kO + (hook ? V2{710.0f, 0.0f} : V2{940.0f, 0.0f});
        CHECK(close2(v.goal, want, 0.01f) && sys.grid().passable_world(v.goal, sys.mask_of(10)));
        // the unit walks there and stops beside the footprint (never inside it)
        for (uint32_t f = 1; f < 1500 && sys.view(10).has_goal; ++f) sys.tick(f, rng);
        CHECK(sys.view(10).arrived && distance(sys.view(10).pos, want) < 1.0f);
        std::printf("structure (%s hook): rho %.1f goal (%.4f, %.4f), arrived %d\n", hook ? "with" : "no",
                    static_cast<double>(v.atk_rho), static_cast<double>(v.goal.x - kO.x), static_cast<double>(v.goal.y - kO.y),
                    sys.view(10).arrived ? 1 : 0);
    }
}

// Two formations 300 apart across the approach (beyond the recruitment distance 100): the order's L holds both, R = 255,
// one ring 240 (k = 2: h = 15, 255 - 30 >= r_T). Left-most first on the right-hand normal of d0: the y = +150 one (left of
// an approach heading +x) is index 0, the y = -150 one the middle m = 1 at 2 step(15, 0) = +0.0625102; its left neighbour
// at 0.0625102 - 2 step(15, 15) = -0.0625713 (hand, t25.1). The slot points are a chord of 30 = HY + HY apart.
void test_scene_two_formations() {
    ::alamo::test::section("scene_two_formations");
    MovementSystem sys{MovementConfig{}};
    scene_system(sys);
    CHECK(sys.add_unit(attacker(10, kO + V2{0.0f, -150.0f})));
    CHECK(sys.add_unit(attacker(11, kO + V2{0.0f, 150.0f})));
    UnitDesc t = attacker(900, kO + V2{1000.0f, 0.0f}, 5.0f);
    t.owner = 2;
    CHECK(sys.add_unit(t));
    const V2 c = kO + V2{1000.0f, 0.0f};
    SimRng rng(7);
    sys.move(attack_order({10, 11}, 900, c, 5.0f, 255.0f), rng, 1);
    const UnitView a = sys.view(10), b = sys.view(11);
    CHECK(a.form_id != b.form_id && a.atk_form == a.form_id && b.atk_form == b.form_id);
    CHECK(close_to(a.atk_rho, 240.0f, 1e-3f) && a.atk_rho == b.atk_rho && sys.stats().attack_slotted == 2);
    CHECK(close_to(a.atk_theta, 0.0625102f, kTol) && close_to(b.atk_theta, -0.0625713f, kTol));
    // the slot points around C on the reference approach's axis are 30 apart (touching slot rectangles, no overlap)
    // (no hook: the goals are G for both; the leg is laid on each formation's own approach)
    std::printf("two formations: theta %.7f / %.7f, rho %.1f / %.1f, legs %u refused %u\n", static_cast<double>(a.atk_theta),
                static_cast<double>(b.atk_theta), static_cast<double>(a.atk_rho), static_cast<double>(b.atk_rho),
                sys.stats().attack_legs, sys.stats().attack_leg_refused);
    CHECK(sys.stats().attack_legs + sys.stats().attack_leg_refused == 2);
}

// cmb2 t02 (BKR2 Q7 item 3 [H]): the reference formation is the one nearest the mean of the formations' points by the 3-D
// distance (strict <, first wins). Points (0, -150), (0, 0), (0, 150): flat, the middle one (index 1) is at the mean. With
// the middle one 400 up the mean z is 133.3: index 1 is 266.7 away, 0 and 2 sqrt(150^2 + 133.3^2) = 200.7, so 0 (the
// first of the tie) - a 2-D distance would keep 1.
void test_reference_3d() {
    ::alamo::test::section("reference_3d");
    const V2 xy[] = {{0.0f, -150.0f}, {0.0f, 0.0f}, {0.0f, 150.0f}};
    const float flat[] = {0.0f, 0.0f, 0.0f}, hill[] = {0.0f, 400.0f, 0.0f}, low[] = {50.0f, 0.0f, 0.0f};
    const size_t a = attack_reference_index(xy, flat), b = attack_reference_index(xy, hill), c = attack_reference_index(xy, low);
    CHECK(a == 1 && b == 0 && c == 1);
    std::printf("reference 3-D: flat %zu, middle 400 up %zu, first 50 up %zu\n", a, b, c);
}

// cmb2 t03 (BKR2 Q7 item 6 [H]): a failed attack plan is reported to the host (attack_plan_failed), which keeps the block and
// retries after 60 frames. The plan fails when G cannot be re-validated against the lead's zone (0x50f480: no cell of its
// zone within 29 rings): the lead stands on an obstacle cell (so the composition's check, which needs a passable seed cell,
// is skipped) and G is 3000 to the right of the 100-cell grid. The open lead with G on the grid plans; the host clears the
// list before each order.
void test_scene_plan_failure() {
    ::alamo::test::section("scene_plan_failure");
    bool failed[2] = {}, moving[2] = {};
    for (int off = 0; off < 2; ++off) {
        MovementSystem sys{MovementConfig{}};
        scene_system(sys);
        if (off) sys.grid().set_base(world_to_cell(kO.x), world_to_cell(kO.y), kPassObstacle);
        CHECK(sys.add_unit(attacker(10, kO)));
        const V2 c = kO + V2{off ? 4000.0f : 1000.0f, 0.0f};
        SimRng rng(7);
        sys.clear_attack_plan_failures();
        sys.move(attack_order({10}, 900, c, 5.0f, 255.0f), rng, 1);
        failed[off] = sys.attack_plan_failed(10);
        moving[off] = sys.view(10).has_goal;
        sys.clear_attack_plan_failures();
        CHECK(!sys.attack_plan_failed(10));
    }
    CHECK(!failed[0] && failed[1] && moving[0]);
    std::printf("plan failure: G on the grid failed %d (moving %d), G off the grid failed %d (moving %d)\n", failed[0] ? 1 : 0,
                moving[0] ? 1 : 0, failed[1] ? 1 : 0, moving[1] ? 1 : 0);
    // mov2 t12 (BKR2 Q7 item 6 [H]): a failed plan sets no path - a unit walking a move keeps its goal, its path and
    // its speed (before t12 it was stopped: no goal, failed). The lead on the obstacle cell holds a plain move (it cannot
    // leave the cell, speed 0) when the attack order with G off the grid comes: the plan fails, the move order stays.
    {
        MovementSystem sys{MovementConfig{}};
        scene_system(sys);
        sys.grid().set_base(world_to_cell(kO.x), world_to_cell(kO.y), kPassObstacle);
        CHECK(sys.add_unit(attacker(10, kO)));
        SimRng rng(8);
        MoveOrder mv;
        mv.units = {10};
        mv.destination = kO + V2{0.0f, 300.0f};
        sys.move(mv, rng, 1);
        for (uint32_t f = 1; f <= 30; ++f) sys.tick(f, rng, serial_for);
        const UnitView before = sys.view(10);
        sys.clear_attack_plan_failures();
        sys.move(attack_order({10}, 900, before.pos + V2{4000.0f, 0.0f}, 5.0f, 255.0f), rng, 31);
        const UnitView after = sys.view(10);
        const bool kept_failed = sys.attack_plan_failed(10);
        std::printf("plan failure keeps the walk: failed %d, has_goal %d -> %d, speed %.3f -> %.3f, failed flag %d\n",
                    kept_failed ? 1 : 0, before.has_goal ? 1 : 0, after.has_goal ? 1 : 0, static_cast<double>(before.speed),
                    static_cast<double>(after.speed), after.failed ? 1 : 0);
        CHECK(kept_failed && before.has_goal && after.has_goal && !after.failed && after.speed == before.speed);
        CHECK(after.atk_target == 900);
    }
}

// the two-formation scene with both leads standing on their cell centres ((100, 440) and (100, 760) from
// kO: cell centres are at 20 x the cell index). attack_slots takes d0 from the first non-zero segment (first_dir, s78o), so
// the ring order is the left-most first on its right-hand normal: the y = +160 formation (11) index 0, the y = -160 one
// (10) the middle at 2 step(15, 0) = +0.0625102, 11 at -0.0625713, as the off-centre scene. With d0 = (0, 0) every
// projection would tie and the id order would put 10 left (the thetas swap).
// A zero first segment does not occur today: find_land_path drops it (region_astar's std::unique; cell_astar never emits
// the start cell's centre; a blocked start's escape leg is non-zero). The path checks below pin that, so the scene's
// thetas catch a d0 = normalize(path[1] - path[0]) only once a path with a repeated start can be made.
void test_scene_zero_first_segment() {
    ::alamo::test::section("scene_zero_first_segment");
    MovementSystem sys{MovementConfig{}};
    scene_system(sys);
    CHECK(sys.add_unit(attacker(10, kO + V2{0.0f, -160.0f})));
    CHECK(sys.add_unit(attacker(11, kO + V2{0.0f, 160.0f})));
    UnitDesc t = attacker(900, kO + V2{1000.0f, 0.0f}, 5.0f);
    t.owner = 2;
    CHECK(sys.add_unit(t));
    const V2 c = kO + V2{1000.0f, 0.0f};
    SimRng rng(7);
    sys.move(attack_order({10, 11}, 900, c, 5.0f, 255.0f), rng, 1);
    const UnitView a = sys.view(10), b = sys.view(11);
    CHECK(a.form_id != b.form_id && a.atk_form == a.form_id && b.atk_form == b.form_id);
    CHECK(close_to(a.atk_rho, 240.0f, 1e-3f) && a.atk_rho == b.atk_rho && sys.stats().attack_slotted == 2);
    CHECK(close_to(a.atk_theta, 0.0625102f, kTol) && close_to(b.atk_theta, -0.0625713f, kTol));
    // the lead's own path from its cell centre, region A* (smoothed) and cell A* (unsmoothed): no zero first segment
    for (const bool cell : {false, true}) {
        LandPathScratch sc;
        LandPathRequest q;
        q.start = kO + V2{0.0f, -160.0f};
        q.goal = c;
        q.mask = sys.mask_of(10);
        q.smooth = !cell;
        q.use_cell_astar = cell;
        LandPath p;
        CHECK(find_land_path(sys.grid(), sys.regions(), q, sc, p) && p.points.size() >= 2 && p.points[0] == q.start);
        CHECK(p.points.size() >= 2 && length_sq(p.points[1] - p.points[0]) > 0.0f);
    }
    std::printf("zero first segment: theta %.7f / %.7f, rho %.1f / %.1f\n", static_cast<double>(a.atk_theta),
                static_cast<double>(b.atk_theta), static_cast<double>(a.atk_rho), static_cast<double>(b.atk_rho));
}

// The slot test's object rule (§4.3.2 item 5 step 4): a standing vehicle with half extents 2 x 2 on the theta 0 slot point
// (760, 0): (2 + 5)^2 = 49 >= 0.15 x 15 x 15 = 33.75 fails theta 0; at +-5 deg the member rectangle (20 x 20) still
// overlaps its 7 x 7 (lateral 240 sin 5 deg = 20.9 < 27), at +10 deg (41.7) it is clear -> theta 0.1745329 (hand). A
// blocker with a path record (a goal) is not counted -> theta 0; one without a locomotor counts even with a goal; a
// 0.5 x 0.5 blocker: 5.5^2 = 30.25 < 33.75 passes -> theta 0.
void test_scene_blockers() {
    ::alamo::test::section("scene_blockers");
    const V2 c = kO + V2{1000.0f, 0.0f};
    const V2 slot0 = kO + V2{760.0f, 0.0f};
    struct Case {
        const char* name;
        float half;
        bool moving;
        bool no_loco;
        float want;
    };
    const Case cases[] = {{"standing 2x2", 2.0f, false, false, 10.0f * kDegToRad},
                          {"moving 2x2", 2.0f, true, false, 0.0f},
                          {"no locomotor 2x2 with a goal", 2.0f, true, true, 10.0f * kDegToRad},
                          {"standing 0.5x0.5", 0.5f, false, false, 0.0f}};
    for (const Case& k : cases) {
        MovementSystem sys{MovementConfig{}};
        scene_system(sys);
        CHECK(sys.add_unit(attacker(10, kO)));
        UnitDesc t = attacker(900, c, 5.0f);
        t.owner = 2;
        CHECK(sys.add_unit(t));
        UnitDesc bl = attacker(50, slot0, k.half);
        bl.owner = 3;
        bl.no_locomotor = k.no_loco;
        CHECK(sys.add_unit(bl));
        SimRng rng(7);
        if (k.moving) {
            MoveOrder m;
            m.units = {50};
            m.destination = kO + V2{760.0f, 400.0f};
            sys.move(m, rng, 1);
            CHECK(sys.view(50).has_goal);
        }
        sys.move(attack_order({10}, 900, c, 5.0f, 255.0f), rng, 1);
        const UnitView v = sys.view(10);
        CHECK(close_to(v.atk_rho, 240.0f, 1e-3f) && close_to(v.atk_theta, k.want, 1e-6f));
        std::printf("blocker %s: theta %.7f (want %.7f)\n", k.name, static_cast<double>(v.atk_theta), static_cast<double>(k.want));
    }
}

// Item 6 first bullet: every member can fire from where it stands -> no path, has_goal false, arrived, the block kept
// (not in L: no slot test). A unit that was moving keeps its speed and brakes through End Move (halt()).
void test_scene_all_in_range() {
    ::alamo::test::section("scene_all_in_range");
    MovementSystem sys{MovementConfig{}};
    scene_system(sys);
    CHECK(sys.add_unit(attacker(10, kO)));
    UnitDesc t = attacker(900, kO + V2{400.0f, 0.0f}, 5.0f);
    t.owner = 2;
    CHECK(sys.add_unit(t));
    SimRng rng(7);
    MoveOrder m;
    m.units = {10};
    m.destination = kO + V2{300.0f, 0.0f};
    sys.move(m, rng, 1);
    uint32_t f = 1;
    for (; f < 400 && !(sys.view(10).speed > 0.5f); ++f) sys.tick(f, rng);
    const float v0 = sys.view(10).speed;
    CHECK(v0 > 0.5f);
    const V2 c = sys.view(10).pos + V2{200.0f, 0.0f};  // the target point within 255 of the mover
    geometric_fire(sys, c, 255.0f);
    sys.move(attack_order({10}, 900, c, 5.0f, 255.0f, true), rng, f);
    const UnitView v = sys.view(10);
    CHECK(!v.has_goal && v.arrived && v.atk_form != 0 && v.atk_rho == 0.0f && v.speed == v0);
    CHECK(sys.stats().attack_stops == 1 && sys.stats().attack_in_range == 1 && sys.stats().attack_slotted == 0);
    uint32_t braked = 0;
    for (; f < 800 && sys.view(10).speed > 0.0f; ++f, ++braked) sys.tick(f, rng);
    CHECK(sys.view(10).speed == 0.0f && braked > 2 && !sys.view(10).has_goal && sys.view(10).atk_form == v.atk_form);
    std::printf("all in range: stopped at speed %.3f, braked %u frames\n", static_cast<double>(v0), braked);
}

// Item 8: a re-plan keeps the slot (bit-identical theta / rho), the formation (atk_form) and runs no slot test, no
// composition and no RNG draw; the goal follows the new C.
void test_scene_replan() {
    ::alamo::test::section("scene_replan");
    MovementSystem sys{MovementConfig{}};
    scene_system(sys);
    CHECK(sys.add_unit(attacker(10, kO)));
    UnitDesc t = attacker(900, kO + V2{1000.0f, 0.0f}, 5.0f);
    t.owner = 2;
    CHECK(sys.add_unit(t));
    V2 c = kO + V2{1000.0f, 0.0f};
    geometric_fire(sys, c, 255.0f);
    SimRng rng(7);
    sys.move(attack_order({10}, 900, c, 5.0f, 255.0f), rng, 1);
    for (uint32_t f = 1; f < 120; ++f) sys.tick(f, rng);
    const UnitView a = sys.view(10);
    const MovementStats s0 = sys.stats();
    c = c + V2{0.0f, 200.0f};
    CHECK(sys.teleport(900, c, 0.0f, 0.0f, 120));
    geometric_fire(sys, c, 255.0f);
    MoveOrder o = attack_order({10}, 900, c, 5.0f, 255.0f);
    o.attack.replan = true;
    const SimRng before = rng;
    const size_t pend = sys.pending_compositions();
    sys.move(o, rng, 120);
    const UnitView b = sys.view(10);
    CHECK(rng == before && sys.pending_compositions() == pend);
    CHECK(b.atk_theta == a.atk_theta && b.atk_rho == a.atk_rho && b.atk_form == a.atk_form && b.form_id == a.atk_form);
    CHECK(sys.stats().attack_slotted == s0.attack_slotted && sys.stats().attack_replans == 1 && sys.stats().attack_orders == 1);
    CHECK(b.has_goal && distance(b.goal, c) <= 255.0f + 0.01f && !(b.goal == a.goal) && b.start_frame == 120);
    std::printf("re-plan: theta %.7f rho %.1f kept, goal (%.2f, %.2f) -> (%.2f, %.2f)\n", static_cast<double>(b.atk_theta),
                static_cast<double>(b.atk_rho), static_cast<double>(a.goal.x), static_cast<double>(a.goal.y),
                static_cast<double>(b.goal.x), static_cast<double>(b.goal.y));
}

// s78n t26 review round 3 (FIGHTER_FLYING §4.11 E [H]: c = 0x40edd0 is false when the object is hidden for members[0]'s
// owner, or stealthed and members[0]'s type lacks Target_Stealth_Units; MOVEMENT §4.3.2 item 6 needs c true): the
// scene_all_in_range mover (the target point 200 away, the fire hook true) with LandAttack::unseen set gets no item-6 stop -
// a path and a goal, attack_stops 0; unset, the stop takes it.
void test_scene_unseen() {
    ::alamo::test::section("scene_unseen");
    for (const bool unseen : {false, true}) {
        MovementSystem sys{MovementConfig{}};
        scene_system(sys);
        CHECK(sys.add_unit(attacker(10, kO)));
        UnitDesc t = attacker(900, kO + V2{200.0f, 0.0f}, 5.0f);
        t.owner = 2;
        CHECK(sys.add_unit(t));
        const V2 c = kO + V2{200.0f, 0.0f};
        geometric_fire(sys, c, 255.0f);
        SimRng rng(7);
        MoveOrder o = attack_order({10}, 900, c, 5.0f, 255.0f, true);
        o.attack.unseen = unseen;
        sys.move(o, rng, 1);
        const UnitView v = sys.view(10);
        CHECK(v.has_goal == unseen && sys.stats().attack_stops == (unseen ? 0u : 1u) && v.atk_form != 0 && v.atk_target == 900);
        std::printf("unseen %d: goal %d, item-6 stops %u\n", unseen ? 1 : 0, v.has_goal ? 1 : 0, sys.stats().attack_stops);
    }
}

// #89 (FLYING_LOCOMOTOR vf +0x238 = 0x18cec0, returns 2 [H]; Walk 0x18ceb0 returns 1): an air-led land formation's type
// (0x43c1b0 stores the seed locomotor's vf +0x238 as the formation type, F +0x218) is 2. 0x417520 runs its land branch
// (the slot leg, the fire trim, the formation path) only for type 1, and 0x41c1a0's item-6 stop only for type 1; the type-2
// branch returns 0 at the order (reason < 2). So two flying attackers ordered onto a standing unit 1000 away get no
// item-6 stop, no slot leg and no formation path; two ground attackers (the control) do. Also with the target 200 away,
// in range of both: the ground pair stops (item 6), the flying pair does not.
void test_scene_air_lead() {
    ::alamo::test::section("scene_air_lead");
    for (const float dist : {1000.0f, 200.0f})
        for (const bool air : {false, true}) {
            MovementSystem sys{MovementConfig{}};
            scene_system(sys);
            UnitDesc a = attacker(10, kO);
            UnitDesc b = attacker(11, kO + V2{0.0f, 50.0f});
            if (air) a.locomotor = b.locomotor = LocomotorKind::Flying;
            CHECK(sys.add_unit(a));
            CHECK(sys.add_unit(b));
            const V2 c = kO + V2{dist, 0.0f};
            UnitDesc t = attacker(900, c, 5.0f);
            t.owner = 2;
            CHECK(sys.add_unit(t));
            geometric_fire(sys, c, 300.0f);
            SimRng rng(7);
            sys.move(attack_order({10, 11}, 900, c, 5.0f, 300.0f, dist < 500.0f), rng, 1);
            const MovementStats& s = sys.stats();
            const uint32_t legs = s.attack_legs + s.attack_leg_refused;
            if (air)
                CHECK(s.attack_stops == 0 && legs == 0 && s.formation_paths == 0 && sys.view(10).has_goal && sys.view(11).has_goal);
            else if (dist < 500.0f)
                CHECK(s.attack_stops >= 1 && !sys.view(10).has_goal && !sys.view(11).has_goal);
            else
                CHECK(s.attack_stops == 0 && legs > 0 && s.formation_paths == 1);
            std::printf("%s pair, target %.0f away: item-6 stops %u, slot legs %u, formation paths %u\n", air ? "flying" : "ground",
                        static_cast<double>(dist), s.attack_stops, legs, s.formation_paths);
        }
}

// #648 (#482 slice 1, 0x417520's type-2 branch [H]): behind MovementConfig::air_formation_approach, two flying attackers
// ordered onto a standing unit 1000 away (half extents 5) and then re-planned (LandAttack::replan: the formation update that
// follows, reason >= 2) both get the formation goal P = G + unit(C - lead) x max(hx, hy) = C + (5, 0), clamped to the
// land air box, and re-plan. Flag off (the default): the re-plan sets no type-2 goal (the goals before #648).
void test_scene_air_type2() {
    ::alamo::test::section("scene_air_type2");
    for (const bool on : {false, true}) {
        MovementConfig cfg;
        cfg.air_formation_approach = on;
        MovementSystem sys{cfg};
        scene_system(sys);
        UnitDesc a = attacker(10, kO);
        UnitDesc b = attacker(11, kO + V2{0.0f, 50.0f});
        a.locomotor = b.locomotor = LocomotorKind::Flying;
        CHECK(sys.add_unit(a));
        CHECK(sys.add_unit(b));
        const V2 c = kO + V2{1000.0f, 0.0f};
        UnitDesc t = attacker(900, c, 5.0f);
        t.owner = 2;
        CHECK(sys.add_unit(t));
        geometric_fire(sys, c, 300.0f);
        SimRng rng(7);
        sys.move(attack_order({10, 11}, 900, c, 5.0f, 300.0f), rng, 1);
        CHECK(sys.stats().air_formation_goals == 0);  // the order itself (reason 1): no type-2 goal
        MoveOrder re = attack_order({10, 11}, 900, c, 5.0f, 300.0f);
        re.attack.replan = true;
        sys.move(re, rng, 2);
        const V2 lead = sys.view(10).pos;
        const V2 d = c - lead;
        const float len = std::sqrt(d.x * d.x + d.y * d.y);
        const V2 p = c + V2{d.x * 5.0f / len, d.y * 5.0f / len};
        const UnitView v10 = sys.view(10), v11 = sys.view(11);
        const bool at_p = v10.has_goal && v11.has_goal && distance(v10.goal, p) < 1e-3f && distance(v11.goal, p) < 1e-3f;
        if (on)
            CHECK(sys.stats().air_formation_goals == 1 && at_p);
        else
            CHECK(sys.stats().air_formation_goals == 0 && !at_p);
        if (on) {  // a staged G (the host's 0x40e260, G != C): P = G + unit(C - lead) x 5 (G the base, C the direction)
            MoveOrder st = attack_order({10, 11}, 900, c, 5.0f, 300.0f);
            st.attack.replan = true;
            st.attack.g = c + V2{-200.0f, 120.0f};
            sys.move(st, rng, 2);
            const V2 ps = st.attack.g + V2{d.x * 5.0f / len, d.y * 5.0f / len};
            CHECK(distance(sys.view(10).goal, ps) < 1e-3f && distance(sys.view(11).goal, ps) < 1e-3f);
        }
        if (on) {  // the members re-plan on the land air path and fly toward P
            const uint64_t planned = sys.stats().paths_planned;
            const float d0 = distance(v10.pos, p);
            for (uint32_t f = 2; f < 300; ++f) sys.tick(f, rng);
            CHECK(sys.stats().paths_planned > planned && distance(sys.view(10).pos, p) < d0 - 100.0f);
        }
        std::printf("flying pair re-planned, air_formation_approach %d: type-2 goals %u, both at P (%.1f, %.1f) %d\n", on ? 1 : 0,
                    sys.stats().air_formation_goals, static_cast<double>(p.x), static_cast<double>(p.y), at_p ? 1 : 0);
    }
}

// #649 (#482 slice 2, 0x417520's speed fit [H]): the lead at the origin heading +x at cruise 10, turn rate 2 deg / frame
// (R = 10 / (0.017453 x 2) = 286.5). A goal inside the left turn circle (0, 300): one pass gives v x 0.9 x 300 / 2R, and it
// settles there. Branch 2 (accel 1, the goal 300 ahead): x0.9 steps while 300 < R(v) + v^2 / a: 10 -> 9 -> 8.1; with
// turn rate 0.5, accel 0.5, 100 ahead the steps run out under 0.1 x cruise. A goal behind and near (-50, 0): the 0.1 x
// cruise floor. Outside both (2000 ahead), under 40 away, a TEAM lead (the behind case, accel 0): no fit (cruise).
void test_air_speed_fit() {
    ::alamo::test::section("speed_fit");
    SpeedFit in;
    in.yaw_deg = 0.0f;
    in.speed = 10.0f;
    in.cruise = 10.0f;
    in.turn_rate = 2.0f;
    const float r = 10.0f / (0.017453292f * 2.0f);
    in.goal = {0.0f, 300.0f};
    const float circle = speed_fit(in);
    CHECK(std::fabs(circle - 10.0f * 0.9f * 300.0f / (2.0f * r)) < 1e-3f);
    in.goal = {300.0f, 0.0f};
    const float ahead0 = speed_fit(in);
    CHECK(ahead0 == 10.0f);  // ahead, accel 0: no fit
    in.accel = 1.0f;
    const float steps = speed_fit(in);
    CHECK(std::fabs(steps - 8.1f) < 1e-3f);
    // branch 2 runs out of steps (turn rate 0.5, accel 0.5, 100 ahead): 10 x 0.9^22 (the first step below 0.1 x cruise),
    // then a second pass from there settles at 10 x 0.9^24, under the 0.1 x cruise floor of branch 1
    in.turn_rate = 0.5f;
    in.accel = 0.5f;
    in.goal = {100.0f, 0.0f};
    const float below = speed_fit(in);
    CHECK(below < 1.0f && std::fabs(below - 10.0f * static_cast<float>(std::pow(0.9, 24))) < 1e-3f);
    in.turn_rate = 2.0f;
    in.accel = 1.0f;
    in.goal = {2000.0f, 0.0f};
    const float far = speed_fit(in);
    CHECK(far == 10.0f);
    in.accel = 0.0f;
    in.goal = {-50.0f, 0.0f};
    const float behind = speed_fit(in);
    CHECK(std::fabs(behind - 1.0f) < 1e-4f);
    in.team = true;
    const float team = speed_fit(in);
    CHECK(team == 10.0f);
    in.team = false;
    in.goal = {0.0f, 30.0f};
    const float near = speed_fit(in);
    CHECK(near == 10.0f);
    std::printf("speed fit (cruise 10, R %.1f): in the circle %.3f, ahead %.3f / accel 1 %.3f, below the floor %.4f, far %.3f, behind %.3f, team %.3f, "
                "under 40 %.3f\n",
                static_cast<double>(r), static_cast<double>(circle), static_cast<double>(ahead0), static_cast<double>(steps),
                static_cast<double>(below), static_cast<double>(far), static_cast<double>(behind), static_cast<double>(team), static_cast<double>(near));
}

// #649 in the system: the scene_air_type2 pair (flag on) re-planned onto a standing unit 60 away with a slow acceleration
// (0.01) gets a speed fit on both members; the air request carries it (its speed is the fit, below the cruise speed, a
// x0.9 step of it), and the plan clears it. The target 1000 away: no fit. Flag off: none.
void test_scene_air_speed_fit() {
    ::alamo::test::section("scene_air_speed_fit");
    for (const int k : {0, 1, 2}) {  // 0: flag off, near; 1: on, near; 2: on, far
        MovementConfig cfg;
        cfg.air_formation_approach = k != 0;
        MovementSystem sys{cfg};
        scene_system(sys);
        UnitDesc a = attacker(10, kO);
        UnitDesc b = attacker(11, kO + V2{0.0f, 50.0f});
        a.locomotor = b.locomotor = LocomotorKind::Flying;
        a.accel = a.decel = b.accel = b.decel = 0.01f;
        CHECK(sys.add_unit(a));
        CHECK(sys.add_unit(b));
        const V2 c = kO + V2{k == 2 ? 1000.0f : 60.0f, 0.0f};
        UnitDesc t = attacker(900, c, 5.0f);
        t.owner = 2;
        CHECK(sys.add_unit(t));
        geometric_fire(sys, c, 300.0f);
        SimRng rng(7);
        sys.move(attack_order({10, 11}, 900, c, 5.0f, 300.0f), rng, 1);
        SpaceRequest q0;
        CHECK(sys.air_request(10, 1, q0));
        MoveOrder re = attack_order({10, 11}, 900, c, 5.0f, 300.0f);
        re.attack.replan = true;
        sys.move(re, rng, 2);
        SpaceRequest q;
        CHECK(sys.air_request(10, 2, q));
        const float f10 = sys.view(10).air_fit, f11 = sys.view(11).air_fit;
        const double steps = f10 < 1.0e38f ? std::log(static_cast<double>(f10 / q0.speed)) / std::log(0.9) : 0.0;
        if (k == 1) {
            CHECK(sys.stats().air_speed_fits >= 1 && sys.stats().air_speed_fits == sys.stats().air_formation_goals);
            CHECK(f10 < q0.speed && f11 < q0.speed);  // both members fitted (near the target each is its own lead)
            CHECK(q.speed == f10);                    // the request carries the fit
            CHECK(std::fabs(steps - std::round(steps)) < 1e-3);  // a x0.9 step of the cruise speed
        } else {
            CHECK(sys.stats().air_speed_fits == 0 && f10 >= 1.0e38f && f11 >= 1.0e38f && q.speed == q0.speed);
        }
        sys.tick(2, rng);
        CHECK(sys.view(10).air_fit == f10);  // kept (saved) until the plan: the order batch starts it at frame 61
        const uint64_t planned = sys.stats().paths_planned;
        for (uint32_t f = 3; f < 80; ++f) sys.tick(f, rng);
        CHECK(sys.stats().paths_planned > planned && sys.view(10).air_fit >= 1.0e38f && sys.view(11).air_fit >= 1.0e38f);  // taken once
        std::printf("flag %d, target %.0f away: cruise %.3f, fit %.3g (x0.9^%.0f), request %.3f, after the plan %.3g\n", k ? 1 : 0,
                    static_cast<double>(c.x - kO.x), static_cast<double>(q0.speed), static_cast<double>(f10), steps,
                    static_cast<double>(q.speed), static_cast<double>(sys.view(10).air_fit));
    }
}

// s78n t26 review round 3 (FIGHTER_FLYING §4.11 G 5 [H]): "with a non-guard object top, a member that is in max range
// (slot 44), not inside min range (slot 45) and not moving (locomotor vf +0x1c0(0) false) keeps its own path" when the
// moving formation re-paths (0x4192b0 step 4). Two vehicles 50 apart, one attack formation, 1500 from the target; after 60
// frames the first is halted (in range, standing: the host's in_range), the target moves 300 sideways and the formation
// re-paths (LandAttack::repath): the halted member gets no goal and stays where it stands, its slot (theta, rho) and
// attack formation kept; the walking one gets a new goal. Controls: the arrived re-plan (0x410a60, repath unset) and a
// re-path of an in-range member that still walks give both members a goal.
void test_scene_repath_keep() {
    ::alamo::test::section("scene_repath_keep");
    for (const int k : {0, 1, 2}) {  // 0: re-path, halted; 1: arrived re-plan, halted; 2: re-path, walking
        MovementSystem sys{MovementConfig{}};
        scene_system(sys);
        CHECK(sys.add_unit(attacker(10, kO)));
        CHECK(sys.add_unit(attacker(11, kO + V2{0.0f, 50.0f})));
        V2 c = kO + V2{1500.0f, 0.0f};
        UnitDesc t = attacker(900, c, 5.0f);
        t.owner = 2;
        CHECK(sys.add_unit(t));
        geometric_fire(sys, c, 255.0f);
        SimRng rng(7);
        sys.move(attack_order({10, 11}, 900, c, 5.0f, 255.0f), rng, 1);
        CHECK(sys.view(10).atk_form != 0 && sys.view(10).atk_form == sys.view(11).atk_form);
        uint32_t f = 1;
        for (; f < 400 && !(sys.view(10).speed > 0.5f && sys.view(11).speed > 0.5f); ++f) sys.tick(f, rng);
        CHECK(sys.view(10).has_goal && sys.view(11).has_goal && sys.view(10).speed > 0.0f);
        if (k != 2) {
            const ObjectId one[] = {10};
            sys.halt(one, f);
            for (; f < 400 && sys.view(10).speed > 0.0f; ++f) sys.tick(f, rng);
        }
        const UnitView a = sys.view(10);
        CHECK(a.has_goal == (k == 2) && sys.view(11).has_goal);
        c = c + V2{0.0f, 300.0f};
        CHECK(sys.teleport(900, c, 0.0f, 0.0f, f));
        geometric_fire(sys, c, 255.0f);
        MoveOrder o = attack_order({10, 11}, 900, c, 5.0f, 255.0f);
        o.attack.replan = true;
        o.attack.repath = k != 1;
        o.attack.units[0].in_range = true;  // unit 10: in max range, not inside min range (the host's slots 44 / 45)
        sys.move(o, rng, f);
        const UnitView b = sys.view(10), w = sys.view(11);
        CHECK(w.has_goal && b.atk_form == a.atk_form && b.atk_theta == a.atk_theta && b.atk_rho == a.atk_rho && w.atk_form == a.atk_form);
        if (k == 0) {
            CHECK(!b.has_goal && b.pos == a.pos);
            for (uint32_t e = f + 30; f < e; ++f) sys.tick(f, rng);
            CHECK(!sys.view(10).has_goal && sys.view(10).pos == a.pos && sys.view(11).has_goal);
        } else {
            CHECK(b.has_goal);
        }
        std::printf("re-path keep (%s): member 1 goal %d (stands %d), member 2 goal %d\n",
                    k == 0 ? "re-path, standing" : k == 1 ? "arrived re-plan, standing" : "re-path, walking", b.has_goal ? 1 : 0,
                    sys.view(10).pos == a.pos ? 1 : 0, w.has_goal ? 1 : 0);
    }
}

// §4.2 item 6: two Standard vehicles 50 apart go solo (two formations) when the 3-D distance to the target is below
// r_seed + E_r + 60 = 21.2 + 255 + 60; far away they form one formation of two.
void test_scene_solo() {
    ::alamo::test::section("scene_solo");
    for (const float d : {300.0f, 1500.0f}) {
        MovementSystem sys{MovementConfig{}};
        scene_system(sys);
        CHECK(sys.add_unit(attacker(10, kO)));
        CHECK(sys.add_unit(attacker(11, kO + V2{0.0f, 50.0f})));
        SimRng rng(7);
        sys.move(attack_order({10, 11}, 901, kO + V2{d, 0.0f}, 5.0f, 255.0f), rng, 1);
        const bool two = sys.view(10).form_id != sys.view(11).form_id;
        CHECK(two == (d < 336.0f));
        std::printf("solo rule: target at %.0f -> %s\n", static_cast<double>(d), two ? "two formations" : "one formation");
    }
}

// Orders without the block: stop() and a plain move clear the slot, halt() keeps it.
void test_scene_plain_orders() {
    ::alamo::test::section("scene_plain_orders");
    MovementSystem sys{MovementConfig{}};
    scene_system(sys);
    CHECK(sys.add_unit(attacker(10, kO)));
    const V2 c = kO + V2{1000.0f, 0.0f};
    SimRng rng(7);
    sys.move(attack_order({10}, 901, c, 5.0f, 255.0f), rng, 1);
    CHECK(close_to(sys.view(10).atk_rho, 240.0f, 1e-3f));
    const ObjectId one[] = {10};
    const uint32_t fid = sys.view(10).form_id;
    sys.halt(one, 1);
    CHECK(close_to(sys.view(10).atk_rho, 240.0f, 1e-3f) && sys.view(10).atk_form != 0 && !sys.view(10).has_goal);
    // s78o (FIGHTER_FLYING §7.5 item 4): halt() keeps the formation identity too; stop() drops it
    CHECK(fid != 0 && sys.view(10).form_id == fid);
    sys.stop(one);
    CHECK(sys.view(10).atk_rho == 0.0f && sys.view(10).atk_form == 0 && sys.view(10).atk_target == -1 && sys.view(10).form_id == 0);
    sys.move(attack_order({10}, 901, c, 5.0f, 255.0f), rng, 2);
    CHECK(close_to(sys.view(10).atk_rho, 240.0f, 1e-3f));
    MoveOrder m;
    m.units = {10};
    m.destination = kO + V2{0.0f, 300.0f};
    sys.move(m, rng, 3);
    CHECK(sys.view(10).atk_rho == 0.0f && sys.view(10).atk_form == 0 && sys.view(10).has_goal);
    sys.move(attack_order({10}, 901, c, 5.0f, 255.0f), rng, 4);
    CHECK(sys.teleport(10, kO, 0.0f, 0.0f, 4) && sys.view(10).atk_rho == 0.0f && sys.view(10).atk_form == 0);
    CHECK(sys.stats().attack_orders == 3);
}

// Serial and 4 workers give the same digest every tick of the unit-target approach (two attackers, a slot each).
std::vector<uint64_t> run_approach(const ParallelFor& pf) {
    MovementSystem sys{MovementConfig{}};
    scene_system(sys);
    CHECK(sys.add_unit(attacker(10, kO + V2{0.0f, -150.0f})));
    CHECK(sys.add_unit(attacker(11, kO + V2{0.0f, 150.0f})));
    UnitDesc t = attacker(900, kO + V2{1000.0f, 0.0f}, 5.0f);
    t.owner = 2;
    CHECK(sys.add_unit(t));
    const V2 c = kO + V2{1000.0f, 0.0f};
    geometric_fire(sys, c, 255.0f);
    SimRng rng(7);
    sys.move(attack_order({10, 11}, 900, c, 5.0f, 255.0f), rng, 1);
    std::vector<uint64_t> out;
    for (uint32_t f = 1; f < 900; ++f) {
        sys.tick(f, rng, pf);
        StateHasher h;
        sys.hash_units(h);
        out.push_back(h.digest());
    }
    CHECK(sys.view(10).arrived && sys.view(11).arrived && distance(sys.view(10).pos, c) <= 256.0f &&
          distance(sys.view(11).pos, c) <= 256.0f);
    return out;
}

// s78n t25.4 (MOVEMENT §4.3.2 items 1, 2, 6 and 7, guard): a guard block on a unit (half extents 5) 400 away, the
// guard's attack range 250, engage = min(250 + 5, Land_Guard_Range 150) = 150 (item 1, the host's cap). L: the lead is
// 400 > min(250, 150) from C -> slotted: R = 150, ring 150 - 15 = 135, theta 0. No item-6 stop for a guard (the hook
// answers true everywhere). Plan: path (0,0) -> (265,0) (Q' = G + 135 rot(-v, 0)) -> (400,0), L = 400; the guard trim
// starts at g = max(0, 400 - 150) = 250 and walks back from s = 400: |p - C| <= 150 down to s = 250, 240 fails ->
// keep 250: goal (250, 0) (hand; the same without the slot leg, the path being straight). The hook is asked for the
// line of fire only (los_only true). From 100 away: 100 <= 150 -> not in L, no slot (attack_in_range + 1); the trim
// keeps 0 (g = max(0, 100 - 150) = 0, every s passes): the goal is the start point, where it stands.
void test_scene_guard() {
    ::alamo::test::section("scene_guard");
    for (const float d : {400.0f, 100.0f}) {
        MovementSystem sys{MovementConfig{}};
        scene_system(sys);
        CHECK(sys.add_unit(attacker(10, kO)));
        UnitDesc t = attacker(900, kO + V2{d, 0.0f}, 5.0f);
        CHECK(sys.add_unit(t));
        const V2 c = kO + V2{d, 0.0f};
        bool los_only_always = true;
        uint32_t asked = 0;
        bool to_g = true;  // the trim's line of fire ends at the plan's goal G (a guard block: G = C)
        alamo::test::set_fire_test<V2>(alamo::test::fake_world(sys), [&](ObjectId, V2, ObjectId, bool los_only, V2 g, float) {
            los_only_always = los_only_always && los_only;
            to_g = to_g && close2(g, c, 0.01f);
            ++asked;
            return true;
        });
        MoveOrder o = attack_order({10}, 900, c, 5.0f, 150.0f);
        o.flags = kMoveFlagGuardMove;
        o.attack.guard = true;
        o.attack.units[0].range = 250.0f;
        SimRng rng(7);
        sys.move(o, rng, 1);
        const UnitView v = sys.view(10);
        CHECK(asked > 0 && los_only_always && to_g && sys.stats().attack_stops == 0);
        CHECK(v.atk_form != 0 && v.atk_target == 900 && v.has_goal && !v.arrived);
        if (d > 150.0f) {
            CHECK(v.atk_theta == 0.0f && close_to(v.atk_rho, 135.0f, 1e-3f) && sys.stats().attack_slotted == 1);
            CHECK(sys.stats().attack_legs == 1 && sys.stats().attack_in_range == 0);
            CHECK(close2(v.goal, kO + V2{250.0f, 0.0f}, 0.01f) && close_to(sys.stats().attack_trim_sum, 150.0f, 0.01f));
        } else {
            CHECK(v.atk_rho == 0.0f && sys.stats().attack_slotted == 0 && sys.stats().attack_in_range == 1);
            CHECK(sys.stats().attack_trims_first == 1 && close2(v.goal, kO, 0.01f));
        }
        std::printf("guard from %.0f: theta %.7f rho %.4f goal (%.4f, %.4f), legs %u, in range %u\n", static_cast<double>(d),
                    static_cast<double>(v.atk_theta), static_cast<double>(v.atk_rho), static_cast<double>(v.goal.x - kO.x),
                    static_cast<double>(v.goal.y - kO.y), sys.stats().attack_legs, sys.stats().attack_in_range);
    }
    // a blocked line of fire cuts before the guard range does: the same order with a hook that refuses the line from
    // x <= 305: s = 400 .. 310 pass, 300 fails -> keep 310, goal (310, 0) (hand)
    {
        MovementSystem sys{MovementConfig{}};
        scene_system(sys);
        CHECK(sys.add_unit(attacker(10, kO)));
        CHECK(sys.add_unit(attacker(900, kO + V2{400.0f, 0.0f}, 5.0f)));
        alamo::test::set_fire_test<V2>(alamo::test::fake_world(sys), [](ObjectId, V2 p, ObjectId, bool, V2, float) { return p.x - kO.x > 305.0f; });
        MoveOrder o = attack_order({10}, 900, kO + V2{400.0f, 0.0f}, 5.0f, 150.0f);
        o.attack.guard = true;
        o.attack.units[0].range = 250.0f;
        SimRng rng(7);
        sys.move(o, rng, 1);
        CHECK(close2(sys.view(10).goal, kO + V2{310.0f, 0.0f}, 0.01f));
    }
    // s78o: an unarmed guard (the host's targeting false: no TARGETING) is not tested by the trim, so the
    // |p - C| <= 150 term does not hold it back either: with no tested member every s passes and the trim keeps 0 - the
    // goal is the path's first node (the slot point around the start), where retail trims an all-unarmed guard
    {
        MovementSystem sys{MovementConfig{}};
        scene_system(sys);
        CHECK(sys.add_unit(attacker(10, kO)));
        CHECK(sys.add_unit(attacker(900, kO + V2{400.0f, 0.0f}, 5.0f)));
        uint32_t asked = 0;
        alamo::test::set_fire_test<V2>(alamo::test::fake_world(sys), [&asked](ObjectId, V2, ObjectId, bool, V2, float) {
            ++asked;
            return true;
        });
        MoveOrder o = attack_order({10}, 900, kO + V2{400.0f, 0.0f}, 5.0f, 150.0f);
        o.flags = kMoveFlagGuardMove;
        o.attack.guard = true;
        o.attack.units[0].range = 0.0f;
        o.attack.units[0].targeting = false;
        SimRng rng(7);
        sys.move(o, rng, 1);
        const UnitView v = sys.view(10);
        std::printf("unarmed guard: goal (%.4f, %.4f), trims first %u, fire tests %u\n", static_cast<double>(v.goal.x - kO.x),
                    static_cast<double>(v.goal.y - kO.y), sys.stats().attack_trims_first, asked);
        CHECK(sys.stats().attack_trims_first == 1 && asked == 0 && v.goal.x - kO.x < 50.0f);
    }
}

// tst2 t03 (bkt1 t06 coverage; MOVEMENT §4.3.2 item 7 [H], BKT1_ATTACK_RE §1.2): a staged attack block - the
// block goal point G moved off T's point C by the staging (here G = C - (150, 0), as 0x40e260 / 0x440f90 would leave it
// for a member inside its min range) - plans to G and the fire trim's line of fire ends at G, never at C. The height
// passed with G is the order's C height (PHASE4 bkt1 t06 [port]: a staged G takes C's height). The scene of
// test_scene_unit_target (engage 255, target half extents 5 at (1000, 0)); C's z 7.5.
void test_scene_staged_trim() {
    ::alamo::test::section("scene_staged_trim");
    MovementSystem sys{MovementConfig{}};
    scene_system(sys);
    CHECK(sys.add_unit(attacker(10, kO)));
    CHECK(sys.add_unit(attacker(900, kO + V2{1000.0f, 0.0f}, 5.0f)));
    const V2 c = kO + V2{1000.0f, 0.0f}, g = kO + V2{850.0f, 0.0f};
    // only the trim's tests count: they are taken along the path (x >= 600 here); the item-6 test "every member can fire
    // from where it stands" (0x40edd0) is taken at the start point and aims at the object itself
    uint32_t asked = 0, at_g = 0, at_c = 0, at_cz = 0;
    alamo::test::set_fire_test<V2>(alamo::test::fake_world(sys), [&](ObjectId, V2 p, ObjectId, bool, V2 end, float z) {
        if (p.x - kO.x < 600.0f) return distance(p, c) <= 255.0f;
        ++asked;
        if (close2(end, g, 0.01f)) ++at_g;
        if (close2(end, c, 0.01f)) ++at_c;
        if (z == 7.5f) ++at_cz;
        return distance(p, c) <= 255.0f;
    });
    MoveOrder o = attack_order({10}, 900, c, 5.0f, 255.0f);
    o.destination = g;
    o.attack.g = g;
    o.attack.cz = 7.5f;
    SimRng rng(7);
    sys.move(o, rng, 1);
    const UnitView v = sys.view(10);
    std::printf("staged trim: %u fire test(s), %u ending at G, %u at C, %u with C's height; goal (%.3f, %.3f)\n", asked, at_g, at_c,
                at_cz, static_cast<double>(v.goal.x - kO.x), static_cast<double>(v.goal.y - kO.y));
    CHECK(asked > 0 && at_g == asked && at_c == 0 && at_cz == asked);
    // the plan goes to G (the uncut path ends there); the trim keeps the outermost point within 255 of C, 10-steps from G
    CHECK(v.has_goal && v.goal.x - kO.x >= 745.0f - 0.01f && v.goal.x - kO.x <= 755.0f + 0.01f);
}

// s78n t25 review fix 2 (MOVEMENT §4.2 item 6 [H]: "Otherwise short-range is set when d < E_r x
// Short_Range_Attack_Formation_Coefficient 1.6"); bkm1 t04 (§4.2 step 2 item 7 test 3 [H]): a short-range seed recruits only
// units of its own exact type. The scene of scene_solo: two Standard vehicles 50 apart, E_r = 255, r_seed = sqrt(15^2 +
// 15^2) = 21.2 -> solo below 336.2, short-range below 255 x 1.6 = 408 (hand). A target at 380 is past the solo limit but
// short-range: the seed recruits the other vehicle only when it has the seed's type -> one formation; another type -> two
// formations, a slot each (one ring, two angles). At 420 (past 408) the seed recruits either -> one formation of two.
void test_scene_short_range() {
    ::alamo::test::section("scene_short_range");
    for (const float d : {380.0f, 420.0f})
        for (const bool same : {true, false}) {
            MovementSystem sys{MovementConfig{}};
            scene_system(sys);
            CHECK(sys.add_unit(attacker(10, kO)));
            UnitDesc c = attacker(11, kO + V2{0.0f, 50.0f});
            if (!same) c.type_name = "B5_OTHER";
            CHECK(sys.add_unit(c));
            UnitDesc t = attacker(900, kO + V2{d, 0.0f}, 5.0f);
            t.owner = 2;
            CHECK(sys.add_unit(t));
            SimRng rng(7);
            sys.move(attack_order({10, 11}, 900, kO + V2{d, 0.0f}, 5.0f, 255.0f), rng, 1);
            const UnitView a = sys.view(10), b = sys.view(11);
            const bool two = a.form_id != b.form_id;
            CHECK(two == (d < 408.0f && !same));
            if (two) {
                CHECK(a.atk_form == a.form_id && b.atk_form == b.form_id && sys.stats().attack_slotted == 2);
                CHECK(a.atk_rho > 0.0f && a.atk_rho == b.atk_rho && a.atk_theta != b.atk_theta);
            } else {
                CHECK(a.atk_form == b.atk_form && sys.stats().attack_slotted == 1);
            }
            std::printf("short-range rule: target at %.0f, %s type -> %s, slotted %u\n", static_cast<double>(d),
                        same ? "same" : "other", two ? "two formations" : "one formation", sys.stats().attack_slotted);
        }
}

// s78n t25 review fix 1 (MOVEMENT §4.3.2 item 7 [H]: "s = 0 -> the path is cut to its first node (the formation can fire
// from where it stands)"; the slot position of a member is its depth / lateral offset on the path, extended backwards
// before the start). A guard of two vehicles at (0, -25) and (0, 25), guarding a unit at (100, 0): one formation (guard
// orders have no solo rule; 50 <= the recruitment distance 100), start S = the centroid (0, 0), path S -> (100, 0). The
// guard trim starts at g = max(0, 100 - 150) = 0 and every s passes -> keep 0. Slots (layout, FormationSpacing 0, radius
// 12): w = 24 / 20 = 1.2, side 2, hw = max(2 x 1.2 + 0.25, sqrt(2 x 1.44 x 1.8)) = 2.65, one row, gap (5.3 - 2.4) / 3 =
// 0.96667 -> laterals -/+ (2.65 - 0.96667 - 0.6) x 20 = -/+ 21.6667, back 0; the left one (larger y; right = (0, -1)) is
// the member at y = +25 (hand). The goals are the two slot points around S, (0, +21.6667) and (0, -21.6667), not S twice.
void test_scene_guard_formation() {
    ::alamo::test::section("scene_guard_formation");
    MovementSystem sys{MovementConfig{}};
    scene_system(sys);
    CHECK(sys.add_unit(attacker(10, kO + V2{0.0f, -25.0f})));
    CHECK(sys.add_unit(attacker(11, kO + V2{0.0f, 25.0f})));
    CHECK(sys.add_unit(attacker(900, kO + V2{100.0f, 0.0f}, 5.0f)));
    alamo::test::set_fire_test<V2>(alamo::test::fake_world(sys), [](ObjectId, V2, ObjectId, bool, V2, float) { return true; });
    MoveOrder o = attack_order({10, 11}, 900, kO + V2{100.0f, 0.0f}, 5.0f, 150.0f);
    o.flags = kMoveFlagGuardMove;
    o.attack.guard = true;
    for (LandAttackUnit& e : o.attack.units) e.range = 250.0f;
    SimRng rng(7);
    sys.move(o, rng, 1);
    const UnitView a = sys.view(10), b = sys.view(11);
    CHECK(a.form_id == b.form_id && sys.stats().attack_trims == 1 && sys.stats().attack_trims_first == 1);
    CHECK(a.has_goal && b.has_goal && !(a.goal == b.goal));
    CHECK(close2(a.goal, kO + V2{0.0f, -21.6667f}, 0.01f) && close2(b.goal, kO + V2{0.0f, 21.6667f}, 0.01f));
    std::printf("guard formation from 100: goals (%.4f, %.4f) / (%.4f, %.4f)\n", static_cast<double>(a.goal.x - kO.x),
                static_cast<double>(a.goal.y - kO.y), static_cast<double>(b.goal.x - kO.x), static_cast<double>(b.goal.y - kO.y));
}

// cmb1 t05 (BKR1 Q7 (a) [H], 0x410e90): the guard trim's start value. The scene_guard order (path length L = 400 to C) with
// a fire hook that refuses the line of fire everywhere, so the trim fails at s = L and returns its start value g:
//   - a guarded object without LAND_OBSTACLE: g = L (no cut: the goal is C's own point, (400, 0)) - retail starts every
//     non-obstacle block, guard or not, at L;
//   - a LAND_OBSTACLE guarded object of radius 10: range = Land_Guard_Range 150 + 10 = 160, g = max(0, L - 160) = 240 (the
//     goal (240, 0)); before cmb1 every guard started at max(0, L - 150) = 250.
void test_scene_guard_trim_start() {
    ::alamo::test::section("scene_guard_trim_start");
    for (const bool obstacle : {false, true}) {
        MovementSystem sys{MovementConfig{}};
        scene_system(sys);
        CHECK(sys.add_unit(attacker(10, kO)));
        CHECK(sys.add_unit(attacker(900, kO + V2{400.0f, 0.0f}, 5.0f)));
        alamo::test::set_fire_test<V2>(alamo::test::fake_world(sys), [](ObjectId, V2, ObjectId, bool, V2, float) { return false; });
        MoveOrder o = attack_order({10}, 900, kO + V2{400.0f, 0.0f}, 5.0f, 150.0f);
        o.flags = kMoveFlagGuardMove;
        o.attack.guard = true;
        o.attack.guard_obstacle = obstacle;
        o.attack.t_radius = 10.0f;
        o.attack.units[0].range = 250.0f;
        SimRng rng(7);
        sys.move(o, rng, 1);
        const UnitView v = sys.view(10);
        const float want = obstacle ? 240.0f : 400.0f;
        std::printf("guard trim start, %s: goal (%.4f, %.4f), want x %.0f\n", obstacle ? "LAND_OBSTACLE object" : "unit",
                    static_cast<double>(v.goal.x - kO.x), static_cast<double>(v.goal.y - kO.y), static_cast<double>(want));
        CHECK(v.has_goal && close2(v.goal, kO + V2{want, 0.0f}, 0.01f));
    }
}

void test_scene_workers() {
    ::alamo::test::section("scene_workers");
    const std::vector<uint64_t> s = run_approach(serial_for);
    const std::vector<uint64_t> p = run_approach(::alamo::test::make_thread_parallel_for(4));
    CHECK(s == p);
    std::printf("approach: serial = 4 workers over %zu ticks: %d\n", s.size(), s == p ? 1 : 0);
}

}  // namespace

ALAMO_TEST_MAIN("alamo_tactical_movement_b5_tests") {
    std::setvbuf(stdout, nullptr, _IONBF, 0);  // unbuffered: a crash keeps the log
    test_arc_tries();
    test_arc_step();
    test_ring_place();
    test_ring_place_search();
    test_ring_layout();
    test_trim_point();
    test_fire_trim();
    test_slot_leg();
    test_literal_dirs();  // #106
    test_slot_leg_reach();  // cmb2 t01
    test_scene_unit_target();     // s78n t25.2
    test_scene_structure();
    test_scene_two_formations();
    test_reference_3d();  // cmb2 t02
    test_scene_plan_failure();  // cmb2 t03
    test_scene_zero_first_segment();
    test_scene_blockers();
    test_scene_all_in_range();
    test_scene_replan();
    test_scene_solo();
    test_scene_plain_orders();
    test_scene_guard();  // s78n t25.4
    test_scene_staged_trim();  // tst2 t03 (bkt1 t06 coverage)
    test_scene_short_range();      // s78n t25 review fixes
    test_scene_guard_formation();
    test_scene_guard_trim_start();  // cmb1 t05
    test_scene_workers();
    test_scene_unseen();  // s78n t26 review round 3
    test_scene_air_lead();  // #89
    test_scene_air_type2();  // #648
    test_air_speed_fit();  // #649
    test_scene_air_speed_fit();  // #649
    test_scene_repath_keep();
    return ::alamo::test::report("alamo_tactical_movement_b5_tests");
}
