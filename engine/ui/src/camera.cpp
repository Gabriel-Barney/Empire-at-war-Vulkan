#include "alamo/ui/camera.hpp"
#include "alamo/ui/picking.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <utility>

#include "alamo/data/values.hpp"
#include "alamo/data/xml.hpp"
#include "camera_detail.hpp"

namespace alamo::ui {

float tactical_fov_x(float fov_degrees, float aspect) {
    const float f = fov_degrees * kDegToRad;
    if (aspect <= 4.0f / 3.0f + 1e-4f) return f;
    return 2.0f * std::atan(std::tan(0.5f * f) * 0.75f * 16.0f / 9.0f);
}

float galactic_fov_x(float fov_x_4_3, float aspect) {
    if (aspect <= 4.0f / 3.0f + 1e-4f) return fov_x_4_3;
    return 2.0f * std::atan(std::tan(0.5f * fov_x_4_3) * aspect * 0.75f);
}

float Spline::eval(float t, float fallback) const {
    const size_t n = x.size() < y.size() ? x.size() : y.size();
    if (n == 0) return fallback;
    if (t <= x[0]) return y[0];
    for (size_t i = 1; i < n; ++i) {
        if (t <= x[i]) {
            const float span = x[i] - x[i - 1];
            const float u = span > 0.0f ? (t - x[i - 1]) / span : 1.0f;
            return y[i - 1] + (y[i] - y[i - 1]) * u;
        }
    }
    return y[n - 1];
}

std::optional<Vec3> focus_point(std::span<const Vec3> points) {
    if (points.empty()) return std::nullopt;
    double x = 0, y = 0, z = 0;
    for (const Vec3& p : points) {
        x += static_cast<double>(p.x);
        y += static_cast<double>(p.y);
        z += static_cast<double>(p.z);
    }
    const double n = static_cast<double>(points.size());
    return Vec3{static_cast<float>(x / n), static_cast<float>(y / n), static_cast<float>(z / n)};
}

BoundingSphere selection_bounding_sphere(std::span<const FocusUnit> units) {
    if (units.empty()) return {};
    Vec3 lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};
    for (const FocusUnit& u : units) {
        const float r = std::max(u.radius, 0.0f);
        lo.x = std::min(lo.x, u.position.x - r);
        lo.y = std::min(lo.y, u.position.y - r);
        lo.z = std::min(lo.z, u.position.z - r);
        hi.x = std::max(hi.x, u.position.x + r);
        hi.y = std::max(hi.y, u.position.y + r);
        hi.z = std::max(hi.z, u.position.z + r);
    }
    BoundingSphere s;
    s.center = {0.5f * (lo.x + hi.x), 0.5f * (lo.y + hi.y), 0.5f * (lo.z + hi.z)};
    float max_r = 0.0f;
    for (const FocusUnit& u : units) {
        const float dx = u.position.x - s.center.x, dy = u.position.y - s.center.y, dz = u.position.z - s.center.z;
        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz) + std::max(u.radius, 1.0f);
        if (dist > max_r) max_r = dist;
    }
    s.radius = std::max(max_r, 1.0f);
    return s;
}

float frame_sphere_distance(float radius, float fov_x_rad, float aspect, float min_dist, float max_dist, float padding) {
    const float r = std::max(radius, 1.0f);
    const float asp = aspect > 0.1f ? aspect : 1.0f;
    const float fx = std::clamp(fov_x_rad, 0.1f, kPi - 0.1f);
    const float fy = 2.0f * std::atan(std::tan(0.5f * fx) / asp);
    const float half = 0.5f * std::min(fx, fy);
    const float sin_half = std::sin(std::clamp(half, 0.05f, 1.5f));
    const float d = (r / sin_half) * std::max(padding, 1.0f);
    const float lo = std::max(min_dist, 1.0f);
    const float hi = std::max(max_dist, lo);
    return std::clamp(d, lo, hi);
}

// ---- constants -----------------------------------------------------------------------------------------
TacticalCameraConstants space_mode_defaults() { return {}; }

TacticalCameraConstants land_mode_defaults() {
    TacticalCameraConstants c;
    c.name = "Land_Mode";
    c.pitch_default = 50, c.pitch_min = 50, c.pitch_max = 50, c.pitch_per_mouse_unit = 0;
    c.pitch_per_zoom_unit = -30, c.pitch_when_zoomed_in = 15, c.pitch_zoom_begin_fraction = 0.1f;
    c.yaw_default = 0, c.yaw_min = -1000, c.yaw_max = 1000, c.yaw_per_mouse_unit = 1.5f;
    c.fov_default = 55, c.fov_min = 25, c.fov_max = 55, c.fov_smooth_time = 0.05f, c.fov_per_mouse_unit = 0;
    c.distance_default = 460, c.distance_min = 170, c.distance_max = 460, c.distance_smooth_time = 0.21f;
    c.distance_per_mouse_unit = 100;
    c.use_splines = true;
    c.pitch_spline = {{0.0f, 0.35f, 1.0f, 1.1f}, {27.0f, 45.0f, 55.0f, 55.0f}};
    c.distance_spline = {{0.0f, 0.3f, 1.0f}, {170.0f, 220.0f, 460.0f}};
    c.spline_steps = 15;
    c.overview_distance = 1000, c.overview_pitch = 65, c.overview_fov = 55, c.overview_clicks = 4;
    c.overview_click_time = 1.5f;
    c.overview_distance2 = 1600, c.overview_pitch2 = 80, c.overview_fov2 = 70;
    c.location_follows_terrain = true, c.min_height_above_terrain = 20;
    c.height_up_smooth_time = 0.3f, c.height_down_smooth_time = 1.0f;
    c.near_clip = 10, c.far_clip = 7000, c.fade_begin = 1100, c.fade_end = 1300;
    c.side_bounds_buffer = 0, c.top_bounds_buffer = 0, c.bottom_bounds_buffer = 0;
    return c;
}

TacticalCameraConstants unlocked_defaults() {
    TacticalCameraConstants c;
    c.name = "Unlocked";
    c.pitch_default = 34, c.pitch_min = 0, c.pitch_max = 80, c.pitch_per_mouse_unit = -1.5f;
    c.pitch_per_zoom_unit = 0, c.pitch_when_zoomed_in = 34, c.pitch_zoom_begin_fraction = -1;
    c.yaw_min = -360, c.yaw_max = 360;
    c.fov_default = 55, c.fov_min = 55, c.fov_max = 55, c.fov_smooth_time = 0.1f;
    c.distance_default = 900, c.distance_min = 0, c.distance_max = 60000, c.distance_per_mouse_unit = 50;
    c.overview_distance = 2500, c.overview_clicks = 99, c.overview_click_time = 0;
    c.near_clip = 1, c.far_clip = 60000, c.fade_begin = 10000, c.fade_end = 11000;
    c.side_bounds_buffer = 0, c.top_bounds_buffer = 0, c.bottom_bounds_buffer = 0;
    return c;
}

