#include "alamo/ui/camera.hpp"
#include "alamo/ui/picking.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <utility>

#include "alamo/data/values.hpp"
#include "alamo/data/xml.hpp"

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
    read_f(g, "Galactic_Right_Button_Scroll_Speed_Factor", c.right_button_scroll_factor);
    read_f(g, "Galactic_Scroll_Plane", c.scroll_plane);
    read_v3(g, "Starting_Galactic_Camera_Position", c.start_position);
    read_f(g, "MinimumDragDistance", u.minimum_drag_distance);
    read_f(g, "MinimumDragSelectDistance", u.minimum_drag_select_distance);
    return u;
}

// ---- shared helpers -------------------------------------------------------------------------------------
namespace {
float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
// Angle in degrees wrapped to (-180, 180] [port: Gabriel free rotation].
float wrap180(float a) {
    a = std::fmod(a, 360.0f);
    if (a > 180.0f) a -= 360.0f;
    if (a <= -180.0f) a += 360.0f;
    return a;
}
float smoothstep01(float x) {
    const float t = clampf(x, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
float smoothstep(float e0, float e1, float x) {
    if (e0 == e1) return x < e0 ? 0.0f : 1.0f;
    return smoothstep01((x - e0) / (e1 - e0));
}
Vec3 v3_norm(Vec3 v, Vec3 fallback = {0.0f, 0.0f, 1.0f}) {
    const float l = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    return l > 1e-8f ? Vec3{v.x / l, v.y / l, v.z / l} : fallback;
}
CameraQuat q_norm(CameraQuat q) {
    const float l = std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
    return l > 1e-8f ? CameraQuat{q.w / l, q.x / l, q.y / l, q.z / l} : CameraQuat{1.0f, 0.0f, 0.0f, 0.0f};
}
CameraQuat q_mul(CameraQuat a, CameraQuat b) {
    return {a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
            a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
            a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w};
}
CameraQuat q_axis_angle(Vec3 axis, float rad) {
    const float h = 0.5f * rad;
    const float s = std::sin(h), c = std::cos(h);
    return {c, axis.x * s, axis.y * s, axis.z * s};
}
Vec3 q_rotate(CameraQuat q, Vec3 v) {
    const Vec3 u{q.x, q.y, q.z};
    const Vec3 t = tactical::cross(u, v) * 2.0f;
    return v + t * q.w + tactical::cross(u, t);
}
Vec3 q_right(CameraQuat q) { return q_rotate(q, {1.0f, 0.0f, 0.0f}); }
Vec3 q_forward(CameraQuat q) { return q_rotate(q, {0.0f, 1.0f, 0.0f}); }
Vec3 q_up(CameraQuat q) { return q_rotate(q, {0.0f, 0.0f, 1.0f}); }
CameraQuat q_from_ypr(float yaw_deg, float pitch_deg, float roll_deg) {
    const CameraQuat qy = q_axis_angle({0.0f, 0.0f, 1.0f}, -yaw_deg * kDegToRad);
    const CameraQuat qp = q_axis_angle({1.0f, 0.0f, 0.0f}, -pitch_deg * kDegToRad);
    const CameraQuat qr = q_axis_angle({0.0f, 1.0f, 0.0f}, roll_deg * kDegToRad);
    return q_norm(q_mul(q_mul(qy, qp), qr));
}
float q_dot(CameraQuat a, CameraQuat b) { return a.w * b.w + a.x * b.x + a.y * b.y + a.z * b.z; }
CameraQuat q_slerp(CameraQuat a, CameraQuat b, float t) {
    t = clampf(t, 0.0f, 1.0f);
    float d = q_dot(a, b);
    if (d < 0.0f) {
        b = {-b.w, -b.x, -b.y, -b.z};
        d = -d;
    }
    if (d > 0.9995f) {
        return q_norm({a.w + (b.w - a.w) * t, a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t});
    }
    const float theta = std::acos(clampf(d, -1.0f, 1.0f));
    const float st = std::sin(theta);
    const float wa = std::sin((1.0f - t) * theta) / st;
    const float wb = std::sin(t * theta) / st;
    return q_norm({a.w * wa + b.w * wb, a.x * wa + b.x * wb, a.y * wa + b.y * wb, a.z * wa + b.z * wb});
}
float q_angle_deg(CameraQuat a, CameraQuat b) {
    const float d = clampf(std::fabs(q_dot(a, b)), 0.0f, 1.0f);
    return 2.0f * std::acos(d) / kDegToRad;
}
inline constexpr float kZoomStepFactor = 1.15f;
inline constexpr float kMinGrabSin = 0.06f;

float spring_arm_clear_dist(const TerrainHeightFn& height, Vec3 look, Vec3 arm, float d_cap, float d_min, float min_h,
                            bool& needs_lift) {
    needs_lift = false;
    constexpr int kSamples = 24;
    float t_prev = 0.0f;
    float t_surf = d_cap;
    bool hit_surf = false;
    for (int i = 1; i <= kSamples; ++i) {
        const float t = d_cap * static_cast<float>(i) / static_cast<float>(kSamples);
        const Vec3 pos{look.x + arm.x * t, look.y + arm.y * t, look.z + arm.z * t};
        if (pos.z < height(pos.x, pos.y)) {
            float lo = t_prev, hi = t;
            for (int b = 0; b < 8; ++b) {
                const float mid = 0.5f * (lo + hi);
                const Vec3 mp{look.x + arm.x * mid, look.y + arm.y * mid, look.z + arm.z * mid};
                if (mp.z >= height(mp.x, mp.y)) lo = mid;
                else hi = mid;
            }
            t_surf = lo;
            hit_surf = true;
            break;
        }
        t_prev = t;
    }
    const auto eye_clear = [&](float t) {
        const Vec3 p{look.x + arm.x * t, look.y + arm.y * t, look.z + arm.z * t};
        return p.z >= height(p.x, p.y) + min_h;
    };
    if (t_surf >= d_min && eye_clear(t_surf)) return t_surf;
    if (t_surf > d_min) {
        for (int i = 1; i <= kSamples; ++i) {
            const float t = t_surf - (t_surf - d_min) * static_cast<float>(i) / static_cast<float>(kSamples);
            if (eye_clear(t)) {
                float lo = t;
                float hi = std::min(t_surf, t + (t_surf - d_min) / static_cast<float>(kSamples));
                for (int b = 0; b < 8; ++b) {
                    const float mid = 0.5f * (lo + hi);
                    if (eye_clear(mid)) lo = mid;
                    else hi = mid;
                }
                return lo;
            }
        }
    }
    needs_lift = true;
    return hit_surf ? std::max(d_min, t_surf) : d_cap;
}
// Pose -> params (SPACE_AND_OPEN D.7 2).
CameraParams make_params(Vec3 look, float yaw_deg, float pitch_deg, float distance) {
    CameraParams p;
    const float y = yaw_deg * kDegToRad, pt = pitch_deg * kDegToRad;
    const float fx = std::sin(y), fy = std::cos(y);
    const float cp = std::cos(pt), sp = std::sin(pt);
    p.target = look;
    p.eye = {look.x - distance * cp * fx, look.y - distance * cp * fy, look.z + distance * sp};
    p.orbit_yaw = -0.5f * kPi - y;
    p.orbit_pitch = pt;
    p.distance = distance;
    return p;
}
float key_axis(const InputState& in, const Bindings& k, Action neg, Action pos) {
    return (k.held(in, pos) ? 1.0f : 0.0f) - (k.held(in, neg) ? 1.0f : 0.0f);
}
int32_t clampi(int32_t v, int32_t lo, int32_t hi) { return v < lo ? lo : (v > hi ? hi : v); }

// Scroll target velocity T (legacy docs/re/P1_CAMERA_INPUT.md §2.1), speed units / s, y screen-down.
//   edge: edge scrolling allowed this frame; push: push mode (distances from the press point (px, py) past a dead zone).
void scroll_target(const InputState& in, const Bindings& keys, const ScrollConstants& s, const CameraTuning& t, bool edge,
                   bool push, int32_t px, int32_t py, float& tx, float& ty) {
    const InputFrame& f = in.frame();
    const int32_t off = s.offscreen_region_px > 0 ? s.offscreen_region_px : 1;
    int32_t dr = 0, dl = 0, db = 0, dtop = 0;
    if (edge) {
        const int32_t x = f.mouse_x, y = f.mouse_y, e = s.edge_region_px;
        if (push) {
            const int32_t dz = t.push_dead_zone_px;
            dr = x - px - dz, dl = px - x - dz, db = y - py - dz, dtop = py - y - dz;
        } else {
            const int32_t w = static_cast<int32_t>(f.width), h = static_cast<int32_t>(f.height);
            dr = x - (w - e - 1), dl = e - x, db = y - (h - e - 1), dtop = e - y;
        }
        dr = clampi(dr, 0, off), dl = clampi(dl, 0, off), db = clampi(db, 0, off), dtop = clampi(dtop, 0, off);
    }
    if (keys.held(in, Action::ScrollRight)) dr = off;
    if (keys.held(in, Action::ScrollLeft)) dl = off;
    if (keys.held(in, Action::ScrollDown)) db = off;
    if (keys.held(in, Action::ScrollUp)) dtop = off;
    const auto speed = [&](int32_t d) {
        if (d <= 0) return 0.0f;
        if (!t.windowed) return s.min_speed + 0.5f * (s.max_speed - s.min_speed);
        return s.min_speed + (static_cast<float>(d) / static_cast<float>(off)) * (s.max_speed - s.min_speed);
    };
    const float opt = t.scroll_speed_option > 0.1f ? t.scroll_speed_option : 0.1f;
    const float m = opt * (push ? s.push_speed_modifier : 1.0f);
    tx = (speed(dr) - speed(dl)) * m;
    ty = (speed(db) - speed(dtop)) * m * 1.2f;
}
}  // namespace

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
    ov_t_ = 1.0f;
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
    if (tactical360()) {
        const CameraQuat cur = orient_easing_ ? orient_to_ : q_;
        return q_angle_deg(cur, default_quat()) < 0.1f;
    }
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
    if (!was_360 && now_360) {
        const Pose e = effective_pose();
        dist_.snap(clampf(e.distance, strategic_distance_min(), strategic_distance_max()));
        fov_.snap(e.fov);
        t_ = t;
        sync_quat_from_euler();
        clear_transient_state();
        update_overview_hysteresis();
        return;
    }
    if (was_360 && !now_360) {
        sync_euler_from_quat();
        clear_transient_state();
        t_ = t;
        dist_.snap(clampf(dist_.value, c_.distance_min, c_.distance_max));
        return;
    }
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

// ---- Tactical 360 helpers ----
// [port: Gabriel] docs/DECISIONS.md "Tactical camera: exception to the current focus" (opt-in mode, v1 scope).
float TacticalCameraController::strategic_distance_min() const {
    return std::max(c_.distance_min, c_.near_clip * 2.0f);
}

float TacticalCameraController::strategic_distance_max() const {
    const float d_norm = std::max(c_.distance_max, strategic_distance_min());
    const int32_t max_ov = max_overview_level();
    if (max_ov >= 2) return std::max({c_.overview_distance2, c_.overview_distance, d_norm});
    if (max_ov >= 1) return std::max(c_.overview_distance, d_norm);
    return d_norm;
}

CameraQuat TacticalCameraController::default_quat() const {
    const float y = clampf(c_.yaw_default, c_.yaw_min, c_.yaw_max);
    float p = clampf(c_.pitch_default, c_.pitch_min, c_.pitch_max);
    if (c_.use_splines && !c_.pitch_spline.empty()) {
        p = c_.pitch_spline.eval(normal_fraction_from_distance(dist_.value), p);
    }
    return q_from_ypr(y, p, 0.0f);
}

void TacticalCameraController::sync_quat_from_euler() {
    const Pose e = effective_pose();
    q_ = q_from_ypr(yaw_, e.pitch, roll_);
    q_target_ = q_;
    const float yr = yaw_ * kDegToRad;
    stable_rx_ = std::cos(yr);
    stable_ry_ = -std::sin(yr);
}

void TacticalCameraController::sync_euler_from_quat() {
    yaw_ = yaw_deg();
    const Vec3 fwd = q_forward(q_);
    const float p = std::asin(clampf(-fwd.z, -1.0f, 1.0f)) / kDegToRad;
    pitch_ = clampf(p, c_.pitch_min, c_.pitch_max);
    pitch_free_ = t_.free_rotation ? wrap180(p - pitch_) : 0.0f;
    roll_ = roll_deg();
}

void TacticalCameraController::update_stable_heading() {
    const Vec3 r = q_right(q_);
    const float len = std::hypot(r.x, r.y);
    if (len > 0.25f) {
        stable_rx_ = r.x / len;
        stable_ry_ = r.y / len;
    }
}

void TacticalCameraController::pan_basis(float& rx, float& ry, float& fx, float& fy) const {
    const Vec3 r = q_right(q_);
    const float len = std::hypot(r.x, r.y);
    if (len >= 0.25f) {
        rx = r.x / len;
        ry = r.y / len;
    } else if (len > 1e-4f) {
        float crx = r.x / len, cry = r.y / len;
        // Keep sign aligned with carried heading right across the degenerate (pitch=0, roll=90) zone
        if (crx * stable_rx_ + cry * stable_ry_ < 0.0f) {
            crx = -crx;
            cry = -cry;
        }
        const float w = smoothstep(0.05f, 0.25f, len);
        rx = stable_rx_ * (1.0f - w) + crx * w;
        ry = stable_ry_ * (1.0f - w) + cry * w;
        const float nl = std::hypot(rx, ry);
        if (nl > 1e-6f) {
            rx /= nl;
            ry /= nl;
        } else {
            rx = stable_rx_;
            ry = stable_ry_;
        }
    } else {
        rx = stable_rx_;
        ry = stable_ry_;
    }
    fx = -ry;
    fy = rx;
}

void TacticalCameraController::pan_360(float right, float forward) {
    float rx = 1.0f, ry = 0.0f, fx = 0.0f, fy = 1.0f;
    pan_basis(rx, ry, fx, fy);
    set_look_at({look_.x + right * rx + forward * fx, look_.y + right * ry + forward * fy, look_.z});
}

float TacticalCameraController::normal_fraction_from_distance(float d) const {
    if (c_.use_splines && !c_.distance_spline.empty()) {
        const auto& xs = c_.distance_spline.x;
        const auto& ys = c_.distance_spline.y;
        const size_t n = std::min(xs.size(), ys.size());
        if (n >= 2) {
            if (d <= ys[0]) return clampf(xs[0], 0.0f, 1.0f);
            for (size_t i = 1; i < n; ++i) {
                if (d <= ys[i] && ys[i] > ys[i - 1]) {
                    const float u = (d - ys[i - 1]) / (ys[i] - ys[i - 1]);
                    return clampf(xs[i - 1] + (xs[i] - xs[i - 1]) * u, 0.0f, 1.0f);
                }
            }
            return clampf(xs[n - 1], 0.0f, 1.0f);
        }
    }
    const float span = c_.distance_max - c_.distance_min;
    return span > 0.0f ? clampf((d - c_.distance_min) / span, 0.0f, 1.0f) : 1.0f;
}

float TacticalCameraController::auto_pitch_360(float d) const {
    const float frac = normal_fraction_from_distance(d);
    float base_p = clampf(c_.pitch_default, c_.pitch_min, c_.pitch_max);
    if (c_.use_splines && !c_.pitch_spline.empty()) {
        base_p = c_.pitch_spline.eval(frac, base_p);
    } else if (c_.pitch_zoom_begin_fraction > 0.0f && frac < c_.pitch_zoom_begin_fraction) {
        base_p = base_p + (c_.pitch_when_zoomed_in - base_p) * (c_.pitch_zoom_begin_fraction - frac) / c_.pitch_zoom_begin_fraction;
    }
    const float d_norm = std::max(c_.distance_max, strategic_distance_min());
    if (d <= d_norm || max_overview_level() <= 0) return base_p;
    const float d_ov1 = std::max(c_.overview_distance, d_norm);
    const float p_ov1 = c_.overview_pitch >= 0.0f ? clampf(c_.overview_pitch, -89.0f, 89.0f) : base_p;
    if (d <= d_ov1 || max_overview_level() < 2) {
        const float u = d_ov1 > d_norm ? smoothstep01((d - d_norm) / (d_ov1 - d_norm)) : 1.0f;
        return base_p + (p_ov1 - base_p) * u;
    }
    const float d_ov2 = std::max(c_.overview_distance2, d_ov1);
    const float p_ov2 = c_.overview_pitch2 >= 0.0f ? clampf(c_.overview_pitch2, -89.0f, 89.0f) : p_ov1;
    const float u = d_ov2 > d_ov1 ? smoothstep01((d - d_ov1) / (d_ov2 - d_ov1)) : 1.0f;
    return p_ov1 + (p_ov2 - p_ov1) * u;
}

float TacticalCameraController::fov_360(float d) const {
    const float frac = normal_fraction_from_distance(d);
    const float f_norm = fov_override_ > 0.0f ? fov_override_
                                              : (c_.fov_max > c_.fov_min ? c_.fov_min + (c_.fov_max - c_.fov_min) * frac : c_.fov_default);
    const float d_norm = std::max(c_.distance_max, strategic_distance_min());
    if (d <= d_norm || max_overview_level() <= 0) return f_norm;
    const float d_ov1 = std::max(c_.overview_distance, d_norm);
    const float f_ov1 = c_.overview_fov > 0.0f ? c_.overview_fov : f_norm;
    if (d <= d_ov1 || max_overview_level() < 2) {
        const float u = d_ov1 > d_norm ? smoothstep01((d - d_norm) / (d_ov1 - d_norm)) : 1.0f;
        return f_norm + (f_ov1 - f_norm) * u;
    }
    const float d_ov2 = std::max(c_.overview_distance2, d_ov1);
    const float f_ov2 = c_.overview_fov2 > 0.0f ? c_.overview_fov2 : f_ov1;
    const float u = d_ov2 > d_ov1 ? smoothstep01((d - d_ov1) / (d_ov2 - d_ov1)) : 1.0f;
    return f_ov1 + (f_ov2 - f_ov1) * u;
}

void TacticalCameraController::update_overview_hysteresis() {
    const int32_t max_ov = max_overview_level();
    if (max_ov <= 0) {
        ov_level_ = 0;
        return;
    }
    const float d = dist_.value;
    const float d_norm = std::max(c_.distance_max, strategic_distance_min());
    const float d_ov1 = std::max(c_.overview_distance, d_norm);
    const float th1 = 0.5f * (d_norm + d_ov1);
    const float h1 = 0.08f * (d_ov1 - d_norm);

    if (ov_level_ == 0) {
        if (d >= th1 + h1) ov_level_ = 1;
    } else if (ov_level_ == 1) {
        if (d <= th1 - h1) ov_level_ = 0;
    }

    if (max_ov >= 2) {
        const float d_ov2 = std::max(c_.overview_distance2, d_ov1);
        const float th2 = 0.5f * (d_ov1 + d_ov2);
        const float h2 = 0.08f * (d_ov2 - d_ov1);
        if (ov_level_ <= 1 && d >= th2 + h2) ov_level_ = 2;
        else if (ov_level_ == 2 && d <= th2 - h2) ov_level_ = (d <= th1 - h1) ? 0 : 1;
    }
}

void TacticalCameraController::start_orient_ease(CameraQuat target, float smooth_time) {
    orient_from_ = q_;
    orient_to_ = q_norm(target);
    orient_smooth_time_ = smooth_time;
    orient_t_.snap(0.0f);
    orient_t_.target = 1.0f;
    orient_easing_ = true;
    q_smoothing_ = false;
    zoom_anchor_active_ = false;
}

void TacticalCameraController::level_horizon() {
    if (!tactical360()) {
        roll_ = 0.0f;
        return;
    }
    const float heading_yaw = yaw_deg();
    float target_pitch = 0.0f;
    if (land_ && c_.use_splines) {
        manual_pitch_ = false;
        target_pitch = auto_pitch_360(dist_.target);
    } else {
        const Vec3 fwd = q_forward(q_);
        target_pitch = clampf(std::asin(clampf(-fwd.z, -1.0f, 1.0f)) / kDegToRad, -85.0f, 85.0f);
    }
    start_orient_ease(q_from_ypr(heading_yaw, target_pitch, 0.0f), 0.16f);
}

void TacticalCameraController::ease_reset() {
    if (!tactical360()) {
        reset();
        return;
    }
    manual_pitch_ = false;
    zoom_anchor_active_ = false;
    const float target_d = clampf(c_.distance_default, strategic_distance_min(), strategic_distance_max());
    dist_.target = target_d;
    fov_.target = clampf(c_.fov_default, c_.fov_min, c_.fov_max);
    const float def_y = clampf(c_.yaw_default, c_.yaw_min, c_.yaw_max);
    const float def_p = (land_ && c_.use_splines) ? auto_pitch_360(target_d) : clampf(c_.pitch_default, c_.pitch_min, c_.pitch_max);
    start_orient_ease(q_from_ypr(def_y, def_p, 0.0f), 0.18f);
}

void TacticalCameraController::ease_home() {
    if (!tactical360()) {
        home();
        return;
    }
    stop_follow();
    ease_reset();
    const CameraBox l = limits();
    const Vec3 dst{clampf(home_.x, l.min_x, l.max_x), clampf(home_.y, l.min_y, l.max_y),
                   (height_ && c_.location_follows_terrain) ? height_(clampf(home_.x, l.min_x, l.max_x), clampf(home_.y, l.min_y, l.max_y)) : home_.z};
    pivot_x_.snap(look_.x);
    pivot_y_.snap(look_.y);
    pivot_z_.snap(look_.z);
    pivot_x_.target = dst.x;
    pivot_y_.target = dst.y;
    pivot_z_.target = dst.z;
    pivot_easing_ = true;
}

bool TacticalCameraController::raycast_plane(float aspect, uint32_t w, uint32_t h, int32_t px, int32_t py, float plane_z, Vec3& hit) const {
    const View v = make_view(params_360(aspect), w, h);
    const tactical::Ray r = pixel_ray(v, px, py);
    const Vec3 dir = v3_norm(r.dir, {0.0f, 1.0f, 0.0f});
    if (std::fabs(dir.z) < kMinGrabSin) return false;
    const float t = (plane_z - r.origin.z) / dir.z;
    const float max_d = std::max(distance() * 8.0f, 3000.0f);
    if (!(t > 0.0f) || t > max_d) return false;
    hit = {r.origin.x + dir.x * t, r.origin.y + dir.y * t, plane_z};
    return true;
}

bool TacticalCameraController::raycast_surface(float aspect, uint32_t w, uint32_t h, int32_t px, int32_t py, Vec3& hit) const {
    if (!land_ || !height_) return raycast_plane(aspect, w, h, px, py, look_.z, hit);
    const View v = make_view(params_360(aspect), w, h);
    const tactical::Ray r = pixel_ray(v, px, py);
    const Vec3 dir = v3_norm(r.dir, {0.0f, 1.0f, 0.0f});
    const float max_d = std::min(c_.far_clip, std::max(distance() * 8.0f, 3000.0f));
    constexpr int kSteps = 64;
    const float dt_step = max_d / static_cast<float>(kSteps);
    float t_prev = 0.0f;
    float f_prev = r.origin.z - height_(r.origin.x, r.origin.y);
    for (int i = 1; i <= kSteps; ++i) {
        const float t = dt_step * static_cast<float>(i);
        const float x = r.origin.x + dir.x * t;
        const float y = r.origin.y + dir.y * t;
        const float z = r.origin.z + dir.z * t;
        const float f = z - height_(x, y);
        if (f_prev > 0.0f && f <= 0.0f) {
            float lo = t_prev, hi = t;
            for (int b = 0; b < 10; ++b) {
                const float mid = 0.5f * (lo + hi);
                const float mx = r.origin.x + dir.x * mid;
                const float my = r.origin.y + dir.y * mid;
                const float mz = r.origin.z + dir.z * mid;
                if (mz - height_(mx, my) > 0.0f) lo = mid;
                else hi = mid;
            }
            const float th = 0.5f * (lo + hi);
            hit = {r.origin.x + dir.x * th, r.origin.y + dir.y * th, height_(r.origin.x + dir.x * th, r.origin.y + dir.y * th)};
            // Grazing check against horizontal + local terrain slope
            if (std::fabs(dir.z) < 0.04f) {
                const float eps = 4.0f;
                const float hx = (height_(hit.x + eps, hit.y) - height_(hit.x - eps, hit.y)) / (2.0f * eps);
                const float hy = (height_(hit.x, hit.y + eps) - height_(hit.x, hit.y - eps)) / (2.0f * eps);
                const Vec3 n = v3_norm({-hx, -hy, 1.0f});
                if (-(n.x * dir.x + n.y * dir.y + n.z * dir.z) < kMinGrabSin) return false;
            }
            return true;
        }
        t_prev = t;
        f_prev = f;
    }
    return false;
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
    return {d, p < 0.0f ? n.pitch : clampf(p, -89.0f, 89.0f), f > 0.0f ? f : n.fov};
}

TacticalCameraController::Pose TacticalCameraController::effective_pose() const {
    const Pose to = level_pose(ov_level_);
    if (ov_t_ >= 1.0f) return to;
    const float s = ov_t_ * ov_t_ * (3.0f - 2.0f * ov_t_);
    const auto lerp = [s](float a, float b) { return a + (b - a) * s; };
    return {lerp(ov_from_.distance, to.distance), lerp(ov_from_.pitch, to.pitch), lerp(ov_from_.fov, to.fov)};
}

void TacticalCameraController::set_overview(int32_t level) {
    level = level < 0 ? 0 : (level > max_overview_level() ? max_overview_level() : level);
    if (tactical360()) {
        if (level == ov_level_) return;
        ov_level_ = level;
        ++ov_changes_;  // discrete Insert jump: keep FrameEffectAlpha cross-fade
        zoom_anchor_active_ = false;
        const float target_d = level == 0 ? clampf(c_.distance_default, strategic_distance_min(), strategic_distance_max())
                             : level == 1 ? clampf(c_.overview_distance, strategic_distance_min(), strategic_distance_max())
                                          : clampf(c_.overview_distance2, strategic_distance_min(), strategic_distance_max());
        dist_.target = target_d;
        const float p = level == 2 ? c_.overview_pitch2 : (level == 1 ? c_.overview_pitch : -1.0f);
        if (p >= 0.0f && !manual_pitch_) {
            start_orient_ease(q_from_ypr(yaw_deg(), clampf(p, -89.0f, 89.0f), 0.0f), 0.2f);
        } else if (level == 0 && land_ && c_.use_splines && !manual_pitch_) {
            start_orient_ease(q_from_ypr(yaw_deg(), auto_pitch_360(target_d), 0.0f), 0.2f);
        }
        return;
    }
    if (level == ov_level_) return;
    ov_from_ = effective_pose();
    ov_level_ = level;
    ++ov_changes_;
    ov_t_ = t_.overview_blend_time > 0.0f ? 0.0f : 1.0f;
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
    if (!tactical360()) return yaw_;
    const Vec3 fwd = q_forward(q_);
    if (std::hypot(fwd.x, fwd.y) > 0.1f) {
        return wrap180(std::atan2(fwd.x, fwd.y) / kDegToRad);
    }
    float rx = 1.0f, ry = 0.0f, fx = 0.0f, fy = 1.0f;
    pan_basis(rx, ry, fx, fy);
    return wrap180(std::atan2(fx, fy) / kDegToRad);
}
float TacticalCameraController::roll_deg() const {
    if (!tactical360()) return roll_;
    const Vec3 fwd = q_forward(q_);
    const Vec3 up = q_up(q_);
    // Project world +Z onto plane perpendicular to fwd to measure roll around view axis
    const Vec3 z_proj{0.0f - fwd.x * fwd.z, 0.0f - fwd.y * fwd.z, 1.0f - fwd.z * fwd.z};
    const float zl = std::sqrt(z_proj.x * z_proj.x + z_proj.y * z_proj.y + z_proj.z * z_proj.z);
    if (zl < 1e-4f) return 0.0f;
    const Vec3 u0{z_proj.x / zl, z_proj.y / zl, z_proj.z / zl};
    const Vec3 r0 = v3_norm(tactical::cross(fwd, u0), {1.0f, 0.0f, 0.0f});
    const float c = tactical::dot(up, u0);
    const float s = tactical::dot(up, r0);
    return wrap180(std::atan2(s, c) / kDegToRad);
}
void TacticalCameraController::set_yaw_deg(float y) {
    if (tactical360()) {
        orient_easing_ = false;
        q_smoothing_ = false;
        const float dy = wrap180(y - yaw_deg());
        q_ = q_norm(q_mul(q_axis_angle({0.0f, 0.0f, 1.0f}, -dy * kDegToRad), q_));
        q_target_ = q_;
        const float yr = wrap180(y) * kDegToRad;
        stable_rx_ = std::cos(yr);
        stable_ry_ = -std::sin(yr);
        yaw_ = wrap180(y);
        return;
    }
    yaw_ = t_.free_rotation ? wrap180(y) : clampf(y, c_.yaw_min, c_.yaw_max);
}
void TacticalCameraController::set_pitch_deg(float p) {
    if (tactical360()) {
        orient_easing_ = false;
        q_smoothing_ = false;
        manual_pitch_ = true;
        const Vec3 fwd = q_forward(q_);
        const Vec3 up = q_up(q_);
        float y = 0.0f;
        if (std::hypot(fwd.x, fwd.y) > 0.1f) {
            const float sign = up.z < -1e-4f ? -1.0f : 1.0f;
            y = wrap180(std::atan2(sign * fwd.x, sign * fwd.y) / kDegToRad);
        } else {
            float rx = 1.0f, ry = 0.0f, fx = 0.0f, fy = 1.0f;
            pan_basis(rx, ry, fx, fy);
            y = wrap180(std::atan2(fx, fy) / kDegToRad);
        }
        q_ = q_from_ypr(y, wrap180(p), 0.0f);
        q_target_ = q_;
        update_stable_heading();
        return;
    }
    pitch_ = t_.free_rotation ? wrap180(p) : clampf(p, c_.pitch_min, c_.pitch_max);
}
void TacticalCameraController::set_distance(float d) {
    zoom_anchor_active_ = false;
    if (tactical360()) {
        dist_.snap(clampf(d, strategic_distance_min(), strategic_distance_max()));
        spl_.snap(normal_fraction_from_distance(dist_.value));
        fov_.snap(fov_360(dist_.value));
        if (land_ && c_.use_splines && !manual_pitch_) {
            q_ = q_from_ypr(yaw_deg(), auto_pitch_360(dist_.value), roll_deg());
            q_target_ = q_;
            update_stable_heading();
        }
        update_overview_hysteresis();
        return;
    }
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
    if (tactical360()) {
        pan_360(right, forward);
        return;
    }
    const float y = yaw_ * kDegToRad;
    const float fx = std::sin(y), fy = std::cos(y);  // forward; right = (fy, -fx)
    set_look_at({look_.x + right * fy + forward * fx, look_.y - right * fx + forward * fy, look_.z});
}

void TacticalCameraController::rotate(float dyaw, float dpitch) {
    if (tactical360()) {
        orient_easing_ = false;
        if (dpitch != 0.0f) manual_pitch_ = true;
        const float up_sign = (drag_ == Drag::Rotate) ? drag_up_sign_ : (q_up(q_).z >= 0.0f ? 1.0f : -1.0f);
        CameraQuat& dst = (t_.orbit_pan_smooth_time > 0.0f && q_smoothing_) ? q_target_ : q_;
        if (dyaw != 0.0f) dst = q_mul(q_axis_angle({0.0f, 0.0f, 1.0f}, -dyaw * up_sign * kDegToRad), dst);
        if (dpitch != 0.0f) dst = q_mul(dst, q_axis_angle({1.0f, 0.0f, 0.0f}, -dpitch * kDegToRad));
        dst = q_norm(dst);
        if (!(t_.orbit_pan_smooth_time > 0.0f && q_smoothing_)) q_target_ = q_;
        update_stable_heading();
        return;
    }
    if (t_.free_rotation) {  // [port: Gabriel] no clamps; the pitch goes on top of the data / spline pitch
        yaw_ = wrap180(yaw_ + dyaw);
        pitch_free_ = wrap180(pitch_free_ + dpitch);
        return;
    }
    yaw_ = clampf(wrap180(yaw_ + dyaw), c_.yaw_min, c_.yaw_max);
    pitch_ = clampf(pitch_ + dpitch, c_.pitch_min, c_.pitch_max);
}

void TacticalCameraController::roll(float droll) {
    if (tactical360()) {
        orient_easing_ = false;
        CameraQuat& dst = (t_.orbit_pan_smooth_time > 0.0f && q_smoothing_) ? q_target_ : q_;
        dst = q_norm(q_mul(dst, q_axis_angle({0.0f, 1.0f, 0.0f}, droll * kDegToRad)));
        if (!(t_.orbit_pan_smooth_time > 0.0f && q_smoothing_)) q_target_ = q_;
        update_stable_heading();
        return;
    }
    if (t_.free_rotation) roll_ = wrap180(roll_ + droll);
}

void TacticalCameraController::zoom(float notches) {
    if (notches == 0.0f) return;
    if (tactical360()) {
        const float factor = std::pow(kZoomStepFactor, -notches);
        dist_.target = clampf(dist_.target * factor, strategic_distance_min(), strategic_distance_max());
        spl_.target = normal_fraction_from_distance(dist_.target);
        fov_.target = fov_360(dist_.target);
        return;
    }
    if (ov_level_ > 0) {  // overview: in -> down one level (0x2ce520: 2 -> 1, 1 -> 0 [H]), out -> towards the next level
        if (notches > 0.0f) set_overview(ov_level_ - 1);
        else overview_click(-notches);
        return;
    }
    const bool at_max = dist_.target >= c_.distance_max - 1e-3f;
    dist_.target = clampf(dist_.target - notches * c_.distance_per_mouse_unit, c_.distance_min, c_.distance_max);
    fov_.target = clampf(fov_.target - notches * c_.fov_per_mouse_unit, c_.fov_min, c_.fov_max);
    if (c_.spline_steps > 0) spl_.target = clampf(spl_.target - notches / static_cast<float>(c_.spline_steps), 0.0f, 1.0f);
    if (notches < 0.0f && at_max) overview_click(-notches);
}

void TacticalCameraController::step(float dt) {
    if (tactical360()) {
        step_360(dt);
        return;
    }
    time_ += static_cast<double>(dt);
    smooth_cd(dist_.value, dist_.vel, dist_.target, c_.distance_smooth_time, dt);
    smooth_cd(fov_.value, fov_.vel, fov_.target, c_.fov_smooth_time, dt);
    smooth_cd(spl_.value, spl_.vel, spl_.target, c_.spline_smooth_time, dt);
    if (ov_t_ < 1.0f)
        ov_t_ = t_.overview_blend_time > 0.0f ? clampf(ov_t_ + dt / t_.overview_blend_time, 0.0f, 1.0f) : 1.0f;
    if (height_ && c_.location_follows_terrain) {
        height_s_.target = height_(look_.x, look_.y);
        const float st = height_s_.target > height_s_.value ? c_.height_up_smooth_time : c_.height_down_smooth_time;
        smooth_cd(height_s_.value, height_s_.vel, height_s_.target, st, dt);
        look_.z = height_s_.value;
    }
}

void TacticalCameraController::step_360(float dt) {
    time_ += static_cast<double>(dt);
    const float dist_st = c_.distance_smooth_time > 0.0f ? c_.distance_smooth_time : 0.12f;
    smooth_cd(dist_.value, dist_.vel, dist_.target, dist_st, dt);
    spl_.snap(normal_fraction_from_distance(dist_.value));
    fov_.target = fov_360(dist_.value);
    const float fov_st = c_.fov_smooth_time > 0.0f ? c_.fov_smooth_time : 0.08f;
    smooth_cd(fov_.value, fov_.vel, fov_.target, fov_st, dt);
    update_overview_hysteresis();

    // Optional orbit smoothing
    if (q_smoothing_ && t_.orbit_pan_smooth_time > 0.0f && dt > 0.0f) {
        const float alpha = 1.0f - std::exp(-dt / t_.orbit_pan_smooth_time);
        q_ = q_slerp(q_, q_target_, alpha);
        update_stable_heading();
        if (q_angle_deg(q_, q_target_) < 0.02f) {
            q_ = q_target_;
            q_smoothing_ = false;
        }
    }

    // Critically damped orientation easing (Level Horizon, End, Home, discrete overview)
    if (orient_easing_) {
        smooth_cd(orient_t_.value, orient_t_.vel, 1.0f, orient_smooth_time_, dt);
        q_ = q_slerp(orient_from_, orient_to_, clampf(orient_t_.value, 0.0f, 1.0f));
        q_target_ = q_;
        update_stable_heading();
        if (1.0f - orient_t_.value < 1e-3f && std::fabs(orient_t_.vel) < 1e-2f) {
            q_ = orient_to_;
            q_target_ = q_;
            orient_easing_ = false;
        }
    } else if (land_ && c_.use_splines && !manual_pitch_ && !q_smoothing_) {
        // Land automatic pitch spline follows distance smoothly until player manually pitches
        const float target_p = auto_pitch_360(dist_.value);
        q_ = q_from_ypr(yaw_deg(), target_p, roll_deg());
        q_target_ = q_;
    }

    // Smooth pivot easing (Home)
    if (pivot_easing_) {
        constexpr float kPivotSmooth = 0.18f;
        smooth_cd(pivot_x_.value, pivot_x_.vel, pivot_x_.target, kPivotSmooth, dt);
        smooth_cd(pivot_y_.value, pivot_y_.vel, pivot_y_.target, kPivotSmooth, dt);
        smooth_cd(pivot_z_.value, pivot_z_.vel, pivot_z_.target, kPivotSmooth, dt);
        set_look_at({pivot_x_.value, pivot_y_.value, pivot_z_.value});
        const float rem = std::hypot(pivot_x_.target - pivot_x_.value, pivot_y_.target - pivot_y_.value);
        if (rem < 0.25f && std::hypot(pivot_x_.vel, pivot_y_.vel) < 1.0f) {
            set_look_at({pivot_x_.target, pivot_y_.target, pivot_z_.target});
            pivot_easing_ = false;
        }
    }

    // Smooth damped selection follow (Ctrl + Space / ScrollLock)
    if (follow_active_) {
        constexpr float kFollowSmooth = 0.15f;
        float lx = look_.x, ly = look_.y, lz = look_.z;
        smooth_cd(lx, follow_vel_.x, follow_target_.x, kFollowSmooth, dt);
        smooth_cd(ly, follow_vel_.y, follow_target_.y, kFollowSmooth, dt);
        if (!land_) smooth_cd(lz, follow_vel_.z, follow_target_.z, kFollowSmooth, dt);
        set_look_at({lx, ly, lz});
    }

    // Pointer-anchored wheel zoom-in correction
    if (zoom_anchor_active_ && !follow_active_ && !pivot_easing_) {
        const float aspect = static_cast<float>(zoom_anchor_w_) / static_cast<float>(std::max(1u, zoom_anchor_h_));
        for (int iter = 0; iter < 2; ++iter) {
            Vec3 cur_hit{};
            if (!raycast_plane(aspect, zoom_anchor_w_, zoom_anchor_h_, zoom_anchor_px_x_, zoom_anchor_px_y_, zoom_anchor_world_.z, cur_hit)) {
                zoom_anchor_active_ = false;
                break;
            }
            const float req_dx = zoom_anchor_world_.x - cur_hit.x;
            const float req_dy = zoom_anchor_world_.y - cur_hit.y;
            if (std::hypot(req_dx, req_dy) < 1e-3f) break;
            const Vec3 before = look_;
            set_look_at({look_.x + req_dx, look_.y + req_dy, look_.z});
            bound_look_at(aspect);
            if (height_ && c_.location_follows_terrain) {
                look_.z = height_(look_.x, look_.y);
                height_s_.snap(look_.z);
            }
            const float got_dx = look_.x - before.x;
            const float got_dy = look_.y - before.y;
            // Cancel anchor cleanly if we hit map bounds
            if (std::fabs(got_dx - req_dx) > 0.5f || std::fabs(got_dy - req_dy) > 0.5f) {
                zoom_anchor_active_ = false;
                break;
            }
        }
        if (std::fabs(dist_.value - dist_.target) < 0.25f && std::fabs(dist_.vel) < 1.0f) zoom_anchor_active_ = false;
    }

    // Land terrain following (pivot stays grounded)
    if (height_ && c_.location_follows_terrain) {
        height_s_.target = height_(look_.x, look_.y);
        const float st = height_s_.target > height_s_.value ? c_.height_up_smooth_time : c_.height_down_smooth_time;
        smooth_cd(height_s_.value, height_s_.vel, height_s_.target, st, dt);
        look_.z = height_s_.value;
    }

    // Land spring-arm smooth recovery when clearance returns
    if (land_ && height_) {
        const float d_req = dist_.value;
        const float d_min = std::max({c_.near_clip * 2.0f, c_.min_height_above_terrain + 1.0f, std::min(c_.distance_min * 0.25f, 30.0f)});
        const Vec3 arm = q_forward(q_) * -1.0f;
        bool needs_lift = false;
        // [port: Gabriel] land keeps full yaw and roll; only the arm shortens to stay clear of the terrain
        // (docs/DECISIONS.md "Tactical camera: exception to the current focus", its Land roll row).
        const float target_arm = spring_arm_clear_dist(height_, look_, arm, d_req, d_min, c_.min_height_above_terrain, needs_lift);
        if (!spring_arm_active_) {
            spring_arm_dist_ = std::min(d_req, target_arm);
            if (target_arm < d_req - 0.5f) spring_arm_active_ = true;
        } else {
            if (target_arm <= spring_arm_dist_) {
                spring_arm_dist_ = target_arm;  // shorten immediately: never clip into terrain
            } else {
                const float rate = dt > 0.0f ? (1.0f - std::exp(-dt / 0.14f)) : 1.0f;
                spring_arm_dist_ += (std::min(d_req, target_arm) - spring_arm_dist_) * rate;
                if (std::fabs(spring_arm_dist_ - d_req) < 0.25f && target_arm >= d_req - 0.25f) {
                    spring_arm_dist_ = d_req;
                    spring_arm_active_ = false;
                }
            }
        }
    } else {
        spring_arm_active_ = false;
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
    if (tactical360()) {
        const Vec3 fwd = q_forward(q_);
        return std::asin(clampf(-fwd.z, -1.0f, 1.0f)) / kDegToRad;
    }
    return effective_pose().pitch;
}
float TacticalCameraController::distance() const { return tactical360() ? dist_.value : effective_pose().distance; }
float TacticalCameraController::fov_deg() const { return tactical360() ? fov_.value : effective_pose().fov; }
float TacticalCameraController::scroll_speed() const {
    const float opt = t_.scroll_speed_option > 0.1f ? t_.scroll_speed_option : 0.1f;
    return s_.key_speed(t_.windowed) * opt * 3e-4f * dist_.value;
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
        if (t_.absolute_scrolling) pan(0.01f * dist_.value * mux, 0.01f * dist_.value * muy);  // else push-scroll
    } else if (drag_ == Drag::Rotate && ov_level_ == 0) {
        const float ppu = t_.free_rotation && c_.pitch_per_mouse_unit == 0.0f ? t_.free_pitch_per_mouse_unit : c_.pitch_per_mouse_unit;
        rotate(mux * c_.yaw_per_mouse_unit, muy * ppu);
    }
}

void TacticalCameraController::mouse_360(const InputState& in, float aspect, float /*dt*/) {
    const ButtonState& mb = in.button(Button::Middle);
    const InputFrame& f = in.frame();
    const uint32_t wu = f.width > 0 ? f.width : 1u, hu = f.height > 0 ? f.height : 1u;
    const float w = static_cast<float>(wu), h = static_cast<float>(hu);
    const Drag prev_drag = drag_;
    drag_ = Drag::None;
    int32_t dx = 0, dy = 0;

    if (f.chord_orbit_active) {
        drag_ = in.alt() ? Drag::Roll : Drag::Rotate;
        dx = f.chord_dx;
        dy = f.chord_dy;
    } else if (mb.down) {
        if (in.alt()) {
            drag_ = Drag::Roll;
            dx = f.has_raw_delta ? f.raw_dx : mb.dx;
            dy = f.has_raw_delta ? f.raw_dy : mb.dy;
        } else if (in.ctrl()) {
            drag_ = Drag::Rotate;
            dx = f.has_raw_delta ? f.raw_dx : mb.dx;
            dy = f.has_raw_delta ? f.raw_dy : mb.dy;
        } else {
            drag_ = Drag::Pan;
            dx = mb.dx;
            dy = mb.dy;
        }
    }
    // In Tactical 360, an unmoved MMB click has no camera action (no reset on release).
    if (drag_ != Drag::Pan) grab_anchored_ = false;

    if (drag_ == Drag::Rotate) {
        if (prev_drag != Drag::Rotate) drag_up_sign_ = q_up(q_).z >= 0.0f ? 1.0f : -1.0f;
        if (dx != 0 || dy != 0) {
            zoom_anchor_active_ = false;
            if (t_.orbit_pan_smooth_time > 0.0f) q_smoothing_ = true;
            // Responsive 360 orbit: ~225 deg per full screen width, pitch uses camera's mouse unit sign
            const float mux = 150.0f * static_cast<float>(dx) / w;
            const float muy = -150.0f * static_cast<float>(dy) / h;
            const float ppu = c_.pitch_per_mouse_unit != 0.0f ? c_.pitch_per_mouse_unit : t_.free_pitch_per_mouse_unit;
            rotate(mux * c_.yaw_per_mouse_unit, muy * ppu);
        }
        return;
    }
    if (drag_ == Drag::Roll) {
        if (dx != 0) {
            zoom_anchor_active_ = false;
            if (t_.orbit_pan_smooth_time > 0.0f) q_smoothing_ = true;
            const float droll = 240.0f * static_cast<float>(dx) / w;
            roll(droll);
        }
        return;
    }
    if (drag_ == Drag::Pan && !scroll_locked_) {
        const bool moved = dx != 0 || dy != 0;
        if (moved) {
            stop_follow();
            pivot_easing_ = false;
            zoom_anchor_active_ = false;
        }
        if (prev_drag != Drag::Pan) {
            Vec3 hit{};
            grab_anchored_ = raycast_surface(aspect, wu, hu, f.mouse_x, f.mouse_y, hit);
            if (grab_anchored_) grab_anchor_ = hit;
            return;
        }
        if (!moved) return;
        if (grab_anchored_) {
            bool valid_hit = false;
            for (int iter = 0; iter < 4; ++iter) {
                Vec3 cur_hit{};
                if (!raycast_plane(aspect, wu, hu, f.mouse_x, f.mouse_y, grab_anchor_.z, cur_hit)) {
                    valid_hit = false;
                    break;
                }
                valid_hit = true;
                const float req_dx = grab_anchor_.x - cur_hit.x;
                const float req_dy = grab_anchor_.y - cur_hit.y;
                if (std::hypot(req_dx, req_dy) < 1e-3f) break;
                const Vec3 before = look_;
                const float want_x = look_.x + req_dx;
                const float want_y = look_.y + req_dy;
                set_look_at({want_x, want_y, look_.z});
                bound_look_at(aspect);
                if (height_ && c_.location_follows_terrain) {
                    look_.z = height_(look_.x, look_.y);
                    height_s_.snap(look_.z);
                }
                const float got_dx = look_.x - before.x;
                const float got_dy = look_.y - before.y;
                // Clamped at map bounds: re-anchor to actual pointer hit so no hidden offset accumulates
                if (std::fabs(got_dx - req_dx) > 0.5f || std::fabs(got_dy - req_dy) > 0.5f) {
                    Vec3 rehit{};
                    grab_anchored_ = raycast_surface(aspect, wu, hu, f.mouse_x, f.mouse_y, rehit);
                    if (grab_anchored_) grab_anchor_ = rehit;
                    break;
                }
            }
            if (!valid_hit) {
                grab_anchored_ = false;
                // Smooth fallback to distance-scaled camera-relative pan
                const float k = dist_.value * 1.2f;
                pan_360(-static_cast<float>(dx) / w * k * aspect, static_cast<float>(dy) / h * k);
                if (height_ && c_.location_follows_terrain) {
                    look_.z = height_(look_.x, look_.y);
                    height_s_.snap(look_.z);
                }
            }
        } else {
            // Distance-scaled camera-relative pan fallback while ray grazes/misses horizon
            const float k = dist_.value * 1.2f;
            pan_360(-static_cast<float>(dx) / w * k * aspect, static_cast<float>(dy) / h * k);
            if (height_ && c_.location_follows_terrain) {
                look_.z = height_(look_.x, look_.y);
                height_s_.snap(look_.z);
            }
            // Re-anchor as soon as a valid hit returns
            Vec3 rehit{};
            if (raycast_surface(aspect, wu, hu, f.mouse_x, f.mouse_y, rehit)) {
                grab_anchor_ = rehit;
                grab_anchored_ = true;
            }
        }
    }
}

void TacticalCameraController::update_360(const InputState& in, const Bindings& keys, float dt) {
    const InputFrame& f = in.frame();
    const uint32_t wu = f.width > 0 ? f.width : 1u, hu = f.height > 0 ? f.height : 1u;
    const float aspect = static_cast<float>(wu) / static_cast<float>(hu);
    mouse_360(in, aspect, dt);

    // Keyboard & edge scroll (screen-coherent on tactical plane)
    const ButtonState& lb = in.button(Button::Left);
    const bool dragging = drag_ != Drag::None;
    const bool edge = !dragging && !lb.down && f.mouse_inside;
    float tx = 0.0f, ty = 0.0f;
    if (!scroll_locked_) scroll_target(in, keys, s_, t_, edge, false, 0, 0, tx, ty);
    if (tx != 0.0f || ty != 0.0f) {
        stop_follow();
        pivot_easing_ = false;
        zoom_anchor_active_ = false;
    }
    scroll_smooth(tx, ty, dt, s_, scroll_vx_, scroll_vy_);
    if (scroll_vx_ != 0.0f || scroll_vy_ != 0.0f) {
        const float k = 3e-4f * dist_.value * dt;
        pan_360(scroll_vx_ * k, -scroll_vy_ * k);
    }

    // Keyboard yaw / pitch / roll (with pole-continuous yaw latch while held)
    const float yaw_axis = key_axis(in, keys, Action::RotateLeft, Action::RotateRight);
    if (yaw_axis != 0.0f) {
        if (!key_yaw_held_) {
            key_up_sign_ = q_up(q_).z >= 0.0f ? 1.0f : -1.0f;
            key_yaw_held_ = true;
        }
        orient_easing_ = false;
        zoom_anchor_active_ = false;
        q_ = q_norm(q_mul(q_axis_angle({0.0f, 0.0f, 1.0f}, -yaw_axis * t_.key_yaw_deg_per_s * dt * key_up_sign_ * kDegToRad), q_));
        q_target_ = q_;
        update_stable_heading();
    } else {
        key_yaw_held_ = false;
    }
    const float dpitch = key_axis(in, keys, Action::PitchDown, Action::PitchUp) * t_.key_pitch_deg_per_s * dt;
    if (dpitch != 0.0f) {
        zoom_anchor_active_ = false;
        rotate(0.0f, dpitch);
    }
    const float droll = key_axis(in, keys, Action::RollLeft, Action::RollRight) * t_.key_roll_deg_per_s * dt;
    if (droll != 0.0f) {
        zoom_anchor_active_ = false;
        roll(droll);
    }

    // Backslash (\) or Numpad 5 (exact unmodified): smoothly level the horizon
    if (!in.shift() && !in.ctrl() && !in.alt() && (in.key_pressed(vk::kOem5) || in.key_pressed(vk::kNumpad5))) {
        level_horizon();
    }

    // Continuous multiplicative zoom (wheel + zoom keys)
    const float wheel = dragging ? 0.0f : in.wheel();
    const float zk = key_axis(in, keys, Action::ZoomOut, Action::ZoomIn) * t_.key_zoom_notches_per_s * dt;
    if (wheel > 0.0f && !follow_active_) {
        Vec3 hit{};
        if (raycast_surface(aspect, wu, hu, f.mouse_x, f.mouse_y, hit)) {
            zoom_anchor_active_ = true;
            zoom_anchor_world_ = hit;
            zoom_anchor_px_x_ = f.mouse_x;
            zoom_anchor_px_y_ = f.mouse_y;
            zoom_anchor_w_ = wu;
            zoom_anchor_h_ = hu;
        } else {
            zoom_anchor_active_ = false;
        }
    } else if (wheel < 0.0f || zk != 0.0f) {
        zoom_anchor_active_ = false;
    }
    zoom(wheel + zk);

    if (keys.pressed(in, Action::ResetCamera)) ease_reset();
    step_360(dt);
}

void TacticalCameraController::update(const InputState& in, const Bindings& keys, float dt) {
    if (dt > 1.0f) dt = 1.0f;
    if (tactical360()) {
        update_360(in, keys, dt);
        return;
    }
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
        const float k = 3e-4f * dist_.value * dt;  // world speed = S x 3e-4 x distance
        pan(scroll_vx_ * k, -scroll_vy_ * k);
    }
    // [port: Gabriel] keyboard yaw / pitch / roll
    const float dyaw = key_axis(in, keys, Action::RotateLeft, Action::RotateRight) * t_.key_yaw_deg_per_s * dt;
    float dpitch = 0.0f;
    if (t_.free_rotation) {
        dpitch = key_axis(in, keys, Action::PitchDown, Action::PitchUp) * t_.key_pitch_deg_per_s * dt;
        const float dr = key_axis(in, keys, Action::RollLeft, Action::RollRight) * t_.key_roll_deg_per_s * dt;
        if (dr != 0.0f) roll(dr);
    }
    if (dyaw != 0.0f || dpitch != 0.0f) rotate(dyaw, dpitch);
    // zoom: wheel (not while a mouse drag is active) + [port: Gabriel] keys
    const float zk = key_axis(in, keys, Action::ZoomOut, Action::ZoomIn) * t_.key_zoom_notches_per_s * dt;
    zoom((dragging ? 0.0f : in.wheel()) + zk);
    if (keys.pressed(in, Action::ResetCamera)) reset();
    step(dt);
}

void TacticalCameraController::bound_delta(Vec3 look, float aspect, float& dx, float& dy) const {
    if (tactical360()) {
        float m = 0.0f;
        float rx = 1.0f, ry = 0.0f, fx = 0.0f, fy = 1.0f;
        pan_basis(rx, ry, fx, fy);
        if (land_) {
            const Vec3 fwd = q_forward(q_);
            const Vec3 up = q_up(q_);
            const float pr = std::asin(clampf(-fwd.z, -1.0f, 1.0f));
            const float pr_deg = pr / kDegToRad;
            // Smoothly fade frustum margin m to 0 across near-horizontal (0 deg), near-vertical (90 deg), and inverted views
            const float w_lo = smoothstep(5.0f, 35.0f, pr_deg);
            const float w_hi = 1.0f - smoothstep(70.0f, 88.0f, pr_deg);
            const float w_up = smoothstep(0.0f, 0.35f, up.z);
            const float w_fade = w_lo * w_hi * w_up;
            if (w_fade > 1e-5f) {
                const float pr_safe = clampf(pr, 5.0f * kDegToRad, 88.0f * kDegToRad);
                const float sp = std::sin(pr_safe);
                const float fov = fov_360(dist_.value);
                float v = (aspect > 0.0f ? fov / aspect : fov) * kDegToRad;
                if (aspect > 4.0f / 3.0f) v *= 1.25f;
                const float q_ang = std::min(pr_safe + 0.5f * v, kPi - 5.0f * kDegToRad);
                const float sq = std::sin(q_ang);
                if (sp > 1e-3f && sq > 1e-3f) {
                    const float h = dist_.value * sp;
                    const float m_raw = std::max(0.0f, h * std::cos(pr_safe) / sp - h * std::cos(q_ang) / sq);
                    m = m_raw * w_fade;
                }
            }
        }
        const float px = look.x + 0.5f * m * fx, py = look.y + 0.5f * m * fy;
        float lo_x = box_.min_x + c_.side_bounds_buffer + m, hi_x = box_.max_x - c_.side_bounds_buffer - m;
        float lo_y = box_.min_y + c_.bottom_bounds_buffer + m, hi_y = box_.max_y - c_.top_bounds_buffer - m;
        if (lo_x > hi_x) lo_x = hi_x = 0.5f * (box_.min_x + box_.max_x);
        if (lo_y > hi_y) lo_y = hi_y = 0.5f * (box_.min_y + box_.max_y);
        dx = px > hi_x ? hi_x - px : (px < lo_x ? lo_x - px : 0.0f);
        dy = py > hi_y ? hi_y - py : (py < lo_y ? lo_y - py : 0.0f);
        return;
    }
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
    const float yr = yaw_ * kDegToRad;
    const float px = look.x + 0.5f * m * std::sin(yr), py = look.y + 0.5f * m * std::cos(yr);
    float lo_x = box_.min_x + c_.side_bounds_buffer + m, hi_x = box_.max_x - c_.side_bounds_buffer - m;
    float lo_y = box_.min_y + c_.bottom_bounds_buffer + m, hi_y = box_.max_y - c_.top_bounds_buffer - m;
    // [port] a box narrower than its margins collapses to its centre, as limits() does (retail's high-first test would
    // move the look-at between the two bounds on alternate passes).
    if (lo_x > hi_x) lo_x = hi_x = 0.5f * (box_.min_x + box_.max_x);
    if (lo_y > hi_y) lo_y = hi_y = 0.5f * (box_.min_y + box_.max_y);
    dx = px > hi_x ? hi_x - px : (px < lo_x ? lo_x - px : 0.0f);
    dy = py > hi_y ? hi_y - py : (py < lo_y ? lo_y - py : 0.0f);
}

void TacticalCameraController::bound_look_at(float aspect) {
    float dx = 0.0f, dy = 0.0f;
    bound_delta(look_, aspect, dx, dy);
    look_.x += dx;
    look_.y += dy;
}

CameraParams TacticalCameraController::params_360(float aspect) const {
    Vec3 look = look_;
    float dx = 0.0f, dy = 0.0f;
    bound_delta(look, aspect, dx, dy);
    look.x += dx;
    look.y += dy;
    if (land_ && height_ && c_.location_follows_terrain && (dx != 0.0f || dy != 0.0f)) {
        look.z = height_(look.x, look.y);
    }

    Vec3 fwd = q_forward(q_);
    Vec3 up = q_up(q_);
    Vec3 right = q_right(q_);
    float eff_dist = dist_.value;

    // Land spring-arm terrain clearance: keep pivot grounded, shorten arm to nearest clear point,
    // and if even minimum arm intersects terrain, lift arm direction toward +Z to a clear pose.
    if (land_ && height_) {
        const float d_min = std::max({c_.near_clip * 2.0f, c_.min_height_above_terrain + 1.0f, std::min(c_.distance_min * 0.25f, 30.0f)});
        const float d_cap = spring_arm_active_ ? std::min(eff_dist, spring_arm_dist_) : eff_dist;
        const Vec3 arm = fwd * -1.0f;
        bool needs_lift = false;
        eff_dist = spring_arm_clear_dist(height_, look, arm, d_cap, d_min, c_.min_height_above_terrain, needs_lift);
        if (needs_lift) {
            // Even minimum arm intersects terrain (or shallow eye below clearance): lift displayed arm toward +Z keeping pivot grounded
            auto clear_at = [&](float alpha, Vec3& out_arm) {
                Vec3 cand{arm.x * (1.0f - alpha), arm.y * (1.0f - alpha), arm.z * (1.0f - alpha) + alpha};
                if (tactical::dot(cand, cand) < 1e-6f) cand = {stable_rx_ * (1.0f - alpha), stable_ry_ * (1.0f - alpha), alpha};
                out_arm = v3_norm(cand, {0.0f, 0.0f, 1.0f});
                const Vec3 e{look.x + out_arm.x * eff_dist, look.y + out_arm.y * eff_dist, look.z + out_arm.z * eff_dist};
                return e.z >= height_(e.x, e.y) + c_.min_height_above_terrain;
            };
            Vec3 lifted = arm;
            if (!clear_at(0.0f, lifted)) {
                float lo = 0.0f, hi = 1.0f;
                for (int b = 0; b < 12; ++b) {
                    const float mid = 0.5f * (lo + hi);
                    Vec3 tmp;
                    if (clear_at(mid, tmp)) hi = mid;
                    else lo = mid;
                }
                (void)clear_at(hi, lifted);
                fwd = lifted * -1.0f;
                // Re-orthonormalize up and right around the lifted forward axis
                Vec3 u_proj = up - fwd * tactical::dot(up, fwd);
                if (tactical::dot(u_proj, u_proj) < 1e-6f) u_proj = tactical::cross(right, fwd);
                up = v3_norm(u_proj, {0.0f, 1.0f, 0.0f});
                right = v3_norm(tactical::cross(fwd, up), {1.0f, 0.0f, 0.0f});
                up = v3_norm(tactical::cross(right, fwd), up);
            }
        }
    }

    CameraParams p;
    p.target = look;
    p.eye = {look.x - fwd.x * eff_dist, look.y - fwd.y * eff_dist, look.z - fwd.z * eff_dist};
    p.up = up;
    p.distance = eff_dist;
    const Vec3 d_vec = p.eye - p.target;
    if (eff_dist > 1e-5f) {
        p.orbit_yaw = std::atan2(d_vec.y, d_vec.x);
        p.orbit_pitch = std::asin(clampf(d_vec.z / eff_dist, -1.0f, 1.0f));
    }
    p.roll = roll_deg() * kDegToRad;
    p.fov_x = tactical_fov_x(fov_.value, aspect);
    p.znear = c_.near_clip;
    p.zfar = c_.far_clip;
    p.fade_begin = c_.fade_begin;
    p.fade_end = c_.fade_end;
    return p;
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
    // Wheel = planet zoom (§5); [port: Gabriel] the zoom keys act as one notch per press.
    float notches = dragging_ ? 0.0f : in.wheel();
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
