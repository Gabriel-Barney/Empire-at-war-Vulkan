// MovementSystem member declarations. Included inside the class in movement_system.hpp.
    // ---- orders
    void move(const MoveOrder& order, SimRng& rng, uint32_t frame);
    void stop(std::span<const ObjectId> ids);
    // #2268, 0x538830: where a ship's path ends (where it stands without one); none while it waits for its path. And where
    // it will be `ahead` frames after `frame`; a steered ship's route has no times: straight on, as a fighter (0x583930).
    std::optional<V2> space_path_end(ObjectId id) const;
    V2 space_position_ahead(ObjectId id, uint32_t frame, uint32_t ahead) const;
    // s78n t20 review follow-ups (MOVEMENT §4.3.2 item 6, FIGHTER_FLYING §4.11 E): the attack plan's "every member can
    // fire" gate and the land stop clear the path stack as stop() does, but the speed is not zeroed - a land Walk unit or
    // squad container brakes through End Move (brake_to_stop; a Walk unit keeps its speed and state and its walk
    // coasts in End Move, MOVEMENT §3.5.2 C.1 / C.4). [port] Other locomotors (and space) stop as stop() does.
    void halt(std::span<const ObjectId> ids, uint32_t frame);
    // s78n t26 review round 3 (FIGHTER_FLYING §4.11 C 3 [H]): the arrived formation's object block becomes a position
    // block at L (Set_Move kind 1): the units leave their attack block (atk_theta / atk_rho / atk_form / atk_target), no
    // path or speed change ([port] no new plan toward L: the formation stands within 40 of it).
    void clear_attack_block(std::span<const ObjectId> ids);
    // s78n t25.2 (MOVEMENT §4.3.2 items 6 - 7): "this mover can fire at the target from p" - los_only false: not inside its
    // min range (TARGETING slot 46 at p), in max range (slot 43 at p) and the line of fire clear; true (guard blocks):
    // the line of fire only. A mover that is not tested answers true. Called from move() only (serial). Unset: no fire
    // trim and no "every member can fire" stop. Transient (host setup): not saved, not hashed. bkt1 t06 (item 7):
    // g / gz = the line of fire's end point before T's Ranged_Target_Z_Adjust - the plan's goal G in the fire trim, the
    // target point C in the "every member can fire" gate; gz is the order's C height (attack.cz).
    // asked through EngagementQueries::has_fire_test / can_fire_from (set_engagement).
    // s78n t26 review round 2 (MOVEMENT §4.3 correction [H]): a unit's attack range 0x3749d0, the rank key of the land
    // formation layout (0x41a080; a squad container: its first live member's, as the attack order's lead). Called from
    // move() only (serial). Unset: 0 for every unit (ranks by type name, then id). Transient (host setup): not saved.
    // EngagementQueries::attack_range.
    // bkm1 t04 (MOVEMENT §4.2 step 2 item 7 test 9): a unit's Targeting_Min_Attack_Distance (type +0x504; a squad
    // container: its first live member's), for the recruitment's engagement compatibility. Called from move() only
    // (serial). Unset: 0 for every unit (the test always passes). Transient (host setup): not saved.
    // EngagementQueries::min_attack_distance.
    // cu8i t02 (CU8G_T02_ENV_PICK_RE §7 / §8 item 7): FormationClass ctor 0x40d0d0, one synced int(1, FPS), for a
    // formation the host creates outside move() (the Load_Map-tail GOM post-load pass, TacticalBattle); and whether a unit
    // already has a coordinator ([port]: an order or a formation; unknown ids have none).
    static int32_t formation_ctor_draw(SimRng& rng);
    bool has_coordinator(ObjectId id) const;  // also while adopted or waiting for its composition
    // ---- cu8j t01 / t02 (MOVEMENT §4.6 / §4.7): the movement coordinator update and the adopt ----
    // A non-queued move() (and fighter_new_order, and a swap to the secondary locomotor) creates its formations at the
    // next coordinator update (MovementCoordinatorSystem update 0x426eb0, common tick step 10), not at the order: the
    // ordered units wait (start_frame kStartPending) until then. coordinator_update(frame, global_frame, rng) composes the
    // waiting orders in creation order:
    //   land  - the split made at the order [port: positions of the order frame]: for each formation whose seed has
    //           PathFrameDelay > 0 one r' = int(0, PathFrameDelay), start = frame + acc + r' + 1, acc += PathFrameDelay
    //           (0x43c1b0, acc per order); other formations start at frame, or at frame + 61 - global_frame when
    //           global_frame <= 60 (the plan gate 2 FPS < now - F +0x1dc with F +0x1dc = 0 [M]); then one ctor draw
    //           int(1, FPS) per formation (0x43e5b0);
    //   space - the composition 0x5d58f0 (§4.6.4): candidates = the order's units still waiting (a squadron's fighters
    //           as its container); seed = nearest the goal (strict <); one ctor draw per formation; a nonzero role
    //           (Stationary_Space_Layer when not moving and set, else Space_Layer) is alone, a role-0 seed recruits by
    //           the box / speed-ratio rule; each fighter formation of it gets its first check at frame + FPS + r; a seed
    //           with max speed 0 stops the pass, the rest wait for the next update. Start = frame + the port's per-slot
    //           offset (n x SpacePathfindFrameDelayDelta).
    // Units that left the order (another order, stop, teleport, removal) drop out; a composition left empty draws
    // nothing. By default tick() runs it first; a host that calls it at its own step-10 point sets
    // set_deferred_composition(true).
    void set_deferred_composition(bool on) { deferred_compose_ = on; }
    void coordinator_update(uint32_t frame, uint64_t global_frame, SimRng& rng);
    size_t pending_compositions() const { return pending_.size(); }
    // The adopt 0x39bcb0 (§4.7.1) of a unit of this system, past the host's predicate (team member, locomotor kind,
    // builder, hyperspace): a unit without a coordinator gets one holding it where it is (no motion; Unit::adopted) and
    // the ctor draws int(1, FPS) at once. False, no draw: unknown, or it has a coordinator. stop_and_hold = 0x3a9880:
    // stop, leave every coordinator, adopt (one draw for a known unit).
    // `draw`: the drawn number.
    bool adopt(ObjectId id, SimRng& rng, int32_t* draw = nullptr);
    bool stop_and_hold(ObjectId id, SimRng& rng, int32_t* draw = nullptr);
    // cu8l t02 (CU8K_T02_T06_RE §2 / §3, A1_READINGS §28.9): the coordinator-system stop 0x4261f0 per unit - stop and leave
    // every coordinator, no draw (stop_and_hold = this + adopt). False: unknown unit.
    bool stop_and_leave(ObjectId id);
    // cu8l t02 (CU8K_T02_T06_RE §3 "movement lock", rule 6; A1_READINGS §28.8 step 2): the first movement lock's
    // Split_From_Formation 0x4f84e0 - a unit in a formation (a member of a formation of > 1 unit, or running a composed
    // move; not waiting for its composition, not an adopt's hold) gets a formation of its own: one ctor draw int(1, FPS)
    // at once, it keeps its current move and stays in the coordinator. False, no draw: unknown or in no formation (the
    // host then runs the adopt predicate).
    bool split_from_formation(ObjectId id, SimRng& rng);
    // cu8l t02 [port]: where a unit stands for the first lock - None (no coordinator: the adopt may take it), NoFormation (in
    // a coordinator without a formation of its own: waiting for its composition or held by an adopt), Formation (the split
    // applies). Unknown ids: None.
    enum class CoordinatorHold : uint8_t { None, NoFormation, Formation };
    CoordinatorHold coordinator_hold(ObjectId id) const;
    // cu8l t01 (CU8K_T02_T06_RE §1.2 / §4 rule 1): a self-registering locomotor's init (LandTeamContainer 0x5abac0,
    // SimpleSpace 0x625090) gives the new object its own coordinator holding a Move_To its own position: no formation and
    // no draw now. The coordinator composes at the next coordinator_update: land - one ctor draw int(1, FPS), no stagger
    // draw (no vanilla team container type has PathFrameDelay) and no start-frame change; space - the 0x5d58f0
    // composition (one draw per formation). `ids` = the object's units in this system (a land team container: its
    // members, one formation). Units that leave it first (another order, stop, teleport, removal) drop out; left empty it
    // composes nothing. False, nothing registered: no id is a unit of this system.
    bool hold_from_birth(std::span<const ObjectId> ids);
    // cu8l t03 (CU8K_T03_T08_T09_RE §1.10, §3 item 1, §4 item 6): "movement locked" 0x39ad40 rule 1 (the lock count obj
    // +0x3a8 > 0), asked by the space composition 0x5d58f0 for a seed candidate (key = a squadron's container id, else the
    // unit id): a locked seed still gets its own formation (one draw) but recruits nobody; candidates are not tested. The
    // host keeps the counts (the start fleet's hyperspace arrival). Unset: nothing is locked. Not saved (host state).
    // EngagementQueries::movement_locked.
    // s78n t10 (TACTICAL_COMBAT §5.4.6 port spec item 4, SPACE_AVOIDANCE §3.1): the space composition 0x5d58f0 tests the
    // world AABB 0x3982b0 of the seed and of each candidate - the model's collision bound through the object's yaw and
    // Scale_Factor (avoid_place; no model: [P, P + 0.1]), for a squadron container the union of its fighters' boxes [M:
    // the union rule] - and compares the box CENTRES. The host gives a unit's model and Scale_Factor: true with a null
    // model = the type has no model for the mode; false = no data, and [port] that candidate keeps the older stand-in
    // (the object position with Custom_Hard extents, else the radius). Unset: the stand-in for everyone. Called from the
    // serial coordinator update only. Not saved (host data, like the lock).
    using ModelBoundFn = std::function<bool(ObjectId unit, const AvoidModel*& model, float& scale)>;
    void set_model_bound_fn(ModelBoundFn fn) { model_bound_ = std::move(fn); }
    // OI tactical (crush, §5.5): owner changes (Change_Owner) and the relation test (player +0x370 table == 1 [M];
    // default: different non-negative players are hostile). The test is called from the serial crush pass only.
    bool set_owner(ObjectId id, int32_t owner);
    // the relation test is EngagementQueries::hostile. The engagement questions movement asks the battle host
    // (hostility, attack ranges, the fire test, the turret aim point, the movement lock) come from one interface the host
    // implements once and also hands to combat; null = the defaults of a world without a host (no_engagement). The object
    // must outlive the system. Transient (host setup): not saved, not hashed.
    void set_engagement(const tactical::EngagementQueries* q) { eng_ = q ? q : &tactical::no_engagement(); }
    const tactical::EngagementQueries& engagement() const { return *eng_; }
    std::span<const CrushEvent> crush_events() const { return crush_; }  // this tick (land)
    // s78n t20 batch 1 (MOVEMENT §5.4.5 item 2): the death-clone obstacles a collision push killed this tick (land; the
    // push 0x6859a0's first test, 0x391310(b, 1)), in the order of the pushes, each once. The host kills them by the
    // normal death after the tick and removes them (remove_unit).
    std::span<const ObjectId> push_kills() const { return push_kills_; }
    // mov1 t06 (BKR2_RE_ANSWERS Q3 [H], MovingVsStopped decision step 10, 0x685490): the formation attack blocks this
    // tick's decisions asked for, in decision order - the mover's formation gets a kind-3 block on `target` (flags 0, no
    // attack-move, no guard; +0x50 = 1) pushed over its move block (0x41fd30, which runs the attack slots and the plan).
    // The host issues them as land attack orders on the mover's formation after the tick.
    struct FormationAttack {
        ObjectId mover = -1;
        ObjectId target = -1;
    };
    std::span<const FormationAttack> formation_attacks() const { return formation_attacks_; }
    // mov1 t06 test seam: runs 0x685490 (mvs_hostile_in_way) for the live MovingVsStopped record of (mover, obstacle) as
    // step 10 would - true when an attack block was handed out (appended to formation_attacks). False without a record.
    bool test_step10_probe(ObjectId mover, ObjectId obstacle, uint32_t frame);
    // s78n t26.1 review: the units whose walk ended deployed this tick (Walk 0x16 -> 0x19 with the Deploy clip on its last
    // frame, tick_deploy; ascending id). The host sets that clip (AnimBehaviors::deploy_at_end) whatever clip plays then
    // (Deployed_Walk, a turn, an idle). Visual only: read in the same tick, not saved, not hashed.
    std::span<const ObjectId> deploy_pose_events() const { return deploy_pose_; }
    // L1 systems: Teleport (0x3a8f90; Start_Cinematic_Space_Retreat line-up, Lua Teleport): the unit stops (its
    // order is dropped) and is placed at `pos` / `z` with yaw `yaw_deg`; land: the collision tree entry moves; space:
    // a stationary occupancy track from `frame`. No draws. False when the unit is unknown.
    // s78n t18 (FIGHTER_FLYING §7.4, 0x3abb80): a land squad container takes its members along - each steering (or
    // suspended) member is put at `pos` + its old offset from the container, speed 0, its facing kept.
    bool teleport(ObjectId id, V2 pos, float z, float yaw_deg, uint32_t frame);
    // storyb t11 (STORYB_T17_HIDDEN_UNITS §5, Face_Immediate 0x394440 [H]): the unit's current heading := yaw_deg, nothing
    // else (no stop, no path or order change, no turn target, the secondary facing kept): retail's object orientation is
    // the locomotor's only current heading. A moving unit then steers back toward its path at its turn rate. False when
    // the unit is unknown. [port] a fighter's flight state keeps its own yaw.
    bool set_heading(ObjectId id, float yaw_deg);
    // tru2 t02 (TRU1_C_RE §2.1, locomotor vf +0x218 [H call, M kind]: a turn-in-place path the locomotor runs over later
    // frames): space, a non-fighter unit drops its order (as stop) and turns in place to `yaw_deg` at its turn rate x the
    // layer's TurnInPlaceSlowdown, as the arrival turn does (the turn starts at frame + 1; arrived when done). #88
    // (TRL2_A_RE_ANSWERS Q4.2 [H]): a fighter (FIGHTER_LOCOMOTOR 0x5cb490) only in Dead_Stop 0x1F stores the heading as
    // its Dead_Stop orientation (0x20acd0 of the heading: roll 0, pitch 0, yaw in [0, 360)), keeping its path; in any
    // other state it does nothing (false); a squadron id (TEAM_LOCOMOTOR 0x62fe10) forwards the call to every member
    // (true). #90 land (WALK_LOCOMOTOR 0x61e4b0 [H]: a one-node kind-5 path record at the unit's position whose node
    // carries the heading; the walk ends it at once and runs the arrival turn): a Walk unit (LocomotorKind::Default, not
    // air, not a team container) takes `yaw_deg` as its final facing and the arrival turn (land_arrival_turn: no turn
    // within the threshold, otherwise 0x0F-0x11 at its turn rate from rest) - true. [port] only an idle one (no goal,
    // not pushed, not deploying); a moving one is refused (retail would run the record on top of its path). [port] a
    // land team container (retail 0x5ad3f0: the same record plus vf +0x148(0)) is refused (false). Bike, Flying, JetPack
    // and LandBomber have the empty stub 0x13b7d0 (false); so does LAND_TEAM_INFANTRY_LOCOMOTOR, which the port maps to
    // Default - the caller filters that token. False when the unit is unknown. No draws.
    bool turn_in_place(ObjectId id, float yaw_deg, uint32_t frame);
    // S7 t06 / t14 (MOVEMENT §3.1.1, 0x3a9910): swap a Uses_Multiple_Locomotors unit to its secondary locomotor (true)
    // or back to its primary (false); see "multi" in the header comment. Returns false when the unit is unknown, the mode
    // is space, or the type has no Uses_Multiple_Locomotors / no JETPACK Secondary_Locomotor_Name
    // (UnitDesc::has_secondary_locomotor); true otherwise (also when that locomotor is already active, which changes
    // nothing). The host calls it before the JET_PACK ability's move. No draws.
    bool use_secondary_locomotor(ObjectId id, bool secondary);
