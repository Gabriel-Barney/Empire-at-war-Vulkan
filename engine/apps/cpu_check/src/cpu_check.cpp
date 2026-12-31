// The unsupported-CPU check of every shipped program (docs/DECISIONS.md "Minimum CPU"). It runs from the C runtime's C
// initialisers, before any C++ static initialiser: those may already hold instructions this CPU does not have. So this
// file is built for the x64 baseline whatever the engine is built for, and uses only Win32 calls and stack buffers.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <intrin.h>

#include "alamo/cpu_check/exit_code.hpp"

namespace {

struct Feature {
    const char* name;
    int leaf, reg, bit;  // CPUID leaf; 1 = EBX, 2 = ECX
};
constexpr int kExtended = static_cast<int>(0x80000001u);
// What the compiler may use for an AVX2 target, not only AVX2 itself.
constexpr Feature kFeatures[] = {
    {"AVX2", 7, 1, 5},    {"FMA", 1, 2, 12},   {"BMI1", 7, 1, 3},          {"BMI2", 7, 1, 8},
    {"MOVBE", 1, 2, 22},  {"F16C", 1, 2, 29},  {"LZCNT", kExtended, 2, 5},
};

struct Text {
    char buf[512] = {};
    DWORD size = 0;
    void add(const char* s) {
        while (*s && size + 1 < sizeof buf) buf[size++] = *s++;
    }
};

bool cpu_has(const Feature& f) {
    int r[4] = {};
    __cpuid(r, f.leaf < 0 ? static_cast<int>(0x80000000u) : 0);
    if (static_cast<unsigned>(r[0]) < static_cast<unsigned>(f.leaf)) return false;
    __cpuidex(r, f.leaf, 0);
    return (r[f.reg] >> f.bit & 1) != 0;
}

// Windows saves the wider registers of a thread: OSXSAVE, then the XMM and YMM bits of XCR0.
bool windows_saves_ymm() {
    int r[4] = {};
    __cpuid(r, 1);
    return (r[2] >> 27 & 1) != 0 && (_xgetbv(0) & 6) == 6;
}

// Somebody reads this program's output (the Command Center, Play's log, a test): no message box that nobody would close.
[[maybe_unused]] bool output_is_captured(HANDLE err) {
    const DWORD type = err && err != INVALID_HANDLE_VALUE ? GetFileType(err) : FILE_TYPE_UNKNOWN;
    return type == FILE_TYPE_PIPE || type == FILE_TYPE_DISK;
}

// ALAMO_CPU_CHECK_TEST=cpu|windows makes the check fail as on a CPU without the features, or a Windows without support.
char test_override() {
    char value[16] = {};
    const DWORD n = GetEnvironmentVariableA("ALAMO_CPU_CHECK_TEST", value, sizeof value);
    return n > 0 && n < sizeof value ? value[0] : '\0';
}

int __cdecl check_cpu() {
    const char test = test_override();
    if (!ALAMO_REQUIRE_AVX2 && !test) return 0;
    Text text;
    for (const Feature& f : kFeatures) {
        if (test != 'c' && cpu_has(f)) continue;
        text.add(text.size ? ", " : "This program cannot run on this computer: the processor does not support ");
        text.add(f.name);
    }
    if (!text.size) {
        if (test != 'w' && windows_saves_ymm()) return 0;
        text.add("This program cannot run on this computer: this Windows version or virtual machine does not enable the "
                 "processor's AVX registers");
    }
    text.add(". It needs a processor with AVX2 (Intel Core from 2013, AMD Ryzen or newer) and Windows 10 or newer.\n");

    const HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
    DWORD written = 0;
    if (err && err != INVALID_HANDLE_VALUE) WriteFile(err, text.buf, text.size, &written, nullptr);
    if constexpr (ALAMO_CPU_CHECK_WINDOW != 0) {
        // Windows plays its error sound for the icon, so a test's box has none.
        const UINT icon = test ? 0 : MB_ICONERROR;
        if (!output_is_captured(err)) MessageBoxA(nullptr, text.buf, "Alamo", MB_OK | icon | MB_SETFOREGROUND | MB_TOPMOST);
    }
    ExitProcess(alamo::cpu_check::kUnsupportedCpuExitCode);
}

}  // namespace

// The C initialiser table runs from .CRT$XIA to .CRT$XIZ, all of it before the C++ one (.CRT$XC*).
// engine/apps/cpu_check/CMakeLists.txt passes /INCLUDE for this name, so the linker neither skips nor drops it.
#pragma section(".CRT$XIB", long, read)
extern "C" __declspec(allocate(".CRT$XIB")) int(__cdecl* const alamo_cpu_check_entry)() = check_cpu;
