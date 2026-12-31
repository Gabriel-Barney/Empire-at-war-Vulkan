// A1 stage 2 - the tactical AI mode (land and space) on the A2 framework (legacy docs/re/AI_TACTICAL.md;
// framework legacy docs/re/AI_GALACTIC.md §1). Library alamo_ai_tactical_world (needs engine/lua: alamo_ai_lua).
//
// TacticalAiWorld owns, for one battle: the AI players' per-mode contexts (ai_context.hpp) whose
// GoalModeHooks / ContextModeServices are implemented here, the shared tactical perception (threat grid,
// evaluator handles, leaf cache: tactical_perception.hpp), each player's target slots, free store and
// free-store script, the plan runtime (pooled Lua plan scripts of the mode's plan folder), task forces and
// blocking statuses, and the Lua hosts of both AI binding families (lua::AiScriptHost = A2's plan-generic
// family, lua::AiTacticalScriptHost = the tactical family).
//
// HOST CONTRACT (TacticalAiHost, implemented by the battle host - engine/apps/sim battle_ai.cpp)
//   * update(now, mode_frame) once per frame after the mode tick (the original's T7 PlayerList update; the
//     battle host calls it at the end of its T5 battle hook, T6 is a stub [port]). It first refreshes the
//     PerceptionWorld snapshot through TacticalAiHost::fill (objects in GOM order), then derives the object
//     signals by comparing with the previous snapshot [port: the original raises them at the GOM add hook /
//     destroyed / owner-changed signals; here they are applied at the next AI frame, in GOM order]:
//       added    -> threat grid register (UNIT_AI objects), then per initialised AI player (index order):
//                   unit target appended (target_list.hpp rule) + free-store admission + On_Unit_Added;
//       removed  -> threat grid / perception release, unit targets tombstoned, free store removal;
//       owner    -> threat grid re-owner, free-store re-check;
//     then UNIT_AI service (threat grid service_all), then every AI player's context (player index order).
//   * AI orders are EventData executed DIRECTLY through the world's own CommandPipeline (execute_direct,
//     source AI) whose handler is TacticalAiHost::execute: MoveToPositionFacing (Move_To), Attack
//     (Attack_Target; ref2 = 1 + HardPointType of an ordered hard point, 0 none [port encoding]),
//     PortExtension LuaOrder AttackMove / Guard / MoveTo (Attack_Move, Guard_Target, Explore_Area: the L1
//     object-order path), Reinforce (unit = pool key), Retreat, TacticalBuild. The same pipeline is the AI
//     VMs' ObjectBridge pipeline (object orders of free-store / plan scripts).
//     ONE group order per task force (MOVEMENT §6.3 [H]: a task force's Attack_Move / Move_To builds one
//     parameter block and one coordinator for all its units; AI_TACTICAL §7.3): a task-force Attack_Move / Guard_Target
//     (and their follow re-orders) is one PortExtension LuaOrder whose payload is the 24-byte LuaOrder block (object =
//     the first movable unit) followed by one u32 per further movable unit, task-force list order [port encoding; at
//     most 4096 ids]. The host moves them as one formation.
//     Attack_Move on an object (TACTICAL_COMBAT §2.8): an AttackMove LuaOrder with a target object makes the
//     object the units' formation attack goal (path B: the host locks it as their target once it is in weapon range).
//     The task-force order (not its follow re-orders) sets payload arg bit kTfAttackMoveIssueAttack: the host also
//     issues Order_Attack (ordered 1) to each unit at once (path A); a unit that refuses (non-enemy, stealthed, garrisoned
//     or dead target) is dropped from the move, and when no unit is left the order is rejected (InvalidTarget). An
//     object's own Lua Attack_Move (arg 0) has path B only.
//     space TF.Reinforce (AI_TACTICAL §7.4): the drop point is searched in rings around the target, one
//     attempt per Lua poll of the block status (BlockOnCommand -> status IsFinished), one unit per poll; the host's facts
//     answer space_drop_frame / space_prevention_hit / space_drop_ok (battle_facts.hpp) and the host executes the Reinforce
//     event at the point found.
//   * ref5 t07: everything else the AI reads from the battle comes from TacticalAiHost::facts() (battle_facts.hpp): live
//     reads ask the host's rule at the moment of the read (the AI's own orders change the battle inside a frame); with the
//     AI lane on, think() reads what the host captured at publish.
//   * Everything runs on the sim thread; the only RNG is the session's synced stream (§10 order).
//
// TARGET IDENTITY [port]: each AI player's target list is kept as append-only SLOTS with tombstones; the live
// slots in slot order are exactly the original's erase-in-place vector (appends at the end, removals keep
// order), and a slot index stays valid for the battle (goal targets, AITarget wrappers). AITargetLocation
// ids = (player << 20) | slot.
//
// A2 tactical: slot 10 = Find_Plan_For_Goal (one synced draw) + the tactical PotentialPlan solve (tactical_pp.hpp:
// the land / space marshaller lists on run_pp_solver; a failed solve rejects the candidate). Reservations follow
// A1_READINGS §28.6: the proposal's solve ignores free-store reservations and reserves nothing; at accept in
// Resolve_Category the PP is re-solved honouring them, then its free-store units (entry +0x30), pool entries and pads
// are reserved; every Commit suspends the +0x30 entries and kept goals re-assert them; a plan whose unit another PP
// reserved meanwhile is invalid; a unit a task force releases leaves its PP. The task force's Produce_Force gathers the
// selection (free units join, pool entries become pending reinforcements, pads become Build reservations; nothing is
// bought: AI_GALACTIC_3 §1.11). b0147 (legacy docs/re/BKG1_RE_ANSWERS.md §6 "b0138", §7.3): the PP's TacticalBuild net cost
// is paid at its first reserve (the accept) and held as the plan's escrow; each TF Build / Build_All pad match and each
// accepted skirmish Production draws it down by the base price; plan end refunds the rest (TacticalAiHost::add_credits).
// FIRST-CUT PARTS (legacy docs/PHASE4.md A1 open items): blocking-status
// completion rules (open item 3) are this port's: move = every live unit without a movement goal (A2 tactical: an
// Attack_Move to an object completes when the object dies, units re-ordered only when it moved), attack =
// target dead, guard = never (fails when the guarded object dies), land reinforce / build = at once (space reinforce:
// AI_TACTICAL §7.4 ring search); land slot 9
// reachability source = the zone of the player's first live object; Has_Active_Orders / order locks are
// cleared when the unit is idle (no movement goal, no attack target).
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "alamo/ai/ai_definitions.hpp"
#include "alamo/ai/ai_plans.hpp"
#include "alamo/ai/tactical/applies.hpp"
#include "alamo/ai/tactical/battle_facts.hpp"  // ref5 t07
#include "alamo/ai/tactical/damage_tracking.hpp"
#include "alamo/ai/tactical/free_store.hpp"
#include "alamo/ai/tactical/perception_world.hpp"
#include "alamo/ai/tactical/tactical_pp.hpp"  // TacticalPpPick (reinforce_join_pp)
#include "alamo/commands/command.hpp"
#include "alamo/commands/events.hpp"
#include "alamo/ai/latency_job.hpp"  // OPT2 t02
#include "alamo/core/parallel.hpp"  // lua_gc_pf
#include "alamo/galactic/cadence.hpp"
#include "alamo/lua/players.hpp"
#include "alamo/objects/object_store.hpp"

