// alamo_crash_tests: each crash kind, run in a child process of this exe, leaves exactly one minidump ("MDMP" header) and its
// .txt note in a fresh folder, and the child exits non-zero; ALAMO_CRASHDUMP=0 writes nothing. Child mode:
//   alamo_crash_tests --child <dump dir> <kind>
// `--symbols <alamo_headless.exe>` (CTest alamo_crash_symbols, builds with PDBs): that program crashes, and its minidump and
// PDB give the name of the function it crashed in.
// `--headless-log <alamo_headless.exe>` (CTest alamo_crash_headless_log): that program crashes, and its engine log holds the
// lines written before. An exception nothing catches is named with crash reports on and off.
#include "alamo/crash/crash_handler.hpp"
#include "alamo/core/heartbeat.hpp"
#include "alamo/core/host_handle.hpp"
#include "alamo/core/log.hpp"
#include "alamo/core/diagnostics.hpp"
#include "alamo/core/log_file.hpp"
#include "alamo/test/support.hpp"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <thread>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#ifdef _WIN32
#include <windows.h>
// DbgHelp after windows.h (it uses its types).
#include <dbghelp.h>
#endif

namespace fs = std::filesystem;

namespace {

#ifdef _WIN32
constexpr long kAccessCaught = 73;
constexpr const char* kErrors = "stderr.out";  // a child's stderr, in the folder it was given

// An exception message that tries to add lines of its own to the report, is not UTF-8 and is far too long.
std::string hostile_message() { return "first\nreason: forged\r\x1b[2J \xff \"C:\\a\" " + std::string(20000, 'x'); }

// Stand in for Windows Error Reporting when the engine leaves the original filter in place.
LONG WINAPI catch_access(EXCEPTION_POINTERS* ep) {
    if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION)
        TerminateProcess(GetCurrentProcess(), kAccessCaught);
    return EXCEPTION_CONTINUE_SEARCH;
}

// Runs a command line and returns its exit code (or -1). Its stderr goes to `errors` when given.
long run_command(const std::wstring& cmd, const fs::path& errors = {}, DWORD timeout = 120000) {
    STARTUPINFOW si{};
    si.cb = sizeof si;
    alamo::unique_handle file;
    if (!errors.empty()) {
        SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
        file.reset(CreateFileW(errors.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherit, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
        si.hStdError = file.get();
    }
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(L'\0');
    const BOOL ok = CreateProcessW(nullptr, buf.data(), nullptr, nullptr, file ? TRUE : FALSE, 0, nullptr, nullptr, &si, &pi);
    if (!ok) return -1;
    if (WaitForSingleObject(pi.hProcess, timeout) != WAIT_OBJECT_0) {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 5000);
    }
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return static_cast<long>(code);
}

fs::path this_exe() {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    return exe;
}

// Runs this exe (or a copy of it) in child mode with one extra environment variable; returns its exit code (or -1).
long run_child(const fs::path& dir, const std::string& kind, const char* env_name = nullptr, const char* env_value = nullptr,
               const fs::path& exe = this_exe()) {
    if (env_name) SetEnvironmentVariableA(env_name, env_value);
    const long code = run_command(L"\"" + exe.wstring() + L"\" --child \"" + dir.wstring() + L"\" " + fs::path(kind).wstring(),
                                  dir / kErrors, kind == "hang" ? 10000 : 120000);
    if (env_name) SetEnvironmentVariableA(env_name, nullptr);
    return code;
}

std::vector<fs::path> files_with(const fs::path& dir, const char* ext) {
    std::vector<fs::path> out;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(dir, ec))
        if (e.path().extension() == ext) out.push_back(e.path());
    return out;
}

fs::path fresh_dir(const std::string& kind) {
    const fs::path d = fs::temp_directory_path() / "alamo_crash_tests" / kind;
    std::error_code ec;
    fs::remove_all(d, ec);
    fs::create_directories(d, ec);
    return d;
}

