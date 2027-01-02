// Galactic AI (roadmap A2; legacy docs/re/AI_GALACTIC.md §2, framework §1). Library alamo_ai_lua (needs engine/lua).
//
// GalacticAiWorld owns, for one galactic session: the AI players' per-mode galactic contexts
// (ai_context.hpp), the shared AI data (definitions, plan library), the plan runtime (pooled Lua plan
// scripts, ai_lua_runtime.hpp), task forces, blocking statuses, the galactic free stores and the perception
// resolver over the S3 GalacticSim (galactic_ai_tokens.hpp).
//
// HOST CONTRACT
//   * update_player(p, now, ...) from the PlayerList update (T7) in player index order, every frame; it
//     services the player's galactic context only when the galactic mode is on top (§1.3: the galactic AI
//     does not run during a tactical battle). The first call of a frame also refreshes perception.
//   * AI orders are EventData handed to the order sink, which must execute them DIRECTLY at the current
//     frame (SimHost::execute_direct / GalacticSim::execute; legacy docs/re/COMMANDS.md §5, legacy docs/re/AI_GALACTIC.md §1.12). Fleet
//     launch / land / form / detach / merge are FleetManagement events (A2 galactic, AI_GALACTIC_2 §5.4).
//   * The budget's income ticks come from GalacticSim's income-tick listener (registered by start()).
//   * Everything runs on the sim thread; the only RNG is the session's synced stream, drawn in the
//     documented order (§1.13). AI state is hashed by hash() ("ai.goals" CRC system, port-only diagnostic).
//
// STAGE 2 (legacy docs/re/AI_GALACTIC_2.md): the PotentialPlan solver runs the nine galactic marshallers in the
// recovered order and rules (§1, galactic_pp.cpp), with the ETA / queue reservations of §2.1-2.2; Produce_Force
// creates AIBuildTasks bid on by the per-planet AIPlanetBuildQueue market (§2.3, galactic_build.cpp); the budget
// is §3 verbatim (ai_budget.hpp); perception tokens follow legacy docs/re/AI_GALACTIC_TOKENS.md. Remaining port stand-ins are
// marked [port] in the sources and listed in legacy docs/PHASE4.md (A2 open items). STAGE 3 (legacy docs/re/AI_GALACTIC_3.md):
// hero records vetoed as the binary does, galactic pop cap (AI only with AI_Uses_Galactic_Pop_Cap), MagicPlan spawn,
// the market inside GalacticSim's production-service hook, TerrainType, K = 1, FleetManagement orders.
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/core/bytes.hpp"
#include "alamo/ai/ai_definitions.hpp"
#include "alamo/ai/ai_path_finder.hpp"
#include "alamo/ai/latency_job.hpp"
#include "alamo/ai/ai_plans.hpp"
#include "alamo/ai/galactic_ai_tokens.hpp"
#include "alamo/commands/command.hpp"
#include "alamo/commands/events.hpp"
#include "alamo/objects/object_store.hpp"

namespace alamo {
class FileProvider;
class GameRandom;
class CrcRegistry;
class StateHasher;
}  // namespace alamo
namespace alamo::galactic {
class GalacticSim;
class ContrastTable;
class ConflictManager;
}
namespace alamo::lua {
class LuaPlayerWorld;
class ObjectBridge;
class StoryModel;  // storyb t10
class StoryTable;
class GlobalValueStore;  // Int-final
}
namespace alamo::objects {
class GameObjectTypes;
class ObjectStore;
}  // namespace alamo::objects

