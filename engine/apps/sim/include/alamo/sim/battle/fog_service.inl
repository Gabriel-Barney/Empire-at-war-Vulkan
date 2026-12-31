// TacticalBattle member declarations. Included inside the class in tactical_battle.hpp.
    // --- fog of war (owner: fog agent; tactical_battle_fog.cpp) ---
    void fog_begin(TacticalMode& mode, uint32_t players);  // setup(): before the start forces deploy
    // the mode's map extents (vf +0x1f8; FOG_OF_WAR §1.2 [H]): land = the whole terrain [0, 20 W] x [0, 20 H],
    // space = the playable box. `Traced`: that box (the staging search's map test). `Perception` is the
    // one source of the land fog box (fog_begin) and the BattleAi threat grid, which must use the same box
    // (AI_TACTICAL_PERCEPTION §4.1). #54: kPerceptionTracedExtents true, so it is the traced box too (false keeps the
    // playable-box stand-in; the foc-land Burn_Units_Land comparison of the two is on the issue).
public:  // #817 BattleAi host interface
    enum class ExtentsUse : uint8_t { Traced, Perception };
private:
    static constexpr bool kPerceptionTracedExtents = true;
public:  // #817 BattleAi host interface
    tactical::Aabb map_extents(const TacticalMode& mode, ExtentsUse use = ExtentsUse::Traced) const;
private:
    // #156: the land terrain box of map_extents (x / y the vertex grid, z over every vertex height with 0 inside), from the
    // terrain alone; nullopt without a terrain grid. setup() computes it once into map_state_.land_box (the terrain never changes
    // during a battle; a loaded battle runs setup() first), so the staging search and the fog / threat-grid box do not
    // rescan the heights.
    static std::optional<tactical::Aabb> land_terrain_box(const terrain::Terrain& t);
    void fog_after_deploy(TacticalMode& mode);              // setup(): dense mask, battle scale
    void fog_decay();                                       // tick(): step 4, before movement
    void fog_service(TacticalMode& mode);                   // tick(): after consume_events
    void fog_setup_tick();                                  // tick(): after fog_service (FOWF t05 setup manager end test)
    // commands 31 SetupPhaseMove / 32 SetupPhaseTriggerEnd (handle_command).
    commands::RejectReason fog_setup_command(TacticalMode& mode, uint8_t player, const commands::EventData& ev);
    void fog_owner_changed(TacticalMode& mode, objects::ObjectHandle h, int32_t old_owner);  // change_owner()
    // fog follow-up: a FOW_REVEAL_PING object spawned this tick (REVEAL source while it lives).
    void fog_ping(objects::ObjectId id);
    // consume_events: this tick's S9 AbilityEventKind::SpawnObject events (Spawned_Object_Type at the target).
    void spawn_ability_objects(TacticalMode& mode);
    void spawn_ability_object(TacticalMode& mode, const tactical::abilities::AbilityEvent& e);
    tactical::fog::FogObject fog_object_of(const objects::ObjectStore& store, objects::ObjectHandle h) const;
    std::vector<tactical::fog::FogSetupObject> fog_setup_objects() const;              // OI fog
    std::vector<tactical::fog::PreventionCircle> fog_prevention_circles() const;       // OI fog
    void fog_footprint_samples(const objects::ObjectStore& store, objects::ObjectHandle h, float* xy) const;  // FOWF t02
    void fog_service_sources(const objects::ObjectStore& store);                       // OI fog
