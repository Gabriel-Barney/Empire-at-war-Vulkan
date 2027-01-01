#include "alamo/core/log.hpp"
#include "alamo/core/log_file.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"

#include <algorithm>
#include <filesystem>
#include <thread>
#include <fstream>
#include <windows.h>

namespace fs = std::filesystem;
namespace logger = alamo::log;

ALAMO_TEST_MAIN("alamo_core_log_tests") {
    const auto dir = fs::temp_directory_path() / ("alamo_log_" + std::to_string(GetCurrentProcessId()) + "_" + std::to_string(GetTickCount64()));
    logger::set_min_level(logger::Level::Warn);
    std::vector<std::string> console;
    logger::set_sink([&](auto, auto, auto msg) { console.emplace_back(msg); });
    {
        logger::FileSession file(dir);
        CHECK(logger::set_file_levels("ai=debug,vk=warn"));
        CHECK(!logger::set_file_levels("ai=error,vk=invalid"));
        logger::publish_tick(42);
        logger::debugf("ai", "goal %d", 5);
        logger::debugf("other", "filtered");
        logger::infof("vk", "filtered");
        logger::infof("session", "seed 123");
        logger::warnf("vk", "warning");
    }
    CHECK(console == std::vector<std::string>{"warning"});
    const auto lines = logger::recent();
    CHECK(lines.size() == 3);
    if (lines.size() == 3) {
        CHECK(lines[0].find("thread=" + std::to_string(GetCurrentThreadId())) != std::string::npos);
        CHECK(lines[0].ends_with("tick=42 [debug] ai: goal 5"));
        CHECK(lines[1].ends_with("[info] session: seed 123"));
        CHECK(lines[2].ends_with("[warn] vk: warning"));
        CHECK(alamo::test::read_file(fs::directory_iterator(dir)->path()) == lines[0] + "\n" + lines[1] + "\n" + lines[2] + "\n");
    }
    const auto unrelated = dir / "engine-player.log";
    std::ofstream(unrelated) << "keep";
    for (int i = 0; i < 7; ++i) {
        logger::FileSession file(dir);
        logger::infof("run", "%d", i);
    }
    size_t count = 0;
    for (const auto& e : fs::directory_iterator(dir)) {
        if (e.path() == unrelated) continue;
        ++count;
        CHECK(alamo::test::read_file(e.path()).find("run: ") != std::string::npos);
    }
    CHECK(count == 5);
    CHECK(alamo::test::read_file(unrelated) == "keep");
    console.clear();
    {
        logger::FileSession failed(unrelated);
        for (int i = 0; i < 201; ++i) logger::infof("tail", "%d", i);
    }
    CHECK(console.size() == 1);
    CHECK(logger::recent().size() == 200);
    CHECK(logger::recent().front().ends_with("tail: 1"));
    {
        logger::FileSession file(dir);
        const std::string long_text(4096, 'a');
        logger::infof("session", "%s\nend", long_text.c_str());
        const auto multi = logger::recent();
        CHECK(multi.size() == 2);
        if (multi.size() == 2) {
            CHECK(multi[0].ends_with(long_text));
            CHECK(multi[1].ends_with("tick=42 [info] session: end"));
        }
    }
    const auto workers = dir / "workers";
    {
        logger::FileSession file(workers);
        { logger::FileSession nested(dir / "ignored"); }
        CHECK(!fs::exists(dir / "ignored"));
        CHECK(logger::FileSession::active());
        CHECK(logger::set_file_levels("*=trace"));
        std::vector<std::jthread> threads;
        for (int t = 0; t < 4; ++t) {
            threads.emplace_back([t] {
                unsigned seed = static_cast<unsigned>(t + 1);
                for (int i = 0; i < 500; ++i) {
                    logger::tracef("jobs", "worker %d line %d", t, i);
                    seed = seed * 1664525u + 1013904223u;
                    if ((seed >> 28) == 0) (void)logger::recent();
                }
            });
        }
    }
    const auto output = alamo::test::read_file(fs::directory_iterator(workers)->path());
    CHECK(std::count(output.begin(), output.end(), '\n') == 2000);
    std::string tail;
    for (const auto& line : logger::recent()) tail += line + '\n';
    CHECK(output.ends_with(tail));
    // ALAMO_LOG_DIR replaces the default folder only, and nothing in it is removed: a test may start the game many times.
    const auto chosen = dir / L"\u05d0\u05d1_\u4e2d\u6587";
    const auto files_in = [](const fs::path& folder) {
        std::error_code ec;
        return std::distance(fs::directory_iterator(folder, ec), fs::directory_iterator());
    };
    const auto logs_in = [](const fs::path& folder) {
        std::error_code ec;
        return std::count_if(fs::directory_iterator(folder, ec), fs::directory_iterator(), [](const auto& e) { return e.is_regular_file(); });
    };
    CHECK(_wputenv_s(L"ALAMO_LOG_DIR", chosen.c_str()) == 0);
    for (int i = 0; i < 7; ++i) logger::FileSession file;
    CHECK(files_in(chosen) == 7);
    const auto given = dir / "given";
    for (int i = 0; i < 7; ++i) logger::FileSession file(given);
    CHECK(files_in(given) == 5);
    CHECK(files_in(chosen) == 7);
    CHECK(_wputenv_s(L"ALAMO_LOG_DIR", L"") == 0);
    // A program with its own folder under the default one: neither rotation removes or counts the other's logs, and a log
    // that is open stays.
    const auto local = dir / "local", game_logs = local / "alamo" / "logs", headless_logs = game_logs / "headless";
    CHECK(_wputenv_s(L"LOCALAPPDATA", local.c_str()) == 0);
    for (int i = 0; i < 7; ++i) logger::FileSession file;
    CHECK(logs_in(game_logs) == 5);
    fs::create_directories(headless_logs);
    const auto running = headless_logs / "engine-0000000000000001-00000001.log";
    const HANDLE open = CreateFileW(running.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(open != INVALID_HANDLE_VALUE);
    for (int i = 0; i < 12; ++i) logger::FileSession file({}, "headless", 10);
    CHECK(fs::exists(running));
    CHECK(logs_in(headless_logs) == 11);
    CloseHandle(open);
    CHECK(logs_in(game_logs) == 5);
    for (int i = 0; i < 7; ++i) logger::FileSession file;
    CHECK(logs_in(game_logs) == 5);
    CHECK(logs_in(headless_logs) == 11);
    // A line for the file only, whatever the console shows. Without a session it goes nowhere.
    logger::set_min_level(logger::Level::Info);
    console.clear();
    {
        logger::FileSession file(dir / "file_only");
        CHECK(logger::min_level() == logger::Level::Info);
        logger::file_infof("run", "only %s", "here");
        logger::infof("run", "both");
    }
    CHECK(console == std::vector<std::string>{"both"});
    const auto both = alamo::test::read_file(fs::directory_iterator(dir / "file_only")->path());
    CHECK(both.find("[info] run: only here\n") != std::string::npos && both.ends_with("[info] run: both\n"));
    logger::file_infof("run", "nowhere");
    CHECK(console.size() == 1 && logger::recent().back().ends_with("run: both"));
    logger::set_sink(nullptr);
    fs::remove_all(dir);
    return alamo::test::report("alamo_core_log_tests");
}
