#pragma once
// [port] Crash minidumps for the port's executables (alamo_game, alamo_headless). Not game behaviour: a crash in a playtest
// becomes a .dmp an agent can open in WinDbg (toolchain\re) instead of a description. legacy docs/BUILD.md, "Crash dumps".
//
// install() sets the process's unhandled-exception filter plus the CRT's terminate / abort / invalid-parameter / pure-call
// handlers. On a crash the failing thread hands its exception record to a dump thread created at install time (Microsoft's
// advice for MiniDumpWriteDump when no separate process is available) and waits; the dump thread writes
//   <dir>\<app>_<YYYYMMDD-HHMMSS>_<pid>.dmp   (MiniDumpWithThreadInfo | IndirectlyReferencedMemory | UnloadedModules)
//   <dir>\<app>_<YYYYMMDD-HHMMSS>_<pid>.txt   (reason, message, exception code, faulting module + offset, thread id)
// The .txt is also a CommentStreamA in the dump. It includes the build, published session context and log tail.
// An uncaught C++ exception is passed on to the CRT's filter (std::terminate, so a terminate handler set after install() still
// runs) and dumped from the terminate / abort handler, with its what() as the message.
// The dump thread prints one "crash: ..." line to stderr; the process then exits with the exception code (3 for abort / terminate).
// With dumps off, an uncaught C++ exception still prints such a line, and the exit code is the one abort() gives.
// Reads no sim state and changes nothing the simulation computes. Windows only; elsewhere install() returns "" and does nothing
// (the C++ runtimes there name an uncaught exception themselves).
#include <cstdint>
#include <string>
#include <string_view>

namespace alamo::crash {

struct Options {
    std::string app_name = "alamo";  // file name prefix
    std::string dump_dir;            // empty: default_dump_dir(); UTF-8 (an ANSI string is still read, core path_from_host_string)
};

// Installs the handlers once per process (later calls return the first folder). Returns the dump folder, or "" when dumps are
// off: ALAMO_CRASHDUMP=0, no folder could be made, or not Windows. ALAMO_CRASHDUMP_DIR overrides the folder.
std::string install(const Options& options);

// %LOCALAPPDATA%\alamo\crashes as UTF-8, read wide (#338: a folder outside the ANSI code page keeps its name); "" when
// LOCALAPPDATA is unset.
std::string default_dump_dir();

// A report of a failure that is not a crash, beside the minidumps: <dir>\<app>_<YYYYMMDD-HHMMSS>_<pid><suffix> with `bytes` in it.
// Returns its path (UTF-8), or "" when install() returned no folder or the file could not be written.
std::string write_report(std::string_view suffix, std::string_view bytes);

// Ends the process at once with `code`, past every destructor and DLL detach (which could hang or crash in a driver that
// lost its device and replace the code). Flushes the C streams first.
[[noreturn]] void end_process(uint32_t code);

// The screen name must have static lifetime. Read without locks by the hang reporter.
void set_screen(const char* name) noexcept;

// Test hook: crash now in the named way. Kinds: access (null write), thread (null write on another thread), abort, terminate,
// throw (an uncaught exception), stack (stack overflow), purecall, hang (wait forever). Unknown kinds return false.
bool crash_now(std::string_view kind);

// Calls crash_now(ALAMO_CRASH_TEST) when that variable is set (for checking a build's dumps by hand).
void crash_if_requested();

}  // namespace alamo::crash
