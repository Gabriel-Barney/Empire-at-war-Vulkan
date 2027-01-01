#include "tactical_ai_impl.hpp"

namespace alamo::ai::tactical {

// ---- Produce_Force (A2 tactical: the PotentialPlan's selection for this task force) ----

// What the solve picked for this TF: free-store units (still free, alive, owned) join at once; reinforcement-pool
// entries become pending reinforcements (Reinforce drops them); UC_ picks become pad reservations (Build / Build_All).
// "To be produced" picks (no source) are not bought [port: no tactical AIBuildTask purchase path in the host; the
// Reinforcement marshaller vetoes types without a pool entry or pad, so only units lost since the solve are missing].
void TacticalAiWorld::Impl::claim_force(TfRec& t) {
    PlayerAi* p = player_ai(t.player);
    const auto pit = plans.find(t.plan);
    if (!p || pit == plans.end()) return;
    const auto ppit = pps.find(pit->second.pp);
    uint32_t missing = 0;
    std::vector<lua::AiEventArg> failed;  // HIJACK failures (Production_Failed type names)
    if (ppit != pps.end()) {
        const std::vector<TacticalReinforcement> pool = battle().reinforcement_pool(t.player);
        // skai t17 (SKAI_T17_SPACE_BUILD_RE §2.1 / §2.4, 0x6c0100 -> 0x5fe240 [H]): the TF's wanted list, and so its build
        // tasks and Production orders, go team by team in the TaskForce definition's order, commit order within a team
        // (the picks are in commit order). Unplaced picks (team -1) last.
        std::vector<const TacticalPpPick*> mine;
        for (const TacticalPpPick& k : ppit->second.picks)
            if (k.tf == static_cast<int32_t>(t.def)) mine.push_back(&k);
        std::stable_sort(mine.begin(), mine.end(), [](const TacticalPpPick* a, const TacticalPpPick* b) {
            const uint32_t ta = a->team < 0 ? UINT32_MAX : static_cast<uint32_t>(a->team);
            const uint32_t tb = b->team < 0 ? UINT32_MAX : static_cast<uint32_t>(b->team);
            return ta < tb;
        });
        for (const TacticalPpPick* kp : mine) {
            const TacticalPpPick& k = *kp;
            switch (k.source) {
                case PpSource::FreeStore: {
                    const ObjectHandle h = store.find(k.ref);
                    if (!p->fs.contains(k.ref) || !unit_ok(h, t.player) || tf_owns(h)) {
                        ++missing;
                        break;
                    }
                    if (cfg.keep_members_on_free_store(cfg.mode)) {
                        // skai t22 (SKAI_T22_SPACE_AI_RE Part 5 [H]): a tactical hand-over (free-store service 0x4d5a70,
                        // vf22 0x6908f0) gives the unit only to the task of the PP that reserved it (else the claim
                        // lapses), and the tactical store (+0x48 = 0) keeps the entry and its reservation: the member stays
                        // a reserved free-store entry for the plan's life, suspended at each Commit start (0x6c0be0) and
                        // re-asserted when its goal is kept, so a goal accepted earlier in a Commit can take it and
                        // the plan then fails the stolen test 0x6c45e0. TacticalAiConfig::keep_members_on_free_store_*
                        // (space on; land off until lane skai-a turns it on).
                        if (p->fs.reservation(k.ref) != pit->second.pp) {
                            ++missing;
                            break;
                        }
                    } else {
                        p->fs.remove(k.ref);
                    }
                    t.units.push_back(h);
                    break;
                }
                case PpSource::Reinforcement: {
                    // One pool entry can serve several selections of this TF (a company, §1.5): the TF's distinct pool
                    // indices in first-occurrence order (0x6c0520).
                    if (std::any_of(t.pending.begin(), t.pending.end(), [&k](const TacticalReinforcement& r) { return r.key == k.ref; }))
                        break;
                    const auto it = std::find_if(pool.begin(), pool.end(), [&k](const TacticalReinforcement& r) { return r.key == k.ref; });
                    bool held = false;
                    for (const auto& [id, o] : tfs)
                        for (const TacticalReinforcement& r : o.pending) held = held || r.key == k.ref;
                    if (it == pool.end() || held) {
                        ++missing;
                        break;
                    }
                    t.pending.push_back(*it);
                    break;
                }
                case PpSource::Build:  // skai: claim_pads may have taken it already
                    if (std::find(t.reservations.begin(), t.reservations.end(), std::make_pair(k.ref, k.type)) == t.reservations.end())
                        t.reservations.emplace_back(k.ref, k.type);
                    break;
                case PpSource::Produce: {
                    const PlanDefinition& def = library.plans[pit->second.plan];
                    if (!def.magic_plan) {
                        // AI_GALACTIC_3 §1.11 [H branch]: only a skirmish build plan (AllowFreeStoreUnits = false) buys:
                        // Production {T, builder} for each builder of the free store's list in order until one starts;
                        // none -> FAILED (Production_Failed). Campaign battles never buy through the AI ([H branch]; #662:
                        // the TacticalBuild score still prices and checks the campaign lists there, so a campaign build
                        // plan can be accepted and then fails here).
                        const bool uc = k.type >= 0 && static_cast<size_t>(k.type) < w.types.size() &&
                                        w.types[static_cast<size_t>(k.type)].under_construction;
                        if (cfg.campaign || def.allow_free_store_units || uc || k.type < 0) {
                            ++missing;
                            break;
                        }
                        int32_t builder = -1;
                        for (const int32_t b : battle().tactical_builders(t.player, k.type)) {
                            cmd::EventData ev(cmd::EventType::Production);
                            ev.set("type_index", static_cast<uint32_t>(k.type)).set("location", static_cast<uint32_t>(b));
                            if (order(t.player, ev, [&] { return "produce " + type_name(k.type) + " at " + std::to_string(b) + " (tf " + t.name + ")"; }) ==
                                cmd::RejectReason::None) {
                                builder = b;
                                break;
                            }
                        }
                        if (builder < 0) {
                            ++missing;
                            lua::AiEventArg a;
                            a.kind = lua::AiEventArg::String;
                            a.text = type_name(k.type);
                            failed.push_back(a);
                            break;
                        }
                        t.producing.emplace_back(k.type, builder);
                        // b0147 (legacy docs/re/BKG1_RE_ANSWERS.md §7.3 item 3): the enqueue charges an AI player nothing
                        // (0x289050); the accepted entry draws the plan's escrow down instead (0x6c1e80, pad none).
                        pp_draw_escrow(t, k.type, -1);
                        break;
                    }
                    // MagicPlan HIJACK_UNIT, tactical with parent (AI_GALACTIC_3 §4.3): the host spawns the unit in the
                    // parent galactic mode and appends it to the battle's reinforcement record; the new pool entry is
                    // registered with this TF (TF.Reinforce drops it). FAILED -> Production_Failed(tf, type).
                    const bool steal = def.magic_plan_stealing || (k.type >= 0 && static_cast<size_t>(k.type) < w.types.size() &&
                                                                   w.types[static_cast<size_t>(k.type)].is_hero);
                    const TacticalReinforcement r = host.hijack_unit(t.player, k.type, steal);
                    decide(t.player, [&] { return "hijack " + type_name(k.type) + (r.key >= 0 ? " -> pool " + std::to_string(r.key) : " failed"); });
                    if (r.key < 0) {
                        ++missing;
                        lua::AiEventArg a;
                        a.kind = lua::AiEventArg::String;
                        a.text = type_name(k.type);
                        failed.push_back(a);
                        break;
                    }
                    t.pending.push_back(r);
                    break;
                }
            }
        }
        // with keep_members_on_free_store, a task force's members keep their free-store reservation (above).
        release_pp(pit->second.pp, static_cast<int32_t>(t.def), !cfg.keep_members_on_free_store(cfg.mode));
    }
    decide(t.player, [&] { return "tf " + t.name + " produce: " + std::to_string(t.units.size()) + " units, " + std::to_string(t.pending.size()) +
                         " pending reinforcements, " + std::to_string(t.reservations.size()) + " pads" +
                         (t.producing.empty() ? std::string() : ", " + std::to_string(t.producing.size()) + " in production") +
                         (missing ? ", " + std::to_string(missing) + " unavailable" : std::string()); });
    for (const lua::AiEventArg& a : failed) {
        const TfRec copy = t;
        tf_event(copy, "Production_Failed", {a});
    }
    if (!failed.empty()) units_lost(t);  // the production-failed path (§7.3.2)
}

// ---- A2 tactical: the PotentialPlan solve (slot 10) and its reservations ----

bool TacticalAiWorld::Impl::solve_pp(PlayerAi& p, uint32_t plan, const Goal& g, TacticalPpResult& out, bool first_solve) {
    TacticalPpInput in;
    pp_input(p, plan, g, first_solve, false, in);
    in.rng = &rng.synced();
    return solve_tactical_pp(in, out);
}

void TacticalAiWorld::Impl::pp_input(PlayerAi& p, uint32_t plan, const Goal& g, bool first_solve, bool snapshot,
                                     TacticalPpInput& in) {
    in.mode = cfg.mode;
    in.def = &library.plans[plan];
    in.plan = plan;
    in.goal_type = g.type;
    in.player = p.player;
    if (w.is_player(p.player)) {
        in.faction = w.players[static_cast<size_t>(p.player)].faction;
        in.credits = w.players[static_cast<size_t>(p.player)].credits;
        in.pad_price_factor = w.players[static_cast<size_t>(p.player)].pad_price_factor;  // b0147
        in.player_tech = static_cast<int32_t>(w.players[static_cast<size_t>(p.player)].tech_level);
    }
    in.time_limit = g.type < defs.goals.size() ? defs.goals[g.type].time_limit : -1.0f;
    if (g.target >= 0 && static_cast<size_t>(g.target) < p.slots.size()) {
        const Slot& s = p.slots[static_cast<size_t>(g.target)];
        in.has_target = s.alive;
        in.target_position = slot_position(s);
        if (s.t.is_unit()) {
            in.target_object = s.t.object_id;
            const PerceptionObject* o = object(s.t.object_id);
            in.target_zone = o && o->zone >= 0 ? o->zone : zone_at(in.target_position);
            // #1778: 0x5f2820 uses Target.ForceUnnormalized for the main force.
            // Capture values for worker solves. Land retains its zone evaluation.
            if (cfg.mode == TacticalMode::Space) {
                const PerceptionType* t = o ? w.type_of(*o) : nullptr;
                const uint64_t category = t ? t->category : 0;
                const double power = o ? o->combat_power : 0.0;
                in.enemy_strength = [category, power](uint64_t mask) { return (category & mask) != 0 ? power : 0.0; };
            }
        } else {
            in.target_zone = s.t.zone;
        }
    }
    in.types = &w.types;
    in.category_mask = perc.config().category_mask;
    // FreeStore Setup A stages (A1_READINGS §25.3), land with a target: per TF the flood slot 6 pick around the goal
    // target's zone at the goal type's Reachability (link mask: TF +0x94 is not parsed [port: -1]; RequireUniqueStage
    // excludes / RequireMatchingStage restricts to the stages so far), else the goal target itself.
    struct Stage {
        int32_t zone = -1;
        Vec3f position;
    };
    std::vector<Stage> stages;
    if (cfg.mode == TacticalMode::Land && in.has_target && zones.size() > 0) {
        const Reachability lvl = g.type < defs.goals.size() ? defs.goals[g.type].reachability : Reachability::Any;
        std::vector<int32_t> so_far;
        for (const TaskForceDef& d : in.def->task_forces) {
            const int32_t z = in.target_zone < 0 ? -1
                                                 : p.flood_pick(in.target_zone, lvl, 0xFFFFFFFFu, d.require_unique_stage ? &so_far : nullptr,
                                                                d.require_matching_stage ? &so_far : nullptr);
            Stage st;
            st.zone = z >= 0 ? z : in.target_zone;
            if (z >= 0) {
                const HintZone& hz = zones.zone(static_cast<uint32_t>(z));
                st.position = {hz.center[0], hz.center[1], hz.center[2]};
            } else {
                st.position = in.target_position;
            }
            so_far.push_back(z);  // [port] a null stage (the goal target) enters the lists as -1
            stages.push_back(st);
        }
    }
    {
        ALAMO_PROFILE_SCOPE("pp.free");
        std::vector<int32_t> ids;
        p.fs.units(ids, false);
        for (const int32_t id : ids) {
            const PerceptionObject* o = object(id);
            if (!o || !o->alive) continue;
            // s78n t06 (A1_READINGS §28, HERO_CLASH §5.2): Setup A 0x7287a0 skips a unit in a hero clash (+0x3b4).
            if (const TacticalAiObject* f = fact(id); f && f->hero_clash) continue;
            // b0416 (B0416_MDU_REUSE_RE §1.1 test 11): Setup A skips a TACTICAL_BUILD_OBJECTS unit whose pad holds a finished or
            // under-construction object (a deployed Mobile Defense Unit with a turret); a deployed one with an empty pad stays.
            if (const TacticalAiObject* f = fact(id); f && f->pad_occupied) continue;
            PpFreeUnit u;
            u.id = id;
            u.type = o->type;
            u.position = o->position;
            u.health = o->health;
            // FreeStore Setup A 0x7287a0: a candidate needs PP+0x104 == 0 (the first solve) or +0x30 == 0 (A1_READINGS §28.5).
            u.reserved = !first_solve && p.fs.reservation(id) >= 0;
            if (!stages.empty()) {
                // AI_GALACTIC_3 §1.2: Σ (Low_Threat slot-7 cost from the unit's zone)² over the finite stages + Σ 2-D
                // distance² to each stage, divided by the stage count when a cost was finite.
                const int32_t uz = o->zone >= 0 ? o->zone : zone_at(o->position);
                double sum = 0.0;
                bool finite = false;
                for (const Stage& st : stages) {
                    const double c = zone_reachability_cost(p.zone_paths(), uz, st.zone, Reachability::LowThreat, cfg.constants);
                    if (c < kUnreachable) {
                        sum += c * c;
                        finite = true;
                    }
                    const double dx = static_cast<double>(o->position.x) - st.position.x;
                    const double dy = static_cast<double>(o->position.y) - st.position.y;
                    sum += dx * dx + dy * dy;
                }
                if (finite) u.stage_key = sum / static_cast<double>(stages.size());
            }
            in.free_units.push_back(u);
        }
    }
    // inside a proposal slice or a commit the solves share the host's answers (PpSliceHost).
    PpSliceHost& sh = pp_slice;
    const bool shared = sh.player == p.player;
    if (const uint64_t version = battle().version(); shared && sh.version != version) {
        sh.clear();
        sh.version = version;
    }
    if (shared && !sh.pool_ok) {
        sh.pool = battle().reinforcement_pool(p.player);
        sh.pool_ok = true;
    }
    std::vector<TacticalReinforcement> own_pool;
    if (!shared) own_pool = battle().reinforcement_pool(p.player);
    std::set<int32_t> held;
    for (const auto& [id, t] : tfs)
        if (t.player == p.player)
            for (const TacticalReinforcement& r : t.pending) held.insert(r.key);
    for (const TacticalReinforcement& r : shared ? sh.pool : own_pool) {
        PpPoolEntry e;
        e.key = r.key;
        e.type = r.type;
        e.population = r.population;
        e.units = r.units;
        e.member_type = r.member_type;
        e.member_create_team = r.member_create_team;
        e.count = r.count;
        e.reserved = held.count(r.key) != 0 || pool_reserved.count(r.key) != 0;
        in.pool.push_back(e);
    }
    std::set<int32_t> pads_held;
    for (const auto& [id, t] : tfs)
        for (const auto& rv : t.reservations) pads_held.insert(rv.first);
    if (shared && !sh.pads_ok) {
        sh.pads = battle().build_pads(p.player);
        sh.pads_ok = true;
    }
    std::vector<TacticalPad> own_pads;
    if (!shared) own_pads = battle().build_pads(p.player);
    for (const TacticalPad& pd : shared ? sh.pads : own_pads) {
        PpPad x;
        x.id = pd.id;
        x.position = pd.position;
        x.accepts = pd.accepts;
        x.reserved = pads_held.count(pd.id) != 0 || pad_reserved.count(pd.id) != 0;
        in.pads.push_back(std::move(x));
    }
    if (shared && !sh.pop_ok) {
        sh.pop_cap = battle().population_cap(p.player);
        sh.pop_used = battle().population_used(p.player);
        sh.pop_ok = true;
    }
    in.pop_cap = shared ? sh.pop_cap : battle().population_cap(p.player);
    in.pop_used = shared ? sh.pop_used : battle().population_used(p.player);
    in.campaign = cfg.campaign;
    in.health_threshold = cfg.constants.health_low_percent_threshold;
    const int32_t builder = p.player;
    in.contrast = battle().contrast();
    in.contrast_multiplier = p.contrast_mult;
    in.cached_slot_types.clear();
    for (uint32_t tfi = 0; tfi < in.def->task_forces.size(); ++tfi)
        for (uint32_t ti = 0; ti < in.def->task_forces[tfi].teams.size(); ++ti)
            in.cached_slot_types.push_back(&team_type_list(plan, tfi, ti, in.category_mask));
    in.recent_failures = in.has_target ? p.ctx.learning.recent_plan_failures(plan, g.target, now) : 0;
    const int32_t self = p.player;
    const Vec3f at = in.target_position;
    const int32_t zone = in.target_zone;
    // q6 t19 (AI_TACTICAL §7.7.1): the escort list (plans with an EscortForce TF) - unit target: the enemies around it
    // (Target.Location.EnemyForceUnnormalized [port: the zone / region rule of enemy_strength_at]) without the target;
    // region: the main path.
    bool escort_tf = false;
    for (const TaskForceDef& d : in.def->task_forces) escort_tf = escort_tf || d.escort;
    const int32_t excl = in.target_object;
    const bool area_main = !in.enemy_strength;
    if (!snapshot) {
        in.can_build_now = [this, builder](int32_t type) { return battle().can_build_now(builder, type); };
        if (area_main)
            in.enemy_strength = [this, self, at, zone](uint64_t mask) { return enemy_strength_at(self, at, zone, mask); };
        if (escort_tf)
            in.escort_strength = [this, self, at, zone, excl](uint64_t mask) { return enemy_strength_at(self, at, zone, mask, excl); };
        return;
    }
    // OPT2 t10 snapshot. TacticalBuild asks can_build_now only for team types of a plan without free-store units / magic
    // (tactical_pp.cpp TacticalBuildM::score); the answers are shared by the slice (PpSliceHost, dropped at a host write).
    if (!(in.def->allow_free_store_units || in.def->magic_plan)) {
        ALAMO_PROFILE_SCOPE("pp.can_build");
        std::vector<int32_t> asked;
        for (const std::vector<int32_t>* list : in.cached_slot_types) asked.insert(asked.end(), list->begin(), list->end());
        std::sort(asked.begin(), asked.end());
        asked.erase(std::unique(asked.begin(), asked.end()), asked.end());
        std::vector<int8_t> own;
        std::vector<int8_t>& known = shared ? sh.can_build : own;  // the pool / pads cache's condition
        if (known.size() < w.types.size()) known.resize(w.types.size(), int8_t{-1});
        std::vector<int32_t> open;
        for (const int32_t ty : asked)
            if (known[static_cast<size_t>(ty)] < 0) open.push_back(ty);
        if (!open.empty()) {
            const std::vector<uint8_t> answers = battle().can_build_each(builder, open);
            for (size_t i = 0; i < open.size(); ++i) known[static_cast<size_t>(open[i])] = static_cast<int8_t>(answers[i]);
        }
        std::vector<int32_t> ok;
        for (const int32_t ty : asked)
            if (known[static_cast<size_t>(ty)] == 1) ok.push_back(ty);
        in.can_build_now = [types_ok = std::move(ok)](int32_t type) {
            return std::find(types_ok.begin(), types_ok.end(), type) != types_ok.end();
        };
    }
    // Contrast Setup A asks the total (all bits) and every contrast row's enemy mask, only with a target and no IgnoreTarget.
    if (in.has_target && !in.def->ignore_target && (area_main || escort_tf)) {
        ALAMO_PROFILE_SCOPE("pp.contrast");
        std::vector<uint64_t> masks{~uint64_t{0}};
        if (in.contrast)
            for (size_t j = 0; j < in.contrast->size(); ++j) masks.push_back(in.contrast->rows[j].enemy_mask);
        // The answers per mask (0 for a mask that was not asked).
        const auto lookup = [](std::vector<uint64_t> mk, std::vector<double> sums) {
            return [mk = std::move(mk), sums = std::move(sums)](uint64_t mask) {
                for (size_t k = 0; k < mk.size(); ++k)
                    if (mk[k] == mask) return sums[k];
                return 0.0;
            };
        };
        if (escort_tf) in.escort_strength = lookup(masks, enemy_strengths_at(self, at, zone, masks, excl));
        if (area_main) {
            auto strengths = enemy_strengths_at(self, at, zone, masks);
            in.enemy_strength = lookup(std::move(masks), std::move(strengths));
        }
    }
}

// Enemy strength at a tactical target for a category mask (the Contrast requirement 0x6c5de0 / 0x5f2430 in tactical)
// [M]: the combat power of live objects hostile to `player` - land: in the target's hint zone (every hostile object
// when the map has no zones); space: inside the AI_SpaceEvaluatorRegionSize square centred on the target.
const PerceptionType* TacticalAiWorld::Impl::enemy_in_area(const PerceptionObject& o, int32_t player, const Vec3f& at,
                                                            int32_t zone, int32_t exclude) const {
    if (!o.alive || o.owner < 0 || o.owner == player || w.rel(player, o.owner) != 1 || (exclude >= 0 && o.id == exclude))
        return nullptr;
    const PerceptionType* t = w.type_of(o);
    if (!t) return nullptr;
    if (cfg.mode == TacticalMode::Land) {
        if (zone >= 0 && zones.size() > 0 && (o.zone >= 0 ? o.zone : zone_at(o.position)) != zone) return nullptr;
    } else {
        const float half = cfg.constants.space_region_size * 0.5f;
        if (std::fabs(o.position.x - at.x) > half || std::fabs(o.position.y - at.y) > half) return nullptr;
    }
    return t;
}

double TacticalAiWorld::Impl::enemy_strength_at(int32_t player, const Vec3f& at, int32_t zone, uint64_t mask, int32_t exclude) const {
    double s = 0.0;
    for (const PerceptionObject& o : w.objects) {
        const PerceptionType* t = enemy_in_area(o, player, at, zone, exclude);
        if (t && (t->category & mask) != 0) s += static_cast<double>(o.combat_power);
    }
    return s;
}

std::vector<double> TacticalAiWorld::Impl::enemy_strengths_at(int32_t player, const Vec3f& at, int32_t zone,
                                                               std::span<const uint64_t> masks, int32_t exclude) const {
    std::vector<double> s(masks.size(), 0.0);
    for (const PerceptionObject& o : w.objects) {
        const PerceptionType* t = enemy_in_area(o, player, at, zone, exclude);
        if (!t) continue;
        for (size_t k = 0; k < masks.size(); ++k)
            if ((t->category & masks[k]) != 0) s[k] += static_cast<double>(o.combat_power);
    }
    return s;
}

TacticalFreeStore* TacticalAiWorld::Impl::pp_store(int32_t handle) {
    const auto it = pps.find(handle);
    PlayerAi* p = it == pps.end() ? nullptr : player_ai(it->second.player);
    return p ? &p->fs : nullptr;
}

// 0x6c4a50 (A1_READINGS §28.6 step 3): the new proposal's PP is solved again (PP+0x104 >= 1: units another PP reserved
// are skipped) and its selection replaced; a failed solve = the plan cannot be activated. [M] 0x6c4a50 runs the same
// solver 0x6c3da0, so the re-solve draws its own synced numbers (Plan Setup C start team, IgnoreTarget contrast) in
// Resolve_Category order. [port] The goal keeps Init's cost / ETA.
bool TacticalAiWorld::Impl::resolve_pp(PlayerAi& p, const Goal& g) {
    const auto it = pps.find(g.pp_handle);
    if (it == pps.end()) return false;
    TacticalPpResult out;
    if (!solve_pp(p, it->second.plan, g, out, false)) {
        stat([&] { return defs.goals[g.type].name + " re-solve failed (" + library.plans[it->second.plan].name + ", failed " + out.last_veto + ")"; });
        return false;
    }
    it->second.picks = std::move(out.picks);
    it->second.layer_space = out.layer_space;
    it->second.layer_ground = out.layer_ground;
    if (!it->second.reserved) {  // b0147: the solve reset clears PP +0x44 and the TacticalBuild lists, Commit refills them
        it->second.net = out.net;
        it->second.buys = pp_buys(it->second.picks, library.plans[it->second.plan].magic_plan);
    }
    return true;
}

// the running-plan contrast re-test, 0x6c47c0 step 2 (SKAI_T15_PLAN_RETEST §1, §2.3) [H]: for a running PP
// (PP +0x100) of a plan that is not IgnoreTarget, the contrast lists are rebuilt from the current perception and recent
// failures, the stored selection is committed (a live selected unit at its health, a dead / captured / not yet arrived one at
// full type power; a unit that left the task force is no longer in the selection, pp_unit_left), and the contrast Finalize
// decides. The result is sticky. No land or space plan clears Test_Target_Contrast (galactic-only), so it always runs here.
bool TacticalAiWorld::Impl::pp_retest_failed(PlayerAi& p, const Goal& g) {
    const auto it = pps.find(g.pp_handle);
    if (it == pps.end()) return false;
    TacPpRec& rec = it->second;
    if (rec.contrast_failed) return true;
    if (!rec.reserved || rec.plan == kAiNone || rec.plan >= library.plans.size() || library.plans[rec.plan].ignore_target) return false;
    TacticalPpInput in;
    pp_input(p, rec.plan, g, false, false, in);
    std::vector<PpRetestPick> sel;
    sel.reserve(rec.picks.size());
    for (const TacticalPpPick& k : rec.picks) {
        if (k.contrast_entry == kPickNotSelected) continue;  // a reinforcement that joined without a selection entry [M]
        PpRetestPick r;
        r.type = k.type;
        r.tf = k.tf;
        r.team = k.team;
        r.contrast_entry = k.contrast_entry;
        if (k.source == PpSource::FreeStore && unit_ok(store.find(k.ref), rec.player))
            if (const PerceptionObject* o = object(k.ref); o && o->alive) r.health = o->health;
        sel.push_back(r);
    }
    std::string why;
    if (retest_tactical_pp(in, sel, rec.layer_space, rec.layer_ground, &why)) return false;
    rec.contrast_failed = true;
    stat([&] { return library.plans[rec.plan].name + " running-plan contrast re-test failed"; });
    decide(rec.player, [&] { return "pp " + std::to_string(g.pp_handle) + " " + library.plans[rec.plan].name + ": " + why + ", plan invalid"; });
    return true;
}

// 0x6c0450(PP) of one of p's PotentialPlans (tactical_nominal_time), the goal's AllowedTime base. A2h t06
// (A2H_T06_TACTICAL_ETA §3) [H]: retail reads the galactic Build_Time_Seconds (+0x890) in every mode, never
// Tactical_Build_Time_Seconds (+0xA00), x Production_Speed_Factor (truncated) x the Land_ / Space_Build_Time_Multiplier; keep it so.
float TacticalAiWorld::Impl::pp_nominal_time(const PlayerAi& p, const std::vector<TacticalPpPick>& picks) const {
    return tactical_nominal_time(picks, w.types, cfg.constants.production_speed_factor, p.build_time_mult);
}

// 0x6c2d60 (A1_READINGS §28.4): +0x30 = PP (0x6c2b20, overwriting any owner) for every PP+0x108 unit still on the
// free store; the first call (PP+0x100) also reserves the reinforcement-pool and build-pad slots and, b0147
// (legacy docs/re/BKG1_RE_ANSWERS.md §6 "b0138" step 2, tactical branch PP +0x198 != 0, every mode), takes the net cost
// PP +0x44 from the player's credits (0x27f370, -net, notify 1) and holds it as the plan's escrow PP +0x1A4 (net := 0). A kept
// goal's later calls charge nothing.
void TacticalAiWorld::Impl::reserve_pp(int32_t handle) {
    const auto it = pps.find(handle);
    TacticalFreeStore* fs = pp_store(handle);
    if (it == pps.end() || !fs) return;
    const bool first = !it->second.reserved;
    it->second.reserved = true;
    if (first && it->second.net != 0.0f) {
        TacPpRec& rec = it->second;
        const float net = rec.net;
        host.add_credits(rec.player, -net);
        // the AI's own view of its credits follows at once: a later solve of this Commit tests the cheaper balance
        // (Add_Credits clamps at 0) [port: the snapshot is refreshed at the next fill].
        if (w.is_player(rec.player)) {
            float& c = w.players[static_cast<size_t>(rec.player)].credits;
            c = std::max(0.0f, c - net);
        }
        rec.escrow = net;
        rec.net = 0.0f;
        decide(rec.player, [&] { return "pp " + std::to_string(handle) + " pays " + std::to_string(static_cast<int64_t>(net)) + " into its escrow"; });
    }
    for (const TacticalPpPick& k : it->second.picks) {
        if (k.source == PpSource::FreeStore) fs->reserve(k.ref, handle);
        if (first && k.source == PpSource::Reinforcement) pool_reserved[k.ref] = handle;
        if (first && k.source == PpSource::Build) pad_reserved[k.ref] = handle;
    }
    // the pool slots a Lua Release_Reinforcements freed are reserved again (vf +0xe0: a slot another PP took in
    // between stays its; the result is ignored). [port] the port holds a PP's pool slots from its first reserve on rather
    // than re-reserving PP +0x120 at every Commit, so only the Lua-released ones come back here.
    if (it->second.lua_released.empty()) return;
    uint32_t back = 0;
    for (const int32_t key : it->second.lua_released) back += pool_reserved.emplace(key, handle).second ? 1u : 0u;
    decide(it->second.player, [&] { return "pp " + std::to_string(handle) + " takes back " + std::to_string(back) + " of " +
                                  std::to_string(it->second.lua_released.size()) + " released pool slot(s)"; });
    it->second.lua_released.clear();
}

// b0147 (legacy docs/re/BKG1_RE_ANSWERS.md §6 "b0138" step 3, §7.3): 0x6c1e80(PP, T, pad) from a TF Build / Build_All that
// passed its friendly / rules / cooldown checks (pad = the pad) or from an accepted Production enqueue (BUILD_TASK_LIST
// 0x648980, pad = none): when (T, pad) is in the PP's TacticalBuild lists it leaves them and the escrow drops by the base
// price 0x3743f0 (no planet factor), clamped at 0. No match: nothing. The build itself charges an AI player nothing.
void TacticalAiWorld::Impl::pp_draw_escrow(const TfRec& t, int32_t type, int32_t pad) {
    const auto pi = plans.find(t.plan);
    if (pi == plans.end() || pi->second.pp < 0) return;
    const auto it = pps.find(pi->second.pp);
    if (it == pps.end()) return;
    TacPpRec& rec = it->second;
    const auto b = std::find(rec.buys.begin(), rec.buys.end(), std::make_pair(type, pad));
    if (b == rec.buys.end()) return;
    rec.buys.erase(b);
    const float base = type >= 0 && static_cast<size_t>(type) < w.types.size() ? w.types[static_cast<size_t>(type)].tactical_cost : 0.0f;
    rec.escrow = std::max(0.0f, rec.escrow - base);
}

// b0147 (legacy docs/re/BKG1_RE_ANSWERS.md §6 "b0138" step 6): plan end 0x5f6a50 credits the remaining escrow PP +0x1A4
// back (0x27f370, notify 1) before the PP is released.
void TacticalAiWorld::Impl::pp_refund_escrow(int32_t handle) {
    const auto it = pps.find(handle);
    if (it == pps.end() || !(it->second.escrow > 0.0f)) return;
    const float e = it->second.escrow;
    it->second.escrow = 0.0f;
    host.add_credits(it->second.player, e);
    decide(it->second.player, [&] { return "pp " + std::to_string(handle) + " refunds its escrow " + std::to_string(static_cast<int64_t>(e)); });
}

// 0x6c0be0 at Commit start: the PP's +0x30 entries are cleared until 0x6c2d60 re-asserts them (§28.6 step 2).
void TacticalAiWorld::Impl::suspend_pp(int32_t handle) {
    const auto it = pps.find(handle);
    TacticalFreeStore* fs = pp_store(handle);
    if (it == pps.end() || !fs) return;
    for (const TacticalPpPick& k : it->second.picks)
        if (k.source == PpSource::FreeStore) fs->unreserve(k.ref, handle);
}

// 0x6c45e0 (from 0x6c47c0, reserved PP): invalid when a PP+0x108 unit still on the free store is reserved by another PP.
bool TacticalAiWorld::Impl::pp_stolen(int32_t handle) {
    const auto it = pps.find(handle);
    if (it == pps.end() || !it->second.reserved) return false;
    const PlayerAi* p = player_ai(it->second.player);
    if (!p) return false;
    for (const TacticalPpPick& k : it->second.picks) {
        if (k.source != PpSource::FreeStore) continue;
        const int32_t owner = p->fs.reservation(k.ref);
        if (owner >= 0 && owner != handle) {
            decide(it->second.player, [&] { return "pp " + std::to_string(handle) + " " + library.plans[it->second.plan].name + ": unit " +
                                          std::to_string(k.ref) + " reserved by pp " + std::to_string(owner) + ", plan invalid"; });
            return true;
        }
    }
    return false;
}

// 0x6c27d0 (PP, unit): +0x30 = 0 if it is this PP, and the unit leaves PP+0x108 (later re-asserts skip it).
void TacticalAiWorld::Impl::pp_unit_left(int32_t handle, int32_t unit) {
    const auto it = pps.find(handle);
    if (it == pps.end()) return;
    if (TacticalFreeStore* fs = pp_store(handle)) fs->unreserve(unit, handle);
    auto& v = it->second.picks;
    v.erase(std::remove_if(v.begin(), v.end(), [unit](const TacticalPpPick& k) { return k.source == PpSource::FreeStore && k.ref == unit; }),
            v.end());
}

// Releases the reservations of a PP (all: 0x6c2320 from the destructor; or only those of one task force once its
// Produce_Force has gathered them).
void TacticalAiWorld::Impl::release_pp(int32_t handle, int32_t tf_def, bool free_store) {
    const auto it = pps.find(handle);
    if (it == pps.end()) return;
    TacticalFreeStore* fs = pp_store(handle);
    for (const TacticalPpPick& k : it->second.picks) {
        if (tf_def >= 0 && k.tf != tf_def) continue;
        if (k.source == PpSource::FreeStore) {
            if (fs && free_store) fs->unreserve(k.ref, handle);
            continue;
        }
        std::map<int32_t, int32_t>* m = k.source == PpSource::Reinforcement ? &pool_reserved
                                        : k.source == PpSource::Build ? &pad_reserved : nullptr;
        if (!m) continue;
        const auto r = m->find(k.ref);
        if (r != m->end() && r->second == handle) m->erase(r);
        if (k.source == PpSource::Reinforcement) {  // released for good, not taken back at the next Commit
            auto& lr = it->second.lua_released;
            lr.erase(std::remove(lr.begin(), lr.end(), k.ref), lr.end());
        }
    }
}

// 0x6bf3d0 (PP, unit) from ReinforceBlockStatus (A1_READINGS §28.4): a unit a land TF.Reinforce
// delivered joins its plan's PP+0x108 (reinforce_join_pp) and is reserved by that PP (+0x30 = PP). [port] The port keeps
// task-force units off the free store (0x4d5000 erases the node when a task force takes a unit), so the delivered unit is
// not admitted: +0x30 = PP is set only if it is on the store. The new object is not perceived until the next refresh, so
// the delivered entry's type stands for it. When it fills a null slot that held a pool / pad reservation of this PP, the
// reservation is released here (the port ties those tables to the slot's pick).
void TacticalAiWorld::Impl::reinforce_joined(const TfRec& t, int32_t unit, int32_t type) {
    const auto pi = plans.find(t.plan);
    if (pi == plans.end() || pi->second.pp < 0) return;
    const int32_t handle = pi->second.pp;
    const auto it = pps.find(handle);
    if (it == pps.end()) return;
    if (TacticalFreeStore* fs = pp_store(handle); fs && fs->contains(unit)) fs->reserve(unit, handle);
    TacticalPpPick filled;
    const bool slot = reinforce_join_pp(it->second.picks, unit, type, static_cast<int32_t>(t.def), &filled);
    if (slot) {
        std::map<int32_t, int32_t>* m = filled.source == PpSource::Reinforcement ? &pool_reserved
                                        : filled.source == PpSource::Build ? &pad_reserved : nullptr;
        if (m) {
            const auto r = m->find(filled.ref);
            if (r != m->end() && r->second == handle) m->erase(r);
        }
        decide(t.player, [&] { return "pp " + std::to_string(handle) + ": reinforce unit " + std::to_string(unit) + " " + type_name(type) +
                             " fills a null slot"; });
    }
}

}  // namespace alamo::ai::tactical
