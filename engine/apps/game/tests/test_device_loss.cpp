// alamo_game_device_loss_tests ALAMO_GAME OUT_DIR galactic|battle|menu|dedicated (#1961, #1963; ALAMO_FOC_DATA and a GPU):
// runs alamo_game's smoke script with --inject-device-lost, so the device is lost on that screen, and checks what a player
// is left with: the GPU-loss exit code, one report beside the minidumps, and a recovery save that loads and ticks on (none
// on the main menu).
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "alamo/core/host_fs.hpp"
#include "alamo/game/exit_codes.hpp"
#include "alamo/game/game_data.hpp"
#include "alamo/game/game_session.hpp"
#include "alamo/game/save_games.hpp"
#include "alamo/jobs/job_system.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"

using namespace alamo;
namespace fs = std::filesystem;
using ::alamo::test::g_fail;

namespace {

struct Case {
    const char* name;
    const wchar_t* smoke;
    const wchar_t* frame;  // well inside `screen`'s part of the smoke script
    const char* screen;    // the report's
    bool saved, battle;
};
constexpr Case kCases[] = {
    {"menu", L"campaign", L"44", "menu", false, false},
    {"galactic", L"campaign", L"100", "galactic", true, false},
    {"battle", L"skirmish", L"400", "battle", true, true},
    {"dedicated", L"dedicated", L"100", "galactic", true, false},
};

DWORD run_game(const fs::path& exe, const fs::path& out, const Case& c) {
    SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
    const HANDLE log = CreateFileW((out / "log.txt").c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherit, CREATE_ALWAYS,
                                   FILE_ATTRIBUTE_NORMAL, nullptr);
    if (log == INVALID_HANDLE_VALUE) return 1;
    SetEnvironmentVariableW(L"ALAMO_CRASHDUMP_DIR", (out / "crashes").c_str());
    std::wstring line = L"\"" + fs::path(exe).make_preferred().wstring() + L"\" --hidden --audio null --smoke " + c.smoke + L" --inject-device-lost " + c.frame +
                        L" --png-dir \"" + out.wstring() + L"\" --saves-dir \"" + (out / "saves").wstring() + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = log;
    PROCESS_INFORMATION pi{};
    DWORD code = 1;
    if (CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) {
        if (WaitForSingleObject(pi.hProcess, 300'000) != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 98);  // hung
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    CloseHandle(log);
    return code;
}

void check_save(const char* foc, const std::string& dir, bool battle) {
    std::vector<game::SaveEntry> recovery;
    for (const game::SaveEntry& e : game::list_saves(dir))
        if (e.name.starts_with("Recovery - ")) recovery.push_back(e);
    CHECK(recovery.size() == 1);
    if (recovery.size() != 1) return;
    game::GameData data;
    std::string err;
    CHECK(game::load_game_data(foc, {}, data, &err));
    jobs::JobSystem js(jobs::JobSystemConfig{2});
    const std::unique_ptr<game::GameSession> s = game::load_game(data, js, recovery[0].path, &err);
    if (!s) std::printf("load: %s\n", err.c_str());
    CHECK(s != nullptr);
    if (!s) return;
    std::printf("recovery save: %s, tick %llu\n", recovery[0].name.c_str(), static_cast<unsigned long long>(recovery[0].tick));
    CHECK(s->host().frame() == recovery[0].tick && (s->battle() != nullptr) == battle);
    for (int i = 0; i < 30; ++i) CHECK(s->tick());
}

}  // namespace

ALAMO_TEST_MAIN_ARGS("alamo_game_device_loss_tests") {
    const char* foc = std::getenv("ALAMO_FOC_DATA");
    if (!foc || !*foc) {
        std::printf("alamo_game_device_loss_tests: ALAMO_FOC_DATA not set: skipped\n");
        return 0;
    }
    for (const Case& c : kCases) {
        if (argc != 4 || std::string(argv[3]) != c.name) continue;
        const fs::path out = fs::absolute(fs::path(argv[2]) / c.name);
        std::error_code ec;
        fs::remove_all(out, ec);
        fs::create_directories(out / "saves", ec);
        CHECK(run_game(fs::absolute(argv[1]), out, c) == game::kGpuLostExitCode);
        std::vector<fs::path> reports;
        for (const fs::directory_entry& e : fs::directory_iterator(out / "crashes", ec)) reports.push_back(e.path());
        CHECK(reports.size() == 1);  // no minidump: nothing crashed
        const std::string frame = path_to_utf8(fs::path(c.frame));
        const std::string report = reports.empty() ? std::string() : ::alamo::test::read_file(reports[0]);
        std::printf("%s", report.c_str());
        CHECK(report.starts_with("reason: GPU device lost\n"));
        CHECK(report.find("\nscreen: " + std::string(c.screen) + "\n") != std::string::npos);
        CHECK(report.find(c.saved ? "\nrecovery save: written: " : "\nrecovery save: not needed") != std::string::npos);
        // #1962: the breadcrumbs of the frames in flight, down to the frame whose submit was refused.
        CHECK(report.find("\nlast GPU pass begun and not ended: ") != std::string::npos);
        CHECK(report.find("\n  frame " + frame + ": not begun, ") != std::string::npos);
        CHECK(report.find(", hud, present\n") != std::string::npos);  // the frame before it
        CHECK(report.find("none, the loss was injected by a test\n") != std::string::npos || report.find("the extension was not available\n") != std::string::npos);
        CHECK(report.find(" log lines:\n") != std::string::npos);
        const std::string saves = path_to_utf8(out / "saves");
        if (c.saved) check_save(foc, saves, c.battle);
        else CHECK(game::list_saves(saves).empty());
        return ::alamo::test::report("alamo_game_device_loss_tests");
    }
    std::printf("usage: alamo_game_device_loss_tests ALAMO_GAME OUT_DIR galactic|battle|menu|dedicated\n");
    return 2;
}
