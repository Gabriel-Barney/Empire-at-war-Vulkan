#include "alamo/core/bounded_exchange.hpp"

#include <algorithm>
#include <cassert>
#include <chrono>

namespace alamo::core {

const char* exchange_hook_name(ExchangeHookPoint point) {
    switch (point) {
        case ExchangeHookPoint::BeforeLock: return "BeforeLock";
        case ExchangeHookPoint::AfterLock: return "AfterLock";
        case ExchangeHookPoint::BeforePublish: return "BeforePublish";
        case ExchangeHookPoint::AfterPublish: return "AfterPublish";
        case ExchangeHookPoint::BeforeWait: return "BeforeWait";
        case ExchangeHookPoint::AfterWait: return "AfterWait";
        case ExchangeHookPoint::BeforeWake: return "BeforeWake";
        case ExchangeHookPoint::AfterWake: return "AfterWake";
        case ExchangeHookPoint::BeforeAcquire: return "BeforeAcquire";
        case ExchangeHookPoint::AfterAcquire: return "AfterAcquire";
        case ExchangeHookPoint::BeforeStop: return "BeforeStop";
        case ExchangeHookPoint::AfterStop: return "AfterStop";
    }
    return "Unknown";
}

uint64_t exchange_content_digest(std::span<const uint8_t> bytes) {
    uint64_t h = 14695981039346656037ull;
    for (uint8_t b : bytes) {
        h ^= static_cast<uint64_t>(b);
        h *= 1099511628211ull;
    }
    return h;
}

BoundedExchangeItem BoundedExchangeItem::make(uint64_t gen, uint64_t mode, uint64_t tick_id,
                                              std::vector<uint8_t> bytes, bool disc, uint64_t time_ns) {
    BoundedExchangeItem item;
    item.generation = gen;
    item.mode_instance = mode;
    item.tick = tick_id;
    item.published_ns = time_ns;
    item.discontinuity = disc;
    item.payload_digest = exchange_content_digest(bytes);
    item.payload = std::make_shared<const std::vector<uint8_t>>(std::move(bytes));
    return item;
}

bool BoundedExchangeItem::verify_immutable() const {
    if (!payload) return payload_digest == 0;
    return exchange_content_digest(*payload) == payload_digest;
}

BoundedExchange::BoundedExchange(BoundedExchangeConfig cfg, ExchangeHooks hooks)
    : cfg_(cfg), hooks_(std::move(hooks)) {
    if (cfg_.queue_capacity == 0) cfg_.queue_capacity = 1;
}

BoundedExchange::~BoundedExchange() {
    set_hooks({});
    request_stop();
}

void BoundedExchange::bind_producer_owner(std::thread::id tid) {
    std::lock_guard<std::mutex> lock(owner_mutex_);
    has_producer_owner_ = true;
    producer_owner_ = tid;
}

void BoundedExchange::clear_producer_owner() {
    std::lock_guard<std::mutex> lock(owner_mutex_);
    has_producer_owner_ = false;
    producer_owner_ = {};
}

void BoundedExchange::bind_consumer_owner(std::thread::id tid) {
    std::lock_guard<std::mutex> lock(owner_mutex_);
    has_consumer_owner_ = true;
    consumer_owner_ = tid;
}

void BoundedExchange::clear_consumer_owner() {
    std::lock_guard<std::mutex> lock(owner_mutex_);
    has_consumer_owner_ = false;
    consumer_owner_ = {};
}

void BoundedExchange::set_hooks(ExchangeHooks hooks) {
    std::lock_guard<std::mutex> lock(hook_mutex_);
    hooks_ = std::move(hooks);
}

void BoundedExchange::invoke_hook(ExchangeHookPoint point, uint64_t seq) const {
    std::function<void(ExchangeHookPoint, uint64_t)> fn;
    {
        std::lock_guard<std::mutex> lock(hook_mutex_);
        fn = hooks_.on_hook;
    }
    if (fn) fn(point, seq);
}

bool BoundedExchange::check_producer_owner() {
    if (!cfg_.enforce_owner_stamps) return true;
    std::lock_guard<std::mutex> lock(owner_mutex_);
    if (!has_producer_owner_) return true;
    if (producer_owner_ == std::this_thread::get_id()) return true;
    foreign_accesses_.fetch_add(1, std::memory_order_relaxed);
    return false;
}

bool BoundedExchange::check_consumer_owner() {
    if (!cfg_.enforce_owner_stamps) return true;
    std::lock_guard<std::mutex> lock(owner_mutex_);
    if (!has_consumer_owner_) return true;
    if (consumer_owner_ == std::this_thread::get_id()) return true;
    foreign_accesses_.fetch_add(1, std::memory_order_relaxed);
    return false;
}

ExchangeStatus BoundedExchange::publish(BoundedExchangeItem item, std::vector<BoundedExchangeEvent> events,
                                        uint64_t* out_cursor) {
    if (!check_producer_owner()) return ExchangeStatus::ForeignOwner;
    if (item.payload && item.payload_digest == 0) {
        item.payload_digest = exchange_content_digest(*item.payload);
    }
    assert(item.verify_immutable());

    const uint64_t hook_seq = item.tick;
    invoke_hook(ExchangeHookPoint::BeforeLock, hook_seq);

    uint64_t committed_cursor = 0;
    {
        std::unique_lock<std::mutex> lock(mutex_);
        invoke_hook(ExchangeHookPoint::AfterLock, hook_seq);

        if (stop_.load(std::memory_order_acquire)) return ExchangeStatus::Stopped;

        if (cfg_.block_when_full && queue_.size() >= cfg_.queue_capacity) {
            active_waiters_.fetch_add(1, std::memory_order_acq_rel);
            total_waits_.fetch_add(1, std::memory_order_relaxed);
            struct WaitGuard {
                std::atomic<uint64_t>& c;
                ~WaitGuard() { c.fetch_sub(1, std::memory_order_acq_rel); }
            } guard{active_waiters_};

            while (!stop_.load(std::memory_order_acquire) && queue_.size() >= cfg_.queue_capacity) {
                lock.unlock();
                invoke_hook(ExchangeHookPoint::BeforeWait, hook_seq);
                lock.lock();
                if (stop_.load(std::memory_order_acquire) || queue_.size() < cfg_.queue_capacity) break;
                cv_space_.wait(lock, [&] {
                    return stop_.load(std::memory_order_acquire) || queue_.size() < cfg_.queue_capacity;
                });
                lock.unlock();
                invoke_hook(ExchangeHookPoint::AfterWait, hook_seq);
                lock.lock();
            }
            if (stop_.load(std::memory_order_acquire)) return ExchangeStatus::Stopped;
        }

        if (!cfg_.block_when_full && queue_.size() >= cfg_.queue_capacity) {
            while (queue_.size() >= cfg_.queue_capacity) {
                queue_.pop_front();
                slot_reuses_.fetch_add(1, std::memory_order_relaxed);
            }
        }

        invoke_hook(ExchangeHookPoint::BeforePublish, hook_seq);

        // Commit the event batch BEFORE exposing its cursor on the published view.
        for (BoundedExchangeEvent& ev : events) {
            ev.sequence = ++committed_seq_;
            events_.push_back(std::move(ev));
        }
        item.event_cursor = committed_seq_;
        committed_cursor = committed_seq_;

        auto next = std::make_shared<const BoundedExchangeItem>(std::move(item));
        const bool reset_history =
            next->discontinuity || !latest_.curr ||
            latest_.curr->generation != next->generation ||
            latest_.curr->mode_instance != next->mode_instance;
        latest_.prev = reset_history ? nullptr : latest_.curr;
        latest_.curr = next;
        latest_.event_cursor = committed_seq_;
        ++latest_.published;
        queue_.push_back(std::move(next));
    }

    invoke_hook(ExchangeHookPoint::AfterPublish, hook_seq);
    invoke_hook(ExchangeHookPoint::BeforeWake, hook_seq);
    cv_publish_.notify_all();
    invoke_hook(ExchangeHookPoint::AfterWake, hook_seq);

    if (out_cursor) *out_cursor = committed_cursor;
    return ExchangeStatus::Ok;
}

BoundedExchange::Pair BoundedExchange::acquire() const {
    invoke_hook(ExchangeHookPoint::BeforeAcquire, 0);
    Pair p;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        p = latest_;
    }
    invoke_hook(ExchangeHookPoint::AfterAcquire, p.published);
    return p;
}

