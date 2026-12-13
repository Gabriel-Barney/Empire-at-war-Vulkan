// TacticalBattle member declarations. Included inside the class in tactical_battle.hpp.
    const tactical::abilities::SpecialWeaponSystem& special_weapons() const { return l1_.special_weapons(); }
    const tactical::movement::HyperspaceDepartures& hyperspace() const { return l1_.jumps; }
    const tactical::movement::EngineControl& engines() const { return l1_.engines; }
    // Space fields (space_fields.hpp; built at setup from the mode's field objects): kinds (kField* bits: asteroid 1,
    // ion storm 2, nebula 4) at a point, and the nearest field object of `mask` (kNoObjectId when none).
    uint32_t field_kinds_at(float x, float y) const { return l1_.fields.kinds_at(x, y); }
    objects::ObjectId nearest_field(float x, float y, uint32_t mask) const;
    // Is_In_* of one battle object (L1_S4_REMAINING §2.7; kind one kField* bit): 1 / 0, -1 when not alive. Team
    // containers: the bindings OR over the members (rule 1).
    int32_t object_in_field(objects::ObjectId id, uint32_t kind) const;
    const tactical::abilities::SpaceFieldIndex& space_fields() const { return l1_.fields; }
    // Field effects (L1_S4_REMAINING §3.3), serviced at the start of the combat object pass (phase D, ascending id):
    // NEBULA objects - entry cancels every active ability, lockout stamp (Nebula_Ability_Disable_Time); SHIELDED
    // objects - ion-storm stamp (shields down, DEFEND blocked for Ion_Storm_Shield_Disable_Time); ASTEROID_FIELD_DAMAGE
    // objects (Capital / Frigate / SuperCapital layers, moving) - per overlapping asteroid field one synced float(0, 1)
    // <= Asteroid_Field_Damage_Rate -> Take_Damage(Asteroid_Field_Damage) and one Asteroid_Damage_Hit_Particles pick.
    // GameConstants the L1 systems read (load_l1_constants; the defaults are the shipped FoC values [port]).
    using L1Constants = BattleL1::L1Constants;
    void set_l1_constants(L1Constants c) { l1_.constants = std::move(c); }
    // Tactical weather (land; tactical::combat::WeatherSystem, L1_S4_REMAINING §3.2): scenario = the active
    // environment's Weather effect name (TEE mini 29; the map-load pick), looked up in the data set here
    // (load_weather_data); started at the first battle tick (two synced draws, CU8G_T02_ENV_PICK_RE §4), serviced at the
    // start of each tick (before the fog decay); the accuracy row feeds CombatSystem::set_weather_accuracy.
    // Force_Weather = force_weather (one advance, one draw).
    void set_weather_data(std::shared_ptr<const tactical::combat::WeatherData> d) { weather_.data = std::move(d); }
    // s78n t06 (HERO_CLASH §2 / §6): HEROCLASH.XML for the land hero clashes (tactical::combat::HeroClashManager, ticked
    // after the weather service, land only). The First / Second hero type names resolve through the catalog here; none =
    // no clashes. The running clashes are saved with the Combat part and hashed with the battle (absent while none).
    void set_hero_clash_data(std::shared_ptr<const tactical::combat::HeroClashData> d);
    const tactical::combat::HeroClashManager& hero_clashes() const { return clash_.manager; }
    const tactical::combat::WeatherSystem& weather() const { return weather_.current(); }
    // the weather data set above (null: none), so the render host can name the running scenario's emitter
    // (the active environment's Weather effect name looked up here). Read-only; not hashed.
    const tactical::combat::WeatherData* weather_data() const { return weather_.data.get(); }
    // #1347 (0x468940 [H]): the current weather record's Objective_Text - the current type's record above intensity 0.5,
    // else the first (clear) one; "" without weather data or in space.
    std::string weather_objective_text() const;
    bool force_weather(SimRng& rng);
    // Sight factor of a battle object (Weather_Category of its type; 1.0 without weather): the fog's Land_FOW_Reveal_Range
    // x weather factor (FOG_OF_WAR §3.1.1; owner: fog agent). Weather FowDirty events this tick: weather().events().
    float weather_sight_modifier(objects::ObjectId id) const;
    // cu8g t02 / t03 (CU8G_T02_ENV_PICK_RE): the mode's active environment (index into the map's EnvironmentSet;
    // RtsScene +0xa0). setup() picks it after the map objects (bt_map_load: chunk 0x102 and its spawn-table draws) and
    // before every post-load step (pick_environment: one synced int(0, n - 1) when n != 1, "Cinematic" -> the next
    // record). Not saved: a loaded battle takes the map's start index (mini 25, clamped) without a draw (§2).
    // set_environment = mode vf25 (Lua Set_New_Environment): index := clamp(index, 0, n - 1), no draw; false (nothing
    // changes) when the map has no environments [port]. Land: the weather's re-init on its next service
    // (l1_weather_tick) sees the changed index and restarts with the new environment's scenario (2 synced draws when it
    // has phases; none -> weather off); an unchanged index re-inits nothing. Space: the index only (no weather). The
    // render host reads environment_index() and re-applies lighting / fog / bloom / shadow colour and land clouds / wind
    // (render::MapScene; the skydomes stay). Not hashed: its only game-logic effect is the land weather restart, which
    // the weather state and the RNG show on the next land tick.
    uint32_t environment_index() const { return weather_.environment(); }
    // aud1 t01 (legacy docs/re/AUDIO.md §9.1, Load_Map 0x56480 -> mode +0x08 via 0x364f00): the map's terrain / environment type, map-info
    // mini 06 (0 Temperate .. 6 Urban, 7 Space; a missing mini reads 0), forced to 7 on space maps. Presentation only (music /
    // map ambience key); not hashed.
    uint32_t terrain_type() const { return space_ ? 7u : map_state_.map.info.counts[4]; }
    // the battle's map after the prepass (the radar's passability picture reads its 0x10A bits and water).
    const terrain::MapData& map() const { return map_state_.map; }
    bool is_space_battle() const { return space_; }  // aud1 t08
    bool set_environment(int32_t index);
    // Set_Cinematic_Environment (0x2769a0): true switches to the first environment named "Cinematic" (exact name) and
    // remembers the index it replaced; false restores it. Nothing changes without such an environment, when it is already
    // active, or on false with nothing remembered. Like set_environment it takes effect through weather_.index (land weather
    // restarts on its next service; not saved).
    bool set_cinematic_environment(bool on);
    // Mode vf27 (0x2770e0, "random environment of a weather type"; no caller found in retail or the port): type <= 4 ->
    // the environments whose mini 13 (Environment::field_13) equals type, in index order; m = 1 -> that one, m >= 2 ->
    // one synced int(0, m - 1) (no "Cinematic" skip); m = 0 or type > 4 -> pick_environment over all n. False when the
    // map has no environments.
    bool set_environment_of_weather_type(uint32_t type, SimRng& rng);
    // 0x277030 (§1): n == 0 / 1 -> 0 without a draw; else i = synced int(0, n - 1), a record named exactly "Cinematic"
    // (case-sensitive) -> i + 1 wrapping to 0, no re-check.
    static uint32_t pick_environment(const terrain::EnvironmentSet& envs, SimRng& rng);
    // Damage statistics (L1_S4_REMAINING §2.4): DAMAGE_TRACKING objects accumulate the applied damage of the tick's
    // CombatSystem::damage_events (after multipliers [M]); every 30 frames (the behaviour interval, first service at
    // registration [port]) rate = FPS x accumulated / interval. TEAM containers sum their members. -1 = not alive.
    double rate_of_damage(objects::ObjectId id) const;     // damage per second (0 without a tracker)
    double time_till_dead(objects::ObjectId id) const;     // seconds; 1e18 without a tracker / rate 0
    // Final-blow player (obj +0x330): the last damaging attacker's owner, the killer's owner at death; copied to the
    // team container. -1 = none.
    int32_t final_blow_player(objects::ObjectId id) const;
    // Get_All_Projectile_Types (§2.1): the projectile type of every live hard point with a projectile (HardPoints
    // order), then the type's Projectile_Types. Get_Current_Projectile_Type: Projectile_Types[weapon index] (combat
    // weapon_index: SWAP_WEAPONS / Permanent_Weapon_Swap; no WEAPON behaviour needed), none when the index is outside the
    // list. TEAM containers answer for their first live member (none for an empty team).
    std::vector<objects::TypeIndex> projectile_types(objects::ObjectId id) const;
    objects::TypeIndex current_projectile(objects::ObjectId id) const;
    // aitac t06 (AI_TACTICAL §8.1): Lua Should_Switch_Weapons (lua::ScriptCombatHooks::should_switch_weapons): `self`
    // and `target` (kNoObjectId: the before-the-arguments answer) as CombatSystem::should_switch_weapons, each TEAM
    // container replaced by its first live member (an empty team: 0). [port] The current index is the member's (retail
    // reads the container's obj +0x324; open [M] whether they differ).
    int32_t should_switch_weapons(objects::ObjectId self, objects::ObjectId target) const;
    // Are_On_Opposite_Sides_Of_Shield (§1.2): an active BASE_SHIELD with Base_Shield_Radius > 0 that holds exactly one
    // of the points strictly inside (3-D); with `player` >= 0 only shields whose friendliness to it equals `friendly`.
    // "active" = combat's BASE_SHIELD state is on; a caller passing `shield_damage` false (a shot that does no
    // shield damage) counts only shields that are on and upgraded (pack +0xc, TRU1_A_RE_ANSWERS A5).
    bool opposite_sides_of_shield(Vec3 a, Vec3 b, int32_t player, bool friendly, bool shield_damage = true) const;
    // ---- land strikes: orbital bombardment (§3.8) and bombing runs (§3.7) - tactical_battle_l1_strikes.cpp ----
    // Faction data (load_l1_factions: Bombardment_* fields; by galactic faction index).
    using L1Faction = BattleL1::L1Faction;
    void set_l1_factions(std::vector<L1Faction> f) { l1_.factions = std::move(f); }
    // Campaign: only the battle attacker [M: battle-record slot 1] gets a record, enabled when one of its orbit fleets
    // holds a required ship (bombardment) / a Ship_Class 1 bomber with a Land_Bomber_Type (bombing run); land only.
    // start_*: the validity rules (fog force 1, active base shields, prevention radius for bombing runs) and
    // availability; false = refused (the Lua forms log their warnings). The strike runs from the next tick.
    bool start_bombardment(TacticalMode& mode, int32_t player, Vec3 target, SimRng& rng);
    bool bombardment_available(int32_t player) const;
    bool bombardment_target_valid(int32_t player, Vec3 target) const;
    // #717 the land HUD's orbital-bombardment switch (pb_switch, 0x314360 [H]; docs/re/TACTICAL_COMMANDBAR_COMPONENTS.md
    // "Orbital bombardment switch"). Const, presentation only: the sim never reads them back. shown = 0x528a10: land, an
    // enabled record (in a skirmish only with the special-weapons option); recharge = 0x5294d0's bar fraction 0..1;
    // ship_type = the first of the faction's Bombardment_Required_Orbital_Ships that resolves (its SFXEvent_Bombard_Incoming;
    // objects::kNone = no enabled record) [M: retail reads the bombarding ship the record keeps].
    bool bombardment_shown(int32_t player) const;
    float bombardment_recharge(int32_t player) const;
    objects::TypeIndex bombardment_ship_type(int32_t player) const;
    void set_bombardment_disabled(int32_t player, bool disabled);  // Disable_Orbital_Bombardment (tactical list +0x250)
    void remove_bombardment(int32_t player, bool removed);        // Remove_Orbital_Bombardment: enabled := !removed
    bool start_bombing_run(TacticalMode& mode, int32_t player, Vec3 target);
    bool bombing_run_available(int32_t player) const;
    bool bombing_run_target_valid(int32_t player, Vec3 target) const;
    void set_bombing_run_disabled(int32_t player, bool disabled);  // Disable_Bombing_Run (tactical list +0x1c8)
    // cu8f t06 (CU8F_T04_T06_RE §3.3): a player's tactical bool list gate (bombing runs 0x527550, bombardment 0x5275a0):
    // the AND of the list (Battlefield_Modifier Enable_* entries, the Lua Disable_* entry); an empty list allows in a
    // campaign battle and refuses in a skirmish (BattleConfig::skirmish).
    bool player_gate_allows(int32_t player, tactical::abilities::PlayerGate g) const;
    // BombingBlockStatus: IsFinished = no bomber left; Result = undamaged / total ([port] bombers are not targets: 1).
    bool bombing_run_finished(int32_t player) const;
    float bombing_run_result(int32_t player) const;
    // UI queries (HUD_GAPS §9.3; const, presentation only - the sim never reads them back):
    // frames_until_available = 0x4950f0's frame minus now (0 = ready; a run in progress: interval + the longest remaining
    // flight); cooldown_fraction = 0x495250's dial fraction 0..1 (1 = ready, 0 = shown as a full dial by the caller).
    uint32_t bombing_run_frames_until_available(int32_t player) const;
    float bombing_run_cooldown_fraction(int32_t player) const;
    // The player's bomber type (Land_Bomber_Type of the first Ship_Class 1 bomber in orbit; objects::kNone = no record):
    // the HUD plays its SFXEvent_Bomb_Run_Select_Target / _Incoming (HUD_GAPS §9.4, §9.6).
    objects::TypeIndex bombing_run_bomber_type(int32_t player) const;
    // #563 (the battle cam's bombing-run shot 0x49f370; presentation only, the sim never reads it): `player`'s run in
    // progress (record +0x28) and its first live bomber (+0x30) with that bomber's marker (+0x48 [M]): positions, the
    // bomber's speed per frame and its attack range (behaviour 9 vf+0x140 = 0x566ca0: Targeting_Max_Attack_Distance
    // [H]; [port] without the range modifiers, as the run's own fire test). False: no run in progress, or no live bomber
    // with a live marker.
    struct BombingRunCamera {
        objects::ObjectId bomber = objects::kNoObjectId, marker = objects::kNoObjectId;
        Vec3 bomber_at{}, marker_at{};
        float speed = 0.0f, range = 0.0f;
    };
    bool bombing_run_in_progress(int32_t player) const;
    bool bombing_run_camera(int32_t player, BombingRunCamera& out) const;
    const L1Constants& l1_constants() const { return l1_.constants; }
    // --- end L1 systems ---
