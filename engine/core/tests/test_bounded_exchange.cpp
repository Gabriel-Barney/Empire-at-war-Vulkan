// #1921 (09h) / #1922 (10): Controlled-schedule race tests and bounded handoff / saturation / oversized-batch /
// minimized-presentation / capture-failure / out-of-band-cancellation tests for BoundedExchange (no game or GPU).
// Supports --seed <N> (re-run a single seeded random schedule).
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "alamo/core/bounded_exchange.hpp"
#include "alamo/test/support.hpp"

namespace {
using ::alamo::test::g_fail;
using namespace alamo::core;

struct ScheduleRecord {
    std::mutex mu;
    std::vector<std::string> entries;

    void record(const char* actor, ExchangeHookPoint pt, uint64_t seq) {
        std::lock_guard<std::mutex> lock(mu);
        if (entries.size() < 256) {
            entries.push_back(std::string(actor) + ":" + exchange_hook_name(pt) + "#" + std::to_string(seq));
        }
    }

    std::string serialize() {
        std::lock_guard<std::mutex> lock(mu);
        std::ostringstream oss;
        for (size_t i = 0; i < entries.size(); ++i) {
            if (i > 0) oss << ',';
            oss << entries[i];
        }
        return oss.str();
    }
};

std::vector<uint8_t> make_payload(uint64_t gen, uint64_t tick, uint64_t seed, size_t size = 64) {
    std::vector<uint8_t> bytes(size);
    uint64_t v = gen * 0x9E3779B97F4A7C15ull ^ (tick * 0xBF58476D1CE4E5B9ull) ^ seed;
    for (size_t i = 0; i < bytes.size(); ++i) {
        v ^= v >> 12;
        v ^= v << 25;
        v ^= v >> 27;
        bytes[i] = static_cast<uint8_t>((v * 0x2545F4914F6CDD1Dull) >> 56);
    }
    return bytes;
}

std::vector<BoundedExchangeEvent> make_events(uint64_t tick, size_t count) {
    std::vector<BoundedExchangeEvent> out;
    out.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        BoundedExchangeEvent ev;
        ev.tick = tick;
        ev.kind = static_cast<uint32_t>(100 + i);
        ev.payload = {static_cast<uint8_t>(tick & 0xFFu), static_cast<uint8_t>(i & 0xFFu)};
        out.push_back(std::move(ev));
    }
    return out;
}

std::vector<BoundedExchangeEvent> make_sized_events(uint64_t tick, size_t count, size_t bytes_each) {
    std::vector<BoundedExchangeEvent> out;
    out.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        BoundedExchangeEvent ev;
        ev.tick = tick;
        ev.kind = static_cast<uint32_t>(200 + i);
        ev.payload.resize(bytes_each);
        for (size_t b = 0; b < bytes_each; ++b) {
            ev.payload[b] = static_cast<uint8_t>((tick * 31u + i * 17u + b) & 0xFFu);
        }
        out.push_back(std::move(ev));
    }
    return out;
}

bool wait_until(const std::function<bool()>& pred, uint32_t timeout_ms = 5000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (!pred()) {
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::yield();
    }
    return true;
}

bool verify_event_sequence_contiguous(const std::vector<BoundedExchangeEvent>& evs, uint64_t expected_start,
                                      uint64_t expected_end, std::string* reason = nullptr) {
    uint64_t next = expected_start;
    for (const BoundedExchangeEvent& ev : evs) {
        if (ev.sequence < next) {
            if (reason) *reason = "duplicated or out-of-order event sequence";
            return false;
        }
        if (ev.sequence > next) {
            if (reason) *reason = "missing event sequence gap";
            return false;
        }
        ++next;
    }
    if (next != expected_end + 1) {
        if (reason) *reason = "missing trailing events before exposed cursor";
        return false;
    }
    return true;
}

