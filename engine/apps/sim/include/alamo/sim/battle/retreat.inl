// TacticalBattle member declarations. Included inside the class in tactical_battle.hpp.
    // Retreat coordinator request (§3.4 vf9): false when not a participant, not yet allowed, already retreating or
    // prevented by an interdict / Retreat_Prevention entry.
    bool request_retreat(int32_t player);
    // Lua PlayerWrapper.Retreat (0x603de0): the coordinator's check (slot 9: space 0x5334e0, land 0x5354d0) is the answer.
    // Unlike retreat_block it accepts a player whose own retreat already runs, and refuses a skirmish (0x28afb0 [H], land by
    // the game types of 0x28b060 / 0x28af80 [M]) and a faction that is not Is_Playable (+0x20a8). An accepted player other
    // than the local one retreats (0x340920, request flag 0). The local player's call is answered true and starts nothing.
    bool script_request_retreat(int32_t player);
    // the ability check of the request (AbilitySystem::retreat_block_kind, TACTICAL_GAPS §1.5); in space
    // also while the player owns a live TACTICAL_SUPER_WEAPON battle unit (legacy docs/re/CU8F_T01_T02_T07_RE.md §3.2).
    bool retreat_prevented(int32_t player) const;
    // ui3 t03 (BATTLE_TRANSITIONS §3.4 vf9 reasons, presentation read): 0 = request_retreat(player) would start a retreat;
    // 1 not a participant / battle over; 2 the retreat-allowed countdown still runs; 5 a retreat already runs; 6 [port]
    // prevented (retreat_prevented: interdict, Retreat_Prevention, a super weapon in space).
    int32_t retreat_block(int32_t player) const;
    // trl2 t04 (MCX4_PRES_RE_ANSWERS_2 Q4.2, coordinator slot 15: land 0x534f40, space 0x532ee0 [H]): cancel `player`'s
    // retreat. A player cancel (`by_player`: the Retreat command with request 0, the second b_retreat click) or the
    // automatic one (the slot 9 check turning non-zero during the countdown: retreat_prevented). It clears the
    // retreating side, the countdown and the retreating flag (the light pulses) and, in space, stops each unit the start
    // turned (locomotor stop). [port] Only in the countdown (coordinator state 1): the space jump-out flight (states 2 / 4)
    // is not cancelled. False when `player` has no cancellable retreat.
    bool cancel_retreat(int32_t player, bool by_player);
    bool retreat_cancellable(int32_t player) const;
    // mcx4 t13 (presentation read; MCX4_PRES_RE_ANSWERS_2 Q4, 0x340920): retail's refusal code for the HUD line: as
    // retreat_block, with its 6 split into 3 (an interdict entry), 4 (a Retreat_Prevention entry), 1 (the story's
    // DISABLE_RETREAT) and 6 (a super weapon in space).
    int32_t retreat_refusal(int32_t player) const;
    // 0..1 progress of the retreat-allowed countdown (1 = over, or the story disabled `player`'s retreat) and of the
    // running retreat countdown (-1 when none runs), for the b_retreat Build_Texture_Name dial.
    float retreat_allowed_progress(int32_t player) const;
    float retreat_countdown_progress() const;
    // mcx4 t14 (presentation read; MCX4_PRES_RE_ANSWERS_2 Q1.3, 0x340030): seconds left on the running retreat countdown
    // (countdown frames / 30, 0 once it ran out); -1 when no retreat runs.
    float retreat_seconds_left() const;
    // --- OI host: the retreating player while a retreat countdown runs (-1 none / done). The mode's unit-response
    // "excluded set" (legacy docs/re/AUDIO.md §3.3, STRATEGIC_GAPS §7.4 [M]): that player's units give no unit responses. ---
    int32_t retreating_player() const {
        return retreat_.side >= 0 && !retreat_.complete ? side_player(static_cast<uint8_t>(retreat_.side)) : -1;
    }
    // TRU1 t06 (presentation / tests): the space retreat coordinator's flight state (0 none, 2 jump-out, 4 waiting for
    // the cinematic), its cinematic counter, the retreat list in flight order and the release cursor (units at or below it
    // fly at Space_Retreat_Flight_Move_Increment from the next update on; -1 before counter 30).
    uint8_t retreat_flight_state() const { return retreat_.flight.state; }
    int32_t retreat_flight_counter() const { return retreat_.flight.counter; }
    std::span<const objects::ObjectId> retreat_flight_list() const { return retreat_.flight.list; }
    int32_t retreat_flight_released() const { return retreat_.flight.state == 2 && retreat_.flight.counter >= 30 ? retreat_.flight.release : -1; }
    // TRU1 t05 / t07 (tests, presentation): the indigenous spawners (global list order) with their activation state and
    // live spawned objects; a debris piece's expiry frame (0 = never, -1 = not a tracked debris piece).
    size_t indigenous_spawner_count() const { return spawners_.sources.size(); }
    objects::ObjectId indigenous_spawner_id(size_t i) const { return spawners_.sources[i].id; }
    int32_t indigenous_spawner_state(size_t i) const { return spawners_.sources[i].state; }
    std::span<const objects::ObjectId> indigenous_spawned(size_t i) const { return spawners_.sources[i].spawned; }
    int64_t debris_expiry(objects::ObjectId id) const { return spawners_.debris_expiry(id); }
    // --- end OI host ---
    // --- P4 sim (owner: galactic agent): the retreat dialog's Autoresolve (BT §4.5, P4_SIM_SYSTEMS §9.3): gated like a
    // retreat request of `player` (a side, retreat allowed, none running, not finished); finishes the battle with
    // result().destroyed / starbase_destroyed = the deaths so far and winner -1 (the galaxy's auto-resolve decides it:
    // CampaignBattles::auto_resolve_battle). False when the gate refuses.
    bool stop_for_auto_resolve(int32_t player);
    // --- end P4 sim ---
    TacticalConclusion conclusion() const;
    std::string summary(const TacticalConclusion& end) const;
    std::string summary() const { return summary(conclusion()); }
    // ref2 t04 test seam (outside the CRC, const): the adoption invariant. Every live battle unit is a live store object,
    // a combat unit, and a movement unit when movable (not while inside a garrison); every live store object of a type in the battle tables, or with a
    // LOCOMOTOR, is a battle unit or a battle container, unless a neutral player owns it (the map load leaves neutral mobile
    // objects unadopted on purpose) - an object spawned around the adopt step breaks it. One line
    // per breach ("<id> <type name>: <what>"), ascending store order; empty = clean.
    std::vector<std::string> adoption_violations(const TacticalMode& mode) const;
