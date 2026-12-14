// MovementSystem member declarations. Included inside the class in movement_system.hpp.
    // ---- REMAINING_GAPS §4.2-4.7
    // Threat at a point for an owner (TacticalPerceptionGrid point query 0x653ff0); const and thread-safe (planning
    // runs in parallel). Unset: threat factor 1.
    using OwnerThreatFn = std::function<float(int32_t owner, V2 p)>;
    void set_threat_fn(OwnerThreatFn fn) { threat_ = std::move(fn); }
    void set_anim_length_fn(AnimLengthFn fn) { anim_len_ = std::move(fn); }
    // Land air units: the planning box (set_box = the playable box) and the map floor (0x136650; default none).
    SpaceOccupancy& air() { return air_; }
    // the planner request (MOVEMENT §2.1 request record) plan_land would build for land air unit `id` at `frame`
    // (threat hook left null). False when the unit is unknown or not a land air unit.
    bool air_request(ObjectId id, uint32_t frame, SpaceRequest& out) const;
    void set_map_floor(float z) { map_floor_ = z; }
    // Attack target of a flying unit (strafe re-issue) or fighter (0x1E). False when the unit is unknown.
    bool set_attack_target(ObjectId id, bool has, V2 pos = {}, float z = 0.0f);
    // Flying 0x26 Circling around `centre` (radii +0x280 / +0x284) until the next move order.
    bool circle(ObjectId id, V2 centre, float z, float rmin, float rmax);
    // FIGHTER_FLYING §6.5: Start_Circling (vf +0x278) around a target OBJECT (a mover of this system, else
    // FlyingHooks::object_position), radii rmin / rmax > 0. Called by the CableAttackAbilityClass start. No draws.
    bool start_circling(ObjectId id, ObjectId target, float rmin, float rmax);
    // #266 (Stop_Circling, locomotor vf +0x280 = 0x63d0a0 [H], read 2026-11-26): a flying unit in FlyCircling (0x26) drops
    // its circle target (+0x278 := 0, the target's removal listener detached) and moves once by its last per-frame
    // displacement (P += V, z included). The state stays 0x26: the unit flies straight on (the circle step without a
    // target) until an order plans a path (0 -> 0x13) or a Stop / place takes it to 0x27. Called by the cable at Drop + Pull
    // (0x6f3180 state 4) and when the circled target is removed (remove_unit / object_removed: the signal 0x28 listener
    // 0x63b900). False (nothing done) when `id` is not a flying unit in FlyCircling.
    bool stop_circling(ObjectId id);
    // FIGHTER_FLYING §6: flying host hooks (special_locomotors.hpp FlyingHooks; all optional).
    void set_flying_hooks(FlyingHooks hooks) { fly_hooks_ = std::move(hooks); }
    // FIGHTER_FLYING §6.3.1 clearance query (0x63b640) over this system's movers, for FlyingHooks::clearance: returns
    // max(M, clearance_top of every Corvette-layer (4) mover whose entry the flyer's footprint from -> to hits).
    // `info` supplies the type data per object (the flyer's half-extents included). Layer: object_tracking_layer with
    // the mover's locomotor kind / state, moving = speed > 0 or a goal, Space_Layer = UnitDesc::space_layer_type. The
    // flyer is not excluded. Movers in ascending id (the result is a max: order-independent). Const, no draws.
    // [port] the tracking record of every mover exists (retail: made at its first path change); the entry is the
    // mover's current position (s = e, no ring slice: the tracked positions at the slice bounds are not modelled) and
    // facing; entry half-extents = the type's query half-extents [M].
    float clearance_query(ObjectId flyer, FlyVec3 from, FlyVec3 to, float min_height, const ClearanceInfoFn& info) const;
    std::span<const ObjectId> despawned() const { return despawned_; }  // this tick: land bombers at path end
