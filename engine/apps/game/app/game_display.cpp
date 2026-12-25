#include "alamo/ui/option_fields.hpp"
#include "game_display.hpp"
#include "options_pages.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string_view>
#include <thread>

#include "alamo/core/hash.hpp"
#include "alamo/game/host_text.hpp"
#include "alamo/render/renderer.hpp"
#include "alamo/sim/pacing.hpp"

#include <windows.h>

namespace alamo::game {
using namespace ui::option;

namespace {
std::wstring monitor_device_name(HMONITOR mon) {
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof mi;
    if (!mon || !GetMonitorInfoW(mon, &mi)) return {};
    return mi.szDevice;
}

HMONITOR monitor_with_device(std::wstring_view device) {
    if (device.empty()) return nullptr;
    struct Search {
        std::wstring_view device;
        HMONITOR monitor = nullptr;
    } search{device};
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR monitor, HDC, LPRECT, LPARAM param) -> BOOL {
        auto& target = *reinterpret_cast<Search*>(param);
        if (monitor_device_name(monitor) != target.device) return TRUE;
        target.monitor = monitor;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&search));
    return search.monitor;
}

bool size_window_on_monitor(HWND wnd, uint32_t w, uint32_t h, bool borderless, HMONITOR monitor);
std::wstring changed_device;  // the monitor apply_display_mode switched (restore_display_mode puts it back)
}  // namespace

std::wstring display_device_name(void* hwnd) {
    return monitor_device_name(hwnd ? MonitorFromWindow(static_cast<HWND>(hwnd), MONITOR_DEFAULTTONEAREST)
                                    : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY));
}

std::vector<DisplayMode> display_modes(void* hwnd) {
    std::vector<DisplayMode> out;
    const std::wstring dev = display_device_name(hwnd);
    DEVMODEW dm{};
    dm.dmSize = sizeof dm;
    for (DWORD i = 0; EnumDisplaySettingsW(dev.empty() ? nullptr : dev.c_str(), i, &dm); ++i) {
        if (dm.dmBitsPerPel < 32 || dm.dmPelsWidth < 800 || dm.dmPelsHeight < 600) continue;
        const uint32_t hz = dm.dmDisplayFrequency > 1 ? static_cast<uint32_t>(dm.dmDisplayFrequency) : 0u;
        out.push_back({static_cast<uint32_t>(dm.dmPelsWidth), static_cast<uint32_t>(dm.dmPelsHeight), hz});
    }
    std::sort(out.begin(), out.end(), [](const DisplayMode& a, const DisplayMode& b) {
        return a.width != b.width ? a.width < b.width : a.height != b.height ? a.height < b.height : a.hz < b.hz;
    });
    out.erase(std::unique(out.begin(), out.end()), out.end());
    collapse_refresh_rates(out);
    return out;
}

void collapse_refresh_rates(std::vector<DisplayMode>& modes) {
    std::vector<DisplayMode> kept;
    kept.reserve(modes.size());
    for (size_t i = 0; i < modes.size(); ++i) {
        const DisplayMode& m = modes[i];
        const bool twin = i + 1 < modes.size() && modes[i + 1].width == m.width && modes[i + 1].height == m.height && modes[i + 1].hz == m.hz + 1;
        if (m.hz == 0 || !twin) kept.push_back(m);
    }
    modes = std::move(kept);
}

std::string display_mode_label(const DisplayMode& m) {
    std::string s = std::to_string(m.width) + " x " + std::to_string(m.height);
    if (m.hz) s += " (" + std::to_string(m.hz) + "Hz)";  // the original's "%d x %d (%dHz)"
    return s;
}

int32_t display_mode_index(const std::vector<DisplayMode>& modes, uint32_t w, uint32_t h, uint32_t hz) {
    int32_t best = -1, same_size = -1;
    for (size_t i = 0; i < modes.size(); ++i) {
        const DisplayMode& m = modes[i];
        if (m.width == w && m.height == h) {
            if (hz && (m.hz == hz || m.hz == hz + 1)) return static_cast<int32_t>(i);  // + 1: collapse_refresh_rates' fold
            same_size = static_cast<int32_t>(i);  // ascending rate: the last one is the highest
        }
        if (m.width <= w && m.height <= h) best = static_cast<int32_t>(i);
    }
    return same_size >= 0 ? same_size : best;
}

std::u32string clipboard_text() {
    std::u32string out;
    if (!OpenClipboard(nullptr)) return out;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (const auto* w = static_cast<const wchar_t*>(GlobalLock(h))) {
            for (size_t k = 0; w[k] != 0; ++k) {
                char32_t c = static_cast<char16_t>(w[k]);
                if (c >= 0xD800 && c < 0xDC00 && w[k + 1] >= 0xDC00 && w[k + 1] < 0xE000) {
                    c = 0x10000 + ((c - 0xD800) << 10) + (static_cast<char16_t>(w[k + 1]) - 0xDC00u);
                    ++k;
                }
                out.push_back(c);
            }
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return out;
}

namespace {
std::wstring wide(std::u32string_view text) {
    std::wstring w;
    for (char32_t c : text) {
        if (c >= 0x10000) {
            w.push_back(static_cast<wchar_t>(0xD800 + ((c - 0x10000) >> 10)));
            w.push_back(static_cast<wchar_t>(0xDC00 + ((c - 0x10000) & 0x3FF)));
        } else {
            w.push_back(static_cast<wchar_t>(c));
        }
    }
    return w;
}
}  // namespace

void show_closing_message(void* hwnd, std::u32string_view text) {
    if (hwnd) ShowWindow(static_cast<HWND>(hwnd), SW_HIDE);
    MessageBoxW(nullptr, wide(text).c_str(), L"Alamo", MB_OK | MB_ICONERROR | MB_SETFOREGROUND | MB_TOPMOST);
}

void set_clipboard_text(std::u32string_view text) {
    const std::wstring w = wide(text);
    if (!OpenClipboard(nullptr)) return;
    EmptyClipboard();
    if (HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (w.size() + 1) * sizeof(wchar_t))) {
        if (auto* p = static_cast<wchar_t*>(GlobalLock(h))) {
            std::copy(w.begin(), w.end(), p);
            p[w.size()] = 0;
            GlobalUnlock(h);
            if (!SetClipboardData(CF_UNICODETEXT, h)) GlobalFree(h);
        } else {
            GlobalFree(h);
        }
    }
    CloseClipboard();
}

