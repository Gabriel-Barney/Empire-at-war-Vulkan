// The thread an object's owner-thread-only methods run on, for debug asserts (#2077): clang has no race detector for Windows, so a
// call from a foreign thread has to trip where it happens.
//
//   assert(owner_.on_owner() && "ModelStreamer::update: frame thread only");
#pragma once
#include <atomic>
#include <thread>

namespace alamo::core {

class ThreadOwner {
public:
    // Whether the caller is the owner. The first call decides who that is, so an object may be built on another thread
    // than the one that uses it.
    bool on_owner() const noexcept {
        std::thread::id owner{};
        const std::thread::id me = std::this_thread::get_id();
        return owner_.compare_exchange_strong(owner, me, std::memory_order_acq_rel) || owner == me;
    }

private:
    mutable std::atomic<std::thread::id> owner_{};
};

}  // namespace alamo::core
