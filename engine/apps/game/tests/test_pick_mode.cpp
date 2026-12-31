// alamo_game_pick_mode_tests (#804, data-free): the tactical world picks (pick_mode.hpp).
//   * exclusion: starting any pick ends the running one, whichever two they are; a non-ability action starts nothing;
//   * each pick's left click (valid / invalid), right click (and the release after a right double press) and cancel;
//   * Esc, the pause menu and the order translator's hold, per pick.
// The ability pick's clicks run through TargetingController::update on a synthetic tree (one object at the origin).
#include <cstdio>
#include <vector>

#include "alamo/game/tactical_targeting.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"

using ::alamo::test::g_fail;
namespace game = alamo::game;
namespace ui = alamo::ui;
using game::PickClick;
using game::PickResult;
using game::WorldPick;

namespace {

constexpr WorldPick kAll[] = {WorldPick::Ability,    WorldPick::Reinforcement, WorldPick::Beacon,
                              WorldPick::BombingRun, WorldPick::Bombardment,   WorldPick::SpecialWeapon};
constexpr WorldPick kPlain[] = {WorldPick::Reinforcement, WorldPick::Beacon, WorldPick::BombingRun, WorldPick::Bombardment,
                                WorldPick::SpecialWeapon};

ui::HudAction ability_action(uint8_t type) {
    return ui::HudAction(ui::hud_act::BeginAbilityTargeting{.ability_type = type, .users = {5}});
}

// Starts `p` the way the host does (each with its own data).
void start(game::WorldPicks& w, WorldPick p) {
    switch (p) {
        case WorldPick::Ability: CHECK(w.begin_ability(ability_action(30))); break;  // TRACTOR_BEAM: an object pick
        case WorldPick::Reinforcement: w.begin_reinforcement(4242); break;
        case WorldPick::SpecialWeapon: w.begin_special_weapon(77, 3, false); break;
        default: w.begin(p); break;
    }
}

void exclusion() {
    for (const WorldPick a : kAll)
        for (const WorldPick b : kAll) {
            game::WorldPicks w;
            CHECK(!w.any() && w.active() == WorldPick::None);
            start(w, a);
            CHECK(w.active() == a);
            WorldPick ended = WorldPick::None;
            switch (b) {
                case WorldPick::Ability: CHECK(w.begin_ability(ability_action(30))); ended = a; break;
                case WorldPick::Reinforcement: ended = w.begin_reinforcement(4242); break;
                case WorldPick::SpecialWeapon: ended = w.begin_special_weapon(77, 3, false); break;
                default: ended = w.begin(b); break;
            }
            CHECK(ended == a);       // the running pick was ended...
            CHECK(w.active() == b);  // ...and only the new one runs
            CHECK(w.ability().active() == (b == WorldPick::Ability));
            CHECK((w.reinforcement_unit() != 0) == (b == WorldPick::Reinforcement));
            CHECK((w.special_weapon() != alamo::objects::kNoObjectId) == (b == WorldPick::SpecialWeapon));
        }
    // a HUD action that is no BeginAbilityTargeting starts nothing and keeps the running pick
    game::WorldPicks w;
    w.begin(WorldPick::BombingRun);
    const ui::HudAction other(ui::hud_act::BeginReinforcement{9});
    CHECK(!w.begin_ability(other) && w.is(WorldPick::BombingRun));
    // begin() only starts the data-free picks; a reinforcement of unit 0 or no weapon starts nothing
    CHECK(w.begin(WorldPick::Reinforcement) == WorldPick::BombingRun && !w.any());
    w.begin(WorldPick::Beacon);
    CHECK(w.begin_reinforcement(0) == WorldPick::Beacon && !w.any());
    CHECK(w.begin_special_weapon(alamo::objects::kNoObjectId, 0, false) == WorldPick::None && !w.any());
    // the payload of the running pick
    w.begin_reinforcement(4242);
    CHECK(w.reinforcement_unit() == 4242 && w.special_weapon() == alamo::objects::kNoObjectId);
    w.begin_special_weapon(77, 3, true);
    CHECK(w.reinforcement_unit() == 0 && w.special_weapon() == 77 && w.special_weapon_pointer() == 3 && w.special_weapon_station());
}

void clicks() {
    CHECK(game::pick_click(false, false, false) == PickClick::None);
    CHECK(game::pick_click(true, false, false) == PickClick::Confirm);
    CHECK(game::pick_click(false, true, false) == PickClick::Cancel);
    CHECK(game::pick_click(true, true, false) == PickClick::Cancel);   // the right click wins
    CHECK(game::pick_click(false, true, true) == PickClick::None);     // the release after a right double press
    CHECK(game::pick_click(true, true, true) == PickClick::Confirm);
    for (const WorldPick p : kPlain) {
        // left click on a valid point / target: confirmed, the pick ends
        game::WorldPicks w;
        start(w, p);
        CHECK(w.click(p, PickClick::None, true) == PickResult::None && w.is(p));
        CHECK(w.click(p, PickClick::Confirm, true) == PickResult::Confirmed && !w.any());
        // left click on an invalid one: the pick stays on, except the beacon's, which ends without a beacon
        start(w, p);
        const PickResult r = w.click(p, PickClick::Confirm, false);
        if (p == WorldPick::Beacon) CHECK(r == PickResult::Dropped && !w.any());
        else CHECK(r == PickResult::Refused && w.is(p));
        // right click: cancelled
        start(w, p);
        CHECK(w.click(p, PickClick::Cancel, true) == PickResult::Cancelled && !w.any());
        // cancel by the host (a toggle off, a pick that cannot run any more)
        start(w, p);
        CHECK(w.end(p) && !w.any() && !w.end(p));
        // a click for a pick that is not the running one does nothing
        start(w, p);
        const WorldPick other = p == WorldPick::Beacon ? WorldPick::BombingRun : WorldPick::Beacon;
        CHECK(w.click(other, PickClick::Confirm, true) == PickResult::None && w.is(p));
        CHECK(!w.end(other) && w.is(p));
        CHECK(w.click(WorldPick::Ability, PickClick::Cancel, true) == PickResult::None && w.is(p));
        std::vector<ui::UiOrder> none;
        CHECK(!w.update_ability(ui::InputState{}, ui::Bindings{}, ui::OrderContext{}, none) && none.empty());
    }
}

ui::InputFrame mouse_frame(int32_t x, int32_t y, uint8_t down, uint8_t pressed, uint8_t released, double time) {
    ui::InputFrame f;
    f.time = time;
    f.dt = 1.0f / 30.0f;
    f.width = 800;
    f.height = 600;
    f.mouse_x = x;
    f.mouse_y = y;
    f.buttons_down = down;
    f.buttons_pressed = pressed;
    f.buttons_released = released;
    return f;
}

// The ability pick's left click, right click and cancel (its clicks are TargetingController's).
void ability() {
    ui::TacticalCameraController cam;  // space defaults: the screen centre looks at the origin
    ui::OrderContext ctx;
    ctx.mode = ui::UiMode::Space;
    ctx.local_player = 0;
    ctx.view = ui::make_view(cam.params(800.0f / 600.0f), 800, 600);
    alamo::tactical::TreeSet trees(2);
    alamo::tactical::TreeMembership m;
    m.owner = 1;
    CHECK(trees.add(static_cast<alamo::tactical::EntityHandle>(77), {{-20, -20, -20}, {20, 20, 20}}, 1u, m));
    ctx.trees = &trees;
    const uint8_t L = ui::button_bit(ui::Button::Left), R = ui::button_bit(ui::Button::Right);
    ui::Bindings keys;
    auto click = [&](game::TacticalTargeting& w, ui::InputState& in, int32_t x, int32_t y, uint8_t bit, double t, std::vector<alamo::commands::EventData>& out) {
        in.update(mouse_frame(x, y, bit, bit, 0, t));
        const bool a = w.update_ability(in, keys, ctx, false, out);
        in.update(mouse_frame(x, y, 0, 0, bit, t + 0.05));
        const bool b = w.update_ability(in, keys, ctx, false, out);
        return a && b;
    };
    {  // left click on the object: command 40, the pick ends
        game::TacticalTargeting w;
        ui::InputState in;
        w.begin_ability(ability_action(30));
        std::vector<alamo::commands::EventData> out;
        CHECK(click(w, in, 400, 300, L, 1.0, out));
        CHECK(out.size() == 1 && out[0] == alamo::commands::ev::ability({5}, 30, 77) && !w.picks().any());
    }
    {  // left click on empty space: the object pick keeps waiting
        game::TacticalTargeting w;
        ui::InputState in;
        w.begin_ability(ability_action(30));
        std::vector<alamo::commands::EventData> out;
        CHECK(click(w, in, 5, 5, L, 1.0, out));
        CHECK(out.empty() && w.picks().is(WorldPick::Ability));
    }
    {  // right click: cancelled, nothing sent
        game::TacticalTargeting w;
        ui::InputState in;
        w.begin_ability(ability_action(30));
        std::vector<alamo::commands::EventData> out;
        CHECK(click(w, in, 400, 300, R, 1.0, out));
        CHECK(out.empty() && !w.picks().any() && w.picks().ability().cancelled() == 1);
    }
    {  // cancel by the host: the pause menu ends it, as does a modal dialog
        game::TacticalTargeting w;
        w.begin_ability(ability_action(30));
        w.pause();
        CHECK(!w.picks().any());
        ui::InputState in;
        std::vector<alamo::commands::EventData> out;
        CHECK(!click(w, in, 400, 300, L, 2.0, out) && out.empty());  // not running: the world input is not taken
    }
}

// Esc, the pause menu and the order translator's hold, per pick.
void escape_pause_orders() {
    for (const WorldPick p : kAll) {
        game::WorldPicks w;
        start(w, p);
        const bool esc_ends = p != WorldPick::Ability && p != WorldPick::SpecialWeapon;
        CHECK(w.escape_goes_to_pick() == (p != WorldPick::SpecialWeapon));
        CHECK(w.escape() == (esc_ends ? p : WorldPick::None));
        CHECK(w.is(p) == !esc_ends);
        start(w, p);
        w.pause();
        CHECK(w.is(p) == (p != WorldPick::Ability));
        start(w, p);
        CHECK(w.holds_orders() == (p == WorldPick::BombingRun || p == WorldPick::Bombardment || p == WorldPick::SpecialWeapon));
        CHECK(w.strike() == (p == WorldPick::BombingRun || p == WorldPick::Bombardment));
        CHECK((w.special_weapon_pointer() == 3) == (p == WorldPick::SpecialWeapon));
        CHECK(w.end() == p && !w.any() && !w.holds_orders() && !w.escape_goes_to_pick());
    }
    game::WorldPicks w;
    CHECK(w.escape() == WorldPick::None && w.end() == WorldPick::None);
}

}  // namespace

ALAMO_TEST_MAIN("alamo_game_pick_mode_tests") {
    exclusion();
    clicks();
    ability();
    escape_pause_orders();
    return ::alamo::test::report("alamo_game_pick_mode_tests");
}
