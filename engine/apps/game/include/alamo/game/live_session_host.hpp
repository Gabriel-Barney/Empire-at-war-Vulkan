// #1931 / #1932: Pure alamo_game_core live session lifecycle controller (zero Vulkan/RHI/game_app.hpp dependency).
// Owns one SimOwner, performs hidden skirmish galaxy fast-run + owner-thread battle-entry [AutoSave], services
// correlated CommandAdmissionQueue controls/commands while running or paused/held, records immutable battle-end
// snapshots, coordinates async save eligibility/checkpoints/CRC commits, and performs parked replacement swaps.
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "alamo/core/sim_crc.hpp"
#include "alamo/galactic/conflicts.hpp"
#include "alamo/game/campaign_poll.hpp"
#include "alamo/game/battle_summary.hpp"
#include "alamo/game/command_admission.hpp"
#include "alamo/game/galactic_feedback.hpp"
#include "alamo/game/game_data.hpp"
#include "alamo/game/media_gate.hpp"
#include "alamo/game/save_checkpoint.hpp"
#include "alamo/game/session_spec.hpp"
#include "alamo/game/session_swap.hpp"
#include "alamo/game/sim_owner.hpp"
#include "alamo/game/story_feedback.hpp"
#include "alamo/game/story_script.hpp"
#include "alamo/render/galactic/galactic_panel_snapshot.hpp"
#ifdef ALAMO_SIM_HAVE_STORY
#include "alamo/lua/presentation.hpp"
#endif

