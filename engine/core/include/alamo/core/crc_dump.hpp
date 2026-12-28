// A diagnostic pass over the same fields, in the same order, as a system's normal CRC.
#pragma once

#include "alamo/core/sim_crc.hpp"

#include <map>

namespace alamo {

struct CrcDump {
    using Fields = std::map<std::string, std::string>;
    std::map<std::string, Fields> rows;
    std::vector<std::string> order;  // first visit in CRC order, independent of the map used for matching
    uint64_t digest = 0;

    void item(std::string_view kind, int64_t id);
    void field(const char* name, std::string value);
    std::string text() const;

private:
    std::string current_;
    std::map<std::string, size_t> occurrences_;
};

// Called for known divergent CRCs. Equal text means the diagnostic traversal missed a field.
std::string compare_dumps(const CrcDump& a, const CrcDump& b);

namespace crc_detail {

std::string value_text(float v);

// Dispatch once outside the hot loop. The normal specialization is just the typed feeds.
template <bool Trace>
struct Fields {
    StateHasher& h;
    void item(std::string_view kind, int64_t id) {
        if constexpr (Trace) h.dump()->item(kind, id);
    }
    void indexed_item(std::string_view kind, int64_t id, uint32_t index) {
        if constexpr (Trace) item(std::string(kind) + " " + std::to_string(id) + " index", index);
    }
    template <class Fn>
    void blocks(const char* key, uint32_t count, Fn fn) {
        if constexpr (Trace) h.dump()->field(key, std::to_string(count));
        hash_blocks(h, count, [&](StateHasher& bh, uint32_t begin, uint32_t end) {
            fn(Fields<Trace>{bh}, begin, end);
        });
    }
    void u8(const char* key, uint8_t v) {
        if constexpr (Trace) h.dump()->field(key, std::to_string(v));
        h.u8(v);
    }
    void u16(const char* key, uint16_t v) {
        if constexpr (Trace) h.dump()->field(key, std::to_string(v));
        h.u16(v);
    }
    void u32(const char* key, uint32_t v) {
        if constexpr (Trace) h.dump()->field(key, std::to_string(v));
        h.u32(v);
    }
    void i32(const char* key, int32_t v) {
        if constexpr (Trace) h.dump()->field(key, std::to_string(v));
        h.i32(v);
    }
    void boolean(const char* key, bool v) {
        if constexpr (Trace) h.dump()->field(key, v ? "true" : "false");
        h.boolean(v);
    }
    void f32(const char* key, float v) {
        if constexpr (Trace) h.dump()->field(key, value_text(v));
        h.f32(v);
    }
};

}  // namespace crc_detail

template <class Fn>
void crc_fields(StateHasher& h, Fn fn) {
    if (h.dump()) fn(crc_detail::Fields<true>{h});
    else fn(crc_detail::Fields<false>{h});
}

// Optional subsystems feed a presence bit before their own fields.
inline void crc_presence(StateHasher& h, std::string_view name, bool present) {
    crc_fields(h, [&](auto fields) {
        fields.item(name, 0);
        fields.boolean("active", present);
    });
}

}  // namespace alamo
