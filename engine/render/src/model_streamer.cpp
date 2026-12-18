#include "alamo/render/renderer.hpp"
#include <chrono>
#include "alamo/render/stream_trace.hpp"
#include "render_internal.hpp"
#include "renderer_shared.hpp"

namespace alamo::render {
using namespace detail;

ModelStreamer::ModelStreamer(Renderer& r, assets::AssetCache& cache, jobs::JobSystem& js)
    : renderer_(r), cache_(cache), js_(js), counter_(std::make_unique<jobs::JobCounter>()) {}

ModelStreamer::~ModelStreamer() { wait_jobs(); }

uint32_t ModelStreamer::request(std::string name) {
    // Menu maps recreate their local lookups on every rotation. Keep GPU
    // uploads keyed like AssetCache so repeated scenes reuse the same models.
    const uint32_t handle = static_cast<uint32_t>(entries_.size());
    const auto [it, inserted] = handles_.try_emplace(assets::model_path(name), handle);
    if (!inserted) {
        Entry& prior = *entries_[it->second];
        const State s = state(it->second);
        if (s == State::Ready) renderer_core(renderer_).retry_texture_slots(prior.model);
        // AssetCache retains missing files. GPU upload failures can be transient,
        // so let the next request retry without invalidating the old handle.
        if (s != State::Failed || !prior.model.asset) return it->second;
        renderer_.destroy_model(prior.model);  // retire partial uploads, keep the failed handle and its error
        it->second = handle;
    }

    entries_.push_back(std::make_unique<Entry>());
    Entry* e = entries_.back().get();
    e->name = std::move(name);
    StreamTrace::model(e, "request");
    auto load = [this, e] {
        const auto t0 = std::chrono::steady_clock::now();
        std::shared_ptr<const assets::ModelAsset> m = cache_.model(e->name);
        if (!m) {
            e->error = "model load failed";
            for (const auto& f : cache_.failures())
                if (f.kind == "model") e->error = f.key + ": " + f.reason;
            e->state.store(static_cast<int>(State::Failed));
        } else {
            e->state.store(static_cast<int>(State::Uploading));
            std::string err;
            const bool ok = renderer_.upload_model(
                m, [this](std::string_view n, assets::TextureRole role) { return cache_.texture(n, role); }, e->model,
                &js_, &err);
            if (!ok) {
                e->error = err;
                e->state.store(static_cast<int>(State::Failed));
            }
        }
        e->cpu_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (e->state.load() == static_cast<int>(State::Failed)) StreamTrace::model(e, "failed");
        e->finished.store(true, std::memory_order_release);
    };
    if (js_.serial()) {
        StreamTrace::synchronous(StreamKind::Model);
        load();
    } else StreamTrace::queue(StreamKind::Model, js_, *counter_, std::move(load));
    return handle;
}

void ModelStreamer::update() {
    for (auto& e : entries_) {
        if (!e->job_done) e->job_done = e->finished.load(std::memory_order_acquire);
        if (!e->job_done || e->state.load() != static_cast<int>(State::Uploading)) continue;
        if (!e->pipelines_requested) {
            renderer_.prepare_pipelines(e->model);  // start compiling before the buffers land
            e->pipelines_requested = true;
        }
        if (renderer_.make_resident(e->model)) {
            e->state.store(static_cast<int>(State::Ready));
            StreamTrace::model(e.get(), "ready");
        }
    }
}

ModelStreamer::State ModelStreamer::state(uint32_t h) const {
    if (h >= entries_.size()) return State::Failed;
    return static_cast<State>(entries_[h]->state.load());
}

GpuModel* ModelStreamer::model(uint32_t h) {
    if (h >= entries_.size() || !entries_[h]->finished.load(std::memory_order_acquire)) return nullptr;
    return &entries_[h]->model;
}

const std::string& ModelStreamer::error(uint32_t h) const {
    static const std::string kNone;
    return h < entries_.size() ? entries_[h]->error : kNone;
}

double ModelStreamer::cpu_ms(uint32_t h) const { return h < entries_.size() ? entries_[h]->cpu_ms : 0.0; }

void ModelStreamer::wait_jobs() {
    if (counter_) StreamTrace::wait(StreamKind::Model, js_, *counter_);
}

void ModelStreamer::finish_pending() {
    bool pending = false;
    for (const auto& e : entries_) pending = pending || e->state.load() < static_cast<int>(State::Ready);
    if (!pending) return;
    wait_jobs();
    for (auto& e : entries_)
        if (e->state.load() == static_cast<int>(State::Uploading) && !renderer_.finish_uploads(e->model)) {
            e->error = "upload failed";
            StreamTrace::model(e.get(), "failed");
            e->state.store(static_cast<int>(State::Failed));
        }
    update();
}

void ModelStreamer::destroy_all() {
    wait_jobs();
    for (auto& e : entries_) {
        StreamTrace::model(e.get(), "retire");
        renderer_.destroy_model(e->model);
    }
    entries_.clear();
    handles_.clear();
}

}  // namespace alamo::render
