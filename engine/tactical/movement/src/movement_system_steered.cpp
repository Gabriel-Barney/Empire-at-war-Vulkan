// Steered flight (MovementSystem::Flight::Steered), [port] MovementConfig::space_steering: 2D static / threat navgrid routes and
// parallel, turn-clamped ORCA / RVO avoidance.
#include "movement_system_internal.hpp"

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

// The ships as the tick finds them, in a uniform grid.
struct MovementSystem::SteerField {
    std::vector<SteerShip> ships;
    float max_radius = 0.0f;
    V2 origin;
    float inv_cell = 0.0f;
    int32_t nx = 1, ny = 1;
    std::vector<uint32_t> start, items;  // cell -> items[start[cell] .. start[cell + 1])

    explicit SteerField(std::vector<SteerShip> found);
    int32_t column(float x) const { return std::clamp(static_cast<int32_t>(std::floor((x - origin.x) * inv_cell)), 0, nx - 1); }
    int32_t row(float y) const { return std::clamp(static_cast<int32_t>(std::floor((y - origin.y) * inv_cell)), 0, ny - 1); }
    size_t cell(V2 p) const { return static_cast<size_t>(row(p.y)) * static_cast<size_t>(nx) + static_cast<size_t>(column(p.x)); }
};

MovementSystem::SteerField::SteerField(std::vector<SteerShip> found) : ships(std::move(found)) {
    if (ships.empty()) return;
    V2 mx = origin = ships.front().pos;
    for (const SteerShip& s : ships) {
        origin = {std::min(origin.x, s.pos.x), std::min(origin.y, s.pos.y)};
        mx = {std::max(mx.x, s.pos.x), std::max(mx.y, s.pos.y)};
        max_radius = std::max(max_radius, s.radius);
    }
    constexpr int32_t kSteerGridMax = 64;  // limit: guard (spatial hash dimension cap; cells widen when map extent exceeds 64 * 256)
    const float extent = std::max(mx.x - origin.x, mx.y - origin.y);
    inv_cell = 1.0f / std::max(256.0f, extent / static_cast<float>(kSteerGridMax));
    nx = std::clamp(static_cast<int32_t>((mx.x - origin.x) * inv_cell) + 1, 1, kSteerGridMax + 1);
    ny = std::clamp(static_cast<int32_t>((mx.y - origin.y) * inv_cell) + 1, 1, kSteerGridMax + 1);
    const size_t cells = static_cast<size_t>(nx) * static_cast<size_t>(ny);
    start.assign(cells + 1, 0);
    items.assign(ships.size(), 0);
    for (const SteerShip& s : ships) ++start[cell(s.pos) + 1];
    for (size_t c = 0; c < cells; ++c) start[c + 1] += start[c];
    std::vector<uint32_t> at(start.begin(), start.end() - 1);
    for (uint32_t si = 0; si < ships.size(); ++si) items[at[cell(ships[si].pos)]++] = si;
}

void MovementSystem::plan_steered_routes(const std::vector<uint32_t>& due, uint32_t frame, const ParallelFor& pf) {
    std::vector<SpacePath> out(due.size());
    pf(static_cast<uint32_t>(due.size()), 4, [&](uint32_t b, uint32_t e) {
        for (uint32_t r = b; r < e; ++r) {
            const Unit& u = units_[due[r]];
            const ThreatFn threat = owner_threat(u);
            plan_space_steering_route(space_, cfg_.constants, space_request(u, frame, threat), thread_space_scratch(), out[r]);
        }
    });
    for (size_t r = 0; r < due.size(); ++r) {
        Unit& u = units_[due[r]];
        if (!take_space_path(u, out[r], frame)) continue;
        u.make_for(u.wps.size() > 1 ? 1u : 0u);
        // A queued approach can begin after the previous leg reported arrival.
        if (cfg_.space_demo) {
            u.has_goal = true;
            u.arrived = false;
        }
        track_steered(u, frame);
    }
}

void MovementSystem::track_steered(const Unit& u, uint32_t frame) {
    if (u.d.special_submit) return;
    space_.set_track_point(u.d.id, u.d.space_layer, path_hull(u), frame, SpaceWaypoint{u.m.pos, u.m.yaw, u.m.speed, 0.0f});
}