// 1. Enumerated hook-point schedules: force deliberate yields at each pair of hook points across producer,
//    consumer, and stop requests.
void test_enumerated_hook_schedules() {
    const ExchangeHookPoint points[] = {
        ExchangeHookPoint::BeforeLock,   ExchangeHookPoint::AfterLock,
        ExchangeHookPoint::BeforePublish, ExchangeHookPoint::AfterPublish,
        ExchangeHookPoint::BeforeWait,   ExchangeHookPoint::AfterWait,
        ExchangeHookPoint::BeforeWake,   ExchangeHookPoint::AfterWake,
        ExchangeHookPoint::BeforeAcquire, ExchangeHookPoint::BeforeStop,
    };

    for (ExchangeHookPoint p_yield : points) {
        for (ExchangeHookPoint c_yield : points) {
            BoundedExchangeConfig cfg;
            cfg.queue_capacity = 2;
            cfg.block_when_full = true;
            cfg.enforce_owner_stamps = true;

            ScheduleRecord trace;
            BoundedExchange ex(cfg);
            std::atomic<bool> producer_done{false};

            ex.set_hooks({[&](ExchangeHookPoint pt, uint64_t seq) {
                if (pt == p_yield || pt == c_yield) {
                    trace.record("hook", pt, seq);
                    std::this_thread::yield();
                }
            }});

            std::vector<BoundedExchange::Pair> retained;
            std::atomic<uint64_t> last_seen_cursor{0};
            std::atomic<uint64_t> last_seen_tick{0};
            std::atomic<bool> error_found{false};
            std::string error_msg;
            std::mutex err_mu;

            auto record_err = [&](const std::string& msg) {
                std::lock_guard<std::mutex> lock(err_mu);
                if (!error_found.exchange(true)) error_msg = msg;
                ex.request_stop();
            };

            std::thread producer([&] {
                ex.bind_producer_owner();
                for (uint64_t t = 1; t <= 12; ++t) {
                    const uint64_t gen = (t >= 7) ? 2 : 1;
                    const bool disc = (t == 4);
                    auto item = BoundedExchangeItem::make(gen, 1, t, make_payload(gen, t, 42), disc, t * 33'000'000ull);
                    uint64_t cursor = 0;
                    const ExchangeStatus st = ex.publish(std::move(item), make_events(t, 2), &cursor);
                    if (st == ExchangeStatus::Stopped) break;
                    if (st != ExchangeStatus::Ok) {
                        record_err("producer publish failed unexpectedly");
                        break;
                    }
                }
                producer_done.store(true, std::memory_order_release);
            });

            std::thread consumer([&] {
                ex.bind_consumer_owner();
                uint64_t acked = 0;
                uint64_t spins = 0;
                while ((!producer_done.load(std::memory_order_acquire) || ex.queued_count() > 0) &&
                       !error_found.load(std::memory_order_acquire) && spins < 200000) {
                    ++spins;
                    auto pair = ex.acquire();
                    std::string why;
                    if (!BoundedExchange::verify_pair_coherent(pair, &why)) {
                        record_err(why);
                        break;
                    }
                    if (pair.curr) {
                        if (pair.event_cursor < last_seen_cursor.load(std::memory_order_relaxed)) {
                            record_err("stale cursor observed");
                            break;
                        }
                        if (pair.curr->tick < last_seen_tick.load(std::memory_order_relaxed)) {
                            record_err("tick moved backwards");
                            break;
                        }
                        last_seen_cursor.store(pair.event_cursor, std::memory_order_relaxed);
                        last_seen_tick.store(pair.curr->tick, std::memory_order_relaxed);
                        if (retained.size() < 4) retained.push_back(pair);

                        std::vector<BoundedExchangeEvent> evs;
                        ex.peek_events(pair.event_cursor, evs);
                        for (const auto& ev : evs) {
                            if (ev.sequence <= acked) {
                                record_err("re-delivered already acknowledged event");
                                break;
                            }
                        }
                        if (!evs.empty()) {
                            if (evs.back().sequence != pair.event_cursor) {
                                record_err("committed event missing at exposed cursor");
                                break;
                            }
                            if (ex.acknowledge_events(pair.event_cursor) != ExchangeStatus::Ok) {
                                record_err("consumer acknowledge failed");
                                break;
                            }
                            acked = pair.event_cursor;
                        }
                    }
                    std::shared_ptr<const BoundedExchangeItem> popped;
                    (void)ex.drain_one(popped);
                    std::this_thread::yield();
                }
            });

            producer.join();
            consumer.join();

            // Verify retained views stayed 100% immutable across queue reuse.
            for (const auto& rp : retained) {
                std::string why;
                if (!BoundedExchange::verify_pair_coherent(rp, &why)) {
                    record_err("retained pair corrupted: " + why);
                }
            }

            if (error_found.load()) {
                std::fprintf(stderr, "FAIL enumerated schedule (%s, %s): %s\n  trace=%s\n",
                             exchange_hook_name(p_yield), exchange_hook_name(c_yield),
                             error_msg.c_str(), trace.serialize().c_str());
                ++g_fail;
                return;
            }
            CHECK(ex.active_waiters() == 0);
            CHECK(ex.foreign_access_count() == 0);
        }
    }
}

