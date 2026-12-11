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
#include <future>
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
#include "alamo/game/attract_mode.hpp"
#include "alamo/game/battle_cam.hpp"
#include "alamo/game/battle_fx.hpp"
#include "alamo/game/battle_summary.hpp"
#include "alamo/game/bench_menu.hpp"  // #160 the benchmark screen
#include "alamo/game/benchmark.hpp"
#include "alamo/game/benchmark_save.hpp"
#include "alamo/game/host_text.hpp"  // #137: UTF-8 host paths
#include "alamo/game/benchmark_scenario.hpp"
#include "alamo/game/external_hologram.hpp"  // #331
#include "alamo/game/game_audio_host.hpp"
#include "alamo/game/game_controls.hpp"
#include "alamo/game/game_data.hpp"
#include "alamo/game/game_session.hpp"
#include "alamo/game/hud_feeds.hpp"
#include "alamo/game/mod_check.hpp"
#include "alamo/game/mod_picker.hpp"
#include "alamo/game/pick_mode.hpp"
#include "alamo/game/setup_drag.hpp"
#include "alamo/vfs/mod_registry.hpp"  // vfs::ModCatalog: the mod picker's rows
#include "alamo/game/planet_map.hpp"
#include "alamo/game/radar_feed.hpp"
#include "alamo/game/save_games.hpp"
#include "alamo/game/sim_gate.hpp"
#include "alamo/game/story_camera.hpp"
#include "alamo/game/story_present.hpp"
#include "alamo/game/story_ui.hpp"
#include "alamo/game/tactical_hud_feed.hpp"
#include "alamo/game/hud_actions.hpp"
#include "alamo/game/world_pick.hpp"
#include "alamo/jobs/crc_recorder.hpp"
#include "alamo/render/frame_fade.hpp"
#include "alamo/data/game_database.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/galactic_rules.hpp"
#include "alamo/render/galactic/galactic_view_options.hpp"
#include "alamo/sim/sim_host.hpp"
#include "alamo/render/png.hpp"
#include "alamo/sim/tactical_battle.hpp"
#include "app_probe.hpp"
#include "screen_flow.hpp"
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
#include "game_display.hpp"
#include "alamo/ui/credits_roll.hpp"
#include "alamo/ui/movie_caption.hpp"
#include "game_info.hpp"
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

inline std::string env_or_empty(const char* name) {
#ifdef _MSC_VER
    char* v = nullptr;
    size_t len = 0;
    std::string out;
    if (_dupenv_s(&v, &len, name) == 0 && v) {
        out = v;
        std::free(v);
    }
    return out;
#else
    const char* v = std::getenv(name);
    return v ? std::string(v) : std::string();
#endif
}

inline double ms_since(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }
inline uint64_t final_crc(const CrcLog& log) { return log.records.empty() ? 0 : log.records.back().combined; }

// The planet row of a galactic planet object id (kInvalidPlanet when none).
inline PlanetIndex planet_index(const galactic::GalacticSim& g, uint32_t planet_id) {
    for (size_t i = 0; i < g.planets().size(); ++i)
        if (g.store().exists(g.planets()[i].object) && static_cast<uint32_t>(g.store().id(g.planets()[i].object)) == planet_id)
            return static_cast<PlanetIndex>(i);
    return kInvalidPlanet;
}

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
    // --priority above|normal: process priority class (game_display.hpp set_process_priority). Unset: above, except
    // --smoke runs (tests that share the machine with builds stay at normal).
    int8_t priority = -1;  // -1 default, 0 normal, 1 above
    long frames = -1;
    uint32_t battle_max_frames = 27000;
    // #1498 / #1515: live play (no --smoke, no benchmark): space steering, parallel combat and AI amortization on for
    // every session (GameData::battle_settings, the tactical AI setup's amortize_ai)
    bool live_play_modes = false;
    bool fleet_groups = false;  // [port] --fleet-groups: fleet groups in tactical battles (docs/DECISIONS.md "Fleet groups: exception to the current focus")
    rhi::PresentMode mode = rhi::PresentMode::Fifo;
    int32_t frame_cap = 0;  // --frame-cap N|display (0 none, -1 = ui::kFrameCapDisplay, the display's refresh rate)
    bool mode_set = false, frame_cap_set = false;  // --mailbox / --immediate / --frame-cap given: they win over the video options file
    // [port] --video-options FILE: the video options file to read (live play reads and writes the default one,
    // game_display.hpp default_video_profile_path; smoke / hidden runs read only this one and write none).
    std::string video_options;
    // N1 / t09: --saves-dir DIR = where the Save / Load dialogs keep saves (default: %LOCALAPPDATA%\alamo\Saves; smoke
    // runs: <png-dir>\saves).
    std::string saves_dir;
    // --frame-overlay (F11 toggles it in live play); --profile [--profile-out FILE] [--profile-budget MS]: the
    // tick profiler + per-phase frame times for the whole run, printed at exit (frame_overlay.hpp).
    bool frame_overlay = false, profile = false;
    std::string profile_out;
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
                 "                  [--workers N] [--priority above|normal] [--frames N] [--battle-max-frames N] [--cache-dir DIR] [--mailbox|--immediate]\n"
                 "                  [--frame-cap N|display] [--video-options FILE] [--saves-dir DIR] [--bench-scenes DIR]\n"
                 "                  [--movie NAME]... [--no-intro] [--attract] [--smoke skirmish|land|campaign|saveload --png-dir DIR] [MODPATH=..]\n"
                 "                  [--frame-overlay] [--profile] [--profile-out FILE] [--profile-budget MS] [FALLBACKPATH=..]\n"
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

// [port] Audio event log entries the live game keeps (audio::AudioConfig::log_limit): the last 2048-4096 events, about 0.6 MB.
constexpr size_t kGameAudioLogLimit = 4096;
constexpr uint16_t kVkF11 = 0x7A;  // frame-time overlay toggle (not in the default hotkey table)
constexpr int32_t kLoadIntroMaxFrames = 30;  // the most frames the sim waits for the load screen's textures
constexpr uint64_t kLoadIntroMaxTicks = 30;  // sim ticks a Fight answer may take to push its battle

