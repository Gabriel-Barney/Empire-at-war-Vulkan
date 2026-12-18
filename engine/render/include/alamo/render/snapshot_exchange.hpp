// #1905 (03): coherent, immutable battle snapshot publication across simulation and presentation.
// A PublishedSnapshot bundles one completed tick's poses (SimSnapshot), pinned immutable tables (SnapshotTypeTable,
// BeamStyleTable), timing metadata, optional host payloads (copied HUD values, appearance inputs), copy cost metrics,
// and an event cursor whose batch was committed before publication. Zero borrowed store, Lua, map, GPU or animation
// pointers may cross this boundary.
#pragma once
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <vector>

#include "alamo/render/sim_snapshot.hpp"

namespace alamo::render {

class BeamStyleTable;

// Estimated owned heap bytes of a SimSnapshot (excluding shared static/game data).
size_t snapshot_bytes(const SimSnapshot& s);

struct SnapshotTiming {
    uint64_t generation = 0;          // session generation
    uint64_t mode_instance = 0;       // tactical mode instance
    uint64_t tick = 0;
    uint64_t completed_ns = 0;        // monotonic completion time of this tick
    uint64_t prior_completed_ns = 0;  // monotonic completion time of the previous tick
    uint32_t period_ms = 33;          // active simulation pacing period
    bool paused = false;
    bool discontinuity = false;       // reset interpolation (load, mode switch, first tick or explicit reset)
};

// Interpolation factor in [0, 1] from published timing: clamps late frames to 1.0 and resets to 1.0 on discontinuities.
float snapshot_alpha(const SnapshotTiming& timing, uint64_t now_ns);

// Owned sequenced event committed into SnapshotExchange before the publication that exposes its cursor.
struct SnapshotEvent {
    uint64_t sequence = 0;  // assigned monotonically by SnapshotExchange::publish
    uint64_t tick = 0;
    uint32_t kind = 0;
    std::vector<uint8_t> payload;
};

// Immutable publication of one completed tick. Wrap in std::shared_ptr<const PublishedSnapshot> on publish.
struct PublishedSnapshot {
    std::shared_ptr<const SimSnapshot> snapshot;
    std::shared_ptr<const SnapshotTypeTable> table;
    std::shared_ptr<const BeamStyleTable> beam_styles;
    // Host-owned immutable payloads published atomically alongside poses and timing (e.g. TacticalHudCopy and
    // #1906 appearance inputs) without coupling alamo_render_sim to UI or session types.
    std::shared_ptr<const void> hud_payload;
    std::shared_ptr<const void> appearance_payload;
    SnapshotTiming timing;
    uint64_t event_cursor = 0;  // highest committed event sequence visible with this publication
    size_t copy_bytes = 0;      // snapshot_bytes + attached payload bytes copied for this tick
    double copy_ms = 0.0;       // wall-clock capture + copy duration in milliseconds
};

// Thread-safe exchange of the latest coherent pair (prev, curr) and committed tick events.
// Commits each event batch BEFORE exposing its cursor, resets `prev` on discontinuities or generation/mode changes,
// and never mutates any previously acquired Pair across later producer ticks.
class SnapshotExchange {
public:
    struct Pair {
        std::shared_ptr<const PublishedSnapshot> prev;
        std::shared_ptr<const PublishedSnapshot> curr;
        uint64_t event_cursor = 0;
        uint64_t published = 0;

        SnapshotBuffer::Pair snapshots() const {
            return {prev ? prev->snapshot : nullptr, curr ? curr->snapshot : nullptr};
        }
    };

    // Commits `events` (assigning contiguous sequence numbers), stamps `pub.event_cursor`, then publishes `pub`.
    // Returns the highest committed event sequence cursor.
    uint64_t publish(PublishedSnapshot pub, std::vector<SnapshotEvent> events = {});

    // Acquires one coherent immutable pair + committed event cursor to hold across an entire presentation frame.
    Pair acquire() const;

    // Copies committed events with sequence <= up_to_cursor in ascending sequence order (non-destructive).
    void peek_events(uint64_t up_to_cursor, std::vector<SnapshotEvent>& out) const;

    // Removes acknowledged events with sequence <= up_to_cursor.
    void acknowledge_events(uint64_t up_to_cursor);

    // Resets the published pair and pending event queue (mode switch / teardown).
    void clear();

    uint64_t committed_cursor() const;
    uint64_t published() const;
    // Retained bytes of the currently held exchange pair (prev + curr) plus unacknowledged event payloads.
    size_t retained_bytes() const;
    size_t pending_event_count() const;

private:
    mutable std::mutex mutex_;
    Pair pair_;
    std::deque<SnapshotEvent> events_;
    uint64_t committed_seq_ = 0;
};

}  // namespace alamo::render