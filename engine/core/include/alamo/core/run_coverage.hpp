// Run coverage (alamo_headless --audit-out, docs/MODS.md "Run coverage"): what a skirmish or galactic run exercised -
// the script lines executed, the engine bindings called, the object types created, the ability events, the weapon
// fires and projectiles, the story events fired and the rewards applied. Written as the alamo.run_coverage document.
//
// Rules (docs/SIMULATION.md "Determinism rules"): observational only. Nothing here enters a CRC, a save or sim logic.
// Off unless a Recording is in scope: every counting site tests recorder() (one relaxed atomic load) and does nothing
// else. Counts are sums and lines are sets, so the document does not depend on the order the sites run in or on the
// worker count; the recorder is locked, so sites on any thread may count.
#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "alamo/core/compat_issue.hpp"

namespace alamo::coverage {

// The counted tables, each keyed by up to three names (unused key parts are "").
enum class Table : uint8_t {
    Bindings,     // (binding name)
    Created,      // (mode: galactic / land / space, object type)
    Abilities,    // (object type, ability type, event)
    Weapons,      // (object type, hardpoint name or kUnitWeapon)
    Projectiles,  // (projectile type)
    StoryEvents,  // (plot, event, event type)
    Rewards,      // (reward type)
    BindingGaps,  // (qualified binding, binding effect)
    BindingRejections,  // (qualified binding, error text)
    PerceptionFailures,  // (equation, nil or error)
    CommandRejections,   // (command, RejectReason, ability if any)
    InvariantSkips,      // (type, skipped invariant)
    Count
};
inline constexpr std::string_view kUnitWeapon = "<unit weapon>";  // Weapons: a WeaponBehavior shot (no hardpoint)

using Key = std::tuple<std::string, std::string, std::string>;

struct Tables {
    IssueSink issues;
    std::map<std::string, std::set<uint32_t>> lines;  // chunk path -> executed line numbers
    std::array<std::map<Key, uint64_t>, static_cast<size_t>(Table::Count)> counts;
};

class Recorder {
public:
    explicit Recorder(bool lines = true) : lines_(lines) {}
    bool lines_enabled() const { return lines_; }
    void issue(CompatIssue issue);
    void count(Table t, std::string_view a, std::string_view b = {}, std::string_view c = {});
    // A source that keeps its own tables while it lives (a Lua VM). `fill` adds them to the argument; detach() adds
    // them for the last time and forgets the source.
    void attach(const void* key, std::function<void(Tables&)> fill);
    void detach(const void* key);
    // Everything counted so far, live sources included. No live source may be counting meanwhile.
    Tables snapshot() const;

private:
    mutable std::mutex m_;
    bool lines_;
    Tables tables_;
    std::map<const void*, std::function<void(Tables&)>> sources_;
};

namespace detail {
inline std::atomic<Recorder*> g_recorder{nullptr};
}

// The recorder of the Recording in scope, else null.
inline Recorder* recorder() noexcept { return detail::g_recorder.load(std::memory_order_relaxed); }
// The same, shared: a source that may outlive the Recording keeps it.
std::shared_ptr<Recorder> shared_recorder();

// Counts while in scope (one at a time per process).
class Recording {
public:
    explicit Recording(bool lines = true);
    ~Recording();
    Recording(const Recording&) = delete;
    Recording& operator=(const Recording&) = delete;
    Tables snapshot() const { return recorder_->snapshot(); }

private:
    std::shared_ptr<Recorder> recorder_;
};

struct Provenance {
    std::string build_id;
    std::vector<std::pair<std::string, uint64_t>> mods;  // mounted key and content hash, in search order
    std::string json_fields() const;
};

// The telemetry fields alone, for a --sweep-out invocation without a separate coverage document.
std::string telemetry_fields(const Tables& t);

// The alamo.run_coverage document (version 1) for `t`; `run` names the run ("skirmish-ai synthetic", ...).
std::string to_json(const Tables& t, std::string_view run, const Provenance& provenance = {});

}  // namespace alamo::coverage
