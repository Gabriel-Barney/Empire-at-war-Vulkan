// GalacticSim member declarations. Included inside the class in campaign.hpp.
    // ---- A2 galactic: hooks for the galactic AI (src/ai_hooks.cpp) ---------------------------------------
    // Income tick listeners (IncomeTick above). Called from update() (serial) on the fiscal-cycle frame, inside the
    // payment loop; a listener may read the sim but must not change it. Not hashed, not saved: hosts re-register them.
    // Several listeners (registration order): a replaced GalacticAiWorld leaves its expired-token listener behind.
    uint32_t add_income_hook(IncomeHook hook);  // returns a registration id (never 0)
    // Credit notify listeners (CreditNotifyHook above), same rules as the income hooks. add_credits(.., notify_ai = true)
    // calls notify_ai_credits for a player with an AI system; a host that changes an account directly (the land battle's
    // end return 0x614a70) calls notify_ai_credits itself with the applied amount.
    uint32_t add_credit_notify_hook(CreditNotifyHook hook);  // returns a registration id (never 0)
    void notify_ai_credits(int32_t player, float applied);
    // The raw income I of `player` at the last fiscal cycle (IncomeTick::gain for AI players); 0 before the first one.
    float last_income(int32_t player) const;
    // Production queries. queue_kind: kGroundQueue / kSpaceQueue, or -1 when the type cannot be queued (GE 2.1).
    int32_t queue_kind(uint32_t type) const;
    // The planet's queue (head first); empty for an invalid planet / queue.
    std::span<const BuildEntry> queue_of(PlanetIndex planet, uint32_t queue) const;
    // What enqueue() would answer, without side effects (same checks, same order; None = it would be queued).
    RejectReason can_enqueue(int32_t player, PlanetIndex planet, uint32_t type) const;
    // Prerequisites only: can_enqueue minus the queue length, the credits and the population cap = build_check(...).ok
    // (OI galactic: the full 0x2804d0 order, STRATEGIC_GAPS 1.3) for a queueable type.
    bool buildable(PlanetIndex planet, int32_t player, uint32_t type) const;
    // Every buildable type at the planet for the player, type-index order.
    std::vector<uint32_t> buildable(PlanetIndex planet, int32_t player) const;
    // Galactic population (AI_GALACTIC_3 §3.5, A2GAL_READINGS §2 [H]). Applies to humans, and to AI players only with
    // AI_Uses_Galactic_Pop_Cap (never in shipped data). capacity = faction Base_Population_Capacity + Σ
    // Additional_Population_Capacity of the player's planets and live units / structures, + for each owned planet its
    // current starbase type's (0x3f8b40: once per planet, the starbase's owner ignored); used = (int)(Σ
    // Population_Value of the player's live units and structures + 0.5) (starbases are not objects in galactic mode),
    // plus the queued entries' when include_queued. A non-human skips objects whose planet is not revealed
    // (population_skips: Is_Planet_Revealed 0x3fa420; objects in transit are never skipped). enqueue() refuses
    // (kRejectPopulationCap) when pop(T, 0) > max(capacity - used incl. queued, 0), right after the queue-length check
    // (GE 2.x step 3, 0x2ac320).
    bool population_capped(int32_t player) const;
    int32_t population_capacity(int32_t player) const;
    int32_t population_used(int32_t player, bool include_queued = true) const;
    int32_t population_room(int32_t player) const;  // max(capacity - used incl. queued, 0)
    // The non-human population skip for an object located at `at` (kInvalidPlanet = in transit: never skipped).
    bool population_skips(int32_t player, PlanetIndex at) const;
    // Terrain (AI_GALACTIC_3 §6): the planet type's Terrain id (kTerrainNames, -1 none); whether the planet type
    // restricts `type` (Planet_Restricted_Unit_Categories overlap or Planet_Restricted_Unit_Types, 0x373490: the
    // TerrainType marshaller veto); AITerrainEffectiveness of `type` (its MovementClass) on the planet's terrain
    // (1.0 when either is missing).
    int32_t planet_terrain(PlanetIndex planet) const;
    bool planet_restricts(PlanetIndex planet, uint32_t type) const;
    double terrain_effectiveness(PlanetIndex planet, uint32_t type) const;
    // MagicPlan HIJACK_UNIT (AI_GALACTIC_3 §4.3), galactic part:
    // spawn_unit = step 4, the planet production "create object" (0x400b40) as a finished queue item: no cost, no queue;
    // space units are a new fleet of their own in slot 0 (#1022, 0x401660), ground units go to the surface,
    // structures / starbases the planet. Returns the new object; null = refused (invalid player / planet / type, a
    // type with no galactic role) = the task's FAILED. Also the Lua Spawn_Unit at a planet in a galactic script
    // and the story's spawn rewards. A2k t12 (legacy docs/re/A2K_T07_STORY_LOAD_RE.md §4): a creation calls the spawn hook inside the
    // call, which raises the story's CONSTRUCT as 0x400b40 does for every caller.
    ObjectHandle spawn_unit(int32_t player, PlanetIndex planet, uint32_t type);
    // Not saved (the story session installs it); a hook may re-enter the sim (its rewards spawn more).
    using SpawnHook = std::function<void(int32_t player, PlanetIndex planet, uint32_t type)>;
    void set_spawn_hook(SpawnHook hook) { hooks_.spawn = std::move(hook); }
    // Step 2 (MagicPlanStealing or a named hero): the first live object of exactly `type` owned by `player`, walking
    // the owner's object list newest first (A2GAL_READINGS 3 [H]: ObjectStore::owned_by in reverse, so a captured
    // object counts as the owner's newest), that is not at `destination` (units in a fleet in transit never are;
    // include_destination: a hero is taken even from there) is killed silently (no story event). Returns true when one
    // was removed.
    bool steal_unit(int32_t player, uint32_t type, PlanetIndex destination, bool include_destination);
    // Steps 2-4 in order: steal (when `steal`), cancel the pending delayed-spawn entries of the type on every planet
    // (any owner), spawn. Step 5 (launch op 4 + form op 0 for a unit created on a surface; FAILED when
    // blockaded) is the caller's, through FleetManagement events.
    ObjectHandle magic_spawn(int32_t player, PlanetIndex planet, uint32_t type, bool steal, bool hero);
    // #456 (docs/re/STARBASE_ORBIT_FLEETS.md): HIJACK_UNIT's last step (0x648370, after op 4 + op 0 with no target and
    // only when the planet is not AI-blockaded) clears fleet data +0x94 on the spawned unit's fleet [H]. Clears
    // counts_for_starbase on the fleet holding `unit` when the unit is alone in it; otherwise nothing.
    void clear_starbase_count(ObjectHandle unit);
    // A hostile combat fleet in orbit of the planet for `player` (HUD / story use; the starbase rules use
    // starbase_orbit_blocked).
    bool blockaded(PlanetIndex planet, int32_t player) const { return valid_planet(planet) && enemy_fleet_in_orbit(planet, player); }
    // The AI blockade test 0x3fa370 (A2GAL_READINGS 4 [H]; HIJACK_UNIT launch, the build task, FreeStore Move_Object,
    // TaskForce Launch_Units): the first orbit fleet that is alive and not hidden decides; blockaded unless its owner is
    // the planet's owner or an ally of it. No combat filter (neutrals and unarmed fleets blockade). Relative to the
    // planet owner, not to the asking player.
    bool ai_blockaded(PlanetIndex planet) const;
    // AI production market hook (AI_GALACTIC_3 §5): called for each planet inside the production service, in planet
    // service order (newest registered first), right before that planet's queues advance. The hook may enqueue or
    // cancel at that planet (the AIPlanetBuildQueue market). Not hashed. One slot (null = none; the galactic AI uses it).
    void set_production_service_hook(std::function<void(PlanetIndex)> hook) { hooks_.production = std::move(hook); }
    // A2k t04 (A2J_RE_BUILD_MARKET §4) [H]: the initial last-run frame of AIPlanetBuildQueue `queue` (0 ground, 1 space)
    // at `planet`. The ctor 0x53b5c0 draws it as synced Get_Int(1, (int)(FPS + 0.5)) = [1, 30] (0x1ffb40); the
    // ProductionDataPack ctor 0x559680 makes queue 0 then queue 1 when the planet's PRODUCTION behaviour attaches at
    // galaxy build, so start() draws both right after each planet object is made, in planet creation (row) order, before
    // the starting forces. The AI world starts its queues' last-run frames from these instead of drawing. 0 for a row
    // without a planet or a queue > 1.
    int32_t build_queue_phase(PlanetIndex planet, uint32_t queue) const {
        return valid_planet(planet) && queue < 2 ? planets_[planet].queue_phase[queue] : 0;
    }
    // an AI player's pay-as-you-go installment goes through its AI budget (0x53b900, AI_GALACTIC_2 §3.4). The
    // hook gets the planet, the queue index, the queue head and the installment a, and returns the credits to pay (>= 0;
    // the credits floor at 0 and the build advances) or a negative value (the build pauses). Without a hook every
    // player pays as a human: credits >= a, then a. Not hashed.
    using InstallmentHook = std::function<float(PlanetIndex planet, uint32_t queue, const BuildEntry& head, float a)>;
    void set_installment_hook(InstallmentHook hook) { hooks_.installment = std::move(hook); }

    // ---- story / script event stream (S4, galactic_events.hpp) --------------------------------------------
    // Off by default. Events are appended in emission order; the stream is not part of hash_state.
    void set_emit_events(bool on) { emit_events_ = on; }
    // storyb t14 (legacy docs/re/GAME_SCORING.md §3): synchronous GameScoring signals that need the objects alive, called on the sim
    // thread at the signal moment whether or not events are emitted. destroyed: every object destroy_object removes
    // (fleet members first, never the fleet object), before it leaves the store. neutralized: a hero neutralized
    // (executor 0x616740 step 3), with the counted type and the neutralizer (still on the map). Not hashed, not saved.
    struct ScoringHooks {
        std::function<void(ObjectHandle object)> destroyed;
        std::function<void(uint32_t hero_type, ObjectHandle neutralizer)> neutralized;
    };
    void set_scoring_hooks(ScoringHooks hooks) { hooks_.scoring = std::move(hooks); }
    // #65 t05 (legacy docs/re/STY1_OBJECT_SETTERS_RE_ANSWERS.md §3 [H]): whether `shooter` checks contested space before a
    // Planet_Destruction shot, the object bit +0x3a2 & 0x40 the Lua Set_Check_Contested_Space writes (set on every new
    // object). The bit lives with the script state, so the story session answers through the hook; no hook = set. Not
    // saved or hashed here (the script state saves it).
    using ContestedCheckHook = std::function<bool(ObjectHandle shooter)>;
    void set_contested_check_hook(ContestedCheckHook hook) { hooks_.contested_check = std::move(hook); }
    bool checks_contested_space(ObjectHandle shooter) const { return !hooks_.contested_check || hooks_.contested_check(shooter); }
    // Space combat can begin and end inside one conflict service. Signal both transitions
    // synchronously so listeners see the participating fleets before losses are applied.
    using SpaceConflictHook = std::function<void(PlanetIndex, int32_t, int32_t, bool)>;
    void set_space_conflict_hook(SpaceConflictHook hook) { hooks_.space_conflict = std::move(hook); }
    void notify_space_conflict(PlanetIndex planet, int32_t attacker, int32_t defender, bool begin) const {
        if (hooks_.space_conflict) hooks_.space_conflict(planet, attacker, defender, begin);
    }
    // Retreat signal 0x1b (legacy docs/re/A2M_T08_T10_T14_RE.md t10.3 [H]): raised only by the retreat functions 0x2ba6c0
    // (space: on each fleet that leaves) and 0x2ba850 (ground: on each unit that lifts off). The galactic AI's task-force
    // handler 0x6cf810 releases its forces when the sender is its elected FleetObject, or the member when it is one.
    // [port] Raised synchronously by ConflictManager::retreat_fleets / retreat_ground after the move is ordered.
    using RetreatHook = std::function<void(ObjectHandle sender)>;
    void set_retreat_hook(RetreatHook hook) { hooks_.retreat = std::move(hook); }
    void notify_retreat(ObjectHandle sender) const {
        if (hooks_.retreat) hooks_.retreat(sender);
    }
    const std::vector<GalacticEvent>& events() const { return events_; }
    // Moves the pending events to the end of `out` (stream order) and clears the stream.
    void drain_events(std::vector<GalacticEvent>& out);