namespace {
void read_f(const data::XmlNode& n, std::string_view tag, float& v) {
    const data::XmlNode c = n.child(tag);
    if (c) v = data::parse_float_or(c.text_trimmed(), v);
}
void read_i(const data::XmlNode& n, std::string_view tag, int32_t& v) {
    const data::XmlNode c = n.child(tag);
    if (c) v = data::parse_int_or(c.text_trimmed(), v);
}
void read_b(const data::XmlNode& n, std::string_view tag, bool& v) {
    const data::XmlNode c = n.child(tag);
    if (!c) return;
    if (auto b = data::parse_bool(c.text_trimmed())) {
        v = *b;
    } else if (auto i = data::parse_int(c.text_trimmed())) {
        v = *i != 0;
    }
}
void read_spline(const data::XmlNode& n, std::string_view tag, Spline& s) {
    const data::XmlNode c = n.child(tag);
    if (!c) return;
    float buf[64];
    const size_t k = data::parse_floats(c.text_trimmed(), buf, 64) / 2;
    s.x.clear();
    s.y.clear();
    for (size_t i = 0; i < k; ++i) {
        s.x.push_back(buf[2 * i]);
        s.y.push_back(buf[2 * i + 1]);
    }
}
void read_v3(const data::XmlNode& n, std::string_view tag, Vec3& v) {
    const data::XmlNode c = n.child(tag);
    if (!c) return;
    float b[3];
    if (data::parse_floats(c.text_trimmed(), b, 3) == 3) v = {b[0], b[1], b[2]};
}
}  // namespace

size_t parse_tactical_cameras(const data::XmlNode& root, std::vector<TacticalCameraConstants>& out) {
    size_t count = 0;
    for (data::XmlNode n : root.children("TacticalCamera")) {
        TacticalCameraConstants c;
        c.name = std::string(n.attribute("Name"));
        read_f(n, "Pitch_Default", c.pitch_default);
        read_f(n, "Pitch_Min", c.pitch_min);
        read_f(n, "Pitch_Max", c.pitch_max);
        read_f(n, "Pitch_Per_Mouse_Unit", c.pitch_per_mouse_unit);
        read_f(n, "Pitch_Per_Zoom_Unit", c.pitch_per_zoom_unit);
        read_f(n, "Pitch_When_Zoomed_In", c.pitch_when_zoomed_in);
        read_f(n, "Pitch_Zoom_Begin_Fraction", c.pitch_zoom_begin_fraction);
        read_f(n, "Yaw_Default", c.yaw_default);
        read_f(n, "Yaw_Min", c.yaw_min);
        read_f(n, "Yaw_Max", c.yaw_max);
        read_f(n, "Yaw_Per_Mouse_Unit", c.yaw_per_mouse_unit);
        read_f(n, "Fov_Default", c.fov_default);
        read_f(n, "Fov_Min", c.fov_min);
        read_f(n, "Fov_Max", c.fov_max);
        read_f(n, "Fov_Smooth_Time", c.fov_smooth_time);
        read_f(n, "Fov_Per_Mouse_Unit", c.fov_per_mouse_unit);
        read_f(n, "Distance_Default", c.distance_default);
        read_f(n, "Distance_Min", c.distance_min);
        read_f(n, "Distance_Max", c.distance_max);
        read_f(n, "Distance_Smooth_Time", c.distance_smooth_time);
        read_f(n, "Distance_Per_Mouse_Unit", c.distance_per_mouse_unit);
        read_b(n, "Use_Splines", c.use_splines);
        read_spline(n, "Pitch_Spline", c.pitch_spline);
        read_spline(n, "Distance_Spline", c.distance_spline);
        read_i(n, "Spline_Steps", c.spline_steps);
        read_f(n, "Spline_Smooth_Time", c.spline_smooth_time);
        read_f(n, "Tactical_Overview_Distance", c.overview_distance);
        read_f(n, "Tactical_Overview_Pitch", c.overview_pitch);
        read_f(n, "Tactical_Overview_FOV", c.overview_fov);
        read_i(n, "Tactical_Overview_Clicks", c.overview_clicks);
        read_f(n, "Tactical_Overview_Click_Time", c.overview_click_time);
        read_f(n, "Tactical_Overview_Distance2", c.overview_distance2);
        read_f(n, "Tactical_Overview_Pitch2", c.overview_pitch2);
        read_f(n, "Tactical_Overview_FOV2", c.overview_fov2);
        read_b(n, "Location_Follows_Terrain", c.location_follows_terrain);
        read_f(n, "Min_Height_Above_Terrain", c.min_height_above_terrain);
        read_f(n, "MinHeightAboveTerrain", c.min_height_above_terrain);
        read_f(n, "Location_Height_Up_Smooth_Time", c.height_up_smooth_time);
        read_f(n, "Location_Height_Down_Smooth_Time", c.height_down_smooth_time);
        read_f(n, "Near_Clip", c.near_clip);
        read_f(n, "Far_Clip", c.far_clip);
        read_f(n, "Object_Fade_Begin", c.fade_begin);
        read_f(n, "Object_Fade_End", c.fade_end);
        read_f(n, "Side_Bounds_Buffer", c.side_bounds_buffer);
        read_f(n, "Top_Bounds_Buffer", c.top_bounds_buffer);
        read_f(n, "Bottom_Bounds_Buffer", c.bottom_bounds_buffer);
        out.push_back(std::move(c));
        ++count;
    }
    return count;
}

const TacticalCameraConstants* find_camera(const std::vector<TacticalCameraConstants>& v, std::string_view name) {
    for (const TacticalCameraConstants& c : v) {
        if (c.name.size() != name.size()) continue;
        bool eq = true;
        for (size_t i = 0; i < name.size() && eq; ++i) {
            const auto lo = [](char ch) { return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch - 'A' + 'a') : ch; };
            eq = lo(c.name[i]) == lo(name[i]);
        }
        if (eq) return &c;
    }
    return nullptr;
}

UiConstants parse_ui_constants(const data::XmlNode& g) {
    UiConstants u;
    read_i(g, "Tactical_Edge_Scroll_Region", u.tactical.edge_region_px);
    read_f(g, "Tactical_Max_Scroll_Speed", u.tactical.max_speed);
    read_f(g, "Tactical_Min_Scroll_Speed", u.tactical.min_speed);
    read_i(g, "Tactical_Offscreen_Scroll_Region", u.tactical.offscreen_region_px);
    read_i(g, "Strategic_Edge_Scroll_Region", u.strategic.edge_region_px);
    read_f(g, "Strategic_Max_Scroll_Speed", u.strategic.max_speed);
    read_f(g, "Strategic_Min_Scroll_Speed", u.strategic.min_speed);
    read_i(g, "Strategic_Offscreen_Scroll_Region", u.strategic.offscreen_region_px);
    float push = u.tactical.push_speed_modifier;
    read_f(g, "Push_Scroll_Speed_Modifier", push);
    u.tactical.push_speed_modifier = u.strategic.push_speed_modifier = push;
    float decel = u.tactical.deceleration, accel = u.tactical.acceleration;
    read_f(g, "Scroll_Deceleration_Factor", decel);
    read_f(g, "Scroll_Acceleration_Factor", accel);
    u.tactical.deceleration = u.strategic.deceleration = decel;
    u.tactical.acceleration = u.strategic.acceleration = accel;
    GalacticCameraConstants& c = u.galactic;
    read_f(g, "GMC_InitialPitchAngleDegrees", c.initial_pitch_deg);
    read_f(g, "GMC_ZoomedPitchAngleDegrees", c.zoomed_pitch_deg);
    read_f(g, "GMC_InitialPullbackDistance", c.initial_pullback);
    read_f(g, "GMC_ZoomedPullbackPlanetRadiusFraction", c.zoomed_pullback_radius_fraction);
    read_v3(g, "GMC_ZoomedPositionOffsetPlanetRadiusFractions", c.zoomed_offset_radius_fractions);
    read_f(g, "GMC_ZoomTime", c.zoom_time);
    read_f(g, "GMC_Battle_Zoom_Time", c.battle_zoom_time);  // #1250
    read_f(g, "GMC_Battle_Fade_Time", c.battle_fade_time);
    read_f(g, "Galactic_Right_Button_Scroll_Speed_Factor", c.right_button_scroll_factor);
    read_f(g, "Galactic_Scroll_Plane", c.scroll_plane);
    read_v3(g, "Starting_Galactic_Camera_Position", c.start_position);
    read_f(g, "MinimumDragDistance", u.minimum_drag_distance);
    read_f(g, "MinimumDragSelectDistance", u.minimum_drag_select_distance);
    // ledger: consumes GameConstants.Land_Tactical_Camera_Locked
    read_b(g, "Land_Tactical_Camera_Locked", u.land_camera_locked);
    // ledger: consumes GameConstants.Space_Tactical_Camera_Locked
    read_b(g, "Space_Tactical_Camera_Locked", u.space_camera_locked);
    return u;
}

