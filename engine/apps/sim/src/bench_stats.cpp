// BM1 benchmark statistics and result comparison (bench_stats.hpp).
#include "alamo/sim/bench_stats.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace alamo::sim::bench {

// ------------------------------------------------------------------------------------------------- stats
double percentile(std::span<const double> ms, double p) {
    if (ms.empty()) return 0;
    std::vector<double> v(ms.begin(), ms.end());
    std::sort(v.begin(), v.end());
    // Nearest rank ceil(p * n / 100), in integers for whole-number p (99 * 100 / 100 must not round up to 100 in floating point).
    const double scaled = p * 1000.0;
    const auto p1000 = static_cast<uint64_t>(std::llround(std::clamp(scaled, 0.0, 100000.0)));
    const uint64_t n = v.size();
    const uint64_t rank = (p1000 * n + 99999) / 100000;
    const size_t i = rank < 1 ? 0 : static_cast<size_t>(std::min<uint64_t>(n, rank) - 1);
    return v[i];
}

TickStats summarize(std::span<const double> ms) {
    TickStats s;
    s.count = ms.size();
    if (ms.empty()) return s;
    for (size_t i = 0; i < ms.size(); ++i) {
        s.total_ms += ms[i];
        if (i == 0 || ms[i] > s.worst_ms) {
            s.worst_ms = ms[i];
            s.worst_index = i;
        }
    }
    s.mean_ms = s.total_ms / static_cast<double>(ms.size());
    std::vector<double> v(ms.begin(), ms.end());
    std::sort(v.begin(), v.end());
    const size_t n = v.size();
    s.median_ms = n % 2 == 1 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2.0;
    s.p99_ms = percentile(ms, 99.0);
    return s;
}

Comparison compare(const ResultKey& base, const TickStats& base_stats, const ResultKey& now, const TickStats& now_stats) {
    Comparison c;
    auto no = [&](std::string why) {
        c.comparable = false;
        c.reason = std::move(why);
        c.text = "scenario changed, not comparable: " + c.reason;
        return c;
    };
    if (!base.fingerprint_ok) return no("the baseline did not match its scenario fingerprint");
    if (!now.fingerprint_ok) return no("this run did not match the scenario fingerprint");
    if (base.scenario != now.scenario) return no("other scenario ('" + base.scenario + "' vs '" + now.scenario + "')");
    if (base.version != now.version)
        return no("scenario version " + std::to_string(base.version) + " vs " + std::to_string(now.version));
    if (base.fingerprint_digest != now.fingerprint_digest)
        return no("fingerprint " + base.fingerprint_digest + " vs " + now.fingerprint_digest);
    if (base.ticks != now.ticks) return no("ticks per run " + std::to_string(base.ticks) + " vs " + std::to_string(now.ticks));
    if (base_stats.count == 0 || now_stats.count == 0 || now_stats.median_ms <= 0 || now_stats.p99_ms <= 0 || now_stats.worst_ms <= 0)
        return no("no tick times");
    c.comparable = true;
    c.median_ratio = base_stats.median_ms / now_stats.median_ms;
    c.p99_ratio = base_stats.p99_ms / now_stats.p99_ms;
    c.worst_ratio = base_stats.worst_ms / now_stats.worst_ms;
    char buf[256];
    const double r = c.median_ratio;
    std::snprintf(buf, sizeof buf, "median %.3f -> %.3f ms (%.2fx %s), p99 %.3f -> %.3f ms, worst %.3f -> %.3f ms", base_stats.median_ms,
                  now_stats.median_ms, r >= 1 ? r : 1.0 / r, r >= 1 ? "faster" : "slower", base_stats.p99_ms, now_stats.p99_ms,
                  base_stats.worst_ms, now_stats.worst_ms);
    c.text = buf;
    return c;
}

}  // namespace alamo::sim::bench
