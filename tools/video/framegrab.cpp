// framegrab - still frames from a video file, for setting a retail capture beside a port screenshot.
//
//   framegrab <video> <outdir> [--width W] [--indexed] <seconds>...
// --indexed writes frame-N.png and prints "frame N timestamp" in Media Foundation's 100 ns units.
//
// Media Foundation decodes the video (any container / codec Windows can play: the Radeon ReLive / GeForce MP4 captures
// included). Requested timestamps are decoded in chronological order (stepping forward on gaps under 5 s instead of
// re-seeking) and written asynchronously as compressed 24-bit RGB PNGs (top row first) at <outdir>\f_<seconds>.png (or
// frame-N.png with --indexed, preserving the original CLI index). --width W scales the frame to W pixels wide (aspect
// kept, box filter) so a 3840 x 2160 capture can be compared with a 1280 x 720 port shot. Prints the video size and one
// line per frame written; a time past the end is skipped with a note. Exit 0, or 1 when the video cannot be opened or
// decoded, 2 on bad arguments.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <propvarutil.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <deque>
#include <future>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "alamo/render/png.hpp"
#include "com.hpp"

namespace {

// Gaps shorter than 5 s step forward with ReadSample to avoid repeated GOP keyframe re-decodes.
constexpr LONGLONG kForwardScanLimit = 50'000'000;  // 5 s in Media Foundation 100 ns units
// Four in flight overlaps PNG compression with video decode while bounding 4K frame memory.
constexpr size_t kMaxInFlight = 4;

struct FrameRequest {
    size_t index = 0;
    double seconds = 0.0;
    LONGLONG target = 0;
};

struct WriteResult {
    bool ok = false;
    size_t index = 0;
    LONGLONG ts = 0;
    std::string path;
};

std::string utf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

// BGRX rows (stride bytes apart) -> RGBA at out_w x out_h, box-filtered when smaller.
std::vector<uint8_t> to_rgba(const BYTE* px, LONG stride, uint32_t w, uint32_t h, uint32_t out_w, uint32_t out_h) {
    std::vector<uint8_t> out(static_cast<size_t>(out_w) * out_h * 4);
    if (out_w == w && out_h == h) {
        for (uint32_t y = 0; y < h; ++y) {
            const BYTE* src = px + static_cast<ptrdiff_t>(y) * stride;
            uint8_t* dst = out.data() + static_cast<size_t>(y) * w * 4;
            for (uint32_t x = 0; x < w; ++x, src += 4, dst += 4) {
                dst[0] = src[2];
                dst[1] = src[1];
                dst[2] = src[0];
                dst[3] = 255;
            }
        }
        return out;
    }
    for (uint32_t oy = 0; oy < out_h; ++oy) {
        const uint32_t y0 = static_cast<uint32_t>(static_cast<uint64_t>(oy) * h / out_h);
        const uint32_t y1 = std::max(y0 + 1, static_cast<uint32_t>(static_cast<uint64_t>(oy + 1) * h / out_h));
        for (uint32_t ox = 0; ox < out_w; ++ox) {
            const uint32_t x0 = static_cast<uint32_t>(static_cast<uint64_t>(ox) * w / out_w);
            const uint32_t x1 = std::max(x0 + 1, static_cast<uint32_t>(static_cast<uint64_t>(ox + 1) * w / out_w));
            uint32_t sum[3] = {0, 0, 0}, n = 0;
            for (uint32_t y = y0; y < y1; ++y) {
                const BYTE* row = px + static_cast<ptrdiff_t>(y) * stride;
                for (uint32_t x = x0; x < x1; ++x) {
                    sum[0] += row[x * 4 + 2];
                    sum[1] += row[x * 4 + 1];
                    sum[2] += row[x * 4 + 0];
                    ++n;
                }
            }
            uint8_t* o = &out[(static_cast<size_t>(oy) * out_w + ox) * 4];
            for (int c = 0; c < 3; ++c) o[c] = static_cast<uint8_t>((sum[c] + n / 2) / n);
            o[3] = 255;
        }
    }
    return out;
}

LONG default_stride(IMFMediaType* type, uint32_t w) {
    const LONG min_stride = static_cast<LONG>(w * 4);
    UINT32 raw = 0;
    if (type && SUCCEEDED(type->GetUINT32(MF_MT_DEFAULT_STRIDE, &raw))) {
        const auto s = static_cast<LONG>(raw);
        if (s > LONG_MIN && (s >= min_stride || s <= -min_stride)) return s;
    }
    return min_stride;
}

HRESULT open_reader(const std::wstring& video, bool hardware, Com<IMFSourceReader>& reader,
                    UINT32& width, UINT32& height, LONG& stride) {
    width = 0;
    height = 0;
    stride = 0;
    reader.reset();

    Com<IMFAttributes> attr;
    HRESULT hr = MFCreateAttributes(attr.put(), hardware ? 2u : 1u);
    if (FAILED(hr)) return hr;
    attr->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);  // decoder output converted to RGB32
    if (hardware) attr->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    hr = MFCreateSourceReaderFromURL(video.c_str(), attr.p, reader.put());
    if (FAILED(hr)) return hr;

