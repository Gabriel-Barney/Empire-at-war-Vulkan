// #1933 (Simulation 16): Standalone, Vulkan-free display-completion latency tracker.
#include "present_latency.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <utility>

namespace alamo::game {

namespace {

double percentile_sorted(const std::vector<double>& sorted, double p) {
    if (sorted.empty()) return 0.0;
    const double rank = std::ceil(p * static_cast<double>(sorted.size()));
    const size_t idx = rank <= 1.0 ? 0u : std::min(static_cast<size_t>(rank) - 1u, sorted.size() - 1u);
    return sorted[idx];
}

void remove_id(std::vector<uint64_t>& ids, uint64_t id) {
    ids.erase(std::remove(ids.begin(), ids.end(), id), ids.end());
}

double mean_of(const std::vector<double>& v) {
    double sum = 0.0;
    for (const double x : v) sum += x;
    return v.empty() ? 0.0 : sum / static_cast<double>(v.size());
}

double stddev_of(const std::vector<double>& v) {
    const double mean = mean_of(v);
    double sum = 0.0;
    for (const double x : v) sum += (x - mean) * (x - mean);
    return v.empty() ? 0.0 : std::sqrt(sum / static_cast<double>(v.size()));
}

}  // namespace

DisplayIntervals display_intervals(const std::vector<PresentLatencySample>& samples, uint32_t refresh_hz) {
    DisplayIntervals out;
    std::vector<double> intervals, motion_errors;
    for (size_t i = 1; i < samples.size(); ++i) {
        const PresentLatencySample &a = samples[i - 1], &b = samples[i];
        if (!a.motion.steady || !b.motion.steady || a.display_complete_ns <= 0 || b.display_complete_ns <= 0) continue;
        if (a.swapchain_gen != b.swapchain_gen || b.present_id != a.present_id + 1) continue;
        const double ms = static_cast<double>(b.display_complete_ns - a.display_complete_ns) / 1'000'000.0;
        intervals.push_back(ms);
        if (refresh_hz > 0) {
            const long long refreshes = std::llround(ms * static_cast<double>(refresh_hz) / 1000.0);
            if (refreshes <= 0) ++out.replaced_frames;
            else out.repeated_refreshes += static_cast<size_t>(refreshes - 1);
        }
        if (a.motion.tick >= 0.0 && b.motion.tick >= 0.0 && a.motion.period_ms == b.motion.period_ms)
            motion_errors.push_back((b.motion.tick - a.motion.tick) * b.motion.period_ms - ms);
    }
    out.count = intervals.size();
    out.mean_ms = mean_of(intervals);
    out.stddev_ms = stddev_of(intervals);
    std::sort(intervals.begin(), intervals.end());
    out.p99_ms = percentile_sorted(intervals, 0.99);
    out.max_ms = percentile_sorted(intervals, 1.0);
    out.motion_count = motion_errors.size();
    out.motion_stddev_ms = stddev_of(motion_errors);
    for (double& e : motion_errors) e = std::fabs(e);
    std::sort(motion_errors.begin(), motion_errors.end());
    out.motion_p99_ms = percentile_sorted(motion_errors, 0.99);
    out.motion_max_ms = percentile_sorted(motion_errors, 1.0);
    return out;
}

PresentLatencyTracker::~PresentLatencyTracker() {
    stop_and_join();
}

void PresentLatencyTracker::set_clock(PresentClockNsFn clock_fn) {
    std::lock_guard<std::mutex> lock(mu_);
    clock_fn_ = std::move(clock_fn);
}

void PresentLatencyTracker::set_refresh_hz(uint32_t hz) {
    std::lock_guard<std::mutex> lock(mu_);
    refresh_hz_ = hz;
}

void PresentLatencyTracker::start(WaitPresentFn wait_fn) {
    stop_and_join();
    {
        std::lock_guard<std::mutex> lock(mu_);
        wait_fn_ = std::move(wait_fn);
        stop_requested_ = false;
        pause_requested_ = false;
        in_wait_ = false;
        if (wait_fn_) {
            running_ = true;
            watcher_ = std::thread(&PresentLatencyTracker::watcher_loop, this);
        }
    }
}

void PresentLatencyTracker::stop_and_join() {
    std::thread to_join;
    {
        std::lock_guard<std::mutex> lock(mu_);
        stop_requested_ = true;
        pause_requested_ = false;
        cv_.notify_all();
        idle_cv_.notify_all();
        if (watcher_.joinable()) {
            to_join = std::move(watcher_);
        }
    }
    if (to_join.joinable()) {
        to_join.join();
    }
    {
        std::lock_guard<std::mutex> lock(mu_);
        running_ = false;
        in_wait_ = false;
        wait_fn_ = nullptr;
        retire_pending_unlocked();
        idle_cv_.notify_all();
    }
}

void PresentLatencyTracker::pause_for_swapchain_change() {
    std::unique_lock<std::mutex> lock(mu_);
    ++gen_epoch_;
    retire_pending_unlocked();
    if (!running_) return;

    pause_requested_ = true;
    cv_.notify_all();
    idle_cv_.wait(lock, [this] { return !in_wait_ || !running_ || stop_requested_; });
    pause_requested_ = false;
    cv_.notify_all();
}

void PresentLatencyTracker::record_request_enqueued(uint64_t request_id, int64_t enqueue_ns, uint64_t input_frame) {
    if (request_id == 0) return;
    std::lock_guard<std::mutex> lock(mu_);
    auto [it, inserted] = requests_by_id_.emplace(request_id, PendingRequest{request_id, enqueue_ns, input_frame, 0, false});
    if (!inserted) {
        it->second.enqueue_ns = enqueue_ns;
        it->second.input_frame = input_frame;
        return;
    }
    request_order_.push_back(request_id);
    trim_requests_unlocked();
}

void PresentLatencyTracker::record_request_scheduled(uint64_t request_id, uint64_t effect_tick) {
    if (request_id == 0) return;
    std::lock_guard<std::mutex> lock(mu_);
    auto it = requests_by_id_.find(request_id);
    if (it == requests_by_id_.end()) return;
    it->second.effect_tick = effect_tick;
    if (!it->second.scheduled) {
        it->second.scheduled = true;
        scheduled_ids_.push_back(request_id);
    }
}

void PresentLatencyTracker::record_request_refused(uint64_t request_id) {
    std::lock_guard<std::mutex> lock(mu_);
    ++refusals_;
    if (request_id == 0) return;
    requests_by_id_.erase(request_id);
    remove_id(scheduled_ids_, request_id);
}

void PresentLatencyTracker::record_tick_published(uint64_t sim_tick, int64_t pub_completed_ns) {
    std::lock_guard<std::mutex> lock(mu_);
    auto [it, inserted] = tick_pub_ns_.emplace(sim_tick, pub_completed_ns);
    if (!inserted) {
        it->second = pub_completed_ns;
        return;
    }
    tick_order_.push_back(sim_tick);
    while (tick_order_.size() > kMaxTickHistory) {
        tick_pub_ns_.erase(tick_order_.front());
        tick_order_.pop_front();
    }
}

void PresentLatencyTracker::record_frame_presented(uint64_t frame_index, uint64_t swapchain_gen, uint64_t present_id,
                                                   uint64_t published_tick, int64_t submit_ns, int64_t present_call_ns,
                                                   bool used_present_wait2, const PresentedMotion& motion) {
    std::lock_guard<std::mutex> lock(mu_);
    ++total_frames_;

    PresentLatencySample sample;
    sample.frame = frame_index;
    sample.swapchain_gen = swapchain_gen;
    sample.present_id = present_id;
    sample.sim_tick = published_tick;
    sample.submit_ns = submit_ns;
    sample.present_call_ns = present_call_ns;
    sample.used_present_wait2 = used_present_wait2;
    sample.motion = motion;

    if (const auto pub_it = tick_pub_ns_.find(published_tick); pub_it != tick_pub_ns_.end()) {
        sample.pub_completed_ns = pub_it->second;
    }

    // Correlate the earliest scheduled request whose effect_tick is included in published_tick.
    size_t best_idx = scheduled_ids_.size();
    uint64_t best_tick = 0;
    int64_t best_enqueue = 0;
    uint64_t best_id = 0;
    for (size_t i = 0; i < scheduled_ids_.size(); ++i) {
        const auto req_it = requests_by_id_.find(scheduled_ids_[i]);
        if (req_it == requests_by_id_.end()) continue;
        const PendingRequest& req = req_it->second;
        if (req.effect_tick <= published_tick) {
            if (best_idx == scheduled_ids_.size() || req.effect_tick < best_tick ||
                (req.effect_tick == best_tick && req.enqueue_ns < best_enqueue) ||
                (req.effect_tick == best_tick && req.enqueue_ns == best_enqueue && req.request_id < best_id)) {
                best_idx = i;
                best_tick = req.effect_tick;
                best_enqueue = req.enqueue_ns;
                best_id = req.request_id;
            }
        }
    }
    if (best_idx < scheduled_ids_.size()) {
        sample.request_id = best_id;
        sample.enqueue_ns = best_enqueue;
        scheduled_ids_.erase(scheduled_ids_.begin() + static_cast<std::ptrdiff_t>(best_idx));
        requests_by_id_.erase(best_id);
    }

    if (!used_present_wait2) {
        record_missing_unlocked(sample);
        return;
    }

    push_pending_unlocked(sample);
    cv_.notify_one();
}

PresentLatencySummary PresentLatencyTracker::summary() const {
    const std::vector<PresentLatencySample> ordered = samples();
    std::lock_guard<std::mutex> lock(mu_);
    PresentLatencySummary s;
    s.refresh_hz = refresh_hz_;
    s.intervals = display_intervals(ordered, refresh_hz_);
    s.total_frames = total_frames_;
    s.completed_display_samples = completed_display_samples_;
    s.missing_display_samples = missing_display_samples_;
    s.request_samples = request_samples_;
    s.refusals = refusals_;
    s.dropped_frames = dropped_frames_;
    s.used_present_wait2 = completed_display_samples_ > 0;

    std::vector<double> pub_ms;
    std::vector<double> inp_ms;
    pub_ms.reserve(completed_display_samples_);
    inp_ms.reserve(request_samples_);

    for (const PresentLatencySample& sample : samples_) {
        if (!sample.used_present_wait2 || sample.display_complete_ns <= 0) continue;
        if (sample.pub_completed_ns > 0 && sample.display_complete_ns >= sample.pub_completed_ns) {
            pub_ms.push_back(sample.publish_to_display_ms);
        }
        if (sample.request_id != 0 && sample.enqueue_ns > 0 && sample.display_complete_ns >= sample.enqueue_ns) {
            inp_ms.push_back(sample.input_to_display_ms);
        }
    }

    std::sort(pub_ms.begin(), pub_ms.end());
    std::sort(inp_ms.begin(), inp_ms.end());

    s.publish_to_display_p50_ms = percentile_sorted(pub_ms, 0.50);
    s.publish_to_display_p95_ms = percentile_sorted(pub_ms, 0.95);
    s.publish_to_display_p99_ms = percentile_sorted(pub_ms, 0.99);
    s.input_to_display_p50_ms = percentile_sorted(inp_ms, 0.50);
    s.input_to_display_p95_ms = percentile_sorted(inp_ms, 0.95);
    s.input_to_display_p99_ms = percentile_sorted(inp_ms, 0.99);
    return s;
}

std::vector<PresentLatencySample> PresentLatencyTracker::samples() const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<PresentLatencySample> out = samples_;
    std::sort(out.begin(), out.end(), [](const PresentLatencySample& a, const PresentLatencySample& b) {
        if (a.frame != b.frame) return a.frame < b.frame;
        if (a.swapchain_gen != b.swapchain_gen) return a.swapchain_gen < b.swapchain_gen;
        return a.present_id < b.present_id;
    });
    return out;
}