std::string_view tactical_camera_name(bool space, const UiConstants& u) {
    if (!(space ? u.space_camera_locked : u.land_camera_locked)) return "Unlocked";
    return space ? "Space_Mode" : "Land_Mode";
}

// ---- shared helpers: camera_detail.hpp ---------------------------------------------------------------
using namespace camera_detail;

void scroll_smooth(float tx, float ty, float dt, const ScrollConstants& s, float& vx, float& vy) {
    const float n = dt * s.reference_rate;  // updates of the original in this frame
    if (!(n > 0.0f)) return;
    if (tx == 0.0f && ty == 0.0f) {
        if (vx == 0.0f && vy == 0.0f) return;
        const float k = s.deceleration > 1.0f ? std::pow(1.0f / s.deceleration, n) : 0.0f;  // [port] <= 1: stop at once
        vx *= k;
        vy *= k;
        const float stop = 0.1f * s.reference_rate;  // 0.1 speed units per update
        if (std::fabs(vx) < stop && std::fabs(vy) < stop) vx = vy = 0.0f;
        return;
    }
    // Per component, clamped so it never passes the target; a zero target component is cut at once.
    auto acc = [&](float& v, float t) {
        if (t == 0.0f) {
            v = 0.0f;
            return;
        }
        if (!(s.acceleration > 0.0f)) {  // [port] no acceleration: the target at once
            v = t;
            return;
        }
        const float next = v + s.acceleration * t * n;
        v = t > 0.0f ? std::min(next, t) : std::max(next, t);
    };
    acc(vx, tx);
    acc(vy, ty);
}

void smooth_cd(float& value, float& velocity, float target, float smooth_time, float dt) {
    if (!(smooth_time > 0.0f)) {
        value = target;
        velocity = 0.0f;
        return;
    }
    if (!(dt > 0.0f)) return;
    const float omega = 2.0f / smooth_time;
    const float x = omega * dt;
    const float e = 1.0f / (1.0f + x + 0.48f * x * x + 0.235f * x * x * x);
    const float c = value - target;
    const float tmp = (velocity + omega * c) * dt;
    velocity = (velocity - omega * tmp) * e;
    value = target + (c + tmp) * e;
}

CameraBox galactic_scroll_box(std::span<const Vec3> centres, std::span<const float> half_extents) {
    if (centres.empty()) return {0, 0, 0, 0};
    CameraBox b{1e30f, 1e30f, -1e30f, -1e30f};
    for (size_t i = 0; i < centres.size(); ++i) {
        const float h = i < half_extents.size() ? half_extents[i] : 0.0f;
        b.min_x = std::min(b.min_x, centres[i].x - h);
        b.min_y = std::min(b.min_y, centres[i].y - h);
        b.max_x = std::max(b.max_x, centres[i].x + h);
        b.max_y = std::max(b.max_y, centres[i].y + h);
    }
    return b;
}

// ---- tactical -------------------------------------------------------------------------------------------
TacticalCameraController::TacticalCameraController(TacticalCameraConstants c, ScrollConstants s, CameraTuning t)
    : c_(std::move(c)), s_(s), t_(t) {
    reset();
}

void TacticalCameraController::set_bounds(const CameraBox& b) {
    box_ = b;
    set_look_at(look_);
}

CameraBox TacticalCameraController::limits() const {
    CameraBox l{box_.min_x + c_.side_bounds_buffer, box_.min_y + c_.bottom_bounds_buffer,
                box_.max_x - c_.side_bounds_buffer, box_.max_y - c_.top_bounds_buffer};
    if (l.min_x > l.max_x) l.min_x = l.max_x = 0.5f * (box_.min_x + box_.max_x);
    if (l.min_y > l.max_y) l.min_y = l.max_y = 0.5f * (box_.min_y + box_.max_y);
    return l;
}

void TacticalCameraController::reset() {
    yaw_ = clampf(c_.yaw_default, c_.yaw_min, c_.yaw_max);
    pitch_ = clampf(c_.pitch_default, c_.pitch_min, c_.pitch_max);
    dist_.snap(clampf(c_.distance_default, c_.distance_min, c_.distance_max));
    fov_.snap(clampf(c_.fov_default, c_.fov_min, c_.fov_max));
    spl_.snap(1.0f);  // zoomed out (0x2cf800)
    ov_level_ = 0;
    ov_hold_ = 0;
    ov_clicks_ = 0.0f;
    pitch_free_ = roll_ = 0.0f;
    manual_pitch_ = false;
    orient_easing_ = false;
    pivot_easing_ = false;
    zoom_anchor_active_ = false;
    grab_anchored_ = false;
    q_smoothing_ = false;
    spring_arm_active_ = false;
    q_ = default_quat();
    q_target_ = q_;
    const float yr = yaw_ * kDegToRad;
    stable_rx_ = std::cos(yr);
    stable_ry_ = -std::sin(yr);
}

bool TacticalCameraController::pitch_yaw_at_defaults() const {
    if (tactical360()) return pitch_yaw_at_defaults_360();
    return yaw_ == clampf(c_.yaw_default, c_.yaw_min, c_.yaw_max) && pitch_ == clampf(c_.pitch_default, c_.pitch_min, c_.pitch_max) &&
           pitch_free_ == 0.0f && roll_ == 0.0f;
}

void TacticalCameraController::reset_pitch_yaw() {
    yaw_ = clampf(c_.yaw_default, c_.yaw_min, c_.yaw_max);
    pitch_ = clampf(c_.pitch_default, c_.pitch_min, c_.pitch_max);
    pitch_free_ = roll_ = 0.0f;
    manual_pitch_ = false;
    orient_easing_ = false;
    q_smoothing_ = false;
    q_ = default_quat();
    q_target_ = q_;
    const float yr = yaw_ * kDegToRad;
    stable_rx_ = std::cos(yr);
    stable_ry_ = -std::sin(yr);
}

