#include "alamo/audio/miniaudio_backend.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include "alamo/audio/decode.hpp"
#include "alamo/core/heartbeat.hpp"
#include "alamo/core/hash.hpp"
#include "ma_include.hpp"
#include "memory_file.hpp"

namespace alamo::audio {

namespace {

// Stream voice data source: presents the device format to miniaudio (no miniaudio resampling); reads run
// on the device thread and pull through StreamResampler, which always fills the block (silence on underrun)
// so the sound never reaches an end.
struct PullSource {             // standard layout: miniaudio hands back &base
    ma_data_source_base base;  // must be first
    StreamResampler* resampler;
    bool ok;
};

ma_result pull_read(ma_data_source* ds, void* out, ma_uint64 frames, ma_uint64* read) {
    PullSource* s = static_cast<PullSource*>(ds);
    s->resampler->read(static_cast<float*>(out), static_cast<size_t>(frames));
    if (read) *read = frames;
    return MA_SUCCESS;
}
ma_result pull_seek(ma_data_source*, ma_uint64) { return MA_NOT_IMPLEMENTED; }
ma_result pull_format(ma_data_source* ds, ma_format* format, ma_uint32* channels, ma_uint32* rate, ma_channel* map,
                      size_t map_cap) {
    const PullSource* s = static_cast<const PullSource*>(ds);
    if (format) *format = ma_format_f32;
    if (channels) *channels = s->resampler->device_channels();
    if (rate) *rate = s->resampler->device_rate();
    if (map) ma_channel_map_init_standard(ma_standard_channel_map_default, map, map_cap, s->resampler->device_channels());
    return MA_SUCCESS;
}
ma_result pull_cursor(ma_data_source*, ma_uint64* cursor) {
    if (cursor) *cursor = 0;
    return MA_NOT_IMPLEMENTED;
}
ma_result pull_length(ma_data_source*, ma_uint64* length) {
    if (length) *length = 0;
    return MA_NOT_IMPLEMENTED;
}

ma_data_source_vtable make_pull_vtable() {
    ma_data_source_vtable v{};
    v.onRead = pull_read;
    v.onSeek = pull_seek;
    v.onGetDataFormat = pull_format;
    v.onGetCursor = pull_cursor;
    v.onGetLength = pull_length;
    return v;
}
const ma_data_source_vtable g_pull_vtable = make_pull_vtable();

// Lock-free-to-mix software SFX mixer attached once to ma_engine in live mode (!no_device).
// Eliminates per-SFX ma_sound_init/uninit, resampler churn, and ma_node_input_bus_detach ma_yield() stalls
// against the 10 ms WASAPI callback. PcmBuffer pointers remain valid for the entire lifetime of Impl
// because `cache` is append-only and cleared only after ma_engine_uninit stops the audio thread.
// limit: live software SFX mixer voice slot cap (excess voices fall back to ma_sound)
constexpr uint32_t kMaxMixerSlots = 512;

struct MixerCmd {
    enum class Kind : uint8_t { Start, Set, Stop, Pause };
    Kind kind = Kind::Stop;
    uint32_t slot = 0;
    uint64_t gen = 0;
    const PcmBuffer* pcm = nullptr;
    VoiceParams params{};
    bool paused = false;
};

struct MixerVoice {
    const PcmBuffer* pcm = nullptr;
    uint64_t gen = 0;
    double cursor = 0.0;
    VoiceParams params{};
    bool active = false;
    bool paused = false;
};

struct SfxMixerState {
    uint32_t dev_rate = 44100;
    uint32_t dev_channels = 2;
    std::mutex cmd_mu;
    std::vector<MixerCmd> pending_cmds;
    std::vector<MixerCmd> local_cmds;
    std::array<MixerVoice, kMaxMixerSlots> slots{};
    std::array<std::atomic<uint64_t>, kMaxMixerSlots> done_gen{};

    SfxMixerState() {
        pending_cmds.reserve(256);
        local_cmds.reserve(256);
        for (auto& g : done_gen) g.store(0, std::memory_order_relaxed);
    }

    void push(const MixerCmd& cmd) {
        std::lock_guard<std::mutex> lk(cmd_mu);
        pending_cmds.push_back(cmd);
    }

