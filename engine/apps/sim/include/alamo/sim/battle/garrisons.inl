// TacticalBattle member declarations. Included inside the class in tactical_battle.hpp.
    // --- S4 garrisons, structure capture, story feeds (owner: S4 agent; tactical_battle_garrison.cpp) ---
    // legacy docs/re/L1_S4_REMAINING.md §3.5 / §4.1 / §4.2 (rules in engine/tactical/garrison garrison.hpp / capture.hpp).
    // Garrison hosts (GARRISON_VEHICLE / STRUCTURE / HOVER, CanContainGarrison) and occupants (GARRISON_UNIT) are
    // registered at deploy; map placements with CAPTURE_POINT or a garrison behaviour and no locomotor are spawned
    // (owner: the galaxy's neutral player [port]) and registered. Commands Garrison (52: unit + host = enter, unit +
    // 0x3FFFFF = leave, 0x3FFFFF unit + host = eject all) and MoveToGarrison (55: a = host, b / c = units [port field use])
    // reach handle_command. Each tick (after the combat events): dead / retreated hosts eject (or kill), approaches /
    // entering units advance (movement removed, kUnitGarrisoned, position = the host's, fire range x garrisoned
    // multiplier, or no fire without GarrisonCanFire [port: FireRange -1000]), exits re-enter movement at the exit point;
    // capture points change owner (store, trees, battle side). Story feeds: records() (story_garrisoned, story_captured,
    // story_vacated).
    // #474 (docs/re/TACTICAL_COMMANDBAR_COMPONENTS.md "Garrison respawn counter", 0x287e70 -> 0x311a60 [H]): the fill of
    // `player`'s start-force re-delivery timer, elapsed / Garrison_Reinforcement_Delay_Seconds (0 when it arms, towards 1
    // at expiry), or -1 while no timer runs (the counter is hidden).
    float garrison_respawn(int32_t player) const;
    // #475 (TACTICAL_COMMANDBAR_COMPONENTS.md "Overhead status record", 0x31de70 [H]): what the overhead status icons of
    // a hovered / selected unit read. All zero for an unknown id.
    using UnitHudStatus = presentation::UnitHudStatus;
    UnitHudStatus unit_hud_status(objects::ObjectId id) const;
    bool unit_bribed(objects::ObjectId id) const;  // its `bribed` alone
    // #478 (presentation read; the skirmish_upgrade sidebar 0x317480 [H], docs/re/TACTICAL_COMMANDBAR_COMPONENTS.md):
    // for `player` (the local player):
    // - completed: the live DUMMY_UPGRADE objects of the player and its allies (0x2823e0: relation 0) whose type has
    //   Show_In_Sidebar_When_Complete, in object order [M: retail's DUMMY_UPGRADE list is in insertion order];
    // - building: the head order of each production queue (Tactical_Units, Tactical_Upgrades) of the player and its
    //   allies, in player order, whose type has DUMMY_UPGRADE (generic set) and Show_In_Sidebar_While_Building, with its
    //   built fraction;
    // - weather_icon: land, weather intensity over 0.5: the current type's WeatherModifiers Icon_Name (0x468860 [M]);
    // - interdicted: a space battle outside a skirmish whose retreat refusal for the player is 3 (0x2ded90).
    using SidebarFeed = presentation::SidebarFeed;
    void sidebar_feed(int32_t player, SidebarFeed& out) const;
    // Garrison API for the Lua bindings (Can_Garrison / Garrison / Leave_Garrison / Eject_Garrison / Can_Garrison_Fire /
    // Is_In_Garrison / Get_Garrisoned_Units). Orders: `player` = the units' owner (script orders pass the unit's owner);
    // units must be live battle units of that player. can_garrison = the Lua Can_Garrison rule (legacy docs/re/L1_S4_REMAINING.md §2.5:
    // free - reserved - value > 0). order_garrison (Lua Garrison / command 55 / 52): units with matching masks walk to
    // the host's approach point and enter after the entering fade; InvalidTarget (not a host / hostile) / InvalidUnit
    // (none can). order_leave_garrison: units inside leave now (an approach is cancelled). eject_garrison: every
    // occupant leaves (Eject_Garrison).
    bool can_garrison(objects::ObjectId unit, objects::ObjectId holder) const;
    bool can_garrison_fire(objects::ObjectId id) const;
    objects::ObjectId garrison_holder_of(objects::ObjectId unit) const;  // kNoObjectId when not inside
    // Read-only "contained by" query for the renderer snapshot (render sim_snapshot.hpp apply_contained): the garrison host
    // of a battle object, kNoObjectId when it is not contained (transports are not modelled in battles).
    objects::ObjectId contained_by(objects::ObjectId id) const { return garrison_holder_of(id); }
    std::vector<objects::ObjectId> garrisoned_units(objects::ObjectId holder) const;  // entry order
    commands::RejectReason order_garrison(TacticalMode& mode, uint8_t player, std::span<const objects::ObjectId> units,
                                          objects::ObjectId holder, SimRng& rng);
    commands::RejectReason order_leave_garrison(TacticalMode& mode, uint8_t player, std::span<const objects::ObjectId> units);
    uint32_t eject_garrison(TacticalMode& mode, objects::ObjectId holder);
    const tactical::garrison::GarrisonSystem& garrison() const { return garrison_; }
    const tactical::garrison::CapturePointSystem* captures() const { return capture_.points.get(); }
    // --- end S4 ---
