// #1514, #1917. Drive ticks and frames independently. No GPU or game data.
#include <algorithm>
#include <vector>

#include "../app/battle_overlays.hpp"
#include "alamo/game/battle_notice_batch.hpp"
#include "alamo/game/battle_observers.hpp"
#include "alamo/game/radar_feed.hpp"
#include "alamo/render/fog_view.hpp"
#include "alamo/render/reinforce_mask.hpp"
#include "alamo/render/snapshot_exchange.hpp"
#include "alamo/tactical/fog/fog_of_war.hpp"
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
static void test_space_reinforce_pause_toggle() {
    namespace fw = tactical::fog;
    game::BattleOverlays state;
    game::TacticalTargeting picks;
    test::StubBattleView battle;
    ui::HudConstants hud;
    hud.space_reinforce_feedback_only_while_dragging = true;

    // Build a real space FogOfWar grid and configure StubBattleView::fog_reinforce_source from it.
    fw::FogOfWar fog;
    fw::FogSetup setup;
    setup.mode = fw::FogMode::Space;
    setup.box = {0.0f, 0.0f, 800.0f, 600.0f};  // 8 x 6 cells of 100 x 100
    setup.constants.desired_space_cell_size = 100.0f;
    setup.players = {{0, true, true}, {1, true, false}, {2, true, false}};
    fog.start(setup);
    fog.set_relation(0, 1, 0);  // allied
    fog.set_relation(0, 2, 1);  // enemy

    std::vector<fw::PreventionCircle> raw = {
        {0, 150.0f, 450.0f, 200.0f},   // self (allied)
        {1, 250.0f, 350.0f, 200.0f},   // ally
        {2, 450.0f, 250.0f, 150.0f},   // enemy blocker
        {-1, 50.0f, 550.0f, 40.0f},    // out-of-range neutral -> non-allied (top row)
    };
    auto sync_stub_source = [&](bool available, int32_t player) {
        battle.reinforce_source_on = available;
        battle.reinforce_source = {};
        if (!available) return;
        const fw::FogGrid* g = fog.grid(player);
        if (!g) return;
        battle.reinforce_source.valid = true;
        battle.reinforce_source.player = player;
        battle.reinforce_source.width = g->width();
        battle.reinforce_source.height = g->height();
        battle.reinforce_source.box = g->box();
        battle.reinforce_source.cell_w = g->cell_w();
        battle.reinforce_source.cell_h = g->cell_h();
        fog.filter_reinforce_circles(player, raw, battle.reinforce_source.circles);
    };

    render::SnapshotExchange exchange;
    auto publish_tick = [&](uint64_t gen, uint64_t mode, uint64_t tick, int32_t player) {
        auto snap = std::make_shared<render::SimSnapshot>();
        snap->tick = tick;
        snap->mode = objects::ModeKind::Space;
        snap->fog = render::fog_frame_input(fog.render_view(player));
        CHECK(snap->fog && snap->fog->reinforce.empty());  // hidden ticks never copy a full reinforce mask

        render::PublishedSnapshot pub;
        pub.snapshot = snap;
        pub.reinforce_overlay = render::capture_reinforce_overlay(battle, player);
        pub.timing.generation = gen;
        pub.timing.mode_instance = mode;
        pub.timing.tick = tick;
        exchange.publish(std::move(pub));
    };

    // Mirrors BattleView::set_space_reinforcement_overlay + BattleView::pre_frame (CPU side).
    render::FogRenderer fog_renderer;
    render::FogSyncKey fog_sync;
    render::ReinforceMaskCache reinforce_mask;
    uint64_t fog_builds = 0;
    auto pre_frame_step = [&](const game::BattleOverlayFrame& ov) {
        if (fog_renderer.space_reinforce() != ov.space_reinforcement) {
            fog_renderer.set_space_reinforce(ov.space_reinforcement);
            fog_sync.reset();
        }
        const auto held = exchange.acquire();
        const auto p = held.snapshots();
        if (!p.curr) return;
        const auto& timing = held.curr->timing;
        if (fog_sync.matches(timing.generation, timing.mode_instance, p.curr->tick, held.published)) return;
        fog_sync.set(timing.generation, timing.mode_instance, p.curr->tick, held.published);
        if (p.curr->fog) {
            const bool want = fog_renderer.space_reinforce();
            reinforce_mask.update(timing.generation, timing.mode_instance, held.curr->reinforce_overlay.get(), want);
            CHECK(fog_renderer.build(reinforce_mask.fog_input_for(*p.curr->fog, want), true));
            ++fog_builds;
        }
    };

    // Tick 1 published while overlay is OFF.
    sync_stub_source(true, 0);
    publish_tick(1, 1, 1, 0);
    const auto& f0 = state.frame(picks, hud, {.battle = true, .space = true}, 10.0);
    CHECK(!f0.space_reinforcement);
    pre_frame_step(f0);
    CHECK(!fog_renderer.stats().reinforce_sampled);
    CHECK(reinforce_mask.stats().rebuilds == 0 && reinforce_mask.stats().hidden_skips == 1);
    CHECK(fog_builds == 1);

    // Pause simulation (ZERO ticks elapsed! exchange.published() stays 1): toggle OFF -> ON -> redraw -> OFF -> ON.
    const uint64_t pub_before_pause = exchange.published();
    game::TargetingContext ctx;
    ctx.view = &battle;
    ctx.player = 0;
    picks.begin_drop(ctx, 13);
    const auto& f_on1 = state.frame(picks, hud, {.battle = true, .space = true}, 10.1);
    CHECK(f_on1.space_reinforcement);
    pre_frame_step(f_on1);
    CHECK(exchange.published() == pub_before_pause);  // zero ticks!
    CHECK(fog_renderer.stats().reinforce_sampled);
    CHECK(reinforce_mask.stats().rebuilds == 1 && reinforce_mask.stats().hits == 0);
    CHECK(fog_builds == 2);

    // Exact cell-for-cell agreement with FogOfWar::reinforce_overlay.
    std::vector<uint8_t> expected;
    CHECK(fog.reinforce_overlay(0, raw, expected));
    CHECK(reinforce_mask.mask().size() == expected.size());
    CHECK(std::equal(reinforce_mask.mask().begin(), reinforce_mask.mask().end(), expected.begin(), expected.end()));

    // Second draw frame while still paused and visible: FogSyncKey skips work completely.
    pre_frame_step(f_on1);
    CHECK(fog_builds == 2 && reinforce_mask.stats().rebuilds == 1);

    // Toggle ON -> OFF while paused (still zero ticks!): regular fog restored immediately.
    picks.escape();
    const auto& f_off = state.frame(picks, hud, {.battle = true, .space = true}, 10.2);
    CHECK(!f_off.space_reinforcement);
    pre_frame_step(f_off);
    CHECK(exchange.published() == pub_before_pause);
    CHECK(!fog_renderer.stats().reinforce_sampled);
    CHECK(fog_builds == 3 && reinforce_mask.stats().rebuilds == 1);

    // Toggle OFF -> ON again while STILL paused: cache HIT (zero rasterization!), accurate mask shown immediately.
    picks.begin_drop(ctx, 13);
    const auto& f_on2 = state.frame(picks, hud, {.battle = true, .space = true}, 10.3);
    CHECK(f_on2.space_reinforcement);
    pre_frame_step(f_on2);
    CHECK(exchange.published() == pub_before_pause);
    CHECK(fog_renderer.stats().reinforce_sampled);
    CHECK(reinforce_mask.stats().rebuilds == 1 && reinforce_mask.stats().hits == 1);
    CHECK(std::equal(reinforce_mask.mask().begin(), reinforce_mask.mask().end(), expected.begin(), expected.end()));

    // Tick 2 with zero blockers (valid == true, circles.empty()) -> all cells 0xFF, reinforce_sampled == true.
    raw.clear();
    sync_stub_source(true, 0);
    publish_tick(1, 1, 2, 0);
    pre_frame_step(f_on2);
    CHECK(fog_renderer.stats().reinforce_sampled);
    CHECK(reinforce_mask.has_mask() && reinforce_mask.stats().rebuilds == 2);
    CHECK(std::all_of(reinforce_mask.mask().begin(), reinforce_mask.mask().end(), [](uint8_t v) { return v == 0xFF; }));

    // Tick 3 with unavailable grid (valid == false) -> no stale mask, falls back to normal fog.
    sync_stub_source(false, 0);
    publish_tick(1, 1, 3, 0);
    pre_frame_step(f_on2);
    CHECK(!reinforce_mask.has_mask() && !fog_renderer.stats().reinforce_sampled);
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

    test_space_reinforce_pause_toggle();

    // #1914 (05c)
    {
        game::BattleOverlays local_ov;
        struct Pending {
            uint64_t req_id = 0;
            commands::EventData ev;
            std::vector<uint8_t> bytes;
            bool refuse = false;
        };
        constexpr size_t kInboxLimit = 2;
        std::vector<Pending> deferred;
        std::vector<uint32_t> local_sel;
        uint64_t latest_sel_req = 0;
        uint64_t next_req = 1;
        uint32_t voice_requests = 0;

        auto encode = [](const commands::EventData& ev) {
            std::vector<uint8_t> b;
            commands::encode_payload(ev, b);
            return b;
        };
        auto submit_held = [&](commands::EventData ev, bool voice, double now, bool refuse = false) -> uint64_t {
            const std::vector<uint8_t> before = encode(ev);
            if (ev.type() == commands::EventType::Select) {
                local_sel = ev.ids("ids");
                latest_sel_req = next_req;
            }
            if (voice) ++voice_requests;
            local_ov.on_local_order(ev, now);
            CHECK(encode(ev) == before);  // local feedback never alters command bytes
            const uint64_t id = next_req++;
            if (deferred.size() < kInboxLimit) deferred.push_back({id, std::move(ev), before, refuse});
            return id;
        };

        // Single-click Select with admission held: rapid flash + 1 voice request fire on input frame t=10.0.
        const uint64_t req1 = submit_held(commands::ev::select({7, 9}), /*voice=*/true, 10.0);
        const auto& f10 = local_ov.frame(picks, hud, {.battle = true, .selection_visible = true, .selection = local_sel}, 10.0);
        CHECK(f10.pulses.contains(7) && f10.pulses.at(7).start == 10.0 && f10.pulses.at(7).repeats == 3);
        CHECK(f10.pulses.contains(9) && f10.pulses.at(9).start == 10.0 && f10.pulses.at(9).repeats == 3);
        CHECK(voice_requests == 1);

        // Double-click Select (voice == false): rapid flash still fires on input frame, voice suppressed.
        const uint64_t req2 = submit_held(commands::ev::select({11}), /*voice=*/false, 10.05, /*refuse=*/true);
        const auto& f1005 = local_ov.frame(picks, hud, {.battle = true, .selection_visible = true, .selection = local_sel}, 10.05);
        CHECK(f1005.pulses.contains(11) && f1005.pulses.at(11).start == 10.05);
        CHECK(voice_requests == 1);

        // Full inbox (3rd order exceeds kInboxLimit=2): newer selection {15} flashes on input frame, inbox refuses.
        const uint64_t req3 = submit_held(commands::ev::select({15}), /*voice=*/true, 10.10);
        CHECK(deferred.size() == kInboxLimit && req3 == latest_sel_req && voice_requests == 2);

        // Advance time past rapid flash expiry (t=11.0), then drain deferred acknowledgements / refusals:
        // NO replay of rapid flash or voice, and late ack of req1 must not overwrite newer local selection {15}.
        (void)local_ov.frame(picks, hud, {.battle = true, .selection_visible = true, .selection = local_sel}, 11.0);
        for (const Pending& p : deferred) {
            CHECK(encode(p.ev) == p.bytes);
            if (!p.refuse && p.req_id == latest_sel_req && p.ev.type() == commands::EventType::Select)
                local_sel = p.ev.ids("ids");
        }
        (void)req1;
        (void)req2;
        deferred.clear();
        const auto& f11 = local_ov.frame(picks, hud, {.battle = true, .selection_visible = true, .selection = local_sel}, 11.0);
        CHECK(f11.pulses.empty());
        CHECK(voice_requests == 2);
        CHECK(local_sel.size() == 1 && local_sel.front() == 15);
    }

    // #1934: Published land overlays (ground tints, ability/shield light pulses, land reinforce regions) + published radar deltas.
    {
        game::BattleOverlays ov;
        ui::HudConstants hconsts;
        hconsts.good_ground_tint = {0, 255, 0, 255};
        hconsts.high_ground_tint = {0, 200, 255, 255};
        hconsts.infantry_ground_tint = {255, 220, 0, 255};

        game::PublishedOverlayRadarBatch batch;
        game::PublishedAbilityLightEvent ev;
        ev.serial = 4;
        ev.owner_id = 31;
        ev.owner_pulse.type = 1;
        ev.owner_pulse.duration = 0.5f;
        ev.owner_pulse.c1[0] = 2.0f;
        ev.target_id = 32;
        ev.target_pulse.type = 1;
        ev.target_pulse.duration = 0.5f;
        ev.target_pulse.c1[1] = 2.0f;
        batch.ability_lights.push_back(ev);
        batch.shield_flash_victims.push_back(33);

        game::PublishedGroundTintStatus gt;
        gt.id = 40;
        gt.status.surface = 12;  // Good ground
        gt.status.surface_icon_keep = false;
        batch.ground_tints.push_back(gt);

        ov.effects(batch.ability_lights, batch.shield_flash_victims, 20.0);
        ov.ground_tints(batch.ground_tints, hconsts, 20.0);
        const auto& fr = ov.frame(picks, hconsts, {.battle = true, .space = false}, 20.0);
        CHECK(fr.pulses.contains(31) && fr.pulses.contains(32) && fr.pulses.contains(33));
        CHECK(fr.pulses.contains(40) && fr.pulses.at(40).type == 5);  // Continuous_Smooth_Pulse ground tint

        // Duplicate serial does not replay ability light after expiry.
        ov.effects(batch.ability_lights, {}, 21.0);
        const auto& fr2 = ov.frame(picks, hconsts, {.battle = true, .space = false}, 21.0);
        CHECK(!fr2.pulses.contains(31) && !fr2.pulses.contains(32));

        // Published radar deltas (death ping, capture begin & end transitions, gravity on/off, story blip).
        batch.radar.deaths.push_back({100.0f, 200.0f, true, true});
        batch.radar.capture_points_enabled = true;
        batch.radar.capture_points.push_back({50, 1, 0, 0.25f, 150.0f, 250.0f, true, "Default_Control_Point_Transition"});
        batch.radar.capture_owners.push_back({50, 1, 150.0f, 250.0f, "Test_Capture_End"});
        batch.radar.gravity.push_back({60, true, 300.0f, 400.0f});
        batch.radar.blips.push_back({"obj_blip", 50.0f, 60.0f, true});
        CHECK(batch.retained_bytes() > 0);

        game::RadarFeed rfeed;
        game::BattleObservers obs;
        ui::RadarSettings rset;
        rfeed.battle_tick(batch.radar, rset, obs.radar_events);
        CHECK(rfeed.death_pings() == 1 && rfeed.transition_pings() == 1 && rfeed.holds_gravity_event(60));
        CHECK(obs.radar_events.marker_names().size() == 1);
        obs.capture_changes(batch.radar, [](int32_t owner) { return owner == 1; }, 0, rset);
        const size_t before_flip = obs.radar_events.items().size();
        batch.radar.capture_owners[0].owner = 0;  // enemy -> friendly flip triggers end_event!
        obs.capture_changes(batch.radar, [](int32_t owner) { return owner == 1; }, 0, rset);
        CHECK(obs.radar_events.items().size() == before_flip + 1);
    }

    return test::report("alamo_game_battle_overlay_tests");
}
