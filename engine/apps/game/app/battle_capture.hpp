// #1905 (03): extracted battle snapshot producer (fill + timing + optional copied HUD -> SnapshotExchange).
// Runs strictly on the simulation owner's JobSystem (never GpuCore::js) and pins immutable versions of
// SnapshotTypeTable and BeamStyleTable into every PublishedSnapshot.
#pragma once
#include <optional>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

#include "alamo/game/battle_audio_batch.hpp"
#include "alamo/game/battle_audio_capture.hpp"
#include "alamo/game/battle_fx.hpp"
#include "alamo/game/battle_notice_batch.hpp"
#include "alamo/game/battle_scene_facts.hpp"
#include "alamo/game/game_session.hpp"
#include "alamo/game/order_feedback.hpp"
#include "alamo/game/world_pick.hpp"
#include "alamo/game/script_cinematics.hpp"
#include "alamo/game/tactical_hud_feed.hpp"
#include "alamo/jobs/job_system.hpp"
#include "alamo/render/ability_fx.hpp"
#include "alamo/render/sim_beams.hpp"
#include "alamo/render/snapshot_exchange.hpp"
#include "alamo/render/transient_effects.hpp"
#include "alamo/render/weather_fx.hpp"
#include "battle_overlays.hpp"
#ifdef ALAMO_DEV_TOOLS
#include "battle_debug.hpp"
#endif

namespace alamo::game {

struct BattleStartInfo;

struct BattleCaptureResources {
    std::shared_ptr<const render::SnapshotTypeTable> table;
    std::shared_ptr<const render::BeamStyleTable> beam_styles;
    std::string status_bones = "B_HEAD, Turret_00, B_Turret_00, B_Turret, B_Turret_Base, ROOT";
    render::TargetPoseConstants target_poses;
#ifdef ALAMO_DEV_TOOLS
    std::shared_ptr<const BattleDebugRequest> debug;
#endif
};

struct BattleCaptureInput {
    bool fog_reinforce = false;
    bool fog_master = true;
    bool fog_distance = true;
    bool fow_render_hidden = false;
    bool discontinuity = false;
    bool capture_full_hud = false;
    bool show_path_lines = false;
    uint64_t completed_ns = 0;
#ifdef ALAMO_GAME_HAVE_CONTROLS
    const TacticalHudView* hud_view = nullptr;
    std::span<const ui::HudUnit> hud_drawn;
    const HudFocus* hud_focus = nullptr;  // null: the battle's own selection, nothing hovered
#endif
    std::vector<render::SnapshotEvent> events;
};

struct BattleCaptureOutput {
    bool published = false;
    uint64_t tick = 0;
    uint64_t event_cursor = 0;
    uint32_t corpses_added = 0;
    size_t muzzles = 0;
    uint32_t objects = 0;
    uint32_t effects = 0;
    bool fog = false;
    size_t copy_bytes = 0;
    double copy_ms = 0.0;
    double hud_copy_ms = 0.0;
    size_t hud_alloc_bytes = 0;
    size_t hud_retained_bytes = 0;
    uint64_t snapshot_digest = 0;
    uint64_t hud_digest = 0;
    uint32_t transient_events = 0;
    uint64_t transient_digest = 0;
    std::shared_ptr<const render::PublishedSnapshot> snapshot;
    std::vector<render::SnapshotEvent> events;  // #1911 (04b): ordered per-tick events committed on publish
};

class BattleCapture {
public:
    BattleCapture(const BattleStartInfo& start, BattleCaptureResources resources, const objects::GameObjectTypes& types,
                  std::span<const ui::HudTypeInfo> hud_types,
                  uint64_t generation = 1, uint64_t mode_instance = 1);

    // Replaces the pinned immutable table for subsequent captures (never mutates any previously published table).
    void set_table(std::shared_ptr<const render::SnapshotTypeTable> table);
    void set_status_particle_bones(std::string bones);
    void set_target_pose_constants(const render::TargetPoseConstants& c);
    void reset(uint64_t generation, uint64_t mode_instance);