const char* window_mode_name(ui::WindowMode m) {
    switch (m) {
        case ui::WindowMode::Fullscreen: return "fullscreen";
        case ui::WindowMode::Borderless: return "borderless";
        case ui::WindowMode::Windowed: break;
    }
    return "windowed";
}

std::optional<ui::WindowMode> parse_window_mode(std::string_view s) {
    for (const ui::WindowMode m : {ui::WindowMode::Fullscreen, ui::WindowMode::Borderless, ui::WindowMode::Windowed})
        if (s == window_mode_name(m)) return m;
    return std::nullopt;
}

bool apply_display_mode(void* hwnd, const DisplayMode& m, std::string* log, ui::WindowMode mode, std::wstring_view preferred_device) {
    const bool windowed = mode == ui::WindowMode::Windowed, borderless = mode == ui::WindowMode::Borderless;
    HWND wnd = static_cast<HWND>(hwnd);
    if (!wnd || m.width == 0 || m.height == 0) return false;
    HMONITOR monitor = monitor_with_device(preferred_device);
    if (!monitor) monitor = MonitorFromWindow(wnd, MONITOR_DEFAULTTONEAREST);
    const std::wstring dev = monitor_device_name(monitor);
    DEVMODEW cur{}, reg{};
    cur.dmSize = reg.dmSize = sizeof cur;
    MONITORINFO mi{};
    mi.cbSize = sizeof mi;
    std::string what;
    if (!dev.empty() && EnumDisplaySettingsW(dev.c_str(), ENUM_CURRENT_SETTINGS, &cur) &&
        EnumDisplaySettingsW(dev.c_str(), ENUM_REGISTRY_SETTINGS, &reg) && GetMonitorInfoW(monitor, &mi)) {
        // A mode that does not fit the work area (of the user's own desktop resolution) becomes a borderless window over
        // the monitor: the monitor takes the mode's resolution too. A smaller (framed) mode runs on the user's desktop
        // resolution and takes only the rate.
        RECT r{0, 0, static_cast<LONG>(m.width), static_cast<LONG>(m.height)};
        AdjustWindowRectEx(&r, WS_OVERLAPPEDWINDOW, FALSE, static_cast<DWORD>(GetWindowLongPtrW(wnd, GWL_EXSTYLE)));
        const LONG bars_w = (mi.rcMonitor.right - mi.rcMonitor.left) - (mi.rcWork.right - mi.rcWork.left);
        const LONG bars_h = (mi.rcMonitor.bottom - mi.rcMonitor.top) - (mi.rcWork.bottom - mi.rcWork.top);
        const bool fits = r.right - r.left <= static_cast<LONG>(reg.dmPelsWidth) - bars_w && r.bottom - r.top <= static_cast<LONG>(reg.dmPelsHeight) - bars_h;
        DEVMODEW want = cur;
        want.dmPelsWidth = reg.dmPelsWidth;
        want.dmPelsHeight = reg.dmPelsHeight;
        want.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;
        if (mode == ui::WindowMode::Fullscreen || (windowed && !fits)) {  // full screen always takes the mode's resolution
            want.dmPelsWidth = m.width;
            want.dmPelsHeight = m.height;
        }
        if (m.hz) want.dmDisplayFrequency = m.hz;
        // Borderless: the rate only when the monitor offers it at the desktop resolution (a mode picked at another size may
        // carry a rate that size alone has); otherwise the desktop's own rate.
        if (borderless && m.hz && (m.width != reg.dmPelsWidth || m.height != reg.dmPelsHeight)) {
            DEVMODEW probe = want;
            if (ChangeDisplaySettingsExW(dev.c_str(), &probe, nullptr, CDS_FULLSCREEN | CDS_TEST, nullptr) != DISP_CHANGE_SUCCESSFUL)
                want.dmDisplayFrequency = reg.dmDisplayFrequency;
        }
        const bool differs = want.dmPelsWidth != cur.dmPelsWidth || want.dmPelsHeight != cur.dmPelsHeight ||
                             want.dmDisplayFrequency != cur.dmDisplayFrequency;
        if (differs) {
            const bool user_mode = want.dmPelsWidth == reg.dmPelsWidth && want.dmPelsHeight == reg.dmPelsHeight &&
                                   want.dmDisplayFrequency == reg.dmDisplayFrequency;
            const LONG test = user_mode ? DISP_CHANGE_SUCCESSFUL : ChangeDisplaySettingsExW(dev.c_str(), &want, nullptr, CDS_FULLSCREEN | CDS_TEST, nullptr);
            const LONG rc = test != DISP_CHANGE_SUCCESSFUL ? test
                            : user_mode ? ChangeDisplaySettingsExW(dev.c_str(), nullptr, nullptr, 0, nullptr)  // back to the user's mode
                                        : ChangeDisplaySettingsExW(dev.c_str(), &want, nullptr, CDS_FULLSCREEN, nullptr);
            if (rc == DISP_CHANGE_SUCCESSFUL) {
                changed_device = user_mode ? std::wstring() : dev;
                what = "display " + std::to_string(want.dmPelsWidth) + "x" + std::to_string(want.dmPelsHeight) + " @ " +
                       std::to_string(want.dmDisplayFrequency) + " Hz";
            } else {
                what = "display mode " + std::to_string(want.dmPelsWidth) + "x" + std::to_string(want.dmPelsHeight) + " @ " +
                       std::to_string(want.dmDisplayFrequency) + " Hz refused (" + std::to_string(rc) + ")";
            }
        } else {
            what = "display unchanged (" + std::to_string(cur.dmDisplayFrequency) + " Hz)";
        }
    }
    // #75 t03: Windows may reposition the window when a mode switch changes the desktop bounds.
    // Resolve the original device again before sizing the window on the updated desktop.
    monitor = monitor_with_device(dev);
    if (!monitor) monitor = MonitorFromWindow(wnd, MONITOR_DEFAULTTONEAREST);
    uint32_t cw = m.width, ch = m.height;
    if (borderless) {  // the whole monitor, at whatever resolution it is on now
        MONITORINFO now{};
        now.cbSize = sizeof now;
        if (GetMonitorInfoW(monitor, &now)) {
            cw = static_cast<uint32_t>(now.rcMonitor.right - now.rcMonitor.left);
            ch = static_cast<uint32_t>(now.rcMonitor.bottom - now.rcMonitor.top);
        }
    }
    const bool ok = size_window_on_monitor(wnd, cw, ch, !windowed, monitor);
    if (log) *log = std::string(window_mode_name(mode)) + " " + std::to_string(cw) + "x" + std::to_string(ch) +
                    (ok ? " applied" : " refused") + (what.empty() ? "" : ", " + what);
    return ok;
}

