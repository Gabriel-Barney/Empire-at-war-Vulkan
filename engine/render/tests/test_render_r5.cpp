// alamo_render_r5_tests - Phase 4 R3 / R4 / R5 render-side additions (no framework; non-zero exit on failure).
//   * R5 fog: state -> intensity rules (f, r, fade-in, regrow), FogRenderer border / blur / palettes (land, setup,
//     space), upload-on-change, disabled / invalid inputs; a real tactical FogOfWar grid (reveal, decay window)
//     -> render view -> texels; snapshot plumbing (fog copy, digest, kSnapFogHidden, hardpoint events)
//   * R5 SimInstanceBuilder: HideWhenFogged fade over ticks, hardpoint events in event order, R4 alt passed, R3
//     per-bone visibility from an AnimPoseCache of a synthetic clip with visibility bits
//   * R5 decorations: SurfaceFX / TerrainDecalFX parsing (synthetic + shipped data), surface types, runtime decal
//     spawn rules (height, coverage, fade, cap, determinism), SimDecorations tracks + scorch marks from frames
//   * GPU (skipped without a Vulkan 1.3 device; 0 validation messages): R4 _ALT swap per instance (pixels);
//     real data (ALAMO_FOC_DATA): _MP_LAND_ENDOR with a sim FogOfWar grid, scorch decals and a unit track,
//     PNGs written to the build directory (r5_endor_fog.png, r5_endor_nofog.png, r5_endor_decals.png)
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/assets/asset_cache.hpp"
#include "alamo/core/file_provider.hpp"
#include "alamo/core/log.hpp"
#include "alamo/jobs/job_system.hpp"
#include "alamo/materials/params.hpp"
#include "alamo/objects/type_fields.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/render/blob_shadows.hpp"
#include "alamo/render/fog_view.hpp"
#include "alamo/render/reinforce_mask.hpp"
#include "alamo/render/snapshot_exchange.hpp"
#include "alamo/render/lod.hpp"
#include "alamo/render/map_scene.hpp"
#include "alamo/render/object_appearance.hpp"
#include "alamo/render/pipelines.hpp"
#include "alamo/render/png.hpp"
#include "alamo/render/renderer.hpp"
#include "alamo/render/scene_anim.hpp"
#include "alamo/render/sim_decorations.hpp"
#include "alamo/render/sim_session.hpp"
#include "alamo/render/sim_snapshot.hpp"
#include "alamo/render/sim_view.hpp"
#include "alamo/render/battle_frame.hpp"
#include "alamo/data/game_database.hpp"
#include "alamo/render/surface_fx.hpp"
#include "alamo/rhi/rhi.hpp"
#include "alamo/vfs/vfs.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"
#include "alamo/render/test/gpu.hpp"
#ifdef ALAMO_R5_HAVE_FOG
#include "alamo/tactical/fog/fog_of_war.hpp"
#endif
#ifdef ALAMO_R5_HAVE_ANIM
#include "alamo/anim/anim_behaviors.hpp"
#include "alamo/anim/anim_state.hpp"
#include "alamo/render/anim/anim_pose_cache.hpp"
#endif

using namespace alamo;
namespace fs = std::filesystem;

using ::alamo::test::g_fail;

using ::alamo::test::env_or_empty;

static std::span<const uint8_t> bytes_of(std::string_view s) { return {reinterpret_cast<const uint8_t*>(s.data()), s.size()}; }

// ------------------------------------------------------------------------------------------- fog (CPU)
static render::FogFrameInput fog_input(uint32_t w, uint32_t h, uint8_t state, uint8_t fade = 0) {
    render::FogFrameInput f;
    f.valid = true;
    f.width = w;
    f.height = h;
    f.x0 = 0;
    f.y0 = 0;
    f.x1 = 15.0f * static_cast<float>(w);
    f.y1 = 15.0f * static_cast<float>(h);
    f.cell_w = f.cell_h = 15.0f;
    f.state.assign(static_cast<size_t>(w) * h, state);
    f.fade.assign(static_cast<size_t>(w) * h, fade);
    f.frame = 100;
    f.last_decay = 99;  // f = 0
    f.regrow_step = 21;
    return f;
}

static void test_fog_rules() {
    CHECK(render::fog_frames_since_decay(100, 99) == 0);
    CHECK(render::fog_frames_since_decay(100, 95) == 4);
    CHECK(render::fog_frames_since_decay(200, 10) == 15);
    CHECK(render::fog_frames_since_decay(5, 5) == 0 && render::fog_frames_since_decay(3, 9) == 0);
    CHECK(render::fog_regrow_per_frame(21) == 1 && render::fog_regrow_per_frame(-1) == 0 && render::fog_regrow_per_frame(40) == 2);
    const auto& table = terrain::fow_intensity_table();
    // Clear (16..238) stays 255, fogged 0 stays 0; the last regrow steps fade; fresh reveals fade in.
    std::vector<uint8_t> out;
    render::FogFrameInput in = fog_input(4, 4, 100);
    CHECK(render::fog_intensity(in, out) && out.size() == 16 && out[0] == 255);
    in = fog_input(4, 4, 0);
    CHECK(render::fog_intensity(in, out) && out[5] == 0);
    in = fog_input(4, 4, 8);
    in.last_decay = 95;  // f = 4, r = 1 -> 8 - 4 = 4
    CHECK(render::fog_intensity(in, out) && out[0] == table[4]);
    in = fog_input(4, 4, 255, 10);  // counted after a decay: 255 - 10 + f(0) = 245
    CHECK(render::fog_intensity(in, out) && out[0] == table[245]);
    in.last_decay = 90;  // f = 9: 254
    CHECK(render::fog_intensity(in, out) && out[0] == table[254]);
    in = fog_input(4, 4, 239, 0);  // first reveal
    CHECK(render::fog_intensity(in, out) && out[0] == table[239] && table[239] < 64);
    // Unusable inputs.
    in = fog_input(4, 4, 100);
    in.state.pop_back();
    CHECK(!in.usable() && !render::fog_intensity(in, out) && out.empty());
    in = fog_input(4, 4, 100);
    in.valid = false;
    CHECK(!in.usable());
    in = fog_input(4, 4, 100);
    in.x1 = in.x0;
    CHECK(!in.usable());
    in = fog_input(4, 4, 100);
    in.render_option = false;
    CHECK(in.usable() && !in.drawn());

    // FogRenderer CPU build: border fogged, blur, land palette (fogged texel = 129 grey, alpha 0 / clear = 254 white).
    render::FogRenderer fr;
    in = fog_input(8, 6, 100);
    CHECK(fr.build(in, false));
    const terrain::FowGrid& g = fr.grid();
    CHECK(g.width() == 8 && g.height() == 6 && fr.processed().size() == 48);
    CHECK(fr.processed()[0] == 0 && fr.processed()[8 * 3 + 4] == 255 && fr.processed()[8 + 1] < 255);  // border / centre / blurred edge
    CHECK(g.texels()[0] == 129 && g.texels()[3] == 0);                                                     // fogged: LandFOWColor 130 -> 129
    const size_t c = (8 * 3 + 4) * 4;
    CHECK(g.texels()[c] == 254 && g.texels()[c + 3] == 254);  // clear: white (i = 255 -> 254)
    CHECK(fr.value_at(15.0f * 4.5f, 15.0f * 6 - 15.0f * 3.5f) == 255 && fr.value_at(1.0f, 1.0f) == 0);
    CHECK(fr.value_at(-100.0f, 0.0f) == 255);  // outside the grid
    CHECK(fr.stats().fogged_cells > 0 && fr.stats().clear_cells > 0);
    // Setup phase palette (SetupPhaseFOWColor 0,130,130,130 -> fog A 130, R 0, G 130, B 130).
    in.setup_phase = true;
    CHECK(fr.build(in, false) && fr.grid().texels()[0] == 0 && fr.grid().texels()[1] == 129 && fr.grid().texels()[3] == 129);
    // Space palette: visible transparent black, fog = SpaceFOWColor (255,255,255,255) -> fogged white opaque-ish.
    in.setup_phase = false;
    CHECK(fr.build(in, true) && fr.grid().texels()[0] == 254 && fr.grid().texels()[3] == 0 && fr.grid().texels()[c + 3] == 0);  // [port] edge fade: border alpha 0
    // GameConstants colours.
    render::FogColors cols;
    const char* gc = "<GameConstants><LandFOWColor>10,20,30,40</LandFOWColor><SpaceFOWColor>1, 2, 3</SpaceFOWColor></GameConstants>";
    CHECK(render::parse_fog_colors(bytes_of(gc), cols));
    CHECK(cols.land_fog == terrain::pack_fow_color(10, 20, 30, 40) && cols.space_fog == terrain::kSpaceFowColor);
    {  // #734 SpaceFOWHeight (0x4d7d10 / 0x4d8de0): the space fog plane's z (FoC -80)
        // ledger: verifies GameConstants.SpaceFOWHeight
        CHECK(cols.space_fow_height == terrain::kSpaceFowHeight && terrain::kSpaceFowHeight == -80.0f);
        render::FogColors hc;
        CHECK(render::parse_fog_colors(bytes_of("<GameConstants><SpaceFOWHeight> -120.5 </SpaceFOWHeight></GameConstants>"), hc));
        CHECK(hc.space_fow_height == -120.5f);
        CHECK(render::parse_fog_colors(bytes_of("<GameConstants><SpaceFOWHeight>low</SpaceFOWHeight></GameConstants>"), hc));
        CHECK(hc.space_fow_height == -120.5f);  // malformed: kept
    }
    CHECK(!render::parse_fog_colors(bytes_of("not xml"), cols));
    std::printf("fog rules: OK (fogged texel %u, clear %u)\n", g.texels()[0], g.texels()[c]);
}

#ifdef ALAMO_R5_HAVE_FOG
// A real sim grid: reveal, decay window, render view -> FogFrameInput -> texels.
static void test_fog_sim_grid() {
    tactical::fog::FogOfWar fog;
    tactical::fog::FogSetup setup;
    setup.mode = tactical::fog::FogMode::Land;
    setup.box = {0.0f, 0.0f, 1500.0f, 1200.0f};
    setup.players = {{0, true, true}, {1, true, false}};
    fog.start(setup);
    tactical::fog::FogObject unit;
    unit.owner = 0;
    unit.x = 750.0f;
    unit.y = 600.0f;
    unit.sight_range = 200.0f;
    uint32_t frame = 1;
    fog.set_frame(frame);
    fog.source_service(7, unit);
    auto view_at = [&](uint32_t f) {
        fog.decay_step(f);
        return render::fog_frame_input(fog.render_view(0));
    };
    std::shared_ptr<const render::FogFrameInput> in;
    for (; frame <= 32; ++frame) {
        in = view_at(frame);
        fog.source_service(7, unit);
    }
    CHECK(in && in->usable() && in->width == 100 && in->height == 80 && in->player == 0);
    render::FogRenderer fr;
    CHECK(fr.build(*in, false));
    // Right after a decay the fresh cells render at table[255 - fade] (fade-in over the next frames, DECORATIONS 2.3).
    CHECK(fr.value_at(750.0f, 600.0f) >= 200 && fr.value_at(100.0f, 100.0f) == 0);
    uint32_t clear0 = 0;
    for (uint8_t v : fr.processed()) clear0 += v >= 200 ? 1u : 0u;
    std::printf("fog sim grid: %ux%u, regrow step %d, %u clear cells while revealed\n", in->width, in->height, in->regrow_step, clear0);
    CHECK(clear0 > 400);
    // The source leaves: the cells stay clear for the 6.4-6.9 s regrow window, then fog (render follows the state).
    fog.source_remove(7);
    uint32_t clear_until = 0;
    for (uint32_t k = 1; k <= 260; ++k) {
        in = view_at(frame + k);
        fr.build(*in, false);
        if (fr.value_at(750.0f, 600.0f) > 0) clear_until = k;
    }
    std::printf("fog sim grid: centre visible for %u frames after the source left\n", clear_until);
    CHECK(clear_until >= 180 && clear_until <= 215);
    CHECK(fr.value_at(750.0f, 600.0f) == 0);
    // Snapshot plumbing: the copy is independent of the grid; digest covers it.
    render::SimSnapshot s;
    const uint64_t d0 = s.digest();
    s.fog = in;
    CHECK(s.digest() != d0);
    render::InterpolatedFrame f;
    render::interpolate(nullptr, std::make_shared<const render::SimSnapshot>(s), 1.0f, render::InterpMode::Original, f);
    CHECK(f.current().fog == s.fog);
}

// #1917 (07a): owner-captured PublishedReinforceOverlay + main-thread ReinforceMaskCache parity, lifecycle & cost.
static void test_reinforce_mask_cache() {
    namespace fw = tactical::fog;

    // Independent reference oracle: iterates every cell and evaluates FogGrid::cell_centre + FogOfWar::reinforce_sample.
    auto ref_sample = [](const fw::FogOfWar& fog, int32_t player, std::span<const fw::PreventionCircle> raw,
                         std::vector<uint8_t>& out) -> bool {
        out.clear();
        const fw::FogGrid* g = fog.started() ? fog.grid(player) : nullptr;
        if (!g) return false;
        out.resize(g->cells());
        for (uint32_t i = 0; i < g->cells(); ++i) {
            float x = 0.0f, y = 0.0f;
            g->cell_centre(i, x, y);
            out[i] = fog.reinforce_sample(player, x, y, raw);
        }
        return true;
    };

    // 1. Alliances & out-of-range owner fallback + top-row orientation + exact-radius strict '<' boundary.
    fw::FogOfWar fog;
    fw::FogSetup setup;
    setup.mode = fw::FogMode::Space;
    setup.box = {0.0f, 0.0f, 1000.0f, 800.0f};  // 10 x 8 cells of 100 x 100
    setup.constants.desired_space_cell_size = 100.0f;
    setup.players = {{0, true, true}, {1, true, false}, {2, true, false}, {3, false, false}};
    fog.start(setup);
    fog.set_relation(0, 1, 0);  // player 1 is allied with 0
    fog.set_relation(0, 2, 1);  // player 2 is enemy of 0

    // Cell centres: col c -> x = 50 + 100*c, row r -> y = 750 - 100*r (row 0 = max-y edge).
    // Exact boundary tests:
    //   * enemy at (250, 450) [col 2, row 3] radius 100: (350, 450) is at distance == 100 (allowed: strict <),
    //     (250, 450) is at distance 0 (blocked).
    //   * enemy at (150, 550) [col 1, row 2] radius 500: (450, 150) [col 4, row 6] is at exact 3-4-5 distance 500 (allowed).
    const std::vector<fw::PreventionCircle> initial_circles = {
        {0, 550.0f, 350.0f, 400.0f},    // self (allied) -> must NOT be published
        {1, 650.0f, 250.0f, 400.0f},    // ally -> must NOT be published
        {2, 250.0f, 450.0f, 100.0f},    // enemy, exact 100-unit boundary
        {-1, 50.0f, 750.0f, 40.0f},     // negative out-of-range owner -> non-allied (top-row col 0, row 0)
        {99, 950.0f, 50.0f, 40.0f},     // high out-of-range owner -> non-allied (bottom-row col 9, row 7)
        {2, 150.0f, 550.0f, 500.0f},    // enemy, exact 3-4-5 right triangle boundary at (450, 150)
    };
    const auto ov0 = render::capture_reinforce_overlay(fog, 0, initial_circles);
    CHECK(ov0 && ov0->valid && ov0->local_player == 0 && ov0->width == 10 && ov0->height == 8);
    CHECK(ov0->circles.size() == 4);  // owners 0 and 1 filtered out; owners 2, -1, 99, 2 kept

    // Out-of-range owner equality fallback: player 99 is allied with owner 99 (p == owner), enemy of all others.
    {
        std::vector<fw::ReinforceBlockerCircle> filtered99;
        fog.filter_reinforce_circles(99, initial_circles, filtered99);
        CHECK(filtered99.size() == 5);  // owner 99 excluded, all other 5 included
    }

    render::ReinforceMaskCache cache;
    // Hidden tick must NOT build or allocate a rasterized mask.
    CHECK(!cache.update(1, 1, ov0.get(), false));
    CHECK(!cache.has_mask() && cache.stats().rebuilds == 0 && cache.stats().hidden_skips == 1);

    // Visible open builds the mask and matches both FogOfWar::reinforce_overlay and the per-cell oracle bit-for-bit.
    CHECK(cache.update(1, 1, ov0.get(), true));
    CHECK(cache.has_mask() && cache.stats().rebuilds == 1 && cache.stats().hits == 0);
    std::vector<uint8_t> ref_mask, fog_mask;
    CHECK(ref_sample(fog, 0, initial_circles, ref_mask));
    CHECK(fog.reinforce_overlay(0, initial_circles, fog_mask));
    CHECK(cache.mask().size() == ref_mask.size());
    CHECK(std::equal(cache.mask().begin(), cache.mask().end(), ref_mask.begin(), ref_mask.end()));
    CHECK(fog_mask == ref_mask);

    // Verify top-row orientation and exact-radius strict '<' points directly.
    CHECK(cache.mask()[0 * 10 + 0] == 0);      // (50, 750) top-left blocked by owner -1
    CHECK(cache.mask()[7 * 10 + 9] == 0);      // (950, 50) bottom-right blocked by owner 99
    CHECK(cache.mask()[7 * 10 + 0] == 0xFF);   // (50, 50) bottom-left clear
    CHECK(cache.mask()[0 * 10 + 9] == 0xFF);   // (950, 750) top-right clear
    CHECK(cache.mask()[6 * 10 + 4] == 0xFF);   // (450, 150): exact 3-4-5 distance 500 == radius -> strict '<' allows it!

    // Also verify single-circle exact-radius boundary (distance == 100 vs nextafter > 100).
    {
        const std::vector<fw::PreventionCircle> exact_r = {{2, 250.0f, 450.0f, 100.0f}};
        const auto ov_eq = render::capture_reinforce_overlay(fog, 0, exact_r);
        render::ReinforceMaskCache c_eq;
        CHECK(c_eq.update(1, 1, ov_eq.get(), true));
        CHECK(c_eq.mask()[3 * 10 + 2] == 0);     // centre (250, 450): dist 0 < 100 -> blocked
        CHECK(c_eq.mask()[3 * 10 + 3] == 0xFF);  // neighbour (350, 450): dist == 100 -> allowed (strict <)
        CHECK(c_eq.mask()[2 * 10 + 2] == 0xFF);  // neighbour (250, 550): dist == 100 -> allowed
        const std::vector<fw::PreventionCircle> eps_r = {{2, 250.0f, 450.0f, std::nextafter(100.0f, 101.0f)}};
        const auto ov_eps = render::capture_reinforce_overlay(fog, 0, eps_r);
        CHECK(c_eq.update(1, 1, ov_eps.get(), true));
        CHECK(c_eq.mask()[3 * 10 + 3] == 0);  // dist 100 < nextafter(100) -> blocked
        CHECK(c_eq.mask()[2 * 10 + 2] == 0);
        std::vector<uint8_t> eps_ref;
        CHECK(ref_sample(fog, 0, eps_r, eps_ref));
        CHECK(std::equal(c_eq.mask().begin(), c_eq.mask().end(), eps_ref.begin(), eps_ref.end()));
    }

    // 2. Paused off -> on -> off -> on (zero ticks elapsed!): cached redraw & re-open hit cache with zero rebuilds.
    const uint64_t rebuilds_before_pause = cache.stats().rebuilds;
    CHECK(cache.update(1, 1, ov0.get(), true));  // cached redraw
    CHECK(cache.stats().rebuilds == rebuilds_before_pause && cache.stats().hits == 1);
    CHECK(!cache.update(1, 1, ov0.get(), false));  // toggle off while paused
    CHECK(cache.stats().rebuilds == rebuilds_before_pause);
    CHECK(cache.update(1, 1, ov0.get(), true));  // toggle back on while paused -> cache hit!
    CHECK(cache.stats().rebuilds == rebuilds_before_pause && cache.stats().hits == 2);
    CHECK(std::equal(cache.mask().begin(), cache.mask().end(), ref_mask.begin(), ref_mask.end()));

    // Verify FogRenderer integration on paused toggle (base FogFrameInput has empty reinforce!).
    auto base_fog = render::fog_frame_input(fog.render_view(0));
    CHECK(base_fog && base_fog->reinforce.empty());
    render::FogRenderer fr;
    fr.set_space_reinforce(false);
    CHECK(fr.build(cache.fog_input_for(*base_fog, false), true) && !fr.stats().reinforce_sampled);
    fr.set_space_reinforce(true);
    CHECK(fr.build(cache.fog_input_for(*base_fog, true), true) && fr.stats().reinforce_sampled);
    fr.set_space_reinforce(false);
    CHECK(fr.build(cache.fog_input_for(*base_fog, false), true) && !fr.stats().reinforce_sampled);

    // 3. Zero circles (valid == true, circles.empty()) vs unavailable grid (valid == false).
    const std::vector<fw::PreventionCircle> only_allies = {{0, 150.0f, 150.0f, 200.0f}, {1, 250.0f, 250.0f, 200.0f}};
    const auto ov_zero = render::capture_reinforce_overlay(fog, 0, only_allies);
    CHECK(ov_zero && ov_zero->valid && ov_zero->circles.empty());
    CHECK(cache.update(1, 1, ov_zero.get(), true));
    CHECK(cache.has_mask() && cache.mask().size() == 80);
    CHECK(std::all_of(cache.mask().begin(), cache.mask().end(), [](uint8_t v) { return v == 0xFF; }));
    fr.set_space_reinforce(true);
    CHECK(fr.build(cache.fog_input_for(*base_fog, true), true) && fr.stats().reinforce_sampled);

    const auto ov_unavail = render::capture_reinforce_overlay(fog, 3, initial_circles);  // player 3 has no grid
    CHECK(ov_unavail && !ov_unavail->valid && ov_unavail->circles.empty());
    CHECK(!cache.update(1, 1, ov_unavail.get(), true));
    CHECK(!cache.has_mask() && cache.mask().empty());
    CHECK(fr.build(cache.fog_input_for(*base_fog, true), true) && !fr.stats().reinforce_sampled);

    // 4. Unit movement, spawn, flush, ownership/alliance changes, new grids, and session/load changes.
    std::vector<fw::PreventionCircle> dyn = {{2, 250.0f, 450.0f, 150.0f}};
    auto check_dyn = [&](uint64_t gen, uint64_t mode, int32_t player, bool expect_rebuild) {
        const uint64_t prev_rebuilds = cache.stats().rebuilds;
        const auto ov = render::capture_reinforce_overlay(fog, player, dyn);
        CHECK(ov && ov->valid);
        CHECK(cache.update(gen, mode, ov.get(), true));
        CHECK((cache.stats().rebuilds == prev_rebuilds + 1) == expect_rebuild);
        CHECK(ref_sample(fog, player, dyn, ref_mask));
        CHECK(cache.mask().size() == ref_mask.size());
        CHECK(std::equal(cache.mask().begin(), cache.mask().end(), ref_mask.begin(), ref_mask.end()));
    };
    check_dyn(1, 1, 0, true);                  // baseline after unavailable
    check_dyn(1, 1, 0, false);                 // unchanged -> cache hit
    dyn[0].x += 50.0f;                         // unit movement
    check_dyn(1, 1, 0, true);
    dyn.push_back({2, 750.0f, 650.0f, 200.0f});  // spawn
    check_dyn(1, 1, 0, true);
    dyn.erase(dyn.begin());                    // flush
    check_dyn(1, 1, 0, true);
    dyn[0].owner = 1;                          // ownership change to allied player 1 -> excluded
    check_dyn(1, 1, 0, true);
    fog.set_relation(0, 1, 1);                 // alliance change: player 1 becomes enemy -> included
    check_dyn(1, 1, 0, true);
    fog.set_relation(0, 1, 0);                 // alliance restored -> excluded again
    check_dyn(1, 1, 0, true);
    check_dyn(2, 1, 0, true);                  // session generation change (save/load)
    check_dyn(2, 2, 0, true);                  // mode_instance change (new battle)
    check_dyn(2, 2, 2, true);                  // local_player change
    // New grid geometry (different box & cell size).
    fw::FogSetup setup2 = setup;
    setup2.box = {-200.0f, -100.0f, 1000.0f, 900.0f};
    setup2.constants.desired_space_cell_size = 120.0f;
    fog.start(setup2);
    check_dyn(2, 2, 0, true);

    // 5. Dense synthetic space battle benchmark (128x128 grid, 64 non-allied + 32 allied = 96 prevention circles).
    fw::FogOfWar dense_fog;
    fw::FogSetup dense_setup;
    dense_setup.mode = fw::FogMode::Space;
    dense_setup.box = {-6400.0f, -6400.0f, 6400.0f, 6400.0f};
    dense_setup.constants.desired_space_cell_size = 100.0f;  // exact 128 x 128
    dense_setup.players = {{0, true, true}, {1, true, false}, {2, true, false}};
    dense_fog.start(dense_setup);
    dense_fog.set_relation(0, 1, 0);
    dense_fog.set_relation(0, 2, 1);

    std::vector<fw::PreventionCircle> dense_circles;
    dense_circles.reserve(96);
    for (int i = 0; i < 64; ++i) {
        const float cx = -5600.0f + static_cast<float>((i % 8) * 1600) + static_cast<float>((i * 37) % 190 - 95);
        const float cy = -5600.0f + static_cast<float>((i / 8) * 1600) + static_cast<float>((i * 53) % 190 - 95);
        const float rad = 300.0f + static_cast<float>((i % 7) * 90);
        dense_circles.push_back({2, cx, cy, rad});
    }
    for (int i = 0; i < 32; ++i) {
        const float cx = -5000.0f + static_cast<float>((i % 8) * 1400);
        const float cy = -4500.0f + static_cast<float>((i / 8) * 2800);
        dense_circles.push_back({i % 2 == 0 ? 0 : 1, cx, cy, 450.0f});
    }

    const auto dense_ov = render::capture_reinforce_overlay(dense_fog, 0, dense_circles);
    CHECK(dense_ov && dense_ov->valid && dense_ov->width == 128 && dense_ov->height == 128 && dense_ov->circles.size() == 64);
    render::ReinforceMaskCache dense_cache;
    CHECK(dense_cache.update(1, 1, dense_ov.get(), true));
    CHECK(ref_sample(dense_fog, 0, dense_circles, ref_mask));
    CHECK(dense_cache.mask().size() == 128u * 128u);
    CHECK(std::equal(dense_cache.mask().begin(), dense_cache.mask().end(), ref_mask.begin(), ref_mask.end()));

    auto percentile = [](std::vector<double>& v, double p) -> double {
        std::sort(v.begin(), v.end());
        const size_t idx = std::min(v.size() - 1, static_cast<size_t>(p * static_cast<double>(v.size())));
        return v[idx];
    };
    constexpr int kSamples = 200;
    std::vector<double> owner_us, first_open_us, cached_us, invalidation_us;
    owner_us.reserve(kSamples);
    first_open_us.reserve(kSamples);
    cached_us.reserve(kSamples);
    invalidation_us.reserve(kSamples);

    for (int i = 0; i < kSamples; ++i) {
        const auto t0 = std::chrono::steady_clock::now();
        const auto ov = render::capture_reinforce_overlay(dense_fog, 0, dense_circles);
        const auto t1 = std::chrono::steady_clock::now();
        owner_us.push_back(std::chrono::duration<double, std::micro>(t1 - t0).count());
        CHECK(ov->circles.size() == 64);
    }
    for (int i = 0; i < kSamples; ++i) {
        render::ReinforceMaskCache cold;
        const auto t0 = std::chrono::steady_clock::now();
        const bool ok = cold.update(1, 1, dense_ov.get(), true);
        const auto t1 = std::chrono::steady_clock::now();
        first_open_us.push_back(std::chrono::duration<double, std::micro>(t1 - t0).count());
        CHECK(ok && cold.stats().rebuilds == 1);
    }
    for (int i = 0; i < kSamples; ++i) {
        const auto t0 = std::chrono::steady_clock::now();
        const bool ok = dense_cache.update(1, 1, dense_ov.get(), true);
        const auto t1 = std::chrono::steady_clock::now();
        cached_us.push_back(std::chrono::duration<double, std::micro>(t1 - t0).count());
        CHECK(ok);
    }
    CHECK(dense_cache.stats().rebuilds == 1 && dense_cache.stats().hits == static_cast<uint64_t>(kSamples));

    std::vector<fw::PreventionCircle> moved = dense_circles;
    for (int i = 0; i < kSamples; ++i) {
        moved[static_cast<size_t>(i % 64)].x += 12.5f;
        const auto ov_m = render::capture_reinforce_overlay(dense_fog, 0, moved);
        const auto t0 = std::chrono::steady_clock::now();
        const bool ok = dense_cache.update(1, 1, ov_m.get(), true);
        const auto t1 = std::chrono::steady_clock::now();
        invalidation_us.push_back(std::chrono::duration<double, std::micro>(t1 - t0).count());
        CHECK(ok);
    }
    CHECK(dense_cache.stats().rebuilds == 1 + static_cast<uint64_t>(kSamples));

    const size_t published_bytes = render::reinforce_overlay_bytes(*dense_ov);
    const size_t legacy_grid_bytes = sizeof(render::FogFrameInput) + 3u * (128u * 128u);  // state+fade+reinforce copy
    std::printf(
        "reinforce mask cache (128x128, 64 non-allied / 96 total circles): OK\n"
        "  bytes_published=%zu (vs legacy_fog_recopy=%zu)\n"
        "  owner_scan_copy_us: p50=%.2f p99=%.2f\n"
        "  first_open_us:      p50=%.2f p99=%.2f\n"
        "  cached_redraw_us:   p50=%.2f p99=%.2f\n"
        "  invalidation_us:    p50=%.2f p99=%.2f\n",
        published_bytes, legacy_grid_bytes,
        percentile(owner_us, 0.50), percentile(owner_us, 0.99),
        percentile(first_open_us, 0.50), percentile(first_open_us, 0.99),
        percentile(cached_us, 0.50), percentile(cached_us, 0.99),
        percentile(invalidation_us, 0.50), percentile(invalidation_us, 0.99));
}
#endif

