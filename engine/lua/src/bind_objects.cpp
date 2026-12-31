// Binding family: finding, spawning and commanding game objects (L1 stage 2).
//
// Sources: legacy docs/re/LUA_API.md (binding map: argument-validation strings, reproduced verbatim),
// legacy docs/re/OBJECT_RUNTIME.md (§1.5 wrappers / dead objects, §3 containment idioms, §6 newest-first
// order), legacy docs/re/COMMANDS.md §5 (Lua orders bypass the queue: execute_direct), legacy docs/re/OBJECT_TYPES.md
// (§9.1 category / property masks, §9.1.4 UnitAbilityType ids). Behaviour the docs do not pin is
// marked [inferred]; the host side (orders, hints, script-only flags) is alamo/lua/object_bridge.hpp.
//
// Determinism: every search walks the store's canonical NEWEST-FIRST list (objects_newest_first) or
// its insertion list, ties keep the first candidate in that order, distances use alamo::dmath, and the
// per-object script state is an ordered map. Nothing iterates a pointer-keyed or hashed container.
//
// Error discipline (vm_internal.hpp): implementations never raise Lua errors; errors are c.script_error_stop().

#include "bind_objects_internal.hpp"

namespace alamo::lua {

using namespace object_bindings;

namespace object_bindings {

constexpr char kBridgeKey[] = "alamo.objects.bridge";

// ---------------------------------------------------------------- small helpers

int push_num(Call& c, double d) {
    lua_pushnumber(c.L, d);
    return 1;
}
int push_str(Call& c, std::string_view s) {
    lua_pushlstring(c.L, s.data(), s.size());
    return 1;
}

bool to_bool(const Call& c, int i) { return lua_toboolean(c.L, c.idx(i)) != 0; }

uint32_t cls_blocking() {
    static const uint32_t c = detail::class_id("BlockingStatus");
    return c;
}

ObjectBridge* bridge(Call& c) { return c.vm->attached.objects; }

objects::ObjectStore* store(Call& c) { return c.vm->host.store; }
const objects::GameObjectTypes* types(Call& c) { return c.vm->host.types; }
ObjectHandle self_object(Call& c) { return detail::object_handle(*c.self); }

// Containment / removal through the bridge's hooks when the host keeps membership outside the store
// (object_bridge.hpp, L1/S4 wave 1); else the store's container links.
ObjectHandle container_of(Call& c, ObjectHandle h) {
    const ObjectBridge* b = bridge(c);
    if (b && b->container_of) return b->container_of(h);
    // no hook (the galactic AI's VMs): the galactic sim's own containment, so Get_Planet_Location and
    // Get_Parent_Object see a unit's fleet and the fleet's planet (the free store's MoveUnit needs the planet).
    if (ObjectHandle g; detail::galactic_container_of(c, h, g)) return g;
    return store(c)->container(h);
}
// Live contained objects: the hook's order, else the store's insertion order.
std::vector<ObjectHandle> contents_of(Call& c, ObjectHandle h) {
    const ObjectBridge* b = bridge(c);
    const objects::ObjectStore* st = store(c);
    std::vector<ObjectHandle> out;
    if (b && b->contents_of) {
        for (const ObjectHandle m : b->contents_of(h))
            if (st->alive(m) && detail::script_visible(*st, m)) out.push_back(m);
        return out;
    }
    for (const ObjectHandle m : detail::script_objects(*st))
        if (st->alive(m) && st->container(m) == h) out.push_back(m);
    return out;
}
bool destroy_object(Call& c, ObjectHandle h) {
    const ObjectBridge* b = bridge(c);
    if (b && b->destroy_object) return b->destroy_object(h);
    if (b && b->battle_lifecycle) return false;  // the battle removes its objects, never the bare store
    return store(c)->destroy(h);
}

std::string_view type_name(Call& c, TypeIndex t) {
    const objects::GameObjectTypes* ty = types(c);
    if (!ty || t >= ty->raw().type_count()) return {};
    return ty->name(t);
}
std::string_view object_type_name(Call& c, ObjectHandle h) { return type_name(c, store(c)->type(h)); }

// Script state of an object: the bridge's, or the defaults when no bridge is attached.
const ScriptObjectState& state_of(Call& c, ObjectId id) {
    static const ScriptObjectState kDefault;
    const ObjectBridge* b = bridge(c);
    const ScriptObjectState* s = b ? b->find_state(id) : nullptr;
    return s ? *s : kDefault;
}
// Mutable script state; nullptr without a bridge (setters are then no-ops).
ScriptObjectState* edit_state(Call& c, ObjectId id) {
    ObjectBridge* b = bridge(c);
    return b ? &b->state(id) : nullptr;
}
ScriptObjectState* edit_self(Call& c) { return edit_state(c, c.self->id); }
// an object's hint: the script-set one (ScriptObjectState::hint), else the host's map hint (.ted 0x482,
// ObjectBridge::map_hint); "" without a bridge or a hint.
std::string_view hint_of(const ObjectBridge& b, const objects::ObjectStore& st, ObjectHandle h) {
    if (const ScriptObjectState* s = b.find_state(st.id(h)); s && !s->hint.empty()) return s->hint;
    return b.map_hint ? b.map_hint(h) : std::string_view();
}

}  // namespace object_bindings

// ---------------------------------------------------------------- positions

// PositionWrapper userdata (vm_internal.hpp): x / y float bits in Ud::value, z float bits in Ud::id (a value, not a
// cached wrapper; __eq compares the bits). The one encoder / decoder of the layout.
void detail::push_position(lua_State* L, Vec3 p) {
    Ud u;
    u.cls = cls_position();
    u.value = static_cast<uint64_t>(std::bit_cast<uint32_t>(p.x)) |
              (static_cast<uint64_t>(std::bit_cast<uint32_t>(p.y)) << 32);
    u.id = std::bit_cast<int32_t>(p.z);
    push_engine_userdata(L, u);
}
Vec3 detail::position_of(const Ud& u) {
    return {std::bit_cast<float>(static_cast<uint32_t>(u.value & 0xFFFFFFFFu)),
            std::bit_cast<float>(static_cast<uint32_t>(u.value >> 32)), std::bit_cast<float>(u.id)};
}

// "something which defines a position", the one rule of every binding family (vm_internal.hpp).
detail::PosArg detail::position_arg(Call& c, int i, Vec3& out, ObjectHandle* object) {
    if (const Ud* o = c.userdata(i, detail::cls_game_object())) {
        if (!detail::object_alive(*c.vm, *o)) return PosArg::Dead;
        out = store(c)->position(detail::object_handle(*o));
        if (object) *object = detail::object_handle(*o);
        return PosArg::Ok;
    }
    if (const Ud* p = c.userdata(i, cls_position())) {
        out = position_of(*p);
        return PosArg::Ok;
    }
    // OI lua (A1 ask 2) [port]: an AITargetLocationWrapper stands for its game object, a task force for its first live
    // unit (no live object = a dead argument), a region target its host position (target_position).
    ObjectHandle ai{};
    if (detail::ai_wrapper_object(c, i, ai)) {
        if (!ai) return detail::ai_target_position(c, i, out) ? PosArg::Ok : PosArg::Dead;
        out = store(c)->position(ai);
        if (object) *object = ai;
        return PosArg::Ok;
    }
    return PosArg::NotPosition;
}

namespace object_bindings {

double distance(Vec3 a, Vec3 b) {
    const double dx = static_cast<double>(a.x) - static_cast<double>(b.x);
    const double dy = static_cast<double>(a.y) - static_cast<double>(b.y);
    const double dz = static_cast<double>(a.z) - static_cast<double>(b.z);
    return dmath::sqrt(dx * dx + dy * dy + dz * dz);
}
double distance_sq(Vec3 a, Vec3 b) {
    const double dx = static_cast<double>(a.x) - static_cast<double>(b.x);
    const double dy = static_cast<double>(a.y) - static_cast<double>(b.y);
    const double dz = static_cast<double>(a.z) - static_cast<double>(b.z);
    return dx * dx + dy * dy + dz * dz;
}

// Heading (degrees, atan2 convention: 0 = +X, counter-clockwise) from `from` towards `to` in the XY plane.
float heading_deg(Vec3 from, Vec3 to) {
    const float a = dmath::atan2(to.y - from.y, to.x - from.x);
    return a * 57.29577951308232f;
}

// ---------------------------------------------------------------- types, players

// GameObjectTypeWrapper or type name. Objects match by type NAME (case-insensitive), so every
// duplicate definition of a name matches (the raw database's find() only returns the first one).
TypeArg type_arg(Call& c, int i) {
    TypeArg a;
    if (const Ud* t = c.userdata(i, detail::cls_type())) {
        a.given = true;
        a.index = static_cast<TypeIndex>(t->value);
        a.name = type_name(c, a.index);
    } else if (c.is_string(i)) {
        a.given = true;
        a.name = c.string(i);
        a.index = types(c) ? types(c)->raw().find(a.name) : objects::kNone;
    }
    return a;
}
bool type_matches(Call& c, ObjectHandle h, std::string_view name) {
    return !name.empty() && ascii_iequals(object_type_name(c, h), name);
}

const Ud* player_arg(Call& c, int i) { return c.userdata(i, detail::cls_player()); }

bool is_enemy(Call& c, int32_t a, int32_t b) {
    const ObjectBridge* br = bridge(c);
    if (br && br->is_enemy) return br->is_enemy(a, b);
    return a != b && a >= 0 && b >= 0;  // PROVISIONAL (object_bridge.hpp)
}

// The string chain [H]: a GameObjectPropertiesType bitfield (while no properties mask is set), else a
// GameObjectCategoryType bitfield (while no category mask is set), else an object type name (while no type is set;
// case-insensitive, first definition of a name). The bitfields split on '|', space, ',', tab and LF, every token must
// be known (case-insensitive), and an all-delimiter string is mask 0 (EnumConverter::convert, same rules as the loader).
// False: no step takes the string.
std::optional<int64_t> cached_enum_convert(const objects::EnumConverter& conv, std::string_view s) {
    struct Slot {
        uint64_t conv = 0;  // EnumConverter::id
        size_t entry_count = 0;
        bool conv_valid = false;
        bool valid = false;
        int64_t value = 0;
        std::string key;
    };
    constexpr size_t kEnumCacheSlots = 256;  // limit: guard (power-of-two direct-mapped enum lookup cache)
    thread_local std::array<Slot, kEnumCacheSlots> cache{};
    const size_t h = std::hash<std::string_view>{}(s) ^ conv.id.value();
    Slot& e = cache[h & (kEnumCacheSlots - 1)];
    if (e.conv == conv.id.value() && e.entry_count == conv.entries.size() &&
        e.conv_valid == conv.valid && e.key == s)
        return e.valid ? std::optional<int64_t>(e.value) : std::nullopt;
    const auto r = conv.convert(s);
    e.conv = conv.id.value();
    e.entry_count = conv.entries.size();
    e.conv_valid = conv.valid;
    e.valid = r.has_value();
    e.value = r.value_or(0);
    e.key.assign(s);
    return r;
}

bool parse_filter_string(Call& c, std::string_view s, ObjectFilter& f) {
    const objects::GameObjectTypes* ty = types(c);
    if (!ty) return false;
    if (!f.have_props)
        if (const auto m = cached_enum_convert(ty->enums().get(objects::EnumId::GameObjectProperties), s)) {
            f.have_props = true;
            f.props = static_cast<uint64_t>(*m);
            return true;
        }
    if (!f.have_cat)
        if (const auto m = cached_enum_convert(ty->enums().get(objects::EnumId::GameObjectCategory), s)) {
            f.have_cat = true;
            f.cat = static_cast<uint64_t>(*m);
            return true;
        }
    if (!f.have_type) {
        const TypeIndex t = ty->raw().find(s);
        if (t != objects::kNone) {
            f.have_type = true;
            f.type = t;
            return true;
        }
    }
    return false;
}

// 0x388faa / 0x3abc3f: creation and explicit teleport add the created or moving object's layer.
// The host stores and moves the resulting position without applying the adjustment again.
Vec3 space_layer_position(Call& c, TypeIndex type, Vec3 pos) {
    const auto* ty = types(c);
    if (store(c)->mode() == objects::ModeKind::Space && ty && type < ty->size())
        pos.z += ty->get(type, objects::tags::Layer_Z_Adjust);
    return pos;
}

// Representative type 0x3973b0: the host's (ObjectBridge::representative_type), else the store type.
TypeIndex representative_type(Call& c, const ObjectBridge* b, ObjectHandle h) {
    if (b && b->representative_type) {
        const TypeIndex t = b->representative_type(h);
        if (t != objects::kNone) return t;
    }
    return store(c)->type(h);
}

// Type / properties / category filters on representative type `rep` (the owner filter is the caller's).
bool type_filters_pass(const objects::GameObjectTypes& ty, const ObjectFilter& f, TypeIndex rep) {
    if (f.have_type && rep != f.type) return false;
    if (!f.have_props && !f.have_cat) return true;
    const auto& cols = ty.columns();
    if (rep >= cols.category_mask.size()) return false;
    if (f.have_props && (f.props & cols.property_flags[rep]) == 0) return false;
    if (f.have_cat && (f.cat & cols.category_mask[rep]) == 0) return false;
    return true;
}

}  // namespace object_bindings

namespace {

constexpr BindingKind G = BindingKind::Global;
constexpr BindingKind M = BindingKind::Method;
constexpr const char* GO = "GameObjectWrapper";
constexpr const char* GT = "GameObjectTypeWrapper";

constexpr detail::ImplEntry kImpl[] = {
    // globals
    {G, "", "Find_Hint", g_find_hint},
    {G, "", "Find_All_Objects_With_Hint", g_find_all_with_hint},
    {G, "", "Find_All_Objects_Of_Type", g_find_all_objects_of_type},
    {G, "", "Find_First_Object", g_find_first_object},
    {G, "", "FindPlanet", g_find_planet},
    {G, "", "Find_Nearest", g_find_nearest},
    {G, "", "Spawn_Unit", g_spawn_unit},
    {G, "", "Create_Generic_Object", g_create_generic_object},
    {G, "", "Hide_Object", g_hide_object},
    {G, "", "Create_Position", g_create_position},
    {G, "", "Reinforce_Unit", g_reinforce_unit},
    {G, "", "Spawn_From_Reinforcement_Pool", g_spawn_from_reinforcement_pool},
    // L1/S4 wave 1: containment, garrisons, heroes
    {G, "", "BlockForever", g_block_forever},
    {M, GO, "Is_In_Garrison", m_is_in_garrison},
    {M, GO, "Has_Garrison", m_has_garrison},
    {M, GO, "Get_Garrisoned_Units", m_get_garrisoned_units},
    {M, GO, "Can_Garrison", m_can_garrison},
    {M, GO, "Eject_Garrison", m_eject_garrison},
    {M, GO, "Contains_Hero", m_contains_hero},
    {M, GO, "Get_Contained_Heroes", m_get_contained_heroes},
    {M, GO, "Destroy_Contained_Objects", m_destroy_contained_objects},
    {M, "PlayerWrapper", "Get_Space_Station", m_get_space_station},
    // proximity events, ability extras
    {M, GO, "Event_Object_In_Range", m_event_object_in_range},
    {M, GO, "Cancel_Event_Object_In_Range", m_cancel_event_object_in_range},
    {M, GO, "Service_Wrapper", m_service_wrapper},
    {M, GO, "Cancel_Ability", m_cancel_ability},
    {M, GO, "Set_All_Abilities_Autofire", m_set_all_abilities_autofire},
    // L1/S4 wave 2a: S9 abilities, R3 animation
    {M, GO, "Force_Ability_Recharge", m_force_ability_recharge},
    {M, GO, "Reset_Ability_Counter", m_reset_ability_counter},
    {M, GO, "Is_Under_Effects_Of_Ability", m_is_under_effects_of_ability},
    {M, GO, "Are_Engines_Online", m_are_engines_online},
    {M, GO, "Get_Bone_Position", m_get_bone_position},
    {M, GT, "Is_Affected_By_Missile_Shield", m_type_is_affected_by_missile_shield},
    // finder / position / blocking-status methods
    {M, "FindPlanetClass", "Get_All_Planets", m_get_all_planets},
    {M, "PositionWrapper", "Get_XYZ", m_position_get_xyz},
    {M, "PositionWrapper", "Is_Valid", m_true},
    {M, "BlockingStatus", "IsFinished", m_block_is_finished},
    {M, "BlockingStatus", "Result", m_block_result},
    // GameObjectWrapper: queries
    {M, GO, "Get_Position", m_get_position},
    {M, GO, "Get_Distance", m_get_distance},
    {M, GO, "Get_Name", m_get_name},
    {M, GO, "Get_Hull", m_get_hull},
    {M, GO, "Get_Health", m_get_hull},
    {M, GO, "Get_Shield", m_get_shield},
    {M, GO, "Is_Category", m_is_category},
    {M, GO, "Has_Property", m_has_property},
    {M, GO, "Get_Game_Scoring_Type", m_get_game_scoring_type},
    {M, GO, "Get_Parent_Object", m_get_parent_object},
    {M, GO, "Get_Planet_Location", m_get_planet_location},
    {M, GO, "Get_Hint", m_get_hint},
    {M, GO, "Is_Selectable", m_is_selectable},
    {M, GO, "Is_Transport", m_is_transport},
    {M, GO, "Can_Move", m_can_move},
    {M, GO, "Get_Contained_Object_Count", m_get_contained_object_count},
    {M, GO, "Contains_Object_Type", m_contains_object_type},
    {M, GO, "Has_Active_Orders", m_has_active_orders},
    {M, GO, "Get_Attack_Target", m_get_attack_target},
    {M, GO, "Has_Attack_Target", m_has_attack_target},
    // abilities
    {M, GO, "Has_Ability", m_has_ability},
    {M, GO, "Is_Ability_Ready", m_is_ability_ready},
    {M, GO, "Is_Ability_Active", m_is_ability_active},
    {M, GO, "Is_Ability_Autofire", m_is_ability_autofire},
    {M, GO, "Set_Single_Ability_Autofire", m_set_single_ability_autofire},
    {M, GO, "Activate_Ability", m_activate_ability},
    // orders
    {M, GO, "Move_To", m_move_to},
    {M, GO, "Attack_Move", m_attack_move},
    {M, GO, "Attack_Target", m_attack_target},
    {M, GO, "Guard_Target", m_guard_target},
    {M, GO, "Stop", m_stop},
    {M, GO, "Turn_To_Face", m_turn_to_face},
    {M, GO, "Hyperspace_Away", m_hyperspace_away},
    {M, GO, "Cancel_Hyperspace", m_cancel_hyperspace},
    {M, GO, "Garrison", m_garrison},
    {M, GO, "Leave_Garrison", m_leave_garrison},
    {M, GO, "Sell", m_sell},
    // direct state changes
    {M, GO, "Despawn", m_despawn},
    {M, GO, "Take_Damage", m_take_damage},
    {M, GO, "Teleport", m_teleport},
    {M, GO, "Teleport_And_Face", m_teleport_and_face},
    {M, GO, "Face_Immediate", m_face_immediate},
    {M, GO, "Change_Owner", m_change_owner},
    {M, GO, "Mark_Parent_Mode_Object_For_Death", m_mark_parent_mode_object_for_death},
    {M, GO, "Make_Invulnerable", m_make_invulnerable},
    {M, GO, "Set_Cannot_Be_Killed", m_set_cannot_be_killed},
    {M, GO, "Prevent_All_Fire", m_prevent_all_fire},
    {M, GO, "Prevent_Opportunity_Fire", m_prevent_opportunity_fire},
    {M, GO, "Prevent_AI_Usage", m_prevent_ai_usage},
    {M, GO, "Suspend_Locomotor", m_suspend_locomotor},
    {M, GO, "Set_In_Limbo", m_set_in_limbo},
    {M, GO, "Set_Garrison_Spawn", m_set_garrison_spawn},
    {M, GO, "Set_Check_Contested_Space", m_set_check_contested_space},
    {M, GO, "Disable_Capture", m_disable_capture},
    {M, GO, "Set_Selectable", m_set_selectable},
    {M, GO, "Hide", m_hide},
    {M, GO, "Highlight", m_highlight},
    {M, GO, "Highlight_Small", m_highlight_small},
    {M, GO, "Override_Max_Speed", m_override_max_speed},
    {M, GO, "Set_Importance", m_set_importance},
    {M, GO, "Set_Targeting_Priorities", m_set_targeting_priorities},
    {M, GO, "Lock_Current_Orders", m_lock_current_orders},
    {M, GO, "Unlock_Current_Orders", m_unlock_current_orders},
    {M, GO, "Play_Animation", m_play_animation},
    // GameObjectTypeWrapper
    {M, GT, "Get_Combat_Rating", m_type_combat_rating},
    {M, GT, "Get_Tech_Level", m_type_tech_level},
    {M, GT, "Get_Build_Cost", m_type_build_cost},
    {M, GT, "Get_Score_Cost_Credits", m_type_score_cost},
    {M, GT, "Get_Tactical_Build_Cost", m_type_tactical_build_cost},
    {M, GT, "Get_Max_Range", m_type_max_range},
    {M, GT, "Get_Min_Range", m_type_min_range},
    {M, GT, "Is_Hero", m_type_is_hero},
    {M, GT, "Get_Base_Level", m_type_base_level},
};

}  // namespace

std::span<const detail::ImplEntry> detail::impl_objects() { return kImpl; }

std::vector<ScriptLockFact> ObjectBridge::script_lock_facts() const {
    std::vector<ScriptLockFact> out;
    for (const auto& [id, e] : objects_) {  // id order
        const bool locked = e.has_object && e.object.orders_locked;
        const Diversion diversion = e.has_remaining ? e.remaining.diversion : Diversion::None;
        if (locked || diversion != Diversion::None)
            out.push_back(ScriptLockFact{id, static_cast<uint8_t>(locked ? 1 : 0), diversion,
                                         diversion == Diversion::Active ? e.remaining.divert_goal : Vec3{}});
    }
    return out;
}

void ObjectBridge::hash(StateHasher& h) const {
    h.u32(orders_issued);
    h.u32(static_cast<uint32_t>(state_count()));
    for (const auto& [id, e] : objects_) {
        if (!e.has_object) continue;
        const ScriptObjectState& s = e.object;
        h.i32(id);
        h.str(s.hint);
        for (const bool b : {s.hidden, s.prevent_ai_usage, s.prevent_all_fire, s.prevent_opportunity_fire, s.invulnerable,
                             s.cannot_be_killed, s.locomotor_suspended, s.highlighted, s.highlighted_small, s.in_limbo,
                             s.garrison_spawn, s.contested_check_off, s.capture_disabled, s.orders_locked, s.has_orders,
                             s.animation_loop})
            h.boolean(b);
        h.u8(static_cast<uint8_t>(s.selectable));
        h.f32(s.max_speed_override);
        h.f32(s.shield);
        h.f32(s.highlight_offset);
        h.i32(s.importance);
        h.i32(s.attack_target);
        h.str(s.targeting_priorities);
        h.str(s.animation);
        h.i32(s.animation_index);
        if (s.end_cinematic_suspended) h.u32(0x45434c4eu);  // Do_End_Cinematic_Cleanup (only when set: CRCs unchanged)
        h.u32(static_cast<uint32_t>(s.abilities.size()));
        for (const auto& [a, st] : s.abilities) {
            h.u8(a);
            h.boolean(st.active);
            h.boolean(st.autofire);
        }
    }
    h.u32(next_reinforcement_);
    h.u32(static_cast<uint32_t>(reinforcements_.size()));
    for (const auto& [id, r] : reinforcements_) {
        h.u32(id);
        h.boolean(r.finished);
        h.u32(static_cast<uint32_t>(r.units.size()));
        for (const ObjectId u : r.units) h.i32(u);
    }
    // L1/S4 wave 2b: cinematic landing machines (only when there are some: no change to existing CRCs).
    if (script_hooks && script_hooks->transports && !script_hooks->transports->entries().empty()) script_hooks->transports->hash(h);
    // L1 final: the remaining family's per-object state (only when there is some: no change to existing CRCs).
    if (const uint32_t n_remaining = remaining_count(); n_remaining != 0) {
        h.u32(n_remaining);
        for (const auto& [id, e] : objects_) {
            if (!e.has_remaining) continue;
            const RemainingObjectState& s = e.remaining;
            h.i32(id);
            h.boolean(s.dynamic_lod);
            h.boolean(s.build_pad_locked);
            h.u8(static_cast<uint8_t>(s.diversion));
            h.f32(s.divert_goal.x);
            h.f32(s.divert_goal.y);
            h.f32(s.divert_goal.z);
            h.i32(s.pad_uc);
            h.u8(static_cast<uint8_t>(s.prefer_ground));
            h.f32(s.stickiness);
            h.u32(static_cast<uint32_t>(s.behaviors.size()));
            for (const auto& [b, on] : s.behaviors) {
                h.i32(b);
                h.boolean(on);
            }
        }
    }
    // S7 t15 A1: watched units' ability-signal counts (only when a blocking Activate_Ability watched one: CRCs unchanged).
    if (!ability_signals_.empty()) {
        h.u32(static_cast<uint32_t>(ability_signals_.size()));
        for (const auto& [id, n] : ability_signals_) {
            h.i32(id);
            h.u32(n);
        }
    }
}

// ---- N1 save / load ----

namespace {
constexpr uint32_t kBridgeSaveVersion = 4;  // 2: S7 t15 A1 ability-signal counts; 3: mcx6 t04 hidden sub-objects; 4: mcx6 end-cinematic suspensions (only the current version loads)
// ScriptObjectState's flags in save order (shared by write and read).
template <class S>
auto bridge_flags(S& s) {
    return std::array{&s.hidden,           &s.prevent_ai_usage,    &s.prevent_all_fire, &s.prevent_opportunity_fire,
                      &s.invulnerable,     &s.cannot_be_killed,    &s.locomotor_suspended, &s.highlighted,
                      &s.highlighted_small, &s.in_limbo,           &s.garrison_spawn,   &s.contested_check_off,
                      &s.capture_disabled, &s.orders_locked,       &s.has_orders,       &s.animation_loop};
}
}  // namespace

void ObjectBridge::write(ByteWriter& w) const {
    w.u32(kBridgeSaveVersion).u32(orders_issued);
    w.u32(static_cast<uint32_t>(state_count()));
    for (const auto& [id, e] : objects_) {
        if (!e.has_object) continue;
        const ScriptObjectState& s = e.object;
        w.i32(id).str(s.hint);
        for (const bool* b : bridge_flags(s)) w.boolean(*b);
        w.u8(static_cast<uint8_t>(s.selectable)).f32(s.max_speed_override).f32(s.shield).f32(s.highlight_offset);
        w.i32(s.importance).i32(s.attack_target).str(s.targeting_priorities).str(s.animation).i32(s.animation_index);
        w.u32(static_cast<uint32_t>(s.abilities.size()));
        for (const auto& [a, st] : s.abilities) w.u8(a).boolean(st.active).boolean(st.autofire);
    }
    w.u32(remaining_count());
    for (const auto& [id, e] : objects_) {
        if (!e.has_remaining) continue;
        const RemainingObjectState& s = e.remaining;
        w.i32(id).boolean(s.dynamic_lod).boolean(s.build_pad_locked).u8(static_cast<uint8_t>(s.prefer_ground));
        w.f32(s.stickiness).u32(static_cast<uint32_t>(s.behaviors.size()));
        for (const auto& [b, on] : s.behaviors) w.i32(b).boolean(on);
        w.u8(static_cast<uint8_t>(s.diversion)).f32(s.divert_goal.x).f32(s.divert_goal.y).f32(s.divert_goal.z).i32(s.pad_uc);
    }
    w.u32(next_reinforcement_).u32(static_cast<uint32_t>(reinforcements_.size()));
    for (const auto& [id, rs] : reinforcements_) {
        w.u32(id).boolean(rs.finished).u32(static_cast<uint32_t>(rs.units.size()));
        for (const ObjectId u : rs.units) w.i32(u);
    }
    w.u32(static_cast<uint32_t>(ability_signals_.size()));
    for (const auto& [id, n] : ability_signals_) w.i32(id).u32(n);
    // The objects with hidden sub-objects (Hide_Sub_Object), id order.
    w.u32(static_cast<uint32_t>(hidden_sub_objects_.size()));
    for (const auto& [id, meshes] : hidden_sub_objects_) {
        w.i32(id).u32(static_cast<uint32_t>(meshes.size()));
        for (const std::string& m : meshes) w.str(m);
    }
    // The objects Do_End_Cinematic_Cleanup suspended, id order.
    uint32_t suspended = 0;
    for (const auto& [id, e] : objects_) suspended += e.has_object && e.object.end_cinematic_suspended ? 1u : 0u;
    w.u32(suspended);
    for (const auto& [id, e] : objects_)
        if (e.has_object && e.object.end_cinematic_suspended) w.i32(id);
}

bool ObjectBridge::read(ByteReader& r) {
    const uint32_t version = r.u32();
    if (!r.ok() || !save_version_current("story.bridge (ObjectBridge)", version, {kBridgeSaveVersion})) return false;
    const uint32_t orders = r.u32();
    uint32_t n = r.u32();
    if (!r.ok() || n > r.remaining() / 40) return false;
    std::map<ObjectId, ObjectScriptEntry> entries;
    for (uint32_t i = 0; i < n; ++i) {
        const ObjectId id = r.i32();
        if (!r.ok() || (!entries.empty() && id <= entries.rbegin()->first)) return false;
        ObjectScriptEntry& e = entries[id];
        e.has_object = true;
        ScriptObjectState& s = e.object;
        s.hint = r.str();
        for (bool* b : bridge_flags(s)) *b = r.boolean();
        s.selectable = static_cast<int8_t>(r.u8());
        s.max_speed_override = r.f32();
        s.shield = r.f32();
        s.highlight_offset = r.f32();
        s.importance = r.i32();
        s.attack_target = r.i32();
        s.targeting_priorities = r.str();
        s.animation = r.str();
        s.animation_index = r.i32();
        const uint32_t na = r.u32();
        if (!r.ok() || na > r.remaining() / 3) return false;
        for (uint32_t k = 0; k < na; ++k) {
            const uint8_t a = r.u8();
            AbilityState st;
            st.active = r.boolean();
            st.autofire = r.boolean();
            if (!r.ok() || (!s.abilities.empty() && a <= s.abilities.rbegin()->first)) return false;
            s.abilities.emplace(a, st);
        }
    }
    n = r.u32();
    if (!r.ok() || n > r.remaining() / 32) return false;
    bool any_remaining = false;
    ObjectId last_remaining = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const ObjectId id = r.i32();
        if (!r.ok() || (any_remaining && id <= last_remaining)) return false;
        any_remaining = true;
        last_remaining = id;
        ObjectScriptEntry& e = entries[id];
        e.has_remaining = true;
        RemainingObjectState& s = e.remaining;
        s.dynamic_lod = r.boolean();
        s.build_pad_locked = r.boolean();
        s.prefer_ground = static_cast<int8_t>(r.u8());
        s.stickiness = r.f32();
        const uint32_t nb = r.u32();
        if (!r.ok() || nb > r.remaining() / 5) return false;
        for (uint32_t k = 0; k < nb; ++k) {
            const int32_t b = r.i32();
            const bool on = r.boolean();
            if (!r.ok() || (!s.behaviors.empty() && b <= s.behaviors.rbegin()->first)) return false;
            s.behaviors.emplace(b, on);
        }
        const uint8_t diversion = r.u8();
        if (diversion > static_cast<uint8_t>(Diversion::Pending)) return false;
        s.diversion = static_cast<Diversion>(diversion);
        s.divert_goal.x = r.f32();
        s.divert_goal.y = r.f32();
        s.divert_goal.z = r.f32();
        s.pad_uc = r.i32();
    }
    const uint32_t next = r.u32();
    n = r.u32();
    if (!r.ok() || next < 1 || n > r.remaining() / 9) return false;
    std::map<uint32_t, ReinforceState> reinforcements;
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t id = r.u32();
        ReinforceState rs;
        rs.finished = r.boolean();
        const uint32_t nu = r.u32();
        if (!r.ok() || id < 1 || id >= next || (!reinforcements.empty() && id <= reinforcements.rbegin()->first) ||
            nu > r.remaining() / 4)
            return false;
        rs.units.resize(nu);
        for (ObjectId& u : rs.units) u = r.i32();
        reinforcements.emplace(id, std::move(rs));
    }
    n = r.u32();
    if (!r.ok() || n > r.remaining() / 8) return false;
    std::map<ObjectId, uint32_t> ability_signals;
    for (uint32_t i = 0; i < n; ++i) {
        const ObjectId id = r.i32();
        const uint32_t k = r.u32();
        if (!r.ok() || (!ability_signals.empty() && id <= ability_signals.rbegin()->first)) return false;
        ability_signals.emplace(id, k);
    }
    std::map<ObjectId, std::vector<std::string>> hidden_sub_objects;
    {  // hidden sub-objects (their own map)
        n = r.u32();
        if (!r.ok() || n > r.remaining() / 8) return false;
        ObjectId last = 0;
        for (uint32_t i = 0; i < n; ++i) {
            const ObjectId id = r.i32();
            const uint32_t nm = r.u32();
            if (!r.ok() || (i > 0 && id <= last) || nm == 0 || nm > r.remaining() / 4) return false;
            last = id;
            std::vector<std::string>& v = hidden_sub_objects[id];
            for (uint32_t k = 0; k < nm; ++k) v.push_back(r.str());
        }
    }
    {  // end-cinematic suspensions
        n = r.u32();
        if (!r.ok() || n > r.remaining() / 4) return false;
        ObjectId last = 0;
        for (uint32_t i = 0; i < n; ++i) {
            const ObjectId id = r.i32();
            if (!r.ok() || (i > 0 && id <= last)) return false;
            last = id;
            ObjectScriptEntry& e = entries[id];
            e.has_object = true;
            e.object.end_cinematic_suspended = true;
        }
    }
    if (!r.ok()) return false;
    orders_issued = orders;
    ability_signals_ = std::move(ability_signals);
    objects_ = std::move(entries);
    reinforcements_ = std::move(reinforcements);
    next_reinforcement_ = next;
    hidden_sub_objects_ = std::move(hidden_sub_objects);
    return true;
}

