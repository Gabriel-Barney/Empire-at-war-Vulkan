#include "alamo/game/media_gate.hpp"

#include <algorithm>
#include <chrono>
#include <utility>

#include "alamo/game/game_session.hpp"
#include "alamo/game/story_ui.hpp"

namespace alamo::game {

const char* media_gate_kind_name(MediaGateKind k) noexcept {
    switch (k) {
        case MediaGateKind::PausingMovie:      return "pausing_movie";
        case MediaGateKind::CinematicRateLock: return "cinematic_rate_lock";
        case MediaGateKind::BlockingSpeech:    return "blocking_speech";
        default:                               return "unknown";
    }
}

const char* media_gate_ack_status_name(MediaGateAckStatus s) noexcept {
    switch (s) {
        case MediaGateAckStatus::Acknowledged:            return "acknowledged";
        case MediaGateAckStatus::MissingRequiredFeedback: return "missing_required_feedback";
        case MediaGateAckStatus::StaleGeneration:         return "stale_generation";
        case MediaGateAckStatus::StaleMode:               return "stale_mode";
        case MediaGateAckStatus::UnknownOrDuplicate:      return "unknown_or_duplicate";
        case MediaGateAckStatus::Cancelled:               return "cancelled";
        default:                                          return "unknown";
    }
}

const char* media_gate_wait_result_name(MediaGateWaitResult r) noexcept {
    switch (r) {
        case MediaGateWaitResult::Clear:             return "clear";
        case MediaGateWaitResult::Cancelled:         return "cancelled";
        case MediaGateWaitResult::TimedOut:          return "timed_out";
        case MediaGateWaitResult::GenerationRetired: return "generation_retired";
        default:                                     return "unknown";
    }
}

void MediaGateFence::reset() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        cancelled_.store(false, std::memory_order_release);
        has_active_epoch_ = false;
        active_generation_ = 0;
        active_mode_instance_ = 0;
        cinematic_rate_locked_ = false;
        active_gates_.clear();
        ready_feedback_.clear();
        stats_ = {};
    }
    cv_.notify_all();
}

bool MediaGateFence::has_active_gate_locked(uint64_t session_generation, uint64_t mode_instance) const noexcept {
    for (const MediaGateEntry& e : active_gates_) {
        if (e.session_generation == session_generation && e.mode_instance == mode_instance) return true;
    }
    return false;
}

bool MediaGateFence::is_epoch_older_locked(uint64_t session_generation, uint64_t mode_instance) const noexcept {
    if (!has_active_epoch_) return false;
    if (session_generation < active_generation_) return true;
    return session_generation == active_generation_ && mode_instance < active_mode_instance_;
}

void MediaGateFence::retire_prior_epoch_locked(uint64_t new_generation, uint64_t new_mode_instance) {
    has_active_epoch_ = true;
    active_generation_ = new_generation;
    active_mode_instance_ = new_mode_instance;
    cinematic_rate_locked_ = false;
    std::erase_if(active_gates_, [new_generation, new_mode_instance](const MediaGateEntry& e) {
        return e.session_generation != new_generation || e.mode_instance != new_mode_instance;
    });
    std::erase_if(ready_feedback_, [new_generation, new_mode_instance](const MediaGateFeedback& fb) {
        return fb.session_generation != new_generation || fb.mode_instance != new_mode_instance;
    });
}

void MediaGateFence::insert_reserved_feedback_locked(MediaGateFeedback fb) {
    // Keep ready_feedback_ in strict ascending op_id order (which matches gate-open FIFO order).
    const auto pos = std::lower_bound(
        ready_feedback_.begin(), ready_feedback_.end(), fb.op_id,
        [](const MediaGateFeedback& item, MediaGateOpId id) { return item.op_id < id; });
    ready_feedback_.insert(pos, std::move(fb));
}

void MediaGateFence::drain_reserved_feedback_locked(std::vector<MediaGateFeedback>& out) {
    out.reserve(out.size() + ready_feedback_.size());
    for (MediaGateFeedback& fb : ready_feedback_) {
        out.push_back(std::move(fb));
        ++stats_.feedback_reserved_delivered;
    }
    ready_feedback_.clear();
}

