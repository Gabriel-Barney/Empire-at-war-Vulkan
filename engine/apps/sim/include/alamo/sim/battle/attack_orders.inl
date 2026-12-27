// TacticalBattle member declarations. Included inside the class in tactical_battle.hpp.
    struct TeamPick {  // one pass's squadron pick (0x406370: the squadron shares its first attacker's pick)
        objects::ObjectId group = objects::kNoObjectId, container = objects::kNoObjectId, member = objects::kNoObjectId;
    };
    // A live TEAM container (not removed, at least one member alive), nullptr otherwise (also for a unit id).
    const Container* team_target(objects::ObjectId id) const;
    // The member of `c` an attacker at `from` aims at (see above; `group` = the attacker's combat share group, `picks` the
    // squadron picks already made in this pass); kNoObjectId when no member is alive.
    objects::ObjectId team_pick(const TacticalMode& mode, const Container& c, Vec3 from, objects::ObjectId group,
                                std::vector<TeamPick>& picks) const;
    void team_attack_set(objects::ObjectId attacker, objects::ObjectId container, objects::ObjectId member, bool goal);
public:  // #817 BattleAi host interface
    void team_attack_drop(std::span<const objects::ObjectId> ids);
private:
    void team_attack_service(TacticalMode& mode, SimRng& rng);  // after the combat tick's events
    // ---- s78n t20 stage A: land attack blocks (FIGHTER_FLYING §4.11 A / E [H], MOVEMENT §4.3.2 items 6 / 8) ----
    // One record per mover (a steering squad's container, else the unit) that was given an attack on an object: the
    // Attack order (human and AI) and the AI's Attack_Move on an attackable object (a non-hostile one too, with
    // kAttackBlockNoLock). Every 30 frames (serial, ascending
    // mover, before the collision feed and the movement tick), per attack formation (s78n t26 review round 2: the
    // blocks on one target whose movers share UnitView::atk_form; lead: bkt1 t03, the unlocked member nearest the
    // movers' centroid), with c = every member's
    // attack_can_hit (a mover's tested unit: the first unit of the mover whose combat order or attack goal still names
    // the target), D = |the lead's recorded goal - target position| and R = half the lead unit's attack range:
    //   - arrived (no member has a goal, none on a collision-owned top record) and not c -> plan again (0x410a60);
    //   - moving, c, not stopping (the lead in Walk End Move, or flag 0x01 and the lead without a path) and D <= R ->
    //     the land stop of every member (0x4192b0 / 0x40e7a0);
    //   - moving and (stopping and not c, or D > R) -> plan again.
    // s78n t26 review round 3 (FIGHTER_FLYING §4.11 C / E [H]): c is false when the target is hidden for the lead's owner
    // or stealthed without Target_Stealth_Units; a hidden target is never re-pathed to while moving (0x4165f0 false);
    // after arrival (on every formation step) an unseen target gives P = the block's last-observed point (ox..oz:
    // hidden: frozen; stealthed: the lead's own position) and d = |centroid - P|: d >= 40 plans again toward P (untrimmed),
    // d < 40 drops the block (a position block at the centroid with the plan to it, every unit's attack order and attack
    // goal cleared). Plans and re-paths read the last-observed point.
    // A plan (land_attack_order, replan) is the movement's attack block (MOVEMENT §4.3.2 items 6 - 8): no path when
    // every member can fire, else the path to the staged target point, cut back to where every member can fire.
    // the re-plan takes every block on the same target whose mover is in the same attack formation
    // (UnitView::atk_form), their timers reset together. Dropped by team_attack_drop (every new order and Stop), the
    // target's death or when the lead's order no longer names it (not for a kAttackBlockNoLock block). Saved (battle state 12), hashed while any exists.
    using AttackBlock = BattleTeams::AttackBlock;
    // AttackBlock::flags host-only bit (0x40) - a unit Attack_Move on a non-hostile attackable object (kind 3 with
    // flag 0x01, no Order_Attack, no lock: BKT1_ATTACK_RE §3 [H]); masked off the movement order's flags.
    static constexpr uint8_t kAttackBlockNoLock = 0x40;  // (0x40: no movement flag uses it in the port)
