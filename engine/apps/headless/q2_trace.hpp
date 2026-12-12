// Common Q2TRACE 1 encoding. The galactic and tactical writers emit start at different times.
#pragma once
#include <bit>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "alamo/core/host_fs.hpp"

namespace q2trace {

constexpr int64_t kKeyEvery = 300;
constexpr uint32_t kNone = 0x3FFFFFu;  // retail "no object" id

inline std::string hex8(uint32_t v) {
    char b[16];
    std::snprintf(b, sizeof b, "%08x", v);
    return b;
}

inline std::string fbits(float v) { return hex8(std::bit_cast<uint32_t>(v)); }

inline bool open(std::ofstream& out, const std::string& path, const std::vector<std::pair<std::string, std::string>>& meta,
                 uint32_t seed, std::string& err) {
    out.open(alamo::long_path(alamo::path_from_utf8(path)), std::ios::binary | std::ios::trunc);
    if (!out) {
        err = "cannot write " + path;
        return false;
    }
    out << "Q2TRACE 1\n";
    for (const auto& [k, v] : meta) out << "meta " << k << ' ' << v << '\n';
    out << "meta key_every " << kKeyEvery << '\n';
    out << "seed " << hex8(seed) << " 00000000 0\n";
    out << "end_header\n";
    return true;
}

}  // namespace q2trace
