// AI framework: the goal system - proposal, commit and Resolve_Category (legacy docs/re/AI_GALACTIC.md §1.3-1.6).
// Mode-agnostic: everything that depends on the mode (targets, Applies, the reachability block, desire
// evaluation, Find_Plan_For_Goal + PotentialPlan, plans, budget) goes through GoalModeHooks.
//
// SERVICE (every frame, 0x6cacd0) [H]: countdown > 0 -> decrement and return; else one proposal slice of
// `quota` evaluations; when the pass completes: budget weights (hook), Commit, then
//   quota = clamp(min(ceil(evalsLastPass / (FPS*5)), (int)(20 / max(1, players - activeHumans) + 0.5)), >= 1)
// and countdown = the difficulty's Goal_Cycle_Sleep frames.
// First pass: GoalSystemConfig::retail_cadence (galactic, a2m r2) seeds it from sources x targets; otherwise [port] the
// quota of the very first pass is the cap term.
//
// PROPOSAL CURSOR (0x6cb120, §1.5): sources = the player type's (goal type, function) pairs, the GoalProposalFunctionSets
// in file order and each set in retail's hash-map order (retail_function_set_order), filtered by the context's mode.
// For each proposable source (block list empty, template switch > 0, exclusion counter 0): Global types once with no
// target, others over every target (the mode's target list order) that Applies; candidates skipped by slot 9 (already active, or blocked) do not
// count. Each counted candidate evaluates
//   desire = Evaluate(function){double} + (double)((float)c1*w1 + (float)c2*w2)
// (c1/c2 = recent failed goals / activations, Learning). desire > 0 -> slot 10 (hook accept: the plan pick
// = one synced draw, PotentialPlan, time/budget test) -> insert (duplicates keep their position and take the
// higher desire). Desire / priority stored as (float), clamped to [0, 1e18]. A failed evaluation counts as
// an evaluation with no proposal [port].
//
// BATCHED VALUES [port, same results]: a mode whose candidate_pf() is set walks the slice first (the
// walk reads only the proposable / skip / applies state, which evaluations, slot 10 and insert do not change),
// then evaluates the candidates whose function prepare_evaluation() accepts on that ParallelFor (const, one output
// per candidate), then runs every candidate's Learning terms, slot 10 and insert in visit order. A rejected
// function (Script_ evaluators: Lua and synced draws) is evaluated in place in that serial loop, as before.
//
// SLICE BRACKET [port, same results]: slice_begin() / slice_end() enclose each proposal slice (every slot 10
// of the slice runs in between). The tactical AI uses it to ask the host once per slice for what its solves read.
//
// BATCHED ACCEPT [port, moves results]: a mode whose accept_batched() is true splits slot 10. In visit order,
// accept_prepare() runs the part before the solve (the tactical plan pick and the solve's inputs, drawing from the
// candidate's own RNG stream, not the synced one) and the candidate becomes PENDING (solve i of the slice, i = visit
// order among the prepared). After the slice, accept_start() runs the slice's solves (any thread, any order) and
// accept_finish() + the budget test + insert run for every pending goal in visit order on frame now + accept_latency():
// in the slice itself for latency 0, else at the start of that frame's service, before its next slice. No new slice
// starts while solves are pending, so slices keep one per frame at latency <= 1; a pass whose last slice left solves
// pending commits when they are applied. block_proposals() drops the pending goals (accept_cancel()). Pending goals and
// their ready frame are hashed and saved only while pending (latency 0 hashes and saves nothing new).
//
// COMMIT (0x6c8710) and RESOLVE (0x6c8970): exactly §1.6, with the hysteresis
//   eff(d) = state > 0 && 0.01 < d < 40 ? d + (1 - (d - 0.01) / 39.99) * 1.6 : d.
// Every goal sort is retail's std::sort 0x720eb0, descending by effective desire (retail_sort.hpp: insertion sort, so
// stable, up to 32 elements; an introsort, unstable on ties, above) [H]. Category order: stable descending by
// normalised budget weight [M]. The per-category extra-goal count (AIPlayerType GoalSetExtensionSize, +0xE8 of the
// player type, not of the template) is GoalSystemConfig::extra_goals_per_category.
//
// FREE-STORE RESERVATIONS (entry +0x30, A1_READINGS §28.6) [H]: slot 10's solve (accept) reserves nothing and ignores
// reservations; Commit step 4 suspends every active goal's reservations (suspend_reservations, 0x6c0be0) before any
// Resolve_Category; in Resolve_Category a kept goal is checked (plan_invalid: another PP took one of its units) and
// re-reserves (refresh_plan, 0x6c2d60), a new proposal re-solves honouring reservations (plan_activatable, 0x6c4a50)
// and reserves at accept (refresh_plan); maintenance re-reserves every surviving goal.
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "alamo/ai/ai_definitions.hpp"
#include "alamo/ai/ai_learning.hpp"
#include "alamo/ai/ai_templates.hpp"
#include "alamo/core/parallel.hpp"