MediaGateAckStatus MediaGateFence::classify_missing_op_locked(uint64_t session_generation, uint64_t mode_instance) {
    if (has_active_epoch_) {
        if (session_generation != active_generation_) {
            ++stats_.stale_ignored;
            return MediaGateAckStatus::StaleGeneration;
        }
        if (mode_instance != active_mode_instance_) {
            ++stats_.stale_ignored;
            return MediaGateAckStatus::StaleMode;
        }
    }
    ++stats_.duplicate_ignored;
    return MediaGateAckStatus::UnknownOrDuplicate;
}

MediaGateAckStatus MediaGateFence::find_gate_locked(MediaGateOpId op_id, uint64_t session_generation,
                                                    uint64_t mode_instance,
                                                    std::vector<MediaGateEntry>::iterator& out_it) {
    out_it = std::find_if(active_gates_.begin(), active_gates_.end(),
                          [op_id](const MediaGateEntry& e) { return e.op_id == op_id; });
    if (out_it == active_gates_.end()) return classify_missing_op_locked(session_generation, mode_instance);
    if (out_it->session_generation != session_generation) {
        ++stats_.stale_ignored;
        return MediaGateAckStatus::StaleGeneration;
    }
    if (out_it->mode_instance != mode_instance) {
        ++stats_.stale_ignored;
        return MediaGateAckStatus::StaleMode;
    }
    return MediaGateAckStatus::Acknowledged;
}

bool MediaGateFence::record_feedback_locked(MediaGateEntry& entry, commands::EventData feedback_event) {
    if (entry.feedback_supplied) {
        ++stats_.duplicate_ignored;
        return false;
    }
    entry.feedback_supplied = true;
    MediaGateFeedback fb;
    fb.op_id = entry.op_id;
    fb.session_generation = entry.session_generation;
    fb.mode_instance = entry.mode_instance;
    fb.origin_tick = entry.origin_tick;
    fb.kind = entry.kind;
    fb.name = entry.name;
    fb.event = std::move(feedback_event);
    insert_reserved_feedback_locked(std::move(fb));
    return true;
}

bool MediaGateFence::finish_ack_locked(std::vector<MediaGateEntry>::iterator it, uint64_t session_generation,
                                       uint64_t mode_instance) {
    if (it->kind == MediaGateKind::CinematicRateLock) cinematic_rate_locked_ = it->cinematic_rate_locked;
    active_gates_.erase(it);
    ++stats_.gates_acknowledged;
    return !has_active_gate_locked(session_generation, mode_instance);
}

MediaGateOpId MediaGateFence::open_gate(MediaGateRequest req) {
    if (cancelled_.load(std::memory_order_acquire)) return kNoMediaGateOpId;
    bool epoch_advanced = false;
    MediaGateOpId id = kNoMediaGateOpId;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (cancelled_.load(std::memory_order_acquire)) return kNoMediaGateOpId;
        if (is_epoch_older_locked(req.session_generation, req.mode_instance)) {
            ++stats_.stale_ignored;
            return kNoMediaGateOpId;
        }
        if (!has_active_epoch_) {
            has_active_epoch_ = true;
            active_generation_ = req.session_generation;
            active_mode_instance_ = req.mode_instance;
        } else if (req.session_generation > active_generation_ ||
                   (req.session_generation == active_generation_ && req.mode_instance > active_mode_instance_)) {
            retire_prior_epoch_locked(req.session_generation, req.mode_instance);
            epoch_advanced = true;
        }

        id = next_op_id_++;
        MediaGateEntry entry;
        entry.op_id = id;
        entry.session_generation = req.session_generation;
        entry.mode_instance = req.mode_instance;
        entry.origin_tick = req.origin_tick;
        entry.kind = req.kind;
        entry.name = std::move(req.name);
        entry.requires_feedback = req.requires_feedback;
        entry.feedback_supplied = false;
        entry.cinematic_rate_locked = req.cinematic_rate_locked;
        active_gates_.push_back(std::move(entry));

        ++stats_.gates_opened;
        const auto active_now = static_cast<uint64_t>(active_gates_.size());
        if (active_now > stats_.peak_active_gates) stats_.peak_active_gates = active_now;
    }
    if (epoch_advanced) cv_.notify_all();
    return id;
}

