// alamo_game (P host), the App class and the helpers its sources share. game_main.cpp has init / run / main; the other
// app_*.cpp files hold the App methods by section: session flow, input, screens, HUD frames, render + frame, script.
#pragma once
#include <algorithm>
#include <array>
#include <chrono>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "alamo/core/ascii.hpp"  // ascii_iequals / ascii_upper: exact ASCII, slash-exact
#include "alamo/core/log.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/game/presentation_driver.hpp"
#include "alamo/game/battle_cam.hpp"
#include "alamo/game/galactic_feedback.hpp"
#include "alamo/game/battle_fx.hpp"
#include "alamo/game/battle_summary.hpp"
#include "alamo/game/bench_menu.hpp"  // #160 the benchmark screen
#include "alamo/game/benchmark.hpp"
#include "alamo/game/benchmark_save.hpp"
#include "alamo/game/host_text.hpp"  // #137: UTF-8 host paths
#include "alamo/game/benchmark_scenario.hpp"
#include "alamo/game/advisor_playback.hpp"
#include "alamo/game/game_audio_host.hpp"
#include "alamo/game/game_controls.hpp"
#include "alamo/game/game_input.hpp"
#include "alamo/game/game_data.hpp"
#include "alamo/game/game_session.hpp"
#include "alamo/game/presentation_lifetime.hpp"
#include "alamo/game/hud_feeds.hpp"
#include "alamo/game/battle_transition.hpp"
#include "alamo/game/menu_state.hpp"
#include "alamo/game/mod_picker_state.hpp"
#include "alamo/game/pick_mode.hpp"
#include "alamo/game/tactical_targeting.hpp"
#include "alamo/game/battle_input.hpp"
#include "alamo/game/planet_map.hpp"
#include "alamo/game/recovery_save.hpp"
#include "alamo/game/galactic_admission.hpp"
#include "alamo/game/galactic_hud_feed.hpp"
#include "alamo/game/radar_feed.hpp"
#include "alamo/game/save_games.hpp"
#include "alamo/game/sim_gate.hpp"
#include "alamo/game/story_overlay.hpp"
#include "alamo/game/story_present.hpp"
#include "alamo/game/story_playback.hpp"
#include "alamo/game/story_ui.hpp"
#include "alamo/game/tactical_hud_feed.hpp"
#include "alamo/game/hud_actions.hpp"
#include "alamo/game/world_pick.hpp"
#include "alamo/jobs/crc_recorder.hpp"
#include "alamo/data/game_database.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/galactic_rules.hpp"
#include "alamo/render/galactic/galactic_view_options.hpp"
#include "alamo/sim/sim_host.hpp"
#include "alamo/render/png.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/game/app_probe.hpp"
#include "alamo/game/screen_flow.hpp"
#include "alamo/data/xml.hpp"
#include "alamo/galactic/victory.hpp"     // Int-verify: campaign end
#include "alamo/sim/campaign_battles.hpp"  // Int-final: corruption command
#include "alamo/ui/gui_info_screens.hpp"
#include "alamo/ui/gui_screens.hpp"
#include "alamo/ui/hotkeys.hpp"
#include "alamo/ui/hud_input.hpp"
#include "alamo/ui/hud_markers.hpp"
#include "alamo/ui/hud_panels.hpp"
#include "alamo/ui/hud_radar.hpp"
#include "alamo/ui/hud_sim_bridge.hpp"
#ifdef ALAMO_UI_HAVE_LUA
#include "alamo/ui/gui_script_lua.hpp"
#endif
#ifdef ALAMO_UI_HAVE_ABILITIES
#include "alamo/ui/hud_abilities.hpp"
#endif
#include "alamo/ui/mouse_cursor.hpp"
#include "alamo/ui/orders.hpp"
#include "alamo/ui/render_bridge.hpp"
#include "alamo/ui/rename_prompt.hpp"
#include "alamo/ui/targeting.hpp"
#include "alamo/ui/window_input.hpp"
#include "frame_overlay.hpp"
#include "motion_clock.hpp"
#include "game_display.hpp"
#include "alamo/ui/movie_caption.hpp"
#include "alamo/game/game_info.hpp"
#include "battle_overlays.hpp"
#include "game_render.hpp"
#include "game_ui.hpp"
#include "game_movies.hpp"
#ifdef ALAMO_SIM_HAVE_STORY
#include "alamo/lua/presentation.hpp"
#include "alamo/lua/story_model.hpp"
#include "alamo/sim/story_session.hpp"
#endif

namespace alamo_game_app {


using namespace alamo;
using namespace alamo::game;
using Clock = std::chrono::steady_clock;

// #2064: a Clock time as profile::now_ns() counts it (both steady_clock): the dedicated owner's battle pacing origin is
// the App's t0_, the clock its campaign poll times (ms_since(t0_)) come from, so GameSession's pacing sees one clock.
inline int64_t clock_ns(Clock::time_point t) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(t.time_since_epoch()).count();
}
inline double ms_since(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }
inline uint64_t final_crc(const CrcLog& log) { return log.records.empty() ? 0 : log.records.back().combined; }


// WM_CHAR text for GUI edit boxes: rhi::Window::take_text (printable characters only; Backspace / Enter / Tab / Esc reach
// the GUI as key presses).
inline std::u32string printable(std::u32string s) {
    std::u32string out;
    for (const char32_t c : s)
        if (c >= 0x20 && c != 0x7F) out.push_back(c);
    return out;
}
struct Options {
    std::string game, cache_dir, png_dir, smoke;
    std::vector<std::string> game_args;
    std::vector<std::string> argv;  // argv[1..] as given (the mod picker relaunches with these, its mod args replaced)
    std::vector<std::string> movies;  // --movie NAME: Bink movies played before the main menu (Esc / click skips)
    bool intro = true;                // default movies: the LucasArts / Petroglyph logos (--no-intro: none)
    bool attract = false;             // --attract: start the main-menu attract demo at once (OI host)
    uint32_t width = 1280, height = 720;
    bool hidden = false;
    AudioBackendKind audio = AudioBackendKind::Device;
    uint32_t seed = 1;
    bool seed_given = false;  // --seed: every new game uses `seed` (else each draws its own: gal1 t05)
    int32_t workers = -1;
    std::string frame_policy = "shared";  // live_space only
    bool bench_reduced = false;         // #1910 (11a): omit HUD draw & audio, retain HUD copy
    std::string sim_owner = "inline";   // #1910 (11a): inline|dedicated
    uint64_t bench_hold_tick = 0;       // #1910 (11a): hold before 1-based tick N
    uint32_t bench_hold_ms = 0;         // #1910 (11a): hold duration in ms
    bool ai_lane = false;               // #1924: enable async tactical AI lane
    std::string sim_thread = "inline";  // #1933: dedicated|inline (opt-in live simulation thread)
    std::string present_latency_out;    // #1933: CSV path for VK_KHR_present_wait2 display latency telemetry
    uint32_t inject_device_lost = 0;    // #1961: --inject-device-lost N, the GPU device is lost at frame N (0: never)
    uint32_t hang_gpu = 0;              // #1962: --hang-gpu N, frame N's HUD pass never ends: a real driver reset (0: never)
    struct BenchReplayControls {
        std::string event_log;          // --bench-event-log FILE
        uint32_t present_delay_ms = 0;  // --bench-present-delay-ms N
        uint64_t hold_present_tick = 0; // --bench-hold-present-tick T
        uint32_t hold_present_ms = 0;   // --bench-hold-present-ms M
        uint64_t probe_local_click = 0; // --bench-probe-local-click T
    } bench_ctrl;
    bool stream_trace = false;
    uint32_t reservations = 2;
    // --priority above|normal: process priority class (game_display.hpp set_process_priority). Unset: above, except
    // --smoke runs (tests that share the machine with builds stay at normal).
    int8_t priority = -1;  // -1 default, 0 normal, 1 above
    long frames = -1;
    uint32_t battle_max_frames = 27000;
    // #1498 / #1515: live play and live_space recipes use space steering, parallel combat and AI amortization for
    // every session (GameData::battle_settings, the tactical AI setup's amortize_ai)
    bool live_play_modes = false;
    bool fleet_groups = false;  // [port] --fleet-groups: fleet groups in tactical battles (docs/DECISIONS.md "Fleet groups")
    rhi::PresentMode mode = rhi::PresentMode::Fifo;
    int32_t frame_cap = 0;  // --frame-cap N|display (0 none, -1 = ui::kFrameCapDisplay, the display's refresh rate)
    bool mode_set = false, frame_cap_set = false;  // --vsync / --mailbox / --immediate / --frame-cap given: they win over the video options file
    // [port] --video-options FILE: the video options file to read (live play reads and writes the default one,
    // game_display.hpp default_video_profile_path; smoke / hidden runs read only this one and write none).
    std::string video_options;
    // N1 / t09: --saves-dir DIR = where the Save / Load dialogs keep saves (default: %LOCALAPPDATA%\alamo\Saves; smoke
    // runs: <png-dir>\saves).
    std::string saves_dir;
    // --frame-overlay (F11 toggles it, Ctrl+F11 moves it, Shift+F11 starts/stops a live capture); --profile [--profile-out FILE]
    // [--profile-trace FILE] [--profile-budget MS]: tick profiler + per-mode frame/GPU report and Perfetto trace (frame_overlay.hpp).
    bool frame_overlay = false, profile = false;
    std::string profile_out;
    std::string profile_trace;
    double profile_budget = 1000.0 / 30.0;
    uint32_t crc_every = 0;  // --crc-every N: hash the sim every N ticks (0 = the mode's default; smoke: every tick)
    // BM2a: --benchmark realtime|fixed and the --bench-* flags (benchmark.hpp; app_benchmark.cpp). size_set: --width /
    // --height given (they win over the preset's window size).
    BenchmarkOptions bench;
    std::string bench_scenes;  // #160 --bench-scenes DIR: the benchmark screen's scenes folder ("" = <exe>/../bench_scenarios)
    BenchNewSave bench_new;  // --bench-new-save / --bench-maps (a render-free mode that never opens a window)
    bool size_set = false;
};