namespace alamo {
class ByteReader;
class ByteWriter;
class SimRng;
class StateHasher;
}  // namespace alamo

namespace alamo::ai {

struct GoalSource {
    uint32_t goal_type = kAiNone;
    std::string function;  // perception equation name
    // sp4a (S7) [port]: the mode's id for `function`, resolved once by GoalSystem::init (GoalModeHooks::resolve_function);
    // kAiNone = evaluated by name. Not hashed or saved (rebuilt with the sources).
    uint32_t equation = kAiNone;
};

// InstantiatedGoal (+0x48..+0x90).
struct Goal {
    uint32_t serial = 0;            // port: creation serial (stable id, never reused)
    uint32_t type = kAiNone;
    uint32_t source = kAiNone;      // GoalSource index that proposed it
    int32_t target = -1;            // -1 = global
    GoalState state = GoalState::Proposed;
    float desire = 0.0f;            // +0x50
    float priority = 0.0f;          // +0x54
    int64_t created = 0;            // +0x70 (frame)
    // PotentialPlan results (+0x68, +0x78, +0x7c).
    uint32_t plan = kAiNone;        // chosen plan definition
    bool pp_valid = false;
    float cost = 0.0f;              // +0x78
    float eta = 0.0f;               // +0x7c seconds
    // 0x6c0450(PP), the AllowedTime base (GoalSystemConfig::nominal_allowed_time): sum of btime(T, none)
    // over the PP's selection x the plan player's Galactic_ / Land_ / Space_ Build_Time_Multiplier. Set with eta; refreshed when the PP is
    // re-solved (plan_activatable). 0 without a PP.
    float nominal_time = 0.0f;
    int32_t pp_handle = -1;         // mode-owned PotentialPlan record
    bool production_queued = false; // commit step 4 done for this PP
    int32_t running = -1;           // running plan instance (mode-owned), -1 = none
    bool budgeted = false;          // allocated in the budget
    float allocated = 0.0f;
};

class GoalModeHooks {
public:
    virtual ~GoalModeHooks() = default;
    virtual uint32_t target_count() = 0;
    // The target id at position i (0 <= i < target_count()) of the mode's perception target list, the order the
    // proposal walk visits targets in. Default: the identity.
    virtual int32_t target_at(uint32_t i) { return static_cast<int32_t>(i); }
    virtual bool applies(int32_t target, uint32_t application_flags) = 0;  // target slot 4
    virtual bool blocked(uint32_t goal_type, int32_t target) = 0;          // slot 9 reachability lookup
    // Perception for (self, opponent, human, target); `function` names an equation.
    virtual bool evaluate(const std::string& function, int32_t target, double& out) = 0;
    // sp4a (S7): equation names resolved at load. resolve_function() runs once per source in GoalSystem::init (kAiNone =
    // none); evaluate_resolved() is evaluate() for a source whose id it gave (`function` is still passed, for diagnostics).
    // Defaults: no ids, evaluation by name.
    virtual uint32_t resolve_function(const std::string& function) {
        (void)function;
        return kAiNone;
    }
    virtual bool evaluate_resolved(uint32_t equation, const std::string& function, int32_t target, double& out) {
        (void)equation;
        return evaluate(function, target, out);
    }
    // Slot 10 (galactic 0x6b8660): Find_Plan_For_Goal + PotentialPlan + time/budget gross test. Fills
    // g.plan / g.pp_* / g.cost / g.eta (galactic: g.nominal_time). False rejects the candidate.
    virtual bool accept(Goal& g) = 0;
    // 0x6c4a50: a new proposal at accept; re-solves its PotentialPlan honouring the reservations (§28.6 step 3). The
    // galactic mode refreshes g.nominal_time from the re-solved selection (AllowedTime reads the PP live).
    virtual bool plan_activatable(Goal& g) = 0;
    virtual bool plan_invalid(const Goal& g) = 0;      // 0x6c47c0 (-> 0x6c45e0: a unit taken by another PP)
    // skai t15 (SKAI_T15_PLAN_RETEST §2.1): Resolve_Category also re-validates an old candidate's running plan (no
    // MagicPlan exception) and drops it when invalid. Tactical only so far [port: galactic keeps the earlier rule].
    virtual bool retest_old_candidates() { return false; }
    virtual bool replaceable(const Goal& g) = 0;       // 0x692740
    virtual void refresh_plan(Goal& g) = 0;            // 0x6c2d60: reserve / re-assert (+0x30 = PP)
    // 0x6c0be0's reservation part, Commit step 4, every active goal with a PotentialPlan, every Commit: its free-store
    // reservations are cleared until refresh_plan re-asserts them (§28.6 step 2).
    virtual void suspend_reservations(Goal& g) = 0;
    virtual bool uses_budget() = 0;                    // galactic context
    virtual bool can_fund(const Goal& g) = 0;          // 0x6129c0 (true when no budget)
    // Accept-time gross test 0x6139f0 (slot 10 only; A2M_R3_RE_A §1.1): P / I instead of A / R. Default: can_fund.
    virtual bool can_fund_accept(const Goal& g) { return can_fund(g); }
    virtual float category_credits(int32_t category) = 0;  // cat+0x44 (positive when no budget)
    virtual void budget_add(Goal& g) = 0;
    virtual void budget_release(Goal& g) = 0;
    virtual void budget_weights() = 0;                 // 0x614590
    virtual std::vector<int32_t> category_order() = 0; // categories by normalised budget weight
    virtual void queue_production(Goal& g) = 0;        // 0x6c0be0
    virtual void prepare_instantiate(std::span<const uint32_t>) {}  // optional parallel pre-build for >= 2 plans
    virtual void instantiate(Goal& g) = 0;             // Planning 0x6bad60 (sets g.running)
    virtual void end_plan(Goal& g, bool released_by_goal_system) = 0;  // 0x5f6a50 when a plan runs
    virtual void drop_potential_plan(Goal& g) = 0;     // proposals discarded / goal released
    virtual float elapsed_eta(const Goal& g) = 0;      // galactic: ETA estimate + elapsed (0x525200)
    virtual int32_t quota_players() = 0;               // players - active humans
    // OPT2 t03, batched values (header comment). Default: none, every candidate is evaluated in place.
    virtual const ParallelFor* candidate_pf() { return nullptr; }
    // Serial, before the batch. True: `function` (resolve_function's `equation`) may be evaluated by evaluate_prepared()
    // on any thread.
    virtual bool prepare_evaluation(uint32_t equation, const std::string& function) {
        (void)equation, (void)function;
        return false;
    }
    // Concurrent const evaluation of a prepared function (the same value evaluate() gives at this point of the slice).
    virtual bool evaluate_prepared(uint32_t equation, const std::string& function, int32_t target, double& out) const {
        (void)equation, (void)function, (void)target, (void)out;
        return false;
    }
    // Serial, in visit order, once per prepared candidate: the bookkeeping evaluate() does for itself (#635: with the
    // candidate's result, evaluate_prepared's answer and value).
    virtual void evaluated(uint32_t equation, const std::string& function, int32_t target, bool ok, double value) {
        (void)equation, (void)function, (void)target, (void)ok, (void)value;
    }
    // brackets each proposal slice (every slot 10 of the slice runs in between), so a mode may share host
    // answers between the slice's solves. Default: nothing.
    virtual void slice_begin() {}
    virtual void slice_end() {}
    // brackets GoalSystem::commit() so a mode may share one read-only sim query scan across all re-solves. Default: nothing.
    virtual void commit_begin() {}
    virtual void commit_end() {}
    // brackets a parallel candidate_pf() fan-out (proposal_slice and commit incumbent re-evaluation). Default: nothing.
    virtual void batch_begin() {}
    virtual void batch_end() {}
    // OPT2 t10, batched accept (header comment). Default: off, slot 10 runs accept() in place.
    virtual bool accept_batched() { return false; }
    virtual uint32_t accept_latency() { return 0; }  // frames from a slice to its accept_finish() calls
    // Serial, visit order: slot 10 up to its solve, which becomes solve `i` of the slice. False rejects g.
    virtual bool accept_prepare(Goal& g, uint32_t i) {
        (void)g, (void)i;
        return false;
    }
    // Serial, once per slice with prepared solves: starts solves 0..n-1; their results are read on frame `ready`.
    virtual void accept_start(uint32_t n, int64_t now, int64_t ready) { (void)n, (void)now, (void)ready; }
    // Serial, visit order, on the ready frame: the rest of slot 10 for solve i (fills g.plan / g.pp_*). False rejects g.
    virtual bool accept_finish(Goal& g, uint32_t i) {
        (void)g, (void)i;
        return false;
    }
    // The started solves will not be finished (block_proposals() while they were pending).
    virtual void accept_cancel() {}
};

struct GoalSystemConfig {
    int32_t sleep_frames = 0;             // Goal_Cycle_Sleep_Duration x FPS (slot 11)
    // AIPlayerType GoalSetExtensionSize (+0xE8, default 2) [H]. The galactic AI passes its player type's value; the
    // tactical AI still uses this default of 1 (its goldens move with 2; follow-up for the tactical owner).
    int32_t extra_goals_per_category = 1;
    // A2f t09 (A2F_RE_READS §1.4 item 2) [H]: AllowedTime (0x692860) with a PP = Goal::nominal_time x
    // Build_Time_Delay_Tolerance, and nominal_time is hashed. The galactic AI and the tactical AI (A2g t06,
    // Land_ / Space_Build_Time_Multiplier) set it; off keeps the PP ETA x tolerance base.
    bool nominal_allowed_time = false;
    // a2m r2 (A2M_R2_RE_A §2.1) [H], set by the galactic AI: the goal-system Init 0x6ca1f0 seeds evalsLastPass with
    // sources x max(1, targets), the first quota comes from that seed, and the seed is not cleared, so pass 1's
    // evaluations add to it; a slice ends as soon as its counter reaches the quota (a pass of E evaluations at quota q
    // takes floor(E / q) + 1 frames). Off (the tactical AI, not re-checked): first quota = the cap term, a slice scans on
    // to the next counted candidate.
    bool retail_cadence = false;
    // bkg3 (BKG3_RE_ANSWERS Q4, 0x721a50 / 0x6b83c0) [H], set by the galactic AI: 'the goal is already active' (slot 9, and
    // Resolve's kept-or-active test) holds when a goal on the same target has a type whose like-set (GoalTypeDef::like_set)
    // contains the candidate's type, not only for the exact (type, target); the greedy lastOld rule accepts the goal first
    // and needs the same target. Retail uses the same lookup in land and space: the tactical AI sets it too.
    // Off: the exact (type, target) test, lastOld stop before the accept.
    bool like_sets = false;
    // skai t17 (AI_GALACTIC §1.6 steps 3-6, BKG3_RE_ANSWERS Q4: 0x6c8970 / 0x721a50) [H]: an old candidate (a replaceable
    // incumbent with eff < best) is neither in this Resolve's kept set nor active, so the greedy and weighted phases may
    // accept it again (its plan keeps running; the accept test is the validity test only). Off: an old candidate is
    // treated as kept or active and always released. Retail's Resolve is one function for every mode: the tactical AI
    // (land and space) and the galactic AI (#200) set it; the default serves the GoalSystem unit tests.
    bool reaccept_old_candidates = false;
    // skai t15 (SKAI_T15_TARGET_CHOICE Q3, 0x7222c0 [H]): Commit step 1 writes the re-evaluated desire only when the
    // evaluation succeeds; a failed one keeps the incumbent's old desire. Off: a failed evaluation sets it to 0. [port] Only
    // the tactical land AI sets it so far (the same function serves space and galactic: their lanes' goldens, follow-ups).
    bool keep_desire_on_failed_eval = false;
};

class GoalSystem {
public:
    void init(const AiDefinitions& defs, std::vector<GoalSource> sources, GoalModeHooks* hooks, LearningSystem* learning,
              const TemplateSystem* templates, SimRng* rng, GoalSystemConfig cfg);
    void service(int64_t now);  // Goal subsystem Service (every frame)
    // skm2 t01 (SKIRMISH_SETUP 1.1, Set_Difficulty): a new difficulty's Goal_Cycle_Sleep_Duration frames; a running sleep
    // keeps its countdown, the next commit sleeps the new value. Configuration, like init's (not saved: the host rebuilds it).
    void set_sleep_frames(int32_t frames) { cfg_.sleep_frames = frames; }

