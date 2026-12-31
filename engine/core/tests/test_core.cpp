// alamo_core unit tests (no framework; returns non-zero on failure).
#include <atomic>
#include <barrier>
#include <cctype>
#include <thread>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <vector>
#include <filesystem>
#include <fstream>
#include <new>
#include <random>
#include <set>
#include <span>
#include <string>
#include <type_traits>
#include <utility>

#include "alamo/core/bytes.hpp"
#include "alamo/core/type_remap.hpp"
#include "alamo/core/file_provider.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/core/host_handle.hpp"
#include "alamo/core/instance_id.hpp"
#include "alamo/core/log.hpp"
#include "alamo/core/galaxy.hpp"
#include "alamo/core/hash.hpp"
#include "alamo/core/heartbeat.hpp"
#include "alamo/core/parallel.hpp"
#include "alamo/test/runner.hpp"
#include "alamo/test/support.hpp"
#include "alamo/core/x86_int.hpp"
#include "alamo/core/frames.hpp"
#include "alamo/core/utf8.hpp"
#include "alamo/core/run_coverage.hpp"
#include "alamo/core/visual_log.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>

using ::alamo::test::g_fail;

// Turns the empty directory `link` into a junction (IO_REPARSE_TAG_MOUNT_POINT) to `target` with
// FSCTL_SET_REPARSE_POINT. Junctions need no privilege (unlike symlinks).
static bool make_junction(const std::filesystem::path& link, const std::filesystem::path& target) {
    HANDLE h = CreateFileW(link.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    const std::wstring print = std::filesystem::absolute(target).native();
    const std::wstring subst = L"\\??\\" + print;
    // REPARSE_DATA_BUFFER (MountPointReparseBuffer): tag, length, reserved, 4 offsets/lengths, names.
    std::vector<unsigned char> buf(16 + (subst.size() + print.size() + 2) * sizeof(wchar_t), 0);
    auto put16 = [&](size_t off, size_t v) {
        buf[off] = static_cast<unsigned char>(v & 0xFF);
        buf[off + 1] = static_cast<unsigned char>((v >> 8) & 0xFF);
    };
    const DWORD tag = 0xA0000003u;  // IO_REPARSE_TAG_MOUNT_POINT
    std::memcpy(buf.data(), &tag, 4);
    put16(4, buf.size() - 8);                                      // ReparseDataLength
    put16(8, 0);                                                   // SubstituteNameOffset
    put16(10, subst.size() * sizeof(wchar_t));                     // SubstituteNameLength
    put16(12, (subst.size() + 1) * sizeof(wchar_t));               // PrintNameOffset
    put16(14, print.size() * sizeof(wchar_t));                     // PrintNameLength
    std::memcpy(buf.data() + 16, subst.c_str(), subst.size() * sizeof(wchar_t));
    std::memcpy(buf.data() + 16 + (subst.size() + 1) * sizeof(wchar_t), print.c_str(), print.size() * sizeof(wchar_t));
    DWORD ret = 0;
    const BOOL ok = DeviceIoControl(h, FSCTL_SET_REPARSE_POINT, buf.data(), static_cast<DWORD>(buf.size()), nullptr, 0,
                                    &ret, nullptr);
    CloseHandle(h);
    return ok != FALSE;
}

static_assert(!std::is_copy_constructible_v<alamo::unique_handle> && !std::is_copy_assignable_v<alamo::unique_handle>);

// #2076: GetHandleInformation fails once a handle is closed (nothing else here opens one that could reuse its value).
static void test_unique_handle() {
    const auto open_event = [] { return CreateEventW(nullptr, TRUE, FALSE, nullptr); };
    const auto is_open = [](HANDLE h) {
        DWORD flags = 0;
        return GetHandleInformation(h, &flags) != FALSE;
    };
    HANDLE raw = open_event();
    CHECK(raw && is_open(raw));
    {
        const alamo::unique_handle h(raw);
        CHECK(h && h.get() == raw);
    }
    CHECK(!is_open(raw));  // closed on scope exit

    // Closed while an exception unwinds, the leak the class exists for.
    raw = open_event();
    try {
        const alamo::unique_handle h(raw);
        throw std::bad_alloc();
    } catch (const std::bad_alloc&) {
    }
    CHECK(!is_open(raw));

    // A move leaves the source empty and does not close; a move over a live handle closes that one.
    raw = open_event();
    alamo::unique_handle a(raw);
    alamo::unique_handle b(std::move(a));
    CHECK(!a && a.get() == nullptr && b.get() == raw && is_open(raw));
    HANDLE other = open_event();
    alamo::unique_handle c(other);
    c = std::move(b);
    CHECK(!b && c.get() == raw && is_open(raw) && !is_open(other));

    // release() gives the handle up; reset() closes.
    CHECK(c.release() == raw && !c && is_open(raw));
    c.reset(raw);
    c.reset();
    CHECK(!c && !is_open(raw));

    // Both of Win32's failure values are empty.
    CHECK(!alamo::unique_handle() && !alamo::unique_handle(nullptr) && !alamo::unique_handle(INVALID_HANDLE_VALUE));
    CHECK(alamo::unique_handle(INVALID_HANDLE_VALUE).get() == nullptr);
    c.reset(INVALID_HANDLE_VALUE);
    CHECK(!c);
}

// remove_all_long safety on Windows: junctions are not followed, read-only entries go, a locked file
// is a bounded failure, and inputs Win32 would widen ("x.", "C:x", roots) are refused.
static void test_remove_all_long_safety(const std::filesystem::path& tmp) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path tree = tmp / "tree";
    const fs::path outside = tmp / "outside";  // the junction target: not under `tree`
    fs::create_directories(tree / "ro_dir", ec);
    fs::create_directories(outside / "inner", ec);
    { std::ofstream(outside / "keep.txt") << "keep"; }
    { std::ofstream(outside / "inner" / "keep2.txt") << "keep"; }
    { std::ofstream(tree / "ro_dir" / "ro.txt") << "ro"; }
    SetFileAttributesW((tree / "ro_dir" / "ro.txt").c_str(), FILE_ATTRIBUTE_READONLY);
    SetFileAttributesW((tree / "ro_dir").c_str(), FILE_ATTRIBUTE_READONLY);
    fs::create_directory(tree / "junction", ec);
    const bool junction = make_junction(tree / "junction", outside);
    if (junction) {
        CHECK(fs::exists(tree / "junction" / "keep.txt", ec));  // the junction resolves
    } else {
        std::printf("  (junction test skipped: FSCTL_SET_REPARSE_POINT failed, error %lu)\n", GetLastError());
    }
    const std::uintmax_t removed = alamo::remove_all_long(tree, ec);
    CHECK(!ec && removed == 4);  // tree, ro_dir, ro.txt, junction (the link itself)
    CHECK(!fs::exists(tree, ec));
    CHECK(fs::exists(outside / "keep.txt", ec) && fs::exists(outside / "inner" / "keep2.txt", ec));
    // A junction passed as the top-level path is removed as a link too.
    fs::create_directory(tmp / "top_junction", ec);
    if (make_junction(tmp / "top_junction", outside)) {
        CHECK(alamo::remove_all_long(tmp / "top_junction", ec) == 1 && !ec);
        CHECK(!fs::exists(tmp / "top_junction", ec) && fs::exists(outside / "keep.txt", ec));
    }

    // Locked file (no FILE_SHARE_DELETE): a bounded failure, not a hang; the tree stays consistent.
    const fs::path locked_dir = tmp / "locked";
    fs::create_directories(locked_dir, ec);
    HANDLE h = CreateFileW((locked_dir / "busy.bin").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(h != INVALID_HANDLE_VALUE);
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(alamo::remove_all_long(locked_dir, ec) == static_cast<std::uintmax_t>(-1) && ec);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    CHECK(ms < 5000);
    std::printf("  locked file: remove_all_long failed after %lld ms (%s)\n", static_cast<long long>(ms),
                ec.message().c_str());
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    CHECK(alamo::remove_all_long(locked_dir, ec) == 2 && !ec);  // released: now it goes

    // Refused inputs (each would otherwise widen to something else; all targets here are harmless).
    fs::create_directories(tmp / "victim", ec);
    CHECK(alamo::remove_all_long(tmp / "victim.", ec) == static_cast<std::uintmax_t>(-1) && ec);
    CHECK(alamo::remove_all_long(tmp / "victim ", ec) == static_cast<std::uintmax_t>(-1) && ec);
    CHECK(alamo::remove_all_long(tmp / "victim" / ".", ec) == static_cast<std::uintmax_t>(-1) && ec);
    CHECK(alamo::remove_all_long(tmp / "victim" / "x" / "..", ec) == static_cast<std::uintmax_t>(-1) && ec);
    CHECK(fs::exists(tmp / "victim", ec));
    {   // drive-relative "X:name": resolved against the drive's current directory
        const fs::path cwd = fs::current_path(ec);
        const std::wstring name = L"alamo_core_driverel_" + std::to_wstring(GetCurrentProcessId());
        fs::create_directory(cwd / name, ec);
        CHECK(alamo::remove_all_long(fs::path(cwd.root_name().native() + name), ec) == static_cast<std::uintmax_t>(-1) && ec);
        CHECK(fs::exists(cwd / name, ec));
        fs::remove(cwd / name, ec);
    }
    {   // a volume root (on an unused drive letter, so a broken guard could not delete anything)
        const DWORD drives = GetLogicalDrives();
        for (int i = 25; i >= 3; --i)
            if (!(drives & (1u << i))) {
                const std::wstring root = std::wstring(1, static_cast<wchar_t>(L'A' + i)) + L":\\";
                CHECK(alamo::remove_all_long(fs::path(root), ec) == static_cast<std::uintmax_t>(-1) && ec);
                CHECK(alamo::remove_all_long(fs::path(L"\\\\?\\" + root), ec) == static_cast<std::uintmax_t>(-1) && ec);
                break;
            }
    }
    CHECK(alamo::remove_all_long(fs::path(L"\\\\.\\pipe\\x"), ec) == static_cast<std::uintmax_t>(-1) && ec);
    CHECK(alamo::remove_all_long(tmp / "victim", ec) == 1 && !ec);
    CHECK(alamo::remove_all_long(outside, ec) == 4 && !ec);  // outside, inner, keep.txt, keep2.txt
}

// mcx8 t11 (docs/MODS.md "Determinism with mods"): the x86 conversion / decrement results, identical on MSVC and clang.
// volatile inputs keep the checks at run time (the compiler cannot fold an out-of-range cast it might treat as UB).
// #144 (core/type_remap.hpp): no scope reads an index as itself; a scope maps it by the saved list, keeps "none" (u32
// 0xFFFFFFFF, i32 -1), fails the reader on a gone type or an index past the saved list, and nests.
static void test_type_remap() {
    using namespace alamo;
    const std::vector<std::string> saved{"A", "B", "C"}, now{"C", "X", "A"};
    const std::vector<uint32_t> map = build_type_remap(saved, now);
    CHECK(map.size() == 3 && map[0] == 2 && map[1] == kRemapGone && map[2] == 0);
    ByteWriter w;
    w.u32(0).u32(2).u32(kTypeIndexNone).i32(-1).u32(1);
    const std::vector<uint8_t> b = w.bytes();
    {
        ByteReader r(b);
        CHECK(read_type_index(r) == 0 && read_type_index(r) == 2 && read_type_index(r) == kTypeIndexNone &&
              read_type_index_i32(r) == -1 && read_type_index(r) == 1 && r.ok());
    }
    {
        const TypeRemapScope scope(map);
        ByteReader r(b);
        CHECK(read_type_index(r) == 2 && read_type_index(r) == 0 && read_type_index(r) == kTypeIndexNone &&
              read_type_index_i32(r) == -1 && r.ok());
        CHECK(read_type_index(r) == kRemapGone && !r.ok());  // B is gone
        const std::vector<uint32_t> inner{1};
        {
            const TypeRemapScope nested(inner);
            CHECK(remap_type_index(0) == 1 && remap_type_index(1) == kRemapGone);  // past the saved list
        }
        CHECK(remap_type_index(0) == 2);
    }
    CHECK(active_type_remap() == nullptr && remap_type_index(1) == 1);
}

static void test_x86_int() {
    static_assert(alamo::trunc_i32(2.9f) == 2 && alamo::trunc_i32(-2.9f) == -2);
    static_assert(alamo::trunc_i32(99999999999.0f) == INT32_MIN && alamo::dec_wrap(INT32_MIN) == INT32_MAX);
    volatile float big = 99999999999.0f, neg = -3.0e10f, edge = 2147483648.0f, low = -2147483648.0f, zero = 0.0f;
    const float q = zero;
    volatile float nanv = q / q;
    CHECK(alamo::trunc_i32(big * 30.0f) == INT32_MIN);  // Age of Legends' Defense_Duration_In_Secs x FPS
    CHECK(alamo::trunc_i32(neg) == INT32_MIN);
    CHECK(alamo::trunc_i32(edge) == INT32_MIN);          // 2^31 is out of range
    CHECK(alamo::trunc_i32(low) == INT32_MIN);           // -2^31 is in range
    CHECK(alamo::trunc_i32(nanv) == INT32_MIN);
    CHECK(alamo::trunc_i32(2147483520.0f) == 2147483520);  // the largest float below 2^31
    volatile double bigd = 1.0e12;
    CHECK(alamo::trunc_i32(bigd) == INT32_MIN && alamo::trunc_i32(-7.9) == -7);
    volatile int32_t m = INT32_MIN;
    CHECK(alamo::dec_wrap(m) == INT32_MAX && alamo::dec_wrap(0) == -1);
    CHECK(alamo::add_wrap(INT32_MAX, 1) == INT32_MIN);
}

// data-driven seconds -> frames, one function per rounding form, with the x86 range behaviour on both compilers
// (negative, NaN, 2^32 and in-range values; float and double). In range each is the plain cast of its rounding.
static void test_frames() {
    using alamo::frames_ceil;
    using alamo::frames_round;
    using alamo::frames_trunc;
    static_assert(frames_trunc(30.0f * 2.5f) == 75 && frames_trunc(30.0 * 0.1) == 3);
    volatile float zero = 0.0f, secs = 0.25f, big = 99999999999.0f, two32 = 4294967296.0f, neg = -2.5f, negbig = -3.0e10f;
    const float q = zero;
    volatile float nanv = q / q;
    // In range: the plain truncation / rounding / ceiling (0.25 s = 7.5 frames).
    CHECK(frames_trunc(30.0f * secs) == 7 && frames_round(30.0f * secs) == 8 && frames_ceil(30.0f * secs) == 8);
    CHECK(frames_trunc(30.0f * secs + 0.5f) == 8);  // the original's (int)(x + 0.5)
    CHECK(frames_trunc(30.0f * 2.0f) == 60 && frames_round(60.0f) == 60 && frames_ceil(60.0f) == 60);
    CHECK(frames_trunc(zero) == 0 && frames_round(zero) == 0 && frames_ceil(zero) == 0);
    // Negative: toward zero / half away from zero / up, still in range.
    CHECK(frames_trunc(neg) == -2 && frames_round(neg) == -3 && frames_ceil(neg) == -2);
    CHECK(static_cast<uint32_t>(frames_trunc(neg)) == 0xfffffffeu);  // what an unsigned frame field holds
    // NaN, 2^32, a huge mod value and a huge negative one: integer indefinite (INT32_MIN) for every form.
    for (const float v : {static_cast<float>(nanv), static_cast<float>(two32), big * 30.0f, static_cast<float>(negbig)}) {
        CHECK(frames_trunc(v) == INT32_MIN);
        CHECK(frames_round(v) == INT32_MIN);
        CHECK(frames_ceil(v) == INT32_MIN);
    }
    CHECK(frames_round(2147483520.0f) == 2147483520 && frames_ceil(2147483520.0f) == 2147483520);
    volatile double dsecs = 0.1, dbig = 1.0e12, dtwo32 = 4294967296.0, dneg = -0.5;
    const double dq = static_cast<double>(zero);
    volatile double dnan = dq / dq;
    CHECK(frames_trunc(30.0 * dsecs) == 3 && frames_round(30.0 * 1.25) == 38 && frames_ceil(30.0 * dsecs) == 3);  // 30 x 0.1 is 3.0 in double
    CHECK(frames_trunc(30.0 * 0.11) == 3 && frames_ceil(30.0 * 0.11) == 4);
    CHECK(frames_round(dneg) == -1 && frames_ceil(dneg) == 0 && frames_trunc(dneg) == 0);
    for (const double v : {static_cast<double>(dnan), static_cast<double>(dtwo32), static_cast<double>(dbig), -static_cast<double>(dbig)}) {
        CHECK(frames_trunc(v) == INT32_MIN);
        CHECK(frames_round(v) == INT32_MIN);
        CHECK(frames_ceil(v) == INT32_MIN);
    }
    CHECK(frames_ceil(2147483647.5) == INT32_MIN && frames_trunc(2147483647.5) == INT32_MAX);  // ceil leaves the range
}

// #1666: run coverage counts only while a Recording is in scope; a live source is read by snapshot() and added once
// more by detach(); the document lists its tables in key order.
static void test_run_coverage() {
    namespace cov = alamo::coverage;
    CHECK(cov::recorder() == nullptr);
    {
        cov::Recording rec;
        CHECK(cov::recorder() != nullptr && cov::shared_recorder().get() == cov::recorder());
        cov::recorder()->count(cov::Table::Weapons, "X_Wing", "HP_Laser");
        cov::recorder()->count(cov::Table::Weapons, "X_Wing", "HP_Laser");
        cov::recorder()->count(cov::Table::Created, "space", "A\"B");
        int live = 3;
        cov::recorder()->attach(&live, [&live](cov::Tables& t) {
            t.lines["s.lua"].insert(static_cast<uint32_t>(live));
            ++t.counts[static_cast<size_t>(cov::Table::Bindings)][{"Find_Object_Type", "", ""}];
        });
        const cov::Tables a = rec.snapshot();
        CHECK((a.counts[static_cast<size_t>(cov::Table::Weapons)].at({"X_Wing", "HP_Laser", ""}) == 2));
        CHECK(a.lines.at("s.lua") == std::set<uint32_t>{3});
        live = 7;
        cov::recorder()->detach(&live);
        live = 9;  // detached: no longer read
        const cov::Tables b = rec.snapshot();
        CHECK((b.lines.at("s.lua") == std::set<uint32_t>{7}));
        CHECK((b.counts[static_cast<size_t>(cov::Table::Bindings)].at({"Find_Object_Type", "", ""}) == 1));
        const std::string j = cov::to_json(b, "test");
        CHECK(j.find("\"schema\": \"alamo.run_coverage\"") != std::string::npos);
        CHECK(j.find("{\"path\": \"s.lua\", \"lines\": [7]}") != std::string::npos);
        CHECK(j.find("{\"type\": \"X_Wing\", \"weapon\": \"HP_Laser\", \"count\": 2}") != std::string::npos);
        CHECK(j.find("{\"mode\": \"space\", \"type\": \"A\\\"B\", \"count\": 1}") != std::string::npos);
        CHECK(j.find("\"story_rewards\": []") != std::string::npos);
    }
    CHECK(cov::recorder() == nullptr && cov::shared_recorder() == nullptr);
}

static void test_utf8() {  // #138: the shared well-formedness rule (core/utf8.hpp)
    using alamo::utf8_sequence;
    using alamo::utf8_valid;
    char32_t cp = 0;
    CHECK(utf8_sequence("A", 0, cp) == 1 && cp == U'A');
    CHECK(utf8_sequence("\xC3\xA9", 0, cp) == 2 && cp == 0xE9);              // U+00E9
    CHECK(utf8_sequence("\xE2\x82\xAC", 0, cp) == 3 && cp == 0x20AC);        // U+20AC
    CHECK(utf8_sequence("\xF0\x9F\x98\x80", 0, cp) == 4 && cp == 0x1F600);  // U+1F600
    CHECK(utf8_sequence("\xF4\x8F\xBF\xBF", 0) == 4);                       // U+10FFFF, the last code point
    CHECK(utf8_sequence("\x80", 0) == 0);                 // a stray continuation byte
    CHECK(utf8_sequence("\xC0\x80", 0) == 0);             // overlong lead
    CHECK(utf8_sequence("\xE0\x80\x80", 0) == 0);         // overlong 3-byte form
    CHECK(utf8_sequence("\xF0\x80\x80\x80", 0) == 0);     // overlong 4-byte form
    CHECK(utf8_sequence("\xED\xA0\x80", 0) == 0);         // U+D800, a surrogate
    CHECK(utf8_sequence("\xF4\x90\x80\x80", 0) == 0);     // above U+10FFFF
    CHECK(utf8_sequence("\xF5\x80\x80\x80", 0) == 0);     // F5..FF never lead
    CHECK(utf8_sequence("\xC3", 0) == 0);                 // cut short
    CHECK(utf8_sequence("\xC3" "A", 0) == 0);             // a lead without its continuation
    CHECK(utf8_sequence("a\xC3\xA9", 1) == 2);            // from an offset
    static_assert(utf8_valid("") && utf8_valid("plain") && utf8_valid("\xC3\xA9t\xC3\xA9"));
    static_assert(!utf8_valid("ab\xFF") && !utf8_valid("\xED\xBF\xBF"));
}

static void test_recent_log_lines() {  // #1962: what a report of a lost GPU quotes
    using namespace alamo::log;
    size_t sunk = 0;
    set_sink([&](Level, std::string_view, std::string_view) { ++sunk; });
    for (size_t i = 0; i < kRecentLines + 5; ++i) warnf("test", "line %zu", i);
    debugf("test", "below the level");
    set_sink(nullptr);
    const std::vector<std::string> lines = recent();
    CHECK(sunk == kRecentLines + 5 && lines.size() == kRecentLines);
    CHECK(lines.front() == "[warn] test: line 5" && lines.back() == "[warn] test: line " + std::to_string(kRecentLines + 4));
}

#ifdef ALAMO_DEV_TOOLS
static void test_visual_log(const std::filesystem::path& dir) {
    using namespace alamo::visual_log;
    const std::string path = alamo::path_to_utf8(dir / "battle.tsv");
    const std::vector<uint8_t> recording{1, 2};
    std::string err;
    Capture capture;
    capture.start({3, true, false, true, true, 2});
    set_tick(10);
    line(7, "move", {1.125f, 2, 3}, {4, 5, 6}, "go");
    set_tick(11);
    note(2, "plan", "opening\nplan", 10);  // an AI job finished one tick later
    set_tick(12);
    CHECK(capture.save(path, 123, recording, err));
    Log log;
    CHECK(load(path, recording, log, err));
    CHECK(log.save_digest == 123);
    CHECK(log.first_tick == 10 && log.last_tick == 12);
    CHECK(log.settings.streams == 3 && log.settings.space_steering && !log.settings.parallel_combat);
    CHECK(log.settings.amortize_ai && log.settings.ai_lane && log.settings.k_ai == 2);
    CHECK(log.entries.size() == 2);
    if (log.entries.size() == 2) {
        const auto& a = log.entries[0];
        const auto& b = log.entries[1];
        CHECK(a.tick == 10 && a.object == 2 && !a.line && a.text == "opening plan");
        CHECK(b.tick == 10 && b.object == 7 && b.line && b.from.x == 1.125f && b.to.z == 6);
    }
    CHECK(!load(path, std::vector<uint8_t>{2, 1}, log, err));
    CHECK(err.find("recording") != std::string::npos);
}
#endif

static void test_heartbeat_slots() {
    using namespace alamo::diagnostics;
    constexpr unsigned count = 4;
    std::barrier sync(count + 1);
    std::atomic<unsigned> done{};
    DWORD ids[count]{};
    std::vector<std::thread> writers;
    for (unsigned i = 0; i < count; ++i) {
        writers.emplace_back([&, i] {
            std::mt19937 rng(1966 + i);
            ids[i] = GetCurrentThreadId();
            {
                WatchThread watch(ThreadRole::Worker);
                Work busy;
                {
                    Work idle(false);
                    sync.arrive_and_wait();
                    sync.arrive_and_wait();
                }
                sync.arrive_and_wait();
                sync.arrive_and_wait();
            }
            for (int n = 0; n < 200; ++n) {
                WatchThread watch(ThreadRole::Worker);
                Work busy;
                if (rng() % 3 == 0) std::this_thread::yield();
            }
            ++done;
        });
    }
    for (bool busy : {false, true}) {
        sync.arrive_and_wait();
        std::set<DWORD> seen;
        for (unsigned i = 0; i < count; ++i) {
            const auto sample = heartbeat(i);
            CHECK(sample.busy == busy);
            CHECK(sample.counter == (busy ? 3 : 2));
            seen.insert(sample.id);
        }
        for (const auto id : ids) CHECK(seen.contains(id));
        sync.arrive_and_wait();
    }
    while (done.load() < count) {
        for (unsigned i = 0; i < count; ++i) {
            const auto sample = heartbeat(i);
            if (sample.id) {
                CHECK(sample.role == ThreadRole::Worker);
                CHECK(sample.busy == (sample.counter % 2 == 1));
            }
        }
    }
    for (auto& thread : writers) thread.join();
    for (size_t i = 0; i < kThreadSlots; ++i) CHECK(heartbeat(i).id == 0);
}

ALAMO_TEST_MAIN("alamo_core_tests") {
    test_heartbeat_slots();
    test_recent_log_lines();
    test_type_remap();  // #144
    test_x86_int();
    test_frames();
    test_utf8();
    test_run_coverage();  // #1666
    test_unique_handle();  // #2076
    // CRC-32/IEEE check value.
    CHECK(alamo::crc32("123456789", 9) == 0xCBF43926u);
    CHECK(alamo::name_crc("data/xml/planets.xml") == alamo::name_crc("DATA\\XML\\PLANETS.XML"));
    CHECK(alamo::iequals("Data/Xml", "DATA\\XML"));
    CHECK(!alamo::iequals("abc", "abd"));
    // one CRC-32 table: crc32 == ~crc32_raw(~seed), including a chained seed.
    CHECK(alamo::crc32("123456789", 9, alamo::crc32("abc", 3)) == alamo::crc32("abc123456789", 12));
    CHECK(alamo::crc32("", 0) == 0u);
    // exact ASCII helpers ('/' != '\\', non-ASCII bytes unchanged, whitespace = space/tab/CR/LF).
    static_assert(alamo::ascii_iequals("Data\\Xml", "DATA\\XML"));
    static_assert(!alamo::ascii_iequals("Data/Xml", "DATA\\XML"));
    static_assert(!alamo::ascii_iequals("ab", "abc"));
    static_assert(alamo::ascii_to_upper('z') == 'Z' && alamo::ascii_to_upper('{') == '{' && alamo::ascii_to_upper('/') == '/');
    static_assert(alamo::ascii_to_lower('A') == 'a' && alamo::ascii_to_lower('@') == '@' && alamo::ascii_to_lower('[') == '[');
    static_assert(alamo::ascii_trim(" \t\r\nab c\n ") == "ab c");
    static_assert(alamo::ascii_trim("\v x \f") == "\v x \f");  // \v / \f are not stripped (data::trim does)
    static_assert(alamo::ascii_trim(" \t ").empty());
    static_assert(alamo::ascii_istarts_with("Data\\Art", "DATA") && !alamo::ascii_istarts_with("Da", "DATA"));
    static_assert(alamo::ascii_iends_with("x.ALO", ".alo") && !alamo::ascii_iends_with("o", ".alo"));
    static_assert(alamo::ascii_icontains("Rebel_X-Wing", "x-wing") && alamo::ascii_icontains("a", "") &&
                  !alamo::ascii_icontains("ab", "abc"));
    static_assert(alamo::ascii_iless("abc", "ABD") && !alamo::ascii_iless("ABC", "abc") && alamo::ascii_iless("ab", "ABC"));
    static_assert(alamo::valid_chunk_name("GALAXY_1") && !alamo::valid_chunk_name("") && !alamo::valid_chunk_name("a b") &&
                  !alamo::valid_chunk_name("a\n"));
    {
        const std::string hi = "\xC3\xA9tat/Ab";
        CHECK(alamo::ascii_upper(hi) == "\xC3\xA9TAT/AB");
        CHECK(alamo::ascii_lower(hi) == "\xC3\xA9tat/ab");
        std::string s = "mIxEd";
        alamo::ascii_upper_in_place(s);
        CHECK(s == "MIXED");
        alamo::ascii_lower_in_place(s);
        CHECK(s == "mixed");
        // Same results as std::toupper / std::tolower in the "C" locale for every byte value.
        for (int b = 0; b < 256; ++b) {
            const char c = static_cast<char>(b);
            CHECK(alamo::ascii_to_upper(c) == static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
            CHECK(alamo::ascii_to_lower(c) == static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        }
    }
    // the constexpr FNV-1a overloads give the same values as the pointer form.
    static_assert(alamo::fnv1a64(std::string_view()) == alamo::kFnv1a64Offset);
    static_assert(alamo::fnv1a64(std::string_view("a")) == 0xaf63dc4c8601ec8cull);  // FNV-1a 64 test vector
    {
        const std::string t = "The quick brown fox";
        const std::vector<uint8_t> v(t.begin(), t.end());
        CHECK(alamo::fnv1a64(t.data(), t.size()) == alamo::fnv1a64(std::string_view(t)));
        CHECK(alamo::fnv1a64(t.data(), t.size(), 7) == alamo::fnv1a64(std::string_view(t), 7));
        CHECK(alamo::fnv1a64(std::span<const uint8_t>(v)) == alamo::fnv1a64(std::string_view(t)));
        CHECK(alamo::fnv1a64(nullptr, 0) == alamo::kFnv1a64Offset);
    }
    CHECK(alamo::normalize_path(".\\Data//XML\\x.xml") == "DATA\\XML\\X.XML");
    CHECK(alamo::with_default_dir_ext("ei_trooper", "Data\\Art\\Models\\", ".alo") == "DATA\\ART\\MODELS\\EI_TROOPER.ALO");
    CHECK(alamo::with_default_dir_ext("Data/Art/Models/x.ALO", "Data\\Art\\Models\\", ".alo") == "DATA\\ART\\MODELS\\X.ALO");
    CHECK(alamo::with_default_dir_ext("w.v1", "D\\", ".alo") == "D\\W.V1");

    // DirectoryProvider: case-insensitive.
    namespace fs = std::filesystem;
    // Unique per run, so concurrent ctest runs (e.g. two build trees at once) don't share the folder.
    const fs::path tmp = fs::temp_directory_path() /
                         ("alamo_core_test_" + std::to_string(std::random_device{}()) + "_" +
                          std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code tec;
    alamo::remove_all_long(tmp, tec);
    fs::create_directories(tmp / "Data" / "XML");
#ifdef ALAMO_DEV_TOOLS
    test_visual_log(tmp);
#endif
    { std::ofstream(tmp / "Data" / "XML" / "PLANETS.XML") << "<Planets/>"; }
    alamo::DirectoryProvider dp(alamo::path_to_utf8(tmp));
    std::vector<uint8_t> buf;
    CHECK(dp.exists("data/xml/planets.xml"));
    CHECK(dp.read(".\\Data\\XML\\Planets.xml", buf) && buf.size() == 10);
    CHECK(!dp.read("Data\\XML\\missing.xml", buf) && buf.empty());
    alamo::remove_all_long(tmp, tec);
    CHECK(!tec);

    // #137 t02: path_from_host_string - UTF-8 first; a string that is not valid UTF-8 is read in the ANSI code page.
    // read_text_file / write_text_file take such strings, so a file named outside the ANSI code page (Hebrew and CJK:
    // U+05D0 = D7 90, U+4E2D = E4 B8 AD) round-trips under its own name.
    CHECK(alamo::path_from_host_string("a\xD7\x90").native() == std::wstring(L"aא"));
    if (GetACP() == 1252) CHECK(alamo::path_from_host_string("caf\xE9").native() == std::wstring(L"café"));  // not UTF-8: ANSI
    CHECK(alamo::path_from_host_string("").empty());
    {
        fs::create_directories(tmp, tec);
        const fs::path wide = tmp / L"t137_א中.txt";
        std::string text;
        CHECK(alamo::write_text_file(alamo::path_to_utf8(tmp) + "/t137_\xD7\x90\xE4\xB8\xAD.txt", "hello"));
        CHECK(fs::exists(wide, tec));
        CHECK(alamo::read_text_file(alamo::path_to_utf8(wide), text) && text == "hello");
        alamo::remove_all_long(tmp, tec);
    }

    // long_path: forms, then a write / rename / read round trip in a folder deeper than 300 characters.
    CHECK(alamo::long_path(fs::path()).empty());
    CHECK(alamo::long_path(fs::path(L"C:/a/./b/../c.txt")).native() == L"\\\\?\\C:\\a\\c.txt");
    CHECK(alamo::long_path(fs::path(L"\\\\srv\\share\\x/y")).native() == L"\\\\?\\UNC\\srv\\share\\x\\y");
    CHECK(alamo::long_path(fs::path(L"\\\\?\\C:\\x")).native() == L"\\\\?\\C:\\x");
    CHECK(alamo::long_path(fs::path(L"\\\\.\\pipe\\p")).native() == L"\\\\.\\pipe\\p");
    CHECK(alamo::long_path(fs::path(L"rel")).native().rfind(L"\\\\?\\", 0) == 0);
    // Generic forms of "\\?\C:\x\y" after a UTF-8 round trip (MSVC "//?/", libstdc++ "/?/").
    CHECK(alamo::long_path(fs::path(L"//?/C:/x/y")).native() == L"\\\\?\\C:\\x\\y");
    CHECK(alamo::long_path(fs::path(L"/?/C:/x/y")).native() == L"\\\\?\\C:\\x\\y");
    CHECK(alamo::long_path(alamo::path_from_utf8(alamo::path_to_utf8(fs::path(L"\\\\?\\C:\\x\\y")))).native() ==
          L"\\\\?\\C:\\x\\y");
    {
        fs::path deep = tmp / "long";
        while (deep.native().size() <= 320) deep /= "nested_directory_level_0123456789";
        std::error_code ec;
        CHECK(fs::create_directories(alamo::long_path(deep), ec) && !ec);
        const fs::path tmp_file = deep / "file.tmp";
        const fs::path file = deep / "file.bin";
        { std::ofstream(alamo::long_path(tmp_file), std::ios::binary) << "long path payload"; }
        fs::rename(alamo::long_path(tmp_file), alamo::long_path(file), ec);
        CHECK(!ec);
        CHECK(fs::exists(alamo::long_path(file), ec));
        CHECK(alamo::read_host_file(alamo::path_to_utf8(file), buf) && buf.size() == 17);
        CHECK(alamo::read_host_file(file, buf) && buf.size() == 17);                     // plain long path
        CHECK(alamo::read_host_file(alamo::long_path(file), buf) && buf.size() == 17);   // "\\?\" path
        CHECK(alamo::read_host_file(alamo::path_to_utf8(alamo::long_path(file)), buf) && buf.size() == 17);
        CHECK(!alamo::read_host_file(deep / "missing.bin", buf) && buf.empty());
        fs::create_directories(alamo::long_path(deep / "sub"), ec);
        const std::vector<fs::path> entries = alamo::list_directory(deep, ec);
        CHECK(!ec && entries.size() == 2);  // file.bin + sub (not the current directory, see list_directory)
        for (const fs::path& e : entries) CHECK(e == file || e == deep / "sub");
        alamo::list_directory(deep / "missing", ec);
        CHECK(ec);
        const std::uintmax_t removed = alamo::remove_all_long(tmp, ec);
        CHECK(!ec && removed >= 8);  // tmp, long, the nested levels, file.bin, sub
        CHECK(!fs::exists(alamo::long_path(tmp), ec));
        CHECK(alamo::remove_all_long(tmp, ec) == 0 && !ec);  // missing: 0, no error
    }
    fs::create_directories(tmp, tec);
    test_remove_all_long_safety(tmp);
    CHECK(alamo::remove_all_long(tmp, tec) == 1 && !tec);

    // Galaxy tables.
    alamo::GalaxyMap g;
    const auto a = g.planets.add("Coruscant");
    const auto b = g.planets.add("Corellia");
    CHECK(g.planets.find("CORUSCANT") == a);
    CHECK(g.planets.find("Nope") == alamo::kInvalidPlanet);
    const auto r = g.routes.add("Coruscant_Corellia");
    g.routes.point_a[r] = a;
    g.routes.point_b[r] = b;
    CHECK(g.validate().empty());
    g.routes.point_b[r] = a;
    CHECK(!g.validate().empty());

    // serial_for covers the range.
    uint32_t sum = 0;
    alamo::serial_for(10, 1, [&](uint32_t s, uint32_t e) { for (uint32_t i = s; i < e; ++i) sum += i; });
    CHECK(sum == 45);

    // An InstanceId is never another's: not a copy's source, not the object's before an assignment.
    alamo::InstanceId id1;
    const alamo::InstanceId id2 = id1;
    const uint64_t before = id1.value();
    id1 = id2;
    CHECK(before != 0 && id2.value() != before && id1.value() != before && id1.value() != id2.value());

    std::printf(g_fail ? "alamo_core_tests: %d failure(s)\n" : "alamo_core_tests: OK\n", g_fail);
    return g_fail ? 1 : 0;
}
