// Tactical 360 (docs/camera-rework-proposal-v2.md): the opt-in quaternion orbit, grab-pan, continuous zoom,
// follow and raycasts of TacticalCameraController. camera.cpp keeps the retail-derived path and dispatches here
// when tactical360() (#1184: split out, behaviour unchanged).
#include "alamo/ui/camera.hpp"
#include "alamo/ui/picking.hpp"

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

#include "camera_detail.hpp"

namespace alamo::ui {

using namespace camera_detail;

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

bool TacticalCameraController::pitch_yaw_at_defaults_360() const {
    const CameraQuat cur = orient_easing_ ? orient_to_ : q_;
    return q_angle_deg(cur, default_quat()) < 0.1f;
}

void TacticalCameraController::set_overview_360(int32_t level) {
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
}

void TacticalCameraController::set_yaw_deg_360(float y) {
    orient_easing_ = false;
    q_smoothing_ = false;
    const float dy = wrap180(y - yaw_deg());
    q_ = q_norm(q_mul(q_axis_angle({0.0f, 0.0f, 1.0f}, -dy * kDegToRad), q_));
    q_target_ = q_;
    const float yr = wrap180(y) * kDegToRad;
    stable_rx_ = std::cos(yr);
    stable_ry_ = -std::sin(yr);
    yaw_ = wrap180(y);
}

void TacticalCameraController::set_pitch_deg_360(float p) {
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
}

void TacticalCameraController::set_distance_360(float d) {
    dist_.snap(clampf(d, strategic_distance_min(), strategic_distance_max()));
    spl_.snap(normal_fraction_from_distance(dist_.value));
    fov_.snap(fov_360(dist_.value));
    if (land_ && c_.use_splines && !manual_pitch_) {
        q_ = q_from_ypr(yaw_deg(), auto_pitch_360(dist_.value), roll_deg());
        q_target_ = q_;
        update_stable_heading();
    }
    update_overview_hysteresis();
}

void TacticalCameraController::rotate_360(float dyaw, float dpitch) {
    orient_easing_ = false;
    if (dpitch != 0.0f) manual_pitch_ = true;
    const float up_sign = (drag_ == Drag::Rotate) ? drag_up_sign_ : (q_up(q_).z >= 0.0f ? 1.0f : -1.0f);
    CameraQuat& dst = (t_.orbit_pan_smooth_time > 0.0f && q_smoothing_) ? q_target_ : q_;
    if (dyaw != 0.0f) dst = q_mul(q_axis_angle({0.0f, 0.0f, 1.0f}, -dyaw * up_sign * kDegToRad), dst);
    if (dpitch != 0.0f) {
        const CameraQuat before = q_norm(dst);
        dst = q_mul(dst, q_axis_angle({1.0f, 0.0f, 0.0f}, -dpitch * kDegToRad));
        // #1182 land: the pitch stops where even the shortest spring arm would put the eye under the terrain. Without
        // this the orientation kept turning under the ground while params_360 drew a lifted pose, and the view snapped
        // 40-95 degrees (and the drag direction reversed) when the orbit came out on the other side. A pose that is
        // already buried may still pitch (out of it).
        if (land_ && height_) {
            const float d_min = std::max({c_.near_clip * 2.0f, c_.min_height_above_terrain + 1.0f, std::min(c_.distance_min * 0.25f, 30.0f)});
            auto buried = [&](const CameraQuat& q) {
                bool lift = false;
                (void)spring_arm_clear_dist(height_, look_, q_forward(q_norm(q)) * -1.0f, dist_.value, d_min, c_.min_height_above_terrain, lift);
                return lift;
            };
            if (buried(dst) && !buried(before)) dst = before;
        }
    }
    dst = q_norm(dst);
    if (!(t_.orbit_pan_smooth_time > 0.0f && q_smoothing_)) q_target_ = q_;
    update_stable_heading();
}

void TacticalCameraController::roll_360(float droll) {
    orient_easing_ = false;
    CameraQuat& dst = (t_.orbit_pan_smooth_time > 0.0f && q_smoothing_) ? q_target_ : q_;
    dst = q_norm(q_mul(dst, q_axis_angle({0.0f, 1.0f, 0.0f}, droll * kDegToRad)));
    if (!(t_.orbit_pan_smooth_time > 0.0f && q_smoothing_)) q_target_ = q_;
    update_stable_heading();
}

void TacticalCameraController::zoom_360(float notches) {
    const float factor = std::pow(kZoomStepFactor, -notches);
    dist_.target = clampf(dist_.target * factor, strategic_distance_min(), strategic_distance_max());
    spl_.target = normal_fraction_from_distance(dist_.target);
    fov_.target = fov_360(dist_.target);
}

void TacticalCameraController::bound_delta_360(Vec3 look, float aspect, float& dx, float& dy) const {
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
}

float TacticalCameraController::pitch_deg_360() const {
    const Vec3 fwd = q_forward(q_);
    return std::asin(clampf(-fwd.z, -1.0f, 1.0f)) / kDegToRad;
}

float TacticalCameraController::yaw_deg_360() const {
    const Vec3 fwd = q_forward(q_);
    if (std::hypot(fwd.x, fwd.y) > 0.1f) {
        return wrap180(std::atan2(fwd.x, fwd.y) / kDegToRad);
    }
    float rx = 1.0f, ry = 0.0f, fx = 0.0f, fy = 1.0f;
    pan_basis(rx, ry, fx, fy);
    return wrap180(std::atan2(fx, fy) / kDegToRad);
}

float TacticalCameraController::roll_deg_360() const {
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

// Current Controls -> Tactical 360: the retail pose becomes the quaternion orbit.
void TacticalCameraController::enter_tactical360(const CameraTuning& t) {
    const Pose e = effective_pose();
    dist_.snap(clampf(e.distance, strategic_distance_min(), strategic_distance_max()));
    fov_.snap(e.fov);
    t_ = t;
    sync_quat_from_euler();
    clear_transient_state();
    update_overview_hysteresis();
}

// Tactical 360 -> Current Controls: the orbit becomes the retail yaw / pitch.
void TacticalCameraController::leave_tactical360(const CameraTuning& t) {
    sync_euler_from_quat();
    clear_transient_state();
    t_ = t;
    dist_.snap(clampf(dist_.value, c_.distance_min, c_.distance_max));
}

}  // namespace alamo::ui