// 2. Seeded random schedule driver: contention, delayed readers retaining views across reuse, stop during waits.
bool run_seeded_schedule(uint64_t seed, bool stop_midway) {
    std::mt19937_64 rng(seed);
    const size_t cap = static_cast<size_t>((rng() % 3) + 1);  // 1..3
    const bool block = (rng() % 2) == 0 || stop_midway;

    BoundedExchangeConfig cfg;
    cfg.queue_capacity = cap;
    cfg.block_when_full = block;
    cfg.enforce_owner_stamps = true;

    ScheduleRecord trace;
    BoundedExchange ex(cfg);
    std::atomic<uint64_t> hook_counter{0};

    ex.set_hooks({[&](ExchangeHookPoint pt, uint64_t seq) {
        const uint64_t n = hook_counter.fetch_add(1, std::memory_order_relaxed);
        const uint64_t mix = (seed ^ (n * 0x9E3779B97F4A7C15ull) ^ (static_cast<uint64_t>(pt) << 3));
        if ((mix & 3u) == 0u) {
            trace.record("s", pt, seq);
            std::this_thread::yield();
        }
    }});

    const uint64_t total_ticks = stop_midway ? 40 : 24;
    const uint64_t stop_at_tick = stop_midway ? ((rng() % 8) + 3) : 0;

    std::atomic<bool> producer_done{false};
    std::atomic<bool> failed{false};
    std::string fail_reason;
    std::mutex fail_mu;
    auto fail = [&](const std::string& msg) {
        std::lock_guard<std::mutex> lock(fail_mu);
        if (!failed.exchange(true)) fail_reason = msg;
        ex.request_stop();
    };

    std::vector<BoundedExchange::Pair> delayed_retained;

    std::thread producer([&] {
        ex.bind_producer_owner();
        uint64_t prev_cursor = 0;
        for (uint64_t t = 1; t <= total_ticks; ++t) {
            const uint64_t gen = 1 + (t / 9);
            const bool disc = (t % 7) == 0;
            const size_t n_evs = static_cast<size_t>((seed + t) % 4);
            auto item = BoundedExchangeItem::make(gen, 1, t, make_payload(gen, t, seed), disc, t * 33'000'000ull);
            uint64_t cursor = 0;
            const ExchangeStatus st = ex.publish(std::move(item), make_events(t, n_evs), &cursor);
            if (st == ExchangeStatus::Stopped) {
                if (!stop_midway) fail("unexpected Stopped status when stop was not requested");
                break;
            }
            if (st != ExchangeStatus::Ok) {
                fail("publish returned unexpected error status");
                break;
            }
            if (cursor != prev_cursor + n_evs) {
                fail("non-contiguous event cursor returned by publish");
                break;
            }
            prev_cursor = cursor;
        }
        producer_done.store(true, std::memory_order_release);
    });

    std::thread consumer([&] {
        ex.bind_consumer_owner();
        uint64_t last_cursor = 0;
        uint64_t last_published = 0;
        uint64_t acked_seq = 0;
        uint64_t iter = 0;
        while ((!producer_done.load(std::memory_order_acquire) || ex.queued_count() > 0) &&
               !failed.load(std::memory_order_acquire) && iter < 200000) {
            ++iter;
            auto pair = ex.acquire();
            std::string why;
            if (!BoundedExchange::verify_pair_coherent(pair, &why)) {
                fail(why);
                break;
            }
            if (pair.published < last_published) {
                fail("published counter regressed");
                break;
            }
            if (pair.event_cursor < last_cursor) {
                fail("stale cursor observed on acquire");
                break;
            }
            last_published = pair.published;
            last_cursor = pair.event_cursor;

            if (pair.curr) {
                // Deliberately hold old views across many queue wraps & reuses.
                if (delayed_retained.size() < 8 && (pair.curr->tick % 2) == 1) {
                    delayed_retained.push_back(pair);
                }

                std::vector<BoundedExchangeEvent> evs;
                ex.peek_events(pair.event_cursor, evs);
                uint64_t expected_next = acked_seq + 1;
                for (const auto& ev : evs) {
                    if (ev.sequence != expected_next) {
                        fail("out-of-order or skipped event sequence");
                        break;
                    }
                    ++expected_next;
                }
                if (!evs.empty() && !failed.load()) {
                    if (evs.back().sequence != pair.event_cursor) {
                        fail("missing trailing event up to exposed cursor");
                        break;
                    }
                    if (ex.acknowledge_events(pair.event_cursor) != ExchangeStatus::Ok) {
                        fail("acknowledge_events failed");
                        break;
                    }
                    acked_seq = pair.event_cursor;
                }
            }

            if (stop_midway && last_published >= stop_at_tick && !ex.stop_requested()) {
                // Intentionally stop draining so producer blocks on full queue, then issue stop.
                std::this_thread::yield();
                ex.request_stop();
                break;
            }

            // Occasionally delay drain so producer hits full-queue wait.
            if (!stop_midway || last_published < stop_at_tick) {
                if ((iter % 3) != 0 || producer_done.load(std::memory_order_acquire)) {
                    std::shared_ptr<const BoundedExchangeItem> popped;
                    (void)ex.drain_one(popped);
                }
            }
            std::this_thread::yield();
        }
        if (!producer_done.load(std::memory_order_acquire) && !ex.stop_requested()) ex.request_stop();
    });

    producer.join();
    consumer.join();

    // Check every retained view after all wraps and reuses.
    for (const auto& rp : delayed_retained) {
        std::string why;
        if (!BoundedExchange::verify_pair_coherent(rp, &why)) {
            fail("retained view mutated after reuse: " + why);
            break;
        }
    }
    if (ex.active_waiters() != 0) fail("leaked waiter after stop/join");
    if (ex.foreign_access_count() != 0) fail("unexpected foreign access count");

    if (failed.load()) {
        std::fprintf(stderr, "FAIL seed=%llu stop_midway=%d: %s\n  trace=%s\n",
                     static_cast<unsigned long long>(seed), stop_midway ? 1 : 0,
                     fail_reason.c_str(), trace.serialize().c_str());
        ++g_fail;
        return false;
    }
    return true;
}

void test_seeded_random_schedules(uint64_t single_seed) {
    if (single_seed != 0) {
        CHECK(run_seeded_schedule(single_seed, false));
        CHECK(run_seeded_schedule(single_seed, true));
        return;
    }
    for (uint64_t i = 1; i <= 128; ++i) {
        const uint64_t seed = 0xB09F0000ull + i * 7919ull;
        if (!run_seeded_schedule(seed, (i % 3) == 0)) break;
    }
}

// 3. Foreign owner access detection on both producer and consumer paths.
void test_foreign_owner_detection() {
    BoundedExchangeConfig cfg;
    cfg.queue_capacity = 2;
    cfg.block_when_full = false;
    cfg.enforce_owner_stamps = true;
    BoundedExchange ex(cfg);

    ex.bind_producer_owner(std::this_thread::get_id());
    ex.bind_consumer_owner(std::this_thread::get_id());

    uint64_t cursor = 0;
    CHECK(ex.publish(BoundedExchangeItem::make(1, 1, 1, make_payload(1, 1, 7)), make_events(1, 1), &cursor) ==
          ExchangeStatus::Ok);
    CHECK(cursor == 1);

    ExchangeStatus foreign_pub = ExchangeStatus::Ok;
    ExchangeStatus foreign_ack = ExchangeStatus::Ok;
    ExchangeStatus foreign_drain = ExchangeStatus::Ok;
    std::thread foreign([&] {
        foreign_pub = ex.publish(BoundedExchangeItem::make(1, 1, 2, make_payload(1, 2, 7)), make_events(2, 1));
        foreign_ack = ex.acknowledge_events(1);
        std::shared_ptr<const BoundedExchangeItem> popped;
        foreign_drain = ex.drain_one(popped);
    });
    foreign.join();

    CHECK(foreign_pub == ExchangeStatus::ForeignOwner);
    CHECK(foreign_ack == ExchangeStatus::ForeignOwner);
    CHECK(foreign_drain == ExchangeStatus::ForeignOwner);
    CHECK(ex.foreign_access_count() == 3);
    // Committed state remains untouched by foreign attempts.
    CHECK(ex.published() == 1);
    CHECK(ex.pending_event_count() == 1);
    CHECK(ex.acknowledge_events(1) == ExchangeStatus::Ok);
    CHECK(ex.pending_event_count() == 0);
}