void TacticalCameraController::centre(bool space) {
    // 0x2ce460: the record defaults (value and target; [port] clamped as reset() does), the spline fraction kept.
    yaw_ = clampf(c_.yaw_default, c_.yaw_min, c_.yaw_max);
    pitch_ = clampf(c_.pitch_default, c_.pitch_min, c_.pitch_max);
    dist_.snap(clampf(c_.distance_default, c_.distance_min, c_.distance_max));
    fov_.snap(clampf(c_.fov_default, c_.fov_min, c_.fov_max));
    pitch_free_ = roll_ = 0.0f;  // [port: Gabriel] free rotation: the orientation is the default one
    manual_pitch_ = false;
    stop_follow();
    clear_transient_state();
    q_ = default_quat();
    q_target_ = q_;
    const float yr = yaw_ * kDegToRad;
    stable_rx_ = std::cos(yr);
    stable_ry_ = -std::sin(yr);
    const Vec3 c = space ? Vec3{0.0f, 0.0f, 0.0f} : Vec3{0.5f * (box_.min_x + box_.max_x), 0.5f * (box_.min_y + box_.max_y), 0.0f};
    set_look_at(c);
    // 0x2d0670(cam, 1): the height is the terrain's under the new look-at, snapped; 0 without terrain following.
    look_.z = height_ && c_.location_follows_terrain ? height_(look_.x, look_.y) : 0.0f;
    height_s_.snap(look_.z);
}

void TacticalCameraController::set_home(Vec3 p) {
    const CameraBox l = limits();  // 0x2d0820 runs before the save
    home_ = {clampf(p.x, l.min_x, l.max_x), clampf(p.y, l.min_y, l.max_y), p.z};
}

void TacticalCameraController::home() {
    stop_follow();
    reset();
    set_look_at(home_);
    height_s_.snap(look_.z);  // 0x2cf800: height current and target = the saved z, velocity 0
}

void TacticalCameraController::set_look_at(Vec3 p) {
    const CameraBox l = limits();
    look_ = {clampf(p.x, l.min_x, l.max_x), clampf(p.y, l.min_y, l.max_y), p.z};
    margin_from_.reset();
}

void TacticalCameraController::set_terrain_height(TerrainHeightFn fn) {
    height_ = std::move(fn);
    if (height_ && c_.location_follows_terrain) {
        look_.z = height_(look_.x, look_.y);
        height_s_.snap(look_.z);
    }
}

void TacticalCameraController::jump_to(Vec3 p) {
    stop_follow();
    pivot_easing_ = false;
    zoom_anchor_active_ = false;
    grab_anchored_ = false;
    set_look_at(p);
    if (height_ && c_.location_follows_terrain) {
        look_.z = height_(look_.x, look_.y);
        height_s_.snap(look_.z);
    }
}

void TacticalCameraController::set_tuning(const CameraTuning& t) {
    const bool was_360 = tactical360();
    const bool now_360 = t.mode == TacticalCameraMode::Tactical360;
    if (!was_360 && now_360) return enter_tactical360(t);
    if (was_360 && !now_360) return leave_tactical360(t);
    t_ = t;
}

void TacticalCameraController::cancel_drag() {
    drag_ = Drag::None;
    drag_moved_ = false;
    right_acc_ = 0.0f;
    right_active_ = false;
    grab_anchored_ = false;
    key_yaw_held_ = false;
}

void TacticalCameraController::clear_transient_state() {
    cancel_drag();
    scroll_vx_ = scroll_vy_ = 0.0f;
    zoom_anchor_active_ = false;
    follow_active_ = false;
    follow_vel_ = {};
    orient_easing_ = false;
    pivot_easing_ = false;
    q_smoothing_ = false;
    q_target_ = q_;
    spring_arm_active_ = false;
}

void TacticalCameraController::start_follow(Vec3 target, std::optional<float> frame_distance) {
    const CameraBox l = limits();
    follow_target_ = {clampf(target.x, l.min_x, l.max_x), clampf(target.y, l.min_y, l.max_y), target.z};
    follow_active_ = true;
    pivot_easing_ = false;
    zoom_anchor_active_ = false;
    grab_anchored_ = false;
    if (frame_distance) {
        const float lo = tactical360() ? strategic_distance_min() : c_.distance_min;
        const float hi = tactical360() ? strategic_distance_max() : c_.distance_max;
        dist_.target = clampf(*frame_distance, lo, hi);
        if (!tactical360()) {
            const float span = c_.distance_max - c_.distance_min;
            if (span > 0.0f) spl_.target = clampf((dist_.target - c_.distance_min) / span, 0.0f, 1.0f);
        }
    }
}

void TacticalCameraController::update_follow_target(Vec3 target) {
    if (!follow_active_) return;
    const CameraBox l = limits();
    follow_target_ = {clampf(target.x, l.min_x, l.max_x), clampf(target.y, l.min_y, l.max_y), target.z};
}

void TacticalCameraController::stop_follow() {
    follow_active_ = false;
    follow_vel_ = {};
}

// ---- overview ----
int32_t TacticalCameraController::max_overview_level() const {
    if (!(c_.overview_distance > 0.0f)) return 0;
    return c_.overview_distance2 > c_.overview_distance ? 2 : 1;
}

TacticalCameraController::Pose TacticalCameraController::normal_pose() const {
    float pitch = pitch_, dist = dist_.value;
    if (c_.use_splines) {  // §4.3: in force from the first frame
        pitch = c_.pitch_spline.eval(spl_.value, pitch_);
        dist = c_.distance_spline.eval(spl_.value, dist_.value);
    } else {
        const float b = c_.pitch_zoom_begin_fraction, f = zoom_fraction();
        if (b > 0.0f && f < b) pitch = pitch_ + (c_.pitch_when_zoomed_in - pitch_) * (b - f) / b;  // local only
    }
    return {dist, pitch_free_ != 0.0f ? wrap180(pitch + pitch_free_) : pitch, fov_override_ > 0.0f ? fov_override_ : fov_.value};
}

TacticalCameraController::Pose TacticalCameraController::level_pose(int32_t level) const {
    const Pose n = normal_pose();
    if (level <= 0) return n;
    const bool two = level >= 2;
    const float d = two ? c_.overview_distance2 : c_.overview_distance;
    const float p = two ? c_.overview_pitch2 : c_.overview_pitch;
    const float f = two ? c_.overview_fov2 : c_.overview_fov;
    // A player's FOV holds here too: the data's narrower one would magnify the view on the way out (#1817).
    return {d, p < 0.0f ? n.pitch : clampf(p, -89.0f, 89.0f), f > 0.0f && fov_override_ <= 0.0f ? f : n.fov};
}

TacticalCameraController::Pose TacticalCameraController::effective_pose() const { return level_pose(shown_overview_level()); }

void TacticalCameraController::set_overview(int32_t level) {
    level = level < 0 ? 0 : (level > max_overview_level() ? max_overview_level() : level);
    if (tactical360()) return set_overview_360(level);
    if (level == ov_level_) return;
    ov_shown_ = shown_overview_level();
    ov_level_ = level;
    ov_hold_ = kOverviewHoldFrames;
    ++ov_changes_;
    ov_clicks_ = 0.0f;
}

void TacticalCameraController::toggle_overview() {
    const int32_t m = max_overview_level();
    set_overview(ov_level_ >= m ? 0 : ov_level_ + 1);
}

