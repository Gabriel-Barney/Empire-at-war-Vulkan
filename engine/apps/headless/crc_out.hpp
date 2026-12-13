// --crc-out writer shared by every alamo_headless run mode. By default it writes the full v1 log (ALAMO_CRC 1: one line
// per tick; the worker-count tests rely on it). With --crc-checkpoint N [--crc-keep T,T,...] it writes the v2 checkpoint
// log instead (ALAMO_CRC 2: the first and last tick, every tick that is a multiple of N and the kept ticks; the checked-in
// goldens use it, see docs/SIMULATION.md "CRC log formats" and sim_crc.hpp). Process-wide because one process is one run.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "alamo/core/host_fs.hpp"
#include "alamo/core/sim_crc.hpp"

namespace alamo_headless {

struct CrcOutSpec {
    uint32_t checkpoint = 0;     // 0: full v1 log
    std::vector<uint64_t> keep;  // extra ticks to store (v2 only)

    void add_keep(const std::string& list) {
        size_t start = 0;
        while (start < list.size()) {
            const size_t end = std::min(list.find(',', start), list.size());
            if (end > start) keep.push_back(std::strtoull(list.substr(start, end - start).c_str(), nullptr, 10));
            start = end + 1;
        }
    }
};

inline CrcOutSpec& crc_out_spec() {
    static CrcOutSpec spec;
    return spec;
}

// Saves `log` to `path` as the current spec says (full v1 unless --crc-checkpoint was given).
inline bool save_crc_log(const alamo::CrcLog& log, const std::string& path, std::string* err) {
    const CrcOutSpec& s = crc_out_spec();
    return s.checkpoint != 0 ? log.checkpointed(s.checkpoint, s.keep).save(path, err) : log.save(path, err);
}

// --golden F, shared by the run modes (not --bench, which has its own flow): compares `log` with the golden CRC log at
// `path` and prints "golden: <result>", or "golden <file name>: <result>" with `name_file`. Returns 2 when the golden
// cannot be read, else 0; a divergence clears `ok`.
inline int compare_golden(const std::string& path, const alamo::CrcLog& log, bool& ok, bool name_file = false) {
    alamo::CrcLog golden;
    std::string err;
    if (!alamo::CrcLog::load(path, golden, &err)) {
        std::fprintf(stderr, "golden: %s\n", err.c_str());
        return 2;
    }
    const alamo::CrcDivergence d = alamo::first_divergence(golden, log);
    if (name_file) std::printf("golden %s: %s\n", alamo::path_to_utf8(alamo::path_from_host_string(path).filename()).c_str(), d.message.c_str());
    else std::printf("golden: %s\n", d.message.c_str());
    if (d.diverged) ok = false;
    return 0;
}

}  // namespace alamo_headless