    void apply_cmds() {
        local_cmds.clear();
        {
            std::lock_guard<std::mutex> lk(cmd_mu);
            if (!pending_cmds.empty()) local_cmds.swap(pending_cmds);
        }
        for (const MixerCmd& c : local_cmds) {
            if (c.slot >= kMaxMixerSlots) continue;
            MixerVoice& v = slots[c.slot];
            switch (c.kind) {
                case MixerCmd::Kind::Start:
                    v.pcm = c.pcm;
                    v.gen = c.gen;
                    v.cursor = 0.0;
                    v.params = c.params;
                    v.paused = c.paused;
                    v.active = c.pcm != nullptr && c.pcm->frames() > 0 && c.pcm->channels > 0;
                    if (!v.active) done_gen[c.slot].store(c.gen, std::memory_order_release);
                    break;
                case MixerCmd::Kind::Set:
                    if (v.active && v.gen == c.gen) v.params = c.params;
                    break;
                case MixerCmd::Kind::Stop:
                    if (v.gen == c.gen) {
                        v.active = false;
                        v.pcm = nullptr;
                    }
                    break;
                case MixerCmd::Kind::Pause:
                    if (v.active && v.gen == c.gen) v.paused = c.paused;
                    break;
            }
        }
    }

    void mix(float* out, size_t frames) {
        apply_cmds();
        const uint32_t dch = dev_channels;
        std::memset(out, 0, frames * static_cast<size_t>(dch) * sizeof(float));
        if (frames == 0 || dch == 0 || dev_rate == 0) return;
        const double inv_dev_rate = 1.0 / static_cast<double>(dev_rate);
        for (uint32_t s = 0; s < kMaxMixerSlots; ++s) {
            MixerVoice& v = slots[s];
            if (!v.active || v.paused || !v.pcm) continue;
            const PcmBuffer& pcm = *v.pcm;
            const size_t total = pcm.frames();
            const uint32_t sch = pcm.channels;
            if (total == 0 || sch == 0) {
                v.active = false;
                done_gen[s].store(v.gen, std::memory_order_release);
                continue;
            }
            const float gain = v.params.gain;
            const float pan = std::clamp(v.params.pan, -1.0f, 1.0f);
            const float gain_l = gain * (pan > 0.0f ? (1.0f - pan) : 1.0f);
            const float gain_r = gain * (pan < 0.0f ? (1.0f + pan) : 1.0f);
            const double pitch = static_cast<double>(v.params.pitch > 0.0f ? v.params.pitch : 1.0f);
            const double step = static_cast<double>(pcm.sample_rate) * inv_dev_rate * pitch;
            const double total_d = static_cast<double>(total);
            const bool loop = v.params.loop;
            const float* src = pcm.samples.data();
            double cur = v.cursor;
            if (gain <= 0.0f) {
                cur += step * static_cast<double>(frames);
                if (cur >= total_d) {
                    if (loop) cur = std::fmod(cur, total_d);
                    else {
                        v.active = false;
                        done_gen[s].store(v.gen, std::memory_order_release);
                        continue;
                    }
                }
                v.cursor = cur;
                continue;
            }
            for (size_t f = 0; f < frames; ++f) {
                if (cur >= total_d) {
                    if (loop) {
                        cur = std::fmod(cur, total_d);
                    } else {
                        v.active = false;
                        done_gen[s].store(v.gen, std::memory_order_release);
                        break;
                    }
                }
                const size_t i0 = static_cast<size_t>(cur);
                const float frac = static_cast<float>(cur - static_cast<double>(i0));
                const size_t i1 = (i0 + 1 < total) ? (i0 + 1) : (loop ? size_t{0} : i0);
                if (dch == 2) {
                    float sl = 0.0f;
                    float sr = 0.0f;
                    if (sch == 1) {
                        const float sample = src[i0] + (src[i1] - src[i0]) * frac;
                        sl = sample;
                        sr = sample;
                    } else {
                        const size_t o0 = i0 * sch;
                        const size_t o1 = i1 * sch;
                        sl = src[o0] + (src[o1] - src[o0]) * frac;
                        sr = src[o0 + 1] + (src[o1 + 1] - src[o0 + 1]) * frac;
                    }
                    out[f * 2] += sl * gain_l;
                    out[f * 2 + 1] += sr * gain_r;
                } else {
                    const size_t o0 = i0 * sch;
                    const size_t o1 = i1 * sch;
                    const float sample = (sch == 1)
                                             ? (src[i0] + (src[i1] - src[i0]) * frac)
                                             : 0.5f * ((src[o0] + (src[o1] - src[o0]) * frac) +
                                                       (src[o0 + 1] + (src[o1 + 1] - src[o0 + 1]) * frac));
                    for (uint32_t c = 0; c < dch; ++c) out[f * dch + c] += sample * gain;
                }
                cur += step;
            }
            v.cursor = cur;
        }
    }
};

// Standard-layout wrapper (mirrors PullSource) so static_cast<SfxMixerSource*>(ma_data_source*) is strictly well-defined.
struct SfxMixerSource {
    ma_data_source_base base;  // must be first
    SfxMixerState* state;
    bool ok;
};

ma_result sfx_mixer_read(ma_data_source* ds, void* out, ma_uint64 frames, ma_uint64* read) {
    SfxMixerSource* s = static_cast<SfxMixerSource*>(ds);
    s->state->mix(static_cast<float*>(out), static_cast<size_t>(frames));
    if (read) *read = frames;
    return MA_SUCCESS;
}
ma_result sfx_mixer_format(ma_data_source* ds, ma_format* format, ma_uint32* channels, ma_uint32* rate,
                           ma_channel* map, size_t map_cap) {
    const SfxMixerSource* s = static_cast<const SfxMixerSource*>(ds);
    if (format) *format = ma_format_f32;
    if (channels) *channels = s->state->dev_channels;
    if (rate) *rate = s->state->dev_rate;
    if (map) ma_channel_map_init_standard(ma_standard_channel_map_default, map, map_cap, s->state->dev_channels);
    return MA_SUCCESS;
}
ma_data_source_vtable make_sfx_mixer_vtable() {
    ma_data_source_vtable v{};
    v.onRead = sfx_mixer_read;
    v.onSeek = pull_seek;
    v.onGetDataFormat = sfx_mixer_format;
    v.onGetCursor = pull_cursor;
    v.onGetLength = pull_length;
    return v;
}
const ma_data_source_vtable g_sfx_mixer_vtable = make_sfx_mixer_vtable();

// Heap-allocated so `dec` keeps a stable pointer to `file` when transferred from the loader thread into `Voice`.
struct StreamData {
    std::vector<uint8_t> bytes;
    detail::MemoryFile file;
    ma_decoder dec{};
    bool dec_ok = false;

