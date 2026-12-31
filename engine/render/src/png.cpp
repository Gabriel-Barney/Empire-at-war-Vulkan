#include "alamo/render/png.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <fstream>

#include "alamo/core/host_fs.hpp"

namespace alamo::render {

namespace {

static_assert(std::endian::native == std::endian::little, "PNG codec assumes little-endian host");

// Slice-by-8 CRC-32/IEEE (polynomial 0xEDB88320, init / xorout 0xFFFFFFFF). Kept local to the
// PNG writer so simulation CRC code in engine/core/src/sim_crc.cpp is untouched.
constexpr std::array<std::array<uint32_t, 256>, 8> make_crc32_tables() {
    std::array<std::array<uint32_t, 256>, 8> t{};
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t c = i;
        for (int k = 0; k < 8; ++k) c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        t[0][i] = c;
    }
    for (size_t s = 1; s < 8; ++s) {
        for (size_t i = 0; i < 256; ++i) {
            const uint32_t prev = t[s - 1][i];
            t[s][i] = (prev >> 8) ^ t[0][prev & 0xFFu];
        }
    }
    return t;
}

constexpr auto kCrcTables = make_crc32_tables();

uint32_t png_crc32(const uint8_t* p, size_t len) noexcept {
    uint32_t crc = 0xFFFFFFFFu;
    while (len >= 8) {
        uint32_t lo = 0, hi = 0;
        std::memcpy(&lo, p, 4);
        std::memcpy(&hi, p + 4, 4);
        crc ^= lo;
        crc = kCrcTables[7][crc & 0xFFu] ^
              kCrcTables[6][(crc >> 8) & 0xFFu] ^
              kCrcTables[5][(crc >> 16) & 0xFFu] ^
              kCrcTables[4][crc >> 24] ^
              kCrcTables[3][hi & 0xFFu] ^
              kCrcTables[2][(hi >> 8) & 0xFFu] ^
              kCrcTables[1][(hi >> 16) & 0xFFu] ^
              kCrcTables[0][hi >> 24];
        p += 8;
        len -= 8;
    }
    while (len-- > 0) crc = kCrcTables[0][(crc ^ *p++) & 0xFFu] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

void put_be32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v >> 24));
    out.push_back(static_cast<uint8_t>(v >> 16));
    out.push_back(static_cast<uint8_t>(v >> 8));
    out.push_back(static_cast<uint8_t>(v));
}

void put_chunk(std::vector<uint8_t>& out, const char type[4], std::span<const uint8_t> data) {
    put_be32(out, static_cast<uint32_t>(data.size()));
    const size_t start = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), data.begin(), data.end());
    put_be32(out, png_crc32(out.data() + start, out.size() - start));  // type + data
}

void put_ihdr(std::vector<uint8_t>& out, uint32_t w, uint32_t h, uint8_t color_type) {
    const std::array<uint8_t, 13> ihdr = {
        static_cast<uint8_t>(w >> 24), static_cast<uint8_t>(w >> 16), static_cast<uint8_t>(w >> 8), static_cast<uint8_t>(w),
        static_cast<uint8_t>(h >> 24), static_cast<uint8_t>(h >> 16), static_cast<uint8_t>(h >> 8), static_cast<uint8_t>(h),
        8, color_type, 0, 0, 0,  // 8-bit, deflate, adaptive filter, no interlace
    };
    put_chunk(out, "IHDR", ihdr);
}

bool write_png_file(const std::string& path, std::span<const uint8_t> file) {
    if (file.empty()) return false;
    std::ofstream f(long_path(path_from_utf8(path)), std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
    return static_cast<bool>(f);
}

constexpr uint8_t kPngSig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};

bool valid_rgba_input(uint32_t w, uint32_t h, std::span<const uint8_t> rgba) noexcept {
    constexpr uint32_t kMaxPngDim = 0x7FFFFFFFu;  // RFC 2083 §4.1.1
    return w > 0 && h > 0 && w <= kMaxPngDim && h <= kMaxPngDim &&
           (rgba.size() & 3u) == 0 && static_cast<uint64_t>(w) * h == rgba.size() / 4;
}

uint64_t stored_zlib_size(uint64_t raw_size) noexcept {
    const uint64_t num_blocks = raw_size == 0 ? 1 : (raw_size + 65534) / 65535;
    return 2 + num_blocks * 5 + raw_size + 4;
}

void put_stored_block_header(std::vector<uint8_t>& out, size_t n, bool last) {
    out.push_back(last ? 1 : 0);  // BFINAL, BTYPE = 00 (stored)
    out.push_back(static_cast<uint8_t>(n));
    out.push_back(static_cast<uint8_t>(n >> 8));
    out.push_back(static_cast<uint8_t>(~n));
    out.push_back(static_cast<uint8_t>(~n >> 8));
}

