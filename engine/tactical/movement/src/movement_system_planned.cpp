// Planned flight (MovementSystem::Flight::Planned): retail's space-time paths, planned within a budget per tick and played back.
#include "movement_system_internal.hpp"

namespace alamo::tactical::movement {

// Timed paths play at the ratio of modified to normal cruise speed. A cap or
// drift minimum can absorb all or part of a modifier, including when it expires.
float MovementSystem::playback_rate(const Unit& u) const {
    const float factor = u.speed_factor;
    if (factor == 1.0f || !(factor > 0.0f) || (!u.idle_drift && !u.cohesion_group)) return factor;
    const float normal = cruise_speed(u, u.lp.max_speed / factor);
    return normal > 0.0f ? cruise_speed(u, u.lp.max_speed) / normal : factor;
}

SpaceRequest MovementSystem::timed_path_request(const Unit& u, uint32_t frame, const ThreatFn& threat) const {
    const MovementConstants& k = cfg_.constants;
    SpaceRequest q = space_request(u, frame, threat);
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
    return q;
}

void MovementSystem::plan_timed_paths(const std::vector<uint32_t>& due, uint32_t frame, const ParallelFor& pf) {
    const MovementConstants& k = cfg_.constants;
    std::vector<SpacePath> out(due.size());
    // [port] The tick plans at most about kTickNodes nodes; what is left goes on next tick, the longest waiting ship
    // first, and a ship flies its old path until then. The unit is one try, whose node count does not depend on the worker
    // that runs it. Every tick finishes at least one try.
    constexpr uint32_t kTickNodes = 12000;
    std::vector<uint32_t> queue(due.size());
    std::iota(queue.begin(), queue.end(), 0u);
    std::stable_sort(queue.begin(), queue.end(), [&](uint32_t a, uint32_t b) {
        const Unit &ua = units_[due[a]], &ub = units_[due[b]];
        return std::pair(ua.space_plan.since, ua.start_frame) < std::pair(ub.space_plan.since, ub.start_frame);
    });
    std::vector<uint8_t> planned(due.size(), 0);
    std::vector<uint32_t> batch;
    for (uint32_t used = 0;;) {
        batch.clear();
        uint32_t bound = used;
        for (uint32_t r : queue) {
            if (planned[r]) continue;
            const uint32_t next = space_try_budget(k, units_[due[r]].space_plan.tries);
            if (bound > 0 && bound + next > kTickNodes) break;
            bound += next;
            batch.push_back(r);
        }
        if (batch.empty()) break;
        // 0x417520: a ship looks for a free place again before its first try. The ships that planned since its order was given
        // may end in its place or fly through it. [port] not a fighter: here each one of a squadron stands in the occupancy.
        for (uint32_t r : batch) {
            Unit& u = units_[due[r]];
            if (is_fighter(u) || u.space_plan.tries.done != 0) continue;
            u.goal = find_space_destination(space_, k, u.space_plan.asked, u.m.pos, u.d.radius, u.d.space_layer, u.d.id, frame,
                                            {}, 0.0f, {}, u.space_plan.avoid);
        }
        pf(static_cast<uint32_t>(batch.size()), 1, [&](uint32_t b, uint32_t e) {
            for (uint32_t x = b; x < e; ++x) {
                const uint32_t r = batch[x];
                Unit& u = units_[due[r]];
                const ThreatFn threat = owner_threat(u);
                planned[r] = plan_space_try(space_, k, timed_path_request(u, frame, threat), thread_space_scratch(),
                                            u.space_plan.tries, out[r]);
            }
        });
        used = 0;
        for (const SpacePath& path : out) used += path.pushes;
    }
    // Retail plans one ship after another, so each sees the paths submitted before its own. The plans above ran side by
    // side: [port] a path that meets one submitted this tick, or ends too near to one, is dropped, and its ship plans again
    // on the next tick with that path known. The longest waiting ship always keeps its path.
    SpaceOccupancy submitted;
    submitted.set_window(k.space_object_tracking_tree_count, k.space_object_tracking_interval);
    const auto meets = [&](const Unit& u, const std::vector<SpaceWaypoint>& wps) {
        const float base = static_cast<float>(frame);
        for (size_t w = 1; w < wps.size(); ++w)
            if (submitted.query_segment(wps[w - 1].pos, wps[w].pos, base + wps[w - 1].time, base + wps[w].time, path_hull(u),
                                        u.d.space_layer, u.d.id, false, frame, dir_from_deg(wps[w].heading)) != 0)
                return true;
        return !space_place_free(submitted, k, u.goal, u.d.radius, u.d.space_layer, u.d.id, frame, u.space_plan.avoid);
    };
    for (uint32_t r : queue) {
        if (!planned[r]) continue;
        Unit& u = units_[due[r]];
        u.space_plan.tries = {};
        if (!is_fighter(u) && out[r].ok && !u.d.special_submit) {
            if (meets(u, out[r].wps)) continue;
            submitted.set_track(u.d.id, u.d.space_layer, path_hull(u), frame, out[r].wps);
        }
        if (!take_space_path(u, out[r], frame)) continue;
        u.make_for(0);
        if (!u.d.special_submit) space_.set_track(u.d.id, u.d.space_layer, path_hull(u), frame, u.wps);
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
}

void MovementSystem::play_timed_paths(std::vector<FlightStep>& next, uint32_t frame, const ParallelFor& pf) {
    std::vector<float> advance;  // [port] #157: empty without a tight group (every unit plays at its speed factor)
    cohesion_pace(advance);
    pf(static_cast<uint32_t>(units_.size()), 64, [&](uint32_t b, uint32_t e) {
        for (uint32_t i = b; i < e; ++i) {
            Unit& u = units_[i];
            if (is_fighter(u) || !u.following) continue;
            // S10-int: playback time runs at the speed factor (lag += factor - 1 per frame; 0 at factor 1).
            // [port] #157: a ship of a tight group plays no further than its group's pace allows.
            const float rate = playback_rate(u) * (advance.empty() ? 1.0f : advance[i]);
            u.path_lag += rate - 1.0f;
            SpacePose& pose = next[i].pose;
            pose = eval_space_path(u.wps, static_cast<float>(frame - u.path_start + 1) + u.path_lag);
            pose.heading = wrap_deg(pose.heading);
            pose.speed *= rate;
        }
    });
}

}  // namespace alamo::tactical::movement