// Overwrite the ring repeatedly while the reader copies it. A racing reader
// may miss an entry, but cannot see a torn payload or a line out of order.
void check_snapshot_race() {
    alamo::test::section("snapshot during log wraparound");
    std::vector<std::string> messages;
    unsigned seed = 2196;
    for (int i = 0; i < 6000; ++i) {
        seed = 1664525u * seed + 1013904223u;
        messages.push_back(std::to_string(i) + " " + std::string(1 + seed % 512, static_cast<char>('a' + seed % 26)));
    }
    std::atomic<bool> done = false;
    alamo::log::set_sink([](auto, auto, auto) {});
    std::thread writer([&] {
        for (const auto& message : messages) alamo::log::write(alamo::log::Level::Info, "race", message);
        done.store(true);
    });
    static char storage[alamo::diagnostics::kSnapshotBytes];
    constexpr std::string_view prefix = "[info] race: ";
    size_t count = 0;
    do {
        const bool final = done.load();
        std::string_view text(storage, alamo::diagnostics::copy_snapshot(storage));
        count = 0;
        int last = -1;
        while (!text.empty()) {
            const auto end = text.find('\n');
            if (end == text.npos) {
                CHECK(false);
                break;
            }
            auto line = text.substr(0, end);
            text.remove_prefix(end + 1);
            if (!line.starts_with(prefix)) continue;
            line.remove_prefix(prefix.size());
            int index = -1;
            const auto result = std::from_chars(line.data(), line.data() + line.size(), index);
            CHECK(result.ec == std::errc() && index > last && static_cast<size_t>(index) < messages.size() &&
                  line == messages[static_cast<size_t>(index)]);
            last = index;
            ++count;
        }
        CHECK(count <= 200);
        if (final) break;
    } while (true);
    writer.join();
    alamo::log::set_sink(nullptr);
    CHECK(count == 200);
}

