#include "galactic_ai_impl.hpp"

#include <span>
#include "alamo/core/ascii.hpp"
#include "alamo/lua/object_bridge.hpp"

namespace alamo::ai {

// ================================================================ Impl basics

GalacticAiWorld::Impl::Impl(gal::GalacticSim& s, objects::ObjectStore& st, const objects::GameObjectTypes* ty,
                            const FileProvider* fp, GameRandom& r, const AiDefinitions& d, const EquationSet& e,
                            std::vector<GalacticAiTypeInfo> ti, AiOrderSink snk, GalacticAiConfig c)
    : sim(s), store(st), types(ty), files(fp), rng(r), defs(d), eqs(e), tinfo(std::move(ti)), sink(std::move(snk)),
      cfg(std::move(c)), res(s, tinfo, {}) {
    if (types) cat_enum = &types->enums().get(objects::EnumId::GameObjectCategory);  // the loaded enum
    res.set_category_enum(cat_enum);
    for (GalacticAiTypeInfo& t : tinfo)
        if (t.category_mask == 0) {
            uint64_t m = 0;
            for (const std::string& n : t.categories) m |= category_bit(n);
            t.category_mask = m;
        }
    type_mask.assign(sim.rules().types.size(), 0u);
    for (size_t t = 0; t < type_mask.size() && t < tinfo.size(); ++t) type_mask[t] = tinfo[t].category_mask;
    init_queue_phases();  // the galaxy build's queue phases (A2J_RE_BUILD_MARKET §4; drawn by GalacticSim::start)
    load_hint_markup();
    res.set_hooks(make_hooks());
}

// #244: each player's faction markup file, read once per faction and keyed by planet index (retail loads the files with
// the campaign, 0x4e3670, and the planet evaluator 0x65f7b0 takes the faction's set) [M]. A faction without a pair, or
// whose file is missing or has no Galactic_Hints group, has no hint set: its Hints.X tokens fail.
void GalacticAiWorld::Impl::load_hint_markup() {
    player_hints.assign(sim.players().size(), std::nullopt);
    if (!files) return;
    std::map<uint32_t, std::optional<GalacticMarkup>> by_faction;
    std::vector<uint8_t> bytes;
    for (size_t p = 0; p < sim.players().size(); ++p) {
        const uint32_t fac = sim.players()[p].faction;
        if (fac >= sim.rules().factions.size()) continue;
        auto it = by_faction.find(fac);
        if (it == by_faction.end()) {
            const std::string path = galactic_markup_path(cfg.markup_files, sim.rules().factions[fac].name);
            std::optional<GalacticMarkup> m;
            if (!path.empty() && files->read(path, bytes))
                m = parse_galactic_markup(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), path);
            it = by_faction.emplace(fac, std::move(m)).first;
        }
        if (!it->second) continue;
        std::map<int32_t, HintValues>& rows = player_hints[p].emplace();
        for (size_t i = 0; i < sim.map().planets.size(); ++i) {
            const auto row = it->second->find(ai_upper_copy(ai_trim(sim.map().planets.name[i])));
            if (row != it->second->end()) rows.emplace(static_cast<int32_t>(i), row->second);
        }
    }
}

bool GalacticAiWorld::Impl::hint_value(int32_t p, int32_t planet, std::string_view hint, double& out) const {
    if (p < 0 || static_cast<size_t>(p) >= player_hints.size() || !player_hints[static_cast<size_t>(p)]) return false;
    const std::map<int32_t, HintValues>& rows = *player_hints[static_cast<size_t>(p)];
    if (const auto row = rows.find(planet); row != rows.end())
        if (const auto v = row->second.find(hint); v != row->second.end()) out = v->second;
    return true;
}

