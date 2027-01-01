// ab_tool diff: RGB errors in byte units and windowed luma SSIM, directly on capture pixels.
#include "ab_diff.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstring>
#include <exception>
#include <filesystem>
#include <functional>
#include <future>
#include <iomanip>
#include <iostream>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>

#include "alamo/assets/texture.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/core/json.hpp"
#include "alamo/core/json_text.hpp"
#include "alamo/render/png.hpp"

namespace {

constexpr uint32_t kTileSide = 192;
constexpr uint32_t kMaxWorkers = 8;
constexpr uint64_t kParallelPixelThreshold = 65536;
constexpr size_t kMaxBatchCacheBytes = 512ull << 20;

struct HeatLut {
    uint8_t rgb[256][3];
    constexpr HeatLut() : rgb{} {
        for (int d = 0; d < 256; ++d) {
            // Black through red and yellow to white.
            rgb[d][0] = static_cast<uint8_t>(std::clamp(12 * d, 0, 255));
            rgb[d][1] = static_cast<uint8_t>(std::clamp(12 * d - 255, 0, 255));
            rgb[d][2] = static_cast<uint8_t>(std::clamp(12 * d - 510, 0, 255));
        }
    }
};

constexpr HeatLut kHeatLut{};

uint32_t default_workers() {
    return std::min(kMaxWorkers, std::max(1u, std::thread::hardware_concurrency()));
}

// Execute `count` items split evenly across up to `max_workers` threads (calling thread runs strip 0).
template <class Fn>
void parallel_strips(uint32_t count, uint32_t max_workers, Fn&& fn) {
    const uint32_t workers = std::min(count, std::max(1u, max_workers));
    if (workers <= 1) {
        fn(0u, 0u, count);
        return;
    }
    std::mutex error_mutex;
    std::exception_ptr first_error;
    auto record_error = [&] {
        std::lock_guard<std::mutex> lock(error_mutex);
        if (!first_error) first_error = std::current_exception();
    };
    {
        std::vector<std::jthread> threads;
        threads.reserve(workers - 1);
        for (uint32_t w = 1; w < workers; ++w) {
            const uint32_t begin = static_cast<uint32_t>(uint64_t(w) * count / workers);
            const uint32_t end = static_cast<uint32_t>(uint64_t(w + 1) * count / workers);
            threads.emplace_back([&, w, begin, end] {
                try {
                    fn(w, begin, end);
                } catch (...) {
                    record_error();
                }
            });
        }
        try {
            const uint32_t end0 = static_cast<uint32_t>(uint64_t(count) / workers);
            fn(0u, 0u, end0);
        } catch (...) {
            record_error();
        }
    }
    if (first_error) std::rethrow_exception(first_error);
}

void run_tasks(std::vector<std::function<void()>>& tasks) {
    if (tasks.empty()) return;
    if (tasks.size() == 1) {
        tasks[0]();
        return;
    }
    const uint32_t count = static_cast<uint32_t>(tasks.size());
    parallel_strips(count, std::min(count, default_workers()), [&](uint32_t, uint32_t begin, uint32_t end) {
        for (uint32_t i = begin; i < end; ++i) tasks[i]();
    });
}

AbImage canvas(uint32_t w, uint32_t h) {
    return {w, h, std::vector<uint8_t>(size_t(w) * h * 4, 255)};
}

// Output-only black image (write_png_rgb_from_rgba and ab_preview read RGB only, ignoring alpha).
AbImage black_canvas(uint32_t w, uint32_t h) {
    return {w, h, std::vector<uint8_t>(size_t(w) * h * 4, 0)};
}

std::pair<uint32_t, uint32_t> preview_dims(uint32_t width, uint32_t height, uint32_t target_width) {
    if (width <= target_width) return {width, height};
    const uint32_t rows = std::max(1u, static_cast<uint32_t>((uint64_t(height) * target_width + width / 2) / width));
    return {target_width, rows};
}

void check_no_overwrite(const std::string& path, std::span<const std::string> inputs) {
    const auto output = alamo::long_path(alamo::path_from_utf8(path));
    if (std::filesystem::exists(output)) {
        for (const auto& input : inputs) {
            if (std::filesystem::equivalent(output, alamo::long_path(alamo::path_from_utf8(input))))
                throw std::invalid_argument("refusing to overwrite input " + input);
        }
    }
}

void write_png_checked(const std::string& path, const AbImage& image) {
    if (!alamo::render::write_png_rgb_from_rgba(path, image.width, image.height, image.rgba))
        throw std::runtime_error("cannot write " + path);
}

void save(const std::string& path, const AbImage& image, std::span<const std::string> inputs) {
    check_no_overwrite(path, inputs);
    write_png_checked(path, image);
}

AbImage load(const std::string& path) {
    std::vector<uint8_t> file;
    if (!alamo::read_host_file(path, file)) throw std::runtime_error("cannot read " + path);
    alamo::assets::TextureAsset texture;
    std::string error;
    if (!alamo::assets::decode_png_no_mips(std::move(file), texture, &error))
        throw std::runtime_error(path + ": " + error);
    // The texture decoder returns BGRA. Captures compare displayed RGB, ignoring alpha.
    const size_t bytes = size_t(texture.width) * texture.height * 4;
    texture.data.resize(bytes);
    uint8_t* p = texture.data.data();
    for (size_t i = 0; i < bytes; i += 4) {
        std::swap(p[i], p[i + 2]);
        p[i + 3] = 255;
    }
    return {texture.width, texture.height, std::move(texture.data)};
}

struct Rect {
    uint32_t x, y, width, height;
};

double luma(const uint8_t* p) {
    return 0.299 * p[0] + 0.587 * p[1] + 0.114 * p[2];
}

// Non-overlapping 8x8 windows, clipped to the ROI. Weight edge windows by their pixel count.
struct Window {
    double a = 0, b = 0, aa = 0, bb = 0, ab = 0, n = 0;

    void add(double x, double y) {
        a += x;
        b += y;
        aa += x * x;
        bb += y * y;
        ab += x * y;
        ++n;
    }