ExchangeStatus BoundedExchange::drain_one(std::shared_ptr<const BoundedExchangeItem>& out_item) {
    out_item.reset();
    if (!check_consumer_owner()) return ExchangeStatus::ForeignOwner;
    invoke_hook(ExchangeHookPoint::BeforeLock, 0);
    bool woke_producer = false;
    uint64_t tick = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        invoke_hook(ExchangeHookPoint::AfterLock, 0);
        if (queue_.empty()) return stop_.load(std::memory_order_acquire) ? ExchangeStatus::Stopped : ExchangeStatus::Empty;
        out_item = std::move(queue_.front());
        queue_.pop_front();
        slot_reuses_.fetch_add(1, std::memory_order_relaxed);
        tick = out_item ? out_item->tick : 0;
        woke_producer = true;
    }
    if (woke_producer) {
        invoke_hook(ExchangeHookPoint::BeforeWake, tick);
        cv_space_.notify_all();
        invoke_hook(ExchangeHookPoint::AfterWake, tick);
    }
    return ExchangeStatus::Ok;
}

ExchangeStatus BoundedExchange::wait_for_publish(uint64_t after_published, Pair& out_pair, uint64_t timeout_ns,
                                                 const ExchangeClock* clock) {
    out_pair = {};
    const uint64_t start_ns = clock ? clock->now_ns() : 0;
    const uint64_t deadline_ns = (clock && timeout_ns > 0) ? (start_ns + timeout_ns) : 0;

    std::unique_lock<std::mutex> lock(mutex_);
    if (latest_.published > after_published) {
        out_pair = latest_;
        return ExchangeStatus::Ok;
    }
    if (stop_.load(std::memory_order_acquire)) {
        out_pair = latest_;
        return ExchangeStatus::Stopped;
    }

    active_waiters_.fetch_add(1, std::memory_order_acq_rel);
    total_waits_.fetch_add(1, std::memory_order_relaxed);
    struct WaitGuard {
        std::atomic<uint64_t>& c;
        ~WaitGuard() { c.fetch_sub(1, std::memory_order_acq_rel); }
    } guard{active_waiters_};

    while (latest_.published <= after_published && !stop_.load(std::memory_order_acquire)) {
        if (clock && timeout_ns > 0 && clock->now_ns() >= deadline_ns) {
            out_pair = latest_;
            return ExchangeStatus::Timeout;
        }
        lock.unlock();
        invoke_hook(ExchangeHookPoint::BeforeWait, after_published);
        lock.lock();
        if (latest_.published > after_published || stop_.load(std::memory_order_acquire)) break;
        if (clock && timeout_ns > 0) {
            if (clock->now_ns() >= deadline_ns) {
                out_pair = latest_;
                return ExchangeStatus::Timeout;
            }
            cv_publish_.wait_for(lock, std::chrono::milliseconds(1), [&] {
                return latest_.published > after_published || stop_.load(std::memory_order_acquire) ||
                       clock->now_ns() >= deadline_ns;
            });
        } else if (timeout_ns > 0) {
            const bool ready = cv_publish_.wait_for(
                lock, std::chrono::nanoseconds(timeout_ns),
                [&] { return latest_.published > after_published || stop_.load(std::memory_order_acquire); });
            if (!ready) {
                out_pair = latest_;
                return ExchangeStatus::Timeout;
            }
        } else {
            cv_publish_.wait(lock, [&] {
                return latest_.published > after_published || stop_.load(std::memory_order_acquire);
            });
        }
    }
    lock.unlock();
    invoke_hook(ExchangeHookPoint::AfterWait, after_published);
    lock.lock();

    out_pair = latest_;
    if (latest_.published > after_published) return ExchangeStatus::Ok;
    return ExchangeStatus::Stopped;
}

