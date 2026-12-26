// #2011 Frame-rate figures and the frame-time graph of the F11 overlay: the last kWindowMs of host frames. Presentation
// only: wall-clock values that never reach the sim.
#pragma once
#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

#include "alamo/core/profile.hpp"

namespace alamo_game_app {

struct FpsStats {
    size_t frames = 0;  // counted frames; 0 = none yet (a load, or streaming after one): the figures below are 0
    double seconds = 0.0;
    double current = 0.0;  // over the last kCurrentMs
    double average = 0.0;  // frames / time, not the mean of each frame's rate
    double min = 0.0, max = 0.0;
    double low1 = 0.0;  // 1% low: the rate of the 99th percentile frame time
};

class FrameWindow {
public:
    static constexpr double kWindowMs = 10000.0, kCurrentMs = 500.0;

    // One closed frame. The figures restart at a load and when the mode changes, and count from the frame after the first
    // settled one, so a load and the streaming behind it never hold the minimum down. Streaming later in the same mode counts: the player
    // sees that hitch.
    void add(double frame_ms, alamo::profile::Mode mode, bool loading, bool settled);
    bool counting() const { return counting_; }  // a settled frame has closed since the last load or mode change
    FpsStats stats() const;
    // The whole window, loads included, as `columns` equal time slices, newest last: the longest frame that touches each
    // slice in ms, 0 where there is no frame. Slices sit at fixed times, so the graph scrolls without shimmering.
    std::vector<float> graph(size_t columns) const;

private:
    struct Frame {
        double end_ms = 0.0;
        double ms = 0.0;
    };
    std::deque<Frame> frames_;
    double time_ms_ = 0.0;
    size_t counted_ = 0;  // the newest frames that stats() covers
    bool counting_ = false;
    alamo::profile::Mode mode_ = alamo::profile::Mode::Menu;
    mutable bool stats_dirty_ = true;
    mutable FpsStats cached_stats_;
    mutable std::vector<double> scratch_;
};

}  // namespace alamo_game_app