    StreamData() = default;
    StreamData(const StreamData&) = delete;
    StreamData& operator=(const StreamData&) = delete;
    ~StreamData() {
        if (dec_ok) ma_decoder_uninit(&dec);
    }
};

struct Voice {
    ma_sound sound{};
    bool sound_ok = false;
    bool loading = false;
    int32_t mixer_slot = -1;
    uint64_t mixer_gen = 0;
    VoiceParams params{};
    std::unique_ptr<StreamResampler> resampler;  // stream voices
    std::unique_ptr<PullSource> pull;
    // SFX: cached PCM + a ref data source over it (offline / fallback path).
    std::shared_ptr<const PcmBuffer> pcm;
    ma_audio_buffer_ref ref{};
    bool ref_ok = false;
    // Music/speech: owned bytes + streaming decoder reading them through a bounded VFS file (decode.cpp's fuzz-hang
    // fix; the device thread reads through `stream->file` until ma_decoder_uninit).
    std::unique_ptr<StreamData> stream;
    bool paused = false;  // held by pause() (ma_sound_stop keeps the cursor)

    Voice() = default;
    Voice(const Voice&) = delete;
    Voice& operator=(const Voice&) = delete;
    ~Voice() {
        if (sound_ok) ma_sound_uninit(&sound);  // detached from the graph: the device thread no longer reads it
        if (pull && pull->ok) ma_data_source_uninit(&pull->base);
        stream.reset();
        if (ref_ok) ma_audio_buffer_ref_uninit(&ref);
    }
};

struct LoadReq {
    uint32_t voice = 0;  // 0 for SFX (may serve multiple waiting voices)
    SampleRef sample;
    std::string key;
};

struct LoadDone {
    uint32_t voice = 0;
    Bus bus = Bus::Sfx2D;
    std::string key;
    std::shared_ptr<const PcmBuffer> pcm;
    std::unique_ptr<StreamData> stream;
    std::string error;
};

}  // namespace

struct MiniaudioBackend::Impl {
    const SampleSource* samples = nullptr;
    ma_engine engine{};
    bool engine_ok = false;
    bool async_load = false;  // true on live audio device; false for offline no_device unit tests
    std::unordered_map<uint32_t, std::unique_ptr<Voice>> voices;
    std::unordered_map<std::string, std::shared_ptr<const PcmBuffer>> cache;  // normalize_name(file)
    std::unordered_set<std::string> missing;                                  // negative cache: missing / undecodable SFX samples
    std::unordered_set<std::string> missing_stream;                           // negative cache: missing / undecodable streams
    std::unordered_map<std::string, std::vector<uint32_t>> waiting_sfx;       // key -> voices awaiting async SFX decode
    std::string error;

