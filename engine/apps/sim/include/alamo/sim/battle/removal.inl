// TacticalBattle member declarations. Included inside the class in tactical_battle.hpp.
    void unit_gone(TacticalMode& mode, Unit& u);  // container bookkeeping after a death / retreat
    // #820: a battle unit leaves the battle through remove_unit. The cause picks, by removal_policy, which systems are
    // told; the order is fixed: the unit's flag (dead, or retreated), hangars, abilities, [before_destroy], an early store
    // removal, hover, movement (+ object_removed for a unit without a mover), damage tracking, [before_container], the
    // container bookkeeping (unit_gone), a late store removal. The per-cause table is pinned by alamo_sim_unit_removal_tests
    // (#819); a difference between causes is kept as it was (the drift questions are on #819).
    enum class RemovalCause : uint8_t {
        Death,              // process_death (Die, and Remove_From_World's silent form)
        Retreat,            // remove_retreating
        SilentKill,         // bt_kill_silently (Despawn, pad upgrade kill list, bomber despawn, hangar orphans)
        PadSale,            // tactical_sell
        GarrisonKill,       // s4_apply Killed, an occupant without a combat entry
        HyperspaceDeath,    // the L1 jump-out Killed event, parent link kept
        HyperspaceRetreat,  // the L1 jump-out Killed event, parent link cleared
        PadReplace,         // pads_tick: the under-construction object replaced by the finished one (the site destroys it later)
    };
    enum class RemovalDestroy : uint8_t { None, Early, Last, LastIfAlive };
    struct RemovalPolicy {
        bool retreat = false;  // the unit is marked retreated (else dead, one fewer alive in its participant)
        bool hangar = false, abilities = false, hover = false, movement = false, object_removed = false, damage_tracking = false;
        RemovalDestroy destroy = RemovalDestroy::None;
    };
    RemovalPolicy removal_policy(RemovalCause cause) const;
    void remove_unit(TacticalMode& mode, Unit& u, RemovalCause cause, const std::function<void()>& before_destroy,
                     const std::function<void()>& before_container);
    void remove_unit(TacticalMode& mode, Unit& u, RemovalCause cause) { remove_unit(mode, u, cause, nullptr, nullptr); }
    // S10-int steps
    void apply_speed_factors();
    std::vector<float> retreat_pursue_factors() const;  // per player (MOVEMENT §3.4 item 6)
    // s78n t18 review: the movement system's pair gates / "hidden" from the garrison state (tactical_battle_movement_tick.cpp): every
    // tick, after garrison events, at the tick end and after a load.
    void feed_pair_gates();
    // s78n t20 (MOVEMENT §5.4.3 - §5.4.5, MovementSystem::set_collision_info): every land mover's current target (a squad
    // member's target counts for its container; a target inside a squad is named by its container), attack range,
    // "short-range" and hero-clash state, before each movement tick (the tick is its only reader).
    void feed_collision_info(const objects::ObjectStore& store);
    void drop_locked(std::vector<objects::ObjectId>& ids) const;  // OI follow-up t03: group moves skip locked units
