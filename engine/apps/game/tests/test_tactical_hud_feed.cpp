// alamo_game_tactical_hud_feed_tests (#810, data-free): the tactical HUD copy and its reader (tactical_hud_feed.hpp) on a hand-built
// battle read view (alamo/test/stub_battle_view.hpp): no campaign, session or TacticalBattle. Each check sets one piece of
// battle state in the view and reads the frame field the reader derives from it.
//   * diplomacy: the hostile test follows the view's enemies; no battle keeps WorldHud's default;
//   * order buttons: the local player's own selected units only; the story lock disables all;
//   * command buttons: the reinforcement pad count / gate, the population cap and the retreat dial;
//   * queue markers and the movement line of a moving unit with a queued move point;
//   * special weapons: the land bombing run, pb_switch and the Death Star switch;
//   * fleet groups, the reinforcement pad and the build queue provider.
// The live adapter (sim::LiveBattleReadView over a running battle) is covered by alamo_game_session_tests'
// tactical_hud_feed_test.
#include <algorithm>
#include <memory>
#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include "alamo/tactical/abilities/ability_data.hpp"
#include "alamo/tactical/abilities/special_weapons.hpp"
#include "alamo/core/file_provider.hpp"
#include "alamo/game/hud_feeds.hpp"
#include "alamo/game/tactical_hud_feed.hpp"
#include "alamo/game/presentation_lifetime.hpp"
#include "alamo/game/battle_observers.hpp"
#include "alamo/game/battle_scene_facts.hpp"
#include "alamo/game/world_pick.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/object_store.hpp"
#include "alamo/objects/object_types.hpp"
#include "alamo/test/stub_battle_view.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"
#include "alamo/ui/hud_abilities.hpp"

using ::alamo::test::g_fail;
namespace game = alamo::game;
namespace ui = alamo::ui;
namespace sim = alamo::sim;
namespace commands = alamo::commands;
using alamo::test::StubBattleView;

namespace {

constexpr int32_t kMe = 0;
constexpr int32_t kEnemy = 1;
constexpr int32_t kAlly = 2;

// Two own ships (10 armed, 11 movable), an ally's (12) and an enemy's (20), ascending id.
struct Scene {
    StubBattleView view;
    std::vector<game::HudObject> objects{{10, 0, kMe, {0, 0, 0}}, {11, 0, kMe, {100, 0, 5}}, {12, 0, kAlly, {200, 0, 0}},
                                         {20, 0, kEnemy, {900, 0, 0}}};
    std::vector<uint32_t> selection{10, 11, 20};
    ui::HudConstants consts;
    game::TacticalHudView v;
    game::TacticalHudCopy copy;
    game::TacticalHudReader reader;
    game::TacticalHudStaticInfo info;
    uint64_t tick = 0;
    std::vector<ui::HudUnit> units;