    // Captures one completed tick using `sim_js` (simulation owner pool, never GPU/render pool) and publishes an
    // immutable PublishedSnapshot into `exchange`.
    BattleCaptureOutput capture(const GameSession& session, jobs::JobSystem& sim_js, render::SnapshotExchange& exchange,
                                const BattleCaptureInput& input);
    // Builds an immutable PublishedSnapshot (returned in out.snapshot) without touching a BattleView's SnapshotExchange.
    BattleCaptureOutput capture_detached(const GameSession& session, jobs::JobSystem& sim_js,
                                         const BattleCaptureInput& input);

#ifdef ALAMO_GAME_HAVE_CONTROLS
    // Inline play can refresh immediately and use the same focus on later ticks.
    std::shared_ptr<const TacticalHudCopy> focus_hud(const GameSession& session, HudFocus focus);
    // The HUD copy alone, for the tick captured last and a new focus. Null before the first capture.
    std::shared_ptr<const TacticalHudCopy> refresh_hud(const GameSession& session, const BattleCaptureInput& input);
#endif

private:
#ifdef ALAMO_GAME_HAVE_CONTROLS
    // Sets last_hud_; false: it still holds.
    bool capture_hud(const GameSession& session, const render::SimSnapshot& snap, const BattleCaptureInput& input, BattleCaptureOutput& out);
#endif
    std::vector<render::SnapshotEffect> lob_chargeup_effects(const sim::BattleReadView& rv,
                                                             const render::SnapshotTypeTable& table);

    mutable std::mutex cfg_mutex_;
#ifdef ALAMO_DEV_TOOLS
    std::shared_ptr<const BattleDebugRequest> debug_;
#endif
    std::shared_ptr<const render::SnapshotTypeTable> table_;
    std::shared_ptr<const render::BeamStyleTable> beam_styles_;
    const objects::GameObjectTypes* types_ = nullptr;
    std::vector<MouseSphere> pick_spheres_;
    int32_t local_player_ = 0;
    bool space_ = true;
    bool standalone_ = false;
    bool fleet_groups_option_ = false;
    int32_t faction_icon_ = 3;
    uint64_t generation_ = 1;
    uint64_t mode_instance_ = 1;
    std::string status_bones_;
    render::TargetPoseConstants target_poses_;
#ifdef ALAMO_GAME_HAVE_CONTROLS
    std::span<const ui::HudTypeInfo> hud_types_;
#endif