namespace alamo::game {

class GameSession;
class HudFocusChannel;

struct LiveBattleEnterSnapshot {
    bool active = false;
    uint64_t mode_instance = 0;
    uint64_t frame = 0;
    bool space = true;
    bool from_save = false;
    bool linked = false;
    uint32_t battle_frame = 0;                          // #2066: TacticalBattle::frame() at the enter
    bool story_map = false;                             // BattleTransition::Start's
    bool presentation_a = false, presentation_b = false;  // the LINK_TACTICAL presentation
    PlanetIndex planet = kInvalidPlanet;
    std::string map;
    std::string battle_plots;
    // #2292: the battle-entry [AutoSave] still to be written, by write_battle_autosave. Null: none, or already written.
    std::shared_ptr<SaveCheckpointResult> autosave;
    std::shared_ptr<const void> start_info;
};

struct LiveBattleEndSnapshot {
    bool ended = false;
    bool victory = false;
    bool skipped_dialog = false;
    uint64_t final_frame = 0;
    uint64_t mode_instance = 0;
    std::string winner_faction;
    std::vector<std::string> battle_log;
    std::vector<std::string> ai_log;
    bool skirmish_over = false;
    bool autosave_written = false;
    std::string autosave_path;
    BattleEndFacts facts;  // #2044: the battle-end screen's summary
};

// #2044: the battle-end facts of the session's last ended battle for `local_player` (owner or inline host thread). A
// skirmish that still runs is one the player quits: lost.
BattleEndFacts capture_battle_end_facts(const GameSession& session, int32_t local_player);

// Immutable story/presentation state snapshot captured strictly on the simulation owner thread.
struct LiveStoryState {
    bool story_running = false;
    bool has_tactical_story = false;
    bool esc_goes_to_story = false;
    bool zoom_gate_allowed = true;
    bool controls_locked = false;
    bool cinematic_mode = false;
    bool cinematic_camera = false;
    // #2068: the local player's story planet highlights (Add_Planet_Highlight) and unnamed radar blips, object ids
    std::vector<int32_t> story_highlights;
    bool session_paused = false;
    bool pause_requested = false;  // #2034: GameSession::pause_requested (the HUD pause state, toggle_pause)
    bool fast_forward = false;     // #2034: GameSession::fast_forward (the requested fast mode)
    bool galaxy_paused = false;    // #2061: GalacticSim::paused (the battle banner's Vote, the player's or a story's pause), 0x2be640
    uint64_t host_frame = 0;
    uint64_t battle_frame = 0;
    uint64_t galactic_day = 0;
    // #2068: the HUD fields inline play reads from the session (App::build_countdown_column, battle_place).
    struct BuildTimer {
        int32_t type = -1;  // the queue head's type (Build_Countdown_Timer)
        float remaining = 0.0f;
    };
    std::vector<BuildTimer> build_timers;  // planet order, each planet's ground queue first
    int32_t retreat_player = -1;           // TacticalBattle::retreating_player
    float retreat_seconds = -1.0f;
    bool retreat_land = false;
    std::string retreat_faction_label;  // the faction's Land_ / Space_Retreat_Countdown_Text_ID
    std::string retreat_faction_rgba;   // ... _Color_RGBA
    std::string skirmish_map_planet;    // GameSession::skirmish_map_planet
};

// #2061: the pause and fast-forward the player asked for, shown over the owner's published LiveStoryState until the
// owner reports that state or refuses the request. Without it the next drain_live_story put the old state back in the
// frame of the press: the HUD flipped back, and a second press toggled from the stale value.
class PendingLiveControls {
public:
    // A Pause / Resume (`want` = paused) or SetFastForward the admission queue accepted as `id`.
    void submitted(ControlOpKind kind, RequestId id, bool want) {
        if (kind == ControlOpKind::Pause || kind == ControlOpKind::Resume) pause_ = Pending{id, want};
        else if (kind == ControlOpKind::SetFastForward) fast_ = Pending{id, want};
    }
    // The owner's answer: a refusal drops the request (the published state stays).
    void on_ack(const AdmissionAck& ack) {
        if (!ack.refused()) return;
        if (pause_ && pause_->id == ack.id) pause_.reset();
        if (fast_ && fast_->id == ack.id) fast_.reset();
    }
    // Over the owner's state just drained: a request the owner now reports is done, the others still show.
    void apply(LiveStoryState& st) {
        if (pause_) {
            if (st.pause_requested == pause_->want) pause_.reset();
            else st.pause_requested = pause_->want;
        }
        if (fast_) {
            if (st.fast_forward == fast_->want) fast_.reset();
            else st.fast_forward = fast_->want;
        }
    }
    void reset() { pause_.reset(), fast_.reset(); }
    bool pending() const { return pause_ || fast_; }

private:
    struct Pending {
        RequestId id = kNoRequestId;
        bool want = false;
    };
    std::optional<Pending> pause_, fast_;
};

// Pure-value delta batch of story rewards, Lua presentation events, dialog loads/entries, and particle requests
// captured strictly on the simulation owner thread and drained by App on the main thread.
// #2067: a Lua cinematic sound the owner resolved on its battle (App::script_cinematic_event's, inline): a
// Cinematic_Hyperspace_In arrival due this tick (GameAudioHost::cinematic_arrival) or a Play_Cinematic_Engine_Flyby
// (cinematic_engine_flyby).
struct CinematicSoundFact {
    bool flyby = false;
    uint64_t object = 0;
    int32_t owner = -1;  // arrival: the object's owner
    int32_t type = -1;   // flyby: the object's type
    Vec3 position{};
};

struct LiveStoryBatch {
    bool stop_advisor = false;
    std::vector<CopiedStoryReward> rewards;
    GalacticFeedbackBatch galactic_feedback;  // #2041: App::galactic_feedback's facts, every owner tick
#ifdef ALAMO_SIM_HAVE_STORY
    std::vector<lua::PresentationEvent> lua_events;
    std::vector<lua::ParticleEffectRequest> particle_effects;
    std::vector<std::string> dialog_loads;
    std::vector<CopiedStoryDialogEntry> dialog_entries;
    std::vector<std::string> lua_messages;  // #2036: StorySession::lua_messages() since the last batch ([story lua])
    std::vector<CinematicSoundFact> cinematic_sounds;  // #2067
#endif

    bool empty() const noexcept {
        bool e = !stop_advisor && rewards.empty() && galactic_feedback.empty();
#ifdef ALAMO_SIM_HAVE_STORY
        e = e && lua_events.empty() && particle_effects.empty() && dialog_loads.empty() && dialog_entries.empty() &&
            lua_messages.empty() && cinematic_sounds.empty();
#endif
        return e;
    }