inline int usage() {
    std::fprintf(stderr,
                 "usage: alamo_game [--game DIR] [--width W] [--height H] [--hidden] [--audio device|null|off] [--seed S]\n"
                 "                  [--workers N] [--priority above|normal] [--frames N] [--battle-max-frames N] [--cache-dir DIR] [--vsync|--mailbox|--immediate]\n"
                 "                  [--frame-cap N|display] [--video-options FILE] [--saves-dir DIR] [--bench-scenes DIR]\n"
                 "                  [--movie NAME]... [--no-intro] [--attract] [--smoke skirmish|land|campaign|saveload --png-dir DIR] [MODPATH=..]\n"
                 "                  [--frame-overlay] [--profile] [--profile-out FILE] [--profile-trace FILE] [--profile-budget MS] [FALLBACKPATH=..]\n"
                 "                  [--sim-thread dedicated|inline] [--present-latency-out FILE] [--inject-device-lost FRAME] [--hang-gpu FRAME]\n"
                 "       alamo_game --benchmark realtime|fixed --bench-save FILE [--bench-preset NAME] [--bench-ticks N]\n"
                 "                  [--bench-frames-per-tick K] [--bench-settle N] [--bench-max-unsettled N] [--bench-report FILE]\n"
                 "                  [--bench-crc-out FILE] [--bench-png-dir DIR --bench-png-every N] [--bench-no-verify]\n"
                 "                  presets: bm-low, bm-medium, bm-high (default), bm-ultra, bm-smoke\n"
                 "       alamo_game --bench-scenario S.abench [--bench-* flags]     a BM1/BM2 scenario (host game); flags win over the file\n"
                 "       alamo_game --bench-make S.abench --bench-save FILE [...]   run from the save, then write the scenario S\n"
                 "       alamo_game --export-save SAVE.alsv --out FILE.json [--game DIR] [MODPATH=..]   (a save as JSON, no window)\n"
                 "       game data: --game DIR or ALAMO_FOC_DATA (the corruption folder)\n");
    return 2;
}

constexpr uint16_t kVkF11 = 0x7A;  // frame-time overlay toggle (not in the default hotkey table)

// #154: the only public members are the constructor and run(). The smoke script reaches the running game through the
// AppProbe base (app_probe.hpp); the overrides below are private, called through AppProbe&.
// The save dialog's failure lines (app_screens.cpp, app_dedicated.cpp).
inline constexpr std::u32string_view kSaveFailed = U"Failed to save game. Check available disk space.";
inline constexpr std::u32string_view kCannotSave = U"The game cannot be saved now";  // [port-text: no retail key]

