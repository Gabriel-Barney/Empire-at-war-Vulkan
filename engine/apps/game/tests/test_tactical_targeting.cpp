// alamo_game_tactical_targeting_tests (#1511, data-free): the tactical targeting module (tactical_targeting.hpp) driven by
// clicks on a hand-built battle read view (alamo/test/stub_battle_view.hpp).
//   * the land strike picks (bombing run, bombardment): begin, refuse, confirm (command 28 / 54 and the Incoming cue),
//     cancel (right click, Esc, the toggle), the silent end once the strike stops being available, the strike blob.
// Expected commands and cues are the host's before the module (app_input.cpp, HUD_GAPS §9.4 - §9.6, #717).
#include <cmath>
#include <cstdio>
#include <vector>

#include "alamo/galactic/economy.hpp"
#include "alamo/game/battle_input.hpp"
#include "alamo/game/game_input.hpp"
#include "alamo/ui/camera.hpp"
#include "alamo/test/stub_battle_view.hpp"
#include "alamo/test/support.hpp"

using ::alamo::test::g_fail;
namespace game = alamo::game;
namespace commands = alamo::commands;
namespace tactical = alamo::tactical;
using alamo::test::StubBattleView;
using game::PickClick;
using game::TargetingCue;
using game::WorldPick;

namespace {

constexpr int32_t kMe = 1;
constexpr alamo::objects::TypeIndex kBomber = 41, kBombardShip = 57;

// A land battle where both strikes are ready; a point is valid for either with x >= 0.
struct Battle {
    StubBattleView view;
    alamo::galactic::FactionRules faction;
    game::TacticalTargeting t;