    Scene() {
        view.enemies = {{kMe, kEnemy}};
        view.unit(10).can_attack = true;
        view.unit(11).movable = true;
        view.unit(20).can_attack = true;
        view.unit(20).movable = true;
        v.local_player = kMe;
        v.space = true;
        v.objects = objects;
        v.selection = selection;
    }
    void assemble(game::TacticalHudState& hud, ui::TacticalHudFrame& frame, std::vector<ui::HudObjective> objectives = {}) {
        game::TacticalHudExtra extra;
        extra.objectives = objectives;
        info.standalone = v.standalone;
        CHECK(copy.capture(++tick, view, nullptr, v, hud.units, &extra));
        hud.assemble(copy, consts, info, frame);
    }
    ui::TacticalHudFrame frame(bool with_battle = true, const alamo::objects::ObjectStore* store = nullptr) {
        ui::TacticalHudFrame hf;
        if (!with_battle) {
            reader.fill_full(game::TacticalHudCopy{}, consts, info, units, hf);
            return hf;
        }
        game::TacticalHudExtra extra;
        info.standalone = v.standalone;
        CHECK(copy.capture(++tick, view, store, v, units, &extra));
        reader.fill_full(copy, consts, info, units, hf);
        return hf;
    }
};

// Select the fleet tab from the first frame. Its second member enables Move on the next frame.
void battle_hud() {
    Scene s;
    s.view.groups_on = true;
    s.v.fleet_groups_option = true;
    s.v.standalone = true;
    sim::FleetGroup group;
    group.id = 3;
    group.owner = kMe;
    group.members = {{.id = 10}, {.id = 11}};
    s.view.groups = {group};
    game::SessionPresentation session;
    auto& hud = session.battle.hud;
    const auto draw = [&] {
        ui::TacticalHudFrame frame;
        s.v.selection = s.selection;
        s.assemble(hud, frame);
        return frame;
    };
    s.selection = {10};
    hud.toggle_objectives();
    auto frame = draw();
    CHECK(frame.objectives_hidden && frame.order_buttons.can_attack && !frame.order_buttons.can_move);
    CHECK(frame.fleet_groups.size() == 1);
    if (frame.fleet_groups.empty()) return;
    s.selection = ui::fleet_tab_select_ids(frame.fleet_groups.front().members, s.selection, false);
    frame = draw();
    CHECK(frame.order_buttons.can_attack && frame.order_buttons.can_move && frame.objectives_hidden);
    session.end_battle();
    s.v.space = false;
    frame = draw();
    CHECK(!frame.objectives_hidden);
    CHECK(frame.objectives.empty());  // #2247: a skirmish has no story, so no objectives
    CHECK(!frame.command_buttons.story_enabled);  // #2180
}

// Ctrl+0 comes after Ctrl+1, even when the same unit belongs to both groups.
void hud_group_digits() {
    Scene s;
    game::TacticalHudState hud;
    hud.units.resize(2);
    hud.units[0].id = 10;
    hud.units[1].id = 11;
    const alamo::objects::ObjectId both[] = {10, 11}, first[] = {10};
    game::HudControlGroups groups;
    groups.add(10, both);
    CHECK(groups.empty());
    groups.add(0, both);
    groups.add(1, first);
    CHECK(!groups.empty());
    s.v.control_group = std::cref(groups);
    ui::TacticalHudFrame frame;
    s.assemble(hud, frame, {{}});
    CHECK(frame.command_buttons.story_enabled);
    CHECK(hud.units[0].control_group == 1 && hud.units[1].control_group == 0);
    groups = {};
    groups.add(0, both);
    s.assemble(hud, frame);
    CHECK(hud.units[0].control_group == 0);
    s.v.control_group = {};
    s.assemble(hud, frame);
    CHECK(hud.units[0].control_group == -1 && hud.units[1].control_group == -1);
}

void hud_hover() {
    Scene s;
    auto& ship = s.view.unit(20);
    ship.combat = true;
    ship.owner = kEnemy;
    ship.hardpoints.resize(2);
    ship.hardpoints[0].disabled = true;
    ship.hardpoints[1].max = 40;
    ship.hardpoints[1].health = 10;
    const auto publish = [&s] {
        game::PublishedPickView view;
        view.objects.emplace_back().id = 20;
        game::read_reticle_hardpoints(s.view, 20, kMe, view.hardpoints);
        return view;
    };
    game::TacticalHudState hud;
    game::BattleObservers observers;
    ui::TacticalHudFrame frame;
    hud.hover(publish(), 20, -1, observers, frame);
    s.assemble(hud, frame);
    CHECK(frame.hardpoints.size() == 1);
    if (frame.hardpoints.empty()) return;
    CHECK(frame.hardpoints.front().health == 0.25f && !frame.hardpoints.front().tracked);
    // The first point reappears while the mouse is still on the second point's reticle.
    ship.hardpoints[0].disabled = false;
    hud.hover(publish(), 20, 0, observers, frame);
    s.assemble(hud, frame);
    CHECK(frame.hardpoints.size() == 2 && !frame.hardpoints[0].tracked && frame.hardpoints[1].tracked);
    hud.hover(publish(), 0, -1, observers, frame);
    s.assemble(hud, frame);
    CHECK(frame.hardpoints.empty());
}

// #2215, #2216: with the simulation on its own thread the HUD is built from the published tick alone, and still draws the
// hovered object's hard points, a station's as well as a ship's.
void published_hud_hover() {
    Scene s;
    game::PublishedPickView published;
    for (const uint32_t id : {10u, 20u}) {
        game::PublishedPickObject o;
        o.id = id;
        published.objects.push_back(o);
        for (uint32_t i = 0; i < 2; ++i) published.hardpoints.push_back({.ship = id, .index = i});
    }
    s.view.combat_tables.units.resize(1);
    s.view.combat_tables.units[0].shield_points = 300.0f;
    s.view.unit(20).combat = true;
    s.view.unit(20).shield = 0.4f;
    game::TacticalHudState hud;
    hud.units.resize(2);
    hud.units[0].id = 10;
    hud.units[0].selected = true;
    hud.units[1].id = 20;
    game::TacticalHudCopy copy;
    const game::TacticalHudExtra extra;
    CHECK(copy.capture(1, s.view, nullptr, s.v, hud.units, &extra));  // the owner does not know what the cursor is on
    const game::BattleObservers observers;
    const std::array<uint32_t, 2> factions{1, 7};
    game::TacticalHudStaticInfo info;
    info.owner_factions = factions;
    info.neutral_faction = 7;
    const auto drawn = [&](uint32_t hovered) {
        ui::TacticalHudFrame frame;
        hud.hover(published, hovered, -1, observers, frame);
        hud.assemble(copy, s.consts, info, frame);
        CHECK(frame.radar_neutral && frame.radar_neutral(-1) && !frame.radar_neutral(0));
        CHECK(frame.radar_neutral && frame.radar_neutral(1) && frame.radar_neutral(2));
        CHECK(frame.objectives_hidden == hud.objectives_hidden());
        return ui::filter_hardpoints(frame.hardpoints, hud.units);
    };
    const auto points = drawn(20);
    CHECK(points.size() == 2 && points.front().parent == 20 && hud.units[1].shield == 0.4f);
    hud.toggle_objectives();  // same published tick
    CHECK(drawn(10).size() == 2);
    CHECK(drawn(0).empty());  // retail: a selected ship away from the cursor shows none
}

// #2256: the published HUD has what the live one asks the battle for a selected or hovered object: ability buttons with their
// state and text, the bribe cost, the status icons.
void published_hud_abilities() {
    Scene s;
    auto& ship = s.view.unit(10);
    ship.abilities = {3, 70};
    ship.active = {3};
    ship.autofire = {70};
    ship.records[70].alternate_icon_name = "i_sa_a_name_too_long_for_a_small_string.tga";
    ship.records[70].alternate_name_text = "TEXT_OF_ABILITY_70";
    s.view.unit(20).abilities = {3};
    s.view.unit(20).hud.bombs = 1;
    s.view.bribe_costs = {{20, 125.0f}};
    s.selection = {10};
    s.v.selection = s.selection;
    s.units.resize(2);
    s.units[0].id = 10;
    s.units[0].owner = kMe;
    s.units[0].selected = true;
    s.units[1].id = 20;
    s.units[1].owner = kEnemy;
    s.units[1].hovered = true;
    game::TacticalHudExtra extra;
    const std::array<uint32_t, 1> users{10};
    extra.bribe_target = 20;
    extra.bribe_users = users;
    s.view.unit(10).galactic_id = 123;
    s.v.unit_name = [](uint32_t) { return U"Confirmed"; };
    auto copy = std::make_unique<game::TacticalHudCopy>();
    CHECK(copy->capture(7, s.view, nullptr, s.v, s.units, &extra));
    const auto published = copy->clone_immutable();
    copy.reset();

    ui::TacticalHudFrame frame;
    game::TacticalHudState hud;
    hud.units = s.units;
    game::TacticalHudStaticInfo info;
    info.bribe_target = 20;
    info.pending_name = [](uint32_t id) -> std::optional<std::string_view> {
        return id == 123 ? std::optional<std::string_view>("Pending") : std::nullopt;
    };
    hud.hover(game::PublishedPickView{}, 20, -1, game::BattleObservers{}, frame);
    hud.assemble(*published, s.consts, info, frame);
    CHECK(frame.bribe_cost == 125);
    CHECK(hud.units[0].name == U"Pending" && hud.units[1].name.empty());
    info.pending_name = [](uint32_t) { return std::optional<std::string_view>(""); };
    hud.assemble(*published, s.consts, info, frame);
    CHECK(hud.units[0].name.empty());
    info.pending_name = {};
    hud.assemble(*published, s.consts, info, frame);
    CHECK(hud.units[0].name == U"Confirmed");
    CHECK(hud.units[1].bomb);
    CHECK(published->bribe_cost(20) == 125.0f && published->bribe_cost(10) == 0.0f);
    CHECK(static_cast<bool>(frame.providers.abilities));
    if (!frame.providers.abilities) return;
    for (const uint32_t id : {10u, 11u}) {
        ui::SelectedGroup group;
        group.ids = {id};
        std::vector<ui::HudAbility> live, shown;
        ui::group_abilities([&s](int32_t unit, uint8_t type) { return s.view.ability_display(unit, type); }, group, live);
        frame.providers.abilities(group, shown);
        CHECK(shown.size() == live.size() && shown.size() == (id == 10 ? 2u : 0u));
        for (size_t i = 0; i < std::min(shown.size(), live.size()); ++i) {
            const auto &a = shown[i], &b = live[i];
            CHECK(a.ability_type == b.ability_type && a.icon == b.icon && a.active == b.active && a.enabled == b.enabled &&
                  a.autofire == b.autofire && a.recharge == b.recharge && a.name_key == b.name_key && a.tooltip_key == b.tooltip_key);
        }
    }

    // A focus set after the tick was published: the owner's copy for it stands for that tick, not for the next one.
    game::HudFocusChannel channel;
    CHECK(channel.set({{10}, 0}) && !channel.set({{10}, 0}) && channel.set({{10}, 20}) && channel.focus().hovered == 20);
    game::TacticalHudCopy other;
    CHECK(other.capture(7, s.view, nullptr, s.v, {}, &extra));
    const auto same_tick = other.clone_immutable();
    CHECK(other.capture(8, s.view, nullptr, s.v, {}, &extra));
    const auto next_tick = other.clone_immutable();
    CHECK(channel.newest(published) == published);
    game::HudFocus focus = channel.focus();
    focus.show_path_lines = true;
    CHECK(channel.set(focus));
    focus.bribe_users = {10};
    CHECK(channel.set(focus));
    channel.post(same_tick);
    CHECK(channel.newest(published) == same_tick && channel.newest(next_tick) == next_tick && !channel.newest(nullptr));
    // The targeting group can be empty while selection still contains a briber.
    extra.bribe_users = {};
    CHECK(other.capture(8, s.view, nullptr, s.v, {}, &extra));
    CHECK(other.bribe_cost(20) == 0.0f);
    extra.reward_locked = true;
    CHECK(other.capture(8, s.view, nullptr, s.v, {}, &extra));
    hud.assemble(other, s.consts, info, frame);
    CHECK(!other.meta().controls_locked && frame.order_buttons.controls_locked && frame.command_buttons.controls_locked);
    CHECK(!frame.order_buttons.can_attack && !frame.command_buttons.reinforce_enabled && frame.bombing_run.disabled);
}

void published_attack_cursor() {
    using alamo::tactical::combat::CanHit;
    Scene s;
    for (const auto id : s.selection) {
        auto& u = s.view.unit(static_cast<int32_t>(id));
        u.combat = true;
        u.owner = id == 20 ? kEnemy : kMe;
    }
    s.view.unit(20).hit = CanHit::Yes;  // a selected enemy cannot contribute
    s.objects.push_back({21, 0, kEnemy, {950, 0, 0}});
    s.v.objects = s.objects;
    game::TacticalHudExtra extra;
    extra.capture_attack_cursors = true;
    const auto capture = [&](CanHit fixed, CanHit mobile) {
        s.view.unit(10).hit = fixed;
        s.view.unit(11).hit = mobile;
        CHECK(s.copy.capture(++s.tick, s.view, nullptr, s.v, {}, &extra));
        return s.copy.clone_immutable()->attack_cursor(s.selection, 20);
    };
    CHECK(!capture(CanHit::NoTarget, CanHit::NoTarget).can_attack);
    const auto far = capture(CanHit::OutOfMaxRange, CanHit::NoTarget);
    CHECK(far.can_attack && !far.in_range);
    CHECK(capture(CanHit::LineBlocked, CanHit::NoTarget).in_range);
    CHECK(capture(CanHit::InsideMinRange, CanHit::OutOfMaxRange).in_range);
    // Moving straight onto a second enemy needs no owner round trip, even while paused.
    const auto published = s.copy.clone_immutable();
    CHECK(published->attack_cursor(s.selection, 21).in_range);
    CHECK(!published->attack_cursor(s.selection, 12).can_attack);
    CHECK(!s.copy.attack_cursor(s.v.selection.first(1), 20).can_attack);
    s.v.selection = s.v.selection.first(1);  // only the stationary unit remains
    CHECK(s.copy.capture(s.tick, s.view, nullptr, s.v, {}, &extra));
    const auto close = s.copy.attack_cursor(s.v.selection, 21);
    CHECK(close.can_attack && !close.in_range);
    CHECK(published->attack_cursor(s.selection, 21).in_range);
}

void battle_observers() {
    Scene s;
    game::BattleObservers state;
    ui::RadarSettings settings;
    game::PublishedRadarTickBatch radar;
    radar.capture_points_enabled = true;
    radar.capture_owners.push_back({11, kEnemy, 100.0f, 0.0f, "Test_Capture"});
    const auto draw = [&](float elapsed) {
        state.age_radar(elapsed);
        state.capture_changes(radar, [](int32_t owner) { return owner == kEnemy; }, kMe, settings);
    };
    draw(0.0f);
    CHECK(state.radar_events.items().empty());
    radar.capture_owners.front().owner = kAlly;
    draw(0.1f);
    draw(0.1f);
    CHECK(state.radar_events.items().size() == 1);
    ui::TacticalHudFrame frame;
    state.fill_published(nullptr, 50, kMe, {}, frame);
    CHECK(frame.radar_events == &state.radar_events);
    CHECK(frame.radar_events->items().front().x == 100.0f);
    state.age_radar(2.0f);  // no HUD assembly
    CHECK(state.radar_events.items().empty());

    auto& reserves = s.view.player(kMe).reserves;
    reserves.resize(2);
    state.seed_reserves(s.view, kMe);
    CHECK(!state.reserves_grew(s.view, kMe));
    reserves.pop_back();
    CHECK(!state.reserves_grew(s.view, kMe));
    reserves.resize(2);
    CHECK(state.reserves_grew(s.view, kMe));
    CHECK(!state.reserves_grew(s.view, kMe));

    s.view.frame_value = 50;
    state.bounty(50, {}, 8);
    CHECK(state.live_texts(49).size() == 1);  // read before its tick is on the screen
    CHECK(state.live_texts(50).size() == 1);
    CHECK(state.live_texts(50).front().text == U"+8");
    CHECK(state.live_texts(50 + ui::kFlyTextFrames + 1).empty());
    s.view.result = sim::BattleReadView::Victory{kAlly, 0x13, false};
    CHECK(state.victory(s.view, kMe) == true);
    CHECK(!state.victory(s.view, kMe).has_value());

    const std::vector<uint32_t> selected{11};
    state.toggle_tether(selected);
    CHECK(!state.tether([](uint32_t) { return std::nullopt; }));
    CHECK(!state.tether([](uint32_t) { return ui::Vec3{}; }));
    ui::CameraTuning tuning;
    tuning.mode = ui::TacticalCameraMode::Tactical360;
    ui::TacticalCameraController camera(ui::space_mode_defaults(), ui::UiConstants{}.tactical, tuning);
    const std::vector<uint32_t> pair{10, 11};
    s.objects[1].type = 1;
    const auto radius = [](uint32_t type) { return type == 1 ? 35.0f : 0.0f; };
    const auto sphere = state.focus_sphere(pair, s.objects, radius);
    CHECK(sphere.valid());
    camera.start_follow(sphere.center);
    state.follow(pair);
    state.update_follow(camera, s.objects, radius);
    CHECK(camera.following());
    const auto drawn = s.objects;
    s.objects.clear();
    state.update_follow(camera, s.objects, [](uint32_t) { return 0.0f; });
    CHECK(!camera.following());
    s.objects = drawn;

    state.flash(11, 2, 1.5);
    CHECK(state.flash_start(11, 2) == 1.5 && state.flash_start(11, 3) < 0.0);
    // #2269: flash() expires entries older than 2.0 s while retaining younger ones.
    state.flash(12, 0, 3.0);  // 1.5 s elapsed: (11, 2) stays
    CHECK(state.flash_start(11, 2) == 1.5 && state.flash_start(12, 0) == 3.0);
    state.flash(13, 1, 3.5);  // 2.0 s elapsed: (11, 2) expires, (12, 0) stays
    CHECK(state.flash_start(11, 2) < 0.0 && state.flash_start(12, 0) == 3.0 && state.flash_start(13, 1) == 3.5);
    state.flash(14, 0, 6.0);  // > 2.0 s elapsed: (12, 0) and (13, 1) expire
    CHECK(state.flash_start(12, 0) < 0.0 && state.flash_start(13, 1) < 0.0 && state.flash_start(14, 0) == 6.0);
    state = {};
    CHECK(state.flash_start(14, 0) < 0.0);
    radar.capture_owners.front().owner = kEnemy;
    draw(0.0f);
    CHECK(state.radar_events.items().empty());
}

void diplomacy() {
    Scene s;
    const ui::TacticalHudFrame hf = s.frame();
    CHECK(hf.world.hostile && hf.world.hostile(kEnemy) && !hf.world.hostile(kAlly) && !hf.world.hostile(kMe) &&
          !hf.world.hostile(-1));
    s.view.enemies.push_back({kAlly, kMe});  // the battle's diplomacy, not the owner test
    CHECK(s.frame().world.hostile(kAlly));
    CHECK(!s.frame(false).world.hostile);  // no battle: WorldHud's default stays
}

void order_buttons() {
    Scene s;
    ui::TacticalHudFrame hf = s.frame();
    CHECK(hf.order_buttons.can_attack && hf.order_buttons.can_move && !hf.order_buttons.controls_locked);
    const uint32_t enemy_only[] = {20};  // armed and movable, but not the local player's
    s.v.selection = enemy_only;
    hf = s.frame();
    CHECK(!hf.order_buttons.can_attack && !hf.order_buttons.can_move);
    const uint32_t armed_only[] = {10};
    s.v.selection = armed_only;
    hf = s.frame();
    CHECK(hf.order_buttons.can_attack && !hf.order_buttons.can_move);
    s.v.selection = s.selection;
    s.v.controls_locked = true;
    hf = s.frame();
    CHECK(hf.order_buttons.controls_locked && !hf.order_buttons.can_attack && !hf.order_buttons.can_move);
}

void command_buttons() {
    Scene s;
    StubBattleView::Player& me = s.view.player(kMe);
    me.population_used = 3.4f;
    me.population_cap = 7.0f;
    me.reserves = {{.galactic_id = 501, .type = 0, .units = 2}, {.galactic_id = 502, .type = 0, .units = 1}};
    s.view.reinforce_refusals[501] = commands::RejectReason::QueueFull;
    me.retreat_block = 0;
    s.view.retreat_allowed = 0.25f;
    ui::TacticalHudFrame hf = s.frame();
    const ui::HudCommandButtons& c = hf.command_buttons;
    CHECK(c.present && c.reinforce_count == 2 && c.reinforce_enabled);  // 502 can be called
    CHECK(c.pop_used == 3 && c.pop_cap == 7 && c.retreat_enabled && c.retreat_dial == 0.25f);
    s.v.standalone = true;  // #2238: a skirmish has no retreat
    const ui::TacticalHudFrame skirmish = s.frame();
    CHECK(!skirmish.command_buttons.retreat_enabled && skirmish.command_buttons.retreat_dial < 0.0f);
    s.v.standalone = false;
    std::vector<ui::HudReinforcement> pad;
    CHECK(hf.providers.reinforcements);
    if (hf.providers.reinforcements) hf.providers.reinforcements(pad);
    // #1483: both reserves are of type 0, so one entry of two; it names 502, the one that may come in
    CHECK(pad.size() == 1 && pad[0].unit == 502 && pad[0].available && pad[0].count == 2);
    s.view.reinforce_refusals[502] = commands::RejectReason::QueueFull;
    me.retreat_block = 3;
    s.view.retreat_countdown = 0.5f;  // a running retreat's countdown wins over the allowed dial
    hf = s.frame();
    CHECK(!hf.command_buttons.reinforce_enabled && !hf.command_buttons.retreat_enabled && hf.command_buttons.retreat_dial == 0.5f);
    me.population_cap = 0.0f;  // #1039: a land cap of 0 (a story battle without reinforcement points) still shows "0/0"
    hf = s.frame();
    CHECK(hf.command_buttons.pop_cap == 0 && hf.command_buttons.pop_used == 3);
    me.population_cap = -1.0f;  // no cap (a battle before setup): no r_pop_text
    hf = s.frame();
    CHECK(hf.command_buttons.pop_cap == -1 && hf.command_buttons.pop_used == -1);
    CHECK(!s.frame(false).command_buttons.present);
    // #2180 (0x312570 / 0x28afb0 [H]): only a skirmish has beacons.
    s.info.beacon_ready = true;
    CHECK(!s.frame().command_buttons.beacon_enabled);
    s.v.standalone = true;
    CHECK(s.frame().command_buttons.beacon_enabled);
}

void queues_and_path_lines() {
    Scene s;
    using QK = sim::BattleReadView::QueuedOrder::Kind;
    StubBattleView::Unit& u = s.view.unit(11);
    u.movement.has_goal = true;
    u.movement.goal = {400.0f, 50.0f};
    u.queued = {{.kind = QK::Move, .x = 600.0f, .y = 80.0f}, {.kind = QK::Attack, .target = 20}};
    ui::TacticalHudFrame hf = s.frame();
    CHECK(hf.order_queues.size() == 1);
    if (hf.order_queues.size() == 1) {
        const ui::HudOrderQueue& q = hf.order_queues[0];
        CHECK(q.unit == 11 && q.steps.size() == 2);
        CHECK(q.steps.size() == 2 && q.steps[0].kind == ui::HudQueuedStep::Kind::Move && q.steps[0].point.x == 600.0f &&
              q.steps[0].point.z == 5.0f);
        CHECK(q.steps.size() == 2 && q.steps[1].kind == ui::HudQueuedStep::Kind::Attack && q.steps[1].point.x == 900.0f);
    }
    // the queued move draws the line: here, the goal, then the queued point (at the unit's height)
    CHECK(hf.waypoints.size() == 1);
    if (hf.waypoints.size() == 1) {
        const std::vector<ui::Vec3>& p = hf.waypoints[0].points;
        CHECK(p.size() == 3 && p[0].x == 100.0f && p[1].x == 400.0f && p[2].x == 600.0f && p[2].y == 80.0f && p[2].z == 5.0f);
    }
    // Between ticks the lines meet the ships where the frame draws them, not where the tick left them.
    s.units.resize(2);
    s.units[0].id = 11;
    s.units[0].position = {104.0f, 1.0f, 5.0f};
    s.units[1].id = 20;
    s.units[1].position = {890.0f, 2.0f, 0.0f};
    hf = s.frame();
    CHECK(hf.waypoints.size() == 1 && hf.waypoints[0].points.front().x == 104.0f && hf.waypoints[0].points[1].x == 400.0f);
    CHECK(hf.order_queues.size() == 1 && hf.order_queues[0].position.x == 104.0f);
    CHECK(hf.order_queues[0].steps[0].point.x == 600.0f && hf.order_queues[0].steps[1].point.x == 890.0f);
    s.units.clear();
    u.movement.arrived = true;  // arrived: no line, the markers stay
    hf = s.frame();
    CHECK(hf.waypoints.empty() && hf.order_queues.size() == 1);
    u.movement.arrived = false;
    u.movable = false;  // not a movement unit: no line
    CHECK(s.frame().waypoints.empty());
    // Show Unit Path Lines: the unit standing for its marker, along its land path to the goal, then the queued point
    u.movable = true;
    u.land_path = {{200.0f, 10.0f}, {300.0f, 30.0f}};
    s.view.icons = {{.unit = 11, .squad = 11}};
    s.v.show_path_lines = true;
    s.v.selection = {};
    hf = s.frame();
    CHECK(hf.waypoints.size() == 1);
    if (hf.waypoints.size() == 1) {
        const ui::HudWaypointLine& l = hf.waypoints[0];
        CHECK(l.points.size() >= 3 && l.points.back().x == 600.0f && l.color == ui::kPathLineMove);
    }
}

// #2274: a selected squadron's queue is marked once, a member with a queue of its own keeps its marker.
void one_queue_per_squadron() {
    Scene s;
    using QK = sim::BattleReadView::QueuedOrder::Kind;
    s.view.icons = {{.unit = 10, .squad = 10}, {.unit = 11, .squad = 10}, {.unit = 12, .squad = 10}};
    s.view.unit(10).queued = {{.kind = QK::Move, .x = 600.0f, .y = 80.0f}};
    s.view.unit(11).queued = {{.kind = QK::Move, .x = 600.0f, .y = 80.0f}};
    s.view.unit(12).queued = {{.kind = QK::Move, .x = 700.0f, .y = 80.0f}};
    const std::vector<uint32_t> all{10, 11, 12}, without_lead{11, 12};
    CHECK(game::queue_marker_units(s.view, all) == (std::vector<uint32_t>{10, 12}));
    CHECK(game::queue_marker_units(s.view, without_lead) == without_lead);
    s.selection = {10, 11};
    s.v.selection = s.selection;
    const ui::TacticalHudFrame hf = s.frame();
    CHECK(hf.order_queues.size() == 1 && hf.order_queues[0].unit == 10);
}

void special_weapons() {
    Scene s;
    s.v.space = false;
    StubBattleView::Player& me = s.view.player(kMe);
    me.bombing_run_available = false;
    me.bombing_run_cooldown_fraction = 0.4f;
    me.bombardment_shown = true;
    me.bombardment_available = true;
    me.bombardment_recharge = 0.75f;
    ui::TacticalHudFrame hf = s.frame();
    CHECK(hf.bombing_run.present && hf.bombing_run.disabled && std::fabs(hf.bombing_run.dial - 0.4f) < 1e-6f);
    CHECK(hf.bombard.present && hf.bombard.shown && hf.bombard.ready && hf.bombard.recharge == 0.75f);
    CHECK(hf.tsw.present && !hf.tsw.shown);  // land
    me.bombing_run_available = true;
    CHECK(!s.frame().bombing_run.disabled);
    // space, the Empire, the battle's TSW at state 4
    s.v.space = true;
    s.v.faction_icon = 1;
    s.view.tsw = 77;
    s.view.tsw_state_value = alamo::tactical::abilities::kTswReady;
    hf = s.frame();
    CHECK(hf.tsw.shown && hf.tsw.ready && !hf.bombard.shown);
    s.view.tsw_state_value = 2;
    CHECK(s.frame().tsw.shown && !s.frame().tsw.ready);
    s.v.faction_icon = 0;  // the Rebels see no Death Star switch
    CHECK(!s.frame().tsw.shown);
}

void fleet_groups_and_queue() {
    Scene s;
    s.view.groups_on = true;
    s.v.fleet_groups_option = true;
    sim::FleetGroup a;
    a.id = 3;
    a.owner = kMe;
    a.name = "Strike";
    a.members = {{.id = 10}, {.id = 11}};
    sim::FleetGroup b;
    b.id = 4;
    b.owner = kEnemy;
    s.view.groups = {a, b};
    StubBattleView::Player& me = s.view.player(kMe);
    me.reserves = {{.galactic_id = 601, .type = 0}, {.galactic_id = 602, .type = 1}, {.galactic_id = 603, .type = 2}};
    ui::TacticalHudFrame hf = s.frame();
    CHECK(hf.fleet_groups_on && hf.fleet_groups.size() == 1);
    if (hf.fleet_groups.size() == 1) CHECK(hf.fleet_groups[0].id == 3 && hf.fleet_groups[0].name == U"Strike" && hf.fleet_groups[0].members.size() == 2);
    std::vector<ui::HudReinforcement> pad;
    if (hf.providers.reinforcements) hf.providers.reinforcements(pad);
    CHECK(pad.size() == 3);
    if (pad.size() == 3) CHECK(pad[0].unit == 601 && pad[1].unit == 602 && pad[2].unit == 603);
    s.v.fleet_groups_option = false;
    hf = s.frame();
    CHECK(!hf.fleet_groups_on);
    pad.clear();
    if (hf.providers.reinforcements) hf.providers.reinforcements(pad);
    CHECK(pad.size() == 3);
    // the build queue provider: queue order, index = position among the builder's orders, built fraction
    s.view.production_on = true;
    s.view.production_price = 60;
    me.production = {{.builder = 40, .type = 2, .total_frames = 100, .frames_left = 25},
                     {.builder = 41, .type = 3, .total_frames = 10, .frames_left = 10, .queue = 1},
                     {.builder = 40, .type = 5}};
    hf = s.frame();
    std::vector<ui::HudQueueEntry> q;
    CHECK(hf.providers.build_queue);
    if (hf.providers.build_queue) hf.providers.build_queue(q);
    CHECK(q.size() == 3);
    if (q.size() == 3)
        CHECK(q[0].location == 40 && q[0].index == 0 && std::fabs(q[0].progress - 0.75f) < 1e-6f && q[1].index == 0 && q[2].index == 1 &&
              q[2].type_index == 5 && q[2].progress == 0.0f && q[0].queue == 0 && q[1].queue == 1 && q[0].cost == 60);
}

// #1483 (the reinforcement list fill 0x316260 [H]): one pad entry per reserve type with the count of its reserves, so a
// fleet of more reserves than the pad's 20 buttons (5 rows of 4) still offers every type. Before, each reserve took a
// button: 24 reserves of 3 types gave 24 entries, and the reserves past the 20th had none.
void reinforcement_pad_by_type() {
    Scene s;
    StubBattleView::Player& me = s.view.player(kMe);
    s.v.hud_types = {};
    std::vector<ui::HudTypeInfo> ht(8);
    ht[2].icon_name = "i_button_frigate.tga";
    ht[5].icon_name = "i_button_corvette.tga";
    ht[7].icon_name = "i_button_cruiser.tga";
    s.v.hud_types = ht;
    // 24 reserves in participant order: 10 cruisers (type 7) first, then 10 corvettes (5), then 4 frigates (2)
    int32_t id = 700;
    for (int i = 0; i < 10; ++i) me.reserves.push_back({.galactic_id = id++, .type = 7});
    for (int i = 0; i < 10; ++i) me.reserves.push_back({.galactic_id = id++, .type = 5});
    for (int i = 0; i < 4; ++i) me.reserves.push_back({.galactic_id = id++, .type = 2});
    s.view.reinforce_refusals[700] = commands::RejectReason::QueueFull;  // the first cruiser is refused, the second is not
    for (int32_t k = 710; k < 720; ++k) s.view.reinforce_refusals[k] = commands::RejectReason::QueueFull;  // no corvette
    ui::TacticalHudFrame hf = s.frame();
    CHECK(hf.command_buttons.reinforce_count == 24);  // b_reinforcement still counts every reserve
    std::vector<ui::HudReinforcement> pad;
    if (hf.providers.reinforcements) hf.providers.reinforcements(pad);
    CHECK(pad.size() == 3);  // within the 20 buttons, whatever the reserve count
    if (pad.size() != 3) return;
    // types ascending (retail's map order [M]): frigate, corvette, cruiser
    CHECK(pad[0].count == 4 && pad[0].unit == 720 && pad[0].available && pad[0].icon == "i_button_frigate.tga");
    CHECK(pad[1].count == 10 && pad[1].unit == 710 && !pad[1].available && pad[1].icon == "i_button_corvette.tga");
    CHECK(pad[2].count == 10 && pad[2].unit == 701 && pad[2].available && pad[2].icon == "i_button_cruiser.tga");
    const std::vector<ui::HudReinforcement> direct = game::reinforcement_pad(s.view, s.v, ht);
    CHECK(direct.size() == 3 && direct[2].unit == 701);
    // the called cruiser leaves the pool: the next one takes the entry
    me.reserves.erase(me.reserves.begin() + 1);
    pad.clear();
    hf = s.frame();
    if (hf.providers.reinforcements) hf.providers.reinforcements(pad);
    CHECK(pad.size() == 3 && pad[2].count == 9 && pad[2].unit == 702);
    // #1603, #2147: ground companies wait in the space tray as their transports, one entry beside the corvette's.
    me.reserves.clear();
    me.reserves.push_back({.galactic_id = 800, .type = 5});
    for (const int unit : {801, 802}) me.reserves.push_back({.galactic_id = unit, .type = 7});
    s.v.space = true;
    s.v.standalone = false;
    ht[7].icon_name = "transport.tga";
    hf = s.frame();
    hf.providers.reinforcements(pad);
    CHECK(pad.size() == 2 && pad[0].available && pad[1].icon == "transport.tga" && pad[1].count == 2 && pad[1].unit == 801);
}

class MemoryProvider final : public alamo::FileProvider {
public:
    void add(const std::string& path, const std::string& text) {
        files_[alamo::normalize_path(path)] = std::vector<uint8_t>(text.begin(), text.end());
    }
    bool read(std::string_view path, std::vector<uint8_t>& out) const override {
        auto it = files_.find(alamo::normalize_path(path));
        if (it == files_.end()) return false;
        out = it->second;
        return true;
    }
    bool exists(std::string_view path) const override { return files_.count(alamo::normalize_path(path)) != 0; }
    std::string origin(std::string_view path) const override { return exists(path) ? "mem:" + std::string(path) : ""; }

private:
    std::map<std::string, std::vector<uint8_t>> files_;
};

void copied_hud() {
    game::TacticalHudCopy copy;
    game::TacticalHudReader reader;
    {
        Scene s;
        s.units.resize(2);
        s.units[0].id = 10;
        s.units[0].owner = kMe;
        s.units[0].selected = true;
        auto& hidden = s.units[1];
        hidden.id = 20;
        hidden.owner = kEnemy;
        hidden.stealthed = hidden.fog_hidden = hidden.script_hidden = hidden.jammed = true;
        s.v.unit_name = [](uint32_t) { return U"Owned"; };
        s.view.unit(10).queued = {{.kind = sim::BattleReadView::QueuedOrder::Kind::Attack, .target = 404}};
        s.selection = {10, 20, 404};  // retired before capture
        s.v.selection = s.selection;
        s.view.unit(404).queued = {{.kind = sim::BattleReadView::QueuedOrder::Kind::Move}};
        CHECK(copy.capture(9, s.view, nullptr, s.v, s.units));
        CHECK(copy.allocated_bytes() > 0);
        s.view.enemies.clear();
        s.view.unit(10).queued.clear();
        CHECK(!copy.capture(9, s.view, nullptr, s.v, s.units));  // paused
        CHECK(copy.allocated_bytes() == 0);
    }
    ui::TacticalHudFrame frame;
    ui::HudConstants constants;
    reader.fill(copy, constants, frame);
    CHECK(frame.world.local_player == kMe && frame.world.hostile(kEnemy) && !frame.world.hostile(kAlly));
    CHECK(reader.units.size() == 2 && reader.units[0].name == U"Owned" && reader.units[0].selected);
    CHECK(reader.units[1].stealthed && reader.units[1].fog_hidden && reader.units[1].script_hidden && reader.units[1].jammed);
    CHECK(frame.order_buttons.can_attack && !frame.order_buttons.can_move);
    CHECK(frame.order_queues.size() == 1 && !frame.order_queues[0].steps[0].has_point);
}

void copied_hud_ticks() {
    Scene s;
    game::TacticalHudState hud;
    game::TacticalHudCopy sample;
    s.v.space = false;
    s.v.unit_name = [](uint32_t) { return U"Long name for a selected unit"; };
    auto& status = s.view.unit(10).hud;
    status.surface = 1;
    status.surface_icon_keep = false;
    status.surface_icon = "first surface modifier";
    auto draw = [&](uint64_t tick, bool selected) {
        hud.units.assign(1, ui::HudUnit{});
        hud.units[0].id = 10;
        hud.units[0].owner = kMe;
        hud.units[0].selected = selected;
        ui::TacticalHudFrame frame;
        const bool changed = sample.capture(tick, s.view, nullptr, s.v, hud.units);
        hud.assemble(sample, s.consts, {}, frame);
        return changed;
    };
    CHECK(draw(1, true) && sample.allocated_bytes() > 0);
    CHECK(!draw(1, true) && sample.allocated_bytes() == 0);
    s.v.control_group = [](uint32_t) -> int8_t { return 3; };
    CHECK(draw(1, true) && hud.units[0].control_group == 3);
    s.v.unit_name = [](uint32_t) { return U"Renamed while paused"; };
    CHECK(draw(1, true) && hud.units[0].name == U"Renamed while paused");
    CHECK(!draw(1, true) && sample.allocated_bytes() == 0);
    CHECK(draw(1, false) && hud.units[0].name.empty());
    CHECK(draw(1, true));
    CHECK(draw(2, true) && sample.allocated_bytes() == 0);
    status.surface = 2;
    status.surface_icon_keep = true;
    draw(3, false);
    draw(4, true);
    CHECK(hud.units[0].surface_icon == "first surface modifier");
    status.surface = 0;
    s.view.enemies.clear();
    draw(5, true);
    CHECK(hud.units[0].surface_icon.empty());
}

// #1081: a member carries its TEAM container's id, type and position from the store (the container has no model,
// so no snapshot record; WorldHud draws the squad's blob from it).
// #1905 (03): a published immutable TacticalHudCopy survives subsequent producer ticks, source mutation and source
// destruction unchanged, and reuses storage while paused.
void published_hud_pair_immutability() {
    auto s = std::make_unique<Scene>();
    s->v.space = true;
    s->v.local_player = kMe;
    const std::vector<uint32_t> sel1 = {10};
    s->v.selection = sel1;
    s->v.control_group = [](uint32_t id) -> int8_t { return id == 10 ? 1 : -1; };
    s->v.unit_name = [](uint32_t id) -> std::u32string { return id == 10 ? U"Victory I" : U""; };
    s->view.unit(10).hud.surface = 1;
    s->view.unit(10).hud.surface_icon_keep = false;
    s->view.unit(10).hud.surface_icon = "nebula_01";

    std::vector<ui::HudUnit> drawn1(2);
    drawn1[0].id = 10;
    drawn1[0].type = 1;
    drawn1[0].owner = kMe;
    drawn1[0].health = 1.0f;
    drawn1[0].selected = true;
    drawn1[0].position = {10.0f, 20.0f, 0.0f};
    drawn1[1].id = 11;
    drawn1[1].type = 2;
    drawn1[1].owner = kMe + 1;
    drawn1[1].health = 0.8f;
    drawn1[1].position = {90.0f, 40.0f, 0.0f};

    // Producer captures tick 1 and publishes an immutable snapshot.
    game::TacticalHudCopy producer;
    CHECK(producer.capture(1, s->view, nullptr, s->v, drawn1));
    const std::shared_ptr<const game::TacticalHudCopy> pub1 = producer.clone_immutable();
    CHECK(pub1 && pub1->tick() == 1 && pub1->retained_bytes() > 0);

    // Paused unchanged re-capture allocates zero new bytes and signals no change.
    CHECK(!producer.capture(1, s->view, nullptr, s->v, drawn1));
    CHECK(producer.allocated_bytes() == 0);

    // Advance to ticks 2 and 3, mutating selection, health, position and destroying the source scene afterwards.
    const std::vector<uint32_t> sel2 = {11};
    s->v.selection = sel2;
    s->v.control_group = [](uint32_t) -> int8_t { return 4; };
    std::vector<ui::HudUnit> drawn2 = drawn1;
    drawn2[0].selected = false;
    drawn2[0].health = 0.25f;
    drawn2[0].position = {500.0f, -300.0f, 0.0f};
    drawn2[1].selected = true;
    CHECK(producer.capture(2, s->view, nullptr, s->v, drawn2));
    const std::shared_ptr<const game::TacticalHudCopy> pub2 = producer.clone_immutable();
    CHECK(pub2 && pub2->tick() == 2);

    drawn2.pop_back();
    CHECK(producer.capture(3, s->view, nullptr, s->v, drawn2));
    s.reset();  // Destroy source battle view completely.

    game::TacticalHudReader reader;
    ui::TacticalHudFrame frame;
    reader.fill(*pub1, {}, frame);
    CHECK(frame.world.hostile && frame.world.hostile(kEnemy) && !frame.world.hostile(kMe));
    CHECK(reader.units.size() == 2);
    if (reader.units.size() != 2) return;
    const auto& first = reader.units[0];
    CHECK(first.id == 10 && first.selected && first.health == 1.0f && first.position.x == 10.0f);
    CHECK(first.control_group == 1);
    CHECK(first.name == U"Victory I");
    CHECK(first.surface_icon == "nebula_01");
    CHECK(reader.units[1].id == 11 && !reader.units[1].selected && reader.units[1].health == 0.8f);
    ui::TacticalHudFrame empty;
    reader.fill(game::TacticalHudCopy{}, {}, empty);
    CHECK(reader.units.empty() && !empty.command_buttons.present);
}

// #2069 / #2071: the per-tick copy the battle cam and the smoke probes read holds the battle's values and no props.
void battle_scene_facts() {
    namespace objects = alamo::objects;
    MemoryProvider files;
    files.add("Data\\XML\\GameObjectFiles.xml", "<L><File>T.xml</File></L>");
    files.add("Data\\XML\\T.xml", R"(<?xml version="1.0"?>
<C><SpaceUnit Name="Cruiser"/><SpaceProp Name="Asteroid"/><SpaceProp Name="HP_Engine"/></C>
)");
    objects::ObjectTypeDatabase raw;
    CHECK(raw.load(files));
    objects::GameObjectTypes types;
    CHECK(types.build(raw));
    objects::ObjectStore store(objects::ModeKind::Space, objects::StoreKind::Primary, types);
    const auto spawn = [&](const char* type, int32_t owner, float x) {
        objects::SpawnParams sp;
        sp.type = types.resolve_name(type);
        sp.owner = owner;
        sp.position = {x, 0.0f, 0.0f};
        return store.id(store.create(sp));
    };
    const objects::ObjectId mine = spawn("Cruiser", kMe, 10.0f);
    const objects::ObjectId rock = spawn("Asteroid", -1, 20.0f);
    const objects::ObjectId enemy = spawn("Cruiser", kEnemy, 30.0f);

    StubBattleView view;
    view.frame_value = 77;
    view.enemies = {{kMe, kEnemy}};
    view.locomotors[types.resolve_name("Cruiser")] = "Flying_Locomotor";
    view.combat_tables.hardpoints.resize(2);
    view.combat_tables.hardpoints[0].name = "HP_Unknown";
    view.combat_tables.hardpoints[1].name = "HP_Engine";
    view.combat_tables.units.resize(1);
    view.combat_tables.units[0].hardpoints = {0, 1};
    auto& u = view.unit(mine);
    u.combat = u.movable = true;
    u.movement.speed = 4.0f;
    u.target = enemy;
    u.hardpoints.resize(2);
    u.hardpoints[0].destroyed = true;
    u.hardpoints[1].placed = true;
    u.hardpoints[1].world = {1.0f, 2.0f, 3.0f};
    u.hardpoints[1].target = enemy;
    view.unit(enemy).combat = true;
    view.clashes.push_back({.hero1 = mine, .hero2 = enemy});
    view.action_clashes.push_back({.objects = {mine, enemy}});
    view.player(kMe).run_in_progress = true;
    view.player(kMe).camera = sim::presentation::BombingRunCamera{.bomber = mine, .marker = enemy};

    game::BattleSceneFacts named;  // #2254
    CHECK(named.ship_name(mine).empty());
    named.ship_names = std::make_shared<const std::map<objects::ObjectId, std::string>>(
        std::map<objects::ObjectId, std::string>{{mine, "\"Tumblebasker\""}, {enemy, ""}});
    CHECK(named.ship_name(mine) == "\"Tumblebasker\"" && named.ship_name(enemy).empty() && named.ship_name(rock).empty());

    game::BattleSceneCapture capture;
    const game::BattleSceneFacts f = capture.capture(view, store, types, kMe, 3);
    CHECK(f.frame == 77 && f.units.size() == 2);
    CHECK(!f.unit(rock) && !f.hardpoint(rock, 0) && f.hardpoints_of(rock).empty());
    const auto* m = f.unit(mine);
    CHECK(m && m->moves && m->fights && m->flying && m->owner == kMe && m->speed == 4.0f && m->target == enemy);
    CHECK(m && m->position.x == 10.0f);
    const auto* e = f.unit(enemy);
    CHECK(e && e->fights && !e->moves && e->hardpoint_count == 0);
    CHECK(f.hardpoints_of(mine).size() == 2 && !f.hardpoint(mine, 2) && !f.hardpoint(enemy, 0));
    if (const auto* hp = f.hardpoint(mine, 0)) CHECK(hp->destroyed && !hp->world && hp->type == objects::kNone);
    if (const auto* hp = f.hardpoint(mine, 1))
        CHECK(!hp->destroyed && hp->world && hp->world->z == 3.0f && hp->target == enemy && hp->type == types.resolve_name("HP_Engine"));
    CHECK(f.hostile(kMe, kEnemy) && f.hostile(kEnemy, kMe) && !f.hostile(kMe, kAlly));
    CHECK(!f.hostile(-1, kEnemy) && !f.hostile(kMe, 40));
    CHECK(f.clashes.size() == 2 && f.clashes[0].key != f.clashes[1].key && f.clashes[1].who.size() == 2);
    CHECK(f.bombing_run_in_progress && f.bombing_run && f.bombing_run->bomber == mine);

    // The value is the captured tick's: later battle changes do not reach it.
    u.target = objects::kNoObjectId;
    store.set_position(store.find(mine), {99.0f, 0.0f, 0.0f});
    CHECK(f.unit(mine)->target == enemy && f.unit(mine)->position.x == 10.0f);
}

void team_containers() {
    namespace objects = alamo::objects;
    MemoryProvider files;
    files.add("Data\\XML\\GameObjectFiles.xml", "<L><File>T.xml</File></L>");
    files.add("Data\\XML\\T.xml", R"(<?xml version="1.0"?>
<C><Container Name="Squad_Team"/><GroundInfantry Name="Trooper"/></C>
)");
    objects::ObjectTypeDatabase raw;
    CHECK(raw.load(files));
    objects::GameObjectTypes types;
    CHECK(types.build(raw));
    objects::ObjectStore store(objects::ModeKind::Land, objects::StoreKind::Primary, types);
    objects::SpawnParams sp;
    sp.type = types.resolve_name("Squad_Team");
    sp.position = {40.0f, 60.0f, 2.0f};
    const objects::ObjectId team = store.id(store.create(sp));
    CHECK(sp.type != objects::kNone);
    Scene s;
    s.view.unit(10).container = team;
    s.view.unit(11).container = team;
    s.units.resize(3);
    s.units[0].id = 10;
    s.units[0].selected = true;
    s.units[1].id = 11;
    s.units[2].id = 20;
    s.units[2].selected = true;
    ui::TacticalHudFrame hf;
    hf = s.frame(true, &store);
    CHECK(s.units[0].team == static_cast<uint32_t>(team) && s.units[0].team_type == static_cast<uint32_t>(sp.type) &&
          s.units[0].team_position.x == 40.0f && s.units[0].team_position.y == 60.0f && s.units[0].team_position.z == 2.0f);
    // #1057: an unselected member has its team too; a unit with no container has none.
    CHECK(s.units[1].team == static_cast<uint32_t>(team) && s.units[2].team == 0);
    // #1058: each record's Ctrl+N group from the host; a member reads its container's (obj +0x331 [H]), its own when the
    // container is in no group [port].
    CHECK(s.units[0].control_group == -1 && s.units[2].control_group == -1);  // no group source: no digits
    s.v.control_group = [team](uint32_t id) -> int8_t {
        if (id == static_cast<uint32_t>(team)) return 4;
        if (id == 11 || id == 20) return 7;
        return -1;
    };
    hf = s.frame(true, &store);
    CHECK(s.units[0].control_group == 4 && s.units[1].control_group == 4 && s.units[2].control_group == 7);
    game::TacticalHudCopy copy;
    CHECK(copy.capture(1, s.view, &store, s.v, s.units));
    game::TacticalHudReader reader;
    s.v.control_group = [](uint32_t id) -> int8_t { return id == 11 ? int8_t{2} : int8_t{-1}; };
    hf = s.frame(true, &store);
    CHECK(s.units[0].control_group == -1 && s.units[1].control_group == 2 && s.units[2].control_group == -1);
    ui::TacticalHudFrame previous;
    reader.fill(copy, s.consts, previous);
    CHECK(reader.units[0].control_group == 4);
    CHECK(copy.capture(1, s.view, &store, s.v, s.units));
    s.v.control_group = {};
    {  // #1121 (0x2ddac0 / 0x3976f0 [H]): a selected or hovered unit with shields gets its shield fraction; one without
       // shields, or not shown, keeps no shield bar.
        s.view.combat_tables.units.resize(2);
        s.view.combat_tables.units[1].shield_points = 300.0f;
        s.view.unit(10).combat = true;
        s.view.unit(10).desc_index = 1;
        s.view.unit(10).shield = 0.4f;
        s.view.unit(20).combat = true;  // desc 0: no shields
        s.view.unit(11).combat = true;
        s.view.unit(11).desc_index = 1;  // shielded but not selected or hovered
        for (ui::HudUnit& u : s.units) u.shield = -1.0f;
        hf = s.frame(true, &store);
        CHECK(s.units[0].shield == 0.4f && s.units[1].shield < 0.0f && s.units[2].shield < 0.0f);
        s.view.unit(10).combat = false;
        s.view.unit(20).combat = false;
        s.view.unit(11).combat = false;
    }
    s.units[0].team = 0;
    s.view.unit(10).container = team + 100;  // not in the store
    hf = s.frame(true, &store);
    CHECK(s.units[0].team == 0);
    reader.fill(copy, s.consts, hf);
    CHECK(reader.units[0].team == static_cast<uint32_t>(team) && reader.units[1].control_group == 2);
    CHECK(copy.capture(2, s.view, &store, s.v, s.units));
    reader.fill(copy, s.consts, hf);
    CHECK(reader.units[0].team == 0);
}

// #1934: Land TacticalHudCopy -> TacticalHudReader::fill_full round-trip parity (infantry teams, build pads,
// weather, surface icons, path overlays, bombing run / bombardment, reinforcements, hovered status, sell/palette).
void land_copied_hud_roundtrip_1934() {
    Scene s;
    s.v.space = false;
    s.v.standalone = true;
    s.v.show_path_lines = true;
    s.view.space = false;
    s.view.production_on = true;
    s.view.player(kMe).bombing_run_available = true;
    s.view.player(kMe).bombing_run_cooldown_fraction = 0.75f;
    s.view.player(kMe).bombardment_shown = true;
    s.view.player(kMe).bombardment_available = true;
    s.view.player(kMe).bombardment_recharge = 1.0f;
    s.view.player(kMe).reserves = {{801, 4}, {802, 4}};
    s.view.player(kMe).population_used = 3.0f;
    s.view.player(kMe).population_cap = 10.0f;
    s.view.weather_affected_players.insert(kMe);

    s.view.icons.push_back({10, 10});
    s.view.unit(10).can_attack = true;
    s.view.unit(10).movable = true;
    s.view.unit(10).movement.has_goal = true;
    s.view.unit(10).movement.goal = {80.0f, 90.0f};
    s.view.unit(10).hud.surface = 12;
    s.view.unit(10).hud.surface_icon = "i_surface_good";
    s.view.unit(10).land_path = {{10.0f, 20.0f}, {80.0f, 90.0f}};
    s.view.unit(10).container = 100;
    s.view.unit(11).container = 100;

    s.units.resize(2);
    s.units[0].id = 10;
    s.units[0].owner = kMe;
    s.units[0].selected = true;
    s.units[1].id = 11;
    s.units[1].owner = kMe;
    s.units[1].selected = true;
    s.selection = {10, 11};
    s.v.selection = s.selection;

    game::TacticalHudCopy copy;
    std::vector<ui::HudObjective> objs = {{"", U"Take the landing zone"}};
    game::TacticalHudExtra extra;
    extra.paused = false;
    extra.fast_forward = true;
    extra.objectives = objs;
    // #2069: the owner's weapon picks and autofire candidates reach dedicated play through the copy (and its clone)
    std::vector<game::AutofireCandidate> autofire = {{10, {3, 7}}, {11, {}}};
    extra.autofire = autofire;
    extra.weapons.space = {42, 1, 1.0f, 2, false};
    extra.weapons.space_no_station = {42, 1, 1.0f, 2, false};
    extra.weapons.tsw = 50;
    extra.weapons.tsw_local = true;
    CHECK(copy.capture(5, s.view, nullptr, s.v, s.units, &extra));
    CHECK(copy.has_full_data());
    CHECK(copy.digest() != 0);
    CHECK(copy.meta().fast_forward);
    {
        const auto frozen = copy.clone_immutable();
        const game::TacticalHudWeapons w = frozen->meta().weapons;
        CHECK(w.space.id == 42 && w.space.pointer == 2 && w.tsw == 50 && w.tsw_local && !w.tsw_ready);
        CHECK(frozen->autofire().size() == 2 && frozen->autofire()[0].abilities.size() == 2);
    }

    ui::TacticalHudFrame pub_hf;
    std::vector<ui::HudUnit> pub_units = s.units;
    game::TacticalHudStaticInfo sinfo;
    sinfo.standalone = true;
    game::TacticalHudReader reader;
    reader.fill_full(copy, s.consts, sinfo, pub_units, pub_hf);

    CHECK(pub_hf.order_buttons.can_attack && pub_hf.order_buttons.can_move);
    CHECK(!pub_hf.bombing_run.disabled && pub_hf.bombard.shown && pub_hf.bombard.ready);
    CHECK(pub_hf.command_buttons.reinforce_enabled);
    CHECK(pub_hf.objectives.size() == 1 && pub_hf.objectives[0].text == U"Take the landing zone");
    CHECK(pub_hf.command_buttons.story_enabled);  // #2180
    CHECK(pub_hf.waypoints.size() == 1);

    // The path option is local input. Changing it while paused must invalidate this same tick.
    s.v.show_path_lines = false;
    CHECK(copy.capture(5, s.view, nullptr, s.v, s.units, &extra));
    ui::TacticalHudFrame hidden;
    reader.fill_full(copy, s.consts, sinfo, pub_units, hidden);
    CHECK(hidden.waypoints.empty());
    CHECK(!copy.capture(5, s.view, nullptr, s.v, s.units, &extra));

    // BattleObservers::fill_published sell & palette from PublishedPickView (zero live BattleReadView reads).
    game::PublishedPickView pv;
    pv.space = false;
    pv.local_player = kMe;
    game::PublishedPickObject pad;
    pad.id = 55;
    pad.owner = kMe;
    pad.alive = true;
    pad.sellable = true;
    pad.sell_refund = 225;
    pad.position = {0.0f, 0.0f, 0.0f};
    pv.objects.push_back(pad);
    game::BattleObservers obs;
    obs.sell(55);
    obs.palette(55, {10.0f, 12.0f});
    ui::CameraParams cp;
    cp.eye = {0.0f, -100.0f, 100.0f};
    cp.target = {0.0f, 0.0f, 0.0f};
    pub_hf.world.view = ui::make_view(cp, 800, 600);
    obs.bounty(4, {0.0f, 0.0f, 0.0f}, 75);
    obs.fill_published(&pv, 5, kMe, [](alamo::objects::TypeIndex) { return U"Turret Pad"; }, pub_hf);
    CHECK(pub_hf.sell.object == 55 && pub_hf.sell.refund == 225 && pub_hf.sell.name == U"Turret Pad");
    CHECK(pub_hf.palette.unit == 55 && pub_hf.palette.click_px.x == 10.0f);
    CHECK(pub_hf.fly_texts.size() == 1 && pub_hf.fly_texts.front().text == U"+75");
}

}  // namespace

