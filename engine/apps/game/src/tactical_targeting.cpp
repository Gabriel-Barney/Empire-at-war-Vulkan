// #1511 the tactical targeting module (tactical_targeting.hpp).
#include "alamo/game/tactical_targeting.hpp"

#include "alamo/game/hud_feeds.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/ui/picking.hpp"

namespace alamo::game {

namespace {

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

    // The ground point under the cursor: the terrain is not flat, so re-intersect at the height found.
    ui::Vec3 gp{};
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

void TacticalTargeting::reset() {
    picks_.end();
    strike_blob_.reset();
}

}  // namespace alamo::game
