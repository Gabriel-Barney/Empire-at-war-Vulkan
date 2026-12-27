// #1910 (11a) / #1924 (Simulation 11): Dedicated-owner space replay driver for benchmark overlap verification.
// Owns one SimOwner + owner-side BattleCapture (full TacticalHudCopy + BattleAudioTickBatch + BattleNoticeTickBatch)
// and exchanges immutable PublishedSnapshots + ordered event streams with main without touching GameSession across threads.
#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

#include "battle_capture.hpp"
#include "game_render.hpp"
#include "alamo/game/battle_audio_batch.hpp"
#include "alamo/game/battle_notice_batch.hpp"
#include "alamo/game/battle_observers.hpp"
#include "alamo/game/live_session_host.hpp"
#include "alamo/game/sim_owner.hpp"
#include "alamo/game/tactical_hud_feed.hpp"
#include "alamo/ui/hud_components.hpp"

namespace alamo::game {

#ifdef ALAMO_GAME_HAVE_CONTROLS
// Builds the minimal TacticalHudView used by both reduced inline baselines and the reduced dedicated trial
// so copied HUD costs (TacticalHudCopy::capture + clone_immutable) are identical across every side.
TacticalHudView build_reduced_tactical_hud_view(const GameSession& session, const ui::HudConstants& hud_consts,
                                                std::vector<uint32_t>& sel_storage);
#endif

struct HeldTickCameraSample {
    uint64_t frame_index = 0;
    float eye_x = 0.0f;
    float eye_y = 0.0f;
    float eye_z = 0.0f;
};

struct ThreadedBenchConfig {
    const GameData* data = nullptr;
    jobs::JobSystem* sim_js = nullptr;
    std::string save_path;
    StoryTextLookup story_text;
    const commands::CommandRecording* replay = nullptr;
    commands::CommandRecording* record = nullptr;
    const ui::HudConstants* hud_consts = nullptr;
#ifdef ALAMO_GAME_HAVE_CONTROLS
    std::span<const ui::HudTypeInfo> hud_types;
#endif
    uint32_t crc_cadence = 0;
    uint64_t max_ticks = 0;
    uint64_t hold_tick = 0;
    uint32_t hold_ms = 0;
    bool reduced = false;
    bool land = false;
    bool ai_lane = false;
    bool profile = false;
    bool show_path_lines = false;
    bool record_event_log = false;
    std::function<float(objects::TypeIndex)> shot_z_adjust;
    BattleAudioRules audio_rules;
    OrderedBattleAudioStream* audio_stream = nullptr;
    OrderedBattleNoticeStream* notice_stream = nullptr;
};

class ThreadedBenchReplay {
public:
    ThreadedBenchReplay() = default;
    ~ThreadedBenchReplay();

    ThreadedBenchReplay(const ThreadedBenchReplay&) = delete;
    ThreadedBenchReplay& operator=(const ThreadedBenchReplay&) = delete;

    // Starts SimOwner, loads save strictly on owner thread, validates live_space invariants and extracts StartInfo.
    bool start(const ThreadedBenchConfig& cfg, std::string* err);

    // Hands BattleView's pinned immutable tables to the owner's BattleCapture and runs initial seq-0 capture.
    bool attach_view_and_capture_initial(const BattleView& bview, const GameData& data, std::string* err);

    // Drains all newly completed publications from SimOwner into BattleView on the main thread (non-blocking).
    // When `out_pending` is provided and `record_event_log` is active, appends consumer-side PendingTick rows
    // computed from the drained transient batches in ascending sequence order. Returns tick publications drained.
    uint32_t drain_into(BattleView& bview, std::vector<BenchReplayRuntime::PendingTick>* out_pending = nullptr,
                        bool drain_all_remaining = false);

    void record_held_camera(uint64_t frame_index, float x, float y, float z);

    // Writes independent per-thread owner tick timings (logic, capture, HUD copy, publish, lateness, bytes, held,
    // audio_copy_ms, notice_copy_ms, retained_bytes, queue_depth).
    bool write_owner_ticks_csv(const std::string& path) const;

