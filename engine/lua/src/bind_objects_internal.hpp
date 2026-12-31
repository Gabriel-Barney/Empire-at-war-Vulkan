#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <cstdarg>
#include <cstdio>
#include <iterator>
#include <cstring>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/core/dmath.hpp"
#include "alamo/core/ascii.hpp"
#include "alamo/core/profile.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/core/sim_rng.hpp"
#include "alamo/lua/ai_bridge.hpp"
#include "alamo/lua/object_bridge.hpp"
#include "alamo/lua/players.hpp"
#include "alamo/lua/presentation.hpp"
#include "alamo/lua/script_gaps.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "vm_internal.hpp"

#if ALAMO_LUA_HAVE_COMMANDS
#include "alamo/commands/pipeline.hpp"
#endif
#if ALAMO_LUA_HAVE_ABILITIES
#include "alamo/tactical/abilities/ability_types.hpp"
#endif
#if ALAMO_LUA_HAVE_ANIM
#include "alamo/anim/anim_state.hpp"
#include "alamo/anim/anim_types.hpp"
#endif

namespace alamo::lua {

using detail::Call;
using detail::Ud;
using objects::ObjectHandle;
using objects::ObjectId;
using objects::TypeIndex;

namespace object_bindings {

using detail::push_nil;  // vm_internal.hpp
using detail::push_bool;  // vm_internal.hpp
using detail::is_bool;  // vm_internal.hpp
using detail::cls_position;

using detail::position_of;
using detail::push_position;

using detail::PosArg;
using detail::position_arg;

using detail::kBlockForever;
using detail::kBlockReinforcement;

struct TypeArg {
    bool given = false;
    TypeIndex index = objects::kNone;
    std::string_view name;
};

// ---------------------------------------------------------------- object finders
//
// legacy docs/re/LUA_API.md "Find_All_Objects_Of_Type and the sibling finders" (0x540b20 / 0x6970a0 / 0x69e7c0). Their errors
// go through the original's script error helper 0x248190 (Call::script_error_stop): logged, no unwind, the binding
// returns no value (nil).

// The filters of Find_All_Objects_Of_Type / Find_Nearest; all set filters must pass (AND).
struct ObjectFilter {
    bool have_owner = false;
    int32_t owner = -1;
    bool have_type = false;
    TypeIndex type = objects::kNone;
    bool have_props = false;  // GameObjectPropertiesType mask (any bit of the representative type's Property_Flags)
    uint64_t props = 0;
    bool have_cat = false;    // GameObjectCategoryType mask (any bit of the representative type's CategoryMask)
    uint64_t cat = 0;
    bool any() const { return have_owner || have_type || have_props || have_cat; }
};

int push_num(Call& c, double d);
int push_str(Call& c, std::string_view s);
bool to_bool(const Call& c, int i);
uint32_t cls_blocking();
ObjectBridge* bridge(Call& c);
objects::ObjectStore* store(Call& c);
const objects::GameObjectTypes* types(Call& c);
ObjectHandle self_object(Call& c);
ObjectHandle container_of(Call& c, ObjectHandle h);
std::vector<ObjectHandle> contents_of(Call& c, ObjectHandle h);
bool destroy_object(Call& c, ObjectHandle h);

std::string_view type_name(Call& c, TypeIndex t);
std::string_view object_type_name(Call& c, ObjectHandle h);
const ScriptObjectState& state_of(Call& c, ObjectId id);
ScriptObjectState* edit_state(Call& c, ObjectId id);
ScriptObjectState* edit_self(Call& c);
std::string_view hint_of(const ObjectBridge& b, const objects::ObjectStore& st, ObjectHandle h);

double distance(Vec3 a, Vec3 b);
double distance_sq(Vec3 a, Vec3 b);
float heading_deg(Vec3 from, Vec3 to);
TypeArg type_arg(Call& c, int i);
bool type_matches(Call& c, ObjectHandle h, std::string_view name);
const Ud* player_arg(Call& c, int i);
bool is_enemy(Call& c, int32_t a, int32_t b);
bool parse_filter_string(Call& c, std::string_view s, ObjectFilter& f);
std::optional<int64_t> cached_enum_convert(const objects::EnumConverter& conv, std::string_view s);
TypeIndex representative_type(Call& c, const ObjectBridge* b, ObjectHandle h);
Vec3 space_layer_position(Call& c, TypeIndex type, Vec3 pos);
bool type_filters_pass(const objects::GameObjectTypes& ty, const ObjectFilter& f, TypeIndex rep);

std::vector<uint8_t> type_abilities(Call& c, TypeIndex t);
bool has_ability(Call& c, ObjectHandle h, uint8_t id);

#if ALAMO_LUA_HAVE_ABILITIES
class AbilityAccess;  // ability_access.hpp
AbilityAccess ability_system(Call& c, ObjectId id);
uint32_t ability_frame(Call& c);
bool combat_value(Call& c, ObjectId id, bool shield, float& out);
bool lane_combat_unit(Call& c, ObjectId id, bool& unit);
#endif

#if ALAMO_LUA_HAVE_COMMANDS
using Event = commands::EventData;
#else
struct Event {};
#endif

Event ev_garrison(ObjectId unit, ObjectId garrison);
Event ev_ability_mode(ObjectId self, uint8_t ability, bool on, ObjectId target, Vec3 p);
Event ev_autofire(ObjectId self, uint8_t ability, bool on);
uint32_t issue(Call& c, ObjectHandle h, const Event& e);
int push_block(Call& c, ObjectId object, uint32_t serial);
int issue_and_block(Call& c, const Event& e);

// Spawn facing (TACTICAL_COMBAT §3.1.1: s78h t05 for Spawn_Unit, s78i t02 for the other spawns). [port] no pitch.
enum class SpawnFacing : uint8_t {
    Location,  // the location object's facing, else +X (galactic Spawn_Unit and the stand-ins without a rule)
    Origin,    // the XY unit vector from the spawn position toward the world origin, +X at x = y = 0
    Given,     // `facing` as passed (Reinforce_Unit stand-in: the owner's entry-facing record)
};
ObjectHandle spawn(Call& c, TypeIndex type, int32_t owner, Vec3 pos, ObjectHandle location, bool company,
                   SpawnFacing how = SpawnFacing::Location, Vec3 facing = Vec3{1.0f, 0.0f, 0.0f},
                   ScriptSpawn single = ScriptSpawn::Unit);

int locked_orders_warning(Call& c);

int32_t ability_movement_locks(Call& c, ObjectId id);

// Entry points in registration order (bind_objects.cpp).
int g_find_hint(Call& c);
int g_find_all_with_hint(Call& c);
int g_find_all_objects_of_type(Call& c);
int g_find_first_object(Call& c);
int g_find_planet(Call& c);
int g_find_nearest(Call& c);
int g_spawn_unit(Call& c);
int g_create_generic_object(Call& c);
int g_hide_object(Call& c);
int g_create_position(Call& c);
int g_reinforce_unit(Call& c);
int g_spawn_from_reinforcement_pool(Call& c);
int g_block_forever(Call& c);
int m_is_in_garrison(Call& c);
int m_has_garrison(Call& c);
int m_get_garrisoned_units(Call& c);
int m_can_garrison(Call& c);
int m_eject_garrison(Call& c);
int m_contains_hero(Call& c);
int m_get_contained_heroes(Call& c);
int m_destroy_contained_objects(Call& c);
int m_get_space_station(Call& c);
int m_event_object_in_range(Call& c);
int m_cancel_event_object_in_range(Call& c);
int m_service_wrapper(Call& c);
int m_cancel_ability(Call& c);
int m_set_all_abilities_autofire(Call& c);
int m_force_ability_recharge(Call& c);
int m_reset_ability_counter(Call& c);
int m_is_under_effects_of_ability(Call& c);
int m_are_engines_online(Call& c);
int m_get_bone_position(Call& c);
int m_type_is_affected_by_missile_shield(Call& c);
int m_get_all_planets(Call& c);
int m_position_get_xyz(Call& c);
int m_true(Call& c);
int m_block_is_finished(Call& c);
int m_block_result(Call& c);
int m_get_position(Call& c);
int m_get_distance(Call& c);
int m_get_name(Call& c);
int m_get_hull(Call& c);
int m_get_shield(Call& c);
int m_is_category(Call& c);
int m_has_property(Call& c);
int m_get_game_scoring_type(Call& c);
int m_get_parent_object(Call& c);
int m_get_planet_location(Call& c);
int m_get_hint(Call& c);
int m_is_selectable(Call& c);
int m_is_transport(Call& c);
int m_can_move(Call& c);
int m_get_contained_object_count(Call& c);
int m_contains_object_type(Call& c);
int m_has_active_orders(Call& c);
int m_get_attack_target(Call& c);
int m_has_attack_target(Call& c);
int m_has_ability(Call& c);
int m_is_ability_ready(Call& c);
int m_is_ability_active(Call& c);
int m_is_ability_autofire(Call& c);
int m_set_single_ability_autofire(Call& c);
int m_activate_ability(Call& c);
int m_move_to(Call& c);
int m_attack_move(Call& c);
int m_attack_target(Call& c);
int m_guard_target(Call& c);
int m_stop(Call& c);
int m_turn_to_face(Call& c);
int m_hyperspace_away(Call& c);
int m_cancel_hyperspace(Call& c);
int m_garrison(Call& c);
int m_leave_garrison(Call& c);
int m_sell(Call& c);
int m_despawn(Call& c);
int m_take_damage(Call& c);
int m_teleport(Call& c);
int m_teleport_and_face(Call& c);
int m_face_immediate(Call& c);
int m_change_owner(Call& c);
int m_mark_parent_mode_object_for_death(Call& c);
int m_make_invulnerable(Call& c);
int m_set_cannot_be_killed(Call& c);
int m_prevent_all_fire(Call& c);
int m_prevent_opportunity_fire(Call& c);
int m_prevent_ai_usage(Call& c);
int m_suspend_locomotor(Call& c);
int m_set_in_limbo(Call& c);
int m_set_garrison_spawn(Call& c);
int m_set_check_contested_space(Call& c);
int m_disable_capture(Call& c);
int m_set_selectable(Call& c);
int m_hide(Call& c);
int m_highlight(Call& c);
int m_highlight_small(Call& c);
int m_override_max_speed(Call& c);
int m_set_importance(Call& c);
int m_set_targeting_priorities(Call& c);
int m_lock_current_orders(Call& c);
int m_unlock_current_orders(Call& c);
int m_play_animation(Call& c);
int m_type_combat_rating(Call& c);
int m_type_tech_level(Call& c);
int m_type_build_cost(Call& c);
int m_type_score_cost(Call& c);
int m_type_tactical_build_cost(Call& c);
int m_type_max_range(Call& c);
int m_type_min_range(Call& c);
int m_type_is_hero(Call& c);
int m_type_base_level(Call& c);

}  // namespace object_bindings

}  // namespace alamo::lua
