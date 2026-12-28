#include "alamo/core/diagnostics.hpp"

#include <atomic>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "alamo/core/log.hpp"

namespace alamo::diagnostics {
namespace {
static_assert(std::atomic<char>::is_always_lock_free && std::atomic<uint64_t>::is_always_lock_free);

// One spare slot keeps the last complete publication intact if the writer faults.
// Readers skip a slot if it wrapped during the copy. Atomic bytes avoid racing a
// concurrent overwrite, even for a rejected copy. No retries on a stopped writer.
template <size_t Count, size_t Width>
class History {
    struct Slot {
        std::atomic<uint64_t> sequence{0};
        std::atomic<char> bytes[Width]{};
    };
    Slot slots_[Count + 1];
    std::atomic<uint64_t> last_{0};

public:
    void append(std::string_view text) noexcept {
        const auto seq = last_.load(std::memory_order_relaxed) + 1;
        auto& slot = slots_[seq % (Count + 1)];
        slot.sequence.store(0, std::memory_order_relaxed);
        size_t n = 0;
        const bool truncated = text.size() >= Width;
        if (truncated) {
            size_t limit = Width - 4;
            while (limit && (static_cast<unsigned char>(text[limit]) & 0xc0) == 0x80) --limit;
            text = text.substr(0, limit);
        }
        for (char c : text) slot.bytes[n++].store(c, std::memory_order_release);
        if (truncated)
            for (int i = 0; i < 3; ++i) slot.bytes[n++].store('.', std::memory_order_release);
        slot.bytes[n].store('\0', std::memory_order_release);
        slot.sequence.store(seq, std::memory_order_release);
        last_.store(seq, std::memory_order_release);
    }

    char* copy(char* out) const noexcept {
        const auto last = last_.load(std::memory_order_acquire);
        for (auto seq = last > Count ? last - Count + 1 : 1; seq <= last; ++seq) {
            const auto& slot = slots_[seq % (Count + 1)];
            if (slot.sequence.load(std::memory_order_acquire) != seq) continue;
            char* next = out;
            for (const auto& byte : slot.bytes) {
                const char c = byte.load(std::memory_order_acquire);
                if (!c) break;
                *next++ = c;
            }
            if (slot.sequence.load(std::memory_order_acquire) != seq) continue;
            *next++ = '\n';
            out = next;
        }
        return out;
    }
};

constexpr size_t line_bytes = 2304, session_bytes = 4096, mod_bytes = 32768;
static_assert(log::kRecentLines * line_bytes + session_bytes + mod_bytes + 256 <= kSnapshotBytes);
History<log::kRecentLines, line_bytes> lines;
History<1, session_bytes> session;
History<1, mod_bytes> mods;
std::mutex publishers;
// A dedicated load parks the outgoing game until the candidate passes its
// readiness hook. Only publishers touch these records, never the dump thread.
struct LiveSession {
    const void* owner;
    std::string text;
    uint64_t parked_tick;
    SessionStatus status;
};
std::vector<LiveSession> live;

// Keep the last session visible to Command Center after exit. A new game or a
// failed dedicated load can replace it, even when the log channels are filtered.
void publish_session() {
    const LiveSession& current = live.back();
    session.append(current.text);
    // A menu demo owns crash context, but leaves the last player's bug report intact.
    if (current.status == SessionStatus::Demo) return;
    static SessionStatus reported = SessionStatus::Clean;
    if (reported != current.status) {
        reported = current.status;
        std::puts(reported == SessionStatus::Cheated ? "alamo: cheated session" : "alamo: clean session");
        std::fflush(stdout);
    }
}
}  // namespace

void set_session(const void* owner, uint32_t seed, std::string_view mode, std::string_view map, SessionStatus status) {
    std::string text = status == SessionStatus::Cheated ? "cheated: yes\n" : "";
    text += "seed: " + std::to_string(seed) + "\nmode: ";
    text.append(mode).append("\nmap: ").append(map.empty() ? "none" : map);
    std::lock_guard lock(publishers);
    if (!live.empty()) live.back().parked_tick = log::current_tick();
    std::erase_if(live, [owner](const auto& s) { return s.owner == owner; });
    live.push_back({owner, std::move(text), 0, status});
    publish_session();
}

void end_session(const void* owner) {
    std::lock_guard lock(publishers);
    const bool current = !live.empty() && live.back().owner == owner;
    std::erase_if(live, [owner](const auto& s) { return s.owner == owner; });
    if (!current) return;
    if (live.empty()) {
        session.append("session: none");
        log::publish_tick(0);
    } else {
        publish_session();
        log::publish_tick(live.back().parked_tick);
    }
}

void set_mods(std::string_view load_order) {
    std::lock_guard lock(publishers);
    mods.append(load_order.empty() ? "none" : load_order);
}

void record_line(std::string_view line) noexcept { lines.append(line); }

size_t copy_snapshot(std::span<char, kSnapshotBytes> storage) noexcept {
    char* out = storage.data();
    char* p = out;
    auto add = [&](std::string_view s) {
        std::memcpy(p, s.data(), s.size());
        p += s.size();
    };
    p = session.copy(p);
    if (p == out) add("session: none\n");
    add("tick: ");
    p = std::to_chars(p, p + 24, log::current_tick()).ptr;
    add("\nmods in load order: ");
    char* end = mods.copy(p);
    if (end == p) add("none\n");
    else p = end;
    add("recent log:\n");
    return static_cast<size_t>(lines.copy(p) - out);
}

}  // namespace alamo::diagnostics
