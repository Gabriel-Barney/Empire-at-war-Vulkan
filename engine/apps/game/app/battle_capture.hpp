// #1905 (03): extracted battle snapshot producer (fill + timing + optional copied HUD -> SnapshotExchange).
// Runs strictly on the simulation owner's JobSystem (never GpuCore::js) and pins immutable versions of
// SnapshotTypeTable and BeamStyleTable into every PublishedSnapshot.
#pragma once
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

#include "alamo/game/battle_fx.hpp"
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

namespace alamo::game {

struct BattleCaptureConfig {
    std::shared_ptr<const render::SnapshotTypeTable> table;
    std::shared_ptr<const render::BeamStyleTable> beam_styles;
    const objects::GameObjectTypes* types = nullptr;
    int32_t local_player = 0;
    bool space = true;
    uint64_t generation = 1;
    uint64_t mode_instance = 1;
    std::string status_bones = "B_HEAD, Turret_00, B_Turret_00, B_Turret, B_Turret_Base, ROOT";
    render::TargetPoseConstants target_poses;
};

struct BattleCaptureInput {
    bool fog_reinforce = false;
    bool fog_master = true;
    bool fog_distance = true;
    bool fow_render_hidden = false;
    bool discontinuity = false;
    uint64_t completed_ns = 0;
#ifdef ALAMO_GAME_HAVE_CONTROLS
    const TacticalHudView* hud_view = nullptr;
    std::span<const ui::HudUnit> hud_drawn;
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
    std::shared_ptr<const render::PublishedSnapshot> snapshot;
    std::vector<render::SnapshotEvent> events;  // #1911 (04b): ordered per-tick events committed on publish
};

class BattleCapture {
public:
    explicit BattleCapture(BattleCaptureConfig cfg);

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

private:
    std::vector<render::SnapshotEffect> lob_chargeup_effects(const sim::BattleReadView& rv,
                                                             const render::SnapshotTypeTable& table);

    mutable std::mutex cfg_mutex_;
    std::shared_ptr<const render::SnapshotTypeTable> table_;
    std::shared_ptr<const render::BeamStyleTable> beam_styles_;
    const objects::GameObjectTypes* types_ = nullptr;
    std::vector<float> pick_radii_;
    int32_t local_player_ = 0;
    bool space_ = true;
    uint64_t generation_ = 1;
    uint64_t mode_instance_ = 1;
    std::string status_bones_;
    render::TargetPoseConstants target_poses_;

    // Producer-owned incremental state (never read directly by presentation).
    std::vector<TswCue> lob_chargeups_;
    render::AbilityFxTracker ability_fx_;
    std::shared_ptr<const render::SimSnapshot> prev_snapshot_;
    uint64_t prior_completed_ns_ = 0;
#ifdef ALAMO_GAME_HAVE_CONTROLS
    TacticalHudCopy hud_scratch_;
    std::shared_ptr<const TacticalHudCopy> last_hud_;
#endif
};

// Typed accessor for the copied HUD values published inside PublishedSnapshot::hud_payload.
inline std::shared_ptr<const TacticalHudCopy> published_hud_copy(const render::PublishedSnapshot& pub) {
    return std::static_pointer_cast<const TacticalHudCopy>(pub.hud_payload);
}

// #1914 (05c): typed accessor for copied tactical order-feedback facts published alongside the snapshot.
inline std::shared_ptr<const CopiedOrderFacts> published_order_facts(const render::PublishedSnapshot& pub) {
    return std::static_pointer_cast<const CopiedOrderFacts>(pub.order_facts_payload);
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

}  // namespace alamo::game