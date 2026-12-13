// TacticalBattle member declarations. Included inside the class in tactical_battle.hpp.
    // --- integration fixes: human order API (alamo_game battle_orders.cpp) ---
    // Player commands on the battle's MovementSystem / CombatSystem with the rules BattleAi applies to the tactical
    // AI's orders (battle_ai.hpp). `units`: object ids in selection order; only live, non-retreated battle units
    // owned by `player` (store owner) count, others are skipped, a repeated id counts once. Returns None when at
    // least one unit was ordered; NotAllowed once finished(); InvalidPosition (non-finite point), InvalidTarget
    // (missing / dead / retreated / non-enemy target), InvalidUnit (no eligible unit). Call in the command phase
    // (between ticks) with the synced RNG; nothing is ordered on a reject.
    //  order_move: one MovementSystem::move of the movable units to (x, y) clamped to the mode bounds (formation
    //    move, optional facing in degrees); attack orders cleared unless `attack_move` (CombatSystem keeps
    //    targeting on its own, BattleAi's LuaOrder AttackMove).
    //  order_attack: CombatSystem::order_attack on each unit with a weapon (hardpoint_type >= 0: the target's first
    //    targetable hard point of that HardPointType, else the system's choice); a movable attacker further than
    //    80 % of max(attack range, 100) moves to 70 % of it on the line to the target.
    //  order_move_to_object: MoveToObject / Escort / Guard [port: MovementSystem has no follow / guard state]: an
    //    order_move to the target object's current position (the target itself is never moved).
    //  order_stop: MovementSystem::stop on the movable units, attack orders cleared, order queues cleared.
    // `queued` ([port: Gabriel] queueable unit actions, the command's EventData::queued()): false = the units'
    // order queues are cleared and the order runs at once (as before); true = appended after each unit's current
    // order. A unit that is idle with an empty queue starts a queued order at once. See "order queue" below.
    // `move_flags` (legacy docs/re/P1_DOUBLE_CLICK_MOVE.md §3.2): the move event's 8-bit flags, copied unchanged into MoveOrder::flags
    // (0x04 player order, 0x01 attack-move, 0x02 guard-move, 0x08 waypoint append, 0x80 double-click); AI / Lua moves 0.
    // `switch_locomotor` (MOVEMENT §3.1.1 / §6.2): the MoveToPosition 1-bit field. The units with
    // Uses_Multiple_Locomotors swap to their secondary (jetpack) locomotor first (MoveOrder::switch_locomotor; a queued
    // order swaps them at once and queues the move). Parity only: no FoC sender sets it.
    commands::RejectReason order_move(TacticalMode& mode, uint8_t player, std::span<const objects::ObjectId> units, float x, float y,
                                      SimRng& rng, float facing_deg = tactical::movement::kNoFacing, bool attack_move = false,
                                      bool queued = false, uint8_t move_flags = 0, bool switch_locomotor = false);
    // [port: Gabriel 2026-11-13] Fleet cohesion: a per-player setting, not in retail. Tight: the player's space move orders
    // (order_move and the queued moves it runs later) keep the fleet together - every ship that is not a fighter flies at
    // the slowest such ship's speed (mv::MoveOrder::cohesion_tight). Loose (the default): retail behaviour, each ship at
    // its own speed. Set by the port event kFleetCohesionSubtype (GameSession); saved in the battle state (version 13).
    // AI, Lua and script moves are never tight. Land ignores it (land group moves already share the slowest speed).
    void set_fleet_cohesion(uint8_t player, bool tight);
    // skm2 t01 (SKIRMISH_SETUP 1.1, Set_Difficulty): the galaxy's AI difficulty row of `player` changed; the combat takes its
    // damage / health / shield multipliers (live units rescaled, CombatSystem::set_player_difficulty). Serial (command
    // phase); nothing before setup.
    void refresh_ai_difficulty(int32_t player);
    bool fleet_cohesion(uint8_t player) const { return fleet_state_.tight(player); }
    // Facing event (id 20, legacy docs/re/P1_DOUBLE_CLICK_MOVE.md §2.2: a land drag that started on a selected unit; rotate only) [port:
    // MovementSystem has no turn-in-place order]: one single-unit move per eligible movable unit (selection order) to its
    // own position with final facing `facing_deg`; attack orders and order queues are kept.
    commands::RejectReason order_facing(TacticalMode& mode, uint8_t player, std::span<const objects::ObjectId> units, float facing_deg,
                                        SimRng& rng);
    // `hardpoint` = a hard point index of the target (CombatSystem::order_attack; -1 = the system's choice).
    commands::RejectReason order_attack(TacticalMode& mode, uint8_t player, std::span<const objects::ObjectId> units,
                                        objects::ObjectId target, SimRng& rng, int32_t hardpoint = -1, bool queued = false);
    commands::RejectReason order_move_to_object(TacticalMode& mode, uint8_t player, std::span<const objects::ObjectId> units,
                                                objects::ObjectId target, SimRng& rng, bool attack_move = false, bool queued = false);
    commands::RejectReason order_stop(TacticalMode& mode, uint8_t player, std::span<const objects::ObjectId> units);
    // ---- [port] Fleet groups, phase 1 (sim/fleet_groups.hpp; docs/DECISIONS.md "Fleet groups: exception to the
    // current focus"). Off by default: while off, fleet_group_command is NotAllowed, fleet_order_move passes every unit through
    // (`rest`) and nothing reaches the CRC or a save. The host enables it before the first tick (CampaignBattles).
    void enable_fleet_groups(bool on) { fleet_state_.enabled = on; }
    bool fleet_groups_enabled() const { return fleet_state_.enabled; }
    const FleetGroups& fleet_groups() const { return fleet_state_.groups; }
    // #645 (presentation read): the group `player`'s reserve `reserve` would join if it arrived now: its pick (a group id,
    // commands::kAssignNoGroup), else the galactic-fleet rule's result: the player's oldest group of the reserve's
    // galactic fleet with room, else kAssignDefault (a new group) while the player has room for one, else kAssignNoGroup
    // (also with no galactic fleet, or not the player's reserve). `picked` says which.
    uint16_t fleet_reserve_group(int32_t player, objects::ObjectId reserve, bool& picked) const;
    // A kFleetGroupSubtype payload for `player`, applied to the player's live movable battle units in `selection`.
    commands::RejectReason fleet_group_command(TacticalMode& mode, uint8_t player, std::span<const uint8_t> data,
                                               std::span<const objects::ObjectId> selection);
    // A human move order: the members of `player`'s locked groups among `units` get one order_move each to their slot (in
    // group order, ascending id); the other units are returned in `rest` (selection order) for the caller's normal move.
    // Queued moves are not expanded (all of `units` goes to `rest`). `moved` = how many locked groups were ordered.
    void fleet_order_move(TacticalMode& mode, uint8_t player, std::span<const objects::ObjectId> units, float x, float y, SimRng& rng,
                          float facing_deg, bool attack_move, bool queued, uint8_t move_flags, std::vector<objects::ObjectId>& rest,
                          uint32_t& moved);
    // [port: Gabriel, #179] The locked moves fleet_order_move would issue for these arguments (the same plan), changing
    // nothing: the host's move preview. Empty while fleet groups are off or the battle is over.
    std::vector<FleetGroups::LockedMove> fleet_move_preview(const TacticalMode& mode, uint8_t player,
                                                            std::span<const objects::ObjectId> units, float x, float y,
                                                            float facing_deg) const;
    // Any other order to these units stops their locked group's running move.
    void fleet_interrupt(std::span<const objects::ObjectId> units) {
        if (fleet_state_.enabled) fleet_state_.groups.interrupt(units);
    }
    void write_fleet_groups(ByteWriter& w) const { fleet_state_.groups.write(w); }
    bool read_fleet_groups(ByteReader& r) { return fleet_state_.groups.read(r); }
    // The target's first targetable hard point of HardPointType `type` (Attack ref2 = 1 + type), -1 when none.
    int32_t first_hardpoint_of_type(objects::ObjectId target, int32_t type) const;
    // True when `player`'s units are left to commands (BattleConfig::skip_human_units and a human galactic player).
    bool commanded_by_player(int32_t player) const;
    // bkt1 t07 [port]: the stand-in orders (issue_orders, BattleAi::standin_orders: an attack on the nearest enemy
    // anywhere on the map, for the sides without a tactical AI - in vanilla the headless 'human' participant) drive only
    // the battle's attacker and defender. A third party (a story / hostile / native owner, Participant::third or a Lua
    // spawn) has no AI in retail either: its units idle and fire at what their own targeting acquires in range. aitac t08:
    // land and space; a skirmish map battle's slot players (slots 2.. too) count as sides.
    bool standin_owner(int32_t player) const;
    // OI follow-up t03 (A1_READINGS §28.9): movement locked (0x39ad40) = the abilities' share of the obj +0x3a8 counter,
    // or a share a Lua bridge reports (Lock_Current_Orders, a running Divert). The lock never changes speed: a group move
    // (player commands, AI orders, the stand-in) leaves locked units out and they keep their current order; ability
    // moves (CONFUSE, HUNT, JET_PACK) are not filtered.
    bool movement_locked(objects::ObjectId id) const;
    // Registered per bridge owner `key` (an empty fn removes it; the battle outlives its AI / story bridges).
    void set_script_movement_lock(const void* key, std::function<bool(objects::ObjectId)> fn);
    bool script_movement_locked(objects::ObjectId id) const;  // the bridges' shares only
    // the Lua object-state setters that change the sim (Prevent_All_Fire, Suspend_Locomotor, Set_Cannot_Be_Killed,
    // Override_Max_Speed). A bridge answers per object id (the unit and its team container are both asked; a flag of either
    // applies, the lowest non-negative max_speed wins). Registered per bridge owner `key`, like the movement lock.
    using ScriptUnitControl = BattleStoryState::ScriptUnitControl;
    void set_script_unit_control(const void* key, std::function<ScriptUnitControl(objects::ObjectId)> fn);
    ScriptUnitControl script_unit_control(objects::ObjectId id) const;
    // Lua Prevent_Opportunity_Fire (legacy docs/re/STY1_OBJECT_SETTERS_RE_ANSWERS.md §1): the incognito bit on the object and, first,
    // on every member of its TEAM container. An edge (damage clears it), so the bridge calls it when the setter runs.
    void script_opportunity_fire(objects::ObjectId id, bool on);
    // s78n t06 review: the hero clash's share of the lock (+0x3b4, HERO_CLASH §3.2) while it is held. release_hero_clash_lock
    // = a Lua Unlock_Current_Orders through the hero's land TEAM object (A1_READINGS §28.9 item 4: retail's decrement of
    // the member's counter): the hero's movement orders are free again while +0x3b4 stays set (until the clash release
    // clears both). False when the clash holds no share.
    bool hero_clash_locked(objects::ObjectId id) const;
    bool release_hero_clash_lock(objects::ObjectId id);
    // cu8l t02 (CU8K_T02_T06_RE §3 rule 6): a Lua Lock_Current_Orders that took the obj +0x3a8 counter 0 -> 1 (the bridge's
    // script share, lua::ScriptMovementHooks::movement_first_lock): the first lock's split / adopt (at most one draw of
    // the battle's synced RNG, at the call).
    void script_first_lock(TacticalMode& mode, objects::ObjectId id);
    // --- end human order API ---
