// MovementSystem member declarations. Included inside the class in movement_system.hpp.
    // ---- s78n t03 (TACTICAL_COMBAT §5.4.4 item 2, MOVEMENT §3.7, FIGHTER_FLYING §7): land squad containers ----
    // A land squad container is a unit of this system added with UnitDesc::team_container (land only). add_unit places it
    // with the free-position search 0x440f90 around the given position (forced_spot: the first passable ring sample; the
    // point itself when passable). set_land_team(container, members, slots) makes each member (a Default-locomotor land
    // unit without Uses_Multiple_Locomotors) steer to its slot: `slots[i]` = (along, side) in the container's frame
    // (pack +0x114 / +0x118), members in team index order. A member's own order and pushed move are dropped. False (nothing
    // changed) when the container is not a team container or a member does not qualify.
    // From then on:
    //   - the container walks its own path (the Walk step: start turn, speed control, its own passability test) at the
    //     team speed (set_team(container, container, ...) gives it the team cap) and is the formation unit of its squad:
    //     move / stop / the coordinator calls on a member act on its container (order_id);
    //   - the container is never re-centred on its members and takes no part in crush (as a victim) or arrival turns;
    //     s78n review [port]: a steering member is no collision checker and no collision partner (moving or stopped
    //     checkers skip it: it is neither stopped nor pathing);
    //   - s78n t14 part B (FIGHTER_FLYING §7.5 item 1, 0x504880): the CONTAINER is a land collision checker and partner
    //     (its type's UnitCollisionClass, Is_Squashable; its MovingVsStopped look-ahead is max(MovingVsMovingLookAheadTime,
    //     MovementPredictionInterval)); other movers avoid / push the container, never a member. A crusher (SQUASH) does
    //     not drive through a squad container it crushes (only through the members, which the crush pass kills): a stopped
    //     container in its way is pushed aside (0x6859a0) on a crush-flee path (kind 7), a moving one gets the collision
    //     path away from it (0x683140: the same push, crush-flee only while its owner's faction Scatters_From_Crushers
    //     (set_scatters_fn) and SPREAD_OUT is off). While the container's current path is a crush-flee push (0x39a5b0) the
    //     squad flees: Fleeing_Infantry_Speed_Bonus multiplies the container's team speed, acceleration and turn rate on
    //     that path and each member's max speed, acceleration and turn rate (FIGHTER_FLYING §7.1); it ends with the push
    //     path (arrived, a TerrainCollision claim or stop, a new order, stop or teleport);
    //   - each member steers per frame (LandTeamInfantry 0x62d620) toward container + R(yaw) (slot + jiggle) from the
    //     container's state at the start of the tick [port: members precede their container in service order], with the
    //     speed rule of FIGHTER_FLYING §7 step 4 (v = 0 while the container turns in place, port state WalkStartTurn for
    //     retail 0x10), the heading rule of step 6 and its own turn rate; the step is committed with no passability test
    //     (FIGHTER_FLYING §7 step 8, §7.3 "Recovery in full" item 7: a member walks through impassable cells, which is
    //     what bounds its lag together with the straggler cap). s78n t14 part B: step 6 adds the collision steering
    //     vector 0x509810 (team_member_avoid) from its container's collision objects;
    //   - s78n t18 (FIGHTER_FLYING §7.7 items 3 - 6, the container service 0x5ad690; MovementSystem::team_walk): the step
    //     order of 0x5aaf70 - target = the team speed (the formation speed on the order path), min the collision cap, min
    //     the straggler cap, and while braking the rate itself (replacing all of it); the speed steps toward the target by
    //     the rate, down at once only with the collision "at once" flag (a MovingVsMoving hold; a plain MovingVsStopped
    //     "try again later" brakes at the rate). Braking starts when the rest of the path is <= v^2 / (2 x rate) and ends
    //     when the speed is <= the rate at the start of a tick: speed 0, no step; within 5.0 before the last waypoint's
    //     line (or past it) the container has arrived where it stands (no snap), after a turn in place to the order's
    //     final facing when that is more than 10 degrees off; else the same path restarts on the next tick. A new move
    //     order while moving: the container brakes at the rate, coasting straight along its facing, then starts the new
    //     path from speed 0 (start delays are drawn only when the order finds it at speed 0); Stop and Teleport zero the
    //     speed at once. The coast starts at the path set (until then the old order path is walked on), and the
    //     move step is the Walk's C with MOVEMENT §3.5.2 E's differences (the corner fractions and the brake-ahead included);
    //   - s78n t16 (FIGHTER_FLYING §7.7, 0x5aaf70; confirmed by the retail runs in legacy docs/re/S78N_T14_RUN.md): the container's speed
    //     step. Acceleration = deceleration = 0x5ab540 = the minimum over its steering members of the member's
    //     OverrideDeceleration x (min(member Max_Speed, the members' smallest raw Max_Speed) x the mode multiplier x the
    //     container factor) / member Max_Speed (the bare OverrideDeceleration when its Max_Speed is 0; a member type
    //     without the tag gives that speed itself, MOVEMENT §3.4, so it does not lower the minimum); a minimum not > 0 =
    //     the team speed (full speed in one frame); the container type's own acceleration tags are not used (FoC: 0.05 x 1.56 = 0.078 Stormtrooper squads, 0.07 x 1.56 = 0.109 Rebel
    //     squads per frame). Straggler cap 0x5ab640: the target speed is at most (1 - t) x the team speed, t the largest
    //     clamp(((-HX - 2) - p) / 10, 0, 1) over the members with p < -(HX + 2), p = (member - container) . the
    //     container's facing, HX = the joint slot box half-length (0x404450: the box holds (0, 0) and every slot x +/- the
    //     member's half-extent; set_team_member_shape) + the container's MaxJiggleDistance. Both are computed serially from
    //     the positions at the start of the tick and apply to the order path and a pushed path alike (on a crush-flee
    //     path both x Fleeing_Infantry_Speed_Bonus, with the team speed). Every TEAM entry counts, whatever its state
    //     (0x5ab640 tests nothing else; team_entries - also a member suspended for a hero clash; an absent,
    //     garrisoned one counts in the box and the rate only). The cap is folded in the moving state only (retail 0x13), not while the
    //     container brakes (0x14, port WalkEndMove), turns in place or stands; at speed 0 in the moving state the
    //     container does nothing else that frame (no turn), and its members keep steering to their slots;
    //   - s78n t14 (FIGHTER_FLYING §7.3): the member's step follows the container's walk state (start of the tick): turning
    //     in place (port WalkStartTurn / WalkTurning = retail 0x10) or moving (0x13): a member with a start delay counts it
    //     down and stands; else it steers (v = 0 while turning). Braking (WalkEndMove = 0x14): it steers, delay ignored.
    //     Stopped (0 / 0x15 / 0x16): the recovery decision 0x62bbf0 - only while the container is laid out and has no
    //     target (set_team_target): d = |slot point - P| > 4.0 -> turn toward it (0x29) when the angle to it exceeds
    //     0.5 x the turn rate, else walk (0x2A); d = 4.0 -> walk; d < 4.0 -> keep walking only while already walking, the
    //     next step closes in and the speed is >= the deceleration, else stand (speed 0). The walk turns toward the slot
    //     point by the turn rate, steps its speed toward the max speed (toward 0 inside v^2 / (2 decel)) and moves along
    //     its new yaw; no passability test, no distance limit, no timer and no give-up. (the earlier [port]
    //     turn in place to the container's facing at the slot is gone: the member turns while the container turns.)
    //   - the slots are re-laid by lay_out_land_team (see there); the `slots` given here only stand until the first one.
    // A member's view reports the container's has_goal / arrived / failed / goal (has_goal also while recovering). Removing
    // the container releases its members (ordinary units again).
    bool set_land_team(ObjectId container, std::span<const ObjectId> members, std::span<const V2> slots);
    // The container a member steers to (-1: none) and its slot (along, side); false when `member` is not a steering member.
    bool team_slot(ObjectId member, ObjectId& container, V2& slot) const;
    // The steering members of `container` in team index order with their slots (empty when none).
    std::vector<std::pair<ObjectId, V2>> land_team_slots(ObjectId container) const;
    // s78n review: the same as a view into an index (container, team index, member) kept by the system (derived from the
    // units: rebuilt by set_land_team / rejoin_land_team / remove_unit / read; not saved, not hashed). No allocation, so
    // the host's per-query readers (fog footprint, Bribe's E_T) can use it.
    struct LandTeamSlot {
        ObjectId container = -1;
        uint32_t tindex = 0;
        ObjectId member = -1;
        V2 slot;
        V2 off;  // parked records only - the member's offset from its container when parked
        // s78n t18 (team_entries): 0 a steering member, 1 suspended (a hero clash: its unit is in the system), 2 absent
        // (garrisoned: parked, its unit is not in the system); the member's layout half-extents and its type's Max_Speed /
        // OverrideDeceleration (the joint box and the rate 0x5ab540 read every TEAM entry). land_team() entries: 0.
        uint8_t kind = 0;
        float hx = 0.0f, hy = 0.0f, max_speed = 0.0f, decel = 0.0f;
    };
    std::span<const LandTeamSlot> land_team(ObjectId container) const;
    // s78n t18 (FIGHTER_FLYING §7.7 item 2: every non-null entry of the TEAM list counts, whatever its state): the
    // container's TEAM entries in team index order - the steering members, the members suspended for a hero clash and the
    // absent (parked) ones. The joint slot box and the rate 0x5ab540 read all of them; the straggler cap reads those with
    // a unit in the system (steering and suspended), each at its live position ([port] an absent member has no position
    // here; with the squad garrisoned as one it exists only while the container is hidden and stands).
    std::span<const LandTeamSlot> team_entries(ObjectId container) const;
    bool is_land_team_container(ObjectId id) const;  // a unit added with UnitDesc::team_container
    // s78n t18 (TACTICAL_COMBAT §5.4.4, 0x404450; FIGHTER_FLYING §7.8 item 2): the container's live joint slot box - the box
    // starts at (0, 0, 0, 0), each team entry grows it to hold slot.x +- its half-extent x and slot.y +- its half-extent y
    // (set_team_member_shape); HX = (max x - min x) / 2 + the container's MaxJiggleDistance, HY likewise. It is the
    // container's collision footprint: a rectangle centred on the container and turned by its yaw (live member positions
    // are not read). The container's UnitDesc::radius follows it (sqrt(HX^2 + HY^2): the formation layout, the dynamic
    // repath's circle). False: not a container, or one without team entries ([port] it keeps its last radius as a circle).
    bool team_joint_box(ObjectId container, float& hx, float& hy) const;
    // s78n t18 (MOVEMENT §5.3.2, the occupancy query 0x538200 of the jetpack landing 0x6420e0): the point passes the
    // unit's movement class and no land layer object's footprint rectangle (moving or standing; a squad container's joint
    // box, never a squad member) overlaps the unit's own rectangle placed at `p`. False: unknown unit.
    bool land_spot_clear(ObjectId id, V2 p) const;
    // s78n review (garrisons): a steering member leaving this system for a while (the garrison entry) keeps its team
    // place: park_team_member records (member, container, slot, team index) and removes the unit (as remove_unit);
    // rejoin_land_team, after the host's add_unit of the same id, steers it to that slot again (as set_land_team does for
    // one member). The record is dropped by rejoin_land_team, by remove_unit of the member (it died inside) and by the
    // container's removal. Saved (version 14) and hashed while any exists. False: not a steering member (nothing done) /
    // no record, the container is gone, or the unit does not qualify (set_land_team's member rule).
    bool park_team_member(ObjectId member);
    // s78n t26.1 review (MOVEMENT §3.2.1, FIGHTER_FLYING §7.4): a unit entering a garrison leaves this system, but retail
    // keeps its locomotor pack - a droid deployed on entry walks out deployed. garrison_remove(id) keeps the Walk deploy
    // state of a `Deploys` land unit that is not undeployed (the state, the walking-deployed flag, the deploy clip and its
    // position at `frame`) and then parks (park_team_member) or removes the unit; restore_deploy(id), after the host's
    // add_unit of the same id, puts that state back (the clip resumes at its kept position from `frame`). The record is
    // dropped by restore_deploy and by remove_unit (the unit died inside). Saved (version 21) and hashed while any exists.
    // garrison_remove: false when the unit is unknown. restore_deploy: false when there is no record or no such unit.
    bool garrison_remove(ObjectId id, uint32_t frame);
    bool restore_deploy(ObjectId id, uint32_t frame);
    bool deploy_kept(ObjectId id) const;  // a garrison_remove record exists
    // s78n t06 review (hero clashes): the same record, but the member stays in this system as an ordinary unit where it
    // stands (anchor dropped, no own order: as attach_member leaves it), so move / stop / stop_and_leave act on the member
    // itself instead of its container; rejoin_land_team ends it. False: not a steering member (nothing done).
    bool suspend_team_member(ObjectId member);
    bool rejoin_land_team(ObjectId member);
    bool team_member_parked(ObjectId member) const;
    // s78n t14 (FIGHTER_FLYING §7.4): the parked member's offset from its container when it was parked (member position -
    // container position; zero when the container was gone). False: no record.
    bool parked_offset(ObjectId member, V2& off) const;
    // ---- s78n t14 (FIGHTER_FLYING §7.2 / §7.3): slot layout, re-lay, start delays ----
    // lay_out_land_team = 0x5ac120(container, teleport 0, dir): dir is normalised (sqrtf, x 1 / len); when the container is
    // laid out and dot(dir, its last layout dir) > 0.99 nothing changes (false). Else the container type's
    // ContainerArrangement (UnitDesc::container_arrangement) picks Rows 0x5ac970 (0) or Dartboard 0x5ac2a0 (1) (anything
    // else: false); on success every steering member's slot is rewritten (assigned by where the members stand: a
    // projection sort, not the team index), the container stores dir and its laid-out flag (saved, hashed) and true is
    // returned. Inputs: the members' shapes (set_team_member_shape), their own FormationSpacing (UnitDesc), the
    // container's SPREAD_OUT state (set_team_spread_out: x Spread_Out_Spacing_Coefficient) and, for Dartboard, the Halton
    // seed (int32) container id x `frame` (wrapping uint32). The land tick calls it for each container (serial, ascending
    // id, after the walk, so the members read the new slots from the next tick): at a move start (toward the current
    // waypoint), at every waypoint passed (the next segment), for a pushed path of >= 2 points (wp1 - wp0) and, while the
    // flag is clear, with the container's facing (its first tick after set_land_team, after a SPREAD_OUT toggle).
    bool lay_out_land_team(ObjectId container, V2 dir, uint32_t frame);
    // The container's laid-out flag (pack +0x2a4) and last layout dir (+0xd8); false when not a team container.
    bool land_team_layout(ObjectId container, bool& laid_out, V2& dir) const;
    // A steering member's half-extents (0x396b70 / 0x396a30: the unit's, deployed variants included; Rows) and its type's
    // (0x371be0; Dartboard reads member 0's). Saved, not hashed (static inputs). Default 0. False: not in the system.
    bool set_team_member_shape(ObjectId member, float hx, float hy, float type_hx, float type_hy);
    // SPREAD_OUT active on the container (0x39b950(K, 7, 1)): a change clears the laid-out flag (the handler 0x3a3500
    // clears +0x2a4 on both on and off), so the next tick re-lays with the container's facing. Saved and hashed. The host
    // sets it every tick before tick() [port: polled, so a toggle that does not change the state does not re-lay].
    bool set_team_spread_out(ObjectId container, bool on);