    std::mutex load_mu;
    std::condition_variable load_cv;
    std::deque<LoadReq> load_q;
    std::deque<LoadDone> done_q;
    std::deque<std::unique_ptr<Voice>> retire_q;  // Music/Speech voices uninited off the main thread
    bool stop_loader = false;
    std::thread loader;

    std::unique_ptr<SfxMixerState> mixer;
    std::unique_ptr<SfxMixerSource> mixer_source;
    ma_sound mixer_sound{};
    bool mixer_sound_ok = false;
    std::vector<uint32_t> free_slots;
    uint64_t next_mixer_gen = 0;

    void start_live_audio() {
        async_load = true;
        auto state = std::make_unique<SfxMixerState>();
        state->dev_rate = ma_engine_get_sample_rate(&engine);
        state->dev_channels = ma_engine_get_channels(&engine);
        auto src = std::make_unique<SfxMixerSource>();
        src->state = state.get();
        src->ok = false;
        ma_data_source_config dc = ma_data_source_config_init();
        dc.vtable = &g_sfx_mixer_vtable;
        if (ma_data_source_init(&dc, &src->base) == MA_SUCCESS) {
            src->ok = true;
            if (ma_sound_init_from_data_source(&engine, &src->base, MA_SOUND_FLAG_NO_SPATIALIZATION, nullptr,
                                               &mixer_sound) == MA_SUCCESS) {
                mixer_sound_ok = true;
                ma_sound_start(&mixer_sound);
                mixer = std::move(state);
                mixer_source = std::move(src);
                free_slots.reserve(kMaxMixerSlots);
                for (uint32_t s = kMaxMixerSlots; s-- > 0;) free_slots.push_back(s);
            } else {
                ma_data_source_uninit(&src->base);
            }
        }
        loader = std::thread([this] { loader_loop(); });
    }

    void loader_loop() {
        diagnostics::WatchThread watch(diagnostics::ThreadRole::Audio);
        for (;;) {
            LoadReq req;
            bool has_req = false;
            std::deque<std::unique_ptr<Voice>> retired;
            {
                std::unique_lock<std::mutex> lk(load_mu);
                load_cv.wait(lk, [this] { return stop_loader || !load_q.empty() || !retire_q.empty(); });
                if (!retire_q.empty()) retired.swap(retire_q);
                if (!load_q.empty()) {
                    req = std::move(load_q.front());
                    load_q.pop_front();
                    has_req = true;
                } else if (stop_loader && retired.empty()) {
                    break;
                }
            }
            diagnostics::Work busy;
            retired.clear();  // ma_sound_uninit runs off the main thread
            if (!has_req) continue;
            LoadDone res;
            res.voice = req.voice;
            res.bus = req.sample.bus;
            res.key = std::move(req.key);
            if (req.sample.bus == Bus::Sfx2D || req.sample.bus == Bus::Sfx3D) {
                std::vector<uint8_t> bytes;
                if (!samples->read(req.sample, bytes)) {
                    res.error = "missing sample " + req.sample.file;
                } else {
                    auto pcm = std::make_shared<PcmBuffer>();
                    std::string err;
                    if (decode_audio(bytes, *pcm, &err)) res.pcm = std::move(pcm);
                    else res.error = req.sample.file + ": " + err;
                }
            } else {
                auto sd = std::make_unique<StreamData>();
                if (!samples->read(req.sample, sd->bytes)) {
                    res.error = "missing stream " + req.sample.file;
                } else {
                    sd->file.bytes = sd->bytes;
                    const ma_decoder_config dc = ma_decoder_config_init(ma_format_f32, 0, 0);
                    if (detail::init_decoder(sd->file, dc, sd->dec) == MA_SUCCESS) {
                        sd->dec_ok = true;
                        res.stream = std::move(sd);
                    } else {
                        res.error = "cannot decode " + req.sample.file;
                    }
                }
            }
            {
                std::lock_guard<std::mutex> lk(load_mu);
                done_q.push_back(std::move(res));
            }
        }
    }

