// TacticalBattle member declarations. Included inside the class in tactical_battle.hpp.
    // --- victory monitor (tactical_battle_victory.cpp) ---
    using VmRecord = BattleVictoryState::VmRecord;
    using VmTracked = BattleVictoryState::VmTracked;
    void vm_setup(TacticalMode& mode);  // end of setup(): records + the first scan
    void vm_scan(const TacticalMode& mode, std::vector<VmTracked>& out);
    void vm_add_record(uint8_t type, int32_t player, int32_t countdown, bool silent);
    bool vm_test(uint8_t type, int32_t player);       // 0x344710 with its gates
    bool vm_evaluate(uint8_t type, int32_t player);   // the condition alone
    bool vm_blocker(int32_t player, bool base_only);  // an active relevant object of an enemy of `player`
    bool vm_hq_blocker(int32_t player) const;         // 0x14, an enemy HQ_Win_Condition_Relevant structure
    void vm_object_lost(const VmTracked& t);          // 0x2c0340
    void vm_retreat_complete(int32_t retreated);      // 0x340750
    void vm_raise();                                  // 0x341fe0
    void vm_release(bool replay);                     // 0x3440a0
    void vm_sync_tsw();                               // TSW fire / state-13 holds -> raise / release
    bool vm_base_object(const objects::ObjectStore& st, objects::ObjectHandle h) const;
    // ccpgt t02 (SKIRMISH_SETUP §4.2): the domination rule.
    bool vm_cp_relevant(const objects::ObjectStore& st, objects::ObjectHandle h) const;  // CAPTURE_POINT + the type flag
    // Every relevant point except `skip` allied with `player`; `any` = at least one relevant point (skip excluded).
    bool vm_cp_all_allied(int32_t player, objects::ObjectId skip, bool& any) const;
    bool vm_player_playable(int32_t player) const;
    void vm_cp_capture(objects::ObjectId point, int32_t new_owner);  // 0x360d90, before the new owner is written
    void check_victory(TacticalMode& mode);
    // BT §3.1a item 1 (0x372230): Victory_Relevant, else Space_ / Land_Victory_Relevant of the type. Cached per type in
    // queries_.vr_cache (0 unknown, 1 no, 2 yes): a pure function of the type data and the mode, not saved.
    bool victory_relevant(uint32_t type);
    void finish(int32_t winner, uint8_t victory, int32_t retreated);
