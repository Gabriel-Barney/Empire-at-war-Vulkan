#include "movement_system_internal.hpp"

namespace alamo::tactical::movement {

// ---------------------------------------------------------------- [port] #157 fleet cohesion pace
// [port: Gabriel 2026-12-04] A tight order's capped ships (Unit::cohesion_group) share one cruise speed, but each plays
// its own path: a ship slowed by a speed factor (an ability, disabled engines) or swinging a wide turn with a slow turn
// rate falls behind its slot. Every frame each member's progress is how much nearer its goal it is than at its path's
// start (1 - distance left / straight distance; 0 while waiting to start, and below 0 while a turn carries it away),
// and its group's progress is the least of them. A member more than kCohesionLeadFrames of cruise ahead of that
// progress plays slower, down to a hold at twice that lead; it never plays faster than its speed factor. A member with
// speed factor 0 (immobilised) does not hold the group, and an arrived or stopped member leaves it. `advance` stays
// empty when no unit is in a group, so loose play is unchanged.
void MovementSystem::cohesion_pace(std::vector<float>& advance) const {
    constexpr float kCohesionLeadFrames = 15.0f;
    auto span = [](const Unit& u) { return u.wps.empty() ? 0.0f : distance(u.wps.front().pos, u.wps.back().pos); };
    auto progress = [&](const Unit& u) {
        if (!u.following) return 0.0f;  // waiting for its plan or its start frame
        const float d = span(u);
        return d > 1.0f ? 1.0f - distance(u.m.pos, u.wps.back().pos) / d : 1.0f;
    };
    std::vector<std::pair<uint32_t, float>> least;  // (group, least progress), first-seen order
    for (const Unit& u : units_) {
        if (u.cohesion_group == 0 || is_fighter(u) || !u.has_goal || u.arrived || u.turning) continue;
        if (!(u.speed_factor > 0.0f)) continue;  // immobilised: the group goes on without it
        const float p = progress(u);
        auto it = std::find_if(least.begin(), least.end(), [&](const auto& g) { return g.first == u.cohesion_group; });
        if (it == least.end()) least.emplace_back(u.cohesion_group, p);
        else it->second = std::min(it->second, p);
    }
    if (least.empty()) return;
    // Only the extra hold belongs here. Each movement mode applies its own speed.
    advance.assign(units_.size(), 1.0f);
    for (size_t i = 0; i < units_.size(); ++i) {
        const Unit& u = units_[i];
        if (u.cohesion_group == 0 || !u.following || is_fighter(u)) continue;
        auto it = std::find_if(least.begin(), least.end(), [&](const auto& g) { return g.first == u.cohesion_group; });
        if (it == least.end()) continue;
        const float lead = kCohesionLeadFrames * std::min(u.lp.max_speed, u.cohesion_speed);
        if (!(lead > 0.0f)) continue;
        const float ahead = (progress(u) - it->second) * span(u);  // world units ahead of the group's progress
        advance[i] = std::clamp(2.0f - ahead / lead, 0.0f, 1.0f);
    }
}

// ---------------------------------------------------------------- S10-int: speed factor
bool MovementSystem::set_speed_factor(ObjectId id, float factor) {
    Unit* u = unit_ptr(id);
    if (!u) return false;
    if (!(factor >= 0.0f)) factor = 0.0f;  // NaN / negative -> stopped
    if (u->speed_factor == factor) return true;
    u->speed_factor = factor;
    configure(*u);
    return true;
}

// ---------------------------------------------------------------- land arrival turn
// MOVEMENT §3.5.1 (0x61d890 -> 0x61ca90): the wanted orientation on the last waypoint = its facing (the move's final
// facing), through Movement_Directions_Count: 1 -> that yaw; <= 0 -> the current yaw; N -> of the N yaws spaced 360 / N
// from the wanted one, the closest to the current yaw (first on ties).
float MovementSystem::land_wanted_yaw(const Unit& u) const {
    const int32_t n = u.d.movement_directions;
    if (n <= 0) return u.m.yaw;
    const float want = wrap_deg(u.final_facing);
    if (n == 1) return want;
    float best = want, best_d = 1.0e30f;
    for (int32_t k = 0; k < n; ++k) {
        const float y = wrap_deg(want + 360.0f * static_cast<float>(k) / static_cast<float>(n));
        const float dlt = std::fabs(wrap_deg(y - u.m.yaw));
        if (dlt < best_d) {
            best_d = dlt;
            best = y;
        }
    }
    return best;
}

// State 0x15 on the last waypoint: a move with a final facing turns when the yaw is more than the threshold off (state
// 0xf / 0x10), else it keeps its arrival yaw. [port] Walk locomotor (LocomotorKind::Default) only. The threshold is 10
// degrees, or R when R <= 10 and the current waypoint's cap is 0 (cap_zero reads the path's fractions; the
// waypoint behind an arrived unit is the last, (1, 1), so an order arrival uses 10). A move without a final facing ends on the arrival heading (0x61d570's 1e18 triple:
// no turn). The turn itself starts on the next tick (arrival_turn_frame).
void MovementSystem::land_arrival_turn(Unit& u) const {
    arrival_reset(u);
    if (u.final_facing == kNoFacing || is_air(u)) return;
    if (u.d.team_container) {
        // s78n t23 step 0 (t21 review item 3, FIGHTER_FLYING §7.7 item 6): a squad container that arrives outside its own
        // 0x15 (an early-arrival cut, a popped record past its end) runs the same final-facing test: the turn in place
        // (team_walk, after any braking coast)
        if (std::fabs(wrap_deg(land_wanted_yaw(u) - u.m.yaw)) > arrival_turn_threshold(u.lp.turn_rate, cap_zero(u))) u.fturn = true;
        return;
    }
    if (u.d.locomotor != LocomotorKind::Default) return;
    const float want = land_wanted_yaw(u);
    if (std::fabs(wrap_deg(want - u.m.yaw)) <= arrival_turn_threshold(u.lp.turn_rate, cap_zero(u))) return;
    u.turning = true;
    u.turn_to = want;
    u.aturn = LocoState::WalkStartTurn;
}

// bkm3 review (MOVEMENT §3.5.1 item 1 / step 4): an early arrival (the cut 0x684100, the MvM early pop) that starts the
// arrival turn turns from rest - retail coasts in End Move to 0x15 first, whose entry zeroes the speed (+0xec), so 0x10
// runs at Stopped_Rate_Of_Turn; the port starts the turn at once, so the speed is zeroed here as the popped arrival does.
void MovementSystem::arrival_turn_rest(Unit& u) {
    if (u.aturn != LocoState::None && !u.d.team_container) u.m.speed = 0.0f;
}

void MovementSystem::arrival_reset(Unit& u) {
    if (u.aturn != LocoState::None) u.aturn_end_pending = true;  // a running turn dropped: reported next tick
    u.turning = false;
    u.aturn = LocoState::None;
    u.aturn_start = false;  // s78n t26.2
    u.aturn_rate = 0.0f;
    u.tclip = kAnimNone;
    u.tplay_set = false;
}

// s78n t26.2 (MOVEMENT §3.5.2 A): the start turn's wanted yaw - the direction to the current waypoint of the top path the
// walk would take this frame (the collision-owned record, else the order path; a formation member's order path with its
// jiggle, as walk_step aims).
bool MovementSystem::start_turn_want(const Unit& u, uint32_t frame, const WalkExtras& x, float& want) const {
    if (u.deploy != LocoState::None && !deploy_walks(u)) return false;
    std::span<const V2> path;
    uint32_t next = 0;
    if (u.pushed) {
        path = u.push_path;
        next = u.push_next;
    } else if (u.has_goal && !u.need_path && frame >= u.start_frame && u.m.started) {
        path = u.m.path;
        next = u.m.next;
    } else {
        return false;
    }
    V2 dir;
    if (!walk_wanted_dir(path, next, u.m.pos, &x, dir)) return false;
    want = length_sq(dir) > 0.0f ? heading_deg(dir) : u.m.yaw;
    return true;
}

bool MovementSystem::cap_zero(const Unit& u) {
    if (u.pushed) {
        const size_t i = u.push_next >= 1 ? u.push_next - 1u : 0u;
        return u.push_next >= 1 && i < u.push_frac.size() && i < u.push_path.size() && u.push_frac[i] == 0.0f;
    }
    return u.m.next >= 1 && wp_frac(u.m, u.m.next - 1) == 0.0f;
}

void MovementSystem::start_turn_mark(Unit& u, const WalkResult& r) {
    if (!r.turn) return;
    if (u.d.locomotor != LocomotorKind::Default) {
        u.m.yaw = turn_toward(u.m.yaw, r.want, u.lp.turn_rate);
        return;
    }
    u.aturn = LocoState::WalkStartTurn;
    u.aturn_start = true;
    u.aturn_rate = 0.0f;
    u.turn_to = r.want;
    u.turning = true;
}

float MovementSystem::stopped_rate(const Unit& u) const {
    return u.d.stopped_turn_rate > 0.0f ? u.d.stopped_turn_rate : u.lp.turn_rate;
}

float MovementSystem::turn_clip_speed(const Unit& u) const {
    const float s = stopped_rate(u), ras = u.d.rotation_animation_speed;
    return s > 0.0f && ras > 0.0f ? s / ras : 1.0f;
}

bool MovementSystem::turn_clip_data(const Unit& u, int32_t anim, DeployClip& c) const {
    // The clip data hook (set_deploy_clip_fn) for any anim id; no data = the model has no such clip.
    uint32_t n = 0;
    float fps = 0.0f;
    if (anim == kAnimNone || !deploy_clip_ || !deploy_clip_(u.d.id, anim, n, fps) || !(fps > 0.0f) || n == 0) return false;
    c.count = static_cast<float>(n);
    c.step = fps / 30.0f;
    return true;
}

bool MovementSystem::turn_clip_near_end(const Unit& u, uint32_t frame) const {
    // 0x39a180: the clip is within its last 2 frames (or finished). No clip / no data: done.
    DeployClip c;
    if (!turn_clip_data(u, u.tclip, c)) return true;
    const float pos = static_cast<float>(frame - u.tclip_start) * c.step * u.tclip_speed;
    return pos >= c.count - 2.0f;
}

bool MovementSystem::turn_clip_play(Unit& u, int32_t anim, float speed, float blend, uint32_t frame) const {
    DeployClip c;
    if (!turn_clip_data(u, anim, c)) return false;  // the model has no such clip: the play fails, the clip stays
    u.tclip = anim;
    u.tclip_start = frame;
    u.tclip_speed = speed;
    u.tplay = TurnClipEvent{u.d.id, anim, speed, blend, false};
    u.tplay_set = true;
    return true;
}

// s78l t02 (MOVEMENT §3.5.1 "Arrival turn, details" steps 3-6): one frame of the Walk arrival turn. Every handler
// either ends the frame or runs the next state at once (0x0F -> 0x10 -> 0x11 -> 0x12 -> 0x15 in one frame).
// [port] "the current clip" A is the clip this turn last played (kAnimNone before the first play: idle-class, not a
// turn clip); the band threshold T is 10 (ordinary path). bkm1 t08 (MOVEMENT §3.5.3 items 2 / 5): with
// UseSecondaryFacing, 0x10 also steps Y2 toward the same w at r x SecondaryTurnInPlaceROTCoefficient, and the arrival turn
// (not a start turn) is reached when Y2 lands with rate left; 0x15's re-test reads the primary yaw only.
void MovementSystem::arrival_turn_frame(Unit& u, uint32_t frame) const {
    const bool pre = u.d.has_pre_turn_anim;
    const float s = stopped_rate(u);  // 0x374310 at speed 0
    DeployClip cd;
    for (int guard = 0; guard < 8; ++guard) {
        switch (u.aturn) {
            case LocoState::WalkStartTurn: {  // 0x0F: the begin clip holds the yaw
                u.m.state = LocoState::WalkStartTurn;
                const float d = wrap_deg(u.turn_to - u.m.yaw);
                const int32_t b = d > 0.0f && d < 180.0f ? kAnimTurnLeftBegin : kAnimTurnRightBegin;
                if (pre && turn_clip_data(u, b, cd)) {
                    if (u.tclip != b) {
                        turn_clip_play(u, b, turn_clip_speed(u), -1.0f, frame);
                        return;
                    }
                    if (!turn_clip_near_end(u, frame)) return;
                }
                u.aturn_rate = 0.0f;
                u.aturn = LocoState::WalkTurning;
                break;
            }
            case LocoState::WalkTurning: {  // 0x10
                u.m.state = LocoState::WalkTurning;
                // bkm3 t03 (b0052 item 1, §3.5.1 step 4): pack +0xe8 when > 0; else Stopped_Rate_Of_Turn only at speed
                // <= 0, else R (a start turn entered moving: the stale v after an undeploy)
                const float r = u.aturn_rate > 0.0f ? u.aturn_rate : (u.m.speed > 0.0f ? u.lp.turn_rate : s);
                const float e0 = wrap_deg(u.turn_to - u.m.yaw);
                const float ae0 = std::fabs(e0);
                u.m.yaw = turn_toward(u.m.yaw, u.turn_to, r);  // 0x61e730: lands exactly when |e| <= r
                bool reached = ae0 > r ? false : r - ae0 > 0.0f;
                if (u.lp.secondary) {
                    const float r2 = r * u.d.secondary_in_place;
                    const float ae2 = std::fabs(wrap_deg(u.turn_to - u.m.yaw2));
                    u.m.yaw2 = turn_toward(u.m.yaw2, u.turn_to, r2);
                    if (!u.aturn_start) reached = ae2 > r2 ? false : r2 - ae2 > 0.0f;  // the last waypoint: Y2's leftover
                }
                const int32_t a = u.tclip;
                if (anim_turn_clip(a) && !turn_clip_near_end(u, frame)) return;  // keep the band until the clip ends
                if (reached) {
                    u.aturn = LocoState::WalkEndTurn;
                    break;
                }
                if (!pre) {  // TURNL / TURNR once, the rate stays S
                    if (!anim_turn_clip(a) && turn_clip_data(u, kAnimTurnLeft, cd)) {
                        // mcx4 t11 (0x620190 [M]): the time takes e0 wrapped into [0, 360); cap InfantryTurnBlendTime
                        const float d360 = e0 < 0.0f ? e0 + 360.0f : e0;
                        turn_clip_play(u, e0 >= 0.0f ? kAnimTurnLeft : kAnimTurnRight, 1.0f,
                                       std::min(r > 0.0f ? d360 / r * 0.03333f : 0.0f, cfg_.constants.infantry_turn_blend_time), frame);
                    }
                    return;
                }
                // 0x6204f0: the band from the error after this frame's step; its rate applies from the next frame. s78n t26.2
                // (MOVEMENT §3.5.1 item 4): T = S on a start turn whose path is kind 3 ([port] the TerrainCollision detour,
                // the only record with fractions) or whose current waypoint cap is 0, else 10
                const bool tight = u.aturn_start && ((u.pushed && !u.push_frac.empty()) || cap_zero(u));
                const TurnAnim band = arrival_turn_band(wrap_deg(u.turn_to - u.m.yaw), s, tight ? s : 10.0f, a);
                u.aturn_rate = band.rate;
                if (band.anim != kAnimNone && !anim_idle_class(band.anim)) {
                    turn_clip_play(u, band.anim, turn_clip_speed(u), -1.0f, frame);
                    return;
                }
                u.aturn = LocoState::WalkEndTurn;  // |e| < T with an idle clip: the turn ends early
                break;
            }
            case LocoState::WalkEndTurn: {  // 0x11: the end clip, then 0x12 -> 0x15
                u.m.state = LocoState::WalkEndTurn;
                const int32_t ec = pre ? arrival_turn_end_clip(u.tclip) : kAnimNone;
                if (ec != kAnimNone && turn_clip_data(u, ec, cd)) {
                    if (u.tclip != ec) {
                        turn_clip_play(u, ec, turn_clip_speed(u), -1.0f, frame);
                        return;
                    }
                    if (!turn_clip_near_end(u, frame)) return;
                }
                if (u.aturn_start) {
                    // s78n t26.2 (MOVEMENT §3.5.2 A): the start turn ends in Start Move 0x12 (then 0x13 and the move step,
                    // run by the caller in the same tick)
                    u.aturn = LocoState::None;
                    u.aturn_start = false;
                    u.aturn_rate = 0.0f;
                    u.turning = false;
                    u.m.state = LocoState::WalkStartMove;
                    return;
                }
                if (std::fabs(wrap_deg(u.turn_to - u.m.yaw)) > arrival_turn_threshold(u.lp.turn_rate, cap_zero(u))) {
                    u.aturn = LocoState::WalkStartTurn;  // [H] not reached on the paths the port builds
                    break;
                }
                // Pop (0x557b10); a non-idle clip -> the default idle (the host tests burning / +0x2b3).
                if (u.tclip != kAnimNone && !anim_idle_class(u.tclip)) {
                    u.tplay = TurnClipEvent{u.d.id, kAnimNone, 1.0f, -1.0f, true};
                    u.tplay_set = true;
                }
                u.aturn = LocoState::None;
                u.aturn_rate = 0.0f;
                u.turning = false;
                u.aturn_ended = true;
                u.m.state = LocoState::WalkStopped;
                return;
            }
            default:
                arrival_reset(u);
                return;
        }
    }
}

std::vector<MovementSystem::TurnClipEvent> MovementSystem::take_turn_clip_events() {
    std::vector<TurnClipEvent> out;
    out.swap(tevents_);
    return out;
}

// s78l t02 c (MOVEMENT §6.1 "Forced-path destination check and fallback" step 2; A1_READINGS §40.2): the free-position
// search 0x440f90 in mode 1 (full circle) around `d` with +0x5e set: rings R = 0, 1, 2.8, 5.4, ... (step 1, +0.8 per ring
// up to min(1.5 r, 10); r = the hard footprint radius, 5 when 0), at most 20 rings, n = trunc(R 2pi / r) + 1 samples (at
// least 4 after ring 0) at the unit's yaw + 2pi i / n counter-clockwise. The first sample on the map (the grid) whose cell
// passes the movement class is taken (class -1: no point test); no occupancy or path test, no draws.
bool MovementSystem::forced_spot(const Unit& u, V2 d, V2& out) const {
    if (cfg_.mode != MoveMode::Land) return false;
    constexpr float kPi = 3.1415927f;
    constexpr uint32_t kRings = 20;
    float r = foot_radius(u);
    if (!(r > 0.0f)) r = 5.0f;  // MOVEMENT §6.1 step 2: footprint radius 5 when 0 (step cap 1.5 r, n = trunc(R 2pi / r) + 1)
    const float max_step = std::min(r * 1.5f, 10.0f);
    float yaw_deg = wrap_deg(u.m.yaw);
    if (yaw_deg < 0.0f) yaw_deg += 360.0f;
    const float yaw = yaw_deg * 0.017453292f;
    const float sy = fighter_sin(yaw), cy = fighter_cos(yaw);
    float ring_r = 0.0f, step = 1.0f;
    for (uint32_t ring = 0; ring < kRings; ++ring) {
        uint32_t n = 1;
        if (r > 0.0f) n = static_cast<uint32_t>(static_cast<int64_t>(ring_r * 2.0f * kPi / r)) + 1u;
        if (ring != 0) n = std::max(4u, n);
        for (uint32_t i = 0; i < n; ++i) {
            const float th = (static_cast<float>(i) / static_cast<float>(n)) * kPi * 2.0f;
            const float st = fighter_sin(th), ct = fighter_cos(th);
            const V2 p{d.x + (ct * cy - st * sy) * ring_r, d.y + (st * cy + ct * sy) * ring_r};
            const int32_t cx = world_to_cell(p.x), cyy = world_to_cell(p.y);
            if (!grid_.in_range(cx, cyy)) continue;
            // [M] the effective cell (dynamic stamps included) where the spec reads 0x50e180's cell value; the destination
            // check in plan_land (passable_world) does the same.
            if (u.d.movement_class >= 0 && !grid_.passable_cell(cx, cyy, u.lp.mask)) continue;
            out = p;
            return true;
        }
        ring_r += step;
        step = std::min(step + 0.8f, max_step);
    }
    return false;
}

// ---------------------------------------------------------------- team locomotor
bool MovementSystem::set_team(ObjectId id, ObjectId team, float container_factor, float container_max_speed) {
    Unit* u = unit_ptr(id);
    if (!u) return false;
    if (!(container_factor >= 0.0f)) container_factor = 0.0f;  // NaN / negative -> stopped
    u->team = team < 0 ? -1 : team;
    u->team_factor = u->team < 0 ? 1.0f : container_factor;
    u->team_max = u->team < 0 || !(container_max_speed >= 0.0f) ? -1.0f : container_max_speed;  // s78l t01
    return true;
}

float MovementSystem::team_base_speed(const Unit& u) const {
    // 0x4049e0: the members' raw Max_Speed (+0x37c), not their own speed overrides or factors; x the mode multiplier as
    // configure() applies it, so a team of one type with factor-1 members gets exactly their lp.max_speed. the
    // container's own Max_Speed (set_team) caps it: min(b, team_max x mult).
    const float mult = mode_mult();
    const float b = std::max(u.d.max_speed, 0.0f) * mult;
    return u.team_max >= 0.0f ? std::min(b, u.team_max * mult) : b;
}

void MovementSystem::team_caps() {
    // MOVEMENT §3.4 (0x370f00 / 0x376990, s78l t01 "Team cap, exact"): a team container's effective max speed =
    // min(container Max_Speed, min over its members of their raw Max_Speed (0x4049e0)) x the mode multiplier x the
    // container's own factors (here: set_team's container factor). Sorted (team, minimum) pairs built serially in units_
    // order (no hashed container); a min is order-independent anyway.
    std::vector<std::pair<ObjectId, float>> mins;
    for (const Unit& u : units_) {
        // a squad container (set_team on itself) takes its members' minimum; it is not one of them.
        if (u.team < 0 || u.d.team_container) continue;
        const float b = team_base_speed(u);  // the container's own Max_Speed included
        auto it = std::lower_bound(mins.begin(), mins.end(), u.team,
                                   [](const std::pair<ObjectId, float>& e, ObjectId t) { return e.first < t; });
        if (it == mins.end() || it->first != u.team) mins.insert(it, {u.team, b});
        else it->second = std::min(it->second, b);
    }
    for (Unit& u : units_) {
        u.team_cap = kInf;
        if (u.team < 0 || jet_alternates(u)) continue;  // 0x371060: the airborne jetpack chain has no team cap
        const auto it = std::lower_bound(mins.begin(), mins.end(), u.team,
                                         [](const std::pair<ObjectId, float>& e, ObjectId t) { return e.first < t; });
        if (it != mins.end() && it->first == u.team) u.team_cap = it->second * u.team_factor;
    }
}

float MovementSystem::speed_factor(ObjectId id) const {
    const Unit* u = unit_ptr(id);
    return u ? u->speed_factor : 1.0f;
}

bool MovementSystem::set_speed_override(ObjectId id, float speed) {
    Unit* u = unit_ptr(id);
    if (!u) return false;
    if (!(speed >= 0.0f)) speed = -1.0f;  // negative / NaN -> cleared
    if (u->speed_override == speed) return true;
    u->speed_override = speed;
    configure(*u);
    return true;
}

float MovementSystem::speed_override(ObjectId id) const {
    const Unit* u = unit_ptr(id);
    return u ? u->speed_override : -1.0f;
}

}  // namespace alamo::tactical::movement
