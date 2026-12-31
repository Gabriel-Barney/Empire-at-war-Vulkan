#pragma once
#include <cstdint>
#include <map>
#include <vector>

#include "alamo/tactical/movement/common.hpp"
#include "alamo/tactical/movement/constants.hpp"
#include "alamo/tactical/movement/passability.hpp"

namespace alamo::tactical::movement {

struct MovementConfig {
    MoveMode mode = MoveMode::Land;
    MovementConstants constants;
    MovementClassTable classes;
    // #648 (#482 slice 1): an air-led land attack formation (formation type 2) takes 0x417520's type-2 goal at the re-plans
    // that follow the order (attack_plan, reason >= 2). #905: on by default - 0x4192b0's re-path calls 0x417520(..., 2)
    // whatever the formation type (legacy docs/re/FIGHTER_FLYING.md §4.11 E [H]), and with the strafing run (a flyer's stop
    // keeps its speed) flying formations re-path at their updates, so retail reaches it. Off: an air lead keeps the plain
    // move the slot loop gave (the behaviour before #648; unit tests compare the two).
    bool air_formation_approach = true;
    // [port] Space steering mode (--space-steering, tier 3, CHANGES per-seed outcomes): replaces retail's space-time
    // A* retry chain with 2D static/threat navgrid routing + parallel turn-clamped, layer-filtered ORCA/RVO avoidance.
    bool space_steering = false;
    // Steering starts with this many ships on the field, fighters not counted, and ends below three quarters of it; the
    // others fly retail's planner. 0 = always steering.
    uint32_t space_steering_ships = 0;
    // [port] #1605: constrain close passes of ships in scripted menu battles.
    bool space_demo = false;
};

// #649 (#482 slice 2): 0x417520's speed fit for the type-2 plan request (read 2026-11-26 [H] structure). The lead at `pos`
// heading `yaw_deg`, moving at `speed`, plans to `goal` at `cruise` (units / frame) with turn rate `turn_rate` (degrees /
// frame) and acceleration `accel` (units / frame^2). Returns the plan speed: `cruise` when nothing fits, else lower.
struct SpeedFit {
    V2 pos, goal;
    float yaw_deg = 0.0f, speed = 0.0f, cruise = 0.0f, turn_rate = 0.0f, accel = 0.0f;
    bool team = false;  // the lead has a TEAM behaviour (0x16): no turn-circle test
    bool facing = false;  // a final facing is required: no turn-circle test, three times the room to turn
};
float speed_fit(const SpeedFit& in);

// s78n t25.2 (MOVEMENT §4.3.2 items 1, 2, 6 and 7): one unit of a land attack order. range = its raw attack range
// (0x3749d0); engage = item 1's engagement range (range + min(hx, hy) of the target's extents; guard: min(that, 150));
// in_range = TARGETING slots 44 / 45 at order time (in max range and not inside min range: the host's range answer);
// melee = the melee test 0x372210 (§4.2 item 6). s78o: targeting = the member has TARGETING (a weapon range or a
// grenade arc, the host's answer): the fire trim tests only such members (0x410e90 skips the others, also the guard
// trim's |p - C| <= Land_Guard_Range term); a unit with no entry counts as having it.
struct LandAttackUnit {
    ObjectId id = 0;
    float range = 0.0f;
    float engage = 0.0f;
    bool in_range = false;
    bool melee = false;
    bool targeting = true;
};
// the object block (kind 3) of a land attack order. target -1 = no block (a plain move).
struct LandAttack {
    ObjectId target = -1;
    V2 c;                    // C = the target's goal point (0x583150: its position, or its hard point)
    float cz = 0.0f;         // C's height (the solo rule's 3-D distance)
    V2 g;                    // G = C after the host's staging 0x40e260 (equal to C when not staged)
    float t_hx = 0.0f, t_hy = 0.0f;  // the target's footprint half extents (0x396850): r_T = sqrt(hx^2 + hy^2)
    bool guard = false;      // a guard block (the guard L rule, the guard trim, no item-6 stop, no solo rule)
    // cmb1 t05 (BKR1 Q7 (a) [H], 0x410e90): the guarded object has LAND_OBSTACLE (obj +0x346) and its radius 0x397780(T):
    // only then the guard range is Land_Guard_Range + that radius and the trim starts at max(0, L - range) (else at L)
    bool guard_obstacle = false;
    float t_radius = 0.0f;
    bool trim = true;        // 0x410e90's gate: T not fogged for the first member's owner, not stealthed (host)
    bool replan = false;     // a re-plan (0x410a60 / 0x4192b0): no split, no slot test, the slots and formations kept
    // s78n t26 review round 3 (FIGHTER_FLYING §4.11 E / C 4 [H]): 0x40edd0's fog and stealth terms - T hidden for the
    // first unit's owner (FOW_Object_Hidden, force 1) or stealthed and the first unit's type without Target_Stealth_Units
    // (host). c is then false: no "every member can fire" stop (item 6).
    bool unseen = false;
    // s78n t26 review round 3 (FIGHTER_FLYING §4.11 G 5 [H]): a re-path of a moving formation (0x4192b0 step 4, not the
    // arrived re-plan 0x410a60) on a non-guard block - a member in range (LandAttackUnit::in_range) that is not moving
    // (no goal, speed 0) keeps its own path: no new goal, its slot kept.
    bool repath = false;
    std::vector<LandAttackUnit> units;  // one entry per order unit (looked up by id)
};

struct MoveOrder {
    std::vector<ObjectId> units;  // selection order
    V2 destination;
    float facing_deg = kNoFacing;
    uint8_t flags = 0;            // kMoveFlag* below (the MoveToPosition event's u8 flags, copied unchanged)
    float threat_threshold = kThreatOff;  // REMAINING_GAPS §4.2: threshold T (off = 1e18)
    // MOVEMENT §6.1 / §6.2: the MoveToPosition "switch locomotor" bit - multi-locomotor units swap to their secondary
    // locomotor before the move (MovementSystem::use_secondary_locomotor); others ignore it.
    bool switch_locomotor = false;
    // S7 t37 / s78f t02 (A1_READINGS §33.4.1, FIGHTER_FLYING §4.11): an object goal (block kind 3); -1 = a position
    // order (kind 1). Space only: each fighter formation the order reaches (a squadron, or a fighter without one) gets a
    // new block stack holding the order's block (FighterFormation), run by the tick. Others ignore it.
    ObjectId goal_object = -1;
    // s78f t02 (MOVEMENT §6.2 waypoint-queue move 0x2a8240 -> coordinator vf +0x30 -> 0x420f70): space fighters whose
    // formation exists append the order's block to it (inserted at the bottom with flag 0x04; FIGHTER_FLYING §4.11 B 1)
    // instead of moving now; the order's other units (and fighters without a formation) move as a plain order.
    bool waypoint = false;
    // s78k t01 (MOVEMENT §6.1 block +0x44 / +0x5c, §3.5.1): the final facing (yaw, degrees) the path's last waypoint
    // carries; kNoFacing = none (+0x5c clear). Land Walk units turn to it on arrival when more than 10 degrees off (rate
    // limited, see tick_land). Not `facing_deg` (the +0x18 formation facing), which never makes a final turn.
    float final_facing_deg = kNoFacing;
    // s78n t20 (MOVEMENT §4.3.1 item 2): the order has an object goal (block kind 3), which retail sends to the attack-arc
    // slot test 0x438c10 instead of the destination check 0x439360; the land destination check and the single-member
    // shortcut are skipped. Land attack blocks carry `attack` below, where the slot test is modelled; the host sets this
    // for its other object goals: moves with a goal_object (Move_To an object, a hangar guard move, an ability's target
    // move), the AI's object-block moves and formation follows, and space attack approaches (the garrison approach is a
    // plain move). mov2 t06 (MOVEMENT §4.2 step 2 [H]): the composition pass still zone-validates the destination per
    // seed (0x50f480, unless kMoveFlagSkipValidation); a failure ends the pass, the validated point is not used.
    bool skip_destination_check = false;
    // #1407: start the free-spot search at radius zero (0x59caa0).
    bool search_from_goal = false;
    // #1776, #2217: the ships of a space attack. The ships of a layer stop side by side around their `aim`
    // (place_space_attack); one without a place on an arc flies to its own point. `attack_target` = where the target is now.
    struct SpaceAttacker {
        V2 point;
        V2 aim;                  // where the target will be: the same for a layer's ships
        float stand_off = 0.0f;  // the distance it attacks from
        float nearest = 0.0f;    // its minimum attack distance
    };
    std::map<ObjectId, SpaceAttacker> attackers;
    V2 attack_target;
    std::vector<ObjectId> holding;  // ships of the attack that keep their place
    // #2268: a running attack is planned again (0x5d55f0). Its ships are not paced: retail hands 0x5d4730 a speed where a
    // first order hands it the longest way's time.
    bool attack_again = false;
    // s78n t25.2 (MOVEMENT §4.3.2): the land attack block. With attack.target >= 0 (land) the order is an object goal:
    // no destination check and no single-member shortcut (as skip_destination_check), the attack slots 0x438c10 at a new
    // order and the attack plan (item 6 stop, slot leg, fire trim) per formation. Space ignores it.
    LandAttack attack;
    // [port: Gabriel 2026-11-13, fleet cohesion] Not in retail (retail moves every space ship with a role as its own
    // formation at its own speed, MOVEMENT §4.6.4). Space only: true caps every non-fighter ship of the order at the
    // order's slowest non-fighter max speed (Unit cohesion speed), so the fleet keeps its spacing while it flies. False
    // (every AI / Lua / script move, and a player with loose cohesion) is retail behaviour. Land ignores it (land group
    // moves already share the slowest member's speed).
    bool cohesion_tight = false;
};
// Movement flag bits (legacy docs/re/P1_DOUBLE_CLICK_MOVE.md §3.3; corrects MOVEMENT.md §6.1: 0x01 is attack-move, 0x02 guard-move).
// UI moves send 0x04 | modifiers (0x84 for a double-click); AI / Lua moves send 0.
// 0x01 / 0x02 select the response chase range (Attack_Move_Response_Range / Guard_Chase_Range, else Idle_Chase_Range,
// 0x4160a0 / 0x4165f0); in this module the fighter formations read them (FIGHTER_FLYING §4.11). 0x04 player order: the
// fighter formations' arrival pop and step 5 read it (the waypoint append adds it).
inline constexpr int32_t kFormationFps = 30;  // FPS of the FormationClass ctor draw int(1, FPS)
// UnitView::start_frame of a unit whose order waits for its formation (the next coordinator_update).
inline constexpr uint32_t kStartPending = 0xFFFFFFFFu;
inline constexpr uint8_t kMoveFlagAttackMove = 0x01;
inline constexpr uint8_t kMoveFlagGuardMove = 0x02;
inline constexpr uint8_t kMoveFlagPlayerOrder = 0x04;
inline constexpr uint8_t kMoveFlagQueue = 0x08;
inline constexpr uint8_t kMoveFlagSkipValidation = 0x20;
// Double-click "fast" move (land only; space ignores it): formation recruitment rejects a candidate whose speed ratio
// to the seed exceeds DoubleClickMoveMaxSpeedRatio (0x43c1b0), and LargeHover formations are indexed fastest-first
// instead of front-to-back (0x439360).
inline constexpr uint8_t kMoveFlagDoubleClick = 0x80;

// OI tactical: one crush this tick (§5.5). The host applies kCrushDamage of the crusher type's Squash_Damage_Type
// from the crusher to the victim (combat Take_Damage) and removes the victim on death.
struct CrushEvent {
    ObjectId crusher = 0;
    ObjectId victim = 0;
};

struct MovementStats {
    uint32_t paths_planned = 0, path_failures = 0, replans = 0;
    uint32_t collision_checks = 0, dynamic_repaths = 0, quota_deferrals = 0, early_arrivals = 0;
    uint32_t blocked_steps = 0, space_fallbacks = 0;
    uint32_t collisions_created = 0, collisions_cancelled = 0, collisions_resolved = 0;  // S7 collision layer
    // S8 t09 (PR #19 review): jetpack 0x13 frames whose follower step left position and orientation unchanged (the
    // §3.1.1 drop to 0x16, possibly in the air). Expected 0 for planned flights (the planner makes no zero-length steps).
    uint32_t jetpack_still_frames = 0;
    // a1k t03 (A1_READINGS §40): pushes started (a spot found and a path to it) and push attempts with no spot / path.
    uint32_t pushes = 0, push_failures = 0;
    // s78n t24 (MOVEMENT §5.4.7): TerrainCollision records made (failed walk steps), detours pushed by their decisions, and
    // units stopped - their own position impassable (decision step 4, or a waiting record's service), Path Around with
    // no base path (no order / formation record on the stack, or past its last waypoint), Path Around failed otherwise.
    // `replans` above stays 0 on land (the blocked-frames re-plan is gone).
    uint32_t terrain_records = 0, terrain_detours = 0, terrain_stops_cell = 0, terrain_stops_nobase = 0, terrain_stops_failed = 0;
    // s78n t25.2 (MOVEMENT §4.3.2): land attack orders (new / re-plans); formations given a slot, in L without one (all six
    // tries failed or no reference path; *_cell: the target's cell is not enterable for the lead), not in L (every member
    // in range); plans stopped by "every member can fire" (item 6); fire trims (to the first node; the summed cut length
    // L - keep); slot legs taken / refused (dot <= 0 or the second path failed).
    uint32_t attack_orders = 0, attack_replans = 0, attack_slotted = 0, attack_unslotted = 0, attack_unslotted_cell = 0;
    uint32_t attack_in_range = 0, attack_stops = 0, attack_trims = 0, attack_trims_first = 0, attack_legs = 0, attack_leg_refused = 0;
    float attack_trim_sum = 0.0f;
    uint32_t air_formation_goals = 0;  // #648: type-2 formation goals set at a re-plan (flag on)
    uint32_t air_speed_fits = 0;       // #649: type-2 re-plans whose speed fit lowered the plan speed
    // s78n t26.3 (MOVEMENT §3.5.2 D): the corner-speed pass's corners written with fraction 0 / with a fraction in (0, 1),
    // and its probe step-downs (v /= 1.5).
    uint32_t corner_zero = 0, corner_slowed = 0, corner_stepdowns = 0;
    // mov3 t05 (CornerPassStats): corner_zero split - at corner 0, and by cause (corridor alone, line test, below f_min)
    uint32_t corner_zero_first = 0, corner_zero_corridor = 0, corner_zero_line = 0, corner_zero_fmin = 0;
    // s78n t26.4 (MOVEMENT §3.5.2 C): Walk move steps - End Move coast steps (C.4), 0x15 restarts away from the end, waypoints
    // skipped by tau = 0 (C.9) and by a degenerate segment (C.8).
    uint32_t walk_coasts = 0, walk_restarts = 0, walk_tau_skips = 0, walk_degen_skips = 0;
    // s78p: formation paths built for land formations of 2+ (move orders and attack plans), formation paths that
    // failed (the members then plan singly), members given a lane, and plans that took the lane as the path.
    uint32_t formation_paths = 0, formation_path_failures = 0, lanes_set = 0, lanes_taken = 0;
};

}  // namespace alamo::tactical::movement