// #1094: the planet panel's Tech row is gone in a standalone (skirmish) space battle only; land and campaign keep it.
void tech_row() {
    CHECK(game::tactical_tech_shown(2, true, true) == -1);
    CHECK(game::tactical_tech_shown(2, false, true) == 2);
    CHECK(game::tactical_tech_shown(2, true, false) == 2);
    CHECK(game::tactical_tech_shown(4, false, false) == 4);
}

void battle_view_queries();

void encyclopedia_lifetime() {
    game::SessionPresentation session;
    auto& galactic = game::active_encyclopedia(session, false);
    galactic.hover(-1, {9, 2}, 0.0);
    CHECK(galactic.hover(-1, {9, 2}, 5.0).id == 9);
    auto& popup = game::active_encyclopedia(session, true);
    const game::EncyclopediaSubject pad{17, 4, 600};
    CHECK(popup.hover(-1, pad, 0.0).id == 0);
    CHECK(popup.hover(-1, pad, 5.0).price == 600);
    const auto held = popup.hover(-1, {18, 5}, 5.01);
    CHECK(held.id == 17 && held.type == 4 && held.price == 600);
    CHECK(popup.hover(-1, {18, 5}, 10.0).price == -1);
    CHECK(popup.hover(-1, {}, 10.1).id == 18);
    session.end_battle();
    CHECK(!popup.panel.shown_object());
    CHECK(game::active_encyclopedia(session, false).panel.shown_object() == 9);
    CHECK(popup.hover(-1, pad, 11.0).id == 0);
}

