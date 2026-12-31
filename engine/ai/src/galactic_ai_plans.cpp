#include "galactic_ai_impl.hpp"

#include <format>

#include "alamo/core/frames.hpp"
#include "alamo/core/profile.hpp"
#include "alamo/core/visual_log.hpp"

namespace alamo::ai {

namespace {

// FoC 0x67045f / 0x67050c visit factions then levels, starting at zero. 0x407b60 takes the first
// explicitly affiliated type in table order. Index only existing variants so a sparse or very large
// level limit does not multiply the cost of a team lookup.
void append_base_variants(const gal::GalacticRules& rules, std::span<const GalacticAiTypeInfo> info,
                          uint8_t behavior, std::vector<uint32_t>& out) {
    const auto& gc = rules.constants;
    const int32_t limit = behavior == gal::kDummyStarBase ? gc.max_starbase_level : gc.max_groundbase_level;
    std::map<std::pair<uint32_t, int32_t>, uint32_t> variants;
    for (size_t i = 0; i < rules.types.size() && i < info.size(); ++i) {
        if (info[i].dummy_base != behavior) continue;
        const gal::TypeInfo& type = rules.types[i];
        if (type.base_level < 0 || type.base_level > limit) continue;
        for (uint32_t faction : type.affiliation)
            if (faction < rules.factions.size())
                variants.try_emplace(std::pair{faction, type.base_level}, static_cast<uint32_t>(i));
    }
    for (const auto& entry : variants) {
        const uint32_t ty = entry.second;
        if (std::find(out.begin(), out.end(), ty) == out.end()) out.push_back(ty);
    }
}

}  // namespace

// Team spec lhs (0x66fcc0, §1.3) [H]: a category mask when every name is a GameObjectCategoryType name (types in
// type order: flags +0x67 / +0x29 / +0x21 clear, no behaviour 0x5C / 0x5B, mask overlap, the TF unit filter); else a
// '|' list of type names. Excluded types (-Name) are removed.
const std::vector<uint32_t>& GalacticAiWorld::Impl::team_type_list(uint32_t plan, uint32_t tf, uint32_t team) {
    const auto key = std::make_tuple(plan, tf, team);
    const auto it = team_types.find(key);
    if (it != team_types.end()) return it->second;
    const TaskForceDef& d = library.plans[plan].task_forces[tf];
    const TeamDef& t = d.teams[team];
    const auto& rules = sim.rules();
    std::vector<uint32_t> out;
    uint64_t mask = 0;
    bool is_mask = !t.names.empty();
    for (const std::string& n : t.names) {
        const uint64_t b = category_bit(n);
        if (b == 0 && !ai_iequal(n, "None")) is_mask = false;
        mask |= b;
    }
    uint64_t filter = 0;
    for (const std::string& n : d.masks) filter |= category_bit(n);
    if (is_mask) {
        for (size_t ty = 0; ty < rules.types.size(); ++ty) {
            const gal::TypeInfo& x = rules.types[ty];
            const bool unit_like = x.kind == gal::UnitKind::SpaceUnit || x.kind == gal::UnitKind::Squadron ||
                                   x.kind == gal::UnitKind::GroundUnit || x.kind == gal::UnitKind::GroundStructure;
            const bool clone = ty < tinfo.size() && tinfo[ty].death_clone;
            // AI_GALACTIC_2 §1.3 + STRATEGIC_GAPS §1.2 [H]: flags +0x67 Create_Team, +0x29 squadron member, +0x21
            // Cinematic_Object_Only clear, and no behaviour 0x5C / 0x5B (DUMMY_STAR_BASE / DUMMY_GROUND_BASE).
            const bool flagged = ty < tinfo.size() && (tinfo[ty].create_team || tinfo[ty].squadron_member ||
                                                       tinfo[ty].cinematic_only || tinfo[ty].dummy_base);
            // [port] kept on top: the galactic unit kinds the port's sim produces, no IsDeathClone, no TRANSPORT
            // behaviour (a free-store transport is a company's carrier in the port, not a plan unit). The former
            // "cost > 0 unless a hero" rule (no such rule in §1.3) is gone since A2f t02: zero-cost types are listed as
            // in the original; the Production veto on Setup C t = 1e18 (R1) keeps a produced one out of the plan, a
            // free-store one may still join.
            const bool port_out = ty < tinfo.size() && tinfo[ty].transport_behavior;
            if (!unit_like || clone || flagged || port_out) continue;
            const uint64_t m = mask_of(static_cast<uint32_t>(ty));
            if ((mask & m) == 0) continue;
            if (filter != 0 && (filter & m) != filter) continue;
            out.push_back(static_cast<uint32_t>(ty));
        }
    } else {
        std::set<uint8_t> expanded;
        for (const std::string& n : t.names) {
            const uint32_t ty = rules.find_type(n);
            if (ty < tinfo.size() && tinfo[ty].dummy_base) {
                const uint8_t behavior = tinfo[ty].dummy_base;
                if (expanded.insert(behavior).second) append_base_variants(rules, tinfo, behavior, out);
                continue;
            }
            // flags +0x67 / +0x29 / +0x21 clear [H] (+ TRANSPORT behaviour [port], see above)
            if (ty == gal::kNoIndex || (ty < tinfo.size() && (tinfo[ty].create_team || tinfo[ty].squadron_member ||
                                                             tinfo[ty].cinematic_only || tinfo[ty].transport_behavior)))
                continue;
            if (std::find(out.begin(), out.end(), ty) == out.end()) out.push_back(ty);
        }
    }
    for (const std::string& x : d.excluded_types) {
        const uint32_t ty = rules.find_type(x);
        out.erase(std::remove(out.begin(), out.end(), ty), out.end());
    }
    return team_types.emplace(key, std::move(out)).first->second;
}

// ================================================================ plans

int32_t GalacticAiWorld::Impl::instantiate(PlayerAi& p, Goal& g) {
    ALAMO_PROFILE_SCOPE("ai.goals.instantiate");
    const auto ppit = pps.find(g.pp_handle);
    if (g.plan == kAiNone || ppit == pps.end()) return -1;
    std::string err;
    std::unique_ptr<lua::LuaVm> vm = runtime->acquire(g.plan, &err);
    if (!vm) {
        errors.push_back(err);
        return -1;
    }
    const PotentialPlanRec& pp = ppit->second;
    const PlanDefinition& def = library.plans[g.plan];
    PlanInstance pi;
    pi.id = next_plan++;
    pi.player = p.player;
    pi.plan = g.plan;
    pi.goal_type = g.type;
    pi.goal_key = g.serial;
    pi.category = defs.goals[g.type].category;
    pi.target = g.target;
    pi.pp = g.pp_handle;
    pi.test_contrast = true;  // PP +0x4d: the PP ctor 0x6be9c0 writes 1 (A2M_T04_RE_ANSWERS Q4.3) [H]
    pi.target_owner = g.target >= 0 ? sim.planets()[static_cast<size_t>(g.target)].owner : -1;
    lua::attach_ai_host(*vm, this, pi.id);
    lua::attach_markup_host(*vm, this);
    vm->set_time(now_seconds(sim));
    vm->set_frame(static_cast<uint32_t>(sim.frame()));
    // gai1 t05 (legacy docs/re/B0173_RE_ANSWERS.md Q1, 0x5f7090 -> 0x5751d0) [H]: `Target` is always a GameObjectWrapper,
    // written on every instantiation: the planet's object for a planet goal, one with no object (truthy, Is_Valid false;
    // Move_To / Produce_Force treat it as nil) for a goal without a target. Retail does not write `AITarget` for a goal
    // without a target; nil here is the same in the port: a pooled script was released through Flush_G (drops the
    // AITargetLocationWrapper global, Is_Pool_Safe false) and Base_Definitions (PGBaseDefinitions sets AITarget = nil),
    // and a fresh one ran Base_Definitions, so no earlier plan's AITarget is left to keep.
    if (g.target >= 0) {
        lua::set_ai_target_global(*vm, "AITarget", g.target);
        vm->set_object_global("Target", sim.planets()[static_cast<size_t>(g.target)].object);
    } else {
        lua::set_nil_global(*vm, "AITarget");
        lua::set_objectless_global(*vm, "Target");
    }
    lua::set_budget_global(*vm, pi.id);
    lua::set_player_global(*vm, "PlayerObject", p.player);
    std::string tf_names;
    std::vector<PlanetIndex> stages;  // the stages of the earlier TFs (RequireUniqueStage / RequireMatchingStage)
    for (size_t i = 0; i < def.task_forces.size(); ++i) {
        TaskForceRec tf;
        tf.plan = pi.id;
        tf.player = p.player;
        tf.def = static_cast<uint32_t>(i);
        tf.name = def.task_forces[i].name;
        // Stage (0x140b3a660, FreeStore Setup A through the target's reachability object, A2K_T08_RE_ANSWERS Q3.1) [H]:
        // PlayerAi::setup_stage at the goal's Reachability, the same rule and list as the solve; IgnoreTarget is not
        // read. Copied to TF +0x100 by the plan instantiation 0x5f7090 (A2L_T03_RE_ANSWERS Q5.1) [H]: a goal without a
        // target has a null stage, so Get_Stage returns nil and the shipped AssembleForce / SynchronizedAssemble exit the
        // plan. The Produce_Force destination (tf.stage) starts null.
        if (g.target >= 0) {
            const PlanetIndex st = p.setup_stage(static_cast<PlanetIndex>(g.target), static_cast<int>(defs.goals[g.type].reachability),
                                                 def.task_forces[i], stages);
            tf.area = st == kInvalidPlanet ? g.target : static_cast<int32_t>(st);
        }
        stages.push_back(tf.area >= 0 ? static_cast<PlanetIndex>(tf.area) : kInvalidPlanet);
        // #200 (legacy docs/re/SKAI_T17_SPACE_BUILD_RE.md §1.1 / §1.5: 0x5f7090 -> 0x66fb30) [H]: a task force exists only
        // when the PP placed a selection (free-store unit or unit to produce; galactic has no reinforcement pool) in one of
        // its teams or its definition says TaskForceRequired. Otherwise: no task force, its Lua global reads nil, no
        // <name>_Thread and no event handler. The plan still starts when none is created. Its stage above still counts
        // for the later task forces (the solve's Setup A chose it per definition).
        if (!def.task_forces[i].required &&
            std::none_of(pp.sel.begin(), pp.sel.end(), [i](const PpSelection& s) { return s.tf == static_cast<int32_t>(i); })) {
            lua::set_nil_global(*vm, tf.name);  // a pooled script keeps no earlier instance's task force
            continue;
        }
        tf.id = next_tf++;
        // a2m t03 (A2M_T03_PRODUCE_FORCE_CLAIMS Q1) [H]: 0x66fb30 -> 0x6c0100 / 0x5f9fd0 gives the TF one wanted type
        // (TF +0x60) per selection, free or to be produced, and no members: the selected units stay on the free store,
        // reserved by the PP (+0x30), until a Produce_Force build task claims them (resolve_claim). The log keeps the
        // "free + produced" split of the selection.
        size_t free_sel = 0;
        for (const PpSelection& s : pp.sel) {
            if (s.tf != static_cast<int32_t>(i)) continue;
            tf.wanted.push_back(s.type);
            tf.wanted_source.push_back(s.source);
            if (s.unit) ++free_sel;
        }
        tf.had_units = false;
        lua::set_task_force_global(*vm, tf.name, tf.id, lua::AiTaskForceKind::Galactic);
        if (vm->create_thread(tf.name + "_Thread") < 0) continue;  // a missing thread removes the TF
        tf_names += " " + tf.name + "(" + std::to_string(free_sel) + "+" + std::to_string(tf.wanted.size() - free_sel) + ")";
        pi.tfs.push_back(tf.id);
        tfs.emplace(tf.id, std::move(tf));
    }
    pi.vm = std::move(vm);
    pi.live_threads = static_cast<uint32_t>(pi.tfs.size());
    // AdditionalCost is charged once at instantiation (AI_GALACTIC Â§1.9.4 step 5): the goal's budget spend.
    if (def.additional_cost != 0.0f) p.ctx.budget.spend(pi.category, pi.goal_key, def.additional_cost);
    char cost[64];
    std::snprintf(cost, sizeof cost, " net %.0f gross %.0f eta %.1f", static_cast<double>(pp.net), static_cast<double>(pp.gross),
                  static_cast<double>(pp.eta));
    std::string started = "plan " + std::to_string(pi.id) + " " + def.name + " for " + defs.goals[g.type].name + " @" +
                          (g.target >= 0 ? planet_name(static_cast<PlanetIndex>(g.target)) : std::string("global")) + tf_names + cost;
    ALAMO_VISUAL_LOG(
        const ObjectHandle target = g.target >= 0 ? sim.planets()[static_cast<size_t>(g.target)].object : ObjectHandle{};
        const auto object = store.alive(target) ? store.id(target) : 0;
        visual_log::note(object, "goal", std::format("Player {} executing {} desire {} priority {}", p.player, defs.goals[g.type].name,
                                                     g.desire, g.priority));
        visual_log::note(object, "plan", std::format("Player {} {}", p.player, started)));
    decide(p.player, std::move(started));
    const int32_t id = pi.id;
    plans.emplace(id, std::move(pi));
    return id;
}

void GalacticAiWorld::Impl::end_plan(int32_t id, bool by_goal_system) {
    const auto it = plans.find(id);
    if (it == plans.end() || it->second.ended) return;
    PlanInstance& pi = it->second;
    pi.ended = true;
    for (auto s = statuses.begin(); s != statuses.end();) s = s->second.plan == id ? statuses.erase(s) : std::next(s);
    // The PAYG reclaim of the goal's budget release (0x614880 -> 0x5f7d40). a2m r2 (A2M_R2_RE_B §1.3-1.4) [H]: only the goal
    // system's releases (maintenance 0x722a30, resolve 0x6c8970) run it, before the plan ends; a plan that ends through its
    // own script (0x5f8310) reaches the release with no plan and reclaims nothing.
    if (PlayerAi* owner = by_goal_system ? player_ai(pi.player) : nullptr) {
        const AiBudget::GoalEntry* e = owner->ctx.budget.goal(pi.category, pi.goal_key);
        if (e && sim.pays_as_you_go(pi.player) && e->c + e->a > 0.0f) reclaim[pi.goal_key] = payg_reclaim(id, e->c + e->a);
    }
    end_plan_builds(id);
    std::vector<ObjectHandle> left;  // re-admitted to the free store after the task forces are gone (Q7.1)
    for (const int32_t t : pi.tfs) {
        const auto tit = tfs.find(t);
        if (tit == tfs.end()) continue;
        for (const ObjectHandle u : tit->second.units) pp_unit_left(id, u);  // plan end 0x5f6a50 step 3 -> 0x6c27d0
        left.insert(left.end(), tit->second.units.begin(), tit->second.units.end());
        tfs.erase(tit);
    }
    for (const ObjectHandle u : left) free_store_admitted(pi.player, u);
    PlayerAi* pa = player_ai(pi.player);
    if (pa) {
        // [L, AI_GALACTIC_2 open item 6] a plan's exit removes its Block_Goal_Proposal entries.
        if (pi.blocking) pa->ctx.goals.unblock_proposals(pi.goal_key);
        const float dur = pi.goal_type < defs.goals.size() ? defs.goals[pi.goal_type].tracking_duration : 0.0f;
        pa->ctx.learning.record_goal_outcome(pi.goal_type, pi.target, pi.plan, pi.result, dur, now);
        if (!by_goal_system) pa->ctx.goals.plan_ended(id);
    }
    if (pi.pp >= 0) release_pp(pi.pp);  // 0x6c2520 queue slots, 0x6c2320 free-store entries
    std::string ended = "plan " + std::to_string(id) + " " + library.plans[pi.plan].name + " ended " +
                        (pi.result ? "success" : "failure") + (by_goal_system ? " (released)" : "");
    ALAMO_VISUAL_LOG(visual_log::note(0, "plan", std::format("Player {} {}", pi.player, ended)));
    decide(pi.player, std::move(ended));
    if (pi.vm) {
        append_script_errors(*pi.vm, library.plans[pi.plan].name + ": ", errors);  // with SCRIPT ERROR lines
        lua::attach_markup_host(*pi.vm, nullptr);
        runtime->release(pi.plan, std::move(pi.vm));
    }
    plans.erase(it);
}

void GalacticAiWorld::Impl::tf_event(const TaskForceRec& tf, PlanEvent event, const std::vector<lua::AiEventArg>& args) {
    const auto it = plans.find(tf.plan);
    if (it == plans.end() || !it->second.vm) return;
    std::string err;
    // Raised while the plan's own script runs (inside a binding): queued for its next PumpEvents, so a handler
    // may ScriptExit (yield); otherwise called at once [M: the queued flag of 0x6006b0].
    const bool queued = current_plan == tf.plan;
    const std::string_view name = plan_event_name(event);
    if (!lua::dispatch_task_force_event(*it->second.vm, tf.id, lua::AiTaskForceKind::Galactic, tf.name, name, args, queued, &err) &&
        !err.empty())
        errors.push_back(library.plans[it->second.plan].name + " " + std::string(name) + ": " + err);
}

// mcx8 t12 (legacy docs/re/MCX8_BINDINGS_PLAYERS_STORY.md "GiveDesireBonus") [H]: a plan script's GiveDesireBonus becomes a pending
// bonus with a blocking status (StatusKind::DesireBonus) at once; the same target and deadline rules as the queued
// requests below. An unknown player or goal type is not taken (the binding queues it; the drain drops it).
int32_t GalacticAiWorld::Impl::give_desire_bonus(int32_t script, int32_t player, std::string_view goal, ObjectHandle h,
                                                 double bonus, double seconds) {
    PlayerAi* t = player_ai(player);
    const uint32_t g = defs.find_goal(goal);
    if (!t || g == kAiNone) return -1;
    PlanetIndex p = h ? sim.planet_of(h) : kInvalidPlanet;
    if (p == kInvalidPlanet && h) p = planet_of_unit(h);
    PendingBonus b;
    b.goal_type = g;
    b.target = p == kInvalidPlanet ? -1 : static_cast<int32_t>(p);
    b.bonus = static_cast<float>(bonus);
    b.deadline = now + frames_trunc(static_cast<float>(kAiFps) * static_cast<float>(seconds < 0.0 ? 0.0 : seconds));
    b.status = new_status(script, -1, StatusKind::DesireBonus);
    t->bonuses.push_back(b);
    return b.status;
}

void GalacticAiWorld::Impl::drain_world_requests(lua::LuaPlayerWorld& w, int32_t player, int32_t plan) {
    for (const lua::DesireBonusRequest& r : w.desire_bonuses) {
        PlayerAi* t = player_ai(r.player);
        if (!t) continue;
        const uint32_t g = defs.find_goal(r.goal);
        const ObjectHandle h = store.find(r.target);
        PlanetIndex p = h ? sim.planet_of(h) : kInvalidPlanet;
        if (p == kInvalidPlanet && h) p = planet_of_unit(h);
        if (g == kAiNone) continue;
        PendingBonus b;
        b.goal_type = g;
        b.target = p == kInvalidPlanet ? -1 : static_cast<int32_t>(p);
        b.bonus = static_cast<float>(r.bonus);
        b.deadline = now + frames_trunc(static_cast<float>(kAiFps) * static_cast<float>(r.duration < 0.0 ? 0.0 : r.duration));
        t->bonuses.push_back(b);
    }
    w.desire_bonuses.clear();
    for (const int32_t p : w.purge_goal_requests)
        if (PlayerAi* t = player_ai(p)) t->ctx.goals.purge(plan);
    w.purge_goal_requests.clear();
    for (const lua::BudgetFlushRequest& r : w.budget_flushes)
        if (PlayerAi* t = player_ai(r.player >= 0 ? r.player : player)) t->ctx.budget.flush(defs.find_category(r.category));
    w.budget_flushes.clear();
    w.tactical_releases.clear();
}

void GalacticAiWorld::Impl::service_plans(int32_t player) {
    std::vector<int32_t> ids;
    for (const auto& [id, pi] : plans)
        if (pi.player == player && !pi.ended) ids.push_back(id);
    for (const int32_t id : ids) {
        auto it = plans.find(id);
        if (it == plans.end() || it->second.ended) continue;
        PlanInstance& pi = it->second;
        // Original_Target_Owner_Changed (code 5): old, new owner as player wrappers.
        if (pi.target >= 0) {
            const int32_t o = sim.planets()[static_cast<size_t>(pi.target)].owner;
            if (o != pi.target_owner) {
                const int32_t old = pi.target_owner;
                pi.target_owner = o;
                for (const int32_t t : std::vector<int32_t>(pi.tfs)) {
                    const auto tit = tfs.find(t);
                    if (tit == tfs.end()) continue;
                    lua::AiEventArg a, b;
                    a.kind = b.kind = lua::AiEventArg::Player;
                    a.id = old;
                    b.id = o;
                    tf_event(tit->second, PlanEvent::OriginalTargetOwnerChanged, {a, b});
                }
            }
        }
        it = plans.find(id);
        if (it == plans.end()) continue;
        lua::LuaVm& vm = *it->second.vm;
        vm.set_time(now_seconds(sim));
        vm.set_frame(static_cast<uint32_t>(sim.frame()));
        current_plan = id;
        vm.service_threads();
        current_plan = -1;
        drain_world_requests(world, player, id);
        it = plans.find(id);
        if (it == plans.end()) continue;
        it->second.live_threads = static_cast<uint32_t>(it->second.vm->thread_count());
        if (it->second.vm->exit_requested() || it->second.live_threads == 0) end_plan(id, false);
    }
}

}  // namespace alamo::ai