// 4. Deterministic clock wait/timeout, publish wake, and stop during consumer & producer waits.
void test_deterministic_clock_and_stop_during_waits() {
    DeterministicExchangeClock clock(1'000'000ull);
    BoundedExchangeConfig cfg;
    cfg.queue_capacity = 1;
    cfg.block_when_full = true;
    BoundedExchange ex(cfg);

    // Consumer wait times out cleanly when deterministic clock advances past deadline.
    std::atomic<bool> entered_wait{false};
    ex.set_hooks({[&](ExchangeHookPoint pt, uint64_t) {
        if (pt == ExchangeHookPoint::BeforeWait) entered_wait.store(true, std::memory_order_release);
    }});

    ExchangeStatus wait_st = ExchangeStatus::Ok;
    BoundedExchange::Pair out_pair;
    std::thread waiter([&] {
        wait_st = ex.wait_for_publish(0, out_pair, 5'000'000ull, &clock);
    });
    CHECK(wait_until([&] { return entered_wait.load(std::memory_order_acquire); }));
    // Forced wakeup before deadline must not terminate the wait early.
    ex.wake_waiters();
    clock.advance_ns(2'000'000ull);
    ex.wake_waiters();
    CHECK(ex.active_waiters() == 1);
    clock.advance_ns(8'000'000ull);
    ex.wake_waiters();
    waiter.join();
    CHECK(wait_st == ExchangeStatus::Timeout);
    CHECK(ex.active_waiters() == 0);

    // Consumer wait wakes on request_stop() without leaking a wait.
    entered_wait.store(false, std::memory_order_release);
    std::thread waiter_stop([&] {
        wait_st = ex.wait_for_publish(0, out_pair, 0, nullptr);
    });
    CHECK(wait_until([&] { return entered_wait.load(std::memory_order_acquire); }));
    ex.request_stop();
    waiter_stop.join();
    CHECK(wait_st == ExchangeStatus::Stopped);
    CHECK(ex.active_waiters() == 0);

    // Producer blocked on full queue wakes immediately on request_stop() without leaking a wait.
    ex.reset();
    entered_wait.store(false, std::memory_order_release);
    CHECK(ex.publish(BoundedExchangeItem::make(1, 1, 1, make_payload(1, 1, 9))) == ExchangeStatus::Ok);
    ExchangeStatus pub_st = ExchangeStatus::Ok;
    std::thread blocked_prod([&] {
        pub_st = ex.publish(BoundedExchangeItem::make(1, 1, 2, make_payload(1, 2, 9)));
    });
    CHECK(wait_until([&] { return entered_wait.load(std::memory_order_acquire); }));
    ex.request_stop();
    blocked_prod.join();
    CHECK(pub_st == ExchangeStatus::Stopped);
    CHECK(ex.active_waiters() == 0);
}

// 5. Capture and replay a failing schedule (using a deliberately corrupted probe copy, never mutating the exchange).
void test_capture_and_replay_failing_schedule() {
    auto run_probe = [](uint64_t seed, std::string& out_schedule, uint64_t& out_fail_step) -> bool {
        ScheduleRecord rec;
        BoundedExchange ex({2, false, true});
        std::atomic<uint64_t> step{0};
        ex.set_hooks({[&](ExchangeHookPoint pt, uint64_t seq) {
            rec.record("p", pt, seq);
            step.fetch_add(1, std::memory_order_relaxed);
        }});

        out_fail_step = 0;
        for (uint64_t t = 1; t <= 6; ++t) {
            CHECK(ex.publish(BoundedExchangeItem::make(1, 1, t, make_payload(1, t, seed))) == ExchangeStatus::Ok);
            auto pair = ex.acquire();
            // Synthetic fault injection at deterministic step on tick 4 to test schedule capture/replay.
            if (t == 4) {
                BoundedExchange::Pair broken = pair;
                auto mutated = std::make_shared<BoundedExchangeItem>(*pair.curr);
                mutated->payload_digest ^= 1ull;  // simulate digest mismatch
                broken.curr = mutated;
                std::string why;
                if (!BoundedExchange::verify_pair_coherent(broken, &why)) {
                    out_schedule = rec.serialize();
                    out_fail_step = step.load(std::memory_order_acquire);
                    return false;
                }
            }
        }
        return true;
    };

    std::string sched_a, sched_b;
    uint64_t step_a = 0, step_b = 0;
    CHECK(!run_probe(0xC0FFEEull, sched_a, step_a));
    CHECK(!run_probe(0xC0FFEEull, sched_b, step_b));
    CHECK(!sched_a.empty());
    CHECK(sched_a == sched_b);
    CHECK(step_a == step_b && step_a > 0);
}