class App final : public AppProbe, private BattleTransition::View, private BattleTransition::Dolly {
public:
    explicit App(Options o) : opt_(std::move(o)) {}
    int run();

private:
    Options opt_;
    GameData data_;
    std::unique_ptr<jobs::JobSystem> js_;
    rhi::Window win_;
    rhi::Context ctx_;
    rhi::Swapchain sc_;
    GpuCore gpu_;
    FrameTargets targets_;
    GameUi ui_;
    GameAudioHost audio_;
    GalacticView gview_;
    BattleView bview_;
    CameraPlayback camera_;
    CinematicView& cine() { return session_ui_.battle.camera.view; }
    const CinematicView& cine() const { return session_ui_.battle.camera.view; }
    void tsw_shot_begin(const TswCue& c, uint32_t tick);  // the published tick the cue came with, as cinematic_step counts
    void tsw_shake(const TswCue& c, uint32_t tick);
    void tsw_shot_end();      // End_Cinematic_Mode + letterbox out
    void cinematic_reset();   // a battle view starts / stops: everything off at once
    void cinematic_step();    // per frame after the sim: shot clock, timer end, letterbox slide
    void cinematic_input(ui::InputFrame& raw);  // §11.2 input skip rules (before the HUD / world routing)
    bool cinematic_camera(ui::CameraParams& cp);  // the shot's camera over the RTS params; false when no shot runs
    bool cinematic_hides_hud() const { return cine().active() || story_hides_hud(); }
    // The cursor is hidden unless the attract demo runs; [port] a GUI dialog with the focus (pause menu) shows it again.
    bool cinematic_hides_cursor() const { return (cine().active() || story_.camera().active() || story_.lua_mode() || session_ui_.presenter.cinematic_mode()) && !demo_session() && !ui_.gui.has_focus(); }
    // #1105: the bars, then the story text column over them while they are up (game::story_text_over_letterbox).
    void draw_letterbox(ui::HudDrawList& dl, const ui::HudCanvas& canvas, uint32_t w, uint32_t h);
    float letterbox_level() const;  // the bars' level now: the TSW shot's or the story overlay's, the higher
    bool story_text_on_bars() const;  // the text column goes with the bars (draw_letterbox), not the story overlay
    // #462 the battle cam (app_cinematic.cpp).
    // #2069: the drawn battle's newest published facts, inline and dedicated play alike; null without a battle view.
    std::shared_ptr<const game::BattleSceneFacts> battle_scene() const;
    BattleCamGates battle_cam_gates() const;
    BattleCamPicks battle_cam_picks();
    void battle_cam_input(ui::InputFrame& raw);   // keys (down / Movie Mode up) and the mouse, before routing
    void battle_cam_sync();                      // cinematic mode on / off and the shot clock after a controller call
    void battle_cam_step();                      // per frame: the framed clash and object still there
    bool battle_cam_camera(ui::CameraParams& cp);
    void camera_button();                        // b_camera_t (0x347100)
    void engine_loop_to(objects::ObjectId id);   // #564: move the cinematic engine loop (+0x318) to `id` (none: off)
    bool interesting_object_shot(bool first, BattleCamShot& out);  // #568 0x2cd930: the pick and its template
    // #572: type `t`'s Glory_Cinematics file names, and the loader of one (Data\Art\Cinematics\ + the name, parsed).
    std::vector<std::string> glory_files(objects::TypeIndex t) const;
    GloryLoader glory_loader() const;
    void glory_death_path();  // #572 0x2cc940: a new death clone with Glory_Cinematics while the battle cam runs
    // #571 0x49d640: the frame of drawn object `o`'s hardpoint `hp` for the hardpoint shot's eye (hardpoint_eye_frame);
    // false for an unknown hardpoint.
    bool hardpoint_frame(const render::SnapshotObject& o, int32_t hp, const ObjectFrame& object_frame, ObjectFrame& out);
    // The drawn object `id` (snapshot, ascending id) and its transform; null when it is not drawn.
    const render::SnapshotObject* drawn_object(objects::ObjectId id, ObjectFrame* frame) const;
    ui::Vec3 shot_half_extents(objects::TypeIndex type);  // the shots' E: model box, else the drawn radius, else 200
    float shot_z_adjust(objects::TypeIndex type) const;         // Ranged_Target_Z_Adjust (type +0x4dc), default 6.0
    game::StoryOverlay story_;
    std::optional<game::StoryOverlay::Link> story_link();
    SessionPresentation session_ui_;
    std::unique_ptr<GameSession> session_;
    commands::CommandRecording recording_;
    // Bink movies: the full-screen slot (intro / logos, Lua Play_Bink_Movie) and the HUD advisor loop slot.
    MovieSlot full_movie_, advisor_movie_;
    static constexpr uint16_t kMoviePage = ui::kHudPageMovie;      // [port] the last image page: full-screen movie
    static constexpr uint16_t kAdvisorPage = ui::kHudPageAdvisor;  // [port] the one before: advisor loop (no GUI image page)
    bool next_movie();
    void stop_movies();
    ui::AdvisorMovieFrame advisor_movie_frame() const;
    bool advisor_loop_shown() const {  // the advisor slot shows on the HUD, not in a story dialog's portrait
        return advisor_movie_.has_frame() && advisor_movie_.playing() && !advisor_.in_portrait();
    }
    void movie_step();
    void lua_presentation();
    // the screen, changed only through flow_.on(ScreenEvent) (screen_flow.hpp: the rule table).
    ScreenFlow flow_;
    Screen screen() const override { return flow_.screen(); }
    // AppProbe, the smoke script's view of the running game (app_probe.hpp, app_probe.cpp).
    bool in_battle() const override;
    bool unit_moves(objects::ObjectId id) const override;
    bool unit_fights(objects::ObjectId id) const override;
    bool hostile(int32_t a, int32_t b) const override;
    std::vector<ProbeUnit> battle_units() const override;
    std::optional<sim::BattleStats> battle_stats() const override;
    game::BattleOrderStats order_stats() const override;
    std::vector<objects::ObjectId> sim_selection() const override;
    std::vector<objects::ObjectId> control_group(uint8_t group) const override;
    void menu_action(const ui::MenuAction& action) override;
    ScriptControl& control() override { return script_.control; }
    uint64_t frames() const override { return frames_; }
    double now_s() const override { return now_s_; }
    bool story_open() const override { return ui_.gui.find(ui::dlg::kStory) != nullptr; }
    void close_story() override { ui_.gui.close(ui::dlg::kStory); }
    ProbeUi ui() const override {
        return {ui_.gui, ui_.front, ui_.load, ui_.galactic_hud, ui_.tactical_hud, ui_.components, ui_.text, ui_.hud_types, ui_.hotkeys};
    }
    bool scroll_list_to(const std::string& dialog, const std::string& control, int32_t row) override;
    bool set_selected_row(const std::string& dialog, const std::string& control, int32_t row) override;
    bool menu_paused() const override { return menu_.paused; }
    bool choice_open() const override { return session_ui_.transition.choosing(); }
    bool battle_end_open() const override { return session_ui_.transition.end_open(); }
    bool story_summary_open() const override { return session_ui_.story_summary_open; }
    bool summary_auto_open() const override { return session_ui_.summary_auto_open.armed; }
    bool campaign_over() const override { return session_ui_.campaign_over; }
    const ui::InfoScreens& info() const override { return info_ui_.dialogs; }
    const ui::EncyclopediaPanel& encyclopedia() const override {
        return active_encyclopedia(session_ui_, screen() == Screen::Battle).panel;
    }
    uint64_t encyclopedia_shown() const override { return info_ui_.encyclopedia_shown; }
    const std::vector<ui::GalacticScreenText>& screen_text() const override { return session_ui_.screen_text; }
    size_t display_mode_count() const override { return display_.modes.size(); }
    uint64_t holocron_updates() const override { return totals_.holocron_updates; }
    size_t holocron_chapters() const override { return session_ui_.holocron_chapters.size(); }
    bool market_open() const override { return session_ui_.panels.market.open(); }
    bool show_battle_end(const ui::BattleEndInfo& info) override { return info_ui_.screens.show_battle_end(info); }
    void quit() override { flow_.on(ScreenEvent::Quit); }
    const std::vector<ui::HudUnit>& hud_units() const override { return session_ui_.battle.hud.units; }
    void hud_actions(const std::vector<ui::HudAction>& acts) override { handle_hud_actions(acts); }
    uint32_t hover_ship() const override { return session_ui_.battle.hud.hover_ship(); }
    int32_t hover_component() const override { return controls_.routed.hover_component; }
    int32_t mouse_x() const override { return controls_.world.mouse_x(); }
    int32_t mouse_y() const override { return controls_.world.mouse_y(); }
    const ui::TargetingController& targeting() const override { return session_ui_.battle.targeting.picks().ability(); }
    const std::vector<uint32_t>& selection() const override { return session_ui_.orders.selection(); }
    void clear_selection() override { session_ui_.orders.set_selection({}); }
    void submit_command(commands::EventData ev) override { submit(std::move(ev)); }
    const ui::BuyUnitsState& buy() const override { return info_ui_.purchase.list; }
    const std::map<std::string, uint32_t>& bought() const override { return info_ui_.purchase.bought; }
    uint64_t refused() const override { return totals_.refused; }
    uint64_t reinforce_drops() const override { return totals_.tactical.reinforce_drops; }
    const std::vector<ui::HudWaypointLine>& waypoints() const override { return session_ui_.battle.hud.feed().waypoints(); }
    const std::vector<ui::HudOrderQueue>& queues() const override { return session_ui_.battle.hud.feed().queues(); }
    uint32_t width() const override { return targets_.width; }
    uint32_t height() const override { return targets_.height; }
    bool battle_active() const override { return bview_.active(); }
    bool space() const override { return bview_.space(); }
    const terrain::Terrain* land_terrain() const override;
    std::vector<DrawnUnit> drawn_units() const override;
    ProbeBattleStats battle_draw_stats() const override;
    ui::CameraParams battle_params() const override { return bview_.camera_params(width(), height()); }
    ui::TacticalCameraController& battle_camera() override { return bview_.camera(); }
    ui::CameraParams galactic_params() const override { return gview_.camera_params(width(), height()); }
    std::vector<ui::PickSphere> pick_items() const override { return gview_.pick_items(); }
    bool galactic_settled() const override { return gview_.settled(); }
    std::vector<DrawnPlanet> drawn_planets() const override;
    std::optional<Vec3> moving_fleet() const override;
    ui::GalacticCameraController& galactic_camera() override { return gview_.camera(); }
    ProbeDrawStats draw_stats() const override { return {draw_stats_.draws, draw_stats_.pending_pipeline, draw_stats_.translation_pending}; }
    bool full_movie_shown() const override { return full_movie_.has_frame(); }
    uint32_t selected_planet() const override { return session_ui_.selected_planet; }
    void select_planet(uint32_t planet) override { session_ui_.selected_planet = planet; }
    uint32_t preview_planet() const override { return session_ui_.panels.preview_planet; }
    void set_preview_planet(uint32_t planet) override {
        if (session_ui_.panels.preview_planet == planet) return;
        session_ui_.panels.preview_planet = planet;
        capture_galactic_view();
    }
    uint32_t panel_preview() const override { return session_ui_.panels.preview; }
    void set_panel_preview(uint32_t panel) override {
        if (session_ui_.panels.preview == panel) return;
        session_ui_.panels.preview = panel;
        capture_galactic_view();
    }
    const GameSession* session() const override { return session_.get(); }
    bool dedicated_live() const override { return !session_ && game::live_session_host_ptr(session_ui_.live_sim) != nullptr; }
    uint64_t live_tick() const override { return session_ui_.live_story.state.host_frame; }
    uint64_t game_clock() const override {
        if (screen() == Screen::Galactic) {
            const auto panels = galactic_panels();
            return panels ? static_cast<uint64_t>(panels->mode_frame) : 0;
        }
        return published_battle_tick();
    }
    bool sim_paused() const override { return pause_requested_now(); }
    // #2046: --sim-thread dedicated stays off for smoke runs but --smoke dedicated (which turns it on)
    bool smoke_keeps_inline() const { return !opt_.smoke.empty() && opt_.smoke != "dedicated"; }
    // New games and campaign loads run on the dedicated sim thread.
    bool dedicated_play() const { return opt_.sim_thread == "dedicated" && !bench_active() && !smoke_keeps_inline(); }
    const CrcRegistry* crc_registry() override { return session_ ? &session_->host().crc_registry() : nullptr; }
    std::string check_save() override { return session_ ? session_->check_save() : std::string(); }
    const GameData& data() const override { return data_; }
    SmokeOptions options() const override { return {opt_.smoke, opt_.png_dir, opt_.fleet_groups}; }
    const std::string& saves_dir() const override { return menu_.saves.directory; }
    uint64_t saves_written() const override { return menu_.saves.written; }
    uint64_t saves_loaded() const override { return menu_.saves.loaded; }
    const std::string& loaded_save() const override { return menu_.saves.loaded_path; }
    const game::SkirmishMapCatalog* skirmish_catalog() const override { return skirmish_catalog_.get(); }
    bool skirmish_ended() const override { return session_ui_.transition.skirmish_ended; }
    const std::u32string& battle_place() const override { return session_ui_.transition.place; }
    uint64_t auto_results() const override { return totals_.auto_results; }
    bool attract_running() const override { return driver_.attract.running(); }
    AttractController::Request attract_menu_opened(double now, bool force) override { return driver_.attract.menu_opened(now, force); }
    const DemoCamStats& demo_stats() const override { return driver_.demo.stats; }
    void reset_demo_stats() override { driver_.demo.stats = {}; }
    void cut_demo_shot() override { driver_.demo.shot_start = -1.0; }
    bool demo_side_view() const override { return driver_.demo.side_view; }
    void lose_focus_for_test() override { on_focus_lost(); }
    bool battle_cam_active() const override { return cine().cam.active(); }
    GameInput controls_;
    // #804 the tactical world picks (pick_mode.hpp): ability target, reinforcement drop, beacon, bombing run,
    // bombardment, space special weapon; one at a time. While the ability pick runs the router gives it the presses, so
    // it reads the RAW frame through its own InputState (the world's controls_.world never sees those clicks).
    // #1511 the tactical targeting module owns them (tactical_targeting.hpp): it returns the commands, cues and overlay
    // of the picks it runs (so far the land strikes); App forwards input and submits what comes back.
    game::TargetingContext targeting_context(std::optional<sim::LiveBattleReadView>& rv) const;
    void take_targeting(const game::TargetingResult& r, std::vector<commands::EventData>* cmds = nullptr);
    void strike_toggle(game::WorldPick strike);  // b_special_weapon / hotkey 22 (land) / pb_switch
    SmokeDriver script_;
    MenuState menu_;
    ModPicker mods_;
    uint64_t frames_ = 0;
    double now_s_ = 0.0;
    double fsr_last_s_ = -1.0;  // [port] FSR: now_s_ of the last frame (RecordOptions::frame_ms)
    float dt_ = 0.0f;
    MotionClock motion_;  // render interpolation: this frame's moment and the last ticks'
    Clock::time_point t0_ = Clock::now();
    DisplayState display_;
    void print_upscaler_line();  // #107 / #108 (app_input.cpp)
    void save_video_options() {
        if (live_input() && !save_video_profile(display_.profile_path, display_.profile)) std::printf("video options: %s not written\n", display_.profile_path.c_str());
    }
    render::DrawStats draw_stats_;
    // the frame-time overlay and this frame's phase times (wall clock, presentation only).
    FrameOverlay overlay_;
    FrameTimes ft_;
    Clock::time_point frame_t0_{};
    RunTotals totals_;
    // the skirmish map catalog (legacy docs/re/UI.md section 9), built once when the menus are set up (null before).
    std::shared_ptr<const game::SkirmishMapCatalog> skirmish_catalog_;
    // ---- P4 screens, panels, hotkeys, cursor, radar (second hosting pass) ----
    InfoState info_ui_;
    std::vector<render::FactionColor> faction_colors_;  // Factions.xml <Color> (FactionFiles.xml order)
    render::SimplifiedColors simplified_colors_;         // #468: GameConstants Player_Color / Enemy_Color (`on` per tick)
    RadarDisplay radar_;
    Encyclopedia& popup() { return active_encyclopedia(session_ui_, screen() == Screen::Battle); }
    ui::HudConstants hud_consts_;  // GameConstants HUD values (hud_constants_from)
    void load_game_options();
    void save_game_options();
    void apply_gameplay_options();  // alternate mouse, game speeds
    // one apply hook per options page (options_pages.hpp): dialog Accept and profile load both call it.
    void apply_audio_page();     // volumes
    void apply_camera_page();    // FOVs, key bindings and the queue modifier
    void apply_gameplay_page();  // tooltips, camera tuning, gameplay options
    void queue_default_autofire(std::vector<commands::EventData>& cmds);
    bool story_controls_locked() const;  // the story's Lock_Controls state (FIXPASS_GALACTIC §2.2 gate)
    bool story_keys_swallowed() const;   // #1056: the overlay eats every key but Esc (0x44b3a0, byte 0x140a28c91)
    ui::GuiImageResolver hud_images_;
    bool windowed() const { return display_.windowed(); }
    void resize_panels();
    void resize_ui();  // the GUI, both HUDs and the side panels to the game area at display_.ui_scale
    GameViewRect view() const { return display_.view(win_.width(), win_.height()); }
    void rebuild_targets();  // the frame targets and the UI canvas to view()
    bool menu_dialog_open() const override;  // the in-game menu or one of its option / save / load / quit dialogs is open
    // The space special weapon's aim (b_special_weapon in space / hotkey 22) is a pick too.
    // The local player's space special weapon (a ready one first): a SPECIAL_WEAPON object (icon = Special_Weapon_Index)
    // or a station with a special-weapon hard point (icon 2); kNoObjectId when none.
    // `pointer` = the aim pointer index, `station` = a station's special-weapon hard point (#431).
    // `skip_stations`: hotkey 22's scan (0x63f00 case 0x16 reaches SPECIAL_WEAPON objects only).
    objects::ObjectId space_weapon(int32_t& icon, float& readiness, int32_t* pointer = nullptr, bool* station = nullptr,
                                   bool skip_stations = false) const;
    void galactic_home();         // #295: the galactic Home key (0x3d2330)
    game::SpaceAim space_aim(bool hotkey) const;
    void space_weapon_toggle(bool hotkey = false);
    bool bombing_run_ready() const;  // 0x312570's `ready`: controls not locked and the local run available
    // #718 the deathstar_switch press (0x2f4e90 -> 0x2f4f30 -> 0x42b8d0): once per battle (HUD +0x2040, reset with the battle).
    void tsw_press();
    // t04 (app_tactical_keys.cpp): tactical hotkeys / command-bar buttons beyond the camera and move toggles.
    void tactical_hotkeys(const std::vector<ui::HotkeyEvent>& hk, std::vector<commands::EventData>& cmds,
                          std::vector<ui::HudAction>& acts);
    void interface_hotkey(uint16_t slot);  // QuickSave / QuickLoad / Screenshot (galactic and tactical)
    bool reinforce_available(objects::ObjectId galactic_id) const override;
    void toggle_reinforcement_list();  // R / b_reinforcement (#463): open / close the reinforcement list
    bool cancel_picks();               // Esc: ends a reinforcement / bombing-run / beacon pick (true when one was on)
    void select_cycle(int32_t step);   // NextUnit / PreviousUnit
    void select_like();                // SelectLike
    // [port: Gabriel, 2026-11-13] squadron wings (ui::HudWing): wing 0 = the local player's fighter squadrons, wing 1 =
    // its bomber squadrons (a member type with Bomber in its CategoryMask). F2 / F3 or the wing buttons select one; a
    // second press within 0.4 s centres the camera on it.
    void select_wing(size_t wing, bool add, bool centre_only);
    // [port] Tactical 360 selection focus (Ctrl+Space) / smooth follow (ScrollLock) & Ctrl+Space vs MovieMode key-up guard.
    void focus_selection(bool frame_distance);
    game::BattleOverlays battle_overlays_;
    void move_ack(const ui::MoveAck& a);
    // legacy docs/re/P1_CAMERA_INPUT.md §3.1 options -> CameraTuning (live play only; smoke / replay runs keep `t`).
    bool live_input() const { return opt_.smoke.empty() && !opt_.hidden && !opt_.bench.active(); }
    ui::CameraTuning option_tuning(ui::CameraTuning t) const;
    void apply_camera_tuning();
    // info_ui_.config (GameConstants + IDC_DELAY_TOOLTIPS) to the encyclopedia, the galactic / tactical HUDs and the shell panels.
    void apply_tooltip_config();
    // the campaign end screen may come (no message box, no Bink open, no hint text or encyclopedia pop-up up).
    bool end_screen_clear() const;
    bool end_stats_ready() const;  // #2068: inline, or the dedicated owner has published its campaign end (scores)
    AdvisorPlayback advisor_;
    bool light_loop_held() const;
    void light_loop_step(bool popup);
    void open_battle_prompt(const render::GalacticPanelSnapshot& panels, const render::GalacticAdvisorPromptSnap::ConflictPromptSnap& c);
    void open_linked_banner(const render::GalacticPanelSnapshot& panels, const render::GalacticAdvisorPromptSnap::ConflictPromptSnap& r);  // story t13
    bool local_benefits_from_corruption(const galactic::GalacticSim& g) const;  // the local faction's flag
    void set_planet_map(bool open);
    void answer_battle_prompt(bool auto_resolve);
    void auto_resolve_result(const render::GalacticPanelSnapshot& panels, const galactic::ConflictLogEntry& e);
    void add_holocron_chapter(const StoryDialogMeta& meta, size_t lines);
    void screen_line(std::u32string text, ui::Rgba8 color);
    // #45 t08: the key's MasterTextFile entry, else `fallback` as a port string (port_text).
    std::u32string txt(std::string_view id, std::u32string_view fallback) const;
    // #45 t08: text the port adds (no retail key), pseudo-localised like the table (ui::TextDatabase::port_text).
    std::u32string port_text(std::u32string_view english) const;
    std::u32string faction_label(int32_t player) const;
    // mcx4 t14 (legacy docs/re/AUDIO.md §9.7 step 5): the intro speech line whose Tactical_Intro_Command_Bar_Movie_Name holds the
    // advisor slot ("" none); intro_movie_speech_done ends the movie when that line ends.
    bool open_advisor_movie(std::string_view name, bool loop, std::string* err, MovieSlot::Lookup lookup = MovieSlot::Lookup::NameOrFile);
    void stop_intro_movie();
    void intro_movie_speech_done(const std::string& event);
    // L1/S4 wave 1 (story_ui.hpp): the local player's UI notifications for the story (StorySession::notify_ui through the
    // command stream); session_ui_.zoom_planet = the planet of the last zoom_to_planet; session_ui_.battle_plots = the running battle's tactical
    // plots file (the STORY_MISSION_LOST name).
    void story_ui_step();
    bool tactical_story() const;  // a battle runs with a tactical plot set (battle-screen notifications go there)
    // Story reward media (story_reward_media): fired-log cursors of the galactic plot sets (by set index) and of the
    // tactical plot set (reset when the tactical model or the battle count changes); movies / speeches started.
    void story_reward_step();
#ifdef ALAMO_SIM_HAVE_STORY
    void load_story_campaign(const sim::StoryLoadCampaign& lc);  // LOAD_CAMPAIGN replaces the running game
#endif
    // the story presentation rewards (app_story_present.cpp): the presenter, its hooks, what lua_presentation passes on,
    // the per-frame step and the text / hint drawing (the rest of the group's overlay builders are added there).
    void story_present_setup();
    bool story_present_restore();  // the loaded save's presenter state
    void story_present_reward(const lua::StoryFired& f, uint8_t mode);
    void story_present_lua(const lua::PresentationEvent& e);
    void galactic_lua_particles(const lua::PresentationLog& log);  // app_session.cpp
    void galactic_lua_particles(std::span<const lua::ParticleEffectRequest> fx, bool galactic);
    void drain_live_story(game::LiveSessionHost& live);
    void sync_live_story_scripts();
    std::vector<ui::StoryDialogInfo> take_live_story_dialogs(std::vector<StoryMovie>* movies, std::vector<StoryDialogMeta>* meta);
    void story_present_frame();
    std::u32string owner_label(int32_t player) const;  // a planet owner's name in the changed-hands line
    void story_advisor_frame();  // the periodic advisor hint (6.4) and the hint sound cue
    void build_story_overlay(ui::HudDrawList& dl, const ui::HudCanvas& canvas);
    // storyb t13 (app_text_crawl.cpp): the full-screen movie's text crawl (StarWars3DTextCrawl.xml, read once).
    void draw_text_crawl(ui::HudDrawList& dl, const ui::HudCanvas& canvas);
    std::shared_ptr<struct TextCrawlCache> text_crawls_;
    void build_story_text(ui::HudDrawList& dl, const ui::HudCanvas& canvas);
    void build_story_hint(ui::HudDrawList& dl, const ui::HudCanvas& canvas);
    void build_win_banner(ui::HudDrawList& dl, const ui::HudCanvas& canvas);  // the tactical win / lose banner
    void build_countdown_column(ui::HudDrawList& dl, const ui::HudCanvas& canvas);  // retreat / build timers
    void build_story_pointers(ui::HudDrawList& dl, const ui::HudCanvas& canvas);
    void story_component_flash(ui::HudDrawList& dl, const ui::HudCanvas& canvas);
    void story_forced_clicks();  // FORCE_CLICK_GUI: queued clicks ahead of the HUD's input (app_input.cpp)
    bool story_project(const ui::HudCanvas& canvas, float x, float y, float z, ui::Vec2f& out) const;
    bool story_type_position(std::string_view type, ui::Vec3& out) const;
    // FLASH_FLEET_WITH_UNIT (3.5): the first fleet holding a unit of the type (its position), else the first planet whose
    // garrison has one (the planet's position).
    bool story_container_position(std::string_view type, ui::Vec3& out) const;
    bool story_object_position(int32_t object, ui::Vec3& out) const;
    game::StoryOverlay::Scene story_scene();
    double story_game_seconds() const;
    // mcx6 t05 (app_session.cpp; script_cinematics.hpp): the story script's cinematic object calls of the running battle ->
    // GameSession::script_cinematics (hides) and the audio host (arrival / engine fly-by sounds); reset per battle.
    void script_cinematic_event(const lua::PresentationEvent& e);
    void script_cinematic_frame();
    void story_camera_commands(const game::StoryOverlay::Scene& scene);
    void build_story_fade(ui::HudDrawList& dl, const ui::HudCanvas& canvas, uint32_t w, uint32_t h) const;
    uint32_t story_frame() const;
    bool story_object_frame(int32_t id, ObjectFrame& out) const;
    ScriptPose story_rts_pose() const;
    bool story_camera_view(ui::CameraParams& cp) const;
    bool story_hides_hud() const;
    void galactic_screens();
    void open_holocron(ui::InfoPage page) override;
    void open_story_summary() override;
    void show_campaign_end(bool victory) override;
    // #725: the campaign-end movie chain (game::campaign_end_movie_chain), the next one opened as the full-screen movie ends.
    void next_end_movie();
    void build_encyclopedia(ui::HudDrawList& dl, const ui::HudCanvas& canvas);
    void build_closeup_planet_popup(ui::HudDrawList& dl, const ui::HudCanvas& canvas);  // #1030
    // #1030 (0x2e2910 [H]): the planet pop-up's state on top of encyclopedia_entry - the owner emblem, the "$ %d" income,
    // the destroyed text, the space / land pip rows in the owner colour.
    void planet_popup_state(const render::GalacticPanelSnapshot& panels, PlanetIndex pi, ui::EncyclopediaEntry& e) const;
    // #1030 (0x2f0af0 [H]): a hovered map weather icon's pop-up key, kEncyWeatherKey | the planet's id.
    static constexpr uint32_t kEncyWeatherKey = 0xC0000000u;
    // #724 (0x2e0c20 [H]): a hovered corruption choice button's pop-up key, kEncyCorruptKey | the option index; the
    // entries are the open corruption panel's CorruptionOption::tooltip (build_panels).
    static constexpr uint32_t kEncyCorruptKey = 0xB0000000u;
    // #724 (0x2e0c20 [H]): a hovered status-row g_corruption_icon's pop-up key, kEncyCorruptIconKey | the planet's id.
    static constexpr uint32_t kEncyCorruptIconKey = 0xA0000000u;
    std::optional<ui::EncyclopediaEntry> corruption_icon_entry(uint32_t planet_id) const;
    ui::Rgba8 corrupt_side_rgba(const render::GalacticPanelSnapshot& panels) const;
    static std::u32string ency_text(const ui::TextDatabase& text, std::string_view id);
    uint32_t panel_kind() const;
    void galactic_message(std::string_view id, std::string_view local_faction = {});  // an urgent advisor line
    void galactic_feedback(const game::GalacticFeedbackBatch& b);  // #2041: the three below
    void announcer_feedback(const game::GalacticFeedbackBatch& b);  // ui4 t08
    // #471: the fleet / land tooltip summary of a hovered stack (key: a fleet's id, or kEncyLandKey | a planet's id).
    // Above every object id the sim hands out (ids count up from 1) and apart from the build pads' 0xE0000000 type keys.
    static constexpr uint32_t kEncyLandKey = 0xD0000000u;
    std::optional<ui::EncyclopediaEntry> fleet_summary_entry(uint32_t key) const;
    bool own_fleet(uint32_t fleet_id) const;  // the live fleet with this id is the local player's
    bool activate_special_fleet(uint32_t fleet_id, uint32_t planet_id);  // #455
    // OI host: main-menu attract demo (attract_mode.hpp), audio flags, fast forward.
    PresentationDriver driver_;
    bool attract_step(const ui::InputFrame& raw);  // idle clock, idle pause, map cycle (wall time); true: a new map started
    bool start_attract_map() override;
    void stop_attract() override;    // a real game starts / credits / exit: the demo session ends (the dialogs stay)
    void open_main_menu();  // IDD_MAIN_MENU_DIALOG + menu music; starts / cycles the attract demo (0xc58e0)
    void show_menu_after_intro();
    void demo_camera();     // [port] stand-in for the in-game "interesting object" cinematic camera
    SaliencyFeatures saliency_features(const render::SnapshotObject& o, float size, const SaliencyTargets& targets,
                                       float speed) const;
    // OI host: the attract demo session runs behind the main menu (screen() stays Menu; its battle world is drawn under the
    // menu dialogs without the tactical HUD).
    bool demo_session() const override { return session_ != nullptr && session_->spec().attract; }
    // The running session's spec: the inline session's, else the dedicated live session's (#2039); null without one.
    const SessionSpec* active_spec() const;
    // #2069: dedicated play from the owner's published tactical HUD copy
    void queue_published_autofire(std::vector<commands::EventData>& cmds);
    void dedicated_tsw_press();
    bool dedicated_fleet_groups(bool& any, bool& all_locked) const;
    // #2034: the session's requested pause / fast mode (dedicated play: the owner's published state).
    bool pause_requested_now() const;
    bool fast_forward_now() const;
    // #2033: closes the open special panel (inline: GameSession; dedicated: the CloseSpecialDialog control).
    void close_special_dialog();
    // #2045: the cinematic pacing lock (inline: GameSession; dedicated: the SetPresentationRateLock control).
    void set_presentation_rate_lock(bool on);
    // A submit the session took: inline play answers synchronously (Scheduled), dedicated play later (Accepted).
    bool admitted(const game::AdmissionAck& ack) const { return session_ ? ack.scheduled() : !ack.refused(); }
    void audio_flags();
    // [port] The story scripts' Lua errors and notes (StorySession::lua_messages) to stderr as they appear: retail
    // writes its script errors to the log, and a mod's broken script is otherwise silent here.
    void story_lua_log();
    // The Lua cinematic camera is up: retail's cinematic controller active in state 4 (Start_Cinematic_Camera 0x2ccd80),
    // the one camera that skips the audio fog test (#327 t01).
    bool presentation_cinematic() const;
    void special_feedback(const game::GalacticFeedbackBatch& b);
    void pump_battle_post_tick(const sim::TacticalBattle& b);
    void handle_screen_actions(const std::vector<ui::ScreenAction>& acts);
    void handle_hud_actions(const std::vector<ui::HudAction>& acts);
    // #803: the host state game::plan_hud_action reads, and the host requests it returns.
    game::HudActionContext hud_action_context(const render::GalacticPanelSnapshot* galactic_panels = nullptr);
    void host_request(const game::host_req::SetSelection& r);
    void host_request(const game::host_req::SelectPlanet& r);
    void host_request(const game::host_req::OpenRename& r);
    void host_request(const game::host_req::AnswerBattle& r);
    void host_request(const game::host_req::TogglePause& r);
    void host_request(const game::host_req::CameraLook& r);
    void host_request(const game::host_req::CameraJump& r);
    void host_request(const game::host_req::OpenPlanetInfo& r);
    void host_request(const game::host_req::BeginReinforcement& r);
    void host_request(const game::host_req::BeginTargeting& r);
    void host_request(const game::host_req::BuildRefused& r);
    void host_request(const game::host_req::OpenFleetGroupRename& r);
    void host_request(const game::host_req::SelectWing& r);
    void host_request(const game::host_req::ToggleFleetCohesion& r);  // [port] #157
    // [port: Gabriel 2026-12-04] #157: the O hotkey and the cohesion line's click - toggle the local player's fleet
    // cohesion and keep it in the options profile (CameraSettings::fleet_cohesion) for later sessions.
    void toggle_fleet_cohesion();
    void host_request(const game::host_req::ZoomPlanet& r);
    void host_request(const game::host_req::ClosePanel& r);
    void host_request(const game::host_req::OpenPauseMenu& r);
    void host_request(const game::host_req::MoveToggle& r);
    void host_request(const game::host_req::ToggleReinforcementList& r);
    void host_request(const game::host_req::MovieModeButton& r);
    void host_request(const game::host_req::BeaconButton& r);
    void host_request(const game::host_req::OpenDroidLog& r);
    void host_request(const game::host_req::ToggleObjectives& r);
    void host_request(const game::host_req::BombingToggle& r);
    void host_request(const game::host_req::BombardToggle& r);
    void host_request(const game::host_req::TswPress& r);
    void host_request(const game::host_req::SpaceWeaponToggle& r);
    void host_request(const game::host_req::TogglePlanetMap& r);
    void host_request(const game::host_req::BackOrZoomOut& r);
    void host_request(const game::host_req::RadarClickDone&);  // #1048
    void host_request(const game::host_req::OpenStorySummary& r);
    void host_request(const game::host_req::ToggleFastForward& r);
    void host_request(const game::host_req::ActivateSpecialFleet& r);
    void host_request(const game::host_req::BuyBlackMarket& r);
    void host_request(const game::host_req::Sabotage& r);
    void host_request(const game::host_req::Hack& r);
    void host_request(const game::host_req::Corrupt& r);
    // `voice`: per cmds entry, 0 = no unit voice response (the double-click order, UiOrder::voice); missing entries = 1.
    void route_commands(std::vector<commands::EventData>& cmds, std::span<const uint8_t> voice = {});
    // #1915 (06): correlated command/control admission & acknowledgement reconciliation.
    game::AdmissionAck submit_correlated(commands::EventData ev, bool voice,
                                         std::optional<game::StableObjectRef> target = std::nullopt,
                                         uint32_t rename_object = 0, std::string rename_name = {});
    game::AdmissionAck submit_control(game::ControlRequest ctrl);
    game::AdmissionAck submit_galactic_special(const game::GalacticSpecialAction& action);
    game::AdmissionAck drain_and_reconcile_admission(game::RequestId track = game::kNoRequestId);
    void toggle_pause();
    void open_buy_units(const SessionSpec& spec);
    // A land skirmish map? Its catalog kind (mini 01) when the map is cataloged, else the old name rule ("_LAND" in the name).
    bool skirmish_map_is_land(const std::string& map) const;
    // Planet type shown for battle planet row `p`: in a skirmish the map's planet (skirmish_map_planet_type, [port]),
    // else / when the map names none the row's own type.
    uint32_t display_planet_type(const galactic::GalacticSim& g, PlanetIndex p) const;
    void update_display_rate(bool force);
    void set_present_mode(rhi::PresentMode m);
    // [port: Gabriel 2026-11-13] apply_display_mode for the current display_.window_mode (logged as "video: ..."), remembered for
    // alt-tab, then sync_exclusive_fullscreen.
    void apply_display(const DisplayMode& m, std::wstring_view preferred_device = {});
    // Fullscreen takes exclusive Vulkan full screen (rhi::Swapchain) when the driver offers it; the other modes release it.
    void sync_exclusive_fullscreen();
    // Fullscreen losing the foreground minimizes the window and gives the desktop its resolution back; regaining it
    // restores the window and the full-screen mode (live play only).
    void on_activation_changed();
    void on_focus_lost();  // the input side of a focus loss: cursor lock off, router reset, camera drags dropped
    float render_alpha();
    void show_battle_end(bool dialog = true);  // dialog false = the bookkeeping only (BT §2.9.6 skip)
    void show_battle_end(const game::BattleEndFacts& f, bool dialog);  // #2044: dedicated play's owner facts
    std::shared_ptr<const render::GalacticPanelSnapshot> galactic_panels() const {
        const auto s = gview_.latest_snapshot();
        return s ? s->panels : nullptr;
    }
    void capture_galactic_view();
    ui::Rgba8 faction_rgba(const galactic::GalacticSim& g, int32_t player, bool text, ui::Rgba8 fallback) const;
    ui::Rgba8 panel_faction_rgba(const render::GalacticPanelSnapshot& panels, int32_t player, bool text, ui::Rgba8 fallback) const;
    // #468 (0x33e340 [H]): IDC_SIMPLIFIED_FACTION_COLORS, or the local player is a story tutorial player (TUTORIAL_PLAYER);
    // the colours in force (simplified_colors_ with `on` set). Off without a local player.
    bool simplified_colors_now() const;
    render::SimplifiedColors simplified_colors() const {
        render::SimplifiedColors c = simplified_colors_;
        c.on = simplified_colors_now();
        return c;
    }
    // pushes simplified_colors_now() to the galactic view (palette, routes) and, outside skirmish, the battle view.
    void sync_simplified_colors();
    ui::PlanetInfoData planet_info_data(const render::GalacticPanelSnapshot& panels, PlanetIndex row) const;
    void show_auto_resolve_end(const galactic::ConflictLogEntry& e);  // ui ask 10: the battle-end screen after an auto-resolve
    void build_panels(std::vector<ui::HudDrawList>& lists);
    void update_cursor(ui::HudDrawList& dl);
    void show_credits();
    void end_credits();          // the roll ended or was skipped: stops the Credits movie, back to the main menu
    void fill_cursor_hover(ui::CursorContext& c);  // hovered object -> cursor context (battle)
    void update_radar();
    void corruption_speech_feedback(const game::GalacticFeedbackBatch& b);  // #62 t05
    void hologram_step();
    void hologram_reset();
    ui::RadarFieldPaint radar_world_box() const;  // the top tactical mode's bounds (unset: RadarFieldPaint's default box)
    void build_radar_terrain();                   // session_ui_.battle.radar.terrain for the current battle (#69 t04)

