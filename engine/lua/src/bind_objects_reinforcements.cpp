#include "bind_objects_internal.hpp"

namespace alamo::lua::object_bindings {

// ---------------------------------------------------------------- reinforcements

// Location of Reinforce_Unit / Spawn_From_Reinforcement_Pool: 1 ok, 0 `false` (no location), -1 bad.
int reinforce_location(Call& c, int i, Vec3& pos, ObjectHandle& loc) {
    if (is_bool(c, i) && !to_bool(c, i)) return 0;
    return position_arg(c, i, pos, &loc) == PosArg::Ok ? 1 : -1;
}

// Reinforce_Unit(type, location | false, player [, ignore_rules [, obey_zones]]) -> BlockingStatus whose
// Result() is the table of new units (PGSpawnUnits' Process_Reinforcements, SandCrawler.lua).
// binding-effect: Reinforce_Unit full #1174: the battle host (ObjectBridge::reinforce, TacticalBattle::script_reinforce) drops the type from the pool in a landing transport / space arrival; refusals return nil; without a host the [inferred] stand-in creates the units at the location at once
int g_reinforce_unit(Call& c) {
    if (c.nargs < 3 || c.nargs > 5) return c.script_error_stop("LuaReinforceCommandClass::Reinforce -- Invalid number of parameters.");
    const TypeArg t = type_arg(c, 1);
    if (!t.given || t.index == objects::kNone) return c.script_error_stop("LuaReinforceCommandClass::Reinforce -- Invalid parameter for type.");
    const Ud* p = player_arg(c, 3);
    if (!p) return c.script_error_stop("LuaReinforceCommandClass::Reinforce -- Invalid parameter for player.");
    Vec3 pos{};
    ObjectHandle loc{};
    const int where = reinforce_location(c, 2, pos, loc);
    if (where < 0) return c.script_error_stop("LuaReinforceCommandClass::Reinforce -- Invalid position parameter.");
    ObjectBridge* b = bridge(c);
    Ud u;
    u.cls = cls_blocking();
    u.reserved = kBlockReinforcement;
    if (!b || !store(c)) {  // nothing to wait on: a finished block with no units
        u.value = 0;
        detail::push_engine_userdata(c.L, u);
        return 1;
    }
    ReinforceRequest r;
    r.id = b->new_reinforcement();
    r.type = t.index;
    r.player = p->id;
    r.has_location = where == 1;
    r.position = pos;
    r.marker = loc ? store(c)->id(loc) : objects::kNoObjectId;
    r.ignore_rules = c.nargs >= 4 && to_bool(c, 4);
    r.obey_zones = c.nargs >= 5 && to_bool(c, 5);
    u.value = r.id;
    if (b->reinforce) {
        if (!b->reinforce(r)) {  // #1174: refused -> nil (retail); the id is closed so the request record stays consistent
            b->finish_reinforcement(r.id, {});
            return push_nil(c);
        }
    } else {
        // s78i t02 (TACTICAL_COMBAT §3.1.1 "other spawns"): the reinforcement creators face the owner's entry-facing
        // record (mode +0x288), +X without a host hook.
        const Vec3 face = b->reinforce_facing ? b->reinforce_facing(r.player) : Vec3{1.0f, 0.0f, 0.0f};
        std::vector<ObjectId> units;
        if (r.has_location)
            units.push_back(store(c)->id(spawn(c, r.type, r.player, pos, loc, true, SpawnFacing::Given, face)));
        b->finish_reinforcement(r.id, std::move(units));
    }
    detail::push_engine_userdata(c.L, u);
    return 1;
}

// Spawn_From_Reinforcement_Pool(type, position, player) -> table of the spawned units.
// binding-effect: Spawn_From_Reinforcement_Pool full #1175: the battle host (ObjectBridge::spawn_from_pool, TacticalBattle::script_spawn_from_pool) takes the reserve out of the pool and spawns it; without a host it spawns like Spawn_Unit
int g_spawn_from_reinforcement_pool(Call& c) {
    if (c.nargs != 3)
        return c.script_error_stop("Spawn_From_Reinforcement_Pool -- Invalid number of parameters. Expected 3, got %d", c.nargs);
    const TypeArg t = type_arg(c, 1);
    if (!t.given || t.index == objects::kNone) return c.script_error_stop("Spawn_From_Reinforcement_Pool -- Invalid parameter for type.");
    const Ud* p = player_arg(c, 3);
    if (!p) return c.script_error_stop("Spawn_From_Reinforcement_Pool -- Invalid parameter for player.");
    Vec3 pos{};
    ObjectHandle loc{};
    if (position_arg(c, 2, pos, &loc) != PosArg::Ok) return c.script_error_stop("Spawn_From_Reinforcement_Pool -- Invalid position parameter.");
    lua_newtable(c.L);
    if (!store(c)) return 1;
    const ObjectBridge* b = bridge(c);
    std::vector<ObjectHandle> made;
    if (b && b->spawn_from_pool)
        made = b->spawn_from_pool(t.index, p->id, pos);
    else
        made.push_back(spawn(c, t.index, p->id, pos, loc, true, SpawnFacing::Origin));  // as Spawn_Unit, any mode
    int n = 0;
    for (const ObjectHandle h : made) {
        if (!h || !store(c)->alive(h)) continue;
        detail::push_object(c.L, *c.vm, h);
        lua_rawseti(c.L, -2, ++n);
    }
    return 1;
}

}  // namespace alamo::lua::object_bindings
