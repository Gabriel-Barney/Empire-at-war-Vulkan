#pragma once

#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "alamo/game/battle_transition.hpp"
#include "alamo/game/story_camera.hpp"
#include "alamo/game/story_playback.hpp"
#include "alamo/game/story_present.hpp"
#include "alamo/game/story_ui.hpp"
#ifdef ALAMO_SIM_HAVE_STORY
#include "alamo/lua/presentation.hpp"
#endif

namespace alamo::game {

// Synchronous. A pose read after a snap must see the new zoom in the same Lua event.
struct StoryCameraPort {
    std::function<ScriptPose()> pose;
    std::function<tactical::Vec3()> look;
    std::function<float()> yaw;
    std::function<void()> release;
    std::function<void(tactical::Vec3)> center;
    std::function<void(float)> turn;
    std::function<void(std::optional<float> fraction, bool snap)> zoom;  // null snaps to the exact maximum
};

class StoryOverlay {
public:
    using Screen = StoryPlayback::Screen;
    struct Mode {
        double now;
        bool modal;
        Screen screen;
        uint64_t battle;
        const void* session;
    };
    struct Lightning {
        std::string name;
        tactical::Vec3 start, end;
        uint32_t from, to;
    };
    struct Scene {
        bool tactical = false;
        bool galactic = false;
        bool battle = false;
        uint32_t frame = 0;
        double seconds = 0;
        StoryCameraPort camera;
        ScriptCamera::Resolver resolve;
        std::function<void(bool)> fog_hidden;
        std::function<void(std::span<const Lightning>, bool, bool)> effects;
        std::function<void(const Scene&)> commands;
    };
    struct Link {
        uint32_t frame = 0;
        bool locked = false;
    };
    struct Frame {
        std::function<void()> simulation, presentation, rewards;
        std::function<std::optional<Link>()> linked;
        std::function<Scene()> scene;
        std::function<void()> movies, notifications;
    };
#ifdef ALAMO_SIM_HAVE_STORY
    struct Events {
        using Handler = std::function<void(const lua::PresentationEvent&)>;
        Handler cinematic, movie, message;
        std::function<void()> stop_movies, retry;
        const lua::PresentationLog* log = nullptr;
    };

    void dispatch(StoryPlayback& playback, const lua::PresentationEvent& event, const Scene& scene, const Events& host);
#endif
    void step(Mode mode, StoryPlayback& playback, StoryPresenter& presenter, BattleTransition& transition, const Frame& host);
    void write(ByteWriter& w, double now) const;
    void load(std::optional<std::vector<uint8_t>> bytes, Screen screen);
    void cancel_load() { pending_.reset(); }
    float alpha(double now) const { return fade_.alpha(now); }
    float bars() const { return box_.level(clock_.now()); }
    bool lua_mode() const { return lua_mode_; }
    bool hides_hud() const { return cam_.active() || box_.hud_hidden() || lua_mode_; }
    const ScriptCamera& camera() const { return cam_; }
    LinkedBattleOverlay& linked() { return linked_; }
    const LinkedBattleOverlay& linked() const { return linked_; }
    void reward_position(const Scene& scene, tactical::Vec3 target, bool scroll);

private:
    void begin(Mode mode, StoryPlayback& playback, StoryPresenter& presenter, BattleTransition& transition);
    void restore(const std::vector<uint8_t>& bytes);
#ifdef ALAMO_SIM_HAVE_STORY
    void script(const lua::PresentationEvent& e, const Scene& scene, const lua::PresentationLog* log);
#endif
    void update(const Scene& scene);

    double now_ = 0.0;
    ScreenFade fade_;
    ScreenLetterbox box_;
    ScriptCamera cam_;
    bool lua_mode_ = false;
    struct ScriptMoves {
        bool scroll = false, follow_on_arrival = false, following = false, rotate = false;
        tactical::Vec3 target;
        int32_t follow_object = -1;
        float yaw0 = 0.0f, dyaw = 0.0f;
        double t0 = 0.0, duration = 0.0;
    } moves_;
    OverlayClock clock_;
    RewardScroll reward_scroll_;
    std::optional<std::vector<uint8_t>> pending_;
    Screen restore_screen_ = Screen::Galactic;
    std::vector<Lightning> lightning_;
    bool fog_master_ = true, fog_distance_ = true;
    LinkedBattleOverlay linked_;
};

}  // namespace alamo::game