// 6. #1922: Scripted clock + two participants under tiny budgets: pause consumer, saturate snapshot queue, saturate
//    event byte budget, publish an oversized/exceptional batch (wait-before + atomic publish + wait-after), forced
//    wakeups, high-water marks, and strict contiguous cursor order.
void test_scripted_clock_saturation_and_oversized_batch() {
    DeterministicExchangeClock clock(10'000'000ull);
    constexpr size_t kItemBytes = 128;
    constexpr size_t kEventBudget = 64;
    constexpr size_t kOversizedBatchBytes = 160;  // 4 events * 40 bytes (> 64 budget)

    BoundedExchangeConfig cfg;
    cfg.queue_capacity = 2;  // latest + at most 1 extra staged tick
    cfg.block_when_full = true;
    cfg.enforce_owner_stamps = true;
    cfg.max_event_bytes = kEventBudget;

    BoundedExchange ex(cfg);
    std::atomic<uint64_t> wait_entries{0};
    ex.set_hooks({[&](ExchangeHookPoint pt, uint64_t) {
        if (pt == ExchangeHookPoint::BeforeWait) wait_entries.fetch_add(1, std::memory_order_acq_rel);
    }});

    ex.bind_consumer_owner(std::this_thread::get_id());

    std::atomic<uint64_t> producer_step{0};
    std::atomic<uint64_t> oversized_cursor{0};
    std::atomic<bool> producer_ok{true};

    std::thread producer([&] {
        ex.bind_producer_owner();
        // Tick 1 & Tick 2: 24 bytes of events each -> 48 <= 64, fills queue_capacity = 2.
        for (uint64_t t = 1; t <= 2; ++t) {
            const uint64_t ts = clock.advance_ns(33'000'000ull);
            uint64_t c = 0;
            const ExchangeStatus st = ex.publish(
                BoundedExchangeItem::make(1, 1, t, make_payload(1, t, 1922, kItemBytes), false, ts),
                make_sized_events(t, 1, 24), &c);
            if (st != ExchangeStatus::Ok || c != t) producer_ok.store(false, std::memory_order_release);
            producer_step.store(t, std::memory_order_release);
        }

        // Tick 3: 32 bytes of events -> FIRST blocks on queue_capacity == 2, THEN blocks on event budget (48 + 32 > 64)
        // once snapshot slots are drained without acknowledging events!
        {
            const uint64_t ts = clock.advance_ns(33'000'000ull);
            uint64_t c = 0;
            const ExchangeStatus st = ex.publish(
                BoundedExchangeItem::make(1, 1, 3, make_payload(1, 3, 1922, kItemBytes), false, ts),
                make_sized_events(3, 1, 32), &c);
            if (st != ExchangeStatus::Ok || c != 3) producer_ok.store(false, std::memory_order_release);
            producer_step.store(3, std::memory_order_release);
        }

        // Tick 4: OVERSIZED batch (4 events * 40 bytes = 160 bytes > 64).
        // Must wait for older events to drain (events_.empty()), publish all 4 events intact with cursor == 7,
        // and then block in post-oversized wait until consumer acknowledges up to cursor 7.
        {
            const uint64_t ts = clock.advance_ns(33'000'000ull);
            uint64_t c = 0;
            const ExchangeStatus st = ex.publish(
                BoundedExchangeItem::make(1, 1, 4, make_payload(1, 4, 1922, kItemBytes), false, ts),
                make_sized_events(4, 4, 40), &c);
            oversized_cursor.store(c, std::memory_order_release);
            if (st != ExchangeStatus::Ok || c != 7) producer_ok.store(false, std::memory_order_release);
            producer_step.store(4, std::memory_order_release);
        }

        // Tick 5: Normal batch after oversized batch was acknowledged.
        {
            const uint64_t ts = clock.advance_ns(33'000'000ull);
            uint64_t c = 0;
            const ExchangeStatus st = ex.publish(
                BoundedExchangeItem::make(1, 1, 5, make_payload(1, 5, 1922, kItemBytes), false, ts),
                make_sized_events(5, 2, 16), &c);
            if (st != ExchangeStatus::Ok || c != 9) producer_ok.store(false, std::memory_order_release);
            producer_step.store(5, std::memory_order_release);
        }
    });

    // Phase 1: Consumer paused -> producer saturates queue_capacity = 2 and blocks on tick 3.
    CHECK(wait_until([&] {
        return producer_step.load(std::memory_order_acquire) == 2 && ex.active_waiters() == 1 &&
               wait_entries.load(std::memory_order_acquire) >= 1;
    }));
    CHECK(ex.queued_count() == 2);
    CHECK(ex.peak_queued_count() == 2);
    CHECK(ex.pending_event_bytes() == 48);
    CHECK(ex.retained_bytes() == 2 * kItemBytes + 48);

    // Forced wakeups while saturated must NOT advance published count.
    for (int i = 0; i < 4; ++i) {
        ex.wake_waiters();
        std::this_thread::yield();
    }
    CHECK(ex.published() == 2);
    CHECK(ex.active_waiters() == 1);

    // Retain an old view before draining slots.
    const BoundedExchange::Pair retained_t2 = ex.acquire();
    CHECK(BoundedExchange::verify_pair_coherent(retained_t2));
    CHECK(retained_t2.curr && retained_t2.curr->tick == 2 && retained_t2.event_cursor == 2);

    // Phase 2: Drain snapshot queue slots WITHOUT acknowledging events -> producer still stays blocked on event
    // byte budget (48 + 32 = 80 > 64)!
    std::shared_ptr<const BoundedExchangeItem> popped;
    CHECK(ex.drain_one(popped) == ExchangeStatus::Ok);
    CHECK(ex.drain_one(popped) == ExchangeStatus::Ok);
    CHECK(ex.queued_count() == 0);
    for (int i = 0; i < 4; ++i) {
        ex.wake_waiters();
        std::this_thread::yield();
    }
    CHECK(ex.published() == 2);
    CHECK(ex.active_waiters() == 1);

    // Acknowledge tick 1's 24-byte event -> pending drops to 24, so tick 3 (32B) fits (24 + 32 = 56 <= 64).
    std::vector<BoundedExchangeEvent> evs;
    ex.peek_events(1, evs);
    CHECK(verify_event_sequence_contiguous(evs, 1, 1));
    CHECK(ex.acknowledge_events(1) == ExchangeStatus::Ok);

    // Tick 3 now publishes, and then Tick 4 (160B oversized) enters pre-oversized wait for events_.empty()!
    CHECK(wait_until([&] {
        return producer_step.load(std::memory_order_acquire) == 3 && ex.published() == 3 && ex.active_waiters() == 1;
    }));
    CHECK(ex.pending_event_bytes() == 56);
    CHECK(ex.oversized_batches_published() == 0);

    // Drain tick 3's snapshot slot and force wakeups -> tick 4 MUST still wait because older events (2..3) are unacked.
    CHECK(ex.drain_one(popped) == ExchangeStatus::Ok);
    for (int i = 0; i < 4; ++i) {
        ex.wake_waiters();
        std::this_thread::yield();
    }
    CHECK(ex.published() == 3);
    CHECK(ex.active_waiters() == 1);

    // Phase 3: Acknowledge older events (2..3) so events_.empty() -> tick 4 publishes whole 160B oversized batch intact
    // and IMMEDIATELY blocks in post-oversized wait before advancing to tick 5!
    const BoundedExchange::Pair pair_t3 = ex.acquire();
    CHECK(pair_t3.event_cursor == 3);
    ex.peek_events(3, evs);
    CHECK(verify_event_sequence_contiguous(evs, 2, 3));
    const uint64_t waits_before_oversized = wait_entries.load(std::memory_order_acquire);
    CHECK(ex.acknowledge_events(3) == ExchangeStatus::Ok);

    // Wait until tick 4 is published AND producer is parked in the post-oversized wait.
    CHECK(wait_until([&] {
        return ex.published() == 4 && ex.oversized_batches_published() == 1 && ex.active_waiters() == 1 &&
               wait_entries.load(std::memory_order_acquire) > waits_before_oversized;
    }));

    // Even if snapshot slot is drained and forced wakeups fire, producer MUST NOT advance to tick 5 until acked!
    CHECK(ex.drain_one(popped) == ExchangeStatus::Ok);
    for (int i = 0; i < 4; ++i) {
        ex.wake_waiters();
        std::this_thread::yield();
    }
    CHECK(ex.published() == 4);
    CHECK(producer_step.load(std::memory_order_acquire) == 3);  // still inside tick 4's publish() post-wait!
    CHECK(ex.pending_event_bytes() == kOversizedBatchBytes);
    CHECK(ex.peak_pending_event_bytes() == kOversizedBatchBytes);
    CHECK(ex.peak_retained_bytes() >= 2 * kItemBytes + kOversizedBatchBytes);

    // Inspect the entire oversized batch intact at tick 4's exposed cursor.
    const BoundedExchange::Pair pair_t4 = ex.acquire();
    CHECK(BoundedExchange::verify_pair_coherent(pair_t4));
    CHECK(pair_t4.curr && pair_t4.curr->tick == 4 && pair_t4.event_cursor == 7);
    ex.peek_events(pair_t4.event_cursor, evs);
    CHECK(evs.size() == 4);
    CHECK(verify_event_sequence_contiguous(evs, 4, 7));

    // Acknowledge tick 4's oversized batch -> producer wakes and completes tick 5.
    CHECK(ex.acknowledge_events(pair_t4.event_cursor) == ExchangeStatus::Ok);
    if (!wait_until([&] { return producer_step.load(std::memory_order_acquire) == 5 && ex.published() == 5; })) {
        CHECK(false);
        ex.request_stop();
    }
    producer.join();

    CHECK(producer_ok.load(std::memory_order_acquire));
    CHECK(oversized_cursor.load(std::memory_order_acquire) == 7);

    // Verify tick 5's events and final drain / high-water marks / retained view immutability.
    const BoundedExchange::Pair pair_t5 = ex.acquire();
    CHECK(BoundedExchange::verify_pair_coherent(pair_t5));
    CHECK(pair_t5.curr && pair_t5.curr->tick == 5 && pair_t5.event_cursor == 9);
    ex.peek_events(pair_t5.event_cursor, evs);
    CHECK(verify_event_sequence_contiguous(evs, 8, 9));
    CHECK(ex.acknowledge_events(9) == ExchangeStatus::Ok);
    CHECK(ex.drain_one(popped) == ExchangeStatus::Ok);

    CHECK(BoundedExchange::verify_pair_coherent(retained_t2));
    CHECK(BoundedExchange::verify_pair_coherent(pair_t4));
    CHECK(ex.queued_count() == 0);
    CHECK(ex.pending_event_count() == 0);
    CHECK(ex.pending_event_bytes() == 0);
    CHECK(ex.peak_queued_count() <= 2);
    CHECK(ex.peak_pending_event_bytes() == kOversizedBatchBytes);
    CHECK(ex.peak_retained_bytes() <= 2 * kItemBytes + kOversizedBatchBytes);
    CHECK(ex.oversized_batches_published() == 1);
    CHECK(ex.active_waiters() == 0);
    CHECK(ex.foreign_access_count() == 0);
}

