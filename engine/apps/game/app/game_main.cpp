// alamo_game (P host): the playable game exe. Per frame (legacy docs/re/MAIN_LOOP.md order): pump the window, capture input (WM_CHAR
// text included), route it (dialogs -> HUD -> world), menus / load screens / HUD / camera / click orders, at most the
// paced sim tick(s), snapshots of the finished ticks, render (world + HUD + dialogs), audio update.
//
//   main menu -> Single Player -> Custom Campaign  -> galactic map -> a human conflict -> load screen -> tactical battle
//                                                      on the planet's map -> back to the galactic map
//             -> Single Player -> Skirmish         -> load screen -> space battle on the chosen map -> main menu
//
// Usage: alamo_game [--game DIR] [--width W --height H] [--hidden] [--audio device|null|off] [--seed S] [--workers N]
//                   [--priority above|normal]   process priority class; default above (normal for --smoke)
//                   [--frames N] [--battle-max-frames N] [--cache-dir DIR] [--vsync|--mailbox|--immediate] [MODPATH=..]
//                   [--frame-overlay] [--profile [--profile-out FILE] [--profile-budget MS]]   OPT1 frame-time overlay
//                   (F11 toggles it, Ctrl+F11 moves it) / tick profiler + per-phase frame report at exit (frame_overlay.hpp)
//                   [--crc-every N]   hash the sim every N ticks (a profiled smoke at the live game's 64 measures
//                   what play pays; the smoke's default, every tick, adds the AI state hash to each tick)
//        alamo_game --smoke skirmish|campaign|land|saveload|dedicated --png-dir DIR [...]   scripted input through the real menus
//                   (tests; saveload: the save / load menus, app_script_saveload.cpp);
//                   ends with the presentation-on/off check (the run's per-tick CRC log == a fresh presentation-free
//                   replay of its recorded command stream) and 0 validation messages. Exit 0 "skipped" without data.
//        alamo_game --export-save SAVE.alsv --out FILE.json [--game DIR] [MODPATH=..]   a save's galactic state as JSON for
//                   tools (save_export.hpp): no window, Vulkan or audio; exit 0, or 1 + a message on stderr
//                   (3 = kExitDifferentData: refused only because the save's game data / mods differ).
// Game data: --game DIR or ALAMO_FOC_DATA (the FoC "corruption" folder).
#include "game_app.hpp"
#include "alamo/game/live_session_host.hpp"
#include "present_latency.hpp"
#include "alamo/render/stream_trace.hpp"
#include "app_mods.hpp"
#include "alamo/game/app_script.hpp"  // script::make_script
#include "alamo/sim/battle_ai.hpp"
#include <algorithm>
#include <charconv>
#include <filesystem>

#include "alamo/assets/texture.hpp"
#include "alamo/audio/audio_system.hpp"  // ALAMO_AUDIO_LOG
#include "alamo/core/bytes.hpp"  // write_text_file
#include "alamo/core/heartbeat.hpp"
#include "alamo/crash/crash_handler.hpp"
#include "alamo/core/log_file.hpp"
#include "alamo/data/values.hpp"  // parse_floats
#include "alamo/vfs/steam_workshop.hpp"
#include "alamo/jobs/topology.hpp"  // sp1: OS hints

#include "alamo/game/host_text.hpp"  // #137: UTF-8 arguments and paths
#include "alamo/game/open_game_data.hpp"  // game_data_root
#include "alamo/game/save_export.hpp"
#include "alamo/render/galactic/galactic_snapshot.hpp"
#include "alamo/sim/l1_loaders.hpp"  // skirmish_option_defaults
#include "alamo/sim/battle_read_view.hpp"
#ifdef ALAMO_DEV_TOOLS
#include "alamo/lua/debug_server.hpp"
#include "../src/ab_script.hpp"
#endif

