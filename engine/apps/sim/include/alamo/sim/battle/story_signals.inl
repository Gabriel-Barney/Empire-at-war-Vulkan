// TacticalBattle member declarations. Included inside the class in tactical_battle.hpp.
    // --- STY1 t06 story rewards on the battle (tactical_battle_story_rewards.cpp, STORY_REWARDS_GALACTIC §4) ---
    // DISABLE_REINFORCEMENTS: a player whose switch is off cannot call reinforcements (order_reinforce / reinforce_block refuse
    // with NotAllowed; the stand-in auto deploy skips its reserves). The campaign host copies the story's switches each tick.
    void set_reinforcements_off(int32_t player, bool off);
    bool reinforcements_off(int32_t player) const;
    // ui2 t06 DISABLE_RETREAT: a player whose switch is off cannot retreat (retreat_prevented is true for it).
    void set_retreat_off(int32_t player, bool off);
    bool retreat_off(int32_t player) const;
    // CHANGE_OWNER / DESTROY_OBJECT on the battle's objects of `type`; return the objects changed / whether one was hit.
    uint32_t reward_change_owner(TacticalMode& mode, objects::TypeIndex type, int32_t owner, int32_t count);
    bool reward_destroy_object(TacticalMode& mode, objects::TypeIndex type);
    // BOMBARD_DELAY: seconds replacing the faction's Bombardment_Initial_Delay for strikes started from now on (<= 0 = none).
    void reward_bombard_delay(float seconds) { story_state_.bombard_delay_override = seconds; }
    // mcx6 (legacy docs/re/STORY_REWARDS_GALACTIC.md §1.11 - §1.13, §1.20; tactical_battle_story_rewards.cpp):
    // FORCE_RETREAT: a retreat already under way -> false, nothing; else the retreat request with the local-request flag 0:
    // refused for `local_player` (the reward never retreats the human), otherwise request_retreat(player). True = the
    // request was made (the reward logs "Force retreat of player %s" then, whatever the outcome; *accepted = its result).
    bool reward_force_retreat(int32_t player, int32_t local_player, bool* accepted = nullptr);
    // SET_HEALTH: instances of `type` in creation order, any owner; count 0 = all, n > 0 the first n. Each combat unit's
    // health := clamp(max health x percent / 100, 0, max) (max = CombatSystem::max_health: Tactical_Health with the mode,
    // difficulty and ability factors); an object without a combat entry gets its store health from Tactical_Health; a team
    // container is skipped (its members keep theirs [M]). No damage, no death path. Returns the objects set.
    uint32_t reward_set_health(TacticalMode& mode, objects::TypeIndex type, int32_t percent, int32_t count);
    // SET_SPAWN: re-balances the indigenous spawners whose type name upper-cased equals `key` exactly (retail matches the CRC
    // of Reward_Param1 as written with the CRC of the upper-cased type name) to `chance` (< 0: the type's
    // Spawn_Indigenous_Units_Chance), synced draws as at a spawner's first service. Returns the spawners of that type.
    uint32_t reward_set_spawn(const TacticalMode& mode, SimRng& rng, std::string_view key, float chance);
    // DISABLE_SPECIAL_STRUCTURE: the first live instance of `type`; 0 = none (the reward logs "Invalid structure"), 1 = no
    // BASE_SHIELD behaviour (silent), 2 = its story shield bit (obj +0x3a1 bit 0x04) := off; the base-shield service turns
    // the shield off while it is set (CombatSystem kUnitShieldStoryOff).
    int32_t reward_disable_special_structure(TacticalMode& mode, objects::TypeIndex type, bool off);
    // --- end STY1 t06 ---
    // object signal 0xb "a new order replaces this unit's order" (AI_TACTICAL §7.3.3 item 2, A1_READINGS §33.3),
    // raised synchronously on each unit an order takes: the human / story orders (order_move / _facing / _attack /
    // _move_to_object / _stop, garrison enter / exit), ability commands 40 / 43 / 57 of the 0xb ability ids (before
    // executing; also on the TEAM members), the tactical AI's executed orders (BattleAi) and Lua Activate_Ability
    // (ObjectBridge::raise_order_replaced). Listeners (the tactical AI world, the story bridge) get the unit id and add its
    // TEAM container themselves. Not saved: nothing is pending between calls.
    using OrderReplacedListener = BattleCallbacks::OrderReplacedListener;
    uint32_t add_order_replaced_listener(OrderReplacedListener fn);
    void remove_order_replaced_listener(uint32_t token);
    void raise_order_replaced(std::span<const objects::ObjectId> ids);
    void raise_order_replaced(objects::ObjectId id) { raise_order_replaced(std::span<const objects::ObjectId>(&id, 1)); }
    // #539 (SKAI_T19_MDU_DEPLOY_BLOCK Q1 [H]): DEPLOY's leave - the unit leaves its formation (oi_stop_hold). The battle AI
    // drops it from its object follows (BattleAi::follow_drop, the port's stand-in for the formation's kind-3 re-path
    // 0x4192b0), so the follow's 30-frame re-path no longer moves - and undeploys - a unit DEPLOY just stopped. Null: none.
    void set_formation_leave(std::function<void(objects::ObjectId)> fn) { callbacks_.formation_leave = std::move(fn); }
    // True for the ability ids whose command raises 0xb on the unit before executing (0x570a50 list, §7.3.3 item 1).
    static bool ability_raises_order_replaced(uint8_t ability);