// ------------------------------------------------------------------------------------------- snapshot plumbing
static render::SnapshotObject sobj(int32_t id, float x, uint32_t hp_first = 0, uint32_t hp_count = 0) {
    render::SnapshotObject o;
    o.id = id;
    o.type = 0;
    o.position = {x, 0, 0};
    o.facing = {1, 0, 0};
    o.hardpoint_first = hp_first;
    o.hardpoint_count = hp_count;
    return o;
}

static void test_snapshot_plumbing() {
    render::SimSnapshot s;
    s.objects = {sobj(1, 0), sobj(3, 1, 0, 3), sobj(5, 2, 3, 2)};
    s.hardpoint_destroyed.assign(5, 0);
    const uint64_t d0 = s.digest();
    const std::vector<render::SnapshotHardpointEvent> ev = {{3, 2}, {5, 0}, {3, 0}, {4, 0}, {5, 7}};
    render::set_snapshot_hardpoint_events(s, ev);
    CHECK(s.hardpoint_events.size() == 3 && s.hardpoint_events[0].index == 2 && s.hardpoint_events[2].id == 3);
    CHECK((s.hardpoint_destroyed == std::vector<uint8_t>{1, 0, 1, 1, 0}));
    CHECK(s.digest() != d0);
    render::apply_fog_hidden(s, [](const render::SnapshotObject& o) { return o.id == 3; });
    CHECK((s.objects[1].flags & render::kSnapFogHidden) && !(s.objects[0].flags & render::kSnapFogHidden));
    render::apply_fog_hidden(s, nullptr);
    CHECK(!(s.objects[1].flags & render::kSnapFogHidden));
    render::InterpolatedFrame f;
    render::interpolate(nullptr, std::make_shared<const render::SimSnapshot>(s), 1.0f, render::InterpMode::Smooth, f);
    CHECK(f.events().hardpoint_events.size() == 3);
}

// ------------------------------------------------------------------------------------------- OI render (R1 / R5)
// Request record shaped like lua::ParticleEffectRequest (snapshot_lua_effects is a template over its fields).
namespace {
struct FakeLuaRequest {
    uint32_t frame = 0, seq = 0;
    int32_t object = 0, type = -1;
    std::string type_name, bone;
};
}  // namespace

static void test_oi_snapshot() {
    // R1 _ALT rule (TACTICAL_GAPS §6.3): last match of every threshold in list order; the data quirk 1 / 3 kept.
    render::SnapshotTypeInfo ti;
    ti.damage_thresholds = {1.0f, 0.66f, 0.33f};
    ti.damage_alternates = {0, 1, 2};
    CHECK(render::damage_alt_index(ti, 1.0f) == 0 && render::damage_alt_index(ti, 0.5f) == 1 && render::damage_alt_index(ti, 0.2f) == 2);
    render::SnapshotTypeInfo quirk;
    quirk.damage_thresholds = {1.0f};
    quirk.damage_alternates = {3};
    CHECK(render::damage_alt_index(quirk, 1.0f) == 3);
    // R5 ability events: state changes against the previous snapshot (type order, then stealth).
    render::SimSnapshot prev, cur;
    prev.objects = {sobj(1, 0)};
    prev.objects[0].ability_bits[0] = uint64_t{1} << 5;
    cur.objects = {sobj(1, 0), sobj(3, 1)};
    cur.objects[0].ability_bits[0] = uint64_t{1} << 7;
    cur.objects[1].ability_bits[0] = uint64_t{1} << render::kAbilityStealth;
    cur.objects[1].flags = render::kSnapStealthMeshes;
    render::set_snapshot_ability_events(cur, &prev);
    CHECK(cur.ability_events.size() == 4);
    if (cur.ability_events.size() == 4) {
        CHECK(cur.ability_events[0].id == 1 && cur.ability_events[0].type == 5 && cur.ability_events[0].kind == render::SnapshotAbilityKind::Deactivated);
        CHECK(cur.ability_events[1].type == 7 && cur.ability_events[1].kind == render::SnapshotAbilityKind::Activated);
        CHECK(cur.ability_events[2].id == 3 && cur.ability_events[2].type == render::kAbilityStealth);
        CHECK(cur.ability_events[3].kind == render::SnapshotAbilityKind::StealthOn);
    }
    render::InterpolatedFrame f;
    render::interpolate(&prev, std::make_shared<const render::SimSnapshot>(cur), 1.0f, render::InterpMode::Original, f);
    CHECK(f.events().ability_events.size() == 4);
    const uint64_t d0 = cur.digest();
    render::set_snapshot_ability_events(cur, &cur);  // no change against itself
    CHECK(cur.ability_events.empty() && cur.digest() != d0);
    // R5 Lua Attach_Particle_Effect requests -> attached effects (frame filter, seq key, bone, objects in the snapshot).
    const std::string dir = (fs::temp_directory_path() / "alamo_render_r5_tests").string();
    std::string err;
    const auto w = render::make_synthetic_sim_world(dir, &err);
    CHECK(w != nullptr);
    if (w) {
        render::SnapshotTypeTable table;
        table.build(w->types, objects::ModeKind::Space);
        const std::vector<FakeLuaRequest> reqs = {
            {5, 0, 1, -1, "P_Old_Effect", ""}, {20, 3, 1, -1, "P_Smoke_Test", "B1"}, {21, 4, 9, -1, "P_Other", ""}};
        const std::vector<render::SnapshotEffect> fx = render::snapshot_lua_effects(reqs, table, 10);
        CHECK(fx.size() == 2 && fx[0].lua_seq == 4 && fx[0].bone == "B1" && fx[0].percent == render::kEffectLua && fx[0].asset == "P_Smoke_Test");
        render::SimSnapshot ls;
        ls.objects = {sobj(1, 0)};
        render::append_snapshot_effects(ls, fx);
        CHECK(ls.effects.size() == 1 && ls.effects[0].id == 1);  // object 9 is not in the snapshot
    }
    // R5 reinforcement overlay: the sampler's cells replace the player's grid in palette 3 (space only).
    render::FogFrameInput in = fog_input(8, 8, 255);
    in.reinforce.assign(in.cells(), 0xFF);
    for (uint32_t y = 3; y < 5; ++y)
        for (uint32_t x = 3; x < 5; ++x) in.reinforce[y * 8 + x] = 0;
    render::FogRenderer fr;
    CHECK(fr.build(in, true) && !fr.stats().reinforce_sampled);
    const uint8_t own = fr.processed()[3 * 8 + 3];
    fr.set_space_reinforce(true);
    CHECK(fr.build(in, true) && fr.stats().reinforce_sampled);
    const uint8_t blocked = fr.processed()[3 * 8 + 3];
    CHECK(blocked < own);
    CHECK(fr.build(in, false) && !fr.stats().reinforce_sampled);  // land: never the space overlay
}

// ------------------------------------------------------------------------------------------- builder
namespace {
struct FakeModels final : render::SimModelSource {
    const render::GpuModel* model = nullptr;
    const render::GpuModel* type_model(objects::TypeIndex) override { return model; }
    const render::GpuModel* named_model(const std::string&) override { return nullptr; }
};
}  // namespace

// Three bones (root, B1, B2), meshes HULL (B1), FLAG (B2), HULL_ALT1 (B1), one proxy on B2.
static std::shared_ptr<assets::ModelAsset> three_bone_model() {
    auto m = std::make_shared<assets::ModelAsset>();
    m->name = "R5_TEST.ALO";
    assets::Skeleton& sk = m->skeleton;
    sk.names = {"ROOT", "B1", "B2"};
    sk.parents = {-1, 0, 0};
    sk.visible = {1, 1, 1};
    sk.billboard_mode = {0, 0, 0};
    sk.bind_local = {assets::Mat3x4{}, assets::Mat3x4{}, assets::Mat3x4{}};
    sk.finalize();
    for (const char* n : {"HULL", "FLAG", "HULL_ALT1"}) {
        assets::MeshInfo mi;
        mi.name = n;
        mi.attach_bone = std::string_view(n) == "FLAG" ? 2u : 1u;
        m->meshes.push_back(mi);
    }
    assets::Proxy p;
    p.name = "P_TEST";
    p.bone = 2;
    m->proxies.push_back(p);
    return m;
}

// Independent double-precision reference of the critically damped spring (ABILITY_VISUALS 1.1): `n` ticks of dt = 1/30.
static double ref_spring(double v, double target, double T, int n, double* vel_out = nullptr) {
    const double dt = 1.0 / 30.0, w = 2.0 / T, x = w * dt, k = 1.0 / (1.0 + x + 0.48 * x * x + 0.235 * x * x * x);
    double vel = 0.0;
    for (int i = 0; i < n; ++i) {
        const double c = v - target, t = (vel + w * c) * dt;
        vel = (vel - w * t) * k;
        v = target + (c + t) * k;
    }
    if (vel_out) *vel_out = vel;
    return v;
}

static void test_builder() {
    const std::string dir = (fs::temp_directory_path() / "alamo_render_r5_tests").string();
    std::string err;
    const auto w = render::make_synthetic_sim_world(dir, &err);
    CHECK(w != nullptr);
    if (!w) return;
    render::SnapshotTypeTable table;
    table.build(w->types, objects::ModeKind::Land);
    render::GpuModel gm;
    gm.asset = three_bone_model();
    gm.max_alt = 1;  // HULL_ALT1 (Renderer::upload_model computes it)
    gm.mesh_hidden.assign(3, 0);
    FakeModels models;
    models.model = &gm;
    render::SimInstanceBuilder b(table);
    // (default HideWhenFogged spring, smooth time 0.25 s, dt 1/30 per sim tick)
    render::InterpolatedFrame f;
    f.objects = {sobj(1, 0), sobj(2, 10)};
    f.objects[1].flags = render::kSnapFogHidden;  // hidden from its first frame: starts at 0
    f.objects[0].alt = 1;
    std::vector<render::Instance> main, bg;
    render::SimInstanceStats st;
    f.tick = 1;
    b.build(f, models, main, bg, &st);
    CHECK(main.size() == 1 && main[0].alt == 1 && st.alt_nonzero == 1 && st.fog_hidden == 1 && st.fog_faded_out == 1);
    CHECK(b.fog_alpha(2) == 0.0f && b.fog_alpha(1) == 1.0f);
    // Object 1 becomes hidden: the 0.25 s critically damped spring (3 ticks later: reference below), drawn while alpha >= 0.025.
    f.objects[0].flags = render::kSnapFogHidden;
    f.objects[1].flags = 0;
    f.tick = 4;
    b.build(f, models, main, bg, &st);
    const double ref_down = ref_spring(1.0, 0.0, 0.25, 3), ref_up = ref_spring(0.0, 1.0, 0.25, 3);
    CHECK(std::fabs(b.fog_alpha(1) - ref_down) < 1e-4 && std::fabs(b.fog_alpha(2) - ref_up) < 1e-4 && main.size() == 2);
    CHECK(ref_down > 0.5 && ref_down < 0.9);  // sanity: well inside the fade
    CHECK(std::fabs(main[0].light_scale.w - ref_down) < 1e-4);
    const float a_tick4 = b.fog_alpha(1);
    f.tick = 4;  // same tick again: no step
    b.build(f, models, main, bg, &st);
    CHECK(b.fog_alpha(1) == a_tick4);
    f.tick = 40;  // 36 more ticks: settled
    b.build(f, models, main, bg, &st);
    CHECK(b.fog_alpha(1) < render::SimInstanceBuilder::kFogHideAlpha && b.fog_alpha(2) > 0.99f && main.size() == 1 &&
          st.fog_faded_out == 1);
    // Hardpoint events in event order (the sticky bits follow).
    render::InterpolatedFrame h;
    h.tick = 21;
    h.objects = {sobj(9, 0, 0, 3)};
    auto captured = std::make_shared<render::SimSnapshot>();
    h.held = captured;
    captured->hardpoint_destroyed = {0, 1, 1};
    captured->hardpoint_events = {{9, 2}, {9, 1}};
    b.build(h, models, main, bg, &st);
    const render::HardpointVisibility* hv = b.hardpoint_state(9);
    CHECK(hv && hv->destroyed(1) && hv->destroyed(2) && !hv->destroyed(0) && st.hardpoint_events == 2);
    // R3 per-bone visibility: B2 hidden -> FLAG (mesh 1) and the proxy hidden, HULL kept.
    std::vector<uint8_t> vis = {1, 1, 0};
    b.set_visibility_source([&](objects::ObjectId id, const render::GpuModel&) {
        return id == 9 ? std::span<const uint8_t>(vis) : std::span<const uint8_t>();
    });
    h.tick = 22;
    b.build(h, models, main, bg, &st);
    CHECK(main.size() == 1 && main[0].mesh_hidden.size() >= 3 && main[0].mesh_hidden[0] == 0 && main[0].mesh_hidden[1] == 1);
    CHECK(st.bone_hidden_meshes == 1 && b.mesh_mask(9).size() == main[0].mesh_hidden.size());
    vis = {1, 1, 1};
    b.build(h, models, main, bg, &st);
    CHECK(st.bone_hidden_meshes == 0 && (main[0].mesh_hidden.empty() || main[0].mesh_hidden[1] == 0));
    // mcx6 t04 Hide_Sub_Object: the named mesh (any case) hidden on that object only; the mask the shadow and selection
    // passes share. Shown again when the name is gone.
    std::vector<std::string> hidden_names = {"flag"};
    b.set_hidden_mesh_source([&](objects::ObjectId id) {
        return id == 9 ? std::span<const std::string>(hidden_names) : std::span<const std::string>();
    });
    b.build(h, models, main, bg, &st);
    CHECK(main.size() == 1 && main[0].mesh_hidden.size() >= 2 && main[0].mesh_hidden[0] == 0 && main[0].mesh_hidden[1] == 1);
    CHECK(st.script_hidden_meshes == 1);
    hidden_names.clear();
    b.build(h, models, main, bg, &st);
    CHECK(st.script_hidden_meshes == 0 && (main[0].mesh_hidden.empty() || main[0].mesh_hidden[1] == 0));
    b.set_hidden_mesh_source({});
    // R4 ALT selection: every alternate uploaded (kAnyAlt), the default look keeps alt 0.
    const render::MeshSelection all = render::select_meshes_all_lods(*gm.asset, render::kAnyAlt, true, nullptr);
    CHECK(all.mesh_visible == std::vector<uint8_t>({1, 1, 1}) && all.alt == 0);
    const render::MeshSelection a0 = render::select_meshes_all_lods(*gm.asset, 0, true, nullptr);
    CHECK(a0.mesh_visible == std::vector<uint8_t>({1, 1, 0}));
    // R3 detached corpses: added to the snapshot as kSnapCorpse objects, drawn faded with the pose of the same id.
    {
        const objects::TypeIndex drawable = 0;
        table.set_model(drawable, "BOX");  // the synthetic types have a space model only
        render::SimSnapshot s;
        s.mode = objects::ModeKind::Land;
        s.objects = {sobj(1, 0), sobj(5, 1)};
        s.objects[0].type = s.objects[1].type = drawable;
        struct FakeCorpse {  // anim::Corpse field names
            int32_t id;
            bool detached;
            struct {
                uint32_t object_type;
                int32_t owner;
                float position[3];
                float facing[3];
            } info;
            float a;
            float alpha(uint64_t) const { return a; }
        };
        const std::vector<FakeCorpse> raw = {{3, true, {drawable, 0, {7, 8, 9}, {0, 1, 0}}, 0.5f},
                                             {4, false, {drawable, 0, {0, 0, 0}, {1, 0, 0}}, 1.0f},  // not detached
                                             {5, true, {drawable, 0, {0, 0, 0}, {1, 0, 0}}, 1.0f},   // store object exists
                                             {7, true, {drawable, 0, {0, 0, 0}, {1, 0, 0}}, 0.0f},   // faded out
                                             {9, true, {0xFFFFFFFFu, 0, {0, 0, 0}, {1, 0, 0}}, 1.0f}};
        const std::vector<render::SnapshotCorpse> sc = render::snapshot_corpses(raw, 100);
        CHECK(sc.size() == 4 && sc[0].id == 3 && sc[0].position.z == 9.0f && sc[0].alpha == 0.5f && sc[0].roll == 0.0f);  // #812: no roll
        render::add_snapshot_corpses(s, table, sc);
        CHECK(s.objects.size() == 3 && s.objects[1].id == 3 && (s.objects[1].flags & render::kSnapCorpse) && s.objects[1].fade == 0.5f &&
              s.objects[1].health == 0.0f && s.objects[1].facing.y == 1.0f);
        render::InterpolatedFrame cf;
        render::interpolate(nullptr, std::make_shared<const render::SimSnapshot>(s), 1.0f, render::InterpMode::Original, cf);
        cf.tick = 100;
        render::SimInstanceBuilder cb(table);
        std::vector<objects::ObjectId> posed;
        cb.set_pose_source([&](objects::ObjectId id, const render::GpuModel&) {
            posed.push_back(id);
            return std::span<const render::Mat3x4>();
        });
        cb.build(cf, models, main, bg, &st);
        CHECK(main.size() == 3 && posed.size() == 3 && posed[1] == 3 && std::fabs(main[1].light_scale.w - 0.5f) < 1e-6f);
    }
    std::printf("builder: OK\n");
}

#ifdef ALAMO_R5_HAVE_ANIM
// AnimPoseCache visibility: a 2-frame clip whose track for B2 is invisible on frame 0.
// R1 applied _ALT (0x12dca0: only up to the model's highest ALT index) and the R5 stealth mesh swap.
static void test_oi_builder() {
    const std::string dir = (fs::temp_directory_path() / "alamo_render_r5_tests").string();
    std::string err;
    const auto w = render::make_synthetic_sim_world(dir, &err);
    CHECK(w != nullptr);
    if (!w) return;
    render::SnapshotTypeTable table;
    table.build(w->types, objects::ModeKind::Space);
    render::GpuModel gm;
    auto ma = three_bone_model();
    for (const char* n : {"BASEMESH_HULL", "STEALTH_SHELL"}) {
        assets::MeshInfo mi;
        mi.name = n;
        mi.attach_bone = 1;
        ma->meshes.push_back(mi);
    }
    gm.asset = ma;
    gm.mesh_hidden = {0, 0, 0, 0, 1};  // the STEALTH mesh hidden by default (name rule)
    gm.max_alt = 1;
    FakeModels models;
    models.model = &gm;
    render::SimInstanceBuilder b(table);
    render::InterpolatedFrame f;
    f.objects = {sobj(1, 0)};
    std::vector<render::Instance> main, bg;
    render::SimInstanceStats st;
    const int8_t alts[4] = {3, 1, 3, 0};  // 3 > max ALT: not applied (keeps the previous one)
    const int expect[4] = {0, 1, 1, 0};
    for (int k = 0; k < 4; ++k) {
        f.objects[0].alt = alts[k];
        f.tick = static_cast<uint64_t>(k + 1);
        b.build(f, models, main, bg, &st);
        CHECK(main.size() == 1 && main[0].alt == expect[k] && b.applied_alt(1, -9) == expect[k]);
    }
    f.objects[0].flags = render::kSnapStealthMeshes;
    f.tick = 9;
    b.build(f, models, main, bg, &st);
    CHECK(main.size() == 1 && st.stealthed == 1);
    if (main.size() == 1 && main[0].mesh_hidden.size() >= 5) CHECK(main[0].mesh_hidden[3] == 1 && main[0].mesh_hidden[4] == 0);
}

static void test_anim_visibility() {
    anim::AnimModel model;
    model.model = "R5_TEST.ALO";
    const std::vector<std::string> names = {"ROOT", "B1", "B2"};
    const std::vector<int32_t> parents = {-1, 0, 0};
    const std::vector<uint32_t> bb = {0, 0, 0};
    const std::vector<anim::Mat34> bind(3, anim::Mat34{});
    model.skeleton = anim::skeleton_from_arrays(names, parents, bb, bind);
    model.has_skeleton = true;
    auto clip = std::make_shared<anim::Clip>();
    clip->name = "R5_TEST_IDLE_00.ALA";
    clip->frame_count = 2;
    clip->fps = 30.0f;
    clip->bone_count = 2;
    clip->rot_raw = {0, 0, 0, 32767, 0, 0, 0, 32767};
    for (uint32_t t = 0; t < 2; ++t) {
        anim::ClipTrack tr;
        tr.bone_name = names[t + 1];
        tr.file_bone_index = t + 1;
        tr.rot_first = t;
        tr.has_visibility = t == 1;
        tr.vis_first = 0;
        clip->tracks.push_back(tr);
    }
    clip->vis_bits = {0x00};  // B2 hidden on both frames
    anim::ClipRef ref;
    ref.clip = clip;
    model.clips[static_cast<size_t>(anim::kAnimIdle)].push_back(ref);
    anim::bind_clips(model);
    CHECK(model.clips[0][0].bound);
    anim::AnimWorld world;
    anim::AnimCreateParams cp;
    cp.loop_idle = true;
    world.create(4, &model, cp, nullptr, 0);
    render::AnimPoseCache cache;
    cache.update(&world);
    const std::span<const uint8_t> v = cache.visibility(4, 3);
    CHECK(v.size() == 3 && v[0] == 1 && v[1] == 1 && v[2] == 0);
    CHECK(cache.visibility(4, 4).empty() && cache.visibility(5, 3).empty() && cache.pose(4, 3).size() == 3);
    clip->vis_bits = {0x03};
    cache.update(&world);
    CHECK(cache.visibility(4, 3).empty());  // everything visible: nothing to hide
    // The real anim::Corpse converts through the render template (field names checked by the compiler).
    anim::Corpse corpse;
    corpse.id = 4;
    corpse.detached = true;
    corpse.info.object_type = 2;
    corpse.info.position[2] = 5.0f;
    const std::vector<anim::Corpse> corpses = {corpse};
    const std::vector<render::SnapshotCorpse> sc = render::snapshot_corpses(corpses, 0);
    CHECK(sc.size() == 1 && sc[0].id == 4 && sc[0].type == 2 && sc[0].position.z == 5.0f && sc[0].alpha == 1.0f);
    std::printf("anim visibility: OK\n");
}
#endif

