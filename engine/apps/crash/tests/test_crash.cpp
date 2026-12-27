// alamo_crash_tests: each crash kind, run in a child process of this exe, leaves exactly one minidump ("MDMP" header) and its
// .txt note in a fresh folder, and the child exits non-zero; ALAMO_CRASHDUMP=0 writes nothing. Child mode:
//   alamo_crash_tests --child <dump dir> <kind>
// `--symbols <alamo_headless.exe>` (CTest alamo_crash_symbols, builds with PDBs): that program crashes, and its minidump and
// PDB give the name of the function it crashed in.
#include "alamo/crash/crash_handler.hpp"
#include "alamo/core/log.hpp"
#include "alamo/core/log_file.hpp"
#include "alamo/test/support.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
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

// Stand in for Windows Error Reporting when the engine leaves the original filter in place.
LONG WINAPI catch_access(EXCEPTION_POINTERS* ep) {
    if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION)
        TerminateProcess(GetCurrentProcess(), kAccessCaught);
    return EXCEPTION_CONTINUE_SEARCH;
}

// Runs a command line and returns its exit code (or -1).
long run_command(const std::wstring& cmd) {
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(L'\0');
    const BOOL ok = CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi);
    if (!ok) return -1;
    WaitForSingleObject(pi.hProcess, 120000);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return static_cast<long>(code);
}

// Runs this exe in child mode with one extra environment variable; returns its exit code (or -1).
long run_child(const fs::path& dir, const std::string& kind, const char* env_name = nullptr, const char* env_value = nullptr) {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (env_name) SetEnvironmentVariableA(env_name, env_value);
    const long code = run_command(L"\"" + std::wstring(exe) + L"\" --child \"" + dir.wstring() + L"\" " + fs::path(kind).wstring());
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

void check_kind(const std::string& kind, const char* reason) {
    alamo::test::section(kind.c_str());
    const fs::path dir = fresh_dir(kind);
    const long code = run_child(dir, kind);
    CHECK(code != 0 && code != -1);
    const auto dumps = files_with(dir, ".dmp");
    const auto logs = files_with(dir, ".log");
    CHECK(logs.size() == 1);
    if (logs.size() == 1) CHECK(alamo::test::read_file(logs.front()).find("session: before crash") != std::string::npos);
    const auto notes = files_with(dir, ".txt");
    CHECK(dumps.size() == 1);
    CHECK(notes.size() == 1);
    if (dumps.size() == 1) {
        const std::string d = alamo::test::read_file(dumps[0]);
        CHECK(d.size() > 1024);
        CHECK(d.compare(0, 4, "MDMP") == 0);
    }
    if (notes.size() == 1) {
        const std::string t = alamo::test::read_file(notes[0]);
        CHECK(t.find(reason) != std::string::npos);
        CHECK(t.find("(FAILED)") == std::string::npos);
        std::printf("%s", t.c_str());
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
        alamo::crash::install(o);
        if (kind == "report") {  // buffered output, a report, then an exit code past the C runtime's exit
            std::printf("report child\n");
            alamo::crash::end_process(alamo::crash::write_report("_gpu.txt", "reason: test\n").empty() ? 1u : 0xE0475055u);
        }
        alamo::log::FileSession log_file(o.dump_dir);
        alamo::log::infof("session", "before crash");
        alamo::crash::crash_now(kind);
        return 0;  // a kind that did not crash
    }
#ifdef _WIN32
    if (argc == 3 && std::string_view(argv[1]) == "--symbols") return check_symbols(argv[2]);
    check_kind("access", "unhandled exception");
    check_kind("thread", "unhandled exception");
    check_kind("stack", "unhandled exception");
    check_kind("throw", "std::terminate");  // the CRT filter turns it into terminate (see crash_handler.cpp)
    check_kind("abort", "abort");
    check_kind("terminate", "std::terminate");
    check_kind("purecall", "pure virtual call");

    alamo::test::section("ALAMO_CRASHDUMP=0");
    const fs::path off = fresh_dir("off");
    CHECK(run_child(off, "access", "ALAMO_CRASHDUMP", "0") == kAccessCaught);
    CHECK(files_with(off, ".dmp").empty());
    CHECK(files_with(off, ".txt").empty());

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
