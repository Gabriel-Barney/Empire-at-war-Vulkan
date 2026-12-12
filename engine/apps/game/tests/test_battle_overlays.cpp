// #1514. Drive ticks and frames independently. No GPU or game data.
#include "../app/battle_overlays.hpp"
#include "alamo/test/stub_battle_view.hpp"
#include "alamo/test/support.hpp"

using ::alamo::test::g_fail;
using namespace alamo;

int main() {
    game::BattleOverlays state;
    game::TacticalTargeting picks;
    test::StubBattleView battle;
    ui::HudConstants hud;
    hud.space_reinforce_feedback_only_while_dragging = true;
    hud.good_ground_tint = {255, 0, 0, 255};
    auto& status = battle.unit(7).hud;
    status.surface = 12;
    status.surface_icon_keep = false;
    auto frame = [&](double now) -> const game::BattleOverlayFrame& {
        return state.frame(picks, hud, {.battle = true, .selection_visible = true}, now);
    };
    state.ground_tint(7, status, hud, 0);
    CHECK(frame(0).pulses.at(7).type == 5 && frame(0).pulses.at(7).c1[1] == 0);
    state.ground_tint(7, status, hud, 1);
    CHECK(frame(1).pulses.at(7).start == 0);
    status.surface = 0;
    state.ground_tint(7, status, hud, 2);
    CHECK(frame(2).pulses.empty());

    battle.specials.resize(1);
    auto& light = battle.specials[0].owner_light;
    light.type = 1;
    light.duration = 0.5f;
    battle.activation_log.push_back({.id = 7, .serial = 1, .special = 0});
    state.effects(battle, 3);
    CHECK(frame(3).pulses.at(7).type == 1);
    state.effects(battle, 3.25);
    CHECK(frame(3.5).pulses.empty());  // no replay of the same activation
    game::TargetingContext ctx;
    ctx.view = &battle;
    ctx.player = 0;
    picks.begin_drop(ctx, 13);
    const auto& drop = state.frame(picks, hud, {.battle = true, .space = true, .selection_visible = true, .selection = {7}}, 4);
    CHECK(drop.space_reinforcement && drop.heal_selection.size() == 1);
    picks.escape();
    const auto& clear = state.frame(picks, hud, {.battle = true, .space = true}, 5);
    CHECK(!clear.space_reinforcement && clear.heal_selection.empty());
    return test::report("alamo_game_battle_overlay_tests");
}
