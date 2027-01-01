// #1514, #1917. Drive ticks and frames independently. No GPU or game data.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <vector>

#include "../app/battle_capture.hpp"
#include "../app/battle_overlays.hpp"
#include "../app/demo_subject.hpp"
#include "alamo/game/battle_notice_batch.hpp"
#include "alamo/game/battle_observers.hpp"
#include "alamo/game/hud_feeds.hpp"
#include "alamo/game/radar_feed.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/object_types.hpp"
#include "alamo/render/fog_view.hpp"
#include "alamo/render/reinforce_mask.hpp"
#include "alamo/render/sim_snapshot.hpp"
#include "alamo/render/snapshot_exchange.hpp"
#include "alamo/tactical/abilities/special_ability.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#include "alamo/tactical/fog/fog_of_war.hpp"
#include "alamo/tactical/tree_set.hpp"
#include "alamo/test/memory_files.hpp"
#include "alamo/test/stub_battle_view.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"
#include "alamo/ui/hud_font.hpp"
#include "alamo/ui/hud_sim_bridge.hpp"
#include "alamo/ui/hud_world.hpp"

using ::alamo::test::g_fail;
using namespace alamo;


// #1846: a company marker can still have a model and a live id after it leaves the battlefield.
static void test_land_demo_subject() {
    const tactical::Aabb bounds{{0, 0, 0}, {5000, 5000, 0}};
    render::SnapshotObject unit;
    unit.flags = render::kSnapDrawable;
    unit.position = {2550, 2450, 250};
    CHECK(alamo_game_app::land_demo_subject(unit, bounds));
    unit.position = {-910, -940, 35};
    CHECK(!alamo_game_app::land_demo_subject(unit, bounds));
    unit.position = {2500, 5001, 0};
    CHECK(!alamo_game_app::land_demo_subject(unit, bounds));
    unit.position = {2500, 5000, 0};
    CHECK(alamo_game_app::land_demo_subject(unit, bounds));
    unit.flags |= render::kSnapCorpse;
    CHECK(!alamo_game_app::land_demo_subject(unit, bounds));
}

