// The engine log of one alamo_headless run (#2633; docs/DEVELOPMENT.md "Game logs").
#pragma once
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "alamo/core/log_file.hpp"

namespace alamo_headless {

// Runs start in bulk (mod audits, benchmarks, several at once), so they keep more logs than the game, in their own folder.
inline constexpr size_t kKeptLogs = 50;

// The modes that print, convert or check something and exit.
inline bool leaves_no_log(std::string_view flag) {
    return flag == "--help" || flag == "--list" || flag == "--compare" || flag == "--crc-convert" || flag == "--record-stream" ||
           flag == "--selfcheck";
}

// Takes --log CHANNEL=LEVEL,... and --log-flush out of `args`, read as alamo_game reads them, and opens the log. --log also
// opens one for a mode that leaves none. False: a value that --log rejects.
inline bool open_run_log(std::vector<std::string>& args, std::optional<alamo::log::FileSession>& file) {
    std::string command_line;
    std::vector<std::string> rest;
    bool keep = true, asked = false;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (i > 0) command_line += a.find(' ') == a.npos ? " " + a : " \"" + a + "\"";
        if (leaves_no_log(a)) keep = false;
        if (a == "--log") {
            if (i + 1 == args.size() || !alamo::log::set_file_levels(args[++i])) return false;
            command_line += " " + args[i];
            asked = true;
        } else if (a == "--log-flush") alamo::log::flush_each_line();
        else rest.push_back(a);
    }
    args = std::move(rest);
    if (keep || asked) file.emplace(std::filesystem::path(), "headless", kKeptLogs);
    alamo::log::file_infof("headless", "started:%s", command_line.c_str());
    return true;
}

}  // namespace alamo_headless
