// Private world and player definitions shared by the tactical AI implementation.
#pragma once
#include "alamo/ai/tactical/tactical_ai.hpp"
#include "alamo/ai/tactical/group_order.hpp"  // #143
#include "alamo/core/frames.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <unordered_map>
#include <type_traits>
#include <utility>

#include "alamo/ai/ai_context.hpp"
#include "alamo/ai/ai_lua_runtime.hpp"
#include "alamo/ai/perception_equations.hpp"
#include "alamo/ai/tactical/find_target.hpp"
#include "alamo/ai/tactical/perception_lua.hpp"
#include "alamo/ai/tactical/tactical_perception.hpp"
#include "alamo/ai/tactical/tactical_pp.hpp"  // A2 tactical
#include "alamo/ai/tactical/target_list.hpp"
#include "alamo/ai/tactical/zone_reachability.hpp"
#include "alamo/commands/pipeline.hpp"
#include "alamo/core/ascii.hpp"  // #442 diagnostic
#include "alamo/core/dmath.hpp"  // space reinforcement ring directions
#include "alamo/core/file_provider.hpp"
#include "alamo/core/hash.hpp"  // A2 tactical: crc32 (perception '#' reseed)
#include "alamo/core/profile.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/core/sim_rng.hpp"
#include "alamo/data/xml.hpp"
#include "alamo/galactic/auto_resolve.hpp"
#include "alamo/galactic/cadence.hpp"  // PHASE2_ANSWERS Q11 all-pairs cadence (land path finder)
#include "alamo/galactic/economy.hpp"  // econ::build_time_t0 (0x371230 without a planet)
#include "alamo/lua/ai_bridge.hpp"
#include "alamo/lua/ai_tactical_bridge.hpp"
#include "alamo/lua/gc_schedule.hpp"  // OPT2 t04
#include "alamo/lua/vm_image.hpp"
#include "alamo/lua/object_bridge.hpp"
#include "alamo/lua/script_remaining.hpp"  // L1 final
#include "alamo/objects/behaviors.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "free_store_unit.hpp"
#include "tactical_ai_records.hpp"  // state records, N1 save / load and CRC field lists

