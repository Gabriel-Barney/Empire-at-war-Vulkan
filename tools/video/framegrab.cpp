// framegrab - still frames from a video file, for setting a retail capture beside a port screenshot.
//
//   framegrab <video> <outdir> [--width W] [--indexed] <seconds>...
// --indexed writes frame-N.png and prints "frame N timestamp" in Media Foundation's 100 ns units.
//
// Media Foundation decodes the video (any container / codec Windows can play: the Radeon ReLive / GeForce MP4 captures
// included). For each <seconds> (decimal) it seeks there and writes the first frame at or after it as
// <outdir>\f_<seconds>.png (RGBA, top row first). --width W scales the frame to W pixels wide (aspect kept, box filter)
// so a 3840 x 2160 capture can be compared with a 1280 x 720 port shot. Prints the video size and one line per frame
// written; a time past the end is skipped with a note. Exit 0, or 1 when the video cannot be opened or decoded, 2 on bad
// arguments.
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
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <string>
#include <vector>

#include "alamo/render/png.hpp"

namespace {

template <class T>
struct Com {
    T* p = nullptr;
    Com() = default;
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    ~Com() {
        if (p) p->Release();
    }
    T** put() { return &p; }
    T* operator->() const { return p; }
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
    std::vector<double> times;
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
        times.push_back(t);
    }
    if (times.empty()) return usage();
    std::setvbuf(stdout, nullptr, _IONBF, 0);  // progress shows as each frame lands, also through a pipe

    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) || FAILED(MFStartup(MF_VERSION))) {
        std::fprintf(stderr, "framegrab: Media Foundation did not start\n");
        return 1;
    }
    int rc = 0;
    {
        Com<IMFAttributes> attr;
        MFCreateAttributes(attr.put(), 1);
        attr->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);  // decoder output converted to RGB32
        Com<IMFSourceReader> reader;
        HRESULT hr = MFCreateSourceReaderFromURL(video.c_str(), attr.p, reader.put());
        if (FAILED(hr)) {
            std::fprintf(stderr, "framegrab: cannot open %s (0x%08lx)\n", utf8(video).c_str(), static_cast<unsigned long>(hr));
            rc = 1;
        } else {
            const auto stream = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
            Com<IMFMediaType> type;
            MFCreateMediaType(type.put());
            type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
            hr = reader->SetCurrentMediaType(stream, nullptr, type.p);
            Com<IMFMediaType> cur;
            UINT32 w = 0, h = 0;
            if (SUCCEEDED(hr)) hr = reader->GetCurrentMediaType(stream, cur.put());
            if (SUCCEEDED(hr)) hr = MFGetAttributeSize(cur.p, MF_MT_FRAME_SIZE, &w, &h);
            if (FAILED(hr) || w == 0 || h == 0) {
                std::fprintf(stderr, "framegrab: no RGB32 video stream (0x%08lx)\n", static_cast<unsigned long>(hr));
                rc = 1;
            } else {
                const uint32_t out_w = want_w > 0 && want_w < w ? want_w : w;
                const auto out_h = std::max(1u, static_cast<uint32_t>(static_cast<uint64_t>(h) * out_w / w));
                LONGLONG duration = 0;  // 100 ns units; 0 when the source does not say
                PROPVARIANT dur;
                PropVariantInit(&dur);
                if (SUCCEEDED(reader->GetPresentationAttribute(static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION, &dur)) &&
                    dur.vt == VT_UI8)
                    duration = static_cast<LONGLONG>(dur.uhVal.QuadPart);
                PropVariantClear(&dur);
                std::printf("video %ux%u, %.2f s -> frames %ux%u\n", w, h, static_cast<double>(duration) / 1e7, out_w, out_h);
                for (size_t i = 0; i < times.size(); ++i) {
                    const double t = times[i];
                    const auto target = std::llround(t * 1e7);
                    if (duration > 0 && target >= duration) {
                        std::printf("skip %.2f s: past the end\n", t);
                        continue;
                    }
                    PROPVARIANT pos;
                    InitPropVariantFromInt64(target, &pos);
                    hr = reader->SetCurrentPosition(GUID_NULL, pos);
                    PropVariantClear(&pos);
                    if (FAILED(hr)) {
                        std::fprintf(stderr, "framegrab: cannot seek to %.7f s\n", t);
                        rc = 1;
                        break;
                    }
                    for (;;) {
                        DWORD flags = 0;
                        LONGLONG ts = 0;
                        Com<IMFSample> sample;
                        hr = reader->ReadSample(stream, 0, nullptr, &flags, &ts, sample.put());
                        if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) break;
                        if (!sample.p) continue;
                        if (ts < target) continue;  // The seek can land at an earlier keyframe.
                        Com<IMFMediaBuffer> buf;
                        if (FAILED(sample->ConvertToContiguousBuffer(buf.put()))) break;
                        BYTE* px = nullptr;
                        DWORD len = 0;
                        if (FAILED(buf->Lock(&px, nullptr, &len))) break;
                        const auto stride = static_cast<LONG>(w * 4);
                        if (len >= static_cast<DWORD>(stride) * h) {
                            const std::vector<uint8_t> rgba = to_rgba(px, stride, w, h, out_w, out_h);
                            wchar_t name[64];
                            if (indexed) std::swprintf(name, 64, L"\\frame-%zu.png", i);
                            else std::swprintf(name, 64, L"\\f_%07.2f.png", t);
                            const std::string path = utf8(outdir + name);
                            if (alamo::render::write_png_rgba(path, out_w, out_h, rgba)) {
                                if (indexed) std::printf("frame %zu %lld\n", i, ts);
                                else std::printf("wrote %s (frame at %.2f s)\n", path.c_str(), static_cast<double>(ts) / 1e7);
                            } else {
                                std::fprintf(stderr, "framegrab: cannot write %s\n", path.c_str());
                                rc = 1;
                            }
                        }
                        buf->Unlock();
                        break;
                    }
                }
            }
        }
    }
    MFShutdown();
    CoUninitialize();
    return rc;
}
