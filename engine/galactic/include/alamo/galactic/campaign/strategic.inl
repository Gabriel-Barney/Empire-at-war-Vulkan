// GalacticSim member declarations. Included inside the class in campaign.hpp.
    // ---- OI galactic (legacy docs/re/STRATEGIC_GAPS.md = SG; src/strategic.cpp) -------------------------------------------
    // Fleet speed multiplier M (SG 2.1) = D x mode scale x 1.0, read by every departure (the mode rewrites it every
    // tick; D = debug game speed, 1.0). [port] the mode scale is 1.0, not Object_Max_Speed_Multiplier_Galactic (the
    // 2026-10-28 playtest: 5.0 made fleets ~5x faster than retail; see strategic.cpp).
    float fleet_speed_multiplier() const;
    // Company transports (SG 1.7). Port model: a company (DUMMY_GROUND_COMPANY with a Company_Transport_Unit) is one
    // galactic object whose store type stays the COMPANY type (the "original type" of build counts, AI learning, story
    // and battles); the sim treats it as a TRANSPORT of type Company_Transport_Unit[0] carrying the Company_Units:
    // travel_type() is what hyperspace speed and capability read (SG 1.7 "Speed": transports count with their own type).
    // Placement at creation: surface when accessible, surface_forces < Max_Ground_Forces_On_Planet and no member
    // Always_Spawn_In_Orbit while (stealthed or no hostile visible object in orbit) [M]; else a NEW Galactic_Fleet in
    // orbit. A company type without a transport keeps the former surface placement [port: the original creates
    // nothing]. Launch / land / form: FleetManagement ops (FleetOp).
    uint32_t travel_type(ObjectHandle unit) const;          // transport type of a company, else the store type
    bool can_jump(std::span<const ObjectHandle> units) const;  // preview departure without splitting off squadrons
    bool is_company_transport(ObjectHandle unit) const;     // a company with a Company_Transport_Unit
    // The representative type 0x3973b0 (L1P4_LUA_GAPS 1.2, A2GAL_READINGS 3.2): a fleet's squadron type (FLEET
    // behaviour), a transport's company type (TRANSPORT behaviour), a team's type, else the object's own type. Port
    // model: a squadron and a company are single objects whose store type IS that squadron / company type, and a fleet
    // object's own type stands for Galactic_Fleet, so this is the store type for every galactic object (kNoIndex for a
    // stale handle). The galactic Activate_Ability fleet filter and steal_unit match on it.
    uint32_t representative_type(ObjectHandle object) const;
    int32_t surface_forces(PlanetIndex planet) const;       // 0x3f9530 [M]: live surface units, any owner
    // Buildability 0x2804d0 in the SG 1.3 order. check_credits: step 6 for players with Is_Human (+0x62 [M]).
    BuildCheck build_check(int32_t player, PlanetIndex planet, uint32_t type, bool check_credits = false, bool cost_last = false) const;
    int32_t built_count(int32_t player, uint32_t type) const;  // step 22 count (0x281c70: + containers listing `type`)
    int32_t live_count(int32_t player, uint32_t type) const;   // step 23 live count (0x281df0)
    int32_t max_tech_level(int32_t player) const;
    void set_max_tech_level(int32_t player, int32_t level);    // story SET_MAX_TECH_LEVEL
    // Galactic stealth (SG 2.2). The byte is set at creation for types with an Initially_Enabled Galactic_Stealth_Ability
    // (Galactic_Automatic) and by set_galactic_stealth (ability activation / deactivation). hidden() = predicate 0x3a9760:
    // removed (dead), a fleet whose every member is hidden, else the byte (a company transport: its type's flag = all
    // cargo stealthed).
    void set_galactic_stealth(ObjectHandle object, bool on);
    bool galactic_stealth(ObjectHandle object) const;  // the byte
    // cu8f t04b (CU8F_T04_T06_RE §2): Lua Set_Prefer_Ground_Over_Space, the UNIT_AI data pack byte +0x39 (default true;
    // the setter refuses objects without UNIT_AI, so they always read true). Its only reader is the galactic AI free
    // store's auto-land of AI transports in an orbiting fleet: false keeps the unit in orbit. Kept as the ids set to
    // false; saved (v5); hashed in the "OIG1" tail once a live unit is false.
    void set_prefer_ground_over_space(ObjectHandle object, bool on);
    bool prefer_ground_over_space(ObjectHandle object) const;
    bool hidden(ObjectHandle object) const;
    // DetectHeroAbility service (SG 2.2) for one detector: candidates = stealthed objects in the detector's planet orbit,
    // then its surface (list orders); a non-allied candidate is discovered when not (detector generic and candidate
    // named) and ((detector named and candidate generic) or one synced Get_Float(0,1) draw < chance). Discovery clears
    // the byte [M: the discovery mark 0x3a0110]. A draw below the chance makes a second synced draw r2 (MCX4_T09_RE_ANSWERS
    // Q11, also at evade 0.0): r2 < the candidate type's Evade_Detection_Chance cancels the detection. Returns the number
    // discovered. No FoC type has a detector ability.
    int32_t detect_stealthed(ObjectHandle detector, float chance);
    // Planet-info display queries (REMAINING_GAPS 6.3 as corrected 2026-10-28; GUI and planet info only, no sim effect,
    // nothing written or hashed). "player can see X at planet":
    //   1. corruption bypass (queries marked B): the planet is corrupted and the player's faction
    //      Benefits_From_Corruption -> true;
    //   2. stealth gate: with Planet_Starbase_Stealth (S) and a starbase owner (D +0x13c), or Planet_Groundbase_Stealth (G)
    //      and a ground-base owner (D +0x124 [port: the owner of the first live ground structure]), the player must be
    //      allied with that owner (0x2823c0 [M]), else false [port reading: passing continues to step 3];
    //   3. the bit test on visibility_mask(planet, player) (0x50c550 = the fold; true when any bit of the query is set).
    // Query (address): bypass, gate, bits:
    //   StarbaseLevel (0x50c420) B S 0x2, else fallback: allied with the starbase owner, or the faction's
    //     info_base_level_threshold (+0x20ac [M]) <= the starbase level (D +0x148);
    //   GroundBaseLevel (0x50b840) B G 0x4, else the same fallback with the ground-base owner / ground_base_level (D +0x130);
    //   FleetContents (0x50b3f0) B S 0x40; FleetPresence (0x50b4c0) B S 0x10 | 0x20 (0x10, or the NumFleets query);
    //   NumFleets (0x50b5a0) B S 0x20 (rest not traced); GroundCompanyContents (0x50b970) B G 0x100;
    //   NumGroundCompanies (0x50ba40) B G 0x80 | 0x100; MostPowerfulShip (0x50bb10) S 0x10000;
    //   SpecialStructures (0x50c300) B S+G 0x200; PoliticalControl (0x50c270) B 0x400 | 0x800;
    //   CreditIncome (0x50b2a0) 0x8 | 0x8000; CreditIncomeBreakdown (0x50b2d0) 0x8000; MinorStealthHeroes (0x50b370) B 0x2000;
    //   MajorStealthHeroes (0x50b2f0) B 0x4000; ForceSensitiveHeroes (0x50b820) 0x20000.
    // False for an invalid player or planet. The composite ownership check 0x50bf10 and the per-object 0x50bba0 are not
    // exposed ([M] readings).
    enum class PlanetInfo : uint8_t {
        StarbaseLevel, GroundBaseLevel, FleetContents, FleetPresence, NumFleets, GroundCompanyContents, NumGroundCompanies,
        MostPowerfulShip, SpecialStructures, PoliticalControl, CreditIncome, CreditIncomeBreakdown, MinorStealthHeroes,
        MajorStealthHeroes, ForceSensitiveHeroes
    };
    bool can_see_planet_info(int32_t player, PlanetIndex planet, PlanetInfo what) const;
    // Same as can_see_planet_info when the caller already computed visibility_mask(planet, player).
    bool can_see_planet_info_masked(int32_t player, PlanetIndex planet, PlanetInfo what, uint32_t vis_mask) const;
    bool can_see_starbase_info(int32_t player, PlanetIndex planet) const;    // PlanetInfo::StarbaseLevel (0x50c420)
    bool can_see_groundbase_info(int32_t player, PlanetIndex planet) const;  // PlanetInfo::GroundBaseLevel (0x50b840)
    // #1025 (0x50bf10 [H], decompile): whether `player` sees who owns `planet`. Yes when the planet is corrupted and the
    // player's faction Benefits_From_Corruption, or its owner is the LOCAL player (retail compares with the local player,
    // not `player`). Without Planet_Groundbase_Stealth: yes on visibility bit 0x1 (Planet_Ownership) when the type has no
    // Planet_Starbase_Stealth, or with one of the player's fleets in orbit (D +0xc0 list). Then yes when the starbase
    // level is visible (0x50c420) and > 0, the ground base level is visible (0x50b840) and > 0, or the ground company
    // contents are visible (0x50b970) and a surface unit (D +0xe0) is alive; else no. Display only: nothing written.
    bool can_see_planet_owner(int32_t player, PlanetIndex planet) const;
    bool can_see_planet_owner_masked(int32_t player, PlanetIndex planet, uint32_t vis_mask) const;
    // #1025 (the galaxy-map pass 0x3ea1b0 [H]): the owner whose faction colour the map shows for `planet` to `player` -
    // the planet name, value text, radar blip, ring and level pips. The owner when the raw revealed byte (D +0x2c9) is set
    // and can_see_planet_owner(player, planet); else kNoPlayer (the Neutral faction's colour).
    int32_t map_owner(int32_t player, PlanetIndex planet) const;
    // Same as map_owner when the caller already computed visibility_mask(planet, player).
    int32_t map_owner_masked(int32_t player, PlanetIndex planet, uint32_t vis_mask) const;
    static constexpr uint32_t kPlanetVisStarbase = kVisStarbaseLevel, kPlanetVisGroundbase = kVisGroundBaseLevel;
    // Victory events (SG 1.4). The super weapon of a battle at `planet` = the first live object in its orbit (fleet
    // order, member order) whose type has a Planet_Destruction_Ability [port: the conflict record's +0x28 id].
    ObjectHandle super_weapon_at(PlanetIndex planet) const;
    // Battle resolution (mode common tick 0x3639d0): weapon alive and not the winner's, and the winner owns any
    // Is_Super_Weapon_Killer object -> the weapon is killed and claim 3 (countdown 5); else when the weapon's owner's
    // playable enemies own no undestroyed planet -> claim 6 for the owner (countdown 30). Returns true when killed.
    bool resolve_battle_super_weapon(PlanetIndex planet, int32_t winner);
    bool owns_super_weapon_killer(int32_t player) const;  // any live Is_Super_Weapon_Killer object
    // TACTICAL_GAPS 4.8 battle-end step 4: the weapon is alive, not the winner's, and the winner has no killer -> the
    // winner is the side that retreats (R := winner).
    bool super_weapon_forces_retreat(PlanetIndex planet, int32_t winner) const;
    // Planet_Destruction_Ability (0x707670): claim 7 (countdown 30) when super_weapon_leader_hit(), then
    // planet_destroy_core() - the Death Star's own fleet, the starbase and the owner stay (TSW_PLANET_DESTROY §5).
    // False when nothing was destroyed.
    // STY1 t01 (legacy docs/re/STY1_OBJECT_SETTERS_RE_ANSWERS.md §3): `check_contested_space` is the shooter's obj +0x3a2 & 0x40 (Lua
    // Set_Check_Contested_Space; set by default): while set, the shot is refused (false, nothing destroyed) when any live,
    // non-hidden fleet in the planet's orbit is neither the attacker's nor an ally's. The Death Star ability asks
    // checks_contested_space(shooter) itself and passes false (#65 t05).
    bool super_weapon_destroy_planet(PlanetIndex planet, int32_t attacker, bool check_contested_space = true);
    bool contested_space(PlanetIndex planet, int32_t attacker) const;
    std::span<const VictoryClaim> victory_claims() const { return victory_.claims; }
    void claim_victory(int32_t player, uint8_t type, int32_t countdown);
    // the galactic plot sets' ENABLE_VICTORY / VICTORY rewards on the galactic monitor (BT §3.1a item 3, the
    // same monitor code as the battle's: hold +0x5c). ENABLE_VICTORY atoi(P1) == 0 -> raise (max(0, h + 1));
    // != 0 -> release one level, only while held. While held, check_victory (victory.hpp) reports no winner (0x342d80:
    // the result needs hold <= 0). VICTORY (0x462b70) releases every level and claims type 0x10 (kVictoryStoryClaim,
    // SUB_TACTICAL_STORY_MODE_TRIGGERED_VICTORY) for `player`, countdown 7 s (1 s when short_silent), granted whatever
    // the side's conditions (the reward adds its own record). Tests made while held are deferred
    // (victory_test) and replayed when the hold reaches 0. Saved; hashed in the "OIG1" tail once non-zero.
    static constexpr uint8_t kVictoryStoryClaim = 0x10;
    void victory_hold_raise();
    // Release one level; when the hold reaches 0 the deferred tests are replayed in order (0x3440a0 replay 1) and the
    // first declaration stops the replay. [port] the queue is emptied by the replay.
    void victory_hold_release();
    bool story_victory(int32_t player, bool short_silent);  // false: invalid player (nothing changes)
    int32_t victory_hold() const { return victory_.hold; }
    // STY1 lane B: the story's campaign rules (StoryGates). Owned and saved by the story session, which hands every change
    // to the sim; not part of the sim's own save or hash. Default-constructed = nothing refused.
    void set_story_gates(const StoryGates& gates) {
        story_.gates = gates;
        ++reveal_.meta_gen;
    }
    const StoryGates& story_gates() const { return story_.gates; }
    // mcx4 t07 (legacy docs/re/MCX4_RE_ANSWERS_GALACTIC.md Q7.4 / Q7.6): the campaign's auto-resolve rules, read by the conflict
    // manager. campaign_autoresolve_disabled() = the campaign's Is_Autoresolve_Allowed false, the start value of the story
    // manager's global lock +0x41 (a running story session takes it over: sim::StorySession). autoresolve_excluded():
    // the story-manager test 0x4471b0 - only in an Is_Story_Campaign campaign, the (planet type, land / space) pair is in
    // the Autoresolve_Exclusion_Locations list. autoresolve_exclusion_won(): 0x448cb0, the local player won a fought
    // battle there (land 0x32f4d0 / space 0x32f570): the first matching pair leaves the list. Saved (v10); not hashed (like
    // the story lock).
    bool campaign_autoresolve_disabled() const { return story_.autoresolve_disabled; }
    bool story_campaign() const { return story_.story_campaign; }
    bool autoresolve_excluded(PlanetIndex planet, bool land) const;
    // mcx4 t05 (legacy docs/re/MCX4_RE_ANSWERS_GALACTIC.md Q5.1, 0x4313e0 for MoveThroughObjects 0x3c4460): the route toll of
    // moving `fleet` along `path` (source first) for a mover whose faction has Benefits_From_Corruption; 0 otherwise.
    // Every intermediate planet (path[1] .. path[n-2]) whose orbit controller (0x3f9270) is not the mover adds, per unit
    // of the fleet, the unit type's Cheap_Bribe_Cost when the planet owner's faction is Easily_Bribed, else its
    // Expensive_Bribe_Cost, as an int sum; an AI mover's planet sum is (int)((float)sum x Bribe_Cost_Multiplier).
    // `payees` gets (planet owner, amount) per planet in path order; the result is the total.
    int32_t route_toll(int32_t player, uint32_t fleet, std::span<const PlanetIndex> path,
                       std::vector<std::pair<int32_t, int32_t>>* payees = nullptr) const;
    // mcx4 t07 (legacy docs/re/MCX4_RE_ANSWERS_GALACTIC.md Q7.2): the corruption factor a campaign battle at `planet` applies to
    // `player`'s tactical prices and times (faction getters 0x33e440 / 0x33e470 / 0x33e4a0, 1.0 past the list's end):
    //   pad price 0x3744e0: Corruption_Tactical_Build_Pad_Price_Multipliers entry 1 when the planet is corrupted, else 1.0
    //                       (entry 0 is never read);
    //   production price 0x496d80 / time 0x496f00: the Production_Price / _Time list at index (planet corrupted ? 1 : 0).
    // 1.0 for an invalid planet or a player without a faction. The callers apply it only in a campaign battle (a galactic
    // parent mode); the price factor only while a tactical price modifier is active for the type (0x496d80).
    enum class TacticalCorruption : uint8_t { PadPrice, ProductionPrice, ProductionTime };
    float tactical_corruption_multiplier(PlanetIndex planet, int32_t player, TacticalCorruption kind) const;
    // 0x3f9270 as Q5.1 reads it: the starbase owner while the starbase level is > 0, else the owner of the first fleet in
    // orbit that is not hidden (0x3a9760), else of the first hidden one, else kNoPlayer.
    int32_t orbit_controller(PlanetIndex planet) const;
    void autoresolve_exclusion_won(PlanetIndex planet, bool land);
    const std::vector<std::pair<uint32_t, bool>>& autoresolve_exclusions() const { return story_.autoresolve_exclusions; }
    // the planet's max starbase level 0x372780 (planet block +0x238): STATISTIC_CHANGE MAX_STARBASE_LEVEL's value when
    // written, else the map's Max_Space_Base (absent -> 5 [port], as the AI readers had it).
    int32_t max_starbase_level(PlanetIndex planet) const;
    // mcx6 STATISTIC_CHANGE CREDIT_VALUE (§1.17): the planet's runtime income base (+0x228), not clamped.
    void story_set_base_value(PlanetIndex planet, int32_t value);
    // mcx6 SWITCH_SIDES (STORY_REWARDS_GALACTIC §1.10, 0x297e80): steps the local player to the next player whose faction is
    // Is_Debug_Switchable_To (wrapping); `faction` given: steps until that faction's player or full circle (the original
    // local faction). After each step whose new local player has no AI (PlayerState::ai false), that player becomes the
    // only human. Returns the new local player (kNoPlayer: no local player, nothing changed). [port] a step that finds no
    // switchable player stops after one full circle instead of looping forever.
    int32_t story_switch_sides(std::string_view faction);