// ---- Fixed-Huffman LZ77 deflate (RFC 1951 §3.2.6) ----

constexpr uint32_t rev_bits(uint32_t v, int n) {
    uint32_t r = 0;
    for (int i = 0; i < n; ++i) {
        r = (r << 1) | (v & 1u);
        v >>= 1;
    }
    return r;
}

struct FixedTables {
    std::array<uint16_t, 256> lit_code{};
    std::array<uint8_t, 256> lit_len{};
    std::array<uint16_t, 259> len_code{};
    std::array<uint8_t, 259> len_bits{};
    std::array<uint8_t, 30> dist_rev{};
};

constexpr FixedTables make_fixed_tables() {
    FixedTables t{};
    for (uint32_t s = 0; s < 144; ++s) {
        t.lit_code[s] = static_cast<uint16_t>(rev_bits(0x30u + s, 8));
        t.lit_len[s] = 8;
    }
    for (uint32_t s = 144; s < 256; ++s) {
        t.lit_code[s] = static_cast<uint16_t>(rev_bits(0x190u + (s - 144u), 9));
        t.lit_len[s] = 9;
    }
    constexpr uint16_t kLenBase[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                       31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    constexpr uint8_t kLenExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    for (uint32_t li = 0; li < 29; ++li) {
        const uint32_t sym = 257u + li;
        const int clen = sym <= 279u ? 7 : 8;
        const uint32_t cval = sym <= 279u ? (sym - 256u) : (0xC0u + (sym - 280u));
        const uint32_t rc = rev_bits(cval, clen);
        const uint32_t eb = kLenExtra[li];
        const uint32_t count = li == 27 ? 31u : (1u << eb);
        for (uint32_t ex = 0; ex < count; ++ex) {
            const uint32_t len = kLenBase[li] + ex;
            t.len_code[len] = static_cast<uint16_t>(rc | (ex << clen));
            t.len_bits[len] = static_cast<uint8_t>(clen + static_cast<int>(eb));
        }
    }
    for (uint32_t di = 0; di < 30; ++di) t.dist_rev[di] = static_cast<uint8_t>(rev_bits(di, 5));
    return t;
}

constexpr FixedTables kFixed = make_fixed_tables();

struct BitWriter {
    std::vector<uint8_t>& out;
    uint64_t buf = 0;
    int bits = 0;

    void put(uint32_t code, int n) {
        buf |= static_cast<uint64_t>(code) << bits;
        bits += n;
        if (bits >= 32) {
            const size_t at = out.size();
            out.resize(at + 4);
            const uint32_t lo = static_cast<uint32_t>(buf);
            std::memcpy(out.data() + at, &lo, 4);
            buf >>= 32;
            bits -= 32;
        }
    }

    void flush() {
        while (bits > 0) {
            out.push_back(static_cast<uint8_t>(buf & 0xFFu));
            buf >>= 8;
            bits -= 8;
        }
    }
};

inline uint32_t hash3(const uint8_t* p) noexcept {
    constexpr uint32_t kHashBits = 14;
    const uint32_t v = static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16);
    return (v * 0x1E35A7BDu) >> (32u - kHashBits);
}

inline size_t extend_match(const uint8_t* a, const uint8_t* b, size_t max_len) noexcept {
    size_t n = 0;
    while (n + 8 <= max_len) {
        uint64_t wa = 0, wb = 0;
        std::memcpy(&wa, a + n, 8);
        std::memcpy(&wb, b + n, 8);
        const uint64_t diff = wa ^ wb;
        if (diff != 0) return n + static_cast<size_t>(std::countr_zero(diff) >> 3);
        n += 8;
    }
    while (n < max_len && a[n] == b[n]) ++n;
    return n;
}

void write_stored_zlib_payload(std::vector<uint8_t>& z, std::span<const uint8_t> raw, uint32_t adler) {
    z.clear();
    z.reserve(static_cast<size_t>(stored_zlib_size(raw.size())));
    z.push_back(0x78);
    z.push_back(0x01);
    size_t pos = 0;
    do {
        const size_t n = std::min<size_t>(65535, raw.size() - pos);
        put_stored_block_header(z, n, pos + n == raw.size());
        z.insert(z.end(), raw.begin() + static_cast<std::ptrdiff_t>(pos), raw.begin() + static_cast<std::ptrdiff_t>(pos + n));
        pos += n;
    } while (pos < raw.size());
    put_be32(z, adler);
}