bool MediaGateFence::has_active_gate(uint64_t session_generation, uint64_t mode_instance) const {
    std::lock_guard<std::mutex> lk(mu_);
    return has_active_gate_locked(session_generation, mode_instance);
}

size_t MediaGateFence::active_gate_count() const {
    std::lock_guard<std::mutex> lk(mu_);
    return active_gates_.size();
}

std::vector<MediaGateEntry> MediaGateFence::active_gates() const {
    std::lock_guard<std::mutex> lk(mu_);
    return active_gates_;
}

size_t MediaGateFence::pending_reserved_feedback_count() const {
    std::lock_guard<std::mutex> lk(mu_);
    return ready_feedback_.size();
}

bool MediaGateFence::cinematic_rate_locked() const {
    std::lock_guard<std::mutex> lk(mu_);
    return cinematic_rate_locked_;
}

bool MediaGateFence::supply_feedback(MediaGateOpId op_id, uint64_t session_generation, uint64_t mode_instance,
                                     commands::EventData feedback_event) {
    if (cancelled_.load(std::memory_order_acquire)) return false;
    std::lock_guard<std::mutex> lk(mu_);
    if (cancelled_.load(std::memory_order_acquire)) return false;

    std::vector<MediaGateEntry>::iterator it;
    if (find_gate_locked(op_id, session_generation, mode_instance, it) != MediaGateAckStatus::Acknowledged) {
        return false;
    }
    return record_feedback_locked(*it, std::move(feedback_event));
}

MediaGateAckStatus MediaGateFence::acknowledge(MediaGateOpId op_id, uint64_t session_generation,
                                               uint64_t mode_instance) {
    if (cancelled_.load(std::memory_order_acquire)) return MediaGateAckStatus::Cancelled;
    bool notify = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (cancelled_.load(std::memory_order_acquire)) return MediaGateAckStatus::Cancelled;

        std::vector<MediaGateEntry>::iterator it;
        const MediaGateAckStatus status = find_gate_locked(op_id, session_generation, mode_instance, it);
        if (status != MediaGateAckStatus::Acknowledged) return status;
        if (it->requires_feedback && !it->feedback_supplied) {
            ++stats_.rejected_missing_feedback;
            return MediaGateAckStatus::MissingRequiredFeedback;
        }
        notify = finish_ack_locked(it, session_generation, mode_instance);
    }
    if (notify) cv_.notify_all();
    return MediaGateAckStatus::Acknowledged;
}

MediaGateAckStatus MediaGateFence::supply_feedback_and_ack(MediaGateOpId op_id, uint64_t session_generation,
                                                           uint64_t mode_instance,
                                                           commands::EventData feedback_event) {
    if (cancelled_.load(std::memory_order_acquire)) return MediaGateAckStatus::Cancelled;
    bool notify = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (cancelled_.load(std::memory_order_acquire)) return MediaGateAckStatus::Cancelled;

        std::vector<MediaGateEntry>::iterator it;
        const MediaGateAckStatus status = find_gate_locked(op_id, session_generation, mode_instance, it);
        if (status != MediaGateAckStatus::Acknowledged) return status;
        (void)record_feedback_locked(*it, std::move(feedback_event));
        notify = finish_ack_locked(it, session_generation, mode_instance);
    }
    if (notify) cv_.notify_all();
    return MediaGateAckStatus::Acknowledged;
}

void MediaGateFence::drain_reserved_feedback(std::vector<MediaGateFeedback>& out) {
    std::lock_guard<std::mutex> lk(mu_);
    drain_reserved_feedback_locked(out);
}

void MediaGateFence::poll_state(uint64_t session_generation, uint64_t mode_instance,
                                std::vector<MediaGateFeedback>& out_drained, bool& out_held,
                                bool& out_cinematic_locked) {
    std::lock_guard<std::mutex> lk(mu_);
    drain_reserved_feedback_locked(out_drained);
    out_held = has_active_gate_locked(session_generation, mode_instance);
    out_cinematic_locked = cinematic_rate_locked_;
}