    double ssim() const {
        constexpr double c1 = 2.55 * 2.55, c2 = 7.65 * 7.65;
        const double x = a / n, y = b / n;
        const double variance = (aa / n - x * x) + (bb / n - y * y);
        const double covariance = ab / n - x * y;
        return ((2 * x * y + c1) / (x * x + y * y + c1)) * ((2 * covariance + c2) / (variance + c2));
    }
};

struct Metrics {
    uint64_t absolute = 0;
    uint64_t squared = 0;
    uint32_t changed = 0;
    uint32_t peak = 0;
    double ssim_sum = 0;
    uint64_t pixels = 0;
    double worst_tile_mae = 0;
    double worst_tile_pct_above = 0;
    uint32_t p95_delta = 0;
    uint32_t p99_delta = 0;
    std::array<double, 3> bias_rgb{0, 0, 0};
    double bias_luma = 0;
};

Metrics zero_metrics(uint64_t pixels) {
    Metrics m;
    m.ssim_sum = static_cast<double>(pixels);
    m.pixels = pixels;
    return m;
}

void write_metrics(std::ostream& out, const Metrics& m, bool full) {
    const double pixels = static_cast<double>(m.pixels);
    out << "{\"mae\":" << static_cast<double>(m.absolute) / (pixels * 3)
        << ",\"rmse\":" << std::sqrt(static_cast<double>(m.squared) / (pixels * 3))
        << ",\"max_delta\":" << m.peak << ",\"pct_above\":" << 100.0 * m.changed / pixels
        << ",\"ssim\":" << m.ssim_sum / pixels;
    if (full) {
        out << ",\"worst_tile_mae\":" << m.worst_tile_mae
            << ",\"worst_tile_pct_above\":" << m.worst_tile_pct_above
            << ",\"p95_delta\":" << m.p95_delta
            << ",\"p99_delta\":" << m.p99_delta
            << ",\"bias_rgb\":[" << m.bias_rgb[0] << ',' << m.bias_rgb[1] << ',' << m.bias_rgb[2] << ']'
            << ",\"bias_luma\":" << m.bias_luma;
    }
    out << '}';
}

struct Tile {
    uint32_t x0 = UINT32_MAX, y0 = UINT32_MAX, x1 = 0, y1 = 0;
    int score = 0;
    uint64_t absolute = 0;
    uint32_t changed = 0;

    void include(uint32_t x, uint32_t y, int delta) {
        x0 = std::min(x0, x);
        x1 = std::max(x1, x + 1);
        y0 = std::min(y0, y);
        y1 = std::max(y1, y + 1);
        score += delta;
    }

    void merge(const Tile& other) {
        absolute += other.absolute;
        changed += other.changed;
        if (!other.score) return;
        x0 = std::min(x0, other.x0);
        x1 = std::max(x1, other.x1);
        y0 = std::min(y0, other.y0);
        y1 = std::max(y1, other.y1);
        score += other.score;
    }

    Rect bounds() const { return {x0, y0, x1 - x0, y1 - y0}; }
};

struct IgnoreMask {
    std::vector<uint8_t> pixels;
    std::vector<uint32_t> tile_pixels;
    uint64_t included_pixels = 0;

