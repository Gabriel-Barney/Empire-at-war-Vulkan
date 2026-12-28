// alamo_cpu_check_tests <probe> <console exe>... --windowed <windowed exe>...: with ALAMO_CPU_CHECK_TEST set, every program
// says what is missing and ends with the unsupported-CPU code. A captured program only prints; a windowed one whose output
// nobody reads shows the same text in a message box. The probe also shows that no C++ static initialiser ran first.
#include <windows.h>

#include <filesystem>
#include <string>
#include <string_view>

#include "alamo/cpu_check/exit_code.hpp"
#include "alamo/test/support.hpp"

namespace fs = std::filesystem;
using alamo::cpu_check::kUnsupportedCpuExitCode;

namespace {

wchar_t g_desktop[] = L"alamo_cpu_check_tests";  // the programs run here, so that no message box appears on the user's screen

struct Ended {
    DWORD code = 0;
    std::string output, box;
};

struct BoxSearch {
    DWORD pid = 0;
    HWND box = nullptr;
};

HWND find_box(DWORD pid) {
    BoxSearch search{pid, nullptr};
    EnumWindows(
        [](HWND w, LPARAM p) -> BOOL {
            auto& s = *reinterpret_cast<BoxSearch*>(p);
            DWORD owner = 0;
            GetWindowThreadProcessId(w, &owner);
            char name[16] = {};
            if (owner == s.pid && GetClassNameA(w, name, sizeof name) && std::string_view(name) == "#32770") s.box = w;
            return s.box == nullptr;
        },
        reinterpret_cast<LPARAM>(&search));
    return search.box;
}

// Runs the program. captured: its output goes to a file that is read back; otherwise it gets none, and a message box is
// read and closed.
Ended run(const fs::path& exe, const char* override_value, bool captured) {
    Ended e;
    SetEnvironmentVariableA("ALAMO_CPU_CHECK_TEST", override_value);
    const fs::path log = fs::temp_directory_path() / "alamo_cpu_check_output.txt";
    SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
    HANDLE out = nullptr;
    if (captured)
        out = CreateFileW(log.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherit, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.lpDesktop = g_desktop;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = out;
    PROCESS_INFORMATION pi{};
    std::wstring line = L"\"" + fs::path(exe).make_preferred().wstring() + L"\"";
    const BOOL started = CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CHECK(started);
    if (started) {
        DWORD waited = WAIT_TIMEOUT;
        for (int i = 0; i < 600 && waited == WAIT_TIMEOUT; ++i) {
            waited = WaitForSingleObject(pi.hProcess, 50);
            const HWND box = captured ? nullptr : find_box(pi.dwProcessId);
            if (!box || !e.box.empty()) continue;
            char text[1024] = {};
            GetDlgItemTextA(box, 0xFFFF, text, sizeof text);  // a message box's text control
            e.box = text;
            PostMessageA(box, WM_CLOSE, 0, 0);
        }
        if (waited != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 98);  // hung
        GetExitCodeProcess(pi.hProcess, &e.code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    if (out) {
        CloseHandle(out);
        e.output = alamo::test::read_file(log);
    }
    return e;
}

bool names_features(const std::string& text) {
    for (const char* name : {"processor does not support", "AVX2", "FMA", "BMI1", "BMI2", "LZCNT"})
        if (text.find(name) == std::string::npos) return false;
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    const HDESK desktop = CreateDesktopW(g_desktop, nullptr, nullptr, 0, GENERIC_ALL, nullptr);
    const bool hidden = desktop && SetThreadDesktop(desktop);  // find_box looks on this thread's desktop
    CHECK(hidden);
    if (!hidden) return alamo::test::report("alamo_cpu_check_tests");
    alamo::test::section("the probe");
    Ended e = run(argv[1], nullptr, true);
    CHECK(e.code == 0 && e.output.find("static initialiser") != std::string::npos && e.output.find("main") != std::string::npos);
    e = run(argv[1], "cpu", true);
    CHECK(e.code == kUnsupportedCpuExitCode && names_features(e.output));
    CHECK(e.output.find("static initialiser") == std::string::npos && e.output.find("main") == std::string::npos);
    e = run(argv[1], "windows", true);
    CHECK(e.code == kUnsupportedCpuExitCode && e.output.find("does not enable") != std::string::npos);

    bool windowed = false;
    for (int i = 2; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--windowed") {
            windowed = true;
            continue;
        }
        alamo::test::section(argv[i]);
        e = run(argv[i], "cpu", true);
        std::printf("%s", e.output.c_str());
        CHECK(e.code == kUnsupportedCpuExitCode && names_features(e.output));
        e = run(argv[i], "cpu", false);
        CHECK(e.code == kUnsupportedCpuExitCode && names_features(e.box) == windowed);
    }
    return alamo::test::report("alamo_cpu_check_tests");
}