GalacticSimTokenResolver::Hooks GalacticAiWorld::Impl::make_hooks() {
    GalacticSimTokenResolver::Hooks h;
    h.story_campaign = cfg.story_campaign;
    h.story_perception = cfg.story_perception;
    // storyb t10 (legacy docs/re/STORYB_T10_TRIGGER_AI.md): StoryTrigger reads an AI story flag without clearing it.
    // the planet root passes the planet's object id as the flag's target (-1 = none on a player root).
    h.story_flag = [this](int32_t p, std::string_view name, int32_t location) {
        return story.model != nullptr && story.model->check_ai_flag(p, name, location, false);
    };
    h.interventions_enabled = cfg.interventions_enabled;  // mcx8 t07 Game.InterventionsEnabled
    h.active_goals = [this](int32_t p, std::string_view cat, int32_t& n) { return active_goals(p, cat, n); };
    h.hint = [this](int32_t p, int32_t planet, std::string_view hint, double& out) { return hint_value(p, planet, hint, out); };
    h.markup = [this](int32_t p, int32_t planet) {
        const auto it = markup.find({p, planet});
        return it == markup.end() ? 0.0 : it->second;
    };
    h.ai_credits = [this](int32_t p, double& out) {
        const PlayerAi* pa = player_ai(p);
        if (!pa || !pa->ctx.budget.initialised()) return false;
        out = pa->ctx.budget.pools_total();
        return true;
    };
    // BudgetFractionToBuild 0x667120 fails only without a goal system (AI_GALACTIC_TOKENS) [H]. The AIBudgetClass is
    // embedded in the goal system (+0x190), so it exists before its Init 0x6137b0; Init evaluates the category
    // weights first (AI_GALACTIC_2 §3.2), when every rate / available still holds its constructed 0 [M: ctor zeros]
    // (A2 f t01: failing here made the Empire's Infrastructure / MajorItem equations fail at Init, so Offensive got the
    // whole starting bank).
    // BudgetFractionToBuild 0x667120 step 5 (A2H_GALACTIC_AI_RE §2) [H]: a category's income rate I (+0x50) and pool P
    // (+0x4C), not A / R (the port read R / A before a2h t07); a name with no budget entry gives 0 / 0 [M: the name -> id
    // step is the DLL's].
    h.budget = [this](int32_t p, std::string_view category, float& rate, float& pool) {
        const PlayerAi* pa = player_ai(p);
        if (!pa) return false;
        if (category.empty()) {  // every category: budget +0x68 and the player's credits [H]
            rate = pa->ctx.budget.income_per_second();
            pool = sim.credits(p);
            return true;
        }
        const int32_t c = defs.find_category(category);
        rate = c >= 0 ? pa->ctx.budget.income_rate(c) : 0.0f;
        pool = c >= 0 ? pa->ctx.budget.pool(c) : 0.0f;
        return true;
    };
    h.queue_task = [this](int32_t, int32_t planet, uint32_t queue) {
        return planet >= 0 ? queue_task(static_cast<PlanetIndex>(planet), queue) : GalacticSimTokenResolver::QueueTask{};
    };
    h.difficulty = [this](int32_t p) {
        const PlayerAi* pa = player_ai(p);
        return pa ? pa->difficulty : -1;
    };
    // q6 t03 BudgetAllocation (AI_GALACTIC_TOKENS §8.3): 0x612ee0 looks the key up among the budget's categories (map key
    // = the AIGoalCategoryType value; AiBudget holds them in list order, AiDefinitions::category_value) and returns that
    // category's normalised weight +0x3C; a key no category has -> 0.0. No AI (goal system) -> fails.
    h.budget_weight = [this](int32_t p, int32_t key, double& out) {
        const PlayerAi* pa = player_ai(p);
        if (!pa) return false;
        out = 0.0;
        for (size_t c = 0; c < defs.category_value.size() && c < pa->ctx.budget.size(); ++c)
            if (defs.category_value[c] == key) {
                out = static_cast<double>(pa->ctx.budget.weight(static_cast<int32_t>(c)));
                break;
            }
        return true;
    };
    h.goal_category = [this](std::string_view name) {
        const int32_t c = defs.find_category(name);
        return c >= 0 && static_cast<size_t>(c) < defs.category_value.size() ? defs.category_value[static_cast<size_t>(c)] : -1;
    };
    h.script = [this](const EvalContext& c, std::string_view name, std::span<const Param> params, double& out) {
        return script_evaluate(c, name, params, out);
    };
    return h;
}

// ActiveGoals 0x6e0490 (A2H_GALACTIC_AI_RE §1, A2I_TOKENS_RE §3.3) [H]: key = the one category's AIGoalCategoryType
// VALUE; the result is the size of the active-set vector filed under that category id (0x721f70, an exact key lookup,
// every entry whatever its state; 0 when no category has the value). The goals are filed by their type's Category. The
// literal is converted when the equation is built (AIGoalCategoryType is a plain enum: `[A|B]` or an unknown name never
// builds), so there is no OR of several names here. A name the loaded definitions lack (a non-literal parameter text) or
// a player without a galactic AI fails [L / M]. The parameter checks (exactly one Parameter_Category) are the token's.
bool GalacticAiWorld::Impl::active_goals(int32_t p, std::string_view category, int32_t& out) const {
    const PlayerAi* pa = player_ai(p);
    if (!pa) return false;
    const int32_t id = defs.find_category(category);
    if (id < 0 || static_cast<size_t>(id) >= defs.category_value.size()) return false;
    const int32_t key = defs.category_value[static_cast<size_t>(id)];
    out = 0;
    const auto& active = pa->ctx.goals.active();
    for (size_t c = 0; c < defs.category_value.size() && c < active.size(); ++c)
        if (defs.category_value[c] == key) {
            out = static_cast<int32_t>(active[c].size());
            break;
        }
    return true;
}