void camera_lifetime() {
    game::SessionPresentation session;
    game::CameraPlayback playback;
    auto& camera = session.battle.camera;
    CHECK(!camera.select_wing(2, 1.0));
    CHECK(camera.select_wing(2, 1.3));
    CHECK(!camera.select_wing(2, 1.8));
    CHECK(camera.script_restart(&session, 15));
    CHECK(!camera.script_restart(&session, 16));
    CHECK(camera.script_restart(&session, 1));
    playback.cam_swallowed.set(32);
    camera.view.entry_left = 2.5;
    camera.view.focus_selection_requested = true;
    session.end_battle();
    CHECK(!camera.view.active() && !camera.view.focus_selection_requested);
    CHECK(!camera.select_wing(2, 1.9) && playback.cam_swallowed.test(32));
    CHECK(camera.script_restart(&session, 2));
    CHECK(playback.change_world(2));
    CHECK(!playback.change_world(2));
    CHECK(playback.change_world(1));
}

void radar_lifetime() {
    game::SessionPresentation session;
    game::RadarDisplay display;
    auto& radar = session.battle.radar;
    CHECK(!radar.take_update(false, 0));
    CHECK(radar.take_update(true, 1));
    display.paint(radar, {}, {}, 0, 0, true);
    CHECK(!radar.take_update(true, 1));
    CHECK(display.pictures(radar).map && display.pictures(radar).map->width() == 128);
    // #2247: the field layer is as large as the radar on screen, and painted again when that changes.
    display.paint_fields(radar, {}, 300);
    CHECK(!display.pictures(radar).fields);
    radar.fields = {{0.0f, 0.0f, 100.0f}};
    display.paint_fields(radar, {}, 0);
    CHECK(!display.pictures(radar).fields);  // the radar has not been laid out yet
    display.paint_fields(radar, {}, 300);
    const ui::RadarImage* fields = display.pictures(radar).fields;
    CHECK(fields != nullptr);
    if (!fields) return;
    CHECK(fields->width() == 300);
    const uint64_t painted = fields->generation();
    display.paint_fields(radar, {}, 300);
    CHECK(display.pictures(radar).fields == fields && fields->generation() == painted);
    display.paint_fields(radar, {}, 200);
    CHECK(display.pictures(radar).fields == fields && fields->width() == 200);
    radar.terrain = {1, 2, 3, 4};
    radar.terrain_built = true;
    session.end_battle();
    CHECK(!display.pictures(radar).map && !display.pictures(radar).fields && radar.terrain.empty() && !radar.terrain_built);
    CHECK(radar.take_update(true, 1));
}

