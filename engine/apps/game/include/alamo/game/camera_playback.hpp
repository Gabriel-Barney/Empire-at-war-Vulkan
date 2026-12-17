#pragma once
#include <algorithm>
#include <cmath>
#include <optional>
#include <set>
#include <utility>

#include "alamo/game/battle_cam.hpp"
#include "alamo/game/battle_fx.hpp"
#include "alamo/ui/camera.hpp"
#include "alamo/ui/input.hpp"

namespace alamo::game {

// Window lifetime. A swallowed key stays hidden through a view change until released.
struct CameraPlayback {
    UnsyncedRandom rng;  // the unsynced generator (NoiseOffset draws), reseeded from the wall clock at init
    bool enabled = true;                  // GameConstants In_Game_Cinematics
    float letterbox_height = 0.085f;      // GameConstants Camera_FX_Manager_Letterbox_Height
    uint32_t shots = 0, skipped = 0, completed = 0, shakes = 0;  // diagnostics
    ui::KeySet cam_swallowed;      // keys the controller swallowed, hidden until released
    ui::KeySet cam_prev_down;      // the previous frame's keys down (key-up edges)

    bool change_world(int world) { return std::exchange(world_, world) != world; }

private:
    int world_ = 0;  // 0 none, 1 galactic, 2 battle. A change restarts TAA history.
};

// the in-game cinematic camera (legacy docs/re/TSW_PLANET_DESTROY.md §11; battle_fx.hpp, app_cinematic.cpp): the TSW
// firing shot started by the Fire cue, its shake trackers (the state-9 explosion), the letterbox, the saved RTS camera.
// Presentation only: driven by the tactical frame count, overrides the rendered battle camera and the listener, hides
// the HUD and the cursor, swallows mouse input; never written into the sim.
struct CinematicView {
    TswFiringShot shot;
    CameraShake shake;
    Letterbox letterbox;
    objects::ObjectId tsw = objects::kNoObjectId;
    SavedCamera<ui::TacticalCameraController> saved_camera;  // +0x2c8: the mode camera saved once at cinematic mode on
    int32_t clock = 0;  // shot clock of the frame being drawn
    // #462 the battle cam (battle_cam.hpp): Movie Mode, Cinematic View and b_camera_t on the same controller. A
    // shot start ends a running TSW shot and a TSW Fire ends the battle cam (0x2cbb80).
    BattleCam cam;
    bool cam_on = false;           // cinematic mode on for the battle cam (camera saved, letterbox, rate lock)
    uint32_t cam_serial = 0;       // BattleCam::serial() of the shot the clock runs for
    uint32_t cam_start = 0;        // tactical frame of that shot's start (shot clock 0)
    int32_t cam_clock = 0;         // its shot clock at the frame being drawn
    float render_alpha = 1.0f;    // same sample as the rendered ships
    std::optional<float> clearance_z;  // previous clear eye height within this shot
    FlybyPath flyby;
    ui::Vec3 flyby_up{};       // unrolled screen up within this menu shot
    InterestingState interesting;  // #568 +0x360 / +0x368 / +0x370
    objects::ObjectId engine_object = objects::kNoObjectId;  // +0x318: the object whose engine loop plays (#564)
    objects::TypeIndex engine_type = objects::kNone;
    // #572 the death path (0x39bdb0 -> 0x2cc940): the death clones seen so far (each may start one glory shot as it
    // appears) and the tactical frame of the last glory shot (+0x3a0; at most one every FPS x 5 frames).
    std::set<objects::ObjectId> glory_seen;
    uint32_t glory_frame = 0;
    bool glory_any = false;
    static constexpr double kEntrySeconds = 5.5;
    static constexpr double kArrivalSeconds = 5.0;
    double entry_left = 0.0;
    objects::ObjectId entry_ship = objects::kNoObjectId;
    std::optional<ui::Vec3> entry_position;
    SpaceFocusLatch space_focus_latch;
    bool focus_selection_requested = false;

    double entry_duration() const { return entry_ship == objects::kNoObjectId ? kEntrySeconds : kArrivalSeconds; }

    void begin_entry(ui::TacticalCameraController& camera, objects::ObjectId ship) {
        entry_ship = ship;
        entry_left = entry_duration();
        entry_position.reset();
        // #1611: the attacking fleet hands off at the outer normal zoom, including when skipped.
        if (ship != objects::kNoObjectId) camera.set_distance(camera.constants().distance_max);
        letterbox.slide_in();
    }

    bool apply_entry(ui::CameraParams& cp, const ui::Vec3* arrival = nullptr) {
        if (entry_left <= 0.0) return false;
        const auto ease_out = [](double remaining) {
            const float f = static_cast<float>(std::clamp(remaining, 0.0, 1.0));
            return f * f * (3.0f - 2.0f * f);
        };
        if (entry_ship != objects::kNoObjectId) {
            if (arrival) entry_position = *arrival;  // fade from the last sample if the hull disappears
            // The first pass dives toward the hull, then releases the moving focus during the pullback.
            const float approach = ease_out((entry_left - 4.1) / 0.9);
            const float track = ease_out((entry_left - 1.3) / 1.65);
            if (entry_position) cp.target = cp.target + (*entry_position - cp.target) * (track * (0.92f - 0.36f * approach));
            // #1611: the horizon rises first. The second framing holds for the last
            // 1.3 seconds, then the HUD cuts to the normal outer zoom.
            const float low = ease_out((entry_left - 2.25) / 1.75);
            const float lift = ease_out((entry_left - 1.95) / 1.20);
            cp.distance *= 1.0f - 0.70f * track + 0.42f * approach;
            cp.orbit_pitch *= 1.0f - low;
            cp.target.z += (0.35f - 0.45f * approach) * cp.distance * lift;
            cp.fov_x = 2.0f * std::atan(std::tan(cp.fov_x * 0.5f) * (0.73f + 0.27f * track));
        } else {
            const float ease = ease_out(entry_left / entry_duration());
            cp.distance *= 1.0f - 0.5f * ease;
            cp.orbit_pitch *= 1.0f - 0.8f * ease;
        }
        // The listener and explicit look-at path use the eye rather than the orbit.
        const float xy = cp.distance * std::cos(cp.orbit_pitch);
        cp.eye = {cp.target.x + xy * std::cos(cp.orbit_yaw), cp.target.y + xy * std::sin(cp.orbit_yaw),
                  cp.target.z + cp.distance * std::sin(cp.orbit_pitch)};
        return true;
    }

    bool active() const { return shot.active() || cam.active() || entry_left > 0.0; }
    void lose_focus() {
        space_focus_latch.reset();
        focus_selection_requested = false;
    }
};

struct BattleCamera {
    CinematicView view;
    uint32_t overview_seen = 0;  // #66 overview_changes() at the last drawn frame

    bool select_wing(int32_t wing, double now) {
        const bool again = wing == wing_last_ && now - wing_last_s_ <= 0.4;
        wing_last_ = wing;
        wing_last_s_ = now;
        return again;
    }

    // mcx6 t05: a different battle or a load starts a new script timeline.
    bool script_restart(const void* battle, uint32_t frame) {
        const bool restart = battle != script_battle_ || frame < script_frame_;
        script_battle_ = battle;
        script_frame_ = frame;
        return restart;
    }

private:
    int32_t wing_last_ = -1;
    double wing_last_s_ = -1.0e30;
    const void* script_battle_ = nullptr;
    uint32_t script_frame_ = 0;
};

}  // namespace alamo::game
