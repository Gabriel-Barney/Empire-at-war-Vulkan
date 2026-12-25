#include "alamo/core/profile.hpp"
#include "alamo/render/renderer.hpp"
#include <cassert>
#include <chrono>
#include "alamo/render/stream_trace.hpp"
#include "render_internal.hpp"
#include "renderer_shared.hpp"

namespace alamo::render {
using namespace detail;

namespace {

class RendererBackend final : public ModelStreamer::Backend {
public:
    explicit RendererBackend(Renderer& r) : renderer_(r) {}
    bool upload_model(std::shared_ptr<const assets::ModelAsset> model, const TextureSource& textures, GpuModel& out,
                      jobs::JobSystem* js, std::string* error) override {
        return renderer_.upload_model(std::move(model), textures, out, js, error);
    }
    void prepare_pipelines(const GpuModel& m) override { renderer_.prepare_pipelines(m); }
    bool make_resident(GpuModel& m) override { return renderer_.make_resident(m); }
    bool finish_uploads(const GpuModel& m) override { return renderer_.finish_uploads(m); }
    void destroy_model(GpuModel& m) override { renderer_.destroy_model(m); }
    void retry_texture_slots(GpuModel& m) override { renderer_core(renderer_).retry_texture_slots(m); }

private:
    Renderer& renderer_;
};

bool has_gpu_resources(const GpuModel& m) {
    return m.uid != 0 || m.asset != nullptr || !m.submeshes.empty() || !m.textures.empty();
}

}  // namespace

ModelStreamer::ModelStreamer(Renderer& r, assets::AssetCache& cache, jobs::JobSystem& js)
    : owned_backend_(std::make_unique<RendererBackend>(r)),
      backend_(owned_backend_.get()),
      cache_(cache),
      js_(js),
      counter_(std::make_unique<jobs::JobCounter>()) {}

ModelStreamer::ModelStreamer(Backend& backend, assets::AssetCache& cache, jobs::JobSystem& js)
    : backend_(&backend), cache_(cache), js_(js), counter_(std::make_unique<jobs::JobCounter>()) {}

ModelStreamer::~ModelStreamer() {
    destroy_all();
}

ModelStreamer::Entry* ModelStreamer::find_entry(uint32_t handle) {
    assert(frame_thread_.on_owner() && "ModelStreamer: handles are looked up on the frame thread only");
    if (handle < handle_base_) return nullptr;
    const uint32_t idx = handle - handle_base_;
    if (idx >= entries_.size()) return nullptr;
    Entry* e = entries_[idx].get();
    return e->generation == generation_.load(std::memory_order_acquire) ? e : nullptr;
}

const ModelStreamer::Entry* ModelStreamer::find_entry(uint32_t handle) const {
    assert(frame_thread_.on_owner() && "ModelStreamer: handles are looked up on the frame thread only");
    if (handle < handle_base_) return nullptr;
    const uint32_t idx = handle - handle_base_;
    if (idx >= entries_.size()) return nullptr;
    const Entry* e = entries_[idx].get();
    return e->generation == generation_.load(std::memory_order_acquire) ? e : nullptr;
}

uint32_t ModelStreamer::request(std::string name) {
    assert(frame_thread_.on_owner() && "ModelStreamer::request: frame thread only");
    collect_retired();
    // Menu maps recreate their local lookups on every rotation. Keep GPU
    // uploads keyed like AssetCache so repeated scenes reuse the same models within a generation.
    const std::string key = assets::model_path(name);
    const uint32_t handle = handle_base_ + static_cast<uint32_t>(entries_.size());
    const auto [it, inserted] = handles_.try_emplace(key, handle);
    if (!inserted) {
        Entry* prior = find_entry(it->second);
        if (prior) {
            const State s = state(it->second);
            if (s == State::Ready) backend_->retry_texture_slots(prior->model);
            // AssetCache retains missing files. GPU upload failures can be transient,
            // so let the next request retry without invalidating the old handle. The job reports Failed before its last
            // use of the entry, so its model is this thread's to destroy only once the job finished (#2077).
            if (s != State::Failed || !prior->finished.load(std::memory_order_acquire) || !prior->model.asset)
                return it->second;
            backend_->destroy_model(prior->model);  // retire partial uploads, keep the failed handle and its error
        }
        it->second = handle;
    }

    auto e = std::make_shared<Entry>();
    e->name = std::move(name);
    e->key = key;
    e->generation = generation_.load(std::memory_order_acquire);
    entries_.push_back(e);
    StreamTrace::model(e.get(), "request");
    auto load = [this, e] {
        const profile::WorkloadScope streaming_scope(profile::Workload::Streaming);
        const auto t0 = std::chrono::steady_clock::now();
        auto stale = [this, &e] { return generation_.load(std::memory_order_acquire) != e->generation; };
        if (stale()) {
            e->discarded.store(true, std::memory_order_release);
            e->state.store(static_cast<int>(State::Failed), std::memory_order_release);
            StreamTrace::model(e.get(), "discarded");
            e->finished.store(true, std::memory_order_release);
            return;
        }
        std::shared_ptr<const assets::ModelAsset> m = cache_.model(e->name);
        if (stale()) {
            e->discarded.store(true, std::memory_order_release);
            e->state.store(static_cast<int>(State::Failed), std::memory_order_release);
            StreamTrace::model(e.get(), "discarded");
            e->finished.store(true, std::memory_order_release);
            return;
        }
        if (!m) {
            e->error = "model load failed";
            for (const auto& f : cache_.failures()) {
                if (f.kind != "model") continue;
                e->error = f.key + ": " + f.reason;
                if (f.key == e->key) break;
            }
            e->state.store(static_cast<int>(State::Failed), std::memory_order_release);
        } else {
            e->state.store(static_cast<int>(State::Uploading), std::memory_order_release);
            std::string err;
            const bool ok = backend_->upload_model(
                m, [this](std::string_view n, assets::TextureRole role) { return cache_.texture(n, role); }, e->model,
                &js_, &err);
            // Never destroy GPU resources on a worker thread: if the generation retired while uploading,
            // mark the entry discarded so the main thread rejects and retires it in collect_retired().
            if (stale()) {
                e->discarded.store(true, std::memory_order_release);
                e->state.store(static_cast<int>(State::Failed), std::memory_order_release);
                StreamTrace::model(e.get(), "discarded");
            } else if (!ok) {
                e->error = err;
                e->state.store(static_cast<int>(State::Failed), std::memory_order_release);
            }
        }
        e->cpu_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (!e->discarded.load(std::memory_order_acquire) &&
            e->state.load(std::memory_order_acquire) == static_cast<int>(State::Failed))
            StreamTrace::model(e.get(), "failed");
        e->finished.store(true, std::memory_order_release);
    };
    const bool zero_workers = js_.worker_count() == 0 && js_.background_worker_count() == 0;
    if (zero_workers) {
        StreamTrace::synchronous(StreamKind::Model);
        load();
    } else StreamTrace::queue(StreamKind::Model, js_, *counter_, std::move(load));
    return handle;
}

uint64_t ModelStreamer::retire_generation() {
    assert(frame_thread_.on_owner() && "ModelStreamer::retire_generation: frame thread only");
    const uint64_t next = generation_.fetch_add(1, std::memory_order_acq_rel) + 1;
    for (auto& e : entries_) {
        e->retired_in_flight = !e->finished.load(std::memory_order_acquire);
        retired_.push_back(std::move(e));
    }
    handle_base_ += static_cast<uint32_t>(entries_.size());
    entries_.clear();
    handles_.clear();
    collect_retired();
    return next;
}

uint32_t ModelStreamer::collect_retired() {
    assert(frame_thread_.on_owner() && "ModelStreamer::collect_retired: frame thread only");
    uint32_t collected = 0;
    std::deque<std::shared_ptr<Entry>> remaining;
    for (auto& e : retired_) {
        if (!e->finished.load(std::memory_order_acquire)) {
            remaining.push_back(std::move(e));
            continue;
        }
        if (e->retired_in_flight) ++stale_completions_rejected_;
        StreamTrace::model(e.get(), "retire");
        if (has_gpu_resources(e->model)) backend_->destroy_model(e->model);
        ++collected;
    }
    retired_ = std::move(remaining);
    return collected;
}

void ModelStreamer::update() {
    assert(frame_thread_.on_owner() && "ModelStreamer::update: frame thread only");
    collect_retired();
    const uint64_t cur_gen = generation_.load(std::memory_order_acquire);
    for (auto& e : entries_) {
        if (!e->job_done) e->job_done = e->finished.load(std::memory_order_acquire);
        if (!e->job_done) continue;
        if (e->generation != cur_gen || e->discarded.load(std::memory_order_acquire)) {
            if (has_gpu_resources(e->model)) backend_->destroy_model(e->model);
            continue;
        }
        if (e->state.load(std::memory_order_acquire) != static_cast<int>(State::Uploading)) continue;
        if (!e->pipelines_requested) {
            backend_->prepare_pipelines(e->model);  // start compiling before the buffers land
            e->pipelines_requested = true;
        }
        if (backend_->make_resident(e->model)) {
            e->state.store(static_cast<int>(State::Ready), std::memory_order_release);
            StreamTrace::model(e.get(), "ready");
        }
    }
}

ModelStreamer::State ModelStreamer::state(uint32_t h) const {
    const Entry* e = find_entry(h);
    if (!e || e->discarded.load(std::memory_order_acquire)) return State::Failed;
    return static_cast<State>(e->state.load(std::memory_order_acquire));
}

GpuModel* ModelStreamer::model(uint32_t h) {
    Entry* e = find_entry(h);
    if (!e || !e->finished.load(std::memory_order_acquire) || e->discarded.load(std::memory_order_acquire)) return nullptr;
    return &e->model;
}

const std::string& ModelStreamer::error(uint32_t h) const {
    static const std::string kNone;
    const Entry* e = find_entry(h);
    return (e && e->finished.load(std::memory_order_acquire)) ? e->error : kNone;
}

double ModelStreamer::cpu_ms(uint32_t h) const {
    const Entry* e = find_entry(h);
    return (e && e->finished.load(std::memory_order_acquire)) ? e->cpu_ms : 0.0;
}

void ModelStreamer::wait_jobs() {
    if (counter_) StreamTrace::wait(StreamKind::Model, js_, *counter_);
}

void ModelStreamer::finish_pending() {
    assert(frame_thread_.on_owner() && "ModelStreamer::finish_pending: frame thread only");
    bool pending = !retired_.empty();
    for (const auto& e : entries_)
        pending = pending || e->state.load(std::memory_order_acquire) < static_cast<int>(State::Ready);
    if (!pending) return;
    wait_jobs();
    collect_retired();
    const uint64_t cur_gen = generation_.load(std::memory_order_acquire);
    for (auto& e : entries_) {
        if (e->generation != cur_gen || e->discarded.load(std::memory_order_acquire)) continue;
        if (e->state.load(std::memory_order_acquire) == static_cast<int>(State::Uploading) &&
            !backend_->finish_uploads(e->model)) {
            e->error = "upload failed";
            StreamTrace::model(e.get(), "failed");
            e->state.store(static_cast<int>(State::Failed), std::memory_order_release);
        }
    }
    update();
}

void ModelStreamer::destroy_all() {
    assert(frame_thread_.on_owner() && "ModelStreamer::destroy_all: frame thread only");
    generation_.fetch_add(1, std::memory_order_acq_rel);
    for (auto& e : entries_) {
        e->retired_in_flight = !e->finished.load(std::memory_order_acquire);
        retired_.push_back(std::move(e));
    }
    handle_base_ += static_cast<uint32_t>(entries_.size());
    entries_.clear();
    handles_.clear();
    wait_jobs();
    collect_retired();
}

}  // namespace alamo::render
