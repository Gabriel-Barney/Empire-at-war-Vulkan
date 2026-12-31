// Binding family: L1 final - the last unbound globals and methods of the RE binding table (alamo/lua/script_remaining.hpp
// has the list, the host contract and the error discipline). Specs: legacy docs/re/LUA_API.md (error strings), legacy docs/re/L1_S4_REMAINING.md,
// legacy docs/re/AI_TACTICAL.md, legacy docs/re/AI_GALACTIC.md, legacy docs/re/TACTICAL_COMBAT.md, legacy docs/re/OBJECT_TYPES.md, legacy docs/re/FOG_OF_WAR.md. Port choices are marked [port];
// the docs' [H] / [M] / [L] keep their mark.
//
// Determinism: walks use the store's insertion lists and the task forces' unit lists (host order); picks that need a
// random number draw from the SYNCED GameRandom stream; ties go to the earliest entry; per-object state lives in
// ObjectBridge (ordered by id); the GlobalValue fallback table lives in the VM registry (string keys, lookups only).
// Floating-point: distances in double with dmath::sqrt only where a length is needed (comparisons use squares).

#include "bind_script_remaining_internal.hpp"

namespace alamo::lua {

using namespace remaining_bindings;

namespace remaining_bindings {

constexpr char kGlobalValueStoreKey[] = "alamo.gv.store";   // light userdata: GlobalValueStore*
constexpr char kScriptWrapperHostKey[] = "alamo.script.host";  // light userdata: ScriptWrapperHost*
constexpr char kAiScriptKey[] = "alamo.ai.script";          // bind_ai.cpp: the calling script id

// ---------------------------------------------------------------- small helpers

int push_num(Call& c, double d) {
    lua_pushnumber(c.L, d);
    return 1;
}
bool to_bool(const Call& c, int i) { return lua_toboolean(c.L, c.idx(i)) != 0; }
bool is_table(const Call& c, int i) { return c.has(i) && lua_type(c.L, c.idx(i)) == LUA_TTABLE; }

// Errors and warnings: Call::script_error_stop / Call::script_warning (the original's helpers, legacy docs/re/SCRIPT_GAPS.md
// conventions: logged, no unwind, nil result).
uint32_t cls_of(const char* name) { return detail::class_id(name); }
uint32_t cls_blocking() {
    static const uint32_t c = cls_of("BlockingStatus");
    return c;
}
uint32_t cls_ai_status() {
    static const uint32_t c = cls_of("AIBlockingStatus");
    return c;
}
uint32_t cls_script_wrapper() {
    static const uint32_t c = cls_of("LuaScriptWrapper");
    return c;
}

ObjectBridge* bridge(Call& c) { return c.vm->attached.objects; }
ScriptHooks* hooks(Call& c) {
    ObjectBridge* b = bridge(c);
    return b ? b->script_hooks : nullptr;
}
AiScriptHost* ai(Call& c) { return c.vm->attached.ai; }
AiTacticalScriptHost* ai_tactical(Call& c) { return c.vm->attached.ai_tactical; }
int32_t script_id(lua_State* L) {
    lua_pushstring(L, kAiScriptKey);
    lua_rawget(L, LUA_REGISTRYINDEX);
    const int32_t id = lua_type(L, -1) == LUA_TNUMBER ? detail::to_int(lua_tonumber(L, -1)) : -1;
    lua_pop(L, 1);
    return id;
}
objects::ObjectStore* store(Call& c) { return c.vm->host.store; }
const objects::GameObjectTypes* types(Call& c) { return c.vm->host.types; }
ObjectHandle self_object(Call& c) { return detail::object_handle(*c.self); }
SimRng* synced(Call& c) { return c.vm->host.rng ? &c.vm->host.rng->synced() : nullptr; }

bool valid_type(Call& c, TypeIndex t) {
    const objects::GameObjectTypes* ty = types(c);
    return ty && t != objects::kNone && t < ty->size();
}
std::string_view type_name(Call& c, TypeIndex t) {
    const objects::GameObjectTypes* ty = types(c);
    if (!ty || t >= ty->raw().type_count()) return {};
    return ty->name(t);
}
std::string object_name(Call& c, ObjectHandle h) { return std::string(type_name(c, store(c)->type(h))); }

// A type argument: a type name or a GameObjectTypeWrapper (kNone when unknown).
TypeIndex type_arg(Call& c, int i, std::string& name) {
    if (const Ud* t = c.userdata(i, detail::cls_type())) {
        name = std::string(type_name(c, static_cast<TypeIndex>(t->value)));
        return static_cast<TypeIndex>(t->value);
    }
    if (!c.is_string(i)) return objects::kNone;
    name = std::string(c.string(i));
    return types(c) ? types(c)->raw().find(name) : objects::kNone;
}
int push_type(Call& c, TypeIndex t) {
    if (!valid_type(c, t)) return push_nil(c);
    detail::push_type(c.L, *c.vm, t);
    return 1;
}
int push_object(Call& c, ObjectHandle h) {
    if (!h || !store(c)->alive(h)) return push_nil(c);
    detail::push_object(c.L, *c.vm, h);
    return 1;
}


// The live units of a task force (the AI host's list order).
std::vector<ObjectHandle> tf_units(Call& c, int32_t tf) {
    std::vector<ObjectHandle> out;
    AiScriptHost* h = ai(c);
    if (!h) return out;
    for (const ObjectHandle u : h->tf_units(tf))
        if (u && store(c)->alive(u)) out.push_back(u);
    return out;
}


// An "object or AI target" argument -> its object (null when the AI target has none or the object is dead).
ObjectHandle object_or_target(Call& c, const AiArg& a) {
    if (a.object) return a.object;
    if (a.target >= 0)
        if (AiScriptHost* h = ai(c)) {
            const ObjectHandle o = h->target_object(a.target);
            if (o && store(c)->alive(o)) return o;
        }
    return {};
}

double dist_sq(Vec3 a, Vec3 b) {
    const double dx = static_cast<double>(a.x) - static_cast<double>(b.x);
    const double dy = static_cast<double>(a.y) - static_cast<double>(b.y);
    const double dz = static_cast<double>(a.z) - static_cast<double>(b.z);
    return dx * dx + dy * dy + dz * dz;
}

RemainingObjectState* edit_state(Call& c, ObjectId id) {
    ObjectBridge* b = bridge(c);
    return b ? &b->remaining_state(id) : nullptr;
}

// A BlockingStatus that is finished at once (serial 0, bind_objects_queries.cpp) [port: the host accepted a fire-and-forget order].
int push_finished_block(Call& c) {
    Ud u;
    u.cls = cls_blocking();
    detail::push_engine_userdata(c.L, u);
    return 1;
}
int push_ai_status(Call& c, int32_t status) {
    if (status < 0) return push_nil(c);
    Ud u;
    u.cls = cls_ai_status();
    u.id = status;
    detail::push_engine_userdata(c.L, u);
    return 1;
}


// ---------------------------------------------------------------- space fields (data fallback)

// The space-field objects of the mode (insertion order) matching `mask` [port: legacy docs/re/FOG_OF_WAR.md dense-mask rule].
std::vector<FieldHit> space_fields(Call& c, uint32_t mask) {
    std::vector<FieldHit> out;
    const objects::ObjectStore* st = store(c);
    const objects::GameObjectTypes* ty = types(c);
    if (!st || !ty) return out;
    static const objects::BehaviorTypeId kObstacle = objects::behavior_type_id("SPACE_OBSTACLE");
    for (const ObjectHandle h : detail::script_objects(*st)) {
        if (!st->alive(h)) continue;
        const TypeIndex t = st->type(h);
        if (t >= ty->size()) continue;
        uint32_t kind = 0;
        if (ty->get(t, objects::tags::Is_Asteroid_Field)) kind |= kFieldAsteroid;  // §1.6: Is_Impassable_Asteroid ignored
        if (ty->get(t, objects::tags::Is_Ion_Storm)) kind |= kFieldIonStorm;
        if (ty->get(t, objects::tags::Is_Nebula)) kind |= kFieldNebula;
        if ((kind & mask) == 0) continue;
        if (kObstacle != objects::kNoBehavior && !st->has_behavior(h, kObstacle)) continue;
        const Vec3 p = st->position(h);
        const std::array<float, 4> off = ty->get(t, objects::tags::Space_Obstacle_Offset);
        out.push_back({h, {p.x + off[0], p.y + off[1], p.z}, ty->get(t, objects::tags::Space_Obstacle_Radius), kind});
    }
    return out;
}
double xy_dist_sq(Vec3 a, Vec3 b) {
    const double dx = static_cast<double>(a.x) - static_cast<double>(b.x);
    const double dy = static_cast<double>(a.y) - static_cast<double>(b.y);
    return dx * dx + dy * dy;
}
bool point_in_field(Call& c, Vec3 p, uint32_t mask) {
    if (ScriptHooks* hk = hooks(c); hk && hk->point_in_field) return hk->point_in_field(p, mask);
    for (const FieldHit& f : space_fields(c, mask)) {
        const double r = static_cast<double>(f.radius);
        if (r > 0.0 && xy_dist_sq(p, f.centre) <= r * r) return true;
    }
    return false;
}
ObjectHandle nearest_field(Call& c, Vec3 p, uint32_t mask) {
    if (ScriptHooks* hk = hooks(c); hk && hk->nearest_field) return hk->nearest_field(p, mask);
    ObjectHandle best;
    double best_d = 0.0;
    for (const FieldHit& f : space_fields(c, mask)) {
        const double d = xy_dist_sq(p, f.centre);
        if (!best || d < best_d) {
            best = f.h;
            best_d = d;
        }
    }
    return best;
}

// ================================================================ globals

// The singleton objects' call (Budget, DiscreteDistribution, WeightedTypeList, SFXManager, GlobalValue): nothing
// [port: LuaUserVar's default Function_Call].
int g_noop(Call&) { return 0; }
// SFXManager() returns the object itself (§1.7).
int g_sfx_manager(Call& c) {
    lua_pushvalue(c.L, 1);
    return 1;
}

int g_point_in(Call& c, uint32_t mask, const char* name) {
    if (c.nargs != 1) return c.script_error_stop("%s -- invalid number of parameters. Expected 1, got %d.", name, c.nargs);
    Vec3 p{};
    if (position_arg(c, 1, p) != PosArg::Ok) return c.script_error_stop("%s -- could not extract a position from parameter 1.", name);
    return push_bool(c, point_in_field(c, p, mask));
}
int g_is_point_in_asteroid_field(Call& c) { return g_point_in(c, kFieldAsteroid, "Is_Point_In_Asteroid_Field"); }
int g_is_point_in_ion_storm(Call& c) { return g_point_in(c, kFieldIonStorm, "Is_Point_In_Ion_Storm"); }
int g_is_point_in_nebula(Call& c) { return g_point_in(c, kFieldNebula, "Is_Point_In_Nebula"); }

int g_find_nearest_space_field(Call& c) {
    constexpr const char* kName = "Find_Nearest_Space_Field";
    if (!store(c) || store(c)->mode() != objects::ModeKind::Space)
        return c.script_error_stop("%s -- may only be used in space mode", kName);  // checked first (§1.6)
    if (c.nargs != 1 && c.nargs != 2)
        return c.script_error_stop("%s -- invalid number of paraneters. Expected 1 or 21, got %d.", kName, c.nargs);  // [H] text
    Vec3 p{};
    if (position_arg(c, 1, p) != PosArg::Ok) return c.script_error_stop("%s -- could not deduce source position from parameter 1", kName);
    uint32_t mask = kFieldAsteroid | kFieldIonStorm | kFieldNebula;  // default 0x1c (§1.6)
    if (c.nargs == 2) {
        if (!c.is_string(2)) return c.script_error_stop("%s -- invalid type for parameter 2. Expected string.", kName);
        mask = parse_space_field_mask(c.string(2));
        if (mask == 0) return c.script_error_stop("%s -- unknown field type %s", kName, std::string(c.string(2)).c_str());
    }
    const ObjectHandle h = nearest_field(c, p, mask);
    if (!h || !store(c)->alive(h)) return 0;  // nothing
    detail::push_object(c.L, *c.vm, h);
    return 1;
}

int g_are_on_opposite_sides_of_shield(Call& c) {
    constexpr const char* kName = "Are_On_Opposite_Sides_Of_Shield";
    if (c.nargs != 2 && c.nargs != 4)
        return c.script_error_stop("%s -- invalid number of parameters. Expected 2 or 4, got %d.", kName, c.nargs);
    Vec3 a{}, b{};
    if (position_arg(c, 1, a) != PosArg::Ok) return c.script_error_stop("%s -- could not extract a position from parameter 1.", kName);
    if (position_arg(c, 2, b) != PosArg::Ok) return c.script_error_stop("%s -- could not extract a position from parameter 2.", kName);
    int32_t player = -1;
    bool friendly = false;
    if (c.nargs == 4) {
        const Ud* pl = c.userdata(3, detail::cls_player());
        if (!pl) return c.script_error_stop("%s -- invalid type for parameter 3. Expected player.", kName);
        if (!is_bool(c, 4)) return c.script_error_stop("%s -- invalid type for parameter 4. Expected boolean.", kName);
        player = pl->id;
        friendly = to_bool(c, 4);
    }
    // §1.2: needs a land mode in the stack [port: the VM's store is that land mode, or its parent store is one].
    const objects::ObjectStore* ps = detail::parent_store(*c.vm);
    if (store(c)->mode() != objects::ModeKind::Land && !(ps && ps->mode() == objects::ModeKind::Land))
        return c.script_error_stop("%s -- only valid in land mode", kName);
    ScriptHooks* hk = hooks(c);
    if (hk && c.nargs == 4 && hk->opposite_sides_of_shield4) return push_bool(c, hk->opposite_sides_of_shield4(a, b, player, friendly));
    return push_bool(c, hk && hk->opposite_sides_of_shield && hk->opposite_sides_of_shield(a, b, player));
}

int g_force_weather(Call& c) {
    ScriptHooks* hk = hooks(c);
    if (!(hk && hk->force_weather)) return c.script_warning("Force_Weather -- no weather system in this mode");
    hk->force_weather();
    return 0;
}

// Find_Best_Local_Threat_Center(objects, radius) (L1_S4_REMAINING §1.1 [H]):
//   * entries that are not objects: warning, skipped; dead objects skipped; the list sorted by object id;
//     empty -> warning "no objects supplied", nothing;
//   * k = min(10, ceil(n / 4)) centres: k <= 1 -> the mean 2D position, no draw; else per centre (index order) two
//     synced draws y = float(minY, maxY) then x = float(minX, maxX), then 5 Lloyd iterations (nearest centre by 2D
//     squared distance, strict <; empty centres keep their position);
//   * score = sum of AI_Combat_Power of the objects within `radius` (2D, compared in double) [port: the type's value,
//     no squad-fill scaling]; best = highest, ties to the later centre; best <= 0 -> nothing;
//   * returns Position(x, y, 0) and the score.
int g_find_best_local_threat_center(Call& c) {
    constexpr const char* kName = "Find_Best_Local_Threat_Center";
    if (c.nargs != 2) return c.script_error_stop("%s -- invalid number of parameters. Expected 2, got %d.", kName, c.nargs);
    if (!is_table(c, 1)) return c.script_error_stop("%s -- invalid type for parameter 1. Expected table.", kName);
    if (!c.is_number(2)) return c.script_error_stop("%s -- invalid type for parameter 2. Expected number.", kName);
    const double radius = c.number(2);
    std::vector<ObjectHandle> units;
    const int t = c.idx(1);
    const int n = luaL_getn(c.L, t);
    for (int k = 1; k <= n; ++k) {
        lua_rawgeti(c.L, t, k);
        const auto* ud = lua_type(c.L, -1) == LUA_TUSERDATA ? static_cast<const Ud*>(lua_touserdata(c.L, -1)) : nullptr;
        if (ud && ud->cls == detail::cls_game_object()) {
            if (detail::object_alive(*c.vm, *ud)) units.push_back(detail::object_handle(*ud));
        } else {
            c.script_warning(Call::Warning::InvalidArgument, "%s -- invalid type for entry at index %d in object table.", kName, k);
        }
        lua_pop(c.L, 1);
    }
    const objects::ObjectStore* st = store(c);
    if (units.empty()) return c.script_warning("%s -- no objects supplied", kName);
    std::stable_sort(units.begin(), units.end(), [st](ObjectHandle a, ObjectHandle b) { return st->id(a) < st->id(b); });
    const size_t count = units.size();
    std::vector<double> px(count), py(count), power(count, 0.0);
    const objects::GameObjectTypes* ty = types(c);
    for (size_t i = 0; i < count; ++i) {
        const Vec3 p = st->position(units[i]);
        px[i] = p.x;
        py[i] = p.y;
        const TypeIndex ti = st->type(units[i]);
        if (ty && ti < ty->size()) power[i] = static_cast<double>(ty->get(ti, objects::tags::AI_Combat_Power));
    }
    const size_t k = std::min<size_t>(10, (count + 3) / 4);
    std::vector<double> cx, cy;
    if (k <= 1) {
        double sx = 0.0, sy = 0.0;
        for (size_t i = 0; i < count; ++i) {
            sx += px[i];
            sy += py[i];
        }
        cx.push_back(sx / static_cast<double>(count));
        cy.push_back(sy / static_cast<double>(count));
    } else {
        float min_x = static_cast<float>(px[0]), max_x = min_x, min_y = static_cast<float>(py[0]), max_y = min_y;
        for (size_t i = 1; i < count; ++i) {
            min_x = std::min(min_x, static_cast<float>(px[i]));
            max_x = std::max(max_x, static_cast<float>(px[i]));
            min_y = std::min(min_y, static_cast<float>(py[i]));
            max_y = std::max(max_y, static_cast<float>(py[i]));
        }
        SimRng* r = synced(c);
        for (size_t j = 0; j < k; ++j) {
            const float y = r ? r->range_float(min_y, max_y) : min_y;
            const float x = r ? r->range_float(min_x, max_x) : min_x;
            cx.push_back(x);
            cy.push_back(y);
        }
        std::vector<size_t> owner(count, 0);
        for (int iter = 0; iter < 5; ++iter) {
            for (size_t i = 0; i < count; ++i) {
                size_t best = 0;
                double best_d = 0.0;
                for (size_t j = 0; j < k; ++j) {
                    const double dx = px[i] - cx[j], dy = py[i] - cy[j];
                    const double d = dx * dx + dy * dy;
                    if (j == 0 || d < best_d) {
                        best = j;
                        best_d = d;
                    }
                }
                owner[i] = best;
            }
            for (size_t j = 0; j < k; ++j) {
                double sx = 0.0, sy = 0.0, m = 0.0;
                for (size_t i = 0; i < count; ++i)
                    if (owner[i] == j) {
                        sx += px[i];
                        sy += py[i];
                        m += 1.0;
                    }
                if (m > 0.0) {
                    cx[j] = sx / m;
                    cy[j] = sy / m;
                }
            }
        }
    }
    const double r2 = radius * radius;
    double best_score = 0.0;
    size_t best = cx.size();
    for (size_t j = 0; j < cx.size(); ++j) {
        double s = 0.0;
        for (size_t i = 0; i < count; ++i) {
            const double dx = px[i] - cx[j], dy = py[i] - cy[j];
            if (dx * dx + dy * dy <= r2) s += power[i];
        }
        if (best == cx.size() || s >= best_score) {
            best = j;
            best_score = s;
        }
    }
    if (best == cx.size() || best_score <= 0.0) return 0;
    push_position(c.L, {static_cast<float>(cx[best]), static_cast<float>(cy[best]), 0.0f});
    lua_pushnumber(c.L, best_score);
    return 2;
}

// _ProduceObject(player, type, planet) (§1.9): a wrong argument count is logged and the call goes on; missing
// arguments -> "Invalid parameter, Player: Ok/Invalid, ..." and nothing. The galactic production check + the
// Production event on the direct path = GalacticSim::enqueue (the players family's sim) [port: the plan Budget's
// reservation 0x6bd600 is not modelled]. Refused -> "Scheduling Production Event Failed!", nothing. Queued -> a
// BlockingStatus [port: finished at once; the original ProductionBlockStatus 0x696830 follows the build].
int g_produce_object(Call& c) {
    if (c.nargs != 3) c.script_error_stop("ProduceObjectClass::Function_Call -- Invalid Number of parameters: %d should be 3.", c.nargs);
    const Ud* player = c.userdata(1, detail::cls_player());
    std::string tname;
    const TypeIndex t = type_arg(c, 2, tname);
    const Ud* planet = c.userdata(3, detail::cls_game_object());
    const bool planet_ok = planet && detail::object_alive(*c.vm, *planet);
    if (!player || !valid_type(c, t) || !planet_ok)
        return c.script_error_stop("ProduceObjectClass::Function_Call -- Invalid parameter, Player: %s, Object: %s, Planet: %s",
                            player ? "Ok" : "Invalid", valid_type(c, t) ? "Ok" : "Invalid", planet_ok ? "Ok" : "Invalid");
#if ALAMO_LUA_PLAYERS
    LuaPlayerWorld* w = c.vm->attached.players;
    galactic::GalacticSim* sim = w ? w->galactic() : nullptr;
    if (sim && sim->enqueue(player->id, sim->planet_of(detail::object_handle(*planet)), t) == commands::RejectReason::None)
        return push_finished_block(c);
#endif
    return c.script_error_stop("ProduceObjectClass::Function_Call -- Scheduling Production Event Failed!");
}

// ================================================================ GlobalValue (GlobalValueClass extras, §1.5)

// Stack slots one table level of push_value / value_at uses (the table, a key and its value): nested levels pass the
// LUA_MINSTACK slots a C function is guaranteed.
constexpr int kValueStack = 3;

void push_value(lua_State* L, const AiGlobalValue& v, int depth = 0) {
    switch (v.kind) {
        case AiGlobalValue::Number: lua_pushnumber(L, v.number); break;
        case AiGlobalValue::String: lua_pushlstring(L, v.text.data(), v.text.size()); break;
        case AiGlobalValue::Boolean: lua_pushboolean(L, v.number != 0.0 ? 1 : 0); break;
        case AiGlobalValue::Table: {
            const size_t n = std::min(v.keys.size(), v.values.size());
            int narray = 0;
            int nhash = 0;
            if (depth < 16) {
                for (size_t i = 0; i < n; ++i) {
                    const AiGlobalValue& k = v.keys[i];
                    if (k.kind == AiGlobalValue::Nil) continue;
                    if (k.kind == AiGlobalValue::Number) {
                        const double d = k.number;
                        if (d >= 1.0 && d <= static_cast<double>(n) && static_cast<double>(static_cast<int>(d)) == d) {
                            ++narray;
                            continue;
                        }
                    }
                    ++nhash;
                }
            }
            if (!lua_checkstack(L, kValueStack)) {
                lua_pushnil(L);
                break;
            }
            alamo_lua_createtable(L, narray, nhash);
            if (depth < 16)
                for (size_t i = 0; i < n; ++i) {
                    const AiGlobalValue& k = v.keys[i];
                    if (k.kind == AiGlobalValue::Nil) continue;
                    if (k.kind == AiGlobalValue::Number) {
                        const double d = k.number;
                        if (d >= 1.0 && d <= static_cast<double>(narray) && static_cast<double>(static_cast<int>(d)) == d) {
                            push_value(L, v.values[i], depth + 1);
                            lua_rawseti(L, -2, static_cast<int>(d));
                            continue;
                        }
                    }
                    push_value(L, k, depth + 1);
                    push_value(L, v.values[i], depth + 1);
                    if (lua_isnil(L, -2)) lua_pop(L, 2);
                    else lua_rawset(L, -3);
                }
            break;
        }
        default: lua_pushnil(L); break;
    }
}
// A storable value: nil, number, string, boolean, or a table of those (keys number / string / boolean; depth 16).
// False for userdata (LuaUserVar), functions and threads, anywhere in the value.
bool value_at(lua_State* L, int i, AiGlobalValue& v, int depth = 0) {
    if (i < 0) i = lua_gettop(L) + i + 1;
    v = AiGlobalValue{};
    switch (lua_type(L, i)) {
        case LUA_TNIL: return true;
        case LUA_TNUMBER:
            v.kind = AiGlobalValue::Number;
            v.number = lua_tonumber(L, i);
            return true;
        case LUA_TSTRING:
            v.kind = AiGlobalValue::String;
            v.text.assign(lua_tostring(L, i), lua_strlen(L, i));
            return true;
        case LUA_TBOOLEAN:
            v.kind = AiGlobalValue::Boolean;
            v.number = lua_toboolean(L, i) ? 1.0 : 0.0;
            return true;
        case LUA_TTABLE: {
            if (depth >= 16 || !lua_checkstack(L, kValueStack)) return false;
            v.kind = AiGlobalValue::Table;
            lua_pushnil(L);
            while (lua_next(L, i) != 0) {
                AiGlobalValue key, val;
                if (!value_at(L, -2, key, depth + 1) || !value_at(L, -1, val, depth + 1) || key.kind == AiGlobalValue::Table) {
                    lua_pop(L, 2);
                    return false;
                }
                v.keys.push_back(std::move(key));
                v.values.push_back(std::move(val));
                lua_pop(L, 1);
            }
            return true;
        }
        default: return false;
    }
}
GlobalValueStore& fallback_values(const Call& c) {
    auto* store = c.vm->host.fallback_values;
    return store ? *store : process_global_values();
}
// GlobalValue.Get(name): exactly 1 string; the stored value, nothing when unknown.
int m_gv_get(Call& c) {
    if (c.nargs != 1) return c.script_error_stop("GlobalValue::Get -- invalid number of parameters. Expected 1, got %d.", c.nargs);
    if (!c.is_string(1)) return c.script_error_stop("GlobalValue::Get -- invalid type for parameter 1. Expected string.");
    const std::string_view name = c.string(1);
    const AiGlobalValue* vp = nullptr;
    AiGlobalValue copy;
    if (const GlobalValueStore* s = c.vm->attached.global_values) {
        vp = s->get_ptr(name);
    } else if (AiScriptHost* h = ai(c)) {
        if (h->has_global_value_ptr()) {
            vp = h->global_value_ptr(name);
        } else {
            copy = h->global_value(name);
            vp = &copy;
        }
    } else {
        vp = fallback_values(c).get_ptr(name);
    }
    if (!vp || vp->kind == AiGlobalValue::Nil) return 0;
    push_value(c.L, *vp);
    return 1;
}
// GlobalValue.Set(name, value): exactly 2 args, name a string; userdata refused; nil erases.
int m_gv_set(Call& c) {
    if (c.nargs != 2) return c.script_error_stop("GlobalValue::Set -- invalid number of parameters. Expected 2, got %d.", c.nargs);
    if (!c.is_string(1)) return c.script_error_stop("GlobalValue::Set -- invalid type for parameter 1. Expected string.");
    const std::string_view name = c.string(1);
    AiGlobalValue v;
    if (!value_at(c.L, c.idx(2), v)) return c.script_error_stop("GlobalValue::Set -- value cannot be a Lua User Variable");
    if (GlobalValueStore* s = c.vm->attached.global_values) s->set(name, std::move(v));
    else if (AiScriptHost* h = ai(c)) h->set_global_value(name, v);
    else fallback_values(c).set(name, std::move(v));
    return 0;
}

// ================================================================ task forces

int m_tf_add_force(Call& c) {
    const Ud* o = c.userdata(1, detail::cls_game_object());
    if (!o || !detail::object_alive(*c.vm, *o)) return c.script_error_stop("TaskForceClass::Add_Force -- Invalid Parameter 1, expected a GameObjectClass");
    if (AiScriptHost* h = ai(c)) h->tf_add_unit(c.self->id, detail::object_handle(*o));
    return 0;  // returns nothing (§2.12)
}

// HardPointType names (index = value; the weapon types are 5..10).
constexpr std::string_view kHardPointTypes[] = {
    "HARD_POINT_ENGINE",          "HARD_POINT_SHIELD_GENERATOR", "HARD_POINT_GRAVITY_WELL",       "HARD_POINT_FIGHTER_BAY",
    "HARD_POINT_TRACTOR_BEAM",    "HARD_POINT_WEAPON_LASER",     "HARD_POINT_WEAPON_MISSILE",     "HARD_POINT_WEAPON_TORPEDO",
    "HARD_POINT_WEAPON_ION_CANNON", "HARD_POINT_WEAPON_MASS_DRIVER", "HARD_POINT_WEAPON_SPECIAL", "HARD_POINT_ENABLE_SPECIAL_ABILITY",
    "HARD_POINT_DUMMY_ART"};
// Add_ / Remove_ / Clear_Opportunity_Fire_Event_Subscription(s) (§2.12): a weapon hard-point type name.
int tf_subscription(Call& c, int op, const char* name) {
    int32_t type = -1;
    if (op != 2) {
        if (c.nargs != 1) return c.script_error_stop("%s -- invalid number of paramters. Expected 1, got %d.", name, c.nargs);  // [H] text
        if (!c.is_string(1)) return c.script_error_stop("%s -- invalid type for parameter 1. Expected string", name);
        for (size_t i = 0; i < std::size(kHardPointTypes); ++i)
            if (ascii_iequals(kHardPointTypes[i], c.string(1))) type = static_cast<int32_t>(i);
        if (type < 0) return c.script_error_stop("%s -- unknown hard point type %s", name, std::string(c.string(1)).c_str());
        if (type < 5 || type > 10) return c.script_error_stop("%s -- %s is not a weapon hard point type", name, std::string(c.string(1)).c_str());
    }
    AiScriptHost* h = ai(c);
    if (h && h->tf_opportunity_fire_subscription(c.self->id, op, type) != 0)
        c.script_warning("Add_Opportunity_Fire_Event_Subscription -- %s %s", std::string(c.string(1)).c_str(),
                       op == 0 ? "is already subscribed" : "is not subscribed");  // [H] the remove warning says "Add_..."
    return 0;
}
int m_tf_add_subscription(Call& c) { return tf_subscription(c, 0, "Add_Opportunity_Fire_Event_Subscription"); }
int m_tf_remove_subscription(Call& c) { return tf_subscription(c, 1, "Remove_Opportunity_Fire_Event_Subscription"); }
int m_tf_clear_subscriptions(Call& c) { return tf_subscription(c, 2, "Clear_Opportunity_Fire_Event_Subscriptions"); }

// Pushes the object of an "object or AI target" argument (nil when none); returns its stack index.
int push_target_object(Call& c, int i) {
    const ObjectHandle o = object_or_target(c, ai_arg(c, i));
    push_object(c, o);
    return lua_gettop(c.L);
}

// Can_Garrison(host) (§2.5): true when some unit can garrison it (each unit through the object binding, which applies
// the host / mask / capacity rules).
int m_tf_can_garrison(Call& c) {
    if (c.nargs != 1) return c.script_error_stop("TaskForce::Can_Garrison -- invalid number of parameters. Expected 1, got %d.", c.nargs);
    const AiArg a = ai_arg(c, 1);
    if (!a.present || (!a.object && a.target < 0))
        return c.script_error_stop("TaskForce::Can_Garrison -- invalid type for parameter 1. Expected game object or AI target.");
    const int top = lua_gettop(c.L);
    const int arg = push_target_object(c, 1);
    if (lua_isnil(c.L, arg)) {
        lua_settop(c.L, top);
        return c.script_error_stop("TaskForce::Can_Garrison -- target is already dead");
    }
    bool any = false;
    for (const ObjectHandle u : tf_units(c, c.self->id))
        if (call_object_method(c, u, "Can_Garrison", arg, 1)) {
            any = true;
            break;
        }
    lua_settop(c.L, top);
    return push_bool(c, any);
}
// Garrison(host) (§2.5): GameObjectWrapper.Garrison for each unit (unit order). Returns nothing.
int m_tf_garrison(Call& c) {
    const int top = lua_gettop(c.L);
    const int arg = push_target_object(c, 1);
    if (!lua_isnil(c.L, arg))
        for (const ObjectHandle u : tf_units(c, c.self->id)) call_object_method(c, u, "Garrison", arg, 1);
    lua_settop(c.L, top);
    return 0;
}
int m_tf_leave_garrison(Call& c) {
    for (const ObjectHandle u : tf_units(c, c.self->id)) call_object_method(c, u, "Leave_Garrison", c.first, 0);
    return 0;
}
// TaskForceClass.Get_AI_Power_Vs_Unit(target) (§2.12): tactical only; the AI host (sum of P_u x weight minus
// P_target), else [port] the same with weight 1 from type data.
int m_tf_get_ai_power_vs_unit(Call& c) {
    if (store(c)->mode() == objects::ModeKind::Galactic) return c.script_error_stop("Get_AI_Power_Vs_Unit -- only valid in tactical mode");
    if (c.nargs != 1) return c.script_error_stop("Get_AI_Power_Vs_Unit -- invalid number of parameters. Expected 1, got %d.", c.nargs);
    const AiArg other = ai_arg(c, 1);
    if (!other.present || (!other.object && other.target < 0))
        return c.script_error_stop("Get_AI_Power_Vs_Unit -- invalid type for parameter 1. Expected object or ai target.");
    AiArg self;
    self.present = true;
    self.task_force = c.self->id;
    if (AiScriptHost* h = ai(c)) {
        const double v = h->ai_power_vs(self, other);
        if (v > -1.0 || v < -1.0) return push_num(c, v);
    }
    const ObjectHandle o = object_or_target(c, other);
    double sum = 0.0;
    for (const ObjectHandle u : tf_units(c, c.self->id)) sum += type_power(c, u) * power_weight(c, u, o);
    if (o) sum -= type_power(c, o);
    return push_num(c, sum);
}
// Get_Type_Of_Unit(i) (§2.12): element int(i) (0-based) of the TF's type vector [M: the definition's unit types; port:
// the types of the TF's units in list order]; nothing out of range.
int m_tf_get_type_of_unit(Call& c) {
    if (!c.is_number(1)) return c.script_error_stop("TaskForceClass::Get_Type_Of_Unit -- Invalid Parameter 1, expected an integer index");
    const int32_t i = detail::to_int(c.number(1));
    const std::vector<ObjectHandle> units = tf_units(c, c.self->id);
    if (i < 0 || static_cast<size_t>(i) >= units.size()) return 0;
    return push_type(c, store(c)->type(units[static_cast<size_t>(i)]));
}
int m_tf_set_all_abilities_autofire(Call& c) {
    for (const ObjectHandle u : tf_units(c, c.self->id)) call_object_method(c, u, "Set_All_Abilities_Autofire", c.first, c.nargs);
    return 0;
}
int m_tf_set_single_ability_autofire(Call& c) {
    for (const ObjectHandle u : tf_units(c, c.self->id)) call_object_method(c, u, "Set_Single_Ability_Autofire", c.first, c.nargs);
    return 0;
}
// Set_Targeting_Stickiness_Time_Threshold(seconds [, filter]) (§2.12): arg 1 a number; arg 2 a GameObjectCategoryType
// name or a type name. Every unit with UNIT_AI whose type matches gets the override.
int m_tf_set_targeting_stickiness(Call& c) {
    constexpr const char* kName = "Set_Targeting_Stickiness_Time_Threshold";
    if (c.nargs != 1 && c.nargs != 2) return c.script_error_stop("%s - invalid number of parameters. Expected 1 or 2, got %d.", kName, c.nargs);
    if (!c.is_number(1)) return c.script_error_stop("%s - invalid type for parameter 1. Expected string.", kName);  // [H] text
    const objects::GameObjectTypes* ty = types(c);
    uint64_t mask = ~uint64_t{0};
    TypeIndex only = objects::kNone;
    if (c.nargs == 2) {
        const auto m = (ty && c.is_string(2)) ? ty->enums().get(objects::EnumId::GameObjectCategory).convert(c.string(2)) : std::nullopt;
        std::string tn;
        if (m) mask = static_cast<uint64_t>(*m);
        else if ((only = type_arg(c, 2, tn)) == objects::kNone || !valid_type(c, only))
            return c.script_error_stop("%s -- invalid type for parameter 2. Expected string.", kName);
    }
    const float seconds = static_cast<float>(c.number(1));
    static const objects::BehaviorTypeId kUnitAi = objects::behavior_type_id("UNIT_AI");
    for (const ObjectHandle u : tf_units(c, c.self->id)) {
        if (kUnitAi != objects::kNoBehavior && !store(c)->has_behavior(u, kUnitAi)) continue;
        const TypeIndex t = store(c)->type(u);
        if (only != objects::kNone && t != only) continue;
        if (mask != ~uint64_t{0} && (!ty || t >= ty->size() || (ty->get(t, objects::tags::CategoryMask) & mask) == 0)) continue;
        set_stickiness(c, u, seconds);
    }
    return 0;
}

int32_t tf_owner(Call& c, const std::vector<ObjectHandle>& units) { return units.empty() ? -1 : store(c)->owner(units.front()); }

// Find_Closest_Enemy([category]) (§2.12): 0 or 1 argument (a GameObjectCategoryType name; default all bits); the
// nearest live top-level enemy of the TF player with Is_Valid_Target and a CategoryMask bit of the mask, measured from
// the TF position (the mean of its units [port]); [port] no fog test. Nothing when none.
int m_tf_find_closest_enemy(Call& c) {
    if (c.nargs > 1) return c.script_error_stop("Find_Closest_Enemy - Invalid number of parameters - expected 1 or 2, got %d.", c.nargs);  // [H] text
    const objects::GameObjectTypes* ty = types(c);
    objects::ObjectStore* st = store(c);
    if (!ty || !st) return 0;
    uint64_t mask = ~uint64_t{0};
    if (c.nargs == 1) {
        if (!c.is_string(1)) return c.script_error_stop("Find_Closest_Enemy - Invalid type for parameter 1. Expected string.");
        const auto m = ty->enums().get(objects::EnumId::GameObjectCategory).convert(c.string(1));
        if (!m) return c.script_error_stop("Find_Closest_Enemy - unknown category %s", std::string(c.string(1)).c_str());
        mask = static_cast<uint64_t>(*m);
    }
    const std::vector<ObjectHandle> units = tf_units(c, c.self->id);
    if (units.empty()) return 0;
    const int32_t me = tf_owner(c, units);
    double cx = 0.0, cy = 0.0, cz = 0.0;
    for (const ObjectHandle u : units) {
        const Vec3 p = st->position(u);
        cx += p.x;
        cy += p.y;
        cz += p.z;
    }
    const double n = static_cast<double>(units.size());
    const Vec3 centre{static_cast<float>(cx / n), static_cast<float>(cy / n), static_cast<float>(cz / n)};
    ObjectBridge* b = bridge(c);
    ObjectHandle best;
    double best_d = 0.0;
    for (const ObjectHandle h : detail::script_objects(*st)) {
        if (!st->alive(h) || st->container(h) || st->attach_parent(h)) continue;
        const int32_t owner = st->owner(h);
        const bool enemy = (b && b->is_enemy) ? b->is_enemy(me, owner) : (owner != me && owner >= 0 && me >= 0);
        if (!enemy) continue;
        const TypeIndex t = st->type(h);
        if (t >= ty->size() || !ty->get(t, objects::tags::Is_Valid_Target) || (ty->get(t, objects::tags::CategoryMask) & mask) == 0) continue;
        const double d = dist_sq(centre, st->position(h));
        if (!best || d < best_d) {
            best = h;
            best_d = d;
        }
    }
    if (!best) return 0;
    detail::push_object(c.L, *c.vm, best);
    return 1;
}

// Bombing_Run(target) (§2.10): object or AI target (dead -> warning); the tactical AI host, else the mode's bombing
// run manager hook at the target position: started -> a BombingBlockStatus [port: a BlockingStatus finished at once],
// otherwise a warning and nothing.
int m_tf_bombing_run(Call& c) {
    constexpr const char* kName = "LandTaskForceClass::Bombing_Run";
    if (c.nargs != 1) return c.script_error_stop("%s -- invalid number of parameters. Expected 1, got %d.", kName, c.nargs);
    const AiArg a = ai_arg(c, 1);
    if (!c.userdata(1, detail::cls_game_object()) && !c.userdata(1, cls_target()))
        return c.script_error_stop("%s -- invalid type for parameter 1. Exepcted game objecdt or AI target", kName);  // [H] text
    Vec3 pos{};
    if (position_arg(c, 1, pos) != PosArg::Ok) return c.script_warning("%s -- target is already dead", kName);
    if (AiTacticalScriptHost* t = ai_tactical(c)) {
        const int32_t s = t->tf_bombing_run(c.self->id, a, AiPoint{});
        if (s != -2) return push_ai_status(c, s);
    }
    ScriptHooks* hk = hooks(c);
    if (!(hk && hk->bombing_run)) return c.script_warning("%s -- No bombing run available", kName);
    const int32_t player = tf_owner(c, tf_units(c, c.self->id));
    if (!hk->bombing_run(player, pos)) {
        if (hk->bombing_run_available && hk->bombing_run_available(player))
            return c.script_warning("%s -- Target position is within an invalid area. Aborting.", kName);
        return c.script_warning("%s -- No bombing run available", kName);
    }
    Ud u;  // BombingBlockStatus over the player's run (bind_objects_queries.cpp m_block_is_finished / m_block_result)
    u.cls = cls_blocking();
    u.id = player;
    u.reserved = kBlockBombingRun;
    detail::push_engine_userdata(c.L, u);
    return 1;
}
// Fire_Orbital_Bombardment(pos) (§2.10): exactly 1 position-convertible argument; the bombard manager hook. Returns
// nothing; failures are silent.
int m_tf_fire_orbital_bombardment(Call& c) {
    constexpr const char* kName = "LandTaskForceClass::Fire_Orbital_Bombardment";
    if (c.nargs != 1) return c.script_error_stop("%s -- invalid number of parameters. Expected 1, got %d.", kName, c.nargs);
    Vec3 pos{};
    if (position_arg(c, 1, pos) != PosArg::Ok) return c.script_error_stop("%s -- could not extract a position from parameter 1.", kName);
    if (AiTacticalScriptHost* t = ai_tactical(c)) {
        AiPoint pt;
        pt.present = true;
        pt.x = pos.x;
        pt.y = pos.y;
        pt.z = pos.z;
        if (t->tf_orbital_bombardment(c.self->id, ai_arg(c, 1), pt) != -2) return 0;
    }
    if (ScriptHooks* hk = hooks(c); hk && hk->orbital_bombardment) hk->orbital_bombardment(tf_owner(c, tf_units(c, c.self->id)), pos);
    return 0;
}

// Refit_To_Definition(planet, n) (§2.12, legacy docs/re/AI_GALACTIC.md 2.4): the AI host's refit; returns its status.
int m_tf_refit_to_definition(Call& c) {
    if (c.nargs != 2) return c.script_error_stop("Refit_To_Definition: Invalid number of parameters. Expected 2, got %d.", c.nargs);
    const Ud* planet = c.userdata(1, detail::cls_game_object());
    if (!planet || !detail::object_alive(*c.vm, *planet))
        return c.script_error_stop("Refit_To_Definition: Invalid type for parameter 1. Expected planet.");
    if (!c.is_number(2)) return c.script_error_stop("Instantiate_Force: Invalid type for parameter 2. Expected number.");  // [H] text
    AiScriptHost* h = ai(c);
    const int32_t s = h ? h->tf_refit(c.self->id, detail::object_handle(*planet), c.number(2)) : -1;
    if (s == -3) return c.script_error_stop("Refit_To_Definition: the task force definition does not use percentages");
    return push_ai_status(c, s);
}

// FindTarget.Best_Of(taskforce, targets, perception) (§2.12): the entry with the highest perception value > 0 (the
// host evaluates); non-object entries and dead objects: warning, skipped. Nothing when none.
int m_best_of(Call& c) {
    if (c.nargs != 3) return c.script_error_stop("Find_Best_Of -- invalid number of parameters. Expected 3, got %d.", c.nargs);
    const AiArg tf = ai_arg(c, 1);
    if (tf.task_force < 0) return c.script_error_stop("Find_Best_Of -- invalid type for parameter 1. Expected taskforce.");
    if (!is_table(c, 2)) return c.script_error_stop("Find_Best_Of -- invalid type for parameter 2. Expected table of targets.");
    if (!c.is_string(3)) return c.script_error_stop("Find_Best_Of -- unrecognized perception function");
    const std::string perception(c.string(3));
    std::vector<AiArg> targets;
    std::vector<int> index;
    const int t = c.idx(2);
    const int n = luaL_getn(c.L, t);
    for (int k = 1; k <= n; ++k) {
        lua_rawgeti(c.L, t, k);
        AiArg a;
        const auto* ud = lua_type(c.L, -1) == LUA_TUSERDATA ? static_cast<const Ud*>(lua_touserdata(c.L, -1)) : nullptr;
        if (ud && ud->cls == cls_target()) {
            a.present = true;
            a.target = ud->id;
        } else if (ud && ud->cls == detail::cls_game_object()) {
            if (detail::object_alive(*c.vm, *ud)) {
                a.present = true;
                a.object = detail::object_handle(*ud);
            } else {
                c.script_warning("Find_Best_Of -- target %d is dead", k);
            }
        } else {
            c.script_warning(Call::Warning::InvalidArgument, "Find_Best_Of -- invalid type for target %d", k);
        }
        lua_pop(c.L, 1);
        if (a.present) {
            targets.push_back(a);
            index.push_back(k);
        }
    }
    AiScriptHost* h = ai(c);
    const int32_t best = h ? h->best_of(c.vm->attached.ai_script_id, tf.task_force, targets, perception) : -1;
    if (best < 0 || static_cast<size_t>(best) >= index.size()) return 0;
    lua_rawgeti(c.L, t, index[static_cast<size_t>(best)]);
    return 1;
}

// ================================================================ LuaScriptWrapper

LuaVm* target_vm(Call& c) {
    ScriptWrapperHost* h = c.vm->attached.script_host;
    LuaVm* vm = h ? h->script_vm(c.self->id) : nullptr;
    return (vm && vm != c.vm->owner && vm->on_owner_thread()) ? vm : nullptr;
}

// The LuaScriptWrapper of script `id` in `to` (STRATEGIC_GAPS §5.2: cached per (script, target VM), so the same script
// gives the same userdata in one VM).
void push_script_wrapper(lua_State* to, int32_t id) {
    Ud u;
    u.cls = cls_script_wrapper();
    u.id = id;
    detail::push_cached_userdata(to, u, static_cast<lua_Number>(id));
}

// Copies the value at `from_index` of `from` onto `to`'s stack [port]: nil, booleans, numbers, strings, game objects
// (re-wrapped by handle in the target VM, nil when not alive there), types, players, other engine userdata as values,
// tables (recursively, depth 8, copyable keys only; Lua 5.0 next() order - deterministic with the serial patch).
// OI lua (STRATEGIC_GAPS §5.2 [M]): a script object (the source VM's `Script`) becomes a LuaScriptWrapper of that script
// in the target VM - the only place wrappers are created besides set_script_wrapper_global; nil when the source VM's
// ScriptWrapperHost does not know the script. A wrapper is re-pushed through the target VM's wrapper cache.
void copy_value(lua_State* from, LuaVm::Impl& from_vm, int from_index, lua_State* to, LuaVm::Impl& to_vm, int depth) {
    if (from_index < 0) from_index = lua_gettop(from) + from_index + 1;
    switch (lua_type(from, from_index)) {
        case LUA_TBOOLEAN: lua_pushboolean(to, lua_toboolean(from, from_index)); return;
        case LUA_TNUMBER: lua_pushnumber(to, lua_tonumber(from, from_index)); return;
        case LUA_TSTRING: lua_pushlstring(to, lua_tostring(from, from_index), lua_strlen(from, from_index)); return;
        case LUA_TUSERDATA: {
            const auto* ud = static_cast<const Ud*>(lua_touserdata(from, from_index));
            if (!ud || ud->cls == detail::kNoClass) break;
            if (ud->cls == detail::cls_script()) {
                ScriptWrapperHost* h = from_vm.attached.script_host;
                const int32_t id = h && from_vm.owner ? h->script_id(*from_vm.owner) : -1;
                if (id < 0) break;
                push_script_wrapper(to, id);
                return;
            }
            if (ud->cls == cls_script_wrapper()) {
                push_script_wrapper(to, ud->id);
                return;
            }
            if (ud->cls == detail::cls_game_object()) {
                const ObjectHandle h = detail::object_handle(*ud);
                if (to_vm.host.store && to_vm.host.store->alive(h) && to_vm.host.store->id(h) == ud->id) {
                    detail::push_object(to, to_vm, h);
                    return;
                }
                break;
            }
            if (ud->cls == detail::cls_type()) {
                detail::push_type(to, to_vm, static_cast<uint32_t>(ud->value));
                return;
            }
            if (ud->cls == detail::cls_player()) {
                detail::push_player(to, to_vm, ud->id);
                return;
            }
            detail::push_engine_userdata(to, *ud);
            return;
        }
        case LUA_TTABLE: {
            if (depth >= 8) break;
            lua_newtable(to);
            lua_pushnil(from);
            while (lua_next(from, from_index) != 0) {
                const int kt = lua_type(from, -2);
                if (kt == LUA_TNUMBER || kt == LUA_TSTRING || kt == LUA_TBOOLEAN) {
                    copy_value(from, from_vm, -2, to, to_vm, depth + 1);
                    copy_value(from, from_vm, -1, to, to_vm, depth + 1);
                    if (lua_isnil(to, -2)) lua_pop(to, 2);
                    else lua_rawset(to, -3);
                }
                lua_pop(from, 1);
            }
            return;
        }
        default: break;
    }
    lua_pushnil(to);
}

LuaVm::Impl* impl_of(LuaVm& vm);

int m_script_is_valid(Call& c) { return push_bool(c, target_vm(c) != nullptr); }

int m_script_get_variable(Call& c) {
    if (c.nargs != 1) return c.script_error_stop("LuaScriptWrapper::Get_Variable -- invalid number of parameters. Expected 1, got %d.", c.nargs);
    if (!c.is_string(1)) return c.script_error_stop("LuaScriptWrapper::Get_Variable -- invalid type for parameter 1. Expected string.");
    LuaVm* vm = target_vm(c);
    LuaVm::Impl* ti = vm ? impl_of(*vm) : nullptr;
    if (!ti) return push_nil(c);
    lua_State* T = vm->state();
    const int top = lua_gettop(T);
    lua_pushlstring(T, c.string(1).data(), c.string(1).size());
    lua_rawget(T, LUA_GLOBALSINDEX);
    copy_value(T, *ti, -1, c.L, *c.vm, 0);
    lua_settop(T, top);
    return 1;
}
int m_script_set_variable(Call& c) {
    if (c.nargs != 2) return c.script_error_stop("LuaScriptWrapper::Set_Variable -- invalid number of parameters. Expected 2, got %d.", c.nargs);
    if (!c.is_string(1)) return c.script_error_stop("LuaScriptWrapper::Set_Variable -- invalid type for parameter 1. Expected string.");
    LuaVm* vm = target_vm(c);
    if (!vm) return 0;
    lua_State* T = vm->state();
    LuaVm::Impl* ti = impl_of(*vm);
    if (!ti) return 0;
    const int top = lua_gettop(T);
    lua_pushlstring(T, c.string(1).data(), c.string(1).size());
    copy_value(c.L, *c.vm, c.idx(2), T, *ti, 0);
    lua_rawset(T, LUA_GLOBALSINDEX);
    lua_settop(T, top);
    return 0;
}
// Call_Function(name, args...) -> the function's results (copied back); nothing when it is missing or fails (the
// error is logged in the calling VM).
int m_script_call_function(Call& c) {
    if (c.nargs < 1) return c.script_error_stop("LuaScriptWrapper::Call_Function -- invalid number of parameters. Expected at least 1, got %d.", c.nargs);
    if (!c.is_string(1)) return c.script_error_stop("LuaScriptWrapper::Call_Function -- invalid type for parameter 1. Expected string.");
    LuaVm* vm = target_vm(c);
    LuaVm::Impl* ti = vm ? impl_of(*vm) : nullptr;
    if (!ti) return 0;
    lua_State* T = vm->state();
    const int top = lua_gettop(T);
    lua_pushlstring(T, c.string(1).data(), c.string(1).size());
    lua_rawget(T, LUA_GLOBALSINDEX);
    if (lua_type(T, -1) != LUA_TFUNCTION) {
        lua_settop(T, top);
        return c.script_error_stop("LuaScriptWrapper::Call_Function -- %s is not a function", std::string(c.string(1)).c_str());
    }
    for (int i = 2; i <= c.nargs; ++i) copy_value(c.L, *c.vm, c.idx(i), T, *ti, 0);
    if (vm->protected_call(T, c.nargs - 1, LUA_MULTRET) != 0) {  // runaway guard
        const std::string msg = lua_tostring(T, -1) ? lua_tostring(T, -1) : "error";
        lua_settop(T, top);
        return c.script_error_stop("LuaScriptWrapper::Call_Function -- %s", msg.c_str());
    }
    const int nres = lua_gettop(T) - top;
    for (int i = 1; i <= nres; ++i) copy_value(T, *ti, top + i, c.L, *c.vm, 0);
    lua_settop(T, top);
    return nres;
}

constexpr BindingKind G = BindingKind::Global;
constexpr BindingKind M = BindingKind::Method;
constexpr const char* GO = "GameObjectWrapper";
constexpr const char* TF = "TaskForceClass";

constexpr detail::ImplEntry kImpl[] = {
    // globals
    {G, "", "Are_On_Opposite_Sides_Of_Shield", g_are_on_opposite_sides_of_shield},
    {G, "", "Budget", g_noop},
    {G, "", "DiscreteDistribution", g_noop},
    {G, "", "Find_Best_Local_Threat_Center", g_find_best_local_threat_center},
    {G, "", "Find_Nearest_Space_Field", g_find_nearest_space_field},
    {G, "", "Force_Weather", g_force_weather},
    {G, "", "GlobalValue", g_noop},
    {G, "", "Is_Point_In_Asteroid_Field", g_is_point_in_asteroid_field},
    {G, "", "Is_Point_In_Ion_Storm", g_is_point_in_ion_storm},
    {G, "", "Is_Point_In_Nebula", g_is_point_in_nebula},
    {G, "", "SFXManager", g_sfx_manager},
    {G, "", "WeightedTypeList", g_noop},
    {G, "", "_ProduceObject", g_produce_object},
    {M, "GlobalValueClass", "Get", m_gv_get},
    {M, "GlobalValueClass", "Set", m_gv_set},
    // GameObjectWrapper
    {M, GO, "Build", m_build},
    {M, GO, "Can_Garrison_Fire", m_can_garrison_fire},
    {M, GO, "Divert", m_divert},
    {M, GO, "Is_On_Diversion", m_is_on_diversion},
    {M, GO, "Enable_Behavior", m_enable_behavior},
    {M, GO, "Enable_Dynamic_LOD", m_enable_dynamic_lod},
    {M, GO, "Explore_Area", m_explore_area},
    {M, GO, "Force_Test_Space_Conflict", m_force_test_space_conflict},
    {M, GO, "Get_AI_Power_Vs_Unit", m_get_ai_power_vs_unit},
    {M, GO, "Get_Affiliated_Indigenous_Type", m_get_affiliated_indigenous_type},
    {M, GO, "Get_All_Projectile_Types", m_get_all_projectile_types},
    {M, GO, "Get_Current_Projectile_Type", m_get_current_projectile_type},
    {M, GO, "Get_Build_Pad_Contents", m_get_build_pad_contents},
    {M, GO, "Lock_Build_Pad_Contents", m_lock_build_pad_contents},
    {M, GO, "Get_Energy", m_get_energy},
    {M, GO, "Get_Final_Blow_Player", m_get_final_blow_player},
    {M, GO, "Get_Rate_Of_Damage_Taken", m_get_rate_of_damage_taken},
    {M, GO, "Get_Time_Till_Dead", m_get_time_till_dead},
    {M, GO, "Is_In_Asteroid_Field", m_is_in_asteroid_field},
    {M, GO, "Is_In_Ion_Storm", m_is_in_ion_storm},
    {M, GO, "Is_In_Nebula", m_is_in_nebula},
    {M, GO, "Release", m_release},
    {M, GO, "Set_Prefer_Ground_Over_Space", m_set_prefer_ground_over_space},
    {M, GO, "Set_Targeting_Stickiness_Time_Threshold", m_set_targeting_stickiness},
    // GameObjectTypeWrapper / PlayerWrapper
    {M, "GameObjectTypeWrapper", "Get_Bribe_Cost", m_type_get_bribe_cost},
    {M, "GameObjectTypeWrapper", "Is_Obsolete", m_type_is_obsolete},
    {M, "PlayerWrapper", "Get_GameSpy_Stats_Player_ID", m_get_gamespy_stats_player_id},
    {M, "PlayerWrapper", "Give_Random_Sliceable_Tech", m_give_random_sliceable_tech},
    {M, "PlayerWrapper", "Retreat", m_retreat},
    // task forces
    {M, TF, "Add_Force", m_tf_add_force},
    {M, TF, "Add_Opportunity_Fire_Event_Subscription", m_tf_add_subscription},
    {M, TF, "Remove_Opportunity_Fire_Event_Subscription", m_tf_remove_subscription},
    {M, TF, "Clear_Opportunity_Fire_Event_Subscriptions", m_tf_clear_subscriptions},
    {M, TF, "Can_Garrison", m_tf_can_garrison},
    {M, TF, "Garrison", m_tf_garrison},
    {M, TF, "Leave_Garrison", m_tf_leave_garrison},
    {M, TF, "Get_AI_Power_Vs_Unit", m_tf_get_ai_power_vs_unit},
    {M, TF, "Get_Type_Of_Unit", m_tf_get_type_of_unit},
    {M, TF, "Set_All_Abilities_Autofire", m_tf_set_all_abilities_autofire},
    {M, TF, "Set_Single_Ability_Autofire", m_tf_set_single_ability_autofire},
    {M, TF, "Set_Targeting_Stickiness_Time_Threshold", m_tf_set_targeting_stickiness},
    {M, "LandTaskForceClass", "Find_Closest_Enemy", m_tf_find_closest_enemy},
    {M, "SpaceTaskForceClass", "Find_Closest_Enemy", m_tf_find_closest_enemy},
    {M, "LandTaskForceClass", "Bombing_Run", m_tf_bombing_run},
    {M, "LandTaskForceClass", "Fire_Orbital_Bombardment", m_tf_fire_orbital_bombardment},
    {M, "GalacticTaskForceClass", "Refit_To_Definition", m_tf_refit_to_definition},
    {M, "FindTargetClass", "Best_Of", m_best_of},
    // LuaScriptWrapper
    {M, "LuaScriptWrapper", "Call_Function", m_script_call_function},
    {M, "LuaScriptWrapper", "Get_Variable", m_script_get_variable},
    {M, "LuaScriptWrapper", "Set_Variable", m_script_set_variable},
    {M, "LuaScriptWrapper", "Is_Valid", m_script_is_valid},
};

// The VM's Impl from the shared metatable's __index closure (upvalue 1 = &Impl, bindings.cpp; bind_ai.cpp's rule).
LuaVm::Impl* impl_of(LuaVm& vm) {
    lua_State* L = vm.state();
    lua_pushstring(L, "alamo.meta");
    lua_rawget(L, LUA_REGISTRYINDEX);
    LuaVm::Impl* impl = nullptr;
    if (lua_type(L, -1) == LUA_TTABLE) {
        lua_pushstring(L, "__index");
        lua_rawget(L, -2);
        if (lua_type(L, -1) == LUA_TFUNCTION && lua_getupvalue(L, -1, 1)) {
            if (lua_type(L, -1) == LUA_TLIGHTUSERDATA) impl = static_cast<LuaVm::Impl*>(lua_touserdata(L, -1));
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
    return impl;
}

}  // namespace remaining_bindings

std::span<const detail::ImplEntry> detail::impl_script_remaining() { return kImpl; }

bool detail::call_object_method(Call& c, ObjectHandle unit, const char* name, int first, int nargs) {
    const uint32_t slot = detail::find_method(detail::cls_game_object(), name);
    if (slot == detail::kNoBinding) return false;
    const detail::MethodSlot& s = detail::method_slots()[slot];
    if (!s.fn) return false;
    const int top = lua_gettop(c.L);
    detail::push_object(c.L, *c.vm, unit);
    const auto* ud = static_cast<const Ud*>(lua_touserdata(c.L, -1));
    bool result = false;
    if (ud && detail::object_alive(*c.vm, *ud)) {
        Call sub{c.L, c.vm, ud, first, nargs};
        const int n = s.fn(sub);
        if (n > 0) result = lua_toboolean(c.L, top + 2) != 0;
    }
    lua_settop(c.L, top);
    return result;
}

// ================================================================ host-side API

uint32_t parse_space_field_mask(std::string_view text) {
    uint32_t mask = 0;
    size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && (text[i] == '|' || text[i] == ' ' || text[i] == ',' || text[i] == '\t')) ++i;
        size_t j = i;
        while (j < text.size() && text[j] != '|' && text[j] != ' ' && text[j] != ',' && text[j] != '\t') ++j;
        const std::string_view w = text.substr(i, j - i);
        if (ascii_iequals(w, "Asteroid") || ascii_iequals(w, "Asteroid_Field") || ascii_iequals(w, "Asteroids")) mask |= kFieldAsteroid;
        else if (ascii_iequals(w, "Ion_Storm") || ascii_iequals(w, "IonStorm")) mask |= kFieldIonStorm;
        else if (ascii_iequals(w, "Nebula") || ascii_iequals(w, "Nebulae")) mask |= kFieldNebula;
        i = j;
    }
    return mask;
}

AiGlobalValue GlobalValueStore::get(std::string_view name) const {
    const auto it = values_.find(name);
    return it == values_.end() ? AiGlobalValue{} : it->second;
}
const AiGlobalValue* GlobalValueStore::get_ptr(std::string_view name) const {
    const auto it = values_.find(name);
    return it == values_.end() ? nullptr : &it->second;
}
void GlobalValueStore::set(std::string_view name, const AiGlobalValue& v) {
    if (v.kind == AiGlobalValue::Nil) {
        if (const auto it = values_.find(name); it != values_.end()) values_.erase(it);
        return;
    }
    if (const auto it = values_.find(name); it != values_.end()) it->second = v;
    else values_.emplace(std::string(name), v);
}
void GlobalValueStore::set(std::string_view name, AiGlobalValue&& v) {
    if (v.kind == AiGlobalValue::Nil) {
        if (const auto it = values_.find(name); it != values_.end()) values_.erase(it);
        return;
    }
    if (const auto it = values_.find(name); it != values_.end()) it->second = std::move(v);
    else values_.emplace(std::string(name), std::move(v));
}
void hash_global_value(StateHasher& h, const AiGlobalValue& v) {
    h.u8(static_cast<uint8_t>(v.kind));
    h.f64(v.number);
    h.str(v.text);
    if (v.kind != AiGlobalValue::Table) return;
    h.u32(static_cast<uint32_t>(v.keys.size()));
    for (size_t i = 0; i < v.keys.size() && i < v.values.size(); ++i) {
        hash_global_value(h, v.keys[i]);
        hash_global_value(h, v.values[i]);
    }
}
void GlobalValueStore::hash(StateHasher& h) const {
    std::vector<const std::pair<const std::string, AiGlobalValue>*> ordered;
    ordered.reserve(values_.size());
    for (const auto& kv : values_) ordered.push_back(&kv);
    std::sort(ordered.begin(), ordered.end(), [](const auto* a, const auto* b) { return a->first < b->first; });
    h.u32(static_cast<uint32_t>(ordered.size()));
    for (const auto* kv : ordered) {
        h.str(kv->first);
        hash_global_value(h, kv->second);
    }
}

namespace {
void write_str(ByteWriter& w, std::string_view s) {
    w.u32(static_cast<uint32_t>(s.size()));
    for (const char ch : s) w.u8(static_cast<uint8_t>(ch));
}
bool read_str(ByteReader& r, std::string& s) {
    const uint32_t n = r.u32();
    if (!r.ok() || n > (1u << 24)) return false;
    s.clear();
    for (uint32_t i = 0; i < n && r.ok(); ++i) s.push_back(static_cast<char>(r.u8()));
    return r.ok();
}
void write_value(ByteWriter& w, const AiGlobalValue& v) {
    w.u8(static_cast<uint8_t>(v.kind));
    w.f64(v.number);
    write_str(w, v.text);
    if (v.kind != AiGlobalValue::Table) return;
    w.u32(static_cast<uint32_t>(v.keys.size()));
    for (size_t i = 0; i < v.keys.size() && i < v.values.size(); ++i) {
        write_value(w, v.keys[i]);
        write_value(w, v.values[i]);
    }
}
bool read_value(ByteReader& r, AiGlobalValue& v, int depth) {
    const uint8_t k = r.u8();
    if (!r.ok() || k > AiGlobalValue::Table || depth > 16) return false;
    v = AiGlobalValue{};
    v.kind = static_cast<AiGlobalValue::Kind>(k);
    v.number = r.f64();
    if (!read_str(r, v.text)) return false;
    if (v.kind != AiGlobalValue::Table) return true;
    const uint32_t n = r.u32();
    if (!r.ok() || n > (1u << 20)) return false;
    for (uint32_t i = 0; i < n; ++i) {
        AiGlobalValue key, val;
        if (!read_value(r, key, depth + 1) || !read_value(r, val, depth + 1)) return false;
        v.keys.push_back(std::move(key));
        v.values.push_back(std::move(val));
    }
    return true;
}
}  // namespace

// Save format: u32 version (1), u32 count, then per entry (name order) the name and the value.
void GlobalValueStore::write(ByteWriter& w) const {
    std::vector<const std::pair<const std::string, AiGlobalValue>*> ordered;
    ordered.reserve(values_.size());
    for (const auto& kv : values_) ordered.push_back(&kv);
    std::sort(ordered.begin(), ordered.end(), [](const auto* a, const auto* b) { return a->first < b->first; });
    w.u32(1);
    w.u32(static_cast<uint32_t>(ordered.size()));
    for (const auto* kv : ordered) {
        write_str(w, kv->first);
        write_value(w, kv->second);
    }
}
bool GlobalValueStore::read(ByteReader& r) {
    std::unordered_map<std::string, AiGlobalValue, NameHash, NameEqual> in;
    if (r.u32() != 1 || !r.ok()) return false;
    const uint32_t n = r.u32();
    if (!r.ok()) return false;
    for (uint32_t i = 0; i < n; ++i) {
        std::string name;
        AiGlobalValue v;
        if (!read_str(r, name) || !read_value(r, v, 0)) return false;
        in[std::move(name)] = std::move(v);
    }
    values_ = std::move(in);
    return true;
}

GlobalValueStore& process_global_values() {
    static GlobalValueStore store;  // one per process (§1.5), owner: the sim thread
    return store;
}

void attach_global_values(LuaVm& vm, GlobalValueStore* s) {
    detail::set_registry_ptr(vm.state(), kGlobalValueStoreKey, s);
    if (LuaVm::Impl* impl = vm.raw_impl()) impl->attached.global_values = s;
}

void attach_script_wrapper_host(LuaVm& vm, ScriptWrapperHost* host) {
    detail::set_registry_ptr(vm.state(), kScriptWrapperHostKey, host);
    if (LuaVm::Impl* impl = vm.raw_impl()) impl->attached.script_host = host;
}

void set_script_wrapper_global(LuaVm& vm, std::string_view name, int32_t id) {
    lua_State* L = vm.state();
    lua_pushlstring(L, name.data(), name.size());
    push_script_wrapper(L, id);
    lua_rawset(L, LUA_GLOBALSINDEX);
}

}  // namespace alamo::lua
