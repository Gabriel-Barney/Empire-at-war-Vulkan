#include "ab_capture.hpp"
#include "ab_diff.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <dxgi1_2.h>
#include <tlhelp32.h>
#include <wrl/client.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <exception>
#include <filesystem>
#include <future>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>

#include "alamo/core/host_fs.hpp"
#include "alamo/render/png.hpp"

namespace {

using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;

struct Options {
    HWND hwnd = nullptr;
    DWORD pid = 0;
    std::optional<RECT> rect, watch;
    std::filesystem::path out;
    uint64_t count = 0;
    Clock::duration interval{};
    uint32_t preview = 0;
    double threshold = 0;
    bool dedup = false, guard = false;
};

template <typename T>
T number(std::string_view arg, std::string_view flag) {
    T n{};
    const auto end = arg.data() + arg.size();
    const auto result = std::from_chars(arg.data(), end, n);
    if (result.ec != std::errc{} || result.ptr != end)
        throw std::invalid_argument("invalid number for " + std::string(flag));
    return n;
}

RECT rectangle(std::string_view arg, std::string_view flag) {
    LONG xywh[4]{};
    for (int i = 0; i < 4; ++i) {
        auto comma = arg.find(',');
        if ((comma == arg.npos) != (i == 3)) throw std::invalid_argument("expected x,y,width,height");
        xywh[i] = number<LONG>(arg.substr(0, comma), flag);
        if (comma != arg.npos) arg.remove_prefix(comma + 1);
    }
    const auto [x, y, w, h] = xywh;
    if (w <= 0 || h <= 0 || x > LONG_MAX - w || y > LONG_MAX - h)
        throw std::invalid_argument("invalid rectangle for " + std::string(flag));
    return {x, y, x + w, y + h};
}

Options parse(std::span<const std::string> args) {
    Options o;
    bool threshold_set = false;
    while (!args.empty()) {
        const std::string& key = args.front();
        args = args.subspan(1);
        if (key == "--dedup") {
            o.dedup = true;
            continue;
        }
        if (key == "--guard") {
            o.guard = true;
            continue;
        }
        if (args.empty()) throw std::invalid_argument("missing value for " + key);
        const std::string& value = args.front();
        args = args.subspan(1);
        if (key == "--hwnd") {
            o.hwnd = reinterpret_cast<HWND>(number<uintptr_t>(value, key));
            if (!o.hwnd) throw std::invalid_argument("--hwnd must be nonzero");
        } else if (key == "--pid") {
            o.pid = number<DWORD>(value, key);
            if (!o.pid) throw std::invalid_argument("--pid must be positive");
        } else if (key == "--rect") {
            o.rect = rectangle(value, key);
        } else if (key == "--out") {
            o.out = alamo::path_from_utf8(value);
        } else if (key == "--count") {
            o.count = number<uint64_t>(value, key);
            if (!o.count) throw std::invalid_argument("--count must be positive");
        } else if (key == "--every") {
            const double seconds = number<double>(value, key);
            if (!(seconds >= 1e-9 && seconds <= 86400)) throw std::invalid_argument("invalid --every interval");
            o.interval = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(seconds));
        } else if (key == "--preview-width") {
            o.preview = number<uint32_t>(value, key);
            if (!o.preview) throw std::invalid_argument("--preview-width must be positive");
        } else if (key == "--watch-roi") {
            o.watch = rectangle(value, key);
        } else if (key == "--change-threshold") {
            threshold_set = true;
            o.threshold = number<double>(value, key);
            if (!(o.threshold >= 0 && o.threshold <= 255))
                throw std::invalid_argument("--change-threshold must be in [0,255]");
        } else {
            throw std::invalid_argument("unknown capture option " + key);
        }
    }
    if (o.out.empty() || (o.hwnd != nullptr) == o.rect.has_value())
        throw std::invalid_argument("provide --out DIR and either --hwnd N or --rect x,y,width,height");
    if ((o.pid || o.guard) && !o.hwnd) throw std::invalid_argument("--guard and --pid require --hwnd");
    if (threshold_set && !o.watch) throw std::invalid_argument("--change-threshold requires --watch-roi");
    if (!o.count && !o.interval.count()) o.count = 1;
    return o;
}