namespace alamo {
class FileProvider;
class GameRandom;
class CrcRegistry;
class StateHasher;
class ByteWriter;
class ByteReader;
}  // namespace alamo
namespace alamo::objects {
class EnumConverter;
class GameObjectTypes;
}
namespace alamo::galactic {
class ContrastTable;
}
namespace alamo::lua {
class ObjectBridge;
class GlobalValueStore;  // Int-final
struct AiGlobalValue;     // ai_bridge.hpp (sp3: TacticalAiWorld::GlobalWrite)
enum class PreventAiResult : uint8_t;  // object_bridge.hpp
}  // namespace alamo::lua

namespace alamo::ai {
class EquationSet;
class AiContext;
class PlanPrebuild;  // ai_lua_runtime.hpp
}  // namespace alamo::ai

namespace alamo::ai::tactical {

// Per-object facts the AI needs beyond PerceptionObject (same index as PerceptionWorld::objects).
struct TacticalAiObject {
    objects::ObjectHandle handle;
    TargetObjectInfo target;              // id, dead flags, evaluator flags (target_list.hpp)
    UnitAppliesInfo applies;              // behaviours / fog flags; has_owner + owner_allied are set per AI player
    FreeStoreObjectInfo free_store;       // admission facts; owned_by_player is set per AI player
    std::vector<int32_t> team_members;    // TEAM container: member ids (FindDeadlyEnemy)
    bool moving = false;                  // has a movement goal
    int32_t attack_target = -1;           // object id it is attacking (ordered or automatic), -1 none
    bool damage_tracking = false;         // DAMAGE_TRACKING (FindDeadlyEnemy radius form)
    // the target test 0x5680b0 (A1_READINGS §33.2.1): a TEAM container or a type with both
    // Collidable_By_Projectile_Living and Is_Valid_Target; not garrisoned / hidden (+0x3a7), not dead, not carried in a
    // transport, not in a hero clash (+0x3b4, `hero_clash`), and no SPECIAL_WEAPON unless it is a DUMMY_STAR_BASE.
    bool valid_target = true;
    bool hero_clash = false;  // obj +0x3b4 (the combat flag kUnitHeroClash; skipped by free store Setup A)
    // has TACTICAL_BUILD_OBJECTS and its pad holds a finished (0x42e3b0) or UC (0x42e3d0) object; skipped by free
    // store Setup A (0x7287a0 test 11).
    bool pad_occupied = false;
    // UnitAI data-pack re-projection stamp (+0x20, A1_READINGS §14): UnitAiStamps::reprojection_check drawn by the host
    // when the UNIT_AI object was created (draw_unit_ai_stamps). Every host draws it; the default 0 (a stamp at or
    // before the first service) makes the first check run at the object's first service, as a drawn stamp does.
    int32_t reprojection_stamp = 0;
    // mcx6 t06 (legacy docs/re/LUA_API.md "Task force: Enable_Attack_Positioning and Release_Reinforcements"): the UnitAI data pack's
    // attack-positioning stamp (+0x34, UnitAiStamps::second as the host drew it at creation; the world takes its own copy
    // when a task force first sets the object's flag), and the unit formation's attack target (0x41a2e0): object id (-1
    // none; a TEAM container: its first member's, ascending id), the aimed point (the target's position, or the named hard
    // point's world position) and the target's 2-D extent (0x3982b0). Not saved: every fill() sets them again before the
    // attack-positioning step reads them.
    int32_t attack_position_stamp = 0;
    int32_t formation_target = -1;
    Vec3f formation_target_point;
    float formation_target_extent = 0.0f;
};

// payload arg bit of a task-force AttackMove LuaOrder: issue Order_Attack per unit (HOST CONTRACT above).
inline constexpr uint32_t kTfAttackMoveIssueAttack = 1u;

class TacticalAiHost {
public:
    virtual ~TacticalAiHost() = default;
    // The snapshot of this AI frame (objects in GOM order) + the per-object facts (same order).
    virtual void fill(PerceptionWorld& world, std::vector<TacticalAiObject>& objects) = 0;
    // The signals the battle raised since the last AI frame (FrameEvents), for the lists in `kinds` (FrameEvents::Kind
    // bits; the others are left as they are). Each list is taken once per AI frame: the lane-off world takes each one right
    // before it handles it (a task-force event handler may give orders in between), the AI lane all of them at publish().
    // Default: none.
    virtual void frame_events(uint32_t kinds, FrameEvents& out) {
        if (kinds & FrameEvents::kOpportunity) out.opportunity.clear();
        if (kinds & FrameEvents::kAttackStates) out.attack_states.clear();
        if (kinds & FrameEvents::kDamaged) out.damaged.clear();
        if (kinds & FrameEvents::kAbilityFinished) out.ability_finished.clear();
        if (kinds & FrameEvents::kAbilityAvailability) out.ability_availability.clear();
        if (kinds & FrameEvents::kUnloaded) out.unloaded.clear();
        if (kinds & FrameEvents::kProduced) out.produced.clear();
        if (kinds & FrameEvents::kWeaponsOnline) out.weapons_online.clear();
    }
    // Direct execution of one AI order (the AI pipeline's handler). The host sets facts().order_refused for it.
    virtual commands::RejectReason execute(uint8_t player, const commands::EventData& ev) = 0;
    // everything else the AI reads from the battle (battle_facts.hpp: one rule per fact family, read live, or
    // from the capture while the AI lane thinks). Owned by the host; outlives the world.
    virtual BattleFacts& facts() = 0;

