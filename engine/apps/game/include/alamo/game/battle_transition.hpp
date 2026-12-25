#pragma once

#include "alamo/game/hud_feeds.hpp"
#include "alamo/game/story_ui.hpp"

#include <optional>

namespace alamo::game {

// Presentation only. The sim may push a battle before or after the load dialog opens.
class BattleTransition {
public:
    struct View {
        virtual ~View() = default;
        virtual bool open_battle_load(PlanetIndex planet, bool space, bool mission) = 0;
        virtual void start_battle_view() = 0;
        virtual bool reveal_battle() = 0;
        virtual void stop_battle_view() = 0;
    };
    struct Dolly {
        virtual ~Dolly() = default;
        virtual bool start_battle_dolly(PlanetIndex planet) = 0;
        virtual bool dolly_done() = 0;
        virtual void end_battle_dolly() = 0;
    };

    enum class Choice { None, Linked, AutoResolve, Fight };
    enum class Mode { Demo, Campaign, Skirmish };
    struct Start {
        bool story_map = false;
        std::string_view map{};
        bool from_save = false, autosave = false;
        bool linked = false, presentation_a = false, presentation_b = false;
    };
    enum class End { Demo, Skip, Campaign, Skirmish };
    struct BattlePrompt {
        PlanetIndex planet = kInvalidPlanet;
        bool land = false;
        bool story_pending = false;   // §1.4 single-button shell (story lock): no Auto-Resolve
        double vote_deadline = 0.0;   // #472: "overwhelming odds" answers by itself at this time (now_s_; 0 = never)
        bool vote_auto = true;        // that answer
        bool linked = false;          // a LINK_TACTICAL record's P13 banner (Begin = GameSession::begin_linked)
        std::u32string title;         // "<planet>: SPACE / PLANETARY BATTLE IMMINENT!" (log; the ui composes its own)
        std::u32string planet_name;
        BattleForceSummary left, right;  // graph_left = the local player's force, graph_right = the enemy's
    } prompt;
    struct AutoUnit {
        int32_t owner;
        objects::TypeIndex type;
        objects::ObjectHandle h;
        uint32_t id = 0;
    };
    std::vector<AutoUnit> auto_units;  // the auto-resolve's forces when it started (losses = the ones gone after)
    std::u32string place;
    size_t log_seen = 0;
    bool skirmish_ended = false;

    bool choosing() const { return choosing_; }
    void open_prompt() { choosing_ = true; }
    void dismiss_linked() { if (prompt.linked) choosing_ = false; }
    bool vote_due(double now) const;
    Choice answer(bool automatic);
    void auto_started(PlanetIndex planet);
    bool auto_result(PlanetIndex planet, bool involved);
    void fight(Dolly& camera, View& view, PlanetIndex planet, bool space);
    void step(Dolly& camera, View& view);
    bool zooming() const { return dolly_.has_value(); }

    void load_opened(uint64_t tick);
    bool intro() const { return remaining_ > 0; }
    bool stale(uint64_t tick) const { return tick > opened_ + 30; }
    uint32_t present(bool textures_pending);  // returns frame count on the last intro frame
    bool begin(View& view, PlanetIndex planet, bool space, const Start& start, bool already_open);
    bool load_begin(View& view);
    bool pending() const { return pending_; }
    void start_pending(View& view);
    void cancel(Dolly& camera);
    End finish(View& view, Mode mode, bool skip);
    void summary(bool opened, bool automatic);
    bool end_open() const { return end_.has_value(); }
    bool continue_game();  // true when the galactic music should resume
    BattleStartOverlay story_start(const Start& start, uint64_t battle);
    std::optional<BattleStartOverlay> take_story(uint64_t battle, bool visible);

private:
    bool choosing_ = false;
    std::optional<PlanetIndex> auto_planet_;
    struct Destination { PlanetIndex planet; bool space; };
    std::optional<Destination> dolly_;
    uint64_t opened_ = 0, story_battle_ = 0;
    uint32_t shown_ = 0, remaining_ = 0;
    bool pending_ = false;
    std::optional<Choice> end_;
    std::optional<BattleStartOverlay> story_;
};

}  // namespace alamo::game
