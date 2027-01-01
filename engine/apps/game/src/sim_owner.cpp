#include "alamo/game/sim_owner.hpp"
#include "alamo/game/campaign_poll.hpp"
#include "alamo/game/media_gate.hpp"

#include <algorithm>
#ifdef _WIN32
#include <windows.h>
#endif
#include <chrono>
#include <cstdio>

#include "alamo/core/heartbeat.hpp"
#include "alamo/core/profile.hpp"
#include "alamo/sim/pacing.hpp"
#include "alamo/sim/sim_host.hpp"

namespace alamo::game {

namespace {
double ns_to_ms(int64_t ns) noexcept { return static_cast<double>(ns) / 1e6; }
}  // namespace

SimOwner::~SimOwner() { join(); }

bool SimOwner::start(SimOwnerConfig cfg, SimOwnerHooks hooks, std::string* err) {
    join();
    if (!cfg.data || !cfg.sim_js) {
        if (err) *err = "SimOwner: data and sim_js are required";
        return false;
    }
    if (cfg.queue_capacity == 0) cfg.queue_capacity = 1;

    // #1909 (10s) check 4: disable shared tick profiling by default unless isolated per-workload profiling (#1918)
    // is explicitly opted in by the caller.
    if (!cfg.allow_isolated_profile) {
        profile::stop();
        if (profile::enabled()) {
            if (err) *err = "SimOwner: shared tick profiler could not be disabled";
            return false;
        }
    }

    {
        std::lock_guard<std::mutex> lk(mu_);
        cfg_ = std::move(cfg);
        hooks_ = std::move(hooks);
        stop_requested_.store(false, std::memory_order_release);
#ifdef _WIN32
        if (!stop_event_) stop_event_.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (stop_event_) ResetEvent(stop_event_.get());
        if (!wake_event_) wake_event_.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
        if (wake_event_) ResetEvent(wake_event_.get());
#endif
        holding_tick_.store(false, std::memory_order_release);
        startup_done_ = false;
        startup_ok_ = false;
        run_released_ = !cfg_.start_paused;
        initial_capture_requested_ = false;
        initial_capture_done_ = !cfg_.skip_initial_capture;
        initial_capture_ok_ = true;
        initial_capture_err_.clear();
        tick_hold_flag_ = false;
        gate_hold_flag_ = false;
        park_requested_ = false;
        parked_ = false;
        loaded_different_data_ = false;
        running_ = true;
        completed_ = false;
        failed_ = false;
        t0_ns_ = profile::now_ns();
        owner_tid_ = {};
        error_.clear();
        ticks_completed_ = 0;
        final_frame_ = 0;
        pending_ops_.clear();
        queue_.clear();
        latest_.reset();
        timings_.clear();
        crc_log_ = {};
        loaded_save_ = {};
    }

    if (cfg_.campaign_poll) {
        cfg_.campaign_poll->set_wake_callback([this] { wake(); });
    }

    thread_ = std::thread([this] { thread_main(); });

    bool ok = false;
    std::string start_err;
    {
        std::unique_lock<std::mutex> lk(mu_);
        cv_.wait(lk, [this] { return startup_done_; });
        ok = startup_ok_;
        start_err = error_;
    }
    if (!ok) {
        join();
        if (err) *err = start_err;
        return false;
    }
    return true;
}

bool SimOwner::trigger_initial_capture(std::string* err) {
    std::unique_lock<std::mutex> lk(mu_);
    if (!running_ || run_released_ || failed_ || stop_requested_.load(std::memory_order_acquire)) {
        if (err) *err = error_.empty() ? (run_released_ ? "SimOwner: run already released" : "SimOwner: not running") : error_;
        return false;
    }
    initial_capture_requested_ = true;
    initial_capture_done_ = false;
    initial_capture_ok_ = false;
    initial_capture_err_.clear();
    cv_.notify_all();
    cv_.wait(lk, [this] {
        return initial_capture_done_ || !running_ || stop_requested_.load(std::memory_order_acquire);
    });
    if (!initial_capture_ok_) {
        if (err) *err = initial_capture_err_.empty() ? error_ : initial_capture_err_;
        return false;
    }
    return true;
}

void SimOwner::begin_run(int64_t t0_ns) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        t0_ns_ = t0_ns > 0 ? t0_ns : profile::now_ns();
        run_released_ = true;
    }
    cv_.notify_all();
}

void SimOwner::set_tick_hold(bool held) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        tick_hold_flag_ = held;
        signal_wake_locked();
    }
    cv_.notify_all();
}

void SimOwner::set_gate_hold(bool held) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        gate_hold_flag_ = held;
        signal_wake_locked();
    }
    cv_.notify_all();
}

void SimOwner::wake() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        signal_wake_locked();
    }
    cv_.notify_all();
}

void SimOwner::signal_wake_locked() {
#ifdef _WIN32
    if (wake_event_) SetEvent(wake_event_.get());
#endif
}

bool SimOwner::enqueue_session_op(std::function<void(GameSession&)> op, std::function<void()> on_cancel) {
    if (!op) return false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!running_ || stop_requested_.load(std::memory_order_acquire)) return false;
        pending_ops_.push_back(OwnerOp{std::move(op), std::move(on_cancel)});
        signal_wake_locked();
    }
    cv_.notify_all();
    return true;
}

