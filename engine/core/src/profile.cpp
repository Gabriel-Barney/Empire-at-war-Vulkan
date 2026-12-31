#include "alamo/core/profile.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>

namespace alamo::profile {

namespace detail {
std::atomic<bool> g_enabled{false};
}

namespace {

constexpr size_t kNameChars = 48;

struct ZoneTable {
    std::mutex mu;
    char names[kMaxZones][kNameChars] = {};
    std::atomic<uint32_t> count{0};
};
ZoneTable& zones() {
    static ZoneTable t;
    return t;
}

struct alignas(64) ThreadAcc {
    std::atomic<int64_t> ns[kMaxZones];
    ThreadAcc() {
        for (auto& v : ns) v.store(0, std::memory_order_relaxed);
    }
};

struct WorkloadCounters {
    ThreadAcc acc[kMaxThreads];
    std::atomic<int64_t> busy[kMaxBusySlots];
    std::atomic<uint64_t> reset_epoch{0};
    WorkloadCounters() {
        for (auto& b : busy) b.store(0, std::memory_order_relaxed);
    }
};

constexpr uint32_t workload_index(Workload w) noexcept {
    const auto idx = static_cast<uint32_t>(w);
    return idx < kWorkloadCount ? idx : 0u;
}

void clear_workload(WorkloadCounters& wc) noexcept {
    for (auto& a : wc.acc)
        for (auto& v : a.ns) v.store(0, std::memory_order_relaxed);
    for (auto& b : wc.busy) b.store(0, std::memory_order_relaxed);
    wc.reset_epoch.fetch_add(1, std::memory_order_release);
}

thread_local Workload t_workload = Workload::Simulation;

// Per-thread tick capture state so concurrent SimHosts with profiling OFF never touch shared tick fields.
enum class LocalTick : uint8_t { None = 0, Uncaptured = 1, Captured = 2 };
thread_local LocalTick t_tick = LocalTick::None;

struct State {
    WorkloadCounters workloads[kWorkloadCount];
    std::atomic<uint32_t> next_thread{0};

    std::mutex mu;
    std::vector<TickRecord> ring;
    uint64_t session_id = 0;
    uint64_t toggle_epoch = 0;
    uint64_t closed = 0;
    bool capture_enabled = false;