// ------------------------------------------------------------------------------------------- R3 / R5 stage 2
// fog_point_visible, ghosts, contained, roll, muzzles, scene-model frame rule.
static void test_stage2_builder() {
    // fog_point_visible: §1.2 cell rules on the copy.
    render::FogFrameInput fin = fog_input(10, 10, 0);  // 150 x 150 box, all fogged
    fin.state[2 * 10 + 3] = 7;                         // row 2 (from the top), column 3 visible
    CHECK(render::fog_point_visible(fin, 3 * 15 + 1.0f, 150.0f - 2 * 15 - 1.0f));
    CHECK(!render::fog_point_visible(fin, 1.0f, 1.0f) && !render::fog_point_visible(fin, -5.0f, 10.0f));
    render::FogFrameInput off = fin;
    off.fow_active = false;
    CHECK(render::fog_point_visible(off, 1.0f, 1.0f));
    CHECK(render::fog_point_visible(render::FogFrameInput{}, 1.0f, 1.0f));
    // Roll: 0 = the plain transform; pi/2 about the facing (+X, the model's nose -Y) turns the model's +X (left, +Y
    // unrolled) onto +Z and its up onto -Y.
    const render::Mat3x4 xa = render::object_transform({1, 2, 3}, {1, 0, 0}, 2.0f), xb = render::object_transform({1, 2, 3}, {1, 0, 0}, 2.0f, 0.0f);
    CHECK(std::memcmp(&xa, &xb, sizeof xa) == 0);
    const render::Mat3x4 r = render::object_transform({0, 0, 0}, {1, 0, 0}, 1.0f, 1.5707963f);
    CHECK(std::fabs(r.m[2][0] - 1.0f) < 1e-5f && std::fabs(r.m[1][0]) < 1e-5f && std::fabs(r.m[0][1] + 1.0f) < 1e-6f &&
          std::fabs(r.m[1][2] + 1.0f) < 1e-5f);
    CHECK(render::SceneModelAnimator::frame_position(0.0, 30.0f, 10) == 0.0f);
    CHECK(std::fabs(render::SceneModelAnimator::frame_position(1.0, 30.0f, 11) - 0.0f) < 1e-4f);  // 30 frames wrap at 10
    CHECK(std::fabs(render::SceneModelAnimator::frame_position(0.5, 30.0f, 11) - 5.0f) < 1e-4f);
    CHECK(render::SceneModelAnimator::frame_position(2.0, 30.0f, 1) == 0.0f);
    render::SceneModelAnimator noanim(nullptr);
    render::GpuModel nm;
    CHECK(noanim.pose(nm, 3).empty());

    const std::string dir = (fs::temp_directory_path() / "alamo_render_r5_tests").string();
    std::string err;
    const auto w = render::make_synthetic_sim_world(dir, &err);
    CHECK(w != nullptr);
    if (!w) return;
    render::SnapshotTypeTable table;
    table.build(w->types, objects::ModeKind::Land);
    table.set_ghosts(0, true, false);   // Last_State_Visible_Under_FOW
    table.set_ghosts(1, false, true);   // Initial_State_Visible_Under_FOW
    render::GpuModel gm;
    {
        auto ma = three_bone_model();
        ma->meshes[1].hidden = true;  // FLAG (bone B2) ALO-hidden: the "muzzle flash"
        gm.asset = ma;
    }
    gm.mesh_hidden = {0, 1, 0};
    gm.max_alt = 1;
    FakeModels models;
    models.model = &gm;
    render::SimInstanceBuilder b(table);
    b.set_fog_smooth_time(0.0f);
    auto fogp = std::make_shared<render::FogFrameInput>(fog_input(10, 10, 255));  // everything visible
    render::InterpolatedFrame f;
    auto captured = std::make_shared<render::SimSnapshot>();
    f.held = captured;
    captured->fog = fogp;
    render::SnapshotObject u = sobj(1, 0);
    u.type = 0;
    u.position = {20, 130, 0};  // cell (1, 1)
    u.alt = 1;
    f.objects = {u};
    std::vector<render::Instance> main, bg;
    render::SimInstanceStats st;
    f.tick = 1;
    b.build(f, models, main, bg, &st);
    CHECK(main.size() == 1 && b.ghost_count() == 0);
    // Hidden: the ghost stands at the last visible state while the real object moved away.
    auto fog2 = std::make_shared<render::FogFrameInput>(fog_input(10, 10, 0));
    captured->fog = fog2;
    f.objects[0].flags = render::kSnapFogHidden;
    f.objects[0].position = {100, 30, 0};
    f.objects[0].alt = 0;
    f.tick = 2;
    b.build(f, models, main, bg, &st);
    CHECK(b.has_ghost(1) && st.ghosts == 1 && main.size() == 1 && main[0].transform.m[0][3] == 20.0f && main[0].alt == 1);
    // The object dies (gone from the frame): the ghost stays while its spot is fogged.
    f.objects.clear();
    f.tick = 3;
    b.build(f, models, main, bg, &st);
    CHECK(b.has_ghost(1) && main.size() == 1);
    // The spot is seen again: the ghost goes.
    auto fog3 = std::make_shared<render::FogFrameInput>(fog_input(10, 10, 0));
    fog3->state[1 * 10 + 1] = 200;
    captured->fog = fog3;
    f.tick = 4;
    b.build(f, models, main, bg, &st);
    CHECK(!b.has_ghost(1) && main.empty());
    // Initial_State_Visible_Under_FOW: a ghost from the first (hidden) frame; no fog in the frame -> no ghosts.
    render::SnapshotObject s2 = sobj(2, 0);
    s2.type = 1;
    s2.position = {140, 10, 0};
    s2.flags = render::kSnapFogHidden;
    captured->fog = fog2;
    f.objects = {s2};
    f.tick = 5;
    b.build(f, models, main, bg, &st);
    CHECK(b.has_ghost(2) && st.ghosts == 1);
    captured->fog = nullptr;
    f.tick = 6;
    b.build(f, models, main, bg, &st);
    CHECK(b.ghost_count() == 0 && main.empty());
    // Contained: not drawn.
    render::SnapshotObject c = sobj(3, 0);
    c.type = 2;
    c.flags = render::kSnapContained;
    f.objects = {c};
    f.tick = 7;
    b.build(f, models, main, bg, &st);
    CHECK(main.empty() && st.contained == 1);
    // Lua-hidden (script_hidden): not drawn, counted apart.
    render::SnapshotObject hid = sobj(3, 0);
    hid.type = 2;
    hid.script_hidden = true;
    f.objects = {hid};
    f.tick = 7;
    b.build(f, models, main, bg, &st);
    CHECK(main.empty() && st.script_hidden == 1 && st.contained == 0);
    // Muzzle: bone B2 shows the ALO-hidden FLAG mesh this tick only.
    f.objects = {sobj(4, 0)};
    f.objects[0].type = 2;
    captured->muzzles = {{4, "b2", -1}};
    f.tick = 8;
    b.build(f, models, main, bg, &st);
    CHECK(main.size() == 1 && main[0].mesh_hidden.size() >= 3 && main[0].mesh_hidden[1] == 0 && st.muzzle_meshes >= 1);
    captured->muzzles.clear();
    f.tick = 9;
    b.build(f, models, main, bg, &st);
    CHECK(main.size() == 1 && (main[0].mesh_hidden.empty() || main[0].mesh_hidden[1] == 1) && st.muzzle_meshes == 0);
    // Snapshot plumbing for muzzles / foot plants / contained.
    render::SimSnapshot s;
    s.objects = {sobj(1, 0), sobj(5, 0)};
    const uint64_t d0 = s.digest();
    const std::vector<render::SnapshotMuzzle> mz = {{5, "MuzzleA_00", -1}, {1, "MuzzleA_01", 2}, {7, "X", -1}, {1, "", -1}};
    render::set_snapshot_muzzles(s, mz);
    CHECK(s.muzzles.size() == 3 && s.muzzles[0].id == 1 && s.muzzles[0].hardpoint == 2 && s.muzzles[1].bone.empty());  // own weapon kept
    const std::vector<render::SnapshotFootPlant> fp = {{5, 1, {1, 2, 3}, ""}, {6, 0, {0, 0, 0}, ""}};
    render::set_snapshot_foot_plants(s, fp);
    CHECK(s.foot_plants.size() == 1 && s.foot_plants[0].foot == 1);
    render::apply_contained(s, [](const render::SnapshotObject& o) { return o.id == 5; });
    CHECK((s.objects[1].flags & render::kSnapContained) && !(s.objects[0].flags & render::kSnapContained));
    CHECK(s.digest() != d0);
    const uint64_t d1 = s.digest();
    render::apply_script_hidden(s, [](const render::SnapshotObject& o) { return o.id == 1; });  // q6 t19
    CHECK(s.objects[0].script_hidden && !s.objects[1].script_hidden && s.digest() != d1);
    render::InterpolatedFrame fi;
    render::interpolate(nullptr, std::make_shared<const render::SimSnapshot>(s), 1.0f, render::InterpMode::Original, fi);
    CHECK(fi.events().muzzles.size() == 3 && fi.events().foot_plants.size() == 1);
    CHECK(fi.objects[0].script_hidden && !fi.objects[1].script_hidden);
    render::apply_script_hidden(s, nullptr);
    CHECK(!s.objects[0].script_hidden);
    // Muzzles by bone index / own weapon (SimAnimation::Muzzle: id, bone, until, hardpoint).
    struct SimMuzzle {
        int32_t id;
        int32_t bone;
        uint64_t until;
        int32_t hardpoint = -1;
    };
    const std::vector<SimMuzzle> sm = {{4, 2, 10}, {5, -1, 9}, {6, 1, 8}};
    const std::vector<render::SnapshotMuzzle> smz = render::snapshot_muzzles(sm, 8);
    CHECK(smz.size() == 2 && smz[0].bone_index == 2 && smz[1].bone_index == -1 && smz[1].bone.empty());
    f.objects = {sobj(4, 0)};
    f.objects[0].type = 2;
    captured->muzzles = {smz[0]};
    f.tick = 10;
    b.build(f, models, main, bg, &st);
    CHECK(main.size() == 1 && main[0].mesh_hidden.size() >= 2 && main[0].mesh_hidden[1] == 0);
    captured->muzzles = {{4, "", -1, -1}};  // own weapon: bones named Muzzle* (none on this model) -> nothing shown
    f.tick = 11;
    b.build(f, models, main, bg, &st);
    CHECK(st.muzzle_meshes == 0);
    captured->muzzles.clear();
    // Foot plants from SimAnimation::FrameEvent-like records (SURFACE kind 1 only; foot from the bone name).
    struct EvDef {
        uint8_t kind;
        std::string name, bone;
    };
    struct Ev {
        int32_t id;
        const EvDef* def;
        Vec3 position;
    };
    const EvDef surf{1, "Generic_Footprint", "B_Foot_R"}, snd{0, "Unit_Fire", ""};
    const std::vector<Ev> evs = {{4, &surf, {1, 2, 3}}, {4, &snd, {0, 0, 0}}, {4, nullptr, {0, 0, 0}}};
    const std::vector<render::SnapshotFootPlant> fps = render::snapshot_foot_plants(evs);
    CHECK(fps.size() == 1 && fps[0].foot == 1 && fps[0].trigger == "Generic_Footprint" && fps[0].position.z == 3.0f);
    // #357: no render-side spin-away motion (the sim moves a spin-away wreck): a detached corpse is drawn at its record.
    render::SnapshotCorpse sc;
    sc.id = 40;
    sc.type = 2;
    sc.position = {100, 0, 0};
    sc.facing = {1, 0, 0};
    render::SimSnapshot ss;
    render::add_snapshot_corpses(ss, table, std::span<const render::SnapshotCorpse>(&sc, 1));
    if (!table[2].model.empty()) {
        CHECK(ss.objects.size() == 1 && ss.objects[0].position.x == 100.0f && ss.objects[0].roll == 0.0f && ss.objects[0].facing.x == 1.0f);
    }
    std::printf("stage 2 builder: OK\n");
}

static const char* kSurfaceXml = R"(<?xml version="1.0"?>
<SurfaceEffects>
  <SurfaceFX name="Generic_Track">
    <Surface_Settings name="default">
      <Dynamic_Track_Name>Track_A</Dynamic_Track_Name>
      <Dynamic_Track_Left_Bone>Tread_L</Dynamic_Track_Left_Bone>
      <Dynamic_Track_Right_Bone>Tread_R</Dynamic_Track_Right_Bone>
    </Surface_Settings>
    <Surface_Settings name="concrete"><Dynamic_Track_Name>NONE</Dynamic_Track_Name></Surface_Settings>
  </SurfaceFX>
  <SurfaceFX name="EXPLOSION_SCORCH_MARK_SMALL">
    <Surface_Settings name="default">
      <Decal_Name>SCORCH</Decal_Name>
      <Surface_Settings name="water"><Decal_Name>NONE</Decal_Name></Surface_Settings>
    </Surface_Settings>
  </SurfaceFX>
</SurfaceEffects>)";
static const char* kDecalXml = R"(<?xml version="1.0"?>
<TerrainDecals>
  <Decal Name="SCORCH">
    <Render_Mode>DIFFUSE_ALPHA</Render_Mode><Intensity>0.5</Intensity><Scale>20, 30</Scale>
    <UV_Slot>0,3,   1,3</UV_Slot><Random_Size_Offset>0.2</Random_Size_Offset><Fadeout_Time>10</Fadeout_Time>
    <Permanent>false</Permanent><Random_Rotate>Yes</Random_Rotate>
  </Decal>
  <Decal Name="Plain"><Scale>10</Scale><Slot_Scale>2</Slot_Scale></Decal>
</TerrainDecals>)";
static const char* kTrackXml = R"(<?xml version="1.0"?>
<DynamicTracks><DynamicTrack name="Track_A"><width>5</width><texture_name>w_tank_track_01.tga</texture_name>
<segment_length>7</segment_length><fade_begin_distance>200</fade_begin_distance><fade_end_distance>280</fade_end_distance>
<Render_Mode>DECAL_BUMP_ALPHA</Render_Mode><min_geometry_lod>0.25</min_geometry_lod></DynamicTrack></DynamicTracks>)";

// Flat 63 x 63 terrain (1240 units), material 0 = dirt, material 1 = concrete in the x > 620 half.
static terrain::Terrain flat_terrain() {
    terrain::Terrain t;
    t.present = true;
    t.width = t.height = 63;
    t.heights.assign(63 * 63, 0);
    t.material.assign(63 * 63, 0);
    for (uint32_t y = 0; y < 63; ++y)
        for (uint32_t x = 32; x < 63; ++x) t.material[y * 63 + x] = 1;
    t.materials[0].surface_type = 2;
    t.materials[1].surface_type = 5;
    return t;
}

static void test_surface_data(render::SurfaceFxLibrary& lib) {
    std::vector<render::SurfaceFxDef>& sfx = lib.surface_fx();
    CHECK(render::parse_surface_fx(bytes_of(kSurfaceXml), sfx) && sfx.size() == 2);
    CHECK(render::parse_terrain_decal_fx(bytes_of(kDecalXml), lib.decals()) && lib.decals().size() == 2);
    CHECK(terrain::parse_dynamic_track_fx(bytes_of(kTrackXml), lib.tracks()) && lib.tracks().size() == 1);
    const render::SurfaceFxDef* gt = lib.find_surface_fx("generic_track");
    CHECK(gt && gt->settings.size() == 2 && gt->find("DIRT") == &gt->settings[0] && gt->find("concrete")->dynamic_track.empty());
    CHECK(gt->settings[0].left_bone == "Tread_L" && gt->settings[0].dynamic_track == "Track_A");
    const render::SurfaceFxDef* sc = lib.find_surface_fx("EXPLOSION_SCORCH_MARK_SMALL");
    CHECK(sc && sc->settings.size() == 2 && sc->find("water")->decal.empty() && sc->find("grass")->decal == "SCORCH");  // nested block flattened
    const render::DecalFxDef* d = lib.find_decal("scorch");
    CHECK(d && d->mode == terrain::RenderMode::DiffuseAlpha && d->intensity == 0.5f && d->scale_w == 20.0f && d->scale_h == 30.0f);
    CHECK(d->uv_slots.size() == 2 && d->uv_slots[1][0] == 1 && d->uv_slots[1][1] == 3 && d->random_rotate && d->fadeout_time == 10.0f);
    const render::DecalFxDef* p = lib.find_decal("Plain");
    CHECK(p && p->scale_h == 10.0f && p->slot_scale == 2 && p->mode == terrain::RenderMode::Modulate && !lib.find_decal("NONE"));
    CHECK(render::is_none_name(" none ") && !render::is_none_name("x") && lib.track_textures().size() == 1);
    const terrain::Terrain t = flat_terrain();
    CHECK(render::terrain_surface_type(t, 100, 100) == 2 && render::terrain_surface_type(t, 1000, 100) == 5);
    CHECK(render::surface_type_name(2) == "dirt" && render::surface_type_name(5) == "concrete" && render::surface_type_name(40) == "default");
    terrain::Terrain wet = t;
    wet.header.water_type = terrain::WaterType::Lava;
    wet.header.water_height = 5.0f;
    CHECK(render::terrain_surface_type(wet, 100, 100) == 8);
    // #76 t07 (0x5efe50, legacy docs/re/TRN1_TERRAIN_GAMEPLAY.md §2.1 [H]): under water only below the water height - 0.5 (ground at 0).
    wet.header.water_type = terrain::WaterType::Water;
    wet.header.water_height = 0.3f;
    CHECK(render::terrain_surface_type(wet, 100, 100) == 2);  // 0.3 below the water: the ground's type
    wet.header.water_height = 0.6f;
    CHECK(render::terrain_surface_type(wet, 100, 100) == 4);  // 0.6 below: water
}

// #2269: SurfaceFxLibrary::load() called twice replaces its tables instead of appending duplicate rows.
static void test_surface_fx_reload() {
    struct MemoryFiles final : FileProvider {
        bool read(std::string_view path, std::vector<uint8_t>& out) const override {
            const std::string key = normalize_path(path);
            const char* xml = nullptr;
            if (key == "DATA\\XML\\SURFACEFX.XML") xml = kSurfaceXml;
            else if (key == "DATA\\XML\\TERRAINDECALFX.XML") xml = kDecalXml;
            else if (key == "DATA\\XML\\DYNAMICTRACKFX.XML") xml = kTrackXml;
            if (!xml) {
                out.clear();
                return false;
            }
            const auto bytes = bytes_of(xml);
            out.assign(bytes.begin(), bytes.end());
            return true;
        }
        bool exists(std::string_view path) const override {
            const std::string key = normalize_path(path);
            return key == "DATA\\XML\\SURFACEFX.XML" || key == "DATA\\XML\\TERRAINDECALFX.XML" ||
                   key == "DATA\\XML\\DYNAMICTRACKFX.XML";
        }
        std::string origin(std::string_view) const override { return "memory"; }
    };
    MemoryFiles files;
    render::SurfaceFxLibrary lib;
    CHECK(lib.load(files));
    const size_t sfx0 = lib.surface_fx().size();
    const size_t dec0 = lib.decals().size();
    const size_t trk0 = lib.tracks().size();
    CHECK(sfx0 == 2 && dec0 == 2 && trk0 == 1);
    CHECK(lib.load(files));
    CHECK(lib.surface_fx().size() == sfx0 && lib.decals().size() == dec0 && lib.tracks().size() == trk0);
}

static void test_runtime_decals(const render::SurfaceFxLibrary& lib) {
    const terrain::Terrain t = flat_terrain();
    const render::DecalFxDef& d = *lib.find_decal("SCORCH");
    render::RuntimeDecals a(7), b(7);
    CHECK(a.spawn(t, d, 300, 300, 100.0f, 0, 0) == render::DecalSpawn::HeightMismatch);  // 100 > 0.53 x max(w, h)
    CHECK(a.spawn(t, d, 300, 300, 0, 0, 0) == render::DecalSpawn::Spawned);
    CHECK(a.spawn(t, d, 302, 301, 0, 0, 0) == render::DecalSpawn::Spawned);
    CHECK(a.spawn(t, d, 301, 302, 0, 0, 0) == render::DecalSpawn::Covered);  // two live decals already cover it
    CHECK(a.spawn(t, d, 600, 300, 0, 0, 0) == render::DecalSpawn::Spawned);
    CHECK(a.size() == 3 && a.stats().rejected_covered == 1 && a.stats().rejected_height == 1);
    // Same seed, same calls -> identical records (render RNG only).
    b.spawn(t, d, 300, 300, 100.0f, 0, 0);
    b.spawn(t, d, 300, 300, 0, 0, 0);
    CHECK(b.size() == 1 && b.record(0).rotation == a.record(0).rotation && b.record(0).width == a.record(0).width);
    // Exactly Scale: Random_Size_Offset 0.2 is parsed but not applied (captured factor 1, DECORATIONS 4.2).
    CHECK(d.random_size_offset == 0.2f && a.record(0).width == 20.0f && a.record(0).height == 30.0f && a.record(1).width == 20.0f);
    CHECK(a.record(0).slot_row == 3 && a.record(0).render_mode == static_cast<uint32_t>(terrain::RenderMode::DiffuseAlpha));
    // Fade: intensity (L - age) / L, dead past L.
    a.update(5.0f);
    CHECK(std::fabs(a.alpha(0) - 0.25f) < 1e-5f && a.size() == 3);
    const std::vector<terrain::DecalGeometry> geo = a.geometry();
    CHECK(geo.size() == 3 && !geo[0].mesh.empty() && std::abs(int(geo[0].mesh.vertices[0].color[3]) - 64) <= 1);
    a.update(10.5f);
    CHECK(a.size() == 0 && a.stats().expired == 3);
    // Cap: oldest non-permanent dropped first.
    render::RuntimeDecals c(1);
    c.max_decals = 2;
    render::DecalFxDef perm = d;
    perm.permanent = true;
    perm.random_rotate = false;
    CHECK(c.spawn(t, perm, 100, 100, 0, 0, 0) == render::DecalSpawn::Spawned);
    CHECK(c.spawn(t, d, 200, 100, 0, 0, 0) == render::DecalSpawn::Spawned);
    CHECK(c.spawn(t, d, 300, 100, 0, 0, 0) == render::DecalSpawn::Spawned);
    CHECK(c.size() == 2 && c.record(0).permanent && c.record(1).position[0] == 300.0f && c.stats().evicted == 1);
    terrain::Terrain none;
    CHECK(c.spawn(none, d, 0, 0, 0, 0, 0) == render::DecalSpawn::NoTerrain);
}

static void test_sim_decorations(const render::SurfaceFxLibrary& lib) {
    const std::string dir = (fs::temp_directory_path() / "alamo_render_r5_tests").string();
    std::string err;
    const auto w = render::make_synthetic_sim_world(dir, &err);
    CHECK(w && w->types.size() >= 2);
    if (!w) return;
    render::SnapshotTypeTable table;
    table.build(w->types, objects::ModeKind::Land);
    table.set_decorations(0, {"Missing_Trigger", "Generic_Track"}, "");
    table.set_decorations(1, {}, "EXPLOSION_SCORCH_MARK_SMALL");
    CHECK(table.find(table[1].name) == 1 && table.find("NO_SUCH_TYPE_R5") == objects::kNone);
    const terrain::Terrain t = flat_terrain();
    render::SimDecorations deco(lib, table, &t, 11);
    render::InterpolatedFrame f;
    render::SnapshotObject tank = sobj(1, 100);
    tank.type = 0;
    tank.position = {100, 300, 0};
    for (uint64_t tick = 1; tick <= 60; ++tick) {
        f.tick = tick;
        tank.position.x = 100.0f + 4.0f * static_cast<float>(tick);  // 4 units / tick
        f.objects = {tank};
        if (tick >= 30) {
            render::SnapshotObject boom = sobj(2, 0);
            boom.type = 1;
            boom.position = {300, 500, 0};
            f.objects.push_back(boom);
        }
        deco.update(f);
        deco.update(f);  // same tick: no-op
    }
    CHECK(deco.stats().ticks == 60);
    CHECK(deco.generator_count() == 1 && deco.stats().track_objects == 1);  // no bone source: one centre track
    const std::vector<render::DynamicTrackMesh> tm = deco.track_meshes();
    CHECK(tm.size() == 1 && !tm[0].mesh.empty() && tm[0].texture == "w_tank_track_01.tga" && tm[0].mode == terrain::RenderMode::DecalBumpAlpha);
    CHECK(deco.stats().scorch_seen == 1 && deco.stats().scorch_spawned == 1 && deco.decals().size() == 1);  // only when it appears
    CHECK(deco.decal_geometry().size() == 1);
    // Onto concrete ("NONE"): the trail only fades.
    for (uint64_t tick = 61; tick <= 200; ++tick) {
        f.tick = tick;
        tank.position.x = 700.0f + static_cast<float>(tick);
        f.objects = {tank};
        deco.update(f);
    }
    CHECK(deco.generator_count() == 1 && deco.stats().faded_only == 1);
    // Bone source: two tracks.
    deco.set_bone_source([](const render::SnapshotObject& o, std::string_view bone, Vec3& out) {
        out = {o.position.x, o.position.y + (bone == "Tread_L" ? 3.0f : -3.0f), 0.0f};
        return true;
    });
    for (uint64_t tick = 201; tick <= 230; ++tick) {
        f.tick = tick;
        tank.position = {200.0f + 3.0f * static_cast<float>(tick - 200), 200.0f, 0.0f};
        f.objects = {tank};
        deco.update(f);
    }
    CHECK(deco.generator_count() == 3 && deco.track_meshes().size() >= 2);
    // The object leaves the frame: its generators are dropped.
    f.tick = 231;
    f.objects.clear();
    deco.update(f);
    CHECK(deco.generator_count() == 0);
    render::SimDecorations space(lib, table, nullptr);
    f.tick = 1;
    f.objects = {tank};
    space.update(f);
    CHECK(space.track_meshes().empty() && space.decal_geometry().empty());
    std::printf("sim decorations: OK (decal clock %.1f s, %u live decals)\n", 231.0 / 30.0, deco.stats().live_decals);
}