bool SimOwner::park(uint32_t timeout_ms) {
    std::unique_lock<std::mutex> lk(mu_);
    if (!running_ || stop_requested_.load(std::memory_order_acquire)) return false;
    park_requested_ = true;
    if (parked_) {
        signal_wake_locked();
        cv_.notify_all();
        return true;
    }
    signal_wake_locked();
    cv_.notify_all();
    const auto ready = [this] {
        return parked_ || !running_ || stop_requested_.load(std::memory_order_acquire);
    };
    if (timeout_ms == 0) {
        cv_.wait(lk, ready);
    } else {
        cv_.wait_for(lk, std::chrono::milliseconds(timeout_ms), ready);
    }
    if (!parked_ || !running_ || stop_requested_.load(std::memory_order_acquire)) {
        park_requested_ = false;
        signal_wake_locked();
        cv_.notify_all();
        return false;
    }
    return true;
}

void SimOwner::resume_parked() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        park_requested_ = false;
        signal_wake_locked();
    }
    cv_.notify_all();
}

bool SimOwner::is_parked() const {
    std::lock_guard<std::mutex> lk(mu_);
    return parked_;
}

bool SimOwner::loaded_different_data() const {
    std::lock_guard<std::mutex> lk(mu_);
    return loaded_different_data_;
}

void SimOwner::drain_pending_ops(GameSession& session) {
    while (true) {
        OwnerOp item;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (stop_requested_.load(std::memory_order_acquire) || pending_ops_.empty()) break;
            item = std::move(pending_ops_.front());
            pending_ops_.pop_front();
        }
        diagnostics::Work busy;
        if (item.op) item.op(session);
    }
}

void SimOwner::cancel_pending_ops() {
    std::deque<OwnerOp> cancelled;
    {
        std::lock_guard<std::mutex> lk(mu_);
        cancelled.swap(pending_ops_);
    }
    for (auto& item : cancelled) {
        if (item.on_cancel) item.on_cancel();
    }
}

bool SimOwner::service_park_if_requested(GameSession& session, bool& have_rt_tick) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!park_requested_ || stop_requested_.load(std::memory_order_acquire)) return false;
    }

    // Quiesce the tactical AI lane while preserving logical collect timing:
    // lane_sync() joins the AI worker and reclaims Lua VMs onto the owner thread without
    // calling lane_collect(), so zero jobs run while parked and resume_parked() collects
    // the exact same AI batch on the next tick.
    session.sync_ai_lane();

    bool entered_park = false;
    while (true) {
        bool do_ops = false;
        {
            std::unique_lock<std::mutex> lk(mu_);
            if (!entered_park) {
                if (!park_requested_ || stop_requested_.load(std::memory_order_acquire)) {
                    return false;
                }
                parked_ = true;
                entered_park = true;
                cv_.notify_all();
            }
            if (!park_requested_ || stop_requested_.load(std::memory_order_acquire)) {
                parked_ = false;
                cv_.notify_all();
                break;
            }
            if (!pending_ops_.empty()) {
                do_ops = true;
            } else {
                cv_.wait(lk, [this] {
                    return !park_requested_ || !pending_ops_.empty() ||
                           stop_requested_.load(std::memory_order_acquire);
                });
                if (!park_requested_ || stop_requested_.load(std::memory_order_acquire)) {
                    parked_ = false;
                    cv_.notify_all();
                    break;
                }
                if (!pending_ops_.empty()) {
                    do_ops = true;
                }
            }
        }
        if (do_ops) {
            drain_pending_ops(session);
        }
    }

    have_rt_tick = false;
    return true;
}

void SimOwner::request_stop() {
    MediaGateFence* gate = nullptr;
    std::deque<OwnerOp> cancelled;
    {
        std::lock_guard<std::mutex> lk(mu_);
        stop_requested_.store(true, std::memory_order_release);
#ifdef _WIN32
        if (stop_event_) SetEvent(stop_event_.get());
#endif
        signal_wake_locked();
        tick_hold_flag_ = false;
        gate_hold_flag_ = false;
        park_requested_ = false;
        run_released_ = true;
        if (running_) gate = cfg_.media_gate;
        cancelled.swap(pending_ops_);
    }
    if (gate) gate->request_cancel();
    cv_.notify_all();
    for (auto& item : cancelled) {
        if (item.on_cancel) item.on_cancel();
    }
}

void SimOwner::join() {
    if (thread_.joinable()) {
        request_stop();
        thread_.join();
    }
    CampaignPollChannel* poll = nullptr;
    {
        std::lock_guard<std::mutex> lk(mu_);
        cfg_.media_gate = nullptr;
        poll = cfg_.campaign_poll;
        cfg_.campaign_poll = nullptr;
    }
    if (poll) poll->set_wake_callback({});
}

std::shared_ptr<const SimOwnerPublication> SimOwner::pop_publication() {
    std::shared_ptr<const SimOwnerPublication> out;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (queue_.empty()) return nullptr;
        out = std::move(queue_.front());
        queue_.pop_front();
    }
    cv_.notify_all();
    return out;
}

std::shared_ptr<const SimOwnerPublication> SimOwner::latest_publication() const {
    std::lock_guard<std::mutex> lk(mu_);
    return latest_;
}