void TacticalCameraController::overview_click(float notches) {
    if (c_.overview_clicks <= 0 || ov_level_ >= max_overview_level()) return;
    if (ov_clicks_ <= 0.0f || time_ - ov_click_start_ > static_cast<double>(c_.overview_click_time)) {
        ov_clicks_ = 0.0f;
        ov_click_start_ = time_;
    }
    ov_clicks_ += notches;
    if (ov_clicks_ >= static_cast<float>(c_.overview_clicks) - 1e-4f) set_overview(ov_level_ + 1);
}
float TacticalCameraController::yaw_deg() const {
    return tactical360() ? yaw_deg_360() : yaw_;
}
float TacticalCameraController::roll_deg() const {
    return tactical360() ? roll_deg_360() : roll_;
}
void TacticalCameraController::set_yaw_deg(float y) {
    if (tactical360()) return set_yaw_deg_360(y);
    yaw_ = t_.free_rotation ? wrap180(y) : clampf(y, c_.yaw_min, c_.yaw_max);
}
void TacticalCameraController::set_pitch_deg(float p) {
    if (tactical360()) return set_pitch_deg_360(p);
    pitch_ = t_.free_rotation ? wrap180(p) : clampf(p, c_.pitch_min, c_.pitch_max);
}
void TacticalCameraController::set_distance(float d) {
    zoom_anchor_active_ = false;
    if (tactical360()) return set_distance_360(d);
    dist_.snap(clampf(d, c_.distance_min, c_.distance_max));
    const float span = c_.distance_max - c_.distance_min;
    spl_.snap(span > 0.0f ? clampf((dist_.value - c_.distance_min) / span, 0.0f, 1.0f) : 1.0f);  // [port]
}
void TacticalCameraController::set_distance_target(float d) {
    zoom_anchor_active_ = false;
    const float clamped = clampf(d, c_.distance_min, c_.distance_max);
    dist_.target = clamped;
    const float span = c_.distance_max - c_.distance_min;
    spl_.target = span > 0.0f ? clampf((clamped - c_.distance_min) / span, 0.0f, 1.0f) : 1.0f;
}

void TacticalCameraController::pan(float right, float forward) {
    if (tactical360()) return pan_360(right, forward);
    const float y = yaw_ * kDegToRad;
    const float fx = std::sin(y), fy = std::cos(y);  // forward; right = (fy, -fx)
    set_look_at({look_.x + right * fy + forward * fx, look_.y - right * fx + forward * fy, look_.z});
}

void TacticalCameraController::rotate(float dyaw, float dpitch) {
    if (tactical360()) return rotate_360(dyaw, dpitch);
    if (t_.free_rotation) {  // [port: Gabriel] no clamps; the pitch goes on top of the data / spline pitch
        yaw_ = wrap180(yaw_ + dyaw);
        pitch_free_ = wrap180(pitch_free_ + dpitch);
        return;
    }
    yaw_ = clampf(wrap180(yaw_ + dyaw), c_.yaw_min, c_.yaw_max);
    pitch_ = clampf(pitch_ + dpitch, c_.pitch_min, c_.pitch_max);
}

void TacticalCameraController::roll(float droll) {
    if (tactical360()) return roll_360(droll);
    if (t_.free_rotation) roll_ = wrap180(roll_ + droll);
}

void TacticalCameraController::zoom(float notches) {
    if (notches == 0.0f) return;
    if (tactical360()) return zoom_360(notches);
    if (ov_level_ > 0) {  // overview: in -> down one level (0x2ce520: 2 -> 1, 1 -> 0 [H]), out -> towards the next level
        if (notches > 0.0f) set_overview(ov_level_ - 1);
        else overview_click(-notches);
        return;
    }
    // #1817 (0x2ce520 [H]): notches out count towards the overview only once the smoothed distance has arrived, and not
    // for 26 logic frames after the last notch that still zoomed. A quick roll out therefore stops at the normal view.
    if (notches < 0.0f) {
        if (dist_.value < c_.distance_max - 0.5f) {
            ov_clicks_ = 0.0f;
            ov_click_start_ = time_ + kOverviewLockout;
        } else if (time_ >= ov_click_start_) {
            overview_click(-notches);
        }
    }
    dist_.target = clampf(dist_.target - notches * c_.distance_per_mouse_unit, c_.distance_min, c_.distance_max);
    fov_.target = clampf(fov_.target - notches * c_.fov_per_mouse_unit, c_.fov_min, c_.fov_max);
    if (c_.spline_steps > 0) spl_.target = clampf(spl_.target - notches / static_cast<float>(c_.spline_steps), 0.0f, 1.0f);
}

void TacticalCameraController::step(float dt) {
    if (tactical360()) return step_360(dt);
    time_ += static_cast<double>(dt);
    smooth_cd(dist_.value, dist_.vel, dist_.target, c_.distance_smooth_time, dt);
    smooth_cd(fov_.value, fov_.vel, fov_.target, c_.fov_smooth_time, dt);
    smooth_cd(spl_.value, spl_.vel, spl_.target, c_.spline_smooth_time, dt);
    if (ov_hold_ > 0) --ov_hold_;
    if (height_ && c_.location_follows_terrain) {
        height_s_.target = height_(look_.x, look_.y);
        const float st = height_s_.target > height_s_.value ? c_.height_up_smooth_time : c_.height_down_smooth_time;
        smooth_cd(height_s_.value, height_s_.vel, height_s_.target, st, dt);
        look_.z = height_s_.value;
    }
}


float TacticalCameraController::zoom_fraction() const {
    if (tactical360()) return normal_fraction_from_distance(dist_.value);
    if (c_.use_splines) return spl_.value;
    if (!(c_.distance_per_mouse_unit > 0.0f)) {  // FOV zoom
        const float fs = c_.fov_max - c_.fov_min;
        return fs > 0.0f ? clampf((fov_.value - c_.fov_min) / fs, 0.0f, 1.0f) : 1.0f;
    }
    const float span = c_.distance_max - c_.distance_min;
    return span > 0.0f ? clampf((dist_.value - c_.distance_min) / span, 0.0f, 1.0f) : 1.0f;
}
float TacticalCameraController::pitch_deg() const {
    if (tactical360()) return pitch_deg_360();
    return effective_pose().pitch;
}
float TacticalCameraController::distance() const { return tactical360() ? dist_.value : effective_pose().distance; }
float TacticalCameraController::fov_deg() const { return tactical360() ? fov_.value : effective_pose().fov; }
float TacticalCameraController::scroll_speed() const {
    const float opt = t_.scroll_speed_option > 0.1f ? t_.scroll_speed_option : 0.1f;
    return s_.key_speed(t_.windowed) * opt * scroll_scale();
}
// The distance panning scales with: an overview level replaces the wheel's (0x2cf2f0, 0x2d0820 [H]).
float TacticalCameraController::pan_distance() const {
    if (tactical360() || ov_level_ <= 0) return dist_.value;
    return ov_level_ > 1 ? c_.overview_distance2 : c_.overview_distance;
}
// World units / s per speed unit. [port: Gabriel] A player's FOV shows a wider or narrower piece of the world than the data's, so the same world speed
// looks slower or faster; scaling by the ratio of the two widths keeps the data camera's speed on screen (#1816).
float TacticalCameraController::scroll_scale() const {
    float k = 3e-4f * pan_distance();
    if (fov_override_ > 0.0f) {
        const float overview_fov = ov_level_ > 1 ? c_.overview_fov2 : c_.overview_fov;
        float data = tactical360() ? data_fov_360(dist_.value) : ov_level_ > 0 && overview_fov > 0.0f ? overview_fov : fov_.value;
        if (!(c_.fov_per_mouse_unit > 0.0f)) data = std::max(data, c_.fov_default);  // the wheel leaves this camera's FOV alone
        if (data > 0.0f && data < 180.0f) k *= std::tan(0.5f * fov_override_ * kDegToRad) / std::tan(0.5f * data * kDegToRad);
    }
    return k;
}