bool PresentLatencyTracker::write_csv(const std::string& path) const {
    if (path.empty()) return false;
    const std::filesystem::path fs_path(path);
    if (fs_path.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(fs_path.parent_path(), ec);
    }

    std::ofstream out(fs_path, std::ios::binary | std::ios::trunc);
    if (!out) return false;

    const std::vector<PresentLatencySample> rows = samples();
    out << "frame,swapchain_gen,present_id,sim_tick,pub_completed_ns,submit_ns,present_call_ns,"
           "display_complete_ns,publish_to_display_ms,present_to_display_ms,request_id,enqueue_ns,"
           "input_to_display_ms,sim_display_phase_ms,used_present_wait2,steady,drawn_tick,tick_period_ms\n";
    out << std::fixed << std::setprecision(4);
    for (const PresentLatencySample& r : rows) {
        out << r.frame << "," << r.swapchain_gen << "," << r.present_id << "," << r.sim_tick << ","
            << r.pub_completed_ns << "," << r.submit_ns << "," << r.present_call_ns << "," << r.display_complete_ns
            << "," << r.publish_to_display_ms << "," << r.present_to_display_ms << "," << r.request_id << ","
            << r.enqueue_ns << "," << r.input_to_display_ms << "," << r.sim_display_phase_ms << ","
            << (r.used_present_wait2 ? 1 : 0) << "," << (r.motion.steady ? 1 : 0) << "," << r.motion.tick << "," << r.motion.period_ms << "\n";
    }
    out.flush();
    return static_cast<bool>(out);
}

