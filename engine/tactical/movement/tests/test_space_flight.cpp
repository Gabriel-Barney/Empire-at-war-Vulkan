// alamo_tactical_movement_space_flight_tests (no framework; non-zero exit on failure).
// The two ways a ship flies in space, planned (retail's timed path) and steered ([port] --space-steering), through the same
// orders. A check that names no model holds for both; where the two answer differently, the field of Model says how.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>
#include <vector>

#include "alamo/core/bytes.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/core/sim_rng.hpp"
#include "alamo/tactical/movement/movement_system.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"

using namespace alamo;
using namespace alamo::tactical::movement;

using ::alamo::test::g_fail;

namespace {

constexpr float kSpeed = 4.0f;
constexpr float kTurn = 0.5f;

struct Model {
    const char* name;
    bool steering;
    // The most a ship moves in its last tick: a planned path ends on the goal at the speed it is flown with, a steered ship
    // is set onto its goal from up to 15 units away.
    float last_step;
    // An ordered facing is part of the planned path, which can turn faster than the ship does. A steered ship reaches its
    // goal first and then turns where it stands.
    bool turns_on_the_way;
    // A speed bonus of a ship that a loose order slows down (its cohesion_speed, below the ship's own speed) speeds up a
    // planned ship and leaves a steered one at the cap.
    bool bonus_beats_loose_cap;
    // Speed factor 0: a planned ship stands from the next tick on, a steered one brakes first.
    bool brakes_when_held;
    // An object without a locomotor is turned in place by the planned tick only.
    bool turns_without_locomotor;
};
constexpr Model kPlanned{"planned", false, kSpeed * 1.01f, true, true, false, true};
constexpr Model kSteered{"steered", true, 15.0f, false, false, true, false};

MovementConfig config(const Model& m) {
    MovementConfig cfg;
    cfg.mode = MoveMode::Space;
    cfg.space_steering = m.steering;
    cfg.constants.space_speed_multiplier = 1.0f;
    return cfg;
}

struct Battle {
    MovementSystem sys;
    SimRng rng{3};
    uint32_t frame = 0;

    explicit Battle(const Model& m) : Battle(config(m)) {}
    explicit Battle(const MovementConfig& cfg) : sys(cfg) { sys.space().set_box({-9000.0f, -9000.0f}, {9000.0f, 9000.0f}); }

