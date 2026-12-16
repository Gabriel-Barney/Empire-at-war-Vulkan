#include "bind_objects_internal.hpp"

namespace alamo::lua::object_bindings {

// ---------------------------------------------------------------- globals

// Find_Hint(type or type name[, hint]) (LuaFindMarkerCommandClass 0x6a2ab0, legacy docs/re/Q6_T30_FIND_HINT_ORDER.md §2 [H]): walks the
// mode's hint list, newest first, and returns the first object of that type whose hint matches (case-insensitive); nil
// if none. Only objects with the HINT behaviour are in that list (from the type, a map record's 0x4B7 list, company
// expansion or Create_Cinematic_Transport), so an object of the type without HINT is never found. No second
// argument, a second argument that is not a string (nil included) or an empty string: the first object of the type in
// the list, with no hint compare. Only a call without arguments is a count error; arguments past 2 are ignored.
int g_find_hint(Call& c) {
    if (c.nargs < 1) return c.script_error_stop("LuaFindMarkerCommandClass -- Invalid number of parameters.");
    const TypeArg t = type_arg(c, 1);
    if (!t.given) return c.script_error_stop("LuaFindMarkerCommandClass -- Expected type or name for parameter 1");
    // q6 t11 (legacy docs/re/LUA_API.md "Lookups"): a type name the data does not have is a script error.
    if (t.index == objects::kNone && types(c))
        return c.script_error_stop("LuaFindMarkerCommandClass -- Unable to resolve type name %s", std::string(t.name).c_str());
    const std::string_view hint = c.nargs >= 2 && c.is_string(2) ? c.string(2) : std::string_view();
    const objects::ObjectStore* st = store(c);
    const ObjectBridge* b = bridge(c);
    if (!st || !b) return push_nil(c);
    const std::span<const ObjectHandle> all = st->all_objects();
    for (size_t k = all.size(); k-- > 0;) {
        const ObjectHandle h = all[k];
        if ((st->flags(h) & objects::kFlagMapDecoration) != 0) continue;
        if (!st->active(h) || !st->has_behavior(h, objects::beh::Hint) || !type_matches(c, h, t.name)) continue;
        if (!hint.empty()) {
            const std::string_view oh = hint_of(*b, *st, h);
            if (oh.empty() || !ascii_iequals(oh, hint)) continue;
        }
        detail::push_object(c.L, *c.vm, h);
        return 1;
    }
    return push_nil(c);
}

// Find_All_Objects_With_Hint(hint) (0x6a2860): every live object in the hint list (HINT behaviour, as Find_Hint [M])
// with that hint, newest first.
int g_find_all_with_hint(Call& c) {
    if (c.nargs != 1)
        return c.script_error_stop("Find_All_Objects_With_Hint -- invalid number of parameters. Expected 1, got %d.", c.nargs);
    if (!c.is_string(1)) return c.script_error_stop("Find_All_Objects_With_Hint -- invalid type for parameter 1. Expected string.");
    const std::string_view hint = c.string(1);
    const objects::ObjectStore* st = store(c);
    const ObjectBridge* b = bridge(c);
    if (!st || !b) {
        lua_newtable(c.L);
        return 1;
    }
    thread_local std::vector<ObjectHandle> hits;
    hits.clear();
    const std::span<const ObjectHandle> all = st->all_objects();
    for (size_t k = all.size(); k-- > 0;) {
        const ObjectHandle h = all[k];
        if ((st->flags(h) & objects::kFlagMapDecoration) != 0) continue;
        if (!st->active(h) || !st->has_behavior(h, objects::beh::Hint)) continue;
        const std::string_view oh = hint_of(*b, *st, h);
        if (oh.empty() || !ascii_iequals(oh, hint)) continue;
        hits.push_back(h);
    }
    alamo_lua_createtable(c.L, static_cast<int>(hits.size()), 0);
    if (!hits.empty()) {
        detail::push_object_cache_table(c.L, *c.vm);
        const int cache_idx = lua_gettop(c.L);
        const int table_idx = cache_idx - 1;
        for (size_t i = 0; i < hits.size(); ++i) {
            detail::push_object_in_cache(c.L, *c.vm, hits[i], cache_idx);
            lua_rawseti(c.L, table_idx, static_cast<int>(i + 1));
        }
        lua_pop(c.L, 1);
    }
    return 1;
}

namespace {

// Ensures LuaVm::Impl::query_cache matches (st, st->structural_stamp()). Owner changes and empty flushes keep it warm.
LuaVm::Impl::QueryCache& sync_query_cache(LuaVm::Impl& vm, const objects::ObjectStore* st) {
    LuaVm::Impl::QueryCache& q = vm.query_cache;
    const uint64_t stamp = st->structural_stamp();
    if (q.store != st || q.stamp != stamp) {
        q.store = st;
        q.stamp = stamp;
        q.rep_bridge = nullptr;
        q.rep_has_hook = false;
        q.own_seen = false;
        q.own_built = false;
        q.rep_built = false;
        q.planets_built = false;
        q.first_own_type.clear();
        q.by_rep_type.clear();
        q.planets.clear();
    }
    return q;
}

}  // namespace

// Find_All_Objects_Of_Type(filter, [filter, ...]) (0x540b20). Arguments in any order: a PlayerWrapper
// sets the owner filter (a later one replaces it), a GameObjectTypeWrapper the type filter (a second type is an
// error), a string goes through parse_filter_string, anything else is an error. Errors ("unknown filter parameter %d"
// with the 1-based index, no argument, no filter at all) return nothing. Result: a table (1..n) of every object of the
// current mode's primary store, newest-added first, whose representative type passes the set filters (AND) and whose
// owner is the player when one is given. No alive-state, death-clone, hidden, parent, selectable or neutral tests:
// objects in the dying / death-clone state are returned like any other [H].
// [port] Objects already killed (ObjectStore::destroy, kFlagDead) but not yet flushed are skipped; the original wraps
// them as its shared dead wrapper in their slot (legacy docs/re/LUA_API.md [M] on how that reaches Lua).
// in the galactic store a company object also stands for its Company_Units members (the original's cargo
// objects; vm_internal.hpp member views): each entry that passes the filters gives a member view right after the
// company's place in the walk [port order], with the company's owner and the entry type as its representative type.
int g_find_all_objects_of_type(Call& c) {
    ALAMO_PROFILE_SCOPE("lua.find_all");
    if (c.nargs < 1) return c.script_error_stop("FindAllObjectsOfType -- Expected a filter parameter.");
    const objects::GameObjectTypes* ty = types(c);
    ObjectFilter f;
    for (int i = 1; i <= c.nargs; ++i) {
        if (const Ud* p = player_arg(c, i)) {
            if (p->id < 0) continue;  // a null player wrapper sets nothing [port: the port has none]
            f.have_owner = true;
            f.owner = p->id;
        } else if (const Ud* t = c.userdata(i, detail::cls_type())) {
            if (!ty || t->value >= ty->raw().type_count()) continue;  // a null type wrapper sets nothing
            if (f.have_type) return c.script_error_stop("FindAllObjectsOfType -- unknown filter parameter %d.", i);
            f.have_type = true;
            f.type = static_cast<TypeIndex>(t->value);
        } else if (!c.is_string(i) || !parse_filter_string(c, c.string(i), f)) {
            return c.script_error_stop("FindAllObjectsOfType -- unknown filter parameter %d.", i);
        }
    }
    if (!f.any()) return c.script_error_stop("FindAllObjectsOfType -- Invalid parameters.  You must pass a filter.");
    const objects::ObjectStore* st = store(c);
    if (!st || !ty) {
        lua_newtable(c.L);
        return 1;
    }
    const ObjectBridge* b = bridge(c);
    const bool members = st->mode() == objects::ModeKind::Galactic;
    thread_local std::vector<LuaVm::Impl::QueryEntry> hits;
    hits.clear();
    if (f.have_type) {
        // Fast path: stamp-validated newest-first index by representative type (O(matches) instead of O(all objects)).
        if (type_filters_pass(*ty, f, f.type)) {
            LuaVm::Impl::QueryCache& q = sync_query_cache(*c.vm, st);
            const bool has_rep_hook = b && static_cast<bool>(b->representative_type);
            if (!q.rep_built || q.rep_bridge != b || q.rep_has_hook != has_rep_hook) {
                q.rep_built = true;
                q.rep_bridge = b;
                q.rep_has_hook = has_rep_hook;
                q.by_rep_type.clear();
                const std::span<const ObjectHandle> all = st->all_objects();
                for (size_t k = all.size(); k-- > 0;) {
                    const ObjectHandle h = all[k];
                    if ((st->flags(h) & objects::kFlagMapDecoration) != 0 || !st->alive(h)) continue;
                    const TypeIndex rep = representative_type(c, b, h);
                    if (rep != objects::kNone) q.by_rep_type[rep].push_back({h, objects::kNone});
                    if (!members) continue;
                    const std::span<const TypeIndex> refs = ty->company_unit_refs(st->type(h));
                    for (uint32_t i = 0; i < refs.size(); ++i)
                        if (refs[i] != objects::kNone) q.by_rep_type[refs[i]].push_back({h, i});
                }
            }
            if (const auto it = q.by_rep_type.find(f.type); it != q.by_rep_type.end()) {
                for (const auto& e : it->second) {
                    if (f.have_owner && st->owner(e.h) != f.owner) continue;
                    hits.push_back(e);
                }
            }
        }
    } else {
        // The newest-first walk (script_objects_newest_first) without its copy: pushing wrappers does not change the store.
        const std::span<const ObjectHandle> all = st->all_objects();
        for (size_t k = all.size(); k-- > 0;) {
            const ObjectHandle h = all[k];
            if ((st->flags(h) & objects::kFlagMapDecoration) != 0 || !st->alive(h)) continue;  // [port] killed, not yet flushed
            if (f.have_owner && st->owner(h) != f.owner) continue;
            if (type_filters_pass(*ty, f, representative_type(c, b, h))) hits.push_back({h, objects::kNone});
            if (!members) continue;
            const std::span<const TypeIndex> refs = ty->company_unit_refs(st->type(h));
            for (uint32_t i = 0; i < refs.size(); ++i) {
                if (refs[i] == objects::kNone || !type_filters_pass(*ty, f, refs[i])) continue;
                hits.push_back({h, i});
            }
        }
    }
    alamo_lua_createtable(c.L, static_cast<int>(hits.size()), 0);
    if (!hits.empty()) {
        detail::push_object_cache_table(c.L, *c.vm);
        const int cache_idx = lua_gettop(c.L);
        const int table_idx = cache_idx - 1;
        for (size_t i = 0; i < hits.size(); ++i) {
            const auto& e = hits[i];
            if (e.member == objects::kNone) detail::push_object_in_cache(c.L, *c.vm, e.h, cache_idx);
            else detail::push_member_view_in_cache(c.L, *c.vm, e.h, e.member, cache_idx);
            lua_rawseti(c.L, table_idx, static_cast<int>(i + 1));
        }
        lua_pop(c.L, 1);
    }
    return 1;
}

// Find_First_Object(type name) / FindPlanet(name) (one class, FindPlanetClass 0x6970a0): the name is a
// type name only (case-insensitive, first definition; no category / property names); an unknown name returns nothing
// without an error. The first object in the newest-first walk of the current mode's primary store whose OWN type is
// that type (not the representative type); no alive / death-clone / parent tests [H]. Extra arguments are ignored.
// FindPlanet is the same function: no planet test [H].
// [port] Killed objects pending the flush are skipped (Find_All_Objects_Of_Type above).
// in the galactic store a company object also stands for its Company_Units members (vm_internal.hpp member
// views): a member type name finds the company's first matching entry.
int find_first(Call& c) {
    if (c.nargs < 1) return c.script_error_stop("FindPlanet -- No planet name set");
    if (!c.is_string(1)) return c.script_error_stop("FindPlanet -- Parameter 1 is not a valid string");
    const objects::ObjectStore* st = store(c);
    const objects::GameObjectTypes* ty = types(c);
    if (!st || !ty) return push_nil(c);
    const TypeIndex t = ty->raw().find(c.string(1));
    if (t == objects::kNone) return push_nil(c);
    LuaVm::Impl::QueryCache& q = sync_query_cache(*c.vm, st);
    if (!q.own_built) {
        const bool members = st->mode() == objects::ModeKind::Galactic;
        const std::span<const ObjectHandle> all = st->all_objects();  // newest first, as Find_All_Objects_Of_Type
        if (!q.own_seen) {
            // Defer building the full hash map until a 2nd lookup at the same structural_stamp (avoids O(N) map rebuild
            // thrashing inside Spawn_Unit / Destroy_Object + single FindPlanet loops).
            q.own_seen = true;
            for (size_t k = all.size(); k-- > 0;) {
                const ObjectHandle h = all[k];
                if ((st->flags(h) & objects::kFlagMapDecoration) != 0 || !st->alive(h)) continue;
                if (st->type(h) == t) {
                    detail::push_object(c.L, *c.vm, h);
                    return 1;
                }
                if (!members) continue;
                const std::span<const TypeIndex> refs = ty->company_unit_refs(st->type(h));
                for (uint32_t i = 0; i < refs.size(); ++i)
                    if (refs[i] == t) {
                        detail::push_member_view(c.L, *c.vm, h, i);
                        return 1;
                    }
            }
            return push_nil(c);
        }
        q.own_built = true;
        for (size_t k = all.size(); k-- > 0;) {
            const ObjectHandle h = all[k];
            if ((st->flags(h) & objects::kFlagMapDecoration) != 0 || !st->alive(h)) continue;
            q.first_own_type.try_emplace(st->type(h), LuaVm::Impl::QueryEntry{h, objects::kNone});
            if (!members) continue;
            const std::span<const TypeIndex> refs = ty->company_unit_refs(st->type(h));
            for (uint32_t i = 0; i < refs.size(); ++i)
                if (refs[i] != objects::kNone) q.first_own_type.try_emplace(refs[i], LuaVm::Impl::QueryEntry{h, i});
        }
    }
    const auto it = q.first_own_type.find(t);
    if (it == q.first_own_type.end()) return push_nil(c);
    if (it->second.member == objects::kNone) detail::push_object(c.L, *c.vm, it->second.h);
    else detail::push_member_view(c.L, *c.vm, it->second.h, it->second.member);
    return 1;
}
int g_find_first_object(Call& c) { return find_first(c); }
int g_find_planet(Call& c) { return find_first(c); }

// FindPlanet.Get_All_Planets(): every live object with a PLANET behaviour, newest first [inferred order].
int m_get_all_planets(Call& c) {
    const objects::ObjectStore* st = store(c);
    if (!st) {
        lua_newtable(c.L);
        return 1;
    }
    LuaVm::Impl::QueryCache& q = sync_query_cache(*c.vm, st);
    if (!q.planets_built) {
        q.planets_built = true;
        const std::span<const ObjectHandle> all = st->all_objects();
        for (size_t k = all.size(); k-- > 0;) {
            const ObjectHandle h = all[k];
            if ((st->flags(h) & objects::kFlagMapDecoration) != 0) continue;
            if (!st->active(h) || !st->has_behavior(h, objects::beh::Planet)) continue;
            q.planets.push_back(h);
        }
    }
    alamo_lua_createtable(c.L, static_cast<int>(q.planets.size()), 0);
    if (!q.planets.empty()) {
        detail::push_object_cache_table(c.L, *c.vm);
        const int cache_idx = lua_gettop(c.L);
        const int table_idx = cache_idx - 1;
        for (size_t i = 0; i < q.planets.size(); ++i) {
            detail::push_object_in_cache(c.L, *c.vm, q.planets[i], cache_idx);
            lua_rawseti(c.L, table_idx, static_cast<int>(i + 1));
        }
        lua_pop(c.L, 1);
    }
    return 1;
}

// Find_Nearest(source, [filter_string], [player, friendly_bool]) (0x69e7c0).
//   * 1..4 arguments; tactical modes only; source = a live game object, an AI target or a task force (OI lua: the
//     target's object / the task force's first live unit, excluded from the candidates [port for a task force]).
//   * Argument 2 is the filter only when it is a string (parse_filter_string; unknown -> error, nothing returned);
//     the player (PlayerWrapper) and the bool are read only when BOTH slots exist, so (obj, "Infantry", player) and
//     (obj, player) ignore the player. Wrong types in those slots: no player / default bool, no error ([M]).
//   * Candidates [H]: the objects of each player in player order (owner id ascending), skipping players whose faction
//     Is_Neutral and, with a player P, keeping only players whose "allied or self" relation to P equals the bool; per
//     player the UNIT_AI objects (the perception grid list) newest first. Each must not be dying (+0x3A0 bit 0x40;
//     ObjectStore::active(), which also drops killed objects, no longer in the grid [port]), not be the source, have
//     the representative type if a type was given, a properties-mask hit if one was given, and a CategoryMask hit
//     against the category filter, which DEFAULTS TO ALL ONES (a representative type with CategoryMask 0 is never
//     found); with a player, not fogged for P (FOW_Object_Hidden, force = 1).
//   * Smallest squared 3-D distance, strict <: ties keep the lowest player, then the newest object.
// [port] Ownerless objects (owner -1) are in no player's list and never found; the player list is the owner ids; the
// "allied or self" relation is !ObjectBridge::is_enemy (self always); without a player world no player is neutral.
int g_find_nearest(Call& c) {
    ALAMO_PROFILE_SCOPE("lua.find_nearest");
    if (c.nargs < 1 || c.nargs > 4)
        return c.script_error_stop("Find_Nearest - invalid number of parameters. Expected between 1 and 4, got %d.", c.nargs);
    objects::ObjectStore* st = store(c);
    if (!st || st->mode() == objects::ModeKind::Galactic)
        return c.script_error_stop("Find_Nearest - this function may only be used in tactical modes.");
    const Ud* src = c.userdata(1, detail::cls_game_object());
    // OI lua (A1 ask 2): an AI target -> its game object, a task force -> its first live unit; none -> nil (the rule
    // of the former Find_Nearest shim in the AI VMs).
    ObjectHandle ai_src{};
    if (!src && detail::ai_wrapper_object(c, 1, ai_src) && !ai_src) return push_nil(c);
    if (!src && !ai_src)
        return c.script_error_stop("Find_Nearest - invalid type for parameter 1; expected game object, ai target or taskforce.");
    if (src && !detail::object_alive(*c.vm, *src))
        return c.script_error_stop("Find_Nearest - parameter 1 is already dead; cannot extract a position from it.");
    ObjectFilter f;
    int player_index = 2;
    if (c.is_string(2)) {
        if (!parse_filter_string(c, c.string(2), f))
            return c.script_error_stop("Find_Nearest - unknown game object type, properties mask or catefory %s.",
                                std::string(c.string(2)).c_str());
        player_index = 3;
    }
    // the player slot converts like Find_All_Objects_Of_Type's player arguments (LUA_API "No filter at
    // all"): anything but a PlayerWrapper is a null player = no player filter (and no fog test); a bool slot that is
    // not a bool keeps the default true. The original has no error string for these slots (LUA_API error table,
    // 0x69e7c0) [M]. Seen in a mod free store: Find_Nearest(object, Get_Guard_Targets(object), owner, true) where
    // the category helper returns nil for some units.
    bool have_player = false, friendly = true;
    int32_t player = -1;
    if (player_index + 1 <= c.nargs) {
        if (const Ud* p = player_arg(c, player_index)) {
            have_player = true;
            player = p->id;
        }
        if (is_bool(c, player_index + 1)) friendly = to_bool(c, player_index + 1);
    }
    const objects::GameObjectTypes* ty = types(c);
    if (!ty) return push_nil(c);
    const ObjectBridge* b = bridge(c);
#if ALAMO_LUA_PLAYERS
    const LuaPlayerWorld* world = c.vm->owner ? player_world(*c.vm->owner) : nullptr;
#endif
    static const objects::BehaviorTypeId unit_ai = objects::behavior_type_id("UNIT_AI");
    // skai t12 / b0422 [M, traces: SKAI_T06_LAND_RUNS s7, B0418_UTAPAU_AI_RUNS s8]: the structures pre-built at the skirmish
    // start are not in the perception grid owner list this walks (retail's BurnUnitsLand finds no "InBase" object while the
    // enemy Command Center stands and attacks a unit instead; against the Underworld it killed the merc teams, not the
    // palace). Why (SKAI_T15_TARGET_CHOICE Q5 [H]): they registered in the grid the skirmish start deleted
    // (objects::kFlagNoAiOwnerList); structures built later are in the list.
    const uint64_t cat = f.have_cat ? f.cat : ~uint64_t{0};
    const ObjectHandle self = src ? detail::object_handle(*src) : ai_src;
    const Vec3 from = st->position(self);
    const auto owner_passes = [&](int32_t q) {
#if ALAMO_LUA_PLAYERS
        if (world && world->is_neutral(q)) return false;
#endif
        return !(have_player && (q == player || !is_enemy(c, player, q)) != friendly);
    };
    constexpr size_t kOwnerMemo = 64;
    std::array<uint8_t, kOwnerMemo> owner_ok{};  // 0 unknown, 1 passes, 2 fails
    ObjectHandle best{};
    int32_t best_owner = 0;
    double best_d = 0.0;
    // script_objects_newest_first's objects that pass the tests no argument changes (not a map decoration, active,
    // owned, in the AI owner list, UNIT_AI), newest first: kept per VM while the store's stamp holds (those facts are
    // then unchanged), so a call walks only them, in the same order, through the remaining tests.
    LuaVm::Impl& vmi = *c.vm;
    if (vmi.nearest_store != st || vmi.nearest_stamp != st->stamp()) {
        vmi.nearest_list.clear();
        const std::span<const ObjectHandle> all = st->all_objects();
        for (size_t ai = all.size(); ai-- > 0;) {
            const ObjectHandle h = all[ai];
            if ((st->flags(h) & (objects::kFlagMapDecoration | objects::kFlagNoAiOwnerList)) != 0) continue;
            if (!st->active(h) || st->owner(h) < 0 || !st->has_behavior(h, unit_ai)) continue;
            vmi.nearest_list.push_back(h);
        }
        vmi.nearest_store = st;
        vmi.nearest_stamp = st->stamp();
    }
    for (const ObjectHandle h : vmi.nearest_list) {
        if (h == self) continue;
        const int32_t q = st->owner(h);
        // the distance first: an object that would not replace the best changes nothing, whatever the (pure) tests
        // below say
        const double d = distance_sq(from, st->position(h));
        if (best && !(d < best_d || (d == best_d && q < best_owner))) continue;
        // the owner-only tests (neutral, relation) are pure functions of the owner within this call: each owner's
        // answer once (owners past the table ask every time)
        if (static_cast<size_t>(q) < kOwnerMemo) {
            uint8_t& m = owner_ok[static_cast<size_t>(q)];
            if (m == 0) m = owner_passes(q) ? 1 : 2;
            if (m != 1) continue;
        } else if (!owner_passes(q)) {
            continue;
        }
        const TypeIndex rep = representative_type(c, b, h);
        if (rep >= ty->raw().type_count() || !type_filters_pass(*ty, f, rep)) continue;
        if ((cat & ty->get(rep, objects::tags::CategoryMask)) == 0) continue;
        if (have_player && detail::object_fogged_for(c, player, h, true)) continue;
        best = h;
        best_owner = q;
        best_d = d;
    }
    if (!best) return push_nil(c);
    detail::push_object(c.L, *c.vm, best);
    return 1;
}

// Hide_Object(object, number) (legacy docs/re/MCX8_BINDINGS_OBJECTS.md §Hide_Object) [H]: tactical only (the dispatcher's gate,
// kGateTexts), at least 2 arguments (more ignored); hides when the number is > 0, shows otherwise. A non-number argument 2
// is reported and the object is hidden anyway (the flag defaults to true). [port] A bad argument 1 stops here (retail
// writes through a null object).
int g_hide_object(Call& c) {
    if (c.nargs < 2) return c.script_error_stop("LuaHideObject -- Expected gameobject pointer parameter 1, float parameter 2");
    const Ud* o = c.userdata(1, detail::cls_game_object());
    if (!o || !detail::object_alive(*c.vm, *o)) return c.script_error_stop("LuaHideObject -- Invalid parameter 1, expected a game object");
    bool hide = true;
    if (c.is_number(2)) hide = c.number(2) > 0.0;
    else c.script_error_stop("LuaHideObject -- Invalid parameter 2, expected a float");
    if (ScriptObjectState* s = edit_state(c, o->id)) s->hidden = hide;
    return 0;
}

int g_create_position(Call& c) {
    if (c.nargs != 3) return c.script_error_stop("LuaCreatePosition -- Expected 3 float parameters");
    if (!c.is_number(1) || !c.is_number(2) || !c.is_number(3))
        return c.script_error_stop("LuaCreatePosition -- Invalid parameter, expected 3 floats");
    push_position(c.L, {static_cast<float>(c.number(1)), static_cast<float>(c.number(2)), static_cast<float>(c.number(3))});
    return 1;
}

// BlockForever(): a BlockingStatus that never finishes.
int g_block_forever(Call& c) {
    Ud u;
    u.cls = cls_blocking();
    u.reserved = kBlockForever;
    detail::push_engine_userdata(c.L, u);
    return 1;
}

}  // namespace alamo::lua::object_bindings
