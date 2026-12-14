#include "tactical_ai_impl.hpp"

namespace alamo::ai::tactical {

// ================================================================ queries (§6)

int32_t TacticalAiWorld::Impl::find_target(int32_t script, const lua::AiFindTargetRequest& r) {
    ALAMO_PROFILE_SCOPE("tac.find_target");
    const bool reachable = !r.reachability.empty();
    int32_t player = r.source.player;
    Vec3f origin;
    bool have_origin = false;
    if (player < 0 && r.source.task_force >= 0)
        if (TfRec* t = tf_rec(r.source.task_force)) {
            player = t->player;
            prune_tf(*t);
            if (!t->units.empty()) {
                origin = tf_center(*t);  // TF slot +0x170 [M: the task force's centre]
                have_origin = true;
            }
        }
    if (player < 0 && r.source.object) player = store.owner(r.source.object);
    if (player < 0) player = script_player(script);
    PlayerAi* pa = player_ai(player);
    if (!pa || !pa->ctx.initialised()) {
        stat("FindTarget: could not locate tactical AI manager");
        return -1;
    }
    ALAMO_PROFILE_SCOPE("lua.find_target");
    bool ok = true;
    const uint32_t flags = parse_application_flags(r.application, &ok);
    if (!ok || (flags & app::Global)) {
        stat([&] { return "FindTarget: bad goal application " + r.application; });
        return -1;
    }
    const auto p = static_cast<float>(r.probability);
    if (!valid_pick_probability(p)) {
        stat("FindTarget: probability out of range");
        return -1;
    }
    const float wgt = pick_weight(p);
    Reachability level = Reachability::Any;
    if (reachable && !parse_reachability(r.reachability, level)) {
        stat([&] { return "FindTarget: bad reachability " + r.reachability; });
        return -1;
    }
    // Reachable_Target: the range / reachability source is parameter 6.
    int32_t source_zone = -1;
    if (reachable) {
        have_origin = false;
        if (r.relative.present && arg_position(r.relative, {}, origin)) {
            have_origin = true;
            const Slot* rs = r.relative.target >= 0 ? slot_of(r.relative.target) : nullptr;
            source_zone = rs && rs->t.zone >= 0 ? rs->t.zone : zone_at(origin);
        }
    }
    const auto max_range = static_cast<float>(r.max_distance > 0.0 ? r.max_distance : 0.0);
    std::vector<size_t> eligible;
    eligible.reserve(pa->slots.size());
    for (size_t i = 0; i < pa->slots.size(); ++i) {
        const Slot& s = pa->slots[i];
        if (!s.alive || !pa->slot_applies(static_cast<int32_t>(i), flags)) continue;
        // A1_READINGS §5 [H]: Applies, reachability (targets with a reachability object, a source given), then binding +
        // Evaluate, then the range test: a filtered target makes no leaf-cache stores and no '#' draws. A source
        // without a zone gives 1e18 (§3.1), so every reachability target is skipped then.
        if (reachable && have_origin && s.t.has_reachability() && cfg.mode == TacticalMode::Land &&
            zone_reachability_cost(pa->zone_paths(), source_zone, s.t.zone, level, cfg.constants) >= kUnreachable)
            continue;
        eligible.push_back(i);
    }
    const uint32_t eq = equation(r.perception);
    if (find_eval_memo_frame != mode_frame) {
        find_eval_memo.clear();
        find_eval_memo_frame = mode_frame;
    }
    const bool use_memo = eq != kUnresolved;
    std::vector<size_t> missing_k;
    std::vector<uint8_t> slot_ok(eligible.size(), 0);
    std::vector<double> slot_val(eligible.size(), 0.0);
    if (use_memo) {
        missing_k.reserve(eligible.size());
        for (size_t k = 0; k < eligible.size(); ++k) {
            const Slot& s = pa->slots[eligible[k]];
            const auto it = find_eval_memo.find(FindEvalKey{player, eq, s.handle});
            if (it != find_eval_memo.end()) {
                slot_ok[k] = it->second.ok ? 1 : 0;
                slot_val[k] = it->second.value;
            } else {
                missing_k.push_back(k);
            }
        }
    } else {
        missing_k.resize(eligible.size());
        for (size_t k = 0; k < eligible.size(); ++k) missing_k[k] = k;
    }
    const bool par = missing_k.size() >= 4 && eq != kUnresolved && concurrent_equation(r.perception);
    if (par) {
        cfg.pf(static_cast<uint32_t>(missing_k.size()), 1, [&](uint32_t b, uint32_t e) {
            for (uint32_t mi = b; mi < e; ++mi) {
                const size_t k = missing_k[mi];
                slot_ok[k] = evaluate_concurrent_id(player, eq, pa->slots[eligible[k]].handle, slot_val[k]) ? 1 : 0;
            }
        });
        for (const size_t k : missing_k) {
            const Slot& s = pa->slots[eligible[k]];
            find_eval_memo.emplace(FindEvalKey{player, eq, s.handle}, FindEvalVal{slot_val[k], slot_ok[k] != 0});
        }
    } else if (!missing_k.empty()) {
        // Every target's serial evaluation reads the same grid: share its cell walks (exact, threat_grid.hpp begin_force_memo).
        struct ForceMemoScope {
            const TacticalPerceptionGrid* g = nullptr;
            explicit ForceMemoScope(const TacticalPerceptionGrid* grid) : g(grid) {
                if (g) g->begin_force_memo();
            }
            ~ForceMemoScope() {
                if (g) g->end_force_memo();
            }
            ForceMemoScope(const ForceMemoScope&) = delete;
            ForceMemoScope& operator=(const ForceMemoScope&) = delete;
        } const memo(&perc.grid());
        for (const size_t k : missing_k) {
            const Slot& s = pa->slots[eligible[k]];
            double v = 0.0;
            const bool ev_ok = evaluate(player, r.perception, s.handle, v);
            slot_ok[k] = ev_ok ? 1 : 0;
            slot_val[k] = v;
            if (use_memo) find_eval_memo.emplace(FindEvalKey{player, eq, s.handle}, FindEvalVal{v, ev_ok});
        }
    }
    if (use_memo) eval_count += eligible.size() - missing_k.size();
    if (par) eval_count += missing_k.size();
    std::vector<ScoredTarget> cands;
    for (size_t k = 0; k < eligible.size(); ++k) {
        if (!slot_ok[k]) continue;
        const size_t i = eligible[k];
        const Slot& s = pa->slots[i];
        if (max_range > 0.0f && have_origin) {
            const Vec3f q = slot_position(s);
            const float dx = q.x - origin.x, dy = q.y - origin.y, dz = q.z - origin.z;
            if (dx * dx + dy * dy + dz * dz > max_range * max_range) continue;
        }
        cands.push_back({static_cast<uint32_t>(i), slot_val[k]});
    }
    const TargetPick pick = select_target(cands, wgt, rng.synced());
    if (pick.target < 0) return -1;
    return target_id(player, pick.target);
}

ObjectHandle TacticalAiWorld::Impl::find_deadly_enemy(int32_t, const lua::AiArg& source, double radius, int32_t player) {
    const DamageTrackingStore* dt = battle().damage_tracking();
    if (!dt) return {};
    const TeamMembersFn members = [this](int32_t id, std::vector<int32_t>& out) {
        if (const TacticalAiObject* f = fact(id)) out.insert(out.end(), f->team_members.begin(), f->team_members.end());
    };
    std::vector<int32_t> victims;
    if (radius > 0.0 && player >= 0) {
        // (location, radius, player): that player's DAMAGE_TRACKING objects within the radius, id order [M].
        Vec3f c;
        if (!arg_position(source, {}, c)) return {};
        std::vector<int32_t> ids;
        for (size_t i = 0; i < w.objects.size(); ++i) {
            const PerceptionObject& o = w.objects[i];
            if (!o.alive || o.owner != player || !dt->tracks(o.id)) continue;
            if (dist3(o.position, c) <= radius) ids.push_back(o.id);
        }
        std::sort(ids.begin(), ids.end());
        victims = std::move(ids);
    } else if (source.task_force >= 0) {
        TfRec* t = tf_rec(source.task_force);
        if (!t) return {};
        prune_tf(*t);
        for (const ObjectHandle u : t->units) collect_tracked(*dt, id_of(u), members, victims);
    } else {
        ObjectHandle h = source.object;
        if (!h && source.target >= 0) h = target_object(source.target);
        if (!store.alive(h)) return {};
        collect_tracked(*dt, id_of(h), members, victims);
    }
    const int32_t a = tactical::find_deadly_enemy(*dt, victims, [this](int32_t id) { return store.alive(store.find(id)); });
    return a == kNoAttacker ? ObjectHandle{} : store.find(a);
}

bool TacticalAiWorld::Impl::most_defended_position(int32_t, const lua::AiArg& source, const lua::AiPoint& point, int32_t player,
                                                   lua::AiPoint& out) {
    Vec3f p;
    if (!arg_position(source, point, p) || !w.is_player(player)) return false;
    DefendedPosition d;
    if (cfg.mode == TacticalMode::Land) {
        // The position's hint zone (land mode slot +0x180 [L: nearest zone centre]); no zones -> nil.
        int32_t z = -1;
        if (const Slot* s = source.target >= 0 ? slot_of(source.target) : nullptr; s && s->t.zone >= 0) z = s->t.zone;
        if (z < 0) z = zone_at(p);
        if (z < 0) return false;
        d = most_defended_position_cells(perc.grid(), w, perc.zone_threat_cells(z), player, rng.synced());
    } else {
        d = most_defended_position_space(perc.grid(), w, p, cfg.constants.space_region_size, player, rng.synced());
    }
    if (!d.found()) return false;
    out.present = true;
    out.x = d.position.x;
    out.y = d.position.y;
    out.z = d.position.z;
    return true;
}

void TacticalAiWorld::Impl::tf_set_flag(int32_t tf, lua::AiTfFlag flag, bool value) {
    TfRec* t = tf_rec(tf);
    if (!t) return;
    const auto pit = plans.find(t->plan);
    if (pit == plans.end()) return;
    switch (flag) {
        case lua::AiTfFlag::PlanResult: pit->second.result = value; break;
        case lua::AiTfFlag::Removable: pit->second.non_removable = !value; break;
        case lua::AiTfFlag::BlockGoalProposal:  // RetreatPlan: Block_Goal_Proposal() [M: the whole goal system]
            // A2 stage 2: the +0x2a0 list (AI_GALACTIC_2 §5.1), keyed by the plan instance
            if (PlayerAi* p = player_ai(t->player)) {
                if (value) p->ctx.goals.block_proposals(static_cast<uint32_t>(t->plan));
                else p->ctx.goals.unblock_proposals(static_cast<uint32_t>(t->plan));
            }
            break;
        default: break;  // Test_Target_Contrast: no PotentialPlan in tactical
    }
}

// ================================================================ Script_ evaluators

// The AI target id `Target` names for a perception handle: the first slot of `self` registered with it, else the first
// slot of the other players in player order [port: the original's context holds the AI target object itself; the
// port's contexts hold perception handles, so a slot with that handle stands for it]; -1 = none (Target = nil).
int32_t TacticalAiWorld::Impl::script_target(int32_t self, int32_t handle) const {
    if (handle < 0) return -1;
    auto find_in = [handle](const PlayerAi& p) -> int32_t {
        for (size_t i = 0; i < p.slots.size(); ++i)
            if (p.slots[i].handle == handle) return static_cast<int32_t>(i);
        return -1;
    };
    if (const PlayerAi* p = player_ai(self))
        if (const int32_t s = find_in(*p); s >= 0) return target_id(self, s);
    for (size_t q = 0; q < ai.size(); ++q)
        if (ai[q] && static_cast<int32_t>(q) != self)
            if (const int32_t s = find_in(*ai[q]); s >= 0) return target_id(static_cast<int32_t>(q), s);
    return -1;
}

// Script_<File>.Evaluate (AI_GALACTIC_2 §4.4, AI_TACTICAL_PERCEPTION §1: unchanged in tactical) [H]: the shared
// Data/Scripts/Evaluators/<File>.lua instance; PlayerObject = Self, Target = the context target as an AI target
// (AITargetLocationWrapper: Get_Game_Object / Get_Distance / Find_Nearest source), nil without one; then
// Evaluate(strings..., number) and Evaluator_Clean_Up(). Only a Lua number succeeds; no cache. The shipped tactical
// users: TargetHasProperty (Need_To_Secure_Contestable_Land), GetDistanceToNearestWithProperty
// (Need_To_PreDefend_Structure), GetDistanceToNearestSpaceField (space area equations); none draws synced RNG
// (FindTarget-based evaluators would, through find_target).
bool TacticalAiWorld::Impl::script_evaluate(const EvalContext& c, std::string_view name, std::span<const Param> params,
                                            double& out) {
    if (!files || !runtime) return false;
    lua::LuaVm* vm = scripts.vm(*runtime, *files, name, errors);
    if (!vm) {
        stat([&] { return "script evaluator missing " + std::string(name); });
        return false;
    }
    vm->set_time(static_cast<double>(free_store_mode_time(mode_frame)));
    vm->set_frame(mode_frame);
    lua::set_player_global(*vm, "PlayerObject", c.self);
    lua::set_ai_target_global(*vm, "Target", script_target(c.self, c.target));
    const bool ok = ScriptEvaluators::evaluate(*vm, name, params, out, errors);
    stat([&] { return std::string("script evaluator ") + (ok ? "ok " : "FAIL ") + std::string(name); });
    return ok;
}

}  // namespace alamo::ai::tactical