void check_kind(const std::string& kind, const std::string& reason, const std::string& message = {}) {
    alamo::test::section(kind.c_str());
    const fs::path dir = fresh_dir(kind);
    const auto start = GetTickCount64();
    const long code = run_child(dir, kind);
    if (kind == "hang") {
        CHECK(code == 3);
        CHECK(GetTickCount64() - start < 3000);
    }
    CHECK(code != 0 && code != -1);
    const auto dumps = files_with(dir, ".dmp");
    const auto logs = files_with(dir, ".log");
    if (kind != "hang") {  // a hang cannot safely drain the logger
        CHECK(logs.size() == 1);
        if (logs.size() == 1) CHECK(alamo::test::read_file(logs.front()).find("session: before crash") != std::string::npos);
    }
    const auto notes = files_with(dir, ".txt");
    CHECK(dumps.size() == 1);
    CHECK(notes.size() == 1);
    if (dumps.size() == 1) {
        std::string d = alamo::test::read_file(dumps[0]);
        CHECK(d.size() > 1024);
        CHECK(d.compare(0, 4, "MDMP") == 0);
        MINIDUMP_DIRECTORY* entry = nullptr;
        void* bytes = nullptr;
        ULONG length = 0;
        if (kind == "hang") {
            CHECK(dumps[0].filename().string().starts_with("crashtest-hang-"));
            CHECK(MiniDumpReadDumpStream(d.data(), ThreadInfoListStream, &entry, &bytes, &length));
            CHECK(MiniDumpReadDumpStream(d.data(), ThreadNamesStream, &entry, &bytes, &length));
            const auto* names = static_cast<const MINIDUMP_THREAD_NAME_LIST*>(bytes);
            bool found = false;
            for (ULONG i = 0; names && i < names->NumberOfThreadNames; ++i) {
                const auto offset = names->ThreadNames[i].RvaOfThreadName;
                const auto* name = reinterpret_cast<const MINIDUMP_STRING*>(d.data() + offset);
                if (std::wstring_view(name->Buffer, name->Length / sizeof(wchar_t)) == L"Hang test") found = true;
            }
            CHECK(found);
            bytes = nullptr;
        }
        CHECK(MiniDumpReadDumpStream(d.data(), CommentStreamA, &entry, &bytes, &length));
        if (bytes && notes.size() == 1) {
            std::string_view stream(static_cast<char*>(bytes), length);
            if (stream.ends_with('\0')) stream.remove_suffix(1);
            CHECK(stream == alamo::test::read_file(notes.front()));
        }
    }
    if (notes.size() == 1) {
        const std::string t = alamo::test::read_file(notes[0]);
        CHECK(t.find(reason) != std::string::npos);
        const std::string said = alamo::test::read_file(dir / kErrors);
        if (!message.empty()) {
            CHECK(t.starts_with("reason: " + reason + "\nmessage: " + message + "\nthread: "));
            CHECK(said.starts_with("crash: " + reason + ": " + message + "; dump written to "));
        } else {
            CHECK(t.find("message: ") == std::string::npos);
            if (kind != "hang") CHECK(said.starts_with("crash: " + reason + "; dump written to "));
        }
        if (kind == "hang") {
            CHECK(t.find("screen: battle") != t.npos);
            CHECK(t.find("Hang test: busy") != t.npos);
        }
        CHECK(t.find("(FAILED)") == std::string::npos);
        CHECK(t.find("build: ") != std::string::npos);
        CHECK(t.find("session: before crash") != std::string::npos);
        if (kind == "early") {
            CHECK(t.find("session: none") != std::string::npos);
        } else {
            CHECK(t.find("seed: 1234") != std::string::npos);
            CHECK(t.find("tick: 987") != std::string::npos);
            CHECK(t.find("mode: space") != std::string::npos);
            CHECK(t.find("map: TestMap") != std::string::npos);
            CHECK(t.find("mods in load order: Patch (2), Base (1)") != std::string::npos);
            CHECK(t.find("test: retained [1]") == std::string::npos);
            CHECK(t.find(kind == "locked" ? "test: retained [3]" : "test: retained [2]") != std::string::npos);
        }
        if (kind == "locked") CHECK(t.find("test: sink entered") != std::string::npos);
    }
}

// The function a dump's exception happened in, from the dump and the program's PDB beside it ("" when they do not tell).
std::string crashed_function(std::string dump, const fs::path& exe) {
    MINIDUMP_DIRECTORY* dir = nullptr;
    void* stream = nullptr;
    ULONG size = 0;
    if (!MiniDumpReadDumpStream(dump.data(), ExceptionStream, &dir, &stream, &size)) return {};
    const ULONG64 address = static_cast<const MINIDUMP_EXCEPTION_STREAM*>(stream)->ExceptionRecord.ExceptionAddress;
    if (!MiniDumpReadDumpStream(dump.data(), ModuleListStream, &dir, &stream, &size)) return {};
    const auto* modules = static_cast<const MINIDUMP_MODULE_LIST*>(stream);
    std::string name;
    const HANDLE session = &name;  // any unique value: the dump's process is gone
    SymSetOptions(SYMOPT_EXACT_SYMBOLS | SYMOPT_FAIL_CRITICAL_ERRORS | SYMOPT_UNDNAME);
    if (!SymInitializeW(session, exe.parent_path().c_str(), FALSE)) return {};
    for (ULONG i = 0; i < modules->NumberOfModules; ++i) {
        const MINIDUMP_MODULE& m = modules->Modules[i];
        if (address < m.BaseOfImage || address >= m.BaseOfImage + m.SizeOfImage) continue;
        IMAGEHLP_MODULEW64 info{};
        info.SizeOfStruct = sizeof info;
        if (!SymLoadModuleExW(session, nullptr, exe.c_str(), nullptr, m.BaseOfImage, m.SizeOfImage, nullptr, 0) ||
            !SymGetModuleInfoW64(session, m.BaseOfImage, &info) || info.SymType != SymPdb)
            continue;
        alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + 1024] = {};
        auto* symbol = reinterpret_cast<SYMBOL_INFO*>(buffer);
        symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
        symbol->MaxNameLen = 1024;
        if (SymFromAddr(session, address, nullptr, symbol)) name = symbol->Name;
    }
    SymCleanup(session);
    return name;
}