    // ---- BM2a benchmark mode (app_benchmark.cpp, benchmark.hpp) ----
    bool bench_active() const { return opt_.bench.active(); }
    bool bench_dedicated() const { return bench_active() && opt_.sim_owner == "dedicated"; }
    bool bench_fixed() const { return opt_.bench.fixed(); }
    bool bench_live_land() const { return opt_.bench.scenario_data && opt_.bench.scenario_data->live_land; }
    bool bench_live_battle() const { return opt_.bench.scenario_data && opt_.bench.scenario_data->is_live_battle(); }
    const char* bench_live_label() const { return bench_live_land() ? "live_land" : "live_space"; }
    bool bench_write_samples() const;
    void bench_collect_scopes(uint32_t slot);
    bool bench_measuring() const { return driver_.bench.phase == BenchState::Phase::Measuring; }
    bool bench_done() const { return driver_.bench.phase == BenchState::Phase::Done; }
    // BM2b: fixed-frames measured frames are drawn TAA-provisional; bench_frame_end keeps or discards each one.
    bool bench_taa_provisional() const { return bench_fixed() && bench_measuring(); }
    void bench_apply_window();  // init, before the window: preset size, present mode, frame cap
    void bench_apply_video();   // init, after the video options: preset detail / AA / gamma / advanced options
    bool bench_start();         // init: the save loaded, no menus
    void bench_sample(const FrameTimes& closed);  // frame start: the previous frame's times
    void bench_step_sim();      // step_sim in benchmark mode
    void bench_autopilot();     // after the sim: answers what would wait for the player
    void bench_frame_end();     // after render: settle / count / finish
    void bench_fail(std::string why);
    void bench_cancel();        // #160: Escape in a windowed run (app_frame.cpp)
    void bench_trace();         // BM3 --bench-trace: the live objects per owner (count, centroid, extent) of the tick just run
    float bench_alpha() const;
    double bench_now() const;
    int bench_finish();         // report, CRC log, presentation check; the exit code