// 7. #1922: Minimized presentation (drawing suspended while consumer keeps draining slots & acknowledging events) +
//    injected capture failure preserving last complete view and confirming capture runs outside the exchange lock.
void test_minimized_presentation_and_capture_failure() {
    constexpr size_t kItemBytes = 96;
    constexpr size_t kEventBudget = 64;

    BoundedExchangeConfig cfg;
    cfg.queue_capacity = 2;
    cfg.block_when_full = true;
    cfg.enforce_owner_stamps = true;
    cfg.max_event_bytes = kEventBudget;
    BoundedExchange ex(cfg);

    std::atomic<bool> producer_done{false};
    std::atomic<bool> lock_free_capture_ok{true};
    std::atomic<uint64_t> capture_fail_tick{10};
    std::atomic<bool> saw_capture_failure{false};
    std::atomic<uint64_t> total_committed_events{0};

    std::thread producer([&] {
        ex.bind_producer_owner();
        for (uint64_t t = 1; t <= 20; ++t) {
            uint64_t cursor = 0;
            const ExchangeStatus st = ex.capture_and_publish(
                [&](BoundedExchangeItem& out_item, std::vector<BoundedExchangeEvent>& out_events) -> bool {
                    // Prove NO exchange lock is held during capture by acquiring the latest view from inside capture!
                    const auto snap_view = ex.acquire();
                    if (snap_view.curr && !BoundedExchange::verify_pair_coherent(snap_view)) {
                        lock_free_capture_ok.store(false, std::memory_order_release);
                    }
                    if (t == capture_fail_tick.load(std::memory_order_acquire)) {
                        // Populate partial scratch data then fail: nothing may be exposed.
                        out_item = BoundedExchangeItem::make(1, 1, t, make_payload(1, t, 999, kItemBytes));
                        out_events = make_sized_events(t, 2, 16);
                        return false;
                    }
                    out_item = BoundedExchangeItem::make(1, 1, t, make_payload(1, t, 55, kItemBytes), false,
                                                         t * 33'000'000ull);
                    out_events = make_sized_events(t, 2, 16);  // 32 bytes <= 64
                    return true;
                },
                &cursor);
            if (t == capture_fail_tick.load(std::memory_order_acquire)) {
                if (st == ExchangeStatus::CaptureFailed) {
                    saw_capture_failure.store(true, std::memory_order_release);
                }
                continue;
            }
            if (st != ExchangeStatus::Ok) break;
            total_committed_events.store(cursor, std::memory_order_release);
        }
        producer_done.store(true, std::memory_order_release);
    });

    // Consumer runs in "minimized presentation" mode after tick 3: retains tick 3's drawn view untouched while
    // continuing to drain queued snapshots and acknowledge events so simulation never deadlocks on tiny budgets.
    ex.bind_consumer_owner();
    BoundedExchange::Pair retained_before_minimize;
    uint64_t acked_cursor = 0;
    uint64_t drawn_frames = 0;
    bool minimized = false;
    bool event_order_ok = true;

    while (!producer_done.load(std::memory_order_acquire) || ex.queued_count() > 0 || ex.pending_event_count() > 0) {
        const BoundedExchange::Pair pair = ex.acquire();
        if (!BoundedExchange::verify_pair_coherent(pair)) {
            event_order_ok = false;
            break;
        }
        if (pair.curr) {
            if (!minimized) {
                ++drawn_frames;
                if (pair.curr->tick >= 3) {
                    retained_before_minimize = pair;
                    minimized = true;  // suspend drawing; keep draining & acknowledging!
                }
            }
            // Even when minimized, consumer drains and acknowledges events in strict sequence order.
            if (pair.event_cursor > acked_cursor) {
                std::vector<BoundedExchangeEvent> evs;
                ex.peek_events(pair.event_cursor, evs);
                if (!verify_event_sequence_contiguous(evs, acked_cursor + 1, pair.event_cursor)) {
                    event_order_ok = false;
                    break;
                }
                if (ex.acknowledge_events(pair.event_cursor) != ExchangeStatus::Ok) {
                    event_order_ok = false;
                    break;
                }
                acked_cursor = pair.event_cursor;
            }
        }
        std::shared_ptr<const BoundedExchangeItem> popped;
        (void)ex.drain_one(popped);
        std::this_thread::yield();
    }

    producer.join();

    CHECK(event_order_ok);
    CHECK(lock_free_capture_ok.load(std::memory_order_acquire));
    CHECK(saw_capture_failure.load(std::memory_order_acquire));
    CHECK(ex.capture_failures() == 1);
    CHECK(ex.published() == 19);  // 20 ticks minus 1 injected capture failure
    CHECK(total_committed_events.load(std::memory_order_acquire) == 38);
    CHECK(acked_cursor == 38);
    CHECK(drawn_frames > 0 && minimized);
    CHECK(retained_before_minimize.curr != nullptr);
    CHECK(BoundedExchange::verify_pair_coherent(retained_before_minimize));
    CHECK(ex.slot_reuses() >= 19);
    CHECK(ex.peak_queued_count() <= 2);
    CHECK(ex.peak_pending_event_bytes() <= kEventBudget);
    CHECK(ex.peak_retained_bytes() <= 2 * kItemBytes + kEventBudget);
    CHECK(ex.active_waiters() == 0);

    // Direct single-threaded check: injected capture failure preserves exact last complete view and cursor.
    const BoundedExchange::Pair before_fail = ex.acquire();
    const uint64_t pub_before = ex.published();
    const uint64_t cur_before = ex.committed_cursor();
    ex.clear_producer_owner();
    const ExchangeStatus fail_st = ex.capture_and_publish(
        [](BoundedExchangeItem& it, std::vector<BoundedExchangeEvent>& evs) {
            it = BoundedExchangeItem::make(1, 1, 99, make_payload(1, 99, 1, kItemBytes));
            evs = make_sized_events(99, 3, 20);
            return false;
        });
    CHECK(fail_st == ExchangeStatus::CaptureFailed);
    CHECK(ex.published() == pub_before);
    CHECK(ex.committed_cursor() == cur_before);
    const BoundedExchange::Pair after_fail = ex.acquire();
    CHECK(BoundedExchange::verify_pair_coherent(after_fail));
    CHECK(after_fail.curr == before_fail.curr && after_fail.event_cursor == before_fail.event_cursor);
}