// #2262: the space weapon button finds the local player's planetary gun in the store (it has no space model, so no
// snapshot object): the first ready one, else the first; the hotkey skips a station.
static void test_pick_space_weapon() {
    test::MemoryFiles files;
    files.add_object_types(
              "<Objects><SpecialStructure Name=\"Gun\"><Land_Model_Name>gun.alo</Land_Model_Name>"
              "<Special_Weapon_Index>1</Special_Weapon_Index><Special_Weapon_Target_Action_Index>1</Special_Weapon_Target_Action_Index>"
              "</SpecialStructure><SpaceUnit Name=\"Station\"/></Objects>");
    objects::ObjectTypeDatabase raw;
    objects::GameObjectTypes types;
    CHECK(raw.load(files) && types.build(raw, &files));
    objects::ObjectStore store(objects::ModeKind::Space, objects::StoreKind::Primary, types);
    const auto make = [&](const char* type, int32_t owner) {
        objects::SpawnParams sp;
        sp.type = types.resolve_name(type);
        sp.owner = owner;
        return store.id(store.create(sp));
    };
    const objects::ObjectId enemy = make("Gun", 1), station = make("Station", 0), first = make("Gun", 0), second = make("Gun", 0);
    test::StubBattleView view;
    for (const objects::ObjectId id : {enemy, first, second}) {
        view.units[id].sw_kinds = tactical::abilities::kSwSpecialWeapon;
        view.units[id].sw_readiness = id == first ? 0.5f : 1.0f;
    }
    game::SpaceWeaponPick p = game::pick_space_weapon(view, store, 0, false);
    CHECK(p.id == static_cast<uint32_t>(second) && p.icon == 1 && p.ready == 1.0f && !p.station);
    CHECK(p.pointer == game::special_weapon_pointer_index(1));
    view.units[second].sw_readiness = 0.25f;
    CHECK(game::pick_space_weapon(view, store, 0, false).id == static_cast<uint32_t>(first));
    view.units[station].combat = true;
    view.units[station].station_weapon = 1.0f;
    p = game::pick_space_weapon(view, store, 0, false);
    CHECK(p.id == static_cast<uint32_t>(station) && p.station && p.icon == 2);
    CHECK(game::pick_space_weapon(view, store, 0, true).id == static_cast<uint32_t>(first));
    store.destroy(store.find(first));
    CHECK(game::pick_space_weapon(view, store, 0, true).id == static_cast<uint32_t>(second));
    CHECK(game::pick_space_weapon(view, store, 2, false).id == 0 && game::pick_space_weapon(view, store, -1, false).id == 0);
}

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

    // 3. A minimized window takes what is committed; the draw after it does not replay.
    {
        game::OrderedBattleNoticeStream s(8);
        game::BattleNoticeCursor cur;
        uint64_t c2 = 0;
        CHECK(s.publish(make_tick(1)) == game::NoticePublishStatus::Ok);
        CHECK(s.publish(make_tick(2), &c2) == game::NoticePublishStatus::Ok);
        std::vector<game::BattleNotice> pumped;
        CHECK(cur.consume(s, s.committed_cursor(), [&](const game::BattleNotice& n) { pumped.push_back(n); }) == 3);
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

// #1839 (0x396470 [H]): a ship that dies with its hardpoints shows the lower of its hull and hardpoint fractions. The live
// combat values are followed frame by frame to the bar WorldHud draws.
static void health_bar_follows_hardpoints() {
    namespace cb = tactical::combat;
    cb::CombatData cd;
    cb::HardpointDesc part;
    part.health = 100.0f;
    part.destroyable = part.targetable = true;
    part.repair_amount_per_frame = 25.0f;
    cd.hardpoints = {part};
    cb::UnitDesc ship;
    ship.tactical_health = 1000.0f;
    ship.radius = 50.0f;
    ship.hardpoints = {0, 0};
    ship.destroy_when_all_hardpoints_destroyed = true;
    cb::UnitDesc hull_only = ship;  // the same parts on a type that outlives them
    hull_only.destroy_when_all_hardpoints_destroyed = false;
    cb::UnitDesc plain = ship;
    plain.hardpoints.clear();
    cd.units = {ship, hull_only, plain};
    cb::CombatConfig cfg;
    cfg.object_max_health_multiplier = cfg.hardpoint_health_multiplier = 1.0f;
    cb::CombatSystem combat(cd, cfg, {cb::PlayerInfo{}, cb::PlayerInfo{}});
    SimRng rng{7u};
    tactical::TreeSet trees(2);
    for (int32_t id = 1; id <= 3; ++id) {
        cb::UnitSpawn sp;
        sp.id = id;
        sp.desc = static_cast<uint32_t>(id - 1);
        sp.owner = 0;
        sp.position = {static_cast<float>(id) * 200.0f, 0.0f, 0.0f};
        CHECK(combat.add_unit(sp, 1, rng));
    }

    const auto doc = data::XmlDocument::parse(R"(<CommandBarComponents>
      <CommandBarComponent Name="st_health"><Type>Bar</Type><Max_Bar_Level>1</Max_Bar_Level><Smooth_Bar>True</Smooth_Bar>
        <Bar_Overlay_Name>fill.tga fill.tga</Bar_Overlay_Name></CommandBarComponent>
    </CommandBarComponents>)", "bar.xml");
    ui::ComponentTable table;
    table.parse(doc.root());
    ui::TextureAtlas atlas;
    atlas.texture_width = atlas.texture_height = 128;
    atlas.add({"fill.tga", 0, 0, 100, 6, true});
    const auto rasterizer = ui::make_box_rasterizer();
    ui::FontCache fonts(*rasterizer);
    ui::WorldHud hud;
    hud.bind(table);
    const ui::HudCanvas canvas = ui::HudCanvas::make(1024, 768);
    ui::WorldHudContext ctx;
    ctx.canvas = &canvas;
    ui::CameraParams camera;
    camera.eye = {400.0f, 0.0f, 2000.0f};
    camera.target = {400.0f, 0.0f, 0.0f};
    camera.up = {0.0f, 1.0f, 0.0f};
    camera.fov_x = 0.9599311f;
    camera.znear = 10.0f;
    camera.zfar = 7000.0f;
    ctx.view = ui::make_view(camera, 1024, 768);
    std::vector<ui::HudTypeInfo> types(1);
    types[0].gui_bracket_size = 0;

    test::StubBattleView view;
    view.combat = &combat;
    render::SimSnapshot previous;
    // One simulation tick's snapshot, drawn half way from the last one and then settled: the bars as fractions.
    const auto drawn = [&](float alpha) {
        render::SimSnapshot current;
        for (int32_t id = 1; id <= 3; ++id) {
            render::SnapshotObject o;
            o.id = id;
            o.type = 0;
            o.owner = 0;
            o.position = {static_cast<float>(id) * 200.0f, 0.0f, 0.0f};
            current.objects.push_back(o);
        }
        render::apply_battle_state(view, current, nullptr, nullptr);
        render::InterpolatedFrame frame;
        render::interpolate(previous.objects.empty() ? nullptr : &previous, std::make_shared<const render::SimSnapshot>(current), alpha, render::InterpMode::Smooth, frame);
        if (alpha == 1.0f) previous = current;
        const std::vector<uint32_t> selection{1, 2, 3};
        std::vector<ui::HudUnit> units;
        ui::hud_units_from_frame(frame, [](const auto&) { return materials::float4{1.0f, 1.0f, 1.0f, 1.0f}; }, selection, {}, 0, {}, units);
        std::array<float, 3> bars{};
        for (size_t i = 0; i < units.size() && i < bars.size(); ++i) {
            ui::HudDrawList dl;
            hud.build(ctx, std::span<const ui::HudUnit>(&units[i], 1), types, atlas, fonts, dl, nullptr);
            for (const ui::HudQuad& q : dl.items(0, ui::HudList::Alpha))
                if (q.page == ui::kHudPageAtlas) bars[i] = (q.max.x - q.min.x) / 100.0f;
        }
        return bars;
    };
    const auto shows = [](const std::array<float, 3>& bars, float a, float b, float c) {
        const bool ok = std::fabs(bars[0] - a) < 1e-3f && std::fabs(bars[1] - b) < 1e-3f && std::fabs(bars[2] - c) < 1e-3f;
        if (!ok) std::printf("bars %.3f %.3f %.3f, wanted %.3f %.3f %.3f\n", bars[0], bars[1], bars[2], a, b, c);
        return ok;
    };
    CHECK(shows(drawn(1.0f), 1.0f, 1.0f, 1.0f));
    for (int32_t id : {1, 2}) combat.set_hardpoint_health(id, 0, 50.0f);  // one part hit, the hull untouched
    CHECK(combat.health(1) == 1000.0f);
    CHECK(shows(drawn(0.5f), 0.875f, 1.0f, 1.0f));
    CHECK(shows(drawn(1.0f), 0.75f, 1.0f, 1.0f));
    for (int32_t id : {1, 2, 3}) combat.set_health(id, 600.0f);  // then the hull, now the lower one
    CHECK(shows(drawn(1.0f), 0.6f, 0.6f, 0.6f));
    for (int32_t id : {1, 2, 3}) combat.set_health(id, 1000.0f);
    CHECK(combat.add_hardpoint_repairer(1, 0, 0));
    uint32_t tick = 1;
    combat.tick(tick++, trees, rng, serial_for);
    CHECK(shows(drawn(1.0f), 0.875f, 1.0f, 1.0f));
    combat.tick(tick++, trees, rng, serial_for);
    const float hull = combat.health(1) / 1000.0f;  // the hull and hardpoint coupling took a little of it meanwhile
    CHECK(combat.hardpoint_health(1, 0) == 100.0f && hull > 0.99f);
    CHECK(shows(drawn(1.0f), hull, 1.0f, 1.0f));
}

// #1841: an own cloaked ship is drawn, clicked, boxed and shown in the command bar like any other; an enemy's is not there.
static void test_cloaked_ship_is_no_wreck() {
    constexpr uint32_t kOwn = 7, kEnemy = 8;
    test::StubBattleView battle;
    battle.fog_on = true;
    battle.enemies.push_back({0, 1});
    render::SimSnapshot snap;
    game::PublishedPickView picks;
    picks.space = true;
    picks.local_player = 0;
    picks.hostile_players = {1};
    for (const uint32_t id : {kOwn, kEnemy}) {
        const auto oid = static_cast<objects::ObjectId>(id);
        battle.unit(oid).stealthed = true;
        battle.looks[oid].stealth_applied = true;
        render::SnapshotObject& o = snap.objects.emplace_back();
        o.id = oid;
        o.owner = id == kOwn ? 0 : 1;
        o.position = {id == kOwn ? 0.0f : 300.0f, 0.0f, 0.0f};
        o.fade = 1.0f;
        o.flags = render::kSnapDrawable;
        game::PublishedPickObject& p = picks.objects.emplace_back();
        p.id = id;
        p.owner = o.owner;
        p.alive = p.active = p.selectable = true;
        p.enemy_to_local = id == kEnemy;
        p.stealthed = true;
        p.sphere.radius = 40.0f;
    }
    render::apply_battle_state(battle, snap);
    render::apply_battle_fog(battle, 0, snap);
    const auto poses = game::displayed_poses_from_objects(snap.objects);
    CHECK(poses.size() == 2 && poses[0].visible && !poses[1].visible);

    ui::CameraParams cp;
    cp.eye = {0.0f, -2000.0f, 0.0f};
    cp.zfar = 10000.0f;
    const ui::View view = ui::make_view(cp, 800, 600);
    const auto click = [&](float x) {
        return game::pick_displayed_world(picks, poses, view, {{x, -2000.0f, 0.0f}, {0.0f, 4000.0f, 0.0f}, 1.0f});
    };
    CHECK(click(0.0f) && click(0.0f)->id == kOwn && !click(300.0f));
    CHECK(game::box_select_displayed(picks, poses, view, {0, 0, 800, 600}) == std::vector<uint32_t>{kOwn});

    render::InterpolatedFrame frame;
    frame.objects = snap.objects;
    std::vector<ui::HudUnit> units;
    const std::vector<uint32_t> selection = {kOwn};
    ui::hud_units_from_frame(frame, [](const auto&) { return materials::float4{1.0f, 1.0f, 1.0f, 1.0f}; }, selection, {}, 0, {}, units);
    const auto portraits = ui::group_selection(units);
    CHECK(portraits.size() == 1 && portraits[0].ids == selection);
}

// #2284: what a recall and Select All will select, before the simulation runs: the living members the player still owns; a squad's
// container decides for its members.
void test_predicted_selection() {
    game::PublishedPickView view;
    view.local_player = 0;
    const auto add = [&](uint32_t id, bool select_all, uint32_t squad = 0) -> game::PublishedPickObject& {
        game::PublishedPickObject o;
        o.id = id;
        o.owner = 0;
        o.alive = o.active = true;
        o.select_all = select_all;
        if (squad) o.squad_container = static_cast<objects::ObjectId>(squad);
        return view.objects.emplace_back(o);
    };
    add(1, true);
    add(2, false);  // a station
    add(3, true).owner = 1;
    add(4, true).alive = false;
    add(5, true);  // a squadron's container and its fighters
    add(6, false, 5);
    add(7, false, 5);
    add(8, true).contained = true;
    view.control_groups[1] = {1, 3, 4, 6};
    using Ids = std::vector<uint32_t>;
    game::SelectionReconciler local;
    const auto after = [&](const commands::EventData& ev) { return game::predicted_selection(ev, &view, local); };
    CHECK(after(commands::ev::select({9})) == Ids{9});
    CHECK(after(commands::ev::select_all()) == (Ids{1, 5, 6, 7}));
    CHECK(after(commands::ev::control_group(1, false)) == (Ids{1, 6}));
    CHECK(after(commands::ev::control_group(2, false)) == Ids{});
    CHECK(!after(commands::ev::control_group(1, true)) && !after(commands::ev::stop()));
    local.on_local_group(1, 1, {2, 7});  // assigned in this pause
    CHECK(after(commands::ev::control_group(1, false)) == (Ids{2, 7}));
}

ALAMO_TEST_MAIN("alamo_game_battle_overlay_tests") {
    test_predicted_selection();
    health_bar_follows_hardpoints();
    test_cloaked_ship_is_no_wreck();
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
    {  // #1824: the dragged reserve's models reach the renderer with a facing and a tint, and leave with the pick
        test::MemoryFiles files;
        files.add_object_types("<Drop><SpaceUnit Name=\"Ship\"/></Drop>");
        objects::ObjectTypeDatabase raw;
        objects::GameObjectTypes types;
        CHECK(raw.load(files) && types.build(raw));
        battle.player(0).reserves = {{13, 0}};
        battle.player(0).drop_yaw = 90.0f;
        ctx.types = &types;
        ctx.space = true;
        game::TargetingInput in;
        in.ray = {{40.0f, 50.0f, 1000.0f}, {0.0f, 0.0f, -2000.0f}, 1.0f};
        game::TargetingQueries q;
        q.good = {0, 128, 0, 128};
        q.drop_ok = [](objects::ObjectId, float, float) { return true; };
        (void)picks.update_world(ctx, in, q);
        const auto& shown = state.frame(picks, hud, {.battle = true, .space = true}, 4.5).drop_models;
        CHECK(shown.size() == 1 && shown[0].type == 0 && shown[0].owner == 0 && shown[0].facing.y == 1.0f);
        CHECK(shown.size() == 1 && shown[0].light_scale.y > 0.7f && shown[0].light_scale.x == 0.0f && shown[0].light_scale.w == 1.0f);
    }
    picks.escape();
    CHECK(state.frame(picks, hud, {.battle = true, .space = true}, 5).drop_models.empty());
    const auto& clear = state.frame(picks, hud, {.battle = true, .space = true}, 5);
    CHECK(!clear.space_reinforcement && clear.heal_selection.empty());
    test_land_demo_subject();
    test_pick_space_weapon();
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