std::shared_ptr<const SimOwnerPublication> SimOwner::wait_publication(uint64_t min_seq, uint32_t timeout_ms) {
    std::unique_lock<std::mutex> lk(mu_);
    const auto ready = [&] {
        return (latest_ && latest_->timing.sequence >= min_seq) || !running_ || failed_ ||
               stop_requested_.load(std::memory_order_acquire);
    };
    if (timeout_ms == 0) cv_.wait(lk, ready);
    else cv_.wait_for(lk, std::chrono::milliseconds(timeout_ms), ready);
    return latest_;
}

size_t SimOwner::queued_count() const {
    std::lock_guard<std::mutex> lk(mu_);
    return queue_.size();
}

bool SimOwner::running() const {
    std::lock_guard<std::mutex> lk(mu_);
    return running_;
}

bool SimOwner::completed() const {
    std::lock_guard<std::mutex> lk(mu_);
    return completed_;
}

bool SimOwner::failed() const {
    std::lock_guard<std::mutex> lk(mu_);
    return failed_;
}

std::string SimOwner::error() const {
    std::lock_guard<std::mutex> lk(mu_);
    return error_;
}

std::thread::id SimOwner::owner_thread_id() const {
    std::lock_guard<std::mutex> lk(mu_);
    return owner_tid_;
}

uint64_t SimOwner::ticks_completed() const {
    std::lock_guard<std::mutex> lk(mu_);
    return ticks_completed_;
}

uint64_t SimOwner::final_frame() const {
    std::lock_guard<std::mutex> lk(mu_);
    return final_frame_;
}

std::vector<SimOwnerTiming> SimOwner::tick_timings() const {
    std::lock_guard<std::mutex> lk(mu_);
    return timings_;
}

bool SimOwner::publish_locked_or_wait(std::shared_ptr<SimOwnerPublication> pub, bool is_initial) {
    const int64_t t_pub_start = profile::now_ns();
    const auto commit_locked = [&](std::shared_ptr<SimOwnerPublication> p) {
        const int64_t t_pub_end = profile::now_ns();
        p->timing.publish_end_ns = t_pub_end;
        p->timing.publish_ms = ns_to_ms(t_pub_end - t_pub_start);
        p->timing.total_ms = ns_to_ms(t_pub_end - p->timing.start_ns);
        p->timing.queue_depth = queue_.size() + 1;
        std::shared_ptr<const SimOwnerPublication> frozen = std::move(p);
        queue_.push_back(frozen);
        latest_ = std::move(frozen);
        if (!is_initial) {
            ticks_completed_ = latest_->timing.tick;  // with latest_, so that who sees the tick sees it counted
            final_frame_ = latest_->timing.sim_frame;
            timings_.push_back(latest_->timing);
            const size_t keep = cfg_.keep_tick_timings;  // #2059: bounded in live play (30 records a second, for hours)
            if (keep > 0 && timings_.size() >= 2 * keep)
                timings_.erase(timings_.begin(), timings_.end() - static_cast<std::ptrdiff_t>(keep));
        }
        cv_.notify_all();
    };
    if (!is_initial && cfg_.block_when_full) {
        bool notified_hook = false;
        while (true) {
            {
                std::unique_lock<std::mutex> lk(mu_);
                if (stop_requested_.load(std::memory_order_acquire)) return false;
                if (queue_.size() < cfg_.queue_capacity) {
                    commit_locked(std::move(pub));
                    return true;
                }
            }
            if (!notified_hook && hooks_.on_publish_blocked) {
                notified_hook = true;
                hooks_.on_publish_blocked(pub->timing.tick);
            }
            std::unique_lock<std::mutex> lk(mu_);
            diagnostics::Work idle(false);
            cv_.wait(lk, [this] {
                return stop_requested_.load(std::memory_order_acquire) || queue_.size() < cfg_.queue_capacity;
            });
            if (stop_requested_.load(std::memory_order_acquire)) return false;
        }
    }

    std::lock_guard<std::mutex> lk(mu_);
    if (!is_initial && stop_requested_.load(std::memory_order_acquire)) return false;
    while (queue_.size() >= cfg_.queue_capacity) {
        carry_dropped_publication(*pub, *queue_.front());
        queue_.pop_front();
    }
    commit_locked(std::move(pub));
    return true;
}

