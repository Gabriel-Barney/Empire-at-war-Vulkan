// MovementSystem member declarations. Included inside the class in movement_system.hpp.
    // ---- Walk locomotor deploy states (MOVEMENT §3.2 "Deploy states", "A locomotor swap undeploys") ----
    // Only the Walk locomotor (land, LocomotorKind::Default) deploys. deploy(id, true) = Walk vf +0x118 Deploy(true)
    // (0x61d300): in 0x18 / 0x19 nothing; out of 0x1A with the turret not at rest (TurretRestFn) straight to 0x19 and
    // "ability finished" at once (ReverseBlocked); else the unit stops (its order is dropped) and enters 0x18 Deploying.
    // deploy(id, false): 0x18 / 0x19 -> 0x1A Undeploying ([port] the slot +0x35b blocker is not modelled; pack +0x2b3 is
    // the walking-deployed flag Unit::walk_deployed, s78n t26.1, MOVEMENT §3.2.1). Per tick (serial, ascending id, after the walk): 0x18 / 0x1A start their
    // clip (anim 0x19 Deploy / 0x1A Undeploy) only once the turret is at rest (until then the turret recentres: the host's),
    // at Deployment_Anim_Rate; a clip's position after n frames is start + n x step, step = fps / 30 x rate (ABILITIES_
    // HARDPOINTS §4.13), and it has ended when position >= count - 2 - step (0x39a180). End of the Deploy clip: 0x19
    // Deployed; end of the Undeploy clip: back to the walk (state None, the walk stopped). Each clip end raises "ability
    // finished" (signal 0x29). Reversing: Deploy(true) out of 0x1A starts the Deploy clip at count - cur - 1 (min 0), and
    // 0x1A out of a running Deploy clip starts the Undeploy clip at count - cur - 1 - step (min 0), cur = the reversed
    // clip's position. No clip data (DeployClipFn unset / false): count 0, so a clip ends on the frame it starts.
    // While in 0x18 / 0x1A the walk does not move the unit (MOVEMENT §3.2.1 item 3: 0x1A entered from a walk
    // freezes the position and yaw and keeps the speed; no move, turn or speed step). In 0x19 it walks only with
    // Max_Dist_Walk_While_Deployed (M) > 0 and a path ("walking deployed", below); a 0x19 unit with M = 0 holds its path
    // and stands. s78n t26.1 (§3.2.1 items 1 - 3): Deploy(true) does nothing while walking deployed; 0x1A clears the flag
    // every frame; an idle Walk (no path) with the flag set returns to 0x19 at once with the Deploy clip on its last frame
    // and no event, and an idle `Deploys` unit with M > 0 and no DEPLOY ability (UnitDesc::deploy_ability) deploys
    // (Deploy(true)): the Destroyer Droid deploys at every stop. The locomotor swap (use_secondary_locomotor, both directions)
    // leaves the deploy states (JetPack answers "not deployed"; the Walk rebuilt on landing starts in 0x16) without a
    // signal. No draws.
    enum class DeployResult : uint8_t {
        NoWalk,          // unknown unit, space, or the active locomotor is not Walk: nothing (retail 0x1fa90 / 0x13b7d0)
        Ignored,         // the request does not apply in the current state
        Deploying,       // -> 0x18
        Undeploying,     // -> 0x1A
        ReverseBlocked,  // 0x1A -> 0x19 at once (signal 0x29 raised)
    };
    DeployResult deploy(ObjectId id, bool on, uint32_t frame);
    // s78n t26.1 (MOVEMENT §3.2.1 item 1, 0x3ac100): the walking-deployed cap test with path length d. A deployed or
    // deploying unit (`Deploys` with a Walk) with d >= 0, M > 0 and d < M walks deployed (the flag only: no state change,
    // no clip); every other case is Deploy(false) (0x18 / 0x19 / the flag -> 0x1A; a rolling unit is unchanged). The
    // garrison hooks 0x636090 / 0x6360b0 call it with d = 0 on the host (Deploy(false) for M = 0: the HTT undeploys).
    void deploy_cap(ObjectId id, float d, uint32_t frame);
    // s78n t26.1 (§3.2.1 item 3, Take_Damage 0x3a9e30): a hit on an idle Walk (state 0x16, no path) `Deploys` unit with
    // M > 0 and the flag clear deploys it (Deploy(true)); serial callers only (the host's damage listener).
    void damage_deploy(ObjectId id, uint32_t frame);
    // s78n t26.1 (§3.2.1 item 2, the group move 0x2a7b80 / waypoint queue 0x2a8240): a deployed (0x39a390: 0x19 or walking
    // deployed) `Deploys` unit that is not an auto-deployer (`Auto_Deploys` + `Deploys`, 0x39a320) is skipped by a move
    // order: not moved, not stopped, its orders kept (MovementSystem::move drops it; the host keeps its combat orders).
    bool move_skips(ObjectId id) const;
    bool walking_deployed(ObjectId id) const;  // the flag (pack +0x2b3)
    // #44 t04 (MOVEMENT §5.3 "What Moving is", vf +0x1b0 0x42cd30): not suspended and turning in place (the Walk start
    // turn, the arrival turn, a container's final-facing turn) - Moving at speed 0. False for an unknown id.
    bool turning_in_place(ObjectId id) const;
    // #510 (the land formation's state 5 / 6 member test, 0x422e50): the locomotor's vf +0x1a8 0x42cc60 - not suspended and
    // (speed > 0, or a path record on its stack), which also answers vf +0x1c0(0) (a path on the stack). Moving without the
    // in-place turn of vf +0x1b0. False for an unknown id.
    bool locomotor_moving(ObjectId id) const;
    // The deploy state: None (also every non-Walk unit), WalkDeploying, WalkDeployed or WalkUndeploying.
    LocoState deploy_state(ObjectId id) const;
    // One deploy-state change (requests, clip ends and swaps), in the order they happen. `finished` = the change raises
    // signal 0x29 "unit ability finished" (each clip end and the blocked reverse). take_deploy_events() hands them over
    // and clears the list (the host drains it after the movement tick and after the ability pass; not saved: it is
    // empty between frames when the host drains each frame).
    struct DeployEvent {
        ObjectId id = 0;
        LocoState from = LocoState::None, to = LocoState::None;
        bool finished = false;
    };
    std::vector<DeployEvent> take_deploy_events();
    // Clip data for the deploy clips (frame count and fps of anim 0x19 / 0x1A on the unit's model); const, deterministic.
    using DeployClipFn = std::function<bool(ObjectId id, int32_t anim, uint32_t& frame_count, float& fps)>;
    void set_deploy_clip_fn(DeployClipFn fn) { deploy_clip_ = std::move(fn); }
    // b0173 (B0173_DEPLOYED_BEHAVIOR_RE Q3a, Walk Deploy(false) 0x61d300): true = the unit is a build pad holding an
    // under-construction or finished object (0x42e3d0 / 0x42e3b0), so Deploy(false) returns with nothing changed, by every
    // route (DEPLOY off, the cap test 0x3ac100, a new path). Const, deterministic; unset = never blocked.
    using UndeployBlockFn = std::function<bool(ObjectId id)>;
    void set_undeploy_block_fn(UndeployBlockFn fn) { undeploy_block_ = std::move(fn); }
    // TRU1 t03 (legacy docs/re/TRU1_GRAVITY_FIELD.md §1.6, Walk Deploy(true) 0x61d300): true = the unit is in a gravity control
    // field (obj +0x3a1 bit 0x40), so Deploy(true) returns with nothing changed, by every route (DEPLOY on, auto-deploy,
    // damage deploy, hover lowering). Const, deterministic; unset = never blocked.
    using DeployBlockFn = std::function<bool(ObjectId id)>;
    void set_deploy_block_fn(DeployBlockFn fn) { deploy_block_ = std::move(fn); }
    // ---- S8 t24 (MOVEMENT §3.2 "Turret recentre around deploy"): the TURRET of a Deploys unit (UnitDesc::turret) ----
    // Per frame after the deploy pass (serial, ascending id; TURRET service 0x632270 + motion 0x631210): while aiming the
    // target angles are the aim point's; while not aiming and off the rest angle R the first frame holds (target :=
    // current, idle time := now), and once now - idle > Turret_Rotate_To_Rest_Delay_Sec the target becomes R; at R the
    // hold clears. R = Turret_Deployed_Rest_Angle in 0x18 / 0x19, else Turret_Rest_Angle. Motion: elevation linear,
    // yaw by the shortest wrapped difference, at most Turret_Rotate_Speed degrees per frame each, then the yaw is
    // clamped to +-(Deployed_)Turret_Rotate_Extent_Degrees. "At rest" (0x386170) = current == Turret_Rest_Angle (always
    // the undeployed one) within 0.0001. The Walk deploy states force the recentre (0x6319d0: not aiming, target := R,
    // no delay) every frame they wait.
    // Aim point of the turret this frame (the unit's current target; 0x632050 aims at it): true + world position, false =
    // not aiming. Unset: never aims.
    // EngagementQueries::turret_aim.
    // Test override of the at-rest test (0x386170) for every unit; unset: the turret model above.
    using TurretRestFn = std::function<bool(ObjectId id)>;
    void set_turret_rest_fn(TurretRestFn fn) { turret_rest_ = std::move(fn); }
    // Teleport-free facing snap (0x3a8710; LOB_SOLVER §3.5 "Facing at apply"): the unit's yaw := yaw_deg at once (no
    // turn rate); position and order unchanged. False when the unit is unknown.
    bool snap_yaw(ObjectId id, float yaw_deg);
    // #491 (locomotor vf +0x1e8, LocomotorBehaviorClass 0x42c600 [H]): the yaw the formation Pop 0x4105a0 sets on a member
    // (0x3a8710): the unit's own orientation; #94 (the Walk override 0x61e0a0 [H]): a UseSecondaryFacing Walk unit's Y2.
    // kNoFacing for an unknown unit.
    float pop_facing(ObjectId id) const;
