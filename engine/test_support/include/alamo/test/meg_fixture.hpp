// A retail-style MEG V1 for tests that mount one: filename table, records sorted by name CRC, contiguous data. The
// user links alamo_meg (name_crc).
#pragma once

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "alamo/meg/meg.h"
#include "alamo/test/support.hpp"

namespace alamo::test {

// `files`: (name as stored, e.g. "DATA\\XML\\A.XML", content).
inline bool write_meg(const std::filesystem::path& p, const std::vector<std::pair<std::string, std::string>>& files) {
    const auto put = [](std::string& s, uint32_t v, int bytes) {
        for (int i = 0; i < bytes; ++i) s.push_back(static_cast<char>((v >> (8 * i)) & 0xFFu));
    };
    const auto n = static_cast<uint32_t>(files.size());
    std::string head;
    put(head, n, 4);
    put(head, n, 4);
    std::vector<std::pair<uint32_t, uint32_t>> records;  // (crc, name index)
    for (uint32_t i = 0; i < n; ++i) {
        put(head, static_cast<uint32_t>(files[i].first.size()), 2);
        head += files[i].first;
        records.emplace_back(alamo::meg::name_crc(files[i].first), i);
    }
    std::sort(records.begin(), records.end());
    uint32_t offset = static_cast<uint32_t>(head.size()) + 20u * n;
    std::string table, data;
    for (uint32_t i = 0; i < n; ++i) {
        const std::string& payload = files[records[i].second].second;
        put(table, records[i].first, 4);
        put(table, i, 4);
        put(table, static_cast<uint32_t>(payload.size()), 4);
        put(table, offset, 4);
        put(table, records[i].second, 4);
        offset += static_cast<uint32_t>(payload.size());
        data += payload;
    }
    return write_file(p, head + table + data);
}

}  // namespace alamo::test
