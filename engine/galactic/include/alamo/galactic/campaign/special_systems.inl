// GalacticSim member declarations. Included inside the class in campaign.hpp.
    // ---- P4 sim: FoC galactic special systems (src/special_systems.cpp; overview in special_systems.hpp) ---------------
    // Hero trigger (P4 6.1): every Ground_Activated ability of the unit's type, list order ("apply all"); accept and
    // black-market gate first; an apply that returns true with Causes_Despawn draws vf12 = Get_Float(Min_, Max_Respawn_
    // Time) (one synced draw) and the unit departs (respawn + despawn) unless the apply already removed it ([L] double
    // departure: the extra draw is made, the respawn is scheduled once). Not "ready"/mode tests beyond Initially_Enabled
    // [port]. Returns true when some ability applied; *accepted = some ability accepted (a human's dialog counts).
    bool ground_activated_trigger(ObjectHandle unit, PlanetIndex planet, bool* accepted = nullptr);
    // Respawn scheduling (P4 6.2, 0x48eb10 -> 0x3fe0a0): seconds <= 0 -> Default_Hero_Respawn_Time; a time < 0 then
    // queues NOTHING but still reports success [H quirk kept: Thrawn's Revenge's -360 default loses every
    // default-time respawn]; a named hero with a pending entry is not queued twice. planet invalid = the hero's
    // location. Due = mode frame + int(30 * time + 0.5). False only for a dead hero / no planet.
    bool schedule_hero_respawn(ObjectHandle hero, PlanetIndex planet, float seconds);
    // mcx4 t05 (legacy docs/re/MCX4_RE_ANSWERS_TACTICAL.md §13): a battle death in galactic mode. "Hero defeated" 0x3a01f0 for
    // a type with Is_Named_Hero / Is_Generic_Hero (own or the first member's) schedules 0x48eb10(hero, planet,
    // Default_Hero_Respawn_Time); called by the battle-end write-backs and the auto-resolve kills before the object is
    // removed. The port's companies are single objects, so the parent (TRANSPORT / TEAM) tests have nothing to test.
    // False when the object is no hero or nothing was scheduled.
    bool hero_defeated(ObjectHandle hero, PlanetIndex planet);
    // schedule_hero_respawn then despawn (0x48cf20: removed without a death event).
    bool hero_depart(ObjectHandle hero, PlanetIndex planet, float seconds);
    std::span<const RespawnEntry> respawns_pending(PlanetIndex planet) const;
    // mcx4 t09 (legacy docs/re/MCX4_T09_RE_ANSWERS.md Q6, 0x3d2020): the galaxy-map ability button a unit shows over a planet
    // (activated_ability_slot_of in special_data.hpp). A planet with the story kNoAbilities gate (0x4470b0) shows none;
    // a fleet is looked through only when it holds exactly one unit.
    ActivatedAbilitySlot activated_ability_slot(ObjectHandle unit, PlanetIndex planet) const;
    // Black market (P4 1).
    int32_t player_tech(int32_t player) const;
    std::vector<BlackMarketOffer> bm_offers(int32_t player, PlanetIndex planet, ObjectHandle hero = {}) const;
    std::span<const uint32_t> bm_purchased(int32_t player) const;
    bool bm_has_item(int32_t player, uint32_t item) const;
    // The Must_Be_Bought_On_Black_Market gate (P4 1.5, 0x39bbd0 / 0x39b0b0): allowed unless `must_be_bought` and some
    // item lists `ability_name_crc` (special_name_crc of the ability name, as written) and the player owns none of the
    // items listing it [inferred for several items]. An ability no item lists is allowed (the TR case).
    bool bm_allows_unit_ability(int32_t player, uint32_t ability_name_crc, bool must_be_bought) const;
    bool bm_allows_special_ability(int32_t player, uint32_t ability_name_crc, bool must_be_bought) const;
    // Executor 0x61ab60 (command kind 4 and the AI path): buyer alive (and the player's [port]); price and seconds are
    // re-quantized (q8 / q5); price > credits -> nothing (CannotAfford); else charge, add the item (idempotent), then
    // the hero departs (respawn at `planet` after `respawn_seconds`, 0 = default).
    RejectReason bm_execute_purchase(int32_t player, PlanetIndex planet, ObjectHandle hero, uint32_t item, float price,
                                     float respawn_seconds);
    bool bm_give_item(int32_t player, std::string_view item_name);  // story reward GIVE_BLACK_MARKET 0x7E: free
    void set_bm_tutorial(int32_t player, bool on);
    void set_sabotage_tutorial(int32_t player, bool on);
    // Sabotage (P4 2). Options of `saboteur`'s first sabotage ability at the planet (SabotageOption values).
    std::vector<uint8_t> sabotage_options(PlanetIndex planet, ObjectHandle saboteur) const;
    // round_half_away(Sabotage_Cost_Credits * factor^n), n = the planet's sabotage counter; -1 when the base cost <= 0;
    // tutorial: Tutorial_Sabotage_Cost_Credits unscaled. factor^n by repeated float multiplication [port: powf is a CRT
    // transcendental; exact for the vanilla 2.0].
    int32_t sabotage_cost(int32_t player, PlanetIndex planet, ObjectHandle structure, ObjectHandle saboteur = {}) const;
    std::vector<SabotageTarget> sabotage_targets(int32_t player, PlanetIndex planet, ObjectHandle saboteur = {}) const;
    // Executor 0x5b21a0 (command kind 5).
    RejectReason sabotage_execute_structure(int32_t player, PlanetIndex planet, ObjectHandle saboteur, ObjectHandle structure,
                                            float cost, float respawn_seconds);
    bool sabotage_structure_reward(PlanetIndex planet, uint32_t type);  // story SABOTAGE_STRUCTURE 0x81
    int32_t sabotage_count(PlanetIndex planet) const { return valid_planet(planet) ? planets_[planet].sabotage_count : 0; }
    // Super-weapon hack (P4 3).
    ObjectHandle hack_find_super_weapon(PlanetIndex planet) const;
    float hack_cost() const { return rules_->special.hack_cost; }
    RejectReason hack_execute(int32_t player, PlanetIndex planet, ObjectHandle hacker, float cost);  // executor 0x61b9f0
    // Rebel tech theft (REMAINING_GAPS 1.1-1.3): the dialog rows of a slicer at the planet, candidate order (the slicer
    // owner's slice_candidates at its current tech; empty when there are none).
    std::vector<SliceEntry> slice_entries(int32_t player, PlanetIndex planet, uint32_t ability) const;
    // Execute 0x619160 (command kind 2 and the AI pick): vigilance, the success draw s, the failure-kind draw k, the
    // unlock (+ tech raise when only_one), respawn scheduling and the despawn. True on success.
    bool slice_execute(int32_t player, PlanetIndex planet, ObjectHandle slicer, const SliceEntry& e, float respawn_seconds,
                       bool only_one);
    // Planet destruction, the IG-88 hack path (0x61b790; TSW_PLANET_DESTROY §5): planet_destroy_core() plus the hack's
    // extras - orbiting objects removed (reverse; this includes the hacked weapon; heroes get a default-time respawn),
    // starbase cleared, owner := the neutral player. False for an invalid or already destroyed planet. [port] the orbit
    // removal runs inside the core, before the structures (the original runs it after the core): the destroy / respawn
    // order of the earlier single routine, so hack CRCs do not move.
    bool planet_destroy(PlanetIndex planet, int32_t destroyer);
    // The shared routine 0x3f76c0 (TSW_PLANET_DESTROY §5; hack, galactic Death Star and tactical super weapon):
    // PLANET_DESTROYED event (value = `event_value`: 1 marks a tactical TSW kill, whose story event goes to the battle's
    // plots only), siphon cleared, structures removed, corruption cleared, destroyed set, surface objects removed
    // (reverse; heroes respawn). Orbit fleets, starbase and owner are NOT touched. False when invalid / already destroyed.
    bool planet_destroy_core(PlanetIndex planet, int32_t destroyer, int32_t event_value = 0);
    // Victory 7 leader test (§6; 0x42a7b0 / 0x707670): the victim = the planet's owner (D +0x6c); its faction's
    // Faction_Leader must be a team member (Company_Units) of an object on the planet's surface (D +0xe0). Only members
    // are compared, not a company object itself; orbit fleets do not count. [port] a bare ground unit (a
    // type without Company_Units) is its own one-unit transport, so a surface unit of the leader type itself counts.
    // [M] members one level deep only; exact type match (variants such as Tyber_Zann_Passenger do not count).
    // [port] the condition record's optional leader-name list is not modelled (the claim is granted by the side's
    // condition list, victory.hpp).
    bool super_weapon_leader_hit(PlanetIndex planet) const;
    // Tactical super weapon, galactic part of state 9 (TSW_PLANET_DESTROY §4 steps 7-9), called by the battle host in the
    // tactical frame of the shot: leader test -> claim 7 (countdown 30) for `tsw_owner`, then planet_destroy_core(value
    // 1). Returns true when the planet was destroyed; *leader_hit = the test hit (the battle then ends with victory 0x10).
    bool tsw_destroy_planet(PlanetIndex planet, int32_t tsw_owner, bool* leader_hit = nullptr);
    // Locked ("obsolete") list P +0x1C8 (hack step 1, story LOCK_UNIT / BUILDABLE_UNIT P2, Lua Lock_Tech): add 0x27f7c0 /
    // remove 0x286100. Removing does not unlock: Lua Unlock_Tech is unlock_tech().
    void lock_type(int32_t player, uint32_t type, bool locked);
    bool type_locked(int32_t player, uint32_t type) const;       // in the locked list
    // Unlocked list P +0x1B0 (add 0x27f860: no duplicates, unlock order). `source` = the TypeUnlocked event value.
    void unlock_type(int32_t player, uint32_t type, int32_t source = 3);
    bool type_unlocked(int32_t player, uint32_t type) const;
    void remove_unlock(int32_t player, uint32_t type);           // 0x286150 (corruption replaced)
    // Lua Unlock_Tech 0x604540 / story BUILDABLE_UNIT P1: leaves the locked list and joins the unlocked list, no tech
    // check (REMAINING_GAPS 1.5 items 2-3).
    void unlock_tech(int32_t player, uint32_t type);
    // Story BUILDABLE_UNIT (reward 1, 0x45e8b0): P1 unlock_tech, P2 (kNoIndex = none) locked; then, only for the
    // GameConstants Good_Side_Name faction, raise the tech when no sliceable candidate remains at the current tech.
    void buildable_unit_reward(int32_t player, uint32_t unlock, uint32_t obsolete);
    // Affiliation test of the sweep / slice candidates (0x3751a0; hand-built rules: an empty list = any faction).
    bool type_affiliated(uint32_t type, int32_t player) const;
    // Slice candidates (0x618cb0, type order): affiliated, Tech_Level <= tech, Build_Initially_Locked, not unlocked, not
    // locked, Build_Can_Be_Unlocked_By_Slicer.
    std::vector<uint32_t> slice_candidates(int32_t player) const;
    // Production-disabled list P +0x1E0 (story ENABLE_BUILDABLE 0x70 / DISABLE_BUILDABLE 0x6F). Read by the GUI build
    // bar and AI production only, not by buildability (REMAINING_GAPS 1.5).
    void set_production_disabled(int32_t player, uint32_t type, bool disabled);
    bool production_disabled(int32_t player, uint32_t type) const;
    // Build-locked = in the locked list, or Build_Initially_Locked and not unlocked (MagicPlan +0xC1 / 0x282580;
    // always enforced, REMAINING_GAPS 1.5: every unlock source is wired - slice, tech sweep, story BUILDABLE_UNIT, Lua
    // Unlock_Tech / Give_Random_Sliceable_Tech, corruption). prerequisites_met / enqueue / buildable refuse build-locked
    // types.
    bool build_locked(int32_t player, uint32_t type) const;
    // Income abilities (P4 4) and the economy panel (P4 4.3).
    std::vector<EconomyRow> economy_breakdown_by_tag(int32_t player) const;
    float economy_income_for_tag(int32_t player, uint32_t tag) const;
    float mining_income(int32_t player) const { return economy_income_for_tag(player, economy_mining_tag()); }
    // Corruption (P4 5).
    std::span<const CorruptionChoiceDef> corruption_choices(PlanetIndex planet) const;
    const CorruptionChoiceDef* corruption_choice(PlanetIndex planet, int8_t type) const;  // first of that type
    bool corruption_accepts(PlanetIndex planet, ObjectHandle defiler) const;  // Accept vf5 0x52be20
    CorruptionRequirements corruption_requirements(int32_t player, PlanetIndex planet, const CorruptionChoiceDef& choice) const;
    // AI pick (0x52b160): candidates passing all four checks, weights of P4 5.4, one Get_Float(0, total) draw when
    // total > 0; returns an index into corruption_choices(planet), -1 = none.
    int32_t corruption_ai_pick(int32_t player, PlanetIndex planet);
    // Executor checks in the original order (P4 5.2): credits (cost <= 0 or <= credits, else NoCredits), the charge,
    // then the Required_Unit check (UnitsUnmet: no refund [H as read]), then the consumed prerequisites (P4 5.3).
    // The choice comes from the planet type; without one (hand-built rules) `fallback_cost` is used and there is no
    // unit check.
    CorruptionCharge corruption_charge(int32_t player, PlanetIndex planet, int8_t type, float fallback_cost);
    void count_corruption(int32_t player, int8_t type);  // completed counter +1 (0x2820a0; [M] also a won mission)
    int32_t corruptions_completed(int32_t player, int8_t type) const;
    bool special_state_default() const;  // nothing of the P4 state set (the CRC tail is skipped)