    const auto stream = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
    Com<IMFMediaType> type;
    hr = MFCreateMediaType(type.put());
    if (SUCCEEDED(hr)) hr = type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    if (SUCCEEDED(hr)) hr = type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
    if (SUCCEEDED(hr)) hr = reader->SetCurrentMediaType(stream, nullptr, type.p);
    Com<IMFMediaType> cur;
    if (SUCCEEDED(hr)) hr = reader->GetCurrentMediaType(stream, cur.put());
    if (SUCCEEDED(hr)) hr = MFGetAttributeSize(cur.p, MF_MT_FRAME_SIZE, &width, &height);
    if (SUCCEEDED(hr) && (width == 0 || height == 0)) hr = E_FAIL;
    if (SUCCEEDED(hr)) stride = default_stride(cur.p, width);
    return hr;
}

int usage() {
    std::fwprintf(stderr, L"usage: framegrab <video> <outdir> [--width W] [--indexed] <seconds>...\n");
    return 2;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc < 4) return usage();
    const std::wstring video = argv[1], outdir = argv[2];
    uint32_t want_w = 0;
    bool indexed = false;
    std::vector<FrameRequest> requests;
    for (int i = 3; i < argc; ++i) {
        const std::wstring a = argv[i];
        if (a == L"--indexed") {
            indexed = true;
            continue;
        }
        if (a == L"--width") {
            if (++i >= argc) return usage();
            want_w = static_cast<uint32_t>(std::wcstoul(argv[i], nullptr, 10));
            continue;
        }
        wchar_t* end = nullptr;
        const double t = std::wcstod(argv[i], &end);
        if (end == argv[i] || *end || !std::isfinite(t) || t < 0.0 || t >= 9e11) return usage();
        requests.push_back({requests.size(), t, std::llround(t * 1e7)});
    }
    if (requests.empty()) return usage();
    std::stable_sort(requests.begin(), requests.end(), [](const FrameRequest& a, const FrameRequest& b) {
        return a.target != b.target ? a.target < b.target : a.seconds < b.seconds;
    });
    std::setvbuf(stdout, nullptr, _IONBF, 0);  // progress shows as each frame lands, also through a pipe

    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) || FAILED(MFStartup(MF_VERSION))) {
        std::fprintf(stderr, "framegrab: Media Foundation did not start\n");
        return 1;
    }
    int rc = 0;
    {
        Com<IMFSourceReader> reader;
        UINT32 w = 0, h = 0;
        LONG stride = 0;
        HRESULT hr = open_reader(video, true, reader, w, h, stride);
        if (FAILED(hr)) hr = open_reader(video, false, reader, w, h, stride);
        if (FAILED(hr)) {
            if (!reader) {
                std::fprintf(stderr, "framegrab: cannot open %s (0x%08lx)\n", utf8(video).c_str(),
                             static_cast<unsigned long>(hr));
            } else {
                std::fprintf(stderr, "framegrab: no RGB32 video stream (0x%08lx)\n", static_cast<unsigned long>(hr));
            }
            rc = 1;
        } else {
            const auto stream = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
            const uint32_t out_w = want_w > 0 && want_w < w ? want_w : w;
            const auto out_h = std::max(1u, static_cast<uint32_t>(static_cast<uint64_t>(h) * out_w / w));
            LONGLONG duration = 0;  // 100 ns units; 0 when the source does not say
            PROPVARIANT dur;
            PropVariantInit(&dur);
            if (SUCCEEDED(reader->GetPresentationAttribute(static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE),
                                                           MF_PD_DURATION, &dur)) &&
                dur.vt == VT_UI8)
                duration = static_cast<LONGLONG>(dur.uhVal.QuadPart);
            PropVariantClear(&dur);
            std::printf("video %ux%u, %.2f s -> frames %ux%u\n", w, h, static_cast<double>(duration) / 1e7, out_w, out_h);

            std::deque<std::future<WriteResult>> jobs;
            auto publish = [&] {
                auto job = std::move(jobs.front());
                jobs.pop_front();
                const WriteResult r = job.get();
                if (r.ok) {
                    if (indexed) std::printf("frame %zu %lld\n", r.index, r.ts);
                    else std::printf("wrote %s (frame at %.2f s)\n", r.path.c_str(), static_cast<double>(r.ts) / 1e7);
                } else {
                    std::fprintf(stderr, "framegrab: cannot write %s\n", r.path.c_str());
                    rc = 1;
                }
            };

            bool eof = false;
            LONGLONG last_ts = 0;
            std::shared_ptr<const std::vector<uint8_t>> last_rgba;
            std::string last_path;

            for (const FrameRequest& req : requests) {
                if (duration > 0 && req.target >= duration) {
                    while (!jobs.empty()) publish();
                    std::printf("skip %.2f s: past the end\n", req.seconds);
                    continue;
                }
                if (eof) continue;

                // Because requests are sorted chronologically, any earlier decoded frame with last_ts >= req.target
                // is also the first frame at or after req.target (duplicate or sub-frame-interval requests).
                if (!last_rgba || req.target > last_ts) {
                    const bool need_seek = !last_rgba || req.target - last_ts >= kForwardScanLimit;
                    last_rgba.reset();
                    if (need_seek) {
                        PROPVARIANT pos;
                        InitPropVariantFromInt64(req.target, &pos);
                        hr = reader->SetCurrentPosition(GUID_NULL, pos);
                        PropVariantClear(&pos);
                        if (FAILED(hr)) {
                            std::fprintf(stderr, "framegrab: cannot seek to %.7f s\n", req.seconds);
                            rc = 1;
                            break;
                        }
                    }

                    for (;;) {
                        DWORD flags = 0;
                        LONGLONG ts = 0;
                        Com<IMFSample> sample;
                        hr = reader->ReadSample(stream, 0, nullptr, &flags, &ts, sample.put());
                        if (FAILED(hr)) break;
                        if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
                            Com<IMFMediaType> changed;
                            if (SUCCEEDED(reader->GetCurrentMediaType(stream, changed.put())))
                                stride = default_stride(changed.p, w);
                        }
                        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
                            eof = true;
                            break;
                        }
                        if (!sample.p) continue;
                        if (ts < req.target) continue;  // Seek can land at an earlier keyframe, or forward scan steps past earlier frames.
                        Com<IMFMediaBuffer> buf;
                        if (FAILED(sample->ConvertToContiguousBuffer(buf.put()))) break;
                        BYTE* px = nullptr;
                        DWORD len = 0;
                        if (FAILED(buf->Lock(&px, nullptr, &len))) break;
                        const uint64_t row_bytes = static_cast<uint64_t>(stride < 0 ? -stride : stride);
                        if (static_cast<uint64_t>(len) >= row_bytes * h) {
                            const BYTE* top = stride < 0 ? px + static_cast<ptrdiff_t>(h - 1) * static_cast<ptrdiff_t>(row_bytes) : px;
                            last_rgba = std::make_shared<std::vector<uint8_t>>(to_rgba(top, stride, w, h, out_w, out_h));
                            last_ts = ts;
                        }
                        buf->Unlock();
                        break;
                    }
                    if (!last_rgba) continue;
                }

                wchar_t name[64];
                if (indexed) std::swprintf(name, 64, L"\\frame-%zu.png", req.index);
                else std::swprintf(name, 64, L"\\f_%07.2f.png", req.seconds);
                const std::string path = utf8(outdir + name);

                // In non-indexed mode, adjacent rounded timestamps can share f_XXXX.XX.png; wait before overwriting.
                if (!indexed && path == last_path) {
                    while (!jobs.empty()) publish();
                } else {
                    while (jobs.size() >= kMaxInFlight) publish();
                }
                if (!indexed) last_path = path;
                jobs.push_back(std::async(std::launch::async,
                                          [path, out_w, out_h, pixels = last_rgba, index = req.index,
                                           ts = last_ts]() -> WriteResult {
                                              const bool ok = alamo::render::write_png_rgb_from_rgba(
                                                  path, out_w, out_h, *pixels);
                                              return {ok, index, ts, path};
                                          }));
            }
            while (!jobs.empty()) publish();
        }
    }
    MFShutdown();
    CoUninitialize();
    return rc;
}
