// A1 stage 2 hookup: BattleAi (battle_ai.hpp) - the tactical AI host of one S10 TacticalBattle.
#include "battle_ai_impl.hpp"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <thread>

#include "alamo/core/heartbeat.hpp"
#include "alamo/ai/ai_types.hpp"
#include "alamo/ai/ai_goals.hpp"  // goal_quota_players
#include "alamo/core/ascii.hpp"
#include "alamo/core/profile.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/data/game_database.hpp"  // load_tactical_ai_data
#include "alamo/galactic/campaign.hpp"
#include "alamo/galactic/galactic_rules.hpp"
#include "alamo/jobs/job_system.hpp"
#include "alamo/lua/object_bridge.hpp"
#include "alamo/objects/game_object_types.hpp"
#include "alamo/sim/battle_object_bridge.hpp"  // ref2 t04
#include "alamo/sim/battle_script_hooks.hpp"  // #815
#include "alamo/sim/game_modes.hpp"
#include "alamo/sim/sim_host.hpp"

namespace alamo::sim {

namespace {

constexpr uint32_t kStandinInterval = 60;  // the S10 stand-in cadence (BattleConfig::order_interval default)

std::atomic<uint64_t> g_lane_live_reads{0};       // ref5 t06 [diagnostic]
std::atomic<const char*> g_lane_live_first{nullptr};
std::atomic<uint64_t> g_lane_battles{0}, g_lane_mismatches{0}, g_lane_refused_spawns{0};  // #634 [diagnostic]
std::atomic<uint64_t> g_lane_threaded_jobs{0}, g_lane_inline_jobs{0};                       // #752 [diagnostic]
// #634: the AI whose lane code this thread runs (BattleAi::set_thinking; carried into fan-outs by lane_context_pf)
thread_local const BattleAi* t_lane_ai = nullptr;
struct LaneContext {
    const BattleAi* ai = nullptr;
    const ai::tactical::BattleFacts* snapshot = nullptr;
    static LaneContext now() { return {t_lane_ai, ai::tactical::BattleFacts::snapshot_owner()}; }
};
// this thread runs with `ctx` until the scope ends (then with what it had); one level per fan-out body
class LaneContextScope {
public:
    explicit LaneContextScope(const LaneContext& ctx) : prev_(LaneContext::now()) { set(ctx); }
    ~LaneContextScope() { set(prev_); }
    LaneContextScope(const LaneContextScope&) = delete;
    LaneContextScope& operator=(const LaneContextScope&) = delete;

private:
    static void set(const LaneContext& c) {
        t_lane_ai = c.ai;
        ai::tactical::BattleFacts::set_snapshot_owner(c.snapshot);
    }
    LaneContext prev_;
};
// a crossing of the lane boundary: counted (headless exits 3 on any) and, in a debug build, an assert
void count_lane_crossing(const char* what) {
    const char* none = nullptr;
    g_lane_live_first.compare_exchange_strong(none, what);
    g_lane_live_reads.fetch_add(1);
    assert(false && "AI lane code crossed the lane boundary (BattleAi::lane_live_read / lane_command)");
}
}  // namespace

uint64_t ai_lane_live_reads(const char** first) {
    if (first) *first = g_lane_live_first.load();
    return g_lane_live_reads.load();
}
AiLaneCounts ai_lane_counts() {
    return {g_lane_battles.load(), g_lane_mismatches.load(), g_lane_refused_spawns.load(), g_lane_threaded_jobs.load(),
            g_lane_inline_jobs.load()};
}
ParallelFor ai_lane_context_pf(ParallelFor inner) {  // the AI's goal candidates, its solves
    return [inner = std::move(inner)](uint32_t n, uint32_t grain, const RangeFn& fn) {
        const LaneContext ctx = LaneContext::now();
        inner(n, grain, [&ctx, &fn](uint32_t b, uint32_t e) {
            const LaneContextScope scope(ctx);
            fn(b, e);
        });
    };
}

void BattleAi::lane_live_read(const char* what) const {
    if (lane_thinking()) count_lane_crossing(what);
}
void BattleAi::set_thinking(bool on) {
    t_lane_ai = on ? this : (t_lane_ai == this ? nullptr : t_lane_ai);
    facts_.set_snapshot(on && view_.valid);
}
bool BattleAi::lane_thinking() const { return t_lane_ai == this; }
void BattleAi::count_mismatch() {
    ++lane_mismatch_;
    g_lane_mismatches.fetch_add(1);
}

// #636: the AI lane's thread. One per BattleAi, one job at a time, inside ScopedPriority(Ai): what it fans out is AI work
// (helpers run critical work between its chunks) and it is never a job-system worker (lua_vm.hpp "Threading").
class BattleAi::LaneThread {
public:
    explicit LaneThread(jobs::JobSystem& js) : js_(js), thread_([this] { loop(); }) {}
    ~LaneThread() {
        {
            std::lock_guard<std::mutex> lock(mu_);
            stop_ = true;
        }
        wake_.notify_all();
        thread_.join();
    }
    LaneThread(const LaneThread&) = delete;
    LaneThread& operator=(const LaneThread&) = delete;
    void run(std::function<void()> job) {
        {
            std::lock_guard<std::mutex> lock(mu_);
            job_ = std::move(job);
            busy_ = true;
        }
        wake_.notify_all();
    }
    void wait() {
        std::unique_lock<std::mutex> lock(mu_);
        done_.wait(lock, [this] { return !busy_; });
        if (std::exception_ptr err = std::exchange(err_, nullptr)) std::rethrow_exception(err);
    }

private:
    void loop() {
        diagnostics::WatchThread watch(diagnostics::ThreadRole::BattleAI);
        const jobs::ScopedPriority priority(js_, jobs::Priority::Ai);
        for (;;) {
            std::function<void()> job;
            {
                std::unique_lock<std::mutex> lock(mu_);
                wake_.wait(lock, [this] { return stop_ || job_; });
                if (!job_) return;  // stopped
                job = std::move(job_);
                job_ = nullptr;
            }
            diagnostics::Work busy;
            std::exception_ptr err;
            try {
                job();
            } catch (...) {
                err = std::current_exception();  // rethrown by wait() on the joining thread
            }
            {
                std::lock_guard<std::mutex> lock(mu_);
                err_ = err;
                busy_ = false;
            }
            done_.notify_all();
        }
    }
    jobs::JobSystem& js_;
    std::mutex mu_;
    std::condition_variable wake_, done_;
    std::function<void()> job_;
    std::exception_ptr err_;
    bool busy_ = false, stop_ = false;
    std::thread thread_;  // last: started once the rest is constructed
};

std::string default_tactical_ai_type(int32_t player, const galactic::GalacticSim& g, std::string_view campaign_type) {
    if (player < 0 || static_cast<size_t>(player) >= g.players().size()) return {};
    const galactic::PlayerState& ps = g.players()[static_cast<size_t>(player)];
    if (ps.human || ps.faction >= g.rules().factions.size()) return {};
    const galactic::FactionRules& f = g.rules().factions[ps.faction];
    if (f.is_neutral) return {};
    // The campaign has already resolved this name. Even "None" can define tactical scripts.
    if (!f.is_playable) return std::string(campaign_type);
    if (f.basic_ai.empty() || ai::ai_iequal(f.basic_ai, "None")) return {};
    return f.basic_ai;
}

void load_tactical_ai_data(TacticalAiSetup& s, const FileProvider& files, const data::GameConstants* gc,
                           const std::function<std::vector<std::string>(std::string_view)>& list) {
    if (list) {
        s.space_plans = at::tactical_plan_files(at::TacticalMode::Space, list);
        s.land_plans = at::tactical_plan_files(at::TacticalMode::Land, list);
    }
    s.difficulties = at::load_tactical_ai_difficulties(files);
    if (gc) s.constants.load(*gc);
}

BattleAi::BattleAi(TacticalBattle& battle, TacticalMode& mode, SimHost& host)
    : b_(&battle), mode_(&mode), host_(&host) {}

std::function<void(at::PerceptionWorld&)> BattleAi::snapshot_reader(TacticalBattle& battle, TacticalMode& mode, SimHost& host) {
    auto reader = std::shared_ptr<BattleAi>(new BattleAi(battle, mode, host));
    return [reader, objects = std::vector<at::TacticalAiObject>{}](at::PerceptionWorld& w) mutable {
        reader->fill(w, objects);
        w.frame = reader->b_->frame();
        w.index();
    };
}

BattleAi::BattleAi(TacticalBattle& battle, TacticalMode& mode, SimHost& host, const TacticalAiSetup& setup)
    : BattleAi(battle, mode, host) {
    // #414: map objects drew both stamps at UNIT_AI vf7 Attach. A save can precede the first
    // perception fill, so put them in battle.ai now. Loading replaces the rebuild's stamps.
    for (const auto& stamp : battle.take_unit_ai_stamps()) {
        unit_ai_stamps_.emplace(stamp.id, stamp.reprojection_check);
        unit_ai_second_.emplace(stamp.id, stamp.second);
    }
    const galactic::GalacticSim& g = *b_->galaxy();
    at::TacticalAiConfig cfg;
    cfg.mode = b_->is_space() ? at::TacticalMode::Space : at::TacticalMode::Land;
    cfg.difficulties = setup.difficulties;
    cfg.attacker = b_->request().info.attacker;
    cfg.defender = b_->request().info.defender;
    // t48: the port's skirmish battles also run under a galaxy, but are not campaign battles. t50: that holds for land skirmish
    // too now that it has its skirmish base (TacticalBattle::bt_skirmish_base): the shipped skirmish equations and plans run.
    cfg.campaign = !b_->config().skirmish;
    cfg.constants = setup.constants;
    cfg.log_decisions = setup.log_decisions;
    cfg.game_seed = host.session_seed();  // A2 tactical: perception '#' reseed (AI_GALACTIC_3 §7.3)
    cfg.lua_gc_pf = host.parallel_for();  // scheduled Lua collections on the host's job system
    cfg.background = jobs::make_background_start(host.jobs());  // background path recomputes
    cfg.path_latency = setup.path_latency;
    cfg.stagger = setup.stagger;  // OPT2 t01
    // bkx1 t01 (BKX1_CADENCE_RE §2 [H]): the goal quota's N - H over the global PlayerList, as galactic
    {
        std::vector<ai::QuotaPlayer> qp;
        for (const galactic::PlayerState& ps : g.players()) qp.push_back({ps.faction, ps.human});
        const auto& factions = g.rules().factions;
        cfg.quota_players = ai::goal_quota_players(qp, factions.size(), [&factions](size_t f) { return std::string_view(factions[f].name); });
    }
    // goal candidates' perception values; slot-10 solves. #634: with the lane on, run with the caller's lane context.
    cfg.pf = setup.ai_lane ? ai_lane_context_pf(host.parallel_for()) : host.parallel_for();
    cfg.pp_streams = setup.pp_streams;  // OPT2 t10
    cfg.plan_retest = setup.plan_retest;  // skai t15
    cfg.pp_latency = setup.pp_latency;
    cfg.ai_lane = setup.ai_lane;  // sp3
    cfg.k_ai = setup.k_ai == 0 ? 1 : setup.k_ai;
    cfg.amortize_ai = setup.amortize_ai;
    // A2 tactical (§3.2). One source with the battle's land count (TacticalBattle::population_used reads the
    // catalog's GameConstants value).
    allow_reinforcement_fraction_ = b_->catalog() ? b_->catalog()->allow_reinforcement_fraction() : setup.constants.allow_reinforcement_percentage;
    use_reinforcement_points_ = setup.constants.use_reinforcement_points;           // a1g t04 follow-up (land drops)
    // the threat grid's box is the fog box (AI_TACTICAL_PERCEPTION §4.1): one source, TacticalBattle::map_extents
    const tactical::Aabb bb = b_->map_extents(mode, TacticalBattle::ExtentsUse::Perception);
    cfg.map = {bb.min.x, bb.min.y, bb.max.x, bb.max.y};
#ifdef ALAMO_AI_TACTICAL_HAVE_TERRAIN
    if (!b_->is_space()) zones_ = at::hint_zones_from_map(b_->map());
    if (b_->is_space()) at::space_region_bounds(b_->map(), cfg.region_map);  // A1_READINGS §8: the camera box
#endif
    zone_locator_.build(zones_);
    cfg.zones = zones_;
    cfg.plan_files = b_->is_space() ? setup.space_plans : setup.land_plans;
    const uint32_t players = host.players();
    ai_side_.assign(players, 0);
    for (uint32_t p = 0; p < players; ++p) {
        lua::LuaPlayerSetup ls;
        if (p < g.players().size()) {
            const galactic::PlayerState& ps = g.players()[p];
            if (ps.faction < g.rules().factions.size()) {
                ls.faction = g.rules().factions[ps.faction].name;
                ls.neutral = g.rules().factions[ps.faction].is_neutral;
            }
            ls.human = ps.human;
            ls.ai = ps.ai;
            ls.credits = g.credits(static_cast<int32_t>(p));
            const auto pi = static_cast<int32_t>(p);
            // a skirmish map battle's slots 2.. take part too.
            const bool participant = pi == cfg.attacker || pi == cfg.defender || (b_->skirmish_map() && b_->skirmish_slot_of(pi) >= 0);
            std::string_view campaign_type;
            if (cfg.campaign && p < setup.campaign_ai_types.size()) campaign_type = setup.campaign_ai_types[p];
            const std::string type = !participant ? std::string() : setup.ai_type ? setup.ai_type(pi, g)
                                                                                 : default_tactical_ai_type(pi, g, campaign_type);
            if (!type.empty()) {
                // skm2 t02 (SKIRMISH_SETUP §1: the slot's difficulty +0x158 -> the player's +0x3bc): the player's own entry,
                // else the setup's.
                const int32_t d = p < setup.player_difficulty.size() && setup.player_difficulty[p] >= 0 ? setup.player_difficulty[p] : setup.difficulty;
                cfg.players.push_back({pi, type, d});
                ai_side_[p] = 1;
            }
        }
        cfg.lua_players.push_back(ls);
    }
    {
        // the PlayerList of the goal quota = the players plus one per faction without a player (the galactic
        // AI's count, galactic_ai.cpp quota_players; a faction defined twice under one name counts once [port]).
        const auto& factions = g.rules().factions;
        auto n = static_cast<int32_t>(players);
        for (size_t f = 0; f < factions.size(); ++f) {
            bool seen = false;
            for (size_t k = 0; k < f && !seen; ++k) seen = ascii_iequals(factions[k].name, factions[f].name);
            for (uint32_t p = 0; p < players && p < g.players().size(); ++p) seen = seen || g.players()[p].faction == f;
            n += seen ? 0 : 1;
        }
        cfg.player_list_size = n;
    }
    if (setup.ai_lane) g_lane_battles.fetch_add(1);  // #634
    world_ = std::make_unique<at::TacticalAiWorld>(mode.primary(), &mode.types(), setup.files, host.random(), *setup.defs,
                                                   *setup.equations, *this, std::move(cfg));
    lua::ObjectBridge& br = world_->object_bridge();
    TacticalBattle* bt = b_;  // abilities / ability_frame: make_object_bridge below
    // OI follow-up t03 (A1_READINGS §28.9): this bridge's shares of the movement lock - Lock_Current_Orders, and the
    // locomotor's forced-move term while a Divert is the unit's current move (goal unchanged, not yet arrived).
    // sp3 slice 4e: with the lane on, from the facts published with the AI's batch (the bridge belongs to the AI lane).
    bt->set_script_movement_lock(this, [this, bt, &br](objects::ObjectId id) {
        const auto goal = [bt](objects::ObjectId u, Vec3& g) {
            if (!bt->movement_system()->has_unit(u)) return false;
            const auto v = bt->movement_system()->view(u);
            if (!v.has_goal || v.arrived) return false;
            g = Vec3{v.order_goal.x, v.order_goal.y, 0.0f};
            return true;
        };
        if (world_->ai_lane()) return lua::script_movement_locked(std::span<const lua::ScriptLockFact>(lane_locks_), id, goal);
        return lua::script_movement_locked(br, id, goal);
    });
    // Prevent_All_Fire / Suspend_Locomotor / Set_Cannot_Be_Killed / Override_Max_Speed of the AI VMs' objects.
    // [port] With the AI lane on the bridge belongs to the lane thread and its facts are not published for these (the lock
    // facts are saved state; a new fact would change the lane save format): the setters are then stored only.
    bt->set_script_unit_control(this, [this, &br](objects::ObjectId id) {
        TacticalBattle::ScriptUnitControl c;
        if (world_->ai_lane()) return c;
        if (const lua::ScriptObjectState* s = br.find_state(id)) {
            c.no_fire = s->prevent_all_fire;
            c.loco_suspended = s->locomotor_suspended;
            c.cannot_die = s->cannot_be_killed;
            c.max_speed = s->max_speed_override;
            c.limbo = s->in_limbo;
            c.capture_disabled = s->capture_disabled;
        }
        return c;
    });

    // the battle lifecycle of the AI VMs (Spawn_Unit, companies, Take_Damage, Change_Owner, Despawn) through the
    // battle, the same factory as the story VMs' bridge; before, only Change_Owner went through the battle (OI host) and the
    // rest wrote the bare store. [port] With the AI lane on the VMs' handles are the snapshot store's and their scripts run
    // off the critical lane, so every lifecycle call is refused there (no shipped AI script makes one).
    TacticalMode* owner_mode = &mode;
    make_object_bridge(*bt, [owner_mode] { return owner_mode; }, br, [this] { return !world_->ai_lane(); });
    // #815: the AI VMs' battle hooks from the one wiring the story VMs use (battle_script_hooks.hpp; which hook each VM
    // gets is its table). Ids: the battle mode's store; a handle that does not exist there is kNoObjectId.
    objects::ObjectStore* ast = &mode.primary();
    {
        BattleScriptHookSource src;
        src.battle = [bt] { return bt; };
        src.mode = [owner_mode] { return owner_mode; };
        src.id_of = [ast](objects::ObjectHandle o) { return ast->exists(o) ? ast->id(o) : objects::kNoObjectId; };
        src.host = &host;
        // Divert / Is_On_Diversion of the AI scripts (L1_S4_REMAINING §2.3): the AI's move order, and the fighters' (S7 t22).
        src.move_to = [this, ast](objects::ObjectHandle u, Vec3 p) {
            if (!ast->alive(u)) return false;
            const objects::ObjectId id = ast->id(u);
            if (!b_->ai_move_unit(*mode_, host_->random().synced(), id, p.x, p.y)) return false;
            if (!b_->movement_locked(id)) b_->fighter_order(std::span<const objects::ObjectId>(&id, 1), 0, Vec3{p.x, p.y, 0.0f});  // S7 t22
            return true;
        };
        // #816: Get_Bribe_Cost's battle planet (ref5 t04, §2.8), the story VMs' rule; read from the capture with the lane on.
        src.battle_planet_corruption = [this] { return battle_planet_corruption_live(); };
        BattleScriptHookSlots slots{br, script_hooks_};
        slots.fog = &fog_hooks_;
        wire_battle_script_hooks(BattleVm::Ai, std::move(src), slots);
    }
    // #816: Get_Name of the AI VMs (the host's ship names; before, CampaignBattles::ai_begin set it after construction).
    br.ship_name = lane_ship_name(std::move(br.ship_name));
    // sp3 slice 4e / #634: with the AI lane the reads answer from the captured view (the AI's handles are the snapshot
    // store's), in front of the live battle's answer.
    br.is_enemy = [this, f = std::move(br.is_enemy)](int32_t x, int32_t y) {
        if (!lane_view()) return f(x, y);
        return x >= 0 && x < 256 && view_hostile(static_cast<uint8_t>(x), y);
    };
    br.representative_type = [this, f = std::move(br.representative_type)](objects::ObjectHandle o) {
        if (lane_view()) {
            const objects::ObjectStore& vs = world_->view_store();
            if (!vs.exists(o)) return objects::kNone;
            const objects::ObjectId id = vs.id(o);
            for (const LaneView::Team& t : view_.teams)
                if (t.id == id) return t.rep_type;
            return objects::kNone;
        }
        return f(o);
    };
    br.team_company_type = [this, f = std::move(br.team_company_type)](objects::ObjectHandle o) {
        if (lane_view()) {
            const objects::ObjectStore& vs = world_->view_store();
            if (!vs.exists(o)) return objects::kNone;
            const objects::ObjectId id = vs.id(o);
            for (const LaneView::Team& t : view_.teams)
                if (t.id == id) return t.company_type;
            return objects::kNone;
        }
        return f(o);
    };
    br.map_hint = [this, f = std::move(br.map_hint)](objects::ObjectHandle o) {
        if (lane_view()) {  // #634: the captured hints
            const objects::ObjectStore& vs = world_->view_store();
            if (!vs.exists(o)) return std::string_view();
            const objects::ObjectId id = vs.id(o);
            const auto& v = view_.map_hints;
            const auto it = std::lower_bound(v.begin(), v.end(), id,
                                             [](const std::pair<objects::ObjectId, std::string>& e, objects::ObjectId k) { return e.first < k; });
            return it != v.end() && it->first == id ? std::string_view(it->second) : std::string_view();
        }
        return f(o);
    };
    br.reinforce_facing = [this, f = std::move(br.reinforce_facing)](int32_t player) {
        if (!lane_view() || view_.drop_facing.empty()) return f(player);
        const size_t n = view_.drop_facing.size() - 1;  // #634: the captured records; the last: no side
        return view_.drop_facing[player >= 0 && static_cast<size_t>(player) < n ? static_cast<size_t>(player) : n];
    };
    br.order_finished = [this, f = std::move(br.order_finished)](objects::ObjectId id, uint32_t serial) {
        if (lane_view()) {
            if (const LaneView::Unit* u = view_unit(id)) return !u->mv || !u->has_goal;
            return std::ranges::none_of(view_.teams, [&](const LaneView::Team& t) { return t.id == id && t.moving; });
        }
        return f(id, serial);
    };
    script_hooks_.move_goal = [this, f = std::move(script_hooks_.move_goal)](objects::ObjectHandle u, Vec3& goal) {
        if (lane_view()) {
            const objects::ObjectStore& vs = world_->view_store();
            const LaneView::Unit* v = vs.alive(u) ? view_unit(vs.id(u)) : nullptr;
            if (!v || !v->mv || !v->has_goal) return false;
            goal = Vec3{v->gx, v->gy, 0.0f};
            return true;
        }
        return f(u, goal);
    };
    // REMAINING_GAPS §4.2: movement threat mode reads the AI threat grid (point danger 0x653ff0) for the order's owner.
    // #633: with the AI lane on, the copy published as of the last collected job (the live grid changes inside think()).
    bt->movement_system()->set_threat_fn([this](int32_t owner, mv::V2 p) {
        return world_->ai_lane() ? world_->point_danger_from(lane_danger_, owner, p.x, p.y) : world_->point_danger(owner, p.x, p.y);
    });
    world_->set_global_values(host.global_values());  // the session-wide GlobalValue table (L1_S4_REMAINING §1.5)
    // the AI VMs' FogOfWar.* (Reveal_All in BurnUnits' fire sale, Reveal, Temporary_Reveal) run on the battle's fog, as the
    // story VMs' (CampaignBattles::story_begin); before, `fog` stayed null and every call was a "Command only valid in a
    // tactical game" SCRIPT ERROR. Null when the battle runs without fog (BattleConfig::fog).
    // [port] the AI VMs' FOWCells handles are not in the save (none of the shipped AI scripts keeps one).
    bt->bind_script_fog(fog_hooks_);  // ref3 t06
    script_hooks_.fog = &fog_hooks_;
    br.script_hooks = &script_hooks_;
    // --- fog of war (owner: fog agent): FOW refog (a cell of a player's grid regrew to 0) -> threat-grid refog at
    // the FOW cell centre (FOG_OF_WAR §4.3, AI_TACTICAL_PERCEPTION §4.7). Cleared in the destructor. ---
    // #633: with the AI lane on, queued for the next AI slot.
    b_->set_fog_refog([this](int32_t player, uint32_t, float x, float y) {
        if (world_->ai_lane()) lane_pushes_.push_back({LanePushKind::Refog, player, 0, false, x, y});
        else world_->refog(player, x, y);
    });
    // #539: DEPLOY's leave ends the unit's object follow (TacticalBattle::set_formation_leave). Cleared in the destructor.
    b_->set_formation_leave([this](objects::ObjectId id) { follow_drop({id}); });
    // S7 t31 (AI_TACTICAL §7.3.3 items 1-2): signal 0xb from every host (AI orders, human commands, story orders, Activate_Ability
    // of any VM) reaches this world's ability / movement blocks; this world's Activate_Ability raises it through the battle.
    // #633: with the AI lane on, the signal reaches the world at the next AI slot (one snapshot later).
    order_listener_ = b_->add_order_replaced_listener([this](objects::ObjectId id) {
        if (world_->ai_lane()) lane_pushes_.push_back({LanePushKind::OrderReplaced, static_cast<int32_t>(id), 0, false, 0.0f, 0.0f});
        else world_->order_replaced(static_cast<int32_t>(id));
    });
    bind_lane_effects();
    if (world_->ai_lane()) {
        wrap_lane_hooks();
        // A spawned object is used at once (its handle): not available off the critical lane (no shipped AI script spawns).
        br.spawn = [this, f = br.spawn](const objects::SpawnParams& p, lua::ScriptSpawn kind) {  // #825: the Script kind
            if (kind != lua::ScriptSpawn::Script || !lane_view()) return f(p, kind);
            ++lane_refused_spawns_;
            g_lane_refused_spawns.fetch_add(1);
            return objects::ObjectHandle{};
        };
    }
    wire_facts();  // ref5 t07
}

BattleAi::~BattleAi() {
    if (!world_) return;
    try {
        lane_join();  // #636: never destroy the world under a running job
    } catch (...) {  // a job's exception: the destructor does not throw
    }
    b_->remove_order_replaced_listener(order_listener_);
    if (b_->movement_system()) b_->movement_system()->set_threat_fn({});  // the battle outlives its AI
    b_->set_script_movement_lock(this, {});
    b_->set_script_unit_control(this, {});
    b_->set_fog_refog({});  // fog: the battle outlives its AI (CampaignBattles resets ai_ first)
    b_->set_formation_leave({});  // #539
}

bool BattleAi::start(std::vector<std::string>* diag, ai::PlanPrebuild* ahead) {
    if (!world_->load_plans(diag, ahead) && diag) diag->push_back("tactical AI: no plan loaded");
    if (!world_->ai_lane()) {
        const bool ok = world_->start(diag);
        set_build_time_multipliers();
        return ok;
    }
    // sp3 slice 4c: the start scripts (critical lane, before the first AI slot) read a view captured now, and what they
    // queue is collected at once (no job is pending yet: the first update would otherwise drop it).
    capture_lane_view();
    lane_job_.frame = host_->frame();  // #632: the start scripts' writes are stamped like a job's
    lane_job_.seq0 = lane_seq_;
    struct StartScope {
        BattleAi& a;
        explicit StartScope(BattleAi& ai) : a(ai) {
            a.lane_job_.open = true;
            a.set_thinking(true);
        }
        ~StartScope() {
            a.set_thinking(false);
            a.lane_job_.open = false;
        }
        StartScope(const StartScope&) = delete;
        StartScope& operator=(const StartScope&) = delete;
    };
    bool ok = false;
    {
        const StartScope scope(*this);  // the start scripts read only the view; unwinds cleanly on throw
        ok = world_->start(diag);
        set_thinking(false);
        set_build_time_multipliers();
        queue_global_writes();  // slice 4e (part 3)
    }
    lane_publish_copies();  // #633: what movement and Prevent_AI_Usage read until the first job is collected
    lane_rebuild_difficulty();  // #634
    lane_seq_ += static_cast<uint32_t>(lane_job_.batch.size());
    for (cmd::Command& c : lane_job_.batch) lane_batch_.push_back(std::move(c));
    lane_job_.batch.clear();
    lane_locks_ = world_->object_bridge().script_lock_facts();  // slice 4e
    return ok;
}

// skm1 t04 (SKIRMISH_SETUP 0x496f00): the tactical build queue's AI difficulty factor, for the non-human players the world
// created an AI for (TacticalAiWorld::build_time_multiplier); everyone else 1.0.
void BattleAi::set_build_time_multipliers() {
    const auto& gps = b_->galaxy()->players();
    for (uint32_t p = 0; p < host_->players(); ++p) {
        const auto pi = static_cast<int32_t>(p);
        b_->set_ai_build_time_multiplier(pi, p < gps.size() && !gps[p].human && controls(pi) ? world_->build_time_multiplier(pi) : 1.0f);
    }
}

bool BattleAi::controls(int32_t player) const {
    return player >= 0 && static_cast<size_t>(player) < ai_side_.size() && ai_side_[static_cast<size_t>(player)] && world_->is_ai_player(player);
}

void BattleAi::update() {
    if (b_->finished()) return;
    follow_service();
    if (world_->ai_lane()) {  // sp3 t02
        lane_collect();
        lane_deliver_pushes();  // #633: before the snapshot the job reads
        capture_lane_view();
        world_->set_lane_global_overlay(global_overlay());  // slice 4e (part 3)
        world_->publish(static_cast<int64_t>(host_->frame()), b_->frame());
        lane_job_.pending = true;
        lane_job_.frame = host_->frame();
        lane_job_.seq0 = lane_seq_;  // #632: the job's own sequence base (lane_seq_ moves at collect)
        lane_job_.open = true;
        lane_job_.batch.clear();
        // #636: on the AI lane's own thread (AI priority) while the critical lane runs on; inline with 0 workers (a
        // critical waiter never runs AI work) and in a battle whose Evaluate_In_Galactic_Context evaluates (a campaign
        // battle with a conflict planet: the equations read the live galaxy, which the battle's charges, Add_Credits and
        // the AI's own credit releases write between AI slots). Joined at collect, lane_sync, the end of the battle and
        // the destructor.
        jobs::JobSystem& js = host_->jobs();
        const lua::TacticalGalacticContext* galaxy = world_->player_world().tactical_galactic();
        if (js.serial() || (galaxy && galaxy->target >= 0 && galaxy->source.resolver)) {
            g_lane_inline_jobs.fetch_add(1);
            lane_job_body();
        } else {
            g_lane_threaded_jobs.fetch_add(1);
            if (!lane_thread_) lane_thread_ = std::make_unique<LaneThread>(js);
            lane_wait_ = [t = lane_thread_.get()] { t->wait(); };
            lane_thread_->run([this] { lane_job_body(); });
        }
    } else {
        world_->update(static_cast<int64_t>(host_->frame()), b_->frame());
#ifdef ALAMO_DEV_TOOLS
        publish_assignment();
#endif
    }
    standin_orders();
}

cmd::Command BattleAi::lane_command(uint16_t player) {
    if (!lane_job_.open) count_lane_crossing("lane write outside an AI job (its tick and sequence)");
    cmd::Command c;
    c.header.player = player;
    c.header.source = cmd::CommandSource::AI;
    c.header.sequence = lane_job_.seq0 + static_cast<uint32_t>(lane_job_.batch.size());  // every lane write joins the batch
    c.header.issue_tick = lane_job_.frame;
    c.header.scheduled_tick = lane_job_.frame + world_->k_ai();
    return c;
}

void BattleAi::lane_job_body() {
    world_->claim_scripts();  // #636: this thread owns the Lua VMs while it thinks
    struct Thinking {  // from here to the end of think() no host answer reads the battle (also when think() throws)
        BattleAi& a;
        explicit Thinking(BattleAi& ai) : a(ai) { a.set_thinking(true); }
        ~Thinking() { a.set_thinking(false); }
        Thinking(const Thinking&) = delete;
        Thinking& operator=(const Thinking&) = delete;
    };
    {
        const Thinking thinking(*this);
        world_->think();
    }
    lane_job_.locks = world_->object_bridge().script_lock_facts();  // slice 4e: published at collect
    queue_global_writes();
    // #748: the digest's tree hash fans out (hash_parts / hash_blocks), as the lane-off CRC's does (CrcRegistry::capture);
    // from this thread its chunks are AI work. The bytes never depend on the fan-out.
    StateHasher h;
    h.set_parallel(&host_->parallel_for());
    world_->hash(h);
    lane_job_.digest = h.digest();
}

// the Lua VMs follow the job: the AI lane's thread claims them when the job starts, the joining (sim) thread back
// here (pushes, publish and start scripts run Lua on the sim thread between jobs)
void BattleAi::lane_join() {
    if (lane_wait_) {
        const std::function<void()> wait = std::move(lane_wait_);
        lane_wait_ = nullptr;
        try {
            ALAMO_PROFILE_SCOPE("tac.ai.lane_wait");  // #748: the critical lane waiting for the AI job (wall clock only)
            wait();  // rethrows what the job threw
        } catch (...) {
            lane_job_.pending = false;
            lane_job_.open = false;
            world_->claim_scripts();
            throw;
        }
    }
    if (world_->ai_lane()) {
        world_->claim_scripts();  // every join: the next one on the sim thread owns them again after a sync elsewhere
        publish_counts();
    }
}

void BattleAi::publish_counts() {
    diagnostics_.counts.orders = world_->orders_issued();
    diagnostics_.counts.rejected = world_->orders_rejected();
    diagnostics_.counts.decisions = world_->decision_log().size();
    diagnostics_.counts.lua_errors = world_->lua_errors();
}

BattleAi::WorldCounts BattleAi::world_counts() const {
    if (world_->ai_lane()) return diagnostics_.counts;
    return {world_->orders_issued(), world_->orders_rejected(), world_->decision_log().size(), world_->lua_errors()};  // live
}

void BattleAi::lane_sync() { lane_join(); }

void BattleAi::lane_collect() {
    ALAMO_PROFILE_SCOPE("tac.ai.collect");
    lane_join();  // #636
    if (!lane_job_.pending) return;
    lane_job_.pending = false;
    lane_job_.open = false;
    lane_seq_ = lane_job_.seq0 + static_cast<uint32_t>(lane_job_.batch.size());  // #632: published with the batch
    for (cmd::Command& c : lane_job_.batch) lane_batch_.push_back(std::move(c));
    lane_job_.batch.clear();
    lane_digest_ = lane_job_.digest;
    lane_locks_ = std::move(lane_job_.locks);  // slice 4e
    lane_job_.locks.clear();
    lane_publish_copies();  // #633
}

void BattleAi::lane_publish_copies() {
    ALAMO_PROFILE_SCOPE("ai.lane.publish_copies");
    world_->danger_layers(lane_danger_);
    lane_prevent_answer_.resize(host_->players());
    for (uint32_t p = 0; p < host_->players(); ++p) lane_prevent_answer_[p] = world_->prevent_ai_answer(static_cast<int32_t>(p));
    world_->attack_positioning_ids(lane_attack_pos_);  // #634
    lane_hidden_ = world_->object_bridge().hidden_sub_object_map();
#ifdef ALAMO_DEV_TOOLS
    publish_assignment();
#endif
}

#ifdef ALAMO_DEV_TOOLS
void BattleAi::publish_assignment() {
    diagnostics_.unit = diagnostics_.requested;
    diagnostics_.requested = objects::kNoObjectId;
    if (diagnostics_.unit != objects::kNoObjectId) diagnostics_.assignment = world_->diagnostic_unit_owner(diagnostics_.unit);
}

std::string BattleAi::unit_assignment(objects::ObjectId id) const {
    diagnostics_.requested = id;
    return diagnostics_.unit == id ? diagnostics_.assignment : "waiting for AI update";
}
#endif

void BattleAi::lane_rebuild_difficulty() {  // #634: the world's, then the queued changes
    lane_difficulty_.resize(host_->players());
    for (uint32_t p = 0; p < host_->players(); ++p) lane_difficulty_[p] = world_->difficulty(static_cast<int32_t>(p));
    for (const LanePush& q : lane_pushes_)
        if (q.kind == LanePushKind::SetDifficulty && q.id >= 0 && static_cast<size_t>(q.id) < lane_difficulty_.size())
            lane_difficulty_[static_cast<size_t>(q.id)] = q.owner;
}

bool BattleAi::attack_positioning(objects::ObjectId id) const {
    if (!world_->ai_lane()) return world_->attack_positioning(static_cast<int32_t>(id));
    return std::binary_search(lane_attack_pos_.begin(), lane_attack_pos_.end(), static_cast<int32_t>(id));
}

std::function<std::string_view(objects::ObjectHandle)> BattleAi::lane_ship_name(std::function<std::string_view(objects::ObjectHandle)> live) {
    if (!world_->ai_lane()) return live;
    return [this, live = std::move(live)](objects::ObjectHandle o) {
        if (!lane_view()) return live ? live(o) : std::string_view();
        const objects::ObjectStore& vs = world_->view_store();
        if (!vs.exists(o)) return std::string_view();
        const auto it = view_.ship_names.find(vs.id(o));
        return it == view_.ship_names.end() ? std::string_view() : std::string_view(it->second);
    };
}

std::span<const std::string> BattleAi::hidden_sub_objects(objects::ObjectId id) const {
    if (!world_->ai_lane()) return world_->object_bridge().hidden_sub_objects(id);
    const auto it = lane_hidden_.find(id);
    return it == lane_hidden_.end() ? std::span<const std::string>() : std::span<const std::string>(it->second);
}


void BattleAi::divert_applied(objects::ObjectId id, bool moving, Vec3 goal) {
    const auto it = std::lower_bound(lane_locks_.begin(), lane_locks_.end(), id,
                                     [](const lua::ScriptLockFact& f, objects::ObjectId v) { return f.id < v; });
    if (it != lane_locks_.end() && it->id == id) {  // later orders of this batch and the players' find the unit locked
        it->diversion = moving ? lua::Diversion::Active : lua::Diversion::None;
        it->goal = goal;
    }
    lane_pushes_.push_back({LanePushKind::DivertApplied, static_cast<int32_t>(id), 0, moving, goal.x, goal.y});
}

void BattleAi::lane_deliver_pushes() {
    bool difficulty = false, diverted = false;
    for (const LanePush& p : lane_pushes_) {
        switch (p.kind) {
            case LanePushKind::OrderReplaced: world_->order_replaced(p.id); break;
            case LanePushKind::Refog: world_->refog(p.id, p.x, p.y); break;
            case LanePushKind::PreventAi:  // answered Done when queued
                if (world_->prevent_ai_usage(p.id, p.owner, p.on) != lua::PreventAiResult::Done) count_mismatch();
                break;
            case LanePushKind::SetDifficulty:  // answered true when queued
                if (world_->set_difficulty(p.id, p.owner)) difficulty = true;
                else count_mismatch();
                break;
            case LanePushKind::DivertApplied: {
                const lua::RemainingObjectState* s = world_->object_bridge().find_remaining_state(p.id);
                if (!s || s->diversion != lua::Diversion::Pending) break;  // the object is gone
                auto& state = world_->object_bridge().remaining_state(p.id);
                state.diversion = p.on ? lua::Diversion::Active : lua::Diversion::None;
                state.divert_goal = {p.x, p.y, 0.0f};
                diverted = true;
                break;
            }
            default: break;  // a loaded save's unknown kind
        }
    }
    lane_pushes_.clear();
    // The collected job's facts are older than the apply.
    if (diverted) lane_locks_ = world_->object_bridge().script_lock_facts();
    if (difficulty) set_build_time_multipliers();
}

lua::PreventAiResult BattleAi::prevent_ai_usage(objects::ObjectId id, int32_t owner, bool on) {
    if (!world_->ai_lane()) return world_->prevent_ai_usage(static_cast<int32_t>(id), owner, on);
    const lua::PreventAiResult r = owner >= 0 && static_cast<size_t>(owner) < lane_prevent_answer_.size()
                                       ? lane_prevent_answer_[static_cast<size_t>(owner)]
                                       : lua::PreventAiResult::NoAiPlayer;
    if (r != lua::PreventAiResult::Done) return r;
    lane_pushes_.push_back({LanePushKind::PreventAi, static_cast<int32_t>(id), owner, on, 0.0f, 0.0f});
    return lua::PreventAiResult::Done;
}

void BattleAi::end() {
    lane_sync();  // #636: the running job finished, its VMs back on this thread
    world_->end_battle();
}

bool BattleAi::set_difficulty(int32_t player, int32_t difficulty) {
    if (!world_->ai_lane()) {
        if (!controls(player) || !world_->set_difficulty(player, difficulty)) return false;
        set_build_time_multipliers();
        return true;
    }
    // #634: queued for the next AI slot like the other pushes (the build-time multipliers follow at the delivery); the
    // answer from the AI flags published at collect and the difficulties set so far
    const auto pi = static_cast<size_t>(player);
    if (player < 0 || pi >= ai_side_.size() || !ai_side_[pi] || pi >= lane_prevent_answer_.size() ||
        lane_prevent_answer_[pi] == lua::PreventAiResult::NoAiPlayer || pi >= lane_difficulty_.size())
        return false;
    const int32_t d = std::clamp(difficulty, 0, 2);
    if (lane_difficulty_[pi] == d) return false;
    lane_difficulty_[pi] = d;
    lane_pushes_.push_back({LanePushKind::SetDifficulty, player, d, false, 0.0f, 0.0f});
    return true;
}

std::string BattleAi::summary() const {
    return "tactical AI: " + std::to_string(world_->orders_issued()) + " orders, " + std::to_string(world_->orders_rejected()) +
           " rejected, " + std::to_string(world_->decision_log().size()) + " decisions, " + std::to_string(world_->lua_errors().size()) +
           " Lua errors; executed" + [this] {
               std::string s;
               for (const auto& [k, v] : executed_) s += " " + k + " " + std::to_string(v.first + v.second);
               if (stale_) s += " (" + std::to_string(stale_) + " no-ops on dead targets)";
               return s;
           }();
}

// [port] The S10 stand-in (TacticalBattle::issue_orders) for the sides that have no tactical AI, on its own
// cadence; the players this AI controls are left out.
void BattleAi::standin_orders() {
    if (b_->frame() == 0 || (b_->frame() - 1) % kStandinInterval != 0) return;
    b_->issue_orders(*mode_, host_->random().synced(), [this](int32_t owner) { return controls(owner); });
}

}  // namespace alamo::sim
