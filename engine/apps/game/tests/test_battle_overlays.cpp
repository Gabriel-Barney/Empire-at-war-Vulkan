// #1514. Drive ticks and frames independently. No GPU or game data.
#include "../app/battle_overlays.hpp"
#include "alamo/game/battle_notice_batch.hpp"
#include "alamo/test/stub_battle_view.hpp"
#include "alamo/test/support.hpp"

using ::alamo::test::g_fail;
using namespace alamo;


// #1913 (05b): Ordered battle notices (bombardment, reserve, radar, superweapon camera) across skipped frames,
// repeated frames, queue saturation bursts, and minimized pumping.
static void test_ordered_battle_notices_05b() {
    auto make_tick = [](uint64_t tick) {
        game::BattleNoticeTickBatch b;
        b.tick = tick;
        if (tick == 1) {
            game::BattleNotice bf;
            bf.tick = tick;
            bf.kind = game::BattleNoticeKind::BombardFlash;
            bf.position = {10.0f, 20.0f, 0.0f};
            bf.color = {1.0f, 0.8f, 0.5f};
            bf.intensity = 2.0f;
            bf.seconds = 0.5f;
            b.notices.push_back(bf);
        }
        if (tick == 2) {
            game::BattleNotice rg;
            rg.tick = tick;
            rg.kind = game::BattleNoticeKind::ReserveGrew;
            rg.player = 0;
            b.notices.push_back(rg);
            game::BattleNotice rp;
            rp.tick = tick;
            rp.kind = game::BattleNoticeKind::RadarPing;
            rp.position = {300.0f, -150.0f, 0.0f};
            rp.seconds = 4.0f;
            b.notices.push_back(rp);
        }
        if (tick == 3) {
            game::BattleNotice tsw;
            tsw.tick = tick;
            tsw.kind = game::BattleNoticeKind::SuperweaponCamera;
            tsw.tsw_cue.object = 99;
            tsw.tsw_cue.kind = game::TswCue::Kind::Firing;
            tsw.tsw_cue.frame = 3;
            tsw.position = {500.0f, 500.0f, 0.0f};
            b.notices.push_back(tsw);
        }
        return b;
    };

    // 1. Inline reference vs 3-tick render gap + repeated frame.
    std::vector<game::BattleNotice> inline_trace, skipped_trace;
    {
        game::OrderedBattleNoticeStream s(16);
        game::BattleNoticeCursor cur;
        for (uint64_t t = 1; t <= 3; ++t) {
            uint64_t c = 0;
            CHECK(s.publish(make_tick(t), &c) == game::NoticePublishStatus::Ok);
            cur.consume(s, c, [&](const game::BattleNotice& n) { inline_trace.push_back(n); });
        }
    }
    {
        game::OrderedBattleNoticeStream s(16);
        game::BattleNoticeCursor cur;
        uint64_t c3 = 0;
        CHECK(s.publish(make_tick(1)) == game::NoticePublishStatus::Ok);
        CHECK(s.publish(make_tick(2)) == game::NoticePublishStatus::Ok);
        CHECK(s.publish(make_tick(3), &c3) == game::NoticePublishStatus::Ok);
        CHECK(cur.consume(s, c3, [&](const game::BattleNotice& n) { skipped_trace.push_back(n); }) == 4);
        // Repeated frame at c3 MUST NOT replay any notice!
        CHECK(cur.consume(s, c3, [&](const game::BattleNotice& n) { skipped_trace.push_back(n); }) == 0);
    }
    CHECK(inline_trace.size() == 4 && skipped_trace == inline_trace);

    // 2. Burst saturating bounded queue (both coalescing preserving critical notices AND explicit reject mode).
    {
        game::OrderedBattleNoticeStream s(2, /*reject_when_full=*/false);
        game::BattleNoticeTickBatch b1 = make_tick(1);
        game::BattleNoticeTickBatch b2;
        b2.tick = 2;
        game::BattleNotice vic;
        vic.tick = 2;
        vic.kind = game::BattleNoticeKind::Victory;
        vic.won = true;
        b2.notices.push_back(vic);
        game::BattleNoticeTickBatch b3 = make_tick(3);

        uint64_t c = 0;
        CHECK(s.publish(b1) == game::NoticePublishStatus::Ok);
        CHECK(s.publish(b2) == game::NoticePublishStatus::Ok);
        // Third publish saturates capacity 2: evicts non-critical b1, preserves critical Victory b2!
        CHECK(s.publish(b3, &c) == game::NoticePublishStatus::SaturatedCoalesced);
        CHECK(s.saturation_count() == 1);

        std::vector<game::BattleNotice> got;
        game::BattleNoticeCursor cur;
        cur.consume(s, c, [&](const game::BattleNotice& n) { got.push_back(n); });
        CHECK(got.size() == 2);
        CHECK(got[0].kind == game::BattleNoticeKind::Victory && got[0].won);
        CHECK(got[1].kind == game::BattleNoticeKind::SuperweaponCamera);
    }
    {
        game::OrderedBattleNoticeStream s(2, /*reject_when_full=*/true);
        CHECK(s.publish(make_tick(1)) == game::NoticePublishStatus::Ok);
        CHECK(s.publish(make_tick(2)) == game::NoticePublishStatus::Ok);
        CHECK(s.publish(make_tick(3)) == game::NoticePublishStatus::SaturatedRejected);
        CHECK(s.saturation_count() == 1 && s.pending_count() == 2);
    }

    // 3. Minimized pumping: pump_while_minimized delivers & acknowledges, resume draw does not replay!
    {
        game::OrderedBattleNoticeStream s(8);
        game::BattleNoticeCursor cur;
        uint64_t c2 = 0;
        CHECK(s.publish(make_tick(1)) == game::NoticePublishStatus::Ok);
        CHECK(s.publish(make_tick(2), &c2) == game::NoticePublishStatus::Ok);
        std::vector<game::BattleNotice> pumped;
        CHECK(cur.pump_while_minimized(s, [&](const game::BattleNotice& n) { pumped.push_back(n); }) == 3);
        CHECK(s.pending_count() == 0);
        // Resume draw at c2: zero replay!
        CHECK(cur.consume(s, c2, [&](const game::BattleNotice& n) { pumped.push_back(n); }) == 0);
        CHECK(pumped.size() == 3);
    }
}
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
        test_ordered_battle_notices_05b();
    return test::report("alamo_game_battle_overlay_tests");
}