namespace alamo::ai {

class AiContext;
class EquationSet;

struct GalacticAiPlayerConfig {
    int32_t player = -1;
    std::string ai_type;     // AIPlayerType name ("BasicEmpire")
    int32_t difficulty = 1;  // 0 Easy, 1 Normal, 2 Hard (GetAdj index)
};

struct GalacticAiDifficulty {  // DifficultyAdjustments fields the AI reads (§1.2)
    std::string name;
    float galactic_contrast = 1.0f;     // Galactic_AI_Contrast_Multiplier
    float galactic_goal_sleep = 0.0f;   // Galactic_AI_Goal_Cycle_Sleep_Duration (s)
};

struct GalacticAiConfig {
    std::vector<GalacticAiPlayerConfig> players;
    std::vector<GalacticAiDifficulty> difficulties;  // by DifficultyAdjustments name (lookup by player type's names)
    bool story_campaign = false;    // Game.IsStoryCampaign
    std::function<StoryPerception(uint32_t)> story_perception;
    // #244: the campaign's Markup_Filename "Faction, File" pairs (CampaignDef raw values). Each AI player's Hints.X tokens
    // read its faction's Data\XML\AI\GalacticMarkup\<File>.xml (AI_GALACTIC_TOKENS §1); empty = every hint at its default.
    std::vector<std::string> markup_files;
    // mcx8 t07 Game.InterventionsEnabled (AI_GALACTIC_TOKENS §4): false only when the campaign started with changed advanced
    // game options and random events off (retail settings flags 0x20 set, 0x10 clear).
    bool interventions_enabled = true;
    uint32_t solver_max_picks = 200; // PotentialPlan solver iteration guard [port]
    bool log_decisions = true;      // keep the decision log (decision_log())
    // The AI contrast table (PGAICommands EnemyContrastTypes / FriendlyContrastTypes; S10 ConflictRules::contrast).
    // Null = no typed contrast entries (only the space / ground totals).
    const galactic::ContrastTable* contrast = nullptr;
    // Fan-out for the per-AI all-pairs recompute (AiPathFinder); any value gives identical matrices.
    ParallelFor path_pf = serial_for;
    // #635: fan-out for the goal candidates' values (ai_goals.hpp "BATCHED VALUES": equations with no Script_ term, on
    // any thread; the rest in place) and the S2 perception's per-planet update; any value gives identical results.
    ParallelFor pf = serial_for;
    // the path finders' cadence recomputes run on `background` (latency_job.hpp; empty = inline at the kick,
    // same results) and are applied `path_latency` galactic frames after the kick (0 = the original timing).
    uint32_t path_latency = galactic::kDefaultAllPairsLatency;
    BackgroundStart background;
    // each AI player's Perception / Goal / Planning / Execution / Learning clocks start on a fixed per-player
    // phase (AiContext::set_stagger). false = every player on the same frames (the original timing, AI_GALACTIC §1.3).
    // a2m r4: off by default; the 2-frame goal-pass shift moved the Underworld's random-driven outcomes (parity tier 2),
    // so the galactic AI keeps the original timing and the phase is a benchmark knob only (alamo_headless --ai-stagger).
    bool stagger = false;
    // fan-out for the per-frame scheduled Lua collections of this world's VMs (lua/gc_schedule.hpp); any
    // value gives identical results.
    ParallelFor lua_gc_pf = serial_for;
    // GameConstants AIUsesFogOfWarGalactic (GC +0x2EC, shipped False). On: the S2 perception's remembered values follow
    // each AI's GRC 2 presence visibility (snapshot_from_sim). The A2 token resolver stays live either way [port].
    bool ai_uses_fog_galactic = false;
    lua::GlobalValueStore* fallback_values = nullptr;  // object probes have no AI attachment
    // Deterministic free-store pacing (0 = vanilla timing: every AI fires together, all free units in one tick).
    // Non-zero values spread initial LastService / LastUnitService phases across AI players by N frames per ordinal
    // (modulo the script's rate) and drain each On_Unit_Service sweep across consecutive execution ticks in chunks
    // of at most M units.
    uint32_t free_store_stagger_frames = 0;
    uint32_t free_store_unit_batch = 0;
    // (A2 galactic: terrain, population cap and AI_Uses_Galactic_Pop_Cap come from GalacticSim / GalacticRules.)
};

using AiOrderSink = std::function<commands::RejectReason(uint8_t player, const commands::EventData& ev)>;

// One line per AI decision (activation, plan start / end, order) for logs and goldens.
struct AiDecision {
    int64_t frame = 0;
    int32_t player = -1;
    std::string text;
};

class GalacticAiWorld {
public:
    GalacticAiWorld(galactic::GalacticSim& sim, objects::ObjectStore& store, const objects::GameObjectTypes* types,
                    const FileProvider* files, GameRandom& rng, const AiDefinitions& defs, const EquationSet& equations,
                    std::vector<GalacticAiTypeInfo> type_info, AiOrderSink sink, GalacticAiConfig cfg);
    ~GalacticAiWorld();
    GalacticAiWorld(const GalacticAiWorld&) = delete;
    GalacticAiWorld& operator=(const GalacticAiWorld&) = delete;