    // ---- bm2: scenario runs, the scripted camera, GPU timer scopes (app_bench_scenario.cpp, benchmark_scenario.hpp) ----
    bool bench_scenario_start();  // bench_start: the scenario's orders, the GPU timer
    const commands::CommandRecording* bench_replay() const { return driver_.scenario.have_orders ? &driver_.scenario.orders : nullptr; }
    // The scripted camera over the drawn view's own camera (view 1 galactic, 2 battle); false = not applied.
    bool bench_camera(ui::CameraParams& cp, int view, uint32_t w, uint32_t h);
    rhi::GpuTimer* bench_gpu_timer() { return driver_.scenario.gpu_on ? &gpu_.timer : nullptr; }
    void bench_gpu_begin(rhi::Frame& f, VkCommandBuffer cmd);  // render_frame, first: the slot's previous results, "frame" opens
    void bench_gpu_end(VkCommandBuffer cmd);                   // render_frame, before the submit: "frame" closes
    void bench_gpu_counted(bool counted);                      // bench_frame_end: whether this frame's slot counts
    void bench_scenario_end(BenchReport& r);  // bench_finish: GPU stats, fingerprint check, --bench-make output
    // ---- live play profiling: mode tag, GPU timestamps outside benchmarks, Shift+F11 windowed capture (app_frame.cpp) ----
    profile::Mode current_profile_mode() const;
    rhi::GpuTimer* live_gpu_timer();
    void live_gpu_begin(rhi::Frame& f, VkCommandBuffer cmd);
    void live_gpu_end(VkCommandBuffer cmd);
    void live_gpu_flush();
    void toggle_profile_capture();
    void move_overlay();
    std::vector<PixelRect> overlay_hud_boxes(const ui::HudCanvas& canvas) const;

