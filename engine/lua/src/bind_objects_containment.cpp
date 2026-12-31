#include "ability_access.hpp"
#include "bind_objects_internal.hpp"

namespace alamo::lua::object_bindings {

// ---------------------------------------------------------------- L1/S4 wave 1: containment, garrisons

// A garrison holder [inferred: legacy docs/re/OBJECT_RUNTIME.md "garrison" row]: an object with a GARRISON_VEHICLE /
// GARRISON_STRUCTURE / GARRISON_HOVER behaviour or the CanContainGarrison property (OBJECT_TYPES 9.1.2).
bool garrison_holder(Call& c, ObjectHandle h) {
    static const objects::BehaviorTypeId kHolders[] = {objects::behavior_type_id("GARRISON_VEHICLE"),
                                                       objects::behavior_type_id("GARRISON_STRUCTURE"),
                                                       objects::behavior_type_id("GARRISON_HOVER")};
    const objects::ObjectStore* st = store(c);
    if (!h || !st->alive(h)) return false;
    for (const objects::BehaviorTypeId b : kHolders)
        if (b != objects::kNoBehavior && st->has_behavior(h, b)) return true;
    const objects::GameObjectTypes* ty = types(c);
    if (!ty) return false;
    const auto m = ty->enums().get(objects::EnumId::GameObjectProperties).convert("CanContainGarrison");
    return m && *m != 0 && (ty->get(st->type(h), objects::tags::Property_Flags) & static_cast<uint64_t>(*m)) != 0;
}

// Named hero test (legacy docs/re/BATTLE_TRANSITIONS.md 1.x: Is_Named_Hero, recursive through fleets / transports): the
// object's type, a Company_Units member type of it [inferred: galactic teams carry no member objects],
// or anything it contains.
bool type_is_hero(Call& c, TypeIndex t) {
    const objects::GameObjectTypes* ty = types(c);
    return ty && !ty->named_heroes(t).empty();
}
void collect_heroes(Call& c, ObjectHandle h, std::vector<ObjectHandle>& out, uint32_t depth) {
    if (depth > 8) return;
    for (const ObjectHandle m : contents_of(c, h)) {
        if (type_is_hero(c, store(c)->type(m))) out.push_back(m);
        collect_heroes(c, m, out, depth + 1);
    }
}

int push_object_table(Call& c, const std::vector<ObjectHandle>& v) {
    alamo_lua_createtable(c.L, static_cast<int>(v.size()), 0);
    if (!v.empty()) {
        const int tbl = lua_gettop(c.L);
        detail::push_object_cache_table(c.L, *c.vm);
        const int cache = lua_gettop(c.L);
        int n = 0;
        for (const ObjectHandle h : v) {
            detail::push_object_in_cache(c.L, *c.vm, h, cache);
            lua_rawseti(c.L, tbl, ++n);
        }
        lua_pop(c.L, 1);
    }
    return 1;
}

int m_is_in_garrison(Call& c) { return push_bool(c, garrison_holder(c, container_of(c, self_object(c)))); }
int m_has_garrison(Call& c) {
    return push_bool(c, garrison_holder(c, self_object(c)) && !contents_of(c, self_object(c)).empty());
}
int m_get_garrisoned_units(Call& c) {
    if (!garrison_holder(c, self_object(c))) return push_object_table(c, {});
    return push_object_table(c, contents_of(c, self_object(c)));
}
// A garrison host by behaviour only (GARRISON_VEHICLE 0x4F, GARRISON_STRUCTURE 0x50, GARRISON_HOVER 0x56): what
// Can_Garrison and Eject_Garrison look up (legacy docs/re/MCX8_BINDINGS_OBJECTS.md; the CanContainGarrison property alone is not one).
bool garrison_host_behavior(Call& c, ObjectHandle h) {
    static const objects::BehaviorTypeId kHosts[] = {objects::behavior_type_id("GARRISON_VEHICLE"),
                                                     objects::behavior_type_id("GARRISON_STRUCTURE"),
                                                     objects::behavior_type_id("GARRISON_HOVER")};
    const objects::ObjectStore* st = store(c);
    if (!h || !st->alive(h)) return false;
    for (const objects::BehaviorTypeId b : kHosts)
        if (b != objects::kNoBehavior && st->has_behavior(h, b)) return true;
    return false;
}

// What retail's contents list (0x3954b0) holds for an occupant: a squad member's TEAM container, else the unit. The bridge's
// contents_of names the members, and battle members carry no store container link, so the ability system answers.
ObjectHandle garrison_entry([[maybe_unused]] Call& c, ObjectHandle occupant) {
#if ALAMO_LUA_HAVE_ABILITIES
    const objects::ObjectStore* st = store(c);
    const ObjectId id = st->id(occupant);
    if (const AbilityAccess a = ability_system(c, id))
        if (const ObjectHandle team = st->find(a->container_of(id)); st->alive(team)) return team;
#endif
    return occupant;
}

// Can_Garrison(target) (legacy docs/re/MCX8_BINDINGS_OBJECTS.md §Can_Garrison, L1_S4_REMAINING §2.5 / §3.5) [H], in order: a
// dead wrapper returns nothing (the dispatcher); false when this object has no GARRISON_UNIT or is already garrisoned /
// in limbo (before the argument checks); exactly 1 argument; a game object or an AI target with an object (else the type
// error and then the dead-target error); a dead target is that error. False when the target has none of the three host
// behaviours; or its owner exists, is an enemy of this object's owner and its faction is not Is_Neutral; or both
// Garrison_Category masks are non-zero and share no bit. Then the capacity: the target's Num_Garrison_Slots minus its
// occupants' Garrison_Value (DUMMY_UPGRADE occupants skipped, a squad once) minus this object's representative type
// Garrison_Value must stay > 0. [port] No units walking in are reserved (the port's garrison orders have no reservation count);
// "garrisoned / in limbo" (obj +0x3a7) = inside a garrison host, or Set_In_Limbo(true).
int m_can_garrison(Call& c) {
    static const objects::BehaviorTypeId kGarrisonUnit = objects::behavior_type_id("GARRISON_UNIT");
    static const objects::BehaviorTypeId kDummyUpgrade = objects::behavior_type_id("DUMMY_UPGRADE");
    const objects::ObjectStore* st = store(c);
    const ObjectHandle self = self_object(c);
    if (kGarrisonUnit == objects::kNoBehavior || !st->has_behavior(self, kGarrisonUnit)) return push_bool(c, false);
    if (garrison_holder(c, container_of(c, self)) || state_of(c, c.self->id).in_limbo) return push_bool(c, false);
    if (c.nargs != 1)
        return c.script_error_stop("GameObjectWrapper::Can_Garrison -- invalid number of parameters.  Expected 1, got %d.", c.nargs);
    static constexpr const char* kDeadTarget = "GameObjectWrapper;:Can_Garrison - target is already dead.";
    ObjectHandle target{};
    if (const Ud* t = c.userdata(1, detail::cls_game_object())) {
        if (detail::object_alive(*c.vm, *t)) target = detail::object_handle(*t);
    } else if (const detail::AiTargetArg a = detail::ai_target_arg(c, 1); a.is_target && (a.dead || a.object)) {
        target = a.dead ? ObjectHandle{} : a.object;
    } else {
        c.script_error_stop("GameObjectWrapper::Can_Garrison -- invalid type for parameter 1.  Expected game object or AI target.");
        return c.script_error_stop("%s", kDeadTarget);
    }
    if (!target) return c.script_error_stop("%s", kDeadTarget);
    const objects::GameObjectTypes* ty = types(c);
    if (!ty || !garrison_host_behavior(c, target)) return push_bool(c, false);
    const int32_t host_owner = st->owner(target), owner = st->owner(self);
    if (host_owner >= 0 && host_owner != owner && is_enemy(c, owner, host_owner)) {
        bool neutral = false;
#if ALAMO_LUA_PLAYERS
        const LuaPlayerWorld* world = c.vm->attached.players;
        neutral = world && world->is_neutral(host_owner);
#endif
        if (!neutral) return push_bool(c, false);
    }
    const uint64_t host_mask = ty->get(st->type(target), objects::tags::Garrison_Category);
    const uint64_t unit_mask = ty->get(st->type(self), objects::tags::Garrison_Category);
    if (host_mask != 0 && unit_mask != 0 && (host_mask & unit_mask) == 0) return push_bool(c, false);
    int64_t slots = ty->get(st->type(target), objects::tags::Num_Garrison_Slots);
    std::vector<ObjectHandle> counted;
    for (const ObjectHandle o : contents_of(c, target)) {
        const ObjectHandle entry = garrison_entry(c, o);
        if (std::find(counted.begin(), counted.end(), entry) != counted.end()) continue;
        counted.push_back(entry);
        if (kDummyUpgrade == objects::kNoBehavior || !st->has_behavior(entry, kDummyUpgrade)) slots -= ty->get(st->type(entry), objects::tags::Garrison_Value);
    }
    slots -= ty->get(representative_type(c, bridge(c), self), objects::tags::Garrison_Value);
    return push_bool(c, slots > 0);
}
// Eject_Garrison() (legacy docs/re/MCX8_BINDINGS_OBJECTS.md §Eject_Garrison) [H]: no arguments read; on a host with one of the
// three garrison behaviours an eject request for every occupant (here a Leave_Garrison order each, content order).
int m_eject_garrison(Call& c) {
    if (!garrison_host_behavior(c, self_object(c))) return 0;
    for (const ObjectHandle u : contents_of(c, self_object(c))) issue(c, u, ev_garrison(store(c)->id(u), objects::kNoObjectId));
    return 0;
}

int m_contains_hero(Call& c) {
    std::vector<ObjectHandle> heroes;
    collect_heroes(c, self_object(c), heroes, 0);
    return push_bool(c, !heroes.empty());
}
// Get_Contained_Heroes() (legacy docs/re/MCX8_BINDINGS_OBJECTS.md §Get_Contained_Heroes) [H]: a dead wrapper is the dispatcher's
// "already dead." error; one level only (no recursion, unlike Contains_Hero): the direct contents (the port's one list
// holds the contained objects and the transport contents) whose own type has Is_Named_Hero, in content order.
// [port] Dead entries are not listed (the port's contents hold live objects only).
int m_get_contained_heroes(Call& c) {
    std::vector<ObjectHandle> heroes;
    const objects::GameObjectTypes* ty = types(c);
    for (const ObjectHandle m : contents_of(c, self_object(c))) {
        const TypeIndex t = store(c)->type(m);
        if (ty && t < ty->raw().type_count() && ty->get(t, objects::tags::Is_Named_Hero)) heroes.push_back(m);
    }
    return push_object_table(c, heroes);
}

// Destroy_Contained_Objects(fraction) (legacy docs/re/MCX8_BINDINGS_OBJECTS.md §Destroy_Contained_Objects) [H]: fleets only. With n
// fleet units, keep = (int)((1 - f) * n + 0.5); nothing when keep > n (f < 0); else units are destroyed until
// max(keep, 0) remain, each victim drawn uniformly from the remaining units with the synced RNG (GameRandom Get_Int(0,
// n - 1)), taken out of the fleet and removed. [port] When every unit goes (keep <= 0, e.g. FleetEvents.lua's 1.0) no
// draw is made and the units go in content order (the outcome does not depend on the draws; tier-2 draw order is the
// port's); without a GameRandom the last remaining unit is the victim.
int m_destroy_contained_objects(Call& c) {
    if (c.nargs != 1)
        return c.script_error_stop("GameObjectWrapper::Destroy_Contained_Objects -- invalid number of parameters.  Expected 1, got %d.", c.nargs);
    if (!c.is_number(1))
        return c.script_error_stop("GameObjectWrapper::Destroy_Contained_Objects -- invalid type for parameter 1.  Expected number.");
    if (!store(c)->has_behavior(self_object(c), objects::beh::Fleet))
        return c.script_error_stop("GameObjectWrapper::Destroy_Contained_Objects -- this function may only be used on fleets.");
    std::vector<ObjectHandle> v = contents_of(c, self_object(c));
    const double f = c.number(1);
    const int32_t n = static_cast<int32_t>(v.size());
    const int32_t keep = detail::to_int((1.0 - f) * static_cast<double>(n) + 0.5);
    if (keep > n) return 0;
    if (keep <= 0) {  // every unit goes: content order, no draw
        for (const ObjectHandle h : v)
            if (store(c)->alive(h)) destroy_object(c, h);
        return 0;
    }
    GameRandom* rng = c.vm->host.rng;
    while (static_cast<int32_t>(v.size()) > keep) {
        const int32_t last = static_cast<int32_t>(v.size()) - 1;
        const int32_t pick = rng ? rng->synced().range_int(0, last) : last;
        const ObjectHandle victim = v[static_cast<size_t>(pick)];
        v.erase(v.begin() + pick);
        if (store(c)->alive(victim)) destroy_object(c, victim);
    }
    return 0;
}

}  // namespace alamo::lua::object_bindings