// Mouse camera modes (§3): middle drag pans (Ctrl: rotates), right drag with IDC_RIGHT_BUTTON_SCROLL, both buttons rotate.
// The alternate scheme (#469): the right button is the drag button from its first moved pixel, the middle only resets.
void TacticalCameraController::mouse(const InputState& in) {
    const ButtonState& mb = in.button(Button::Middle);
    const ButtonState& rb = in.button(Button::Right);
    const ButtonState& lb = in.button(Button::Left);
    const InputFrame& f = in.frame();
    if (mb.pressed) drag_moved_ = false;
    if (rb.pressed) {
        right_acc_ = 0.0f;
        right_active_ = false;
    }
    const float w = static_cast<float>(f.width > 0 ? f.width : 1), h = static_cast<float>(f.height > 0 ? f.height : 1);
    if (t_.right_button_scroll && rb.down && !right_active_) {
        right_acc_ += 4.0f * (static_cast<float>(std::abs(rb.dx)) / w + static_cast<float>(std::abs(rb.dy)) / h);
        right_active_ = right_acc_ > 0.08f;
    }
    drag_ = Drag::None;
    int32_t dx = 0, dy = 0;
    float fmul = 4.0f;
    if (t_.both_buttons_rotate && lb.down && rb.down) {
        drag_ = Drag::Rotate;
        dx = rb.dx, dy = rb.dy;
    } else if (t_.alternate_mouse ? rb.down : (mb.down || (t_.right_button_scroll && rb.down && right_active_))) {
        const ButtonState& b = !t_.alternate_mouse && mb.down ? mb : rb;
        drag_ = in.ctrl() ? Drag::Rotate : Drag::Pan;
        fmul = in.ctrl() ? 1.0f : 4.0f;
        dx = b.dx, dy = b.dy;
        if (!t_.alternate_mouse && mb.down && (dx != 0 || dy != 0)) drag_moved_ = true;
    }
    if (mb.released && t_.alternate_mouse) {
        reset();  // 0x32a70: the alternate middle release always resets (0x2cf800(cam, 0))
        drag_moved_ = false;
    } else if (mb.released) {
        // A middle click without movement resets the camera (look-at kept); not with Ctrl.
        if (!in.ctrl() && !drag_moved_ && mb.drag.x0 == mb.drag.x1 && mb.drag.y0 == mb.drag.y1) reset();
        drag_moved_ = false;
    }
    if (dx == 0 && dy == 0) return;
    const float mux = 100.0f * fmul * static_cast<float>(dx) / w;
    const float muy = -100.0f * fmul * static_cast<float>(dy) / h;  // mouse up > 0
    if (drag_ == Drag::Pan) {
        if (t_.absolute_scrolling) pan(0.01f * pan_distance() * mux, 0.01f * pan_distance() * muy);  // else push-scroll
    } else if (drag_ == Drag::Rotate && ov_level_ == 0) {
        const float ppu = t_.free_rotation && c_.pitch_per_mouse_unit == 0.0f ? t_.free_pitch_per_mouse_unit : c_.pitch_per_mouse_unit;
        rotate(mux * c_.yaw_per_mouse_unit, muy * ppu);
    }
}



void TacticalCameraController::update(const InputState& in, const Bindings& keys, float dt) {
    if (dt > 1.0f) dt = 1.0f;
    if (tactical360()) return update_360(in, keys, dt);
    mouse(in);
    // scroll: keys + screen edge / push (§2)
    const ButtonState& lb = in.button(Button::Left);
    const bool dragging = drag_ != Drag::None;
    const bool push = !t_.absolute_scrolling && drag_ == Drag::Pan;
    const bool edge = drag_ != Drag::Rotate && !(t_.absolute_scrolling && dragging) && !lb.down &&
                      (in.frame().mouse_inside || dragging);
    const ButtonState& db = in.button(!t_.alternate_mouse && in.button(Button::Middle).down ? Button::Middle : Button::Right);
    float tx = 0, ty = 0;
    if (!scroll_locked_) scroll_target(in, keys, s_, t_, edge, push, db.drag.x0, db.drag.y0, tx, ty);  // SCROLL_LOCK
    scroll_smooth(tx, ty, dt, s_, scroll_vx_, scroll_vy_);
    if (scroll_vx_ != 0.0f || scroll_vy_ != 0.0f) {
        const float k = scroll_scale() * dt;
        pan(scroll_vx_ * k, -scroll_vy_ * k);
    }
    // [port: Gabriel] keyboard yaw / pitch / roll
    const float dyaw = key_axis(in, keys, Action::RotateLeft, Action::RotateRight) * t_.key_yaw_deg_per_s * dt;
    float dpitch = 0.0f;
    if (t_.free_rotation) {
        dpitch = key_axis(in, keys, Action::PitchDown, Action::PitchUp) * t_.key_pitch_deg_per_s * dt;
        const float dr = key_axis(in, keys, Action::RollLeft, Action::RollRight) * t_.key_roll_deg_per_s * dt;
        if (dr != 0.0f) roll(dr);
        if (keys.pressed(in, Action::LevelHorizon)) level_horizon();
    }
    if (dyaw != 0.0f || dpitch != 0.0f) rotate(dyaw, dpitch);
    // zoom: wheel (not while a mouse drag is active) + [port: Gabriel] keys
    const float zk = key_axis(in, keys, Action::ZoomOut, Action::ZoomIn) * t_.key_zoom_notches_per_s * dt;
    zoom((dragging ? 0.0f : in.wheel()) + zk);
    if (keys.pressed(in, Action::ResetCamera)) reset();
    step(dt);
}

void TacticalCameraController::bound_delta(Vec3 look, float aspect, float& dx, float& dy) const {
    if (tactical360()) return bound_delta_360(look, aspect, dx, dy);
    float m = 0.0f;
    if (land_) {  // 0x2d0df0: no margin in space (mode type 2)
        const Pose e = effective_pose();
        const float pr = e.pitch * kDegToRad, sp = std::sin(pr);
        float v = (aspect > 0.0f ? e.fov / aspect : e.fov) * kDegToRad;
        if (aspect > 4.0f / 3.0f) v *= 1.25f;
        const float q = pr + 0.5f * v, sq = std::sin(q);
        // [port] retail pitches stay in (0, 90): free rotation past them (or a degenerate FOV) gets no margin.
        if (sp > 1e-3f && pr <= 0.5f * kPi && q < kPi && sq > 1e-6f) {
            const float h = e.distance * sp;  // eye.z - look.z (make_params)
            m = std::max(0.0f, h * std::cos(pr) / sp - h * std::cos(q) / sq);  // h / tan p - h / tan(p + v / 2)
        }
    }
    // An overview keeps the whole view inside: the margin is wider to the sides and stays centred on the look-at.
    const bool overview = shown_overview_level() > 0;
    const float yr = yaw_ * kDegToRad, ahead = overview ? 0.0f : 0.5f * m, mx = overview ? m * aspect : m;
    const float px = look.x + ahead * std::sin(yr), py = look.y + ahead * std::cos(yr);
    float lo_x = box_.min_x + c_.side_bounds_buffer + mx, hi_x = box_.max_x - c_.side_bounds_buffer - mx;
    float lo_y = box_.min_y + c_.bottom_bounds_buffer + m, hi_y = box_.max_y - c_.top_bounds_buffer - m;
    // [port] a box narrower than its margins collapses to its centre, as limits() does (retail's high-first test would
    // move the look-at between the two bounds on alternate passes).
    if (lo_x > hi_x) lo_x = hi_x = 0.5f * (box_.min_x + box_.max_x);
    if (lo_y > hi_y) lo_y = hi_y = 0.5f * (box_.min_y + box_.max_y);
    dx = px > hi_x ? hi_x - px : (px < lo_x ? lo_x - px : 0.0f);
    dy = py > hi_y ? hi_y - py : (py < lo_y ? lo_y - py : 0.0f);
}