std::string PresentLatencyTracker::format_summary() const {
    const PresentLatencySummary s = summary();
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(3);
    oss << "present_latency: frames=" << s.total_frames << " completed=" << s.completed_display_samples
        << " missing=" << s.missing_display_samples << " dropped=" << s.dropped_frames
        << " requests=" << s.request_samples << " refusals=" << s.refusals
        << " present_wait2=" << (s.used_present_wait2 ? "true" : "false")
        << " pub_to_disp_ms(p50/p95/p99)=" << s.publish_to_display_p50_ms << "/" << s.publish_to_display_p95_ms << "/"
        << s.publish_to_display_p99_ms << " inp_to_disp_ms(p50/p95/p99)=" << s.input_to_display_p50_ms << "/"
        << s.input_to_display_p95_ms << "/" << s.input_to_display_p99_ms;
    const DisplayIntervals& d = s.intervals;
    oss << "\ndisplay_intervals: refresh_hz=" << s.refresh_hz << " count=" << d.count
        << " ms(mean/stddev/p99/max)=" << d.mean_ms << "/" << d.stddev_ms << "/" << d.p99_ms << "/" << d.max_ms
        << " repeated_refreshes=" << d.repeated_refreshes << " replaced_frames=" << d.replaced_frames << " motion=" << d.motion_count
        << " motion_error_ms(stddev/p99/max)=" << d.motion_stddev_ms << "/" << d.motion_p99_ms << "/" << d.motion_max_ms;
    return oss.str();
}