// R5 stage 2: SurfaceFX wakes (energy gate) and foot plants (decal + puff, foot side, expiry).
static void test_sim_decorations_stage2(render::SurfaceFxLibrary& lib) {
    const char* xml = R"(<SurfaceEffects>
  <SurfaceFX name="Wake_Test">
    <Surface_Settings name="default"><Dynamic_Track_Name>NONE</Dynamic_Track_Name></Surface_Settings>
    <Surface_Settings name="water"><Particle_Name>P_WAKE</Particle_Name><Particle_Min_Energy>0.2</Particle_Min_Energy></Surface_Settings>
  </SurfaceFX>
  <SurfaceFX name="Foot_Test_Left"><Surface_Settings name="default"><Decal_Name>SCORCH</Decal_Name><Particle_Name>P_PUFF_L</Particle_Name></Surface_Settings></SurfaceFX>
  <SurfaceFX name="Foot_Test_Right"><Surface_Settings name="default"><Particle_Name>P_PUFF_R</Particle_Name></Surface_Settings></SurfaceFX>
</SurfaceEffects>)";
    CHECK(render::parse_surface_fx(bytes_of(xml), lib.surface_fx()));
    const std::string dir = (fs::temp_directory_path() / "alamo_render_r5_tests").string();
    std::string err;
    const auto w = render::make_synthetic_sim_world(dir, &err);
    if (!w || w->types.size() < 5) {
        CHECK(false);
        return;
    }
    render::SnapshotTypeTable table;
    table.build(w->types, objects::ModeKind::Land);
    table.set_decorations(3, {"Wake_Test"}, "");
    table.set_max_speed(3, 10.0f);
    table.set_decorations(4, {}, "");  // foot triggers come with the events (AnimationSFXMaps SURFACE rows)
    terrain::Terrain wet = flat_terrain();
    wet.header.water_type = terrain::WaterType::Water;
    wet.header.water_height = 5.0f;
    render::SimDecorations deco(lib, table, &wet, 3);
    render::InterpolatedFrame f;
    render::SnapshotObject boat = sobj(1, 0);
    boat.type = 3;
    render::SnapshotObject walker = sobj(2, 0);
    walker.type = 4;
    walker.position = {400, 400, 0};
    // Tick 1: first sight (no speed yet); tick 2: 1 unit / tick = 30 / s -> energy 3 >= 0.2: wake on.
    for (uint64_t tick = 1; tick <= 2; ++tick) {
        f.tick = tick;
        boat.position = {300.0f + static_cast<float>(tick), 300.0f, 0.0f};
        f.objects = {boat, walker};
        deco.update(f);
    }
    std::printf("sim decorations stage 2: %u surface particles, %zu effects\n", deco.stats().surface_particles, deco.effects().size());
    CHECK(deco.stats().surface_particles == 1 && deco.effects().size() == 1 && deco.effects()[0].owner == 1 &&
          deco.effects()[0].asset == "P_WAKE");
    // Still: energy 0 < 0.2: off.
    f.tick = 3;
    deco.update(f);
    CHECK(deco.stats().surface_particles == 0 && deco.effects().empty());
    // Foot plants: left -> SCORCH decal + P_PUFF_L at the foot; right -> P_PUFF_R only; unknown object ignored.
    f.tick = 4;
    auto captured = std::make_shared<render::SimSnapshot>();
    f.held = captured;
    captured->foot_plants = {{2, 0, {410, 400, 0}, "Foot_Test_Left"}, {2, 1, {390, 400, 0}, "Foot_Test_Right"}, {77, 0, {0, 0, 0}, ""}};
    deco.update(f);
    CHECK(deco.stats().foot_plants == 3 && deco.stats().foot_puffs == 2 && deco.stats().foot_decals == 1 && deco.stats().foot_unmatched == 1);
    CHECK(deco.effects().size() == 2 && deco.effects()[0].owner == objects::kNoObjectId && deco.effects()[0].asset == "P_PUFF_L" &&
          deco.effects()[0].position.x == 410.0f && deco.effects()[1].asset == "P_PUFF_R");
    // An explicit trigger wins.
    f.tick = 5;
    captured->foot_plants = {{2, 0, {420, 400, 0}, "Foot_Test_Right"}};
    deco.update(f);
    CHECK(deco.effects().size() == 3 && deco.effects()[2].asset == "P_PUFF_R");
    // Puffs expire after kFootEffectSeconds.
    captured->foot_plants.clear();
    f.tick = 5 + static_cast<uint64_t>(render::kFootEffectSeconds * 30.0f) + 1;
    deco.update(f);
    CHECK(deco.effects().empty());
    // #357: a corpse that leaves the frame plays nothing here (the sim spawns a spin-away's explosions as objects).
    render::SimDecorations space(lib, table, nullptr);
    render::InterpolatedFrame sf;
    render::SnapshotObject spin = sobj(9, 0);
    spin.type = 3;
    spin.flags = render::kSnapCorpse;
    spin.position = {7, 8, 9};
    sf.tick = 1;
    sf.objects = {spin};
    space.update(sf);
    sf.tick = 2;
    sf.objects.clear();
    space.update(sf);
    CHECK(space.effects().empty());
    std::printf("sim decorations stage 2: OK\n");
}

static void test_real_surface_data() {
    const std::string root = env_or_empty("ALAMO_FOC_DATA");
    if (root.empty()) {
        std::printf("real surface data: ALAMO_FOC_DATA not set, skipped\n");
        return;
    }
    vfs::VfsConfig cfg;
    cfg.foc_root = root;
    std::string err;
    auto files = vfs::Vfs::create(cfg, &err);
    CHECK(files != nullptr);
    if (!files) return;
    render::SurfaceFxLibrary lib;
    CHECK(lib.load(*files));
    std::printf("real surface data: %zu SurfaceFX, %zu TerrainDecalFX, %zu DynamicTrackFX\n", lib.surface_fx().size(), lib.decals().size(),
                lib.tracks().size());
    CHECK(lib.surface_fx().size() >= 30 && lib.decals().size() >= 18 && lib.tracks().size() >= 11);
    // Every decal / track a SurfaceFX names resolves (NONE excluded).
    uint32_t refs = 0, missing = 0;
    for (const render::SurfaceFxDef& d : lib.surface_fx())
        for (const render::SurfaceSettings& s : d.settings) {
            if (!s.decal.empty()) {
                ++refs;
                missing += lib.find_decal(s.decal) ? 0u : 1u;
            }
            if (!s.dynamic_track.empty()) {
                ++refs;
                missing += lib.find_track(s.dynamic_track) ? 0u : 1u;
            }
        }
    std::printf("real surface data: %u decal / track references, %u unresolved\n", refs, missing);
    CHECK(refs > 20 && missing == 0);
    const render::SurfaceFxDef* large = lib.find_surface_fx("EXPLOSION_SCORCH_MARK_LARGE");
    CHECK(large && large->find("dirt") && large->find("dirt")->decal == "EXPLOSION_SCORCH_LARGE" && large->find("water") &&
          large->find("water")->decal.empty());
    const render::SurfaceFxDef* gt = lib.find_surface_fx("Generic_Track");
    CHECK(gt && gt->find("grass")->dynamic_track == "Track_Bump" && gt->find("grass")->left_bone == "Tread_L");
    const render::DecalFxDef* massive = lib.find_decal("EXPLOSION_SCORCH_MASSIVE");
    CHECK(massive && massive->slot_scale == 2 && massive->mode == terrain::RenderMode::DecalBumpAlpha && massive->scale_w == 450.0f);
}

// ------------------------------------------------------------------------------------------- GPU
using Gpu = render::test::GpuCore;

using Offscreen = render::test::OffscreenWithDepth;  // alamo/render/offscreen.hpp

