#include "bind_script_remaining_internal.hpp"
#if ALAMO_LUA_HAVE_ABILITIES
#include "alamo/tactical/abilities/ability_system.hpp"
#include "alamo/tactical/combat/combat_system.hpp"
#endif

namespace alamo::lua {

using namespace remaining_bindings;

namespace remaining_bindings {

// ================================================================ GameObjectWrapper

#if ALAMO_LUA_PLAYERS
LuaPlayerWorld* players(Call& c) { return c.vm->attached.players; }
#endif
// The faction name of a player (players world), "" when unknown.
std::string faction_of(Call& c, int32_t player) {
#if ALAMO_LUA_PLAYERS
    LuaPlayerWorld* w = players(c);
    if (w && w->valid(player)) return w->faction_name(player);
#else
    (void)c;
    (void)player;
#endif
    return {};
}
// Affiliation (the type's Affiliation list) contains `faction` (case-insensitive).
bool affiliated(Call& c, TypeIndex t, std::string_view faction) {
    const objects::GameObjectTypes* ty = types(c);
    if (!ty || faction.empty() || !valid_type(c, t)) return false;
    for (const std::string_view a : ty->get(t, objects::tags::Affiliation))
        if (ascii_iequals(a, faction)) return true;
    return ascii_iequals(ty->get_string(t, objects::tags::Affiliation), faction);
}

bool has_beh(Call& c, ObjectHandle h, const char* name) {
    const objects::BehaviorTypeId id = objects::behavior_type_id(name);
    return id != objects::kNoBehavior && store(c)->has_behavior(h, id);
}

// ---- build pads (§2.2, §3.6) ----

// The pad's contents [port without a host]: the recorded under-construction object, else the first live object
// attached to / contained by the pad (insertion order).
ObjectHandle pad_contents(Call& c, ObjectHandle pad) {
    if (ScriptHooks* hk = hooks(c); hk && hk->build_pad_contents) return hk->build_pad_contents(pad);
    const objects::ObjectStore* st = store(c);
    if (const ObjectBridge* b = bridge(c))
        if (const RemainingObjectState* s = b->find_remaining_state(st->id(pad)); s && s->pad_uc != objects::kNoObjectId) {
            const ObjectHandle uc = st->find(s->pad_uc);
            if (uc && st->alive(uc)) return uc;
        }
    for (const ObjectHandle h : detail::script_objects(*st))
        if (st->alive(h) && h != pad && (st->attach_parent(h) == pad || st->container(h) == pad)) return h;
    return {};
}

// The pad's buildable list for `faction` (Tactical_Buildable_Objects_Multiplayer in skirmish, else _Campaign [port:
// the VM's store decides "skirmish" = no parent mode]): rows "Faction, Type, Type, ..." (a faction name starts a row).
bool pad_lists(Call& c, TypeIndex pad_type, std::string_view faction, TypeIndex t) {
    const objects::GameObjectTypes* ty = types(c);
    if (!ty || !valid_type(c, pad_type)) return false;
    const bool skirmish = detail::parent_store(*c.vm) == nullptr;
    const objects::ListTag& tag =
        skirmish ? objects::tags::Tactical_Buildable_Objects_Multiplayer : objects::tags::Tactical_Buildable_Objects_Campaign;
    const std::string_view name = type_name(c, t);
    bool in_row = false;
    for (const std::string_view tok : ty->get_list(pad_type, tag)) {
        if (ty->raw().find(tok) == objects::kNone) {  // not a type: a faction name opens a row
            in_row = ascii_iequals(tok, faction);
            continue;
        }
        if (in_row && ascii_iequals(tok, name)) return true;
    }
    return false;
}
// Build rule 0x42e400 (§3.6): the pad is empty and no blocking object (alive, Influences_Capture_Point, not allied with
// the pad owner) lies within Capture_Point_Radius (3D) of the pad.
bool pad_rule(Call& c, ObjectHandle pad) {
    objects::ObjectStore* st = store(c);
    const objects::GameObjectTypes* ty = types(c);
    if (pad_contents(c, pad)) return false;
    const TypeIndex pt = st->type(pad);
    if (!ty || pt >= ty->size()) return true;
    const double r = static_cast<double>(ty->get(pt, objects::tags::Capture_Point_Radius));
    const Vec3 p = st->position(pad);
    const int32_t owner = st->owner(pad);
    ObjectBridge* b = bridge(c);
    for (const ObjectHandle h : detail::script_objects(*st)) {
        if (!st->alive(h) || h == pad) continue;
        const TypeIndex t = st->type(h);
        if (t >= ty->size() || !ty->get(t, objects::tags::Influences_Capture_Point)) continue;
        const int32_t o = st->owner(h);
        const bool enemy = (b && b->is_enemy) ? b->is_enemy(owner, o) : (o != owner && o >= 0 && owner >= 0);
        if (enemy && dist_sq(p, st->position(h)) <= r * r) return false;
    }
    return true;
}

// Build(type [, check_rules]) on a build pad (§2.2).
int m_build(Call& c) {
    constexpr const char* kName = "GameObjectWrapper::Build";
    // the message texts are retail's (0x5739c0's strings, two spaces after a full stop, "invaid" sic).
    if (c.nargs != 1 && c.nargs != 2) return c.script_error_stop("%s -- invaid number of parameters.  Expected 1 or 2, got %d.", kName, c.nargs);
    std::string name;
    const TypeIndex t = type_arg(c, 1, name);
    if (!valid_type(c, t)) {
        if (c.is_string(1)) return c.script_error_stop("%s -- unknown game object type %s.", kName, name.c_str());
        return c.script_error_stop("%s -- invalid type for parameter 1.  Expected type or type name.", kName);
    }
    const ObjectHandle pad = self_object(c);
    if (!has_beh(c, pad, "TACTICAL_BUILD_OBJECTS")) return c.script_error_stop("%s -- Object %s is not a valid build location.", kName, object_name(c, pad).c_str());
    if (pad_contents(c, pad)) return c.script_error_stop("%s -- Object %s already has something built on it.", kName, object_name(c, pad).c_str());
    bool check = false;
    if (c.nargs == 2) {
        if (!is_bool(c, 2)) return c.script_error_stop("%s -- invalid type for parameter 2.  Expected boolean.", kName);
        check = to_bool(c, 2);
    }
    objects::ObjectStore* st = store(c);
    if (ScriptHooks* hk = hooks(c); hk && hk->build) {
        const int r = hk->build(pad, t, check);
        if (r == 0) {
            c.script_warning("%s -- game rules prevent building %s at %s.", kName, name.c_str(), object_name(c, pad).c_str());
            return push_bool(c, false);
        }
        if (r < 0)
            return c.script_error_stop("%s -- unknown error starting build of %s at %s.  Perhaps there are some asserts to offer a clue?",
                                       kName, name.c_str(), object_name(c, pad).c_str());
        return push_bool(c, true);
    }
    if (check && !(pad_lists(c, st->type(pad), faction_of(c, st->owner(pad)), t) && pad_rule(c, pad))) {
        c.script_warning("%s -- game rules prevent building %s at %s.", kName, name.c_str(), object_name(c, pad).c_str());
        return push_bool(c, false);
    }
    // Start build 0x42dbd0 (charge 0, sfx 0) [port]: the type at the pad position with the pad's facing, owned by the
    // pad owner, recorded as the pad's under-construction object (construction is not serviced without a host).
    objects::SpawnParams sp;
    sp.type = t;
    sp.owner = st->owner(pad);
    sp.position = st->position(pad);
    sp.facing = st->facing(pad);
    ObjectBridge* b = bridge(c);
    const ObjectHandle uc = (b && b->script_hooks && b->spawn) ? b->spawn(sp, ScriptSpawn::Script) : st->create(sp);  // #825
    if (!uc || !st->alive(uc))
        return c.script_error_stop("%s -- unknown error starting build of %s at %s.  Perhaps there are some asserts to offer a clue?", kName,
                                   name.c_str(), object_name(c, pad).c_str());
    if (RemainingObjectState* s = edit_state(c, st->id(pad))) s->pad_uc = st->id(uc);
    return push_bool(c, true);
}

int m_get_build_pad_contents(Call& c) {
    const ObjectHandle pad = self_object(c);
    if (!has_beh(c, pad, "TACTICAL_BUILD_OBJECTS"))
        return c.script_warning("GameObjectWrapper::Get_Build_Pad_Contents -- object %s is not a build pad", object_name(c, pad).c_str());
    const ObjectHandle h = pad_contents(c, pad);
    if (!h || !store(c)->alive(h)) return 0;
    detail::push_object(c.L, *c.vm, h);
    return 1;
}
int m_lock_build_pad_contents(Call& c) {
    constexpr const char* kName = "GameObjectWrapper::Lock_Build_Pad_Contents";
    if (c.nargs != 1) return c.script_error_stop("%s -- invalid number of parameters. Expected 1, got %d.", kName, c.nargs);
    if (!is_bool(c, 1)) return c.script_error_stop("%s -- invalid type for parameter 1. Expected boolean", kName);
    const ObjectHandle pad = self_object(c);
    if (!has_beh(c, pad, "TACTICAL_BUILD_OBJECTS")) return c.script_error_stop("%s -- %s is not a build pad", kName, object_name(c, pad).c_str());
    if (!pad_contents(c, pad)) return c.script_warning("%s -- cannot lock an empty build pad", kName);
    const bool lock = to_bool(c, 1);
    if (RemainingObjectState* s = edit_state(c, c.self->id)) s->build_pad_locked = lock;
    if (ScriptHooks* hk = hooks(c); hk && hk->lock_build_pad) hk->lock_build_pad(pad, lock);
    return 0;
}

// Can_Garrison_Fire(): the S4 garrison system, else the object's Property_Flags GarrisonCanFire [port].
int m_can_garrison_fire(Call& c) {
    if (ScriptHooks* hk = hooks(c); hk && hk->can_garrison_fire) return push_bool(c, hk->can_garrison_fire(self_object(c)));
    const objects::GameObjectTypes* ty = types(c);
    const TypeIndex t = store(c)->type(self_object(c));
    if (!ty || t >= ty->size()) return push_bool(c, false);
    const auto m = ty->enums().get(objects::EnumId::GameObjectProperties).convert("GarrisonCanFire");
    return push_bool(c, m && *m != 0 && (ty->get(t, objects::tags::Property_Flags) & static_cast<uint64_t>(*m)) != 0);
}

// ---- diversion (§2.3) ----

bool has_locomotor(Call& c, ObjectHandle h) { return store(c)->has_behavior(h, objects::beh::Locomotor); }

int m_divert(Call& c) {
    constexpr const char* kName = "GameObjectWrapper::Divert";
    const ObjectHandle self = self_object(c);
    if (!has_locomotor(c, self)) return c.script_error_stop("%s -- this object cannot move", kName);
    ScriptHooks* hk = hooks(c);
    if (!(hk && hk->move_to)) {  // no movement host: the formation is missing ("between moves")
        c.script_warning("%s -- unable to divert - object %s is between moves", kName, object_name(c, self).c_str());
        return push_bool(c, false);
    }
    if (c.nargs != 1 && c.nargs != 2) return c.script_error_stop("%s -- invalid number of parameters. Expected 1 or 2, got %d.", kName, c.nargs);
    // Movement locked (0x39ad40, A1_READINGS §28.9): a script lock, an ability's Disable_Movement share or a running
    // Divert (a second Divert during a Divert is refused). A suspended locomotor is not part of the lock.
    if (detail::movement_locked(c, c.self->id)) {
        c.script_warning("%s -- unable to divert - object %s has had its movement locked.", kName, object_name(c, self).c_str());
        return push_bool(c, false);
    }
    Vec3 p{};
    if (position_arg(c, 1, p) != PosArg::Ok) return c.script_error_stop("%s -- invalid type for parameter 1; expected something which defines a position", kName);
    if (c.nargs == 2 && !c.is_number(2)) return c.script_error_stop("%s -- invalid type for parameter 2; expected number.", kName);
    // [port] the distance limit (move params +0x54) is not modelled by the movement hosts.
    if (!hk->move_to(self, p)) {
        c.script_warning("%s -- unable to divert - object %s is between moves", kName, object_name(c, self).c_str());
        return push_bool(c, false);
    }
    if (RemainingObjectState* s = edit_state(c, c.self->id); s && s->diversion != Diversion::Pending) {
        Vec3 g{};
        const bool moving = !hk->move_goal || hk->move_goal(self, g);
        s->diversion = moving ? Diversion::Active : Diversion::None;
        s->divert_goal = moving && hk->move_goal ? g : p;
    }
    return push_bool(c, true);
}
// Is_On_Diversion(): the current (last) move carries the diversion flag 0x40 - this port: the goal recorded by Divert
// is still the unit's current goal, or the host has not applied the order yet.
int m_is_on_diversion(Call& c) {
    const ObjectHandle self = self_object(c);
    if (!has_locomotor(c, self)) return c.script_error_stop("GameObjectWrapper::Is_On_Diversion -- this object cannot move");
    ObjectBridge* b = bridge(c);
    const RemainingObjectState* s = b ? b->find_remaining_state(c.self->id) : nullptr;
    if (!s || s->diversion == Diversion::None) return push_bool(c, false);
    if (s->diversion == Diversion::Pending) return push_bool(c, true);
    ScriptHooks* hk = hooks(c);
    Vec3 g{};
    const bool on = hk && hk->move_goal && hk->move_goal(self, g) && g.x == s->divert_goal.x && g.y == s->divert_goal.y &&
                    g.z == s->divert_goal.z;
    if (!on)
        if (RemainingObjectState* e = edit_state(c, c.self->id)) e->diversion = Diversion::None;  // replaced or finished
    return push_bool(c, on);
}

int m_enable_behavior(Call& c) {
    constexpr const char* kName = "GameObjectWrapper::Enable_Behavior";
    if (c.nargs != 2) return c.script_error_stop("%s -- invalid number of parameters. Expected 2, got %d.", kName, c.nargs);
    if (!c.is_number(1)) return c.script_error_stop("%s -- invalid type for behavior. Expected number.", kName);
    const int32_t id = detail::to_int(c.number(1));
    if (id < 0 || id > 0x69) return c.script_error_stop("%s -- invalid behavior %d", kName, id);
    if (!is_bool(c, 2)) return c.script_error_stop("%s -- invalid type for state. Expected a bool.", kName);
    const bool on = to_bool(c, 2);
    // A missing behaviour: silently nothing (§2.6).
    objects::ObjectStore* st = store(c);
    const ObjectHandle self = self_object(c);
    const uint32_t index = st->behavior_index(self, static_cast<objects::BehaviorTypeId>(id));
    if (index == objects::kNone) return 0;
    if (RemainingObjectState* s = edit_state(c, c.self->id)) s->behaviors[id] = on;
    // cu8 t08 (L1_S4_REMAINING §2.6 [H]): true -> vf +0xb8 = Enable (slot 23), false -> vf +0xc0 = Disable (slot 24) on
    // the object's behaviour of that type: the store's disable counter (TACTICAL_GAPS §6.6).
    if (on) st->enable_behavior(self, index);
    else st->disable_behavior(self, index);
    return 0;
}

int m_enable_dynamic_lod(Call& c) {
    if (c.nargs != 1) return c.script_error_stop("GameObjectWrapper::Enable_Dynamic_LOD -- command takes a single boolean value");
    if (!is_bool(c, 1)) return c.script_error_stop("GameObjectWrapper::Enable_Dynamic_LOD -- invalid type for parameter 1. Expected boolean.");
    if (RemainingObjectState* s = edit_state(c, c.self->id)) s->dynamic_lod = to_bool(c, 1);
    return 0;
}

int m_explore_area(Call& c) {
    if (c.nargs != 1)
        return c.script_error_stop("GameObjectWrapper::Explore_Area -- invalid number of parameters. Expected 1, got %d.", c.nargs);
    const Ud* t = c.userdata(1, cls_target());
    if (!t) return c.script_error_stop("GameObjectWrapper::Explore_Area -- invalid type for parameter 1. Expected ai target location.");
    AiScriptHost* h = ai(c);
    if (h && !h->target_valid(t->id)) return c.script_error_stop("GameObjectWrapper::Explore_Area -- target is dead");
    return push_ai_status(c, h ? h->unit_explore_area(script_id(c.L), self_object(c), t->id) : -1);
}

// Force_Test_Space_Conflict() (§2.12): fleets and planets only; a planet tests its first orbiting fleet. A started
// conflict returns a BlockingStatus [port: finished at once; the original waits for signal 0x12 on the planet].
int m_force_test_space_conflict(Call& c) {
    constexpr const char* kName = "GameObjectWrapper::Force_Test_Space_Conflict";
    ObjectHandle self = self_object(c);
    const bool fleet = has_beh(c, self, "FLEET"), planet = has_beh(c, self, "PLANET");
    if (!fleet && !planet) return c.script_error_stop("%s -- %s is not a fleet or a planet", kName, object_name(c, self).c_str());
#if ALAMO_LUA_PLAYERS
    LuaPlayerWorld* w = players(c);
    galactic::GalacticSim* sim = w ? w->galactic() : nullptr;
    if (planet && sim) {
        const PlanetIndex pi = sim->planet_of(self);
        self = {};
        if (pi != kInvalidPlanet)
            for (const uint32_t o : sim->planets()[pi].orbit)
                if (sim->fleets()[o].alive) {
                    self = sim->fleets()[o].object;
                    break;
                }
        if (!self) return 0;
    }
    // The arrival test [port]: a stationary fleet whose planet holds a fleet hostile to its owner -> the conflict hooks.
    if (sim && sim->conflict_hooks()) {
        const uint32_t f = sim->fleet_of(self);
        if (f != galactic::kNoFleet) {
            const galactic::FleetState& fs = sim->fleets()[f];
            if (!fs.moving && fs.planet != kInvalidPlanet)
                for (const uint32_t o : sim->planets()[fs.planet].orbit) {
                    const galactic::FleetState& other = sim->fleets()[o];
                    if (other.alive && sim->is_hostile(fs.owner, other.owner)) {
                        sim->conflict_hooks()->on_space_conflict(fs.planet, fs.owner);
                        return push_finished_block(c);
                    }
                }
        }
    }
#endif
    return 0;
}

// AI combat power (AI_Combat_Power) and health fraction of an object.
double type_power(Call& c, ObjectHandle u) {
    const objects::GameObjectTypes* ty = types(c);
    const TypeIndex t = store(c)->type(u);
    return (ty && t < ty->size()) ? static_cast<double>(ty->get(t, objects::tags::AI_Combat_Power)) : 0.0;
}
double health_fraction(Call& c, ObjectHandle u) {
    const objects::GameObjectTypes* ty = types(c);
    const TypeIndex t = store(c)->type(u);
    const float max = (ty && t < ty->columns().tactical_health.size()) ? ty->columns().tactical_health[t] : 0.0f;
    if (!(max > 0.0f)) return 1.0;
    return static_cast<double>(store(c)->health(u)) / static_cast<double>(max);
}
double power_weight(Call& c, ObjectHandle u, ObjectHandle other) {
    if (ScriptHooks* hk = hooks(c); hk && hk->ai_power_vs) {
        const double v = hk->ai_power_vs(u, other);
        if (v >= 0.0) return v;
    }
    return 1.0;  // [port] no power-versus table
}
// Get_AI_Power_Vs_Unit(target) (§2.12 [M]): P_s x H_s x M_s - P_t x H_t x M_t.
// binding-effect: GameObjectWrapper.Get_AI_Power_Vs_Unit partial no host sets ScriptCombatHooks::ai_power_vs: the power-versus weight M is 1 [port]
int m_get_ai_power_vs_unit(Call& c) {
    if (c.nargs != 1) return c.script_error_stop("Get_AI_Power_Vs_Unit -- invalid number of parameters. Expected 1, got %d.", c.nargs);
    const AiArg other = ai_arg(c, 1);
    if (!other.present || (!other.object && other.target < 0))
        return c.script_error_stop("Get_AI_Power_Vs_Unit -- invalid type for parameter 1. Expected object or ai target.");
    const ObjectHandle self = self_object(c), target = object_or_target(c, other);
    if (!target) return c.script_error_stop("Get_AI_Power_Vs_Unit -- target is dead");
    return push_num(c, type_power(c, self) * health_fraction(c, self) * power_weight(c, self, target) -
                           type_power(c, target) * health_fraction(c, target) * power_weight(c, target, self));
}

// Get_Affiliated_Indigenous_Type(player) (§2.12): planets only; over the planet type's Potential_Indigenous_Power
// entries ("Type, power"), the highest power (strict >) whose type is affiliated with the faction of a player allied
// with the argument (the argument itself [port] without a relation table).
int m_get_affiliated_indigenous_type(Call& c) {
    constexpr const char* kName = "GameObjectWrapper::Get_Affiliated_Indigenous_Type";
    const ObjectHandle self = self_object(c);
    if (!has_beh(c, self, "PLANET")) return c.script_error_stop("%s -- %s is not a planet", kName, object_name(c, self).c_str());
    if (c.nargs != 1) return c.script_error_stop("%s -- invalid number of parameters. Expected 1, got %d.", kName, c.nargs);
    const Ud* player = c.userdata(1, detail::cls_player());
    if (!player) return c.script_error_stop("%s -- invalid type for parameter 1. Expected player.", kName);
    const objects::GameObjectTypes* ty = types(c);
    const TypeIndex t = store(c)->type(self);
    if (!ty || t >= ty->size()) return 0;
    std::vector<std::string> factions;
#if ALAMO_LUA_PLAYERS
    if (LuaPlayerWorld* w = players(c))
        for (int32_t p = 0; w->valid(p); ++p)
            if (p == player->id || w->relation(player->id, p) == PlayerRelation::Ally) factions.push_back(w->faction_name(p));
#endif
    TypeIndex best = objects::kNone;
    int64_t best_power = 0;
    const std::span<const std::string_view> list = ty->get(t, objects::tags::Potential_Indigenous_Power);
    for (size_t i = 0; i + 1 < list.size(); i += 2) {
        const TypeIndex u = ty->raw().find(list[i]);
        const int64_t power = std::atoll(std::string(list[i + 1]).c_str());
        bool ok = false;
        for (const std::string& f : factions) ok = ok || affiliated(c, u, f);
        if (ok && valid_type(c, u) && (best == objects::kNone || power > best_power)) {
            best = u;
            best_power = power;
        }
    }
    return best == objects::kNone ? 0 : push_type(c, best);
}

// Projectile types (§2.1): the combat hook (hard points first, then the type's list; duplicates kept), else [port]
// the type's Projectile_Types (hard-point data is not in GameObjectTypes).
std::vector<TypeIndex> projectile_types(Call& c, ObjectHandle u) {
    std::vector<TypeIndex> out;
    if (ScriptHooks* hk = hooks(c); hk && hk->projectile_types) {
        for (const TypeIndex p : hk->projectile_types(u))
            if (valid_type(c, p)) out.push_back(p);
        return out;
    }
    const objects::GameObjectTypes* ty = types(c);
    const TypeIndex t = store(c)->type(u);
    if (!ty || t >= ty->size()) return out;
    for (const std::string_view p : ty->get(t, objects::tags::Projectile_Types))
        if (valid_type(c, ty->raw().find(p))) out.push_back(ty->raw().find(p));
    return out;
}
int m_get_all_projectile_types(Call& c) {
    const std::vector<TypeIndex> v = projectile_types(c, self_object(c));
    lua_newtable(c.L);
    int n = 0;
    for (const TypeIndex t : v) {
        detail::push_type(c.L, *c.vm, t);
        lua_rawseti(c.L, -2, ++n);
    }
    return 1;
}
// Get_Current_Projectile_Type() (§2.1): the current weapon index into the type's projectile list (the combat hook);
// [port] without one, index 0. Out of range -> nothing.
int m_get_current_projectile_type(Call& c) {
    if (ScriptHooks* hk = hooks(c); hk && hk->current_projectile) {
        const TypeIndex t = hk->current_projectile(self_object(c));
        return t == objects::kNone ? 0 : push_type(c, t);
    }
    const objects::GameObjectTypes* ty = types(c);
    const TypeIndex t = store(c)->type(self_object(c));
    if (!ty || t >= ty->size()) return 0;
    const std::span<const std::string_view> list = ty->get(t, objects::tags::Projectile_Types);
    if (list.empty()) return 0;
    const TypeIndex p = ty->raw().find(list.front());
    return valid_type(c, p) ? push_type(c, p) : 0;
}

// Get_Energy() (§2.12): tactical only; the energy fraction clamp(energy / max, 0, 1), 0 without a pool.
int m_get_energy(Call& c) {
    if (store(c)->mode() == objects::ModeKind::Galactic)
        return c.script_error_stop("GameObjectWrapper::Get_Energy -- only valid in tactical mode");
    const ObjectHandle self = self_object(c);
    ScriptHooks* hk = hooks(c);
    const objects::GameObjectTypes* ty = types(c);
    const TypeIndex t = store(c)->type(self);
    const float cap = (ty && t < ty->size()) ? ty->get(t, objects::tags::Energy_Capacity) : 0.0f;
    if (!(cap > 0.0f)) return push_num(c, 0.0);
    if (hk && hk->energy) {
        const float e = hk->energy(self);
        if (e >= 0.0f) return push_num(c, std::clamp(e / cap, 0.0f, 1.0f));
    }
    return push_num(c, 1.0);  // [port] a full pool
}

// The neutral player id: the galactic sim's, else the first player whose faction is neutral; -1 when unknown.
int32_t neutral_player(Call& c) {
#if ALAMO_LUA_PLAYERS
    if (LuaPlayerWorld* w = players(c)) {
        if (galactic::GalacticSim* sim = w->galactic()) return sim->neutral_player();
        for (int32_t p = 0; w->valid(p); ++p)
            if (w->is_neutral(p)) return p;
    }
#else
    (void)c;
#endif
    return -1;
}

}  // namespace remaining_bindings

int32_t detail::neutral_player_id(Call& c) { return neutral_player(c); }

namespace remaining_bindings {

// Get_Final_Blow_Player() (§2.4): obj +0x330 (the hook), -1 -> the neutral player; nothing without such a player.
int m_get_final_blow_player(Call& c) {
    ScriptHooks* hk = hooks(c);
    int32_t p = (hk && hk->final_blow_player) ? hk->final_blow_player(self_object(c)) : -1;
    if (p < 0) p = neutral_player(c);
    if (p < 0) return 0;
    detail::push_player(c.L, *c.vm, p);
    return 1;
}

int m_get_rate_of_damage_taken(Call& c) {
    ScriptHooks* hk = hooks(c);
    const double v = (hk && hk->rate_of_damage) ? hk->rate_of_damage(self_object(c)) : -1.0;
    return push_num(c, v >= 0.0 ? v : 0.0);  // no tracker: 0 (§2.4)
}
int m_get_time_till_dead(Call& c) {
    ScriptHooks* hk = hooks(c);
    const double v = (hk && hk->time_till_dead) ? hk->time_till_dead(self_object(c)) : -1.0;
    return push_num(c, v >= 0.0 ? v : 1.0e18);  // no tracker / rate 0: 1e18 (§2.4)
}

// Is_In_* (§2.7): a TEAM container is in when any member is (recursive, members = objects it contains, store order);
// else the host's per-object answer (victim-behaviour stamps), else the point test at its position.
bool object_in_field(Call& c, ObjectHandle h, uint32_t mask, int depth) {
    const objects::ObjectStore* st = store(c);
    if (st->has_behavior(h, objects::beh::Team) && depth < 8) {
        for (const ObjectHandle m : detail::script_objects(*st))
            if (st->alive(m) && st->container(m) == h && object_in_field(c, m, mask, depth + 1)) return true;
        return false;
    }
    if (ScriptHooks* hk = hooks(c); hk && hk->object_in_field) {
        const int32_t v = hk->object_in_field(h, mask);
        if (v >= 0) return v != 0;
    }
    return point_in_field(c, st->position(h), mask);
}
int m_is_in_field(Call& c, uint32_t mask) { return push_bool(c, object_in_field(c, self_object(c), mask, 0)); }
int m_is_in_asteroid_field(Call& c) { return m_is_in_field(c, kFieldAsteroid); }
int m_is_in_ion_storm(Call& c) { return m_is_in_field(c, kFieldIonStorm); }
int m_is_in_nebula(Call& c) { return m_is_in_field(c, kFieldNebula); }

// Release() (§2.12): the wrapper drops its object (it becomes dead) and leaves the script's wrapper cache. Returns
// nothing.
int m_release(Call& c) {
    lua_State* L = c.L;
    lua_pushstring(L, detail::store_tag_of(*c.self) == detail::kParentStoreTag ? "alamo.objcache.parent" : "alamo.objcache");
    lua_rawget(L, LUA_REGISTRYINDEX);
    if (lua_type(L, -1) == LUA_TTABLE) {
        const lua_Number key = detail::object_cache_key(*c.self);  // member views have their own key
        lua_pushnumber(L, key);
        lua_rawget(L, -2);
        const bool same = lua_touserdata(L, -1) == static_cast<const void*>(c.self);
        lua_pop(L, 1);
        if (same) {
            lua_pushnumber(L, key);
            lua_pushnil(L);
            lua_rawset(L, -3);
        }
    }
    lua_pop(L, 1);
    Ud* ud = const_cast<Ud*>(c.self);  // the userdata block is the script's own mutable memory
    ud->value = 0;
    ud->id = objects::kNoObjectId;
    return 0;
}

int m_set_prefer_ground_over_space(Call& c) {
    constexpr const char* kName = "GameObjectWrapper::Lua_Set_Prefer_Ground_Over_Space";
    if (!is_bool(c, 1)) return c.script_error_stop("%s -- Missing required boolean parameter.", kName);
    static const objects::BehaviorTypeId kUnitAi = objects::behavior_type_id("UNIT_AI");
    if (kUnitAi != objects::kNoBehavior && !store(c)->has_behavior(self_object(c), kUnitAi))
        return c.script_error_stop("%s -- Object invalid or missing Unit_AI behavior.", kName);
    const bool on = to_bool(c, 1);
    if (RemainingObjectState* s = edit_state(c, c.self->id)) s->prefer_ground = on ? 1 : 0;
#if ALAMO_LUA_PLAYERS
    // cu8f t04b (CU8F_T04_T06_RE §2.1): UNIT_AI pack +0x39 := on. The galactic objects' flag lives in the GalacticSim of
    // the player world (its only reader is the galactic AI free store's auto-land); objects of another store (a
    // tactical battle) keep only the record above [port: tactical code never reads it].
    LuaPlayerWorld* w = players(c);
    if (galactic::GalacticSim* sim = w ? w->galactic() : nullptr; sim && &sim->store() == store(c))
        sim->set_prefer_ground_over_space(self_object(c), on);
#endif
    return 0;
}

// cu8f t04a (CU8F_T04_T06_RE §1.1 writers 1 / 2): the threshold, narrowed to float and unchecked, goes to the object's
// own targeting data and, when it has TEAM, to every member's (store order [port: the team list]). Combat units of the
// battle: CombatSystem::set_stickiness_override (TD +0x158). The family state records the value on the addressed object.
void set_stickiness(Call& c, ObjectHandle u, float seconds) {
    if (RemainingObjectState* s = edit_state(c, store(c)->id(u))) s->stickiness = seconds;
#if ALAMO_LUA_HAVE_ABILITIES
    ObjectBridge* b = bridge(c);
    const objects::ObjectStore* st = store(c);
    if (b && b->lane_abilities) {  // sp3 (AI lane): the combat units among them, queued
        LaneWrite w;
        w.op = LaneWriteOp::Stickiness;
        w.owner = st->owner(u);
        w.seconds = seconds;
        auto add = [&w, b, st](ObjectHandle h) {
            const LaneObject* o = b->lane_abilities->find(st->id(h));
            if (o && o->combat) w.ids.push_back(o->id);
        };
        add(u);
        if (st->has_behavior(u, objects::beh::Team))
            for (const ObjectHandle m : detail::script_objects(*st))
                if (st->alive(m) && st->container(m) == u) add(m);
        if (!w.ids.empty() && b->lane_write) b->lane_write(w);
        return;
    }
    if (!b || !b->abilities) return;
    tactical::combat::CombatSystem& cs = b->abilities->combat();
    auto write = [&cs, st, seconds](ObjectHandle h) {
        const ObjectId id = st->id(h);
        if (cs.has_unit(id)) cs.set_stickiness_override(id, seconds);
    };
    write(u);
    if (st->has_behavior(u, objects::beh::Team))
        for (const ObjectHandle m : detail::script_objects(*st))
            if (st->alive(m) && st->container(m) == u) write(m);
#endif
}
int m_set_targeting_stickiness(Call& c) {
    constexpr const char* kName = "GameObjectWrapper::Set_Targeting_Stickiness_Time_Threshold";
    if (c.nargs != 1) return c.script_error_stop("%s - invalid number of parameters. Expected 1, got %d.", kName, c.nargs);
    if (!c.is_number(1)) return c.script_error_stop("%s - invalid type for parameter 1. Expected number.", kName);
    set_stickiness(c, self_object(c), static_cast<float>(c.number(1)));
    return 0;
}

// ================================================================ GameObjectTypeWrapper

// Get_Bribe_Cost([briber]) (§2.8): Tactical_Bribe_Cost; with a battle planet in the parent galactic mode, x the
// briber type's Bribe_Modifier_On_Uncorrupted_Planets / _On_Corrupted_Planets.
int m_type_get_bribe_cost(Call& c) {
    const auto t = static_cast<TypeIndex>(c.self->value);
    if (!valid_type(c, t)) return push_num(c, 0.0);
    const double base = static_cast<double>(types(c)->get(t, objects::tags::Tactical_Bribe_Cost));
    ScriptHooks* hk = hooks(c);
    const int corrupted = (hk && hk->battle_planet_corruption) ? hk->battle_planet_corruption() : -1;
    if (c.nargs == 0 || corrupted < 0) return push_num(c, base);
    const Ud* o = c.userdata(1, detail::cls_game_object());
    if (!o) return c.script_error_stop("GameObjectTypeWrapper::Get_Bribe_Cost -- invalid type for parameter 1. Expected game object wrapper.");
    if (!detail::object_alive(*c.vm, *o)) return c.script_error_stop("GameObjectTypeWrapper::Get_Bribe_Cost -- bribing object is dead");
    const TypeIndex bt = store(c)->type(detail::object_handle(*o));
    if (!valid_type(c, bt)) return push_num(c, base);
    const double f = static_cast<double>(
        types(c)->get(bt, corrupted ? objects::tags::Bribe_Modifier_On_Corrupted_Planets : objects::tags::Bribe_Modifier_On_Uncorrupted_Planets));
    return push_num(c, base * f);
}
// Is_Obsolete(player) (§2.8; STRATEGIC_GAPS §5.1 [H]): the type is in the player's LOCKED list (+0x1C8, the list
// Is_Build_Locked / buildability step 8 read; writers LOCK_UNIT, Lua Lock_Tech, the super-weapon hack abilities - all
// GalacticSim::lock_type). No automatic obsolescence. Without a sim: the world's Lock_Tech overrides.
int m_type_is_obsolete(Call& c) {
    if (c.nargs != 1)
        return c.script_error_stop("GameObjectTypeWrapper::Is_Obsolete -- invalid number of parameters. Expected 1, got %d.", c.nargs);
    const Ud* player = c.userdata(1, detail::cls_player());
    if (!player) return c.script_error_stop("GameObjectTypeWrapper::Is_Obsolete -- invalid type for parameter 1. Expected player");
    const auto t = static_cast<TypeIndex>(c.self->value);
    if (ScriptHooks* hk = hooks(c); hk && hk->type_obsolete) return push_bool(c, hk->type_obsolete(t, player->id));
#if ALAMO_LUA_PLAYERS
    if (LuaPlayerWorld* w = players(c); w && w->valid(player->id)) {
        if (const galactic::GalacticSim* sim = w->galactic()) return push_bool(c, sim->type_locked(player->id, t));
        return push_bool(c, w->tech_lock(player->id, t) == 1);
    }
#endif
    return push_bool(c, false);
}

// ================================================================ PlayerWrapper

int m_get_gamespy_stats_player_id(Call& c) { return push_num(c, -1.0); }  // [port] no GameSpy stats id (player +0x398)

// Give_Random_Sliceable_Tech() (§2.9).
int m_give_random_sliceable_tech(Call& c) {
    const int32_t player = c.self->id;
    if (ScriptHooks* hk = hooks(c); hk && hk->give_random_sliceable_tech) {
        const TypeIndex t = hk->give_random_sliceable_tech(player);
        return t == objects::kNone ? 0 : push_type(c, t);
    }
#if ALAMO_LUA_PLAYERS
    LuaPlayerWorld* w = players(c);
    const objects::GameObjectTypes* ty = types(c);
    if (!w || !ty || !w->valid(player)) return 0;
    // limit: retail MCX5_RE_ANSWERS Q3.1 / Q3.2 (player ctor max tech 5, 0x27e04a; data raises it)
    constexpr int32_t kMaxTechLevel = 5;  // without a sim; with one, 0x282190 (GalacticSim::raise_tech_level) uses P +0x88
    const std::string faction = w->faction_name(player);
    for (int attempt = 0; attempt < 2; ++attempt) {
        std::vector<TypeIndex> cand;
        std::vector<float> cumulative;
        float total = 0.0f;
        for (TypeIndex t = 0; t < ty->size(); ++t) {
            if (!affiliated(c, t, faction) || ty->get(t, objects::tags::Tech_Level) > w->tech_level(player)) continue;
            if (!ty->get(t, objects::tags::Build_Initially_Locked) || !ty->get(t, objects::tags::Build_Can_Be_Unlocked_By_Slicer)) continue;
            if (w->tech_lock(player, t) == 0) continue;  // already in the unlocked list
            if (const galactic::GalacticSim* gs = w->galactic(); gs && gs->type_unlocked(player, t)) continue;  // OI lua
            const float cost = ty->get_float(t, objects::tags::Slice_Cost_Credits);
            if (!(cost > 0.0f)) continue;  // w = 1 / cost must be > 0
            total += 1.0f / cost;
            cand.push_back(t);
            cumulative.push_back(total);
        }
        if (cand.empty()) {
            if (w->tech_level(player) == 0 && attempt == 0) {  // raise and retry
                w->set_tech_level(player, 1);
                continue;
            }
            return 0;
        }
        if (!(total > 0.0f)) return 0;
        SimRng* r = synced(c);
        const float x = r ? r->range_float(0.0f, total) : 0.0f;
        const size_t i = static_cast<size_t>(std::lower_bound(cumulative.begin(), cumulative.end(), x) - cumulative.begin());
        const TypeIndex pick = cand[std::min(i, cand.size() - 1)];
        if (cand.size() == 1) {
            if (galactic::GalacticSim* gs = w->galactic()) gs->raise_tech_level(player);
            else if (w->tech_level(player) < kMaxTechLevel) w->set_tech_level(player, w->tech_level(player) + 1);
        } else {
            w->states()[static_cast<size_t>(player)].tech_override[pick] = false;
            // OI lua: the sim's unlocked list (P +0x1B0, read by build_locked when initial build locks are on).
            if (galactic::GalacticSim* gs = w->galactic()) gs->unlock_type(player, static_cast<uint32_t>(pick));
        }
        return push_type(c, pick);
    }
#endif
    return 0;
}

// Retail 0x603de0. In galactic mode it flags the auto-resolve's retreat (0x60cf00), ignores that answer and returns true.
// The port's auto-resolve ends in the tick that starts it (GALACTIC_DIALOGS §1.5), so there is no retreat to flag. In a
// battle the retreat coordinator answers. A wrapper without a player returns nothing.
int m_retreat(Call& c) {
#if ALAMO_LUA_PLAYERS
    LuaPlayerWorld* w = players(c);
    const int32_t player = c.self->id;
    if (!w || !w->valid(player)) return 0;
    ++w->states()[static_cast<size_t>(player)].retreat_requests;
    if (const objects::ObjectStore* st = store(c); st && st->mode() == objects::ModeKind::Galactic) return push_bool(c, true);
    const ScriptHooks* hk = hooks(c);
    if (!hk || !hk->request_retreat) return push_bool(c, false);  // [port] no hook: refused, the script goes on
    const int32_t answer = hk->request_retreat(player);
    if (answer < 0) c.script_error_stop("PlayerWrapper::Lua_Retreat -- No retreat coordinator!  What's going on?");
    return push_bool(c, answer > 0);
#else
    return 0;
#endif
}

}  // namespace remaining_bindings

}  // namespace alamo::lua
