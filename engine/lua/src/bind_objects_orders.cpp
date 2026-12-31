#include "bind_objects_internal.hpp"

namespace alamo::lua {

using namespace object_bindings;

namespace object_bindings {

// ---------------------------------------------------------------- orders

#if ALAMO_LUA_HAVE_COMMANDS
uint32_t wire(ObjectId id) { return static_cast<uint32_t>(id); }
#endif

void put_u32(std::vector<uint8_t>& out, uint32_t v) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>((v >> (8 * i)) & 0xFFu));
}

// Lua-only orders (object_bridge.hpp LuaOrder): PortExtension with the 24-byte payload.
Event lua_order(LuaOrder kind, ObjectId object, ObjectId target, Vec3 p, uint32_t arg) {
    std::vector<uint8_t> data;
    put_u32(data, static_cast<uint32_t>(object));
    put_u32(data, static_cast<uint32_t>(target));
    put_u32(data, std::bit_cast<uint32_t>(p.x));
    put_u32(data, std::bit_cast<uint32_t>(p.y));
    put_u32(data, std::bit_cast<uint32_t>(p.z));
    put_u32(data, arg);
#if ALAMO_LUA_HAVE_COMMANDS
    return commands::ev::port_extension(static_cast<uint16_t>(kLuaOrderSubtype + static_cast<uint16_t>(kind)), data);
#else
    (void)kind;
    return {};
#endif
}

Event ev_move_to_object(objects::ModeKind mode, ObjectId self, ObjectId target) {
#if ALAMO_LUA_HAVE_COMMANDS
    // Galactic: the explicit single-object hop (MoveObjectToObject, legacy docs/re/COMMANDS.md §2.1 "AI/Lua moves").
    if (mode == objects::ModeKind::Galactic) return commands::ev::move_object_to_object(wire(self), wire(target));
    return commands::ev::move_to_object(wire(target), {wire(self)});
#else
    (void)mode; (void)self; (void)target;
    return {};
#endif
}
Event ev_facing(ObjectId self, float angle) {
#if ALAMO_LUA_HAVE_COMMANDS
    commands::EventData e(commands::EventType::Facing);
    e.set_f("angle", angle).set_ids("units", {wire(self)});
    return e;
#else
    (void)self; (void)angle;
    return {};
#endif
}
Event ev_garrison(ObjectId unit, ObjectId garrison) {
#if ALAMO_LUA_HAVE_COMMANDS
    commands::EventData e(commands::EventType::Garrison);
    e.set("unit", wire(unit)).set("garrison", wire(garrison));
    return e;
#else
    (void)unit; (void)garrison;
    return {};
#endif
}
Event ev_ability_mode(ObjectId self, uint8_t ability, bool on, ObjectId target, Vec3 p) {
#if ALAMO_LUA_HAVE_COMMANDS
    commands::EventData e(commands::EventType::SetUnitAbilityMode);
    e.set("ability", ability).set("on", on ? 1u : 0u).set("object", wire(target));
    e.set_f("x", p.x).set_f("y", p.y).set_f("z", p.z).set_ids("units", {wire(self)});
    return e;
#else
    (void)self; (void)ability; (void)on; (void)target; (void)p;
    return {};
#endif
}
Event ev_autofire(ObjectId self, uint8_t ability, bool on) {
#if ALAMO_LUA_HAVE_COMMANDS
    commands::EventData e(commands::EventType::SetAbilityAutofire);
    e.set_ids("units", {wire(self)}).set("ability", ability).set("on", on ? 1u : 0u);
    return e;
#else
    (void)self; (void)ability; (void)on;
    return {};
#endif
}
Event ev_sell(objects::ModeKind mode, ObjectId self) {
#if ALAMO_LUA_HAVE_COMMANDS
    commands::EventData e(mode == objects::ModeKind::Galactic ? commands::EventType::GalacticSell
                                                              : commands::EventType::TacticalSell);
    e.set("object", wire(self));
    return e;
#else
    (void)mode; (void)self;
    return {};
#endif
}