// #154: the only public members are the constructor and run(). The smoke script reaches the running game through the
// AppProbe base (app_probe.hpp); the overrides below are private, called through AppProbe&.
class App final : public AppProbe {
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
    // the in-game cinematic camera (legacy docs/re/TSW_PLANET_DESTROY.md §11; battle_fx.hpp, app_cinematic.cpp): the TSW
    // firing shot started by the Fire cue, its shake trackers (the state-9 explosion), the letterbox, the saved RTS camera.
    // Presentation only: driven by the tactical frame count, overrides the rendered battle camera and the listener, hides
    // the HUD and the cursor, swallows mouse input; never written into the sim.
    struct Cinematic {
        TswFiringShot shot;
        CameraShake shake;
        Letterbox letterbox;
        UnsyncedRandom rng;  // the unsynced generator (NoiseOffset draws), reseeded from the wall clock at init
        objects::ObjectId tsw = objects::kNoObjectId;
        SavedCamera<ui::TacticalCameraController> saved_camera;  // +0x2c8: the mode camera saved once at cinematic mode on
        int32_t clock = 0;  // shot clock of the frame being drawn
        bool enabled = true;                  // GameConstants In_Game_Cinematics
        float letterbox_height = 0.085f;      // GameConstants Camera_FX_Manager_Letterbox_Height
        uint32_t shots = 0, skipped = 0, completed = 0, shakes = 0;  // diagnostics
        // #462 the battle cam (battle_cam.hpp): Movie Mode, Cinematic View and b_camera_t on the same controller. A
        // shot start ends a running TSW shot and a TSW Fire ends the battle cam (0x2cbb80).
        BattleCam cam;
        bool cam_on = false;           // cinematic mode on for the battle cam (camera saved, letterbox, rate lock)
        uint32_t cam_serial = 0;       // BattleCam::serial() of the shot the clock runs for
        uint32_t cam_start = 0;        // tactical frame of that shot's start (shot clock 0)
        int32_t cam_clock = 0;         // its shot clock at the frame being drawn
        InterestingState interesting;  // #568 +0x360 / +0x368 / +0x370
        objects::ObjectId engine_object = objects::kNoObjectId;  // +0x318: the object whose engine loop plays (#564)
        objects::TypeIndex engine_type = objects::kNone;
        ui::KeySet cam_swallowed;      // keys the controller swallowed, hidden until released
        ui::KeySet cam_prev_down;      // the previous frame's keys down (key-up edges)
        // #572 the death path (0x39bdb0 -> 0x2cc940): the death clones seen so far (each may start one glory shot as it
        // appears) and the tactical frame of the last glory shot (+0x3a0; at most one every FPS x 5 frames).
        std::set<objects::ObjectId> glory_seen;
        uint32_t glory_frame = 0;
        bool glory_any = false;
    } cine_;
    void tsw_shot_begin(const TswCue& c, const sim::TacticalBattle& b, const objects::ObjectStore& st);
    void tsw_shake(const TswCue& c, const sim::TacticalBattle& b);
    void tsw_shot_end();      // End_Cinematic_Mode + letterbox out
    void cinematic_reset();   // a battle view starts / stops: everything off at once
    void cinematic_step();    // per frame after the sim: shot clock, timer end, letterbox slide
    void cinematic_input(ui::InputFrame& raw);  // §11.2 input skip rules (before the HUD / world routing)
    bool cinematic_camera(ui::CameraParams& cp);  // the shot's camera over the RTS params; false when no shot runs
    bool cinematic_hides_hud() const { return cine_.shot.active() || cine_.cam.active() || story_hides_hud(); }
    // The cursor is hidden unless the attract demo runs; [port] a GUI dialog with the focus (pause menu) shows it again.
    bool cinematic_hides_cursor() const { return (cine_.shot.active() || cine_.cam.active() || story_cam_.active() || story_lua_mode_ || story_present_.cinematic_mode()) && !demo_session() && !ui_.gui.has_focus(); }
    // #1105: the bars, then the story text column over them while they are up (game::story_text_over_letterbox).
    void draw_letterbox(ui::HudDrawList& dl, const ui::HudCanvas& canvas, uint32_t w, uint32_t h);
    float letterbox_level() const;  // the bars' level now: the TSW shot's or the story overlay's, the higher
    bool story_text_on_bars() const;  // the text column goes with the bars (draw_letterbox), not the story overlay
    // #462 the battle cam (app_cinematic.cpp).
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
    // story t13 (story_ui.hpp LinkedBattleOverlay): a story-linked battle's P11 input block; begun by begin_battle, stepped
    // by linked_ui_step, cleared by end_battle.
    LinkedBattleOverlay linked_ui_;
    void linked_ui_step();
    std::unique_ptr<GameSession> session_;
    commands::CommandRecording recording_;
    // Bink movies: the full-screen slot (intro / logos, Lua Play_Bink_Movie) and the HUD advisor loop slot.
    MovieSlot full_movie_, advisor_movie_;
    size_t movie_index_ = 0;
    static constexpr uint16_t kMoviePage = ui::kHudPageMovie;      // [port] the last image page: full-screen movie
    static constexpr uint16_t kAdvisorPage = ui::kHudPageAdvisor;  // [port] the one before: advisor loop (no GUI image page)
    uint32_t lua_seq_ = 0, lua_audio_seq_ = 0;  // presentation-log cursors (movie ops / audio ops)
    uint32_t lua_fx_seq_ = 0;     // cursor of the galactic Lua particle requests (galactic_lua_particles)
    uint32_t lua_planet_fx_ = 0;  // galactic Lua particles shown on planets
    bool next_movie();
    void stop_movies();
    ui::Vec2f advisor_offset() const;  // #725 CB_Movie_Offset + the advisor movie's Commandbar_Offset (app_hud.cpp)
    bool advisor_loop_shown() const {  // the advisor slot shows on the HUD, not in a story dialog's portrait
        return advisor_movie_.has_frame() && advisor_movie_.playing() && !(story_movie_ && story_page_ >= 0);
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
    const sim::BattleStats* battle_stats() const override;
    void menu_action(const ui::MenuAction& action) override;
    ScriptControl& control() override { return ctl_; }
    uint64_t frames() const override { return frames_; }
    double now_s() const override { return now_s_; }
    const GameUi& ui() const override { return ui_; }
    bool scroll_list_to(const std::string& dialog, const std::string& control, int32_t row) override;
    bool set_selected_row(const std::string& dialog, const std::string& control, int32_t row) override;
    bool menu_paused() const override { return paused_; }
    bool choice_open() const override { return choice_open_; }
    bool battle_end_open() const override { return battle_end_open_; }
    bool story_summary_open() const override { return story_summary_open_; }
    bool summary_auto_open() const override { return summary_auto_open_; }
    bool campaign_over() const override { return campaign_over_; }
    const ui::InfoScreens& info() const override { return info_; }
    const ui::EncyclopediaPanel& encyclopedia() const override { return ency_; }
    uint64_t encyclopedia_shown() const override { return ency_shown_; }
    const std::vector<ui::GalacticScreenText>& screen_text() const override { return screen_text_; }
    const std::vector<DisplayMode>& display_mode_list() const override { return display_modes_; }
    uint64_t holocron_updates() const override { return holocron_updates_; }
    size_t holocron_chapters() const override { return holocron_chapters_.size(); }
    bool market_open() const override { return market_.open(); }
    bool show_battle_end(const ui::BattleEndInfo& info) override { return screens_.show_battle_end(info); }
    void quit() override { flow_.on(ScreenEvent::Quit); }
    const std::vector<ui::HudUnit>& hud_units() const override { return hud_units_; }
    void hud_actions(const std::vector<ui::HudAction>& acts) override { handle_hud_actions(acts); }
    uint32_t hover_ship() const override { return hover_ship_; }
    int32_t hover_component() const override { return routed_.hover_component; }
    int32_t mouse_x() const override { return input_.mouse_x(); }
    int32_t mouse_y() const override { return input_.mouse_y(); }
    const ui::TargetingController& targeting() const override { return picks_.ability(); }
    const std::vector<uint32_t>& selection() const override { return orders_.selection(); }
    void clear_selection() override { orders_.set_selection({}); }
    void submit_command(commands::EventData ev) override { submit(std::move(ev)); }
    const ui::BuyUnitsState& buy() const override { return buy_; }
    const std::map<std::string, uint32_t>& bought() const override { return bought_; }
    uint64_t refused() const override { return refused_; }
    uint64_t reinforce_drops() const override { return reinforce_drops_; }
    const std::vector<ui::HudWaypointLine>& waypoints() const override { return hud_feed_.waypoints(); }
    const std::vector<ui::HudOrderQueue>& queues() const override { return hud_feed_.queues(); }
    uint32_t width() const override { return targets_.width; }
    uint32_t height() const override { return targets_.height; }
    const BattleView& battle_view() const override { return bview_; }
    ui::TacticalCameraController& battle_camera() override { return bview_.camera(); }
    const GalacticView& galactic_view() const override { return gview_; }
    ui::GalacticCameraController& galactic_camera() override { return gview_.camera(); }
    const render::DrawStats& draw_stats() const override { return draw_stats_; }
    bool full_movie_shown() const override { return full_movie_.has_frame(); }
    uint32_t selected_planet() const override { return selected_planet_; }
    void select_planet(uint32_t planet) override { selected_planet_ = planet; }
    uint32_t preview_planet() const override { return preview_planet_; }
    void set_preview_planet(uint32_t planet) override { preview_planet_ = planet; }
    uint32_t panel_preview() const override { return panel_preview_; }
    void set_panel_preview(uint32_t panel) override { panel_preview_ = panel; }
    const GameSession* session() const override { return session_.get(); }
    const CrcRegistry* crc_registry() override { return session_ ? &session_->host().crc_registry() : nullptr; }
    std::string check_save() override { return session_ ? session_->check_save() : std::string(); }
    const GameData& data() const override { return data_; }
    const Options& options() const override { return opt_; }
    const std::string& saves_dir() const override { return saves_dir_; }
    uint64_t saves_written() const override { return saves_written_; }
    uint64_t saves_loaded() const override { return saves_loaded_; }
    const std::string& loaded_save() const override { return loaded_save_; }
    const game::SkirmishMapCatalog* skirmish_catalog() const override { return skirmish_catalog_.get(); }
    bool skirmish_ended() const override { return skirmish_ended_; }
    const std::u32string& battle_place() const override { return battle_place_; }
    uint64_t auto_results() const override { return auto_results_; }
    bool attract_running() const override { return attract_.running(); }
    AttractController::Request attract_menu_opened(double now, bool force) override { return attract_.menu_opened(now, force); }
    const DemoCamStats& demo_stats() const override { return demo_stats_; }
    void reset_demo_stats() override { demo_stats_ = {}; }
    void cut_demo_shot() override { demo_shot_t0_ = -1.0; }
    bool demo_side_view() const override { return demo_side_view_; }
    void lose_focus_for_test() override { on_focus_lost(); }
    bool battle_cam_active() const override { return cine_.cam.active(); }
    ui::InputState input_;
    ui::InputRouter router_;
    ui::RoutedInput routed_;
    ui::OrderTranslator orders_;
    // the tactical world pick's model / sphere tests (HUD_GAPS §2.2, world_pick.hpp), refreshed by
    // world_pick_tests() for the current battle; Mouse_Collide_Override_Sphere_Radius per type.
    ui::WorldPickTests pick_tests_;
    std::vector<float> pick_radii_;
    // #804 the tactical world picks (pick_mode.hpp): ability target, reinforcement drop, beacon, bombing run,
    // bombardment, space special weapon; one at a time. While the ability pick runs the router gives it the presses, so
    // it reads the RAW frame through its own InputState (the world's input_ never sees those clicks).
    game::WorldPicks picks_;
    ui::InputState target_input_;
    std::vector<ui::GuiEvent> gui_events_;
    std::vector<ScriptStep> script_;
    size_t script_step_ = 0;
    uint32_t step_frames_ = 0;
    // the script run's notes, ok / failed flags, presentation holds and screenshot request (app_probe.hpp, #154)
    ScriptControl ctl_;
    uint32_t story_dialog_frames_ = 0;
    bool paused_ = false;     // pause menu
    // N1 / t09: saved games (save_games.hpp; the Save / Load dialogs, MenuAction SaveGame / LoadGame / DeleteSave).
    std::string saves_dir_;
    std::string loaded_save_;  // the file the current session was loaded from ("" = a new game)
    uint64_t saves_written_ = 0, saves_loaded_ = 0;
    uint64_t last_submit_frame_ = 0;
    uint64_t frames_ = 0;
    double now_s_ = 0.0;
    double fsr_last_s_ = -1.0;  // [port] FSR: now_s_ of the last frame (RecordOptions::frame_ms)
    float dt_ = 0.0f;
    uint32_t last_tick_ms_ = 0;
    uint32_t prev_tick_ms_ = 0;  // the tick before last_tick_ms_ (render interpolation period)
    Clock::time_point t0_ = Clock::now();
    // [port: Gabriel] video: the swap mode V-sync uses, the frame rate cap, the window's monitor refresh rate.
    ui::VsyncMode vsync_mode_ = ui::VsyncMode::Fifo;
    FrameLimiter limiter_;
    uint32_t refresh_hz_ = 0;
    uint64_t refresh_checked_frame_ = 0;
    // [port: Gabriel] advanced video: ambient occlusion and anisotropic filtering (anti-aliasing is the profile's anti_alias
    // mode: Off / SMAA / TAA / MSAA 2x / 4x / 8x). The detail levels and the soft shadow / heat / bloom checks reach the renderer in apply_detail_options (game_display.hpp, t10 / t11). world_view_: the last
    // frame's world (0 none, 1 galactic, 2 battle); a change restarts the TAA history.
    ui::AdvancedVideoSettings adv_video_;
    int world_view_ = 0;
    // #66 FrameEffectAlpha: requested by each battle-camera overview level change, drawn over the battle world.
    render::FrameFade frame_fade_;
    uint32_t fade_overview_seen_ = 0;  // the camera's overview_changes() at the last drawn battle frame
    // [port] the video options file (game_display.hpp VideoProfile): read at start, written on every Video / Advanced
    // video Apply in live play. detail_options_: the advanced detail options reach the renderer (live play, or a run
    // given --video-options; other smoke runs keep the renderer's defaults).
    VideoProfile video_profile_;
    std::string video_profile_path_;
    bool have_video_profile_ = false, detail_options_ = false;
    void print_upscaler_line();  // #107 / #108 (app_input.cpp)
    void save_video_options() {
        if (live_input() && !save_video_profile(video_profile_path_, video_profile_)) std::printf("video options: %s not written\n", video_profile_path_.c_str());
    }
    render::DrawStats draw_stats_;
    // the frame-time overlay and this frame's phase times (wall clock, presentation only).
    FrameOverlay overlay_;
    // [port: Gabriel, 2026-11-13] fleet / ship rename prompt (HudAction::Rename opens it; app_frame.cpp feeds and draws it).
    ui::RenamePrompt rename_;
    struct PendingRename {
        uint64_t tick = 0;
        std::string name;
    };
    std::map<uint32_t, PendingRename> pending_renames_;
    std::string_view displayed_object_name(const galactic::GalacticSim& galaxy, objects::ObjectHandle object) const;
    FrameTimes ft_;
    Clock::time_point frame_t0_{};
    uint64_t battles_seen_ = 0;
    // the skirmish map catalog (legacy docs/re/UI.md section 9), built once when the menus are set up (null before).
    std::shared_ptr<const game::SkirmishMapCatalog> skirmish_catalog_;
    // ---- P4 screens, panels, hotkeys, cursor, radar (second hosting pass) ----
    ui::GameScreens screens_;
    ui::InfoScreens info_;
    std::vector<render::FactionColor> faction_colors_;  // Factions.xml <Color> (FactionFiles.xml order)
    render::SimplifiedColors simplified_colors_;         // #468: GameConstants Player_Color / Enemy_Color (`on` per tick)
    std::optional<bool> battle_simplified_;              // #468: the flag the battle view's colours were last set for
    ui::HotkeyDispatcher hotkeys_;
    ui::CursorTable cursor_table_;
    ui::MouseCursor cursor_;
    bool cursor_ok_ = false;
    std::vector<ui::HudObjective> hud_objectives_;  // tactical objectives box (built per frame)
    ui::RadarSettings radar_settings_;
    ui::RadarImage radar_;
    ui::RadarEvents radar_events_;
    uint64_t radar_fog_uploads_ = ~uint64_t{0};
    RadarFeed radar_feed_;  // radar_feed.hpp: death / capture-point pings, story blips (host-side, read-only)
    std::vector<ui::RadarField> radar_fields_;  // space battle's asteroid fields (painted into the radar picture)
    bool radar_fields_built_ = false, radar_fields_dirty_ = false;
    static constexpr uint32_t kRadarTerrainSize = 128;
    std::vector<uint8_t> radar_terrain_;  // the land battle's passability picture (RGBA, 128 x 128, row 0 = south)
    bool radar_terrain_built_ = false;
    ui::EncyclopediaPanel ency_;
    // HUD_GAPS §2.2: the encyclopedia config (GameConstants) with the profile's IDC_DELAY_TOOLTIPS; the type of each recently
    // hovered object (the pop-up keeps drawing its shown_object() while fading out after the hover is lost).
    ui::TooltipConfig ency_cfg_;
    ui::HudConstants hud_consts_;  // GameConstants HUD values (hud_constants_from)
    uint32_t drag_flicker_seed_ = 1;  // #734 the drag box fill's flicker (UI only)
    // mcx4 t14 (banner 0x365150): set once at the battle's victory declare, shown until the battle ends.
    bool win_banner_set_ = false;
    size_t reserve_seen_ = 0;  // the local reinforcement pool's size last tick (CB_Flash_Count flash)
    std::map<int64_t, int32_t> capture_owner_seen_;  // capture point -> owner last frame (radar event)
    uint32_t pulse_activation_seen_ = 0;  // the last AbilityActivation serial turned into light effects
    std::u32string win_banner_;
    ui::Rgba8 win_banner_color_{};
    // The pop-up subjects kept while shown or hovered: the type, and a build pad's price (#1137, -1 otherwise).
    struct EncySubject {
        uint32_t id = 0;
        objects::TypeIndex type = objects::kNone;
        int32_t price = -1;
    };
    std::vector<EncySubject> ency_types_;
    // Gameplay options (IDD gameplay dialog). Kept between runs with the audio volumes, camera settings and key
    // bindings in game_options.txt (game_display.hpp OptionsProfile; live play only, app_options.cpp).
    ui::GameplaySettings gameplay_;
    ui::AudioVolumes audio_opts_;
    ui::SkirmishProfile skirmish_profile_;  // the local skirmish slot's faction / colour (the staging dialog's start)
    std::string tutorials_played_;  // #452: the profile's TutorialsPlayed ("" = New Campaign asks about the tutorial)
    std::string options_path_;
    std::vector<uint32_t> autofire_seen_;  // local objects already given their default autofire (sorted)
    void load_game_options();
    void save_game_options();
    void apply_gameplay_options();  // alternate mouse, game speeds
    // one apply hook per options page (options_pages.hpp): dialog Accept and profile load both call it.
    void apply_audio_page();     // volumes
    void apply_camera_page();    // FOVs, key bindings and the queue modifier
    void apply_gameplay_page();  // tooltips, camera tuning, gameplay options
    void queue_default_autofire(std::vector<commands::EventData>& cmds);
    bool map_shell_open_ = false;  // HUD_GAPS §4.2: map_shell shown (advanced planet map)
    bool planet_map_open_ = false;  // GALACTIC_DIALOGS §4: the FoC planet map (organiser's advanced_planetary button)
    ui::HeroPanel hero_panel_;
    std::vector<std::pair<uint32_t, objects::TypeIndex>> hero_types_;  // hero bar entries: object -> type (hover pop-up)
    bool story_controls_locked() const;  // the story's Lock_Controls state (FIXPASS_GALACTIC §2.2 gate)
    bool story_keys_swallowed() const;   // #1056: the overlay eats every key but Esc (0x44b3a0, byte 0x140a28c91)
    ui::BlackMarketPanel market_;
    ui::SabotagePanel sabotage_;
    ui::CorruptionPanel corruption_;
    ui::HackPanel hack_;
    ui::ShellSet panel_shells_;
    ui::ShellDrawer panel_drawer_;
    bool panel_shells_ok_ = false;
    std::vector<std::pair<uint32_t, uint32_t>> drag_moves_;  // galactic drag-to-move this frame (fleet, planet)
    // GRC 1.1: the galactic HUD's planet list (object ids, the HUD drag's over_planet index) and the move orders to
    // unrevealed planets the host dropped; SFXEvent_Planet_Revealed plays.
    std::vector<uint32_t> hud_planet_ids_;
    // Presentation-only cache for build_galactic_hud: rebuilt only when the sim tick or HUD filter/selection state changes.
    struct GalacticHudCache {
        const galactic::GalacticSim* sim = nullptr;
        uint64_t frame = UINT64_MAX;
        int32_t local_player = -1;
        uint32_t selected_fleet = 0;
        size_t snap_planets = 0;
        bool hero_filter = false;
        bool simplified_colors = false;
        std::vector<ui::GalacticPlanetInfo> planets;
        int64_t income = 0;
        int32_t pop = 0, pop_cap = 0;
    } gal_hud_cache_;
    std::vector<std::string> hud_structure_icons_;  // #1068 the organiser structure row's icons (GalacticHudFrame span)
    std::vector<ui::GalacticFleetSlot> hud_garrison_;  // #1083 the close-up board's garrison (GalacticHudFrame span)
    uint64_t hidden_moves_dropped_ = 0, reveal_sfx_ = 0;
    // HUD_GAPS feeds (presentation only): the tactical HUD units of the last build, the hovered ship (reticle owner kept
    // while the cursor is on its reticle, §1.1), its hard-point reticles (+ ship / index / kind of each), the reticle
    // texture table (GameConstants), the image-page resolver for the stand-alone reticle DDS, the flash start per
    // (ship, hard point) of the last attack / targeted-ability order on it (wall seconds, §1.3), the galactic hero roster,
    // the consumed Lua GUI_* calls (mods) and the HUD hit debug dump (ALAMO_HUD_HIT_DEBUG).
    struct HardPointRef {
        uint32_t ship = 0, index = 0;
        uint8_t kind = 0;
    };
    std::vector<ui::HudUnit> hud_units_;
    uint32_t hover_ship_ = 0;
    std::vector<ui::HudHardPoint> hud_hardpoints_;
    std::vector<HardPointRef> hud_hp_refs_;
    ui::ReticleTable reticles_;
    ui::GuiImageResolver hud_images_;
    std::map<uint64_t, double> hp_flash_;
    std::vector<ui::HeroEntry> galactic_heroes_;
    size_t gui_calls_seen_ = 0, gui_log_events_ = 0;
    uint64_t gui_calls_applied_ = 0, reticle_orders_ = 0, reticle_frames_ = 0;
    bool hud_hit_debug_ = false;
    // ALAMO_HUD_HIT_DEBUG=x,y: probe that fixed pixel instead of the cursor (smoke runs) and list the visible shells.
    int32_t hud_hit_px_ = -1, hud_hit_py_ = -1;
    int32_t hud_hit_last_ = -2;
    void hud_hit_dump(const char* where, int32_t component, int32_t px, int32_t py);
    uint64_t refused_ = 0;                                   // commands the session refused (submit)
    uint32_t last_fleet_sel_ = 0;  // galactic: the fleet selection of the last frame (organiser planet)
    uint32_t selected_planet_ = 0;        // galactic planet selection (object id, 0 = none)
    bool fleet_drag_active_ = false;      // galactic HUD fleet drag of the last frame (drag / drop sounds)
    std::vector<std::u32string> droid_rows_;  // Droid Log rows of the advisor lines shown in galactic mode
    std::vector<ui::Rgba8> droid_row_colors_;  // their colours (Droid_Date_Color, the line's, Droid_Seperator_Color)
    uint32_t drag_route_fleet_ = 0, drag_route_target_ = 0;  // the cached route's fleet / target planet ids
    std::vector<PlanetIndex> drag_route_;                    // its planets (fleet_drag_route)
    bool battle_end_open_ = false;        // battle-end screen shown: ticks held until Continue (presentation only)
    std::u32string battle_place_;         // the running battle's localized place (the battle-end screen's title line)
    int32_t load_intro_frames_ = 0;       // frames left before the blocking load runs (0 = none; presentation only)
    // #1250: the galactic camera's dolly into the fought battle runs (the sim held); its load screen opens when it ends.
    bool battle_dolly_ = false;
    PlanetIndex dolly_planet_ = kInvalidPlanet;
    bool dolly_space_ = false;
    uint32_t load_intro_shown_ = 0;       // frames presented since the load screen opened
    uint64_t load_open_tick_ = 0;         // sim tick at which the load screen opened ahead of the tactical push
    bool battle_view_pending_ = false;    // the load screen is up; BattleView::start runs once it has been presented
    bool skirmish_ended_ = false;
    SessionSpec pending_skirmish_;        // skirmish waiting for the buy-units screen
    ui::BuyUnitsState buy_;
    std::map<std::string, uint32_t> bought_;  // type -> count (skirmish purchases)
    struct AutoUnit {
        int32_t owner;
        objects::TypeIndex type;
        objects::ObjectHandle h;
    };
    std::vector<AutoUnit> auto_units_;  // the auto-resolve's forces when it started (losses = the ones gone after)
    std::vector<ui::HudWaypointLine> hud_waypoints_, world_waypoints_;  // #319 the feed's lines split: HUD [port] / 3D scene
    game::TacticalHudFeed hud_feed_;  // #802 the tactical HUD's battle feed (queue markers, path lines, wings, buttons)
    std::vector<game::HudObject> hud_objects_;  // the drawn objects handed to the feed (ascending id)
    // build_tactical_hud: the local player's non-empty Ctrl+N groups (key, ids), key order 1..9, 0
    std::vector<std::pair<uint8_t, const std::vector<objects::ObjectId>*>> hud_groups_;
    std::optional<sim::LiveBattleReadView> hud_battle_view_;  // #810 the feed's read view (its providers run in the frame build)
    uint64_t pause_toggles_ = 0;
    ui::CameraSettings camera_;         // FOVs / queue modifier from the options (camera and controls dialog)
    bool tactical_fov_set_ = false;     // the player changed the tactical FOV (else TacticalCameras.xml's applies)
    std::vector<DisplayMode> display_modes_;  // the display's modes (primary display, game_display.hpp)
    ui::WindowMode window_mode_ = ui::WindowMode::Windowed;  // UI5 t01 / [port: Gabriel] Options > Video > Display Mode
    bool windowed() const { return window_mode_ == ui::WindowMode::Windowed; }
    DisplayMode applied_mode_{};  // the mode apply_display last set (restored when Fullscreen regains the foreground)
    std::wstring fullscreen_restore_device_;
    // [port: Gabriel] Options > Video > UI Scale in percent (live play: the profile's, 100 at first start); 0 in scripted /
    // smoke / benchmark runs, which keep the original fitted UI so their captures do not depend on the window size.
    int32_t ui_scale_ = 0;
    void resize_ui();  // the GUI, both HUDs and the side panels to the game area at ui_scale_
    // [port: Gabriel 2026-12-08] Options > Video > Widescreen: off (the default in live play) keeps the game in a 4:3 area
    // centred in a wider window, black bars at the sides; on, or any scripted / smoke / benchmark run, fills the window.
    bool widescreen_ = true;
    GameViewRect view() const { return game_view_rect(win_.width(), win_.height(), widescreen_); }
    void rebuild_targets();  // the frame targets and the UI canvas to view()
    uint64_t video_applies_ = 0;
    bool menu_dialog_open() const override;  // the in-game menu or one of its option / save / load / quit dialogs is open
    uint32_t sell_object_ = 0;          // #477: the object whose tactical_sell button is open (0 = none)
    uint32_t palette_unit_ = 0;         // #296: the unit whose ability palette is open (0 = none)
    ui::Vec2f palette_px_{};            // #296: the pixel of the right click that opened it
    // #664 generic_flytext (0x2de390): the local player's kill-bounty texts, by battle frame; a record outside its 60
    // frames (or from an earlier battle, whose frames restart) is dropped when the HUD frame is built.
    struct FlyTextRecord {
        Vec3 at{};
        uint32_t start = 0;
        std::u32string text;
    };
    std::vector<FlyTextRecord> fly_texts_;
    std::vector<ui::HudFlyText> fly_hud_;
    // cu9g t03 (HUD_GAPS §9.4 - §9.6): the land bombing-run pick (HUD +0x20b2, picks_): toggled by the b_special_weapon
    // click and the super-weapon hotkey; the world's next left click on a valid point sends command 28. The space
    // special weapon's aim (b_special_weapon in space / hotkey 22) is a pick too.
    // The local player's space special weapon (a ready one first): a SPECIAL_WEAPON object (icon = Special_Weapon_Index)
    // or a station with a special-weapon hard point (icon 2); kNoObjectId when none.
    // `pointer` = the aim pointer index, `station` = a station's special-weapon hard point (#431).
    // `skip_stations`: hotkey 22's scan (0x63f00 case 0x16 reaches SPECIAL_WEAPON objects only).
    objects::ObjectId space_weapon(int32_t& icon, float& readiness, int32_t* pointer = nullptr, bool* station = nullptr,
                                   bool skip_stations = false) const;
    void galactic_home();         // #295: the galactic Home key (0x3d2330)
    uint32_t home_planet_ = 0;    // its cached planet (HUD +0xf80), a planet object id; 0 = not found yet
    void space_weapon_toggle(bool hotkey = false);
    std::optional<render::JamBlob> bombing_blob_;  // the green / red terrain blob under the cursor while targeting
    std::vector<render::JamBlob> ability_rings_;   // #1280 the land ability rings of the running ability pick
    uint64_t bombing_commands_ = 0, bombing_cancels_ = 0, bombing_invalid_clicks_ = 0;
    bool bombing_run_ready() const;  // 0x312570's `ready`: controls not locked and the local run available
    void bombing_toggle();           // 0x2e7950 (cancel = 0): start (Select_Target SFX) or cancel (Cancelled SFX)
    void bombing_end(bool cancel_sfx);
    void strike_cancelled(bool bombard);  // a bombing-run / bombardment pick's cancel: blob off, the faction's cancel SFX
    // #717 the land orbital-bombardment pick (HUD +0x2ae6), toggled by pb_switch (0x2e7bc0): on plays the bombarding ship
    // type's SFXEvent_Bomb_Run_Select_Target (retail's +0x1360 read), a cancel the local faction's SFXEvent_Bombard_Cancelled.
    // It shares bombing_blob_ and the strike counters with the bombing-run pick (one pick at a time).
    bool bombard_shown() const;
    void bombard_toggle();
    void bombard_end(bool cancel_sfx);
    // #718 the deathstar_switch press (0x2f4e90 -> 0x2f4f30 -> 0x42b8d0): once per battle (HUD +0x2040, reset with the battle).
    bool tsw_pressed_ = false;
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
    std::vector<ui::HudFleetGoal> fleet_goals_;  // [port: Gabriel] #179 move preview of the aimed move
    int32_t wing_last_ = -1;           // wing selected last and when (double press -> camera)
    double wing_last_s_ = -1.0e30;
    bool interface_hidden_ = false;    // ToggleInterface key (byte 0x140b3069b)
    bool objectives_hidden_ = false;   // MissionHolocron key in a battle [port]
    uint32_t tether_id_ = 0;           // CameraTether key (#430): the object the camera follows, 0 = none
    // [port] Tactical 360 selection focus (Ctrl+Space) / smooth follow (ScrollLock) & Ctrl+Space vs MovieMode key-up guard.
    std::vector<uint32_t> follow_ids_;
    game::SpaceFocusLatch space_focus_latch_;
    bool focus_selection_requested_ = false;
    void focus_selection(bool frame_distance);
    double beacon_last_s_ = -1.0e30;   // wall time of the last beacon (BeaconPlaceDelay)
    float beacon_delay_s_ = 5.0f;      // GameConstants BeaconPlaceDelay (ms) / 1000
    std::optional<render::JamBlob> reinforce_blob_;  // the drop-point preview blob (green valid / red invalid)
    std::optional<game::SetupDrag> setup_drag_;      // #1291 the held land setup-phase drag (app_input)
    bool setup_drag_valid_ = false;                  // #1291 its drop point is not fogged for the owner (0x3bd840)
    uint32_t setup_tinted_ = 0;                      // #1281 the unit carrying the invalid-drag tint (0 none)
    // #731 the reinforcement-point region rings (ui::ReinforceRegions, docs/re/REINFORCE_REGION.md): this frame's rings,
    // drawn with the selection circles.
    ui::ReinforceRegions reinforce_regions_;
    std::vector<ui::SelectionBlob> region_blobs_, scene_selection_blobs_;
    std::vector<std::pair<std::string, float>> region_types_;  // per type: Reinforcement_Region_Blob_Name, _Enabling_Radius
    // #731 the ground colour tints (ui/ground_tint.hpp): per unit the surface last seen; per type whether it names SurfaceFX.
    void step_ground_tints(const sim::TacticalBattle& b);
    std::map<uint32_t, uint32_t> tint_surface_;
    std::vector<uint8_t> surface_fx_types_;
    uint64_t reinforce_invalid_clicks_ = 0, beacons_placed_ = 0, hotkey_abilities_ = 0;
    // P1 move acknowledgement (legacy docs/re/P1_DOUBLE_CLICK_MOVE.md §2.3): GameConstants values by ui::AckEffect / ui::AckRadar index.
    std::array<std::string, 4> ack_fx_{};
    std::array<std::string, 3> ack_radar_{};
    float ack_scale_land_ = 1.0f, ack_scale_space_ = 5.0f;  // GUI_Move_Acknowledge_Scale_Land / _Space
    uint64_t move_acks_ = 0, move_ack_kills_ = 0, move_acks_drawn_ = 0;
    void move_ack(const ui::MoveAck& a);
    // legacy docs/re/P1_CAMERA_INPUT.md §3.1 options -> CameraTuning (live play only; smoke / replay runs keep `t`).
    bool live_input() const { return opt_.smoke.empty() && !opt_.hidden && !opt_.bench.active(); }
    ui::CameraTuning option_tuning(ui::CameraTuning t) const;
    void apply_camera_tuning();
    // ency_cfg_ (GameConstants + IDC_DELAY_TOOLTIPS) to the encyclopedia, the galactic / tactical HUDs and the shell panels.
    void apply_tooltip_config();
    uint64_t reinforce_drops_ = 0;
    // Information screens fed from the sim (game_info.hpp): holocron history, story cursor, campaign tallies.
    Holocron holo_;
    size_t story_cursor_ = 0;
    bool summary_completed_ = false;
    BattleTally tally_;
    bool campaign_over_ = false;
    // the campaign end screen may come (no message box, no Bink open, no hint text or encyclopedia pop-up up).
    bool end_screen_clear() const;
    // the advisor slot plays Light_Loop for a hint text / encyclopedia pop-up (light_loop_step); a failed open is
    // not retried.
    bool light_loop_ = false, light_loop_failed_ = false;
    bool light_loop_held() const;
    void light_loop_step(bool popup);
    bool choice_open_ = false;
    // GALACTIC_DIALOGS §1 battle prompt: the banner (pending_battle_shell / story_pending_battle_shell) fed through
    // GalacticHudFrame::battle while choice_open_; its clicks are HudAction BattleBegin / BattleAutoResolve.
    struct BattlePrompt {
        PlanetIndex planet = kInvalidPlanet;
        bool land = false;
        bool story_pending = false;   // §1.4 single-button shell (story lock): no Auto-Resolve
        double vote_deadline = 0.0;   // #472: "overwhelming odds" answers by itself at this time (now_s_; 0 = never)
        bool vote_auto = true;        // that answer
        bool linked = false;          // a LINK_TACTICAL record's P13 banner (Begin = GameSession::begin_linked)
        std::u32string title;         // "<planet>: SPACE / PLANETARY BATTLE IMMINENT!" (log; the ui composes its own)
        std::u32string planet_name;
        BattleForceSummary left, right;  // graph_left = the local player's force, graph_right = the enemy's
    } prompt_;
    // §3.1: the local player's Auto-Resolve choice waiting for its conflict-log entry; the log cursor for result lines.
    bool auto_pending_ = false;
    PlanetIndex auto_planet_ = kInvalidPlanet;
    size_t ar_log_seen_ = 0;
    bool battle_end_auto_ = false;    // the open battle-end screen follows an auto-resolve
    // §2 mission holocron. The list itself is sim state (sim::StorySession::holocron, GALACTIC_DIALOGS §2.8); here the
    // presented adds (Story_Dialog events, oldest first; presentation log only), the loaded story dialog scripts and the
    // summary's selection (a record id, 0 = the first row) and rows (record ids); the b_story_arc_g flash.
    struct HolocronChapter {
        std::string dialog, tag;
        int32_t chapter = -1;
        uint64_t id = 0;
    };
    std::vector<HolocronChapter> holocron_chapters_;
    StoryDialogCache story_scripts_;
    StoryScriptLoads story_loads_;
    uint64_t summary_entry_ = 0;
    std::vector<uint64_t> summary_rows_;
    bool holocron_flash_ = false;     // b_story_arc_g flashes until the summary is opened
    bool story_summary_open_ = false; // IDD_STORY_SUMMARY_DIALOG open: ticks held (the summary's galactic pause, §2.2)
    // [port: Gabriel, 2026-11-13] a new campaign opens the mission holocron (story summary) by itself once its first
    // chapter is added (retail only flashes b_story_arc_g). Cleared when it opens or when no chapter came early on.
    bool summary_auto_open_ = false;
    // Screen-text lines (§2.1 transmission line, white; §3.1 auto-resolve result, red) [port: printed and kept until a ui
    // screen-text widget takes them].
    struct ScreenLine {
        std::u32string text;
        ui::Rgba8 color;
        double at = 0.0;
    };
    std::vector<ScreenLine> screen_lines_;
    std::vector<ui::GalacticScreenText> screen_text_;  // this frame's feed (GalacticHudFrame::screen_text points here)
    uint64_t screen_line_count_ = 0, holocron_updates_ = 0, prompts_story_ = 0;
    uint64_t linked_banners_ = 0, linked_dialog_skips_ = 0;  // story t13
    void open_battle_prompt(const galactic::GalacticSim& g, const galactic::ConflictInfo& c);
    void open_linked_banner(const galactic::GalacticSim& g, const sim::CampaignBattles::LinkedRecord& r);  // story t13
    std::string representative_icon(std::span<const objects::ObjectHandle> units, bool hero_filter = false) const;
    void planet_status(const galactic::GalacticSim& g, PlanetIndex row, ui::GalacticPlanetInfo& out) const;  // ui4 t03
    bool local_benefits_from_corruption(const galactic::GalacticSim& g) const;  // the local faction's flag
    // ui4 t04 (GALACTIC_PLANET_MAP): the planet map. planet_map_allowed = the open rules of §1.1 for the selected planet
    // (`foreign` = the foreign-view flag); set_planet_map opens / closes it; planet_map_feed fills the HUD's map data.
    bool planet_map_allowed(bool& foreign) const;
    void set_planet_map(bool open);
    void planet_map_feed(ui::GalacticPlanetMap& m);
    // §3.2 the UI markers and world width of a planet type's land map, read on the first open [port: retail reads every
    // planet's at boot] and kept for the session.
    const game::PlanetMapMarkers& planet_map_markers(objects::TypeIndex planet_type);
    std::map<objects::TypeIndex, game::PlanetMapMarkers> planet_map_markers_;
    uint32_t planet_map_planet_ = 0;  // the planet the map was opened for (another selection closes it)
    struct MapMarkerSent {
        int32_t sent = -1, before = -1;  // the marker sent, the sim's marker when it was sent
    };
    std::map<uint32_t, MapMarkerSent> map_marker_sent_;  // SetMarkerID sent while the map is open, by object
    mutable std::vector<std::string> corruption_planet_icons_;  // GameConstants Corruption_Planet_Icon
    mutable bool corruption_icons_loaded_ = false;
    bool hero_filter_ = false;  // b_filters3 on (GalacticHud::filter_bits, last build)
    void answer_battle_prompt(bool auto_resolve);
    void auto_resolve_result(const galactic::GalacticSim& g, const galactic::ConflictLogEntry& e);
    void add_holocron_chapter(const StoryDialogMeta& meta, size_t lines);
    void screen_line(std::u32string text, ui::Rgba8 color);
    // #45 t08: the key's MasterTextFile entry, else `fallback` as a port string (port_text).
    std::u32string txt(std::string_view id, std::u32string_view fallback) const;
    // #45 t08: text the port adds (no retail key), pseudo-localised like the table (ui::TextDatabase::port_text).
    std::u32string port_text(std::u32string_view english) const;
    std::u32string faction_label(int32_t player) const;
    uint64_t choices_ = 0, auto_resolves_ = 0, story_dialogs_ = 0, ency_shown_ = 0, retry_boxes_ = 0, story_cues_ = 0;
    uint64_t tactical_auto_resolves_ = 0, auto_results_ = 0;
    bool story_movie_ = false;  // the advisor slot plays a story dialog's MOVIE
    // mcx4 t14 (legacy docs/re/AUDIO.md §9.7 step 5): the intro speech line whose Tactical_Intro_Command_Bar_Movie_Name holds the
    // advisor slot ("" none); intro_movie_speech_done ends the movie when that line ends.
    std::string intro_movie_line_;
    void intro_movie_speech_done(const std::string& event);
    // L1/S4 wave 1 (story_ui.hpp): the local player's UI notifications for the story (StorySession::notify_ui through the
    // command stream); zoom_planet_ = the planet of the last zoom_to_planet; battle_plots_ = the running battle's tactical
    // plots file (the STORY_MISSION_LOST name); story_ui_sent_ = notifications submitted.
    StoryUiFeed story_ui_;
    uint32_t zoom_planet_ = 0;
    // #1022 (0x3d5050): the zoomed planet whose slot-0 fleets were last consolidated (0 = none, reset by a zoom out).
    uint32_t consolidated_zoom_ = 0;
    std::string battle_plots_;
    uint64_t story_ui_sent_ = 0;
    void story_ui_step();
    bool tactical_story() const;  // a battle runs with a tactical plot set (battle-screen notifications go there)
    // Story reward media (story_reward_media): fired-log cursors of the galactic plot sets (by set index) and of the
    // tactical plot set (reset when the tactical model or the battle count changes); movies / speeches started.
    std::vector<size_t> reward_cursor_;
    const void* reward_tac_model_ = nullptr;
    uint64_t reward_tac_battle_ = 0;
    size_t reward_tac_cursor_ = 0;
    uint64_t reward_movies_ = 0, reward_speeches_ = 0;
    void story_reward_step();
#ifdef ALAMO_SIM_HAVE_STORY
    void load_story_campaign(const sim::StoryLoadCampaign& lc);  // LOAD_CAMPAIGN replaces the running game
#endif
    uint32_t story_campaign_loads_ = 0;  // campaigns started by LOAD_CAMPAIGN (smoke / test count)
    // the story presentation rewards (app_story_present.cpp): the presenter, its hooks, what lua_presentation passes on,
    // the per-frame step and the text / hint drawing (the rest of the group's overlay builders are added there).
    StoryPresenter story_present_;
    const void* story_present_story_ = nullptr;  // the story session the presenter state belongs to
    void story_present_setup();
    bool story_present_restore();  // the loaded save's presenter state
    void story_present_reward(const lua::StoryFired& f, uint8_t mode);
    void story_present_lua(const lua::PresentationEvent& e);
    void galactic_lua_particles(const lua::PresentationLog& log);  // app_session.cpp
    void story_present_frame();
    std::u32string owner_label(int32_t player) const;  // a planet owner's name in the changed-hands line
    void story_advisor_frame();  // the periodic advisor hint (6.4) and the hint sound cue
    // The faction's advisor hint ids for one mode (the clock itself: StoryPresenter::advisor_step).
    uint8_t advisor_hints_mode_ = 255;  // the mode advisor_hints_ was loaded for (the hint clock: StoryPresenter::advisor_clock)
    std::vector<std::string> advisor_hints_;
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
    std::set<int32_t> story_flashed_;  // components whose runtime flash the presenter set
    // ui2 t03 / t04 / t05 (app_story_camera.cpp): the script's fade, bars, cinematic camera and RTS camera moves.
    ScreenFade story_fade_;
    ScreenLetterbox story_box_;
    ScriptCamera story_cam_;
    bool story_lua_mode_ = false;  // Start_Cinematic_Mode .. End_Cinematic_Mode
    struct ScriptMoves {
        bool scroll = false, follow_on_arrival = false, following = false, rotate = false;
        ui::Vec3 target;
        int32_t follow_object = -1;
        float yaw0 = 0.0f, dyaw = 0.0f;
        double t0 = 0.0, duration = 0.0;
    } story_moves_;
    OverlayClock story_clock_;          // #998: the bars / scroll / rotation clock (stands still under a modal dialog)
    RewardScroll story_reward_scroll_;  // #998: SCROLL_CAMERA's move
    double story_game_seconds() const;
    Screen story_fx_screen_ = Screen::Menu;
    uint64_t story_fx_battle_ = 0;
    const GameSession* story_fx_session_ = nullptr;  // the session of the last mode check (a load's new one keeps its text)
    void story_script_event(const lua::PresentationEvent& e);
    // mcx6 t05 (app_session.cpp; script_cinematics.hpp): the story script's cinematic object calls of the running battle ->
    // GameSession::script_cinematics (hides) and the audio host (arrival / engine fly-by sounds); reset per battle.
    void script_cinematic_event(const lua::PresentationEvent& e);
    void script_cinematic_frame();
    const void* cine_battle_ = nullptr;
    uint32_t cine_frame_ = 0;
    void story_script_mode_check();
    void story_script_frame();
    // #1014: the fade and bars in the "game" chunk; a loaded game's bytes wait for the mode check on the screen the save
    // comes back to (the battle for a save taken in one, else the galactic map).
    void story_overlay_write(ByteWriter& w) const;
    void story_overlay_restore(const std::vector<uint8_t>& bytes);
    std::optional<std::vector<uint8_t>> story_overlay_pending_;
    Screen story_overlay_screen_ = Screen::Galactic;
    // #998 (story_ui.hpp battle_start_overlay): a story-linked battle's start fade / bars, set by begin_battle and applied
    // by the mode check once that battle's screen is up (after the #1014 restore of a loaded game).
    std::optional<BattleStartOverlay> story_start_pending_;
    uint64_t story_start_battle_ = 0;  // battles_seen_ of the battle it belongs to
    // Play_Lightning_Effect bolts (battle frames, 30 per second) and the Enable_Fog / Enable_Distance_Fog switches.
    struct StoryLightning {
        std::string name;
        ui::Vec3 start, end;
        uint32_t from = 0, to = 0;
    };
    std::vector<StoryLightning> story_lightning_;
    bool story_fog_master_ = true, story_fog_distance_ = true;
    void story_camera_commands();
    void build_story_fade(ui::HudDrawList& dl, const ui::HudCanvas& canvas, uint32_t w, uint32_t h) const;
    uint32_t story_frame() const;
    bool story_object_frame(int32_t id, ObjectFrame& out) const;
    ScriptPose story_rts_pose() const;
    bool story_camera_view(ui::CameraParams& cp) const;
    bool story_hides_hud() const;
    int32_t story_page_ = -1;   // ui ask 11: the GUI image page the story movie fills (the dialog portrait), -1 none
    void galactic_screens();
    void open_holocron(ui::InfoPage page) override;
    void open_story_summary() override;
    void show_campaign_end(bool victory) override;
    // #725: the campaign-end movie chain (game::campaign_end_movie_chain), the next one opened as the full-screen movie ends.
    std::vector<game::CampaignEndMovie> end_movies_;
    void next_end_movie();
    void build_encyclopedia(ui::HudDrawList& dl, const ui::HudCanvas& canvas);
    void build_closeup_planet_popup(ui::HudDrawList& dl, const ui::HudCanvas& canvas);  // #1030
    // #1030 (0x2e2910 [H]): the planet pop-up's state on top of encyclopedia_entry - the owner emblem, the "$ %d" income,
    // the destroyed text, the space / land pip rows in the owner colour.
    void planet_popup_state(const galactic::GalacticSim& g, PlanetIndex pi, ui::EncyclopediaEntry& e) const;
    // #1030 (0x2f0af0 [H]): a hovered map weather icon's pop-up key, kEncyWeatherKey | the planet's id.
    static constexpr uint32_t kEncyWeatherKey = 0xC0000000u;
    // #724 (0x2e0c20 [H]): a hovered corruption choice button's pop-up key, kEncyCorruptKey | the option index; the
    // entries are the open corruption panel's CorruptionOption::tooltip (build_panels).
    static constexpr uint32_t kEncyCorruptKey = 0xB0000000u;
    // #724 (0x2e0c20 [H]): a hovered status-row g_corruption_icon's pop-up key, kEncyCorruptIconKey | the planet's id.
    static constexpr uint32_t kEncyCorruptIconKey = 0xA0000000u;
    std::optional<ui::EncyclopediaEntry> corruption_icon_entry(uint32_t planet_id) const;
    ui::Rgba8 corrupt_side_rgba(const galactic::GalacticSim& g) const;
    static std::u32string ency_text(const ui::TextDatabase& text, std::string_view id);
    std::vector<ui::EncyclopediaEntry> corrupt_tips_;
    // P4 host: the FoC galactic panels follow GameSession::special_dialog() (opened by a SpecialDialog event of the local
    // player); panel_preview_ = a presentation-only black-market preview of the smoke (no sim dialog, clicks ignored).
    uint32_t panel_kind() const;
    uint32_t panel_preview_ = 0;
    uint64_t special_shown_ = 0;  // #71 t08 / t01: the SpecialDialog::frame of the pick dialog on screen
    uint32_t preview_planet_ = 0;
    uint64_t special_sfx_ = 0, special_msgs_ = 0, activations_ = 0;
    void galactic_message(std::string_view id);  // a message-callback text as a white screen-text line
    void announcer_feedback();                   // ui4 t08
    uint64_t announcements_ = 0;                 // announcer events played
    int32_t prev_pop_used_ = 0;                  // population used at the last tick (pop-cap announcer)
    // (planet, queue) -> the queue head's start frame and remaining seconds last seen (build countdown speech)
    std::map<std::pair<uint32_t, uint32_t>, std::pair<int32_t, float>> countdown_speech_seen_;
    double last_approach_s_ = -1e9;              // wall clock of the last enemy-approach announcement
    uint64_t build_refusals_ = 0;  // clicks on greyed galactic build pads (negative feedback)
    // #471: the fleet / land tooltip summary of a hovered stack (key: a fleet's id, or kEncyLandKey | a planet's id).
    // Above every object id the sim hands out (ids count up from 1) and apart from the build pads' 0xE0000000 type keys.
    static constexpr uint32_t kEncyLandKey = 0xD0000000u;
    std::optional<ui::EncyclopediaEntry> fleet_summary_entry(uint32_t key) const;
    bool own_fleet(uint32_t fleet_id) const;  // the live fleet with this id is the local player's
    const galactic::FleetState* find_fleet(uint32_t fleet_id) const;  // the live fleet with this fleet object id
    bool activate_special_fleet(uint32_t fleet_id, uint32_t planet_id);  // #455
    int32_t type_ranking(uint32_t type) const;  // the type's Ranking_In_Category (0 when out of range)
    // #455: the drag rows of one fleet for one galaxy frame (the provider runs per visible planet every build).
    struct DragRowCache {
        uint32_t fleet = 0;
        int32_t frame = -1;
        std::vector<std::pair<uint32_t, std::optional<ui::GalacticSpecialAbility>>> rows;  // planet id -> row
    };
    DragRowCache drag_rows_;
    std::optional<ui::GalacticSpecialAbility> drag_special_row(uint32_t fleet_id, uint32_t planet_id) const;
    // OI host: main-menu attract demo (attract_mode.hpp), audio flags, fast forward.
    AttractController attract_;
    int32_t last_mouse_x_ = 0, last_mouse_y_ = 0;
    uint64_t attract_runs_ = 0, fast_toggles_ = 0;
    bool attract_step(const ui::InputFrame& raw);  // idle clock, idle pause, map cycle (wall time); true: a new map started
    bool start_attract_map() override;
    void stop_attract() override;    // a real game starts / credits / exit: the demo session ends (the dialogs stay)
    void open_main_menu();  // IDD_MAIN_MENU_DIALOG + menu music; starts / cycles the attract demo (0xc58e0)
    void show_menu_after_intro();
    void demo_camera();     // [port] stand-in for the in-game "interesting object" cinematic camera
    // First main-menu open (legacy docs/re/MAIN_MENU_BACKGROUND.md §2 step 6): a black full-screen rect, opaque until the demo battle has
    // ticked 4 frames, then fading out over 2000 ms. 0 none, 1 waiting for the demo, 2 fading.
    int fade_state_ = 0;
    double fade_t0_ = 0.0;
    bool first_menu_ = true;
    double demo_shot_t0_ = -1.0;  // [port] demo camera: current shot start (wall s), shot counter, followed object
    uint32_t demo_shots_ = 0;
    game::SaliencyWeights saliency_;  // GameConstants Saliency_* (the demo camera's interesting-object pick)
    objects::ObjectId demo_target_ = 0;
    // Playtest 3 t14: the stand-in camera keeps a side view of the followed hull (attract_mode.hpp, demo_shot_yaw_deg).
    // demo_stats_ counts, per rendered demo frame, how often the followed hull / the hulls near the look-at point are seen
    // nose-on or tail-on (|cos| of view direction vs facing > 0.866 = within 30 degrees) and the longest run of such frames of
    // the followed hull; the skirmish smoke prints and checks them. Presentation only.
    bool demo_side_view_ = true;
    float demo_yaw_ = 0.0f;
    DemoCamStats demo_stats_;  // app_probe.hpp
    // OI host: the attract demo session runs behind the main menu (screen() stays Menu; its battle world is drawn under the
    // menu dialogs without the tactical HUD).
    bool demo_session() const override { return session_ != nullptr && session_->spec().attract; }
    void audio_flags();
    // [port] The story scripts' Lua errors and notes (StorySession::lua_messages) to stderr as they appear: retail
    // writes its script errors to the log, and a mod's broken script is otherwise silent here.
    void story_lua_log();
    size_t story_lua_seen_ = 0;
    // The Lua cinematic camera is up: retail's cinematic controller active in state 4 (Start_Cinematic_Camera 0x2ccd80),
    // the one camera that skips the audio fog test (#327 t01).
    bool presentation_cinematic() const;
    void special_feedback();
    std::vector<ui::HudPanel*> panels() { return {&hero_panel_, &market_, &sabotage_, &corruption_, &hack_}; }
    void handle_screen_actions(const std::vector<ui::ScreenAction>& acts);
    void handle_hud_actions(const std::vector<ui::HudAction>& acts);
    // #803: the host state game::plan_hud_action reads, and the host requests it returns.
    game::HudActionContext hud_action_context();
    std::vector<uint32_t> action_selection_;
    std::vector<game::HudObject> action_objects_;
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
    void toggle_pause();
    void open_buy_units(const SessionSpec& spec);
    // A land skirmish map? Its catalog kind (mini 01) when the map is cataloged, else the old name rule ("_LAND" in the name).
    bool skirmish_map_is_land(const std::string& map) const;
    // Planet type shown for battle planet row `p`: in a skirmish the map's planet (skirmish_map_planet_type, [port]),
    // else / when the map names none the row's own type.
    uint32_t display_planet_type(const galactic::GalacticSim& g, PlanetIndex p) const;
    void update_display_rate(bool force);
    void set_present_mode(rhi::PresentMode m);
    // [port: Gabriel 2026-11-13] apply_display_mode for the current window_mode_ (logged as "video: ..."), remembered for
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
    int32_t galactic_faction_icon(const galactic::GalacticSim& g, int32_t player) const;
    ui::Rgba8 faction_rgba(const galactic::GalacticSim& g, int32_t player, bool text, ui::Rgba8 fallback) const;
    // #468 (0x33e340 [H]): IDC_SIMPLIFIED_FACTION_COLORS, or the local player is a story tutorial player (TUTORIAL_PLAYER);
    // the colours in force (simplified_colors_ with `on` set). Off without a local player.
    bool simplified_colors_now() const;
    // #727 the space reinforcement grid now (ui::space_reinforce_overlay_shown of SpaceReinforceFeedbackOnlyWhileDragging,
    // the Classic reinforcement list i_main_reinforce and the pending drop point).
    bool space_reinforce_overlay_now() const;
    render::SimplifiedColors simplified_colors() const {
        render::SimplifiedColors c = simplified_colors_;
        c.on = simplified_colors_now();
        return c;
    }
    // pushes simplified_colors_now() to the galactic view (palette, routes) and, outside skirmish, the battle view.
    void sync_simplified_colors();
    void planet_icons(const galactic::GalacticSim& g, PlanetIndex row, ui::GalacticPlanetInfo& out, uint32_t vis_mask,
                      std::span<const uint32_t> orbit_fleets) const;
    ui::PlanetInfoData planet_info_data(const galactic::GalacticSim& g, PlanetIndex row) const;
    void show_auto_resolve_end(const galactic::ConflictLogEntry& e);  // ui ask 10: the battle-end screen after an auto-resolve
    void build_panels(std::vector<ui::HudDrawList>& lists);
    void update_cursor(ui::HudDrawList& dl);
    ui::CreditsRoll credits_;            // the front end's credits roll (ShowCredits)
    uint32_t tooltip_trigger_fleet_ = 0;  // the fleet / land stack whose fleet_tooltip / land_tooltip fired last
    void show_credits();
    void end_credits();          // the roll ended or was skipped: stops the Credits movie, back to the main menu
    bool credits_movie_ = false;  // the Credits movie behind the roll is open
    void fill_cursor_hover(ui::CursorContext& c);  // hovered object -> cursor context (battle)
    void update_radar();
    void corruption_speech_feedback();  // #62 t05
    size_t corruption_speech_seen_ = 0;  // CampaignBattles::corruption_speech read position (reset per session)
    // #331 the galactic mode's External Hologram (external_hologram.hpp): the corruption success / failure line with its
    // Bink talking head on the advisor slot. hologram_step runs it every galactic frame; hologram_ticket_ = its line's
    // speech queue ticket, hologram_movie_ = the advisor movie it opened ("" none).
    game::ExternalHologram hologram_;
    uint32_t hologram_ticket_ = 0;
    std::string hologram_movie_;
    void hologram_step();
    void hologram_reset();
    ui::RadarFieldPaint radar_world_box() const;  // the top tactical mode's bounds (unset: RadarFieldPaint's default box)
    void build_radar_terrain();                   // radar_terrain_ for the current battle (#69 t04)

    // ---- BM2a benchmark mode (app_benchmark.cpp, benchmark.hpp) ----
    // Loading: the save is loading / its load screen is up; Settling: gameplay frames until settle_frames settled ones in a
    // row (the sim holds); Measuring: the measured ticks; Done: finished or failed (run() leaves its loop).
    struct BenchState {
        enum class Phase : uint8_t { Loading, Settling, Measuring, Done } phase = Phase::Loading;
        FixedFrameClock clock{1};
        uint32_t settled_run = 0, unsettled_run = 0;
        uint64_t warmup_frames = 0, unsettled = 0, excluded = 0, rt_ticks = 0, start_tick = 0;
        uint64_t settled_seen = 0, forced = 0, taa_discarded = 0;  // BM2b: settled measured frames, forced redraws, TAA undos
        bool counted = false, ticked = false, tick_missed = false;  // the last frame: counted / ran a tick / a due tick did not run
        bool drawn = false;     // render_frame recorded and submitted a frame (not minimized / out of date)
        uint64_t retry_boxes = 0;  // retry_boxes_ at the start: a new one = the mission was lost
        // Story UI notifications (STORY_SPEECH_DONE, battle_end_closed, ...) wait here and go to the sim just before the
        // next tick, whichever frame raised them (the frame count between ticks varies).
        std::vector<sim::StoryUiNotification> story_pending;
        std::vector<float> frame_ms, render_ms, sim_ms;
        Clock::time_point t_load{}, t_start{}, t_progress{};  // load start, measuring start, last measured frame
        double wall = 0.0;
        double load_ms = 0.0;   // the load start to the first measured tick
        bool failed = false;
        bool cancelled = false;  // #160: Escape stopped the run (result "cancelled", exit game::kBenchExitCancelled)
        std::string error;
        std::vector<std::string> autopilot;
    } bench_;
    bool bench_active() const { return opt_.bench.active(); }
    bool bench_fixed() const { return opt_.bench.fixed(); }
    bool bench_measuring() const { return bench_.phase == BenchState::Phase::Measuring; }
    bool bench_done() const { return bench_.phase == BenchState::Phase::Done; }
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
    struct BenchScenarioState {
        commands::CommandRecording orders;  // the scenario's recorded orders (replayed)
        bool have_orders = false;
        int view = 0;              // the world view the camera path drives (1 galactic, 2 battle; 0 = not chosen yet)
        tactical::Vec3 anchor{};   // camera_anchor start: that view's own camera target at its first gameplay frame
        rhi::GpuTimer gpu;
        bool gpu_on = false;
        uint32_t gpu_slot = UINT32_MAX, gpu_frame_scope = UINT32_MAX;  // this frame's slot / "frame" scope
        std::vector<uint8_t> slot_counted;  // per frame slot: the frame last recorded there counted
        std::vector<std::pair<std::string, std::vector<float>>> gpu_ms;  // per scope, first-seen order
        uint64_t gpu_frames = 0;
        bool not_comparable = false;
    } bscen_;
    bool bench_scenario_start();  // bench_start: the scenario's orders, the GPU timer
    const commands::CommandRecording* bench_replay() const { return bscen_.have_orders ? &bscen_.orders : nullptr; }
    // The scripted camera over the drawn view's own camera (view 1 galactic, 2 battle); false = not applied.
    bool bench_camera(ui::CameraParams& cp, int view, uint32_t w, uint32_t h);
    rhi::GpuTimer* bench_gpu_timer() { return bscen_.gpu_on ? &bscen_.gpu : nullptr; }
    void bench_gpu_begin(rhi::Frame& f, VkCommandBuffer cmd);  // render_frame, first: the slot's previous results, "frame" opens
    void bench_gpu_end(VkCommandBuffer cmd);                   // render_frame, before the submit: "frame" closes
    void bench_gpu_counted(bool counted);                      // bench_frame_end: whether this frame's slot counts
    void bench_scenario_end(BenchReport& r);  // bench_finish: GPU stats, fingerprint check, --bench-make output

    bool init();
    void shutdown();
    void frame();
    void handle_menu_actions(const std::vector<ui::MenuAction>& acts);
    // #318 t03: a campaign start / save load waits one frame, so the frame showing the campaign dialog's progress bar or
    // the IDD_DIALOG_BOX_SMALL loading box is presented first (retail 0x1400bc270 -> 0x1400bd960 loads on the next
    // update). run_pending_menu_action() runs it at the next frame's start.
    void run_pending_menu_action();
    std::optional<ui::MenuAction> pending_menu_;
    bool pending_menu_now_ = false;  // set while run_pending_menu_action() replays it
    // the mod picker (app_mods.cpp). init_mod_picker lists the installed mods and sets MenuProviders::mods;
    // check_mod runs the load report of a row on a worker thread (one at a time; the newest request waits), poll_mod_check
    // hands a finished one to the dialog; launch_mod restarts the exe with the row's mod arguments and quits.
    void init_mod_picker(ui::MenuProviders& mp);
    void check_mod(const std::string& id);
    void poll_mod_check();
    void launch_mod(const std::string& id);
    const vfs::ModDescriptor* find_mod_row(const std::string& key) const;  // the picker row with that catalog key
    // #160 the benchmark screen (app_bench_menu.cpp, game/bench_menu.hpp). init_bench_menu sets MenuProviders::bench_scenes;
    // run_bench_menu starts a run (one scene, or each runnable scene for "full") as child processes and hides the window;
    // run() calls poll_bench_menu instead of frame() while a child runs: it reads each report, starts the next scene and,
    // after the last, shows the results and the window again.
    void init_bench_menu(ui::MenuProviders& mp);
    void run_bench_menu(const std::string& id);
    bool start_bench_scene();  // the queue's front; false (a line says why, the queue is emptied) when it cannot start
    void poll_bench_menu();
    void bench_menu_done();
    bool bench_child_running() const { return bench_menu_.process != nullptr; }
    struct BenchMenuState {
        std::string dir;                          // the scenes folder
        std::vector<game::BenchMenuScene> queue;  // the scenes of the run still to finish (front = running)
        void* process = nullptr;                  // the running child (HANDLE)
        std::string report;                       // its report file
        std::vector<std::string> lines;           // the run's results so far
    } bench_menu_;
    std::string game_root_;                          // the FoC folder the data was loaded from
    std::vector<std::string> workshop_libraries_;    // Steam library folders (vfs::InstallLocations)
    vfs::ModCatalog mod_catalog_;                    // the picker's rows
    std::future<game::ModCheckReport> mod_check_;    // the running check (valid() while one runs)
    std::string mod_check_id_, mod_check_next_;      // its row id; the row asked for while it ran
    bool mod_check_queued_ = false;
    std::map<std::string, std::vector<std::string>> mod_launch_;  // checked rows: the arguments that start them
    std::set<std::string> mod_refused_;
    std::string pending_different_data_;  // the save the "Load anyway" box is about  // checked rows refused as base-EaW mods (D1): Launch does nothing
    bool start_session(const SessionSpec& spec);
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
    std::string session_title() const;  // the campaign's display name / the skirmish map (save descriptions)
    // from_save: the battle came back with a save taken during it (the Mission load dialogs, legacy docs/re/UI.md §5.1).
    void begin_battle(bool from_save = false);
    void start_battle_view();
    void end_battle();
    // the battle load screen, filled from the planet's text, is on screen before the blocking loads.
    std::u32string battle_place_name(PlanetIndex planet) const;
    void planet_type_info(ui::PlanetInfoData& d, objects::TypeIndex t) const;
    // `mission` (a story-linked LINK_TACTICAL battle) opens IDD_LAND / SPACE_MISSION_LOAD_DIALOG (legacy docs/re/UI.md §5.1).
    bool open_battle_load(PlanetIndex planet, bool space, bool mission = false);
    void end_load_intro_frame();
    bool start_battle_dolly(PlanetIndex planet, bool space);  // #1250: false = no planet to dolly to (the load screen opens)
    void battle_dolly_step();                                 // #1250: the dolly ended -> the load screen
    void end_battle_dolly();
    void post_tick();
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
    bool selection_can_repair() const;
    void tactical_hover(ui::TacticalHudFrame& hf, std::vector<ui::HudUnit>& units);
    bool reticle_orders(const ui::OrderContext& ctx, std::vector<commands::EventData>& cmds);
    bool present_settled() const override;
    int32_t local_player() const override { return session_ ? session_->local_player() : 0; }
    // the session's galaxy / running tactical battle, nullptr without a session.
    const galactic::GalacticSim* galaxy() const { return session_ ? session_->galaxy() : nullptr; }
    const sim::TacticalBattle* battle() const override { return session_ ? session_->battle() : nullptr; }
    // the HUD icon of type `t` ("" when out of range), and the battle-end dialog's loss rows (owner -> type -> count;
    // `me`'s rows to your_losses, every other owner's to enemy_losses), shared by the tactical and auto-resolve ends.
    std::string type_icon(size_t t) const { return t < ui_.hud_types.size() ? ui_.hud_types[t].icon_name : std::string(); }
    void add_loss_rows(ui::BattleEndInfo& info, const game::BattleLosses& lost, int32_t me) const;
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
