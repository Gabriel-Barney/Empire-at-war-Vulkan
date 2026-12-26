#include "bind_objects_internal.hpp"

namespace alamo::lua {

using namespace object_bindings;

bool detail::object_has_model(Call& c, ObjectHandle h) {
    const objects::ObjectStore* st = store(c);
    const objects::GameObjectTypes* ty = types(c);
    if (!st || !ty || !st->exists(h)) return false;
    const TypeIndex t = st->type(h);
    if (t >= ty->size() || ty->has_behavior(t, objects::BehaviorSet::Union, objects::beh::Marker)) return false;
    const objects::TextTag& tag = st->mode() == objects::ModeKind::Space      ? objects::tags::Space_Model_Name
                                  : st->mode() == objects::ModeKind::Galactic ? objects::tags::Galactic_Model_Name
                                                                              : objects::tags::Land_Model_Name;
    return !ty->get(t, tag).empty();
}

ObjectHandle detail::spawn_attached_effect(Call& c, ObjectHandle parent, TypeIndex type, int32_t owner, float z_offset, bool layer_z) {
    objects::ObjectStore* st = store(c);
    const objects::GameObjectTypes* ty = types(c);
    if (!st || !ty || !st->alive(parent) || type == objects::kNone || type >= ty->size()) return {};
    objects::SpawnParams sp;
    sp.type = type;
    sp.owner = owner;
    sp.position = st->position(parent);
    sp.position.z += z_offset;
    if (layer_z) sp.position.z += ty->get(type, objects::tags::Layer_Z_Adjust);
    sp.facing = st->facing(parent);
    if (object_has_model(c, parent)) sp.attach_parent = parent;
    // a battle's VMs create through the battle (TacticalBattle::script_spawn_effect: the mode's trees, L1 only)
    const ObjectBridge* b = bridge(c);
    if (b && b->battle_lifecycle) return b->spawn ? b->spawn(sp, ScriptSpawn::Effect) : ObjectHandle{};
    return st->create(sp);
}

namespace object_bindings {

// ---------------------------------------------------------------- spawning

// Creates `type` (and, for a company, its Company_Units as contained members, list order) at `pos`.
// [inferred] creation is direct (no reinforcement / landing sequence); in galactic mode an object
// location becomes the container (fleet / planet). Facing: see SpawnFacing (an object location lends only its
// position unless `how` is Location). Company members share the container's facing.
ObjectHandle spawn(Call& c, TypeIndex type, int32_t owner, Vec3 pos, ObjectHandle location, bool company,
                   SpawnFacing how, Vec3 facing,
                   ScriptSpawn single) {
    objects::ObjectStore* st = store(c);
    objects::SpawnParams sp;
    sp.type = type;
    sp.owner = owner;
    sp.position = pos;
    switch (how) {
        case SpawnFacing::Origin: {
            const float dx = -pos.x, dy = -pos.y;
            const float len = dmath::sqrt(dx * dx + dy * dy);
            sp.facing = len > 0.0f ? Vec3{dx / len, dy / len, 0.0f} : Vec3{1.0f, 0.0f, 0.0f};
            break;
        }
        case SpawnFacing::Given: sp.facing = facing; break;
        case SpawnFacing::Location: sp.facing = location ? st->facing(location) : Vec3{1.0f, 0.0f, 0.0f}; break;
    }
    if (location && st->mode() == objects::ModeKind::Galactic) sp.container = location;
    // q6 object scripts: a host that adopts script-spawned units into its systems (the battle's trees / combat /
    // movement) creates them through ObjectBridge::spawn (ScriptSpawn::Unit); unset (every host before q6): the store alone.
    const ObjectBridge* b = bridge(c);
    if (company && !sp.container && b && b->spawn_facing) sp.facing = b->spawn_facing(pos);  // Spawn_Unit (§10.4 step 2)
    auto create = [&](const objects::SpawnParams& p, ScriptSpawn kind) {
        if (b && b->spawn) {
            const ObjectHandle made = b->spawn(p, kind);
            if (made) return made;
        }
        if (b && b->battle_lifecycle) return ObjectHandle{};  // the battle refused; no bare store object
        return st->create(p);
    };
    // The battle lays out company and squadron members as units with TEAM containers.
    if (company && b && b->spawn && !sp.container && types(c) &&
        (!types(c)->get_type_refs(type, objects::tags::Company_Units).empty() ||
         (st->mode() == objects::ModeKind::Space && !types(c)->get_type_refs(type, objects::tags::Squadron_Units).empty()))) {
        const ObjectHandle made = b->spawn(sp, ScriptSpawn::Company);
        if (made || b->battle_lifecycle) return made;  // a battle's refusal is final
    }
    sp.position = space_layer_position(c, type, sp.position);
    const ObjectHandle h = create(sp, single);
    if (!h) return h;
    if (company && types(c)) {
        for (const TypeIndex m : types(c)->get_type_refs(type, objects::tags::Company_Units)) {
            if (m == objects::kNone) continue;
            objects::SpawnParams ms = sp;
            ms.type = m;
            ms.container = h;
            create(ms, ScriptSpawn::Unit);
        }
    }
    return h;
}

// Spawn_Unit(type, location, player) (legacy docs/re/MCX8_BINDINGS_OBJECTS.md §Spawn_Unit) [H]: a table with the spawned unit (a
// company: its container). Checks in order: at least 3 arguments (more ignored), the player, the type (a
// GameObjectTypeWrapper; no type name), the location. Tactical: any position (LuaSpawnUnitCommandClass texts). Galactic
// (the Galactic_Spawn_Unit texts): the location must be a live game object with PRODUCTION, i.e. a planet [port: or with
// PLANET, which the port's GalacticSim gives every planet]; GalacticSim::spawn_unit (detail::galactic_spawn_unit) places
// it, so Assemble_Fleet / Move_To / saves see it. A starbase is placed too, but as no object (detail::script_visible):
// 0x6a2520 then warns and returns nothing.
int g_spawn_unit(Call& c) {
    const bool galactic = store(c) && store(c)->mode() == objects::ModeKind::Galactic;
    const char* who = galactic ? "Galactic_Spawn_Unit" : "LuaSpawnUnitCommandClass";
    if (c.nargs < 3) return c.script_error_stop("%s -- Invalid number of parameters.", who);
    const Ud* p = player_arg(c, 3);
    if (!p) return c.script_error_stop("%s -- Invalid parameter for player.", who);
    const Ud* t = c.userdata(1, detail::cls_type());
    if (!t) return c.script_error_stop("%s -- Invalid parameter for type.", who);
    Vec3 pos{};
    ObjectHandle loc{};
    if (galactic) {
        const Ud* o = c.userdata(2, detail::cls_game_object());
        const bool planet = o && detail::object_alive(*c.vm, *o) &&
                            (store(c)->has_behavior(detail::object_handle(*o), objects::beh::Production) ||
                             store(c)->has_behavior(detail::object_handle(*o), objects::beh::Planet));
        if (!planet) return c.script_error_stop("Galactic_Spawn_Unit -- Invalid planet parameter.");
        loc = detail::object_handle(*o);
        pos = store(c)->position(loc);
    } else if (position_arg(c, 2, pos, &loc) != PosArg::Ok) {
        return c.script_error_stop("LuaSpawnUnitCommandClass -- Invalid position parameter.");
    }
    if (!store(c)) {
        lua_newtable(c.L);
        return 1;
    }
    // at a planet of the galactic sim the unit is placed by the sim (fleet / surface / planet, one company
    // object); anywhere else it is created directly with its company members.
    ObjectHandle h = loc ? detail::galactic_spawn_unit(c, static_cast<uint32_t>(t->value), p->id, loc) : ObjectHandle{};
    if (!h) {
        // Tactical: toward the world origin; the galactic branch is a different path (location facing).
        const SpawnFacing how = store(c)->mode() != objects::ModeKind::Galactic ? SpawnFacing::Origin : SpawnFacing::Location;
        h = spawn(c, static_cast<TypeIndex>(t->value), p->id, pos, loc, true, how, {}, ScriptSpawn::PlacedUnit);
    }
    if (galactic && h && !detail::script_visible(*store(c), h)) {
        c.script_warning("Galactic_Spawn_Unit -- Create returned NULL for %s at planet: %s.",
                         std::string(type_name(c, static_cast<TypeIndex>(t->value))).c_str(),
                         std::string(object_type_name(c, loc)).c_str());
        return push_nil(c);
    }
    lua_newtable(c.L);
    detail::push_object(c.L, *c.vm, h);
    lua_rawseti(c.L, -2, 1);
    return 1;
}

// Create_Generic_Object(type or type name, position, player) (legacy docs/re/MCX8_BINDINGS_OBJECTS.md §Create_Generic_Object)
// [H]: one object, no company expansion. Checks in order: exactly 3 arguments, the player, the type (a type wrapper or a
// known type name; anything else is the "unnown type name" error, never nil), the position. Facing +X (yaw 0) in every
// mode, also when parameter 2 is an object (it lends only its position; TACTICAL_COMBAT §3.1.1 "other spawns";
// retail passes a zero facing vector, what that yields is [L]).
int g_create_generic_object(Call& c) {
    if (c.nargs != 3)
        return c.script_error_stop("Create_Generic_Object -- Invalid number of parameters.  Expected 3, got %d.", c.nargs);
    const Ud* p = player_arg(c, 3);
    if (!p) return c.script_error_stop("Create_Generic_Object -- Invalid type for parameter 3.  Expected player.");
    const TypeArg t = type_arg(c, 1);
    if (!t.given || t.index == objects::kNone || !types(c) || t.index >= types(c)->raw().type_count())
        return c.script_error_stop("Create_Generic_Object -- Invalid type or unnown type name for parameter 1.");
    Vec3 pos{};
    ObjectHandle loc{};
    if (position_arg(c, 2, pos, &loc) != PosArg::Ok)
        return c.script_error_stop("Create_Generic_Object -- Could not deduce a creation position from parameter 2.");
    if (!store(c)) return push_nil(c);
    detail::push_object(c.L, *c.vm, spawn(c, t.index, p->id, pos, loc, false, SpawnFacing::Given, Vec3{1.0f, 0.0f, 0.0f}));
    return 1;
}

}  // namespace object_bindings

}  // namespace alamo::lua