void PresentLatencyTracker::watcher_loop() {
    std::unique_lock<std::mutex> lock(mu_);
    for (;;) {
        cv_.wait(lock, [this] { return stop_requested_ || pause_requested_ || !pending_.empty(); });

        if (pause_requested_) {
            idle_cv_.notify_all();
            cv_.wait(lock, [this] { return !pause_requested_ || stop_requested_; });
            continue;
        }
        if (stop_requested_) {
            retire_pending_unlocked();
            break;
        }

        PresentLatencySample item = pending_.front();
        pending_.pop_front();
        const uint64_t item_epoch = gen_epoch_;
        WaitPresentFn wait_fn = wait_fn_;
        in_wait_ = true;
        lock.unlock();

        bool out_retired = false;
        const bool displayed = wait_fn ? wait_fn(item.swapchain_gen, item.present_id, kWaitTimeoutNs, out_retired) : false;

        lock.lock();
        in_wait_ = false;
        idle_cv_.notify_all();

        if (displayed && !out_retired) {
            const int64_t display_ns = now_ns_unlocked();
            complete_sample_unlocked(item, display_ns);
        } else if (out_retired || stop_requested_ || pause_requested_ || item_epoch != gen_epoch_) {
            record_missing_unlocked(item);
        } else {
            // Plain timeout before stop/pause/generation change: retry at front if capacity permits.
            if (pending_.size() >= kMaxPending) {
                record_missing_unlocked(item);
            } else {
                pending_.push_front(item);
            }
        }
    }
    running_ = false;
    idle_cv_.notify_all();
}

