// TacticalBattle member declarations. Included inside the class in tactical_battle.hpp.
    // ---- land formation records (LandFormationRecord; tactical_battle_land_engage.cpp) ----
    // land_order: a land order of `ids` (members map to their mover) replaces their record; land_order_clear: Stop.
    void land_order(std::span<const objects::ObjectId> ids, uint8_t flags, Vec3 goal, objects::ObjectId goal_object = kNoObjectId);
    void land_order_clear(std::span<const objects::ObjectId> ids);
public:  // #817 BattleAi host interface
    const LandFormationRecord* land_formation(objects::ObjectId mover) const;
private:
    // 0x4160a0(F, u, c, &Rr) on land (BKR1 Q8 [H]; FIGHTER_FLYING §4.10 A without the Space_Layer gate) for mover record `r`
    // and its TARGETING unit `unit`; c = kNoObjectId: the scan cube test. Read-only (combat's parallel gather calls it).
    uint8_t land_chase(const objects::ObjectStore& store, const LandFormationRecord& r, objects::ObjectId unit, objects::ObjectId cand,
                       float range, float& rr) const;
    // combat's scan-range query on land (Get_Scan_Range 0x566f50 steps 3 / 4, candidate acceptance): `unit`'s mover record
    uint8_t land_scan_range(const objects::ObjectStore& store, objects::ObjectId unit, objects::ObjectId cand, float range, float& rr) const;
    // Service_Land 0x634810's Auto_Engage (LocomotorCommon 0x42d0f0) per record, the auto block's checks (0x4192b0 step 4 /
    // 0x410a60 with n = 2) and pops, and the land kUnitScanQuery flags. Serial, ascending mover, before the attack blocks.
    void land_engage_service(TacticalMode& mode, SimRng& rng);
public:  // #817 BattleAi host interface
    bool land_auto_pushed(objects::ObjectId unit) const;  // the unit's mover record holds an auto block
private:
    std::vector<objects::ObjectId> land_mover_units(objects::ObjectId mover) const;  // a squad's members, else the mover
    objects::ObjectId land_mover_target_unit(objects::ObjectId mover);  // its TARGETING unit (the container, else the lead)
    // Push 0x41fd30 of an auto / step-10 attack block on object t (unit tu: the record's TARGETING unit)
    void land_push(TacticalMode& mode, LandFormationRecord& r, objects::ObjectId tu, const Unit& t, SimRng& rng);
    void land_pop(TacticalMode& mode, LandFormationRecord& r, SimRng& rng);  // 0x4105a0 of the auto block: the order resumes
    bool land_pop_enter_wait(LandFormationRecord& r);  // #510: state 5 (0x422e50): true = r waits (state 6), else re-plan now
    bool land_members_still(const LandFormationRecord& r) const;  // #510: no member's locomotor moves (vf +0x1a8 / +0x1c0)
    void land_replan(TacticalMode& mode, LandFormationRecord& r, SimRng& rng);  // the members move / attack to the top block
    // #489: the shift-queued land move into the movers' block stacks (0x420f70); returns the ids left to the host queue
    std::vector<objects::ObjectId> land_waypoint_append(TacticalMode& mode, std::span<const objects::ObjectId> ids, float x, float y,
                                                        float facing, uint8_t flags);
    void land_waypoint_service(TacticalMode& mode, SimRng& rng);  // #489: the arrival pops (0x423760) of the land stacks
    void land_waypoints_drop_locked();  // #489: a movement-locked mover loses its queued waypoints (as its host queue)
    void land_run_top(TacticalMode& mode, std::span<const objects::ObjectId> movers, SimRng& rng);  // plan the new top
    void land_pop_effects(const tactical::movement::FighterBlock& t, objects::ObjectId mover);  // #491: Pop's member loop
    // #490: the guard follow's 30-frame check drops a guard top with waypoints below it once the guarded object stops
public:  // #817 BattleAi host interface
    std::vector<objects::ObjectId> land_guard_pop(TacticalMode& mode, std::span<const objects::ObjectId> movers, objects::ObjectId target,
                                                  SimRng& rng);  // -> the movers whose guard was dropped
private:
    static constexpr float kLandPatrolRadius = 20.0f;  // 0x420f70: the land patrol-loop radius (space 80)
    uint32_t land_type_of(objects::ObjectId mover) const;
    // cmb1 review: a block's object as a live unit - the unit, or for a land TEAM container its first live member ([port],
    // as attack_lead); nullptr when gone. goal_member: `id` is the object or one of its container's members.
    const Unit* land_goal_unit(const objects::ObjectStore& st, objects::ObjectId id) const;
    bool land_goal_member(objects::ObjectId goal, objects::ObjectId id) const;  // the chase ranges' type: the unit's, a squad container's company