void restore_display_mode() {
    if (changed_device.empty()) return;
    ChangeDisplaySettingsExW(changed_device.c_str(), nullptr, nullptr, 0, nullptr);
    changed_device.clear();
}

void minimize_window(void* hwnd) {
    if (hwnd && !IsIconic(static_cast<HWND>(hwnd))) ShowWindow(static_cast<HWND>(hwnd), SW_MINIMIZE);
}

void restore_window(void* hwnd) {
    if (hwnd && IsIconic(static_cast<HWND>(hwnd))) ShowWindow(static_cast<HWND>(hwnd), SW_RESTORE);
}

void enable_dpi_awareness() {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
}

void set_process_priority(bool above) {
    (void)SetPriorityClass(GetCurrentProcess(), above ? ABOVE_NORMAL_PRIORITY_CLASS : NORMAL_PRIORITY_CLASS);
}

namespace {
bool size_window_on_monitor(HWND wnd, uint32_t w, uint32_t h, bool borderless, HMONITOR monitor) {
    if (!wnd || w == 0 || h == 0) return false;
    MONITORINFO mi{};
    mi.cbSize = sizeof mi;
    if (!GetMonitorInfoW(monitor, &mi)) return false;
    const RECT& mon = mi.rcMonitor;
    const RECT& work = mi.rcWork;
    const auto ex = static_cast<DWORD>(GetWindowLongPtrW(wnd, GWL_EXSTYLE));
    const auto visible = static_cast<DWORD>(GetWindowLongPtrW(wnd, GWL_STYLE)) & WS_VISIBLE;
    constexpr DWORD kFramed = WS_OVERLAPPEDWINDOW;  // the style rhi::Window creates a resizable window with
    RECT r{0, 0, static_cast<LONG>(w), static_cast<LONG>(h)};
    if (!AdjustWindowRectEx(&r, kFramed, FALSE, ex)) return false;
    int ww = r.right - r.left, wh = r.bottom - r.top;
    int x = 0, y = 0;
    DWORD style = kFramed;
    if (!borderless && ww <= work.right - work.left && wh <= work.bottom - work.top) {
        // Framed; kept on the work area when the new size would leave it [port].
        RECT cur{};
        GetWindowRect(wnd, &cur);
        x = std::clamp(static_cast<int>(cur.left), static_cast<int>(work.left), static_cast<int>(work.right) - ww);
        y = std::clamp(static_cast<int>(cur.top), static_cast<int>(work.top), static_cast<int>(work.bottom) - wh);
    } else {
        // Borderless on the monitor, centred, never larger than it [port].
        style = WS_POPUP;
        ww = std::min(static_cast<int>(w), static_cast<int>(mon.right - mon.left));
        wh = std::min(static_cast<int>(h), static_cast<int>(mon.bottom - mon.top));
        x = mon.left + (mon.right - mon.left - ww) / 2;
        y = mon.top + (mon.bottom - mon.top - wh) / 2;
    }
    SetWindowLongPtrW(wnd, GWL_STYLE, static_cast<LONG_PTR>(style | visible));
    return SetWindowPos(wnd, nullptr, x, y, ww, wh, SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED) != FALSE;
}
}  // namespace

uint32_t monitor_refresh_hz(void* hwnd) {
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof mi;
    if (!hwnd || !GetMonitorInfoW(MonitorFromWindow(static_cast<HWND>(hwnd), MONITOR_DEFAULTTONEAREST), &mi)) return 0;
    DEVMODEW dm{};
    dm.dmSize = sizeof dm;
    if (!EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) || dm.dmDisplayFrequency <= 1) return 0;
    return static_cast<uint32_t>(dm.dmDisplayFrequency);
}

