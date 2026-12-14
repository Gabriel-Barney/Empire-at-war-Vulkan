#pragma once
#include <algorithm>
#include <array>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/core/bytes.hpp"
#include "alamo/core/ascii.hpp"
#include "alamo/core/dmath.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/core/sim_rng.hpp"
#include "alamo/lua/ai_bridge.hpp"
#include "alamo/lua/ai_tactical_bridge.hpp"
#include "alamo/lua/object_bridge.hpp"
#include "alamo/lua/script_gaps.hpp"
#include "alamo/lua/script_remaining.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "vm_internal.hpp"

#if ALAMO_LUA_HAVE_ABILITIES
#include "alamo/tactical/abilities/ability_system.hpp"  // the battle's CombatSystem
#endif
#if ALAMO_LUA_PLAYERS
#include "alamo/galactic/campaign.hpp"
#include "alamo/lua/players.hpp"
#endif

namespace alamo::lua {

using detail::Call;
using detail::Ud;
using objects::ObjectHandle;
using objects::ObjectId;
using objects::TypeIndex;

namespace remaining_bindings {

using detail::push_nil;  // vm_internal.hpp
using detail::push_bool;  // vm_internal.hpp
using detail::is_bool;  // vm_internal.hpp
using detail::cls_position;
using detail::cls_target;
using detail::is_task_force_class;
using detail::position_of;
using detail::push_position;
using detail::PosArg;  // vm_internal.hpp
using detail::position_arg;
using detail::ai_arg;  // any wrapper argument -> AiArg (bind_ai.cpp's rule)
using detail::call_object_method;  // vm_internal.hpp; defined in bind_script_remaining.cpp (shared with bind_ai.cpp)

struct FieldHit {
    ObjectHandle h;
    Vec3 centre{};
    float radius = 0.0f;
    uint32_t kind = 0;
};

int push_num(Call& c, double d);
bool to_bool(const Call& c, int i);
ObjectBridge* bridge(Call& c);
ScriptHooks* hooks(Call& c);
AiScriptHost* ai(Call& c);
int32_t script_id(lua_State* L);
objects::ObjectStore* store(Call& c);
const objects::GameObjectTypes* types(Call& c);
ObjectHandle self_object(Call& c);
SimRng* synced(Call& c);
bool valid_type(Call& c, TypeIndex t);
std::string_view type_name(Call& c, TypeIndex t);
std::string object_name(Call& c, ObjectHandle h);
TypeIndex type_arg(Call& c, int i, std::string& name);
int push_type(Call& c, TypeIndex t);
int push_object(Call& c, ObjectHandle h);
ObjectHandle object_or_target(Call& c, const AiArg& a);
double dist_sq(Vec3 a, Vec3 b);
RemainingObjectState* edit_state(Call& c, ObjectId id);
int push_finished_block(Call& c);
int push_ai_status(Call& c, int32_t status);
bool point_in_field(Call& c, Vec3 p, uint32_t mask);

double type_power(Call& c, ObjectHandle u);
double power_weight(Call& c, ObjectHandle u, ObjectHandle other);
void set_stickiness(Call& c, ObjectHandle u, float seconds);

int m_build(Call& c);
int m_can_garrison_fire(Call& c);
int m_divert(Call& c);
int m_is_on_diversion(Call& c);
int m_enable_behavior(Call& c);
int m_enable_dynamic_lod(Call& c);
int m_explore_area(Call& c);
int m_force_test_space_conflict(Call& c);
int m_get_ai_power_vs_unit(Call& c);
int m_get_affiliated_indigenous_type(Call& c);
int m_get_all_projectile_types(Call& c);
int m_get_current_projectile_type(Call& c);
int m_get_build_pad_contents(Call& c);
int m_lock_build_pad_contents(Call& c);
int m_get_energy(Call& c);
int m_get_final_blow_player(Call& c);
int m_get_rate_of_damage_taken(Call& c);
int m_get_time_till_dead(Call& c);
int m_is_in_asteroid_field(Call& c);
int m_is_in_ion_storm(Call& c);
int m_is_in_nebula(Call& c);
int m_release(Call& c);
int m_set_prefer_ground_over_space(Call& c);
int m_set_targeting_stickiness(Call& c);
int m_type_get_bribe_cost(Call& c);
int m_type_is_obsolete(Call& c);
int m_get_gamespy_stats_player_id(Call& c);
int m_give_random_sliceable_tech(Call& c);

}  // namespace remaining_bindings

}  // namespace alamo::lua
