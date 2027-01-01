#pragma once
#include <filesystem>
#include <string_view>

namespace alamo::log {

// One session per process. Construct before starting workers, destroy after they stop.
// The default directory is ALAMO_LOG_DIR, whose files are all kept, else %LOCALAPPDATA%\alamo\logs. Other directories
// keep the newest five logs. Failure leaves the in-memory tail available.
class FileSession {
public:
    explicit FileSession(std::filesystem::path directory = {});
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
// Bounded wait for already submitted lines on abnormal exit. No allocations or logger locks.
void drain_on_crash() noexcept;

}  // namespace alamo::log