    Battle() {
        StubBattleView::Player& me = view.player(kMe);
        me.bombing_run_available = true;
        me.bombardment_shown = true;
        me.bomber_type = kBomber;
        me.bombard_ship_type = kBombardShip;
        me.bombing_run_target_ok = [](alamo::Vec3 p) { return p.x >= 0.0f; };
        me.bombardment_target_ok = [](alamo::Vec3 p) { return p.x >= 0.0f; };
        faction.xml_fields = {{"Bombing_Run_Shadow_Blob_Material_Name", "bomb_blob"}, {"Bombing_Run_Blob_Size", "80"},
                              {"Bombardment_Shadow_Blob_Material_Name", "bombard_blob"}, {"Bombardment_Blob_Size", "30"}};
    }
    game::TargetingContext ctx() const {
        game::TargetingContext c;
        c.view = &view;
        c.player = kMe;
        c.faction = &faction;
        return c;
    }
};

// The cursor straight above (x, y) over a terrain 5 high.
game::TargetingInput at(float x, float y, PickClick click = PickClick::None) {
    game::TargetingInput in;
    in.ray = {{x, y, 1000.0f}, {0.0f, 0.0f, -2000.0f}, 1.0f};
    in.click = click;
    in.ground_height = [](float, float) { return 5.0f; };
    return in;
}

TargetingCue type_cue(alamo::objects::TypeIndex type, std::string_view tag) { return {TargetingCue::Kind::TypeSfx, type, tag}; }
TargetingCue faction_cue(std::string_view tag) { return {TargetingCue::Kind::FactionSfx, alamo::objects::kNone, tag}; }
const TargetingCue kNegative{TargetingCue::Kind::Negative, alamo::objects::kNone, {}};

bool near(float a, float b) { return std::fabs(a - b) < 0.5f; }  // the command's fields are quantized

bool cues_are(const game::TargetingResult& r, std::vector<TargetingCue> want) { return r.cues == want; }

// The example of #1511: start a bombing run, click an invalid point (refused, the pick stays), click a valid one (the
// BombingRun command and its cue).
void bombing_run_confirm_refuse() {
    ::alamo::test::section("bombing run: refuse then confirm");
    Battle b;
    game::TargetingResult r = b.t.toggle_strike(WorldPick::BombingRun, b.ctx());
    CHECK(b.t.picks().is(WorldPick::BombingRun));
    CHECK(cues_are(r, {type_cue(kBomber, "SFXEvent_Bomb_Run_Select_Target")}));
    CHECK(r.commands.empty());

    // hovering: the blob under the cursor, green on a valid point, red on an invalid one
    r = b.t.update_strike(b.ctx(), at(10.0f, 20.0f));
    CHECK(r.cues.empty() && r.commands.empty() && !r.click_used);
    CHECK(b.t.strike_blob().has_value());
    if (b.t.strike_blob()) {
        const game::TargetBlob& blob = *b.t.strike_blob();
        CHECK(blob.material == "bomb_blob" && blob.half_size == 40.0f);  // Bombing_Run_Blob_Size is the full side
        CHECK(blob.center.x == 10.0f && blob.center.y == 20.0f && blob.center.z == 5.0f);
        CHECK(blob.color[0] == 0.0f && blob.color[1] == 1.0f && blob.color[3] == 1.0f);
    }
    r = b.t.update_strike(b.ctx(), at(-10.0f, 20.0f, PickClick::Confirm));
    CHECK(b.t.picks().is(WorldPick::BombingRun));  // refused: the pick stays on
    CHECK(r.click_used && r.commands.empty());
    CHECK(cues_are(r, {kNegative}));
    CHECK(b.t.strike_blob() && b.t.strike_blob()->color[0] == 1.0f && b.t.strike_blob()->color[1] == 0.0f);

    r = b.t.update_strike(b.ctx(), at(30.0f, 40.0f, PickClick::Confirm));
    CHECK(!b.t.picks().any());
    CHECK(r.click_used);
    CHECK(r.commands.size() == 1);
    if (r.commands.size() == 1) {
        CHECK(r.commands[0].type() == commands::EventType::BombingRun);
        CHECK(near(r.commands[0].f("x"), 30.0f) && near(r.commands[0].f("y"), 40.0f) && near(r.commands[0].f("z"), 5.0f));
    }
    CHECK(cues_are(r, {type_cue(kBomber, "SFXEvent_Bomb_Run_Incoming")}));
    CHECK(!b.t.strike_blob());

    // ended: a further click is no pick's
    r = b.t.update_strike(b.ctx(), at(30.0f, 40.0f, PickClick::Confirm));
    CHECK(r.commands.empty() && r.cues.empty() && !r.click_used);
}

void bombardment_confirm() {
    ::alamo::test::section("bombardment: confirm");
    Battle b;
    game::TargetingResult r = b.t.toggle_strike(WorldPick::Bombardment, b.ctx());
    CHECK(b.t.picks().is(WorldPick::Bombardment));
    CHECK(cues_are(r, {type_cue(kBombardShip, "SFXEvent_Bomb_Run_Select_Target")}));  // retail's +0x1360 read
    r = b.t.update_strike(b.ctx(), at(1.0f, 2.0f));
    CHECK(b.t.strike_blob() && b.t.strike_blob()->material == "bombard_blob" && b.t.strike_blob()->half_size == 30.0f);
    r = b.t.update_strike(b.ctx(), at(1.0f, 2.0f, PickClick::Confirm));
    CHECK(!b.t.picks().any() && r.click_used);
    CHECK(r.commands.size() == 1 && r.commands[0].type() == commands::EventType::PlanetaryBombard);
    CHECK(cues_are(r, {type_cue(kBombardShip, "SFXEvent_Bombard_Incoming")}));

    // no striking type known: the command still goes, with no cue
    b.view.player(kMe).bombard_ship_type = alamo::objects::kNone;
    r = b.t.toggle_strike(WorldPick::Bombardment, b.ctx());
    CHECK(r.cues.empty() && b.t.picks().is(WorldPick::Bombardment));
    r = b.t.update_strike(b.ctx(), at(1.0f, 2.0f, PickClick::Confirm));
    CHECK(r.commands.size() == 1 && r.cues.empty());
}

void cancel() {
    ::alamo::test::section("strike cancel");
    for (const WorldPick p : {WorldPick::BombingRun, WorldPick::Bombardment}) {
        const std::string_view cancelled =
            p == WorldPick::Bombardment ? "SFXEvent_Bombard_Cancelled" : "SFXEvent_Bombing_Run_Cancelled";
        Battle b;
        // the release after a right double press does nothing
        b.t.toggle_strike(p, b.ctx());
        game::TargetingResult r = b.t.update_strike(b.ctx(), at(1.0f, 1.0f, game::pick_click(false, true, true)));
        CHECK(b.t.picks().is(p) && r.cues.empty() && !r.click_used);
        // a right click
        r = b.t.update_strike(b.ctx(), at(1.0f, 1.0f, PickClick::Cancel));
        CHECK(!b.t.picks().any() && r.commands.empty() && !r.click_used);
        CHECK(cues_are(r, {faction_cue(cancelled)}));
        CHECK(!b.t.strike_blob());
        // Esc
        b.t.toggle_strike(p, b.ctx());
        b.t.update_strike(b.ctx(), at(1.0f, 1.0f));
        WorldPick ended = WorldPick::None;
        r = b.t.escape(&ended);
        CHECK(ended == p && !b.t.picks().any() && !b.t.strike_blob());
        CHECK(cues_are(r, {faction_cue(cancelled)}));
        // the toggle
        b.t.toggle_strike(p, b.ctx());
        r = b.t.toggle_strike(p, b.ctx());
        CHECK(!b.t.picks().any() && cues_are(r, {faction_cue(cancelled)}));
        // Esc with no pick: nothing
        r = b.t.escape(&ended);
        CHECK(ended == WorldPick::None && r.cues.empty());
    }
    // starting the other strike ends the running one silently
    Battle b;
    b.t.toggle_strike(WorldPick::BombingRun, b.ctx());
    const game::TargetingResult r = b.t.toggle_strike(WorldPick::Bombardment, b.ctx());
    CHECK(b.t.picks().is(WorldPick::Bombardment));
    CHECK(cues_are(r, {type_cue(kBombardShip, "SFXEvent_Bomb_Run_Select_Target")}));
}

// The strike stops being available: the pick ends with no cue and no command, even on a click frame.
void silent_end() {
    ::alamo::test::section("strike silent end");
    {
        Battle b;  // the bombing run is used up
        b.t.toggle_strike(WorldPick::BombingRun, b.ctx());
        b.view.player(kMe).bombing_run_available = false;
        const game::TargetingResult r = b.t.update_strike(b.ctx(), at(5.0f, 5.0f, PickClick::Confirm));
        CHECK(!b.t.picks().any() && r.cues.empty() && r.commands.empty() && !r.click_used && !b.t.strike_blob());
    }
    {
        Battle b;  // the story locks the controls
        b.t.toggle_strike(WorldPick::BombingRun, b.ctx());
        game::TargetingContext c = b.ctx();
        c.controls_locked = true;
        const game::TargetingResult r = b.t.update_strike(c, at(5.0f, 5.0f));
        CHECK(!b.t.picks().any() && r.cues.empty());
    }
    {
        Battle b;  // the bombardment switch is gone; a controls lock alone does not end it
        b.t.toggle_strike(WorldPick::Bombardment, b.ctx());
        game::TargetingContext c = b.ctx();
        c.controls_locked = true;
        b.t.update_strike(c, at(5.0f, 5.0f));
        CHECK(b.t.picks().is(WorldPick::Bombardment));
        b.view.player(kMe).bombardment_shown = false;
        const game::TargetingResult r = b.t.update_strike(b.ctx(), at(5.0f, 5.0f, PickClick::Confirm));
        CHECK(!b.t.picks().any() && r.cues.empty() && r.commands.empty());
    }
    for (const WorldPick p : {WorldPick::BombingRun, WorldPick::Bombardment}) {
        Battle b;  // space, or no battle
        b.t.toggle_strike(p, b.ctx());
        game::TargetingContext c = b.ctx();
        c.space = true;
        CHECK(b.t.update_strike(c, at(5.0f, 5.0f)).cues.empty() && !b.t.picks().any());
        b.t.toggle_strike(p, b.ctx());
        c = b.ctx();
        c.view = nullptr;
        CHECK(b.t.update_strike(c, at(5.0f, 5.0f)).cues.empty() && !b.t.picks().any());
        // and with no battle, the toggle starts nothing
        CHECK(b.t.toggle_strike(p, c).cues.empty() && !b.t.picks().any());
    }
}

// No ground under the cursor (a ray that misses the terrain), a blocked world and a faction with no blob material.
void edges() {
    ::alamo::test::section("strike edges");
    Battle b;
    b.t.toggle_strike(WorldPick::BombingRun, b.ctx());
    game::TargetingInput sky = at(5.0f, 5.0f, PickClick::Confirm);
    sky.ray.dir = {0.0f, 0.0f, 2000.0f};  // looking up
    game::TargetingResult r = b.t.update_strike(b.ctx(), sky);
    CHECK(b.t.picks().is(WorldPick::BombingRun) && r.click_used && r.cues.empty() && !b.t.strike_blob());  // silent refuse
    game::TargetingInput blocked = at(5.0f, 5.0f, PickClick::Confirm);
    blocked.world_blocked = true;
    r = b.t.update_strike(b.ctx(), blocked);
    CHECK(b.t.picks().is(WorldPick::BombingRun) && !r.click_used && r.commands.empty() && !b.t.strike_blob());
    b.faction.xml_fields.clear();
    r = b.t.update_strike(b.ctx(), at(5.0f, 5.0f));
    CHECK(b.t.picks().is(WorldPick::BombingRun) && !b.t.strike_blob());  // targeting stays on without a blob
    b.t.reset();
    CHECK(!b.t.picks().any());
}

void ability_preview() {
    Battle b;
    auto& record = b.view.unit(5).records[5];
    record.effective_radius = 25;
    record.area_effect_decal_distance = 4;
    b.faction.xml_fields = {{"Land_Ability_Targeting_Range_Overlay_Material_Name", "range"},
                            {"Land_Area_Effect_Range_Overlay_Material_Name", "area"}};
    game::TargetingQueries q;
    q.position = [](alamo::objects::ObjectId id) -> std::optional<alamo::Vec3> {
        if (id == 5) return alamo::Vec3{10, 20, 3};
        return std::nullopt;
    };
    b.t.begin_ability(alamo::ui::HudAction(alamo::ui::hud_act::BeginAbilityTargeting{.ability_type = 5, .users = {5}}));
    b.t.update_world(b.ctx(), at(13, 15), q);
    const auto& rings = b.t.rings();
    CHECK(rings.size() == 2);
    if (rings.size() == 2) {
        CHECK(rings[0].material == "range" && near(rings[0].center.x, 10) && near(rings[0].half_size, 25));
        CHECK(rings[1].material == "area" && near(rings[1].center.x, 13) && near(rings[1].center.z, 5) && near(rings[1].half_size, 4));
    }
    b.t.pause();
    CHECK(!b.t.picks().any() && b.t.rings().empty());
}

void drop_beacon_and_aim() {
    Battle b;
    auto ctx = b.ctx();
    game::TargetingQueries q;
    q.drop_ok = [](alamo::objects::ObjectId id, float x, float) { return id == 13 && x > 0; };
    q.drop_half_size = [](uint32_t, float, float) { return 30.0f; };
    b.view.player(kMe).reserves.push_back({13, 7});
    b.faction.xml_fields.push_back({"Reinforcements_Shadow_Blob_Material_Name", "drop"});
    auto& t = b.t;
    auto update = [&](float x, PickClick click) { return t.update_world(ctx, at(x, 2, click), q); };
    t.begin_drop(ctx, 13);
    auto r = update(-1, PickClick::None);
    CHECK(!r.drop_refused && !r.click_used && r.commands.empty());
    CHECK(t.drop_blob() && t.drop_blob()->material == "drop" && near(t.drop_blob()->half_size, 30));
    // #1774: a later world click cannot stand in for releasing the held portrait.
    r = update(1, PickClick::Confirm);
    CHECK(!t.picks().any() && !t.drop_blob() && !r.dropped && r.commands.empty());
    CHECK(update(1, PickClick::Confirm).commands.empty());
    t.begin_drop(ctx, 13);
    auto release = at(1, 2);
    release.released_reserve = 14;
    r = t.update_world(ctx, release, q);
    CHECK(!t.picks().any() && r.commands.empty());
    t.begin_drop(ctx, 13);
    release.released_reserve = 13;
    r = t.update_world(ctx, release, q);
    CHECK(!t.picks().any() && !t.drop_blob() && r.dropped && r.commands.size() == 1);
    if (!r.commands.empty()) {
        CHECK(r.commands.front().u("unit") == 13);
        CHECK(r.commands.front().type() == commands::EventType::Reinforce && near(r.commands.front().f("z"), 5));
        CHECK(cues_are(r, {faction_cue("Reinforcements_Enroute_SFXEvent")}));
    }
    t.begin_drop(ctx, 13);
    r = update(1, PickClick::Cancel);
    CHECK(r.click_used && !t.picks().any() && cues_are(r, {faction_cue("Reinforcements_Cancelled_SFXEvent")}));
    t.begin_drop(ctx, 13);
    for (int i = 0; i < 2; ++i) {
        update(1, PickClick::None);
        CHECK(t.drop_valid());
        r = t.update_world(ctx, release, q);
        CHECK(!t.picks().any() && r.click_used && r.placement_click && r.dropped && r.commands.size() == 1);
        if (!r.commands.empty()) CHECK(r.commands.front().u("unit") == 13);
        CHECK(t.update_world(ctx, release, q).commands.empty());
        t.begin_drop(ctx, 13);
    }
    auto refused = at(-1, 2);
    refused.released_reserve = 13;
    r = t.update_world(ctx, refused, q);
    CHECK(!t.drop_valid() && r.drop_refused && !t.picks().any() && r.commands.empty());
    t.begin_drop(ctx, 13);
    // Focus loss cancels the pick before the window's synthetic release is routed.
    update(1, PickClick::None);
    CHECK(t.drop_valid() && t.drop_blob());
    t.escape();
    CHECK(!t.picks().any() && !t.drop_blob());
    CHECK(t.update_world(ctx, release, q).commands.empty());
    t.begin_drop(ctx, 13);
    release.world_blocked = true;
    r = t.update_world(ctx, release, q);
    CHECK(!t.picks().any() && r.commands.empty());
    t.begin_drop(ctx, 13);
    b.view.reinforce_refusals[13] = commands::RejectReason::QueueFull;
    r = update(1, PickClick::Confirm);
    CHECK(!t.picks().any() && !r.click_used && r.commands.empty() && r.cues.empty());

    t.toggle_beacon(ctx, 4.999, 5.0f);
    CHECK(!t.picks().any());
    t.toggle_beacon(ctx, 5.0, 5.0f);
    auto sky = at(1, 1, PickClick::Confirm);
    sky.ray.dir.z = 0;
    r = t.update_world(ctx, sky, q);
    CHECK(!r.beacon && r.click_used && !t.picks().any());
    t.toggle_beacon(ctx, 5.0, 5.0f);
    r = update(1, PickClick::Cancel);
    CHECK(!r.beacon && r.click_used && !t.picks().any());
    t.toggle_beacon(ctx, 5.0, 5.0f);
    r = update(7, PickClick::Confirm);
    CHECK(r.beacon && near(r.beacon->x, 7) && near(r.beacon->y, 2) && !t.picks().any());

    ctx.space = true;
    b.view.player(kMe).special_weapons_allowed = true;
    q.aim = [] { return game::SpaceAim{12, 1.0f, 2, false}; };
    q.pick_target = [] { return 17u; };
    q.can_target = [](auto, auto) { return false; };
    t.toggle_aim(ctx, q.aim(), false);
    r = update(1, PickClick::Confirm);
    CHECK(r.click_used && r.commands.empty() && r.cues.empty() && t.picks().is(WorldPick::SpecialWeapon));
    q.can_target = [](auto source, auto target) { return source == 12 && target == 17; };
    r = update(1, PickClick::Confirm);
    CHECK(!t.picks().any() && r.commands.size() == 1 && r.commands.front().type() == commands::EventType::SpecialWeaponFire);
    if (!r.commands.empty()) {
        CHECK(r.commands.front().u("weapon") == 12 && r.commands.front().u("target") == 17);
        CHECK(r.commands.front().u("player") == kMe && r.commands.front().u("at_position") == 0);
    }
    t.toggle_aim(ctx, q.aim(), false);
    r = update(1, PickClick::Cancel);
    CHECK(!r.click_used && r.commands.empty() && !t.picks().any());
}

}  // namespace