    static UnitDesc ship(ObjectId id, V2 pos = {}, float speed = kSpeed) {
        UnitDesc d;
        d.id = id;
        d.pos = pos;
        d.max_speed = speed;
        d.turn_rate = kTurn;
        d.accel = d.decel = 0.2f;
        d.radius = 50.0f;
        d.space_layer = kLayerFrigate;
        d.space_layer_type = 2;
        return d;
    }
    static MoveOrder move(std::vector<ObjectId> ids, V2 to) {
        MoveOrder o;
        o.units = std::move(ids);
        o.destination = to;
        o.flags = kMoveFlagPlayerOrder;
        return o;
    }
    void order(const MoveOrder& o) { sys.move(o, rng, frame); }
    void tick() { sys.tick(frame++, rng); }
    // The way a ship covers in 100 ticks.
    float travel(ObjectId id) {
        const V2 from = sys.view(id).pos;
        for (int i = 0; i < 100; ++i) tick();
        return distance(from, sys.view(id).pos);
    }
};

bool near(float a, float b, float by) { return std::fabs(a - b) < by; }

// Every order ends on its goal, standing, with the ordered facing and the ship back in the occupancy as a parked one. On the
// way no ship flies or turns faster than it can.
void test_arrival_and_turn(const Model& m) {
    struct Case {
        V2 goal;
        float facing;
        uint32_t planned, steered;  // the ticks it takes
    };
    for (const Case& c : {
             Case{{1500.0f, 0.0f}, kNoFacing, 395, 383},
             Case{{0.0f, 1500.0f}, kNoFacing, 501, 474},
             Case{{-1500.0f, 0.0f}, kNoFacing, 842, 676},
             Case{{0.0f, 200.0f}, kNoFacing, 376, 267},  // inside its turning circle
             Case{{30.0f, 0.0f}, kNoFacing, 8, 13},
             Case{{1500.0f, 0.0f}, 90.0f, 558, 923},
             Case{{-1500.0f, 0.0f}, 0.0f, 1126, 1678},
         }) {
        Battle b(m);
        CHECK(b.sys.add_unit(Battle::ship(1)));
        MoveOrder o = Battle::move({1}, c.goal);
        o.facing_deg = c.facing;
        b.order(o);
        CHECK(!b.sys.space_path_end(1));  // not planned yet
        uint32_t stopped = 0;
        while (b.frame < 4000 && !b.sys.view(1).arrived) {
            const UnitView before = b.sys.view(1);
            b.tick();
            const UnitView now = b.sys.view(1);
            const float moved = distance(now.pos, before.pos), turned = std::fabs(wrap_deg(now.yaw - before.yaw));
            const bool last = now.pos == c.goal;
            CHECK(now.speed <= kSpeed * 1.01f && moved <= (last ? m.last_step : kSpeed * 1.01f));
            if (c.facing == kNoFacing || !m.turns_on_the_way) CHECK(turned <= kTurn * 1.01f);
            if (moved > 0.0f) stopped = b.frame;
            CHECK(b.sys.space_path_end(1) == c.goal);
        }
        const UnitView u = b.sys.view(1);
        CHECK(u.arrived && !u.has_goal && !u.failed && u.speed == 0.0f && distance(u.pos, c.goal) < 0.01f);
        CHECK(b.frame == (m.steering ? c.steered : c.planned));
        CHECK((stopped == b.frame) == (c.facing == kNoFacing || m.turns_on_the_way));
        if (c.facing != kNoFacing) CHECK(near(wrap_deg(u.yaw - c.facing), 0.0f, 0.01f));
        CHECK(b.sys.space_path_end(1) == u.pos && b.sys.space_position_ahead(1, b.frame, 50) == u.pos);
        CHECK(b.sys.space().query_point(u.pos, static_cast<float>(b.frame), 10.0f, kLayerFrigate, 99, b.frame) != 0);
        CHECK(b.sys.stats().paths_planned == 1 && b.sys.stats().path_failures == 0);
        std::printf("%s to (%.0f, %.0f): %u ticks\n", m.name, static_cast<double>(c.goal.x), static_cast<double>(c.goal.y), b.frame);
    }
}

// The slowest of its own speed and the fleet's cap, and a speed factor that starts and ends in flight (#1778, #1797).
void test_speed_cap(const Model& m) {
    for (const bool tight : {false, true}) {
        Battle b(m);
        CHECK(b.sys.add_unit(Battle::ship(1)) && b.sys.add_unit(Battle::ship(2, {0.0f, 600.0f}, 3.0f)));
        MoveOrder o = Battle::move({1, 2}, {8000.0f, 0.0f});
        o.cohesion_tight = tight;
        b.order(o);
        b.travel(1);  // gets up to speed
        const float cap = b.sys.view(1).cohesion_speed;
        CHECK(tight ? cap == 3.0f : cap < 3.0f && cap > 2.9f);
        CHECK(near(b.travel(1), 100.0f * cap, 0.1f) && near(b.sys.view(2).speed, 3.0f, 0.01f));
        CHECK(b.sys.set_speed_factor(1, 1.5f));
        b.travel(1);
        const float raised = !tight && m.bonus_beats_loose_cap ? 1.5f * cap : cap;
        CHECK(near(b.travel(1), 100.0f * raised, 0.1f) && near(b.sys.view(1).speed, raised, 0.01f));
        CHECK(b.sys.set_speed_factor(1, 1.0f));
        b.travel(1);
        CHECK(near(b.travel(1), 100.0f * cap, 0.1f));
        CHECK(b.sys.set_speed_factor(1, 0.0f));
        const V2 held = b.sys.view(1).pos;
        b.tick();
        CHECK((b.sys.view(1).pos == held) == !m.brakes_when_held);
        b.travel(1);
        CHECK(b.travel(1) == 0.0f && b.sys.view(1).speed == 0.0f && b.sys.view(1).has_goal);
    }
    for (const float factor : {1.18f, 0.5f}) {  // a ship by itself: its own speed times the factor, given before the order or after
        for (const bool before : {false, true}) {
            Battle b(m);
            CHECK(b.sys.add_unit(Battle::ship(1)));
            if (before) CHECK(b.sys.set_speed_factor(1, factor));
            b.order(Battle::move({1}, {8000.0f, 0.0f}));
            b.travel(1);
            if (!before) CHECK(near(b.travel(1), 100.0f * kSpeed, 0.1f) && b.sys.set_speed_factor(1, factor));
            b.travel(1);
            CHECK(near(b.travel(1), 100.0f * kSpeed * factor, 0.1f));
            CHECK(near(b.sys.view(1).speed, kSpeed * factor, 0.01f) && b.sys.stats().paths_planned == 1);
        }
    }
}

void test_turn_in_place(const Model& m) {
    Battle b(m);
    UnitDesc fixed = Battle::ship(1);
    fixed.no_locomotor = true;
    CHECK(b.sys.add_unit(fixed) && b.sys.add_unit(Battle::ship(2, {0.0f, 600.0f})));
    CHECK(b.sys.turn_in_place(1, 90.0f, 0) && b.sys.turn_in_place(2, 90.0f, 0));
    for (int i = 0; i < 540; ++i) b.tick();
    CHECK(b.sys.view(2).yaw < 90.0f && !b.sys.view(2).arrived);
    b.tick();  // a frigate turns in place at a third of its rate
    CHECK(b.sys.view(2).yaw == 90.0f && b.sys.view(2).arrived && !b.sys.view(2).has_goal);
    CHECK(b.sys.view(1).yaw == (m.turns_without_locomotor ? 90.0f : 0.0f));
}

// #2629: the wall separates two small regions. Opening its top must restore a detour,
// including after an unreachable route in the same scratch space.
void test_isolated_goal() {
    SpaceScratch scratch;
    SpaceRequest request;
    request.start = {100.0f, 0.0f};
    request.goal = {1100.0f, 0.0f};
    request.speed = kSpeed;
    request.turn_rate = kTurn;
    request.radius = 10.0f;
    for (const bool closed : {true, false}) {
        SpaceOccupancy space;
        space.set_box({0.0f, -600.0f}, {1200.0f, 600.0f});
        for (int i = 0; i < (closed ? 7 : 5); ++i)
            space.add_static(-i - 1, {600.0f, 200.0f * static_cast<float>(i) - 600.0f}, 60.0f, kSpaceStatic);
        SpacePath path;
        CHECK(plan_space_steering_route(space, MovementConstants{}, request, scratch, path));
        CHECK(!path.wps.empty() && path.wps.back().pos == request.goal);
        if (closed) {
            CHECK(path.wps.size() == 2);  // the existing straight fallback
        } else {
            CHECK(path.wps.size() > 2);
            for (size_t i = 1; i < path.wps.size(); ++i)
                CHECK(space.query_static(path.wps[i - 1].pos, path.wps[i].pos, request.radius) == 0);
        }
    }
}

void test_short_threat_route(const Model& m) {
    Battle b(m);
    b.sys.set_threat_fn([](int32_t, V2) { return 0.0f; });
    UnitDesc d = Battle::ship(1);
    d.space_layer_type = 0;
    CHECK(b.sys.add_unit(d));
    MoveOrder o = Battle::move({1}, {45.0f, 0.0f});
    o.threat_threshold = 1.0f;
    b.order(o);
    while (b.frame < 400 && !b.sys.view(1).arrived) b.tick();
    CHECK(b.sys.view(1).arrived && b.sys.view(1).pos == o.destination);
    std::printf("%s short threat route: %u plans\n", m.name, b.sys.stats().paths_planned);
    CHECK(b.sys.stats().paths_planned == 1);
}

// A save made in flight, on a turn, after a speed bonus and in the turn in place goes on as the battle does, plans nothing
// again and writes the same bytes.
void test_save_in_flight(const Model& m) {
    Battle b(m);
    CHECK(b.sys.add_unit(Battle::ship(1)) && b.sys.add_unit(Battle::ship(2, {0.0f, 600.0f}, 3.0f)));
    MoveOrder o = Battle::move({1, 2}, {-1500.0f, 1500.0f});
    o.facing_deg = 0.0f;
    b.order(o);
    for (int save = 0; save < 12; ++save) {
        for (int i = 0; i < 101; ++i) b.tick();
        if (save == 2) CHECK(b.sys.set_speed_factor(1, 1.25f));
        ByteWriter w;
        b.sys.write(w);
        Battle again(m);
        ByteReader r(w.bytes());
        CHECK(again.sys.read(r) && r.done());
        ByteWriter copy;
        again.sys.write(copy);
        CHECK(copy.bytes() == w.bytes());
        CHECK(again.sys.space_path_end(1) == b.sys.space_path_end(1));
        CHECK(again.sys.space_position_ahead(1, b.frame, 50) == b.sys.space_position_ahead(1, b.frame, 50));
        again.rng = b.rng;
        again.frame = b.frame;
        for (int i = 0; i < 40; ++i) {
            again.tick();
            b.tick();
            StateHasher x, y;
            b.sys.hash_units(x);
            again.sys.hash_units(y);
            CHECK(x.digest() == y.digest());
        }
        CHECK(again.sys.stats().paths_planned == 2);
    }
}

// Steering takes over while a ship is held. It keeps the order, stays in place and plots the route on release.
void test_takeover_of_a_held_ship() {
    for (const uint32_t held_from : {1u, 101u}) {
        MovementConfig cfg = config(kSteered);
        cfg.space_steering_ships = 2;
        MovementSystem sys(cfg);
        sys.space().set_box({-9000.0f, -9000.0f}, {9000.0f, 9000.0f});
        SimRng rng(3);
        uint32_t frame = 0;
        const auto run = [&](uint32_t ticks) {
            while (ticks-- > 0) sys.tick(frame++, rng);
        };
        CHECK(sys.add_unit(Battle::ship(1)));
        sys.move(Battle::move({1}, {0.0f, 3000.0f}), rng, 0);
        run(held_from);
        CHECK(sys.set_speed_factor(1, 0.0f));
        run(1);
        CHECK(sys.add_unit(Battle::ship(2, {5000.0f, 0.0f})));
        const V2 held = sys.view(1).pos;
        run(5);
        CHECK(sys.stats().path_failures == 0 && sys.stats().paths_planned == 1);
        CHECK(sys.view(1).pos == held && !sys.view(1).failed && sys.view(1).has_goal && !sys.view(1).arrived);
        CHECK(sys.set_speed_factor(1, 1.0f));
        run(1);
        CHECK(sys.view(1).steered && sys.stats().paths_planned == 2);
        run(1200);
        CHECK(sys.view(1).arrived && sys.view(1).pos == (V2{0.0f, 3000.0f}) && !sys.view(1).failed);
    }
}

// The model of a tick: steering starts at `space_steering_ships` ships and ends below three quarters of them. Fighters and
// objects without a locomotor do not count.
void test_steering_ships() {
    MovementConfig cfg = config(kSteered);
    cfg.space_steering_ships = 100;
    MovementSystem sys(cfg);
    sys.space().set_box({-9000.0f, -9000.0f}, {9000.0f, 9000.0f});
    SimRng rng(3);
    uint32_t frame = 0;
    ObjectId ships = 0;
    const auto steered_with = [&](ObjectId count) {  // ship 1 flies past the parked others
        while (ships < count) {
            ++ships;
            CHECK(sys.add_unit(Battle::ship(ships, {static_cast<float>(ships % 10) * 300.0f, static_cast<float>(ships / 10) * 300.0f})));
        }
        while (ships > count) CHECK(sys.remove_unit(ships--));
        sys.tick(frame++, rng);
        CHECK(sys.view(1).speed > 0.0f);
        return sys.view(1).steered;
    };
    CHECK(sys.add_unit(Battle::ship(++ships, {-4000.0f, -4000.0f})));
    sys.move(Battle::move({1}, {8000.0f, -4000.0f}), rng, 0);
    sys.tick(frame++, rng);
    CHECK(!steered_with(99));
    UnitDesc fixed = Battle::ship(500, {-6000.0f, 6000.0f}), fighter = Battle::ship(501, {-6000.0f, 5000.0f});
    fixed.no_locomotor = true;
    fighter.locomotor = LocomotorKind::Fighter;
    fighter.space_layer = kLayerFighter;
    CHECK(sys.add_unit(fixed) && sys.add_unit(fighter));
    CHECK(!steered_with(99));
    CHECK(steered_with(100));
    CHECK(steered_with(80));
    for (int i = 0; i < 4000 && !sys.view(1).arrived; ++i) sys.tick(frame++, rng);
    CHECK(sys.view(1).arrived);
    sys.tick(frame++, rng);
    ByteWriter save;
    sys.write(save);
    MovementSystem loaded(cfg);
    ByteReader r(save.bytes());
    CHECK(loaded.read(r) && r.done());
    ByteWriter copy;
    loaded.write(copy);
    CHECK(copy.bytes() == save.bytes());
    SimRng replay_rng = rng;
    const auto back = Battle::move({1}, {-4000.0f, -4000.0f});
    sys.move(back, rng, frame);
    loaded.move(back, replay_rng, frame);
    for (int i = 0; i < 12; ++i) {
        sys.tick(frame, rng);
        loaded.tick(frame++, replay_rng);
        StateHasher x, y;
        sys.hash_units(x);
        loaded.hash_units(y);
        CHECK(x.digest() == y.digest());
    }
    CHECK(sys.view(1).steered && loaded.view(1).steered);
    CHECK(steered_with(76) && steered_with(75));
    CHECK(!steered_with(74));
    CHECK(!steered_with(75) && !steered_with(99));
    CHECK(steered_with(100));
}

// A save holds only the waypoint a unit makes for. Whatever ends or replaces its route, the loaded unit's flight mode is the
// one the battle has.
void test_flight_mode_is_saved() {
    Battle b(kSteered);
    UnitDesc fighter = Battle::ship(3, {0.0f, -600.0f});
    fighter.locomotor = LocomotorKind::Fighter;
    fighter.space_layer = kLayerFighter;
    CHECK(b.sys.add_unit(Battle::ship(1)) && b.sys.add_unit(Battle::ship(2, {0.0f, 600.0f})) && b.sys.add_unit(fighter));
    const auto steered = [&](ObjectId id) {
        ByteWriter w;
        b.sys.write(w);
        Battle again(kSteered);
        ByteReader r(w.bytes());
        CHECK(again.sys.read(r) && r.done());
        for (const ObjectId u : b.sys.unit_ids()) CHECK(again.sys.view(u).steered == b.sys.view(u).steered);
        return b.sys.view(id).steered;
    };
    const auto fly_all = [&] {
        b.order(Battle::move({1, 2, 3}, {6000.0f, 0.0f}));
        for (int i = 0; i < 50; ++i) b.tick();
        CHECK(steered(1) && steered(2) && steered(3));
    };
    fly_all();
    CHECK(b.sys.fighter_copy_path(3, 1, b.frame) && steered(3));
    b.sys.stop(std::vector<ObjectId>{2, 3});
    CHECK(!steered(2) && !steered(3) && steered(1));
    CHECK(b.sys.fighter_copy_path(3, 1, b.frame) && !steered(3));
    fly_all();
    for (const ObjectId id : {2, 3}) CHECK(b.sys.teleport(id, {-3000.0f, 600.0f * static_cast<float>(id)}, 0.0f, 0.0f, b.frame) && !steered(id));
    b.tick();
    CHECK(steered(1) && !steered(2) && !steered(3));
}

// [port] #1605: the hulls of a scripted menu battle (space_demo) do not overlap. The larger ship gives way less, a parked
// ship is set aside at once, and what it does next starts from there.
void test_demo_hulls() {
    const auto hull = [](ObjectId id, V2 pos, float size) {
        UnitDesc d = Battle::ship(id, pos);
        d.type_hy = 100.0f * size;  // half the length and half the width
        d.type_hx = 40.0f * size;
        return d;
    };
    for (const bool demo : {false, true}) {
        MovementConfig cfg = config(kSteered);
        cfg.space_demo = demo;
        Battle b(cfg);
        CHECK(b.sys.add_unit(hull(1, {0.0f, 0.0f}, 1.0f)) && b.sys.add_unit(hull(2, {30.0f, 10.0f}, 3.0f)));
        b.tick();
        const V2 small = b.sys.view(1).pos, large = b.sys.view(2).pos;
        CHECK(small.x == 0.0f && large.x == 30.0f);
        if (!demo) {
            CHECK(small.y == 0.0f && large.y == 10.0f);
            continue;
        }
        CHECK(near(large.y - small.y, (40.0f + 120.0f) * 1.025f + 0.01f, 0.001f));
        CHECK(near(-small.y, 3.0f * (large.y - 10.0f), 0.001f));
        CHECK(b.sys.space().query_point(small, 1.0f, 1.0f, kLayerFrigate, 2, 1) != 0);
        CHECK(b.sys.view(1).speed == 0.0f && b.sys.view(1).yaw == 0.0f && !b.sys.view(1).has_goal);
    }

    // Ships that fly to one point and stop there, and one that is parked on it.
    MovementConfig cfg = config(kSteered);
    cfg.space_demo = true;
    Battle b(cfg), again(cfg);
    std::vector<ObjectId> flying;
    for (ObjectId id = 1; id <= 6; ++id) {
        const float at = static_cast<float>(id) * 60.0f;
        CHECK(b.sys.add_unit(hull(id, dir_from_deg(at) * 1500.0f, id % 2 ? 1.0f : 0.5f)));
        flying.push_back(id);
    }
    CHECK(b.sys.add_unit(hull(7, {0.0f, 0.0f}, 1.0f)));
    for (const ObjectId id : flying) b.order(Battle::move({id}, {0.0f, 0.0f}));
    const auto gap = [&](ObjectId a, ObjectId c) {  // the widest one along the sides of the two hulls; below 0 they overlap
        const auto rect = [&](ObjectId id) {
            const float size = id == 7 || id % 2 ? 1.0f : 0.5f;
            return foot_rect(b.sys.view(id).pos, b.sys.view(id).yaw, 100.0f * size, 40.0f * size);
        };
        const FootRect ra = rect(a), rc = rect(c);
        float widest = -1.0e9f;
        for (const V2 axis : {ra.a, perp_left(ra.a), rc.a, perp_left(rc.a)})
            widest = std::max(widest, std::fabs(dot(rc.c - ra.c, axis)) - foot_extent(ra, axis) - foot_extent(rc, axis));
        return widest;
    };
    float narrowest = 1.0e9f;
    uint32_t flying_aside = 0, parked_aside = 0;
    for (int i = 0; i < 2500; ++i) {
        std::vector<UnitView> before;
        for (const ObjectId id : b.sys.unit_ids()) before.push_back(b.sys.view(id));
        if (i == 700) {
            ByteWriter w;
            b.sys.write(w);
            ByteReader r(w.bytes());
            CHECK(again.sys.read(r) && r.done());
            again.frame = b.frame;
        }
        b.tick();
        for (const UnitView& was : before) {
            const UnitView now = b.sys.view(was.id);
            const float moved = distance(was.pos, now.pos);
            flying_aside += now.speed > 0.0f && std::fabs(moved - now.speed) > 0.01f;
            parked_aside += was.arrived && now.arrived && moved > 0.0f;
        }
        for (const UnitView& a : before)
            for (const UnitView& c : before)
                if (a.id < c.id) narrowest = std::min(narrowest, gap(a.id, c.id));
        if (i < 700) continue;
        again.tick();
        for (const UnitView& u : before)
            CHECK(again.sys.view(u.id).pos == b.sys.view(u.id).pos && again.sys.view(u.id).yaw == b.sys.view(u.id).yaw);
    }
    std::printf("demo hulls: flying ships set aside %u times, parked ones %u, narrowest gap %.2f\n", flying_aside, parked_aside, narrowest);
    CHECK(flying_aside > 0 && parked_aside > 0);
    CHECK(narrowest > -0.5f);
    for (const ObjectId id : flying) CHECK(b.sys.view(id).arrived && b.sys.view(id).speed == 0.0f);
}

}  // namespace

ALAMO_TEST_MAIN("alamo_tactical_movement_space_flight_tests") {
    for (const Model& m : {kPlanned, kSteered}) {
        test_arrival_and_turn(m);
        test_speed_cap(m);
        test_turn_in_place(m);
        test_short_threat_route(m);
        test_save_in_flight(m);
    }
    test_takeover_of_a_held_ship();
    test_steering_ships();
    test_isolated_goal();
    test_flight_mode_is_saved();
    test_demo_hulls();
    if (g_fail) {
        std::printf("FAILED: %d\n", g_fail);
        return 1;
    }
    std::printf("all space flight tests passed\n");
    return 0;
}
