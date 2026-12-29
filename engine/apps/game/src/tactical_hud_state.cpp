#include "alamo/game/tactical_hud_state.hpp"

#include <algorithm>
#include <utility>

#include "alamo/data/game_database.hpp"
#include "alamo/game/battle_observers.hpp"
#include "alamo/game/hud_feeds.hpp"

namespace alamo::game {

void TacticalHudConfig::load(const data::GameConstants& gc) {
    // P1 move acknowledgement constants (legacy docs/re/P1_DOUBLE_CLICK_MOVE.md §2.3 / §5)
    for (size_t i = 0; i < ack_fx.size(); ++i)
        if (const auto v = gc.get(ui::ack_effect_constant(static_cast<ui::AckEffect>(i)))) ack_fx[i] = std::string(*v);
    for (size_t i = 0; i < ack_radar.size(); ++i)
        if (const auto v = gc.get(ui::ack_radar_constant(static_cast<ui::AckRadar>(i)))) ack_radar[i] = std::string(*v);
    ack_scale_land = gc.get_float("GUI_Move_Acknowledge_Scale_Land", ack_scale_land);
    ack_scale_space = gc.get_float("GUI_Move_Acknowledge_Scale_Space", ack_scale_space);
    beacon_delay_s = gc.get_float("BeaconPlaceDelay", 5000.0f) / 1000.0f;
    if (gc.element) reticles.parse(gc.element);  // HUD_GAPS §1.5: reticle textures from the already parsed root
}

ui::TacticalHudFrame begin_hud_frame(const ui::TacticalCameraController& camera, const ui::CameraParams& params, uint32_t width,
                                     uint32_t height) {
    ui::TacticalHudFrame frame;
    frame.world.view = ui::make_view(params, width, height);
    frame.world.overview = ui::overview_hides_interface(camera);
    return frame;
}

ui::DragBoxColors TacticalHudState::drag_colors(ui::Rgba8 color) {
    // #734 0x02ee40: alpha flickers by 0..0.12 per update [port: per frame, UI random only].
    drag_flicker_seed_ = drag_flicker_seed_ * 1664525u + 1013904223u;
    const float flicker = static_cast<float>(drag_flicker_seed_ >> 8) / 16777216.0f * ui::kDragBoxFlickerMax;
    return ui::drag_box_colors(color, flicker);
}

void TacticalHudState::hover(const PublishedPickView& published, uint32_t ship, int32_t reticle, const BattleObservers& observers,
                             ui::TacticalHudFrame& frame) {
    const auto index = static_cast<size_t>(reticle);
    const HardPointRef hovered_ref = index < refs_.size() ? refs_[index] : HardPointRef{};
    hover_ship_ = ship;
    hardpoints_.clear();
    refs_.clear();
    const ui::HudUnit* drawn = nullptr;
    for (ui::HudUnit& u : units) {
        u.hovered = ship != 0 && u.id == ship;
        if (u.hovered) drawn = &u;
    }
    frame.hardpoints = {};
    const PublishedPickObject* o = published.find(ship);
    if (!o) return;
    const ui::Vec3 position = drawn ? drawn->position : ui::Vec3{o->position.x, o->position.y, o->position.z};  // as interpolated
    const ui::Vec3 facing{o->facing.x, o->facing.y, o->facing.z};
    for (const ReticleHardpoint& from : published.hardpoints_of(ship)) {
        ui::HudHardPoint p;
        p.position = hardpoint_world(position, facing, from.offset);
        p.type = hardpoint_type_name(from.kind);
        p.enemy = o->enemy_to_local;
        p.parent = ship;
        p.health = from.health;
        p.disabled = from.disabled;
        p.repairing = from.repairing;
        p.tracked = hovered_ref.ship == ship && hovered_ref.index == from.index;
        p.flash_start = observers.flash_start(ship, from.index);
        hardpoints_.push_back(std::move(p));
        refs_.push_back({ship, from.index, from.kind});
    }
    frame.hardpoints = hardpoints_;
}

void TacticalHudState::assemble(const TacticalHudCopy& copy, const ui::HudConstants& constants, const TacticalHudStaticInfo& info,
                                ui::TacticalHudFrame& frame) {
    reader_.fill_full(copy, constants, info, units, frame);
    frame.objectives_hidden = objectives_hidden_;
    if (info.bribe_target) frame.bribe_cost = static_cast<int32_t>(copy.bribe_cost(info.bribe_target));
    heroes.assign(copy.heroes().begin(), copy.heroes().end());
    // #1069 (0x35b4d0 [H]): a neutral owner's radar icons take the Neutral faction's <Color> (FoC 100, 100, 100).
    frame.radar_neutral = [factions = info.owner_factions, neutral = info.neutral_faction](int32_t owner) {
        return owner < 0 || static_cast<size_t>(owner) >= factions.size() || factions[static_cast<size_t>(owner)] == neutral;
    };
    frame.radar_neutral_color = info.radar_neutral_color;
}

}  // namespace alamo::game