std::vector<uint8_t> compress_zlib_fixed(std::span<const uint8_t> raw, size_t row_bytes, uint32_t adler) {
    const size_t n = raw.size();
    const size_t stored_z = static_cast<size_t>(stored_zlib_size(n));
    const size_t stored_before_adler = stored_z - 4;

    std::vector<uint8_t> z;
    z.reserve(std::min<size_t>(stored_z, std::max<size_t>(n / 3 + 64, 1024)));
    z.push_back(0x78);
    z.push_back(0x01);

    BitWriter bw{z};
    bw.put(0b011u, 3);  // BFINAL = 1, BTYPE = 01 (fixed Huffman)

    constexpr uint32_t kHashSize = 1u << 14;
    constexpr uint32_t kNoPos = 0xFFFFFFFFu;
    struct Bucket {
        uint32_t p0 = kNoPos;
        uint32_t p1 = kNoPos;
    };
    std::vector<Bucket> table(kHashSize);

    const uint8_t* data = raw.data();
    size_t pos = 0;
    bool fell_back = false;
    while (pos + 3 <= n) {
        if (z.size() >= stored_before_adler) {
            fell_back = true;
            break;
        }
        Bucket& bk = table[hash3(data + pos)];
        const uint32_t c0 = bk.p0;
        const uint32_t c1 = bk.p1;
        bk.p1 = c0;
        bk.p0 = static_cast<uint32_t>(pos);

        const size_t max_len = std::min<size_t>(258, n - pos);
        size_t best_len = 0;
        size_t best_dist = 0;
        auto try_cand = [&](uint32_t cand) {
            if (cand == kNoPos || best_len == max_len) return;
            const size_t dist = pos - cand;
            if (dist == 0 || dist > 32768) return;
            const uint8_t* a = data + cand;
            const uint8_t* b = data + pos;
            if (a[0] != b[0] || a[1] != b[1] || a[2] != b[2]) return;
            if (best_len >= 3 && a[best_len] != b[best_len]) return;
            const size_t mlen = 3 + extend_match(a + 3, b + 3, max_len - 3);
            if (mlen > best_len && (mlen >= 4 || dist <= 4096)) {
                best_len = mlen;
                best_dist = dist;
            }
        };

        try_cand(c0);
        if (best_len < 64) try_cand(c1);
        if (best_len < 32 && pos >= row_bytes && row_bytes <= 32768) {
            try_cand(static_cast<uint32_t>(pos - row_bytes));
        }

        if (best_len >= 3) {
            bw.put(kFixed.len_code[best_len], kFixed.len_bits[best_len]);
            const uint32_t d = static_cast<uint32_t>(best_dist - 1);
            if (d < 4) {
                bw.put(kFixed.dist_rev[d], 5);
            } else {
                const unsigned msb = 31u - static_cast<unsigned>(std::countl_zero(d));
                const unsigned extra_bits = msb - 1u;
                const uint32_t di = (msb << 1) | ((d >> extra_bits) & 1u);
                const uint32_t extra_val = d & ((1u << extra_bits) - 1u);
                bw.put(static_cast<uint32_t>(kFixed.dist_rev[di]) | (extra_val << 5), static_cast<int>(5u + extra_bits));
            }
            const size_t next = pos + best_len;
            if (next + 1 < n) {
                const uint32_t tail = static_cast<uint32_t>(next - 1);
                Bucket& tbk = table[hash3(data + tail)];
                tbk.p1 = tbk.p0;
                tbk.p0 = tail;
            }
            pos = next;
        } else {
            const uint8_t lit = data[pos++];
            bw.put(kFixed.lit_code[lit], kFixed.lit_len[lit]);
        }
    }

    if (!fell_back) {
        while (pos < n) {
            const uint8_t lit = data[pos++];
            bw.put(kFixed.lit_code[lit], kFixed.lit_len[lit]);
        }
        bw.put(0u, 7);  // End-of-block symbol 256 (0000000)
        bw.flush();
        if (z.size() >= stored_before_adler) fell_back = true;
    }

    if (fell_back) {
        write_stored_zlib_payload(z, raw, adler);
    } else {
        put_be32(z, adler);
    }
    return z;
}

}  // namespace

uint32_t adler32(std::span<const uint8_t> bytes, uint32_t adler) {
    constexpr uint32_t kMod = 65521u;
    constexpr size_t kNMax = 5552;  // largest n where 255*n*(n+1)/2 + (n+1)*(kMod-1) <= UINT32_MAX
    uint32_t a = (adler & 0xFFFFu) % kMod;
    uint32_t b = (adler >> 16) % kMod;
    const uint8_t* p = bytes.data();
    size_t len = bytes.size();
    while (len > 0) {
        size_t chunk = std::min(len, kNMax);
        len -= chunk;
        while (chunk >= 8) {
            a += p[0]; b += a;
            a += p[1]; b += a;
            a += p[2]; b += a;
            a += p[3]; b += a;
            a += p[4]; b += a;
            a += p[5]; b += a;
            a += p[6]; b += a;
            a += p[7]; b += a;
            p += 8;
            chunk -= 8;
        }
        while (chunk-- > 0) {
            a += *p++;
            b += a;
        }
        a %= kMod;
        b %= kMod;
    }
    return (b << 16) | a;
}