    ~Impl() {
        if (loader.joinable()) {
            {
                std::lock_guard<std::mutex> lk(load_mu);
                stop_loader = true;
            }
            load_cv.notify_all();
            loader.join();
        }
        retire_q.clear();
        voices.clear();
        if (mixer_sound_ok) ma_sound_uninit(&mixer_sound);
        if (mixer_source && mixer_source->ok) ma_data_source_uninit(&mixer_source->base);
        mixer_source.reset();
        mixer.reset();
        if (engine_ok) ma_engine_uninit(&engine);
        done_q.clear();
        cache.clear();
    }

    void remove_voice(uint32_t voice) {
        auto it = voices.find(voice);
        if (it == voices.end()) return;
        std::unique_ptr<Voice> v = std::move(it->second);
        voices.erase(it);
        if (v->mixer_slot >= 0) {
            const auto slot = static_cast<uint32_t>(v->mixer_slot);
            if (mixer) mixer->push({MixerCmd::Kind::Stop, slot, v->mixer_gen, nullptr, {}, false});
            free_slots.push_back(slot);
            v->mixer_slot = -1;
            return;
        }
        // Defer Music/Speech ma_sound_uninit to the loader thread so the main thread never spins in
        // ma_node_input_bus_detach waiting for the WASAPI audio callback. Movie pull streams must
        // uninit synchronously because their PcmPullFn may reference a MoviePlayer destroyed next.
        if (async_load && v->sound_ok && !v->pull) {
            {
                std::lock_guard<std::mutex> lk(load_mu);
                retire_q.push_back(std::move(v));
            }
            load_cv.notify_one();
        }
    }

    bool attach_sfx(Voice& v, std::shared_ptr<const PcmBuffer> pcm) {
        if (!pcm || pcm->frames() == 0 || pcm->channels == 0) {
            error = "empty pcm buffer";
            return false;
        }
        if (mixer && mixer_sound_ok && !free_slots.empty()) {
            const uint32_t slot = free_slots.back();
            free_slots.pop_back();
            const uint64_t gen = ++next_mixer_gen;
            v.pcm = std::move(pcm);
            v.mixer_slot = static_cast<int32_t>(slot);
            v.mixer_gen = gen;
            v.loading = false;
            mixer->push({MixerCmd::Kind::Start, slot, gen, v.pcm.get(), v.params, v.paused});
            return true;
        }
        v.pcm = std::move(pcm);
        if (ma_audio_buffer_ref_init(ma_format_f32, v.pcm->channels, v.pcm->samples.data(), v.pcm->frames(), &v.ref) !=
            MA_SUCCESS) {
            error = "ma_audio_buffer_ref_init failed";
            return false;
        }
        v.ref.sampleRate = v.pcm->sample_rate;
        v.ref_ok = true;
        if (ma_sound_init_from_data_source(&engine, &v.ref, MA_SOUND_FLAG_NO_SPATIALIZATION, nullptr, &v.sound) !=
            MA_SUCCESS) {
            error = "ma_sound_init_from_data_source failed";
            return false;
        }
        v.sound_ok = true;
        v.loading = false;
        apply(v, v.params);
        if (!v.paused) ma_sound_start(&v.sound);
        return true;
    }

    bool attach_stream(Voice& v, std::unique_ptr<StreamData> sd) {
        v.stream = std::move(sd);
        if (ma_sound_init_from_data_source(&engine, &v.stream->dec, MA_SOUND_FLAG_NO_SPATIALIZATION, nullptr,
                                           &v.sound) != MA_SUCCESS) {
            error = "ma_sound_init_from_data_source failed";
            return false;
        }
        v.sound_ok = true;
        v.loading = false;
        apply(v, v.params);
        if (!v.paused) ma_sound_start(&v.sound);
        return true;
    }