// #1817: both ways to build the HUD, from a live battle and from a published one, start here.
void hud_frame_in_overview() {
    ui::TacticalCameraController camera;
    const auto begin = [&] { return game::begin_hud_frame(camera, camera.params(16.0f / 9.0f), 1920, 1080); };
    CHECK(!begin().world.overview);
    camera.toggle_overview();
    const ui::TacticalHudFrame hf = begin();
    CHECK(hf.world.overview);
    ui::ComponentTable table;
    ui::TextureAtlas atlas;
    const auto raster = ui::make_box_rasterizer();
    ui::FontCache fonts(*raster);
    ui::TacticalHud hud;
    hud.init(table, atlas, fonts, nullptr);
    hud.resize(1920, 1080);
    hud.build(hf, {}, {});
    CHECK(hud.screen_hidden());
}

// #1841: the selected builder's options reach the HUD the same way with the simulation on this thread and on its own. A
// station fills the command bar row, wherever the camera looks; a build pad has its ring, and only in front of the camera.
void selected_builder() {
    namespace objects = alamo::objects;
    MemoryProvider files;
    files.add("Data\\XML\\GameObjectFiles.xml", "<L><File>T.xml</File></L>");
    files.add("Data\\XML\\T.xml", R"(<?xml version="1.0"?>
<C><SpecialStructure Name="Pad"><Behavior>TACTICAL_BUILD_OBJECTS</Behavior></SpecialStructure><SpecialStructure Name="Station"/></C>
)");
    objects::ObjectTypeDatabase raw;
    CHECK(raw.load(files));
    objects::GameObjectTypes types;
    CHECK(types.build(raw));
    objects::ObjectStore store(objects::ModeKind::Space, objects::StoreKind::Primary, types);
    const auto create = [&](const char* type) {
        objects::SpawnParams p;
        p.type = types.resolve_name(type);
        p.owner = kMe;
        return store.id(store.create(p));
    };
    const objects::ObjectId pad = create("Pad"), station = create("Station");
    Scene s;
    s.view.production_on = true;
    s.view.unit(pad).build_options = {{.type = 0, .cost = 5}};
    s.view.unit(station).build_options.assign(24, {.type = 1, .cost = 7});
    struct Shown {
        uint32_t builder;
        size_t options;
        bool pad, hidden;
        bool operator==(const Shown&) const = default;
    };
    const auto shown = [&](const std::vector<uint32_t>& selection, bool in_front) {
        s.v.selection = selection;
        ui::CameraParams camera;
        camera.eye = {0.0f, -0.001f, 1000.0f};
        camera.target = {0.0f, 0.0f, in_front ? 0.0f : 2000.0f};
        camera.fov_x = 0.9599311f;
        camera.znear = 10.0f;
        camera.zfar = 7000.0f;
        const ui::View view = ui::make_view(camera, 1024, 768);
        ui::TacticalHudFrame own_frame;
        own_frame.world.view = view;
        game::TacticalHudCopy copy;
        game::TacticalHudExtra extra;
        CHECK(copy.capture(1, s.view, &store, s.v, s.units, &extra));
        game::TacticalHudReader reader;
        reader.fill_full(copy, s.consts, {}, {}, own_frame);
        const Shown result{own_frame.builder, own_frame.build_options.size(), own_frame.has_build_anchor, reader.buy_bar_behind_camera()};
        // The builder deselected on the screen, before the simulation published it.
        ui::HudUnit deselected;
        deselected.id = own_frame.builder;
        reader.fill_full(copy, s.consts, {}, std::span(&deselected, 1), own_frame);
        CHECK(own_frame.builder == commands::kNoObject && own_frame.build_options.empty());
        return result;
    };
    const auto p = static_cast<uint32_t>(pad), q = static_cast<uint32_t>(station);
    CHECK((shown({10, q}, true) == Shown{q, 24, false, false}));
    CHECK((shown({10, q}, false) == Shown{q, 24, false, false}));
    CHECK((shown({p, q}, true) == Shown{q, 24, false, false}));
    CHECK((shown({p}, true) == Shown{p, 1, true, false}));
    CHECK((shown({p}, false) == Shown{commands::kNoObject, 0, false, true}));
    CHECK((shown({10}, true) == Shown{commands::kNoObject, 0, false, false}));
}

