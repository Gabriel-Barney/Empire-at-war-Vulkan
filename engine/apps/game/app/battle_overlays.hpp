// #1514 Battle overlay state. Simulation ticks advance the effects, HUD builds supply the next
// frame's regions and paths, and frame() joins them with the selection and current world pick.
#pragma once

#include <functional>
#include <map>
#include <span>

#include "alamo/commands/command.hpp"
#include "alamo/game/radar_feed.hpp"
#include "alamo/game/tactical_targeting.hpp"
#include "alamo/render/battle_frame.hpp"
#include "alamo/render/jam_fx.hpp"
#include "alamo/render/light_pulse.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/ui/hud_world.hpp"
#include "alamo/ui/tactical_hud.hpp"

namespace alamo::game {

struct GameData;

// #1934: immutable per-tick overlay & radar payload published from the simulation owner (zero live BattleReadView reads).
struct PublishedAbilityLightEvent {
    uint32_t serial = 0;
    uint32_t owner_id = 0;
    render::LightPulse owner_pulse;
    uint32_t target_id = 0;
    render::LightPulse target_pulse;
};

struct PublishedGroundTintStatus {
    uint32_t id = 0;
    sim::BattleReadView::UnitHudStatus status;
};

struct PublishedOverlayRadarBatch {
    std::vector<PublishedAbilityLightEvent> ability_lights;
    std::vector<uint32_t> shield_flash_victims;
    std::vector<PublishedGroundTintStatus> ground_tints;
#ifdef ALAMO_GAME_HAVE_CONTROLS
    PublishedRadarTickBatch radar;
#endif
    size_t retained_bytes() const;
};

struct BattleOverlayInput {
    bool battle = false, space = false, selection_visible = false, list_open = false;
    std::span<const ui::SelectionBlob> circles{};
    std::vector<uint32_t> selection{};
};

struct BattleOverlayFrame {
    double now = 0;
    bool space_reinforcement = false;
    std::vector<ui::SelectionBlob> blobs;
    std::vector<uint32_t> heal_selection;
    std::optional<render::JamBlob> preview;
    std::vector<render::ModelPreview> drop_models;
    std::vector<render::JamBlob> rings;
    std::map<uint64_t, render::LightPulse> pulses;
    std::string waypoint_texture;
    std::vector<ui::HudWaypointLine> paths;
};

class BattleOverlays {
public:
    void reset(const GameData& data);
    void effects(const sim::BattleReadView& rv, double now);
    void effects(std::span<const PublishedAbilityLightEvent> ability_lights, std::span<const uint32_t> shield_flashes, double now);
    void ground_tints(const sim::BattleReadView& rv, std::span<const render::SnapshotObject> objects,
                      const ui::HudConstants& hud, double now);
    void ground_tints(std::span<const PublishedGroundTintStatus> statuses, const ui::HudConstants& hud, double now);
    void ground_tint(uint32_t id, const sim::BattleReadView::UnitHudStatus& status, const ui::HudConstants& hud, double now);
    void setup_tint(uint32_t unit, bool valid, const ui::HudConstants& hud, double now);
    void rapid_flash(uint32_t id, double now);
    // #1914 (05c): immediate local overlay feedback on the input frame (rapid flash on Select in click order; never replayed on ack).
    void on_local_order(const commands::EventData& ev, double now);
    void regions(const sim::BattleReadView* view, std::span<const render::SnapshotObject> objs, int32_t me,
                 bool land, bool list_open, bool placing, double now);
    void regions(const std::function<bool(int32_t)>& is_enemy, std::span<const render::SnapshotObject> objs, int32_t me,
                 bool land, bool list_open, bool placing, double now);
    bool has_pulse(uint32_t id, double now) const { return light_pulse_type(id, now) != 0; }
    void waypoints(ui::TacticalHudFrame& hud, bool draw_world);
    const BattleOverlayFrame& frame(const TacticalTargeting& targeting, const ui::HudConstants& hud, BattleOverlayInput in, double now);

private:
    BattleOverlayFrame frame_;
    void set_light_pulse(uint32_t id, render::LightPulse p, double now);
    uint8_t light_pulse_type(uint32_t id, double now) const;
    std::vector<ui::HudWaypointLine> hud_waypoints_;
    uint32_t pulse_activation_seen_ = 0;  // the last AbilityActivation serial turned into light effects
    uint32_t setup_tinted_ = 0;                      // #1281 the unit carrying the invalid-drag tint (0 none)
    // #731 the reinforcement-point region rings (ui::ReinforceRegions, docs/re/REINFORCE_REGION.md): this frame's rings,
    // drawn with the selection circles.
    ui::ReinforceRegions reinforce_regions_;
    std::vector<ui::SelectionBlob> region_blobs_;
    std::vector<std::pair<std::string, float>> region_types_;  // per type: Reinforcement_Region_Blob_Name, _Enabling_Radius
    // #731 the ground colour tints (ui/ground_tint.hpp): per unit the surface last seen; per type whether it names SurfaceFX.
    std::map<uint32_t, uint32_t> tint_surface_;
    std::vector<uint8_t> surface_fx_types_;
    float shield_flash_duration_ = 0.1f;              // GameConstants Shield_Flash_Duration
    float gui_flash_level_ = 3.0f, gui_rapid_flash_duration_ = 0.1f;  // GUI_Flash_Level / GUI_Rapid_Flash_Duration
    float shield_flash_color_[3] = {1.0f, 1.1f, 1.25f};  // GameConstants Shield_Flash_Scale
};

}  // namespace alamo::game