bool visible(HWND hwnd, RECT& rect) {
    DWORD cloaked = 0;
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return false;
    DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
    return !cloaked && GetWindowRect(hwnd, &rect) && !IsRectEmpty(&rect);
}

void check_exclusive(DWORD pid) {
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) throw std::runtime_error("cannot enumerate game processes");
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    bool found = false;
    for (BOOL ok = Process32FirstW(snapshot, &entry); ok; ok = Process32NextW(snapshot, &entry)) {
        if (entry.th32ProcessID != pid &&
            (!_wcsicmp(entry.szExeFile, L"starwarsg.exe") || !_wcsicmp(entry.szExeFile, L"alamo_game.exe"))) {
            found = true;
            break;
        }
    }
    const auto error = GetLastError();
    CloseHandle(snapshot);
    if (found) throw std::runtime_error("another game is running");
    if (error != ERROR_NO_MORE_FILES) throw std::runtime_error("cannot enumerate game processes");
}

// Mirror ab_guards.check_capture on each sample, including owned popups above the target.
void check_window(const Options& o, const RECT& bounds) {
    if (!o.hwnd) return;
    DWORD pid = 0;
    RECT current{};
    if (!GetWindowThreadProcessId(o.hwnd, &pid) || pid != o.pid || !visible(o.hwnd, current) ||
        !EqualRect(&current, &bounds))
        throw std::runtime_error("game window closed, moved or changed owner");
    if (!o.guard) return;
    if (GetForegroundWindow() != o.hwnd) throw std::runtime_error("game lost foreground");
    struct Scan {
        HWND target;
        RECT bounds;
        bool reached = false;
    } scan{o.hwnd, bounds};
    EnumWindows([](HWND hwnd, LPARAM data) -> BOOL {
        auto& s = *reinterpret_cast<Scan*>(data);
        if (hwnd == s.target) {
            s.reached = true;
            return FALSE;
        }
        RECT other{}, overlap{};
        return !(visible(hwnd, other) && IntersectRect(&overlap, &s.bounds, &other));
    }, reinterpret_cast<LPARAM>(&scan));
    if (!scan.reached) throw std::runtime_error("game is occluded or no longer visible");
}

