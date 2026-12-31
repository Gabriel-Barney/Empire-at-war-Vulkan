#pragma once

#include "alamo/game/command_admission.hpp"
#include "alamo/game/hud_feeds.hpp"
#include "alamo/game/story_ui.hpp"

#include <optional>
#include <span>

namespace alamo::game {

// Presentation only. The sim may push a battle before or after the load dialog opens.
class BattleTransition {
public:
    struct View {
        virtual ~View() = default;
        // `mission_map`: the map of a battle that takes the Mission load screen, "" for any other. A mission replaces a
        // load screen that is already open: the Fight answer opens one before the battle's own map is known.
        virtual bool open_battle_load(PlanetIndex planet, bool space, std::string_view mission_map) = 0;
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
        // A loaded battle; `autosave`: at its start (GameSession::battle_at_start), as [AutoSave] is.
        bool from_save = false, autosave = false;
        // #2286 (0x52d10): only [AutoSave] opens a load screen and waits for Begin. Any other battle save goes on at once.
        bool running() const { return from_save && !autosave; }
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
    std::u32string place;
    bool skirmish_ended = false;

    bool choosing() const { return choosing_; }
    // The published prompt against the banner: true when the App shall open a banner for it. A banner whose conflict is
    // gone closes. In dedicated play the panels trail the answer, so an answered conflict opens no second banner.
    bool prompt_due(const render::GalacticAdvisorPromptSnap& advisor);
    void open_prompt() { choosing_ = true; }
    void answer_sent(RequestId request);
    void on_ack(const AdmissionAck& ack);  // a refused answer opens the banner again
    // The conflict log entries published since the last call; the first call skips what a loaded save brought along.
    std::span<const galactic::ConflictLogEntry> new_results(const std::vector<galactic::ConflictLogEntry>& log);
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
    struct Conflict {
        bool linked = false, land = false;
        PlanetIndex planet = kInvalidPlanet;
        int32_t attacker = -1, defender = -1;
        size_t resolved = 0;  // the conflict log's size: every resolved conflict adds an entry
        bool operator==(const Conflict&) const = default;
    };
    bool choosing_ = false;
    Conflict offered_;
    std::optional<Conflict> answered_;
    RequestId answer_request_ = kNoRequestId;
    std::optional<size_t> log_seen_;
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