namespace {
void battle_clicks() {
    namespace ui = alamo::ui;
    Battle b;
    game::BattleInput router;
    game::GameInput input;
    auto& mouse = input.world;
    ui::Bindings bindings;
    ui::OrderContext orders;
    orders.local_player = kMe;
    ui::OrderTranslator translator;
    translator.set_selection({7});
    game::BattleInputQueries q;
    q.target.pick_target = [] { return 7u; };
    tactical::TreeSet trees(2);
    trees.add(12, {{-10, -10, -10}, {10, 10, 10}}, 1, {0});
    ui::TacticalCameraController camera;
    orders.view = ui::make_view(camera.params(800.0f / 600.0f), 800, 600);
    orders.trees = &trees;
    const auto context = b.ctx();
    auto click = [&](bool blocked = false, bool queue = false) {
        ui::InputFrame f;
        f.keys_down.set(ui::vk::kShift, queue);
        f.mouse_x = 400;
        f.mouse_y = 300;
        f.time = mouse.frame().time + 1.0;
        f.buttons_down = f.buttons_pressed = ui::button_bit(ui::Button::Right);
        input.route(f, {});
        input.update_world(blocked);
        f.time += 0.05;
        f.buttons_down = f.buttons_pressed = 0;
        f.buttons_released = ui::button_bit(ui::Button::Right);
        input.route(f, {});
        input.update_world(blocked);
        auto pointer = at(1, 2, PickClick::Cancel);
        pointer.world_blocked = blocked;
        return router.route({mouse, input.target, bindings, orders, context, pointer}, q, b.t, translator);
    };
    b.t.toggle_beacon(context, 5.0, 5.0f);
    auto result = click();
    CHECK(result.pick.click_used && result.commands.empty() && !result.reticle);
    result = click();
    CHECK(result.commands.size() == 1 && result.commands[0].type() == commands::EventType::Attack &&
          result.commands[0].u("target") == 12 && !result.reticle);
    result = click(false, true);
    CHECK(result.commands.size() == 1 && result.commands[0].type() == commands::EventType::Attack &&
          result.commands[0].u("target") == 12 && result.commands[0].queued());
    q.reticle = [] { return game::ReticleHit{25, 3, 4, true}; };
    result = click();
    CHECK(result.commands.size() == 1 && result.commands[0].type() == commands::EventType::Attack &&
          result.commands[0].u("ref2") == 5 && result.voice == std::vector<uint8_t>{1});
    q.reticle = [] { return game::ReticleHit{25, 3, 4, false, true}; };
    result = click();
    CHECK(result.repair && result.commands.size() == 1 && result.commands[0].type() == commands::EventType::RepairHardpoint);
    q.reticle = {};
    q.sell = [](uint32_t) { return true; };
    q.palette = [](uint32_t) { return true; };
    result = click();
    CHECK(result.sell == 7 && !result.palette && result.commands.empty());
    q.sell = {};
    result = click();
    CHECK(result.sell == 0 && result.palette == 7 && result.commands.empty());
    result = click(true);
    CHECK(!result.sell && !result.palette && result.commands.empty());
    b.t.begin_ability(ui::HudAction(ui::hud_act::BeginAbilityTargeting{.ability_type = 5, .users = {7}}));
    result = click();
    CHECK(!result.palette && result.commands.empty());

    q.setup = true;
    q.grab = [](uint32_t unit) { return game::SetupDrag{unit, 0, 0, 10, 11}; };
    q.alive = [](uint32_t) { return true; };
    q.clear = [](uint32_t, float x, float) { return x > 10; };
    auto drag = [&](int step) {
        ui::InputFrame f;
        f.time = mouse.frame().time + 0.1;
        const auto left = ui::button_bit(ui::Button::Left);
        if (step == 0) f.buttons_pressed = left;
        if (step < 2) f.buttons_down = left;
        else f.buttons_released = left;
        mouse.update(f);
        return router.route({mouse, mouse, bindings, orders, context, at(static_cast<float>(step), 2)}, q, b.t, translator);
    };
    b.t.reset();
    CHECK(drag(0).commands.empty() && router.dragged() == 7 && !router.valid());
    CHECK(drag(1).commands.empty() && router.valid());
    result = drag(2);
    CHECK(!router.dragged() && result.commands.size() == 1 &&
          result.commands[0].type() == commands::EventType::SetupPhaseMove && result.voice.size() == 1);

    ui::TacticalHud hud;
    ui::RoutedInput routed;
    ui::HotkeyTable keys;
    std::vector<ui::HudAction> actions;
    std::vector<ui::HotkeyEvent> hotkeys{{ui::hk::kGuard}, {ui::hk::kDroidAdvisor}};
    std::vector<int> sequence;
    game::BattleHudFrame tail{mouse, routed, keys, hotkeys, 1.0,
        [&] { sequence.push_back(1); }, [] { return false; }, {},
        [&](uint16_t slot) { CHECK(slot == ui::hk::kDroidAdvisor && translator.move_toggle_armed(ui::MoveToggle::GuardMove)); sequence.push_back(2); },
        [&] { sequence.push_back(3); }};
    const auto range = router.finish(tail, translator, hud, result.commands, actions);
    CHECK((sequence == std::vector<int>{1, 2, 3}) && range.commands_begin == 1 && !range.sold);
}
}  // namespace

int main() {
    battle_clicks();
    ability_preview();
    drop_beacon_and_aim();
    bombing_run_confirm_refuse();
    bombardment_confirm();
    cancel();
    silent_end();
    edges();
    return ::alamo::test::report("alamo_game_tactical_targeting_tests");
}