namespace alamo::ai::tactical {

namespace cmd = alamo::commands;
using lua::AiTacticalOrder;
using objects::ObjectHandle;

inline constexpr int32_t kFreeStoreScriptBase = 1000000;  // free-store script ids: base + player (A2's convention)
inline constexpr int32_t kSlotBits = 20;                    // AITarget id = (player << 20) | slot [port]
inline constexpr int32_t kSlotMask = (1 << kSlotBits) - 1;

inline int32_t target_id(int32_t player, int32_t slot) { return (player << kSlotBits) | slot; }

// the seed of a slot-10 candidate's own RNG stream, a function of (session seed, frame, player, goal source,
// target) only (splitmix64 finaliser chain).
inline uint64_t pp_mix(uint64_t x) {
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}
inline uint32_t pp_stream_seed(uint32_t game_seed, int64_t frame, int32_t player, uint32_t source, int32_t target) {
    uint64_t h = pp_mix(game_seed);
    h = pp_mix(h ^ static_cast<uint64_t>(frame));
    h = pp_mix(h ^ static_cast<uint64_t>(static_cast<uint32_t>(player)));
    h = pp_mix(h ^ source);
    h = pp_mix(h ^ static_cast<uint64_t>(static_cast<uint32_t>(target)));
    return static_cast<uint32_t>(h >> 32);
}

// The task force's group order (tf_group_order_event); nullopt past the guard (#143).
inline std::optional<cmd::EventData> lua_order_event(lua::LuaOrder order, std::span<const uint32_t> units, int32_t target, const Vec3f& p,
                                                     uint32_t arg = 0) {
    return tf_group_order_event(static_cast<uint32_t>(lua::kLuaOrderSubtype + static_cast<uint32_t>(order)), units, target, p.x, p.y,
                                p.z, arg);
}

inline AiMode ai_mode_of(TacticalMode m) { return m == TacticalMode::Land ? AiMode::Land : AiMode::Space; }

inline double dist3(const Vec3f& a, const Vec3f& b) {
    const double dx = static_cast<double>(a.x) - b.x, dy = static_cast<double>(a.y) - b.y, dz = static_cast<double>(a.z) - b.z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// b0147 (legacy docs/re/BKG1_RE_ANSWERS.md §6 "b0138" steps 1 / 3): the TacticalBuild lists of a solved PP, PP +0x138
// (types) / +0x150 (pads): every selection the TacticalBuild Commit 0x728000 priced into the net cost (no free-store or
// pool unit filled it, not a MagicPlan) as (type, pad id), pad -1 for a to-be-produced pick, in selection order.
inline std::vector<std::pair<int32_t, int32_t>> pp_buys(const std::vector<TacticalPpPick>& picks, bool magic_plan) {
    std::vector<std::pair<int32_t, int32_t>> out;
    if (magic_plan) return out;
    for (const TacticalPpPick& k : picks) {
        if (k.source == PpSource::Build) out.emplace_back(k.type, k.ref);
        else if (k.source == PpSource::Produce) out.emplace_back(k.type, -1);
    }
    return out;
}

// limit: dynamic larger groups keep all IDs and dispatch them over multiple ticks
inline constexpr size_t kUnslicedUnitLimit = 16;

inline uint32_t unit_batch(size_t count) { return static_cast<uint32_t>(std::max<size_t>(12, (count + 7) / 8)); }

inline uint32_t plan_batch(size_t count, const ServiceClock& clock) {
    const auto period = static_cast<size_t>(clock.period());
    return static_cast<uint32_t>(std::max<size_t>(2, (count + period - 1) / period));
}

// ================================================================ state records (tactical_ai_records.hpp)

struct PlayerAi;

// ================================================================ Impl

struct TacticalAiWorld::Impl final : lua::AiScriptHost, lua::AiTacticalScriptHost {
    Impl(objects::ObjectStore& st, const objects::GameObjectTypes* ty, const FileProvider* fp, GameRandom& r, const AiDefinitions& d,
         const EquationSet& e, TacticalAiHost& h, TacticalAiConfig c)
        : snap_store(c.ai_lane ? std::make_unique<objects::ObjectStore>(st) : nullptr), live_store(&st),
          store(snap_store ? *snap_store : st), types(ty), files(fp), own_rng(lane_rng(c)), rng(c.ai_lane ? own_rng : r), defs(d),
          eqs(e), host(h), cfg(std::move(c)) {}
    static GameRandom lane_rng(const TacticalAiConfig& c) {
        const auto [synced, free] = ai_lane_seeds(c.game_seed);
        return c.ai_lane ? GameRandom(synced, free) : GameRandom();
    }

    // with the lane on, `store` is the snapshot store (a copy of the battle store taken at each publish());
    // live_store is the battle store it copies (read only by publish()).
    std::unique_ptr<objects::ObjectStore> snap_store;
    const objects::ObjectStore* live_store;
    objects::ObjectStore& store;
    const objects::GameObjectTypes* types;
    const FileProvider* files;
    GameRandom own_rng;  // the AI-owned stream of an AI-lane world (unused with the lane off)
    GameRandom& rng;     // the session's GameRandom, or own_rng with the lane on
    const AiDefinitions& defs;
    const EquationSet& eqs;
    TacticalAiHost& host;
    TacticalAiConfig cfg;
    uint64_t space_categories = tactical_space_categories(types);  // PotentialPlan space layer (loaded enum)

    // perception
    PerceptionWorld w;
    std::vector<TacticalAiObject> facts;
    // the host event lists publish() captured for think()
    FrameEvents lane_in;
    // what the AI reads from the battle (TacticalAiHost::facts(); live, or the lane's capture during think())
    const BattleFacts& battle() const { return host.facts(); }
    std::vector<std::pair<int32_t, int32_t>> prev;  // (id, owner) of the last snapshot, ascending id
    // q6 (OBJECT_SCRIPTS §10.1): ids a script took out of the AI before this world perceived them (ascending); their
    // first admission (the add path of refresh) is skipped once.
    std::vector<int32_t> unadmit_pending;
    TacticalPerception perc;
    ZoneGraph zones;
    std::vector<uint8_t> eq_script_free;  // per equation, 0 not known yet, 1 being checked, 2 Script_-free, 3 not

    // Lua
    lua::LuaPlayerWorld world;
    lua::LuaPlayerWorld* story_world = nullptr;  // the story session's world (attach_story_world)
    lua::ObjectBridge bridge;
    cmd::CommandPipeline pipeline;
    PlanLibrary library;
    std::unique_ptr<PlanScriptRuntime> runtime;
    std::map<std::string, lua::AiGlobalValue> globals;
    ScriptEvaluators scripts;  // Script_<File> perception evaluators (AI_GALACTIC_2 §4.4), one shared VM per file
    lua::GlobalValueStore* gv_store = nullptr;  // Int-final: attached session-wide GlobalValue table (globals unused then)
    // sp3 slice 4e (part 3): the AI lane's copy of gv_store, the host's overlay and this job's writes
    lua::GlobalValueStore gv_view;
    std::vector<TacticalAiWorld::GlobalWrite> gv_overlay, gv_out;
    void refresh_gv_view() {
        if (!gv_store) return;
        gv_view = *gv_store;
        for (const auto& [name, v] : gv_overlay) gv_view.set(name, v);
    }

    AiEnableGate gate;
    std::vector<std::unique_ptr<PlayerAi>> ai;  // by player index

    std::map<int32_t, PlanInstance> plans;
    std::map<int32_t, TfRec> tfs;
    std::map<int32_t, StatusRec> statuses;
    int32_t next_plan = 1, next_tf = 0, next_status = 0;
    int32_t current_plan = -1;
    // q6 land end (decision log only): the free store being serviced (-1 none), and whether the order is a world task-force
    // order (Impl::order logs those itself).
    int32_t fs_servicing = -1;
    bool in_world_order = false;
    int64_t now = 0;
    uint32_t mode_frame = 0;

    std::vector<TacticalAiDecision> log;
    std::vector<std::string> errors;
    std::map<std::string, uint32_t> stats;
    uint64_t orders = 0, rejected = 0, eval_count = 0;

    // #442 (decision log only: kept while cfg.log_decisions is on, never hashed, saved or read by the AI): Guard_Target
    // calls per AI player by source, and the PGTaskForce Escort loop runs measured as the retail Lua probe measured them
    // (a task force's Produce_Force return to its plan's end, PDONE or PEXIT). Shown as "guard-target" stats lines.
    struct GuardDiag {
        struct Player {
            uint32_t escort_loop = 0;   // task-force Guard_Target called from PGTaskForce Escort
            uint32_t escort_entry = 0;  // an Escort thread's first Guard_Target, just before its Escort loop
            uint32_t tf_other = 0;      // any other task-force Guard_Target
            uint32_t free_store = 0;    // object Guard_Target while the free store is serviced (Service_Guard)
            uint32_t object_other = 0;  // any other object Guard_Target (plan scripts)
            uint32_t runs = 0;          // Escort runs (task forces that entered the Escort loop)
            int64_t loop_frames = 0;    // ended runs: Produce_Force return to plan end
        };
        std::string caller;  // the Lua function issuing the current task-force order (order_caller)
        std::map<int32_t, Player> players;
        std::map<int32_t, int64_t> produced;                  // task force -> frame its Produce_Force returned
        std::map<int32_t, std::pair<int32_t, int64_t>> open;  // running Escort run: task force -> (player, start frame)
        std::set<int32_t> seen;                               // task forces already counted as an Escort run
    } guard_diag;
    // The shipped land Escort threads (EscortForce_Thread / GuardForce_Thread of SecureBuildPad[Escorted],
    // SecureVictoryControlPoint and Destroy_*, LandEscortPlan's MainForce_Thread) give one Guard_Target from the thread
    // body right before `while ... do Escort(...) end`.
    bool escort_thread_entry(const TfRec& t, const std::string& fn) const {
        if (fn != t.name + "_Thread") return false;
        if (t.name == "EscortForce" || t.name == "GuardForce") return true;
        const auto it = plans.find(t.plan);
        return t.name == "MainForce" && it != plans.end() && it->second.plan < library.plans.size() &&
               ascii_iequals(library.plans[it->second.plan].name, "LandEscortPlan");
    }
    void escort_run(const TfRec& t) {
        if (!guard_diag.seen.insert(t.id).second) return;
        const auto p = guard_diag.produced.find(t.id);
        guard_diag.open[t.id] = {t.player, p != guard_diag.produced.end() ? p->second : now};
        ++guard_diag.players[t.player].runs;
    }
    void escort_run_end(int32_t tf) {
        guard_diag.produced.erase(tf);
        const auto it = guard_diag.open.find(tf);
        if (it == guard_diag.open.end()) return;
        guard_diag.players[it->second.first].loop_frames += now - it->second.second;
        guard_diag.open.erase(it);
    }
    void note_tf_guard(const TfRec& t) {
        if (!logging()) return;
        const std::string fn = std::exchange(guard_diag.caller, std::string());
        GuardDiag::Player& p = guard_diag.players[t.player];
        if (fn == "Escort") {
            ++p.escort_loop;
            escort_run(t);
        } else if (escort_thread_entry(t, fn)) {
            ++p.escort_entry;
            escort_run(t);
        } else {
            ++p.tf_other;
        }
    }
    void guard_diag_stats() {
        if (!logging()) return;
        for (const auto& [player, d] : guard_diag.players) {
            int64_t frames = d.loop_frames;
            for (const auto& [tf, run] : guard_diag.open)
                if (run.first == player) frames += now - run.second;
            const std::string k = "guard-target p" + std::to_string(player) + " ";
            stats[k + "calls: escort loop"] = d.escort_loop;
            stats[k + "calls: escort entry"] = d.escort_entry;
            stats[k + "calls: task force other"] = d.tf_other;
            stats[k + "calls: free store"] = d.free_store;
            stats[k + "calls: object other"] = d.object_other;
            stats[k + "escort runs"] = d.runs;
            stats[k + "escort loop seconds"] = static_cast<uint32_t>(frames / kFramesPerSecond);
            stats[k + "game seconds"] = static_cast<uint32_t>(now / kFramesPerSecond);
        }
    }

    // --- A2 tactical: PotentialPlans (solved at proposal, slot 10) and their reservations. The free-store entry +0x30
    // lives in the player's TacticalFreeStore (A1_READINGS §28). ---
    std::map<int32_t, TacPpRec> pps;
    int32_t next_pp = 0;
    std::map<int32_t, int32_t> pool_reserved;  // reinforcement pool key -> PP handle
    std::map<int32_t, int32_t> pad_reserved;   // pad id -> PP handle
    // mcx6 t06 (legacy docs/re/LUA_API.md "Task force: Enable_Attack_Positioning and Release_Reinforcements"): the UnitAI data pack's
    // attack-positioning fields of the objects a land task force's Enable_Attack_Positioning reached (object id ->
    // record; dropped when the object leaves the snapshot). Every other UNIT_AI object has the constructor's values (flag
    // 0, the drawn +0x34 stamp, TacticalAiObject::attack_position_stamp), which nothing reads while the flag is 0.
    std::map<int32_t, AttackPositioning> attack_pos;
    void attack_positioning_step();                                       // the UNIT_AI service part 0x4f6070 -> 0x4f6470
    void attack_position(const PerceptionObject& o, const TacticalAiObject& f, Vec3f& pos);  // 0x4f5390 (+ 0x4f48a0)
    std::map<int32_t, uint32_t> handle_name_crc;  // perception handle -> CRC-32 of the target's name ('#' reseed) [M]
    // N1: read() kept a PerceptionWorld without types; relink() checks the host's against the saved count / digest.
    bool relink_types = false;
    uint32_t saved_type_count = 0;
    uint64_t saved_types_digest = 0;
    bool saved_types_remapped = false;  // #144: the save was read under a TypeRemapScope
    // first_solve: Init at proposal (PP+0x104 == 0, FreeStore Setup A ignores +0x30); else the re-solve at accept.
    bool solve_pp(PlayerAi& p, uint32_t plan, const Goal& g, TacticalPpResult& out, bool first_solve);
    // The solve's input (no RNG set). snapshot: the host / world callbacks are replaced by their answers
    // (can_build_now for the plan's team types, enemy_strength for the masks the Contrast marshaller asks), so the solve
    // reads nothing that changes after this call and may run on any thread, now or frames later.
    void pp_input(PlayerAi& p, uint32_t plan, const Goal& g, bool first_solve, bool snapshot, TacticalPpInput& in);
    bool resolve_pp(PlayerAi& p, const Goal& g);          // 0x6c4a50: re-solve at accept (A1_READINGS §28.6 step 3)
    float pp_nominal_time(const PlayerAi& p, const std::vector<TacticalPpPick>& picks) const;  // 0x6c0450(PP)
    void reserve_pp(int32_t handle);                      // 0x6c2d60 (+ 0x6c2b20)
    void pp_draw_escrow(const TfRec& t, int32_t type, int32_t pad);  // b0147: 0x6c1e80 (escrow -= base price)
    void pp_refund_escrow(int32_t handle);                // b0147: plan end 0x5f6a50 (the remaining escrow back)
    void suspend_pp(int32_t handle);                     // 0x6c0be0's +0x30 part (Commit step 4)
    bool pp_stolen(int32_t handle);                       // 0x6c45e0
    bool pp_retest_failed(PlayerAi& p, const Goal& g);     // 0x6c47c0 step 2, sticky
    void pp_unit_left(int32_t handle, int32_t unit);      // 0x6c27d0 (the unit's re-admission is the caller's)
    void release_pp(int32_t handle, int32_t tf_def = -1, bool free_store = true);
    TacticalFreeStore* pp_store(int32_t handle);
    void reinforce_joined(const TfRec& t, int32_t unit, int32_t type);  // 0x6bf3d0 for a land TF.Reinforce delivery
    // `exclude` = an object left out (the escort list of a unit target, AI_TACTICAL §7.7.1), -1 none.
    double enemy_strength_at(int32_t player, const Vec3f& at, int32_t zone, uint64_t mask, int32_t exclude = -1) const;
    // enemy_strength_at for several masks in one pass (each sum in the same object order: identical values).
    std::vector<double> enemy_strengths_at(int32_t player, const Vec3f& at, int32_t zone, std::span<const uint64_t> masks,
                                           int32_t exclude = -1) const;
    // The shared object filter of both: `o`'s type when it is a live object hostile to `player` in the target's area
    // (header comment of enemy_strength_at) and not `exclude`, else null. The category mask is the caller's test.
    const PerceptionType* enemy_in_area(const PerceptionObject& o, int32_t player, const Vec3f& at, int32_t zone,
                                        int32_t exclude) const;
    // the host answers every first solve of one player's proposal slice reads (build pads, reinforcement pool,
    // population). They only change in the battle tick or through an executed order, and no order runs between a
    // slice's candidates (an order a Script_ evaluator might issue clears the cache), so the slice asks the host once
    // per answer instead of once per candidate (BattleAi::build_pads scans every object per pad). player < 0: no slice
    // open, solves ask the host.
    struct PpSliceHost {
        int32_t player = -1;
        bool pads_ok = false, pool_ok = false, pop_ok = false;
        std::vector<TacticalPad> pads;
        std::vector<TacticalReinforcement> pool;
        float pop_cap = 0.0f, pop_used = 0.0f;
        std::vector<int8_t> can_build;  // per type: -1 not asked, 0 / 1 (snapshot inputs)
        void open(int32_t p) {
            player = p;
            clear();
        }
        void clear() {
            pads_ok = pool_ok = pop_ok = false;
            can_build.clear();
        }
    } pp_slice;
    // Per-tick memo for find_target() evaluations keyed by (player, eq, handle); cleared on every refresh() / frame change.
    struct FindEvalKey {
        int32_t player = -1;
        uint32_t eq = 0;
        int32_t handle = -1;
        bool operator==(const FindEvalKey&) const = default;
    };
    struct FindEvalKeyHash {
        size_t operator()(const FindEvalKey& k) const noexcept {
            uint64_t h = static_cast<uint64_t>(static_cast<uint32_t>(k.player)) * 0x9E3779B97F4A7C15ull;
            h ^= static_cast<uint64_t>(k.eq) * 0xBF58476D1CE4E5B9ull;
            h ^= static_cast<uint64_t>(static_cast<uint32_t>(k.handle)) * 0x94D049BB133111EBull;
            return static_cast<size_t>(h ^ (h >> 32));
        }
    };
    struct FindEvalVal {
        double value = 0.0;
        bool ok = false;
    };
    std::unordered_map<FindEvalKey, FindEvalVal, FindEvalKeyHash> find_eval_memo;
    uint32_t find_eval_memo_frame = ~0u;
    // --- end A2 tactical ---

    // ---- helpers ----
    // decision-log lines and stats keys are diagnostics, built only while the log is on (cfg.log_decisions). A
    // text argument is a string or a callable that makes one; the callable runs only then.
    bool logging() const { return cfg.log_decisions; }
    template <class Text>
    static std::string text_of(Text&& text) {
        if constexpr (std::is_invocable_v<Text&>)
            return std::string(text());
        else
            return std::string(std::forward<Text>(text));
    }
    template <class Text>
    void decide(int32_t player, Text&& text) {
        if (logging()) log.push_back({now, player, text_of(std::forward<Text>(text))});
    }
    template <class Key>
    void stat(Key&& key) {
        if (logging()) ++stats[text_of(std::forward<Key>(key))];
    }
    PlayerAi* player_ai(int32_t p) {
        return p >= 0 && static_cast<size_t>(p) < ai.size() ? ai[static_cast<size_t>(p)].get() : nullptr;
    }
    const PlayerAi* player_ai(int32_t p) const {
        return p >= 0 && static_cast<size_t>(p) < ai.size() ? ai[static_cast<size_t>(p)].get() : nullptr;
    }
    // Set_Difficulty's state (TacticalAiWorld::set_difficulty, a load): the level and what it sets from the
    // DifficultyAdjustments (goal sleep, contrast and build time multipliers, the player's config entry).
    void apply_difficulty(PlayerAi& p, int32_t d);
    uint32_t equation(const std::string& name) const {
        return eqs.find(ai_trim(name));  // EquationSet::find upper-cases the name
    }
    int32_t first_human() const {
        for (size_t p = 0; p < w.players.size(); ++p)
            if (w.players[p].is_human) return static_cast<int32_t>(p);
        return -1;
    }
    int32_t opponent_of(int32_t player) const;
    EvalContext eval_context(int32_t self, int32_t handle) const {
        EvalContext c;
        c.self = self;
        c.target = handle;
        c.location = handle;
        c.enemy = opponent_of(self);
        c.human = first_human();
        // A2 tactical: the '#' reseed inputs (AI_GALACTIC_3 §7.3): session seed + the target's name CRC.
        c.game_seed = cfg.game_seed;
        if (const auto it = handle_name_crc.find(handle); it != handle_name_crc.end()) c.target_name_crc = it->second;
        return c;
    }
    bool evaluate(int32_t self, const std::string& fn, int32_t handle, double& out) {
        const uint32_t e = equation(fn);
        if (e == kUnresolved) {
            stat([&] { return "unknown equation " + fn; });
            return false;
        }
        EvalContext c = eval_context(self, handle);
        c.rng = &rng.synced();  // Script_ evaluators only
        const EvalResult r = perc.evaluate(eqs, e, c, w);
        ++eval_count;
        if (!r.ok) {
            stat([&] { return "eval FAIL " + fn + " at " + eval_failure_site(eqs, r); });  // which leaf failed
            return false;
        }
        out = r.value;
        return true;
    }
    // an equation with no Script_ reference (itself or through its Function_ references) evaluates const and
    // re-entrantly (perception_equations.hpp, tactical_perception.hpp), so goal candidates may evaluate it on any thread.
    // Serial (sim thread): resolves `fn` and memoises the answer per equation.
    bool concurrent_equation(const std::string& fn) {
        const uint32_t e = equation(fn);
        if (e == kUnresolved) return false;  // evaluate() counts it
        if (eq_script_free.size() != eqs.size()) eq_script_free.assign(eqs.size(), 0);
        return script_free(e);
    }
    bool script_free(uint32_t e) {
        uint8_t& state = eq_script_free[e];
        if (state != 0) return state != 3;  // 1: a Function_ cycle (fails at evaluation, no Script_ on this path)
        state = 1;
        bool pure = true;
        for (const ExprNode& n : eqs.equation(e).expr.nodes) {
            if (n.op == Op::Script) pure = false;
            else if (n.op == Op::Function && n.ref != kUnresolved && n.ref < eqs.size() && !script_free(n.ref)) pure = false;
            if (!pure) break;
        }
        eq_script_free[e] = pure ? 2 : 3;
        return pure;
    }
    // The evaluate() of a function concurrent_equation() accepted, without its bookkeeping (counted serially).
    bool evaluate_concurrent_id(int32_t self, uint32_t e, int32_t handle, double& out) const {
        if (e == kUnresolved) return false;
        const LeafCacheUncounted uncounted;
        const EvalResult r = perc.evaluate(eqs, e, eval_context(self, handle), w);  // rng unset: no Script_
        if (!r.ok) return false;
        out = r.value;
        return true;
    }
    bool evaluate_concurrent(int32_t self, const std::string& fn, int32_t handle, double& out) const {
        return evaluate_concurrent_id(self, equation(fn), handle, out);
    }
    bool script_evaluate(const EvalContext& c, std::string_view name, std::span<const Param> params, double& out);
    int32_t script_target(int32_t self, int32_t handle) const;
    const PerceptionObject* object(int32_t id) const { return w.object(id); }
    const TacticalAiObject* fact(int32_t id) const {
        const PerceptionObject* o = w.object(id);
        return o ? &facts[static_cast<size_t>(o - w.objects.data())] : nullptr;
    }
    std::string type_name(int32_t t) const {
        return t >= 0 && static_cast<size_t>(t) < w.types.size() ? w.types[static_cast<size_t>(t)].name : std::string("?");
    }
    bool unit_ok(ObjectHandle h, int32_t player) const { return store.alive(h) && store.owner(h) == player; }
    int32_t id_of(ObjectHandle h) const { return store.id(h); }
    Vec3f pos_of(ObjectHandle h) const {
        const Vec3 p = store.position(h);
        return {p.x, p.y, p.z};
    }
    bool movable(ObjectHandle h) const {
        const PerceptionObject* o = object(id_of(h));
        return o && o->mobile;
    }
    // slot helpers
    Slot* slot_of(int32_t tid);
    Vec3f slot_position(const Slot& s) const {
        if (s.t.is_unit())
            if (const PerceptionObject* o = object(s.t.object_id)) return o->position;
        return s.t.position;
    }
    int32_t zone_at(const Vec3f& p) const {
        if (cfg.mode != TacticalMode::Land || zones.size() == 0) return -1;
        return zones.nearest_zone(p.x, p.y);
    }
    // Position of an argument (object / AI target / task force / point). False when none (never for a live task force record).
    bool arg_position(const lua::AiArg& a, const lua::AiPoint& p, Vec3f& out);
    Vec3f tf_center(const TfRec& t) const {
        Vec3f c;
        uint32_t n = 0;
        for (const ObjectHandle u : t.units)
            if (store.alive(u)) {
                const Vec3f q = pos_of(u);
                c.x += q.x;
                c.y += q.y;
                c.z += q.z;
                ++n;
            }
        if (n > 0) {  // S7 t20 (AI_TACTICAL §7.3.2): a reciprocal multiply (vf46 0x5fcc60), not a divide; no member -> (0, 0, 0)
            const float f = 1.0f / static_cast<float>(n);
            c.x *= f;
            c.y *= f;
            c.z *= f;
        }
        return c;
    }
    TfRec* tf_rec(int32_t id) {
        const auto it = tfs.find(id);
        return it == tfs.end() ? nullptr : &it->second;
    }
    void prune_tf(TfRec& t) {
        auto& u = t.units;
        // a member taken by another player leaves through 0x5ff610 too (its targeting data reset).
        for (const ObjectHandle h : u)
            if (store.alive(h) && store.owner(h) != t.player) left_task_force(id_of(h));
        u.erase(std::remove_if(u.begin(), u.end(), [this, &t](ObjectHandle h) { return !unit_ok(h, t.player); }), u.end());
    }
    // a1k t01 (A1_READINGS §39.2, 0x5ff610): a unit leaving a task force gets its type's targeting priority set again: the
    // script record of a task-force Set_Targeting_Priorities is cleared (objects outside the combat model), then the host
    // resets its combat override.
    void left_task_force(int32_t id) {
        if (const lua::ScriptObjectState* s = bridge.find_state(id); s && !s->targeting_priorities.empty())
            bridge.state(id).targeting_priorities.clear();
        host.unit_left_task_force(id);
    }
    bool tf_owns(ObjectHandle u) const {
        for (const auto& [id, t] : tfs)
            if (std::find(t.units.begin(), t.units.end(), u) != t.units.end()) return true;
        return false;
    }
    // a1h t02 (A1_READINGS §33.3): a newer task-force order collects every TF unit and raises signal 0xb on it, so each
    // older movement / attack / guard status of that TF loses all its units and finishes (Result nil); it never acts
    // again. Unit-level orders on a TF member take only that unit out (movement_block_signal).
    void supersede(int32_t tf) {
        for (auto& [id, s] : statuses)
            if (s.tf == tf && !s.finished && (s.kind == StatusKind::Move || s.kind == StatusKind::Guard || s.kind == StatusKind::AttackTarget)) {
                s.finished = true;
                s.result = lua::AiStatusResult::Nil;
            }
    }
    int32_t new_status(int32_t plan, int32_t tf, StatusKind kind) {
        StatusRec s;
        s.id = next_status++;
        s.plan = plan;
        s.tf = tf;
        s.kind = kind;
        s.started = s.last_order = now;
        if (kind == StatusKind::Done || kind == StatusKind::Failed) {
            s.finished = true;
            s.result = kind == StatusKind::Done ? lua::AiStatusResult::True : lua::AiStatusResult::False;
        }
        statuses.emplace(s.id, s);
        return s.id;
    }
    int32_t script_player(int32_t script) const {
        if (script >= kFreeStoreScriptBase) return script - kFreeStoreScriptBase;
        const auto it = plans.find(script);
        return it == plans.end() ? -1 : it->second.player;
    }
    // `what`: the decision-log description (a string or a callable, see decide()). A callable runs after the order was
    // executed (whose signals may already have changed statuses), so it reads only what the order cannot change.
    template <class What>
    cmd::RejectReason order(int32_t player, const cmd::EventData& ev, What&& what) {
        in_world_order = true;
        const cmd::RejectReason r = pipeline.execute_direct(static_cast<uint64_t>(now), static_cast<uint8_t>(player),
                                                            cmd::CommandSource::AI, ev);
        in_world_order = false;
        decide(player, [&] {
            return "order " + text_of(what) + (r == cmd::RejectReason::None ? "" : " rejected " + std::string(cmd::reject_reason_name(r)));
        });
        return r;
    }
    // A task force's Lua group order (lua_order_event) through order(). #143 (docs/MODS.md "Limits policy"): past
    // kTfGroupOrderMaxUnits the guard refuses - nothing is issued, limit_hit is counted in the stats whether or not the log
    // is on, and logged - and the result is nullopt; otherwise the order's reject reason.
    template <class What>
    std::optional<cmd::RejectReason> group_order(int32_t player, lua::LuaOrder o, std::span<const uint32_t> ids, int32_t target,
                                                 const Vec3f& p, uint32_t arg, What&& what) {
        const std::optional<cmd::EventData> ev = lua_order_event(o, ids, target, p, arg);
        if (ev) return order(player, *ev, std::forward<What>(what));
        ++stats["limit_hit: task-force group order"];
        decide(player, [&] {
            return "limit_hit: task-force group order of " + std::to_string(ids.size()) + " units refused (guard " +
                   std::to_string(kTfGroupOrderMaxUnits) + ")";
        });
        return std::nullopt;
    }
    // q6 land end (decision log only): a Lua object order of a script (free store, plan event handler) - who ordered,
    // the order, the first unit (type, id) and the unit count, the target object or position.
    void log_script_order(uint8_t player, const cmd::EventData& ev, cmd::RejectReason r) {
        if (!logging() || ev.type() != cmd::EventType::PortExtension) return;
        const uint32_t sub = ev.u("subtype");
        const auto b = ev.bytes_view("data");
        if (sub < lua::kLuaOrderSubtype || sub > lua::kLuaOrderSubtype + 0xFFu || b.size() < lua::kLuaOrderPayloadBytes) return;
        const auto le = [&b](size_t off) {
            return static_cast<uint32_t>(b[off]) | (static_cast<uint32_t>(b[off + 1]) << 8) | (static_cast<uint32_t>(b[off + 2]) << 16) |
                   (static_cast<uint32_t>(b[off + 3]) << 24);
        };
        static constexpr const char* kNames[] = {"?", "move", "attack-move", "guard", "stop", "hyperspace", "cancel-hyperspace"};
        const uint32_t k = sub - lua::kLuaOrderSubtype;
        if (k == 3) {  // #442 diagnostic: an object Guard_Target, the free store's Service_Guard or a plan script's
            GuardDiag::Player& gp = guard_diag.players[player];
            ++(fs_servicing >= 0 ? gp.free_store : gp.object_other);
        }
        const auto unit = static_cast<int32_t>(le(0));
        const PerceptionObject* uo = object(unit);
        const uint32_t target = le(4);
        char buf[200];
        std::snprintf(buf, sizeof buf, " %s %s %d (+%zu) -> (%.0f, %.0f)", k < 7 ? kNames[k] : "?", uo ? type_name(uo->type).c_str() : "?",
                      unit, (b.size() - lua::kLuaOrderPayloadBytes) / 4, static_cast<double>(std::bit_cast<float>(le(8))),
                      static_cast<double>(std::bit_cast<float>(le(12))));
        std::string text = fs_servicing >= 0 ? "fs order" : current_plan >= 0 ? "plan " + std::to_string(current_plan) + " lua order" : "lua order";
        text += buf;
        if (target != cmd::kNoObject) {
            const PerceptionObject* to = object(static_cast<int32_t>(target));
            text += " obj " + std::to_string(target) + " " + (to ? type_name(to->type) : std::string("?"));
        }
        if (r != cmd::RejectReason::None) text += " rejected " + std::string(cmd::reject_reason_name(r));
        decide(static_cast<int32_t>(player), std::move(text));
    }

    // ---- object signals / free store ----
    void refresh(bool fill = true);  // fill false = publish() already filled w / facts
    void admit(PlayerAi& p, size_t index, bool call_lua);
    // A task force releases `u` (TaskForce vf49 0x5ff610): 0x6c27d0 with the plan's PP `pp` (-1 none), re-admission.
    void release_to_free_store(int32_t player, ObjectHandle u, int32_t pp);
    void service_free_store(PlayerAi& p);
    void drain_amortized(PlayerAi& p);
    int32_t pp_of_tf(const TfRec& t) const {
        const auto it = plans.find(t.plan);
        return it == plans.end() ? -1 : it->second.pp;
    }

    // ---- plans ----
    std::unordered_map<std::string, int32_t> type_by_name;
    size_t type_by_name_size = 0;
    const std::unordered_map<std::string, int32_t>& ensure_type_by_name() {
        if (type_by_name_size != w.types.size()) {
            type_by_name.clear();
            type_by_name.reserve(w.types.size());
            for (size_t ty = 0; ty < w.types.size(); ++ty)
                type_by_name.try_emplace(ai_upper_copy(w.types[ty].name), static_cast<int32_t>(ty));
            type_by_name_size = w.types.size();
        }
        return type_by_name;
    }
    std::map<std::tuple<uint32_t, uint32_t, uint32_t>, std::vector<int32_t>> team_types;
    const std::vector<int32_t>& team_type_list(uint32_t plan, uint32_t tf, uint32_t team,
                                               const std::function<uint64_t(std::string_view)>& cat_mask) {
        const auto key = std::make_tuple(plan, tf, team);
        const auto it = team_types.find(key);
        if (it != team_types.end()) return it->second;
        const TaskForceDef& d = library.plans[plan].task_forces[tf];
        return team_types.emplace(key, pp_team_types(d, d.teams[team], w.types, cat_mask, &ensure_type_by_name())).first->second;
    }
    int32_t instantiate(PlayerAi& p, Goal& g);
    void end_plan(int32_t id, bool by_goal_system);
    void service_plans(int32_t player);
    void service_one_plan(int32_t player, int32_t id);
    void drain_world_requests(int32_t player, int32_t plan);
    void drain_requests(lua::LuaPlayerWorld& from, int32_t plan);  // aitac t01
    void tf_event(const TfRec& tf, std::string_view event, const std::vector<lua::AiEventArg>& args, bool always_queue = false,
                  bool coalesce = false);
    // S7 t20 (AI_TACTICAL §7.3.2): a member left the task force (died / removed / owner changed / released) or a production
    // entry failed. When nothing is left (no unit, no pending reinforcement, no build in progress [M: the TF +0x60 entry
    // vector's type-flag test]) plan event 7 No_Units_Remaining is queued to the plan (dispatched by its next PumpEvents).
    void units_lost(TfRec& t);
    bool counted_entry_type(int32_t type) const;  // an entry type that keeps the task force (not hero / SW)
    // S7 t15 A1 / S7 t21: per-frame object signals of the ambush / ability statuses (deaths, target death, movement
    // finished) and the host's "unit ability finished" signals (0x29).
    void status_signals();
    void ability_signals(const std::vector<int32_t>& ids);
    // signal 0xb on a unit (and its team container): the blocks waiting on it end (no plan event).
    void order_signal(int32_t oid);
    // the ability blocks waiting on `oid` (or its team `team_id`) lose that unit (any of 0x29 / 0xb / 0x10).
    void ability_block_signal(int32_t oid, int32_t team_id);
    // the movement / guard blocks listening on `oid` (A1_READINGS §33.2 signal 0xb rows, §33.3).
    void movement_block_signal(int32_t oid, int32_t team_id);
    // aitac t07 (L1_S4_REMAINING §2.3.1): ExploreAreaBlockStatus - create (one pick at once), pick, poll.
    int32_t explore_status(int32_t plan, int32_t tf, ObjectHandle unit, std::vector<ObjectHandle> units, int32_t target);
    void explore_pick(StatusRec& s);
    bool explore_point(int32_t player, int32_t target, uint32_t start, Vec3f& out);
    static bool listed(const StatusRec& s, int32_t id) {
        return s.members.empty() || std::find(s.members.begin(), s.members.end(), id) != s.members.end();
    }
    int32_t tf_member_of(int32_t object_id) const;  // the task force holding the object or its team container, -1 none
    bool ambush_point(const StatusRec& s, int32_t player, Vec3f& out, bool* no_walk = nullptr) const;
    void ambush_plan(StatusRec& s, bool first);
    void opportunity_events(const std::vector<OpportunityTargetEvent>& events);  // STRATEGIC_GAPS §5.3
    void target_in_range_events(const std::vector<AttackStateSignal>& events);   // signal 0x1E
    void unit_damaged_events(const std::vector<UnitDamagedSignal>& events);      // signal 0x18
    void service_statuses(int32_t player);
    bool step_status(StatusRec& s);
    bool step_object_block(StatusRec& s, const TfRec& t);
    void block_end_log(const StatusRec& s, const TfRec& t, const char* why);
    void space_reinforce_poll(StatusRec& s);  // SpaceReinforceBlockStatus IsFinished (AI_TACTICAL §7.4)
    void reinforcements_unloaded(const std::vector<ReinforcementsUnloaded>& recs);  // signal 0x19 (0x6a1440)
    // q6 t19 (SKIRMISH_SETUP §3.1, AI_GALACTIC_3 §1.11): signal 0x22 of completed land and skirmish builds - the first
    // task force (id order) of the player producing the type drops that entry (first entry of the type).
    void production_completed(const std::vector<TacticalAiHost::ProductionCompleted>& recs) {
        for (const TacticalAiHost::ProductionCompleted& rec : recs) {
            bool done = false;
            for (auto& [id, t] : tfs) {
                if (done || t.player != rec.player) continue;
                for (size_t k = 0; k < t.producing.size(); ++k)
                    if (t.producing[k].first == rec.type) {
                        t.producing.erase(t.producing.begin() + static_cast<std::ptrdiff_t>(k));
                        decide(t.player, [&] { return "tf " + t.name + " produced " + type_name(rec.type) + " (signal 0x22)"; });
                        done = true;
                        break;
                    }
            }
        }
    }
    void claim_force(TfRec& t);
    // skai: the TF's pad picks (PpSource::Build) of its plan's PotentialPlan as reservations, for a Build / Build_All
    // that runs without a Produce_Force first (BuildEconStructure.lua) [M: retail's TF holds the reservations from plan
    // start]. Only when the TF has none yet.
    void claim_pads(TfRec& t) {
        const auto pit = plans.find(t.plan);
        if (pit == plans.end()) return;
        const auto ppit = pps.find(pit->second.pp);
        if (ppit == pps.end()) return;
        for (const TacticalPpPick& k : ppit->second.picks)
            if (k.tf == static_cast<int32_t>(t.def) && k.source == PpSource::Build) t.reservations.emplace_back(k.ref, k.type);
    }
    // ---- tactical orders ----
    // `threat` (MoveTo only) = the group move's threat tolerance (MOVEMENT REMAINING_GAPS §4.2 threshold T), sent
    // as the Lua MoveTo group order; without one the MoveToPositionFacing group move.
    int32_t issue_move(TfRec& t, AiTacticalOrder order, const Vec3f& dest, int32_t target_object,
                       std::optional<float> threat = std::nullopt);
    std::vector<uint32_t> movable_ids(const TfRec& t);  // the task force's movable units, list order

    // ================= lua::AiScriptHost (A2 family) =================
    bool tf_valid(int32_t tf) override { return tf_rec(tf) != nullptr; }
    int32_t tf_force_count(int32_t tf) override {
        TfRec* t = tf_rec(tf);
        if (!t) return 0;
        prune_tf(*t);
        return static_cast<int32_t>(t->units.size());
    }
    void tf_set_flag(int32_t tf, lua::AiTfFlag flag, bool value) override;
    int32_t tf_produce_force(int32_t tf, const lua::AiArg&, bool) override {
        TfRec* t = tf_rec(tf);
        if (!t) return -1;
        claim_force(*t);
        return new_status(t->plan, tf, StatusKind::ProduceForce);
    }
    int32_t tf_get_stage(int32_t) override { return -1; }
    bool tf_all_on_free_store(int32_t tf) override {
        TfRec* t = tf_rec(tf);
        return t && t->pending.empty();
    }
    int32_t tf_order(int32_t tf, lua::AiTfOrder order, const lua::AiArg& arg) override {
        TfRec* t = tf_rec(tf);
        if (!t) return -1;
        if (order == lua::AiTfOrder::MoveTo) return tf_tactical_order(tf, lua::AiTacticalOrder::MoveTo, arg, {}, -1.0, false);
        // Form_Units / Activate_Ability: A2's binding drops the ability name [port: no effect]; galactic
        // orders do not exist in tactical.
        if (order == lua::AiTfOrder::FormUnits || order == lua::AiTfOrder::ActivateAbility) return new_status(t->plan, tf, StatusKind::Done);
        return -1;
    }
    bool tf_is_raid_capable(int32_t) override { return false; }
    void tf_release_forces(int32_t tf, double fraction) override {
        TfRec* t = tf_rec(tf);
        if (!t) return;
        const auto n = std::min(static_cast<size_t>(std::floor(fraction * static_cast<double>(t->units.size()) + 1e-9)), t->units.size());
        const std::vector<ObjectHandle> gone(t->units.begin(), t->units.begin() + static_cast<std::ptrdiff_t>(n));
        t->units.erase(t->units.begin(), t->units.begin() + static_cast<std::ptrdiff_t>(n));
        for (const ObjectHandle u : gone) release_to_free_store(t->player, u, pp_of_tf(*t));
        if (n > 0) units_lost(*t);  // Release_Unit path (0x5ff2d0)
    }
    void tf_release_unit(int32_t tf, ObjectHandle unit) override {
        TfRec* t = tf_rec(tf);
        if (!t) return;
        auto& u = t->units;
        const auto it = std::find(u.begin(), u.end(), unit);
        if (it == u.end()) return;
        u.erase(it);
        release_to_free_store(t->player, unit, pp_of_tf(*t));
        units_lost(*t);  // Release_Unit (0x5ff2d0)
    }
    std::vector<ObjectHandle> tf_units(int32_t tf) override {
        TfRec* t = tf_rec(tf);
        if (!t) return {};
        prune_tf(*t);
        return t->units;
    }
    std::string tf_goal_type_name(int32_t tf) override {
        TfRec* t = tf_rec(tf);
        const auto pit = t ? plans.find(t->plan) : plans.end();
        if (pit == plans.end() || pit->second.goal_type >= defs.goals.size()) return {};
        return defs.goals[pit->second.goal_type].name;
    }
    bool tf_collect_free_units(int32_t tf, uint64_t category_mask) override;
    bool status_finished(int32_t status) override {
        const auto it = statuses.find(status);
        if (it == statuses.end()) return true;
        // refixf t06 (AI_TACTICAL §7.4): the space reinforcement places its units inside IsFinished, once per Lua poll.
        if (it->second.kind == StatusKind::SpaceReinforce && !it->second.finished) space_reinforce_poll(it->second);
        // S7 t21 (§7.3.1, IsFinished 0x73a8d0): an unfinished ambush re-plans when Lua polls it more than 150 mode frames
        // after its last plan (new point from the target's current position and facing; every member re-ordered).
        if (it->second.kind == StatusKind::Ambush && !it->second.finished && mode_frame - it->second.plan_frame > 150)
            ambush_plan(it->second, false);
        return it->second.finished;
    }
    lua::AiStatusResult status_result(int32_t status) override {
        const auto it = statuses.find(status);
        return it == statuses.end() ? lua::AiStatusResult::Nil : it->second.result;
    }
    bool target_valid(int32_t target) override {
        const Slot* s = slot_of(target);
        return s && s->alive;
    }
    ObjectHandle target_object(int32_t target) override {
        const Slot* s = slot_of(target);
        if (!s || !s->alive || !s->t.is_unit()) return {};
        const ObjectHandle h = store.find(s->t.object_id);
        return store.alive(h) ? h : ObjectHandle{};
    }
    ObjectHandle find_target_object(int32_t target) override { return target_object(target); }
    bool target_position(int32_t target, Vec3& out) override {
        const Slot* s = slot_of(target);
        if (!s || !s->alive) return false;
        const Vec3f p = slot_position(*s);
        out = {p.x, p.y, p.z};
        return true;
    }
    double target_distance(int32_t target, const lua::AiArg& other) override {
        const Slot* s = slot_of(target);
        Vec3f b;
        if (!s || !arg_position(other, {}, b)) return -1.0;
        return dist3(slot_position(*s), b);
    }
    double budget_op(int32_t, lua::AiBudgetOp, double, std::string_view) override { return 0.0; }  // §4.1: no tactical budget
    int32_t budget_wait(int32_t script, lua::AiBudgetOp, double) override { return new_status(script, -1, StatusKind::Done); }
    int32_t free_store_count(int32_t script, int which) override;
    bool free_store_has(int32_t script, ObjectHandle unit) override;
    bool unit_in_transit(ObjectHandle) override { return false; }
    bool unit_safe(ObjectHandle) override { return true; }
    bool free_store_move(int32_t, ObjectHandle, const lua::AiArg&) override { return false; }
    int32_t find_target(int32_t script, const lua::AiFindTargetRequest& request) override;
    int32_t find_stage_area(int32_t, const lua::AiArg&, const lua::AiArg&, const lua::AiArg&) override { return -1; }
    lua::AiGlobalValue global_value(std::string_view name) override {
        if (gv_store && cfg.ai_lane) return gv_view.get(name);  // sp3 slice 4e: the lane's copy
        if (gv_store) return gv_store->get(name);  // Int-final: the session-wide table
        const auto it = globals.find(std::string(name));
        return it == globals.end() ? lua::AiGlobalValue{} : it->second;
    }
    void set_global_value(std::string_view name, const lua::AiGlobalValue& v) override {
        if (gv_store && cfg.ai_lane) {  // sp3 slice 4e: the copy now, the session table at the due tick
            gv_view.set(name, v);
            gv_out.emplace_back(std::string(name), v);
            return;
        }
        if (gv_store) return gv_store->set(name, v);  // Int-final
        if (v.kind == lua::AiGlobalValue::Nil) globals.erase(std::string(name));
        else globals[std::string(name)] = v;
    }

    // ================= lua::AiTacticalScriptHost =================
    bool wants_order_caller() const override { return logging(); }
    void order_caller(std::string_view function) override { guard_diag.caller = function; }
    int32_t tf_tactical_order(int32_t tf, lua::AiTacticalOrder order, const lua::AiArg& dest, const lua::AiPoint& point,
                              double number, bool flag) override;
    int32_t tf_attack_target(int32_t tf, const lua::AiArg& target, std::string_view hardpoint) override;
    int32_t tf_reinforce(int32_t tf, const lua::AiArg& target, const lua::AiPoint& point, double max_wait) override;
    int32_t tf_build_all(int32_t tf) override;
    int32_t tf_build(int32_t tf, std::string_view type_name, const lua::AiArg& pad) override;
    std::vector<ObjectHandle> tf_reserved_pads(int32_t tf) override {
        std::vector<ObjectHandle> out;
        TfRec* t = tf_rec(tf);
        // skai t17 (SKAI_T17_SPACE_BUILD_RE §1.1, 0x66fb30: the TF gets its PP pairs at creation): the pad picks are the
        // TF's from plan start, so BuildRefinerySpace.lua's Get_Reserved_Build_Pads before its Build sees them.
        if (t && t->reservations.empty()) claim_pads(*t);
        if (t)
            for (const auto& [pad, type] : t->reservations) {
                const ObjectHandle h = store.find(pad);
                if (store.alive(h)) out.push_back(h);
            }
        return out;
    }
    bool tf_withdraw(int32_t tf) override {
        TfRec* t = tf_rec(tf);
        if (!t) return false;
        cmd::EventData ev(cmd::EventType::Retreat);
        ev.set("request", 1);
        return order(t->player, ev, [&] { return "withdraw (tf " + t->name + ")"; }) == cmd::RejectReason::None;
    }
    double tf_self_threat(int32_t tf, bool sum) override {
        TfRec* t = tf_rec(tf);
        if (!t) return 0.0;
        std::vector<SelfThreatUnit> u;
        for (const ObjectHandle h : t->units) {
            const PerceptionObject* o = store.alive(h) ? object(id_of(h)) : nullptr;
            SelfThreatUnit s;
            s.alive = o != nullptr;
            s.has_type = o && o->type >= 0;
            s.combat_power = o ? o->combat_power : 0.0f;
            u.push_back(s);
        }
        return static_cast<double>(sum ? self_threat_sum(u) : self_threat_max(u));
    }
    double tf_distance(int32_t tf, const lua::AiArg& other, const lua::AiPoint& point) override {
        TfRec* t = tf_rec(tf);
        Vec3f b;
        if (!t || !arg_position(other, point, b)) return -1.0;
        prune_tf(*t);
        // S7 t27 (AI_TACTICAL §7.3.2): Get_Distance takes the task-force position (vf46), so an empty task force measures
        // from (0, 0, 0) like every other position-convertible use, not nil.
        return dist3(tf_center(*t), b);
    }
    void tf_set_targeting_priorities(int32_t tf, std::string_view set) override {
        if (TfRec* t = tf_rec(tf)) t->priorities = std::string(set);  // [port] recorded; combat priority sets not switched
    }
    // mcx6 t06 (legacy docs/re/LUA_API.md "Task force: Enable_Attack_Positioning and Release_Reinforcements").
    void tf_enable_attack_positioning(int32_t tf, bool on) override;
    void tf_release_reinforcements(int32_t tf) override;
    // S7 t21 Prepare_Ambush (AI_TACTICAL §7.3.1), after the binding's argument checks.
    int32_t tf_prepare_ambush(int32_t tf, const lua::AiArg& target, int direction, double min_dist, double threat, bool zone_path,
                              std::string* name) override;
    // S7 t15 A1: the task-force Activate_Ability's AbilityBlockStatus (MOVEMENT §3.1.1 step 6).
    int32_t tf_activate_ability_units(int32_t tf, std::string_view ability, bool on, const lua::AiArg& target,
                                      const std::vector<std::pair<ObjectHandle, bool>>& units) override;
    std::string tf_name(int32_t tf) override {
        const TfRec* t = tf_rec(tf);
        return t ? t->name : std::string();
    }
    // --- L1 final (script_remaining.hpp) ---
    // Add_Force(unit): a live unit of the task force's player held by no task force joins it [port].
    bool tf_add_unit(int32_t tf, ObjectHandle unit) override {
        TfRec* t = tf_rec(tf);
        if (!t || !unit_ok(unit, t->player) || tf_owns(unit)) return false;
        t->units.push_back(unit);
        return true;
    }
    // TaskForceClass.Get_AI_Power_Vs_Unit (L1_S4_REMAINING §2.12, tactical only; #1530): sum over the TF's units of
    // perception combat power x contrast weight against the target (1.0 when no contrast row matches) minus target power.
    double ai_power_vs(const lua::AiArg& self, const lua::AiArg& other) override {
        TfRec* t = tf_rec(self.task_force);
        if (!t) return -1.0;
        ObjectHandle target = other.object;
        if (!target && other.target >= 0) target = target_object(other.target);
        const PerceptionObject* to = target && store.alive(target) ? object(id_of(target)) : nullptr;
        const PerceptionType* tb = to ? w.type_of(*to) : nullptr;
        const galactic::ContrastTable* ct = tb ? battle().contrast() : nullptr;
        double sum = 0.0;
        for (const ObjectHandle h : t->units) {
            const PerceptionObject* o = store.alive(h) ? object(id_of(h)) : nullptr;
            if (!o) continue;
            double weight = 1.0;
            if (ct && tb) {
                if (const PerceptionType* ta = w.type_of(*o)) {
                    if (const std::optional<float> cw = tactical::contrast_weight_against(*ct, ta->name, ta->category, tb->category))
                        weight = static_cast<double>(*cw);
                }
            }
            sum += static_cast<double>(o->combat_power) * weight;
        }
        if (to) sum -= static_cast<double>(to->combat_power);
        return sum;
    }
    // GameObjectWrapper.Explore_Area(target) (§2.3): an ExploreAreaBlockStatus over the one unit: a move to the
    // target's position [port: the exploration helper's least-recently-seen point is not modelled]; finished when the
    // unit stops (or dies).
    int32_t unit_explore_area(int32_t script, ObjectHandle unit, int32_t target) override;
    // --- end L1 final ---
    ObjectHandle find_deadly_enemy(int32_t script, const lua::AiArg& source, double radius, int32_t player) override;
    bool most_defended_position(int32_t script, const lua::AiArg& source, const lua::AiPoint& point, int32_t player,
                                lua::AiPoint& out) override;
    bool project_by_unit_range(ObjectHandle unit, const lua::AiArg& other, const lua::AiPoint& point, lua::AiPoint& out) override {
        if (!store.alive(unit)) return false;
        Vec3f p;
        if (!arg_position(other, point, p)) return false;
        // t48: [port] a live object outside the snapshot (a battle unit already dead or retreated, an object newer than the last
        // service) has no weapon data: range 0. Before, the nil result made the scripts' Move_To fail on a target TestValid accepted.
        const PerceptionObject* u = object(id_of(unit));
        const std::optional<Vec3f> r = tactical::project_by_unit_range(w, u, pos_of(unit), p);
        if (!r) return false;
        out.present = true;
        out.x = r->x;
        out.y = r->y;
        out.z = r->z;
        return true;
    }
    int is_good_against(ObjectHandle unit, ObjectHandle other) override {
        const galactic::ContrastTable* ct = battle().contrast();
        const PerceptionObject* a = store.alive(unit) ? object(id_of(unit)) : nullptr;
        const PerceptionObject* b = store.alive(other) ? object(id_of(other)) : nullptr;
        if (!ct || !a || !b) return -1;
        const PerceptionType* ta = w.type_of(*a);
        const PerceptionType* tb = w.type_of(*b);
        if (!ta || !tb) return -1;
        return tactical::is_good_against(*ct, ta->name, ta->category, tb->category) ? 1 : 0;
    }
    bool evaluate_perception(int32_t script, std::string_view name, int32_t player, const lua::AiArg& target, double& out) override {
        (void)script;
        if (!w.is_player(player)) return false;
        int32_t handle = -1;
        if (target.target >= 0) {
            const Slot* s = slot_of(target.target);
            if (!s) return false;
            handle = s->handle;
        } else if (target.object) {
            const int32_t id = id_of(target.object);
            handle = perc.handle_of_object(id);
            if (handle < 0) handle = perc.register_unit(w, id);
            if (handle < 0) return false;
        }
        return evaluate(player, std::string(name), handle, out);
    }
    // #1403 EvaluateTypeList's tactical branch (0x69b670 [H]): Target[.Location].EnemyUnitsBitfield with one parameter per
    // entry, the Location step for a unit target only. [port] Each entry is its own one-parameter equation (its bit 0),
    // so the bit order of a many-parameter bitfield (types first here) does not matter; the equations live in a private
    // set (etl_eqs, built on the sim thread, never shared with the goal evaluators) and are kept by text.
    int evaluate_type_list(int32_t script, int32_t player, const lua::AiArg& target,
                           const std::vector<lua::AiTacticalScriptHost::TypeListQuery>& entries, std::vector<uint8_t>& out) override {
        (void)script;
        out.clear();
        if (!w.is_player(player)) return 0;
        int32_t handle = -1;
        if (target.target >= 0) {
            const Slot* s = slot_of(target.target);
            if (!s) return 0;
            handle = s->handle;
        } else if (target.object) {
            const int32_t id = id_of(target.object);
            handle = perc.handle_of_object(id);
            if (handle < 0) handle = perc.register_unit(w, id);
        }
        if (!perc.is_target(handle)) return 0;
        const bool unit = perc.target(handle).kind == PerceptionTarget::Kind::Unit;
        for (const lua::AiTacticalScriptHost::TypeListQuery& e : entries) {
            std::string text = unit ? "Variable_Target.Location.EnemyUnitsBitfield {" : "Variable_Target.EnemyUnitsBitfield {";
            text += e.category ? "Parameter_Category = GameObjectCategoryType[" + e.name + "]}" : "Parameter_Type = \"" + e.name + "\"}";
            uint32_t eq = kUnresolved;
            if (const auto it = etl_index.find(text); it != etl_index.end()) {
                eq = it->second;
            } else {
                eq = etl_eqs.add("ETL" + std::to_string(etl_index.size()), text);
                if (eq != kUnresolved) etl_eqs.link();
                etl_index.emplace(text, eq);
            }
            if (eq == kUnresolved) return 0;
            EvalContext c = eval_context(player, handle);
            c.rng = &rng.synced();
            const EvalResult r = perc.evaluate(etl_eqs, eq, c, w);
            ++eval_count;
            if (!r.ok) return 0;
            out.push_back(r.value != 0.0 ? 1 : 0);
        }
        return 1;
    }
    EquationSet etl_eqs;                                  // #1403: EvaluateTypeList's per-entry equations
    std::unordered_map<std::string, uint32_t> etl_index;  // their text -> index (kUnresolved: did not parse)
};

// ================================================================ per-player AI (goal hooks + services)

struct PlayerAi final : GoalModeHooks, ContextModeServices {
    TacticalAiWorld::Impl* w;
    int32_t player;
    const AiPlayerTypeDef* type;
    int32_t difficulty;
    AiContext ctx;
    TacticalTargetList list;
    std::vector<Slot> slots;
    TacticalFreeStore fs;
    FreeStoreSchedule sched;
    std::unique_ptr<lua::LuaVm> fs_vm;
    std::vector<PendingBonus> bonuses;
    // A1_READINGS §25.2: flood sets per (target zone, level), BFS order; rebuilt when used after 10 s (mode frames).
    struct FloodSet {
        uint32_t stamp = 0;
        std::vector<uint32_t> zones;
    };
    std::map<std::pair<int32_t, uint8_t>, FloodSet> floods;
    float contrast_mult = 1.0f;  // A2 tactical: Land_ / Space_AI_Contrast_Multiplier of the difficulty
    float build_time_mult = 1.0f;  // Land_ / Space_Build_Time_Multiplier of the difficulty (AllowedTime base)
    // --ai-amortize state (deterministic time-slicing for large FreeStore On_Unit_Service and plan bursts)
    PendingService pending_units;
    PendingService pending_plans;
    // Land execution path finder (TACTICAL_GAPS §6.1): the player's own zone graph (node costs from its threat grid),
    // created at Execution slot 6 (first service) and recomputed on the PHASE2_ANSWERS Q11 cadence.
    ZoneGraph paths;
    bool paths_built = false;
    int32_t next_recompute = 0;
    const ZoneGraph& zone_paths() const { return paths_built ? paths : w->zones; }
    void recompute_paths();
    // a cadence recompute in the background (TacticalAiConfig::path_latency): the node costs are taken from the
    // threat grid on the kick frame, the all-pairs runs on the host's background hook (ZoneGraph::compute reads only
    // the static zones and links) and is applied on kick + latency (publish_paths, start of the update). Declared after
    // `paths`, so it is destroyed (waited for) first; `paths` is only replaced with no job in flight.
    LatencyJob<ZoneGraphResult> path_job;
    std::vector<uint32_t> path_pend;  // the in-flight recompute's node costs (N1 / OPT3 t04)
    void kick_paths(int32_t frame);
    void start_paths_job(int64_t kick, int64_t ready, const BackgroundStart& bg);
    bool publish_paths(int64_t frame);

    PlayerAi(TacticalAiWorld::Impl* world, int32_t p, const AiPlayerTypeDef* t, int32_t d)
        : w(world), player(p), type(t), difficulty(d), ctx(ai_mode_of(world->cfg.mode)), list(world->cfg.mode) {}

    // Mirrors list entries appended since `from` into slots + perception handles.
    void mirror(size_t from);
    void on_added(const TacticalAiObject& f);
    void on_removed(int32_t id);
    // The flood set around `zone` at `level` (ZoneGraph::flood; zone danger for this player [M which player field]).
    // Levels outside 6..10 and non-land modes give an empty set.
    const std::vector<uint32_t>& flood_set(int32_t zone, Reachability level);

    // Flood slot 6 (A1_READINGS §25.2): the first zone of `zone`'s flood set at `level`; with a link mask other than
    // -1 or a list, the first one `zone` links with (flags & mask) != 0, not in `exclude`, in `include` when given.
    // -1 = null (empty set, level outside 6..10, no match).
    int32_t flood_pick(int32_t zone, Reachability level, uint32_t mask, const std::vector<int32_t>* exclude,
                       const std::vector<int32_t>* include);

    // ---- GoalModeHooks ----
    uint32_t target_count() override { return static_cast<uint32_t>(slots.size()); }
    bool applies(int32_t target, uint32_t flags) override { return slot_applies(target, flags); }
    bool slot_applies(int32_t target, uint32_t flags) const;
    bool blocked(uint32_t goal_type, int32_t target) override;
    int32_t target_handle(int32_t target) const;
    bool evaluate(const std::string& function, int32_t target, double& out) override;
    // batched goal values (ai_goals.hpp) on the host's job system.
    const ParallelFor* candidate_pf() override { return &w->cfg.pf; }
    bool prepare_evaluation(uint32_t, const std::string& function) override { return w->concurrent_equation(function); }
    bool evaluate_prepared(uint32_t, const std::string& function, int32_t target, double& out) const override;
    void evaluated(uint32_t, const std::string&, int32_t, bool, double) override { ++w->eval_count; }
    void slice_begin() override { w->pp_slice.open(player); }  // OPT2 t10 (PpSliceHost)
    void slice_end() override { w->pp_slice.player = -1; }
    bool accept(Goal& g) override;
    // Slot 10's plan list: the plans that serve the goal type and whose template value is positive (pp_cand), with
    // their success ratios. False (counted) when there is none.
    std::vector<uint32_t> pp_cand;
    bool plan_candidates(const Goal& g, std::vector<double>& ratio);
    // The end of slot 10 once the solve is known: a failed solve rejects g, else the PotentialPlan record is created.
    bool accept_result(Goal& g, uint32_t plan, TacticalPpResult& pp);
    // ---- batched accept (ai_goals.hpp; TacticalAiConfig::pp_streams / pp_latency) ----
    // pp_solves: the slice's prepared solves (inputs with their own RNG stream); pp_plans: their plans (kept for the
    // apply); pp_out: their results once known; pp_job: the slice's solves in the background (pp_latency > 0). A save
    // waits for pp_job and writes pp_out (fetch_pp), so a loaded run applies the same results on the same frame.
    struct PpSolve {
        TacticalPpInput in;
        SimRng rng;
    };
    std::vector<PpSolve> pp_solves;
    std::vector<uint32_t> pp_plans;
    mutable std::vector<TacticalPpResult> pp_out;
    mutable bool pp_out_ready = false;
    mutable LatencyJob<std::vector<TacticalPpResult>> pp_job;
    static void run_pp_solves(std::vector<PpSolve>& s, std::vector<TacticalPpResult>& out, const ParallelFor& pf);
    void fetch_pp() const;
    bool accept_batched() override { return w->cfg.pp_streams; }
    uint32_t accept_latency() override { return w->cfg.pp_latency; }
    bool accept_prepare(Goal& g, uint32_t i) override;
    void accept_start(uint32_t n, int64_t now, int64_t ready) override;
    bool accept_finish(Goal& g, uint32_t i) override;
    void accept_cancel() override;
    bool plan_activatable(Goal& g) override;
    bool plan_invalid(const Goal& g) override;
    // skai t15 (SKAI_T15_PLAN_RETEST §2.1) [H]: Resolve_Category re-tests an old candidate's running plan too.
    bool retest_old_candidates() override { return w->cfg.plan_retest; }
    bool replaceable(const Goal& g) override;
    void refresh_plan(Goal& g) override { w->reserve_pp(g.pp_handle); }
    void suspend_reservations(Goal& g) override { w->suspend_pp(g.pp_handle); }
    bool uses_budget() override { return false; }  // the budget's money is galactic-only (§4.1); weights below (§9.3)
    bool can_fund(const Goal&) override { return true; }
    float category_credits(int32_t) override { return 1.0f; }
    void budget_add(Goal&) override {}
    void budget_release(Goal&) override {}
    // The battle budget's weights (AI_GALACTIC_TOKENS §9.3 [H]): init 0x6137b0 at the first AI service (template_init) and
    // reweight 0x614590 at each proposal-pass end (GoalSystem::end_pass), without the money step (galactic only). The map
    // holds the categories of the active templates' <Budget> / Tactical_Budget_Allowance entries; each <Budget> equation is
    // evaluated in the battle context, pre-loaded with the previous weight (a failing equation keeps it); a category with no
    // equation counts as 0; then negatives -> 0 and w / Σw (1 / count when Σw = 0). Read by Variable_Self.BudgetAllocation.
    void budget_weights() override;
    // Commit 0x6c8710 is the goal system's own, in every mode (AI_GALACTIC §1.6 step 3, BKG3_RE_ANSWERS Q6 [H]):
    // categories in descending normalised budget weight (budget_weights above, rewritten every pass before Commit), equal
    // weights in category order. Test_Land's Map_Control (Medium_High, 35) therefore resolves before Tactical_Targeted
    // (Game.ForceVisibility, at most 1): retail's Empire AI on Utapau gives its four starting squads to two
    // Secure_Contestable plans at the first commit and scouts later (B0418_UTAPAU_AI_RUNS §5); index order sent two to
    // Land_Scout_Area first and left the mineral pad without a squad.
    std::vector<int32_t> category_order() override;
    void queue_production(Goal&) override {}
    void instantiate(Goal& g) override { g.running = w->instantiate(*this, g); }
    void end_plan(Goal& g, bool by_goal_system) override;
    void drop_potential_plan(Goal& g) override;
    // A2h t06 (A2H_T06_TACTICAL_ETA §4) [H]: retail skips the maintenance time-drop outside galactic mode, so 0 is exact,
    // not a stand-in (the goal system's time-drop never fires: uses_budget() false and this 0).
    float elapsed_eta(const Goal&) override { return 0.0f; }
    int32_t quota_players() override;
    int32_t perception_players() const;

    // ---- ContextModeServices ----
    void first_service(int64_t) override;
    void template_init(int64_t now) override;
    void planning_service(int64_t) override { w->service_plans(player); }
    void execution_service(int64_t) override;
    void templates_changed(int64_t) override;
};

}  // namespace alamo::ai::tactical
