// TacticalBattle member declarations. Included inside the class in tactical_battle.hpp.
    // --- Int-final: build pads (L1_S4_REMAINING §3.6; tactical_battle_pads.cpp) ---
    // Pads = live objects of the battle mode with TACTICAL_BUILD_OBJECTS (map placements arrive through the S4 capture
    // placements); their state is created on first use. pad_build = Lua Build (§2.2) / start build 0x42dbd0 without
    // charge or SFX: 1 started, 0 refused by the rules (check_rules: the type in the pad owner's faction row of
    // Tactical_Buildable_Objects_Campaign [S10 battles are campaign battles] and rule 0x42e400: no live non-allied
    // Influences_Capture_Point object within the pad type's Capture_Point_Radius, 3-D; no Neutral exemption, objects
    // with BASE_SHIELD / DUMMY_GROUND_STRUCTURE ignored), -1 start failed (pad not empty, cooldown running, type missing,
    // `builder` not allied with the pad owner - relation 0, so a skirmish Neutral pad never). The under-construction (UC)
    // object of `type` is spawned at the pad (position, facing; owner = `builder`, default the pad owner as Lua pad.Build;
    // the pad owner is unchanged, AI_TACTICAL §7.5.1). Each tick (after the S4 step): a UC reaching its end frame (Tactical_Build_Time_Seconds
    // of the UC type x 30 [port: per-mode player multiplier 1]) is replaced by its Tactical_Buildable_Constructed type at
    // the UC position (+0.1 z, same facing, builder's ownership); a UC / built object that died clears the pad (lock
    // cleared with the built object; Destroy_When_Child_Dies kills the pad; else Minimum_Time_Before_Pad_Can_Build_Again
    // cooldown). Battle host pass: UC / built objects are battle combat units with the UC health ramp (block below).
    // REMAINING_GAPS §6.5: the UC (and the finished object, +0.1 z) stands at the pad type's
    // Tactical_Build_Attachment_Bone_Name bone of the pad model (bind pose, Scale_Factor, pad yaw), else at the pad;
    // on completion every object of exactly the built (else UC) type's Previous_Upgrade_Level_Type owned by a player
    // allied with the pad owner is killed silently; when the child goes away a CAPTURE_POINT pad goes back to the
    // neutral player (owner + capture record). Galactic persistence: see set_pad_persistence. CRC: hash_abilities once a
    // pad was used.
    int32_t pad_build(TacticalMode& mode, objects::ObjectId pad, objects::TypeIndex type, bool check_rules, int32_t builder = -1);
    objects::ObjectId pad_contents(objects::ObjectId pad) const;  // built, else UC, else kNoObjectId
    // s78n t05 (HERO_CLASH §7.1 / §7.2, 0x395c10 step 6): the pad's UC or built slot is set AND that object is alive (a
    // combat unit: not dead in CombatSystem; else a battle unit: alive and not retreated; [port] else set counts).
    // Retail clears the slot in the frame its content dies; pads_tick clears it on the next poll, so the liveness test
    // stands for that. Read by the Bribe accept and the convert victim test through their host hooks.
    bool pad_occupied(objects::ObjectId pad) const;
    bool pad_locked(objects::ObjectId pad) const;
    void pad_lock(objects::ObjectId pad, bool lock);
    // --- end Int-final ---
    // --- battle host (BT pass): pad objects are battle combat units; player / AI TacticalBuild, TacticalSell ---
    // The UC object and the constructed object join the battle as combat units of the builder (targetable, they fight
    // with their own hard points / weapons, they die like any unit; side = the builder's side; they never reach the
    // galaxy: no galactic counterpart, pop 0). Their types are added to the battle tables at setup (every UC type in
    // the Tactical_Buildable_Objects_Campaign lists of the map's pads and its Tactical_Buildable_Constructed type).
    // UC health ramp (TacticalUnderConstructionBehavior vf9 / vf6): health starts at max / build frames [inferred:
    // one service's worth] and grows by max / build frames per frame; the constructed object carries the UC's health
    // fraction. tactical_build = TacticalBuildEvent 0x42edf0 (command 33) for `player`: refusals in order (UC present,
    // built present -> NotAllowed; pad fogged for the player or not allied-owned -> NotAllowed; cooldown -> NotAllowed;
    // type without TACTICAL_UNDER_CONSTRUCTION -> InvalidUnit). A human: cost = build_cost(type, player) > credits ->
    // CannotAfford, else charged (credit hooks, execute 0x5d78a0 charge 1) and started. `ai` (an AI player, every mode):
    // never charged (0x42edf0 -> 0x42dbd0 charge 0: the plan paid its net cost into an escrow at accept, tactical_ai.hpp).
    // The AI agent's TacticalBuild hook is ai_tactical_build = the TF Build / Build_All tail: tactical_build(..., ai = true),
    // then, b0147 (legacy docs/re/BKG1_RE_ANSWERS.md §6 "b0138" step 5), when no UC object exists afterwards (any refusal or
    // a failed start) the base price build_cost(type) (0x3743f0, no planet factor) is credited back to the player.
    // tactical_sell = TacticalSellBehavior 0x5248b0 (command 34): the built object of a pad owned by `player`; silently
    // refused (NotAllowed) while the pad is locked; refund = int(cost of the UC entry whose constructed type matches x
    // Tactical_Sell_Percentage), the pad is released without cooldown and the object killed.
    commands::RejectReason tactical_build(TacticalMode& mode, uint8_t player, objects::ObjectId pad, objects::TypeIndex type, SimRng& rng,
                                          bool ai);
    commands::RejectReason ai_tactical_build(TacticalMode& mode, uint8_t player, objects::ObjectId pad, objects::TypeIndex type,
                                             SimRng& rng);
    commands::RejectReason tactical_sell(TacticalMode& mode, uint8_t player, objects::ObjectId object);
    // #477 (TACTICAL_COMMANDBAR_COMPONENTS.md "Tactical sell"): the refund tactical_sell would credit `player` for `object`
    // (the same pad lookup and amount), or nullopt unless it is a live object owned by `player` with the TACTICAL_SELL
    // behaviour (hover action 10's +0x35d test) that is the built object of a pad (the only objects tactical_sell takes).
    // A locked pad still answers (retail's hover and button do not test the lock; the command is then refused). Const: the
    // HUD's sell cursor and button read it.
    std::optional<int32_t> sell_refund(const objects::ObjectStore& st, uint8_t player, objects::ObjectId object) const;
    // Pad price 0x3744e0 (campaign): Tactical_Build_Cost_Campaign, else Tactical_Build_Cost_Multiplayer when < 1 (int fields), then
    // for `player` (>= 0) at a corrupted battle planet (int)((float)cost x the faction's
    // Corruption_Tactical_Build_Pad_Price_Multipliers entry 1) (MCX4_RE_ANSWERS_GALACTIC Q7.2). Skirmish: no factor.
    float build_cost(objects::TypeIndex uc_type, int32_t player = -1) const;
    // #660 (0x496d80 -> 0x3743f0 [H]): a type's tactical price without the planet factor: Tactical_Build_Cost_Multiplayer in
    // a skirmish, else Tactical_Build_Cost_Campaign, Tactical_Build_Cost_Multiplayer when that is below 1 (int fields, >= 0).
    int32_t tactical_price(objects::TypeIndex type) const;
    // b0147: that factor alone (1 in skirmish, for player < 0 and on an uncorrupted planet): the tactical AI's
    // PerceptionPlayerInfo::pad_price_factor, so its Score / Commit price equals build_cost(type, player).
    float pad_price_factor(int32_t player) const;
    // t50: the land skirmish rules. A land skirmish (BattleConfig::skirmish, land map) prices pads from
    // Tactical_Build_Cost_Multiplayer and lists their buildable types from Tactical_Buildable_Objects_Multiplayer
    // (L1_S4_REMAINING §3.6: "skirmish ... Multiplayer", else Campaign), and gets the skirmish base (bt_skirmish_base).
    bool skirmish_land() const { return cfg_.skirmish && !space_; }
    // skai: a skirmish map battle with the skirmish setup (BattleConfig::skirmish_map), land or space.
    bool skirmish_map() const { return cfg_.skirmish && cfg_.map_battle && cfg_.skirmish_map; }
    bool space_demo() const { return space_ && cfg_.map_battle && !cfg_.skirmish_map && cfg_.menu_demo; }
    // the type of `player`'s first victory-monitor record (0x12..0x16, campaign 0xb..; 0 = none). Tests / diagnostics.
    uint8_t victory_record_type(int32_t player) const;
    // skai t17 (L1_S4_REMAINING §3.6, SKIRMISH_SETUP 0x372c10: "skirmish (0x28afb0)"): every skirmish, land or space, lists
    // pad builds from _Multiplayer (a space skirmish read _Campaign, which the Mineral_Extractor_Pad does not have), any
    // other battle from _Campaign. #660: the production list is picked the same way (0x497140 reads type +0x9b8 =
    // _Campaign, +0x9d0 = _Multiplayer only in a skirmish, 0x28afb0 [H]).
    const objects::ListTag& buildable_list_tag() const {
        return cfg_.skirmish ? objects::tags::Tactical_Buildable_Objects_Multiplayer : objects::tags::Tactical_Buildable_Objects_Campaign;
    }
    // t50: the skirmish slot -> player map [M: slot N = the N-th battle participant by ascending player id]; -1 = none.
    // BattleConfig::skirmish_slots when set.
    int32_t skirmish_slot_player(int32_t slot) const;
    // the number of skirmish slots (BattleConfig::skirmish_slots, else the two-slot rule's), the slot of `player`
    // (-1 none) and its team (-1 none: no slot or no team).
    int32_t skirmish_slot_count() const;
    int32_t skirmish_slot_of(int32_t player) const;
    int32_t skirmish_team(int32_t player) const;
    // the slot list's team game (BattleConfig::skirmish_team_game with slots): team relations and TEAM_tt markers.
    bool skirmish_team_game() const { return cfg_.skirmish_team_game && !cfg_.skirmish_slots.empty(); }
    // the battle's sides. Side 0 is the defender, 1 the attacker; a skirmish map battle's slot k >= 2 is side k
    // (start anchor, facing records, formation slots). kMaxSides bounds the slots.
    // limit: retail MCX5_RE_ANSWERS Q4.1 (staging seats at most 8 slots, 0x1013f0 [M]; battle players are dynamic)
    static constexpr uint8_t kMaxSides = BattleDeployment::kMaxSides;  // BattleStats' per-side arrays are sized 8 (static_assert in tactical_battle.cpp)
    uint8_t side_count() const;
    // t50: Land_Skirmish_Unit_Cap_By_Player_Count of the player's faction at the battle's player count [M: linear
    // interpolation between the curve's keys, clamped to its ends]; -1 = no curve.
    float skirmish_land_unit_cap(int32_t player) const;
    // Galactic persistence (AI_GALACTIC_TOKENS §9.4, REMAINING_GAPS §6.5: gate 0x42f160, add 0x4b6c70, remove 0x4bb3a0,
    // lookup 0x4b7c00, recreate 0x42d8b0): `records` = the battle planet's GalacticSim::built_objects list, set by the host
    // before setup (null = off: no planet). Not in a skirmish (cfg.skirmish) at all.
    //   gate (add / remove)  campaign battle with a planet list, not the sandbox story battle (BattleRequest::sandbox, the
    //                        original's conflict state 9), the pad type's Tactically_Built_Child_Object_Persists (default yes).
    //   add                  at construction completion: {finished type, the finished object's position (build point +
    //                        0.1 z), the pad's base level (map mini 0x0B; refused outside 0..5), the pad's owner};
    //                        refused when a record has the same x and y (exact; z not compared).
    //   remove               the pad's finished child dies or is sold: the record at its x and y with the same type.
    //   recreate (`restore`) at setup, also in a sandbox battle, not while a save is loaded (restore = false: the saved
    //                        battle keeps its saved objects): each pad's own x and y, last match wins; the finished type
    //                        for the record's owner at the pad's build point with the pad's facing, full health, in the
    //                        pad's child slot (so a pre-placed type is not spawned). No match / unknown type / owner -1:
    //                        nothing, the record stays. [port] an owner that is not a battle player: nothing either.
    // galab t03 (GALAB_ABILITIES_RE §4.3, 0x2afc10): the planet-bonus upgrade objects of the battle players, {player, type}
    // in spawn order (attacker's list, then defender's: GalacticSim::player_upgrades of the battle mode, filtered by the
    // player's faction affiliation). Set before setup(); setup() adds the types to the tables and, after the start forces,
    // creates each one for its player (a DUMMY_UPGRADE object whose automatic abilities - the Combat_Bonus auras - apply
    // to the player's units), unless the player already owns that type or a later level of it. A battle rebuilt by a
    // save load passes none (the save holds the objects).
    void set_galactic_upgrades(std::vector<std::pair<int32_t, uint32_t>> upgrades, bool spawn = true) {
        production_state_.set_galactic_upgrades(std::move(upgrades), spawn);
    }
    // #459 (docs/re/HOLOCRON_SUMMARY_SORT.md "Key 8 and the Upgrades icons" [H]): the battle planet's persistent upgrade
    // objects. In a campaign battle (not a skirmish, not the sandbox) a finished DUMMY_UPGRADE calls `track(true, owner,
    // type)` (0x498170 -> 0x4b7090), and an upgrade object removed silently - with its dead container (0x379df0), or out of
    // its station by a station upgrade (the kill-list path of 0x498170 [M]) - calls `track(false, owner, type)` (0x4bb690).
    // The remove is by owner and type, so the planet-bonus upgrades (ga_spawn_upgrades), which share the list but are never
    // added, also clear a matching record, as retail's same-owner-and-type remove would [M].
    // CampaignBattles installs GalacticSim::add_upgrade_object / remove_upgrade_object for the battle planet. Since #660 a
    // human's campaign-battle production reaches the add (#661 tests it).
    void set_upgrade_tracking(std::function<void(bool add, int32_t owner, uint32_t type)> track) { callbacks_.upgrade_track = std::move(track); }
    // #68 (0x2a1eb0 [H]): the per-planet tactical upgrade objects (corruption), {player, type} in spawn order, already
    // filtered (affiliated DUMMY_UPGRADE types: GalacticSim::planet_upgrades). Set before setup(); created after the
    // set_galactic_upgrades ones, each at the origin for its player, with no level or ownership test. The spawn flag of
    // set_galactic_upgrades applies (a battle rebuilt by a save load adds the types and spawns nothing).
    void set_corruption_upgrades(std::vector<std::pair<int32_t, uint32_t>> upgrades) { production_state_.corruption_upgrades = std::move(upgrades); }
    // #542 (0x2a1eb0 [H] walks every galactic player): the per-planet corruption upgrades, {player, type}, of the galactic
    // players who are not fighting (the same filter as set_corruption_upgrades). Retail creates their objects too; [port]
    // the battle has no place for a third player's objects, so none is created: their Bounty_On_Faction abilities count in
    // the kill bounty (pay_kill_bounty) as those objects' would. Set before setup(), on a new battle and on a rebuild.
    void set_absent_upgrades(std::vector<std::pair<int32_t, uint32_t>> upgrades) { economy_.absent_upgrades = std::move(upgrades); }
    using PadRecord = BattlePads::PadRecord;
    void set_pad_persistence(std::vector<PadRecord>* records, bool restore = true) {
        pads_.bind_records(records, restore);
    }
    // #916: the persisted record types setup() added to the tables (bt_add_pad_types, in the records' order, each once).
    // A new battle takes them from the planet's records at its start. A battle rebuilt by a save load must add the saved
    // battle's list instead (the records may have changed during that battle: a build or a sale), so the host sets it
    // before setup (CampaignBattles keeps it in the battles chunk).
    const std::vector<uint32_t>& pad_start_types() const { return pads_.start_types; }
    void set_pad_start_types(std::vector<uint32_t> types) { pads_.start_types = std::move(types); }
    // Credits of the galactic player (campaign battles spend the galactic account). Unset: every player has 0 credits
    // and refunds are dropped. CampaignBattles installs GalacticSim::credits / add_credits. `add` is Add_Credits 0x27f370
    // with the AI notify off; `add_notify` with it on (legacy docs/re/A2K_T10_CREDIT_NOTIFY_RE.md Q3: the cancel refund
    // 0x498820 and the AI plan's escrow charge 0x6c2d60 / refund 0x5f6a50). Unset, `add` serves both.
    void set_credit_hooks(std::function<float(int32_t)> get, std::function<void(int32_t, float)> add,
                          std::function<void(int32_t, float)> add_notify = {}) {
        callbacks_.set_credit_hooks(std::move(get), std::move(add), std::move(add_notify));
    }
    // skm1 t01 / t02 (SKIRMISH_SETUP §2 step 3): a skirmish map battle with BattleConfig::skirmish_options set sets every
    // galactic player's credits to the option credits through the credit hooks (tactical_battle_skirmish.cpp). The host calls
    // it once, before setup() of a new battle (never for a battle rebuilt by a load: the save holds the credits).
    void apply_skirmish_start_credits();
    // skm1 t04 (SKIRMISH_SETUP 0x496f00): the factor the tactical build queue applies to `player`'s Tactical_Build_Time_Seconds
    // (BattleAi sets each non-human AI player's Space_ / Land_Build_Time_Multiplier at its start; default 1.0; not saved: a
    // loaded battle's AI start sets it again, and BattleAi::read from the loaded difficulties, #911).
    void set_ai_build_time_multiplier(int32_t player, float m) {
        if (player < 0) return;
        if (production_state_.ai_build_time_mult.size() <= static_cast<size_t>(player)) production_state_.ai_build_time_mult.resize(static_cast<size_t>(player) + 1, 1.0f);
        production_state_.ai_build_time_mult[static_cast<size_t>(player)] = m;
    }
    // --- end battle host pads ---
