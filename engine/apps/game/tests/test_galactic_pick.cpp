// alamo_game_galactic_pick_tests (#926, data-free): the galactic click and drag routing (galactic_pick.hpp) on hand-built
// pick spheres, rays straight down the -Z axis:
//   * a left click on a fleet inside / in front of its planet's sphere offers the fleets alone (the fleet, not the planet);
//   * a right click on a fleet orbiting a revealed planet resolves to that planet (with the planet's owner); on a fleet
//     orbiting an unrevealed planet, or on the unrevealed planet, it offers no move target;
//   * a left drag from an own fleet to a different revealed planet (or a fleet orbiting it) yields (fleet, planet); a drag
//     to an unrevealed planet, back to the source planet, or from a foreign fleet yields nothing.
#include <cstdio>
#include <optional>
#include <vector>

#include "alamo/game/galactic_pick.hpp"
#include "alamo/test/support.hpp"

using namespace alamo;
using ::alamo::test::g_fail;

namespace {

constexpr int32_t kLocal = 0, kOther = 2;
constexpr uint32_t kHome = 10, kEnemy = 20, kHidden = 30;          // planets
constexpr uint32_t kOwnFleet = 100, kForeign = 200, kOwnAtHidden = 300;  // fleets

ui::PickSphere sphere(uint32_t id, float x, float y, float z, float r, int32_t owner, ui::PickKind kind) {
    ui::PickSphere s;
    s.id = id;
    s.center = {x, y, z};
    s.radius = r;
    s.owner = owner;
    s.kind = kind;
    return s;
}

// Home (revealed, local) with an own fleet inside and in front of its sphere; Enemy (revealed, foreign) with a foreign
// fleet beside it; Hidden (unrevealed) with an own fleet beside it.
const std::vector<ui::PickSphere> kItems = {
    sphere(kHome, 0, 0, 0, 50, kLocal, ui::PickKind::Planet),
    sphere(kEnemy, 500, 0, 0, 50, kOther, ui::PickKind::Planet),
    sphere(kHidden, -500, 0, 0, 50, -1, ui::PickKind::Planet),
    sphere(kOwnFleet, 0, 30, 20, 10, kLocal, ui::PickKind::Fleet),
    sphere(kForeign, 560, 0, 0, 10, kOther, ui::PickKind::Fleet),
    sphere(kOwnAtHidden, -560, 0, 0, 10, kLocal, ui::PickKind::Fleet),
};

tactical::Ray down(float x, float y) { return {{x, y, 1000.0f}, {0.0f, 0.0f, -1.0f}, 2000.0f}; }

game::GalacticPickInput input() {
    game::GalacticPickInput in;
    in.items = kItems;
    in.local_player = kLocal;
    in.fleet_planet = [](uint32_t fleet) -> uint32_t {
        switch (fleet) {
            case kOwnFleet: return kHome;
            case kForeign: return kEnemy;
            case kOwnAtHidden: return kHidden;
            default: return 0;
        }
    };
    in.move_target = [](uint32_t planet) { return planet == kHome || planet == kEnemy; };
    return in;
}

game::GalacticPick click(bool right, float x, float y) {
    game::GalacticPickInput in = input();
    in.mouse = down(x, y);
    (right ? in.right : in.left).click = true;
    return game::galactic_pick(in);
}

std::optional<ui::PickSphere> hit(const game::GalacticPick& p, float x, float y) {
    const auto i = ui::pick_spheres(p.click_items, down(x, y));
    return i ? std::optional<ui::PickSphere>(p.click_items[*i]) : std::nullopt;
}

std::optional<game::GalacticDragMove> drag(float x0, float y0, float x1, float y1) {
    game::GalacticPickInput in = input();
    in.mouse = down(x1, y1);
    in.left.drag_ended = true;
    in.drag_from = down(x0, y0);
    in.drag_to = down(x1, y1);
    return game::galactic_pick(in).drag_move;
}

void left_click() {
    // the scene is the playtest's: the plain nearest-sphere pick gives the planet (its sphere is entered first)
    const auto plain = ui::pick_spheres(kItems, down(0, 30));
    CHECK(plain && kItems[*plain].id == kHome);
    const game::GalacticPick p = click(false, 0, 30);
    const auto h = hit(p, 0, 30);
    CHECK(h && h->id == kOwnFleet && h->kind == ui::PickKind::Fleet);
    CHECK(p.click_items.size() == 3);  // the fleets alone
    for (const ui::PickSphere& s : p.click_items) CHECK(s.kind == ui::PickKind::Fleet);
    // a left click that hits no fleet: every sphere (the planet is picked)
    const game::GalacticPick q = click(false, 0, 0);
    CHECK(q.click_items.size() == kItems.size());
    const auto hp = hit(q, 0, 0);
    CHECK(hp && hp->id == kHome && hp->kind == ui::PickKind::Planet);
    CHECK(!q.drag_move);
    // no click: every sphere
    game::GalacticPickInput idle = input();
    idle.mouse = down(0, 30);
    CHECK(game::galactic_pick(idle).click_items.size() == kItems.size());
    CHECK(game::galactic_pick(idle).fleets.size() == 3);
}

void right_click() {
    // a fleet orbiting a revealed planet -> that planet, with the planet's owner
    const auto e = hit(click(true, 560, 0), 560, 0);
    CHECK(e && e->id == kEnemy && e->kind == ui::PickKind::Planet && e->owner == kOther);
    const auto h = hit(click(true, 0, 30), 0, 30);
    CHECK(h && h->id == kHome && h->kind == ui::PickKind::Planet);
    // the revealed planet itself
    const auto p = hit(click(true, 500, 0), 500, 0);
    CHECK(p && p->id == kEnemy);
    // a fleet orbiting an unrevealed planet, and the unrevealed planet: no move target
    CHECK(!hit(click(true, -560, 0), -560, 0));
    CHECK(!hit(click(true, -500, 0), -500, 0));
    for (const ui::PickSphere& s : click(true, 0, 0).click_items) CHECK(s.kind == ui::PickKind::Planet && s.id != kHidden);
}

void drags() {
    // own fleet -> a different revealed planet, or a drop on a fleet orbiting it
    const auto a = drag(0, 30, 500, 0);
    CHECK(a && a->fleet == kOwnFleet && a->planet == kEnemy);
    const auto b = drag(0, 30, 560, 0);
    CHECK(b && b->fleet == kOwnFleet && b->planet == kEnemy);
    const auto c = drag(-560, 0, 0, 0);  // own fleet at the hidden planet -> home
    CHECK(c && c->fleet == kOwnAtHidden && c->planet == kHome);
    // nothing: an unrevealed planet, back to the source planet, from a foreign fleet, from a planet, onto nothing
    CHECK(!drag(0, 30, -500, 0));
    CHECK(!drag(0, 30, 0, 0));
    CHECK(!drag(560, 0, 0, 0));
    CHECK(!drag(500, 0, 0, 0));
    CHECK(!drag(0, 30, 250, 250));
    // a release that ended no drag: nothing
    game::GalacticPickInput in = input();
    in.drag_from = down(0, 30);
    in.drag_to = down(500, 0);
    in.left.click = true;
    CHECK(!game::galactic_pick(in).drag_move);
}

}  // namespace

int main() {
    left_click();
    right_click();
    drags();
    return ::alamo::test::report("alamo_game_galactic_pick_tests");
}
