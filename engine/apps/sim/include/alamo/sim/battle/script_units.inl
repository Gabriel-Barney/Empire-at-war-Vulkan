// TacticalBattle member declarations. Included inside the class in tactical_battle.hpp.
    // Teleport (0x3a8f90): store, movement (stops the unit), combat, trees. False when the object is not alive.
    bool teleport(TacticalMode& mode, objects::ObjectId id, Vec3 position, Vec3 facing);
    // Locomotor vf +0x2a8(keep_parent_link, delay) (L1_S4_REMAINING §3.4): a live battle unit with a FIGHTER /
    // SIMPLE_SPACE locomotor stops at once and is killed delay + 90 frames later (STARSHIP_LOCOMOTOR: empty stub ->
    // false). keep_parent_link false (Start_Cinematic_Space_Retreat, Hyperspace_Away(false)): the galactic unit survives
    // (the battle counts it as retreated); true (Hyperspace_Away()): a death. False when not such a unit.
    bool hyperspace_out(objects::ObjectId id, int32_t delay_frames, bool keep_parent_link);
    // Are_Engines_Online: 1 / 0 for battle units with a locomotor (destroyed engines, timed disables), -1 otherwise.
    int32_t engines_online(objects::ObjectId id) const;
    // #76 t01: the type's active *_LOCOMOTOR behaviour token in this battle's mode (empty: none). Read-only.
    std::string_view locomotor_token(uint32_t type) const { return mv_locomotor_token(type); }
    // Locomotor_Set_Engines: disable for `seconds` (< 0 indefinitely); enable_engines = repair (not after destruction).
    bool disable_engines(objects::ObjectId id, float seconds);
    // cu8f t02 (legacy docs/re/CU8F_T01_T02_T07_RE.md §2.4): the energy-pool path (CombatHooks::engines_drained, inside Take_Damage). With
    // a locomotor: the timed disable (as disable_engines: expiry = max(old, now + int(30 t)), only while the engines are on
    // or a timed disable runs) and the current move stopped; then the moving, then the idle engine loop off (engine-loop
    // units). [port] the stop does not check the last waypoint's flag 0x10 [M]; signal 0x16 is not modelled.
    void energy_drain_engines(objects::ObjectId id, float seconds);
    bool enable_engines(objects::ObjectId id);
    // max(terrain height, water height) at (x, y) on land maps; space: -3e38 (no ground).
    float ground_height(float x, float y) const;
    // Frame count of clip `anim` (index 0) of the object's model in this mode (sim animation); 0 = unknown.
    uint32_t anim_clip_frames(const TacticalMode& mode, objects::ObjectId id, uint8_t anim) const;
    // sim frames a one-shot clip of `frames` at `fps` (speed 1) takes until it reports finished (anim::one_shot_frames;
    // 0 without the anim module).
    static uint32_t clip_finish_frames(uint32_t frames, float fps);
    // Frame count and fps of clip `anim` (a ModelAnimType id, index `variant`) of the object's model (OI t03 ability timings:
    // static clip data, never the playing clock). False without a sim animation, model or clip.
    bool anim_clip_info(const TacticalMode& mode, objects::ObjectId id, int32_t anim, uint32_t& frames, float& fps,
                        uint32_t variant = 0) const;
    // Plays clip `anim` (index `variant`, looping or one-shot) of the object from `start_fraction` at `speed`
    // (Create_Cinematic_Transport Land / Takeoff; sim animation only). False without a clip.
    bool play_clip(const TacticalMode& mode, objects::ObjectId id, uint8_t anim, float start_fraction, float speed, uint64_t global_frame,
                   bool loop = false, uint32_t variant = 0);
    // #57 t02: Play_Animation's index 0xFFFF (0x3a92f0, ANIM_PARTICLES A.4 item 3): a synced Get_Int(0, n - 1) from `rng`
    // when the object's model has n >= 2 variants of clip `anim`, else 0 with no draw (also with no `rng`). Counted on the
    // static clip data (anim_clip_info), so the draws are the same with and without the animation service.
    uint32_t clip_variant(const TacticalMode& mode, objects::ObjectId id, int32_t anim, SimRng* rng) const;
    // Space_Retreat_Unit_Increment_Wait_Frames per galactic faction index (load_retreat_increments below); 0 when unset.
    void set_retreat_increments(std::vector<int32_t> by_faction) { l1_.retreat_increments = std::move(by_faction); }
    // Space_Retreat_Flight_Move_Increment per galactic faction index (the post-jump step); 500 [port] when unset.
    void set_retreat_flight_increments(std::vector<float> by_faction) { l1_.flight_increments = std::move(by_faction); }
    float retreat_flight_increment(int32_t player) const;
    int32_t retreat_increment_frames(int32_t player) const;
    // A script-spawned object joins the L1 systems (special-weapon / TSW packs). Call after TacticalMode::spawn.
    void adopt_object(TacticalMode& mode, objects::ObjectHandle h);
    // q6 object scripts: Spawn_Unit of a game-object script (ObjectBridge::spawn_unit). TacticalMode::spawn (trees), then
    // like an ability spawn (oi_spawn_unit): a combat / ability / movement unit, then the L1 systems (adopt_object). q6
    // t12: a type outside the battle tables joins them first (script_add_types), so every script-spawned unit is a real
    // battle unit (movement, combat, AI control, the owner's unit lists). An object with a container / attach parent is
    // only TacticalMode::spawn'd.
    objects::ObjectHandle script_spawn(TacticalMode& mode, const objects::SpawnParams& p, bool find_space = false);
    // Spawn_Unit of a COMPANY type (ObjectBridge::spawn_company): the company comes down like a reinforcement the
    // battle knows (deploy(): its spawn_types members as battle units, then the REMAINING_GAPS §3.4 TEAM containers), as a
    // built participant (no galactic object) of p.owner. Members at the reinforcement drop layout around p.position
    // (land_drop_layout with the side's drop yaw, each slot snapped to a passable cell of its member) [port: Spawn_Unit's
    // tactical member placement is not in docs/re]. Returns the first TEAM container, else the first member (null when the
    // type is not a company or nothing spawned). The types join the tables first (script_add_types).
    objects::ObjectHandle script_spawn_company(TacticalMode& mode, const objects::SpawnParams& p);
    // Lua Despawn / Destroy_Contained_Objects of a battle VM (ObjectBridge::destroy_object): the removal step - a
    // battle unit leaves its systems with no death effects (bt_kill_silently: hangars, abilities / combat, movement, the
    // unit lists), any other object leaves the mode (TacticalMode::destroy: store and trees). False when `h` is not live.
    bool script_despawn(TacticalMode& mode, objects::ObjectHandle h);
    // ref2 t04 review: Lua Take_Damage(amount) on a live object of the mode that is no battle unit (a prop with health, e.g.
    // a power-up crate whose script damages itself away): its store health drops, capped at the type's Tactical_Health;
    // `cannot_die` stops it at min(current, 1); at 0 it leaves the mode (TacticalMode::destroy). False for a battle unit
    // (live or not: script_damage's) and for a dead object.
    bool script_object_damage(TacticalMode& mode, objects::ObjectHandle h, float amount, bool cannot_die);
    // ref2 t04 review: an effect / script object created for a script (attached effects such as Highlight's, Spawn_Special_Weapon
    // through ObjectBridge::spawn): TacticalMode::spawn, then adopt_spawned with unit = false (the L1 systems only;
    // never a battle unit).
    objects::ObjectHandle script_spawn_effect(TacticalMode& mode, const objects::SpawnParams& p);
    // Lua Take_Damage(amount) on a battle combat unit (ObjectBridge::take_damage): CombatSystem::take_damage with
    // damage kind 0 (Debug: passes invulnerability, TACTICAL_COMBAT §3.6 step 3; OBJECT_SCRIPTS §6.1 step 4), no source,
    // at the battle frame; `cannot_die` (the script's Set_Cannot_Be_Killed) sets kUnitCannotDie for that hit. A kill is
    // processed at once like a combat death (process_death: store removal, death clone, team container, victory monitor
    // order) [port: outside the battle tick; the original's Die runs inside Take_Damage]. False when `id` is not a live
    // combat unit of this battle (the caller keeps its store-only path).
    bool script_damage(TacticalMode& mode, objects::ObjectId id, float amount, bool cannot_die);
    // the same with a hardpoint type name: the unit's first hardpoint of that name takes the hit (step 17 routing);
    // false when the unit has no such combat hardpoint (nothing applied).
    bool script_hardpoint_damage(TacticalMode& mode, objects::ObjectId id, float amount, bool cannot_die, std::string_view name);
    // q6 (OBJECT_SCRIPTS §10.2): Lua Make_Invulnerable(on) (ObjectBridge::invulnerable_changed). The INVULNERABLE behaviour:
    // on = CombatSystem kUnitInvulnerable (permanent, only damage kinds 0 / 13 pass, targeting unchanged); off = detached,
    // which also ends an Invulnerability-ability duration. A TEAM container passes it to each member, not to itself. False
    // when `id` is neither a combat unit of this battle nor a TEAM container.
    bool script_invulnerable(objects::ObjectId id, bool on);
    // q6 (OBJECT_SCRIPTS §10.3): Lua Hide's model test (ObjectBridge::has_model): the type of `h` names a model for this
    // battle's mode (Space_ / Land_Model_Name). [port] by type data; the original reads the object's model pointer.
    bool script_has_model(const TacticalMode& mode, objects::ObjectHandle h) const;
    // q6 (COMMANDS §2.4.1 step 3 / 4): Select All's battle tests of an owned SELECTABLE object `id` (the store tests are the
    // caller's, SimHost): false = skipped (its owner's retreat is running [port: every unit of that player], a TEAM member,
    // a garrisoned unit); a TEAM container appends its live, not retreated members (member order) to `members`.
    bool select_all_entry(objects::ObjectId id, int32_t owner, std::vector<objects::ObjectId>& members) const;
    // q6 (OBJECT_SCRIPTS §10.4 step 2): Spawn_Unit's facing at `p`: toward the map origin (ObjectBridge::spawn_facing).
    Vec3 script_spawn_facing(Vec3 p) const;
    // #1175 - Lua Spawn_From_Reinforcement_Pool(type, position, player) (SpawnFromReinforcePoolClass::Lua_Call 0x6aa200;
    // ObjectBridge::spawn_from_pool): `player`'s first undeployed reserve of `type` (pool order) leaves the pool - it is
    // marked deployed, so the HUD pad, the Reinforce command and the AI can no longer bring it in - and its members spawn
    // around `position` (the row-of-6 slots of the stand-in deploy, clamped to the mode bounds) facing the map origin, as
    // Spawn_Unit. [M] the host side was not read: no drop test, cap, landing transport or space arrival; the call is a
    // script spawn. Returns the new top-level objects (a member's TEAM container once, else the unit); empty when the pool
    // holds no such type (no undeployed reserve of `player` with that type).
    std::vector<objects::ObjectHandle> script_spawn_from_pool(TacticalMode& mode, objects::TypeIndex type, int32_t player, Vec3 position,
                                                              SimRng& rng);
    // #1174 - Lua Reinforce_Unit(type, location | false, player [, ignore_rules [, obey_zones]]) (LuaReinforceCommandClass::
    // Reinforce 0x6a0400, docs/re/REINFORCE_UNIT.md; ObjectBridge::reinforce). True = a drop was ordered and `block` (the
    // BlockingStatus id) is recorded on the new reserve; false = Lua nil (retail returns nil on every refusal, and
    // PGSpawnUnits' Process_Reinforcements retries). `false` location (Add_Reinforcement): in a campaign battle the type
    // joins `player`'s pool, in skirmish nothing; nil either way. With a location the type joins the pool (0x27fad0, a
    // built reserve [port: retail makes a galactic object in a campaign battle]) and is dropped from it at once:
    // land - with obey_zones the room rule 0x2b03e0 first, then the drop spot search script_land_drop_spot, then the
    // Reinforce drop (landing transport); space - no room rule, no spot search, the Reinforce space drop (hyperspace
    // arrival) at the position. A refused drop takes the reserve back out of the pool.
    bool script_reinforce(TacticalMode& mode, objects::TypeIndex type, int32_t player, bool has_location, Vec3 position,
                          bool obey_zones, uint32_t block, SimRng& rng);
    // #1174 - the block's units once its drop has finished: the reserve deployed and its timed landing (if any) past its
    // unload (state 3, signal 0x19). `units` = the new top-level objects (a member's TEAM container once, else the unit),
    // spawn order. False while waiting or for an unknown block.
    bool script_reinforce_done(uint32_t block, std::vector<objects::ObjectId>& units) const;
    // #1174 - 0x69fc40, the land drop spot of a script reinforcement of reserve `key` near `at` (within 1000). obey_zones:
    // the reinforcement points (Reinforcement_Enabling_Radius > 0, owner allied to `player`, 0x39a2c0) within 1000, nearest
    // first, each tried at 8 points (every 45 degrees from +X) on the circle of half its enabling radius, drop validity
    // with the radius rule on. Otherwise rings of 0, 50, 100 .. < 1000 around `at`, 16 points each (22.5 degrees from +X;
    // the centre once), validity forced (no radius rule). AI issuer validity [M]. False: no spot.
    bool script_land_drop_spot(const TacticalMode& mode, int32_t player, objects::ObjectId key, Vec3 at, bool obey_zones,
                               Vec3& out) const;
