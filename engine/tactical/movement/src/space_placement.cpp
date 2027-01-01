// Where the ships of a space order stop: a group's places, an attack's arc, a single ship's free spot. The paths there are in
// space_path.cpp.
#include "alamo/tactical/movement/space_path.hpp"

#include <algorithm>
#include <cmath>

namespace alamo::tactical::movement {

static constexpr float kPi = 3.14159265358979323846f, kTwoPi = 6.28318530717958647692f;

// Whether an entry keeps a ship of `layer` out of its ground: `self` and its `group` do not.
static bool blocks_spot(const SpaceOccupancy::Covered& c, uint32_t layer, ObjectId self, std::span<const ObjectId> group,
                        uint32_t mask) {
    if (c.id == self || (c.layer != 0 ? c.layer & layer : c.bits & mask) == 0) return false;
    return std::find(group.begin(), group.end(), c.id) == group.end();
}

// The ground a search tests its candidates against. Neighbouring candidates mostly hit the same entry, so the last one hit is
// tried first.
struct Blockers {
    std::vector<SpaceOccupancy::Covered> entries;

    // One that comes within `room` of `p`, or null.
    const SpaceOccupancy::Covered* at(V2 p, float room) { return first<&SpaceOccupancy::Covered::within>(p, room); }
    const SpaceOccupancy::Covered* surely_at(V2 p, float room) { return first<&SpaceOccupancy::Covered::surely_within>(p, room); }

private:
    template <auto Hit>
    const SpaceOccupancy::Covered* first(V2 p, float room) {
        for (size_t i = 0; i < entries.size(); ++i) {
            if ((entries[i].*Hit)(p, room)) {
                std::swap(entries[0], entries[i]);
                return &entries[0];
            }
        }
        return nullptr;
    }
};

// More than the rounding of any position or distance within `reach` of `centre`.
static float rounding_slack(V2 centre, float reach) {
    return 1.0f + 1e-5f * (std::fabs(centre.x) + std::fabs(centre.y) + reach);
}

// 0x5d1d30: the room a ship of a group is given.
static float group_room(const MovementConstants& k, const SpaceGroupShip& s) {
    const float turn_radius = s.turn_rate > 0.0f ? s.speed / s.turn_rate * kRadToDeg : 0.0f;
    return s.footprint * k.occupation_radius_coefficient_space + turn_radius * k.wait_operator_speed_coefficient;
}

// Whether a circle of `room` around `p` is off the spots given out.
static bool off_taken(std::span<const ReservedSpot> taken, V2 p, float room) {
    return std::none_of(taken.begin(), taken.end(), [&](const ReservedSpot& r) { return distance(p, r.pos) < r.radius + room; });
}

// Whether a ship with `room` around it can stand at `p`: inside the box, off the spots given out and off what it avoids.
static bool spot_free(SpaceOccupancy& occ, const SpaceGroupShip& s, V2 p, float room, uint32_t now,
                      std::span<const ObjectId> group, std::span<const ReservedSpot> taken) {
    if (!occ.inside_box(p) || !off_taken(taken, p, room)) return false;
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
                return validate ? spot_free(occ, s, p, room, now, group, taken) : off_taken(taken, p, room);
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

// Something that covers ground near an attacked target, on any layer.
struct Ground {
    SpaceOccupancy::Covered covered;
    float nearest, farthest;  // from the target, a little generous
};

// All that can stand in the way of an arc up to `farthest` from the target. Collected once for an order: the scans of an arc
// jump from side to side, and covered_near keeps one neighbourhood only.
static std::vector<Ground> ground_near(SpaceOccupancy& occ, uint32_t now, V2 target, float farthest) {
    const float slack = rounding_slack(target, farthest);
    std::vector<Ground> out;
    for (const SpaceOccupancy::Covered& c : occ.covered_near(now, target, farthest + slack))
        out.push_back({c, c.distance_to(target) - c.hull.outer() - slack,
                       std::max(distance(c.a, target), distance(c.b, target)) + c.hull.outer() + slack});
    return out;
}

// One arc of an attacking group (0x5d31e0) around the target. Its radius is negative on the far side. An angle is counted
// from the side the group comes from, clockwise as the group looks at the target.
struct AttackArc {
    const SpaceOccupancy& occ;
    const MovementConstants& k;
    V2 target, centre;
    std::span<const Ground> ground;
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
    // The places of one ship on the arc as it is now, `room` around each.
    struct Places {
        const AttackArc& arc;
        float room;
        Blockers blockers;

        Places(const AttackArc& on, const SpaceAttackShip& s, float around) : arc(on), room(around) {
            const float circle = distance(on.at(0.0f), on.target);
            for (const Ground& g : on.ground)
                if (g.nearest < circle + room && g.farthest > circle - room &&
                    blocks_spot(g.covered, s.ship.layer, s.ship.id, on.group, s.ship.mask))
                    blockers.entries.push_back(g.covered);
        }
        bool free(float angle) {
            const V2 p = arc.at(angle);
            return arc.occ.inside_box(p) && !blockers.at(p, room) && off_taken(arc.taken, p, room);
        }
    };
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
    static float nearest_free(Places& places) {
        constexpr float kStep = 4.0f * kDegToRad;
        float a = 0.0f;
        while (std::fabs(a) < kPi * 0.5f && !places.free(a)) a = a > 0.0f ? -a : kStep - a;
        return a;
    }
    // 0x5d07e0: the middle of the first free stretch of `width`, from one end of the arc on, else of the widest one.
    static float free_stretch(Places& places, float share, float width) {
        const float step = std::copysign(4.0f * kDegToRad, share);
        float from = 0.0f, to = 0.0f, begin = 0.0f;
        bool open = false;
        for (float a = std::copysign(width * 0.5f, -share); std::fabs(a) <= kPi * 0.5f; a += step) {
            if (places.free(a)) {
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
        Places places(*this, *ships[0], half);
        if (ships.size() == 1 || dist > radius * 3.0f) return nearest_free(places);
        width /= std::fabs(radius);
        const float want = -side / n / dist;
        const float left = free_stretch(places, share, width), right = free_stretch(places, -share, width);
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
        Places middle_places(*this, *ships[mid], room(*ships[mid]));
        while (std::fabs(angle - base_angle) < limit && !middle_places.free(angle))
            angle = angle > 0.0f ? -angle : kStep - angle;
        if (!(std::fabs(angle - base_angle) < limit)) return fail();
        give(ships[mid], angle);
        const auto along = [&](int step) {
            const float turn = static_cast<float>(step) * side;
            float a = angle;
            for (size_t i = mid + static_cast<size_t>(step), prev = mid; i < ships.size(); prev = i, i += static_cast<size_t>(step)) {
                a += turn * spacing(room(*ships[prev]) + room(*ships[i]));
                Places places(*this, *ships[i], room(*ships[i]));
                while (std::fabs(a - base_angle) < limit && !places.free(a)) a += turn * kStep;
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
    float outermost = 0.0f, roomiest = 0.0f;
    for (const SpaceAttackShip& s : ships) {
        outermost = std::max({outermost, s.stand_off, s.nearest});
        roomiest = std::max(roomiest, group_room(k, s.ship));
    }
    // A scan asks for at most kGap rooms, and AttackArc::at is off by less than a hundredth of the radius.
    const std::vector<Ground> ground = ground_near(occ, now, target, outermost * 1.01f + roomiest * AttackArc::kGap);
    AttackArc arc{occ, k, target, centre, ground, group, taken};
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

bool space_place_free(SpaceOccupancy& occ, const MovementConstants& k, V2 p, float radius, uint32_t layer, ObjectId self,
                      uint32_t now, uint32_t mask) {
    SpaceGroupShip ship;
    ship.id = self;
    ship.layer = layer;
    ship.mask = mask;
    return spot_free(occ, ship, p, std::max(radius * k.occupation_radius_coefficient_space, 1.0f), now, {}, {});
}

V2 find_space_destination(SpaceOccupancy& occ, const MovementConstants& k, V2 goal, V2 approach_from, float radius,
                          uint32_t layer, ObjectId self, uint32_t now, std::span<const ReservedSpot> reserved,
                          float start_radius, std::span<const ObjectId> group, uint32_t mask) {
    const float clear = std::max(radius * k.occupation_radius_coefficient_space, 1.0f);
    float r = (start_radius >= 0.0f ? start_radius : radius) * 1.34f;
    if (start_radius < 0.0f && r < clear) r = clear;
    constexpr int kRings = 40;
    const float reach = std::max(std::fabs(r), std::fabs(r + static_cast<float>(kRings) * k.destination_search_radius_increment_space));
    const float slack = rounding_slack(goal, reach);
    // Every candidate is tested against the same span of time, so the entries are fixed ground here, as the reserved spots
    // are. A ring's candidates are at most its radius from the goal, so only the entries that come that near matter:
    // `blockers` holds those within `covered`, and the few searches that go further out collect again.
    Blockers blockers;
    float covered = -1.0f;
    const auto cover = [&](float ring) {
        if (ring <= covered) return;
        covered = 4.0f * (ring + std::fabs(k.destination_search_radius_increment_space));
        blockers.entries.clear();
        const float limit = covered + slack + clear;
        for (const ReservedSpot& spot : reserved) {
            const SpaceOccupancy::Covered c{spot.pos, spot.pos, spot.radius};
            if (c.maybe_within(goal, limit)) blockers.entries.push_back(c);
        }
        for (const SpaceOccupancy::Covered& c : occ.covered_near(now, goal, limit))
            if (c.maybe_within(goal, limit) && blocks_spot(c, layer, self, group, mask)) blockers.entries.push_back(c);
    };
    cover(std::fabs(r));
    const auto is_free = [&](V2 p) { return occ.inside_box(p) && !blockers.at(p, clear); };
    if (is_free(goal)) return goal;
    const V2 ad = approach_from - goal;
    const float base = length_sq(ad) > 0.0f ? heading_deg(ad) : 0.0f;
    // Most candidates lie deep inside the hull at the goal. An estimate of the point (the angle advanced by one rotation per
    // step instead of the sines below) settles those: it is off by less than `slack`, so what it rejects the point itself
    // would be rejected for, and every other candidate gets the exact test. Two candidates of a ring are at most `r` times
    // the angle between them apart, so an estimate deep in the ground also settles those that follow within its depth (a
    // `slack` less for each of the two); the estimate then starts afresh behind them.
    const V2 fwd = dir_from_deg(base);
    for (int ring = 0; ring < kRings; ++ring, r += k.destination_search_radius_increment_space) {
        const uint32_t count = static_cast<uint32_t>(std::floor(kTwoPi * r / clear)) + 1u;
        cover(std::fabs(r));
        const double step = dmath::kTwoPi / static_cast<double>(count);
        const double step_cos = dmath::cos(step), step_sin = dmath::sin(step);
        double c = 1.0, s = 0.0;  // of the candidate's angle from `base`
        for (uint32_t i = 0; i < count; ++i) {
            const float ec = static_cast<float>(c), es = static_cast<float>(s);
            const V2 estimate = goal + V2{fwd.x * ec - fwd.y * es, fwd.y * ec + fwd.x * es} * (r * (0.5f + 0.25f * (1.0f + ec)));
            const SpaceOccupancy::Covered* in = blockers.surely_at(estimate, clear - slack);
            const double depth = in ? static_cast<double>(clear + in->hull.inner() - in->distance_to(estimate) - 2.0f * slack) : 0.0;
            if (const double settled = std::floor(depth / (static_cast<double>(std::fabs(r)) * step)); settled >= 1.0) {
                if (settled >= static_cast<double>(count - i)) break;
                i += static_cast<uint32_t>(settled);
                c = dmath::cos(step * static_cast<double>(i + 1));
                s = dmath::sin(step * static_cast<double>(i + 1));
                continue;
            }
            const double turned = c * step_cos - s * step_sin;
            s = s * step_cos + c * step_sin;
            c = turned;
            if (in) continue;
            const float a = 360.0f * static_cast<float>(i) / static_cast<float>(count);
            const float rad = r * (0.5f + 0.25f * (1.0f + dmath::cos(a * kDegToRad)));
            const V2 p = goal + dir_from_deg(base + a) * rad;
            if (is_free(p)) return p;
        }
    }
    return goal;
}

}  // namespace alamo::tactical::movement