int64_t epoch_ms() {
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

void convert(const void* bgra, size_t pitch, AbImage& image) {
    for (uint32_t y = 0; y < image.height; ++y) {
        const auto* src = static_cast<const uint8_t*>(bgra) + y * pitch;
        auto* dst = image.rgba.data() + static_cast<size_t>(y) * image.width * 4;
        for (uint32_t x = 0; x < image.width; ++x, src += 4, dst += 4) {
            dst[0] = src[2];
            dst[1] = src[1];
            dst[2] = src[0];
            dst[3] = 255;
        }
    }
}

// Duplication is per output. Keep both the session and the cropped staging texture for the burst.
// Rotated and spanning rectangles use Windows' physical-pixel GDI coordinates instead.
class Duplication {
    ComPtr<IDXGIOutputDuplication> stream_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<ID3D11Texture2D> staging_;
    D3D11_BOX box_{};
    bool populated_ = false;

    void open(IDXGIAdapter1* adapter, IDXGIOutput* output, const RECT& monitor, const RECT& bounds) {
        ComPtr<IDXGIOutput1> output1;
        ComPtr<ID3D11Device> device;
        if (FAILED(output->QueryInterface(IID_PPV_ARGS(&output1))) ||
            FAILED(D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                     &device, nullptr, &context_)))
            return;
        box_ = {static_cast<UINT>(bounds.left - monitor.left), static_cast<UINT>(bounds.top - monitor.top), 0,
                static_cast<UINT>(bounds.right - monitor.left), static_cast<UINT>(bounds.bottom - monitor.top), 1};
        D3D11_TEXTURE2D_DESC texture{};
        texture.Width = box_.right - box_.left;
        texture.Height = box_.bottom - box_.top;
        texture.MipLevels = texture.ArraySize = texture.SampleDesc.Count = 1;
        texture.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        texture.Usage = D3D11_USAGE_STAGING;
        texture.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (SUCCEEDED(device->CreateTexture2D(&texture, nullptr, &staging_)))
            output1->DuplicateOutput(device.Get(), &stream_);
    }

public:
    explicit Duplication(const RECT& bounds) {
        ComPtr<IDXGIFactory1> factory;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return;
        ComPtr<IDXGIAdapter1> adapter;
        for (UINT i = 0; SUCCEEDED(factory->EnumAdapters1(i, &adapter)); ++i) {
            ComPtr<IDXGIOutput> output;
            for (UINT j = 0; SUCCEEDED(adapter->EnumOutputs(j, &output)); ++j) {
                DXGI_OUTPUT_DESC desc{};
                RECT overlap{};
                if (SUCCEEDED(output->GetDesc(&desc)) && desc.AttachedToDesktop &&
                    desc.Rotation == DXGI_MODE_ROTATION_IDENTITY &&
                    IntersectRect(&overlap, &bounds, &desc.DesktopCoordinates) && EqualRect(&overlap, &bounds)) {
                    open(adapter.Get(), output.Get(), desc.DesktopCoordinates, bounds);
                    return;
                }
            }
        }
    }

    bool read(AbImage& image, int64_t& timestamp) {
        if (!stream_) return false;
        DXGI_OUTDUPL_FRAME_INFO info{};
        ComPtr<IDXGIResource> frame;
        const HRESULT hr = stream_->AcquireNextFrame(populated_ ? 0u : 32u, &info, &frame);
        timestamp = epoch_ms();
        if (SUCCEEDED(hr)) {
            // A pointer-only update can be the first notification. Its surface may be entirely black.
            const bool has_image = info.LastPresentTime.QuadPart != 0;
            ComPtr<ID3D11Texture2D> src;
            if (has_image && SUCCEEDED(frame.As(&src))) {
                context_->CopySubresourceRegion(staging_.Get(), 0, 0, 0, 0, src.Get(), 0, &box_);
            }
            const HRESULT released = stream_->ReleaseFrame();
            if ((has_image && !src) || FAILED(released)) {
                stream_.Reset();
                return false;
            }
            if (!has_image && !populated_) return false;
        } else if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
            if (!populated_) return false;
        } else {
            stream_.Reset();
            return false;
        }
        // No update on a static desktop: staging still holds the latest desktop pixels.
        D3D11_MAPPED_SUBRESOURCE map{};
        if (FAILED(context_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &map))) {
            stream_.Reset();
            return false;
        }
        convert(map.pData, map.RowPitch, image);
        context_->Unmap(staging_.Get(), 0);
        if (!populated_) {
            for (size_t i = 0; i < image.rgba.size(); i += 4) {
                if (image.rgba[i] || image.rgba[i + 1] || image.rgba[i + 2]) {
                    populated_ = true;
                    break;
                }
            }
            if (!populated_) return false;  // Confirm a black first frame with an independent capture.
        }
        return true;
    }
};

