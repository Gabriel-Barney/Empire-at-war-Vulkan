// Replay diagnostics. Only the host reads the log. Simulation notes and lines have no return value.
#pragma once

#ifdef ALAMO_DEV_TOOLS
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace alamo::visual_log {

struct Point {
    float x = 0, y = 0, z = 0;
};

struct Entry {
    uint64_t tick = 0;
    int32_t object = 0;  // gameplay object id, 0 for a global decision
    std::string channel, text;
    bool line = false;
    Point from, to;
};

// Save files leave these simulation settings to the host. The viewer must restore them.
struct Settings {
    uint32_t streams = 0;
    bool space_steering = false, parallel_combat = false, amortize_ai = false, ai_lane = false;
    int64_t k_ai = -1;  // -1 keeps the engine default
};

struct Log {
    uint64_t first_tick = 0, last_tick = 0;  // inclusive, including ticks without notes
    std::vector<Entry> entries;
    Settings settings{};
    uint64_t save_digest = 0;
};

// One capture per process. Start before the first replay step. Join outstanding AI jobs before save.
class Capture {
public:
    Capture() = default;
    Capture(const Capture&) = delete;
    Capture& operator=(const Capture&) = delete;
    ~Capture();
    void start(Settings settings);
    bool save(const std::string& path, uint64_t save_digest, std::span<const uint8_t> recording, std::string& err);

private:
    void stop();
    Log log_;
};

bool load(const std::string& path, std::span<const uint8_t> recording, Log& out, std::string& err);

void set_tick(uint64_t tick);
// An asynchronous AI job supplies the tick of its snapshot. Synchronous calls use the current host tick.
void note(int32_t object, std::string channel, std::string text, uint64_t tick = 0);
void line(int32_t object, std::string channel, Point from, Point to, std::string text, uint64_t tick = 0);
bool enabled() noexcept;

}  // namespace alamo::visual_log

// Only evaluate diagnostic arguments during capture, and compile the call sites out of packages.
#define ALAMO_VISUAL_LOG(...) do { if (::alamo::visual_log::enabled()) { __VA_ARGS__; } } while (false)
#else
#define ALAMO_VISUAL_LOG(...) ((void)0)
#endif