    bool active() const { return !pixels.empty(); }
};

IgnoreMask build_ignore_mask(uint32_t width, uint32_t height, const std::map<std::string, Rect>& ignore_zones) {
    IgnoreMask mask;
    mask.included_pixels = uint64_t(width) * height;
    if (ignore_zones.empty()) return mask;
    const uint32_t tile_cols = (width + kTileSide - 1) / kTileSide;
    const uint32_t tile_rows = (height + kTileSide - 1) / kTileSide;
    mask.pixels.assign(size_t(width) * height, 0);
    mask.tile_pixels.resize(size_t(tile_rows) * tile_cols);
    for (uint32_t tr = 0; tr < tile_rows; ++tr) {
        const uint32_t th = std::min(kTileSide, height - tr * kTileSide);
        for (uint32_t tc = 0; tc < tile_cols; ++tc) {
            const uint32_t tw = std::min(kTileSide, width - tc * kTileSide);
            mask.tile_pixels[size_t(tr) * tile_cols + tc] = tw * th;
        }
    }
    for (const auto& entry : ignore_zones) {
        const Rect& box = entry.second;
        for (uint32_t y = box.y; y < box.y + box.height; ++y) {
            const size_t tile_row = size_t(y / kTileSide) * tile_cols;
            const size_t row_off = size_t(y) * width;
            for (uint32_t x = box.x; x < box.x + box.width; ++x) {
                uint8_t& flag = mask.pixels[row_off + x];
                if (!flag) {
                    flag = 1;
                    --mask.included_pixels;
                    --mask.tile_pixels[tile_row + x / kTileSide];
                }
            }
        }
    }
    if (mask.included_pixels == 0)
        throw std::invalid_argument("ignore ROIs exclude all pixels");
    return mask;
}

uint32_t percentile_from_hist(const std::array<uint64_t, 256>& hist, uint64_t total, uint32_t pct) {
    if (total == 0) return 0;
    const uint64_t target = (total * pct + 99) / 100;
    uint64_t cum = 0;
    for (uint32_t d = 0; d < 256; ++d) {
        cum += hist[d];
        if (cum >= target) return d;
    }
    return 255;
}

bool window_identical(const AbImage& left, const AbImage& right, uint32_t wx, uint32_t wy, uint32_t w_cols,
                      uint32_t h_end) {
    const size_t row_bytes = size_t(w_cols) * 4;
    for (uint32_t y = wy; y < h_end; ++y) {
        const size_t off = (size_t(y) * left.width + wx) * 4;
        if (std::memcmp(left.rgba.data() + off, right.rgba.data() + off, row_bytes) != 0) return false;
    }
    return true;
}

// Strip-parallel 8x8 windowed scan over `box`. When `FullFrame` is true (`box` is the full frame),
// fuses amplified heatmap generation, 192x192 tile scoring/metrics, delta histogram percentiles,
// signed RGB/luma bias, and optional ignore-ROI masking into the same pass. Window SSIMs and
// tile merges are reduced in deterministic scan order so output is bit-for-bit independent of thread count.
template <bool FullFrame>
Metrics scan_box(const AbImage& left, const AbImage& right, Rect box, uint32_t threshold,
                 AbImage* heat = nullptr, std::vector<Tile>* tiles_out = nullptr,
                 const IgnoreMask* ignore = nullptr) {
    const uint32_t end_x = box.x + box.width;
    const uint32_t end_y = box.y + box.height;
    const uint32_t win_rows = (box.height + 7) / 8;
    const uint32_t win_cols = (box.width + 7) / 8;
    const uint32_t tile_cols = FullFrame ? (left.width + kTileSide - 1) / kTileSide : 0u;
    const uint32_t tile_rows = FullFrame ? (left.height + kTileSide - 1) / kTileSide : 0u;
    const bool masked = FullFrame && ignore && ignore->active();

    std::vector<double> window_ssims(size_t(win_rows) * win_cols);
    const uint64_t total_pixels = uint64_t(box.width) * box.height;
    const uint32_t workers = (total_pixels >= kParallelPixelThreshold && win_rows >= 4)
                                 ? std::min(win_rows, default_workers())
                                 : 1u;

    struct StripResult {
        uint64_t absolute = 0;
        uint64_t squared = 0;
        uint32_t changed = 0;
        uint32_t peak = 0;
        std::array<uint64_t, 256> hist{};
        std::array<int64_t, 3> bias{0, 0, 0};
        uint32_t tile_row_begin = 0;
        uint32_t tile_row_end = 0;
        std::vector<Tile> tiles;
    };
    std::vector<StripResult> strips(workers);

    parallel_strips(win_rows, workers, [&](uint32_t w, uint32_t wr0, uint32_t wr1) {
        auto& strip = strips[w];
        if constexpr (FullFrame) {
            const uint32_t y_begin = box.y + wr0 * 8;
            const uint32_t y_end = std::min(end_y, box.y + wr1 * 8);
            strip.tile_row_begin = y_begin / kTileSide;
            strip.tile_row_end = (y_end - 1) / kTileSide + 1;
            strip.tiles.resize(size_t(strip.tile_row_end - strip.tile_row_begin) * tile_cols);
        }

        for (uint32_t wr = wr0; wr < wr1; ++wr) {
            const uint32_t wy = box.y + wr * 8;
            const uint32_t h_end = std::min(end_y, wy + 8);
            const uint32_t h_rows = h_end - wy;
            for (uint32_t wc = 0; wc < win_cols; ++wc) {
                const uint32_t wx = box.x + wc * 8;
                const uint32_t w_end = std::min(end_x, wx + 8);
                const uint32_t w_cols = w_end - wx;
                if (window_identical(left, right, wx, wy, w_cols, h_end)) {
                    if (masked) {
                        uint32_t included = 0;
                        for (uint32_t y = wy; y < h_end; ++y) {
                            const uint8_t* mrow = ignore->pixels.data() + size_t(y) * left.width + wx;
                            for (uint32_t c = 0; c < w_cols; ++c) included += (mrow[c] == 0);
                        }
                        window_ssims[size_t(wr) * win_cols + wc] = static_cast<double>(included);
                    } else {
                        window_ssims[size_t(wr) * win_cols + wc] = static_cast<double>(h_rows * w_cols);
                    }
                    continue;
                }
                Window window;
                for (uint32_t y = wy; y < h_end; ++y) {
                    const size_t row_base = (size_t(y) * left.width + wx) * 4;
                    const uint8_t* a = left.rgba.data() + row_base;
                    const uint8_t* b = right.rgba.data() + row_base;
                    uint8_t* h = FullFrame ? heat->rgba.data() + row_base : nullptr;
                    const uint8_t* mrow = masked ? ignore->pixels.data() + size_t(y) * left.width + wx : nullptr;
                    Tile* tile_row = FullFrame
                                         ? strip.tiles.data() + size_t(y / kTileSide - strip.tile_row_begin) * tile_cols
                                         : nullptr;
                    for (uint32_t x = wx; x < w_end; ++x, a += 4, b += 4) {
                        if (masked && mrow[x - wx]) {
                            if constexpr (FullFrame) h += 4;
                            continue;
                        }
                        const int sr = int(b[0]) - int(a[0]);
                        const int sg = int(b[1]) - int(a[1]);
                        const int sb = int(b[2]) - int(a[2]);
                        const uint32_t d0 = static_cast<uint32_t>(std::abs(sr));
                        const uint32_t d1 = static_cast<uint32_t>(std::abs(sg));
                        const uint32_t d2 = static_cast<uint32_t>(std::abs(sb));
                        const uint32_t delta = std::max({d0, d1, d2});
                        if (delta) {
                            const uint32_t sum_d = d0 + d1 + d2;
                            strip.absolute += sum_d;
                            strip.squared += d0 * d0 + d1 * d1 + d2 * d2;
                            if (delta > strip.peak) strip.peak = delta;
                            if constexpr (FullFrame) {
                                ++strip.hist[delta];
                                strip.bias[0] += sr;
                                strip.bias[1] += sg;
                                strip.bias[2] += sb;
                                tile_row[x / kTileSide].absolute += sum_d;
                                h[0] = kHeatLut.rgb[delta][0];
                                h[1] = kHeatLut.rgb[delta][1];
                                h[2] = kHeatLut.rgb[delta][2];
                            }
                            if (delta > threshold) {
                                ++strip.changed;
                                if constexpr (FullFrame) {
                                    Tile& tile = tile_row[x / kTileSide];
                                    ++tile.changed;
                                    tile.include(x, y, static_cast<int>(delta));
                                }
                            }
                        }
                        if constexpr (FullFrame) h += 4;
                        window.add(luma(a), luma(b));
                    }
                }
                window_ssims[size_t(wr) * win_cols + wc] = window.n > 0 ? window.ssim() * window.n : 0.0;
            }
        }
    });

    Metrics m;
    m.pixels = masked ? ignore->included_pixels : total_pixels;
    std::vector<Tile> tiles;
    std::array<uint64_t, 256> hist{};
    std::array<int64_t, 3> bias{0, 0, 0};
    if constexpr (FullFrame) tiles.resize(size_t(tile_rows) * tile_cols);
    for (const auto& strip : strips) {
        m.absolute += strip.absolute;
        m.squared += strip.squared;
        m.changed += strip.changed;
        m.peak = std::max(m.peak, strip.peak);
        if constexpr (FullFrame) {
            for (size_t d = 1; d < 256; ++d) hist[d] += strip.hist[d];
            for (size_t c = 0; c < 3; ++c) bias[c] += strip.bias[c];
            for (uint32_t tr = strip.tile_row_begin; tr < strip.tile_row_end; ++tr) {
                const size_t src = size_t(tr - strip.tile_row_begin) * tile_cols;
                const size_t dst = size_t(tr) * tile_cols;
                for (uint32_t tc = 0; tc < tile_cols; ++tc) tiles[dst + tc].merge(strip.tiles[src + tc]);
            }
        }
    }
    for (double value : window_ssims) m.ssim_sum += value;
    if constexpr (FullFrame) {
        uint64_t nonzero = 0;
        for (size_t d = 1; d < 256; ++d) nonzero += hist[d];
        hist[0] = m.pixels - nonzero;
        m.p95_delta = percentile_from_hist(hist, m.pixels, 95);
        m.p99_delta = percentile_from_hist(hist, m.pixels, 99);
        const double denom = static_cast<double>(m.pixels);
        for (size_t c = 0; c < 3; ++c)
            m.bias_rgb[c] = bias[c] == 0 ? 0.0 : static_cast<double>(bias[c]) / denom;
        const double luma_bias = 0.299 * static_cast<double>(bias[0]) +
                                 0.587 * static_cast<double>(bias[1]) +
                                 0.114 * static_cast<double>(bias[2]);
        m.bias_luma = luma_bias == 0.0 ? 0.0 : luma_bias / denom;
        for (uint32_t tr = 0; tr < tile_rows; ++tr) {
            const uint32_t th = std::min(kTileSide, left.height - tr * kTileSide);
            for (uint32_t tc = 0; tc < tile_cols; ++tc) {
                const size_t idx = size_t(tr) * tile_cols + tc;
                const uint32_t tp = masked ? ignore->tile_pixels[idx]
                                           : std::min(kTileSide, left.width - tc * kTileSide) * th;
                if (tp == 0) continue;
                const Tile& tile = tiles[idx];
                m.worst_tile_mae = std::max(m.worst_tile_mae,
                                            static_cast<double>(tile.absolute) / (static_cast<double>(tp) * 3.0));
                m.worst_tile_pct_above = std::max(m.worst_tile_pct_above,
                                                  100.0 * static_cast<double>(tile.changed) / static_cast<double>(tp));
            }
        }
        // Bound crop costs even when the entire frame changes. Keep a tight box per tile and break ties in scan order.
        std::erase_if(tiles, [](const Tile& t) { return !t.score; });
        std::stable_sort(tiles.begin(), tiles.end(), [](const Tile& a, const Tile& b) { return a.score > b.score; });
        *tiles_out = std::move(tiles);
    }
    return m;
}

template <class T>
T number(std::string_view value) {
    T n{};
    const auto end = value.data() + value.size();
    const auto result = std::from_chars(value.data(), end, n);
    if (result.ec != std::errc{} || result.ptr != end)
        throw std::invalid_argument("invalid number: " + std::string(value));
    return n;
}

std::string_view take(std::string_view& text, char delimiter) {
    const auto pos = text.find(delimiter);
    if (pos == text.npos || pos == 0) throw std::invalid_argument("missing field in " + std::string(text));
    const auto part = text.substr(0, pos);
    text.remove_prefix(pos + 1);
    return part;
}

std::string label(std::string_view& spec) {
    std::string name(take(spec, ':'));
    if (std::any_of(name.begin(), name.end(), [](unsigned char c) { return c < 32; }))
        throw std::invalid_argument("control character in name");
    return name;
}

Rect roi(std::string_view spec, const AbImage& image) {
    const Rect box{number<uint32_t>(take(spec, ',')), number<uint32_t>(take(spec, ',')),
                   number<uint32_t>(take(spec, ',')), number<uint32_t>(spec)};
    if (!box.width || !box.height || box.x >= image.width || box.y >= image.height ||
        box.width > image.width - box.x || box.height > image.height - box.y)
        throw std::invalid_argument("empty or out-of-bounds ROI");
    return box;
}

uint32_t coordinate(std::string_view value, uint32_t extent, bool normalized) {
    if (normalized) {
        const double u = number<double>(value);
        if (!(u >= 0 && u <= 1)) throw std::invalid_argument("normalized probe must be in [0,1]");
        return std::min(extent - 1, static_cast<uint32_t>(u * extent));
    }
    const uint32_t pixel = number<uint32_t>(value);
    if (pixel >= extent) throw std::invalid_argument("probe outside image");
    return pixel;
}

struct ParsedProbe {
    std::string name;
    uint32_t x;
    uint32_t y;
};

ParsedProbe parse_probe(std::string_view spec, const AbImage& image) {
    auto name = label(spec);
    const bool normalized = spec.find('.') != spec.npos;
    const auto x = coordinate(take(spec, ','), image.width, normalized);
    const auto y = coordinate(spec, image.height, normalized);
    return {std::move(name), x, y};
}

void write_probe(std::ostream& out, const ParsedProbe& p, const AbImage& left, const AbImage& right) {
    const size_t i = (size_t(p.y) * left.width + p.x) * 4;
    const auto* a = left.rgba.data() + i;
    const auto* b = right.rgba.data() + i;
    out << "{\"label\":" << std::quoted(p.name) << ",\"x\":" << p.x << ",\"y\":" << p.y
        << ",\"retail\":[" << int(a[0]) << ',' << int(a[1]) << ',' << int(a[2])
        << "],\"port\":[" << int(b[0]) << ',' << int(b[1]) << ',' << int(b[2])
        << "],\"delta\":[" << b[0] - a[0] << ',' << b[1] - a[1] << ',' << b[2] - a[2] << "]}";
}

AbImage ab_preview_with_workers(const AbImage& image, uint32_t target_width, uint32_t max_workers) {
    const auto& [width, height, rgba] = image;
    if (target_width == 0 || width == 0 || height == 0) throw std::invalid_argument("empty preview dimensions");
    if (width <= target_width) return image;
    const auto [out_w, rows] = preview_dims(width, height, target_width);
    AbImage result = canvas(out_w, rows);
    std::vector<uint32_t> x_bounds(size_t(out_w) + 1);
    for (uint32_t x = 0; x <= out_w; ++x)
        x_bounds[x] = static_cast<uint32_t>(uint64_t(x) * width / out_w);

    const uint32_t workers = (uint64_t(width) * height >= kParallelPixelThreshold && rows >= 8)
                                 ? std::min(rows, max_workers)
                                 : 1u;
    parallel_strips(rows, workers, [&](uint32_t, uint32_t y_begin, uint32_t y_end) {
        for (uint32_t y = y_begin; y < y_end; ++y) {
            const uint32_t y0 = static_cast<uint32_t>(uint64_t(y) * height / rows);
            const uint32_t y1 = static_cast<uint32_t>(uint64_t(y + 1) * height / rows);
            const uint32_t dy = y1 - y0;
            uint8_t* dst = result.rgba.data() + size_t(y) * out_w * 4;
            for (uint32_t x = 0; x < out_w; ++x, dst += 4) {
                const uint32_t x0 = x_bounds[x];
                const uint32_t x1 = x_bounds[x + 1];
                uint64_t s0 = 0, s1 = 0, s2 = 0;
                for (uint32_t sy = y0; sy < y1; ++sy) {
                    const uint8_t* src = rgba.data() + (size_t(sy) * width + x0) * 4;
                    for (uint32_t sx = x0; sx < x1; ++sx, src += 4) {
                        s0 += src[0];
                        s1 += src[1];
                        s2 += src[2];
                    }
                }
                const uint64_t n = uint64_t(x1 - x0) * dy;
                if (!n) throw std::logic_error("empty preview pixel bin");
                const uint64_t half = n / 2;
                dst[0] = static_cast<uint8_t>((s0 + half) / n);
                dst[1] = static_cast<uint8_t>((s1 + half) / n);
                dst[2] = static_cast<uint8_t>((s2 + half) / n);
            }
        }
    });
    return result;
}

}  // namespace

