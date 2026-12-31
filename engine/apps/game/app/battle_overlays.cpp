#include "battle_overlays.hpp"

#include <algorithm>
#include <cmath>

#include "alamo/core/ascii.hpp"
#include "alamo/data/values.hpp"
#include "alamo/game/game_data.hpp"
#include "alamo/game/setup_drag.hpp"
#include "alamo/tactical/abilities/special_ability.hpp"
#include "alamo/ui/ground_tint.hpp"

namespace alamo::game {

namespace {

// A targeting overlay blob as the battle view draws it.
render::JamBlob jam_blob(const game::TargetBlob& t) {
    render::JamBlob b;
    b.center = {t.center.x, t.center.y, t.center.z};
    b.half_size = t.half_size;
    b.material = t.material;
    for (int i = 0; i < 4; ++i) b.color[i] = t.color[i];
    return b;
}

std::optional<render::JamBlob> jam_blob(const std::optional<game::TargetBlob>& t) {
    if (!t) return std::nullopt;
    return jam_blob(*t);
}

void prune_tint_surface(std::map<uint32_t, uint32_t>& tint_surface, std::vector<uint32_t>& live) {
    if (tint_surface.size() <= live.size()) return;
    std::sort(live.begin(), live.end());
    std::erase_if(tint_surface, [&live](const auto& kv) { return !std::binary_search(live.begin(), live.end(), kv.first); });
}

}  // namespace

size_t PublishedOverlayRadarBatch::retained_bytes() const {
    size_t n = sizeof(PublishedOverlayRadarBatch) + ability_lights.size() * sizeof(PublishedAbilityLightEvent) +
               shield_flash_victims.size() * sizeof(uint32_t) + ground_tints.size() * sizeof(PublishedGroundTintStatus);
    for (const PublishedGroundTintStatus& s : ground_tints) n += s.status.surface_icon.size();
#ifdef ALAMO_GAME_HAVE_CONTROLS
    n += radar.retained_bytes();
#endif
    return n;
}

void BattleOverlays::reset(const GameData& data) {
    *this = {};
    shield_flash_duration_ = data.db.constants().get_float("Shield_Flash_Duration", 0.1f);  // ledger: consumes GameConstants.Shield_Flash_Duration
    gui_flash_level_ = data.db.constants().get_float("GUI_Flash_Level", 3.0f);  // ledger: consumes GameConstants.GUI_Flash_Level
    // ledger: consumes GameConstants.GUI_Rapid_Flash_Duration
    gui_rapid_flash_duration_ = data.db.constants().get_float("GUI_Rapid_Flash_Duration", 0.1f);
    if (const auto v = data.db.constants().get("Shield_Flash_Scale")) {  // ledger: consumes GameConstants.Shield_Flash_Scale
        float c[3];
        if (data::parse_floats(*v, c, 3) == 3) std::copy(c, c + 3, shield_flash_color_);
    }
    region_types_.resize(data.types.size());
    surface_fx_types_.resize(data.types.size());
    for (size_t t = 0; t < data.types.size(); ++t) {
        const auto ti = static_cast<objects::TypeIndex>(t);
        surface_fx_types_[t] = ascii_trim(data.types.get_string(ti, "SurfaceFX_Name")).empty() ? 0 : 1;
        // ledger: consumes GameObjectType.Reinforcement_Region_Blob_Name
        region_types_[t].first = std::string(ascii_trim(data.types.get_string(ti, "Reinforcement_Region_Blob_Name")));
        if (!region_types_[t].first.empty()) region_types_[t].second = data.types.get_float(ti, "Reinforcement_Enabling_Radius");
    }
}

void BattleOverlays::rapid_flash(uint32_t id, double now) {
    if (!(gui_rapid_flash_duration_ > 0.0f)) return;
    render::LightPulse p;
    p.type = 1;
    p.c1[0] = p.c1[1] = p.c1[2] = 1.0f + gui_flash_level_;
    p.duration = gui_rapid_flash_duration_;
    p.repeats = 3;
    set_light_pulse(id, p, now);
}

void BattleOverlays::on_local_order(const commands::EventData& ev, double now) {
    if (ev.type() != commands::EventType::Select) return;
    for (const uint32_t id : ev.ids("ids")) rapid_flash(id, now);
}


void BattleOverlays::effects(const sim::BattleReadView& rv, double now) {
    const auto to_pulse = [](const tactical::abilities::LightEffectDesc& l) {
        render::LightPulse p;
        p.type = l.type;
        std::copy(l.color, l.color + 3, p.c1);
        std::copy(l.color2, l.color2 + 3, p.c2);
        p.duration = l.duration;
        p.pulses = l.pulses;
        return p;
    };
    for (const tactical::abilities::AbilityActivation& a : rv.ability_activations()) {
        if (a.serial <= pulse_activation_seen_) continue;
        pulse_activation_seen_ = a.serial;
        const tactical::abilities::SpecialAbilityDesc* d = rv.special_desc(a.special);
        if (!d) continue;
        (void)render::start_light_pulse(frame_.pulses, static_cast<uint32_t>(a.id), to_pulse(d->owner_light), now);
        if (a.target != tactical::abilities::kNoObject)
            (void)render::start_light_pulse(frame_.pulses, static_cast<uint32_t>(a.target), to_pulse(d->target_light), now);
    }
    for (const tactical::combat::DamageEvent& dmg : rv.damage_events())
        if (dmg.absorbed > 0.0f && dmg.hardpoint != tactical::combat::kHardpointBaseShieldDome) {
            render::LightPulse p;
            p.type = 1;  // Color_Flash
            std::copy(shield_flash_color_, shield_flash_color_ + 3, p.c1);
            p.duration = shield_flash_duration_;
            (void)render::start_light_pulse(frame_.pulses, static_cast<uint32_t>(dmg.victim), p, now);
        }
}

void BattleOverlays::effects(std::span<const PublishedAbilityLightEvent> ability_lights,
                             std::span<const uint32_t> shield_flashes, double now) {
    for (const PublishedAbilityLightEvent& a : ability_lights) {
        if (a.serial <= pulse_activation_seen_) continue;
        pulse_activation_seen_ = a.serial;
        (void)render::start_light_pulse(frame_.pulses, a.owner_id, a.owner_pulse, now);
        if (a.target_id != 0) (void)render::start_light_pulse(frame_.pulses, a.target_id, a.target_pulse, now);
    }
    for (const uint32_t victim : shield_flashes) {
        render::LightPulse p;
        p.type = 1;  // Color_Flash
        std::copy(shield_flash_color_, shield_flash_color_ + 3, p.c1);
        p.duration = shield_flash_duration_;
        (void)render::start_light_pulse(frame_.pulses, victim, p, now);
    }
}

void BattleOverlays::setup_tint(uint32_t unit, bool valid, const ui::HudConstants& hud, double now) {
    // #1281 the invalid-drag tint (0x3bd840 / 0x3bded0; 0x3bf660 clears it at the drag's end) [port: on the unit where
    // it stands, as the drag has no preview]
    const game::SetupTintStep ts = game::setup_drag_tint(setup_tinted_, unit, valid);
    if (ts.clear) frame_.pulses.erase(ts.clear);
    if (ts.start) {
        render::LightPulse p;
        p.type = 1;  // Color_Flash
        p.c1[0] = hud.setup_invalid_drag_color.r / 255.0f;
        p.c1[1] = hud.setup_invalid_drag_color.g / 255.0f;
        p.c1[2] = hud.setup_invalid_drag_color.b / 255.0f;
        p.duration = game::kSetupTintDuration;
        set_light_pulse(ts.start, p, now);
    }
    setup_tinted_ = ts.tinted;
}

void BattleOverlays::ground_tints(const sim::BattleReadView& rv, std::span<const render::SnapshotObject> objs,
                                  const ui::HudConstants& hud, double now) {
    std::vector<uint32_t> live;
    live.reserve(objs.size());
    for (const auto& o : objs) {
        if (o.type >= surface_fx_types_.size() || !surface_fx_types_[o.type] || (o.flags & render::kSnapDying)) continue;
        const uint32_t id = static_cast<uint32_t>(o.id);
        live.push_back(id);
        ground_tint(id, rv.unit_hud_status(o.id), hud, now);
    }
    prune_tint_surface(tint_surface_, live);
}

void BattleOverlays::ground_tints(std::span<const PublishedGroundTintStatus> statuses, const ui::HudConstants& hud, double now) {
    std::vector<uint32_t> live;
    live.reserve(statuses.size());
    for (const PublishedGroundTintStatus& s : statuses) {
        live.push_back(s.id);
        ground_tint(s.id, s.status, hud, now);
    }
    prune_tint_surface(tint_surface_, live);
}

void BattleOverlays::ground_tint(uint32_t id, const sim::BattleReadView::UnitHudStatus& s, const ui::HudConstants& hud, double now) {
    const auto tint_of = [&hud](ui::GroundTint t) -> const ui::Rgba8* {
        switch (t) {
            case ui::GroundTint::Good: return &hud.good_ground_tint;
            case ui::GroundTint::High: return &hud.high_ground_tint;
            case ui::GroundTint::Slow: return &hud.slow_ground_tint;
            case ui::GroundTint::Lava: return &hud.lava_ground_tint;
            case ui::GroundTint::Infantry: return &hud.infantry_ground_tint;
            default: return nullptr;
        }
    };
    // the status icon's branch test (surface_status_icon): it changed the string, and on infantry ground it set one
    const bool set = !s.surface_icon_keep && (s.surface == 16 ? !s.surface_icon.empty() : ui::ground_tint_of(s.surface) != ui::GroundTint::None);
    const auto it = tint_surface_.try_emplace(id, 0u).first;
    const ui::GroundTintAction a = ui::ground_tint_step(it->second, s.surface, set, light_pulse_type(id, now));
    it->second = s.surface;
    if (a.clear) frame_.pulses.erase(id);
    if (const ui::Rgba8* c = tint_of(a.start)) {
        render::LightPulse p;
        p.type = 5;  // Continuous_Smooth_Pulse, 1.0 s (0x5f0330)
        p.c1[0] = c->r / 255.0f;
        p.c1[1] = c->g / 255.0f;
        p.c1[2] = c->b / 255.0f;
        p.duration = 1.0f;
        set_light_pulse(id, p, now);
    }
}

void BattleOverlays::regions(const std::function<bool(int32_t)>& is_enemy, std::span<const render::SnapshotObject> objs,
                             int32_t me, bool land, bool list_open, bool placing, double now) {
    if (!is_enemy) {
        region_blobs_.clear();
        return;
    }
    std::vector<ui::ReinforceRegionPoint> pts;
    for (const render::SnapshotObject& o : objs) {
        if (o.type >= region_types_.size() || region_types_[o.type].first.empty() ||
            (o.flags & (render::kSnapDying | render::kSnapDeathClone | render::kSnapCorpse)) != 0)
            continue;
        ui::ReinforceRegionPoint p;
        p.id = static_cast<uint32_t>(o.id);
        p.position = {o.position.x, o.position.y, o.position.z};
        p.material = region_types_[o.type].first;
        p.radius = region_types_[o.type].second;
        p.allied = me >= 0 && o.owner >= 0 && (o.owner == me || !is_enemy(o.owner));  // 0x39a230
        pts.push_back(std::move(p));
    }
    ui::ReinforceRegionStep step = reinforce_regions_.update(pts, land, list_open, placing);
    render::LightPulse pulse;
    pulse.type = 5;  // Continuous_Smooth_Pulse
    pulse.c1[0] = pulse.c1[1] = pulse.c1[2] = ui::kReinforceRegionPulseColor;
    pulse.duration = ui::kReinforceRegionPulseSeconds;
    for (const uint32_t id : step.start) set_light_pulse(id, pulse, now);
    for (const uint32_t id : step.stop) frame_.pulses.erase(id);
    region_blobs_ = std::move(step.blobs);
}

void BattleOverlays::waypoints(ui::TacticalHudFrame& hf, bool draw_world) {
    // #319 (legacy docs/re/UI.md 1.5): the waypoint lines are WaypointLineSubClass objects in the 3D scene; the battle view
    // draws them with the beams when it can, and the HUD keeps only the [port] unit path lines (width_px > 0).
    hud_waypoints_.clear();
    frame_.paths.clear();
    if (draw_world) {
        for (const ui::HudWaypointLine& l : hf.waypoints) (l.width_px > 0.0f ? hud_waypoints_ : frame_.paths).push_back(l);
        hf.waypoints = hud_waypoints_;
    }
}

const BattleOverlayFrame& BattleOverlays::frame(const TacticalTargeting& targeting, const ui::HudConstants& hud,
                                                 BattleOverlayInput in, double now) {
    frame_.now = now;
    const float one[3] = {1, 1, 1};
    float scratch[3];
    std::erase_if(frame_.pulses, [&](const auto& kv) { return !render::light_pulse_rgb(kv.second, now, one, scratch); });
    frame_.waypoint_texture = hud.waypoint_texture;
    frame_.blobs.clear();
    frame_.heal_selection.clear();
    if (in.battle && in.selection_visible) {
        frame_.blobs.assign(in.circles.begin(), in.circles.end());
        frame_.blobs.insert(frame_.blobs.end(), region_blobs_.begin(), region_blobs_.end());
        frame_.heal_selection = std::move(in.selection);
    }
    frame_.space_reinforcement = in.battle && in.space &&
        ui::space_reinforce_overlay_shown(hud.space_reinforce_feedback_only_while_dragging, in.list_open,
                                         targeting.picks().is(WorldPick::Reinforcement));
    frame_.preview.reset();
    frame_.rings.clear();
    frame_.drop_models.clear();
    if (in.battle) {
        for (const DropUnit& u : targeting.drop_units()) {
            const float yaw = u.yaw_deg * 0.017453292f;
            frame_.drop_models.push_back({u.type, u.owner, u.position, {std::cos(yaw), std::sin(yaw), 0.0f}, {u.light[0], u.light[1], u.light[2], 1.0f}});
        }
        frame_.preview = jam_blob(targeting.picks().strike() ? targeting.strike_blob() : targeting.drop_blob());
        for (const auto& ring : targeting.rings()) frame_.rings.push_back(jam_blob(ring));
    }
    return frame_;
}

// #731 (0x3a8bd0 sets the mode directly): start `p` on `id` replacing any running effect / clear the effect (mode 0).
void BattleOverlays::set_light_pulse(uint32_t id, render::LightPulse p, double now) {
    if (id == 0) return;
    p.start = now;
    frame_.pulses[id] = p;
}
// The type of the light effect running on `id` at wall time `now` (0 none; record +8 of 0x3a8bd0).
uint8_t BattleOverlays::light_pulse_type(uint32_t id, double now) const {
    const auto it = frame_.pulses.find(id);
    if (it == frame_.pulses.end()) return 0;
    const float one[3] = {1.0f, 1.0f, 1.0f};
    float scratch[3];
    return render::light_pulse_rgb(it->second, now, one, scratch) ? static_cast<uint8_t>(it->second.type) : uint8_t{0};
}

}  // namespace alamo::game