// A2H_GALACTIC_AI_RE §2 step 4: the planet's AIPlanetBuildQueue task (0x559b40(planet +0xD0, queue) +0x18) [H]; the
// port's producing task PlanetBuildQueue::current [port]. A task whose plan ended while its production goes on is Ended
// (reclaimed when the PAYG reclaim took it); its goal's BudgetedGoalStruct (G +0x80, 0x612bd0) gives alloc / a / c / h.
GalacticSimTokenResolver::QueueTask GalacticAiWorld::Impl::queue_task(PlanetIndex planet, uint32_t queue) const {
    using QT = GalacticSimTokenResolver::QueueTask;
    QT out;
    if (planet >= planet_queues.size() || queue > 1) return out;
    const PlanetBuildQueue& Q = planet_queues[planet][queue];
    if (Q.current < 0) {
        if (Q.current_queue_id >= 0) out.kind = Q.current == kQueueTaskEndedReclaimed ? QT::Kind::EndedReclaimed : QT::Kind::Ended;
        return out;
    }
    const auto it = builds.find(Q.current);
    if (it == builds.end()) return out;
    const BuildTask& b = it->second;
    if (b.state == BuildState::Finished || b.state == BuildState::Failed) {
        out.kind = b.reclaimed ? QT::Kind::EndedReclaimed : QT::Kind::Ended;
        return out;
    }
    out.kind = QT::Kind::Live;
    const PlayerAi* owner = player_ai(b.player);
    if (const AiBudget::GoalEntry* e = owner ? owner->ctx.budget.goal(b.category, b.goal_key) : nullptr) {
        out.budget = true;
        out.alloc = e->alloc;
        out.a = e->a;
        out.c = e->c;
        out.h = e->h;
    }
    return out;
}

uint32_t GalacticAiWorld::Impl::equation(const std::string& name) const {
    return eqs.find(ai_trim(name));  // EquationSet::find upper-cases the name
}

EvalContext GalacticAiWorld::Impl::eval_context(int32_t self, int32_t opponent, int32_t target) const {
    EvalContext c;
    c.self = self;
    c.target = target;
    c.location = target;
    c.enemy = opponent;     // bound only when the opponent index != -1 [H]
    c.human = first_human();  // -1 with no human: Human-rooted paths fail (AI_GALACTIC_2 Â§4.3) [H]
    return c;
}

bool GalacticAiWorld::Impl::evaluate_id(int32_t self, int32_t opponent, uint32_t e, const std::string& fn, int32_t target,
                                       double& out) {
    if (e == kUnresolved) return false;
    EvalContext c = eval_context(self, opponent, target);
    c.rng = &rng.synced();
    // Enable FunctionMemo even for equations containing Script_ (random_free() already excludes Script_ and Random
    // sub-equations, and script_evaluate() calls memo_guard() immediately after any Lua evaluator runs).
    const bool was_memo = res.function_memo_active();
    if (!was_memo) {
        memo_guard();
        res.function_memo_on(random_free());
    }
    const EvalResult r = ai::evaluate(eqs, e, c, res);
    if (!was_memo) res.function_memo_off();
    count_evaluation(e, fn, r);
    if (!r.ok) return false;
    out = r.value;
    return true;
}

bool GalacticAiWorld::Impl::concurrent_equation(uint32_t e) {
    if (e == kUnresolved || e >= eqs.size()) return false;  // evaluate_id fails it in place
    if (eq_concurrent.size() != eqs.size()) eq_concurrent.assign(eqs.size(), 0);
    uint8_t& state = eq_concurrent[e];
    // 1: on the path being visited, a Function_ cycle (it fails at evaluation, at kMaxDepth, before any Script_ to
    // its right runs)
    if (state != 0) return state != 3;
    state = 1;
    bool pure = true;
    for (const ExprNode& n : eqs.equation(e).expr.nodes) {
        if (n.op == Op::Script) pure = false;  // '#' (Op::Random) is the evaluator's own reseeded LCG: it draws nothing shared
        else if (n.op == Op::Function && n.ref != kUnresolved && !concurrent_equation(n.ref)) pure = false;
        if (!pure) break;
    }
    eq_concurrent[e] = pure ? 2 : 3;
    return pure;
}

void GalacticAiWorld::Impl::build_random_free() {
    // 0 unknown, 1 visiting (a Function_ cycle: not memoised), 2 free, 3 draws
    std::vector<uint8_t> state(eqs.size(), 0);
    const auto visit = [&](auto&& self, uint32_t e) -> bool {
        if (state[e] != 0) return state[e] == 2;
        state[e] = 1;
        bool free = true;
        for (const ExprNode& n : eqs.equation(e).expr.nodes) {
            if (n.op == Op::Random || n.op == Op::Script) free = false;
            else if (n.op == Op::Function && (n.ref == kUnresolved || n.ref >= eqs.size() || !self(self, n.ref))) free = false;
            if (!free) break;
        }
        state[e] = free ? 2 : 3;
        return free;
    };
    eq_random_free.assign(eqs.size(), 0);
    for (uint32_t e = 0; e < eqs.size(); ++e) eq_random_free[e] = visit(visit, e) ? 1 : 0;
}

bool GalacticAiWorld::Impl::evaluate_concurrent(int32_t self, int32_t opponent, uint32_t e, int32_t target, double& out) const {
    if (e == kUnresolved) return false;
    const GalacticSimTokenResolver::Uncounted uncounted;
    const EvalResult r = ai::evaluate(eqs, e, eval_context(self, opponent, target), res);  // rng unset: no Script_
    if (!r.ok) return false;
    out = r.value;
    return true;
}

void GalacticAiWorld::Impl::memo_guard() {
    const uint64_t clears = res.sync_function_memo();
    if (clears == find_target_memo.clears) return;
    find_target_memo.clears = clears;
    target_memo.clear();
    find_target_memo.clear();
}

