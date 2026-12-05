// Internal to alamo_ui: the camera helpers camera.cpp (the retail-derived tactical and galactic cameras) and
// camera_360.cpp (the Tactical 360 mode, #1184) share. Not installed; include only from engine/ui/src.
#pragma once

#include <cmath>
#include <cstdint>

#include "alamo/tactical/spatial_tree.hpp"
#include "alamo/ui/camera.hpp"
#include "alamo/ui/input.hpp"

namespace alamo::ui::camera_detail {
inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
// Angle in degrees wrapped to (-180, 180] [port: Gabriel free rotation].
inline float wrap180(float a) {
    a = std::fmod(a, 360.0f);
    if (a > 180.0f) a -= 360.0f;
    if (a <= -180.0f) a += 360.0f;
    return a;
}
inline float smoothstep01(float x) {
    const float t = clampf(x, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
inline float smoothstep(float e0, float e1, float x) {
    if (e0 == e1) return x < e0 ? 0.0f : 1.0f;
    return smoothstep01((x - e0) / (e1 - e0));
}
inline Vec3 v3_norm(Vec3 v, Vec3 fallback = {0.0f, 0.0f, 1.0f}) {
    const float l = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    return l > 1e-8f ? Vec3{v.x / l, v.y / l, v.z / l} : fallback;
}
inline CameraQuat q_norm(CameraQuat q) {
    const float l = std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
    return l > 1e-8f ? CameraQuat{q.w / l, q.x / l, q.y / l, q.z / l} : CameraQuat{1.0f, 0.0f, 0.0f, 0.0f};
}
inline CameraQuat q_mul(CameraQuat a, CameraQuat b) {
    return {a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
            a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
            a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w};
}
inline CameraQuat q_axis_angle(Vec3 axis, float rad) {
    const float h = 0.5f * rad;
    const float s = std::sin(h), c = std::cos(h);
    return {c, axis.x * s, axis.y * s, axis.z * s};
}
inline Vec3 q_rotate(CameraQuat q, Vec3 v) {
    const Vec3 u{q.x, q.y, q.z};
    const Vec3 t = tactical::cross(u, v) * 2.0f;
    return v + t * q.w + tactical::cross(u, t);
}
inline Vec3 q_right(CameraQuat q) { return q_rotate(q, {1.0f, 0.0f, 0.0f}); }
inline Vec3 q_forward(CameraQuat q) { return q_rotate(q, {0.0f, 1.0f, 0.0f}); }
inline Vec3 q_up(CameraQuat q) { return q_rotate(q, {0.0f, 0.0f, 1.0f}); }
inline CameraQuat q_from_ypr(float yaw_deg, float pitch_deg, float roll_deg) {
    const CameraQuat qy = q_axis_angle({0.0f, 0.0f, 1.0f}, -yaw_deg * kDegToRad);
    const CameraQuat qp = q_axis_angle({1.0f, 0.0f, 0.0f}, -pitch_deg * kDegToRad);
    const CameraQuat qr = q_axis_angle({0.0f, 1.0f, 0.0f}, roll_deg * kDegToRad);
    return q_norm(q_mul(q_mul(qy, qp), qr));
}
inline float q_dot(CameraQuat a, CameraQuat b) { return a.w * b.w + a.x * b.x + a.y * b.y + a.z * b.z; }
inline CameraQuat q_slerp(CameraQuat a, CameraQuat b, float t) {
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
inline float q_angle_deg(CameraQuat a, CameraQuat b) {
    const float d = clampf(std::fabs(q_dot(a, b)), 0.0f, 1.0f);
    return 2.0f * std::acos(d) / kDegToRad;
}
inline constexpr float kZoomStepFactor = 1.15f;
inline constexpr float kMinGrabSin = 0.06f;

inline float spring_arm_clear_dist(const TerrainHeightFn& height, Vec3 look, Vec3 arm, float d_cap, float d_min, float min_h,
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
inline CameraParams make_params(Vec3 look, float yaw_deg, float pitch_deg, float distance) {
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
inline float key_axis(const InputState& in, const Bindings& k, Action neg, Action pos) {
    return (k.held(in, pos) ? 1.0f : 0.0f) - (k.held(in, neg) ? 1.0f : 0.0f);
}
inline int32_t clampi(int32_t v, int32_t lo, int32_t hi) { return v < lo ? lo : (v > hi ? hi : v); }

// Scroll target velocity T (legacy docs/re/P1_CAMERA_INPUT.md §2.1), speed units / s, y screen-down.
//   edge: edge scrolling allowed this frame; push: push mode (distances from the press point (px, py) past a dead zone).
inline void scroll_target(const InputState& in, const Bindings& keys, const ScrollConstants& s, const CameraTuning& t, bool edge,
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
}  // namespace alamo::ui::camera_detail
