// P1 camera controllers: tactical (Land_Mode / Space_Mode, TacticalCameras.xml) and galactic
// (GameConstants GMC_*). They turn InputState + Bindings into a camera pose and hand it out as
// CameraParams, which the renderer consumes (render_bridge.hpp -> render::OrbitCamera / ViewMatrices)
// and picking.hpp uses for screen rays. Camera state is local presentation state: it never feeds the
// sim (orders leave as commands, orders.hpp).
//
// Sources: legacy docs/re/RENDER.md §3.4-3.5, legacy docs/re/SPACE_AND_OPEN.md §A.1-A.2, §B.8, §D.7 2 (pose), TacticalCameras.xml
// and GameConstants.xml (vanilla FoC values are the defaults below), xml_field_tables.md (field types).
//
// Pose (SPACE_AND_OPEN D.7 2, [H] order, [M] yaw axis): look-at point, yaw about +Z (0 = looking north,
// +Y; positive turns clockwise seen from above), pitch down from the horizontal (90 = straight down),
// eye = look_at + distance * (-cos(pitch) * forward + sin(pitch) * Z), forward = (sin yaw, cos yaw, 0).
// Yaw 0 / pitch 50 / distance 1000 puts the eye 766 above and 643 behind (-Y) the look-at point.
// FOV (degrees, defined for 4:3) is horizontal; displays wider than 4:3 get 2 atan(tan(f/2) * 0.75 * 16/9)
// (legacy docs/re/RENDER.md §3.4). Galactic: horizontal FOV atan(0.5), near 10, far 10000, no widening (B.8).
//
// Input, rates and smoothing follow legacy docs/re/P1_CAMERA_INPUT.md (2026-10-28):
//   * scrolling (§2): per direction a distance d past the screen edge (keys: d = Offscreen_Region), speed S = Min + (d /
//     Offscreen) (Max - Min) windowed, the Min / Max midpoint fullscreen; T = (S_right - S_left, S_bottom - S_top) x the
//     options scroll-speed slider (>= 0.1), x Push_Scroll_Speed_Modifier in push mode, T.y x 1.2. The scroll velocity is
//     smoothed per update (Scroll_Acceleration / _Deceleration_Factor, ScrollConstants::reference_rate updates / s [port])
//     and applied as tactical world speed = S x 3e-4 x camera distance (the smoothed wheel distance), galactic S world u/s.
//   * mouse (§3): mouse units mu = 100 x 4 x pixels / screen size (x 1 with Ctrl). Middle drag pans 0.01 x distance x mu
//     (camera moves with the mouse); Ctrl + middle drag rotates (yaw += mu_x x Yaw_Per_Mouse_Unit, pitch += mu_y x
//     Pitch_Per_Mouse_Unit, unsmoothed); a middle click without movement resets the camera. Galactic: middle drag scrolls
//     Galactic_Right_Button_Scroll_Speed_Factor x 1000 x mouse units / 100. Options: right-button scroll, both-buttons
//     rotate, absolute scrolling off (= push scrolling while dragging) in CameraTuning.
//   * smoothing (§4.1): distance, FOV, spline fraction and terrain height use the critically damped SmoothCD spring with
//     the XML *_Smooth_Time (real dt); yaw / pitch / look-at are never smoothed.
//   * wheel (§4.2): per notch the distance / FOV / spline-fraction TARGETS move by Distance_Per_Mouse_Unit /
//     Fov_Per_Mouse_Unit / 1 / Spline_Steps. Splines are in force from the first frame (fraction starts at 1.0).
//   * bounds (§4.6): a positive *_Bounds_Buffer shrinks the look-at area, a negative one enlarges it.
//   * galactic (§1, §5): the look-at z is Galactic_Scroll_Plane; scrolling moves x / y only, clamped to the planet box
//     widened by 15 % of its half extents, and only while not zoomed. The wheel is the discrete planet zoom: wheel up
//     asks the host to zoom onto the hovered / selected planet (take_zoom_in_request), wheel down zooms out.
// [port] items (behaviour the docs do not give; all tunable in the structs): spline evaluation (piecewise linear over the
// XML knots), the scroll reference rate, the eye-above-terrain rule (pitch raised, see params()).
// [port: Gabriel] (docs/DECISIONS.md "Camera and controls") kept over the original: keyboard yaw / pitch / roll / zoom
// (the original has none), free 360 degree rotation, W A S D scrolling with any modifier, the FOV settings.
//
// P1 completion (2026-10-27), all [port] (xml_field_tables.md gives the fields, the docs give no behaviour):
//   * Tactical overview (Tactical_Overview_*): two overview levels above the normal zoom range. Zooming out with the
//     distance settled at Distance_Max for 26 logic frames (0x2ce520 [H]) counts notches; Tactical_Overview_Clicks of them within
//     Tactical_Overview_Click_Time seconds go up one level (level 2 only when Distance2 > Distance). The overview pose
//     is (Tactical_Overview_Distance[2], _Pitch[2] (< 0 = keep the current pitch), _FOV[2]); a zoom-in notch goes
//     down one level (2 -> 1 -> 0; 0x2ce520 [H], #66). Hotkey slot 76 (Insert) toggles 0 -> 1 -> 2 -> 0 (toggle_overview). A change
//     cuts to the new pose after the frame that shows the old one (0x2cf2f0 [H]); splines stay in force underneath.
//   * Terrain following (Location_Follows_Terrain, Min_Height_Above_Terrain): with a height callback the look-at z
//     follows the terrain under it (linear smoothing over CameraTuning::terrain_smooth_time; snapped on jumps), and
//     the eye is kept Min_Height_Above_Terrain above the terrain under it by raising the pitch (so CameraParams and
//     the orbit pose stay one consistent camera).
//   * Control-group camera jump (legacy docs/re/UI.md §4.4): jump_to(point) moves the look-at point (clamped, terrain-snapped) and
//     keeps yaw / pitch / zoom; focus_point() = mean of the group's positions in index order. The host gets the jump
//     from HotkeyDispatcher (HotkeyEvent::camera_jump).
#pragma once
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "alamo/tactical/geometry.hpp"
#include "alamo/ui/input.hpp"