std::span<const uint8_t> GalacticAiWorld::Impl::random_free() {
    if (eq_random_free.size() != eqs.size()) build_random_free();
    return eq_random_free;
}

bool GalacticAiWorld::Impl::evaluate_concurrent(int32_t self, int32_t opponent, uint32_t e, int32_t target, double& out,
                                               bool& reusable) const {
    const GalacticSimTokenResolver::CachedProbe probe;
    const bool ok = evaluate_concurrent(self, opponent, e, target, out);
    reusable = ok && probe.all_cached();
    return ok;
}

void GalacticAiWorld::Impl::evaluated_batched(int32_t self, int32_t opponent, uint32_t e, const std::string& fn, int32_t target,
                                              bool ok, double value) {
    ++eval_batched;
    if (ok) {
        EvalResult r;
        r.ok = true;
        r.value = value;
        count_evaluation(e, fn, r);
        return;
    }
    const GalacticSimTokenResolver::Uncounted uncounted;  // the failure again, for its site (a diagnostic only)
    count_evaluation(e, fn, ai::evaluate(eqs, e, eval_context(self, opponent, target), res));
}

void GalacticAiWorld::Impl::count_evaluation_batch(uint32_t e, const std::string& fn, uint32_t pos_count,
                                                   uint32_t nonpos_count) {
    const uint64_t total = static_cast<uint64_t>(pos_count) + static_cast<uint64_t>(nonpos_count);
    eval_count += static_cast<int64_t>(total);
    eval_batched += total;
    if (total == 0) return;
    if (eval_stat_slots.size() <= e) eval_stat_slots.resize(static_cast<size_t>(e) + 1);
    EvalStatSlot& slot = eval_stat_slots[e];
    if (slot.name != fn) slot = EvalStatSlot{fn, nullptr, nullptr};
    if (pos_count > 0) {
        if (!slot.pos) slot.pos = &stats[std::string("~ eval pos ") + fn];
        *slot.pos += pos_count;
    }
    if (nonpos_count > 0) {
        if (!slot.nonpos) slot.nonpos = &stats[std::string("~ eval nonpos ") + fn];
        *slot.nonpos += nonpos_count;
    }
}

void GalacticAiWorld::Impl::count_evaluation(uint32_t e, const std::string& fn, const EvalResult& r) {
    ++eval_count;
    // Port diagnostics (never hashed): a failure names its first failing site. sp4a: the success counters are
    // cached per equation id (no key built per evaluation).
    if (r.ok) {
        if (eval_stat_slots.size() <= e) eval_stat_slots.resize(static_cast<size_t>(e) + 1);
        EvalStatSlot& slot = eval_stat_slots[e];
        if (slot.name != fn) slot = EvalStatSlot{fn, nullptr, nullptr};
        const bool pos = r.value > 0.0;
        uint32_t*& n = pos ? slot.pos : slot.nonpos;
        if (!n) n = &stats[std::string("~ eval ") + (pos ? "pos " : "nonpos ") + fn];  // created on first use, as before
        ++*n;
    } else {
        ++stats["~ eval FAIL " + fn + " at " + eval_failure_site(eqs, r)];
    }
}

// Script_<File>.Evaluate (AI_GALACTIC_2 Â§4.4) [H]: Data/Scripts/Evaluators/<File>.lua loaded once as ONE shared
// instance; no cache; PlayerObject = Self, Target = the context target; Evaluate(strings..., number); then
// Evaluator_Clean_Up(). Only a Lua number succeeds. Script globals persist across calls and players.
// Target is the context target as an AI target (AITargetLocationWrapper: Get_Game_Object = the planet,
// Get_Distance), the same wrapper the tactical evaluators get, since retail's evaluator (0x652040) is one function for
// both modes; it is set only when there is a target (a goal without one leaves the global as the script left it).
// Fall of the Republic's GetSmugglingLevel calls Target.Get_Game_Object().
bool GalacticAiWorld::Impl::script_evaluate(const EvalContext& c, std::string_view name, std::span<const Param> params,
                                            double& out) {
    if (!files || !runtime) return false;
    lua::LuaVm* vm = scripts.vm(*runtime, *files, name, errors);
    if (!vm) return false;
    vm->set_time(now_seconds(sim));
    vm->set_frame(static_cast<uint32_t>(sim.frame()));
    lua::set_player_global(*vm, "PlayerObject", c.self);
    if (c.target >= 0 && valid_planet(static_cast<PlanetIndex>(c.target))) lua::set_ai_target_global(*vm, "Target", c.target);
    const bool ok = ScriptEvaluators::evaluate(*vm, name, params, out, errors);
    memo_guard();  // invalidate FunctionMemo immediately if the Lua evaluator mutated galaxy state
    return ok;
}

std::vector<ObjectHandle> GalacticAiWorld::Impl::player_units(int32_t p) const {
    std::vector<ObjectHandle> out;
    for (const gal::FleetState& f : sim.fleets())
        if (f.alive && f.owner == p)
            for (const ObjectHandle u : f.contents)
                if (store.alive(u)) out.push_back(u);
    for (const gal::PlanetState& ps : sim.planets())
        for (const ObjectHandle u : ps.surface)
            if (store.alive(u) && store.owner(u) == p) out.push_back(u);
    return out;
}