std::vector<uint8_t> encode_png_rgba(uint32_t w, uint32_t h, std::span<const uint8_t> rgba) {
    std::vector<uint8_t> out;
    if (!valid_rgba_input(w, h, rgba)) return out;

    const size_t row = static_cast<size_t>(w) * 4;
    const uint64_t raw_size_u64 = (static_cast<uint64_t>(row) + 1) * h;
    const uint64_t z_size_u64 = stored_zlib_size(raw_size_u64);
    if (z_size_u64 > 0xFFFFFFFFull) return out;

    out.reserve(static_cast<size_t>(8 + 25 + 12 + z_size_u64 + 12));
    out.insert(out.end(), kPngSig, kPngSig + 8);
    put_ihdr(out, w, h, 6);  // RGBA

    // Stream stored zlib blocks directly into IDAT so large captures avoid extra full-frame copies.
    put_be32(out, static_cast<uint32_t>(z_size_u64));
    const size_t idat_type_start = out.size();
    static constexpr char kIdat[4] = {'I', 'D', 'A', 'T'};
    out.insert(out.end(), kIdat, kIdat + 4);
    out.push_back(0x78);  // CMF: deflate, 32K window
    out.push_back(0x01);  // FLG: check bits (0x7801 % 31 == 0)

    size_t raw_rem = static_cast<size_t>(raw_size_u64);
    size_t block_rem = 0;
    uint32_t adler = 1;
    auto emit_raw = [&](const uint8_t* ptr, size_t len) {
        adler = adler32({ptr, len}, adler);
        while (len > 0) {
            if (block_rem == 0) {
                const size_t n = std::min<size_t>(65535, raw_rem);
                put_stored_block_header(out, n, n == raw_rem);
                block_rem = n;
            }
            const size_t take = std::min(len, block_rem);
            out.insert(out.end(), ptr, ptr + take);
            ptr += take;
            len -= take;
            block_rem -= take;
            raw_rem -= take;
        }
    };
    const uint8_t filter_none = 0;
    for (uint32_t y = 0; y < h; ++y) {
        emit_raw(&filter_none, 1);
        emit_raw(rgba.data() + static_cast<size_t>(y) * row, row);
    }
    put_be32(out, adler);
    put_be32(out, png_crc32(out.data() + idat_type_start, out.size() - idat_type_start));
    put_chunk(out, "IEND", {});
    return out;
}

bool write_png_rgba(const std::string& path, uint32_t w, uint32_t h, std::span<const uint8_t> rgba) {
    return write_png_file(path, encode_png_rgba(w, h, rgba));
}

std::vector<uint8_t> encode_png_rgb_from_rgba(uint32_t w, uint32_t h, std::span<const uint8_t> rgba) {
    std::vector<uint8_t> out;
    if (!valid_rgba_input(w, h, rgba)) return out;

    const size_t stride = static_cast<size_t>(w) * 3;
    const size_t row_bytes = stride + 1;
    const uint64_t raw_size_u64 = static_cast<uint64_t>(row_bytes) * h;
    if (stored_zlib_size(raw_size_u64) > 0xFFFFFFFFull) return out;

    std::vector<uint8_t> raw(static_cast<size_t>(raw_size_u64));
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t* src = rgba.data() + static_cast<size_t>(y) * w * 4;
        uint8_t* dst = raw.data() + static_cast<size_t>(y) * row_bytes;
        dst[0] = 1;  // PNG Sub filter
        uint8_t pr = 0, pg = 0, pb = 0;
        uint8_t* out_p = dst + 1;
        for (uint32_t x = 0; x < w; ++x) {
            const uint8_t r = src[0], g = src[1], b = src[2];
            out_p[0] = static_cast<uint8_t>(r - pr);
            out_p[1] = static_cast<uint8_t>(g - pg);
            out_p[2] = static_cast<uint8_t>(b - pb);
            pr = r;
            pg = g;
            pb = b;
            src += 4;
            out_p += 3;
        }
    }

    const uint32_t adler = adler32(raw);
    const std::vector<uint8_t> z = compress_zlib_fixed(raw, row_bytes, adler);

    out.reserve(8 + 25 + 12 + z.size() + 12);
    out.insert(out.end(), kPngSig, kPngSig + 8);
    put_ihdr(out, w, h, 2);  // RGB
    put_chunk(out, "IDAT", z);
    put_chunk(out, "IEND", {});
    return out;
}

bool write_png_rgb_from_rgba(const std::string& path, uint32_t w, uint32_t h, std::span<const uint8_t> rgba) {
    return write_png_file(path, encode_png_rgb_from_rgba(w, h, rgba));
}

}  // namespace alamo::render