// 8. #1922: Out-of-band request_stop() wakes ALL saturation waits independently of queue capacity:
//    (a) event-budget wait, (b) drain-before-oversized wait, (c) wait-after-oversized consumption.
void test_out_of_band_stop_all_saturation_waits() {
    constexpr size_t kEventBudget = 48;

    // (a) Blocked on normal event byte budget (queue has capacity, events full).
    {
        BoundedExchangeConfig cfg;
        cfg.queue_capacity = 4;
        cfg.block_when_full = true;
        cfg.max_event_bytes = kEventBudget;
        BoundedExchange ex(cfg);

        std::atomic<bool> waiting{false};
        ex.set_hooks({[&](ExchangeHookPoint pt, uint64_t) {
            if (pt == ExchangeHookPoint::BeforeWait) waiting.store(true, std::memory_order_release);
        }});

        CHECK(ex.publish(BoundedExchangeItem::make(1, 1, 1, make_payload(1, 1, 1)), make_sized_events(1, 1, 40)) ==
              ExchangeStatus::Ok);
        ExchangeStatus st = ExchangeStatus::Ok;
        std::thread prod([&] {
            st = ex.publish(BoundedExchangeItem::make(1, 1, 2, make_payload(1, 2, 1)), make_sized_events(2, 1, 24));
        });
        CHECK(wait_until([&] { return waiting.load(std::memory_order_acquire) && ex.active_waiters() == 1; }));
        ex.request_stop();
        prod.join();
        CHECK(st == ExchangeStatus::Stopped);
        CHECK(ex.published() == 1);
        CHECK(ex.active_waiters() == 0);
    }

    // (b) Blocked in drain-before-oversized wait (waiting for older events to drain before oversized batch).
    {
        BoundedExchangeConfig cfg;
        cfg.queue_capacity = 4;
        cfg.block_when_full = true;
        cfg.max_event_bytes = kEventBudget;
        BoundedExchange ex(cfg);

        std::atomic<bool> waiting{false};
        ex.set_hooks({[&](ExchangeHookPoint pt, uint64_t) {
            if (pt == ExchangeHookPoint::BeforeWait) waiting.store(true, std::memory_order_release);
        }});

        CHECK(ex.publish(BoundedExchangeItem::make(1, 1, 1, make_payload(1, 1, 2)), make_sized_events(1, 1, 16)) ==
              ExchangeStatus::Ok);
        ExchangeStatus st = ExchangeStatus::Ok;
        std::thread prod([&] {
            st = ex.publish(BoundedExchangeItem::make(1, 1, 2, make_payload(1, 2, 2)), make_sized_events(2, 2, 48));
        });
        CHECK(wait_until([&] { return waiting.load(std::memory_order_acquire) && ex.active_waiters() == 1; }));
        ex.request_stop();
        prod.join();
        CHECK(st == ExchangeStatus::Stopped);
        CHECK(ex.published() == 1);
        CHECK(ex.oversized_batches_published() == 0);
        CHECK(ex.active_waiters() == 0);
    }

    // (c) Blocked in wait-after-oversized consumption (oversized batch already published intact; stop wakes cleanly).
    {
        BoundedExchangeConfig cfg;
        cfg.queue_capacity = 2;
        cfg.block_when_full = true;
        cfg.max_event_bytes = kEventBudget;
        BoundedExchange ex(cfg);

        std::atomic<bool> waiting{false};
        ex.set_hooks({[&](ExchangeHookPoint pt, uint64_t) {
            if (pt == ExchangeHookPoint::BeforeWait) waiting.store(true, std::memory_order_release);
        }});

        ExchangeStatus st = ExchangeStatus::Ok;
        uint64_t cursor = 0;
        std::thread prod([&] {
            st = ex.publish(BoundedExchangeItem::make(1, 1, 1, make_payload(1, 1, 3)), make_sized_events(1, 3, 32),
                            &cursor);
        });
        CHECK(wait_until([&] {
            return waiting.load(std::memory_order_acquire) && ex.active_waiters() == 1 && ex.published() == 1;
        }));
        ex.request_stop();
        prod.join();
        CHECK(st == ExchangeStatus::Stopped);
        CHECK(cursor == 3);
        CHECK(ex.oversized_batches_published() == 1);
        CHECK(ex.active_waiters() == 0);

        // Even after stop, the published oversized view and its intact event batch remain readable & coherent.
        const BoundedExchange::Pair p = ex.acquire();
        CHECK(BoundedExchange::verify_pair_coherent(p));
        CHECK(p.event_cursor == 3);
        std::vector<BoundedExchangeEvent> evs;
        ex.peek_events(p.event_cursor, evs);
        CHECK(verify_event_sequence_contiguous(evs, 1, 3));
    }
}

