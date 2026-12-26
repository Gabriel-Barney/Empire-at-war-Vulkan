// CombatSystem member declarations. Included inside the class in combat_system.hpp.
    // ---- S9: hooks and ability-facing API ----
    void set_hooks(CombatHooks* hooks) { hooks_ = hooks; }
    // RNG used by Take_Damage listeners called outside tick() (tick() binds its own for the tick).
    void bind_rng(SimRng* rng) { bound_rng_ = rng; }
    const CombatData& data() const { return *data_; }
    uint32_t desc_index(ObjectId id) const;  // UnitDesc index (0 if unknown)
    int32_t owner(ObjectId id) const;
    Vec3 position(ObjectId id) const;
    Vec3 facing(ObjectId id) const;
    uint32_t flags(ObjectId id) const;
    uint32_t team(ObjectId id) const;
    ObjectId unit_id_at(size_t index) const;  // ascending id order (index < unit_count())
    Vec3 position_at(size_t index) const { return units_[index].pos; }  // position(unit_id_at(index)) without the id lookup
    uint32_t hardpoint_count(ObjectId id) const;
    // the index of the unit's first hardpoint (HardPoints order) whose type name equals `name` ASCII
    // case-insensitively (Lua Take_Damage(n, name), R1_T01_HARDPOINT_RUN); -1 for none / an unknown unit.
    int32_t hardpoint_by_name(ObjectId id, std::string_view name) const;
    HardpointKind hardpoint_kind(ObjectId id, uint32_t hp) const;
    float hardpoint_max(ObjectId id, uint32_t hp) const;  // HP_Get_Max_Health
    bool hardpoint_targetable(ObjectId id, uint32_t hp) const;  // live and Is_Targetable
    // cmb2 t04 (FIGHTER_FLYING §4.11 D 7, 0x396ce0): the world position of the unit's hard point `hp` (its attach offset);
    // false for an unknown unit or index
    bool hardpoint_world(ObjectId id, int32_t hp, Vec3& out) const;
    uint32_t live_hardpoints(ObjectId id, HardpointKind kind) const;  // functioning: not destroyed, not disabled
    ObjectId hardpoint_opportunity_target(ObjectId id, uint32_t hp) const;
    // #571 (the battle cam's hardpoint shot, 0x3856a0 [M]): the hard point's current target, its own (HP_Set_Target,
    // +0x40) when set, else its opportunity target (+0x50); kNoObject for none or an unknown unit or index.
    ObjectId hardpoint_target(ObjectId id, uint32_t hp) const;
    int32_t choose_target_hardpoint(ObjectId attacker, ObjectId target) const;  // 0x394610
    int32_t closest_hardpoint(ObjectId target, Vec3 from, bool targetable_only) const;  // 0x394a80
    bool can_attack(ObjectId id) const;  // has a live weapon
    // ---- fog follow-up: space-station special weapon (legacy docs/re/SCRIPT_GAPS.md §1.1 step 5; Lua Fire_Special_Weapon on a
    // DUMMY_STAR_BASE through lua::ScriptWeaponHooks::station_readiness / station_fire) ----
    // The special-weapon hard point: the first WEAPON_SPECIAL hardpoint in HardPoints order (0x394e60), -1 none.
    int32_t special_weapon_hardpoint(ObjectId station) const;
    // Readiness (0x385c00 [port]: the recharge formula is not reproduced): < 0 no such hard point, 0 destroyed /
    // disabled, 1 when its cooldown has run out, else 1 - cooldown / (Fire_Max_Recharge_Seconds x fps), >= 0.
    float special_weapon_readiness(ObjectId station) const;
    // Can-fire test (0x386220): live station and target, target an enemy of the station's owner and a valid
    // target, NOT FOW-hidden for the owner with force 1 (CombatHooks::target_hidden), inside the hard point's fire
    // cone, 2D distance from its fire bone (A, or the A-B midpoint) <= fire range + target radius and >= the
    // minimum range. Protection (0x540140) is not modelled [port].
    bool special_weapon_can_fire(ObjectId station, ObjectId target) const;
    // Target assignment (0x3822e0 [port]): an attack order on `target` (CombatSystem::order_attack). False when
    // special_weapon_can_fire fails.
    bool special_weapon_fire(ObjectId station, ObjectId target);
    // ---- S8 t26 (TACTICAL_COMBAT §3.1.1 "Fire-at-position order") ----
    // Fire_Lobbing_At_Position's combat half (0x4ea3f0: TD +0x30..+0x38 := point, +0x3c := 1; a second order before the
    // shot overwrites the point). The caller checks readiness / base power and restarts the special-weapon pack (the
    // battle host: SpecialWeaponSystem::fire_lobbing_at). False unless `id` is a live LOBBING_SUPERWEAPON unit with an own
    // weapon. The lobbing service (after the WEAPON service, every tick) waits for the turret aim (TURRET + a lob
    // solution from the next fire bone; the turret slews Turret_Rotate_Speed degrees per service from its
    // current angles, within the undeployed extents), stamps the frame on the service the aim is reached, and
    // Lobbing_Superweapon_Chargeup_Frames later sets "charged" (+0x3d). The WEAPON service then skips its recharge wait,
    // fires at the point with no target object and clears the order after a successful spawn (a failed one retries).
    bool order_fire_at_position(ObjectId id, Vec3 point);
    // The order state: 0 none, 1 pending (charging), 2 charged; `point` = the ordered point while one is pending.
    uint8_t fire_at_position_state(ObjectId id, Vec3* point = nullptr) const;
    // True for a live LOBBING_SUPERWEAPON unit with an own weapon (the units order_fire_at_position accepts).
    bool fires_at_position(ObjectId id) const;
    std::span<const LobEvent> lob_events() const { return lob_events_; }  // this tick's (cleared at tick start)
    // this tick's signal 0x1E raises (AttackStateEvent), in service order (cleared at tick start).
    std::span<const AttackStateEvent> attack_state_events() const { return attack_events_; }
    // ---- L1 systems ----
    // A host-launched projectile (ProjectileLaunch). Max travel = the 3-D distance to the aim point (+ the target's
    // radius for a unit target), so a point shot detonates at the point (expiry: area damage / ion stun). It is
    // first stepped on the next tick, as weapon shots. False for an unknown projectile or a dead / missing target.
    // a category-3 projectile (LOB_SOLVER §5.1 / §5.2) leaves from `from` toward the un-led target point (the
    // target's position + its Ranged_Target_Z_Adjust, or `point`) on the solver's arc and speed, the yaw from the led aim;
    // no solution -> nothing is spawned, false.
    bool launch_projectile(const ProjectileLaunch& l, uint32_t frame);
    // spawn a thrown saber (SaberLaunch); returns its serial, 0 when the projectile index is invalid.
    uint32_t launch_saber(const SaberLaunch& l, uint32_t frame);
    // the saber's position while it flies (alive); false once it expired / detonated or for an unknown serial.
    bool saber_position(uint32_t serial, Vec3& out) const;
    // S8 t04 (LOB_SOLVER §2, §3): the lob solver for ProjectileDesc `projectile` (category 3 only; G = gravity x lob
    // mod, Can_Lob_Slower) from `from` to `to`; false = no arc (or not a grenade). `out` may be null.
    bool lob_solution(uint32_t projectile, Vec3 from, Vec3 to, LobSolution* out = nullptr) const;
    // 0x398440: the unit's position + its type's Ranged_Target_Z_Adjust (z); the origin for an unknown id.
    Vec3 target_point(ObjectId id) const;
    // the unit's target radius (UnitDesc::radius, as the projectile max travel reads it); 0 for an unknown id.
    float target_radius(ObjectId id) const;
    // land rocket terrain (heightmap h(x, y) and its extent box, legacy docs/re/S9_DEATH_CLONE_SHIELDS.md §2.4.4 mode 1,
    // §2.4.6 ground points). Read in the serial commit phase only; also the land grenade ground test (LOB_SOLVER
    // §6.2). Unset [port]: flat ground at z 0, no box.
    void set_rocket_terrain(RocketTerrain t) { rocket_terrain_ = std::move(t); }
    // the terrain surface queries (land; not saved: the host re-attaches them, like the rocket terrain).
    void set_surface_queries(SurfaceQueries q) { surface_ = std::move(q); }
    // the surface type under a live unit (the SurfaceFX reading: water types under water); 0 in space / unset.
    uint32_t surface_type(ObjectId id) const;
    // #296 surface_mod_icon (presentation, surface_status_icon in surface_fx.hpp): what the unit's SurfaceFX instances do to
    // the status icon string on entering its current surface, folded in instance order: `keep` true when every instance
    // leaves the previous string, else `icon` is the new one ("" = cleared). Returns the surface type (0: none / space /
    // no SURFACE_FX instance).
    uint32_t surface_icon_step(ObjectId id, bool& keep, std::string& icon) const;
    // trn1 t05 (MOVEMENT §3.4 item 9, 0x376990): On_Fire_Speed_Modifier while the unit burns, else 1.
    float burn_speed_factor(ObjectId id) const;
    // the host's tree set for detonations it triggers between ticks (DETONATE_REMOTE_BOMB). Set at setup so a
    // detonation before the first tick after a load queries the same trees as an uninterrupted run; tick() also sets it.
    void set_trees(const TreeSet* trees) { last_trees_ = trees; }
    // Spline-rocket state of projectile i (serial order); false when it is not a spline rocket.
    bool rocket(size_t i, RocketView& out) const;
    // Tactical weather (weather.hpp, L1_S4_REMAINING §3.2): accuracy modifier m per Projectile_Category; land shots'
    // inaccuracy radius / spread x (2 - m) (the ability inaccuracy override stays unscaled [M]). All 1 = no effect
    // (the default; bit-identical). [M: every owner is weather-affected.]
    void set_weather_accuracy(const std::array<float, 10>& m) { weather_acc_ = m; }
    // WEAPON_SPECIAL hard points never fire at a target FOW-hidden for their owner with force 1 (FOG_OF_WAR §5.3,
    // the special-weapon consumers): auto-targeted and opportunity shots of such a hard point are skipped while the
    // target is hidden (CombatHooks::target_hidden, force 1; no hooks = nothing hidden, unchanged behaviour).
    // Fog query used by the targeting filter (CombatHooks::target_hidden; false without hooks).
    bool target_hidden(int32_t player, ObjectId target, bool force) const {
        return hooks_ && hooks_->target_hidden(player, target, force);
    }
    // Get_Min_Health_Fraction (0x396470, Lua Get_Hull): hull fraction, or min(hull, hardpoint
    // fraction) for Should_Be_Destroyed_When_All_Hardpoints_Destroyed types, clamped to [0, 1].
    float script_hull(ObjectId id) const;
    float shield_fraction(ObjectId id) const;  // Lua Get_Shield: current / max, [0, 1]; 0 without shields
    bool shield_lockout(ObjectId id, uint32_t frame) const;  // depleted-shield lockout (0x380ad0)
    // Shield regen block (CD +0x131): set when the last functioning generator went offline, cleared when a generator
    // is repaired to max (legacy docs/re/HARDPOINT_DISABLED.md §9.2). DEFEND's shield gate (0x549460) reads it.
    bool shield_regen_blocked(ObjectId id) const;
    void force_regen_service(ObjectId id);  // DEFEND: shield and energy behaviours service next frame
    // Stealth (0x592ae0 target drop): clears the auto/ordered target and every hardpoint target.
    void clear_targets(ObjectId id);
    // s78n t06 (HERO_CLASH §5.2, TACTICAL_COMBAT §5.4.3 item 3): the running hero clashes' hero pairs in start order (the
    // host's HeroClashManager::pairs(), set after every change and after a load; derived, not saved). The in-clash byte
    // +0x3b4 is the unit flag kUnitHeroClash.
    void set_hero_clashes(std::vector<std::pair<ObjectId, ObjectId>> pairs) { clash_pairs_ = std::move(pairs); }
    const std::vector<std::pair<ObjectId, ObjectId>>& hero_clashes() const { return clash_pairs_; }
    // The pairing rule as its callers use 0x39a540: true when neither U nor X is in a hero clash; else only when both are
    // (+0x3b4 set on both) and the first running clash involving U also involves X. A unit left with the flag and no clash
    // (retail's snap quirk) can act on nothing and nothing can act on it. Ids that are not combat units count as not in a
    // clash (a team container: its +0x3b4 stays 0 in a melee clash).
    bool clash_allows(ObjectId u, ObjectId x) const;
    // WeaponBehavior burst reset (ion / lucky shot apply): cooldown 0, pulses = int(Fire_Pulse_Count
    // x FIRE_RATE x (1 + list 6)) [M].
    void reset_weapon_burst(ObjectId id);
    // Missile-shield emitter radius (0 = not an emitter); set by the ability system (4.3).
    void set_emitter_radius(ObjectId id, float radius);
    float emitter_radius(ObjectId id) const;
    // Sensor jamming (0x719620): every live non-allied unit with a locomotor and every non-allied
    // projectile within 3D distance <= radius gets its jammed frame := frame.
    void apply_jamming(int32_t jammer_owner, Vec3 center, float radius, uint32_t frame);
    bool is_jammed(ObjectId id, uint32_t frame) const;  // Is_Jammed (0x39b2f0)
    // Ion stun (0x62b920) with the projectile type's parameters; false if nothing applied.
    bool apply_ion_stun(ObjectId victim, uint32_t projectile_desc, uint32_t frame);
    bool ion_stunned(ObjectId id, uint32_t frame) const;
    uint32_t ion_stun_end(ObjectId id) const;
    float energy(ObjectId id) const;
    bool burning(ObjectId id) const;
    // INFECTION behaviour (0x54, legacy docs/re/S9_DEATH_CLONE_SHIELDS.md §1.5). infection_attached: the unit has the
    // behaviour (active or suspended); infection_suspend_count: its suspend counter (+0x3c; 0 = active = kUnitInfected).
    // suspend_infection = vfunc +0xc0 (counter + 1), resume_infection = vfunc +0xb8 (counter - 1, floored at 0); both
    // are no-ops without the behaviour (the Lua behaviour switch 0x393570 ignores a missing behaviour).
    bool infection_attached(ObjectId id) const;
    uint32_t infection_suspend_count(ObjectId id) const;
    // the pack's frames left (0 without the behaviour) and a unit's spread counter as a candidate (-1 = never
    // counted).
    int32_t infection_frames_left(ObjectId id) const;
    int32_t infection_spread_count(ObjectId id) const;
    void suspend_infection(ObjectId id);
    void resume_infection(ObjectId id, uint32_t frame);
    // Laser defense (0x716230): detonate projectile i (serial order index) at its position (area
    // damage, ion stun) and remove it. False if it was not alive.
    bool detonate_projectile(size_t index, uint32_t frame);
    // Die (0x39bdb0) for scripts / self-destruct: full death sequence (no-op on dead units). `sub_key` = the killing
    // projectile's Damage_Type index (DamageArmorTable damage index, GameConstants Damage_Types order), -1 none.
    void kill_unit(ObjectId id, ObjectId killer, uint8_t kind, uint32_t frame, int32_t sub_key = -1);
    // s78n t12 review (HERO_CLASH §8.1 / §8.4.3): world removal 0x391310 WITHOUT Die 0x39bdb0 - the vehicle a thief's
    // capture clone replaces ("kill the vehicle silently"). The unit goes dead (kUnitDead, killer recorded, the
    // unit_dying hook) and raises its DeathEvent with kind kKindNoDeathClone, and 0x391310's Tactical_Respawn /
    // Destruction_Survivors run; but no hardpoint dies (no HardpointEvent), and there is no death clone, no death
    // projectile and no DeathBehavior draw.
    // (named apart from remove_unit(id), the host's removal of a unit from the combat system.)
    void remove_from_world(ObjectId id, ObjectId killer, uint32_t frame);
    std::span<const HardpointEvent> hardpoint_events() const { return hp_events_; }  // this tick
    // the stun visuals of the last kStunVisualKeepFrames frames (presentation only; record order).
    static constexpr uint32_t kStunVisualKeepFrames = 64;
    std::span<const StunVisualEvent> stun_visual_events() const { return stun_visuals_; }
    // vis1 t08 (TRU1_A A2 step 3, presentation only, const): where the unit's straddle segment crosses the dome of the
    // shield it straddles (base_shield_straddled), with the dome's outward normal there; false when it straddles none.
    bool base_shield_contact(ObjectId id, Vec3& point, Vec3& normal) const;
    std::span<const SmokeEvent> smoke_events() const { return smoke_events_; }      // this tick
    // #688 (presentation; 0x636e80 [H]): the infected units whose coughing sound plays this tick (the INFECTION
    // service's frame % 60 Get_Int(0, 4) came up 0). Not saved; cleared at each tick start and by a load.
    std::span<const ObjectId> cough_events() const { return cough_events_; }
    std::span<const DamageEvent> damage_events() const { return damage_events_; }   // this tick (A1 AI)
    std::span<const HitEvent> hit_events() const { return hit_events_; }            // this tick (S10-int, R4)
    std::span<const ShotEvent> shot_events() const { return shot_events_; }         // this tick (OI fog)
    std::span<const SurvivorEvent> survivor_events() const { return survivor_events_; }  // this tick (OI abilities)
