// Galactic AI world: contexts, goal-system hooks, plans on the Lua bridge, task forces, blocking statuses,
// free stores (see galactic_ai.hpp). PotentialPlan: galactic_pp.cpp; build tasks + market: galactic_build.cpp.
// [port] / [L] marks behaviour the RE docs do not fix.
#include "galactic_ai_impl.hpp"

#include <cassert>
#include "alamo/core/frames.hpp"
#include "alamo/core/sim_crc.hpp"
#include "alamo/core/profile.hpp"
#include "alamo/lua/gc_schedule.hpp"  // OPT2 t04
#include "galactic_ai_records.hpp"  // #145: the records' field lists (hash)

namespace alamo::ai {

// ================================================================ GalacticAiWorld

GalacticAiWorld::GalacticAiWorld(gal::GalacticSim& sim, objects::ObjectStore& store, const objects::GameObjectTypes* types,
                                 const FileProvider* files, GameRandom& rng, const AiDefinitions& defs,
                                 const EquationSet& equations, std::vector<GalacticAiTypeInfo> type_info, AiOrderSink sink,
                                 GalacticAiConfig cfg)
    : impl_(std::make_unique<Impl>(sim, store, types, files, rng, defs, equations, std::move(type_info), std::move(sink),
                                   std::move(cfg))) {
    Impl& w = *impl_;
    w.world.attach_galactic(&sim);
    w.world.attach_ai_paths(&w);  // Lua Find_Path from the AI's own scripts answers from the AI path finders
    w.world.set_perception({&equations, &w.res}, {&equations, &w.res});
    // Budget.Flush_Category / GiveDesireBonus name checks against the AI definitions.
    w.world.goal_category_known = [&w](std::string_view n) { return w.defs.find_category(n) >= 0; };
    w.world.goal_type_known = [&w](std::string_view n) { return w.defs.find_goal(n) != kAiNone; };
    PlanScriptRuntime::VmSetup setup;
    setup.host = [&w] {
        lua::LuaHost h;
        h.store = &w.store;
        h.types = w.types;
        h.rng = &w.rng;
        h.campaign = true;
        h.files = w.files;
        return h;
    };
    setup.prepare = [&w](lua::LuaVm& vm) {
        if (w.story.table) lua::attach_story_table(vm, w.story.table);  // storyb t10
        if (w.story.model) lua::attach_story(vm, w.story.model);
        lua::attach_player_world(vm, &w.world);
        lua::attach_ai_host(vm, &w, -1);
        lua::attach_markup_host(vm, &w);
    };
    w.runtime = std::make_unique<PlanScriptRuntime>(std::move(setup));
    w.gate.start_game();
}

// a2m t03 (A2M_R2_RE_B §3.2, §3.3) [port, option 2]: the port does not host galactic object scripts, so it models only
// whether a galactic object's script is still alive. Retail attaches the type's Lua_Script to every galactic object and
// pumps it at the next service; a script whose first pump calls ScriptExit() (Home_One / Sundered_Heart: State_Init
// exits unless the mode is Space) is freed for good. "Exits in galactic" is derived once per script by that first pump
// in a sandbox VM (the galactic store, so Get_Game_Mode() = "Galactic"; Object = the AI player's unit; a copy of the
// random streams, so no draw reaches the sim). The one-frame window before the first service is not modelled.
bool GalacticAiWorld::Impl::galactic_object_script_live(objects::ObjectHandle u) {
    if (!store.alive(u)) return false;
    const uint32_t t = store.type(u);
    if (t >= tinfo.size() || tinfo[t].lua_script.empty()) return false;
    const std::string& name = tinfo[t].lua_script;
    const std::string key = ai_upper_copy(name);
    auto it = script_exits_galactic.find(key);
    if (it == script_exits_galactic.end()) {
        bool exits = true;  // a script that does not load never attaches (no live script)
        if (files) {
            GameRandom scratch = rng;
            lua::LuaHost h;
            h.store = &store;
            h.types = types;
            h.rng = &scratch;
            h.fallback_values = cfg.fallback_values;
            h.campaign = true;
            h.files = files;
            lua::LuaVmOptions opt;
            opt.script_name = name;
            opt.upper_type_names = true;  // as a game-object script (OBJECT_SCRIPTS §6.1 step 4)
            lua::LuaVm vm(h, opt);
            lua::attach_player_world(vm, &world);  // Object.Get_Owner() / Is_Human()
            if (vm.require(name)) {
                // Attach (OBJECT_SCRIPTS §1.3): Base_Definitions, the "main" thread, Object; then the first pump.
                if (vm.has_function("Base_Definitions")) vm.call("Base_Definitions");
                vm.create_thread("main");
                vm.set_object_global("Object", u);
                vm.set_time(now_seconds(sim));
                vm.set_frame(static_cast<uint32_t>(sim.frame()));
                vm.service_threads();
                exits = vm.exit_requested();
            }
            lua::attach_player_world(vm, nullptr);
        }
        ++stats["~ object script " + name + (exits ? " exits" : " stays alive") + " in galactic (hero records)"];
        it = script_exits_galactic.emplace(key, exits).first;
    }
    return !it->second;
}

GalacticAiWorld::~GalacticAiWorld() {
    if (!impl_) return;
    if (impl_->story_world) impl_->story_world->attach_ai_paths(nullptr);  // the story world may outlive us
    impl_->world.attach_ai_paths(nullptr);
    for (auto& [id, p] : impl_->plans) p.vm.reset();
    for (auto& a : impl_->ai)
        if (a) a->fs_vm.reset();
    impl_->scripts.clear();
    impl_->runtime.reset();
}

bool GalacticAiWorld::load_plans(const std::vector<std::string>& plan_files, std::vector<std::string>* diagnostics) {
    Impl& w = *impl_;
    if (!w.files) return false;
    return w.runtime->load(*w.files, plan_files, w.defs, w.library, diagnostics) > 0;
}

std::unique_ptr<PlayerAi> GalacticAiWorld::Impl::make_player(int32_t player, const AiPlayerTypeDef* type, int32_t difficulty,
                                                             std::vector<std::string>* diagnostics) {
    Impl& w = *this;
    auto pa = std::make_unique<PlayerAi>(&w, player, type, std::clamp(difficulty, 0, 2));
    float sleep = 0.0f;
    const std::string& dname = type->difficulty[static_cast<size_t>(pa->difficulty)];
    for (const GalacticAiDifficulty& d : w.cfg.difficulties)
        if (ai_iequal(d.name, dname)) {
            pa->contrast_mult = d.galactic_contrast;
            sleep = d.galactic_goal_sleep;
        }
    std::vector<GoalSource> sources;
    for (const std::string& set_name : type->function_sets) {
        const GoalFunctionSet* set = w.defs.find_set(set_name);
        if (!set) {
            if (diagnostics) diagnostics->push_back(type->name + ": unknown function set " + set_name);
            continue;
        }
        for (const GoalFunctionEntry& e : set->entries)
            if (w.defs.goals[e.goal].mode == AiMode::Galactic) sources.push_back({e.goal, e.function});
    }
    std::vector<uint32_t> templates;
    for (const std::string& t : type->templates[static_cast<size_t>(AiMode::Galactic)]) {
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
    gcfg.sleep_frames = frames_trunc(static_cast<float>(kAiFps) * sleep);
    gcfg.extra_goals_per_category = type->goal_set_extension_size;  // AIPlayerType +0xE8 (0x721b60) [H]
    gcfg.nominal_allowed_time = true;  // AllowedTime = 0x6c0450(PP) x tolerance (A2F_RE_READS §1.4 item 2) [H]
    gcfg.retail_cadence = true;        // a2m r2 (A2M_R2_RE_A §2.1): seeded first quota, slice ends at the quota
    gcfg.like_sets = true;             // bkg3 (BKG3_RE_ANSWERS Q4): Is_Like like-sets in the active tests
    // #200 (AI_GALACTIC §1.6 steps 3-6, legacy docs/re/BKG3_RE_ANSWERS.md Q4: Resolve 0x6c8970) [H]: an old candidate is
    // neither kept nor active, so the greedy and weighted phases may accept it again; its plan keeps running. Resolve is
    // one function for every mode (the tactical AI sets it too).
    gcfg.reaccept_old_candidates = true;
    p.ctx.goals.init(w.defs, std::move(sources), &p, &p.ctx.learning, &p.ctx.templates, &w.rng.synced(), gcfg);
    p.ctx.attach(&p, [&w, &p](const std::string& eq, double& out) { return w.evaluate(p.player, p.ctx.opponent, eq, -1, out); });
    if (w.cfg.stagger) {  // a fixed planning phase from the player's AI ordinal (players in index order)
        int32_t ordinal = 0;
        for (const GalacticAiPlayerConfig& o : w.cfg.players) ordinal += o.player < player ? 1 : 0;
        p.ctx.set_stagger(ordinal, static_cast<int32_t>(w.cfg.players.size()));
    }
    const std::string& fs = type->free_store_script[static_cast<size_t>(AiMode::Galactic)];
    if (!fs.empty() && w.files) {
        p.fs_vm = start_free_store_vm(*w.runtime, *w.files, fs, &w, kFreeStoreScriptBase + player, true, player, {}, diagnostics);
        if (p.fs_vm && w.cfg.free_store_stagger_frames > 0) {
            int32_t ordinal = 0;
            for (const GalacticAiPlayerConfig& o : w.cfg.players) ordinal += o.player < player ? 1 : 0;
            if (ordinal > 0) {
                const auto stagger_timer = [&](const char* rate_key, const char* last_key) {
                    if (lua::global_is_nil(*p.fs_vm, rate_key)) return;
                    const double rate = lua::global_number(*p.fs_vm, rate_key, 0.0);
                    const int64_t rate_frames = static_cast<int64_t>(frames_trunc(static_cast<float>(rate) * static_cast<float>(kAiFps)));
                    if (rate_frames <= 1) return;
                    const int64_t offset = (static_cast<int64_t>(ordinal) * static_cast<int64_t>(w.cfg.free_store_stagger_frames)) % rate_frames;
                    if (offset > 0) {
                        const double phase = static_cast<double>(static_cast<float>(w.sim.frame() + offset) * (1.0f / static_cast<float>(kAiFps)));
                        lua::set_number_global(*p.fs_vm, last_key, phase);
                    }
                };
                stagger_timer("ServiceRate", "LastService");
                stagger_timer("UnitServiceRate", "LastUnitService");
            }
        }
    }
    for (const ObjectHandle u : w.player_units(player)) p.known.insert(w.store.id(u));
    for (const gal::PlanetState& ps : w.sim.planets()) {
        if (ps.starbase && w.store.alive(ps.starbase)) p.known.insert(w.store.id(ps.starbase));
        for (const ObjectHandle s : ps.structures)
            if (w.store.alive(s)) p.known.insert(w.store.id(s));
    }
    return pa;
}

// Retreat signal 0x1b (A2M_T08_T10_T14_RE t10.3) [H], galactic TF handler 0x6cf810: from the task force's elected
// FleetObject -> vf +0xb0 0x6d0320 = Release_Forces(1.0), then TF +0x120 dropped once no member is left; from a member ->
// vf +0x188 0x6d0370 (remove member). The released units go back to the free store, and the emptied task force raises
// No_Units_Remaining at the next claim_units sweep, so a beaten fleet is not ordered straight back to the planet it fled.
// [port] Event 7 after a member's removal is left to that sweep instead of being raised inside the signal.
// [port] A retreating fleet that is not a TF's FleetObject but carries TF members (the gather paths a member's own fleet
// to the stage) counts as 0x1b from each of those members: otherwise the gather orders the beaten fleet back along the
// same path into the same battle each time (Thrawn's Revenge, a lone ship looping on a held planet). Retail's sender for
// that case is not read [L].
void GalacticAiWorld::Impl::on_retreat(ObjectHandle sender) {
    const auto fleets = sim.fleets();
    uint32_t sender_fleet = gal::kNoFleet;
    for (uint32_t f = 0; f < fleets.size(); ++f)
        if (fleets[f].alive && fleets[f].object == sender) sender_fleet = f;
    const auto retreating = [&](ObjectHandle unit) {
        return unit == sender || (sender_fleet != gal::kNoFleet && store.alive(unit) && fleet_of_unit(unit) == sender_fleet);
    };
    // #1617: a free-store move would otherwise treat the retreat destination as
    // its next waypoint and issue the same order again on arrival.
    std::erase_if(fs_moves, [&](const FreeStoreMove& move) { return retreating(move.unit); });
    std::vector<int32_t> release;
    std::vector<std::pair<int32_t, ObjectHandle>> member;
    for (auto& [id, tf] : tfs) {
        if (sender_fleet != gal::kNoFleet && tf.fleet == sender_fleet) {
            release.push_back(id);
            continue;
        }
        for (const ObjectHandle u : tf.units)
            if (retreating(u)) member.emplace_back(id, u);
    }
    for (const int32_t id : release) {
        tf_release_forces(id, 1.0);
        const auto it = tfs.find(id);
        if (it == tfs.end()) continue;
        decide(it->second.player, "tf " + it->second.name + " retreat: forces released");
        if (it->second.units.empty()) it->second.fleet = gal::kNoFleet;  // 0x6d0320
    }
    for (const auto& [id, u] : member) {
        tf_release_unit(id, u);  // vf +0x188 0x6d0370
        const auto it = tfs.find(id);
        if (it != tfs.end()) decide(it->second.player, "tf " + it->second.name + " retreat: member released");
    }
}

void GalacticAiWorld::Impl::install_sim_hooks() {
    Impl& w = *this;
    if (w.income_hook != 0) return;
    // A2 galactic: the budget's income ticks (AI_GALACTIC_3 §3.1)
    std::weak_ptr<int> token = w.alive;
    Impl* self = &w;
    w.income_hook = w.sim.add_income_hook([token, self](const gal::IncomeTick& t) {
        if (!token.expired()) self->on_income(t);
    });
    // Add_Credits with notify -> 0x4b0310 -> 0x615b40 on the galactic budget (A2K_T10_CREDIT_NOTIFY_RE) [H].
    w.credit_hook = w.sim.add_credit_notify_hook([token, self](int32_t player, float applied) {
        if (token.expired()) return;
        PlayerAi* pa = self->player_ai(player);
        if (pa && pa->ctx.budget.initialised()) pa->ctx.budget.notify(applied);  // before Init, Init's P = credits x w wins
    });
    // The production market runs inside the planets' production service (AI_GALACTIC_3 Â§5).
    w.sim.set_production_service_hook([token, self](PlanetIndex p) {
        if (!token.expired()) self->market_planet(p);
    });
    w.sim.set_space_conflict_hook([token, self](PlanetIndex p, int32_t attacker, int32_t defender, bool begin) {
        if (!token.expired()) self->on_space_conflict(p, attacker, defender, begin);
    });
    w.sim.set_retreat_hook([token, self](ObjectHandle sender) {
        if (!token.expired()) self->on_retreat(sender);
    });
    // an AI player's pay-as-you-go installments go through its budget (0x53b900).
    w.sim.set_installment_hook([token, self, gs = &w.sim](PlanetIndex p, uint32_t q, const gal::BuildEntry& head, float a) {
        if (!token.expired()) return self->installment(p, q, head, a);
        return gs->players()[static_cast<size_t>(head.player)].account.credits >= a ? a : -1.0f;  // no AI any more
    });
}

bool GalacticAiWorld::start(std::vector<std::string>* diagnostics) {
    Impl& w = *impl_;
    const auto players = w.sim.players();
    w.ai.clear();
    w.ai.resize(players.size());
    bool any = false;
    for (const GalacticAiPlayerConfig& pc : w.cfg.players) {
        if (pc.player < 0 || static_cast<size_t>(pc.player) >= players.size()) continue;
        const AiPlayerTypeDef* type = w.defs.find_player(pc.ai_type);
        if (!type) {
            if (diagnostics) diagnostics->push_back("Unrecognized AI player type " + pc.ai_type);
            continue;
        }
        w.ai[static_cast<size_t>(pc.player)] = w.make_player(pc.player, type, pc.difficulty, diagnostics);
        any = true;
    }
    if (any) w.install_sim_hooks();
    return any;
}

void GalacticAiWorld::Impl::retire_player(int32_t player) {
    // Ends what the old AIPlayer owned, in id order: its running plans (released by the goal system: their task forces'
    // units go back to the player, their build tasks run on to the free store, AI_GALACTIC_3 §8), then its unclaimed
    // PotentialPlans (queue slots 0x6c2520 and free-store entries 0x6c2320) and its pending free-store moves.
    // [port] The original deletes the AIPlayer object (Player::Set_AI_Type, AI_GALACTIC §1.2); the order of these
    // releases inside its destructor is not read. Build tasks already queued keep their sim entries.
    std::vector<int32_t> ids;
    for (const auto& [id, pi] : plans)
        if (pi.player == player) ids.push_back(id);
    for (const int32_t id : ids) end_plan(id, true);
    std::vector<int32_t> handles;
    for (const auto& [h, pp] : pps)
        if (pp.player == player) handles.push_back(h);
    for (const int32_t h : handles) {
        release_pp(h);
        pps.erase(h);
    }
    fs_moves.erase(std::remove_if(fs_moves.begin(), fs_moves.end(), [player](const FreeStoreMove& m) { return m.player == player; }),
                   fs_moves.end());
    if (player >= 0 && static_cast<size_t>(player) < fs_unit_batches.size()) {
        fs_unit_batches[static_cast<size_t>(player)].units.clear();
        fs_unit_batches[static_cast<size_t>(player)].next = 0;
    }
}

bool GalacticAiWorld::set_ai_type(int32_t player, std::string_view type_name, int32_t difficulty,
                                  std::vector<std::string>* diagnostics) {
    Impl& w = *impl_;
    if (player < 0 || static_cast<size_t>(player) >= w.ai.size()) return false;
    const std::string_view name = ai_trim(type_name);
    const bool human = ai_iequal(name, "Human");
    const AiPlayerTypeDef* type = human ? nullptr : w.defs.find_player(name);
    if (!human && !type) {  // AI_GALACTIC §1.2: logged, no AI created; [port] the current AI player stays
        if (diagnostics) diagnostics->push_back("Unrecognized AI player type " + std::string(name));
        return false;
    }
    const int32_t d = std::clamp(difficulty, 0, 2);
    const PlayerAi* cur = w.player_ai(player);
    if (cur ? (cur->type == type && cur->difficulty == d) : type == nullptr) return false;  // [port] same type: no change
    if (cur) {
        w.retire_player(player);
        w.ai[static_cast<size_t>(player)].reset();
    }
    std::vector<GalacticAiPlayerConfig>& cp = w.cfg.players;
    cp.erase(std::remove_if(cp.begin(), cp.end(), [player](const GalacticAiPlayerConfig& c) { return c.player == player; }), cp.end());
    w.decide(player, "ai type " + (type ? type->name : std::string("Human")));
    if (!type) return true;
    GalacticAiPlayerConfig pc;
    pc.player = player;
    pc.ai_type = type->name;
    pc.difficulty = d;
    cp.insert(std::upper_bound(cp.begin(), cp.end(), pc,
                               [](const GalacticAiPlayerConfig& a, const GalacticAiPlayerConfig& b) { return a.player < b.player; }),
              pc);
    w.ai[static_cast<size_t>(player)] = w.make_player(player, type, d, diagnostics);
    w.install_sim_hooks();
    return true;
}

bool GalacticAiWorld::set_difficulty(int32_t player, int32_t difficulty) {
    Impl& w = *impl_;
    PlayerAi* p = w.player_ai(player);
    const int32_t d = std::clamp(difficulty, 0, 2);
    if (!p || p->difficulty == d) return false;
    p->difficulty = d;
    float sleep = 0.0f;
    p->contrast_mult = 1.0f;
    const std::string& dname = p->type->difficulty[static_cast<size_t>(d)];
    for (const GalacticAiDifficulty& e : w.cfg.difficulties)  // as make_player
        if (ai_iequal(e.name, dname)) {
            p->contrast_mult = e.galactic_contrast;
            sleep = e.galactic_goal_sleep;
        }
    p->ctx.goals.set_sleep_frames(frames_trunc(static_cast<float>(kAiFps) * sleep));
    for (GalacticAiPlayerConfig& pc : w.cfg.players)
        if (pc.player == player) pc.difficulty = d;
    w.decide(player, "difficulty " + std::to_string(d));
    return true;
}

std::string GalacticAiWorld::ai_type(int32_t player) const {
    const PlayerAi* p = impl_->player_ai(player);
    return p ? p->type->name : std::string();
}

void GalacticAiWorld::update_player(int32_t player, int64_t now, bool galactic_on_top, bool auto_resolve_busy) {
    Impl& w = *impl_;
    w.now = now;
    if (w.perception_frame != now) {
        ALAMO_PROFILE_SCOPE("ai.gal.frame");  // once-per-frame work (GC, snapshot, perception, story requests)
        w.perception_frame = now;
        {  // the last frame's stored leaf-cache entries get their CRC digests now; dense shard rebuilds wait for hash()
            ALAMO_PROFILE_SCOPE("ai.gal.crc_digests");
            const GalacticSimTokenResolver::SerialGuard serial(w.res);
            w.res.prepare_hash(w.cfg.pf, false);
        }
        {  // staggered scheduled Lua collections, once per frame before any script of this world runs
            std::vector<lua::LuaVm*> vms;  // free stores by player, plans by id, evaluators by name (saved orders)
            for (const auto& a : w.ai)
                if (a && a->fs_vm) vms.push_back(a->fs_vm.get());
            for (const auto& [id, pi] : w.plans)
                if (pi.vm) vms.push_back(pi.vm.get());
            for (const auto& [key, e] : w.scripts.loaded_vms())
                if (e.vm) vms.push_back(e.vm.get());
            lua::collect_scheduled(vms, static_cast<uint64_t>(now), w.cfg.lua_gc_pf);
        }
        // background path recomputes due on this galactic frame are applied before anything reads them.
        for (const auto& a : w.ai)
            if (a) a->paths.publish(static_cast<int32_t>(w.sim.frame()));
        {
            ALAMO_PROFILE_SCOPE("ai.gal.snapshot");  // perception cost, split
            w.snap = snapshot_from_sim(w.sim, w.cfg.ai_uses_fog_galactic);
        }
        {
            ALAMO_PROFILE_SCOPE("ai.gal.perception");  // OPT2 t11
            w.perc.update(w.snap, static_cast<uint32_t>(w.sim.frame()), w.cfg.pf);  // #635: per-planet fan-out
        }
        {
            ALAMO_PROFILE_SCOPE("ai.gal.refresh");  // OPT2 t11
            w.res.refresh(w.sim.frame(), now, w.cfg.pf);
            // the player conflict stamps (signals 0x11 / 0x13) from the conflict manager's state after T5.
            const GalacticSimTokenResolver::SerialGuard serial(w.res);
            const gal::ConflictManager* cm = w.conflicts ? w.conflicts : dynamic_cast<const gal::ConflictManager*>(w.sim.conflict_hooks());
            if (cm) w.res.observe_conflicts(*cm, static_cast<int32_t>(now));
        }
        // Story requests and Suspend_AI from the story session's world (and the AI's own). While a battle is
        // on top the story's requests belong to the tactical context of the current mode (TacticalAiWorld::
        // attach_story_world drains them), so they are left in the story world.
        bool suspended = w.world.ai_suspended();
        if (lua::LuaPlayerWorld* sw = w.story_world) {
            if (galactic_on_top) w.drain_world_requests(*sw, -1, -1);
            suspended = suspended || sw->ai_suspended();
        }
        w.gate.suspend(suspended);
    }
    w.drain_lost_members();  // losses seen outside a service (bindings, queries) of the previous call
    PlayerAi* pa = w.player_ai(player);
    if (!pa || !galactic_on_top) return;
    const bool enabled = w.gate.enabled(AiMode::Galactic) && !w.sim.paused();
    {
        const GalacticSimTokenResolver::SerialGuard serial(w.res);
        // Free-store arrivals signal the next hop on the arrival frame, before the execution service recomputes paths.
        if (enabled && !w.fs_moves.empty()) w.step_free_store_moves(player);
        pa->ctx.service(now, enabled, auto_resolve_busy);
    }
    w.drain_lost_members();
}

std::vector<GalacticAiWorld::TacticalBudgetRow> GalacticAiWorld::tactical_budget_rows(int32_t player) const {
    std::vector<TacticalBudgetRow> rows;
    const PlayerAi* p = impl_->player_ai(player);
    if (!p) return rows;
    for (size_t c = 0; c < p->ctx.budget.size(); ++c) {
        const auto ci = static_cast<int32_t>(c);
        rows.push_back({p->ctx.templates.tactical_allowance(ci), p->ctx.budget.available(ci), p->ctx.budget.pool(ci)});
    }
    return rows;
}

// STRATEGIC_GAPS Â§1.1 [H]: the two writers of the per-type survival table (0x58a9a0).
void GalacticAiWorld::record_object_removal(int32_t owner, uint32_t object_type, uint32_t original_type, bool survived) {
    PlayerAi* p = impl_->player_ai(owner);
    if (!p) return;  // owner without an AI (player +0x360 = 0)
    const auto& ti = impl_->tinfo;
    if (object_type >= ti.size() || !ti[object_type].unit_ai || ti[object_type].transport_behavior) return;
    p->ctx.learning.record_survival(impl_->survival_key(original_type), survived);
}

void GalacticAiWorld::record_auto_resolve_survival(int32_t owner, uint32_t type, bool survived) {
    PlayerAi* p = impl_->player_ai(owner);
    if (!p) return;
    p->ctx.learning.record_survival(impl_->survival_key(type), survived);
}

double GalacticAiWorld::survival_ratio(int32_t player, uint32_t type) const {
    const PlayerAi* p = impl_->player_ai(player);
    return p ? p->ctx.learning.survival_ratio(impl_->survival_key(type)) : 1.0;
}

void GalacticAiWorld::attach_story(lua::StoryTable* table, lua::StoryModel* model, lua::ObjectBridge* objects) {
    impl_->story = {table, model, objects};
    if (impl_->runtime) impl_->runtime->clear_staged();
}

void GalacticAiWorld::attach_story_world(lua::LuaPlayerWorld* world) {
    lua::LuaPlayerWorld* old = impl_->story_world;
    if (old && old != world && old->ai_paths() == impl_.get()) old->attach_ai_paths(nullptr);
    impl_->story_world = world;
    if (world) world->attach_ai_paths(impl_.get());  // story Find_Path answers from the AI path finders
}
void GalacticAiWorld::set_global_values(lua::GlobalValueStore* store) { impl_->gv_store = store; }  // Int-final
void GalacticAiWorld::set_conflicts(const galactic::ConflictManager* conflicts) { impl_->conflicts = conflicts; }  // q6 t03
const PlanLibrary& GalacticAiWorld::plans() const { return impl_->library; }
bool GalacticAiWorld::is_ai_player(int32_t player) const { return impl_->player_ai(player) != nullptr; }
const AiContext* GalacticAiWorld::context(int32_t player) const {
    const PlayerAi* p = impl_->player_ai(player);
    return p ? &p->ctx : nullptr;
}
size_t GalacticAiWorld::running_plans() const { return impl_->plans.size(); }
size_t GalacticAiWorld::background_jobs_in_flight() const {
    size_t n = 0;
    for (const auto& a : impl_->ai) n += (a && a->paths.pending()) ? 1u : 0u;
    return n;
}
size_t GalacticAiWorld::running_plans(int32_t player) const {
    size_t n = 0;
    for (const auto& [id, p] : impl_->plans) n += p.player == player ? 1u : 0u;
    return n;
}
const std::vector<AiDecision>& GalacticAiWorld::decision_log() const { return impl_->log; }
std::vector<std::string> GalacticAiWorld::lua_errors() const {
    std::vector<std::string> e = impl_->errors;
    for (const auto& [id, p] : impl_->plans)
        if (p.vm) append_script_errors(*p.vm, impl_->library.plans[p.plan].name + ": ", e);  // with SCRIPT ERROR lines
    return e;
}
uint64_t GalacticAiWorld::orders_issued() const { return impl_->orders; }
uint64_t GalacticAiWorld::batched_evaluations() const { return impl_->eval_batched; }
uint64_t GalacticAiWorld::batched_fan_outs() const {
    uint64_t n = 0;
    for (const auto& a : impl_->ai)
        if (a) n += a->ctx.goals.fan_outs();
    return n;
}

const std::map<std::string, uint32_t>& GalacticAiWorld::proposal_stats() const {
    impl_->stats["~ evaluations"] = static_cast<uint32_t>(impl_->eval_count);
    impl_->stats["~ evaluations batched"] = static_cast<uint32_t>(impl_->eval_batched);  // #635
    impl_->stats["~ evaluation fan-outs"] = static_cast<uint32_t>(batched_fan_outs());
    impl_->stats["~ token cache hits"] = static_cast<uint32_t>(impl_->res.cache_hits());
    return impl_->stats;
}
uint64_t GalacticAiWorld::orders_rejected() const { return impl_->rejected; }
GalacticSimTokenResolver::Hooks GalacticAiWorld::diagnostic_hooks() const {
    auto live = impl_->make_hooks();
    GalacticSimTokenResolver::Hooks hooks;
    hooks.script = std::move(live.script);
    hooks.active_goals = std::move(live.active_goals);
    hooks.budget_weight = std::move(live.budget_weight);
    return hooks;
}

const GalacticSimTokenResolver& GalacticAiWorld::resolver() const { return impl_->res; }

bool GalacticAiWorld::free_store_move(int32_t player, objects::ObjectHandle unit, PlanetIndex dest) {
    if (!impl_->player_ai(player)) return false;
    lua::AiArg a;
    a.present = true;
    a.target = static_cast<int32_t>(dest);
    return impl_->free_store_move(kFreeStoreScriptBase + player, unit, a);
}

size_t GalacticAiWorld::pending_free_store_moves() const {
    size_t n = 0;
    for (const FreeStoreMove& m : impl_->fs_moves) n += m.done ? 0u : 1u;
    return n;
}

objects::ObjectHandle GalacticAiWorld::free_store_supply(int32_t player, uint32_t type) const {
    return impl_->player_ai(player) ? impl_->free_store_supply(player, type) : objects::ObjectHandle{};
}

int32_t GalacticAiWorld::free_store_owner(objects::ObjectHandle unit) const {
    const auto it = impl_->unit_reserved.find(impl_->store.id(unit));
    return it == impl_->unit_reserved.end() ? -1 : it->second;
}

uint32_t GalacticAiWorld::task_force_fleet_object(int32_t player, std::string_view tf_name) {
    for (auto& [id, tf] : impl_->tfs)  // id order
        if (tf.player == player && tf.name == tf_name) return impl_->tf_fleet_object(tf);
    return gal::kNoFleet;
}

int32_t GalacticAiWorld::reachable_target(int32_t player, std::string_view perception, std::string_view application,
                                          std::string_view reachability, double probability, PlanetIndex source,
                                          double max_distance) {
    if (!impl_->player_ai(player)) return -1;
    lua::AiFindTargetRequest r;
    r.source.present = true;
    r.source.player = player;
    r.perception = std::string(perception);
    r.application = std::string(application);
    r.reachability = std::string(reachability);
    r.probability = probability;
    if (source != kInvalidPlanet) {
        r.relative.present = true;
        r.relative.target = static_cast<int32_t>(source);
    }
    r.max_distance = max_distance;
    return impl_->find_target(kFreeStoreScriptBase + player, r);
}

bool GalacticAiWorld::goal_blocked(int32_t player, std::string_view goal, int32_t target) {
    PlayerAi* pa = impl_->player_ai(player);
    const uint32_t g = impl_->defs.find_goal(goal);
    return pa && g != kAiNone && pa->blocked(g, target);
}

std::vector<PlanetIndex> GalacticAiWorld::reach_planets(int32_t player, int level) {
    PlayerAi* pa = impl_->player_ai(player);
    if (!pa) return {};
    return pa->source_planets(level);
}

float GalacticAiWorld::plan_production_time(int32_t running) const { return impl_->goal_production_time(running); }

std::vector<uint32_t> GalacticAiWorld::potential_plan_selection(int32_t pp_handle) const {
    std::vector<uint32_t> out;
    const auto it = impl_->pps.find(pp_handle);
    if (it != impl_->pps.end())
        for (const PpSelection& s : it->second.sel) out.push_back(s.type);
    return out;
}

float GalacticAiWorld::potential_plan_nominal_time(int32_t pp_handle) const {
    const auto it = impl_->pps.find(pp_handle);
    return it == impl_->pps.end() ? -1.0f : impl_->pp_nominal_time(it->second);
}

bool GalacticAiWorld::potential_plan_cost(int32_t pp_handle, float* net, float* eta) const {
    const auto it = impl_->pps.find(pp_handle);
    if (it == impl_->pps.end()) return false;
    if (net) *net = it->second.net;
    if (eta) *eta = it->second.eta;
    return true;
}

size_t GalacticAiWorld::planet_queue_slots(PlanetIndex p, uint32_t queue) const {
    const Impl& w = *impl_;
    if (p >= w.planet_queues.size() || queue > 1) return 0;
    return w.planet_queues[p][queue].live_slots();
}

std::vector<GalacticAiWorld::PlanetQueueSlot> GalacticAiWorld::planet_queue_slot_list(PlanetIndex p, uint32_t queue) const {
    const Impl& w = *impl_;
    std::vector<PlanetQueueSlot> out;
    if (p >= w.planet_queues.size() || queue > 1) return out;
    for (const QueueReservation& r : w.planet_queues[p][queue].reservations) out.push_back({r.pp, r.type, r.suspended});
    return out;
}

float GalacticAiWorld::planet_queue_wait(PlanetIndex p, uint32_t queue) const {
    const Impl& w = *impl_;
    if (!w.valid_planet(p) || queue > 1) return 0.0f;
    return w.planet_queues[p][queue].counted_time(w.planet_queue_base_time(p, queue));
}

std::vector<uint32_t> GalacticAiWorld::solve_potential_plan(int32_t player, std::string_view plan, std::string_view goal,
                                                           int32_t target, bool* ok, float* eta) {
    Impl& w = *impl_;
    std::vector<uint32_t> out;
    if (ok) *ok = false;
    PlayerAi* pa = w.player_ai(player);
    const uint32_t p = w.library.find(plan);
    const uint32_t g = w.defs.find_goal(goal);
    if (!pa || p == kAiNone || g == kAiNone) return out;
    PotentialPlanRec rec;
    if (!w.solve_potential_plan(*pa, p, g, target, rec)) return out;
    for (const PpSelection& s : rec.sel) out.push_back(s.type);
    if (ok) *ok = true;
    if (eta) *eta = rec.eta;
    return out;
}

void GalacticAiWorld::hash(StateHasher& h) const {
    const Impl& w = *impl_;
    // bkg2 b0099: not hashed. The CRC is taken after the frame's update_player calls, whose drains empty the queue (a
    // save may still hold one taken between the sim step and the drain, #122).
    assert(w.lost_tfs.empty() && w.lost_members.empty());
    profile::Steps steps;  // wall clock only: which part of the AI CRC costs (crc.ai.goals split)
    h.u32(static_cast<uint32_t>(w.ai.size()));
    for (const auto& a : w.ai) {
        h.boolean(a != nullptr);
        if (a) a->ctx.hash(h);
    }
    ALAMO_PROFILE_STEP(steps, "crc.ai.goals.players");
    // #145: the records' field lists (galactic_ai_records.hpp): a map entry is its key, then the record's hashed fields.
    galactic_io::RecordHasher rec(h, &w.store);
    h.u32(static_cast<uint32_t>(w.plans.size()));
    for (const auto& [id, p] : w.plans) {
        h.i32(id);
        visit(rec, p);
    }
    h.u32(static_cast<uint32_t>(w.tfs.size()));
    for (const auto& [id, t] : w.tfs) {
        h.i32(id);
        visit(rec, t);
    }
    h.u32(static_cast<uint32_t>(w.statuses.size()));
    for (const auto& [id, s] : w.statuses) {
        h.i32(id);
        visit(rec, s);
    }
    h.u32(static_cast<uint32_t>(w.builds.size()));
    for (const auto& [id, b] : w.builds) {
        h.i32(id);
        visit(rec, b);
    }
    h.u32(static_cast<uint32_t>(w.pending_builds.size()));
    for (const int32_t b : w.pending_builds) h.i32(b);
    for (const auto& pq : w.planet_queues)
        for (const PlanetBuildQueue& q : pq) visit(rec, q);
    h.u32(static_cast<uint32_t>(w.unit_reserved.size()));
    for (const auto& [u, pp] : w.unit_reserved) {
        h.i32(u);
        h.i32(pp);
    }
    rec.list(w.fs_moves, galactic_io::In::Both, galactic_io::kFreeStoreMoveBytes, galactic_io::visit_each);
    h.u32(static_cast<uint32_t>(w.markup.size()));
    for (const auto& [k, v] : w.markup) {
        h.i32(k.first);
        h.i32(k.second);
        h.f64(v);
    }
    ALAMO_PROFILE_STEP(steps, "crc.ai.goals.records");
    h.u32(static_cast<uint32_t>(w.globals.size()));
    for (const auto& [k, v] : w.globals) {
        h.str(k);
        lua::hash_global_value(h, v);  // L1 final: same bytes for non-table values
    }
    h.u64(w.orders);
    ALAMO_PROFILE_STEP(steps, "crc.ai.goals.globals");
    w.res.prepare_hash(w.cfg.pf, true);
    w.res.hash(h);  // the token resolver's saved state (leaf cache, stamps, observer)
    ALAMO_PROFILE_STEP(steps, "crc.ai.goals.leaf_cache");
}

void GalacticAiWorld::register_crc(CrcRegistry& registry, const std::string& name) const {
    registry.add(name, [this](StateHasher& h) { hash(h); });
}

}  // namespace alamo::ai
