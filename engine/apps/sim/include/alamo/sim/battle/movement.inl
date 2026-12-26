// TacticalBattle member declarations. Included inside the class in tactical_battle.hpp.
    // cu8j t02 (MOVEMENT §4.7.1): the adopt 0x39bcb0 of object h - the predicate (not a TEAM member; the mode's locomotor
    // kind, a TEAM_LOCOMOTOR container only when a member's locomotor admits; [port] builders and hyperspacing objects are
    // not tested), then for a movement unit MovementSystem::adopt (no draw while it has a coordinator; `leave` first leaves
    // every coordinator: stop_and_hold), for any other object one FormationClass ctor draw. True = one draw.
    // A lone fighter or a squadron container also gets its holding formation (fighter_hold, #1823).
    bool mv_adopt(const TacticalMode& mode, objects::ObjectHandle h, SimRng& rng, bool leave = false);
    int8_t mv_adopt_kind(uint32_t type);  // per type and mode: 1 land, 2 space, 0 not admitted, -1 TEAM_LOCOMOTOR (cached)
    // cu8l t02 (CU8K_T02_T06_RE §3 rule 6): the first movement lock's split / adopt of a unit or TEAM container (no
    // draw for a squad member, or an object in a coordinator without a formation). True = one draw.
    bool mv_first_lock(const TacticalMode& mode, objects::ObjectId id, SimRng& rng);
    std::string_view mv_locomotor_token(uint32_t type) const;  // the mode's active *_LOCOMOTOR behaviour token (empty: none)
    bool mv_self_registers(uint32_t type) const;  // LandTeamContainer (land) / SimpleSpace (space) locomotor
    // cu8l t01 (CU8K_T02_T06_RE §1.2, §4 rules 1 / 4): a new land team container teams_.containers[ci] (object type `object_type`)
    // whose LandTeamContainer locomotor registers it at creation - its own coordinator, no draw now, one composition at the
    // next step 10 (coordinator creation order). The container walks itself (mv_squad_add); else its `members` stand in.
    // Nothing for space, without movement or another locomotor. Starting companies and indigenous packs (#114).
    void mv_register_land_team(TacticalMode& mode, size_t ci, uint32_t object_type, std::span<const objects::ObjectId> members);
    // s78n t03 (TACTICAL_COMBAT §5.4.4 item 2, MOVEMENT §3.7): makes land squad container teams_.containers[ci] (object type
    // `object_type`, a LAND_TEAM_CONTAINER locomotor) a movement unit walking its own path, its members steering to their
    // slots (MovementSystem::set_land_team). False (nothing changed): a member is not a Default-locomotor walker without
    // Uses_Multiple_Locomotors [port: such squads keep bt_team_positions' re-centring].
    bool mv_squad_add(TacticalMode& mode, size_t ci, uint32_t object_type);
    // s78n t09 (TACTICAL_COMBAT §5.4.6 items 1, 2, 4): 0x371be0 - a type's half-extents (Custom_Hard_X/YExtent x
    // Scale_Factor when both > 0, else per axis the mode model's collision-bound half x / y x Scale_Factor, no model 0);
    // 0x396850 for a unit (0x371d20, the deployed pair, for a deploying / deployed Deploys walker).
    void type_half_extents(uint32_t type, float& hx, float& hy) const;
    void unit_half_extents(const Unit& u, float& hx, float& hy) const;
    // s78n t20 (MOVEMENT §5.3.1 item 5, §5.4.3, §5.4.4): the type's half extents 0x371be0 of a land mover, for its
    // movement unit (mv::UnitDesc::type_hx / type_hy: the early-arrival box and the StoppedVsStopped cost radius).
    void mv_type_extents(tactical::movement::UnitDesc& d, uint32_t type) const;
    // s78n t10 (§5.4.6 item 2, 0x371d20 as 0x396850 selects it): replaces (hx, hy) by the deployed pair when object `id`
    // of type `type` is a movement-backed Deploys walker in Walk state 0x18 / 0x19 with Custom_Hard_XExtent_Deployed > 0.
    // Const reads only (the fog footprint calls it from the parallel filter).
    void deployed_half_extents(uint32_t type, objects::ObjectId id, float& hx, float& hy) const;
    // s78n t09 (§5.4.4 item 1, 0x404450): a movement-backed land squad container's joint box input - its live members'
    // slots (team index order) with their half-extents, the container type's MaxJiggleDistance and the container's
    // facing. False: not such a container.
    bool squad_joint_slots(const objects::ObjectStore& st, objects::ObjectId container,
                           std::vector<tactical::abilities::SquadSlot>& slots, float& jiggle, Vec3& facing) const;
    void combat_team_positions(const objects::ObjectStore& store);  // CombatSystem::set_team_position per team
    void s4_rejoin_squad(TacticalMode& mode, const Unit& u, Vec3 at);  // s78n review: a member out of a garrison
    // s78n t14 (FIGHTER_FLYING §7.2 / §7.4): a squad member's layout shape (MovementSystem::set_team_member_shape); the
    // garrisoned squad container (the last member in takes it in; a squad leaves as one, see s4_squad_leave).
    void mv_team_shape(const Unit& u);
    struct SquadExit {
        objects::ObjectId container = objects::kNoObjectId;
        objects::ObjectId holder = objects::kNoObjectId;  // the host it leaves (the garrison-host gate)
        Vec3 at{};          // E: where the container was put (the host centre)
        Vec3 to{};          // X: the walk-out point (Exited)
        bool walk = false;  // Exited (walk out to X) / Ejected (everything at the host position)
    };
    void s4_squad_enter(TacticalMode& mode, const Unit& u, Vec3 host);
    // s78n t18 (FIGHTER_FLYING §7.4): the movement-backed land squad container a unit garrisons with (kNoObjectId: it
    // garrisons on its own), GarrisonSystem's group of a unit (the container type's Garrison_Value, default 1, and
    // Garrison_Category), the squad's live members of an order, and the range tests' radius 0x443ce0 of an approaching
    // key (s78n t20 batch 2: the 3-D length of the half-extent vector of its world box - a squad container's the members'
    // live union box 0x405320, a unit's its own TacticalMode::bounds_of box).
    objects::ObjectId s4_squad_of(objects::ObjectId unit) const;
    bool s4_group(objects::ObjectId unit, tactical::garrison::GarrisonGroup& g) const;
    float s4_reach_radius(TacticalMode& mode, objects::ObjectId key) const;
    // s78n t20 batch 2: a holder's entry bones (BattleCatalog::entry_bones) into its descriptor
    void s4_holder_bones(uint32_t type, tactical::garrison::HolderDesc& hd) const;
    // s78n t20 batch 2 (MOVEMENT §5.3 "Hover in full", death 0x391310): a GARRISON_HOVER host dying while not grounded
    // kills its occupants - called by the death paths before the host's mover is removed (the hover state goes with it).
    void s4_hover_death(objects::ObjectId id, Vec3 at, Vec3 facing);
    // s78n t20 batch 2 (0x3982b0): the 3-D length of the object's model-box half-extent vector (TacticalMode::bounds_of)
    float s4_extent_len(TacticalMode& mode, objects::ObjectHandle h) const;
    Vec3 s4_squad_leave(TacticalMode& mode, const tactical::garrison::GarrisonEvent& e, std::vector<SquadExit>& outs,
                        std::vector<tactical::garrison::GarrisonEvent>& events);