namespace alamo::data {
class XmlNode;
}

namespace alamo::ui {

using tactical::Vec3;

inline constexpr float kPi = 3.14159265358979323846f;
inline constexpr float kDegToRad = kPi / 180.0f;

// What the renderer and picking need. Angles in radians.
struct CameraParams {
    Vec3 eye, target;
    float fov_x = 0.9599311f;  // horizontal FOV for the aspect the params were made for
    float znear = 10.0f, zfar = 7000.0f;
    float fade_begin = -1.0f, fade_end = -1.0f;  // Object_Fade_Begin / End (-1 = off)
    // render::OrbitCamera convention: yaw about +Z with 0 = camera on +X; pitch above the XY plane.
    float orbit_yaw = 0.0f, orbit_pitch = 0.0f, distance = 1.0f;
    bool galactic = false;
    // [port: Gabriel] free tactical camera: the camera's up vector (world +Z unless rolled or pitched past the vertical)
    // and its roll (radians). picking.hpp make_view and render_bridge.hpp use `up`; (0, 0, 1) = the orbit camera.
    Vec3 up{0, 0, 1};
    float roll = 0.0f;
};

// Hor+ rule of the tactical camera (legacy docs/re/RENDER.md §3.4); same formula as render::tactical_fov_x.
float tactical_fov_x(float fov_degrees, float aspect);
// [port: Gabriel 2026-11-13] Hor+ for the galactic camera (the original keeps B.8's horizontal FOV at every aspect): the
// horizontal FOV `fov_x_4_3` (radians) holds at 4:3 and narrower; a wider aspect keeps 4:3's vertical FOV,
// 2 atan(tan(fov_x_4_3 / 2) x aspect x 3/4), with no upper aspect limit (ultrawide included).
float galactic_fov_x(float fov_x_4_3, float aspect);
inline constexpr float kGalacticFovX = 0.46364761f;  // atan(0.5) (SPACE_AND_OPEN B.8)
inline constexpr float kGalacticFovMinDeg = 15.0f, kGalacticFovMaxDeg = 60.0f;
// [port: Gabriel] (docs/DECISIONS.md "Camera and controls", #1526): per-notch / per-press galactic map FOV zoom step.
inline constexpr float kGalacticFovStepDeg = 3.0f;
inline constexpr float kGalacticNear = 10.0f, kGalacticFar = 10000.0f;

// Piecewise-linear curve over (x, y) knots, sorted by x; clamps outside. Empty -> fallback.
struct Spline {
    std::vector<float> x, y;
    bool empty() const { return x.empty(); }
    float eval(float t, float fallback) const;
};

// One <TacticalCamera Name="..."> block (TacticalCameras.xml). Defaults = vanilla Space_Mode.
struct TacticalCameraConstants {
    std::string name = "Space_Mode";
    float pitch_default = 50, pitch_min = -10, pitch_max = 85, pitch_per_mouse_unit = -1.5f;
    float pitch_per_zoom_unit = 0, pitch_when_zoomed_in = 50, pitch_zoom_begin_fraction = -1;
    float yaw_default = 0, yaw_min = -1000, yaw_max = 1000, yaw_per_mouse_unit = 1.5f;
    float fov_default = 55, fov_min = 55, fov_max = 55, fov_smooth_time = 0.1f, fov_per_mouse_unit = 0;
    float distance_default = 1000, distance_min = 200, distance_max = 1900, distance_smooth_time = 0.1f,
          distance_per_mouse_unit = 500;
    bool use_splines = false;
    Spline pitch_spline, distance_spline;  // x = zoom fraction 0 (in) .. 1 (out)
    int32_t spline_steps = 0;
    float overview_distance = 2200, overview_pitch = -1, overview_fov = 60;
    int32_t overview_clicks = 10;
    float overview_click_time = 1.8f;
    float overview_distance2 = 2900, overview_pitch2 = 80, overview_fov2 = 70;
    float spline_smooth_time = 0.1f;  // Spline_Smooth_Time (not in vanilla XML: record default [L])
    bool location_follows_terrain = false;
    float min_height_above_terrain = 0;
    float height_up_smooth_time = 0.1f, height_down_smooth_time = 0.1f;  // Location_Height_Up / Down_Smooth_Time
    float near_clip = 10, far_clip = 7000;
    float fade_begin = 6000, fade_end = 7000;
    float side_bounds_buffer = -300, top_bounds_buffer = -300, bottom_bounds_buffer = -300;
};
TacticalCameraConstants land_mode_defaults();    // vanilla FoC Land_Mode
TacticalCameraConstants space_mode_defaults();   // vanilla FoC Space_Mode
TacticalCameraConstants unlocked_defaults();     // vanilla FoC Unlocked
// Reads every <TacticalCamera> under `root` (missing fields keep the space defaults). Returns the count.
size_t parse_tactical_cameras(const data::XmlNode& root, std::vector<TacticalCameraConstants>& out);
const TacticalCameraConstants* find_camera(const std::vector<TacticalCameraConstants>& v, std::string_view name);

// GameConstants.xml fields the UI uses (defaults = vanilla FoC).
struct ScrollConstants {
    int32_t edge_region_px = 2;        // Tactical_/Strategic_Edge_Scroll_Region
    float max_speed = 4000, min_speed = 1000;  // *_Max / _Min_Scroll_Speed (speed units, see the header comment)
    int32_t offscreen_region_px = 50;  // *_Offscreen_Scroll_Region (distance past the edge for the full speed)
    float push_speed_modifier = 2.0f;  // Push_Scroll_Speed_Modifier (push mode only)
    // Scroll smoothing (legacy docs/re/P1_CAMERA_INPUT.md §2.2, STRATEGIC_GAPS §7.1), per-second form of the per-update rule: with
    // n = dt x reference_rate updates, T != 0 -> v += Scroll_Acceleration_Factor x T x n per component, clamped so it never
    // passes T (a zero component of T is cut to 0 at once); T = 0 -> v /= Scroll_Deceleration_Factor^n, v := 0 once
    // |vx| and |vy| < 0.1 x reference_rate (the original's 0.1 speed units per update). v and T are speeds (units / s).
    float acceleration = 0.08f;        // Scroll_Acceleration_Factor
    float deceleration = 1.5f;         // Scroll_Deceleration_Factor
    float reference_rate = 30.0f;      // [port] updates per second the per-update factors are defined for
    float key_speed(bool windowed) const { return windowed ? max_speed : min_speed + 0.5f * (max_speed - min_speed); }
};
// One smoothing step (above) of the scroll velocity (vx, vy) towards the target velocity (tx, ty) over `dt` seconds.
void scroll_smooth(float tx, float ty, float dt, const ScrollConstants& s, float& vx, float& vy);
// SmoothCD (Game Programming Gems 4; legacy docs/re/P1_CAMERA_INPUT.md §4.1): critically damped spring of `value` / `velocity` towards
// `target` with smooth time `smooth_time` over dt seconds; smooth_time <= 0 snaps.
void smooth_cd(float& value, float& velocity, float target, float smooth_time, float dt);
struct GalacticCameraConstants {
    float initial_pitch_deg = -30, zoomed_pitch_deg = -35;  // GMC_*PitchAngleDegrees (negative = down)
    float initial_pullback = 700, zoomed_pullback_radius_fraction = 3.0f;
    Vec3 zoomed_offset_radius_fractions{0, 0, 1.05f};
    float zoom_time = 0.65f;  // smoothstep 3t^2 - 2t^3 (legacy docs/re/RENDER.md §3.5)
    float battle_zoom_time = 1.0f;   // #1250 GMC_Battle_Zoom_Time (GC +0x1bc; FoC 1.0): the dolly into a fought battle
    float battle_fade_time = 0.75f;  // #1250 GMC_Battle_Fade_Time (GC +0x1c0; FoC 0.75)
    float right_button_scroll_factor = 0.25f;
    float scroll_plane = 10.0f;  // Galactic_Scroll_Plane: z of the camera's look-at point (legacy docs/re/P1_CAMERA_INPUT.md §1)
    Vec3 start_position{0, 0, 0};
    // Camera_Stop_Left / _Right are read only by dead code (no caller, STRATEGIC_GAPS §7.1) and Camera_Z_Position has no
    // reader: not parsed.
};
// #1250 (galactic camera update 0x44a3f0 [H]): the battle dolly's eased fraction c of the linear time fraction f (clamped
// to [0, 1]): 1.6 f up to f = 0.25 (0.4), then 0.4 + (f - f^2 / 2 - 0.21875) x 1.6 / 0.75 (1 at f = 1).
float battle_dolly_curve(float f);
struct UiConstants {
    // #1816: retail runs one ramp step per drawn frame (0x2ee40 [H]) for keys and edges, land and space alike, so its
    // response depends on its frame rate. [port] A fixed 120 steps / s reproduces the retail pans timed in TR space.
    ScrollConstants tactical{.reference_rate = 120.0f};
    ScrollConstants strategic{2, 400, 80, 50, 2.0f};
    GalacticCameraConstants galactic;
    float minimum_drag_distance = 4.0f, minimum_drag_select_distance = 100.0f;
    // #734 Land_ / Space_Tactical_Camera_Locked (0x3b81b0 / 0x3b8cd0, 0x4d7820 / 0x4d7da0 / 0x4d80b0 -> 0x2cee30 [H]):
    // locked = the mode's TacticalCameras.xml record, else the Unlocked one (tactical_camera_name). FoC: both True.
    bool land_camera_locked = true, space_camera_locked = true;
};
// Reads the fields above from the <GameConstants> root (missing ones keep their defaults).
UiConstants parse_ui_constants(const data::XmlNode& game_constants_root);
// #734 the TacticalCameras.xml record a tactical battle uses: "Space_Mode" / "Land_Mode", or "Unlocked" when that
// mode's *_Tactical_Camera_Locked is false.
std::string_view tactical_camera_name(bool space, const UiConstants& u);

// Camera look-at limits. Land: the map's playable box; space: the 0x103 camera box (SPACE_AND_OPEN A.1); galactic: the
// union of the planets' boxes (galactic_scroll_box).
struct CameraBox {
    float min_x = -5000, min_y = -5000, max_x = 5000, max_y = 5000;
};

// Tactical camera control mode (docs/camera-rework-proposal-v2.md).
enum class TacticalCameraMode : uint8_t {
    CurrentControls = 0,  // Rollout default: existing controls and pose behavior
    Tactical360 = 1,      // Opt-in quaternion 360-degree camera, grab-pan, continuous zoom, selection focus
    // #1185: Current Controls without the port's additions: yaw / pitch clamped to the data (no free rotation, no roll),
    // scroll keys on the arrows, no keyboard yaw / pitch / roll / zoom. The rest (wheel zoom, Insert overview, End,
    // Home, edge scroll, the land pitch spline) is Current Controls' retail-derived behaviour.
    ClassicRetail = 2,
};

// Options and rates. Options (legacy docs/re/P1_CAMERA_INPUT.md §3.1; the host copies them from the profile / options menu):
struct CameraTuning {
    TacticalCameraMode mode = TacticalCameraMode::CurrentControls;  // [port] Tactical camera mode
    bool chord_orbit = false;             // [port] Tactical 360: LMB + RMB chord orbit enabled
    float orbit_pan_smooth_time = 0.0f;   // [port] Tactical 360: optional mouse orbit/pan smoothing (0 = direct)
    float scroll_speed_option = 1.0f;  // IDC_SCROLL_SPEED_SLIDER (0..3; at least 0.1 is used; Defaults = 1.0)
    bool windowed = false;             // windowed: edge speed by distance past the edge, keys = Max; fullscreen: midpoint
    bool absolute_scrolling = true;    // IDC_ABSOLUTE_SCROLLING: off -> a middle drag push-scrolls instead of panning
    bool right_button_scroll = false;  // IDC_RIGHT_BUTTON_SCROLL: a right drag > 0.08 drag units acts as a middle drag
    bool both_buttons_rotate = false;  // IDC_BOTH_MOUSE_BUTTONS_ROTATE: left + right held rotates (4 x the Ctrl rate)
    // IDC_ALTERNATE_MOUSE_CONTROLS (#469, docs/re/GAMEPLAY_OPTIONS_AND_MOUSE.md t11 [H], table 0x9cf230): the right button
    // drags the camera from its first moved pixel (Ctrl: rotate); the middle button does not drag, and its release
    // always resets the camera. Galactic too (the right button drag-scrolls; the middle does not).
    bool alternate_mouse = false;
    int32_t push_dead_zone_px = 10;    // 5 x Tactical_Edge_Scroll_Region (the tactical value in galactic too)
    // [port: Gabriel] keyboard camera axes (the original has none; a mouse-like feel would be ~1.5 deg per mouse unit).
    float key_yaw_deg_per_s = 90.0f;
    float key_zoom_notches_per_s = 4.0f;
    // [port: Gabriel] (docs/DECISIONS.md "Camera and controls"): the tactical camera rotates freely on every axis - yaw,
    // pitch and roll unclamped (wrapped to -180..180), pitch keys / drag also on Land_Mode (whose data locks the pitch;
    // free_pitch_per_mouse_unit then applies), roll keys. false = the original clamps (Yaw/Pitch_Min/Max).
    bool free_rotation = true;
    float key_pitch_deg_per_s = 60.0f, key_roll_deg_per_s = 60.0f;
    float free_pitch_per_mouse_unit = -1.5f;
};
// #1185: the mode's fixed tuning on top of the options: Classic Retail turns free rotation off, the other modes on.
inline CameraTuning mode_tuning(CameraTuning t) {
    t.free_rotation = t.mode != TacticalCameraMode::ClassicRetail;
    return t;
}

// Terrain height under a world (x, y) (land maps; the host wraps terrain::Heightmap sampling).
using TerrainHeightFn = std::function<float(float x, float y)>;

// Galactic scroll box: union of centre +- half extent (= radius) over `items` (pass the planets).
CameraBox galactic_scroll_box(std::span<const Vec3> centres, std::span<const float> half_extents);

// Mean of `points` (summed in index order), nullopt when empty: the camera-jump target of a control group.
std::optional<Vec3> focus_point(std::span<const Vec3> points);

// [port] Unit quaternion for Tactical 360 orientation (rotates canonical camera basis R=+X, F=+Y, U=+Z to world).
struct CameraQuat {
    float w = 1.0f, x = 0.0f, y = 0.0f, z = 0.0f;
};

// [port] Selection 3D bounding sphere framing (Ctrl + Space in Tactical 360).
struct BoundingSphere {
    Vec3 center{};
    float radius = 0.0f;
    bool valid() const { return radius > 0.0f; }
};
struct FocusUnit {
    Vec3 position{};
    float radius = 0.0f;
};
BoundingSphere selection_bounding_sphere(std::span<const FocusUnit> units);
// Framing distance using the narrower of horizontal and vertical FOVs, clamped to [min_dist, max_dist].
float frame_sphere_distance(float radius, float fov_x_rad, float aspect, float min_dist, float max_dist, float padding = 1.25f);

class TacticalCameraController {
public:
    explicit TacticalCameraController(TacticalCameraConstants c = space_mode_defaults(),
                                      ScrollConstants s = UiConstants{}.tactical, CameraTuning t = {});

