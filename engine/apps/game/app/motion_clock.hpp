// #2009 The one moment a frame's motion is drawn at, and how far between the last two sim ticks that is (render
// interpolation). It is read once, before the sim step. Read any later, it would include the frame's wait for the display:
// the drawn ticks could not reach it, and motion would stop short at the old tick and then jump.
#pragma once
#include <algorithm>
#include <chrono>
#include <cstdint>

namespace alamo_game_app {

class MotionClock {
public:
    using time_point = std::chrono::steady_clock::time_point;

    void begin_frame(time_point now) { now_ = now; }
    // As profile::now_ns() counts, for render::snapshot_alpha.
    uint64_t now_ns() const {
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(now_.time_since_epoch()).count());
    }
    // This frame ran a tick, so it draws the start of that tick's step (#1481).
    void tick() {
        prev_tick_ = last_tick_;
        last_tick_ = now_;
    }
    // ... after a load or a mode switch: nothing to interpolate from until the next tick.
    void restart() { prev_tick_ = last_tick_ = now_; }
    double tick_interval_ms() const { return ms(last_tick_ - prev_tick_); }  // 0 = no interval yet
    // 0 = the previous tick's state, 1 = the last one's (also without an interval): the time since the last tick over the
    // last tick interval, kept within 1..2 pacing periods.
    float alpha(double period_ms) const {
        if (last_tick_ == prev_tick_) return 1.0f;
        return static_cast<float>(std::clamp(ms(now_ - last_tick_) / std::clamp(tick_interval_ms(), period_ms, 2.0 * period_ms), 0.0, 1.0));
    }

private:
    static double ms(std::chrono::steady_clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); }
    time_point now_{}, last_tick_{}, prev_tick_{};
};

}  // namespace alamo_game_app