    bool init();
    void shutdown();
    void frame();
    void handle_menu_actions(const std::vector<ui::MenuAction>& acts);
    // #318 t03: a campaign start / save load waits one frame, so the frame showing the campaign dialog's progress bar or
    // the IDD_DIALOG_BOX_SMALL loading box is presented first (retail 0x1400bc270 -> 0x1400bd960 loads on the next
    // update). run_pending_menu_action() runs it at the next frame's start.
    void run_pending_menu_action();
    // #160 the benchmark screen (app_bench_menu.cpp, game/bench_menu.hpp). init_bench_menu sets MenuProviders::bench_scenes;
    // run_bench_menu starts a run (one scene, or each runnable scene for "full") as child processes and hides the window;
    // run() calls poll_bench_menu instead of frame() while a child runs: it reads each report, starts the next scene and,
    // after the last, shows the results and the window again.
    void init_bench_menu(ui::MenuProviders& mp);
    void run_bench_menu(const std::string& id);
    bool start_bench_scene(const BenchMenuScene& s);  // the queue's front; false (a line says why, the queue is emptied) when it cannot start
    void poll_bench_menu();
    void bench_menu_done();
    bool bench_child_running() const { return static_cast<bool>(driver_.menu.process); }
    bool enter_session(std::unique_ptr<GameSession> next, std::string path, const commands::CommandRecording* replay);
    bool start_session(const SessionSpec& spec);
    void step_dedicated_live_session();
    void report_stopped_owner(game::LiveSessionHost& live);
    void note_owner_tick_time(const game::LiveSessionHost& live, uint32_t drained);
    // the run options every new session takes (--seed, --battle-max-frames, --fleet-groups, kBattleEndHoldFrames).
    SessionOptions session_options() const;
    void session_started(const std::vector<std::string>& diag);  // the UI / presentation reset for a new session_
    void end_session();
    // N1 / t09: the Save / Load / Delete requests of the menus.
    void save_game_as(const std::string& typed);
    bool load_saved_game(const std::string& name);
    // BM2a: load_saved_game by path (bm2: with a replay); allow_different_data = the "Load anyway" answer.
    bool load_save_file(const std::string& path, const commands::CommandRecording* replay = nullptr, bool allow_different_data = false);
    void delete_saved_game(const std::string& name);
    void save_message(std::u32string caption, const std::string& detail);
    // #2041 (app_dedicated.cpp): dedicated play's save and load through the LiveSessionHost (request_save, then the
    // checkpoint written here; start_dedicated_campaign). save_game_dedicated / load_save_dedicated: nullopt = not dedicated.
    std::optional<bool> save_game_dedicated(const std::string& typed);
    void poll_dedicated_save();
    GamePresentationSaveData presentation_save_data();  // the presentation sections of a dedicated save
    // #1961 / #1963 (app_session.cpp): the GPU device is lost. Writes the recovery save and the report, tells the
    // player and ends the process with kGpuLostExitCode.
    [[noreturn]] void end_on_device_loss();
    std::optional<RecoverySave> save_on_device_loss();  // nullopt: no game was running
    std::optional<bool> load_save_dedicated(const std::string& path, bool allow_different_data);
    struct DedicatedCampaignStart {
        SessionSpec spec{};
        std::string save_path{};  // empty: a new campaign from `spec`
        bool allow_different_data = false;
    };
    bool start_dedicated_campaign(const DedicatedCampaignStart& start, std::string* err, bool* different_data = nullptr);
    void dedicated_game_entered(game::LiveSessionHost& live, const std::string& local_faction);
    void dedicated_save_loaded(game::LiveSessionHost& live, const std::string& path, const game::LoadedSessionSnapshot& snap);
    // #2070: what inline session_started resets, for a dedicated start (`loaded` null) or a dedicated load.
    void dedicated_session_started(const game::LoadedSessionSnapshot* loaded);
    void show_different_data_load(const std::string& path, const std::string& err);  // mcx3 t05 "Load anyway"
    std::string session_title() const;  // the campaign's display name / the skirmish map (save descriptions)
    const SessionSpec* running_spec() const;  // #2068 the inline session's, else the dedicated host's; null without one
    // from_save: the battle came back with a save taken during it (the Mission load dialogs, legacy docs/re/UI.md §5.1).
    void begin_battle(bool from_save = false);
    void start_battle_view() override;
    void preload_battle_assets();
    void stop_battle_view() override;
    bool reveal_battle() override { return flow_.on(ScreenEvent::LoadScreenDone); }
    void end_battle();
    void leave_skirmish();
    // #2066: what inline begin_battle / end_battle do for the App, for a dedicated campaign battle; and the per-tick
    // selection reconcile of a dedicated battle (from the published tactical HUD copy).
    void dedicated_battle_entered(const game::LiveBattleEnterSnapshot& enter);
    // #2235 / #2245: a dedicated battle's load screen, then its view (start_battle_view); reveal lets the owner tick.
    void begin_dedicated_battle(game::BattlePresentation::DedicatedStart start, PlanetIndex planet, const BattleTransition::Start& entry);
    void start_dedicated_battle_view();
    void reveal_dedicated_battle();
    void dedicated_battle_left(bool skipped_dialog);
    void reconcile_published_battle_selection();
    // the battle load screen, filled from the planet's text, is on screen before the blocking loads.
    struct BattlePlace {
        uint32_t type = galactic::kNoIndex;
        std::u32string name;
    };
    BattlePlace battle_place(PlanetIndex planet) const;
    void planet_type_info(ui::PlanetInfoData& d, objects::TypeIndex t) const;
    // `mission_map` (a story battle's own map) opens IDD_LAND / SPACE_MISSION_LOAD_DIALOG (legacy docs/re/UI.md §5.1).
    bool open_battle_load(PlanetIndex planet, bool space, std::string_view mission_map = {}) override;
    void end_load_intro_frame();
    bool start_battle_dolly(PlanetIndex planet) override;  // #1250: false = no planet to dolly to (the load screen opens)
    bool dolly_done() override;                                 // #1250: the dolly ended -> the load screen
    void end_battle_dolly() override;
    void post_tick();
    uint64_t published_battle_tick() const;
    void consume_published_battle_streams();
    void present_battle_notices(uint64_t up_to);  // both thread modes: the stream's notices through that cursor, once each
    void say_battle_intro();
    void sync_audio_positions();
    void bench_probe_local_click();
    bool bench_write_event_log() const;
    void bench_maybe_hold_present();
    void step_sim();  // #806 sim_gate.hpp decides whether / how the frame ticks
    game::SimGateInput sim_gate_input() const;
    void galactic_input();
    // ui4 t06 (GALAXY_MAP_PRESENTATION §2.2): the grey route / cursor line while a fleet is dragged on the galaxy.
    void fleet_drag_preview(const ui::View& view, const std::vector<ui::PickSphere>& fleets);
    void battle_input();
    // the world pick tests over the top tactical mode (null outside a battle). Valid until the next tick.
    const ui::WorldPickTests* world_pick_tests() override;
    commands::SubmitResult submit(commands::EventData ev, bool voice = true);
    void respond(const commands::EventData& ev);
    bool render_frame();
    void build_galactic_hud(ui::GalacticHudFrame& f, std::vector<ui::GalacticPlanetInfo>& planets);
    void build_tactical_hud();
    bool over_tactical_ui();
    bool selection_can_repair() const;
    void tactical_hover(ui::TacticalHudFrame& hf, const sim::BattleReadView* space_battle);
    void send_hud_focus();  // the selection and the hovered object, to a simulation on its own thread
    bool bribing() const;   // a Tactical_Bribe pick runs
    void hardpoint_tooltip(ui::TacticalHudFrame& hf) const;
    std::optional<game::ReticleHit> battle_reticle(const ui::OrderContext& ctx);
    bool present_settled() const override;
    bool in_gameplay() const;  // the map or a battle, with no load, menu, summary or dialog over it
    int32_t local_player() const override {
        if (session_) return session_->local_player();
        if (bview_.active()) return bview_.local_player();
        if (const auto gp = galactic_panels()) return gp->local_player;
        return 0;
    }
    // the session's galaxy / running tactical battle, nullptr without a session.
    const galactic::GalacticSim* galaxy() const { return session_ ? session_->galaxy() : nullptr; }
    const sim::TacticalBattle* battle() const override { return session_ ? session_->battle() : nullptr; }
    // the HUD icon of type `t` ("" when out of range), and the battle-end dialog's figures and loss lists, shared by the
    // tactical and auto-resolve ends.
    std::string type_icon(size_t t) const { return t < ui_.hud_types.size() ? ui_.hud_types[t].icon_name : std::string(); }
    game::ArUnitRecord summary_record(int32_t owner, uint32_t type) const;
    void add_losses(ui::BattleEndInfo& info, std::span<const game::BattleLossRecord> dead, int32_t me) const;
    std::string local_faction() const;
    std::string_view battle_terrain() const;  // the running battle's music / ambience key ("" without a battle)
    bool crc_check();
    // Script helpers.
    ui::InputFrame idle_frame() const;
    std::vector<uint32_t> synced_selection() const;
};