    const TacticalCameraConstants& constants() const { return c_; }
    void set_bounds(const CameraBox& b);
    const CameraBox& bounds() const { return box_; }
    // Effective look-at limits: x in [min + Side, max - Side], y in [min + Bottom, max - Top] (a positive buffer shrinks).
    CameraBox limits() const;

    // Pitch / yaw / distance / FOV / spline fraction back to the XML defaults (snapped); the look-at point stays.
    // The End key (hotkey slot 73, 0x2cf800(cam, 0)): retail restores the pose saved at map load (0x2d0770), value and
    // target with zero velocity, which is these defaults except the space distance: retail saves the distance at spline
    // fraction 1 (Distance_Max, 1900 vanilla) where this restores Distance_Default (1000) [M: nothing after the load traced].
    void reset();
    // #47 t11 (legacy docs/re/P1_CAMERA_INPUT.md 4.4 [H]). The Centre key (slot 74, 0x2ce460): pitch, yaw, FOV and distance
    // to the XML defaults (snapped), the look-at to the camera box centre on land or the origin in space, its height
    // snapped to the terrain (0 without); the spline fraction and the overview level are kept. 0x2ce460 itself does not
    // clamp; the pose build 0x2d0df0 clamps the look-at to the limits (4.6), done here at once by set_look_at.
    void centre(bool space);
    // #462 b_camera_t (0x2ce420 / 0x2cf880 [H], docs/re/BATTLE_CAM.md "b_camera_t"): whether pitch and yaw are at the XML
    // Pitch_Default / Yaw_Default, and the snap back to them (distance, FOV, the look-at and the overview kept). [port] the
    // free-rotation pitch offset and roll count as pitch.
    bool pitch_yaw_at_defaults() const;
    void reset_pitch_yaw();
    // The home look-at (0x2d0770, saved at map load from the map's 0x103 camera look-at): stored clamped to the current
    // limits, z as given. Default the origin.
    void set_home(Vec3 p);
    Vec3 home_look_at() const { return home_; }
    // The Home key (slot 75, tactical: 0x2cf800(cam, 1)): reset() (snapped, as retail writes value and target) plus the
    // home look-at, the height snapped to its z (terrain following then moves it).
    void home();
    void set_look_at(Vec3 p);  // clamped
    void set_yaw_deg(float y);
    void set_pitch_deg(float p);  // clamped; ignored while the land zoom spline drives pitch
    void set_distance(float d);   // clamped, immediate (no smoothing); also the matching spline fraction
    // [port] Explicit non-snapped scripted distance target (Lua Zoom_Camera) unaffected by multiplicative wheel zoom.
    void set_distance_target(float d);