void GalacticAiWorld::Impl::ensure_unit_loc_memo() const {
    if (!unit_loc_memo) return;
    const uint64_t st = store.stamp();
    if (unit_loc_memo->store_stamp == st && unit_loc_memo->orders_stamp == orders) return;
    unit_loc_memo->fleet.clear();
    unit_loc_memo->surface.clear();
    const auto fleets = sim.fleets();
    for (uint32_t i = 0; i < fleets.size(); ++i)
        if (fleets[i].alive)
            for (const ObjectHandle c : fleets[i].contents) unit_loc_memo->fleet.try_emplace(c.value, i);
    const auto planets = sim.planets();
    for (size_t i = 0; i < planets.size(); ++i) {
        const auto pi = static_cast<PlanetIndex>(i);
        for (const ObjectHandle u : planets[i].surface) unit_loc_memo->surface.try_emplace(u.value, pi);
    }
    unit_loc_memo->store_stamp = st;
    unit_loc_memo->orders_stamp = orders;
}

uint32_t GalacticAiWorld::Impl::fleet_of_unit(ObjectHandle u) const {
    if (unit_loc_memo && u) {
        ensure_unit_loc_memo();
        const auto it = unit_loc_memo->fleet.find(u.value);
        return it == unit_loc_memo->fleet.end() ? gal::kNoFleet : it->second;
    }
    return u && store.exists(u) ? sim.fleet_containing(u, store.owner(u)) : sim.fleet_containing(u);  // between sim steps
}

PlanetIndex GalacticAiWorld::Impl::planet_of_unit(ObjectHandle u) const {
    const uint32_t f = fleet_of_unit(u);
    if (f != gal::kNoFleet) return sim.fleets()[f].moving ? kInvalidPlanet : sim.fleets()[f].planet;
    if (unit_loc_memo && u) {
        const auto it = unit_loc_memo->surface.find(u.value);
        return it == unit_loc_memo->surface.end() ? kInvalidPlanet : it->second;
    }
    return sim.surface_planet_of(u);
}

// Prevent_AI_Usage(true) removes a unit from the owner's free store (0x57edbc).
// The galactic store is derived, so use the flag already saved with the story object.
bool GalacticAiWorld::Impl::script_prevents_ai(ObjectHandle u) const {
    const auto* state = story.objects ? story.objects->find_state(store.id(u)) : nullptr;
    return state && state->prevent_ai_usage;
}

bool GalacticAiWorld::Impl::is_free_unit(ObjectHandle u, int32_t player) const {
    if (!store.alive(u) || (player >= 0 && store.owner(u) != player) || script_prevents_ai(u)) return false;
    for (const auto& [id, t] : tfs)
        if (t.alive && std::find(t.units.begin(), t.units.end(), u) != t.units.end()) return false;
    return true;
}

std::vector<ObjectHandle> GalacticAiWorld::Impl::free_units(int32_t p) const {
    std::vector<ObjectHandle> out;
    const std::vector<ObjectHandle> units = player_units(p);
    if (units.empty()) return out;
    // Batch the task-force check in is_free_unit. Large mods have hundreds of units per player.
    std::vector<uint64_t> owned;
    for (const auto& [id, t] : tfs)
        if (t.alive)
            for (const ObjectHandle u : t.units) owned.push_back(u.value);
    std::sort(owned.begin(), owned.end());
    for (const ObjectHandle u : units)
        if (!std::binary_search(owned.begin(), owned.end(), u.value) && !script_prevents_ai(u)) out.push_back(u);
    return out;
}

PlanetIndex GalacticAiWorld::Impl::planet_arg(const lua::AiArg& a) const {
    if (a.target >= 0) return static_cast<PlanetIndex>(a.target);
    if (a.object) {
        const PlanetIndex p = sim.planet_of(a.object);
        if (p != kInvalidPlanet) return p;
        return planet_of_unit(a.object);
    }
    if (a.task_force >= 0) {
        const auto it = tfs.find(a.task_force);
        if (it != tfs.end())
            for (const ObjectHandle u : it->second.units) {
                const PlanetIndex p = planet_of_unit(u);
                if (p != kInvalidPlanet) return p;
            }
    }
    return kInvalidPlanet;
}

cmd::RejectReason GalacticAiWorld::Impl::order(int32_t player, const cmd::EventData& ev, const std::string& what) {
    return note_order(player, sink ? sink(static_cast<uint8_t>(player), ev) : cmd::RejectReason::Unhandled, what);
}

// The bookkeeping of order() for an AI command the AI executes as a direct call instead of an event.
cmd::RejectReason GalacticAiWorld::Impl::note_order(int32_t player, cmd::RejectReason r, const std::string& what) {
    ++orders;
    if (r != cmd::RejectReason::None) ++rejected;
    decide(player, "order " + what + (r == cmd::RejectReason::None ? "" : " rejected " + std::string(cmd::reject_reason_name(r))));
    return r;
}