    // ---- the AI's writes beyond orders ----
    // MagicPlan HIJACK_UNIT, tactical with a parent galactic mode (AI_GALACTIC_3 §4.3 steps 1-5): spawn `type`
    // (PerceptionWorld type index) for `player` at the battle planet in the galactic store (steal = MagicPlanStealing or a
    // named hero: the player's first galactic object of the type elsewhere is killed silently; pending respawns of the
    // type cancelled), launch + form a fleet for a surface unit (fails when blockaded), take the fleet's first member, put
    // it in the player's galactic free store and append it to the battle's reinforcement record. Returns the new pool
    // entry (key = the Reinforce event's unit field), or an entry with key < 0 = FAILED (Production_Failed). No RNG.
    // Default: always fails (no parent galactic mode / host without the hook).
    virtual TacticalReinforcement hijack_unit(int32_t /*player*/, int32_t /*type*/, bool /*steal*/) { return {}; }
    // Active_By_Default re-apply (TACTICAL_GAPS §1.2, corrected by A1_READINGS §28.8 [H]): called with the
    // PerceptionObject id of a unit of `player`
    //   * OrderLockDone - the free store's signal 10/11 handler (AIFreeStoreClass vf1 0x4d4aa0) for a unit a script
    //     locked with Lock_Current_Orders: its order finished [port: the unit went idle]. The AI has already released
    //     the lock (0x3a8e50(obj, 0) on the script's share: orders_locked cleared); the host applies
    //     AbilitySystem::apply_active_by_default(id, frame) unconditionally. Free-store admission itself does not call.
    //   * TaskForce - a task force releases the unit (TaskForceClass vf49 0x5ff610), after it went back to the free store
    //     or was refused. The host applies Active_By_Default unless the unit's movement is locked (0x39ad40: the
    //     ability share of obj +0x3a8, a script lock, a suspended locomotor [port: HUNT active stands in for the
    //     locomotor term]). No lock is released on this path.
    // Called during the AI update. Default: nothing.
    enum class UnitRelease : uint8_t { OrderLockDone, TaskForce };
    virtual void unit_released(int32_t /*player*/, int32_t /*object_id*/, UnitRelease /*path*/) {}
    // a1k t01 (A1_READINGS §39.2): a live unit left a task force (TaskForceClass vf49 0x5ff610: Release_Unit /
    // Release_Forces, plan end, owner change). The original writes the unit's (and each hard point's) type values back
    // into its targeting data: priority set = Targeting_Priority_Set (TD +0x160 := type +0x520), stickiness threshold
    // = Targeting_Stickiness_Time_Threshold (TD +0x158 := type +0x528), so a task force's Set_Targeting_Priorities
    // (SetClassPriorities) lasts only while the unit is a member. Unconditional (no movement-lock test). Called during
    // the AI update, before unit_released. Default: nothing.
    virtual void unit_left_task_force(int32_t /*object_id*/) {}
    // b0147 (legacy docs/re/BKG1_RE_ANSWERS.md §6 "b0138"): the tactical plan escrow's credit moves through Add_Credits
    // 0x27f370 (notify 1): -net at the plan accept 0x6c2d60, +the remaining escrow at plan end 0x5f6a50. The host applies
    // them to the player's account as its other battle credit changes (a positive amount for an AI player x its
    // Credit_Multiplier). Called during the AI update. Default: nothing.
    virtual void add_credits(int32_t /*player*/, float /*amount*/) {}
    using ProductionCompleted = ::alamo::ai::tactical::ProductionCompleted;
};

// frames from a proposal slice to the apply of its PotentialPlan solves (TacticalAiConfig::pp_latency).
inline constexpr uint32_t kDefaultPpLatency = 1;
inline constexpr uint32_t kDefaultAiLaneLatency = 2;  // k_ai (SIM_PARALLEL_DESIGN 5.1 "Why k_ai = 2")

struct TacticalAiPlayerConfig {
    int32_t player = -1;
    std::string ai_type;     // AIPlayerType ("BasicEmpire")
    int32_t difficulty = 1;  // 0 Easy, 1 Normal, 2 Hard
};

struct TacticalAiDifficulty {  // DifficultyAdjustments fields of the tactical AI (§4.5)
    std::string name;
    float land_goal_sleep = 0.0f, space_goal_sleep = 0.0f;   // *_AI_Goal_Cycle_Sleep_Duration (s)
    float land_contrast = 1.0f, space_contrast = 1.0f;       // *_AI_Contrast_Multiplier
    // Land_Build_Time_Multiplier (+0x30) / Space_Build_Time_Multiplier (+0x2C), the AllowedTime base's multiplier
    // (tactical_build_time_multiplier). Vanilla Easy 1.5, Normal 1.0, Hard 0.9 (AI_TACTICAL §4.5).
    float land_build_time = 1.0f, space_build_time = 1.0f;
};

struct TacticalAiConfig {
    TacticalMode mode = TacticalMode::Land;
    std::vector<TacticalAiPlayerConfig> players;
    std::vector<TacticalAiDifficulty> difficulties;
    std::vector<lua::LuaPlayerSetup> lua_players;   // players of the Lua player world (PlayerObject, ...)
    // skai t12 (AI_GALACTIC §1.3 [H]): N of the goal quota's cap (int)(20 / max(1, N - H) + 0.5) is the whole PlayerList
    // (session players, then one player per faction that has none), not the battle's players. Retail land skirmish:
    // 7 players, one human -> cap 3, a proposal pass of about 430 frames on Utapau (SKAI_T06_LAND_RUNS §7).
    // 0 = the perception world's players [port: hosts without a faction table].
    int32_t player_list_size = 0;
    int32_t attacker = -1, defender = -1;           // conflict record (opponent preference, §1.2)
    bool campaign = false;                          // galactic parent (campaign battle)
    TacticalAiConstants constants;
    Rect2 map;                                      // playable box: the threat grid (and the region grid if no region_map)
    // Space region grid bounds (A1_READINGS §8 [H]: mode vf65 = the space CAMERA box, .ted 0x103 minis 07/08; default the
    // playable box shrunk by 400 in X and Y). Empty (all 0) = use `map`.
    Rect2 region_map;
    std::vector<HintZone> zones;                    // land hint zones
    std::vector<std::string> plan_files;            // load order (the mode's plan folder)
    bool log_decisions = true;
    uint32_t game_seed = 0;                         // A2 tactical: session seed (perception '#' reseed, AI_GALACTIC_3 §7.3)
    // fan-out for the per-update scheduled Lua collections of this world's VMs (lua/gc_schedule.hpp); OPT3
    // t09: also for load_plans (one job per plan file). Any value gives identical results.
    ParallelFor lua_gc_pf = serial_for;
    // the land path finders' cadence recomputes (Execution, 90 frames) run on `background` (latency_job.hpp;
    // empty = inline at the kick, same results) and are applied `path_latency` mode frames after the kick (0 = the
    // original timing).
    uint32_t path_latency = galactic::kDefaultAllPairsLatency;
    BackgroundStart background;
    // per-player planning phases (AiContext::set_stagger); false = the original timing. bkx1 t01 (Gabriel
    // 2026-11-12): off by default, as galactic (AI_GALACTIC 1.3); alamo_headless --ai-stagger keeps it as a benchmark knob.
    bool stagger = false;
    // bkx1 t01 (BKX1_CADENCE_RE §2 [H]): N - H of the goal quota's cap, N = the global PlayerList (the session
    // players plus one per faction no player has; a campaign battle: the campaign's list), H = the active humans. The
    // host computes it (BattleAi); -1 = count the perception players.
    int32_t quota_players = -1;
    // bkx1 t01 (BKX1_CADENCE_RE §1 / §3 [H]): the battle goal systems run the galactic cadence (GoalSystemConfig::
    // retail_cadence: seeded first quota, slice ends at the quota). false = the earlier [port] cadence (no host or
    // tactical test sets it since tst2 t05; GoalSystemConfig's own tests cover both).
    bool retail_cadence = true;
    // fan-out for the goal candidates' perception values (ai_goals.hpp batched values); any value gives
    // identical results.
    ParallelFor pf = serial_for;
    // slot 10 as a batched accept (ai_goals.hpp): the plan pick and the PotentialPlan solve of each candidate
    // draw from the candidate's own RNG stream (seeded by session seed, frame, player, goal source and target) instead
    // of the synced stream; the slice's solves run on `pf` (pp_latency 0) or as one job on `background`, applied
    // pp_latency frames after the slice. false = the original synced draws in proposal order (pp_latency unused).
    bool pp_streams = true;
    uint32_t pp_latency = kDefaultPpLatency;
    // sp3 (docs/SIMULATION.md "AI lane cycle", "AI lane boundary rules"): the AI lane. On, the world's own draws (goals, plan picks, FindTarget,
    // Script_ evaluators, Guard / "Random" hard point, Most_Defended, the AI Lua VMs' GameRandom) come from an AI-owned
    // GameRandom seeded from game_seed (ai_lane_seeds) and saved with the world, not from the session's streams; k_ai is the
    // number of ticks between an AI update and the apply of its command batch (saved per world, a load keeps the saved
    // value). Off = today's behaviour; a world saved with the lane on loads only into a world with it on, and vice versa.
    bool ai_lane = false;
    uint32_t k_ai = kDefaultAiLaneLatency;
    // opt-in (--ai-amortize): deterministically time-slice large FreeStore On_Unit_Service and multi-plan
    // bursts across consecutive ticks and stagger AI service clocks so goal/plan/execution spikes don't stack.
    bool amortize_ai = false;
    // skai t15 (SKAI_T15_PLAN_RETEST): the running-plan contrast re-test 0x6c47c0 step 2 at every commit (plan_invalid) and
    // on Resolve_Category's old-candidate path. Retail runs it (the hook runs of 2026-11-16 saw it end 11 of 73 land
    // Destroy_Structure plans). On by default since skai t18 (Gabriel, 2026-11-16, docs/SIMULATION.md "Running-plan re-test"); off = the pre-t18 port.
    bool plan_retest = true;
    // skai t22 (SKAI_T22_SPACE_AI_RE Part 5 [H]): per mode, whether a Produce_Force hand-over keeps the unit on the free
    // store as an entry reserved by its PotentialPlan (retail's tactical stores, +0x48 = 0: land and space alike). On, a
    // task-force member's reservation is suspended at each Commit start and re-asserted when its goal is kept, so a goal
    // accepted earlier in the Commit can take it and the member's plan fails the stolen test 0x6c45e0. Off = the port
    // before skai t22 (the unit leaves the store, its reservation is released). On in both modes (land since skai t15,
    // 2026-11-16, with its land goldens).
    bool keep_members_on_free_store_space = true;
    bool keep_members_on_free_store_land = true;
    bool keep_members_on_free_store(TacticalMode m) const {
        return m == TacticalMode::Land ? keep_members_on_free_store_land : keep_members_on_free_store_space;
    }
};
// the AI-owned stream's (synced, free) seeds of an AI-lane world (splitmix64 of the session seed and a lane salt).
std::pair<uint32_t, uint32_t> ai_lane_seeds(uint32_t game_seed);

struct TacticalAiDecision {
    int64_t frame = 0;
    int32_t player = -1;
    std::string text;
};

// the GameObjectCategoryType name -> mask resolver of a tactical AI world (perception parameters, PotentialPlan
// team specs and RequiredCategories): the loaded types' converter (Data\XML\Enum\GameObjectCategoryType.xml, which mods
// such as Thrawn's Revenge redefine; the objects' CategoryMask bits come from the same converter); no types -> the
// objects module's built-in vanilla table. 0 for an unknown name.
std::function<uint64_t(std::string_view)> tactical_category_resolver(const objects::GameObjectTypes* types);
// the space-layer categories of the PotentialPlan records (rec+0x90 space / +0x91 ground) over the loaded
// converter [port: the specs leave the rule open]: every single-bit entry below INFANTRY's value except TRANSPORT
// (the converter's ship-class block: FIGHTER..SUPER in vanilla, FIGHTER..SUPERCAPITAL with GUNSHIP in Thrawn's
// Revenge), plus SPACEHERO. Vanilla gives the stock set (Fighter|Bomber|Corvette|Frigate|Capital|Super|SpaceHero).
// 0 (= the stock names through TacticalPpInput::category_mask) without types, an invalid converter or no INFANTRY.
uint64_t tactical_space_categories(const objects::GameObjectTypes* types);
uint64_t tactical_space_categories(const objects::EnumConverter& categories);

class TacticalAiWorld {
public:
    TacticalAiWorld(objects::ObjectStore& store, const objects::GameObjectTypes* types, const FileProvider* files,
                    GameRandom& rng, const AiDefinitions& defs, const EquationSet& equations, TacticalAiHost& host,
                    TacticalAiConfig cfg);
    ~TacticalAiWorld();
    TacticalAiWorld(const TacticalAiWorld&) = delete;
    TacticalAiWorld& operator=(const TacticalAiWorld&) = delete;

