#include "tactical_ai_impl.hpp"

namespace alamo::ai::tactical {

// ================================================================ object signals / free store

void TacticalAiWorld::Impl::admit(PlayerAi& p, size_t index, bool call_lua) {
    const PerceptionObject& o = w.objects[index];
    const TacticalAiObject& f = facts[index];
    if (!o.alive || o.owner != p.player || p.fs.contains(o.id) || tf_owns(f.handle)) return;
    FreeStoreObjectInfo info = f.free_store;
    info.owned_by_player = true;
    const bool ok = cfg.mode == TacticalMode::Land ? land_free_store_admits(info) : space_free_store_admits(info);
    if (!ok || !p.fs.admit(o.id, static_cast<uint32_t>(std::max(0, o.type)))) return;
    if (call_lua && p.fs_vm) {  // On_Unit_Added (context mode = current mode)
        lua::AiEventArg a;
        a.kind = lua::AiEventArg::Object;
        a.object = f.handle;
        std::string err;
        if (!lua::call_global_function(*p.fs_vm, "On_Unit_Added", {a}, &err) && !err.empty())
            errors.push_back("free store " + std::to_string(p.player) + " On_Unit_Added: " + err);
    }
}

void TacticalAiWorld::Impl::release_to_free_store(int32_t player, ObjectHandle u, int32_t pp) {
    if (pp >= 0 && store.alive(u)) pp_unit_left(pp, id_of(u));  // 0x6c27d0: out of PP+0x108, +0x30 = 0 if it is pp
    if (!store.alive(u)) return;
    PlayerAi* p = player_ai(player);
    const PerceptionObject* o = object(id_of(u));
    const bool readmit = p && p->ctx.initialised() && o && !tf_owns(u);
    if (readmit) admit(*p, static_cast<size_t>(o - w.objects.data()), false);
    // a1k t01 (A1_READINGS §39.2): then the type's targeting priority set / stickiness again (0x5ff610, unconditional).
    left_task_force(id_of(u));
    // Active_By_Default after the free store took the unit back or refused it (0x5ff610, A1_READINGS §28.8).
    if (readmit && o->alive && o->owner == player) host.unit_released(player, o->id, TacticalAiHost::UnitRelease::TaskForce);
}

void TacticalAiWorld::Impl::refresh(bool fill) {
    find_eval_memo.clear();
    find_eval_memo_frame = mode_frame;
    profile::Steps steps;  // sp0: tac.ai.perception split (wall-clock only)
    if (fill) host.fill(w, facts);
    ALAMO_PROFILE_STEP(steps, "tac.perc.fill");
    if (facts.size() != w.objects.size()) facts.resize(w.objects.size());
    // dying / removing objects (death clones: +0x3a0 |= 0xc0, legacy docs/re/S9_DEATH_CLONE_SHIELDS.md §1.6) are not
    // perceived - the perception adds (AI_TACTICAL §2 slot 11), the FreeStore base test and the target lists all skip
    // +0x3a0 bits 0x40 / 0x80. A host whose store walk lists them is filtered here (order of the rest kept).
    {
        size_t keep = 0;
        for (size_t i = 0; i < w.objects.size(); ++i) {
            if (store.dying(facts[i].handle)) continue;
            if (keep != i) {
                w.objects[keep] = std::move(w.objects[i]);
                facts[keep] = std::move(facts[i]);
            }
            ++keep;
        }
        w.objects.resize(keep);
        facts.resize(keep);
    }
    ALAMO_PROFILE_STEP(steps, "tac.perc.dying");
    w.frame = mode_frame;
    w.index();
    gate.suspend(world.ai_suspended() || (story_world && story_world->ai_suspended()));  // story Suspend_AI
    ALAMO_PROFILE_STEP(steps, "tac.perc.index");
    // Object signals by snapshot comparison (header comment).
    thread_local std::vector<std::pair<int32_t, int32_t>> cur;
    cur.clear();
    cur.reserve(w.objects.size());
    for (const PerceptionObject& o : w.objects)
        if (o.alive) cur.emplace_back(o.id, o.owner);
    std::sort(cur.begin(), cur.end());
    auto in = [](const std::vector<std::pair<int32_t, int32_t>>& v, int32_t id) -> const std::pair<int32_t, int32_t>* {
        const auto it = std::lower_bound(v.begin(), v.end(), std::make_pair(id, INT32_MIN));
        return (it != v.end() && it->first == id) ? &*it : nullptr;
    };
    // removed (ascending id) via linear two-pointer merge on sorted prev & cur.
    size_t ci = 0;
    for (const auto& [id, owner] : prev) {
        while (ci < cur.size() && cur[ci].first < id) ++ci;
        if (ci < cur.size() && cur[ci].first == id) continue;
        attack_pos.erase(id);  // the data pack goes with the object
        perc.grid().on_object_destroyed(id);
        perc.on_object_destroyed(id);
        for (auto& pa : ai)
            if (pa && pa->ctx.initialised()) {
                pa->on_removed(id);
                pa->fs.remove(id);
            }
    }
    // added (GOM order) and owner changes
    for (size_t i = 0; i < w.objects.size(); ++i) {
        const PerceptionObject& o = w.objects[i];
        if (!o.alive) continue;
        const auto* old = in(prev, o.id);
        if (!old) {
            if (o.has_unit_ai)  // first check at the stamp the host drew at creation (A1_READINGS §14)
                perc.grid().register_object(w, o.id, facts[i].reprojection_stamp);
            // Builds complete through signal 0x22. A new object of the same type may be an unrelated drop.
            bool unadmit = false;
            if (!unadmit_pending.empty()) {
                const auto it = std::lower_bound(unadmit_pending.begin(), unadmit_pending.end(), o.id);
                if (it != unadmit_pending.end() && *it == o.id) {
                    unadmit = true;
                    unadmit_pending.erase(it);
                }
            }
            for (auto& pa : ai)
                if (pa && pa->ctx.initialised()) {
                    pa->on_added(facts[i]);
                    if (!unadmit) admit(*pa, i, true);
                }
        } else if (old->second != o.owner) {
            perc.grid().on_owner_changed(w, o.id);
            for (auto& pa : ai)
                if (pa && pa->ctx.initialised()) {
                    if (o.owner != pa->player) pa->fs.remove(o.id);
                    else admit(*pa, i, true);
                }
        }
    }
    prev.swap(cur);
    ALAMO_PROFILE_STEP(steps, "tac.perc.diff");
    // UNIT_AI service (every frame, registration order).
    perc.grid().service_all(w, mode_frame);
    // the same service's attack-positioning step (0x4f6070 -> 0x4f6470) of the objects whose flag is set.
    if (!attack_pos.empty()) attack_positioning_step();
    ALAMO_PROFILE_STEP(steps, "tac.perc.grid");
    // Order completion for the AI VMs' object states [port]: idle units lose Has_Active_Orders and the order lock;
    // Get_Attack_Target reads the combat target.
    for (size_t i = 0; i < w.objects.size(); ++i) {
        const PerceptionObject& o = w.objects[i];
        if (!o.alive || !player_ai(o.owner)) continue;
        lua::ScriptObjectState& s = bridge.state(o.id);
        s.attack_target = facts[i].attack_target;
        if (!facts[i].moving && facts[i].attack_target < 0) {
            s.has_orders = false;
            // A script lock's order finished (free store signal 10/11, 0x4d4aa0; A1_READINGS §28.8): release the
            // lock (0x3a8e50(obj, 0) on the script's share), then the host re-applies Active_By_Default.
            if (s.orders_locked) {
                s.orders_locked = false;
                host.unit_released(o.owner, o.id, TacticalAiHost::UnitRelease::OrderLockDone);
            }
        }
    }
    ALAMO_PROFILE_STEP(steps, "tac.perc.orders");
    // S7 t20 (AI_TACTICAL §7.3.2): the task forces' death / removal signals (0x10 / 0x1a) - members gone this frame leave
    // at once (ascending TF id) and No_Units_Remaining is queued when nothing is left. Before, a per-service poll.
    for (auto& [id, t] : tfs) {
        const size_t before = t.units.size();
        prune_tf(t);
        if (t.units.size() < before) units_lost(t);
    }
    ALAMO_PROFILE_STEP(steps, "tac.perc.tf_prune");
}

// S7 t26 (AI_TACTICAL §7.3.3 item 4, TF signal handler 0x5fe5d0): on every member loss (0x10 / 0x1a, Release_Unit, a failed
// production entry) event 7 is queued unless a remaining entry of the TF +0x60 vector - members (by company type),
// claimed reinforcements not yet arrived, builds in progress [port: the entry vector] - has a type that is not
// Is_Named_Hero, not Is_Generic_Hero, not Is_Special_Weapon_In_Space and has no land LOBBING_SUPERWEAPON (0x37). So a
// task force left with only heroes / special weapons gets No_Units_Remaining, again on each further loss.
bool TacticalAiWorld::Impl::counted_entry_type(int32_t type) const {
    if (!types || type < 0 || static_cast<size_t>(type) >= types->size()) return true;
    const auto ti = static_cast<objects::TypeIndex>(type);
    constexpr objects::BehaviorTypeId kLobbingSuperweapon = 0x37;
    return !types->get(ti, objects::tags::Is_Named_Hero) && !types->get(ti, objects::tags::Is_Generic_Hero) &&
           !types->get(ti, objects::tags::Is_Special_Weapon_In_Space) && !types->has_behavior(ti, objects::BehaviorSet::Land, kLobbingSuperweapon);
}

void TacticalAiWorld::Impl::units_lost(TfRec& t) {
    for (const ObjectHandle u : t.units) {
        if (!store.exists(u)) continue;
        const ObjectHandle team = store.container(u);
        const objects::TypeIndex ty = team && store.exists(team) ? store.type(team) : store.type(u);  // company type 0x3973b0
        if (ty == objects::kNone || counted_entry_type(static_cast<int32_t>(ty))) return;
    }
    for (const TacticalReinforcement& e : t.pending)
        if (counted_entry_type(e.type)) return;
    for (const auto& [type, builder] : t.producing)
        if (counted_entry_type(type)) return;
    // a company still in its landing (0x6ee010 put its type entries on the TF +0x60 vector at the order, 0x5f9fd0).
    for (const auto& [id, s] : statuses)
        if ((s.kind == StatusKind::Reinforce || s.kind == StatusKind::SpaceReinforce) && !s.finished && s.tf == t.id)
            for (const auto& [key, type] : s.landings)
                if (counted_entry_type(type)) return;
    decide(t.player, [&] { return "tf " + t.name + " no units remaining"; });
    const TfRec copy = t;
    tf_event(copy, "No_Units_Remaining", {}, true);
}

void FreeStoreUnitService::dispatch(int32_t id) const {
    // Entry +0x30 set = reserved by a PotentialPlan: not serviced. 0x4d5a70 tests nothing else (no order-lock
    // test, A1_READINGS §28.2 / §28.5). Re-checked per unit: a callback may have released or reserved it.
    if (!fs.contains(id) || fs.reservation(id) >= 0) return;
    const ObjectHandle h = store.find(id);
    if (!store.alive(h)) return;
    lua::AiEventArg a;
    a.kind = lua::AiEventArg::Object;
    a.object = h;
    std::string err;
    if (!lua::call_global_function(vm, "On_Unit_Service", {a}, &err) && !err.empty())
        errors.push_back("free store " + std::to_string(player) + " On_Unit_Service: " + err);
}

namespace {
template <class Dispatch>
void drain_batch(PendingService& service, Dispatch dispatch) {
    const size_t end = std::min(service.ids.size(), static_cast<size_t>(service.cursor) + service.batch);
    for (; service.cursor < end; ++service.cursor) dispatch(service.ids[service.cursor]);
    if (service.cursor == service.ids.size()) service = {};
}

}  // namespace

void TacticalAiWorld::Impl::service_free_store(PlayerAi& p) {
    if (!p.fs_vm) return;
    lua::LuaVm& vm = *p.fs_vm;
    vm.set_time(static_cast<double>(free_store_mode_time(mode_frame)));
    vm.set_frame(mode_frame);
    FreeStoreServiceStep step;
    free_store_service(p.sched, p.fs, mode_frame, step);
    fs_servicing = p.player;
    struct Reset {
        int32_t& v;
        ~Reset() { v = -1; }
    } reset{fs_servicing};
    if (step.run_service) {
        vm.service_threads();
        lua::set_number_global(vm, "LastService", p.sched.last_service);
        // #1530: refresh ServiceRate / UnitServiceRate if FreeStoreService() updated them at runtime.
        if (!lua::global_is_nil(vm, "ServiceRate")) p.sched.service_rate = lua::global_number(vm, "ServiceRate", 0.0);
        if (!lua::global_is_nil(vm, "UnitServiceRate")) p.sched.unit_service_rate = lua::global_number(vm, "UnitServiceRate", 0.0);
    }
    if (step.run_unit_service) {
        if (cfg.amortize_ai && step.units.size() > kUnslicedUnitLimit) {
            // A snapshot not drained yet (8 ticks against a 2 s unit service, so not in practice) keeps draining rather
            // than restart at the front and never reach its back.
            if (p.pending_units.ids.empty()) {
                const auto batch = unit_batch(step.units.size());
                p.pending_units = {std::move(step.units), 0, batch};
            }
        } else {
            const FreeStoreUnitService service{p.fs, store, vm, errors, p.player};
            for (const int32_t id : step.units) service.dispatch(id);
        }
        lua::set_number_global(vm, "LastUnitService", p.sched.last_unit_service);
    }
    drain_world_requests(p.player, -1);
    append_script_errors(vm, "free store " + std::to_string(p.player) + ": ", errors);  // with SCRIPT ERROR lines
    lua::clear_script_logs(vm);
}

void TacticalAiWorld::Impl::drain_amortized(PlayerAi& p, bool defer_units) {
    // When FreeStoreService() already ran its Lua pass on this tick, defer the next On_Unit_Service
    // batch to the following tick so both bursts never stack onto one frame.
    if (!defer_units && p.fs_vm && !p.pending_units.ids.empty()) {
        ALAMO_PROFILE_SCOPE("ai.execution");
        lua::LuaVm& vm = *p.fs_vm;
        vm.set_time(static_cast<double>(free_store_mode_time(mode_frame)));
        vm.set_frame(mode_frame);
        fs_servicing = p.player;
        struct Reset {
            int32_t& v;
            ~Reset() { v = -1; }
        } reset{fs_servicing};
        const FreeStoreUnitService service{p.fs, store, vm, errors, p.player};
        drain_batch(p.pending_units, [&](int32_t id) { service.dispatch(id); });
        drain_world_requests(p.player, -1);
        append_script_errors(vm, "free store " + std::to_string(p.player) + ": ", errors);
        lua::clear_script_logs(vm);
    }
    if (!p.pending_plans.ids.empty()) {
        ALAMO_PROFILE_SCOPE("ai.planning");
        drain_batch(p.pending_plans, [&](int32_t id) { service_one_plan(p.player, id); });
    }
}

int32_t TacticalAiWorld::Impl::free_store_count(int32_t script, int) {
    PlayerAi* p = player_ai(script_player(script));
    return p ? static_cast<int32_t>(p->fs.size()) : 0;
}

bool TacticalAiWorld::Impl::free_store_has(int32_t script, ObjectHandle unit) {
    PlayerAi* p = player_ai(script_player(script));
    if (!p || !store.alive(unit)) return false;
    return p->fs.contains(id_of(unit));
}

// a1k t01 (A1_READINGS §39.3): Collect_All_Free_Units (0x5fc040 -> task force vf47 0x6e5aa0 -> 0x6bfb40) takes, in
// free-store order, each unit whose representative type's CategoryMask has a bit of `category_mask` (a type without
// categories never matches), that is not a member already, whose movement is not locked (0x39ad40) and that no
// PotentialPlan has reserved (entry +0x30). [port] It is not appended to the plan's PP selection (PP+0x108, which
// 0x6bfb40 also does): it has left the free store, so the later 0x6c27d0 would have nothing to clear.
bool TacticalAiWorld::Impl::tf_collect_free_units(int32_t tf, uint64_t category_mask) {
    TfRec* t = tf_rec(tf);
    PlayerAi* p = t ? player_ai(t->player) : nullptr;
    if (!p) return false;
    std::vector<int32_t> ids;
    p->fs.units(ids, true);
    for (const int32_t id : ids) {
        const ObjectHandle h = store.find(id);
        const PerceptionObject* o = object(id);
        if (!unit_ok(h, t->player) || !o || tf_owns(h) || battle().movement_locked(id)) continue;
        const int32_t ty = o->rep_type >= 0 ? o->rep_type : o->type;
        const uint64_t cat = ty >= 0 && static_cast<size_t>(ty) < w.types.size() ? w.types[static_cast<size_t>(ty)].category : 0;
        if ((cat & category_mask) == 0) continue;
        p->fs.remove(id);
        t->units.push_back(h);
    }
    return true;
}

}  // namespace alamo::ai::tactical