public:  // #817 BattleAi host interface
    objects::ObjectId attack_mover(objects::ObjectId unit) const;  // the squad container `unit` steers to, else `unit`
private:
    // Stage A's c (0x40edd0): CombatSystem::can_hit of `unit`, for a steering squad member from its container's position
    // (s78n t20 review: TeamTargeting's origin, TACTICAL_COMBAT §5.4.4 item 2.1; the combat system's team positions are
    // only set for the combat tick, so between ticks can_hit alone tests from the head member's own position).
public:  // #817 BattleAi host interface
    tactical::combat::CanHit attack_can_hit(objects::ObjectId unit, objects::ObjectId target) const;
private:
    // The stand-in loops' arrived re-check (land): `u`'s mover has no goal and no top record, and u cannot hit `enemy`.
    bool standin_recheck(const Unit& u, objects::ObjectId enemy) const;
    // cmb2 t06 (BKT1_ATTACK_RE §3.2 [H]): attack_can_hit, or for a target that is not a combat unit (a story marker) the
    // geometric slots 43 - 46 against `point` (CombatSystem::can_hit_point, extent 0 [M: marker types not checked])
    tactical::combat::CanHit attack_can_hit_at(objects::ObjectId unit, objects::ObjectId target, Vec3 point) const;
    void attack_block_set(objects::ObjectId unit, objects::ObjectId target, uint8_t flags, Vec3 goal,
                          int32_t hp = -1);  // land only; hp: cmb2 t04, the block's hard point
    void attack_block_drop(std::span<const objects::ObjectId> ids);
    void attack_block_service(TacticalMode& mode, SimRng& rng);
public:  // #817 BattleAi host interface
    enum class AttackPlan : uint8_t { None, Stopped, Moved, Failed };  // Failed: cmb2 t03, the plan failed (retry stamped)
private:
    // s78n t25.3 (MOVEMENT §4.3.2, FIGHTER_FLYING §4.11 A / E): every land attack order on an object - the human and AI
    // Attack (one call per resolved target), the AI's Attack_Move on an enemy object (flags 0x01), the stand-in loops'
    // auto-attack pushes (0x41fd30, one unit), the TEAM re-pick and the stage A re-plans (replan) - is one movement order
    // with the attack block (mv::MoveOrder::attack): locked / immovable units dropped; G = the staging 0x40e260
    // (attack_stage_goal); the target's footprint half extents (0x396850: its movement collision_half, else the type's
    // hard extents); per mover (a squad container is answered by its first live member, attack_lead) the engagement
    // range 0x4f6e40 = Get_Max_Attack_Range + min(hx, hy) (a pending targeted ability with an Activation_Max_Range
    // > 0 gives min(range, that range) instead), in range =
    // attack_can_hit in {Yes, LineBlocked} (slots 44 / 45) and the melee test; the fire trim gated by fog (the target
    // point not fogged for the first unit's owner) and stealth (a stealthed target and a first unit without
    // Target_Stealth_Units). Returns Moved when some mover got a goal, Stopped when the plan's "every member can fire"
    // stop took them, None otherwise. Land only.
    // `guard` = a guard block on the object (Lua Guard_Target, flags 0x02, MOVEMENT §4.3.2 items 1 / 2 / 7):
    // not staged (G = C), each engagement range capped at Land_Guard_Range, the guard L rule and guard trim in the movement.
    // s78n t26 review round 3: c's fog / stealth terms (attack_target_unseen for the first unit) gate the item-6 stop
    // (mv::LandAttack::unseen); `repath` = a re-path of a moving formation (FIGHTER_FLYING §4.11 G 5: in-range members
    // that stand keep their own path, mv::LandAttack::repath).