int64_t PresentLatencyTracker::now_ns_unlocked() const {
    return clock_fn_ ? clock_fn_() : present_latency_now_ns();
}

void PresentLatencyTracker::retire_pending_unlocked() {
    while (!pending_.empty()) {
        PresentLatencySample item = pending_.front();
        pending_.pop_front();
        record_missing_unlocked(item);
    }
}

void PresentLatencyTracker::complete_sample_unlocked(PresentLatencySample& sample, int64_t display_complete_ns) {
    sample.used_present_wait2 = true;
    sample.display_complete_ns = display_complete_ns;

    if (sample.pub_completed_ns > 0 && display_complete_ns >= sample.pub_completed_ns) {
        sample.publish_to_display_ms = static_cast<double>(display_complete_ns - sample.pub_completed_ns) / 1'000'000.0;
        double phase = std::fmod(sample.publish_to_display_ms, kSimPeriodMs);
        if (phase < 0.0) phase += kSimPeriodMs;
        sample.sim_display_phase_ms = phase;
    }
    if (sample.present_call_ns > 0 && display_complete_ns >= sample.present_call_ns) {
        sample.present_to_display_ms = static_cast<double>(display_complete_ns - sample.present_call_ns) / 1'000'000.0;
    }
    if (sample.request_id != 0 && sample.enqueue_ns > 0 && display_complete_ns >= sample.enqueue_ns) {
        sample.input_to_display_ms = static_cast<double>(display_complete_ns - sample.enqueue_ns) / 1'000'000.0;
        ++request_samples_;
    }

    ++completed_display_samples_;
    samples_.push_back(sample);
}

void PresentLatencyTracker::record_missing_unlocked(PresentLatencySample& sample) {
    sample.used_present_wait2 = false;
    sample.display_complete_ns = 0;
    sample.publish_to_display_ms = 0.0;
    sample.present_to_display_ms = 0.0;
    sample.input_to_display_ms = 0.0;
    sample.sim_display_phase_ms = 0.0;
    ++missing_display_samples_;
    samples_.push_back(sample);
}

void PresentLatencyTracker::push_pending_unlocked(const PresentLatencySample& sample) {
    if (pending_.size() >= kMaxPending) {
        pending_.pop_front();
        ++dropped_frames_;
    }
    pending_.push_back(sample);
}

void PresentLatencyTracker::trim_requests_unlocked() {
    while (requests_by_id_.size() > kMaxPendingRequests && !request_order_.empty()) {
        const uint64_t oldest = request_order_.front();
        request_order_.pop_front();
        if (requests_by_id_.erase(oldest) > 0) {
            remove_id(scheduled_ids_, oldest);
        }
    }
    // Keep request_order_ from accumulating tombstones over very long runs.
    if (request_order_.size() > kMaxPendingRequests * 2u) {
        std::deque<uint64_t> compacted;
        for (uint64_t id : request_order_) {
            if (requests_by_id_.find(id) != requests_by_id_.end()) {
                compacted.push_back(id);
            }
        }
        request_order_.swap(compacted);
    }
}

}  // namespace alamo::game