void BoundedExchange::peek_events(uint64_t up_to_cursor, std::vector<BoundedExchangeEvent>& out) const {
    out.clear();
    std::lock_guard<std::mutex> lock(mutex_);
    for (const BoundedExchangeEvent& ev : events_) {
        if (ev.sequence > up_to_cursor) break;
        out.push_back(ev);
    }
}

ExchangeStatus BoundedExchange::acknowledge_events(uint64_t up_to_cursor) {
    if (!check_consumer_owner()) return ExchangeStatus::ForeignOwner;
    std::lock_guard<std::mutex> lock(mutex_);
    while (!events_.empty() && events_.front().sequence <= up_to_cursor) events_.pop_front();
    return ExchangeStatus::Ok;
}

void BoundedExchange::request_stop() {
    invoke_hook(ExchangeHookPoint::BeforeStop, 0);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_.store(true, std::memory_order_release);
    }
    invoke_hook(ExchangeHookPoint::BeforeWake, 0);
    cv_space_.notify_all();
    cv_publish_.notify_all();
    invoke_hook(ExchangeHookPoint::AfterWake, 0);
    invoke_hook(ExchangeHookPoint::AfterStop, 0);
}

bool BoundedExchange::stop_requested() const {
    return stop_.load(std::memory_order_acquire);
}

