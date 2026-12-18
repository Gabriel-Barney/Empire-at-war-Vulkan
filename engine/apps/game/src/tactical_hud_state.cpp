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

ui::DragBoxColors TacticalHudState::drag_colors(ui::Rgba8 color) {
    // #734 0x02ee40: alpha flickers by 0..0.12 per update [port: per frame, UI random only].
    drag_flicker_seed_ = drag_flicker_seed_ * 1664525u + 1013904223u;
    const float flicker = static_cast<float>(drag_flicker_seed_ >> 8) / 16777216.0f * ui::kDragBoxFlickerMax;
    return ui::drag_box_colors(color, flicker);
}

void TacticalHudState::hover(const sim::BattleReadView* space_battle, int32_t local_player, uint32_t hover, int32_t reticle,
                             const BattleObservers& observers) {
    const auto index = static_cast<size_t>(reticle);
    const HardPointRef hovered_ref = index < refs_.size() ? refs_[index] : HardPointRef{};
    hover_ship_ = hover;
    for (ui::HudUnit& u : units) u.hovered = hover != 0 && u.id == hover;
    hardpoints_.clear();
    refs_.clear();
    if (!space_battle || hover == 0) return;
    const auto& rv = *space_battle;
    const auto id = static_cast<tactical::combat::ObjectId>(hover);
    const uint32_t n = rv.hardpoint_count(id);
    if (n == 0) return;
    const tactical::combat::CombatData& cd = rv.combat_data();
    const uint32_t desc = rv.combat_desc_index(id);
    const int32_t owner = rv.combat_owner(id);
    const bool enemy = owner != local_player && rv.is_enemy(local_player, owner);
    ui::Vec3 pos = rv.combat_position(id);
    for (const ui::HudUnit& u : units)
        if (u.id == hover) pos = u.position;  // the interpolated draw position
    const ui::Vec3 facing = rv.combat_facing(id);
    for (uint32_t hp = 0; hp < n; ++hp) {
        if (!rv.hardpoint_targetable(id, hp)) continue;  // destroyed or not Is_Targetable (§1.2)
        const bool disabled = rv.hardpoint_disabled(id, hp);  // legacy docs/re/HARDPOINT_DISABLED.md: grey / Friendly_Disabled
        if (enemy && disabled) continue;                       // §1.2: no reticle for an enemy ship's disabled hard point
        ui::Vec3 offset{};
        if (desc < cd.units.size() && hp < cd.units[desc].hardpoints.size() && cd.units[desc].hardpoints[hp] < cd.hardpoints.size())
            offset = cd.hardpoints[cd.units[desc].hardpoints[hp]].attach_offset;
        const auto kind = static_cast<uint8_t>(rv.hardpoint_kind(id, hp));
        ui::HudHardPoint p;
        p.position = hardpoint_world(pos, facing, offset);
        p.type = hardpoint_type_name(kind);
        p.enemy = enemy;
        p.parent = hover;
        const float mx_hp = rv.hardpoint_max(id, hp);
        p.health = mx_hp > 0.0f ? std::clamp(rv.hardpoint_health(id, hp) / mx_hp, 0.0f, 1.0f) : 1.0f;
        p.disabled = disabled;
        p.repairing = !enemy && rv.hardpoint_repaired_by(id, hp, local_player);  // §1.3 blink: repaired by the local player
        p.tracked = hovered_ref.ship == hover && hovered_ref.index == hp;
        p.flash_start = observers.flash_start(hover, hp);
        hardpoints_.push_back(std::move(p));
        refs_.push_back({hover, hp, kind});
    }
}

void TacticalHudState::step(const sim::BattleReadView* battle, const galactic::GalacticSim* galaxy,
                            const objects::ObjectStore* store, TacticalHudView view, ui::TacticalHudFrame& frame,
                            std::vector<ui::HudObjective> objectives, const HudControlGroups& groups, HudCopySample* sample) {
    // ui3 t07 / #1214: SET_SANDBOX_OBJECTIVES (0x32bd10, 0x327e00) picks the primary land or space text.
    // [port] A skirmish without story objectives uses the attack text. The HUD numbers the lines.
    if (!objectives.empty()) objectives_ = std::move(objectives);
    else {
        objectives_.clear();
        if (view.standalone)
            objectives_.emplace_back().text_key = view.space ? "TEXT_TACTICAL_PRIMARY_SPACE_ATTACK" : "TEXT_TACTICAL_PRIMARY_LAND_ATTACK";
    }
    frame.hardpoints = hardpoints_;
    frame.objectives = objectives_;
    view.objectives_hidden = objectives_hidden_;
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
