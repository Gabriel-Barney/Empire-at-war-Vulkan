// TacticalBattle member declarations. Included inside the class in tactical_battle.hpp.
    // --- fog of war (owner: fog agent; tactical_battle_fog.cpp) ---
    // One FogOfWar per battle (BattleConfig::fog): grids created in setup() (neutral player skipped, relations
    // from CombatSystem::is_enemy, humans from the galaxy, dense mask from the mode's nebula / asteroid / ion
    // storm SPACE_OBSTACLE objects), decay at the start of tick() (common-tick step 4), REVEAL units serviced
    // after the combat events (object-service step; dead / retreated / garrisoned units undone, every shot flashes
    // the shooter for the target's owner), battle scale (land: the defender by the attacker's Modifies_Reveal_Range
    // objects; space: the attacker by the defender's), no overrun reveal (multiplayer only, not ported),
    // land setup phase when SetupPhaseEnabled. Null when fog is off or the battle is not set up.
    const tactical::fog::FogOfWar* fog() const { return fog_state_.enabled ? &fog_state_.system : nullptr; }
    // #1294 (presentation): the clip type the animation world plays in `id`'s primary slot now, -1 when none / no world.
    int32_t world_clip_type(objects::ObjectId id) const;
    // the battle's fog for the tactical story VMs' FogOfWar.* bindings (FogScriptHooks::fog; null when fog is
    // off). Defined in tactical_battle_fog.cpp (with engine/lua's fog bindings; otherwise a no-op).
    void bind_script_fog(lua::FogScriptHooks& out);
    // Reward_Enable_FOW on the running battle's fog (FogOfWar::reward_enable_fow). False when fog is off (the
    // caller then applies the rule to its carried flags).
    bool fog_reward_enable(bool has_param, int32_t value);
    // Carried global FOW-active flag / render option (space keeps the previous battle's values). Before setup.
    void set_fog_globals(bool fow_active, bool render_option) {
        fog_state_.global_active = fow_active;
        fog_state_.global_render = render_option;
    }
    // Refog hook (AI threat grid slot 3): (player, FOW cell, cell centre x, y), cell order per grid.
    void set_fog_refog(std::function<void(int32_t player, uint32_t cell, float x, float y)> fn);
    // FOW_Point_Test / FOW_Object_Hidden (FOG_OF_WAR §5) on the battle's mode; false while fog is off.
    bool fog_point_fogged(int32_t player, float x, float y, bool force) const;
    bool fog_object_hidden(int32_t player, objects::ObjectId id, bool force) const;
    // #1240 (TacticalBuildObjectsBehaviorClass slot 20, 0x42e610 [H]): build pad `id` is hidden from `player` (the local
    // player) - see pad_hidden_from_local. False for an object that is not a pad.
    bool pad_hidden(int32_t player, objects::ObjectId id) const;
    // #327 t02: FOW_Object_Hidden for an object that is not in the store (the port's projectiles): the query from `type`'s
    // behaviours in the battle's mode (TEAM / HIDE_WHEN_FOGGED, REVEAL), `owner` and `position`. [port] no footprint
    // samples: Multisample_FOW_Check needs an object's bounds, so such a type is tested at its point.
    bool fog_type_hidden(int32_t player, objects::TypeIndex type, int32_t owner, const Vec3& position, bool force) const;
    // the representative type 0x3973b0 (legacy docs/re/LUA_API.md "Find_All_Objects_Of_Type and the sibling finders") for
    // the Lua finders (lua::ObjectBridge::representative_type): a TEAM container -> its Container::type (Create_Team_Type,
    // else the company type). The battle has no tactical transport or fleet objects; anything else -> objects::kNone (the
    // binding then uses the store type).
    objects::TypeIndex representative_type(objects::ObjectId id) const;
    // mcx8 t12 (legacy docs/re/MCX8_BINDINGS_OBJECTS.md §Get_Game_Scoring_Type): a TEAM container's company / squadron type
    // (Container::squad_type, team data +0x58) for lua::ObjectBridge::team_company_type; objects::kNone otherwise.
    objects::TypeIndex team_company_type(objects::ObjectId id) const;
    // q6 t28 (TERRAIN_WATER_POST 1.6): the map hint name (.ted chunk 0x482) of an object the map load created for a
    // placement (lua::ObjectBridge::map_hint: Find_Hint / Get_Hint / Find_All_Objects_With_Hint); "" when it has none.
    std::string_view map_hint(objects::ObjectId id) const;
    // map1 t04 (Q6_T30 3): the map marker name (.ted chunk 0x46E, MarkerDataPack) of an object the map load created; "" when
    // it has none or an empty one. [port] No reader in the port yet.
    std::string_view map_marker_name(objects::ObjectId id) const;
    // AI_GALACTIC_TOKENS 9.4: a map-placed pad's base level byte (+0x39C, map mini 0x0B) that the galactic persistence
    // add records; 0 for other objects.
    int32_t pad_base_level(objects::ObjectId pad) const;
    // what the map load did (MapLoadStats).
    const MapLoadStats& map_load_stats() const { return map_state_.map_stats; }
    // map1 t07 (REMAINING_GAPS §3.2 step 1): the local camera focus of the battle start - the chosen Space Station marker when
    // `player` is the defender of a space battle that placed its starbase there; false otherwise. [port] Read by the host.
    bool start_camera_focus(int32_t player, Vec3& out) const;
    // #72 t01: where `player`'s camera looks at the battle start (z = 0): start_camera_focus when there is one
    // (legacy docs/re/REMAINING_GAPS.md §3.2 step 1 [H]: mode +0xC0), else the centroid of the player's movable battle
    // units, else the centre of the mode's playable box [port: retail's camera start without a focus is not traced;
    // presentation only, no sim state or CRC, so no parity tier is involved].
    Vec3 start_look_at(const TacticalMode& mode, int32_t player) const;
    // A battle rebuilt by a save load drops the start focus (CampaignBattles): its setup re-ran the station pick.
    void clear_start_camera_focus() { map_state_.have_focus = false; }
    // map1 t06 (REMAINING_GAPS §3.2 step 4): the galaxy whose structure marker memory (GalacticSim::structure_slot) the
    // placement reads (pass 1) and, when `write`, updates after placing the planet's structures (null: none, the old
    // behaviour). A battle rebuilt by a save load passes write = false.
    void set_structure_memory(galactic::GalacticSim* galaxy, bool write = true) {
        map_state_.set_structure_memory(galaxy, write);
    }
    // The fog's view of a live object (Lua Reveal / Temporary_Reveal input); false when not alive.
    bool fog_object(objects::ObjectId id, tactical::fog::FogObject& out) const;
    // OI fog: host-level FOW-active flag / render option (FOG_OF_WAR §1.3, §6.5: Lua Disable_Rendering, story
    // ENABLE_FOW). Set on the battle's fog while it runs, otherwise on the carried globals used by the next setup
    // (land forces both on at setup). fog_active() = the flag game logic reads (false without fog).
    void set_fog_active(bool fow_active, bool render_option);
    bool fog_active() const;
    bool fog_render_option() const;
    // OI fog: land setup phase (FOG_OF_WAR §3.4, TACTICAL_GAPS §5.4). setup() starts it on land when SetupPhaseEnabled
    // (False in FoC and TR); the setup manager ends it when every human player sent SetupPhaseTriggerEnd (32)
    // or SetupPhaseCountdownSeconds after the first one. No-ops in space, without fog, or when not in that state.
    void fog_begin_setup_phase();
    void fog_end_setup_phase();
    bool fog_setup_phase() const;
    // OI fog: player FOW reveal-range list (+0x1f8) for the Battlefield_Modifier writer (TACTICAL_GAPS §2.3.11:
    // FOW_Reveal_Range_Multiplier per affected player, category Stacking_Category, source = (ability, user)).
    void fog_add_reveal_multiplier(int32_t player, int32_t category, uint64_t source, float multiplier);
    void fog_remove_reveal_modifier(int32_t player, uint64_t source);
    // OI fog: space reinforcement FOW sampler (TACTICAL_GAPS §5.5) over the live objects with a
    // Reinforcement_Prevention_Radius. Overlay = 0 / 0xFF per cell of `player`'s grid (render-only palette 3; false
    // without a grid). Point test = the fog / prevention part of the space drop validity (SpaceMode vf80, force 1);
    // true while fog is off.
    bool fog_reinforce_overlay(int32_t player, std::vector<uint8_t>& out) const;
    // #1917 (07a): local player's grid geometry + non-allied prevention circles (false when no grid is available).
    bool fog_reinforce_source(int32_t player, tactical::fog::ReinforceOverlaySource& out) const;
    bool fog_reinforce_point_ok(int32_t player, float x, float y) const;
    // --- end fog ---