    // The ObjectBridge attached to every AI VM (pipeline = the AI pipeline). The host fills its hooks
    // (abilities, objects_in_range, is_enemy, ...) before start().
    lua::ObjectBridge& object_bridge();
    const lua::ObjectBridge& object_bridge() const;
    lua::LuaPlayerWorld& player_world();
    // Object scripts can query a tactical target for any player, including the human owner.
    bool evaluate_object(std::string_view name, int32_t player, objects::ObjectHandle object, double& value);
    // aitac t01 (SIM_PARALLEL_DESIGN 11.5; AI_GALACTIC 1.2 / 1.5, MCX8_BINDINGS_PLAYERS_STORY GiveDesireBonus): the story
    // session's LuaPlayerWorld (StorySession::player_world()). Each AI frame its Suspend_AI switch pauses this AI too (the
    // one TheAI master byte), and its GiveDesireBonus / Purge_Goals requests for a player with a tactical AI go to that
    // player's tactical context (the context of the current mode); requests for other players are dropped, as retail
    // finds no context for them. The galactic AI leaves the story world alone while a battle is on top
    // (GalacticAiWorld::update_player). [port] Not attached with the AI lane on (the story VMs write the world on the
    // critical lane). Null detaches; the world must outlive this object or be detached first.
    void attach_story_world(lua::LuaPlayerWorld* world);
    // Int-final: the session-wide GlobalValue table (L1_S4_REMAINING §1.5) for GlobalValue.Get / Set of every AI VM;
    // null (default) = the world's own map (hashed in its CRC section). Hosted battles attach SimHost::global_values().
    void set_global_values(lua::GlobalValueStore* store);
    // sp3 slice 4e (part 3): with the lane on, the AI's GlobalValue.Get / Set use a private copy of the session table,
    // rebuilt at each publish() (and at start()) as the table plus `overlay` - the AI's own writes not applied yet, in
    // issue order (the host passes them before publish). A Set changes the copy and is handed out by
    // take_lane_global_writes() (in issue order) for the host to apply to the session table at the due tick.
    using GlobalWrite = std::pair<std::string, lua::AiGlobalValue>;
    void set_lane_global_overlay(std::vector<GlobalWrite> overlay);
    std::vector<GlobalWrite> take_lane_global_writes();

