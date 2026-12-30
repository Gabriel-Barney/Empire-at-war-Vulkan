// #1937 (Simulation 19a.1): Bounded, generation-tagged campaign poll signal channel.
#include "alamo/game/campaign_poll.hpp"

#include <algorithm>
#include <utility>

namespace alamo::game {

CampaignPollChannel::CampaignPollChannel(size_t capacity, uint32_t fps_cap, bool fast_clock)
    : capacity_(capacity > 0 ? capacity : 1u), fps_cap_(fps_cap), fast_clock_(fast_clock) {}

void CampaignPollChannel::set_wake_callback(std::function<void()> on_signal) {
    std::lock_guard<std::mutex> lk(wake_mu_);
    on_signal_ = std::move(on_signal);
}

bool CampaignPollChannel::check_epoch_locked(uint64_t session_generation, uint32_t mode_instance) {
    if (!has_active_epoch_) return true;
    if (session_generation != active_gen_) {
        ++stats_.rejected_stale_gen;
        return false;
    }
    if (mode_instance != active_mode_) {
        ++stats_.rejected_stale_mode;
        return false;
    }
    return true;
}

void CampaignPollChannel::reset_schedule_locked(bool count_reset) {
    previous_ms_ = 0;
    delay_ms_ = 0;
    polled_ = false;
    polled_frame_id_ = 0;
    if (count_reset) ++stats_.resets;
}

void CampaignPollChannel::evict_one_locked() {
    if (queue_.empty()) return;
    // Prefer dropping the oldest non-Reset signal so an explicit Reset boundary is preserved when possible.
    for (auto it = queue_.begin(); it != queue_.end(); ++it) {
        if (it->kind != CampaignPollSignal::Kind::Reset) {
            queue_.erase(it);
            ++stats_.dropped_overflow;
            pending_count_.store(queue_.size(), std::memory_order_release);
            return;
        }
    }
    const bool evicted_reset = (queue_.front().kind == CampaignPollSignal::Kind::Reset);
    queue_.pop_front();
    ++stats_.dropped_overflow;
    pending_count_.store(queue_.size(), std::memory_order_release);
    if (evicted_reset) pending_resets_.fetch_sub(1, std::memory_order_release);
}

void CampaignPollChannel::update_trace_after_present_locked(uint64_t frame_id, uint32_t now_ms,
                                                            uint32_t armed_delay_ms) {
    if (!trace_enabled_) return;
    for (auto it = trace_.rbegin(); it != trace_.rend(); ++it) {
        if (it->frame_id == frame_id) {
            it->after_present_ms = now_ms;
            it->armed_delay_ms = armed_delay_ms;
            return;
        }
    }
    trace_.push_back(CampaignPollTraceEntry{frame_id, 0, now_ms, false, armed_delay_ms, false});
}

void CampaignPollChannel::set_active_epoch(uint64_t session_generation, uint32_t mode_instance) {
    std::lock_guard<std::mutex> lk(mu_);
    const bool changing_epoch =
        has_active_epoch_ && (active_gen_ != session_generation || active_mode_ != mode_instance);
    has_active_epoch_ = true;
    active_gen_ = session_generation;
    active_mode_ = mode_instance;
    reset_schedule_locked(changing_epoch);

    if (!queue_.empty()) {
        std::deque<CampaignPollSignal> kept;
        size_t kept_resets = 0;
        for (const CampaignPollSignal& sig : queue_) {
            if (sig.session_generation != active_gen_) {
                ++stats_.rejected_stale_gen;
            } else if (sig.mode_instance != active_mode_) {
                ++stats_.rejected_stale_mode;
            } else {
                if (sig.kind == CampaignPollSignal::Kind::Reset) ++kept_resets;
                kept.push_back(sig);
            }
        }
        queue_.swap(kept);
        pending_count_.store(queue_.size(), std::memory_order_release);
        pending_resets_.store(kept_resets, std::memory_order_release);
    }
}

void CampaignPollChannel::reset_schedule() {
    std::lock_guard<std::mutex> lk(mu_);
    reset_schedule_locked(/*count_reset=*/true);
}

bool CampaignPollChannel::enqueue_signal(CampaignPollSignal sig) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!check_epoch_locked(sig.session_generation, sig.mode_instance)) return false;

        if (queue_.size() >= capacity_) evict_one_locked();
        queue_.push_back(sig);
        const size_t depth = queue_.size();
        pending_count_.store(depth, std::memory_order_release);
        if (depth > stats_.high_water) stats_.high_water = depth;

        if (sig.kind == CampaignPollSignal::Kind::Begin) {
            ++stats_.polls_enqueued;
        } else if (sig.kind == CampaignPollSignal::Kind::AfterPresent) {
            ++stats_.after_present_enqueued;
        } else if (sig.kind == CampaignPollSignal::Kind::Reset) {
            pending_resets_.fetch_add(1, std::memory_order_release);
        }
    }
    std::lock_guard<std::mutex> lk(wake_mu_);
    if (on_signal_) on_signal_();
    return true;
}

bool CampaignPollChannel::post_begin(uint64_t session_generation, uint32_t mode_instance, uint64_t frame_id,
                                     uint32_t now_ms) {
    return enqueue_signal(
        CampaignPollSignal{CampaignPollSignal::Kind::Begin, session_generation, mode_instance, frame_id, now_ms});
}

