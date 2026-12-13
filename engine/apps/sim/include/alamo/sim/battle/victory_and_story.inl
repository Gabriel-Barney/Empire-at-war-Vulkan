// TacticalBattle member declarations. Included inside the class in tactical_battle.hpp.
    // --- L1 systems (owner: tactical-systems agent; tactical_battle_l1.cpp) ---
    // The systems behind lua::ScriptHooks (legacy docs/re/SCRIPT_GAPS.md §1-§3): special weapons, lobbing superweapons
    // and the tactical superweapon (tactical::abilities::SpecialWeaponSystem), hyperspace departures, timed engine
    // disables and teleport (tactical::movement::HyperspaceDepartures / EngineControl / MovementSystem::teleport).
    //  * Objects: battle units and objects spawned later (adopt_object, e.g. Spawn_Special_Weapon through the script
    //    spawn hook) whose type has SPECIAL_WEAPON / LOBBING_SUPERWEAPON / TACTICAL_SUPER_WEAPON in the mode's behaviour
    //    set get a pack; their weapon projectiles are in the battle tables (the constructor adds the mode's special-
    //    weapon types: space Is_Special_Weapon_In_Space + Special_Weapon_Index >= 0, land LOBBING_SUPERWEAPON).
    //  * Tick: hyperspace jumps + engine re-enables right after the movement commit (step 4), special-weapon volleys
    //    (CombatSystem::launch_projectile from the weapon's position) and the TSW state machine after the combat events.
    //  * CRC: in hash_abilities only once a pack / jump / engine entry exists (battles without them keep their bytes).
    // Ids are battle-store object ids; every call is serial (command phase / Lua service / tick).
    float sw_readiness(objects::ObjectId weapon) const;                     // < 0: no special-weapon pack
    bool sw_begin_targeting(objects::ObjectId weapon);
    bool sw_fire_at_object(const TacticalMode& mode, objects::ObjectId weapon, objects::ObjectId target);
    // #460 (0x491f80 / 0x386220 [H]): the special-weapon cursor and click test, with no readiness threshold. A
    // SPECIAL_WEAPON: SpecialWeaponSystem::can_target ("not allied": a neutral target passes); a space station with a
    // special-weapon hard point: CombatSystem::special_weapon_can_fire. False for anything else.
    bool sw_can_target(const TacticalMode& mode, objects::ObjectId weapon, objects::ObjectId target) const;
    bool sw_fire_lobbing_at(const TacticalMode& mode, objects::ObjectId weapon, Vec3 point);
    // SpecialWeaponsAllowed (0x527620): false once the battle planet is destroyed (in the galaxy, or by this battle's TSW).
    // then the player's Enable_Special_Weapons list (AbilitySystem PlayerGate::SpecialWeapons): empty -> allowed
    // in a campaign battle, refused in a skirmish (BattleConfig::skirmish); non-empty -> its AND and
    // CombatSystem::special_weapon_hp_enabled(player) (HARDPOINT_DISABLED §4).
    bool special_weapons_allowed(int32_t player) const;
    int32_t tsw_state(objects::ObjectId tsw) const;                         // < 0: not a TSW
    bool tsw_fire(objects::ObjectId tsw);                                   // 0x42a200 incl. the planet checks
    bool tsw_planet_ok() const;  // 0x42a720: the battle planet exists, is not destroyed, its type Planet_Is_Destroyable_By_TSW
    bool tsw_planet_destroyed() const { return l1_.planet_destroyed; }      // the TSW destroyed the battle planet
    // TSW planet destruction (legacy docs/re/TSW_PLANET_DESTROY.md): state 9 kills the target dummy (its Death_Explosions pick
    // for the neutral player) and latches the destroyed planet; the battle host then destroys the galactic planet in the
    // same tick (records().tsw_kill_owner() = the TSW owner on that tick, else -1; GalacticSim::tsw_destroy_planet) and, when the
    // leader test hit, calls set_tsw_story_victory(owner). State-10 end: every Death_By_TSW_Replacements entry at the
    // saved dummy transform (neutral). Victory hold (§2): while a TSW is in states 5..13 no victory check runs (retreat,
    // all destroyed, station / base, time limit); at the release the checks run once that frame, a pending story victory
    // first: (TSW owner, 0x10, the other side retreats).
    // adds the monitor record {0x10, player, 30 frames} and tests it (queued while held: it then fires at the
    // TSW's state-13 release). tsw_story_victory() = that player until the monitor declares (-1 none).
    void set_tsw_story_victory(int32_t player);
    int32_t tsw_story_victory() const { return l1_.tsw_story_winner; }
    bool victory_held() const { return victory_hold() > 0; }
    // --- tactical victory monitor (BT §3.1a; tactical_battle_victory.cpp) ---
    // Records (§2.5, registered at setup, countdown 210 frames): 0xb and 0xc for the attacker and the defender when their
    // faction is not Is_Neutral; 0xe for the attacker with Land_Base_Destruction_Forces_Retreat (land), 0xf for the attacker
    // with Space_Station_Destruction_Forces_Retreat (space); a skirmish map battle instead 0x13 (land) / 0x16 (space) per slot
    // player (SKIRMISH_SETUP §4). [port] 0xd and the AI 0x11 are not registered.
    // Tests (§3.1a item 2): 0xb only when a victory-relevant object (Victory_Relevant, else Land_ / Space_Victory_Relevant of
    // its own type) leaves player P - removal, death, owner change, a completed retreat - for every enemy E of P that is the
    // attacker or defender (ascending player id), then 0xe / 0xf; skirmish: 0x13 / 0x16 when the object is a base component.
    // E wins 0xb when no active victory-relevant object of an enemy of E is left (no behaviour, category or reserve test).
    // [port] losses are found at the end of each battle tick by comparing the relevant objects (id, owner) with the last
    // tick's: this tick's combat deaths first in death order, then the others by ascending id. A completed retreat releases
    // every hold (no replay) and tests 0xc at once. While held (count > 0) a test only queues {type, player} (no duplicates).
    // Declared: the record is copied, its countdown runs one per battle tick from the next tick; the battle finishes when
    // declared, the countdown <= 0 and the hold <= 0. Nothing is evaluated at frame 0 / 1, and a side that never had a
    // relevant object cannot lose by 0xb.
    // Story rewards (the host forwards them, BT §3.1a item 3): ENABLE_VICTORY (reward 0x1d): has_param && value == 0 -> hold
    // + 1; has_param && value != 0 -> release one level with replay, only while held; no Param1 -> nothing (value =
    // atoi(Reward_Param1)). VICTORY: player = the faction of Reward_Param1 (< 0: nothing; the host logs "Unable to find
    // faction %s to force victory"), short_silent = atoi(Reward_Param2) != 0; releases every hold without replay, adds {0x10,
    // player, 7 s (short: 1 s, silent)} and tests it (type 0x10 always passes). True when that test declared it.
    void reward_enable_victory(bool has_param, int32_t value);
    bool reward_victory(int32_t player, bool short_silent);
    // The hold counter (+0x5c; TSW fire / release included). Raise = max(0, h + 1); a TSW release = h - 1 (may go below 0).
    int32_t victory_hold() const;
    bool victory_declared() const { return victory_.declared; }
    uint8_t victory_declared_type() const { return victory_.declaration.type; }     // monitor type (0x13 / 0x16 for skirmish)
    int32_t victory_declared_player() const { return victory_.declaration.player; }
    bool victory_declared_silent() const { return victory_.declaration.silent; }    // +0x15: no TEXT_WIN / LOSE_TACTICAL
    int32_t victory_countdown() const { return victory_.countdown; }
    size_t victory_queued() const { return victory_.queue.size(); }           // deferred {type, player} tests
    // ccpgt t02 (SKIRMISH_SETUP §4.2): BattleConfig::control_point_domination registers only {0x15, player} records (the slot
    // players on a skirmish map, else the attacker and the defender), so no other rule (elimination, retreat, base) can win.
    // 0x15 is tested only by the domination timer: a completed capture transition of a relevant point (CAPTURE_POINT with
    // Control_Point_Domination_Condition_Relevant) arms it for round(30 x Control_Point_Domination_Victory_Time_In_Secs) frames
    // (GameConstants, 30 s) when every other relevant point is allied (relation 0) with the new owner and its faction is
    // Is_Playable, else disarms it; each battle tick it counts down, at <= 0 it tests 0x15 for that player and disarms. E wins
    // 0x15 when its faction is playable, at least one relevant point exists and every one is allied with E (any owner, no
    // alive / Victory_Relevant test). The win then waits the record's 210-frame countdown. [port] the 30 / 15 / 5 s announcer
    // lines are the host's (presentation): control_point_timer() = frames left (-1 not armed), control_point_leader() = the
    // armed player (-1 none).
    int32_t control_point_timer() const { return victory_.cp_armed ? victory_.cp_timer : -1; }
    int32_t control_point_leader() const { return victory_.cp_armed ? victory_.cp_player : -1; }
    // --- end story t06 ---