void BoundedExchange::reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    stop_.store(false, std::memory_order_release);
    latest_ = {};
    queue_.clear();
    events_.clear();
    committed_seq_ = 0;
    slot_reuses_.store(0, std::memory_order_release);
    foreign_accesses_.store(0, std::memory_order_release);
}

uint64_t BoundedExchange::committed_cursor() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return committed_seq_;
}

uint64_t BoundedExchange::published() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return latest_.published;
}

size_t BoundedExchange::queued_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return queue_.size();
}

size_t BoundedExchange::pending_event_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return events_.size();
}

uint64_t BoundedExchange::active_waiters() const {
    return active_waiters_.load(std::memory_order_acquire);
}

uint64_t BoundedExchange::total_waits() const {
    return total_waits_.load(std::memory_order_acquire);
}

uint64_t BoundedExchange::foreign_access_count() const {
    return foreign_accesses_.load(std::memory_order_acquire);
}

uint64_t BoundedExchange::slot_reuses() const {
    return slot_reuses_.load(std::memory_order_acquire);
}

bool BoundedExchange::verify_pair_coherent(const Pair& p, std::string* reason) {
    if (!p.curr) {
        if (p.prev) {
            if (reason) *reason = "torn pair: prev is non-null while curr is null";
            return false;
        }
        return true;
    }
    if (!p.curr->verify_immutable()) {
        if (reason) *reason = "immutability check failed on curr payload";
        return false;
    }
    if (p.event_cursor != p.curr->event_cursor) {
        if (reason) *reason = "torn pair: pair event_cursor disagrees with curr->event_cursor";
        return false;
    }
    if (p.prev) {
        if (!p.prev->verify_immutable()) {
            if (reason) *reason = "immutability check failed on prev payload";
            return false;
        }
        if (p.curr->discontinuity) {
            if (reason) *reason = "torn pair: prev retained across discontinuity";
            return false;
        }
        if (p.prev->generation != p.curr->generation || p.prev->mode_instance != p.curr->mode_instance) {
            if (reason) *reason = "torn pair: prev/curr generation or mode_instance mismatch";
            return false;
        }
        if (p.prev->tick > p.curr->tick) {
            if (reason) *reason = "torn pair: prev tick > curr tick";
            return false;
        }
        if (p.prev->event_cursor > p.curr->event_cursor) {
            if (reason) *reason = "stale cursor: prev event_cursor > curr event_cursor";
            return false;
        }
    }
    return true;
}

}  // namespace alamo::core