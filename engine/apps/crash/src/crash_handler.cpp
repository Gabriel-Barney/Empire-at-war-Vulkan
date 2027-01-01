// [port] Crash minidumps (crash_handler.hpp). The dump thread is created at install time and touches no heap or CRT lock of
// its own after a crash (fixed buffers, Win32 file writes), because the crashing thread may hold them; only DbgHelp's
// MiniDumpWriteDump allocates, which is the documented in-process trade-off.
#include "alamo/crash/crash_handler.hpp"

#include <atomic>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>

#include "alamo/core/diagnostics.hpp"
#include "alamo/core/heartbeat.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/core/host_handle.hpp"
#include "alamo/core/log_file.hpp"

#ifdef _WIN32
#include <windows.h>
// DbgHelp after windows.h (it uses its types).
#include <dbghelp.h>

#include <csignal>
#include <cwchar>
#include <exception>
#endif

namespace alamo::crash {

namespace {

// #338: read wide, as UTF-8, so a %LOCALAPPDATA% or ALAMO_CRASHDUMP_DIR outside the ANSI code page keeps its name.
std::string env_value(const char* name) { return alamo::host_env_utf8(name); }

// UTF-8 with native separators (the folder install() and default_dump_dir() report).
std::string utf8_of(const std::filesystem::path& p) { return alamo::path_to_native_utf8(p); }

#ifdef _WIN32
// limit: guard crash dump directory path buffer (wchar_t)
constexpr size_t kPathMax = 1024;
wchar_t g_dir[kPathMax] = {};
wchar_t g_app[64] = {};
std::string g_dir_utf8;
HANDLE g_request = nullptr;
HANDLE g_done = nullptr;
volatile LONG g_installed = 0;
volatile LONG g_crashing = 0;
EXCEPTION_POINTERS* g_ep = nullptr;
DWORD g_thread = 0;
const char* g_reason = "";
const char* g_message = "";
LPTOP_LEVEL_EXCEPTION_FILTER g_prev_filter = nullptr;
constexpr DWORD kCxxException = 0xE06D7363u;

void write_stderr(const char* s, size_t n) {
    DWORD written = 0;
    const HANDLE h = GetStdHandle(STD_ERROR_HANDLE);
    if (h && h != INVALID_HANDLE_VALUE) WriteFile(h, s, static_cast<DWORD>(n), &written, nullptr);
}

// What the exception being handled says, on one line so that it cannot pass for other lines of the report; "" without one.
// Runs on the crashing thread, never on the dump thread: the C++ runtime may copy the exception to the heap.
struct ExceptionMessage {
    char text[1024] = {};

