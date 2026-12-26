// MovementSystem member declarations. Included inside the class in movement_system.hpp.
    // ---- space fighters (legacy docs/re/FIGHTER_FLYING.md §2-§5; fighter.hpp)
    // Squadron (team container C): members in team index order (members[0] = the leader), slot offsets, tolerance.
    // Creates or replaces (cells, D and the target of an existing squadron are kept). Members must be fighter units;
    // others are skipped; a fighter leaves its previous squadron. False when no member qualifies.
    bool set_fighter_squad(const FighterSquadDesc& desc);
    bool remove_fighter_squad(ObjectId id);
    // The formation attack target of a squadron container or of a fighter without one (a member id addresses its
    // squadron). An unset target (id < 0, !point) clears it. The only target source of the fighter locomotor (the point
    // target of set_attack_target is not read by fighters).
    bool set_fighter_target(ObjectId id, const FighterTarget& t);
    bool set_fighter_params(ObjectId id, const FighterParams& p);  // Max_Thrust, Minimum_Follow_Distance, attack range
    void set_fighter_avoid_fn(FighterAvoidFn fn) { favoid_ = std::move(fn); }
    // the fighter formations' host data (fog, attack targets, range, non-mover positions; FighterFormationHooks).
    // The fighter formation API itself is below (fighter_formation / fighter_push / fighter_pop).
    // [port] entry to Dead_Stop 0x1F (the retail writer is untraced, "probably the Stop order"): stored orientation =
    // the current one, the path is dropped.
    bool fighter_dead_stop(ObjectId id);
    // S7 t28 (A1_READINGS §33.4, FIGHTER_FLYING §4.10 E): a guard of a moving object. fighter_copy_path gives squadron
    // `squad` (or a solo fighter) `from`'s space path (0x40dbc0) with every member's waypoint index at from's (S7 t35,
    // A1_READINGS §33.4.1 [port: from's next waypoint by playback time]); each member's goal = the path end; idle / moving
    // members fly it (Moving 0x1B), members in combat keep their state. False (nothing changed) when `from` is a fighter
    // or follows no path.
    bool fighter_copy_path(ObjectId squad, ObjectId from, uint32_t frame);
    // ---- fighter formations (FighterFormation block stacks, FIGHTER_FLYING §4.11; fighter_formation.cpp) ----
    // Per tick (space, before the fighter pass; formations in ascending key, serial): state 0 / 5 -> plan the top (a move
    // of the members to the top's goal point), state 1; state 1 -> the arrival 0x423760 (every member done: n = 1 ->
    // state 3; n >= 2 -> an object top stays (state 3), a 0x04 position top pops only when blocks[n-2] has 0x08, any other
    // position top pops), then 0x4192b0 once per FPS frames; state 3 -> with one block +0x240 := 1 and the hidden-goal
    // rule (C 3), then 0x410a60 on the same timer. Details: fighter_formation.cpp.
    const FighterFormation* fighter_formation(ObjectId key) const;  // null without one (key = squadron or solo fighter)
    // Push 0x41fd30 of an auto attack block (LocomotorCommon 0x42d0f0 -> 0x41cf70): {kind 3, `object`, hard point,
    // flags 0, push class "auto", +0x5d = 1} on the formation of `key`, after the pre-pop (B 1). False (nothing changed)
    // without a formation, for a block naming a fighter inside a squadron (D 1) or an unknown object. The formation plans
    // toward it (state 0) on the next tick.
    bool fighter_push(ObjectId key, ObjectId object, int32_t hard_point = -1);
    // Pop 0x4105a0 (n > 1 only; side effects B 1). False when nothing was popped.
    bool fighter_pop(ObjectId key);
    // Issue_Degenerate_Move 0x4f7360 (the adopt 0x39bcb0): replaces the key's formation by one that has already arrived at
    // `at`, its only block. False without a live fighter. `next` = the first re-check frame (the ctor draw's timer).
    bool fighter_hold(ObjectId key, V2 at, uint32_t next);
    // s78f review (§4.11 B 1 "new group move"): a group move of `order.units` that moves nobody now (an attack order whose
    // fighters are already in range): each fighter formation is replaced by one holding the order's block, as move()
    // does, in state 1 (the members' current paths stand for the plan [port]). No unit moves. The group move's
    // composition still runs at the next coordinator update (its ctor draws, the fighter formations' first check).
    void fighter_new_order(const MoveOrder& order, uint32_t frame);
    // s78f review: an object that is not a unit of this system (a station, a structure) is gone: blocks naming it are
    // converted / removed as at a unit's removal (listener 0x4f77e0, fform_removed).
    void object_removed(ObjectId id) {
        fighter_removed(id);
        circled_removed(id);  // #266
    }
    void set_fighter_formation_hooks(FighterFormationHooks hooks) { fhooks_ = std::move(hooks); }
    std::span<const FighterEvent> fighter_events() const { return fevents_; }  // this tick
    // Save / load access (the grids' membership and the per-unit / per-squadron fighter state are sim state).
    const FighterCellGrids& fighter_grids() const { return fgrids_; }
    FighterCellGrids& fighter_grids() { return fgrids_; }
    const FighterState* fighter_state(ObjectId id) const;
    FighterState* fighter_state(ObjectId id);
    std::span<const FighterSquad> fighter_squads() const { return squads_; }
    FighterSquad* fighter_squad(ObjectId id);
