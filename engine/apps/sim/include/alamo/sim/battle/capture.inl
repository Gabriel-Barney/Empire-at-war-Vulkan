// TacticalBattle member declarations. Included inside the class in tactical_battle.hpp.
    // --- S4 garrisons / capture (owner: S4 agent; tactical_battle_garrison.cpp; no-ops without the garrison lib) ---
    void s4_owner_changed(TacticalMode& mode, objects::ObjectId id, int32_t old_owner, int32_t owner);  // change_owner()
    // one object's script owner change (change_owner(), else store + trees + fog / garrison hooks), and the
    // team spread of script_change_owner (TACTICAL_COMBAT §3.5 step 4): the container, then the other live members.
    bool owner_change_one(TacticalMode& mode, objects::ObjectHandle h, int32_t owner);
    void team_change_owner(TacticalMode& mode, objects::ObjectId id, int32_t owner);
    void s4_init();  // relations / neutral player of the garrison and capture systems (first registration)
    // setup; `spawned` (optional) receives the placed object (null when the spawn failed)
    bool s4_placement(TacticalMode& mode, objects::TypeIndex t, const objects::SpawnParams& sp, float health,
                      objects::ObjectHandle* spawned = nullptr);
    void s4_register(TacticalMode& mode, const Unit& u);  // holder and any occupant whose mover already exists
    void s4_register_occupant(TacticalMode& mode, const Unit& u);
    void s4_positions(TacticalMode& mode);                // tick step 5: occupants on their holders
    void s4_tick(TacticalMode& mode, SimRng& rng);        // tick after the combat events
    void s4_cancel(std::span<const objects::ObjectId> ids);  // a new move order replaces a pending enter
    void s4_set_owner(TacticalMode& mode, objects::ObjectId id, int32_t owner);
    void s4_leave(TacticalMode& mode, objects::ObjectId unit, Vec3 at, objects::ObjectId holder = objects::kNoObjectId);
    void s4_hold(TacticalMode& mode, objects::ObjectId holder);  // a garrison host's stop-and-hold
    // s78n t26.1 (MOVEMENT §3.2.1 item 1, §5.3 "Hover in full"): a hover transport lowers and a Deploys type deploys
    // (0x635ee0 / 0x635fc0 -> 0x391260); a garrison vehicle / hover host's +0xf0 / +0xf8 hooks run the cap test with d = 0
    // (Deploy(false) for M = 0); the walk-out moves that finished this tick run +0xf8.
    void s4_hover_lower(objects::ObjectId holder);
    void s4_host_undeploy(objects::ObjectId holder);
    void s4_exit_arrivals();
    void s4_apply(TacticalMode& mode);  // garrison / capture events -> movement, combat, store, owners, story feeds
    // s78n t20 batch 2 (FIGHTER_FLYING §7.4 item 1): the approach order of `ids` (live units of one player, squads
    // expanded) to `holder` - per key (squad container or unit) the destination and bone, one checked group move per bone,
    // then GarrisonSystem::order_enter. `reissue`: the retry of a finished approach (no reservation hold). The units
    // ordered.
    uint32_t s4_approach(TacticalMode& mode, std::span<const objects::ObjectId> ids, objects::ObjectId holder, SimRng& rng,
                         bool reissue);
    // the units an approach event names: a squad member -> the squad's members approaching `holder`; else the unit
    std::vector<objects::ObjectId> s4_key_units(objects::ObjectId unit, objects::ObjectId holder) const;
    commands::RejectReason s4_command(TacticalMode& mode, uint8_t player, const commands::EventData& ev, SimRng& rng);
    void s4_hash(StateHasher& h) const;
