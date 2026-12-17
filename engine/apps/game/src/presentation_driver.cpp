#include "alamo/game/presentation_driver.hpp"

#include <algorithm>
#include <utility>

namespace alamo::game {

void DemoCamera::restart() {
    tick_start_ = shot_start = -1.0;
}

// [port] #1608 tier 1: sample both snapshots and camera keys at frame start.
// A slow tick shortens the next completion interval without changing the pace.
void DemoCamera::begin_tick(double now) {
    interval_ms_ = tick_start_ < 0.0 ? 0.0 : (now - tick_start_) * 1000.0;
    tick_start_ = now;
}

float DemoCamera::interpolation(double now, uint32_t period_ms) const {
    if (tick_start_ < 0.0 || !period_ms) return 1.0f;
    // If a draw just missed the deadline, starting at zero would repeat nearly
    // the same pose. Advance by the late fraction of the last interval and still
    // reach the next deadline. Ignore timer rounding and gaps of a full extra tick.
    const bool late = interval_ms_ >= period_ms + 1.0 && interval_ms_ < 2.0 * period_ms;
    const double remaining_ms = period_ms - (now - tick_start_) * 1000.0;
    return static_cast<float>(std::clamp(1.0 - remaining_ms / (late ? interval_ms_ : period_ms), 0.0, 1.0));
}

const BenchMenuScene* BenchSceneQueue::begin(std::string_view id, std::vector<BenchMenuScene> scenes) {
    queue_.clear();
    lines.clear();
    for (auto& scene : scenes)
        if (scene.runnable() && (id == full_run || scene.name == id)) queue_.push_back(std::move(scene));
    return queue_.empty() ? nullptr : &queue_.front();
}

const BenchMenuScene* BenchSceneQueue::finished(BenchOutcome outcome, std::string_view json) {
    if (!lines.empty()) lines.emplace_back();
    for (auto& line : bench_result_lines(queue_.front().name, outcome, json, report)) lines.push_back(std::move(line));
    queue_.erase(queue_.begin());
    if (outcome == BenchOutcome::Cancelled && !queue_.empty()) {
        lines.emplace_back();
        lines.push_back(std::to_string(queue_.size()) + " more scene(s) not run (cancelled).");
        queue_.clear();
    }
    return queue_.empty() ? nullptr : &queue_.front();
}

void BenchSceneQueue::launch_failed(const std::string& error) {
    lines.push_back(queue_.front().name + ": could not start - " + error);
    queue_.clear();
}

BenchState::Action BenchState::step(const BenchmarkOptions& opt, bool gameplay, bool presentation_settled, uint64_t tick) {
    const bool settled = gameplay && drawn && presentation_settled && !tick_missed;
    counted = false;
    if (phase == Phase::Loading || phase == Phase::Settling) {
        ++warmup_frames;
        if (gameplay) phase = Phase::Settling;
        settled_run = settled ? settled_run + 1 : 0;
        if (settled_run < std::max(1u, opt.settle_frames)) return Action::Warmup;
        phase = Phase::Measuring;
        clock = FixedFrameClock(opt.frames_per_tick);
        start_tick = tick;
        return Action::Start;
    }
    if (!opt.fixed()) {
        counted = gameplay && drawn;
        if (!counted) ++excluded;
        return Action::RealTime;
    }
    // --bench-redraw-every N exercises the redraw path on every Nth settled frame.
    const bool redraw = settled && opt.redraw_every && ++settled_seen % opt.redraw_every == 0;
    if (redraw) ++forced;
    if (settled && !redraw) {
        clock.frame_counted();
        counted = true;
        unsettled_run = 0;
        return Action::Keep;
    }
    if (!gameplay) ++excluded;
    else {
        ++unsettled;
        ++unsettled_run;
    }
    return Action::Discard;
}

AttractController::Request PresentationDriver::open_menu(double now, bool force, bool scripted) {
    const bool first = std::exchange(first_menu_, false);
    if (scripted || background_ != Background::Clear) return AttractController::Request::None;
    const auto request = attract.menu_opened(now, force);
    if (first && request != AttractController::Request::None) fade_ = Fade::Waiting;
    return schedule(now, request);
}

// A timed cycle has already selected the next map. Present a covered frame
// before loading it, and keep updating the idle clock without picking again.
AttractController::Request PresentationDriver::schedule(double now, AttractController::Request request) {
    if (request != AttractController::Request::Next) return request;
    background_ = Background::Out;
    background_start_ = now;
    return AttractController::Request::None;
}

double PresentationDriver::background_alpha(double now, uint64_t frame) {
    if (background_ == Background::Clear) return 0.0;
    if (background_ == Background::Covered) return 1.0;
    if (background_ == Background::Warming) {
        if (frame < 4) return 1.0;
        background_ = Background::In;
        background_start_ = now;
    }
    const bool out = background_ == Background::Out;
    const double t = std::clamp((now - background_start_) / (out ? 0.5 : 2.0), 0.0, 1.0);
    if (t >= 1.0) background_ = out ? Background::Covered : Background::Clear;
    const double eased = t * t * (3.0 - 2.0 * t);
    return out ? eased : 1.0 - eased;
}

AttractController::Request PresentationDriver::step(double now, int32_t x, int32_t y, bool input,
                                                   AttractController::Dialogs dialogs, bool finished) {
    const bool moved = x != last_mouse_x_ || y != last_mouse_y_;
    last_mouse_x_ = x;
    last_mouse_y_ = y;
    using Request = AttractController::Request;
    if (!finished && (background_ == Background::Clear || background_ == Background::Warming)) {
        const Request request = attract.update(now, input || moved, dialogs);
        // If this map never got a camera, the next deadline can load directly under black.
        return background_ == Background::Warming ? request : schedule(now, request);
    }
    attract.update_idle(now, input || moved);
    if (!finished && background_ != Background::Covered) return Request::None;
    // An early finish already removed the battle view. Reuse any scheduled
    // switch, otherwise advance once if idle instead of flashing a restart.
    const bool next = background_ == Background::Covered || background_ == Background::Out;
    background_ = Background::Warming;
    return next ? Request::Next : attract.finished(now, dialogs);
}

void PresentationDriver::stop() {
    attract.stop();
    clear_fades();
}

void PresentationDriver::clear_fades() {
    fade_ = Fade::Off;
    background_ = Background::Clear;
}

double PresentationDriver::fade_alpha(double now, bool demo_session, uint64_t frame, bool ready) {
    if (!demo_session) fade_ = Fade::Off;
    if (fade_ == Fade::Off) return 0.0;
    if (fade_ == Fade::Waiting) {
        // #1608: the opening fleet can spawn after the first four ticks. Allow up to
        // two seconds for the camera and assets so a missing shot cannot hide the menu.
        if (fade_start_ < 0.0) fade_start_ = now;
        if ((frame < 4 || !ready) && now - fade_start_ < 2.0) return 1.0;
        fade_ = Fade::Fading;
        fade_start_ = now;
    }
    const double alpha = 1.0 - (now - fade_start_) / 2.0;
    if (alpha <= 0.0) fade_ = Fade::Off;
    return std::clamp(alpha, 0.0, 1.0);
}

}  // namespace alamo::game