    // Loads every plan script (kPlanFolders order, the lister's order within a folder) and the free-store
    // scripts. Plan files are listed by `list` (Vfs::list) or given directly. False when no plan loaded.
    bool load_plans(const std::vector<std::string>& plan_files, std::vector<std::string>* diagnostics = nullptr);
    // Creates the AI players' galactic contexts (call after load_plans).
    bool start(std::vector<std::string>* diagnostics = nullptr);

    // T7 entry point (see the header comment). `galactic_on_top`: the galactic mode is the top mode;
    // `auto_resolve_busy`: an auto-resolve runs (Planning-only exception).
    void update_player(int32_t player, int64_t now, bool galactic_on_top, bool auto_resolve_busy);
    // Player::Set_AI_Type during the session (AI_GALACTIC §1.2; the story reward SWITCH_CONTROL, which Thrawn's
    // Revenge uses to turn its campaigns' "None" players into real AIs). "Human" deletes the player's AI; an unknown type
    // adds "Unrecognized AI player type <name>" to `diagnostics` and changes nothing [port: the old AI stays]; any other
    // type replaces the player's AI with a fresh one of that type at `difficulty` (0 Easy, 1 Normal, 2 Hard), which
    // starts with its first service at the next update_player (opponent pick, path finder, templates). The old AI's
    // running plans end as released by the goal system, its PotentialPlans and free-store moves are dropped. The same
    // type and difficulty again: no change [port]. Returns true when the player's AI changed (decision log "ai type X").
    // Call on the sim thread between updates. Players that get an AI this way need a T7 controller from the host.
    bool set_ai_type(int32_t player, std::string_view type, int32_t difficulty, std::vector<std::string>* diagnostics = nullptr);
    std::string ai_type(int32_t player) const;  // the player's AIPlayerType name ("" = no AI)
    // skm2 t01 (SKIRMISH_SETUP 1.1: Set_Difficulty 0x4b0dc0 from the Gameplay options Accept): the player's AI keeps its
    // state and takes `difficulty`'s (0 Easy, 1 Normal, 2 Hard) Galactic_AI_Contrast_Multiplier and goal-cycle sleep from
    // now on. False without an AI for the player or when it already has that difficulty. Sim thread, between updates.
    bool set_difficulty(int32_t player, int32_t difficulty);
    // Story requests: the story session's LuaPlayerWorld (StorySession::player_world()) is drained every frame
    // like the AI's own: GiveDesireBonus, Purge_Goals, Budget.Flush_Category and Suspend_AI reach the galactic AI (the
    // requests only while galactic mode is on top: aitac t01, TacticalAiWorld::attach_story_world).
    // Null detaches. The world must outlive this object (or be detached first).
    void attach_story_world(lua::LuaPlayerWorld* world);
    // storyb t10 (legacy docs/re/STORYB_T10_TRIGGER_AI.md): the story's plot table and a model for the plan scripts. Every plan VM
    // created afterwards gets them (Get_Story_Plot, plot.Activate, Set_Reward_Parameter: the Intervention plans arm their
    // TRIGGER_AI events; Check_Story_Flag / Wait_On_Flag read the flags), and the StoryTrigger perception reads the AI story
    // flags (no target [port: the planet-root variant's target is not passed]). The free store reads Prevent_AI_Usage from
    // the story object bridge. Attachments must outlive this world or be detached with null.
    void attach_story(lua::StoryTable* table, lua::StoryModel* model, lua::ObjectBridge* objects = nullptr);
    // Int-final: the session-wide GlobalValue table (L1_S4_REMAINING §1.5) for every AI VM's GlobalValue.Get / Set;
    // null (default) = the world's own map (its CRC section). Hosts attach SimHost::global_values().
    void set_global_values(lua::GlobalValueStore* store);
    // the session's conflict manager, read (never written) once per frame for the player tokens
    // TimeSince{Space,Ground}{Defender,Attacker} (AI_GALACTIC_TOKENS §8.2; GalacticSimTokenResolver::observe_conflicts).
    // Null (default) = the manager installed as the sim's conflict hooks when it is one (no story gate in front), else no
    // conflict is seen (the tokens stay at 1e18). It must outlive this object (or be detached first).
    void set_conflicts(const galactic::ConflictManager* conflicts);

