#pragma once
#include <cstddef>
#include <filesystem>
#include <string_view>

namespace alamo::log {

// One session per process. Construct before starting workers, destroy after they stop.
// The default directory is ALAMO_LOG_DIR, whose files are all kept, else %LOCALAPPDATA%\alamo\logs\<subfolder>. Other
// directories keep the newest `keep` logs, and a log that a process has open. Failure leaves the in-memory tail available.
class FileSession {
public:
    explicit FileSession(std::filesystem::path directory = {}, std::string_view subfolder = {}, size_t keep = 5);
    ~FileSession();
    static bool active() noexcept;
    FileSession(const FileSession&) = delete;
    FileSession& operator=(const FileSession&) = delete;

private:
    bool owner_ = false;
};

// Comma-separated channel=level pairs, with * for the default. Invalid input changes nothing.
bool set_file_levels(std::string_view spec);
void flush_each_line();
// An Info line for the session's file, which the console never shows. Nothing without a session.
void file_infof(const char* channel, const char* fmt, ...);
// Bounded wait for already submitted lines on abnormal exit. No allocations or logger locks.
void drain_on_crash() noexcept;

}  // namespace alamo::log
