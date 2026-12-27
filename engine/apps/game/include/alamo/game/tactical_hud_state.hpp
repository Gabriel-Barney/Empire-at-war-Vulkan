#pragma once

#include <array>
#include <span>
#include <utility>
#include <vector>

#include "alamo/game/battle_input.hpp"
#include "alamo/game/tactical_hud_feed.hpp"
#include "alamo/game/world_pick.hpp"
#include "alamo/ui/camera.hpp"

namespace alamo::data {
struct GameConstants;
}

namespace alamo::game {

class BattleObservers;

// Loaded once with the UI. The move feedback tables are indexed by AckEffect and AckRadar.
struct TacticalHudConfig {
    ui::ReticleTable reticles;
    std::array<std::string, 4> ack_fx;
    std::array<std::string, 3> ack_radar;
    float ack_scale_land = 1.0f, ack_scale_space = 5.0f;
    float beacon_delay_s = 5.0f;

    void load(const data::GameConstants& gc);
};

// Smoke diagnostics cover the whole run, including battles that have already ended.
struct TacticalHudTotals {
    uint64_t reticle_orders = 0, reticle_frames = 0, buy_bar_hidden = 0;
    uint64_t move_acks = 0, move_ack_kills = 0, move_acks_drawn = 0;
    uint64_t reinforce_drops = 0;
};

struct HardPointRef {
    uint32_t ship = 0, index = 0;
    uint8_t kind = 0;
};

using HudControlGroups = std::array<std::span<const objects::ObjectId>, 10>;

struct HudCopySample {
    uint64_t tick = 0;
    bool verify = false;
    bool matched = false;
    float ms = 0;
    size_t bytes = 0;
};

// The part of a HUD frame that needs only the camera, the same whether the battle is live or published by its own thread.
ui::TacticalHudFrame begin_hud_frame(const ui::TacticalCameraController& camera, const ui::CameraParams& params, uint32_t width,
                                     uint32_t height);

// One battle's HUD. The frame borrows storage until the next step. The caller keeps
// the read view and the selection alive through TacticalHud::build.
class TacticalHudState {
public:
    // The cursor hits a reticle from the previous frame, before this frame rebuilds the list and draws it. The ship's hard
    // points come from the battle, or from the tick on screen when the simulation has its own thread.
    void hover(const sim::BattleReadView* space_battle, int32_t local_player, uint32_t ship, int32_t reticle,
               const BattleObservers& observers, ui::TacticalHudFrame& frame);
    void hover(const PublishedPickView& published, uint32_t ship, int32_t reticle, const BattleObservers& observers,
               ui::TacticalHudFrame& frame);
    uint32_t hover_ship() const { return hover_ship_; }
    std::span<const ui::HudHardPoint> hardpoints() const { return hardpoints_; }
    HardPointRef hardpoint_ref(size_t index) const { return refs_[index]; }

    void toggle_objectives() { objectives_hidden_ = !objectives_hidden_; }
    void show_objectives(bool show) { objectives_hidden_ = !show; }
    bool objectives_hidden() const { return objectives_hidden_; }
    // The frame borrows the copy, faction table and reader until the HUD is drawn.
    void assemble(const TacticalHudCopy& copy, const ui::HudConstants& constants, const TacticalHudStaticInfo& info,
                  ui::TacticalHudFrame& frame);
    const TacticalHudReader& reader() const { return reader_; }
    void step(const sim::BattleReadView* battle, const galactic::GalacticSim* galaxy, const objects::ObjectStore* store,
              TacticalHudView view, ui::TacticalHudFrame& frame, std::vector<ui::HudObjective> objectives = {},
              const HudControlGroups& groups = {}, HudCopySample* sample = nullptr);

    // Both action planning and drawing consume the same ascending-id snapshot format.
    template<class Snapshot>
    std::span<const HudObject> objects(const Snapshot& drawn) {
        objects_.clear();
        objects_.reserve(drawn.size());
        for (const auto& o : drawn)
            objects_.push_back({static_cast<uint32_t>(o.id), static_cast<uint32_t>(o.type), o.owner, o.position});
        return objects_;
    }

    ui::DragBoxColors drag_colors(ui::Rgba8 color);
    double since_beacon(double now) const { return now - beacon_last_s_; }
    void placed_beacon(double now) { beacon_last_s_ = now; }
    BattleInput input;
    std::vector<ui::HudUnit> units;
    std::vector<HudHero> heroes;  // of both hero bars, drawn by the panels after this HUD (#2282)
    const TacticalHudFeed& feed() const { return feed_; }

private:
    void show_reticles(std::span<const ReticleHardpoint> points, ui::Vec3 position, ui::Vec3 facing, bool enemy, uint32_t ship,
                       int32_t reticle, const BattleObservers& observers, ui::TacticalHudFrame& frame);
    std::vector<HudObject> objects_;
    uint32_t drag_flicker_seed_ = 1;
    double beacon_last_s_ = -1.0e30;
    uint32_t hover_ship_ = 0;
    std::vector<ui::HudHardPoint> hardpoints_;
    std::vector<HardPointRef> refs_;
    std::vector<ReticleHardpoint> live_points_;
    TacticalHudFeed feed_;
    TacticalHudCopy copy_;
    TacticalHudReader reader_;
    std::vector<std::pair<int8_t, std::span<const objects::ObjectId>>> groups_;
    bool objectives_hidden_ = false;
    std::vector<ui::HudObjective> objectives_;
};

}  // namespace alamo::game