    // The player's galactic budget categories as the S10 / A1 land-battle credit transfer reads them
    // (template Tactical_Budget_Allowance, available, pool; category list order). Empty for non-AI players.
    // [port] Not written back: the next per-tick budget update re-derives pools from the player's credits.
    struct TacticalBudgetRow {
        float allowance = 0.0f, available = 0.0f, pool = 0.0f;
    };
    // [port] Read-only: the S10 transfer does not write back into the §3 budget (the next tick's drift term
    // re-balances the pools against the player's credits).
    std::vector<TacticalBudgetRow> tactical_budget_rows(int32_t player) const;

    // Survival learning (STRATEGIC_GAPS §1.1, the Survival marshaller's per-type table) - feeds for hosts:
    //   * object removal (0x3a8380: every object leaving a mode, alive = health > 0 and not damage-tracked dead):
    //     record_object_removal(owner, object type, original type, survived). Skipped for non-AI owners, object types
    //     without a UNIT_AI behaviour or with a TRANSPORT behaviour. `original_type` = team / transport / container
    //     type (0x3973b0), else the object's own type. Hosts skip it in multiplayer.
    //   * the auto-resolve survival roll (0x60a140, BATTLE_TRANSITIONS §4.4 step 7): record_auto_resolve_survival.
    // Both apply the company-leader substitution (a company whose first Company_Units member is not Create_Team counts
    // as that member) and key by the type-name CRC. survival_ratio = the marshaller score (1.0 when never recorded).
    void record_object_removal(int32_t owner, uint32_t object_type, uint32_t original_type, bool survived);
    void record_auto_resolve_survival(int32_t owner, uint32_t type, bool survived);
    double survival_ratio(int32_t player, uint32_t type) const;

    // ---- inspection ----
    const PlanLibrary& plans() const;
    bool is_ai_player(int32_t player) const;
    const AiContext* context(int32_t player) const;
    size_t running_plans() const;
    // background path recomputes in flight (save tests: --save-when scheduled).
    size_t background_jobs_in_flight() const;
    size_t running_plans(int32_t player) const;
    const std::vector<AiDecision>& decision_log() const;
    std::vector<std::string> lua_errors() const;  // plan / free-store script errors (since start)
    uint64_t orders_issued() const;
    // Port diagnostics: proposal outcomes per goal type (accepted / no plan / no potential plan).
    const std::map<std::string, uint32_t>& proposal_stats() const;
    // #635: goal-candidate values evaluated in the batch (evaluate_prepared), not in place [diagnostic].
    uint64_t batched_evaluations() const;
    uint64_t batched_fan_outs() const;  // #635: of their batches, those that fanned out (GoalSystem::fan_outs)
    uint64_t orders_rejected() const;
    const GalacticSimTokenResolver& resolver() const;
    // Standalone equation sweeps borrow the AI callbacks without a campaign hint map.
    GalacticSimTokenResolver::Hooks diagnostic_hooks() const;

