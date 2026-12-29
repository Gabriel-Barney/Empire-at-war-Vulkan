// TacticalBattle member declarations. Included inside the class in tactical_battle.hpp.
    // #2315: the unit facts movement, combat and abilities copy from each other (speeds, targets, positions, squad links,
    // garrison gates). refresh_unit_facts is the only entry: a caller names the moment, and the module knows which copies
    // are stale then (the table in tactical_battle_unit_facts.cpp, with the reason for every copy a moment leaves as it is).
    // The moments of the tick are named by services in the order of the services graph; a moment with other services
    // between its derivations has one step per service.
    enum class FactMoment : uint8_t {
        TickStart,        // before this tick's orders
        MovementSpeeds,   // the movement tick, step 1: before the fleet groups scale the speeds
        MovementContacts, // step 2: after them
        MovementTargets,  // step 3: after fighter_sync registered the new squadrons
        CombatTick,       // after the movement tick, before the combat tick; also raises signal 0x29 (a jetpack swap)
        TickEndSwaps,     // the end of the tick, step 1: after the queues, before victory; also raises signal 0x29
        TickEnd,          // step 2: after this tick's deaths and retreats
        GarrisonChange,   // after a batch of garrison events (s4_apply), in a tick or between two
        HeroClashChange,  // a hero clash started or ended
        ScriptRemoval,    // a script killed or despawned a unit, mostly between two ticks
        SquadronAdopted,  // a new squadron joined the movement system at its creation (fighter_hold)
        AfterLoad,        // every part of a save is read (finalize_load)
    };
    // The tick's moments read the running tick's mode and worker pool; GarrisonChange, ScriptRemoval and SquadronAdopted
    // also run between two ticks, AfterLoad only there.
    void refresh_unit_facts(FactMoment moment);

    // The derivations, called by refresh_unit_facts only: tactical_battle_movement_tick.cpp (into the movement system),
    // tactical_battle_combat_sync.cpp and tactical_battle_unit_facts.cpp (into the combat system).
    void apply_speed_factors();
    // s78n t18 review: the movement system's pair gates / "hidden" from the garrison state.
    void feed_pair_gates();
    // s78n t20 (MOVEMENT §5.4.3 - §5.4.5, MovementSystem::set_collision_info): every land mover's current target (a squad
    // member's target counts for its container; a target inside a squad is named by its container), attack range,
    // "short-range" and hero-clash state, before each movement tick (the tick is its only reader).
    void feed_collision_info(const objects::ObjectStore& store);
    void feed_attack_targets(const objects::ObjectStore& store);
    void combat_sync(const objects::ObjectStore& store);  // SP5 / S10: positions, facings, movement flags into combat
    void late_swap_back_signals();  // signal 0x29 for a jetpack swap back after the combat_pre loop
    void share_groups_sync();
    void hero_clash_sync();  // the running pairs -> CombatSystem::set_hero_clashes
    // Helpers of the derivations.
    void feed_fighter_target(const Unit& u, const objects::ObjectStore& store);  // tactical_battle_fighter_targets.cpp
    objects::ObjectId share_group_of(const Unit& u) const;  // its fighter squadron's container, or none