    // Producer-owned incremental state (never read directly by presentation).
    std::vector<TswCue> lob_chargeups_;
    BattleSceneCapture scene_capture_;
    std::shared_ptr<const std::map<objects::ObjectId, std::string>> ship_names_;  // #2254: the last copy published
    render::AbilityFxTracker ability_fx_;
    std::shared_ptr<const render::SimSnapshot> prev_snapshot_;
    uint64_t prior_completed_ns_ = 0;
    std::vector<uint8_t> surface_fx_types_;
    uint32_t overlay_pulse_serial_seen_ = 0;
    bool radar_gravity_synced_ = false;
    std::vector<objects::ObjectId> radar_gravity_held_;
#ifdef ALAMO_GAME_HAVE_CONTROLS
    std::optional<HudFocus> inline_focus_;
    TacticalHudCopy hud_scratch_;
    std::shared_ptr<const TacticalHudCopy> last_hud_;
    std::vector<AutofireCandidate> autofire_seen_;  // #2069: by id, each unit's abilities from its first sight
#endif
};


// #1924 / Decision B: Owner-side capture of full per-tick BattleAudioTickBatch and BattleNoticeTickBatch from GameSession.
// Used identically by inline live_space post_tick and dedicated ThreadedBenchReplay.
struct BattleStreamsCaptureResult {
    BattleAudioTickBatch audio;
    BattleNoticeTickBatch notices;
    double audio_copy_ms = 0.0;
    double notice_copy_ms = 0.0;
};

// The running battle's sounds of the tick just run (`audio`: this battle's capture). `session_events`: with the tick's
// presentation events and the music clock, which inline play feeds the audio host itself (App::post_tick).
BattleAudioTickBatch capture_battle_audio_for_session(const GameSession& session, const objects::GameObjectTypes& types,
                                                      int32_t local_player, BattleAudioCapture& audio, bool session_events);

// The same for its notices (`observers`: this battle's). A campaign battle has an intro line.
BattleNoticeTickBatch capture_battle_notices_for_session(const GameSession& session, int32_t local_player, const BattleAudioCapture& audio,
                                                         BattleObservers& observers, const std::function<float(objects::TypeIndex)>& shot_z_adjust,
                                                         std::span<const Vec3> base_attack_pings = {});

BattleStreamsCaptureResult capture_battle_streams_for_session(
    const GameSession& session, const objects::GameObjectTypes& types, int32_t local_player,
    BattleAudioCapture& audio, BattleObservers& observers, const std::function<float(objects::TypeIndex)>& shot_z_adjust);

// Deterministic count and 64-bit digest of one tick's transient visual effects in `snap`.
void deterministic_transient_summary(const render::SimSnapshot& snap, uint32_t& count, uint64_t& digest);
void deterministic_transient_summary_from_events(uint64_t sim_tick, std::span<const render::SnapshotEvent> events,
                                               uint32_t& count, uint64_t& digest);

// NextUnit and PreviousUnit use the battle's icon links intersected with the displayed frame.
std::vector<uint32_t> unit_cycle_candidates(const TacticalHudCopy& hud, std::span<const render::SnapshotObject> frame,
                                             int32_t local_player);

// Typed accessor for the copied HUD values published inside PublishedSnapshot::hud_payload.
inline std::shared_ptr<const TacticalHudCopy> published_hud_copy(const render::PublishedSnapshot& pub) {
    return std::static_pointer_cast<const TacticalHudCopy>(pub.hud_payload);
}

// #1914 (05c): typed accessor for copied tactical order-feedback facts published alongside the snapshot.
inline std::shared_ptr<const CopiedOrderFacts> published_order_facts(const render::PublishedSnapshot& pub) {
    return std::static_pointer_cast<const CopiedOrderFacts>(pub.order_facts_payload);
}

// #2069: typed accessor for the battle cam's and the probes' facts.
inline std::shared_ptr<const BattleSceneFacts> published_scene_facts(const render::PublishedSnapshot& pub) {
    return std::static_pointer_cast<const BattleSceneFacts>(pub.scene_facts_payload);
}

// #1934: typed accessor for immutable per-tick land/space overlay and radar deltas captured on the owner.
inline std::shared_ptr<const PublishedOverlayRadarBatch> published_overlay_radar(const render::PublishedSnapshot& pub) {
    return std::static_pointer_cast<const PublishedOverlayRadarBatch>(pub.overlay_radar_payload);
}

#ifdef ALAMO_GAME_HAVE_UI
// #1916 (07): typed accessor for the immutable PublishedPickView captured alongside poses.
inline std::shared_ptr<const PublishedPickView> published_pick_view(const render::PublishedSnapshot& pub) {
    return std::static_pointer_cast<const PublishedPickView>(pub.pick_view_payload);
}

inline std::vector<DisplayedPose> displayed_poses_from_objects(std::span<const render::SnapshotObject> objects) {
    std::vector<DisplayedPose> out;
    out.reserve(objects.size());
    for (const render::SnapshotObject& o : objects) {
        const bool vis = (o.flags & (render::kSnapFogHidden | render::kSnapContained | render::kSnapDying |
                                     render::kSnapDeathClone | render::kSnapCorpse)) == 0;
        out.push_back({static_cast<uint32_t>(o.id), o.position, std::atan2(o.facing.y, o.facing.x), vis});
    }
    return out;
}
#endif


// #1924 / #1925: Per-tick deterministic event & matched-tick view row for --bench-event-log.
struct BenchTickEventRow {
    uint64_t tick = 0;
    uint64_t sim_frame = 0;
    uint64_t snapshot_digest = 0;
    uint64_t hud_digest = 0;
    uint32_t transient_events = 0;
    uint32_t audio_cues = 0;
    uint32_t notice_cues = 0;
    uint64_t event_digest = 0;
};

inline uint64_t combine_tick_event_digest(uint64_t tick, uint64_t transient_digest,
                                          uint64_t audio_digest, uint64_t notice_digest) {
    auto mix = [](uint64_t h, uint64_t v) {
        h ^= v;
        h *= 1099511628211ull;
        return h;
    };
    uint64_t h = 14695981039346656037ull;
    h = mix(h, tick);
    h = mix(h, transient_digest);
    h = mix(h, audio_digest);
    h = mix(h, notice_digest);
    return h;
}

struct BenchReplayRuntime {
    std::vector<BenchTickEventRow> event_log;
    struct PendingTick {
        uint64_t tick = 0;
        uint64_t sim_frame = 0;
        uint64_t snapshot_digest = 0;
        uint64_t hud_digest = 0;
        uint32_t transient_events = 0;
        uint64_t transient_digest = 0;
        uint64_t audio_cursor = 0;
        uint64_t notice_cursor = 0;
    };
    std::vector<PendingTick> pending_ticks;
    bool present_hold_done = false;
    bool local_click_probe_done = false;
    std::shared_ptr<void> present_latency;  // #1933: alamo::game::PresentLatencyTracker (lives for the App run)
    void reset() {
        event_log.clear();
        pending_ticks.clear();
        present_hold_done = false;
        local_click_probe_done = false;
    }
};

}  // namespace alamo::game
