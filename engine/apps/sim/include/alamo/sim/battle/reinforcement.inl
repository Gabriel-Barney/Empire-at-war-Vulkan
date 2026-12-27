// TacticalBattle member declarations. Included inside the class in tactical_battle.hpp.
    // --- P host (owner: game host agent): human reinforcements ---
    // The undeployed reserve participants of `player` (participant order): the tactical HUD's reinforcement pad.
    using Reserve = presentation::Reserve;
    std::vector<Reserve> reserves(int32_t player) const;
    // Tactical HUD population (ui ask 7, presentation reads): the population of `player`'s live, not retreated deployed
    // participants (the reinforcement cap rule's count) and the cap: space Space_Tactical_Unit_Cap; land (#1039) the
    // AI_GALACTIC_3 §3.3 rule below over the battle mode's objects (-1 before setup).
    // trl2 t02 (BKG1_RE_ANSWERS §7.1, used 0x2aba70 / registration 0x29bcd0 [H]): on land, used is the float32 sum, in
    // registration (object id) order, of the shares of `player`'s registered live objects: a company member holds
    // Population_Value / (its company's Company_Units count), a single object its whole Population_Value, a timed landing
    // object still landing or unloading the whole carried company's (its members out so far count only once the unload
    // finishes); skirmish start forces are never registered. The sum is (int)sum, plus 1 when its fraction exceeds
    // Allow_Reinforcement_Percentage_Normalized (FoC 0.0: any fraction rounds up).
    float population_used(int32_t player) const;
    float population_cap(int32_t player) const;
    // The land tactical cap (AI_GALACTIC_3 §3.3 [H]; BattleAi::population_cap and the HUD both read it): campaign = the
    // defender Max_Ground_Forces_On_Planet, any other player min(that, capacity), capacity = Base_Population_Capacity +
    // Σ Additional_Population_Capacity of the player's active objects in `st`; skirmish = min(capacity with the allies'
    // objects too, Land_Skirmish_Unit_Cap_By_Player_Count at the player count).
    float land_population_cap(int32_t player, const objects::ObjectStore& st, const objects::GameObjectTypes& types) const;
    // World unit icons (ui ask 4, presentation read; QA U7): every live, not retreated, movable unit with the id standing
    // for its marker - the first such unit (ascending id) of its team container, else of its participant. A hangar-launched
    // squadron's members are one participant each, so the container decides. Ascending unit id.
    using IconLink = presentation::IconLink;
    std::vector<IconLink> icon_links() const;
    // Reinforce (legacy docs/re/COMMANDS.md id 12) from a human player or the tactical AI: reinforce_gate (owner, undeployed
    // reserve, the side not retreating, #1168 the room rule 0x2b03e0 on land and in space -> QueueFull). Space: the members by the free-placement ring search
    // (space_member_spots), else in rows of 6 around (x, y) clamped to the mode bounds [port]. Land (TACTICAL_GAPS §4.2.2 item 5: ReinforceEventClass Execute 0x403cb0): the drop
    // validity is re-run (land_drop_valid, movers block only for a human issuer); a refused drop is refused whole
    // (InvalidPosition: nothing moved or clamped, the unit stays in the pool); else the members spawn at the layout's
    // slots. a1i t04 (A1_READINGS §35): a company with a Company_Transport_Unit lands in a landing object (its
    // Landing_Transport_Variant, TRANSPORT_LANDING, carried type = the company) at (x, y); the members spawn at the unload
    // offsets (team grid 3.0 x the team bounds) and the landing object leaves after the unload steps' timers
    // (BattleConfig::landing_unload_timed: the company stays inside and landing_service unloads it step by step). a1i t05
    // (§35.4 item 3): a campaign battle refuses (NotAllowed) a type with Stay_In_Transport_During_Ground_Battle or one the
    // battle planet restricts; the "battle decided" gate stays [M]. Command phase, synced RNG. InvalidUnit when
    // `galactic_id` is not one of the player's reserves.
    // `script` (#1174, Lua Reinforce_Unit through script_reinforce): the drop spot was already chosen, so the gate, the drop
    // validity re-run and the campaign type refusals are skipped.
    commands::RejectReason order_reinforce(TacticalMode& mode, uint8_t player, objects::ObjectId galactic_id, float x, float y,
                                           SimRng& rng, bool script = false);
    // a1g t04 follow-up: land_drop_shape / drop_half_extents with this battle's data. The layout yaw of a side =
    // its entry-facing record (mode +0x288, TACTICAL_GAPS §4.2.2 item 1): the yaw of the defender's first Defending Forces
    // marker, of the chosen Attacker Entry marker (only with attacker start units), else 0.
    LandDropShape land_drop_shape(uint32_t company_type) const;
    void drop_half_extents(uint32_t type, float& hx, float& hy) const;
    float drop_yaw(uint8_t side) const;
    // a1g t04 follow-up / a1h t06 - land drop validity (TACTICAL_GAPS §4.2.1, §4.2.2; LandMode vf80 0x3b5f60 -> 0x3b6170,
    // force 0, check-radius): the reserve entry `key` of `player` (not deployed) laid out by land_drop_layout around (x, y),
    // turned by the side's drop yaw. True only when EVERY slot passes: inside the playable box [port] and passable for its
    // (substituted) member's MovementClass; not fogged for `player` (fog builds); its oriented box clear of every blocking
    // object's footprint box (after the formation-box broad phase); the reinforcement radii (land_drop_radius_ok;
    // `use_reinforcement_points` = GameConstants Use_Reinforcement_Points). Blocking objects = the object tree GOM +0xd8: live objects of any owner whose type has
    // Collidable_By_Projectile_Living (death clones: _Dead), minus PROXIMITY_MINE objects; an AI issuer (`human` false)
    // ignores movers (a locomotor and no LAND_OBSTACLE) and counts landing transports; a human issuer counts movers and
    // ignores TRANSPORT_LANDING objects except persistent ones (Create_Cinematic_Transport persist). Footprint =
    // position + R(yaw)(Custom_Hard_X/YExtent_Offset x Scale_Factor), half extents drop_half_extents, or the deployed
    // extents (drop_deployed_extents) while a Deploys type with a locomotor is deploying / deployed (0x396850
    // rule 2; Walk state 0x18 / 0x19).
    // Unknown entry -> false. Space battles -> true.
    bool land_drop_valid(const TacticalMode& mode, int32_t player, objects::ObjectId key, float x, float y, bool human,
                         bool use_reinforcement_points) const;
    // #1169 - space drop validity (TACTICAL_GAPS §4.2, SpaceMode vf80 0x4d6fd0 [H]), one test for the human command, the
    // HUD preview and the tactical AI: the reserve entry `key` of `player` (not deployed) at (x, y) is refused outside the
    // mode's playable box; inside the Reinforcement_Prevention_Radius of a live object whose owner is not allied (no owner,
    // or an enemy in the combat relation table; fog on or off); fogged for `player` (force 1, fog builds); or when the space
    // occupancy sweep (SpaceOccupancy::query_segment, statics included [M]) of the type's movement radius from
    // (x, y) - sweep x (cos, sin)(facing_deg) to (x, y) over frames [now, now + 115] on its Space_Layer (0 -> 4) | 8 hits a
    // reservation. Unknown entry or no movement -> false.
    bool space_drop_valid(const TacticalMode& mode, int32_t player, objects::ObjectId key, float x, float y, float facing_deg,
                          float sweep) const;
    // Campaign space drops sweep along the entry record. Skirmish and map battles use the side facing.
    float space_drop_facing_deg(int32_t player) const;
    // The reinforcement-radius inputs land_drop_valid checks for `player` (TACTICAL_GAPS §4.2.1 test 4, GOM list +0x2f0):
    // every active object of `st` with a Reinforcement_Enabling_Radius or _Prevention_Radius, in GOM order. Read-only.
    std::vector<LandDropRadiusObject> land_drop_radius_objects(const objects::ObjectStore& st, int32_t player) const;
    // land_drop_valid test 3's blocker filter and footprint (0x3b6170 dc:656398-656492, 0x38de80 [H]): true when `h` is a
    // blocking object for a drop by a human (`human`) or AI issuer, with its footprint box in `out`.
    bool land_drop_blocker(const objects::ObjectStore& st, objects::ObjectHandle h, bool human, DropBox& out) const;
    bool use_reinforcement_points() const { return catalog_ && catalog_->use_reinforcement_points(); }
    // #1291 slice 2 (the #1291 RE comment, 0x3b6170 step 3 as the setup drag 0x3bd840 calls it [H]): the overlap test of a
    // setup-phase drop of `unit` at (x, y). The setup flags are those of a human issuer (movers count, landing transports
    // only when persistent, mines never); the dragged unit itself is skipped. The slot box = the unit's half extents
    // (drop_half_extents of its type) at (x, y) along yaw 0 ([port] the one-unit group: 0x20acd0 of the centre to its
    // own slot). No passability term (retail's 0x50e120 is a stub), no reinforcement radii (param_6 = 0); the fog term
    // is the app's (setup_drag_valid). Space, no movement, or an unknown unit -> true.
    bool setup_drop_clear(const TacticalMode& mode, objects::ObjectId unit, float x, float y) const;
    float player_drop_yaw(int32_t player) const {
        for (uint8_t s = 1; s < side_count(); ++s)  // a skirmish slot's own side; anyone else side 0's
            if (side_player(s) == player) return drop_yaw(s);
        return drop_yaw(0);
    }
    // ui3 t04 (presentation reads between ticks: the checks of order_reinforce, nothing changed). reinforce_block: None when
    // `player`'s reserve `galactic_id` could be called now - else InvalidUnit (not an undeployed reserve of the player),
    // NotAllowed (finished, its side retreating, a campaign type that stays in its transport / the
    // planet restricts), QueueFull (#1168: no room, land or space - reinforce_gate). reinforce_point_ok: the drop point test of a human Reinforce at (x, y)
    // (land: land_drop_valid with movers counted and Use_Reinforcement_Points; space: fog_reinforce_point_ok).
    commands::RejectReason reinforce_block(int32_t player, objects::ObjectId galactic_id) const;
    // #1168 (TACTICAL_GAPS §4.2.2 item 5, ReinforceEvent Execute 0x403cb0): may participant `part` (an undeployed reserve of
    // `player`) come in now? InvalidUnit (not one), NotAllowed (DISABLE_REINFORCEMENTS, finished, no movement, its side
    // retreating; #1176 not the hyperspace hold), QueueFull (no room: reinforce_room against population_used and the cap - on land
    // land_population_cap over `mode`'s objects, population_cap when `mode` is null), else None. Land and space, every issuer.
    commands::RejectReason reinforce_gate(int32_t player, uint32_t part, const TacticalMode* mode) const;
    bool reinforce_point_ok(const TacticalMode& mode, int32_t player, objects::ObjectId galactic_id, float x, float y) const;
    // s78i t02 (TACTICAL_COMBAT §3.1.1 "other spawns"): the facing the reinforcement creators give `player`'s new objects:
    // its side's entry-facing record (mode +0x288), +X when the record is zero or the player has no side.
    Vec3 player_drop_facing(int32_t player) const;
    // --- end P host ---

    // --- [port: Gabriel] queueable unit actions: the per-unit order queue (docs/DECISIONS.md "Camera and controls") ---
    // Each battle object (unit or ability team container) has a queue of pending orders behind its current one.
    // A queued command (order_* with queued = true; ability commands 40 / 43 / 57 / 58 with EventData::queued())
    // appends one entry per eligible unit (one `group` serial per command); a plain command clears the queues of
    // its units; order_stop clears them. Each tick, after the combat events (tick step 5b), every unit whose
    // current order completed pops its next entry: Move / MoveToObject complete on arrival (no movement goal),
    // Attack when the target is dead / gone or its ordered hard point destroyed, Ability when no ability is
    // pending; before the first popped entry the current order is the unit's live state (moving, an ordered
    // attack on a live target, a pending ability). Entries popped in the same pass with the same group and player
    // start together (one formation move / one ability command, ascending id); entries whose target died are
    // dropped and the next one is tried (at most 8 passes per tick). Dead / retreated units lose their queue.
    // Serial code, synced RNG only: identical for any worker count. In the frame CRC ("battle") once any order
    // was queued, so battles without queued orders keep their CRC stream.
    using QueuedOrder = presentation::QueuedOrder;
    // The pending orders of `unit` behind its current one, in run order (HUD queue markers). Empty when none. #489, #2274: the
    // shift-queued waypoints in the block stack of its formation (land units, space fighters) come first (Move entries, the
    // patrol loop listed once).
    std::vector<QueuedOrder> queued_orders(objects::ObjectId unit) const;
    // --- end queueable unit actions ---
