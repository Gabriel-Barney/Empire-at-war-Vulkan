// bikframes - decoded frames of a Bink movie as PNGs, through the engine's own decoder (alamo::video::BinkDecoder).
//
//   bikframes <movie.bik> <outdir> [--no-alpha] <frame>...
//
// Shows what the game uploads for a movie: frame N (0-based) is written as <outdir>\b_<N>.png, RGBA with the file's
// alpha plane (straight, as the HUD draws an Alpha movie; --no-alpha: A = 255, as a movie without Movies.xml Alpha).
// Prints the header (size, frame rate, frame count, Bink version, alpha plane) and per frame the mean RGB of the
// pixels with A > 0 and the mean A, so a faint or colourless decode shows in numbers too. Exit 0, 1 when the movie
// cannot be opened or a PNG cannot be written, 2 on bad arguments.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "alamo/render/png.hpp"
#include "alamo/video/video.hpp"

namespace {

int usage() {
    std::fprintf(stderr, "usage: bikframes <movie.bik> <outdir> [--no-alpha] <frame>...\n");
    return 2;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) return usage();
    const std::string movie = argv[1], outdir = argv[2];
    alamo::video::OpenOptions opt;
    std::vector<int64_t> frames;
    for (int i = 3; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--no-alpha") {
            opt.alpha = false;
            continue;
        }
        char* end = nullptr;
        const long long n = std::strtoll(argv[i], &end, 10);
        if (end == argv[i] || *end != '\0' || n < 0) return usage();
        frames.push_back(n);
    }
    if (frames.empty()) return usage();
    std::sort(frames.begin(), frames.end());

    std::ifstream in(movie, std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (bytes.empty()) {
        std::fprintf(stderr, "bikframes: cannot read %s\n", movie.c_str());
        return 1;
    }
    std::string err;
    std::unique_ptr<alamo::video::BinkDecoder> d = alamo::video::BinkDecoder::open_memory(std::move(bytes), opt, &err);
    if (!d) {
        std::fprintf(stderr, "bikframes: %s: %s\n", movie.c_str(), err.c_str());
        return 1;
    }
    const alamo::video::VideoInfo& vi = d->info();
    std::string tag;
    for (int i = 0; i < 4; ++i) tag += static_cast<char>((vi.codec_tag >> (8 * i)) & 0xFF);
    std::printf("%dx%d, %d/%d fps, %lld frames, %s, alpha plane %s (kept %s)\n", vi.width, vi.height, vi.fps_num, vi.fps_den,
                static_cast<long long>(vi.frame_count), tag.c_str(), vi.file_alpha ? "yes" : "no", vi.has_alpha ? "yes" : "no");
    int rc = 0;
    alamo::video::VideoFrame f;
    size_t next = 0;
    while (next < frames.size() && d->next_frame(f)) {
        if (f.index != frames[next]) continue;
        while (next < frames.size() && frames[next] == f.index) ++next;
        const uint8_t* px = f.data.data() + f.plane_offset[0];
        const int stride = f.plane_stride[0];
        std::vector<uint8_t> rgba(static_cast<size_t>(f.width) * static_cast<size_t>(f.height) * 4);
        double sum[3] = {0, 0, 0}, asum = 0;
        size_t lit = 0;
        for (int y = 0; y < f.height; ++y)
            for (int x = 0; x < f.width; ++x) {
                const uint8_t* p = px + static_cast<ptrdiff_t>(y) * stride + static_cast<ptrdiff_t>(x) * 4;
                std::copy(p, p + 4, &rgba[(static_cast<size_t>(y) * static_cast<size_t>(f.width) + static_cast<size_t>(x)) * 4]);
                asum += p[3];
                if (p[3] > 0) {
                    for (int c = 0; c < 3; ++c) sum[c] += p[c];
                    ++lit;
                }
            }
        const double n = lit ? static_cast<double>(lit) : 1.0;
        const std::string path = outdir + "/b_" + std::to_string(f.index) + ".png";
        if (!alamo::render::write_png_rgba(path, static_cast<uint32_t>(f.width), static_cast<uint32_t>(f.height), rgba)) {
            std::fprintf(stderr, "bikframes: cannot write %s\n", path.c_str());
            rc = 1;
            continue;
        }
        std::printf("frame %lld -> %s: mean RGB (A > 0) %.0f %.0f %.0f, mean A %.1f, %.1f%% of pixels A > 0\n",
                    static_cast<long long>(f.index), path.c_str(), sum[0] / n, sum[1] / n, sum[2] / n,
                    asum / static_cast<double>(f.width * f.height), 100.0 * static_cast<double>(lit) / static_cast<double>(f.width * f.height));
    }
    if (next < frames.size()) std::printf("frames from %lld on: past the end (%s)\n", static_cast<long long>(frames[next]), d->error().c_str());
    return rc;
}