    // Loads the plan scripts (cfg.plan_files). False when none loaded. With `ahead` (prebuild_plans, started for this
    // world's store, types, files, rng, campaign flag, definitions and plan files), its VMs are taken over instead of
    // built here when it qualifies (PlanScriptRuntime::load(PlanPrebuild&, ...)); the result is the same either way.
    bool load_plans(std::vector<std::string>* diagnostics = nullptr, PlanPrebuild* ahead = nullptr);
    // #109 (opt3f t01): starts building the plan VMs of a world that does not exist yet, on `background` jobs (one per
    // plan file), for load_plans(diag, ahead). The arguments are the ones the world will be constructed with (store,
    // types, files, rng; TacticalAiConfig::campaign and plan_files); `files` and `defs` must outlive the result. The
    // host battle starts it when the battle is pushed, so the Lua parse runs while the battle is set up.
    static std::unique_ptr<PlanPrebuild> prebuild_plans(objects::ObjectStore& store, const objects::GameObjectTypes* types,
                                                        const FileProvider& files, GameRandom& rng, bool campaign,
                                                        const AiDefinitions& defs, std::vector<std::string> plan_files,
                                                        const BackgroundStart& background);
    // Creates the AI players' contexts and free-store VMs. False when no AI player could be created.
    bool start(std::vector<std::string>* diagnostics = nullptr);
    // One AI frame (see the header comment). `now` = global frame (service clocks), `mode_frame` = F.
    void update(int64_t now, uint32_t mode_frame);
    // sp3 t02 (AI lane, docs/SIMULATION.md "AI lane cycle"): update() split at the lane boundary, used with ai_lane on (there
    // update() = publish() + think()). publish() runs on the critical lane at the end of tick N: the host's fill
    // (PerceptionWorld + facts), this tick's host event lists (opportunity targets, attack states, ability ends, landings,
    // production) and the snapshot store - a copy of the battle store taken now, which the world and its Lua VMs read
    // (and, until t05 turns them into commands, the Lua bindings that create objects write) with the lane on. think() runs
    // the rest of update() from those inputs. Lane off: unused, update() is unchanged.
    void publish(int64_t now, uint32_t mode_frame);
    void think();
    // #636 (lua_vm.hpp "Threading"): every Lua VM of this world - the free stores, the running plans', the evaluators and
    // the plan pools (pristine VMs included) - is owned by the calling thread from now on. The AI lane's thread claims
    // them before think(); the joining thread takes them back at every join (BattleAi::lane_join: the collect, a save,
    // a load, the end of the battle, a host's lane_sync).
    void claim_scripts();
    // Battle end (slot 7 / context teardown): every running plan ends (released by the goal system).
    void end_battle();
    // closes every Lua VM of this world (running plans, free stores, evaluators, plan pools) instead of one by
    // one in the destructor: their finalizers run here (lua::prepare_detached_close), then the VMs, which now only hold
    // memory, are freed as one job on cfg.background; without one, through cfg.lua_gc_pf before this returns. Returns
    // the job's wait function (empty when nothing is left running): call it before the job system goes away. Call
    // after end_battle(), right before destroying the world: no script may run afterwards. Owner thread of the VMs.
    std::function<void()> release_scripts();
    // S7 t26 (AI_TACTICAL §7.3.3 item 2) - object signal 0xb "a new order replaces this unit's order", raised by the host
    // when it executes an order on `object_id` (A1_READINGS §33.3: task-force movement collectors, unit Move_To /
    // Attack_Move, MoveToObject, attack orders, ...): the Activate_Ability blocks waiting on the unit (or its team
    // container) end - the object bridge's GameObjectWrapper blocks and the task-force AbilityBlockStatus counts. No plan
    // event. Call at the moment the order executes (a block created after it must not see it).
    void order_replaced(int32_t object_id);
    // FOW hook (legacy docs/re/FOG_OF_WAR.md: a FOW cell of `player` reached state 0): threat-grid refog at the cell
    // centre (AI_TACTICAL_PERCEPTION §4). Fog itself is the FOW system's; perception reads it through the
    // PerceptionWorld object_fogged / point_fogged callbacks the host fills (absent = never fogged).
    void refog(int32_t player, float x, float y);

