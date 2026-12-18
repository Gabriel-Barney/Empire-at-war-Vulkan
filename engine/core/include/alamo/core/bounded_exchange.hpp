// #1921 (09h) / #1922 (10): Bounded producer/consumer snapshot & event exchange library (no game or GPU dependency).
//
// Remaining MSVC race risks (documented per Revision 5 / 09h):
//   * MSVC lacks ThreadSanitizer; AddressSanitizer catches lifetime errors and simulation CRCs verify gameplay
//     determinism, but neither proves presentation reads were coherent under arbitrary thread interleavings.
//   * To contain that risk, shared mutable state is restricted to this small bounded exchange, every lock, publish,
//     wait and wake carries deterministic test hooks for enumerated and seeded schedule exploration, producer and
//     consumer owner thread stamps catch foreign access, and published payloads carry content digests checked across
//     retained views and buffer reuse.
#pragma once
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace alamo::core {

enum class ExchangeHookPoint : uint8_t {
    BeforeLock = 0,
    AfterLock = 1,
    BeforePublish = 2,
    AfterPublish = 3,
    BeforeWait = 4,
    AfterWait = 5,
    BeforeWake = 6,
    AfterWake = 7,
    BeforeAcquire = 8,
    AfterAcquire = 9,
    BeforeStop = 10,
    AfterStop = 11,
};

const char* exchange_hook_name(ExchangeHookPoint point);

struct ExchangeHooks {
    // Invoked at lock, publish, wait, wake, acquire and stop boundaries. May yield, park on a barrier, or record
    // schedule steps. Must not call back into the same BoundedExchange while the internal mutex is held.
    std::function<void(ExchangeHookPoint point, uint64_t seq)> on_hook;
};

// Abstract monotonic clock (nanoseconds) so wait/timeout logic can be driven deterministically without wall sleeps.
class ExchangeClock {
public:
    virtual ~ExchangeClock() = default;
    virtual uint64_t now_ns() const = 0;
};

class DeterministicExchangeClock final : public ExchangeClock {
public:
    explicit DeterministicExchangeClock(uint64_t start_ns = 1'000'000ull) : now_ns_(start_ns) {}
    uint64_t now_ns() const override { return now_ns_.load(std::memory_order_acquire); }
    uint64_t advance_ns(uint64_t delta_ns) {
        return now_ns_.fetch_add(delta_ns, std::memory_order_acq_rel) + delta_ns;
    }
    void set_ns(uint64_t value_ns) { now_ns_.store(value_ns, std::memory_order_release); }

private:
    std::atomic<uint64_t> now_ns_{0};
};

// 64-bit FNV-1a digest used for retained-view immutability checks.
uint64_t exchange_content_digest(std::span<const uint8_t> bytes);

struct BoundedExchangeItem {
    uint64_t generation = 1;
    uint64_t mode_instance = 1;
    uint64_t tick = 0;
    uint64_t published_ns = 0;
    uint64_t event_cursor = 0;
    bool discontinuity = false;
    std::shared_ptr<const std::vector<uint8_t>> payload;
    uint64_t payload_digest = 0;

    static BoundedExchangeItem make(uint64_t gen, uint64_t mode, uint64_t tick_id, std::vector<uint8_t> bytes,
                                    bool disc = false, uint64_t time_ns = 0);
    bool verify_immutable() const;
};

struct BoundedExchangeEvent {
    uint64_t sequence = 0;
    uint64_t tick = 0;
    uint32_t kind = 0;
    std::vector<uint8_t> payload;
};

enum class ExchangeStatus : uint8_t {
    Ok = 0,
    Stopped = 1,
    Timeout = 2,
    ForeignOwner = 3,
    Empty = 4,
    CaptureFailed = 5,
};

struct BoundedExchangeConfig {
    size_t queue_capacity = 2;        // >= 1 (stages at most one extra tick beyond latest by default)
    bool block_when_full = true;      // producer waits for consumer drain or stop when queue is full
    bool enforce_owner_stamps = true; // check bound producer/consumer thread stamps
    size_t max_event_bytes = 0;       // 0 = unbounded; > 0 bounds pending event payload bytes
};

class BoundedExchange {
public:
    struct Pair {
        std::shared_ptr<const BoundedExchangeItem> prev;
        std::shared_ptr<const BoundedExchangeItem> curr;
        uint64_t event_cursor = 0;
        uint64_t published = 0;
    };

    explicit BoundedExchange(BoundedExchangeConfig cfg = {}, ExchangeHooks hooks = {});
    ~BoundedExchange();

    BoundedExchange(const BoundedExchange&) = delete;
    BoundedExchange& operator=(const BoundedExchange&) = delete;

    // Debug/runtime owner thread stamps. Binding a thread requires subsequent producer or consumer mutations to
    // happen on that bound thread; foreign calls increment foreign_access_count() and return ForeignOwner.
    void bind_producer_owner(std::thread::id tid = std::this_thread::get_id());
    void clear_producer_owner();
    void bind_consumer_owner(std::thread::id tid = std::this_thread::get_id());
    void clear_consumer_owner();

    void set_hooks(ExchangeHooks hooks);

    // Commits events (assigning contiguous sequence numbers), stamps item.event_cursor, pushes into the bounded
    // queue (waiting or dropping oldest according to config), and updates the coherent latest Pair.
    // When max_event_bytes > 0 and an exceptional batch exceeds max_event_bytes:
    //   1. Waits for older events to drain (events_.empty() or stop),
    //   2. Publishes the entire oversized batch intact with cursor updated atomically,
    //   3. Waits for consumer acknowledgement of the oversized batch (or stop) before returning to advance.
    ExchangeStatus publish(BoundedExchangeItem item, std::vector<BoundedExchangeEvent> events = {},
                           uint64_t* out_cursor = nullptr);

    // Executes capture_fn completely outside the exchange lock; on capture failure returns CaptureFailed without
    // mutating events, cursors, or the last complete view.
    ExchangeStatus capture_and_publish(
        const std::function<bool(BoundedExchangeItem& out_item, std::vector<BoundedExchangeEvent>& out_events)>&
            capture_fn,
        uint64_t* out_cursor = nullptr);

    // Acquires the latest coherent immutable Pair + event cursor without popping from the bounded queue.
    Pair acquire() const;

    // Pops the oldest queued item (freeing producer capacity and waking a blocked producer).
    ExchangeStatus drain_one(std::shared_ptr<const BoundedExchangeItem>& out_item);

    // Waits until published() > after_published, stop_requested(), or deadline_ns is reached on clock (if non-null).
    ExchangeStatus wait_for_publish(uint64_t after_published, Pair& out_pair, uint64_t timeout_ns = 0,
                                    const ExchangeClock* clock = nullptr);

    // Copies committed events with sequence <= up_to_cursor in ascending sequence order.
    void peek_events(uint64_t up_to_cursor, std::vector<BoundedExchangeEvent>& out) const;

    // Removes acknowledged events with sequence <= up_to_cursor. Checks consumer owner stamp and wakes any
    // producer waiting on event byte budget or oversized batch consumption.
    ExchangeStatus acknowledge_events(uint64_t up_to_cursor);

    // Forces a spurious/explicit wakeup of all producer and consumer waiters without altering exchange state.
    void wake_waiters();

    // Out-of-band cancellation: wakes all blocked producers and consumers immediately, independent of queue fullness.
    void request_stop();
    bool stop_requested() const;
    void reset();

    // Diagnostics & invariant inspection.
    size_t queue_capacity() const noexcept { return cfg_.queue_capacity; }
    size_t max_event_bytes() const noexcept { return cfg_.max_event_bytes; }
    uint64_t committed_cursor() const;
    uint64_t published() const;
    size_t queued_count() const;
    size_t peak_queued_count() const;
    size_t pending_event_count() const;
    size_t pending_event_bytes() const;
    size_t peak_pending_event_bytes() const;
    size_t retained_bytes() const;
    size_t peak_retained_bytes() const;
    uint64_t oversized_batches_published() const;
    uint64_t capture_failures() const;
    uint64_t active_waiters() const;
    uint64_t total_waits() const;
    uint64_t foreign_access_count() const;
    uint64_t slot_reuses() const;

    // Verifies retained pair coherence (monotonic ticks, matching generation/mode when prev != nullptr,
    // event_cursor <= curr->event_cursor, and immutable payload digests).
    static bool verify_pair_coherent(const Pair& p, std::string* reason = nullptr);

private:
    void invoke_hook(ExchangeHookPoint point, uint64_t seq) const;
    bool check_producer_owner();
    bool check_consumer_owner();
    size_t compute_retained_bytes_locked() const;

    BoundedExchangeConfig cfg_;
    mutable std::mutex hook_mutex_;
    ExchangeHooks hooks_;

    mutable std::mutex mutex_;
    std::condition_variable cv_space_;
    std::condition_variable cv_publish_;

    Pair latest_;
    std::deque<std::shared_ptr<const BoundedExchangeItem>> queue_;
    std::deque<BoundedExchangeEvent> events_;
    uint64_t committed_seq_ = 0;
    size_t pending_event_bytes_ = 0;
    size_t peak_pending_event_bytes_ = 0;
    size_t retained_bytes_ = 0;
    size_t peak_retained_bytes_ = 0;
    size_t peak_queued_count_ = 0;
    uint64_t oversized_batches_published_ = 0;
    std::atomic<uint64_t> slot_reuses_{0};
    std::atomic<uint64_t> capture_failures_{0};
    std::atomic<bool> stop_{false};

    std::atomic<uint64_t> active_waiters_{0};
    std::atomic<uint64_t> total_waits_{0};
    std::atomic<uint64_t> foreign_accesses_{0};

    std::mutex owner_mutex_;
    bool has_producer_owner_ = false;
    std::thread::id producer_owner_{};
    bool has_consumer_owner_ = false;
    std::thread::id consumer_owner_{};
};

}  // namespace alamo::core