namespace {
int64_t now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
}  // namespace

bool CampaignPollSchedule::begin(uint32_t now_ms, bool timer_pending) {
    if (now_ms < previous_ms_) *this = {};
    polled_ = !delay_ms_ || (!timer_pending && now_ms - previous_ms_ >= delay_ms_);
    return polled_;
}

uint32_t CampaignPollSchedule::after_present(uint32_t now_ms) {
    if (!polled_) return 0;  // intervening renders must not postpone the next poll
    polled_ = false;
    delay_ms_ = sim::present_delay_ms(previous_ms_, now_ms);
    previous_ms_ = now_ms;
    return delay_ms_;
}

void CampaignPollTimer::reset() {
    schedule_ = {};
    armed_ = false;
}

bool CampaignPollTimer::begin(uint32_t now_ms) {
    armed_ = armed_ && WaitForSingleObject(timer_.get(), 0) == WAIT_TIMEOUT;
    if (!schedule_.begin(now_ms, armed_)) return false;
    armed_ = false;
    return true;
}

uint32_t CampaignPollTimer::after_present(uint32_t now_ms) {
    const uint32_t delay = schedule_.after_present(now_ms);
    if (!delay) return 0;

    // Standard scheduler granularity like FoC's Sleep. If unavailable, begin still checks elapsed time.
    if (!timer_) timer_.reset(CreateWaitableTimerW(nullptr, FALSE, nullptr));
    LARGE_INTEGER due{};
    due.QuadPart = -10'000LL * delay;  // relative, in 100 ns units
    armed_ = timer_ && SetWaitableTimer(timer_.get(), &due, 0, nullptr, nullptr, FALSE);
    return delay;
}

void CampaignPacingTrace::clear() { samples_.clear(); }

CampaignPacingSample* CampaignPacingTrace::current_frame(uint64_t frame) {
    if (!samples_.empty() && samples_.back().frame == frame) return &samples_.back();
    if (samples_.size() >= max_samples_) return nullptr;
    CampaignPacingSample s;
    s.frame = frame;
    samples_.push_back(s);
    return &samples_.back();
}

void CampaignPacingTrace::on_reset(uint64_t frame, uint32_t now_ms, bool paused, bool fast_forward, bool minimized, bool capped) {
    if (!enabled_) return;
    CampaignPacingSample* s = current_frame(frame);
    if (!s) return;
    s->poll_ms = now_ms;
    s->paused = paused;
    s->fast_forward = fast_forward;
    s->minimized = minimized;
    s->capped = capped;
    s->reset = true;
}

void CampaignPacingTrace::on_poll(uint64_t frame, uint32_t poll_ms, bool polled, bool ticked, uint64_t sim_tick_before,
                                  uint64_t sim_tick_after, int32_t mode_frame_after, bool paused, bool fast_forward,
                                  bool minimized, bool capped) {
    if (!enabled_) return;
    CampaignPacingSample* s = current_frame(frame);
    if (!s) return;
    s->poll_ms = poll_ms;
    s->polled = polled;
    s->ticked = ticked;
    s->sim_tick_before = sim_tick_before;
    s->sim_tick_after = sim_tick_after;
    s->mode_frame_after = mode_frame_after;
    s->paused = paused;
    s->fast_forward = fast_forward;
    s->minimized = minimized;
    s->capped = capped;
}

void CampaignPacingTrace::on_after_present(uint64_t frame, uint32_t post_limiter_ms, uint32_t armed_delay_ms) {
    if (!enabled_ || samples_.empty() || samples_.back().frame != frame) return;
    samples_.back().post_limiter_ms = post_limiter_ms;
    samples_.back().armed_delay_ms = armed_delay_ms;
}

uint64_t CampaignPacingTrace::digest() const {
    StateHasher h;
    h.u32(static_cast<uint32_t>(samples_.size()));
    for (const CampaignPacingSample& s : samples_) {
        h.u64(s.frame);
        h.u32(s.poll_ms);
        h.u32(s.post_limiter_ms);
        h.u32(s.armed_delay_ms);
        h.u64(s.sim_tick_before);
        h.u64(s.sim_tick_after);
        h.i32(s.mode_frame_after);
        const uint8_t flags = static_cast<uint8_t>((s.polled ? 0x01u : 0u) | (s.ticked ? 0x02u : 0u) |
                                                   (s.paused ? 0x04u : 0u) | (s.fast_forward ? 0x08u : 0u) |
                                                   (s.minimized ? 0x10u : 0u) | (s.capped ? 0x20u : 0u) |
                                                   (s.reset ? 0x40u : 0u));
        h.u8(flags);
    }
    return h.digest();
}

FrameLimiter::FrameLimiter() {
    timer_.reset(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS));
}

void FrameLimiter::set_fps(uint32_t fps) {
    if (fps == fps_) return;
    fps_ = fps;
    period_ns_ = fps ? 1'000'000'000LL / fps : 0;
    deadline_ns_ = 0;  // a new schedule from the next frame
}

void FrameLimiter::wait() {
    if (period_ns_ <= 0) return;
    const int64_t now = now_ns();
    const int64_t target = deadline_ns_ + period_ns_;
    if (deadline_ns_ == 0 || target <= now) {  // first frame, or the deadline was missed: restart from now
        deadline_ns_ = now;
        return;
    }
    constexpr int64_t kSpinNs = 1'000'000;
    if (target - now > kSpinNs) {
        if (timer_) {
            LARGE_INTEGER due;
            due.QuadPart = -((target - now - kSpinNs) / 100);  // relative, 100 ns units
            if (SetWaitableTimerEx(timer_.get(), &due, 0, nullptr, nullptr, nullptr, 0))
                WaitForSingleObject(timer_.get(), INFINITE);
        } else {
            Sleep(static_cast<DWORD>((target - now - kSpinNs) / 1'000'000));
        }
    }
    while (now_ns() < target) std::this_thread::yield();
    deadline_ns_ = target;
}

