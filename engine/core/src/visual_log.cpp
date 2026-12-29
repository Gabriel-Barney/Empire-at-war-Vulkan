#include "alamo/core/visual_log.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <charconv>
#include <cmath>
#include <format>
#include <iterator>
#include <mutex>
#include <string_view>
#include <tuple>

#include "alamo/core/bytes.hpp"
#include "alamo/core/hash.hpp"

namespace alamo::visual_log {
namespace {

std::mutex mutex;
std::atomic<Log*> active{nullptr};

void append(Entry entry) {
    std::lock_guard lock(mutex);
    Log* log = active.load();
    if (!log) return;
    if (!entry.tick) entry.tick = log->last_tick;
    // Script names and mod strings may contain line breaks. Keep one TSV record per line.
    for (char& c : entry.text)
        if (c == '\r' || c == '\n' || c == '\t' || c == '\0') c = ' ';
    log->entries.push_back(std::move(entry));
}

// Tie breaks include every serialized field, even the sign of a zero coordinate.
auto key(const Entry& e) {
    const auto point = [](Point p) {
        return std::tuple{std::bit_cast<uint32_t>(p.x), std::bit_cast<uint32_t>(p.y), std::bit_cast<uint32_t>(p.z)};
    };
    return std::tuple{e.tick, e.object, std::string_view(e.channel), std::string_view(e.text), e.line, point(e.from), point(e.to)};
}

std::string_view take(std::string_view& s, char delimiter) {
    const auto end = s.find(delimiter);
    if (end == s.npos) return {};
    const auto part = s.substr(0, end);
    s.remove_prefix(end + 1);
    return part;
}

template <class T>
bool number(std::string_view& row, T& value, char delimiter = '\t') {
    const auto part = take(row, delimiter);
    if (part.empty()) return false;
    const auto end = part.data() + part.size();
    const auto [next, ec] = std::from_chars(part.data(), end, value);
    return ec == std::errc{} && next == end;
}

bool read_row(std::string_view row, Entry& e) {
    if (!number(row, e.tick) || !number(row, e.object)) return false;
    e.channel = take(row, '\t');
    const auto shape = take(row, '\t');
    e.line = shape == "line";
    if (e.channel.empty() || (!e.line && shape != "note")) return false;
    for (float* v : {&e.from.x, &e.from.y, &e.from.z, &e.to.x, &e.to.y, &e.to.z})
        if (!number(row, *v) || !std::isfinite(*v)) return false;
    if (row.find_first_of("\r\t\0", 0, 3) != row.npos) return false;
    e.text = row;
    return true;
}

}  // namespace

bool enabled() noexcept { return active.load(std::memory_order_relaxed) != nullptr; }

void set_tick(uint64_t tick) {
    std::lock_guard lock(mutex);
    if (Log* log = active.load()) {
        if (!log->first_tick) log->first_tick = tick;
        log->last_tick = tick;
    }
}

void note(int32_t object, std::string channel, std::string text, uint64_t tick) {
    append({tick, object, std::move(channel), std::move(text), false, {}, {}});
}

void line(int32_t object, std::string channel, Point from, Point to, std::string text, uint64_t tick) {
    append({tick, object, std::move(channel), std::move(text), true, from, to});
}

void Capture::start(Settings settings) {
    std::lock_guard lock(mutex);
    log_ = {};
    log_.settings = settings;
    active.store(&log_);
}

Capture::~Capture() { stop(); }

void Capture::stop() {
    std::lock_guard lock(mutex);
    if (active.load() == &log_) active.store(nullptr);
}

bool Capture::save(const std::string& path, uint64_t save_digest, std::span<const uint8_t> recording, std::string& err) {
    stop();
    std::ranges::sort(log_.entries, {}, key);
    const auto& s = log_.settings;
    std::string text = std::format("ALAMO_VISUAL_LOG\t1\t{}\t{}\t{}\t{}\t{}\t{}\t{:d}\t{:d}\t{:d}\t{:d}\t{}\n",
                                   save_digest, fnv1a64(recording), log_.first_tick, log_.last_tick, log_.entries.size(),
                                   s.streams, s.space_steering, s.parallel_combat, s.amortize_ai, s.ai_lane, s.k_ai);
    for (const Entry& e : log_.entries) {
        std::format_to(std::back_inserter(text), "{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\n",
                       e.tick, e.object, e.channel, e.line ? "line" : "note", e.from.x, e.from.y, e.from.z,
                       e.to.x, e.to.y, e.to.z, e.text);
    }
    return write_text_file(path, text, &err);
}

bool load(const std::string& path, std::span<const uint8_t> recording, Log& out, std::string& err) {
    std::string text;
    if (!read_text_file(path, text, &err)) return false;
    std::string_view rows(text);
    Log log;
    uint64_t expected_recording;
    size_t count;
    if (take(rows, '\t') != "ALAMO_VISUAL_LOG" || take(rows, '\t') != "1" ||
        !number(rows, log.save_digest) || !number(rows, expected_recording) ||
        !number(rows, log.first_tick) || !number(rows, log.last_tick) || log.first_tick > log.last_tick) {
        err = "invalid visual log header";
        return false;
    }
    auto flag = [&](bool& value) {
        const auto bit = take(rows, '\t');
        value = bit == "1";
        return value || bit == "0";
    };
    auto& s = log.settings;
    if (!number(rows, count) || !number(rows, s.streams) || !flag(s.space_steering) || !flag(s.parallel_combat) ||
        !flag(s.amortize_ai) || !flag(s.ai_lane) || !number(rows, s.k_ai, '\n') || s.k_ai < -1 || s.k_ai > UINT32_MAX) {
        err = "invalid visual log count or battle settings";
        return false;
    }
    if (expected_recording != fnv1a64(recording)) {
        err = "visual log belongs to a different recording";
        return false;
    }
    while (!rows.empty()) {
        Entry entry;
        if (!read_row(take(rows, '\n'), entry) || entry.tick < log.first_tick || entry.tick > log.last_tick ||
            (!log.entries.empty() && key(entry) < key(log.entries.back()))) {
            err = "invalid visual log line " + std::to_string(log.entries.size() + 2);
            return false;
        }
        log.entries.push_back(std::move(entry));
    }
    if (log.entries.size() != count) {
        err = "visual log row count mismatch";
        return false;
    }
    out = std::move(log);
    return true;
}

}  // namespace alamo::visual_log
