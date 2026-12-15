// #1511 the tactical targeting module (tactical_targeting.hpp).
#include "alamo/game/tactical_targeting.hpp"

#include "alamo/game/hud_feeds.hpp"
#include "alamo/core/ascii.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/ui/picking.hpp"

namespace alamo::game {

namespace {

bool ground_point(const TargetingInput& in, ui::Vec3& gp) {
    // The ground point under the cursor: the terrain is not flat, so re-intersect at the height found.
    bool have = false;
    if (in.ground_height) {
        float gh = 0.0f;
        for (int i = 0; i < 4; ++i) {
            have = ui::ray_plane_z(in.ray, gh, gp);
            if (!have) break;
            gh = in.ground_height(gp.x, gp.y);
        }
        if (have) gp.z = gh;
    }
    return have;
}

void tint(TargetBlob& blob, ui::Rgba8 color) {
    blob.color[0] = color.r / 255.0f;
    blob.color[1] = color.g / 255.0f;
    blob.color[2] = color.b / 255.0f;
    blob.color[3] = color.a / 255.0f;
}

bool strike_pick(WorldPick p) { return p == WorldPick::BombingRun || p == WorldPick::Bombardment; }

// The type whose SFX a strike pick plays: the bomber type / the bombarding ship type (objects::kNone: none).
objects::TypeIndex striking_type(const TargetingContext& ctx, bool bombard) {
    if (!ctx.view) return objects::kNone;
    return bombard ? ctx.view->bombardment_ship_type(ctx.player) : ctx.view->bombing_run_bomber_type(ctx.player);
}

void type_cue(TargetingResult& r, objects::TypeIndex type, std::string_view tag) {
    if (type != objects::kNone) r.cues.push_back({TargetingCue::Kind::TypeSfx, type, tag});
}

void strike_cancel_cue(TargetingResult& r, bool bombard) {
    r.cues.push_back({TargetingCue::Kind::FactionSfx, objects::kNone,
                      bombard ? "SFXEvent_Bombard_Cancelled" : "SFXEvent_Bombing_Run_Cancelled"});
}

// Still ready: the bombing run's 0x312570 `ready` (controls not locked, the local run available); the bombardment's
// switch shown (0x528a10). [port] Retail keeps the bombardment's +0x2ae6 until a click or a cancel; the port ends the
// pick silently once the switch is gone. Neither strike runs in space.
bool strike_ready(const TargetingContext& ctx, bool bombard) {
    if (ctx.space || !ctx.view) return false;
    return bombard ? ctx.view->bombardment_shown(ctx.player)
                   : !ctx.controls_locked && ctx.view->bombing_run_available(ctx.player);
}

}  // namespace

TargetingResult TacticalTargeting::toggle_strike(WorldPick strike, const TargetingContext& ctx) {
    TargetingResult r;
    if (!strike_pick(strike)) return r;
    const bool bombard = strike == WorldPick::Bombardment;
    if (picks_.is(strike)) {  // on -> off: the cancel
        picks_.end(strike);
        strike_blob_.reset();
        strike_cancel_cue(r, bombard);
        return r;
    }
    if (!ctx.view) return r;
    picks_.begin(strike);  // one pick at a time: ends the running one silently
    type_cue(r, striking_type(ctx, bombard), "SFXEvent_Bomb_Run_Select_Target");
    return r;
}

TargetingResult TacticalTargeting::escape(WorldPick* ended) {
    TargetingResult r;
    const WorldPick p = picks_.escape();
    if (p == WorldPick::Reinforcement) drop_blob_.reset();
    if (strike_pick(p)) {
        strike_blob_.reset();
        strike_cancel_cue(r, p == WorldPick::Bombardment);
    }
    if (ended) *ended = p;
    return r;
}

TargetingResult TacticalTargeting::update_strike(const TargetingContext& ctx, const TargetingInput& in) {
    TargetingResult r;
    strike_blob_.reset();
    for (const WorldPick p : {WorldPick::BombingRun, WorldPick::Bombardment})
        if (picks_.is(p) && !strike_ready(ctx, p == WorldPick::Bombardment)) picks_.end(p);  // not ready: silent
    if (!picks_.strike() || in.world_blocked) return r;
    const bool bombard = picks_.is(WorldPick::Bombardment);
    const WorldPick pick = bombard ? WorldPick::Bombardment : WorldPick::BombingRun;

    ui::Vec3 gp{};
    const bool have = ground_point(in, gp);
    const Vec3 at{gp.x, gp.y, gp.z};
    const bool valid = have && (bombard ? ctx.view->bombardment_target_valid(ctx.player, at)
                                        : ctx.view->bombing_run_target_valid(ctx.player, at));
    const PickResult result = picks_.click(pick, in.click, valid);
    if (result == PickResult::Cancelled) {
        strike_cancel_cue(r, bombard);
    } else if (in.click == PickClick::Confirm) {
        r.click_used = true;  // the left click is consumed either way: no order, no drag box
        if (result == PickResult::Confirmed) {
            commands::EventData ev(bombard ? commands::EventType::PlanetaryBombard : commands::EventType::BombingRun);
            ev.set_f("x", gp.x).set_f("y", gp.y).set_f("z", gp.z);
            r.commands.push_back(std::move(ev));
            type_cue(r, striking_type(ctx, bombard), bombard ? "SFXEvent_Bombard_Incoming" : "SFXEvent_Bomb_Run_Incoming");
        } else if (have) {
            r.cues.push_back({TargetingCue::Kind::Negative, objects::kNone, {}});
        }
    }
    if (picks_.is(pick) && have && ctx.faction) {
        const BombingRunStyle style = bombard ? bombardment_style(*ctx.faction) : bombing_run_style(*ctx.faction);
        if (!style.blob_material.empty()) {
            TargetBlob b;
            b.center = at;
            b.half_size = 0.5f * style.blob_size;  // Bombing_Run_Blob_Size is the full side (DECORATIONS §3.2)
            b.material = style.blob_material;
            b.color[0] = valid ? 0.0f : 1.0f;  // [M] green valid, red invalid (HUD_GAPS §9.5; probe item 2)
            b.color[1] = valid ? 1.0f : 0.0f;
            b.color[2] = 0.0f;
            b.color[3] = 1.0f;
            strike_blob_ = std::move(b);
        }
    }
    return r;
}

TargetingResult TacticalTargeting::begin_drop(const TargetingContext& ctx, uint32_t unit) {
    TargetingResult r;
    if (!ctx.view || ctx.controls_locked) {
        r.cues.push_back({});
        return r;
    }
    const auto block = ctx.view->reinforce_block(ctx.player, static_cast<objects::ObjectId>(unit));
    if (block == commands::RejectReason::QueueFull) {
        r.cues.push_back({TargetingCue::Kind::FactionSfx, objects::kNone, "SFXEvent_Tactical_Unit_Cap_Reached"});  // ledger: consumes Faction.SFXEvent_Tactical_Unit_Cap_Reached
    } else if (block != commands::RejectReason::None) {
        r.cues.push_back({});
    } else {
        drop_valid_ = false;
        picks_.begin_reinforcement(unit);
        r.cues.push_back({TargetingCue::Kind::FactionSfx, objects::kNone, "Reinforcements_Pick_Landing_Zone_SFXEvent"});  // ledger: consumes Faction.Reinforcements_Pick_Landing_Zone_SFXEvent
    }
    return r;
}

TargetingResult TacticalTargeting::toggle_beacon(const TargetingContext& ctx, double elapsed, float delay) {
    if (picks_.end(WorldPick::Beacon) || !beacon_ready(elapsed, delay) || ctx.controls_locked) return {};
    TargetingResult r = escape();  // a running strike plays its cancel
    picks_.begin(WorldPick::Beacon);
    return r;
}

void TacticalTargeting::toggle_aim(const TargetingContext& ctx, SpaceAim aim, bool hotkey) {
    if (picks_.is(WorldPick::SpecialWeapon)) {
        if (!picks_.special_weapon_station()) picks_.end();
        return;
    }
    if (!ctx.space || !ctx.view || ctx.controls_locked || aim.id == objects::kNoObjectId || aim.ready < 1.0f) return;
    if (!hotkey && !ctx.view->special_weapons_allowed(ctx.player)) return;
    picks_.begin_special_weapon(aim.id, aim.pointer, aim.station);
}

TargetingResult TacticalTargeting::update_world(const TargetingContext& ctx, const TargetingInput& in, const TargetingQueries& q) {
    drop_blob_.reset();
    drop_valid_ = false;
    rings_.clear();
    if (picks_.is(WorldPick::Ability)) preview_ability(ctx, in, q);
    if (picks_.strike()) return update_strike(ctx, in);
    strike_blob_.reset();
    if (picks_.is(WorldPick::Reinforcement)) return update_drop(ctx, in, q);
    TargetingResult r;
    if (picks_.is(WorldPick::Beacon) && !in.world_blocked) {
        ui::Vec3 p{};
        const bool have = in.click == PickClick::Confirm && ui::ray_plane_z(in.ray, 0.0f, p);
        if (picks_.click(WorldPick::Beacon, in.click, have) == PickResult::Confirmed) r.beacon = Vec3{p.x, p.y, p.z};
        r.placement_click = r.click_used = in.click != PickClick::None;
    }
    if (!picks_.is(WorldPick::SpecialWeapon)) return r;
    const SpaceAim aim = q.aim ? q.aim() : SpaceAim{};
    if (!ctx.view || !ctx.space || aim.id != picks_.special_weapon() || aim.ready < 1.0f) {
        picks_.end();
        return r;
    }
    if (in.world_blocked) return r;
    r.click_used = in.click == PickClick::Confirm;
    const uint32_t target = r.click_used && q.pick_target ? q.pick_target() : commands::kNoObject;
    const bool valid = target != commands::kNoObject && q.can_target && q.can_target(aim.id, static_cast<objects::ObjectId>(target));
    if (picks_.click(WorldPick::SpecialWeapon, in.click, valid) == PickResult::Confirmed) {
        commands::EventData ev(commands::EventType::SpecialWeaponFire);
        ev.set("weapon", static_cast<uint32_t>(aim.id)).set("player", static_cast<uint32_t>(ctx.player))
          .set("at_position", 0u).set("target", target);
        r.commands.push_back(std::move(ev));
    }
    return r;
}

TargetingResult TacticalTargeting::update_drop(const TargetingContext& ctx, const TargetingInput& in, const TargetingQueries& q) {
    TargetingResult r;
    const uint32_t unit = picks_.reinforcement_unit();
    const auto key = static_cast<objects::ObjectId>(unit);
    if (!ctx.view || ctx.controls_locked || ctx.view->reinforce_block(ctx.player, key) != commands::RejectReason::None) {
        picks_.end();
        return r;
    }
    const bool released = in.released_reserve == unit;
    // #1774: only releasing this portrait can commit a drop. A later world click ends a stale pick.
    if (in.world_blocked) {
        if (in.released_reserve) picks_.end();
        return r;
    }
    if (!released && (in.released_reserve || in.click == PickClick::Confirm)) {
        picks_.end();
        return r;
    }
    ui::Vec3 p{};
    bool have = ui::ray_plane_z(in.ray, 0.0f, p);
    if (have && in.ground_height) {
        float gh = in.ground_height(p.x, p.y);
        for (int i = 0; i < 4 && have; ++i) {
            have = ui::ray_plane_z(in.ray, gh, p);
            if (have) gh = in.ground_height(p.x, p.y);
        }
        p.z = gh;
    }
    drop_valid_ = have && q.drop_ok && q.drop_ok(key, p.x, p.y);
    const PickClick click = released && in.click == PickClick::None ? PickClick::Confirm : in.click;
    r.placement_click = r.click_used = click != PickClick::None;
    const PickResult result = picks_.click(WorldPick::Reinforcement, click, drop_valid_);
    if (result == PickResult::Cancelled) {
        r.cues.push_back({TargetingCue::Kind::FactionSfx, objects::kNone, "Reinforcements_Cancelled_SFXEvent"});  // ledger: consumes Faction.Reinforcements_Cancelled_SFXEvent
        return r;
    }
    if (!have && !released) return r;
    if (result == PickResult::Refused) {
        r.drop_refused = true;
        r.cues.push_back({});
        picks_.end();
        return r;
    }
    if (result != PickResult::Confirmed && (ctx.space || !ctx.faction || !q.drop_half_size)) return r;
    uint32_t type = objects::kNone;
    for (const auto& reserve : ctx.view->reserves(ctx.player))
        if (reserve.galactic_id == key) type = reserve.type;
    if (result == PickResult::Confirmed) {
        if (q.has_move_sfx && q.has_move_sfx(type))
            type_cue(r, static_cast<objects::TypeIndex>(type), "SFXEvent_Fleet_Move");
        else
            r.cues.push_back({TargetingCue::Kind::FactionSfx, objects::kNone, "Reinforcements_Enroute_SFXEvent"});  // ledger: consumes Faction.Reinforcements_Enroute_SFXEvent
        r.commands.push_back(ui::reinforce_event(unit, p));
        r.dropped = true;
        return r;
    }
    TargetBlob blob;
    blob.material = ascii_trim(ctx.faction->xml_text("Reinforcements_Shadow_Blob_Material_Name"));
    blob.half_size = q.drop_half_size(type, p.x, p.y);
    if (blob.material.empty() || blob.half_size <= 0) return r;
    blob.center = {p.x, p.y, p.z};
    tint(blob, drop_valid_ ? q.good : q.bad);
    drop_blob_ = std::move(blob);
    return r;
}

// #1280: land ability rings use the first user's record and the cursor terrain hit before the click.
void TacticalTargeting::preview_ability(const TargetingContext& ctx, const TargetingInput& in, const TargetingQueries& q) {
    const auto& ability = picks_.ability();
    if (!ctx.view || !ctx.faction || ctx.space || !q.position || !ability_shows_rings(ability.ability_type()) ||
        ability.users().empty()) return;
    const auto user = static_cast<objects::ObjectId>(ability.users().front());
    const auto radii = ctx.view->ability_radii(user, ability.ability_type());
    const auto p = q.position(user);
    if (!p || !radii) return;
    ui::Vec3 cursor{};
    const bool have = ground_point(in, cursor);
    for (const auto& ring : ability_rings(ability_ring_style(*ctx.faction), radii->effective, radii->decal,
                                          {p->x, p->y, p->z}, have, cursor)) {
        TargetBlob blob;
        blob.center = {ring.center.x, ring.center.y, ring.center.z};
        blob.half_size = ring.half_size;
        blob.material = ring.material;
        tint(blob, ring.color);
        rings_.push_back(std::move(blob));
    }
}

bool TacticalTargeting::update_ability(const ui::InputState& input, const ui::Bindings& keys, const ui::OrderContext& orders,
                                       bool blocked, std::vector<commands::EventData>& commands) {
    if (blocked || !picks_.is(WorldPick::Ability)) return false;
    std::vector<ui::UiOrder> picks;
    const bool used = picks_.update_ability(input, keys, orders, picks);
    for (auto& order : picks) {
        order.event.set_queued(order.queued);
        commands.push_back(std::move(order.event));
    }
    return used;
}

void TacticalTargeting::reset() {
    picks_.end();
    rings_.clear();
    strike_blob_.reset();
    drop_blob_.reset();
}

}  // namespace alamo::game
