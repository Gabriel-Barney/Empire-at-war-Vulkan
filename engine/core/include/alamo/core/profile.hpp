// Tick profiler (OPT1, legacy docs/OPT1_PLAN.md): scoped timers per sim / AI system, worker busy time, and a ring of per-tick
// records with a percentile report.
//
// Determinism: this is wall-clock data and is write-only from the sim's point of view. Nothing here may feed game
// logic, saves, replays or the CRC, and sim code must never branch on a value read from this header. Disabled (the
// default), a Scope costs one relaxed atomic load.
//
// One profiler per process: start() it before a run, call begin_tick()/end_tick() from the thread that drives the sim,
// then read the report. Two sims ticking at once in one process mix their numbers (profiling is off in tests that do).
//
// Zone values are inclusive thread time summed over all threads that ran the zone in that tick, so a zone inside a
// parallel loop can exceed the tick's wall time. The "tick" zone is wall time.
#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace alamo::profile {

// limit: guard profiler zone registry (code-defined zones; extra -> kNoZone)
inline constexpr uint32_t kMaxZones = 320;  // 192 -> 320 so attract-battle tactical zones never crowd out galactic AI/Lua zones
// limit: dynamic profiler accumulators; more threads share slots, never refuses
inline constexpr uint32_t kMaxThreads = 32;     // accumulator slots; more threads share slots (still correct)
// limit: dynamic profiler busy slots; higher job slots fold into the last
inline constexpr uint32_t kMaxBusySlots = 32;   // job-system slots; slot 0 is the sim thread helping while it waits
// limit: guard fixed profiler workload classes (Simulation, Render, Streaming)
inline constexpr uint32_t kWorkloadCount = 3;
using ZoneId = uint16_t;
inline constexpr ZoneId kNoZone = 0xFFFF;

enum class Mode : uint8_t { Unknown = 0, Galactic = 1, SpaceBattle = 2, LandBattle = 3, Menu = 4 };
const char* mode_name(Mode m) noexcept;

// #1918: isolate simulation tick accumulators from render and background-streaming work.
enum class Workload : uint8_t { Simulation = 0, Render = 1, Streaming = 2 };
const char* workload_name(Workload w) noexcept;
Workload current_workload() noexcept;
Workload set_current_workload(Workload w) noexcept;  // returns previous workload

class WorkloadScope {
public:
    explicit WorkloadScope(Workload w) noexcept : prev_(set_current_workload(w)) {}
    ~WorkloadScope() { (void)set_current_workload(prev_); }
    WorkloadScope(const WorkloadScope&) = delete;
    WorkloadScope& operator=(const WorkloadScope&) = delete;

private:
    Workload prev_;
};

// Registers a zone name (idempotent: the same name returns the same id). Thread-safe. kNoZone when the table is full.
ZoneId register_zone(const char* name);
const char* zone_name(ZoneId id);
uint32_t zone_count();

namespace detail {
extern std::atomic<bool> g_enabled;
}
inline bool enabled() noexcept { return detail::g_enabled.load(std::memory_order_relaxed); }

int64_t now_ns() noexcept;                                              // monotonic clock
void add_zone_ns(ZoneId id, int64_t ns) noexcept;                       // into the calling thread's current workload
void add_zone_ns(Workload w, ZoneId id, int64_t ns) noexcept;           // into an explicit workload accumulator
void add_busy_ns(uint32_t slot, int64_t ns) noexcept;                   // job execution time on current workload + slot
void add_busy_ns(Workload w, uint32_t slot, int64_t ns) noexcept;       // job execution time on explicit workload + slot

// Independent per-workload accumulator snapshot (never reset by simulation begin_tick() for Render / Streaming).
struct WorkloadSnapshot {
    Workload workload = Workload::Simulation;
    uint64_t reset_epoch = 0;
    uint64_t zone_ns[kMaxZones] = {};
    uint64_t busy_ns[kMaxBusySlots] = {};
};
WorkloadSnapshot workload_snapshot(Workload w);
void reset_workload(Workload w);

// RAII timer. `ALAMO_PROFILE_SCOPE("name")` registers the zone once per call site.
class Scope {
public:
    explicit Scope(ZoneId id, Workload w = current_workload()) noexcept
        : id_(id), workload_(w), t0_(enabled() && id != kNoZone ? now_ns() : -1) {}
    ~Scope() {
        if (t0_ >= 0) add_zone_ns(workload_, id_, now_ns() - t0_);
    }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

private:
    ZoneId id_;
    Workload workload_;
    int64_t t0_;
};

// Consecutive steps of one code path on the calling thread (SIMP sp0): each mark charges the time since the previous mark
// (or construction) to a zone, so a zone can be split into steps without wrapping each step in a block. Disabled at
// construction = every mark is a no-op. `ALAMO_PROFILE_STEP(steps, "name")` registers the zone once per call site.
class Steps {
public:
    explicit Steps(Workload w = current_workload()) noexcept : workload_(w), t_(enabled() ? now_ns() : -1) {}
    void mark(ZoneId id) noexcept {
        if (t_ < 0) return;
        const int64_t t = now_ns();
        if (id != kNoZone) add_zone_ns(workload_, id, t - t_);
        t_ = t;
    }

private:
    Workload workload_;
    int64_t t_;
};

