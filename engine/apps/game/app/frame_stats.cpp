// #2011 Frame-rate figures and the frame-time graph of the F11 overlay.
#include "frame_stats.hpp"

#include <algorithm>
#include <cmath>

namespace alamo_game_app {

void FrameWindow::add(double frame_ms, alamo::profile::Mode mode, bool loading, bool settled) {
    if (!(frame_ms > 0.0)) return;
    time_ms_ += frame_ms;
    frames_.push_back({time_ms_, frame_ms});
    if (loading || mode != mode_) {
        mode_ = mode;
        counting_ = false;
        counted_ = 0;
    }
    if (counting_) ++counted_;
    else counting_ = settled && !loading;
    while (time_ms_ - frames_.front().end_ms >= kWindowMs) frames_.pop_front();
    counted_ = std::min(counted_, frames_.size());
    stats_dirty_ = true;
}

FpsStats FrameWindow::stats() const {
    if (!stats_dirty_) return cached_stats_;
    FpsStats s;
    s.frames = counted_;
    if (counted_ == 0) {
        cached_stats_ = s;
        stats_dirty_ = false;
        return s;
    }
    scratch_.clear();
    scratch_.reserve(counted_);
    double total = 0.0, recent = 0.0;
    size_t recent_frames = 0;
    for (auto f = frames_.rbegin(); scratch_.size() < counted_; ++f) {
        if (recent < kCurrentMs) {
            recent += f->ms;
            ++recent_frames;
        }
        total += f->ms;
        scratch_.push_back(f->ms);
    }
    std::sort(scratch_.begin(), scratch_.end());
    s.seconds = total / 1000.0;
    s.current = 1000.0 * static_cast<double>(recent_frames) / recent;
    s.average = 1000.0 * static_cast<double>(counted_) / total;
    s.min = 1000.0 / scratch_.back();
    s.max = 1000.0 / scratch_.front();
    s.low1 = 1000.0 / scratch_[(counted_ * 99 + 99) / 100 - 1];  // nearest rank
    cached_stats_ = s;
    stats_dirty_ = false;
    return s;
}

std::vector<float> FrameWindow::graph(size_t columns) const {
    std::vector<float> out(columns, 0.0f);
    if (columns == 0) return out;
    const double slice = kWindowMs / static_cast<double>(columns);
    const auto slice_of = [&](double t) { return static_cast<int64_t>(std::floor(t / slice)); };
    const int64_t first = slice_of(time_ms_) - static_cast<int64_t>(columns) + 1;
    for (const Frame& f : frames_) {
        const int64_t a = std::max(slice_of(f.end_ms - f.ms), first), b = slice_of(f.end_ms);
        for (int64_t i = a; i <= b; ++i) {
            float& v = out[static_cast<size_t>(i - first)];
            v = std::max(v, static_cast<float>(f.ms));
        }
    }
    return out;
}

}  // namespace alamo_game_app
