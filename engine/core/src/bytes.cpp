#include "alamo/core/bytes.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <fstream>
#include <iterator>

#include "alamo/core/host_fs.hpp"
#include "alamo/core/log.hpp"

namespace alamo {
namespace {
bool fail(std::string* err, std::string msg) {
    if (err) *err = std::move(msg);
    return false;
}
}  // namespace

bool save_version_current(std::string_view chunk, uint32_t version, std::initializer_list<uint32_t> current) {
    std::string reads;
    for (const uint32_t v : current) {
        if (v == version) return true;
        reads += (reads.empty() ? "" : " or ") + std::to_string(v);
    }
    log::write(log::Level::Warn, "save",
               "load: " + std::string(chunk) + " is save version " + std::to_string(version) + "; this build reads only version " + reads +
                   " (docs/DECISIONS.md \"Save versions: only the current one until 1.0\")");
    return false;
}

uint8_t* ByteWriter::extend(size_t n) {
    const size_t at = size_;
    // A bounded step past the need: the vector grows its capacity geometrically, and little is zeroed for nothing.
    if (buf_.size() < at + n) buf_.resize(at + n + std::clamp(at, size_t{64}, size_t{4096}));
    size_ = at + n;
    return buf_.data() + at;
}
ByteWriter& ByteWriter::u8(uint8_t v) {
    *extend(1) = v;
    return *this;
}
// Multi-byte fields: little-endian bytes assembled locally, appended with one extend (one bounds check).
ByteWriter& ByteWriter::u16(uint16_t v) {
    const uint8_t b[2] = {static_cast<uint8_t>(v & 0xFFu), static_cast<uint8_t>((v >> 8) & 0xFFu)};
    std::memcpy(extend(sizeof b), b, sizeof b);
    return *this;
}
ByteWriter& ByteWriter::u32(uint32_t v) {
    uint8_t b[4];
    for (int i = 0; i < 4; ++i) b[i] = static_cast<uint8_t>((v >> (8 * i)) & 0xFFu);
    std::memcpy(extend(sizeof b), b, sizeof b);
    return *this;
}
ByteWriter& ByteWriter::u64(uint64_t v) {
    uint8_t b[8];
    for (int i = 0; i < 8; ++i) b[i] = static_cast<uint8_t>((v >> (8 * i)) & 0xFFu);
    std::memcpy(extend(sizeof b), b, sizeof b);
    return *this;
}
ByteWriter& ByteWriter::f32(float v) { return u32(std::bit_cast<uint32_t>(v)); }
ByteWriter& ByteWriter::f64(double v) { return u64(std::bit_cast<uint64_t>(v)); }
ByteWriter& ByteWriter::str(std::string_view s) {
    u32(static_cast<uint32_t>(s.size()));
    if (!s.empty()) std::memcpy(extend(s.size()), s.data(), s.size());
    return *this;
}
ByteWriter& ByteWriter::raw(std::span<const uint8_t> data) {
    if (!data.empty()) std::memcpy(extend(data.size()), data.data(), data.size());
    return *this;
}

uint64_t ByteReader::take(size_t n) noexcept {
    if (!ok_ || d_.size() - pos_ < n) {
        ok_ = false;
        return 0;
    }
    uint64_t v = 0;
    for (size_t i = 0; i < n; ++i) v |= static_cast<uint64_t>(d_[pos_ + i]) << (8 * i);
    pos_ += n;
    return v;
}
uint8_t ByteReader::u8() noexcept { return static_cast<uint8_t>(take(1)); }
uint16_t ByteReader::u16() noexcept { return static_cast<uint16_t>(take(2)); }
uint32_t ByteReader::u32() noexcept { return static_cast<uint32_t>(take(4)); }
uint64_t ByteReader::u64() noexcept { return take(8); }
float ByteReader::f32() noexcept { return std::bit_cast<float>(u32()); }
double ByteReader::f64() noexcept { return std::bit_cast<double>(u64()); }
bool ByteReader::boolean() noexcept {
    const uint8_t v = u8();
    if (v > 1) ok_ = false;
    return v == 1;
}
std::span<const uint8_t> ByteReader::raw(size_t n) noexcept {
    if (!ok_ || d_.size() - pos_ < n) {
        ok_ = false;
        return {};
    }
    const auto s = d_.subspan(pos_, n);
    pos_ += n;
    return s;
}
bool ByteReader::count(uint32_t& n, size_t min_bytes) noexcept {
    n = u32();
    return ok_ && static_cast<uint64_t>(n) * static_cast<uint64_t>(min_bytes) <= static_cast<uint64_t>(remaining());
}
std::string ByteReader::str() {
    const uint32_t n = u32();
    const auto s = raw(n);
    return std::string(s.begin(), s.end());
}

bool read_text_file(const std::string& path, std::string& out, std::string* err) {
    std::ifstream f(path_from_host_string(path), std::ios::binary);  // #137: UTF-8 (else ANSI)
    if (!f) return fail(err, "cannot open " + path);
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

bool write_text_file(const std::string& path, std::string_view text, std::string* err) {
    std::ofstream f(path_from_host_string(path), std::ios::binary | std::ios::trunc);  // #137: UTF-8 (else ANSI)
    if (!f) return fail(err, "cannot write " + path);
    f.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!f) return fail(err, "write failed: " + path);
    return true;
}

}  // namespace alamo
