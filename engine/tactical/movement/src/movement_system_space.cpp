#include "movement_system_internal.hpp"
#include "alamo/core/profile.hpp"

namespace alamo::tactical::movement {

namespace {
// ---- 2D ORCA / RVO linear program (van den Berg et al., 2011; pure IEEE float, deterministic, stack-only) ----------
struct OrcaLine {
    V2 point;
    V2 dir;  // unit direction; feasible half-plane is to the left: cross(dir, v - point) >= 0
};

constexpr float kOrcaEps = 1.0e-5f;

bool orca_lp1(const OrcaLine* lines, uint32_t line_no, float radius, V2 opt_vel, bool dir_opt, V2& result) {
    const OrcaLine& ln = lines[line_no];
    const float dot_p = dot(ln.point, ln.dir);
    const float disc = dot_p * dot_p + radius * radius - length_sq(ln.point);
    if (disc < 0.0f) return false;
    const float sqrt_d = std::sqrt(disc);
    float t_left = -dot_p - sqrt_d;
    float t_right = -dot_p + sqrt_d;
    for (uint32_t i = 0; i < line_no; ++i) {
        const float denom = cross(ln.dir, lines[i].dir);
        const float numer = cross(lines[i].dir, ln.point - lines[i].point);
        if (std::fabs(denom) <= kOrcaEps) {
            if (numer < 0.0f) return false;
            continue;
        }
        const float t = numer / denom;
        if (denom >= 0.0f) t_right = std::min(t_right, t);
        else t_left = std::max(t_left, t);
        if (t_left > t_right) return false;
    }
    if (dir_opt) {
        result = ln.point + ln.dir * (dot(opt_vel, ln.dir) > 0.0f ? t_right : t_left);
    } else {
        const float t = dot(ln.dir, opt_vel - ln.point);
        result = ln.point + ln.dir * std::clamp(t, t_left, t_right);
    }
    return true;
}

uint32_t orca_lp2(const OrcaLine* lines, uint32_t count, float radius, V2 opt_vel, bool dir_opt, V2& result) {
    if (dir_opt) {
        result = opt_vel * radius;
    } else if (length_sq(opt_vel) > radius * radius) {
        const float len = length(opt_vel);
        result = len > 0.0f ? opt_vel * (radius / len) : V2{};
    } else {
        result = opt_vel;
    }
    for (uint32_t i = 0; i < count; ++i) {
        if (cross(lines[i].dir, lines[i].point - result) > 0.0f) {
            const V2 prev = result;
            if (!orca_lp1(lines, i, radius, opt_vel, dir_opt, result)) {
                result = prev;
                return i;
            }
        }
    }
    return count;
}

void orca_lp3(const OrcaLine* lines, uint32_t count, uint32_t num_obst, uint32_t begin_line, float radius, V2& result) {
    float distance_pen = 0.0f;
    std::array<OrcaLine, 32> proj{};
    for (uint32_t i = begin_line; i < count; ++i) {
        if (cross(lines[i].dir, lines[i].point - result) > distance_pen) {
            uint32_t pn = std::min(num_obst, static_cast<uint32_t>(proj.size()));
            for (uint32_t k = 0; k < pn; ++k) proj[k] = lines[k];
            for (uint32_t j = num_obst; j < i && pn < proj.size(); ++j) {
                OrcaLine line;
                const float det = cross(lines[i].dir, lines[j].dir);
                if (std::fabs(det) <= kOrcaEps) {
                    if (dot(lines[i].dir, lines[j].dir) > 0.0f) continue;
                    line.point = (lines[i].point + lines[j].point) * 0.5f;
                } else {
                    line.point = lines[i].point + lines[i].dir * (cross(lines[j].dir, lines[i].point - lines[j].point) / det);
                }
                const V2 d = lines[j].dir - lines[i].dir;
                const float dl = length(d);
                if (!(dl > kOrcaEps)) continue;
                line.dir = d * (1.0f / dl);
                proj[pn++] = line;
            }
            const V2 prev = result;
            const V2 opt_dir{-lines[i].dir.y, lines[i].dir.x};
            if (orca_lp2(proj.data(), pn, radius, opt_dir, true, result) < pn) result = prev;
            distance_pen = cross(lines[i].dir, lines[i].point - result);
        }
    }
}

bool make_orca_line(V2 rel_pos, V2 rel_vel, float comb_r, float tau, float weight, V2 self_vel, OrcaLine& out) {
    const float dist_sq = length_sq(rel_pos);
    const float comb_r_sq = comb_r * comb_r;
    V2 u_vec{};
    V2 dir{};
    if (dist_sq > comb_r_sq) {
        const float inv_tau = 1.0f / tau;
        const V2 w = rel_vel - rel_pos * inv_tau;
        const float w_len_sq = length_sq(w);
        const float dot_p = dot(w, rel_pos);
        if (dot_p < 0.0f && dot_p * dot_p > comb_r_sq * w_len_sq) {
            const float w_len = std::sqrt(w_len_sq);
            if (!(w_len > kOrcaEps)) return false;
            const V2 unit_w = w * (1.0f / w_len);
            dir = {unit_w.y, -unit_w.x};
            u_vec = unit_w * (comb_r * inv_tau - w_len);
        } else {
            const float leg = std::sqrt(dist_sq - comb_r_sq);
            if (cross(rel_pos, w) > 0.0f) {
                dir = V2{rel_pos.x * leg - rel_pos.y * comb_r, rel_pos.x * comb_r + rel_pos.y * leg} * (1.0f / dist_sq);
            } else {
                dir = V2{rel_pos.x * leg + rel_pos.y * comb_r, -rel_pos.x * comb_r + rel_pos.y * leg} * (-1.0f / dist_sq);
            }
            const float dot_p2 = dot(rel_vel, dir);
            u_vec = dir * dot_p2 - rel_vel;
        }
    } else {
        // Overlapping: resolve smoothly over 10 frames.
        const float inv_t = 0.1f;
        const V2 w = rel_vel - rel_pos * inv_t;
        const float w_len = length(w);
        if (w_len > kOrcaEps) {
            const V2 unit_w = w * (1.0f / w_len);
            dir = {unit_w.y, -unit_w.x};
            u_vec = unit_w * (comb_r * inv_t - w_len);
        } else {
            // Degenerate exact overlap: deterministic nudge along +X.
            dir = {0.0f, -1.0f};
            u_vec = {comb_r * inv_t, 0.0f};
        }
    }
    out.dir = dir;
    out.point = self_vel + u_vec * weight;
    return true;
}

// [port] #1605: ORCA assumes the chosen velocity can be applied immediately. A slow-turning
// capital ship can still cross a neighbour after the turn clamp. Resolve residual contacts on
// the four separating axes of the oriented hulls, keeping each ship's heading and order.
struct DemoHull {
    FootRect box;
    float weight;
    uint32_t index;
};

void separate_demo_hulls(std::vector<DemoHull>& hulls) {
    // Stable unit order, with another pass when a correction displaces a third ship.
    for (int pass = 0; pass < 64; ++pass) {
        bool moved = false;
        for (size_t i = 0; i < hulls.size(); ++i) {
            auto& a = hulls[i];
            for (size_t j = 0; j < i; ++j) {
                auto& b = hulls[j];
                const V2 d = b.box.c - a.box.c;
                const float reach = a.box.hx + a.box.hy + b.box.hx + b.box.hy;
                if (length_sq(d) >= reach * reach) continue;
                float depth = reach;
                V2 normal{};
                for (V2 axis : {a.box.a, perp_left(a.box.a), b.box.a, perp_left(b.box.a)}) {
                    const float along = dot(d, axis);
                    const float penetration = foot_extent(a.box, axis) + foot_extent(b.box, axis) - std::fabs(along);
                    if (penetration < depth) {
                        depth = penetration;
                        normal = along < 0.0f ? axis * -1.0f : axis;
                    }
                    if (depth <= 0.0f) break;
                }
                if (depth <= 0.0f) continue;
                const V2 shift = normal * ((depth + 0.01f) / (a.weight + b.weight));
                a.box.c = a.box.c - shift * a.weight;
                b.box.c = b.box.c + shift * b.weight;
                moved = true;
            }
        }
        if (!moved) break;
    }
}

struct SteerShip {
    V2 pos;
    V2 vel;
    float radius = 0.0f;
    uint32_t layer = 0;
    uint32_t unit_idx = 0;
    bool moving = false;
};
}  // namespace

// 0x5cfba0: a ship that already is in a field, or is sent into one, flies through its kind; one that asteroids do not hurt
// always flies through asteroid fields. Fighters do not pass that function.
uint32_t MovementSystem::space_avoid_mask(const Unit& u, V2 goal) const {
    if (is_fighter(u)) return kSpaceDefaultMask;
    uint32_t mask = ~(space_.query_static(u.m.pos, u.m.pos, 0.0f) | space_.query_static(goal, goal, 0.0f));
    if (!eng_->takes_asteroid_damage(u.d.id)) mask &= ~static_cast<uint32_t>(kSpaceAsteroid);
    return (mask | kSpaceMoving | kSpaceStatic | kSpaceImpassableAsteroid) & kSpaceDefaultMask;
}

void MovementSystem::tick_space(uint32_t frame, const ParallelFor& pf) {
    const MovementConstants& k = cfg_.constants;
    // #1653: SimpleSpace banks against the signed change in heading (0x624c10).
    // The stopped state 0x16 levels at the full roll rate (0x626420).
    const auto bank = [](Unit& u, float next_yaw) {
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
    };
    const auto finish_flight = [&](Unit& u) {
        u.following = false;
        u.m.speed = 0.0f;
        if (u.need_path) return park_space(u, frame);  // a new order waits for its path: the old one's end is no arrival
        if (u.facing != kNoFacing && std::fabs(wrap_deg(u.facing - u.m.yaw)) > 0.01f && u.lp.turn_rate > 0.0f) {
            u.turning = true;
            u.turn_from = u.m.yaw;
            u.turn_to = wrap_deg(u.facing);
            u.turn_start = frame + 1;
            const float frames = std::fabs(wrap_deg(u.turn_to - u.turn_from)) / u.lp.turn_rate *
                                 slowdown_for_layer(k, u.d.space_layer);
            u.turn_frames = static_cast<uint32_t>(std::ceil(frames));
        } else {
            u.has_goal = false;
            u.arrived = true;
        }
        park_space(u, frame);
    };
    profile::Steps steps;
    // The two modes can follow each other: with the number of ships, or in a battle save loaded under other settings. A
    // steered ship has a waypoint to go for (m.next), a planned one has none.
    uint32_t ships_here = 0;
    bool steered = false;
    for (const Unit& u : units_) {
        ships_here += !is_fighter(u) && !u.d.no_locomotor;
        steered |= u.following && !is_fighter(u) && u.m.next != 0;
    }
    const uint32_t from = cfg_.space_steering_ships;
    const bool steering = cfg_.space_steering && ships_here >= (steered ? from - from / 4 : from);
    for (Unit& u : units_) {
        if (!u.following || is_fighter(u) || steering == (u.m.next != 0)) continue;
        if (!u.need_path) u.space_plan.since = frame;
        u.need_path = true;
        u.start_frame = std::min(u.start_frame, frame);
        if (steering) continue;  // planned on this tick
        // A steered route has no times: straight on until its path is planned.
        constexpr float kCoast = 100.0f;
        const V2 ahead = u.m.pos + dir_from_deg(u.m.yaw) * (u.m.speed * kCoast);
        u.wps = {{u.m.pos, u.m.yaw, u.m.speed, 0.0f}, {ahead, u.m.yaw, u.m.speed, kCoast}};
        u.path_start = frame;
        u.path_lag = 0.0f;
        u.m.next = 0;
    }
    if (steering) {
        // [port] Space steering mode (--space-steering): 2D static/threat navgrid + parallel turn-clamped ORCA/RVO.
        std::vector<uint32_t> req;
        for (uint32_t i = 0; i < units_.size(); ++i)
            if (units_[i].need_path && frame >= units_[i].start_frame) req.push_back(i);
        space_.build_index(&pf, static_cast<float>(frame));
        ALAMO_PROFILE_STEP(steps, "mov.space.index");
        if (!req.empty()) {
            std::vector<SpacePath> out(req.size());
            pf(static_cast<uint32_t>(req.size()), 4, [&](uint32_t b, uint32_t e) {
                for (uint32_t r = b; r < e; ++r) {
                    const Unit& u = units_[req[r]];
                    ThreatFn tf = owner_threat(u);
                    SpaceRequest q;
                    q.self = u.d.id;
                    q.start = u.m.pos;
                    q.goal = u.goal;
                    q.start_heading = u.m.yaw;
                    q.speed = std::min(u.lp.max_speed, u.cohesion_speed);
                    if (u.idle_drift) q.speed = std::max(q.speed, k.space_idle_movement_speed);
                    q.turn_rate = u.lp.turn_rate;
                    q.radius = u.d.radius;
                    q.layer = u.d.space_layer;
                    q.mask = u.space_plan.avoid;
                    q.now = frame;
                    q.accel = u.lp.accel;
                    q.decel = u.lp.decel;
                    q.goal_facing = u.facing;
                    q.threat_threshold = u.threat;
                    q.space_layer_type = u.d.space_layer_type;
                    q.threat = tf ? &tf : nullptr;
                    plan_space_steering_route(space_, k, q, thread_space_scratch(), out[r]);
                }
            });
            for (size_t r = 0; r < req.size(); ++r) {
                Unit& u = units_[req[r]];
                u.need_path = false;
                ++stats_.paths_planned;
                if (!out[r].ok || out[r].wps.empty()) {
                    ++stats_.path_failures;
                    u.has_goal = false;
                    u.failed = true;
                    if (is_fighter(u)) {
                        u.fs.dest = f3_add(u.fs.b.p, u.fs.b.v);
                        u.fs.stored = u.fs.b.o;
                        if (u.sm.state == LocoState::FighterMoving) f_enter_idle(u);
                    }
                    continue;
                }
                u.wps = std::move(out[r].wps);
                // A queued approach can begin after the previous leg reported arrival.
                if (cfg_.space_demo) {
                    u.has_goal = true;
                    u.arrived = false;
                }
                u.m.next = u.wps.size() > 1 ? 1u : 0u;
                u.fs.idx = 0;
                u.path_start = frame;
                u.path_lag = 0.0f;
                u.following = true;
                if (u.d.special_submit) space_.clear_track(u.d.id);
                else space_.set_track_point(u.d.id, u.d.space_layer, u.d.radius, frame,
                                            SpaceWaypoint{u.m.pos, u.m.yaw, u.m.speed, 0.0f});
            }
            ALAMO_PROFILE_STEP(steps, "mov.space.plan");
        }
        // Snapshot non-fighter space ships into a lightweight 2D uniform grid for parallel ORCA neighbor queries.
        std::vector<SteerShip> ships;
        ships.reserve(units_.size());
        float mn_x = 0.0f, mn_y = 0.0f, mx_x = 0.0f, mx_y = 0.0f;
        float max_ship_r = 0.0f;
        for (uint32_t i = 0; i < units_.size(); ++i) {
            const Unit& u = units_[i];
            if (is_fighter(u) || u.d.no_locomotor) continue;
            const V2 vel = u.following ? dir_from_deg(u.m.yaw) * u.m.speed : V2{};
            if (ships.empty()) {
                mn_x = mx_x = u.m.pos.x;
                mn_y = mx_y = u.m.pos.y;
            } else {
                mn_x = std::min(mn_x, u.m.pos.x);
                mx_x = std::max(mx_x, u.m.pos.x);
                mn_y = std::min(mn_y, u.m.pos.y);
                mx_y = std::max(mx_y, u.m.pos.y);
            }
            max_ship_r = std::max(max_ship_r, u.d.radius);
            ships.push_back(SteerShip{u.m.pos, vel, u.d.radius, u.d.space_layer, i, u.following});
        }
        constexpr int32_t kSteerGridMax = 64;  // limit: guard (spatial hash dimension cap; cells widen when map extent exceeds 64 * 256)
        const float extent = std::max(mx_x - mn_x, mx_y - mn_y);
        const float cell_sz = std::max(256.0f, extent / static_cast<float>(kSteerGridMax));
        const float inv_cell = 1.0f / cell_sz;
        const int32_t gnx = ships.empty() ? 1 : std::clamp(static_cast<int32_t>((mx_x - mn_x) * inv_cell) + 1, 1, kSteerGridMax + 1);
        const int32_t gny = ships.empty() ? 1 : std::clamp(static_cast<int32_t>((mx_y - mn_y) * inv_cell) + 1, 1, kSteerGridMax + 1);
        const size_t gcells = static_cast<size_t>(gnx) * static_cast<size_t>(gny);
        std::vector<uint32_t> gstart(gcells + 1, 0);
        std::vector<uint32_t> gitems(ships.size(), 0);
        auto gcell_of = [&](V2 p) -> size_t {
            const int32_t cx = std::clamp(static_cast<int32_t>(std::floor((p.x - mn_x) * inv_cell)), 0, gnx - 1);
            const int32_t cy = std::clamp(static_cast<int32_t>(std::floor((p.y - mn_y) * inv_cell)), 0, gny - 1);
            return static_cast<size_t>(cy) * static_cast<size_t>(gnx) + static_cast<size_t>(cx);
        };
        for (const SteerShip& s : ships) ++gstart[gcell_of(s.pos) + 1];
        for (size_t c = 0; c < gcells; ++c) gstart[c + 1] += gstart[c];
        {
            std::vector<uint32_t> at(gstart.begin(), gstart.end() - 1);
            for (uint32_t si = 0; si < ships.size(); ++si) gitems[at[gcell_of(ships[si].pos)]++] = si;
        }
        std::vector<SpacePose> pose(units_.size());
        std::vector<uint32_t> next_wp(units_.size(), 0);
        std::vector<float> advance;
        cohesion_pace(advance);
        pf(static_cast<uint32_t>(units_.size()), 32, [&](uint32_t b, uint32_t e) {
            std::vector<SpaceOccupancy::StaticObs> sobs;
            for (uint32_t i = b; i < e; ++i) {
                const Unit& u = units_[i];
                if (is_fighter(u) || u.d.no_locomotor) continue;
                if (u.following) {
                    uint32_t wp = u.m.next;
                    const uint32_t wpn = static_cast<uint32_t>(u.wps.size());
                    if (wpn == 0) {
                        pose[i] = SpacePose{u.m.pos, u.m.yaw, 0.0f, true};
                        continue;
                    }
                    if (wp >= wpn) wp = wpn - 1;
                    const float wp_reach = std::max(u.d.radius * 1.5f, 80.0f);
                    const float wp_reach_sq = wp_reach * wp_reach;
                    while (wp + 1 < wpn && length_sq(u.wps[wp].pos - u.m.pos) <= wp_reach_sq) ++wp;
                    next_wp[i] = wp;
                    float base_spd = std::min(u.lp.max_speed, u.cohesion_speed);
                    if (u.idle_drift) base_spd = std::max(base_spd, k.space_idle_movement_speed);
                    // #1481: u.lp.max_speed already includes u.speed_factor (movement_system.cpp); avoid double-applying.
                    const float pace = advance.empty() ? 1.0f : advance[i];
                    const float max_spd = std::max(0.0f, base_spd * pace);
                    const V2 to_tgt = u.wps[wp].pos - u.m.pos;
                    const float dist = length(to_tgt);
                    const bool final_leg = wp + 1 >= wpn;
                    const float arrive_r = std::max(max_spd * 1.5f, 15.0f);
                    if (final_leg && dist <= arrive_r) {
                        pose[i] = SpacePose{u.wps[wp].pos, u.m.yaw, 0.0f, true};
                        continue;
                    }
                    const float accel = u.lp.accel > 0.0f ? u.lp.accel : max_spd;
                    const float decel = u.lp.decel > 0.0f ? u.lp.decel : (base_spd > 0.0f ? base_spd : 1.0f);
                    if (!(max_spd > 0.0f)) {
                        // #1481: smoothly decelerate instead of snapping speed to 0 on cohesion-pace pause.
                        const float ns = std::max(0.0f, u.m.speed - decel);
                        pose[i] = SpacePose{u.m.pos + dir_from_deg(u.m.yaw) * ns, u.m.yaw, ns, false};
                        continue;
                    }
                    const V2 forward = dir_from_deg(u.m.yaw);
                    float des_spd = max_spd;
                    if (final_leg) {
                        const float v_brake = std::sqrt(2.0f * decel * dist);
                        des_spd = std::min(max_spd, std::max(v_brake, max_spd * 0.25f));
                        // [port: Gabriel] docs/DECISIONS.md "Space attack turns" (#1836).
                        // Even the alignment speed floor can keep a slow-turning ship orbiting.
                        // Before avoidance, cap speed at turn rate times the radius of the circle
                        // tangent to our heading through the goal (distance squared / twice the lateral offset).
                        const float lateral = std::fabs(cross(forward, to_tgt));
                        if (u.lp.turn_rate > 0.0f && lateral > 0.0f)
                            des_spd = std::min(des_spd, u.lp.turn_rate * kDegToRad * dist * dist / (2.0f * lateral));
                    }
                    const V2 v_pref = dist > 1.0e-4f ? to_tgt * (des_spd / dist) : V2{};
                    const V2 self_vel = forward * u.m.speed;
                    constexpr float kTauShip = 45.0f;
                    constexpr float kTauObs = 30.0f;
                    std::array<OrcaLine, 24> lines{};
                    uint32_t line_count = 0;
                    // 1. Static obstacles (asteroids / stations) as immovable ORCA half-planes.
                    const float obs_look = u.d.radius + max_spd * kTauObs + k.space_static_obstacle_avoidance_bonus_distance;
                    space_.query_static_near(u.m.pos, obs_look, u.d.id, u.space_plan.avoid & space_avoid_mask(u, u.goal), sobs);
                    if (sobs.size() > 1) {
                        std::sort(sobs.begin(), sobs.end(), [&](const SpaceOccupancy::StaticObs& a, const SpaceOccupancy::StaticObs& bb) {
                            const float da = length_sq(a.c - u.m.pos), db = length_sq(bb.c - u.m.pos);
                            return da < db || (da == db && a.id < bb.id);
                        });
                    }
                    const uint32_t max_obs = std::min<uint32_t>(static_cast<uint32_t>(sobs.size()), 8u);
                    for (uint32_t oi = 0; oi < max_obs && line_count < lines.size(); ++oi) {
                        const auto& ob = sobs[oi];
                        const float cr = u.d.radius + ob.r + k.space_static_obstacle_avoidance_bonus_distance;
                        if (make_orca_line(ob.c - u.m.pos, self_vel, cr, kTauObs, 1.0f, self_vel, lines[line_count]))
                            ++line_count;
                    }
                    const uint32_t num_obst = line_count;
                    // 2. Same-layer neighbor ships from the 2D uniform grid.
                    const float look_r = u.d.radius + max_ship_r + max_spd * kTauShip + 40.0f;
                    const int32_t cx0 = std::clamp(static_cast<int32_t>(std::floor((u.m.pos.x - look_r - mn_x) * inv_cell)), 0, gnx - 1);
                    const int32_t cx1 = std::clamp(static_cast<int32_t>(std::floor((u.m.pos.x + look_r - mn_x) * inv_cell)), 0, gnx - 1);
                    const int32_t cy0 = std::clamp(static_cast<int32_t>(std::floor((u.m.pos.y - look_r - mn_y) * inv_cell)), 0, gny - 1);
                    const int32_t cy1 = std::clamp(static_cast<int32_t>(std::floor((u.m.pos.y + look_r - mn_y) * inv_cell)), 0, gny - 1);
                    struct CandN {
                        float d2;
                        uint32_t si;
                    };
                    std::array<CandN, 12> best_n{};
                    uint32_t nb = 0;
                    for (int32_t cy = cy0; cy <= cy1; ++cy) {
                        const size_t row = static_cast<size_t>(cy) * static_cast<size_t>(gnx);
                        for (int32_t cx = cx0; cx <= cx1; ++cx) {
                            const size_t c = row + static_cast<size_t>(cx);
                            for (uint32_t gi = gstart[c]; gi < gstart[c + 1]; ++gi) {
                                const uint32_t si = gitems[gi];
                                const SteerShip& o = ships[si];
                                if (o.unit_idx == i || (!cfg_.space_demo && (o.layer & u.d.space_layer) == 0)) continue;
                                const float max_d = u.d.radius + o.radius + max_spd * kTauShip + 40.0f;
                                const float d2 = length_sq(o.pos - u.m.pos);
                                if (d2 > max_d * max_d) continue;
                                if (nb < best_n.size()) {
                                    best_n[nb++] = CandN{d2, si};
                                } else {
                                    uint32_t worst = 0;
                                    for (uint32_t wi = 1; wi < nb; ++wi)
                                        if (best_n[wi].d2 > best_n[worst].d2 ||
                                            (best_n[wi].d2 == best_n[worst].d2 && best_n[wi].si > best_n[worst].si))
                                            worst = wi;
                                    if (d2 < best_n[worst].d2 || (d2 == best_n[worst].d2 && si < best_n[worst].si))
                                        best_n[worst] = CandN{d2, si};
                                }
                            }
                        }
                    }
                    std::sort(best_n.begin(), best_n.begin() + nb, [](const CandN& a, const CandN& bb) {
                        return a.d2 < bb.d2 || (a.d2 == bb.d2 && a.si < bb.si);
                    });
                    for (uint32_t ni = 0; ni < nb && line_count < lines.size(); ++ni) {
                        const SteerShip& o = ships[best_n[ni].si];
                        const float cr = (u.d.radius + o.radius) * 1.05f;
                        const float w = o.moving ? 0.5f : 1.0f;
                        if (make_orca_line(o.pos - u.m.pos, self_vel - o.vel, cr, kTauShip, w, self_vel, lines[line_count]))
                            ++line_count;
                    }
                    V2 v_orca = v_pref;
                    const uint32_t fail = orca_lp2(lines.data(), line_count, max_spd, v_pref, false, v_orca);
                    if (fail < line_count) orca_lp3(lines.data(), line_count, num_obst, fail, max_spd, v_orca);
                    // #1612: at the intersection of two parked hulls' exclusion circles
                    // the closest legal velocity to the desired one can be zero. Try
                    // tangents in both directions under the same constraints.
                    if (!cfg_.space_demo && nb >= 2 && !num_obst && fail == line_count &&
                        !ships[best_n[0].si].moving && !ships[best_n[1].si].moving &&
                        length_sq(v_orca) < 0.25f * length_sq(v_pref)) {
                        const V2 side{v_pref.y, -v_pref.x};
                        for (const V2 preferred : {side, side * -1.0f}) {
                            V2 candidate{};
                            if (orca_lp2(lines.data(), line_count, max_spd, preferred, false, candidate) == line_count &&
                                length_sq(candidate) > length_sq(v_orca)) v_orca = candidate;
                        }
                    }
                    // Non-holonomic kinematic clamp: respect turn_rate, accel, decel (stately capital ship motion).
                    float new_yaw = u.m.yaw;
                    float new_spd = 0.0f;
                    const float orca_spd = length(v_orca);
                    // A tight turn can deliberately request less than the avoidance noise threshold.
                    if (orca_spd > 1.0e-3f || (orca_spd > 0.0f && v_orca == v_pref)) {
                        const float des_yaw = heading_deg(v_orca);
                        // #1481: TurnInPlaceSlowdown* applies only to turn-in-place, not normal flight steering.
                        const float max_turn = u.lp.turn_rate > 0.0f ? u.lp.turn_rate : 360.0f;
                        new_yaw = turn_toward(u.m.yaw, des_yaw, max_turn);
                        const V2 fwd = dir_from_deg(new_yaw);
                        const float align = std::clamp(dot(fwd, v_orca * (1.0f / orca_spd)), 0.15f, 1.0f);
                        const float target_spd = std::min(max_spd, orca_spd * align);
                        if (target_spd > u.m.speed) new_spd = std::min(target_spd, u.m.speed + accel);
                        else new_spd = std::max(target_spd, u.m.speed - decel);
                    } else {
                        new_spd = std::max(0.0f, u.m.speed - decel);
                    }
                    V2 new_pos = u.m.pos + dir_from_deg(new_yaw) * new_spd;
                    if (space_.has_box()) {
                        new_pos.x = std::clamp(new_pos.x, space_.box_min().x, space_.box_max().x);
                        new_pos.y = std::clamp(new_pos.y, space_.box_min().y, space_.box_max().y);
                    }
                    pose[i] = SpacePose{new_pos, new_yaw, new_spd, false};
                } else if (u.turning) {
                    const float t = u.turn_frames > 0
                                        ? std::min(1.0f, static_cast<float>(frame - u.turn_start + 1) / static_cast<float>(u.turn_frames))
                                        : 1.0f;
                    pose[i] = SpacePose{u.m.pos, wrap_deg(u.turn_from + wrap_deg(u.turn_to - u.turn_from) * t), 0.0f, t >= 1.0f};
                }
            }
        });
        if (cfg_.space_demo) {
            std::vector<DemoHull> hulls;
            for (const SteerShip& ship : ships) {
                const Unit& u = units_[ship.unit_idx];
                const float width = u.d.type_hx, length = u.d.type_hy;
                if (!(width > 0 && length > 0 && u.d.max_speed > 0)) continue;
                const SpacePose& next = pose[ship.unit_idx];
                const V2 center = u.following ? next.pos : u.m.pos;
                const float yaw = u.following || u.turning ? next.heading : u.m.yaw;
                // Leave room for the interpolated turn between ticks and small residuals in a crowd.
                constexpr float clearance = 1.025f;
                hulls.push_back({foot_rect(center, yaw, length * clearance, width * clearance),
                                 1.0f / (length + width), ship.unit_idx});
            }
            separate_demo_hulls(hulls);
            for (const DemoHull& h : hulls) {
                Unit& u = units_[h.index];
                if (u.following) {
                    pose[h.index].pos = h.box.c;
                } else if (length_sq(u.m.pos - h.box.c) > 0.0f) {
                    u.m.pos = h.box.c;
                    park_space(u, frame);
                }
            }
        }
        for (size_t i = 0; i < units_.size(); ++i) {
            Unit& u = units_[i];
            if (is_fighter(u) || u.d.no_locomotor) continue;
            bank(u, pose[i].heading);
            if (u.following) {
                u.m.next = next_wp[i];
                u.m.pos = pose[i].pos;
                u.m.yaw = wrap_deg(pose[i].heading);
                u.m.speed = pose[i].speed;
                if (pose[i].done) {
                    finish_flight(u);
                } else if (!u.d.special_submit) {
                    space_.set_track_point(u.d.id, u.d.space_layer, u.d.radius, frame,
                                           SpaceWaypoint{u.m.pos, u.m.yaw, u.m.speed, 0.0f});
                }
            } else if (u.turning) {
                u.m.yaw = pose[i].heading;
                if (pose[i].done) {
                    u.turning = false;
                    u.has_goal = false;
                    u.arrived = true;
                    park_space(u, frame);
                }
            }
        }
        ALAMO_PROFILE_STEP(steps, "mov.space.follow");
        tick_fighters(frame, pf);  // FIGHTER_FLYING §2-§5 (serial, ascending id)
        ALAMO_PROFILE_STEP(steps, "mov.space.fighters");
        return;
    }
    // Timed paths play at the ratio of modified to normal cruise speed. A cap or
    // drift minimum can absorb all or part of a modifier, including when it expires.
    const auto cruise = [&](const Unit& u, float speed) {
        speed = std::min(speed, u.cohesion_speed);
        return u.idle_drift ? std::max(speed, k.space_idle_movement_speed) : speed;
    };
    const auto playback_rate = [&](const Unit& u) {
        const float factor = u.speed_factor;
        if (factor == 1.0f || !(factor > 0.0f) || (!u.idle_drift && !u.cohesion_group)) return factor;
        const float normal = cruise(u, u.lp.max_speed / factor);
        return normal > 0.0f ? cruise(u, u.lp.max_speed) / normal : factor;
    };
    std::vector<uint32_t> req;
    for (uint32_t i = 0; i < units_.size(); ++i)
        if (units_[i].need_path && frame >= units_[i].start_frame) req.push_back(i);
    if (!req.empty()) {
        space_.build_index(&pf, static_cast<float>(frame));  // the parallel planners' occupancy queries visit only nearby entries
        ALAMO_PROFILE_STEP(steps, "mov.space.index");
        std::vector<SpacePath> out(req.size());
        auto make_req = [&](uint32_t r, ThreatFn& tf) {
            const Unit& u = units_[req[r]];
            SpaceRequest q;
            q.self = u.d.id;
            q.start = u.m.pos;
            q.goal = u.goal;
            q.start_heading = u.m.yaw;
            q.speed = cruise(u, u.lp.max_speed);
            q.turn_rate = u.lp.turn_rate;
            if (!is_fighter(u)) {  // 0x417520: a goal too near for the ship's turning circle is flown slower
                SpeedFit fit;
                fit.pos = u.m.pos;
                fit.goal = u.goal;
                fit.yaw_deg = u.m.yaw;
                fit.speed = u.m.speed;
                fit.cruise = q.speed;
                fit.turn_rate = u.lp.turn_rate;
                fit.accel = u.lp.accel;
                fit.facing = u.facing != kNoFacing;
                q.speed = speed_fit(fit);
            }
            q.start_speed = u.m.speed;
            q.end_speed = k.should_use_space_idle_movement ? k.space_idle_movement_speed : 0.0f;
            q.radius = u.d.radius;
            q.layer = u.d.space_layer;
            q.mask = u.space_plan.avoid;
            q.now = frame;
            q.accel = u.lp.accel;      // OI tactical: speed-change operators
            q.decel = u.lp.decel;
            q.goal_facing = u.facing;  // OI tactical: facing mode (kNoFacing = none)
            tf = owner_threat(u);      // §4.2: threat mode
            q.threat_threshold = u.threat;
            q.space_layer_type = u.d.space_layer_type;
            q.threat = tf ? &tf : nullptr;
            return q;
        };
        // [port] The tick plans at most about kTickNodes nodes; what is left goes on next tick, the longest waiting ship
        // first, and a ship flies its old path until then. The unit is one try, whose node count does not depend on the worker
        // that runs it. Every tick finishes at least one try.
        constexpr uint32_t kTickNodes = 12000;
        std::vector<uint32_t> queue(req.size());
        std::iota(queue.begin(), queue.end(), 0u);
        std::stable_sort(queue.begin(), queue.end(), [&](uint32_t a, uint32_t b) {
            const Unit &ua = units_[req[a]], &ub = units_[req[b]];
            return std::pair(ua.space_plan.since, ua.start_frame) < std::pair(ub.space_plan.since, ub.start_frame);
        });
        std::vector<uint8_t> planned(req.size(), 0);
        std::vector<uint32_t> batch;
        for (uint32_t used = 0;;) {
            batch.clear();
            uint32_t bound = used;
            for (uint32_t r : queue) {
                if (planned[r]) continue;
                const uint32_t next = space_try_budget(k, units_[req[r]].space_plan.tries);
                if (bound > 0 && bound + next > kTickNodes) break;
                bound += next;
                batch.push_back(r);
            }
            if (batch.empty()) break;
            pf(static_cast<uint32_t>(batch.size()), 1, [&](uint32_t b, uint32_t e) {
                for (uint32_t x = b; x < e; ++x) {
                    const uint32_t r = batch[x];
                    ThreatFn tf;
                    const SpaceRequest q = make_req(r, tf);
                    planned[r] = plan_space_try(space_, k, q, thread_space_scratch(), units_[req[r]].space_plan.tries, out[r]);
                }
            });
            used = 0;
            for (const SpacePath& path : out) used += path.pushes;
        }
        // Retail plans one ship after another, so each sees the paths submitted before its own. The plans above ran side by
        // side: [port] a path that meets one submitted this tick is dropped, and its ship plans again on the next tick with
        // that path known. The longest waiting ship always keeps its path.
        SpaceOccupancy submitted;
        submitted.set_window(k.space_object_tracking_tree_count, k.space_object_tracking_interval);
        const auto meets = [&](const Unit& u, const std::vector<SpaceWaypoint>& wps) {
            const float base = static_cast<float>(frame);
            for (size_t w = 1; w < wps.size(); ++w)
                if (submitted.query_segment(wps[w - 1].pos, wps[w].pos, base + wps[w - 1].time, base + wps[w].time, u.d.radius,
                                            u.d.space_layer, u.d.id, false, frame) != 0)
                    return true;
            return false;
        };
        for (uint32_t r : queue) {
            if (!planned[r]) continue;
            Unit& u = units_[req[r]];
            u.space_plan.tries = {};
            if (!is_fighter(u) && out[r].ok && !u.d.special_submit) {
                if (meets(u, out[r].wps)) continue;
                submitted.set_track(u.d.id, u.d.space_layer, u.d.radius, frame, out[r].wps);
            }
            u.need_path = false;
            ++stats_.paths_planned;
            if (out[r].fallback) ++stats_.space_fallbacks;
            if (!out[r].ok || out[r].wps.empty()) {
                ++stats_.path_failures;
                u.has_goal = false;
                u.failed = true;
                if (is_fighter(u)) {  // [port] no path: idle where it is (§4.3 step 5 solo entry) instead of coasting
                    u.fs.dest = f3_add(u.fs.b.p, u.fs.b.v);
                    u.fs.stored = u.fs.b.o;
                    if (u.sm.state == LocoState::FighterMoving) f_enter_idle(u);
                }
                continue;
            }
            u.wps = std::move(out[r].wps);
            u.m.next = 0;
            u.fs.idx = 0;  // fighters: path +0x60
            u.path_start = frame;
            u.path_lag = 0.0f;  // S10-int
            u.following = true;
            // #1242: the path submit 0x53a900 drops a Use_Special_Submit_Rules object's record (0x539470)
            if (u.d.special_submit) space_.clear_track(u.d.id);
            else space_.set_track(u.d.id, u.d.space_layer, u.d.radius, frame, u.wps);
            // #1778: the planner used the current speed factor. Keep those times for occupancy,
            // but play the path at the live factor, which can change in flight. Inverse scaling
            // of waypoint speeds preserves the Hermite tangents (speed times duration).
            const float rate = playback_rate(u);
            if (!is_fighter(u) && rate > 0.0f && rate != 1.0f) {
                for (SpaceWaypoint& wp : u.wps) {
                    wp.time *= rate;
                    wp.speed /= rate;
                }
            }
        }
        ALAMO_PROFILE_STEP(steps, "mov.space.plan");
    }
    std::vector<SpacePose> pose(units_.size());
    std::vector<float> advance;  // [port] #157: empty without a tight group (every unit plays at its speed factor)
    cohesion_pace(advance);
    pf(static_cast<uint32_t>(units_.size()), 64, [&](uint32_t b, uint32_t e) {
        for (uint32_t i = b; i < e; ++i) {
            Unit& u = units_[i];
            if (is_fighter(u)) continue;  // FIGHTER_FLYING: serial pass below
            float heading = u.m.yaw;
            if (u.following) {
                // S10-int: playback time runs at the speed factor (lag += factor - 1 per frame; 0 at factor 1).
                // [port] #157: a ship of a tight group plays no further than its group's pace allows.
                const float rate = playback_rate(u) * (advance.empty() ? 1.0f : advance[i]);
                u.path_lag += rate - 1.0f;
                pose[i] = eval_space_path(u.wps, static_cast<float>(frame - u.path_start + 1) + u.path_lag);
                u.m.pos = pose[i].pos;
                heading = wrap_deg(pose[i].heading);
                u.m.speed = pose[i].speed * rate;
            } else if (u.turning) {
                const float t = u.turn_frames > 0
                                    ? std::min(1.0f, static_cast<float>(frame - u.turn_start + 1) / static_cast<float>(u.turn_frames))
                                    : 1.0f;
                heading = wrap_deg(u.turn_from + wrap_deg(u.turn_to - u.turn_from) * t);
                pose[i].done = t >= 1.0f;
            }
            if (!u.d.no_locomotor) bank(u, heading);
            u.m.yaw = heading;
        }
    });
    for (size_t i = 0; i < units_.size(); ++i) {
        Unit& u = units_[i];
        if (is_fighter(u)) continue;  // FIGHTER_FLYING: tick_fighters
        if (u.following && pose[i].done) {
            finish_flight(u);
        } else if (u.turning && pose[i].done) {
            u.turning = false;
            u.has_goal = false;
            u.arrived = true;
            park_space(u, frame);
        }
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
