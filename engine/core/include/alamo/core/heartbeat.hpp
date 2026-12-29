#pragma once

#include <cstddef>
#include <cstdint>

namespace alamo::diagnostics {

enum class ThreadRole : uint8_t { Render, Headless, Simulation, BattleAI, Audio, Worker, Background, Test };
const char* thread_name(ThreadRole role) noexcept;

// One atomic sample, including identity so a replacement thread starts with a fresh deadline.
struct Heartbeat {
    uint32_t id{};
    uint16_t counter{};
    ThreadRole role{};
    bool busy{};
    bool operator==(const Heartbeat&) const = default;
};

// limit: guard preallocated hang samples, including foreground and background job pools
inline constexpr size_t kThreadSlots = 1024;
Heartbeat heartbeat(size_t slot) noexcept;
void publish_headless_tick(uint64_t tick) noexcept;

// One registration per thread. Outside a Work scope the thread is intentionally idle.
class WatchThread {
public:
    explicit WatchThread(ThreadRole role) noexcept;
    ~WatchThread();
    WatchThread(const WatchThread&) = delete;
    WatchThread& operator=(const WatchThread&) = delete;
};

class Work {
public:
    explicit Work(bool busy = true) noexcept;
    ~Work();
    Work(const Work&) = delete;
    Work& operator=(const Work&) = delete;

private:
    bool previous_;
};

struct StallState {
    Heartbeat last{};
    uint64_t since_ms{};
    bool reported{};

    // A zero threshold suspends observation (e.g. while debugging).
    bool observe(Heartbeat sample, uint64_t now_ms, uint64_t threshold_ms) noexcept {
        if (last != sample) {
            reported = false;
            last = sample;
            since_ms = now_ms;
            return false;
        }
        if (!threshold_ms) since_ms = now_ms;
        if (!threshold_ms || !sample.busy || reported || now_ms - since_ms < threshold_ms) return false;
        reported = true;
        return true;
    }
};

}  // namespace alamo::diagnostics
