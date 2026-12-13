// TacticalBattle member declarations. Included inside the class in tactical_battle.hpp.
    void drive_animation(objects::ObjectStore& store, SimRng& rng, uint64_t global_frame);
    // s78l t03 (TACTICAL_COMBAT slot 47 "s78l t03", TACTICAL_GAPS 6.2): IMPOSING_PRESENCE (0x624ab0, interval 30 on the
    // store's behaviour schedule) - idle records for the IDLE units around each presence object. `gated` = per units_
    // index, the IDLE moving gate of this frame (drive_animation).
    void imposing_presence(objects::ObjectStore& store, const std::vector<uint8_t>& gated);
    // Presence_Induced_Animations (anim type + type list per entry, list order) and Presence_Range of a type; cached per
    // type (a pure function of the type data, not saved).
    using PresenceTypeInfo = BattleQueries::PresenceTypeInfo;
    const PresenceTypeInfo& presence_info(uint32_t type);
    // the default idle type's presence step for `unit` over its idle records (anim::IdleRecord, ascending
    // presence id): the anim type or -1 (none).
    int32_t presence_pick(const objects::ObjectStore& st, int32_t unit, const anim::IdleRecord* records, size_t count);
    // drains MovementSystem::take_turn_clip_events after the movement tick and plays them (synced draws).
    void play_turn_clip_events(SimRng& rng, uint64_t global_frame);
    void consume_events(TacticalMode& mode, SimRng& rng);
    // consume_events step d for one combat death (also script_damage's out-of-tick kills): a dead or unknown unit is skipped.
    // s78n t12 review: `silent` = a world removal without Die (CombatSystem::remove_from_world: the vehicle a thief's clone
    // replaces) - the object leaves as for a death, without the Death_Explosions particle and the death clip.
    void process_death(TacticalMode& mode, const tactical::combat::DeathEvent& d, SimRng& rng, bool silent = false);
    // #820: process_death's death count, clone / corpse, Death_Explosions, animation and presentation record (remove_unit's
    // before_container step of a death)
    void death_effects(TacticalMode& mode, Unit& unit, const tactical::combat::DeathEvent& d, SimRng& rng, bool silent, Vec3 at, Vec3 face,
                       int32_t owner, const DeathMotion& motion);
    // consume_events step c for one hardpoint destruction: Death_Explosion_Particles, then Death_Breakoff_Prop.
    void consume_hardpoint_event(TacticalMode& mode, const tactical::combat::HardpointEvent& e);
    // #360 / #382 / #402: the combat events no consumer has read yet - a kill made outside the tick's consumers (a garrison
    // host's Killed occupants, a script kill, a command-phase ability kill, which late_deaths takes up) - consumed in
    // consume_events' order: hardpoints (Die step 5), deaths, survivors (Die step 7), each list from events_.consumed on. A list
    // that consume_events has still to read (kUnread, from the combat tick on) is left to it, so no event is consumed twice.
    void consume_kill_events(TacticalMode& mode, SimRng& rng);
    // #755: the host of contents died (process_death): its records turn Pending at its transform; release_contents
    // deploys the Pending records (consume_events, after its deaths, when no caller holds a Unit reference).
    void contents_host_died(objects::ObjectId host_galactic, Vec3 at, Vec3 face);
    void release_contents(TacticalMode& mode, SimRng& rng);
    bool contents_swept(const ContainedUnit& c) const;  // #757: the record's side finished its space retreat
    // #402: true when a combat list has events past events_.consumed (and is not left to consume_events).
    bool has_unconsumed_kill_events() const;
