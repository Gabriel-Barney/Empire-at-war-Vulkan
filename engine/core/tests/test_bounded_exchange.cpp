// #1921 (09h): Controlled-schedule race tests for the standalone BoundedExchange library (no game or GPU).
// Supports --seed <N> (re-run a single random schedule) and --replay <steps> (replay a captured hook schedule).
#include <atomic>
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

std::vector<uint8_t> make_payload(uint64_t gen, uint64_t tick, uint64_t seed) {
    std::vector<uint8_t> bytes(64);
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

            BoundedExchange ex(cfg);
            ScheduleRecord trace;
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
                if (!error_found.exchange(true)) error_msg = msg; ex.request_stop();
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
                while ((!producer_done.load(std::memory_order_acquire) || ex.queued_count() > 0) && !error_found.load(std::memory_order_acquire) && spins < 200000) {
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

    BoundedExchange ex(cfg);
    ScheduleRecord trace;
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
        if (!failed.exchange(true)) fail_reason = msg; ex.request_stop();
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
        while ((!producer_done.load(std::memory_order_acquire) || ex.queued_count() > 0) && !failed.load(std::memory_order_acquire) && iter < 200000) {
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
    while (!entered_wait.load(std::memory_order_acquire)) std::this_thread::yield();
    clock.advance_ns(10'000'000ull);
    waiter.join();
    CHECK(wait_st == ExchangeStatus::Timeout);
    CHECK(ex.active_waiters() == 0);

    // Consumer wait wakes on request_stop() without leaking a wait.
    entered_wait.store(false, std::memory_order_release);
    std::thread waiter_stop([&] {
        wait_st = ex.wait_for_publish(0, out_pair, 0, nullptr);
    });
    while (!entered_wait.load(std::memory_order_acquire)) std::this_thread::yield();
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
    while (!entered_wait.load(std::memory_order_acquire)) std::this_thread::yield();
    ex.request_stop();
    blocked_prod.join();
    CHECK(pub_st == ExchangeStatus::Stopped);
    CHECK(ex.active_waiters() == 0);
}

// 5. Capture and replay a failing schedule (using a deliberately corrupted probe copy, never mutating the exchange).
void test_capture_and_replay_failing_schedule() {
    auto run_probe = [](uint64_t seed, std::string& out_schedule, uint64_t& out_fail_step) -> bool {
        BoundedExchange ex({2, false, true});
        ScheduleRecord rec;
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
    if (g_fail != 0) {
        std::fprintf(stderr, "alamo_exchange_race_tests: %d failure(s)\n", g_fail);
        return 1;
    }
    std::printf("alamo_exchange_race_tests: ok\n");
    return 0;
}