// Runs an order on the direct path. Returns the order serial (0 = no bridge: nothing issued).
// Issuer: the ordered object's owner (0 when it has none) [inferred: the original's Lua path sets
// the player of the event to the unit's owner].
uint32_t issue(Call& c, ObjectHandle h, const Event& e) {
    ObjectBridge* b = bridge(c);
    if (!b) return 0;
    const uint32_t serial = ++b->orders_issued;
    b->state(store(c)->id(h)).has_orders = true;
#if ALAMO_LUA_HAVE_COMMANDS
    if (b->pipeline) {
        const int32_t owner = store(c)->owner(h);
        const uint16_t player = (owner >= 0 && owner < commands::kMaxPlayerSlots) ? static_cast<uint16_t>(owner) : uint16_t{0};
        b->pipeline->execute_direct(c.vm->frame, player, commands::CommandSource::Script, e);
    }
#else
    (void)e;
#endif
    return serial;
}

// BlockingStatus for BlockOnCommand: id = object, value = order serial (0 = nothing to wait for).
int push_block(Call& c, ObjectId object, uint32_t serial) {
    Ud u;
    u.cls = cls_blocking();
    u.id = object;
    u.value = serial;
    detail::push_engine_userdata(c.L, u);
    return 1;
}
int issue_and_block(Call& c, const Event& e) {
    const uint32_t serial = issue(c, self_object(c), e);
    return push_block(c, c.self->id, serial);
}

// ---------------------------------------------------------------- orders

// q6 t03 (legacy docs/re/LUA_API.md "Unit order bindings: target arguments"): GameObjectWrapper Attack_Target (0x5730f0) and
// Move_To / Attack_Move / Guard_Target (Move_Internal 0x57da90, flags 0 / 1 / 2). Argument errors are script errors
// (Call::script_error_stop: logged, nothing returned, no unwind; the script stops after the current thread), warnings only
// log. The dispatcher's dead-caller check is off for these four (bindings.cpp): the bindings handle it as the spec says.
// [port] not modelled: the movement coordinator / formation (steps 6), the per-unit attack test 0x38d730 ("unable to
// attack") and the team-container expansion of step 7 (the battle host expands team containers itself), the space
// collision-type string (read past, not validated), the optional distance number of Attack_Move / Guard_Target.

// The units of an order: a Lua table at argument 1 (its live GameObjectWrapper entries, table order) or the caller alone.
// `dest` = the destination argument (2 after a table, else 1). A non-object entry: Move_Internal -> script error "Entry
// %d in unit array is not a gameobject." (the loop carries on); Attack_Target -> the copy-pasted warning; skipped.
struct OrderUnits {
    std::vector<ObjectHandle> units;
    int dest = 1;
};
OrderUnits order_units(Call& c, const char* who, bool move_internal) {
    OrderUnits u;
    if (!c.has(1) || lua_type(c.L, c.idx(1)) != LUA_TTABLE) {
        u.units.push_back(self_object(c));
        return u;
    }
    u.dest = 2;
    const int t = c.idx(1);
    const int n = luaL_getn(c.L, t);
    for (int k = 1; k <= n; ++k) {
        lua_rawgeti(c.L, t, k);
        const Ud* ud = lua_type(c.L, -1) == LUA_TUSERDATA ? static_cast<const Ud*>(lua_touserdata(c.L, -1)) : nullptr;
        const bool is_object = ud && ud->cls == detail::cls_game_object();
        const bool alive = is_object && detail::object_alive(*c.vm, *ud);
        const ObjectHandle h = alive ? detail::object_handle(*ud) : ObjectHandle{};
        lua_pop(c.L, 1);
        if (!is_object) {
            if (move_internal)
                c.script_error_stop("GameObjectWrapper::%s -- Entry %d in unit array is not a gameobject.", who, k);
            else
                c.vm->message("SCRIPT WARNING: Find_Best_Local_Threat_Center -- invalid type for entry at index " +
                              std::to_string(k) + " in object table.");
            continue;
        }
        if (h) u.units.push_back(h);  // dead entries: skipped silently
    }
    return u;
}