    // [port] Tactical 360 easing, horizon leveling, selection follow, and transient-state cleanup (SavedCamera::restore).
    void level_horizon();
    void ease_reset();
    void ease_home();
    void start_follow(Vec3 target, std::optional<float> frame_distance = std::nullopt);
    void update_follow_target(Vec3 target);
    void stop_follow();
    bool following() const { return follow_active_; }
    void cancel_drag();
    void clear_transient_state();

    // One frame of user control: keys, edge scroll, mouse drags, wheel, then smoothing. dt = real seconds (capped at 1).
    void update(const InputState& in, const Bindings& keys, float dt);
    // Direct controls (update() uses these).
    void pan(float right, float forward);       // world units along the camera heading
    void rotate(float dyaw_deg, float dpitch_deg);
    void roll(float droll_deg);                 // [port: Gabriel] free rotation only
    void zoom(float notches);                   // + = in; moves the distance / FOV / spline-fraction targets
    void step(float dt);                        // smoothing towards the targets
    // Mouse drag mode of this frame (middle / right-scroll / both-buttons / chord drag).
    enum class Drag : uint8_t { None, Pan, Rotate, Roll };
    Drag drag() const { return drag_; }
    bool wants_cursor_lock() const { return tactical360() && (drag_ == Drag::Rotate || drag_ == Drag::Roll); }
    bool tactical360() const { return t_.mode == TacticalCameraMode::Tactical360; }
    // ui2 t06 (story SCROLL_LOCK, legacy docs/re/STORY_PRESENTATION_REWARDS.md 5.11): no key, edge or drag scrolling while set; rotation and zoom stay.
    void set_scroll_locked(bool locked) { scroll_locked_ = locked; }
    bool scroll_locked() const { return scroll_locked_; }

