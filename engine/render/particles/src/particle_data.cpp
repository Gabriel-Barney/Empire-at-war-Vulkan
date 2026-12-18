#include "alamo/render/particles/particle_data.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <exception>
#include <map>

#include "alamo/assets/model.hpp"
#include "alamo/core/ascii.hpp"
#include "alamo/core/file_provider.hpp"
#include "alamo/formats/alo.hpp"
#include "alamo/formats/particle.hpp"
#include "alamo/render/stream_trace.hpp"

namespace alamo::render::particles {

namespace {

Shape to_shape(const particle::SpawnShape& s) {
    Shape o;
    o.kind = static_cast<uint32_t>(s.kind);
    o.box_min[0] = s.box_min.x;
    o.box_min[1] = s.box_min.y;
    o.box_min[2] = s.box_min.z;
    o.box_max[0] = s.box_max.x;
    o.box_max[1] = s.box_max.y;
    o.box_max[2] = s.box_max.z;
    o.cube_half = s.cube_half_size;
    o.sphere_radius = s.sphere_radius;
    o.sphere_surface = s.sphere_surface;
    o.cylinder_radius = s.cylinder_radius;
    o.cylinder_surface = s.cylinder_surface;
    o.cylinder_height = s.cylinder_height;
    o.point[0] = s.point_value.x;
    o.point[1] = s.point_value.y;
    o.point[2] = s.point_value.z;
    return o;
}

float length3(const float* v) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }

void derive(EmitterDef& e) {
    if (e.use_bursts) {
        e.interval = e.burst_delay;
        e.per_event = e.particles_per_burst;
    } else {
        e.interval = e.particles_per_second > 0 ? 1.0f / static_cast<float>(e.particles_per_second) : 0.0f;
        e.per_event = 1;
    }
    e.base_pool = emitter_pool(e);
    // Reach: furthest a particle can get from its spawn point (shape + speed x life + accel x life^2 / 2), padded by
    // the largest particle size and 1.5 x tail (B.5 "Culling").
    const float l = std::max(e.lifetime, 0.0f);
    const float speed = e.velocity.extent() + std::fabs(e.outward_speed);
    float accel = length3(e.acceleration) + std::fabs(e.gravity) + std::fabs(e.outward_acceleration);
    if (e.weather) accel = 0.0f;
    float size = 0.0f;
    for (float v : e.tracks[kScale].v) size = std::max(size, std::fabs(v));
    size *= 1.0f + std::fabs(e.random_scale);  // #1375: the spawn scale 1 + r, |r| <= R
    e.reach = e.position.extent() + speed * l + 0.5f * accel * l * l + size + 1.5f * std::fabs(e.tail_size);
}

}  // namespace

// #1328 Track -> 32 samples at life fractions i / 32 (the table builder 0x16fc60 [H]): the header start value at 0 %, the
// keys (time in percent) in between, the end value at 100 % (so sample 31, at 96.875 %, is short of the end value, as
// in retail). Between two points the ease 0x170b20 [H]: mode 0 linear, 1 cosine ((1 - cos(pi f)) / 2), 2 step (the
// earlier point's value).
TrackTable resample_track(float start, float end, uint32_t interpolation, std::span<const TrackKeyPoint> keys, bool bytes) {
    struct P {
        float time, value;
    };
    std::vector<P> pts;
    pts.reserve(keys.size() + 2);
    pts.push_back({0.0f, start});
    // Key records are (value, time as a 0..1 life fraction); byte tracks store the value as a u32 0..255, which
    // alamo_formats returns as a float (SPEC 3.3, corrected after the survey of all 1,490 emitters).
    for (const TrackKeyPoint& k : keys) {
        const float value = bytes ? std::min(k.value, 255.0f) : k.value;
        pts.push_back({std::clamp(k.time, 0.0f, 1.0f) * 100.0f, value});
    }
    pts.push_back({100.0f, end});
    std::stable_sort(pts.begin(), pts.end(), [](const P& a, const P& b) { return a.time < b.time; });
    TrackTable out;
    out.interpolation = interpolation;
    const float scale = bytes ? 1.0f / 255.0f : 1.0f;
    for (uint32_t i = 0; i < kTrackSamples; ++i) {
        const float time = 100.0f * static_cast<float>(i) / static_cast<float>(kTrackSamples);
        size_t j = 0;
        while (j + 1 < pts.size() && pts[j + 1].time <= time) ++j;
        float v = pts[j].value;
        if (interpolation != 2 && j + 1 < pts.size()) {
            const float span = pts[j + 1].time - pts[j].time;
            float f = span > 0.0f ? (time - pts[j].time) / span : 0.0f;
            if (interpolation == 1) f = 0.5f * (1.0f - std::cos(3.14159265f * f));
            v = pts[j].value + (pts[j + 1].value - pts[j].value) * f;
        }
        out.v[i] = v * scale;
    }
    return out;
}


