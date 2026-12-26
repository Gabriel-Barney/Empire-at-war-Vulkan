// TacticalBattle member declarations. Included inside the class in tactical_battle.hpp.
    // --- OI abilities (owner: tactical abilities agent; tactical_battle_oi_abilities.cpp): the host side of
    // legacy docs/re/TACTICAL_GAPS.md §1-§2 / §7 - ability host hooks, ability-spawned objects, Destruction_Survivors /
    // Tactical_Respawn, ability move / stop / owner actions ---
    void oi_add_ability_types();                       // setup(): spawn / survivor types the abilities name -> tables
    void oi_install(TacticalMode& mode, SimRng& rng);  // setup(): AbilityHost, RNG, credit hooks (after the combat hooks)
    void oi_events(TacticalMode& mode);                // consume_events(): ability actions, spawn requests, survivors
    void oi_survivor(TacticalMode& mode, const tactical::combat::SurvivorEvent& s);  // oi_events step c: one Die step 7 event
    void oi_respawn_due(TacticalMode& mode);           // tick(): due Tactical_Respawn creations
    // S8 t11 / t12 (MOVEMENT §3.2): drains MovementSystem::take_deploy_events() - each Walk deploy-state change sets DEPLOY
    // Is_Active / kUnitDeploying / kUnitDeployTransition (AbilitySystem::set_deploy_state), and each change with `finished`
    // (a deploy / undeploy clip end, a blocked reverse) is "unit ability finished" (signal 0x29) in ability_finished_.
    // Called after the movement tick (clip ends, before the combat flags are read) and after oi_events (requests).
    void oi_deploy_sync(TacticalMode& mode);
    void oi_deployed_behaviors(TacticalMode& mode, objects::ObjectId id, bool deployed);  // DeployedBehavior add / remove
    // The stop-and-hold of a movable unit (kStopHold: drop its land attack blocks, leave every coordinator, adopt); false
    // when `id` is not a live movable unit. DEPLOY calls it inside the activation (AbilityHost::stop_hold_now).
    bool oi_stop_hold(TacticalMode& mode, objects::ObjectId id);
    bool oi_stop_leave(TacticalMode& mode, objects::ObjectId id);  // 0x4261f0 on one unit (+ #699 MoveAttackWhileStopped)
    // the one adopt step for a single object spawned after setup (ability spawns, Lua Spawn_Unit, hangar
    // launches). `unit` false (an object with a container or attach parent): the L1 systems only (l1_register). `unit`
    // true: a type in the battle tables becomes a battle unit (bt_adopt_built: combat, abilities, hangars, S4, L1), a
    // movable LOCOMOTOR type also a movement unit starting at `pos` / `facing` (a SimpleSpace self-registering ship
    // holds from birth), any other land type a death-clone obstacle candidate; a type outside the tables joins the L1
    // systems only with `l1_props`. Returns whether the object became a battle unit.
    struct SpawnAdopt {
        int32_t owner = -1;
        Vec3 pos{}, facing{1.0f, 0.0f, 0.0f};
        bool unit = true;
        bool l1_props = false;
    };
    bool adopt_spawned(TacticalMode& mode, objects::ObjectHandle h, const SpawnAdopt& how);
    // TacticalMode::spawn at pos / facing (health fraction 1), then adopt_spawned. kNoObjectId: bad type or no spawn.
    objects::ObjectId oi_spawn_unit(TacticalMode& mode, int32_t type, Vec3 pos, Vec3 facing, int32_t owner, bool l1_props = false);
    // script-spawned types (and, for a company, its members and TEAM types) join the battle tables mid-battle:
    // appended to tables_state_.types_used and built onto the live tables (tables_extend on the kept setup build), then the ability /
    // survivor types they name (oi_add_ability_types). [port] Their hangar descriptors (hg_add_types) are not added.
    void script_add_types(std::span<const uint32_t> types);
    // script_add_types for a galactic type a script brings in whole (Spawn_Unit of a company, Reinforce_Unit): its spawn
    // members, the type itself and, for a company, its TEAM object / behaviour types (as the constructor adds them).
    void script_add_company_types(uint32_t type);
    void oi_hash(StateHasher& h) const;
    bool oi_company_members(int32_t type, std::vector<int32_t>& members) const;  // §5.2 Company_Units / Squadron_Units
    // r3h t01 (ABILITIES_HARDPOINTS §4.15): the clips the ability system started this tick, played on the battle's animation
    // world in play order (variants already drawn: no draw here); the default-idle entries through SimAnimation. Called
    // right after the combat tick (and at the start of the next tick for plays made between ticks).
    void oi_ability_anims(uint64_t global_frame);
    // the battle's animation world and its mode (BattleHooks; null without the animation service).
    anim::AnimWorld* anim_world_now() const;
    const GameMode* anim_mode_now() const;
    // a clip the battle plays for an ability it runs itself (Saber_Throw's 0x6c / 0x6d / 0x6e): index 0 (Luke's
    // clips have one variant, so 0xFFFF draws nothing), at the current host frame. No animation world: nothing.
    void play_battle_clip(objects::ObjectId id, int32_t type, bool loop, float speed, float blend);
    // r3h t06 (TRU1_A_RE_ANSWERS Set_State 0x56b540 item 6): after the combat tick, each base-shield Set_State of the tick
    // plays the type's Shield_On_Anim / Shield_Off_Anim (both must resolve): 0xFFFF on the synced RNG, loop, blend 0,
    // speed 1, from the opposite clip's frame (rounded) when that one plays.
    void bt_base_shield_anims(uint64_t global_frame, SimRng& rng);
    void bt_capture_anims(SimRng& rng, uint64_t global_frame);  // capture point Idle / Transition_Ownership
    using OiRespawn = BattleEvents::OiRespawn;
    // World position of bone `bone` (any case) of `h`'s model: bind pose x Scale_Factor, rotated by the yaw [M: static
    // pose]. > 0 found, 0 the model lacks the bone, < 0 no model.
    int model_bone_point(const objects::ObjectStore& st, objects::ObjectHandle h, std::string_view bone, Vec3& out) const;
    bool s4_board(TacticalMode& mode, objects::ObjectId unit, objects::ObjectId holder);  // Vehicle_Thief: board at once
    // --- end OI abilities ---
    // --- hangars / station upgrade / engine loops (tactical_battle_hangar.cpp) ---
    bool hg_is_spawner(uint32_t type) const;
    void hg_add_types();                         // setup(): spawn lists, members, team types, Next_Level_Base -> tables
    // #1841, #2017: a builder or carrier that a script creates mid-battle (types_used from `first`) brings what it can
    // build or launch, and its hangar, with it.
    void hg_add_script_types(size_t first);
    std::vector<::alamo::tactical::hangar::HangarDesc> hg_describe(size_t first);  // the hangars of types_used from `first`
    void hg_use_type(std::vector<uint32_t>& used, objects::TypeIndex t) const;
    void hg_use_spawnable(std::vector<uint32_t>& used, objects::TypeIndex t) const;
    void hg_use_reachable(std::vector<uint32_t>& used, uint32_t type) const;
    void ga_add_types();                         // galab: the planet-bonus upgrade types (set_galactic_upgrades) -> tables
    void ga_spawn_upgrades(TacticalMode& mode);  // galab: after the start forces (0x2afc10 per battle player)
    void bt_sky_domes(TacticalMode& mode);       // storyb t16 (STORYB_T16_SKY_DOME): the environment's sky dome objects
    void hg_setup(TacticalMode& mode);           // setup(): HangarSystem (after combat / abilities)
    void hg_ability_host(tactical::abilities::AbilityHost& h);  // oi_install(): DEPLOY_SQUAD hooks
    // #90: AbilityHost::face_direction (Redirect_Blaster's Turn_To_Face_Unblockable_Shots): the locomotor's facing order
    // (vf +0x218, MovementSystem::turn_in_place) toward the level `dir` while `id`'s primary clip is idle-like; on land
    // only for WALK_LOCOMOTOR (Bike, Flying, JetPack, LandBomber and LandTeamInfantry: the empty stub 0x13b7d0; the
    // land team container 0x5ad3f0 runs the order too - [port] not given, the victim is a unit, never a container).
    void ab_face_direction(objects::ObjectId id, tactical::Vec3 dir);