    // ---- state queries ----
    const std::vector<GoalSource>& sources() const { return sources_; }
    const std::vector<std::vector<Goal>>& active() const { return active_; }      // per category
    const std::vector<std::vector<Goal>>& proposed() const { return proposed_; }  // per category
    uint32_t quota() const { return quota_; }
    int32_t countdown() const { return countdown_; }
    uint32_t evaluations_last_pass() const { return evals_last_; }
    // #635: batches of the batched values that reached the ParallelFor (kMinFanOut or more prepared values)
    // [diagnostic: not hashed or saved]
    uint64_t fan_outs() const { return fan_outs_; }
    uint32_t passes() const { return passes_; }
    const GoalSystemConfig& config() const { return cfg_; }  // aitac t04
    bool accept_pending() const { return pending_ready_ >= 0; }  // batched-accept solves in flight
    int64_t accept_ready_frame() const { return pending_ready_; }
    uint32_t commits() const { return commits_; }
    int32_t exclusion_count(uint32_t goal_type) const;
    bool proposable(uint32_t goal_type) const;
    static float effective_desire(const Goal& g);
    // 0x692860 AllowedTime(G, 0): Time_Limit without a PP, else base x Build_Time_Delay_Tolerance (base = nominal_time
    // with GoalSystemConfig::nominal_allowed_time, else eta). <= 0 = no limit.
    float allowed_time(const Goal& g) const;