namespace alamo_game_app {

// Launcher support: --export-save (save_export.hpp). Loads the game data the save needs (the same --game / MODPATH= as the
// game it was saved from), loads the save headless and writes the JSON; faction colours from Factions.xml.
static int export_save_main(const Options& opt, const std::string& save, const std::string& out) {
    const std::string root = game::game_data_root(opt.game);
    if (root.empty() || out.empty()) {
        std::fprintf(stderr, "--export-save needs --out FILE and --game <corruption dir> (or ALAMO_FOC_DATA)\n");
        return 2;
    }
    GameData data;
    std::string err;
    if (!load_game_data(root, opt.game_args, data, &err)) {
        std::fprintf(stderr, "game data: %s\n", err.c_str());
        return 1;
    }
    std::vector<ExportColor> colors;
    for (const render::FactionColor& f : render::load_faction_colors(*data.files)) {
        if (!f.has_color) continue;
        const auto byte = [](float v) { return static_cast<uint8_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
        colors.push_back({f.name, byte(f.color.x), byte(f.color.y), byte(f.color.z)});
    }
    jobs::JobSystem js(jobs::JobSystemConfig{opt.workers});
    bool different_data = false;
    if (!export_save(data, js, save, out, colors, &err, &different_data)) {
        std::fprintf(stderr, "export: %s\n", err.c_str());
        return different_data ? game::kExitDifferentData : 1;
    }
    std::printf("exported %s\n", out.c_str());
    return 0;
}

#ifdef ALAMO_DEV_TOOLS
namespace {

template <class T>
bool number(std::string_view text, T& value) {
    if (text.empty()) return false;
    const auto end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, value);
    return result.ec == std::errc{} && result.ptr == end;
}

}  // namespace

bool App::open_timeline() {
    visual_log::Log entries;
    std::string error;
    if (!commands::CommandRecording::load(opt_.replay, tools_.replay_orders, &error) ||
        !visual_log::load(opt_.visual_log, tools_.replay_orders.to_bytes(), entries, error)) {
        log::errorf("replay", "%s", error.c_str());
        return false;
    }
    auto& timeline = tools_.timeline.emplace(std::move(entries));
    // [port-text-begin: developer console help for visual log replay]
    tools_.console.command("tick", "<number> Jump to a recorded tick", [&timeline](std::string_view arg, std::string& reply) {
        uint64_t tick;
        reply = "tick " + std::string(arg);
        return number(arg, tick) && timeline.seek(tick);
    });
    tools_.console.command("unit", "<id|all> Filter visual notes and shapes", [&timeline](std::string_view arg, std::string& reply) {
        int32_t object;
        if (arg == "all") timeline.select(std::nullopt);
        else if (number(arg, object) && object >= 0) timeline.select(object);
        else return false;
        reply = "unit " + std::string(arg);
        return true;
    });
    tools_.console.command("channel", "<name|all> Filter visual notes and shapes", [&timeline](std::string_view arg, std::string& reply) {
        reply = "channel " + std::string(arg);
        return timeline.channel(arg);
    });
    // [port-text-end]
    if (!opt_.png_dir.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(host_path(opt_.png_dir), ec);
        if (ec) {
            log::errorf("replay", "Cannot create %s", opt_.png_dir.c_str());
            return false;
        }
    }
    return true;
}

// A rewind rebuilds from the checkpoint, so snapshots, selection and HUD state all belong to this recording.
bool App::seek_timeline() {
    const uint64_t target = tools_.timeline->tick();
    const uint64_t current = session_ ? session_->load_point().tick + session_->ticks() : 0;
    if (session_ && target == current) return true;
    std::unique_ptr<GameSession> fresh;
    if (!session_ || target < current) {
        std::string error;
        fresh = load_game(data_, *js_, opt_.replay_save, &error, &tools_.replay_orders, nullptr, nullptr, false, nullptr, ui_.story_text_lookup());
        if (!fresh) {
            log::errorf("replay", "%s", error.c_str());
            return false;
        }
        const auto point = fresh->load_point();
        if (!tools_.timeline->matches_save(point.digest, point.tick)) {
            log::errorf("replay", "Visual log belongs to a different save");
            return false;
        }
    }
    auto& game = fresh ? *fresh : *session_;
    const auto mode = game.active_mode_instance();
    if (!game.advance_replay_to(target)) {
        log::errorf("replay", "Unable to replay to tick %" PRIu64, target);
        return false;
    }
    if (fresh || game.active_mode_instance() != mode) {
        if (!enter_session(fresh ? std::move(fresh) : std::move(session_), opt_.replay_save, &tools_.replay_orders)) return false;
    } else if (game.in_battle()) {
        bview_.capture(game);
    } else {
        capture_galactic_view();
    }
    if (session_->in_battle() && tools_.timeline->selected()) {
        for (const auto* e : tools_.timeline->notes()) {
            if (!e->line) continue;
            bview_.camera().jump_to({e->from.x, e->from.y, e->from.z});
            break;
        }
    }
    motion_.restart();
    return true;
}

void App::timeline_input(ui::InputFrame& frame) {
    if (frame.keys_pressed.test(ui::vk::kEscape)) flow_.on(ScreenEvent::Quit);
    if (!tools_.console.open()) {
        auto view_frame = frame;
        view_frame.width = targets_.width;  // mouse_x has already been scaled to the game view
        if (tools_.timeline->input(view_frame)) frame.buttons_released &= ~ui::button_bit(ui::Button::Left);
    }
    frame.keys_pressed = frame.keys_down = {};
    if (!seek_timeline()) {
        script_.control.smoke_ok = false;
        flow_.on(ScreenEvent::Quit);
    }
}
#endif

// ------------------------------------------------------------------------------------------------ init
bool App::init() {
#ifdef ALAMO_DEV_TOOLS
    if (!opt_.visual_log.empty() && !open_timeline()) return false;
#endif
    std::string root = game::game_data_root(opt_.game);
    if (root.empty()) {
        // #342: started with no --game and no ALAMO_FOC_DATA - look for the game (game_path.txt, Steam, the registry, the
        // fixed folders, then a bounded scan of the fixed drives) and remember it in game_path.txt.
        game::AutoFindInputs in = game::default_auto_find_inputs();
        in.progress = [](uint64_t checked, const std::string& at) {
            if (checked == 0) std::printf("looking for Forces of Corruption on the fixed drives (this can take a while)...\n");
            else
                std::printf("looking for Forces of Corruption: %llu folders checked (%s)\n", static_cast<unsigned long long>(checked),
                            at.c_str());
            std::fflush(stdout);
        };
        const game::AutoFindResult found = game::auto_find_game(in);
        root = found.foc;
        if (root.empty()) {
            log::errorf("game", "alamo_game found no Forces of Corruption folder%s. Pass --game <corruption dir>, set ALAMO_FOC_DATA, "
                         "or put the folder in game_path.txt next to alamo_game.exe.",
                         found.scanned ? (found.limit_hit ? " (the drive scan stopped at its folder limit)" : " on the fixed drives")
                                       : "");
            return false;
        }
        std::printf("game folder: %s%s%s\n", root.c_str(), found.scanned ? " (found by the drive scan)" : "",
                    found.saved ? ", saved to game_path.txt" : "");
        if (!found.save_error.empty())  // a read-only folder: the search runs again on every start
            log::warnf("game", "game_path.txt not written (%s): the game folder is searched for on every start",
                         found.save_error.c_str());
    }
    mods_.game_root = root;
    const auto t0 = Clock::now();
    std::string err;
    if (!load_game_data(root, opt_.game_args, data_, &err)) {
        log::errorf("data", "game data: %s", err.c_str());
        return false;
    }
    if (opt_.live_play_modes) data_.enable_live_play_modes();
#ifdef ALAMO_DEV_TOOLS
    if (tools_.timeline) {
        const auto& settings = tools_.timeline->settings();
        data_.battle_settings.streams = settings.streams;
        data_.battle_settings.space_steering = settings.space_steering;
        data_.battle_settings.parallel_combat = settings.parallel_combat;
        if (data_.ai && data_.ai->tactical) {
            auto& ai = *data_.ai->tactical;
            ai.amortize_ai = settings.amortize_ai;
            ai.ai_lane = settings.ai_lane;
            if (settings.k_ai >= 0) ai.k_ai = static_cast<uint32_t>(settings.k_ai);
        }
    }
#endif
    if (opt_.visual_log.empty() && opt_.ai_lane && data_.ai && data_.ai->tactical) data_.ai->tactical->ai_lane = true;
    std::printf("data: %zu object types, %zu factions, %zu campaigns in %.0f ms\n", data_.types.size(), data_.rules.factions.size(),
                data_.db.campaigns().size(), ms_since(t0));
    jobs::JobSystemConfig config{opt_.workers};
    uint32_t sim_worker_count = 0;
    uint32_t render_worker_count = 0;
    uint32_t bg_worker_count = 0;
    const bool want_split_pools =
        bench_live_battle() || (opt_.sim_thread == "dedicated" && !bench_active() && !smoke_keeps_inline());
    if (want_split_pools) {
        const bool split = opt_.frame_policy != "shared" || (!bench_active() && opt_.sim_thread == "dedicated");
        const auto topology = jobs::read_cpu_topology();
        const auto plan = jobs::frame_workers(topology, opt_.reservations, opt_.workers, split, std::thread::hardware_concurrency());
        config.workers = static_cast<int32_t>(plan.simulation);
        config.background_workers = split ? 0 : static_cast<int32_t>(plan.background);
        config.reserved_threads = opt_.reservations + plan.render;
        if (split && plan.render > 0) {
            jobs::JobSystemConfig draw{static_cast<int32_t>(plan.render)};
            draw.background_workers = static_cast<int32_t>(plan.background);
            draw.reserved_threads = opt_.reservations + plan.simulation;
            draw.workload = profile::Workload::Render;
            gpu_.render_pool = std::make_unique<jobs::JobSystem>(draw);
        }
        sim_worker_count = plan.simulation;
        render_worker_count = plan.render;
        bg_worker_count = plan.background;
        std::printf("allocation requested=%d background=%s reserved=%u simulation=%u render=%u background_workers=%u owner %s\n",
                    opt_.workers, opt_.workers < 0 ? "auto" : "0", opt_.reservations, plan.simulation, plan.render,
                    plan.background, jobs::thread_schedule().c_str());
    }
    js_ = std::make_unique<jobs::JobSystem>(config);
    if (bench_active()) bench_apply_window();  // BM2a: window size, present mode and frame cap
    const bool capture = !opt_.ab_script.empty() || (opt_.hidden && opt_.ab_control_port);
    // [name-ok: the window title (the game's name), not a faction] [port-text: the window title, not in-game text]
    if (!win_.create({"Alamo - Empire at War", opt_.width, opt_.height, true, !opt_.hidden, capture})) return false;
    // Vulkan validation layers add heavy per-draw CPU overhead (~5-10x in command recording). Keep them strictly on for
    // --smoke runs (which assert 0 validation messages) and when ALAMO_VK_VALIDATION=1 is set; disable by default in
    // live play and benchmarks so gameplay and timings run at native Vulkan speed.
    const std::string val_env = env_or_empty("ALAMO_VK_VALIDATION");
    const bool want_validation =
        !val_env.empty() ? (val_env != "0" && !ascii_iequals(val_env, "off") && !ascii_iequals(val_env, "false"))
                         : !opt_.smoke.empty();
    bool strict = false;
    if (want_validation) {
        strict = render::setup_validation_env(ALAMO_RENDER_SOURCE_DIR);
    } else {
        const char* dis = std::getenv("VK_LOADER_LAYERS_DISABLE");
        if (!dis || !*dis) _putenv_s("VK_LOADER_LAYERS_DISABLE", "~implicit~");
    }
    rhi::ContextDesc cd;
    cd.app_name = "alamo_game";
    cd.presentation = true;
    cd.upscaler_features = true;  // [port] FSR upscaling (the Anti-aliasing list's FSR rows): the ML upscaler's device features
    cd.validation = !want_validation ? rhi::Validation::Off : strict ? rhi::Validation::Required : rhi::Validation::IfAvailable;
    if (!ctx_.init(cd)) {
        log::errorf("game", "no suitable Vulkan 1.3 device%s", strict ? " (or the validation layer failed to load)" : "");
        return false;
    }
    std::printf("device %s, validation %s%s\n", ctx_.caps().name.c_str(), ctx_.validation_enabled() ? "on" : "off", strict ? " (required)" : "");
    // [port] the saved video options: present mode, frame cap, advanced video (the resolution below).
    // BM2a: a benchmark run reads no video options file (its preset sets everything, bench_apply_video).
    display_.profile_path = bench_active()                 ? std::string()
                          : !opt_.video_options.empty() ? opt_.video_options
                          : live_input()                ? default_video_profile_path()
                                                        : std::string();
    display_.have_profile = load_video_profile(display_.profile_path, display_.profile);
    display_.detail_options = live_input() || display_.have_profile;
    if (display_.have_profile) {
        if (!opt_.mode_set)
            opt_.mode = !display_.profile.vsync ? rhi::PresentMode::Immediate
                        : display_.profile.vsync_mode == ui::VsyncMode::Mailbox ? rhi::PresentMode::Mailbox : rhi::PresentMode::Fifo;
        if (!opt_.frame_cap_set) opt_.frame_cap = display_.profile.frame_cap;
        display_.window_mode = display_.profile.window_mode;
        sync_detail(display_.profile);  // t43
        std::printf("video options: %s\n", display_.profile_path.c_str());
    }
    if (opt_.hidden && !opt_.ab_script.empty() && !opt_.mode_set) opt_.mode = rhi::PresentMode::Immediate;
    if (bench_active()) bench_apply_video();
    rhi::SwapchainDesc sd;
    sd.hinstance = win_.native_instance();
    sd.hwnd = win_.native_handle();
    sd.width = win_.width();
    sd.height = win_.height();
    sd.mode = opt_.mode;
    sd.exclusive_fullscreen = display_.window_mode == ui::WindowMode::Fullscreen;  // [port: Gabriel 2026-11-13]
    if (!sc_.init(ctx_, sd)) return false;
    display_.vsync_mode = opt_.mode == rhi::PresentMode::Mailbox ? ui::VsyncMode::Mailbox : ui::VsyncMode::Fifo;
    if (display_.have_profile && !opt_.mode_set) display_.vsync_mode = display_.profile.vsync_mode;  // kept while v-sync is off
    update_display_rate(true);
    std::printf("present modes: mailbox %s, immediate %s\n", sc_.supports(rhi::PresentMode::Mailbox) ? "yes" : "no",
                sc_.supports(rhi::PresentMode::Immediate) ? "yes" : "no");
    {
        const char* effective = "inline";
        const char* fallback_reason = "default_inline";
        if (opt_.sim_thread == "dedicated") {
            if (bench_live_battle() && opt_.sim_owner == "dedicated" && gpu_.render_pool != nullptr && render_worker_count > 0) {
                effective = "dedicated";
                fallback_reason = "none";
            } else if (!bench_active() && !smoke_keeps_inline() && gpu_.render_pool != nullptr && render_worker_count > 0) {
                effective = "dedicated";
                fallback_reason = "eligible_skirmish_and_campaign";
            } else if (smoke_keeps_inline()) {
                fallback_reason = "smoke_inline";
            } else if (bench_active() && !bench_live_battle()) {
                fallback_reason = "fixed_benchmark_inline";
            } else if (gpu_.render_pool == nullptr || render_worker_count == 0) {
                opt_.sim_owner = "inline";
                fallback_reason = "insufficient_cores";
            } else {
                fallback_reason = "sim_owner_inline";
            }
        }
        std::printf("sim_thread: requested=%s effective=%s fallback_reason=%s simulation=%u render=%u background=%u "
                    "present_id2=%d present_wait2=%d\n",
                    opt_.sim_thread.c_str(), effective, fallback_reason, sim_worker_count, render_worker_count,
                    bg_worker_count, sc_.present_id2_active() ? 1 : 0, sc_.present_wait2_active() ? 1 : 0);
    }
    if (!opt_.present_latency_out.empty()) {
        auto tracker = std::make_shared<game::PresentLatencyTracker>();
        tracker->start([this](uint64_t gen, uint64_t pid, uint64_t timeout_ns, bool& out_retired) {
            const VkResult r = sc_.wait_for_present2(gen, pid, timeout_ns);
            if (r == VK_SUCCESS) return true;
            if (r == VK_TIMEOUT) {
                out_retired = false;
                return false;
            }
            out_retired = true;
            return false;
        });
        tracker->set_refresh_hz(display_.refresh_hz);
        ui_.bench_rt.present_latency = std::move(tracker);
    }
    gpu_.serial_frames = opt_.frame_policy == "serial";
    if (!gpu_.init(ctx_, data_, *js_, opt_.cache_dir, &err)) {
        log::errorf("game", "%s", err.c_str());
        return false;
    }
    display_.widescreen = !live_input() || display_.profile.widescreen;  // scripted / smoke / benchmark runs fill the window
    if (const GameViewRect gv = view(); !targets_.create(gpu_.alloc, gpu_.ring.frames_in_flight(), gv.width, gv.height)) return false;
    gpu_.renderer.set_anisotropy(static_cast<uint32_t>(display_.profile.advanced.anisotropy));
    // Menus: skirmish maps from the data, audio volumes from the host.
    ui::MenuProviders mp;
    menu_.options.bind(mp);
    // Skirmish maps (legacy docs/re/UI.md section 9): the catalog of Data\Art\Maps, Data\CustomMaps and the mod folders' maps, read once;
    // the front end filters the rows of the Official / Custom tab. Without a single catalog row the name lists stand in:
    // space maps, then land maps, each sorted by name (game_data.hpp; no map moved to the front). kept,
    // because list_maps sees every VFS layer while the catalog's official list sees only the base and MEG layers, so a data
    // set whose MP maps have no decodable header there still gets rows.
    skirmish_catalog_ = std::make_shared<const SkirmishMapCatalog>(build_skirmish_map_catalog(data_));
    std::vector<ui::SkirmishMapInfo> map_rows;
    for (const bool custom_tab : {false, true}) {
        for (const SkirmishMapEntry& e : skirmish_map_rows(*skirmish_catalog_, custom_tab)) {
            ui::SkirmishMapInfo i;
            i.map = e.map;
            i.max_players = e.players;
            i.players = e.players;
            i.name_key = e.name_key;
            i.custom = custom_tab;
            i.space = e.kind == 2;
            // ccpgt t02 (legacy docs/re/UI.md 9.4): a land map whose upper-cased tag contains CONTROL is listed under Capture Control Points.
            i.control = e.kind == 1 && e.mode_tag.find("CONTROL") != std::string::npos;
            map_rows.push_back(std::move(i));
        }
    }
    if (map_rows.empty()) {
        std::vector<std::string> names = skirmish_space_maps(data_);
        const size_t space_count = names.size();
        for (const std::string& m : skirmish_land_maps(data_)) names.push_back(m);
        for (size_t k = 0; k < names.size(); ++k) {
            ui::SkirmishMapInfo i;
            i.map = names[k];
            i.space = k < space_count;
            map_rows.push_back(std::move(i));
        }
    }
    std::printf("skirmish maps: %zu official, %zu custom rows (%zu + %zu catalog entries)\n",
                static_cast<size_t>(std::count_if(map_rows.begin(), map_rows.end(), [](const ui::SkirmishMapInfo& m) { return !m.custom; })),
                static_cast<size_t>(std::count_if(map_rows.begin(), map_rows.end(), [](const ui::SkirmishMapInfo& m) { return m.custom; })),
                skirmish_catalog_->official.size(), skirmish_catalog_->custom_scan.size());
    // the GameConstants MP_Color_* palette (byte RGB) for the staging colour combos.
    mp.player_colors = [this] {
        const render::MpPalette pal = gpu_.resolver ? gpu_.resolver->palette() : render::default_mp_palette();
        const auto byte = [](float v) { return static_cast<uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
        std::vector<ui::Rgba8> out;
        for (const materials::float4& c : pal.color) out.push_back({byte(c.x), byte(c.y), byte(c.z), 255});
        return out;
    };
    // p4uim t03 (legacy docs/re/UI.md 9.6): <stem>.tga, else the map's embedded image, else Generic_Space / Generic_Land.tga; plus the start
    // positions. Cached per map (a selection change asks again; the embedded image is decoded once).
    auto previews = std::make_shared<std::map<std::string, ui::SkirmishPreview>>();
    mp.skirmish_preview = [this, previews](const ui::SkirmishMapInfo& m) {
        if (const auto it = previews->find(m.map); it != previews->end()) return it->second;
        ui::SkirmishPreview pv;
        const size_t slash = m.map.find_last_of(std::string_view("\\/"));
        std::string stem = m.map.substr(slash == std::string::npos ? 0 : slash + 1);
        if (stem.size() > 4 && ascii_iequals(stem.substr(stem.size() - 4), ".ted")) stem.resize(stem.size() - 4);
        SkirmishMapPreview file;
        if (data_.files) file = read_skirmish_map_preview(*data_.files, m.map, m.space);
        if (data_.files)
            for (const assets::TextureCandidate& c : assets::texture_lookup(stem + ".tga"))
                if (data_.files->exists(c.path)) {
                    pv.texture = stem + ".tga";
                    break;
                }
        if (pv.texture.empty() && !file.embedded_image.empty()) {
            auto t = std::make_shared<assets::TextureAsset>();
            if (assets::decode_tga(file.embedded_image, *t)) {
                pv.texture = "temp_map_preview_texture:" + stem;
                ui_.memory_textures[pv.texture] = std::move(t);
            }
        }
        if (pv.texture.empty()) pv.texture = m.space ? "Generic_Space.tga" : "Generic_Land.tga";
        for (const auto& [x, y] : file.starts) pv.starts.push_back({x, y});
        previews->emplace(m.map, pv);
        return pv;
    };
    {  // the advanced game options' defaults (GameConstants MP_Default_*) and the credits range
        const data::GameConstants& gc = data_.db.constants();
        ui::GameOptionsSetup& o = mp.game_option_defaults;
        o.credits = gc.shared.mp_default_credits.value_or(o.credits);  // GameConstants::shared
        o.start_tech = gc.get_int("MP_Default_Start_Tech_Level", o.start_tech);
        o.max_tech = gc.get_int("MP_Default_Max_Tech_Level", o.max_tech);
        o.auto_resolve = std::clamp(gc.get_int("MP_Default_Allow_Auto_Resolve", o.auto_resolve), 0, 3);
        o.random_events = gc.get_bool("MP_Default_Allow_Random_Events", o.random_events);
        o.min_credits = gc.get_int("Min_Skirmish_Credits", o.min_credits);
        o.max_credits = std::max(o.min_credits, gc.get_int("Max_Skirmish_Credits", o.max_credits));
        // the skirmish options dialog (same credits default and range; flags MP_Default_Allow_Heroes / _Free_Starting_
        // Units / _Allow_SuperWeapons / _Pre_Built_Base; win condition 0 = the game type's default)
        ui::SkirmishOptionsSetup& k = mp.skirmish_option_defaults;
        k.credits = o.credits;
        k.min_credits = o.min_credits;
        k.max_credits = o.max_credits;
        // the flags and the kinds' default win conditions (enum names) from the sim's one reader.
        const sim::BattleConfig::SkirmishOptions skd = sim::skirmish_option_defaults(gc);
        k.heroes = skd.heroes;
        k.starting_units = skd.starting_units;
        k.super_weapons = skd.super_weapons;
        k.prebuilt_base = skd.prebuilt_base;
        k.land_default_win = skd.land_default_win;
        k.space_default_win = skd.space_default_win;
    }
    // Video options: the primary display's modes (the current window size selected, else the largest mode under it); the
    // display mode list picks fullscreen (exclusive when the driver offers it) / borderless / windowed; v-sync = a FIFO or Mailbox present mode (the port's
    // V-sync mode combo picks which; off = Immediate), plus the port's frame rate cap and display line.
    display_.modes = display_modes(win_.native_handle());
    if (live_input() || capture) display_.ui_scale = display_.profile.ui_scale;
    if (display_.have_profile && live_input() && ((display_.profile.mode.width && display_.profile.mode.height) || !windowed())) {  // the saved mode
        DisplayMode m = display_.profile.mode;  // full screen without a stored mode: the display's largest mode
        if ((!m.width || !m.height) && !display_.modes.empty()) m = display_.modes.back();
        apply_display(m);
        update_display_rate(true);
    }
    mp.video = [this] {
        ui::VideoSettings v = display_.profile.menu_settings();
        for (const DisplayMode& m : display_.modes) v.resolutions.push_back(ui::utf8_to_utf32(display_mode_label(m)));
        v.resolution = display_mode_index(display_.modes, win_.width(), win_.height(), display_.refresh_hz);
        v.window_mode = display_.window_mode;
        v.ui_scale = display_.ui_scale > 0 ? display_.ui_scale : display_.profile.ui_scale;
        v.widescreen = display_.widescreen;
        v.vsync = opt_.mode != rhi::PresentMode::Immediate;
        v.vsync_mode = display_.vsync_mode;
        v.mailbox_available = sc_.supports(rhi::PresentMode::Mailbox);
        v.frame_cap = opt_.frame_cap;
        const VkPresentModeKHR pm = sc_.present_mode();
        // [port-text-begin: the port's display line, shown as a port string]
        const char* used = pm == VK_PRESENT_MODE_MAILBOX_KHR ? "Mailbox" : pm == VK_PRESENT_MODE_IMMEDIATE_KHR ? "No V-sync" : "FIFO";
        v.display_info = ui::utf8_to_utf32((display_.refresh_hz ? std::to_string(display_.refresh_hz) + " Hz, " : std::string()) + used +
                                         (sc_.exclusive() ? ", Exclusive" : "") +
                                         (display_.frame_cap ? ", " + std::to_string(display_.frame_cap) + " fps cap" : std::string()));
        // [port-text-end]
        v.device = ui::utf8_to_utf32(ctx_.caps().name);
        return v;
    };
    mp.advanced_video = [this] { return display_.profile.advanced; };
    // ui5 t12 (legacy docs/re/AUDIO.md §3.4): a caption whose text is missing or "[TBL]" does not show (nor replace the one on screen).
    full_movie_.set_caption_filter([this](std::string_view id) {
        const std::u16string* t = ui_.text.find(id);
        return t != nullptr && *t != u"[TBL]";
    });
    // N1 / t09: the Save / Load dialogs' list (newest first), the Save dialog's blocker and the overwrite question.
    // Starting a battle writes [AutoSave], including in unattended runs.
    const bool isolate_saves = !opt_.smoke.empty() || !opt_.ab_script.empty() || opt_.ab_control_port;
    menu_.saves.directory = !opt_.saves_dir.empty() ? opt_.saves_dir
                           : isolate_saves && !opt_.png_dir.empty() ? opt_.png_dir + "/saves"
                                                                    : default_saves_dir();
    std::printf("saves: %s\n", menu_.saves.directory.empty() ? "(no folder: %LOCALAPPDATA% unset)" : menu_.saves.directory.c_str());
    mp.saves = [this] {
        std::vector<ui::SaveGameInfo> v;
        // #75 t01: older metadata can omit the suffix or name a texture absent from this installation.
        // Keep the normal atlas and file lookup first, then try the TGA suffix and the faction's alternate art.
        auto resolve_icon = [this](std::string_view name) -> std::string {
            if (name.empty()) return {};
            const auto exists = [this](std::string_view texture) {
                if (ui_.atlas.find(texture)) return true;
                const auto candidates = assets::texture_candidates(texture);
                return std::any_of(candidates.begin(), candidates.end(), [this](const std::string& path) {
                    return data_.files->exists(path);
                });
            };
            if (exists(name)) return std::string(name);
            const size_t last_delimiter = name.find_last_of(".\\/");
            if (last_delimiter != std::string_view::npos && name[last_delimiter] == '.') return {};
            std::string tga = std::string(name) + ".tga";
            return exists(tga) ? std::move(tga) : std::string();
        };
        // #308: the rows' words through the text path (no retail key; pseudo-localised under ALAMO_PSEUDO_LOC)
        const SaveRowWords row_words{ui::utf32_to_utf8(port_text(U"(unnamed)")), ui::utf32_to_utf8(port_text(U"Week "))};
        for (const SaveEntry& e : list_saves(menu_.saves.directory)) {
            ui::SaveGameInfo i;
            i.name = e.name;
            if (!e.readable) {  // top level, so the player can still delete it
                i.label = ui::utf8_to_utf32(e.name) + port_text(U"  -  (unreadable: " + ui::utf8_to_utf32(e.error) + U")");
                v.push_back(std::move(i));
                continue;
            }
            if (e.name == kAutoSaveName) {  // retail shows [AutoSave] as TEXT_GUI_AUTO_SAVE, first, outside any tree
                i.label = txt("TEXT_GUI_AUTO_SAVE", U"[Auto Save]");  // retail's English
                v.insert(v.begin(), std::move(i));
                continue;
            }
            // [port: Gabriel 2026-11-13] the tree (save_games.hpp TREE): campaign / skirmish map > faction > playthrough.
            const SaveMeta& m = e.meta;
            const bool skirmish = m.kind == "skirmish";
            const galactic::FactionRules* fr = nullptr;
            for (const galactic::FactionRules& f : data_.rules.factions)
                if (ascii_iequals(f.name, m.faction)) fr = &f;
            i.icon = resolve_icon(m.faction_icon);
            if (i.icon.empty() && fr) i.icon = resolve_icon(fr->icon);
            if (i.icon.empty() && fr) i.icon = resolve_icon(fr->xml_text("Alternate_Icon_Name"));
            i.label = ui::utf8_to_utf32(save_row_label(m, row_words));
            const std::string what = m.title.empty() ? m.campaign : m.title;
            // [port-text-begin: the port's save-list group names (no retail key), shown through port_text]
            i.groups.push_back({m.kind + ":" + m.campaign, skirmish ? port_text(U"Skirmish: ") + ui::utf8_to_utf32(what) : ui::utf8_to_utf32(what)});
            std::u32string faction = m.faction.empty() ? port_text(U"(no faction)") : ui::utf8_to_utf32(m.faction);
            if (fr && !fr->text_id.empty() && ui_.gui.text_db() && ui_.gui.text_db()->find(fr->text_id))
                faction = ui_.gui.caption_text(fr->text_id);
            i.groups.push_back({m.faction, std::move(faction), i.icon});
            if (!skirmish) {
                const std::string started = format_local_time(m.playthrough_started);
                i.groups.push_back({m.playthrough, m.playthrough.empty() ? port_text(U"Earlier saves")
                                                   : started.empty()      ? port_text(U"Game")
                                                                          : port_text(U"Game started ") + ui::utf8_to_utf32(started)});
            }
            // [port-text-end]
            v.push_back(std::move(i));
        }
        return v;
    };
    mp.save_blocker = [this] {
        if (menu_.saves.directory.empty()) return port_text(U"No saved games folder (%LOCALAPPDATA% is not set)");
        if (session_ui_.live_sim) return std::u32string();  // #2041: the owner's probe
        if (!session_ || demo_session()) return port_text(U"No game is running");
        return port_text(ui::utf8_to_utf32(session_->check_save()));  // the session's reason, in English
    };
    mp.save_eligibility_start = [this](uint64_t dialog_instance) -> ui::SaveEligibilityStatus {
        if (menu_.saves.directory.empty())
            return {ui::SaveEligibility::Blocked, port_text(U"No saved games folder (%LOCALAPPDATA% is not set)"),
                    dialog_instance};
        if (auto* live = session_ui_.live_sim.get(); live && !session_) {  // #2041: polled per frame
            if (live->request_save_eligibility(dialog_instance)) return {ui::SaveEligibility::Pending, {}, dialog_instance};
            return {ui::SaveEligibility::Blocked, port_text(U"No game is running"), dialog_instance};
        }
        if (!session_ || demo_session())
            return {ui::SaveEligibility::Blocked, port_text(U"No game is running"), dialog_instance};
        const std::string why = session_->check_save();
        return {why.empty() ? ui::SaveEligibility::Allowed : ui::SaveEligibility::Blocked,
                why.empty() ? std::u32string() : port_text(ui::utf8_to_utf32(why)), dialog_instance};
    };
    mp.save_dialog_closed = [this](uint64_t dialog_instance) {
        if (menu_.saves.async_ops) menu_.saves.async_ops->cancel_eligibility_probe(dialog_instance);
        if (auto* live = session_ui_.live_sim.get()) live->cancel_save_eligibility(dialog_instance);
    };
    mp.save_exists = [this](const std::string& name) { return game::save_exists(menu_.saves.directory, name); };
    mp.skirmish_maps = [map_rows] { return map_rows; };
    if (!opt_.bench.active()) init_mod_picker(mods_, mp, opt_.game_args);  // the Mods button (scripted runs open it, never Launch)
    if (!opt_.bench.active()) init_bench_menu(mp);  // #160 the Benchmark button (scripted runs open it, never Run)
    // the staging faction list from the data (Is_Playable, non-neutral, FactionFiles.xml order), not built-in names.
    for (const galactic::FactionRules& f : data_.rules.factions)
        if (f.is_playable && !f.is_neutral) mp.skirmish_factions.push_back({f.name, f.text_id, f.map_preview_icon});
    // the advanced options' tech slider range is shifted by the selected faction's adjustment.
    mp.tech_adjustment = [this](std::string_view faction) {
        const uint32_t f = data_.rules.find_faction(faction);
        return f < data_.rules.factions.size() ? data_.rules.factions[f].displayed_tech_level_adjustment : 0;
    };
    // #1535: every faction's Factions.xml <Text_ID> for the campaign / galactic conquest menus.
    mp.faction_text_id = [this](std::string_view faction) {
        const uint32_t f = data_.rules.find_faction(faction);
        return f < data_.rules.factions.size() ? data_.rules.factions[f].text_id : std::string();
    };
    if (!ui_.init(gpu_, data_, std::move(mp), &err)) {
        log::errorf("ui", "UI: %s", err.c_str());
        return false;
    }
    resize_ui();
    // OI host: the hotkey table's defaults (W A S D movement, arrows / numpad yaw-pitch-roll, Pause) and the queue
    // modifier drive the camera / order bindings from the first frame (before: ui::Bindings' own defaults until the
    // controls dialog was accepted).
    sync_control_bindings(ui_.hotkeys, menu_.options.camera, ui_.bindings);
    driver_.attract.set_config(load_attract_config(data_.db.constants()));
    driver_.saliency = game::load_saliency_weights(data_.db.constants());
    {
        const data::GameConstants& gc = data_.db.constants();
        // the in-game cinematic camera (legacy docs/re/TSW_PLANET_DESTROY.md §11.3)
        camera_.enabled = gc.get_bool("In_Game_Cinematics", true);
        camera_.letterbox_height = gc.get_float("Camera_FX_Manager_Letterbox_Height", 0.085f);
        // mcx4 (MCX4_T11_T12_RE_ANSWERS §C3): the unit-response speaker ranking.
        if (const auto v = gc.get("Unit_Command_Rankings_By_Category"))  // ledger: consumes GameConstants.Unit_Command_Rankings_By_Category
            audio_.set_command_rankings(*v);
        if (const auto v = gc.get("Object_Visual_Status_Particle_Attach_Bone_Names")) bview_.set_status_particle_bones(std::string(*v));  // vis1 t06
        {  // #734: the Earthquake / Telekinesis target poses (presentation only)
            render::TargetPoseConstants tp;
            tp.earthquake_shake_speed = gc.get_float("Earthquake_Shake_Speed", tp.earthquake_shake_speed);
            if (const auto v = gc.get("Earthquake_Shake_Magnitude")) {
                float m[3] = {};
                if (data::parse_floats(*v, m, 3) == 3) std::copy(m, m + 3, tp.earthquake_shake_magnitude);
            }
            tp.telekinesis_hover_height = gc.get_float("Telekinesis_Hover_Height", tp.telekinesis_hover_height);
            tp.telekinesis_max_bob_height = gc.get_float("Telekinesis_Max_Bob_Height", tp.telekinesis_max_bob_height);
            tp.telekinesis_max_wobble_angle = gc.get_float("Telekinesis_Max_Wobble_Angle", tp.telekinesis_max_wobble_angle);
            tp.telekinesis_wobble_cycle_time = gc.get_float("Telekinesis_Wobble_Cycle_Time", tp.telekinesis_wobble_cycle_time);
            tp.telekinesis_wobble_fade_time = gc.get_float("Telekinesis_Wobble_Fade_Time", tp.telekinesis_wobble_fade_time);
            bview_.set_target_pose_constants(tp);
        }
    }
    // The unsynced presentation generator (0x140a2ab18, seeded from the performance counter at boot); smoke runs fixed.
    camera_.rng.reseed(opt_.smoke.empty() && opt_.ab_script.empty() && !bench_active()
                           ? static_cast<uint64_t>(Clock::now().time_since_epoch().count()) : 0xf0f0f0f0u);
    // Live play: the user's Windows double-click time / rectangle (legacy docs/re/P1_DOUBLE_CLICK_MOVE.md §0); smoke runs keep the defaults.
    if (live_input()) controls_.world = ui::InputState(ui::system_input_config());
    if (!audio_.init(data_, opt_.audio, opt_.seed ^ 0xA0D10u, &err)) log::warnf("audio", "%s (continuing without)", err.c_str());
    // #50 t08 gate 9: a positional start's parent object hidden by the running battle's fog (none outside a battle).
    audio_.set_fog_test([this](uint64_t object) {
        if (bview_.active()) {
            if (const auto pub = bview_.latest_publication(); pub && pub->snapshot) {
                const auto& objs = pub->snapshot->objects;
                const auto it = std::lower_bound(objs.begin(), objs.end(), static_cast<objects::ObjectId>(object),
                                                 [](const render::SnapshotObject& o, objects::ObjectId id) { return o.id < id; });
                return it != objs.end() && it->id == static_cast<objects::ObjectId>(object) &&
                       (it->flags & render::kSnapFogHidden) != 0;
            }
        }
        return false;
    });
    // [port] ALAMO_AUDIO_LOG=<file> (#49 / #379 playtests by log) keeps the newest sound events and writes them to <file>
    // when the run ends. Nothing else reads the log, so without it none is kept. The bound (about 300 MiB with the text)
    // keeps a long run from filling the memory and from closing late (#2260).
    audio_.set_log_limit(env_or_empty("ALAMO_AUDIO_LOG").empty() ? 0 : size_t{1} << 20);
    ui_.gui.set_sfx_hook([this](std::string_view ev, int32_t) { audio_.ui(ev); });
    if (live_input()) ui_.gui.set_clipboard([] { return clipboard_text(); }, [](std::u32string_view t) { set_clipboard_text(t); });
    ui_.galactic_hud.set_sfx_hook([this](std::string_view ev, int32_t) { audio_.ui(ev); });
    ui_.tactical_hud.set_sfx_hook([this](std::string_view ev, int32_t) { audio_.ui(ev); });
    load_game_options();  // audio, gameplay, camera and key bindings from the last run (live play)
    faction_colors_ = render::load_faction_colors(*data_.files);
    simplified_colors_ = render::load_simplified_colors(data_.db.constants().element);  // #468
    gview_.init(gpu_, data_, faction_colors_, render::load_route_line_style(*data_.files));
    apply_camera_tuning();
    // P4 screens / panels / cursor / radar / hotkeys.
    info_ui_.screens.init(ui_.gui);
    info_ui_.dialogs.init(ui_.gui);
    {
        std::vector<uint8_t> xml;
        if (data_.files->read("Data\\XML\\MousePointers.xml", xml)) {
            const data::XmlDocument doc = data::XmlDocument::parse(xml, "MousePointers.xml");
            if (doc.ok() && controls_.cursor_table.parse(doc.root()) > 0) {
                controls_.cursor_table.resolve_frames([this](std::string_view n) {
                    if (ui_.atlas.find(n)) return true;
                    // ui ask 1: a silent existence check (the texture cache logged every missing *_01.TGA frame).
                    for (const std::string& c : assets::texture_candidates(n))
                        if (data_.files->exists(c)) return true;
                    return false;
                });
                controls_.cursor.init(controls_.cursor_table, &ui_.atlas, [this](std::string_view t) { return ui_.pages.resolve(t); });
                controls_.cursor_ok = true;
            }
        }
        std::string e;
        radar_.settings.load(*data_.files, &e);
        if (const data::XmlNode& gc = data_.db.constants().element) {
            info_ui_.config = ui::tooltip_config_from(gc);  // HUD_GAPS §2.2 delays / fade / min display / layout
            hud_consts_ = ui::hud_constants_from(gc);  // bar spacing, radar selection colour, prompt colour
            if (ui_.fonts) ui_.fonts->set_defaults(hud_consts_.fonts);  // the GameConstants default fonts
        }
        ui_.galactic_hud.set_constants(hud_consts_);
        ui_.tactical_hud.set_constants(hud_consts_);
        hud_images_ = [this](std::string_view t) { return ui_.pages.resolve(t); };
        std::vector<std::string> names;
        for (ui::HudPanel* p : session_ui_.panels.all())
            for (const std::string& n : p->shell_names()) names.push_back(n);
        apply_tooltip_config();
        std::vector<std::string> missing;
        ui_.panel_shells.load(ui_.components, [this](std::string_view n) { return gpu_.cache->model(n); }, names, &missing);
        const render::TextureSource tex = [this](std::string_view n, assets::TextureRole role) { return gpu_.cache->texture(n, role); };
        ui_.panel_shells_ok = !ui_.panel_shells.empty() && ui_.panel_drawer.upload(gpu_.renderer, ui_.panel_shells, tex, &e);
        ui_.panel_drawer.wait_uploads(gpu_.up);
        for (const ui::ShellSet::Shell& s : ui_.panel_shells.shells()) ui_.panel_shells.set_visible(s.component, false);
    }
    // the tick profiler (wall clock; the sim only writes it) and the frame-time overlay.
    if (opt_.profile) {
        profile::start(65536);
        tools_.overlay.set_log(true);
    }
    tools_.overlay.set_anchor(display_.profile.overlay_anchor);
    if (opt_.frame_overlay) tools_.overlay.set_shown(true, opt_.profile);
    if (opt_.developer) {
        // [port-text-begin: help for developer-only console commands]
        tools_.console.toggle("overlay", "Show frame times (F11)", [this] { return tools_.overlay.shown(); },
                              [this](bool shown) { tools_.overlay.set_shown(shown, opt_.profile); });
        tools_.console.toggle("distance_fog", "Draw battle distance fog", bview_.draw_distance_fog);
        tools_.console.toggle("fog_of_war", "Draw battle fog shading", [this] { return bview_.draw_fog_of_war(); },
                              [this](bool v) { bview_.set_draw_fog_of_war(v); });
#ifdef ALAMO_DEV_TOOLS
        register_environment_command();
        bview_.debug = std::make_shared<BattleDebugRequest>();
        const auto layer = [this](const char* name, const char* help, bool DebugLayers::*field) {
            auto& layers = bview_.debug->layers;
            tools_.console.toggle(name, help, [&layers, field] { return layers.load().*field; },
                                  [&layers, field](bool on) {
                                      auto next = layers.load();
                                      next.*field = on;
                                      layers.store(next);
                                  });
        };
        layer("draw_paths", "Show movement paths", &DebugLayers::paths);
        layer("draw_targets", "Connect attackers to targets", &DebugLayers::targets);
        layer("draw_ranges", "Show nominal weapon ranges", &DebugLayers::ranges);
        layer("draw_slots", "Label assigned movement destinations", &DebugLayers::slots);
        layer("draw_fog", "Show local fog cells", &DebugLayers::fog);
        tools_.console.toggle("inspect", "Follow a selected unit or click a unit to inspect", [this] { return tools_.inspect; },
                              [this](bool on) {
                                  tools_.inspect = on;
                                  if (!on) bview_.debug->inspect_id = 0;
                              });
#endif
        auto cheat = [this](std::string name, std::string help) {
            tools_.console.command(name, std::move(help), [this, name](std::string_view args, std::string& reply) {
                if (!opt_.visual_log.empty()) {
                    reply = "Replay is read-only";
                    return false;
                }
                auto event = game::cheat_event(opt_.developer, name, args);
                if (!event) return false;
                if (screen() != Screen::Battle && (screen() != Screen::Galactic || name != "credits")) {
                    reply = name == "credits" ? "Start a game first" : "Enter a battle first";
                    return false;
                }
                if (!admitted(submit_correlated(std::move(*event), false))) {
                    reply = "Command refused";
                    return false;
                }
                reply = name + " queued. Using cheats marks the session.";
                return true;
            }, Console::Flag::Cheat);
        };
        cheat("credits", "<amount> Give your faction credits");
        cheat("spawn", "<type> Spawn a unit at map centre");
        cheat("invulnerable", "<object id> Protect a battle unit");
        cheat("win", "Win the battle");
        cheat("lose", "Lose the battle");
        // [port-text-end]
        for (const auto& line : opt_.console_commands) {
            if (!tools_.console.execute(line)) {
                log::errorf("console", "%s", tools_.console.response().c_str());
                return false;
            }
            log::infof("console", "%s", tools_.console.response().c_str());
        }
    }
#ifdef ALAMO_DEV_TOOLS
    if (tools_.timeline) return seek_timeline();
    if (opt_.ab_control_port && !tools_.ab_control.open(*opt_.ab_control_port, opt_.png_dir)) return false;
    if (!opt_.ab_script.empty() && !script::start_ab_script(opt_.ab_script, *this, script_)) return false;
#endif
    if (!opt_.smoke.empty()) script_.start(script::make_script(options(), *this));
    if (bench_active()) return bench_start();  // BM2a: straight into the save, no intro or menus
    if (!opt_.movies.empty() && next_movie()) flow_.on(ScreenEvent::IntroMovies);
    else show_menu_after_intro();
    return true;
}

// The main menu after the intro movies (or at once without them).

// ------------------------------------------------------------------------------------------------ run
int App::run() {
    diagnostics::WatchThread watch(diagnostics::ThreadRole::Render);
    if (!init()) {
        if (ctx_.device_lost()) end_on_device_loss();
        return 1;
    }
    while (screen() != Screen::Quit && win_.pump()) {
        if (bench_child_running()) {  // #160: a benchmark run from the menu has the screen; this window is hidden
            poll_bench_menu();
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            continue;
        }
        crash::set_screen(screen_name(screen()));
        const bool loading = screen() == Screen::SessionLoad || screen() == Screen::BattleLoad || ui_.load.is_open();
        diagnostics::Work busy(!loading && !menu_.paused && !win_.minimized());
        // #2040: the id of the frame about to run. frame() posts the campaign Begin (and its poll trace) with it and
        // increments frames_ at its end, so the AfterPresent of the same frame must use this id, not frames_.
        const uint64_t presented_frame = frames_;
        frame();
        if (ctx_.device_lost()) end_on_device_loss();
        update_display_rate(false);
        display_.limiter.wait();  // [port: Gabriel] frame rate cap (live play only)
        const uint32_t post_ms = static_cast<uint32_t>(ms_since(t0_));
        if (auto* live = session_ui_.live_sim.get();
            live && !session_ && live->campaign_poll() && screen() == Screen::Galactic) {
            live->post_campaign_after_present(presented_frame, post_ms);
        } else {
            const uint32_t armed_ms = display_.campaign.after_present(post_ms);
            display_.campaign_trace.on_after_present(presented_frame, post_ms, armed_ms);
        }
        if (opt_.frames >= 0 && static_cast<long>(frames_) >= opt_.frames) break;
        if (!script_.empty() && script_.done()) break;
        if (bench_active() && bench_done()) break;
        if (script_.empty() && screen() == Screen::Menu && !ui_.gui.top() && controls_.world.key_pressed(ui::vk::kEscape)) break;
    }
    if (bench_live_battle() && driver_.bench.counted) {
        ft_.end_ns = std::max(profile::now_ns(), ft_.start_ns);
        ft_.frame = static_cast<float>(ms_since(frame_t0_));
        tools_.overlay.add_frame(ft_);
        bench_sample(ft_);  // close before formatting the profile
    }
    if (!bench_active() && (tools_.overlay.capturing() || opt_.profile) && frame_t0_ != Clock::time_point{}) {
        ft_.end_ns = std::max(profile::now_ns(), ft_.start_ns);
        ft_.frame = static_cast<float>(ms_since(frame_t0_));
        tools_.overlay.add_frame(ft_);
        frame_t0_ = {};
    }
    if (!bench_active() && tools_.overlay.capturing()) toggle_profile_capture();
    const bool profiling = profile::enabled();
    if (profiling) profile::stop();  // the CRC check's replays below are not part of the run
#ifdef ALAMO_DEV_TOOLS
    if (!tools_.ab_control.flush_shots()) script_.control.smoke_ok = false;
#endif
    int rc = bench_live_battle() ? bench_finish() : 0;  // drain the measured GPU slots before formatting the profile
    if (profiling && opt_.profile) {
        if (!bench_active()) live_gpu_flush();
        const std::vector<profile::TickRecord> ticks = profile::snapshot();
        const std::string text =
            tools_.overlay.report(opt_.profile_budget) + "\n" + profile::format_mode_reports(ticks, opt_.profile_budget);
        std::printf("%s", text.c_str());
        if (!opt_.profile_out.empty() && !write_text_file(opt_.profile_out, text))  // #137: a UTF-8 path
            log::errorf("game", "cannot write %s", opt_.profile_out.c_str());
        if (!opt_.profile_trace.empty() && !write_text_file(opt_.profile_trace, tools_.overlay.chrome_trace(ticks)))
            log::errorf("game", "cannot write %s", opt_.profile_trace.c_str());
    }
    if (const std::string path = env_or_empty("ALAMO_AUDIO_LOG"); !path.empty()) {  // #49 / #379: the whole audio event log
        const alamo::audio::AudioSystem* as = audio_.system();
        if (!as || !write_text_file(path, as->log_text())) log::errorf("game", "cannot write the audio log %s", path.c_str());
        else std::printf("audio log: %zu events written to %s\n", as->log().size(), path.c_str());
    }
    if (bench_active() && !bench_live_battle()) rc = bench_finish();
    if (!bench_active()) {
        if (auto* plt = game::present_latency_ptr(ui_.bench_rt.present_latency)) {
            plt->stop_and_join();
            std::printf("%s\n", plt->format_summary().c_str());
            if (!opt_.present_latency_out.empty()) (void)plt->write_csv(opt_.present_latency_out);
            ui_.bench_rt.present_latency.reset();
        }
    }
    if (!opt_.smoke.empty()) {
        const bool finished = script_.done() && !script_.control.failed;
        std::printf("smoke %s: %zu / %zu steps, %" PRIu64 " frames, %" PRIu64 " battles, galactic AI orders %" PRIu64 "\n", opt_.smoke.c_str(),
                    script_.index(), script_.size(), frames_, totals_.battles, session_ ? session_->galactic_ai_orders() : 0);
        print_upscaler_line();  // #107 / #108: the upscaler the run drew with
        if (session_)
            std::printf("session: %" PRIu64 " ticks, orders routed %" PRIu64 " (moves %" PRIu64 ", attacks %" PRIu64 ", rejected %" PRIu64
                        "), commands applied %" PRIu64 " rejected %" PRIu64 "; audio: %" PRIu64 " ui, %" PRIu64 " responses, %" PRIu64
                        " deaths, %" PRIu64 " hits, %" PRIu64 " fires, %" PRIu64 " mode scenes\n",
                        session_->ticks(), session_->order_stats().routed, session_->order_stats().moves, session_->order_stats().attacks,
                        session_->order_stats().rejected, session_->host().commands_applied(), session_->host().commands_rejected(), audio_.stats().ui,
                        audio_.stats().responses, audio_.stats().deaths, audio_.stats().hits, audio_.stats().fires, audio_.stats().scenes);
        std::printf("screens: %" PRIu64 " battle choices, %" PRIu64 " auto-resolve choices, %" PRIu64 " story offers, %" PRIu64
                    " encyclopedia frames, %" PRIu64 " retry boxes, %" PRIu64 " reinforcement drops, holocron %zu chart samples\n",
                    totals_.choices, totals_.auto_resolves, totals_.story_dialogs, info_ui_.encyclopedia_shown, totals_.retry_boxes, totals_.tactical.reinforce_drops, session_ui_.holocron.samples());
        std::printf("reveal: %" PRIu64 " planet-revealed sfx, %" PRIu64 " moves to unrevealed planets dropped\n", totals_.galactic.reveal_sfx,
                    totals_.galactic.hidden_moves_dropped);
        std::printf("build pads: %" PRIu64 " refused clicks (greyed pads)\n", totals_.galactic.build_refusals);  // ui4 t02
        std::printf("announcer: %" PRIu64 " galactic announcements\n", totals_.galactic.announcements);       // ui4 t08
        std::printf("hud feeds: %" PRIu64 " reticle frames, %" PRIu64 " reticle orders, %" PRIu64 " Lua GUI calls, %zu galactic heroes, "
                    "reticle table %zu, buy bar hidden %" PRIu64 " frames (builder behind the camera)\n",
                    totals_.tactical.reticle_frames, totals_.tactical.reticle_orders, totals_.gui_calls_applied, session_ui_.panels.galactic_hero_count,
                    ui_.tactical_config.reticles.size(), totals_.tactical.buy_bar_hidden);
        std::printf("move acks: %" PRIu64 " (%" PRIu64 " particles spawned, %" PRIu64 " normal acks killed by a double click)\n",
                    totals_.tactical.move_acks, totals_.tactical.move_acks_drawn, totals_.tactical.move_ack_kills);
        // OI host: the camera / controls decisions hold on the tables the run used (scripts never rebind).
        for (const std::string& v : check_control_decisions(ui_.hotkeys, ui_.bindings)) {
            log::errorf("controls", "%s", v.c_str());
            script_.control.smoke_ok = false;
        }
        if (session_) {
            const PortEventStats& ps = session_->port_stats();
            const SpecialStats& ss = session_->special_stats();
            std::printf("P4 host: %" PRIu64 " auto-resolve results, %" PRIu64 " story cues (%" PRIu64 " speech); withdraw %" PRIu64 " (%" PRIu64
                        " accepted, %" PRIu64 " dropped), battle auto-resolve %" PRIu64 " (%" PRIu64 " refused)\n",
                        totals_.auto_results, totals_.story_cues, audio_.stats().speech, ps.withdraw, ps.withdraw_accepted, ps.withdraw_dropped,
                        ps.tactical_auto_resolve, ps.tactical_auto_resolve_refused);
            std::printf("P4 specials: %" PRIu64 " activations, %" PRIu64 " dialogs, %" PRIu64 " errors, %" PRIu64 " purchases, %" PRIu64
                        " sabotages, %" PRIu64 " hacks, %" PRIu64 " slices (%" PRIu64 " ok), %" PRIu64 " unlocks, %" PRIu64
                        " respawns scheduled / %" PRIu64 " done, %" PRIu64 " SFX, %" PRIu64 " messages\n",
                        totals_.galactic.activations, ss.dialogs, ss.errors, ss.purchases, ss.sabotages, ss.hacks, ss.slices, ss.slice_successes,
                        ss.types_unlocked, ss.respawns_scheduled, ss.respawned, totals_.galactic.special_sfx, totals_.galactic.special_msgs);
            std::printf("OI host: %" PRIu64 " ticks under the cinematic rate lock, %" PRIu64 " fast-forward toggles, %" PRIu64
                        " attract demos, %" PRIu64 " audio flag changes\n",
                        session_->rate_lock_ticks(), totals_.fast_toggles, driver_.attract_runs, audio_.stats().flag_changes);
            std::printf("story UI: %" PRIu64 " raised, %" PRIu64 " sent, %" PRIu64 " applied, %" PRIu64 " dropped; reward media: %" PRIu64
                        " movies, %" PRIu64 " speeches\n",
                        session_ui_.story_ui.raised_total(), totals_.story_ui_sent, ps.story_ui, ps.story_ui_dropped, totals_.reward_movies,
                        totals_.reward_speeches);  // L1/S4 wave 1
        }
        for (const std::string& n : control().notes) std::printf("note: %s\n", n.c_str());
        // #2046: the dedicated sim thread records no command stream to replay (crc_check): the script's checks stand alone
        const bool crc = finished && (opt_.smoke == "dedicated" || crc_check());
        if (!finished || !crc || !script_.control.smoke_ok) rc = 1;
    }
#ifdef ALAMO_DEV_TOOLS
    if (bench_active() && !script_.control.smoke_ok) rc = 1;
    if (tools_.timeline && (!script_.control.smoke_ok || (!opt_.png_dir.empty() && !script_.control.shot_done))) rc = 1;
    if (!opt_.ab_script.empty() && (!script_.done() || script_.control.failed || !script_.control.smoke_ok)) rc = 1;
    if (!opt_.environment.empty() && script_.control.failed) rc = 1;
#endif
    (void)ctx_.wait_idle();  // the last frames can still report the loss
    if (ctx_.device_lost()) end_on_device_loss();
    shutdown();
    // A leak fails the runs that check for one. A player's quit stays a clean exit: the launcher reports any other code as
    // a crash.
    const rhi::ShutdownReport report = rhi::report_shutdown(ctx_);
    const bool checked = report.validated || !script_.empty() || opt_.bench.active();
    if (checked && !report.clean()) rc = 1;
    win_.destroy();
    if (!opt_.smoke.empty()) std::printf(rc == 0 ? "alamo_game smoke %s: OK\n" : "alamo_game smoke %s: FAILED\n", opt_.smoke.c_str());
    return rc;
}

}  // namespace alamo_game_app

using namespace alamo_game_app;

// SIMP sp2: the live game's CRC cadence (main below).
static constexpr uint32_t kGameCrcCheckpoint = 64;  // the goldens' v2 checkpoint cadence
static constexpr size_t kGameCrcRing = 4096;        // records kept in live play (~2.4 h of ticks at 64)

// `--bench-new-save FILE ...` / `--bench-maps`: loads the game data and works on it without a window or a renderer.
static int bench_new_main(const Options& opt) {
    if (const std::string why = check_bench_new_save(opt.bench_new); !why.empty()) {
        std::fprintf(stderr, "benchmark: %s\n", why.c_str());
        return 2;
    }
    const std::string root = game::game_data_root(opt.game);
    if (root.empty()) {
        std::printf("alamo_game --bench-new-save: ALAMO_FOC_DATA / --game not set: skipped\n");
        return 0;
    }
    GameData data;
    std::string err;
    if (!load_game_data(root, opt.game_args, data, &err)) {
        std::fprintf(stderr, "game data: %s\n", err.c_str());
        return 1;
    }
    if (opt.bench_new.maps) {
        for (const std::string& line : bench_map_lines(data)) std::printf("%s\n", line.c_str());
        return 0;
    }
    jobs::JobSystem js(jobs::JobSystemConfig{opt.workers});
    std::string summary;
    if (!make_bench_save(data, js, opt.bench_new, &summary, &err)) {
        std::fprintf(stderr, "bench-new-save: %s\n", err.c_str());
        return 1;
    }
    std::printf("bench-new-save: %s\n", summary.c_str());
    return 0;
}

// #137: deletes the file at UTF-8 path `path` (nothing for an empty path).
static void remove_host_file(const std::string& path) {
    std::error_code ec;
    if (!path.empty()) std::filesystem::remove(game::host_path(path), ec);
}

// bm3 --bench-regen MANIFEST: loads the game data, makes the scenario's session again from its make line (benchmark_save.hpp) and turns the
// command line into `--bench-make MANIFEST --bench-save <the new save>` (the other flags stay). 0 = ready, else the exit code.
static int bench_regen_prepare(const Options& opt, const std::vector<std::string>& args, const std::string& manifest, std::string& regen_save,
                               std::vector<std::string>& scenario_args) {
    // the flags are parsed after this (the scenario's arguments come first), so --game is read here from the raw list
    std::string game_dir = opt.game;
    for (size_t k = 1; k + 1 < args.size(); ++k)
        if (args[k] == "--game") game_dir = args[k + 1];
    const std::string root = game::game_data_root(game_dir);
    if (root.empty()) {
        std::fprintf(stderr, "alamo_game --bench-regen needs --game <corruption dir> or ALAMO_FOC_DATA\n");
        return 2;
    }
    std::vector<std::string> game_args;
    for (const std::string& a : args)
        if (a.find('=') != std::string::npos && a.rfind("--", 0) != 0) game_args.push_back(a);
    GameData data;
    std::string err;
    if (!load_game_data(root, game_args, data, &err)) {
        std::fprintf(stderr, "game data: %s\n", err.c_str());
        return 1;
    }
    jobs::JobSystem js(jobs::JobSystemConfig{opt.workers});
    std::string summary;
    if (!bench_regen_save(data, js, manifest, &regen_save, &summary, &err)) {
        std::fprintf(stderr, "bench-regen: %s\n", err.c_str());
        return 1;
    }
    std::printf("bench-regen: %s\n", summary.c_str());
    scenario_args = {args.empty() ? std::string("alamo_game") : args[0], "--bench-make", manifest, "--bench-save", regen_save};
    return 0;
}

// every flag main()'s argument loop reads, in one table. The loop dispatches through it, and
// `alamo_game --list-flags --json` prints it (schema alamo.game_flags v1, print_flag_list) for the Command Center
// (launcher/src/launch.rs), so a flag added or renamed here reaches the launcher's argument check with no second copy.
// A value flag takes the next argument, whatever it is ("" at the end of the line); an argument with '=' in it is a data
// argument (MODPATH= ...); anything else prints the usage and exits with 2. The benchmark families are read by their
// own parsers before this table, each through its own table (benchmark_flags(), benchmark.hpp; bench_new_flags(),
// benchmark_save.hpp), which --list-flags prints after this one (#148). --list-flags [--json] itself is not listed: it
// is read before anything else.
struct FlagTarget {
    Options& opt;
    std::string& export_in;   // --export-save
    std::string& export_out;  // --out
    bool explicit_frame_policy = false;
    bool explicit_sim_owner = false;
    std::string lua_debug{};      // --lua-debug PORT, --lua-debug-wait PORT
    bool lua_debug_wait = false;
};

struct GameFlag {
    std::string_view name;
    bool value;               // the next argument is its value
    std::string_view one_of;  // the values it accepts, '|'-separated; "" = any
    bool positive;            // the value must be a whole number above 0 (checked after the loop)
    bool (*apply)(FlagTarget& t, const GameFlag& f, const std::string& v);  // false: a value it rejects (usage)
};

// The index of `v` in f.one_of, -1 when it is not one of them.
static int one_of_index(const GameFlag& f, std::string_view v) {
    std::string_view rest = f.one_of;
    for (int i = 0; !rest.empty(); ++i) {
        const size_t bar = rest.find('|');
        if (rest.substr(0, bar) == v) return i;
        rest = bar == std::string_view::npos ? std::string_view() : rest.substr(bar + 1);
    }
    return -1;
}

static uint32_t to_u32(const std::string& v) { return static_cast<uint32_t>(std::strtoul(v.c_str(), nullptr, 10)); }

using FT = FlagTarget;
using GF = GameFlag;
using FV = const std::string&;
static const GameFlag kGameFlags[] = {
    {"--game", true, "", false, [](FT& t, const GF&, FV v) { t.opt.game = v; return true; }},
    {"--width", true, "", true, [](FT& t, const GF&, FV v) { t.opt.width = to_u32(v), t.opt.size_set = true; return true; }},
    {"--height", true, "", true, [](FT& t, const GF&, FV v) { t.opt.height = to_u32(v), t.opt.size_set = true; return true; }},
    {"--hidden", false, "", false, [](FT& t, const GF&, FV) { t.opt.hidden = true; return true; }},
    {"--fleet-groups", false, "", false, [](FT& t, const GF&, FV) { t.opt.fleet_groups = true; return true; }},  // [port] off by default
    {"--audio", true, "device|null|off", false,
     [](FT& t, const GF& f, FV v) {
         constexpr AudioBackendKind kKinds[] = {AudioBackendKind::Device, AudioBackendKind::Null, AudioBackendKind::Off};
         const int i = one_of_index(f, v);
         if (i < 0) return false;
         t.opt.audio = kKinds[i];
         return true;
     }},
    {"--log", true, "", false, [](FT&, const GF&, FV v) { return log::set_file_levels(v); }},
    {"--log-flush", false, "", false, [](FT&, const GF&, FV) { log::flush_each_line(); return true; }},
    {"--seed", true, "", false, [](FT& t, const GF&, FV v) { t.opt.seed = to_u32(v); t.opt.seed_given = true; return true; }},
    {"--workers", true, "", false,
     [](FT& t, const GF&, FV v) { t.opt.workers = static_cast<int32_t>(std::strtol(v.c_str(), nullptr, 10)); return true; }},
    {"--priority", true, "above|normal", false,
     [](FT& t, const GF& f, FV v) {
         const int i = one_of_index(f, v);
         if (i < 0) return false;
         t.opt.priority = i == 0 ? 1 : 0;  // above, normal
         return true;
     }},
    {"--frames", true, "", false, [](FT& t, const GF&, FV v) { t.opt.frames = std::atol(v.c_str()); return true; }},
    {"--battle-max-frames", true, "", false, [](FT& t, const GF&, FV v) { t.opt.battle_max_frames = to_u32(v); return true; }},
    {"--cache-dir", true, "", false, [](FT& t, const GF&, FV v) { t.opt.cache_dir = v; return true; }},
    {"--png-dir", true, "", false, [](FT& t, const GF&, FV v) { t.opt.png_dir = v; return true; }},
    // Checked after the loop (one_of_index on this row), so an --export-save run never looks at it.
    {"--smoke", true, "skirmish|campaign|land|saveload|dedicated", false, [](FT& t, const GF&, FV v) {
         t.opt.smoke = v;
         if (v == "dedicated") t.opt.sim_thread = "dedicated";  // #2046: the App on the dedicated sim thread
         return true;
     }},
    {"--no-smoke-replay", false, "", false, [](FT& t, const GF&, FV) { t.opt.no_smoke_replay = true; return true; }},
    {"--movie", true, "", false, [](FT& t, const GF&, FV v) { t.opt.movies.push_back(v); return true; }},
    {"--no-intro", false, "", false, [](FT& t, const GF&, FV) { t.opt.intro = false; return true; }},
    {"--attract", false, "", false, [](FT& t, const GF&, FV) { t.opt.attract = true; return true; }},
    {"--vsync", false, "", false, [](FT& t, const GF&, FV) { t.opt.mode = rhi::PresentMode::Fifo, t.opt.mode_set = true; return true; }},
    {"--mailbox", false, "", false,
     [](FT& t, const GF&, FV) { t.opt.mode = rhi::PresentMode::Mailbox, t.opt.mode_set = true; return true; }},
    {"--immediate", false, "", false,
     [](FT& t, const GF&, FV) { t.opt.mode = rhi::PresentMode::Immediate, t.opt.mode_set = true; return true; }},
    {"--frame-cap", true, "", false,  // a number, or "display"
     [](FT& t, const GF&, FV v) {
         t.opt.frame_cap = v == "display" ? ui::kFrameCapDisplay : std::max(0, std::atoi(v.c_str()));
         t.opt.frame_cap_set = true;
         return true;
     }},
    {"--video-options", true, "", false, [](FT& t, const GF&, FV v) { t.opt.video_options = v; return true; }},
    {"--saves-dir", true, "", false, [](FT& t, const GF&, FV v) { t.opt.saves_dir = v; return true; }},
    {"--developer", false, "", false, [](FT& t, const GF&, FV) { t.opt.developer = true; return true; }},
    // The launcher's flag document is common to all builds. Packages reject these options below.
    {"--env", true, "", false, [](FT& t, const GF&, FV v) { t.opt.environment = v; return !v.empty(); }},
    {"--ab-script", true, "", false, [](FT& t, const GF&, FV v) { t.opt.ab_script = v; return !v.empty(); }},
    {"--ab-control-port", true, "", false, [](FT& t, const GF&, FV v) {
         uint16_t port{};
         const auto [end, ec] = std::from_chars(v.data(), v.data() + v.size(), port);
         if (ec != std::errc{} || end != v.data() + v.size()) return false;
         t.opt.ab_control_port = port;
         return true;
     }},
    {"--load", true, "", false, [](FT& t, const GF&, FV v) { t.opt.replay_save = v; return !v.empty(); }},
    {"--replay", true, "", false, [](FT& t, const GF&, FV v) { t.opt.replay = v; return !v.empty(); }},
    {"--visual-log", true, "", false, [](FT& t, const GF&, FV v) { t.opt.visual_log = v; return !v.empty(); }},
    {"--lua-debug", true, "", false, [](FT& t, const GF&, FV v) { t.lua_debug = v, t.lua_debug_wait = false; return !v.empty(); }},
    {"--lua-debug-wait", true, "", false, [](FT& t, const GF&, FV v) { t.lua_debug = v, t.lua_debug_wait = true; return !v.empty(); }},
    {"--console-command", true, "", false, [](FT& t, const GF&, FV v) { t.opt.console_commands.push_back(v); return !v.empty(); }},
    {"--frame-overlay", false, "", false, [](FT& t, const GF&, FV) { t.opt.frame_overlay = true; return true; }},
    {"--profile", false, "", false, [](FT& t, const GF&, FV) { t.opt.profile = true; return true; }},
    {"--profile-out", true, "", false, [](FT& t, const GF&, FV v) { t.opt.profile = true, t.opt.profile_out = v; return true; }},
    {"--profile-budget", true, "", false, [](FT& t, const GF&, FV v) { t.opt.profile_budget = std::strtod(v.c_str(), nullptr); return true; }},
    {"--profile-trace", true, "", false, [](FT& t, const GF&, FV v) { t.opt.profile = true, t.opt.profile_trace = v; return true; }},
    {"--crc-every", true, "", false, [](FT& t, const GF&, FV v) { t.opt.crc_every = static_cast<uint32_t>(std::strtoul(v.c_str(), nullptr, 10)); return true; }},
    // bm2 / bm3: read before the loop (load_bench_scenario_arg, bench_regen_prepare); the loop only skips the value.
    {"--bench-scenario", true, "", false, [](FT&, const GF&, FV) { return true; }},
    {"--bench-make", true, "", false, [](FT&, const GF&, FV) { return true; }},
    {"--bench-regen", true, "", false, [](FT&, const GF&, FV) { return true; }},
    {"--bench-frame-policy", true, "shared|serial|isolated", false,
     [](FT& t, const GF& f, FV v) { t.opt.frame_policy = v; t.explicit_frame_policy = true; return one_of_index(f, v) >= 0; }},
    {"--bench-reservations", true, "2|3", false,
     [](FT& t, const GF& f, FV v) { t.opt.reservations = to_u32(v); return one_of_index(f, v) >= 0; }},
    {"--bench-stream-trace", false, "", false, [](FT& t, const GF&, FV) { t.opt.stream_trace = true; return true; }},
    {"--bench-reduced", false, "", false, [](FT& t, const GF&, FV) { t.opt.bench_reduced = true; return true; }},
    {"--bench-sim-owner", true, "inline|dedicated", false,
     [](FT& t, const GF& f, FV v) { t.opt.sim_owner = v; t.explicit_sim_owner = true; return one_of_index(f, v) >= 0; }},
    {"--bench-hold-tick", true, "", true, [](FT& t, const GF&, FV v) { t.opt.bench_hold_tick = to_u32(v); return t.opt.bench_hold_tick > 0; }},
    {"--bench-hold-ms", true, "", true, [](FT& t, const GF&, FV v) { t.opt.bench_hold_ms = to_u32(v); return t.opt.bench_hold_ms > 0; }},
    {"--ai-lane", false, "", false, [](FT& t, const GF&, FV) { t.opt.ai_lane = true; return true; }},
    {"--bench-event-log", true, "", false, [](FT& t, const GF&, FV v) { t.opt.bench_ctrl.event_log = v; return !v.empty(); }},
    {"--bench-present-delay-ms", true, "", true, [](FT& t, const GF&, FV v) { t.opt.bench_ctrl.present_delay_ms = to_u32(v); return t.opt.bench_ctrl.present_delay_ms > 0; }},
    {"--bench-hold-present-tick", true, "", true, [](FT& t, const GF&, FV v) { t.opt.bench_ctrl.hold_present_tick = to_u32(v); return t.opt.bench_ctrl.hold_present_tick > 0; }},
    {"--bench-hold-present-ms", true, "", true, [](FT& t, const GF&, FV v) { t.opt.bench_ctrl.hold_present_ms = to_u32(v); return t.opt.bench_ctrl.hold_present_ms > 0; }},
    {"--bench-probe-local-click", true, "", true, [](FT& t, const GF&, FV v) { t.opt.bench_ctrl.probe_local_click = to_u32(v); return t.opt.bench_ctrl.probe_local_click > 0; }},
    {"--sim-thread", true, "dedicated|inline", false,
     [](FT& t, const GF& f, FV v) { t.opt.sim_thread = v; return one_of_index(f, v) >= 0; }},
    {"--present-latency-out", true, "", false, [](FT& t, const GF&, FV v) { t.opt.present_latency_out = v; return !v.empty(); }},
    {"--inject-device-lost", true, "", true, [](FT& t, const GF&, FV v) { t.opt.inject_device_lost = to_u32(v); return t.opt.inject_device_lost > 0; }},  // #1961 test hook
    {"--hang-gpu", true, "", true, [](FT& t, const GF&, FV v) { t.opt.hang_gpu = to_u32(v); return t.opt.hang_gpu > 0; }},  // #1962 by hand only: resets the driver
    {"--bench-scenes", true, "", false, [](FT& t, const GF&, FV v) { t.opt.bench_scenes = v; return true; }},  // #160 the menu's scenes folder
    {"--export-save", true, "", false, [](FT& t, const GF&, FV v) { t.export_in = v; return true; }},  // launcher support (save_export.hpp)
    {"--out", true, "", false, [](FT& t, const GF&, FV v) { t.export_out = v; return true; }},
};

static const GameFlag* find_game_flag(std::string_view name) {
    for (const GameFlag& f : kGameFlags)
        if (f.name == name) return &f;
    return nullptr;
}

// --list-flags [--json]: kGameFlags, then the benchmark flags (benchmark_flags(), bench_new_flags()), as
// alamo.game_flags v1 (keys in this order; a key is never removed or changed in meaning without raising the version):
//   { "schema": "alamo.game_flags", "version": 1,
//     "flags": [ { "flag": "--audio", "value": true, "one_of": ["device", "null", "off"], "positive": false }, ... ] }
// value: the next argument is the flag's value; one_of: the values it accepts ([] = any); positive: a whole number above
// 0. Without --json, one flag per line. Names and values are plain ASCII with no quote or backslash: no escaping.
static int print_flag_list(bool json) {
    std::vector<BenchFlag> rows;  // the listed rows: (name, value, one_of, positive)
    for (const GameFlag& f : kGameFlags) rows.push_back(BenchFlag{f.name, f.value, f.one_of, f.positive});
    for (const BenchFlag& f : benchmark_flags()) rows.push_back(f);
    for (const BenchFlag& f : bench_new_flags()) rows.push_back(f);
    if (!json) {
        for (const BenchFlag& f : rows)
            std::printf("%.*s%s%.*s\n", static_cast<int>(f.name.size()), f.name.data(), f.value ? " VALUE " : "",
                        static_cast<int>(f.one_of.size()), f.one_of.data());
        return 0;
    }
    std::string s = "{\n  \"schema\": \"alamo.game_flags\",\n  \"version\": 1,\n  \"flags\": [";
    bool first = true;
    for (const BenchFlag& f : rows) {
        s += first ? "\n    {" : ",\n    {";
        first = false;
        s += "\"flag\": \"" + std::string(f.name) + "\", \"value\": " + (f.value ? "true" : "false") + ", \"one_of\": [";
        std::string_view rest = f.one_of;
        for (bool first_value = true; !rest.empty(); first_value = false) {
            const size_t bar = rest.find('|');
            s += (first_value ? "\"" : ", \"") + std::string(rest.substr(0, bar)) + "\"";
            rest = bar == std::string_view::npos ? std::string_view() : rest.substr(bar + 1);
        }
        s += std::string("], \"positive\": ") + (f.positive ? "true" : "false") + "}";
    }
    s += "\n  ]\n}\n";
    std::fputs(s.c_str(), stdout);
    return 0;
}

static void option_error(const std::string& message) {
    std::fprintf(stderr, "%s\n", message.c_str());
}

int main(int argc, char** argv) {
    // `alamo_game --list-flags [--json]`, the first argument only (elsewhere it could be another flag's value),
    // before anything that could print.
    if (argc > 1 && std::string_view(argv[1]) == "--list-flags")
        return print_flag_list(argc > 2 && std::string_view(argv[2]) == "--json");
    if (argc > 1 && std::string_view(argv[1]) == "--list-video-options") {
        std::fputs(video_options_json().c_str(), stdout);
        return 0;
    }
    {  // [port] crash minidumps (%LOCALAPPDATA%\alamo\crashes; ALAMO_CRASHDUMP=0 turns them off, ALAMO_CRASH_TEST=<kind> checks them)
        alamo::crash::Options crash_opt;
        crash_opt.app_name = "alamo_game";
        alamo::crash::install(crash_opt);
    }
    log::FileSession log_file;
    log::set_min_level(log::Level::Warn);
    log::infof("game", "starting alamo_game");
    alamo::crash::crash_if_requested();
    alamo::vfs::install_steam_workshop_lookup();  // STEAMMOD= from the Steam library folders
    enable_dpi_awareness();  // before any window: sizes and the video modes in physical pixels
    Options opt;
    // #137 [port]: the arguments as UTF-8 from the wide command line (host_text.hpp), so a path outside the ANSI code page
    // (--game, --saves-dir, --video-options, MODPATH= ...) arrives whole; every path string below is UTF-8.
    const std::vector<std::string> args = game::utf8_args(argc, argv);
    const int nargs = static_cast<int>(args.size());
    opt.argv.assign(args.begin() + (nargs > 0 ? 1 : 0), args.end());
    std::string regen_save;  // --bench-regen S: the save made again from the scenario's make line (deleted at the end)
    {  // --bench-scenario / --bench-make FILE first; the flags below override what the file sets
        std::string serr;
        std::vector<std::string> scenario_args = args;
        for (size_t k = 1; k + 1 < args.size(); ++k)
            if (args[k] == "--bench-regen") {  // made as `--bench-make S --bench-save <the remade save>`
                if (const int rc = bench_regen_prepare(opt, args, args[k + 1], regen_save, scenario_args); rc != 0) return rc;
                break;
            }
        if (load_bench_scenario_arg(scenario_args, opt.bench, &serr) < 0) {
            option_error("benchmark: " + serr);
            remove_host_file(regen_save);
            return 2;
        }
        if (!regen_save.empty()) opt.bench.save = regen_save;
    }
    std::string export_in, export_out;  // --export-save / --out (save_export.hpp)
    FlagTarget target{opt, export_in, export_out};
    for (int i = 1; i < nargs; ++i) {
        {  // BM2a: the benchmark flags (benchmark.hpp)
            size_t bi = static_cast<size_t>(i);
            std::string berr;
            const int br = parse_benchmark_arg(args, bi, opt.bench, &berr);
            if (br < 0) {
                option_error(berr);
                return usage();
            }
            if (br > 0) {
                i = static_cast<int>(bi);
                continue;
            }
        }
        {  // --bench-new-save / --bench-maps and their options (benchmark_save.hpp)
            size_t bi = static_cast<size_t>(i);
            std::string berr;
            const int br = parse_bench_new_arg(args, bi, opt.bench_new, &berr);
            if (br < 0) {
                option_error(berr);
                return usage();
            }
            if (br > 0) {
                i = static_cast<int>(bi);
                continue;
            }
        }
        const std::string a = args[static_cast<size_t>(i)];
        if (const GameFlag* f = find_game_flag(a)) {  // kGameFlags
            const std::string v = f->value && i + 1 < nargs ? args[static_cast<size_t>(++i)] : std::string();
            if (!f->apply(target, *f, v)) return usage();
        } else if (a.find('=') != std::string::npos) {
            opt.game_args.push_back(a);
        } else {
            return usage();
        }
    }
    if (opt.ab_control_port || !opt.ab_script.empty() || !opt.environment.empty()) {
#ifdef ALAMO_DEV_TOOLS
        if (!opt.developer && (opt.ab_control_port || !opt.environment.empty())) {
            option_error("--ab-control-port and --env require --developer");
            return 2;
        }
        if (!opt.environment.empty() && !opt.visual_log.empty()) {
            option_error("--env cannot modify a --visual-log replay");
            return 2;
        }
        if (opt.ab_control_port && opt.png_dir.empty()) opt.png_dir = "build/ab/live";
        if ((opt.ab_control_port || !opt.ab_script.empty()) &&
            (opt.png_dir.empty() || (opt.ab_control_port && !opt.ab_script.empty()) || !opt.smoke.empty() ||
             opt.bench.active() || opt.bench_new.active() || !opt.visual_log.empty() || !export_in.empty())) {
            option_error("Use --ab-control-port or --ab-script with --png-dir in a standalone session");
            return 2;
        }
        if (!opt.ab_script.empty()) {
            opt.seed_given = true;
            opt.intro = opt.attract = false;
        }
#else
        option_error("--env, --ab-control-port and --ab-script require a development build");
        return 2;
#endif
    }
    if (!opt.developer && !opt.console_commands.empty()) {
        option_error("--console-command requires --developer");
        return 2;
    }
    if (!opt.replay_save.empty() || !opt.replay.empty() || !opt.visual_log.empty()) {
#ifdef ALAMO_DEV_TOOLS
        if (!opt.developer || opt.replay_save.empty() || opt.replay.empty() || opt.visual_log.empty() ||
            !opt.smoke.empty() || opt.bench.active() || opt.bench_new.active() || !export_in.empty() || opt.sim_thread != "inline") {
            option_error("Use --developer --load SAVE --replay STREAM --visual-log LOG in a standalone inline session");
            return 2;
        }
        if (!opt.png_dir.empty() && opt.frames <= 0) {
            option_error("A visual log screenshot needs --frames N and --png-dir DIR");
            return 2;
        }
#else
        option_error("The visual log viewer requires a development build");
        return 2;
#endif
    }
#ifndef ALAMO_DEV_TOOLS
    if (!target.lua_debug.empty()) {
        option_error("The Lua debugger requires a development build");
        return 2;
    }
#endif
    if (!target.lua_debug.empty() && (!export_in.empty() || opt.bench_new.active())) {
        option_error("The Lua debugger cannot be combined with a save export or a new benchmark save");
        return 2;
    }
    if (!export_in.empty()) return export_save_main(opt, export_in, export_out);
    if (opt.bench_new.active()) return bench_new_main(opt);  // no window, no renderer
    if (opt.width == 0 || opt.height == 0) return usage();
    if (!opt.smoke.empty() && one_of_index(*find_game_flag("--smoke"), opt.smoke) < 0) return usage();
    if (opt.sim_thread == "dedicated" && opt.bench.mode == BenchMode::FixedFrames) {
        option_error("sim_thread: --sim-thread dedicated cannot be combined with --benchmark fixed");
        return usage();
    }
    if (opt.sim_thread == "dedicated" && opt.bench.scenario_data && opt.bench.scenario_data->is_live_battle() &&
        opt.bench.mode == BenchMode::RealTime && !opt.bench.make) {
        if (!target.explicit_frame_policy && opt.frame_policy == "shared") opt.frame_policy = "serial";
        if (!target.explicit_sim_owner && opt.sim_owner == "inline") opt.sim_owner = "dedicated";
    }
    const bool bench_test_controls =
        !opt.bench_ctrl.event_log.empty() || opt.bench_ctrl.present_delay_ms > 0 ||
        opt.bench_ctrl.hold_present_tick > 0 || opt.bench_ctrl.hold_present_ms > 0 ||
        opt.bench_ctrl.probe_local_click > 0;
    if ((opt.frame_policy != "shared" || opt.stream_trace || opt.reservations != 2 || opt.bench_reduced ||
         opt.sim_owner != "inline" || opt.bench_hold_tick > 0 || opt.bench_hold_ms > 0 || bench_test_controls) &&
        !(opt.bench.scenario_data && opt.bench.scenario_data->is_live_battle()))
        return usage();
    if ((opt.bench_ctrl.present_delay_ms > 0 || opt.bench_ctrl.hold_present_tick > 0 ||
         opt.bench_ctrl.hold_present_ms > 0 || opt.bench_ctrl.probe_local_click > 0) &&
        opt.bench.mode != BenchMode::RealTime) {
        option_error("benchmark: presentation hold/delay/click-probe flags require --benchmark realtime");
        return usage();
    }
    if (opt.bench_ctrl.hold_present_tick > 0 && opt.bench_ctrl.hold_present_ms == 0)
        opt.bench_ctrl.hold_present_ms = 250;
    if ((opt.bench_hold_tick > 0 || opt.bench_hold_ms > 0) && opt.sim_owner != "dedicated") {
        option_error("benchmark: --bench-hold-tick and --bench-hold-ms require --bench-sim-owner dedicated");
        return usage();
    }
    if (opt.sim_owner == "dedicated") {
        if (opt.bench.mode != BenchMode::RealTime || opt.frame_policy == "shared" || opt.bench.make) {
            option_error("benchmark: --bench-sim-owner dedicated requires --benchmark realtime --bench-frame-policy serial|isolated and no --bench-make");
            return usage();
        }
        if (opt.bench_hold_tick > 0 && opt.bench_hold_ms == 0) opt.bench_hold_ms = 250;
    }
    if (opt.bench.active()) {  // BM2a: no smoke script, intro, attract demo or frame-time overlay in a benchmark run
        if (const std::string why = check_benchmark_options(opt.bench); !why.empty() || !opt.smoke.empty()) {
            option_error("benchmark: " + (why.empty() ? "--benchmark and --smoke do not mix" : why));
            return usage();
        }
        if (const std::string why = check_bench_scenario(opt.bench); !why.empty()) {  // bm2
            option_error("benchmark: " + why);
            return 2;
        }
        opt.intro = opt.attract = opt.frame_overlay = false;
        opt.movies.clear();
    }
    if (opt.movies.empty() && opt.intro) opt.movies = {"Logo1", "Logo2"};  // Movies.xml names (MAIN_LOOP 5.1 step 13): LucasArtsLogo.bik, PetroglyphLogo.bik
    if (!opt.smoke.empty()) {
        if (game::game_data_root(opt.game).empty()) {
            std::printf("alamo_game smoke %s: ALAMO_FOC_DATA / --game not set: skipped\n", opt.smoke.c_str());
            return 0;
        }
        // Smoke battles end on the time limit; the skirmish battles get longer for their forces to meet and fight (the
        // space fleets start ~5000 units apart).
        if (opt.battle_max_frames == 27000) opt.battle_max_frames = opt.smoke == "campaign" ? 900u : 4800u;
    }
    // SIMP sp2 (design 4.5): the live game hashes the sim on checkpoint ticks only (every 64, the goldens' cadence; the
    // newest ~4096 records kept), on save and on demand; a benchmark with a scenario at its fingerprint's cadence (its
    // compare needs those ticks). Every tick for smoke runs, --bench-make and --bench-crc-out (full logs asked for).
    if ((opt.smoke.empty() || opt.smoke == "dedicated") && !opt.bench.make && opt.bench.crc_out.empty()) {
        const sim::bench::Scenario* sc = opt.bench.scenario_data.get();
        if (sc) alamo::sim::SimHost::set_default_crc_cadence(sc->fingerprint_every);
        else if (opt.bench.mode != BenchMode::Off) alamo::sim::SimHost::set_default_crc_cadence(kGameCrcCheckpoint);
        else alamo::sim::SimHost::set_default_crc_cadence(kGameCrcCheckpoint, kGameCrcRing);
    }
    if (opt.crc_every > 0) alamo::sim::SimHost::set_default_crc_cadence(opt.crc_every);
    // Enable high-throughput deterministic simulation modes by default for live play (non-smoke, non-benchmark):
    // 2D static/threat navgrid + ORCA space steering, parallel hardpoint combat with per-unit counter RNG, and
    // deterministic FreeStore/plan AI amortization. Only live_space recipes opt in among benchmarks.
    // App::init gives them to every session through its GameData (#1515).
    opt.live_play_modes = opt.visual_log.empty() && opt.smoke.empty() &&
                          (!opt.bench.active() || (opt.bench.scenario_data && opt.bench.scenario_data->is_live_battle()));
    const bool above = opt.priority >= 0 ? opt.priority == 1 : opt.smoke.empty();
    set_process_priority(above);
    // SIMP sp1 (design 4.1): no power throttling of the process; the sim thread (this one) one priority step up with the
    // above-normal process. Wall clock only.
    (void)alamo::jobs::disable_power_throttling();
    if (above) (void)alamo::jobs::raise_current_thread_priority();
#ifdef ALAMO_DEV_TOOLS
    std::unique_ptr<lua::DebugServer> debugger;  // outlives the App and its scripts
    if (!target.lua_debug.empty()) {
        debugger = lua::DebugServer::open(target.lua_debug, target.lua_debug_wait);
        if (!debugger) {
            remove_host_file(regen_save);
            return 2;
        }
        // The mod picker starts the game again while this process still holds the port.
        const auto is_debug_flag = [](const std::string& a) { return a == "--lua-debug" || a == "--lua-debug-wait"; };
        for (auto at = opt.argv.begin(); (at = std::find_if(at, opt.argv.end(), is_debug_flag)) != opt.argv.end();)
            at = opt.argv.erase(at, at + std::min<ptrdiff_t>(2, opt.argv.end() - at));  // the flag and its port
    }
#endif
    alamo::render::StreamTrace trace;
    if (opt.bench.scenario_data && opt.bench.scenario_data->is_live_battle()) trace.start(opt.stream_trace);
    const int rc = App(std::move(opt)).run();
    trace.finish();
    remove_host_file(regen_save);  // --bench-regen's temporary save
    return rc;
}