void set_os_cursor_hidden(bool hidden) {
    static bool is_hidden = false;
    if (hidden == is_hidden) return;
    is_hidden = hidden;
    ShowCursor(hidden ? FALSE : TRUE);
}

// ---- [port] video options file ------------------------------------------------------------------------------------
// #137: UTF-8 from the wide value, so a profile folder outside the ANSI code page keeps its name (host_text.hpp).
std::string default_video_profile_path() {
    const std::string la = game::env_utf8("LOCALAPPDATA");
    if (la.empty()) return {};
    return game::host_utf8(game::host_path(la) / "alamo" / "video_options.txt");
}

using Display = VideoFields<VideoProfile>;
constexpr const char* kOverlayAnchorKey = "overlay_anchor";

GameViewRect game_view_rect(uint32_t win_w, uint32_t win_h, bool widescreen) {
    GameViewRect r{0, 0, win_w, win_h};
    if (widescreen || win_h == 0 || static_cast<uint64_t>(win_w) * 3 <= static_cast<uint64_t>(win_h) * 4) return r;
    r.width = static_cast<uint32_t>((static_cast<uint64_t>(win_h) * 4 + 1) / 3);  // rounded
    return r;
}

ui::VideoSettings VideoProfile::menu_settings() const {
    ui::VideoSettings out;
    out.vsync = vsync;
    out.vsync_mode = vsync_mode;
    out.window_mode = window_mode;
    out.ui_scale = ui_scale;
    out.widescreen = widescreen;
    out.frame_cap = frame_cap;
    out.gamma = gamma;
    out.detail = detail;
    out.anti_alias = anti_alias;
    out.upscaler = upscaler;
    out.upscale_quality = upscale_quality;
    return out;
}

bool update_video_profile(VideoProfile& p, const ui::VideoSettings& v, const std::vector<DisplayMode>& modes) {
    if (v.unconfirmed) return false;
    if (v.resolution >= 0 && static_cast<size_t>(v.resolution) < modes.size()) p.mode = modes[static_cast<size_t>(v.resolution)];
    p.vsync = v.vsync;
    p.vsync_mode = v.vsync_mode;
    p.frame_cap = v.frame_cap;
    p.window_mode = v.window_mode;
    p.ui_scale = std::clamp(v.ui_scale, ui::kUiScaleMin, ui::kUiScaleMax);
    p.widescreen = v.widescreen;
    p.detail = v.detail;
    p.anti_alias = v.anti_alias;
    p.upscaler = v.upscaler >= ui::kUpscalerOff && v.upscaler <= ui::kUpscalerXess ? v.upscaler : ui::kUpscalerOff;
    p.upscale_quality = std::clamp(v.upscale_quality, ui::kUpscaleNative, ui::kUpscaleUltra);
    p.gamma = v.gamma;
    return true;
}

void sync_detail(VideoProfile& p) { p.detail = ui::advanced_detail_level(p.advanced); }