    // q6 (OBJECT_SCRIPTS §10.1): Lua Prevent_AI_Usage on object `id` owned by `owner`, no object flag. true: out of the
    // owner's free store (nothing when it is not there, e.g. in a task force); false: the normal admission (AI_TACTICAL
    // §5.1, the TF-release path: no On_Unit_Added). Not sticky: a later admission path puts the object back. [port] the
    // original admits an object at its creation, before its script runs; an object this world has not perceived yet is
    // therefore skipped once by its first admission instead. NoAiPlayer: the owner has no tactical AI here (a human, a
    // neutral player); NoFreeStore: its AI has not had its first service.
    lua::PreventAiResult prevent_ai_usage(int32_t id, int32_t owner, bool on);

    // skm2 t01 (SKIRMISH_SETUP 1.1: Set_Difficulty 0x4b0dc0 from the Gameplay options Accept): the AI player keeps its state
    // and takes `difficulty`'s (0 Easy, 1 Normal, 2 Hard) Land_ / Space_ contrast multiplier, goal-cycle sleep and build
    // time multiplier (this battle's mode) from now on. False without an AI for the player or when it already has that
    // difficulty. Serial, between updates.
    bool set_difficulty(int32_t player, int32_t difficulty);

    // ---- inspection ----
    bool is_ai_player(int32_t player) const;
    // skm1 t04 (SKIRMISH_SETUP 0x496f00, AI_TACTICAL §4.5): the AI player's Land_ / Space_Build_Time_Multiplier of its
    // difficulty adjustment (this battle's mode); 1.0 for a player without a tactical AI.
    float build_time_multiplier(int32_t player) const;
    // the AI player's difficulty 0 Easy / 1 Normal / 2 Hard (AIPlayer +0x58); -1 without a tactical AI here.
    int32_t difficulty(int32_t player) const;
    int32_t opponent(int32_t player) const;
    const AiContext* context(int32_t player) const;
    size_t free_store_size(int32_t player) const;
    size_t live_targets(int32_t player) const;
    // background land path recomputes in flight (save tests: --save-when scheduled).
    size_t background_jobs_in_flight() const;
    size_t running_plans() const;
    const std::vector<TacticalAiDecision>& decision_log() const;
    std::vector<std::string> lua_errors() const;
    uint64_t orders_issued() const;
    bool ai_lane() const;    // TacticalAiConfig::ai_lane
    // the store the world reads - the snapshot store with the lane on (as of the last publish()), else the battle's.
    const objects::ObjectStore& view_store() const;
    uint32_t k_ai() const;   // TacticalAiConfig::k_ai (a load keeps the saved value)
    // the space TF.Reinforce occupancy sweep (TacticalAiConstants::space_reinforcement_collision_check_distance),
    // which a host's lane Reinforce apply passes to space_drop_ok.
    float space_reinforcement_sweep() const;
    uint64_t orders_rejected() const;
    // Results left on the AI pipeline's event bus: 0 after every update().
    size_t pending_order_results() const;
    const std::map<std::string, uint32_t>& stats() const;  // port diagnostics (never hashed)
    const PlanLibrary& plans() const;
    const PerceptionWorld& world() const;
    // Threat-grid point danger for `player` at (x, y) (0x653ff0; REMAINING_GAPS §4.2 movement threat mode). Const;
    // safe between AI ticks (the battle's movement planning).
    float point_danger(int32_t player, float x, float y) const;
    // #633 (AI lane): the threat grid's danger layers for a published copy (TacticalPerceptionGrid::danger_layers) and
    // point danger answered from such a copy; the answer prevent_ai_usage gives for an object of `player` (NoAiPlayer,
    // NoFreeStore or Done). Serial, between jobs.
    void danger_layers(std::vector<std::pair<uint32_t, float>>& out) const;
    float point_danger_from(std::span<const std::pair<uint32_t, float>> layers, int32_t player, float x, float y) const;
    lua::PreventAiResult prevent_ai_answer(int32_t player) const;
    // #634 (AI lane): the object ids whose attack-positioning flag is set, ascending (attack_positioning of a copy).
    void attack_positioning_ids(std::vector<int32_t>& out) const;
    // the UnitAI attack-positioning flag (data pack +0x38) of object `object_id`, set by a land task force's
    // Enable_Attack_Positioning (legacy docs/re/LUA_API.md). The formation re-path veto 0x4f5780 reads it (BattleAi::follow_service).
    bool attack_positioning(int32_t object_id) const;
    // q6 land end (diagnostics only, never hashed): the value of perception equation `equation` for AI player `player`
    // with Variable_Target = that player's live unit target of object `target_object` (-1: no target), on the last
    // update's PerceptionWorld. The leaf cache is read, never written (LeafCacheReadOnly); no RNG (an equation that
    // reaches a Script_ evaluator fails). False when the equation is unknown or fails, or the target has no live slot.
    bool diagnostic_value(int32_t player, std::string_view equation, int32_t target_object, double& out) const;
    // q6 land end (diagnostics only): who holds `player`'s mobile units - the free store (reserved ones counted), each
    // running plan's task forces (plan name, target, units), and the mobile units held by neither (by type).
    std::string diagnostic_holdings(int32_t player) const;
    // #441 (diagnostics only, never hashed): who holds unit `object_id` (or, failing that, its team container) now -
    // "plan <name> block <kind>[-object|-position] open|finished" (the task force's newest block), "free store" or "none".
    std::string diagnostic_unit_owner(int32_t object_id) const;

