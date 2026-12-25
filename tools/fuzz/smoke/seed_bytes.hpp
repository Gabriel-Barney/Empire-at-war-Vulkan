// Little-endian builders for the synthetic seeds (fuzz_targets.cpp, asset_targets.cpp).
#pragma once
#include <cstring>
#include <initializer_list>
#include <string_view>

#include "fuzz_targets.hpp"

namespace alamo::fuzz {

inline void put32(Bytes& b, uint32_t v) {
    for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>(v >> (8 * i)));
}
inline void put16(Bytes& b, uint16_t v) {
    b.push_back(static_cast<uint8_t>(v & 0xFF));
    b.push_back(static_cast<uint8_t>(v >> 8));
}
inline void put_floats(Bytes& b, std::initializer_list<float> l) {
    for (const float f : l) {
        uint32_t v = 0;
        std::memcpy(&v, &f, 4);
        put32(b, v);
    }
}
// One Alamo chunk: id, size (bit 31 = children), body.
inline Bytes chunk(uint32_t id, const Bytes& body, bool children) {
    Bytes b;
    put32(b, id);
    put32(b, static_cast<uint32_t>(body.size()) | (children ? 0x80000000u : 0u));
    b.insert(b.end(), body.begin(), body.end());
    return b;
}
inline Bytes mini(uint8_t id, const Bytes& body) {
    Bytes b{id, static_cast<uint8_t>(body.size())};
    b.insert(b.end(), body.begin(), body.end());
    return b;
}
inline Bytes u32b(uint32_t v) {
    Bytes b;
    put32(b, v);
    return b;
}
inline Bytes zstr(std::string_view s) {
    Bytes b(s.begin(), s.end());
    b.push_back(0);
    return b;
}
inline Bytes cat(std::initializer_list<Bytes> l) {
    Bytes o;
    for (const auto& v : l) o.insert(o.end(), v.begin(), v.end());
    return o;
}

}  // namespace alamo::fuzz