// 9. #1922: Missing and duplicated event detection across normal, empty, and oversized batches.
void test_missing_and_duplicated_event_detection() {
    BoundedExchangeConfig cfg;
    cfg.queue_capacity = 2;
    cfg.block_when_full = false;
    cfg.max_event_bytes = 64;
    BoundedExchange ex(cfg);

    // Tick 1: 0 events; Tick 2: 2 events (1..2); Tick 3: 0 events; Tick 4: 1 event (3).
    uint64_t c = 0;
    CHECK(ex.publish(BoundedExchangeItem::make(1, 1, 1, make_payload(1, 1, 11)), {}, &c) == ExchangeStatus::Ok);
    CHECK(c == 0);
    CHECK(ex.publish(BoundedExchangeItem::make(1, 1, 2, make_payload(1, 2, 11)), make_sized_events(2, 2, 16), &c) ==
          ExchangeStatus::Ok);
    CHECK(c == 2);
    CHECK(ex.publish(BoundedExchangeItem::make(1, 1, 3, make_payload(1, 3, 11)), {}, &c) == ExchangeStatus::Ok);
    CHECK(c == 2);
    CHECK(ex.publish(BoundedExchangeItem::make(1, 1, 4, make_payload(1, 4, 11)), make_sized_events(4, 1, 16), &c) ==
          ExchangeStatus::Ok);
    CHECK(c == 3);

    std::vector<BoundedExchangeEvent> evs;
    ex.peek_events(3, evs);
    CHECK(verify_event_sequence_contiguous(evs, 1, 3));

    // Confirm checker catches both a missing event (gap) and a duplicated event.
    std::vector<BoundedExchangeEvent> with_gap = evs;
    with_gap.erase(with_gap.begin() + 1);  // remove sequence 2 -> [1, 3]
    std::string why;
    CHECK(!verify_event_sequence_contiguous(with_gap, 1, 3, &why));
    CHECK(why.find("missing") != std::string::npos);

    std::vector<BoundedExchangeEvent> with_dup = evs;
    with_dup.insert(with_dup.begin() + 1, evs[0]);  // [1, 1, 2, 3]
    why.clear();
    CHECK(!verify_event_sequence_contiguous(with_dup, 1, 3, &why));
    CHECK(why.find("duplicated") != std::string::npos);

    // Acknowledge up to 2, then verify only event 3 remains (no re-delivery of 1..2).
    CHECK(ex.acknowledge_events(2) == ExchangeStatus::Ok);
    ex.peek_events(3, evs);
    CHECK(verify_event_sequence_contiguous(evs, 3, 3));
    CHECK(ex.acknowledge_events(3) == ExchangeStatus::Ok);
    CHECK(ex.pending_event_count() == 0 && ex.pending_event_bytes() == 0);
}

}  // namespace

int main(int argc, char** argv) {
    uint64_t single_seed = 0;
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], "--seed") == 0) {
            single_seed = std::strtoull(argv[++i], nullptr, 10);
        }
    }
    test_enumerated_hook_schedules();
    test_seeded_random_schedules(single_seed);
    test_foreign_owner_detection();
    test_deterministic_clock_and_stop_during_waits();
    test_capture_and_replay_failing_schedule();
    test_scripted_clock_saturation_and_oversized_batch();
    test_minimized_presentation_and_capture_failure();
    test_out_of_band_stop_all_saturation_waits();
    test_missing_and_duplicated_event_detection();
    if (g_fail != 0) {
        std::fprintf(stderr, "alamo_exchange_race_tests: %d failure(s)\n", g_fail);
        return 1;
    }
    std::printf("alamo_exchange_race_tests: ok\n");
    return 0;
}