    void hash(StateHasher& h) const;
    void register_crc(CrcRegistry& registry, const std::string& name = "ai.tactical") const;

    // ---- N1 save / load (contract: alamo/core/save_file.hpp; the battle host's AI chunk) ----
    // write(): u32 version (3: the facts carry the six space free-store facts and the re-projection stamp); the shape (AI player pattern, plan
    // library size, plan runtime size, mode: checked against the reader's rebuilt session); now, mode frame, current plan, the plan / task-force / status /
    // PotentialPlan id counters, orders / rejected; the enable gate; the PerceptionWorld of the last update
    // (PerceptionWorld::write: types by count + digest only) and the per-object facts (handles as value + id) and the
    // previous snapshot's (id, owner) list; the shared perception (threat grid, evaluator targets, leaf cache:
    // length-prefixed); the AI's LuaPlayerWorld and ObjectBridge; the GlobalValue map; the '#' reseed name CRCs; per AI
    // player (index order) the target list + slots, AiContext, free store + schedule, free-store VM, pending desire
    // bonuses, the home-zone cache and the land path finder (cadence + node costs; matrices rebuilt and checked); the
    // plans with their Lua VMs; task forces (units as value + id); blocking statuses; PotentialPlans and the three
    // reservation maps; opportunity-fire subscriptions (non-empty lists); the plan runtime's pools (a still-pristine VM
    // by digest) and created counter; the Script_ evaluator VMs and missing names; then the later blocks (attack
    // positioning, escrow, and the #911 script block: Prevent_AI_Usage ids not perceived yet, each AI player's
    // Set_Difficulty level, whose DifficultyAdjustments values the load sets again), then each AI player's free-store
    // and plan service snapshots (ordered IDs, cursor, batch size). Lua VMs are length-prefixed
    // LuaVm::write images (a VM whose state cannot be saved makes the save unreadable: LuaVm::save_error()).
    // NOT SAVED: definitions, equations, plan library, config, the land zone graph (rebuilt by the constructor), the
    // equation-name cache, host wiring (pipeline handler, callbacks, attached GlobalValue store) and the AI pipeline's
    // event bus (never read, emptied at the end of every update()), the decision log, Lua error lists and stats (diagnostics).
    // read(): into a world rebuilt like the writer's (constructor, load_plans(), start(); before or after updates) and
    // after the ObjectStore was restored (handles are resolved by id). All-or-nothing: false and unchanged on bad
    // data or another shape. Reads its own fields only (the owner checks done()).
    void write(ByteWriter& w) const;
    bool read(ByteReader& r);
    // N1 stage 2: the host calls relink() after read, once every other battle system is restored (before the next
    // update()). When the reader's PerceptionWorld had no types yet (no update since start()), relink() calls
    // TacticalAiHost::fill once on a scratch world, checks its types against the saved count / digest, takes them
    // and installs the host callbacks (fog, hard points, ...) the scratch fill set. False = the host's types differ
    // from the writer's (the load must be abandoned). Nothing to do (true) otherwise.
    bool relink();

    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
};

// land TF.Reinforce placement (0x6eaf60, A1_READINGS §30.7 [H]).
// Ranks one reinforcement point for reinforce_points: false drops it, otherwise `key` (lower first; float, as the
// original's multimap key).
using ReinforcePointRank = std::function<bool(const Vec3f& point, float& key)>;

// One allied reinforcement point in landing order.
struct ReinforcePoint {
    Vec3f position;
    float radius = 0.0f;  // the type's Reinforcement_Enabling_Radius (+0x1e20)
    float key = 0.0f;     // sort key (lower first)
};

// The candidate points of a land TF.Reinforce towards `dest` (§30.7 steps 1-3): the own / allied live objects with an
// enabling radius > 0, in snapshot (GOM = land store list) order; `rank` drops and keys them (A1_READINGS §25.3 / §30.7:
// a point whose zone is outside the destination's flood set is dropped, otherwise key = the slot-7 path cost from its zone
// (a failed path = 1e18, kept and sorted last); without a region on either side the 2-D distance). Without `rank` the
// key is the 2-D distance sqrtf(dx² + dy²) to `dest`. Sorted ascending by key, stable (equal keys keep snapshot order).
// `facts` has the same order as `w.objects`. No RNG.
std::vector<ReinforcePoint> reinforce_points(const PerceptionWorld& w, const std::vector<TacticalAiObject>& facts, int32_t player,
                                             const Vec3f& dest, const ReinforcePointRank& rank = {});

// The landing spots around one point, in try order (§30.7 step 4): θ = 0, then θ += 0.7853982f (float) while
// θ < 6.2831855f; spot = (px + (r/2)·cos θ, py + (r/2)·sin θ, pz) in float (cos / sin: dmath, identical on every
// compiler). The float accumulation reaches 6.283185 < 6.2831855 after eight steps, so the loop yields NINE spots, the
// ninth at θ ≈ 2π (≈ the first spot) [H loop bounds; the ninth spot follows from them].
std::vector<Vec3f> reinforce_ring(const ReinforcePoint& point);

// Lands the pending units on the ring spots of `points` (§30.7 steps 4-5). For each point in order, for each of its
// spots: stop when no unit is left or the remaining population `remaining` (the cap read once; +inf = no cap) is < 1;
// else `land` the LAST pending unit at the spot. On success the unit is removed from `pending` and its population taken
// off `remaining`; then trailing units that are null (`is_null`) or do not fit (population > remaining) are popped
// (null ones removed from `pending`, non-fitting ones kept there for a later Reinforce; either clears "all placed").
// A failed spot goes on to the next spot with the same unit. [port: the trailing pop also runs once before the first
// spot, so a non-fitting last unit, which the host would refuse at every spot, does not block the others.]
// Returns true only when every unit was placed and none was popped unplaced.
using ReinforceLand = std::function<bool(const TacticalReinforcement& unit, const Vec3f& spot)>;
using ReinforceIsNull = std::function<bool(const TacticalReinforcement& unit)>;
bool reinforce_place(const std::vector<ReinforcePoint>& points, std::vector<TacticalReinforcement>& pending, float remaining,
                     const ReinforceIsNull& is_null, const ReinforceLand& land);

// 0x6bf3d0 (PP, unit) (A1_READINGS §28.4): a unit delivered by a land TF.Reinforce joins the plan's
// PotentialPlan unit list PP+0x108 (the FreeStore picks): it fills the first "null" slot of its type (a pick of another
// source, i.e. not a free-store unit, with the same type: it becomes a FreeStore pick of `unit`, keeping its task force /
// team) or is appended as a FreeStore pick of task force `tf`. Returns true when a null slot was filled; `filled` (if
// given) receives that slot's previous pick, whose pool / pad reservation the caller releases. The entry +0x30 = PP
// part is the caller's (the free store's reserve).
bool reinforce_join_pp(std::vector<TacticalPpPick>& picks, int32_t unit, int32_t type, int32_t tf, TacticalPpPick* filled = nullptr);

// DifficultyAdjustments.xml: the tactical fields.
std::vector<TacticalAiDifficulty> load_tactical_ai_difficulties(const FileProvider& files);

// the AllowedTime base of a tactical goal with a PotentialPlan (0x692860 -> 0x6c0450(PP); A2F_RE_READS §1.4 item 2,
// galactic in engine/ai galactic_goal_time.hpp). The goal system's AllowedTime = this x Build_Time_Delay_Tolerance.
//   0x4b0500 in a tactical mode (PP +0x198 = 1 land / 2 space) [H field offsets]: the plan player's difficulty adjustment
//   (`adjustment` = its AIPlayerType Difficulty_Adjustments name for the player's difficulty) gives Land_ (+0x30) /
//   Space_Build_Time_Multiplier (+0x2C) [M: the argument Ghidra dropped is read as the plan player, as galactic]; 1.0 (the
//   all-1.0 adjustment) when no entry has that name [H]. Several entries with the name: the last (as the sleep / contrast
//   lookup at start) [port].
float tactical_build_time_multiplier(const std::vector<TacticalAiDifficulty>& difficulties, std::string_view adjustment,
                                     TacticalMode mode);
//   0x6c0450(PP): S = the float sum, in selection order, of btime(T, none) over every selected type (every pick, whatever
//   its source: free store, reinforcement pool, build pad, production) [H structure], then S x the multiplier above.
//   btime(T, none) = 0x371230 without a planet = float(uint32(float(Build_Time_Seconds +0x890) x Production_Speed_Factor))
//   (GALACTIC_ECONOMY §2.3 T0) [H; 0x6c0450 calls the same 0x371230 in every mode, its only mode branch is the
//   multiplier field, and Tactical_Build_Time_Seconds (+0xa00, 0x496f00) is not read: A2H_T06_TACTICAL_ETA §3].
//   A pick whose type is out of range adds 0 [port].
float tactical_nominal_time(const std::vector<TacticalPpPick>& picks, const std::vector<PerceptionType>& types,
                            float production_speed_factor, float multiplier);

// S7 t27 (AI_TACTICAL §7.3.3 item 5): the walk step of land Prepare_Ambush (0x6ec8b0): the land sight range 0x3722a0 =
// Land_FOW_Reveal_Range x the weather Sight_Range_Modifier of the target's company type; <= 0 -> the target type's max
// attack range (0x3749d0). A result <= 0 means no walk (the first point, no threat / box test).
float land_ambush_step(float land_fow_reveal_range, float weather_sight_factor, float max_attack_range);
// The plan files of a tactical mode: every plan folder in load order, as for the galactic AI (AI_GALACTIC §1.9.1 [H]).
std::vector<std::string> tactical_plan_files(TacticalMode mode, const std::function<std::vector<std::string>(std::string_view)>& list);

}  // namespace alamo::ai::tactical
