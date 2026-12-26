// alamo_game OPT1 t07: the in-game frame-time overlay (--frame-overlay; F11 toggles it, Shift+F11 starts/stops a live
// capture window, Ctrl+F11 moves it to the next place, overlay_anchor.hpp). Current mode + capture state, the frame rate
// and the last 10 s of frame times (frame_stats.hpp), the last sim ticks' wall time from the tick profiler ring
// (engine/core profile.hpp) as bars against the budget lines (16.7 ms = the p99 target, 33.3 ms = one tick at 30 ticks/s),
// the window's p50 / p99 / max, the worst tick's biggest zone; under it the host's own frames as stacked bars (sim step,
// render, GPU / swapchain wait, the rest of the frame), live GPU pass times, and scene / streaming counters.
//
// Presentation only (rule 3): the values are wall clock and go to the screen and the console / profile dumps, never to
// the sim, the command stream or the CRC. read_ticks() consumes published completed tick records atomically.
#pragma once
#include <cstdint>
#include <deque>
#include <span>
#include <string>
#include <vector>

#include "alamo/core/profile.hpp"
#include "alamo/ui/hud_draw.hpp"
#include "frame_stats.hpp"
#include "overlay_anchor.hpp"

namespace alamo::ui {
class FontCache;
}

namespace alamo_game_app {

using alamo::game::OverlayAnchor;
using alamo::game::PixelRect;

struct GpuScopeSample {
    std::string name;
    float ms = 0.0f;
    // A part of another scope ("scene.opaque" inside "scene"): counted there, so not laid out beside it.
    bool nested() const { return name.find('.') != std::string::npos; }
};

struct GpuFrameRecord {
    uint64_t frame_index = 0;
    int64_t start_ns = 0;
    alamo::profile::Mode mode = alamo::profile::Mode::Menu;
    std::vector<GpuScopeSample> scopes;
};

struct FrameTimes {  // one host frame, ms
    uint64_t frame_index = 0;  // App::frames_
    uint64_t sim_tick = 0;     // session_->host().frame() at frame end (0 without session)
    int64_t start_ns = 0;            // monotonic profile::now_ns() at frame start (timeline / trace export)
    int64_t end_ns = 0;              // monotonic profile::now_ns() at frame close (>= start_ns when closed)
    double drawn_tick = -1.0;       // #2009 the battle's interpolated sim tick in this frame (< 0 = none)
    uint32_t drawn_period_ms = 0;   // ... and its pacing period
    uint64_t pub_completed_ns = 0;   // latest PublishedSnapshot::timing.completed_ns observed on this frame
    alamo::profile::Mode mode = alamo::profile::Mode::Menu;
    float frame = 0;           // frame start to the next frame start (includes the frame cap and the window pump)
    float input = 0;           // input capture, UI routing, dialogs, galactic / battle input and picking
    float sim = 0;             // step_sim: ticks + post-tick snapshot captures
    float snapshot = 0;        // inside sim: post_tick (snapshot capture, audio battle tick, observers)
    float story = 0;           // non-sim work inside story_.step (cinematics, presentation, rewards, movies, notifications)
    float logic = 0;           // successful GameSession::loop_iteration only
    float hud_copy = 0;        // included in hud_feed
    uint64_t hud_bytes = 0;    // storage allocated by the copy this tick
    float battle_capture = 0;  // BattleView::capture only, inside snapshot
    float pre_frame = 0;       // inside render_frame: bview_.pre_frame (FOW texture upload, overlays)
    float record_acquires = 0; // inside render_frame: gpu_.up.record_acquires
    float ui_upload = 0;       // inside render_frame: gview_.record_portraits + ui_.upload_pages
    float prepare = 0;         // world view prepare (interpolation, instances, particles) wherever it ran
    float world_render = 0;    // gpu_.renderer.render (galactic and tactical)
    float render_cull = 0;     // inside world_render: DrawTiming::cull_ms
    float render_sort = 0;     // inside world_render: DrawTiming::sort_ms
    float render_fill = 0;     // inside world_render: DrawTiming::fill_ms
    float render_record = 0;   // inside world_render: DrawTiming::record_ms (excl. post)
    float render_post = 0;     // inside world_render: DrawTiming::post_ms
    float hud_feed = 0;        // build_galactic_hud / build_tactical_hud feed step
    float hud_build = 0;       // ui_.galactic_hud.build / ui_.tactical_hud.build
    float gui_build = 0;       // inside render_frame: panels, encyclopedia, story overlay, gui, overlay, cursor, make_resident
    float hud_record = 0;      // gpu_.hud.record
    float submit = 0;          // inside render_frame: gpu_.ring.end_frame
    float render = 0;          // render_frame total
    float audio = 0;           // listener + audio_flags + audio_.update
    float wait = 0;            // inside render_frame: frame-slot fence + swapchain acquire + present (+ readback)
    float wait_acquire = 0;    // inside wait: FrameRing::begin_frame fence + swapchain acquire
    float wait_present = 0;    // inside wait: swapchain present
    float gpu_frame = -1.0f;   // GPU "frame" scope once its slot finishes (< 0: unavailable)
    // Scene / hitch context captured at frame close.
    uint32_t draws = 0;
    uint32_t draw_calls = 0;
    uint32_t instanced_calls = 0;
    uint32_t hook_interleaved = 0;
    uint32_t instances = 0;
    uint32_t units = 0;           // tactical snapshot objects or galactic planets + fleets
    uint32_t particles = 0;       // live particle count
    uint32_t pending_pso = 0;     // pending pipelines + shader translations + post passes
    uint32_t pending_assets = 0;  // models / terrain / water / particle textures still streaming
    uint8_t ticks_ran = 0;        // sim ticks executed during this frame
    bool settled = true;          // present_settled() at frame end
    bool loading = false;         // a load screen is up, or a session ended in this frame (a load follows)
    bool benchmark_sample = false;  // measured gameplay frame, excludes load and settling
};

class FrameOverlay {
public:
    static constexpr uint32_t kTicks = 120, kFrames = 120;