    void drain_ready() {
        if (!async_load) return;
        std::deque<LoadDone> ready;
        {
            std::lock_guard<std::mutex> lk(load_mu);
            if (done_q.empty()) return;
            ready.swap(done_q);
        }
        for (LoadDone& res : ready) {
            if (res.bus == Bus::Sfx2D || res.bus == Bus::Sfx3D) {
                std::shared_ptr<const PcmBuffer> pcm;
                if (res.pcm) {
                    pcm = cache.emplace(res.key, std::move(res.pcm)).first->second;
                } else {
                    if (!res.error.empty()) error = std::move(res.error);
                    missing.insert(res.key);
                }
                if (auto wit = waiting_sfx.find(res.key); wit != waiting_sfx.end()) {
                    for (const uint32_t vid : wit->second) {
                        auto vit = voices.find(vid);
                        if (vit == voices.end() || !vit->second->loading) continue;
                        if (pcm) {
                            if (!attach_sfx(*vit->second, pcm)) vit->second->loading = false;
                        } else {
                            vit->second->loading = false;
                        }
                    }
                    waiting_sfx.erase(wit);
                }
            } else {
                if (!res.stream) {
                    if (!res.error.empty()) error = std::move(res.error);
                    missing_stream.insert(res.key);
                }
                if (auto vit = voices.find(res.voice); vit != voices.end() && vit->second->loading) {
                    if (res.stream) {
                        if (!attach_stream(*vit->second, std::move(res.stream))) vit->second->loading = false;
                    } else {
                        vit->second->loading = false;
                    }
                }
            }
        }
    }

    // SFX buses: the decoded PCM of `sample` from the cache, decoding it on the first use. nullptr = missing / undecodable.
    std::shared_ptr<const PcmBuffer> cached_pcm(const SampleRef& sample) {
        const std::string key = normalize_name(sample.file);
        auto it = cache.find(key);
        if (it != cache.end()) return it->second;
        if (missing.find(key) != missing.end()) return nullptr;
        std::vector<uint8_t> bytes;
        if (!samples->read(sample, bytes)) {
            error = "missing sample " + sample.file;
            missing.insert(key);
            return nullptr;
        }
        auto pcm = std::make_shared<PcmBuffer>();
        std::string err;
        if (!decode_audio(bytes, *pcm, &err)) {
            error = sample.file + ": " + err;
            missing.insert(key);
            return nullptr;
        }
        return cache.emplace(key, std::move(pcm)).first->second;
    }