// Average whole source pixel bins so fine UI lines survive downsampling.
AbImage ab_preview(const AbImage& image, uint32_t target_width) {
    return ab_preview_with_workers(image, target_width, default_workers());
}

namespace {

void blit(AbImage& dest, uint32_t x, uint32_t y, const AbImage& source, Rect box) {
    for (uint32_t r = 0; r < box.height; ++r) {
        const size_t from = (size_t(box.y + r) * source.width + box.x) * 4;
        const size_t to = (size_t(y + r) * dest.width + x) * 4;
        std::copy_n(source.rgba.data() + from, box.width * 4, dest.rgba.data() + to);
    }
}

AbImage pack_row(std::initializer_list<const AbImage*> panes) {
    const uint32_t count = static_cast<uint32_t>(panes.size());
    const AbImage& first = **panes.begin();
    AbImage row = canvas(first.width * count, first.height);
    uint32_t x = 0;
    for (const AbImage* pane : panes) {
        blit(row, x, 0, *pane, {0, 0, pane->width, pane->height});
        x += pane->width;
    }
    return row;
}

struct DiffJob {
    std::string left_path;
    std::string right_path;
    std::string out_dir = ".";
    uint32_t preview_width = 1280;
    uint32_t top = 3;
    uint32_t threshold = 10;
    bool full_heatmap = false;
    std::vector<std::string> roi_specs;
    std::vector<std::string> ignore_roi_specs;
    std::vector<std::string> probe_specs;
};

void validate_job_options(const DiffJob& job) {
    if (job.out_dir.empty()) throw std::invalid_argument("missing output directory");
    if (job.preview_width < 3) throw std::invalid_argument("preview width must be at least 3");
    if (job.threshold > 255) throw std::invalid_argument("threshold must be in [0,255]");
}

struct LoadedImage {
    std::shared_ptr<const AbImage> image;
    std::string error;
    size_t bytes() const { return image ? image->rgba.size() : 0; }
};

LoadedImage try_load(const std::string& path) {
    LoadedImage result;
    try {
        result.image = std::make_shared<const AbImage>(load(path));
    } catch (const std::exception& e) {
        result.error = e.what();
    }
    return result;
}

std::string normalize_key(const std::string& path) {
    std::error_code ec;
    auto p = std::filesystem::weakly_canonical(alamo::path_from_utf8(path), ec);
    if (ec) {
        ec.clear();
        p = std::filesystem::absolute(alamo::path_from_utf8(path), ec).lexically_normal();
    }
    if (p.filename() == ".") p = p.parent_path();
    std::string key = alamo::path_to_utf8(p);
    while (key.size() > 3 && (key.back() == '\\' || key.back() == '/')) key.pop_back();
    for (char& c : key) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return key;
}

std::string parent_key(const std::string& normalized_file_key) {
    const auto slash = normalized_file_key.find_last_of("\\/");
    return slash == std::string::npos ? std::string{} : normalized_file_key.substr(0, slash);
}

std::pair<LoadedImage, LoadedImage> load_pair_uncached(const std::string& left_path, const std::string& left_key,
                                                       const std::string& right_path, const std::string& right_key) {
    if (left_key == right_key) {
        auto img = try_load(left_path);
        return {img, img};
    }
    auto right_future = std::async(std::launch::async, try_load, right_path);
    auto left_img = try_load(left_path);
    return {std::move(left_img), right_future.get()};
}

std::map<std::string, Rect> parse_rois(const std::vector<std::string>& specs, const AbImage& image,
                                       std::string_view kind) {
    std::map<std::string, Rect> out;
    for (const auto& spec_str : specs) {
        std::string_view spec = spec_str;
        const auto name = label(spec);
        if (!out.emplace(name, roi(spec, image)).second)
            throw std::invalid_argument("duplicate " + std::string(kind) + " " + name);
    }
    return out;
}

std::string execute_diff(const DiffJob& job, const LoadedImage& left_loaded, const LoadedImage& right_loaded) {
    validate_job_options(job);
    if (!left_loaded.error.empty()) throw std::runtime_error(left_loaded.error);
    if (!right_loaded.error.empty()) throw std::runtime_error(right_loaded.error);

    const AbImage& left = *left_loaded.image;
    const AbImage& right = *right_loaded.image;
    if (left.width != right.width || left.height != right.height)
        throw std::invalid_argument("image dimensions differ: " + std::to_string(left.width) + "x" +
            std::to_string(left.height) + " vs " + std::to_string(right.width) + "x" + std::to_string(right.height));

    const auto zones = parse_rois(job.roi_specs, left, "ROI");
    const auto ignore_zones = parse_rois(job.ignore_roi_specs, left, "ignore ROI");
    const IgnoreMask ignore_mask = build_ignore_mask(left.width, left.height, ignore_zones);
    std::vector<ParsedProbe> probes;
    probes.reserve(job.probe_specs.size());
    for (const auto& spec : job.probe_specs) probes.push_back(parse_probe(spec, left));

    const bool identical = (&left == &right) ||
                           (left.rgba.size() == right.rgba.size() &&
                            (left.rgba.empty() || std::memcmp(left.rgba.data(), right.rgba.data(), left.rgba.size()) == 0));

    AbImage heat;
    std::vector<Tile> tiles;
    Metrics full;
    if (identical) {
        full = zero_metrics(ignore_mask.included_pixels);
    } else {
        heat = black_canvas(left.width, left.height);
        full = scan_box<true>(left, right, {0, 0, left.width, left.height}, job.threshold, &heat, &tiles, &ignore_mask);
    }

    std::ostringstream json;
    json << std::setprecision(15) << "{\"schema\":\"alamo.ab_diff\",\"version\":1,\"width\":" << left.width
         << ",\"height\":" << left.height << ",\"full\":";
    write_metrics(json, full, true);
    json << ",\"rois\":{";
    for (const auto& [name, box] : zones) {
        if (name != zones.begin()->first) json << ',';
        json << std::quoted(name) << ':';
        write_metrics(json, identical ? zero_metrics(uint64_t(box.width) * box.height)
                                      : scan_box<false>(left, right, box, job.threshold),
                      false);
    }
    json << "},\"probes\":[";
    for (size_t i = 0; i < probes.size(); ++i) {
        if (i) json << ',';
        write_probe(json, probes[i], left, right);
    }
    json << ']';

    std::filesystem::create_directories(alamo::long_path(alamo::path_from_utf8(job.out_dir)));
    const std::array<std::string, 2> inputs{job.left_path, job.right_path};
    const std::string heat_path = job.out_dir + "/heatmap.png";
    const std::string overview_path = job.out_dir + "/overview.png";
    const std::string composite_path = job.out_dir + "/composite.png";

    const size_t crop_count = std::min<size_t>(job.top, tiles.size());
    std::vector<std::string> crop_paths(crop_count);
    json << ",\"crops\":[";
    for (size_t i = 0; i < crop_count; ++i) {
        const Rect box = tiles[i].bounds();
        const std::string file = "crop-" + std::to_string(i + 1) + ".png";
        crop_paths[i] = job.out_dir + "/" + file;
        check_no_overwrite(crop_paths[i], inputs);
        if (i) json << ',';
        json << "{\"x\":" << box.x << ",\"y\":" << box.y << ",\"width\":" << box.width
             << ",\"height\":" << box.height << ",\"file\":" << std::quoted(file) << '}';
    }
    json << ']';
    check_no_overwrite(heat_path, inputs);
    check_no_overwrite(overview_path, inputs);
    check_no_overwrite(composite_path, inputs);

    const uint32_t overview_cell = job.preview_width / 2;
    const uint32_t composite_cell = job.preview_width / 3;

    if (identical) {
        const auto [heat_w, heat_h] = job.full_heatmap ? std::pair{left.width, left.height}
                                                       : preview_dims(left.width, left.height, job.preview_width);
        std::vector<std::function<void()>> write_tasks;
        write_tasks.reserve(3);
        write_tasks.emplace_back([&] { write_png_checked(heat_path, black_canvas(heat_w, heat_h)); });
        write_tasks.emplace_back([&] {
            const auto pane = ab_preview_with_workers(left, overview_cell, 1);
            write_png_checked(overview_path, pack_row({&pane, &pane}));
        });
        write_tasks.emplace_back([&] {
            const auto pane = ab_preview_with_workers(left, composite_cell, 1);
            auto row = black_canvas(pane.width * 3, pane.height);
            blit(row, 0, 0, pane, {0, 0, pane.width, pane.height});
            blit(row, pane.width, 0, pane, {0, 0, pane.width, pane.height});
            write_png_checked(composite_path, row);
        });
        run_tasks(write_tasks);
    } else {
        const bool downscale_heat = !job.full_heatmap && left.width > job.preview_width;
        AbImage left_p2, right_p2, left_p3, right_p3, heat_p3, heat_p1;
        std::vector<std::function<void()>> scale_tasks;
        scale_tasks.reserve(6);
        scale_tasks.emplace_back([&] { left_p2 = ab_preview_with_workers(left, overview_cell, 1); });
        scale_tasks.emplace_back([&] { right_p2 = ab_preview_with_workers(right, overview_cell, 1); });
        scale_tasks.emplace_back([&] { left_p3 = ab_preview_with_workers(left, composite_cell, 1); });
        scale_tasks.emplace_back([&] { right_p3 = ab_preview_with_workers(right, composite_cell, 1); });
        scale_tasks.emplace_back([&] { heat_p3 = ab_preview_with_workers(heat, composite_cell, 1); });
        if (downscale_heat)
            scale_tasks.emplace_back([&] { heat_p1 = ab_preview_with_workers(heat, job.preview_width, 1); });
        run_tasks(scale_tasks);

        std::vector<std::function<void()>> write_tasks;
        write_tasks.reserve(3 + crop_count);
        for (size_t i = 0; i < crop_count; ++i) {
            write_tasks.emplace_back([&, i] {
                const Rect box = tiles[i].bounds();
                auto crop = canvas(box.width * 3, box.height);
                blit(crop, 0, 0, left, box);
                blit(crop, box.width, 0, right, box);
                blit(crop, box.width * 2, 0, heat, box);
                write_png_checked(crop_paths[i], crop);
            });
        }
        write_tasks.emplace_back([&] { write_png_checked(heat_path, downscale_heat ? heat_p1 : heat); });
        write_tasks.emplace_back([&] { write_png_checked(overview_path, pack_row({&left_p2, &right_p2})); });
        write_tasks.emplace_back([&] { write_png_checked(composite_path, pack_row({&left_p3, &right_p3, &heat_p3})); });
        run_tasks(write_tasks);
    }

    json << ",\"heatmap\":\"heatmap.png\",\"overview\":\"overview.png\",\"composite\":\"composite.png\"}";
    return json.str();
}

std::string error_record(std::string_view message) {
    std::string out = "{\"schema\":\"alamo.ab_diff\",\"version\":1,\"error\":";
    alamo::json_text::json_str(out, message);
    out.push_back('}');
    return out;
}

uint32_t json_u32(const alamo::json::Json& value, std::string_view field) {
    if (value.type() != alamo::json::Json::Type::Number)
        throw std::invalid_argument("field '" + std::string(field) + "' must be a non-negative integer");
    const double d = value.as_number();
    if (!std::isfinite(d) || d < 0 || d > static_cast<double>(UINT32_MAX) || std::floor(d) != d)
        throw std::invalid_argument("invalid integer for '" + std::string(field) + "'");
    return static_cast<uint32_t>(d);
}

std::vector<std::string> read_string_array(const alamo::json::Json& value, std::string_view field) {
    if (value.type() != alamo::json::Json::Type::Array)
        throw std::invalid_argument("field '" + std::string(field) + "' must be an array of strings");
    std::vector<std::string> out;
    out.reserve(value.items().size());
    for (const auto& item : value.items()) {
        if (item.type() != alamo::json::Json::Type::String)
            throw std::invalid_argument("field '" + std::string(field) + "' entries must be strings");
        out.push_back(item.as_string());
    }
    return out;
}

DiffJob parse_batch_job(const alamo::json::Json& obj) {
    if (obj.type() != alamo::json::Json::Type::Object)
        throw std::invalid_argument("batch job must be a JSON object");
    DiffJob job;
    bool has_left = false, has_right = false;
    for (const auto& [key, val] : obj.members()) {
        if (key == "left") {
            if (val.type() != alamo::json::Json::Type::String || val.as_string().empty())
                throw std::invalid_argument("field 'left' must be a non-empty string");
            job.left_path = val.as_string();
            has_left = true;
        } else if (key == "right") {
            if (val.type() != alamo::json::Json::Type::String || val.as_string().empty())
                throw std::invalid_argument("field 'right' must be a non-empty string");
            job.right_path = val.as_string();
            has_right = true;
        } else if (key == "out") {
            if (val.type() != alamo::json::Json::Type::String)
                throw std::invalid_argument("field 'out' must be a string");
            job.out_dir = val.as_string();
        } else if (key == "threshold") {
            job.threshold = json_u32(val, "threshold");
        } else if (key == "top") {
            job.top = json_u32(val, "top");
        } else if (key == "preview_width") {
            job.preview_width = json_u32(val, "preview_width");
        } else if (key == "full_heatmap") {
            if (val.type() != alamo::json::Json::Type::Bool)
                throw std::invalid_argument("field 'full_heatmap' must be a boolean");
            job.full_heatmap = val.as_bool();
        } else if (key == "rois") {
            job.roi_specs = read_string_array(val, "rois");
        } else if (key == "ignore_rois") {
            job.ignore_roi_specs = read_string_array(val, "ignore_rois");
        } else if (key == "probes") {
            job.probe_specs = read_string_array(val, "probes");
        } else {
            throw std::invalid_argument("unknown diff-batch field: " + key);
        }
    }
    if (!has_left || !has_right) throw std::invalid_argument("batch job requires 'left' and 'right' paths");
    validate_job_options(job);
    return job;
}

std::vector<alamo::json::Json> parse_manifest(std::string_view text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == text.npos) return {};
    const auto last = text.find_last_not_of(" \t\r\n");
    const std::string_view trimmed = text.substr(first, last - first + 1);