    // Overview zoom (see the header comment). Level 0 = normal, 1 / 2 = Tactical_Overview_* / *2.
    int32_t overview_level() const { return ov_level_; }
    int32_t shown_overview_level() const { return ov_hold_ > 0 ? ov_shown_ : ov_level_; }  // the level the pose belongs to
    int32_t max_overview_level() const;
    void set_overview(int32_t level);  // clamped to 0..max_overview_level()
    void toggle_overview();            // 0 -> 1 -> 2 -> 0 (hotkey slot 76)
    bool overview_transitioning() const { return ov_hold_ > 0; }  // the old view is still shown
    // #66: counts the overview level changes (zoom notches, toggle, set_overview; not reset()). Each one requests
    // retail's FrameEffectAlpha cross-fade (0x2ce520 / 0x2d07b0 call 0x25fb10(2), docs/re/FRAME_EFFECTS.md).
    uint32_t overview_changes() const { return ov_changes_; }
    // Terrain following: null = flat (look-at z as set). Setting a callback snaps the look-at height.
    void set_terrain_height(TerrainHeightFn fn);
    // Moves the look-at point (control-group camera jump, radar jump); yaw / pitch / zoom kept.
    void jump_to(Vec3 p);
    // [port: Gabriel] field of view setting (degrees, defined for 4:3 like the data; <= 0 = TacticalCameras.xml FOV).
    // Presentation only. Replaces the normal-zoom FOV; the overview levels keep their own.
    void set_fov_override(float degrees) { fov_override_ = degrees; }
    float roll_deg() const;
    const CameraTuning& tuning() const { return t_; }
    void set_tuning(const CameraTuning& t);

