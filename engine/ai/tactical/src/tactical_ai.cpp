// Tactical AI world (A1 stage 2). See tactical_ai.hpp for the services and tactical_ai_impl.hpp for shared state.
// [port] / [L] / [M] mark behaviour the RE docs do not fix.
#include "tactical_ai_impl.hpp"

namespace alamo::ai::tactical {

std::pair<uint32_t, uint32_t> ai_lane_seeds(uint32_t game_seed) {
    const uint64_t h = pp_mix(pp_mix(game_seed) ^ 0x41494C414E450001ull);  // "AILANE" salt
    return {static_cast<uint32_t>(h >> 32), static_cast<uint32_t>(h)};
}

// ================================================================ TacticalAiWorld

std::function<uint64_t(std::string_view)> tactical_category_resolver(const objects::GameObjectTypes* types) {
    if (!types) return {};  // TacticalPerception::init falls back to the built-in table
    return category_mask_from(types->enums());
}

TacticalAiWorld::TacticalAiWorld(objects::ObjectStore& store, const objects::GameObjectTypes* types, const FileProvider* files,
                                 GameRandom& rng, const AiDefinitions& defs, const EquationSet& equations, TacticalAiHost& host,
                                 TacticalAiConfig cfg)
    : impl_(std::make_unique<Impl>(store, types, files, rng, defs, equations, host, std::move(cfg))) {
    Impl& w = *impl_;
    w.world.set_players(w.cfg.lua_players);
    w.pipeline.set_handler([&w](uint64_t, const cmd::Command& c) {
        w.pp_slice.clear();  // an order may change what the host answers
        if (c.header.player > 0xFFu) return cmd::RejectReason::InvalidPlayer;  // uint8_t sim ids; refuse, never truncate
        const auto player = static_cast<uint8_t>(c.header.player);
        const cmd::RejectReason r = w.host.execute(player, c.payload);
        ++w.orders;
        if (r != cmd::RejectReason::None) ++w.rejected;
        if (w.cfg.log_decisions && !w.in_world_order) w.log_script_order(player, c.payload, r);
        return r;
    });
    w.bridge.pipeline = &w.pipeline;
    PlanScriptRuntime::VmSetup setup;
    setup.host = [&w] {
        lua::LuaHost h;
        h.store = &w.store;
        h.types = w.types;
        h.rng = &w.rng;
        h.campaign = w.cfg.campaign;
        h.files = w.files;
        return h;
    };
    setup.prepare = [&w](lua::LuaVm& vm) {
        lua::attach_player_world(vm, &w.world);
        lua::attach_object_bridge(vm, &w.bridge);
        lua::attach_ai_host(vm, &w, -1);
        lua::attach_ai_tactical_host(vm, &w);
        // (OI lua: EvaluatePerception / Find_Nearest / position arguments accept AI targets and task forces through
        // the attached hosts; the perception shim is no longer installed.)
    };
    // #109: a prebuilt plan VM (prebuild_plans: the same four attachments, stand-in pointers) pointed at this world.
    setup.rebind = [&w](lua::LuaVm& vm) {
        lua::attach_player_world(vm, &w.world);
        lua::attach_object_bridge(vm, &w.bridge);
        lua::rebind_ai_host(vm, &w);
        lua::attach_ai_tactical_host(vm, &w);
    };
    w.runtime = std::make_unique<PlanScriptRuntime>(std::move(setup));
    w.perc.set_script_evaluator([&w](const EvalContext& c, std::string_view name, std::span<const Param> params, double& out) {
        return w.script_evaluate(c, name, params, out);
    });
    // Variable_Self.BudgetAllocation (AI_GALACTIC_TOKENS §9.3): the key (ai_budget_key, the AIGoalCategoryType value) looked
    // up among the budget's categories (AiDefinitions::category_value), that category's normalised weight; 0.0 otherwise.
    w.perc.set_budget_weight([&w](int32_t player, std::span<const Param> params) {
        const PlayerAi* pa = w.player_ai(player);
        if (!pa) return 0.0;
        const auto goal_category = [&w](std::string_view name) -> int64_t {
            const int32_t c = w.defs.find_category(name);
            return c >= 0 && static_cast<size_t>(c) < w.defs.category_value.size() ? w.defs.category_value[static_cast<size_t>(c)] : -1;
        };
        const int32_t key = ai_budget_key(params, goal_category, w.perc.config().category_mask);
        for (size_t c = 0; c < w.defs.category_value.size() && c < pa->ctx.budget.size(); ++c)
            if (w.defs.category_value[c] == key) return static_cast<double>(pa->ctx.budget.weight(static_cast<int32_t>(c)));
        return 0.0;
    });
    w.gate.start_game();
    // Shared perception: threat grid over the map, evaluator handles; land zone graph.
    TacticalPerceptionConfig pcfg;
    pcfg.category_mask = tactical_category_resolver(w.types);  // the loaded category enum (mods renumber it)
    w.perc.init(w.cfg.mode, w.cfg.constants, w.cfg.map, static_cast<uint32_t>(std::max<size_t>(w.cfg.lua_players.size(), 1)), w.cfg.zones,
                pcfg, w.cfg.pf);
    if (w.cfg.mode == TacticalMode::Land && !w.cfg.zones.empty()) w.zones.build(w.cfg.zones, w.cfg.pf);
}

TacticalAiWorld::~TacticalAiWorld() {
    if (!impl_) return;
    // A running planner solve reads this world's types, plans and team_types, so it ends before any of them goes (#2154).
    for (auto& a : impl_->ai)
        if (a) a->pp_job.cancel();
    for (auto& [id, p] : impl_->plans) p.vm.reset();
    for (auto& a : impl_->ai)
        if (a) a->fs_vm.reset();
    impl_->scripts.clear();
    impl_->runtime.reset();
    if (impl_->close_wait) impl_->close_wait();
}

void TacticalAiWorld::claim_scripts() {
    Impl& w = *impl_;
    for (const auto& pa : w.ai)
        if (pa && pa->fs_vm) pa->fs_vm->claim_ownership();
    for (const auto& [id, pi] : w.plans)
        if (pi.vm) pi.vm->claim_ownership();
    for (const auto& [key, e] : w.scripts.loaded_vms())
        if (e.vm) e.vm->claim_ownership();
    if (w.runtime) w.runtime->claim_vms();
}

void TacticalAiWorld::Impl::close_vms() {
    if (closing_vms.empty()) return;
    if (close_wait) std::exchange(close_wait, nullptr)();  // the job of an earlier update
    auto vms = std::make_shared<std::vector<std::unique_ptr<lua::LuaVm>>>(std::move(closing_vms));
    closing_vms.clear();
    if (cfg.background) close_wait = cfg.background([vms] { vms->clear(); });
}

std::function<void()> TacticalAiWorld::release_scripts() {
    Impl& w = *impl_;
    std::vector<std::unique_ptr<lua::LuaVm>> vms;
    for (auto& [id, p] : w.plans) vms.push_back(std::move(p.vm));
    for (auto& a : w.ai)
        if (a) vms.push_back(std::move(a->fs_vm));
    w.scripts.take_vms(vms);
    if (w.runtime) w.runtime->take_vms(vms);
    lua::prepare_detached_close(vms);
    vms.insert(vms.end(), std::make_move_iterator(w.closing_vms.begin()), std::make_move_iterator(w.closing_vms.end()));
    w.closing_vms.clear();
    std::function<void()> earlier = std::exchange(w.close_wait, nullptr);
    if (vms.empty()) return earlier;
    if (!w.cfg.background) {
        vms.clear();
        return {};
    }
    auto owned = std::make_shared<std::vector<std::unique_ptr<lua::LuaVm>>>(std::move(vms));
    std::function<void()> wait = w.cfg.background([owned] {
        ALAMO_PROFILE_SCOPE("lua.close.job");
        owned->clear();
    });
    if (!earlier) return wait;
    return [earlier = std::move(earlier), wait = std::move(wait)] {
        earlier();
        if (wait) wait();
    };
}

lua::ObjectBridge& TacticalAiWorld::object_bridge() { return impl_->bridge; }
const lua::ObjectBridge& TacticalAiWorld::object_bridge() const { return impl_->bridge; }
void TacticalAiWorld::set_global_values(lua::GlobalValueStore* store) { impl_->gv_store = store; }  // Int-final
void TacticalAiWorld::set_lane_global_overlay(std::vector<GlobalWrite> overlay) { impl_->gv_overlay = std::move(overlay); }
std::vector<TacticalAiWorld::GlobalWrite> TacticalAiWorld::take_lane_global_writes() {
    std::vector<GlobalWrite> out = std::move(impl_->gv_out);
    impl_->gv_out.clear();
    return out;
}
lua::LuaPlayerWorld& TacticalAiWorld::player_world() { return impl_->world; }
void TacticalAiWorld::attach_story_world(lua::LuaPlayerWorld* world) { impl_->story_world = impl_->cfg.ai_lane ? nullptr : world; }

bool TacticalAiWorld::load_plans(std::vector<std::string>* diagnostics, PlanPrebuild* ahead) {
    Impl& w = *impl_;
    if (!w.files) return false;
    if (ahead) return w.runtime->load(*ahead, *w.files, w.cfg.plan_files, w.defs, w.library, diagnostics, w.cfg.lua_gc_pf) > 0;
    return w.runtime->load(*w.files, w.cfg.plan_files, w.defs, w.library, diagnostics, w.cfg.lua_gc_pf) > 0;
}

std::unique_ptr<PlanPrebuild> TacticalAiWorld::prebuild_plans(objects::ObjectStore& store, const objects::GameObjectTypes* types,
                                                              const FileProvider& files, GameRandom& rng, bool campaign,
                                                              const AiDefinitions& defs, std::vector<std::string> plan_files,
                                                              const BackgroundStart& background) {
    // the constructor's VmSetup::host values, and prepare's four attachments with stand-in pointers: never followed (the
    // prebuild blocks the VMs' bindings) and replaced by rebind before the world uses a VM. Non-null, so each
    // attachment is the same registry entry the world's own prepare makes (attach_ai_host installs GlobalValue too).
    lua::LuaHost h;
    h.store = &store;
    h.types = types;
    h.rng = &rng;
    h.campaign = campaign;
    h.files = &files;
    static std::byte stand_in;
    auto prepare = [](lua::LuaVm& vm) {
        lua::attach_player_world(vm, reinterpret_cast<lua::LuaPlayerWorld*>(&stand_in));
        lua::attach_object_bridge(vm, reinterpret_cast<lua::ObjectBridge*>(&stand_in));
        lua::attach_ai_host(vm, reinterpret_cast<lua::AiScriptHost*>(&stand_in), -1);
        lua::attach_ai_tactical_host(vm, reinterpret_cast<lua::AiTacticalScriptHost*>(&stand_in));
    };
    return std::make_unique<PlanPrebuild>(h, prepare, files, std::move(plan_files), defs, background);
}

bool TacticalAiWorld::start(std::vector<std::string>* diagnostics) {
    Impl& w = *impl_;
    if (w.snap_store) *w.snap_store = *w.live_store;  // the start scripts read the battle as it is now (critical lane)
    if (w.cfg.ai_lane) w.refresh_gv_view();
    const AiMode mode = ai_mode_of(w.cfg.mode);
    const auto mi = static_cast<size_t>(mode);
    w.ai.clear();
    w.ai.resize(std::max<size_t>(w.cfg.lua_players.size(), 1));
    bool any = false;
    for (const TacticalAiPlayerConfig& pc : w.cfg.players) {
        if (pc.player < 0 || static_cast<size_t>(pc.player) >= w.ai.size()) continue;
        const AiPlayerTypeDef* type = w.defs.find_player(pc.ai_type);
        if (!type) {
            if (diagnostics) diagnostics->push_back("Unrecognized AI player type " + pc.ai_type);
            continue;
        }
        auto pa = std::make_unique<PlayerAi>(&w, pc.player, type, std::clamp(pc.difficulty, 0, 2));
        float sleep = 0.0f;
        const std::string& dname = type->difficulty[static_cast<size_t>(pa->difficulty)];
        for (const TacticalAiDifficulty& d : w.cfg.difficulties)
            if (ai_iequal(d.name, dname)) {
                sleep = w.cfg.mode == TacticalMode::Land ? d.land_goal_sleep : d.space_goal_sleep;
                pa->contrast_mult = w.cfg.mode == TacticalMode::Land ? d.land_contrast : d.space_contrast;  // A2 tactical
            }
        pa->build_time_mult = tactical_build_time_multiplier(w.cfg.difficulties, dname, w.cfg.mode);  // A2g t06
        std::vector<GoalSource> sources;
        for (const std::string& set_name : type->function_sets) {
            const GoalFunctionSet* set = w.defs.find_set(set_name);
            if (!set) {
                if (diagnostics) diagnostics->push_back(type->name + ": unknown function set " + set_name);
                continue;
            }
            for (const GoalFunctionEntry& e : set->entries)
                if (w.defs.goals[e.goal].mode == mode) sources.push_back({e.goal, e.function});
        }
        std::vector<uint32_t> templates;
        for (const std::string& t : type->templates[mi]) {
            const uint32_t i = w.defs.template_index(t);
            if (i == kAiNone) {
                if (diagnostics) diagnostics->push_back(type->name + ": unknown template " + t);
            } else {
                templates.push_back(i);
            }
        }
        PlayerAi& p = *pa;
        p.ctx.templates.init(w.defs, w.library, std::move(templates));
        p.ctx.budget.reset(w.defs.categories.size());
        GoalSystemConfig gcfg;
        // Slot 11: Land_ / Space_AI_Goal_Cycle_Sleep_Duration x FPS after a commit (Easy 15 s, §4.5).
        gcfg.sleep_frames = frames_trunc(static_cast<float>(kAiFps) * sleep);
        // AllowedTime with a PP = Goal::nominal_time (0x6c0450, tactical_nominal_time) x Build_Time_Delay_Tolerance,
        // as galactic (A2F_RE_READS §1.4 item 2) [H]. Tactical goals carry ETA 0 (accept_result) [H, A2H_T06_TACTICAL_ETA
        // §2.1], so the time tests (accept, Resolve time_ok: 0 < AllowedTime < ETA) never fail (§4); the value is hashed and
        // saved with the goal.
        gcfg.nominal_allowed_time = true;
        // skai t12 (AI_GALACTIC §1.6 step 5 [H]): the Commit limit's extension is the AIPlayerType's GoalSetExtensionSize
        // (default 2) in every mode: retail's first land skirmish commit starts two scouts and two Secure_Contestable
        // plans (SKAI_T06_LAND_RUNS §7); the config default 1 started one of each.
        gcfg.extra_goals_per_category = type->goal_set_extension_size;
        // Resolve may accept an old candidate again (GoalSystemConfig::reaccept_old_candidates) [H] in
        // both tactical modes (retail Geonosis keeps its first build plan when a Build_Refinery_Space goal outranks it;
        // the land and space goal systems share Resolve).
        gcfg.reaccept_old_candidates = true;
        // skai t15 (SKAI_T15_TARGET_CHOICE Q3 [H]) / #1530: a failed re-evaluation keeps the incumbent's desire in both land and space.
        gcfg.keep_desire_on_failed_eval = true;
        // bkx1 t01 (BKX1_CADENCE_RE §1 / §3 [H]): the battle goal systems run the galactic cadence (Service 0x6cacd0,
        // Init 0x6ca1f0): the first quota seeded from sources x max(1, targets), each slice ends at the quota.
        gcfg.retail_cadence = w.cfg.retail_cadence;
        // aitac t04 (BKG3_RE_ANSWERS Q4 [H]): the Is_Like like-set lookup 0x721a50 serves land (slot 9 0x6b8710) and space
        // (0x6b8900) as galactic: a candidate is already active when a goal on its target has a like type, and Resolve's
        // kept-or-active test and the lastOld rule use it too.
        gcfg.like_sets = true;
        p.ctx.goals.init(w.defs, std::move(sources), &p, &p.ctx.learning, &p.ctx.templates, &w.rng.synced(), gcfg);
        p.ctx.attach(&p, [&w, &p](const std::string& eq, double& out) { return w.evaluate(p.player, eq, -1, out); });
        if (w.cfg.stagger) {  // a fixed planning phase from the player's AI ordinal (players in index order)
            int32_t ordinal = 0;
            for (const TacticalAiPlayerConfig& o : w.cfg.players) ordinal += o.player < pc.player ? 1 : 0;
            p.ctx.set_stagger(ordinal, static_cast<int32_t>(w.cfg.players.size()));
        }
        // Free-store script (Land / Space FreeStoreScript of the AIPlayerType).
        const std::string& fs = type->free_store_script[mi];
        if (!fs.empty() && w.files) {
            // ServiceRate / UnitServiceRate are read after the globals are set and before the main thread starts.
            FreeStoreSchedule& sched = p.sched;
            const auto read_rates = [&sched](lua::LuaVm& vm) {
                sched = FreeStoreSchedule{};
                if (!lua::global_is_nil(vm, "ServiceRate")) sched.service_rate = lua::global_number(vm, "ServiceRate", 0.0);
                if (!lua::global_is_nil(vm, "UnitServiceRate")) sched.unit_service_rate = lua::global_number(vm, "UnitServiceRate", 0.0);
            };
            p.fs_vm = start_free_store_vm(*w.runtime, *w.files, fs, &w, kFreeStoreScriptBase + pc.player, false, pc.player,
                                          read_rates, diagnostics);
        }
        w.ai[static_cast<size_t>(pc.player)] = std::move(pa);
        any = true;
    }
    return any;
}

namespace {
// update()'s body; lane = think() (publish() filled w / facts and lane_in, and set now / mode_frame).
void run_update(TacticalAiWorld::Impl& w, bool lane);
}  // namespace

void TacticalAiWorld::update(int64_t now, uint32_t mode_frame) {
    Impl& w = *impl_;
    if (w.cfg.ai_lane) {  // sp3 t02
        publish(now, mode_frame);
        think();
        return;
    }
    w.now = now;
    w.mode_frame = mode_frame;
    run_update(w, false);
}

void TacticalAiWorld::publish(int64_t now, uint32_t mode_frame) {
    Impl& w = *impl_;
    w.now = now;
    w.mode_frame = mode_frame;
    {
        ALAMO_PROFILE_SCOPE("tac.ai.publish");  // the critical lane's share (fill, event lists, snapshot store)
        if (w.snap_store) *w.snap_store = *w.live_store;
        w.refresh_gv_view();  // slice 4e (part 3)
        w.host.fill(w.w, w.facts);
        w.host.frame_events(FrameEvents::kAll, w.lane_in);
    }
}

void TacticalAiWorld::think() { run_update(*impl_, true); }

namespace {
// --ai-amortize: move the planning and execution clocks off a tick they would share with another service clock. Only a
// clock with a period above one tick is a clock to step off: the goal clock (interval 0) is due every tick, so stepping
// off it pushes the other clock one tick on, every tick, and planning and execution never run.
void stagger_clocks(AiContext& c) {
    if (c.goal_clock.period() > 1 && c.planning_clock.next == c.goal_clock.next) c.planning_clock.next += 1;
    for (int i = 0; i < 2; ++i)
        if ((c.goal_clock.period() > 1 && c.execution_clock.next == c.goal_clock.next) ||
            (c.planning_clock.period() > 1 && c.execution_clock.next == c.planning_clock.next))
            c.execution_clock.next += 1;
}

void run_update(TacticalAiWorld::Impl& w, bool lane) {
    const int64_t now = w.now;
    const uint32_t mode_frame = w.mode_frame;
    for (auto& pa : w.ai)  // background land path recomputes due on this mode frame
        if (pa) pa->publish_paths(static_cast<int64_t>(mode_frame));
    {  // staggered scheduled Lua collections, once per update before any script of this world runs
        std::vector<lua::LuaVm*> vms;  // free stores by player, plans by id, evaluators by name (saved orders)
        for (const auto& pa : w.ai)
            if (pa && pa->fs_vm) vms.push_back(pa->fs_vm.get());
        for (const auto& [id, pi] : w.plans)
            if (pi.vm) vms.push_back(pi.vm.get());
        for (const auto& [key, e] : w.scripts.loaded_vms())
            if (e.vm) vms.push_back(e.vm.get());
        lua::collect_scheduled(vms, static_cast<uint64_t>(now), w.cfg.lua_gc_pf);
    }
    {
        ALAMO_PROFILE_SCOPE("tac.ai.perception");  // snapshot, threat grid, signals
        w.refresh(!lane);
        profile::Steps steps;  // sp0: the signal passes after refresh()
        // with the lane on, the lists publish() captured (same order); lane off, each list is taken right before
        // it is handled (a task-force event handler may give orders in between)
        FrameEvents now_events;
        const auto take = [&](uint32_t kind) -> const FrameEvents& {
            if (lane) return w.lane_in;
            w.host.frame_events(kind, now_events);
            return now_events;
        };
        w.opportunity_events(take(FrameEvents::kOpportunity).opportunity);            // STRATEGIC_GAPS §5.3
        w.target_in_range_events(take(FrameEvents::kAttackStates).attack_states);     // signals 0x1E, 0x20
        w.unit_damaged_events(take(FrameEvents::kDamaged).damaged);                   // signal 0x18
        w.ability_signals(take(FrameEvents::kAbilityFinished).ability_finished);      // S7 t15 A1: signal 0x29
        w.diversion_signals();                                                       // signal 0x2A
        for (const auto& e : take(FrameEvents::kAbilityAvailability).ability_availability) {
            const ObjectHandle unit = w.store.find(e.unit);
            if (!w.store.alive(unit) || w.store.dying(unit)) continue;
            const auto* t = w.tf_rec(w.tf_member_of(e.unit));
            if (!t) continue;
            const auto held = std::find(t->units.begin(), t->units.end(), unit) != t->units.end();
            lua::AiEventArg member, ability;
            member.kind = lua::AiEventArg::Object;
            member.object = held ? unit : w.store.container(unit);
            ability.kind = lua::AiEventArg::String;
            ability.text = e.name;
            // FoC 0x5fef41: both callbacks are synchronous. Neither releases an ability block.
            const auto copy = *t;
            w.tf_event(copy, e.cancelled ? "Unit_Ability_Cancelled" : "Unit_Ability_Ready", {member, ability});
        }
        w.reinforcements_unloaded(take(FrameEvents::kUnloaded).unloaded);             // signal 0x19
        w.production_completed(take(FrameEvents::kProduced).produced);                // signal 0x22
        // 0x5fe5d0, signal 0x1f: event 15 goes only to the force still holding the weapon.
        for (const int32_t id : take(FrameEvents::kWeaponsOnline).weapons_online) {
            const ObjectHandle weapon = w.store.find(id);
            if (!w.store.alive(weapon) || w.store.dying(weapon)) continue;
            const TfRec* tf = w.tf_rec(w.tf_member_of(id));
            if (!tf) continue;
            lua::AiEventArg arg;
            arg.kind = lua::AiEventArg::Object;
            arg.object = weapon;
            w.tf_event(*tf, "Special_Weapon_Online", {arg});
        }
        w.status_signals();                                  // S7 t21 / S7 t15 A1: ambush / ability status signals
        ALAMO_PROFILE_STEP(steps, "tac.perc.signals");
    }
    const bool enabled = w.gate.enabled(ai_mode_of(w.cfg.mode));
    // one zone per AI player's service (goals, plans, free store; their Lua is also in lua.exec).
    static const profile::ZoneId kPlayerZone[] = {
        profile::register_zone("tac.ai.p0"), profile::register_zone("tac.ai.p1"), profile::register_zone("tac.ai.p2"),
        profile::register_zone("tac.ai.p3"), profile::register_zone("tac.ai.p4"), profile::register_zone("tac.ai.p5"),
        profile::register_zone("tac.ai.p6"), profile::register_zone("tac.ai.p7"), profile::register_zone("tac.ai.p8+")};
    for (auto& pa : w.ai)
        if (pa) {
            const profile::Scope zone(kPlayerZone[std::clamp<int32_t>(pa->player, 0, 8)]);
            // A cross-mode load keeps the save-tick CRC. An unsliced host starts its own schedule on this tick.
            if (!w.cfg.amortize_ai && (!pa->pending_units.ids.empty() || !pa->pending_plans.ids.empty())) {
                pa->pending_units = {};
                pa->pending_plans = {};
            }
            const double prev_last_service = pa->sched.last_service;
            if (w.cfg.amortize_ai && enabled && pa->ctx.initialised()) stagger_clocks(pa->ctx);
            pa->ctx.service(now, enabled, false);
            const bool fs_ran_service = pa->sched.last_service != prev_last_service;
            if (w.cfg.amortize_ai && enabled) w.drain_amortized(*pa, fs_ran_service);
        }
    // The pipeline posts a diagnostic CommandResult per direct order and nothing subscribes on this bus: drop them here
    // or the queue grows for the whole battle. Sim code never reads it (events.hpp), so no CRC or saved state depends on it.
    w.pipeline.events().deliver();
    w.close_vms();
}
}  // namespace

void TacticalAiWorld::end_battle() {
    Impl& w = *impl_;
    std::vector<int32_t> ids;
    for (const auto& [id, p] : w.plans) ids.push_back(id);
    for (const int32_t id : ids) w.end_plan(id, true);
    // Goal slot 7 (0x6cafb0, AI_TACTICAL §1.4): the battle budget is cleared at battle end (AI_GALACTIC_TOKENS §9.3).
    for (auto& a : w.ai) {
        if (!a) continue;
        a->ctx.budget.reset(w.defs.categories.size());
        a->pending_units = {};
        a->pending_plans = {};
    }
    for (auto& a : w.ai)
        if (a && a->fs_vm) {
            append_script_errors(*a->fs_vm, "free store " + std::to_string(a->player) + ": ", w.errors);  // S7 t27
            a->fs_vm.reset();
        }
}

void TacticalAiWorld::order_replaced(int32_t object_id) { impl_->order_signal(object_id); }
void TacticalAiWorld::refog(int32_t player, float x, float y) { impl_->perc.grid().refog_at(player, x, y, impl_->mode_frame); }
lua::PreventAiResult TacticalAiWorld::prevent_ai_usage(int32_t id, int32_t owner, bool on) {
    Impl& m = *impl_;
    if (const lua::PreventAiResult r = prevent_ai_answer(owner); r != lua::PreventAiResult::Done) return r;
    PlayerAi* pa = m.player_ai(owner);
    const PerceptionObject* o = m.object(id);
    auto& pend = m.unadmit_pending;
    const auto it = std::lower_bound(pend.begin(), pend.end(), id);
    const bool pending = it != pend.end() && *it == id;
    if (on) {
        if (o) pa->fs.remove(id);
        else if (!pending) pend.insert(it, id);
    } else {
        if (pending) pend.erase(it);
        if (o) m.admit(*pa, static_cast<size_t>(o - m.w.objects.data()), false);
    }
    return lua::PreventAiResult::Done;
}

bool TacticalAiWorld::is_ai_player(int32_t player) const { return impl_->player_ai(player) != nullptr; }
bool TacticalAiWorld::set_difficulty(int32_t player, int32_t difficulty) {
    Impl& w = *impl_;
    PlayerAi* p = w.player_ai(player);
    const int32_t d = std::clamp(difficulty, 0, 2);
    if (!p || p->difficulty == d) return false;
    w.apply_difficulty(*p, d);
    w.decide(player, [&] { return "difficulty " + std::to_string(d); });
    return true;
}

void TacticalAiWorld::Impl::apply_difficulty(PlayerAi& p, int32_t d) {
    p.difficulty = d;
    float sleep = 0.0f;
    p.contrast_mult = 1.0f;
    const std::string& dname = p.type->difficulty[static_cast<size_t>(d)];
    for (const TacticalAiDifficulty& e : cfg.difficulties)  // as start()
        if (ai_iequal(e.name, dname)) {
            sleep = cfg.mode == TacticalMode::Land ? e.land_goal_sleep : e.space_goal_sleep;
            p.contrast_mult = cfg.mode == TacticalMode::Land ? e.land_contrast : e.space_contrast;
        }
    p.build_time_mult = tactical_build_time_multiplier(cfg.difficulties, dname, cfg.mode);
    p.ctx.goals.set_sleep_frames(frames_trunc(static_cast<float>(kAiFps) * sleep));
    for (TacticalAiPlayerConfig& pc : cfg.players)
        if (pc.player == p.player) pc.difficulty = d;
}

float TacticalAiWorld::build_time_multiplier(int32_t player) const {
    const PlayerAi* p = impl_->player_ai(player);
    return p ? p->build_time_mult : 1.0f;
}
int32_t TacticalAiWorld::difficulty(int32_t player) const {
    const PlayerAi* p = impl_->player_ai(player);
    return p ? p->difficulty : -1;
}
int32_t TacticalAiWorld::opponent(int32_t player) const {
    const PlayerAi* p = impl_->player_ai(player);
    return p ? p->ctx.opponent : -1;
}
const AiContext* TacticalAiWorld::context(int32_t player) const {
    const PlayerAi* p = impl_->player_ai(player);
    return p ? &p->ctx : nullptr;
}
size_t TacticalAiWorld::free_store_size(int32_t player) const {
    const PlayerAi* p = impl_->player_ai(player);
    return p ? p->fs.size() : 0;
}
size_t TacticalAiWorld::background_jobs_in_flight() const {
    size_t n = 0;
    for (const auto& a : impl_->ai) n += (a && a->path_job.in_flight()) ? 1u : 0u;
    for (const auto& a : impl_->ai) n += (a && a->ctx.goals.accept_pending()) ? 1u : 0u;  // slot-10 solves
    return n;
}
size_t TacticalAiWorld::live_targets(int32_t player) const {
    const PlayerAi* p = impl_->player_ai(player);
    if (!p) return 0;
    size_t n = 0;
    for (const Slot& s : p->slots) n += s.alive ? 1u : 0u;
    return n;
}
size_t TacticalAiWorld::running_plans() const { return impl_->plans.size(); }
const std::vector<TacticalAiDecision>& TacticalAiWorld::decision_log() const { return impl_->log; }
std::vector<std::string> TacticalAiWorld::lua_errors() const {
    std::vector<std::string> e = impl_->errors;
    for (const auto& [id, p] : impl_->plans)
        if (p.vm) append_script_errors(*p.vm, impl_->library.plans[p.plan].name + ": ", e);  // with SCRIPT ERROR lines
    for (const auto& a : impl_->ai)
        if (a && a->fs_vm) append_script_errors(*a->fs_vm, "free store " + std::to_string(a->player) + ": ", e);
    return e;
}
uint64_t TacticalAiWorld::orders_issued() const { return impl_->orders; }
bool TacticalAiWorld::ai_lane() const { return impl_->cfg.ai_lane; }
const objects::ObjectStore& TacticalAiWorld::view_store() const { return impl_->store; }
uint32_t TacticalAiWorld::k_ai() const { return impl_->cfg.k_ai; }
float TacticalAiWorld::space_reinforcement_sweep() const { return impl_->cfg.constants.space_reinforcement_collision_check_distance; }
uint64_t TacticalAiWorld::orders_rejected() const { return impl_->rejected; }
size_t TacticalAiWorld::pending_order_results() const { return impl_->pipeline.events().pending().size(); }
const std::map<std::string, uint32_t>& TacticalAiWorld::stats() const {
    impl_->stats["~ evaluations"] = static_cast<uint32_t>(impl_->eval_count);
    impl_->guard_diag_stats();
    return impl_->stats;
}
const PlanLibrary& TacticalAiWorld::plans() const { return impl_->library; }
const PerceptionWorld& TacticalAiWorld::world() const { return impl_->w; }
float TacticalAiWorld::point_danger(int32_t player, float x, float y) const { return impl_->perc.grid().point_danger(impl_->w, player, x, y); }
void TacticalAiWorld::danger_layers(std::vector<std::pair<uint32_t, float>>& out) const { impl_->perc.grid().danger_layers(impl_->w, out); }
float TacticalAiWorld::point_danger_from(std::span<const std::pair<uint32_t, float>> layers, int32_t player, float x, float y) const {
    return impl_->perc.grid().point_danger_from(layers, player, x, y);
}
lua::PreventAiResult TacticalAiWorld::prevent_ai_answer(int32_t player) const {  // as prevent_ai_usage
    const PlayerAi* pa = impl_->player_ai(player);
    if (!pa) return lua::PreventAiResult::NoAiPlayer;
    // #1657: FoC 0x57ec40 checks the execution system before its free store.
    // A configured player has the system at setup, but gets its store on first
    // service (0x526120). Warn and let early object scripts keep running.
    return pa->ctx.initialised() ? lua::PreventAiResult::Done : lua::PreventAiResult::NoFreeStore;
}

bool TacticalAiWorld::evaluate_player(std::string_view name, int32_t player, bool human_ai, double& value) {
    const Impl& w = *impl_;
    // FoC 0x4b06d0: the current context must be initialized. For a human with no order controller
    // the first published battle snapshot supplies the perception context.
    if (!w.w.is_player(player)) return false;
    if (const PlayerAi* pa = w.player_ai(player)) {
        if (!pa->ctx.initialised()) return false;
    } else if (!human_ai || (player != w.cfg.attacker && player != w.cfg.defender)) {
        return false;
    }
    return impl_->evaluate_perception(-1, name, player, {}, value);
}

bool TacticalAiWorld::evaluate_object(std::string_view name, int32_t player, objects::ObjectHandle object, double& value) {
    // A script can spawn a target after the AI lane captured its store.
    if (!impl_->store.alive(object)) return false;
    lua::AiArg target;
    target.present = true;
    target.object = object;
    return impl_->evaluate_perception(-1, name, player, target, value);
}

TacticalTokenResolver TacticalAiWorld::diagnostic_resolver(int32_t target_object, int32_t& handle) {
    Impl& w = *impl_;
    handle = w.w.object(target_object) ? w.perc.register_unit(w.w, target_object) : -1;
    return w.perc.resolver(w.w);
}

int32_t TacticalAiWorld::diagnostic_location(int32_t player) const {
    if (const auto* pa = impl_->player_ai(player))
        for (const Slot& slot : pa->slots)
            if (slot.alive && !slot.t.is_unit()) return slot.handle;
    return -1;
}

bool TacticalAiWorld::diagnostic_value(int32_t player, std::string_view equation, int32_t target_object, double& out) const {
    const Impl& w = *impl_;
    const PlayerAi* pa = w.player_ai(player);
    if (!pa) return false;
    const uint32_t e = w.eqs.find(ai_upper_copy(ai_trim(std::string(equation))));
    if (e == kUnresolved) return false;
    int32_t handle = -1;
    if (target_object >= 0) {
        for (const Slot& s : pa->slots)
            if (s.alive && s.t.is_unit() && s.t.object_id == target_object) {
                handle = s.handle;
                break;
            }
        if (handle < 0) return false;
    }
    const LeafCacheReadOnly read_only;
    const EvalResult r = w.perc.evaluate(w.eqs, e, w.eval_context(player, handle), w.w);  // rng unset: no Script_
    if (!r.ok) return false;
    out = r.value;
    return true;
}

std::string TacticalAiWorld::diagnostic_holdings(int32_t player) const {
    const Impl& w = *impl_;
    const PlayerAi* pa = w.player_ai(player);
    if (!pa) return {};
    std::vector<int32_t> free_ids, unreserved;
    pa->fs.units(free_ids, false);
    pa->fs.units(unreserved, true);
    std::string out = "free store " + std::to_string(free_ids.size()) + " (" + std::to_string(free_ids.size() - unreserved.size()) +
                      " reserved)";
    std::set<int32_t> held(free_ids.begin(), free_ids.end());
    for (const auto& [id, pi] : w.plans) {
        if (pi.player != player || pi.ended) continue;
        std::string tfs;
        size_t n = 0;
        for (const int32_t t : pi.tfs) {
            const auto it = w.tfs.find(t);
            if (it == w.tfs.end()) continue;
            tfs += " " + it->second.name + "=" + std::to_string(it->second.units.size());
            n += it->second.units.size();
            for (const ObjectHandle u : it->second.units) held.insert(w.id_of(u));
        }
        if (n == 0) continue;
        std::string where = "global";
        if (pi.slot >= 0 && static_cast<size_t>(pi.slot) < pa->slots.size()) {
            const Slot& s = pa->slots[static_cast<size_t>(pi.slot)];
            where = s.t.is_unit() ? "OBJECT_" + std::to_string(s.t.object_id) : s.t.name;
        }
        out += "; plan " + std::to_string(id) + " " + w.library.plans[pi.plan].name + "@" + where + tfs;
    }
    std::set<int32_t> held_members;  // members of held TEAM containers
    for (size_t i = 0; i < w.w.objects.size() && i < w.facts.size(); ++i)
        if (held.count(w.w.objects[i].id))
            for (const int32_t m : w.facts[i].team_members) held_members.insert(m);
    std::map<std::string, uint32_t> loose;
    for (size_t i = 0; i < w.w.objects.size() && i < w.facts.size(); ++i) {
        const PerceptionObject& o = w.w.objects[i];
        if (!o.alive || o.owner != player || held.count(o.id)) continue;
        if (o.rep_type >= 0 && !w.facts[i].free_store.is_team) {  // team members (and cargo): their container
            if (!held_members.count(o.id) && (o.mobile || w.facts[i].applies.has_locomotor))
                ++loose[w.type_name(o.type) + "(member, container " + std::to_string(o.team_leader) + ")"];
            continue;
        }
        if (!o.mobile && !w.facts[i].applies.has_locomotor) continue;
        ++loose[w.type_name(o.type) + (o.mobile ? "" : "(not mobile)")];
    }
    if (!loose.empty()) {
        out += "; held by neither:";
        for (const auto& [k, n] : loose) out += " " + k + "x" + std::to_string(n);
    }
    return out;
}

std::string TacticalAiWorld::diagnostic_unit_owner(int32_t object_id) const {
    const Impl& w = *impl_;
    std::vector<int32_t> ids = {object_id};  // the unit, then its team container (squad members are held as the team)
    for (size_t i = 0; i < w.w.objects.size() && i < w.facts.size(); ++i)
        for (const int32_t m : w.facts[i].team_members)
            if (m == object_id && w.w.objects[i].id != object_id) ids.push_back(w.w.objects[i].id);
    static const char* const kKinds[] = {"Done", "Failed", "ProduceForce", "Move", "AttackTarget", "Guard", "SpaceReinforce",
                                         "Ambush", "Ability", "Reinforce", "Explore"};
    for (const int32_t id : ids) {
        const std::string via = id == object_id ? std::string() : " (via team " + std::to_string(id) + ")";
        for (const auto& [tid, tf] : w.tfs) {
            bool in = false;
            for (const ObjectHandle u : tf.units) in = in || w.id_of(u) == id;
            if (!in) continue;
            const auto pit = w.plans.find(tf.plan);
            std::string out = "plan " + (pit != w.plans.end() ? w.library.plans[pit->second.plan].name : std::string("?")) + via;
            if (pit != w.plans.end() && pit->second.goal_type < w.defs.goals.size())
                out += " goal " + w.defs.goals[pit->second.goal_type].name;
            const StatusRec* last = nullptr;  // the task force's newest block
            for (const auto& [sid, s] : w.statuses)
                if (s.tf == tid) last = &s;
            if (!last) return out + " block none";
            out += std::string(" block ") + kKinds[static_cast<size_t>(last->kind)];
            if (last->kind == StatusKind::Move || last->kind == StatusKind::Guard) out += last->target >= 0 ? "-object" : "-position";
            out += last->finished ? " finished" : " open";
            if (last->kind == StatusKind::Move || last->kind == StatusKind::Guard) {
                // the listed task-force units with a movement goal (a position block finishes when none has one; an
                // object Attack_Move uses its pending list instead) and whether this unit is one of them / pending
                size_t listed_n = 0, moving = 0;
                for (const ObjectHandle u : tf.units) {
                    const int32_t uid = w.id_of(u);
                    if (!Impl::listed(*last, uid)) continue;
                    ++listed_n;
                    if (const TacticalAiObject* f = w.fact(uid); f && f->moving) ++moving;
                }
                const TacticalAiObject* sf = w.fact(id);
                out += " moving " + std::to_string(moving) + "/" + std::to_string(listed_n) + (sf && sf->moving ? " (self moving)" : "");
                if (last->target >= 0 && std::find(last->pending.begin(), last->pending.end(), id) != last->pending.end())
                    out += " (self pending)";
            }
            return out;
        }
        for (const auto& a : w.ai)
            if (a && a->fs.contains(id)) return std::string(a->fs.reservation(id) >= 0 ? "free store reserved" : "free store") + via;
    }
    return "none";
}

// ================================================================ data helpers

std::vector<TacticalAiDifficulty> load_tactical_ai_difficulties(const FileProvider& files) {
    std::vector<TacticalAiDifficulty> out;
    std::vector<uint8_t> bytes;
    if (!files.read("Data\\XML\\DifficultyAdjustments.xml", bytes)) return out;
    const data::XmlDocument doc =
        data::XmlDocument::parse(bytes, "DifficultyAdjustments.xml");
    if (!doc.ok()) return out;
    for (const data::XmlNode n : doc.root().children()) {
        TacticalAiDifficulty d;
        d.name = std::string(n.attribute("Name", n.name()));
        float v = 0.0f;
        if (ai_parse_float(n.child_text("Land_AI_Goal_Cycle_Sleep_Duration"), v)) d.land_goal_sleep = v;
        if (ai_parse_float(n.child_text("Space_AI_Goal_Cycle_Sleep_Duration"), v)) d.space_goal_sleep = v;
        if (ai_parse_float(n.child_text("Land_AI_Contrast_Multiplier"), v)) d.land_contrast = v;
        if (ai_parse_float(n.child_text("Space_AI_Contrast_Multiplier"), v)) d.space_contrast = v;
        if (ai_parse_float(n.child_text("Land_Build_Time_Multiplier"), v)) d.land_build_time = v;  // A2g t06 (+0x30)
        if (ai_parse_float(n.child_text("Space_Build_Time_Multiplier"), v)) d.space_build_time = v;  // A2g t06 (+0x2C)
        out.push_back(std::move(d));
    }
    return out;
}

float tactical_build_time_multiplier(const std::vector<TacticalAiDifficulty>& difficulties, std::string_view adjustment,
                                     TacticalMode mode) {
    float m = 1.0f;  // the all-1.0 adjustment
    for (const TacticalAiDifficulty& d : difficulties)
        if (ai_iequal(d.name, adjustment)) m = mode == TacticalMode::Land ? d.land_build_time : d.space_build_time;
    return m;
}

float tactical_nominal_time(const std::vector<TacticalPpPick>& picks, const std::vector<PerceptionType>& types,
                            float production_speed_factor, float multiplier) {
    float s = 0.0f;
    for (const TacticalPpPick& k : picks)
        if (k.type >= 0 && static_cast<size_t>(k.type) < types.size()) {
            const int32_t seconds = types[static_cast<size_t>(k.type)].build_time_seconds;
            s += ::alamo::galactic::econ::build_time_t0(seconds, production_speed_factor);
        }
    return s * multiplier;
}

// AI_GALACTIC §1.9.1 [H] (A1_READINGS §34.2): the loader 0x4e7e30 puts every plan folder into one plan manager, so a
// tactical AI also sees plans outside its mode folder (SpaceMode\RetreatPlan.lua serves Land_Retreat; the AI root's
// GenerateMagicCashDrop serves both skirmish modes). A plan is only picked for the goals its Category names, so the other
// mode's plans are loaded but never run.
std::vector<std::string> tactical_plan_files(TacticalMode, const std::function<std::vector<std::string>(std::string_view)>& list) {
    return list_plan_files(list);
}

}  // namespace alamo::ai::tactical
