#include "mip_filter.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>

namespace alamo::assets::detail {

namespace {

// ---- per-channel formats -----------------------------------------------------------------------

struct Unorm8 {
    using Stored = std::uint8_t;
    static std::uint8_t mean(const std::uint8_t* v, std::uint32_t n) {
        std::uint32_t sum = 0;
        for (std::uint32_t i = 0; i < n; ++i) sum += v[i];
        return static_cast<std::uint8_t>((sum + n / 2) / n);
    }
};

struct Snorm8 {  // signed mean, rounded half away from zero
    using Stored = std::int8_t;
    static std::int8_t mean(const std::int8_t* v, std::uint32_t n) {
        const std::int32_t sn = static_cast<std::int32_t>(n);
        std::int32_t sum = 0;
        for (std::uint32_t i = 0; i < n; ++i) sum += v[i];
        return static_cast<std::int8_t>(sum >= 0 ? (sum + sn / 2) / sn : -((-sum + sn / 2) / sn));
    }
};

struct Float32 {
    using Stored = float;
    static float mean(const float* v, std::uint32_t n) {
        float sum = 0;
        for (std::uint32_t i = 0; i < n; ++i) sum += v[i];
        return sum / static_cast<float>(n);
    }
};

float half_to_float(std::uint16_t h) {
    const std::uint32_t sign = std::uint32_t(h & 0x8000u) << 16, exponent = (h >> 10) & 0x1Fu, mantissa = h & 0x3FFu;
    if (exponent == 0) {  // zero and subnormals: mantissa * 2^-24
        const float f = static_cast<float>(mantissa) * 0x1p-24f;
        return sign ? -f : f;
    }
    const std::uint32_t e = exponent == 31 ? 255u : exponent + 112u;
    return std::bit_cast<float>(sign | (e << 23) | (mantissa << 13));
}

std::uint16_t float_to_half(float f) {  // round to nearest, ties to even
    const std::uint32_t bits = std::bit_cast<std::uint32_t>(f), sign = (bits >> 16) & 0x8000u, mag = bits & 0x7FFFFFFFu;
    if (mag > 0x7F800000u) return static_cast<std::uint16_t>(sign | 0x7E00u);
    if (mag >= 0x477FF000u) return static_cast<std::uint16_t>(sign | 0x7C00u);  // rounds past 65504
    if (mag < 0x38800000u)  // subnormal half: the integer nearest to |f| * 2^24
        return static_cast<std::uint16_t>(sign | static_cast<std::uint32_t>(std::lrint(std::bit_cast<float>(mag) * 0x1p24f)));
    const std::uint32_t rebased = mag - (112u << 23), rest = rebased & 0x1FFFu;
    std::uint32_t h = rebased >> 13;
    if (rest > 0x1000u || (rest == 0x1000u && (h & 1u))) ++h;
    return static_cast<std::uint16_t>(sign | h);
}

struct Half16 {
    using Stored = std::uint16_t;
    static std::uint16_t mean(const std::uint16_t* v, std::uint32_t n) {
        std::array<float, 4> f{};
        for (std::uint32_t i = 0; i < n; ++i) f[i] = half_to_float(v[i]);
        return float_to_half(Float32::mean(f.data(), n));
    }
};

template <typename Channel>
void downsample_channels(const std::uint8_t* src, std::uint32_t sw, std::uint32_t sh, std::size_t channels, std::uint8_t* dst) {
    using Stored = typename Channel::Stored;
    const std::uint32_t dw = std::max(1u, sw >> 1), dh = std::max(1u, sh >> 1);
    const std::uint32_t nx = sw > 1 ? 2u : 1u, ny = sh > 1 ? 2u : 1u;
    for (std::uint32_t y = 0; y < dh; ++y)
        for (std::uint32_t x = 0; x < dw; ++x)
            for (std::size_t c = 0; c < channels; ++c) {
                std::array<Stored, 4> v{};
                std::uint32_t n = 0;
                for (std::uint32_t j = 0; j < ny; ++j)
                    for (std::uint32_t i = 0; i < nx; ++i) {
                        const std::size_t texel = std::size_t(y * ny + j) * sw + (x * nx + i);
                        std::memcpy(&v[n++], src + (texel * channels + c) * sizeof(Stored), sizeof(Stored));
                    }
                const Stored out = Channel::mean(v.data(), n);
                std::memcpy(dst + ((std::size_t(y) * dw + x) * channels + c) * sizeof(Stored), &out, sizeof(Stored));
            }
}

// ---- block-compressed formats --------------------------------------------------------------------

using Texel = std::array<std::uint8_t, 4>;   // R, G, B, A
using Block = std::array<Texel, 16>;         // 4x4, row by row
using Colour = std::array<int, 3>;

std::uint16_t read16(const std::uint8_t* b) { return static_cast<std::uint16_t>(b[0] | (b[1] << 8)); }
void write16(std::uint8_t* b, std::uint32_t v) {
    b[0] = static_cast<std::uint8_t>(v & 0xFFu);
    b[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
}

Colour expand565(std::uint32_t c) {
    const int r = static_cast<int>(c >> 11) & 31, g = static_cast<int>(c >> 5) & 63, b = static_cast<int>(c) & 31;
    return {(r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)};
}

std::uint32_t pack565(const std::array<float, 3>& c) {
    const auto q = [](float v, float max) {
        return static_cast<std::uint32_t>(std::clamp(v, 0.0f, 255.0f) * (max / 255.0f) + 0.5f);
    };
    return (q(c[0], 31.0f) << 11) | (q(c[1], 63.0f) << 5) | q(c[2], 31.0f);
}

// The colours of indices 0..3. `three` is BC1's c0 <= c1 mode: two endpoints, their mean, and transparent black.
std::array<Colour, 4> colour_palette(std::uint32_t c0, std::uint32_t c1, bool three) {
    std::array<Colour, 4> p{expand565(c0), expand565(c1), Colour{}, Colour{}};
    for (std::size_t k = 0; k < 3; ++k) {
        p[2][k] = three ? (p[0][k] + p[1][k] + 1) / 2 : (2 * p[0][k] + p[1][k] + 1) / 3;
        p[3][k] = three ? 0 : (p[0][k] + 2 * p[1][k] + 1) / 3;
    }
    return p;
}

void decode_colour(const std::uint8_t* b, bool bc1, Block& out) {
    const std::uint32_t c0 = read16(b), c1 = read16(b + 2);
    const bool three = bc1 && c0 <= c1;
    const auto palette = colour_palette(c0, c1, three);
    for (std::size_t i = 0; i < 16; ++i) {
        const std::size_t index = (b[4 + i / 4] >> (2 * (i % 4))) & 3u;
        for (std::size_t k = 0; k < 3; ++k) out[i][k] = static_cast<std::uint8_t>(palette[index][k]);
        out[i][3] = three && index == 3 ? 0 : 255;
    }
}

// The 8 values of a BC3 alpha block: a0 > a1 interpolates six, otherwise four plus 0 and 255.
std::array<int, 8> alpha_palette(int a0, int a1) {
    std::array<int, 8> p{a0, a1, 0, 0, 0, 0, 0, 255};
    const int steps = a0 > a1 ? 7 : 5;
    for (int i = 1; i < steps; ++i) p[static_cast<std::size_t>(i) + 1] = ((steps - i) * a0 + i * a1 + steps / 2) / steps;
    return p;
}

void decode_block(TextureFormat format, const std::uint8_t* b, Block& out) {
    if (format == TextureFormat::BC1_RGBA) {
        decode_colour(b, true, out);
        return;
    }
    decode_colour(b + 8, false, out);
    if (format == TextureFormat::BC2) {
        for (std::size_t i = 0; i < 16; ++i)
            out[i][3] = static_cast<std::uint8_t>(((b[i / 2] >> (4 * (i % 2))) & 15u) * 17u);
        return;
    }
    const auto palette = alpha_palette(b[0], b[1]);
    std::uint64_t bits = 0;
    for (std::size_t i = 0; i < 6; ++i) bits |= std::uint64_t(b[2 + i]) << (8 * i);
    for (std::size_t i = 0; i < 16; ++i) out[i][3] = static_cast<std::uint8_t>(palette[(bits >> (3 * i)) & 7u]);
}

struct ColourFit {
    std::uint32_t c0 = 0, c1 = 0;
    std::array<std::uint8_t, 16> index{};
    int error = std::numeric_limits<int>::max();
};

// The nearest palette entry for every texel with opaque[i]; the others get index 3 (transparent, `three` only).
ColourFit fit_indices(const Block& px, const std::array<bool, 16>& opaque, std::uint32_t c0, std::uint32_t c1, bool three) {
    if (three ? c0 > c1 : c0 < c1) std::swap(c0, c1);
    ColourFit f;
    f.c0 = c0;
    f.c1 = c1;
    f.error = 0;
    const auto palette = colour_palette(c0, c1, three);
    // Equal endpoints read as the three-colour mode in BC1, where index 3 is transparent.
    const std::size_t usable = c0 == c1 ? 1 : three ? 3 : 4;
    for (std::size_t i = 0; i < 16; ++i) {
        if (!opaque[i]) {
            f.index[i] = 3;
            continue;
        }
        int best = std::numeric_limits<int>::max();
        for (std::size_t p = 0; p < usable; ++p) {
            int d = 0;
            for (std::size_t k = 0; k < 3; ++k) d += (px[i][k] - palette[p][k]) * (px[i][k] - palette[p][k]);
            if (d < best) {
                best = d;
                f.index[i] = static_cast<std::uint8_t>(p);
            }
        }
        f.error += best;
    }
    return f;
}

// Endpoints from the extremes along the principal axis of the block's colours, then one least-squares pass over the
// indices they give.
void encode_colour(const Block& px, bool bc1, std::uint8_t* out) {
    std::array<bool, 16> opaque{};
    std::array<float, 3> mean{};
    int count = 0;
    for (std::size_t i = 0; i < 16; ++i) {
        opaque[i] = !bc1 || px[i][3] >= 128;
        if (!opaque[i]) continue;
        ++count;
        for (std::size_t k = 0; k < 3; ++k) mean[k] += px[i][k];
    }
    if (count == 0) {  // fully transparent
        write16(out, 0);
        write16(out + 2, 0xFFFF);
        std::memset(out + 4, 0xFF, 4);
        return;
    }
    const bool three = count < 16;
    for (float& m : mean) m /= static_cast<float>(count);

    std::array<std::array<float, 3>, 3> cov{};
    for (std::size_t i = 0; i < 16; ++i) {
        if (!opaque[i]) continue;
        const std::array<float, 3> d{px[i][0] - mean[0], px[i][1] - mean[1], px[i][2] - mean[2]};
        for (std::size_t a = 0; a < 3; ++a)
            for (std::size_t b = 0; b < 3; ++b) cov[a][b] += d[a] * d[b];
    }
    // Each squaring makes the principal axis stand out more; every row then points along it, the one with the largest
    // diagonal most exactly.
    const auto widest = [&cov] {
        std::size_t w = 0;
        for (std::size_t k = 1; k < 3; ++k)
            if (cov[k][k] > cov[w][w]) w = k;
        return w;
    };
    for (int pass = 0; pass < 3; ++pass) {
        const float scale = cov[widest()][widest()];  // no entry of a covariance matrix is larger
        if (scale <= 0.0f) break;
        std::array<std::array<float, 3>, 3> squared{};
        for (std::size_t a = 0; a < 3; ++a)
            for (std::size_t b = 0; b < 3; ++b)
                for (std::size_t k = 0; k < 3; ++k) squared[a][b] += (cov[a][k] / scale) * (cov[k][b] / scale);
        cov = squared;
    }
    const std::array<float, 3> axis = cov[widest()];
    std::array<float, 3> lo = mean, hi = mean;
    float lo_at = std::numeric_limits<float>::max(), hi_at = std::numeric_limits<float>::lowest();
    for (std::size_t i = 0; i < 16; ++i) {
        if (!opaque[i]) continue;
        const std::array<float, 3> c{float(px[i][0]), float(px[i][1]), float(px[i][2])};
        const float at = c[0] * axis[0] + c[1] * axis[1] + c[2] * axis[2];
        if (at < lo_at) lo_at = at, lo = c;
        if (at > hi_at) hi_at = at, hi = c;
    }
    ColourFit best = fit_indices(px, opaque, pack565(hi), pack565(lo), three);
    if (best.error > 0 && best.c0 != best.c1) {
        static constexpr std::array<float, 4> kFour{1.0f, 0.0f, 2.0f / 3.0f, 1.0f / 3.0f}, kThree{1.0f, 0.0f, 0.5f, 0.0f};
        float aa = 0, ab = 0, bb = 0;
        std::array<float, 3> ax{}, bx{};
        for (std::size_t i = 0; i < 16; ++i) {
            if (!opaque[i]) continue;
            const float a = (three ? kThree : kFour)[best.index[i]], b = 1.0f - a;
            aa += a * a;
            ab += a * b;
            bb += b * b;
            for (std::size_t k = 0; k < 3; ++k) {
                ax[k] += a * px[i][k];
                bx[k] += b * px[i][k];
            }
        }
        const float det = aa * bb - ab * ab;
        if (det > 1e-3f) {
            std::array<float, 3> e0{}, e1{};
            for (std::size_t k = 0; k < 3; ++k) {
                e0[k] = (ax[k] * bb - bx[k] * ab) / det;
                e1[k] = (bx[k] * aa - ax[k] * ab) / det;
            }
            const ColourFit refined = fit_indices(px, opaque, pack565(e0), pack565(e1), three);
            if (refined.error < best.error) best = refined;
        }
    }
    write16(out, best.c0);
    write16(out + 2, best.c1);
    for (std::size_t row = 0; row < 4; ++row) {
        std::uint32_t bits = 0;
        for (std::size_t x = 0; x < 4; ++x) bits |= std::uint32_t(best.index[row * 4 + x]) << (2 * x);
        out[4 + row] = static_cast<std::uint8_t>(bits);
    }
}

void encode_block(TextureFormat format, const Block& px, std::uint8_t* out) {
    if (format == TextureFormat::BC1_RGBA) {
        encode_colour(px, true, out);
        return;
    }
    encode_colour(px, false, out + 8);
    if (format == TextureFormat::BC2) {
        for (std::size_t i = 0; i < 8; ++i) {
            const auto four_bits = [](std::uint32_t a) { return (a * 15u + 127u) / 255u; };
            out[i] = static_cast<std::uint8_t>(four_bits(px[i * 2][3]) | (four_bits(px[i * 2 + 1][3]) << 4));
        }
        return;
    }
    int lo = 255, hi = 0;
    for (const Texel& t : px) {
        lo = std::min<int>(lo, t[3]);
        hi = std::max<int>(hi, t[3]);
    }
    const auto palette = alpha_palette(hi, lo);
    std::uint64_t bits = 0;
    for (std::size_t i = 0; i < 16 && hi != lo; ++i) {
        std::size_t best = 0;
        for (std::size_t p = 1; p < 8; ++p)
            if (std::abs(px[i][3] - palette[p]) < std::abs(px[i][3] - palette[best])) best = p;
        bits |= std::uint64_t(best) << (3 * i);
    }
    out[0] = static_cast<std::uint8_t>(hi);
    out[1] = static_cast<std::uint8_t>(lo);
    for (std::size_t i = 0; i < 6; ++i) out[2 + i] = static_cast<std::uint8_t>((bits >> (8 * i)) & 0xFFu);
}

void downsample_blocks(TextureFormat format, const std::uint8_t* src, std::uint32_t sw, std::uint32_t sh, std::uint8_t* dst) {
    const std::size_t block_size = format == TextureFormat::BC1_RGBA ? 8 : 16;
    const std::uint32_t dw = std::max(1u, sw >> 1), dh = std::max(1u, sh >> 1);
    const std::uint32_t nx = sw > 1 ? 2u : 1u, ny = sh > 1 ? 2u : 1u, n = nx * ny;
    const std::uint32_t src_across = (sw + 3) / 4, src_down = (sh + 3) / 4;
    for (std::uint32_t by = 0; by < (dh + 3) / 4; ++by)
        for (std::uint32_t bx = 0; bx < (dw + 3) / 4; ++bx, dst += block_size) {
            // The up to 2x2 source blocks this one covers.
            std::array<Block, 4> from{};
            for (std::uint32_t j = 0; j < 2; ++j)
                for (std::uint32_t i = 0; i < 2; ++i) {
                    const std::uint32_t x = bx * 2 + i, y = by * 2 + j;
                    if (x < src_across && y < src_down)
                        decode_block(format, src + (std::size_t(y) * src_across + x) * block_size, from[j * 2 + i]);
                }
            const std::uint32_t w = std::min(4u, dw - bx * 4), h = std::min(4u, dh - by * 4);
            Block to{};
            for (std::uint32_t y = 0; y < 4; ++y)
                for (std::uint32_t x = 0; x < 4; ++x) {
                    // Texels past the level's edge repeat the last one, so they do not pull the endpoints away.
                    const std::uint32_t tx = std::min(x, w - 1) * nx, ty = std::min(y, h - 1) * ny;
                    std::array<std::uint32_t, 4> sum{};
                    for (std::uint32_t j = 0; j < ny; ++j)
                        for (std::uint32_t i = 0; i < nx; ++i) {
                            const std::uint32_t px = tx + i, py = ty + j;
                            const Texel& t = from[(py / 4) * 2 + px / 4][(py % 4) * 4 + px % 4];
                            for (std::size_t c = 0; c < 4; ++c) sum[c] += t[c];
                        }
                    for (std::size_t c = 0; c < 4; ++c) to[y * 4 + x][c] = static_cast<std::uint8_t>((sum[c] + n / 2) / n);
                }
            encode_block(format, to, dst);
        }
}

}  // namespace

void downsample_level(TextureFormat format, const std::uint8_t* src, std::uint32_t sw, std::uint32_t sh, std::uint8_t* dst) {
    switch (format) {
        case TextureFormat::RGBA8:
        case TextureFormat::BGRA8: downsample_channels<Unorm8>(src, sw, sh, 4, dst); return;
        case TextureFormat::R8G8: downsample_channels<Unorm8>(src, sw, sh, 2, dst); return;
        case TextureFormat::R8: downsample_channels<Unorm8>(src, sw, sh, 1, dst); return;
        case TextureFormat::R8G8_SNORM: downsample_channels<Snorm8>(src, sw, sh, 2, dst); return;
        case TextureFormat::RGBA8_SNORM: downsample_channels<Snorm8>(src, sw, sh, 4, dst); return;
        case TextureFormat::RGBA16F: downsample_channels<Half16>(src, sw, sh, 4, dst); return;
        case TextureFormat::RGBA32F: downsample_channels<Float32>(src, sw, sh, 4, dst); return;
        case TextureFormat::BC1_RGBA:
        case TextureFormat::BC2:
        case TextureFormat::BC3: downsample_blocks(format, src, sw, sh, dst); return;
        case TextureFormat::Unknown: return;
    }
}

}  // namespace alamo::assets::detail