// The velocity nearest to `v_pref` that keeps ship `i` clear of the obstacles and ships around it.
V2 MovementSystem::steer_clear(uint32_t i, V2 v_pref, float max_spd, const SteerField& field,
                               std::vector<SpaceOccupancy::StaticObs>& sobs) const {
    const MovementConstants& k = cfg_.constants;
    const Unit& u = units_[i];
    const V2 self_vel = dir_from_deg(u.m.yaw) * u.m.speed;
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
    const float look_r = u.d.radius + field.max_radius + max_spd * kTauShip + 40.0f;
    const int32_t cx0 = field.column(u.m.pos.x - look_r), cx1 = field.column(u.m.pos.x + look_r);
    const int32_t cy0 = field.row(u.m.pos.y - look_r), cy1 = field.row(u.m.pos.y + look_r);
    struct CandN {
        float d2;
        uint32_t si;
    };
    std::array<CandN, 12> best_n{};
    uint32_t nb = 0;
    for (int32_t cy = cy0; cy <= cy1; ++cy) {
        const size_t row = static_cast<size_t>(cy) * static_cast<size_t>(field.nx);
        for (int32_t cx = cx0; cx <= cx1; ++cx) {
            const size_t c = row + static_cast<size_t>(cx);
            for (uint32_t gi = field.start[c]; gi < field.start[c + 1]; ++gi) {
                const uint32_t si = field.items[gi];
                const SteerShip& o = field.ships[si];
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
        const SteerShip& o = field.ships[best_n[ni].si];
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
        !field.ships[best_n[0].si].moving && !field.ships[best_n[1].si].moving &&
        length_sq(v_orca) < 0.25f * length_sq(v_pref)) {
        const V2 side{v_pref.y, -v_pref.x};
        for (const V2 preferred : {side, side * -1.0f}) {
            V2 candidate{};
            if (orca_lp2(lines.data(), line_count, max_spd, preferred, false, candidate) == line_count &&
                length_sq(candidate) > length_sq(v_orca)) v_orca = candidate;
        }
    }
    return v_orca;
}

MovementSystem::FlightStep MovementSystem::steer_ship(uint32_t i, float pace, const SteerField& field,
                                                      std::vector<SpaceOccupancy::StaticObs>& sobs) const {
    const Unit& u = units_[i];
    const uint32_t wpn = static_cast<uint32_t>(u.wps.size());
    if (wpn == 0) return {{u.m.pos, u.m.yaw, 0.0f, true}, 0};
    uint32_t wp = std::min(u.m.next, wpn - 1);
    const float wp_reach = std::max(u.d.radius * 1.5f, 80.0f);
    while (wp + 1 < wpn && length_sq(u.wps[wp].pos - u.m.pos) <= wp_reach * wp_reach) ++wp;
    // #1481: u.lp.max_speed already includes u.speed_factor (movement_system.cpp); avoid double-applying.
    const float base_spd = cruise_speed(u, u.lp.max_speed);
    const float max_spd = std::max(0.0f, base_spd * pace);
    const V2 to_tgt = u.wps[wp].pos - u.m.pos;
    const float dist = length(to_tgt);
    const bool final_leg = wp + 1 >= wpn;
    if (final_leg && dist <= std::max(max_spd * 1.5f, 15.0f)) return {{u.wps[wp].pos, u.m.yaw, 0.0f, true}, wp};
    const float accel = u.lp.accel > 0.0f ? u.lp.accel : max_spd;
    const float decel = u.lp.decel > 0.0f ? u.lp.decel : (base_spd > 0.0f ? base_spd : 1.0f);
    if (!(max_spd > 0.0f)) {
        // #1481: smoothly decelerate instead of snapping speed to 0 on cohesion-pace pause.
        const float ns = std::max(0.0f, u.m.speed - decel);
        return {{u.m.pos + dir_from_deg(u.m.yaw) * ns, u.m.yaw, ns, false}, wp};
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
    const V2 v_orca = steer_clear(i, v_pref, max_spd, field, sobs);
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
    return {{new_pos, new_yaw, new_spd, false}, wp};
}

void MovementSystem::steer_ships(std::vector<FlightStep>& next, uint32_t frame, const ParallelFor& pf) {
    std::vector<SteerShip> ships;
    ships.reserve(units_.size());
    for (uint32_t i = 0; i < units_.size(); ++i) {
        const Unit& u = units_[i];
        if (is_fighter(u) || u.d.no_locomotor) continue;
        const V2 vel = u.following ? dir_from_deg(u.m.yaw) * u.m.speed : V2{};
        ships.push_back(SteerShip{u.m.pos, vel, u.d.radius, u.d.space_layer, i, u.following});
    }
    const SteerField field(std::move(ships));
    std::vector<float> advance;
    cohesion_pace(advance);
    pf(static_cast<uint32_t>(units_.size()), 32, [&](uint32_t b, uint32_t e) {
        std::vector<SpaceOccupancy::StaticObs> sobs;
        for (uint32_t i = b; i < e; ++i) {
            const Unit& u = units_[i];
            if (is_fighter(u) || u.d.no_locomotor || !u.following) continue;
            next[i] = steer_ship(i, advance.empty() ? 1.0f : advance[i], field, sobs);
        }
    });
    if (cfg_.space_demo) separate_demo_ships(next, field, frame);
}

// [port] #1605: the hulls of a scripted menu battle do not overlap; a parked ship is moved at once.
void MovementSystem::separate_demo_ships(std::vector<FlightStep>& next, const SteerField& field, uint32_t frame) {
    std::vector<DemoHull> hulls;
    for (const SteerShip& ship : field.ships) {
        const Unit& u = units_[ship.unit_idx];
        const float width = u.d.type_hx, length = u.d.type_hy;
        if (!(width > 0 && length > 0 && u.d.max_speed > 0)) continue;
        const SpacePose& step = next[ship.unit_idx].pose;
        const V2 center = u.following ? step.pos : u.m.pos;
        const float yaw = u.following ? step.heading : u.turning ? space_turn_pose(u, frame).heading : u.m.yaw;
        // Leave room for the interpolated turn between ticks and small residuals in a crowd.
        constexpr float clearance = 1.025f;
        hulls.push_back({foot_rect(center, yaw, length * clearance, width * clearance),
                         1.0f / (length + width), ship.unit_idx});
    }
    separate_demo_hulls(hulls);
    for (const DemoHull& h : hulls) {
        Unit& u = units_[h.index];
        if (u.following) {
            next[h.index].pose.pos = h.box.c;
        } else if (length_sq(u.m.pos - h.box.c) > 0.0f) {
            u.m.pos = h.box.c;
            park_space(u, frame);
        }
    }
}

}  // namespace alamo::tactical::movement
