#include "movement_system_internal.hpp"
#include "alamo/core/profile.hpp"

namespace alamo::tactical::movement {

// 0x5cfba0: a ship that already is in a field, or is sent into one, flies through its kind; one that asteroids do not hurt
// always flies through asteroid fields. Fighters do not pass that function.
uint32_t MovementSystem::space_avoid_mask(const Unit& u, V2 goal) const {
    if (is_fighter(u)) return kSpaceDefaultMask;
    uint32_t mask = ~(space_.query_static(u.m.pos, u.m.pos, 0.0f) | space_.query_static(goal, goal, 0.0f));
    if (!eng_->takes_asteroid_damage(u.d.id)) mask &= ~static_cast<uint32_t>(kSpaceAsteroid);
    return (mask | kSpaceMoving | kSpaceStatic | kSpaceImpassableAsteroid) & kSpaceDefaultMask;
}

// `speed` under the fleet's cap. An idle drift is never slower than SpaceIdleMovementSpeed.
float MovementSystem::cruise_speed(const Unit& u, float speed) const {
    speed = std::min(speed, u.cohesion_speed);
    return u.idle_drift ? std::max(speed, cfg_.constants.space_idle_movement_speed) : speed;
}

// What both models ask their planner for; `threat` (owner_threat) lives as long as the request.
SpaceRequest MovementSystem::space_request(const Unit& u, uint32_t frame, const ThreatFn& threat) const {
    SpaceRequest q;
    q.self = u.d.id;
    q.start = u.m.pos;
    q.goal = u.goal;
    q.start_heading = u.m.yaw;
    q.speed = cruise_speed(u, u.lp.max_speed);
    q.turn_rate = u.lp.turn_rate;
    q.radius = u.d.radius;
    q.hull = path_hull(u);
    q.layer = u.d.space_layer;
    q.mask = u.space_plan.avoid;
    q.now = frame;
    q.accel = u.lp.accel;      // OI tactical: speed-change operators
    q.decel = u.lp.decel;
    q.goal_facing = u.facing;  // OI tactical: facing mode (kNoFacing = none)
    q.threat_threshold = u.threat;  // §4.2: threat mode
    q.space_layer_type = u.d.space_layer_type;
    q.threat = threat ? &threat : nullptr;
    return q;
}

// The unit takes the path planned for it, or gives up its order when there is none (false).
bool MovementSystem::take_space_path(Unit& u, SpacePath& path, uint32_t frame) {
    u.need_path = false;
    ++stats_.paths_planned;
    if (path.fallback) ++stats_.space_fallbacks;
    if (!path.ok || path.wps.empty()) {
        ++stats_.path_failures;
        u.has_goal = false;
        u.failed = true;
        if (is_fighter(u)) {  // [port] no path: idle where it is (§4.3 step 5 solo entry) instead of coasting
            u.fs.dest = f3_add(u.fs.b.p, u.fs.b.v);
            u.fs.stored = u.fs.b.o;
            if (u.sm.state == LocoState::FighterMoving) f_enter_idle(u);
        }
        return false;
    }
    u.wps = std::move(path.wps);
    u.fs.idx = 0;  // fighters: path +0x60
    u.path_start = frame;
    u.path_lag = 0.0f;  // S10-int
    u.following = true;
    // #1242: the path submit 0x53a900 drops a Use_Special_Submit_Rules object's record (0x539470)
    if (u.d.special_submit) space_.clear_track(u.d.id);
    return true;
}

// The model that flies the ships on this tick. Steering starts with space_steering_ships on the field and ends below three
// quarters of that. A ship on its way in the other model gets a new route.
MovementSystem::Flight MovementSystem::choose_flight(uint32_t frame) {
    uint32_t ships = 0;
    bool steered = false;
    for (const Unit& u : units_) {
        ships += !is_fighter(u) && !u.d.no_locomotor;
        steered |= u.following && !is_fighter(u) && u.flight == Flight::Steered;
    }
    const uint32_t from = cfg_.space_steering_ships;
    const Flight model = cfg_.space_steering && ships >= (steered ? from - from / 4 : from) ? Flight::Steered : Flight::Planned;
    for (Unit& u : units_) {
        if (!u.following || is_fighter(u) || u.flight == model) continue;
        if (!u.need_path) u.space_plan.since = frame;
        u.need_path = true;
        u.start_frame = std::min(u.start_frame, frame);
        if (model == Flight::Steered) continue;  // planned on this tick
        // A steered route has no times: straight on until its path is planned.
        constexpr float kCoast = 100.0f;
        const V2 ahead = u.m.pos + dir_from_deg(u.m.yaw) * (u.m.speed * kCoast);
        u.wps = {{u.m.pos, u.m.yaw, u.m.speed, 0.0f}, {ahead, u.m.yaw, u.m.speed, kCoast}};
        u.path_start = frame;
        u.path_lag = 0.0f;
        u.make_for(0);
    }
    return model;
}

// The turn in place to heading `to` (wrapped), from the next frame on, at the turn rate slowed down for the ship's layer.
void MovementSystem::start_space_turn(Unit& u, float to, uint32_t frame) const {
    u.turning = true;
    u.turn_to = to;
    const float frames = std::fabs(wrap_deg(to - u.m.yaw)) / u.lp.turn_rate * slowdown_for_layer(cfg_.constants, u.d.space_layer);
    u.space_turn = {u.m.yaw, frame + 1, static_cast<uint32_t>(std::ceil(frames))};
}

// Where the turn in place stands at the end of `frame`.
SpacePose MovementSystem::space_turn_pose(const Unit& u, uint32_t frame) {
    const auto& turn = u.space_turn;
    const float t = turn.frames > 0 ? std::min(1.0f, static_cast<float>(frame - turn.start + 1) / static_cast<float>(turn.frames)) : 1.0f;
    return {u.m.pos, wrap_deg(turn.from + wrap_deg(u.turn_to - turn.from) * t), 0.0f, t >= 1.0f};
}

// #1653: SimpleSpace banks against the signed change in heading (0x624c10).
// The stopped state 0x16 levels at the full roll rate (0x626420).
void MovementSystem::bank(Unit& u, float next_yaw) {
    const float limit = u.sp.bank_turn_angle;
    float step = u.sp.roll_rate;
    if (limit <= 0.0f || step <= 0.0f) return;
    float& roll = u.sm.lean;
    float target = 0.0f;
    if ((u.following || u.turning) && u.lp.turn_rate > 0.0f) {
        roll = wrap_deg(roll);
        const float turn = wrap_deg(next_yaw - u.m.yaw);
        target = -limit * std::clamp(2.0f * turn / u.lp.turn_rate, -1.0f, 1.0f);
        step *= std::clamp(std::fabs(target - roll) / limit, 0.1f, 1.0f);
    }
    roll += std::clamp(target - roll, -step, step);
}

// The ship reached the end of its path: it turns to the ordered facing, or its order is over.
void MovementSystem::finish_flight(Unit& u, uint32_t frame) {
    u.following = false;
    u.m.speed = 0.0f;
    if (u.need_path) return park_space(u, frame);  // a new order waits for its path: the old one's end is no arrival
    if (u.facing != kNoFacing && std::fabs(wrap_deg(u.facing - u.m.yaw)) > 0.01f && u.lp.turn_rate > 0.0f) {
        start_space_turn(u, wrap_deg(u.facing), frame);
    } else {
        u.has_goal = false;
        u.arrived = true;
    }
    park_space(u, frame);
}

// One tick of a ship: along the step its model gives, or on with its turn in place.
void MovementSystem::fly_ship(Unit& u, const FlightStep& step, Flight model, uint32_t frame) {
    if (u.following) {
        if (!u.d.no_locomotor) bank(u, step.pose.heading);
        u.make_for(step.waypoint);
        u.m.pos = step.pose.pos;
        u.m.yaw = wrap_deg(step.pose.heading);
        u.m.speed = step.pose.speed;
        if (step.pose.done) {
            finish_flight(u, frame);
        } else if (model == Flight::Steered) {  // a planned path is in the occupancy as a whole
            track_steered(u, frame);
        }
        return;
    }
    const SpacePose turn = u.turning ? space_turn_pose(u, frame) : SpacePose{u.m.pos, u.m.yaw};
    if (!u.d.no_locomotor) bank(u, turn.heading);
    u.m.yaw = turn.heading;
    if (!turn.done) return;
    u.turning = false;
    u.has_goal = false;
    u.arrived = true;
    park_space(u, frame);
}

void MovementSystem::tick_space(uint32_t frame, const ParallelFor& pf) {
    profile::Steps steps;
    const Flight model = choose_flight(frame);
    const bool steered = model == Flight::Steered;
    std::vector<uint32_t> due;
    for (uint32_t i = 0; i < units_.size(); ++i) {
        Unit& u = units_[i];
        if (!u.need_path || frame < u.start_frame) continue;
        // A held ship cannot plan at zero speed. Keep its order pending and retire the old path on takeover.
        if (steered && !is_fighter(u) && u.speed_factor == 0.0f) {
            if (u.following) {
                u.wps.clear();
                u.make_for(0);
                finish_flight(u, frame);
            }
            continue;
        }
        due.push_back(i);
    }
    if (steered || !due.empty()) {
        space_.build_index(&pf, static_cast<float>(frame));  // the parallel occupancy queries visit only nearby entries
        ALAMO_PROFILE_STEP(steps, "mov.space.index");
    }
    if (!due.empty()) {
        if (steered) plan_steered_routes(due, frame, pf);
        else plan_timed_paths(due, frame, pf);
        ALAMO_PROFILE_STEP(steps, "mov.space.plan");
    }
    std::vector<FlightStep> next(units_.size());
    if (steered) steer_ships(next, frame, pf);
    else play_timed_paths(next, frame, pf);
    for (size_t i = 0; i < units_.size(); ++i) {
        Unit& u = units_[i];
        // [port] steering leaves an object without a locomotor alone, its turn in place included
        if (!is_fighter(u) && !(steered && u.d.no_locomotor)) fly_ship(u, next[i], model, frame);
    }
    ALAMO_PROFILE_STEP(steps, "mov.space.follow");
    tick_fighters(frame, pf);  // FIGHTER_FLYING §2-§5 (serial, ascending id)
    ALAMO_PROFILE_STEP(steps, "mov.space.fighters");
}

void MovementSystem::commit(objects::ObjectStore& store) const {
    for (const Unit& u : units_) {
        if (u.d.no_locomotor) continue;  // s78n t20 batch 1: the host's object keeps its own transform
        const objects::ObjectHandle h = store.find(u.d.id);
        if (!store.alive(h)) continue;
        store.set_position(h, alamo::Vec3{u.m.pos.x, u.m.pos.y, u.z});
        // The store facing is a unit direction vector (map spawn, Lua, combat, anim and render all read it so);
        // ground units and ships keep a level heading (the yaw, no pitch).
        const V2 d = dir_from_deg(u.m.yaw);
        store.set_facing(h, alamo::Vec3{d.x, d.y, 0.0f});
    }
}

}  // namespace alamo::tactical::movement