bool load_video_profile(const std::string& path, VideoProfile& p) {
    std::ifstream f(game::host_path(path));  // #137: a UTF-8 path
    if (path.empty() || !f) return false;
    std::map<std::string, std::string> kv;
    for (std::string line; std::getline(f, line);) {
        const size_t eq = line.find('=');
        if (line.empty() || line[0] == '#' || eq == std::string::npos) continue;
        auto trim = [](std::string t) {
            while (!t.empty() && (t.back() == ' ' || t.back() == '\r' || t.back() == '\t')) t.pop_back();
            size_t b = 0;
            while (b < t.size() && (t[b] == ' ' || t[b] == '\t')) ++b;
            return t.substr(b);
        };
        kv[trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
    }
    auto num = [&](const char* k, int32_t& o) {
        if (auto it = kv.find(k); it != kv.end() && !it->second.empty()) o = static_cast<int32_t>(std::strtol(it->second.c_str(), nullptr, 10));
    };
    auto flag = [&](const char* k, bool& o) {
        if (auto it = kv.find(k); it != kv.end()) o = it->second == "1" || it->second == "true" || it->second == "on";
    };
    int32_t w = static_cast<int32_t>(p.mode.width), h = static_cast<int32_t>(p.mode.height), hz = static_cast<int32_t>(p.mode.hz);
    num(kResolution.width, w);
    num(kResolution.height, h);
    num(kResolution.hz, hz);
    p.mode = {static_cast<uint32_t>(std::max(0, w)), static_cast<uint32_t>(std::max(0, h)), static_cast<uint32_t>(std::max(0, hz))};
    flag(Display::sync.key, Display::sync(p));
    flag(Display::wide.key, Display::wide(p));
    if (auto it = kv.find("windowed"); it != kv.end())  // a profile from before the display mode list
        Display::window(p) = it->second == "1" || it->second == "true" || it->second == "on" ? ui::WindowMode::Windowed : ui::WindowMode::Fullscreen;
    if (auto it = kv.find(Display::window.key); it != kv.end())
        if (const std::optional<ui::WindowMode> wm = parse_window_mode(it->second)) Display::window(p) = *wm;
    num(Display::scale.key, Display::scale(p));
    Display::scale(p) = std::clamp(Display::scale(p), ui::kUiScaleMin, ui::kUiScaleMax);
    if (auto it = kv.find(Display::syncMode.key); it != kv.end()) Display::syncMode(p) = it->second == "mailbox" ? ui::VsyncMode::Mailbox : ui::VsyncMode::Fifo;
    for (const auto& e : Display::integers) num(e.key, p.*e.field);
    for (const auto& e : kAdvLevels) num(e.key, p.advanced.*e.field);
    num(kAnisotropy.key, kAnisotropy(p.advanced));
    num(kRenderScale.key, kRenderScale(p.advanced));
    for (const auto& e : kAdvChecks) flag(e.key, p.advanced.*e.field);
    flag(kAmbient.key, kAmbient(p.advanced));
    p.advanced.render_scale = std::clamp(p.advanced.render_scale, static_cast<int32_t>(render::kRenderScaleMin * 100.0f), 100);
    // Anti-aliasing [port: Gabriel 2026-11-13]: "aa_mode" (aa_mode_name). Older profiles: "anti_alias" was the TAA strength
    // 0..100 (above 0 = TAA, 0 = Off), and before that also "anti_aliasing=taa|off" (the Advanced dialog's box): either one on
    // meant TAA. "aa_mode" wins when present; an unknown name keeps the value.
    int32_t strength = -1;
    num("anti_alias", strength);
    if (strength >= 0) Display::aa(p) = strength > 0 ? ui::kAaTaa : ui::kAaOff;
    if (auto it = kv.find("anti_aliasing"); it != kv.end() && it->second == "taa") Display::aa(p) = ui::kAaTaa;
    if (auto it = kv.find(Display::aa.key); it != kv.end()) {
        if (const std::optional<int32_t> m = parse_aa_mode(it->second)) {
            Display::aa(p) = *m;
        } else {  // FSR / XeSS were in the Anti-aliasing list until 2026-11-13: "fsr_<quality>", "xess_<quality>"
            const std::string& v = it->second;
            const bool fsr = v.rfind("fsr_", 0) == 0, xess = v.rfind("xess_", 0) == 0;
            if (const std::optional<int32_t> q = fsr || xess ? parse_upscale_quality(std::string_view(v).substr(fsr ? 4 : 5)) : std::nullopt) {
                Display::aa(p) = ui::kAaTaa;
                Display::upscaler(p) = fsr ? ui::kUpscalerFsr : ui::kUpscalerXess;
                Display::quality(p) = *q;
            }
        }
    }
    if (Display::aa(p) < ui::kAaOff || Display::aa(p) > ui::kAaMsaa8) Display::aa(p) = ui::kAaOff;
    if (auto it = kv.find(Display::upscaler.key); it != kv.end())
        if (const std::optional<int32_t> u = parse_upscaler(it->second)) Display::upscaler(p) = *u;
    if (auto it = kv.find(Display::quality.key); it != kv.end())
        if (const std::optional<int32_t> q = parse_upscale_quality(it->second)) Display::quality(p) = *q;
    if (auto it = kv.find(kOverlayAnchorKey); it != kv.end())
        if (const std::optional<OverlayAnchor> a = parse_overlay_anchor(it->second)) p.overlay_anchor = *a;
    return true;
}

bool save_video_profile(const std::string& path, const VideoProfile& p) {
    if (path.empty()) return false;
    std::error_code ec;
    std::filesystem::create_directories(game::host_path(path).parent_path(), ec);
    std::ofstream f(game::host_path(path), std::ios::trunc);  // #137: a UTF-8 path
    if (!f) return false;
    f << "# alamo_game video options (written by the Video / Advanced video dialogs)\n";
    const auto write = [&](const char* key, const auto& value) { f << key << "=" << value << "\n"; };
    write(kResolution.width, p.mode.width);
    write(kResolution.height, p.mode.height);
    write(kResolution.hz, p.mode.hz);
    write(Display::sync.key, Display::sync(p) ? 1 : 0);
    write(Display::syncMode.key, Display::syncMode(p) == ui::VsyncMode::Mailbox ? "mailbox" : "fifo");
    write(Display::window.key, window_mode_name(Display::window(p)));
    write(Display::scale.key, Display::scale(p));
    write(Display::wide.key, Display::wide(p) ? 1 : 0);
    for (const auto& row : Display::integers) write(row.key, row(p));
    write(Display::aa.key, aa_mode_name(Display::aa(p)));
    write(Display::upscaler.key, upscaler_name(Display::upscaler(p)));
    write(Display::quality.key, upscale_quality_name(Display::quality(p)));
    write(kOverlayAnchorKey, overlay_anchor_name(p.overlay_anchor));
    const auto integer = [&](const auto& row) { write(row.key, p.advanced.*row.field); };
    const auto check = [&](const auto& row) { write(row.key, row(p.advanced) ? 1 : 0); };
    for (const auto& row : kAdvLevels) integer(row);
    integer(kAnisotropy);
    integer(kRenderScale);
    for (const auto& row : kAdvChecks) check(row);
    check(kAmbient);
    return static_cast<bool>(f);
}

// ---- ui1 t02 [port] other options file --------------------------------------------------------------------------
// #137: as default_video_profile_path.
std::string default_options_profile_path() {
    const std::string la = game::env_utf8("LOCALAPPDATA");
    if (la.empty()) return {};
    return game::host_utf8(game::host_path(la) / "alamo" / "game_options.txt");
}

// each options page reads and writes its own keys (options_pages.hpp); the file keeps the pages in this order.
bool load_options_profile(const std::string& path, OptionsProfile& p) {
    std::ifstream f(game::host_path(path));  // #137: a UTF-8 path
    if (path.empty() || !f) return false;
    const OptionsKeys k = OptionsKeys::parse(f);
    GameplayPage::load(k, p.gameplay);
    AudioPage::load(k, p.audio);
    CameraPage::Settings cam{p.camera, p.tactical_fov_set};
    CameraPage::load(k, cam);
    p.camera = cam.camera;
    p.tactical_fov_set = cam.tactical_fov_set;
    SkirmishSlotPage::load(k, p.skirmish);
    if (const std::string* v = k.find("tutorials_played")) p.tutorials_played = *v;  // #452
    KeysPage::load(k, p.keys);
    return true;
}

bool save_options_profile(const std::string& path, const OptionsProfile& p) {
    if (path.empty()) return false;
    std::error_code ec;
    std::filesystem::create_directories(game::host_path(path).parent_path(), ec);
    std::ofstream f(game::host_path(path), std::ios::trunc);  // #137: a UTF-8 path
    if (!f) return false;
    f << "# alamo_game options (audio, gameplay, camera and controls, keyboard dialogs)\n";
    GameplayPage::save(f, p.gameplay);
    AudioPage::save(f, p.audio);
    CameraPage::save(f, {p.camera, p.tactical_fov_set});
    SkirmishSlotPage::save(f, p.skirmish);
    if (!p.tutorials_played.empty()) f << "tutorials_played=" << p.tutorials_played << "\n";  // #452
    KeysPage::save(f, p.keys);
    return static_cast<bool>(f);
}

uint32_t game_speed_index(int32_t slider) {
    return static_cast<uint32_t>(ui::option::slider_position(slider, ui::option::kSpeedStep));
}

namespace {
int32_t slider_clamp(int32_t v) { return std::clamp(v, 0, 100); }
}  // namespace

int shader_level(int32_t slider) { return (slider_clamp(slider) * 3 + 50) / 100; }
int shadow_level(int32_t slider) { return (slider_clamp(slider) * 3 + 50) / 100; }
int water_level(int32_t slider) { return (slider_clamp(slider) * 2 + 50) / 100; }
uint32_t texture_reduction(int32_t slider) { return static_cast<uint32_t>(2 - (slider_clamp(slider) * 2 + 50) / 100); }
float particle_detail(int32_t slider) { return static_cast<float>(slider_clamp(slider)) / 100.0f; }
float environment_fade_scale(int32_t slider) { return 0.6f + 0.4f * static_cast<float>(slider_clamp(slider)) / 100.0f; }
float gamma_value(int32_t slider) { return std::exp2((static_cast<float>(slider_clamp(slider)) - 50.0f) / 50.0f); }

bool taa_active(int32_t mode) { return mode == ui::kAaTaa; }

uint32_t aa_msaa_samples(int32_t mode) {
    switch (mode) {
        case ui::kAaMsaa2: return 2;
        case ui::kAaMsaa4: return 4;
        case ui::kAaMsaa8: return 8;
        default: return 1;
    }
}

namespace {
constexpr const char* kAaModeNames[] = {"off", "smaa", "taa", "msaa2", "msaa4", "msaa8"};  // by mode
static_assert(std::size(kAaModeNames) == std::size(ui::kAntiAliasChoices));
constexpr const char* kUpscalerNames[] = {"off", "fsr", "xess"};  // by ui::kUpscaler*
static_assert(std::size(kUpscalerNames) == std::size(ui::kUpscalerChoices));
constexpr const char* kUpscaleQualityNames[] = {"native", "quality", "balanced", "performance", "ultra"};  // by ui::kUpscale*
static_assert(std::size(kUpscaleQualityNames) == std::size(ui::kUpscaleQualityChoices) &&
              std::size(kUpscaleQualityNames) == render::kUpscaleQualityCount);
template <size_t N>
const char* name_of(const char* const (&names)[N], int32_t v) {
    return v >= 0 && static_cast<size_t>(v) < N ? names[static_cast<size_t>(v)] : names[0];
}
template <size_t N>
std::optional<int32_t> parse_name(const char* const (&names)[N], std::string_view name) {
    for (size_t i = 0; i < N; ++i)
        if (name == names[i]) return static_cast<int32_t>(i);
    return std::nullopt;
}
}  // namespace

const char* aa_mode_name(int32_t mode) { return name_of(kAaModeNames, mode); }
std::optional<int32_t> parse_aa_mode(std::string_view name) { return parse_name(kAaModeNames, name); }
const char* upscaler_name(int32_t upscaler) { return name_of(kUpscalerNames, upscaler); }
std::optional<int32_t> parse_upscaler(std::string_view name) { return parse_name(kUpscalerNames, name); }
const char* upscale_quality_name(int32_t quality) { return name_of(kUpscaleQualityNames, quality); }
std::optional<int32_t> parse_upscale_quality(std::string_view name) { return parse_name(kUpscaleQualityNames, name); }

namespace {
render::UpscaleQuality upscale_level(int32_t quality) {
    if (quality < ui::kUpscaleNative || quality > ui::kUpscaleUltra) quality = ui::kUpscaleQuality;
    return static_cast<render::UpscaleQuality>(quality);
}
}  // namespace

render::Upscaler aa_upscaler(int32_t upscaler) {
    return upscaler == ui::kUpscalerFsr ? render::Upscaler::Fsr : upscaler == ui::kUpscalerXess ? render::Upscaler::Xess : render::Upscaler::None;
}

std::optional<render::UpscaleQuality> fsr_quality(int32_t upscaler, int32_t quality) {
    if (upscaler != ui::kUpscalerFsr) return std::nullopt;
    return upscale_level(quality);
}

std::optional<render::UpscaleQuality> xess_quality(int32_t upscaler, int32_t quality) {
    if (upscaler != ui::kUpscalerXess) return std::nullopt;
    return upscale_level(quality);
}

void apply_aa_options(render::RecordOptions& o, int32_t mode, int32_t upscaler, int32_t upscale_quality) {
    // [port: Gabriel 2026-11-13] One mode, one quality each: TAA keeps the renderer's tuned weight and sharpen. The upscaler,
    // when on, replaces the mode: FSR or XeSS at its quality, with TAA set for the frames the renderer cannot run it on.
    const render::Upscaler up = aa_upscaler(upscaler);
    const bool on = up != render::Upscaler::None;
    o.upscaler = up;
    if (on) o.upscale_quality = upscale_level(upscale_quality);
    o.taa = on || taa_active(mode);
    o.smaa = !on && mode == ui::kAaSmaa;
    o.msaa = on ? 1u : aa_msaa_samples(mode);
    o.taa_weight = -1.0f;
}

ui::AdvancedVideoSettings detail_preset(const ui::AdvancedVideoSettings& s, int32_t detail) {
    ui::AdvancedVideoSettings r = s;
    ui::set_advanced_detail(r, slider_clamp(detail));
    return r;
}

float render_scale_value(int32_t percent) {
    return std::max(render::kRenderScaleMin, static_cast<float>(std::clamp(percent, 0, 100)) / 100.0f);
}

void apply_detail_options(render::RecordOptions& o, const ui::AdvancedVideoSettings& s) {
    o.lod_detail = static_cast<float>(std::clamp(s.mesh, 0, 100)) / 100.0f;
    if (shadow_level(s.shadow) <= 0) o.shadows = false;
    o.soft_shadows = s.soft_shadows && o.shadows;  // the checkbox turns them on as well as off (playtest 3)
    o.shader_detail = shader_level(s.shader);
    o.water_detail = water_level(s.water);
    if (!s.bloom) o.bloom_strength = 0.0f;
    if (!s.heat_distortion) o.heat_amount = 0.0f;
}

// CreateProcessW on GetModuleFileNameW; `args` is already quoted (mod_picker.hpp windows_command_line). #137: the
// arguments are UTF-8 (main's arguments come from the wide command line, host_text.hpp), the exe path stays wide.
namespace {
std::wstring self_exe_wide() {
    std::wstring exe(32768, L'\0');
    const DWORD n = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
    if (n == 0 || n >= exe.size()) return {};
    exe.resize(n);
    return exe;
}
}  // namespace

std::string self_exe_path() {
    const std::wstring exe = self_exe_wide();
    return exe.empty() ? std::string() : host_utf8(std::filesystem::path(exe));
}

bool relaunch_self(const std::string& args, std::string* err) {
    return static_cast<bool>(start_self(args, err));
}

bool child_finished(unique_handle& process, int& exit_code) {
    if (!process) return true;
    if (WaitForSingleObject(process.get(), 0) != WAIT_OBJECT_0) return false;
    DWORD code = 0;
    exit_code = GetExitCodeProcess(process.get(), &code) ? static_cast<int>(code) : -1;
    process.reset();
    return true;
}

void show_app_window(void* hwnd, bool show) {
    const HWND w = static_cast<HWND>(hwnd);
    if (!w) return;
    ShowWindow(w, show ? SW_SHOW : SW_HIDE);
    if (show) SetForegroundWindow(w);
}

unique_handle start_self(const std::string& args, std::string* err) {
    const std::wstring exe = self_exe_wide();
    if (exe.empty()) {
        if (err) *err = "GetModuleFileNameW failed";
        return {};
    }
    std::wstring wargs;
    if (!args.empty()) {
        const int an = MultiByteToWideChar(CP_UTF8, 0, args.c_str(), static_cast<int>(args.size()), nullptr, 0);
        wargs.assign(static_cast<size_t>(std::max(an, 0)), L'\0');
        if (an > 0) MultiByteToWideChar(CP_UTF8, 0, args.c_str(), static_cast<int>(args.size()), wargs.data(), an);
    }
    std::wstring wline = L"\"" + exe + L"\"" + (wargs.empty() ? std::wstring() : L" " + wargs);
    wline.push_back(L'\0');  // CreateProcessW's writable line, terminated
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    // Started without a console (Play.exe: CREATE_NO_WINDOW, output to alamo_game_log.txt): the restarted game keeps
    // that, instead of a console program without a console getting a new console window, and writes on into the log.
    const bool no_console = GetConsoleWindow() == nullptr;
    DWORD flags = 0;
    BOOL inherit = FALSE;
    if (no_console) {
        flags = CREATE_NO_WINDOW;
        const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
        const HANDLE errh = GetStdHandle(STD_ERROR_HANDLE);
        if (out != nullptr && out != INVALID_HANDLE_VALUE) {
            si.dwFlags = STARTF_USESTDHANDLES;
            si.hStdOutput = out;
            si.hStdError = errh;
            si.hStdInput = nullptr;
            inherit = TRUE;
        }
    }
    if (!CreateProcessW(exe.c_str(), wline.data(), nullptr, nullptr, inherit, flags, nullptr, nullptr, &si, &pi)) {
        if (err) *err = "CreateProcessW failed (error " + std::to_string(GetLastError()) + ")";
        return {};
    }
    CloseHandle(pi.hThread);
    return unique_handle(pi.hProcess);
}

}  // namespace alamo::game
