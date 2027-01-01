#include "alamo/core/log.hpp"

#include "alamo/core/diagnostics.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/core/host_handle.hpp"
#include "alamo/core/log_file.hpp"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <deque>
#include <map>
#include <mutex>
#include <thread>

#include <windows.h>

namespace alamo::log {
namespace {
std::mutex g_mu;
Sink g_sink;
std::deque<std::string> g_recent;
std::atomic<Level> g_min{Level::Info};
std::atomic<uint64_t> g_tick{0};
std::atomic<bool> g_session{false};
std::map<std::string, Level, std::less<>> g_channels;
Level g_default = Level::Info;
std::atomic<bool> g_flush{false};

// Swap whole batches under a separate lock. The writer never takes the console lock
// and neither lock is held across file I/O.
struct Entry {
    std::string text;
    bool flush;
};
std::mutex g_queue_mu;
std::condition_variable g_ready;
std::vector<Entry> g_pending;
bool g_stop = false;
std::thread g_writer;
std::atomic<uint64_t> g_submitted{0}, g_written{0};

void run_writer(unique_handle file) {
    std::vector<Entry> batch;
    bool warned = false;
    for (;;) {
        {
            std::unique_lock lock(g_queue_mu);
            g_ready.wait(lock, [] { return g_stop || !g_pending.empty(); });
            if (g_pending.empty()) break;
            batch.swap(g_pending);
        }
        for (const auto& entry : batch) {
            DWORD written = 0;
            const bool ok = WriteFile(file.get(), entry.text.data(), static_cast<DWORD>(entry.text.size()), &written, nullptr)
                            && written == entry.text.size();
            const bool flush = entry.flush || g_flush.load();
            const bool flushed = !flush || FlushFileBuffers(file.get());
            if (!warned && (!ok || !flushed)) {
                warned = true;
                std::fputs("[warn] log: cannot write the session log\n", stderr);
            }
            ++g_written;
        }
        batch.clear();
    }
}

std::string prefix() {
    SYSTEMTIME t;
    GetSystemTime(&t);
    char text[112];
    std::snprintf(text, sizeof text, "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ thread=%lu tick=%llu ",
                  t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds,
                  GetCurrentThreadId(), current_tick());
    return text;
}

bool enqueue(std::string& line, Level level) {
    if (!g_writer.joinable()) return true;  // folder unavailable, keep the in-memory tail
    {
        std::lock_guard lock(g_queue_mu);
        // A blocked disk must not exhaust memory or block the producers.
        constexpr size_t max_pending = 8192;
        if (g_pending.size() > max_pending) return false;
        if (g_pending.size() == max_pending) {
            level = Level::Warn;
            line = prefix() + "[warn] log: writer backlog, dropping lines";
        }
        g_pending.push_back({line + '\n', level >= Level::Warn});
        ++g_submitted;
    }
    g_ready.notify_one();
    return true;
}

// Only remove names we generate. Open sessions deny delete sharing, including other games.
void rotate(const std::filesystem::path& dir, size_t keep) {
    std::error_code ec;
    std::vector<std::filesystem::path> logs;
    for (const auto& path : list_directory(dir, ec)) {
        const auto name = path.filename().native();
        if (name.size() != 36 || !name.starts_with(L"engine-") || name[23] != L'-' || !name.ends_with(L".log")) continue;
        if (name.find_first_not_of(L"0123456789abcdef", 7) == 23 &&
            name.find_first_not_of(L"0123456789abcdef", 24) == 32 && std::filesystem::is_regular_file(path, ec))
            logs.push_back(path);
    }
    std::sort(logs.begin(), logs.end());
    for (size_t i = 0; i + keep < logs.size(); ++i) DeleteFileW(logs[i].c_str());
}

const char* level_name(Level l) {
    switch (l) {
        case Level::Trace: return "trace";
        case Level::Debug: return "debug";
        case Level::Info: return "info";
        case Level::Warn: return "warn";
        case Level::Error: return "error";
    }
    return "?";
}

void emit(Level level, std::string_view channel, std::string_view message, bool console) {
    const bool session = g_session.load();
    if (!console && !session) return;
    std::lock_guard lock(g_mu);
    const auto it = g_channels.find(channel);
    const bool keep = !session || level >= (it == g_channels.end() ? g_default : it->second);
    if (!console && !keep) return;
    std::string label = "[";
    label.append(level_name(level)).append("] ").append(channel).append(": ");
    if (keep) {
        auto rest = message;
        do {
            const auto end = rest.find('\n');
            auto line = session ? prefix() : std::string{};
            line.append(label).append(rest.substr(0, end));
            if (!session || enqueue(line, level)) {
                if (g_recent.size() == kRecentLines) g_recent.pop_front();
                diagnostics::record_line(line);
                g_recent.push_back(std::move(line));
            }
            if (end == rest.npos) break;
            rest.remove_prefix(end + 1);
        } while (!rest.empty());
    }
    if (!console) return;
    if (g_sink) g_sink(level, channel, message);
    else std::fprintf(stderr, "%s\n", label.append(message).c_str());
}

void vwrite(Level level, const char* channel, const char* fmt, va_list ap, bool console) {
    if (!console && !g_session.load(std::memory_order_relaxed)) return;
    char buf[2048];
    va_list copy;
    va_copy(copy, ap);
    const int n = std::vsnprintf(buf, sizeof buf, fmt, copy);
    va_end(copy);
    if (n < 0) return;
    if (static_cast<size_t>(n) < sizeof buf) {
        emit(level, channel, buf, console);
        return;
    }
    std::string full(static_cast<size_t>(n), '\0');
    std::vsnprintf(full.data(), full.size() + 1, fmt, ap);
    emit(level, channel, full, console);
}
}  // namespace

void set_sink(Sink sink) {
    std::lock_guard lk(g_mu);
    g_sink = std::move(sink);
}
void set_min_level(Level level) { g_min.store(level); }
Level min_level() { return g_min.load(std::memory_order_relaxed); }
void publish_tick(uint64_t tick) noexcept { g_tick.store(tick, std::memory_order_relaxed); }
uint64_t current_tick() noexcept { return g_tick.load(std::memory_order_relaxed); }

FileSession::FileSession(std::filesystem::path directory, std::string_view subfolder, size_t keep) {
    bool keep_all = false;
    if (directory.empty()) {
        if (const auto chosen = host_env_utf8("ALAMO_LOG_DIR"); !chosen.empty()) {
            directory = path_from_host_string(chosen);
            keep_all = true;
        } else if (const auto local = host_env_utf8("LOCALAPPDATA"); !local.empty()) {
            directory = path_from_host_string(local) / "alamo" / "logs" / subfolder;
        }
    }
    owner_ = !g_session.exchange(true);
    if (!owner_) return;
    g_recent.clear();
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    if (!ec) {
        FILETIME time;
        GetSystemTimePreciseAsFileTime(&time);
        wchar_t name[64];
        std::swprintf(name, std::size(name), L"engine-%08lx%08lx-%08lx.log", time.dwHighDateTime, time.dwLowDateTime,
                      GetCurrentProcessId());
        unique_handle file(CreateFileW((directory / name).c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                       CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (file) {
            try {
                g_writer = std::thread(run_writer, std::move(file));
            } catch (const std::system_error&) {
                warnf("log", "cannot start the log writer");
                return;
            }
            if (!keep_all) rotate(directory, keep);
            return;
        }
    }
    warnf("log", "cannot create session log in %s", path_to_native_utf8(directory).c_str());
}

bool FileSession::active() noexcept { return g_session.load(); }

FileSession::~FileSession() {
    if (!owner_) return;
    if (g_writer.joinable()) {
        {
            std::lock_guard lock(g_queue_mu);
            g_stop = true;
        }
        g_ready.notify_one();
        g_writer.join();
        g_stop = false;
    }
    g_channels.clear();
    g_default = Level::Info;
    g_flush = false;
    g_session = false;
}

bool set_file_levels(std::string_view spec) {
    std::lock_guard lock(g_mu);
    auto channels = g_channels;
    auto fallback = g_default;
    for (;;) {
        const auto comma = spec.find(',');
        const auto pair = spec.substr(0, comma);
        const auto eq = pair.find('=');
        if (eq == 0 || eq == pair.npos) return false;
        const auto key = pair.substr(0, eq);
        const auto value = pair.substr(eq + 1);
        bool found = false;
        for (auto level : {Level::Trace, Level::Debug, Level::Info, Level::Warn, Level::Error}) {
            if (value != level_name(level)) continue;
            if (key == "*") fallback = level;
            else channels[std::string(key)] = level;
            found = true;
            break;
        }
        if (!found) return false;
        if (comma == spec.npos) break;
        spec.remove_prefix(comma + 1);
    }
    g_channels = std::move(channels);
    g_default = fallback;
    return true;
}

void flush_each_line() { g_flush = true; }

void drain_on_crash() noexcept {
    const auto target = g_submitted.load();
    const auto until = GetTickCount64() + 1000;
    while (g_written.load() < target && GetTickCount64() < until) Sleep(1);
}

void write(Level level, std::string_view channel, std::string_view message) {
    emit(level, channel, message, level >= min_level());
}

std::vector<std::string> recent() {
    std::lock_guard lk(g_mu);
    return {g_recent.begin(), g_recent.end()};
}

#define ALAMO_LOG_FN(fn, lvl)                         \
    void fn(const char* channel, const char* fmt, ...) { \
        va_list ap;                                   \
        va_start(ap, fmt);                            \
        vwrite(lvl, channel, fmt, ap, lvl >= min_level()); \
        va_end(ap);                                   \
    }
ALAMO_LOG_FN(tracef, Level::Trace)
ALAMO_LOG_FN(debugf, Level::Debug)
ALAMO_LOG_FN(infof, Level::Info)
ALAMO_LOG_FN(warnf, Level::Warn)
ALAMO_LOG_FN(errorf, Level::Error)
#undef ALAMO_LOG_FN

void file_infof(const char* channel, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vwrite(Level::Info, channel, fmt, ap, false);
    va_end(ap);
}

}  // namespace alamo::log
