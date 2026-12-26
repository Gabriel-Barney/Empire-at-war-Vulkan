// TacticalBattle member declarations. Included inside the class in tactical_battle.hpp.
    // S7 fighters (legacy docs/re/FIGHTER_FLYING.md; tactical_battle_fighters.cpp): squadrons / params into the MovementSystem,
    // the combat target as the formation attack target, the locomotor's Provoke / Retarget orders back into combat.
    void fighter_sync();
    void feed_fighter_target(const Unit& u, const objects::ObjectStore& store);
    void forward_fighter_events();
    objects::ObjectId fighter_combat_unit(objects::ObjectId id) const;  // a squadron container -> its leader
    // S7 t22 (FIGHTER_FLYING §4.9): the formation records (FighterFormationRecord, sorted by key, saved in battle.state).
    // fighter_order: a move / attack order of `ids` (fighters only; members map to their squadron) replaces their
    // formation (flags 0x01 attack-move / 0x02 guard, slot goal, object block); fighter_order_clear: Stop.
public:  // #817 BattleAi host interface
    void fighter_order(std::span<const objects::ObjectId> ids, uint8_t flags, Vec3 goal, objects::ObjectId goal_object = kNoObjectId);
private:
    void fighter_order_clear(std::span<const objects::ObjectId> ids);
    // The adopt's formation of an unordered squadron: holding at the object's position. `r` = the ctor draw (its first check).
    void fighter_hold(const objects::ObjectStore& store, objects::ObjectHandle h, int32_t r);
    // Stop's re-adopt (0x4261f0) of the fighters among `ids` whose type has MoveAttackWhileStopped: once per squadron.
    void fighter_stop_adopt(const TacticalMode& mode, std::span<const objects::ObjectId> ids);
    bool attack_while_stopped(uint32_t type) const;  // 0x397160: the type's MoveAttackWhileStopped
    objects::ObjectId fighter_key(const Unit& u) const;  // the squadron container's id (TEAM container), else the unit's
    // The push (§4.9 step 2): the squadron's unlocked auto target -> a new auto attack block when it is not the formation
    // goal already and the chase test (fighter_chase_test) passes. Returns the newest live, hostile pushed block.
    objects::ObjectId fighter_push(const Unit& leader, objects::ObjectId key, const objects::ObjectStore& store);
    objects::ObjectId fighter_goal_key(objects::ObjectId id) const;  // a squadron member -> its container, else id
    bool fighter_goal_live(objects::ObjectId key, const objects::ObjectStore& store) const;
    const tactical::movement::FighterSquad* fighter_squad_c(objects::ObjectId id) const;  // read-only squadron lookup (parallel scans)
    // ---- one chase-input builder (FIGHTER_FLYING §4.10 A, 0x4160a0) for land formations and fighters ----
    // ChaseOrder: the formation facts the test reads, gathered by the land adapter (land_chase) or the fighter adapter
    // (fighter_chase_order); chase_inputs turns them into FighterChaseInputs (ranges from the per-type cache); the caller adds
    // the candidate facts, and chase_answer runs the test and gives Rr. Land / space differences are the adapters' values:
    // `moving` (land: the mover has a goal; space: has a goal and has not arrived, the documented port difference), the
    // order goal (space only, `order_goal_live`), unit and goal positions (land: the mover's 2D view; space: the leader's
    // store position and the order block's goal).
    struct ChaseOrder {
        uint8_t first_flags = 0;    // the first block's flags (Rr, the attack-move branch)
        uint8_t flags = 0;          // the order block's flags (guard)
        bool moving = false;
        bool live_push = false;     // a live pushed auto block is the last block
        bool goal_object = false;   // the order block names an object
        bool order_goal_live = false;  // space: the combat order goal is live
        objects::ObjectId guarded_mover = kNoObjectId;  // the guard block's object as a movement unit (its moving test)
        Vec3 unit, goal;            // u's position; the slot goal (following a live goal object)
        uint32_t range_type = 0xFFFFFFFFu;  // the chase ranges' type
        float attack_range = 0.0f;
    };
    FighterChaseInputs chase_inputs(const ChaseOrder& o) const;
    static uint8_t chase_answer(const FighterChaseInputs& ci, float& rr);
    // Guard_Chase_Range, Idle_Chase_Range, Attack_Move_Response_Range, Autonomous_Move_Extension_Vs_Attacker of type `ty`:
    // the cache when filled, else read from the type data (same values; the parallel scans never write). fill: serial.
    std::array<float, 4> chase_ranges(uint32_t ty) const;
    void chase_ranges_fill(uint32_t ty);
    // The fighter adapter (fighter_scan_range and fighter_push): record `r` of squadron leader `leader` (members: the
    // squadron, else the leader). Also gives the facts the candidate test reads.
    struct FighterChaseFacts {
        ChaseOrder order;
        const Unit* guarded = nullptr;
        std::span<const objects::ObjectId> members;
        objects::ObjectId order_goal = kNoObjectId, goal_key = kNoObjectId, last_push = kNoObjectId;
    };
    FighterChaseFacts fighter_chase_order(const FighterFormationRecord& r, const Unit& leader, std::span<const objects::ObjectId> members,
                                          const objects::ObjectStore& store, float attack_range) const;
    // The candidate facts for target `cand` (its goal key `tk`, position `at`): candidate_is_goal and candidate_attacker.
    void fighter_chase_candidate(const FighterChaseFacts& f, objects::ObjectId cand, objects::ObjectId tk, Vec3 at,
                                 FighterChaseInputs& ci) const;
    uint32_t fighter_chase_type(const Unit& leader, bool squad) const;  // the squadron type, else the fighter's
    // S8 t17 (FIGHTER_FLYING §4.10 A): 0x4160a0(F, u, c, &Rr) for combat's scan (EngagementQueries::scan_range);
    // read-only (combat's parallel gather phase). c = kNoObjectId: the scan cube test.
    uint8_t fighter_scan_range(const objects::ObjectStore& store, objects::ObjectId member, objects::ObjectId candidate, float range,
                               float& rr) const;
    // enter_idle (§4.7 step 4): fighters that entered Idle during the movement tick drop their (team) combat target.
    void fighter_enter_idle();
    void fighter_formation_hooks();  // MovementSystem::set_fighter_formation_hooks (space setup)