    struct CaptureData {
        std::vector<FrameTimes> frames;
        std::vector<GpuFrameRecord> gpu;
        std::vector<alamo::profile::TickRecord> ticks;
        double duration_s = 0.0;
    };

    struct TickSummary {
        uint64_t frame = 0;
        uint64_t start_ns = 0;
        uint64_t end_ns = 0;
        uint32_t total_ns = 0, worst_ns = 0;
        alamo::profile::ZoneId worst = alamo::profile::kNoZone;
    };

    bool shown() const { return shown_; }
    bool logging() const { return log_; }
    bool capturing() const { return capturing_; }
    // True when either the full overlay, the live capture badge, or a recent status toast should be drawn.
    bool visible(double now_s) const { return shown_ || capturing_ || (!status_.empty() && now_s <= status_until_); }
    // On: starts the profiler when nothing else did; off: stops it again unless `keep_profiler` (--profile) or capturing.
    void set_shown(bool on, bool keep_profiler);
    void set_log(bool on) { log_ = on; }  // --profile: keep every frame for report()
    void add_frame(const FrameTimes& t);
    void read_ticks();  // consumes newly completed tick records published by the profiler
    // `hud`: the HUD's fixed parts, which the panel, the badge and the toast stay clear of.
    void build(alamo::ui::HudDrawList& dl, const alamo::ui::HudCanvas& canvas, alamo::ui::FontCache& fonts, double now_s = 0.0,
               std::span<const PixelRect> hud = {}) const;

    OverlayAnchor anchor() const { return anchor_; }
    void set_anchor(OverlayAnchor a) {
        anchor_ = a;
        build_cache_.valid = false;
    }
    bool counting() const { return window_.counting(); }  // past the last load and the streaming after it

    // Live capture window (Shift+F11): records frames, GPU passes, and ticks between begin_capture() and end_capture().
    void begin_capture(double now_s, uint64_t start_frame = 0);
    CaptureData end_capture(double now_s, bool keep_profiler);
    void set_status(std::string msg, double until_s);