float Shape::extent() const {
    switch (kind) {
        case 1: {
            float m = 0;
            for (int i = 0; i < 3; ++i) m += std::max(box_min[i] * box_min[i], box_max[i] * box_max[i]);
            return std::sqrt(m);
        }
        case 2: return std::fabs(cube_half) * 1.7320508f;
        case 3: return std::fabs(sphere_radius);
        case 4:
        case 5: return std::sqrt(cylinder_radius * cylinder_radius + cylinder_height * cylinder_height);  // 0x1a59e0 [H]
        default: return std::sqrt(point[0] * point[0] + point[1] * point[1] + point[2] * point[2]);
    }
}

std::array<float, 3> shape_kind5_sample(float radius, float length, float fraction, bool surface, const float (&u)[4]) {
    const float angle = u[0] * 6.2831853f;
    float s = u[1] * fraction * 0.5f;
    if (u[2] < 0.5f) s = 1.0f - s;
    const float rmax = (2.0f * s - 1.0f) * (2.0f * s - 1.0f) * radius;
    const float r = surface ? rmax : u[3] * rmax;
    return {-r * std::sin(angle), r * std::cos(angle), s * length};
}

bool EmitterDef::sorted() const {
    return depth_sort && (blend_mode == 0 || blend_mode == 2 || blend_mode == 5 || blend_mode == 11);
}

std::string texture_base_name(std::string_view name) {
    const size_t p = name.find_last_of("\\/");
    return ascii_upper(p == std::string_view::npos ? name : name.substr(p + 1));
}

uint32_t emitter_pool(const EmitterDef& e) {
    const float life = e.weather ? 1.0f : std::max(e.lifetime, 0.0f);
    double rate = 0.0;
    if (e.use_bursts) {
        rate = e.burst_delay > 0.0f ? static_cast<double>(e.particles_per_burst) / static_cast<double>(e.burst_delay)
                                    : static_cast<double>(e.particles_per_burst);
    } else {
        rate = static_cast<double>(e.particles_per_second);
    }
    const double interval = e.use_bursts ? static_cast<double>(e.burst_delay) : (rate > 0.0 ? 1.0 / rate : 1e30);
    double pool = 0.0;
    if (interval <= static_cast<double>(life)) {
        pool = std::ceil(rate * static_cast<double>(life));
        // A burst always fits one whole event (burst delay 0 = one burst per update).
        if (e.use_bursts) pool = std::max(pool, static_cast<double>(e.particles_per_burst));
    } else {
        pool = e.use_bursts ? static_cast<double>(e.particles_per_burst) : std::ceil(rate);
    }
    pool = std::clamp(pool, 0.0, static_cast<double>(kPoolCap));
    return static_cast<uint32_t>(pool);
}

void finalize_system(SystemDef& s) {
    for (size_t i = 0; i < s.emitters.size(); ++i) {
        EmitterDef& e = s.emitters[i];
        e.index = static_cast<uint32_t>(i);
        e.parent = -1;
        e.parent_on_death = false;
        e.life.kind = 1;
        e.life.box_min[0] = e.lifetime * (1.0f - e.random_lifetime);
        e.life.box_max[0] = e.lifetime;
        derive(e);
    }
    // Links: a child's pool is multiplied by its parent's pool (B.2, 0x163da0); a child has one parent (the first link
    // in file order, during-life before on-death). Links outside the system or to the emitter itself are ignored.
    const auto n_em = static_cast<int32_t>(s.emitters.size());
    for (int32_t i = 0; i < n_em; ++i) {
        const EmitterDef& p = s.emitters[static_cast<size_t>(i)];
        for (int pass = 0; pass < 2; ++pass) {
            const int32_t c = pass == 0 ? p.spawn_during_life : p.spawn_on_death;
            if (c < 0 || c >= n_em || c == i) continue;
            EmitterDef& ch = s.emitters[static_cast<size_t>(c)];
            if (ch.parent >= 0) continue;
            ch.parent = i;
            ch.parent_on_death = pass == 1;
        }
    }
    for (EmitterDef& e : s.emitters) e.pool = e.base_pool;
    // Chains resolve in at most n rounds.
    for (int32_t round = 0; round < n_em; ++round)
        for (EmitterDef& e : s.emitters) {
            if (e.parent < 0) continue;
            const uint64_t pp = s.emitters[static_cast<size_t>(e.parent)].pool;
            e.pool = static_cast<uint32_t>(std::min<uint64_t>(static_cast<uint64_t>(e.base_pool) * std::max<uint64_t>(pp, 1), kPoolCap));
        }
}

