#include "alamo/core/run_coverage.hpp"

#include <algorithm>
#include <cstdio>
#include <utility>

#include "alamo/core/json_text.hpp"

namespace alamo::coverage {

namespace {
std::mutex g_shared_m;
std::shared_ptr<Recorder> g_shared;

struct TableShape {
    const char* key;              // the document's array name
    std::array<const char*, 3> fields;  // the key parts' names (null: unused)
};
constexpr std::array<TableShape, static_cast<size_t>(Table::Count)> kShapes{{
    {"bindings", {"name", nullptr, nullptr}},
    {"objects_created", {"mode", "type", nullptr}},
    {"ability_events", {"type", "ability", "event"}},
    {"weapon_fires", {"type", "weapon", nullptr}},
    {"projectiles", {"type", nullptr, nullptr}},
    {"story_events", {"plot", "event", "event_type"}},
    {"story_rewards", {"type", nullptr, nullptr}},
    {"binding_gaps", {"name", "effect", nullptr}},
    {"binding_rejections", {"name", "reason", nullptr}},
    {"perception_failures", {"name", "reason", nullptr}},
    {"command_rejections", {"name", "reason", "ability"}},
    {"invariant_skips", {"name", "reason", nullptr}},
}};
}  // namespace

void Recorder::count(Table t, std::string_view a, std::string_view b, std::string_view c) {
    Key k{std::string(a), std::string(b), std::string(c)};
    const std::lock_guard lock(m_);
    ++tables_.counts[static_cast<size_t>(t)][std::move(k)];
}

void Recorder::issue(CompatIssue issue) {
    const std::lock_guard lock(m_);
    tables_.issues.add(std::move(issue));
}

void Recorder::attach(const void* key, std::function<void(Tables&)> fill) {
    const std::lock_guard lock(m_);
    sources_[key] = std::move(fill);
}

void Recorder::detach(const void* key) {
    const std::lock_guard lock(m_);
    const auto it = sources_.find(key);
    if (it == sources_.end()) return;
    it->second(tables_);
    sources_.erase(it);
}

Tables Recorder::snapshot() const {
    const std::lock_guard lock(m_);
    Tables out = tables_;
    for (const auto& [key, fill] : sources_) fill(out);
    return out;
}

std::shared_ptr<Recorder> shared_recorder() {
    const std::lock_guard lock(g_shared_m);
    return g_shared;
}

Recording::Recording(bool lines) : recorder_(std::make_shared<Recorder>(lines)) {
    const std::lock_guard lock(g_shared_m);
    g_shared = recorder_;
    detail::g_recorder.store(recorder_.get(), std::memory_order_relaxed);
}

Recording::~Recording() {
    const std::lock_guard lock(g_shared_m);
    detail::g_recorder.store(nullptr, std::memory_order_relaxed);
    g_shared.reset();
}

std::string Provenance::json_fields() const {
    std::string out = ",\n  \"build_id\": ";
    json_text::json_str(out, build_id);
    out += ",\n  \"mods\": [";
    bool first = true;
    for (const auto& [key, hash] : mods) {
        out += first ? "{\"key\": " : ", {\"key\": ";
        first = false;
        json_text::json_str(out, key);
        char hex[24];
        std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(hash));
        out += ", \"content_hash\": \"";
        out += hex;
        out += "\"}";
    }
    return out + "]";
}

namespace {
void append_counts(std::string& out, const Tables& t, size_t begin, size_t end) {
    for (size_t i = begin; i < end; ++i) {
        const TableShape& s = kShapes[i];
        out += ",\n  \"";
        out += s.key;
        out += "\": [";
        bool first = true;
        for (const auto& [k, n] : t.counts[i]) {
            out += first ? "\n    {" : ",\n    {";
            first = false;
            const std::array<const std::string*, 3> parts{&std::get<0>(k), &std::get<1>(k), &std::get<2>(k)};
            for (size_t f = 0; f < s.fields.size() && s.fields[f]; ++f) {
                out += '"';
                out += s.fields[f];
                out += "\": ";
                json_text::json_str(out, *parts[f]);
                out += ", ";
            }
            out += "\"count\": " + std::to_string(n) + "}";
        }
        out += first ? "]" : "\n  ]";
    }
}
}  // namespace

std::string to_json(const Tables& t, std::string_view run, const Provenance& provenance) {
    std::string out = "{\n  \"schema\": \"alamo.run_coverage\",\n  \"version\": 1,\n  \"run\": ";
    json_text::json_str(out, run);
    out += provenance.json_fields();
    out += ",\n  \"scripts\": [";
    bool first = true;
    for (const auto& [path, lines] : t.lines) {
        out += first ? "\n    {\"path\": " : ",\n    {\"path\": ";
        first = false;
        json_text::json_str(out, path);
        out += ", \"lines\": [";
        bool first_line = true;
        for (const uint32_t l : lines) {
            if (!first_line) out += ',';
            first_line = false;
            out += std::to_string(l);
        }
        out += "]}";
    }
    out += first ? "]" : "\n  ]";
    append_counts(out, t, 0, static_cast<size_t>(Table::BindingGaps));
    return out + telemetry_fields(t) + "\n}\n";
}

std::string telemetry_fields(const Tables& t) {
    std::string out;
    append_counts(out, t, static_cast<size_t>(Table::BindingGaps), kShapes.size());
    out += ",\n  \"compat_issues\": [";
    // Parallel script jobs may finish in either order. IssueSink already merged duplicate keys.
    std::vector<const CompatIssue*> ordered;
    for (const auto& issue : t.issues.issues()) ordered.push_back(&issue);
    std::sort(ordered.begin(), ordered.end(), [](auto a, auto b) {
        return std::tie(a->kind, a->subject, a->source) < std::tie(b->kind, b->subject, b->source);
    });
    for (const auto* i : ordered) {
        out += i == ordered.front() ? "\n    {\"kind\": " : ",\n    {\"kind\": ";
        json_text::json_str(out, issue_kind_name(i->kind));
        out += ", \"severity\": ";
        json_text::json_str(out, issue_severity_name(i->severity));
        out += ", \"subject\": ";
        json_text::json_str(out, i->subject);
        out += ", \"source\": ";
        json_text::json_str(out, i->source);
        out += ", \"layer\": ";
        if (i->layer == kBaseLayer) out += "\"base\"";
        else if (i->layer == kNoLayer) out += "\"none\"";
        else out += std::to_string(i->layer);
        out += ", \"retail_equivalent\": ";
        out += i->retail_equivalent ? "true" : "false";
        out += ", \"count\": " + std::to_string(i->count) + ", \"detail\": ";
        json_text::json_str(out, i->detail);
        out += "}";
    }
    out += ordered.empty() ? "]" : "\n  ]";
    return out;
}

}  // namespace alamo::coverage