// FleetManagement (event id 8, A2 galactic hook; AI_GALACTIC_2 Â§5.4) executed directly like every AI order.
cmd::RejectReason GalacticAiWorld::Impl::fleet_op(int32_t player, gal::FleetOp op, uint32_t target, uint32_t fleet, uint32_t unit,
                                                  const std::string& what) {
    return order(player, gal::fleet_management_event(op, target, fleet, unit), what);
}

// Launch (op 4) a surface unit into the orbit fleet (found or made), then form (op 0) it into `fleet` when that is
// another fleet [H: op order]. kAloneFleet = a fleet of its own; kNoFleet = it stays in the orbit fleet [port: the
// sim has no company transports, so a launched ground company jumps only with a ship of the orbit fleet].
bool GalacticAiWorld::Impl::launch_and_form(int32_t player, PlanetIndex p, ObjectHandle unit, uint32_t fleet) {
    if (!valid_planet(p) || !store.alive(unit)) return false;
    const uint32_t uid = static_cast<uint32_t>(store.id(unit));
    const std::string un = std::to_string(uid);
    if (fleet_op(player, gal::kFleetLaunch, cmd::kNoObject, cmd::kNoObject, uid, "launch " + un + " at " + planet_name(p)) !=
        cmd::RejectReason::None)
        return false;
    if (fleet == gal::kNoFleet) return true;
    const uint32_t now_in = fleet_of_unit(unit);
    if (fleet == now_in) return true;
    uint32_t fid = cmd::kNoObject;
    if (fleet != kAloneFleet) {
        if (fleet >= sim.fleets().size() || !sim.fleets()[fleet].alive) return true;
        fid = static_cast<uint32_t>(store.id(sim.fleets()[fleet].object));
    }
    return fleet_op(player, gal::kFleetForm, static_cast<uint32_t>(store.id(sim.planets()[p].object)), fid, uid,
                    "form " + un + (fid == cmd::kNoObject ? std::string(" alone") : " into fleet " + std::to_string(fid))) ==
           cmd::RejectReason::None;
}

bool GalacticAiWorld::Impl::move_fleet(int32_t player, uint32_t fleet, PlanetIndex to) {
    if (fleet == gal::kNoFleet || !valid_planet(to)) return false;
    cmd::EventData ev(cmd::EventType::MoveObjectToObject);
    ev.set("object", static_cast<uint32_t>(store.id(sim.fleets()[fleet].object)));
    ev.set("target", static_cast<uint32_t>(store.id(sim.planets()[to].object)));
    return order(player, ev, "move fleet " + std::to_string(store.id(sim.fleets()[fleet].object)) + " -> " + planet_name(to)) ==
           cmd::RejectReason::None;
}

// #1617: during assembly, a movement order to a friendly rally point must not use
// the unrestricted player route through hostile systems. Send the actual waypoints
// so execution cannot choose the same hostile shortcut again. Move_To keeps its own mode.
bool GalacticAiWorld::Impl::move_to_stage(int32_t player, uint32_t fleet, PlanetIndex to, bool pickup) {
    if (fleet >= sim.fleets().size() || !valid_planet(to)) return false;
    const auto& f = sim.fleets()[fleet];
    if (!f.alive || f.moving || !valid_planet(f.planet)) return false;
    const auto req = gal::PathRequest::for_ai_mode(f.planet, to, sim.hidden(f.object) ? 5 : 2);
    gal::PathScratch scratch;
    std::vector<PlanetIndex> path;
    const auto view = sim.player_view(player, true);
    if (!gal::find_fleet_path(sim.graph(), view, req, scratch, path) || path.size() < 2) {
        decide(player, "no staging path " + planet_name(f.planet) + " -> " + planet_name(to));
        return false;
    }
    // MovementBlockStatus requests one hop and checks the route again after arriving
    // (0x6aedc0, #1616). A pickup order keeps its destination until it reaches its passenger.
    // Corruption factions need the full route for intermediate orbit tolls.
    if (!pickup && !view.benefits_from_corruption) path.resize(2);
    std::vector<uint32_t> waypoints;
    for (size_t i = 1; i < path.size(); ++i) waypoints.push_back(static_cast<uint32_t>(store.id(sim.planets()[path[i]].object)));
    const auto id = static_cast<uint32_t>(store.id(f.object));
    cmd::EventData ev(cmd::EventType::MoveThroughObjects);
    ev.set("object", id).set_ids("waypoints", std::move(waypoints));
    return order(player, ev, "move fleet " + std::to_string(id) + " -> " + planet_name(path.back())) == cmd::RejectReason::None;
}

