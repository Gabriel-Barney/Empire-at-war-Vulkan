// MovementSystem member declarations. Included inside the class in movement_system.hpp.
    // N1: every field below (and of UnitDesc, SpecialMotion, FighterState, ...) is saved field by field by
    // src/movement_save.cpp; a new mutable field must be added there (write_unit / read_unit) too.
    // How a ship flies its route (fighters have their own flight). Planned: retail's timed path, played back. Steered: [port]
    // MovementConfig::space_steering, from waypoint to waypoint.
    enum class Flight : uint8_t { Planned, Steered };
    struct Unit {
        UnitDesc d;
        LocomotorParams lp;
        int32_t slot = -1;  // region-map mask slot
        LandMotion m;
        WalkTransition wt;  // s78n t26 closing review: Walk_Transition clip data (walk_transition_fill; not saved)
        float z = 0.0f;
        float conform_pitch = 0.0f, conform_roll = 0.0f;  // the land conform's attitude, degrees (saved, v33)
        SpacePlan space_plan;  // need_path in space
        bool has_goal = false, need_path = false, arrived = false, failed = false;
        // #714 (ShouldUseSpaceIdleMovement): the frame the idle drift is due (-1: no wait running), and whether the
        // current move is a drift (its speed floored at SpaceIdleMovementSpeed). Saved (v40).
        int32_t idle_due = -1;
        bool idle_drift = false;
        V2 goal;
        float facing = kNoFacing;
        float final_facing = kNoFacing;  // MoveOrder::final_facing_deg of the current land move (saved)
        bool forced = false;             // land flag-0x20 move: straight 2-point path, no passability (saved)
        uint32_t start_frame = 0;
        float formation_speed = 3.0e38f;
        float cohesion_speed = 3.0e38f;  // [port] fleet cohesion: the space plan speed cap of this move (saved, version 32)
        // [port: Gabriel 2026-12-04] #157 fleet cohesion: the tight order this ship keeps pace with (0 = none; saved,
        // version 41; hashed only when set). Path playback waits for the group's slowest member (cohesion_pace).
        uint32_t cohesion_group = 0;
        // #649: the next air plan's speed cap from the type-2 speed fit (3e38 = none; saved, version 39; [port] not hashed -
        // it acts through the plan)
        float air_fit = 3.0e38f;
        // mov1 t02 / t05 (BKR1_RE_ANSWERS Q3 [H]; save version 34; [port] not hashed - they act through positions): form_rank = the formation's
        // +0x23c rank written by the destination check 0x439360 (descending goal projection on the order axis, fastest
        // first with flag 0x80; 0 when it did not rank: the overtake's same-coordinator test); form_first = the id of the
        // formation's member-vector index 0 (composition order, seed first: the head-on tie-break); coord_id = the
        // movement coordinator of the unit's last land order (0x426140; 0 none: left by a stop or a teleport)
        int32_t form_rank = 0;
        ObjectId form_first = -1;
        uint32_t coord_id = 0;
        int32_t check_countdown = 0;
        // mov1 t04 (BKR1_RE_ANSWERS Q5 [H]; save version 34; hashed in the place of a dropped constant): near_end = pack
        // +0x28c, "the path stack's end lies within the approximation's look-ahead" as of the last rebuild 0x505fe0 (sticky:
        // unchanged while the unit stands, has speed 0 or an unstarted top record); approx_countdown = pack +0x275, the
        // frames to the next rebuild (a path push zeroes it)
        bool near_end = false;
        int32_t approx_countdown = 0;
        // mov2 t04 (BKR1_RE_ANSWERS Q6 [H]; save version 35, not hashed): the tracker's Static flag (not Moving,
        // unit_moving) as retail's tracker update 0x539b20 left it before this frame's walks - the port takes it after the
        // plans and the answer fold, before the walk, and the next tick's plans read it (the corner pass's corridor test).
        // A unit added since the last snapshot is not in the tracker yet (false). [port] the corridor test reads the
        // footprint at the live position: a Static unit does not move in the walk
        bool trk_static = false;
        // s78n t18 (0x509ea0): the lowest speed this tick's collision records answer the unit (3e38: none) and the "at
        // once" flag of the last record that writes one. Rebuilt by every land tick's driver before the walk (transient:
        // not saved, not hashed; the records' own answers are).
        float coll_speed = 3.0e38f;
        bool coll_now = false;
        // s78n t18 (MOVEMENT §5.4.1, save version 17): the units the top path was planned around and the frame of that plan
        // (decision step 3); the frame of the unit's last path push or pop (pack +0x288).
        std::vector<ObjectId> around;
        uint32_t around_frame = 0;
        uint32_t path_change = 0;
        // a1k t03 (A1_READINGS §40.3): the collision-owned record on top of the locomotor's path stack, walked over the
        // order move (m.path / goal stay underneath, untouched, and resume when it ends). s78n t26.2 (MOVEMENT §3.5.2,
        // §5.4.7 item 6; save version 25, replaces t24's push_turn_first): push_frac / push_turn_done = the record's speed
        // fractions and turn-done byte (LandMotion::frac / turn_done of the record, swapped in with push_path / push_next
        // for its walk); a TerrainCollision detour carries {0.0} (waypoint 0 at fraction 0: the unit turns in place onto
        // its first leg before it moves). s78n t20 (MOVEMENT
        // §1.5.1 item 5, §5.4.3; save version 18): one
        // record for every collision path - push_kind 1 a push 0x6859a0, 2 a Path Around detour, 3 a StoppedVsStopped
        // move; push_owner = the collision record that owns it (seq, pack +0x248; kNoDetour none) and push_weight that
        // record's weight (vf +0x30: MovingVsMoving 1, MovingVsStopped 2, StoppedVsStopped 3); push_resume = the order
        // path index the unit resumes at when a detour ends (the end waypoint of the rejoin point's segment; the path
        // size when the detour ends past the path end); push_tags = the hold tags of its waypoints.
        bool pushed = false;
        std::vector<V2> push_path;
        uint32_t push_next = 0;
        std::vector<float> push_frac;
        bool push_turn_done = false;
        uint32_t push_owner = 0xFFFFFFFFu;
        uint8_t push_weight = 0;
        uint8_t push_kind = 0;
        uint32_t push_resume = 0;
        std::vector<HoldTag> push_tags;
        // s78n t20 (MOVEMENT §5.4.4 item 5, §4.3.1; save version 18): the formation of the unit's last land order (0
        // none; unique per formation of an order) and its slot there (x = along the formation's forward axis, y = to
        // its right); self_arrive = a one-member formation whose order has neither flag 0x20 nor an object goal (the
        // single-member shortcut of the plan 0x41c1a0: ordered onto its own footprint it does not move).
        // s78n t20 F5 (save version 19): self_goal = the slot's exact point (before any cell snap), which the shortcut
        // measures to.
        uint32_t form_id = 0;
        V2 form_slot;
        bool self_arrive = false;
        V2 self_goal;
        // s78p (MOVEMENT §3.5.2 D / G; save version 30): set by the order (move_land / attack_plan) for a member of a
        // land formation of 2+ and taken as the unit's path by its next plan while the unit's goal is still its stop point
        // (the plan then makes no search of its own); lane_d = the formation path's summed 3-D length (the walk-deployed
        // cap's d, §3.2.1 item 2). Cleared by the plan. mov2 t01 (MOVEMENT §4.3.3 items 1 - 3 [H], version 37): `lane` is
        // a copy of the formation path itself (retail's record is a copy of W), `mslot` the member's slot shape and end
        // shift; slot_on = the order path taken by the plan is that copy (the walk's lane term
        // targets the slot lateral, the end lines move by the end shift, the corner pass runs on formation_lane). Every
        // other path set clears slot_on.
        std::vector<V2> lane;
        MemberSlot mslot;
        bool slot_on = false;
        float lane_d = 0.0f;
        float lane_z = 0.0f;  // bkm1 t06 (version 31): the stored height of the lane's last point (LandMotion::end_z when taken)
        // s78n t25.2 (MOVEMENT §4.3.2 item 4, save version 28): the attack slot of the unit's formation (block +0x3c /
        // +0x40; 0 / 0 none), the formation of its last attack order (0 none) and that order's target. Cleared by every
        // order that is not an attack re-plan, by stop() and teleport(); kept by halt().
        float atk_theta = 0.0f, atk_rho = 0.0f;
        uint32_t atk_form = 0;
        ObjectId atk_target = -1;
        CollisionInfo ci;  // set_collision_info (transient, host-set every tick)
        // s78n t23 step 0: an early-arrival cut left a path record of the unit on its last waypoint during this tick's
        // collision driver; tick_land finishes it at the walk step (cut_finished). Transient: false between ticks.
        bool cut_pending = false;
        // space
        std::vector<SpaceWaypoint> wps;
        uint32_t path_start = 0;
        bool following = false;
        // How `wps` is flown while following. A steered ship makes for waypoint m.next, which is past the first. While it makes
        // for the first (a route of one waypoint, or none from the steering planner) it counts as planned, so the next steered
        // tick plans it again. Not saved or hashed: m.next holds it, 0 for a planned ship. In space only make_for sets either.
        Flight flight = Flight::Planned;
        void make_for(uint32_t waypoint) {
            m.next = waypoint;
            flight = waypoint != 0 ? Flight::Steered : Flight::Planned;
        }
        bool turning = false;
        float turn_to = 0.0f;
        struct {
            float from = 0.0f;
            uint32_t start = 0, frames = 0;
        } space_turn;  // the turn in place in space (start_space_turn)
        float speed_factor = 1.0f;  // S10-int (set_speed_factor)
        float speed_override = -1.0f;  // OI abilities: locomotor +0x2a0 when >= 0 (flag +0x29c)
        // s78k t03 / s78l t01; s78n review: saved (version 14) - the host sets the first three every tick (set_team), but
        // a command before the first tick after a load reads them (move_land's team speed).
        ObjectId team = -1;          // TEAM container (set_team)
        float team_factor = 1.0f;    // the container's speed factor (set_team)
        float team_cap = 3.0e38f;    // land team locomotor cap, rebuilt each land tick (team_caps)
        float team_max = -1.0f;      // the container's raw Max_Speed (set_team; < 0 unknown)
        // s78n t16 (FIGHTER_FLYING §7.7): a squad container's speed step inputs, rebuilt each land tick before the walk
        // (team_speed_steps; transient: not saved, not hashed) - its acceleration = deceleration 0x5ab540 (0: full speed
        // in one frame) and the straggler factor of 0x5ab640 (cap = factor x the team speed; 1 = no straggler).
        float team_accel = 0.0f;
        float straggle = 1.0f;
        // s78l t02 (MOVEMENT §3.5.1, save version 12): the Walk arrival turn state (None, 0x0F begin, 0x10 turn, 0x11 end;
        // the wanted yaw is turn_to), the band rate pack +0xe8 (0 = the stopped rate), the clip the turn last played
        // (kAnimNone before the first: treated as idle-class), its start frame and play speed. tplay = this tick's play
        // request (transient, gathered into turn_events_).
        LocoState aturn = LocoState::None;
        // s78n t26.2 (MOVEMENT §3.5.2 A, save version 25): the turn is the start turn in place before a move (the start
        // rule failed; its wanted yaw is the top path's, re-read every frame) - it ends in Start Move, not in the pop.
        bool aturn_start = false;
        float aturn_rate = 0.0f;
        int32_t tclip = -1;
        uint32_t tclip_start = 0;
        float tclip_speed = 1.0f;
        bool tplay_set = false;
        TurnClipEvent tplay;
        // arrival_turn_ended of the last tick, and a drop outside the turn pass (arrival_reset) waiting for the next tick
        // (saved, version 12).
        bool aturn_ended = false, aturn_end_pending = false;
        float path_lag = 0.0f;      // S10-int: space playback time offset (frames) from speed factors != 1
        // OI tactical
        V2 jiggle;                  // formation jiggle offset (data pack +0x12c/+0x130)
        bool in_formation = false;  // member of a formation of > 1 unit (jiggle, side-error steering)
        // REMAINING_GAPS §4.2-4.7
        float threat = kThreatOff;  // order threshold T
        SpecialMotion sm;
        SpecialParams sp;
        // Uses_Multiple_Locomotors (d.locomotor is the active one)
        LocomotorKind primary_locomotor = LocomotorKind::Default;  // the spawn locomotor (behaviour slot 1)
        bool on_secondary = false;
        // Walk deploy state (None / 0x18 / 0x19 / 0x1A) and its clip: dclip = the clip playing (kAnimNone, 0x19
        // Deploy, 0x1A Undeploy), started at frame dclip_start at clip position dclip_pos0 (save version 5).
        LocoState deploy = LocoState::None;
        int32_t dclip = -1;
        uint32_t dclip_start = 0;
        float dclip_pos0 = 0.0f;
        // s78n t26.1 (MOVEMENT §3.2.1): walking while deployed (pack +0x2b3; save version 21). Set only with
        // UnitDesc::max_walk_deployed > 0; `deploy` stays WalkDeployed meanwhile and `m.state` is a Walk move state.
        bool walk_deployed = false;
        // TURRET state (TD +0x48..+0x5c current / target angles x, elevation, yaw; +0x6c idle time (s); +0x70
        // hold; +0xf6 aiming). Starts at Turret_Rest_Angle [port: the spawn pose is not traced] (save version 7).
        float tcur[3] = {0.0f, 0.0f, 0.0f};
        float ttgt[3] = {0.0f, 0.0f, 0.0f};
        float tidle = 0.0f;
        bool thold = false, taim = false;
        // legacy docs/re/FIGHTER_FLYING.md §2-§5 (space fighters)
        FighterState fs;
        FighterParams fp;
        // cu8j t01 / t02 (save version 13): the PendingComposition serial this unit waits in (0 none) and the adopt's
        // degenerate coordinator (MOVEMENT §4.7.1).
        uint32_t pend = 0;
        bool adopted = false;
        // s78n t03 (save version 14): a steering land squad member - its container (-1 none), slot (along, side; pack
        // +0x114 / +0x118), team index and recovery state (0x29 / 0x2A).
        ObjectId anchor = -1;
        V2 tslot;
        uint32_t tindex = 0;
        uint8_t recovery = 0;  // the member's recovery state: 0 none, 0x29 turning, 0x2A moving (save version 15)
        // s78n t14 (save version 15): a member's start delay (pack +0xe4) and shape (set_team_member_shape); a container's
        // laid-out flag (+0x2a4) and last layout dir (+0xd8), SPREAD_OUT state and current-target flag (host-set).
        uint32_t start_delay = 0;
        float team_hx = 0.0f, team_hy = 0.0f, team_thx = 0.0f, team_thy = 0.0f;
        bool laid_out = false;
        V2 lay_dir;
        bool spread = false;
        bool team_target = false;
        // s78n t14 part B (FIGHTER_FLYING §7.1, save version 16): the pushed move is a crush-flee path (kind 7; else kind 4).
        bool push_flee = false;
        // s78n t18 (MOVEMENT §5.3 pair gates): gar_host - set_pair_gate's garrison host (transient, host-set every tick;
        // -1 none); exit_host - set_garrison_exit (saved, version 17); hover / hover_off - the hover state (pack +0x2a8)
        // and the height above the ground (s78n t20 batch 2; saved, version 17).
        ObjectId gar_host = -1;
        ObjectId exit_host = -1;
        uint8_t hover = 0;
        float hover_off = 0.0f;
        // s78n t18 (FIGHTER_FLYING §7.7 items 5 - 6, save version 17): a squad container's walk - coast: a new order
        // arrived while it moved (it brakes at its rate, coasting straight on, before the new path starts); fturn: it
        // turns in place to the order's final facing before it arrives; path_started: the order path was started (pack
        // path +0x6d; a pushed path over a started path ends without braking). Hashed for containers.
        bool coast = false, fturn = false, path_started = false;
        // s78n t26.4 (MOVEMENT §3.5.2 C.4, save version 27): the position at the start of the previous land tick (pack
        // +0x194..: the snapshot of the object service); m.last_dir = m.pos - prev_pos is taken at the start of each land
        // tick. Set at add_unit in land mode only (hashed land-only, 0xEB).
        V2 prev_pos;
        // s78n t18 (MOVEMENT §5.3 "+0x3a7"): hidden - garrisoned with its whole squad (host-set every tick, at every
        // garrison change and after a load: set_pair_gate; transient). A hidden unit is no layer object and does not walk.
        bool hidden = false;
        // s78n t18 (MOVEMENT §5.3.1, TACTICAL_COMBAT §5.4.4): a squad container's live joint slot box 0x404450 (half
        // extents; team_boxed: it has team entries) and a member suspended for a hero clash (still a TEAM entry, never a
        // layer object). Derived from the team lists (team_ix_rebuild): not saved, not hashed.
        float team_box_hx = 0.0f, team_box_hy = 0.0f;
        bool team_boxed = false;
        bool team_suspended = false;
        // this tick's re-lay requests of a container (layout dirs in order; written by its own walk or a push,
        // consumed by the serial pass after the walk). Transient: empty between ticks, not saved.
        std::vector<V2> relay;
    };