    // GiveDesireBonus (0x699ab0): one-shot bump of a PROPOSED (type, target). True when found.
    bool give_desire_bonus(uint32_t goal_type, int32_t target, float bonus);
    // A running plan ended by itself: unlink it from its goal (the goal is then dropped at the next commit).
    void plan_ended(int32_t running);
    // Ends every running plan except `keep` (Purge_Goals) [L]; their goals are released.
    void purge(int32_t keep_running);
    Goal* find_active_by_running(int32_t running);
    Goal* find_active(uint32_t goal_type, int32_t target);
    // 0x721a50 on the active set: a goal on `target` (any category) whose type's like-set holds `goal_type`.
    bool active_like(uint32_t goal_type, int32_t target) const;
    // Block list +0x2a0 (AI_GALACTIC_2 §5.1) [H]: TaskForce.Block_Goal_Proposal clears the proposed set and
    // appends the plan's goal (key = goal serial); Unblock removes every occurrence. While non-empty nothing
    // is proposed or activated.
    void block_proposals(uint32_t goal_serial);
    void unblock_proposals(uint32_t goal_serial);
    bool proposals_blocked() const { return !block_list_.empty(); }

    void hash(StateHasher& h) const;
    // N1 save / load (alamo/core/save_file.hpp): every field except the init() wiring (definitions, sources, hooks,
    // learning, templates, RNG, config), which the loader rebuilds. read() needs init() first: the category / goal
    // type counts and the source count must match the saved ones.
    void write(ByteWriter& w) const;
    bool read(ByteReader& r);

private:
    bool proposal_slice(int64_t now);  // true when the pass completed
    void end_pass(int64_t now);        // budget weights, Commit, next quota and sleep
    void accept_tail(Goal g);          // slot 10's budget test, then insert
    void apply_pending();              // accept_finish + accept_tail of the pending goals
    bool skip(uint32_t goal_type, int32_t target);
    void insert(Goal g);
    void commit(int64_t now);
    void resolve(int32_t category, int64_t now);
    void maintenance(int32_t category, int64_t now);
    void activate(Goal& g, int64_t now, bool is_new);
    void release(Goal& g, bool by_goal_system);
    bool fundable(const Goal& g);
    bool time_ok(const Goal& g) const;
    bool is_like(uint32_t type, uint32_t other) const;