    // Sim-owner tick state (written only while capture_enabled is true on the single profiled sim owner thread).
    std::atomic<bool> in_tick{false};
    uint64_t tick_session_id = 0;
    uint64_t tick_toggle_epoch = 0;
    int64_t tick_start = 0;
    int64_t lap_at = 0;
    uint64_t tick_frame = 0;
    Mode tick_mode = Mode::Unknown;
    TickRecord staging{};
};
State& st() {
    static State s;
    return s;
}

uint32_t thread_slot() {
    thread_local uint32_t slot = st().next_thread.fetch_add(1, std::memory_order_relaxed) % kMaxThreads;
    return slot;
}

uint32_t clamp_u32(int64_t v) {
    if (v <= 0) return 0;
    return v > 0xFFFFFFFFll ? 0xFFFFFFFFu : static_cast<uint32_t>(v);
}

}  // namespace

const char* mode_name(Mode m) noexcept {
    switch (m) {
        case Mode::Galactic: return "galactic";
        case Mode::SpaceBattle: return "space";
        case Mode::LandBattle: return "land";
        case Mode::Menu: return "menu/load";
        case Mode::Unknown: break;
    }
    return "unknown";
}

const char* workload_name(Workload w) noexcept {
    switch (w) {
        case Workload::Simulation: return "simulation";
        case Workload::Render: return "render";
        case Workload::Streaming: return "streaming";
    }
    return "simulation";
}

Workload current_workload() noexcept { return t_workload; }

Workload set_current_workload(Workload w) noexcept {
    const Workload prev = t_workload;
    t_workload = static_cast<uint32_t>(w) < kWorkloadCount ? w : Workload::Simulation;
    return prev;
}

ZoneId register_zone(const char* name) {
    ZoneTable& t = zones();
    std::lock_guard lk(t.mu);
    const uint32_t n = t.count.load(std::memory_order_relaxed);
    for (uint32_t i = 0; i < n; ++i)
        if (std::strncmp(t.names[i], name, kNameChars - 1) == 0) return static_cast<ZoneId>(i);
    if (n >= kMaxZones) return kNoZone;
    std::strncpy(t.names[n], name, kNameChars - 1);
    t.count.store(n + 1, std::memory_order_release);
    return static_cast<ZoneId>(n);
}

const char* zone_name(ZoneId id) {
    ZoneTable& t = zones();
    return id < t.count.load(std::memory_order_acquire) ? t.names[id] : "?";
}

uint32_t zone_count() { return zones().count.load(std::memory_order_acquire); }

int64_t now_ns() noexcept {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void add_zone_ns(Workload w, ZoneId id, int64_t ns) noexcept {
    if (id >= kMaxZones || ns <= 0) return;
    st().workloads[workload_index(w)].acc[thread_slot()].ns[id].fetch_add(ns, std::memory_order_relaxed);
}

void add_zone_ns(ZoneId id, int64_t ns) noexcept { add_zone_ns(t_workload, id, ns); }

void add_busy_ns(Workload w, uint32_t slot, int64_t ns) noexcept {
    if (ns <= 0) return;
    st().workloads[workload_index(w)].busy[slot < kMaxBusySlots ? slot : kMaxBusySlots - 1].fetch_add(
        ns, std::memory_order_relaxed);
}

void add_busy_ns(uint32_t slot, int64_t ns) noexcept { add_busy_ns(t_workload, slot, ns); }

WorkloadSnapshot workload_snapshot(Workload w) {
    WorkloadSnapshot out;
    out.workload = static_cast<uint32_t>(w) < kWorkloadCount ? w : Workload::Simulation;
    State& s = st();
    const WorkloadCounters& wc = s.workloads[workload_index(out.workload)];
    out.reset_epoch = wc.reset_epoch.load(std::memory_order_acquire);
    const uint32_t zc = std::min(zone_count(), kMaxZones);
    for (uint32_t z = 0; z < zc; ++z) {
        uint64_t sum = 0;
        for (const auto& a : wc.acc) {
            const int64_t v = a.ns[z].load(std::memory_order_relaxed);
            if (v > 0) sum += static_cast<uint64_t>(v);
        }
        out.zone_ns[z] = sum;
    }
    for (uint32_t b = 0; b < kMaxBusySlots; ++b) {
        const int64_t v = wc.busy[b].load(std::memory_order_relaxed);
        out.busy_ns[b] = v > 0 ? static_cast<uint64_t>(v) : 0ull;
    }
    return out;
}

void reset_workload(Workload w) { clear_workload(st().workloads[workload_index(w)]); }

void start(uint32_t ring_ticks) {
    State& s = st();
    std::lock_guard lk(s.mu);
    ++s.session_id;
    ++s.toggle_epoch;
    s.ring.assign(std::max(ring_ticks, 1u), TickRecord{});
    s.closed = 0;
    s.capture_enabled = true;
    // Only reset Simulation accumulators when no tick is in flight; if a tick is in flight, its end_tick()
    // sees the new session_id, discards the interrupted tick and clears Simulation accumulators at the owner-safe point.
    if (!s.in_tick.load(std::memory_order_acquire))
        clear_workload(s.workloads[workload_index(Workload::Simulation)]);
    detail::g_enabled.store(true, std::memory_order_release);
}

void stop() {
    State& s = st();
    std::lock_guard lk(s.mu);
    detail::g_enabled.store(false, std::memory_order_release);
    s.capture_enabled = false;
    ++s.toggle_epoch;
}

void begin_tick(uint64_t frame, Mode mode) {
    if (!detail::g_enabled.load(std::memory_order_acquire)) {
        t_tick = LocalTick::Uncaptured;
        return;
    }
    State& s = st();
    std::lock_guard lk(s.mu);
    if (!s.capture_enabled) {
        t_tick = LocalTick::Uncaptured;
        return;
    }
    s.in_tick.store(true, std::memory_order_release);
    s.tick_frame = frame;
    s.tick_mode = mode;
    s.tick_session_id = s.session_id;
    s.tick_toggle_epoch = s.toggle_epoch;
    s.tick_start = s.lap_at = now_ns();
    t_tick = LocalTick::Captured;
    // Work done between ticks on the simulation workload is not part of this tick; never reset Render / Streaming.
    clear_workload(s.workloads[workload_index(Workload::Simulation)]);
}

void lap_impl(const char* zone) {
    if (!enabled() || t_tick != LocalTick::Captured) return;
    State& s = st();
    const int64_t t = now_ns();
    const ZoneId id = register_zone(zone);
    if (id != kNoZone && t > s.lap_at)
        s.workloads[workload_index(Workload::Simulation)].acc[thread_slot()].ns[id].fetch_add(
            t - s.lap_at, std::memory_order_relaxed);
    s.lap_at = t;
}

void end_tick() {
    const LocalTick local = t_tick;
    if (local == LocalTick::None) return;
    t_tick = LocalTick::None;
    if (local == LocalTick::Uncaptured) {
        if (!detail::g_enabled.load(std::memory_order_acquire)) return;
        State& s = st();
        std::lock_guard lk(s.mu);
        if (s.capture_enabled && !s.in_tick.load(std::memory_order_relaxed))
            clear_workload(s.workloads[workload_index(Workload::Simulation)]);
        return;
    }
    State& s = st();
    if (!s.in_tick.load(std::memory_order_relaxed)) return;
    const uint64_t my_session = s.tick_session_id;
    const uint64_t my_toggle = s.tick_toggle_epoch;
    const int64_t start_ns = s.tick_start;
    const uint64_t frame = s.tick_frame;
    const Mode mode = s.tick_mode;
    const int64_t end = std::max(now_ns(), start_ns);

    s.staging = TickRecord{};
    s.staging.frame = frame;
    s.staging.start_ns = start_ns > 0 ? static_cast<uint64_t>(start_ns) : 0ull;
    s.staging.end_ns = end > 0 ? static_cast<uint64_t>(end) : s.staging.start_ns;
    s.staging.total_ns = clamp_u32(end - start_ns);
    s.staging.mode = mode;
    const uint32_t zc = std::min(zone_count(), kMaxZones);
    WorkloadCounters& sim = s.workloads[workload_index(Workload::Simulation)];
    for (uint32_t z = 0; z < zc; ++z) {
        int64_t sum = 0;
        for (auto& a : sim.acc) sum += a.ns[z].exchange(0, std::memory_order_relaxed);
        s.staging.zone_ns[z] = clamp_u32(sum);
    }
    for (uint32_t b = 0; b < kMaxBusySlots; ++b)
        s.staging.busy_ns[b] = clamp_u32(sim.busy[b].exchange(0, std::memory_order_relaxed));

    std::lock_guard lk(s.mu);
    if (s.capture_enabled && s.session_id == my_session && s.toggle_epoch == my_toggle && !s.ring.empty()) {
        s.ring[s.closed % s.ring.size()] = s.staging;
        ++s.closed;
    } else if (s.capture_enabled) {
        clear_workload(s.workloads[workload_index(Workload::Simulation)]);
    }
    s.in_tick.store(false, std::memory_order_release);
}

uint64_t session_id() {
    State& s = st();
    std::lock_guard lk(s.mu);
    return s.session_id;
}

uint64_t ticks_recorded() {
    State& s = st();
    std::lock_guard lk(s.mu);
    return s.closed;
}

uint32_t ring_capacity() {
    State& s = st();
    std::lock_guard lk(s.mu);
    return static_cast<uint32_t>(s.ring.size());
}

PublishedSnapshot snapshot_completed(uint32_t max_ticks) {
    State& s = st();
    std::lock_guard lk(s.mu);
    PublishedSnapshot out;
    out.session = s.session_id;
    out.closed_ticks = s.closed;
    if (s.ring.empty() || s.closed == 0 || max_ticks == 0) return out;
    const uint64_t n = std::min<uint64_t>({s.closed, s.ring.size(), max_ticks});
    out.ticks.reserve(static_cast<size_t>(n));
    const uint64_t first = s.closed - n;
    for (uint64_t i = 0; i < n; ++i) out.ticks.push_back(s.ring[(first + i) % s.ring.size()]);
    return out;
}

PublishedSnapshot snapshot_since(uint64_t expected_session, uint64_t after_closed, uint32_t max_ticks) {
    State& s = st();
    std::lock_guard lk(s.mu);
    PublishedSnapshot out;
    out.session = s.session_id;
    out.closed_ticks = s.closed;
    if (s.ring.empty() || s.closed == 0 || max_ticks == 0) return out;
    uint64_t avail = std::min<uint64_t>(s.closed, s.ring.size());
    if (expected_session == s.session_id && after_closed <= s.closed) {
        const uint64_t delta = s.closed - after_closed;
        if (delta == 0) return out;
        avail = std::min<uint64_t>(avail, delta);
    }
    const uint64_t n = std::min<uint64_t>(avail, max_ticks);
    out.ticks.reserve(static_cast<size_t>(n));
    const uint64_t first = s.closed - n;
    for (uint64_t i = 0; i < n; ++i) out.ticks.push_back(s.ring[(first + i) % s.ring.size()]);
    return out;
}

std::vector<TickRecord> snapshot(uint32_t max_ticks) { return snapshot_completed(max_ticks).ticks; }

// ------------------------------------------------------------------------------------------------ report

namespace {
double ms(uint64_t ns) { return static_cast<double>(ns) / 1e6; }
// Nearest-rank percentile of an ascending vector.
double pct(const std::vector<uint32_t>& sorted, double p) {
    if (sorted.empty()) return 0;
    size_t i = static_cast<size_t>(p * static_cast<double>(sorted.size()));
    if (i >= sorted.size()) i = sorted.size() - 1;
    return ms(sorted[i]);
}
}  // namespace

Report build_report(const std::vector<TickRecord>& ticks, double budget_ms, uint32_t worst_count) {
    Report rep;
    rep.ticks = ticks.size();
    rep.budget_ms = budget_ms;
    if (ticks.empty()) return rep;

    std::vector<uint32_t> totals;
    totals.reserve(ticks.size());
    uint64_t sum_total = 0;
    Mode uniform_mode = ticks[0].mode;
    bool same_mode = true;
    for (const TickRecord& t : ticks) {
        if (t.mode != uniform_mode) same_mode = false;
        totals.push_back(t.total_ns);
        sum_total += t.total_ns;
        if (ms(t.total_ns) > budget_ms) ++rep.over_budget;
    }
    if (same_mode) rep.mode = uniform_mode;
    std::sort(totals.begin(), totals.end());
    rep.mean_ms = ms(sum_total) / static_cast<double>(ticks.size());
    rep.p50_ms = pct(totals, 0.50);
    rep.p99_ms = pct(totals, 0.99);
    rep.max_ms = ms(totals.back());

    const uint32_t zc = zone_count();
    std::vector<uint32_t> col(ticks.size());
    for (uint32_t z = 0; z < zc; ++z) {
        ZoneStat zs;
        zs.name = zone_name(static_cast<ZoneId>(z));
        uint64_t sum = 0;
        for (size_t i = 0; i < ticks.size(); ++i) {
            col[i] = ticks[i].zone_ns[z];
            sum += col[i];
            if (col[i]) ++zs.active_ticks;
        }
        if (sum == 0) continue;
        std::sort(col.begin(), col.end());
        zs.mean_ms = ms(sum) / static_cast<double>(ticks.size());
        zs.p50_ms = pct(col, 0.50);
        zs.p99_ms = pct(col, 0.99);
        zs.max_ms = ms(col.back());
        zs.share = sum_total ? static_cast<double>(sum) / static_cast<double>(sum_total) : 0;
        rep.zones.push_back(std::move(zs));
    }
    std::stable_sort(rep.zones.begin(), rep.zones.end(),
                     [](const ZoneStat& a, const ZoneStat& b) { return a.share > b.share; });

    std::vector<size_t> order(ticks.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    const size_t k = std::min<size_t>(worst_count, order.size());
    std::partial_sort(order.begin(), order.begin() + static_cast<std::ptrdiff_t>(k), order.end(), [&](size_t a, size_t b) {
        return ticks[a].total_ns != ticks[b].total_ns ? ticks[a].total_ns > ticks[b].total_ns
                                                       : ticks[a].frame < ticks[b].frame;
    });
    for (size_t n = 0; n < k; ++n) {
        const TickRecord& t = ticks[order[n]];
        WorstTick w;
        w.frame = t.frame;
        w.mode = t.mode;
        w.total_ms = ms(t.total_ns);
        std::vector<std::pair<uint32_t, uint32_t>> zv;  // (ns, zone)
        for (uint32_t z = 0; z < zc; ++z)
            if (t.zone_ns[z]) zv.emplace_back(t.zone_ns[z], z);
        std::sort(zv.begin(), zv.end(), [](auto& a, auto& b) { return a.first != b.first ? a.first > b.first : a.second < b.second; });
        for (size_t j = 0; j < zv.size() && j < 4; ++j)
            w.top.emplace_back(zone_name(static_cast<ZoneId>(zv[j].second)), ms(zv[j].first));
        rep.worst.push_back(std::move(w));
    }

    uint32_t last_busy = 0;
    std::vector<uint64_t> busy(kMaxBusySlots, 0);
    for (const TickRecord& t : ticks)
        for (uint32_t b = 0; b < kMaxBusySlots; ++b) busy[b] += t.busy_ns[b];
    for (uint32_t b = 0; b < kMaxBusySlots; ++b)
        if (busy[b]) last_busy = b + 1;
    for (uint32_t b = 0; b < last_busy; ++b)
        rep.busy_share.push_back(sum_total ? static_cast<double>(busy[b]) / static_cast<double>(sum_total) : 0);
    return rep;
}

std::string format_report(const Report& r) {
    std::string out;
    char buf[256];
    auto add = [&](const char* fmt, auto... a) {
        std::snprintf(buf, sizeof buf, fmt, a...);
        out += buf;
    };
    if (r.mode != Mode::Unknown)
        add("=== tick profile [%s]: %llu ticks\n", mode_name(r.mode), static_cast<unsigned long long>(r.ticks));
    else
        add("=== tick profile: %llu ticks\n", static_cast<unsigned long long>(r.ticks));
    if (r.ticks == 0) return out;
    add("tick ms: mean %.3f  p50 %.3f  p99 %.3f  max %.3f  | budget %.2f ms: %llu tick(s) over (%.2f%%)\n", r.mean_ms,
        r.p50_ms, r.p99_ms, r.max_ms, r.budget_ms, static_cast<unsigned long long>(r.over_budget),
        100.0 * static_cast<double>(r.over_budget) / static_cast<double>(r.ticks));
    add("%-28s %8s %9s %9s %9s %9s %7s\n", "zone (thread time, ms)", "active", "mean", "p50", "p99", "max", "share");
    for (const ZoneStat& z : r.zones)
        add("%-28s %8llu %9.3f %9.3f %9.3f %9.3f %6.1f%%\n", z.name.c_str(), static_cast<unsigned long long>(z.active_ticks),
            z.mean_ms, z.p50_ms, z.p99_ms, z.max_ms, 100.0 * z.share);
    if (!r.busy_share.empty()) {
        out += "job slot busy (share of tick wall time; slot 0 = sim thread helping):";
        for (size_t i = 0; i < r.busy_share.size(); ++i) add(" %zu:%.0f%%", i, 100.0 * r.busy_share[i]);
        out += "\n";
    }
    add("worst %zu ticks:\n", r.worst.size());
    for (const WorstTick& w : r.worst) {
        if (r.mode == Mode::Unknown && w.mode != Mode::Unknown)
            add("  frame %-8llu [%-9s] %8.3f ms ", static_cast<unsigned long long>(w.frame), mode_name(w.mode), w.total_ms);
        else
            add("  frame %-8llu %8.3f ms ", static_cast<unsigned long long>(w.frame), w.total_ms);
        for (const auto& [name, v] : w.top) add(" %s=%.3f", name.c_str(), v);
        out += "\n";
    }
    return out;
}

std::vector<ModeReport> build_mode_reports(const std::vector<TickRecord>& ticks, double budget_ms, uint32_t worst_count) {
    static constexpr Mode kOrder[] = {Mode::Galactic, Mode::SpaceBattle, Mode::LandBattle, Mode::Menu, Mode::Unknown};
    std::vector<ModeReport> out;
    for (Mode m : kOrder) {
        std::vector<TickRecord> sub;
        for (const TickRecord& t : ticks)
            if (t.mode == m) sub.push_back(t);
        if (sub.empty()) continue;
        ModeReport mr;
        mr.mode = m;
        mr.report = build_report(sub, budget_ms, worst_count);
        mr.report.mode = m;
        out.push_back(std::move(mr));
    }
    return out;
}

std::string format_mode_reports(const std::vector<TickRecord>& ticks, double budget_ms, uint32_t worst_count) {
    const Report overall = build_report(ticks, budget_ms, worst_count);
    std::string out = format_report(overall);
    const std::vector<ModeReport> modes = build_mode_reports(ticks, budget_ms, worst_count);
    if (modes.size() > 1) {
        for (const ModeReport& mr : modes) {
            out += "\n";
            out += format_report(mr.report);
        }
    }
    return out;
}

}  // namespace alamo::profile