    // Accept a JSON array of job objects or newline-delimited JSONL (one job object per line).
    if (trimmed.front() == '[') {
        alamo::json::Json whole;
        std::string err;
        if (!alamo::json::Json::parse(trimmed, whole, &err))
            throw std::invalid_argument("manifest: " + err);
        return whole.items();
    }

    std::vector<alamo::json::Json> items;
    size_t pos = 0;
    size_t line_no = 0;
    while (pos < text.size()) {
        ++line_no;
        const size_t nl = text.find('\n', pos);
        const std::string_view line = text.substr(pos, nl == text.npos ? text.size() - pos : nl - pos);
        pos = nl == text.npos ? text.size() : nl + 1;
        const auto ls = line.find_first_not_of(" \t\r");
        if (ls == line.npos) continue;
        alamo::json::Json entry;
        std::string err;
        if (!alamo::json::Json::parse(line.substr(ls), entry, &err))
            throw std::invalid_argument("manifest line " + std::to_string(line_no) + ": " + err);
        items.push_back(std::move(entry));
    }
    return items;
}

class ImageCache {
public:
    void add_use(const std::string& key) { ++remaining_uses_[key]; }

    bool contains(const std::string& key) const { return entries_.find(key) != entries_.end(); }

    std::pair<LoadedImage, LoadedImage> acquire_pair(const std::string& left_path, const std::string& left_key,
                                                     const std::string& right_path, const std::string& right_key) {
        if (left_key == right_key) {
            auto img = get_or_load(left_path, left_key);
            return {img, img};
        }
        if (!contains(left_key) && !contains(right_key)) {
            auto [left_img, right_img] = load_pair_uncached(left_path, left_key, right_path, right_key);
            maybe_store(left_key, left_img);
            maybe_store(right_key, right_img);
            return {std::move(left_img), std::move(right_img)};
        }
        return {get_or_load(left_path, left_key), get_or_load(right_path, right_key)};
    }