bool is_particle_file(std::span<const uint8_t> b) {
    return b.size() >= 8 && b[0] == 0x00 && b[1] == 0x09 && b[2] == 0x00 && b[3] == 0x00;
}

bool load_system(std::span<const uint8_t> bytes, std::string_view name, SystemDef& out, std::string* error) {
    if (!is_particle_file(bytes)) {
        if (error) *error = "not a particle system (first chunk is not 0x900)";
        return false;
    }
    try {
        const alo::AloFile f = alo::parse(bytes);
        if (f.kind != alo::AloFile::Kind::ParticleSystem) {
            if (error) *error = "not a particle system";
            return false;
        }
        const particle::ParticleSystem& ps = f.particles;
        SystemDef s;
        const size_t slash = name.find_last_of("\\/");  // the directory is cut here, not in system_key
        s.name = system_key(slash == std::string_view::npos ? name : name.substr(slash + 1));
        s.leave_particles = ps.leave_particles != 0;
        s.emitters.reserve(ps.emitters.size());
        for (size_t i = 0; i < ps.emitters.size(); ++i) {
            const particle::Emitter& pe = ps.emitters[i];
            const particle::EmitterDesc& d = pe.desc;
            EmitterDef e;
            e.name = pe.name;
            e.color_texture = pe.color_texture.empty() ? std::string() : texture_base_name(pe.color_texture);
            e.bump_texture = pe.bump_texture.empty() ? std::string() : texture_base_name(pe.bump_texture);
            e.blend_mode = d.blend_mode;
            e.geometry = d.geometry;
            e.ground_aligned = d.alternate_vertex_layout;  // #1328 0x2E
            e.texture_cells = std::max<uint32_t>(d.texture_cells, 1u);
            e.depth_sort = d.depth_sort;
            e.heat = d.is_heat_particle;
            e.has_tail = d.has_tail;
            e.tail_size = d.tail_size;
            e.enabled = true;  // the loader forces 0x15 to 1 (SPEC 3.1)
            e.use_bursts = d.use_bursts;
            e.particles_per_second = d.particles_per_second;
            e.burst_delay = d.burst_delay;
            e.particles_per_burst = d.particles_per_burst;
            e.burst_count = d.burst_count;
            e.initial_delay = d.initial_delay;
            e.stop_time = d.stop_time;
            e.skip_time = d.skip_time;
            e.spawn_source = d.spawn_source;
            e.mesh_normal_offset = d.mesh_normal_offset;
            e.lifetime = d.lifetime;
            e.random_lifetime = d.random_lifetime;
            e.object_space = d.object_space;
            e.acceleration[0] = d.acceleration.x;
            e.acceleration[1] = d.acceleration.y;
            e.acceleration[2] = d.acceleration.z;
            e.object_space_acceleration = d.object_space_acceleration;
            e.gravity = d.gravity;
            e.outward_speed = d.outward_speed;
            e.outward_acceleration = d.outward_acceleration;
            e.inherit_velocity = d.inherit_velocity;
            e.inherit_velocity_factor = d.inherit_velocity_factor;
            e.affected_by_wind = d.affected_by_wind;
            e.affected_by_wind_disturbance = d.affected_by_wind_disturbance;
            e.ground_behavior = d.ground_behavior;
            e.bounciness = d.bounciness;
            e.random_color[0] = d.random_color.x;
            e.random_color[1] = d.random_color.y;
            e.random_color[2] = d.random_color.z;
            e.random_color[3] = d.random_color.w;
            e.random_color_uniform = d.random_color_uniform;
            e.random_scale = d.random_scale;
            e.random_rotation_speed = std::clamp(d.random_rotation_speed, 0.0f, 1.0f);
            e.random_rotation_direction = d.random_rotation_direction;
            e.rotation_fixed_at_spawn = d.rotation_fixed_at_spawn;
            e.weather = d.is_weather_particle;
            e.weather_cube_size = d.weather_cube_size;
            e.weather_fade_start = d.weather_fade_start;
            e.weather_fade_length = d.weather_fade_length;
            e.weather_camera_distance = d.weather_camera_distance;
            if (pe.velocity_shape()) e.velocity = to_shape(*pe.velocity_shape());
            if (pe.position_shape()) e.position = to_shape(*pe.position_shape());
            // e.index and the lifetime shape (SPEC 3.2) are derived by finalize_system.
            // Weather cube: the position shape is a cube of half the edge (SPEC 3.1 0x3E).
            if (e.weather) {
                e.position.kind = 2;
                e.position.cube_half = 0.5f * e.weather_cube_size;
            }
            for (uint32_t t = 0; t < kTrackCount; ++t) {
                if (t < pe.tracks.size()) {
                    const particle::Track& pt = pe.tracks[t];
                    std::vector<TrackKeyPoint> keys;
                    keys.reserve(pt.keys.size());
                    for (const particle::TrackKey& k : pt.keys) keys.push_back({k.time, k.value});
                    e.tracks[t] = resample_track(pt.start, pt.end, pt.interpolation, keys, t <= kAlpha);
                }
                else e.tracks[t].v.fill(t <= kAlpha || t == kScale ? 1.0f : 0.0f);
            }
            e.spawn_on_death = pe.spawn_on_death == 0xFFFFFFFFu ? -1 : static_cast<int32_t>(pe.spawn_on_death);
            e.spawn_during_life = pe.spawn_during_life == 0xFFFFFFFFu ? -1 : static_cast<int32_t>(pe.spawn_during_life);
            s.emitters.push_back(std::move(e));
        }
        finalize_system(s);
        out = std::move(s);
        return true;
    } catch (const std::exception& ex) {
        if (error) *error = ex.what();
        return false;
    }
}