    // ---- tests / diagnostics (#828) ----
    // Each is either a read-only view of AI state or the same entry a script call takes (FreeStore.Move_Object,
    // FindTarget.Reachable_Target, Move_To's FleetObject read, a proposal's PotentialPlan solve), which draws the synced
    // RNG or fills a cache as that call does. None sets AI state a running game could not reach. The caller is
    // alamo_ai_galactic_tests (engine/ai/tests/test_ai_galactic_part*.cpp), whose scenarios reach the state through
    // update_player.
    // A2 galactic, tests / diagnostics: solves the PotentialPlan of `plan` for (goal type, target) for an AI player as a
    // proposal would (it draws the synced RNG the same way) and returns the selected types in selection order; empty
    // with *ok = false when the solve fails; *eta = the PotentialPlan's ETA (s) when solved. No AI state changes besides
    // the RNG.
    std::vector<uint32_t> solve_potential_plan(int32_t player, std::string_view plan, std::string_view goal, int32_t target,
                                               bool* ok = nullptr, float* eta = nullptr);
    // a2l t03, tests / diagnostics: the galactic goal system's slot 9 (blocked, A2L_T03_RE_ANSWERS Q2) for an AI player's
    // (goal type, target planet); false for a non-AI player or an unknown goal type.
    bool goal_blocked(int32_t player, std::string_view goal, int32_t target);
    // A2f t02, tests / diagnostics: the goal maintenance's production-time term (0x525200 stand-in [M]) of a running plan:
    // the largest time its unfinished build tasks still need (0 when none or no such plan).
    float plan_production_time(int32_t running) const;
    // A2f t09, tests / diagnostics: a live PotentialPlan's selected types (selection order) and its nominal time 0x6c0450
    // (the goal's AllowedTime base, Goal::nominal_time); empty / -1 for an unknown handle.
    std::vector<uint32_t> potential_plan_selection(int32_t pp_handle) const;
    float potential_plan_nominal_time(int32_t pp_handle) const;
    // a2k t01, tests / diagnostics: a live PotentialPlan's net cost (PP +0x44) and ETA (PP +0x48); false for an unknown handle.
    bool potential_plan_cost(int32_t pp_handle, float* net, float* eta) const;
    // a2m r4, tests / diagnostics: the live AIPlanetBuildQueue slots (0x6c2d60 reservations) of a planet's queue 0 / 1 and
    // that queue's re-solve wait 0x53bb20(Q, 1, 0) (planet_queue_time, read without its tail cut); 0 for an unknown
    // planet or queue.
    size_t planet_queue_slots(PlanetIndex p, uint32_t queue) const;
    float planet_queue_wait(PlanetIndex p, uint32_t queue) const;
    // #196, tests / diagnostics: the same queue's slot vector by position (the 0x53b810 index), empty slots included
    // (owner -1, type galactic::kNoIndex); empty for an unknown planet or queue.
    struct PlanetQueueSlot {
        int32_t pp = -1;
        uint32_t type = 0xFFFFFFFFu;
        bool suspended = false;
    };
    std::vector<PlanetQueueSlot> planet_queue_slot_list(PlanetIndex p, uint32_t queue) const;

    // Free store (legacy docs/re/FIXPASS_GALACTIC.md §1), tests / diagnostics. These act like the player's free-store script:
    //   free_store_move   = FreeStore.Move_Object(unit, planet): false when refused (§1.2); a true return with no
    //                       pending move means the move finished at once (already there, no path, orbit check);
    //   reachable_target  = FindTarget.Reachable_Target(PlayerObject, perception, application, reachability, p
    //                       [, source planet [, max distance]]): -1 for nil, else the planet; draws the synced RNG as the
    //                       Lua call does (at most once); `source` = argument 6 as a planet target (kInvalidPlanet:
    //                       none, so no reachability test, A2L_T03_RE_ANSWERS Q1);
    //   reach_planets     = the level's source-planet list (0x665160 -> reachability flood, cached 10 x FPS frames).
    bool free_store_move(int32_t player, objects::ObjectHandle unit, PlanetIndex dest);
    size_t pending_free_store_moves() const;
    // a1h t07, tests / diagnostics: free_store_supply = the free-store test 0x4d2bd0 a build task of an AllowFreeStoreUnits
    // plan takes its unit from (null = none; the entry's +0x30 owner is not read, A1_READINGS §28.5); free_store_owner =
    // a unit's entry +0x30 (the PotentialPlan handle, -1 = none), set by an accept's reservation (0x6c2b20). Read-only.
    objects::ObjectHandle free_store_supply(int32_t player, uint32_t type) const;
    int32_t free_store_owner(objects::ObjectHandle unit) const;
    // a2m t02, tests / diagnostics: the FleetObject (TF +0x120, a GalacticSim fleet index) of the AI player's live task
    // force named `tf_name` (lowest task-force id first), read as Move_To reads it (re-elected when it is gone or holds
    // no member any more, A2L_T01_RE_ANSWERS Q8.2); galactic::kNoFleet when there is no such task force or no fleet.
    uint32_t task_force_fleet_object(int32_t player, std::string_view tf_name);
    int32_t reachable_target(int32_t player, std::string_view perception, std::string_view application,
                             std::string_view reachability, double probability, PlanetIndex source = kInvalidPlanet,
                             double max_distance = -1.0);
    std::vector<PlanetIndex> reach_planets(int32_t player, int level);

