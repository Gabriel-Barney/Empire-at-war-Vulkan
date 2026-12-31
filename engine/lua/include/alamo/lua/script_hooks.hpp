#pragma once
// #825: the host hooks of the script bindings, grouped by domain (before: TacticalScriptHooks, script_gaps.hpp, and
// RemainingScriptHooks, script_remaining.hpp, named after the milestones that added them). A host fills one ScriptHooks
// and points ObjectBridge::script_hooks at it; the bindings read the hooks through it. Every hook is a nullable
// std::function: unset, the binding takes the fallback its comment states. The binding ledger (bridge_hooks.inc,
// engine/lua/tools/gen_bindings.py) lists every hook by its domain struct ("ScriptCombatHooks.energy").
#include <cstdint>
#include <functional>
#include <vector>

#include "alamo/objects/object_store.hpp"

namespace alamo::lua {

class CinematicTransports;  // script_gaps.hpp
struct FogScriptHooks;       // fog_bridge.hpp

// special weapons: Fire_Special_Weapon and its readiness / targeting, the space station's special-weapon hard
// point, the tactical superweapon (legacy docs/re/SCRIPT_GAPS.md §1.1, §1.2, §1.6)
struct ScriptWeaponHooks {
    // Readiness of the object's special-weapon data pack (obj +0x158): 0..1 ("ready" = 1); < 0 = no pack.
    std::function<float(objects::ObjectHandle weapon)> weapon_readiness;
    // Begin targeting (0x491b40): toggles the targeting flag; false = failed (already targeting / another weapon of
    // the owner targeting in space).
    std::function<bool(objects::ObjectHandle weapon)> begin_targeting;
    // Fire at an object (0x491cd0, with its own checks: ready, not allied, valid category, not self). True = fired.
    std::function<bool(objects::ObjectHandle weapon, objects::ObjectHandle target)> fire_at_object;
    // Fire a lobbing superweapon at a position (0x4ea3f0: base power, recharge restart). True = fired.
    std::function<bool(objects::ObjectHandle weapon, Vec3 position)> fire_lobbing_at;
    // SpecialWeaponsAllowed (0x527620) for a player of the mode: battle planet destroyed -> false; skirmish -> the
    // Enable_Special_Weapons modifier; campaign -> true. Unset: true.
    std::function<bool(int32_t player)> special_weapons_allowed;
    // Space station (DUMMY_STAR_BASE): readiness of its special-weapon hard point (0x385c00; < 0 = no such hard
    // point) and the can-fire test + target assignment (0x386220 range / arc / fog / protection, 0x3822e0).
    std::function<float(objects::ObjectHandle station)> station_readiness;
    std::function<bool(objects::ObjectHandle station, objects::ObjectHandle target, int32_t player)> station_fire;
    std::function<int32_t(objects::ObjectHandle tsw)> tsw_state;  // data pack +0x20; < 0 = unknown
    std::function<bool(objects::ObjectHandle tsw)> tsw_fire;       // 0x42a200 (planet / state / target checks inside)
};

// movement: Divert, the engines, teleports and facings, the movement lock, hyperspace in and out, the retreat
// increment (§2.2, §2.3, §3.4)
struct ScriptMovementHooks {
    // The locomotor engines flag (+0xd0): 1 online, 0 disabled (destroyed engines or a timed disable); < 0 = no
    // locomotor data (the binding then answers "online" unless the S9 engine hard points say otherwise).
    std::function<int32_t(objects::ObjectHandle unit)> engines_online;
    // Teleport (Start_Cinematic_Space_Retreat line-up, 0x3a8f90): store + movement + trees. Unset: store only.
    std::function<void(objects::ObjectHandle unit, Vec3 position, Vec3 facing)> teleport;
    // storyb t11 (STORYB_T17_HIDDEN_UNITS §5): Face_Immediate's orientation snap on the battle (store + combat + the
    // movement heading; orders and paths kept). Unset: the store facing only.
    std::function<void(objects::ObjectHandle unit, Vec3 facing)> face_immediate;
    // cu8l t02 (CU8K_T02_T06_RE §3 rule 6): Lock_Current_Orders took the movement lock counter 0 -> 1 on `unit` (0x3a8e50's
    // first lock: the split from its formation or the adopt, at most one synced draw). Unset: no draw.
    std::function<void(objects::ObjectHandle unit)> movement_first_lock;
    // Locomotor vtable +0x2a8: hyperspace out after `delay_frames` (sets the in-end-cinematic flag obj +0x3c9), with
    // its keep_parent_link flag (L1 final, L1_S4_REMAINING §3.4): Hyperspace_Away([bool = true]) -> (unit, 0, bool);
    // Start_Cinematic_Space_Retreat -> (unit, delay, false). False = not such a unit. Unset: Hyperspace_Away keeps its
    // Lua order on the direct path; the space retreat line-up happens, nobody jumps (logged).
    std::function<bool(objects::ObjectHandle unit, int32_t delay_frames, bool keep_parent_link)> hyperspace_out_link;
    std::function<bool(objects::ObjectHandle unit)> cancel_hyperspace;
    std::function<bool(objects::ObjectHandle unit)> cinematic_arrival;
    std::function<bool(objects::ObjectHandle unit, int32_t delay_frames)> cinematic_hyperspace_in;
    // Resume_Hyperspace_In() (0x543570) clears the reinforcement hyperspace hold 0x140b27d5f (LINK_TACTICAL
    // P9 == 2, L1_S4_REMAINING §3.4). Unset: only the presentation event is recorded.
    std::function<void()> resume_hyperspace_in;
    // The player's faction Space_Retreat_Unit_Increment_Wait_Frames (+0x20c0). Unset: 0 [port].
    std::function<int32_t(int32_t player)> retreat_increment_frames;
    // PlayerWrapper.Retreat in a battle (0x603de0): the retreat coordinator's answer, 1 accepted, 0 refused, < 0 no
    // coordinator. [port] Unset (the AI VMs): refused without stopping the script.
    std::function<int32_t(int32_t player)> request_retreat;
    // The binding keeps the diversion flag (move flag 0x40) itself: Divert issues a plain move through move_to and
    // records the goal move_goal reports right after; Is_On_Diversion = that goal is still the unit's current goal.
    // move_to: a position move of one unit (type 1, mask 0x3f) -> accepted. Unset: Divert answers false.
    // A host that queues the move sets the unit's diversion to Pending itself, and to Active with the goal, or None, once
    // it has applied the order.
    std::function<bool(objects::ObjectHandle unit, Vec3 position)> move_to;
    // The unit's current (last) move goal: false when it has none (idle / arrived).
    std::function<bool(objects::ObjectHandle unit, Vec3& goal)> move_goal;
};

// combat: hero clashes, garrison fire, projectiles and weapon switching, energy, damage tracking, the final blow,
// AI power
struct ScriptCombatHooks {
    // s78n t06 (HERO_CLASH §3.2 / §3.8): the unit is in a hero clash (obj +0x3b4): its movement orders are locked by the
    // clash (detail::movement_locked) and Unlock_Current_Orders refuses ("...is locked by a hero clash.  Cannot unlock.").
    // Unset: no hero clashes.
    std::function<bool(objects::ObjectHandle unit)> in_hero_clash;
    // s78n t06 review (A1_READINGS §28.9 item 4): the clash's share of the unit's movement lock is held (unset: in_hero_clash
    // answers), and its release: Unlock_Current_Orders through a land TEAM object decrements each locked member's lock
    // counter, so a duelling member's clash share goes (its +0x3b4 stays set); true when a share was released. Unset:
    // nothing to release.
    std::function<bool(objects::ObjectHandle unit)> hero_clash_locked;
    std::function<bool(objects::ObjectHandle unit)> release_hero_clash_lock;
    // Can_Garrison_Fire of a holder. Unset: the type's Property_Flags GarrisonCanFire (legacy docs/re/OBJECT_TYPES.md 9.1.2) [port].
    std::function<bool(objects::ObjectHandle holder)> can_garrison_fire;
    // (Enable_Behavior needs no hook: it drives the store's behaviour disable counter directly, §2.6.)
    // (Set_Targeting_Stickiness_Time_Threshold needs no hook: it writes the battle's CombatSystem through
    // ObjectBridge::abilities (set_stickiness_override, TD +0x158); Set_Prefer_Ground_Over_Space writes the player
    // world's GalacticSim (set_prefer_ground_over_space), read by the galactic AI's auto-land. legacy docs/re/CU8F_T04_T06_RE.md.)
    // Every projectile type the unit can fire (weapon and hard points, the combat system's order). Unset: the data
    // fallback [port] = the type's Projectile_Types (hard point data is not in GameObjectTypes).
    std::function<std::vector<objects::TypeIndex>(objects::ObjectHandle unit)> projectile_types;
    // Current projectile type (kNone = unknown -> the first of the list above).
    std::function<objects::TypeIndex(objects::ObjectHandle unit)> current_projectile;
    // aitac t06 (AI_TACTICAL §8.1): Should_Switch_Weapons(target): 0 false, 1 true, -1 no value; a null `target` asks the
    // before-the-arguments test (0: fewer than two Projectile_Types entries -> false; 2: go on). Unset: false [port].
    std::function<int32_t(objects::ObjectHandle unit, objects::ObjectHandle target)> should_switch_weapons;
    // Get_Energy (§2.12: tactical only, a fraction 0..1): energy (absolute pool) divided by Energy_Capacity; < 0 = no
    // pool / unknown. Unset: 1 for a type with Energy_Capacity > 0, else 0 [port].
    std::function<float(objects::ObjectHandle unit)> energy;
    // Damage tracking (§2.4): rate (damage / s) and the time until death (s); < 0 = unknown. Unset: 0 / 1e18.
    std::function<double(objects::ObjectHandle unit)> rate_of_damage;
    std::function<double(objects::ObjectHandle unit)> time_till_dead;
    // The final-blow player id (obj +0x330, §2.4); -1 = none -> the neutral player. Unset: -1.
    std::function<int32_t(objects::ObjectHandle object)> final_blow_player;
    // The AI power-versus weight of `unit`'s type against `other`'s categories (§2.12 M_s; the WeightedTypeList table);
    // < 0 unknown -> 1 [port]. hook-optional: no host sets it yet; GameObjectWrapper.Get_AI_Power_Vs_Unit is Partial for it
    // (binding-effect in bind_script_remaining_wrappers.cpp), the task-force form asks the AI host first.
    std::function<double(objects::ObjectHandle unit, objects::ObjectHandle other)> ai_power_vs;
};

// environment: space fields, base shields, weather, the ground height, the map environments
struct ScriptEnvironmentHooks {
    // max(terrain height, water height) at x, y (Create_Cinematic_Transport). Unset: the position's own z only.
    std::function<float(float x, float y)> ground_height;
    // Set_New_Environment(int) (0x5448a0 -> mode vf25, CU8F_T03_T05_RE §2.2): the mode's active environment
    // index := clamp(index, 0, n - 1) (the battle's TacticalBattle::set_environment; land weather re-inits on its next
    // service, the renderer re-applies lighting / fog / clouds / sky / land wind). Unset: only the presentation event.
    std::function<void(int32_t index)> set_new_environment;
    // Set_Cinematic_Environment(bool) (0x5441a0, CU8G_T02_ENV_PICK_RE 5): true switches to the map's "Cinematic"
    // environment (the replaced index is remembered), false restores it (TacticalBattle::set_cinematic_environment). Unset:
    // only the presentation state.
    std::function<void(bool on)> set_cinematic_environment;
    // Unset: the data fallback [port] - objects of the mode (insertion order) whose type sets Is_Asteroid_Field
    // (asteroid; Is_Impassable_Asteroid does not count, L1_S4_REMAINING §1.6), Is_Ion_Storm or Is_Nebula and has
    // SPACE_OBSTACLE: a circle at position + Space_Obstacle_Offset with Space_Obstacle_Radius, XY distance; nearest:
    // strict <, the first wins ties.
    std::function<bool(Vec3 point, uint32_t field_mask)> point_in_field;
    std::function<objects::ObjectHandle(Vec3 point, uint32_t field_mask)> nearest_field;
    // Is_In_Nebula / _Ion_Storm / _Asteroid_Field of one object (§2.7; kind = one kField* bit, the victim-behaviour time
    // stamps): 1 / 0, -1 unknown -> the point test at the object's position. TEAM containers: the binding ORs over
    // the members (rule 1).
    std::function<int32_t(objects::ObjectHandle object, uint32_t kind)> object_in_field;
    // Are_On_Opposite_Sides_Of_Shield (L1_S4_REMAINING §1.2; land mode only): player = -1 when not given. Unset:
    // false (no base shield system). The 4-argument form's bool ("shield friendly to player") goes to
    // opposite_sides_of_shield4 when set, else it is ignored.
    std::function<bool(Vec3 a, Vec3 b, int32_t player)> opposite_sides_of_shield;
    std::function<bool(Vec3 a, Vec3 b, int32_t player, bool friendly)> opposite_sides_of_shield4;
    // Force_Weather(): one phase advance (§3.2). Unset: SCRIPT WARNING, nothing happens.
    std::function<bool()> force_weather;
};

// build pads: Build and the pad contents and lock (§2.2, §3.6)
struct ScriptBuildPadHooks {
    // GameObjectWrapper.Build(type, check_rules) on a pad: 1 started, 0 refused by the game rules (check_rules only),
    // -1 start failed. Unset: the binding's own start build [port] (rules check, the UC type created at the pad,
    // recorded as the pad's contents; construction is not serviced).
    std::function<int(objects::ObjectHandle pad, objects::TypeIndex type, bool check_rules)> build;
    // The built object, else the under-construction object of a pad. Unset: the binding's record, else the pad's
    // first live attached child / store content [port], else nothing.
    std::function<objects::ObjectHandle(objects::ObjectHandle pad)> build_pad_contents;
    // Lock_Build_Pad_Contents(lock): the host's pad state. The flag is always kept in the family state too.
    std::function<void(objects::ObjectHandle pad, bool lock)> lock_build_pad;
};

// land strikes: orbital bombardment and bombing runs (§3.7, §3.8)
struct ScriptStrikeHooks {
    // Orbital bombardment / bombing run of a land task force's player at a position (no AI host answer). Unset: false.
    std::function<bool(int32_t player, Vec3 position)> orbital_bombardment;
    std::function<bool(int32_t player, Vec3 position)> bombing_run;
    // The land strike managers (§3.7 / §3.8): availability (Bombing_Run's warning choice; the AI perception tokens
    // IsBombingRunAvailable / IsOrbitalBombardmentAvailable), the BombingBlockStatus of a started run (IsFinished = no
    // bomber left, Result = undamaged / total) and the PlayerWrapper switches (Disable_Bombing_Run,
    // Disable_Orbital_Bombardment, Remove_Orbital_Bombardment; the players world keeps its flags as well).
    std::function<bool(int32_t player)> bombing_run_available;
    std::function<bool(int32_t player)> bombardment_available;
    std::function<bool(int32_t player)> bombing_run_finished;
    std::function<float(int32_t player)> bombing_run_result;
    std::function<void(int32_t player, bool disabled)> set_bombing_run_disabled;
    std::function<void(int32_t player, bool disabled)> set_bombardment_disabled;
    std::function<void(int32_t player, bool removed)> remove_bombardment;
};

// galactic: sliceable techs, obsolete types, the battle planet's corruption
struct ScriptGalacticHooks {
    // (Force_Test_Space_Conflict needs no hook: it runs the arrival test on the players family's GalacticSim
    // and its conflict hooks.)
    // Give_Random_Sliceable_Tech(player) -> the chosen type (kNone = none). Unset: §2.9 on the players world.
    // hook-optional: the binding's own §2.9 path on the players world is the rule.
    std::function<objects::TypeIndex(int32_t player)> give_random_sliceable_tech;
    // GameObjectTypeWrapper.Is_Obsolete(player). Unset: the player's obsolete list (players.hpp LuaPlayerState).
    // hook-optional: the binding reads the galactic sim's locked list itself (STRATEGIC_GAPS §5.1).
    std::function<bool(objects::TypeIndex type, int32_t player)> type_obsolete;
    // Get_Bribe_Cost (§2.8): the battle planet of the parent galactic mode: -1 none (the base cost), 0 uncorrupted,
    // 1 corrupted. Unset: -1.
    std::function<int(void)> battle_planet_corruption;
};

// The mode's whole hook set: every domain above (a binding reads `hooks->energy` whichever domain declares it) and the
// two host-owned objects the bindings drive.
struct ScriptHooks : ScriptWeaponHooks, ScriptMovementHooks, ScriptCombatHooks, ScriptEnvironmentHooks, ScriptBuildPadHooks,
                     ScriptStrikeHooks, ScriptGalacticHooks {
    // Cinematic landing state machines (the host services them every frame). Null: transports are created, their
    // landing parameters are not kept.
    CinematicTransports* transports = nullptr;
    FogScriptHooks* fog = nullptr;  // null: FogOfWar.* answer "Command only valid in a tactical game"
};

}  // namespace alamo::lua
