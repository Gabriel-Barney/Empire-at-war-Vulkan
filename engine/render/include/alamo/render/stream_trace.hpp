// Opt-in benchmark observation of cold asset requests. The game installs the sink before
// creating workers and reads it only after all renderer and worker destructors have joined.
#pragma once
#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>
#include <type_traits>
#include <utility>

#include "alamo/jobs/job_system.hpp"

namespace alamo::render {

enum class StreamKind { Model, Particle, Shader, Pipeline, Animation, Texture, Warmup, Count };

class StreamTrace {
    using Clock = std::chrono::steady_clock;
    struct Counts {
        std::atomic<unsigned> queued{}, completed{}, synchronous{}, worker{};
    };
    static inline StreamTrace* active_ = nullptr;
    Counts counts_[static_cast<unsigned>(StreamKind::Count)];
    static constexpr const char* names_[] = {"model", "particle", "shader", "pipeline", "animation", "texture", "warmup"};
    bool details_ = false;

public:
    void start(bool details) {
        details_ = details;
        active_ = this;
    }
    void finish() {
        if (active_ != this) return;
        active_ = nullptr;
        for (unsigned i = 0; i < static_cast<unsigned>(StreamKind::Count); ++i) {
            const auto& c = counts_[i];
            std::printf("stream %s queued %u complete %u synchronous %u worker %u\n", names_[i],
                        c.queued.load(), c.completed.load(), c.synchronous.load(), c.worker.load());
        }
    }

    static void model(const void* entry, const char* state) {
        if (active_ && active_->details_)
            std::printf("stream_model %p %s at_us %lld\n", entry, state,
                        std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count());
    }

    static void synchronous(StreamKind kind) {
        if (active_) ++active_->counts_[static_cast<unsigned>(kind)].synchronous;
    }

    static void retire(StreamKind kind, const jobs::JobCounter& counter) {
        if (active_ && active_->details_)
            std::printf("stream_retire %s %p\n", names_[static_cast<unsigned>(kind)], static_cast<const void*>(&counter));
    }

    template<class F>
    static void queue(StreamKind kind, jobs::JobSystem& js, jobs::JobCounter& counter, F work) {
        StreamTrace* trace = active_;
        if (!trace) return js.spawn(counter, std::move(work), jobs::Priority::Background);
        const unsigned i = static_cast<unsigned>(kind);
        const unsigned id = ++trace->counts_[i].queued;
        const auto sent = trace->details_ ? Clock::now() : Clock::time_point{};
        js.spawn(counter, [trace, i, id, sent, &js, &counter, work = std::move(work)]() mutable {
            (void)counter;  // printed only for work that returns bool
            const auto begin = trace->details_ ? Clock::now() : Clock::time_point{};
            // Shader translation and particle lookup publish the result in the job itself.
            // Models have a separate renderer-side residency transition.
            if constexpr (std::is_same_v<std::invoke_result_t<F&>, bool>) {
                const bool ready = work();
                if (trace->details_)
                    std::printf("stream_result %s %u %s owner %p\n", names_[i], id, ready ? "ready" : "failed",
                                static_cast<void*>(&counter));
            } else work();
            auto& c = trace->counts_[i];
            ++c.completed;
            if (js.current_slot()) ++c.worker;
            if (trace->details_) {
                const auto end = Clock::now();
                std::printf("stream_complete %s %u background thread %zu slot %u delay_us %.2f work_us %.2f\n",
                            names_[i], id, std::hash<std::thread::id>{}(std::this_thread::get_id()), js.current_slot(),
                            std::chrono::duration<double, std::micro>(begin - sent).count(),
                            std::chrono::duration<double, std::micro>(end - begin).count());
            }
        }, jobs::Priority::Background);
    }

    static void wait(StreamKind kind, jobs::JobSystem& js, jobs::JobCounter& counter) {
        if (!active_ || !active_->details_) return js.wait(counter);
        const auto start = Clock::now();
        js.wait(counter);
        std::printf("stream_wait %s us %.2f\n", names_[static_cast<unsigned>(kind)],
                    std::chrono::duration<double, std::micro>(Clock::now() - start).count());
    }
};

}  // namespace alamo::render