    const AiDefinitions* defs_ = nullptr;
    GoalModeHooks* hooks_ = nullptr;
    LearningSystem* learning_ = nullptr;
    const TemplateSystem* templates_ = nullptr;
    SimRng* rng_ = nullptr;
    GoalSystemConfig cfg_;
    std::vector<GoalSource> sources_;
    std::vector<std::vector<Goal>> active_, proposed_;
    std::vector<int32_t> exclusion_;  // per goal type (+0x260)
    std::vector<uint32_t> block_list_;  // +0x2a0 (goal serials)
    // one slice's candidates (visit order) and their batched values; scratch, rebuilt every slice
    struct Candidate {
        uint32_t source = 0;
        int32_t target = -1;
        uint8_t prepared = 0, ok = 0;
        double value = 0.0;
    };
    std::vector<Candidate> batch_;
    // OPT2 t10 batched accept: the goals whose solves are in flight (visit order), their ready frame (-1: none) and
    // whether their slice completed the pass (Commit waits for them).
    std::vector<Goal> pending_;
    int64_t pending_ready_ = -1;
    bool pending_pass_done_ = false;
    // cursor (+0x178..+0x18c)
    uint32_t cursor_source_ = 0, cursor_target_ = 0;
    uint32_t quota_ = 0;
    int32_t countdown_ = 0;
    uint32_t evals_pass_ = 0, evals_last_ = 0;
    uint64_t fan_outs_ = 0;
    uint32_t passes_ = 0, commits_ = 0;
    uint32_t next_serial_ = 1;
    int64_t now_ = 0;
};

// a2m r2 / bkx1 t01 (A2M_R2_RE_A §2.1, BKX1_CADENCE_RE §2) [H]: the goal quota cap's N - H. N = the global PlayerList:
// Create_Default_Players 0x293390 puts the session players first, then one player for every faction of the faction table
// that has no player yet; players are never removed. H = the human players. The same count for the galactic AI and every
// battle (skirmish or campaign). A faction defined twice under one name counts once [port]. (FoC: 8 factions, so HotM and
// a 1v1 skirmish with one human give 7.)
struct QuotaPlayer {
    size_t faction = 0;
    bool human = false;
};
int32_t goal_quota_players(std::span<const QuotaPlayer> players, size_t faction_count,
                           const std::function<std::string_view(size_t)>& faction_name);

}  // namespace alamo::ai