void TacticalCameraController::bound_look_at(float aspect) {
    const Vec3 from = margin_from_.value_or(look_);
    float dx = 0.0f, dy = 0.0f;
    bound_delta(from, aspect, dx, dy);
    look_.x = from.x + dx;
    look_.y = from.y + dy;
    margin_from_.reset();
    if (tactical360() && (dx != 0.0f || dy != 0.0f)) margin_from_ = from;
}


CameraParams TacticalCameraController::params(float aspect) const {
    if (tactical360()) return params_360(aspect);
    const Pose e = effective_pose();
    const float pitch = e.pitch;
    Vec3 look = look_;
    float dx = 0.0f, dy = 0.0f;
    bound_delta(look, aspect, dx, dy);
    look.x += dx;
    look.y += dy;
    if (land_ && shown_overview_level() > 0) look.z = 0.0f;  // 0x2d0df0 [H]: an overview does not follow the ground
    CameraParams p = make_params(look, yaw_, pitch, e.distance);
    if (land_ && height_) {  // 0x2d0df0: lift the eye and the target straight up by the clearance deficit
        const float lift = height_(p.eye.x, p.eye.y) + c_.min_height_above_terrain - p.eye.z;
        if (lift > 0.0f) {
            p.eye.z += lift;
            p.target.z += lift;
        }
    }
    p.fov_x = tactical_fov_x(e.fov, aspect);
    // [port: Gabriel] up vector of a rolled camera or one pitched past the vertical (orbit up = sin p * forward + cos p * Z,
    // perpendicular to the view, then rotated by the roll about the view direction).
    const float pr = pitch * kDegToRad;
    if (roll_ != 0.0f || std::cos(pr) < 1e-3f) {
        const float yr = yaw_ * kDegToRad;
        const Vec3 fh{std::sin(yr), std::cos(yr), 0.0f};
        const Vec3 u0{std::sin(pr) * fh.x, std::sin(pr) * fh.y, std::cos(pr)};
        Vec3 v{p.target.x - p.eye.x, p.target.y - p.eye.y, p.target.z - p.eye.z};
        const float vl = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
        if (vl > 0.0f) v = {v.x / vl, v.y / vl, v.z / vl};
        const Vec3 r{v.y * u0.z - v.z * u0.y, v.z * u0.x - v.x * u0.z, v.x * u0.y - v.y * u0.x};
        const float rr = roll_ * kDegToRad, c = std::cos(rr), s = std::sin(rr);
        p.up = {u0.x * c + r.x * s, u0.y * c + r.y * s, u0.z * c + r.z * s};
        p.roll = rr;
    }
    p.znear = c_.near_clip;
    p.zfar = c_.far_clip;
    p.fade_begin = c_.fade_begin;
    p.fade_end = c_.fade_end;
    return p;
}

// ---- galactic -------------------------------------------------------------------------------------------
GalacticCameraController::GalacticCameraController(GalacticCameraConstants c, ScrollConstants s, CameraTuning t)
    : c_(c), s_(s), t_(t), look_{c.start_position.x, c.start_position.y, c.scroll_plane} {}

void GalacticCameraController::set_bounds(const CameraBox& b) {
    box_ = b;
    set_look_at(look_);
}
CameraBox GalacticCameraController::limits() const {
    const float cx = 0.5f * (box_.min_x + box_.max_x), cy = 0.5f * (box_.min_y + box_.max_y);
    const float hx = 0.5f * (box_.max_x - box_.min_x) * 1.15f, hy = 0.5f * (box_.max_y - box_.min_y) * 1.15f;
    return {cx - hx, cy - hy, cx + hx, cy + hy};
}
void GalacticCameraController::set_look_at(Vec3 p) {
    const CameraBox l = limits();
    look_ = {clampf(p.x, l.min_x, l.max_x), clampf(p.y, l.min_y, l.max_y), c_.scroll_plane};
}
void GalacticCameraController::pan(float dx, float dy) {
    if (zoom_state() != 0) return;  // the zoomed view is anchored on the planet
    set_look_at({look_.x + dx, look_.y + dy, look_.z});
}
void GalacticCameraController::zoom(float notches) {
    if (notches > 0.0f && zoom_state() == 0) zoom_in_request_ = true;
    if (notches < 0.0f && zoom_state() == 3) zoom_out();
}
void GalacticCameraController::zoom_to_planet(Vec3 planet, float radius) {
    from_ = blended();
    zoomed_ = true;
    planet_ = planet;
    planet_radius_ = radius;
    t_anim_ = 0.0f;
}
void GalacticCameraController::zoom_out() {
    if (!zoomed_) return;
    from_ = blended();
    zoomed_ = false;
    t_anim_ = 0.0f;
}
void GalacticCameraController::step(float dt) {
    if (t_anim_ < 1.0f) t_anim_ = c_.zoom_time > 0.0f ? clampf(t_anim_ + dt / c_.zoom_time, 0.0f, 1.0f) : 1.0f;
    if (dolly_ && !dolly_done_) {
        // 0x44a3f0: f from the wall time since the start; the fade starts the first update with t + Fade >= Zoom
        dolly_t_ += dt > 0.0f ? dt : 0.0f;
        if (dolly_fade_start_ < 0.0f && c_.battle_zoom_time <= dolly_t_ + c_.battle_fade_time) dolly_fade_start_ = dolly_t_;
        const float f = c_.battle_zoom_time > 0.0f ? dolly_t_ / c_.battle_zoom_time : 1.0f;
        dolly_c_ = battle_dolly_curve(f);
        const float dx = dolly_to_.x - dolly_from_.x, dy = dolly_to_.y - dolly_from_.y, dz = dolly_to_.z - dolly_from_.z;
        if ((1.0f - dolly_c_) * std::sqrt(dx * dx + dy * dy + dz * dz) <= 5.0f) dolly_done_ = true;
    }
}

float battle_dolly_curve(float f) {
    f = clampf(f, 0.0f, 1.0f);
    if (f > 0.25f) return 0.4f + ((f - f * f / 2.0f) - 0.25f + 0.03125f) * 1.6f / 0.75f;
    return f * 1.6f;
}
void GalacticCameraController::start_battle_dolly(Vec3 planet) {
    // 0x44a1a0: from the camera's look-at (its view ray on the planet's plane) to the planet; the first update measures
    // the remaining distance (a look-at already on the planet ends it at once)
    dolly_from_ = blended().look;
    dolly_from_.z = planet.z;
    dolly_to_ = planet;
    dolly_ = true;
    dolly_done_ = false;
    dolly_t_ = 0.0f;
    dolly_c_ = 0.0f;
    dolly_fade_start_ = -1.0f;
    step(0.0f);
}
void GalacticCameraController::end_battle_dolly() {
    dolly_ = dolly_done_ = false;
    dolly_fade_start_ = -1.0f;
}
float GalacticCameraController::battle_fade_alpha() const {
    if (!dolly_ || dolly_fade_start_ < 0.0f) return 0.0f;
    const float d = 0.75f * c_.battle_fade_time;
    return d > 0.0f ? clampf((dolly_t_ - dolly_fade_start_) / d, 0.0f, 1.0f) : 1.0f;
}

