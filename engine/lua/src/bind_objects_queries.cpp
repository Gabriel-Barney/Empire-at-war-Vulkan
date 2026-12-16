#include "bind_objects_internal.hpp"

namespace alamo::lua::object_bindings {

// ---------------------------------------------------------------- PositionWrapper / BlockingStatus

// Get_XYZ(): x, y, z as three numbers, no arguments read (legacy docs/re/MCX8_BINDINGS_OBJECTS.md §PositionWrapper.Get_XYZ) [H].
int m_position_get_xyz(Call& c) {
    const Vec3 p = position_of(*c.self);
    lua_pushnumber(c.L, static_cast<double>(p.x));
    lua_pushnumber(c.L, static_cast<double>(p.y));
    lua_pushnumber(c.L, static_cast<double>(p.z));
    return 3;
}
int m_true(Call& c) { return push_bool(c, true); }

// Ud::reserved of a BlockingStatus: what it waits on (vm_internal.hpp kinds). 0 (default): an order,
// value = order serial, id = ordered object; kBlockReinforcement: value = ObjectBridge reinforcement
// request id; kBlockForever: never finishes (BlockForever); galactic waits: the players family.

// #1174: a reinforcement block's state, first asking the host (ObjectBridge::reinforcement_done) when it is unfinished.
const ReinforceState* poll_reinforcement(Call& c) {
    ObjectBridge* b = bridge(c);
    if (!b) return nullptr;
    const auto id = static_cast<uint32_t>(c.self->value);
    const ReinforceState* r = b->reinforcement(id);
    if (r && !r->finished && b->reinforcement_done) {
        std::vector<ObjectId> units;
        if (b->reinforcement_done(id, units)) {
            b->finish_reinforcement(id, std::move(units));
            r = b->reinforcement(id);
        }
    }
    return r;
}

int m_block_is_finished(Call& c) {
    const ObjectBridge* b = bridge(c);
    if (c.self->reserved == kBlockForever) return push_bool(c, false);
    if (c.self->reserved == kBlockBombingRun) {  // L1 final: BombingBlockStatus (script_remaining.hpp)
        const ScriptHooks* hk = b ? b->script_hooks : nullptr;
        return push_bool(c, !(hk && hk->bombing_run_finished) || hk->bombing_run_finished(c.self->id));
    }
    if (c.self->reserved == detail::kBlockAbility) {  // S7 t15 A1: AbilityBlockStatus (count 1) of one unit
        const objects::ObjectStore* st = store(c);
        const ObjectHandle h = st ? st->find(c.self->id) : ObjectHandle{};
        // signals 0xb / 0x10: death / removal [M]. #21 (C6011): h is set only with st.
        if (!st || !h || !st->alive(h) || st->dying(h)) return push_bool(c, true);
        return push_bool(c, !b || b->ability_signals(c.self->id) > static_cast<uint32_t>(c.self->value));
    }
    if (c.self->reserved > kBlockForever) return push_bool(c, detail::galactic_block_finished(c));
    if (c.self->reserved == kBlockReinforcement) {
        const ReinforceState* r = poll_reinforcement(c);
        return push_bool(c, !r || r->finished);
    }
    const auto serial = static_cast<uint32_t>(c.self->value);
    if (serial == 0) return push_bool(c, true);
    if (b && b->order_finished) return push_bool(c, b->order_finished(c.self->id, serial));
    return push_bool(c, true);  // PROVISIONAL: orders complete at once (object_bridge.hpp)
}
// Result(): orders give nil; a reinforcement gives the table of its new units once finished (live
// ones, creation order) and nil before.
int m_block_result(Call& c) {
    const ObjectBridge* b = bridge(c);
    if (c.self->reserved == kBlockBombingRun) {  // L1 final: undamaged / total bombers ([port] 1 without a host)
        const ScriptHooks* hk = b ? b->script_hooks : nullptr;
        return push_num(c, (hk && hk->bombing_run_result) ? static_cast<double>(hk->bombing_run_result(c.self->id)) : 1.0);
    }
    if (c.self->reserved != kBlockReinforcement) return push_nil(c);
    const ReinforceState* r = poll_reinforcement(c);
    if (!r || !r->finished) return push_nil(c);
    lua_newtable(c.L);
    const objects::ObjectStore* st = store(c);
    int n = 0;
    for (const ObjectId id : r->units) {
        const ObjectHandle h = st ? st->find(id) : ObjectHandle{};
        if (!st || !h || !st->alive(h)) continue;  // #21 (C6011): h is set only with st
        detail::push_object(c.L, *c.vm, h);
        lua_rawseti(c.L, -2, ++n);
    }
    return 1;
}

// ---------------------------------------------------------------- GameObjectWrapper: queries

int m_get_position(Call& c) {
    push_position(c.L, store(c)->position(self_object(c)));
    return 1;
}

int m_get_distance(Call& c) {
    if (c.nargs != 1)
        return c.script_error_stop("GameObjectWrapper::Get_Distance -- invalid number of parameters. Expceted 1, got %d.", c.nargs);
    Vec3 p{};
    if (position_arg(c, 1, p) != PosArg::Ok)
        return c.script_error_stop("GameObjectWrapper::Get_Distance -- could not extract a position from parameter 1.");
    return push_num(c, distance(store(c)->position(self_object(c)), p));
}

// Get_Name() (legacy docs/re/MCX8_BINDINGS_OBJECTS.md §Get_Name) [H]: the object's ship name (ObjectBridge::ship_name) with its
// first and last character dropped when it is longer than 2; "" without one and for a dead wrapper. Never the type name
// (scripts that want it call Get_Type().Get_Name()).
int m_get_name(Call& c) {
    if (!detail::object_alive(*c.vm, *c.self)) return push_str(c, "");
    const ObjectBridge* b = bridge(c);
    std::string_view name = b && b->ship_name ? b->ship_name(self_object(c)) : std::string_view();
    if (name.size() > 2) name = name.substr(1, name.size() - 2);
    return push_str(c, name);
}

// Get_Hull() / Get_Health() (one function; legacy docs/re/MCX8_BINDINGS_OBJECTS.md §Get_Hull and Get_Health) [H]: tactical only
// (the dispatcher's gate and text), a dead wrapper returns nothing, else Get_Min_Health_Fraction: CombatSystem::script_hull
// (legacy docs/re/ABILITIES_HARDPOINTS.md §1.3) for units of the host's combat system; [port] for other objects store health /
// Tactical_Health (1 when the type has no health), an approximation of 0x396470.
int m_get_hull(Call& c) {
#if ALAMO_LUA_HAVE_ABILITIES
    if (float v = 0.0f; combat_value(c, c.self->id, false, v)) return push_num(c, static_cast<double>(v));
#endif
    const ObjectHandle h = self_object(c);
    const objects::GameObjectTypes* ty = types(c);
    const TypeIndex t = store(c)->type(h);
    const float max = (ty && t < ty->columns().tactical_health.size()) ? ty->columns().tactical_health[t] : 0.0f;
    if (!(max > 0.0f)) return push_num(c, 1.0);
    return push_num(c, static_cast<double>(store(c)->health(h)) / static_cast<double>(max));
}

// Get_Shield() (legacy docs/re/MCX8_BINDINGS_OBJECTS.md §Get_Shield) [H]: tactical only (the dispatcher's gate and text), a dead
// wrapper returns 0 (DeadRule::SilentZero), else the shield fraction: CombatSystem::shield_fraction for combat units
// (current / max clamped to [0, 1], 0 without shields); [port] for other objects the script state, else full (1) when
// the type has shields.
int m_get_shield(Call& c) {
#if ALAMO_LUA_HAVE_ABILITIES
    if (float v = 0.0f; combat_value(c, c.self->id, true, v)) return push_num(c, static_cast<double>(v));
#endif
    const ScriptObjectState& s = state_of(c, c.self->id);
    if (s.shield >= 0.0f) return push_num(c, static_cast<double>(s.shield));
    const objects::GameObjectTypes* ty = types(c);
    const TypeIndex t = store(c)->type(self_object(c));
    const bool shields = ty && t < ty->columns().shield_points.size() && ty->columns().shield_points[t] > 0.0f;
    return push_num(c, shields ? 1.0 : 0.0);
}

// Is_Category(name) (legacy docs/re/MCX8_BINDINGS_OBJECTS.md §Is_Category) [H]: a GameObjectCategoryType name (or '|' list); an
// unrecognized one is a script error (no value); else a hit in the representative type's CategoryMask (a team
// container / transport answers for its company).
int m_is_category(Call& c) {
    if (c.nargs != 1)
        return c.script_error_stop("GameObjectWrapper::Is_Category -- invalid number of parameters. Expected 1, got %d.", c.nargs);
    if (!c.is_string(1)) return c.script_error_stop("GameObjectWrapper::Is_Category -- parameter 1 is not a valid string.");
    const objects::GameObjectTypes* ty = types(c);
    if (!ty) return push_bool(c, false);
    const std::string_view arg = c.string(1);
    const auto m = cached_enum_convert(ty->enums().get(objects::EnumId::GameObjectCategory), arg);
    if (!m) return c.script_error_stop("GameObjectWrapper::Is_Category -- unrecognized category %s.", std::string(arg).c_str());
    const TypeIndex rep = representative_type(c, bridge(c), self_object(c));
    const auto& masks = ty->columns().category_mask;
    const uint64_t mask = rep < masks.size() ? masks[rep] : 0u;
    return push_bool(c, (mask & static_cast<uint64_t>(*m)) != 0);
}

int m_has_property(Call& c) {
    if (c.nargs != 1)
        return c.script_error_stop("GameObjectWrapper::Has_Property -- invalid number of parameters. Expected 1, got %d.", c.nargs);
    if (!c.is_string(1)) return c.script_error_stop("GameObjectWrapper::Has_Property -- invalid type for parameter 1. Expected string.");
    const objects::GameObjectTypes* ty = types(c);
    if (!ty) return push_bool(c, false);
    const auto m = cached_enum_convert(ty->enums().get(objects::EnumId::GameObjectProperties), c.string(1));
    if (!m || *m == 0) return push_bool(c, false);
    const TypeIndex t = store(c)->type(self_object(c));
    const auto& props = ty->columns().property_flags;
    const uint64_t mask = t < props.size() ? props[t] : 0u;
    return push_bool(c, (mask & static_cast<uint64_t>(*m)) != 0);
}

// Get_Game_Scoring_Type() (legacy docs/re/MCX8_BINDINGS_OBJECTS.md §Get_Game_Scoring_Type) [H], first hit: a TEAM container's
// company type (ObjectBridge::team_company_type); a TRANSPORT's carried company type (ObjectStore::carried_type), else
// its parent-mode counterpart's representative type (the parent store's type: the port's galactic representative type);
// else the representative type.
int m_get_game_scoring_type(Call& c) {
    const objects::ObjectStore* st = store(c);
    const ObjectHandle h = self_object(c);
    const ObjectBridge* b = bridge(c);
    TypeIndex t = objects::kNone;
    if (st->has_behavior(h, objects::beh::Team) && b && b->team_company_type) t = b->team_company_type(h);
    if (t == objects::kNone && st->has_behavior(h, objects::beh::Transport)) {
        t = st->carried_type(h);
        const objects::ObjectStore* ps = b ? b->parent_store : nullptr;
        if (t == objects::kNone && ps && st->parent_mode_id(h) != objects::kNoObjectId) {
            const ObjectHandle p = ps->find(st->parent_mode_id(h));
            if (ps->exists(p)) t = ps->type(p);
        }
    }
    if (t == objects::kNone) t = representative_type(c, b, h);
    detail::push_type(c.L, *c.vm, t);
    return 1;
}

// ParentContainerObject unless it is dead (legacy docs/re/OBJECT_RUNTIME.md §3).
int m_get_parent_object(Call& c) {
    const objects::ObjectStore* st = store(c);
    // refix t04 (L1P4_LUA_GAPS 1.3): a company member view's parent is the company object itself (the original's
    // transport carrying that member), so smuggler.Get_Parent_Object().Activate_Ability() fires only that company.
    if (detail::is_member_view(*c.self)) {
        detail::push_object(c.L, *c.vm, self_object(c));
        return 1;
    }
    const ObjectHandle p = container_of(c, self_object(c));
    if (!p || !st->alive(p)) return push_nil(c);
    detail::push_object(c.L, *c.vm, p);
    return 1;
}

// Climbs the container chain to the first object with a PLANET behaviour; galactic only (§3).
int m_get_planet_location(Call& c) {
    const objects::ObjectStore* st = store(c);
    if (st->mode() != objects::ModeKind::Galactic) return push_nil(c);
    ObjectHandle h = container_of(c, self_object(c));
    for (uint32_t guard = 0; h && guard < 64; ++guard, h = container_of(c, h)) {
        if (!st->alive(h)) return push_nil(c);
        if (st->has_behavior(h, objects::beh::Planet)) {
            detail::push_object(c.L, *c.vm, h);
            return 1;
        }
    }
    return push_nil(c);
}

int m_get_hint(Call& c) {
    const ScriptObjectState& s = state_of(c, c.self->id);
    if (!s.hint.empty()) return push_str(c, s.hint);
    const ObjectBridge* b = bridge(c);
    const objects::ObjectStore* st = store(c);
    const ObjectHandle h = st ? st->find(c.self->id) : ObjectHandle{};
    const std::string_view hint = b && b->map_hint && st && st->exists(h) ? b->map_hint(h) : std::string_view();
    if (hint.empty()) return push_nil(c);
    return push_str(c, hint);
}

int m_is_selectable(Call& c) {
    const ScriptObjectState& s = state_of(c, c.self->id);
    if (s.selectable >= 0) return push_bool(c, s.selectable != 0);
    return push_bool(c, store(c)->has_behavior(self_object(c), objects::beh::Selectable));
}

// Is_Transport 0x57d3a0 [H]. An AI VM's host answers first (AiScriptHost::unit_is_transport: a galactic company).
int m_is_transport(Call& c) {
    if (AiScriptHost* h = c.vm && c.vm->owner ? ai_host(*c.vm->owner) : nullptr) {
        const int r = h->unit_is_transport(self_object(c));
        if (r >= 0) return push_bool(c, r != 0);
    }
    return push_bool(c, store(c)->has_behavior(self_object(c), objects::beh::Transport));
}

// Can_Move (0x5744a0): the coordinator accepts the unit and it is not movement-locked (A1_READINGS §28.9) [port: "accepts"
// = has a locomotor that is not suspended, inferred].
int m_can_move(Call& c) {
    return push_bool(c, store(c)->has_behavior(self_object(c), objects::beh::Locomotor) &&
                            !state_of(c, c.self->id).locomotor_suspended && !detail::movement_locked(c, c.self->id));
}
// Move_To / Attack_Target on a movement-locked unit (0x57da90 / 0x5730f0): this warning (Move_To reuses Attack_Target's
// text) and nothing else.
int locked_orders_warning(Call& c) {
    const std::string name(object_type_name(c, self_object(c)));
    c.vm->message("SCRIPT WARNING: GameObjectWrapper::Attack_Target - object " + name +
                  " is locked into existing orders. Attack_Target fails.");
    return 0;
}

int m_get_contained_object_count(Call& c) {
    return push_num(c, static_cast<double>(contents_of(c, self_object(c)).size()));
}

int m_contains_object_type(Call& c) {
    if (c.nargs != 1)
        return c.script_error_stop("GameObjectWrapper::Contains_Object_Type -- invalid number of parameters. Expected 1, got %d.", c.nargs);
    const Ud* t = c.userdata(1, detail::cls_type());
    if (!t) return c.script_error_stop("GameObjectWrapper::Contains_Object_Type -- invalid type for parameter 1. Expected game object type.");
    const std::string_view name = type_name(c, static_cast<TypeIndex>(t->value));
    for (const ObjectHandle h : contents_of(c, self_object(c)))
        if (type_matches(c, h, name)) return push_bool(c, true);
    return push_bool(c, false);
}

// Has_Active_Orders (0x579f10, AI_TACTICAL §5.6): true while the unit has a current target (0x397a40), whatever its
// orders; S7 t36 adds that term (before, a fighting unit whose Lua order had finished counted as idle and the free store
// re-ordered it). [port] Otherwise the issued-order flag, cleared by the host when the unit neither moves nor targets; the
// retail formation rules (arrived block flag 0x10, locomotor idle states, "never had a formation = busy") are not modelled.
int m_has_active_orders(Call& c) {
    const ScriptObjectState& s = state_of(c, c.self->id);
    if (s.has_orders) return push_bool(c, true);
    const objects::ObjectStore* st = store(c);
    const ObjectHandle t = st->find(s.attack_target);
    return push_bool(c, t && st->alive(t));
}

int m_get_attack_target(Call& c) {
    const objects::ObjectStore* st = store(c);
    const ObjectHandle t = st->find(state_of(c, c.self->id).attack_target);
    if (!t || !st->alive(t)) return push_nil(c);
    detail::push_object(c.L, *c.vm, t);
    return 1;
}
int m_has_attack_target(Call& c) {
    const objects::ObjectStore* st = store(c);
    const ObjectHandle t = st->find(state_of(c, c.self->id).attack_target);
    return push_bool(c, t && st->alive(t));
}

// ---------------------------------------------------------------- GameObjectTypeWrapper

const objects::GameObjectTypes* self_types(Call& c, TypeIndex& t) {
    t = static_cast<TypeIndex>(c.self->value);
    const objects::GameObjectTypes* ty = types(c);
    return (ty && t < ty->size()) ? ty : nullptr;
}
// Get_Combat_Rating() (legacy docs/re/MCX8_BINDINGS_OBJECTS.md §GameObjectTypeWrapper.Get_Combat_Rating) [H]: AI_Combat_Power at
// run time (0x370e60, A1_READINGS §29.3). In a tactical mode a type whose first Company_Units (else Squadron_Units) entry
// has Create_Team is scaled by clamp(Max_Squad_Size / entry count, 0, 1) (the rule of battle_ai.cpp's perception types).
int m_type_combat_rating(Call& c) {
    TypeIndex t = 0;
    const auto* ty = self_types(c, t);
    if (!ty) return push_num(c, 0.0);
    float power = ty->columns().ai_combat_power[t];
    if (store(c) && store(c)->mode() != objects::ModeKind::Galactic) {
        std::vector<TypeIndex> list = ty->get_type_refs(t, objects::tags::Company_Units);
        if (list.empty()) list = ty->get_type_refs(t, objects::tags::Squadron_Units);
        const TypeIndex first = list.empty() ? objects::kNone : list.front();
        if (first != objects::kNone && first < ty->size() && ty->get(first, objects::tags::Create_Team)) {
            float r = static_cast<float>(ty->get(t, objects::tags::Max_Squad_Size)) / static_cast<float>(list.size());
            r = r < 0.0f ? 0.0f : (r > 1.0f ? 1.0f : r);
            power = power * r;
        }
    }
    return push_num(c, static_cast<double>(power));
}
int m_type_tech_level(Call& c) {
    TypeIndex t = 0;
    const auto* ty = self_types(c, t);
    return push_num(c, ty ? ty->columns().tech_level[t] : 0);
}
int m_type_build_cost(Call& c) {
    TypeIndex t = 0;
    const auto* ty = self_types(c, t);
    return push_num(c, ty ? ty->columns().build_cost_credits[t] : 0);
}
int m_type_score_cost(Call& c) {
    TypeIndex t = 0;
    const auto* ty = self_types(c, t);
    return push_num(c, ty ? ty->columns().score_cost_credits[t] : 0);
}
// Get_Tactical_Build_Cost() (legacy docs/re/MCX8_BINDINGS_OBJECTS.md §GameObjectTypeWrapper.Get_Tactical_Build_Cost) [H]: in
// skirmish Tactical_Build_Cost_Multiplayer; otherwise Tactical_Build_Cost_Campaign, Multiplayer when Campaign < 1.
// Skirmish = not a campaign game (LuaHost::campaign, as Is_Campaign_Game).
int m_type_tactical_build_cost(Call& c) {
    TypeIndex t = 0;
    const auto* ty = self_types(c, t);
    if (!ty) return push_num(c, 0);
    const int32_t mp = ty->get(t, objects::tags::Tactical_Build_Cost_Multiplayer);
    if (!c.vm->host.campaign) return push_num(c, mp);
    const int32_t cp = ty->get(t, objects::tags::Tactical_Build_Cost_Campaign);
    return push_num(c, cp < 1 ? mp : cp);
}
// Get_Max_Range() / Get_Min_Range() (legacy docs/re/MCX8_BINDINGS_OBJECTS.md §GameObjectTypeWrapper.Get_Max_Range / Get_Min_Range)
// [H]: the type's raw Targeting_Max_Attack_Distance / Targeting_Min_Attack_Distance, no deployed or ability factor.
int m_type_max_range(Call& c) {
    TypeIndex t = 0;
    const auto* ty = self_types(c, t);
    return push_num(c, ty ? static_cast<double>(ty->columns().targeting_max_attack_distance[t]) : 0.0);
}
int m_type_min_range(Call& c) {
    TypeIndex t = 0;
    const auto* ty = self_types(c, t);
    return push_num(c, ty ? static_cast<double>(ty->columns().targeting_min_attack_distance[t]) : 0.0);
}
// Is_Hero() (legacy docs/re/MCX8_BINDINGS_OBJECTS.md §GameObjectTypeWrapper.Is_Hero) [H]: H = the type of the first Company_Units
// entry, else of the first Squadron_Units entry, else the type itself; true when H has Is_Named_Hero or
// Is_Special_Weapon_In_Space.
int m_type_is_hero(Call& c) {
    TypeIndex t = 0;
    const auto* ty = self_types(c, t);
    if (!ty) return push_bool(c, false);
    std::vector<TypeIndex> list = ty->get_type_refs(t, objects::tags::Company_Units);
    if (list.empty()) list = ty->get_type_refs(t, objects::tags::Squadron_Units);
    const TypeIndex h = !list.empty() && list.front() != objects::kNone && list.front() < ty->size() ? list.front() : t;
    return push_bool(c, ty->get(h, objects::tags::Is_Named_Hero) || ty->get(h, objects::tags::Is_Special_Weapon_In_Space));
}
int m_type_base_level(Call& c) {
    TypeIndex t = 0;
    const auto* ty = self_types(c, t);
    return push_num(c, ty ? ty->get(t, objects::tags::Base_Level) : 0);
}

// GameObjectTypeWrapper.Is_Affected_By_Missile_Shield(): Projectile_Category is ROCKET (4) or MPTL_ROCKET (6)
// (legacy docs/re/ABILITIES_HARDPOINTS.md §4.3 / §5 [H]); the field's text, else its converted enum value.
int m_type_is_affected_by_missile_shield(Call& c) {
    const objects::GameObjectTypes* ty = types(c);
    const auto t = static_cast<TypeIndex>(c.self->value);
    if (!ty || t >= ty->size()) return push_bool(c, false);
    const std::string_view cat = ty->get_string(t, objects::tags::Projectile_Category);
    if (!cat.empty()) return push_bool(c, ascii_iequals(cat, "ROCKET") || ascii_iequals(cat, "MPTL_ROCKET"));
    const int32_t v = ty->get(t, objects::tags::Projectile_Category);
    return push_bool(c, v == 4 || v == 6);
}

// PlayerWrapper.Get_Space_Station() (D4; legacy docs/re/MCX1_RE_ANSWERS.md "Get_Space_Station", 0x6021c0): space mode
// only (else nil); over the players allied with this one (itself included) in player order, the first live object that
// has the DUMMY_STAR_BASE behaviour attached and not CAPTURE_POINT - never the element tag. [port] "player order" is the
// ascending owner id, and within one player the newest object first (the original walks its per-player object list; that
// order was not read).
int m_get_space_station(Call& c) {
    const objects::ObjectStore* st = store(c);
    if (!st) return push_nil(c);
    if (st->mode() != objects::ModeKind::Space) {
        c.script_warning("PlayerWrapper::Get_Space_Station -- this command may only be used in space mode.");
        return push_nil(c);
    }
    static const objects::BehaviorTypeId kStarBase = objects::behavior_type_id("DUMMY_STAR_BASE");
    static const objects::BehaviorTypeId kCapturePoint = objects::behavior_type_id("CAPTURE_POINT");
    const int32_t player = c.self->id;
#if ALAMO_LUA_PLAYERS
    const LuaPlayerWorld* world = c.vm->owner ? player_world(*c.vm->owner) : nullptr;
#endif
    auto allied = [&](int32_t owner) {
        if (owner == player) return true;
#if ALAMO_LUA_PLAYERS
        if (world) {
            const PlayerRelation r = world->relation(player, owner);
            return r == PlayerRelation::Self || r == PlayerRelation::Ally;
        }
#endif
        return false;
    };
    ObjectHandle best{};
    int32_t best_owner = 0;
    const std::span<const ObjectHandle> all = st->all_objects();
    for (size_t k = all.size(); k-- > 0;) {
        const ObjectHandle h = all[k];
        if ((st->flags(h) & objects::kFlagMapDecoration) != 0) continue;
        if (!st->active(h) || !st->has_behavior(h, kStarBase) || st->has_behavior(h, kCapturePoint)) continue;
        const int32_t owner = st->owner(h);
        if (!allied(owner) || (best && owner >= best_owner)) continue;
        best = h;
        best_owner = owner;
    }
    if (!best) return push_nil(c);
    detail::push_object(c.L, *c.vm, best);
    return 1;
}

// Are_Engines_Online() (wave 2b, legacy docs/re/SCRIPT_GAPS.md §2.2 [H]): no locomotor data -> true; else the locomotor engines
// flag (+0xd0), false while the engines are disabled - permanently once an engine hard point is destroyed, or for
// a timed disable. Sources in order: the host's locomotor flag (ScriptMovementHooks::engines_online), then S9: the
// last ENGINE hard point destroyed (the permanent case); otherwise online.
int m_are_engines_online(Call& c) {
    if (const ObjectBridge* b = bridge(c); b && b->script_hooks && b->script_hooks->engines_online) {
        const int32_t v = b->script_hooks->engines_online(self_object(c));
        if (v >= 0) return push_bool(c, v != 0);
    }
#if ALAMO_LUA_HAVE_ABILITIES
    if (const AbilityAccess a = ability_system(c, c.self->id)) {
        return push_bool(c, a->engines_online(c.self->id));
    }
#endif
    return push_bool(c, true);
}

}  // namespace alamo::lua::object_bindings