// Issues one order per unit (unit-table orders) or the caller's order; the BlockingStatus waits on the first unit's
// [port: the original's single UnitMovementBlockStatus covers them all].
int issue_each(Call& c, const std::vector<ObjectHandle>& units, const std::function<Event(ObjectId)>& order) {
    ObjectId first = objects::kNoObjectId;
    uint32_t first_serial = 0;
    for (const ObjectHandle h : units) {
        const ObjectId id = store(c)->id(h);
        const uint32_t serial = issue(c, h, order(id));
        if (first == objects::kNoObjectId) {
            first = id;
            first_serial = serial;
        }
    }
    return push_block(c, first, first_serial);
}

// Galactic Move_To = Move_Galactic 0x57d8c0 (legacy docs/re/MCX8_BINDINGS_OBJECTS.md §Move_To in galactic) [H]: a dead caller
// does nothing; exactly 1 argument, a planet (a GameObjectWrapper or an AI target whose object has PLANET); the caller
// must be a fleet. Then the fleet move to the planet (MoveObjectToObject) and its blocking status.
int galactic_move_to(Call& c) {
    if (!detail::object_alive(*c.vm, *c.self)) return 0;
    if (c.nargs != 1)
        return c.script_error_stop("GameObjectWrapper::Move_Galactic -- invalid number of parameters.  Expected 1, got %d.", c.nargs);
    const objects::ObjectStore* st = store(c);
    ObjectHandle planet{};
    if (const Ud* o = c.userdata(1, detail::cls_game_object())) {
        if (detail::object_alive(*c.vm, *o)) planet = detail::object_handle(*o);
    } else if (const detail::AiTargetArg a = detail::ai_target_arg(c, 1); a.is_target && !a.dead) {
        planet = a.object;
    }
    if (!planet || !st->has_behavior(planet, objects::beh::Planet))
        return c.script_error_stop("GameObjectWrapper::Move_Galactic -- invalid type for parameter 1.  Expected planet.");
    if (!st->has_behavior(self_object(c), objects::beh::Fleet))
        return c.script_error_stop("GameObjectWrapper::Move_Galactic -- this function is only valid on fleets.");
    return issue_and_block(c, ev_move_to_object(st->mode(), c.self->id, st->id(planet)));
}

enum MoveFlags : int { kMoveTo = 0, kAttackMove = 1, kGuardTarget = 2 };

