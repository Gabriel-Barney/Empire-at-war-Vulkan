#include "galactic_ai_impl.hpp"

#include <span>
#include "alamo/core/profile.hpp"

namespace alamo::ai {

// ================================================================ PlayerAi

// Slot 9 of the galactic goal system (0x6b84f0, A2L_T03_RE_ANSWERS Q2.1) [H]: an active goal is never blocked (the
// caller, GoalSystem::skip, tests that first); a goal without a target is not blocked; otherwise it is blocked when
// the target's slot 6 (link mask -1, no exclude / include list) at the goal type's level is null. That is stage_of:
// the per-target flood from the target (or its passable neighbours), cached 10 x FPS sim frames per (target, level);
// level 4 returns the target (never blocked); levels > 5 have no galactic answer (always blocked).
bool PlayerAi::blocked(uint32_t goal_type, int32_t target) {
    if (target < 0) return false;
    return stage_of(static_cast<PlanetIndex>(target), static_cast<int>(w->defs.goals[goal_type].reachability)) == kInvalidPlanet;
}

// The reachability flood 0x3f12e0 from the player's planets (row order) at AI level `mode` (FIXPASS_GALACTIC §1.4,
// ai_reach_flood): reached = Edge_Cost accepts the planet as the destination, expanded = accepted as a transit planet,
// with the corrected request flags (Friendly_Only: everything but fog off, so only planets held by the player or an
// ally that are not dangerous). Danger = the AI's Is_Planet_Dangerous (GalacticPerception::fill_view). Returns the
// reached planets in flood output order.
std::vector<PlanetIndex> PlayerAi::flood(int mode, std::vector<uint8_t>* reached) {
    const gal::PlanetGraph& g = w->sim.graph();
    gal::PlayerView view = w->sim.player_view(player, true);  // flood: path rules only
    view.dangerous = w->ai_dangerous(player);
    const auto planets = w->sim.planets();
    std::vector<PlanetIndex> starts;
    for (size_t i = 0; i < planets.size(); ++i)
        if (planets[i].is_planet && planets[i].owner == player) starts.push_back(static_cast<PlanetIndex>(i));
    std::vector<uint8_t> r;
    std::vector<PlanetIndex> out = ai_reach_flood(g, view, starts, mode, &r);
    r.resize(planets.size(), 0);
    if (reached) *reached = std::move(r);
    return out;
}

gal::Bitset GalacticAiWorld::Impl::ai_dangerous(int32_t player) const {
    if (snap.planet_count != sim.planets().size()) return {};
    ALAMO_PROFILE_SCOPE("ai.gal.danger");  // the perception reader on the goal / market paths
    gal::PlayerView v;
    perc.fill_view(snap, player, v);
    return std::move(v.dangerous);
}

// 0x665160 (AI_GALACTIC_3 Â§8) [H; M level flags]: recomputed when more than 10 x FPS frames old.
const std::vector<PlanetIndex>& PlayerAi::source_planets(int level) {
    // mcx5 (MCX5_RE_ANSWERS Q1.6 [H]): six slots, one per AIGoalReachabilityType 0..5 (a code enum); a level outside that
    // range (unsigned compare) returns without work, no clamp.
    static const std::vector<PlanetIndex> kNone;
    if (level < 0 || level > 5) return kNone;
    SourceList& s = sources[static_cast<size_t>(level)];
    if (s.frame < 0 || w->now - s.frame > static_cast<int64_t>(10 * kAiFps)) {
        s.frame = w->now;
        s.planets = flood(level, nullptr);
    }
    return s.planets;
}

const std::vector<PlanetIndex>& PlayerAi::stage_list(PlanetIndex target, int level) {
    static const std::vector<PlanetIndex> kNone;
    const size_t n = w->sim.planets().size();
    if (target >= n || level < 0 || level > 5) return kNone;
    if (stage_lists.size() != n) stage_lists.assign(n, {});
    SourceList& s = stage_lists[target][static_cast<size_t>(level)];
    if (s.frame < 0 || w->now - s.frame > static_cast<int64_t>(10 * kAiFps)) {
        s.frame = w->now;
        const auto make_view = [&] {
            gal::PlayerView v = w->sim.player_view(player, true);  // stage flood: path rules only
            v.dangerous = w->ai_dangerous(player);
            return v;
        };
        std::optional<gal::PlayerView> own;
        const gal::PlayerView& view = in_slice ? (slice_view ? *slice_view : slice_view.emplace(make_view()))
                                               : own.emplace(make_view());
        s.planets = ai_stage_flood(w->sim.graph(), view, target, level, w->stage_adjacency());
    }
    return s.planets;
}

PlanetIndex PlayerAi::stage_of(PlanetIndex target, int level) {
    if (!w->valid_planet(target) || level > 5 || level < 0) return kInvalidPlanet;
    if (level == 4) return target;
    const std::vector<PlanetIndex>& list = stage_list(target, level);
    return list.empty() ? kInvalidPlanet : list.front();
}

PlanetIndex PlayerAi::setup_stage(PlanetIndex target, int level, const TaskForceDef& tf, std::span<const PlanetIndex> chosen) {
    if (!w->valid_planet(target)) return kInvalidPlanet;
    if (level == 4 || level > 5 || level < 0) return target;  // slot 6: level 4 = the target; > 5 null -> the target
    const bool exclude = tf.require_unique_stage, include = !exclude && tf.require_matching_stage && !chosen.empty();
    auto in_chosen = [&](PlanetIndex p) { return std::find(chosen.begin(), chosen.end(), p) != chosen.end(); };
    for (const PlanetIndex p : stage_list(target, level)) {
        if (exclude && in_chosen(p)) continue;
        if (include && !in_chosen(p)) continue;
        return p;
    }
    return target;
}

// The AI's remaining galactic population for the solver 0x5f5080 (AI_GALACTIC_3 Â§3.5) [H; M "committed"]: capacity -
// pop of the galactic free-store units (skipping units at unusable planets) - the population committed by the
// player's instantiated plans (PP+0x1A8 over the budget's goal structs).
double GalacticAiWorld::Impl::ai_remaining_pop(int32_t player, std::span<const ObjectHandle> fu) const {
    double r = static_cast<double>(sim.population_capacity(player));
    for (const ObjectHandle u : fu) {
        // A2 gal t04: "unusable planet" = not revealed (Is_Planet_Revealed 0x3fa420, A2GAL_READINGS 2.3) [H].
        if (sim.population_skips(player, planet_of_unit(u))) continue;
        r -= pop_of(store.type(u));
    }
    for (const auto& [id, pi] : plans) {
        if (pi.player != player || pi.ended) continue;
        const auto it = pps.find(pi.pp);
        if (it != pps.end()) r -= it->second.pop;
    }
    return r;
}

double GalacticAiWorld::Impl::ai_remaining_pop(int32_t player) const {
    return ai_remaining_pop(player, free_units(player));
}

bool PlayerAi::accept(Goal& g) {
    // Find_Plan_For_Goal (0x6bae50): template-enabled plans serving the type, library order; ONE synced draw.
    std::vector<uint32_t> cand;
    std::vector<double> ratio;
    for (size_t i = 0; i < w->library.plans.size(); ++i)
        if (ctx.templates.plan_value(static_cast<uint32_t>(i)) > 0 && w->library.plans[i].serves(g.type)) {
            cand.push_back(static_cast<uint32_t>(i));
            ratio.push_back(ctx.learning.plan_success_ratio(static_cast<uint32_t>(i)));
        }
    const std::string& gname = w->defs.goals[g.type].name;
    if (cand.empty()) {
        ++w->stats[gname + " no plan"];
        return false;
    }
    const uint32_t k = pick_weighted(ratio, w->rng.synced());
    const uint32_t plan = cand[k];
    // PotentialPlan solve at proposal time (draws Plan Setup C / IgnoreTarget contrast / MagicPlan floats).
    // Init's first solve ignores the free-store reservations and reserves nothing (A1_READINGS §28.6 step 1).
    PotentialPlanRec pp;
    if (!w->solve_potential_plan(*this, plan, g.type, g.target, pp, true)) {
        ++w->stats[gname + " no potential plan (" + w->library.plans[plan].name + ")"];
        return false;
    }
    ++w->stats[gname + " accepted"];
    const int32_t h = w->next_pp++;
    g.plan = plan;
    g.pp_valid = true;
    g.cost = pp.net;  // Init 0x6c0d00: net cost -> goal +0x78, ETA -> +0x7c
    g.eta = pp.eta;
    g.nominal_time = w->pp_nominal_time(pp);  // AllowedTime base 0x6c0450(PP) [H]
    g.pp_handle = h;
    w->pps.emplace(h, std::move(pp));
    return true;
}

bool PlayerAi::plan_invalid(const Goal& g) {
    if (g.running < 0) return true;
    const auto it = w->plans.find(g.running);
    return it == w->plans.end() || it->second.ended || w->pp_stolen(g.pp_handle);
}

bool PlayerAi::replaceable(const Goal& g) {
    if (g.running < 0) return true;
    const auto it = w->plans.find(g.running);
    return it == w->plans.end() || !it->second.non_removable;
}

bool PlayerAi::can_fund(const Goal& g) {
    const int32_t c = category_of(g);
    if (ctx.budget.has_goal(c, g.serial)) return ctx.budget.can_fund_goal(c, g.serial);
    return ctx.budget.can_fund(c, g.cost, g.eta, time_limit(g));
}

// Accept-time gross test 0x6139f0 (A2M_R3_RE_A §1.1) [H]: P / I with the record's or the goal's horizon.
bool PlayerAi::can_fund_accept(const Goal& g) {
    const int32_t c = category_of(g);
    if (ctx.budget.has_goal(c, g.serial)) return ctx.budget.can_fund_gross_goal(c, g.serial);
    return ctx.budget.can_fund_gross(c, g.cost, g.eta, time_limit(g));
}

void PlayerAi::budget_add(Goal& g) {
    if (ctx.budget.add_goal(category_of(g), g.serial, g.cost, g.eta, time_limit(g))) g.budgeted = true;
}

void PlayerAi::budget_release(Goal& g) {
    if (!g.budgeted) return;
    float r = 0.0f;  // PAYG reclaim 0x5f7d40, computed when the plan ended (its build tasks are gone by now)
    if (const auto it = w->reclaim.find(g.serial); it != w->reclaim.end()) {
        r = it->second;
        w->reclaim.erase(it);
    }
    ctx.budget.release(category_of(g), g.serial, r);
    g.budgeted = false;
}

void PlayerAi::budget_weights() {
    // 0x614590 / 0x6137b0 (AI_GALACTIC_TOKENS §9.5): each member in insertion order; with an equation, the start value is
    // the previous normalised weight and a failing equation keeps it; without one (allowance-only, or its template was
    // removed) the weight is 0 but the member counts. Negatives -> 0, w / Σw, 1 / members when Σw = 0 (AiBudget).
    const size_t n = w->defs.categories.size();
    std::vector<float> raw(n, 0.0f);
    struct Entry {
        int32_t ci = 0;
        uint32_t eq = kUnresolved;
        const std::string* name = nullptr;
        double value = 0.0;
        uint8_t prepared = 0;
        uint8_t ok = 0;
    };
    std::vector<Entry> entries;
    entries.reserve(ctx.budget.members().size());
    std::vector<uint32_t> prep;
    for (const int32_t ci : ctx.budget.members()) {
        const std::string& eq_name = ctx.templates.budget_equation(ci);
        if (eq_name.empty()) continue;
        const uint32_t eq = w->equation(eq_name);
        Entry e{ci, eq, &eq_name, 0.0, 0, 0};
        if (w->concurrent_equation(eq)) {
            e.prepared = 1;
            prep.push_back(static_cast<uint32_t>(entries.size()));
        }
        entries.push_back(e);
    }
    // limit: guard (amortize ParallelFor wakeup over budget weight equations)
    constexpr uint32_t kMinFanOut = 4;
    if (prep.size() >= kMinFanOut) {
        w->memo_guard();
        w->res.function_memo_on(w->random_free());
        {
            const GalacticSimTokenResolver::ParallelGuard pguard(w->res);
            w->cfg.pf(static_cast<uint32_t>(prep.size()), 1, [this, &entries, &prep](uint32_t b, uint32_t e) {
                for (uint32_t i = b; i < e; ++i) {
                    Entry& en = entries[prep[i]];
                    en.ok = w->evaluate_concurrent(player, ctx.opponent, en.eq, -1, en.value) ? 1 : 0;
                }
            });
        }
        w->res.function_memo_off();
    } else {
        for (Entry& en : entries) en.prepared = 0;
    }
    for (const Entry& en : entries) {
        const auto c = static_cast<size_t>(en.ci);
        raw[c] = ctx.budget.initialised() ? ctx.budget.weight(en.ci) : 0.0f;
        double v = 0.0;
        bool ok = false;
        if (en.prepared) {
            w->evaluated_batched(player, ctx.opponent, en.eq, *en.name, -1, en.ok != 0, en.value);
            ok = en.ok != 0;
            v = en.value;
        } else {
            ok = w->evaluate_id(player, ctx.opponent, en.eq, *en.name, -1, v);
        }
        if (ok) raw[c] = static_cast<float>(v);
    }
    if (!ctx.budget.initialised()) ctx.budget.init(raw, w->sim.credits(player));
    else ctx.budget.reweight(raw);
}

void PlayerAi::apply_template_budget() {
    // §9.5 [H]: template apply 0x670ed0 inserts its <Budget> entries (0x615420), then its Tactical_Budget_Allowance entries
    // (0x615550) [M: the order of the two lists]; a category joins the map at its first insert and never leaves. Every
    // insert call and every removal (0x612ac0, which also re-applies the remaining templates) sets the reset flag, so the
    // next income tick re-splits every pool to credits x w.
    bool reset = ctx.templates.last_removed();
    for (const uint32_t t : ctx.templates.last_applied()) {
        const TemplateDef& d = w->defs.templates[t];
        for (const auto& e : d.budget) ctx.budget.add_member(e.first);
        for (const auto& e : d.tactical_allowance) ctx.budget.add_member(e.first);
        reset = reset || !d.budget.empty() || !d.tactical_allowance.empty();
    }
    if (reset) ctx.budget.mark_reset();
}

// Per galactic income tick (0x614340 from 0x4b2ef0, AI_GALACTIC_2 Â§3.1) [H]: GalacticSim's income-tick listener
// (A2 galactic hook), per AI player inside the payment loop right after its Add_Credits, never on a zero-income
// cycle (A2GAL_READINGS 1.1); income = the raw Player_Income (before Credit_Multiplier, floor and cap) [H],
// T = the income period; the drift reads the credits after this player's Add_Credits.
void GalacticAiWorld::Impl::on_income(const gal::IncomeTick& t) {
    PlayerAi* pa = player_ai(t.player);
    if (!pa || !pa->ctx.budget.initialised()) return;
    if (t.player < 0 || static_cast<size_t>(t.player) >= sim.players().size() || sim.players()[static_cast<size_t>(t.player)].human) return;
    // T = 0x4b2010 = GameConstants Fiscal_Cycle_Time_In_Secs (AI_GALACTIC_3 Â§8) [H].
    if (t.gain == 0.0f) return;  // the sim never ticks a zero-income cycle; keep the accrual off for it anyway
    pa->ctx.budget.tick(t.gain, sim.rules().constants.fiscal_cycle_seconds, sim.credits(t.player));
}

std::vector<int32_t> PlayerAi::category_order() {
    std::vector<int32_t> order;
    for (size_t c = 0; c < w->defs.categories.size(); ++c) order.push_back(static_cast<int32_t>(c));
    std::stable_sort(order.begin(), order.end(), [this](int32_t a, int32_t b) { return ctx.budget.weight(a) > ctx.budget.weight(b); });
    return order;
}

// 0x6c0be0 makes no queue slot (a2m r4): they are made at accept (reserve_pp, 0x6c2d60); its slot flag 1 is
// suspend_reservations' part (suspend_pp), which Commit step 4 runs for every active goal with a PP.
void PlayerAi::queue_production(Goal&) {}

void PlayerAi::drop_potential_plan(Goal& g) {
    if (g.pp_handle >= 0) {
        w->release_pp(g.pp_handle);
        w->pps.erase(g.pp_handle);
    }
    g.pp_handle = -1;
}

PlayerAi::PlayerAi(GalacticAiWorld::Impl* world, int32_t p, const AiPlayerTypeDef* t, int32_t d)
    : w(world), player(p), type(t), difficulty(d) {
    paths.set_background(world->cfg.path_latency, world->cfg.background);  // OPT2 t02
}

// a2m r2 (A2M_R2_RE_A §2.1) [H]: the goal quota's cap divides by N - H over the whole PlayerList (goal_quota_players).
int32_t PlayerAi::quota_players() { return goal_quota_players(w->sim); }

// Path-finder stagger K (execution slot 6, PHASE2_ANSWERS Q11): the session players minus the humans [M], unchanged by
// the a2m r2 PlayerList reading (not re-checked for this count).
int32_t PlayerAi::path_stagger_players() const {
    int32_t n = 0, humans = 0;
    for (const gal::PlayerState& ps : w->sim.players()) {
        ++n;
        humans += ps.human ? 1 : 0;
    }
    return n - humans;
}

void PlayerAi::first_service(int64_t) {
    // Opponent (Â§1.1): enemies in index order owning planets or fleets, not neutral; a human wins at once,
    // else the last playable one [M].
    const auto players = w->sim.players();
    const auto& rules = w->sim.rules();
    int32_t pick = -1;
    for (size_t p = 0; p < players.size(); ++p) {
        const auto pi = static_cast<int32_t>(p);
        if (pi == player || !w->sim.is_hostile(player, pi)) continue;
        const uint32_t f = players[p].faction;
        if (f < rules.factions.size() && rules.factions[f].is_neutral) continue;
        bool owns = w->sim.planets_owned(pi) > 0;
        for (const gal::FleetState& fl : w->sim.fleets()) owns = owns || (fl.alive && fl.owner == pi);
        if (!owns) continue;
        if (players[p].human) {
            pick = pi;
            break;
        }
        if (f < rules.factions.size() && rules.factions[f].is_playable) pick = pi;
    }
    ctx.opponent = pick;
    w->decide(player, "opponent " + std::to_string(pick));
    // Execution slot 6 (0x526120, PHASE2_ANSWERS Q11): create the path finder, recompute at once, stagger the next
    // recompute by slot (player index [M: PlayerClass +0x48]) over K = players - humans.
    paths.create(w->sim.graph(), w->path_input(player), w->sim.frame(), player, path_stagger_players(), w->cfg.path_pf);
}

void PlayerAi::template_init(int64_t) {
    apply_template_budget();  // the base and the triggering templates insert their categories; Init clears the flag
    budget_weights();
    std::string names;
    for (const uint32_t t : ctx.templates.active()) names += " " + w->defs.templates[t].name;
    w->decide(player, "templates" + names);
}

void PlayerAi::execution_service(int64_t) {
    // Free-store move arrivals (FIXPASS_GALACTIC §1.3, §1.5) [port]: the arrival signal fired during the galactic tick,
    // before this service, so Get_Next_Hop reads the matrix as of the last recompute (not this service's).
    w->step_free_store_moves(player);
    // 0x526590: the path finder's 90-frame recompute first (galactic mode frame), then the rest (AI_GALACTIC §2.8).
    paths.service(w->sim.frame(), w->sim.graph(), [this] { return w->path_input(player); }, w->cfg.path_pf);
    w->claim_units(player);
    w->service_build_tasks(player);
    w->service_statuses(player);
    {
        // Share one O(1) fleet/surface lookup memo across auto_land_free_units and service_free_store (auto-invalidates
        // whenever store.stamp() or orders changes).
        GalacticAiWorld::Impl::UnitLocMemo loc_memo;
        GalacticAiWorld::Impl::UnitLocMemo* const prev_memo = w->unit_loc_memo;
        w->unit_loc_memo = &loc_memo;
        struct Reset {
            GalacticAiWorld::Impl::UnitLocMemo*& slot;
            GalacticAiWorld::Impl::UnitLocMemo* prev;
            ~Reset() { slot = prev; }
        } reset{w->unit_loc_memo, prev_memo};
        w->auto_land_free_units(player);  // unit hook step 2 (AI_GALACTIC §2.8)
        w->service_free_store(player);
    }
    for (size_t i = 0; i < bonuses.size();) {
        const bool added = ctx.goals.give_desire_bonus(bonuses[i].goal_type, bonuses[i].target, bonuses[i].bonus);
        if (added || bonuses[i].deadline <= w->now) {
            // mcx8 t12 (legacy docs/re/MCX8_BINDINGS_PLAYERS_STORY.md "GiveDesireBonus", poll 0x699eb0) [H]: the blocking status
            // finishes true when the bonus was added, false at the deadline.
            if (const auto st = w->statuses.find(bonuses[i].status); st != w->statuses.end()) {
                st->second.finished = true;
                st->second.result = added ? lua::AiStatusResult::True : lua::AiStatusResult::False;
            }
            bonuses.erase(bonuses.begin() + static_cast<std::ptrdiff_t>(i));
        } else {
            ++i;
        }
    }
}

void PlayerAi::templates_changed(int64_t) {
    // §9.5: the changed templates insert their budget categories (apply_template_budget). a2g F2: retail sets the budget
    // reset flag +0x74 exactly when the template set changes, in either direction, and the next fiscal tick clears it
    // (FoC HotM probe, legacy docs/re/A2G_T01_RESET_FLAG_PROBE.md) [H correlation; the setter is unread]. The initial selection
    // runs before the budget's Init, which clears the flag.
    apply_template_budget();
    ctx.budget.mark_reset();
    std::string names;
    for (const uint32_t t : ctx.templates.active()) names += " " + w->defs.templates[t].name;
    w->decide(player, "templates" + names);
}

}  // namespace alamo::ai
