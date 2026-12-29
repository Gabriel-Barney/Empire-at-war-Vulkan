#pragma once
#include <cstdint>
#include <span>
#include <string_view>

namespace alamo::diagnostics {

enum class SessionStatus { Clean, Cheated, Demo };

// Host updates on successful session or mode changes. The opaque owner is only
// compared, so retiring a replaced session cannot clear the new one.
void set_session(const void* owner, uint32_t seed, std::string_view mode, std::string_view map,
                 SessionStatus status = SessionStatus::Clean);
void end_session(const void* owner);
void set_mods(std::string_view load_order);

// One writer, serialized by the logger. Readers never enter the logger.
void record_line(std::string_view line) noexcept;

// For dump and hang reports. Caller supplies static storage, not stack space.
// Returns the number of bytes written, without a terminator. No heap or locks.
inline constexpr size_t kSnapshotBytes = 512 * 1024;
size_t copy_snapshot(std::span<char, kSnapshotBytes> storage) noexcept;

}  // namespace alamo::diagnostics
