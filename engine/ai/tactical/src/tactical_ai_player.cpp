#include "tactical_ai_impl.hpp"

#include <format>

#include "alamo/core/visual_log.hpp"

namespace alamo::ai::tactical {

void PlayerAi::recompute_paths() {
    paths.recompute_with_threat(w->perc.grid().valid() ? w->perc.zone_threat_fn(w->w, player) : ZoneThreatFn{});
    w->stat("land path finder recomputes");
}

void PlayerAi::kick_paths(int32_t frame) {
    if (path_job.in_flight()) publish_paths(path_job.ready_frame());
    path_pend = paths.threat_node_costs(w->perc.grid().valid() ? w->perc.zone_threat_fn(w->w, player) : ZoneThreatFn{});
    start_paths_job(frame, frame + static_cast<int64_t>(w->cfg.path_latency), w->cfg.background);
    w->stat("land path finder recomputes");
}

void PlayerAi::start_paths_job(int64_t kick, int64_t ready, const BackgroundStart& bg) {
    path_job.kick(kick, ready, bg, [g = &paths, cost = path_pend](ZoneGraphResult& out) { g->compute(cost, out); });
}

bool PlayerAi::publish_paths(int64_t frame) {
    if (!path_job.due(frame)) return false;
    paths.adopt(path_job.finish());
    path_pend.clear();
    return true;
}

void PlayerAi::mirror(size_t from) {
    for (size_t i = from; i < list.size(); ++i) {
        Slot s;
        s.t = list[i];
        s.handle = w->perc.register_target(w->w, s.t);
        if (s.handle >= 0 && !s.t.name.empty())  // A2 tactical: target vf+0x50 name [M: = the target name]
            w->handle_name_crc[s.handle] = crc32(s.t.name.data(), s.t.name.size());
        slots.push_back(std::move(s));
    }
}

void PlayerAi::on_added(const TacticalAiObject& f) {
    const size_t before = list.size();
    if (list.on_object_added(f.target)) mirror(before);
}

void PlayerAi::on_removed(int32_t id) {
    if (!list.on_object_destroyed(id)) return;
    for (Slot& s : slots)
        if (s.alive && s.t.is_unit() && s.t.object_id == id) {
            s.alive = false;
            // FoC 0x5f7b00, signal 0x10: notify once, before goal service can retire the plan.
            // Slots are append-only. A later object gets its own slot even if it reuses this id.
            const auto slot = static_cast<int32_t>(&s - slots.data());
            for (const auto& [plan, pi] : w->plans)
                if (pi.player == player && pi.slot == slot) w->plan_event(plan, "Original_Target_Destroyed");
            break;
        }
}

const std::vector<uint32_t>& PlayerAi::flood_set(int32_t zone, Reachability level) {
    static const std::vector<uint32_t> kNone;
    const double tol = reachability_tolerance(level, w->cfg.constants);
    if (tol < 0.0 || w->cfg.mode != TacticalMode::Land || zone < 0) return kNone;
    const std::pair<int32_t, uint8_t> key{zone, static_cast<uint8_t>(level)};
    if (const auto it = floods.find(key);
        it != floods.end() && w->mode_frame - it->second.stamp <= static_cast<uint32_t>(10 * kFramesPerSecond))
        return it->second.zones;
    FloodSet& f = floods[key];
    f.stamp = w->mode_frame;
    const ZoneThreatFn danger = w->perc.grid().valid() ? w->perc.zone_threat_fn(w->w, player) : ZoneThreatFn{};
    w->zones.flood(zone, [&](uint32_t z) {
        const double d = danger ? danger(z) : 0.0;
        return d == 0.0 || d <= tol;
    }, f.zones);
    return f.zones;
}

int32_t PlayerAi::flood_pick(int32_t zone, Reachability level, uint32_t mask, const std::vector<int32_t>* exclude,
                             const std::vector<int32_t>* include) {
    const std::vector<uint32_t>& set = flood_set(zone, level);
    if (set.empty()) return -1;
    if (mask == 0xFFFFFFFFu && !exclude && !include) return static_cast<int32_t>(set.front());
    for (const uint32_t z : set) {
        const auto zi = static_cast<int32_t>(z);
        if (!w->zones.links_to(static_cast<uint32_t>(zone), z, mask)) continue;
        if (exclude && std::find(exclude->begin(), exclude->end(), zi) != exclude->end()) continue;
        if (include && std::find(include->begin(), include->end(), zi) == include->end()) continue;
        return zi;
    }
    return -1;
}

bool PlayerAi::slot_applies(int32_t target, uint32_t flags) const {
    if (target < 0 || static_cast<size_t>(target) >= slots.size()) return false;
    const Slot& s = slots[static_cast<size_t>(target)];
    if (!s.alive) return false;
    if (!s.t.is_unit()) return region_applies(flags);
    const TacticalAiObject* f = w->fact(s.t.object_id);
    const PerceptionObject* o = w->object(s.t.object_id);
    if (!f || !o) return false;
    UnitAppliesInfo u = f->applies;
    u.object_id = o->id;
    u.has_owner = o->owner >= 0;
    u.owner_allied = u.has_owner && w->w.allied(o->owner, player);
    const PerceptionWorld& pw = w->w;
    const int32_t self = player;
    return unit_applies(flags, u, [&pw, self](int32_t id) { return pw.object_fogged && pw.object_fogged(self, id); });
}

bool PlayerAi::blocked(uint32_t goal_type, int32_t target) {
    // Land slot 9 (0x6b8710, A1_READINGS §25.3) [H]: the target's flood slot 6 (mask -1, no lists): skipped when the
    // region's flood set at the goal type's Reachability is empty (its zone and every neighbour above the tolerance).
    // No path from any unit is measured. A target without a reachability object is not skipped; a region target
    // with a level outside 6..10 always is.
    if (w->cfg.mode != TacticalMode::Land || target < 0 || static_cast<size_t>(target) >= slots.size()) return false;
    const Slot& s = slots[static_cast<size_t>(target)];
    if (!s.t.has_reachability()) return false;
    return flood_set(s.t.zone, w->defs.goals[goal_type].reachability).empty();
}

int32_t PlayerAi::target_handle(int32_t target) const {
    return target >= 0 && static_cast<size_t>(target) < slots.size() ? slots[static_cast<size_t>(target)].handle : -1;
}

bool PlayerAi::evaluate(const std::string& function, int32_t target, double& out) {
    return w->evaluate(player, function, target_handle(target), out);
}

bool PlayerAi::evaluate_prepared(uint32_t, const std::string& function, int32_t target, double& out) const {
    return w->evaluate_concurrent(player, function, target_handle(target), out);
}

bool PlayerAi::accept(Goal& g) {
    // Slot 10 (0x6b8850, land and space): Find_Plan_For_Goal only - one synced draw (§4.4).
    ALAMO_PROFILE_SCOPE("tac.ai.accept");  // slot 10 (plan pick + first PotentialPlan solve)
    std::vector<double> ratio;
    if (!plan_candidates(g, ratio)) return false;
    const uint32_t plan = pp_cand[pick_weighted(ratio, w->rng.synced())];
    // --- A2 tactical: the PotentialPlan solve inside Find_Plan_For_Goal (land / space marshaller lists);
    // a failed solve rejects the candidate (AI_GALACTIC_2 §1.5.4, as galactic). Init's first solve: it ignores
    // the free-store reservations and reserves nothing (A1_READINGS §28.6 step 1). ---
    TacticalPpResult pp;
    w->solve_pp(*this, plan, g, pp, true);
    return accept_result(g, plan, pp);
}

bool PlayerAi::plan_candidates(const Goal& g, std::vector<double>& ratio) {
    if (g.source < ctx.goals.sources().size()) w->stat([&] { return "~ proposed " + ctx.goals.sources()[g.source].function; });
    pp_cand.clear();
    for (size_t i = 0; i < w->library.plans.size(); ++i)
        if (ctx.templates.plan_value(static_cast<uint32_t>(i)) > 0 && w->library.plans[i].serves(g.type)) {
            pp_cand.push_back(static_cast<uint32_t>(i));
            ratio.push_back(ctx.learning.plan_success_ratio(static_cast<uint32_t>(i)));
        }
    if (!pp_cand.empty()) return true;
    w->stat([&] { return w->defs.goals[g.type].name + " no plan"; });
    return false;
}

bool PlayerAi::accept_result(Goal& g, uint32_t plan, TacticalPpResult& pp) {
    const std::string& gname = w->defs.goals[g.type].name;
    ALAMO_VISUAL_LOG(
        const auto* target = g.target >= 0 ? &slots[static_cast<size_t>(g.target)].t : nullptr;
        visual_log::note(target && target->is_unit() ? target->object_id : 0, "goal",
                         std::format("Player {} {} @{} desire {} plan {} {}", player, gname, target ? target->name : "global",
                                     g.desire, w->library.plans[plan].name, pp.ok ? "accepted" : "vetoed " + pp.last_veto),
                         static_cast<uint64_t>(w->now)));
    if (!pp.ok) {
        w->stat([&] { return gname + " no potential plan (" + w->library.plans[plan].name + ", failed " + pp.last_veto + ")"; });
        return false;
    }
    w->stat([&] { return gname + " accepted"; });
    const int32_t h = w->next_pp++;
    TacPpRec rec;
    rec.player = player;
    rec.plan = plan;
    rec.picks = std::move(pp.picks);
    rec.layer_space = pp.layer_space;
    rec.layer_ground = pp.layer_ground;
    rec.net = pp.net;  // b0147: PP +0x44 (the accept re-solve replaces it)
    rec.buys = pp_buys(rec.picks, w->library.plans[plan].magic_plan);
    g.nominal_time = w->pp_nominal_time(*this, rec.picks);  // AllowedTime base 0x6c0450(PP)
    w->pps.emplace(h, std::move(rec));
    g.pp_handle = h;
    // --- end A2 tactical ---
    g.plan = plan;
    g.pp_valid = true;
    // A2h t06 (A2H_T06_TACTICAL_ETA §2.1) [H]: in land / space mode the solve reset clears PP +0x44 (cost source) and
    // +0x48 (ETA) and the ETA step writes only in galactic mode, so every tactical goal carries cost 0 and ETA 0.
    g.cost = 0.0f;
    g.eta = 0.0f;
    return true;
}

void PlayerAi::run_pp_solves(std::vector<PpSolve>& s, std::vector<TacticalPpResult>& out, const ParallelFor& pf) {
    out.assign(s.size(), TacticalPpResult{});
    const auto body = [&s, &out](uint32_t b, uint32_t e) {
        for (uint32_t i = b; i < e; ++i) {
            ALAMO_PROFILE_SCOPE("tac.ai.pp");  // one solve (any thread)
            s[i].in.rng = &s[i].rng;
            solve_tactical_pp(s[i].in, out[i]);
        }
    };
    const auto n = static_cast<uint32_t>(s.size());
    if (n >= 2) pf(n, 1, body);
    else body(0, n);
}

void PlayerAi::fetch_pp() const {
    if (pp_out_ready) return;
    pp_out = std::move(pp_job.finish());
    pp_out_ready = true;
}

bool PlayerAi::accept_prepare(Goal& g, uint32_t i) {
    ALAMO_PROFILE_SCOPE("tac.ai.accept_prep");
    if (i == 0) {
        pp_solves.clear();
        pp_plans.clear();
    }
    std::vector<double> ratio;
    if (!plan_candidates(g, ratio)) return false;
    PpSolve s;
    s.rng.seed(pp_stream_seed(w->cfg.game_seed, g.created, player, g.source, g.target));
    const uint32_t plan = pp_cand[pick_weighted(ratio, s.rng)];
    w->pp_input(*this, plan, g, true, true, s.in);
    pp_solves.push_back(std::move(s));
    pp_plans.push_back(plan);
    return true;
}

void PlayerAi::accept_start(uint32_t n, int64_t now, int64_t ready) {
    ALAMO_PROFILE_SCOPE("tac.ai.accept_start");
    (void)n;
    pp_job.cancel();
    pp_out.clear();
    if (ready <= now) {
        run_pp_solves(pp_solves, pp_out, w->cfg.pf);
        pp_out_ready = true;
    } else {
        pp_out_ready = false;
        pp_job.kick(now, ready, w->cfg.background,
                    [solves = std::move(pp_solves), fan = w->cfg.pf](std::vector<TacticalPpResult>& out) mutable {
                        run_pp_solves(solves, out, fan);
                    });
    }
    pp_solves.clear();
}

bool PlayerAi::accept_finish(Goal& g, uint32_t i) {
    ALAMO_PROFILE_SCOPE("tac.ai.accept_fin");
    fetch_pp();
    if (i >= pp_out.size() || i >= pp_plans.size()) return false;
    return accept_result(g, pp_plans[i], pp_out[i]);
}

void PlayerAi::accept_cancel() {
    pp_job.cancel();
    pp_solves.clear();
    pp_plans.clear();
    pp_out.clear();
    pp_out_ready = false;
}

bool PlayerAi::plan_activatable(Goal& g) {
    // skai t17 (BKG3_RE_ANSWERS Q4.3: 0x6c4a50 with PP +0x100 set): an old candidate taken from the pool (its plan is
    // running) gets the validity test 0x6c45e0 only, no re-solve. Reached only with reaccept_old_candidates.
    if (g.state != GoalState::Proposed) {
        if (g.running < 0) return false;  // its plan ended: never re-accepted (GoalSystem's kept-or-active test too)
        const auto it = w->plans.find(g.running);
        return it != w->plans.end() && !it->second.ended && !w->pp_stolen(g.pp_handle);
    }
    if (!(g.pp_valid && g.plan != kAiNone && ctx.templates.plan_value(g.plan) > 0 && w->resolve_pp(*this, g))) return false;
    // A2g t06 [M, as galactic]: the re-solve rewrites the PP's selection, which AllowedTime (0x692860 -> 0x6c0450) reads
    // live. Later pick edits (0x6c27d0 unit left, 0x6bf3d0 joined) change the unit list PP+0x108, not the selection, so
    // the value is not refreshed there.
    if (const auto it = w->pps.find(g.pp_handle); it != w->pps.end()) g.nominal_time = w->pp_nominal_time(*this, it->second.picks);
    return true;
}

bool PlayerAi::plan_invalid(const Goal& g) {
    if (g.running < 0) return true;
    const auto it = w->plans.find(g.running);
    return it == w->plans.end() || it->second.ended || w->pp_stolen(g.pp_handle) ||
           (w->cfg.plan_retest && w->pp_retest_failed(*this, g));
}

bool PlayerAi::replaceable(const Goal& g) {
    if (g.running < 0) return true;
    const auto it = w->plans.find(g.running);
    return it == w->plans.end() || !it->second.non_removable;
}

void PlayerAi::budget_weights() {
    const size_t n = w->defs.categories.size();
    std::vector<float> raw(n, 0.0f);
    std::vector<uint8_t> member(n, 0);
    for (size_t c = 0; c < n; ++c) {
        const auto ci = static_cast<int32_t>(c);
        if (!ctx.templates.budget_listed(ci)) continue;
        member[c] = 1;
        const std::string& eq = ctx.templates.budget_equation(ci);
        if (eq.empty()) continue;
        raw[c] = ctx.budget.initialised() ? ctx.budget.weight(ci) : 0.0f;
        double v = 0.0;
        if (evaluate(eq, -1, v)) raw[c] = static_cast<float>(v);
    }
    ctx.budget.weigh(raw, member);
}

std::vector<int32_t> PlayerAi::category_order() {
    std::vector<int32_t> order;
    for (size_t c = 0; c < w->defs.categories.size(); ++c) order.push_back(static_cast<int32_t>(c));
    std::stable_sort(order.begin(), order.end(),
                     [this](int32_t a, int32_t b) { return ctx.budget.weight(a) > ctx.budget.weight(b); });
    return order;
}

void PlayerAi::end_plan(Goal& g, bool by_goal_system) {
    if (g.running >= 0) w->end_plan(g.running, by_goal_system);
}

void PlayerAi::drop_potential_plan(Goal& g) {  // A2 tactical: release the PP's reservations
    if (g.pp_handle >= 0) {
        w->release_pp(g.pp_handle);
        w->pps.erase(g.pp_handle);
    }
    g.pp_handle = -1;
}

int32_t PlayerAi::quota_players() {  // the goal quota's N - H (the host's global PlayerList count)
    return w->cfg.quota_players >= 0 ? w->cfg.quota_players : perception_players();
}

int32_t PlayerAi::perception_players() const {  // the battle's players - humans (the zone recompute's K, PHASE2_ANSWERS Q11)
    int32_t n = 0, humans = 0;
    for (const PerceptionPlayerInfo& p : w->w.players) {
        ++n;
        humans += p.is_human ? 1 : 0;
    }
    return std::max(n, w->cfg.player_list_size) - humans;  // N = the whole PlayerList
}

void PlayerAi::template_init(int64_t now) {
    budget_weights();  // the battle budget is filled at the first AI service (§9.3)
    templates_changed(now);
}

void PlayerAi::execution_service(int64_t) {
    // Execution service (0x526590): all-pairs recompute when the mode frame reached next, then next = frame + 90.
    if (paths_built) {
        const auto f = static_cast<int32_t>(w->mode_frame);
        if (galactic::recompute_due(f, next_recompute)) {
            next_recompute = galactic::next_after_service(f);
            if (w->cfg.path_latency == 0) recompute_paths();
            else kick_paths(f);
        }
    }
    w->service_statuses(player);
    w->service_free_store(*this);
    for (size_t i = 0; i < bonuses.size();) {
        if (ctx.goals.give_desire_bonus(bonuses[i].goal_type, bonuses[i].target, bonuses[i].bonus) || bonuses[i].deadline <= w->now)
            bonuses.erase(bonuses.begin() + static_cast<std::ptrdiff_t>(i));
        else
            ++i;
    }
}

void PlayerAi::templates_changed(int64_t) {
    w->decide(player, [&] {
        std::string names = "templates";
        for (const uint32_t t : ctx.templates.active()) names += " " + w->defs.templates[t].name;
        return names;
    });
}

int32_t TacticalAiWorld::Impl::opponent_of(int32_t player) const {
    const PlayerAi* p = player_ai(player);
    if (p && p->ctx.initialised()) return p->ctx.opponent;
    for (size_t q = 0; q < w.players.size(); ++q)
        if (static_cast<int32_t>(q) != player && w.rel(player, static_cast<int32_t>(q)) == 1) return static_cast<int32_t>(q);
    return -1;
}

Slot* TacticalAiWorld::Impl::slot_of(int32_t tid) {
    if (tid < 0) return nullptr;
    PlayerAi* p = player_ai(tid >> kSlotBits);
    const int32_t s = tid & kSlotMask;
    if (!p || static_cast<size_t>(s) >= p->slots.size()) return nullptr;
    return &p->slots[static_cast<size_t>(s)];
}

bool TacticalAiWorld::Impl::arg_position(const lua::AiArg& a, const lua::AiPoint& p, Vec3f& out) {
    if (p.present) {
        out = {p.x, p.y, p.z};
        return true;
    }
    if (a.object && store.alive(a.object)) {
        out = pos_of(a.object);
        return true;
    }
    if (a.target >= 0) {
        const Slot* s = slot_of(a.target);
        if (!s) return false;
        out = slot_position(*s);
        return true;
    }
    if (a.task_force >= 0) {
        // S7 t20 (AI_TACTICAL §7.3.2): the extractor never fails for a task force; no live member -> (0, 0, 0).
        TfRec* t = tf_rec(a.task_force);
        if (!t) return false;
        prune_tf(*t);
        out = tf_center(*t);
        return true;
    }
    return false;
}

// ---- first service (§1.2): opponent, slot 6 of Perception, Goal, Planning, Execution, Learning ----

void PlayerAi::first_service(int64_t) {
    const PerceptionWorld& pw = w->w;
    // 1. Opponent: hostile players with an object in the mode, faction not neutral; the first is taken, later ones
    //    overwrite it only when they are the battle's attacker / defender.
    int32_t pick = -1;
    for (uint32_t q = 0; q < pw.player_count(); ++q) {
        const auto qi = static_cast<int32_t>(q);
        if (qi == player || pw.rel(player, qi) != 1 || pw.players[q].neutral_faction) continue;
        bool owns = false;
        for (const PerceptionObject& o : pw.objects) owns = owns || (o.alive && o.owner == qi);
        if (!owns) continue;
        if (pick < 0 || qi == w->cfg.attacker || qi == w->cfg.defender) pick = qi;
    }
    ctx.opponent = pick;
    w->decide(player, [&] { return "opponent " + std::to_string(pick); });
    // 2. Perception slot 6: every existing object (GOM order), then the regions.
    std::vector<TargetObjectInfo> infos;
    for (const TacticalAiObject& f : w->facts) infos.push_back(f.target);
    size_t before = list.size();
    list.add_existing_objects(infos);
    mirror(before);
    before = list.size();
    if (w->cfg.mode == TacticalMode::Land)
        list.add_land_regions(w->cfg.zones);
    else
        list.build_space_grid(w->cfg.region_map == Rect2{} ? w->cfg.map : w->cfg.region_map, w->cfg.constants.space_region_size,
                              w->perc.grid().valid());
    mirror(before);
    // Goal slot 6: base init (the land campaign credit transfer is the battle host's, CampaignBattles).
    // Execution slot 6 (0x526120): the land path finder (the player's zone graph, TACTICAL_GAPS §6.1) with one
    // Recompute_All_Pairs, next recompute staggered (PHASE2_ANSWERS Q11: slot = player index [M: PlayerClass +0x48],
    // K = player slots - humans); free store start (script thread created at start) + the existing owned objects [M].
    if (w->cfg.mode == TacticalMode::Land && w->zones.size() > 0) {
        paths = w->zones;
        recompute_paths();
        paths_built = true;
        next_recompute = galactic::first_recompute_due(static_cast<int32_t>(w->mode_frame), player, perception_players());
    }
    for (size_t i = 0; i < w->facts.size(); ++i) w->admit(*this, i, false);
    w->decide(player, [&] { return "targets " + std::to_string(slots.size()) + " free store " + std::to_string(fs.size()); });
}

}  // namespace alamo::ai::tactical