double GalacticAiWorld::Impl::sync_eta(int32_t player, ObjectHandle u, PlanetIndex from, PlanetIndex to) {
    // 0x648e80 (Q2F_T09_RE_ANSWERS Q2.4) [H code; M units]: distance = the AI all-pairs path length (0x690f10 on the
    // player's matrix, 0x691370) from the unit's planet; speed = s x f x FPS x m with s the unit type's hyperspace speed
    // (a company with none: its transport's [port]), f the faction's speed multiplier and m the mode speed scale, read as
    // the fleet speed multiplier as in the build-market travel term [M]. Fails without a planet, path or speed.
    if (!valid_planet(from) || !valid_planet(to)) return -1.0;
    if (from == to) return 0.0;
    const AiPathFinder* finder = ensure_path_finder(player);
    if (!finder || !finder->created()) return -1.0;
    std::vector<PlanetIndex> path;
    std::vector<uint32_t> wts;
    finder->get_path(from, to, path, &wts);
    if (path.size() < 2) return -1.0;
    const uint32_t type = store.type(u);
    const gal::TypeInfo* ti = type_info(type);
    float hs = ti ? ti->hyperspace_speed : 0.0f;
    if (!(hs > 0.0f)) {
        const gal::TypeInfo* tt = type_info(travel_type_of(type));
        hs = tt ? tt->hyperspace_speed : 0.0f;
    }
    const auto players = sim.players();
    const auto& rules = sim.rules();
    const uint32_t fi = player >= 0 && static_cast<size_t>(player) < players.size() ? players[static_cast<size_t>(player)].faction : gal::kNoIndex;
    const float fs = (fi < rules.factions.size() ? rules.factions[fi].hyperspace_speed_factor : 1.0f) * sim.fleet_speed_multiplier();
    const double speed = static_cast<double>(hs) * static_cast<double>(fs) * kAiFps;
    if (!(speed > 0.0)) return -1.0;
    return ai_path_length(wts, path.size()) / speed;
}

