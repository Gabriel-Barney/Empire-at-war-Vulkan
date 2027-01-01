// alamo_game OPT1 t07: the frame-time overlay, per-mode frame/GPU reporting, hitch analysis, and Perfetto trace export.
#include "frame_overlay.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string_view>

#include "alamo/ui/hud_font.hpp"

namespace alamo_game_app {

using namespace alamo;

namespace {

constexpr float kScaleMs = 40.0f;  // graph top
constexpr float kTextPoints = 5.0f, kMinTextPx = 11.0f;
constexpr int kRowDigits = 72;  // the panel's width in digits
constexpr float kBudgetP99Ms = 1000.0f / 60.0f, kBudgetTickMs = 1000.0f / 30.0f;
constexpr uint32_t kCaptureRingTicks = 65536;

float ms(uint32_t ns) { return static_cast<float>(ns) / 1e6f; }

double safe_num(double v) { return std::isfinite(v) ? v : 0.0; }

// Nearest-rank percentile over a sorted span (the profiler report's rule).
float pct_sorted(std::span<const float> sorted, double p) {
    if (sorted.empty()) return 0.0f;
    const size_t i = std::min(sorted.size() - 1, static_cast<size_t>(p * static_cast<double>(sorted.size())));
    return sorted[i];
}

std::u32string ascii32(std::string_view s) {
    std::u32string o;
    o.reserve(s.size());
    for (const char ch : s) o.push_back(static_cast<char32_t>(static_cast<unsigned char>(ch)));
    return o;
}

// Pixel rectangle (top-left origin) as a HUD quad on the overlay's layer.
void rect(ui::HudDrawList& dl, const ui::HudCanvas& c, float x0, float y0, float x1, float y1, ui::Rgba8 color) {
    ui::HudQuad q;
    q.min = c.pixel_to_canvas(x0, y1);
    q.max = c.pixel_to_canvas(x1, y0);
    q.color = color;
    dl.add(ui::kHudLayers - 1, ui::HudList::Alpha, q);
}

void patch_gpu_frame(std::vector<FrameTimes>& frames, uint64_t frame_index, float gpu_ms) {
    const size_t n = frames.size();
    const size_t stop = n > 16 ? n - 16 : 0;
    for (size_t i = n; i-- > stop;) {
        if (frames[i].frame_index == frame_index) {
            frames[i].gpu_frame = gpu_ms;
            return;
        }
    }
}

void patch_gpu_frame(std::deque<FrameTimes>& frames, uint64_t frame_index, float gpu_ms) {
    const size_t n = frames.size();
    const size_t stop = n > 16 ? n - 16 : 0;
    for (size_t i = n; i-- > stop;) {
        if (frames[i].frame_index == frame_index) {
            frames[i].gpu_frame = gpu_ms;
            return;
        }
    }
}

std::string json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 2);
    out.push_back('"');
    for (const char ch : s) {
        const auto c = static_cast<unsigned char>(ch);
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20u) {
                    char buf[8];
                    std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
    return out;
}

std::string format_one_frame_section(const std::vector<FrameTimes>& frames, const std::vector<GpuFrameRecord>& gpu,
                                     const char* mode_label, double hitch_ms, uint32_t worst_count) {
    std::string out;
    char buf[384];
    auto add = [&](const char* fmt, auto... a) {
        std::snprintf(buf, sizeof buf, fmt, a...);
        out += buf;
    };
    if (mode_label)
        add("=== alamo_game frames [%s]: %zu\n", mode_label, frames.size());
    else
        add("=== alamo_game frames: %zu\n", frames.size());
    if (frames.empty()) return out;

    uint64_t hitches = 0, settled_hitches = 0, streaming_frames = 0;
    for (const FrameTimes& f : frames) {
        if (!f.settled) ++streaming_frames;
        if (static_cast<double>(f.frame) > hitch_ms) {
            ++hitches;
            if (f.settled) ++settled_hitches;
        }
    }
    add("hitches (> %.2f ms): %llu (%.2f%%, settled %llu) | streaming frames: %llu\n", hitch_ms,
        static_cast<unsigned long long>(hitches), 100.0 * static_cast<double>(hitches) / static_cast<double>(frames.size()),
        static_cast<unsigned long long>(settled_hitches), static_cast<unsigned long long>(streaming_frames));

    out += "phase (ms)          mean      p50      p99      max\n";
    std::vector<float> v;
    v.reserve(frames.size());
    auto row = [&](const char* name, float FrameTimes::*m) {
        v.clear();
        double sum = 0;
        for (const FrameTimes& f : frames) {
            v.push_back(f.*m);
            sum += static_cast<double>(f.*m);
        }
        std::sort(v.begin(), v.end());
        add("%-15s %8.3f %8.3f %8.3f %8.3f\n", name, sum / static_cast<double>(v.size()),
            static_cast<double>(pct_sorted(v, 0.50)), static_cast<double>(pct_sorted(v, 0.99)),
            static_cast<double>(pct_sorted(v, 1.0)));
    };
    row("frame", &FrameTimes::frame);
    row("input", &FrameTimes::input);
    row("sim", &FrameTimes::sim);
    row("snapshot", &FrameTimes::snapshot);
    row("story", &FrameTimes::story);
    row("pre_frame", &FrameTimes::pre_frame);
    row("record_acquires", &FrameTimes::record_acquires);
    row("ui_upload", &FrameTimes::ui_upload);
    row("prepare", &FrameTimes::prepare);
    row("world_render", &FrameTimes::world_render);
    row("  wr.cull", &FrameTimes::render_cull);
    row("  wr.sort", &FrameTimes::render_sort);
    row("  wr.fill", &FrameTimes::render_fill);
    row("  wr.record", &FrameTimes::render_record);
    row("  wr.post", &FrameTimes::render_post);
    row("hud_feed", &FrameTimes::hud_feed);
    row("hud_build", &FrameTimes::hud_build);
    row("gui_build", &FrameTimes::gui_build);
    row("hud_record", &FrameTimes::hud_record);
    row("submit", &FrameTimes::submit);
    row("render", &FrameTimes::render);
    row("audio", &FrameTimes::audio);
    row("wait", &FrameTimes::wait);
    row("wait_acquire", &FrameTimes::wait_acquire);
    row("wait_present", &FrameTimes::wait_present);

    // GPU pass summary (first-seen scope order).
    if (!gpu.empty()) {
        std::vector<std::pair<std::string, std::vector<float>>> scopes;
        for (const GpuFrameRecord& g : gpu) {
            for (const GpuScopeSample& s : g.scopes) {
                auto it = std::find_if(scopes.begin(), scopes.end(), [&](const auto& e) { return e.first == s.name; });
                if (it == scopes.end()) it = scopes.insert(scopes.end(), {s.name, {}});
                it->second.push_back(s.ms);
            }
        }
        if (!scopes.empty()) {
            out += "gpu pass (ms)     frames     mean      p50      p99      max\n";
            for (auto& [name, vals] : scopes) {
                double sum = 0;
                for (float val : vals) sum += static_cast<double>(val);
                std::sort(vals.begin(), vals.end());
                add("%-14s %9zu %8.3f %8.3f %8.3f %8.3f\n", name.c_str(), vals.size(), sum / static_cast<double>(vals.size()),
                    static_cast<double>(pct_sorted(vals, 0.50)), static_cast<double>(pct_sorted(vals, 0.99)),
                    static_cast<double>(pct_sorted(vals, 1.0)));
            }
        }
    }

    // Top worst frames with hitch context.
    if (worst_count > 0) {
        std::vector<size_t> order(frames.size());
        for (size_t i = 0; i < order.size(); ++i) order[i] = i;
        const size_t k = std::min<size_t>(worst_count, order.size());
        std::partial_sort(order.begin(), order.begin() + static_cast<std::ptrdiff_t>(k), order.end(), [&](size_t a, size_t b) {
            return frames[a].frame != frames[b].frame ? frames[a].frame > frames[b].frame
                                                      : frames[a].frame_index < frames[b].frame_index;
        });
        add("worst %zu frames:\n", k);
        for (size_t i = 0; i < k; ++i) {
            const FrameTimes& f = frames[order[i]];
            // Pick top 3 leaf CPU phases for this frame.
            const std::pair<const char*, float> leaves[] = {
                {"input", f.input},
                {"sim_logic", std::max(0.0f, f.sim - f.snapshot)},
                {"snapshot", f.snapshot},
                {"story", f.story},
                {"pre_frame", f.pre_frame},
                {"record_acquires", f.record_acquires},
                {"ui_upload", f.ui_upload},
                {"prepare", f.prepare},
                {"world_render", f.world_render},
                {"hud_feed", f.hud_feed},
                {"hud_build", f.hud_build},
                {"gui_build", f.gui_build},
                {"hud_record", f.hud_record},
                {"submit", f.submit},
                {"audio", f.audio},
                {"wait_acq", f.wait_acquire},
                {"wait_pres", f.wait_present},
            };
            std::vector<std::pair<const char*, float>> top(std::begin(leaves), std::end(leaves));
            std::sort(top.begin(), top.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
            if (mode_label)
                add("  #%-7llu %7.2f ms", static_cast<unsigned long long>(f.frame_index), static_cast<double>(f.frame));
            else
                add("  #%-7llu [%-9s] %7.2f ms", static_cast<unsigned long long>(f.frame_index), profile::mode_name(f.mode),
                    static_cast<double>(f.frame));
            if (f.gpu_frame >= 0.0f) add("  gpu=%.2f", static_cast<double>(f.gpu_frame));
            add("  ticks=%u(t%llu)", static_cast<unsigned>(f.ticks_ran), static_cast<unsigned long long>(f.sim_tick));
            out += "  top:";
            for (size_t j = 0; j < 3 && j < top.size() && top[j].second > 0.01f; ++j)
                add(" %s=%.2f", top[j].first, static_cast<double>(top[j].second));
            add("  draws=%u/%u(inst=%u h=%u) obj=%u units=%u fx=%u", f.draws, f.draw_calls, f.instanced_calls,
                f.hook_interleaved, f.instances, f.units, f.particles);
            if (!f.settled || f.pending_pso || f.pending_assets)
                add("  streaming(pso=%u assets=%u)", f.pending_pso, f.pending_assets);
            else
                out += "  settled";
            out += "\n";
        }
    }
    return out;
}

}  // namespace

void FrameOverlay::set_shown(bool on, bool keep_profiler) {
    if (on && !profile::enabled()) {
        profile::start(1024);
        started_profiler_ = true;
    }
    if (!on && started_profiler_ && !keep_profiler && !capturing_) {
        profile::stop();
        started_profiler_ = false;
    }
    if (on && !shown_) {  // a fresh window (the ring may have restarted)
        ticks_.clear();
        const profile::PublishedSnapshot cur = profile::snapshot_completed(0);
        seen_session_ = cur.session;
        seen_ = cur.closed_ticks;
    }
    shown_ = on;
    build_cache_.valid = false;
}

void FrameOverlay::begin_capture(double now_s, uint64_t start_frame) {
    if (!profile::enabled()) {
        profile::start(kCaptureRingTicks);
        started_profiler_ = true;
    } else if (!log_ && profile::ring_capacity() < kCaptureRingTicks) {
        profile::start(kCaptureRingTicks);
        started_profiler_ = true;
        ticks_.clear();
        const profile::PublishedSnapshot cur = profile::snapshot_completed(0);
        seen_session_ = cur.session;
        seen_ = cur.closed_ticks;
    }
    const profile::PublishedSnapshot cur = profile::snapshot_completed(0);
    capturing_ = true;
    capture_start_s_ = now_s;
    capture_session_ = cur.session;
    capture_start_tick_ = cur.closed_ticks;
    capture_start_frame_ = start_frame;
    capture_frames_.clear();
    capture_gpu_.clear();
    status_.clear();
    build_cache_.valid = false;
}

FrameOverlay::CaptureData FrameOverlay::end_capture(double now_s, bool keep_profiler) {
    CaptureData out;
    out.duration_s = std::max(0.0, now_s - capture_start_s_);
    profile::PublishedSnapshot snap = profile::snapshot_since(capture_session_, capture_start_tick_);
    out.ticks = std::move(snap.ticks);
    out.frames = std::move(capture_frames_);
    out.gpu = std::move(capture_gpu_);
    capture_frames_.clear();
    capture_gpu_.clear();
    capturing_ = false;
    build_cache_.valid = false;
    if (!shown_ && started_profiler_ && !keep_profiler) {
        profile::stop();
        started_profiler_ = false;
    }
    return out;
}

void FrameOverlay::set_status(std::string msg, double until_s) {
    status_ = std::move(msg);
    status_until_ = until_s;
    build_cache_.valid = false;
}

void FrameOverlay::set_gpu_init(bool on, uint32_t slots) {
    gpu_.tried = true;
    gpu_.on = on;
    gpu_.frame_scope = UINT32_MAX;
    gpu_.slots.assign(on ? slots : 0u, GpuSlotMeta{});
}

void FrameOverlay::mark_gpu_slot(uint32_t slot, uint64_t frame_index, int64_t start_ns, profile::Mode mode) {
    if (slot >= gpu_.slots.size()) return;
    gpu_.slots[slot] = GpuSlotMeta{true, frame_index, start_ns, mode};
}

void FrameOverlay::record_gpu_slot(uint32_t slot, const std::vector<GpuScopeSample>& scopes) {
    if (slot >= gpu_.slots.size() || !gpu_.slots[slot].valid) return;
    const GpuSlotMeta meta = gpu_.slots[slot];
    gpu_.slots[slot].valid = false;
    float frame_ms = -1.0f;
    for (const GpuScopeSample& s : scopes)
        if (s.name == "frame") {
            frame_ms = s.ms;
            break;
        }
    gpu_.last_scopes = scopes;
    gpu_.last_frame_ms = frame_ms;
    const bool in_capture = capturing_ && meta.frame_index >= capture_start_frame_;
    if (frame_ms >= 0.0f) {
        patch_gpu_frame(frames_, meta.frame_index, frame_ms);
        if (log_) patch_gpu_frame(log_frames_, meta.frame_index, frame_ms);
        if (in_capture) patch_gpu_frame(capture_frames_, meta.frame_index, frame_ms);
    }
    if (log_ || in_capture) {
        GpuFrameRecord rec{meta.frame_index, meta.start_ns, meta.mode, scopes};
        if (log_) log_gpu_.push_back(rec);
        if (in_capture) capture_gpu_.push_back(std::move(rec));
    }
}

void FrameOverlay::add_frame(const FrameTimes& t) {
    frames_.push_back(t);
    if (frames_.size() > kFrames) frames_.pop_front();
    window_.add(static_cast<double>(t.frame), t.mode, t.loading, t.settled);
    if (log_) log_frames_.push_back(t);
    if (capturing_) capture_frames_.push_back(t);
}

void FrameOverlay::read_ticks() {
    const profile::PublishedSnapshot snap = profile::snapshot_since(seen_session_, seen_, kTicks);
    if (snap.session != seen_session_ || snap.closed_ticks < seen_) {
        ticks_.clear();
    }
    seen_session_ = snap.session;
    seen_ = snap.closed_ticks;
    if (snap.ticks.empty()) return;
    const uint32_t zc = std::min(profile::zone_count(), profile::kMaxZones);
    for (const profile::TickRecord& r : snap.ticks) {
        TickSummary t;
        t.frame = r.frame;
        t.start_ns = r.start_ns;
        t.end_ns = r.end_ns;
        t.total_ns = r.total_ns;
        for (uint32_t z = 0; z < zc; ++z)
            if (r.zone_ns[z] > t.worst_ns) {
                t.worst_ns = r.zone_ns[z];
                t.worst = static_cast<profile::ZoneId>(z);
            }
        ticks_.push_back(t);
        if (ticks_.size() > kTicks) ticks_.pop_front();
    }
}

void FrameOverlay::build(ui::HudDrawList& dl, const ui::HudCanvas& c, ui::FontCache& fonts, double now_s,
                         std::span<const PixelRect> hud) const {
    ui::HudTextStyle st;
    st.font = fonts.font("Arial", std::max(kTextPoints, (kMinTextPx + 0.5f) / ui::font_pixel_height(1.0f, c.font_height())), c.font_height());
    if (st.font < 0) return;
    const float view_w = static_cast<float>(c.screen_width), view_h = static_cast<float>(c.screen_height);
    st.color = {235, 235, 235, 255};
    st.outline = true;
    const float lh = static_cast<float>(std::max(fonts.metrics(st.font).line_height, 10));
    const float pad = 6.0f;

    // Compact badge when the full F11 overlay is hidden, but live capture or a save toast is active.
    if (!shown_) {
        const bool show_toast = !status_.empty() && now_s <= status_until_;
        if (!capturing_ && !show_toast) return;
        char badge[224];
        const char* cur_mode = frames_.empty() ? "menu/load" : profile::mode_name(frames_.back().mode);
        if (capturing_) {
            std::snprintf(badge, sizeof badge, "REC %.1fs (%zuf) [%s]  Shift+F11: stop & save",
                          std::max(0.0, now_s - capture_start_s_), capture_frames_.size(), cur_mode);
        } else {
            std::snprintf(badge, sizeof badge, "%s", status_.c_str());
        }
        const std::u32string badge32 = ascii32(badge);
        const PixelRect box = place_overlay(anchor_, view_w, view_h,
                                            static_cast<float>(fonts.measure(st.font, badge32)) + 2.0f * pad, lh + 2.0f * pad, hud);
        const ui::Rgba8 bg = capturing_ ? ui::Rgba8{95, 16, 16, 210} : ui::Rgba8{18, 62, 28, 210};
        rect(dl, c, box.x0, box.y0, box.x1, box.y1, bg);
        ui::add_text(dl, ui::kHudLayers - 1, ui::HudList::Text, fonts, c, badge32,
                     c.pixel_to_canvas(box.x0 + pad, box.y0 + pad + 0.5f * lh), st);
        return;
    }

    constexpr double kOverlayRefreshS = 0.10;  // 10 Hz refresh for percentiles, formatted text rows, and history graph
    const bool status_visible = !status_.empty() && now_s <= status_until_;
    const profile::Mode cur_mode_val = frames_.empty() ? profile::Mode::Menu : frames_.back().mode;
    const bool need_refresh = !build_cache_.valid || build_cache_.screen_width != c.screen_width ||
                              build_cache_.screen_height != c.screen_height || build_cache_.font_height != c.font_height() ||
                              build_cache_.font != st.font || build_cache_.line_height != lh ||
                              build_cache_.anchor != anchor_ || build_cache_.capturing != capturing_ ||
                              build_cache_.status_visible != status_visible ||
                              build_cache_.mode != cur_mode_val || now_s < build_cache_.built_s ||
                              (now_s - build_cache_.built_s) >= kOverlayRefreshS;
    if (need_refresh) {
        build_cache_.rows.clear();
        const auto line = [&](const char* text, ui::Rgba8 col = {235, 235, 235, 255}) {
            build_cache_.rows.push_back({ascii32(text), col});
        };
        char buf[256];

        // Mode + live capture status.
        const char* cur_mode = frames_.empty() ? "menu/load" : profile::mode_name(cur_mode_val);
        if (capturing_) {
            std::snprintf(buf, sizeof buf, "mode [%s]  |  REC %.1fs (%zuf)  Shift+F11: stop", cur_mode,
                          std::max(0.0, now_s - capture_start_s_), capture_frames_.size());
            line(buf, {255, 110, 100, 255});
        } else if (status_visible) {
            std::snprintf(buf, sizeof buf, "mode [%s]  |  %s", cur_mode, status_.c_str());
            line(buf, {120, 240, 140, 255});
        } else {
            std::snprintf(buf, sizeof buf, "mode [%s]  |  F11: hide   Ctrl: move   Shift: capture", cur_mode);
            line(buf, {195, 220, 255, 255});
        }

        const FpsStats rate = window_.stats();
        if (rate.frames == 0)
            std::snprintf(buf, sizeof buf, "fps  waiting for the scene to settle");
        else
            std::snprintf(buf, sizeof buf, "fps %.0f  avg %.1f  min %.1f  max %.1f  1%% low %.1f  (%.0f s)", rate.current,
                          rate.average, rate.min, rate.max, rate.low1, rate.seconds);
        line(buf, {255, 225, 130, 255});

        // Sim ticks.
        std::vector<float> tv;
        tv.reserve(ticks_.size());
        const TickSummary* worst = nullptr;
        for (const TickSummary& t : ticks_) {
            tv.push_back(ms(t.total_ns));
            if (!worst || t.total_ns > worst->total_ns) worst = &t;
        }
        if (!profile::enabled()) std::snprintf(buf, sizeof buf, "sim tick: profiler off");
        else if (tv.empty()) std::snprintf(buf, sizeof buf, "sim tick: no ticks yet");
        else {
            const float last_tick_ms = tv.back();
            std::sort(tv.begin(), tv.end());
            std::snprintf(buf, sizeof buf, "sim tick ms  last %.2f  p50 %.2f  p99 %.2f  max %.2f  (%zu)",
                          static_cast<double>(last_tick_ms), static_cast<double>(pct_sorted(tv, 0.50)),
                          static_cast<double>(pct_sorted(tv, 0.99)), static_cast<double>(pct_sorted(tv, 1.0)), tv.size());
        }
        line(buf);
        if (worst && worst->worst != profile::kNoZone)
            std::snprintf(buf, sizeof buf, "worst tick %llu: %.2f ms, zone %s %.2f ms",
                          static_cast<unsigned long long>(worst->frame), static_cast<double>(ms(worst->total_ns)),
                          profile::zone_name(worst->worst), static_cast<double>(ms(worst->worst_ns)));
        else
            std::snprintf(buf, sizeof buf, "worst tick: -");
        line(buf);

        // Host frame times + phase means.
        std::vector<float> fv;
        fv.reserve(frames_.size());
        FrameTimes mean;
        for (const FrameTimes& f : frames_) {
            fv.push_back(f.frame);
            mean.input += f.input;
            mean.sim += f.sim;
            mean.snapshot += f.snapshot;
            mean.prepare += f.prepare;
            mean.world_render += f.world_render;
            mean.hud_feed += f.hud_feed + f.hud_build + f.hud_record;
            mean.render += f.render;
            mean.wait += f.wait;
        }
        std::sort(fv.begin(), fv.end());
        const float nf = frames_.empty() ? 1.0f : static_cast<float>(frames_.size());
        if (gpu_.last_frame_ms >= 0.0f)
            std::snprintf(buf, sizeof buf, "frame ms  p50 %.2f  p99 %.2f  max %.2f  |  gpu %.2f ms",
                          static_cast<double>(pct_sorted(fv, 0.50)), static_cast<double>(pct_sorted(fv, 0.99)),
                          static_cast<double>(pct_sorted(fv, 1.0)), static_cast<double>(gpu_.last_frame_ms));
        else
            std::snprintf(buf, sizeof buf, "frame ms  p50 %.2f  p99 %.2f  max %.2f",
                          static_cast<double>(pct_sorted(fv, 0.50)), static_cast<double>(pct_sorted(fv, 0.99)),
                          static_cast<double>(pct_sorted(fv, 1.0)));
        line(buf);
        std::snprintf(buf, sizeof buf, "mean  in %.1f  sim %.1f(sn %.1f)  prep %.1f  wr %.1f  hud %.1f  wt %.1f",
                      static_cast<double>(mean.input / nf), static_cast<double>(mean.sim / nf),
                      static_cast<double>(mean.snapshot / nf), static_cast<double>(mean.prepare / nf),
                      static_cast<double>(mean.world_render / nf), static_cast<double>(mean.hud_feed / nf),
                      static_cast<double>(mean.wait / nf));
        line(buf);

        // GPU passes.
        if (gpu_.on && !gpu_.last_scopes.empty()) {
            std::string gline = "gpu ms";
            for (const GpuScopeSample& s : gpu_.last_scopes) {
                if (s.name == "frame" || s.nested()) continue;
                char seg[48];
                std::snprintf(seg, sizeof seg, "  %s %.2f", s.name.c_str(), static_cast<double>(s.ms));
                if (gline.size() + std::strlen(seg) >= 72) break;
                gline += seg;
            }
            line(gline.c_str(), {150, 225, 255, 255});
        }

        // Scene / streaming context row.
        if (!frames_.empty()) {
            const FrameTimes& last = frames_.back();
            if (!last.settled || last.pending_pso || last.pending_assets)
                std::snprintf(buf, sizeof buf, "scene  draws %u/%u  inst %u  units %u  fx %u  STREAM(pso %u, a %u)",
                              last.draws, last.draw_calls, last.instances, last.units, last.particles, last.pending_pso,
                              last.pending_assets);
            else
                std::snprintf(buf, sizeof buf, "scene  draws %u/%u  inst %u  units %u  fx %u  settled", last.draws,
                              last.draw_calls, last.instances, last.units, last.particles);
            line(buf);
        } else {
            line("scene: -");
        }

        // The panel: as wide as a full row of digits, so changing figures do not resize it, and wider for a longer row.
        float w = static_cast<float>(kRowDigits) * static_cast<float>(fonts.measure(st.font, U"0"));
        for (const BuildRow& r : build_cache_.rows) w = std::max(w, static_cast<float>(fonts.measure(st.font, r.text32)));
        w += 2.0f * pad;
        build_cache_.panel_w = w;
        const float gw_cols = w - 2.0f * pad;
        build_cache_.history = window_.graph(static_cast<size_t>(gw_cols));
        const float peak = build_cache_.history.empty()
                               ? 0.0f
                               : *std::max_element(build_cache_.history.begin(), build_cache_.history.end());
        std::snprintf(buf, sizeof buf, "frame ms, last %.0f s  max %.1f", FrameWindow::kWindowMs / 1000.0,
                      static_cast<double>(peak));
        build_cache_.history_label32 = ascii32(buf);

        build_cache_.built_s = now_s;
        build_cache_.screen_width = c.screen_width;
        build_cache_.screen_height = c.screen_height;
        build_cache_.font_height = c.font_height();
        build_cache_.font = st.font;
        build_cache_.line_height = lh;
        build_cache_.anchor = anchor_;
        build_cache_.capturing = capturing_;
        build_cache_.status_visible = status_visible;
        build_cache_.mode = cur_mode_val;
        build_cache_.valid = true;
    }

    const float w = build_cache_.panel_w;
    const float unit = lh / 14.0f, gap = 4.0f * unit;
    const float rate_h = 72.0f * unit, tick_h = 48.0f * unit, frame_h = 40.0f * unit;
    const float h = 2.0f * pad + static_cast<float>(build_cache_.rows.size()) * lh + rate_h + tick_h + frame_h + 2.0f * gap;
    const PixelRect box = place_overlay(anchor_, view_w, view_h, w, h, hud);
    rect(dl, c, box.x0, box.y0, box.x1, box.y1, {0, 0, 0, 178});
    const float gx = box.x0 + pad, gw = w - 2.0f * pad;
    const auto text_at = [&](std::u32string_view text32, float y, ui::Rgba8 col) {
        ui::HudTextStyle row_st = st;
        row_st.color = col;
        ui::add_text(dl, ui::kHudLayers - 1, ui::HudList::Text, fonts, c, text32, c.pixel_to_canvas(gx, y + 0.5f * lh), row_st);
    };
    float y = box.y0 + pad;
    for (const BuildRow& r : build_cache_.rows) {
        text_at(r.text32, y, r.color);
        y += lh;
    }

    // Graphs, 0..40 ms with the budget lines on top: the last 10 s of frame times, one bar per tick, and one stacked bar per
    // frame (sim orange, render blue, its wait grey, the rest dark grey).
    const float ry = y, ty = ry + rate_h + gap, fy = ty + tick_h + gap;
    rect(dl, c, gx, ry, gx + gw, ry + rate_h, {255, 255, 255, 18});
    rect(dl, c, gx, ty, gx + gw, ty + tick_h, {255, 255, 255, 18});
    rect(dl, c, gx, fy, gx + gw, fy + frame_h, {255, 255, 255, 18});
    const auto bar_px = [](float v, float height) { return std::min(v, kScaleMs) / kScaleMs * height; };
    const auto budget_color = [](float v) {
        return v < kBudgetP99Ms ? ui::Rgba8{80, 220, 100, 230} : v < kBudgetTickMs ? ui::Rgba8{240, 200, 60, 230} : ui::Rgba8{240, 70, 60, 240};
    };
    const std::vector<float>& history = build_cache_.history;
    const float line_h = std::max(1.0f, std::round(1.5f * unit));
    for (size_t i = 0, end = 0; i < history.size(); i = end) {  // equal neighbours share one quad
        for (end = i + 1; end < history.size() && history[end] == history[i];) ++end;
        if (history[i] <= 0.0f) continue;
        const float x = gx + static_cast<float>(i), x1 = gx + static_cast<float>(end);
        const float top = ry + rate_h - std::max(bar_px(history[i], rate_h), line_h);
        ui::Rgba8 col = budget_color(history[i]);
        rect(dl, c, x, top, x1, top + line_h, col);
        col.a = 70;
        rect(dl, c, x, top + line_h, x1, ry + rate_h, col);
    }
    const float bw = gw / static_cast<float>(kTicks);
    for (size_t i = 0; i < ticks_.size(); ++i) {
        const float v = ms(ticks_[i].total_ns);
        const float x = gx + bw * static_cast<float>(kTicks - ticks_.size() + i);
        rect(dl, c, x, ty + tick_h - std::max(bar_px(v, tick_h), 1.0f), x + std::max(bw - 1.0f, 1.0f), ty + tick_h, budget_color(v));
    }
    for (size_t i = 0; i < frames_.size(); ++i) {
        const FrameTimes& f = frames_[i];
        const float x = gx + bw * static_cast<float>(kFrames - frames_.size() + i), x1 = x + std::max(bw - 1.0f, 1.0f);
        float base = 0.0f;
        auto seg = [&](float v, ui::Rgba8 col) {
            const float a = bar_px(base, frame_h), b = bar_px(base + std::max(v, 0.0f), frame_h);
            if (b > a) rect(dl, c, x, fy + frame_h - b, x1, fy + frame_h - a, col);
            base += std::max(v, 0.0f);
        };
        seg(f.sim, {240, 150, 50, 230});
        seg(f.render - f.wait, {80, 140, 240, 230});
        seg(f.wait, {150, 150, 150, 200});
        seg(f.frame - f.sim - f.render, {90, 90, 90, 200});
        if (f.gpu_frame >= 0.0f) {
            const float gy = fy + frame_h - bar_px(f.gpu_frame, frame_h);
            rect(dl, c, x, gy - 1.0f, x1, gy + 1.0f, {100, 235, 255, 235});
        }
    }
    const auto budget_lines = [&](float top, float gh) {
        const float a = top + gh - bar_px(kBudgetP99Ms, gh), b = top + gh - bar_px(kBudgetTickMs, gh);
        rect(dl, c, gx, a, gx + gw, a + 1.0f, {255, 255, 255, 110});
        rect(dl, c, gx, b, gx + gw, b + 1.0f, {255, 80, 80, 160});
    };
    budget_lines(ry, rate_h);
    budget_lines(ty, tick_h);
    budget_lines(fy, frame_h);
    text_at(build_cache_.history_label32, ry, {235, 235, 235, 255});
}

std::string FrameOverlay::format_frame_report(const std::vector<FrameTimes>& frames, const std::vector<GpuFrameRecord>& gpu,
                                              double hitch_ms, uint32_t worst_count) {
    if (frames.empty()) return "=== alamo_game frames: 0\n";
    static constexpr profile::Mode kOrder[] = {profile::Mode::Galactic, profile::Mode::SpaceBattle, profile::Mode::LandBattle,
                                               profile::Mode::Menu, profile::Mode::Unknown};
    std::vector<profile::Mode> present;
    for (profile::Mode m : kOrder) {
        for (const FrameTimes& f : frames) {
            if (f.mode == m) {
                present.push_back(m);
                break;
            }
        }
    }
    if (present.size() == 1) {
        return format_one_frame_section(frames, gpu, profile::mode_name(present[0]), hitch_ms, worst_count);
    }
    std::string out = format_one_frame_section(frames, gpu, nullptr, hitch_ms, worst_count);
    const uint32_t per_mode_worst = std::min<uint32_t>(worst_count, 10u);
    for (profile::Mode m : present) {
        std::vector<FrameTimes> sub_f;
        for (const FrameTimes& f : frames)
            if (f.mode == m) sub_f.push_back(f);
        std::vector<GpuFrameRecord> sub_g;
        for (const GpuFrameRecord& g : gpu)
            if (g.mode == m) sub_g.push_back(g);
        out += "\n";
        out += format_one_frame_section(sub_f, sub_g, profile::mode_name(m), hitch_ms, per_mode_worst);
    }
    return out;
}

std::string FrameOverlay::report(double hitch_ms, uint32_t worst_count) const {
    return format_frame_report(log_frames_, log_gpu_, hitch_ms, worst_count);
}

std::string FrameOverlay::format_chrome_trace(const std::vector<FrameTimes>& frames, const std::vector<GpuFrameRecord>& gpu,
                                              const std::vector<profile::TickRecord>& ticks) {
    // Anchor timeline at the earliest valid timestamp across frames, ticks, and GPU samples.
    int64_t t0_ns = 0;
    bool have_t0 = false;
    auto consider = [&](int64_t ts) {
        if (ts <= 0) return;
        if (!have_t0 || ts < t0_ns) {
            t0_ns = ts;
            have_t0 = true;
        }
    };
    for (const FrameTimes& f : frames) consider(f.start_ns);
    for (const GpuFrameRecord& g : gpu) consider(g.start_ns);
    for (const profile::TickRecord& t : ticks) consider(static_cast<int64_t>(t.start_ns));

    std::string out;
    out.reserve((frames.size() + ticks.size() + gpu.size()) * 256 + 512);
    out += "{\"traceEvents\":[\n";
    bool first = true;
    auto sep = [&] {
        if (!first) out += ",\n";
        first = false;
    };
    auto meta = [&](int tid, const char* key, const char* name) {
        sep();
        char b[256];
        std::snprintf(b, sizeof b, "{\"name\":\"%s\",\"ph\":\"M\",\"pid\":1,\"tid\":%d,\"args\":{\"name\":%s}}", key, tid,
                      json_escape(name).c_str());
        out += b;
    };
    meta(0, "process_name", "alamo_game");
    meta(1, "thread_name", "Host Frame");
    meta(2, "thread_name", "Sim Ticks");
    meta(3, "thread_name", "GPU");

    auto emit_x = [&](int tid, std::string_view name, std::string_view cat, double ts_us, double dur_us,
                      const std::string* args_json = nullptr) {
        if (dur_us <= 0.0 || !std::isfinite(ts_us) || !std::isfinite(dur_us)) return;
        sep();
        char b[256];
        std::snprintf(b, sizeof b, "{\"name\":%s,\"cat\":%s,\"ph\":\"X\",\"ts\":%.1f,\"dur\":%.1f,\"pid\":1,\"tid\":%d",
                      json_escape(name).c_str(), json_escape(cat).c_str(), safe_num(ts_us), safe_num(dur_us), tid);
        out += b;
        if (args_json && !args_json->empty()) {
            out += ",\"args\":";
            out += *args_json;
        }
        out += "}";
    };

    // Track 1: Host frames + nested CPU phases + counter tracks.
    double synth_us = 0.0;
    for (const FrameTimes& f : frames) {
        const double f_dur = (f.start_ns > 0 && f.end_ns > f.start_ns)
                                 ? static_cast<double>(f.end_ns - f.start_ns) / 1000.0
                                 : std::max(0.0, safe_num(static_cast<double>(f.frame)) * 1000.0);
        const double f_ts = (have_t0 && f.start_ns > 0) ? static_cast<double>(f.start_ns - t0_ns) / 1000.0 : synth_us;
        const double f_end = f_ts + f_dur;
        synth_us = f_end;
        const int64_t f_end_ns = (f.start_ns > 0 && f.end_ns >= f.start_ns)
                                     ? f.end_ns
                                     : (f.start_ns > 0 ? f.start_ns + static_cast<int64_t>(std::llround(f_dur * 1000.0)) : 0);

        char args[640];
        std::snprintf(args, sizeof args,
                      "{\"frame\":%llu,\"sim_tick\":%llu,\"start_ns\":%lld,\"end_ns\":%lld,\"mode\":\"%s\","
                      "\"ticks_ran\":%u,\"draws\":%u,\"draw_calls\":%u,\"instances\":%u,\"units\":%u,\"particles\":%u,"
                      "\"pending_pso\":%u,\"pending_assets\":%u,\"settled\":%s,\"gpu_frame_ms\":%.3f}",
                      static_cast<unsigned long long>(f.frame_index), static_cast<unsigned long long>(f.sim_tick),
                      static_cast<long long>(f.start_ns), static_cast<long long>(f_end_ns), profile::mode_name(f.mode),
                      static_cast<unsigned>(f.ticks_ran), f.draws, f.draw_calls, f.instances, f.units, f.particles,
                      f.pending_pso, f.pending_assets, f.settled ? "true" : "false",
                      f.gpu_frame >= 0.0f ? safe_num(static_cast<double>(f.gpu_frame)) : 0.0);
        const std::string args_s(args);
        const std::string fname = std::string("frame [") + profile::mode_name(f.mode) + "]";
        emit_x(1, fname, "frame", f_ts, f_dur, &args_s);

        double cur = f_ts;
        auto child = [&](const char* name, float ms_val) -> std::pair<double, double> {
            const double d = std::min(std::max(0.0, safe_num(static_cast<double>(ms_val)) * 1000.0), std::max(0.0, f_end - cur));
            const double s = cur;
            if (d > 1.0) emit_x(1, name, "cpu", s, d);
            cur += d;
            return {s, d};
        };
        child("input", f.input);
        const auto [sim_s, sim_d] = child("sim", f.sim);
        if (f.snapshot > 0.0f && sim_d > 1.0) {
            const double sn_d = std::min(safe_num(static_cast<double>(f.snapshot)) * 1000.0, sim_d);
            if (sn_d > 1.0) emit_x(1, "snapshot", "cpu", sim_s + (sim_d - sn_d), sn_d);
        }
        child("story", f.story);
        const auto [ren_s, ren_d] = child("render", f.render);
        if (ren_d > 1.0) {
            double rcur = ren_s;
            const double rend = ren_s + ren_d;
            auto rsub = [&](const char* name, float ms_val) -> std::pair<double, double> {
                const double d = std::min(std::max(0.0, safe_num(static_cast<double>(ms_val)) * 1000.0), std::max(0.0, rend - rcur));
                const double s = rcur;
                if (d > 1.0) emit_x(1, name, "render", s, d);
                rcur += d;
                return {s, d};
            };
            rsub("pre_frame", f.pre_frame);
            rsub("wait_acquire", f.wait_acquire);
            rsub("record_acquires", f.record_acquires);
            rsub("ui_upload", f.ui_upload);
            rsub("prepare", f.prepare);
            const auto [wr_s, wr_d] = rsub("world_render", f.world_render);
            if (wr_d > 1.0) {
                double wcur = wr_s;
                const double wend = wr_s + wr_d;
                auto wsub = [&](const char* name, float ms_val) {
                    const double d =
                        std::min(std::max(0.0, safe_num(static_cast<double>(ms_val)) * 1000.0), std::max(0.0, wend - wcur));
                    if (d > 1.0) emit_x(1, name, "render", wcur, d);
                    wcur += d;
                };
                wsub("wr.cull", f.render_cull);
                wsub("wr.sort", f.render_sort);
                wsub("wr.fill", f.render_fill);
                wsub("wr.record", f.render_record);
                wsub("wr.post", f.render_post);
            }
            rsub("hud_feed", f.hud_feed);
            rsub("hud_build", f.hud_build);
            rsub("gui_build", f.gui_build);
            rsub("hud_record", f.hud_record);
            rsub("submit", f.submit);
            rsub("wait_present", f.wait_present);
        }
        child("audio", f.audio);

        // Counter tracks for Perfetto graphs.
        sep();
        char c1[256];
        std::snprintf(c1, sizeof c1,
                      "{\"name\":\"Scene\",\"ph\":\"C\",\"ts\":%.1f,\"pid\":1,\"tid\":0,"
                      "\"args\":{\"draws\":%u,\"draw_calls\":%u,\"instances\":%u,\"units\":%u,\"particles\":%u}}",
                      safe_num(f_ts), f.draws, f.draw_calls, f.instances, f.units, f.particles);
        out += c1;
        sep();
        char c2[256];
        std::snprintf(c2, sizeof c2,
                      "{\"name\":\"Streaming\",\"ph\":\"C\",\"ts\":%.1f,\"pid\":1,\"tid\":0,"
                      "\"args\":{\"pending_pso\":%u,\"pending_assets\":%u}}",
                      safe_num(f_ts), f.pending_pso, f.pending_assets);
        out += c2;
    }

    // Track 2: Sim ticks with top zones in args.
    const uint32_t zc = std::min(profile::zone_count(), profile::kMaxZones);
    double tick_synth_us = 0.0;
    for (const profile::TickRecord& t : ticks) {
        const uint64_t t_end_ns = (t.start_ns > 0 && t.end_ns >= t.start_ns)
                                      ? t.end_ns
                                      : (t.start_ns > 0 ? t.start_ns + t.total_ns : 0ull);
        const double dur_us = (t.start_ns > 0 && t.end_ns > t.start_ns)
                                  ? static_cast<double>(t.end_ns - t.start_ns) / 1000.0
                                  : static_cast<double>(t.total_ns) / 1000.0;
        const double ts_us = (have_t0 && t.start_ns > 0) ? static_cast<double>(static_cast<int64_t>(t.start_ns) - t0_ns) / 1000.0
                                                         : tick_synth_us;
        tick_synth_us = ts_us + dur_us;
        std::vector<std::pair<uint32_t, uint32_t>> zv;
        for (uint32_t z = 0; z < zc; ++z)
            if (t.zone_ns[z]) zv.emplace_back(t.zone_ns[z], z);
        std::sort(zv.begin(), zv.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        std::string args = "{\"frame\":" + std::to_string(t.frame) + ",\"start_ns\":" + std::to_string(t.start_ns) +
                           ",\"end_ns\":" + std::to_string(t_end_ns) + ",\"mode\":\"" + profile::mode_name(t.mode) + "\"";
        for (size_t i = 0; i < zv.size() && i < 8; ++i) {
            char zb[128];
            std::snprintf(zb, sizeof zb, ",%s:%.3f", json_escape(profile::zone_name(static_cast<profile::ZoneId>(zv[i].second))).c_str(),
                          static_cast<double>(zv[i].first) / 1e6);
            args += zb;
        }
        args += "}";
        const std::string tname = std::string("tick [") + profile::mode_name(t.mode) + "]";
        emit_x(2, tname, "sim", ts_us, dur_us, &args);
    }

    // Track 3: GPU passes.
    double gpu_synth_us = 0.0;
    for (const GpuFrameRecord& g : gpu) {
        double frame_us = 0.0;
        double sum_us = 0.0;
        for (const GpuScopeSample& s : g.scopes) {
            const double d = std::max(0.0, safe_num(static_cast<double>(s.ms)) * 1000.0);
            if (s.name == "frame") frame_us = d;
            else if (!s.nested()) sum_us += d;
        }
        if (frame_us <= 0.0) frame_us = sum_us;
        const double ts_us = (have_t0 && g.start_ns > 0) ? static_cast<double>(g.start_ns - t0_ns) / 1000.0 : gpu_synth_us;
        gpu_synth_us = ts_us + frame_us;
        std::string args = "{\"frame\":" + std::to_string(g.frame_index) + ",\"mode\":\"" + profile::mode_name(g.mode) + "\"";
        for (const GpuScopeSample& s : g.scopes) {
            char sb[128];
            const std::string_view key = (s.name == "frame") ? std::string_view("gpu_frame_ms") : std::string_view(s.name);
            std::snprintf(sb, sizeof sb, ",%s:%.3f", json_escape(key).c_str(), safe_num(static_cast<double>(s.ms)));
            args += sb;
        }
        args += "}";
        emit_x(3, std::string("gpu [") + profile::mode_name(g.mode) + "]", "gpu", ts_us, frame_us, &args);
        double cur = ts_us;
        const double gend = ts_us + frame_us;
        for (const GpuScopeSample& s : g.scopes) {
            if (s.name == "frame" || s.nested()) continue;
            const double d = std::min(std::max(0.0, safe_num(static_cast<double>(s.ms)) * 1000.0), std::max(0.0, gend - cur));
            if (d > 1.0) emit_x(3, s.name, "gpu", cur, d);
            cur += d;
        }
    }

    out += "\n]}\n";
    return out;
}

std::string FrameOverlay::chrome_trace(const std::vector<profile::TickRecord>& ticks) const {
    return format_chrome_trace(log_frames_, log_gpu_, ticks);
}

}  // namespace alamo_game_app