    void release_pair(const std::string& left_key, const std::string& right_key) {
        release_one(left_key);
        if (right_key != left_key) release_one(right_key);
    }

private:
    struct Entry {
        LoadedImage value;
        std::list<std::string>::iterator lru_it;
    };

    LoadedImage get_or_load(const std::string& path, const std::string& key) {
        if (auto it = entries_.find(key); it != entries_.end()) {
            lru_.splice(lru_.begin(), lru_, it->second.lru_it);
            return it->second.value;
        }
        auto img = try_load(path);
        maybe_store(key, img);
        return img;
    }

    void maybe_store(const std::string& key, const LoadedImage& value) {
        const auto use_it = remaining_uses_.find(key);
        if (use_it == remaining_uses_.end() || use_it->second <= 1) return;
        const size_t bytes = value.bytes();
        if (bytes > kMaxBatchCacheBytes) return;
        while (!lru_.empty() && cached_bytes_ + bytes > kMaxBatchCacheBytes) evict_back();
        lru_.push_front(key);
        entries_.emplace(key, Entry{value, lru_.begin()});
        cached_bytes_ += bytes;
    }

    void evict_back() {
        const std::string victim = lru_.back();
        lru_.pop_back();
        if (auto it = entries_.find(victim); it != entries_.end()) {
            cached_bytes_ -= it->second.value.bytes();
            entries_.erase(it);
        }
    }