GalacticCameraController::Pose GalacticCameraController::free_pose() const {
    return {look_, -c_.initial_pitch_deg, c_.initial_pullback};
}
GalacticCameraController::Pose GalacticCameraController::zoom_pose() const {
    const Vec3 o = c_.zoomed_offset_radius_fractions;
    const float r = planet_radius_;
    return {{planet_.x + o.x * r, planet_.y + o.y * r, planet_.z + o.z * r}, -c_.zoomed_pitch_deg,
            r * c_.zoomed_pullback_radius_fraction};
}
GalacticCameraController::Pose GalacticCameraController::blended() const {
    if (dolly_) {  // #1250: the battle dolly's pose
        const float c = dolly_c_, k = 1.0f - 0.75f * c;
        const auto lerp = [c](float a, float b) { return a + (b - a) * c; };
        const Vec3 look = dolly_done_ ? dolly_to_ : Vec3{lerp(dolly_from_.x, dolly_to_.x), lerp(dolly_from_.y, dolly_to_.y), lerp(dolly_from_.z, dolly_to_.z)};
        return {look, -c_.initial_pitch_deg * k, c_.initial_pullback * k};
    }
    const Pose to = zoomed_ ? zoom_pose() : free_pose();
    if (t_anim_ >= 1.0f) return to;
    const float s = t_anim_ * t_anim_ * (3.0f - 2.0f * t_anim_);
    const auto lerp = [s](float a, float b) { return a + (b - a) * s; };
    return {{lerp(from_.look.x, to.look.x), lerp(from_.look.y, to.look.y), lerp(from_.look.z, to.look.z)},
            lerp(from_.pitch, to.pitch), lerp(from_.pullback, to.pullback)};
}
Vec3 GalacticCameraController::look_at() const { return blended().look; }
float GalacticCameraController::pitch_deg() const { return blended().pitch; }
float GalacticCameraController::pullback() const { return blended().pullback; }

void GalacticCameraController::update(const InputState& in, const Bindings& keys, float dt) {
    if (dt > 1.0f) dt = 1.0f;
    if (dolly_) {  // #1250: no scrolling or zooming during the battle dolly (the host's step advances it)
        dragging_ = false;
        return;
    }
    const ButtonState& mb = in.button(Button::Middle);
    const ButtonState& rb = in.button(Button::Right);
    const InputFrame& f = in.frame();
    // Mouse drag scroll (§3.5): middle drag, or a right drag with IDC_RIGHT_BUTTON_SCROLL (starts at once); not while
    // zoomed in.
    // #469: the alternate scheme drags with the right button only.
    const ButtonState& b = !t_.alternate_mouse && mb.down ? mb : rb;
    dragging_ = (t_.alternate_mouse ? rb.down : (mb.down || (t_.right_button_scroll && rb.down))) && zoom_state() != 3;
    if (dragging_ && t_.absolute_scrolling && (b.dx != 0 || b.dy != 0)) {
        const float w = static_cast<float>(f.width > 0 ? f.width : 1), h = static_cast<float>(f.height > 0 ? f.height : 1);
        const float fmul = in.ctrl() ? 1.0f : 4.0f;
        const float k = c_.right_button_scroll_factor * 1000.0f;
        pan(k * fmul * static_cast<float>(b.dx) / w, -k * fmul * static_cast<float>(b.dy) / h);
    }
    // Keys + screen edge / push (§2): S world units / s.
    const bool push = !t_.absolute_scrolling && dragging_;
    const bool edge = !(t_.absolute_scrolling && dragging_) && !in.button(Button::Left).down && (f.mouse_inside || dragging_);
    float tx = 0, ty = 0;
    if (!scroll_locked_) scroll_target(in, keys, s_, t_, edge, push, b.drag.x0, b.drag.y0, tx, ty);  // SCROLL_LOCK
    scroll_smooth(tx, ty, dt, s_, scroll_vx_, scroll_vy_);
    if (scroll_vx_ != 0.0f || scroll_vy_ != 0.0f) pan(scroll_vx_ * dt, -scroll_vy_ * dt);
    // [port: Gabriel] (docs/DECISIONS.md "Camera and controls", #1526): rebindable Galactic Map Zoom In / Out (default:
    // mouse wheel up / down) narrows / widens the galactic FOV within [kGalacticFovMinDeg, kGalacticFovMaxDeg].
    const auto wheel_claimed = [&](uint16_t wk) {
        return keys.matches_key(in, Action::GalacticMapZoomIn, wk) ||
               keys.matches_key(in, Action::GalacticMapZoomOut, wk);
    };
    const bool wheel_up_claimed = wheel_claimed(vk::kWheelUp);
    // #2158: in a planet's close-up the plain wheel down leaves it, whatever it is bound to.
    const bool wheel_leaves = zoomed_ && in.wheel() < 0.0f && !in.shift() && !in.ctrl() && !in.alt();
    const bool wheel_down_claimed = !wheel_leaves && wheel_claimed(vk::kWheelDown);
    const bool gzoom_in = !dragging_ && !wheel_leaves && keys.pressed(in, Action::GalacticMapZoomIn);
    const bool gzoom_out = !dragging_ && !wheel_leaves && keys.pressed(in, Action::GalacticMapZoomOut);
    if (gzoom_in != gzoom_out) {
        const bool from_wheel = (in.wheel() > 0.0f && wheel_up_claimed) || (in.wheel() < 0.0f && wheel_down_claimed);
        const float steps = from_wheel ? std::max(1.0f, std::fabs(in.wheel())) : 1.0f;
        const float next = std::clamp(fov_deg() + (gzoom_in ? -kGalacticFovStepDeg : kGalacticFovStepDeg) * steps,
                                      kGalacticFovMinDeg, kGalacticFovMaxDeg);
        set_fov_deg(next);
    }
    // Wheel = planet zoom (§5) only when that wheel direction is not claimed by GalacticMapZoomIn/Out; [port: Gabriel]
    // ZoomIn / ZoomOut keys act as one notch per press.
    float notches = 0.0f;
    if (!dragging_) {
        if (in.wheel() > 0.0f && !wheel_up_claimed) notches += in.wheel();
        else if (in.wheel() < 0.0f && !wheel_down_claimed) notches += in.wheel();
    }
    if (keys.pressed(in, Action::ZoomIn)) notches += 1.0f;
    if (keys.pressed(in, Action::ZoomOut)) notches -= 1.0f;
    zoom(notches);
    if (keys.pressed(in, Action::ResetCamera)) zoom_out();
    step(dt);
}

float GalacticCameraController::fov_deg() const { return fov_deg_ > 0.0f ? fov_deg_ : kGalacticFovX / kDegToRad; }

CameraParams GalacticCameraController::params(float aspect) const {
    const Pose p = blended();
    CameraParams cp = make_params(p.look, 0.0f, p.pitch, p.pullback);
    // B.8 keeps this horizontal FOV at every aspect; [port: Gabriel 2026-11-13] Hor+: it is the 4:3 value and wider windows
    // widen it (galactic_fov_x), so 16:9 / 21:9 / 32:9 keep 4:3's vertical view. [port: Gabriel] the FOV setting likewise.
    cp.fov_x = galactic_fov_x(fov_deg_ > 0.0f ? fov_deg_ * kDegToRad : kGalacticFovX, aspect);
    cp.znear = kGalacticNear;
    cp.zfar = kGalacticFar;
    cp.galactic = true;
    return cp;
}

}  // namespace alamo::ui