public:  // #817 BattleAi host interface
    AttackPlan land_attack_order(TacticalMode& mode, std::span<const objects::ObjectId> ids, objects::ObjectId target, Vec3 tp,
                                 uint8_t flags, bool replan, SimRng& rng, bool guard = false, bool repath = false);
private:
    // s78n t26 review round 3 (FIGHTER_FLYING §4.11 C / E [H]): `target` hidden for `unit`'s owner (FOW_Object_Hidden
    // 0x35f470, force 1), or stealthed (0x39b140) while `unit`'s type lacks Target_Stealth_Units.
public:  // #817 BattleAi host interface
    void attack_target_unseen(const objects::ObjectStore& st, const Unit& unit, objects::ObjectId target, bool& hidden,
                              bool& stealthed);
private:
    // s78n t25.3 / bkt1 t01 (0x40e260, BKT1_ATTACK_RE §1.1 / §1.2.1 [H]): G = T's position, unless the unit M with the
    // largest min range (Targeting_Min_Attack_Distance, or a pending ability's Activation_Min_Range) is inside it: then
    // the free-position search 0x440f90 around M (rings from min - |M - T|, counter-clockwise from T -> M, inside the map
    // box and zone-connected for M's movement class) for the first point at least min + 0.2 x (base range - min) from T;
    // a lone crusher on a squashable target keeps T; no point found keeps T.
    Vec3 attack_stage_goal(const TacticalMode& mode, std::span<const objects::ObjectId> ids, objects::ObjectId target, Vec3 tp,
                           size_t movers);  // movers: the formation's mover count (the crush case needs one)
    // the pending targeted ability's activation ranges of `unit` or its squad container, and its target
    bool pending_ability_ranges(objects::ObjectId unit, float& min_range, float& max_range, objects::ObjectId& on) const;
    // the unit that answers for mover `mover` (0x40edd0 tests a team container through its first member): a
    // land squad container's first live member in team slot order, else the mover; kNoObjectId when none.
public:  // #817 BattleAi host interface
    objects::ObjectId attack_lead(objects::ObjectId mover);
private:
    // A ship of a space attack and what it attacks: `tp` = what the arc lies around: the target, or a station's hard point.
    struct SpaceAttacker {
        const Unit* u = nullptr;
        const Unit* t = nullptr;
        int32_t hardpoint = -1;
        Vec3 tp;
        float reach = 0.0f;
        uint32_t layer = 0;
    };
    void space_attack_service(TacticalMode& mode, SimRng& rng);
    std::optional<SpaceAttacker> space_attacker(const TacticalMode& mode, objects::ObjectId id, objects::ObjectId block) const;
    tactical::combat::CanHit space_attack_coverage(const SpaceAttacker& a, Vec3 from) const;
    tactical::movement::V2 space_attack_lead(const TacticalMode& mode, std::span<const SpaceAttacker> layer, float reach) const;
    bool space_attack_around_ship(TacticalMode& mode, std::span<const SpaceAttacker> layer, tactical::movement::V2 lead);
    float space_attack_stand_off(const SpaceAttacker& a) const;
    bool space_attack_lost(const TacticalMode& mode, std::span<const SpaceAttacker> layer, float reach);
    tactical::movement::V2 space_attack_point(TacticalMode& mode, const Unit& u, Vec3 tp, float stand_off);
    // Ships hold in range or approach a firing position. Fighters keep their
    // object formation. Land team re-picks retain the existing attack slot.
    void attack_approach(TacticalMode& mode, const Unit& u, Vec3 tp, SimRng& rng, objects::ObjectId goal = objects::kNoObjectId,
                         objects::ObjectId target = objects::kNoObjectId, bool replan = false);
    commands::RejectReason handle_ability(TacticalMode& mode, uint8_t player, const commands::EventData& ev, SimRng& rng);
    void hash_queues(StateHasher& h) const;
    // --- end queueable unit actions ---