    void release_one(const std::string& key) {
        auto use_it = remaining_uses_.find(key);
        if (use_it == remaining_uses_.end()) return;
        if (--use_it->second == 0) {
            remaining_uses_.erase(use_it);
            if (auto it = entries_.find(key); it != entries_.end()) {
                cached_bytes_ -= it->second.value.bytes();
                lru_.erase(it->second.lru_it);
                entries_.erase(it);
            }
        }
    }

    std::unordered_map<std::string, size_t> remaining_uses_;
    std::unordered_map<std::string, Entry> entries_;
    std::list<std::string> lru_;
    size_t cached_bytes_ = 0;
};

}  // namespace

int ab_diff(std::span<const std::string> args) {
    if (args.size() < 2)
        throw std::invalid_argument("diff RETAIL.png PORT.png [--out DIR] [--threshold N] [--top N] "
                                    "[--preview-width W] [--full-heatmap] [--roi NAME:x,y,w,h] "
                                    "[--ignore-roi NAME:x,y,w,h] [--probe NAME:u,v]");
    DiffJob job;
    job.left_path = args[0];
    job.right_path = args[1];
    for (size_t i = 2; i < args.size();) {
        const auto& option = args[i];
        if (option == "--full-heatmap") {
            job.full_heatmap = true;
            ++i;
            continue;
        }
        const bool known = option == "--out" || option == "--top" || option == "--preview-width" ||
                           option == "--threshold" || option == "--probe" || option == "--roi" ||
                           option == "--ignore-roi";
        if (!known) throw std::invalid_argument("unknown diff option: " + option);
        if (i + 1 >= args.size()) throw std::invalid_argument("missing value for " + option);
        const auto& value = args[i + 1];
        i += 2;
        if (option == "--out") job.out_dir = value;
        else if (option == "--top") job.top = number<uint32_t>(value);
        else if (option == "--preview-width") job.preview_width = number<uint32_t>(value);
        else if (option == "--threshold") job.threshold = number<uint32_t>(value);
        else if (option == "--probe") job.probe_specs.push_back(value);
        else if (option == "--roi") job.roi_specs.push_back(value);
        else if (option == "--ignore-roi") job.ignore_roi_specs.push_back(value);
    }
    validate_job_options(job);

    auto [left_loaded, right_loaded] = load_pair_uncached(job.left_path, normalize_key(job.left_path),
                                                          job.right_path, normalize_key(job.right_path));
    std::cout << execute_diff(job, left_loaded, right_loaded) << '\n';
    return 0;
}

