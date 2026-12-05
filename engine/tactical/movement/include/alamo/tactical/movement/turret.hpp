// The TURRET behaviour's slew (service 0x632270: aim 0x632050 + motion 0x631210) for one turret, shared by
// MovementSystem::tick_turrets (units with a locomotor, S8 t24) and hosts that keep the turret of an object without a
// movement unit (#1205: TURRET structures on land, defense satellites in space). The behaviour belongs to the object, not
// to its locomotor, so both run the same step.
#pragma once
#include <cstdint>

namespace alamo::tactical::movement {

struct TurretState {
    float cur[3] = {0.0f, 0.0f, 0.0f};  // current angles (x unused, elevation, yaw relative to the body), degrees
    float tgt[3] = {0.0f, 0.0f, 0.0f};  // target angles
    float idle = 0.0f;                  // the idle start, seconds
    bool hold = false;                  // the first idle frame froze the target
    bool aim = false;                   // aiming at a point this service
};

struct TurretParams {
    float speed = 0.0f;         // Turret_Rotate_Speed, degrees per frame (no frame-time scaling)
    float extent = 180.0f;      // the yaw clamp (Turret_Rotate_Extent_Degrees, or the deployed one)
    float rest_delay = 2.0f;    // Turret_Rotate_To_Rest_Delay_Sec
    const float* rest = nullptr;  // the rest angle in force (3 floats)
};

// One service: with `has_aim`, aim at the world point (ax, ay, az) from the body at (px, py, pz) facing `body_yaw`
// degrees; without it, the idle return (hold one frame, then the rest angle after the delay). Then one motion step.
// `now` is the sim time in seconds.
void turret_step(float* cur, float* tgt, float& idle, bool& hold, bool& aim, const TurretParams& p, bool has_aim,
                 float ax, float ay, float az, float px, float py, float pz, float body_yaw, float now);

inline void turret_step(TurretState& s, const TurretParams& p, bool has_aim, float ax, float ay, float az, float px, float py,
                        float pz, float body_yaw, float now) {
    turret_step(s.cur, s.tgt, s.idle, s.hold, s.aim, p, has_aim, ax, ay, az, px, py, pz, body_yaw, now);
}

// The aim state the targeting service reads: 1 aimed (0x386170 equality), 0 still slewing, -2 the target is beyond the
// yaw extent (cannot aim), -1 not aiming.
int8_t turret_aim_state(const float* cur, const float* tgt, bool aim, float extent);
inline int8_t turret_aim_state(const TurretState& s, float extent) { return turret_aim_state(s.cur, s.tgt, s.aim, extent); }

// 0x386170: every component equal within 0.0001, negative values wrapped by +360 first.
bool turret_angles_equal(const float* a, const float* b);

}  // namespace alamo::tactical::movement
