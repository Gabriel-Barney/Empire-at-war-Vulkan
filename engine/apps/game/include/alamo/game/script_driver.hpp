#pragma once
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "alamo/ui/input.hpp"

namespace alamo::game {

// Shared with PNG readback, benchmark captures and the screenshot hotkey.
struct ScriptControl {
    std::vector<std::string> notes;  // printed at the end of the run
    bool smoke_ok = true;            // false: the run reports failure at its end
    bool failed = false;             // the script cannot go on: the run stops
    std::string shot_path;           // set: the next rendered frame is read back into this PNG
    bool shot_done = false;
    bool hold_sim = false;      // presentation-only pause (screenshots settle; never changes what the sim computes)
    bool hold_release = false;  // hold_sim ends before the NEXT script step runs (that step keeps its frame's ticks)
    bool script_hold = false;   // the same for a whole stretch of script steps (step_shot leaves it alone)
};

// A script supplies its own host for commands. The frame runner only needs story_open and close_story.
template<class Host>
class ScriptDriver {
public:
    struct Step {
        std::string name;
        std::function<bool(Host&, ui::InputFrame&)> run;
        uint32_t timeout_frames = 3600;
    };
    enum class Result { Waiting, Completed, Timeout };
    ScriptControl control;

    void start(std::vector<Step> steps) {
        if (!steps_.empty()) control = {};  // retain startup diagnostics on the first run
        steps_ = std::move(steps);
        index_ = 0;
        step_frames_ = story_frames_ = 0;
        control.failed = false;
    }
    bool empty() const { return steps_.empty(); }
    bool done() const { return index_ == steps_.size(); }
    size_t index() const { return index_; }
    size_t size() const { return steps_.size(); }
    uint32_t step_frames() const { return step_frames_; }
    const std::string& name() const { return steps_[index_].name; }

    // Called once per scripted frame while a step is pending. A completed step keeps this frame's ticks.
    Result step(Host& host, ui::InputFrame& input) {
        if (control.hold_release) control.hold_sim = control.hold_release = false;
        Step& current = steps_[index_];
        // Outside story steps, close an incidental story dialog after 30 frames.
        if (host.story_open() && current.name.find("story") == std::string::npos) {
            if (++story_frames_ > 30) {
                host.close_story();
                std::printf("script: story dialog closed\n");
            }
        } else {
            story_frames_ = 0;
        }
        if (current.run(host, input)) {
            ++index_;
            step_frames_ = 0;
            return Result::Completed;
        }
        if (++step_frames_ <= current.timeout_frames) return Result::Waiting;
        control.failed = true;
        return Result::Timeout;
    }

private:
    std::vector<Step> steps_;
    size_t index_ = 0;
    uint32_t step_frames_ = 0, story_frames_ = 0;
};

template<class Host>
typename ScriptDriver<Host>::Step story_summary_step() {
    return {"story summary", [frame = 0](Host& host, ui::InputFrame&) mutable {
                if (++frame == 2) host.open_story_summary();
                return frame > 3;
            }, 100};
}

}  // namespace alamo::game