// #2282: both hero bars of a battle, the same in both thread modes.
void hero_bars() {
    namespace objects = alamo::objects;
    namespace galactic = alamo::galactic;
    MemoryProvider files;
    files.add("Data\\XML\\GameObjectFiles.xml", "<L><File>T.xml</File></L>");
    files.add("Data\\XML\\T.xml", R"(<?xml version="1.0"?>
<C><SpaceUnit Name="Cruiser"/>
<UniqueUnit Name="Flagship"><Is_Named_Hero>Yes</Is_Named_Hero><Icon_Name>flag.tga</Icon_Name>
 <Abilities SubObjectList="Yes"><Combat_Bonus_Ability Name="A"><Activation_Style>Space_Automatic</Activation_Style></Combat_Bonus_Ability></Abilities></UniqueUnit>
<UniqueUnit Name="Off"><Is_Named_Hero>Yes</Is_Named_Hero>
 <Abilities SubObjectList="Yes"><Combat_Bonus_Ability Name="B"><Activation_Style>Combat_Automatic</Activation_Style><Initially_Enabled>No</Initially_Enabled></Combat_Bonus_Ability></Abilities></UniqueUnit>
<SpaceUnit Name="Yacht"/><HeroUnit Name="Smuggler"><Is_Named_Hero>Yes</Is_Named_Hero></HeroUnit><HeroCompany Name="Smuggler_Team"/>
<SpaceUnit Name="Command"><Show_Hero_Head>Yes</Show_Hero_Head></SpaceUnit></C>
)");
    objects::ObjectTypeDatabase raw;
    CHECK(raw.load(files));
    objects::GameObjectTypes types;
    CHECK(types.build(raw));
    const auto type = [&](const char* name) { return static_cast<uint32_t>(types.resolve_name(name)); };
    const std::vector<ui::HudTypeInfo> hud = ui::build_hud_type_table(types);
    CHECK(hud[type("Flagship")].space_glow && !hud[type("Flagship")].land_glow);
    CHECK(!hud[type("Off")].space_glow && !hud[type("Off")].land_glow && !hud[type("Smuggler")].space_glow);

    objects::ObjectStore store(objects::ModeKind::Space, objects::StoreKind::Primary, types);
    Scene s;
    const auto create = [&](const char* name, int32_t owner, float health) {
        objects::SpawnParams p;
        p.type = types.resolve_name(name);
        p.owner = owner;
        const objects::ObjectId id = store.id(store.create(p));
        auto& u = s.view.unit(id);
        u.combat = true;
        u.owner = owner;
        u.health = health;
        u.max_health = 100.0f;
        return static_cast<uint32_t>(id);
    };
    create("Cruiser", kMe, 100.0f);
    const uint32_t yacht = create("Yacht", kMe, 50.0f), mine = create("Flagship", kMe, 25.0f), ally = create("Command", kAlly, 100.0f);
    const uint32_t enemy = create("Off", kEnemy, 100.0f);
    create("Flagship", kEnemy, 0.0f);  // destroyed
    std::vector<galactic::TypeInfo> rules(types.size());
    rules[type("Smuggler_Team")].company_transport = type("Yacht");
    rules[type("Smuggler_Team")].company_units = {type("Smuggler")};
    const auto heroes = game::tactical_heroes(s.view, store, kMe, hud, rules,
                                              [&](uint32_t id) { return id == yacht ? type("Smuggler_Team") : galactic::kNoIndex; });
    CHECK(heroes.size() == 4);
    if (heroes.size() != 4) return;
    CHECK(heroes[0].object == yacht && heroes[0].type == type("Smuggler") && heroes[0].health == 1.0f);
    CHECK(heroes[1].object == mine && heroes[1].health == 0.25f && heroes[2].object == ally && heroes[3].object == enemy);

    const std::vector<uint32_t> selection{mine};
    const auto own = game::battle_hero_entries(heroes, true, true, hud, selection, {});
    CHECK(own.size() == 3 && own[1].object == mine && own[1].selected && own[1].glow && own[1].icon == "flag.tga" && !own[0].glow);
    const auto land = game::battle_hero_entries(heroes, true, false, hud, selection, {});
    CHECK(land.size() == 3 && !land[1].glow);
    const auto other = game::battle_hero_entries(heroes, false, true, hud, selection, {});
    CHECK(other.size() == 1 && other[0].object == enemy);

    // The owner thread's copy has the same list, also of heroes that are not drawn.
    s.v.hud_types = hud;
    game::TacticalHudCopy copy;
    game::TacticalHudExtra extra;
    CHECK(copy.capture(1, s.view, &store, s.v, s.units, &extra));
    CHECK(copy.heroes().size() == 3);  // no campaign: the yacht carries nobody
    CHECK(copy.clone_immutable()->heroes().size() == 3);
    game::TacticalHudState inline_hud;
    ui::TacticalHudFrame frame;
    inline_hud.assemble(copy, s.consts, {}, frame);
    CHECK(std::ranges::equal(inline_hud.heroes, copy.heroes(), {}, &game::HudHero::object, &game::HudHero::object));
}

ALAMO_TEST_MAIN("alamo_game_tactical_hud_feed_tests") {
    hero_bars();
    selected_builder();
    encyclopedia_lifetime();
    camera_lifetime();
    radar_lifetime();
    battle_hud();
    hud_group_digits();
    hud_hover();
    published_hud_hover();
    published_attack_cursor();
    published_hud_abilities();
    hud_frame_in_overview();
    battle_observers();
    battle_view_queries();
    battle_scene_facts();
    tech_row();
    diplomacy();
    order_buttons();
    command_buttons();
    queues_and_path_lines();
    one_queue_per_squadron();
    special_weapons();
    fleet_groups_and_queue();
    reinforcement_pad_by_type();
    copied_hud();
    copied_hud_ticks();
    published_hud_pair_immutability();  // #1905
    team_containers();
    land_copied_hud_roundtrip_1934();   // #1934
    return ::alamo::test::report("alamo_game_tactical_hud_feed_tests");
}