    Vec3 look_at() const { return look_; }
    float yaw_deg() const;
    float pitch_deg() const;     // effective (spline when engaged, overview blend)
    float distance() const;      // effective
    float target_distance() const { return dist_.target; }
    float fov_deg() const;       // effective (overview blend)
    float zoom_fraction() const;  // 0 = fully in, 1 = fully out (the smoothed spline fraction with splines)
    float strategic_distance_min() const;
    float strategic_distance_max() const;
    float spline_fraction_target() const { return spl_.target; }
    bool splines_engaged() const { return c_.use_splines && ov_level_ == 0; }
    float scroll_speed() const;   // world units / s of a held scroll key at the current distance
    // Smoothed scroll velocity in speed units / s (x 3e-4 x distance = world units / s; y screen-down) and a hard stop.
    float scroll_velocity_x() const { return scroll_vx_; }
    void stop_scroll() { scroll_vx_ = scroll_vy_ = 0.0f; }

    // #297 (pose build 0x2d0df0 [H]): a land camera (mode type 1; space is type 2) bounds its look-at by the view and lifts
    // the eye over the terrain. Set by the battle host; default off (space).
    void set_land_mode(bool land) { land_ = land; }
    bool land_mode() const { return land_; }
    // Land: the look-at bound of the view at `aspect` (0x2d0df0). m = h/tan(p) - h/tan(p + v/2) with h = the eye's height
    // over the look-at, p = the pose pitch, v = FOV / aspect (x 1.25 when wider than 4:3); the point m/2 ahead of the
    // look-at (along the heading) is clamped to the limits shrunk by m, high side first, and the correction moves the
    // stored look-at. Space: the plain limits. Idempotent; the host runs it once a frame after update(). [port] p, the FOV
    // and the distance are the effective pose (overview level, FOV setting, free rotation); no margin outside pitch
    // (0, 90] (free rotation) and never a negative one; bounds narrower than 2 m collapse to the box centre.
    // An overview level (flag +0x8c, set by 0x2cf2f0 [H]) has aspect x m to the sides and no forward shift.
    void bound_look_at(float aspect);

    // Pose for the renderer / picking, with the look-at bound of the view (bound_look_at). Land with terrain: when the eye
    // is less than Min_Height_Above_Terrain over the terrain under it, the eye and the view target are lifted by the
    // deficit (0x2d0df0 [H]: the pitch is kept, the stored look-at keeps its z).
    CameraParams params(float aspect) const;

private:
    struct Pose {
        float distance, pitch, fov;
    };
    struct Smoothed {
        float value = 0, target = 0, vel = 0;
        void snap(float v) { value = target = v, vel = 0; }
    };
    Pose normal_pose() const;
    void bound_delta(Vec3 look, float aspect, float& dx, float& dy) const;  // #297: the 0x2d0df0 correction
    Pose level_pose(int32_t level) const;
    Pose effective_pose() const;
    void overview_click(float notches);
    void mouse(const InputState& in);

    // Tactical 360 helpers
    CameraQuat default_quat() const;
    void sync_quat_from_euler();
    void sync_euler_from_quat();
    void update_stable_heading();
    void pan_basis(float& rx, float& ry, float& fx, float& fy) const;
    void pan_360(float right, float forward);
    float auto_pitch_360(float dist) const;
    float data_fov_360(float dist) const;
    float fov_360(float dist) const { return fov_override_ > 0.0f ? fov_override_ : data_fov_360(dist); }
    float pan_distance() const;
    float scroll_scale() const;
    float normal_fraction_from_distance(float dist) const;
    void update_overview_hysteresis();
    bool raycast_surface(float aspect, uint32_t w, uint32_t h, int32_t px, int32_t py, Vec3& hit) const;
    bool raycast_plane(float aspect, uint32_t w, uint32_t h, int32_t px, int32_t py, float plane_z, Vec3& hit) const;
    bool anchor_move_clipped(float dx, float dy, float aspect);
    void mouse_360(const InputState& in, float aspect, float dt);
    void update_360(const InputState& in, const Bindings& keys, float dt);
    void step_360(float dt);
    CameraParams params_360(float aspect) const;
    void start_orient_ease(CameraQuat target, float smooth_time = 0.16f);
    // the Tactical 360 halves of the public members (camera_360.cpp, #1184)
    bool pitch_yaw_at_defaults_360() const;
    void set_overview_360(int32_t level);
    void set_yaw_deg_360(float y);
    void set_pitch_deg_360(float p);
    void set_distance_360(float d);
    void rotate_360(float dyaw, float dpitch);
    void roll_360(float droll);
    void zoom_360(float notches);
    void bound_delta_360(Vec3 look, float aspect, float& dx, float& dy) const;
    // The camera distance along `arm` that keeps the eye clear of the ground: the land spring arm. #2171: an overview and
    // the way back from it keep the full distance over hills; needs_lift when the eye itself is not clear.
    float clear_distance_360(Vec3 look, Vec3 arm, float distance, bool& needs_lift) const;
    bool over_hills_360() const { return ov_level_ > 0 || overview_jump_; }
    float pitch_deg_360() const;
    float yaw_deg_360() const;
    float roll_deg_360() const;
    void enter_tactical360(const CameraTuning& t);
    void leave_tactical360(const CameraTuning& t);