    void append(LiveStoryBatch&& other) {
        if (other.stop_advisor) stop_advisor = true;
        auto move_into = [](auto& dst, auto& src) {
            if (src.empty()) return;
            dst.reserve(dst.size() + src.size());
            for (auto& item : src) dst.push_back(std::move(item));
            src.clear();
        };
        move_into(rewards, other.rewards);
        galactic_feedback.append(std::move(other.galactic_feedback));
#ifdef ALAMO_SIM_HAVE_STORY
        move_into(lua_events, other.lua_events);
        move_into(particle_effects, other.particle_effects);
        move_into(dialog_loads, other.dialog_loads);
        move_into(dialog_entries, other.dialog_entries);
        move_into(lua_messages, other.lua_messages);
        move_into(cinematic_sounds, other.cinematic_sounds);
#endif
    }
};

// #1938 (19b.1): Immutable campaign-end / LOAD_CAMPAIGN snapshot captured strictly on the simulation owner thread.
struct LiveCampaignEndSnapshot {
    bool ended = false;
    bool victory = false;
    int32_t outcome = 0;
    int32_t winner = -1;
    uint8_t how = 0;
    uint64_t frame = 0;
    uint64_t mode_instance = 0;
    std::string winner_faction;
    bool scoring_ok = false;
    double military = 0.0;
    double conquest = 0.0;
    double kill = 0.0;
    std::string title_key;
    bool load_campaign_pending = false;
    std::string load_campaign_name;
    int32_t load_campaign_side = -1;
    int32_t load_campaign_difficulty = 1;
};

struct LiveSessionConfig {
    const GameData* data = nullptr;
    jobs::JobSystem* sim_js = nullptr;
    SessionSpec spec;
    std::string save_path;
    bool allow_different_data = false;
    bool from_save = false;
    bool fleet_cohesion = false;
    std::string saves_dir;
    std::string session_title;
    std::string playthrough;
    int64_t playthrough_started = 0;
    int64_t autosave_time = 0;
    uint32_t crc_cadence = 0;
    uint32_t fast_run_max_ticks = 200;
    uint64_t session_generation = 1;
    bool realtime_pacing = true;
    bool enable_campaign_poll = false;
    uint32_t campaign_poll_fps_cap = sim::kDefaultFpsCap;
    size_t campaign_poll_capacity = CampaignPollChannel::kDefaultCapacity;
    bool hold_on_battle_enter = false;
    bool start_paused = true;
    bool skip_initial_capture = true;
    size_t queue_capacity = 2;
    uint64_t max_ticks = 0;
    // The frame overlay's tick profiler stays on while the owner runs: its ticks record on their own thread (#1918)
    // instead of stopping the owner (SimOwnerConfig::allow_isolated_profile).
    bool allow_isolated_profile = true;
    size_t keep_tick_timings = 4096;  // SimOwnerConfig::keep_tick_timings (0 = every tick, as the benchmarks)
    StoryTextLookup story_text;
    CommandAdmissionQueue* admission_queue = nullptr;
    MediaGateFence* media_gate = nullptr;
    commands::CommandRecording* record = nullptr;
    const commands::CommandRecording* replay = nullptr;
    // Runs on the owner thread right after hidden-galaxy fast-run / campaign setup and battle-entry [AutoSave].
    std::function<bool(GameSession&, std::string&)> on_battle_ready;
    // Runs on the owner thread on every campaign Galaxy -> Battle transition (after battle-entry [AutoSave]'s capture).
    std::function<bool(GameSession&, std::shared_ptr<const void>& out_start_info, std::string& out_err)> on_battle_enter;
    // Runs on the owner thread on every campaign Battle -> Galaxy transition to drain final outgoing battle streams.
    std::function<void(const GameSession&)> on_battle_exit;
    // Battle capture hook (invoked when session.in_battle() == true).
    std::function<bool(const GameSession&, jobs::JobSystem&, uint64_t seq, std::shared_ptr<const void>& out_payload,
                       size_t& out_bytes, std::string& out_err)>
        capture_fn;
    // Optional galactic capture hook (invoked when !session.in_battle(); defaults to GalacticPanelSnapshot capture).
    std::function<bool(const GameSession&, jobs::JobSystem&, uint64_t seq, std::shared_ptr<const void>& out_payload,
                       size_t& out_bytes, std::string& out_err)>
        galactic_capture_fn;
    // What the player selected and hovers in a battle, and the owner's hook that copies the HUD for it between ticks.
    std::shared_ptr<HudFocusChannel> hud_focus;
    std::function<void(const GameSession&)> refresh_hud_fn;
};

class LiveSessionHost {
public:
    LiveSessionHost();
    ~LiveSessionHost();

