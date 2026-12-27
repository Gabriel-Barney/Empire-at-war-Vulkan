// TacticalBattle member declarations. Included inside the class in tactical_battle.hpp.
    // S10 land outcome: the start markers for the AI's IsFriendly / IsEnemyStartLocation (AI_TACTICAL_PERCEPTION §3):
    // (true = Defending Forces Position, false = Attacker Entry Position, position), map order.
public:  // #817 BattleAi host interface
    std::vector<std::pair<bool, Vec3>> bt_start_markers() const;
    // #1239: the map's secondary structure, retail DAT_140b30570 (map load 0x2b0a20 [H]): the type of the last
    // Map_Load_Spawn_Table pick (FoC: the Random_Secondary_Structure_* markers, or Bonus_Spawn_Point); kNone = none.
    objects::TypeIndex map_secondary_type() const { return bt_.secondary_type; }
    // #414: consumes UnitAI data-pack stamps drawn at vf7 Attach during bt_map_load so BattleAi::fill reuses them
    // without drawing a second time.
    using MapUnitAiStamps = BattleMapState::MapUnitAiStamps;
    std::optional<MapUnitAiStamps> take_unit_ai_stamps(objects::ObjectId id);
private:
    bool campaign_space() const { return space_ && !cfg_.skirmish && !cfg_.map_battle; }
    // Campaign fleets use the entry marker's +X arrow (0x2a1eb0, 0x42c1c0).
    // MapMarker::facing follows the placed model's -Y nose.
    Vec3 entry_facing(Vec3 facing) const {
        return campaign_space() ? Vec3{-facing.y, facing.x, 0.0f} : facing;
    }
    void bt_map_prepass();                                  // setup: base-level filter + discard rule, map types -> tables
    void bt_map_load(TacticalMode& mode, SimRng& rng);      // setup: spawn the kept placements (spawn-table draws)
    void bt_spawn_team_swaps(TacticalMode& mode, SimRng& rng);  // #414: skirmish team-marker pads after pick_environment / mv_adopt (vf9, no TTM stamps)
    void bt_spawn_map_placements(TacticalMode& mode, SimRng& rng, bool team_swaps);
    // #109: the animation models the map load's start-frame draws read (the service, the clone source, else the battle's
    // own, made here) and the types they are drawn for (the placements' and their spawn tables' picks); null without files.
    SimAnimation* bt_map_models();
    std::vector<objects::TypeIndex> bt_map_model_types() const;
    void bt_place_forces(TacticalMode& mode, SimRng& rng, const ParallelFor& pf);  // setup: §3.2 steps 1-7 + the start-force deploys
    bool bt_owner_valid(int32_t owner) const;
    bool bt_owner_neutral(int32_t owner) const;  // owner's faction Is_Neutral
    // S7 t30 (TACTICAL_COMBAT §2.10): the start value of the relation table entry (row p, column q): 0 friendly, 1 enemy,
    // 2 neutral. Skirmish (cfg_.skirmish) or campaign rules.
    uint8_t bt_start_relation(int32_t p, int32_t q) const;
public:  // #817 BattleAi host interface
    int32_t bt_relation(int32_t p, int32_t q) const;  // the table's entry now (CombatSystem::relation holds it)
    // #1841: Lua Make_Ally / Make_Enemy during the battle (0x288800 [H] writes one entry, player p's own row).
    // [port] A ship drops a target that is no longer an enemy. Retail's target test 0x567c50 and Fire_At 0x3825b0 do not
    // read the table: there the ship keeps shooting at the target it has, and the shots only hit enemies.
    void set_relation(int32_t p, int32_t q, galactic::Relation r);
    bool bt_allied(int32_t p, int32_t q) const { return bt_relation(p, q) == 0; }  // 0x39a230 / 0x39a2c0 (AI_TACTICAL §7.5.1)
private:
    // q6 t19 rule 0x42e400 per object (alive + Influences_Capture_Point tested by the caller): no BASE_SHIELD, no
    // DUMMY_GROUND_STRUCTURE, owner not allied with `pad_owner`.
public:  // #817 BattleAi host interface
    bool pad_rule_blocker(const objects::ObjectStore& st, objects::ObjectHandle h, int32_t pad_owner) const;
private:
    int32_t bt_map_owner(uint32_t raw) const;    // .ted owner (faction index) -> player [probe 2026-10-29]; -1 = unknown
    void s4_capture_grant(TacticalMode& mode, objects::ObjectId point, int32_t owner);  // landing point -> attacker
    void bt_kill_silently(TacticalMode& mode, objects::ObjectHandle h);  // 0x391310 flag 1 (no death events)
    void s4_capture_reset(TacticalMode& mode, objects::ObjectId pad);   // §6.5: the pad's capture point -> neutral
    Vec3 bt_pad_attach_point(const TacticalMode& mode, objects::ObjectHandle pad) const;  // §6.5 UC attachment bone
    void track_upgrade(bool add, objects::ObjectHandle h, const objects::ObjectStore& store);
    void bt_pad_restore(TacticalMode& mode);          // setup: persistent pad children back on their pads
    // #334 t03: the map load's pads with a pre-placed type (pad data 0x476/1 mini 2), {pad, type}, ascending pad; consumed
    // by bt_pad_restore (the campaign pre-build) and cleared there
    using PreplacedPad = BattleMapState::PreplacedPad;
    // a pad's pre-build (0x42df80's create, shared by the campaign and the skirmish base): `type` (an under-construction
    // type -> its Tactical_Buildable_Constructed) for `owner` at the pad's build point with the pad's facing; the pad's
    // child. kNone when it is not created.
    objects::TypeIndex bt_pad_prebuild(TacticalMode& mode, objects::ObjectHandle pad, objects::TypeIndex type, int32_t owner);
    // the pad's map-saved pre-placed (under-construction) type in the port's stand-in reading (an owned slot pad
    // whose type respects the pre-build option, empty, with an under-construction type in its owner's faction row), else
    // kNone. Shared by the pre-build and the Pad_Sell a non-pre-built start plays.
    objects::TypeIndex bt_skirmish_preplaced(const objects::ObjectStore& st, objects::ObjectHandle pad) const;
    void bt_skirmish_pad_sell(const objects::ObjectStore& st);  // Pad_Sell at a start without pre-build
    void bt_skirmish_base(TacticalMode& mode);        // t50 / skai t08 setup: the land skirmish's pre-built base (every slot pad
                                                      // whose type respects the pre-build option)
    // t50 setup: skirmish start positions from the slot's map markers (on land the last matching marker); s78n t20:
    // returns bit `side` set for each side whose spawn-point marker was found (that side's anchor and facing then come from
    // the marker only).
    uint8_t bt_skirmish_anchors();