int check_symbols(const fs::path& exe) {
    const fs::path dir = fresh_dir("symbols");
    SetEnvironmentVariableW(L"ALAMO_CRASHDUMP_DIR", dir.c_str());
    SetEnvironmentVariableA("ALAMO_CRASH_TEST", "access");
    CHECK(static_cast<unsigned long>(run_command(L"\"" + exe.wstring() + L"\"")) == EXCEPTION_ACCESS_VIOLATION);
    const auto dumps = files_with(dir, ".dmp");
    CHECK(dumps.size() == 1);
    if (dumps.size() == 1) {
        const std::string name = crashed_function(alamo::test::read_file(dumps[0]), exe);
        std::printf("crashed in: %s\n", name.c_str());
        CHECK(name.find("null_write") != std::string::npos);
    }
    return alamo::test::report("alamo_crash_symbols");
}

int check_headless_log(const fs::path& exe) {
    const fs::path dir = fresh_dir("headless-log");
    SetEnvironmentVariableW(L"ALAMO_CRASHDUMP_DIR", dir.c_str());
    SetEnvironmentVariableW(L"ALAMO_LOG_DIR", dir.c_str());
    SetEnvironmentVariableA("ALAMO_CRASH_TEST", "access");
    CHECK(static_cast<unsigned long>(run_command(L"\"" + exe.wstring() + L"\" --synthetic 4")) == EXCEPTION_ACCESS_VIOLATION);
    CHECK(files_with(dir, ".dmp").size() == 1);
    const auto logs = files_with(dir, ".log");
    CHECK(logs.size() == 1);
    if (logs.size() == 1) CHECK(alamo::test::read_file(logs[0]).ends_with("[info] headless: started: --synthetic 4\n"));

    alamo::test::section("an uncaught exception names itself, with crash reports on and off");
    const fs::path on = fresh_dir("headless-throw"), off = fresh_dir("headless-throw-off");
    SetEnvironmentVariableA("ALAMO_CRASH_TEST", nullptr);
    SetEnvironmentVariableW(L"TEMP", (on / "missing").c_str());  // #2641: temp_directory_path throws
    SetEnvironmentVariableW(L"TMP", (on / "missing").c_str());
    const std::wstring run = L"\"" + exe.wstring() + L"\" --skirmish-ai synthetic --quiet";
    SetEnvironmentVariableW(L"ALAMO_CRASHDUMP_DIR", on.c_str());
    auto run_headless = [&](const fs::path& dir_of_run) {
        const auto code = static_cast<unsigned long>(run_command(run, dir_of_run / kErrors));
        std::printf("exit 0x%lX: %s\n", code, alamo::test::read_file(dir_of_run / kErrors).c_str());
        return code;
    };
    {  // TEMPORARY: what differs on the hosted machine (#2641)
        const fs::path t1 = on / "fs", t2 = on / "crash-test", t3 = on / "debuggee";
        for (const auto& d : {t1, t2, t3}) fs::create_directories(d);
        SetEnvironmentVariableW(L"ALAMO_CRASHDUMP_DIR", nullptr);
        const long fs_code = run_child(t1, "diag-fs");
        std::printf("diag fs in this exe: 0x%lX: %s\n", fs_code, alamo::test::read_file(t1 / kErrors).c_str());
        const long hand_code = run_child(t1, "diag-hand");
        std::printf("diag by hand in this exe: 0x%lX: %s\n", hand_code, alamo::test::read_file(t1 / kErrors).c_str());
        SetEnvironmentVariableW(L"ALAMO_CRASHDUMP_DIR", t2.c_str());
        SetEnvironmentVariableA("ALAMO_CRASH_TEST", "throw");
        std::printf("diag headless runtime_error, TEMP missing\n");
        run_headless(t2);
        SetEnvironmentVariableA("ALAMO_CRASH_TEST", nullptr);
        SetEnvironmentVariableW(L"ALAMO_CRASHDUMP_DIR", t3.c_str());
        STARTUPINFOW si{};
        si.cb = sizeof si;
        PROCESS_INFORMATION pi{};
        std::wstring line = run;
        if (CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, DEBUG_ONLY_THIS_PROCESS, nullptr, nullptr, &si, &pi)) {
            DEBUG_EVENT e{};
            uint64_t base = 0;
            while (WaitForDebugEvent(&e, 60000)) {
                DWORD how = DBG_CONTINUE;
                if (e.dwDebugEventCode == CREATE_PROCESS_DEBUG_EVENT) base = reinterpret_cast<uint64_t>(e.u.CreateProcessInfo.lpBaseOfImage);
                if (e.dwDebugEventCode == EXCEPTION_DEBUG_EVENT && e.u.Exception.ExceptionRecord.ExceptionCode != EXCEPTION_BREAKPOINT) {
                    how = DBG_EXCEPTION_NOT_HANDLED;
                    std::printf("diag debuggee: exception 0x%lX first %lu base 0x%llX\n", e.u.Exception.ExceptionRecord.ExceptionCode,
                                e.u.Exception.dwFirstChance, static_cast<unsigned long long>(base));
                }
                const bool ended = e.dwDebugEventCode == EXIT_PROCESS_DEBUG_EVENT;
                ContinueDebugEvent(e.dwProcessId, e.dwThreadId, how);
                if (ended) break;
            }
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
        SetEnvironmentVariableW(L"ALAMO_CRASHDUMP_DIR", on.c_str());
    }
    CHECK(run_headless(on) == 3);
    const auto notes = files_with(on, ".txt");
    CHECK(notes.size() == 1);
    if (notes.size() == 1) CHECK(alamo::test::read_file(notes[0]).find("\nmessage: temp_directory_path: ") != std::string::npos);
    CHECK(alamo::test::read_file(on / kErrors).find(": temp_directory_path: ") != std::string::npos);
    SetEnvironmentVariableA("ALAMO_CRASHDUMP", "0");
    SetErrorMode(SEM_NOGPFAULTERRORBOX);  // no Windows Error Reporting for a child that ends by itself
    CHECK(run_headless(off) == 0xC0000409ul);
    CHECK(alamo::test::read_file(off / kErrors).find(": temp_directory_path: ") != std::string::npos);
    CHECK(files_with(on, ".dmp").size() == 1 && files_with(off, ".dmp").empty());
    return alamo::test::report("alamo_crash_headless_log");
}
#endif

}  // namespace