    ExceptionMessage() {
        const std::exception_ptr& e = *new std::exception_ptr(std::current_exception());
        if (!e) return;
        const auto count = [&](const char* at) {  // TEMPORARY: the uses of the copy (vtable, uses, weaks)
            const void* rep = reinterpret_cast<void* const*>(&e)[1];
            char line[64];
            const int n = std::snprintf(line, sizeof line, "diag: %s uses %ld\n", at, static_cast<const long*>(rep)[2]);
            write_stderr(line, static_cast<size_t>(n));
        };
        count("copied");
        try {
            std::rethrow_exception(e);
        } catch (const std::exception& x) {
            std::snprintf(text, sizeof text, "%s", *x.what() ? x.what() : "no message");
        } catch (...) {
            std::snprintf(text, sizeof text, "not a std::exception");
        }
        count("left the catch");
        for (char* c = text; *c; ++c)
            if (static_cast<unsigned char>(*c) < 0x20 || *c == 0x7F) *c = ' ';
    }
};

const char* code_name(DWORD code) {
    switch (code) {
        case EXCEPTION_ACCESS_VIOLATION: return "access violation";
        case EXCEPTION_STACK_OVERFLOW: return "stack overflow";
        case EXCEPTION_ILLEGAL_INSTRUCTION: return "illegal instruction";
        case EXCEPTION_INT_DIVIDE_BY_ZERO: return "integer divide by zero";
        case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "array bounds exceeded";
        case EXCEPTION_IN_PAGE_ERROR: return "in-page error";
        case EXCEPTION_PRIV_INSTRUCTION: return "privileged instruction";
        case EXCEPTION_BREAKPOINT: return "breakpoint";
        case kCxxException: return "uncaught C++ exception";
        case 0xC0000409u: return "stack buffer overrun / fail fast";
        default: return "exception";
    }
}

// The watchdog hands its snapshot to the existing dump thread. Only that thread enters DbgHelp.
HANDLE g_hang_request = nullptr;
HANDLE g_hang_done = nullptr;
uint64_t g_threshold_ms = 10000;
bool g_watch_debugger = false;
bool g_terminate = false;
std::atomic<const char*> g_screen{"none"};
diagnostics::StallState g_samples[diagnostics::kThreadSlots];
size_t g_stalled = 0;
uint64_t g_now_ms = 0;

size_t describe_hang(char* out, size_t size) {
    const auto& stalled = g_samples[g_stalled];
    int n = std::snprintf(out, size, "stalled: %s for %llu s\nscreen: %s\nheartbeats:\n",
                          diagnostics::thread_name(stalled.last.role), (g_now_ms - stalled.since_ms) / 1000,
                          g_screen.load(std::memory_order_relaxed));
    if (n <= 0 || static_cast<size_t>(n) >= size) return 0;
    size_t len = static_cast<size_t>(n);
    for (const auto& state : g_samples) {
        const auto& beat = state.last;
        if (!beat.id) continue;
        n = std::snprintf(out + len, size - len, "  %lu %s: %s, beat %u, unchanged %llu ms\n",
                          static_cast<unsigned long>(beat.id), diagnostics::thread_name(beat.role),
                          beat.busy ? "busy" : "idle", static_cast<unsigned>(beat.counter), g_now_ms - state.since_ms);
        if (n <= 0 || static_cast<size_t>(n) >= size - len) break;
        len += static_cast<size_t>(n);
    }
    return len;
}

// Keep the process ID suffix for Command Center, including for nonfatal hangs.
void file_stem(wchar_t (&base)[kPathMax], bool hang = false) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    std::swprintf(base, kPathMax, L"%ls\\%ls%ls%04u%02u%02u-%02u%02u%02u_%lu", g_dir, g_app,
                  hang ? L"-hang-" : L"_", t.wYear, t.wMonth, t.wDay, t.wHour,
                  t.wMinute, t.wSecond, static_cast<unsigned long>(GetCurrentProcessId()));
}

// Runs on the dump thread: no heap use of its own (see the file comment).
void write_dump(bool hang) {
    const DWORD thread = hang ? g_samples[g_stalled].last.id : g_thread;
    const char* reason = hang ? "hang" : g_reason;
    const char* message = hang ? "" : g_message;
    auto* ep = hang ? nullptr : g_ep;
    const DWORD pid = GetCurrentProcessId();
    wchar_t base[kPathMax];
    file_stem(base, hang);
    wchar_t dmp[kPathMax], txt[kPathMax];
    std::swprintf(dmp, kPathMax, L"%ls.dmp", base);
    std::swprintf(txt, kPathMax, L"%ls.txt", base);

    // The dump thread has a 256 KiB stack. Only this thread uses the report buffer.
    constexpr size_t header_bytes = 8192 + 128 * diagnostics::kThreadSlots;
    static char text[header_bytes + diagnostics::kSnapshotBytes + 64];
    int n = std::snprintf(text, sizeof text, "reason: %s\n%s%s%sthread: %lu\n", reason, *message ? "message: " : "", message,
                          *message ? "\n" : "", static_cast<unsigned long>(thread));
    if (ep && ep->ExceptionRecord && n > 0 && static_cast<size_t>(n) < sizeof text) {
        const EXCEPTION_RECORD& r = *ep->ExceptionRecord;
        const void* addr = r.ExceptionAddress;
        wchar_t mod_path[MAX_PATH] = L"?";
        HMODULE mod = nullptr;
        unsigned long long offset = 0;
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               static_cast<LPCWSTR>(addr), &mod) && mod) {
            GetModuleFileNameW(mod, mod_path, MAX_PATH);
            offset = reinterpret_cast<unsigned long long>(addr) - reinterpret_cast<unsigned long long>(mod);
        }
        const wchar_t* mod_name = std::wcsrchr(mod_path, L'\\');
        mod_name = mod_name ? mod_name + 1 : mod_path;
        // #2642: %ls goes through the C locale, which has no characters outside ASCII, and would lose the whole text.
        char mod_utf8[4 * MAX_PATH] = "?";
        WideCharToMultiByte(CP_UTF8, 0, mod_name, -1, mod_utf8, sizeof mod_utf8, nullptr, nullptr);
        n += std::snprintf(text + n, sizeof text - static_cast<size_t>(n),
                           "exception: 0x%08lX (%s)\naddress: %p (%s+0x%llX)\n", static_cast<unsigned long>(r.ExceptionCode),
                           code_name(r.ExceptionCode), addr, mod_utf8, offset);
        if (r.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r.NumberParameters >= 2 && n > 0 &&
            static_cast<size_t>(n) < sizeof text)
            n += std::snprintf(text + n, sizeof text - static_cast<size_t>(n), "access: %s 0x%llX\n",
                               r.ExceptionInformation[0] == 0 ? "read" : (r.ExceptionInformation[0] == 1 ? "write" : "execute"),
                               static_cast<unsigned long long>(r.ExceptionInformation[1]));
    }
    // PE timestamp and image size identify a Windows binary in the symbol store.
    const auto* image = reinterpret_cast<const unsigned char*>(GetModuleHandleW(nullptr));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image);
    const auto* pe = reinterpret_cast<const IMAGE_NT_HEADERS*>(image + dos->e_lfanew);
    char path[4 * kPathMax]{};
    WideCharToMultiByte(CP_UTF8, 0, dmp, -1, path, sizeof path, nullptr, nullptr);
    size_t len = n > 0 && static_cast<size_t>(n) < header_bytes ? static_cast<size_t>(n) : 0;
    n = std::snprintf(text + len, header_bytes - len, "build: %08lX-%lX\ndump: %s\n",
                      pe->FileHeader.TimeDateStamp, pe->OptionalHeader.SizeOfImage, path);
    if (n > 0 && static_cast<size_t>(n) < header_bytes - len) len += static_cast<size_t>(n);
    if (hang) len += describe_hang(text + len, header_bytes - len);
    len += diagnostics::copy_snapshot(std::span(text).subspan(len).first<diagnostics::kSnapshotBytes>());
    text[len] = '\0';
    MINIDUMP_USER_STREAM stream{CommentStreamA, static_cast<ULONG>(len + 1), text};
    MINIDUMP_USER_STREAM_INFORMATION streams{1, &stream};
    bool dumped = false;
    unique_handle f(CreateFileW(dmp, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (f) {
        MINIDUMP_EXCEPTION_INFORMATION mei{};
        mei.ThreadId = thread;
        mei.ExceptionPointers = ep;
        mei.ClientPointers = FALSE;
        const auto type = static_cast<MINIDUMP_TYPE>(MiniDumpWithThreadInfo | MiniDumpWithIndirectlyReferencedMemory |
                                                     MiniDumpWithUnloadedModules);
        dumped = MiniDumpWriteDump(GetCurrentProcess(), pid, f.get(), type, ep ? &mei : nullptr, &streams, nullptr) != FALSE;
        f.reset();
    }

    if (!dumped) {
        constexpr std::string_view failure = "dump: (FAILED)\n";
        std::memcpy(text + len, failure.data(), failure.size());
        len += failure.size();
    }
    unique_handle tf(CreateFileW(txt, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (tf) {
        DWORD written = 0;
        WriteFile(tf.get(), text, static_cast<DWORD>(len), &written, nullptr);
    }
    if (hang) return;  // a full stderr pipe may be the reason the game stopped
    static char line[4 * kPathMax + sizeof(ExceptionMessage) + 128];
    if (!dumped) WideCharToMultiByte(CP_UTF8, 0, txt, -1, path, sizeof path, nullptr, nullptr);
    const int m = std::snprintf(line, sizeof line, "crash: %s%s%s; %s %s\n", reason, *message ? ": " : "", message,
                                dumped ? "dump written to" : "dump FAILED,", path);
    if (m > 0) write_stderr(line, static_cast<size_t>(m) < sizeof line ? static_cast<size_t>(m) : sizeof line - 1);
}

DWORD WINAPI dump_thread(LPVOID) {
    SetThreadDescription(GetCurrentThread(), L"Crash dump");
    const HANDLE requests[] = {g_request, g_hang_request};
    while (WaitForMultipleObjects(2, requests, FALSE, INFINITE) == WAIT_OBJECT_0 + 1) {
        write_dump(true);
        SetEvent(g_hang_done);
    }
    write_dump(false);
    log::drain_on_crash();
    SetEvent(g_done);
    return 0;
}

// The first crashing thread gets the dump; a second one (or a crash inside the dump) just waits for it.
void request_dump(EXCEPTION_POINTERS* ep, const char* reason, const char* message = "") {
    if (InterlockedExchange(&g_crashing, 1) != 0) {
        WaitForSingleObject(g_done, 60000);
        return;
    }
    g_ep = ep;
    g_thread = GetCurrentThreadId();
    g_reason = reason;
    g_message = message;
    SetEvent(g_request);
    WaitForSingleObject(g_done, 120000);
}

LONG WINAPI unhandled_filter(EXCEPTION_POINTERS* ep) {
    // An uncaught C++ exception goes to the CRT's filter, which calls std::terminate; the terminate / abort handler then
    // writes the exception's message and the dump, with the throwing frames still on the stack.
    if (g_prev_filter && ep && ep->ExceptionRecord && ep->ExceptionRecord->ExceptionCode == kCxxException) return g_prev_filter(ep);
    request_dump(ep, "unhandled exception");
    return EXCEPTION_EXECUTE_HANDLER;  // the process ends with the exception code
}

[[noreturn]] void kill_process(uint32_t code) {
    TerminateProcess(GetCurrentProcess(), code);
    for (;;) Sleep(INFINITE);
}

DWORD WINAPI watchdog(LPVOID) {
    SetThreadDescription(GetCurrentThread(), L"Hang watchdog");
    while (WaitForSingleObject(g_request, 750) == WAIT_TIMEOUT) {
        g_now_ms = GetTickCount64();
        const uint64_t threshold = !g_watch_debugger && IsDebuggerPresent() ? 0 : g_threshold_ms;
        bool stalled = false;
        for (size_t i = 0; i < diagnostics::kThreadSlots; ++i) {
            if (g_samples[i].observe(diagnostics::heartbeat(i), g_now_ms, threshold)) {
                if (!stalled || g_samples[i].since_ms < g_samples[g_stalled].since_ms) g_stalled = i;
                stalled = true;
            }
        }
        if (!stalled) continue;
        SetEvent(g_hang_request);
        const HANDLE done[] = {g_request, g_hang_done};
        if (WaitForMultipleObjects(2, done, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) break;
        if (g_terminate) kill_process(3);
    }
    return 0;
}

void on_terminate() {
    request_dump(nullptr, "std::terminate", ExceptionMessage().text);
    kill_process(3);
}

// Also for an exception on a thread other than the one that called install(): std::set_terminate covers one thread.
void on_abort(int) {
    std::signal(SIGABRT, on_abort);  // raise() removed it, and another thread's abort() would end the process during the dump
    request_dump(nullptr, "abort", ExceptionMessage().text);
    kill_process(3);
}

// The abort handler when dumps are off. abort() then ends the process as it would without a handler.
void on_abort_without_dumps(int) {
    std::signal(SIGABRT, on_abort_without_dumps);
    const ExceptionMessage message;
    char line[sizeof message.text + 16];
    const int n = std::snprintf(line, sizeof line, "crash: abort: %s\n", message.text);
    if (*message.text && n > 0) write_stderr(line, static_cast<size_t>(n));
}

void on_invalid_parameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned int, uintptr_t) {
    request_dump(nullptr, "CRT invalid parameter");
    kill_process(3);
}

void on_purecall() {
    request_dump(nullptr, "pure virtual call");
    kill_process(3);
}

// ---- crash_now helpers -------------------------------------------------------------------------------------------------
volatile bool g_keep_recursing = true;

int recurse(int depth) {
    volatile char pad[4096];
    pad[0] = static_cast<char>(depth);
    if (g_keep_recursing) return recurse(depth + 1) + pad[0];
    return pad[0];
}

__declspec(noinline) void null_write() {  // a frame of its own: alamo_crash_symbols looks for the name
    int* volatile p = nullptr;
    // #21: the deliberate access violation this crash kind exists to raise.
    *p = 1;
}

struct PureBase {
    PureBase() { call(); }
    virtual ~PureBase() = default;
    void call() { f(); }
    virtual void f() = 0;
};
struct PureDerived final : PureBase {
    void f() override {}
};

[[noreturn]] void throw_uncaught() { throw std::runtime_error("alamo crash test: uncaught exception"); }
#endif

}  // namespace

std::string default_dump_dir() {
    const std::string la = env_value("LOCALAPPDATA");
    if (la.empty()) return {};
    return utf8_of(alamo::path_from_host_string(la) / "alamo" / "crashes");
}

#ifdef _WIN32
static std::string install_handlers(const Options& options) {
    if (env_value("ALAMO_CRASHDUMP") == "0") return {};
    std::string dir = env_value("ALAMO_CRASHDUMP_DIR");
    if (dir.empty()) dir = options.dump_dir.empty() ? default_dump_dir() : options.dump_dir;
    if (dir.empty()) return {};
    std::error_code ec;
    const std::filesystem::path p = std::filesystem::absolute(alamo::path_from_host_string(dir), ec);
    if (ec) return {};
    std::filesystem::create_directories(p, ec);
    if (!std::filesystem::is_directory(p, ec)) return {};
    const std::wstring wdir = p.wstring();
    const std::wstring wapp = alamo::host_wide(options.app_name.empty() ? std::string("alamo") : options.app_name);
    if (wdir.size() + wapp.size() + 48 >= kPathMax || wapp.size() >= std::size(g_app)) return {};
    std::wcsncpy(g_dir, wdir.c_str(), kPathMax - 1);
    std::wcsncpy(g_app, wapp.c_str(), std::size(g_app) - 1);

    unique_handle request(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    unique_handle done(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    unique_handle hang_request(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    unique_handle hang_done(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    if (!request || !done || !hang_request || !hang_done) return {};
    g_request = request.get();
    g_done = done.get();
    g_hang_request = hang_request.get();
    g_hang_done = hang_done.get();
    unique_handle th(CreateThread(nullptr, 256 * 1024, dump_thread, nullptr, 0, nullptr));
    if (!th) return {};
    // The handler remains active through static destruction.
    request.release();
    done.release();
    hang_request.release();
    hang_done.release();

    // Room for the filter to run on a thread whose stack just overflowed (this thread: the main thread).
    ULONG guarantee = 64 * 1024;
    SetThreadStackGuarantee(&guarantee);
    g_prev_filter = SetUnhandledExceptionFilter(unhandled_filter);
    std::set_terminate(on_terminate);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);  // no message box / Windows Error Reporting on abort()
    std::signal(SIGABRT, on_abort);
    _set_invalid_parameter_handler(on_invalid_parameter);
    _set_purecall_handler(on_purecall);
    const std::string seconds = env_value("ALAMO_HANG_SECONDS");
    unsigned value{};
    const auto parsed = std::from_chars(seconds.data(), seconds.data() + seconds.size(), value);
    if (parsed.ec == std::errc{} && parsed.ptr == seconds.data() + seconds.size()) g_threshold_ms = 1000ull * value;
    g_watch_debugger = env_value("ALAMO_HANG_DEBUGGER") == "1";
    g_terminate = env_value("ALAMO_HANG_ACTION") == "terminate";
    if (g_threshold_ms) {
        if (HANDLE watch = CreateThread(nullptr, 0, watchdog, nullptr, 0, nullptr)) CloseHandle(watch);
    }
    return utf8_of(p);
}
#endif

std::string install(const Options& options) {
#ifdef _WIN32
    if (InterlockedExchange(&g_installed, 1) != 0) return g_dir_utf8;
    g_dir_utf8 = install_handlers(options);
    if (g_dir_utf8.empty()) std::signal(SIGABRT, on_abort_without_dumps);
    return g_dir_utf8;
#else
    (void)options;
    return {};
#endif
}

std::string write_report(std::string_view suffix, std::string_view bytes) {
#ifdef _WIN32
    if (g_dir_utf8.empty()) return {};
    wchar_t base[kPathMax];
    file_stem(base);
    std::filesystem::path path(base);
    path += alamo::path_from_utf8(suffix);
    std::ofstream out(path, std::ios::binary);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.close();
    return out ? utf8_of(path) : std::string();
#else
    (void)suffix;
    (void)bytes;
    return {};
#endif
}

void end_process(uint32_t code) {
    log::drain_on_crash();
    std::fflush(nullptr);
#ifdef _WIN32
    kill_process(code);
#else
    std::_Exit(static_cast<int>(code));
#endif
}

void set_screen(const char* name) noexcept {
    g_screen.store(name, std::memory_order_relaxed);
}

bool crash_now(std::string_view kind) {
#ifdef _WIN32
    if (kind == "hang") {
        diagnostics::WatchThread test(diagnostics::ThreadRole::Test);
        diagnostics::Work busy;
        WaitForSingleObject(GetCurrentThread(), INFINITE);
    }
    else if (kind == "access") null_write();
    else if (kind == "thread") std::thread([] { null_write(); }).join();
    else if (kind == "abort") std::abort();
    else if (kind == "terminate") std::terminate();
    else if (kind == "throw") throw_uncaught();
    else if (kind == "stack") return recurse(0) != 0;
    else if (kind == "purecall") {
        PureDerived d;
        d.f();
    }
    else return false;
    return true;
#else
    (void)kind;
    return false;
#endif
}

void crash_if_requested() {
    const std::string kind = env_value("ALAMO_CRASH_TEST");
    if (!kind.empty()) crash_now(kind);
}

}  // namespace alamo::crash
