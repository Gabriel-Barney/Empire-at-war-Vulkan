// A value no other object of the process has or had, for caches that outlive what they describe: an address comes back
// after a free, an id does not. A copy or an assignment is new content, so it takes a new id.
// Compare ids only for equality. They depend on the order objects are made in: never hash, save or simulate with one.
#pragma once
#include <atomic>
#include <cstdint>

namespace alamo {

class InstanceId {
public:
    InstanceId() noexcept : value_(next()) {}
    InstanceId(const InstanceId&) noexcept : value_(next()) {}
    InstanceId& operator=(const InstanceId&) noexcept {
        value_ = next();
        return *this;
    }
    uint64_t value() const noexcept { return value_; }  // never 0

private:
    static uint64_t next() noexcept {
        static std::atomic<uint64_t> last{0};
        return last.fetch_add(1, std::memory_order_relaxed) + 1;
    }
    uint64_t value_;
};

}  // namespace alamo