ProxyName parse_proxy_name(std::string_view name) {
    ProxyName p;
    const std::string u = ascii_upper(name);
    auto index_after = [&](const char* tag, size_t& at) {
        at = u.find(tag);
        if (at == std::string::npos) return -1;
        size_t i = at + 4;
        int v = 0;
        bool any = false;
        while (i < u.size() && std::isdigit(static_cast<unsigned char>(u[i])) && v < 100000) {
            v = v * 10 + (u[i] - '0');
            ++i;
            any = true;
        }
        return any ? v : -1;
    };
    size_t at_alt = std::string::npos, at_lod = std::string::npos;
    p.alt = index_after("_ALT", at_alt);
    p.lod = index_after("_LOD", at_lod);
    p.base = u.substr(0, std::min(at_alt, at_lod));
    return p;
}

std::string system_key(std::string_view name) {
    std::string key = ascii_upper(name);
    if (key.size() > 4 && key.compare(key.size() - 4, 4, ".ALO") == 0) key.resize(key.size() - 4);
    return key;
}

struct ParticleLibrary::AsyncState {
    jobs::JobSystem* js = nullptr;
    jobs::JobCounter inflight;
    std::map<std::string, uint64_t, std::less<>> loading;  // key -> latest queued generation (ParticleLibrary::mutex_)
};

ParticleLibrary::ParticleLibrary(const FileProvider* files) : files_(files) {}

ParticleLibrary::~ParticleLibrary() {
    retire_generation();
    if (async_ && async_->js && !async_->inflight.done()) StreamTrace::wait(StreamKind::Particle, *async_->js, async_->inflight);
    if (async_) StreamTrace::retire(StreamKind::Particle, async_->inflight);
}

uint64_t ParticleLibrary::retire_generation() {
    std::lock_guard<std::mutex> l(mutex_);
    return generation_.fetch_add(1, std::memory_order_acq_rel) + 1;
}

void ParticleLibrary::set_job_system(jobs::JobSystem* js) {
    if (async_ && async_->js && !async_->inflight.done()) StreamTrace::wait(StreamKind::Particle, *async_->js, async_->inflight);
    if (!js) {
        if (async_) async_->js = nullptr;
        return;
    }
    if (!async_) async_ = std::make_unique<AsyncState>();
    async_->js = js;
}

namespace {
// Stack-backed system_key helper to avoid heap allocations on every cache hit.
std::string_view system_key_sv(std::string_view name, char (&buf)[256], std::string& fallback) {
    if (name.size() <= sizeof(buf)) {
        for (size_t i = 0; i < name.size(); ++i) {
            const unsigned char c = static_cast<unsigned char>(name[i]);
            buf[i] = (c >= 'a' && c <= 'z') ? static_cast<char>(c - 'a' + 'A') : static_cast<char>(c);
        }
        size_t n = name.size();
        if (n > 4 && buf[n - 4] == '.' && buf[n - 3] == 'A' && buf[n - 2] == 'L' && buf[n - 1] == 'O') n -= 4;
        return std::string_view(buf, n);
    }
    fallback = system_key(name);
    return fallback;
}
}  // namespace

