// Render-free decisions for automatic playback. The host starts children and supplies their results.
#pragma once
#include <chrono>
#include <memory>

#include "alamo/commands/recording.hpp"
#include "alamo/core/host_handle.hpp"
#include "alamo/game/attract_mode.hpp"
#include "alamo/game/bench_menu.hpp"
#include "alamo/game/benchmark.hpp"
#include "alamo/objects/object_store.hpp"
#include "alamo/sim/story_ui_types.hpp"
#include "alamo/tactical/geometry.hpp"

namespace alamo::game {

class BenchSceneQueue {
public:
    static constexpr std::string_view full_run = "full";
    // The returned scene is the next launch request, valid until completion or launch failure.
    const BenchMenuScene* begin(std::string_view id, std::vector<BenchMenuScene> scenes);
    const BenchMenuScene* finished(BenchOutcome outcome, std::string_view json);
    const BenchMenuScene& current() const { return queue_.front(); }
    void launch_failed(const std::string& error);
    std::string dir, report;
    unique_handle process;  // the child, for start_self / child_finished
    std::vector<std::string> lines;

private:
    std::vector<BenchMenuScene> queue_;
};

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
    std::chrono::steady_clock::time_point t_load{}, t_start{}, t_progress{};  // load start, measuring start, last measured frame
    double wall = 0.0;
    double load_ms = 0.0;   // the load start to the first measured tick
    bool failed = false;
    bool cancelled = false;  // #160: Escape stopped the run (result "cancelled", exit game::kBenchExitCancelled)
    std::string error;
    std::vector<std::string> autopilot;
    std::shared_ptr<void> threaded_replay;  // #1910 (11a) opaque ThreadedBenchReplay

    enum class Action { Warmup, Start, Keep, Discard, RealTime };
    Action step(const BenchmarkOptions& opt, bool gameplay, bool presentation_settled, uint64_t tick);
};

struct BenchScenarioState {
    commands::CommandRecording orders;  // the scenario's recorded orders (replayed)
    bool have_orders = false;
    int view = 0;              // the world view the camera path drives (1 galactic, 2 battle; 0 = not chosen yet)
    tactical::Vec3 anchor{};   // camera_anchor start: that view's own camera target at its first gameplay frame
    bool gpu_on = false;
    uint32_t gpu_slot = UINT32_MAX, gpu_frame_scope = UINT32_MAX;  // this frame's slot / "frame" scope
    std::vector<uint8_t> slot_counted;  // per frame slot: the frame last recorded there counted
    std::vector<std::pair<std::string, std::vector<float>>> gpu_ms;  // per scope, first-seen order
    uint64_t gpu_frames = 0;
    bool not_comparable = false;
};

struct DemoCamera {
    void restart();
    void begin_tick(double now);
    float interpolation(double now, uint32_t period_ms) const;
    double shot_start = -1.0;
    uint32_t shots = 0;
    objects::ObjectId target = 0;
    bool side_view = true;
    float yaw = 0.0f;
    DemoCamStats stats;

private:
    double tick_start_ = -1.0;
    double interval_ms_ = 0.0;
};

struct PresentationDriver {
    AttractController attract;
    uint64_t attract_runs = 0;
    SaliencyWeights saliency;
    DemoCamera demo;
    BenchState bench;
    BenchScenarioState scenario;
    BenchSceneQueue menu;

    AttractController::Request open_menu(double now, bool force, bool scripted);
    AttractController::Request step(double now, int32_t x, int32_t y, bool input, AttractController::Dialogs dialogs, bool finished = false);
    double background_alpha(double now, uint64_t frame);
    bool warming() const { return background_ == Background::Warming; }
    void clear_fades();  // leave the map cycle armed if the view failed to load
    void stop();

    // First main-menu open (legacy docs/re/MAIN_MENU_BACKGROUND.md §2 step 6).
    bool fading() const { return fade_ != Fade::Off; }
    double fade_alpha(double now, bool demo_session, uint64_t frame, bool ready);

private:
    enum class Fade { Off, Waiting, Fading } fade_ = Fade::Off;
    double fade_start_ = -1.0;
    enum class Background { Clear, Out, Covered, Warming, In } background_ = Background::Clear;
    double background_start_ = 0.0;
    AttractController::Request schedule(double now, AttractController::Request request);
    bool first_menu_ = true;
    int32_t last_mouse_x_ = 0, last_mouse_y_ = 0;
};

}  // namespace alamo::game