int ab_diff_batch(std::span<const std::string> args) {
    std::string manifest_path;
    for (size_t i = 0; i < args.size();) {
        if (args[i] == "--manifest") {
            if (i + 1 >= args.size()) throw std::invalid_argument("missing value for --manifest");
            manifest_path = args[i + 1];
            i += 2;
        } else {
            throw std::invalid_argument("unknown diff-batch option: " + args[i]);
        }
    }

    std::string input;
    if (!manifest_path.empty()) {
        std::vector<uint8_t> raw;
        if (!alamo::read_host_file(manifest_path, raw))
            throw std::runtime_error("cannot read " + manifest_path);
        input.assign(reinterpret_cast<const char*>(raw.data()), raw.size());
    } else {
        std::ostringstream buf;
        buf << std::cin.rdbuf();
        input = buf.str();
    }

    const auto raw_items = parse_manifest(input);
    const size_t count = raw_items.size();
    struct ScheduledJob {
        DiffJob job;
        std::string left_key;
        std::string right_key;
        std::string left_dir;
        std::string right_dir;
        std::string out_key;
        std::string parse_error;
        bool done = false;
    };

    std::vector<ScheduledJob> jobs(count);
    ImageCache cache;
    for (size_t i = 0; i < count; ++i) {
        try {
            jobs[i].job = parse_batch_job(raw_items[i]);
            jobs[i].left_key = normalize_key(jobs[i].job.left_path);
            jobs[i].right_key = normalize_key(jobs[i].job.right_path);
            jobs[i].left_dir = parent_key(jobs[i].left_key);
            jobs[i].right_dir = parent_key(jobs[i].right_key);
            jobs[i].out_key = normalize_key(jobs[i].job.out_dir);
            cache.add_use(jobs[i].left_key);
            if (jobs[i].right_key != jobs[i].left_key) cache.add_use(jobs[i].right_key);
        } catch (const std::exception& e) {
            jobs[i].parse_error = e.what();
        }
    }

    // Execute jobs in a cache-friendly order (preferring jobs whose inputs are already decoded, while preserving
    // relative order across shared output directories or producer->consumer dependencies), then emit in input order.
    std::vector<std::string> results(count);
    size_t remaining = 0;
    for (size_t i = 0; i < count; ++i) {
        if (!jobs[i].parse_error.empty()) {
            results[i] = error_record(jobs[i].parse_error);
            jobs[i].done = true;
        } else {
            ++remaining;
        }
    }

    while (remaining > 0) {
        size_t best = count;
        int best_hits = -1;
        for (size_t i = 0; i < count; ++i) {
            if (jobs[i].done) continue;
            bool blocked = false;
            for (size_t prev = 0; prev < i; ++prev) {
                if (!jobs[prev].done &&
                    (jobs[prev].out_key == jobs[i].out_key || jobs[prev].out_key == jobs[i].left_dir ||
                     jobs[prev].out_key == jobs[i].right_dir)) {
                    blocked = true;
                    break;
                }
            }
            if (blocked) continue;
            int hits = cache.contains(jobs[i].left_key) ? 1 : 0;
            if (jobs[i].right_key != jobs[i].left_key && cache.contains(jobs[i].right_key)) ++hits;
            if (hits > best_hits) {
                best_hits = hits;
                best = i;
                if (best_hits == 2) break;
            }
        }
        auto& item = jobs[best];
        auto [left_loaded, right_loaded] =
            cache.acquire_pair(item.job.left_path, item.left_key, item.job.right_path, item.right_key);
        try {
            results[best] = execute_diff(item.job, left_loaded, right_loaded);
        } catch (const std::exception& e) {
            results[best] = error_record(e.what());
        }
        cache.release_pair(item.left_key, item.right_key);
        item.done = true;
        --remaining;
    }

    for (const auto& line : results) std::cout << line << '\n';
    return 0;
}

int ab_sheet(std::span<const std::string> args) {
    if (args.size() < 2) throw std::invalid_argument("sheet OUTPUT.png INPUT.png...");
    uint32_t width = 0, height = 0;
    std::vector<AbImage> rows;
    for (const auto& path : args.subspan(1)) {
        auto image = load(path);
        if (image.width > 1280) image = ab_preview(image, 1280);
        width = std::max(width, image.width);
        height += image.height;
        if (height > 32768 || uint64_t(width) * height * 4 > alamo::assets::kMaxDecodedTextureBytes)
            throw std::invalid_argument("sheet too large, split it into fewer rows");
        rows.push_back(std::move(image));
    }
    auto sheet = canvas(width, height);
    uint32_t y = 0;
    for (const auto& row : rows) {
        blit(sheet, 0, y, row, {0, 0, row.width, row.height});
        y += row.height;
    }
    save(args[0], sheet, args.subspan(1));
    return 0;
}