// The galactic path finder's node order (0x3f1c10 = the GOM planet list, FindPlanet.Get_All_Planets order: newest
// object first, ObjectStore::objects_newest_first) as a rank per planet row: descending object id (ids grow with
// creation; planet objects are never replaced). Rows without a live object go last in row order.
std::span<const uint32_t> GalacticAiWorld::Impl::planet_node_rank() {
    const auto planets = sim.planets();
    if (node_rank.size() == planets.size()) return node_rank;
    std::vector<PlanetIndex> order(planets.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = static_cast<PlanetIndex>(i);
    auto key = [&](PlanetIndex p) -> int64_t {
        return store.alive(planets[p].object) ? static_cast<int64_t>(store.id(planets[p].object)) : int64_t{-1};
    };
    std::stable_sort(order.begin(), order.end(), [&](PlanetIndex a, PlanetIndex b) { return key(a) > key(b); });
    node_rank.assign(planets.size(), 0);
    for (size_t k = 0; k < order.size(); ++k) node_rank[order[k]] = static_cast<uint32_t>(k);
    stage_adj = {};
    return node_rank;
}

const StageAdjacency& GalacticAiWorld::Impl::stage_adjacency() {
    const std::span<const uint32_t> rank = planet_node_rank();  // resets stage_adj when it rebuilds
    if (stage_adj.begin.size() != sim.graph().size() + 1) stage_adj = ai_stage_adjacency(sim.graph(), rank);
    return stage_adj;
}

// Lua _FindStageArea (FindStageAreaClass::Lua_Call 0x6990f0, A2K_T02_RE_ANSWERS Q1) [H]: the target's reachability slot 6
// (0x664450) at the level = the task force's goal Reachability (0 = Friendly_only without a task force): the first planet
// held by the player or an ally in the target's per-target flood list (PlayerAi::stage_of); level 4 -> the target, level
// > 5 or an empty list -> nil. The link mask is ignored in galactic; no exclude / include list. A game-object target
// resolves to its planet (planet_arg). In HotM this gives the Underworld The_Maw for Kashyyyk and Kuat and Shola for
// Corellia (retail's 0.2933 / 0.6178 Kashyyyk markups, no third one at 372).
PlanetIndex GalacticAiWorld::Impl::lua_stage_area(int32_t player, PlanetIndex target, int level) {
    PlayerAi* pa = player_ai(player);
    return pa ? pa->stage_of(target, level) : kInvalidPlanet;
}

int GalacticAiWorld::Impl::tf_reachability(int32_t tf) const {
    const auto it = tfs.find(tf);
    if (it == tfs.end()) return 0;
    const auto pit = plans.find(it->second.plan);
    if (pit == plans.end() || pit->second.goal_type >= defs.goals.size()) return 0;
    return static_cast<int>(defs.goals[pit->second.goal_type].reachability);
}

int32_t GalacticAiWorld::Impl::find_stage_area(int32_t, const lua::AiArg& player, const lua::AiArg& target, const lua::AiArg& tf) {
    if (player.player < 0) return -1;
    const int level = tf.present && tf.task_force >= 0 ? tf_reachability(tf.task_force) : 0;
    const PlanetIndex s = lua_stage_area(player.player, planet_arg(target), level);
    return s == kInvalidPlanet ? -1 : static_cast<int32_t>(s);
}

uint32_t GalacticAiWorld::starbase_candidate(PlanetIndex planet) const { return impl_->next_starbase_type(planet); }

PlanetIndex GalacticAiWorld::stage_area(int32_t player, PlanetIndex target, int level) {
    return impl_->lua_stage_area(player, target, level);
}

std::vector<PlanetIndex> GalacticAiWorld::stage_list(int32_t player, PlanetIndex target, int level) {
    PlayerAi* pa = impl_->player_ai(player);
    return pa ? pa->stage_list(target, level) : std::vector<PlanetIndex>{};
}

// 0x3f8fd0(planet behaviour, planet): the planet-specific replacement of a generic DUMMY_STAR_BASE team type
// (A2M_R3_RE_A §1.2, AI_GALACTIC_2 §1.2) [H]. Keyed on the PLANET OWNER's faction, not on the planning player:
//   - no starbase on the planet: Rebel owner -> Rebel_Star_Base_1, Empire owner -> Empire_Star_Base_1, any other owner
//     (Underworld included) -> none;
//   - a starbase: its type's Next_Level_Base (+0x8c0);
//   - level gate: allowed = 0 when a starbase item is in either production queue of the planet (0x401db0); else 1 when
//     the starbase has no owner (D +0x13c = -1) and Max_Space_Base != 0; else level + 1 when level < 5 (0 when
//     Max_Space_Base < level + 1). The candidate is returned when its Base_Level <= allowed.
// No can-build test here: Production Setup C vetoes a type 0x2804d0 refuses (permanent veto).
uint32_t GalacticAiWorld::Impl::next_starbase_type(PlanetIndex p) const {
    if (!valid_planet(p)) return gal::kNoIndex;
    const auto& rules = sim.rules();
    const gal::PlanetState& ps = sim.planets()[p];
    uint32_t cand = gal::kNoIndex;
    const uint32_t sb = sim.starbase_type(p);
    if (sb == gal::kNoIndex) {
        const auto players = sim.players();
        if (ps.owner < 0 || static_cast<size_t>(ps.owner) >= players.size()) return gal::kNoIndex;
        const uint32_t f = players[static_cast<size_t>(ps.owner)].faction;
        if (f >= rules.factions.size()) return gal::kNoIndex;
        const std::string& fn = rules.factions[f].name;
        // [name-ok-begin: retail faction and type names in 0x3f8fd0, legacy docs/re/A2M_R3_RE_A.md §1.2]
        if (ascii_iequals(fn, "Rebel")) cand = rules.find_type("Rebel_Star_Base_1");
        else if (ascii_iequals(fn, "Empire")) cand = rules.find_type("Empire_Star_Base_1");
        // [name-ok-end]
    } else {
        cand = rules.types[sb].next_level_base;
    }
    if (cand >= rules.types.size()) return gal::kNoIndex;
    const int32_t max_level = sim.max_starbase_level(static_cast<PlanetIndex>(p));  // 0x372780 (tag absent -> 5 [port]; mcx6 story value)
    bool queued = false;
    for (const auto& q : ps.queue)
        for (const gal::BuildEntry& e : q)
            queued = queued || (e.type < rules.types.size() && gal::is_star_base_type(rules.types[e.type]));
    int32_t allowed = 0;
    if (queued) allowed = 0;
    else if (ps.starbase_owner == gal::kNoPlayer) allowed = max_level != 0 ? 1 : 0;
    // mcx5 (MCX5_RE_ANSWERS Q1.5, 0x3f8fd0 at 0x3f91c6 [H]): only a base at exactly level 5 (a literal) gets no upgrade;
    // the planet's maximum (data) bounds the rest. MaximumStarbaseLevel is never read here.
    else if (ps.starbase_level != 5) allowed = max_level < ps.starbase_level + 1 ? 0 : ps.starbase_level + 1;
    return rules.types[cand].base_level <= allowed ? cand : gal::kNoIndex;
}

int32_t GalacticAiWorld::Impl::script_player(int32_t script) const {
    if (script >= kFreeStoreScriptBase) return script - kFreeStoreScriptBase;
    const auto it = plans.find(script);
    return it == plans.end() ? -1 : it->second.player;
}

// Planet targets (PlanetAITargetLocation slot 4 = 0x665a30, legacy docs/re/BKG1_RE_ANSWERS.md §3.B.4 [H]): false
// without an AI player or unless Is_Planet_Revealed 0x3fa420 holds (it takes no player: hidden -> false, then
// auto-reveal, else the local human's byte). Then one bit by the owner, in this order: the AI player itself ->
// Friendly; a neutral faction -> Neutral; an ally (relation entry 0) -> false for every flag; anyone else -> Enemy.
// Contested is never read; Global never applies to a planet. [port] An unowned planet counts as the neutral player
// (§3.B.7 item 4).
bool GalacticAiWorld::Impl::applies(int32_t self, int32_t target, uint32_t flags) const {
    if (self < 0 || target < 0 || !valid_planet(static_cast<PlanetIndex>(target))) return false;
    if (!sim.is_planet_revealed(static_cast<PlanetIndex>(target))) return false;
    const int32_t owner = sim.planets()[static_cast<size_t>(target)].owner;
    if (owner == self) return (flags & app::Friendly) != 0;
    const auto players = sim.players();
    const auto& rules = sim.rules();
    const bool owned = owner >= 0 && static_cast<size_t>(owner) < players.size();
    if (!owned || (players[static_cast<size_t>(owner)].faction < rules.factions.size() &&
                   rules.factions[players[static_cast<size_t>(owner)].faction].is_neutral))
        return (flags & app::Neutral) != 0;
    if (sim.allied(self, owner)) return false;
    return (flags & app::Enemy) != 0;
}

}  // namespace alamo::ai
