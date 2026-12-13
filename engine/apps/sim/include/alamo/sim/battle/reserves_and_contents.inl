// TacticalBattle member declarations. Included inside the class in tactical_battle.hpp.
    // q6 t19 (SKIRMISH_SETUP §3 / §3.1): a land or skirmish unit build goes to reserves: 0x27fad0 appends
    // the type to the player's reinforcement pool (a reserve participant with no galactic counterpart, built = true, key
    // kBuiltReserveKeyBase + its participant index) and signal 0x22 tells the build task it completed
    // (records().production_done()).
    static constexpr objects::ObjectId kBuiltReserveKeyBase = 0x01000000;
    // Appends `type` to `owner`'s pool (above). False (nothing added) when the battle finished or a type it spawns is not
    // in this battle's tables. Returns the key through `key`.
    bool add_built_reserve(int32_t owner, uint32_t type, objects::ObjectId& key);
    // a landing object still waiting for its footprint to clear (state 4: model hidden) [port: no renderer reads
    // it yet]; the landing objects of `player` that have not finished their unload (timed mode; untimed ones finish at the
    // order).
    bool landing_hidden(objects::ObjectId landing) const;
    // #754 (#710 slice 1; legacy MCX4_T11_T12_RE_ANSWERS B2 note step 3, FIGHTER_FLYING §7.4 [H]): the units that ride
    // inside a flagship (BattleRequest forces' flagship_contents, space). Retail creates each at the flagship and adds it
    // to its contents (0x379d30): hidden at the host, out of the player's list, the coordinators and the object grid.
    // [port] a contained unit has no battle object while it is inside - nothing can see, select, target or move it - so
    // it is a record: the galactic unit, its flagship's galactic id, the owner. contained_host(i) is the flagship's
    // battle unit (kNoObjectId when it is not, or no longer, in the battle).
    // #755 (0x37a060, FIGHTER_FLYING §7.4 [H]): the host's death releases its contents at the host's position and
    // orientation, active again. [port] the release is the participant's deploy there (the space reinforcement drop's
    // path without its arrival steps), after the deaths of the next consume_events pass (the host's own): the record turns
    // Pending at the death and Released at the deploy; the released unit is then an ordinary battle participant. Only a
    // death (Die) releases: a silent removal (Remove_From_World) and a retreat (#756) keep the record Inside. [port] a
    // host killed outside consume_events (a script kill: consume_kill_events) on a battle's last frame releases nothing.
    // #757 (the battle end): an Inside record survives with its host (or a retreated host) and the galaxy keeps the unit;
    // a Released one follows its participant (a dead hero is a battle loss). Lost: the host died after its side's
    // post-retreat (vf11 0x5335f0 [H] removes what is neither retreated nor inside a retreated flagship), so the
    // contents are not created and the unit is a battle loss (result_.destroyed).
    enum class ContainedState : uint8_t { Inside, Pending, Released, Lost };
    static constexpr uint32_t kNoParticipant = 0xFFFFFFFFu;
    struct ContainedUnit {
        objects::ObjectId galactic = objects::kNoObjectId;
        objects::ObjectId flagship = objects::kNoObjectId;  // galactic id
        int32_t owner = -1;
        uint32_t type = 0;
        ContainedState state = ContainedState::Inside;
        Vec3 at{}, face{};          // the host's position and facing at its death (Pending / Released)
        uint32_t participant = kNoParticipant;  // Released: the participant the deploy created (none: the unit was gone)
    };
    const std::vector<ContainedUnit>& contained() const { return contained_; }
    // #685 row 1 (0x2a00b0, the campaign land arrival [H]; MCX4_T10 §4, TRL2_A §2.2 via the #685 RE comments): a start
    // unit whose type has Stay_In_Transport_During_Ground_Battle and no Unique_Ground_Unit goes into the friendly structure
    // whose type has Can_Contain_Heroes_During_Ground_Battle with the highest health (a garrison contents add 0x379d30 with
    // no capacity test; the host's death releases it, 0x37a060), else into its transport. hero_holder is that pick: the
    // live, not dying object of `owner` in `mode` with the flag and the highest health ([port] the first in object order on
    // a tie; "friendly" read as the same owner), kNoObjectId when none. [port] Nothing places a unit there yet: the port
    // keeps the unit on the field (population_used), because which arrivals take the branch (a transport's contents, not a
    // lone galactic hero) and the transport fallback are [M] and the retail decompile is missing (2026-12-06). Read-only.
    objects::ObjectId hero_holder(const TacticalMode& mode, int32_t owner) const;
    objects::ObjectId contained_host(size_t i) const;
    uint32_t landings_in_flight(int32_t player) const;
    // mcx4 tac2 (MCX4_T10_RE_ANSWERS §15 / §16a [H]): Apply_Elevated_Vulnerability (0x3a8550) on a combat unit - one
    // appended Defense entry "Elevated_Vulnerability" (category 0, value = the mode's factor, for its duration; source = the
    // unit). Called for the members of a land landing's team unload steps (unless reinforcement_vulnerability_disabled for
    // the landing owner), its single-object steps (not gated) and every unit of a space reinforcement drop (0x2bf2d0).
    void apply_elevated_vulnerability(objects::ObjectId id);
    // The gate 0x527f00 of the transport unload step: an applied Battlefield_Modifier with Disable_Reinforcement_Vulnerability
    // covers `player` (its owner, or with Apply_To_All_Allies any player allied with the owner). [port] Read from the applied
    // specials of the battle's ability objects; a Reverse_Application_Logic source is not counted.
    bool reinforcement_vulnerability_disabled(int32_t player) const;
    // mcx4 tac2 (MCX4_T10_RE_ANSWERS §19, A1_READINGS §35.2 state 4, clearance 0x642ef0 [H]): in a skirmish a timed landing
    // waits hidden at least this many frames after its attach: Skirmish_Reinforcement_Delay_Frames scaled by the player's
    // Reinforcement_Time_Multiplier list (int(F x (1 + r)), r = the reduced m - 1 entries). 0 outside a skirmish.
    uint32_t landing_clearance_delay(int32_t player) const;
    // The Dummy_Barrage_Target of a position-targeted ability for `player` (command 57; Lua Activate_Ability with a
    // position through ObjectBridge::spawn_ability_target). Returns its id, kNoObjectId when the type is missing.
    objects::ObjectId spawn_dummy_target(TacticalMode& mode, int32_t player, Vec3 at, SimRng& rng);
    // --- end L1/S4 wave 2b ---