void SimOwner::thread_main() {
    diagnostics::WatchThread watch(diagnostics::ThreadRole::Simulation);
    const profile::WorkloadScope sim_workload(profile::Workload::Simulation);
    {
        std::lock_guard<std::mutex> lk(mu_);
        owner_tid_ = std::this_thread::get_id();
    }

    auto fail_startup = [this](std::string msg) {
        std::deque<OwnerOp> cancelled;
        {
            std::lock_guard<std::mutex> lk(mu_);
            error_ = std::move(msg);
            failed_ = true;
            startup_ok_ = false;
            startup_done_ = true;
            running_ = false;
            parked_ = false;
            cancelled.swap(pending_ops_);
            cv_.notify_all();
        }
        for (auto& item : cancelled) {
            if (item.on_cancel) item.on_cancel();
        }
    };

    // 1. Construct and start/restore GameSession strictly on the owner thread.
    std::unique_ptr<GameSession> session;
    std::string err;
    if (!cfg_.save_path.empty()) {
        SaveFile sf;
        bool different_data = false;
        session = load_game(*cfg_.data, *cfg_.sim_js, cfg_.save_path, &err, cfg_.replay, cfg_.record, &sf,
                            cfg_.allow_different_data, &different_data, cfg_.story_text);
        if (!session) {
            {
                std::lock_guard<std::mutex> lk(mu_);
                loaded_different_data_ = different_data;
            }
            fail_startup(err.empty() ? "SimOwner: load_game failed" : std::move(err));
            return;
        }
        {
            std::lock_guard<std::mutex> lk(mu_);
            loaded_different_data_ = session->loaded_with_different_data();
        }
        loaded_save_ = std::move(sf);
    } else {
        session = std::make_unique<GameSession>(*cfg_.data, *cfg_.sim_js, cfg_.spec, cfg_.story_text);
        std::vector<std::string> diag;
        if (!session->start(&diag, cfg_.replay, cfg_.record)) {
            for (size_t i = 0; i < diag.size(); ++i) err += (i ? "; " : "") + diag[i];
            session.reset();  // destroy partial session strictly on owner thread
            fail_startup(err.empty() ? "SimOwner: GameSession::start failed" : std::move(err));
            return;
        }
        for (const std::string& d : diag) std::printf("  session: %s\n", d.c_str());  // as App::session_started
    }

    session->bind_owner_thread(std::this_thread::get_id());
    session->set_assert_on_live_read_violation(true);
    if (cfg_.crc_cadence > 0) session->host().set_crc_cadence(cfg_.crc_cadence);

    if (hooks_.on_session_ready) {
        std::string ready_err;
        if (!hooks_.on_session_ready(*session, ready_err)) {
            session.reset();
            fail_startup(ready_err.empty() ? "SimOwner: on_session_ready failed" : std::move(ready_err));
            return;
        }
    }

    bool prev_in_battle = session->in_battle();
    uint64_t active_mode = session->active_mode_instance();
    bool pending_mode_discontinuity = false;
    if (cfg_.campaign_poll) {
        cfg_.campaign_poll->set_active_epoch(cfg_.session_generation, static_cast<uint32_t>(active_mode));
    }

    const auto run_initial_capture = [&](std::string& cap_err_out) -> bool {
        auto pub = std::make_shared<SimOwnerPublication>();
        pub->discontinuity = true;
        pub->in_battle = session->in_battle();
        pub->mode_instance = session->active_mode_instance();
        pub->timing.sequence = 0;
        pub->timing.tick = 0;
        pub->timing.sim_frame = session->host().frame();
        pub->timing.start_ns = profile::now_ns();
        pub->timing.scheduled_ns = pub->timing.start_ns;
        pub->timing.logic_end_ns = pub->timing.start_ns;
        if (hooks_.capture_fn) {
            size_t cap_bytes = 0;
            std::shared_ptr<const void> payload;
            if (!hooks_.capture_fn(*session, *cfg_.sim_js, 0, payload, cap_bytes, cap_err_out)) return false;
            pub->payload = std::move(payload);
            pub->timing.copy_bytes = cap_bytes;
        }
        pub->timing.capture_end_ns = profile::now_ns();
        pub->timing.capture_ms = ns_to_ms(pub->timing.capture_end_ns - pub->timing.logic_end_ns);
        publish_locked_or_wait(std::move(pub), true);
        return true;
    };

    // 2. Initial capture (seq 0) before exposing startup completion unless deferred until view tables are built.
    if (!cfg_.skip_initial_capture) {
        std::string cap_err;
        if (!run_initial_capture(cap_err)) {
            session.reset();
            fail_startup(cap_err.empty() ? "SimOwner: initial capture failed" : std::move(cap_err));
            return;
        }
    }

    {
        std::lock_guard<std::mutex> lk(mu_);
        startup_ok_ = true;
        startup_done_ = true;
        final_frame_ = session->host().frame();
        cv_.notify_all();
    }

    // 3. Optional start_paused gate (e.g. benchmark 60-frame settling phase), servicing deferred initial capture.
    bool init_capture_failed = false;
    while (cfg_.start_paused && !stop_requested_.load(std::memory_order_acquire)) {
        bool do_init_cap = false;
        bool do_ops = false;
        bool do_park = false;
        {
            std::unique_lock<std::mutex> lk(mu_);
            cv_.wait(lk, [this] {
                return run_released_ || initial_capture_requested_ || !pending_ops_.empty() || park_requested_ ||
                       stop_requested_.load(std::memory_order_acquire);
            });
            if (stop_requested_.load(std::memory_order_acquire)) break;
            if (!pending_ops_.empty()) {
                do_ops = true;
            } else if (park_requested_) {
                do_park = true;
            } else if (initial_capture_requested_) {
                initial_capture_requested_ = false;
                do_init_cap = true;
            } else if (run_released_) {
                break;
            }
        }
        if (do_ops) {
            drain_pending_ops(*session);
            continue;
        }
        if (do_park) {
            bool dummy_rt = false;
            service_park_if_requested(*session, dummy_rt);
            continue;
        }
        if (do_init_cap) {
            std::string cap_err;
            const bool ok = run_initial_capture(cap_err);
            std::lock_guard<std::mutex> lk(mu_);
            initial_capture_ok_ = ok;
            initial_capture_err_ = cap_err;
            initial_capture_done_ = true;
            if (!ok) {
                error_ = cap_err.empty() ? "SimOwner: deferred initial capture failed" : cap_err;
                failed_ = true;
                init_capture_failed = true;
            }
            cv_.notify_all();
            if (!ok) break;
        }
    }

    // 4. Simulation tick loop.
#ifdef _WIN32
    const unique_handle pacing_timer(
        CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS));