    // ---- AI execution path finder (legacy docs/re/GALACTIC.md §4, ai_path_finder.hpp) ----
    // One AiPathFinder per AI player: created at the context's first service (Execution slot 6: one recompute, then
    // the Q11 stagger with slot = player index and K = players - humans), recomputed by the Execution service when
    // the galactic mode frame (GalacticSim::frame) reaches next (then next = frame + 90, before the free store).
    // Inputs at each recompute: Node_Weight = this world's perception node values, Layer_Z_Adjust of each planet's
    // type, and the Is_Planet_Revealed fog gate (auto-reveal honoured) only for a non-human AI player.
    // path(): Get_Path (Q10) on that player's matrices; a query before creation creates the finder lazily (0x524c10,
    // next = 0). Empty for a non-AI player, an unknown planet or no path; src == dst gives [src, src].
    std::vector<PlanetIndex> path(int32_t player, PlanetIndex from, PlanetIndex to);
    const AiPathFinder* path_finder(int32_t player) const;  // null for non-AI players
    // Lua _FindStageArea(player, planet, tf) (A2K_T02_RE_ANSWERS Q1) at AI level `level` (the TF's goal
    // Reachability; 0 without a TF): the first planet held by the player or an ally in the target's per-target
    // reachability list (ai_stage_flood, cached 10 s per target and level); the target at level 4; kInvalidPlanet
    // (nil) for level > 5, an empty list or a non-AI player.
    PlanetIndex stage_area(int32_t player, PlanetIndex target, int level);
    // The per-target list itself (copy; empty for a non-AI player or level outside 0..5).
    std::vector<PlanetIndex> stage_list(int32_t player, PlanetIndex target, int level);
    // a2m r3: the planet-specific starbase that replaces a generic DUMMY_STAR_BASE team type in a PotentialPlan
    // (0x3f8fd0, A2M_R3_RE_A §1.2; keyed on the planet owner's faction), galactic::kNoIndex for none. Read-only.
    uint32_t starbase_candidate(PlanetIndex planet) const;
    // The same queries for Lua Find_Path / hosts (lives as long as this object), but WITHOUT lazy creation: false for a
    // player whose finder is not created. Attached to this world's own LuaPlayerWorld at construction and to the story
    // world by attach_story_world (detached again on replacement and in the destructor).
    AiPathQuery& path_query();
    // Path finder state (per AI player in index order: created, next, recompute count, matrix digest). Kept out of
    // hash() / "ai.goals" so existing goldens do not move; hosts register it as its own system.
    void hash_paths(StateHasher& h) const;
    void register_path_crc(CrcRegistry& registry, const std::string& name = "ai.paths") const;

    void hash(StateHasher& h) const;
    // N1 save / load (contract: alamo/core/save_file.hpp; layout in galactic_ai_save.cpp). write(): every piece of AI
    // state that hash() / hash_paths() cover and that later frames read (perception, contexts, plans + their Lua VMs,
    // task forces, statuses, PotentialPlans, the build market, free stores, pooled / evaluator VMs, id counters).
    // read(): on a world built from the same data and start()ed for the same session, AFTER the ObjectStore and the
    // GalacticSim were restored (objects are matched by id); all-or-nothing (false leaves this world unchanged).
    // Definitions, host attachments and diagnostics (decision log, script errors, statistics) are not saved.
    void write(ByteWriter& w) const;
    bool read(ByteReader& r);
    // Tests only: false leaves the Lua VMs out of the stream (write() stores empty VM images; read() ignores the images
    // and builds each VM fresh from its script), so the rest of the AI state can be checked on its own. Default true.
    void set_save_lua_state(bool on);
    // Registers "ai.goals" (hash()).
    void register_crc(CrcRegistry& registry, const std::string& name = "ai.goals") const;

    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
};

// DifficultyAdjustments.xml (Data\XML\DifficultyAdjustments.xml): the AI-side fields.
std::vector<GalacticAiDifficulty> load_ai_difficulties(const FileProvider& files);// Per-type AI facts (CategoryMask tokens, Max_Space_Base / Max_Ground_Base, Is_Named_Hero, transports)
// from the typed object database.
std::vector<GalacticAiTypeInfo> make_galactic_ai_type_info(const objects::GameObjectTypes& types);

// a2m r2 / bkx1 t01: goal_quota_players (ai_goals.hpp) over the galaxy's players and faction table.
int32_t goal_quota_players(const galactic::GalacticSim& sim);

}  // namespace alamo::ai
