// TacticalBattle member declarations. Included inside the class in tactical_battle.hpp.
    // ---- #817 (architecture roadmap #794, phase A3): the tactical AI host's interface ----
    // BattleAi (battle_ai.hpp) reads and drives a battle only through public members: the reads below, the lists
    // participants() / units() / containers(), and the declarations marked "#817 BattleAi host interface" above (the AI
    // order rules, pads, production, relations and their record types). The subsystem pointers are null until setup
    // builds them; the non-const ones are the AI's movement / combat / ability writes (threat function, script locks,
    // priority overrides, lane writes).
    const BattleConfig& config() const { return cfg_; }
    const galactic::GalacticSim* galaxy() const { return galaxy_; }
    const BattleCatalog* catalog() const { return catalog_; }
    const galactic::ConflictRules* conflict_rules() const { return rules_; }
    const TacticalMode* l1_mode() const { return l1_.battle_mode(); }  // the strikes' mode (null before setup)
    const std::vector<uint32_t>& types_used() const { return tables_state_.types_used; }
    Vec3 side_anchor(uint8_t side) const { return deployment_.anchor[side]; }
    Vec3 side_facing(uint8_t side) const { return deployment_.facing[side]; }
    int32_t retreat_side() const { return retreat_.side; }
    bool ai_retreat_available(int32_t player) const;
    const std::vector<Landing>& landings() const { return deployment_.landings; }
    const std::vector<ArrivalRec>& arrivals() const { return deployment_.arrivals; }
    const std::vector<PadState>& pads() const { return pads_.all(); }
    const std::vector<std::pair<objects::ObjectId, std::string>>& map_hints() const { return map_state_.map_hints; }
    const std::vector<std::pair<objects::ObjectId, int32_t>>& final_blows() const { return l1_.final_blow; }
    const std::vector<L1BombingRun>& bombing_runs() const { return l1_.runs; }
    tactical::movement::MovementSystem* movement_system() { return movement_.get(); }
    const tactical::movement::MovementSystem* movement_system() const { return movement_.get(); }
    tactical::combat::CombatSystem* combat_system() { return combat_.get(); }
    const tactical::combat::CombatSystem* combat_system() const { return combat_.get(); }
    tactical::abilities::AbilitySystem* ability_system() { return abilities_.get(); }
    const tactical::abilities::AbilitySystem* ability_system() const { return abilities_.get(); }
    BattleStats& stats_rw() { return stats_; }  // the AI's guard-follow counters
