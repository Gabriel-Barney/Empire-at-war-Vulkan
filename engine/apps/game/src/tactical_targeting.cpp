// #1511 the tactical targeting module (tactical_targeting.hpp).
#include "alamo/game/tactical_targeting.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <utility>

#include "alamo/game/hud_feeds.hpp"
#include "alamo/core/ascii.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/objects/type_tags.hpp"
#include "alamo/sim/battle_read_view.hpp"
#include "alamo/tactical/abilities/ability_types.hpp"
#include "alamo/ui/picking.hpp"

namespace alamo::game {

namespace {

bool ground_point(const TargetingInput& in, ui::Vec3& gp) {
    return in.ground_height && ui::ray_ground(in.ray, in.ground_height, gp);
}

bool ground_or_plane(const TargetingInput& in, ui::Vec3& p) {  // space has no ground: the plane z = 0
    return in.ground_height ? ground_point(in, p) : ui::ray_plane_z(in.ray, 0.0f, p);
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
    if (ctx.view) return bombard ? ctx.view->bombardment_ship_type(ctx.player) : ctx.view->bombing_run_bomber_type(ctx.player);
    if (ctx.published) {
        return bombard ? ctx.published->land_targeting.bombardment_ship_type
                       : ctx.published->land_targeting.bombing_run_bomber_type;
    }
    return objects::kNone;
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
    if (ctx.space) return false;
    if (ctx.view) {
        return bombard ? ctx.view->bombardment_shown(ctx.player)
                       : !ctx.controls_locked && ctx.view->bombing_run_available(ctx.player);
    }
    if (ctx.published) {
        return bombard ? ctx.published->land_targeting.bombardment_shown
                       : !ctx.controls_locked && ctx.published->land_targeting.bombing_run_available;
    }
    return false;
}

// #1824 (0x33d50, 0x345c0 [H]): the models a dragged space reserve shows. A squadron's ships stand at Squadron_Offsets
// turned by the entry facing, each at its own Layer_Z_Adjust. A company shows one ship: the first Unique_Space_Unit of its
// members, else its transport (#2147). Anything else shows itself.
std::vector<DropUnit> space_drop_units(const objects::GameObjectTypes& types, objects::TypeIndex reserve, float x, float y, float yaw_deg) {
    namespace tags = objects::tags;
    std::vector<DropUnit> out;
    const auto add = [&](objects::TypeIndex type, Vec3 at) {
        DropUnit u;
        u.type = type;
        u.position = at;
        u.yaw_deg = yaw_deg;
        out.push_back(u);
    };
    if (const std::vector<objects::TypeIndex> ships = types.get_type_refs(reserve, tags::Squadron_Units); !ships.empty()) {
        std::vector<float> offsets;
        for (const std::string_view token : types.get(reserve, tags::Squadron_Offsets))
            offsets.push_back(std::strtof(std::string(ascii_trim(token)).c_str(), nullptr));
        const float yaw = yaw_deg * 0.017453292f, c = std::cos(yaw), s = std::sin(yaw);
        for (size_t i = 0; i < ships.size(); ++i) {
            if (ships[i] == objects::kNone) continue;
            const bool placed = 3 * i + 2 < offsets.size();
            const float dx = placed ? offsets[3 * i] : 0.0f, dy = placed ? offsets[3 * i + 1] : 0.0f, dz = placed ? offsets[3 * i + 2] : 0.0f;
            add(ships[i], {x + c * dx - s * dy, y + s * dx + c * dy, types.get(ships[i], tags::Layer_Z_Adjust) + dz});
        }
        return out;
    }
    objects::TypeIndex ship = reserve;
    if (const std::vector<objects::TypeIndex> members = types.get_type_refs(reserve, tags::Company_Units); !members.empty()) {
        const std::vector<objects::TypeIndex> transports = types.get_type_refs(reserve, tags::Company_Transport_Unit);
        ship = transports.empty() ? objects::kNone : transports.front();
        for (const objects::TypeIndex m : members)
            if (const auto own = m == objects::kNone ? m : types.resolve_name(ascii_trim(types.get(m, tags::Unique_Space_Unit))); own != objects::kNone) {
                ship = own;
                break;
            }
    }
    if (ship != objects::kNone) add(ship, {x, y, types.get(ship, tags::Layer_Z_Adjust)});
    return out;
}

// A land company's members stand on the ground at their landing slots.
std::vector<DropUnit> land_drop_units(const sim::LandDropShape& shape, float x, float y, float yaw_deg,
                                      const std::function<float(float, float)>& ground_height) {
    std::vector<DropUnit> out;
    const sim::LandDropLayout lay = sim::land_drop_layout(shape, x, y, yaw_deg);
    if (!lay.ok) return out;
    for (const sim::LandDropSlot& slot : lay.slots) {
        DropUnit u;
        u.type = static_cast<objects::TypeIndex>(slot.type);
        // [port] The model stays level; retail tilts it with the ground (0x42bb40).
        u.position = {slot.x, slot.y, ground_height ? ground_height(slot.x, slot.y) : 0.0f};
        u.yaw_deg = yaw_deg;
        out.push_back(u);
    }
    return out;
}

commands::RejectReason targeting_reinforce_block(const TargetingContext& ctx, objects::ObjectId key) {
    if (ctx.view) return ctx.view->reinforce_block(ctx.player, key);
    if (ctx.published) return ctx.published->reinforce_block(key);
    return commands::RejectReason::NotAllowed;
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
    if (!ctx.view && !ctx.published) return r;
    picks_.begin(strike);  // one pick at a time: ends the running one silently
    type_cue(r, striking_type(ctx, bombard), "SFXEvent_Bomb_Run_Select_Target");
    return r;
}

TargetingResult TacticalTargeting::escape(WorldPick* ended) {
    TargetingResult r;
    const WorldPick p = picks_.escape();
    if (p == WorldPick::Reinforcement) {
        drop_blob_.reset();
        drop_units_.clear();
    }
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
    bool valid = false;
    if (have) {
        if (ctx.view) {
            valid = bombard ? ctx.view->bombardment_target_valid(ctx.player, at)
                            : ctx.view->bombing_run_target_valid(ctx.player, at);
        } else if (ctx.published) {
            valid = bombard ? ctx.published->bombardment_target_valid(at, ctx.fog_visible)
                            : ctx.published->bombing_run_target_valid(at, ctx.fog_visible);
        }
    }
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
    if ((!ctx.view && !ctx.published) || ctx.controls_locked) {
        r.cues.push_back({});
        return r;
    }
    const auto block = targeting_reinforce_block(ctx, static_cast<objects::ObjectId>(unit));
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
    if (!ctx.space || (!ctx.view && !ctx.published) || ctx.controls_locked || aim.id == objects::kNoObjectId || aim.ready < 1.0f)
        return;
    const bool sw_allowed = ctx.view ? ctx.view->special_weapons_allowed(ctx.player)
                                     : (ctx.published && ctx.published->special_weapons_allowed);
    if (!hotkey && !sw_allowed) return;
    picks_.begin_special_weapon(aim.id, aim.pointer, aim.station);
}

TargetingResult TacticalTargeting::update_world(const TargetingContext& ctx, const TargetingInput& in, const TargetingQueries& q) {
    drop_blob_.reset();
    drop_units_.clear();
    drop_valid_ = false;
    rings_.clear();
    if (picks_.is(WorldPick::Ability)) preview_ability(ctx, in, q);
    if (picks_.strike()) return update_strike(ctx, in);
    strike_blob_.reset();
    if (picks_.is(WorldPick::Reinforcement)) return update_drop(ctx, in, q);
    TargetingResult r;
    if (picks_.is(WorldPick::Beacon) && !in.world_blocked) {
        ui::Vec3 p{};
        const bool have = in.click == PickClick::Confirm && ground_or_plane(in, p);
        if (picks_.click(WorldPick::Beacon, in.click, have) == PickResult::Confirmed) r.beacon = Vec3{p.x, p.y, p.z};
        r.placement_click = r.click_used = in.click != PickClick::None;
    }
    if (!picks_.is(WorldPick::SpecialWeapon)) return r;
    const SpaceAim aim = q.aim ? q.aim() : SpaceAim{};
    if ((!ctx.view && !ctx.published) || !ctx.space || aim.id != picks_.special_weapon() || aim.ready < 1.0f) {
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
    if ((!ctx.view && !ctx.published) || ctx.controls_locked || targeting_reinforce_block(ctx, key) != commands::RejectReason::None) {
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
    const bool have = ground_or_plane(in, p);
    if (have) {
        if (q.drop_ok) {
            drop_valid_ = q.drop_ok(key, p.x, p.y);
        } else if (!ctx.view && ctx.published) {
            drop_valid_ = ctx.published->land_drop_valid(key, p.x, p.y, ctx.fog_visible, ctx.passable_at);
        }
        if (ctx.preview_channel && !ctx.view) {
            PreviewQuery pq;
            pq.session_generation = ctx.session_generation;
            pq.mode_instance = ctx.mode_instance;
            pq.kind = PreviewKind::ReinforcementDrop;
            pq.subject_id = unit;
            pq.point = {p.x, p.y, p.z};
            ctx.preview_channel->submit(std::move(pq));
            (void)ctx.preview_channel->poll_latest(PreviewKind::ReinforcementDrop, ctx.session_generation, ctx.mode_instance);
        }
    }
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
    uint32_t type = objects::kNone;
    const PublishedReserveInfo* published = nullptr;
    if (ctx.view) {
        for (const auto& reserve : ctx.view->reserves(ctx.player))
            if (reserve.galactic_id == key) type = reserve.type;
    } else if (ctx.published) {
        published = ctx.published->find_reserve(key);
        if (published) type = published->type;
    }
    if (result == PickResult::Confirmed) {
        if (q.has_move_sfx && q.has_move_sfx(type))
            type_cue(r, static_cast<objects::TypeIndex>(type), "SFXEvent_Fleet_Move");
        else
            r.cues.push_back({TargetingCue::Kind::FactionSfx, objects::kNone, "Reinforcements_Enroute_SFXEvent"});  // ledger: consumes Faction.Reinforcements_Enroute_SFXEvent
        r.commands.push_back(ui::reinforce_event(unit, p));
        r.dropped = true;
        return r;
    }
    const ui::Rgba8 colour = drop_valid_ ? q.good : q.bad;
    if (ctx.types && type < ctx.types->size()) {
        const auto reserve = static_cast<objects::TypeIndex>(type);
        if (ctx.space) {
            const float yaw = ctx.view ? ctx.view->space_drop_facing_deg(ctx.player) : ctx.published->land_targeting.player_drop_yaw;
            drop_units_ = space_drop_units(*ctx.types, reserve, p.x, p.y, yaw);
        } else if (ctx.view) {
            drop_units_ = land_drop_units(ctx.view->land_drop_shape(type), p.x, p.y, ctx.view->player_drop_yaw(ctx.player), in.ground_height);
        } else {
            drop_units_ = land_drop_units(published->shape, p.x, p.y, ctx.published->land_targeting.player_drop_yaw, in.ground_height);
        }
        const float bright = ctx.space ? 1.5f / 255.0f : 1.0f / 255.0f;  // 0x345c0: only the space models are brightened
        for (DropUnit& u : drop_units_) {
            u.owner = ctx.player;
            u.light[0] = static_cast<float>(colour.r) * bright;
            u.light[1] = static_cast<float>(colour.g) * bright;
            u.light[2] = static_cast<float>(colour.b) * bright;
        }
    }
    if (ctx.space || !ctx.faction || (!q.drop_half_size && !ctx.published)) return r;
    TargetBlob blob;
    blob.material = ascii_trim(ctx.faction->xml_text("Reinforcements_Shadow_Blob_Material_Name"));
    if (q.drop_half_size) {
        blob.half_size = q.drop_half_size(type, p.x, p.y);
    } else if (published) {
        const sim::LandDropLayout lay = sim::land_drop_layout(published->shape, p.x, p.y, ctx.published->land_targeting.player_drop_yaw);
        blob.half_size = lay.ok ? std::max(lay.half_x, lay.half_y) : 0.0f;
    }
    if (blob.material.empty() || blob.half_size <= 0) return r;
    blob.center = {p.x, p.y, p.z};
    tint(blob, colour);
    drop_blob_ = std::move(blob);
    return r;
}

// #1280: land ability rings use the first user's record and the cursor terrain hit before the click.
void TacticalTargeting::preview_ability(const TargetingContext& ctx, const TargetingInput& in, const TargetingQueries& q) {
    const auto& ability = picks_.ability();
    if ((!ctx.view && !ctx.published) || !ctx.faction || ctx.space || !ability_shows_rings(ability.ability_type()) ||
        ability.users().empty())
        return;
    const auto user = static_cast<objects::ObjectId>(ability.users().front());
    float effective = 0.0f, decal = 0.0f;
    if (ctx.view) {
        const auto radii = ctx.view->ability_radii(user, ability.ability_type());
        if (!radii) return;
        effective = radii->effective;
        decal = radii->decal;
    } else if (ctx.published) {
        const auto radii = ctx.published->ability_radii(static_cast<uint32_t>(user), ability.ability_type());
        if (!radii) return;
        effective = radii->first;
        decal = radii->second;
    }
    std::optional<Vec3> p;
    if (q.position) {
        p = q.position(user);
    } else if (ctx.published) {
        if (const PublishedPickObject* po = ctx.published->find(static_cast<uint32_t>(user))) p = po->position;
    }
    if (!p) return;
    ui::Vec3 cursor{};
    const bool have = ground_point(in, cursor);
    for (const auto& ring : ability_rings(ability_ring_style(*ctx.faction), effective, decal,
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

std::vector<FormationPreviewSlot> compute_formation_preview(const PublishedPickView& view,
                                                            std::span<const DisplayedPose> displayed_poses,
                                                            std::span<const uint32_t> selection, Vec3 destination,
                                                            std::optional<float> facing_rad) {
    struct Entry {
        const PublishedPickObject* obj = nullptr;
        Vec3 pos{};
        bool locked = false;
    };
    std::vector<Entry> entries;
    entries.reserve(selection.size());
    for (const uint32_t id : selection) {
        const PublishedPickObject* o = view.find(id);
        if (!o || !o->alive || !o->active) continue;
        Vec3 p = o->position;
        for (const DisplayedPose& dp : displayed_poses) {
            if (dp.id == id) {
                p = dp.position;
                break;
            }
        }
        entries.push_back({o, p, view.fleet_groups_enabled && o->fleet_group_id != 0 && o->fleet_group_locked});
    }
    std::vector<FormationPreviewSlot> out;
    if (entries.empty()) return out;

    double cx = 0.0, cy = 0.0;
    for (const Entry& e : entries) {
        cx += e.pos.x;
        cy += e.pos.y;
    }
    cx /= static_cast<double>(entries.size());
    cy /= static_cast<double>(entries.size());

    const float dx = destination.x - static_cast<float>(cx);
    const float dy = destination.y - static_cast<float>(cy);
    const float heading = facing_rad ? *facing_rad : (std::hypot(dx, dy) > 1e-4f ? std::atan2(dy, dx) : 0.0f);
    const float ca = std::cos(heading), sa = std::sin(heading);

    out.reserve(entries.size());
    for (size_t i = 0; i < entries.size(); ++i) {
        const Entry& e = entries[i];
        FormationPreviewSlot slot;
        slot.unit_id = e.obj->id;
        slot.facing_rad = heading;
        slot.locked = e.locked;
        if (e.locked) {
            // Preserve rigid copied formation offsets rotated into the target heading for locked fleet groups.
            const float ox = e.obj->formation_offset_x;
            const float oy = e.obj->formation_offset_y;
            slot.position = {destination.x + ox * ca - oy * sa, destination.y + ox * sa + oy * ca, destination.z};
        } else {
            // Preserve relative displayed offset around centroid without restoring persistent Fleet Groups UI.
            const float ox = e.pos.x - static_cast<float>(cx);
            const float oy = e.pos.y - static_cast<float>(cy);
            slot.position = {destination.x + ox, destination.y + oy, destination.z};
        }
        out.push_back(slot);
    }
    return out;
}

uint64_t PreviewQueryChannel::submit(PreviewQuery query) {
    std::lock_guard<std::mutex> lk(mu_);
    const uint64_t tag = next_tag_++;
    query.tag = tag;
    ++stats_.submitted;
    // Coalesce ONLY superseded unserviced queries of the exact same PreviewKind + generation + mode_instance.
    for (PreviewQuery& existing : pending_) {
        if (existing.kind == query.kind && existing.session_generation == query.session_generation &&
            existing.mode_instance == query.mode_instance) {
            existing = std::move(query);
            ++stats_.coalesced;
            return tag;
        }
    }
    pending_.push_back(std::move(query));
    return tag;
}

std::vector<PreviewQuery> PreviewQueryChannel::take_pending() {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<PreviewQuery> out;
    out.swap(pending_);
    return out;
}

void PreviewQueryChannel::post_reply(PreviewReply reply) {
    std::lock_guard<std::mutex> lk(mu_);
    replies_.push_back(std::move(reply));
}

std::optional<PreviewReply> PreviewQueryChannel::poll_latest(PreviewKind kind, uint64_t active_generation,
                                                             uint64_t active_mode_instance) {
    std::lock_guard<std::mutex> lk(mu_);
    const uint8_t key = static_cast<uint8_t>(kind);
    uint64_t& high_water = latest_delivered_tag_[key];
    std::optional<PreviewReply> best;
    std::vector<PreviewReply> keep;
    keep.reserve(replies_.size());
    for (PreviewReply& r : replies_) {
        if (r.kind != kind) {
            keep.push_back(std::move(r));
            continue;
        }
        // Discard replies from any prior session generation, prior mode instance, or superseded tag.
        if (r.session_generation != active_generation || r.mode_instance != active_mode_instance || r.tag <= high_water) {
            ++stats_.replies_discarded;
            continue;
        }
        if (best) {
            if (r.tag > best->tag) {
                ++stats_.replies_discarded;
                best = std::move(r);
            } else {
                ++stats_.replies_discarded;
            }
        } else {
            best = std::move(r);
        }
    }
    replies_.swap(keep);
    if (best) {
        high_water = best->tag;
        ++stats_.replies_accepted;
    }
    return best;
}

void PreviewQueryChannel::reset() {
    std::lock_guard<std::mutex> lk(mu_);
    pending_.clear();
    replies_.clear();
    latest_delivered_tag_.clear();
    stats_ = {};
}

PreviewChannelStats PreviewQueryChannel::stats() const {
    std::lock_guard<std::mutex> lk(mu_);
    return stats_;
}

CommitValidationResult validate_commit_against_view(const objects::ObjectStore& store,
                                                    const sim::BattleReadView* battle, int32_t local_player,
                                                    uint64_t active_generation, uint64_t active_mode_instance,
                                                    uint64_t req_generation, uint64_t req_mode_instance,
                                                    const std::optional<StableObjectRef>& target_ref,
                                                    const std::function<bool(objects::ObjectId)>& script_hidden,
                                                    const std::function<bool()>& placement_ok) {
    if (req_generation != 0 && req_generation != active_generation) return {CommitCheckReason::StaleGeneration};
    if (req_mode_instance != 0 && req_mode_instance != active_mode_instance) return {CommitCheckReason::StaleMode};
    if (target_ref && target_ref->valid()) {
        const objects::ObjectHandle h = store.find(target_ref->id);
        if (!store.active(h)) return {CommitCheckReason::TargetMissing};
        if (target_ref->creation_gen != 0 &&
            (h.slot() != target_ref->slot || h.generation() != target_ref->creation_gen))
            return {CommitCheckReason::TargetSlotReused};
        if (target_ref->type != objects::kNone && store.type(h) != target_ref->type)
            return {CommitCheckReason::TargetSlotReused};
        if (script_hidden && script_hidden(target_ref->id)) return {CommitCheckReason::TargetHidden};
        if (battle) {
            if (battle->contained_by(target_ref->id) != objects::kNoObjectId) return {CommitCheckReason::TargetHidden};
            const int32_t owner = store.owner(h);
            const bool enemy = local_player >= 0 && owner >= 0 && owner != local_player &&
                               battle->is_enemy(local_player, owner);
            if (enemy) {
                if (battle->has_fog() && battle->fog_object_hidden(local_player, target_ref->id, false))
                    return {CommitCheckReason::TargetHidden};
                if (battle->ability_active(target_ref->id, tactical::abilities::kStealth))
                    return {CommitCheckReason::TargetHidden};
            }
        }
    }
    if (placement_ok && !placement_ok()) return {CommitCheckReason::PlacementInvalid};
    return {CommitCheckReason::Ok};
}

}  // namespace alamo::game
