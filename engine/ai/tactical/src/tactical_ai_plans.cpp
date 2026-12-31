#include "tactical_ai_impl.hpp"

#include "alamo/core/visual_log.hpp"

namespace alamo::ai::tactical {

// ================================================================ plans

int32_t TacticalAiWorld::Impl::instantiate(PlayerAi& p, Goal& g) {
    if (g.plan == kAiNone) return -1;
    std::string err;
    std::unique_ptr<lua::LuaVm> vm = runtime->acquire(g.plan, &err);
    if (!vm) {
        errors.push_back(err);
        return -1;
    }
    const PlanDefinition& def = library.plans[g.plan];
    PlanInstance pi;
    pi.id = next_plan++;
    pi.player = p.player;
    pi.plan = g.plan;
    pi.goal_type = g.type;
    pi.slot = g.target;
    pi.pp = g.pp_handle;  // A2 tactical
    lua::attach_ai_host(*vm, this, pi.id);
    lua::attach_ai_tactical_host(*vm, this);
    vm->set_time(static_cast<double>(free_store_mode_time(mode_frame)));
    vm->set_frame(mode_frame);
    const Slot* s = g.target >= 0 ? &p.slots[static_cast<size_t>(g.target)] : nullptr;
    if (s) {
        lua::set_ai_target_global(*vm, "AITarget", target_id(p.player, g.target));
        ObjectHandle obj;
        if (s->t.is_unit()) {
            obj = store.find(s->t.object_id);
            if (const PerceptionObject* o = object(s->t.object_id)) pi.target_owner = o->owner;
        }
        // b0173 (B0173_RE_ANSWERS Q1 [H]): `Target` is always a GameObjectWrapper, without an object for a region target
        // (Tactical_Location goals, e.g. BuildMDUItem's Move_To(Target, ...): nil, no script error) or a dead unit.
        if (store.alive(obj)) vm->set_object_global("Target", obj);
        else lua::set_objectless_global(*vm, "Target");
    } else {
        lua::set_nil_global(*vm, "AITarget");
        lua::set_objectless_global(*vm, "Target");
    }
    lua::set_budget_global(*vm, pi.id);
    lua::set_player_global(*vm, "PlayerObject", p.player);
    const lua::AiTaskForceKind kind = cfg.mode == TacticalMode::Land ? lua::AiTaskForceKind::Land : lua::AiTaskForceKind::Space;
    // skai t17 (SKAI_T17_SPACE_BUILD_RE §1.1 / §1.5, 0x5f7090 -> 0x66fb30 [H]): a task force exists only when the solve gave
    // it a selection (free-store unit, pool entry, pad or to-be-produced pick) or its definition says TaskForceRequired;
    // otherwise no task force, no Lua global (it reads nil) and no <name>_Thread. A plan without a PotentialPlan creates
    // every task force as before.
    const auto ppit = pi.pp >= 0 ? pps.find(pi.pp) : pps.end();
    for (size_t i = 0; i < def.task_forces.size(); ++i) {
        if (ppit != pps.end() && !def.task_forces[i].required &&
            std::none_of(ppit->second.picks.begin(), ppit->second.picks.end(),
                         [i](const TacticalPpPick& k) { return k.tf == static_cast<int32_t>(i); })) {
            lua::set_nil_global(*vm, def.task_forces[i].name);  // a pooled script keeps no earlier instance's TF
            continue;
        }
        TfRec tf;
        tf.id = next_tf++;
        tf.plan = pi.id;
        tf.player = p.player;
        tf.def = static_cast<uint32_t>(i);
        tf.name = def.task_forces[i].name;
        tf.kind = kind;
        lua::set_task_force_global(*vm, tf.name, tf.id, kind);
        if (vm->create_thread(tf.name + "_Thread") < 0) continue;  // a missing thread removes the TF
        pi.tfs.push_back(tf.id);
        tfs.emplace(tf.id, std::move(tf));
    }
    pi.vm = std::move(vm);
    pi.live_threads = static_cast<uint32_t>(pi.tfs.size());
    const auto started = [&] {
        std::string text = "plan " + std::to_string(pi.id) + " " + def.name + " for " + defs.goals[g.type].name + " @" + (s ? s->t.name : "global");
        for (const int32_t tf : pi.tfs) text += " " + tfs.at(tf).name;
        return text;
    };
    decide(p.player, started);
    ALAMO_VISUAL_LOG(visual_log::note(s && s->t.is_unit() ? s->t.object_id : 0, "plan",
                                     "Player " + std::to_string(p.player) + " " + started(), static_cast<uint64_t>(now)));
    const int32_t id = pi.id;
    plans.emplace(id, std::move(pi));
    return id;
}

void TacticalAiWorld::Impl::end_plan(int32_t id, bool by_goal_system) {
    const auto it = plans.find(id);
    if (it == plans.end() || it->second.ended) return;
    PlanInstance& pi = it->second;
    pi.ended = true;
    if (pi.pp >= 0) pp_refund_escrow(pi.pp);  // b0147: 0x5f6a50 refunds the plan's escrow
    for (auto s = statuses.begin(); s != statuses.end();) s = s->second.plan == id ? statuses.erase(s) : std::next(s);
    for (const int32_t t : pi.tfs) {
        escort_run_end(t);  // #442 diagnostic (nothing unless logging)
        const auto tit = tfs.find(t);
        if (tit == tfs.end()) continue;
        const std::vector<ObjectHandle> units = tit->second.units;
        const int32_t player = tit->second.player;
        tfs.erase(tit);
        // AI_GALACTIC §1.9.4: back to the free store (plan end 0x5f6a50 step 3 -> 0x6c27d0 with the plan's PP).
        for (const ObjectHandle u : units) release_to_free_store(player, u, pi.pp);
    }
    if (PlayerAi* pa = player_ai(pi.player)) {
        const float dur = pi.goal_type < defs.goals.size() ? defs.goals[pi.goal_type].tracking_duration : 0.0f;
        pa->ctx.learning.record_goal_outcome(pi.goal_type, pi.slot, pi.plan, pi.result, dur, now);
        if (!by_goal_system) pa->ctx.goals.plan_ended(id);
    }
    const auto ended = [&] {
        return "plan " + std::to_string(id) + " " + library.plans[pi.plan].name + " ended " +
               (pi.result ? "success" : "failure") + (by_goal_system ? " (released)" : "");
    };
    decide(pi.player, ended);
    // The host can end a battle between AI updates. Use the snapshot tick only inside a lane job.
    ALAMO_VISUAL_LOG(visual_log::note(0, "plan", "Player " + std::to_string(pi.player) + " " + ended(),
                                     battle().snapshot() ? static_cast<uint64_t>(now) : 0));
    if (pi.vm) {
        append_script_errors(*pi.vm, library.plans[pi.plan].name + ": ", errors);  // with SCRIPT ERROR lines
        runtime->release(pi.plan, std::move(pi.vm));
    }
    plans.erase(it);
}

// FoC 0x5f6c60 broadcasts a plan event in task-force order. ScriptExit is honored by the Lua dispatcher.
void TacticalAiWorld::Impl::plan_event(int32_t plan, std::string_view event, const std::vector<lua::AiEventArg>& args) {
    const auto it = plans.find(plan);
    if (it == plans.end() || it->second.ended) return;
    for (const int32_t id : std::vector<int32_t>(it->second.tfs))
        if (const TfRec* tf = tf_rec(id)) tf_event(*tf, event, args);
}

void TacticalAiWorld::Impl::tf_event(const TfRec& tf, std::string_view event, const std::vector<lua::AiEventArg>& args,
                                    bool always_queue, bool coalesce) {
    const auto it = plans.find(tf.plan);
    if (it == plans.end() || !it->second.vm) return;
    std::string err;
    const bool queued = always_queue || current_plan == tf.plan;
    if (!lua::dispatch_task_force_event(*it->second.vm, tf.id, tf.kind, tf.name, event, args, queued, &err, coalesce) &&
        !err.empty())
        errors.push_back(library.plans[it->second.plan].name + " " + std::string(event) + ": " + err);
}

// STRATEGIC_GAPS §5.3 [H]: the task-force signal handler (case 0x21) checks the hard point's type against the TF's
// subscription list (Add/Remove/Clear_Opportunity_Fire_Event_Subscription(s)) and raises plan event 17
// Hardpoint_Opportunity_Target_Acquired (unit wrapper, target wrapper). The owner is matched as a TF unit or through its
// team container [M: the TF member that receives a team member's signal].
void TacticalAiWorld::Impl::opportunity_events(const std::vector<OpportunityTargetEvent>& events) {
    for (const OpportunityTargetEvent& e : events) {
        const ObjectHandle unit = store.find(e.owner);
        const ObjectHandle target = store.find(e.target);
        if (!store.alive(unit) || !store.alive(target)) continue;
        const ObjectHandle team = store.container(unit);
        int32_t hit = -1;
        for (const auto& [id, t] : tfs) {  // ascending TF id; a unit is held by at most one TF
            for (const ObjectHandle u : t.units)
                if (u == unit || (team && u == team)) hit = id;
            if (hit >= 0) break;
        }
        const TfRec* t = hit >= 0 ? tf_rec(hit) : nullptr;
        if (!t) continue;
        const std::vector<int32_t>* subs = opportunity_fire_subscriptions(t->id);
        if (!subs || std::find(subs->begin(), subs->end(), e.hardpoint_type) == subs->end()) continue;
        lua::AiEventArg a, b;
        a.kind = b.kind = lua::AiEventArg::Object;
        a.object = unit;
        b.object = target;
        decide(t->player, [&] { return "event Hardpoint_Opportunity_Target_Acquired (tf " + t->name + ")"; });
        const TfRec copy = *t;
        tf_event(copy, "Hardpoint_Opportunity_Target_Acquired", {a, b});
    }
}

// s78f t08 (TACTICAL_COMBAT §3.1.1 "s78f t08 answers" 4 [H]): the task-force handler 0x5fe5d0 case 0x1E takes the unit's
// formation attack target, or its TD +8 target (the host's AttackStateSignal::target), and when there is one raises plan
// event 12 Target_In_Range (unit wrapper, target wrapper) synchronously (0x6006b0). The unit is matched as a TF unit
// (the signal of a team member is raised on its container, which the TF holds).
void TacticalAiWorld::Impl::target_in_range_events(const std::vector<AttackStateSignal>& events) {
    for (const AttackStateSignal& e : events) {
        const ObjectHandle unit = store.find(e.unit);
        const ObjectHandle target = store.find(e.target);
        if (!store.alive(unit) || !store.alive(target)) continue;
        int32_t hit = -1;
        for (const auto& [id, t] : tfs) {  // ascending TF id; a unit is held by at most one TF
            for (const ObjectHandle u : t.units)
                if (u == unit) hit = id;
            if (hit >= 0) break;
        }
        const TfRec* t = hit >= 0 ? tf_rec(hit) : nullptr;
        if (!t) continue;
        lua::AiEventArg a, b;
        a.kind = b.kind = lua::AiEventArg::Object;
        a.object = unit;
        b.object = target;
        decide(t->player, [&] { return "event Target_In_Range (tf " + t->name + ")"; });
        const TfRec copy = *t;
        tf_event(copy, "Target_In_Range", {a, b});
    }
}

// skai t15 (SKAI_T15_UNIT_DAMAGED §1.3-§2.2, §4 [H]): the land / space task-force handler (0x6ed230 / 0x6e8370, signal
// 0x18) queues plan event 14 Unit_Damaged (unit, attacker, deliberate) for the task force that holds the unit (Add_Force
// subscribed it; a released unit is no longer held). The post is queued (0x6006b0 with queued = 1) and dropped while a
// Unit_Damaged of that task force is still waiting (0x5fd250 -> 0x25a250): the first hit since the last drain wins.
void TacticalAiWorld::Impl::unit_damaged_events(const std::vector<UnitDamagedSignal>& events) {
    for (const UnitDamagedSignal& e : events) {
        const ObjectHandle unit = store.find(e.unit);
        const ObjectHandle attacker = store.find(e.attacker);
        if (!store.alive(unit) || !store.alive(attacker)) continue;
        int32_t hit = -1;
        for (const auto& [id, t] : tfs) {  // ascending TF id; a unit is held by at most one TF
            for (const ObjectHandle u : t.units)
                if (u == unit) hit = id;
            if (hit >= 0) break;
        }
        const TfRec* t = hit >= 0 ? tf_rec(hit) : nullptr;
        if (!t) continue;
        lua::AiEventArg a, b, c;
        a.kind = b.kind = lua::AiEventArg::Object;
        a.object = unit;
        b.object = attacker;
        c.kind = lua::AiEventArg::Boolean;
        c.boolean = e.deliberate;
        const TfRec copy = *t;
        if (const auto pit = plans.find(copy.plan); pit != plans.end() && pit->second.plan < library.plans.size())
            stat([&] { return "event Unit_Damaged (" + library.plans[pit->second.plan].name + ")"; });  // raised (a queued one may drop it)
        tf_event(copy, "Unit_Damaged", {a, b, c}, true, true);
    }
}

void TacticalAiWorld::Impl::drain_world_requests(int32_t player, int32_t plan) {
    // the story session's requests first (the story ran before this AI service in the tick), then the AI's own.
    if (story_world) drain_requests(*story_world, -1);
    drain_requests(world, plan);
    world.budget_flushes.clear();     // no tactical budget (§4.1)
    world.tactical_releases.clear();  // [port] Release_Credits_For_Tactical: the S10 host's credit transfer has no release yet
    (void)player;
}

// One world's GiveDesireBonus / Purge_Goals requests. `plan`: the plan whose script made them (kept by Purge_Goals), -1
// none (a story script or the free store).
void TacticalAiWorld::Impl::drain_requests(lua::LuaPlayerWorld& from, int32_t plan) {
    for (const lua::DesireBonusRequest& r : from.desire_bonuses) {
        PlayerAi* t = player_ai(r.player);
        const uint32_t g = defs.find_goal(r.goal);
        if (!t || g == kAiNone) continue;
        int32_t slot = -1;
        for (size_t i = 0; i < t->slots.size() && slot < 0; ++i)
            if (t->slots[i].alive && t->slots[i].t.is_unit() && t->slots[i].t.object_id == r.target) slot = static_cast<int32_t>(i);
        if (slot < 0) continue;
        PendingBonus b;
        b.goal_type = g;
        b.target = slot;
        b.bonus = static_cast<float>(r.bonus);
        b.deadline = now + frames_trunc(static_cast<float>(kAiFps) * static_cast<float>(r.duration < 0.0 ? 0.0 : r.duration));
        t->bonuses.push_back(b);
    }
    from.desire_bonuses.clear();
    for (const int32_t p : from.purge_goal_requests)
        if (PlayerAi* t = player_ai(p)) t->ctx.goals.purge(plan);
    from.purge_goal_requests.clear();
}

void TacticalAiWorld::Impl::service_one_plan(int32_t player, int32_t id) {
    auto it = plans.find(id);
    if (it == plans.end() || it->second.ended) return;
    PlanInstance& pi = it->second;
    // Original_Target_Owner_Changed for unit targets (old, new owner).
    if (pi.slot >= 0 && pi.target_owner >= 0) {
        const Slot* s = slot_of(target_id(player, pi.slot));
        const PerceptionObject* o = s && s->alive ? object(s->t.object_id) : nullptr;
        if (o && o->owner != pi.target_owner) {
            lua::AiEventArg a, b;
            a.kind = b.kind = lua::AiEventArg::Player;
            a.id = pi.target_owner;
            b.id = o->owner;
            pi.target_owner = o->owner;
            plan_event(id, "Original_Target_Owner_Changed", {a, b});
        }
    }
    it = plans.find(id);
    if (it == plans.end()) return;
    lua::LuaVm& vm = *it->second.vm;
    vm.set_time(static_cast<double>(free_store_mode_time(mode_frame)));
    vm.set_frame(mode_frame);
    current_plan = id;
    vm.service_threads();
    current_plan = -1;
    drain_world_requests(player, id);
    it = plans.find(id);
    if (it == plans.end()) return;
    it->second.live_threads = static_cast<uint32_t>(it->second.vm->thread_count());
    if (it->second.vm->exit_requested() || it->second.live_threads == 0) end_plan(id, false);
}

void TacticalAiWorld::Impl::service_plans(int32_t player) {
    std::vector<int32_t> ids;
    for (const auto& [id, pi] : plans)
        if (pi.player == player && !pi.ended) ids.push_back(id);
    if (cfg.amortize_ai && ids.size() > 1) {
        if (PlayerAi* pa = player_ai(player)) {
            // The last snapshot is not drained yet: keep draining it. Replacing it would restart at the front, and the
            // plans at its back would never run.
            if (!pa->pending_plans.ids.empty()) return;
            // Drain within one planning period (the snapshot's first batch runs this tick), so the next service finds
            // it empty.
            const auto batch = plan_batch(ids.size(), pa->ctx.planning_clock);
            pa->pending_plans = {std::move(ids), 0, batch};
            return;
        }
    }
    for (const int32_t id : ids) service_one_plan(player, id);
}

}  // namespace alamo::ai::tactical