    TacticalCameraConstants c_;
    ScrollConstants s_;
    CameraTuning t_;
    CameraBox box_;
    Vec3 look_{};
    Vec3 home_{};  // #47 t11: the look-at saved at map load
    bool land_ = false;  // #297: land camera (view-dependent look-at bound, terrain clearance)
    float yaw_ = 0, pitch_ = 50;
    Smoothed dist_, fov_, spl_, height_s_;
    Drag drag_ = Drag::None;
    bool drag_moved_ = false;  // the middle press moved: no reset on release
    float right_acc_ = 0.0f;   // right-button scroll: accumulated drag units
    bool right_active_ = false;
    // overview
    int32_t ov_level_ = 0;
    // A changed level is shown from the second step on (0x2cf2f0 counts 2 down): the first frame still draws the old view,
    // which the dissolve captures.
    static constexpr int32_t kOverviewHoldFrames = 2;
    int32_t ov_shown_ = 0;  // the level shown while ov_hold_ counts down
    int32_t ov_hold_ = 0;
    float ov_clicks_ = 0.0f;
    static constexpr double kOverviewLockout = 26.0 / 30.0;  // seconds; retail counts 26 logic frames, which stand still in a pause
    double ov_click_start_ = -1e30;  // the counted notches' window; the end of the lockout after a notch that still zoomed
    uint32_t ov_changes_ = 0;
    double time_ = 0.0;
    // terrain
    TerrainHeightFn height_;
    // [port: Gabriel] free rotation / FOV setting
    float pitch_free_ = 0.0f, roll_ = 0.0f, fov_override_ = 0.0f;
    float scroll_vx_ = 0.0f, scroll_vy_ = 0.0f;  // scroll smoothing (STRATEGIC_GAPS §7.1)
    bool scroll_locked_ = false;                  // ui2 t06

    // [port] Tactical 360 state (value-copyable for SavedCamera)
    CameraQuat q_{};
    CameraQuat q_target_{};        // for optional orbit smoothing
    bool q_smoothing_ = false;
    float stable_rx_ = 1.0f, stable_ry_ = 0.0f;  // last well-conditioned horizontal screen-right
    float drag_up_sign_ = 1.0f;    // latched at orbit drag start for pole continuity
    float key_up_sign_ = 1.0f;     // latched while yaw key held
    bool key_yaw_held_ = false;
    bool manual_pitch_ = false;    // land: player manually pitched off zoom pitch spline
    // Grab-pan state
    bool grab_anchored_ = false;
    Vec3 grab_anchor_{};
    // Wheel pointer-anchored zoom-in state
    bool zoom_anchor_active_ = false;
    struct ZoomAnchor {
        Vec3 world{};
        int32_t px_x = 0, px_y = 0;
        uint32_t w = 1, h = 1;
    } zoom_anchor_;
    // Easing states (Level Horizon, End, Home)
    bool orient_easing_ = false;
    // #2171: where the player looked before the margin to the map edge pushed the look-at; empty while nothing is pushed.
    // The push ends as the camera comes closer, and the ground height is taken here, so a push off a platform moves
    // nothing up or down.
    std::optional<Vec3> margin_from_;
    bool overview_jump_ = false;  // set_overview() until the distance arrives: the level is the chosen one
    CameraQuat orient_from_{};
    CameraQuat orient_to_{};
    Smoothed orient_t_{};
    float orient_smooth_time_ = 0.16f;
    bool pivot_easing_ = false;
    Smoothed pivot_x_{}, pivot_y_{}, pivot_z_{};
    // Selection follow state (Ctrl + Space / ScrollLock)
    bool follow_active_ = false;
    Vec3 follow_target_{};
    Vec3 follow_vel_{};
    // Land spring-arm clearance state
    float spring_arm_dist_ = 0.0f;
    bool spring_arm_active_ = false;
};

// 0x2cf2f0 -> 0x30efc0 [H]: retail hides the screen HUD in the overview levels. [port] Tactical 360 keeps it: its overview
// is part of the normal zoom range.
inline bool overview_hides_interface(const TacticalCameraController& c) { return !c.tactical360() && c.overview_level() > 0; }

// Galactic map camera (legacy docs/re/RENDER.md §3.5 [M], SPACE_AND_OPEN B.8): looks north (+Y) pitched down by
// -GMC_InitialPitchAngleDegrees, pulled back GMC_InitialPullbackDistance; zooming onto a planet blends
// (smoothstep over GMC_ZoomTime) to pitch -GMC_ZoomedPitch and pullback radius * fraction around
// planet + offset * radius.
class GalacticCameraController {
public:
    explicit GalacticCameraController(GalacticCameraConstants c = {}, ScrollConstants s = UiConstants{}.strategic,
                                      CameraTuning t = {});
    const GalacticCameraConstants& constants() const { return c_; }
    // Planet union box (galactic_scroll_box); the look-at is clamped to it widened by 15 % of each half extent.
    void set_bounds(const CameraBox& b);
    CameraBox limits() const;
    void set_look_at(Vec3 p);  // z := Galactic_Scroll_Plane
    void update(const InputState& in, const Bindings& keys, float dt);
    void pan(float dx, float dy);  // only while zoomed out and settled (zoom state 0)
    // ui2 t06 (story SCROLL_LOCK): no key, edge or drag scrolling while set; the wheel zoom stays.
    void set_scroll_locked(bool locked) { scroll_locked_ = locked; }
    bool scroll_locked() const { return scroll_locked_; }
    // Wheel: notches > 0 = zoom-in request for the host (take_zoom_in_request: the hovered or selected planet ->
    // zoom_to_planet), < 0 = zoom out from the settled zoomed view. No continuous zoom (legacy docs/re/P1_CAMERA_INPUT.md §5).
    void zoom(float notches);
    bool take_zoom_in_request() { return std::exchange(zoom_in_request_, false); }
    // Options (scroll slider, windowed, absolute / right-button scrolling); look-at, bounds, FOV and zoom state are kept.
    void set_tuning(const CameraTuning& t) { t_ = t; }
    const CameraTuning& tuning() const { return t_; }
    void zoom_to_planet(Vec3 planet, float radius);
    void zoom_out();
    void step(float dt);
    // #1250 (GALACTIC battle start, 0x2be640 conflict state 1 -> 2 -> 3 and the camera's dolly 0x44a1a0 / 0x44a3f0 [H]):
    // after the Fight answer the camera dollies to the conflict planet over GMC_Battle_Zoom_Time seconds of wall time
    // (step's dt), and the battle starts when it ends. With c = battle_dolly_curve(t / Zoom_Time): the look-at moves from
    // where it is to the planet's centre (the remaining distance (1 - c) x d), the pullback is GMC_InitialPullbackDistance
    // x (1 - 0.75 c) and the down pitch -GMC_InitialPitchAngleDegrees x (1 - 0.75 c) (retail writes both from the
    // constants, whatever the camera showed). It is done once the remaining distance is <= 5 (at once when the look-at is
    // already within 5 of the planet), and the look-at then snaps onto the planet. Once t + GMC_Battle_Fade_Time >= Zoom_Time a fade to black of 0.75 x Fade_Time
    // starts (0x44b300; FoC: from 0.25 s, black at 0.8125 s). Input does not move the camera meanwhile. [port] The near /
    // far plane scaling of the same update (both to a quarter over c) is not modelled.
    void start_battle_dolly(Vec3 planet);
    void end_battle_dolly();  // the camera returns to its pose from before the dolly
    bool battle_dolly() const { return dolly_; }
    bool battle_dolly_done() const { return dolly_ && dolly_done_; }
    float battle_fade_alpha() const;  // 0 clear .. 1 black

