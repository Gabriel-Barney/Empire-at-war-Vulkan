// alamo_game host: display modes for the video options dialog (IDD_VIDEO_OPTIONS_DIALOG's IDC_RESOLUTION_LIST) and the
// window resize its Apply / OK performs. Windows only (EnumDisplaySettings / SetWindowPos); kept out of game_main.cpp so
// <windows.h> stays in this one translation unit.
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/core/host_handle.hpp"
#include "alamo/game/options_profile.hpp"
#include "alamo/render/upscale.hpp"
#include "alamo/ui/gui_menus.hpp"
#include "alamo/ui/hotkeys.hpp"
#include "overlay_anchor.hpp"
#ifdef ALAMO_DEV_TOOLS
#include "alamo/core/json.hpp"
#endif

namespace alamo::render {
struct RecordOptions;
}

namespace alamo::game {

struct DisplayMode {
    uint32_t width = 0, height = 0;
    uint32_t hz = 0;  // refresh rate; 0 = unknown / the driver default
    friend bool operator==(const DisplayMode&, const DisplayMode&) = default;
};

// The display modes of the monitor showing the window `hwnd` (HWND; null = the primary display): distinct width x
// height x refresh rate (32-bit colour, at least 800 x 600), ascending by width, height, then refresh rate - the
// original lists every adapter mode with its rate (IDC_RESOLUTION_LIST). Empty when the query fails.
// Near-duplicate rates are folded (collapse_refresh_rates).
std::vector<DisplayMode> display_modes(void* hwnd = nullptr);
// QA U10 [port]: Windows reports 119.88 Hz as 119 next to a true 120 Hz (59 / 60, 23 / 24 likewise). A rate whose next
// integer is also offered at the same size is dropped; the higher one stays. `modes` is sorted as display_modes sorts.
void collapse_refresh_rates(std::vector<DisplayMode>& modes);
// The list item text, the original's format "%d x %d (%dHz)": "1920 x 1080 (60Hz)" ("1920 x 1080" when hz is 0).
std::string display_mode_label(const DisplayMode& m);
// Index in `modes` of `w` x `h` at `hz` or `hz` + 1 (a folded rate, so a monitor on 119 selects 120), else at the highest
// rate of that size, else of the largest mode not bigger
// than it, else -1.
int32_t display_mode_index(const std::vector<DisplayMode>& modes, uint32_t w, uint32_t h, uint32_t hz = 0);
// Applies a display mode from the video options [port: fullscreen / borderless / windowed]: the window's
// monitor is switched to the mode's refresh rate (and, for a mode that does not fit the work area - the window then
// covers the monitor borderless - to the mode's resolution) with a temporary ChangeDisplaySettingsEx (CDS_FULLSCREEN:
// Windows restores the user's mode when the process ends; restore_display_mode() does it at once), then the window's
// client area is resized. A rate the monitor does not offer at its current resolution leaves
// the rate alone. `log` gets one line describing what changed. False when the window resize failed.
// UI5 t01 / [port: Gabriel 2026-11-13] `mode` (Options > Video > Display Mode):
//   Windowed   - as above;
//   Fullscreen - the monitor always takes the mode's resolution and rate and the window covers it without a frame (a
//                refused mode change leaves a frameless window of the mode's size centred on the monitor); the host then
//                takes exclusive Vulkan full screen when the driver offers it (App::sync_exclusive_fullscreen);
//   Borderless - the monitor keeps (or gets back) the user's desktop resolution, takes the mode's refresh rate when it is
//                offered at that resolution, and a frameless window covers the whole monitor (the mode's size is unused).
bool apply_display_mode(void* hwnd, const DisplayMode& m, std::string* log = nullptr, ui::WindowMode mode = ui::WindowMode::Windowed,
                        std::wstring_view preferred_device = {});
std::wstring display_device_name(void* hwnd);  // name to keep across a fullscreen focus loss
// The profile / log name of a window mode ("fullscreen", "borderless", "windowed") and back (unknown text: nullopt).
inline constexpr ui::WindowMode kWindowModes[] = {ui::WindowMode::Fullscreen, ui::WindowMode::Borderless, ui::WindowMode::Windowed};
const char* window_mode_name(ui::WindowMode m);
std::optional<ui::WindowMode> parse_window_mode(std::string_view s);
// Puts back the monitor mode apply_display_mode changed (no-op when it changed nothing).
void restore_display_mode();
// [port: Gabriel 2026-11-13] Exclusive full screen losing / regaining the foreground (alt-tab), as a D3D9 full-screen game
// behaves: minimize_window() minimizes the window (the caller restores the desktop mode with restore_display_mode);
// restore_window() shows a minimized window again (apply_display_mode then sets the full-screen mode once more).
void minimize_window(void* hwnd);
void restore_window(void* hwnd);
// the Windows clipboard as UTF-32 text for the dialog edit boxes (GuiManager::set_clipboard). Empty when it
// holds no text or cannot be opened.
std::u32string clipboard_text();
void set_clipboard_text(std::u32string_view text);
// Hides the game window (it may cover the monitor) and shows an error message until the player closes it.
void show_closing_message(void* hwnd, std::u32string_view text);

std::string default_options_profile_path();  // "" when %LOCALAPPDATA% is unset
bool load_options_profile(const std::string& path, OptionsProfile& p);
bool save_options_profile(const std::string& path, const OptionsProfile& p);
// ui1 t02 (legacy docs/re/MAIN_LOOP.md 1.5): the game speed sliders (0..100, default 50) as speed table indices 0..4 (default 2).
uint32_t game_speed_index(int32_t slider);

// [port] The video options kept between runs (the original keeps them in its registry profile, legacy docs/re/MAIN_LOOP.md §2 step 9;
// the port writes a key = value text file, %LOCALAPPDATA%/alamo/video_options.txt). `mode` 0 x 0 = not stored.
struct VideoProfile {
    ui::VideoSettings menu_settings() const;

