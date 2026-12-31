#include "alamo/game/battle_input.hpp"

#include <algorithm>
#include <utility>

#include "alamo/ui/picking.hpp"

namespace alamo::game {
namespace {

std::optional<ui::Vec3> ground(const TargetingInput& in) {
    ui::Vec3 p{};
    if (in.ground_height ? ui::ray_ground(in.ray, in.ground_height, p) : ui::ray_plane_z(in.ray, 0.0f, p)) return p;
    return std::nullopt;
}

// HUD_GAPS §1.6: a click over a reticle can miss the hull. Replace the resulting movement with an attack.
void rewrite(const BattleInputFrame& frame, const BattleInputQueries& q, BattleInputResult& result) {
    const auto& rb = frame.mouse.button(ui::Button::Right);
    const bool rclick = rb.click && !rb.in_double_press;
    if (!q.reticle || (!rclick && !frame.mouse.button(ui::Button::Left).click)) return;
    const auto hit = q.reticle();
    if (!hit) return;
    const auto& ref = *hit;
    auto& cmds = result.commands;
    if (rclick && !ref.enemy && ref.repairable) {
        cmds.clear();
        commands::EventData e(commands::EventType::RepairHardpoint);
        e.set("object", ref.ship).set("hardpoint", ref.index).set("player", static_cast<uint32_t>(frame.context.player));
        cmds.push_back(std::move(e));
        result.repair = true;
        return;
    }
    bool changed = false;
    for (commands::EventData& e : cmds) {
        if (e.type() == commands::EventType::Attack) {
            e.set("target", ref.ship).set("ref2", 1u + ref.kind);
            changed = true;
        } else if (e.type() == commands::EventType::TacticalSpecialAbility ||
                   e.type() == commands::EventType::TacticalSpecialAbilityWithDummyTarget) {
            e.set("target", ref.ship);
            changed = true;
        }
    }
    if (!changed && rclick && ref.enemy) {  // the translator saw no attack (cursor on the reticle, off the hull)
        std::erase_if(cmds, [](const commands::EventData& e) {
            using T = commands::EventType;
            const T t = e.type();
            return t == T::MoveToPosition || t == T::MoveToObject || t == T::MoveToPositionFacing || t == T::MoveToRay ||
                   t == T::MoveToRayFacing || t == T::Facing;
        });
        commands::EventData a = commands::ev::attack(static_cast<commands::ObjectId>(ref.ship), {});
        a.set("ref2", 1u + ref.kind);
        a.set_queued(frame.mouse.shift());
        cmds.push_back(std::move(a));
        changed = true;
    }
    if (changed) result.reticle = ref;
}

}  // namespace

// #1291 slice 1 (the #1291 RE comment): the land setup-phase drag. While the fog setup phase runs, the input router 0x30fc0
// reroutes the left button [H]: a press on an own unit with a locomotor picks it up (0x3bd630: owner == local, LOCOMOTOR);
// the mouse moves it by the ground offset since the pick-up (0x3c1400 grab anchor); the release drops it (0x3bec30) with
// command 31 when the point is not fogged on the owner's grid (0x3bd840 -> 0x4c0e00). [port] the group is the one unit
// (the signal 0x1d setup groups are not modelled), the unit keeps its facing. #1291 slice 2: the drop spot must
// also be clear of other objects' footprints (TacticalBattle::setup_drop_clear, 0x3b6170 step 3).
bool BattleInput::setup_drag(const BattleInputFrame& frame, const BattleInputQueries& q, BattleInputResult& out) {
    const auto& left = frame.mouse.button(ui::Button::Left);
    if (!drag_ && left.pressed && frame.context.player >= 0 && !frame.hud_press) {
        const auto id = q.target.pick_target();
        if (id != commands::kNoObject) {
            if (auto unit = q.grab(id)) {
                if (const auto point = ground(frame.pointer)) {
                    unit->grab_x = point->x;
                    unit->grab_y = point->y;
                    drag_ = *unit;
                }
            }
        }
    }
    if (!drag_) return false;
    if (!q.alive(drag_->unit)) {
        drag_.reset();
        return true;
    }
    if (const auto point = ground(frame.pointer)) {
        const auto p = setup_drag_point(*drag_, point->x, point->y);
        valid_ = q.clear(drag_->unit, p.x, p.y);
        if (left.released && valid_) out.commands.push_back(setup_move_event(drag_->unit, p, drag_->facing_deg));
    }
    if (left.released || !left.down) drag_.reset();
    return true;  // the release belongs to the drag too
}

BattleInputResult BattleInput::route(const BattleInputFrame& frame, const BattleInputQueries& q,
                                     TacticalTargeting& targeting, ui::OrderTranslator& orders) {
    BattleInputResult out;
    out.pick = targeting.update_world(frame.context, frame.pointer, q.target);
    out.commands = std::move(out.pick.commands);
    const bool blocked = frame.pointer.world_blocked || out.pick.placement_click;
    const bool ability = targeting.update_ability(frame.ability_input, frame.bindings, frame.orders, blocked, out.commands);
    const bool available = !blocked && !ability && !targeting.picks().holds_orders();
    if (!available || !q.setup) drag_.reset();
    const bool held = available && q.setup && setup_drag(frame, q, out);
    bool translate = available && !held && !out.pick.click_used;
    // #477 / #296 (TACTICAL_COMMANDBAR_COMPONENTS.md "The right click"): hover actions 10 (sell) and 11 (ability palette)
    // act on the right button (0x30fc0 code 4 = WM_RBUTTONUP in the default scheme, 0x41f70 cases 9 / 10 [H]); a left
    // click on them selects. A world right click on an own object with a sell offer opens the tactical_sell button; one on
    // an own unit that is already selected and has an ability (0x2ad280 -> 0x398470) opens the ability palette there. Either
    // is not an order. [port] any other world click closes the sell button; the palette closes itself (TacticalHud).
    const bool right = frame.mouse.button(ui::Button::Right).click;
    if (translate && (right || frame.mouse.button(ui::Button::Left).click)) {
        out.sell = 0;
        if (right && frame.context.player >= 0 && q.target.pick_target) {
            const auto id = q.target.pick_target();
            const auto& sel = orders.selection();
            if (id != commands::kNoObject && q.sell && q.sell(id)) {
                out.sell = id;
                translate = false;
            } else if (id != commands::kNoObject && q.palette && std::find(sel.begin(), sel.end(), id) != sel.end() && q.palette(id)) {
                out.palette = id;
                translate = false;
            }
        }
    }
    if (translate) orders.update(frame.mouse, frame.bindings, frame.orders);
    out.voice.assign(out.commands.size(), 1);
    for (auto& order : orders.take_orders()) {
        order.event.set_queued(order.queued);
        out.commands.push_back(std::move(order.event));
        out.voice.push_back(order.voice ? 1 : 0);
    }
    out.acks = orders.take_move_acks();
    if (!out.pick.placement_click && !orders.selection().empty()) rewrite(frame, q, out);
    if (out.reticle || out.repair) out.voice.assign(out.commands.size(), 1);
    return out;
}

HudInputRange BattleInput::finish(const BattleHudFrame& frame, ui::OrderTranslator& orders, ui::TacticalHud& hud,
                                  std::vector<commands::EventData>& events, std::vector<ui::HudAction>& actions) {
    frame.tactical_keys();
    // #1544 Fighter / Bomber wing selection (Shift adds, Ctrl centres only).
    if (frame.routed.keys_to_world && frame.wings_enabled())
        if (const auto trigger = match_wing_hotkey(frame.input, frame.bindings)) frame.select_wing(*trigger);
    // P1_DOUBLE_CLICK_MOVE §2.1: movement toggles arm the next order.
    for (const auto& key : frame.keys) {
        switch (key.slot) {
            case ui::hk::kAttackMove: orders.toggle_move_toggle(ui::MoveToggle::AttackMove); break;
            case ui::hk::kGuard: orders.toggle_move_toggle(ui::MoveToggle::GuardMove); break;
            case ui::hk::kWaypoint: orders.toggle_move_toggle(ui::MoveToggle::Waypoint); break;
            case ui::hk::kSuperWeapon:
            case ui::hk::kDroidAdvisor:
            case ui::hk::kFleetCohesion: frame.host_key(key.slot); break;
            default: break;
        }
    }
    frame.forced_clicks();
    HudInputRange range{events.size(), actions.size()};
    hud.update_input(frame.routed, frame.input.shift(), frame.input.ctrl(), frame.now, events, &actions);
    for (size_t i = range.commands_begin; i < events.size(); ++i)
        if (events[i].type() == commands::EventType::TacticalSell) range.sold = true;
    return range;
}

#ifdef ALAMO_GAME_HAVE_UI
void populate_published_battle_input(std::shared_ptr<const PublishedPickView> pv,
                                     std::shared_ptr<const std::vector<DisplayedPose>> poses,
                                     const tactical::Ray& cursor_ray, bool space, int32_t local_player,
                                     std::function<bool(float, float)> fog_visible,
                                     std::function<bool(float, float, uint32_t)> passable_at,
                                     ui::OrderContext& ctx, BattleInputQueries& reads) {
    if (!pv) return;
    const auto view_copy = ctx.view;
    ctx.pick_at = [pv, poses, view_copy](const tactical::Ray& ray) {
        return pick_displayed_world(*pv, poses ? std::span<const DisplayedPose>(*poses) : std::span<const DisplayedPose>{},
                                    view_copy, ray);
    };
    ctx.box_select_fn = [pv, poses, view_copy](const ui::DragRect& rect) {
        return box_select_displayed(*pv, poses ? std::span<const DisplayedPose>(*poses) : std::span<const DisplayedPose>{},
                                    view_copy, rect);
    };
    ctx.owner_of = [pv](uint32_t id) {
        const PublishedPickObject* o = pv->find(id);
        return o ? o->owner : -1;
    };
    ctx.selectable = [pv](uint32_t id) {
        const PublishedPickObject* o = pv->find(id);
        return o && pv->selectable_by_local(*o);
    };
    ctx.hostile = [pv, local_player](int32_t owner) {
        return local_player >= 0 && owner >= 0 && owner != local_player && pv->is_enemy(owner);
    };
    ctx.type_of = [pv](uint32_t id) {
        const PublishedPickObject* o = pv->find(id);
        return o ? static_cast<uint32_t>(o->type) : 0xFFFFFFFFu;
    };
    ctx.not_really_selectable = [pv](uint32_t id) {
        const PublishedPickObject* o = pv->find(id);
        return o && o->not_really_selectable;
    };
    ctx.squad = [pv](uint32_t id, std::vector<uint32_t>& members) { pv->squad_members(id, members); };

    reads.target.position = [pv](objects::ObjectId user) -> std::optional<Vec3> {
        const PublishedPickObject* o = pv->find(static_cast<uint32_t>(user));
        return (o && o->alive) ? std::optional<Vec3>(o->position) : std::nullopt;
    };
    reads.target.pick_target = [pick_at = ctx.pick_at, cursor_ray]() {
        const auto hit = pick_at(cursor_ray);
        return hit ? hit->id : commands::kNoObject;
    };
    reads.target.can_target = [pv](objects::ObjectId weapon, objects::ObjectId target) {
        return pv->sw_can_target(static_cast<uint32_t>(weapon), static_cast<uint32_t>(target));
    };
    reads.target.drop_ok = [pv, fog_visible, passable_at](objects::ObjectId key, float x, float y) {
        return pv->land_drop_valid(key, x, y, fog_visible, passable_at);
    };
    reads.target.drop_half_size = [pv](uint32_t type, float x, float y) {
        for (const PublishedReserveInfo& r : pv->land_targeting.reserves) {
            if (r.type != type) continue;
            const sim::LandDropLayout lay = sim::land_drop_layout(r.shape, x, y, pv->land_targeting.player_drop_yaw);
            return lay.ok ? std::max(lay.half_x, lay.half_y) : 0.0f;
        }
        return 0.0f;
    };
    reads.setup = !space && pv->fog_setup_phase;
    reads.grab = [pv, local_player](uint32_t unit) -> std::optional<SetupDrag> {
        const PublishedPickObject* o = pv->find(unit);
        if (!o || !o->alive || o->owner != local_player || !o->has_movement) return std::nullopt;
        return SetupDrag{unit, 0, 0, o->position.x, o->position.y, o->position.z, facing_degrees(o->facing.x, o->facing.y)};
    };
    reads.alive = [pv](uint32_t unit) {
        const PublishedPickObject* o = pv->find(unit);
        return o && o->alive;
    };
    reads.clear = [pv, fog_visible](uint32_t unit, float x, float y) {
        return (!fog_visible || fog_visible(x, y)) && pv->setup_drop_clear(unit, x, y);
    };
    reads.sell = [pv](uint32_t unit) {
        const PublishedPickObject* o = pv->find(unit);
        return o && o->sellable;
    };
    reads.palette = [pv, local_player](uint32_t unit) {
        const PublishedPickObject* o = pv->find(unit);
        return o && o->alive && o->owner == local_player && o->has_abilities;
    };
}
#endif

}  // namespace alamo::game
