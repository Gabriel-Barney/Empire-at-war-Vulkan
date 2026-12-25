// Tiny thread-safe logger. Default sink writes to stderr; tools/tests may replace it.
#pragma once
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace alamo::log {

enum class Level { Trace, Debug, Info, Warn, Error };

using Sink = std::function<void(Level, std::string_view channel, std::string_view message)>;
void set_sink(Sink sink);          // nullptr restores the stderr sink
void set_min_level(Level level);   // default Info
Level min_level();
void write(Level level, std::string_view channel, std::string_view message);
// The last kRecentLines lines written (whatever the sink), oldest first, as the stderr sink prints them.
inline constexpr size_t kRecentLines = 200;
std::vector<std::string> recent();

// printf-style helpers.
void tracef(const char* channel, const char* fmt, ...);
void debugf(const char* channel, const char* fmt, ...);
void infof(const char* channel, const char* fmt, ...);
void warnf(const char* channel, const char* fmt, ...);
void errorf(const char* channel, const char* fmt, ...);

}  // namespace alamo::log
