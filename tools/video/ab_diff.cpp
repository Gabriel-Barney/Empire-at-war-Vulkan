// ab_tool diff: RGB errors in byte units and windowed luma SSIM, directly on capture pixels.
#include "ab_diff.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <iomanip>
#include <initializer_list>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "alamo/assets/texture.hpp"
#include "alamo/core/host_fs.hpp"
#include "alamo/render/png.hpp"

namespace {

AbImage canvas(uint32_t w, uint32_t h) {
    return {w, h, std::vector<uint8_t>(size_t(w) * h * 4, 255)};
}

void save(const std::string& path, const AbImage& image, std::span<const std::string> inputs) {
    const auto output = alamo::long_path(alamo::path_from_utf8(path));
    if (std::filesystem::exists(output)) {
        for (const auto& input : inputs) {
            if (std::filesystem::equivalent(output, alamo::long_path(alamo::path_from_utf8(input))))
                throw std::invalid_argument("refusing to overwrite input " + input);
        }
    }
    if (!alamo::render::write_png_rgba(path, image.width, image.height, image.rgba))
        throw std::runtime_error("cannot write " + path);
}

AbImage load(const std::string& path) {
    std::vector<uint8_t> file;
    if (!alamo::read_host_file(path, file)) throw std::runtime_error("cannot read " + path);
    alamo::assets::TextureAsset texture;
    std::string error;
    if (!alamo::assets::decode_png(std::move(file), texture, &error))
        throw std::runtime_error(path + ": " + error);
    // Only mip zero. The texture decoder returns BGRA. Captures compare displayed RGB, ignoring alpha.
    texture.data.resize(size_t(texture.width) * texture.height * 4);
    for (size_t i = 0; i < texture.data.size(); i += 4) {
        std::swap(texture.data[i], texture.data[i + 2]);
        texture.data[i + 3] = 255;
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

struct Tile {
    uint32_t x0 = UINT32_MAX, y0 = UINT32_MAX, x1 = 0, y1 = 0;
    int score = 0;

    void include(uint32_t x, uint32_t y, int delta) {
        x0 = std::min(x0, x);
        x1 = std::max(x1, x + 1);
        y0 = std::min(y0, y);
        y1 = std::max(y1, y + 1);
        score += delta;
    }

    Rect bounds() const { return {x0, y0, x1 - x0, y1 - y0}; }
};

// Bound crop costs even when the entire frame changes. Keep a tight box per tile and break ties in scan order.
std::vector<Tile> heatmap(const AbImage& left, const AbImage& right, AbImage& heat, uint32_t threshold) {
    constexpr uint32_t side = 192;
    const uint32_t columns = (left.width + side - 1) / side;
    std::vector<Tile> tiles(columns * ((left.height + side - 1) / side));
    for (uint32_t y = 0; y < left.height; ++y) {
        for (uint32_t x = 0; x < left.width; ++x) {
            const size_t i = (size_t(y) * left.width + x) * 4;
            int delta = 0;
            for (size_t c = i; c < i + 3; ++c)
                delta = std::max(delta, std::abs(left.rgba[c] - right.rgba[c]));
            // Black through red and yellow to white.
            for (int c = 0; c < 3; ++c)
                heat.rgba[i + size_t(c)] = static_cast<uint8_t>(std::clamp(12 * delta - 255 * c, 0, 255));
            if (uint32_t(delta) > threshold) tiles[y / side * columns + x / side].include(x, y, delta);
        }
    }
    std::erase_if(tiles, [](const Tile& t) { return !t.score; });
    std::stable_sort(tiles.begin(), tiles.end(), [](const Tile& a, const Tile& b) { return a.score > b.score; });
    return tiles;
}

void metrics(std::ostream& out, const AbImage& left, const AbImage& right, Rect box, uint32_t threshold) {
    uint64_t absolute = 0, squared = 0;
    uint32_t changed = 0, peak = 0;
    double ssim = 0;
    const uint32_t end_x = box.x + box.width, end_y = box.y + box.height;
    for (uint32_t wy = box.y; wy < end_y; wy += 8) {
        for (uint32_t wx = box.x; wx < end_x; wx += 8) {
            Window window;
            for (uint32_t y = wy; y < std::min(end_y, wy + 8); ++y) {
                for (uint32_t x = wx; x < std::min(end_x, wx + 8); ++x) {
                    const size_t i = (size_t(y) * left.width + x) * 4;
                    const auto* a = left.rgba.data() + i;
                    const auto* b = right.rgba.data() + i;
                    uint32_t delta = 0;
                    for (int c = 0; c < 3; ++c) {
                        const auto d = static_cast<uint32_t>(std::abs(a[c] - b[c]));
                        absolute += d;
                        squared += d * d;
                        delta = std::max(delta, d);
                    }
                    peak = std::max(peak, delta);
                    if (delta > threshold) ++changed;
                    window.add(luma(a), luma(b));
                }
            }
            ssim += window.ssim() * window.n;
        }
    }
    const double pixels = double(box.width) * box.height;
    out << "{\"mae\":" << double(absolute) / (pixels * 3)
        << ",\"rmse\":" << std::sqrt(double(squared) / (pixels * 3))
        << ",\"max_delta\":" << peak << ",\"pct_above\":" << 100.0 * changed / pixels
        << ",\"ssim\":" << ssim / pixels << '}';
}

template<class T>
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

void probe(std::ostream& out, std::string_view spec, const AbImage& left, const AbImage& right) {
    const auto name = label(spec);
    const bool normalized = spec.find('.') != spec.npos;
    const auto x = coordinate(take(spec, ','), left.width, normalized);
    const auto y = coordinate(spec, left.height, normalized);
    const size_t i = (size_t(y) * left.width + x) * 4;
    const auto* a = left.rgba.data() + i;
    const auto* b = right.rgba.data() + i;
    out << "{\"label\":" << std::quoted(name) << ",\"x\":" << x << ",\"y\":" << y
        << ",\"retail\":[" << int(a[0]) << ',' << int(a[1]) << ',' << int(a[2])
        << "],\"port\":[" << int(b[0]) << ',' << int(b[1]) << ',' << int(b[2])
        << "],\"delta\":[" << b[0] - a[0] << ',' << b[1] - a[1] << ',' << b[2] - a[2] << "]}";
}

}  // namespace

// Average whole source pixel bins so fine UI lines survive downsampling.
AbImage ab_preview(const AbImage& image, uint32_t target_width) {
    const auto& [width, height, rgba] = image;
    if (width <= target_width) return image;
    const uint32_t rows = std::max(1u, (height * target_width + width / 2) / width);
    AbImage result = canvas(target_width, rows);
    for (uint32_t y = 0; y < rows; ++y) {
        const uint32_t y0 = y * height / rows, y1 = (y + 1) * height / rows;
        for (uint32_t x = 0; x < target_width; ++x) {
            const uint32_t x0 = x * width / target_width, x1 = (x + 1) * width / target_width;
            uint64_t sum[3]{};
            for (uint32_t sy = y0; sy < y1; ++sy) {
                for (uint32_t sx = x0; sx < x1; ++sx) {
                    const size_t i = (size_t(sy) * width + sx) * 4;
                    for (size_t c = 0; c < 3; ++c) sum[c] += rgba[i + c];
                }
            }
            const uint32_t n = (x1 - x0) * (y1 - y0);
            const size_t start = (size_t(y) * target_width + x) * 4;
            for (size_t c = 0; c < 3; ++c) result.rgba[start + c] = static_cast<uint8_t>((sum[c] + n / 2) / n);
        }
    }
    return result;
}

namespace {

void blit(AbImage& dest, uint32_t x, uint32_t y, const AbImage& source, Rect box) {
    for (uint32_t r = 0; r < box.height; ++r) {
        const size_t from = (size_t(box.y + r) * source.width + box.x) * 4;
        const size_t to = (size_t(y + r) * dest.width + x) * 4;
        std::copy_n(source.rgba.data() + from, box.width * 4, dest.rgba.data() + to);
    }
}

AbImage panels(uint32_t width, std::initializer_list<const AbImage*> sources) {
    const uint32_t count = static_cast<uint32_t>(sources.size());
    const uint32_t cell = width / count;
    AbImage row{};
    uint32_t x = 0;
    for (const AbImage* image : sources) {
        const auto pane = ab_preview(*image, cell);
        if (x == 0) row = canvas(count * pane.width, pane.height);
        blit(row, x, 0, pane, {0, 0, pane.width, pane.height});
        x += pane.width;
    }
    return row;
}

}  // namespace

int ab_diff(std::span<const std::string> args) {
    if (args.size() < 2 || args.size() % 2 != 0)
        throw std::invalid_argument("diff RETAIL.png PORT.png [--out DIR] [--threshold N] [--top N] "
                                    "[--preview-width W] [--roi NAME:x,y,w,h] [--probe NAME:u,v]");
    const AbImage left = load(args[0]), right = load(args[1]);
    if (left.width != right.width || left.height != right.height)
        throw std::invalid_argument("image dimensions differ: " + std::to_string(left.width) + "x" +
            std::to_string(left.height) + " vs " + std::to_string(right.width) + "x" + std::to_string(right.height));
    uint32_t preview = 1280, top = 3;
    uint32_t threshold = 10;
    std::map<std::string, Rect> zones;
    std::vector<std::string_view> probes;
    std::string dir = ".";
    for (size_t i = 2; i < args.size(); i += 2) {
        const auto& option = args[i];
        const auto& value = args[i + 1];
        if (option == "--out") dir = value;
        else if (option == "--top") top = number<uint32_t>(value);
        else if (option == "--preview-width") preview = number<uint32_t>(value);
        else if (option == "--threshold") threshold = number<uint32_t>(value);
        else if (option == "--probe") probes.push_back(value);
        else if (option == "--roi") {
            std::string_view spec = value;
            const auto name = label(spec);
            if (!zones.emplace(name, roi(spec, left)).second) throw std::invalid_argument("duplicate ROI " + name);
        } else throw std::invalid_argument("unknown diff option: " + option);
    }
    if (dir.empty()) throw std::invalid_argument("missing output directory");
    if (preview < 3) throw std::invalid_argument("preview width must be at least 3");
    if (threshold > 255) throw std::invalid_argument("threshold must be in [0,255]");
    std::ostringstream json;
    json << std::setprecision(15) << "{\"schema\":\"alamo.ab_diff\",\"version\":1,\"width\":" << left.width
         << ",\"height\":" << left.height << ",\"full\":";
    metrics(json, left, right, {0, 0, left.width, left.height}, threshold);
    json << ",\"rois\":{";
    for (const auto& [name, box] : zones) {
        if (name != zones.begin()->first) json << ',';
        json << std::quoted(name) << ':';
        metrics(json, left, right, box, threshold);
    }
    json << "},\"probes\":[";
    for (size_t i = 0; i < probes.size(); ++i) {
        if (i) json << ',';
        probe(json, probes[i], left, right);
    }
    json << ']';
    std::filesystem::create_directories(alamo::long_path(alamo::path_from_utf8(dir)));
    const auto inputs = args.first(2);
    AbImage heat = canvas(left.width, left.height);
    const auto tiles = heatmap(left, right, heat, threshold);
    json << ",\"crops\":[";
    for (size_t i = 0; i < top && i < tiles.size(); ++i) {
        const Rect box = tiles[i].bounds();
        auto crop = canvas(box.width * 3, box.height);
        blit(crop, 0, 0, left, box);
        blit(crop, box.width, 0, right, box);
        blit(crop, box.width * 2, 0, heat, box);
        const std::string file = "crop-" + std::to_string(i + 1) + ".png";
        save(dir + "/" + file, crop, inputs);
        if (i) json << ',';
        json << "{\"x\":" << box.x << ",\"y\":" << box.y << ",\"width\":" << box.width
             << ",\"height\":" << box.height << ",\"file\":" << std::quoted(file) << '}';
    }
    json << ']';
    save(dir + "/heatmap.png", heat, inputs);
    save(dir + "/overview.png", panels(preview, {&left, &right}), inputs);
    save(dir + "/composite.png", panels(preview, {&left, &right, &heat}), inputs);
    json << ",\"heatmap\":\"heatmap.png\",\"overview\":\"overview.png\",\"composite\":\"composite.png\"";
    std::cout << json.str() << "}\n";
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