SystemPtr ParticleLibrary::load_and_cache(const std::string& key, uint64_t job_gen) {
    auto reject_stale = [&]() -> SystemPtr {
        stale_completions_rejected_.fetch_add(1, std::memory_order_relaxed);
        std::lock_guard<std::mutex> l(mutex_);
        if (async_) {
            auto lit = async_->loading.find(key);
            if (lit != async_->loading.end() && lit->second == job_gen) async_->loading.erase(lit);
        }
        return nullptr;
    };
    if (generation_.load(std::memory_order_acquire) != job_gen) return reject_stale();
    SystemPtr result;
    int outcome = 0;  // 0 missing, 1 loaded, 2 not particle, 3 malformed
    std::vector<uint8_t> bytes;
    if (files_ && !key.empty() && files_->read(assets::model_path(key), bytes)) {
        if (generation_.load(std::memory_order_acquire) != job_gen) return reject_stale();
        if (!is_particle_file(bytes)) {
            outcome = 2;
        } else {
            auto s = std::make_shared<SystemDef>();
            if (load_system(bytes, key, *s)) {
                result = std::move(s);
                outcome = 1;
            } else {
                outcome = 3;
            }
        }
    }
    std::lock_guard<std::mutex> l(mutex_);
    if (async_) {
        auto lit = async_->loading.find(key);
        if (lit != async_->loading.end() && lit->second == job_gen) async_->loading.erase(lit);
    }
    if (generation_.load(std::memory_order_acquire) != job_gen) {
        stale_completions_rejected_.fetch_add(1, std::memory_order_relaxed);
        return nullptr;
    }
    auto [it, inserted] = cache_.try_emplace(key, result);
    if (inserted) {
        if (outcome == 0) ++stats_.missing;
        else if (outcome == 1) ++stats_.loaded;
        else if (outcome == 2) ++stats_.not_particle;
        else ++stats_.malformed;
    }
    return it->second;
}

SystemPtr ParticleLibrary::get(std::string_view name) {
    char buf[256];
    std::string fallback;
    const std::string_view key_sv = system_key_sv(name, buf, fallback);
    uint64_t job_gen = 0;
    {
        std::lock_guard<std::mutex> l(mutex_);
        const auto it = cache_.find(key_sv);
        if (it != cache_.end()) return it->second;
        job_gen = generation_.load(std::memory_order_acquire);
    }
    return load_and_cache(std::string(key_sv), job_gen);
}

SystemPtr ParticleLibrary::get_async(std::string_view name, bool& pending) {
    pending = false;
    char buf[256];
    std::string fallback;
    const std::string_view key_sv = system_key_sv(name, buf, fallback);
    jobs::JobSystem* js = nullptr;
    bool need_spawn = false;
    uint64_t job_gen = 0;
    {
        std::lock_guard<std::mutex> l(mutex_);
        const auto it = cache_.find(key_sv);
        if (it != cache_.end()) return it->second;
        job_gen = generation_.load(std::memory_order_acquire);
        js = async_ ? async_->js : nullptr;
        if (js && !js->serial() && files_ && !key_sv.empty()) {
            pending = true;
            auto lit = async_->loading.find(key_sv);
            if (lit == async_->loading.end()) {
                async_->loading.emplace(key_sv, job_gen);
                need_spawn = true;
            } else if (lit->second != job_gen) {
                lit->second = job_gen;
                need_spawn = true;
            }
        }
    }
    if (!pending) {
        if (files_ && !key_sv.empty()) StreamTrace::synchronous(StreamKind::Particle);
        return load_and_cache(std::string(key_sv), job_gen);
    }
    if (need_spawn) {
        std::string key(key_sv);
        StreamTrace::queue(StreamKind::Particle, *js,
            async_->inflight,
            [this, key = std::move(key), job_gen]() { return load_and_cache(key, job_gen) != nullptr; });
    }
    return nullptr;
}

void ParticleLibrary::add(SystemPtr system) {
    if (!system) return;
    std::lock_guard<std::mutex> l(mutex_);
    cache_[ascii_upper(system->name)] = std::move(system);
}

ParticleLibrary::Stats ParticleLibrary::stats() const {
    std::lock_guard<std::mutex> l(mutex_);
    return stats_;
}

}  // namespace alamo::render::particles