int move_internal(Call& c, int flags, const char* who) {
    objects::ObjectStore* st = store(c);
    if (st->mode() == objects::ModeKind::Galactic) {
        if (flags == kMoveTo) return galactic_move_to(c);
        return c.script_error_stop("GameObjectWrapper::%s -- this command is only supported in tactical modes", who);
    }
    if (!detail::object_alive(*c.vm, *c.self)) return c.script_error_stop("GameObjectWrapper::%s -- this object is already dead", who);
    if (detail::movement_locked(c, c.self->id)) return locked_orders_warning(c);
    const OrderUnits u = order_units(c, who, true);
    const int d = u.dest;
    const ObjectHandle self = self_object(c);
    const ObjectHandle self_container = container_of(c, self);
    // Attack_Move / Guard_Target take an object target unless it is the caller or the caller's container (then its
    // position).
    auto object_target = [&](ObjectHandle o) { return (o && o != self && o != self_container) ? o : ObjectHandle{}; };
    Vec3 p{};
    ObjectHandle target{};
    std::vector<ObjectHandle> tf_units;
    if (const detail::AiTargetArg a = detail::ai_target_arg(c, d); a.is_target) {
        // [port] a region target without a host position counts as dead (nothing to move to).
        if (a.dead || !a.has_position) return c.script_error_stop("GameObjectWrapper::%s -- Target is already dead.", who);
        p = a.position;
        target = flags == kMoveTo ? a.object : object_target(a.object);
    } else if (const Ud* o = c.userdata(d, detail::cls_game_object())) {
        if (!detail::object_alive(*c.vm, *o)) return c.script_error_stop("GameObjectWrapper::%s -- Target is already dead.", who);
        const ObjectHandle h = detail::object_handle(*o);
        p = st->position(h);
        target = flags == kMoveTo ? h : object_target(h);
    } else if (detail::ai_task_force_units(c, d, tf_units)) {
        // TaskForceClass: its position vf+0x170 (0x5fcc60, legacy docs/re/AI_TACTICAL.md §7.3.2 [H]): the mean of its live
        // members, summed in member order and scaled by a reciprocal; (0, 0, 0) with none, never an error (#51 t01).
        // Move_To and Attack_Move go to that position; Guard_Target guards the first member that is not the caller or its
        // container. The same arithmetic as the tactical AI's TacticalAiWorld::Impl::tf_center (tf_units are its live
        // members, in member order): keep the two together.
        for (const ObjectHandle member : tf_units) {
            const Vec3 at = st->position(member);
            p.x += at.x;
            p.y += at.y;
            p.z += at.z;
        }
        if (!tf_units.empty()) {
            const float f = 1.0f / static_cast<float>(tf_units.size());
            p.x *= f;
            p.y *= f;
            p.z *= f;
        }
        if (flags == kGuardTarget)
            for (const ObjectHandle m : tf_units)
                if ((target = object_target(m))) break;
    } else if (const Ud* pw = c.userdata(d, cls_position())) {
        p = position_of(*pw);
    } else {
        const std::string name(object_type_name(c, self));
        return c.script_error_stop("GameObjectWrapper::%s -- Parameter 1 is not a valid destination for unit %s", who, name.c_str());
    }
    // Space only: an optional collision-type string [port: read past]; then an optional number.
    int k = d + 1;
    if (st->mode() == objects::ModeKind::Space && c.is_string(k)) ++k;
    if (u.units.empty()) {
        c.vm->message(std::string("SCRIPT WARNING: GameObjectWrapper::") + who + " -- failed to move any objects");
        return 0;
    }
    const ObjectId tid = target ? st->id(target) : objects::kNoObjectId;
    if (flags == kAttackMove) return issue_each(c, u.units, [&](ObjectId id) { return lua_order(LuaOrder::AttackMove, id, tid, p, 0); });
    if (flags == kGuardTarget) return issue_each(c, u.units, [&](ObjectId id) { return lua_order(LuaOrder::Guard, id, tid, p, 0); });
    // Move_To. REMAINING_GAPS §4.2: Move_Internal's optional numeric threat threshold T, carried as the order's arg
    // (float bits; 0 = off). An object target is a move to a snapshot of its position either way (LUA_API Move_Internal:
    // flags 0 -> kind 1 [H]; s78n t26 review round 2: the battle host no longer follows a MoveToObject order).
    if (c.is_number(k)) {
        const float t = static_cast<float>(c.number(k));
        const uint32_t bits = t != 0.0f ? std::bit_cast<uint32_t>(t) : 0u;
        return issue_each(c, u.units, [&](ObjectId id) { return lua_order(LuaOrder::MoveTo, id, tid, p, bits); });
    }
    if (target) return issue_each(c, u.units, [&](ObjectId id) { return ev_move_to_object(st->mode(), id, tid); });
    return issue_each(c, u.units, [&](ObjectId id) { return lua_order(LuaOrder::MoveTo, id, objects::kNoObjectId, p, 0); });
}

int m_move_to(Call& c) { return move_internal(c, kMoveTo, "Move_To"); }
int m_attack_move(Call& c) { return move_internal(c, kAttackMove, "Attack_Move"); }
int m_guard_target(Call& c) { return move_internal(c, kGuardTarget, "Guard_Target"); }

