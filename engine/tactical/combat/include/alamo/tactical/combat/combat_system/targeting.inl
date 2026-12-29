// CombatSystem member declarations. Included inside the class in combat_system.hpp.
    // ---- targeting states (TACTICAL_COMBAT §3.1.1 "Targeting states, slots 47 / 48") ----
    // TD +0x18 of the unit: 0 no target, 1 target just set, 2 out of range / moving with Attack clips, 3 in range but
    // the turret or the facing is not on the target yet, 4 attacking. Written by the targeting service of phase D (the
    // TeamTargeting copy for a land team member); the own weapon fires only in state 4. attacking() = state 4 for the
    // live current target.
    bool attacking(ObjectId id) const;
    uint8_t targeting_state(ObjectId id) const;
    // Slot 48 (0x568230, "needs to turn"): the land facing is off the yaw toward the current target by more than half a
    // frame of turn. False without a live target, a turn rate or a locomotor ([port]).
    bool needs_turn(ObjectId id) const;
    // the projectile segment query's per-entry test (precise model test, then the Collision_Box_Modifier
    // sphere). Unset: every tree-box hit is a hit (synthetic data without models).
    void set_precise_hit(PreciseHitFn fn) { precise_hit_ = std::move(fn); }
    // ---- squadron targeting (FIGHTER_FLYING §4.10 A / B, TACTICAL_COMBAT §2.1 / §2.2) ----
    // Scan cube Get_Scan_Range 0x566f50: a unit flagged kUnitScanQuery whose formation answers fn(unit, none) != 0 scans
    // the cube R + Rr, and accepts a candidate beyond R (filter 9) when fn(unit, candidate) != 0. cmb1 t03 (BKR1 Q8 [H]):
    // a land kUnitScanQuery unit whose formation answers 0 scans R with a TURRET slot (UnitDesc::turret), else nothing (a
    // cube of 0: a valid current target is kept). Every other unit: R. Unset: R. Not saved (the host installs it at setup).
    // the scan-range query, the shield-sides test and garrison holders come from the battle host's EngagementQueries (one
    // object, also handed to movement); null = the defaults of a world without a host (no_engagement: R for every unit, no
    // shield). The object must outlive the system. Not saved (the host installs it at setup).
    void set_engagement(const tactical::EngagementQueries* q) { eng_ = q ? q : &tactical::no_engagement(); }
    const tactical::EngagementQueries& engagement() const { return *eng_; }
    // Shared team target 0x406370: the squadron (container id) a member belongs to, kNoObject for none. Set by the host
    // before every tick (derived state: not saved, not hashed). A member whose due scan picks a target while its own
    // target is empty sets that target on every member (index order) that holds no live ordered target; Order_Attack on
    // a member orders every member. A member's rescan switch changes only its own target. TeamTargeting (the container's
    // own scan) runs for land team containers only, so squadrons get targets only from their members [port: no
    // container units in combat, nothing to skip].
    void set_share_group(ObjectId id, ObjectId group);
    ObjectId share_group(ObjectId id) const;
    // Credit hooks for the repair (CampaignBattles: the galactic account). Unset: repairs are free [port].
    void set_credit_hooks(std::function<float(int32_t)> get, std::function<void(int32_t, float)> add) {
        credits_get_ = std::move(get);
        credits_add_ = std::move(add);
    }
    // Lua Set_Targeting_Priorities (TACTICAL_COMBAT 2.4: data pack +0x160 override of the type's
    // Targeting_Priority_Set): set index into data().priority_sets, -1 clears. Team members score with their head's
    // set (so overriding the head drives the squad). False for an unknown unit or index.
    bool set_priority_override(ObjectId id, int32_t set);
    int32_t priority_override(ObjectId id) const;
    // cu8f t04a (CU8F_T04_T06_RE §1): the targeting stickiness threshold TD +0x158 (seconds). Spawn value 0.0 (not the
    // type's value: in practice nothing is sticky until something writes it); a negative value means "the type's
    // Targeting_Stickiness_Time_Threshold, read at every test". Writers: Lua Set_Targeting_Stickiness_Time_Threshold
    // (set_stickiness_override, any value, no rescan) and a task-force release (reset_stickiness := the type's value:
    // the first team member's type for a team owner, else the unit's own). False for an unknown unit. Saved, hashed in
    // hash_extended when non-zero.
    bool set_stickiness_override(ObjectId id, float seconds);
    float stickiness_override(ObjectId id) const;  // 0 for an unknown unit
    bool reset_stickiness(ObjectId id);
    // The scan's keep test Is_Target_Sticky (§1.2) of `unit` against `target` at the current frame, and its time to kill
    // of `target` (a TEAM container: the sum of its members'). False / 1e18 for unknown ids. Queries only.
    bool target_sticky(ObjectId unit_id, ObjectId target) const;
    float time_to_kill(ObjectId target) const;
    // OI abilities: the weapon index obj +0x324 (SWAP_WEAPONS flip, Permanent_Weapon_Swap := Weapon_Index). The
    // non-hardpoint weapon fires UnitDesc::weapon_projectiles[index]; [port] an index outside the list (or an empty
    // list) fires `weapon_projectile`. False for an unknown unit or a negative index.
    bool set_weapon_index(ObjectId id, int32_t index);
    int32_t weapon_index(ObjectId id) const;
    size_t weapon_set_count(ObjectId id) const;            // UnitDesc::weapon_projectiles size
    int32_t current_weapon_projectile(ObjectId id) const;  // Lua Get_Current_Projectile_Type: list entry, -1 outside
    // aitac t06 (AI_TACTICAL §8.1, 0x580c50 steps 3 / 7-10): Lua Should_Switch_Weapons of unit `self` against `target`
    // (both combat units; TEAM containers are resolved by the host). 0 false, 1 true, -1 no value (the current index is
    // outside the list). With `target` kNoObject: 0 when self has fewer than two Projectile_Types entries (the answer
    // before any argument test), else 2.
    int32_t should_switch_weapons(ObjectId self, ObjectId target) const;
    int32_t priority_set_index(std::string_view name) const;  // case-insensitive, -1 unknown
    // Land stun (0x647290, TACTICAL_GAPS §1.10): weapons disabled, targeting / locomotor suspended, STUNNABLE end
    // frame := now + frames (assignment, not extended). Only STUNNABLE units; false otherwise. The release at the end
    // frame is [inferred] (STUNNABLE service not traced).
    bool stun_unit(ObjectId id, int32_t frames, uint32_t frame);
    bool stunned(ObjectId id, uint32_t frame) const;  // movement host: speed 0 while stunned
    // INVULNERABLE (0x4b) behaviour for `frames` (attached when missing, 0x630d60): Take_Damage passes only kinds 0 / 13.
    void make_invulnerable(ObjectId id, int32_t frames, uint32_t frame);
    bool timed_invulnerable(ObjectId id, uint32_t frame) const;
    // q6 (OBJECT_SCRIPTS §10.2): Lua Make_Invulnerable(false) detaches the behaviour, which also ends a timed (ability)
    // invulnerability. The script's own (permanent) form is the kUnitInvulnerable flag (set_flag).
    void end_invulnerable(ObjectId id);
    // Missile-shield emitter registration (TACTICAL_GAPS §1.7): Add_Emitter count (multiset; Die removes one). The
    // per-projectile test needs a registration AND a radius (set_emitter_radius, the ability system's "qualifies").
    void add_emitter_entry(ObjectId id);
    uint32_t emitter_entries(ObjectId id) const;
    // Targeting acquisition this tick (Issue_Auto_Target for a targeting-acquired target; the autofire driver).
    bool acquired_target(ObjectId id) const;
    // Position changed since the previous tick (the host pushed a new position) - the ability system's "moving" test
    // when the host gives no locomotor state [port].
    bool moved(ObjectId id) const;
    bool ai_player(int32_t p) const { return player(p).ai; }
    // Mark a unit as converted to the enemy (obj +0x3a2 bit 4, converted decay) and give it to `owner`.
    void convert_unit(ObjectId id, int32_t owner);
    void set_hardpoint_health(ObjectId id, uint32_t hp, float h);  // clamp(h, 0, max); destroyed hardpoints stay

    ModifierSet* unit_modifiers(ObjectId id);  // nullptr if unknown
    ModifierSet& player_modifiers(int32_t player);
    // named modifier entries, the calls AbilitySystem changes modifiers through (it holds no ModifierSet of
    // combat's). An entry is named by its source: the source object id and the source CRC. Each call is the ModifierSet
    // operation of the same meaning (modifiers.hpp: insert, set_by_source, remove_source, remove_source_in_list) on the
    // unit's or player's set, so the entries end up in the order a direct call gives. A unit call on an unknown unit
    // does nothing (false / 0).
    const ModifierSet* modifiers_of(ObjectId id) const;  // nullptr if unknown
    void insert_player_modifier(int32_t player, ModList list, int32_t category, float value, uint32_t expiry,
                                uint32_t source_crc, int32_t source_id);
    bool insert_unit_modifier(ObjectId unit, ModList list, int32_t category, float value, uint32_t expiry,
                              uint32_t source_crc, int32_t source_id);
    bool set_unit_modifier(ObjectId unit, ModList list, int32_t category, float value, uint32_t expiry,
                           uint32_t source_crc, int32_t source_id);
    uint32_t remove_unit_modifiers(ObjectId unit, int32_t source_id, uint32_t source_crc);
    uint32_t remove_unit_modifiers_in_list(ObjectId unit, ModList list, int32_t source_id, uint32_t source_crc);