#endif
    uint64_t ticks = 0;
    uint64_t seq = 0;
    bool have_rt_tick = false;
    uint32_t last_rt_ms = 0;
    uint32_t fast_clock_ms = 0;
    size_t fast_poll_budget = 0;
    uint64_t fast_poll_frame_id = 0;
    int64_t next_scheduled_ns = 0;
    const auto next_fast_clock_ms = [&]() -> uint32_t {
        fast_clock_ms += std::max<uint32_t>(34u, session->host().pacing().period_ms());
        return fast_clock_ms;
    };
    const auto stop_pred = [this]() { return stop_requested_.load(std::memory_order_acquire); };
    const auto sync_mode_transition = [&]() {
        const bool now_in_battle = session->in_battle();
        const uint64_t now_mode = session->active_mode_instance();
        if (now_in_battle == prev_in_battle && now_mode == active_mode) return;
        prev_in_battle = now_in_battle;
        active_mode = now_mode;
        have_rt_tick = false;
        fast_poll_budget = 0;
        pending_mode_discontinuity = true;
        if (cfg_.campaign_poll) {
            cfg_.campaign_poll->set_active_epoch(cfg_.session_generation, static_cast<uint32_t>(now_mode));
        }
        if (cfg_.media_gate) {
            cfg_.media_gate->retire_mode(cfg_.session_generation, now_mode);
        }
    };
    sync_mode_transition();

    while (!init_capture_failed && !stop_requested_.load(std::memory_order_acquire)) {
        if (cfg_.max_ticks > 0 && ticks >= cfg_.max_ticks) {
            std::lock_guard<std::mutex> lk(mu_);
            completed_ = true;
            break;
        }
        if (!cfg_.allow_isolated_profile && profile::enabled()) {
            std::lock_guard<std::mutex> lk(mu_);
            error_ = "SimOwner: shared tick profiler was enabled while dedicated owner was running";
            failed_ = true;
            break;
        }

        drain_pending_ops(*session);
        sync_mode_transition();
        if (stop_requested_.load(std::memory_order_acquire)) break;
        if (service_park_if_requested(*session, have_rt_tick)) {
            sync_mode_transition();
            fast_poll_budget = 0;
            if (cfg_.campaign_poll) cfg_.campaign_poll->reset_schedule();
        }
        if (stop_requested_.load(std::memory_order_acquire)) break;

        const uint64_t next_tick = ticks + 1;
        bool was_held = false;

        // Deliberate per-tick hook barrier (used by 10s / 11a held-tick tests).
        if (hooks_.on_before_tick) {
            holding_tick_.store(true, std::memory_order_release);
            hooks_.on_before_tick(next_tick, stop_pred);
            holding_tick_.store(false, std::memory_order_release);
            if (stop_requested_.load(std::memory_order_acquire)) break;
        }

        // Configured timed hold at a specific tick (used by 11a held-tick camera responsiveness).
        if (cfg_.hold_tick > 0 && next_tick == cfg_.hold_tick && cfg_.hold_ms > 0) {
            was_held = true;
            holding_tick_.store(true, std::memory_order_release);
            std::unique_lock<std::mutex> lk(mu_);
            cv_.wait_for(lk, std::chrono::milliseconds(cfg_.hold_ms),
                         [this] { return stop_requested_.load(std::memory_order_acquire); });
            holding_tick_.store(false, std::memory_order_release);
            if (stop_requested_.load(std::memory_order_acquire)) break;
        }

        // Dynamic hold flag (set_tick_hold).
        {
            bool entered_hold = false;
            while (!stop_requested_.load(std::memory_order_acquire)) {
                bool do_ops = false;
                bool do_park = false;
                {
                    std::unique_lock<std::mutex> lk(mu_);
                    if (!held_locked()) break;
                    if (!entered_hold) {
                        entered_hold = true;
                        was_held = true;
                        holding_tick_.store(true, std::memory_order_release);
                    }
                    cv_.wait(lk, [this] {
                        return !held_locked() || !pending_ops_.empty() || park_requested_ ||
                               stop_requested_.load(std::memory_order_acquire);
                    });
                    if (stop_requested_.load(std::memory_order_acquire)) break;
                    if (!pending_ops_.empty()) {
                        do_ops = true;
                    } else if (park_requested_) {
                        do_park = true;
                    }
                }
                if (do_ops) {
                    drain_pending_ops(*session);
                } else if (do_park) {
                    service_park_if_requested(*session, have_rt_tick);
                }
            }
            if (entered_hold) {
                holding_tick_.store(false, std::memory_order_release);
                fast_poll_budget = 0;
            }
            if (stop_requested_.load(std::memory_order_acquire)) break;
        }

        // #1927 (13b): wait on any active tick-gating media fence and admit reserved feedback before the next tick.
        if (cfg_.media_gate) {
            const uint64_t gate_mode = (cfg_.campaign_poll != nullptr || cfg_.mode_instance == 0)
                                           ? session->active_mode_instance()
                                           : cfg_.mode_instance;
            if (cfg_.media_gate->has_active_gate(cfg_.session_generation, gate_mode) &&
                !stop_requested_.load(std::memory_order_acquire)) {
                was_held = true;
                holding_tick_.store(true, std::memory_order_release);
                bool gate_cancelled = false;
                bool mode_changed_in_gate = false;
                while (!stop_requested_.load(std::memory_order_acquire)) {
                    drain_pending_ops(*session);
                    sync_mode_transition();
                    if (service_park_if_requested(*session, have_rt_tick)) {
                        sync_mode_transition();
                        if (cfg_.campaign_poll) cfg_.campaign_poll->reset_schedule();
                    }
                    if (stop_requested_.load(std::memory_order_acquire)) break;
                    if ((cfg_.campaign_poll != nullptr || cfg_.mode_instance == 0) &&
                        session->active_mode_instance() != gate_mode) {
                        mode_changed_in_gate = true;
                        break;
                    }
                    const MediaGateWaitResult wr =
                        cfg_.media_gate->wait_until_clear(cfg_.session_generation, gate_mode, 50);
                    if (wr == MediaGateWaitResult::Clear) break;
                    if (wr == MediaGateWaitResult::Cancelled || wr == MediaGateWaitResult::GenerationRetired) {
                        gate_cancelled = true;
                        break;
                    }
                }
                holding_tick_.store(false, std::memory_order_release);
                fast_poll_budget = 0;
                if (mode_changed_in_gate) continue;
                if (gate_cancelled || stop_requested_.load(std::memory_order_acquire)) break;
            }
            if (cfg_.media_gate->cancel_requested()) break;
            std::vector<MediaGateFeedback> gate_fb;
            cfg_.media_gate->drain_reserved_feedback(gate_fb);
            for (const MediaGateFeedback& fb : gate_fb) {
                if (fb.session_generation == cfg_.session_generation && fb.mode_instance == gate_mode) {
                    admit_reserved_media_feedback(*session, fb);
                }
            }
        }

        // Campaign poll-driven pacing (#1937 19a.1) when in galactic campaign, or tactical 30 Hz WaitableTimer pacing.
        uint32_t now_ms = 0;
        int64_t scheduled_ns = profile::now_ns();
        bool use_campaign_poll = (cfg_.campaign_poll != nullptr && !session->in_battle());
        PollDecision poll_decision{};
        if (use_campaign_poll) {
            bool fired_pacing_hook = false;
            bool fast_burst_tick = false;
            if (cfg_.fast_clock && fast_poll_budget > 0) {
                if (cfg_.campaign_poll->has_pending_reset() || session->paused() ||
                    session->stopped()) {
                    fast_poll_budget = 0;
                } else {
                    std::lock_guard<std::mutex> lk(mu_);
                    if (queue_.size() < cfg_.queue_capacity && !held_locked() && !park_requested_ &&
                        pending_ops_.empty()) {
                        --fast_poll_budget;
                        fast_burst_tick = true;
                        poll_decision = PollDecision{true, 0, fast_poll_frame_id};
                        now_ms = next_fast_clock_ms();
                        scheduled_ns = profile::now_ns();
                    } else {
                        fast_poll_budget = 0;
                    }
                }
            }
            while (!fast_burst_tick && !stop_requested_.load(std::memory_order_acquire)) {
                drain_pending_ops(*session);
                sync_mode_transition();
                if (stop_requested_.load(std::memory_order_acquire)) break;
                if (service_park_if_requested(*session, have_rt_tick)) {
                    sync_mode_transition();
                    if (cfg_.campaign_poll) cfg_.campaign_poll->reset_schedule();
                    if (stop_requested_.load(std::memory_order_acquire)) break;
                }
                if (session->in_battle()) {
                    use_campaign_poll = false;
                    break;
                }
                {
                    std::lock_guard<std::mutex> lk(mu_);
                    if (held_locked()) break;
                }
                if (cfg_.media_gate &&
                    cfg_.media_gate->has_active_gate(cfg_.session_generation, session->active_mode_instance())) {
                    break;
                }
                poll_decision = cfg_.campaign_poll->drain_next_decision();
                if (poll_decision.should_tick) {
                    if (cfg_.fast_clock) {
                        now_ms = next_fast_clock_ms();
                        fast_poll_budget = cfg_.queue_capacity > 1 ? cfg_.queue_capacity - 1 : 0;
                        fast_poll_frame_id = poll_decision.frame_id;
                    } else {
                        now_ms = poll_decision.tick_now_ms;
                    }
                    scheduled_ns = profile::now_ns();
                    break;
                }
                if (!fired_pacing_hook && hooks_.on_pacing_wait) {
                    fired_pacing_hook = true;
                    hooks_.on_pacing_wait(next_tick);
                }
                std::unique_lock<std::mutex> lk(mu_);
                cv_.wait_for(lk, std::chrono::milliseconds(50), [this] {
                    return stop_requested_.load(std::memory_order_acquire) || !pending_ops_.empty() ||
                           park_requested_ || held_locked() ||
                           (cfg_.campaign_poll && cfg_.campaign_poll->has_pending());
                });
            }
            if (stop_requested_.load(std::memory_order_acquire)) break;
            if (use_campaign_poll && !poll_decision.should_tick) continue;
        }
        if (!use_campaign_poll && cfg_.realtime_pacing) {
            if (cfg_.fast_clock) {
                bool fired_pacing_hook = false;
                bool aborted_for_hold = false;
                while (!stop_requested_.load(std::memory_order_acquire)) {
                    drain_pending_ops(*session);
                    sync_mode_transition();
                    if (stop_requested_.load(std::memory_order_acquire)) break;
                    if (service_park_if_requested(*session, have_rt_tick)) {
                        sync_mode_transition();
                        if (cfg_.campaign_poll) cfg_.campaign_poll->reset_schedule();
                        if (stop_requested_.load(std::memory_order_acquire)) break;
                    }
                    if (cfg_.campaign_poll != nullptr && !session->in_battle()) {
                        aborted_for_hold = true;
                        break;
                    }
                    if (cfg_.media_gate &&
                        cfg_.media_gate->has_active_gate(cfg_.session_generation, session->active_mode_instance())) {
                        aborted_for_hold = true;
                        break;
                    }
                    {
                        std::unique_lock<std::mutex> lk(mu_);
                        if (held_locked()) {
                            aborted_for_hold = true;
                            break;
                        }
                        if (queue_.size() < cfg_.queue_capacity) break;
                        if (!fired_pacing_hook && hooks_.on_pacing_wait) {
                            lk.unlock();
                            fired_pacing_hook = true;
                            hooks_.on_pacing_wait(next_tick);
                            continue;
                        }
                        diagnostics::Work idle(false);
                        cv_.wait(lk, [this] {
                            return stop_requested_.load(std::memory_order_acquire) ||
                                   queue_.size() < cfg_.queue_capacity || !pending_ops_.empty() ||
                                   park_requested_ || held_locked();
                        });
                    }
                }
                if (stop_requested_.load(std::memory_order_acquire)) break;
                if (aborted_for_hold) continue;
                now_ms = next_fast_clock_ms();
                scheduled_ns = profile::now_ns();
            } else {
                int64_t t0 = 0;
                {
                    std::lock_guard<std::mutex> lk(mu_);
                    t0 = t0_ns_;
                }
                if (have_rt_tick) {
                    scheduled_ns = next_scheduled_ns;
                    bool fired_pacing_hook = false;
                    while (!stop_requested_.load(std::memory_order_acquire)) {
                        drain_pending_ops(*session);
                        if (stop_requested_.load(std::memory_order_acquire)) break;
                        if (service_park_if_requested(*session, have_rt_tick)) {
                            if (stop_requested_.load(std::memory_order_acquire)) break;
                            const int64_t resume_ns = profile::now_ns();
                            now_ms = static_cast<uint32_t>(std::max<int64_t>(0, (resume_ns - t0) / 1'000'000));
                            scheduled_ns = resume_ns;
                            break;
                        }
                        const uint32_t period = session->host().pacing().period_ms();
                        const int64_t cur_ns = profile::now_ns();
                        const uint32_t cur_ms = static_cast<uint32_t>(std::max<int64_t>(0, (cur_ns - t0) / 1'000'000));
                        const uint32_t elapsed = cur_ms - last_rt_ms;
                        if (elapsed >= period) {
                            now_ms = cur_ms;
                            break;
                        }
                        if (!fired_pacing_hook && hooks_.on_pacing_wait) {
                            fired_pacing_hook = true;
                            hooks_.on_pacing_wait(next_tick);
                        }
                        const int64_t target_ns = t0 + static_cast<int64_t>(last_rt_ms + period) * 1'000'000;
                        const int64_t rem_ns = target_ns - cur_ns;
#ifdef _WIN32
                        if (pacing_timer && stop_event_ && rem_ns > 500'000) {
                            LARGE_INTEGER due{};
                            due.QuadPart = -((rem_ns - 250'000) / 100);  // relative 100 ns units
                            if (SetWaitableTimer(pacing_timer.get(), &due, 0, nullptr, nullptr, FALSE)) {
                                HANDLE handles[3];
                                DWORD count = 0;
                                handles[count++] = stop_event_.get();
                                if (wake_event_) handles[count++] = wake_event_.get();
                                handles[count++] = pacing_timer.get();
                                WaitForMultipleObjects(count, handles, FALSE, INFINITE);
                                continue;
                            }
                        }
                        if (rem_ns > 0 && rem_ns <= 500'000) {
                            std::this_thread::yield();
                            continue;
                        }
                        if (stop_event_ && wake_event_) {
                            const DWORD wait_ms = static_cast<DWORD>(period - elapsed);
                            HANDLE handles[2] = {stop_event_.get(), wake_event_.get()};
                            WaitForMultipleObjects(2, handles, FALSE, wait_ms);
                            continue;
                        }
#endif
                        const uint32_t wait_ms = period - elapsed;
                        std::unique_lock<std::mutex> lk(mu_);
                        cv_.wait_for(lk, std::chrono::milliseconds(wait_ms), [this] {
                            return stop_requested_.load(std::memory_order_acquire) || !pending_ops_.empty() ||
                                   park_requested_;
                        });
                    }
                    if (stop_requested_.load(std::memory_order_acquire)) break;
                } else {
                    const int64_t cur_ns = profile::now_ns();
                    now_ms = static_cast<uint32_t>(std::max<int64_t>(0, (cur_ns - t0) / 1'000'000));
                    scheduled_ns = cur_ns;
                }
            }
        }

        diagnostics::Work busy;
        const int64_t t_start = profile::now_ns();
        const bool ticked = (use_campaign_poll || cfg_.realtime_pacing) ? session->loop_iteration(now_ms) : session->tick();
        if (use_campaign_poll && cfg_.campaign_poll) {
            cfg_.campaign_poll->record_tick_outcome(poll_decision.frame_id, ticked);
        }
        if (!ticked) {
            fast_poll_budget = 0;
            sync_mode_transition();
            if (use_campaign_poll) continue;
            if (cfg_.realtime_pacing) {
                // Pacing not yet due: sleep briefly on cv so stop/ops/park wake immediately. #2063: paused, only an
                // op (Resume, SingleStep, a hold) or stop/park changes that, so wait for one instead of polling.
                idle_passes_.fetch_add(1, std::memory_order_relaxed);
                const auto wait = std::chrono::milliseconds(session->stopped() ? 250 : 1);
                std::unique_lock<std::mutex> lk(mu_);
                diagnostics::Work idle(false);
                cv_.wait_for(lk, wait, [this] {
                    return stop_requested_.load(std::memory_order_acquire) || !pending_ops_.empty() ||
                           park_requested_ || held_locked();
                });
                continue;
            }
            std::lock_guard<std::mutex> lk(mu_);
            error_ = "SimOwner: GameSession::tick() returned false";
            failed_ = true;
            break;
        }

        const int64_t t_logic = profile::now_ns();
        const bool tick_was_in_battle = prev_in_battle;
        const uint64_t tick_prev_mode = active_mode;
        sync_mode_transition();
        ++ticks;
        ++seq;
        if (!use_campaign_poll && cfg_.realtime_pacing && !cfg_.fast_clock) {
            have_rt_tick = true;
            last_rt_ms = now_ms;
            int64_t t0 = 0;
            {
                std::lock_guard<std::mutex> lk(mu_);
                t0 = t0_ns_;
            }
            const uint32_t period = session->host().pacing().period_ms();
            next_scheduled_ns = t0 + static_cast<int64_t>(last_rt_ms + period) * 1'000'000;
        }

        if (hooks_.on_owner_post_tick) {
            std::string post_err;
            if (!hooks_.on_owner_post_tick(*session, ticks, tick_was_in_battle, tick_prev_mode, post_err)) {
                std::lock_guard<std::mutex> lk(mu_);
                error_ = post_err.empty() ? "SimOwner: on_owner_post_tick failed" : std::move(post_err);
                failed_ = true;
                break;
            }
        }
        if (hooks_.on_after_tick) {
            std::string after_err;
            if (!hooks_.on_after_tick(*session, ticks, after_err)) {
                std::lock_guard<std::mutex> lk(mu_);
                error_ = after_err.empty() ? "SimOwner: on_after_tick failed" : std::move(after_err);
                failed_ = true;
                break;
            }
        }

        auto pub = std::make_shared<SimOwnerPublication>();
        pub->discontinuity = pending_mode_discontinuity;
        pending_mode_discontinuity = false;
        pub->in_battle = session->in_battle();
        pub->mode_instance = session->active_mode_instance();
        pub->timing.sequence = seq;
        pub->timing.tick = ticks;
        pub->timing.sim_frame = session->host().frame();
        pub->timing.scheduled_ns = scheduled_ns;
        pub->timing.start_ns = t_start;
        pub->timing.logic_end_ns = t_logic;
        pub->timing.logic_ms = ns_to_ms(t_logic - t_start);
        pub->timing.lateness_ms = t_start > scheduled_ns ? ns_to_ms(t_start - scheduled_ns) : 0.0;
        pub->timing.held = was_held;

        if (hooks_.capture_fn) {
            std::string cap_err;
            size_t cap_bytes = 0;
            std::shared_ptr<const void> payload;
            if (!hooks_.capture_fn(*session, *cfg_.sim_js, seq, payload, cap_bytes, cap_err)) {
                // Keep the previous latest_ untouched so presentation retains the last complete view.
                std::lock_guard<std::mutex> lk(mu_);
                error_ = cap_err.empty() ? "SimOwner: capture failed" : std::move(cap_err);
                failed_ = true;
                ticks_completed_ = ticks;
                final_frame_ = session->host().frame();
                cv_.notify_all();
                break;
            }
            pub->payload = std::move(payload);
            pub->timing.copy_bytes = cap_bytes;
        }
        pub->timing.capture_end_ns = profile::now_ns();
        pub->timing.capture_ms = ns_to_ms(pub->timing.capture_end_ns - t_logic);

        if (!publish_locked_or_wait(std::move(pub), false)) break;
    }

    // 5. Cancel any unrun owner-thread ops before destroying GameSession, snapshot final CRC log,
    //    and destroy GameSession strictly on the owner thread (joins AI + detached GC and closes all Lua VMs).
    cancel_pending_ops();
    session->host().capture_crc_now();
    crc_log_ = session->host().crc_log();
    const uint64_t end_frame = session->host().frame();
    session.reset();

    std::deque<OwnerOp> cancelled;
    {
        std::lock_guard<std::mutex> lk(mu_);
        ticks_completed_ = ticks;
        final_frame_ = end_frame;
        running_ = false;
        parked_ = false;
        cancelled.swap(pending_ops_);
        cv_.notify_all();
    }
    for (auto& item : cancelled) {
        if (item.on_cancel) item.on_cancel();
    }
}

}  // namespace alamo::game