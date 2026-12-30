#include "alamo/core/run_coverage.hpp"

#include <cstdio>
#include <utility>

namespace alamo::coverage {

namespace {
std::mutex g_shared_m;
std::shared_ptr<Recorder> g_shared;

void escape_into(std::string& out, std::string_view s) {
    out += '"';
    for (const char ch : s) {
        const auto c = static_cast<unsigned char>(ch);
        if (c == '"' || c == '\\') {
            out += '\\';
            out += ch;
        } else if (c < 0x20) {
            char buf[8];
            std::snprintf(buf, sizeof buf, "\\u%04x", c);
            out += buf;
        } else {
            out += ch;
        }
    }
    out += '"';
}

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
}};
}  // namespace

void Recorder::count(Table t, std::string_view a, std::string_view b, std::string_view c) {
    Key k{std::string(a), std::string(b), std::string(c)};
    const std::lock_guard lock(m_);
    ++tables_.counts[static_cast<size_t>(t)][std::move(k)];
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

Recording::Recording() : recorder_(std::make_shared<Recorder>()) {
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
    escape_into(out, build_id);
    out += ",\n  \"mods\": [";
    bool first = true;
    for (const auto& [key, hash] : mods) {
        out += first ? "{\"key\": " : ", {\"key\": ";
        first = false;
        escape_into(out, key);
        char hex[24];
        std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(hash));
        out += ", \"content_hash\": \"";
        out += hex;
        out += "\"}";
    }
    return out + "]";
}

std::string to_json(const Tables& t, std::string_view run, const Provenance& provenance) {
    std::string out = "{\n  \"schema\": \"alamo.run_coverage\",\n  \"version\": 1,\n  \"run\": ";
    escape_into(out, run);
    out += provenance.json_fields();
    out += ",\n  \"scripts\": [";
    bool first = true;
    for (const auto& [path, lines] : t.lines) {
        out += first ? "\n    {\"path\": " : ",\n    {\"path\": ";
        first = false;
        escape_into(out, path);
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
    for (size_t i = 0; i < kShapes.size(); ++i) {
        const TableShape& s = kShapes[i];
        out += ",\n  \"";
        out += s.key;
        out += "\": [";
        first = true;
        for (const auto& [k, n] : t.counts[i]) {
            out += first ? "\n    {" : ",\n    {";
            first = false;
            const std::array<const std::string*, 3> parts{&std::get<0>(k), &std::get<1>(k), &std::get<2>(k)};
            for (size_t f = 0; f < s.fields.size() && s.fields[f]; ++f) {
                out += '"';
                out += s.fields[f];
                out += "\": ";
                escape_into(out, *parts[f]);
                out += ", ";
            }
            out += "\"count\": " + std::to_string(n) + "}";
        }
        out += first ? "]" : "\n  ]";
    }
    out += "\n}\n";
    return out;
}

}  // namespace alamo::coverage
