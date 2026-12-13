// TacticalBattle member declarations. Included inside the class in tactical_battle.hpp.
    // --- hangars / station upgrade / engine loops (legacy docs/re/STATION_HANGARS_SOUND.md; tactical_battle_hangar.cpp) ---
    bool engine_moving(float speed) const { return engine_loops_.moving(speed); }  // EngineLoops' moving test
    const tactical::hangar::HangarSystem* hangars() const { return hangars_.get(); }
    uint32_t hangar_launches() const { return hg_.launches; }
    // Station upgrades done so far (battle order): the host copies selection / control groups old -> new and plays the
    // announcement (owner = the upgrade object's owner: own / ally / enemy SFXEvent_Starbase_*_Upgraded).
    using StationUpgrade = BattleHangarState::StationUpgrade;
    std::span<const StationUpgrade> station_upgrades() const { return hg_.upgrades; }
    int32_t battle_tech_level(int32_t player) const { return hangar_rules().tech(player); }  // galactic tech + upgrade bonus
    // #822: the hangar and production rules (the build check and its parts, the builders, the queue rules, the tech level)
    // over this battle (battle_hangar_glue.hpp; the BattleAi and the tests read them here).
    BattleHangarGlue hangar_rules() const { return BattleHangarGlue(*hg_host_); }
    // Station contents (DUMMY_UPGRADE objects in their station) and the tactical production queues (contents.hpp).
    // Production {type_index, location = the builder, cancel, index} buys the buildable_list_tag() types of an own builder
    // (the player's faction row: _Multiplayer in a skirmish, _Campaign in any other battle, #660) - prerequisites
    // (Tactical_Build_Prerequisites: every listed type owned alive by the player [port]), Build_Limit_Current_For_All_
    // Allies (live objects of the player and allies + their queued orders), tactical_price() charged
    // through the credit hooks, Tactical_Build_Time_Seconds [port: no difficulty / modifier multipliers]. A cancel
    // (index = the order's position among the player's orders at that builder) and a builder's removal refund the
    // charge. Hashed in "battle.abilities" once anything was queued.
    const tactical::hangar::ContentsSystem* contents() const { return contents_.get(); }
    const tactical::hangar::TacticalProduction* production() const { return production_.get(); }
    // Every battle, land or space (#660; legacy docs/re/SKIRMISH_SETUP.md §3: one build manager per player; 0x35cb10 -> 0x4d9df0 -> 0x285760 gives each player a production manager in a tactical mode [H]; the check
    // 0x497140 and the service 0x498170 have no mode test [H]).
    // #662: the tactical AI's facts (builders, can-build, prices) too; its Produce_Force buys in a skirmish only
    // (AI_GALACTIC_3 §1.11 [H branch], tactical_ai.cpp).
    bool production_enabled() const { return production_ != nullptr; }
    // ref2 t02 (presentation_events.hpp): emission of the presentation events (records().drain_presentation). Off until a
    // host turns it on; not hashed, not saved, never read by the sim.
    void set_emit_presentation(bool on) { visuals_.emit_presentation = on; }
    // #823 (battle_records.hpp): the one outbound channel - every per-tick record the battle hands its host, and the
    // presentation events (drain_presentation, the only non-const use).
    const BattleRecords& records() const { return records_; }
    BattleRecords& records() { return records_; }
    // the record types, by their earlier names
    using StoryGeneric = BattleRecords::StoryGeneric;
    using LandingUnload = BattleRecords::LandingUnload;
    using ProductionDone = BattleRecords::ProductionDone;
    using StoryGarrisonEvent = BattleRecords::StoryGarrisonEvent;
    using StoryCaptureEvent = BattleRecords::StoryCaptureEvent;
    using PadEvent = BattleRecords::PadEvent;
    using AbilityToggleEvent = BattleRecords::AbilityToggleEvent;
    using StrikeEvent = BattleRecords::StrikeEvent;
    using BombardFlashEvent = BattleRecords::BombardFlashEvent;
    using BountyPaid = BattleRecords::BountyPaid;
    using SummonSpawn = BattleRecords::SummonSpawn;
    using GravityPowerEvent = BattleRecords::GravityPowerEvent;
    using HyperspaceSfx = BattleRecords::HyperspaceSfx;
    using RetreatCancel = BattleRecords::RetreatCancel;
    // Lua Set_Garrison_Spawn (obj +0x3CB) for a SPAWN_SQUADRON object: HangarSystem::set_spawn_enabled. Unknown ids are
    // ignored. Not called yet: the Lua object bridge has no hook for the setter (it only stores
    // ScriptObjectState::garrison_spawn).
    void set_garrison_spawn(objects::ObjectId id, bool on);
    // The tactical buy bar of `builder` for `player` (the HUD's Build_NN buttons): every type of the builder's faction
    // row in list order with its price, its open orders at this builder and why a Production would be refused now
    // (block: 0 buyable, 1 QueueFull (a human's queue holds Max_Build_Queue entries), 3 Funds, 4 Prerequisite,
    // 5 Limit = ui HudBuildOption::Block; [port] no population check, so 2 PopCap never occurs). Empty when the builder is
    // not an own production builder.
    using BuildOptionInfo = presentation::BuildOptionInfo;
    std::vector<BuildOptionInfo> station_build_options(const objects::ObjectStore& st, int32_t player, objects::ObjectId builder) const;
    // --- end hangars ---