const char* fallback(HWND hwnd, const RECT& bounds, AbImage& image, int64_t& timestamp) {
    const LONG width = bounds.right - bounds.left, height = bounds.bottom - bounds.top;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;  // top-down
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void* pixels = nullptr;
    HDC screen = GetDC(nullptr);
    HDC memory = screen ? CreateCompatibleDC(screen) : nullptr;
    HBITMAP bitmap = memory ? CreateDIBSection(screen, &info, DIB_RGB_COLORS, &pixels, nullptr, 0) : nullptr;
    HGDIOBJ old = bitmap ? SelectObject(memory, bitmap) : nullptr;
    const char* backend = nullptr;
    if (old) {
        if (hwnd && !IsHungAppWindow(hwnd) && PrintWindow(hwnd, memory, PW_RENDERFULLCONTENT)) {
            GdiFlush();
            // Hardware-rendered windows can report success while returning a black bitmap.
            auto* data = static_cast<const uint32_t*>(pixels);
            if (std::any_of(data, data + image.rgba.size() / 4, [](uint32_t px) { return px & 0x00ffffffu; }))
                backend = "printwindow";
        }
        if (!backend && BitBlt(memory, 0, 0, width, height, screen, bounds.left, bounds.top, SRCCOPY | CAPTUREBLT)) {
            GdiFlush();
            backend = "gdi";
        }
        if (backend) {
            timestamp = epoch_ms();
            convert(pixels, static_cast<size_t>(width) * 4, image);
        }
        SelectObject(memory, old);
    }
    if (bitmap) DeleteObject(bitmap);
    if (memory) DeleteDC(memory);
    if (screen) ReleaseDC(nullptr, screen);
    if (!backend) throw std::runtime_error("desktop duplication and GDI capture failed");
    return backend;
}

double roi_mae(const RECT& roi, const AbImage& a, const AbImage& b) {
    uint64_t sum = 0;
    for (LONG y = roi.top; y < roi.bottom; ++y) {
        size_t i = (static_cast<size_t>(y) * a.width + static_cast<size_t>(roi.left)) * 4;
        for (LONG x = roi.left; x < roi.right; ++x, i += 4) {
            for (size_t c = 0; c < 3; ++c)
                sum += static_cast<unsigned>(std::abs(a.rgba[i + c] - b.rgba[i + c]));
        }
    }
    return static_cast<double>(sum) / (3.0 * (roi.right - roi.left) * (roi.bottom - roi.top));
}

void write_image(const std::filesystem::path& path, const AbImage& image) {
    // CREATE_NEW also protects earlier evidence if a PID is reused or the clock moves backwards.
    const auto full = alamo::long_path(path);
    HANDLE file = CreateFileW(full.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) throw std::runtime_error("cannot create " + alamo::path_to_utf8(path));
    CloseHandle(file);
    const auto name = alamo::path_to_utf8(path);
    if (!alamo::render::write_png_rgba(name, image.width, image.height, image.rgba)) {
        DeleteFileW(full.c_str());
        throw std::runtime_error("cannot write " + name);
    }
}

struct Sample {
    std::shared_ptr<const AbImage> image;
    int64_t epoch_ms;
    uint64_t index;
    const char* backend;
    double mae;
};

std::string encode(const Options& o, const RECT& bounds, const Sample& sample) {
    const auto& image = *sample.image;
    const auto stem = "capture_" + std::to_string(sample.epoch_ms) + "_" + std::to_string(GetCurrentProcessId()) +
                      "_" + std::to_string(sample.index);
    const auto path = stem + ".png";
    write_image(o.out / path, image);
    std::ostringstream line;
    line << "{\"schema\":\"alamo.ab_capture\",\"version\":1,\"epoch_ms\":" << sample.epoch_ms
         << ",\"path\":\"" << path << "\",\"rect\":["
         << bounds.left << ',' << bounds.top << ',' << bounds.right << ',' << bounds.bottom
         << "],\"backend\":\"" << sample.backend << '"';
    if (o.preview) {
        const auto preview = stem + "_preview.png";
        write_image(o.out / preview, ab_preview(image, o.preview));
        line << ",\"preview\":\"" << preview << '"';
    }
    if (o.watch) {
        line.precision(17);
        line << ",\"roi_mae\":" << sample.mae << ",\"roi_changed\":"
             << (sample.mae > o.threshold ? "true" : "false");
    }
    line << '}';
    return line.str();
}