int main(int argc, char** argv) {
    if (argc == 4 && std::string(argv[1]) == "--child") {
        alamo::crash::Options o;
        o.app_name = "crashtest";
        o.dump_dir = argv[2];
        const std::string_view kind = argv[3];
#ifdef _WIN32
        if (kind == "access") SetUnhandledExceptionFilter(catch_access);
#endif
        if (kind == "hang") {
            alamo::crash::set_screen("battle");
            _putenv_s("ALAMO_HANG_SECONDS", "1");
            _putenv_s("ALAMO_HANG_ACTION", "terminate");
        }
        if (kind.starts_with("off-")) {
            _putenv_s("ALAMO_CRASHDUMP", "0");
            _set_abort_behavior(0, _CALL_REPORTFAULT);  // no Windows Error Reporting for this child
        }
        alamo::crash::install(o);
        if (kind == "report") {  // buffered output, a report, then an exit code past the C runtime's exit
            std::printf("report child\n");
            alamo::crash::end_process(alamo::crash::write_report("_gpu.txt", "reason: test\n").empty() ? 1u : 0xE0475055u);
        }
        alamo::log::FileSession log_file(o.dump_dir);
        if (kind != "early") {
            alamo::diagnostics::set_mods("Patch (2), Base (1)");
            alamo::diagnostics::set_session(&o, 1234, "space", "TestMap");
            alamo::log::publish_tick(987);
        }
        alamo::log::set_min_level(alamo::log::Level::Warn);
        for (int i = 0; i < 201; ++i) alamo::log::infof("test", "retained [%d]", i);
        alamo::log::infof("session", "before crash");
        if (kind == "locked") {
            std::atomic<bool> entered = false;
            alamo::log::set_sink([&](auto, auto, auto) {
                entered.store(true);
                Sleep(INFINITE);
            });
            std::thread blocked([] { alamo::log::warnf("test", "sink entered"); });
            while (!entered.load()) Sleep(1);
            alamo::crash::crash_now("access");
            blocked.join();
        }
        if (kind == "early") alamo::crash::crash_now("access");
        if (kind == "hostile") throw std::runtime_error(hostile_message());
        if (kind.starts_with("diag-")) {
            auto heap = [](const char* at) {
                std::fprintf(stderr, "diag: %s %s\n", at, HeapValidate(GetProcessHeap(), 0, nullptr) ? "ok" : "!!");
                std::fflush(stderr);
            };
            heap("start");
            using Get = DWORD(WINAPI*)(DWORD, LPWSTR);
            for (const char* name : {"GetTempPathW", "GetTempPath2W"}) {
                const auto get = reinterpret_cast<Get>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), name)));
                static wchar_t room[1024];
                std::fill(std::begin(room), std::end(room), L'\x5A5A');
                const DWORD n = get ? get(261, room) : 0;
                size_t last = std::size(room);
                while (last > 0 && room[last - 1] == L'\x5A5A') --last;
                std::fprintf(stderr, "diag: %s returned %lu, wrote up to %zu of 261\n", name, n, last);
            }
            heap("after the calls");
            std::error_code ec;
            { const fs::path p = fs::temp_directory_path(ec); }
            heap("after temp_directory_path(ec)");
            const fs::path q = "some folder of a length that is not stored in the string itself";
            {
                std::exception_ptr e;
                try {
                    throw fs::filesystem_error("diag", q, std::make_error_code(std::errc::not_a_directory));
                } catch (...) {
                    e = std::current_exception();
                }
                heap("made by hand, caught and copied");
            }
            heap("made by hand, destroyed");
            {
                std::exception_ptr e;
                try {
                    (void)fs::temp_directory_path();
                } catch (...) {
                    e = std::current_exception();
                }
                heap("temp_directory_path(), caught and copied");
            }
            heap("temp_directory_path(), destroyed");
            if (kind == "diag-hand") throw fs::filesystem_error("diag", q, std::make_error_code(std::errc::not_a_directory));
            (void)fs::temp_directory_path();
        }
        if (kind == "empty") throw std::runtime_error("");
        if (kind == "foreign") throw 7;
        if (kind == "thread-throw") std::thread([] { alamo::crash::crash_now("throw"); }).join();
        if (kind.ends_with("threads-throw")) {  // the second thread fails while the first one's report is written
            std::vector<std::thread> threads;
            for (const DWORD wait : {0ul, 20ul})
                threads.emplace_back([wait] {
                    Sleep(wait);
                    alamo::crash::crash_now("throw");
                });
            for (std::thread& t : threads) t.join();
        }
        alamo::crash::crash_now(kind == "off-throw" ? "throw" : kind);
        return 0;  // a kind that did not crash
    }
