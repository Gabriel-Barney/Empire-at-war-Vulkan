// #943: two saves compared chunk by chunk (header-only, alamo/core/save_file.hpp only): the sim save-continue test and, #963,
// alamo_headless --save-check.
//
// compare_saves(want, got) lists every way `got` differs from `want`: the header (tick, description), a chunk missing or
// extra, the chunk order, a chunk's version, and a chunk's bytes (the first differing byte offset, the two lengths and a
// few bytes from that offset). Empty when the saves are the same file. known_issue() looks a difference up in a test's
// list of known differences (each filed as an issue): those are printed, not failed.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/core/save_file.hpp"

namespace alamo::save_compare {

struct ChunkDifference {
    std::string chunk{};  // the chunk's name ("(header)" for the tick / description, "(order)" for the chunk order)
    std::string what{};  // "missing", "extra", "version 3, got 4", "bytes", "tick 64, got 65", ...
    size_t offset = 0;   // "bytes": the first differing byte offset in the chunk
    size_t want_size = 0, got_size = 0;  // "bytes": the chunk's two lengths
    std::string want_bytes{}, got_bytes{};  // "bytes": up to 8 bytes from `offset` in hex ("" past the end)

    std::string text() const {
        std::string s = "chunk '" + chunk + "' " + what;
        if (what == "bytes")
            s += " differ at byte " + std::to_string(offset) + " of " + std::to_string(want_size) + " / " +
                 std::to_string(got_size) + " (want [" + want_bytes + "] got [" + got_bytes + "])";
        return s;
    }
};

inline std::string hex_at(const std::vector<uint8_t>& d, size_t at) {
    std::string s;
    char buf[4];
    for (size_t i = at; i < d.size() && i < at + 8; ++i) {
        std::snprintf(buf, sizeof buf, "%02x", d[i]);
        if (!s.empty()) s += ' ';
        s += buf;
    }
    return s;
}

// Every difference of `got` from `want`, in `want`'s chunk order (then the extra chunks, then the order).
inline std::vector<ChunkDifference> compare_saves(const SaveFile& want, const SaveFile& got) {
    std::vector<ChunkDifference> out;
    if (want.tick != got.tick)
        out.push_back({"(header)", "tick " + std::to_string(want.tick) + ", got " + std::to_string(got.tick)});
    if (want.description != got.description)
        out.push_back({"(header)", "description '" + want.description + "', got '" + got.description + "'"});
    for (const SaveChunk& w : want.chunks()) {
        const SaveChunk* g = got.find(w.name);
        if (!g) {
            out.push_back({w.name, "missing"});
            continue;
        }
        if (g->version != w.version)
            out.push_back({w.name, "version " + std::to_string(w.version) + ", got " + std::to_string(g->version)});
        if (g->data != w.data) {
            ChunkDifference c{w.name, "bytes"};
            const auto mm = std::mismatch(w.data.begin(), w.data.end(), g->data.begin(), g->data.end());
            c.offset = static_cast<size_t>(mm.first - w.data.begin());
            c.want_size = w.data.size();
            c.got_size = g->data.size();
            c.want_bytes = hex_at(w.data, c.offset);
            c.got_bytes = hex_at(g->data, c.offset);
            out.push_back(std::move(c));
        }
    }
    for (const SaveChunk& g : got.chunks())
        if (!want.find(g.name)) out.push_back({g.name, "extra"});
    // the order of the chunks both saves have
    std::vector<std::string_view> wo, go;
    for (const SaveChunk& w : want.chunks())
        if (got.find(w.name)) wo.push_back(w.name);
    for (const SaveChunk& g : got.chunks())
        if (want.find(g.name)) go.push_back(g.name);
    for (size_t i = 0; i < wo.size() && i < go.size(); ++i)
        if (wo[i] != go[i]) {
            out.push_back({"(order)", "chunk " + std::to_string(i) + " is '" + std::string(wo[i]) + "', got '" + std::string(go[i]) + "'"});
            break;
        }
    return out;
}

// A known difference: `chunk` of `fixture` ("*": every fixture) differs, filed as issue `issue`.
struct KnownDifference {
    const char* fixture;
    const char* chunk;
    int issue;
};

// The issue a difference is known under, 0 when it is not known.
inline int known_issue(std::span<const KnownDifference> known, std::string_view fixture, std::string_view chunk) {
    for (const KnownDifference& k : known)
        if ((std::string_view(k.fixture) == "*" || fixture == k.fixture) && chunk == k.chunk) return k.issue;
    return 0;
}

}  // namespace alamo::save_compare
