// TacticalBattle member declarations. Included inside the class in tactical_battle.hpp.
    // --- the reinforcement hyperspace hold (L1_S4_REMAINING §3.4, flag 0x140b27d5f = LINK_TACTICAL P9 == 2,
    // cleared by Lua Resume_Hyperspace_In). The source is the host's (CampaignMissions::linked_presentation, saved and
    // hashed there). While it answers true in a SPACE battle, reinforcements do not arrive: #1176 a Reinforce order (human
    // or tactical AI) is accepted as retail does, and its ships wait hidden at their start point in hyperspace-in state 4
    // (the timer frozen, arrival_hidden) until the release. [port] the stand-in deploy (tick step 1) has no arrival, so it
    // waits instead. The start fleet's timers freeze after their draw. Land battles are not affected. Unset: never held. ---
    void set_arrival_hold(std::function<bool()> held) { deployment_.arrival_hold = std::move(held); }
    bool arrival_held() const { return deployment_.held(space_); }
    // modc t32 (OBJECT_SCRIPTS §1.2): called once by setup after the battle's systems exist (combat, abilities, fog) and
    // just before the map objects spawn, so the host can bind what an object's script attach needs (the object bridge:
    // Base_Definitions runs inside the spawn). Cleared when called; unset: nothing.
    void set_before_map_load(std::function<void()> fn) { callbacks_.before_map_load = std::move(fn); }
    // storyb t14 (legacy docs/re/GAME_SCORING.md §3, death signal 0x25): called for every battle unit's death, before the object leaves
    // the store, with the killer's owner (-1 when the killer is unknown or gone) [M: retail reads the victim's
    // last-attacker player; the 0x2e type skip is not modelled, L meaning]. Unset: nothing.
    // storyb t11 (STORYB_T17_HIDDEN_UNITS §5 [H]): Lua Face_Immediate - the store facing, the combat facing and the movement
    // heading := `facing` (a squad container: the container only), orders and paths kept. False when `id` is not alive.
    bool face_immediate(TacticalMode& mode, objects::ObjectId id, Vec3 facing);
    void set_scoring_death(std::function<void(objects::ObjectHandle object, int32_t killer)> fn) { callbacks_.scoring_death = std::move(fn); }

    // --- battle host (BT pass): HIJACK reserve (AI_GALACTIC_3 §4.3 step 5 "tactical with parent") ---
    // Appends a galactic object (a unit the galactic sim just created at the battle planet, e.g. GalacticSim::magic_spawn
    // for a MagicPlan HIJACK_UNIT) to `owner`'s reinforcement pool of the running battle: a reserve participant keyed by
    // its galactic id (BattleAi::reinforcement_pool / TF.Reinforce / order_reinforce see it at once). Refused (false)
    // when the battle finished, the object is dead / already a participant, `owner` is not the attacker or defender, or
    // a type it spawns is not in this battle's tables (can_add_reserve false: tables are fixed at construction).
    bool add_reserve(objects::ObjectHandle galactic, int32_t owner);
    bool can_add_reserve(uint32_t galactic_type) const;
    // --- end HIJACK ---

    // --- battle host (BT pass): setup / transition results (legacy docs/re/TACTICAL_GAPS.md §4) ---
    // Land force split (§4.2, constructor): the defender's surface units all start; the attacker's start force is its lead
    // unit (0x29c0c0 rules (a) the first fleet lead (#515), (b) Preferred_Pathfinder_Types non-heroes then heroes, (c) first
    // non-hero, else first hero; [port] a linked battle's forced type is the ConflictManager's), the rest of its invading units go to the
    // reserve, unless the units pass the raid test 0x432e20 (all start). No population cap at land start.
    // Space rule 1 (§4.6): a TACTICAL_SUPER_WEAPON (space behaviour set) participant always starts.
    bool land_raid() const { return bt_.raid; }
    // Lead object (§4.8): the tactical id of a spawned super-weapon (a starting TACTICAL_SUPER_WEAPON participant placed at
    // the DEATH_STAR_POSITION marker [M: branch condition]), kNoObjectId when none. At the battle end, when it lives and
    // its owner is not the winner: the winner owns a live Is_Super_Weapon_Killer battle unit -> the super-weapon is
    // killed (its galactic object joins result().destroyed, super_weapon_killed() true); otherwise result().retreated :=
    // the winner. The galactic victory records 3 / 6 are the galactic side's (not posted here).
    objects::ObjectId lead_object() const { return bt_.lead_object(); }
    bool super_weapon_killed() const { return bt_.sw_killed; }
    // Retreat attrition (§4.9): units killed when the retreat countdown ended (one synced draw per eligible unit even at
    // probability 0).
    uint32_t retreat_attrition_kills() const { return bt_.attrition_kills; }
    // Object removal records (0x3a8380: every object leaving the battle mode; the galactic AI's survival learning,
    // GalacticAiWorld::record_object_removal): battle units and team containers that died, in death-event order, then at
    // the battle end every unit / container still on the map or retreated (survived = true), ascending id. original_type
    // = the unit's team container type (0x3973b0), else its own type. Hosts filter (UNIT_AI, TRANSPORT, AI owners).
    using RemovalRecord = BattleHostState::RemovalRecord;
    std::span<const RemovalRecord> removals() const { return bt_.removal_records(); }
    // Playtest QA D1 / V1: this battle's dead units for the battle-end loss lists: the death records of removals(), without the
    // team containers (a squadron counts its ships). Includes deaths of the final tick, which no host sees through combat().deaths().
    std::vector<RemovalRecord> unit_losses() const;
    // Team containers (REMAINING_GAPS §3.4): in land a company needs Create_Team; its team object type is
    // Create_Team_Type (default "Team"), the container's behaviour type is the company type (or the team type when
    // Create_Team_Type names one). Members deploy in chunks of Max_Squad_Size (default 10, list order); each chunk gets one
    // team object at the chunk centroid with the first member's owner / facing. Land companies without Create_Team get no
    // container. Team containers follow their first live member (store position, each tick).
    // Landing reinforcement points (§3.3): the REINFORCEMENT_POINT placements the map gives to the attacker (mini 02
    // owner = player id); the old nearest-to-anchor inference is gone. Land cap (AI_GALACTIC_3 §3.3) =
    // Base_Population_Capacity + the held points' Additional_Population_Capacity.
    std::span<const objects::ObjectId> landing_points() const { return bt_.landing; }
    // --- end BT pass ---