void capture(Options o) {
    if (!SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))
        throw std::runtime_error("cannot select physical-pixel coordinates");
    RECT bounds{};
    if (o.hwnd) {
        if (!o.pid) GetWindowThreadProcessId(o.hwnd, &o.pid);
        if (!visible(o.hwnd, bounds)) throw std::runtime_error("no visible target window");
    } else {
        bounds = *o.rect;
    }
    if (o.watch && (o.watch->left < 0 || o.watch->top < 0 || o.watch->right > bounds.right - bounds.left ||
                    o.watch->bottom > bounds.bottom - bounds.top))
        throw std::invalid_argument("--watch-roi falls outside the capture");
    const LONG left = GetSystemMetrics(SM_XVIRTUALSCREEN), top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    if (bounds.left < left || bounds.top < top ||
        bounds.right > left + GetSystemMetrics(SM_CXVIRTUALSCREEN) ||
        bounds.bottom > top + GetSystemMetrics(SM_CYVIRTUALSCREEN))
        throw std::invalid_argument("capture rectangle is outside the desktop");
    const auto width = static_cast<uint32_t>(bounds.right - bounds.left);
    const auto height = static_cast<uint32_t>(bounds.bottom - bounds.top);
    std::filesystem::create_directories(alamo::long_path(o.out));
    Duplication desktop(bounds);
    std::shared_ptr<const AbImage> previous;

    // Four in flight keeps expensive PNG checksums off the sample clock while bounding memory at 4K.
    // Wait for the oldest job first so the JSONL stream is ordered even when disks complete out of order.
    std::deque<std::future<std::string>> jobs;
    auto publish = [&] {
        auto job = std::move(jobs.front());
        jobs.pop_front();
        const auto line = job.get();
        if (std::puts(line.c_str()) == EOF || std::fflush(stdout) != 0)
            throw std::runtime_error("cannot publish capture record");
    };
    auto next = Clock::now();
    std::exception_ptr error;
    try {
        for (uint64_t i = 0; !o.count || i < o.count; ++i) {
            while (!jobs.empty() && (jobs.size() == 4 || jobs.front().wait_until(next) == std::future_status::ready))
                publish();
            if (o.interval.count()) std::this_thread::sleep_until(next);
            next += o.interval;
            if (o.guard) check_exclusive(o.pid);
            check_window(o, bounds);
            auto image = std::make_shared<AbImage>();
            image->width = width;
            image->height = height;
            image->rgba.resize(static_cast<size_t>(width) * height * 4);
            int64_t timestamp = 0;
            // PrintWindow can return a cropped logical surface for DPI-virtualized retail windows.
            // A guarded capture already established that the physical screen rectangle is visible.
            const char* backend = desktop.read(*image, timestamp) ? "dxgi" :
                                  fallback(o.guard ? nullptr : o.hwnd, bounds, *image, timestamp);
            check_window(o, bounds);
            if (o.dedup && previous && previous->rgba == image->rgba) continue;
            const double mae = o.watch && previous ? roi_mae(*o.watch, *image, *previous) : 0;
            if (o.dedup || o.watch) previous = image;
            jobs.push_back(std::async(std::launch::async, encode, o, bounds, Sample{image, timestamp, i, backend, mae}));
        }
    } catch (...) {
        error = std::current_exception();
    }
    // On a lost foreground still report everything captured while the target was visible.
    while (!jobs.empty()) publish();
    if (error) std::rethrow_exception(error);
}

}  // namespace

int ab_capture(std::span<const std::string> args) {
    try {
        capture(parse(args));
        return 0;
    } catch (const std::invalid_argument& e) {
        std::fprintf(stderr, "ab_tool capture: %s\n", e.what());
        return 2;
    }
}
