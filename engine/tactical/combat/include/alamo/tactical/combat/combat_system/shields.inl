// CombatSystem member declarations. Included inside the class in combat_system.hpp.
    // ---- OI abilities ----
    // Base power (TACTICAL_GAPS §7.3 [H]): per player a list of entries keyed by the source object; "has base
    // power" = the list is non-empty (every entry is true) - an EMPTY list is no power. Readers here: energy pools
    // (energy 0), units with Requires_Base_Power do not target or fire (turrets 0x632270 "do not act"), shields of
    // Shield_Requires_Base_Power types do not regenerate [M]. Writer: Base_Power_Ability (abilities).
    void add_base_power(int32_t player, ObjectId source);
    void remove_base_power(int32_t player, ObjectId source);  // every entry of `source` for the player
    bool has_base_power(int32_t player) const;
    // ---- base shields (legacy docs/re/TRU1_A_RE_ANSWERS.md) ----
    // Base_Shield_Upgrade (A1 step 6): per player a list of entries keyed by the source object and the ability's name
    // CRC (Battlefield_Modifier_Ability with Base_Shield_Upgrade); "upgraded" = the list is non-empty. tru3 t03 (A1 step 6,
    // apply 0x6f02c0 / remove 0x6f13b0 [H]): the add appends without a duplicate test, the remove deletes every entry
    // with that key. An upgraded active shield stops every hostile projectile, not only Projectile_Does_Shield_Damage
    // ones (A5).
    void add_base_shield_upgrade(int32_t player, ObjectId source, uint32_t ability_crc = 0);
    void remove_base_shield_upgrade(int32_t player, ObjectId source, uint32_t ability_crc = 0);
    bool base_shield_upgraded(int32_t player) const;  // the player's list is non-empty
    // A base-shield generator whose shield is on (state 1). False for other objects.
    bool base_shield_active(ObjectId id) const;
    bool base_shield_active_upgraded(ObjectId id) const;  // active, and the pack's upgraded byte is set (A1 step 6)
    // #733 a live generator's pack as Set_State 0x56b540 left it (presentation read): state 0 never evaluated, 1 on,
    // 2 off, and the upgraded byte (+0xc), which picks Shield_Upgraded_Color over Shield_Normal_Color. {0, false} for
    // other objects.
    struct BaseShieldLook {
        uint8_t state = 0;
        bool upgraded = false;
    };
    BaseShieldLook base_shield_look(ObjectId id) const;
    // The shield an AFFECTED_BY_SHIELD unit straddles (kNoObject none) and its speed factor: Base_Shield_Speed_Modifier
    // while it straddles one, else 1 (A2 "Speed": a plain factor after the SPEED multiplier, not a modifier entry).
    ObjectId base_shield_straddled(ObjectId id) const;
    float base_shield_speed_factor(ObjectId id) const;
    // r3h t06 (TRU1_A_RE_ANSWERS Set_State 0x56b540 item 6): the generators whose Set_State got past its early outs in the
    // last tick (unit order), with the new state (on) - the host plays SHIELD_ON / SHIELD_OFF. Presentation input, not saved.
    struct BaseShieldSetState {
        ObjectId id = kNoObject;
        bool on = false;
    };
    std::span<const BaseShieldSetState> base_shield_set_states() const { return bshield_sets_; }
    // Hardpoint repair (command 45, RepairHardpointEvent 0x4308b0 -> 0x387d40; TACTICAL_GAPS §1.12): adds `player`
    // to the hardpoint's repairer list (no duplicates, no cancel, no ownership / credit check here). Serviced per
    // frame in the unit's phase-D update before its weapons: each repairer in list order pays Repair_Cost_Per_Frame
    // (credits hook) and adds Repair_Amount_Per_Frame; one who cannot pay is dropped; a destroyed destroyable
    // hardpoint clears the list; at full health the list clears and the system comes back online. False for an
    // unknown unit / index.
    bool add_hardpoint_repairer(ObjectId id, uint32_t hp, int32_t player);
    uint32_t hardpoint_repairers(ObjectId id, uint32_t hp) const;
    // `player` is in the hardpoint's repairer list (hp +0x78; HUD "being repaired by the local player" blink).
    bool hardpoint_repaired_by(ObjectId id, uint32_t hp, int32_t player) const;
    // Hardpoint disabled flag (hp +0x6e, legacy docs/re/HARDPOINT_DISABLED.md), independent of destroyed. A hardpoint is "out"
    // (non-functional) when (Is_Destroyable && health <= 0) || disabled: its weapon does not count down or fire
    // (Update_Weapon 0x387400), it fails targeting filter 7 (Does_Weapon_State_Allow_Firing_At 0x384850), the aim
    // dry-run and unit_can_attack, it is not counted by live_hardpoints (Count_Functioning_Hardpoints 0x397c10) nor
    // by the offline "last of kind" test, and a special-weapon hard point reads readiness 0. It keeps its health,
    // stays targetable / damageable / repairable. Set only by copy_upgrade_hardpoints; cleared only by a repair
    // reaching max health (TACTICAL_GAPS §1.12 step 4). No timer. Hashed in "<p>.units". HUD (HUD_GAPS §1.2/§1.3):
    // grey reticle, Friendly_Disabled texture, no reticle for a disabled hardpoint of an enemy ship.
    // False for an unknown unit / index.
    bool hardpoint_disabled(ObjectId id, uint32_t hp) const;
    // HP_Set_Disabled (0x387d10): +0x6e := on, then Set_System_Online(hp, online = !on, destroyed = 0) (per-type
    // offline effects, CombatHooks::hardpoint_offline, special-weapon flag). Internal setter; the game's only
    // caller is the station-upgrade copy (always on = true). No-op for an unknown unit / index.
    void set_hardpoint_disabled(ObjectId id, uint32_t hp, bool on);
    // Station upgrade hardpoint copy (Starbase_Upgrade_Copy_Hardpoints 0x70ec70, legacy docs/re/HARDPOINT_DISABLED.md §3), by index
    // i < min(old count, new count), in list order:
    //   old has repairers -> new disabled; new health := old health (Is_Destroyable types; clamped); the old
    //                        repairers re-added to the new hardpoint in list order;
    //   else old destroyed (Is_Destroyable && health <= 0) or disabled -> new disabled, health := 0.1 (destroyable);
    //   else nothing (fresh, enabled);
    //   then, for an Allows_Special_Weapon_Use new hardpoint: every player allied to the new station's owner gets
    //   special_weapon_hp_enabled := !new.disabled.
    // The host (Starbase_Upgrade_Ability, not in the port yet) spawns `new_station` (Next_Level_Base) first and removes
    // the old station after. False when either unit is unknown.
    bool copy_upgrade_hardpoints(ObjectId old_station, ObjectId new_station);
    // Player tactical data +0x2f0 (legacy docs/re/HARDPOINT_DISABLED.md §4): starts 1; written by every Set_System_Online of an
    // Allows_Special_Weapon_Use hardpoint (:= online, for every player allied to the owner) and by the upgrade copy.
    // Skirmish SpecialWeaponsAllowed (0x527620) ANDs it (host). [port] allied = the player itself or not an enemy
    // (is_enemy). True for an unknown player. Hashed in "<p>.ext" only once some player's flag is 0.
    bool special_weapon_hp_enabled(int32_t player) const;
    // The hardpoint type's Special_Ability_Name crc (ENABLE_SPECIAL_ABILITY), 0 for none / unknown.
    uint32_t hardpoint_special_ability(ObjectId id, uint32_t hp) const;
    // HUD repair-capable test (HUD_GAPS §1.4, obj slot +0x38e): the unit's type has DUMMY_STAR_BASE
    // (UnitDesc::repairs_hardpoints). The HUD ORs this over the local player's selection before showing the repair
    // cursor; command 45 itself does no such check (TACTICAL_GAPS §1.12). False for an unknown unit.
    bool can_repair_hardpoints(ObjectId id) const;
    // OI tactical / S8 t01 (TACTICAL_GAPS 3.1 slot 43, LAND_OBSTACLE targets): the per-object passability cell query
    // (ObstacleCellFn; the battle host answers from PassabilityGrid::occupies). Used by every slot 43 / 46 range test
    // (targeting scan, inside_min_range, formation goal promotion). Unset, or NoFootprint for the target: the
    // half-extent rule. Not saved (the host installs it at setup).
    void set_obstacle_cell_query(ObstacleCellFn query) { obstacle_cell_ = std::move(query); }
    // ---- garrison fire (LOB_SOLVER §5.1 "Garrison fire bones in detail") ----
    // The garrison host of a garrisoned unit (obj +0x2b0: the parent, the grandparent for a team member), kNoObject when
    // not inside. Read in the serial unit phase only. Unset: no garrison fire bones (the shooter's own muzzle bone).
    // Not saved (the host installs it at setup).
    void set_garrison_host_query(std::function<ObjectId(ObjectId unit)> fn) { garrison_host_ = std::move(fn); }
    // The model ALT the unit shows (Land_Damage_Thresholds / _Alternates over its hull fraction); 0 for an unknown id.
    int32_t model_alt(ObjectId id) const;
    // The gun bones of `host`'s current ALT entry in the host's current pose (world position and x-axis yaw,
    // LOB_SOLVER §5.1 "Garrison pick inputs"; valid bones only, gun order) and the host's position; false when the host
    // has no table, its ALT is outside 0..M-1 or the entry is empty (AbilityHost garrison_fire_bones, the Remote_Bomb
    // toss). A bone is a candidate when |wrap(yaw_deg - yaw(host -> target))| <= 60.
    bool garrison_fire_bones(ObjectId host, Vec3& host_pos, std::vector<GarrisonFireBone>& bones) const;
