#include "alamo/sim/pacing.hpp"

namespace alamo::sim {

void FrameSynchronizer::reset() {
    tactical_index_ = galactic_index_ = kDefaultSpeedIndex;
    fast_ = cinematic_ = paused_ = step_request_ = false;
    last_.reset();
}

void FrameSynchronizer::set_tactical_speed(uint32_t index) {
    tactical_index_ = index < kSpeedTable.size() ? index : static_cast<uint32_t>(kSpeedTable.size() - 1);
}

void FrameSynchronizer::set_galactic_speed(uint32_t index) {
    galactic_index_ = index < kSpeedTable.size() ? index : static_cast<uint32_t>(kSpeedTable.size() - 1);
}

void FrameSynchronizer::set_paused(bool on) {
    paused_ = on;
    fast_ = false;  // every pause / unpause clears fast mode
}

uint32_t FrameSynchronizer::rate() const {
    // --- OI host: legacy docs/re/MAIN_LOOP.md §1.2 applies "fast -> 120" then "cinematic -> 30": the cinematic lock wins ---
    if (cinematic_) return kCinematicRate;
    if (fast_) return kFastModeRate;
    // --- end OI host ---
    return kSpeedTable[active_speed_index()];
}

bool FrameSynchronizer::pace(PacingTime now) {
    if (stopped_) return false;
    if (last_) {
        if (rate() == kSimTicksPerSecond) {
            // [port] docs/DECISIONS.md "Inline tick timing". Whole-ms callers still need 33 ms.
            if ((now.us_since(*last_) + 1000) * kSimTicksPerSecond < 1'000'000) return false;
        } else if (now.ms - last_->ms < period_ms()) {
            return false;
        }
    }
    if (paused_) {
        if (!step_request_) return false;
        step_request_ = false;
    }
    last_ = now;
    return true;
}

}  // namespace alamo::sim