bool CampaignPollChannel::post_after_present(uint64_t session_generation, uint32_t mode_instance, uint64_t frame_id,
                                             uint32_t now_ms) {
    return enqueue_signal(CampaignPollSignal{CampaignPollSignal::Kind::AfterPresent, session_generation, mode_instance,
                                             frame_id, now_ms});
}

bool CampaignPollChannel::post_reset(uint64_t session_generation, uint32_t mode_instance, uint64_t frame_id,
                                     uint32_t now_ms) {
    return enqueue_signal(
        CampaignPollSignal{CampaignPollSignal::Kind::Reset, session_generation, mode_instance, frame_id, now_ms});
}

PollDecision CampaignPollChannel::drain_next_decision() {
    std::lock_guard<std::mutex> lk(mu_);
    while (!queue_.empty()) {
        const CampaignPollSignal sig = queue_.front();
        queue_.pop_front();
        pending_count_.store(queue_.size(), std::memory_order_release);
        if (sig.kind == CampaignPollSignal::Kind::Reset) pending_resets_.fetch_sub(1, std::memory_order_release);

        if (!check_epoch_locked(sig.session_generation, sig.mode_instance)) continue;

        switch (sig.kind) {
            case CampaignPollSignal::Kind::Reset: {
                reset_schedule_locked(/*count_reset=*/true);
                break;
            }
            case CampaignPollSignal::Kind::AfterPresent: {
                if (polled_ && sig.frame_id == polled_frame_id_) {
                    if (previous_ms_ != 0 && sig.now_ms < previous_ms_) {
                        ++stats_.timer_wraps;
                    }
                    delay_ms_ = fast_clock_ ? 0u : sim::present_delay_ms(previous_ms_, sig.now_ms, fps_cap_);
                    previous_ms_ = sig.now_ms;
                    polled_ = false;
                    ++stats_.after_present_armed;
                    update_trace_after_present_locked(sig.frame_id, sig.now_ms, delay_ms_);
                } else {
                    ++stats_.after_present_ignored_unpolled;
                    update_trace_after_present_locked(sig.frame_id, sig.now_ms, 0);
                }
                break;
            }
            case CampaignPollSignal::Kind::Begin: {
                const bool superseded = std::any_of(queue_.begin(), queue_.end(), [](const CampaignPollSignal& s) {
                    return s.kind == CampaignPollSignal::Kind::Begin;
                });
                if (superseded) {
                    polled_ = false;
                    ++stats_.polls_superseded;
                    break;
                }
                if (previous_ms_ != 0 && sig.now_ms < previous_ms_) {
                    reset_schedule_locked(/*count_reset=*/false);
                    ++stats_.timer_wraps;
                }
                const bool eligible = (delay_ms_ == 0) || (sig.now_ms - previous_ms_ >= delay_ms_);
                polled_ = eligible;
                if (eligible) {
                    polled_frame_id_ = sig.frame_id;
                    ++stats_.polls_executed;
                    if (trace_enabled_) {
                        trace_.push_back(CampaignPollTraceEntry{sig.frame_id, sig.now_ms, 0, true, 0, true});
                    }
                    return PollDecision{true, sig.now_ms, sig.frame_id};
                }
                ++stats_.polls_skipped_delay;
                if (trace_enabled_) {
                    trace_.push_back(CampaignPollTraceEntry{sig.frame_id, sig.now_ms, 0, false, 0, false});
                }
                break;
            }
        }
    }
    return PollDecision{};
}

void CampaignPollChannel::record_tick_outcome(uint64_t frame_id, bool ticked) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!trace_enabled_) return;
    for (auto it = trace_.rbegin(); it != trace_.rend(); ++it) {
        if (it->frame_id == frame_id) {
            it->ticked = ticked;
            return;
        }
    }
}

uint64_t CampaignPollChannel::active_generation() const {
    std::lock_guard<std::mutex> lk(mu_);
    return active_gen_;
}

uint32_t CampaignPollChannel::active_mode_instance() const {
    std::lock_guard<std::mutex> lk(mu_);
    return active_mode_;
}

CampaignPollStats CampaignPollChannel::stats() const {
    std::lock_guard<std::mutex> lk(mu_);
    return stats_;
}

void CampaignPollChannel::enable_trace(bool enabled) {
    std::lock_guard<std::mutex> lk(mu_);
    trace_enabled_ = enabled;
}

std::vector<CampaignPollTraceEntry> CampaignPollChannel::trace() const {
    std::lock_guard<std::mutex> lk(mu_);
    return trace_;
}

void CampaignPollChannel::clear_trace() {
    std::lock_guard<std::mutex> lk(mu_);
    trace_.clear();
}

void CampaignPollChannel::reset_all() {
    std::lock_guard<std::mutex> lk(mu_);
    queue_.clear();
    pending_count_.store(0, std::memory_order_release);
    pending_resets_.store(0, std::memory_order_release);
    has_active_epoch_ = false;
    active_gen_ = 0;
    active_mode_ = 0;
    reset_schedule_locked(/*count_reset=*/false);
    stats_ = {};
    trace_.clear();
}

}  // namespace alamo::game