#define ALAMO_PROFILE_CAT2(a, b) a##b
#define ALAMO_PROFILE_CAT(a, b) ALAMO_PROFILE_CAT2(a, b)
#define ALAMO_PROFILE_SCOPE(name)                                                                           \
    static const ::alamo::profile::ZoneId ALAMO_PROFILE_CAT(alamo_pz_, __LINE__) =                           \
        ::alamo::profile::register_zone(name);                                                              \
    ::alamo::profile::Scope ALAMO_PROFILE_CAT(alamo_ps_, __LINE__)(ALAMO_PROFILE_CAT(alamo_pz_, __LINE__))
#define ALAMO_PROFILE_STEP(steps, name)                                                                     \
    do {                                                                                                    \
        static const ::alamo::profile::ZoneId alamo_pstep_ = ::alamo::profile::register_zone(name);         \
        (steps).mark(alamo_pstep_);                                                                         \
    } while (0)

// One closed tick. Values saturate at ~4.29 s (uint32 ns).
struct TickRecord {
    uint64_t frame = 0;
    uint64_t start_ns = 0;  // monotonic profile::now_ns() at begin_tick()
    uint64_t end_ns = 0;    // monotonic profile::now_ns() at end_tick() (>= start_ns)
    uint32_t total_ns = 0;
    Mode mode = Mode::Unknown;
    uint32_t zone_ns[kMaxZones] = {};
    uint32_t busy_ns[kMaxBusySlots] = {};
};

// Atomic snapshot of completed tick records plus session/cursor metadata for F11 / Shift+F11 / final reports.
struct PublishedSnapshot {
    uint64_t session = 0;       // monotonic session id bumped on start()
    uint64_t closed_ticks = 0;  // total completed ticks in `session` when snapshotted
    std::vector<TickRecord> ticks;  // completed ticks only, oldest first
};

// ---- session control (synchronized with sim owner safe points) ----
// Allocates the simulation tick ring (oldest ticks are overwritten) and turns timing on. Calling it again restarts.
// Safe to invoke concurrently or mid-tick: in-flight ticks are never torn or double-counted, and Render / Streaming
// accumulators are never reset.
void start(uint32_t ring_ticks = 16384);
void stop();                                                 // timing off; previously completed ticks stay readable
void begin_tick(uint64_t frame, Mode mode = Mode::Unknown);  // simulation owner thread; resets Simulation accumulators only
void lap_impl(const char* zone);
// Time since the previous lap / begin_tick goes to `zone` (sim thread only, Simulation workload); no-op when off or outside a tick.
inline void lap(const char* zone) {
    if (enabled()) lap_impl(zone);
}
void end_tick();                   // closes and atomically publishes the completed simulation tick record
uint64_t session_id();             // current session id (bumped on start())
uint64_t ticks_recorded();         // ticks closed since start() (may exceed the ring size)
uint32_t ring_capacity();          // currently allocated ring size (0 before start)
// Completed ring contents, oldest first; at most the newest `max_ticks`. Safe to call concurrently with ticks & rollover.
std::vector<TickRecord> snapshot(uint32_t max_ticks = 0xFFFFFFFFu);
PublishedSnapshot snapshot_completed(uint32_t max_ticks = 0xFFFFFFFFu);
// Atomically returns completed ticks strictly after `after_closed` in `expected_session` (or newest ticks if session changed).
PublishedSnapshot snapshot_since(uint64_t expected_session, uint64_t after_closed,
                                 uint32_t max_ticks = 0xFFFFFFFFu);

// ---- report ----
struct ZoneStat {
    std::string name;
    uint64_t active_ticks = 0;     // ticks with a non-zero value
    double mean_ms = 0, p50_ms = 0, p99_ms = 0, max_ms = 0;  // over all recorded ticks (zero when idle)
    double share = 0;              // total zone time / total tick time
};
struct WorstTick {
    uint64_t frame = 0;
    Mode mode = Mode::Unknown;
    double total_ms = 0;
    std::vector<std::pair<std::string, double>> top;  // biggest zones of that tick, ms
};
struct Report {
    Mode mode = Mode::Unknown;      // set when every tick shares one known mode (or per-mode sub-report)
    uint64_t ticks = 0;
    double mean_ms = 0, p50_ms = 0, p99_ms = 0, max_ms = 0;
    double budget_ms = 0;
    uint64_t over_budget = 0;
    std::vector<ZoneStat> zones;    // by share, largest first
    std::vector<WorstTick> worst;   // by total, largest first
    std::vector<double> busy_share; // per job slot: busy time / total tick time (empty slots dropped)
};
struct ModeReport {
    Mode mode = Mode::Unknown;
    Report report;
};
// Builds the report from the ring. budget_ms: the tick length that counts as a spike (default one 30 Hz tick).
Report build_report(const std::vector<TickRecord>& ticks, double budget_ms = 1000.0 / 30.0, uint32_t worst_count = 20);
std::string format_report(const Report& r);
// Per-mode reports (Galactic, SpaceBattle, LandBattle, Menu, Unknown — only non-empty buckets included).
std::vector<ModeReport> build_mode_reports(const std::vector<TickRecord>& ticks,
                                           double budget_ms = 1000.0 / 30.0, uint32_t worst_count = 20);
// Overall report, followed by per-mode breakdowns whenever ticks span more than one mode.
std::string format_mode_reports(const std::vector<TickRecord>& ticks,
                                double budget_ms = 1000.0 / 30.0, uint32_t worst_count = 20);

}  // namespace alamo::profile