int m_attack_target(Call& c) {
    static constexpr const char* kWho = "GameObjectWrapper::Attack_Target -- ";
    if (store(c)->mode() == objects::ModeKind::Galactic)
        return c.script_error_stop("%sthis command is only supported in tactical modes", kWho);
    if (c.nargs < 1) return c.script_error_stop("%sinvalid number of parameters. Expected %d, got %d.", kWho, 1, c.nargs);
    if (!detail::object_alive(*c.vm, *c.self)) return 0;  // a dead caller: nothing, no error
    if (detail::movement_locked(c, c.self->id)) return locked_orders_warning(c);
    const bool table = lua_type(c.L, c.idx(1)) == LUA_TTABLE;
    if (table && c.nargs < 2) return c.script_error_stop("%sinvalid number of parameters. Expected %d, got %d.", kWho, 2, c.nargs);
    const int d = table ? 2 : 1;
    ObjectHandle target{};
    if (const detail::AiTargetArg a = detail::ai_target_arg(c, d); a.is_target) {
        if (a.dead) return c.script_error_stop("%sTarget is already dead.", kWho);
        if (!a.object) return c.script_error_stop("%sdestination is not valid for an attack command.", kWho);
        target = a.object;
    } else if (const Ud* t = c.userdata(d, detail::cls_game_object())) {
        if (!detail::object_alive(*c.vm, *t)) return c.script_error_stop("%sTarget is already dead.", kWho);
        target = detail::object_handle(*t);
    } else {
        const std::string name(object_type_name(c, self_object(c)));
        return c.script_error_stop("%sParameter 1 is not a valid destination for unit %s", kWho, name.c_str());
    }
    OrderUnits u = order_units(c, "Attack_Target", false);
    // Table attackers are sorted by object id (ascending; the caller alone needs no sort).
    std::stable_sort(u.units.begin(), u.units.end(),
                     [&c](ObjectHandle a, ObjectHandle b) { return store(c)->id(a) < store(c)->id(b); });
    const ObjectId tid = store(c)->id(target);
    if (u.units.empty()) return push_block(c, c.self->id, 0);  // the status is returned even with no attacker
#if ALAMO_LUA_HAVE_COMMANDS
    std::vector<uint32_t> attackers;
    for (const ObjectHandle h : u.units) attackers.push_back(wire(store(c)->id(h)));
    const Event e = commands::ev::attack(wire(tid), attackers);
#else
    const Event e{};
#endif
    for (const ObjectHandle h : u.units)
        if (ScriptObjectState* s = edit_state(c, store(c)->id(h))) {
            s->attack_target = tid;
            s->has_orders = true;
        }
    const uint32_t serial = issue(c, u.units.front(), e);
    return push_block(c, store(c)->id(u.units.front()), serial);
}

int m_stop(Call& c) {
    issue(c, self_object(c), lua_order(LuaOrder::Stop, c.self->id, objects::kNoObjectId, {}, 0));
    if (ScriptObjectState* s = edit_self(c)) {
        s->has_orders = false;
        s->attack_target = objects::kNoObjectId;
    }
    return 0;
}

// Turn_To_Face(position source) (legacy docs/re/MCX8_BINDINGS_OBJECTS.md §Turn_To_Face) [H]: a dead wrapper returns nothing (the
// dispatcher), exactly 1 argument, a position from it; a Facing order and its blocking status. [port] The movement
// coordinator (and its TEAM member expansion) is the host's.
int m_turn_to_face(Call& c) {
    if (c.nargs != 1)
        return c.script_error_stop("GameObjectWrapper::Turn_To_Face -- invalid number of parameters.  Expected 1, got %d.", c.nargs);
    Vec3 p{};
    if (position_arg(c, 1, p) != PosArg::Ok)
        return c.script_error_stop("GameObjectWrapper::Turn_To_Face -- could not deduce a position to face.");
    return issue_and_block(c, ev_facing(c.self->id, heading_deg(store(c)->position(self_object(c)), p)));
}