    Vec3 look_at() const;
    float pitch_deg() const;   // down angle (positive)
    float pullback() const;
    bool zoomed() const { return zoomed_; }
    bool dragging() const { return dragging_; }  // a middle / right-scroll drag holds the map
    bool transitioning() const { return t_anim_ < 1.0f; }
    // Zoom transition progress z (0..1, linear in time over GMC_ZoomTime, before the pose smoothstep; 1 = settled).
    // Direction: zoomed() (true = zooming / zoomed in, false = zooming / zoomed out).
    float zoom_progress() const { return t_anim_; }
    // Route-colour blend f: 0 zoomed out, z while zooming in, 1 - z while zooming out, 1 zoomed in. A reversal mid-way
    // restarts z at 0 (the pose blends from where it was), so f jumps there.
    float zoom_blend() const { return zoomed_ ? t_anim_ : 1.0f - t_anim_; }
    // Zoom state (GalacticCameraClass +0x44): 0 free, 1 zooming in, 2 zooming out, 3 zoomed in.
    int32_t zoom_state() const { return t_anim_ < 1.0f ? (zoomed_ ? 1 : 2) : (zoomed_ ? 3 : 0); }
    float scroll_velocity_x() const { return scroll_vx_; }  // key / edge scroll smoothing (ScrollConstants), world u / s
    void stop_scroll() { scroll_vx_ = scroll_vy_ = 0.0f; }
    // [port: Gabriel] horizontal field of view setting (degrees; <= 0 = atan(0.5), SPACE_AND_OPEN B.8). Presentation only.
    void set_fov_deg(float degrees) { fov_deg_ = degrees; }
    float fov_deg() const;
    CameraParams params(float aspect) const;

private:
    struct Pose {
        Vec3 look;
        float pitch, pullback;
    };
    Pose free_pose() const;
    Pose zoom_pose() const;
    Pose blended() const;
    GalacticCameraConstants c_;
    ScrollConstants s_;
    CameraTuning t_;
    CameraBox box_{-1e9f, -1e9f, 1e9f, 1e9f};
    Vec3 look_{};
    bool zoomed_ = false;
    bool zoom_in_request_ = false;
    bool dragging_ = false;
    Vec3 planet_{};
    float planet_radius_ = 0;
    Pose from_{};
    float t_anim_ = 1.0f;
    bool dolly_ = false, dolly_done_ = false;
    Vec3 dolly_from_{}, dolly_to_{};
    float dolly_t_ = 0.0f, dolly_c_ = 0.0f, dolly_fade_start_ = -1.0f;
    float fov_deg_ = 0.0f;
    float scroll_vx_ = 0.0f, scroll_vy_ = 0.0f;
    bool scroll_locked_ = false;  // ui2 t06
};

}  // namespace alamo::ui