    LiveSessionHost(const LiveSessionHost&) = delete;
    LiveSessionHost& operator=(const LiveSessionHost&) = delete;

    // Starts SimOwner; on the owner thread sets presentation events / fleet cohesion, runs the hidden skirmish
    // galaxy until battle is pushed, writes battle-entry [AutoSave] (for non-save-load new battles), snapshots
    // LoadedSessionSnapshot, and invokes cfg.on_battle_ready().
    bool start(LiveSessionConfig cfg, std::string* err = nullptr);

    // Enqueues a lightweight drain op on SimOwner so paused/held/pacing owners service commands and controls
    // (including Pause, Resume, SingleStep, FastForward, GateHold) promptly.
    bool wake_controls();

    // Releases start_paused gate with monotonic wall-clock origin (0 => now).
    void begin_run(int64_t t0_ns = 0);

    // True once the owner thread has left its tick loop (failed, cancelled or stopped) while this host still holds it:
    // the session no longer ticks. *why gets the owner's error, or a reason when it has none.
    bool owner_stopped(std::string* why = nullptr) const;
    // owner_stopped, reported once per owner (the App's console / screen notice).
    bool take_owner_stop(std::string* why = nullptr);

    // #1928 (14a): Async save eligibility probes.
    bool request_save_eligibility(uint64_t dialog_instance);
    std::optional<SaveEligibilityResult> poll_save_eligibility();
    void cancel_save_eligibility(uint64_t dialog_instance = 0);

    // #1929 (14b): Async save checkpoint capture and conditional post-write CRC commit.
    bool request_save(SaveCheckpointRequest req);
    std::optional<SaveCheckpointResult> poll_save_checkpoint();
    bool commit_saved_crc(CrcRecord rec, uint64_t session_generation = 0);
    // #2292: writes the battle-entry [AutoSave] the owner captured, with the host's display as it is now (the owner has none
    // of its own, only what the game was loaded with). Main thread; the result is autosave_written / _path / _error.
    bool write_battle_autosave(SaveCheckpointResult& checkpoint, const GamePresentationSaveData& pres);

    // #1930 (14c): Park active owner, restore candidate save on a fresh SimOwner beside it; on failure/cancel
    // destroy candidate on its owner and resume parked owner intact; on success join outgoing owner before
    // promoting candidate and retiring outgoing coordinator requests.
    bool replace_from_save(std::string save_path, bool allow_different_data, LoadedSessionSnapshot& out_snap,
                           bool* out_different_data, std::string* out_err, uint32_t park_timeout_ms = 5000);

    // #1937 (19a.2): Non-blocking main-thread campaign poll signaling into the dedicated SimOwner.
    bool post_campaign_begin(uint64_t frame_id, uint32_t now_ms);
    bool post_campaign_after_present(uint64_t frame_id, uint32_t now_ms);
    bool post_campaign_reset(uint64_t frame_id = 0, uint32_t now_ms = 0);
    CampaignPollStats campaign_poll_stats() const;
    std::vector<CampaignPollTraceEntry> campaign_poll_trace() const;
    void set_campaign_poll_trace(bool enabled);
    CampaignPollChannel* campaign_poll() { return campaign_poll_.get(); }

    // #1937 (19a.2/19a.3): Campaign Galaxy <-> Battle <-> Galaxy lifecycle transitions on ONE SimOwner.
    std::optional<LiveBattleEnterSnapshot> take_battle_enter();
    std::optional<LiveBattleEnterSnapshot> battle_enter() const;
    bool resume_after_battle_enter();
    // #2070: captures and publishes the session as it stands when it is paused, since no tick will: a battle save taken
    // while paused has no picture otherwise. The publication comes through take_step_publication.
    void publish_if_paused();
    const std::shared_ptr<HudFocusChannel>& hud_focus() const { return cfg_.hud_focus; }
    void refresh_hud();  // after a change of the focus
    // #2063: the App's sim gate hold (inline sim_tick_plan's pause menu, dialogs, pause movies, ...) for the owner's
    // battle ticks; sent to the owner when it changes (a promoted save-load owner starts unheld and gets it again).
    void set_gate_hold(bool held);
    std::optional<LiveCampaignEndSnapshot> campaign_end() const;
    std::shared_ptr<const render::GalacticPanelSnapshot> latest_galactic_panels() const;
    bool resume_galaxy_after_battle_end();
    // The player quits the running skirmish: the owner stops ticking and battle_end() gives its results.
    bool quit_skirmish();
    bool in_battle() const;