    DisplayMode mode;
    bool vsync = true;
    // UI5 t01 / [port: Gabriel 2026-11-13]: the port starts windowed unless the profile says otherwise. Key "window_mode"
    // (window_mode_name); a profile from before it has "windowed=0|1" (0 = Fullscreen).
    ui::WindowMode window_mode = ui::WindowMode::Windowed;
    int32_t ui_scale = 100;  // [port: Gabriel] Options > Video > UI Scale, percent (kUiScaleMin .. kUiScaleMax; key "ui_scale")
    // [port: Gabriel 2026-12-08] Options > Video > Widescreen (IDC_WIDESCREEN; key "widescreen"): on (the default,
    // as base FoC with the box ticked) = the window's own shape; off = retail's non-widescreen look, a 4:3 frame stretched
    // across the whole window (game_view_rect).
    bool widescreen = true;
    ui::VsyncMode vsync_mode = ui::VsyncMode::Fifo;
    int32_t frame_cap = 0;
    int32_t detail = 100, gamma = 50;  // IDD_VIDEO_OPTIONS_DIALOG values 0..100
    int32_t anti_alias = ui::kAaOff;   // [port: Gabriel] the Anti-aliasing list's mode (ui::kAntiAliasChoices; key "aa_mode")
    int32_t upscaler = ui::kUpscalerOff;            // [port: Gabriel] the Upscaler list (key "upscaler")
    int32_t upscale_quality = ui::kUpscaleQuality;  // [port: Gabriel] the Upscaler Quality list (key "upscale_quality")
    ui::AdvancedVideoSettings advanced;
    OverlayAnchor overlay_anchor = OverlayAnchor::TopRight;  // [port] #2011 Ctrl+F11 (key "overlay_anchor", overlay_anchor_name)
};
// Copies an applied ApplyVideo's settings into the stored profile; false (profile untouched) while `v.unconfirmed` - a
// resolution change waiting on the "keep these settings?" dialog (ui::VideoSettings::unconfirmed): the Yes answer, or the
// revert to the previous mode on No / timeout, comes as a later ApplyVideo with unconfirmed false and stores then. `modes`
// is the list the resolution index refers to.
// Anti-aliasing is the one value p.anti_alias, a mode of the Video dialog's list (ui::kAntiAliasChoices), stored as
// "aa_mode=off|smaa|taa|msaa2|msaa4|msaa8" (aa_mode_name). [port: Gabriel 2026-11-13] Older profiles still load: their
// "anti_alias" was the TAA strength 0..100 (above 0 = TAA, 0 = Off) and before that an Advanced dialog box
// "anti_aliasing=taa" also meant TAA; "aa_mode", when present, wins. [port: Gabriel 2026-11-13] Upscaling is p.upscaler
// ("upscaler=off|fsr|xess", upscaler_name) and p.upscale_quality ("upscale_quality=native|quality|balanced|performance|ultra",
// upscale_quality_name); a profile from when FSR / XeSS were in the Anti-aliasing list ("aa_mode=fsr_<quality>",
// "xess_<quality>") loads as that upscaler at that quality with TAA.
bool update_video_profile(VideoProfile& p, const ui::VideoSettings& v, const std::vector<DisplayMode>& modes);
// [port: Gabriel 2026-12-08] The frame the game renders for a win_w x win_h window: the window's size when `widescreen` or when
// the window is not wider than 4:3; else 4:3 at the window's height (x, y 0), which present stretches across the whole window
// as retail does with Widescreen unticked.
struct GameViewRect {
    uint32_t x = 0, y = 0, width = 0, height = 0;
};
GameViewRect game_view_rect(uint32_t win_w, uint32_t win_h, bool widescreen);
// t43: the stored Detail value is the level of the seven advanced options (ui::advanced_detail_level); applied with them and
// to a profile saved before the two agreed.
void sync_detail(VideoProfile& p);
std::string default_video_profile_path();  // "" when %LOCALAPPDATA% is unset
// Missing keys keep `p`'s values; false when the file cannot be read.
bool load_video_profile(const std::string& path, VideoProfile& p);
inline constexpr char kOverlayAnchorKey[] = "overlay_anchor";
std::string video_options_json();  // --list-video-options --json, alamo.video_options v1
#ifdef ALAMO_DEV_TOOLS
json::Json video_profile_json(const VideoProfile& p);
#endif
bool save_video_profile(const std::string& path, const VideoProfile& p);
// The original's advanced detail options that map onto the renderer's frame options, applied on top of the view's own
// options: Mesh detail -> RecordOptions::lod_detail (slider / 100, legacy docs/re/RENDER.md §5), Shadow detail level 0 (Off) -> no
// shadow volumes [inferred: the dialog has no separate Shadow volumes check], Bloom (off: strength 0), Heat distortions (off: distortion
// amount 0), Soft shadows -> RecordOptions::soft_shadows (the checkbox now turns them on as well as off; they need shadows;
// playtest 3 fixed the darkened frame in Renderer::render), Shader detail -> RecordOptions::shader_detail (0..3, 0 = no
// shadow volumes + hard darken, caps water), Water detail -> RecordOptions::water_detail (0..2 reflection / refraction
// targets) [M: the sliders map to the integer options by rounding, see shader_level / water_level].
void apply_detail_options(render::RecordOptions& o, const ui::AdvancedVideoSettings& s);
// The other settings the renderer can bind to [M: the base game's slider-to-value tables are not recovered; these are
// documented choices, all 100 / default = today's look]:
//   shader_level(slider)  0..3  = round(slider * 3 / 100);   water_level(slider) 0..2 = round(slider * 2 / 100)
//   shadow_level(slider)  0..3  = round(slider * 3 / 100): retail's ShadowDetail (its slider's four positions, #1023), for
//                               the blob shadows (render/blob_shadows.hpp; 0 = no shadows, 3 = kPortShadowDetailOn, the default)
//   texture_reduction(slider)   top mips skipped by Renderer::set_texture_reduction: 2 - round(slider * 2 / 100) (100: none, 0: two)
//   particle_detail(slider)     ParticleWorld::set_detail: slider / 100 (ANIM_PARTICLES B.4: the option is 0..1)
//   environment_fade_scale(slider)  Object_Fade_Begin / End scale for the battle camera: 0.6 + 0.4 * slider / 100
//   gamma_value(slider)         Options > Video > Gamma, default 50 = 1.0 (identity), 2^((slider - 50) / 50): 0.5 .. 2; > 1 brightens
//   taa_active(mode)            the Anti-aliasing mode is TAA
//   aa_msaa_samples(mode)       MSAA samples of the mode: 2 / 4 / 8 for MSAA 2x / 4x / 8x, else 1
//   apply_aa_options(o, mode)   [port: Gabriel 2026-11-13] exactly one of RecordOptions::smaa / taa / msaa > 1 (none for Off),
//                               each at its one quality: taa_weight / taa_sharpen stay the renderer defaults; an MSAA count the
//                               device lacks is lowered by the renderer (Renderer::msaa_samples)
int shader_level(int32_t slider);
int shadow_level(int32_t slider);
int water_level(int32_t slider);
uint32_t texture_reduction(int32_t slider);
float particle_detail(int32_t slider);
float environment_fade_scale(int32_t slider);
float gamma_value(int32_t slider);
bool taa_active(int32_t mode);
// [port: Gabriel 2026-11-13] The quality mode the Upscaler / Upscaler Quality lists ask for, for that upscaler (FSR: fsr_quality,
// XeSS: xess_quality); nullopt for another upscaler or Off. An out-of-range quality is Quality.
std::optional<render::UpscaleQuality> fsr_quality(int32_t upscaler, int32_t quality);
std::optional<render::UpscaleQuality> xess_quality(int32_t upscaler, int32_t quality);
// The renderer's upscaler for an Upscaler list row (Fsr, Xess or None).
render::Upscaler aa_upscaler(int32_t upscaler);
uint32_t aa_msaa_samples(int32_t mode);
// Profile name of an Anti-aliasing mode ("off", "smaa", "taa", "msaa2", "msaa4", "msaa8"; unknown modes: "off") and back
// (nullopt for an unknown name).
const char* aa_mode_name(int32_t mode);
std::optional<int32_t> parse_aa_mode(std::string_view name);
// [port: Gabriel 2026-11-13] Profile names of the Upscaler ("off", "fsr", "xess") and Upscaler Quality ("native", "quality",
// "balanced", "performance", "ultra") rows and back; unknown values: the first name, unknown names: nullopt.
const char* upscaler_name(int32_t upscaler);
std::optional<int32_t> parse_upscaler(std::string_view name);
const char* upscale_quality_name(int32_t quality);
std::optional<int32_t> parse_upscale_quality(std::string_view name);
// [port: Gabriel] Advanced video > Render Scale percent -> RecordOptions::render_scale (share of the window's pixels; 100 = 1).
float render_scale_value(int32_t percent);
// [port: Gabriel 2026-11-13] With the upscaler on (aa_upscaler), FSR / XeSS replaces the Anti-aliasing mode: RecordOptions::upscaler
// / upscale_quality are set, taa is on (the renderer draws TAA where FSR cannot run), smaa off and msaa 1.
void apply_aa_options(render::RecordOptions& o, int32_t mode, int32_t upscaler = ui::kUpscalerOff,
                      int32_t upscale_quality = ui::kUpscaleQuality);
// The overall Detail Level (IDD_VIDEO_OPTIONS_DIALOG: Low / Medium / High / Ultra, ui::kQualityPresets) as a preset [M]: a
// quality level picked there (VideoSettings::detail_picked) sets the seven advanced detail options (particle, mesh, texture,
// water, shader, shadow, environment) to its value; the checks (soft shadows, heat, bloom), anti-aliasing and anisotropy are
// left as they are.
ui::AdvancedVideoSettings detail_preset(const ui::AdvancedVideoSettings& s, int32_t detail);
// Per-monitor DPI awareness (v2) for the process, so window sizes, the client area and the display modes are all physical
// pixels; without it a scaled display (150 %) stretches the window and a mode the size of the display no longer fits.
// Call before the first window. No-op off Windows or when the call is refused.
void enable_dpi_awareness();
// [port] Frame-time scaling (2026-11-14): the process runs at ABOVE_NORMAL priority class (above = true) so background
// processes at normal priority (a parallel build, other apps) yield to the sim / render thread and the job workers instead of
// taking their timeslices; under a fully loaded CPU this halved the benchmark scenes' frame p99 (docs/DECISIONS.md "alamo_game runs at above-normal process priority").
// false restores NORMAL. No-op when the call is refused. Never read by sim code (scheduling only, no effect on results).
void set_process_priority(bool above);
// Refresh rate (Hz) of the monitor showing the window `hwnd` (HWND): its current display mode's frequency; 0 when unknown
// (the query fails, or the driver reports the hardware default as 0 / 1).
uint32_t monitor_refresh_hz(void* hwnd);
// [port] DECISIONS "Graphics and display": retain FoC's post-present wait for tier 1 campaign
// timing while input and drawing continue at the user's selected frame rate, including uncapped.
class CampaignPollSchedule {
public:
    bool begin(uint32_t now_ms, bool timer_pending);
    uint32_t after_present(uint32_t now_ms);

private:
    uint32_t previous_ms_ = 0, delay_ms_ = 0;
    bool polled_ = false;
};

class CampaignPollTimer {
public:
    void reset();
    bool begin(uint32_t now_ms);
    uint32_t after_present(uint32_t now_ms);

private:
    CampaignPollSchedule schedule_;
    bool armed_ = false;
    unique_handle timer_;
};

// #1935 (18a): Inline campaign pacing reference trace — records frame polls, tick advancement,
// mode-frame freeze, pacing flags and post-limiter after_present completion times for deterministic
// comparison against later ownership changes (#1937).
struct CampaignPacingSample {
    uint64_t frame = 0;
    uint32_t poll_ms = 0;
    uint32_t post_limiter_ms = 0;
    uint32_t armed_delay_ms = 0;
    uint64_t sim_tick_before = 0;
    uint64_t sim_tick_after = 0;
    int32_t mode_frame_after = 0;
    bool polled = false;
    bool ticked = false;
    bool paused = false;
    bool fast_forward = false;
    bool minimized = false;
    bool capped = false;
    bool reset = false;
    friend bool operator==(const CampaignPacingSample&, const CampaignPacingSample&) = default;
};

class CampaignPacingTrace {
public:
    void set_enabled(bool enabled) { enabled_ = enabled; }
    bool enabled() const { return enabled_; }
    void set_max_samples(size_t max_samples) { max_samples_ = max_samples; }
    void clear();
    void on_reset(uint64_t frame, uint32_t now_ms, bool paused, bool fast_forward, bool minimized, bool capped);
    void on_poll(uint64_t frame, uint32_t poll_ms, bool polled, bool ticked, uint64_t sim_tick_before,
                 uint64_t sim_tick_after, int32_t mode_frame_after, bool paused, bool fast_forward, bool minimized,
                 bool capped);
    void on_after_present(uint64_t frame, uint32_t post_limiter_ms, uint32_t armed_delay_ms);
    const std::vector<CampaignPacingSample>& samples() const { return samples_; }
    uint64_t digest() const;

private:
    CampaignPacingSample* current_frame(uint64_t frame);
    bool enabled_ = false;
    size_t max_samples_ = 16384;
    std::vector<CampaignPacingSample> samples_;
};

// Frame rate cap [port: Gabriel]: wait() once per frame (after present) holds the loop to `fps` frames per second. Each
// frame's deadline is the last one plus the period, so the rate holds without drift; a frame that misses its deadline
// starts a new schedule (no catch-up burst). It sleeps on a high-resolution waitable timer up to ~1 ms before the
// deadline and spins (yielding) for the rest. fps 0 = no cap.
class FrameLimiter {
public:
    FrameLimiter();
    void set_fps(uint32_t fps);
    uint32_t fps() const { return fps_; }
    void wait();

private:
    uint32_t fps_ = 0;
    int64_t period_ns_ = 0, deadline_ns_ = 0;
    unique_handle timer_;
};
// The limiter's rate for a frame cap of `cap` fps (0 = none). #2009: V-sync (FIFO) already holds the loop to the refresh
// rate. A limiter at or above that rate adds nothing and drifts against the display, which shows frames twice and drops others.
constexpr uint32_t limiter_fps(uint32_t cap, uint32_t refresh_hz, bool vsync) {
    return vsync && refresh_hz > 0 && cap >= refresh_hz ? 0u : cap;
}
// Hides / shows the OS arrow over this thread's windows (ShowCursor, kept balanced: only state changes call it). The
// host hides it while the game draws its own cursor.
void set_os_cursor_hidden(bool hidden);

// starts this executable again with the command-line arguments `args` (argv[1..] already quoted: the mod
// picker's relaunch with other MODPATH= / STEAMMOD= arguments), in the current working folder. False + err when the
// process could not be created; the caller then keeps running.
bool relaunch_self(const std::string& args, std::string* err = nullptr);
// #160: the same start, kept as a child: its process handle (child_finished polls it), empty + err when it could
// not start.
unique_handle start_self(const std::string& args, std::string* err = nullptr);
// true once the child has ended: exit_code is its exit code and the handle is closed and cleared. Never waits.
bool child_finished(unique_handle& process, int& exit_code);
// This executable's path, UTF-8 ("" when it cannot be read).
std::string self_exe_path();
// #160: hides / shows (and brings forward) a top-level window (HWND).
void show_app_window(void* hwnd, bool show);

// Live window state and the profile saved on Video or Advanced Video Apply.
// Scripted runs keep the fitted canvas and renderer defaults unless given --video-options.
struct DisplayState {
    std::vector<DisplayMode> modes;
    ui::WindowMode window_mode = ui::WindowMode::Windowed;
    DisplayMode applied_mode{};  // restored when Fullscreen regains the foreground
    std::wstring restore_device;
    int32_t ui_scale = 0;
    bool widescreen = true;

    ui::VsyncMode vsync_mode = ui::VsyncMode::Fifo;
    FrameLimiter limiter;
    CampaignPollTimer campaign;
    CampaignPacingTrace campaign_trace;
    uint32_t refresh_hz = 0;
    uint32_t frame_cap = 0;  // the cap in force, fps (0 = none); the limiter may leave it to V-sync (limiter_fps)
    uint64_t refresh_checked_frame = 0;

    VideoProfile profile;
    std::string profile_path;
    bool have_profile = false, detail_options = false;

    bool windowed() const { return window_mode == ui::WindowMode::Windowed; }
    GameViewRect view(uint32_t w, uint32_t h) const { return game_view_rect(w, h, widescreen); }
};

}  // namespace alamo::game
