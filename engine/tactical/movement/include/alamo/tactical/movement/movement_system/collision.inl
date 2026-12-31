// MovementSystem member declarations. Included inside the class in movement_system.hpp.
    // ---- s78n t18 (MOVEMENT §5.2 item 5 / §5.3 "Pair gates"): no collision object for a gated pair ----
    // A pair gets no collision object when either side is hidden (+0x3a7: garrisoned; such a unit is no layer object at
    // all), when either one's garrison host is the other (all three tests, from the garrison order until the unit's next
    // order), when a raised hover unit meets a grounded one (MovingVsMoving needs equal raised state; a raised mover's
    // MovingVsStopped needs a raised obstacle; a grounded mover takes a raised standing unit; StoppedVsStopped ignores
    // it). There is no parent, attachment or own-team rule. The gates sit inside the contact tests: a gate that starts
    // later does not by itself cancel a live record; it acts where a state re-runs the test. Not movement units in the
    // port, so not tested here: landing transports (taking off / the units they unloaded) and build pads.
    //   set_pair_gate(id, host, hidden): the unit's garrison host while it walks to it or enters it (GarrisonDataPack +0xc
    //     in states 1 / 2 / 5; -1 none) and whether it is hidden (a squad container whose whole squad is inside). Host-set
    //     every tick before tick(); transient (not saved, not hashed). A hidden unit does not walk and ignores move orders,
    //     so the host also sets it whenever its garrison state changes and right after read() (s78n t18 review: an order
    //     given between a load and the next tick meets the same gates as in the saving run). pair_gate() reads them back
    //     (false: unknown unit).
    //   set_garrison_exit(id, host): the host a unit has just left (state 4 on): kept until the unit's next move order or
    //     stop, or the arrival of its current (walk-out) move if that comes first; Teleport does not clear it. Saved and
    //     hashed while set. False: unknown unit.
    bool set_pair_gate(ObjectId id, ObjectId garrison_host, bool hidden);
    bool pair_gate(ObjectId id, ObjectId& garrison_host, bool& hidden) const;
    bool set_garrison_exit(ObjectId id, ObjectId host);
    // s78n t26.1 (MOVEMENT §3.2.1 item 1): (unit, host) of every walk-out move that finished since the last call (a unit
    // with a set_garrison_exit host arrived); the host runs the garrison host's +0xf8 hook (the cap test, d = 0). Drained
    // every tick, not saved (empty between frames).
    std::vector<std::pair<ObjectId, ObjectId>> take_exit_arrivals();
    // ---- s78n t20 (MOVEMENT §5.4.3 - §5.4.5, §1.5.1): what the land collision decisions read from the host ----
    // The unit's current target 0x397a40 (its formation's, else its own acquired one; -1 none) with its position, the
    // unit's attack range 0x3749d0, the target's radius 0x397780 when the unit has a weapon (else 0), "short-range"
    // 0x372210 (Targeting_Max_Attack_Distance <= Melee_Cutoff_Range) and "in a hero clash" (+0x3b4). Host-set every tick
    // before tick() for every land unit and squad container, like set_pair_gate: transient (not saved, not hashed - the
    // decisions it feeds are), so the host sets it again right after read(). Default: no target, range 0, no clash.
    struct CollisionInfo {
        ObjectId target = -1;
        V2 target_pos;
        float attack_range = 0.0f;
        float target_radius = 0.0f;
        bool short_range = false;
        bool hero_clash = false;
    };
    bool set_collision_info(ObjectId id, const CollisionInfo& info);
    // the info the host set last (false for an unknown id; tests).
    bool collision_info(ObjectId id, CollisionInfo& out) const;
    // The radius 0x397780 of a land unit: sqrt(HX^2 + HY^2) of the joint slot box for a squad container, the soft
    // footprint radius for any other unit; 0 for an unknown id.
    float collision_radius(ObjectId id) const;
    // The unit's top path record (the collision-owned path above its order path): its points (travelled ones included)
    // and the hold tags of its waypoints; empty without one.
    std::span<const V2> top_path(ObjectId id) const;
    std::span<const HoldTag> top_tags(ObjectId id) const;
    // s78n t23 (MOVEMENT §5.3 "When the deployed pair is used"): the footprint rectangle's half extents 0x396850 and the
    // half width across 0x396b70 of a land unit in its current deploy state; (0, 0) / 0 for an unknown id.
    V2 collision_half(ObjectId id) const;
    float collision_half_width(ObjectId id) const;
    // Hover state (pack +0x2a8) of a Walk unit whose type has Hover_Height: 0 grounded (spawn), 2 rising (set by the
    // start of a move while not raised, after any turn in place on the ground: z climbs by the max speed per frame to
    // the ground + Hover_Height, then is 1 raised, standing at the ground + Hover_Height), 3 lowering (hover_lower: a
    // GARRISON_HOVER host whose slot a unit reserves, or that is asked to eject - the host stops it first; z falls back
    // to the ground, then 0; its walk does not run meanwhile and it rises again at its next move). s78n t20 batch 2: z
    // (UnitView::z) is the unit's height. Only "raised" (1) counts in the gates. hover_lower: false for an unknown unit
    // or a type without Hover_Height.
    bool hover_lower(ObjectId id);
    uint8_t hover_state(ObjectId id) const;
    // The container has a current target (0x397a40(K, 0) [M]): its members do not recover to their slots while it idles.
    // Set by the host every tick before tick(); saved and hashed. False: not a team container.
    bool set_team_target(ObjectId container, bool has_target);
    // The member's start delay (pack +0xe4; FIGHTER_FLYING §7.3 item 2): drawn (synced int [0, Max_Move_Frame_Delay], team
    // index order) when its stopped container (speed 0) gets a move order; counts down while the container turns in
    // place or moves (the member stands); braking ignores it. 0 for a non-member.
    uint32_t team_start_delay(ObjectId member) const;
    // ---- s78n t14 part B (FIGHTER_FLYING §7.1 / §7.5): fleeing and the member collision steering vector ----
    // Scatters_From_Crushers (Faction +0x2f88) of an owner's faction, for 0x5c8890 (with the container's SPREAD_OUT off).
    // Called from the serial collision passes only. Unset: every owner scatters (FoC: every faction but the Empire).
    using ScattersFn = std::function<bool(int32_t owner)>;
    void set_scatters_fn(ScattersFn fn) { scatters_ = std::move(fn); }
    // The squad flees (0x39a5b0): the container's current path is a crush-flee push (kind 7). False: not a team container.
    bool team_fleeing(ObjectId container) const;
    float infantry_flee_factor(ObjectId member) const;
    // The collision steering vector 0x509810 of steering member `member` for the unnormalised heading `dir` (FIGHTER_FLYING
    // §7 step 6), from the current positions and its container's collision objects in list order: per object the weight
    // (MovingVsMoving 1, MovingVsStopped 2, StoppedVsStopped 3) and the vector - s78n t18 (§7.5 corrections): a
    // MovingVsStopped object gives one on the obstacle's side in every state and on the mover's side only in Repulsion, a
    // MovingVsMoving object on both sides in Repulse only - the side steps 0x5c71a0 away from the other participant, or
    // that participant's members when it is a squad container, x clamp(speed / max speed, 0, 1); objects whose vectors
    // fail the 25-unit passability probes are dropped; best = the largest weight (a tie: the longer vector), plus every
    // other kept vector with dot(best, v) >= -0.5 (retail's index quirk copied). Side step of a against b: t = clamp(1 -
    // |a - b| (3-D) / ((r_a + r_b) x 1.3), 0, 1) with r = the soft footprint radius (0x397780 of a non-container); with L
    // = (r_a + r_b) x 1.3 and left = (-dir.y, dir.x), a side is free when the segment B -> B + L side and the corridor
    // from B + L side - L dir to B + L side + L dir pass a's movement class; b on a's right and left free -> + t left,
    // else right free -> - t left, else 0. The steering tick calls the same code with the start-of-tick positions. A Walk
    // unit that is no squad member adds the same vector (key: itself) to its heading on every leg but the last
    // (MOVEMENT §5.4.1; `member` may be such a unit here). {0, 0}: unknown unit / no objects.
    V2 team_member_avoid(ObjectId member, V2 dir) const;
    // s78n t26 closing review: 0x5c6d40(a, dir, b, 1.0) without the speed ratio (the side steps of `a` against `b`, or
    // against b's members when b is a squad container) at the current positions; {0, 0} for an unknown unit. For tests.
    V2 pair_side_step(ObjectId a, ObjectId b, V2 dir) const;
    void hash_speed(StateHasher& h) const;
    // ---- s78l t02 (MOVEMENT §3.5.1 "Arrival turn, details"): clips of the Walk arrival turn ----
    // Every clip play the arrival turn asks for this tick, ascending id (at most one per unit and tick). The clip data
    // (frame count, fps) comes from set_deploy_clip_fn's hook (any anim id; no data = the model has no such clip, which
    // is then never played); the turn times each clip itself (fps / 30 x speed clip frames per sim frame, "in its last 2
    // frames" = position >= count - 2), so the host only draws: play `anim` with index 0xFFFF (a synced variant draw
    // when the clip has >= 2 variants), loop 0, at `speed` (begin / band / end clips: the blend globals 0x140b398fc /
    // 0x140b39900; the plain TURNL / TURNR clip of a unit without Has_Pre_Turn_Anim: blend min(|e| / r x 0.03333, GC
    // cap) carried in `blend`, speed 1). `idle` = the turn popped the path: play the default idle type (TACTICAL_COMBAT
    // slot 47; index 0, loop Loop_Idle_Anim_00) unless the unit burns or the pack flag +0x2b3 is set (host tests).
    // Drained by take_turn_clip_events() right after each tick (not saved); tick() clears the list first, so events not
    // taken are dropped at the next tick.
    struct TurnClipEvent {
        ObjectId id = 0;
        int32_t anim = -1;  // kAnimNone with `idle`
        float speed = 1.0f;
        float blend = -1.0f;  // >= 0: the TURNL / TURNR blend of a unit without Has_Pre_Turn_Anim; -1: the clip's global
        bool idle = false;
    };
    std::vector<TurnClipEvent> take_turn_clip_events();
    void register_speed_crc(CrcRegistry& registry, const std::string& name) const;