    // Pops any snapshot captured during a paused SingleStep executed via wake_controls().
    std::shared_ptr<const SimOwnerPublication> take_step_publication();

    // Story presentation, Lua GUI, dialog, and holocron snapshots captured strictly on the owner thread.
    LiveStoryState story_state() const;
    LiveStoryBatch drain_story_batch();
    std::vector<HolocronRecord> holocron_records() const;
    bool mark_holocron_read(size_t index);
    std::optional<std::vector<uint8_t>> take_loaded_presentation();

    // Immutable battle-end snapshot populated on the owner thread when a battle ends.
    std::optional<LiveBattleEndSnapshot> battle_end() const;

    // Out-of-band shutdown: cancels admission queue, media gate, and save coordinator FIRST, then joins SimOwner.
    void stop_and_join();

    SimOwner* owner() { return owner_.get(); }
    const SimOwner* owner() const { return owner_.get(); }
    uint64_t session_generation() const;
    uint64_t mode_instance() const;
    LoadedSessionSnapshot snapshot() const;
    // The running session's spec (start()'s, or the loaded save's after replace_from_save). Main thread only.
    const SessionSpec& spec() const { return cfg_.spec; }
    bool autosave_written() const;
    std::string autosave_path() const;
    std::string autosave_error() const;
    bool loaded_different_data() const;
    SessionSaveCoordinator& coordinator() { return coordinator_; }
    const SessionSaveCoordinator& coordinator() const { return coordinator_; }
    void set_host_context(std::shared_ptr<void> ctx) { host_context_ = std::move(ctx); }
    const std::shared_ptr<void>& host_context() const { return host_context_; }

private:
    struct State;
    struct OwnerStoryCursors;

    SimOwnerHooks make_hooks(uint64_t gen, bool from_save, const LiveSessionConfig& cfg,
                             std::shared_ptr<LoadedSessionSnapshot> staged_snap,
                             std::shared_ptr<bool> staged_autosave_ok,
                             std::shared_ptr<std::string> staged_autosave_path,
                             std::shared_ptr<std::string> staged_autosave_err,
                             bool run_skirmish_fast_run);

    static void capture_story_delta_on_owner(const GameSession& session, const StoryTextLookup& text_lookup,
                                             bool loaded_presentation_present, OwnerStoryCursors& cursors,
                                             LiveStoryState& out_state, LiveStoryBatch& out_batch,
                                             std::vector<HolocronRecord>& out_holocron, bool& out_holocron_valid);
    bool handle_post_tick_on_owner(GameSession& session, uint64_t my_gen, bool was_in_battle, uint64_t prev_mode,
                                   const LiveSessionConfig& cfg, OwnerStoryCursors& cursors, std::string& err);
    void hold_for_battle_enter();
    void publish_between_ticks_on_owner(GameSession& session, uint64_t my_gen, bool discontinuity,
                                        const LiveSessionConfig& cfg);
    void record_battle_end_on_owner(const GameSession& session, uint64_t my_gen, uint64_t battle_mode,
                                    bool hold_owner);

    std::shared_ptr<State> state_;
    std::unique_ptr<CampaignPollChannel> campaign_poll_;
    std::unique_ptr<SimOwner> owner_;
    const SimOwner* stop_reported_ = nullptr;  // take_owner_stop: the owner whose stop was already reported
    const SimOwner* gate_hold_owner_ = nullptr;  // set_gate_hold: the owner gate_hold_ was last sent to
    bool gate_hold_ = false;
    SessionSaveCoordinator coordinator_;
    LiveSessionConfig cfg_;
    uint64_t high_water_gen_ = 0;
    std::shared_ptr<void> host_context_;
};

inline LiveSessionHost* live_session_host_ptr(const std::shared_ptr<void>& p) {
    return static_cast<LiveSessionHost*>(p.get());
}

}  // namespace alamo::game
