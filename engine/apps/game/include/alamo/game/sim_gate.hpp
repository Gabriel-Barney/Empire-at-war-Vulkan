// #806 two rules of alamo_game's frame, out of App so a hosted test runs them:
//   sim_tick_plan    when the sim ticks this frame and on which schedule (App::step_sim). A hold means no tick at all
//                    this frame; the pause itself is a command-stream entry (GameSession::set_paused), which this
//                    gate only reads, so command timing does not depend on it.
//   route_retreat    what the local player's Retreat command (the HUD's b_retreat, the Retreat hotkey) does in a battle
//                    (App::route_commands): cancel a running retreat, refuse it with the faction's line, ask for
//                    confirmation (IDD_RETREAT_DIALOG), or go to the session as it is.
// Host-side presentation and command routing only: nothing here reads or writes sim state.
#pragma once
#include <cstdint>
#include <functional>
#include <optional>

namespace alamo::game {

// The first reason, in this order, that holds the sim this frame; None = it ticks.
enum class SimHold : uint8_t {
    None,
    NoSession,     // no game session
    ProbeHold,     // AppControl::hold_sim: a probe / script step's presentation-only hold
    ScriptHold,    // AppControl::script_hold: the same for a stretch of script steps
    Paused,        // the single-player pause (the pause menu and its dialogs)
    BattleEnd,     // the battle-end screen is open
    StorySummary,  // the story summary is open
    Movie,         // a Pause_Game_While_Playing movie plays (full screen or on the advisor slot; mcx4 t14)
    BattleZoom,    // #1250: the galactic camera's dolly into a fought battle (before its load screen)
    LoadIntro,     // the load screen's first frames (it reaches the screen before the push's blocking load)
    Screen,        // the menu without a drawable demo, the battle load screen, quitting
    AttractIdle,   // the attract demo's idle pause (rendering continues)
};
const char* sim_hold_name(SimHold h);

// How the frame's ticks run once nothing holds the sim.
enum class SimSchedule : uint8_t {
    Hold,       // no tick (see SimHold)
    FastRun,    // up to kFastRunTicks while the screen stays (the attract demo's galaxy until its battle is pushed,
                // a skirmish's hidden galaxy on the session load screen)
    Benchmark,  // the benchmark's own schedule (benchmark.hpp)
    Smoke,      // --smoke: a fixed count, ended early by a screen change (16 galactic, 4 otherwise)
    Realtime,   // GameSession::loop_iteration on the wall clock
};
inline constexpr int kFastRunTicks = 200;

// The App state the gate reads, one field per hold reason.
struct SimGateInput {
    enum class Screen : uint8_t { Menu, SessionLoad, Galactic, BattleLoad, Battle, Quit, Movie };
    Screen screen = Screen::Menu;
    bool session = false;
    bool probe_hold = false;
    bool script_hold = false;
    bool paused = false;
    bool battle_end_open = false;
    bool story_summary_open = false;
    bool movie_pauses_game = false;  // a playing movie (full screen or advisor) with Pause_Game_While_Playing
    bool battle_zoom = false;        // #1250 the battle dolly runs (the conflict waits for it)
    bool load_intro = false;         // load-screen frames still to show before the push
    bool demo_session = false;       // the attract demo's session
    bool attract_idle = false;
    bool demo_in_battle = false;  // the tactical mode can start even if the view failed to load
    bool battle_view_active = false;
    bool benchmark = false;
    bool smoke = false;
};

struct SimTickPlan {
    SimHold hold = SimHold::None;
    SimSchedule schedule = SimSchedule::Hold;
    int max_ticks = 0;  // FastRun / Smoke: the most ticks this frame; 0 otherwise
};
SimTickPlan sim_tick_plan(const SimGateInput& in);
// #2036: whether the dedicated campaign owner may tick this frame (LiveSessionHost::post_campaign_begin, else reset): the
// galactic screen with none of sim_tick_plan's holds (`in.session` is the inline session's, so it is not read). #2062: a
// battle load screen opened by a Fight answer does not hold it: as inline, the galaxy ticks under it until the owner
// pushes the battle (the choice is a command that needs that tick).
bool dedicated_campaign_runs(SimGateInput in);
// A FastRun / Smoke frame ticks again while this holds (`start` = the state the plan was made from, `now` = after the
// last tick): the demo's until its battle is pushed, the others while the session and the screen stay. Every other
// schedule is one step.
bool sim_keeps_ticking(const SimTickPlan& plan, const SimGateInput& start, const SimGateInput& now);

// The local player's Retreat in a battle (trl2 t04, mcx4 t13, BATTLE_TRANSITIONS §3.4).
enum class RetreatRoute : uint8_t {
    Cancel,   // its own retreat is still cancellable: the Retreat command with request 0 goes instead (no dialog)
    Refuse,   // a refusal code: the local faction's refusal line plays, nothing is sent or opened
    Confirm,  // the retreat dialog opens; its Confirm sends the Retreat
    Submit,   // the dialog is already open: the command goes to the session as it is
};
struct RetreatState {
    bool cancellable = false;        // TacticalBattle::retreat_cancellable(local player)
    bool own_retreat_running = false;  // TacticalBattle::retreating_player() == local player
    int32_t refusal = 0;             // TacticalBattle::retreat_refusal(local player): 0 = allowed
    bool dialog_open = false;        // IDD_RETREAT_DIALOG is up
};
RetreatRoute route_retreat(const RetreatState& s);

// #1915 (06): scripted-clock poll controller. Services queued controls during pause or holds, clears the resume hold
// BEFORE its Resume command drains, supports single-step while paused, advances AT MOST ONE tick per poll, and covers
// timer fallback plus cinematic / menu holds.
struct SimPollResult {
    SimHold hold = SimHold::None;
    uint32_t controls_serviced = 0;
    bool resume_hold_cleared = false;
    bool ticked = false;
    bool single_stepped = false;
    bool used_timer_fallback = false;
    uint64_t tick_after = 0;
};

class SimGatePoller {
public:
    struct ControlPollState {
        bool paused = false;
        bool resume_cleared = false;
        bool single_step = false;
        uint32_t serviced = 0;
        std::optional<SimHold> gate_override;
    };

    explicit SimGatePoller(uint32_t period_ms = 33, uint32_t fallback_period_ms = 33);

    void reset(uint32_t period_ms = 33);
    void set_period_ms(uint32_t period_ms);
    void set_timer_fallback(bool enabled, uint32_t fallback_period_ms = 33);
    void set_cinematic_hold(bool held) { cinematic_hold_ = held; }
    void set_menu_hold(bool held) { menu_hold_ = held; }
    bool paused() const { return paused_; }
    bool cinematic_hold() const { return cinematic_hold_; }
    bool menu_hold() const { return menu_hold_; }
    SimHold active_hold(const SimGateInput& in) const;

    SimPollResult poll(uint32_t now_ms, const SimGateInput& base_input,
                       const std::function<ControlPollState()>& service_controls,
                       const std::function<bool(uint64_t& tick_after)>& run_one_tick);

private:
    uint32_t period_ms_ = 33;
    uint32_t fallback_period_ms_ = 33;
    bool timer_fallback_ = false;
    bool paused_ = false;
    bool cinematic_hold_ = false;
    bool menu_hold_ = false;
    bool have_last_tick_ms_ = false;
    uint32_t last_tick_ms_ = 0;
    bool have_last_poll_ms_ = false;
    uint32_t last_poll_ms_ = 0;
    uint32_t fallback_accum_ms_ = 0;
    uint64_t tick_count_ = 0;
};

}  // namespace alamo::game