    void apply(Voice& v, const VoiceParams& p) {
        v.params = p;
        if (v.mixer_slot >= 0) {
            if (mixer) mixer->push({MixerCmd::Kind::Set, static_cast<uint32_t>(v.mixer_slot), v.mixer_gen, nullptr, p, v.paused});
            return;
        }
        if (!v.sound_ok) return;
        ma_sound_set_volume(&v.sound, p.gain);
        ma_sound_set_pan(&v.sound, p.pan);
        ma_sound_set_pitch(&v.sound, p.pitch > 0.0f ? p.pitch : 1.0f);
        ma_sound_set_looping(&v.sound, p.loop ? MA_TRUE : MA_FALSE);
    }
};

MiniaudioBackend::MiniaudioBackend(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
MiniaudioBackend::~MiniaudioBackend() = default;

std::unique_ptr<MiniaudioBackend> MiniaudioBackend::create(const SampleSource& samples, const MiniaudioConfig& cfg,
                                                           std::string* err) {
    auto impl = std::make_unique<Impl>();
    impl->samples = &samples;
    ma_engine_config ec = ma_engine_config_init();
    ec.noDevice = cfg.no_device ? MA_TRUE : MA_FALSE;
    ec.channels = cfg.channels;
    ec.sampleRate = cfg.sample_rate;
    if (cfg.no_device && ec.sampleRate == 0) ec.sampleRate = 44100;
    const ma_result r = ma_engine_init(&ec, &impl->engine);
    if (r != MA_SUCCESS) {
        if (err) *err = std::string("ma_engine_init: ") + ma_result_description(r);
        return nullptr;
    }
    impl->engine_ok = true;
    // #1493: Miles Sound System applies software-mixer polyphony headroom (~-12 dB) before output; miniaudio sums f32
    // voices linearly at 1.0 master gain, running ~12 dB hotter and clipping above 0 dBFS on multi-voice mixes.
    // Offline no_device unit tests assert raw unity voice levels directly.
    if (!cfg.no_device) {
        ma_engine_set_volume(&impl->engine, 0.25f);
        impl->start_live_audio();
    }
    return std::unique_ptr<MiniaudioBackend>(new MiniaudioBackend(std::move(impl)));
}

bool MiniaudioBackend::load(const SampleRef& sample) {
    Impl& im = *impl_;
    im.drain_ready();
    if (sample.bus == Bus::Sfx2D || sample.bus == Bus::Sfx3D) {
        if (!im.async_load) return im.cached_pcm(sample) != nullptr;
        const std::string key = normalize_name(sample.file);
        if (im.cache.find(key) != im.cache.end()) return true;
        if (im.missing.find(key) != im.missing.end()) return false;
        if (!im.samples->exists(sample)) {
            im.error = "missing sample " + sample.file;
            im.missing.insert(key);
            return false;
        }
        if (im.waiting_sfx.find(key) == im.waiting_sfx.end()) {
            im.waiting_sfx.emplace(key, std::vector<uint32_t>{});
            {
                std::lock_guard<std::mutex> lk(im.load_mu);
                im.load_q.push_back({0u, sample, key});
            }
            im.load_cv.notify_one();
        }
        return true;
    }
    return im.samples->exists(sample);
}

bool MiniaudioBackend::start(uint32_t voice, const SampleRef& sample, const VoiceParams& p) {
    Impl& im = *impl_;
    im.drain_ready();
    im.remove_voice(voice);  // restart = fresh sound
    auto v = std::make_unique<Voice>();
    v->params = p;
    if (sample.bus == Bus::Sfx2D || sample.bus == Bus::Sfx3D) {
        const std::string key = normalize_name(sample.file);
        if (auto it = im.cache.find(key); it != im.cache.end()) {
            if (!im.attach_sfx(*v, it->second)) return false;
            im.voices.emplace(voice, std::move(v));
            return true;
        }
        if (im.missing.find(key) != im.missing.end()) return false;
        if (im.async_load) {
            if (!im.samples->exists(sample)) {
                im.error = "missing sample " + sample.file;
                im.missing.insert(key);
                return false;
            }
            v->loading = true;
            im.voices.emplace(voice, std::move(v));
            auto [wit, fresh] = im.waiting_sfx.try_emplace(key);
            wit->second.push_back(voice);
            if (fresh) {
                {
                    std::lock_guard<std::mutex> lk(im.load_mu);
                    im.load_q.push_back({0u, sample, key});
                }
                im.load_cv.notify_one();
            }
            return true;
        }
        std::shared_ptr<const PcmBuffer> pcm = im.cached_pcm(sample);
        if (!pcm || !im.attach_sfx(*v, std::move(pcm))) return false;
        im.voices.emplace(voice, std::move(v));
        return true;
    }
    if (im.async_load) {
        std::string key(size_t{1}, static_cast<char>('0' + static_cast<int>(sample.bus)));
        key += normalize_name(sample.file);
        if (im.missing_stream.find(key) != im.missing_stream.end()) return false;
        if (!im.samples->exists(sample)) {
            im.error = "missing stream " + sample.file;
            im.missing_stream.insert(key);
            return false;
        }
        v->loading = true;
        im.voices.emplace(voice, std::move(v));
        {
            std::lock_guard<std::mutex> lk(im.load_mu);
            im.load_q.push_back({voice, sample, std::move(key)});
        }
        im.load_cv.notify_one();
        return true;
    }
    auto sd = std::make_unique<StreamData>();
    if (!im.samples->read(sample, sd->bytes)) {
        im.error = "missing stream " + sample.file;
        return false;
    }
    sd->file.bytes = sd->bytes;
    const ma_decoder_config dc = ma_decoder_config_init(ma_format_f32, 0, 0);
    if (detail::init_decoder(sd->file, dc, sd->dec) != MA_SUCCESS) {
        im.error = "cannot decode " + sample.file;
        return false;
    }
    sd->dec_ok = true;
    if (!im.attach_stream(*v, std::move(sd))) return false;
    im.voices.emplace(voice, std::move(v));
    return true;
}

bool MiniaudioBackend::start_stream(uint32_t voice, const PcmStreamFormat& format, PcmPullFn pull,
                                    const VoiceParams& p) {
    Impl& im = *impl_;
    im.remove_voice(voice);
    auto v = std::make_unique<Voice>();
    v->resampler = std::make_unique<StreamResampler>(format, ma_engine_get_sample_rate(&im.engine),
                                                     ma_engine_get_channels(&im.engine), std::move(pull));
    v->pull = std::make_unique<PullSource>();
    v->pull->resampler = v->resampler.get();
    v->pull->ok = false;
    ma_data_source_config dc = ma_data_source_config_init();
    dc.vtable = &g_pull_vtable;
    if (ma_data_source_init(&dc, &v->pull->base) != MA_SUCCESS) {
        im.error = "ma_data_source_init failed";
        return false;
    }
    v->pull->ok = true;
    if (ma_sound_init_from_data_source(&im.engine, &v->pull->base, MA_SOUND_FLAG_NO_SPATIALIZATION, nullptr,
                                       &v->sound) != MA_SUCCESS) {
        im.error = "ma_sound_init_from_data_source failed (stream)";
        return false;
    }
    v->sound_ok = true;
    im.apply(*v, p);
    ma_sound_start(&v->sound);
    im.voices.emplace(voice, std::move(v));
    return true;
}

void MiniaudioBackend::set(uint32_t voice, const VoiceParams& p) {
    auto it = impl_->voices.find(voice);
    if (it != impl_->voices.end()) impl_->apply(*it->second, p);
}

void MiniaudioBackend::stop(uint32_t voice) { impl_->remove_voice(voice); }

bool MiniaudioBackend::playing(uint32_t voice) const {
    auto it = impl_->voices.find(voice);
    if (it == impl_->voices.end()) return false;
    Voice& v = *it->second;
    if (v.loading) return true;
    if (v.mixer_slot >= 0) {
        if (!impl_->mixer) return false;
        return impl_->mixer->done_gen[static_cast<size_t>(v.mixer_slot)].load(std::memory_order_acquire) != v.mixer_gen;
    }
    if (!v.sound_ok) return false;
    if (v.paused) return !ma_sound_at_end(&v.sound);
    return ma_sound_is_playing(&v.sound) && !ma_sound_at_end(&v.sound);
}

void MiniaudioBackend::pause(uint32_t voice, bool paused) {
    auto it = impl_->voices.find(voice);
    if (it == impl_->voices.end() || it->second->paused == paused) return;
    Voice& v = *it->second;
    v.paused = paused;
    if (v.mixer_slot >= 0) {
        if (impl_->mixer) {
            impl_->mixer->push(
                {MixerCmd::Kind::Pause, static_cast<uint32_t>(v.mixer_slot), v.mixer_gen, nullptr, {}, paused});
        }
        return;
    }
    if (!v.sound_ok) return;
    if (paused) ma_sound_stop(&v.sound);  // the cursor stays: ma_sound_start resumes from it
    else if (!ma_sound_at_end(&v.sound)) ma_sound_start(&v.sound);  // #227: a sound at its end would start over
}

void MiniaudioBackend::advance(double) { impl_->drain_ready(); }

uint64_t MiniaudioBackend::read_mix(float* out, uint64_t frames) {
    ma_uint64 got = 0;
    if (ma_engine_read_pcm_frames(&impl_->engine, out, frames, &got) != MA_SUCCESS) return 0;
    return got;
}

double MiniaudioBackend::output_latency_seconds() const {  // OI host
    ma_device* dev = ma_engine_get_device(&impl_->engine);
    if (!dev || dev->playback.internalSampleRate == 0) return 0.0;
    return static_cast<double>(dev->playback.internalPeriodSizeInFrames) * static_cast<double>(dev->playback.internalPeriods) /
           static_cast<double>(dev->playback.internalSampleRate);
}

uint32_t MiniaudioBackend::sample_rate() const { return ma_engine_get_sample_rate(&impl_->engine); }
size_t MiniaudioBackend::cached_samples() const { return impl_->cache.size(); }
std::string MiniaudioBackend::last_error() const { return impl_->error; }

}  // namespace alamo::audio