    // Live GPU timer bookkeeping (App drives rhi::GpuTimer using these slots so FrameOverlay stays Vulkan-free).
    bool want_gpu_timer() const { return shown_ || log_ || capturing_; }
    bool gpu_tried() const { return gpu_.tried; }
    bool gpu_on() const { return gpu_.on; }
    void set_gpu_init(bool on, uint32_t slots);
    uint32_t gpu_frame_scope() const { return gpu_.frame_scope; }
    void set_gpu_frame_scope(uint32_t scope) { gpu_.frame_scope = scope; }
    uint32_t gpu_slot_count() const { return static_cast<uint32_t>(gpu_.slots.size()); }
    bool gpu_slot_valid(uint32_t slot) const { return slot < gpu_.slots.size() && gpu_.slots[slot].valid; }
    uint64_t gpu_slot_frame(uint32_t slot) const { return slot < gpu_.slots.size() ? gpu_.slots[slot].frame_index : 0; }
    void mark_gpu_slot(uint32_t slot, uint64_t frame_index, int64_t start_ns, alamo::profile::Mode mode);
    void record_gpu_slot(uint32_t slot, const std::vector<GpuScopeSample>& scopes);

    // Reports & Chrome Trace / Perfetto JSON export.
    std::string report(double hitch_ms = 1000.0 / 30.0, uint32_t worst_count = 20) const;
    std::string chrome_trace(const std::vector<alamo::profile::TickRecord>& ticks) const;
    static std::string format_frame_report(const std::vector<FrameTimes>& frames, const std::vector<GpuFrameRecord>& gpu,
                                           double hitch_ms = 1000.0 / 30.0, uint32_t worst_count = 20);
    static std::string format_chrome_trace(const std::vector<FrameTimes>& frames, const std::vector<GpuFrameRecord>& gpu,
                                           const std::vector<alamo::profile::TickRecord>& ticks);

    const std::deque<TickSummary>& recent_ticks() const { return ticks_; }
    const std::deque<FrameTimes>& recent_frames() const { return frames_; }
    const std::vector<FrameTimes>& logged_frames() const { return log_frames_; }
    const std::vector<GpuFrameRecord>& logged_gpu() const { return log_gpu_; }

private:
    struct GpuSlotMeta {
        bool valid = false;
        uint64_t frame_index = 0;
        int64_t start_ns = 0;
        alamo::profile::Mode mode = alamo::profile::Mode::Menu;
    };
    struct GpuTrack {
        bool tried = false;
        bool on = false;
        uint32_t frame_scope = UINT32_MAX;
        std::vector<GpuSlotMeta> slots;
        std::vector<GpuScopeSample> last_scopes;
        float last_frame_ms = -1.0f;
    };
    struct BuildRow {
        std::u32string text32;
        alamo::ui::Rgba8 color;
    };
    struct BuildCache {
        bool valid = false;
        double built_s = 0.0;
        uint32_t screen_width = 0;
        uint32_t screen_height = 0;
        uint32_t font_height = 0;
        int32_t font = -1;
        float line_height = 0.0f;
        OverlayAnchor anchor = OverlayAnchor::TopRight;
        bool capturing = false;
        bool status_visible = false;
        alamo::profile::Mode mode = alamo::profile::Mode::Menu;
        float panel_w = 0.0f;
        std::vector<BuildRow> rows;
        std::vector<float> history;
        std::u32string history_label32;
    };

    bool shown_ = false, started_profiler_ = false, log_ = false, capturing_ = false;
    uint64_t seen_session_ = 0;
    uint64_t seen_ = 0;
    uint64_t capture_session_ = 0;
    uint64_t capture_start_tick_ = 0;
    uint64_t capture_start_frame_ = 0;
    double capture_start_s_ = 0.0;
    std::string status_;
    double status_until_ = 0.0;
    GpuTrack gpu_;
    std::deque<TickSummary> ticks_;
    std::deque<FrameTimes> frames_;
    FrameWindow window_;
    OverlayAnchor anchor_ = OverlayAnchor::TopRight;
    std::vector<FrameTimes> log_frames_;
    std::vector<GpuFrameRecord> log_gpu_;
    std::vector<FrameTimes> capture_frames_;
    std::vector<GpuFrameRecord> capture_gpu_;
    mutable BuildCache build_cache_;
};

}  // namespace alamo_game_app
