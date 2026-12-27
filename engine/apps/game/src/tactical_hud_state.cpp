#include "alamo/game/tactical_hud_state.hpp"

#include <algorithm>
#include <chrono>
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

void TacticalHudState::hover(const sim::BattleReadView* space_battle, int32_t local_player, uint32_t ship, int32_t reticle,
                             const BattleObservers& observers, ui::TacticalHudFrame& frame) {
    live_points_.clear();
    if (!space_battle || ship == 0) return show_reticles({}, {}, {}, false, ship, reticle, observers, frame);
    read_reticle_hardpoints(*space_battle, ship, local_player, live_points_);
    const auto id = static_cast<sim::BattleReadView::ObjectId>(ship);
    const int32_t owner = space_battle->combat_owner(id);
    show_reticles(live_points_, space_battle->combat_position(id), space_battle->combat_facing(id),
                  owner != local_player && space_battle->is_enemy(local_player, owner), ship, reticle, observers, frame);
}

void TacticalHudState::hover(const PublishedPickView& published, uint32_t ship, int32_t reticle, const BattleObservers& observers,
                             ui::TacticalHudFrame& frame) {
    const PublishedPickObject* o = published.find(ship);
    if (!o) return show_reticles({}, {}, {}, false, ship, reticle, observers, frame);
    show_reticles(published.hardpoints_of(ship), {o->position.x, o->position.y, o->position.z}, {o->facing.x, o->facing.y, o->facing.z},
                  o->enemy_to_local, ship, reticle, observers, frame);
}

void TacticalHudState::show_reticles(std::span<const ReticleHardpoint> points, ui::Vec3 position, ui::Vec3 facing, bool enemy,
                                     uint32_t ship, int32_t reticle, const BattleObservers& observers,
                                     ui::TacticalHudFrame& frame) {
    const auto index = static_cast<size_t>(reticle);
    const HardPointRef hovered_ref = index < refs_.size() ? refs_[index] : HardPointRef{};
    hover_ship_ = ship;
    hardpoints_.clear();
    refs_.clear();
    for (ui::HudUnit& u : units) {
        u.hovered = ship != 0 && u.id == ship;
        if (u.hovered) position = u.position;  // the interpolated draw position
    }
    for (const ReticleHardpoint& from : points) {
        ui::HudHardPoint p;
        p.position = hardpoint_world(position, facing, from.offset);
        p.type = hardpoint_type_name(from.kind);
        p.enemy = enemy;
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
    frame.radar_neutral = [factions = info.owner_factions, neutral = info.neutral_faction](int32_t owner) {
        return owner < 0 || static_cast<size_t>(owner) >= factions.size() || factions[static_cast<size_t>(owner)] == neutral;
    };
    frame.radar_neutral_color = info.radar_neutral_color;
}

void TacticalHudState::step(const sim::BattleReadView* battle, const galactic::GalacticSim* galaxy,
                            const objects::ObjectStore* store, TacticalHudView view, ui::TacticalHudFrame& frame,
                            std::vector<ui::HudObjective> objectives, const HudControlGroups& groups, HudCopySample* sample) {
    // ui3 t07 / #1214: a story's objectives, SET_SANDBOX_OBJECTIVES' (0x32bd10, 0x327e00) too. A battle without any draws no
    // box (0x2fdef0 [H]): the sandbox plot belongs to a campaign's conflict, so a skirmish has none (#2247).
    frame.command_buttons.story_enabled = !objectives.empty();  // #2180
    objectives_ = std::move(objectives);
    frame.objectives = objectives_;
    view.objectives_hidden = objectives_hidden_;
    heroes = battle && store ? tactical_heroes(*battle, *store, view.local_player, view.hud_types, galaxy) : std::vector<HudHero>{};
    // #1058: first matching Ctrl+N in key order 1..9, 0. Skip empty groups in the per-unit lookup.
    groups_.clear();
    for (const uint8_t key : std::array<uint8_t, 10>{1, 2, 3, 4, 5, 6, 7, 8, 9, 0})
        if (!groups[key].empty()) groups_.emplace_back(static_cast<int8_t>(key), groups[key]);
    if (!groups_.empty())
        view.control_group = [this](uint32_t id) -> int8_t {
            for (const auto& [key, ids] : groups_)
                if (std::binary_search(ids.begin(), ids.end(), static_cast<objects::ObjectId>(id))) return key;
            return -1;
        };
    if (sample) {
        sample->matched = false;
        sample->ms = 0;
        sample->bytes = 0;
    }
    if (sample && battle) {
        const auto start = std::chrono::steady_clock::now();
        if (copy_.capture(sample->tick, *battle, store, view, units)) {
            sample->ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count();
            sample->bytes = copy_.allocated_bytes();
        }
    }
    feed_.fill(battle, galaxy, store, view, units, frame);
    if (sample && sample->verify && battle && view.consts)
        sample->matched = reader_.matches(copy_, units, frame, *view.consts);
}

}  // namespace alamo::game