static bool render_frame(Gpu& g, render::Renderer& r, Offscreen& o, const render::ViewMatrices& vm, std::span<const render::Instance> inst,
                         render::GpuModel* resident, render::DrawStats& stats, render::DrawMode mode, const render::RecordOptions& ro,
                         std::span<const render::Instance> sky = {}, const float* clear = nullptr,
                         const std::function<void()>& mid_frame = {}) {
    rhi::Frame* f = g.ring.begin_frame();
    if (!f) return false;
    VkCommandBuffer cmd = f->cmd();
    const rhi::DeviceFns& fn = g.ctx.vkd();
    const rhi::AcquireResult acq = g.up.record_acquires(cmd);
    if (mid_frame) mid_frame();  // integration fixes: work done after begin_frame + this frame's acquires

    if (resident) r.make_resident(*resident);
    render::PassTarget pt;
    pt.color = o.color.handle;
    pt.color_view = o.color.view;
    pt.depth = o.depth.handle;
    pt.depth_view = o.depth.view;
    pt.extent = {o.w, o.h};
    pt.clear[0] = 0.0f;
    pt.clear[1] = 0.0f;
    pt.clear[2] = 0.25f;
    pt.clear[3] = 1.0f;
    if (clear) std::memcpy(pt.clear, clear, sizeof pt.clear);
    pt.color_after = rhi::ImageState::TransferSrc;
    const bool drawn = r.render(*f, cmd, pt, vm, inst, mode, ro, &stats, nullptr, sky);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {o.w, o.h, 1};
    fn.vkCmdCopyImageToBuffer(cmd, o.color.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, o.readback.handle, 1, &copy);
    const VkBufferMemoryBarrier2 hb = rhi::buffer_barrier(o.readback.handle, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                                          VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
    rhi::cmd_barrier(fn, cmd, {}, std::span<const VkBufferMemoryBarrier2>(&hb, 1));
    VkSemaphoreSubmitInfo wait = rhi::semaphore_info(g.up.timeline(), acq.wait_value, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
    rhi::FrameSubmit fs;
    if (acq.wait_value) fs.waits = {&wait, 1};
    if (!g.ring.end_frame(*f, fs)) return false;
    g.ring.wait_idle();
    g.alloc.invalidate(o.readback.alloc);
    return drawn;
}

// Two unit boxes: mesh BOX_ALT0 at x = -1.5, mesh BOX_ALT1 at x = +1.5.
static std::shared_ptr<assets::ModelAsset> alt_boxes() {
    auto m = render::debug_box_model("R5_ALT_BOXES.ALO", 1.0f);
    assets::Submesh second = m->submeshes[0];
    for (int pass = 0; pass < 2; ++pass) {
        assets::Submesh& sm = pass == 0 ? m->submeshes[0] : second;
        const float dx = pass == 0 ? -1.5f : 1.5f;
        for (uint32_t v = 0; v < sm.vertex_count; ++v) {
            assets::StaticVertex st{};
            std::memcpy(&st, sm.vertices.data() + static_cast<size_t>(v) * 64, sizeof st);
            st.position[0] += dx;
            std::memcpy(sm.vertices.data() + static_cast<size_t>(v) * 64, &st, sizeof st);
        }
        sm.bounds = {{dx - 1, -1, -1}, {dx + 1, 1, 1}};
    }
    second.mesh = 1;
    m->submeshes.push_back(second);
    m->meshes[0].name = "BOX_ALT0";
    assets::MeshInfo mi = m->meshes[0];
    mi.name = "BOX_ALT1";
    mi.first_submesh = 1;
    m->meshes.push_back(mi);
    m->bounds = {{-2.5f, -1, -1}, {2.5f, 1, 1}};
    m->sphere = {{0, 0, 0}, 3.0f};
    return m;
}

static double luma(const uint8_t* p) { return 0.299 * p[0] + 0.587 * p[1] + 0.114 * p[2]; }

// Mean luma of a w x h image region.
static double region_luma(const std::vector<uint8_t>& px, uint32_t w, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
    double s = 0;
    for (uint32_t y = y0; y < y1; ++y)
        for (uint32_t x = x0; x < x1; ++x) s += luma(&px[(static_cast<size_t>(y) * w + x) * 4]);
    return s / static_cast<double>((x1 - x0) * (y1 - y0));
}

static void write_png(const std::string& path, uint32_t w, uint32_t h, std::vector<uint8_t> rgba) {
    for (size_t i = 3; i < rgba.size(); i += 4) rgba[i] = 255;
    CHECK(render::write_png_rgba(path, w, h, rgba));
    std::printf("  wrote %s\n", path.c_str());
}

static void test_gpu_alt(Gpu& g, render::Renderer& r) {
    Offscreen o;
    CHECK(o.create(g, 256, 128));
    render::GpuModel model;
    std::string err;
    const bool up = r.upload_model(alt_boxes(), [](std::string_view, assets::TextureRole) { return std::shared_ptr<const assets::TextureAsset>(); },
                                   model, nullptr, &err);
    CHECK(up && model.submeshes.size() == 2);
    if (up) {
        CHECK(model.submeshes[0].alt == 0 && model.submeshes[1].alt == 1);
        const assets::Aabb db = model.drawn_bounds();
        CHECK(db.valid() && db.max.x < 0.0f);  // the default look is alt 0 only
        render::OrbitCamera cam;
        cam.target = {0, 0, 0};
        cam.yaw = -1.5707963f;
        cam.pitch = 0.0f;
        cam.distance = 12.0f;
        cam.fov_x = 0.9f;
        const render::ViewMatrices vm = render::make_view(cam, o.w, o.h, 1.0f, 100.0f);
        render::Instance in;
        in.model = &model;
        render::RecordOptions ro;
        ro.post = false;
        ro.shadows = false;
        ro.frustum_cull = false;
        double left[2] = {0, 0}, right[2] = {0, 0};
        for (int alt = 0; alt < 2; ++alt) {
            in.alt = alt;
            render::DrawStats st;
            // Integration fixes (flake seen under full ctest: the first frame ran before the model's upload was resident,
            // nothing drawn): redraw until the model is resident and drawn with compiled pipelines.
            for (int k = 0; k < 200; ++k) {
                CHECK(render_frame(g, r, o, vm, std::span<const render::Instance>(&in, 1), &model, st, render::DrawMode::Unlit, ro));
                if (model.resident() && st.draws > 0 && st.pending_pipeline == 0 && st.translation_pending == 0) break;
                r.wait_translations();
                r.wait_pipelines();
            }
            const std::vector<uint8_t> px = o.pixels();
            left[alt] = region_luma(px, o.w, 0, 0, o.w / 2, o.h);
            right[alt] = region_luma(px, o.w, o.w / 2, 0, o.w, o.h);
        }
        std::printf("gpu alt: alt 0 -> left %.1f / right %.1f, alt 1 -> left %.1f / right %.1f\n", left[0], right[0], left[1], right[1]);
        // Each alternate shows only its own box: one screen half lit, the other half lit for the other alt.
        const double d0 = left[0] - right[0], d1 = left[1] - right[1];
        CHECK(std::fabs(d0) > 20.0 && std::fabs(d1) > 20.0 && d0 * d1 < 0.0);
    }
    g.ring.wait_idle();
    if (up) r.destroy_model(model);
    o.destroy(g);
}

static void test_gpu_real(Gpu& g, const std::string& out_dir) {
    const std::string root = env_or_empty("ALAMO_FOC_DATA");
    if (root.empty()) {
        std::printf("gpu real data: ALAMO_FOC_DATA not set, skipped\n");
        return;
    }
    vfs::VfsConfig cfg;
    cfg.foc_root = root;
    std::string err;
    auto files = vfs::Vfs::create(cfg, &err);
    CHECK(files != nullptr);
    if (!files) return;
    render::EffectCache effects(files.get());
    assets::AssetCache cache(*files, effects.model_load_options());
    jobs::JobSystem js;
    render::Renderer rr;
    render::RendererDesc rd;
    rd.color_format = VK_FORMAT_R8G8B8A8_UNORM;
    rd.effects = &effects;
    rd.js = &js;
    CHECK(rr.init(g.ctx, g.alloc, g.up, rd));
    rr.set_frame_ring(&g.ring);
    render::SurfaceFxLibrary lib;
    CHECK(lib.load(*files));
    render::FogColors colors;
    {
        std::vector<uint8_t> xml;
        if (files->read("Data\\XML\\GameConstants.xml", xml)) CHECK(render::parse_fog_colors(xml, colors));
    }
    CHECK(colors.land_fog == terrain::kLandFowColor);
    Offscreen o;
    CHECK(o.create(g, 960, 540));
    {
        render::ModelStreamer streamer(rr, cache, js);
        render::MapScene scene;
        scene.set_objects_enabled(false);
        scene.set_runtime_decals_enabled(true);
        CHECK(scene.load(*files, "_MP_LAND_ENDOR", nullptr, serial_for, &err));
        CHECK(scene.start(rr, streamer, cache, {}, &err));
        const render::OrbitCamera cam = scene.tactical_camera(960.0f / 540.0f);
        const render::ViewMatrices vm = render::make_view(cam, o.w, o.h, render::MapScene::kNear, render::MapScene::kFar);
        render::RecordOptions ro;
        scene.apply(ro);
        const render::Float3 cc = scene.clear_color();
        const float clear[4] = {cc.x, cc.y, cc.z, 1.0f};
        // Sim fog: one revealing unit at the camera target (land grid over the playable box, 15-unit cells).
        render::FogRenderer fog_r;
        fog_r.set_colors(colors);
        std::shared_ptr<const render::FogFrameInput> fin;
#ifdef ALAMO_R5_HAVE_FOG
        {
            float mn[2], mx[2];
            CHECK(scene.map().playable_box(mn, mx));
            tactical::fog::FogOfWar fog;
            tactical::fog::FogSetup setup;
            setup.mode = tactical::fog::FogMode::Land;
            setup.box = {mn[0], mn[1], mx[0], mx[1]};
            setup.players = {{0, true, true}, {1, true, false}};
            fog.start(setup);
            tactical::fog::FogObject unit;
            unit.owner = 0;
            unit.x = cam.target.x;
            unit.y = cam.target.y;
            unit.sight_range = 180.0f;
            for (uint32_t frame = 1; frame <= 32; ++frame) {
                fog.decay_step(frame);
                fog.source_service(1, unit);
            }
            fin = render::fog_frame_input(fog.render_view(0));
            CHECK(fin && fin->usable());
        }
#else
        {
            const terrain::FowGridDesc d = terrain::make_fow_grid(scene.map());
            auto f = std::make_shared<render::FogFrameInput>();
            f->valid = true;
            f->width = d.width;
            f->height = d.height;
            f->x0 = d.x0;
            f->y0 = d.y0;
            f->x1 = d.x1;
            f->y1 = d.y1;
            f->cell_w = d.cell_x;
            f->cell_h = d.cell_y;
            f->state.assign(f->cells(), 0);
            f->fade.assign(f->cells(), 0);
            for (uint32_t cy = 0; cy < d.height; ++cy)
                for (uint32_t cx = 0; cx < d.width; ++cx) {
                    const std::array<float, 2> c = d.cell_center(cx, cy);
                    if (std::hypot(c[0] - cam.target.x, c[1] - cam.target.y) < 180.0f) f->state[cy * d.width + cx] = 255;
                }
            fin = f;
        }
#endif
        // Decorations: a scorch mark next to the target, a tank driving past it.
        std::string dir = (fs::temp_directory_path() / "alamo_render_r5_tests").string();
        const auto w = render::make_synthetic_sim_world(dir, &err);
        CHECK(w != nullptr);
        render::SnapshotTypeTable table;
        if (w) table.build(w->types, objects::ModeKind::Land);
        if (table.size() >= 2) {
            table.set_decorations(0, {"Generic_Track"}, "");
            table.set_decorations(1, {}, "EXPLOSION_SCORCH_MARK_LARGE");
        }
        render::SimDecorations deco(lib, table, &scene.map().terrain, 5);
        render::InterpolatedFrame f;
        for (uint64_t tick = 1; tick <= 90 && table.size() >= 2; ++tick) {
            f.tick = tick;
            render::SnapshotObject tank = sobj(1, 0);
            tank.type = 0;
            tank.position = {cam.target.x - 150.0f + 3.0f * static_cast<float>(tick), cam.target.y - 60.0f, cam.target.z};
            f.objects = {tank};
            if (tick >= 10) {
                render::SnapshotObject boom = sobj(2, 0);
                boom.type = 1;
                boom.position = {cam.target.x + 40.0f, cam.target.y + 20.0f,
                                 scene.map().terrain.sample_height(cam.target.x + 40.0f, cam.target.y + 20.0f)};
                f.objects.push_back(boom);
            }
            deco.update(f);
        }
        std::printf("gpu real: decorations: %u generators, %llu scorch spawned, %u live decals, %zu track meshes\n",
                    static_cast<uint32_t>(deco.generator_count()), static_cast<unsigned long long>(deco.stats().scorch_spawned),
                    deco.stats().live_decals, deco.track_meshes().size());
        CHECK(deco.stats().scorch_spawned == 1 && deco.track_meshes().size() == 1);
        // Settle (models / pipelines / translations), fog + decorations on.
        render::DrawStats st;
        bool done = false;
        for (int k = 0; k < 3200 && !done; ++k) {
            streamer.update();
            scene.update(rr, streamer);
            if (fin) fog_r.update(scene.world(), *fin, scene.space());
            deco.apply(scene.world());
            CHECK(render_frame(g, rr, o, vm, scene.instances(), nullptr, st, render::DrawMode::Lit, ro, scene.sky(), clear));
            const render::WorldStats& ws = scene.world().stats();
            done = scene.ready() && k > 2 && st.pending_pipeline == 0 && st.translation_pending == 0 && st.post_pending == 0 &&
                   ws.terrain_pending == 0 && ws.water_pending == 0 && ws.decorations.pending == 0 && ws.decorations.fow_draws > 0;
            if (!done && scene.ready()) {
                rr.wait_translations();
                rr.wait_pipelines();
            }
        }
        CHECK(done);
        CHECK(fog_r.active() && fog_r.stats().uploads == 1 && fog_r.stats().skipped_same > 0);
        const render::DecorationStats dst = scene.world().stats().decorations;
        std::printf("gpu real: fog %ux%u (%u clear / %u fogged cells), %u FOW patches, %u decals, %u dynamic tracks drawn\n", fog_r.grid().width(),
                    fog_r.grid().height(), fog_r.stats().clear_cells, fog_r.stats().fogged_cells, dst.fow_draws, dst.decals, dst.dynamic_tracks);
        CHECK(dst.decals >= 1 && dst.dynamic_tracks >= 1);
        const std::vector<uint8_t> fog_on = o.pixels();
        write_png(out_dir + "/r5_endor_fog.png", o.w, o.h, fog_on);
        // Fog off (FOW-active / render option off): same frame without the multiply.
        render::FogFrameInput off = *fin;
        off.render_option = false;
        fog_r.update(scene.world(), off, scene.space());
        CHECK(!fog_r.active() && !scene.world().fow_enabled());
        CHECK(render_frame(g, rr, o, vm, scene.instances(), nullptr, st, render::DrawMode::Lit, ro, scene.sky(), clear));
        const std::vector<uint8_t> fog_off = o.pixels();
        write_png(out_dir + "/r5_endor_nofog.png", o.w, o.h, fog_off);
        // Centre (revealed) unchanged within the blur, top band (far, fogged) darkened towards 130/255.
        const uint32_t cx0 = o.w / 2 - 30, cy0 = o.h / 2 - 30;
        const double c_on = region_luma(fog_on, o.w, cx0, cy0, cx0 + 60, cy0 + 60), c_off = region_luma(fog_off, o.w, cx0, cy0, cx0 + 60, cy0 + 60);
        const double t_on = region_luma(fog_on, o.w, 0, 0, o.w, 40), t_off = region_luma(fog_off, o.w, 0, 0, o.w, 40);
        std::printf("gpu real: centre luma fog %.1f / off %.1f; top band fog %.1f / off %.1f (ratio %.3f)\n", c_on, c_off, t_on, t_off,
                    t_off > 0 ? t_on / t_off : 0.0);
        CHECK(c_off > 5.0 && std::fabs(c_on / c_off - 1.0) < 0.08);
        CHECK(t_off > 5.0 && t_on / t_off < 0.75 && t_on / t_off > 0.35);
        // Decorations off vs on (fog off): the scorch decal and the track change pixels.
        scene.world().set_runtime_decals({});
        scene.world().set_dynamic_tracks({});
        CHECK(render_frame(g, rr, o, vm, scene.instances(), nullptr, st, render::DrawMode::Lit, ro, scene.sky(), clear));
        const std::vector<uint8_t> plain = o.pixels();
        size_t diff = 0;
        for (size_t i = 0; i < plain.size(); i += 4)
            diff += (std::abs(int(plain[i]) - int(fog_off[i])) + std::abs(int(plain[i + 1]) - int(fog_off[i + 1])) +
                     std::abs(int(plain[i + 2]) - int(fog_off[i + 2]))) > 12
                        ? 1u
                        : 0u;
        std::printf("gpu real: %zu pixels changed by the runtime decal + track\n", diff);
        CHECK(diff > 500);
        deco.apply(scene.world());
        CHECK(render_frame(g, rr, o, vm, scene.instances(), nullptr, st, render::DrawMode::Lit, ro, scene.sky(), clear));
        write_png(out_dir + "/r5_endor_decals.png", o.w, o.h, o.pixels());
        // Integration fixes: WorldRenderer::set_fog_of_war at any point of a frame. A grid set before the frame gets
        // its copy / acquire recorded by this frame's record_acquires; a second call after that (mid-frame)
        // supersedes the upload, whose image must survive until the frame completed (renderer deferred release).
        {
            g.ring.wait_idle();
            const uint32_t e0 = g.ctx.validation_errors(), w0 = g.ctx.validation_warnings();
            const terrain::FowGrid grid = fog_r.grid();
            uint32_t mid_ok = 0;
            for (int k = 0; k < 6; ++k) {
                if (k % 2 == 0) CHECK(scene.world().set_fog_of_war(grid));  // pending upload into this frame's acquires
                CHECK(render_frame(g, rr, o, vm, scene.instances(), nullptr, st, render::DrawMode::Lit, ro, scene.sky(), clear,
                                   [&] { mid_ok += scene.world().set_fog_of_war(grid) ? 1u : 0u; }));
            }
            for (int k = 0; k < 120 && scene.world().fow_upload_pending(); ++k)  // the last upload lands (transfer timing varies)
                CHECK(render_frame(g, rr, o, vm, scene.instances(), nullptr, st, render::DrawMode::Lit, ro, scene.sky(), clear));
            g.ring.wait_idle();
            rr.collect_released();
            const uint32_t de = g.ctx.validation_errors() - e0, dw = g.ctx.validation_warnings() - w0;
            std::printf("gpu real: set_fog_of_war mid-frame x%u: %u validation errors, %u warnings; fog %s, upload %s\n", mid_ok, de, dw,
                        scene.world().fow_enabled() ? "on" : "off", scene.world().fow_upload_pending() ? "pending" : "resident");
            CHECK(mid_ok == 6 && de == 0 && dw == 0 && scene.world().fow_enabled() && !scene.world().fow_upload_pending());
        }
        g.ring.wait_idle();
        scene.stop(rr);
        streamer.destroy_all();
    }
    g.ring.wait_idle();
    o.destroy(g);
    rr.shutdown();
}

// R3 / R5 stage 2 on real data: muzzle flash + last-seen ghost on _MP_LAND_ENDOR (RV_T2BTANK.ALO), the space
// reinforcement overlay on _MP_SPACE_ENDOR, T6 scene-model poses (EI_TROOPER idle).
static void test_gpu_real_stage2(Gpu& g, const std::string& out_dir) {
    const std::string root = env_or_empty("ALAMO_FOC_DATA");
    if (root.empty()) {
        std::printf("gpu real stage 2: ALAMO_FOC_DATA not set, skipped\n");
        return;
    }
    vfs::VfsConfig cfg;
    cfg.foc_root = root;
    std::string err;
    auto files = vfs::Vfs::create(cfg, &err);
    CHECK(files != nullptr);
    if (!files) return;
    render::EffectCache effects(files.get());
    assets::AssetCache cache(*files, effects.model_load_options());
    jobs::JobSystem js;
    render::Renderer rr;
    render::RendererDesc rd;
    rd.color_format = VK_FORMAT_R8G8B8A8_UNORM;
    rd.effects = &effects;
    rd.js = &js;
    CHECK(rr.init(g.ctx, g.alloc, g.up, rd));
    rr.set_frame_ring(&g.ring);
    // T6 scene models: a real idle clip poses and moves with the tick.
    {
        render::SceneModelAnimator anim(files.get());
        render::GpuModel m;
        m.uid = 777;
        m.asset = cache.model("EI_TROOPER.ALO");
        CHECK(m.asset != nullptr);
        if (m.asset) {
            const std::vector<render::Mat3x4> p0(anim.pose(m, 0).begin(), anim.pose(m, 0).end());
            const std::span<const render::Mat3x4> p1 = anim.pose(m, 20);
            CHECK(p0.size() == m.asset->skeleton.size() && p1.size() == p0.size() && anim.animated() == 1);
            CHECK(!p0.empty() && std::memcmp(p0.data(), p1.data(), p0.size() * sizeof(render::Mat3x4)) != 0);
            std::printf("gpu real stage 2: EI_TROOPER idle pose %zu bones, moves between ticks 0 and 20\n", p0.size());
        }
    }
    const std::string dir = (fs::temp_directory_path() / "alamo_render_r5_tests").string();
    const auto w = render::make_synthetic_sim_world(dir, &err);
    CHECK(w != nullptr);
    if (!w) return;
    render::SnapshotTypeTable table;
    table.build(w->types, objects::ModeKind::Land);
    const objects::TypeIndex marker = table.find("Sim_Marker");
    CHECK(marker != objects::kNone);
    if (marker == objects::kNone) return;
    table.set_ghosts(marker, true, false);
    render::GpuModel tank;
    const bool up = rr.upload_model(cache.model("RV_T2BTANK.ALO"),
                                    [&cache](std::string_view n, assets::TextureRole role) { return cache.texture(n, role); }, tank, &js, &err);
    CHECK(up);
    Offscreen o;
    CHECK(o.create(g, 960, 540));
    auto settle = [&](render::MapScene& scene, render::ModelStreamer& streamer, const render::ViewMatrices& vm, const render::RecordOptions& ro,
                      const float* clear, const std::function<std::vector<render::Instance>()>& insts, bool space) {
        render::DrawStats st;
        bool done = false;
        for (int k = 0; k < 3200 && !done; ++k) {
            streamer.update();
            scene.update(rr, streamer);
            const std::vector<render::Instance> in = insts();
            CHECK(render_frame(g, rr, o, vm, in, up ? &tank : nullptr, st, render::DrawMode::Lit, ro, scene.sky(), clear));
            const render::WorldStats& ws = scene.world().stats();
            done = scene.ready() && k > 2 && st.pending_pipeline == 0 && st.translation_pending == 0 && st.post_pending == 0 &&
                   ws.terrain_pending == 0 && ws.water_pending == 0 && ws.decorations.pending == 0 &&
                   (space ? ws.decorations.space_fow_draws > 0 : ws.decorations.fow_draws > 0) && (!up || tank.resident());
            if (!done && scene.ready()) {
                rr.wait_translations();
                rr.wait_pipelines();
            }
        }
        CHECK(done);
        return o.pixels();
    };
    auto count_diff = [](const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
        size_t d = 0;
        for (size_t i = 0; i + 3 < a.size() && i + 3 < b.size(); i += 4)
            d += (std::abs(int(a[i]) - int(b[i])) + std::abs(int(a[i + 1]) - int(b[i + 1])) + std::abs(int(a[i + 2]) - int(b[i + 2]))) > 12 ? 1u : 0u;
        return d;
    };
    // ---- land: muzzle + ghost
    if (up) {
        render::ModelStreamer streamer(rr, cache, js);
        render::MapScene scene;
        scene.set_objects_enabled(false);
        CHECK(scene.load(*files, "_MP_LAND_ENDOR", nullptr, serial_for, &err));
        CHECK(scene.start(rr, streamer, cache, {}, &err));
        render::OrbitCamera cam = scene.tactical_camera(960.0f / 540.0f);
        cam.distance = cam.radius = 260.0f;
        const render::ViewMatrices vm = render::make_view(cam, o.w, o.h, render::MapScene::kNear, render::MapScene::kFar);
        render::RecordOptions ro;
        scene.apply(ro);
        const render::Float3 cc = scene.clear_color();
        const float clear[4] = {cc.x, cc.y, cc.z, 1.0f};
        // Fog: only a disc around the camera target is visible (state 255), the rest fogged (state 0).
        const terrain::FowGridDesc d = terrain::make_fow_grid(scene.map());
        auto fog_all = std::make_shared<render::FogFrameInput>();
        fog_all->valid = true;
        fog_all->width = d.width;
        fog_all->height = d.height;
        fog_all->x0 = d.x0;
        fog_all->y0 = d.y0;
        fog_all->x1 = d.x1;
        fog_all->y1 = d.y1;
        fog_all->cell_w = d.cell_x;
        fog_all->cell_h = d.cell_y;
        fog_all->state.assign(fog_all->cells(), 255);
        fog_all->fade.assign(fog_all->cells(), 0);
        fog_all->frame = 100;
        fog_all->last_decay = 80;
        auto fog_disc = std::make_shared<render::FogFrameInput>(*fog_all);
        for (uint32_t cy = 0; cy < d.height; ++cy)
            for (uint32_t cx = 0; cx < d.width; ++cx) {
                const std::array<float, 2> c = d.cell_center(cx, cy);
                if (std::hypot(c[0] - cam.target.x, c[1] - cam.target.y) > 70.0f) fog_disc->state[cy * d.width + cx] = 0;
            }
        render::FogRenderer fog_r;
        FakeModels models;
        models.model = &tank;
        render::SimInstanceBuilder builder(table);
        builder.set_fog_smooth_time(0.0f);
        auto ground = [&](float x, float y) { return Vec3{x, y, scene.map().terrain.sample_height(x, y)}; };
        render::SnapshotObject u_near = sobj(1, 0), u_far = sobj(2, 0);
        u_near.type = u_far.type = marker;
        u_near.position = ground(cam.target.x - 25.0f, cam.target.y + 10.0f);
        u_near.facing = {0, 1, 0};
        u_far.position = ground(cam.target.x + 95.0f, cam.target.y + 40.0f);
        u_far.facing = {-1, 0, 0};
        render::InterpolatedFrame f;
        auto captured = std::make_shared<render::SimSnapshot>();
        f.held = captured;
        captured->fog = fog_all;
        f.objects = {u_near, u_far};
        f.tick = 1;
        std::vector<render::Instance> main, bg;
        builder.build(f, models, main, bg);  // both seen: last state recorded
        // Now `far` is fogged (hidden) and moves on; `near` fires MuzzleA_00.
        captured->fog = fog_disc;
        f.objects[1].flags = render::kSnapFogHidden;
        f.objects[1].position = ground(cam.target.x + 400.0f, cam.target.y + 400.0f);
        f.tick = 2;
        bool muzzle = true, ghosts = true;
        auto insts = [&] {
            captured->muzzles.clear();
            if (muzzle) captured->muzzles.push_back({1, "MuzzleA_00", -1});
            builder.set_ghosts_enabled(ghosts);
            ++f.tick;
            builder.build(f, models, main, bg);
            return main;
        };
        fog_r.update(scene.world(), *fog_disc, false);
        const std::vector<uint8_t> shot = settle(scene, streamer, vm, ro, clear, insts, false);
        render::SimInstanceStats ist;
        builder.build(f, models, main, bg, &ist);
        std::printf("gpu real stage 2: builder %u drawn, %u ghosts, %u muzzle sub-objects\n", ist.drawn, ist.ghosts, ist.muzzle_meshes);
        CHECK(ist.ghosts == 1 && ist.muzzle_meshes >= 1 && builder.has_ghost(2));
        write_png(out_dir + "/r5_endor_ghost_muzzle.png", o.w, o.h, shot);
        render::DrawStats st;
        CHECK(render_frame(g, rr, o, vm, insts(), &tank, st, render::DrawMode::Lit, ro, scene.sky(), clear));
        std::printf("gpu real stage 2: %u instances, %u culled, %u draws (%u lit), tank at (%.0f, %.0f, %.0f), %zu submeshes\n", st.instances,
                    st.culled, st.draws, st.lit_draws, u_near.position.x, u_near.position.y, u_near.position.z, tank.submeshes.size());
        std::printf("gpu real stage 2: tank bounds (%.1f %.1f %.1f)-(%.1f %.1f %.1f), camera target (%.0f, %.0f, %.0f) distance %.0f\n",
                    tank.bounds.min.x, tank.bounds.min.y, tank.bounds.min.z, tank.bounds.max.x, tank.bounds.max.y, tank.bounds.max.z,
                    cam.target.x, cam.target.y, cam.target.z, cam.distance);
        muzzle = false;
        CHECK(render_frame(g, rr, o, vm, insts(), &tank, st, render::DrawMode::Lit, ro, scene.sky(), clear));
        const size_t dm = count_diff(shot, o.pixels());
        muzzle = true;
        ghosts = false;
        CHECK(render_frame(g, rr, o, vm, insts(), &tank, st, render::DrawMode::Lit, ro, scene.sky(), clear));
        const size_t dg = count_diff(shot, o.pixels());
        std::printf("gpu real stage 2: %zu pixels from the muzzle flash, %zu from the ghost\n", dm, dg);
        CHECK(dm > 20 && dg > 200);
        g.ring.wait_idle();
        scene.stop(rr);
        streamer.destroy_all();
    }
    // ---- space: reinforcement overlay
    {
        render::ModelStreamer streamer(rr, cache, js);
        render::MapScene scene;
        scene.set_objects_enabled(false);
        CHECK(scene.load(*files, "_MP_SPACE_ENDOR", nullptr, serial_for, &err));
        CHECK(scene.start(rr, streamer, cache, {}, &err));
        const render::OrbitCamera cam = scene.tactical_camera(960.0f / 540.0f);
        const render::ViewMatrices vm = render::make_view(cam, o.w, o.h, render::MapScene::kNear, render::MapScene::kFar);
        render::RecordOptions ro;
        scene.apply(ro);
        const float clear[4] = {0, 0, 0, 1};
        const terrain::FowGridDesc d = terrain::make_fow_grid(scene.map());
        render::FogFrameInput fin;
        fin.valid = true;
        fin.width = d.width;
        fin.height = d.height;
        fin.x0 = d.x0;
        fin.y0 = d.y0;
        fin.x1 = d.x1;
        fin.y1 = d.y1;
        fin.cell_w = d.cell_x;
        fin.cell_h = d.cell_y;
        fin.state.assign(fin.cells(), 0);
        fin.fade.assign(fin.cells(), 0);
        for (uint32_t cy = 0; cy < d.height; ++cy)
            for (uint32_t cx = 0; cx < d.width / 2; ++cx) fin.state[cy * d.width + cx] = 255;  // west half visible
        render::FogRenderer fog_r;
        fog_r.update(scene.world(), fin, true);
        auto none = [] { return std::vector<render::Instance>(); };
        const std::vector<uint8_t> plain = settle(scene, streamer, vm, ro, clear, none, true);
        write_png(out_dir + "/r5_space_fow.png", o.w, o.h, plain);
        fog_r.set_space_reinforce(true);
        CHECK(fog_r.update(scene.world(), fin, true) && scene.world().space_fow_reinforce());
        const std::vector<uint8_t> reinf = settle(scene, streamer, vm, ro, clear, none, true);
        write_png(out_dir + "/r5_space_reinforce.png", o.w, o.h, reinf);
        const size_t dr = count_diff(plain, reinf);
        std::printf("gpu real stage 2: reinforcement overlay changes %zu pixels (%u space FOW draws)\n", dr,
                    scene.world().stats().decorations.space_fow_draws);
        CHECK(dr > 1000);
        g.ring.wait_idle();
        scene.stop(rr);
        streamer.destroy_all();
    }
    g.ring.wait_idle();
    if (up) rr.destroy_model(tank);
    o.destroy(g);
    rr.shutdown();
}

// #733 the occlusion silhouette on the GPU with the FoC shaders: RendererDesc::occlusion_silhouettes gives every drawn render
// submesh of RV_T2BTANK a MeshOccludedUnit / RSkinOccludedUnit copy (bucket Occluded, sharing its buffers), and a tank behind
// a nearer one shows through it in the silhouette colour only while Instance::silhouette is set.
static void test_gpu_silhouette(Gpu& g) {
    const std::string root = env_or_empty("ALAMO_FOC_DATA");
    if (root.empty()) {
        std::printf("gpu silhouette: ALAMO_FOC_DATA not set, skipped\n");
        return;
    }
    vfs::VfsConfig cfg;
    cfg.foc_root = root;
    if (const std::string eaw = env_or_empty("ALAMO_EAW_DATA"); !eaw.empty()) cfg.eaw_root = eaw;
    std::string err;
    auto files = vfs::Vfs::create(cfg, &err);
    CHECK(files != nullptr);
    if (!files) return;
    render::EffectCache effects(files.get());
    assets::AssetCache cache(*files, effects.model_load_options());
    jobs::JobSystem js;
    render::Renderer rr;
    render::RendererDesc rd;
    rd.color_format = VK_FORMAT_R8G8B8A8_UNORM;
    rd.effects = &effects;
    rd.js = &js;
    rd.occlusion_silhouettes = true;
    CHECK(rr.init(g.ctx, g.alloc, g.up, rd));
    rr.set_frame_ring(&g.ring);
    render::GpuModel tank;
    const bool up = rr.upload_model(cache.model("RV_T2BTANK.ALO"),
                                    [&cache](std::string_view n, assets::TextureRole role) { return cache.texture(n, role); }, tank, &js, &err);
    CHECK(up);
    size_t own = 0, sil = 0;
    bool variants_ok = true;
    for (const render::GpuSubmesh& s : tank.submeshes) {
        if (!s.silhouette) {
            CHECK(sil == 0);  // the variants follow the model's own submeshes
            ++own;
            continue;
        }
        ++sil;
        bool shared = false;
        for (size_t k = 0; k < own; ++k)
            shared = shared || (tank.submeshes[k].vertices.handle == s.vertices.handle && tank.submeshes[k].submesh == s.submesh &&
                                tank.submeshes[k].skinned == s.skinned);
        variants_ok = variants_ok && shared && s.bucket == render::PhaseBucket::Occluded && s.lit == render::LitStatus::Lit &&
                      (s.effect_name == (s.skinned ? "RSKINOCCLUDEDUNIT" : "MESHOCCLUDEDUNIT"));
    }
    std::printf("gpu silhouette: RV_T2BTANK %zu submeshes + %zu silhouette variants\n", own, sil);
    CHECK(up && sil > 0 && variants_ok);
    Offscreen o;
    CHECK(o.create(g, 256, 256));
    const assets::Sphere bs = tank.drawn_sphere();
    const float r = std::max(bs.radius, 1.0f);
    render::OrbitCamera cam;
    cam.target = {bs.center.x, bs.center.y, bs.center.z};
    cam.yaw = -1.5707963f;  // looking along +Y
    cam.pitch = 0.0f;
    cam.distance = 8.0f * r;
    cam.fov_x = 0.6f;
    cam.radius = 4.0f * r;
    render::ViewMatrices vm = render::make_view(cam, o.w, o.h);
    render::Instance in[2];
    in[0].model = in[1].model = &tank;
    in[1].transform.m[1][3] = -3.0f * r;  // the occluder, between the camera and in[0]
    in[0].silhouette_color = {1, 0, 0, 128.0f / 255.0f};
    render::RecordOptions ro;
    ro.post = false;
    ro.shadows = false;
    const auto frame = [&](bool on, size_t count) {
        in[0].silhouette = on;
        render::DrawStats st;
        for (int k = 0; k < 400; ++k) {
            CHECK(render_frame(g, rr, o, vm, std::span<const render::Instance>(in, count), up ? &tank : nullptr, st, render::DrawMode::Lit, ro));
            if (tank.resident() && st.draws > 0 && st.pending_pipeline == 0 && st.translation_pending == 0 && k > 1) break;
            rr.wait_translations();
            rr.wait_pipelines();
        }
        CHECK(st.pending_pipeline == 0 && st.translation_pending == 0);
        return o.pixels();
    };
    const std::vector<uint8_t> off = frame(false, 2), on = frame(true, 2);
    in[0].silhouette_color = {0, 0, 1, 128.0f / 255.0f};  // the colour is per instance (no param_overrides set)
    const std::vector<uint8_t> blue = frame(true, 2);
    size_t changed = 0;
    long long dr = 0, dg = 0, db = 0;
    for (size_t i = 0; i + 3 < off.size() && i + 3 < on.size() && i + 3 < blue.size(); i += 4) {
        const int a = std::abs(int(on[i]) - int(off[i])) + std::abs(int(on[i + 1]) - int(off[i + 1])) + std::abs(int(on[i + 2]) - int(off[i + 2]));
        if (a <= 12) continue;
        ++changed;
        dr += int(on[i]) - int(off[i]);
        dg += int(on[i + 1]) - int(off[i + 1]);
        db += int(blue[i + 2]) - int(on[i + 2]);
    }
    std::printf("gpu silhouette: %zu pixels tinted behind the occluder (red %+lld, green %+lld; then blue: blue %+lld)\n", changed, dr,
                dg, db);
    // The hidden tank shows through the nearer one, blended halfway to the instance's colour.
    CHECK(changed > 200 && dr > 0 && dg < 0 && db > 0);
    {   // #2117: alone, a unit is tinted only where it hides parts of itself (411 pixels here; 699 where the silhouette also
        // passed the depth test against the surface it is made from), at the origin and thousands of units from it.
        const auto tinted = [&](const render::Float3& at) {
            in[0].transform.m[0][3] = at.x;
            in[0].transform.m[1][3] = at.y;
            render::OrbitCamera c = cam;
            c.target = {bs.center.x + at.x, bs.center.y + at.y, bs.center.z};
            vm = render::make_view(c, o.w, o.h, 1.0f, 15007.5f);
            const std::vector<uint8_t> plain = frame(false, 1), lit = frame(true, 1);
            size_t n = 0;
            for (size_t i = 0; i + 3 < plain.size(); i += 4)
                n += std::abs(int(plain[i]) - int(lit[i])) + std::abs(int(plain[i + 2]) - int(lit[i + 2])) > 12 ? 1u : 0u;
            return n;
        };
        const size_t near_origin = tinted({0, 0, 0}), far_out = tinted({4500, 7700, 0});
        std::printf("gpu silhouette: a lone tank has %zu tinted pixels at the origin, %zu far from it\n", near_origin, far_out);
        CHECK(near_origin < 550 && far_out < 550);
    }
    g.ring.wait_idle();
    if (up) rr.destroy_model(tank);
    o.destroy(g);
    rr.shutdown();
}

static void test_gpu(const std::string& src_dir, const std::string& out_dir) {
    const bool do_vk = alamo::test::run_vulkan_part();
    const bool do_rvk = alamo::test::run_retail_vulkan_part();
    if (!do_vk && !do_rvk) return;
    const bool strict = render::setup_validation_env(src_dir);
    {
        rhi::Loader probe;
        if (!probe.open()) {
            std::printf("SKIP gpu: no Vulkan loader\n");
            return;
        }
    }
    Gpu g;
    rhi::ContextDesc cd;
    cd.app_name = "alamo_render_r5_tests";
    cd.validation = strict ? rhi::Validation::Required : rhi::Validation::IfAvailable;
    if (!g.ctx.init(cd)) {
        CHECK(!strict);
        std::printf("SKIP gpu: no suitable Vulkan 1.3 device\n");
        return;
    }
    std::printf("gpu: %s, validation %s%s\n", g.ctx.caps().name.c_str(), g.ctx.validation_enabled() ? "on" : "off", strict ? " (required)" : "");
    rhi::FrameRingDesc fd;
    fd.frames_in_flight = 2;
    fd.uniform_bytes = 16ull << 20;
    fd.recording_threads = jobs::JobSystem::default_worker_count() + 1;
    CHECK(g.alloc.init(g.ctx) && g.up.init(g.ctx, g.alloc) && g.ring.init(g.ctx, g.alloc, fd));
    if (do_vk) {
        render::Renderer r;
        render::RendererDesc rd;
        rd.color_format = VK_FORMAT_R8G8B8A8_UNORM;
        rd.depth_format = VK_FORMAT_D32_SFLOAT;
        const bool ok = r.init(g.ctx, g.alloc, g.up, rd);
        CHECK(ok);
        r.set_frame_ring(&g.ring);
        if (ok) test_gpu_alt(g, r);
        g.ring.wait_idle();
        r.shutdown();
    }
    if (do_rvk) {
        test_gpu_real(g, out_dir);
        test_gpu_real_stage2(g, out_dir);
        test_gpu_silhouette(g);
    }
    g.ring.shutdown();
    g.up.shutdown();
    g.alloc.shutdown();
    CHECK(rhi::report_shutdown(g.ctx).clean());
}

// ------------------------------------------------------------------------------------------- R5 stealth + fog springs
// ABILITY_VISUALS 1.1 / 1.2 / 1.3 / 1.4: the critically damped spring, the Stealth_Color multiply, the hardpoint mesh mask,
// the shadow bit and the 0.25 s HideWhenFogged spring.
static void test_stealth_spring() {
    for (const double T : {0.3, 0.5, 0.8}) {  // the float spring against an independent double-precision reference
        render::SmoothSpring s;
        for (int i = 1; i <= 90; ++i) {
            render::smooth_damp(s, 1.0f, static_cast<float>(T));
            double vel = 0.0;
            const double ref = ref_spring(0.0, 1.0, T, i, &vel);
            CHECK(std::fabs(s.value - ref) < 1e-4 && std::fabs(s.velocity - vel) < 1e-3);
        }
    }
    {  // ~90 % of the way after 2 T (T = 0.6 s: 36 ticks), monotone, no overshoot, converges
        render::SmoothSpring s;
        float prev = 0.0f, peak = 0.0f;
        bool mono = true;
        for (int i = 1; i <= 36; ++i) {
            render::smooth_damp(s, 1.0f, 0.6f);
            mono = mono && s.value >= prev;
            prev = s.value;
            peak = std::max(peak, s.value);
        }
        CHECK(mono && s.value > 0.88f && s.value < 0.95f && peak <= 1.0f);
        render::smooth_damp_steps(s, 1.0f, 0.6f, 300);
        CHECK(s.value > 0.9999f && s.value <= 1.0f);
        render::smooth_damp_steps(s, 0.0f, 0.6f, 0);  // zero steps: nothing
        CHECK(s.value > 0.9999f);
        render::smooth_damp_steps(s, 0.0f, 0.6f, 1000000);  // capped, converged
        CHECK(std::fabs(s.value) < 1e-4f);
    }
    {  // T <= 0: instant
        render::SmoothSpring s{0.4f, 0.7f};
        render::smooth_damp(s, 1.0f, 0.0f);
        CHECK(s.value == 1.0f && s.velocity == 0.0f);
    }
    const float red[4] = {1.0f, 0.25f, 0.25f, 0.47f};
    {  // StealthFx: tint = lerp(white, colour, v) above 0.01; white below
        render::StealthFx fx;
        fx.snap(false, false);
        CHECK(!fx.tinted() && fx.tint(red).x == 1.0f && fx.tint(red).w == 1.0f && !fx.shadow_dropped());
        fx.snap(true, false);
        const materials::float4 full = fx.tint(red);
        CHECK(fx.tinted() && full.x == 1.0f && full.y == 0.25f && full.z == 0.25f && std::fabs(full.w - 0.47f) < 1e-6f && fx.shadow_dropped());
        render::StealthFx mid;
        mid.snap(false, false);
        mid.step(true, false, 0.5f, 10);
        const float v = mid.value();
        const materials::float4 t = mid.tint(red);
        CHECK(v > 0.05f && v < 0.95f && mid.tinted());
        CHECK(std::fabs(t.y - (1.0f + (0.25f - 1.0f) * v)) < 1e-6f && std::fabs(t.w - (1.0f + (0.47f - 1.0f) * v)) < 1e-6f);
        // below 0.01 the multiply is not applied
        render::StealthFx lo;
        lo.snap(false, false);
        lo.step(true, false, 0.5f, 1);
        CHECK(lo.value() > 0.0f && lo.value() < 0.01f && !lo.tinted() && lo.tint(red).y == 1.0f);
    }
    {  // shadow bit: Stealth_Ability keeps it lost, Force_Cloak restores it once target 0 and v < 0.01
        render::StealthFx st, cl;
        st.step(true, false, 0.3f, 5);
        cl.step(true, true, 0.3f, 5);
        CHECK(st.shadow_dropped() && cl.shadow_dropped() && cl.cloak() && !st.cloak());
        st.step(false, false, 0.3f, 3);
        cl.step(false, true, 0.3f, 3);
        CHECK(st.tinted() && cl.tinted() && st.shadow_dropped() && cl.shadow_dropped());  // still fading
        st.step(false, false, 0.3f, 300);
        cl.step(false, true, 0.3f, 300);
        CHECK(!st.tinted() && !cl.tinted());
        CHECK(st.shadow_dropped() && !cl.shadow_dropped());
    }
}

// 1.3: the mesh / proxy named like a hardpoint's Model_To_Attach (upper-cased, cut at .ALO) is hidden.
static void test_stealth_hardpoint_mask() {
    assets::ModelAsset ma;
    for (const char* n : {"HULL", "Hp_Turret_A", "BASEMESH_X", "HP_OTHER"}) {
        assets::MeshInfo mi;
        mi.name = n;
        ma.meshes.push_back(mi);
    }
    for (const char* n : {"hp_gun_b", "NOT_A_HP"}) {
        assets::Proxy p;
        p.name = n;
        ma.proxies.push_back(p);
    }
    render::HardpointLayout lay;
    lay.meshes = 4;
    lay.proxies = 2;
    lay.hardpoints = 4;
    lay.attach_model = {"Art/Models/HP_TURRET_A.ALO", "HP_Gun_B.alo", "", "no_such_mesh.alo"};
    std::vector<uint8_t> mask(lay.sub_objects(), 0);
    mask[3] = 1;  // HP_OTHER already hidden for another reason: not counted
    const uint32_t n = render::hide_hardpoint_meshes(ma, lay, mask);
    CHECK(n == 2);
    CHECK(mask[0] == 0 && mask[1] == 1 && mask[2] == 0 && mask[3] == 1);  // meshes
    CHECK(mask[lay.proxy_index(0)] == 1 && mask[lay.proxy_index(1)] == 0);  // proxies
    CHECK(mask[lay.attachment_index(0)] == 0);                              // attachment bits are the builder's business
    CHECK(render::hide_hardpoint_meshes(ma, lay, mask) == 0);               // idempotent
}

// Builder: tint / shadow / spring timing / break override / fog spring.
static void test_land_terrain_model() {
    // #733 Land_Terrain_Model_Mapping (0x375380): the first pair whose environment matches, else none
    // ledger: verifies GameObjectType.Land_Terrain_Model_Mapping
    const std::vector<std::string> m = {"Temperate", "EI_TROOPER.ALO", "Arctic", "EI_TROOPER_Snow.ALO", "Desert",
                                        "EI_TROOPER_Sand.ALO", "arctic", "second.alo", "Swamp"};
    CHECK(render::land_terrain_model(m, "Arctic") == "EI_TROOPER_Snow.ALO");
    CHECK(render::land_terrain_model(m, "DESERT") == "EI_TROOPER_Sand.ALO");
    CHECK(render::land_terrain_model(m, "Urban").empty() && render::land_terrain_model(m, "").empty());
    CHECK(render::land_terrain_model(m, "Swamp").empty());  // a dangling environment has no model
    std::printf("land terrain model mapping: OK\n");
}

static void test_stealth_builder() {
    const std::string dir = (fs::temp_directory_path() / "alamo_render_r5_tests").string();
    std::string err;
    const auto w = render::make_synthetic_sim_world(dir, &err);
    CHECK(w != nullptr);
    if (!w) return;
    render::SnapshotTypeTable table;
    table.build(w->types, objects::ModeKind::Space);
    const float red[4] = {1.0f, 0.25f, 0.25f, 0.5f};
    const float blue[4] = {0.5f, 0.5f, 1.0f, 0.25f};
    table.set_stealth(0, red, 0.5f);
    table.set_stealth(0, blue, 0.4f, true);
    render::GpuModel gm;
    auto ma = three_bone_model();
    for (const char* n : {"BASEMESH_HULL", "STEALTH_SHELL"}) {
        assets::MeshInfo mi;
        mi.name = n;
        mi.attach_bone = 1;
        ma->meshes.push_back(mi);
    }
    gm.asset = ma;
    gm.mesh_hidden = {0, 0, 0, 0, 1};
    gm.max_alt = 1;
    FakeModels models;
    models.model = &gm;
    std::vector<render::Instance> main, bg;
    render::SimInstanceStats st;
    {
        render::SimInstanceBuilder b(table);
        render::InterpolatedFrame f;
        f.objects = {sobj(1, 0)};
        f.tick = 1;
        b.build(f, models, main, bg, &st);
        CHECK(main.size() == 1 && main[0].light_scale.x == 1.0f && main[0].light_scale.w == 1.0f && !main[0].no_shadow);
        CHECK(st.stealth_tinted == 0 && st.stealth_no_shadow == 0 && b.stealth_value(1) == 0.0f);
        f.objects[0].flags = render::kSnapStealthMeshes;
        f.tick = 2;
        b.build(f, models, main, bg, &st);  // 1 tick: v < 0.01, the shadow caster is already gone, the mesh swap is instant
        CHECK(std::fabs(b.stealth_value(1) - ref_spring(0.0, 1.0, 0.5, 1)) < 1e-4);
        CHECK(main.size() == 1 && main[0].no_shadow && st.stealth_no_shadow == 1 && st.stealth_tinted == 0 && st.stealthed == 1);
        CHECK(main[0].mesh_hidden.size() >= 5 && main[0].mesh_hidden[3] == 1 && main[0].mesh_hidden[4] == 0);
        f.tick = 32;  // 30 more steps
        b.build(f, models, main, bg, &st);
        const double v = ref_spring(0.0, 1.0, 0.5, 31);
        CHECK(std::fabs(b.stealth_value(1) - v) < 1e-4 && v > 0.9);
        CHECK(main.size() == 1 && st.stealth_tinted == 1);
        if (main.size() == 1) {
            const render::Instance& in = main[0];
            CHECK(std::fabs(in.light_scale.x - 1.0) < 1e-6 && std::fabs(in.light_scale.y - (1.0 + (0.25 - 1.0) * v)) < 1e-4 &&
                  std::fabs(in.light_scale.w - (1.0 + (0.5 - 1.0) * v)) < 1e-4);
        }
        f.tick = 32;  // same tick: no step
        b.build(f, models, main, bg, &st);
        CHECK(std::fabs(b.stealth_value(1) - v) < 1e-4);
        // Off again: the mesh swap reverses at once, the tint fades with the same T, the Stealth_Ability object keeps its
        // shadow bit lost for good.
        f.objects[0].flags = 0;
        f.tick = 40;
        b.build(f, models, main, bg, &st);
        CHECK(b.stealth_value(1) < v - 0.1 && b.stealth_value(1) > 0.0f);  // fading out
        CHECK(st.stealthed == 0 && main.size() == 1 && main[0].no_shadow && st.stealth_tinted == 1);
        f.tick = 400;
        b.build(f, models, main, bg, &st);
        CHECK(b.stealth_value(1) < 0.01f && main.size() == 1 && main[0].light_scale.y == 1.0f && main[0].no_shadow &&
              b.stealth_shadow_dropped(1));
    }
    {  // Force_Cloak: the shadow comes back below 0.01; the colour / time are the cloak ones; the break override is 0.3 s
        render::SimInstanceBuilder b(table);
        render::InterpolatedFrame f;
        f.objects = {sobj(1, 0), sobj(2, 10), sobj(3, 20)};
        for (render::SnapshotObject& o : f.objects) {
            o.flags = render::kSnapStealthMeshes;  // all three appear stealthed: they start converged at 1
            o.ability_bits[0] = uint64_t{1} << render::kAbilityForceCloak;
        }
        f.objects[2].ability_bits[0] = 0;  // a plain Stealth_Ability object
        f.tick = 1;
        b.build(f, models, main, bg, &st);
        CHECK(main.size() == 3 && b.stealth_value(1) == 1.0f && st.stealth_tinted == 3);
        CHECK(main[0].light_scale.x == 0.5f && main[0].light_scale.z == 1.0f && main[0].light_scale.w == 0.25f);  // cloak colour
        CHECK(main[2].light_scale.x == 1.0f && main[2].light_scale.y == 0.25f && main[2].light_scale.w == 0.5f);   // stealth colour
        // Off: object 1 with the type's cloak T (0.4), object 2 with the 0.3 s break override, object 3 with the stealth T (0.5).
        for (render::SnapshotObject& o : f.objects) o.flags = 0;
        f.objects[1].stealth_time = render::kStealthBreakFade;
        f.tick = 7;  // 6 steps
        b.build(f, models, main, bg, &st);
        CHECK(std::fabs(b.stealth_value(1) - ref_spring(1.0, 0.0, 0.4, 6)) < 1e-4);
        CHECK(std::fabs(b.stealth_value(2) - ref_spring(1.0, 0.0, 0.3, 6)) < 1e-4);
        CHECK(std::fabs(b.stealth_value(3) - ref_spring(1.0, 0.0, 0.5, 6)) < 1e-4);
        CHECK(b.stealth_value(2) < b.stealth_value(1) && b.stealth_value(1) < b.stealth_value(3));
        f.tick = 307;
        b.build(f, models, main, bg, &st);
        CHECK(main.size() == 3);
        CHECK(!b.stealth_shadow_dropped(1) && !b.stealth_shadow_dropped(2) && b.stealth_shadow_dropped(3));
        CHECK(!main[0].no_shadow && !main[1].no_shadow && main[2].no_shadow && st.stealth_tinted == 0);
    }
    {  // A type with no stealth data: the swap and the shadow follow the flag, no tint, instant.
        render::SnapshotTypeTable bare;
        bare.build(w->types, objects::ModeKind::Space);
        render::SimInstanceBuilder b(bare);
        render::InterpolatedFrame f;
        f.objects = {sobj(1, 0)};
        f.tick = 1;
        b.build(f, models, main, bg, &st);
        f.objects[0].flags = render::kSnapStealthMeshes;
        f.tick = 2;
        b.build(f, models, main, bg, &st);
        CHECK(b.stealth_value(1) == 1.0f && main.size() == 1 && main[0].no_shadow && main[0].light_scale.y == 1.0f && st.stealth_tinted == 0);
    }
    {  // HideWhenFogged: 0.25 s spring (~40 % left after 8 ticks, ~9 % after 2 T = 15 ticks, hidden below 0.025 after ~21 ticks)
        render::SimInstanceBuilder b(table);
        render::InterpolatedFrame f;
        f.objects = {sobj(1, 0)};
        f.tick = 1;
        b.build(f, models, main, bg, &st);
        f.objects[0].flags = render::kSnapFogHidden;
        f.tick = 9;
        b.build(f, models, main, bg, &st);
        CHECK(std::fabs(b.fog_alpha(1) - ref_spring(1.0, 0.0, 0.25, 8)) < 1e-4 && b.fog_alpha(1) > 0.3f && b.fog_alpha(1) < 0.45f);
        f.tick = 16;
        b.build(f, models, main, bg, &st);
        CHECK(std::fabs(b.fog_alpha(1) - ref_spring(1.0, 0.0, 0.25, 15)) < 1e-4 && b.fog_alpha(1) > 0.07f && b.fog_alpha(1) < 0.12f);
        CHECK(main.size() == 1 && std::fabs(main[0].light_scale.w - b.fog_alpha(1)) < 1e-6f);
        f.tick = 1 + 18;
        b.build(f, models, main, bg, &st);
        CHECK(b.fog_alpha(1) > render::SimInstanceBuilder::kFogHideAlpha && main.size() == 1);
        f.tick = 1 + 24;
        b.build(f, models, main, bg, &st);
        CHECK(b.fog_alpha(1) < render::SimInstanceBuilder::kFogHideAlpha && main.empty() && st.fog_faded_out == 1);
        // and back in: monotone rise, no overshoot
        f.objects[0].flags = 0;
        float prev = b.fog_alpha(1);
        bool mono = true;
        for (uint64_t t = 26; t <= 70; ++t) {
            f.tick = t;
            b.build(f, models, main, bg, &st);
            mono = mono && b.fog_alpha(1) >= prev && b.fog_alpha(1) <= 1.0f;
            prev = b.fog_alpha(1);
        }
        CHECK(mono && prev > 0.99f);
    }
    {  // Last_State_Visible_Under_FOW types switch instantly (type +0x88); 0 s smooth time = instant for every type
        render::SnapshotTypeTable t2;
        t2.build(w->types, objects::ModeKind::Space);
        t2.set_ghosts(0, true, false);
        render::SimInstanceBuilder b(t2);
        render::InterpolatedFrame f;
        f.objects = {sobj(1, 0)};
        f.tick = 1;
        b.build(f, models, main, bg, &st);
        f.objects[0].flags = render::kSnapFogHidden;
        f.tick = 2;
        b.build(f, models, main, bg, &st);
        CHECK(b.fog_alpha(1) == 0.0f);
        render::SimInstanceBuilder b0(table);
        b0.set_fog_smooth_time(0.0f);
        f.objects[0].flags = 0;
        f.tick = 1;
        b0.build(f, models, main, bg, &st);
        f.objects[0].flags = render::kSnapFogHidden;
        f.tick = 2;
        b0.build(f, models, main, bg, &st);
        CHECK(b0.fog_alpha(1) == 0.0f);
    }
    {  // #732 Faction.Bribed_Color (0x3a0c20): a bribed object draws with its owner's colour multiplied in
        // ledger: verifies Faction.Bribed_Color
        render::SnapshotTypeTable bt;
        bt.build(w->types, objects::ModeKind::Space);
        render::SimInstanceBuilder bb(bt);
        const materials::float4 uw{155.0f / 255.0f, 153.0f / 255.0f, 119.0f / 255.0f, 1.0f};  // FoC Underworld
        render::BattleFrameComposer composer;
        const uint32_t owners_to_factions[] = {4, 2};
        const auto faction = data::XmlDocument::parse("<Faction><Bribed_Color>155, 153, 119</Bribed_Color></Faction>");
        const auto field = [&](uint32_t index, std::string_view tag) {
            return index == 2 ? faction.root().child_text(tag) : std::string_view{};
        };
        const auto xml = data::XmlDocument::parse("<GameConstants><Nebula_Effect_Color>255,255,255,87</Nebula_Effect_Color></GameConstants>");
        data::GameConstants constants;
        constants.element = xml.root();
        composer.configure(bb, constants, owners_to_factions, field);
        const std::optional<render::JamBlob> preview{std::in_place};
        const render::JamBlob rings[2]{};
        const auto land = composer.blobs(false, nullptr, 0, preview, rings, {});
        CHECK(land.ground && land.preview.size() == 1 && land.preview.data() == &*preview && land.rings.size() == 2);
        const auto space = composer.blobs(true, nullptr, 0, preview, rings, {});
        CHECK(!space.ground && space.preview.empty() && space.rings.empty());
        auto& bf = composer.frame;
        bf.objects = {sobj(1, 0), sobj(2, 10), sobj(3, 20), sobj(4, 30)};
        const int32_t owners[4] = {1, 1, 5, 0};
        const bool bribed[4] = {true, false, true, true};
        for (size_t i = 0; i < 4; ++i) {
            bf.objects[i].owner = owners[i];
            bf.objects[i].bribed = bribed[i];
        }
        bf.tick = 1;
        render::SimInstanceStats bst;
        const std::map<uint64_t, render::LightPulse> pulses;
        composer.instances({true, 0, 0, 0.0, pulses, {}}, bb, models, bt, {}, main, bg, bst);
        CHECK(bst.bribed_tinted == 2);  // owner 5 has no entry; owner 0's white entry still counts
        {  // #1824: a drop preview's models join the scene tinted, in the owner's colour, without an object
            std::vector<render::Instance> shown_main, shown_bg;
            render::SimInstanceStats shown_stats;
            const render::ModelPreview previews[] = {{bf.objects[0].type, 1, {10, 20, 30}, {0, 1, 0}, {0.0f, 0.75f, 0.0f, 1.0f}},
                                                     {objects::kNone, 1, {}, {1, 0, 0}, {}}};
            composer.instances({true, 0, 0, 0.0, pulses, {}, previews}, bb, models, bt, {}, shown_main, shown_bg, shown_stats);
            CHECK(shown_main.size() == main.size() + 1);  // a type without a model adds nothing
            const render::Instance& shown = shown_main.back();
            uint8_t palette = 0;
            const auto team = bt.hull_color(1, bf.objects[0].type, palette);
            const auto placed = render::object_transform({10, 20, 30}, {0, 1, 0}, bt[bf.objects[0].type].scale);
            CHECK(shown.model && shown.light_scale.y == 0.75f && shown.light_scale.x == 0.0f && shown.team_color_override);
            CHECK(shown.team_color.x == team.x && shown.team_color.y == team.y && shown.team_color.z == team.z);
            CHECK(std::memcmp(&shown.transform, &placed, sizeof placed) == 0);
        }
        {  // #734 Nebula_Effect_Color (0x3a0c20): an object in a nebula fades towards the colour (FoC alpha 64/255)
            // ledger: verifies GameConstants.Nebula_Effect_Color
            render::SimInstanceBuilder nb(bt);
            const materials::float4 nc{1.0f, 1.0f, 1.0f, 87.0f / 255.0f};
            render::InterpolatedFrame nfr;
            nfr.objects = {sobj(1, 0), sobj(2, 10)};
            nfr.objects[0].in_nebula = true;  // already inside when first seen: converged
            nfr.tick = 1;
            std::vector<render::Instance> nm, nbg;
            render::SimInstanceStats ns;
            nb.build(nfr, models, nm, nbg, &ns);
            CHECK(ns.nebula_tinted == 0 && nb.nebula_factor(1) == 1.0f);  // no colour set: off
            composer.configure(nb, constants, owners_to_factions, field);
            nfr.tick = 2;
            nb.build(nfr, models, nm, nbg, &ns);
            CHECK(ns.nebula_tinted == 1 && nm.size() == 2);
            if (nm.size() == 2) CHECK(std::fabs(nm[0].light_scale.w - nc.w) < 1e-5f && nm[0].light_scale.x == 1.0f && nm[1].light_scale.w == 1.0f);
            nfr.objects[1].in_nebula = true;  // enters: the factor rises over ticks, not at once
            nfr.tick = 3;
            nb.build(nfr, models, nm, nbg, &ns);
            const float f1 = nb.nebula_factor(2);
            CHECK(f1 > 0.0f && f1 < 1.0f);
            nfr.tick = 3 + 300;  // 10 s later: converged
            nb.build(nfr, models, nm, nbg, &ns);
            CHECK(nb.nebula_factor(2) > 0.99f && ns.nebula_tinted == 2);
        }
        {  // #1343 the Find_Weakness mark (0x392ba0(pick, 4)): the marked object cycles with GUI_Cycle_Color, mode 4
            // ledger: verifies GameConstants.GUI_Cycle_Color
            render::SimInstanceBuilder wb(bt);
            render::InterpolatedFrame wf;
            wf.objects = {sobj(1, 0), sobj(2, 10)};
            wf.objects[1].weakness_marked = true;
            wf.tick = 1;
            std::vector<render::Instance> wm, wbg;
            render::SimInstanceStats ws;
            wb.build(wf, models, wm, wbg, &ws);
            CHECK(ws.weakness_cycled == 0);  // no cycle set: off
            const float foc[3] = {1.0f, -1.0f, -1.0f};  // FoC GUI_Cycle_Color
            wb.set_weakness_cycle(foc, 1.5707963f, 0.5f);  // sin = 1: factor 1 -> (2, 0, 0)
            wf.tick = 2;
            wb.build(wf, models, wm, wbg, &ws);
            CHECK(ws.weakness_cycled == 1 && wm.size() == 2);
            if (wm.size() == 2) {
                CHECK(wm[0].light_scale.x == 1.0f && wm[0].light_scale.y == 1.0f);
                CHECK(std::fabs(wm[1].light_scale.x - 2.0f) < 1e-5f && std::fabs(wm[1].light_scale.y) < 1e-5f &&
                      std::fabs(wm[1].light_scale.z) < 1e-5f && wm[1].light_scale.w == 1.0f);
            }
            wb.set_weakness_cycle(foc, -1.5707963f, 0.5f);  // sin = -1: factor 0, the unlit model
            wf.tick = 3;
            wb.build(wf, models, wm, wbg, &ws);
            if (wm.size() == 2) CHECK(std::fabs(wm[1].light_scale.x - 1.0f) < 1e-5f && std::fabs(wm[1].light_scale.y - 1.0f) < 1e-5f);
        }
        CHECK(main.size() == 4);
        if (main.size() == 4) {
            CHECK(std::fabs(main[0].light_scale.x - uw.x) < 1e-5f && std::fabs(main[0].light_scale.z - uw.z) < 1e-5f);
            CHECK(main[1].light_scale.x == 1.0f && main[2].light_scale.x == 1.0f && main[3].light_scale.x == 1.0f);
        }
    }
    {  // #1237 User_Bound_Min / _Max: a type with a non-zero min hands its box to every instance; a zero min keeps the mesh's
        // ledger: verifies GameObjectType.User_Bound_Min
        // ledger: verifies GameObjectType.User_Bound_Max
        CHECK(objects::find_type_field("User_Bound_Min") != 0xFFFFFFFFu && objects::find_type_field("User_Bound_Max") != 0xFFFFFFFFu);
        render::SnapshotTypeTable ub;
        ub.build(w->types, objects::ModeKind::Space);
        const float mn[3] = {-500.0f, -500.0f, 0.0f}, mx[3] = {500.0f, 500.0f, 40.0f};
        ub.set_user_bounds(0, mn, mx);
        render::SimInstanceBuilder ubb(ub);
        render::InterpolatedFrame uf;
        uf.objects = {sobj(1, 0)};
        uf.tick = 1;
        ubb.build(uf, models, main, bg, &st);
        CHECK(main.size() == 1 && main[0].has_user_bounds && main[0].user_bounds.min.x == -500.0f && main[0].user_bounds.max.z == 40.0f);
        const float zero[3] = {0.0f, 0.0f, 0.0f};
        ub.set_user_bounds(0, zero, mx);
        render::SimInstanceBuilder ubb2(ub);
        ubb2.build(uf, models, main, bg, &st);
        CHECK(main.size() == 1 && !main[0].has_user_bounds);
    }
    std::printf("stealth / fog springs: OK\n");
}

// Type table: Stealth_Color / Stealth_Transition_Time are read from the nested <Abilities> entries.
static void test_stealth_type_table() {
    if (alamo::test::run_synthetic_part()) {
        render::SnapshotTypeInfo none;  // defaults: no stealth data, white
        CHECK(!none.has_stealth_color && !none.has_cloak_color && none.stealth_time == 0.0f && none.cloak_time == 0.0f &&
              none.stealth_color[3] == 1.0f);
    }
    if (!alamo::test::run_retail_part()) return;
    const std::string root = env_or_empty("ALAMO_FOC_DATA");
    if (root.empty()) {
        std::printf("stealth type table (real data): ALAMO_FOC_DATA not set, skipped\n");
        return;
    }
    vfs::VfsConfig cfg;
    cfg.foc_root = root;
    std::string err;
    auto files = vfs::Vfs::create(cfg, &err);
    CHECK(files != nullptr);
    if (!files) return;
    objects::ObjectTypeDatabase db;
    CHECK(db.load(*files));
    objects::GameObjectTypes types;
    CHECK(types.build(db, files.get()));
    render::SnapshotTypeTable table;
    table.build(types, objects::ModeKind::Space);
    auto close_to = [](float a, float b) { return std::fabs(a - b) < 1e-5f; };
    const objects::TypeIndex noghri = table.find("Noghri_Assassin"), urai = table.find("Urai_Fen"), phantom = table.find("TIE_Phantom"),
                             luke = table.find("Luke_Skywalker_Jedi");
    CHECK(noghri != objects::kNone && urai != objects::kNone && phantom != objects::kNone && luke != objects::kNone);
    if (noghri == objects::kNone || urai == objects::kNone || phantom == objects::kNone || luke == objects::kNone) return;
    const render::SnapshotTypeInfo& n = table[noghri];  // 255,255,255,64 / 0.5 s
    CHECK(n.has_stealth_color && close_to(n.stealth_color[0], 1.0f) && close_to(n.stealth_color[3], 64.0f / 255.0f) && close_to(n.stealth_time, 0.5f));
    const render::SnapshotTypeInfo& u = table[urai];  // 255,64,64,120 / 0.6 s
    CHECK(u.has_stealth_color && close_to(u.stealth_color[1], 64.0f / 255.0f) && close_to(u.stealth_color[3], 120.0f / 255.0f) && close_to(u.stealth_time, 0.6f));
    CHECK(table[phantom].has_stealth_color && close_to(table[phantom].stealth_time, 0.8f) && close_to(table[phantom].stealth_color[3], 1.0f));
    CHECK(table[luke].has_cloak_color && close_to(table[luke].cloak_time, 0.4f) && !table[luke].has_stealth_color);
    // #2262: the skirmish's planetary guns have a land model only, so none in space.
    render::SnapshotTypeTable land;
    land.build(types, objects::ModeKind::Land);
    for (const char* gun : {"Ground_Ion_Cannon", "Ground_Empire_Hypervelocity_Gun"}) {
        const objects::TypeIndex g = table.find(gun);
        CHECK(g != objects::kNone && table[g].model.empty() && !land[g].model.empty());
    }
    // Playtest V3: map marker flags have no drawable model (so no snapshot object); real units keep theirs. The In_Background
    // Death_Star_Position marker (on every planet's space map) is hidden too: only the Death_Star unit spawned at it shows.
    for (const char* flag : {"Attacker Entry Position", "Defending Forces Position", "Garrison Position", "Space Station Position",
                             "Death_Star_Position"}) {
        const objects::TypeIndex m = table.find(flag);
        CHECK(m != objects::kNone && table[m].model.empty());
    }
    const objects::TypeIndex ds_pos = table.find("Death_Star_Position"), ds = table.find("Death_Star");
    CHECK(ds_pos != objects::kNone && table[ds_pos].in_background);
    CHECK(ds != objects::kNone && !table[ds].model.empty() && table[ds].in_background);
    CHECK(!table[phantom].model.empty());
    uint32_t with_color = 0;
    for (objects::TypeIndex t = 0; t < table.size(); ++t) with_color += table[t].has_stealth_color || table[t].has_cloak_color ? 1u : 0u;
    CHECK(with_color >= 8);
    std::printf("stealth type table: %u types with Stealth_Color / Force_Cloak_Color; Noghri a=%.3f T=%.2f, Urai_Fen g=%.3f a=%.3f T=%.2f\n",
                with_color, static_cast<double>(n.stealth_color[3]), static_cast<double>(n.stealth_time),
                static_cast<double>(u.stealth_color[1]), static_cast<double>(u.stealth_color[3]), static_cast<double>(u.stealth_time));
}

// vis1 t02 (legacy docs/re/WEATHER_VISUALS.md §4): object blob shadows - the shadow-detail rule, the per-object placement and the
// type fields read from the real data.
static void test_blob_shadows() {
    std::string err;
    if (alamo::test::run_synthetic_part()) {
        using render::BlobShadowMode;
        CHECK(render::blob_shadow_mode(0, 99) == BlobShadowMode::None);
        CHECK(render::blob_shadow_mode(3, 99) == BlobShadowMode::Blob && render::blob_shadow_mode(3, 3) == BlobShadowMode::Stencil);
        CHECK(render::blob_shadow_mode(2, 3) == BlobShadowMode::Blob && render::blob_shadow_mode(1, 0) == BlobShadowMode::Stencil);
        const std::string dir = (fs::temp_directory_path() / "alamo_render_r5_tests").string();
        const auto w = render::make_synthetic_sim_world(dir, &err);
        CHECK(w != nullptr);
        if (w) {
            render::SnapshotTypeTable table;
            table.build(w->types, objects::ModeKind::Land);
            CHECK(table.size() >= 1 && table[0].blob_material.empty() && table[0].blob_size[0] == 1.0f && table[0].blob_below_detail == 0);
            table.set_blob_shadow(0, "tree_shadow", 60.0f, 40.0f, 99, "B_Chest", 0.75f);
            std::vector<terrain::ShadowBlobMaterial> mats = terrain::builtin_blob_materials();
            mats.push_back({"Generic_Shadow", "w_shadow_blob.tga", "", "", terrain::RenderMode::Modulate});
            mats.push_back({"Tree_Shadow", "w_shadow_tree_blob.tga", "", "", terrain::RenderMode::Modulate});
            render::BlobShadowBuilder b;
            b.set_materials(mats);
            render::InterpolatedFrame f;
            f.objects = {sobj(1, 10), sobj(2, 20), sobj(3, 30), sobj(4, 40), sobj(5, 50)};
            for (render::SnapshotObject& o : f.objects) o.flags = render::kSnapDrawable;
            f.objects[0].facing = {0, 1, 0};
            f.objects[1].flags |= render::kSnapFogHidden;
            f.objects[2].flags |= render::kSnapContained;
            f.objects[3].flags = 0;  // no model
            f.objects[4].script_hidden = true;
            const render::BlobBoneFn bone = [](const render::SnapshotObject& o, std::string_view name, Vec3& out) {
                if (o.id != 1 || name != "B_Chest") return false;
                out = {o.position.x + 1.0f, 2.0f, 3.0f};
                return true;
            };
            std::vector<terrain::ShadowBlob> out;
            b.build(f, table, render::kPortShadowDetailOn, bone, out);
            CHECK(out.size() == 1);
            if (out.size() == 1) {
                const terrain::ShadowBlob& s = out[0];
                CHECK(s.position[0] == 11.0f && s.position[1] == 2.0f);  // the bone's world position, z dropped
                CHECK(std::fabs(s.rotation - 1.5707964f) < 1e-5f && s.width == 60.0f && s.height == 40.0f && s.intensity == 0.75f);
                CHECK(s.material == 3);  // Tree_Shadow, matched case-insensitively
            }
            b.build(f, table, 0, bone, out);  // shadows off: no blobs
            CHECK(out.empty());
            table.set_blob_shadow(0, "No_Such_Material", 5.0f, 5.0f, 3);  // level 3 at detail 3: the stencil shadow, no blob
            b.set_materials(mats);
            b.build(f, table, render::kPortShadowDetailOn, nullptr, out);
            CHECK(out.empty());
            b.build(f, table, 2, nullptr, out);  // detail 2 < 3: a blob; unknown material -> the default shadow (0)
            CHECK(out.size() == 1 && out[0].material == 0 && out[0].position[0] == 10.0f);
            {  // the instance builder drops the shadow volume of a type in blob mode (and only then)
                render::GpuModel gm;
                gm.asset = three_bone_model();
                gm.mesh_hidden.assign(3, 0);
                FakeModels models;
                models.model = &gm;
                render::SimInstanceBuilder ib(table);
                render::InterpolatedFrame one;
                one.objects = {sobj(1, 0)};
                one.objects[0].flags = render::kSnapDrawable;
                one.tick = 1;
                std::vector<render::Instance> main, bg;
                ib.build(one, models, main, bg);  // detail unset: unchanged behaviour
                CHECK(main.size() == 1 && !main[0].no_shadow);
                ib.set_blob_shadow_detail(render::kPortShadowDetailOn);  // level 3 type at detail 3: stencil shadow kept
                ib.build(one, models, main, bg);
                CHECK(main.size() == 1 && !main[0].no_shadow);
                table.set_blob_shadow(0, "Tree_Shadow", 30.0f, 30.0f, 99);
                render::SimInstanceBuilder ib2(table);
                ib2.set_blob_shadow_detail(render::kPortShadowDetailOn);
                ib2.build(one, models, main, bg);
                CHECK(main.size() == 1 && main[0].no_shadow);
            }
        }
    }

    if (!alamo::test::run_retail_part()) return;
    const std::string root = env_or_empty("ALAMO_FOC_DATA");
    if (root.empty()) {
        std::printf("blob shadows: rules OK; real data: ALAMO_FOC_DATA not set, skipped\n");
        return;
    }
    vfs::VfsConfig cfg;
    cfg.foc_root = root;
    auto files = vfs::Vfs::create(cfg, &err);
    CHECK(files != nullptr);
    if (!files) return;
    objects::ObjectTypeDatabase db;
    CHECK(db.load(*files));
    objects::GameObjectTypes types;
    CHECK(types.build(db, files.get()));
    render::SnapshotTypeTable real;
    real.build(types, objects::ModeKind::Land);
    const objects::TypeIndex bush = real.find("Prop_Tatooine_Bush00"), scout = real.find("Scout_Trooper");
    CHECK(bush != objects::kNone && scout != objects::kNone);
    if (bush == objects::kNone || scout == objects::kNone) return;
    CHECK(real[bush].blob_material == "Tree_Shadow" && real[bush].blob_below_detail == 99 && real[bush].blob_size[0] == 30.0f &&
          real[bush].blob_size[1] == 30.0f);
    CHECK(real[scout].blob_material == "Generic_Shadow" && real[scout].blob_below_detail == 3 && real[scout].blob_size[0] == 18.0f &&
          real[scout].blob_size[1] == 7.0f && real[scout].blob_bone == "B_Chest");
    {  // #733 the shield look from the FoC XML: E_Ground_Base_Shield's two colours, Destroyer_Droid's Shield_Sub_Mesh, and
       // the type constructor's colours (0, 0, 1, 1) / (1, 0, 1, 1) on a type without them.
        // ledger: verifies GameObjectType.Shield_Normal_Color
        // ledger: verifies GameObjectType.Shield_Upgraded_Color
        // ledger: verifies GameObjectType.Shield_Sub_Mesh
        const objects::TypeIndex gen = real.find("E_Ground_Base_Shield"), droid = real.find("Destroyer_Droid");
        CHECK(gen != objects::kNone && droid != objects::kNone);
        if (gen != objects::kNone && droid != objects::kNone) {
            const float* n = real[gen].shield_normal_color;
            const float* u = real[gen].shield_upgraded_color;
            CHECK(n[0] == 0.2f && n[1] == 0.2f && n[2] == 0.8f && n[3] == 1.0f && u[1] == 0.7f && u[2] == 0.8f);
            CHECK(real[droid].shield_sub_mesh == "Sphere01" && real[gen].shield_sub_mesh.empty());
            const float* d = real[scout].shield_upgraded_color;
            CHECK(real[scout].shield_normal_color[2] == 1.0f && real[scout].shield_normal_color[0] == 0.0f && d[0] == 1.0f &&
                  d[1] == 0.0f && d[2] == 1.0f);
        }
    }
    {  // #733 Occlusion_Silhouette_Enabled from the FoC XML: Scout_Trooper 1, Land_Speeder 0, E_Ground_Base_Shield unset (false).
        // ledger: verifies GameObjectType.Occlusion_Silhouette_Enabled
        const objects::TypeIndex speeder = real.find("Land_Speeder"), gen = real.find("E_Ground_Base_Shield");
        CHECK(speeder != objects::kNone && gen != objects::kNone);
        if (speeder != objects::kNone && gen != objects::kNone)
            CHECK(real[scout].occlusion_silhouette && !real[speeder].occlusion_silhouette && !real[gen].occlusion_silhouette);
    }
    {  // #733 Tread_Scroll_Rate on the TREAD_SCROLL types (T4B_Tank 0.167, MPTL 0.12); 0 without the behaviour
        // ledger: verifies GameObjectType.Tread_Scroll_Rate
        const objects::TypeIndex t4b = real.find("T4B_Tank"), mptl = real.find("MPTL");
        CHECK(t4b != objects::kNone && mptl != objects::kNone);
        if (t4b != objects::kNone && mptl != objects::kNone)
            CHECK(real[t4b].tread_scroll_rate == 0.167f && real[mptl].tread_scroll_rate == 0.12f && real[scout].tread_scroll_rate == 0.0f);
    }
    {  // #733 DYNAMIC_TRANSFORM from the FoC XML: Cuddles_The_Rancor (behaviour on) and its death clone (tags, no behaviour)
        // ledger: verifies GameObjectType.Dynamic_Transform_Delay_Seconds
        // ledger: verifies GameObjectType.Dynamic_Transform_Start_Scale
        // ledger: verifies GameObjectType.Dynamic_Transform_End_Scale
        // ledger: verifies GameObjectType.Dynamic_Transform_Seconds
        // ledger: verifies GameObjectType.Dynamic_Transform_Start_Color
        // ledger: verifies GameObjectType.Dynamic_Transform_End_Color
        // Cuddles_The_Rancor's XML: Dynamic_Transform_Delay_Seconds 0, Dynamic_Transform_Start_Scale 0.01,
        // Dynamic_Transform_End_Scale 0.8, Dynamic_Transform_Seconds 5, Dynamic_Transform_Start_Color and
        // Dynamic_Transform_End_Color alpha 1.
        const objects::TypeIndex rancor = real.find("Cuddles_The_Rancor"), clone = real.find("Cuddles_The_Rancor_Death_Clone_00"),
                                 jabba = real.find("UMP_CINE_HOLOJABBA");
        CHECK(rancor != objects::kNone && clone != objects::kNone && jabba != objects::kNone);
        if (rancor != objects::kNone && clone != objects::kNone && jabba != objects::kNone) {
            const render::SnapshotTypeInfo& c = real[rancor];
            CHECK(c.dynamic_transform && c.dt_delay == 0.0f && c.dt_start_scale == 0.01f && c.dt_end_scale == 0.8f && c.dt_seconds == 5.0f &&
                  c.dt_start_color[3] == 1.0f && c.dt_end_color[0] == 1.0f);
            CHECK(!real[clone].dynamic_transform && !real[scout].dynamic_transform && real[scout].dt_start_color[0] == 1.0f);
            CHECK(real[jabba].dynamic_transform && real[jabba].dt_delay == 0.1f && real[jabba].dt_seconds == 120.0f &&
                  real[jabba].dt_start_color[3] == 0.9f && real[jabba].dt_start_scale == 1.75f);
        }
    }
    {  // #733 WIND_DISTURBANCE from the FoC XML: Lancet_Air_Artillery (LandBehavior WIND_DISTURBANCE, Wind_Disturbance_Radius
       // 100, Wind_Disturbance_Strength 5, Wind_Disturbance_Sphere_Alpha 0.1) and Scout_Trooper (the speeder bike: 50, 10, 0.4).
        // ledger: verifies GameObjectType.Wind_Disturbance_Radius
        // ledger: verifies GameObjectType.Wind_Disturbance_Strength
        // ledger: verifies GameObjectType.Wind_Disturbance_Sphere_Alpha
        const objects::TypeIndex lancet = real.find("Lancet_Air_Artillery");
        CHECK(lancet != objects::kNone);
        if (lancet != objects::kNone)
            CHECK(real[lancet].wind.on && real[lancet].wind.radius == 100.0f && real[lancet].wind.strength == 5.0f &&
                  real[lancet].wind.alpha == 0.1f && real[scout].wind.on &&
                  real[scout].wind.radius == 50.0f && real[scout].wind.strength == 10.0f && real[scout].wind.alpha == 0.4f);
        CHECK(real[scout].selectable);
        const objects::TypeIndex lander = real.find("Imperial_Landing_Craft_Landing");  // LandBehavior HIDE_WHEN_FOGGED
        CHECK(lander != objects::kNone && !real[lander].selectable);
    }
    {  // mcx4 t15 (legacy docs/re/MCX4_T15_RE_ANSWERS.md): Exclude_From_Distance_Fade (Prop_Rock_Cluster_02 true) -> no fade cull
        // ledger: verifies GameObjectType.Exclude_From_Distance_Fade
        const objects::TypeIndex rock = real.find("Prop_Rock_Cluster_02");
        CHECK(rock != objects::kNone && real[rock].no_distance_fade && !real[scout].no_distance_fade);
    }
    {  // mcx4 t15 (legacy docs/re/MCX4_PRES_RE_ANSWERS_2.md Q7): the light effect shapes; GameConstants Shield_Flash_Scale /
       // Shield_Flash_Duration feed a type-1 Color_Flash.
        // ledger: verifies GameConstants.Shield_Flash_Scale
        // ledger: verifies GameConstants.Shield_Flash_Duration
        const float base[3] = {1.0f, 1.0f, 1.0f};
        float o[3];
        render::LightPulse p;
        p.type = 1;
        p.c1[0] = 1.0f;
        p.c1[1] = 1.1f;
        p.c1[2] = 1.25f;
        p.duration = 0.1f;
        p.start = 10.0;
        CHECK(render::light_pulse_rgb(p, 10.0, base, o) && std::fabs(o[2] - 1.25f) < 1e-5f);    // starts at C1
        CHECK(render::light_pulse_rgb(p, 10.05, base, o) && std::fabs(o[2] - 1.125f) < 1e-4f);  // halfway back
        CHECK(!render::light_pulse_rgb(p, 10.125, base, o) && o[2] == 1.0f && !render::light_pulse_rgb(p, 9.9, base, o));  // over
        p.type = 3;  // Smooth_Pulse, N = 2 over 1 s: peaks at 0.25 s and 0.75 s
        p.duration = 1.0f;
        p.pulses = 2;
        p.c1[0] = 3.0f;
        CHECK(render::light_pulse_rgb(p, 10.25, base, o) && std::fabs(o[0] - 3.0f) < 1e-4f);
        CHECK(render::light_pulse_rgb(p, 10.5, base, o) && std::fabs(o[0] - 1.0f) < 1e-4f);
        p.type = 2;  // Linear_Pulse: the triangle peaks at the half period
        CHECK(render::light_pulse_rgb(p, 10.25, base, o) && std::fabs(o[0] - 3.0f) < 1e-4f);
        p.type = 4;  // Two_Way_Pulse: the second half of each pulse goes to C2
        p.c2[0] = 0.0f;
        CHECK(render::light_pulse_rgb(p, 10.375, base, o) && std::fabs(o[0] - 0.0f) < 1e-4f);
        p.type = 5;  // Continuous_Smooth_Pulse never ends, starts at B
        CHECK(render::light_pulse_rgb(p, 10.0, base, o) && std::fabs(o[0] - 1.0f) < 1e-4f && render::light_pulse_rgb(p, 99.0, base, o));
    }
    {  // mcx4 t14 (legacy docs/re/MCX4_PRES_RE_ANSWERS_3.md Q10): the GUI flash - GUI_Flash_Level 3 -> 4x at the start, back to
       // 1x over GUI_Rapid_Flash_Duration 0.1 s, three times in a row
        // ledger: verifies GameConstants.GUI_Flash_Level
        // ledger: verifies GameConstants.GUI_Rapid_Flash_Duration
        const float base[3] = {1.0f, 1.0f, 1.0f};
        float o[3];
        render::LightPulse p;
        p.type = 1;
        p.c1[0] = p.c1[1] = p.c1[2] = 1.0f + 3.0f;
        p.duration = 0.1f;
        p.repeats = 3;
        p.start = 0.0;
        CHECK(render::light_pulse_rgb(p, 0.0, base, o) && std::fabs(o[0] - 4.0f) < 1e-4f);
        CHECK(render::light_pulse_rgb(p, 0.15, base, o) && std::fabs(o[0] - 2.5f) < 1e-3f);   // the second flash, halfway
        CHECK(render::light_pulse_rgb(p, 0.2125, base, o) && o[0] > 3.0f);                     // the third has started
        CHECK(!render::light_pulse_rgb(p, 0.3125, base, o));
    }
    {  // mcx4 t14 (legacy docs/re/MCX4_T14_RE_ANSWERS.md): Mouse_Over_Highlight_Scale 1.5 -> a hovered object up to 1.5x brighter
        // ledger: verifies GameConstants.Mouse_Over_Highlight_Scale
        CHECK(render::ObjectLighting::hover_brighten(1.5f, 1.0f) == 1.5f && render::ObjectLighting::hover_brighten(1.5f, 0.0f) == 1.0f);
        CHECK(render::ObjectLighting::hover_brighten(1.5f, 0.5f) == 1.25f);
    }
    uint32_t with_blob = 0, blob_at_on = 0;
    for (objects::TypeIndex t = 0; t < real.size(); ++t) {
        if (real[t].blob_material.empty()) continue;
        ++with_blob;
        blob_at_on += render::blob_shadow_mode(render::kPortShadowDetailOn, real[t].blob_below_detail) == render::BlobShadowMode::Blob ? 1u : 0u;
    }
    CHECK(with_blob >= 250 && blob_at_on >= 20 && blob_at_on < with_blob);
    std::printf("blob shadows: %u types with Blob_Shadow_Material_Name, %u draw a blob at Shadow detail On\n", with_blob, blob_at_on);
}

// #2258 the object under the cursor is brightened only when its type is SELECTABLE (0x3a0c20).
static void test_hover_highlight() {
    const std::string dir = (fs::temp_directory_path() / "alamo_render_r5_tests").string();
    std::string err;
    const auto w = render::make_synthetic_sim_world(dir, &err);
    CHECK(w != nullptr);
    if (!w) return;
    render::SnapshotTypeTable table;
    table.build(w->types, objects::ModeKind::Land);
    render::GpuModel gm;
    gm.asset = three_bone_model();
    gm.mesh_hidden.assign(3, 0);
    FakeModels models;
    models.model = &gm;
    render::SimInstanceBuilder b(table);
    b.set_hover(9, 1.5f);
    render::InterpolatedFrame f;
    f.tick = 1;
    f.objects = {sobj(9, 0), sobj(10, 10)};
    std::vector<render::Instance> main, bg;
    render::SimInstanceStats st;
    for (const bool selectable : {false, true}) {
        table.set_selectable(f.objects[0].type, selectable);
        b.build(f, models, main, bg, &st);
        CHECK(main.size() == 2 && main[0].light_scale.x == (selectable ? 1.5f : 1.0f) && main[1].light_scale.x == 1.0f);
    }
    f.objects.push_back(sobj(11, 20));  // #2264: the squad mate is brightened too, a member of another squad is not
    f.objects[0].squad = f.objects[2].squad = 500;
    f.objects[1].squad = 501;
    b.build(f, models, main, bg, &st);
    CHECK(main.size() == 3 && main[0].light_scale.x == 1.5f && main[1].light_scale.x == 1.0f && main[2].light_scale.x == 1.5f);
    f.objects[2].type = f.objects[0].type + 1;  // nothing brightens if the object under the cursor cannot be selected
    table.set_selectable(f.objects[2].type, true);
    table.set_selectable(f.objects[0].type, false);
    b.build(f, models, main, bg, &st);
    CHECK(main.size() == 3 && main[0].light_scale.x == 1.0f && main[2].light_scale.x == 1.0f);
}

// #733 DYNAMIC_TRANSFORM (0x638050 / 0x638100): the pack starts at the start colour / scale, waits (int)(30 x delay) ticks,
// then springs the colour (smooth time Dynamic_Transform_Seconds) and the scale (1 s); the scale replaces the type's and
// the colour multiplies LIGHT_SCALE.
static void test_dynamic_transform() {
    const std::string dir = (fs::temp_directory_path() / "alamo_render_r5_tests").string();
    std::string err;
    const auto w = render::make_synthetic_sim_world(dir, &err);
    CHECK(w != nullptr);
    if (!w) return;
    render::SnapshotTypeTable table;
    table.build(w->types, objects::ModeKind::Land);
    CHECK(!table[0].dynamic_transform);
    const float c0[4] = {1.0f, 0.0f, 0.0f, 1.0f}, c1[4] = {0.0f, 0.0f, 1.0f, 0.5f};
    table.set_dynamic_transform(0, 0.1f, 0.5f, 1.0f, 2.0f, c0, c1);  // 3 ticks of delay
    render::GpuModel gm;
    gm.asset = three_bone_model();
    gm.mesh_hidden.assign(3, 0);
    FakeModels models;
    models.model = &gm;
    render::SimInstanceBuilder b(table);
    render::InterpolatedFrame f;
    f.tick = 1;
    f.objects = {sobj(9, 0)};
    std::vector<render::Instance> main, bg;
    render::SimInstanceStats st;
    const auto col_len = [&]() {
        const assets::Mat3x4& m = main[0].transform;
        return std::sqrt(m.m[0][0] * m.m[0][0] + m.m[1][0] * m.m[1][0] + m.m[2][0] * m.m[2][0]);
    };
    b.build(f, models, main, bg, &st);
    CHECK(main.size() == 1 && std::fabs(col_len() - 0.5f) < 1e-5f && main[0].light_scale.x == 1.0f && main[0].light_scale.y == 0.0f &&
          main[0].light_scale.z == 0.0f && st.dynamic_transformed == 1);
    f.tick = 4;  // the three delay ticks: nothing moves
    b.build(f, models, main, bg, &st);
    CHECK(std::fabs(col_len() - 0.5f) < 1e-5f && main[0].light_scale.x == 1.0f);
    f.tick = 14;  // ten spring ticks
    b.build(f, models, main, bg, &st);
    const double sc = ref_spring(0.5, 1.0, 1.0, 10), r = ref_spring(1.0, 0.0, 2.0, 10), a = ref_spring(1.0, 0.5, 2.0, 10);
    CHECK(std::fabs(col_len() - sc) < 1e-4 && std::fabs(main[0].light_scale.x - r) < 1e-4 && std::fabs(main[0].light_scale.z - (1.0 - r)) < 1e-4 &&
          std::fabs(main[0].light_scale.w - a) < 1e-4 && sc > 0.5 && sc < 1.0 && r < 1.0);
}

// #733 WIND_DISTURBANCE (wind_disturbance.hpp): the producer's records (0x6247e0) from two snapshots and the particle
// update's push (0x1676a0), the CPU reference of particles.hlsl's wind_disturbance.
static void test_wind_disturbance() {
    using render::WindDisturbance;
    auto approx = [](float a, float b) { return std::fabs(a - b) <= 1e-4f; };
    {  // the push: v = (2, 0, 0), R 100, Strength 10
        WindDisturbance r;
        r.velocity = {2, 0, 0};
        r.radius = 100.0f;
        r.strength = 10.0f;
        r.alpha = 1.0f;  // k <= 1: every direction
        const WindDisturbance one[] = {r};
        auto at = [&](std::span<const WindDisturbance> l, float x, float y) { return render::wind_disturbance_velocity(l, {x, y, 0}); };
        CHECK(approx(at(one, 50, 0).x, 20.0f) && approx(at(one, 50, 0).y, 0.0f));  // t 0.5: w 1, Strength x v
        CHECK(approx(at(one, 25, 0).x, 10.0f) && approx(at(one, -75, 0).x, 10.0f));  // t 0.25 / 0.75: w 0.5
        CHECK(at(one, 100, 0).x == 0.0f && at(one, 0, 0).x == 0.0f && at(one, 0, 120).x == 0.0f);  // t >= 1; centre w 0
        r.alpha = 0.4f;  // alpha > 0: skip where (c + 1) / 2 > alpha, i.e. ahead of the mover (c > -0.2)
        const WindDisturbance ahead[] = {r};
        CHECK(at(ahead, 50, 0).x == 0.0f && approx(at(ahead, -50, 0).x, 20.0f) && at(ahead, 0, 50).x == 0.0f);
        r.alpha = 0.5f;  // c 0: k 0.5, not skipped
        const WindDisturbance side[] = {r};
        CHECK(approx(at(side, 0, 50).x, 20.0f));
        r.alpha = -0.5f;  // alpha <= 0: k = -(c + 1) / 2, skipped behind (c < 0)
        const WindDisturbance neg[] = {r};
        CHECK(approx(at(neg, 50, 0).x, 20.0f) && at(neg, -50, 0).x == 0.0f);
        r.alpha = 0.0f;  // k <= 0 = alpha: never skipped
        const WindDisturbance zero[] = {r};
        CHECK(approx(at(zero, -50, 0).x, 20.0f) && approx(at(zero, 0, 50).x, 20.0f));
        WindDisturbance s = one[0];
        s.position = {100, 0, 0};
        s.velocity = {0, -1, 0};
        s.radius = 0.0f;  // [port] R <= 0: nothing
        const WindDisturbance two[] = {one[0], s};
        CHECK(approx(at(two, 50, 0).x, 20.0f) && at(two, 50, 0).y == 0.0f);
        WindDisturbance both[] = {one[0], s};
        both[1].radius = 100.0f;  // the sum of both records: (20, 0) + 10 x (0, -1) x 1
        CHECK(approx(at(both, 50, 0).x, 20.0f) && approx(at(both, 50, 0).y, -10.0f));
    }
    {  // the record (0x6247e0, 0x199940): v = (cos yaw, sin yaw, 0) x move, the alpha clamped to [-1, 1], none at rest
        WindDisturbance w;
        CHECK(!render::make_wind_disturbance({1, 2, 3}, 0.0f, 0.0f, 50, 10, 0.4f, w));
        CHECK(render::make_wind_disturbance({1, 2, 3}, 1.5707963f, 3.0f, 50, 10, 2.0f, w) && approx(w.velocity.x, 0.0f) &&
              approx(w.velocity.y, 3.0f) && w.velocity.z == 0.0f && w.alpha == 1.0f && w.radius == 50.0f && w.strength == 10.0f &&
              w.position.z == 3.0f);
        CHECK(render::make_wind_disturbance({}, 0.0f, 1.0f, 50, 10, -3.0f, w) && w.alpha == -1.0f);
    }
    {  // the snapshot producer: WIND_DISTURBANCE types that moved since the previous snapshot, the move per tick
        const std::string dir = (fs::temp_directory_path() / "alamo_render_r5_tests").string();
        std::string err;
        const auto w = render::make_synthetic_sim_world(dir, &err);
        CHECK(w != nullptr);
        if (!w) return;
        render::SnapshotTypeTable table;
        table.build(w->types, objects::ModeKind::Land);
        CHECK(table.size() >= 1 && !table[0].wind.on);
        render::SimSnapshot a, b;
        a.tick = 10;
        b.tick = 12;
        a.objects = {sobj(1, 0), sobj(2, 0), sobj(3, 5)};
        b.objects = {sobj(1, 8), sobj(2, 0), sobj(3, 5), sobj(4, 9)};  // 1 moved 8 in 2 ticks; 2 / 3 rest; 4 is new
        b.objects[0].facing = {0, -1, 0};
        CHECK(render::wind_disturbances(&a, b, table).empty());  // no type has the behaviour
        table.set_wind_disturbance(0, true, 100.0f, 5.0f, 0.1f);
        const std::vector<WindDisturbance> l = render::wind_disturbances(&a, b, table);
        CHECK(l.size() == 1);
        if (l.size() == 1)
            CHECK(l[0].position.x == 8.0f && approx(l[0].velocity.x, 0.0f) && approx(l[0].velocity.y, -4.0f) && l[0].radius == 100.0f &&
                  l[0].strength == 5.0f && approx(l[0].alpha, 0.1f));
        CHECK(render::wind_disturbances(nullptr, b, table).empty() && render::wind_disturbances(&b, b, table).empty());
    }
}

// Lua Show_Emitter's particle prefix groups (BKX1_RENDER_RE §1.1) through the builder's emitter source.
// #733 the shield look: a BASE_SHIELD generator shows its SHIELD / shield_cone sub-objects while the shield is on and
// colours its MeshShield materials with Shield_Normal_Color or, upgraded, Shield_Upgraded_Color (Set_State 0x56b540 ->
// 0x56b2d0); a unit hides its Shield_Sub_Mesh while its shield is down (Set_Shield 0x549810).
static void test_shield_look() {
    {  // the per-instance parameter values: the last match of mesh, effect (any case) and name wins
        render::GpuSubmesh g;
        g.mesh = 1;
        g.effect_name = "MESHSHIELD";
        const render::MaterialParamOverride ov[] = {{-1, "MeshShield", "Color", {1, 0, 0, 1}},
                                                    {2, "", "Color", {0, 1, 0, 1}},
                                                    {1, "", "UVOffset", {0.25f, 0, 0, 0}},
                                                    {-1, "MeshAdditive", "Color", {0, 0, 1, 1}}};
        render::Instance in;
        in.param_overrides = ov;
        const materials::float4* c = render::instance_param_override(in, g, "color");
        const materials::float4* u = render::instance_param_override(in, g, "UVOFFSET");
        CHECK(c && c->x == 1.0f && c->y == 0.0f && u && u->x == 0.25f && !render::instance_param_override(in, g, "Diffuse"));
        CHECK(render::instance_overridable_param("color") && render::instance_overridable_param("UVOffset") &&
              !render::instance_overridable_param("Diffuse"));
        materials::MeshMaterial m;
        m.uv_offset_scroll = {0, 0, 7, 8};
        CHECK(materials::set_mesh_material_param(m, "uvoffset", {0.25f, 0.5f, 9, 9}) && m.uv_offset_scroll.x == 0.25f &&
              m.uv_offset_scroll.y == 0.5f && m.uv_offset_scroll.z == 7.0f && !materials::set_mesh_material_param(m, "Nope", {}));
    }
    const std::string dir = (fs::temp_directory_path() / "alamo_render_r5_tests").string();
    std::string err;
    const auto w = render::make_synthetic_sim_world(dir, &err);
    CHECK(w != nullptr);
    if (!w) return;
    render::SnapshotTypeTable table;
    table.build(w->types, objects::ModeKind::Land);
    const float normal[4] = {0.2f, 0.2f, 0.8f, 1.0f}, upgraded[4] = {0.2f, 0.7f, 0.8f, 1.0f};
    table.set_shield_look(0, normal, upgraded, "sphere01");  // the XML read is checked on the FoC data in test_blob_shadows
    auto ma = std::make_shared<assets::ModelAsset>(*three_bone_model());
    ma->name = "R5_SHIELD.ALO";
    ma->proxies.clear();
    ma->meshes.clear();
    for (const char* n : {"HULL", "shield", "SHIELD_CONE", "Sphere01"}) {  // the dome meshes are hidden in the model
        assets::MeshInfo mi;
        mi.name = n;
        mi.attach_bone = 1;
        mi.hidden = std::string_view(n) == "shield" || std::string_view(n) == "SHIELD_CONE";
        ma->meshes.push_back(mi);
    }
    render::GpuModel gm;
    gm.asset = ma;
    gm.mesh_hidden = {0, 1, 1, 0};
    FakeModels models;
    models.model = &gm;
    render::SimInstanceBuilder b(table);
    render::InterpolatedFrame f;
    f.tick = 1;
    f.objects = {sobj(9, 0)};
    std::vector<render::Instance> main, bg;
    render::SimInstanceStats st;
    const auto hidden = [&](size_t sub) { return main[0].mesh_hidden.size() > sub && main[0].mesh_hidden[sub] != 0; };
    const auto color = [&]() -> const materials::float4* {
        return main[0].param_overrides.size() == 1 && main[0].param_overrides[0].mesh < 0 &&
                       main[0].param_overrides[0].effect == "MeshShield" && main[0].param_overrides[0].param == "Color"
                   ? &main[0].param_overrides[0].value
                   : nullptr;
    };
    b.build(f, models, main, bg, &st);  // never evaluated: the model's own flags and colour
    CHECK(main.size() == 1 && !hidden(0) && hidden(1) && hidden(2) && !hidden(3) && main[0].param_overrides.empty() &&
          st.shield_colored == 0);
    f.objects[0].shield_look = render::kShieldLookBase | render::kShieldLookBaseOn;  // on: the dome shows, normal colour
    b.build(f, models, main, bg, &st);
    CHECK(!hidden(1) && !hidden(2) && !hidden(3) && color() && color()->z == 0.8f && color()->y == 0.2f &&
          st.shield_meshes == 2 && st.shield_colored == 1);
    f.objects[0].shield_look = render::kShieldLookBase | render::kShieldLookUpgraded;  // off and upgraded
    b.build(f, models, main, bg, &st);
    CHECK(hidden(1) && hidden(2) && color() && color()->y == 0.7f && st.shield_meshes == 0);
    f.objects[0].shield_look = render::kShieldLookDown;  // a unit whose shield is down hides its Shield_Sub_Mesh
    b.build(f, models, main, bg, &st);
    CHECK(hidden(3) && hidden(1) && !hidden(0) && main[0].param_overrides.empty() && st.shield_meshes == 1 && st.shield_colored == 0);
    f.objects[0].shield_look = 0;
    b.build(f, models, main, bg, &st);
    CHECK(!hidden(3));
}

// #733 the occlusion silhouette (0x3a9630 [H]): the builder's gate and colour, and the variant's per-draw Color.
static void test_occlusion_silhouette() {
    {  // a silhouette variant's Color is the instance's silhouette colour; other submeshes keep their overrides
        render::GpuSubmesh g, v;
        g.effect_name = v.effect_name = "MESHOCCLUDEDUNIT";
        v.silhouette = true;
        const render::MaterialParamOverride ov[] = {{-1, "", "Color", {0, 1, 0, 1}}};
        render::Instance in;
        in.param_overrides = ov;
        in.silhouette_color = {1, 0, 0, 0.5f};
        const materials::float4* c = render::instance_param_override(in, v, "COLOR");
        const materials::float4* o = render::instance_param_override(in, g, "Color");
        CHECK(c == &in.silhouette_color && o && o->y == 1.0f && !render::instance_param_override(in, v, "UVOffset"));
    }
    const std::string dir = (fs::temp_directory_path() / "alamo_render_r5_tests").string();
    std::string err;
    const auto w = render::make_synthetic_sim_world(dir, &err);
    CHECK(w != nullptr);
    if (!w) return;
    render::SnapshotTypeTable table;
    table.build(w->types, objects::ModeKind::Land);
    CHECK(table.size() > 0 && !table[0].occlusion_silhouette);  // the synthetic types do not set it
    auto ma = std::make_shared<assets::ModelAsset>(*three_bone_model());
    render::GpuModel gm;
    gm.asset = ma;
    gm.mesh_hidden.assign(ma->meshes.size(), 0);
    FakeModels models;
    models.model = &gm;
    render::SimInstanceBuilder b(table);
    render::InterpolatedFrame f;
    f.tick = 1;
    f.objects = {sobj(9, 0)};
    f.objects[0].owner = 0;
    f.objects[0].team_color = {1.0f, 1.0f, 1.0f, 1.0f};  // the hull's
    table.set_owner_display_colors({materials::float4{0.25f, 0.5f, 0.75f, 1.0f}});
    std::vector<render::Instance> main, bg;
    render::SimInstanceStats st;
    b.build(f, models, main, bg, &st);  // the type flag is off
    CHECK(main.size() == 1 && !main[0].silhouette && st.silhouettes == 0);
    table.set_occlusion_silhouette(0, true);
    b.build(f, models, main, bg, &st);  // on: the owner's colour with alpha 0x80
    CHECK(main.size() == 1 && main[0].silhouette && main[0].silhouette_color.x == 0.25f && main[0].silhouette_color.y == 0.5f &&
          main[0].silhouette_color.z == 0.75f && main[0].silhouette_color.w == 128.0f / 255.0f && st.silhouettes == 1);
    for (const uint8_t flag : {uint8_t{render::kSnapDeathClone}, uint8_t{render::kSnapCorpse}}) {  // object +0x3a0 & 0xc0
        f.objects[0].flags = flag;
        b.build(f, models, main, bg, &st);
        CHECK(main.size() == 1 && !main[0].silhouette && st.silhouettes == 0);
    }
}

// #733 TREAD_SCROLL (0x629760): each tread's UVOffset.x grows by its point's move along the facing x Tread_Scroll_Rate,
// wrapped into [0, 1]; turning in place moves the two treads opposite ways.
static void test_tread_scroll() {
    const float rate = 0.5f;
    {
        const assets::Mat3x4 prev = render::object_transform(Vec3{0, 0, 0}, Vec3{1, 0, 0}, 1.0f);
        const assets::Mat3x4 fwd = render::object_transform(Vec3{0.5f, 0, 0}, Vec3{1, 0, 0}, 1.0f);  // 0.5 forward
        CHECK(std::fabs(render::tread_scroll_step(prev, fwd, 10.0f, 1.0f, rate, 0.0f) - 0.25f) < 1e-5f);
        CHECK(std::fabs(render::tread_scroll_step(prev, fwd, 10.0f, -1.0f, rate, 0.0f) - 0.25f) < 1e-5f);
        const assets::Mat3x4 back = render::object_transform(Vec3{-0.5f, 0, 0}, Vec3{1, 0, 0}, 1.0f);
        CHECK(std::fabs(render::tread_scroll_step(prev, back, 10.0f, 1.0f, rate, 0.1f) - 0.85f) < 1e-5f);  // -0.15 wraps
        CHECK(std::fabs(render::tread_scroll_step(prev, fwd, 10.0f, 1.0f, rate, 0.9f) - 0.15f) < 1e-5f);   // 1.15 wraps
        const float a = 0.02f;  // turn left in place: the left tread (local +X) goes back, the right one forward
        const assets::Mat3x4 turn = render::object_transform(Vec3{0, 0, 0}, Vec3{std::cos(a), std::sin(a), 0}, 1.0f);
        const float l = render::tread_scroll_step(prev, turn, 10.0f, 1.0f, rate, 0.5f);
        const float r = render::tread_scroll_step(prev, turn, 10.0f, -1.0f, rate, 0.5f);
        CHECK(l < 0.5f && r > 0.5f && std::fabs((0.5f - l) - (r - 0.5f)) < 1e-4f && std::fabs(r - 0.5f - 0.1f) < 2e-3f);
    }
    const std::string dir = (fs::temp_directory_path() / "alamo_render_r5_tests").string();
    std::string err;
    const auto w = render::make_synthetic_sim_world(dir, &err);
    CHECK(w != nullptr);
    if (!w) return;
    render::SnapshotTypeTable table;
    table.build(w->types, objects::ModeKind::Land);
    CHECK(table[0].tread_scroll_rate == 0.0f);  // no TREAD_SCROLL behaviour
    table.set_tread_scroll_rate(0, rate);
    auto ma = std::make_shared<assets::ModelAsset>(*three_bone_model());
    ma->name = "R5_TREADS.ALO";
    ma->proxies.clear();
    ma->skeleton.bind_local[1].m[0][3] = 10.0f;  // B1 on the left (+X), B2 on the right
    ma->skeleton.bind_local[2].m[0][3] = -10.0f;
    ma->skeleton.finalize();
    ma->meshes[0].name = "tread_l";  // any case
    ma->meshes[1].name = "Tread_R";
    render::GpuModel gm;
    gm.asset = ma;
    gm.mesh_hidden.assign(3, 0);
    FakeModels models;
    models.model = &gm;
    render::SimInstanceBuilder b(table);
    render::InterpolatedFrame f;
    f.tick = 1;
    f.objects = {sobj(9, 0)};
    std::vector<render::Instance> main, bg;
    render::SimInstanceStats st;
    b.build(f, models, main, bg, &st);  // the first frame only takes the transform
    CHECK(main.size() == 1 && main[0].param_overrides.size() == 2 && main[0].param_overrides[0].mesh == 0 &&
          main[0].param_overrides[1].mesh == 1 && main[0].param_overrides[0].param == "UVOffset" &&
          main[0].param_overrides[0].value.x == 0.0f && st.treads_scrolled == 1);
    // The axis is the unnormalised matrix column (retail), so the step is move x the type's scale x rate: keep it under 1.
    const float move = 0.4f / table[0].scale, want = move * table[0].scale * rate;  // 0.2
    f.objects[0].position = {move, 0, 0};
    b.build(f, models, main, bg, &st);
    CHECK(main.size() == 1 && main[0].param_overrides.size() == 2 && std::fabs(main[0].param_overrides[0].value.x - want) < 1e-5f &&
          std::fabs(main[0].param_overrides[1].value.x - want) < 1e-5f && std::fabs(want - 0.2f) < 1e-5f);
}

static void test_script_emitters() {
    const std::string dir = (fs::temp_directory_path() / "alamo_render_r5_tests").string();
    std::string err;
    const auto w = render::make_synthetic_sim_world(dir, &err);
    CHECK(w != nullptr);
    if (!w) return;
    CHECK(render::particle_emitter_groups("PE_Engine") == 0x01 && render::particle_emitter_groups("pte_x") == 0x02 &&
          render::particle_emitter_groups("PEM_X") == 0x41 && render::particle_emitter_groups("pptw_glow") == 0x20 &&
          render::particle_emitter_groups("prs") == 0x80 && render::particle_emitter_groups("pgw1") == 0x08 &&
          render::particle_emitter_groups("pas") == 0x10 && render::particle_emitter_groups("p_smoke") == 0);
    render::SnapshotTypeTable table;
    table.build(w->types, objects::ModeKind::Land);
    auto ma = std::make_shared<assets::ModelAsset>(*three_bone_model());
    ma->name = "R5_EMITTERS.ALO";
    ma->proxies.clear();
    for (const char* n : {"PE_ENGINE", "PI_SPARK", "PEM_X"}) {  // proxy sub-objects 3, 4, 5 (after the 3 meshes)
        assets::Proxy px;
        px.name = n;
        px.bone = 1;
        px.hidden = std::string_view(n) == "PI_SPARK";  // the model hides the ion-stun sparks
        ma->proxies.push_back(px);
    }
    render::GpuModel gm;
    gm.asset = ma;
    gm.max_alt = 1;
    gm.mesh_hidden.assign(3, 0);
    FakeModels models;
    models.model = &gm;
    render::SimInstanceBuilder b(table);
    render::SimInstanceBuilder::EmitterOverride eo;
    b.set_emitter_source([&](objects::ObjectId id) { return id == 9 ? eo : render::SimInstanceBuilder::EmitterOverride{}; });
    render::InterpolatedFrame f;
    f.tick = 1;
    f.objects = {sobj(9, 0), sobj(10, 5)};
    std::vector<render::Instance> main, bg;
    render::SimInstanceStats st;
    const auto hidden = [&](size_t i, size_t sub) { return main[i].mesh_hidden.size() > sub && main[i].mesh_hidden[sub] != 0; };
    b.build(f, models, main, bg, &st);  // no override: the model's own flags
    CHECK(main.size() == 2 && !hidden(0, 3) && hidden(0, 4) && !hidden(0, 5) && st.script_emitters == 0);
    eo.hide = 0x01;  // Show_Emitter("Engines", false): pe* (PEM_X too, prefix length only), object 9 only
    b.build(f, models, main, bg, &st);
    CHECK(hidden(0, 3) && hidden(0, 4) && hidden(0, 5) && !hidden(1, 3) && st.script_emitters == 1);
    eo.hide = 0;
    eo.show = 0x05;  // Engines and Ion_Stun shown: the model-hidden sparks too
    b.build(f, models, main, bg, &st);
    CHECK(!hidden(0, 3) && !hidden(0, 4) && !hidden(0, 5) && hidden(1, 4) && st.script_emitters == 1);
    eo.show = 0x01;
    eo.hide = 0x40;  // a hide wins for a proxy in a shown and a hidden group (PEM_X: 0 and 6)
    b.build(f, models, main, bg, &st);
    CHECK(!hidden(0, 3) && hidden(0, 5));
    {  // #1294 the proxy source (a spent flame thrower, 0x7061b0) hides one named proxy, any case, on one object
        render::SimInstanceBuilder b2(table);
        b2.set_hidden_proxy_source([](objects::ObjectId id) { return id == 9 ? std::string_view("pem_x") : std::string_view{}; });
        std::vector<render::Instance> m2, bg2;
        render::SimInstanceStats s2;
        b2.build(f, models, m2, bg2, &s2);
        CHECK(m2.size() == 2 && m2[0].mesh_hidden.size() > 5 && m2[0].mesh_hidden[5] != 0 && m2[0].mesh_hidden[3] == 0 &&
              s2.hidden_proxies == 1 && (m2[1].mesh_hidden.size() <= 5 || m2[1].mesh_hidden[5] == 0));
    }
    // A SimpleSpace engine-glow unit: pe / pte are the glow rule's, the script's Engines hide does not apply.
    eo.show = 0;
    eo.hide = 0x01;
    f.objects[0].engine_flags = render::kEngineGlowUnit;
    f.objects[0].engine_speed_ratio = 1.0f;
    b.build(f, models, main, bg, &st);
    CHECK(!hidden(0, 3) && st.script_emitters == 0);
    // #76 t01 (BKX1_RENDER_RE 1.2 step 3 [H]): the pe group (PE_ENGINE and PEM_X, prefix length only) takes the glow tint
    // clamp(0.8 v / V + 0.2, 0, 1) as its RGBA; PI_SPARK and the other object have none.
    const auto tint = [&](size_t i, size_t proxy) { return main[i].proxy_color.size() > proxy ? main[i].proxy_color[proxy] : -2.0f; };
    CHECK(tint(0, 0) == 1.0f && tint(0, 1) < 0.0f && tint(0, 2) == 1.0f && main[1].proxy_color.empty());
    f.objects[0].engine_speed_ratio = 0.5f;  // 0.8 x 0.5 + 0.2
    b.build(f, models, main, bg, &st);
    CHECK(std::fabs(tint(0, 0) - 0.6f) < 1e-6f && std::fabs(tint(0, 2) - 0.6f) < 1e-6f && main[0].proxy_color_seconds == 0.0f);
    f.objects[0].engine_flags = render::kEngineGlowUnit | render::kEngineGlowOff;  // destroyed engines: hidden, no tint
    f.objects[0].engine_timer_frames = 0;
    b.build(f, models, main, bg, &st);
    CHECK(hidden(0, 3) && tint(0, 0) < 0.0f);
    f.objects[0].engine_timer_frames = 1;  // the timed disable's last frame: 1.0 over 0.1 s
    b.build(f, models, main, bg, &st);
    CHECK(!hidden(0, 3) && tint(0, 0) == 1.0f && main[0].proxy_color_seconds == 0.1f);
}

ALAMO_TEST_MAIN("alamo_render_r5_tests") {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    log::set_min_level(log::Level::Error);
    const std::string src_dir = ALAMO_RENDER_SOURCE_DIR;
    const std::string out_dir = ALAMO_R5_OUT_DIR;
    const bool do_syn = alamo::test::run_synthetic_part();
    const bool do_retail = alamo::test::run_retail_part();
    if (do_syn) {
        test_fog_rules();
#ifdef ALAMO_R5_HAVE_FOG
        test_fog_sim_grid();
        test_reinforce_mask_cache();
#endif
        test_snapshot_plumbing();
        test_oi_snapshot();
        test_builder();
        test_script_emitters();
        test_hover_highlight();
        test_dynamic_transform();
        test_shield_look();
        test_tread_scroll();
        test_occlusion_silhouette();
        test_wind_disturbance();
        test_oi_builder();
        test_stage2_builder();
        test_stealth_spring();
        test_stealth_hardpoint_mask();
        test_land_terrain_model();
        test_stealth_builder();
    }
    if (do_syn || do_retail) {
        test_stealth_type_table();
        test_blob_shadows();
    }
    if (do_syn) {
#ifdef ALAMO_R5_HAVE_ANIM
        test_anim_visibility();
#endif
        render::SurfaceFxLibrary lib;
        test_surface_data(lib);
        test_surface_fx_reload();
        test_runtime_decals(lib);
        test_sim_decorations(lib);
        test_sim_decorations_stage2(lib);
    }
    if (do_retail) test_real_surface_data();
    if (alamo::test::run_vulkan_part() || alamo::test::run_retail_vulkan_part()) test_gpu(src_dir, out_dir);
    std::printf(g_fail ? "alamo_render_r5_tests: %d failure(s)\n" : "alamo_render_r5_tests: OK\n", g_fail);
    return g_fail ? 1 : 0;
}