// HudDrawList b's quads appended to a (every layer / sub-list, in order).
inline void merge_lists(ui::HudDrawList& a, const ui::HudDrawList& b) {
    for (uint32_t l = 0; l < ui::kHudLayers; ++l)
        for (uint32_t s = 0; s < ui::kHudSubLists; ++s)
            for (const ui::HudQuad& q : b.items(l, static_cast<ui::HudList>(s))) a.add(l, static_cast<ui::HudList>(s), q);
}
// Display name of planet row `p` (its type's Text_ID, else the row name).
inline std::u32string planet_label(const GameData& d, const ui::TextDatabase& text, const galactic::GalacticSim& g, PlanetIndex p) {
    if (p >= g.planets().size()) return {};
    const uint32_t t = g.planets()[p].type;
    if (t < d.types.size()) return type_label(d, text, static_cast<objects::TypeIndex>(t));
    return ui::utf8_to_utf32(p < g.map().planets.name.size() ? g.map().planets.name[p] : std::string());
}
inline std::u32string planet_label(const GameData& d, const ui::TextDatabase& text, const render::GalacticPanelSnapshot& snap, PlanetIndex p) {
    const auto* pe = snap.planets.at(p);
    if (!pe) return {};
    if (pe->type < d.types.size()) return type_label(d, text, static_cast<objects::TypeIndex>(pe->type));
    return ui::utf8_to_utf32(pe->row_name);
}

// UTF-32 -> UTF-8 for the console log lines.
inline std::string utf8_of(std::u32string_view s) {
    std::string o;
    for (const char32_t c : s) {
        const uint32_t v = static_cast<uint32_t>(c);
        if (v < 0x80u) {
            o.push_back(static_cast<char>(v));
        } else if (v < 0x800u) {
            o.push_back(static_cast<char>(0xC0u | (v >> 6)));
            o.push_back(static_cast<char>(0x80u | (v & 0x3Fu)));
        } else if (v < 0x10000u) {
            o.push_back(static_cast<char>(0xE0u | (v >> 12)));
            o.push_back(static_cast<char>(0x80u | ((v >> 6) & 0x3Fu)));
            o.push_back(static_cast<char>(0x80u | (v & 0x3Fu)));
        } else {
            o.push_back(static_cast<char>(0xF0u | (v >> 18)));
            o.push_back(static_cast<char>(0x80u | ((v >> 12) & 0x3Fu)));
            o.push_back(static_cast<char>(0x80u | ((v >> 6) & 0x3Fu)));
            o.push_back(static_cast<char>(0x80u | (v & 0x3Fu)));
        }
    }
    return o;
}

}  // namespace alamo_game_app
