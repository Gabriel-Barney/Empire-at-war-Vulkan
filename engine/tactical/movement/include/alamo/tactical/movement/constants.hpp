// GameConstants used by movement (vanilla FoC values, docs/re/MOVEMENT.md §1.7, §2.7, §4.5).
// from_game_constants() overrides them from a loaded GameConstants.xml (mods).
#pragma once
#include <cstdint>

namespace alamo::data {
struct GameConstants;
}

namespace alamo::tactical::movement {

struct MovementConstants {
    // Land (§1.5-1.7)
    uint32_t dynamic_land_complexity_quota = 100;
    uint32_t dynamic_land_quota_reset_interval = 5;
    uint32_t dynamic_avoidance_rectangle_bound = 3;
    float dynamic_obstacle_overlap_penalty = 15.0f;
    float land_destination_proximity = 60.0f;
    float land_temporary_destination_proximity = 20.0f;
    int32_t max_move_frame_delay = 6;
    float close_enough_angle_for_move_start = 180.0f;
    uint32_t frames_per_collision_check = 4;
    float moving_vs_moving_look_ahead_time = 1.5f;  // seconds (x 30 frames)
    // mov1 t04 (BKR1_RE_ANSWERS Q5 [H]): the position approximation 0x505fe0 - look-ahead L = max(MinLandPredictionDistance,
    // 30 x max(the type's MovementPredictionInterval, LandPredictionTimeInterval) x max speed), rebuilt every
    // FramesPerPositionApproximationRebuild frames per unit (not in the FoC XML: the exe default 8)
    float land_prediction_time_interval = 2.0f;  // seconds
    float min_land_prediction_distance = 60.0f;
    uint32_t frames_per_position_approximation_rebuild = 8;
    float minimum_stopped_vs_stopped_overlap = 0.15f;
    // Space (§2.7)
    uint32_t space_pathfind_max_expansions = 3500;
    uint32_t space_pathing_tries = 6;
    float space_failure_max_expansions_coefficient = 1.7f;
    float space_failure_rotation_increment = 0.5f;
    float space_failure_forward_increment = 0.5f;
    float space_failure_distance_cutoff_coefficient = 0.25f;
    float current_path_cost_coefficient_space = 0.66f;
    float min_obstacle_cost_space = 15.0f;
    float min_obstacle_cost_land = 3.0f;
    uint32_t max_rotations_space = 24;
    float xy_expansion_distance_space = 300.0f;
    float xy_expansion_distance_land = 60.0f;
    float match_facing_delta_space = 10.0f;
    float occupation_radius_coefficient_space = 1.2f;
    float destination_search_radius_increment_space = 50.0f;
    float off_map_cost_penalty = 20.0f;
    float wait_operator_cost_coefficient = 0.8f;
    float wait_operator_base_frame_time = 100.0f;
    float wait_operator_speed_coefficient = 0.2f;
    float land_wait_operator_speed_coefficient = 0.65f;
    uint32_t space_pathfind_frame_delay_delta = 2;
    uint32_t space_object_tracking_tree_count = 45;
    uint32_t space_object_tracking_interval = 90;
    float turn_in_place_slowdown_corvette = 2.0f;
    float turn_in_place_slowdown_frigate = 3.0f;
    float turn_in_place_slowdown_capital = 4.0f;
    float final_facing_180_penalty = 1.5f;        // OI tactical: facing-mode heuristic (§2.1)
    float special_aligned_operator_bonus = 0.6f;  // OI tactical: tangent ops 11/12/15/16 + facing heuristic
    float threat_expansion_distance = 600.0f;     // REMAINING_GAPS §4.2: D in threat mode (ThreatExpansionDistance)
    // Formations (§4.5)
    float max_formation_area = 14.0f;
    float spread_out_spacing_coefficient = 1.8f;
    float infantry_formation_recruitment_distance = 60.0f;
    float vehicle_formation_recruitment_distance = 100.0f;
    // s78n t26 review round 2 (MOVEMENT §4.2 step 2 item 4 [H]): a candidate whose straight line to the nearest member
    // is blocked joins only when its path there is <= this x their distance
    float formation_recruit_path_ratio = 1.4f;
    float double_click_move_max_speed_ratio = 1.25f;
    // s78n t20 (MOVEMENT §4.3.1 item 4): BetweenFormationSpacing (GC +0x14ec), the margin of the destination check's
    // formation and slot rectangles; the destination query extension (GC +0x14f0, Destination_Collision_Query_Extension,
    // 60; s78n t20 batch 2: read from GameConstants).
    float between_formation_spacing = 5.0f;
    float destination_query_extension = 60.0f;
    // s78n t14 part B (FIGHTER_FLYING §7.1, MOVEMENT §3.4): Fleeing_Infantry_Speed_Bonus (GC +0x150c, read as a float; FoC 2),
    // the factor on a fleeing squad's speeds and turn rates (its container's current path is a crush-flee push, kind 7).
    float fleeing_infantry_speed_bonus = 2.0f;
    // Mode speed multipliers (§3.4)
    float land_speed_multiplier = 1.56f;
    float space_speed_multiplier = 1.2f;
    // S7 t37 (A1_READINGS §33.4.1 step 2): the cap of a guard block's follow radius R (GameConstants +0x11EC0 / +0x11EC4).
    float space_guard_range = 750.0f;
    float land_guard_range = 150.0f;
    // s78f t02 (FIGHTER_FLYING §4.11 B 1): the waypoint append's limit of queued (0x08) blocks per formation (GC +0x13f0).
    uint32_t max_waypoints_per_path = 6;
    // s78n t25.2 (MOVEMENT §4.3.2 item 2, §4.2 item 6): Base_Land_Targeting_Arc_Angle_Coefficient (GC +0x154c), the first
    // coefficient try of the attack slots; Solo_Attack_Range (GC +0x1548), the solo rule's margin; and
    // Short_Range_Attack_Formation_Coefficient (GC +0x1544): in a new, non-guard land attack order, a non-solo seed closer
    // than its engagement distance x this is short-range and recruits only units of its own exact type (§4.2 step 2
    // item 7).
    float base_land_targeting_arc_angle_coefficient = 0.2f;
    float solo_attack_range = 60.0f;
    float short_range_attack_formation_coefficient = 1.6f;
    // mcx4 t11 (MOVEMENT §4.4, 0x41dbb0 [H]): the formation side-error pull (e -+ min) / max, 0 when |e| <= min.
    float formation_minimum_side_error = 0.1f;
    float formation_maximum_side_error = 30.0f;
    // mcx4 t11 (BKR1_RE_ANSWERS Q5 [H], MOVEMENT §1.6): ApproximationForwardDistance (GC +0x14d8), the longest straight
    // step of the path approximation 0x505fe0 - the spacing of the moving-vs-stopped sweep's points (foot_path_contact).
    float approximation_forward_distance = 2.0f;
    // #713 (MCX4_T11_T12_RE_ANSWERS B4 [H]): ApproximationSmoothCosAngle (GC +0x14dc), the path approximation 0x505fe0's
    // smoothing: its points are thinned where the path bends by less than acos(value) (foot_path_contact `thin_cos`), and
    // its simulated per-step turn is at least acos(value) x (180 / pi) / 2 degrees. [port] the port's approximation is the
    // path polyline itself (no turn is simulated), so the turn floor has nothing to bound; the thinning runs only with
    // approximation_thinning set, which stays off until a golden refresh takes it (FoC: 0.9962).
    float approximation_smooth_cos_angle = 0.9962f;
    bool approximation_thinning = false;  // [port] off: the sweep keeps every approximation point (the goldens' path)
    // foot_path_contact's `thin_cos`: the value with the thinning on, else 2 (no thinning)
    float thin_cos() const { return approximation_thinning ? approximation_smooth_cos_angle : 2.0f; }
    // mcx4 t11 (BKR2_RE_ANSWERS Q8 [H], MOVEMENT §4.2 step 2 item 7 test 3): ShouldInfantryTeamsSplitAcrossFormations
    // (GC +0x149d); set, a seed with a parent team recruits nobody (its team splits across formations).
    bool should_infantry_teams_split_across_formations = true;
    // #715 (MOVEMENT §3.2.1 item 2 / §3.5.2 G, s78n t26 RE 2 [H gate]): ShouldSkipLandFormup (GC +0x149c, FoC and every
    // installed mod: true). Set, every member of a land formation starts on its lane at once (the port's plan). Clear, a
    // member of a land formation of 2+ first walks a lead-in path to its form-up point (its slot in the layout at the
    // formation path's start), and a queued order draws the start delay only for a one-member formation's member.
    bool should_skip_land_formup = true;
    // #714 (legacy MCX4_T11_T12_RE_ANSWERS B4 [H read, M meaning]): space idle drift 0x420a40. ShouldUseSpaceIdleMovement
    // (GC +0x1551) set: an arrived, idle space ship waits int(IdleMovementFrames + synced float(0, IdleMovementFrames / 2)
    // + 0.5) frames, then drifts ahead along its facing (inside the map less 300), at least SpaceIdleMovementSpeed fast
    // (GC +0x1554, the SimpleSpace speed getters' minimum). IdleMovementFrames (GC +0x155c) is also the drift distance
    // [port: 0x413100's distance was not read; IdleMovementFrames is its fallback]. FoC: false, 30, 0 (no drift).
    // Not modelled: IdleMovementFrames as the locomotor pack's idle-timer start (+0x2ac, 0x553f00; nothing in the port
    // reads that timer).
    bool should_use_space_idle_movement = false;
    float idle_movement_frames = 30.0f;
    float space_idle_movement_speed = 0.0f;
    // mcx4 t11 (MOVEMENT §2.2 obstacle test item 1): SpaceStaticObstacleAvoidanceBonusDistance (GC +0x1414, int), added
    // to the clearance of the space planner's static-map test ([port] read as a radius margin).
    float space_static_obstacle_avoidance_bonus_distance = 0.0f;
    // mcx4 t11 (MCX4_T11_T12_RE_ANSWERS §B2 / §B4): SpaceLocomotorFacingLookaheadAcc (GC +0x144c), the LANDBOMBER facing
    // lookahead's growth per step (capped by the type's MaxFacingLookAheadFrames).
    float space_locomotor_facing_lookahead_acc = 1.0f;
    // mcx4 t11 (MCX4_T11_T12_RE_ANSWERS §B4, MOVEMENT §4.4): the final-facing rotation of a land formation (0x411980,
    // final_formation_facing): FinalFormationFacingMinimumAngle (GC +0x14fc, degrees) and ...DeltaCoefficient (+0x1500); and
    // Rotate_Formation_Facing_Moves (+0x1550): the destination check 0x439360 orients its rectangles by the ordered facing
    // instead of the path's last segment.
    float final_formation_facing_minimum_angle = 10.0f;
    float final_formation_facing_delta_coefficient = 0.5f;
    bool rotate_formation_facing_moves = true;
    // mcx4 t11 (MCX4_T11_T12_RE_ANSWERS §B4 "Blend times", 0x620190 [H]): InfantryTurnBlendTime (GC +0x1528 = 0x140b16d28,
    // FoC 0.2), the cap of the Walk arrival turn's TURNL / TURNR blend (seconds).
    float infantry_turn_blend_time = 0.2f;
    // #77 (the tag-ledger exit, run 2026-12-06c): four GameConstants with no RE read yet (xml_field_tables.md gives only
    // their offsets) and the retail decompile missing from disk (2026-12-06). [port] read and kept for the movement code
    // that will use them; nothing reads them, so movement is unchanged. Defaults are FoC's GameConstants.xml values.
    //   MovementReevaluationFrameCount (GC +0x152c, int): by its name, the frames between a mover's path re-evaluations.
    //   LandObjectTrackingInterval (+0x146c, int) / LandObjectTrackingTreeCount (+0x1470, int): by their names, the land
    //   object-tracking tree's refresh interval (frames) and its tree count.
    //   GripperCombatGridSnapDistance (+0x15b8, float): by its name, a snap distance of the gripper (attack-position)
    //   combat grid.
    uint32_t movement_reevaluation_frame_count = 10;
    uint32_t land_object_tracking_interval = 20;
    uint32_t land_object_tracking_tree_count = 25;
    float gripper_combat_grid_snap_distance = 35.0f;

    static MovementConstants from_game_constants(const data::GameConstants& gc);
};

}  // namespace alamo::tactical::movement