void MediaGateFence::retire_mode(uint64_t new_generation, uint64_t new_mode_instance) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        retire_prior_epoch_locked(new_generation, new_mode_instance);
    }
    cv_.notify_all();
}

void MediaGateFence::request_cancel() {
    cancelled_.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(mu_);
    }
    cv_.notify_all();
}

void MediaGateFence::clear_cancel() {
    std::lock_guard<std::mutex> lk(mu_);
    cancelled_.store(false, std::memory_order_release);
}

bool MediaGateFence::cancel_requested() const noexcept { return cancelled_.load(std::memory_order_acquire); }

MediaGateWaitResult MediaGateFence::wait_until_clear(uint64_t session_generation, uint64_t mode_instance,
                                                     uint32_t timeout_ms) {
    std::unique_lock<std::mutex> lk(mu_);
    const auto is_ready = [&]() noexcept {
        if (cancelled_.load(std::memory_order_acquire)) return true;
        if (has_active_epoch_ &&
            (active_generation_ != session_generation || active_mode_instance_ != mode_instance)) {
            return true;
        }
        return !has_active_gate_locked(session_generation, mode_instance);
    };

    if (!is_ready() && timeout_ms > 0) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        cv_.wait_until(lk, deadline, is_ready);
    }

    if (cancelled_.load(std::memory_order_acquire)) {
        ++stats_.cancelled_waits;
        return MediaGateWaitResult::Cancelled;
    }
    if (has_active_epoch_ && (active_generation_ != session_generation || active_mode_instance_ != mode_instance)) {
        return MediaGateWaitResult::GenerationRetired;
    }
    if (!has_active_gate_locked(session_generation, mode_instance)) return MediaGateWaitResult::Clear;
    return MediaGateWaitResult::TimedOut;
}

MediaGateStats MediaGateFence::stats() const {
    std::lock_guard<std::mutex> lk(mu_);
    return stats_;
}

commands::EventData make_movie_done_feedback(std::string_view movie_name) {
    sim::StoryUiNotification n;
    n.kind = sim::StoryUiEvent::MovieDone;
    n.name = std::string(movie_name);
    return story_ui_event(n);
}

commands::EventData make_speech_done_feedback(std::string_view speech_name, bool tactical) {
    sim::StoryUiNotification n;
    n.kind = sim::StoryUiEvent::SpeechDone;
    n.name = std::string(speech_name);
    n.tactical = tactical;
    return story_ui_event(n);
}

bool admit_reserved_media_feedback(GameSession& session, const MediaGateFeedback& feedback) {
    if (!session.started()) return false;
    return session.submit(feedback.event).ok();
}

MediaGatePollResult poll_with_media_gate(
    SimGatePoller& poller, MediaGateFence& fence, uint64_t session_generation, uint64_t mode_instance,
    uint32_t now_ms, const SimGateInput& base_input,
    const std::function<void(const MediaGateFeedback&)>& admit_reserved_feedback,
    const std::function<SimGatePoller::ControlPollState()>& service_controls,
    const std::function<bool(uint64_t& tick_after)>& run_one_tick) {
    MediaGatePollResult out;

    // 1. Atomically drain reserved gate feedback and snapshot gate/cinematic state under one lock
    //    so a concurrent supply_feedback_and_ack cannot clear the gate after draining.
    std::vector<MediaGateFeedback> drained;
    bool gated = false;
    bool cinematic_locked = false;
    fence.poll_state(session_generation, mode_instance, drained, gated, cinematic_locked);
    out.reserved_feedback_drained = static_cast<uint32_t>(drained.size());
    if (admit_reserved_feedback) {
        for (const MediaGateFeedback& fb : drained) admit_reserved_feedback(fb);
    }

    // 2. Hold ticking (SimHold::Movie) while any gating op is open for (session_generation, mode_instance),
    //    while still letting SimGatePoller service queued controls.
    out.held_by_media_gate = gated;
    out.cinematic_rate_locked = cinematic_locked;

    SimGateInput eff = base_input;
    if (gated) eff.movie_pauses_game = true;
    out.poll = poller.poll(now_ms, eff, service_controls, run_one_tick);
    return out;
}

}  // namespace alamo::game