#ifdef _WIN32
    // CTest gives every entry a crash folder. It would win over the folders the children are given.
    CHECK(_wputenv_s(L"ALAMO_CRASHDUMP_DIR", L"") == 0);
    if (argc == 3 && std::string_view(argv[1]) == "--symbols") return check_symbols(argv[2]);
    if (argc == 3 && std::string_view(argv[1]) == "--headless-log") return check_headless_log(argv[2]);
    alamo::test::section("retiring an old session preserves its replacement");
    {
        static char storage[alamo::diagnostics::kSnapshotBytes];
        auto snapshot = [&] { return std::string_view(storage, alamo::diagnostics::copy_snapshot(storage)); };
        int previous = 0, current = 0;
        using Status = alamo::diagnostics::SessionStatus;
        alamo::diagnostics::set_session(&previous, 1, "galactic", "First", Status::Cheated);
        CHECK(snapshot().starts_with("cheated: yes\n"));
        alamo::log::publish_tick(43);
        alamo::diagnostics::set_session(&current, 3, "space", "Attract", Status::Demo);
        CHECK(snapshot().starts_with("seed: 3\nmode: space\nmap: Attract"));
        alamo::diagnostics::end_session(&current);
        CHECK(snapshot().starts_with("cheated: yes\n"));
        alamo::diagnostics::set_session(&current, 2, "land", "Next");
        CHECK(!snapshot().starts_with("cheated: yes\n"));
        alamo::log::publish_tick(99);
        alamo::diagnostics::end_session(&current);
        CHECK(snapshot().starts_with("cheated: yes\n"));
        CHECK(snapshot().find("map: First\ntick: 43") != std::string_view::npos);
        alamo::diagnostics::set_session(&current, 2, "land", "Next");
        alamo::diagnostics::end_session(&previous);
        CHECK(snapshot().find("mode: land\nmap: Next") != std::string_view::npos);
        alamo::diagnostics::end_session(&current);
        CHECK(snapshot().starts_with("session: none"));
    }
    alamo::test::section("only one report per uninterrupted busy interval");
    {
        using namespace alamo::diagnostics;
        StallState state;
        Heartbeat sample{7, 1, ThreadRole::Simulation, false};
        CHECK(!state.observe(sample, 0, 1000));
        CHECK(!state.observe(sample, 5000, 1000));
        sample.busy = true;
        CHECK(!state.observe(sample, 6000, 1000));
        CHECK(!state.observe(sample, 6999, 1000));
        CHECK(state.observe(sample, 7000, 1000));
        CHECK(!state.observe(sample, 9500, 1000));
        ++sample.counter;
        CHECK(!state.observe(sample, 9600, 1000));
        CHECK(state.observe(sample, 10600, 1000));
        sample.id = 8;
        CHECK(!state.observe(sample, 12000, 1000));
        CHECK(!state.observe(sample, 14000, 0));
        CHECK(!state.observe(sample, 14500, 1000));
    }
    check_snapshot_race();
    check_kind("hang", "stalled: Hang test");
    check_kind("early", "unhandled exception");
    check_kind("locked", "unhandled exception");
    check_kind("access", "unhandled exception");
    check_kind("thread", "unhandled exception");
    check_kind("stack", "unhandled exception");
    const std::string thrown = "alamo crash test: uncaught exception";
    check_kind("throw", "std::terminate", thrown);  // the CRT filter turns it into terminate (see crash_handler.cpp)
    check_kind("thread-throw", "abort", thrown);    // set_terminate covers only the thread that called install()
    check_kind("threads-throw", "abort", thrown);
    check_kind("empty", "std::terminate", "no message");
    check_kind("foreign", "std::terminate", "not a std::exception");
    const std::string shown = "first reason: forged  [2J \xff \"C:\\a\" ";
    check_kind("hostile", "std::terminate", shown + std::string(1023 - shown.size(), 'x'));
    check_kind("abort", "abort");
    check_kind("terminate", "std::terminate");
    check_kind("purecall", "pure virtual call");

    alamo::test::section("ALAMO_CRASHDUMP=0");
    const fs::path off = fresh_dir("off");
    CHECK(run_child(off, "access", "ALAMO_CRASHDUMP", "0") == kAccessCaught);
    CHECK(files_with(off, ".dmp").empty());
    CHECK(files_with(off, ".txt").empty());

    const fs::path off_throw = fresh_dir("off-throw");
    CHECK(run_child(off_throw, "off-throw") == 3);
    CHECK(alamo::test::read_file(off_throw / kErrors) == "crash: abort: " + thrown + "\n");
    CHECK(files_with(off_throw, ".dmp").empty() && files_with(off_throw, ".txt").empty());

    alamo::test::section("a program name outside ASCII");  // #2642
    const fs::path named = fresh_dir("named"), copy = named / L"אב_中文.exe";
    fs::copy_file(this_exe(), copy);
    CHECK(static_cast<unsigned long>(run_child(named, "access", nullptr, nullptr, copy)) == EXCEPTION_ACCESS_VIOLATION);
    const auto named_notes = files_with(named, ".txt");
    CHECK(named_notes.size() == 1);
    if (named_notes.size() == 1) {
        const std::string t = alamo::test::read_file(named_notes[0]);
        CHECK(t.find("\nexception: 0xC0000005 (access violation)\naddress: ") != std::string::npos);
        CHECK(t.find(" (אב_中文.exe+0x") != std::string::npos);  // /utf-8: the literal is UTF-8
        CHECK(t.find("\naccess: write 0x0\nbuild: ") != std::string::npos);
    }

    alamo::test::section("ALAMO_CRASHDUMP_DIR wins over the program's folder");
    const fs::path given = fresh_dir("given"), chosen = fresh_dir("chosen");
    CHECK(run_child(given, "access", "ALAMO_CRASHDUMP_DIR", chosen.string().c_str()) != 0);
    CHECK(files_with(given, ".dmp").empty() && files_with(given, ".txt").empty());
    CHECK(files_with(chosen, ".dmp").size() == 1 && files_with(chosen, ".txt").size() == 1);

    alamo::test::section("a report beside the dumps, and an exit code of its own");
    const fs::path rep = fresh_dir("report");
    CHECK(static_cast<unsigned long>(run_child(rep, "report")) == 0xE0475055ul);
    const auto reports = files_with(rep, ".txt");
    CHECK(reports.size() == 1 && files_with(rep, ".dmp").empty());
    if (reports.size() == 1) {
        CHECK(reports[0].filename().string().ends_with("_gpu.txt"));
        CHECK(alamo::test::read_file(reports[0]) == "reason: test\n");
    }
    CHECK(alamo::crash::write_report("_gpu.txt", "x").empty());  // no install() here: no folder

    alamo::test::section("unknown kind does not crash");
    CHECK(run_child(fresh_dir("none"), "no-such-kind") == 0);
    CHECK(!alamo::crash::crash_now("no-such-kind"));
    CHECK(!alamo::crash::default_dump_dir().empty());

    // #338: under a %LOCALAPPDATA% outside the ANSI code page (Hebrew and CJK) the default folder keeps its name (UTF-8).
    alamo::test::section("default folder outside the ANSI code page");
    {
        wchar_t* old = nullptr;
        size_t len = 0;
        const bool had = _wdupenv_s(&old, &len, L"LOCALAPPDATA") == 0 && old;
        const std::wstring keep = had ? std::wstring(old) : std::wstring();
        std::free(old);
        _wputenv_s(L"LOCALAPPDATA", L"C:\\Temp\\אב_中文");
        const std::string dir = alamo::crash::default_dump_dir();
        std::printf("default dump folder: %s\n", dir.c_str());
        CHECK(dir == "C:\\Temp\\אב_中文\\alamo\\crashes");  // /utf-8: the literal is UTF-8
        _wputenv_s(L"LOCALAPPDATA", keep.c_str());
    }
#else
    CHECK(alamo::crash::install({}).empty());
#endif
    return alamo::test::report("alamo_crash_tests");
}