void ObjectBridge::set_sub_object_hidden(ObjectId id, const std::string& mesh_upper, bool hide) {
    const auto found = hidden_sub_objects_.find(id);
    if (found == hidden_sub_objects_.end()) {
        if (hide) hidden_sub_objects_[id].push_back(mesh_upper);
        return;
    }
    std::vector<std::string>& v = found->second;
    const auto it = std::lower_bound(v.begin(), v.end(), mesh_upper);
    const bool listed = it != v.end() && *it == mesh_upper;
    if (hide && !listed) v.insert(it, mesh_upper);
    else if (!hide && listed) v.erase(it);
    if (v.empty()) hidden_sub_objects_.erase(found);
}

void attach_object_bridge(LuaVm& vm, ObjectBridge* bridge) {
    detail::set_registry_ptr(vm.state(), kBridgeKey, bridge);
    if (LuaVm::Impl* impl = vm.raw_impl()) {
        if (impl->attached.objects != bridge) impl->query_cache.store = nullptr;
        impl->attached.objects = bridge;
    }
}

ObjectBridge* attached_object_bridge(LuaVm& vm) {
    if (LuaVm::Impl* impl = vm.raw_impl()) return impl->attached.objects;
    return detail::registry_ptr<ObjectBridge>(vm.state(), kBridgeKey);
}

}  // namespace alamo::lua