int m_hyperspace_away(Call& c) {
    if (c.nargs > 1)
        return c.script_error_stop("GameObjectWrapper::Hyperspace_Away -- invalid number of parameters. Expected 0 or 1, got %d.", c.nargs);
    // L1 final (L1_S4_REMAINING §3.4): with the host's locomotor call, Hyperspace_Away([bool = true]) = +0x2a8(bool, 0)
    // at once (space only, a locomotor required); returns nothing.
    if (const ObjectBridge* b = bridge(c); b && b->script_hooks && b->script_hooks->hyperspace_out_link) {
        if (store(c)->mode() != objects::ModeKind::Space) return c.script_error_stop("GameObjectWrapper::Hyperspace_Away -- only valid in space mode");
        if (!store(c)->has_behavior(self_object(c), objects::beh::Locomotor))
            return c.script_error_stop("GameObjectWrapper::Hyperspace_Away -- object has no locomotor");
        b->script_hooks->hyperspace_out_link(self_object(c), 0, c.nargs == 1 ? lua_toboolean(c.L, c.idx(1)) != 0 : true);
        return 0;
    }
    const uint32_t arg = (c.nargs == 1 && to_bool(c, 1)) ? 1u : 0u;
    issue(c, self_object(c), lua_order(LuaOrder::HyperspaceAway, c.self->id, objects::kNoObjectId, {}, arg));
    return 0;
}

// 0x574b90: the next Get_Position in this script must already see the restored destination.
int m_cancel_hyperspace(Call& c) {
    if (auto* b = bridge(c); b && b->script_hooks && b->script_hooks->cancel_hyperspace) {
        if (b->script_hooks->cancel_hyperspace(self_object(c)) && b->find_state(c.self->id))
            b->state(c.self->id).hidden = false;
    } else
        issue(c, self_object(c), lua_order(LuaOrder::CancelHyperspace, c.self->id, objects::kNoObjectId, {}, 0));
    return 0;
}

int m_garrison(Call& c) {
    if (c.nargs != 1)
        return c.script_error_stop("GameObjectWrapper::Garrison -- invalid number of parameters. Expected 1, got %d.", c.nargs);
    const Ud* t = c.userdata(1, detail::cls_game_object());
    if (!t || !detail::object_alive(*c.vm, *t))
        return c.script_error_stop("GameObjectWrapper::Garrison -- invalid type for parameter 1. Expected game object or AI target.");
    issue(c, self_object(c), ev_garrison(c.self->id, t->id));
    return 0;
}

int m_leave_garrison(Call& c) {
    issue(c, self_object(c), ev_garrison(c.self->id, objects::kNoObjectId));
    return 0;
}

int m_sell(Call& c) {
    issue(c, self_object(c), ev_sell(store(c)->mode(), c.self->id));
    return 0;
}

}  // namespace object_bindings

// OI lua: TaskForceClass.Set_Targeting_Priorities(set [, filter]) on the task force's units (unit-list order): each unit
// whose type name or CategoryMask matches `filter` (none: every unit) gets GameObjectWrapper.Set_Targeting_Priorities(set)
// [inferred: 0x600060's body is not traced; shipped scripts pass a category ("Infantry", "Fighter") or a type name
// ("TIE_Crawler"), later calls overriding earlier ones for the units they match].
void detail::task_force_set_targeting_priorities(Call& c, const std::vector<objects::ObjectHandle>& units) {
    const objects::ObjectStore* st = store(c);
    const objects::GameObjectTypes* ty = types(c);
    if (!st || !c.is_string(1)) return;
    const bool filtered = c.is_string(2);
    uint64_t mask = 0;
    if (filtered && ty)
        if (const auto m = ty->enums().get(objects::EnumId::GameObjectCategory).convert(c.string(2))) mask = static_cast<uint64_t>(*m);
    for (const ObjectHandle u : units) {
        if (!st->alive(u)) continue;
        if (filtered) {
            const bool by_name = ascii_iequals(object_type_name(c, u), c.string(2));
            const bool by_cat = mask != 0 && ty && (ty->get(st->type(u), objects::tags::CategoryMask) & mask) != 0;
            if (!by_name && !by_cat) continue;
        }
        detail::call_object_method(c, u, "Set_Targeting_Priorities", c.idx(1), 1);
    }
}

}  // namespace alamo::lua
