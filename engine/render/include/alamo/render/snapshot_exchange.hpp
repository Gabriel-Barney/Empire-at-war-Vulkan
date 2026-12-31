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
#include <atomic>
#include <mutex>
#include <thread>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "alamo/render/sim_snapshot.hpp"
#include "alamo/render/weather_fx.hpp"

namespace alamo::render {

class BeamStyleTable;
struct PublishedReinforceOverlay;

// Estimated owned heap bytes of a SimSnapshot (excluding shared static/game data).
size_t snapshot_bytes(const SimSnapshot& s);

// The benchmark and retained-view stamp sample only the tick, collection sizes, object identity,
// owner, flags, visibility, position and health fraction. Reading every payload (including strings
// and fog texels) on every publication would slow the exchange. Use SimSnapshot::digest()
// for full comparisons. Benchmark CSV snapshot_digest values are comparable within one build.
uint64_t snapshot_sample(const SimSnapshot& s);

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
    std::vector<uint8_t> payload{};
    std::shared_ptr<const void> data{};  // #1911 (04b): optional immutable typed event payload
    size_t data_bytes = 0;
};

// #1906 (04a): owned particle emitter show/hide bitmasks captured from Lua Show_Emitter at a tick.
struct PublishedEmitterOverride {
    uint8_t show = 0;
    uint8_t hide = 0;
};

// #1906 (04a): immutable per-tick appearance inputs captured alongside a SimSnapshot so rendering never reaches
// back into GameSession, TacticalBattle, StorySession or AnimWorld after capture.
struct PublishedAppearance {
    std::unordered_map<objects::ObjectId, std::vector<std::string>> hidden_meshes;   // Lua Hide_Sub_Object
    std::unordered_map<objects::ObjectId, std::string> hidden_proxies;               // #1294 spent flame emitter proxy
    std::unordered_map<objects::ObjectId, PublishedEmitterOverride> emitter_overrides;  // Lua Show_Emitter
    uint32_t environment_index = 0;
    WeatherView weather;
    bool fog_master = true;
    bool fog_distance = true;
    bool fow_render_hidden = false;
    // Immutable evaluated animation pose & per-bone visibility cache (std::shared_ptr<const AnimPoseCache> when
    // ALAMO_RENDER_HAVE_ANIM_DRIVER is enabled), evaluated on the simulation owner's JobSystem at capture time.
    std::shared_ptr<const void> anim_poses;
    size_t anim_pose_bytes = 0;

    std::span<const std::string> hidden_sub_objects(objects::ObjectId id) const;
    std::string_view hidden_proxy(objects::ObjectId id) const;
    PublishedEmitterOverride emitter_override(objects::ObjectId id) const;
};

size_t appearance_bytes(const PublishedAppearance& a);

// Immutable publication of one completed tick. Wrap in std::shared_ptr<const PublishedSnapshot> on publish.
struct PublishedSnapshot {
    std::shared_ptr<const SimSnapshot> snapshot;
    std::shared_ptr<const SnapshotTypeTable> table;
    std::shared_ptr<const BeamStyleTable> beam_styles;
    // Host-owned immutable HUD copy published atomically alongside poses and timing without coupling alamo_render_sim to UI.
    std::shared_ptr<const void> hud_payload;
    // #1914 (05c): host-owned immutable copied order-feedback facts published alongside poses and HUD copy.
    std::shared_ptr<const void> order_facts_payload;
    // #1916 (07): host-owned immutable published pick & formation view captured alongside poses.
    std::shared_ptr<const void> pick_view_payload;
    // #1934 (Simulation 17): host-owned immutable per-tick land/space overlay & radar delta batch.
    std::shared_ptr<const void> overlay_radar_payload;
    // #2069: host-owned immutable facts for the battle cam and the smoke probes (game::BattleSceneFacts).
    std::shared_ptr<const void> scene_facts_payload;
#ifdef ALAMO_DEV_TOOLS
    std::shared_ptr<const void> debug_payload;
#endif
    // #1906: immutable battle appearance inputs (poses, sub-mesh visibility, flame proxies, emitters, weather, fog flags).
    std::shared_ptr<const PublishedAppearance> appearance;
    // #1917 (07a): immutable space reinforcement overlay inputs (grid geometry + non-allied prevention circles).
    std::shared_ptr<const PublishedReinforceOverlay> reinforce_overlay;
    SnapshotTiming timing;
    uint64_t event_cursor = 0;  // highest committed event sequence visible with this publication
    size_t copy_bytes = 0;      // snapshot_bytes + appearance_bytes + HUD bytes copied for this tick
    double copy_ms = 0.0;       // wall-clock capture + copy duration in milliseconds
    uint64_t integrity_digest = 0;  // #1921: retained-view immutability digest stamped at publish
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

    // #1921 (09h): optional owner thread stamps and retained-view immutability verification.
    void bind_producer_owner(std::thread::id tid = std::this_thread::get_id());
    void clear_producer_owner();
    void bind_consumer_owner(std::thread::id tid = std::this_thread::get_id());
    void clear_consumer_owner();
    uint64_t foreign_access_count() const;
    static uint64_t compute_integrity_digest(const PublishedSnapshot& pub);
    static bool verify_retained_pair(const Pair& pair);

private:
    mutable std::mutex mutex_;
    Pair pair_;
    std::deque<SnapshotEvent> events_;
    uint64_t committed_seq_ = 0;
    mutable std::mutex owner_mutex_;
    bool has_producer_owner_ = false;
    std::thread::id producer_owner_{};
    bool has_consumer_owner_ = false;
    std::thread::id consumer_owner_{};
    std::atomic<uint64_t> foreign_accesses_{0};
};

}  // namespace alamo::render