    SimOwner& owner() { return owner_; }
    const SimOwner& owner() const { return owner_; }
    const BattleView::StartInfo& start_info() const { return start_info_; }
    uint32_t seed() const { return seed_; }
    uint32_t crc_cadence() const { return crc_cadence_; }
    bool ai_lane() const { return ai_lane_; }
    uint64_t current_frame() const { return current_frame_; }
    uint64_t published_ticks() const { return published_ticks_; }
    uint64_t drained_audio_cursor() const { return drained_audio_cursor_; }
    uint64_t drained_notice_cursor() const { return drained_notice_cursor_; }
    const std::vector<HeldTickCameraSample>& held_samples() const { return held_samples_; }

private:
    struct OwnerTickHudMeta {
        double hud_copy_ms = 0.0;
        size_t hud_alloc_bytes = 0;
        size_t hud_retained_bytes = 0;
        double audio_copy_ms = 0.0;
        double notice_copy_ms = 0.0;
        size_t retained_bytes = 0;
    };

    SimOwner owner_;
    BattleView::StartInfo start_info_;
    const GameData* data_ = nullptr;
    const ui::HudConstants* hud_consts_ = nullptr;
#ifdef ALAMO_GAME_HAVE_CONTROLS
    std::span<const ui::HudTypeInfo> hud_types_;
#endif
    bool reduced_ = false;
    bool land_ = false;
    bool ai_lane_ = false;
    bool show_path_lines_ = false;
    bool record_event_log_ = false;
    std::function<float(objects::TypeIndex)> shot_z_adjust_;
    OrderedBattleAudioStream* audio_stream_ = nullptr;
    OrderedBattleNoticeStream* notice_stream_ = nullptr;
    uint32_t seed_ = 0;
    uint32_t crc_cadence_ = 1;
    uint64_t current_frame_ = 0;
    uint64_t published_ticks_ = 0;
    size_t initial_pres_events_ = 0;
    size_t initial_holocron_entries_ = 0;

    // Owned exclusively by the owner thread after attach_view_and_capture_initial().
    std::unique_ptr<BattleCapture> capture_;
    BattleObservers owner_observers_;
    BattleAudioRules audio_rules_;
    BattleAudioCapture owner_audio_;
    std::vector<uint32_t> sel_scratch_;
    struct PendingDrainedTick {
        uint64_t seq = 0;
        uint64_t sim_frame = 0;
        uint64_t snapshot_digest = 0;
        uint64_t hud_digest = 0;
        uint64_t audio_cursor = 0;
        uint64_t notice_cursor = 0;
        std::vector<render::SnapshotEvent> transients;
    };

