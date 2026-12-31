#include "tactical_battle_internal.hpp"
#include "alamo/core/frames.hpp"
#include "alamo/galactic/campaign.hpp"
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/combat/combat_system.hpp"

namespace alamo::sim {

// ---- signal 0xb (AI_TACTICAL §7.3.3 item 2, A1_READINGS §33.3) ----------------------------------------------

uint32_t TacticalBattle::add_order_replaced_listener(OrderReplacedListener fn) {
    const uint32_t token = callbacks_.next_listener_token++;
    callbacks_.order_replaced_listeners.emplace_back(token, std::move(fn));
    return token;
}

void TacticalBattle::remove_order_replaced_listener(uint32_t token) {
    callbacks_.order_replaced_listeners.erase(std::remove_if(callbacks_.order_replaced_listeners.begin(), callbacks_.order_replaced_listeners.end(),
                                                   [token](const auto& l) { return l.first == token; }),
                                    callbacks_.order_replaced_listeners.end());
}

void TacticalBattle::raise_order_replaced(std::span<const objects::ObjectId> ids) {
    if (callbacks_.order_replaced_listeners.empty()) return;
    const std::vector<std::pair<uint32_t, OrderReplacedListener>> ls = callbacks_.order_replaced_listeners;  // a listener may unsubscribe
    for (const objects::ObjectId id : ids)
        for (const auto& l : ls)
            if (l.second) l.second(id);
}

bool TacticalBattle::ability_raises_order_replaced(uint8_t ability) {
    // 0x570a50 / 0x220ed0: 2 3 5 6 13 15 16 17 18 20 21 22 27 31 32 34 37 38 39 41 45 46 50 51 52 53 55 58 59 64 66 67 69 71 73 74
    static constexpr uint8_t kIds[] = {2,  3,  5,  6,  13, 15, 16, 17, 18, 20, 21, 22, 27, 31, 32, 34, 37, 38,
                                       39, 41, 45, 46, 50, 51, 52, 53, 55, 58, 59, 64, 66, 67, 69, 71, 73, 74};
    return std::find(std::begin(kIds), std::end(kIds), ability) != std::end(kIds);
}

// ---- commands / owner ---------------------------------------------------------------------------------------------

std::vector<objects::ObjectId> TacticalBattle::owned_ids(const TacticalMode& mode, uint8_t player, const std::vector<uint32_t>& wire) const {
    std::vector<objects::ObjectId> out;
    const objects::ObjectStore& store = mode.primary();
    for (uint32_t w : wire) {
        if (w == cmd::kNoObject || w > 0x7FFFFFFFu) continue;
        const objects::ObjectHandle h = store.find(static_cast<objects::ObjectId>(w));
        if (!store.active(h) || store.owner(h) != static_cast<int32_t>(player)) continue;
        const objects::ObjectId id = store.id(h);
        if (!abilities_->has_object(id) || std::find(out.begin(), out.end(), id) != out.end()) continue;
        out.push_back(id);
    }
    return out;
}

// [port: Gabriel] queueable unit actions: a queued ability command appends one Ability entry per eligible user
// (idle users with an empty queue run it at once, as one command); a plain one clears its users' queues first.
// the battle's one validate-and-apply order entry (tactical_battle.hpp apply_order). The unit orders are the
// player's order API (formerly the switch of apps/game route_battle_order); everything else is handle_command's.
cmd::RejectReason TacticalBattle::apply_order(TacticalMode& mode, uint8_t player, const cmd::EventData& ev,
                                              std::span<const objects::ObjectId> selection, SimRng& rng, AiOrderIssuer* ai) {
    using R = cmd::RejectReason;
    using T = cmd::EventType;
    if (ai) return ai_order(mode, player, ev, *ai, rng);  // #147: the AI's rules (they pass the rest back here)
    const auto finite = [](float f) { return f - f == 0.0f; };
    // Wire ids -> object ids (kNoObject / out-of-range ids dropped); the order_* functions filter ownership.
    const auto ids_of = [](const std::vector<uint32_t>& wire) {
        std::vector<objects::ObjectId> out;
        out.reserve(wire.size());
        for (const uint32_t w : wire)
            if (w != cmd::kNoObject && w <= 0x7FFFFFFFu) out.push_back(static_cast<objects::ObjectId>(w));
        return out;
    };
    const auto target_id = [](uint32_t w) {
        return (w == cmd::kNoObject || w > 0x7FFFFFFFu) ? objects::kNoObjectId : static_cast<objects::ObjectId>(w);
    };
    const std::vector<objects::ObjectId> sel(selection.begin(), selection.end());
    // legacy docs/re/P1_DOUBLE_CLICK_MOVE.md §3.2: the move events' 8-bit flags go unchanged into MoveOrder::flags; attack-move (orders
    // kept) = flag 0x01. Units: the event's list when it has one (MoveToPositionFacing / Facing), else the selection.
    const auto move = [&](const std::vector<objects::ObjectId>& list, float x, float y, float facing, bool switch_locomotor) {
        if (!finite(x) || !finite(y)) return R::InvalidPosition;
        const uint8_t flags = static_cast<uint8_t>(ev.u("flags") & 0xFFu);
        const bool attack_move = (flags & mv::kMoveFlagAttackMove) != 0;
        const float face = finite(facing) ? facing : mv::kNoFacing;
        // [port] fleet groups: the selected members of locked groups move as blocks to their slots; the rest move as usual.
        std::vector<objects::ObjectId> rest;
        uint32_t blocks = 0;
        fleet_order_move(mode, player, list, x, y, rng, face, attack_move, ev.queued(), flags, rest, blocks);
        fleet_interrupt(rest);
        if (blocks > 0 && rest.empty()) return R::None;
        R r = order_move(mode, player, rest, x, y, rng, face, attack_move, ev.queued(), flags, switch_locomotor);
        if (blocks > 0 && r == R::InvalidUnit) r = R::None;  // the locked groups moved; the rest had nothing to order
        return r;
    };
    const auto units_or_selection = [&] { return ev.ids("units").empty() ? sel : ids_of(ev.ids("units")); };
    // MoveToRay / MoveToRayFacing: a = camera ray origin, b = that ray's intersection with the move plane (space: z = 0,
    // done by the UI, spec §2.2); the destination is b as sent (its quantised z is not re-intersected).
    switch (ev.type()) {
        case T::MoveToPosition:  // the 1-bit swaps Uses_Multiple_Locomotors units first (MOVEMENT §6.2)
            return move(sel, ev.f("x"), ev.f("y"), mv::kNoFacing, ev.u("switch_locomotor") != 0);
        case T::MoveToPositionFacing:  // id 47: point + final facing (angle in degrees), units list (empty: the selection)
            return move(units_or_selection(), ev.f("x"), ev.f("y"), ev.f("angle"), false);
        case T::MoveToRay:  // id 14
            return move(sel, ev.f("bx"), ev.f("by"), mv::kNoFacing, false);
        case T::MoveToRayFacing:  // id 19: the anchor's ray + plane point, final facing
            return move(sel, ev.f("bx"), ev.f("by"), ev.f("angle"), false);
        case T::Facing:  // id 20: rotate only (a land drag that started on a selected unit; Lua Turn_To_Face)
            return order_facing(mode, player, units_or_selection(), ev.f("angle"), rng);
        case T::MoveToObject:
        case T::Escort: {
            const std::vector<objects::ObjectId> list =
                (ev.type() == T::MoveToObject && !ev.ids("movers").empty()) ? ids_of(ev.ids("movers")) : sel;
            fleet_interrupt(list);  // [port] fleet groups: another order ends the block move
            return order_move_to_object(mode, player, list, target_id(ev.u("target")), rng, false, ev.queued());
        }
        case T::Attack: {
            const std::vector<objects::ObjectId> list = ev.ids("attackers").empty() ? sel : ids_of(ev.ids("attackers"));
            // Attack ref2 = 1 + HardPointType (legacy docs/re/COMMANDS.md 2): the target's first targetable hard point of that type.
            const objects::ObjectId target = target_id(ev.u("target"));
            const uint32_t ref2 = ev.u("ref2");
            const int32_t hp = ref2 > 0 ? first_hardpoint_of_type(target, static_cast<int32_t>(ref2) - 1) : -1;
            // flag0 ("double", movement byte +0x5d) and flag1 (Ctrl: the approach move's flags = 0x01) have no consumer in
            // movement / combat yet [port]: not carried.
            fleet_interrupt(list);  // [port] fleet groups
            return order_attack(mode, player, list, target, rng, hp, ev.queued());
        }
        case T::StopMovement:
            fleet_interrupt(sel);  // [port] fleet groups
            return order_stop(mode, player, sel);
        case T::Reinforce: {  // the reinforcement pad + drop point (TacticalHud BeginReinforcement -> reinforce_event)
            const uint32_t key = ev.u("unit");
            if (key == cmd::kNoObject || key > 0x7FFFFFFFu) return R::InvalidUnit;
            return order_reinforce(mode, player, static_cast<objects::ObjectId>(key), ev.f("x"), ev.f("y"), rng);
        }
        case T::Retreat:  // the retreat dialog's confirm (GameScreens): the retreat coordinator (BT 3.4)
            // trl2 t04 (MCX4_PRES_RE_ANSWERS_2 Q4.2): request 0 = the cancel (RetreatEvent flag -> slot 15, by_player 1).
            if (ev.u("request") == 0) return cancel_retreat(static_cast<int32_t>(player), true) ? R::None : R::NotAllowed;
            return request_retreat(static_cast<int32_t>(player)) ? R::None : R::NotAllowed;
        default: return handle_command(mode, player, ev, rng);  // garrisons, sell, build, abilities, special weapons, ...
    }
}

cmd::RejectReason TacticalBattle::handle_command(TacticalMode& mode, uint8_t player, const cmd::EventData& ev, SimRng& rng) {
    using R = cmd::RejectReason;
    using T = cmd::EventType;
    if (finished_ || !abilities_) return R::NotAllowed;
    const T t = ev.type();
    if (t == T::Garrison || t == T::MoveToGarrison) return s4_command(mode, player, ev, rng);  // S4 garrisons
    // battle host: TacticalBuildEvent (33) / TacticalSell (34) - L1_S4_REMAINING §3.6; b0147: a non-human player's build is
    // never charged (0x42edf0 charge 0: the AI pays at plan accept), a human pays at the build (tactical_build).
    if (t == T::Production) return hg_production_command(mode, player, ev);  // station production, every battle (#660)
    if (t == T::SetupPhaseMove || t == T::SetupPhaseTriggerEnd) return fog_setup_command(mode, player, ev);  // FOWF t05
    if (t == T::TacticalBuild) {
        const uint32_t pw = ev.u("pad"), tw = ev.u("type_index");
        if (pw == cmd::kNoObject || pw > 0x7FFFFFFFu) return R::InvalidTarget;
        const bool ai = player >= galaxy_->players().size() || !galaxy_->players()[player].human;
        return tactical_build(mode, player, static_cast<objects::ObjectId>(pw), static_cast<objects::TypeIndex>(tw), rng, ai);
    }
    if (t == T::TacticalSell) {
        const uint32_t ow = ev.u("object");
        if (ow == cmd::kNoObject || ow > 0x7FFFFFFFu) return R::InvalidUnit;
        return tactical_sell(mode, player, static_cast<objects::ObjectId>(ow));
    }
    // --- OI abilities: RepairHardpointEvent (45, 0x4308b0): adds the event player as a repairer of the hardpoint; no
    // ownership or credit check at command time, no cancel (TACTICAL_GAPS §1.12) ---
    if (t == T::RepairHardpoint) {
        const uint32_t ow = ev.u("object");
        if (ow == cmd::kNoObject || ow > 0x7FFFFFFFu) return R::InvalidUnit;
        return abilities_->repair_hardpoint(static_cast<objects::ObjectId>(ow), ev.u("hardpoint"), static_cast<int32_t>(player))
                   ? R::None
                   : R::InvalidTarget;
    }
    // --- end OI abilities ---
    // S8 t26 (TACTICAL_COMBAT §3.1.1 "Fire-at-position order", command 25 execute 0x40a3b0): readiness >= 0.99, point = the
    // command position when "at position" is set or there is no target object, else the target's bare position; then
    // Fire_Lobbing_At_Position (sw_fire_lobbing_at), then the destroy-after sweep (every live object of the
    // weapon's owner with DUMMY_DESTROY_AFTER_SPECIAL_WEAPON_FIRED 0x67, a copy of the owner's list in its order, killed
    // silently) [M: after an accepted order only, as the Lua binding]. [port] Lobbing superweapons of the issuing player
    // only.
    if (t == T::SpecialWeaponFire) {
        const uint32_t ww = ev.u("weapon");
        if (ww == cmd::kNoObject || ww > 0x7FFFFFFFu) return R::InvalidUnit;
        const objects::ObjectStore& store = mode.primary();
        const objects::ObjectHandle wh = store.find(static_cast<objects::ObjectId>(ww));
        if (!store.alive(wh) || store.owner(wh) != static_cast<int32_t>(player)) return R::InvalidUnit;
        const objects::ObjectId wid = store.id(wh);
        static const objects::BehaviorTypeId kDestroyAfter = objects::behavior_type_id("DUMMY_DESTROY_AFTER_SPECIAL_WEAPON_FIRED");
        auto destroy_after = [&]() {
            if (kDestroyAfter == objects::kNoBehavior) return;
            const auto owned = store.owned_by(store.owner(wh));
            const std::vector<objects::ObjectHandle> list(owned.begin(), owned.end());
            for (const objects::ObjectHandle h : list)
                if (store.alive(h) && store.has_behavior(h, kDestroyAfter)) bt_kill_silently(mode, h);
        };
        // #460 (0x40a3b0 [H]): a target object for a SPECIAL_WEAPON object or a space station: readiness, the
        // SpecialWeaponsAllowed gate (0x527620), then the fire at the object (0x491cd0, no begin targeting: 0x491b40 is the
        // Lua Fire_Special_Weapon path's) or the station's special-weapon hard point (can-fire test 0x386220 + assign,
        // 0x3822e0). The destroy-after sweep runs whatever the fire returns (0x40a5b2 / 0x40a565 -> 0x40a5b7); a refused
        // fire is InvalidTarget after it.
        if (ev.u("at_position") == 0 && !(combat_ && combat_->fires_at_position(wid))) {
            const uint32_t tw = ev.u("target");
            const objects::ObjectHandle th = tw == cmd::kNoObject || tw > 0x7FFFFFFFu ? objects::ObjectHandle{} : store.find(static_cast<objects::ObjectId>(tw));
            if (!store.alive(th)) return R::InvalidTarget;
            const objects::ObjectId tid = store.id(th);
            const auto swept = [&](bool fired) {  // 0x40a5b7: the sweep, then the fire's outcome
                destroy_after();
                return fired ? R::None : R::InvalidTarget;
            };
            if ((l1_.special_weapons().kinds(wid) & ta::kSwSpecialWeapon) != 0) {
                if (l1_.special_weapons().readiness(wid, frame_) < 1.0f) return R::AbilityNotReady;
                if (!special_weapons_allowed(static_cast<int32_t>(player))) return R::NotAllowed;
                return swept(sw_fire_at_object(mode, wid, tid));
            }
            if (combat_ && combat_->special_weapon_readiness(wid) >= 0.0f) {
                if (combat_->special_weapon_readiness(wid) < 1.0f) return R::AbilityNotReady;
                if (!special_weapons_allowed(static_cast<int32_t>(player))) return R::NotAllowed;
                return swept(combat_->special_weapon_fire(wid, tid));
            }
            return R::Unhandled;
        }
        if (!combat_ || !combat_->fires_at_position(wid)) return R::Unhandled;
        if (l1_.special_weapons().readiness(wid, frame_) < 0.99f) return R::AbilityNotReady;
        Vec3 at{ev.f("x"), ev.f("y"), ev.f("z")};
        if (ev.u("at_position") == 0) {
            const uint32_t tw = ev.u("target");
            const objects::ObjectHandle th = tw == cmd::kNoObject || tw > 0x7FFFFFFFu ? objects::ObjectHandle{} : store.find(static_cast<objects::ObjectId>(tw));
            if (store.alive(th)) at = store.position(th);
        }
        if (!sw_fire_lobbing_at(mode, wid, at)) return R::NotAllowed;
        destroy_after();
        return R::None;
    }
    // cu9g t02 (HUD_GAPS §9.7, command 28 execute 0x5246d0): land only (no bombing-run manager in space). The point is the
    // dequantized wire value (the original's q1..q3 round trip); a valid target starts the run (0x492d60). No RNG.
    // Outcomes: no record / space -> NotAllowed, invalid point -> InvalidPosition (both silent in the original),
    // valid point but the run is not available -> AbilityNotReady (the original logs it and plays the GUI error SFX for
    // the local issuer; the app does that from this reason).
    if (t == T::BombingRun) {
        if (space_ || !l1_.battle_mode()) return R::NotAllowed;
        const bool has_record = l1_.has_bombing_run(static_cast<int32_t>(player));
        if (!has_record) return R::NotAllowed;
        const Vec3 at{ev.f("x"), ev.f("y"), ev.f("z")};
        if (!bombing_run_target_valid(static_cast<int32_t>(player), at)) return R::InvalidPosition;
        if (!bombing_run_available(static_cast<int32_t>(player))) return R::AbilityNotReady;
        return start_bombing_run(mode, static_cast<int32_t>(player), at) ? R::None : R::NotAllowed;
    }
    // #717 (command 54 PlanetaryBombard, execute 0x52aff0 [H]): the human orbital bombardment, land only (no
    // PlanetaryBombardManager in space). The point is the dequantized wire value, |z| < 0.0001 snapped to 0; 0x528a70
    // tests it and 0x528140 starts the strike. Outcomes as BombingRun: no record / space -> NotAllowed, invalid point ->
    // InvalidPosition, not available -> AbilityNotReady (the original logs it and plays the local error SFX); else
    // start_bombardment, which draws the scatter cursor (one RNG draw), as the AI's and Lua's starts do.
    if (t == T::PlanetaryBombard) {
        if (space_ || !l1_.battle_mode()) return R::NotAllowed;
        const int32_t p = static_cast<int32_t>(player);
        if (!l1_.enabled_bombardment(p)) return R::NotAllowed;
        Vec3 at{ev.f("x"), ev.f("y"), ev.f("z")};
        if (std::fabs(at.z) < 0.0001f) at.z = 0.0f;
        if (!bombardment_target_valid(p, at)) return R::InvalidPosition;
        if (!bombardment_available(p)) return R::AbilityNotReady;
        return start_bombardment(mode, p, at, rng) ? R::None : R::NotAllowed;
    }
    // #718 (command 38 TacticalSuperWeapon, execute 0x5d6cd0 [H]): the weapon must be the issuer's and carry the TSW
    // behaviour; op 2 -> 0x42a200, Fire (the planet gate 0x42a720, state 4 with a target -> 5): tsw_fire, the AI's and
    // Lua's path; op 1 -> 0x42a140, a target acquired from state 0 (-> 2). [port] the port's TSW is in state 0 only before
    // its first service (which acquires on its own) and after its release, when 0x42a140 finds no live target dummy
    // either, so op 1 has nothing to do: NotAllowed, as a refused Fire. No RNG.
    if (t == T::TacticalSuperWeapon) {
        const uint32_t ww = ev.u("weapon");
        if (ww == cmd::kNoObject || ww > 0x7FFFFFFFu) return R::InvalidUnit;
        const objects::ObjectStore& store = mode.primary();
        const objects::ObjectHandle wh = store.find(static_cast<objects::ObjectId>(ww));
        if (!store.alive(wh) || store.owner(wh) != static_cast<int32_t>(player)) return R::InvalidUnit;
        const objects::ObjectId wid = store.id(wh);
        if (tsw_state(wid) < 0) return R::InvalidUnit;
        if (ev.u("op") == 2) return tsw_fire(wid) ? R::None : R::NotAllowed;
        return R::NotAllowed;
    }
    if (t != T::SetUnitAbilityMode && t != T::TacticalSpecialAbility && t != T::TacticalSpecialAbilityWithDummyTarget &&
        t != T::SetAbilityAutofire)
        return R::Unhandled;
    const char* list = (t == T::TacticalSpecialAbility || t == T::TacticalSpecialAbilityWithDummyTarget) ? "users" : "units";
    if (!ev.queued()) {
        if (!fleet_state_.orders_empty()) end_for_order(NewOrder::AbilityCommand, owned_ids(mode, player, ev.ids(list)));
        return handle_ability(mode, player, ev, rng);
    }
    const std::vector<objects::ObjectId> ids = owned_ids(mode, player, ev.ids(list));
    if (ids.empty()) return R::InvalidUnit;
    const objects::ObjectStore& store = mode.primary();
    QueuedOrder q;
    q.kind = QueuedOrder::Kind::Ability;
    q.player = player;
    if (t == T::TacticalSpecialAbility) {
        const uint32_t w = ev.u("target");
        const objects::ObjectHandle th = w <= 0x7FFFFFFFu ? store.find(static_cast<objects::ObjectId>(w)) : objects::ObjectHandle{};
        if (!store.alive(th)) return R::InvalidTarget;
        q.target = store.id(th);
        const Vec3 p = store.position(th);
        q.x = p.x;
        q.y = p.y;
    } else if (t == T::TacticalSpecialAbilityWithDummyTarget) {
        if (tables_state_.dummy_type < 0) return R::NotAllowed;
        q.x = ev.f("x");
        q.y = ev.f("y");
    }
    q.ability = ev;
    q.ability.set_queued(false);
    const std::vector<objects::ObjectId> now = enqueue(ids, q);
    if (now.empty()) return R::None;
    cmd::EventData run = q.ability;
    std::vector<uint32_t> wire;
    for (const objects::ObjectId id : now) wire.push_back(static_cast<uint32_t>(id));
    run.set_ids(list, std::move(wire));
    return handle_ability(mode, player, run, rng);
}

cmd::RejectReason TacticalBattle::handle_ability(TacticalMode& mode, uint8_t player, const cmd::EventData& ev, SimRng& rng) {
    using R = cmd::RejectReason;
    using T = cmd::EventType;
    if (finished_ || !abilities_) return R::NotAllowed;
    objects::ObjectStore& store = mode.primary();
    auto object_of = [&store](uint32_t w) -> tc::ObjectId {
        if (w == cmd::kNoObject || w > 0x7FFFFFFFu) return tc::kNoObject;
        const objects::ObjectHandle h = store.find(static_cast<objects::ObjectId>(w));
        return store.alive(h) ? store.id(h) : tc::kNoObject;
    };
    switch (ev.type()) {
        case T::SetUnitAbilityMode: {  // 43
            const auto ids = owned_ids(mode, player, ev.ids("units"));
            if (ids.empty()) return R::InvalidUnit;
            ++stats_.ability_commands;
            const uint32_t n = abilities_->set_unit_ability_mode(ids, static_cast<uint8_t>(ev.u("ability")), ev.u("on") != 0, frame_,
                                                                 object_of(ev.u("object")));
            if (n > 0 && ev.u("play_response") != 0)  // presentation feed (the toggle lines)
                records_.ability_toggles_.push_back({static_cast<int32_t>(player), static_cast<uint8_t>(ev.u("ability")), ev.u("on") != 0});
            return n > 0 ? R::None : R::AbilityNotReady;
        }
        case T::TacticalSpecialAbility: {  // 40
            const auto users = owned_ids(mode, player, ev.ids("users"));
            const tc::ObjectId target = object_of(ev.u("target"));
            if (users.empty()) return R::InvalidUnit;
            if (target == tc::kNoObject) return R::InvalidTarget;
            ++stats_.ability_commands;
            const uint32_t hp = ev.u("id2");  // [port] the hardpoint index field (COMMANDS 2.2: "id32")
            const uint32_t n = abilities_->targeted_ability(users, static_cast<uint8_t>(ev.u("ability")), target,
                                                            hp < 64 ? static_cast<int32_t>(hp) : -1, frame_);
            return n > 0 ? R::None : R::AbilityNotReady;
        }
        case T::TacticalSpecialAbilityWithDummyTarget: {  // 57: Dummy_Barrage_Target at the ground point
            const auto users = owned_ids(mode, player, ev.ids("users"));
            if (users.empty()) return R::InvalidUnit;
            if (tables_state_.dummy_type < 0) return R::NotAllowed;
            const Vec3 at{ev.f("x"), ev.f("y"), ev.f("z")};
            const objects::ObjectId dummy = spawn_dummy_target(mode, static_cast<int32_t>(player), at, rng);  // wave 2b: shared
            // S8 t10 (LOB_SOLVER §3.5 "MARKER removal"): a Remote_Bomb marker has no lifetime - only the toss kills it
            // (MarkerTossed); it stays when the toss never happens. [port] the other abilities' markers keep the expiry.
            // A refused command (no user took the ability) leaves the marker on the normal expiry.
            ++stats_.ability_commands;
            const uint32_t n = abilities_->targeted_ability(users, static_cast<uint8_t>(ev.u("ability")), dummy, -1, frame_);
            if (n > 0 && ev.u("ability") == static_cast<uint32_t>(ta::kPlaceRemoteBomb) && dummy != objects::kNoObjectId && !visuals_.dummies.empty() && visuals_.dummies.back().id == dummy)
                visuals_.dummies.back().frame = 0xFFFFFFFFu;
            return n > 0 ? R::None : R::AbilityNotReady;
        }
        case T::SetAbilityAutofire: {  // 58
            const auto ids = owned_ids(mode, player, ev.ids("units"));
            if (ids.empty()) return R::InvalidUnit;
            ++stats_.ability_commands;
            abilities_->set_autofire(ids, static_cast<uint8_t>(ev.u("ability")), ev.u("on") != 0);
            return R::None;
        }
        default: return R::Unhandled;
    }
}

// --- L1/S4 wave 2b story hook: the command-57 Dummy_Barrage_Target (moved out of handle_command, unchanged) ---
// [port] owned by the issuer's enemy side (attack orders need an enemy target), never auto-targeted, invulnerable;
// not in the spatial trees.
objects::ObjectId TacticalBattle::spawn_dummy_target(TacticalMode& mode, int32_t player, Vec3 at, SimRng& rng) {
    if (tables_state_.dummy_type < 0 || !abilities_) return objects::kNoObjectId;
    objects::ObjectStore& store = mode.primary();
    const int32_t owner = player == req_.info.attacker ? req_.info.defender : req_.info.attacker;
    objects::SpawnParams sp;
    sp.type = static_cast<objects::TypeIndex>(tables_state_.dummy_type);
    sp.owner = owner;
    sp.position = at;
    const objects::ObjectHandle h = store.create(sp);
    tc::UnitSpawn cs;
    cs.id = store.id(h);
    cs.desc = desc_of(static_cast<uint32_t>(tables_state_.dummy_type));
    cs.owner = owner;
    cs.position = tv(at);
    cs.flags = tc::kUnitInvulnerable | tc::kUnitSkipTargeting;
    abilities_->add_unit(cs, cs.desc, frame_, rng);
    visuals_.dummies.push_back({cs.id, h, frame_});
    ++stats_.dummies;
    return cs.id;
}

}  // namespace alamo::sim
