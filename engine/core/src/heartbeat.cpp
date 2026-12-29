#include "alamo/core/heartbeat.hpp"

#include "alamo/core/log.hpp"

#include <atomic>
#include <cassert>
#include <windows.h>

namespace alamo::diagnostics {
namespace {
static_assert(std::atomic<Heartbeat>::is_always_lock_free);
struct alignas(64) Slot {
    std::atomic<Heartbeat> sample{};
};
Slot slots[kThreadSlots];
thread_local Slot* current = nullptr;
thread_local Heartbeat local;

void publish(bool busy) noexcept {
    if (!current) return;
    local.busy = busy;
    ++local.counter;
    current->sample.store(local, std::memory_order_relaxed);
}
}  // namespace

const char* thread_name(ThreadRole role) noexcept {
    switch (role) {
        case ThreadRole::Render: return "Main/render";
        case ThreadRole::Headless: return "Headless";
        case ThreadRole::Simulation: return "Simulation";
        case ThreadRole::BattleAI: return "Battle AI";
        case ThreadRole::Audio: return "Audio loader";
        case ThreadRole::Worker: return "Frame worker";
        case ThreadRole::Background: return "Background worker";
        case ThreadRole::Test: return "Hang test";
    }
    return "Unknown";
}

Heartbeat heartbeat(size_t slot) noexcept { return slots[slot].sample.load(std::memory_order_relaxed); }

WatchThread::WatchThread(ThreadRole role) noexcept {
    assert(!current);
    wchar_t name[64]{};
    MultiByteToWideChar(CP_UTF8, 0, thread_name(role), -1, name, 64);
    SetThreadDescription(GetCurrentThread(), name);
    local = {GetCurrentThreadId(), 0, role, false};
    for (auto& slot : slots) {
        Heartbeat empty{};
        if (slot.sample.compare_exchange_strong(empty, local, std::memory_order_relaxed)) {
            current = &slot;
            break;
        }
    }
}

WatchThread::~WatchThread() {
    assert(!current || local.id == GetCurrentThreadId());
    if (current) current->sample.store({}, std::memory_order_relaxed);
    current = nullptr;
}

void publish_headless_tick(uint64_t tick) noexcept {
    // GameSession publishes its own tick, including parked and replacement sessions.
    if (current && local.role == ThreadRole::Headless) log::publish_tick(tick);
}

Work::Work(bool busy) noexcept : previous_(local.busy) { publish(busy); }
Work::~Work() { publish(previous_); }
}  // namespace alamo::diagnostics