    uint64_t drained_audio_cursor_ = 0;
    uint64_t drained_notice_cursor_ = 0;
    mutable std::mutex meta_mu_;
    std::vector<OwnerTickHudMeta> hud_meta_;
    std::deque<PendingDrainedTick> pending_ticks_;
    std::vector<HeldTickCameraSample> held_samples_;
};

inline ThreadedBenchReplay* threaded_bench_ptr(const std::shared_ptr<void>& p) {
    return static_cast<ThreadedBenchReplay*>(p.get());
}

// #1934: Opt-in dedicated live skirmish (space or land) wired through LiveSessionHost + owner-side BattleCapture.
struct DedicatedSkirmishConfig {
    const GameData* data = nullptr;
    jobs::JobSystem* sim_js = nullptr;
    SessionSpec spec;
    std::string saves_dir;
    std::string session_title;
    std::string playthrough;
    int64_t playthrough_started = 0;
    int64_t autosave_time = 0;
    bool fleet_cohesion = false;
    uint64_t session_generation = 1;
    bool show_path_lines = false;
    StoryTextLookup story_text;
    CommandAdmissionQueue* admission_queue = nullptr;
    MediaGateFence* media_gate = nullptr;
    const ui::HudConstants* hud_consts = nullptr;
#ifdef ALAMO_GAME_HAVE_CONTROLS
    std::span<const ui::HudTypeInfo> hud_types;
#endif
    std::function<float(objects::TypeIndex)> shot_z_adjust;
    BattleAudioRules audio_rules;
    OrderedBattleAudioStream* audio_stream = nullptr;
    OrderedBattleNoticeStream* notice_stream = nullptr;
};

struct DedicatedSkirmishRuntime {
    std::shared_ptr<LiveSessionHost> host;
    std::shared_ptr<const BattleView::StartInfo> start_info;
    // Attaches the owner's capture to the view. The battle's first tick stays held (#2245), as a campaign battle's does.
    std::function<bool(LiveSessionHost&, const BattleView&, std::string*)> attach;
};

bool start_dedicated_live_skirmish(const DedicatedSkirmishConfig& cfg, DedicatedSkirmishRuntime& out, std::string* err);
uint32_t drain_live_skirmish_into(LiveSessionHost& live, BattleView& bview);

// #1937 (19a.3): Opt-in dedicated live campaign on ONE SimOwner across galaxy <-> battle <-> galaxy transitions.
struct DedicatedCampaignConfig {
    const GameData* data = nullptr;
    jobs::JobSystem* sim_js = nullptr;
    SessionSpec spec;
    std::string save_path;  // #2070: start from this campaign save (`spec` then comes from it)
    bool allow_different_data = false;
    std::string saves_dir;
    std::string session_title;
    std::string playthrough;
    int64_t playthrough_started = 0;
    int64_t autosave_time = 0;
    bool fleet_cohesion = false;
    uint64_t session_generation = 1;
    bool show_path_lines = false;
    StoryTextLookup story_text;
    CommandAdmissionQueue* admission_queue = nullptr;
    MediaGateFence* media_gate = nullptr;
    const ui::HudConstants* hud_consts = nullptr;
#ifdef ALAMO_GAME_HAVE_CONTROLS
    std::span<const ui::HudTypeInfo> hud_types;
#endif
    const render::GalacticTypeTable* galactic_types = nullptr;
    std::vector<render::FactionColor> faction_colors;
    render::SimplifiedColors simplified_colors;
    render::CorruptionPathSettings corruption_path;
    Vec3 default_galactic_start{};
    std::function<float(objects::TypeIndex)> shot_z_adjust;
    BattleAudioRules audio_rules;
    OrderedBattleAudioStream* audio_stream = nullptr;
    OrderedBattleNoticeStream* notice_stream = nullptr;
};

struct DedicatedCampaignRuntime {
    std::shared_ptr<LiveSessionHost> host;
    GalacticView::StartInfo galactic_start;
    // #2286: a save with a battle: the galaxy around it (the load screen's planet texts). The owner publishes none until the
    // battle ends.
    std::shared_ptr<const render::GalacticSnapshot> battle_galaxy;
    bool different_data = false;  // the save needs / was loaded with allow_different_data (set on failure too)
};

bool start_dedicated_live_campaign(const DedicatedCampaignConfig& cfg, DedicatedCampaignRuntime& out, std::string* err);
// The owner stays held at the battle's first tick (#2062: until the battle load screen's Begin, as inline play's BattleLoad
// screen); LiveSessionHost::resume_after_battle_enter releases it.
bool attach_dedicated_campaign_battle(LiveSessionHost& live, const BattleView& bview, const BattleView::StartInfo& info,
                                      std::string* err = nullptr);
// #2045: IDC_SIMPLIFIED_FACTION_COLORS in dedicated campaign play: an owner op rebuilds the palette and the capture's
// colours; the next drain_live_campaign_into applies the palette to the GalacticView. False with no campaign owner.
bool set_dedicated_campaign_simplified_colors(LiveSessionHost& live, const render::SimplifiedColors& colors);
// #2068: the App's special-ability preview (panel kind, planet id) for the owner's galactic panel capture, from its next
// capture on. False with no campaign owner.
bool set_dedicated_campaign_preview(LiveSessionHost& live, uint32_t kind, uint32_t planet);
uint32_t drain_live_campaign_into(LiveSessionHost& live, GalacticView& gview, BattleView& bview, bool& out_discontinuity);

}  // namespace alamo::game
